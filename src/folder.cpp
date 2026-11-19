#include "folder.h"

#include <shlwapi.h>

#include <algorithm>

#include "common.h"
#include "trace.h"

namespace kt {

bool FolderList::isImageName(const std::wstring& name) {
    // 交给 WIC 解码；HEIC/AVIF/WebP/JXL 等需要系统里装了对应的编解码扩展。
    static const wchar_t* const kExts[] = {L".jpg", L".jpeg", L".jpe", L".jfif", L".png",  L".bmp",
                                           L".dib", L".gif",  L".tif", L".tiff", L".ico",  L".webp",
                                           L".heic", L".heif", L".avif", L".jxr", L".wdp", L".jxl", L".svg"};
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    const wchar_t* ext = name.c_str() + dot;
    for (const wchar_t* e : kExts)
        if (CompareStringOrdinal(ext, -1, e, -1, TRUE) == CSTR_EQUAL) return true;
    return false;
}

static void splitPath(const std::wstring& file, std::wstring& dir, std::wstring& name) {
    size_t slash = file.find_last_of(L"\\/");
    dir = slash == std::wstring::npos ? L"." : file.substr(0, slash);
    name = slash == std::wstring::npos ? file : file.substr(slash + 1);
}

void FolderList::setSingle(const std::wstring& file) {
    std::wstring self;
    splitPath(file, dir_, self);
    names_.assign(1, self);
}

size_t FolderList::load(const std::wstring& file) {
    double t0 = nowMs();
    std::wstring self;
    splitPath(file, dir_, self);
    names_.clear();

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir_ + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN)) continue;
            if (isImageName(fd.cFileName)) names_.emplace_back(fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    auto less = [](const std::wstring& a, const std::wstring& b) { return StrCmpLogicalW(a.c_str(), b.c_str()) < 0; };
    std::sort(names_.begin(), names_.end(), less);

    auto it = std::find_if(names_.begin(), names_.end(), [&](const std::wstring& n) {
        return CompareStringOrdinal(n.c_str(), -1, self.c_str(), -1, TRUE) == CSTR_EQUAL;
    });
    if (it == names_.end())  // 扩展名不在白名单里但用户明确要打开它
        it = names_.insert(std::lower_bound(names_.begin(), names_.end(), self, less), self);
    else
        *it = self;  // 沿用调用方的大小写，保证 path() 与 setSingle() 时一致，缓存键不变
    size_t idx = size_t(it - names_.begin());
    trace(L"folder: %zu images, %.1f ms", names_.size(), nowMs() - t0);
    return idx;
}

}  // namespace kt
