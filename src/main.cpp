#include <objbase.h>
#include <shellapi.h>

#include <string>

#include "app.h"
#include "register.h"
#include "trace.h"

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    kt::traceInit();
    kt::trace(L"--- start, wWinMain at %.1f ms", kt::msSinceProcessStart());

    std::wstring path;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        if (argc > 1 && (lstrcmpiW(argv[1], L"--register") == 0 || lstrcmpiW(argv[1], L"--unregister") == 0)) {
            bool reg = lstrcmpiW(argv[1], L"--register") == 0;
            bool quiet = argc > 2 && lstrcmpiW(argv[2], L"--quiet") == 0;
            LocalFree(argv);
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            int rc = reg ? kt::registerApp(quiet) : kt::unregisterApp(quiet);
            CoUninitialize();
            return rc;
        }
        if (argc > 1) {
            DWORD n = GetFullPathNameW(argv[1], 0, nullptr, nullptr);
            path.resize(n);
            n = n ? GetFullPathNameW(argv[1], n, path.data(), nullptr) : 0;
            if (n) path.resize(n);
            else path = argv[1];
        }
        LocalFree(argv);
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int rc;
    {
        kt::App app;
        rc = app.run(inst, path);
    }
    CoUninitialize();
    return rc;
}
