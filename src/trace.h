// 性能打点。设置环境变量 FLICK_TRACE=1 后追加写入 %TEMP%\flick-trace.log，否则全部是空操作。
#pragma once

namespace kt {

void traceInit();
bool traceOn();
void trace(const wchar_t* fmt, ...);
double nowMs();                // QPC 单调时钟
double msSinceProcessStart();  // 以进程创建时间为零点（含加载器耗时）

}  // namespace kt
