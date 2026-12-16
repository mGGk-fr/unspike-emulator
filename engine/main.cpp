// main.cpp - unspike command line.
//
//   unspike --tar <guest tree.tar>                  root file system (development), or
//           --card <card.raw> --root-part N        the card's own OS partition (ext4) at /
//         [--boot-part N]                          its boot partition (FAT) at /mnt/boot
//         [--part N:<dir>:<guest path>]...         an ext4 partition of the card, read in place
//         [--overlay <host dir>:<guest path>]...   a host directory, read-only (UnSpike's guest libraries)
//         [--upper <host dir>]                     writable layer (persistence: the machine's NVRAM)
//         [--volatile <host dir>]                  /tmp, /run, /dev/shm, /sys, /dump: wiped at start
//         [--null-dev <guest path>]...             extra inert /dev nodes
//         [--display]                              the screen: a window replaying the game's GL
//                                                  (guest libGLESv2 = spike2-vpx's glbridge)
//         [--splash]                               with --display: "Powered by" UnSpike, then a
//                                                  short fade into the live game frames
//         [--shot <file.bmp> [--shot-at <s>]]      with --display: one frame, stats panel on, written
//                                                  <s> seconds (default 60) after the screen opened
//         [--shot-press <function>@<s>,...]        with --shot: cabinet keys pressed on the way (start@40)
//         [--shot-ctl <dir>]                       with --display: stats panel on, driven by <dir>\cmd.txt
//                                                  (press <function> [ms] / shot <name>: <dir>\<name>.bmp)
//         [--title <text>]                         with --display: the game, at the top of the screen's guide
//         [--switches <function>=<ids>,...]        the cabinet's buttons on the keyboard: which of the
//                                                  title's switch ids each function is (compat/roms.ini)
//         [--keys <function>=<vk>,...]             which key presses it (default: keys.h)
//         [--perf <file.jsonl>]                    the performance monitor: one line of numbers a
//                                                  second (perf.h; UNSPIKE_PERF=<file> does the same)
//         [--strace] [-v] [--cwd <guest dir>] [--env K=V]... [--clearenv]
//         -- <guest program> [args...]
#include <windows.h>

#include <dbghelp.h>
#include <shellapi.h>

#include <cstdio>
#include <mutex>

#include "perf.h"
#include "unspike.h"
#include "version.h"

namespace unspike {
FilePtr make_console(DWORD which);
void install_proc(Process& p, const std::vector<std::string>& argv);
bool prepare_volatile(const std::wstring& dir, int mains_hz, bool own_dir);
bool start_display(const std::wstring& ring_path, int fb_w, int fb_h, u32 ring_mb);
extern bool g_display_noactivate;  // display.cpp: --no-activate
extern bool g_display_splash;      // display.cpp: --splash
extern std::wstring g_display_state;  // display.cpp: <upper>\unspike\screen.ini
extern std::wstring g_display_title;  // display.cpp: --title
extern std::wstring g_display_shot;   // display.cpp: --shot
extern double g_display_shot_at;      // display.cpp: --shot-at
extern std::string g_display_press;   // display.cpp: --shot-press
extern std::wstring g_display_ctl;    // display.cpp: --shot-ctl
bool start_input(const std::wstring& padsw_path, const std::string& switches, const std::string& keys);
void start_audio(Vfs& vfs, const std::wstring& fmt_host_path);
bool start_video(const std::wstring& host_path, std::function<FilePtr(const std::string&)> open_clip);
}

using namespace unspike;

// A host crash (a bug in unspike, not in the guest): say where, then die.
static const u8* g_guest_base = nullptr;
static Memory* g_mem = nullptr;
namespace unspike { std::string page_debug(Memory& m, u32 g); }
static LONG WINAPI on_crash(EXCEPTION_POINTERS* e) {
    static std::mutex mu;
    std::lock_guard lk(mu);
    const auto pc = DWORD64(e->ExceptionRecord->ExceptionAddress);
    const auto addr = DWORD64(e->ExceptionRecord->ExceptionInformation[1]);
    char sym[64] = "?";
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256] = {};
    auto* si = reinterpret_cast<SYMBOL_INFO*>(buf);
    si->SizeOfStruct = sizeof(SYMBOL_INFO);
    si->MaxNameLen = 255;
    static bool sym_init = SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    DWORD64 disp = 0;
    DWORD ldisp = 0;
    IMAGEHLP_LINE64 line{sizeof line};
    const bool have_sym = sym_init && SymFromAddr(GetCurrentProcess(), pc, &disp, si);
    const bool have_line = sym_init && SymGetLineFromAddr64(GetCurrentProcess(), pc, &ldisp, &line);
    if (g_guest_base && addr >= DWORD64(g_guest_base) && addr < DWORD64(g_guest_base) + (1ULL << 32))
        snprintf(sym, sizeof sym, "guest %08llx", addr - DWORD64(g_guest_base));
    fprintf(stderr, "[unspike] host exception %08lx at %llx %s+0x%llx (%s:%lu), %s %llx (%s), tid %lu\n",
            e->ExceptionRecord->ExceptionCode, pc, have_sym ? si->Name : "jit?", have_sym ? disp : 0ULL,
            have_line ? line.FileName : "?", have_line ? line.LineNumber : 0UL,
            e->ExceptionRecord->ExceptionInformation[0] ? "write" : "read", addr, sym, GetCurrentThreadId());
    if (sym[0] == 'g') fprintf(stderr, "[unspike]   %s\n", page_debug(*g_mem, u32(addr - DWORD64(g_guest_base))).c_str());
    fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

static void usage() {
    fprintf(stderr,
            UNSPIKE_NAME "\n"
            "usage: unspike (--tar <guest.tar> | --card <card.raw> --root-part N [--boot-part N])\n"
            "             [--part N:<dir>:<guest path>]... [--overlay <host dir>:<guest path>]...\n"
            "             [--upper <dir>] [--volatile <dir>] [--null-dev <path>]...\n"
            "             [--display [--no-activate] [--splash] [--title <text>]]\n"
            "             [--switches <fn>=<ids>,...] [--keys <fn>=<vk>,...]\n"
            "             [--strace] [-v] [--cwd <dir>] [--env K=V]... [--clearenv] -- <guest program> [args...]\n");
    exit(2);
}

int main(int argc, char** argv) {
    SetUnhandledExceptionFilter(on_crash);
    AddVectoredExceptionHandler(0, [](EXCEPTION_POINTERS* e) -> LONG {
        const DWORD c = e->ExceptionRecord->ExceptionCode;
        if (c == EXCEPTION_ACCESS_VIOLATION || c == EXCEPTION_STACK_OVERFLOW || c == EXCEPTION_ILLEGAL_INSTRUCTION)
            on_crash(e);
        return EXCEPTION_CONTINUE_SEARCH;
    });
    std::string tar, upper, card, vol, switches, keys, perf_file, cwd = "/";
    std::vector<std::string> parts, null_devs, overlays;
    int root_part = 0, boot_part = 0;
    std::vector<std::string> env = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/home/root", "TERM=dumb"};
    bool strace = false, display = false;
    int mains_hz = 60;
    int i = 1;
    for (; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--") { i++; break; }
        if (a == "--tar" && i + 1 < argc) tar = argv[++i];
        else if (a == "--card" && i + 1 < argc) card = argv[++i];
        else if (a == "--part" && i + 1 < argc) parts.push_back(argv[++i]);
        else if (a == "--upper" && i + 1 < argc) upper = argv[++i];
        else if (a == "--volatile" && i + 1 < argc) vol = argv[++i];
        else if (a == "--root-part" && i + 1 < argc) root_part = atoi(argv[++i]);
        else if (a == "--boot-part" && i + 1 < argc) boot_part = atoi(argv[++i]);
        else if (a == "--overlay" && i + 1 < argc) overlays.push_back(argv[++i]);
        else if (a == "--null-dev" && i + 1 < argc) null_devs.push_back(argv[++i]);
        else if (a == "--cwd" && i + 1 < argc) cwd = argv[++i];
        else if (a == "--env" && i + 1 < argc) {
            env.push_back(argv[++i]);
            if (!strncmp(argv[i], "UNSPIKE_", 8)) _putenv(argv[i]);  // host switches, settable from the launcher's env box
        }
        else if (a == "--clearenv") env.clear();
        else if (a == "--strace") strace = true;
        else if (a == "--display") display = true;
        else if (a == "--no-activate") g_display_noactivate = true;
        else if (a == "--splash") g_display_splash = true;
        else if (a == "--shot" && i + 1 < argc) g_display_shot = widen(argv[++i]);
        else if (a == "--shot-at" && i + 1 < argc) g_display_shot_at = atof(argv[++i]);
        else if (a == "--shot-press" && i + 1 < argc) g_display_press = argv[++i];
        else if (a == "--shot-ctl" && i + 1 < argc) g_display_ctl = widen(argv[++i]);
        else if (a == "--title" && i + 1 < argc) {  // read again from the UTF-16 command line: any title
            const int at = ++i;
            int wn = 0;
            if (LPWSTR* wa = CommandLineToArgvW(GetCommandLineW(), &wn)) {
                if (at < wn) g_display_title = wa[at];
                LocalFree(wa);
            }
            if (g_display_title.empty()) g_display_title = widen(argv[at]);
        }
        else if (a == "--switches" && i + 1 < argc) switches = argv[++i];
        else if (a == "--keys" && i + 1 < argc) keys = argv[++i];
        else if (a == "--perf" && i + 1 < argc) perf_file = argv[++i];
        else if (a == "--mains-hz" && i + 1 < argc) mains_hz = atoi(argv[++i]) == 50 ? 50 : 60;
        else if (a == "-v") g_verbose++;
        else usage();
    }
    if ((tar.empty() == !root_part) || i >= argc) usage();  // exactly one root
    if ((root_part || boot_part) && card.empty()) usage();
    std::vector<std::string> gargv(argv + i, argv + argc);

    auto* p = new Process();
    g_guest_base = p->mem.base();
    g_mem = &p->mem;
    p->strace = strace;
    if (!tar.empty()) {
        auto root = open_tar_fs(tar);
        if (!root) fatal("cannot open %s", tar.c_str());
        p->vfs.mount("/", std::move(root));
    } else {
        auto root = open_ext4_fs(card, root_part, "/");
        if (!root) fatal("cannot read partition %d of %s as ext4", root_part, card.c_str());
        p->vfs.mount("/", std::move(root));
    }
    if (boot_part) {  // the game checks its kernel and device tree there
        auto boot = open_fat_fs(card, boot_part);
        if (!boot) fatal("cannot read partition %d of %s as FAT", boot_part, card.c_str());
        p->vfs.mount("/mnt/boot", std::move(boot));
    }
    for (auto& spec : overlays) {  // <host dir>:<guest path>; the host dir may hold a drive letter
        const size_t c = spec.rfind(':');
        if (c == std::string::npos || c + 1 >= spec.size() || spec[c + 1] != '/') usage();
        auto fs = open_host_dir_fs(widen(spec.substr(0, c)));
        if (!fs) fatal("cannot open the directory %s", spec.substr(0, c).c_str());
        p->vfs.mount(spec.substr(c + 1), std::move(fs));
    }
    for (auto& spec : parts) {  // N:<dir>:<guest path>
        const size_t c1 = spec.find(':'), c2 = spec.find(':', c1 + 1);
        if (card.empty() || c1 == std::string::npos || c2 == std::string::npos) usage();
        const int n = atoi(spec.substr(0, c1).c_str());
        auto fs = open_ext4_fs(card, n, spec.substr(c1 + 1, c2 - c1 - 1));
        if (!fs) fatal("cannot read partition %d of %s as ext4 (%s)", n, card.c_str(), spec.c_str());
        p->vfs.mount(spec.substr(c2 + 1), std::move(fs));
    }
    if (upper.empty()) fatal("--upper is required (the writable layer: /data, /dump, /sys, /tmp...)");
    p->vfs.set_upper(widen(upper));
    {  // the screen's own settings for this machine (display.cpp): next to its NVRAM
        const std::wstring dir = widen(upper) + L"\\unspike";
        CreateDirectoryW(dir.c_str(), nullptr);
        g_display_state = dir + L"\\screen.ini";
    }
    if (!vol.empty()) {
        p->vfs.set_volatile(widen(vol), {"/sys", "/run", "/dev/shm", "/tmp", "/var/volatile", "/dump"});
        if (!prepare_volatile(widen(vol), mains_hz, true))
            fatal("--volatile %s: not empty and not made by unspike, refusing to wipe it", vol.c_str());
    } else {
        prepare_volatile(widen(upper), mains_hz, false);
    }
    auto getenv_g = [&](const char* k) -> std::string {
        const std::string pre = std::string(k) + "=";
        for (auto& e : env)
            if (e.rfind(pre, 0) == 0) return e.substr(pre.size());
        return {};
    };
    // the performance monitor, before the screen and the game start
    if (perf_file.empty()) {
        if (const char* e = getenv("UNSPIKE_PERF")) perf_file = e;
    }
    if (!perf_file.empty()) {  // read again from the UTF-16 command line: any path
        std::wstring wpath = widen(perf_file);
        int wn = 0;
        if (LPWSTR* wa = CommandLineToArgvW(GetCommandLineW(), &wn)) {
            for (int k = 1; k + 1 < wn; k++)
                if (wcscmp(wa[k], L"--perf") == 0) { wpath = wa[k + 1]; break; }
            LocalFree(wa);
        }
        const std::string game = getenv_g("PAD_GAME");
        perf::start(wpath, game.empty() ? gargv[0] : game);
    }
    {
        // the outputs block (padled.h): the guest's shim publishes every LED level,
        // coil fire and coil rule into the file PAD_LED_SHM names, if it exists and
        // is 16 KB. Made here, zeroed, at each start; the Visual Pinball connector
        // (unspike-vpx.dll) maps it from the volatile folder.
        const std::string led = getenv_g("PAD_LED_SHM");
        if (!led.empty()) {
            HANDLE f = CreateFileW(p->vfs.upper_path(path_normalize(led)).c_str(), GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER sz;
                sz.QuadPart = 16384;
                SetFilePointerEx(f, sz, nullptr, FILE_BEGIN);
                SetEndOfFile(f);
                CloseHandle(f);
            } else {
                logf("[unspike] cannot create the outputs block %s (%lu)\n", led.c_str(), GetLastError());
            }
        }
    }
    if (display && !switches.empty()) {
        // the keyboard's switch block, before the game starts: it carries the
        // machine at rest (48 V closed, trough full) from the first scan
        std::string sw = getenv_g("PAD_SW_SHM");
        if (sw.empty()) env.push_back("PAD_SW_SHM=" + (sw = "/dev/shm/padsw"));
        if (!start_input(p->vfs.upper_path(path_normalize(sw)), switches, keys))
            logf("[unspike] continuing without the keyboard\n");
    }
    if (display) {
        // the GL ring the guest's glbridge attaches to, at the game's own size
        std::string ring = getenv_g("PAD_GL_BRIDGE");
        if (ring.empty()) env.push_back("PAD_GL_BRIDGE=" + (ring = "/dev/shm/padgl"));
        // the bridge's libGLESv2 / libEGL, in place of the software rasteriser
        if (getenv_g("LD_LIBRARY_PATH").empty()) env.push_back("LD_LIBRARY_PATH=/opt/unspike/gl");
        const std::string w = getenv_g("PAD_GL_W"), h = getenv_g("PAD_GL_H"), mb = getenv_g("PAD_GL_RING_MB");
        const std::wstring host = p->vfs.upper_path(path_normalize(ring));  // upper or volatile dir
        if (!start_display(host, w.empty() ? 1360 : atoi(w.c_str()), h.empty() ? 768 : atoi(h.c_str()),
                           mb.empty() ? 64 : u32(atoi(mb.c_str()))))
            logf("[unspike] continuing without a screen\n");
        // the sound: alsastub.c plays to PAD_AUDIO_PLAY, our /dev/padaudio
        if (getenv_g("PAD_AUDIO_PLAY").empty()) env.push_back("PAD_AUDIO_PLAY=/dev/padaudio");
        std::string afmt = getenv_g("PAD_AUDIO_FMT");
        if (afmt.empty()) env.push_back("PAD_AUDIO_FMT=" + (afmt = "/dev/shm/padaudio.fmt"));
        start_audio(p->vfs, p->vfs.upper_path(path_normalize(afmt)));
        // the video decoder (PAD_VID=1): the guest's gstvid.c attaches to it
        const std::string vid = getenv_g("PAD_VID");
        if (!vid.empty() && vid != "0") {
            std::string vshm = getenv_g("PAD_VID_SHM");
            if (vshm.empty()) env.push_back("PAD_VID_SHM=" + (vshm = "/dev/shm/padvid"));
            if (!start_video(p->vfs.upper_path(path_normalize(vshm)), [p](const std::string& guest) -> FilePtr {
                    FilePtr f;
                    return p->vfs.open(p->abs_path(-100, guest), 0, 0, f) == 0 ? f : nullptr;
                }))
                logf("[unspike] continuing without video\n");
        }
    }
    // the cabinet's devices that the shim does not serve: inert, like the rig's
    // bind mounts of /dev/null over them
    for (const char* d : {"/dev/spidev1.0", "/dev/i2c-1", "/dev/ttymxc0", "/dev/ttymxc1", "/dev/rtc",
                          "/dev/mxc_vpu", "/dev/console", "/dev/tty"})
        p->vfs.add_null_device(d);
    for (auto& d : null_devs) p->vfs.add_null_device(d);
    p->cwd = path_normalize(cwd);
    p->fds[0] = make_console(STD_INPUT_HANDLE);
    p->fds[1] = make_console(STD_OUTPUT_HANDLE);
    p->fds[2] = make_console(STD_ERROR_HANDLE);

    std::string exe;
    const std::string prog = p->abs_path(-100, gargv[0]);
    if (p->vfs.resolve(prog, exe, true) < 0) fatal("%s: not found in the guest tree", gargv[0].c_str());
    p->vfs.exe_path = exe;
    install_proc(*p, gargv);
    LoadInfo li;
    if (int r = load_program(*p, prog, li); r < 0) fatal("cannot load %s (%d)", gargv[0].c_str(), r);
    map_vector_page(*p);
    const u32 sp = build_stack(*p, li, gargv, env, gargv[0]);
    if (g_verbose) logf("[unspike] %s: entry %08x, sp %08x, brk %08x, %s dynarmic\n", exe.c_str(), li.entry, sp, li.brk, S2_JIT_NAME);
    const int code = p->run_main(li.entry, sp);
    fflush(stdout);
    ExitProcess(UINT(code));
}
