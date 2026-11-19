// 文件关联（只写当前用户 HKCU，不需要管理员）：
//   Flick.exe --register     注册到"打开方式"和"设置 → 默认应用"候选
//   Flick.exe --unregister   全部撤销
// Win10 不允许程序自己把自己设为默认，最后一步由用户在"默认应用"里选，或"打开方式 → 始终使用"。
#pragma once

namespace kt {

int registerApp();    // 返回进程退出码
int unregisterApp();

}  // namespace kt
