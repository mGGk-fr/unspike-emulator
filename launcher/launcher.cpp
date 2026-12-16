// launcher.cpp - unspike-launcher: the main menu (Test, Add game, Tables, Config, About, Exit); Test
// picks a game, starts it and watches it; Add game is a wizard that puts a card image into roms\ and
// prepares its Visual Pinball table (rom_import.cpp, vpx/patch_table.cpp); Tables lists the prepared
// tables, the patch revision each was made with, and prepares again those UnSpike now patches better.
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
//   vpx\                  tables prepared for it (Config > Prepare table), beside UnSpike.vbs;
//                         tables.ini: the map, patch revision and source of each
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
#include <shlobj.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../engine/keys.h"
#include "../engine/version.h"
#include "compat_ini.h"  // kCompatIni: compat/roms.ini, generated at build time
#include "wizard_ini.h"  // kWizardIni: compat/wizard.ini, the Add game wizard's links
#include "rom_import.h"
#include "unspike_vbs.h"  // kUnSpikeVbs: compat/vpx/UnSpike.vbs
#include "../engine/vpx/patch_table.h"
#include "../engine/vpx/b2s_settings.h"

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
    ID_MENU_TEST, ID_MENU_ADD, ID_MENU_TABLES, ID_MENU_CONFIG, ID_MENU_ABOUT, ID_MENU_EXIT, ID_BACK,
    ID_OPEN_ROOT, ID_OPEN_LOGS, ID_OPEN_LICENSES,
    ID_KEYLIST, ID_KEY_CHANGE, ID_KEY_CLEAR, ID_KEY_RESET, ID_OPEN_KEYS,
    ID_VPX_PREPARE, ID_OPEN_VPX, ID_SPLASH, ID_AZAHAR, ID_DOF, ID_DOF_B2S,
    ID_WZ_LIST, ID_WZ_TABLES, ID_WZ_LINK, ID_WZ_PICK, ID_WZ_PICK_IMG, ID_WZ_PREV, ID_WZ_NEXT, ID_WZ_CANCEL, ID_WZ_OPEN, ID_WZ_COPY,
    ID_WZ_REPORT, ID_WZ_PATH,
    ID_TABLES_LIST, ID_TABLES_DETAIL, ID_TABLES_UPDATE, ID_TABLES_UPDATE_ALL, ID_PERF, ID_HWVIDEO,
    ID_ROM_ALL, ID_ROM_HAVE, ID_ROM_NEED,
    ID_WZ_ALL, ID_WZ_NEED, ID_WZ_HAVE,
};
constexpr const wchar_t* kVersion = UNSPIKE_W(UNSPIKE_VERSION);
enum Page { PAGE_MENU, PAGE_TEST, PAGE_CONFIG, PAGE_ABOUT, PAGE_WIZARD, PAGE_TABLES, PAGE_KEYS, PAGE_COUNT };
constexpr int kTiles = 6;  // the menu: Test, Add game, Tables, Config, About, Exit
constexpr int kTablesTile = 2;
constexpr UINT WM_APP_EXITED = WM_APP + 1, WM_APP_SCANNED = WM_APP + 2, WM_APP_WIZARD = WM_APP + 3,
               WM_APP_VPXCHECK = WM_APP + 4;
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
// the alphabetical order of the lists: case ignored, a leading "The " too (The Beatles under B)
std::wstring sort_key(const std::wstring& title) {
    std::wstring k = lower(title);
    if (k.compare(0, 4, L"the ") == 0) k.erase(0, 4);
    return k;
}
bool title_less(const std::wstring& a, const std::wstring& b) {
    const std::wstring ka = sort_key(a), kb = sort_key(b);
    return ka != kb ? ka < kb : a < b;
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
// [dof]: backend = off | auto | libdof | legacy, dll = a dof64.dll, b2s_backglass = on | off
std::wstring dof_get(const wchar_t* key, const wchar_t* def) { return ini_read(cfg_file(), L"dof", key, def); }
void dof_set(const wchar_t* key, const std::wstring& v) {
    WritePrivateProfileStringW(L"dof", key, v.c_str(), cfg_file().c_str());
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
    // the cards list, the wizard and the missing cards follow this order
    std::stable_sort(g_compat.begin(), g_compat.end(),
                     [](const Compat& a, const Compat& b) { return title_less(a.title, b.title); });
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
        // hashing is over, so the rows may move: alphabetical, by the title the list shows
        auto shown = [](const Rom& r) {
            return (r.st == St::Ok || r.st == St::Missing) && r.compat >= 0 ? g_compat[r.compat].title : r.name;
        };
        std::stable_sort(g_roms.begin(), g_roms.end(),
                         [&](const Rom& a, const Rom& b) { return title_less(shown(a), shown(b)); });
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
HWND g_list, g_log, g_status, g_filter, g_display, g_splash, g_verbose, g_strace, g_perf, g_hwvideo, g_hz, g_azahar, g_extra;
HWND g_dof, g_dof_b2s;  // Config > Visual Pinball: UnSpike's DOF host (unspike-vpx.dll reads [dof])
HWND g_start, g_stop, g_rescan, g_open_roms, g_open_nvram, g_clear, g_info;
namespace ui {  // the toggles (Config page), drawn by the window
bool on(HWND h);
void set_on(HWND h, bool v);
void set_primary(HWND h, bool v);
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

// a list row's index in g_roms. The list is filtered, so the row number is not that index.
int rom_index_at(int row) {
    if (row < 0) return -1;
    LVITEMW it{};
    it.mask = LVIF_PARAM;
    it.iItem = row;
    return ListView_GetItem(g_list, &it) ? int(it.lParam) : -1;
}

// the selected runnable card, as a copy (the scanner may replace g_roms)
bool selected_rom(Rom& out) {
    const int i = rom_index_at(selected_row());
    std::lock_guard lk(g_scan_mu);
    if (i < 0 || i >= int(g_roms.size())) return false;
    out = g_roms[i];
    return true;
}

// Test page: which cards the list shows. Installed matched a known card.
// To install is a known card that is not in roms\ yet.
enum class RomShow { All, Installed, Needed };
RomShow g_rom_show = RomShow::All;
HWND g_rom_all = nullptr, g_rom_have = nullptr, g_rom_need = nullptr;

bool rom_visible(const Rom& r) {
    switch (g_rom_show) {
    case RomShow::Installed: return r.st == St::Ok;
    case RomShow::Needed: return r.st == St::Missing;
    case RomShow::All: return true;
    }
    return true;
}

void set_rom_show(RomShow s);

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
    int sel = -1, first_ok = -1, n = 0;
    for (int i = 0; i < int(g_roms.size()); i++) {
        const Rom& r = g_roms[i];
        if (!rom_visible(r)) continue;
        // the game's name only once known: while hashing, compat is just the first
        // card of that size (several share 7861174272 bytes), so the file's name
        std::wstring title = r.compat >= 0 && (r.st == St::Ok || r.st == St::Missing) ? g_compat[r.compat].title : r.name;
        wchar_t st[64];
        LVITEMW it{};
        it.mask = LVIF_TEXT | LVIF_PARAM;
        it.iItem = n;
        it.lParam = i;
        it.pszText = title.data();
        ListView_InsertItem(g_list, &it);
        ListView_SetItemText(g_list, n, 1, const_cast<wchar_t*>(status_text(r, st)));
        const std::wstring key = r.path.empty() ? L"?" + r.name : r.path;
        if (key == keep || (sel < 0 && r.compat >= 0 && keep == g_compat[r.compat].id && r.st == St::Ok)) sel = n;
        if (first_ok < 0 && r.st == St::Ok) first_ok = n;
        n++;
    }
    if (sel < 0) sel = first_ok >= 0 ? first_ok : (n ? 0 : -1);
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

void set_rom_show(RomShow s) {
    g_rom_show = s;
    ui::set_primary(g_rom_all, s == RomShow::All);
    ui::set_primary(g_rom_have, s == RomShow::Installed);
    ui::set_primary(g_rom_need, s == RomShow::Needed);
    refresh_list();
    update_buttons();
}

// --- settings --------------------------------------------------------------------
// spike2-vpx 0.8.5: while UnSpike drives DOF, B2S.Server keeps the backglass but loads no plugin
// (ArePluginsOn 0 in the vpx folder's B2STableSettings.xml, where UnSpike's prepared tables are);
// with DOF off its DirectOutput plugin has the cabinet again. A shadow table's B2S.Server starts
// before UnSpike's DOF, so it reads what this leaves there.
void sync_b2s_plugins() {
    const std::wstring vpx_dir = in_root(L"vpx");
    if (GetFileAttributesW(vpx_dir.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    const bool unspike_dof = dof_get(L"backend", L"off") != L"off" && dof_get(L"b2s_backglass", L"on") != L"off";
    unspike::b2s::set_plugins(vpx_dir, !unspike_dof);
}
void load_settings() {
    ui::set_on(g_display, cfg_get(L"display", L"1") == L"1");
    ui::set_on(g_splash, cfg_get(L"splash", L"1") == L"1");  // on by default
    ui::set_on(g_verbose, cfg_get(L"verbose", L"0") == L"1");
    ui::set_on(g_strace, cfg_get(L"strace", L"0") == L"1");
    ui::set_on(g_perf, cfg_get(L"perf", L"0") == L"1");
    ui::set_on(g_hwvideo, cfg_get(L"hwvideo", L"1") == L"1");  // on by default
    ui::set_on(g_hz, cfg_get(L"hz", L"60") == L"50");
    ui::set_on(g_azahar, cfg_get(L"jit", L"vita3k") == L"azahar");
    SetWindowTextW(g_extra, cfg_get(L"extra_env", L"").c_str());
    ui::set_on(g_dof, dof_get(L"backend", L"off") != L"off");
    ui::set_on(g_dof_b2s, dof_get(L"b2s_backglass", L"on") == L"off");
    sync_b2s_plugins();
}
void save_settings() {
    cfg_set(L"display", ui::on(g_display) ? L"1" : L"0");
    cfg_set(L"splash", ui::on(g_splash) ? L"1" : L"0");
    cfg_set(L"verbose", ui::on(g_verbose) ? L"1" : L"0");
    cfg_set(L"strace", ui::on(g_strace) ? L"1" : L"0");
    cfg_set(L"perf", ui::on(g_perf) ? L"1" : L"0");  // Visual Pinball's connector reads it too
    cfg_set(L"hwvideo", ui::on(g_hwvideo) ? L"1" : L"0");
    cfg_set(L"hz", ui::on(g_hz) ? L"50" : L"60");
    cfg_set(L"jit", ui::on(g_azahar) ? L"azahar" : L"vita3k");
    cfg_set(L"extra_env", get_text(g_extra));
    // a backend set by hand (libdof, legacy) stays while DOF is on
    if (!ui::on(g_dof)) dof_set(L"backend", L"off");
    else if (dof_get(L"backend", L"off") == L"off") dof_set(L"backend", L"auto");
    dof_set(L"b2s_backglass", ui::on(g_dof_b2s) ? L"off" : L"on");
    sync_b2s_plugins();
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
    if (!opt(g_hwvideo, L"hwvideo", L"1", L"1")) env.push_back(L"UNSPIKE_VIDEO_HW=0");  // video.cpp: CPU decoding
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
    if (g_vpx || ui::on(g_display)) {  // the game, at the top of the screen's guide
        append_arg(cmd, L"--title");
        append_arg(cmd, c.title);
    }
    if (opt(g_strace, L"strace", L"1", L"0")) append_arg(cmd, L"--strace");
    if (opt(g_perf, L"perf", L"1", L"0")) {  // the performance log: logs\perf\<date>-<time>-<card>.jsonl
        CreateDirectoryW(in_root(L"logs").c_str(), nullptr);
        CreateDirectoryW(in_root(L"logs\\perf").c_str(), nullptr);
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t stamp[32];
        swprintf(stamp, 32, L"%04u%02u%02u-%02u%02u%02u-", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        append_arg(cmd, L"--perf");
        append_arg(cmd, in_root(L"logs\\perf\\") + stamp + c.id + L".jsonl");
    }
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

// unspike-launcher --command <card> <file>: the command line a run of that card
// would use (as Visual Pinball starts it: the options of config\launcher.ini),
// written to <file> in UTF-8, without starting it; the card may be anywhere.
// For tools (tools/shot.py). Exit code 0, or 1 with the reason in <file>.
int command_main(const std::wstring& card, const std::wstring& out) {
    g_vpx = true;
    auto say = [&](const std::string& text, int code) {
        if (FILE* f = _wfopen(out.c_str(), L"wb")) {
            fwrite(text.data(), 1, text.size(), f);
            fclose(f);
        }
        return code;
    };
    load_keys();
    for (const wchar_t* d : {L"nvram", L"config", L"logs", L"tmp"}) CreateDirectoryW(in_root(d).c_str(), nullptr);
    if (!load_compat()) return say("no compat/roms.ini\n", 1);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(card.c_str(), GetFileExInfoStandard, &fa)) return say("no such file\n", 1);
    const unsigned long long size = (unsigned long long)(fa.nFileSizeHigh) << 32 | fa.nFileSizeLow;
    bool sized = false;
    for (auto& c : g_compat) sized |= c.size == size;
    if (!sized) return say("not a known card size\n", 1);
    const std::wstring name = card.substr(card.find_last_of(L"\\/") + 1);
    const std::wstring cache = in_root(L"config\\romcache.ini");
    wchar_t stamp[64];
    swprintf(stamp, 64, L"%llu|%08lx%08lx", size, fa.ftLastWriteTime.dwHighDateTime, fa.ftLastWriteTime.dwLowDateTime);
    std::wstring md5;
    const std::wstring cached = ini_read(cache, L"md5", name.c_str());
    if (cached.size() > wcslen(stamp) + 1 && cached.compare(0, wcslen(stamp), stamp) == 0) md5 = cached.substr(wcslen(stamp) + 1);
    if (md5.empty()) {
        md5 = md5_file(card, size, -1);
        if (!md5.empty()) WritePrivateProfileStringW(L"md5", name.c_str(), (std::wstring(stamp) + L"|" + md5).c_str(), cache.c_str());
    }
    Rom pick;
    for (size_t i = 0; i < g_compat.size(); i++)
        if (g_compat[i].size == size && g_compat[i].md5 == md5) {
            pick.path = card;
            pick.name = name;
            pick.size = size;
            pick.st = St::Ok;
            pick.compat = int(i);
        }
    if (pick.compat < 0) return say("unknown card (MD5 " + narrow(md5) + ")\n", 1);
    write_nodes(g_compat[pick.compat]);
    return say(narrow(g_compat[pick.compat].id) + "\n" + narrow(build_command(pick)) + "\n", 0);
}

// Preparing a table: the user's own copy of the table becomes vpx\<name> (UnSpike).vpx
// with UnSpike.vbs beside it, and UnSpike.Controller is registered for this user.
// The source is only read; Visual Pinball opens the copy. Config > Prepare table
// and the Add game wizard (on its worker thread, with `progress`) both come here.
struct PrepResult {
    bool ok = false, registered = false;
    unspike::vpx::Prepared prep;
    std::string err;
};
constexpr int kPrepSteps = unspike::vpx::kPrepareSteps + 1;  // + registering UnSpike.Controller
void tables_changed();  // the Tables page and its menu tile, after any preparation
// the system script the table loads from its own folder
bool write_unspike_vbs(const std::wstring& out_dir) {
    FILE* f = _wfopen((out_dir + L"\\UnSpike.vbs").c_str(), L"wb");
    if (!f) return false;
    const bool ok = fwrite(kUnSpikeVbs, 1, sizeof kUnSpikeVbs, f) == sizeof kUnSpikeVbs;
    return fclose(f) == 0 && ok;
}
// `base`: the author's own table a map `builds_on` (src is then the download it is made on)
PrepResult prepare_vpx_core(const std::wstring& src, const std::vector<std::string>& only,
                            const unspike::vpx::Progress& progress = {}, const std::wstring& base = L"") {
    PrepResult r;
    const std::wstring out_dir = in_root(L"vpx");
    CreateDirectoryW(out_dir.c_str(), nullptr);
    auto step = [&](int i, int, const char* what) {
        if (progress) progress(i, kPrepSteps, what);
    };
    r.ok = unspike::vpx::prepare_table(src, out_dir, r.prep, r.err, only, step, base);
    if (!r.ok) return r;
    step(kPrepSteps, 0, "Registering UnSpike.Controller");
    write_unspike_vbs(out_dir);
    // UnSpike.Controller, for this user (HKCU): no administrator needed
    HRESULT hr = E_FAIL;
    if (HMODULE dll = LoadLibraryW(in_root(L"unspike-vpx.dll").c_str())) {
        if (auto reg = reinterpret_cast<HRESULT(__stdcall*)()>(GetProcAddress(dll, "DllRegisterServer"))) hr = reg();
        FreeLibrary(dll);
    }
    r.registered = SUCCEEDED(hr);
    return r;
}

// At start: if UnSpike.Controller is registered for this user (a table was
// prepared once) but not to this folder's unspike-vpx.dll - UnSpike updated into
// a new folder, or moved - tables would start the other folder's UnSpike, or
// nothing at all. Say so, how to fix it, and offer to do it now (HKCU, no UAC).
void check_vpx_registration() {
    const std::wstring local = in_root(L"unspike-vpx.dll");
    if (GetFileAttributesW(local.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Classes\\CLSID\\{6F3B2A1E-8C4D-4E7A-9B15-2D7E0C9A4F61}\\InprocServer32", 0,
                      KEY_READ, &key) != ERROR_SUCCESS)
        return;  // never registered: Visual Pinball is not used with UnSpike
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD type = 0, bytes = sizeof buf - sizeof(wchar_t);
    const LONG st = RegQueryValueExW(key, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(buf), &bytes);
    RegCloseKey(key);
    if (st != ERROR_SUCCESS) return;
    const std::wstring registered = buf;
    auto full = [](const std::wstring& p) {
        wchar_t f[MAX_PATH * 2];
        const DWORD n = GetFullPathNameW(p.c_str(), MAX_PATH * 2, f, nullptr);
        return n && n < MAX_PATH * 2 ? std::wstring(f) : p;
    };
    if (!registered.empty() &&
        CompareStringOrdinal(full(registered).c_str(), -1, full(local).c_str(), -1, TRUE) == CSTR_EQUAL)
        return;  // this folder's DLL: up to date
    const bool gone = registered.empty() || GetFileAttributesW(registered.c_str()) == INVALID_FILE_ATTRIBUTES;
    std::wstring msg =
        L"The Visual Pinball connector registered for Windows (UnSpike.Controller) is not this UnSpike's.\n\n"
        L"Registered:\n    " + (registered.empty() ? std::wstring(L"(no file)") : registered) +
        (gone ? L"\n    (this file no longer exists)" : L"") +
        L"\nThis UnSpike:\n    " + local +
        L"\n\nUntil it is updated, prepared tables start " +
        (gone ? L"nothing" : L"the other folder's UnSpike") +
        L", not this one.\n\n"
        L"To update it, do one of these:\n"
        L"  \x2022 click Yes below;\n"
        L"  \x2022 run register-vpx.exe in this folder and choose Update;\n"
        L"  \x2022 prepare a table again (Config > Prepare table).\n\n"
        L"Register this folder's unspike-vpx.dll now?";
    if (MessageBoxW(g_wnd, msg.c_str(), L"UnSpike: Visual Pinball connector", MB_ICONWARNING | MB_YESNO) != IDYES)
        return;
    HRESULT hr = E_FAIL;
    if (HMODULE dll = LoadLibraryW(local.c_str())) {
        if (auto reg = reinterpret_cast<HRESULT(__stdcall*)()>(GetProcAddress(dll, "DllRegisterServer"))) hr = reg();
        FreeLibrary(dll);
    }
    if (SUCCEEDED(hr))
        MessageBoxW(g_wnd, L"UnSpike.Controller now points at this folder's unspike-vpx.dll.",
                    L"UnSpike: Visual Pinball connector", MB_ICONINFORMATION);
    else
        MessageBoxW(g_wnd, L"unspike-vpx.dll could not be registered. Run register-vpx.exe in this folder and choose "
                    L"Update (it asks for administrator rights).",
                    L"UnSpike: Visual Pinball connector", MB_ICONERROR);
}

// the user's copy of a table, to prepare (it is only read); remembers its folder
bool pick_vpx(std::wstring& src, const std::wstring& title) {
    wchar_t file[MAX_PATH] = L"";
    const std::wstring dir = cfg_get(L"vpx_source_dir", L"");
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = g_wnd;
    of.lpstrFilter = L"Visual Pinball tables (*.vpx)\0*.vpx\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    of.lpstrTitle = title.c_str();
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return false;
    src = file;
    cfg_set(L"vpx_source_dir", src.substr(0, src.find_last_of(L"\\/")));
    return true;
}

// what a preparation did, for a message box
std::wstring prep_message(const PrepResult& r) {
    std::wstring msg;
    if (r.ok) {
        msg = L"Prepared:\n" + r.prep.dst + L"\n\nOpen it in Visual Pinball X (64-bit) and play: the game starts in UnSpike "
              L"with the table, its screen in a window of its own.\n";
        if (!r.registered) msg += L"\nWARNING: unspike-vpx.dll could not be registered: the table will not find UnSpike.Controller.\n";
        msg += L"\nDetails:";
        for (auto& line : r.prep.report) msg += L"\n\x2022 " + widen(line);
    } else {
        msg = L"The table was not prepared:\n" + widen(r.err);
    }
    return msg;
}

// Config > Prepare table (and the Tables page's): any table UnSpike has a map for
void prepare_vpx() {
    std::wstring src, base;
    std::vector<std::string> only;
    if (!pick_vpx(src, L"Your copy of a table UnSpike supports (it is only read)")) return;
    // an author's own table, made on another download (Msaint30's TMNT LE with Glider): that
    // download is patched, and the author's changes merged in
    if (unspike::vpx::TableInfo ti; unspike::vpx::author_table(src, ti)) {
        const std::wstring q = L"This is " + widen(ti.describe) + L", made on " + widen(ti.from_describe) +
                               L".\n\nUnSpike patches that original download and keeps the author's own changes on top. "
                               L"Choose the original next." +
                               (ti.from_url.empty() ? L"" : L"\n\nIt is at " + widen(ti.from_url));
        if (MessageBoxW(g_wnd, q.c_str(), L"UnSpike for Visual Pinball", MB_ICONINFORMATION | MB_OKCANCEL) != IDOK) return;
        base = src;
        if (!pick_vpx(src, L"The original download: " + widen(ti.from_describe) + L" (it is only read)")) return;
        only = {ti.stem};
    }
    HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    const PrepResult r = prepare_vpx_core(src, only, {}, base);
    SetCursor(old);
    tables_changed();
    MessageBoxW(g_wnd, prep_message(r).c_str(), L"UnSpike for Visual Pinball", r.ok ? MB_ICONINFORMATION : MB_ICONERROR);
}

// --- the prepared tables and their patch (the Tables page) --------------------------
// prepare_table records in vpx\tables.ini the map and patch revision each copy was
// made with; compat/vpx/revisions.ini (built in) has each map's revision now. A copy
// made with an older revision, or before UnSpike kept that record, is to prepare
// again. UnSpike.vbs, beside the tables, is current when it is this UnSpike's.
struct TableRow {
    enum State { Current, Update, Unknown };
    bool system = false;                // the UnSpike.vbs row
    unspike::vpx::TableInfo map;        // the map it was made with (or, unrecorded, would be)
    bool known = false;                 // vpx\tables.ini has a record of it
    unspike::vpx::PreparedRecord rec;
    State state = Current;
};
std::vector<TableRow> g_table_rows;
int g_tables_count = 0, g_tables_todo = 0;  // prepared tables, and those to update
bool g_vbs_outdated = false;

bool file_exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool unspike_vbs_current(const std::wstring& dir) {
    std::string have;
    FILE* f = _wfopen((dir + L"\\UnSpike.vbs").c_str(), L"rb");
    if (!f) return false;
    char buf[16384];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) have.append(buf, n);
    fclose(f);
    return have.size() == sizeof kUnSpikeVbs && memcmp(have.data(), kUnSpikeVbs, have.size()) == 0;
}

std::vector<TableRow> scan_tables() {
    std::vector<TableRow> rows;
    const std::wstring dir = in_root(L"vpx");
    const auto recs = unspike::vpx::read_prepared(dir);
    for (auto& ti : unspike::vpx::all_tables()) {
        if (ti.output.empty()) continue;
        const std::wstring out = widen(ti.output);
        if (!file_exists(dir + L"\\" + out)) continue;
        const unspike::vpx::PreparedRecord* rec = nullptr;
        for (auto& r : recs)
            if (_wcsicmp(r.file.c_str(), out.c_str()) == 0) rec = &r;
        // two maps may write one file (a table's editions): the row is the one it was made with
        TableRow* same = nullptr;
        for (auto& x : rows)
            if (_wcsicmp(widen(x.map.output).c_str(), out.c_str()) == 0) same = &x;
        if (same) {
            if (rec && rec->stem == ti.stem) same->map = ti;
            continue;
        }
        TableRow row;
        row.map = ti;
        if (rec) {
            row.known = true;
            row.rec = *rec;
        }
        rows.push_back(std::move(row));
    }
    for (auto& r : rows)
        r.state = !r.known ? TableRow::Unknown
                  : r.rec.stem == r.map.stem && r.rec.rev >= r.map.rev ? TableRow::Current
                                                                         : TableRow::Update;
    std::sort(rows.begin(), rows.end(), [](const TableRow& a, const TableRow& b) { return title_less(widen(a.map.name), widen(b.map.name)); });
    if (!rows.empty()) {
        TableRow vbs;
        vbs.system = true;
        vbs.state = unspike_vbs_current(dir) ? TableRow::Current : TableRow::Update;
        rows.push_back(std::move(vbs));
    }
    return rows;
}

// the Add game wizard: why a table prepared before should be prepared again (empty: it need not)
std::wstring patch_behind(const unspike::vpx::TableInfo& t) {
    const std::wstring out = widen(t.output);
    for (auto& r : unspike::vpx::read_prepared(in_root(L"vpx")))
        if (_wcsicmp(r.file.c_str(), out.c_str()) == 0)
            return r.stem == t.stem && r.rev >= t.rev
                       ? L""
                       : L"UnSpike patches it better now (patch rev " + std::to_wstring(r.rev) + L" \x2192 " +
                             std::to_wstring(t.rev) + L")";
    return L"it was prepared by an UnSpike that did not record its patch";
}

// the menu tile's line
std::wstring tables_desc() {
    if (g_tables_todo)
        return std::to_wstring(g_tables_todo) + (g_tables_todo == 1 ? L" table to update" : L" tables to update");
    if (g_vbs_outdated) return L"UnSpike.vbs to update";
    if (!g_tables_count) return L"Visual Pinball tables and their patch";
    return std::to_wstring(g_tables_count) +
           (g_tables_count == 1 ? L" table prepared, up to date" : L" tables prepared, all up to date");
}

// --- the Add game wizard: data and work ------------------------------------------
// Every known card is offered (roms.ini); compat/wizard.ini adds where to download
// its image and which table maps run it (by default the maps of its game=).
// The two long jobs - putting the card image into roms\ (rom_import.cpp) and
// preparing the table - run on g_wz_thread and report through g_wz_prog, posting
// WM_APP_WIZARD (wParam 0: progress, at most ~10 times a second; 1: finished).
struct WzCard {
    int compat = -1;                                  // index in g_compat
    std::wstring rom_url, table_url;
    std::wstring rom_zip;                             // the file to download from rom_url (roms.ini file= + .zip)
    std::vector<unspike::vpx::TableInfo> tables;      // the tables that run it (may be none)
};
std::vector<WzCard> g_wz_cards;

void load_wizard() {
    g_wz_cards.clear();
    const auto ini = parse_ini(reinterpret_cast<const char*>(kWizardIni), sizeof kWizardIni);
    std::wstring common_url;  // [_common] rom_url: Stern's one page of card images
    for (auto& [sec, kv] : ini)
        if (sec == L"_common") common_url = ini_get(kv, L"rom_url");
    for (size_t i = 0; i < g_compat.size(); i++) {
        WzCard w;
        w.compat = int(i);
        w.rom_url = common_url;
        std::vector<std::string> stems;
        for (auto& [sec, kv] : ini)
            if (_wcsicmp(sec.c_str(), g_compat[i].id.c_str()) == 0) {
                if (const std::wstring u = ini_get(kv, L"rom_url"); !u.empty()) w.rom_url = u;
                w.table_url = ini_get(kv, L"table_url");
                w.rom_zip = ini_get(kv, L"rom_zip");
                for (auto& t : split(ini_get(kv, L"tables"), L',')) {
                    const std::string st = narrow(t);
                    const size_t a = st.find_first_not_of(' '), z = st.find_last_not_of(' ');
                    if (a != std::string::npos) stems.push_back(st.substr(a, z - a + 1));
                }
            }
        if (w.rom_zip.empty()) w.rom_zip = g_compat[i].file + L".zip";  // Stern's name: the image's, zipped
        w.tables = stems.empty() ? unspike::vpx::tables_for_game(narrow(g_compat[i].game)) : unspike::vpx::tables_by_stem(stems);
        g_wz_cards.push_back(w);
    }
}

struct WzProgress {
    std::wstring phase;                 // what is going on now
    unsigned long long done = 0, total = 0;  // bytes; total 0: counted in steps
    int step = 0, steps = 0;
    ULONGLONG t0 = 0;                   // when this phase started
    std::vector<std::wstring> log;      // finished steps, for the report box (drained by the window)
    bool finished = false, ok = false;
    std::wstring err, dst;              // the result
    std::vector<std::wstring> details;  // the table patcher's report
};
std::mutex g_wz_mu;
WzProgress g_wz_prog;                   // under g_wz_mu
std::thread g_wz_thread;
std::atomic<bool> g_wz_busy{false}, g_wz_cancel{false};
ULONGLONG g_wz_posted = 0;              // the worker's last progress post
bool g_rescan_pending = false;          // a card was installed during a scan: scan again after it

std::wstring fmt_gb(unsigned long long b) {
    wchar_t s[32];
    swprintf(s, 32, L"%.2f GB", b / 1e9);
    return s;
}
std::wstring fmt_secs(ULONGLONG s) {
    wchar_t b[32];
    if (s >= 3600) swprintf(b, 32, L"%llu h %02llu min", s / 3600, s / 60 % 60);
    else if (s >= 60) swprintf(b, 32, L"%llu min %02llu s", s / 60, s % 60);
    else swprintf(b, 32, L"%llu s", s);
    return b;
}
// under g_wz_mu: a new phase
void wz_phase(const std::wstring& what) {
    g_wz_prog.phase = what;
    g_wz_prog.done = g_wz_prog.total = 0;
    g_wz_prog.t0 = GetTickCount64();
}
void wz_post(bool force) {
    const ULONGLONG now = GetTickCount64();
    if (!force && now - g_wz_posted < 100) return;
    g_wz_posted = now;
    PostMessageW(g_wnd, WM_APP_WIZARD, 0, 0);
}

// the MD5 cache entry the roms scan would write, so it does not hash the new image again
void cache_md5(const std::wstring& path, const std::wstring& md5) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return;
    const unsigned long long size = (unsigned long long)(fa.nFileSizeHigh) << 32 | fa.nFileSizeLow;
    wchar_t st[64];
    swprintf(st, 64, L"%llu|%08lx%08lx", size, fa.ftLastWriteTime.dwHighDateTime, fa.ftLastWriteTime.dwLowDateTime);
    const std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);
    WritePrivateProfileStringW(L"md5", name.c_str(), (std::wstring(st) + L"|" + md5).c_str(), in_root(L"config\\romcache.ini").c_str());
}

void wz_rom_worker(std::wstring src, int ci) {
    using unspike::rom::Phase;
    const Compat c = g_compat[ci];
    const unspike::rom::Card card{c.file, c.md5, c.size};
    Phase last = Phase::Done;
    bool first = true;
    auto report = [&](Phase ph, unsigned long long done, unsigned long long total, const std::wstring& note) {
        std::lock_guard lk(g_wz_mu);
        auto& p = g_wz_prog;
        const bool changed = first || ph != last;
        first = false;
        last = ph;
        if (changed) {
            switch (ph) {
            case Phase::Archive: wz_phase(L"Reading the archive's contents"); break;
            case Phase::Space: wz_phase(L"Checking the free space"); break;
            case Phase::Extract: wz_phase(L"Extracting the card image into roms\\"); break;
            case Phase::Copy: wz_phase(L"Copying the card image into roms\\"); break;
            case Phase::Verify: wz_phase(L"Verifying the image's MD5"); break;
            case Phase::Done: wz_phase(L"Card image installed"); break;
            }
        }
        p.done = done;
        p.total = total;
        bool force = changed;
        // the finished steps, for the report box
        if (ph == Phase::Archive && total == 1 && done == 1) { p.log.push_back(L"\x2713 Archive read: it holds " + note); force = true; }
        if (ph == Phase::Space && done == 1) { p.log.push_back(L"\x2713 Enough free space for " + fmt_gb(c.size)); force = true; }
        if ((ph == Phase::Extract || ph == Phase::Copy) && total && done == total) {
            const ULONGLONG ms = std::max<ULONGLONG>(1, GetTickCount64() - p.t0);
            wchar_t b[160];
            swprintf(b, 160, L"\x2713 %s %s in %s (%.0f MB/s)", ph == Phase::Extract ? L"Extracted" : L"Copied",
                     fmt_gb(total).c_str(), fmt_secs(ms / 1000).c_str(), total / 1e3 / ms);
            p.log.push_back(b);
            force = true;
        }
        if (ph == Phase::Verify && done == 1) { p.log.push_back(L"\x2713 MD5 matches the card: " + note); force = true; }
        if (ph == Phase::Done) { p.log.push_back(L"\x2713 Installed: " + note); force = true; }
        wz_post(force);
    };
    std::wstring dst, err;
    const bool ok = unspike::rom::import_card(src, in_root(L"roms"), card, g_wz_cancel, report, dst, err);
    if (ok) cache_md5(dst, c.md5);
    {
        std::lock_guard lk(g_wz_mu);
        g_wz_prog.finished = true;
        g_wz_prog.ok = ok;
        g_wz_prog.err = err;
        g_wz_prog.dst = dst;
    }
    PostMessageW(g_wnd, WM_APP_WIZARD, 1, 0);
}

void wz_table_worker(std::wstring src, std::vector<std::string> only, std::wstring base) {
    int prev = 0;
    std::wstring prev_what;
    auto progress = [&](int step, int steps, const char* what) {
        std::lock_guard lk(g_wz_mu);
        if (prev) g_wz_prog.log.push_back(L"\x2713 " + prev_what);
        prev = step;
        prev_what = widen(what);
        wz_phase(prev_what);
        g_wz_prog.step = step;
        g_wz_prog.steps = steps;
        wz_post(true);
    };
    const PrepResult r = prepare_vpx_core(src, only, progress, base);
    {
        std::lock_guard lk(g_wz_mu);
        auto& p = g_wz_prog;
        if (r.ok && prev) p.log.push_back(L"\x2713 " + prev_what);
        p.finished = true;
        p.ok = r.ok;
        p.dst = r.prep.dst;
        p.err = widen(r.err);
        if (r.ok && !r.registered)
            p.log.push_back(L"! unspike-vpx.dll could not be registered: run register-vpx.exe, or the table will not "
                            L"find UnSpike.Controller");
        for (auto& line : r.prep.report) p.details.push_back(widen(line));
    }
    PostMessageW(g_wnd, WM_APP_WIZARD, 1, 0);
}

// starts a job (the window shows its progress)
template <class F, class... A>
void wz_start(F f, A... args) {
    if (g_wz_busy) return;
    if (g_wz_thread.joinable()) g_wz_thread.join();
    {
        std::lock_guard lk(g_wz_mu);
        g_wz_prog = WzProgress{};
        g_wz_prog.t0 = GetTickCount64();
    }
    g_wz_cancel = false;
    g_wz_busy = true;
    g_wz_thread = std::thread(f, args...);
}

// --- pages -------------------------------------------------------------------------
// One window, six pages: the main menu, Test (pick and run a game), Add game, Tables, Config, About.
// Every page has the same look, painted by the window itself: a dark backdrop
// with an accent glow, labels and rounded cards, owner-drawn buttons and toggles
// (so Tab / Enter / Space keep working), and dark list and edit controls sitting
// on the cards. GDI+ draws the anti-aliased shapes, GDI the ClearType text.
// The window is a narrow column, 300 px wide at 100 % scale: this is a setup
// tool, the games themselves run in unspike.exe's own window.
Page g_page = PAGE_MENU;
HWND g_back, g_menu_btn[kTiles], g_about_text, g_open_licenses;
HWND g_open_root, g_open_logs;
HWND g_keylist, g_key_change, g_key_clear, g_key_reset, g_open_keys;
int g_cfg_scroll = 0;  // how far the Config page is scrolled up (px)
HWND g_vpx_prepare, g_open_vpx;
HWND g_tables_list, g_tables_detail, g_tables_update, g_tables_update_all, g_tables_prepare, g_tables_open;  // Tables
int g_capture = -1;  // the keylist row waiting for a key, or -1
std::vector<HWND> g_pages[PAGE_COUNT];

// the Add game wizard's page: four steps (the game, its card image, its table, done)
HWND g_wz_list, g_wz_tables, g_wz_link, g_wz_pick, g_wz_pick_img, g_wz_prev, g_wz_next, g_wz_stop, g_wz_open, g_wz_copy;
HWND g_wz_all, g_wz_need, g_wz_have;
HWND g_wz_report, g_wz_path;
HWND g_wz_title, g_wz_body, g_wz_phase, g_wz_detail;  // never shown: the page paints their text
enum WzStep { WZ_GAME, WZ_ROM, WZ_TABLE, WZ_DONE };
enum class Bar { Off, Run, Ok, Fail };
struct Wz {
    WzStep step = WZ_GAME;
    int card = -1;              // index in g_wz_cards
    bool rom_ok = false, table_ok = false;
    std::wstring rom_path, vpx_path;
    enum Job { None, Rom, Table } job = None;
    Bar bar = Bar::Off;
    double frac = 0;            // the bar's fill, 0..1
    RECT bar_rc{}, steps_rc{};  // where layout() put them
} g_wz;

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
int outer_w;     // the window's narrowest width (300 px of visible frame), for WM_GETMINMAXINFO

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
int content_top = 0;  // a scrolled page: nothing but the header (labels[0]) is drawn above it
RECT scroll_bar{};    // a scrolled page's position, painted at its right edge
struct Geo { RECT logo, tag, tiles[kTiles], foot; } geo;  // the menu page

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

// Windows 11's invisible resize borders, which come on top of the visible frame
int frame_extra() {
    RECT wr, fr;
    GetWindowRect(g_wnd, &wr);
    if (FAILED(DwmGetWindowAttribute(g_wnd, DWMWA_EXTENDED_FRAME_BOUNDS, &fr, sizeof fr))) return 0;
    return (wr.right - wr.left) - (fr.right - fr.left);
}
// the narrowest the window goes: 300 px of visible frame
void update_min_width() { outer_w = S(300) + frame_extra(); }
// the window's width: w px of visible frame, whatever the height
void fit_width(int w, int height = 0) {
    RECT wr;
    GetWindowRect(g_wnd, &wr);
    update_min_width();
    SetWindowPos(g_wnd, nullptr, 0, 0, S(w) + frame_extra(), height ? height : wr.bottom - wr.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// where the menu's parts go, for a client area of W x H
void compute(int W, int H) {
    const int colw = W - 2 * S(16), row = S(54), gap = S(8), sep = S(14);
    const int logo_h = S(44), tag_h = S(22), below = S(24);
    const int total = logo_h + tag_h + below + kTiles * row + (kTiles - 1) * gap + sep;
    const int x0 = (W - colw) / 2;
    int y = std::max(S(20), (H - total) / 2 - S(16));
    geo.logo = {x0, y, x0 + colw, y + logo_h};
    y += logo_h;
    geo.tag = {x0 + S(2), y, x0 + colw, y + tag_h};
    y += tag_h + below;
    for (int i = 0; i < kTiles; i++) {
        if (i == kTiles - 1) y += sep;  // Exit, apart from the rest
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
    // Play, Add, List, Settings, Info, Power
    static const wchar_t* glyph[kTiles] = {L"\xE768", L"\xE710", L"\xE8FD", L"\xE713", L"\xE946", L"\xE7E8"};
    static const wchar_t* title[kTiles] = {L"Test", L"Add game", L"Tables", L"Config", L"About", L"Exit"};
    static const wchar_t* desc[kTiles] = {nullptr, L"Card image and table, step by step", nullptr, L"Display, keys and options",
                                          L"Version and credits", L"Close UnSpike"};
    const int pad = S(16), iw = S(22);
    text(dc, icon, i == kTiles - 1 ? MUTED : ACCENT, glyph[i], {pad, 0, pad + iw, h}, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    const int tx = pad + iw + S(12), tr = w - pad - S(18);
    text(dc, tile_title, TEXT, title[i], {tx, S(8), tr, h / 2 + S(2)}, DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
    const std::wstring dsc = i == 0 ? test_desc() : i == kTablesTile ? tables_desc() : desc[i];
    const bool alert = i == kTablesTile && (g_tables_todo || g_vbs_outdated);
    text(dc, tile_desc, alert ? ACCENT : MUTED, dsc.c_str(), {tx, h / 2 + S(3), tr, h - S(6)},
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

// the wizard's steps (numbered dots, the current one in the accent colour, the
// finished ones ticked) and its progress bar
void wizard_paint(HDC dc) {
    static const wchar_t* names[4] = {L"Game", L"Card image", L"Table", L"Done"};
    const RECT& sr = g_wz.steps_rc;
    const int n = 4, cw = (sr.right - sr.left) / n, d = S(20);
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    for (int i = 0; i + 1 < n; i++) {  // the lines between the dots
        const int x0 = sr.left + cw * i + cw / 2 + d / 2 + S(4), x1 = sr.left + cw * (i + 1) + cw / 2 - d / 2 - S(4);
        Gdiplus::Pen pen(gc(i < g_wz.step ? mix(GOOD, CARD, 0.3) : BORDER), Gdiplus::REAL(S(2)));
        g.DrawLine(&pen, x0, int(sr.top + d / 2), x1, int(sr.top + d / 2));
    }
    for (int i = 0; i < n; i++) {
        const int cx = sr.left + cw * i + cw / 2;
        const Gdiplus::REAL x = Gdiplus::REAL(cx - d / 2), y = Gdiplus::REAL(sr.top);
        const bool cur = i == g_wz.step, done = i < g_wz.step;
        if (cur || done) {
            Gdiplus::SolidBrush br(gc(cur ? ACCENT : mix(GOOD, CARD, 0.15)));
            g.FillEllipse(&br, x, y, Gdiplus::REAL(d), Gdiplus::REAL(d));
        } else {
            Gdiplus::Pen pen(gc(MUTED), Gdiplus::REAL(S(1)) * 1.2f);
            g.DrawEllipse(&pen, x, y, Gdiplus::REAL(d), Gdiplus::REAL(d));
        }
        const std::wstring num = done ? L"\xE73E" : std::to_wstring(i + 1);  // CheckMark
        text(dc, done ? icon_s : fine, cur || done ? WHITE : MUTED, num.c_str(), {cx - d / 2, sr.top, cx + d / 2, sr.top + d},
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        text(dc, fine, cur ? TEXT : MUTED, names[i], {cx - cw / 2, sr.top + d + S(3), cx + cw / 2, sr.bottom},
             DT_CENTER | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    if (g_wz.bar == Bar::Off) return;
    const RECT& b = g_wz.bar_rc;
    const Gdiplus::REAL bw = Gdiplus::REAL(b.right - b.left), bh = Gdiplus::REAL(b.bottom - b.top);
    Gdiplus::GraphicsPath track;
    round_rect(track, Gdiplus::REAL(b.left), Gdiplus::REAL(b.top), bw, bh, bh / 2);
    Gdiplus::SolidBrush tb(gc(CARD_DOWN));
    g.FillPath(&tb, &track);
    const double f = g_wz.bar == Bar::Run ? std::clamp(g_wz.frac, 0.0, 1.0) : 1.0;
    if (f > 0) {
        Gdiplus::GraphicsPath fill;
        round_rect(fill, Gdiplus::REAL(b.left), Gdiplus::REAL(b.top), std::max(bh, Gdiplus::REAL(bw * f)), bh, bh / 2);
        Gdiplus::SolidBrush fb(gc(g_wz.bar == Bar::Ok ? GOOD : g_wz.bar == Bar::Fail ? mix(ACCENT, BLACK, 0.2) : ACCENT));
        g.FillPath(&fb, &fill);
    }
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
    const int saved = SaveDC(dc);
    if (content_top) IntersectClipRect(dc, 0, content_top, W, H);  // a scrolled page stays under its header
    for (const RECT& r : cards) card(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, S(8), CARD, 255, BORDER, 1.0f);
    if (scroll_bar.bottom)
        card(dc, scroll_bar.left, scroll_bar.top, scroll_bar.right - scroll_bar.left, scroll_bar.bottom - scroll_bar.top,
             S(2), MUTED, 140, MUTED, 0.0f);
    RestoreDC(dc, saved);
    if (g_page == PAGE_WIZARD) wizard_paint(dc);
    for (size_t i = 0; i < labels.size(); i++) {
        const Label& l = labels[i];
        if (content_top && i && l.r.top < content_top) continue;  // scrolled under the header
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
void set_primary(HWND h, bool v) {
    if (!h || own[h].primary == v) return;
    own[h].primary = v;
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
            const int ri = rom_index_at(i);
            if (ri >= 0 && ri < int(g_roms.size())) st = g_roms[ri].st;
        }
        cb = status_color(st);
        if (st == St::Missing || st == St::Unknown) ca = MUTED;
    } else if (h == g_wz_list) {
        cb = wcscmp(b, L"ready") == 0 ? GOOD : MUTED;
    } else if (h == g_tables_list && i < int(g_table_rows.size())) {
        cb = g_table_rows[i].state == TableRow::Current ? GOOD : ACCENT;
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
    case PAGE_WIZARD: return L"Add a game";
    case PAGE_TABLES: return L"Tables";
    case PAGE_KEYS: return L"Cabinet keys";
    default: break;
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
    ui::content_top = 0;
    ui::scroll_bar = {};
    // On a scrolled page a control that would reach under the header is hidden.
    auto place = [](HWND h, int x, int y, int w, int hh) {
        MoveWindow(h, x, y, w, hh, TRUE);
        if (ui::content_top) ShowWindow(h, y < ui::content_top ? SW_HIDE : SW_SHOW);
    };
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
        for (int i = 0; i < kTiles; i++) {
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
        row({g_rom_all, g_rom_have, g_rom_need}, y);
        y += BH + G;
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
    } else if (g_page == PAGE_CONFIG) {  // taller than the window: it scrolls with the wheel
        ui::content_top = y - S(6);
        y -= g_cfg_scroll;
        section(y, L"OPTIONS  \x00B7  USED AT THE NEXT START");
        for (HWND t : {g_display, g_splash, g_verbose, g_strace, g_perf, g_hwvideo, g_hz, g_azahar}) {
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
        for (HWND t : {g_dof, g_dof_b2s}) {
            place(t, M, y, cw, S(40));
            y += S(44);
        }
        y += S(4);
        row({g_vpx_prepare, g_open_vpx}, y);
        y += BH + S(12);
        section(y, L"CABINET KEYS");
        place(g_open_keys, M, y, cw, BH);
        y += BH + M;
        // the content's height decides how far it scrolls; past the end, lay it out again
        const int top = ui::content_top + S(6), content = y + g_cfg_scroll - top, view = H - top;
        const int most = std::max(0, content - view);
        if (g_cfg_scroll > most) {
            g_cfg_scroll = most;
            layout();
            return;
        }
        if (most) {
            const int bh = std::max(S(24), view * view / content), by = top + (view - bh) * g_cfg_scroll / most;
            ui::scroll_bar = {W - S(6), by, W - S(3), by + bh};
        }
    } else if (g_page == PAGE_KEYS) {
        label(y, S(30), L"Double-click a function, then press its key (Esc cancels). Keys act in the game's window.",
              &ui::fine, ui::MUTED, nullptr, DT_LEFT | DT_TOP | DT_WORDBREAK);
        y += S(36);
        const int lh = std::max(S(80), H - M - BH - G - y);
        in_card(g_keylist, y, lh, S(4), S(4), M, W - M);
        ListView_SetColumnWidth(g_keylist, 0, cw - 2 * S(4) - sb);
        ListView_SetColumnWidth(g_keylist, 1, 0);
        y += lh + G;
        row({g_key_change, g_key_clear, g_key_reset}, y);
    } else if (g_page == PAGE_TABLES) {
        label(y, S(30), L"Tables prepared in vpx\\ and the patch each was made with. When UnSpike patches one better, update it.",
              &ui::fine, ui::MUTED, nullptr, DT_LEFT | DT_TOP | DT_WORDBREAK);
        y += S(36);
        const int by = H - M - BH, ay = by - G - BH;  // Prepare table / vpx, and above them Update / Update all
        const int dh = S(112), dy = ay - G - S(2) - dh;
        const int lh = std::max(S(84), dy - G - y);
        in_card(g_tables_list, y, lh, S(4), S(4), M, W - M);
        ListView_SetColumnWidth(g_tables_list, 0, cw - 2 * S(4) - sb);
        ListView_SetColumnWidth(g_tables_list, 1, 0);
        in_card(g_tables_detail, dy, dh, S(10), S(6), M, W - M);
        row({g_tables_update, g_tables_update_all}, ay);
        row({g_tables_prepare, g_tables_open}, by);
    } else if (g_page == PAGE_ABOUT) {
        in_card(g_about_text, y, std::max(S(80), H - M - BH - G - y), S(12), S(10), M, W - M);
        place(g_open_licenses, M, H - M - BH, cw, BH);
    } else if (g_page == PAGE_WIZARD) {
        g_wz.steps_rc = {M, y, W - M, y + S(40)};
        y += S(46);
        label(y, S(20), nullptr, &ui::row_title, ui::TEXT, g_wz_title);
        y += S(22);
        const int body_h = S(76);  // up to 5 lines
        label(y, body_h, nullptr, &ui::fine, ui::MUTED, g_wz_body,
              DT_LEFT | DT_TOP | DT_WORDBREAK | DT_EDITCONTROL);  // EDITCONTROL: a long file name breaks too
        y += body_h + S(4);
        const int by = H - M - BH;  // the bottom row: Back / Next, or Cancel while working
        if (IsWindowVisible(g_wz_stop)) place(g_wz_stop, M, by, cw, BH);
        else if (IsWindowVisible(g_wz_prev)) row({g_wz_prev, g_wz_next}, by);
        else place(g_wz_next, M, by, cw, BH);
        const int bottom = by - G - S(2);
        // the progress block: bar, what is going on, how far; then the report box
        auto progress_block = [&](int& yy) {
            g_wz.bar_rc = {M + S(2), yy + S(2), W - M - S(2), yy + S(8)};
            yy += S(14);
            label(yy, S(18), nullptr, &ui::row_title, g_wz.bar == Bar::Fail ? ui::ACCENT : g_wz.bar == Bar::Ok ? ui::GOOD : ui::TEXT,
                  g_wz_phase);
            yy += S(19);
            label(yy, S(16), nullptr, &ui::fine, ui::MUTED, g_wz_detail);
            yy += S(22);
            in_card(g_wz_report, yy, std::max(S(56), bottom - yy), S(10), S(6), M, W - M);
        };
        if (g_wz.step == WZ_GAME) {
            const int all_w = S(56);
            const int rest = cw - all_w - 2 * G;
            const int need_w = rest * 42 / 100;
            place(g_wz_all, M, y, all_w, BH);
            place(g_wz_need, M + all_w + G, y, need_w, BH);
            place(g_wz_have, M + all_w + G + need_w + G, y, W - M - (M + all_w + G + need_w + G), BH);
            y += BH + G;
            in_card(g_wz_list, y, std::max(S(84), bottom - y), S(4), S(4), M, W - M);
            ListView_SetColumnWidth(g_wz_list, 0, cw - 2 * S(4) - sb);
            ListView_SetColumnWidth(g_wz_list, 1, 0);
        } else if (g_wz.step == WZ_ROM || g_wz.step == WZ_TABLE) {
            if (IsWindowVisible(g_wz_tables)) {
                const int n = std::min(3, ListView_GetItemCount(g_wz_tables)), lh = n * S(28) + S(10);
                in_card(g_wz_tables, y, lh, S(4), S(4), M, W - M);
                ListView_SetColumnWidth(g_wz_tables, 0, cw - 2 * S(4) - (n < ListView_GetItemCount(g_wz_tables) ? sb : 0));
                ListView_SetColumnWidth(g_wz_tables, 1, 0);
                y += lh + G;
            }
            if (IsWindowVisible(g_wz_link)) {
                place(g_wz_link, M, y, cw, BH);
                y += BH + G;
            }
            if (IsWindowVisible(g_wz_pick)) {
                if (IsWindowVisible(g_wz_pick_img)) row({g_wz_pick, g_wz_pick_img}, y);  // the card: a .zip, or an image
                else place(g_wz_pick, M, y, cw, BH);
                y += BH + S(12);
            }
            progress_block(y);
        } else {  // done: where the table (or the card image) is
            in_card(g_wz_path, y, S(64), S(10), S(7), M, W - M);
            y += S(64) + G;
            row({g_wz_open, g_wz_copy}, y);
            y += BH + S(12);
            in_card(g_wz_report, y, std::max(S(56), bottom - y), S(10), S(6), M, W - M);
        }
    }
    InvalidateRect(g_wnd, nullptr, FALSE);
}

void show_page(Page p) {
    if (g_page == PAGE_CONFIG && p != PAGE_CONFIG) save_settings();
    g_page = p;
    ui::hover = nullptr;
    for (int i = 0; i < PAGE_COUNT; i++)
        for (HWND h : g_pages[i]) ShowWindow(h, SW_HIDE);
    if (p != PAGE_WIZARD)  // the wizard shows what its step needs (wz_sync)
        for (HWND h : g_pages[p]) ShowWindow(h, SW_SHOW);
    ShowWindow(g_back, p == PAGE_MENU ? SW_HIDE : SW_SHOW);
    layout();
    if (p == PAGE_TEST) SetFocus(g_list);
    else if (p == PAGE_TABLES) SetFocus(g_tables_list);
    else if (p == PAGE_WIZARD) {}  // wz_sync sets it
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
    // Alt+D for Add game
    const wchar_t* mt[kTiles] = {L"&Test", L"A&dd game", L"Ta&bles", L"&Config", L"&About", L"E&xit"};
    for (int i = 0; i < kTiles; i++)
        g_menu_btn[i] = ui::owned(mk(L"BUTTON", mt[i], WS_TABSTOP | BS_OWNERDRAW, ID_MENU_TEST + i), ui::K_TILE);
    g_info = mk(L"STATIC", L"", 0, -1);  // never shown: the Test page paints its text

    // Test
    g_list = list(ID_LIST, {L"Game", L"Status"});
    g_rom_all = button(L"All", ID_ROM_ALL, nullptr, true);
    g_rom_have = button(L"Installed", ID_ROM_HAVE, nullptr);
    g_rom_need = button(L"To install", ID_ROM_NEED, nullptr);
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
    g_perf = toggle(L"Performance log", L"logs\\perf: frame times, CPU, memory (with Visual Pinball too)", ID_PERF);
    g_hwvideo = toggle(L"Hardware video decoding", L"Game videos decoded by the graphics card. Off: by the CPU",
                       ID_HWVIDEO);
    g_hz = toggle(L"50 Hz mains", L"Off: a 60 Hz cabinet (North America)", ID_HZ);
    g_azahar = toggle(L"Azahar CPU engine", have_azahar() ? L"Azahar's dynarmic. Off: Vita3K's dynarmic"
                                                          : L"unspike-azahar.exe is missing: Vita3K's dynarmic is used",
                      ID_AZAHAR);
    g_dof = toggle(L"Cabinet toys (DOF)",
                   L"UnSpike drives DOF from the machine: VPX 10.9's libdof, else DirectOutput. Off: the table's own",
                   ID_DOF);
    g_dof_b2s = toggle(L"No backglass with DOF",
                       L"Fallback only: B2S.Server stays off. Normally it keeps the backglass with its plugins off",
                       ID_DOF_B2S);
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
    g_open_keys = button(L"Cabinet keys", ID_OPEN_KEYS, L"\xE765");  // Keyboard

    // About
    wchar_t about[4096];
    swprintf(about, 4096, kAbout, kVersion);
    g_about_text = mk(L"EDIT", about, WS_VSCROLL | ES_MULTILINE | ES_READONLY, -1);
    ui::dark(g_about_text);
    g_open_licenses = button(L"Licenses", ID_OPEN_LICENSES, L"\xE8B7");

    // Add game
    g_wz_list = list(ID_WZ_LIST, {L"Game", L"Status"});
    g_wz_all = button(L"All", ID_WZ_ALL, nullptr, true);
    g_wz_need = button(L"Not Installed", ID_WZ_NEED, nullptr);
    g_wz_have = button(L"Already Installed", ID_WZ_HAVE, nullptr);
    g_wz_tables = list(ID_WZ_TABLES, {L"Table", L""});
    g_wz_link = button(L"Open the download page", ID_WZ_LINK, L"\xE774");  // Globe
    g_wz_pick = button(L"Extract a .zip", ID_WZ_PICK, L"\xE8E5", true);  // OpenFile
    g_wz_pick_img = button(L"Copy an image", ID_WZ_PICK_IMG, L"\xE8C8");     // Copy
    g_wz_prev = button(L"Back", ID_WZ_PREV, L"\xE72B");
    g_wz_next = button(L"Next", ID_WZ_NEXT, L"\xE72A", true);
    g_wz_stop = button(L"Cancel", ID_WZ_CANCEL, L"\xE711");
    g_wz_open = button(L"Open folder", ID_WZ_OPEN, L"\xE8B7");
    g_wz_copy = button(L"Copy path", ID_WZ_COPY, L"\xE8C8");
    g_wz_report = mk(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, ID_WZ_REPORT);
    ui::dark(g_wz_report);
    g_wz_path = mk(L"EDIT", L"", ES_MULTILINE | ES_READONLY, ID_WZ_PATH);  // selectable, wraps
    for (HWND* hs : {&g_wz_title, &g_wz_body, &g_wz_phase, &g_wz_detail}) *hs = mk(L"STATIC", L"", 0, -1);

    // Tables
    g_tables_list = list(ID_TABLES_LIST, {L"Table", L"Patch"});
    g_tables_detail = mk(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_READONLY, ID_TABLES_DETAIL);
    ui::dark(g_tables_detail);
    g_tables_update = button(L"Update", ID_TABLES_UPDATE, L"\xE72C", true);  // Refresh
    g_tables_update_all = button(L"Update all", ID_TABLES_UPDATE_ALL, L"\xE895");  // Sync
    g_tables_prepare = button(L"Prepare table", ID_VPX_PREPARE, L"\xE8E5");
    g_tables_open = button(L"vpx", ID_OPEN_VPX, L"\xE8B7");

    g_pages[PAGE_MENU] = {g_menu_btn[0], g_menu_btn[1], g_menu_btn[2], g_menu_btn[3], g_menu_btn[4], g_menu_btn[5]};
    g_pages[PAGE_TABLES] = {g_tables_list, g_tables_detail, g_tables_update, g_tables_update_all, g_tables_prepare,
                            g_tables_open};
    g_pages[PAGE_WIZARD] = {g_wz_list, g_wz_all, g_wz_need, g_wz_have, g_wz_tables, g_wz_link, g_wz_pick, g_wz_pick_img, g_wz_prev, g_wz_next, g_wz_stop,
                            g_wz_open, g_wz_copy, g_wz_report, g_wz_path};
    g_pages[PAGE_TEST] = {g_list, g_rom_all, g_rom_have, g_rom_need, g_start, g_stop, g_rescan, g_open_nvram, g_status,
                          g_filter, g_clear, g_log};
    g_pages[PAGE_CONFIG] = {g_display, g_splash, g_verbose, g_strace, g_perf, g_hwvideo, g_hz, g_azahar, g_extra, g_open_root, g_open_roms,
                            g_open_logs, g_dof, g_dof_b2s, g_vpx_prepare, g_open_vpx, g_open_keys};
    g_pages[PAGE_KEYS] = {g_keylist, g_key_change, g_key_clear, g_key_reset};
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
    if (vk == VK_F1 || vk == VK_F2) {  // the screen window's stats panel and guide
        MessageBoxW(g_wnd,
                    vk == VK_F1 ? L"F1 shows the statistics panel in the game window; choose another key."
                                : L"F2 shows or hides the guide in the game window; choose another key.",
                    L"UnSpike", MB_ICONINFORMATION);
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

// --- the Add game wizard: the page -------------------------------------------------
// 1 Game: pick a known card. 2 Card image: its download page, then the downloaded
// .zip (or the image itself), extracted into roms\ and checked - skipped when the
// card is already there. 3 Table: the table's download page, then the .vpx,
// prepared into vpx\ - or skipped. 4 Done: where the table to open in Visual
// Pinball X is. Each job shows a bar, the phase, the numbers, and a report of
// the finished steps.
int g_wz_table_sel = 0;

void set_text(HWND h, const std::wstring& s) {
    if (get_text(h) != s) SetWindowTextW(h, s.c_str());
}
void report_add(const std::wstring& line) {
    const int len = GetWindowTextLengthW(g_wz_report);
    SendMessageW(g_wz_report, EM_SETSEL, len, len);
    SendMessageW(g_wz_report, EM_REPLACESEL, FALSE, LPARAM((len ? L"\r\n" + line : line).c_str()));
}
const WzCard* wz_card() { return g_wz.card >= 0 && g_wz.card < int(g_wz_cards.size()) ? &g_wz_cards[g_wz.card] : nullptr; }

// a checked image of card `ci` in roms\ (the last scan's word)
bool rom_ready(int ci, std::wstring& path) {
    std::lock_guard lk(g_scan_mu);
    for (auto& r : g_roms)
        if (r.st == St::Ok && r.compat == ci) { path = r.path; return true; }
    return false;
}

// Add game: the same split as Test. Not installed has no checked card image yet.
enum class WzShow { All, Needed, Installed };
WzShow g_wz_show = WzShow::All;

int wz_card_at(int row) {
    if (row < 0) return -1;
    LVITEMW it{};
    it.mask = LVIF_PARAM;
    it.iItem = row;
    return ListView_GetItem(g_wz_list, &it) ? int(it.lParam) : -1;
}

void wz_fill_games() {
    const int keep = wz_card_at(ListView_GetNextItem(g_wz_list, -1, LVNI_SELECTED));
    SendMessageW(g_wz_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(g_wz_list);
    int sel = -1, n = 0;
    for (int i = 0; i < int(g_wz_cards.size()); i++) {
        const WzCard& w = g_wz_cards[i];
        std::wstring title = g_compat[w.compat].title, path;
        const bool installed = rom_ready(w.compat, path);
        if (g_wz_show == WzShow::Needed && installed) continue;
        if (g_wz_show == WzShow::Installed && !installed) continue;
        const wchar_t* st = installed ? L"ready" : w.tables.empty() ? L"no table" : L"";
        LVITEMW it{};
        it.mask = LVIF_TEXT | LVIF_PARAM;
        it.iItem = n;
        it.lParam = i;
        it.pszText = title.data();
        ListView_InsertItem(g_wz_list, &it);
        ListView_SetItemText(g_wz_list, n, 1, const_cast<wchar_t*>(st));
        if (i == keep) sel = n;
        n++;
    }
    if (sel < 0 && n) sel = 0;
    if (sel >= 0) {
        ListView_SetItemState(g_wz_list, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(g_wz_list, sel, FALSE);
    }
    SendMessageW(g_wz_list, WM_SETREDRAW, TRUE, 0);
}

void set_wz_show(WzShow s) {
    g_wz_show = s;
    ui::set_primary(g_wz_all, s == WzShow::All);
    ui::set_primary(g_wz_need, s == WzShow::Needed);
    ui::set_primary(g_wz_have, s == WzShow::Installed);
    wz_fill_games();
    EnableWindow(g_wz_next, ListView_GetNextItem(g_wz_list, -1, LVNI_SELECTED) >= 0);
}

std::wstring wz_table_url() {
    const WzCard* w = wz_card();
    if (!w || w->tables.empty()) return {};
    const int i = std::clamp(g_wz_table_sel, 0, int(w->tables.size()) - 1);
    if (i == 0 && !w->table_url.empty()) return w->table_url;
    return widen(w->tables[i].url);
}

// the step's texts, which controls it shows, which are enabled
void wz_sync() {
    const WzCard* w = wz_card();
    const Compat* c = w ? &g_compat[w->compat] : nullptr;
    const bool busy = g_wz_busy;
    std::wstring title, body;
    bool show_list = false, show_tables = false, show_link = false, show_pick = false, show_progress = false, show_done = false;
    bool next_ok = false, link_ok = false;
    const wchar_t* next_label = L"Next";
    switch (g_wz.step) {
    case WZ_GAME:
        title = L"Which game?";
        body = L"The games UnSpike runs. You need the game's card image (from its download page or your own SD card) "
               L"and, to play it in Visual Pinball, one of its tables.";
        show_list = true;
        next_ok = ListView_GetNextItem(g_wz_list, -1, LVNI_SELECTED) >= 0;
        break;
    case WZ_ROM:
        title = c->title;
        show_progress = true;
        if (g_wz.rom_ok && g_wz.job == Wz::None && g_wz.bar == Bar::Off) {
            body = L"This card image is already in roms\\ and checked: nothing to do. Next.";
        } else {
            wchar_t b[1024];
            swprintf(b, 1024, L"1. On %s, download %s (%.1f GB unpacked).\n2. Extract that .zip into roms\\, or copy "
                              L"an image you already have (.raw / .img). Either way it is checked.",
                     w->rom_url.empty() ? L"the card's download page" : L"Stern's page", w->rom_zip.c_str(), c->size / 1e9);
            if (w->rom_url.empty()) wcscat_s(b, L"\nUnSpike has no download link for it yet.");
            body = b;
            show_link = show_pick = true;
            link_ok = !w->rom_url.empty();
        }
        next_ok = g_wz.rom_ok;
        break;
    case WZ_TABLE:
        title = L"Its Visual Pinball table";
        show_progress = !w->tables.empty();
        if (w->tables.empty()) {
            body = L"No Visual Pinball table is wired to this game yet: it plays from Test, in its own window.";
            next_ok = true;
        } else {
            const auto& t = w->tables[std::clamp(g_wz_table_sel, 0, int(w->tables.size()) - 1)];
            body = t.builds_on
                       ? L"1. Download " + widen(t.describe) + L" (the link).\n2. Download " + widen(t.from_describe) +
                             L", the table it is made on" + (t.from_url.empty() ? L"" : L": " + widen(t.from_url)) +
                             L".\n3. Choose the author's .vpx, then the original: both are only read; the prepared copy goes in vpx\\."
                       : L"1. Download " + widen(t.describe) + L".\n2. Choose the .vpx: it is only read; the prepared copy goes in vpx\\.";
            if (g_wz.table_ok && g_wz.bar == Bar::Off) {
                const std::wstring behind = patch_behind(w->tables[std::clamp(g_wz_table_sel, 0, int(w->tables.size()) - 1)]);
                body = behind.empty() ? L"Already prepared: " + g_wz.vpx_path + L"\nNext, or choose the .vpx to prepare it again."
                                      : L"Already prepared, but " + behind + L".\nChoose the .vpx to prepare it again, or Next.";
            }
            show_tables = w->tables.size() > 1;
            show_link = show_pick = true;
            link_ok = !wz_table_url().empty();
            next_ok = true;
            if (!g_wz.table_ok) next_label = L"Skip";
        }
        break;
    case WZ_DONE:
        show_done = true;
        next_label = L"Finish";
        next_ok = true;
        if (!g_wz.vpx_path.empty()) {
            title = L"Ready to play";
            body = L"Open this table with Visual Pinball X (64-bit): the game starts in UnSpike with it, its screen in "
                   L"a window of its own.";
            set_text(g_wz_path, g_wz.vpx_path);
        } else {
            title = L"The card image is ready";
            body = L"No table was prepared. Start the game from Test (main menu); a table can be prepared later from "
                   L"here or from Config.";
            set_text(g_wz_path, g_wz.rom_path);
        }
        break;
    }
    set_text(g_wz_title, title);
    set_text(g_wz_body, body);
    set_text(g_wz_next, next_label);
    set_text(g_wz_pick, g_wz.step == WZ_TABLE ? L"Choose the downloaded .vpx..." : L"Extract a .zip");
    auto show = [](HWND h, bool v) { ShowWindow(h, v ? SW_SHOW : SW_HIDE); };
    show(g_wz_list, show_list);
    show(g_wz_all, show_list);
    show(g_wz_need, show_list);
    show(g_wz_have, show_list);
    show(g_wz_tables, show_tables);
    show(g_wz_link, show_link);
    show(g_wz_pick, show_pick);
    show(g_wz_pick_img, show_pick && g_wz.step == WZ_ROM);
    show(g_wz_report, show_progress || show_done);
    show(g_wz_path, show_done);
    show(g_wz_open, show_done);
    show(g_wz_copy, show_done);
    show(g_wz_stop, busy);
    show(g_wz_prev, !busy && g_wz.step != WZ_GAME);
    show(g_wz_next, !busy);
    EnableWindow(g_wz_link, link_ok && !busy);
    EnableWindow(g_wz_pick, !busy);
    EnableWindow(g_wz_pick_img, !busy);
    EnableWindow(g_wz_tables, !busy);
    EnableWindow(g_wz_next, next_ok);
    EnableWindow(g_wz_stop, busy && !g_wz_cancel);
    if (!show_progress) g_wz.bar = Bar::Off;
    layout();
    // focus where the user goes next
    HWND f = GetFocus();
    if (!f || !IsWindowVisible(f) || !IsWindowEnabled(f) || GetParent(f) != g_wnd) {
        HWND to = busy ? g_wz_stop : g_wz.step == WZ_GAME ? g_wz_list : next_ok ? g_wz_next : show_pick ? g_wz_pick : g_back;
        SetFocus(to);
    }
}

// the file to pick on Stern's page, in the report box (selectable, so it can be copied into the page's search)
void wz_say_rom_file() {
    const WzCard* w = wz_card();
    if (!w) return;
    const Compat& c = g_compat[w->compat];
    report_add(L"File to download (" + c.title + L"):");
    report_add(L"  " + w->rom_zip);
}

void wz_clear_progress() {
    g_wz.bar = Bar::Off;
    g_wz.frac = 0;
    set_text(g_wz_phase, L"");
    set_text(g_wz_detail, L"");
    SetWindowTextW(g_wz_report, L"");
}

void wz_go(WzStep step) {
    g_wz.step = step;
    wz_clear_progress();
    const WzCard* w = wz_card();
    if (step == WZ_GAME) {
        wz_fill_games();
    } else if (step == WZ_ROM) {
        g_wz.rom_ok = rom_ready(w->compat, g_wz.rom_path);
        if (g_wz.rom_ok) report_add(L"\x2713 Already in roms\\: " + g_wz.rom_path);
        else wz_say_rom_file();
        if (!g_wz.rom_ok && g_scanning) report_add(L"(the roms folder is still being scanned: an image being checked shows up when it is done)");
    } else if (step == WZ_TABLE) {
        g_wz_table_sel = 0;
        SendMessageW(g_wz_tables, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(g_wz_tables);
        g_wz.table_ok = false;
        g_wz.vpx_path.clear();
        for (int i = 0; i < int(w->tables.size()); i++) {
            std::wstring d = widen(w->tables[i].name) + (w->tables[i].by.empty() ? L"" : L"  \x00B7  " + widen(w->tables[i].by));
            LVITEMW it{};
            it.mask = LVIF_TEXT;
            it.iItem = i;
            it.pszText = d.data();
            ListView_InsertItem(g_wz_tables, &it);
            // prepared before (here or from Config): it can be played already
            const std::wstring out = in_root(L"vpx\\") + widen(w->tables[i].output);
            if (!g_wz.table_ok && !w->tables[i].output.empty() && GetFileAttributesW(out.c_str()) != INVALID_FILE_ATTRIBUTES) {
                g_wz.table_ok = true;
                g_wz.vpx_path = out;
                g_wz_table_sel = i;
            }
        }
        if (!w->tables.empty())
            ListView_SetItemState(g_wz_tables, g_wz_table_sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        SendMessageW(g_wz_tables, WM_SETREDRAW, TRUE, 0);
    } else if (step == WZ_DONE) {
        report_add(L"Card image: " + g_wz.rom_path);
        if (!g_wz.vpx_path.empty()) {
            report_add(L"Prepared table: " + g_wz.vpx_path);
            report_add(L"Beside it: UnSpike.vbs (the system script the table loads).");
            report_add(L"After moving the UnSpike folder, run register-vpx.exe again.");
        }
    }
    SetFocus(nullptr);
    wz_sync();
}

void wz_open() {  // from the menu: a new run, unless a job is still going
    if (!g_wz_busy) {
        g_wz = Wz{};
        if (g_wz_cards.empty()) load_wizard();
    }
    show_page(PAGE_WIZARD);
    if (!g_wz_busy) wz_go(WZ_GAME);
    else wz_sync();
}

// --- the Tables page ------------------------------------------------------------------
int tables_sel() { return ListView_GetNextItem(g_tables_list, -1, LVNI_SELECTED); }

std::wstring table_row_status(const TableRow& r) {
    if (r.system) return r.state == TableRow::Current ? L"current" : L"outdated";
    switch (r.state) {
    case TableRow::Current: return L"rev " + std::to_wstring(r.rec.rev);
    case TableRow::Update: return L"rev " + std::to_wstring(r.rec.rev) + L" \x2192 " + std::to_wstring(r.map.rev);
    default: return L"not recorded";
    }
}

// the box under the list: the selected row, in full
std::wstring table_row_detail(const TableRow& r) {
    if (r.system) {
        return std::wstring(L"UnSpike.vbs: the system script the prepared tables load from the vpx folder.\r\n") +
               (r.state == TableRow::Current ? L"It is this UnSpike's."
                                             : L"It is not this UnSpike's (or it is missing): Update writes it again. No "
                                               L"table needs to be prepared again for it.");
    }
    std::wstring d = widen(r.map.describe) + L"\r\n";
    const std::wstring patch = L"Patch: " + widen(r.map.stem) + L" rev ";
    if (r.state == TableRow::Unknown) {
        d += patch + std::to_wstring(r.map.rev) + L" now. This copy was prepared by an UnSpike that did not record its "
             L"patch: Update prepares it again from your copy of the table.";
        return d;
    }
    if (r.state == TableRow::Current) d += patch + std::to_wstring(r.rec.rev) + L", up to date.";
    else if (r.rec.stem != r.map.stem)
        d += L"Patch: made with " + widen(r.rec.stem) + L" rev " + std::to_wstring(r.rec.rev) + L", now " + widen(r.map.stem) +
             L" rev " + std::to_wstring(r.map.rev) + L".";
    else
        d += patch + std::to_wstring(r.rec.rev) + L", now rev " + std::to_wstring(r.map.rev) + L": Update prepares it again.";
    if (r.state == TableRow::Update && !r.map.note.empty()) d += L"\r\nWhat changed: " + widen(r.map.note);
    d += L"\r\nPrepared " + widen(r.rec.when) + L" by UnSpike " + widen(r.rec.unspike) + L", from:\r\n" + r.rec.source;
    if (!r.rec.source.empty() && !file_exists(r.rec.source)) d += L"\r\n(this file is gone: Update asks where it is)";
    return d;
}

void tables_sync() {
    const int i = tables_sel();
    const bool any = i >= 0 && i < int(g_table_rows.size());
    std::wstring d;
    if (g_table_rows.empty())
        d = L"No table prepared yet. Prepare table (or Add game) makes a copy of your table that runs in UnSpike.";
    else if (any)
        d = table_row_detail(g_table_rows[i]);
    SetWindowTextW(g_tables_detail, d.c_str());
    InvalidateRect(g_tables_list, nullptr, FALSE);  // the rows are drawn wider than the column: repaint the old one whole
    EnableWindow(g_tables_update, any && g_table_rows[i].state != TableRow::Current);
    EnableWindow(g_tables_update_all, g_tables_todo || g_vbs_outdated);
    InvalidateRect(g_tables_update, nullptr, FALSE);
    InvalidateRect(g_tables_update_all, nullptr, FALSE);
}

void tables_changed() {
    g_table_rows = scan_tables();
    g_tables_count = g_tables_todo = 0;
    g_vbs_outdated = false;
    for (auto& r : g_table_rows) {
        if (r.system) g_vbs_outdated = r.state != TableRow::Current;
        else {
            g_tables_count++;
            g_tables_todo += r.state != TableRow::Current;
        }
    }
    if (g_menu_btn[kTablesTile]) InvalidateRect(g_menu_btn[kTablesTile], nullptr, FALSE);
    if (!g_tables_list) return;
    const int keep = tables_sel();
    SendMessageW(g_tables_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(g_tables_list);
    for (int i = 0; i < int(g_table_rows.size()); i++) {
        const TableRow& r = g_table_rows[i];
        std::wstring name = r.system ? L"UnSpike.vbs (system script)" : widen(r.map.name);
        std::wstring st = table_row_status(r);
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = i;
        it.pszText = name.data();
        ListView_InsertItem(g_tables_list, &it);
        ListView_SetItemText(g_tables_list, i, 1, st.data());
    }
    if (!g_table_rows.empty()) {
        // keep the row, else the first one to update
        int sel = keep;
        if (sel < 0 || sel >= int(g_table_rows.size())) {
            sel = 0;
            for (int i = 0; i < int(g_table_rows.size()); i++)
                if (g_table_rows[i].state != TableRow::Current) { sel = i; break; }
        }
        ListView_SetItemState(g_tables_list, sel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
    SendMessageW(g_tables_list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_tables_list, nullptr, TRUE);
    tables_sync();
}

// brings one row up to date, adding a line to `log`; may ask where the table's source is
bool update_table_row(const TableRow& r, std::wstring& log) {
    const std::wstring dir = in_root(L"vpx");
    if (r.system) {
        if (unspike_vbs_current(dir)) return true;  // a table prepared just before wrote it
        const bool ok = write_unspike_vbs(dir);
        log += ok ? L"\x2713 UnSpike.vbs written again\n"
                  : L"\x2717 UnSpike.vbs could not be written (is a table open in Visual Pinball?)\n";
        return ok;
    }
    const std::wstring name = widen(r.map.name);
    PrepResult res;
    // a table made on its author's own table needs that one too: the one it was made with, else asked for
    std::wstring base = r.known ? r.rec.base : L"";
    if (r.map.builds_on && (base.empty() || !file_exists(base))) {
        const std::wstring title = L"Where is the author's table, " + widen(r.map.describe) + L"? (it is only read)";
        if (!pick_vpx(base, title)) {
            log += L"\x2717 " + name + L": the author's table was not chosen\n";
            return false;
        }
    }
    auto run = [&](const std::wstring& src) {
        HCURSOR old = SetCursor(LoadCursor(nullptr, IDC_WAIT));
        res = prepare_vpx_core(src, {r.map.stem}, {}, base);
        SetCursor(old);
    };
    const std::wstring known = r.known ? r.rec.source : L"";
    bool ask = true;
    if (!known.empty() && file_exists(known)) {
        run(known);
        if (!res.ok) {
            const std::wstring q = name + L" could not be prepared again from\n" + known + L"\n\n" + widen(res.err) +
                                   L"\n\nChoose your copy of the table?";
            ask = MessageBoxW(g_wnd, q.c_str(), L"UnSpike: Tables", MB_ICONWARNING | MB_YESNO) == IDYES;
        }
    }
    if (!res.ok && ask) {
        const std::wstring title = (!known.empty() && !file_exists(known) ? L"Where is your copy of " : L"Your copy of ") +
                                   (r.map.builds_on ? widen(r.map.from_describe) : widen(r.map.describe)) +
                                   L" now? (it is only read)";
        std::wstring src;
        if (pick_vpx(src, title)) run(src);
        else if (res.err.empty()) res.err = "no table chosen";
    }
    if (res.ok) {
        log += L"\x2713 " + name + L": patch rev " + std::to_wstring(res.prep.rev) + L"\n";
        if (!res.registered) log += L"   unspike-vpx.dll could not be registered: the table will not find UnSpike.Controller\n";
    } else {
        log += L"\x2717 " + name + L": " + widen(res.err) + L"\n";
    }
    return res.ok;
}

// Update (the selected row) or Update all (every row not current)
void tables_update(bool all) {
    std::vector<TableRow> todo;
    const int sel = tables_sel();
    for (int i = 0; i < int(g_table_rows.size()); i++)
        if (g_table_rows[i].state != TableRow::Current && (all || i == sel)) todo.push_back(g_table_rows[i]);
    if (todo.empty()) return;
    std::wstring log;
    int ok = 0;
    for (auto& r : todo) ok += update_table_row(r, log);
    tables_changed();
    if (log.empty()) return;  // only UnSpike.vbs, which a preparation had already written
    MessageBoxW(g_wnd, log.c_str(), L"UnSpike: Tables", ok == int(todo.size()) ? MB_ICONINFORMATION : MB_ICONWARNING);
}

std::wstring downloads_dir() {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &p))) out = p;
    CoTaskMemFree(p);
    return out;
}
bool pick_file(const wchar_t* filter, const wchar_t* title, const wchar_t* key, std::wstring& out) {
    wchar_t file[MAX_PATH] = L"";
    std::wstring dir = cfg_get(key, L"");
    if (dir.empty()) dir = downloads_dir();
    OPENFILENAMEW of{sizeof of};
    of.hwndOwner = g_wnd;
    of.lpstrFilter = filter;
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    of.lpstrTitle = title;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return false;
    out = file;
    cfg_set(key, out.substr(0, out.find_last_of(L"\\/")));
    return true;
}

void wz_begin(Wz::Job job, const std::wstring& what) {
    g_wz.job = job;
    wz_clear_progress();
    g_wz.bar = Bar::Run;
    report_add(what);
    set_text(g_wz_phase, L"Starting...");
}

// card step: `image` false: the .zip downloaded from Stern, extracted into roms\ (its folder);
// true: an image already extracted (or read from the user's own SD card), copied there
void wz_pick(bool image = false) {
    const WzCard* w = wz_card();
    if (!w || g_wz_busy) return;
    std::wstring src;
    if (g_wz.step == WZ_ROM) {
        const bool ok = image ? pick_file(L"Card images (*.raw;*.img)\0*.raw;*.img\0All files\0*.*\0",
                                          L"The card image to copy into roms\\", L"rom_source_dir", src)
                              : pick_file(L"Zip archives (*.zip)\0*.zip\0", L"The .zip you downloaded from Stern",
                                          L"rom_source_dir", src);
        if (!ok) return;
        g_wz.rom_ok = false;
        wz_begin(Wz::Rom, L"Source: " + src);
        wz_start(wz_rom_worker, src, w->compat);
    } else if (g_wz.step == WZ_TABLE) {
        if (w->tables.empty()) return;
        const auto& sel = w->tables[std::clamp(g_wz_table_sel, 0, int(w->tables.size()) - 1)];
        std::vector<std::string> only;
        std::wstring base;
        if (sel.builds_on) {
            // the author's table first, then the original download it is made on
            if (!pick_file(L"Visual Pinball tables (*.vpx)\0*.vpx\0",
                           (L"The author's table you downloaded: " + widen(sel.name) + L" (it is only read)").c_str(),
                           L"vpx_source_dir", base))
                return;
            if (!pick_file(L"Visual Pinball tables (*.vpx)\0*.vpx\0",
                           (L"The original it is made on: " + widen(sel.from_describe) + L" (it is only read)").c_str(),
                           L"vpx_source_dir", src))
                return;
            only = {sel.stem};
        } else {
            if (!pick_file(L"Visual Pinball tables (*.vpx)\0*.vpx\0", L"The table you downloaded (it is only read)",
                           L"vpx_source_dir", src))
                return;
            for (auto& t : w->tables)
                if (!t.builds_on) only.push_back(t.stem);
        }
        g_wz.table_ok = false;
        g_wz.vpx_path.clear();
        wz_begin(Wz::Table, L"Source: " + src + (base.empty() ? L"" : L"\nThe author's table: " + base));
        wz_start(wz_table_worker, src, only, base);
    }
    wz_sync();
}

// WM_APP_WIZARD: the worker's progress (finished: 1)
void wz_on_progress(bool finished) {
    WzProgress p;
    {
        std::lock_guard lk(g_wz_mu);
        p = g_wz_prog;
        g_wz_prog.log.clear();
        g_wz_prog.details.clear();
    }
    for (auto& line : p.log) report_add(line);
    if (!finished) {
        wchar_t b[256];
        set_text(g_wz_phase, g_wz_cancel ? L"Cancelling..." : p.phase + L"...");
        if (p.total > 1) {  // bytes: how far, how fast, how long still
            const double secs = std::max(0.001, (GetTickCount64() - p.t0) / 1000.0);
            const double rate = p.done / secs;
            g_wz.frac = double(p.done) / double(p.total);
            swprintf(b, 256, L"%.2f / %.2f GB  \x00B7  %d %%", p.done / 1e9, p.total / 1e9, int(g_wz.frac * 100));
            std::wstring d = b;
            if (secs > 1.5 && rate > 0) {
                swprintf(b, 256, L"  \x00B7  %.0f MB/s  \x00B7  %s left", rate / 1e6,
                         fmt_secs(ULONGLONG((p.total - p.done) / rate)).c_str());
                d += b;
            }
            set_text(g_wz_detail, d);
        } else if (p.steps) {  // the table: its steps
            g_wz.frac = double(p.step - 1) / p.steps;
            swprintf(b, 256, L"Step %d of %d", p.step, p.steps);
            set_text(g_wz_detail, b);
        } else {
            set_text(g_wz_detail, L"");
        }
        InvalidateRect(g_wnd, nullptr, FALSE);  // the bar and the texts are painted by the window
        return;
    }
    // finished
    if (g_wz_thread.joinable()) g_wz_thread.join();
    g_wz_busy = false;
    const Wz::Job job = g_wz.job;
    g_wz.job = Wz::None;
    if (job == Wz::Table) tables_changed();
    if (p.ok) {
        g_wz.bar = Bar::Ok;
        g_wz.frac = 1;
        if (job == Wz::Rom) {
            g_wz.rom_ok = true;
            g_wz.rom_path = p.dst;
            set_text(g_wz_phase, L"Card image installed");
            set_text(g_wz_detail, p.dst.substr(p.dst.find_last_of(L"\\/") + 1));
            if (g_scanning) g_rescan_pending = true;  // the Test page finds it at the next scan
            else start_scan();
        } else {
            g_wz.table_ok = true;
            g_wz.vpx_path = p.dst;
            set_text(g_wz_phase, L"Table prepared");
            set_text(g_wz_detail, p.dst.substr(p.dst.find_last_of(L"\\/") + 1));
            if (!p.details.empty()) {
                report_add(L"Details:");
                for (auto& line : p.details) report_add(L"  \x2022 " + line);
            }
        }
    } else {
        g_wz.bar = Bar::Fail;
        const bool cancelled = g_wz_cancel;
        set_text(g_wz_phase, cancelled ? L"Cancelled" : job == Wz::Rom ? L"The card image was not installed" : L"The table was not prepared");
        set_text(g_wz_detail, cancelled ? L"Nothing was kept." : L"See below, then choose another file.");
        if (!cancelled) {
            std::wstring e = p.err;  // its lines into the report, \r\n for the edit box
            size_t i = 0;
            bool first = true;
            while (i <= e.size()) {
                size_t j = e.find(L'\n', i);
                if (j == std::wstring::npos) j = e.size();
                report_add((first ? L"\x2717 " : L"   ") + e.substr(i, j - i));
                first = false;
                i = j + 1;
            }
            if (job == Wz::Rom) wz_say_rom_file();  // what to choose instead
        }
    }
    g_wz_cancel = false;
    SetFocus(nullptr);
    wz_sync();
    if (p.ok) SetFocus(g_wz_next);
}

// leaving the wizard (or UnSpike) while a job runs: ask, then stop it
bool wz_may_leave() {
    if (!g_wz_busy) return true;
    if (MessageBoxW(g_wnd, g_wz.job == Wz::Rom ? L"The card image is being installed. Stop and throw away what was done?"
                                               : L"The table is being prepared. Stop?",
                    L"UnSpike", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
        return false;
    g_wz_cancel = true;
    if (g_wz_thread.joinable()) g_wz_thread.join();  // tar.exe is killed at once; the patcher ends its step
    g_wz_busy = false;
    g_wz.job = Wz::None;
    MSG m;  // its last messages are stale now
    while (PeekMessageW(&m, g_wnd, WM_APP_WIZARD, WM_APP_WIZARD, PM_REMOVE)) {}
    g_wz_cancel = false;
    return true;
}

void copy_text(const std::wstring& s) {
    if (!OpenClipboard(g_wnd)) return;
    EmptyClipboard();
    if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t))) {
        memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(g);
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
    }
    CloseClipboard();
}
// Explorer, on the file's folder with the file selected
void reveal(const std::wstring& path) {
    if (path.empty()) return;
    ShellExecuteW(g_wnd, L"open", L"explorer.exe", (L"/select,\"" + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}

void wz_command(int id) {
    const WzCard* w = wz_card();
    switch (id) {
    case ID_WZ_NEXT:
        if (!IsWindowEnabled(g_wz_next)) return;
        if (g_wz.step == WZ_GAME) {
            const int i = wz_card_at(ListView_GetNextItem(g_wz_list, -1, LVNI_SELECTED));
            if (i < 0) return;
            g_wz.card = i;
            g_wz.rom_ok = g_wz.table_ok = false;
            g_wz.rom_path.clear();
            g_wz.vpx_path.clear();
            wz_go(WZ_ROM);
        } else if (g_wz.step == WZ_ROM) {
            wz_go(WZ_TABLE);
        } else if (g_wz.step == WZ_TABLE) {
            if (!g_wz.table_ok) g_wz.vpx_path.clear();
            wz_go(WZ_DONE);
        } else {
            show_page(PAGE_MENU);
        }
        return;
    case ID_WZ_PREV:
        if (g_wz.step > WZ_GAME) wz_go(WzStep(g_wz.step - 1));
        return;
    case ID_WZ_CANCEL:
        if (g_wz_busy) {
            g_wz_cancel = true;
            set_text(g_wz_phase, L"Cancelling...");
            EnableWindow(g_wz_stop, FALSE);
            layout();
        }
        return;
    case ID_WZ_LINK: {
        const std::wstring url = g_wz.step == WZ_ROM ? (w ? w->rom_url : L"") : wz_table_url();
        if (!url.empty()) ShellExecuteW(g_wnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    case ID_WZ_PICK: wz_pick(); return;
    case ID_WZ_PICK_IMG: wz_pick(true); return;
    case ID_WZ_OPEN: reveal(get_text(g_wz_path)); return;
    case ID_WZ_COPY: copy_text(get_text(g_wz_path)); report_add(L"Path copied to the clipboard."); return;
    case ID_WZ_ALL: set_wz_show(WzShow::All); return;
    case ID_WZ_NEED: set_wz_show(WzShow::Needed); return;
    case ID_WZ_HAVE: set_wz_show(WzShow::Installed); return;
    }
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
        if (load_compat()) {
            info = std::to_wstring(g_compat.size()) + (g_compat.size() == 1 ? L" known game" : L" known games") +
                   L"  \x00B7  card images go in roms\\";
            load_wizard();
        }
        SetWindowTextW(g_info, info.c_str());
        SetTimer(h, TIMER_ID, 150, nullptr);
        start_scan();
        update_buttons();
        show_page(PAGE_MENU);
        return 0;
    }
    case WM_SIZE: layout(); return 0;
    case WM_MOUSEWHEEL:  // from the page or, passed up, from a control on it
        if (g_page == PAGE_CONFIG) {
            g_cfg_scroll = std::max(0, g_cfg_scroll - GET_WHEEL_DELTA_WPARAM(w) * ui::S(66) / WHEEL_DELTA);
            layout();  // it clamps the far end
            return 0;
        }
        break;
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
    case WM_GETMINMAXINFO: {  // resizable, down to a minimum
        auto* mm = reinterpret_cast<MINMAXINFO*>(l);
        mm->ptMinTrackSize.y = ui::S(600);
        if (ui::outer_w) mm->ptMinTrackSize.x = ui::outer_w;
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
        ui::update_min_width();
        layout();
        return 0;
    }
    case WM_TIMER: on_timer(); return 0;
    case WM_APP_EXITED: on_exited(); return 0;
    case WM_APP_WIZARD: wz_on_progress(w == 1); return 0;
    case WM_APP_VPXCHECK: check_vpx_registration(); return 0;
    case WM_APP_SCANNED:
        if (w == 1) {
            refresh_list();  // final: rebuild (adds the missing cards)
            if (g_page == PAGE_WIZARD && g_wz.step == WZ_GAME) wz_fill_games();  // the "ready" marks
            if (g_rescan_pending) { g_rescan_pending = false; start_scan(); }
        }
        else {
            // progress: update rows in place if the list has the same rows, else rebuild
            std::lock_guard lk(g_scan_mu);
            if (g_rom_show == RomShow::All && ListView_GetItemCount(g_list) == int(g_roms.size())) {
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
        if (nh->idFrom == ID_WZ_LIST) {
            if (nh->code == LVN_ITEMCHANGED && g_wz.step == WZ_GAME) EnableWindow(g_wz_next, ListView_GetNextItem(g_wz_list, -1, LVNI_SELECTED) >= 0);
            if (nh->code == NM_DBLCLK) wz_command(ID_WZ_NEXT);
        }
        if (nh->idFrom == ID_WZ_TABLES && nh->code == LVN_ITEMCHANGED) {
            const int i = ListView_GetNextItem(g_wz_tables, -1, LVNI_SELECTED);
            if (i >= 0 && i != g_wz_table_sel) { g_wz_table_sel = i; wz_sync(); }
        }
        if (nh->idFrom == ID_TABLES_LIST) {
            if (nh->code == LVN_ITEMCHANGED) tables_sync();
            if (nh->code == NM_DBLCLK) tables_update(false);
        }
        if (nh->idFrom == ID_LIST) {
            if (nh->code == LVN_ITEMCHANGED) update_buttons();
            if (nh->code == NM_DBLCLK) start();
        }
        if ((nh->idFrom == ID_LIST || nh->idFrom == ID_KEYLIST || nh->idFrom == ID_WZ_LIST || nh->idFrom == ID_WZ_TABLES ||
             nh->idFrom == ID_TABLES_LIST) &&
            nh->code == NM_CUSTOMDRAW)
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
        case ID_MENU_ADD: wz_open(); return 0;
        case ID_WZ_LIST: case ID_WZ_TABLES: case ID_WZ_LINK: case ID_WZ_PICK: case ID_WZ_PICK_IMG: case ID_WZ_PREV: case ID_WZ_NEXT:
        case ID_WZ_CANCEL: case ID_WZ_OPEN: case ID_WZ_COPY: case ID_WZ_ALL: case ID_WZ_NEED: case ID_WZ_HAVE:
            if (HIWORD(w) == BN_CLICKED) wz_command(LOWORD(w));
            return 0;
        case ID_MENU_TABLES: tables_changed(); show_page(PAGE_TABLES); return 0;
        case ID_TABLES_UPDATE: tables_update(false); return 0;
        case ID_TABLES_UPDATE_ALL: tables_update(true); return 0;
        case ID_MENU_CONFIG: g_cfg_scroll = 0; show_page(PAGE_CONFIG); return 0;
        case ID_MENU_ABOUT: show_page(PAGE_ABOUT); return 0;
        case ID_MENU_EXIT: PostMessageW(h, WM_CLOSE, 0, 0); return 0;
        case ID_BACK:
            if (g_page == PAGE_WIZARD && !wz_may_leave()) return 0;
            if (g_capture >= 0) { g_capture = -1; refresh_keys(); }
            show_page(g_page == PAGE_KEYS ? PAGE_CONFIG : PAGE_MENU);  // the keys are a part of Config
            return 0;
        case ID_OPEN_KEYS: show_page(PAGE_KEYS); return 0;
        case ID_START: start(); return 0;
        case ID_STOP: stop(); return 0;
        case ID_RESCAN: start_scan(); update_buttons(); return 0;
        case ID_ROM_ALL: set_rom_show(RomShow::All); return 0;
        case ID_ROM_HAVE: set_rom_show(RomShow::Installed); return 0;
        case ID_ROM_NEED: set_rom_show(RomShow::Needed); return 0;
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
        case ID_DISPLAY: case ID_SPLASH: case ID_VERBOSE: case ID_STRACE: case ID_PERF: case ID_HWVIDEO: case ID_HZ: case ID_AZAHAR:
        case ID_DOF: case ID_DOF_B2S:
            if (HIWORD(w) == BN_CLICKED) save_settings();
            return 0;
        case ID_EXTRA:
            if (HIWORD(w) == EN_KILLFOCUS) save_settings();
            return 0;
        }
        break;
    case WM_CLOSE:
        if (!confirm_exit() || !wz_may_leave()) return 0;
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
        std::wstring game, handoff, card, out;
        for (int i = 1; i + 1 < argc; i++) {
            if (wcscmp(argv[i], L"--vpx") == 0) game = argv[++i];
            else if (wcscmp(argv[i], L"--handoff") == 0) handoff = argv[++i];
            else if (wcscmp(argv[i], L"--command") == 0 && i + 2 < argc) { card = argv[++i]; out = argv[++i]; }
        }
        LocalFree(argv);
        if (!card.empty()) return command_main(card, out);  // --command <card> <file>: the command line, for tools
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
    // 500 px wide at start (ui::fit_width), resizable down to 300
    HWND h = CreateWindowExW(0, L"unspike", UNSPIKE_WNAME, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, 520, 680, nullptr, nullptr, inst, nullptr);
    const BOOL dark = TRUE;  // a dark title bar, to match the pages (Windows 10 2004+ / 11)
    DwmSetWindowAttribute(h, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    ui::fit_width(500, ui::S(660));
    tables_changed();  // the Tables tile says how many tables are to update
    ShowWindow(h, show);
    ui::fit_width(500);  // again, now that the frame is real
    PostMessageW(h, WM_APP_VPXCHECK, 0, 0);  // once the window is up
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (capture_key(msg)) continue;  // a key for the Config page's key list
        if (!IsDialogMessageW(h, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    g_scan_cancel = true;
    g_wz_cancel = true;
    if (g_scan_thread.joinable()) g_scan_thread.join();
    if (g_wz_thread.joinable()) g_wz_thread.join();
    return 0;
}
