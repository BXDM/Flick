// 原始文件内容的内存缓存（压缩前的字节），多线程共用。
//
// 为什么要它：WIC 直接按文件名解码时会发出大量小块读取。本地盘无所谓，但在 SMB 网络盘上
// 每次读取都要一次网络往返，几百次往返比文件本身的传输还慢。这里改成一次顺序读完整个文件，
// 再交给 WIC 在内存里解码；同一张图的"预览"和"原图"两次解码共用这一次读取，
// 网络盘上还可以提前把后面几张的字节读进来（只占内存，不占显存）。
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "common.h"

namespace kt {

struct FileBytes {
    std::unique_ptr<uint8_t[]> data;
    size_t size = 0;
    uint64_t fileSize = 0;
    FILETIME mtime{};
};

// 映射盘（DRIVE_REMOTE）或 UNC 路径（\\server\share）
bool isNetworkPath(const std::wstring& path);

class FileCache {
public:
    explicit FileCache(size_t budgetBytes) : budget_(budgetBytes) {}

    struct Stats {
        bool hit = false;   // 来自缓存
        bool waited = false;  // 别的线程正在读同一文件，等了它
        double ms = 0;      // 本次读取（或等待）耗时
    };

    // 整个文件的内容。命中且文件没变（大小、修改时间）就直接给；别的线程正在读同一文件就等它读完。
    // 文件太大（超过 kMaxFile）返回 nullptr 且 *hr = S_FALSE：调用方改用 WIC 按文件流式解码。
    // cancel 置位时（用户已经翻走、不再需要这张）尽快放弃：返回 nullptr 且 *hr = E_ABORT，不进缓存。
    std::shared_ptr<const FileBytes> load(const std::wstring& path, HRESULT* hr, Stats* st = nullptr,
                                          const std::atomic<bool>* cancel = nullptr);
    bool contains(const std::wstring& path);
    void clear();

    static constexpr uint64_t kMaxFile = 256ull << 20;

private:
    struct Entry {
        std::shared_ptr<const FileBytes> data;
        bool loading = false;
        std::list<std::wstring>::iterator lru;
    };
    void evictLocked(const std::wstring& keep);

    std::mutex mu_;
    std::condition_variable cv_;
    std::unordered_map<std::wstring, Entry> map_;
    std::list<std::wstring> lru_;  // 前面是最近用的
    size_t used_ = 0, budget_;
};

}  // namespace kt
