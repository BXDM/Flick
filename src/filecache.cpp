#include "filecache.h"

#include <algorithm>
#include <chrono>

#include "trace.h"

namespace kt {

bool isNetworkPath(const std::wstring& path) {
    if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') {
        // \\?\C:\... 是本地长路径；\\?\UNC\... 和 \\server\share 是网络
        if (path.compare(0, 4, L"\\\\?\\") == 0) return path.compare(4, 4, L"UNC\\") == 0;
        return true;
    }
    if (path.size() >= 2 && path[1] == L':') {
        wchar_t root[4] = {path[0], L':', L'\\', 0};
        return GetDriveTypeW(root) == DRIVE_REMOTE;
    }
    return false;
}

namespace {

// 一次顺序读完。FILE_FLAG_SEQUENTIAL_SCAN 让系统（含 SMB 客户端）按顺序大块预读。
HRESULT readWholeFile(const std::wstring& path, FileBytes& out, const std::atomic<bool>* cancel) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    HRESULT hr = S_OK;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(h, &info)) {
        hr = HRESULT_FROM_WIN32(GetLastError());
    } else {
        out.fileSize = (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
        out.mtime = info.ftLastWriteTime;
        if (out.fileSize > FileCache::kMaxFile) {
            hr = S_FALSE;
        } else {
            out.size = size_t(out.fileSize);
            out.data.reset(new (std::nothrow) uint8_t[std::max<size_t>(out.size, 1)]);  // 不清零
            if (!out.data) hr = E_OUTOFMEMORY;
            size_t done = 0;
            // 1 MB 一块：块与块之间看一眼是否已被取消（慢速网络上 11 MB 的照片不必读完才放手；
            // 系统对 FILE_FLAG_SEQUENTIAL_SCAN 会自己按顺序大块预读，块小不影响吞吐）
            while (SUCCEEDED(hr) && done < out.size) {
                if (cancel && cancel->load()) {
                    hr = E_ABORT;
                    break;
                }
                DWORD want = DWORD(std::min<size_t>(out.size - done, size_t(1) << 20)), got = 0;
                if (!ReadFile(h, out.data.get() + done, want, &got, nullptr)) {
                    hr = HRESULT_FROM_WIN32(GetLastError());
                } else if (got == 0) {
                    out.size = done;  // 读的过程中文件变短了
                    break;
                }
                done += got;
            }
        }
    }
    CloseHandle(h);
    return hr;
}

bool sameFile(const std::wstring& path, const FileBytes& b) {
    WIN32_FILE_ATTRIBUTE_DATA fa;  // SMB 客户端会缓存文件属性，几乎不走网络
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return false;
    uint64_t size = (uint64_t(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow;
    return size == b.fileSize && CompareFileTime(&fa.ftLastWriteTime, &b.mtime) == 0;
}

}  // namespace

std::shared_ptr<const FileBytes> FileCache::load(const std::wstring& path, HRESULT* hr, Stats* st,
                                                 const std::atomic<bool>* cancel) {
    Stats local;
    Stats& s = st ? *st : local;
    double t0 = nowMs();
    std::unique_lock<std::mutex> lk(mu_);
    for (;;) {
        auto it = map_.find(path);
        if (it == map_.end()) break;
        if (it->second.loading) {  // 别的线程（如预读线程）正在读：等它，不重复下载
            s.waited = true;
            if (cancel && cancel->load()) {
                *hr = E_ABORT;
                return nullptr;
            }
            cv_.wait_for(lk, std::chrono::milliseconds(50));  // 定时醒来看一眼自己是否被取消
            continue;
        }
        auto data = it->second.data;
        lk.unlock();
        bool same = sameFile(path, *data);
        lk.lock();
        it = map_.find(path);
        if (it == map_.end() || it->second.loading) continue;
        if (same) {
            lru_.splice(lru_.begin(), lru_, it->second.lru);
            s.hit = !s.waited;
            s.ms = nowMs() - t0;
            *hr = S_OK;
            return data;
        }
        used_ -= it->second.data->size;  // 文件变了：丢掉旧内容重读
        lru_.erase(it->second.lru);
        map_.erase(it);
        break;
    }
    lru_.push_front(path);
    Entry& e = map_[path];
    e.loading = true;
    e.lru = lru_.begin();
    lk.unlock();

    auto bytes = std::make_shared<FileBytes>();
    HRESULT r = readWholeFile(path, *bytes, cancel);

    lk.lock();
    auto it = map_.find(path);
    if (r != S_OK) {  // 失败或太大：不进缓存
        lru_.erase(it->second.lru);
        map_.erase(it);
        cv_.notify_all();
        *hr = r;
        s.ms = nowMs() - t0;
        return nullptr;
    }
    it->second.data = bytes;
    it->second.loading = false;
    used_ += bytes->size;
    evictLocked(path);
    cv_.notify_all();
    *hr = S_OK;
    s.ms = nowMs() - t0;
    return bytes;
}

void FileCache::evictLocked(const std::wstring& keep) {
    for (auto it = lru_.end(); used_ > budget_ && it != lru_.begin();) {
        --it;
        auto m = map_.find(*it);
        if (*it == keep || m->second.loading) continue;
        used_ -= m->second.data->size;  // 正在用它解码的线程手里有 shared_ptr，不受影响
        map_.erase(m);
        it = lru_.erase(it);
    }
}

bool FileCache::contains(const std::wstring& path) {
    std::lock_guard<std::mutex> lk(mu_);
    return map_.count(path) != 0;
}

void FileCache::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto it = map_.begin(); it != map_.end();) {
        if (it->second.loading) {
            ++it;
            continue;
        }
        used_ -= it->second.data->size;
        lru_.erase(it->second.lru);
        it = map_.erase(it);
    }
}

}  // namespace kt
