// controller.cpp - unspike-vpx.dll, UnSpike's Visual Pinball connector.
//
// A COM object, UnSpike.Controller, that a table script drives exactly as it
// would drive VPinMAME.Controller (core.vbs's cvpmBallStack, vpmTimer and
// friends work unchanged): Switch(n) in, ChangedLamps and ChangedSolenoids out,
// Run / Stop. A table UnSpike patched also uses spike2-vpx's batched calls
// (batch_script.h): PadLampFrame, PadSwitchBatch, PadGetSwitches. Behind it the SPIKE 2 game runs in UnSpike - Run starts it with
// `unspike-launcher.exe --vpx <game>` - and the two talk through the guest's
// shared blocks, which are plain files of the run's volatile folder
// (tmp\<id>\dev\shm), mapped here directly:
//
//   padsw   the switches (padsw.h, spike2-vpx, MIT): this side writes the
//           SCRIPT region scr_held[] (tag 'v'), the keyboard of the game's
//           window keeps its own region; the guest's shim merges the two by
//           last edge and publishes what the game was handed in mrg[].
//   padled  the outputs (padled.h): every LED's level, each coil's fire count
//           and last drive command, each coil's board rule (the input that
//           fires it: flippers, slingshots, bumpers).
//
// A C++ port of the mechanics of spike2-vpx's padcontroller.py (MIT, (c)
// D. Vanderburgh, A. J. Bergh), reduced to what a table needs: no DOF, no B2S.
//
// NUMBERING (one convention for every number a table script hands over):
//   switch    1000 + <SPIKE 2 switch id>; below 1000, the map's switch_rewrite;
//             9008-9011 the coin door's Select, Plus, Minus, Back
//   lamp      1000 + <node> * 100 + <LED index>; a map lamp group is lit when
//             any of its LEDs is
//   solenoid  the small number the map gives a coil (core.vbs indexes its
//             arrays up to 68), and 1000 + <node> * 16 + <coil> for Solenoid(n)
//
// The maps are compat/vpx/*.json, compiled in (maps.h): the table names its title in
// Controller.GameName before Run (godzilla_le until it does).
#include <windows.h>
#include <intrin.h>
#include <oleauto.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "maps.h"
#include "json.h"

namespace {

// {6F3B2A1E-8C4D-4E7A-9B15-2D7E0C9A4F61}
const CLSID CLSID_Controller = {0x6f3b2a1e, 0x8c4d, 0x4e7a, {0x9b, 0x15, 0x2d, 0x7e, 0x0c, 0x9a, 0x4f, 0x61}};
const wchar_t kClsid[] = L"{6F3B2A1E-8C4D-4E7A-9B15-2D7E0C9A4F61}";
const wchar_t kProgId[] = L"UnSpike.Controller";
const wchar_t kVersion[] = L"03060000";  // what core.vbs compares against

HMODULE g_mod;
LONG g_objects, g_locks;

using u8 = unsigned char;
using u32 = unsigned int;

// padsw.h's struct padsw_shm
constexpr u32 PADSW_MAGIC = 0x53444150u, PADSW_BYTES = 4096, MAX_ID = 256;
constexpr u32 SW_GEN = 4, SW_SCR_GEN = 276, SW_SCR_HELD = 280, SW_MRG = 540, SW_SCR_SRC = 800;
// padled.h's struct padled_shm (version 9)
constexpr u32 PADLED_MAGIC = 0x44454c50u, PADLED_BYTES = 16384, NODES = 16, COILS = 16;
constexpr u32 LED_VAL = 20, LED_COIL = 1556, DRIVE_TPS = 4780, DRIVE_UNTIL = 4784, DRIVE_PULSE_T = 5808,
              DRIVE_HOLD_T = 6320, HI_OFF = 7356, HI_IDX = 384, RULE_PWR = 15556, RULE_IN = 15812,
              STEP_CFG = 16072, STEP_POS = 16088, MAG_MODE = 16344;   // steppers: version 8, mag_mode: 9
constexpr int LAMP_ON = 1;            // an LED level that is "lit"
constexpr double MIN_PULSE_MS = 40;   // a coil pulse shorter than a poll still shows

double now_ms() {
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * 1000.0 / double(f.QuadPart);
}

std::wstring module_dir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(g_mod, p, MAX_PATH);
    std::wstring s = p;
    return s.substr(0, s.find_last_of(L"\\/") + 1);
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// logs\vpx.log beside the runs' logs: what the connector did, for a table that misbehaves
void logf(const char* f, ...) {
    static std::mutex mu;
    std::lock_guard lk(mu);
    static FILE* fp = [] {
        CreateDirectoryW((module_dir() + L"logs").c_str(), nullptr);
        return _wfsopen((module_dir() + L"logs\\vpx.log").c_str(), L"w", _SH_DENYWR);
    }();
    if (!fp) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(fp, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, f);
    vfprintf(fp, f, ap);
    va_end(ap);
    fputc('\n', fp);
    fflush(fp);
}

// a file of the run's volatile folder, mapped read-write (the guest maps it too)
u8* map_file(const std::wstring& path, u32 need) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER sz{};
    GetFileSizeEx(f, &sz);
    void* v = nullptr;
    if (sz.QuadPart >= need) {
        HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READWRITE, 0, 0, nullptr);
        if (m) {
            v = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, need);
            CloseHandle(m);
        }
    }
    CloseHandle(f);
    return static_cast<u8*>(v);
}

u32 rd32(const u8* p, u32 o) { return *reinterpret_cast<const volatile u32*>(p + o); }
unsigned rd16(const u8* p, u32 o) { return *reinterpret_cast<const volatile unsigned short*>(p + o); }

// --- the map ------------------------------------------------------------------
struct Coil { int node = 0, idx = 0; bool operator==(const Coil& o) const { return node == o.node && idx == o.idx; } };
// a mech the table has no object for: a motor between two end stops (open/closed), or a
// latched post (`kind: latch`, PAD-968: Foo Fighters' Overlord fork) its up and down coils
// move, whose state is `sw` (closed = up), heard by the table as the synthetic solenoid `sol`
struct Fake { Coil coil; int open = 0, closed = 0; double travel = 400; bool latch = false; Coil up, down; int sw = 0, sol = 0; };
struct Map {
    std::string title;
    int game_on = 0;
    std::vector<Coil> game_on_coils;
    std::map<std::string, int> cabinet;
    std::map<int, int> switch_rewrite;
    std::map<int, Coil> solenoids;
    int sol_max = 68;
    std::map<int, std::vector<Coil>> lamp_groups;
    std::map<int, Coil> raw_lamps;           // raw_lamp_rewrite: a number 1-999 -> one LED read as its level, 0..255
    std::map<int, std::string> rgb_groups;   // numbers whose three LEDs are an insert's colour -> "RGB", "BGR"...
    std::vector<Fake> fakes;

    std::string game;                        // the card it runs: a variant's `game`, else its title
    std::map<int, Coil> mechs;               // GetMech(n) -> a node board's stepper [node, motor] (PAD-1228)
    int magnet_mode_mech = -1;               // GetMech(n) -> the Mag Sensor board's mode (Metallica), -1 none

    bool load(const unspike::json::Value& m) {
        title = m["title"].str;
        game = m["game"].type == unspike::json::Value::String && !m["game"].str.empty() ? m["game"].str : title;
        for (auto& [k, v] : m["mechs"].obj)
            if (k != "_" && v.get("stepper")) mechs[atoi(k.c_str())] = {v["stepper"][0].i(), v["stepper"][1].i()};
        if (m.get("magnet_mode_mech") && !m["magnet_mode_mech"].is_null()) magnet_mode_mech = m["magnet_mode_mech"].i();
        game_on = m["game_on"]["number"].i();
        for (auto& c : m["game_on"]["coils"].arr) game_on_coils.push_back({c[0].i(), c[1].i()});
        for (auto& [k, v] : m["cabinet"].obj)
            if (k != "_" && v.type == unspike::json::Value::Number) cabinet[k] = v.i();
        for (auto& [k, v] : m["switch_rewrite"].obj)
            if (k != "_") switch_rewrite[atoi(k.c_str())] = v.i();
        sol_max = m["solenoid_max"].i(68);
        for (auto& [k, v] : m["solenoids"].obj)
            if (k != "_") solenoids[atoi(k.c_str())] = {v["coil"][0].i(), v["coil"][1].i()};
        auto groups = [&](const unspike::json::Value& t) {
            for (auto& [k, v] : t.obj) {
                if (k == "_" || v.type != unspike::json::Value::Object || !v["leds"].size()) continue;
                std::vector<Coil> leds;
                for (auto& l : v["leds"].arr) leds.push_back({l[0].i(), l[1].i()});
                const int num = 1000 + leds[0].node * 100 + leds[0].idx;
                lamp_groups[num] = leds;
                // an insert's R, G and B LEDs: reported as its colour (padcontroller.py's rgb_groups)
                const auto& rgb = v["rgb"];
                if (leds.size() == 3 && (rgb.type == unspike::json::Value::String || rgb.b))
                    rgb_groups[num] = rgb.type == unspike::json::Value::String ? rgb.str : "RGB";
            }
        };
        groups(m["lamps"]);
        // a flasher's brightness under its legacy number node*100+index (D&D LE): Lamp(n) answers the level
        for (auto& [k, v] : m["raw_lamp_rewrite"].obj) {
            const int n = atoi(k.c_str());
            if (k == "_" || n < 1 || n > 999 || v.size() != 2) continue;
            raw_lamps[n] = {v[0].i(), v[1].i()};
        }
        groups(m["lamp_calls"]);
        groups(m["retrofit_lights"]["lights"]);
        for (auto& [k, v] : m["switch_fakes"].obj) {
            if (k == "_" || v.type != unspike::json::Value::Object) continue;
            Fake f;
            if (v["kind"].str == "latch") {
                f.latch = true;
                f.up = {v["up"][0].i(), v["up"][1].i()};
                f.down = {v["down"][0].i(), v["down"][1].i()};
                f.sw = v["switch"].i();
                f.sol = v["solenoid"].i();
                fakes.push_back(f);
                continue;
            }
            if (v.get("kind")) continue;
            f.coil = {v["coil"][0].i(), v["coil"][1].i()};
            f.open = v["open"].i();
            f.closed = v["closed"].i();
            f.travel = v["travel_ms"].d(400);
            fakes.push_back(f);
        }
        return true;
    }
};

// --- a dispatch object that takes anything (Controller.Games(x).Settings...) ----
class Anything : public IDispatch {
    LONG ref_ = 1;
public:
    Anything() { InterlockedIncrement(&g_objects); }
    virtual ~Anything() { InterlockedDecrement(&g_objects); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** pp) override {
        if (riid == IID_IUnknown || riid == IID_IDispatch) { *pp = this; AddRef(); return S_OK; }
        *pp = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG r = InterlockedDecrement(&ref_);
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* n) override { *n = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT n, LCID, DISPID* ids) override {
        for (UINT k = 0; k < n; k++) ids[k] = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID id, REFIID, LCID, WORD flags, DISPPARAMS*, VARIANT* res, EXCEPINFO*, UINT*) override {
        if (!res || (flags & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF))) return S_OK;
        VariantInit(res);
        if (id == DISPID_VALUE) { res->vt = VT_I4; res->lVal = 0; return S_OK; }
        res->vt = VT_DISPATCH;
        res->pdispVal = this;
        AddRef();
        return S_OK;
    }
};

// --- the controller -------------------------------------------------------------
enum : DISPID {
    D_SWITCH = 1, D_CHANGEDLAMPS, D_CHANGEDSOLENOIDS, D_EMPTY, D_LAMP, D_SOLENOID, D_RUN, D_STOP, D_PAUSE, D_RUNNING,
    D_VERSION, D_GAMENAME, D_ROMNAME, D_ANYTHING, D_GETMECH, D_ZERO, D_STATUS, D_TRUE, D_FALSE, D_NOTHING, D_NOTE,
    D_BATCHVERSION, D_GETSWITCHES, D_FRAMELAMPS, D_SWITCHBATCH, D_LAMPFRAME,
    D_DYNAMIC = 1000,
};
struct Name { const wchar_t* name; DISPID id; };
const Name kNames[] = {
    {L"switch", D_SWITCH}, {L"changedlamps", D_CHANGEDLAMPS}, {L"changedsolenoids", D_CHANGEDSOLENOIDS},
    {L"changedgistrings", D_EMPTY}, {L"changedleds", D_EMPTY}, {L"changedpdleds", D_EMPTY}, {L"changednvram", D_EMPTY},
    {L"rawdmdpixels", D_EMPTY}, {L"rawdmdcoloredpixels", D_EMPTY}, {L"nvram", D_EMPTY},
    {L"lamp", D_LAMP}, {L"solenoid", D_SOLENOID}, {L"run", D_RUN}, {L"stop", D_STOP}, {L"pause", D_PAUSE},
    {L"running", D_RUNNING}, {L"version", D_VERSION}, {L"gamename", D_GAMENAME}, {L"romname", D_ROMNAME},
    {L"games", D_ANYTHING}, {L"settings", D_ANYTHING}, {L"getmech", D_GETMECH},
    {L"mech", D_ZERO}, {L"dip", D_ZERO}, {L"solmask", D_ZERO}, {L"rawdmdwidth", D_ZERO}, {L"rawdmdheight", D_ZERO},
    {L"timefence", D_ZERO}, {L"padstatus", D_STATUS}, {L"padexternalstartup", D_TRUE},
    {L"paddofinit", D_FALSE}, {L"padb2s", D_FALSE}, {L"paddof", D_NOTHING}, {L"paddoffinish", D_NOTHING},
    {L"padb2sfinish", D_NOTHING}, {L"padsolenoid", D_NOTHING}, {L"padnote", D_NOTE},
    // the batched calls of a patched table's generated script (batch_script.h): one frame of
    // lamps and steppers per tick, several switches in one call
    {L"padbatchversion", D_BATCHVERSION}, {L"padgetswitches", D_GETSWITCHES}, {L"padframelamps", D_FRAMELAMPS},
    {L"padswitchbatch", D_SWITCHBATCH}, {L"padlampframe", D_LAMPFRAME},
};

// --- the performance monitor, Visual Pinball's side ----------------------------------
// With perf=1 in config\launcher.ini (the launcher's Config > Performance log), a
// run writes logs\perf\<date>-<time>-vpx.jsonl: once a second, the table's calls
// (count, total and longest ms per method), the gaps between its frame polls
// (ChangedLamps, ChangedSolenoids, PadLampFrame: a gap is a late Visual Pinball
// frame or script tick), Visual Pinball's CPU and memory, the CPU of the thread
// that runs the script, and its busiest threads. unspike.exe's own file, written
// beside it, has the game's side; tools/perf-report.py reads both.
namespace perfmon {
struct Stat {
    unsigned long long n = 0;
    double ms = 0, max = 0;
};
constexpr int NSTAT = D_LAMPFRAME + 2;  // the last one: every name the script made up
struct Poll {
    double last = 0;
    std::vector<double> gaps;
    std::string hitches;
};
std::mutex mu;
Stat stats[NSTAT];
Poll polls[3];  // ChangedLamps, ChangedSolenoids, PadLampFrame
DWORD script_tid = 0;
std::thread th;
std::atomic<bool> running{false};
double t0 = 0;

bool enabled() {
    return GetPrivateProfileIntW(L"launcher", L"perf", 0, (module_dir() + L"config\\launcher.ini").c_str()) != 0;
}
std::string label(int id) {
    if (id == NSTAT - 1) return "(script's own names)";
    for (auto& nm : kNames)
        if (nm.id == DISPID(id)) return narrow(nm.name);
    return "id" + std::to_string(id);
}
int poll_slot(DISPID id) { return id == D_CHANGEDLAMPS ? 0 : id == D_CHANGEDSOLENOIDS ? 1 : id == D_LAMPFRAME ? 2 : -1; }

void note(DISPID id, double start, double end) {
    const int k = id >= 0 && id < NSTAT - 1 ? int(id) : NSTAT - 1;
    std::lock_guard lk(mu);
    if (!script_tid) script_tid = GetCurrentThreadId();
    Stat& s = stats[k];
    s.n++;
    s.ms += end - start;
    s.max = std::max(s.max, end - start);
    if (const int p = poll_slot(id); p >= 0) {
        Poll& q = polls[p];
        if (q.last) {
            const double gap = start - q.last;
            q.gaps.push_back(gap);
            if (gap > 50) {
                char b[48];
                snprintf(b, sizeof b, "%s[%.2f,%.0f]", q.hitches.empty() ? "" : ",", (start - t0) / 1000, gap);
                q.hitches += b;
            }
        }
        q.last = start;
    }
}

unsigned long long ft(const FILETIME& f) { return (unsigned long long)f.dwHighDateTime << 32 | f.dwLowDateTime; }

// this process's threads, grouped by description or start module (in-process: GetModuleHandleEx works)
struct ThreadSlot {
    HANDLE h = nullptr;
    unsigned long long last = 0;
    std::string group;
    bool seen = false;
};
std::map<DWORD, ThreadSlot> g_thr;
std::string group_of(HANDLE h, DWORD tid) {
    if (tid == script_tid) return "script thread";
    PWSTR d = nullptr;
    std::wstring s;
    if (SUCCEEDED(GetThreadDescription(h, &d)) && d) {
        s = d;
        LocalFree(d);
    }
    if (!s.empty()) return narrow(s);
    using NtQIT = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static auto q = reinterpret_cast<NtQIT>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    void* start = nullptr;
    HMODULE m = nullptr;
    wchar_t p[MAX_PATH];
    if (q && q(h, 9, &start, sizeof start, nullptr) == 0 && start &&
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(start), &m)) {
        const DWORD n = GetModuleFileNameW(m, p, MAX_PATH);
        std::wstring f(p, n);
        return "(unnamed) " + narrow(f.substr(f.find_last_of(L"\\/") + 1));
    }
    return "(unnamed) ?";
}

void writer(std::wstring path) {
    FILE* out = _wfopen(path.c_str(), L"wb");
    if (!out) {
        logf("perf: cannot write %s", narrow(path).c_str());
        return;
    }
    logf("perf: writing %s", narrow(path).c_str());
    SetThreadDescription(GetCurrentThread(), L"UnSpike perf");
    FILETIME wall;
    GetSystemTimeAsFileTime(&wall);
    fprintf(out, "{\"hdr\":1,\"side\":\"vpx\",\"wall\":%llu}\n", (ft(wall) - 116444736000000000ULL) / 10000);
    fflush(out);
    using NtGNT = LONG(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, HANDLE*);
    static auto next = reinterpret_cast<NtGNT>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtGetNextThread"));
    double last = now_ms();
    unsigned long long tsc_last = __rdtsc(), cpu_last = 0;
    for (int tick = 1; running; tick++) {
        const double due = t0 + tick * 1000.0;
        while (running && now_ms() < due) Sleep(std::max(1, std::min(50, int(due - now_ms()))));
        if (!running) break;
        const double now = now_ms(), dt = (now - last) / 1000;
        const unsigned long long tsc = __rdtsc();
        const double tsc_per_ms = (tsc - tsc_last) / (dt * 1000);
        last = now;
        tsc_last = tsc;
        Stat st[NSTAT];
        Poll pl[3];
        {
            std::lock_guard lk(mu);
            for (int i = 0; i < NSTAT; i++) st[i] = stats[i], stats[i] = Stat{};
            for (int i = 0; i < 3; i++) {
                pl[i].gaps.swap(polls[i].gaps);
                pl[i].hitches.swap(polls[i].hitches);
            }
        }
        std::string s;
        char b[256];
        GetSystemTimeAsFileTime(&wall);
        snprintf(b, sizeof b, "{\"t\":%d,\"wall\":%llu", tick, (ft(wall) - 116444736000000000ULL) / 10000);
        s += b;
        FILETIME c, e, k, u;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        PROCESS_MEMORY_COUNTERS_EX pm{};
        pm.cb = sizeof pm;
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm);
        const unsigned long long cpu = ft(k) + ft(u);
        if (cpu_last) {
            snprintf(b, sizeof b, ",\"cpu\":%.2f,\"priv_mb\":%.0f,\"ws_mb\":%.0f", (cpu - cpu_last) / 1e7 / dt,
                     pm.PrivateUsage / 1048576.0, pm.WorkingSetSize / 1048576.0);
            s += b;
        }
        cpu_last = cpu;
        // the frame polls
        static const char* pname[3] = {"changedlamps", "changedsolenoids", "padlampframe"};
        s += ",\"poll\":{";
        bool first = true;
        for (int i = 0; i < 3; i++) {
            auto& g = pl[i].gaps;
            if (g.empty()) continue;
            std::sort(g.begin(), g.end());
            double avg = 0;
            for (double v : g) avg += v;
            avg /= g.size();
            snprintf(b, sizeof b, "%s\"%s\":{\"n\":%zu,\"avg\":%.1f,\"p95\":%.1f,\"max\":%.1f,\"hitch\":[", first ? "" : ",",
                     pname[i], g.size(), avg, g[std::min(g.size() - 1, size_t(g.size() * 0.95))], g.back());
            s += b;
            s += pl[i].hitches + "]}";
            first = false;
        }
        s += "},\"calls\":[";
        first = true;
        for (int i = 0; i < NSTAT; i++) {
            if (!st[i].n) continue;
            snprintf(b, sizeof b, "%s[\"%s\",%llu,%.2f,%.2f]", first ? "" : ",", label(i).c_str(), st[i].n, st[i].ms,
                     st[i].max);
            s += b;
            first = false;
        }
        s += "]";
        // threads
        if (next) {
            for (auto& [tid, sl] : g_thr) sl.seen = false;
            std::map<std::string, std::pair<double, int>> groups;
            HANDLE cur = nullptr;
            for (HANDLE nh; next(GetCurrentProcess(), cur, THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, 0,
                                 0, &nh) == 0;) {
                if (cur) CloseHandle(cur);
                cur = nh;
                const DWORD tid = GetThreadId(nh);
                ThreadSlot& sl = g_thr[tid];
                if (!sl.h) DuplicateHandle(GetCurrentProcess(), nh, GetCurrentProcess(), &sl.h, 0, FALSE, DUPLICATE_SAME_ACCESS);
                if (!sl.h) continue;
                ULONG64 cyc = 0;
                if (!QueryThreadCycleTime(sl.h, &cyc)) continue;
                if (sl.group.empty() || tid == script_tid) sl.group = group_of(sl.h, tid);
                auto& g = groups[sl.group];
                g.first += sl.last && cyc >= sl.last ? (cyc - sl.last) / tsc_per_ms / dt : 0;
                sl.last = cyc;
                DWORD code = 0;
                if (GetExitCodeThread(sl.h, &code) && code != STILL_ACTIVE) continue;
                g.second++;
                sl.seen = true;
            }
            if (cur) CloseHandle(cur);
            for (auto it = g_thr.begin(); it != g_thr.end();) {
                if (!it->second.seen) {
                    if (it->second.h) CloseHandle(it->second.h);
                    it = g_thr.erase(it);
                } else {
                    ++it;
                }
            }
            std::vector<std::pair<std::string, std::pair<double, int>>> v(groups.begin(), groups.end());
            std::sort(v.begin(), v.end(), [](auto& x, auto& y) { return x.second.first > y.second.first; });
            s += ",\"thr\":[";
            for (size_t i = 0; i < v.size() && i < 10; i++) {
                snprintf(b, sizeof b, "%s[\"%s\",%.1f,%d]", i ? "," : "", v[i].first.c_str(), v[i].second.first,
                         v[i].second.second);
                s += b;
            }
            s += "]";
        }
        s += "}\n";
        fputs(s.c_str(), out);
        fflush(out);
    }
    fclose(out);
    for (auto& [tid, sl] : g_thr)
        if (sl.h) CloseHandle(sl.h);
    g_thr.clear();
}

void start() {
    if (running || !enabled()) return;
    const std::wstring dir = module_dir() + L"logs\\perf";
    CreateDirectoryW((module_dir() + L"logs").c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"\\%04u%02u%02u-%02u%02u%02u-vpx.jsonl", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    {
        std::lock_guard lk(mu);
        for (auto& s : stats) s = Stat{};
        for (auto& p : polls) p = Poll{};
        script_tid = 0;
    }
    t0 = now_ms();
    running = true;
    th = std::thread(writer, dir + name);
}
void stop() {
    if (!running) return;
    running = false;
    if (th.joinable()) th.join();
}
}  // namespace perfmon

class Controller : public IDispatch {
    LONG ref_ = 1;
    std::mutex mu_;
    Map map_;
    std::string game_;
    std::vector<std::wstring> dyn_names_;   // D_DYNAMIC + k
    std::map<DISPID, VARIANT> props_;       // what the script put on names this object does not know
    bool paused_ = false;

    // the run
    HANDLE job_ = nullptr, proc_ = nullptr;
    std::wstring root_, handoff_;
    double run_at_ = 0;

    // the blocks
    u8* sw_ = nullptr;
    u8* led_ = nullptr;
    std::wstring tmp_, log_;
    double next_try_ = 0, next_swlist_ = 0;
    int swlist_reads_ = 0;
    size_t swlist_n_ = 0;
    std::map<std::pair<int, int>, int> sw_ids_;   // (node, bit) -> id
    u8 scr_[MAX_ID] = {};                         // what this side said, per id
    bool said_[MAX_ID] = {};

    // the outputs
    double last_poll_ = 0;
    unsigned long polls_ = 0;
    std::map<int, int> lamp_state_;
    std::map<int, int> mech_pos_;                 // GetMech(n): the map's steppers and magnet mode
    std::set<int> lamp_pending_;
    bool frame_filter_ = false;                   // PadFrameLamps named the lamps PadLampFrame reports
    std::set<int> frame_lamps_;
    std::map<int, int> frame_mechs_;              // the stepper positions PadLampFrame last reported
    std::map<int, int> sol_state_;
    std::set<int> sol_pending_, sol_unread_on_;
    struct Seen { bool valid = false; u8 count = 0; u32 until = 0; } seen_[NODES][COILS];
    double off_at_[NODES][COILS] = {};
    std::vector<int> nums_[NODES][COILS];         // every number a coil is reported under
    std::map<int, std::vector<Coil>> rule_coils_; // switch id -> coils its board rule fires
    struct FakeSt { bool open = false; double moving = 0; bool up = false, was_up = false, was_down = false; };
    std::vector<FakeSt> fake_st_;

public:
    Controller() {
        InterlockedIncrement(&g_objects);
        root_ = module_dir();
        load_map("godzilla_le");
        logf("UnSpike.Controller created");
    }
    // the title's map (a table names it in Controller.GameName before Run)
    bool load_map(const std::string& title) {
        unspike::json::Value j;
        Map m;
        if (!vpx::map_json(title, j) || !m.load(j)) return false;
        map_ = std::move(m);
        game_ = map_.game;
        for (int nd = 0; nd < int(NODES); nd++)
            for (int c = 0; c < int(COILS); c++) {
                nums_[nd][c].assign(1, 1000 + nd * 16 + c);
                for (auto& [num, coil] : map_.solenoids)
                    if (coil.node == nd && coil.idx == c) nums_[nd][c].push_back(num);
            }
        fake_st_.assign(map_.fakes.size(), FakeSt{});
        mech_pos_.clear();
        frame_filter_ = false;
        frame_lamps_.clear();
        frame_mechs_.clear();
        logf("map %s: %zu solenoids, %zu lamp groups (%zu RGB)", map_.title.c_str(), map_.solenoids.size(),
             map_.lamp_groups.size(), map_.rgb_groups.size());
        return true;
    }
    virtual ~Controller() {
        stop();
        for (auto& [id, v] : props_) VariantClear(&v);
        logf("UnSpike.Controller released");
        InterlockedDecrement(&g_objects);
    }

    // IUnknown / IDispatch
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** pp) override {
        if (riid == IID_IUnknown || riid == IID_IDispatch) { *pp = this; AddRef(); return S_OK; }
        *pp = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG r = InterlockedDecrement(&ref_);
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* n) override { *n = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR* names, UINT n, LCID, DISPID* ids) override {
        std::lock_guard lk(mu_);
        for (UINT k = 0; k < n; k++) {
            std::wstring s = names[k];
            for (auto& c : s) c = towlower(c);
            ids[k] = DISPID_UNKNOWN;
            if (k) continue;  // named arguments: none
            for (auto& nm : kNames)
                if (s == nm.name) ids[k] = nm.id;
            if (ids[k] != DISPID_UNKNOWN) continue;
            // any other name is a property the script may set and read back (VPinMAME has many)
            for (size_t d = 0; d < dyn_names_.size(); d++)
                if (dyn_names_[d] == s) ids[k] = DISPID(D_DYNAMIC + d);
            if (ids[k] == DISPID_UNKNOWN) {
                dyn_names_.push_back(s);
                ids[k] = DISPID(D_DYNAMIC + dyn_names_.size() - 1);
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID id, REFIID riid, LCID lc, WORD flags, DISPPARAMS* dp, VARIANT* res,
                                     EXCEPINFO* ei, UINT* ae) override {
        if (!perfmon::running) return invoke(id, riid, lc, flags, dp, res, ei, ae);
        const double t0 = now_ms();
        const HRESULT hr = invoke(id, riid, lc, flags, dp, res, ei, ae);
        perfmon::note(id, t0, now_ms());
        return hr;
    }
    HRESULT invoke(DISPID id, REFIID, LCID, WORD flags, DISPPARAMS* dp, VARIANT* res, EXCEPINFO* ei, UINT*);

private:
    static int arg_int(VARIANT* v) {
        if (!v) return 0;
        VARIANT t;
        VariantInit(&t);
        int r = 0;
        if (SUCCEEDED(VariantChangeType(&t, v, 0, VT_I4))) r = t.lVal;
        VariantClear(&t);
        return r;
    }
    static bool arg_bool(VARIANT* v) {
        if (!v) return false;
        VARIANT t;
        VariantInit(&t);
        bool r = false;
        if (SUCCEEDED(VariantChangeType(&t, v, 0, VT_BOOL))) r = t.boolVal != VARIANT_FALSE;
        VariantClear(&t);
        return r;
    }
    static std::wstring arg_str(VARIANT* v) {
        if (!v) return {};
        VARIANT t;
        VariantInit(&t);
        std::wstring r;
        if (SUCCEEDED(VariantChangeType(&t, v, 0, VT_BSTR)) && t.bstrVal) r = t.bstrVal;
        VariantClear(&t);
        return r;
    }
    static void ret_bool(VARIANT* r, bool b) { if (r) { r->vt = VT_BOOL; r->boolVal = b ? VARIANT_TRUE : VARIANT_FALSE; } }
    static void ret_int(VARIANT* r, int v) { if (r) { r->vt = VT_I4; r->lVal = v; } }
    static void ret_str(VARIANT* r, const std::wstring& s) { if (r) { r->vt = VT_BSTR; r->bstrVal = SysAllocString(s.c_str()); } }
    // [[n, value], ...] as VPinMAME hands it: a 2-D array of variants, n rows by 2
    static void ret_pairs(VARIANT* r, const std::vector<std::pair<int, int>>& rows) {
        if (!r || rows.empty()) return;  // VT_EMPTY: nothing changed (core.vbs tests IsEmpty)
        SAFEARRAYBOUND b[2] = {{ULONG(rows.size()), 0}, {2, 0}};
        SAFEARRAY* sa = SafeArrayCreate(VT_VARIANT, 2, b);
        for (LONG k = 0; k < LONG(rows.size()); k++) {
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_I4;
            LONG ix[2] = {k, 0};
            v.lVal = rows[k].first;
            SafeArrayPutElement(sa, ix, &v);
            ix[1] = 1;
            v.lVal = rows[k].second;
            SafeArrayPutElement(sa, ix, &v);
        }
        r->vt = VT_ARRAY | VT_VARIANT;
        r->parray = sa;
    }
    // the elements of a 1-D array argument (VBScript's Array(), a Dictionary's Keys), as variants
    // the caller clears; false when it is not an array
    static bool arg_list(VARIANT* v, std::vector<VARIANT>& out) {
        while (v && v->vt == (VT_BYREF | VT_VARIANT)) v = v->pvarVal;
        if (!v || !(v->vt & VT_ARRAY)) return false;
        SAFEARRAY* sa = (v->vt & VT_BYREF) ? (v->pparray ? *v->pparray : nullptr) : v->parray;
        if (!sa || SafeArrayGetDim(sa) != 1) return sa == nullptr;
        VARTYPE et = VT_EMPTY;
        if (FAILED(SafeArrayGetVartype(sa, &et))) return false;
        LONG lo = 0, hi = -1;
        SafeArrayGetLBound(sa, 1, &lo);
        SafeArrayGetUBound(sa, 1, &hi);
        for (LONG i = lo; i <= hi; i++) {
            VARIANT e;
            VariantInit(&e);
            if (et == VT_VARIANT) {
                SafeArrayGetElement(sa, &i, &e);
            } else {
                e.vt = et;
                if (FAILED(SafeArrayGetElement(sa, &i, &e.lVal))) e.vt = VT_EMPTY;
            }
            out.push_back(e);
        }
        return true;
    }
    static void clear_list(std::vector<VARIANT>& l) {
        for (auto& e : l) VariantClear(&e);
        l.clear();
    }
    // a 2-D array of variants, n rows by 2, whose first column is a lamp number or "mech:<n>"
    static void ret_frame(VARIANT* r, const std::vector<std::pair<std::wstring, int>>& mechs,
                          const std::vector<std::pair<int, int>>& lamps) {
        const size_t n = lamps.size() + mechs.size();
        if (!r || !n) return;   // VT_EMPTY: nothing changed
        SAFEARRAYBOUND b[2] = {{ULONG(n), 0}, {2, 0}};
        SAFEARRAY* sa = SafeArrayCreate(VT_VARIANT, 2, b);
        LONG k = 0;
        auto put = [&](VARIANT& key, int value) {
            LONG ix[2] = {k, 0};
            SafeArrayPutElement(sa, ix, &key);
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_I4;
            v.lVal = value;
            ix[1] = 1;
            SafeArrayPutElement(sa, ix, &v);
            k++;
        };
        for (auto& [num, value] : lamps) {
            VARIANT key;
            VariantInit(&key);
            key.vt = VT_I4;
            key.lVal = num;
            put(key, value);
        }
        for (auto& [name, value] : mechs) {
            VARIANT key;
            VariantInit(&key);
            key.vt = VT_BSTR;
            key.bstrVal = SysAllocString(name.c_str());
            put(key, value);   // SafeArrayPutElement copies the string
            VariantClear(&key);
        }
        r->vt = VT_ARRAY | VT_VARIANT;
        r->parray = sa;
    }
    static HRESULT fail(EXCEPINFO* ei, const std::wstring& msg) {
        logf("error: %s", narrow(msg).c_str());
        if (ei) {
            memset(ei, 0, sizeof *ei);
            ei->bstrSource = SysAllocString(kProgId);
            ei->bstrDescription = SysAllocString(msg.c_str());
            ei->scode = E_FAIL;
        }
        return DISP_E_EXCEPTION;
    }

    // ---- switches
    int switch_id(int n) {
        if (n >= 9008 && n <= 9011) {  // the coin door's buttons: node 0, bits 8..11, in this title's table
            static const char* const keys[] = {"service_select", "service_plus", "service_minus", "service_back"};
            if (auto it = map_.cabinet.find(keys[n - 9008]); it != map_.cabinet.end()) return it->second - 1000;
            auto it = sw_ids_.find({0, 8 + (n - 9008)});
            return it == sw_ids_.end() ? 0 : it->second;
        }
        if (n >= 1000) return n - 1000;
        auto it = map_.switch_rewrite.find(n);
        return it == map_.switch_rewrite.end() ? 0 : it->second;
    }
    void publish_switch(int sid) {
        if (!sw_) return;
        sw_[SW_SCR_HELD + sid] = scr_[sid];
        *reinterpret_cast<volatile u32*>(sw_ + SW_SCR_SRC) = u32('v');
        MemoryBarrier();  // the bytes before the generation that announces them
        ++*reinterpret_cast<volatile u32*>(sw_ + SW_SCR_GEN);
    }
    void set_switch(int n, bool level) {
        const int sid = switch_id(n);
        if (sid <= 0 || sid >= int(MAX_ID)) return;
        const u8 v = level ? 1 : 0;
        if (said_[sid] && scr_[sid] == v) return;
        scr_[sid] = v;
        said_[sid] = true;
        publish_switch(sid);
        // a board-fired coil (a flipper) follows its switch now, not at the next poll
        if (auto it = rule_coils_.find(sid); it != rule_coils_.end()) {
            const double now = now_ms();
            for (auto& c : it->second) {
                if (level) coil_set(c, 1);
                else if (off_at_[c.node][c.idx] <= now) coil_set(c, 0);
            }
        }
    }
    bool get_switch(int n) {
        const int sid = switch_id(n);
        if (sid <= 0 || sid >= int(MAX_ID)) return false;
        if (said_[sid]) return scr_[sid] != 0;
        return sw_ ? sw_[SW_MRG + sid] != 0 : false;
    }
    void set_fake_switch(int sid, bool level) {  // a mech the table has no object for
        if (sid <= 0 || sid >= int(MAX_ID)) return;
        scr_[sid] = level ? 1 : 0;
        said_[sid] = true;
        publish_switch(sid);
    }

    // ---- the run
    HRESULT run(EXCEPINFO* ei) {
        if (proc_ && WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT) return S_OK;
        stop();
        const std::wstring exe = root_ + L"unspike-launcher.exe";
        if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES)
            return fail(ei, L"UnSpike: unspike-launcher.exe is not beside unspike-vpx.dll (" + root_ + L")");
        CreateDirectoryW((root_ + L"tmp").c_str(), nullptr);
        handoff_ = root_ + L"tmp\\vpx-" + std::to_wstring(GetCurrentProcessId()) + L".txt";
        DeleteFileW(handoff_.c_str());
        std::wstring cmd = L"\"" + exe + L"\" --vpx " + widen(game_) + L" --handoff \"" + handoff_ + L"\"";
        // the run goes with this process: a job that kills it when Visual Pinball closes, crashes or stops
        job_ = CreateJobObjectW(nullptr, nullptr);
        if (job_) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
            li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &li, sizeof li);
        }
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, root_.c_str(), &si, &pi)) {
            const DWORD e = GetLastError();
            if (job_) { CloseHandle(job_); job_ = nullptr; }
            return fail(ei, L"UnSpike: cannot start unspike-launcher.exe (error " + std::to_wstring(e) + L")");
        }
        if (job_ && !AssignProcessToJobObject(job_, pi.hProcess))
            logf("the run is not in a job (error %lu): it may outlive Visual Pinball", GetLastError());
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        run_at_ = now_ms();
        next_try_ = 0;
        logf("Run: %s", narrow(cmd).c_str());
        perfmon::start();  // config\launcher.ini perf=1: Visual Pinball's side of the performance log
        return S_OK;
    }
    void detach() {
        if (sw_) UnmapViewOfFile(sw_);
        if (led_) UnmapViewOfFile(led_);
        sw_ = led_ = nullptr;
        sw_ids_.clear();
        rule_coils_.clear();
        swlist_reads_ = 0;
        swlist_n_ = 0;
        for (auto& r : seen_)
            for (auto& s : r) s = Seen{};
    }
    void stop() {
        perfmon::stop();
        if (job_) TerminateJobObject(job_, 0);
        else if (proc_) TerminateProcess(proc_, 0);
        if (proc_) { CloseHandle(proc_); proc_ = nullptr; logf("Stop"); }
        if (job_) { CloseHandle(job_); job_ = nullptr; }
        if (!handoff_.empty()) DeleteFileW(handoff_.c_str());
        detach();
    }
    bool running() { return proc_ && WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT; }

    // the launcher writes tmp=<the run's volatile folder> and log=<its log> once the switch block is up
    void try_attach(double now) {
        if (now < next_try_) return;
        next_try_ = now + 200;
        if (proc_ && !running()) {
            DWORD code = 0;
            GetExitCodeProcess(proc_, &code);
            logf("the run ended (launcher exit code %lu)", code);
            CloseHandle(proc_);
            proc_ = nullptr;
            detach();
            return;
        }
        if (!sw_) {
            FILE* f = proc_ ? _wfopen(handoff_.c_str(), L"rb") : nullptr;
            if (!f) return;
            char line[1024];
            std::string tmp, log;
            while (fgets(line, sizeof line, f)) {
                std::string l = line;
                while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
                if (l.rfind("tmp=", 0) == 0) tmp = l.substr(4);
                if (l.rfind("log=", 0) == 0) log = l.substr(4);
                if (l.rfind("error=", 0) == 0) logf("the launcher says: %s", l.c_str() + 6);
            }
            fclose(f);
            if (tmp.empty()) return;
            tmp_ = widen(tmp);
            log_ = widen(log);
            sw_ = map_file(tmp_ + L"\\dev\\shm\\padsw", PADSW_BYTES);
            if (sw_ && rd32(sw_, 0) != PADSW_MAGIC) { UnmapViewOfFile(sw_); sw_ = nullptr; }
            if (!sw_) return;
            // what the table said before the game was up
            int early = 0;
            for (u32 k = 1; k < MAX_ID; k++)
                if (said_[k]) { sw_[SW_SCR_HELD + k] = scr_[k]; early++; }
            *reinterpret_cast<volatile u32*>(sw_ + SW_SCR_SRC) = u32('v');
            MemoryBarrier();
            ++*reinterpret_cast<volatile u32*>(sw_ + SW_SCR_GEN);
            logf("attached to %s, %.1f s after Run; %d switch(es) said before", tmp.c_str(), (now - run_at_) / 1000, early);
            // the mechs the table has no object for start as the game leaves them: a motor
            // on its closed stop, a latched post down
            for (size_t k = 0; k < map_.fakes.size(); k++) {
                const Fake& f = map_.fakes[k];
                fake_st_[k] = FakeSt{};
                if (f.latch) {
                    set_fake_switch(f.sw, false);
                    sol_set(f.sol, 0);
                } else {
                    set_fake_switch(f.closed, true);
                    set_fake_switch(f.open, false);
                }
            }
        }
        if (!led_) {
            led_ = map_file(tmp_ + L"\\dev\\shm\\padled", PADLED_BYTES);
            if (led_) logf("output block mapped");
        }
    }
    // the title's switch table, (node, bit) -> id, from the run's log ("[sw] id=..." lines)
    void read_swlist(double now) {
        if (log_.empty() || now < next_swlist_ || swlist_reads_ >= 2) return;
        next_swlist_ = now + 1000;
        FILE* f = _wfsopen(log_.c_str(), L"rb", _SH_DENYNO);
        if (!f) return;
        std::map<std::pair<int, int>, int> ids;
        char line[512];
        while (fgets(line, sizeof line, f)) {
            int id, num, node, bit;
            if (strncmp(line, "[sw] id=", 8) == 0 && sscanf(line, "[sw] id=%d num=%d node=%d bit=%d", &id, &num, &node, &bit) == 4)
                ids[{node, bit}] = id;
        }
        fclose(f);
        if (ids.empty()) return;
        // read until two looks agree: the list is written in one go, but maybe not flushed in one
        swlist_reads_ = ids.size() == swlist_n_ ? swlist_reads_ + 1 : 1;
        swlist_n_ = ids.size();
        sw_ids_ = ids;
        if (swlist_reads_ == 2) logf("switch table: %zu ids", ids.size());
    }

    // ---- the poll
    int led_level(int node, int idx) const {
        if (idx < 96) return led_[LED_VAL + node * 96 + idx];
        if (idx < 96 + int(HI_IDX)) return led_[HI_OFF + node * HI_IDX + idx - 96];
        return 0;
    }
    // a lit RGB insert's value: its colour as VBScript's RGB() makes it, brightest channel at 255,
    // never 0 or 1 (off / on to a table). `order` is how its LEDs are listed ("RGB", "BGR"...)
    static int rgb_value(const int lv[3], const std::string& order) {
        int c[3] = {lv[0], lv[1], lv[2]};
        if (order.size() == 3)
            for (int k = 0; k < 3; k++) {
                const size_t at = order.find("RGB"[k]);
                if (at < 3) c[k] = lv[at];
            }
        const int top = std::max({c[0], c[1], c[2], 1});
        for (int& v : c) v = std::min(255, v * 255 / top);
        return std::max(c[0] | c[1] << 8 | c[2] << 16, 2);
    }
    void lamp_set(int n, int on) {
        auto it = lamp_state_.find(n);
        if (it == lamp_state_.end() || it->second != on) {
            lamp_state_[n] = on;
            lamp_pending_.insert(n);
        }
    }
    void sol_set(int n, int on) {
        auto it = sol_state_.find(n);
        if (it == sol_state_.end() || it->second != on) {
            sol_state_[n] = on;
            sol_pending_.insert(n);
            if (on) sol_unread_on_.insert(n);
        }
    }
    void coil_set(Coil c, int on) {
        for (int n : nums_[c.node][c.idx]) sol_set(n, on);
    }
    int sol(int n) const {
        auto it = sol_state_.find(n);
        return it == sol_state_.end() ? 0 : it->second;
    }
    bool rule(int node, int idx, int& power, int& input) const {  // false: no rule plane (padled < 7)
        if (rd32(led_, 4) < 7) return false;
        const u32 o = u32(node) * COILS + u32(idx);
        power = led_[RULE_PWR + o];
        const u8 raw = led_[RULE_IN + o];
        input = raw & 0x40 ? raw & 0x3F : -1;
        return true;
    }
    bool made(int sid) const {
        if (said_[sid]) return scr_[sid] != 0;
        return sw_ && sw_[SW_MRG + sid] != 0;
    }
    void poll(bool force = false) {
        const double now = now_ms();
        if (!force && now - last_poll_ < 2) return;
        last_poll_ = now;
        if (!sw_ || !led_ || (proc_ && now >= next_try_)) try_attach(now);
        if (!sw_ || !led_ || rd32(led_, 0) != PADLED_MAGIC) return;
        read_swlist(now);
        polls_++;
        // a node board's stepper the table shows (Rush's drum clock, JAWS's fin): its last known place
        const u32 ver = rd32(led_, 4);
        for (auto& [n, st] : map_.mechs)
            if (ver >= 8 && st.node >= 0 && st.node < int(NODES) && st.idx >= 0 && st.idx < 4 && (led_[STEP_CFG + st.node] >> st.idx & 1))
                mech_pos_[n] = int(rd32(led_, STEP_POS + u32(st.node * 4 + st.idx) * 4));
        if (map_.magnet_mode_mech >= 0) mech_pos_[map_.magnet_mode_mech] = ver >= 9 ? int(rd32(led_, MAG_MODE)) : 0;
        // lamps: raw levels (raw_lamp_rewrite), the map's groups, then every LED a table might name directly
        for (auto& [n, c] : map_.raw_lamps) lamp_set(n, led_level(c.node, c.idx));
        for (auto& [n, leds] : map_.lamp_groups) {
            int lv[3] = {}, top = 0;
            for (size_t k = 0; k < leds.size(); k++) {
                const int v = led_level(leds[k].node, leds[k].idx);
                if (k < 3) lv[k] = v;
                top = std::max(top, v);
            }
            auto rgb = map_.rgb_groups.find(n);
            if (top < LAMP_ON) lamp_set(n, 0);
            else if (rgb != map_.rgb_groups.end()) lamp_set(n, rgb_value(lv, rgb->second));
            else lamp_set(n, 1);
        }
        for (int node = 0; node < int(NODES); node++)
            for (int idx = 0; idx < 96; idx++) {
                const int n = 1000 + node * 100 + idx;
                if (!map_.lamp_groups.count(n)) lamp_set(n, led_[LED_VAL + node * 96 + idx] >= LAMP_ON);
            }
        // coils
        const u32 tps = rd32(led_, DRIVE_TPS);
        std::map<int, std::vector<Coil>> rule_coils;
        for (int node = 0; node < int(NODES); node++)
            for (int idx = 0; idx < int(COILS); idx++) {
                const u32 o = u32(node) * COILS + u32(idx);
                const u8 count = led_[LED_COIL + o];
                const u32 until = rd32(led_, DRIVE_UNTIL + 4 * o);
                Seen& s = seen_[node][idx];
                int on = sol(nums_[node][idx][0]);
                if (!s.valid) {
                    s = {true, count, until};
                    continue;
                }
                if (count != s.count || (until && until != s.until)) {
                    // a fire landed: on for the command's pulse + hold
                    const double len = tps ? double(rd16(led_, DRIVE_PULSE_T + 2 * o) + rd16(led_, DRIVE_HOLD_T + 2 * o)) * 1000.0 / tps : 0;
                    off_at_[node][idx] = now + std::max(len, MIN_PULSE_MS);
                    on = 1;
                } else if (until == 0 && s.until != 0) {
                    on = 0;  // an OFF landed
                } else if (on && now >= off_at_[node][idx]) {
                    on = 0;
                }
                s.count = count;
                s.until = until;
                // a board-fired coil: on exactly while the input its rule names is made
                int power = 0, input = -1;
                if (rule(node, idx, power, input) && power && input >= 0) {
                    auto it = sw_ids_.find({node, input});
                    if (it != sw_ids_.end() && it->second > 0 && it->second < int(MAX_ID)) {
                        rule_coils[it->second].push_back({node, idx});
                        if (made(it->second)) on = 1;
                        else if (off_at_[node][idx] <= now) on = 0;
                    }
                }
                coil_set({node, idx}, on);
            }
        rule_coils_ = rule_coils;
        // "flippers armed": core.vbs's GameOnSolenoid
        if (map_.game_on) {
            int armed = 0;
            for (auto& c : map_.game_on_coils) {
                int power = 0, input = -1;
                if (!rule(c.node, c.idx, power, input) || power) armed = 1;
            }
            sol_set(map_.game_on, armed);
        }
        // a motor the table has no object for: its coil fires, the end stop it
        // leaves opens at once and the other closes travel_ms later
        for (size_t k = 0; k < map_.fakes.size(); k++) {
            const Fake& f = map_.fakes[k];
            FakeSt& st = fake_st_[k];
            if (f.latch) {
                // the game fires both coils to catch (an opto rule) and lets go by clearing the
                // up coil's rule while the down coil fires: up on = up; down on, up not = down
                const bool up_on = sol(nums_[f.up.node][f.up.idx][0]) != 0, down_on = sol(nums_[f.down.node][f.down.idx][0]) != 0;
                bool state = st.up;
                if (up_on && !st.was_up) state = true;
                else if (down_on && !up_on && (!st.was_down || st.was_up)) state = false;
                st.was_up = up_on;
                st.was_down = down_on;
                if (state != st.up) {
                    st.up = state;
                    set_fake_switch(f.sw, state);
                    sol_set(f.sol, state ? 1 : 0);
                }
                continue;
            }
            if (sol(nums_[f.coil.node][f.coil.idx][0]) && !st.moving) {
                st.moving = now + f.travel;
                set_fake_switch(st.open ? f.open : f.closed, false);
            }
            if (st.moving && now >= st.moving) {
                st.moving = 0;
                st.open = !st.open;
                set_fake_switch(st.open ? f.open : f.closed, true);
            }
        }
    }
    // padcontroller.lamp_frame: the changed lamps PadFrameLamps named (all, if it named none),
    // then every stepper whose position moved since the last frame; the other changes are dropped
    void lamp_frame(std::vector<std::pair<int, int>>& lamps, std::vector<std::pair<std::wstring, int>>& mechs) {
        for (int n : lamp_pending_)
            if (!frame_filter_ || frame_lamps_.count(n)) lamps.push_back({n, lamp_state_[n]});
        lamp_pending_.clear();
        for (auto& [n, pos] : mech_pos_) {
            auto it = frame_mechs_.find(n);
            if (it == frame_mechs_.end() || it->second != pos) mechs.push_back({L"mech:" + std::to_wstring(n), pos});
            frame_mechs_[n] = pos;
        }
    }
    std::vector<std::pair<int, int>> changed_lamps() {
        std::vector<std::pair<int, int>> out;
        for (int n : lamp_pending_) out.push_back({n, lamp_state_[n]});
        lamp_pending_.clear();
        return out;
    }
    // A pulse that came and went between two reads is reported ON now and OFF at
    // the next read, so the table's SolCallback still sees it fire.
    std::vector<std::pair<int, int>> changed_solenoids() {
        std::vector<std::pair<int, int>> out;
        std::set<int> again;
        for (int n : sol_pending_) {
            if (n > map_.sol_max) continue;
            int on = sol_state_[n];
            if (!on && sol_unread_on_.count(n)) {
                on = 1;
                again.insert(n);
            }
            out.push_back({n, on});
        }
        sol_pending_ = again;
        sol_unread_on_.clear();
        return out;
    }
    std::wstring status() {
        int lamps_on = 0;
        for (auto& [n, v] : lamp_state_) lamps_on += v != 0;
        std::wstring sols;
        for (auto& [n, v] : sol_state_)
            if (v && n <= map_.sol_max) sols += (sols.empty() ? L"" : L",") + std::to_wstring(n);
        wchar_t b[512];
        swprintf(b, 512, L"{\"game\":\"%hs\",\"running\":%s,\"attached\":%s,\"outputs\":%s,\"switch_ids\":%zu,\"polls\":%lu,"
                         L"\"lamps_on\":%d,\"sols_on\":[%s]}",
                 game_.c_str(), running() ? L"true" : L"false", sw_ ? L"true" : L"false",
                 led_ && rd32(led_, 0) == PADLED_MAGIC ? L"true" : L"false", sw_ids_.size(), polls_, lamps_on, sols.c_str());
        return b;
    }
};

HRESULT Controller::invoke(DISPID id, REFIID, LCID, WORD flags, DISPPARAMS* dp, VARIANT* res, EXCEPINFO* ei, UINT*) {
    std::lock_guard lk(mu_);
    const bool put = (flags & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF)) != 0;
    // positional arguments in call order; a put's value apart
    std::vector<VARIANT*> a;
    VARIANT* val = nullptr;
    if (dp) {
        const UINT named = put ? dp->cNamedArgs : 0;
        if (put && dp->cArgs) val = &dp->rgvarg[0];
        for (UINT k = dp->cArgs; k > named; k--) a.push_back(&dp->rgvarg[k - 1]);
    }
    auto arg = [&](size_t k) { return k < a.size() ? a[k] : nullptr; };
    if (res) VariantInit(res);

    switch (id) {
    case D_SWITCH:
        if (put) set_switch(arg_int(arg(0)), arg_bool(val));
        else ret_bool(res, get_switch(arg_int(arg(0))));
        return S_OK;
    case D_CHANGEDLAMPS:
        poll();
        ret_pairs(res, changed_lamps());
        return S_OK;
    case D_CHANGEDSOLENOIDS:
        poll();
        ret_pairs(res, changed_solenoids());
        return S_OK;
    case D_EMPTY: return S_OK;
    case D_LAMP: {
        if (put) return S_OK;
        poll();
        const int n = arg_int(arg(0));
        auto it = lamp_state_.find(n);
        if (map_.raw_lamps.count(n)) ret_int(res, it != lamp_state_.end() ? it->second : 0);   // the level itself
        else ret_bool(res, it != lamp_state_.end() && it->second);
        return S_OK;
    }
    case D_SOLENOID:
        if (put) return S_OK;
        poll();
        ret_bool(res, sol(arg_int(arg(0))) != 0);
        return S_OK;
    case D_RUN: return run(ei);
    case D_STOP: stop(); return S_OK;
    case D_PAUSE:
        if (put) paused_ = arg_bool(val);
        else ret_bool(res, paused_);
        return S_OK;
    case D_RUNNING: ret_bool(res, running()); return S_OK;
    case D_VERSION: ret_str(res, kVersion); return S_OK;
    case D_GAMENAME:
    case D_ROMNAME:
        if (put) {
            const std::string g = narrow(arg_str(val));
            if (g != map_.title && !load_map(g))
                logf("GameName %s: UnSpike has no map for it; running %s", g.c_str(), map_.title.c_str());
        } else {
            ret_str(res, widen(game_));
        }
        return S_OK;
    case D_ANYTHING:
        if (put) return S_OK;
        if (res) { res->vt = VT_DISPATCH; res->pdispVal = new Anything(); }
        return S_OK;
    case D_GETMECH: {
        if (put) return S_OK;
        poll();
        auto it = mech_pos_.find(arg_int(arg(0)));
        ret_int(res, it != mech_pos_.end() ? it->second : 0);
        return S_OK;
    }
    case D_ZERO:
        if (!put) ret_int(res, 0);
        return S_OK;
    case D_STATUS: ret_str(res, status()); return S_OK;
    case D_TRUE: if (!put) ret_bool(res, true); return S_OK;
    case D_FALSE: if (!put) ret_bool(res, false); return S_OK;
    case D_NOTHING: return S_OK;
    case D_NOTE:   // the table's own report of a call that failed under On Error Resume Next
        if (put) logf("table: %s", narrow(arg_str(val)).c_str());
        return S_OK;
    case D_BATCHVERSION:
        if (!put) ret_int(res, 1);
        return S_OK;
    case D_GETSWITCHES: {   // PadGetSwitches(Array(n, ...)): each switch's level, in order
        if (put) return S_OK;
        std::vector<VARIANT> ns;
        if (!arg_list(arg(0), ns)) return fail(ei, L"PadGetSwitches expects an array of switch numbers");
        SAFEARRAYBOUND b = {ULONG(ns.size()), 0};
        SAFEARRAY* sa = SafeArrayCreate(VT_VARIANT, 1, &b);
        for (LONG k = 0; k < LONG(ns.size()); k++) {
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_BOOL;
            v.boolVal = get_switch(arg_int(&ns[k])) ? VARIANT_TRUE : VARIANT_FALSE;
            SafeArrayPutElement(sa, &k, &v);
        }
        clear_list(ns);
        if (res) { res->vt = VT_ARRAY | VT_VARIANT; res->parray = sa; }
        else SafeArrayDestroy(sa);
        return S_OK;
    }
    case D_FRAMELAMPS: {    // PadFrameLamps lights.Keys, callbacks.Keys: the lamps a frame reports
        frame_lamps_.clear();
        for (VARIANT* g : a) {
            std::vector<VARIANT> ns;
            arg_list(g, ns);
            for (auto& n : ns) frame_lamps_.insert(arg_int(&n));
            clear_list(ns);
        }
        frame_filter_ = true;
        return S_OK;
    }
    case D_SWITCHBATCH: {   // PadSwitchBatch Array(n, level, n, level, ...)
        std::vector<VARIANT> e;
        if (!arg_list(arg(0), e) || e.size() % 2) {
            clear_list(e);
            return fail(ei, L"PadSwitchBatch expects number and level pairs");
        }
        for (size_t k = 0; k + 1 < e.size(); k += 2) set_switch(arg_int(&e[k]), arg_bool(&e[k + 1]));
        clear_list(e);
        return S_OK;
    }
    case D_LAMPFRAME: {
        if (put) return S_OK;
        poll();
        std::vector<std::pair<int, int>> lamps;
        std::vector<std::pair<std::wstring, int>> mechs;
        lamp_frame(lamps, mechs);
        ret_frame(res, mechs, lamps);
        return S_OK;
    }
    default: break;
    }
    if (id >= D_DYNAMIC) {  // a property this object does not know: kept, read back
        if (put) {
            VARIANT& v = props_[id];
            VariantClear(&v);
            if (val) VariantCopyInd(&v, val);
        } else if (res) {
            auto it = props_.find(id);
            if (it != props_.end()) VariantCopy(res, &it->second);
            else ret_int(res, 0);
        }
        return S_OK;
    }
    return DISP_E_MEMBERNOTFOUND;
}

// --- the class factory and the DLL's exports ---------------------------------
class Factory : public IClassFactory {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** pp) override {
        if (riid == IID_IUnknown || riid == IID_IClassFactory) { *pp = this; return S_OK; }
        *pp = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** pp) override {
        *pp = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        auto* c = new Controller();
        const HRESULT hr = c->QueryInterface(riid, pp);
        c->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&g_locks);
        else InterlockedDecrement(&g_locks);
        return S_OK;
    }
} g_factory;

bool reg_set(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    HKEY k;
    if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    const LONG r = RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                                  DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, LPVOID) {
    if (why == DLL_PROCESS_ATTACH) {
        g_mod = inst;
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void** pp) {
    if (clsid != CLSID_Controller) {
        *pp = nullptr;
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    return g_factory.QueryInterface(riid, pp);
}

extern "C" HRESULT __stdcall DllCanUnloadNow() { return g_objects == 0 && g_locks == 0 ? S_OK : S_FALSE; }

// For the current user only (HKCU\Software\Classes): no administrator needed.
// unspike-launcher registers it whenever it prepares a table; register-vpx.exe
// does the same (and can uninstall / update).
extern "C" HRESULT __stdcall DllRegisterServer() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_mod, path, MAX_PATH);
    const std::wstring cls = std::wstring(L"Software\\Classes\\CLSID\\") + kClsid;
    const std::wstring prog = std::wstring(L"Software\\Classes\\") + kProgId;
    const bool ok = reg_set(HKEY_CURRENT_USER, cls, nullptr, L"UnSpike Controller for Visual Pinball") &&
                    reg_set(HKEY_CURRENT_USER, cls + L"\\InprocServer32", nullptr, path) &&
                    reg_set(HKEY_CURRENT_USER, cls + L"\\InprocServer32", L"ThreadingModel", L"Apartment") &&
                    reg_set(HKEY_CURRENT_USER, cls + L"\\ProgID", nullptr, kProgId) &&
                    reg_set(HKEY_CURRENT_USER, prog, nullptr, L"UnSpike Controller for Visual Pinball") &&
                    reg_set(HKEY_CURRENT_USER, prog + L"\\CLSID", nullptr, kClsid);
    return ok ? S_OK : E_FAIL;
}

extern "C" HRESULT __stdcall DllUnregisterServer() {
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\CLSID\\") + kClsid).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\") + kProgId).c_str());
    return S_OK;
}
