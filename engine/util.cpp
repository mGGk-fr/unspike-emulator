// util.cpp - logging, clocks, sleeping, string conversion.
#include <windows.h>

#include <cstdarg>
#include <cstdio>

#include <algorithm>

#include "unspike.h"

namespace unspike {
int g_verbose = 0;
static std::mutex g_log_mu;

void logf(const char* fmt, ...) {
    std::lock_guard lk(g_log_mu);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
}

void fatal(const char* fmt, ...) {
    {
        std::lock_guard lk(g_log_mu);
        fputs("[unspike] FATAL: ", stderr);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
        fputc('\n', stderr);
        fflush(stderr);
    }
    ExitProcess(127);
}

static double qpc_ns_per_tick() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return 1e9 / double(f.QuadPart);
}

u64 mono_ns() {
    static const double k = qpc_ns_per_tick();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return u64(double(c.QuadPart) * k);
}

u64 realtime_ns() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    u64 t = (u64(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;  // 100 ns since 1601
    return (t - 116444736000000000ULL) * 100;
}

// Sleeps of a few hundred microseconds are common in the guest (bus polling):
// a high-resolution waitable timer keeps them within ~0.1 ms, like Linux's
// own nanosleep slack, without spinning (which cost a core in total).
void sleep_ns(u64 ns) {
    if (ns == 0) {
        SwitchToThread();
        return;
    }
    static thread_local HANDLE timer = CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -std::max<s64>(1, s64(ns / 100));
    if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer, INFINITE);
        return;
    }
    Sleep(DWORD((ns + 999999) / 1000000));
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
}  // namespace unspike
