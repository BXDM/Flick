// Flick.exe（main.cpp）和 Flick.dll（dllmain.cpp）共用的入口：两者走完全相同的代码路径。
#pragma once

#include <windows.h>

namespace kt {

// arg：命令行第一个参数（图片路径，可相对），nullptr/空 = 弹打开对话框。返回退出码。
int runViewer(HINSTANCE module, const wchar_t* arg);

}  // namespace kt
