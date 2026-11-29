#include <objbase.h>
#include <shellapi.h>

#include "entry.h"
#include "register.h"
#include "trace.h"

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    kt::traceInit();
    kt::trace(L"--- start, wWinMain at %.1f ms", kt::msSinceProcessStart());

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1 && (lstrcmpiW(argv[1], L"--register") == 0 || lstrcmpiW(argv[1], L"--unregister") == 0)) {
        bool reg = lstrcmpiW(argv[1], L"--register") == 0;
        bool quiet = argc > 2 && lstrcmpiW(argv[2], L"--quiet") == 0;
        LocalFree(argv);
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        int rc = reg ? kt::registerApp(quiet) : kt::unregisterApp(quiet);
        CoUninitialize();
        return rc;
    }
    int rc = kt::runViewer(inst, argv && argc > 1 ? argv[1] : nullptr);
    if (argv) LocalFree(argv);
    return rc;
}
