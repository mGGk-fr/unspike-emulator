// proc.cpp - the synthesised /proc files the guest reads, and the volatile
// file systems (/sys, /tmp, /run, /dev/shm) prepared at start.
//
// /proc: only what the inventory showed the game touching, shaped like the
// WSL reference saw it (a generic Linux /proc with the host's memory).
// /sys: a writable tmpfs pre-filled with the i.MX6 nodes the game reads,
// with the values of spike2-vpx's run_game.sh (MIT, (c) A. J. Bergh; after
// D. Vanderburgh's pinball-asset-decryptor) - see the comments there for why
// each value is what it is (soc_id i.MX6Q, mains frequency in centi-hertz,
// in_power_input a fault flag).
#include <windows.h>

#include <cstdio>
#include <filesystem>

#include "unspike.h"

namespace unspike {
static std::string maps(Process& p) {
    std::string out;
    char line[128];
    u32 start = 0;
    int cur = -1;
    auto flush = [&](u32 end) {
        if (cur < 0) return;
        const char* name = (start <= Memory::STACK_TOP - 1 && Memory::STACK_TOP - 1 < end) ? "[stack]"
                         : start == 0xffff0000 ? "[vectors]" : "";
        snprintf(line, sizeof line, "%08x-%08x %c%c%cp 00000000 00:00 0          %s\n", start, end,
                 (cur & P_R) ? 'r' : '-', (cur & P_W) ? 'w' : '-', (cur & P_X) ? 'x' : '-', name);
        out += line;
    };
    std::lock_guard lk(p.mem.mu);
    for (u64 a = 0; a < (1ULL << 32); a += PAGE) {
        const u32 g = u32(a);
        const int v = p.mem.mapped(g) ? p.mem.page_prot(g) : -1;
        if (v != cur) {
            flush(g);
            cur = v;
            start = g;
        }
    }
    flush(0xffffffff);
    return out;
}

void install_proc(Process& p, const std::vector<std::string>& argv) {
    std::string cmdline;
    for (auto& a : argv) cmdline += a + '\0';
    // pthread_setname_np for another thread: /proc/self/task/<tid>/comm (or /proc/<pid>/task/...)
    p.vfs.proc_write = [&p](const std::string& c, const std::string& data) {
        const size_t t = c.find("/task/");
        if (t == std::string::npos || c.size() < 5 || c.compare(c.size() - 5, 5, "/comm") != 0) return;
        std::string n = data.substr(0, 15);
        while (!n.empty() && (n.back() == '\n' || n.back() == '\0')) n.pop_back();
        p.set_thread_name(u32(strtoul(c.c_str() + t + 6, nullptr, 10)), n);
    };
    p.vfs.proc_gen = [&p, cmdline](const std::string& c, std::string& out) -> bool {
        auto self = [&](const char* tail) {
            return c == std::string("/proc/self/") + tail || c == "/proc/" + std::to_string(p.pid) + "/" + tail;
        };
        if (self("maps")) { out = maps(p); return true; }
        if (self("cmdline")) { out = cmdline; return true; }
        if (self("comm")) { out = "game\n"; return true; }
        if (c.rfind("/proc/self/task/", 0) == 0 && c.size() > 5 && c.compare(c.size() - 5, 5, "/comm") == 0) {
            const std::string n = p.thread_name(u32(strtoul(c.c_str() + 16, nullptr, 10)));
            out = (n.empty() ? "game" : n) + "\n";
            return true;
        }
        if (c == "/proc/meminfo") {  // the host's memory, as the reference saw WSL's
            MEMORYSTATUSEX ms{sizeof ms};
            GlobalMemoryStatusEx(&ms);
            char b[512];
            snprintf(b, sizeof b,
                     "MemTotal:       %8llu kB\nMemFree:        %8llu kB\nMemAvailable:   %8llu kB\n"
                     "Buffers:               0 kB\nCached:                0 kB\nSwapCached:            0 kB\n"
                     "SwapTotal:             0 kB\nSwapFree:              0 kB\n",
                     ms.ullTotalPhys / 1024, ms.ullAvailPhys / 1024, ms.ullAvailPhys / 1024);
            out = b;
            return true;
        }
        if (c == "/proc/stat") {
            const u64 t = mono_ns() / 10000000ULL;
            char b[256];
            out.clear();
            snprintf(b, sizeof b, "cpu  %llu 0 %llu %llu 0 0 0 0 0 0\n", t, t / 4, t * 2);
            out += b;
            for (int i = 0; i < 4; i++) {
                snprintf(b, sizeof b, "cpu%d %llu 0 %llu %llu 0 0 0 0 0 0\n", i, t / 4, t / 16, t / 2);
                out += b;
            }
            snprintf(b, sizeof b, "intr 0\nctxt 0\nbtime %llu\nprocesses 1\nprocs_running 1\nprocs_blocked 0\n",
                     realtime_ns() / 1000000000ULL - mono_ns() / 1000000000ULL);
            out += b;
            return true;
        }
        if (c == "/proc/cpuinfo") {
            out.clear();
            for (int i = 0; i < 4; i++)
                out += "processor\t: " + std::to_string(i) +
                       "\nmodel name\t: ARMv7 Processor rev 10 (v7l)\nBogoMIPS\t: 7.54\n"
                       "Features\t: half thumb fastmult vfp edsp neon vfpv3 tls vfpd32 \n"
                       "CPU implementer\t: 0x41\nCPU architecture: 7\nCPU variant\t: 0x2\nCPU part\t: 0xc09\n"
                       "CPU revision\t: 10\n\n";
            out += "Hardware\t: Freescale i.MX6 Quad/DualLite (Device Tree)\nRevision\t: 0000\nSerial\t\t: 0000000000000000\n";
            return true;
        }
        if (c == "/proc/sys/vm/overcommit_memory") { out = "0\n"; return true; }
        return false;
    };
}

// Empty the volatile directories (in the upper layer, or in their own
// directory: whole, then) and pre-fill /sys.
// An own directory is wiped only if UnSpike made it (it holds the marker) or
// it is empty: a wrong --volatile must never delete someone's files.
bool prepare_volatile(const std::wstring& dir, int mains_hz, bool own_dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path u(dir);
    if (own_dir) {
        const fs::path marker = u / ".unspike-volatile";
        if (fs::exists(u, ec) && !fs::is_empty(u, ec) && !fs::exists(marker, ec)) return false;
        fs::remove_all(u, ec);
        fs::create_directories(u / "dump", ec);
        fs::create_directories(u / "tmp", ec);
        if (FILE* f = _wfopen(marker.c_str(), L"wb")) fclose(f);
    }
    for (const char* d : {"sys", "run", "dev/shm", "var/volatile/tmp"}) fs::remove_all(u / d, ec);
    auto put = [&](const char* rel, const std::string& v) {
        const fs::path p = u / "sys" / rel;
        fs::create_directories(p.parent_path(), ec);
        FILE* f = _wfopen(p.c_str(), L"wb");
        if (f) { fwrite(v.data(), 1, v.size(), f); fclose(f); }
    };
    put("devices/soc0/soc_id", "i.MX6Q\n");
    put("devices/soc0/revision", "1.2\n");
    put("devices/soc0/machine", "Freescale i.MX6 Quad/DualLite (Device Tree)\n");
    put("fsl_otp/HW_OCOTP_CFG0", "0x12345678\n");
    put("fsl_otp/HW_OCOTP_CFG1", "0x9abcdef0\n");
    put("fsl_otp/HW_OCOTP_MAC0", "0x00001122\n");
    put("fsl_otp/HW_OCOTP_MAC1", "0x33445566\n");
    put("class/backlight/backlight_lvds.28/brightness", "7\n");
    put("class/backlight/backlight_lvds.28/max_brightness", "7\n");
    put("class/backlight/backlight_lvds.28/actual_brightness", "7\n");
    put("bus/iio/devices/iio:device0/in_power_frequency", std::to_string(mains_hz * 100) + "\n");
    put("bus/iio/devices/iio:device0/in_power_input", "0\n");
    put("class/gpio/export", "");
    fs::create_directories(u / "sys/class/net", ec);
    fs::create_directories(u / "dev/shm", ec);
    fs::create_directories(u / "run", ec);
    fs::create_directories(u / "var/volatile/tmp", ec);
    return true;
}
}  // namespace unspike
