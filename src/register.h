// 文件关联（只写当前用户 HKCU，不需要管理员）：
//   Flick.exe --register     注册到"打开方式"和"设置 → 默认应用"候选
//   Flick.exe --unregister   全部撤销
//   python flick.pyw --register / --unregister   Python 版同理
//   后面加 --quiet 不弹任何对话框
// Win10 不允许程序自己把自己设为默认，最后一步由用户在"默认应用"里选，或"打开方式 → 始终使用"。
#pragma once

#include <string>

namespace kt {

// 返回进程退出码；quiet = 不弹对话框（脚本/安装时用）。
// openCommand 为空时用本 exe；Python 版传 "pythonw.exe" -I -S "flick.pyw" "%1"。
int registerApp(bool quiet = false, const std::wstring& openCommand = {});
int unregisterApp(bool quiet = false);

}  // namespace kt
