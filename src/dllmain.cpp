// Flick.dll：给 Python 启动器（python/flick.pyw）用 ctypes 加载。
// 窗口、解码、渲染全是 Flick.exe 同一份代码，只是宿主进程换成了 pythonw.exe——
// 不用运行陌生 exe，也不需要管理员权限。
#include <objbase.h>
#include <shobjidl.h>

#include <string>

#include "common.h"
#include "entry.h"
#include "register.h"
#include "trace.h"

namespace {

// exe 版靠清单声明这些；DLL 没有自己的清单，只能在建窗口前用 API 补上。
void prepareHostProcess() {
    // 每显示器 DPI v2（与 app.manifest 一致）。pythonw.exe 的清单没声明 DPI，这里设置会生效。
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // 任务栏单独成组、显示 Flick 图标，不和其他 Python 窗口挤在一起
    SetCurrentProcessExplicitAppUserModelID(L"Flick.Viewer");
}

}  // namespace

extern "C" {

// 版本号，启动器用来确认 DLL 与脚本匹配
__declspec(dllexport) int flick_api_version() { return 1; }

// 看图。path 可为 nullptr（弹打开对话框）。阻塞到窗口关闭，返回退出码。
__declspec(dllexport) int flick_run(const wchar_t* path) {
    kt::traceInit();
    kt::trace(L"--- start (dll), flick_run at %.1f ms", kt::msSinceProcessStart());
    prepareHostProcess();
    return kt::runViewer(kt::selfModule(), path);
}

// 文件关联（只写 HKCU）。command 是双击图片时执行的完整命令行，含 "%1"。
__declspec(dllexport) int flick_register(const wchar_t* command, int quiet) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int rc = kt::registerApp(quiet != 0, command ? std::wstring(command) : std::wstring());
    CoUninitialize();
    return rc;
}

__declspec(dllexport) int flick_unregister(int quiet) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int rc = kt::unregisterApp(quiet != 0);
    CoUninitialize();
    return rc;
}

}  // extern "C"
