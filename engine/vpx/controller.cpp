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
// D. Vanderburgh, A. J. Bergh), reduced to what a table needs. No B2S: the table
// starts B2S.Server itself. DOF only through unspike-dof.exe, when Config > DOF
// turns it on (namespace dof below).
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
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cwctype>
#include <deque>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "maps.h"
#include "json.h"
#include "b2s_settings.h"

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
constexpr u32 LED_VAL = 20, LED_COIL = 1556, LED_LVL = 1812, DRIVE_TPS = 4780, DRIVE_UNTIL = 4784, DRIVE_PULSE_T = 5808,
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
    std::map<int, Coil> raw_coils;           // raw_coil_rewrite: a number 1-999 -> one coil's drive level, 0..255 (PAD-2023)
    std::map<int, std::string> rgb_groups;   // numbers whose three LEDs are an insert's colour -> "RGB", "BGR"...
    std::vector<Fake> fakes;

    std::string game;                        // the card it runs: a variant's `game`, else its title
    std::map<int, Coil> mechs;               // GetMech(n) -> a node board's stepper [node, motor] (PAD-1228)
    int magnet_mode_mech = -1;               // GetMech(n) -> the Mag Sensor board's mode (Metallica), -1 none

    // What DOF hears, in the ORIGINAL ROM's numbers (padcontroller.py's VpxMap._load_dof): the
    // table's DOF config is keyed by the S/L/W numbers VPinMAME reported, so each is the map's own
    // key read backwards. A solenoid's number, or its `dof` (null: never sent); a lamp named l<n>
    // (lamp n) or f<n> (flasher solenoid n); every table switch number switch_rewrite sends to a
    // SPIKE 2 id; and the dof_only_* outputs the table itself never uses.
    std::map<int, Coil> dof_sols;                     // S number -> coil
    std::map<int, std::vector<Coil>> dof_lamps;       // L number -> LEDs, lit when any is
    std::map<int, std::vector<Coil>> dof_flashers;    // S number -> LEDs, at the brightest one's level
    std::map<int, std::vector<int>> dof_switches;     // SPIKE 2 id -> W numbers

    void load_dof(const unspike::json::Value& m) {
        using unspike::json::Value;
        for (auto& [k, v] : m["solenoids"].obj) {
            if (k == "_" || v.type != Value::Object) continue;
            const Value* d = v.get("dof");
            if (d && d->is_null()) continue;
            const int n = d ? d->i() : atoi(k.c_str());
            if (n > 0 && n < 1000) dof_sols[n] = {v["coil"][0].i(), v["coil"][1].i()};
        }
        for (auto& [k, v] : m["lamps"].obj) {
            if (k.size() < 2 || v.type != Value::Object || !v["leds"].size()) continue;
            const char kind = char(tolower(static_cast<unsigned char>(k[0])));
            size_t e = 1;
            while (e < k.size() && isdigit(static_cast<unsigned char>(k[e]))) e++;
            // l<n> or f<n>, then at most one letter (l12a: a second LED group of lamp 12), or a
            // variant letter plus an RGB channel (l23bR: turtles_pro_rgb's split inserts: DOF
            // still hears the lamp's own number, fed by every channel's LED)
            const size_t suf = k.size() - e;
            const bool rgb_channel = suf == 2 && isalpha(static_cast<unsigned char>(k[e])) &&
                                     (k[e + 1] == 'R' || k[e + 1] == 'G' || k[e + 1] == 'B');
            if ((kind != 'l' && kind != 'f') || e == 1 || (suf > 1 && !rgb_channel) ||
                (e < k.size() && !isalpha(static_cast<unsigned char>(k[e]))))
                continue;
            auto& leds = (kind == 'l' ? dof_lamps : dof_flashers)[atoi(k.c_str() + 1)];
            for (auto& l : v["leds"].arr) {
                const Coil c{l[0].i(), l[1].i()};
                if (std::find(leds.begin(), leds.end(), c) == leds.end()) leds.push_back(c);
            }
        }
        for (auto& [k, v] : m["dof_only_lamps"].obj) {
            const int n = atoi(k.c_str());
            if (k == "_" || n <= 0 || n >= 1000 || dof_lamps.count(n) || v.size() != 2) continue;
            dof_lamps[n] = {{v[0].i(), v[1].i()}};
        }
        for (auto& [k, v] : switch_rewrite)
            if (v > 0) dof_switches[v].push_back(k);
        for (auto& [k, v] : m["dof_only_solenoids"].obj) {
            const int n = atoi(k.c_str());
            if (k == "_" || n <= 0 || n >= 1000 || dof_sols.count(n) || dof_flashers.count(n) || v.size() != 2) continue;
            dof_sols[n] = {v[0].i(), v[1].i()};
        }
    }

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
                // `raw`: the call reads a raw_lamp_rewrite or raw_coil_rewrite level (PAD-2023)
                if (k == "_" || v.type != unspike::json::Value::Object || !v["leds"].size() || v.get("raw")) continue;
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
        // PAD-2023: a coil the game drives as a position, not on/off (TMNT LE's GLIDER DIVERTER
        // SERVO: 150 left, 190 centre, 230 right): the number reads that coil's drive level
        for (auto& [k, v] : m["raw_coil_rewrite"].obj) {
            const int n = atoi(k.c_str());
            if (k == "_" || n < 1 || n > 999 || v.size() != 2) continue;
            const int node = v[0].i(-1), coil = v[1].i(-1);
            if (node < 0 || node >= int(NODES) || coil < 0 || coil >= int(COILS)) continue;
            raw_coils[n] = {node, coil};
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
        load_dof(m);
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
    D_DOFINIT, D_SHADOWDOFINIT, D_DOF, D_DOFFINISH, D_B2SOFF,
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
    {L"padb2s", D_FALSE}, {L"padb2sfinish", D_NOTHING}, {L"padsolenoid", D_NOTHING}, {L"padnote", D_NOTE},
    // DOF (UnSpike.vbs, a shadow table's bridge): UnSpike's own host, Config > DOF
    {L"paddofinit", D_DOFINIT}, {L"padshadowdofinit", D_SHADOWDOFINIT}, {L"paddof", D_DOF},
    {L"paddoffinish", D_DOFFINISH}, {L"padb2soff", D_B2SOFF},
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

// --- DOF: where it is installed, and the host process (unspike-dof.exe) --------------
// padcontroller.py's DofHost, reduced: UnSpike's Config > DOF picks the backend (config\launcher.ini
// [dof] backend = off | auto | libdof | legacy, default off), unspike-dof.exe runs it, and the poll
// feeds it the machine's S/L/W in the ROM's numbers. One owner for the cabinet's devices: no host
// while B2S.Server's own DirectOutput plugin, or VPX 10.9's Plugin.DOF beside Plugin.B2S, has them.
namespace dof {

bool is_dir(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
bool is_file(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
std::wstring expand(const std::wstring& s) {
    wchar_t b[MAX_PATH * 2];
    const DWORD n = ExpandEnvironmentStringsW(s.c_str(), b, DWORD(std::size(b)));
    return n && n <= std::size(b) ? std::wstring(b) : s;
}
std::wstring dir_of(const std::wstring& p) {
    const size_t k = p.find_last_of(L"\\/");
    return k == std::wstring::npos ? std::wstring() : p.substr(0, k);
}
std::wstring ini_get(const std::wstring& file, const wchar_t* sec, const wchar_t* key, const wchar_t* def = L"") {
    if (file.empty()) return def;
    wchar_t b[1024];
    GetPrivateProfileStringW(sec, key, def, b, DWORD(std::size(b)), file.c_str());
    return b;
}

struct Config {
    std::wstring backend = L"off";   // off | auto | libdof | legacy
    std::wstring dll;                // libdof: a dof64.dll of the user's choosing
    bool b2s_off = false;            // no B2S backglass while UnSpike hosts DOF (b2s_backglass = off)
};
Config config() {
    const std::wstring ini = module_dir() + L"config\\launcher.ini";
    Config c;
    c.backend = ini_get(ini, L"dof", L"backend", L"off");
    for (auto& ch : c.backend) ch = wchar_t(towlower(ch));
    c.dll = expand(ini_get(ini, L"dof", L"dll"));
    c.b2s_off = ini_get(ini, L"dof", L"b2s_backglass", L"on") == L"off";
    return c;
}

// the Visual Pinball this runs in: its exe, and its version (10.9 has libdof and Plugin.DOF)
std::wstring host_exe() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return p;
}
bool host_version(int& major, int& minor) {
    const std::wstring exe = host_exe();
    DWORD h = 0;
    const DWORD n = GetFileVersionInfoSizeW(exe.c_str(), &h);
    if (!n) return false;
    std::vector<char> buf(n);
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(exe.c_str(), 0, n, buf.data()) ||
        !VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fi), &len) || !fi)
        return false;
    major = HIWORD(fi->dwFileVersionMS);
    minor = LOWORD(fi->dwFileVersionMS);
    return true;
}

// VPX 10.9's settings folder and VPinballX.ini (the user's, else a portable one beside the exe)
std::wstring pref_dir() { return expand(L"%APPDATA%\\VPinballX\\10.9"); }
std::wstring vpx_ini() {
    const std::wstring user = pref_dir() + L"\\VPinballX.ini";
    if (is_file(user)) return user;
    const std::wstring portable = dir_of(host_exe()) + L"\\VPinballX.ini";
    return is_file(portable) ? portable : std::wstring();
}

// libdof's base: the folder that holds directoutputconfig\ (VPX 10.9's DOFPlugin: [Plugin.DOF]
// DOFPath, else the settings folder; padcontroller.py's _native_dof_base_dir)
std::wstring libdof_base(const std::wstring& ini) {
    std::wstring p = expand(ini_get(ini, L"Plugin.DOF", L"DOFPath"));
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    if (!p.empty()) {
        const size_t k = p.find_last_of(L"\\/");
        std::wstring last = p.substr(k == std::wstring::npos ? 0 : k + 1);
        for (auto& ch : last) ch = wchar_t(towlower(ch));
        return last == L"directoutputconfig" ? dir_of(p) : p;
    }
    if (is_dir(pref_dir() + L"\\directoutputconfig")) return pref_dir();
    if (!ini.empty() && is_dir(dir_of(ini) + L"\\directoutputconfig")) return dir_of(ini);
    return {};
}
// VPX 10.9's dof64.dll: the one Config names, the host's plugins\dof, else a VPX 10.9 installed
// beside a VPX 10.8 that runs the table (its settings folder names no exe: only the first two)
std::wstring libdof_dll(const Config& c) {
    if (!c.dll.empty()) return is_file(c.dll) ? c.dll : std::wstring();
    const std::wstring host = dir_of(host_exe());
    for (const wchar_t* sub : {L"\\plugins\\dof\\dof64.dll", L"\\dof\\dof64.dll", L"\\dof64.dll"})
        if (is_file(host + sub)) return host + sub;
    return {};
}

// B2S.Server's own DirectOutput plugin (Plugins64\DirectOutput or Plugins\DirectOutput beside
// B2SBackglassServer.dll): it drives the cabinet from inside B2S.Server; "" when there is none
std::wstring b2s_dof_plugin() {
    wchar_t clsid[64];
    LONG n = sizeof clsid;
    if (RegQueryValueW(HKEY_CLASSES_ROOT, L"B2S.Server\\CLSID", clsid, &n) != ERROR_SUCCESS) return {};
    for (REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
        HKEY k;
        if (RegOpenKeyExW(HKEY_CLASSES_ROOT, (std::wstring(L"CLSID\\") + clsid + L"\\InprocServer32").c_str(), 0,
                          KEY_READ | view, &k) != ERROR_SUCCESS)
            continue;
        wchar_t code[MAX_PATH * 2];
        DWORD sz = sizeof code, type = 0;
        const LONG r = RegQueryValueExW(k, L"CodeBase", nullptr, &type, reinterpret_cast<BYTE*>(code), &sz);
        RegCloseKey(k);
        if (r != ERROR_SUCCESS) continue;
        std::wstring p = code;
        if (p.rfind(L"file:///", 0) == 0) p = p.substr(8);
        for (auto& ch : p)
            if (ch == L'/') ch = L'\\';
        const std::wstring dir = dir_of(p);
        for (const wchar_t* sub : {L"\\Plugins64\\DirectOutput", L"\\Plugins\\DirectOutput"})
            if (is_dir(dir + sub) || is_file(dir + sub + L".lnk")) return dir + sub;
    }
    return {};
}
// the folder of the table being played: the path UnSpike.vbs passes, else Visual Pinball's
// current directory (the table's folder: UnSpike.vbs reads its own path from ".")
std::wstring table_dir(const std::wstring& table) {
    std::wstring d = dir_of(table);
    if (d.empty()) {
        wchar_t b[MAX_PATH * 2];
        const DWORD n = GetCurrentDirectoryW(DWORD(std::size(b)), b);
        if (n && n < std::size(b)) d = b;
    }
    while (d.size() > 3 && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    return d;
}
// DirectOutput registered for COM (legacy DOF), and its folder (its DirectOutput.log goes there)
bool legacy_registered() {
    CLSID c;
    return SUCCEEDED(CLSIDFromProgID(L"DirectOutput.ComObject", &c));
}
std::wstring legacy_dir() {
    wchar_t b[MAX_PATH * 2];
    DWORD sz = sizeof b;
    if (RegGetValueW(HKEY_CURRENT_USER, L"SOFTWARE\\DirectOutput\\DirectOutput", L"InstallPath", RRF_RT_REG_SZ,
                     nullptr, b, &sz) == ERROR_SUCCESS && is_dir(b))
        return b;
    return {};
}

struct Event { char kind; int number, value; bool state; };

// unspike-dof.exe: started once, fed from a thread of its own (the poll never waits on DOF), and
// told END when the table ends, so DOF's Finish releases the outputs. A job ends it with Visual
// Pinball.
class Host {
public:
    std::atomic<bool> up{false};
    ~Host() { finish(); }

    // "" when DOF is up; else why not
    std::string start(const std::wstring& exe, const std::wstring& args, const std::wstring& cwd) {
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        HANDLE in_r = nullptr, out_w = nullptr;
        if (!CreatePipe(&in_r, &in_, &sa, 0) || !CreatePipe(&out_, &out_w, &sa, 0)) return "no pipe for unspike-dof.exe";
        SetHandleInformation(in_, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(out_, HANDLE_FLAG_INHERIT, 0);
        HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        // only the three handles it needs, whatever else Visual Pinball left inheritable
        SIZE_T asz = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &asz);
        std::vector<char> abuf(asz);
        auto* al = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(abuf.data());
        InitializeProcThreadAttributeList(al, 1, 0, &asz);
        HANDLE inherit[3] = {in_r, out_w, nul};
        UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, nullptr, nullptr);
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = in_r;
        si.StartupInfo.hStdOutput = out_w;
        si.StartupInfo.hStdError = nul;
        si.lpAttributeList = al;
        std::wstring cmd = L"\"" + exe + L"\" " + args;
        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                       CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                       cwd.empty() ? nullptr : cwd.c_str(), &si.StartupInfo, &pi);
        const DWORD err = GetLastError();
        DeleteProcThreadAttributeList(al);
        CloseHandle(in_r);
        CloseHandle(out_w);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        if (!ok) {
            close_all();
            return "cannot start unspike-dof.exe (error " + std::to_string(err) + ")";
        }
        job_ = CreateJobObjectW(nullptr, nullptr);
        if (job_) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
            li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &li, sizeof li);
            AssignProcessToJobObject(job_, pi.hProcess);
        }
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        reader_ = std::thread([this] { read(); });
        // DOF opens the cabinet's devices before it answers (spike2-vpx waits 20 s too)
        std::string first;
        {
            std::unique_lock lk(mu_);
            cv_.wait_for(lk, std::chrono::seconds(20), [this] { return !first_.empty() || reader_done_; });
            first = first_;
        }
        if (first != "UP") {
            kill();
            return first.rfind("ERR ", 0) == 0 ? first.substr(4)
                   : first.empty()           ? "unspike-dof.exe did not answer in 20 s"
                                             : "unspike-dof.exe said: " + first;
        }
        up = true;
        writer_ = std::thread([this] { write(); });
        return {};
    }
    // a frame's events: a state (S/L/W, and a script's E) goes only when it changed;
    // with state false, every one goes (the script's own DOF calls, pulses included)
    void post(const std::vector<Event>& evs) {
        if (!up) return;
        std::lock_guard lk(mu_);
        bool any = false;
        for (auto& e : evs) {
            auto it = state_.find({e.kind, e.number});
            if (e.state && it != state_.end() && it->second == e.value) continue;
            state_[{e.kind, e.number}] = e.value;
            q_.push_back(line(e.kind, e.number, e.value));
            any = true;
        }
        if (any) cv_.notify_all();
    }
    // every output this host set back to 0 (the game stopped, or another map took over)
    void zero() {
        if (!up) return;
        std::lock_guard lk(mu_);
        for (auto& [k, v] : state_)
            if (v) q_.push_back(line(k.first, k.second, 0));
        state_.clear();
        cv_.notify_all();
    }
    void finish() {
        if (!proc_) return;
        if (up) {
            zero();
            {
                std::lock_guard lk(mu_);
                closing_ = true;
            }
            cv_.notify_all();
            if (writer_.joinable()) writer_.join();
            // DOF's Finish releases the outputs: give it the time spike2-vpx gives it
            if (WaitForSingleObject(proc_, 5000) != WAIT_OBJECT_0) logf("DOF: unspike-dof.exe did not finish in 5 s; ended");
        }
        kill();
        up = false;
    }

private:
    HANDLE job_ = nullptr, proc_ = nullptr, in_ = nullptr, out_ = nullptr;
    std::thread reader_, writer_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::string> q_;
    bool closing_ = false, reader_done_ = false;
    std::string first_;
    std::map<std::pair<char, int>, int> state_;

    static std::string line(char k, int n, int v) {
        char b[48];
        snprintf(b, sizeof b, "%c %d %d\n", k, n, v);
        return b;
    }
    void read() {
        std::string buf;
        char b[512];
        DWORD n = 0;
        while (ReadFile(out_, b, sizeof b, &n, nullptr) && n) {
            buf.append(b, n);
            for (size_t e; (e = buf.find('\n')) != std::string::npos; buf.erase(0, e + 1)) {
                std::string l = buf.substr(0, e);
                while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
                if (l.empty()) continue;
                std::lock_guard lk(mu_);
                if (first_.empty()) {
                    first_ = l;
                    cv_.notify_all();
                } else {
                    logf("DOF: %s", l.c_str());   // an event DOF refused (said once each)
                }
            }
        }
        std::lock_guard lk(mu_);
        reader_done_ = true;
        cv_.notify_all();
    }
    void write() {
        for (;;) {
            std::string chunk;
            bool done;
            {
                std::unique_lock lk(mu_);
                cv_.wait(lk, [this] { return !q_.empty() || closing_; });
                for (auto& l : q_) chunk += l;
                q_.clear();
                done = closing_;
            }
            if (done) chunk += "END\n";
            DWORD w = 0;
            if (!chunk.empty() && !WriteFile(in_, chunk.data(), DWORD(chunk.size()), &w, nullptr)) {
                logf("DOF: unspike-dof.exe went away (error %lu)", GetLastError());
                up = false;
                return;
            }
            if (done) return;
        }
    }
    void kill() {
        if (job_) TerminateJobObject(job_, 0);
        else if (proc_) TerminateProcess(proc_, 0);
        if (proc_) WaitForSingleObject(proc_, 2000);
        if (writer_.joinable()) {   // its WriteFile fails once the process is gone
            {
                std::lock_guard lk(mu_);
                closing_ = true;
            }
            cv_.notify_all();
            writer_.join();
        }
        if (reader_.joinable()) reader_.join();   // the pipe closed with the process
        close_all();
    }
    void close_all() {
        for (HANDLE* h : {&job_, &proc_, &in_, &out_})
            if (*h && *h != INVALID_HANDLE_VALUE) { CloseHandle(*h); }
        job_ = proc_ = in_ = out_ = nullptr;
    }
};

}  // namespace dof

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

    // DOF (Config > DOF): unspike-dof.exe, fed the machine's S/L/W at each poll
    std::unique_ptr<dof::Host> dof_;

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
        if (dof_) dof_->zero();   // another title's numbers: what the old one lit goes dark
        mech_pos_.clear();
        frame_filter_ = false;
        frame_lamps_.clear();
        frame_mechs_.clear();
        logf("map %s: %zu solenoids, %zu lamp groups (%zu RGB); DOF: %zu S, %zu L, %zu flashers, %zu switches",
             map_.title.c_str(), map_.solenoids.size(), map_.lamp_groups.size(), map_.rgb_groups.size(),
             map_.dof_sols.size(), map_.dof_lamps.size(), map_.dof_flashers.size(), map_.dof_switches.size());
        return true;
    }
    virtual ~Controller() {
        stop();
        dof_finish();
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
        if (dof_) dof_->zero();   // the game stops: its toys go off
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
        for (auto& [n, c] : map_.raw_coils) lamp_set(n, led_[LED_LVL + u32(c.node) * COILS + u32(c.idx)]);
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
        dof_poll();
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
    // ---- DOF
    // UnSpike's own DOF for the ROM name the backglass and DOF know the table by. True when it is
    // up; false when Config > DOF is off, another DOF owns the cabinet, or it cannot start (the log
    // says which). `shadow`: a shadow table, whose controller.vbs has already started B2S.Server.
    bool dof_init(const std::wstring& rom, const std::wstring& table, bool shadow) {
        if (dof_ && dof_->up) return true;   // the table's Reset key: the one that is up stays
        const dof::Config cfg = dof::config();
        auto off = [&](const std::string& why) {
            logf("DOF for %s: off - %s", narrow(rom).c_str(), why.c_str());
            return false;
        };
        if (cfg.backend == L"off") return off("Config > DOF is off");
        if (cfg.backend != L"auto" && cfg.backend != L"libdof" && cfg.backend != L"legacy")
            return off("unknown backend " + narrow(cfg.backend) + " in config\\launcher.ini [dof]");
        // one owner for the cabinet's devices (padcontroller.py's dof_init and shadow_dof_init)
        int major = 0, minor = 0;
        dof::host_version(major, minor);
        const bool v109 = major > 10 || (major == 10 && minor >= 9);
        const std::wstring ini = dof::vpx_ini();
        const bool plugin_dof = v109 && dof::ini_get(ini, L"Plugin.DOF", L"Enable") == L"1";
        const bool plugin_b2s = v109 && dof::ini_get(ini, L"Plugin.B2S", L"Enable") == L"1";
        const bool b2s_runs = shadow || !cfg.b2s_off;
        if (b2s_runs && plugin_b2s && plugin_dof)
            return off("VPX " + std::to_string(major) + "." + std::to_string(minor) +
                       " drives the cabinet itself ([Plugin.DOF] and [Plugin.B2S] are on in " + narrow(ini) +
                       "): turn Plugin.DOF off, or the backglass off in Config > DOF");
        if (b2s_runs && !plugin_b2s) {
            const std::wstring plugin = dof::b2s_dof_plugin();
            if (!plugin.empty()) {
                // spike2-vpx 0.8.5: the backglass stays, its plugins go. UnSpike's vpx folder's
                // B2STableSettings.xml says ArePluginsOn 0, so B2S.Server shows the backglass
                // without loading DirectOutput beside UnSpike's host. A table run from
                // another folder, or a file that cannot be changed, leaves DOF to B2S.Server.
                const std::wstring dir = dof::table_dir(table);
                const bool ours = _wcsicmp(dir.c_str(), (root_ + L"vpx").c_str()) == 0;
                // a ROM table asks before UnSpike.vbs starts B2S.Server; a shadow table's
                // B2S.Server is up already and read the file as the launcher left it
                if (ours && !shadow && unspike::b2s::plugins_on(dir) != 0) {
                    if (unspike::b2s::set_plugins(dir, false))
                        logf("B2S: plugins off for UnSpike's tables (%s); the backglass stays on",
                             narrow(unspike::b2s::settings_file(dir)).c_str());
                }
                if (!ours || unspike::b2s::plugins_on(dir) != 0)
                    return off("B2S.Server's own DirectOutput plugin (" + narrow(plugin) +
                               ") drives the cabinet; the script's DOF calls go there. " +
                               (ours ? "Its plugins could not be turned off in " + narrow(unspike::b2s::settings_file(dir)) +
                                           " (ArePluginsOn); turn the backglass off in Config > DOF, or remove that "
                                           "plugin, for UnSpike to drive it"
                                     : "The table is not one of UnSpike's prepared tables (" + narrow(dir) + ")"));
            }
        }
        // the backend
        std::wstring backend = cfg.backend, dll, base, cwd;
        if (backend == L"auto" || backend == L"libdof") {
            dll = dof::libdof_dll(cfg);
            base = dof::libdof_base(ini);
            const bool ready = !dll.empty() && !base.empty() && dof::is_dir(base + L"\\directoutputconfig");
            if (backend == L"libdof" && dll.empty())
                return off("no dof64.dll: set its path in Config > DOF (VPX 10.9's plugins\\dof\\dof64.dll)");
            if (backend == L"libdof" || ready) backend = L"libdof";
            else backend = L"legacy";
        }
        if (backend == L"legacy" && !dof::legacy_registered())
            return off(cfg.backend == L"auto"
                           ? std::string("no DOF found (neither VPX 10.9's libdof with a directoutputconfig folder, nor "
                                         "DirectOutput registered for COM)")
                           : std::string("DirectOutput is not registered for COM (DirectOutput.ComObject)"));
        std::wstring args = L"--backend " + backend;
        if (backend == L"libdof") {
            args += L" --dll \"" + dll + L"\"";
            if (!base.empty()) args += L" --base \"" + base + L"\"";
            // padcontroller.py's _LibDofProcess: DOF's relative paths from its config folder
            const std::wstring sub = base + L"\\directoutputconfig";
            // no base: its DirectOutput.log goes to UnSpike's logs, not into Visual Pinball's folder
            cwd = base.empty() ? root_ + L"logs"
                  : dof::is_dir(sub) && !dof::is_file(sub + L"\\GlobalConfig_B2SServer.xml") ? sub : base;
        } else {
            cwd = dof::legacy_dir();   // DirectOutput.log lands in DOF's folder
            if (cwd.empty()) cwd = root_ + L"logs";
        }
        CreateDirectoryW((root_ + L"logs").c_str(), nullptr);
        args += L" --table \"" + table + L"\" --rom \"" + rom + L"\"";
        const std::wstring exe = root_ + L"unspike-dof.exe";
        if (!dof::is_file(exe)) return off("unspike-dof.exe is not beside unspike-vpx.dll");
        auto host = std::make_unique<dof::Host>();
        const double t0 = now_ms();
        const std::string why = host->start(exe, args, cwd);
        if (!why.empty()) return off(why);
        dof_ = std::move(host);
        logf("DOF for %s: up in %.1f s (%s%s%s), VPX %d.%d", narrow(rom).c_str(), (now_ms() - t0) / 1000,
             narrow(backend).c_str(), backend == L"libdof" ? ", " : "",
             backend == L"libdof" ? narrow(dll + L", base " + (base.empty() ? L"none" : base)).c_str() : "", major, minor);
        return true;
    }
    void dof_finish() {
        if (!dof_) return;
        dof_->finish();
        dof_.reset();
        logf("DOF finished");
    }
    // the machine's coils, lights and switches as the ROM's S, L and W (padcontroller.py's _poll_dof):
    // a coil on its state, the board-fired ones included; a lamp lit when any of its LEDs is; a flasher
    // at its LED's level; a switch as the game was handed it. Only the changes go.
    void dof_poll() {
        if (!dof_ || !dof_->up || !led_) return;
        std::vector<dof::Event> ev;
        auto coil_on = [&](const Coil& c) {
            return c.node >= 0 && c.node < int(NODES) && c.idx >= 0 && c.idx < int(COILS) && sol(nums_[c.node][c.idx][0]) ? 1 : 0;
        };
        auto level = [&](const std::vector<Coil>& leds) {
            int top = 0;
            for (auto& l : leds)
                if (l.node >= 0 && l.node < int(NODES)) top = std::max(top, led_level(l.node, l.idx));
            return top >= LAMP_ON ? top : 0;
        };
        for (auto& [n, c] : map_.dof_sols) {
            int v = coil_on(c);
            if (auto f = map_.dof_flashers.find(n); f != map_.dof_flashers.end()) v = std::max(v, level(f->second));
            ev.push_back({'S', n, v, true});
        }
        for (auto& [n, leds] : map_.dof_flashers)
            if (!map_.dof_sols.count(n)) ev.push_back({'S', n, level(leds), true});
        for (auto& [n, leds] : map_.dof_lamps) ev.push_back({'L', n, level(leds) ? 1 : 0, true});
        for (auto& [sid, ws] : map_.dof_switches) {
            if (sid <= 0 || sid >= int(MAX_ID)) continue;
            const int v = made(sid) ? 1 : 0;
            for (int w : ws) ev.push_back({'W', w, v, true});
        }
        dof_->post(ev);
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
        if (map_.raw_lamps.count(n) || map_.raw_coils.count(n)) ret_int(res, it != lamp_state_.end() ? it->second : 0);   // the level itself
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
    case D_DOFINIT:         // PadDOFInit(rom, table): UnSpike.vbs, before it starts B2S.Server
        if (!put) ret_bool(res, dof_init(arg_str(arg(0)), arg_str(arg(1)), false));
        return S_OK;
    case D_SHADOWDOFINIT:   // PadShadowDOFInit(rom): a shadow table's bridge, B2S.Server already up
        if (!put) ret_bool(res, dof_init(arg_str(arg(0)), L"", true));
        return S_OK;
    case D_DOF: {           // PadDOF kind, number, value: the script's own DOF call
        if (put || !dof_) return S_OK;
        const std::wstring k = arg_str(arg(0));
        if (!k.empty()) dof_->post({{char(towupper(k[0])), arg_int(arg(1)), arg_int(arg(2)), false}});
        return S_OK;
    }
    case D_DOFFINISH:
        dof_finish();
        return S_OK;
    case D_B2SOFF: {        // Config > DOF: no B2S backglass while UnSpike hosts DOF
        if (put) return S_OK;
        const dof::Config c = dof::config();
        ret_bool(res, c.b2s_off && c.backend != L"off");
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
