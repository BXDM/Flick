#include "trace.h"

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

#include "common.h"

namespace kt {
namespace {
FILE* g_file = nullptr;
std::mutex g_mu;
double g_qpcToMs = 0;
}  // namespace

void traceInit() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpcToMs = 1000.0 / double(f.QuadPart);

    wchar_t v[8] = {};
    if (GetEnvironmentVariableW(L"FLICK_TRACE", v, 8) == 0 || v[0] == L'0') return;
    wchar_t tmp[MAX_PATH + 1];
    DWORD n = GetTempPathW(MAX_PATH + 1, tmp);
    if (n == 0 || n > MAX_PATH) return;
    std::wstring path = std::wstring(tmp) + L"flick-trace.log";
    g_file = _wfopen(path.c_str(), L"a, ccs=UTF-8");
}

bool traceOn() { return g_file != nullptr; }

void trace(const wchar_t* fmt, ...) {
    if (!g_file) return;
    std::lock_guard<std::mutex> lk(g_mu);
    fwprintf(g_file, L"[%9.1f] ", msSinceProcessStart());
    va_list ap;
    va_start(ap, fmt);
    vfwprintf(g_file, fmt, ap);
    va_end(ap);
    fputwc(L'\n', g_file);
    fflush(g_file);
}

double nowMs() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * g_qpcToMs;
}

double msSinceProcessStart() {
    FILETIME created, exited, kernel, user, now;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return 0;
    GetSystemTimePreciseAsFileTime(&now);
    ULARGE_INTEGER a, b;
    a.LowPart = created.dwLowDateTime;
    a.HighPart = created.dwHighDateTime;
    b.LowPart = now.dwLowDateTime;
    b.HighPart = now.dwHighDateTime;
    return double(b.QuadPart - a.QuadPart) / 10000.0;
}

}  // namespace kt
