// launcher.cpp - unspike-launcher: the main menu (Test, Config, About, Exit); Test picks a game,
// starts it and watches it.
//
// UnSpike runs from its own folder and keeps everything in it:
//
//   unspike.exe, unspike-launcher.exe, ANGLE's DLLs (the card images UnSpike knows,
//                         size + MD5 + how to run them, are compiled into the launcher)
//   runtime\guest\        UnSpike's ARM libraries, mounted at /opt/unspike in the guest
//   roms\                 the user's SD card images (any file name)
//   nvram\<id>\           one machine's persistent state (NVRAM, settings, audits)
//   config\               launcher settings, the MD5 cache
//   logs\<id>.log         the last run's output
//   tmp\<id>\             the guest's /tmp, /run, /dev/shm, /sys: wiped at each start
//   unspike-vpx.dll       the Visual Pinball connector (UnSpike.Controller)
//   vpx\                  tables prepared for it (Config > Prepare table), beside UnSpike.vbs
//
// `unspike-launcher --vpx <game> --handoff <file>` is the connector's way in:
// no window, it starts the game's card as Start would and says where the run's
// shared blocks are (see vpx_main).
//
// At start (and on "Rescanner") the roms folder is scanned: a file whose size
// matches a known card is hashed (MD5, cached in config\romcache.ini against
// its size and date) and is runnable only if the hash matches.
#include <windows.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../keys.h"
#include "../version.h"
#include "compat_ini.h"  // kCompatIni: compat/roms.ini, generated at build time
#include "unspike_vbs.h"  // kUnSpikeVbs: compat/vpx/UnSpike.vbs
#include "../vpx/patch_table.h"

#include <dwmapi.h>
#include <uxtheme.h>
#include <objidl.h>
namespace Gdiplus {  // gdiplus.h wants min/max, which NOMINMAX takes away
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {
enum : int {
    ID_LIST = 100, ID_DISPLAY, ID_VERBOSE, ID_STRACE, ID_HZ, ID_EXTRA,
    ID_START, ID_STOP, ID_RESCAN, ID_OPEN_ROMS, ID_OPEN_NVRAM, ID_CLEAR, ID_LOG, ID_STATUS, ID_FILTER,
    ID_MENU_TEST, ID_MENU_CONFIG, ID_MENU_ABOUT, ID_MENU_EXIT, ID_BACK,
    ID_OPEN_ROOT, ID_OPEN_LOGS, ID_OPEN_LICENSES,
    ID_KEYLIST, ID_KEY_CHANGE, ID_KEY_CLEAR, ID_KEY_RESET,
    ID_VPX_PREPARE, ID_OPEN_VPX, ID_SPLASH, ID_AZAHAR,
};
constexpr const wchar_t* kVersion = UNSPIKE_W(UNSPIKE_VERSION);
enum Page { PAGE_MENU, PAGE_TEST, PAGE_CONFIG, PAGE_ABOUT };
constexpr UINT WM_APP_EXITED = WM_APP + 1, WM_APP_SCANNED = WM_APP + 2;
constexpr UINT_PTR TIMER_ID = 1;

// --- strings -----------------------------------------------------------------
std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
std::wstring get_text(HWND h) {
    const int n = GetWindowTextLengthW(h);
    std::wstring s(n, L'\0');
    if (n) GetWindowTextW(h, s.data(), n + 1);
    return s;
}
std::vector<std::wstring> split(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(sep, i);
        if (j == std::wstring::npos) j = s.size();
        if (j > i) out.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return out;
}
// split on spaces, honouring "double quotes"
std::vector<std::wstring> split_words(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    bool q = false, any = false;
    for (wchar_t c : s) {
        if (c == L'"') { q = !q; any = true; continue; }
        if (!q && (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n')) {
            if (any || !cur.empty()) out.push_back(cur);
            cur.clear();
            any = false;
            continue;
        }
        cur += c;
    }
    if (any || !cur.empty()) out.push_back(cur);
    return out;
}
void append_arg(std::wstring& cmd, const std::wstring& a) {
    if (!cmd.empty()) cmd += L' ';
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) {
        cmd += a;
        return;
    }
    cmd += L'"';
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') { bs++; continue; }
        if (c == L'"') cmd.append(bs * 2 + 1, L'\\');
        else cmd.append(bs, L'\\');
        bs = 0;
        cmd += c;
    }
    cmd.append(bs * 2, L'\\');
    cmd += L'"';
}
std::wstring lower(std::wstring s) {
    for (auto& c : s) c = towlower(c);
    return s;
}

// --- the folder ----------------------------------------------------------------
std::wstring g_root;  // the folder unspike-launcher.exe is in, with a trailing backslash
std::wstring in_root(const std::wstring& rel) { return g_root + rel; }

std::wstring ini_read(const std::wstring& file, const std::wstring& sec, const wchar_t* key, const wchar_t* def = L"") {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetPrivateProfileStringW(sec.c_str(), key, def, buf.data(), DWORD(buf.size()), file.c_str());
    buf.resize(n);
    return buf;
}
std::wstring cfg_file() { return in_root(L"config\\launcher.ini"); }
std::wstring cfg_get(const wchar_t* key, const wchar_t* def) { return ini_read(cfg_file(), L"launcher", key, def); }
void cfg_set(const wchar_t* key, const std::wstring& v) {
    WritePrivateProfileStringW(L"launcher", key, v.c_str(), cfg_file().c_str());
}

// --- compatibility list ----------------------------------------------------------
struct Compat {
    std::wstring id, title, file, md5, game, env, switches, nodes;
    unsigned long long size = 0;
    int root = 2, boot = 1, games = 3;
};
std::vector<Compat> g_compat;
std::wstring g_common_env;

// The list is compiled into the exe: compat/roms.ini in the source tree is
// turned into kCompatIni (compat_ini.h, generated by CMake at build time) and
// is not shipped as a file.
//
// A minimal INI reader for it: [section], key=value, ';' or '#' comments,
// spaces around keys and values trimmed (as GetPrivateProfileString does).
using IniSection = std::vector<std::pair<std::wstring, std::wstring>>;
std::vector<std::pair<std::wstring, IniSection>> parse_ini(const char* text, size_t n) {
    std::vector<std::pair<std::wstring, IniSection>> out;
    auto trim = [](std::string s) {
        const size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return std::string();
        return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
    };
    size_t i = 0;
    if (n >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) i = 3;  // a UTF-8 BOM
    while (i < n) {
        size_t e = i;
        while (e < n && text[e] != '\n') e++;
        const std::string line = trim(std::string(text + i, e - i));
        i = e + 1;
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            const size_t c = line.find(']');
            if (c != std::string::npos) out.push_back({widen(trim(line.substr(1, c - 1))), {}});
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos || out.empty()) continue;
        out.back().second.push_back({widen(trim(line.substr(0, eq))), widen(trim(line.substr(eq + 1)))});
    }
    return out;
}
std::wstring ini_get(const IniSection& s, const wchar_t* key, const wchar_t* def = L"") {
    for (auto& [k, v] : s)
        if (_wcsicmp(k.c_str(), key) == 0) return v;
    return def;
}

bool load_compat() {
    g_compat.clear();
    for (auto& [sec, kv] : parse_ini(reinterpret_cast<const char*>(kCompatIni), sizeof kCompatIni)) {
        if (sec == L"_common") { g_common_env = ini_get(kv, L"env"); continue; }
        if (sec.empty() || sec[0] == L'_') continue;
        Compat c;
        c.id = sec;
        c.title = ini_get(kv, L"title", sec.c_str());
        c.file = ini_get(kv, L"file");
        c.md5 = lower(ini_get(kv, L"md5"));
        c.game = ini_get(kv, L"game");
        c.env = ini_get(kv, L"env");
        c.switches = ini_get(kv, L"switches");
        c.nodes = ini_get(kv, L"nodes");
        c.size = _wcstoui64(ini_get(kv, L"size", L"0").c_str(), nullptr, 10);
        c.root = _wtoi(ini_get(kv, L"root_part", L"2").c_str());
        c.boot = _wtoi(ini_get(kv, L"boot_part", L"1").c_str());
        c.games = _wtoi(ini_get(kv, L"games_part", L"3").c_str());
        if (!c.game.empty() && c.size && c.md5.size() == 32) g_compat.push_back(c);
    }
    return !g_compat.empty();
}

// --- the roms folder -------------------------------------------------------------
enum class St { Hashing, Ok, BadHash, Unknown, Missing };
struct Rom {
    std::wstring path, name;  // path empty for a known card that is not in roms\ (Missing)
    unsigned long long size = 0;
    St st = St::Unknown;
    int compat = -1;          // index in g_compat (Ok, BadHash, Missing, Hashing)
    int pct = 0;
};
std::recursive_mutex g_scan_mu;  // recursive: the list view notifies (and update_buttons reads) while refresh_list holds it
std::vector<Rom> g_roms;      // under g_scan_mu
std::atomic<bool> g_scanning{false}, g_scan_cancel{false};
std::thread g_scan_thread;
HWND g_wnd;

std::wstring md5_file(const std::wstring& path, unsigned long long size, int row) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hh = nullptr;
    std::wstring out;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_MD5_ALGORITHM, nullptr, 0) == 0 &&
        BCryptCreateHash(alg, &hh, nullptr, 0, nullptr, 0, 0) == 0) {
        std::vector<unsigned char> buf(8 << 20);
        unsigned long long done = 0;
        DWORD n = 0;
        bool ok = true;
        while (ReadFile(h, buf.data(), DWORD(buf.size()), &n, nullptr) && n) {
            if (g_scan_cancel) { ok = false; break; }
            BCryptHashData(hh, buf.data(), n, 0);
            done += n;
            const int pct = size ? int(done * 100 / size) : 0;
            std::lock_guard lk(g_scan_mu);
            if (row >= 0 && row < int(g_roms.size()) && g_roms[row].pct != pct) {
                g_roms[row].pct = pct;
                PostMessageW(g_wnd, WM_APP_SCANNED, 0, 0);
            }
        }
        unsigned char d[16];
        if (ok && BCryptFinishHash(hh, d, 16, 0) == 0) {
            wchar_t hex[33];
            for (int i = 0; i < 16; i++) swprintf(hex + 2 * i, 3, L"%02x", d[i]);
            out = hex;
        }
    }
    if (hh) BCryptDestroyHash(hh);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(h);
    return out;
}

void scan_worker() {
    const std::wstring cache = in_root(L"config\\romcache.ini");
    std::vector<Rom> found;
    std::vector<std::wstring> stamps;  // size|mtime, the cache key's value prefix
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(in_root(L"roms\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            Rom r;
            r.name = fd.cFileName;
            r.path = in_root(L"roms\\") + r.name;
            r.size = (unsigned long long)(fd.nFileSizeHigh) << 32 | fd.nFileSizeLow;
            for (size_t i = 0; i < g_compat.size(); i++)
                if (g_compat[i].size == r.size) { r.st = St::Hashing; r.compat = int(i); break; }
            wchar_t st[64];
            swprintf(st, 64, L"%llu|%08lx%08lx", r.size, fd.ftLastWriteTime.dwHighDateTime, fd.ftLastWriteTime.dwLowDateTime);
            found.push_back(r);
            stamps.push_back(st);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    {
        std::lock_guard lk(g_scan_mu);
        g_roms = found;
    }
    PostMessageW(g_wnd, WM_APP_SCANNED, 0, 0);
    // two passes: the cached images first (instant), then the ones to hash, so a
    // new 8 GB card does not keep the known ones waiting
    for (int pass = 0; pass < 2; pass++)
    for (size_t row = 0; row < found.size() && !g_scan_cancel; row++) {
        if (found[row].st != St::Hashing) continue;
        // cached: "size|mtime|md5" under the file's name
        std::wstring md5;
        const std::wstring c = ini_read(cache, L"md5", found[row].name.c_str());
        if (c.size() > stamps[row].size() + 1 && c.compare(0, stamps[row].size(), stamps[row]) == 0)
            md5 = c.substr(stamps[row].size() + 1);
        if (md5.empty() && pass == 0) continue;
        if (pass == 1 && !md5.empty()) continue;  // done in pass 0
        if (md5.empty()) {
            md5 = md5_file(found[row].path, found[row].size, int(row));
            if (md5.empty()) continue;  // cancelled or unreadable
            WritePrivateProfileStringW(L"md5", found[row].name.c_str(), (stamps[row] + L"|" + md5).c_str(), cache.c_str());
        }
        int match = -1;
        for (size_t i = 0; i < g_compat.size(); i++)
            if (g_compat[i].md5 == md5) { match = int(i); break; }
        std::lock_guard lk(g_scan_mu);
        g_roms[row].st = match >= 0 ? St::Ok : St::BadHash;
        if (match >= 0) g_roms[row].compat = match;
        PostMessageW(g_wnd, WM_APP_SCANNED, 0, 0);
    }
    {  // the known cards nobody has: listed, so the user sees what UnSpike runs
        std::lock_guard lk(g_scan_mu);
        for (size_t i = 0; i < g_compat.size(); i++) {
            bool have = false;
            for (auto& r : g_roms) have |= r.st == St::Ok && r.compat == int(i);
            if (!have) {
                Rom r;
                r.name = g_compat[i].file;
                r.size = g_compat[i].size;
                r.st = St::Missing;
                r.compat = int(i);
                g_roms.push_back(r);
            }
        }
    }
    g_scanning = false;
    PostMessageW(g_wnd, WM_APP_SCANNED, 1, 0);
}

void start_scan() {
    if (g_scanning) return;
    if (g_scan_thread.joinable()) g_scan_thread.join();
    g_scan_cancel = false;
    g_scanning = true;
    g_scan_thread = std::thread(scan_worker);
}

// --- window state ----------------------------------------------------------------
HINSTANCE g_inst;
HWND g_list, g_log, g_status, g_filter, g_display, g_splash, g_verbose, g_strace, g_hz, g_azahar, g_extra;
HWND g_start, g_stop, g_rescan, g_open_roms, g_open_nvram, g_clear, g_info;
namespace ui {  // the toggles (Config page), drawn by the window
bool on(HWND h);
void set_on(HWND h, bool v);
}  // namespace ui
HFONT g_font, g_mono;

// --vpx: no window; the options come from config\launcher.ini
bool g_vpx = false;
std::wstring cfg_get(const wchar_t* key, const wchar_t* def);
bool opt(HWND toggle, const wchar_t* key, const wchar_t* on_value, const wchar_t* def) {
    return g_vpx ? cfg_get(key, def) == on_value : ui::on(toggle);
}

// child state
HANDLE g_job = nullptr, g_proc = nullptr;
std::atomic<bool> g_running{false};
std::mutex g_mu;
std::string g_pending;
FILE* g_logf = nullptr;
DWORD g_started_ms = 0;
std::string g_line;
long g_attract_ms = -1;
std::deque<std::pair<long, long>> g_frames;
std::string g_last_fatal;
ULONGLONG g_cpu_prev = 0, g_wall_prev = 0;
double g_cores = 0;
std::wstring g_running_id;

int selected_row() { return ListView_GetNextItem(g_list, -1, LVNI_SELECTED); }
// the selected runnable card, as a copy (the scanner may replace g_roms)
bool selected_rom(Rom& out) {
    const int i = selected_row();
    std::lock_guard lk(g_scan_mu);
    if (i < 0 || i >= int(g_roms.size())) return false;
    out = g_roms[i];
    return true;
}

const wchar_t* status_text(const Rom& r, wchar_t* b) {
    switch (r.st) {
    case St::Hashing: swprintf(b, 64, L"checking %d %%", r.pct); return b;
    case St::Ok: return L"ready";
    case St::BadHash: return L"MD5 mismatch";
    case St::Unknown: return L"unknown";
    case St::Missing: return L"missing";
    }
    return L"";
}

void refresh_list() {
    std::wstring keep;
    if (Rom r; selected_rom(r)) keep = r.path.empty() ? L"?" + r.name : r.path;
    if (keep.empty()) keep = cfg_get(L"last", L"");
    std::lock_guard lk(g_scan_mu);
    SendMessageW(g_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(g_list);
    int sel = -1;
    for (int i = 0; i < int(g_roms.size()); i++) {
        const Rom& r = g_roms[i];
        // the game's name only once known: while hashing, compat is just the first
        // card of that size (several share 7861174272 bytes), so the file's name
        std::wstring title = r.compat >= 0 && (r.st == St::Ok || r.st == St::Missing) ? g_compat[r.compat].title : r.name;
        wchar_t st[64];
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = i;
        it.pszText = title.data();
        ListView_InsertItem(g_list, &it);
        ListView_SetItemText(g_list, i, 1, const_cast<wchar_t*>(status_text(r, st)));
        const std::wstring key = r.path.empty() ? L"?" + r.name : r.path;
        if (key == keep || (sel < 0 && r.compat >= 0 && keep == g_compat[r.compat].id && r.st == St::Ok)) sel = i;
    }
    if (sel < 0)
        for (int i = 0; i < int(g_roms.size()); i++)
            if (g_roms[i].st == St::Ok) { sel = i; break; }
    if (sel >= 0) ListView_SetItemState(g_list, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    SendMessageW(g_list, WM_SETREDRAW, TRUE, 0);
}

void update_buttons() {
    Rom r;
    const bool ok = selected_rom(r) && r.st == St::Ok;
    EnableWindow(g_start, ok && !g_running);
    EnableWindow(g_stop, g_running);
    EnableWindow(g_open_nvram, ok || r.st == St::Missing);
    EnableWindow(g_rescan, !g_scanning && !g_running);
}

// --- settings --------------------------------------------------------------------
void load_settings() {
    ui::set_on(g_display, cfg_get(L"display", L"1") == L"1");
    ui::set_on(g_splash, cfg_get(L"splash", L"1") == L"1");  // on by default
    ui::set_on(g_verbose, cfg_get(L"verbose", L"0") == L"1");
    ui::set_on(g_strace, cfg_get(L"strace", L"0") == L"1");
    ui::set_on(g_hz, cfg_get(L"hz", L"60") == L"50");
    ui::set_on(g_azahar, cfg_get(L"jit", L"vita3k") == L"azahar");
    SetWindowTextW(g_extra, cfg_get(L"extra_env", L"").c_str());
}
void save_settings() {
    cfg_set(L"display", ui::on(g_display) ? L"1" : L"0");
    cfg_set(L"splash", ui::on(g_splash) ? L"1" : L"0");
    cfg_set(L"verbose", ui::on(g_verbose) ? L"1" : L"0");
    cfg_set(L"strace", ui::on(g_strace) ? L"1" : L"0");
    cfg_set(L"hz", ui::on(g_hz) ? L"50" : L"60");
    cfg_set(L"jit", ui::on(g_azahar) ? L"azahar" : L"vita3k");
    cfg_set(L"extra_env", get_text(g_extra));
    if (Rom r; selected_rom(r) && r.compat >= 0) cfg_set(L"last", r.path.empty() ? L"?" + r.name : r.path);
}

// --- keyboard ----------------------------------------------------------------------
// config\keys.ini [keys] <function>=<virtual-key code>; a function missing
// from the file has keys.h's default key, 0 means no key.
using unspike::kKeyActions;
using unspike::kNumKeyActions;
unsigned g_keys[kNumKeyActions];

std::wstring keys_file() { return in_root(L"config\\keys.ini"); }
void load_keys() {
    for (int a = 0; a < kNumKeyActions; a++) {
        wchar_t def[16];
        swprintf(def, 16, L"0x%02X", kKeyActions[a].vk);
        const std::wstring v = ini_read(keys_file(), L"keys", widen(kKeyActions[a].name).c_str(), def);
        g_keys[a] = unsigned(wcstoul(v.c_str(), nullptr, 0));
    }
}
void save_keys() {
    for (int a = 0; a < kNumKeyActions; a++) {
        wchar_t v[16];
        swprintf(v, 16, L"0x%02X", g_keys[a]);
        WritePrivateProfileStringW(L"keys", widen(kKeyActions[a].name).c_str(), v, keys_file().c_str());
    }
}
std::wstring keys_spec() {
    std::wstring s;
    for (int a = 0; a < kNumKeyActions; a++) {
        wchar_t v[64];
        swprintf(v, 64, L"%s%hs=0x%02X", s.empty() ? L"" : L",", kKeyActions[a].name, g_keys[a]);
        s += v;
    }
    return s;
}

// --- node boards -------------------------------------------------------------------
// roms.ini's nodes= is the title's node directory, "id:type:part:variant:fw:partno"
// separated by ";" (derived from the game's own binary by spike2-vpx's nbdir.py).
// The shim answers the node bus's identity requests from it (PAD_NB_IDENT);
// without it, it claims Godzilla's node set and another title shows
// "UPDATING NODE BOARD RUNTIME / UPDATE FAILED". Written at every start into
// the machine's upper layer, guest path /unspike/node_ident.txt.
void write_nodes(const Compat& c) {
    if (c.nodes.empty()) return;
    const std::wstring dir = in_root(L"nvram\\") + c.id;
    CreateDirectoryW(dir.c_str(), nullptr);
    CreateDirectoryW((dir + L"\\unspike").c_str(), nullptr);
    std::string out = "# from compat/roms.ini, written by unspike-launcher at each start\n";
    for (auto& n : split(c.nodes, L';')) {
        const std::vector<std::wstring> f = split(n, L':');
        if (f.size() != 6) continue;
        out += "node=" + narrow(f[0]) + " type=" + narrow(f[1]) + " part=" + narrow(f[2]) + " variant=" +
               narrow(f[3]) + " fw=" + narrow(f[4]) + " partno=" + narrow(f[5]) + "\n";
    }
    if (FILE* fp = _wfopen((dir + L"\\unspike\\node_ident.txt").c_str(), L"wb")) {
        fwrite(out.data(), 1, out.size(), fp);
        fclose(fp);
    }
}

// --- command line ----------------------------------------------------------------
// The CPU engine: unspike.exe is built with Vita3K's dynarmic, unspike-azahar.exe
// (optional, S2_DYNARMIC_AZAHAR_DIR) with Azahar's fork. Same sources otherwise.
bool have_azahar() { return GetFileAttributesW(in_root(L"unspike-azahar.exe").c_str()) != INVALID_FILE_ATTRIBUTES; }
void log_append(const std::wstring& text);
std::wstring engine_exe() {
    if (!opt(g_azahar, L"jit", L"azahar", L"vita3k")) return in_root(L"unspike.exe");
    if (have_azahar()) return in_root(L"unspike-azahar.exe");
    if (!g_vpx) log_append(L"unspike-azahar.exe is missing: the Vita3K engine (unspike.exe) is used.\r\n");
    return in_root(L"unspike.exe");
}

std::wstring build_command(const Rom& r) {
    const Compat& c = g_compat[r.compat];
    std::wstring cmd;
    append_arg(cmd, engine_exe());
    append_arg(cmd, L"--card");
    append_arg(cmd, r.path);
    append_arg(cmd, L"--root-part");
    append_arg(cmd, std::to_wstring(c.root));
    if (c.boot) { append_arg(cmd, L"--boot-part"); append_arg(cmd, std::to_wstring(c.boot)); }
    append_arg(cmd, L"--part");
    append_arg(cmd, std::to_wstring(c.games) + L":/" + c.game + L":/games/" + c.game);
    append_arg(cmd, L"--overlay");
    append_arg(cmd, in_root(L"runtime\\guest") + L":/opt/unspike");
    append_arg(cmd, L"--upper");
    append_arg(cmd, in_root(L"nvram\\") + c.id);
    append_arg(cmd, L"--volatile");
    append_arg(cmd, in_root(L"tmp\\") + c.id);
    if (opt(g_hz, L"hz", L"50", L"60")) { append_arg(cmd, L"--mains-hz"); append_arg(cmd, L"50"); }
    if (!c.switches.empty()) {  // the cabinet's buttons on the keyboard (keys.h)
        append_arg(cmd, L"--switches");
        append_arg(cmd, c.switches);
        append_arg(cmd, L"--keys");
        append_arg(cmd, keys_spec());
    }
    append_arg(cmd, L"--clearenv");
    std::vector<std::wstring> env = split(g_common_env, L'|');
    for (auto& e : split(c.env, L'|')) env.push_back(e);
    if (!c.nodes.empty()) env.push_back(L"PAD_NB_IDENT=/unspike/node_ident.txt");  // written by write_nodes()
    for (auto& e : split_words(g_vpx ? cfg_get(L"extra_env", L"") : get_text(g_extra))) env.push_back(e);  // the user's, last: they win
    for (auto& e : env) { append_arg(cmd, L"--env"); append_arg(cmd, e); }
    append_arg(cmd, L"--cwd");
    append_arg(cmd, L"/games/" + c.game);
    if (g_vpx) {  // the game's screen beside the table, without taking its keyboard
        append_arg(cmd, L"--display");
        append_arg(cmd, L"--no-activate");
    } else if (ui::on(g_display)) {
        append_arg(cmd, L"--display");
    }
    if ((g_vpx || ui::on(g_display)) && opt(g_splash, L"splash", L"1", L"1")) append_arg(cmd, L"--splash");
    if (opt(g_strace, L"strace", L"1", L"0")) append_arg(cmd, L"--strace");
    if (opt(g_verbose, L"verbose", L"1", L"0")) append_arg(cmd, L"-v");
    append_arg(cmd, L"--");
    append_arg(cmd, L"./game");
    return cmd;
}

// --- output ----------------------------------------------------------------------
void parse_line(const std::string& l) {
    long f, ms;
    if (sscanf(l.c_str(), "[eglshim] %ld frames in %ld ms", &f, &ms) == 2) {
        g_frames.push_back({f, ms});
        while (g_frames.size() > 8) g_frames.pop_front();
        return;
    }
    if (g_attract_ms < 0 && l.find("[led] light show running") != std::string::npos) {
        const size_t c = l.rfind(", ");
        g_attract_ms = c != std::string::npos ? atol(l.c_str() + c + 2) : 0;
        if (g_attract_ms == 0) g_attract_ms = long(GetTickCount() - g_started_ms);
        return;
    }
    if (l.find("FATAL") != std::string::npos || l.find("host exception") != std::string::npos ||
        l.find("SIGSEGV") != std::string::npos)
        g_last_fatal = l;
}

void reader(HANDLE rd) {
    char buf[16384];
    DWORD n;
    while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n) {
        std::lock_guard lk(g_mu);
        if (g_logf) fwrite(buf, 1, n, g_logf);
        g_pending.append(buf, n);
        if (g_pending.size() > (4u << 20)) g_pending.erase(0, g_pending.size() - (1u << 20));
        for (DWORD i = 0; i < n; i++) {
            if (buf[i] == '\n') { parse_line(g_line); g_line.clear(); }
            else if (buf[i] != '\r' && g_line.size() < 4096) g_line += buf[i];
        }
    }
    CloseHandle(rd);
    PostMessageW(g_wnd, WM_APP_EXITED, 0, 0);
}

constexpr int LOG_MAX = 400000, LOG_KEEP = 300000;
void log_append(const std::wstring& text) {
    std::wstring t;
    t.reserve(text.size() + text.size() / 32);
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == L'\n' && (i == 0 || text[i - 1] != L'\r')) t += L'\r';
        t += text[i];
    }
    int len = GetWindowTextLengthW(g_log);
    if (len + int(t.size()) > LOG_MAX) {
        SendMessageW(g_log, WM_SETREDRAW, FALSE, 0);
        SendMessageW(g_log, EM_SETSEL, 0, len - LOG_KEEP);
        SendMessageW(g_log, EM_REPLACESEL, FALSE, LPARAM(L""));
        SendMessageW(g_log, WM_SETREDRAW, TRUE, 0);
        len = GetWindowTextLengthW(g_log);
    }
    SendMessageW(g_log, EM_SETSEL, len, len);
    SendMessageW(g_log, EM_REPLACESEL, FALSE, LPARAM(t.c_str()));
}
std::string g_filter_carry;
std::string filter_lines(const std::string& s, const std::string& f) {
    if (f.empty()) return s;
    std::string all = g_filter_carry + s, out;
    size_t start = 0;
    for (size_t i; (i = all.find('\n', start)) != std::string::npos; start = i + 1) {
        const std::string line = all.substr(start, i + 1 - start);
        if (line.find(f) != std::string::npos) out += line;
    }
    g_filter_carry = all.substr(start);
    return out;
}

void update_status() {
    std::wstring st;
    wchar_t b[512];
    Rom sel;
    const bool have_sel = selected_rom(sel);  // before g_mu: the list's statuses are short, the line explains
    std::lock_guard lk(g_mu);
    if (g_running) {
        swprintf(b, 512, L"%s running, %lu s", g_running_id.c_str(), (GetTickCount() - g_started_ms) / 1000);
        st = b;
        FILETIME c, e, k, u;
        if (g_proc && GetProcessTimes(g_proc, &c, &e, &k, &u)) {
            const ULONGLONG cpu = (ULONGLONG(k.dwHighDateTime) << 32 | k.dwLowDateTime) +
                                  (ULONGLONG(u.dwHighDateTime) << 32 | u.dwLowDateTime);
            const ULONGLONG wall = GetTickCount64() * 10000ULL;
            if (g_wall_prev && wall > g_wall_prev) {
                const double inst = double(cpu - g_cpu_prev) / double(wall - g_wall_prev);
                g_cores = g_cores ? g_cores * 0.7 + inst * 0.3 : inst;
            }
            g_cpu_prev = cpu;
            g_wall_prev = wall;
            swprintf(b, 512, L"  \x00B7  CPU %.2f cores", g_cores);
            st += b;
        }
        if (g_attract_ms >= 0) { swprintf(b, 512, L"  \x00B7  attract at %.1f s", g_attract_ms / 1000.0); st += b; }
        else st += L"  \x00B7  booting";
    } else {
        st = g_scanning ? L"Scanning the roms folder..." : g_proc ? L"Stopped" : L"Ready";
        if (have_sel && sel.st == St::Missing) st = L"Not in roms\\: copy this card's image there, then Rescan.";
        if (have_sel && sel.st == St::BadHash) st = L"MD5 mismatch: a modified card, or a version UnSpike does not know.";
        if (have_sel && sel.st == St::Ok && !g_proc) st = L"Ready: Start, or double-click the game.";
    }
    if (g_frames.size() >= 2) {
        const auto& a = g_frames.front();
        const auto& z = g_frames.back();
        if (z.second > a.second) {
            swprintf(b, 512, L"  \x00B7  %.1f fps", 1000.0 * (z.first - a.first) / (z.second - a.second));
            st += b;
        }
    }
    if (!g_last_fatal.empty()) st += L"\r\n" + widen(g_last_fatal.substr(0, 160));
    if (get_text(g_status) != st) SetWindowTextW(g_status, st.c_str());  // unchanged: no repaint
}

void on_timer() {
    std::string chunk;
    {
        std::lock_guard lk(g_mu);
        chunk.swap(g_pending);
    }
    if (!chunk.empty()) {
        chunk = filter_lines(chunk, narrow(get_text(g_filter)));
        if (!chunk.empty()) log_append(widen(chunk));
    }
    update_status();
}

void start() {
    Rom r;
    if (g_running || !selected_rom(r) || r.st != St::Ok) return;
    const Compat& c = g_compat[r.compat];
    if (GetFileAttributesW(in_root(L"runtime\\guest\\lib\\hwshim.so").c_str()) == INVALID_FILE_ATTRIBUTES) {
        log_append(L"runtime\\guest\\lib\\hwshim.so is missing: the UnSpike folder is incomplete.\r\n");
        return;
    }
    save_settings();
    CreateDirectoryW(in_root(L"nvram").c_str(), nullptr);
    CreateDirectoryW(in_root(L"tmp").c_str(), nullptr);
    CreateDirectoryW(in_root(L"logs").c_str(), nullptr);
    write_nodes(c);
    const std::wstring cmd = build_command(r);
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 16)) return;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring cl = cmd;
    const BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                   nullptr, g_root.c_str(), &si, &pi);
    CloseHandle(wr);
    CloseHandle(nul);
    if (!ok) {
        wchar_t b[256];
        swprintf(b, 256, L"Cannot start the engine (error %lu).\r\n", GetLastError());
        log_append(b);
        CloseHandle(rd);
        return;
    }
    if (!g_job) {
        g_job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    AssignProcessToJobObject(g_job, pi.hProcess);
    {
        std::lock_guard lk(g_mu);
        if (g_proc) CloseHandle(g_proc);
        g_proc = pi.hProcess;
        g_attract_ms = -1;
        g_frames.clear();
        g_last_fatal.clear();
        g_line.clear();
        g_pending.clear();
        g_cpu_prev = g_wall_prev = 0;
        g_cores = 0;
        g_filter_carry.clear();
        if (g_logf) fclose(g_logf);
        g_logf = _wfopen((in_root(L"logs\\") + c.id + L".log").c_str(), L"wb");
        g_started_ms = GetTickCount();
        g_running_id = c.title;
    }
    g_running = true;
    log_append(L"> " + cmd + L"\r\n");
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    std::thread(reader, rd).detach();
    update_buttons();
}

void stop() {
    if (g_running && g_proc) TerminateProcess(g_proc, 1);
}

void on_exited() {
    on_timer();
    DWORD code = 0;
    if (g_proc) GetExitCodeProcess(g_proc, &code);
    g_running = false;
    {
        std::lock_guard lk(g_mu);
        if (g_logf) { fclose(g_logf); g_logf = nullptr; }
    }
    wchar_t b[128];
    swprintf(b, 128, L"\r\n[unspike-launcher] unspike exited, code %ld (0x%lx)\r\n", long(code), code);
    log_append(b);
    update_buttons();
    update_status();
}

// --- Visual Pinball ----------------------------------------------------------------
// unspike-vpx.dll (UnSpike.Controller) is what a prepared table's script talks to.
// Its Run starts `unspike-launcher --vpx <game> --handoff <file>`, inside a job
// that dies with Visual Pinball: no window here, the game's card is found in
// roms\ (by size and MD5, the cache shared with the Test page), started as Start
// would start it - with its screen shown without taking the keyboard from the
// table - and once its switch block is up, <file> says where the run's volatile
// folder and log are. This process lives as long as the game.
void vpx_say(const std::wstring& handoff, const std::string& text) {
    if (handoff.empty()) return;
    const std::wstring tmp = handoff + L".tmp";  // whole or not at all: the DLL polls for it
    if (FILE* f = _wfopen(tmp.c_str(), L"wb")) {
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
        MoveFileExW(tmp.c_str(), handoff.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
}

int vpx_main(const std::wstring& game, const std::wstring& handoff) {
    auto refuse = [&](const std::wstring& why) {
        vpx_say(handoff, "error=" + narrow(why) + "\n");
        MessageBoxW(nullptr, why.c_str(), L"UnSpike for Visual Pinball", MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
        return 1;
    };
    load_keys();
    for (const wchar_t* d : {L"roms", L"nvram", L"config", L"logs", L"tmp"}) CreateDirectoryW(in_root(d).c_str(), nullptr);
    if (!load_compat()) return refuse(L"This UnSpike build knows no card image.");
    if (GetFileAttributesW(in_root(L"runtime\\guest\\lib\\hwshim.so").c_str()) == INVALID_FILE_ATTRIBUTES)
        return refuse(L"runtime\\guest\\lib\\hwshim.so is missing: the UnSpike folder is incomplete.");
    // the card: a file of roms\ whose size and MD5 are a known card of this game
    const std::wstring cache = in_root(L"config\\romcache.ini");
    Rom pick;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(in_root(L"roms\\*").c_str(), &fd);
    for (bool more = h != INVALID_HANDLE_VALUE; more && pick.compat < 0; more = FindNextFileW(h, &fd)) {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const unsigned long long size = (unsigned long long)(fd.nFileSizeHigh) << 32 | fd.nFileSizeLow;
        bool sized = false;
        for (auto& c : g_compat) sized |= c.game == game && c.size == size;
        if (!sized) continue;
        const std::wstring path = in_root(L"roms\\") + fd.cFileName;
        wchar_t stamp[64];
        swprintf(stamp, 64, L"%llu|%08lx%08lx", size, fd.ftLastWriteTime.dwHighDateTime, fd.ftLastWriteTime.dwLowDateTime);
        std::wstring md5;
        const std::wstring c = ini_read(cache, L"md5", fd.cFileName);
        if (c.size() > wcslen(stamp) + 1 && c.compare(0, wcslen(stamp), stamp) == 0) md5 = c.substr(wcslen(stamp) + 1);
        if (md5.empty()) {  // not seen yet: hashed once, as the Test page would
            md5 = md5_file(path, size, -1);
            if (!md5.empty()) WritePrivateProfileStringW(L"md5", fd.cFileName, (std::wstring(stamp) + L"|" + md5).c_str(), cache.c_str());
        }
        for (size_t i = 0; i < g_compat.size(); i++)
            if (g_compat[i].game == game && g_compat[i].md5 == md5) {
                pick.path = path;
                pick.name = fd.cFileName;
                pick.size = size;
                pick.st = St::Ok;
                pick.compat = int(i);
            }
    }
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    if (pick.compat < 0) {
        std::wstring titles;
        for (auto& c : g_compat)
            if (c.game == game) titles += L"\n  " + c.title + L" (" + c.file + L")";
        return refuse(L"No card image of " + game + L" in " + in_root(L"roms") + L"." +
                      (titles.empty() ? L"" : L"\nUnSpike runs:" + titles));
    }
    const Compat& c = g_compat[pick.compat];
    write_nodes(c);
    const std::wstring cmd = build_command(pick);
    const std::wstring logp = in_root(L"logs\\") + c.id + L".log";
    FILE* logf = _wfsopen(logp.c_str(), L"wb", _SH_DENYNO);  // the connector reads the switch table from it
    if (logf) fprintf(logf, "> %s\n", narrow(cmd).c_str());
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 16)) return refuse(L"Cannot create a pipe.");
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring cl = cmd;
    const BOOL ok = CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                                   g_root.c_str(), &si, &pi);
    CloseHandle(wr);
    CloseHandle(nul);
    if (!ok) return refuse(L"Cannot start the engine (error " + std::to_wstring(GetLastError()) + L").");
    HANDLE job = CreateJobObjectW(nullptr, nullptr);  // the game goes with this process (and so with Visual Pinball)
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    // the run's output into its log; the switch block is up once the keyboard line is out
    const std::string ready = "tmp=" + narrow(in_root(L"tmp\\") + c.id) + "\nlog=" + narrow(logp) + "\n";
    bool said = false;
    std::string line;
    char buf[16384];
    DWORD n;
    while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n) {
        if (logf) { fwrite(buf, 1, n, logf); fflush(logf); }
        for (DWORD i = 0; i < n && !said; i++) {
            if (buf[i] != '\n') { if (line.size() < 512) line += buf[i]; continue; }
            if (line.rfind("[input] ", 0) == 0) { vpx_say(handoff, ready); said = true; }
            line.clear();
        }
    }
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    if (logf) { fprintf(logf, "\n[unspike-launcher] unspike exited, code %ld (0x%lx)\n", long(code), code); fclose(logf); }
    CloseHandle(pi.hProcess);
    CloseHandle(job);
    if (!said) vpx_say(handoff, "error=the game ended before its switches were up (see " + narrow(logp) + ")\n");
    return int(code);
}

// Config > Prepare table: the user's own copy of the table becomes vpx\<name> (UnSpike).vpx
// with UnSpike.vbs beside it, and UnSpike.Controller is registered for this user.
// The source is only read; Visual Pinball opens the copy.
void prepare_vpx() {
    wchar_t file[MAX_PATH] = L"";
    const std::wstring dir = cfg_get(L"vpx_source_dir", L"");
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = g_wnd;
    of.lpstrFilter = L"Visual Pinball tables (*.vpx)\0*.vpx\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    of.lpstrTitle = L"Your copy of a table UnSpike supports (it is only read)";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return;
    std::wstring src = file;
    cfg_set(L"vpx_source_dir", src.substr(0, src.find_last_of(L"\\/")));
    const std::wstring out_dir = in_root(L"vpx");
    CreateDirectoryW(out_dir.c_str(), nullptr);
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    unspike::vpx::Prepared prep;
    std::string err;
    const bool ok = unspike::vpx::prepare_table(src, out_dir, prep, err);
    const std::wstring& dst = prep.dst;
    const std::vector<std::string>& rep = prep.report;
    std::wstring msg;
    if (ok) {
        // the system script the table loads from its own folder
        if (FILE* f = _wfopen((out_dir + L"\\UnSpike.vbs").c_str(), L"wb")) {
            fwrite(kUnSpikeVbs, 1, sizeof kUnSpikeVbs, f);
            fclose(f);
        }
        // UnSpike.Controller, for this user (HKCU): no administrator needed
        HRESULT hr = E_FAIL;
        if (HMODULE dll = LoadLibraryW(in_root(L"unspike-vpx.dll").c_str())) {
            if (auto reg = reinterpret_cast<HRESULT(__stdcall*)()>(GetProcAddress(dll, "DllRegisterServer"))) hr = reg();
            FreeLibrary(dll);
        }
        msg = L"Prepared:\n" + dst + L"\n\nOpen it in Visual Pinball X (64-bit) and play: the game starts in UnSpike "
              L"with the table, its screen in a window of its own.\n";
        if (FAILED(hr)) msg += L"\nWARNING: unspike-vpx.dll could not be registered: the table will not find UnSpike.Controller.\n";
        msg += L"\nDetails:";
        for (auto& r : rep) msg += L"\n\x2022 " + widen(r);
    } else {
        msg = L"The table was not prepared:\n" + widen(err);
    }
    SetCursor(old);
    MessageBoxW(g_wnd, msg.c_str(), L"UnSpike for Visual Pinball", ok ? MB_ICONINFORMATION : MB_ICONERROR);
}

// --- pages -------------------------------------------------------------------------
// One window, four pages: the main menu, Test (pick and run a game), Config, About.
// Every page has the same look, painted by the window itself: a dark backdrop
// with an accent glow, labels and rounded cards, owner-drawn buttons and toggles
// (so Tab / Enter / Space keep working), and dark list and edit controls sitting
// on the cards. GDI+ draws the anti-aliased shapes, GDI the ClearType text.
// The window is a narrow column, 300 px wide at 100 % scale: this is a setup
// tool, the games themselves run in unspike.exe's own window.
Page g_page = PAGE_MENU;
HWND g_back, g_menu_btn[4], g_about_text, g_open_licenses;
HWND g_open_root, g_open_logs;
HWND g_keylist, g_key_change, g_key_clear, g_key_reset;
HWND g_vpx_prepare, g_open_vpx;
int g_capture = -1;  // the keylist row waiting for a key, or -1
std::vector<HWND> g_pages[4];

namespace ui {
const COLORREF BG_TOP = RGB(0x1A, 0x1D, 0x25), BG_BOTTOM = RGB(0x0D, 0x0F, 0x13);
const COLORREF CARD = RGB(0x1F, 0x23, 0x2C), CARD_HOVER = RGB(0x28, 0x2D, 0x38), CARD_DOWN = RGB(0x31, 0x37, 0x44);
const COLORREF BORDER = RGB(0x30, 0x35, 0x41), TEXT = RGB(0xF2, 0xF4, 0xF8), MUTED = RGB(0x9A, 0xA3, 0xB2);
const COLORREF ACCENT = RGB(0xFF, 0x5A, 0x36), GOOD = RGB(0x5C, 0xD1, 0x8A);
const COLORREF WHITE = RGB(0xFF, 0xFF, 0xFF), BLACK = RGB(0, 0, 0);

HFONT logo, tagline, tile_title, tile_desc, icon, chev, footer, page, section, row_title, fine, body, mono, btn, icon_s;
HFONT* const all_fonts[] = {&logo, &tagline, &tile_title, &tile_desc, &icon, &chev, &footer, &page,
                            &section, &row_title, &fine, &body, &mono, &btn, &icon_s};
HBRUSH card_brush;
HWND hover;      // the owner-drawn button under the mouse
int outer_w;     // the window's width (300 px of visible frame), for WM_GETMINMAXINFO

// what an owner-drawn button is; its label is its window text
enum Kind { K_TILE, K_BTN, K_TOGGLE, K_BACK };
struct Own {
    Kind kind;
    const wchar_t* glyph;  // Segoe Fluent Icons code point, or null
    const wchar_t* desc;   // a toggle's second line
    bool primary, on;
};
std::map<HWND, Own> own;

// what the window paints under its controls, set by layout()
struct Label {
    RECT r;
    const wchar_t* s;
    HWND src;  // if set, the text is this (hidden) window's
    HFONT* f;
    COLORREF c;
    UINT fmt;
};
std::vector<Label> labels;
std::vector<RECT> cards;
struct Geo { RECT logo, tag, tiles[4], foot; } geo;  // the menu page

int S(int v) { return MulDiv(v, g_wnd ? GetDpiForWindow(g_wnd) : 96, 96); }

Gdiplus::Color gc(COLORREF c, BYTE a = 255) { return Gdiplus::Color(a, GetRValue(c), GetGValue(c), GetBValue(c)); }
COLORREF mix(COLORREF a, COLORREF b, double t) {
    auto m = [t](int x, int y) { return BYTE(x + (y - x) * t + 0.5); };
    return RGB(m(GetRValue(a), GetRValue(b)), m(GetGValue(a), GetGValue(b)), m(GetBValue(a), GetBValue(b)));
}

// a font by face, falling back when Windows does not have it (Windows 10)
HFONT font(const wchar_t* face, const wchar_t* fallback, int px, int weight) {
    HFONT f = CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
    HDC dc = GetDC(nullptr);
    HGDIOBJ old = SelectObject(dc, f);
    wchar_t got[LF_FACESIZE] = {};
    GetTextFaceW(dc, LF_FACESIZE, got);
    SelectObject(dc, old);
    ReleaseDC(nullptr, dc);
    if (_wcsicmp(got, face) == 0 || !fallback) return f;
    DeleteObject(f);
    return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, fallback);
}
// (re)made at start and when the window moves to a screen with another scale
void make_fonts() {
    for (HFONT* f : all_fonts)
        if (*f) { DeleteObject(*f); *f = nullptr; }
    const wchar_t *disp = L"Segoe UI Variable Display", *txt = L"Segoe UI Variable Text", *seg = L"Segoe UI";
    const wchar_t *icons = L"Segoe Fluent Icons", *mdl2 = L"Segoe MDL2 Assets";
    logo = font(disp, seg, 32, FW_BOLD);
    tagline = font(txt, seg, 13, FW_NORMAL);
    tile_title = font(txt, seg, 14, FW_SEMIBOLD);
    tile_desc = font(txt, seg, 12, FW_NORMAL);
    icon = font(icons, mdl2, 16, FW_NORMAL);
    chev = font(icons, mdl2, 10, FW_NORMAL);
    footer = font(txt, seg, 11, FW_NORMAL);
    page = font(disp, seg, 20, FW_SEMIBOLD);
    section = font(txt, seg, 11, FW_SEMIBOLD);
    row_title = font(txt, seg, 13, FW_SEMIBOLD);
    fine = font(txt, seg, 11, FW_NORMAL);
    body = font(txt, seg, 13, FW_NORMAL);
    mono = font(L"Cascadia Mono", L"Consolas", 11, FW_NORMAL);
    btn = font(txt, seg, 13, FW_SEMIBOLD);
    icon_s = font(icons, mdl2, 13, FW_NORMAL);
    if (!card_brush) card_brush = CreateSolidBrush(CARD);
}

// the window's width: 300 px of visible frame (Windows 11's invisible resize
// borders come on top), whatever the height
void fit_width(int height = 0) {
    RECT wr, fr;
    GetWindowRect(g_wnd, &wr);
    if (FAILED(DwmGetWindowAttribute(g_wnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof fr))) fr = wr;
    outer_w = S(300) + (wr.right - wr.left) - (fr.right - fr.left);
    SetWindowPos(g_wnd, nullptr, 0, 0, outer_w, height ? height : wr.bottom - wr.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// where the menu's parts go, for a client area of W x H
void compute(int W, int H) {
    const int colw = W - 2 * S(16), row = S(54), gap = S(8), sep = S(14);
    const int logo_h = S(44), tag_h = S(22), below = S(24);
    const int total = logo_h + tag_h + below + 4 * row + 3 * gap + sep;
    const int x0 = (W - colw) / 2;
    int y = std::max(S(20), (H - total) / 2 - S(16));
    geo.logo = {x0, y, x0 + colw, y + logo_h};
    y += logo_h;
    geo.tag = {x0 + S(2), y, x0 + colw, y + tag_h};
    y += tag_h + below;
    for (int i = 0; i < 4; i++) {
        if (i == 3) y += sep;  // Exit, apart from the rest
        geo.tiles[i] = {x0, y, x0 + colw, y + row};
        y += row + gap;
    }
    geo.foot = {S(16), H - S(30), W - S(16), H - S(10)};
}

void backdrop(HDC dc, const RECT& r, int ox, int oy, int W, int H) {
    Gdiplus::Graphics g(dc);
    Gdiplus::LinearGradientBrush lin(Gdiplus::Point(0, -oy), Gdiplus::Point(0, H - oy + 1), gc(BG_TOP), gc(BG_BOTTOM));
    g.FillRectangle(&lin, Gdiplus::Rect(r.left, r.top, r.right - r.left, r.bottom - r.top));
    // a soft accent glow from the top-right corner
    Gdiplus::GraphicsPath glow;
    const int gw = std::max(W, H);
    glow.AddEllipse(W - gw * 3 / 5 - ox, -gw * 3 / 5 - oy, gw * 6 / 5, gw * 6 / 5);
    Gdiplus::PathGradientBrush pg(&glow);
    pg.SetCenterColor(gc(ACCENT, 46));
    Gdiplus::Color edge = gc(ACCENT, 0);
    int n = 1;
    pg.SetSurroundColors(&edge, &n);
    g.SetClip(Gdiplus::Rect(r.left, r.top, r.right - r.left, r.bottom - r.top));
    g.FillPath(&pg, &glow);
}

void round_rect(Gdiplus::GraphicsPath& p, Gdiplus::REAL x, Gdiplus::REAL y, Gdiplus::REAL w, Gdiplus::REAL h,
                Gdiplus::REAL rad) {
    const Gdiplus::REAL d = rad * 2;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}

// a rounded card at (x, y)
void card(HDC dc, int x, int y, int w, int h, int rad, COLORREF fill, BYTE alpha, COLORREF edge, float pen_w) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath p;
    round_rect(p, x + 0.5f, y + 0.5f, Gdiplus::REAL(w - 1), Gdiplus::REAL(h - 1), Gdiplus::REAL(rad));
    Gdiplus::SolidBrush br(gc(fill, alpha));
    g.FillPath(&br, &p);
    if (pen_w > 0) {
        Gdiplus::Pen pen(gc(edge), pen_w);
        g.DrawPath(&pen, &p);
    }
}

void text(HDC dc, HFONT f, COLORREF c, const wchar_t* s, RECT r, UINT fmt) {
    HGDIOBJ old = SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s, -1, &r, fmt | DT_NOPREFIX);
    SelectObject(dc, old);
}
int text_w(HDC dc, HFONT f, const wchar_t* s) {
    HGDIOBJ old = SelectObject(dc, f);
    SIZE sz{};
    GetTextExtentPoint32W(dc, s, int(wcslen(s)), &sz);
    SelectObject(dc, old);
    return sz.cx;
}

// the Test row's line: what the scan found
std::wstring test_desc() {
    std::lock_guard lk(g_scan_mu);
    int ok = 0;
    for (auto& r : g_roms) ok += r.st == St::Ok;
    if (g_scanning && !ok) return L"Looking for card images...";
    if (!ok) return L"No card image in roms\\ yet";
    return std::to_wstring(ok) + (ok == 1 ? L" card image ready" : L" card images ready");
}

struct Look { bool down, over, focus, dis; };

void draw_tile(HDC dc, int i, int w, int h, Look k) {
    card(dc, 0, 0, w, h, S(8), k.down ? CARD_DOWN : k.over ? CARD_HOVER : CARD, 235,
         k.focus ? ACCENT : k.over ? mix(BORDER, ACCENT, 0.35) : BORDER, k.focus ? 1.5f : 1.0f);
    if (k.over || k.focus) {  // a thin accent mark on the left edge
        Gdiplus::Graphics g(dc);
        Gdiplus::SolidBrush ab(gc(ACCENT));
        g.FillRectangle(&ab, Gdiplus::REAL(0), Gdiplus::REAL(S(14)), Gdiplus::REAL(S(3)), Gdiplus::REAL(h - 2 * S(14)));
    }
    static const wchar_t* glyph[4] = {L"\xE768", L"\xE713", L"\xE946", L"\xE7E8"};  // Play, Settings, Info, Power
    static const wchar_t* title[4] = {L"Test", L"Config", L"About", L"Exit"};
    static const wchar_t* desc[4] = {nullptr, L"Display, keys and options", L"Version and credits", L"Close UnSpike"};
    const int pad = S(16), iw = S(22);
    text(dc, icon, i == 3 ? MUTED : ACCENT, glyph[i], {pad, 0, pad + iw, h}, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    const int tx = pad + iw + S(12), tr = w - pad - S(18);
    text(dc, tile_title, TEXT, title[i], {tx, S(8), tr, h / 2 + S(2)}, DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
    const std::wstring dsc = i == 0 ? test_desc() : desc[i];
    text(dc, tile_desc, MUTED, dsc.c_str(), {tx, h / 2 + S(3), tr, h - S(6)},
         DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    text(dc, chev, k.over ? TEXT : mix(MUTED, CARD, 0.35), L"\xE76C", {w - pad - S(14), 0, w - pad, h},
         DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void draw_btn(HDC dc, HWND hw, const Own& o, int w, int h, Look k) {
    COLORREF fill, edge, fg, ic;
    if (o.primary && !k.dis) {
        fill = k.down ? mix(ACCENT, BLACK, 0.15) : k.over ? mix(ACCENT, WHITE, 0.12) : ACCENT;
        edge = k.focus ? WHITE : fill;
        fg = ic = WHITE;
    } else {
        fill = k.dis ? mix(CARD, BG_BOTTOM, 0.45) : k.down ? CARD_DOWN : k.over ? CARD_HOVER : CARD;
        edge = k.focus ? ACCENT : k.over && !k.dis ? mix(BORDER, ACCENT, 0.35) : mix(BORDER, BG_BOTTOM, k.dis ? 0.4 : 0);
        fg = k.dis ? mix(MUTED, CARD, 0.45) : TEXT;
        ic = k.dis ? fg : ACCENT;
    }
    card(dc, 0, 0, w, h, S(6), fill, 255, edge, k.focus ? 1.5f : 1.0f);
    wchar_t t[64];
    GetWindowTextW(hw, t, 64);
    const int tw = text_w(dc, btn, t), gw = o.glyph ? S(16) + S(6) : 0;
    const int x0 = std::max(S(4), (w - gw - tw) / 2);
    if (o.glyph) text(dc, icon_s, ic, o.glyph, {x0, 0, x0 + S(16), h}, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    text(dc, btn, fg, t, {x0 + gw, 0, w - S(4), h}, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

void draw_toggle(HDC dc, HWND hw, const Own& o, int w, int h, Look k) {
    card(dc, 0, 0, w, h, S(8), k.down ? CARD_DOWN : k.over ? CARD_HOVER : CARD, 235,
         k.focus ? ACCENT : k.over ? mix(BORDER, ACCENT, 0.35) : BORDER, k.focus ? 1.5f : 1.0f);
    const int pad = S(14), sw = S(34), sh = S(18), tr = w - pad - sw - S(10);
    wchar_t t[64];
    GetWindowTextW(hw, t, 64);
    text(dc, row_title, TEXT, t, {pad, S(4), tr, h / 2 + S(1)}, DT_LEFT | DT_BOTTOM | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (o.desc)
        text(dc, fine, MUTED, o.desc, {pad, h / 2 + S(1), tr, h - S(3)}, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    // the switch
    const Gdiplus::REAL x = Gdiplus::REAL(w - pad - sw), y = Gdiplus::REAL((h - sh) / 2);
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::GraphicsPath p;
    round_rect(p, x, y, Gdiplus::REAL(sw), Gdiplus::REAL(sh), Gdiplus::REAL(sh) / 2);
    const Gdiplus::REAL d = Gdiplus::REAL(sh - S(8));
    if (o.on) {
        Gdiplus::SolidBrush br(gc(k.over ? mix(ACCENT, WHITE, 0.12) : ACCENT));
        g.FillPath(&br, &p);
        Gdiplus::SolidBrush kb(gc(WHITE));
        g.FillEllipse(&kb, x + sw - S(4) - d, y + S(4), d, d);
    } else {
        Gdiplus::Pen pen(gc(k.over ? TEXT : MUTED), Gdiplus::REAL(S(1)) * 1.2f);
        g.DrawPath(&pen, &p);
        Gdiplus::SolidBrush kb(gc(k.over ? TEXT : MUTED));
        g.FillEllipse(&kb, x + S(4), y + S(4), d, d);
    }
}

void draw_back(HDC dc, const Own& o, int w, int h, Look k) {
    if (k.over || k.down || k.focus)
        card(dc, 0, 0, w, h, S(6), k.down ? CARD_DOWN : CARD_HOVER, 255, k.focus ? ACCENT : CARD_HOVER, k.focus ? 1.5f : 1.0f);
    text(dc, icon, TEXT, o.glyph, {0, 0, w, h}, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

// WM_DRAWITEM for every owner-drawn button, double-buffered over the backdrop
void draw_owned(const DRAWITEMSTRUCT* d) {
    auto it = own.find(d->hwndItem);
    if (it == own.end()) return;
    const int w = d->rcItem.right, h = d->rcItem.bottom;
    HDC dc = CreateCompatibleDC(d->hDC);
    HBITMAP bm = CreateCompatibleBitmap(d->hDC, w, h);
    HGDIOBJ obm = SelectObject(dc, bm);
    RECT cr;
    GetClientRect(g_wnd, &cr);
    POINT at{0, 0};
    MapWindowPoints(d->hwndItem, g_wnd, &at, 1);
    backdrop(dc, {0, 0, w, h}, at.x, at.y, cr.right, cr.bottom);
    const Look k{(d->itemState & ODS_SELECTED) != 0, hover == d->hwndItem,
                 (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT), (d->itemState & ODS_DISABLED) != 0};
    switch (it->second.kind) {
    case K_TILE: draw_tile(dc, int(d->CtlID) - ID_MENU_TEST, w, h, k); break;
    case K_BTN: draw_btn(dc, d->hwndItem, it->second, w, h, k); break;
    case K_TOGGLE: draw_toggle(dc, d->hwndItem, it->second, w, h, k); break;
    case K_BACK: draw_back(dc, it->second, w, h, k); break;
    }
    BitBlt(d->hDC, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, obm);
    DeleteObject(bm);
    DeleteDC(dc);
}

// the window's own painting: backdrop, cards, labels (and the menu's logo)
void paint(HDC target) {
    RECT cr;
    GetClientRect(g_wnd, &cr);
    const int W = cr.right, H = cr.bottom;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bm = CreateCompatibleBitmap(target, W, H);
    HGDIOBJ obm = SelectObject(dc, bm);
    backdrop(dc, cr, 0, 0, W, H);
    if (g_page == PAGE_MENU) {
        // the logo: "Un" in white, "Spike" in the accent colour
        RECT r = geo.logo;
        text(dc, logo, TEXT, L"Un", r, DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
        r.left += text_w(dc, logo, L"Un");
        text(dc, logo, ACCENT, L"Spike", r, DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
        text(dc, tagline, MUTED, L"Stern SPIKE 2 runtime for Windows", geo.tag, DT_LEFT | DT_TOP | DT_SINGLELINE);
        text(dc, footer, mix(MUTED, BG_BOTTOM, 0.2), L"v" UNSPIKE_W(UNSPIKE_VERSION) L"  \x00B7  by " UNSPIKE_W(UNSPIKE_AUTHOR),
             geo.foot, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    for (const RECT& r : cards) card(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, S(8), CARD, 255, BORDER, 1.0f);
    for (const Label& l : labels) {
        wchar_t buf[600];
        const wchar_t* s = l.s;
        if (l.src) {
            GetWindowTextW(l.src, buf, 600);
            s = buf;
        }
        text(dc, *l.f, l.c, s, l.r, l.fmt);
    }
    BitBlt(target, 0, 0, W, H, dc, 0, 0, SRCCOPY);
    SelectObject(dc, obm);
    DeleteObject(bm);
    DeleteDC(dc);
}

// the owner-drawn buttons: a hand cursor and hover tracking
LRESULT CALLBACK own_proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    switch (m) {
    case WM_MOUSEMOVE:
        if (hover != h) {
            HWND old = hover;
            hover = h;
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
            InvalidateRect(h, nullptr, FALSE);
            if (old) InvalidateRect(old, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (hover == h) {
            hover = nullptr;
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    case WM_LBUTTONDBLCLK:  // two quick clicks are two clicks (a toggle flips twice)
        return DefSubclassProc(h, WM_LBUTTONDOWN, w, l);
    case WM_SETCURSOR:
        SetCursor(LoadCursor(nullptr, IDC_HAND));
        return TRUE;
    case WM_ERASEBKGND:
        return 1;
    }
    return DefSubclassProc(h, m, w, l);
}

HWND owned(HWND h, Kind k, const wchar_t* glyph = nullptr, const wchar_t* desc = nullptr, bool primary = false) {
    own[h] = {k, glyph, desc, primary, false};
    SetWindowSubclass(h, own_proc, 0, 0);
    return h;
}
bool on(HWND h) { return own[h].on; }
void set_on(HWND h, bool v) {
    own[h].on = v;
    InvalidateRect(h, nullptr, FALSE);
}

// dark scroll bars (and selection) on the list and edit controls
void dark(HWND h) { SetWindowTheme(h, L"DarkMode_Explorer", nullptr); }
void dark_list(HWND h) {
    SetWindowTheme(h, L"DarkMode_ItemsView", nullptr);  // no column separators, unlike DarkMode_Explorer
    ListView_SetBkColor(h, CARD);
    ListView_SetTextBkColor(h, CARD);
    ListView_SetTextColor(h, TEXT);
}

COLORREF status_color(St s) {
    switch (s) {
    case St::Ok: return GOOD;
    case St::BadHash: return ACCENT;
    case St::Hashing: return TEXT;
    default: return MUTED;
    }
}

// the two lists' rows, drawn whole: the name on the left, the status (games) or
// the key (keys) on the right; the selected row is a card with the accent mark.
// The second column only holds that text, it is 0 wide.
LRESULT list_draw(NMLVCUSTOMDRAW* cd) {
    HWND h = cd->nmcd.hdr.hwndFrom;
    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW | CDRF_NOTIFYPOSTPAINT;
    if (cd->nmcd.dwDrawStage == CDDS_POSTPAINT) {  // under the last row: plain card (no column separator)
        RECT cr, last{};
        GetClientRect(h, &cr);
        const int n = ListView_GetItemCount(h);
        if (n) ListView_GetItemRect(h, n - 1, &last, LVIR_BOUNDS);
        cr.top = n ? std::max(0L, last.bottom) : 0;
        if (cr.top < cr.bottom) FillRect(cd->nmcd.hdc, &cr, card_brush);
        return CDRF_DODEFAULT;
    }
    if (cd->nmcd.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    const int i = int(cd->nmcd.dwItemSpec);
    HDC dc = cd->nmcd.hdc;
    RECT r, cr;
    ListView_GetItemRect(h, i, &r, LVIR_BOUNDS);
    GetClientRect(h, &cr);
    r.left = 0;
    r.right = cr.right;
    FillRect(dc, &r, card_brush);
    if (ListView_GetItemState(h, i, LVIS_SELECTED)) {
        const bool focus = GetFocus() == h;
        card(dc, r.left + S(1), r.top + S(1), r.right - r.left - S(2), r.bottom - r.top - S(2), S(5), CARD_DOWN, 255,
             CARD_DOWN, 0);
        if (focus) {
            Gdiplus::Graphics g(dc);
            Gdiplus::SolidBrush ab(gc(ACCENT));
            g.FillRectangle(&ab, Gdiplus::REAL(r.left + S(1)), Gdiplus::REAL(r.top + S(7)), Gdiplus::REAL(S(3)),
                            Gdiplus::REAL(r.bottom - r.top - 2 * S(7)));
        }
    }
    wchar_t a[256] = {}, b[64] = {};
    ListView_GetItemText(h, i, 0, a, 256);
    ListView_GetItemText(h, i, 1, b, 64);
    COLORREF ca = TEXT, cb = mix(TEXT, MUTED, 0.4);
    if (h == g_list) {
        St st = St::Unknown;
        {
            std::lock_guard lk(g_scan_mu);
            if (i < int(g_roms.size())) st = g_roms[i].st;
        }
        cb = status_color(st);
        if (st == St::Missing || st == St::Unknown) ca = MUTED;
    }
    const int pad = S(12), bw = text_w(dc, body, b);
    text(dc, body, cb, b, {r.right - pad - bw, r.top, r.right - pad, r.bottom}, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    text(dc, body, ca, a, {r.left + pad, r.top, r.right - pad - bw - S(10), r.bottom},
         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    return CDRF_SKIPDEFAULT;
}
}  // namespace ui

const wchar_t* page_title(Page p) {
    switch (p) {
    case PAGE_MENU: return L"UnSpike";
    case PAGE_TEST: return L"Test";
    case PAGE_CONFIG: return L"Config";
    case PAGE_ABOUT: return L"About";
    }
    return L"";
}

void layout() {
    using ui::S;
    RECT rc;
    GetClientRect(g_wnd, &rc);
    const int W = rc.right, H = rc.bottom, M = S(14), cw = W - 2 * M, G = S(8), BH = S(34);
    ui::labels.clear();
    ui::cards.clear();
    auto place = [](HWND h, int x, int y, int w, int hh) { MoveWindow(h, x, y, w, hh, TRUE); };
    auto label = [&](int y, int h, const wchar_t* s, HFONT* f, COLORREF c, HWND src = nullptr,
                     UINT fmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS) {
        ui::labels.push_back({{M, y, W - M, y + h}, s, src, f, c, fmt});
    };
    auto section = [&](int& y, const wchar_t* s) {
        label(y, S(16), s, &ui::section, ui::MUTED);
        y += S(20);
    };
    // a card from x0 to x1 with a control inside it, inset by px, py
    auto in_card = [&](HWND h, int y, int hh, int px, int py, int x0, int x1) {
        ui::cards.push_back({x0, y, x1, y + hh});
        place(h, x0 + px, y + py, x1 - x0 - 2 * px, hh - 2 * py);
    };
    auto row = [&](std::initializer_list<HWND> hs, int y) {
        const int n = int(hs.size()), bw = (cw - (n - 1) * G) / n;
        int x = M, i = 0;
        for (HWND h : hs) {
            place(h, x, y, ++i == n ? W - M - x : bw, BH);
            x += bw + G;
        }
    };
    const int sb = GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(g_wnd));

    if (g_page == PAGE_MENU) {  // the logo is painted, only the tiles are windows
        ui::compute(W, H);
        for (int i = 0; i < 4; i++) {
            const RECT& r = ui::geo.tiles[i];
            place(g_menu_btn[i], r.left, r.top, r.right - r.left, r.bottom - r.top);
        }
        InvalidateRect(g_wnd, nullptr, FALSE);
        return;
    }
    // the header: back button and the page's name
    place(g_back, M - S(6), S(12), S(34), S(34));
    ui::labels.push_back({{M + S(34), S(12), W - M, S(46)}, page_title(g_page), nullptr, &ui::page, ui::TEXT,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE});
    int y = S(58);
    if (g_page == PAGE_TEST) {
        label(y, S(16), nullptr, &ui::fine, ui::MUTED, g_info);
        y += S(22);
        const int lh = S(128);
        in_card(g_list, y, lh, S(4), S(4), M, W - M);
        ListView_SetColumnWidth(g_list, 0, cw - 2 * S(4) - sb);  // rows drawn whole: ui::list_draw
        ListView_SetColumnWidth(g_list, 1, 0);
        y += lh + G + S(2);
        row({g_start, g_stop}, y);
        y += BH + G;
        row({g_rescan, g_open_nvram}, y);
        y += BH + G + S(2);
        in_card(g_status, y, S(48), S(12), S(7), M, W - M);
        y += S(48) + G + S(2);
        const int clw = S(72);
        in_card(g_filter, y, S(32), S(10), S(7), M, W - M - clw - G);
        place(g_clear, W - M - clw, y, clw, S(32));
        y += S(32) + G;
        in_card(g_log, y, std::max(S(60), H - M - y), S(8), S(6), M, W - M);
    } else if (g_page == PAGE_CONFIG) {
        section(y, L"OPTIONS  \x00B7  USED AT THE NEXT START");
        for (HWND t : {g_display, g_splash, g_verbose, g_strace, g_hz, g_azahar}) {
            place(t, M, y, cw, S(40));
            y += S(44);
        }
        y += S(6);
        section(y, L"EXTRA GUEST ENVIRONMENT");
        in_card(g_extra, y, S(32), S(10), S(7), M, W - M);
        y += S(32) + S(12);
        section(y, L"OPEN A FOLDER");
        row({g_open_root, g_open_roms, g_open_logs}, y);
        y += BH + S(12);
        section(y, L"VISUAL PINBALL  \x00B7  GODZILLA LE, BATMAN 66");
        row({g_vpx_prepare, g_open_vpx}, y);
        y += BH + S(12);
        section(y, L"CABINET KEYS");
        label(y, S(30), L"Double-click a function, then press its key (Esc cancels). Keys act in the game's window.",
              &ui::fine, ui::MUTED, nullptr, DT_LEFT | DT_TOP | DT_WORDBREAK);
        y += S(34);
        const int lh = std::max(S(80), H - M - BH - G - y);
        in_card(g_keylist, y, lh, S(4), S(4), M, W - M);
        ListView_SetColumnWidth(g_keylist, 0, cw - 2 * S(4) - sb);
        ListView_SetColumnWidth(g_keylist, 1, 0);
        y += lh + G;
        row({g_key_change, g_key_clear, g_key_reset}, y);
    } else if (g_page == PAGE_ABOUT) {
        in_card(g_about_text, y, std::max(S(80), H - M - BH - G - y), S(12), S(10), M, W - M);
        place(g_open_licenses, M, H - M - BH, cw, BH);
    }
    InvalidateRect(g_wnd, nullptr, FALSE);
}

void show_page(Page p) {
    if (g_page == PAGE_CONFIG && p != PAGE_CONFIG) save_settings();
    g_page = p;
    ui::hover = nullptr;
    for (int i = 0; i < 4; i++)
        for (HWND h : g_pages[i]) ShowWindow(h, SW_HIDE);
    for (HWND h : g_pages[p]) ShowWindow(h, SW_SHOW);
    ShowWindow(g_back, p == PAGE_MENU ? SW_HIDE : SW_SHOW);
    layout();
    if (p == PAGE_TEST) SetFocus(g_list);
    else if (p == PAGE_MENU) SetFocus(g_menu_btn[0]);
    else SetFocus(g_back);
}

HWND mk(const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
    HWND h = CreateWindowExW(ex, cls, text, WS_CHILD | style, 0, 0, 10, 10, g_wnd, HMENU(INT_PTR(id)), g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, WPARAM(g_font), TRUE);
    return h;
}
HWND button(const wchar_t* t, int id, const wchar_t* glyph, bool primary = false) {
    return ui::owned(mk(L"BUTTON", t, WS_TABSTOP | BS_OWNERDRAW, id), ui::K_BTN, glyph, nullptr, primary);
}
HWND toggle(const wchar_t* t, const wchar_t* desc, int id) {
    return ui::owned(mk(L"BUTTON", t, WS_TABSTOP | BS_OWNERDRAW, id), ui::K_TOGGLE, nullptr, desc);
}
HWND list(int id, std::initializer_list<const wchar_t*> cols) {
    HWND h = mk(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER, id);
    ListView_SetExtendedListViewStyle(h, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    int i = 0;
    for (const wchar_t* t : cols) {
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = const_cast<wchar_t*>(t);
        c.cx = 100;
        ListView_InsertColumn(h, i++, &c);
    }
    ui::dark_list(h);
    // taller rows: a 1-pixel-wide image list sets the row height
    ListView_SetImageList(h, ImageList_Create(1, ui::S(28), ILC_COLOR32, 1, 0), LVSIL_SMALL);
    return h;
}

const wchar_t kAbout[] =
    L"UnSpike %s\r\n"
    L"by " UNSPIKE_W(UNSPIKE_AUTHOR) L"\r\n"
    L"Stern SPIKE 2 runtime for Windows\r\n"
    L"\r\n"
    L"UnSpike runs the software of a SPIKE 2 SD card on a 64-bit Windows 10/11 PC, "
    L"without a virtual machine and without WSL. Everything it needs and everything it "
    L"stores stays in its own folder.\r\n"
    L"\r\n"
    L"How it works\r\n"
    L"\x2022 CPU: the card's ARM code runs on dynarmic (0BSD), a JIT recompiler.\r\n"
    L"\x2022 System: the game's Linux system calls are translated to Win32.\r\n"
    L"\x2022 Files: the card image is read in place (ext4 and FAT), never modified; each "
    L"machine's NVRAM is kept in nvram\\<game>\\.\r\n"
    L"\x2022 Graphics: the game's OpenGL ES is replayed on ANGLE (BSD) over Direct3D 11.\r\n"
    L"\x2022 Video and sound: Windows' Media Foundation and WASAPI.\r\n"
    L"\r\n"
    L"Credits\r\n"
    L"\x2022 Guest libraries (runtime\\guest): from spike2-vpx, MIT, (c) A. J. Bergh, "
    L"after D. Vanderburgh's pinball-asset-decryptor (MIT).\r\n"
    L"\x2022 Visual Pinball connector (unspike-vpx.dll, Prepare table): a port of spike2-vpx's "
    L"controller, table patchers and table maps (MIT, (c) D. Vanderburgh, A. J. Bergh). The tables "
    L"themselves are their authors': marty02's Godzilla, Daphishbowl and Mr H.'s Batman 66.\r\n"
    L"\x2022 dynarmic and its dependencies (fmt, mcl, robin-map, xbyak, zycore, zydis).\r\n"
    L"\x2022 ANGLE, the Almost Native Graphics Layer Engine.\r\n"
    L"The licences are in the licenses folder.\r\n"
    L"\r\n"
    L"UnSpike contains no Stern Pinball code or data. Use only images of SD cards you own. "
    L"Stern and SPIKE are trademarks of Stern Pinball, Inc.; UnSpike is not affiliated "
    L"with or endorsed by Stern Pinball.\r\n";

void create_controls() {
    ui::make_fonts();
    g_font = ui::body;
    g_mono = ui::mono;
    g_back = ui::owned(mk(L"BUTTON", L"Main menu", WS_TABSTOP | BS_OWNERDRAW, ID_BACK), ui::K_BACK, L"\xE72B");
    // the menu's tiles: the text is what screen readers say; "&" gives each an
    // Alt key: Alt+T, Alt+C, Alt+A, Alt+X
    const wchar_t* mt[4] = {L"&Test", L"&Config", L"&About", L"E&xit"};
    for (int i = 0; i < 4; i++)
        g_menu_btn[i] = ui::owned(mk(L"BUTTON", mt[i], WS_TABSTOP | BS_OWNERDRAW, ID_MENU_TEST + i), ui::K_TILE);
    g_info = mk(L"STATIC", L"", 0, -1);  // never shown: the Test page paints its text

    // Test
    g_list = list(ID_LIST, {L"Game", L"Status"});
    g_start = button(L"Start", ID_START, L"\xE768", true);
    g_stop = button(L"Stop", ID_STOP, L"\xE71A");
    g_rescan = button(L"Rescan", ID_RESCAN, L"\xE72C");
    g_open_nvram = button(L"NVRAM", ID_OPEN_NVRAM, L"\xE8B7");
    g_status = mk(L"STATIC", L"Ready", SS_LEFT | SS_NOPREFIX, ID_STATUS);
    g_filter = mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, ID_FILTER);
    SendMessageW(g_filter, EM_SETCUEBANNER, TRUE, LPARAM(L"Filter the log"));
    g_clear = button(L"Clear", ID_CLEAR, nullptr);
    g_log = mk(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, ID_LOG);  // long lines wrap
    SendMessageW(g_log, WM_SETFONT, WPARAM(g_mono), TRUE);
    SendMessageW(g_log, EM_SETLIMITTEXT, 0, 0);
    ui::dark(g_log);

    // Config
    g_display = toggle(L"Game screen", L"Show the game in its own window", ID_DISPLAY);
    g_splash = toggle(L"Splash screen", L"Powered by UnSpike, then fades into the game", ID_SPLASH);
    g_verbose = toggle(L"Verbose log", L"More detail in the log (-v)", ID_VERBOSE);
    g_strace = toggle(L"Trace system calls", L"strace in the log: very slow", ID_STRACE);
    g_hz = toggle(L"50 Hz mains", L"Off: a 60 Hz cabinet (North America)", ID_HZ);
    g_azahar = toggle(L"Azahar CPU engine", have_azahar() ? L"Azahar's dynarmic. Off: Vita3K's dynarmic"
                                                          : L"unspike-azahar.exe is missing: Vita3K's dynarmic is used",
                      ID_AZAHAR);
    g_extra = mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, ID_EXTRA);
    SendMessageW(g_extra, EM_SETCUEBANNER, TRUE, LPARAM(L"K=V K2=V2"));
    g_open_root = button(L"UnSpike", ID_OPEN_ROOT, L"\xE8B7");
    g_open_roms = button(L"roms", ID_OPEN_ROMS, L"\xE8B7");
    g_open_logs = button(L"logs", ID_OPEN_LOGS, L"\xE8B7");
    g_vpx_prepare = button(L"Prepare table", ID_VPX_PREPARE, L"\xE8E5");
    g_open_vpx = button(L"vpx", ID_OPEN_VPX, L"\xE8B7");
    g_keylist = list(ID_KEYLIST, {L"Function", L"Key"});
    for (int a = 0; a < kNumKeyActions; a++) {
        std::wstring t = kKeyActions[a].label;
        if (kKeyActions[a].toggle) t += kKeyActions[a].on_at_start ? L" (toggle, on)" : L" (toggle)";
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = a;
        it.pszText = t.data();
        ListView_InsertItem(g_keylist, &it);
    }
    g_key_change = button(L"Change", ID_KEY_CHANGE, L"\xE70F");
    g_key_clear = button(L"No key", ID_KEY_CLEAR, L"\xE711");
    g_key_reset = button(L"Reset", ID_KEY_RESET, L"\xE7A7");

    // About
    wchar_t about[4096];
    swprintf(about, 4096, kAbout, kVersion);
    g_about_text = mk(L"EDIT", about, WS_VSCROLL | ES_MULTILINE | ES_READONLY, -1);
    ui::dark(g_about_text);
    g_open_licenses = button(L"Licenses", ID_OPEN_LICENSES, L"\xE8B7");

    g_pages[PAGE_MENU] = {g_menu_btn[0], g_menu_btn[1], g_menu_btn[2], g_menu_btn[3]};
    g_pages[PAGE_TEST] = {g_list, g_start, g_stop, g_rescan, g_open_nvram, g_status, g_filter, g_clear, g_log};
    g_pages[PAGE_CONFIG] = {g_display, g_splash, g_verbose, g_strace, g_hz, g_azahar, g_extra, g_open_root, g_open_roms,
                            g_open_logs, g_vpx_prepare, g_open_vpx, g_keylist, g_key_change, g_key_clear, g_key_reset};
    g_pages[PAGE_ABOUT] = {g_about_text, g_open_licenses};
}

void refresh_keys() {
    for (int a = 0; a < kNumKeyActions; a++) {
        wchar_t n[64];
        if (a == g_capture) lstrcpyW(n, L"press a key...");
        else unspike::key_name(g_keys[a], n, 64);
        ListView_SetItemText(g_keylist, a, 1, n);
    }
}
void begin_capture() {
    const int a = ListView_GetNextItem(g_keylist, -1, LVNI_SELECTED);
    if (a < 0) return;
    g_capture = a;
    refresh_keys();
    SetFocus(g_keylist);
}
// a key pressed while capturing; true if it was taken
bool capture_key(const MSG& msg) {
    if (g_capture < 0 || (msg.message != WM_KEYDOWN && msg.message != WM_SYSKEYDOWN)) return false;
    const unsigned vk = unspike::key_from_msg(msg.wParam, msg.lParam);
    const int a = g_capture;
    g_capture = -1;
    if (vk == VK_ESCAPE) { refresh_keys(); return true; }
    if (vk == VK_F1) {  // the screen window's stats panel
        MessageBoxW(g_wnd, L"F1 shows the statistics panel in the game window; choose another key.", L"UnSpike",
                    MB_ICONINFORMATION);
        refresh_keys();
        return true;
    }
    for (int b = 0; b < kNumKeyActions; b++)  // one key, one function
        if (b != a && g_keys[b] == vk) g_keys[b] = 0;
    g_keys[a] = vk;
    save_keys();
    refresh_keys();
    return true;
}

void open_folder(const std::wstring& dir) {
    CreateDirectoryW(dir.c_str(), nullptr);
    ShellExecuteW(g_wnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// leaving with a game running stops it: ask first
bool confirm_exit() {
    if (!g_running) return true;
    return MessageBoxW(g_wnd, L"A game is running. Stop it and exit UnSpike?", L"UnSpike",
                       MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
}

LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        g_wnd = h;
        create_controls();
        load_settings();
        load_keys();
        refresh_keys();
        for (const wchar_t* d : {L"roms", L"nvram", L"config", L"logs", L"tmp"}) CreateDirectoryW(in_root(d).c_str(), nullptr);
        std::wstring info = L"No known card image in this build";
        if (load_compat())
            info = std::to_wstring(g_compat.size()) + (g_compat.size() == 1 ? L" known game" : L" known games") +
                   L"  \x00B7  card images go in roms\\";
        SetWindowTextW(g_info, info.c_str());
        SetTimer(h, TIMER_ID, 150, nullptr);
        start_scan();
        update_buttons();
        show_page(PAGE_MENU);
        return 0;
    }
    case WM_SIZE: layout(); return 0;
    case WM_ERASEBKGND: return 1;  // WM_PAINT covers it all, double-buffered
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        ui::paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DRAWITEM: {
        auto* d = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (d->CtlType == ODT_BUTTON) {
            ui::draw_owned(d);
            return TRUE;
        }
        break;
    }
    case WM_GETMINMAXINFO: {  // a fixed width, the height is free
        auto* mm = reinterpret_cast<MINMAXINFO*>(l);
        mm->ptMinTrackSize.y = ui::S(600);
        if (ui::outer_w) mm->ptMinTrackSize.x = mm->ptMaxTrackSize.x = ui::outer_w;
        return 0;
    }
    case WM_DPICHANGED: {  // moved to a screen with another scale
        ui::make_fonts();
        g_font = ui::body;
        g_mono = ui::mono;
        EnumChildWindows(h, [](HWND c, LPARAM) -> BOOL {
            SendMessageW(c, WM_SETFONT, WPARAM(c == g_log ? g_mono : g_font), TRUE);
            return TRUE;
        }, 0);
        const RECT* r = reinterpret_cast<const RECT*>(l);
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        ui::fit_width();
        layout();
        return 0;
    }
    case WM_TIMER: on_timer(); return 0;
    case WM_APP_EXITED: on_exited(); return 0;
    case WM_APP_SCANNED:
        if (w == 1) refresh_list();  // final: rebuild (adds the missing cards)
        else {
            // progress: update rows in place if the list has the same rows, else rebuild
            std::lock_guard lk(g_scan_mu);
            if (ListView_GetItemCount(g_list) == int(g_roms.size())) {
                wchar_t st[64];
                for (int i = 0; i < int(g_roms.size()); i++) {
                    const Rom& r = g_roms[i];
                    std::wstring title = r.compat >= 0 && (r.st == St::Ok || r.st == St::Missing) ? g_compat[r.compat].title : r.name;
                    ListView_SetItemText(g_list, i, 0, title.data());
                    ListView_SetItemText(g_list, i, 1, const_cast<wchar_t*>(status_text(r, st)));
                }
            } else {
                refresh_list();
            }
        }
        update_buttons();
        InvalidateRect(g_menu_btn[0], nullptr, FALSE);  // the Test row counts the card images
        return 0;
    case WM_NOTIFY: {
        auto* nh = reinterpret_cast<NMHDR*>(l);
        if (nh->idFrom == ID_KEYLIST && nh->code == NM_DBLCLK) begin_capture();
        if (nh->idFrom == ID_LIST) {
            if (nh->code == LVN_ITEMCHANGED) update_buttons();
            if (nh->code == NM_DBLCLK) start();
        }
        if ((nh->idFrom == ID_LIST || nh->idFrom == ID_KEYLIST) && nh->code == NM_CUSTOMDRAW)
            return ui::list_draw(reinterpret_cast<NMLVCUSTOMDRAW*>(l));
        break;
    }
    case WM_CTLCOLORSTATIC:  // read-only edits and the status line, on their cards
    case WM_CTLCOLOREDIT: {
        HDC dc = HDC(w);
        SetTextColor(dc, HWND(l) == g_log ? ui::mix(ui::TEXT, ui::MUTED, 0.3) : ui::TEXT);
        SetBkColor(dc, ui::CARD);
        return LRESULT(ui::card_brush);
    }
    case WM_COMMAND:
        if (HIWORD(w) == BN_CLICKED)  // a toggle flips, then its own case below saves it
            if (auto it = ui::own.find(HWND(l)); it != ui::own.end() && it->second.kind == ui::K_TOGGLE)
                ui::set_on(HWND(l), !it->second.on);
        switch (LOWORD(w)) {
        case ID_MENU_TEST: show_page(PAGE_TEST); return 0;
        case ID_MENU_CONFIG: show_page(PAGE_CONFIG); return 0;
        case ID_MENU_ABOUT: show_page(PAGE_ABOUT); return 0;
        case ID_MENU_EXIT: PostMessageW(h, WM_CLOSE, 0, 0); return 0;
        case ID_BACK: show_page(PAGE_MENU); return 0;
        case ID_START: start(); return 0;
        case ID_STOP: stop(); return 0;
        case ID_RESCAN: start_scan(); update_buttons(); return 0;
        case ID_CLEAR: SetWindowTextW(g_log, L""); return 0;
        case ID_OPEN_ROOT: open_folder(g_root); return 0;
        case ID_OPEN_ROMS: open_folder(in_root(L"roms")); return 0;
        case ID_OPEN_LOGS: open_folder(in_root(L"logs")); return 0;
        case ID_OPEN_LICENSES: open_folder(in_root(L"licenses")); return 0;
        case ID_OPEN_VPX: open_folder(in_root(L"vpx")); return 0;
        case ID_VPX_PREPARE: prepare_vpx(); return 0;
        case ID_KEY_CHANGE: begin_capture(); return 0;
        case ID_KEY_CLEAR: {
            const int a = ListView_GetNextItem(g_keylist, -1, LVNI_SELECTED);
            if (a >= 0) { g_keys[a] = 0; save_keys(); refresh_keys(); }
            return 0;
        }
        case ID_KEY_RESET:
            for (int a = 0; a < kNumKeyActions; a++) g_keys[a] = kKeyActions[a].vk;
            g_capture = -1;
            save_keys();
            refresh_keys();
            return 0;
        case ID_OPEN_NVRAM:
            if (Rom r; selected_rom(r) && r.compat >= 0) {
                CreateDirectoryW(in_root(L"nvram").c_str(), nullptr);
                open_folder(in_root(L"nvram\\") + g_compat[r.compat].id);
            }
            return 0;
        case ID_DISPLAY: case ID_SPLASH: case ID_VERBOSE: case ID_STRACE: case ID_HZ: case ID_AZAHAR:
            if (HIWORD(w) == BN_CLICKED) save_settings();
            return 0;
        case ID_EXTRA:
            if (HIWORD(w) == EN_KILLFOCUS) save_settings();
            return 0;
        }
        break;
    case WM_CLOSE:
        if (!confirm_exit()) return 0;
        save_settings();
        stop();
        g_scan_cancel = true;
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (g_job) CloseHandle(g_job);  // kills unspike if still running
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    g_inst = inst;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&icc);
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    g_root = exe;
    g_root = g_root.substr(0, g_root.find_last_of(L"\\/") + 1);
    {  // unspike-launcher --vpx <game> [--handoff <file>]: Visual Pinball's connector starting a game
        int argc = 0;
        wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        std::wstring game, handoff;
        for (int i = 1; i + 1 < argc; i++) {
            if (wcscmp(argv[i], L"--vpx") == 0) game = argv[++i];
            else if (wcscmp(argv[i], L"--handoff") == 0) handoff = argv[++i];
        }
        LocalFree(argv);
        if (!game.empty()) {
            g_vpx = true;
            return vpx_main(game, handoff);
        }
    }
    Gdiplus::GdiplusStartupInput gsi;  // (the fonts are made with the window, at its scale: ui::make_fonts)
    ULONG_PTR gtok = 0;
    Gdiplus::GdiplusStartup(&gtok, &gsi, nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = L"unspike";
    RegisterClassW(&wc);
    // a narrow column, 300 px wide (ui::fit_width), no maximize
    HWND h = CreateWindowExW(0, L"unspike", UNSPIKE_WNAME, (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX) | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, 320, 680, nullptr, nullptr, inst, nullptr);
    const BOOL dark = TRUE;  // a dark title bar, to match the pages (Windows 10 2004+ / 11)
    DwmSetWindowAttribute(h, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    ui::fit_width(ui::S(660));
    ShowWindow(h, show);
    ui::fit_width();  // again, now that the frame is real
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (capture_key(msg)) continue;  // a key for the Config page's key list
        if (!IsDialogMessageW(h, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    g_scan_cancel = true;
    if (g_scan_thread.joinable()) g_scan_thread.join();
    return 0;
}
