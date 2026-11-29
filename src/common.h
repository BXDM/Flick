#pragma once

#include <windows.h>
#include <wrl/client.h>

namespace kt {
using Microsoft::WRL::ComPtr;

// 本模块（Flick.exe 或 Flick.dll）的句柄。资源（图标、SVG）都编在本模块里；
// 被 Python 加载成 DLL 时 GetModuleHandle(nullptr) 拿到的是 pythonw.exe，不能用。
inline HMODULE selfModule() {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&selfModule), &m);
    return m;
}
}  // namespace kt
