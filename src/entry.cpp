#include "entry.h"

#include <objbase.h>

#include <string>

#include "app.h"

namespace kt {

int runViewer(HINSTANCE module, const wchar_t* arg) {
    std::wstring path;
    if (arg && *arg) {
        DWORD n = GetFullPathNameW(arg, 0, nullptr, nullptr);
        path.resize(n);
        n = n ? GetFullPathNameW(arg, n, path.data(), nullptr) : 0;
        if (n) path.resize(n);
        else path = arg;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int rc;
    {
        App app;
        rc = app.run(module, path);
    }
    CoUninitialize();
    return rc;
}

}  // namespace kt
