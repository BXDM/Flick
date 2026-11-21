// 当前图片所在目录的同级图片列表，按资源管理器的"自然排序"（StrCmpLogicalW）。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kt {

class FolderList {
public:
    // 枚举 file 所在目录，返回 file 在列表中的下标。可在后台线程调用。
    size_t load(const std::wstring& file);
    // 只含这一个文件的列表：先把首图显示出来，完整目录在后台枚举。
    void setSingle(const std::wstring& file);
    size_t size() const { return names_.size(); }
    bool empty() const { return names_.empty(); }
    std::wstring path(size_t i) const { return dir_ + L'\\' + names_[i]; }
    const std::wstring& name(size_t i) const { return names_[i]; }
    void remove(size_t i) { names_.erase(names_.begin() + std::ptrdiff_t(i)); }

    static bool isImageName(const std::wstring& name);

private:
    std::wstring dir_;
    std::vector<std::wstring> names_;
};

// 后台枚举结果，经 PostMessage 送回 UI 线程。
struct FolderLoad {
    FolderList list;
    size_t index = 0;
    uint64_t token = 0;
};

}  // namespace kt
