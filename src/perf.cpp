// perf.cpp - the performance monitor: see perf.h. One JSON object per line:
//
//   {"hdr":1, ...}                     the run: version, game, CPU, RAM
//   {"t":12, ...}                      every second: the numbers of that second
//
// A second's line: t (s since start), wall (Unix ms, to line up with the Visual
// Pinball connector's own file), the screen (fps, frame times, hitches: frames
// more than 50 ms after the previous one, the share of the second the screen
// waited on the guest, ring kB and GL commands per frame), the process (cores of
// CPU, private / working set MB, page faults, read / written MB, GPU 3D % and
// dedicated GPU MB), the machine (busy share of all cores, available MB), the
// counters of perf.h, the 15 busiest thread groups (CPU ms; threads with one
// name are one group) and the 12 syscalls that took the most time (calls, ms).
// "vpx" holds Visual Pinball's process numbers while it runs.
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <intrin.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "perf.h"
#include "unspike.h"
#include "version.h"

#pragma comment(lib, "pdh.lib")

namespace unspike::perf {
bool g_on = false;
std::atomic<u64> g_ctr[COUNTERS];

namespace {
constexpr u32 NSYS = 512;
std::atomic<u64> g_sys_n[NSYS], g_sys_t[NSYS];  // calls, QPC ticks
u32 sys_slot(u32 nr) { return nr < 500 ? nr : nr == 0xf0002 ? 510 : nr == 0xf0005 ? 511 : 509; }
double g_qpc_ms = 0;  // ms per QPC tick

struct FrameRec {
    u64 at;
    u32 ring, cmds;
    u64 waited;
};
std::mutex g_fmu;
std::vector<FrameRec> g_frames;  // since the last sample

FILE* g_out = nullptr;
std::string g_game;

void put(std::string& s, const char* fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n > 0) s.append(b, size_t(std::min(n, int(sizeof b) - 1)));
}
std::string jstr(const std::string& v) {
    std::string o = "\"";
    for (unsigned char c : v) {
        if (c == '"' || c == '\\') o += '\\', o += char(c);
        else if (c < 0x20) put(o, "\\u%04x", c);
        else o += char(c);
    }
    return o + "\"";
}
u64 ft(const FILETIME& f) { return u64(f.dwHighDateTime) << 32 | f.dwLowDateTime; }

const char* sys_name(u32 slot) {
    switch (slot) {
#define N(n, s) case n: return #s;
    N(1, exit) N(3, read) N(4, write) N(5, open) N(6, close) N(10, unlink) N(19, lseek) N(20, getpid) N(33, access)
    N(37, kill) N(42, pipe) N(45, brk) N(54, ioctl) N(78, gettimeofday) N(85, readlink) N(91, munmap) N(120, clone)
    N(125, mprotect) N(140, _llseek) N(142, _newselect) N(146, writev) N(158, sched_yield) N(162, nanosleep)
    N(163, mremap) N(168, poll) N(172, prctl) N(174, rt_sigaction) N(175, rt_sigprocmask) N(177, rt_sigtimedwait)
    N(180, pread64) N(181, pwrite64) N(192, mmap2) N(195, stat64) N(196, lstat64) N(197, fstat64) N(220, madvise)
    N(221, fcntl64) N(224, gettid) N(240, futex) N(256, set_tid_address) N(257, timer_create)
    N(258, timer_settime) N(259, timer_gettime) N(263, clock_gettime) N(265, clock_nanosleep) N(268, tgkill)
    N(289, send) N(290, sendto) N(291, recv) N(292, recvfrom) N(322, openat) N(327, fstatat64) N(356, eventfd2)
    N(510, cacheflush) N(511, set_tls)
#undef N
    default: return nullptr;
    }
}

// ---- threads: CPU per thread group, by the Windows thread description
using NtQIT = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
struct ThreadSlot {
    HANDLE h = nullptr;
    u64 last = 0;      // CPU cycles (QueryThreadCycleTime: TSC ticks, not 15.6 ms quanta)
    bool seen = false;
    std::string module;  // of its start address, looked up once
};
std::map<DWORD, ThreadSlot> g_thr;

std::string start_module(HANDLE h) {
    static auto q = reinterpret_cast<NtQIT>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    void* start = nullptr;
    if (!q || q(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof start, nullptr) != 0 || !start) return "?";
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(start), &m))
        return "?";
    wchar_t p[MAX_PATH];
    const DWORD n = GetModuleFileNameW(m, p, MAX_PATH);
    std::wstring s(p, n);
    return narrow(s.substr(s.find_last_of(L"\\/") + 1));
}

// a thread's group: its description without the guest tid ("guest Main [1003]" -> "guest Main"),
// else "(unnamed) <module of its start address>" (the GPU driver's, ANGLE's, the CRT's threads)
std::string group_of(ThreadSlot& t) {
    PWSTR d = nullptr;
    std::wstring s;
    if (SUCCEEDED(GetThreadDescription(t.h, &d)) && d) {
        s = d;
        LocalFree(d);
    }
    if (s.empty()) {
        if (t.module.empty()) t.module = start_module(t.h);
        return "(unnamed) " + t.module;
    }
    if (const size_t b = s.rfind(L" ["); b != std::wstring::npos && s.back() == L']') s.resize(b);
    return narrow(s);
}

struct Group {
    u64 cpu = 0;  // cycles
    int n = 0;
};
std::map<std::string, Group> sample_threads() {
    std::map<std::string, Group> out;
    for (auto& [tid, s] : g_thr) s.seen = false;
    // this process's threads only (a Toolhelp snapshot lists the whole system's: ~70 ms a second)
    using NtGNT = LONG(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, HANDLE*);
    static auto next = reinterpret_cast<NtGNT>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtGetNextThread"));
    if (!next) return out;
    HANDLE cur = nullptr;
    for (HANDLE nh; next(GetCurrentProcess(), cur, THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, 0, 0,
                         &nh) == 0;) {
        if (cur) CloseHandle(cur);
        cur = nh;
        ThreadSlot& s = g_thr[GetThreadId(nh)];
        if (!s.h) DuplicateHandle(GetCurrentProcess(), nh, GetCurrentProcess(), &s.h, 0, FALSE, DUPLICATE_SAME_ACCESS);
        if (!s.h) continue;
        ULONG64 now = 0;
        if (!QueryThreadCycleTime(s.h, &now)) continue;
        Group& g = out[group_of(s)];
        g.cpu += now >= s.last ? now - s.last : 0;
        s.last = now;
        // an ended thread is still listed while a handle (ours) holds it: its last cycles counted, let it go
        DWORD code = 0;
        if (GetExitCodeThread(s.h, &code) && code != STILL_ACTIVE) continue;
        g.n++;
        s.seen = true;
    }
    if (cur) CloseHandle(cur);
    for (auto it = g_thr.begin(); it != g_thr.end();) {  // threads that ended
        if (!it->second.seen) {
            if (it->second.h) CloseHandle(it->second.h);
            it = g_thr.erase(it);
        } else {
            ++it;
        }
    }
    return out;
}

// ---- Visual Pinball's process, while it runs
struct Other {
    HANDLE h = nullptr;
    DWORD pid = 0;
    u64 cpu_last = 0;
    u64 look_at = 0;  // when to look for it again (ns)
};
Other g_vpx;

void find_vpx(u64 now) {
    if (g_vpx.h) {
        if (WaitForSingleObject(g_vpx.h, 0) != WAIT_OBJECT_0) return;
        CloseHandle(g_vpx.h);
        g_vpx = Other{};
    }
    if (now < g_vpx.look_at) return;
    g_vpx.look_at = now + 2000000000ULL;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe{sizeof pe};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (_wcsnicmp(pe.szExeFile, L"VPinballX", 9) == 0) {
            g_vpx.h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pe.th32ProcessID);
            if (g_vpx.h) {
                g_vpx.pid = pe.th32ProcessID;
                FILETIME c, e, k, u;
                if (GetProcessTimes(g_vpx.h, &c, &e, &k, &u)) g_vpx.cpu_last = ft(k) + ft(u);
            }
            break;
        }
    CloseHandle(snap);
}

// ---- GPU, per process: the "GPU Engine" and "GPU Process Memory" counters
struct Gpu {
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER eng = nullptr, mem = nullptr;
    bool ok = false;
    std::vector<BYTE> buf;
    void init() {
        if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) return;
        ok = PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &eng) == ERROR_SUCCESS &&
             PdhAddEnglishCounterW(q, L"\\GPU Process Memory(*)\\Dedicated Usage", 0, &mem) == ERROR_SUCCESS;
        if (ok) PdhCollectQueryData(q);
    }
    // sums, over the instances of pid (pid_<n>_...) whose name holds `kind` (nullptr: all)
    struct Read {
        std::map<DWORD, double> d3, vdec, mb;
    };
    void sum(PDH_HCOUNTER c, const std::vector<DWORD>& pids, const wchar_t* kind, std::map<DWORD, double>& out,
             double scale) {
        DWORD bytes = 0, n = 0;
        if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &n, nullptr) != PDH_MORE_DATA)
            return;
        buf.resize(bytes);
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
        if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &n, items) != ERROR_SUCCESS)
            return;
        for (DWORD i = 0; i < n; i++) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
                continue;
            const wchar_t* name = items[i].szName;
            if (wcsncmp(name, L"pid_", 4) != 0) continue;
            const DWORD pid = wcstoul(name + 4, nullptr, 10);
            if (std::find(pids.begin(), pids.end(), pid) == pids.end()) continue;
            if (kind && !wcsstr(name, kind)) continue;
            out[pid] += items[i].FmtValue.doubleValue * scale;
        }
    }
    Read read(const std::vector<DWORD>& pids) {
        Read r;
        if (!ok || PdhCollectQueryData(q) != ERROR_SUCCESS) return r;
        sum(eng, pids, L"engtype_3D", r.d3, 1);
        sum(eng, pids, L"engtype_VideoDecode", r.vdec, 1);
        sum(mem, pids, nullptr, r.mb, 1.0 / 1048576);
        return r;
    }
};

// ---- the sampler
void sampler() {
    name_this_thread(L"host perf");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);  // on time even when the cores are full
    Gpu gpu;
    gpu.init();
    const u64 t0 = mono_ns();
    u64 last = t0, last_frame_at = 0, ctr_last[COUNTERS] = {}, sys_n_last[NSYS] = {}, sys_t_last[NSYS] = {};
    u64 cpu_last = 0, pf_last = 0, rd_last = 0, wr_last = 0, idle_last = 0, tot_last = 0;
    const DWORD me = GetCurrentProcessId();
    std::vector<FrameRec> frames;
    u64 tsc_last = __rdtsc();
    for (u64 tick = 1;; tick++) {
        const u64 due = t0 + tick * 1000000000ULL, now0 = mono_ns();
        if (due > now0) sleep_ns(due - now0);
        const u64 now = mono_ns(), tsc = __rdtsc();
        const double dt = (now - last) / 1e9;
        const double tsc_per_ms = (tsc - tsc_last) / (dt * 1000);  // the thread cycle counts' unit
        last = now;
        tsc_last = tsc;
        u64 c_thr = 0, c_gpu = 0;  // the monitor's own cost, QPC ticks
        const u64 t_sample = ticks();
        std::string s;
        FILETIME wall;
        GetSystemTimeAsFileTime(&wall);
        put(s, "{\"t\":%llu,\"wall\":%llu", tick, (ft(wall) - 116444736000000000ULL) / 10000);

        // the screen
        {
            std::lock_guard lk(g_fmu);
            frames.swap(g_frames);
        }
        if (!frames.empty() || last_frame_at) {
            std::vector<double> iv;
            u64 waited = 0, ring = 0, cmds = 0;
            u32 ring_max = 0;
            std::string hitches;
            for (auto& f : frames) {
                if (last_frame_at) {
                    const double ms = (f.at - last_frame_at) / 1e6;
                    iv.push_back(ms);
                    if (ms > 50) put(hitches, "%s[%.2f,%.0f]", hitches.empty() ? "" : ",", (f.at - t0) / 1e9, ms);
                }
                last_frame_at = f.at;
                waited += f.waited;
                ring += f.ring;
                cmds += f.cmds;
                ring_max = std::max(ring_max, f.ring);
            }
            // no frame at all this second: the gap so far is a hitch in progress
            if (frames.empty()) iv.push_back((now - last_frame_at) / 1e6);
            std::sort(iv.begin(), iv.end());
            auto pct = [&](double p) { return iv.empty() ? 0.0 : iv[std::min(iv.size() - 1, size_t(p * iv.size()))]; };
            double avg = 0;
            for (double v : iv) avg += v;
            avg = iv.empty() ? 0 : avg / iv.size();
            const size_t nf = frames.size();
            put(s, ",\"fps\":%.1f,\"ft\":{\"avg\":%.1f,\"p50\":%.1f,\"p95\":%.1f,\"max\":%.1f},\"hitch\":[%s]", nf / dt,
                avg, pct(0.5), pct(0.95), iv.empty() ? 0.0 : iv.back(), hitches.c_str());
            // (a frame after a long pause brings all of the pause's waiting: at most the whole second)
            put(s, ",\"wait\":%.2f,\"ring_kb\":%.0f,\"ring_kb_max\":%.0f,\"cmds\":%.0f", std::min(1.0, waited / 1e9 / dt),
                nf ? ring / 1024.0 / nf : 0.0, ring_max / 1024.0, nf ? double(cmds) / nf : 0.0);
            frames.clear();
        }

        // the process and the machine
        FILETIME c, e, k, u, si, sk, su;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        const u64 cpu = ft(k) + ft(u);
        PROCESS_MEMORY_COUNTERS_EX pm{};
        pm.cb = sizeof pm;
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm);
        IO_COUNTERS io{};
        GetProcessIoCounters(GetCurrentProcess(), &io);
        GetSystemTimes(&si, &sk, &su);
        const u64 idle = ft(si), tot = ft(sk) + ft(su);  // kernel time includes idle
        MEMORYSTATUSEX ms{sizeof ms};
        GlobalMemoryStatusEx(&ms);
        if (cpu_last) {
            put(s, ",\"cpu\":%.2f,\"priv_mb\":%.0f,\"ws_mb\":%.0f,\"pf\":%.0f,\"rd_mb\":%.1f,\"wr_mb\":%.1f",
                (cpu - cpu_last) / 1e7 / dt, pm.PrivateUsage / 1048576.0, pm.WorkingSetSize / 1048576.0,
                (pm.PageFaultCount - pf_last) / dt, (io.ReadTransferCount - rd_last) / 1048576.0 / dt,
                (io.WriteTransferCount - wr_last) / 1048576.0 / dt);
            put(s, ",\"sys_busy\":%.2f,\"avail_mb\":%.0f",
                tot > tot_last ? 1.0 - double(idle - idle_last) / double(tot - tot_last) : 0.0,
                ms.ullAvailPhys / 1048576.0);
        }
        cpu_last = cpu;
        pf_last = pm.PageFaultCount;
        rd_last = io.ReadTransferCount;
        wr_last = io.WriteTransferCount;
        idle_last = idle;
        tot_last = tot;

        // Visual Pinball, and the GPU of both
        find_vpx(now);
        std::vector<DWORD> pids = {me};
        if (g_vpx.h) pids.push_back(g_vpx.pid);
        const u64 g0 = ticks();
        const Gpu::Read gr = gpu.read(pids);
        c_gpu = ticks() - g0;
        if (gpu.ok)
            put(s, ",\"gpu3d\":%.1f,\"gpu_vdec\":%.1f,\"gpu_mb\":%.0f", gr.d3.count(me) ? gr.d3.at(me) : 0.0,
                gr.vdec.count(me) ? gr.vdec.at(me) : 0.0, gr.mb.count(me) ? gr.mb.at(me) : 0.0);
        if (g_vpx.h) {
            FILETIME vc, ve, vk, vu;
            PROCESS_MEMORY_COUNTERS_EX vm{};
            vm.cb = sizeof vm;
            if (GetProcessTimes(g_vpx.h, &vc, &ve, &vk, &vu) &&
                GetProcessMemoryInfo(g_vpx.h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&vm), sizeof vm)) {
                const u64 vcpu = ft(vk) + ft(vu);
                put(s, ",\"vpx\":{\"pid\":%lu,\"cpu\":%.2f,\"priv_mb\":%.0f,\"ws_mb\":%.0f", g_vpx.pid,
                    (vcpu - g_vpx.cpu_last) / 1e7 / dt, vm.PrivateUsage / 1048576.0, vm.WorkingSetSize / 1048576.0);
                if (gpu.ok)
                    put(s, ",\"gpu3d\":%.1f,\"gpu_mb\":%.0f", gr.d3.count(g_vpx.pid) ? gr.d3.at(g_vpx.pid) : 0.0,
                        gr.mb.count(g_vpx.pid) ? gr.mb.at(g_vpx.pid) : 0.0);
                s += '}';
                g_vpx.cpu_last = vcpu;
            }
        }

        // counters
        static const char* cname[COUNTERS] = {"inval", "inval_kb", "thr_new", "thr_reuse", "zero_mb", "mmap_mb", "view_mb"};
        static const double cdiv[COUNTERS] = {1, 1024, 1, 1, 1048576, 1048576, 1048576};
        s += ",\"ctr\":{";
        for (int i = 0; i < COUNTERS; i++) {
            const u64 v = g_ctr[i].load(std::memory_order_relaxed);
            put(s, "%s\"%s\":%.6g", i ? "," : "", cname[i], (v - ctr_last[i]) / cdiv[i]);
            ctr_last[i] = v;
        }
        s += '}';

        // threads
        {
            const u64 h0 = ticks();
            auto groups = sample_threads();
            c_thr = ticks() - h0;
            std::vector<std::pair<std::string, Group>> v(groups.begin(), groups.end());
            std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second.cpu > b.second.cpu; });
            s += ",\"thr\":[";
            for (size_t i = 0; i < v.size() && i < 15; i++) {
                if (v[i].second.cpu == 0 && i) break;
                put(s, "%s[%s,%.1f,%d]", i ? "," : "", jstr(v[i].first).c_str(), v[i].second.cpu / tsc_per_ms / dt,
                    v[i].second.n);
            }
            put(s, "],\"nthr\":%zu", g_thr.size());
        }

        // syscalls
        {
            struct Sc { u32 slot; u64 n, t; };
            std::vector<Sc> v;
            u64 total_n = 0;
            for (u32 i = 0; i < NSYS; i++) {
                const u64 n = g_sys_n[i].load(std::memory_order_relaxed), t = g_sys_t[i].load(std::memory_order_relaxed);
                if (n != sys_n_last[i]) v.push_back({i, n - sys_n_last[i], t - sys_t_last[i]}), total_n += n - sys_n_last[i];
                sys_n_last[i] = n;
                sys_t_last[i] = t;
            }
            std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.t > b.t; });
            put(s, ",\"sysn\":%llu,\"sys\":[", total_n);
            for (size_t i = 0; i < v.size() && i < 12; i++) {
                const char* n = sys_name(v[i].slot);
                char nb[24];
                if (!n) { snprintf(nb, sizeof nb, "nr%u", v[i].slot); n = nb; }
                put(s, "%s[\"%s\",%llu,%.1f]", i ? "," : "", n, v[i].n, v[i].t * g_qpc_ms / dt);
            }
            s += ']';
        }
        put(s, ",\"self\":{\"thr\":%.1f,\"gpu\":%.1f,\"all\":%.1f}", c_thr * g_qpc_ms, c_gpu * g_qpc_ms,
            (ticks() - t_sample) * g_qpc_ms);
        s += "}\n";
        fputs(s.c_str(), g_out);
        fflush(g_out);
    }
}
}  // namespace

u64 ticks() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return u64(c.QuadPart);
}

void syscall_done(u32 nr, u64 t0) {
    const u32 s = sys_slot(nr);
    g_sys_n[s].fetch_add(1, std::memory_order_relaxed);
    g_sys_t[s].fetch_add(ticks() - t0, std::memory_order_relaxed);
}

void frame(u32 ring_bytes, u32 cmds, u64 waited_ns) {
    if (!g_on) return;
    const u64 now = mono_ns();
    std::lock_guard lk(g_fmu);
    g_frames.push_back({now, ring_bytes, cmds, waited_ns});
}

void name_this_thread(const std::wstring& name) { SetThreadDescription(GetCurrentThread(), name.c_str()); }
void name_thread(void* handle, const std::wstring& name) {
    if (handle) SetThreadDescription(static_cast<HANDLE>(handle), name.c_str());
}

bool start(const std::wstring& path, const std::string& game) {
    g_out = _wfopen(path.c_str(), L"wb");
    if (!g_out) {
        logf("[perf] cannot write %s\n", narrow(path).c_str());
        return false;
    }
    g_game = game;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_qpc_ms = 1000.0 / double(f.QuadPart);
    int r[4];
    char brand[49] = {};
    for (int i = 0; i < 3; i++) {
        __cpuid(r, int(0x80000002 + i));
        memcpy(brand + i * 16, r, 16);
    }
    MEMORYSTATUSEX ms{sizeof ms};
    GlobalMemoryStatusEx(&ms);
    FILETIME wall;
    GetSystemTimeAsFileTime(&wall);
    std::string s;
    put(s, "{\"hdr\":1,\"version\":\"%s\",\"jit\":\"%s\",\"game\":%s,\"cpu\":%s,\"ncpu\":%lu,\"ram_mb\":%.0f,\"wall\":%llu}\n",
        UNSPIKE_VERSION, S2_JIT_NAME, jstr(game).c_str(), jstr(brand).c_str(), GetActiveProcessorCount(ALL_PROCESSOR_GROUPS),
        ms.ullTotalPhys / 1048576.0, (ft(wall) - 116444736000000000ULL) / 10000);
    fputs(s.c_str(), g_out);
    fflush(g_out);
    g_on = true;
    std::thread(sampler).detach();
    logf("[perf] writing %s\n", narrow(path).c_str());
    return true;
}

}  // namespace unspike::perf
