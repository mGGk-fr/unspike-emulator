// b2s_settings.h - B2S.Server's plugin switch in a tables folder's B2STableSettings.xml
// (spike2-vpx 0.8.5's padcabinet.set_b2s_plugins / b2s_plugins_on).
//
// B2S.Server reads <B2STableSettings><ArePluginsOn> from the folder of the table it runs beside.
// With it at 0 the backglass still shows, but B2S.Server does not load its DirectOutput plugin,
// so UnSpike's own DOF host can have the cabinet's devices without a second DOF fighting it.
// UnSpike writes it only in its own vpx folder, where its prepared tables live: the person's
// other tables keep their B2S settings. A file this cannot read for sure is never written.
#pragma once
#include <windows.h>

#include <cctype>
#include <cstdint>
#include <string>

namespace unspike::b2s {

inline std::wstring settings_file(const std::wstring& dir) { return dir + L"\\B2STableSettings.xml"; }

// the whole file; false when it cannot be read
inline bool read_file(const std::wstring& path, std::string& out) {
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER n;
    bool ok = GetFileSizeEx(h, &n) && n.QuadPart < (16 << 20);
    if (ok) {
        out.resize(size_t(n.QuadPart));
        DWORD got = 0;
        ok = out.empty() || (ReadFile(h, out.data(), DWORD(out.size()), &got, nullptr) && got == out.size());
    }
    CloseHandle(h);
    return ok;
}

// Where the root's own <ArePluginsOn> element is in `x`: [at, end) the element, value its text.
// Returns false when the text does not read as one B2STableSettings document (UTF-16, a second
// root-level ArePluginsOn, unbalanced tags...). `close` is where </B2STableSettings> starts.
struct Found { size_t at = std::string::npos, end = 0, close = std::string::npos; std::string value; };
inline bool scan(const std::string& x, Found& f) {
    f = Found();
    if (x.size() >= 2 && (uint8_t(x[0]) == 0xFF || uint8_t(x[0]) == 0xFE)) return false;   // UTF-16: not ours to edit
    int depth = 0;
    bool root_seen = false;
    size_t i = 0;
    while ((i = x.find('<', i)) != std::string::npos) {
        if (x.compare(i, 4, "<!--") == 0) {
            const size_t e = x.find("-->", i + 4);
            if (e == std::string::npos) return false;
            i = e + 3;
            continue;
        }
        if (x.compare(i, 2, "<?") == 0 || x.compare(i, 2, "<!") == 0) {
            const size_t e = x.find('>', i);
            if (e == std::string::npos) return false;
            i = e + 1;
            continue;
        }
        const size_t e = x.find('>', i);
        if (e == std::string::npos) return false;
        const bool closing = x[i + 1] == '/', empty = x[e - 1] == '/';
        size_t a = i + (closing ? 2 : 1), b = a;
        while (b < e && !isspace(uint8_t(x[b])) && x[b] != '/' && x[b] != '>') b++;
        const std::string name = x.substr(a, b - a);
        if (closing) {
            if (--depth < 0) return false;
            if (depth == 0) {
                if (name != "B2STableSettings") return false;
                f.close = i;
            }
        } else {
            if (depth == 0) {
                if (root_seen || name != "B2STableSettings") return false;
                root_seen = true;
            } else if (depth == 1 && name == "ArePluginsOn") {
                if (f.at != std::string::npos) return false;
                f.at = i;
                if (empty) {
                    f.end = e + 1;
                } else {
                    const size_t c = x.find("</ArePluginsOn>", e + 1);
                    if (c == std::string::npos || x.find('<', e + 1) != c) return false;
                    f.value = x.substr(e + 1, c - e - 1);
                    f.end = c + 15;
                    i = f.end;
                    continue;
                }
            }
            if (!empty) depth++;
        }
        i = e + 1;
    }
    return root_seen && depth == 0 && f.close != std::string::npos;
}

inline std::string trim(std::string s) {
    while (!s.empty() && isspace(uint8_t(s.back()))) s.pop_back();
    size_t k = 0;
    while (k < s.size() && isspace(uint8_t(s[k]))) k++;
    return s.substr(k);
}

// 1 or 0 as the folder's B2STableSettings.xml says; -1 when it cannot be read or does not say
inline int plugins_on(const std::wstring& dir) {
    std::string x;
    Found f;
    if (!read_file(settings_file(dir), x) || !scan(x, f) || f.at == std::string::npos) return -1;
    const std::string v = trim(f.value);
    return v == "1" ? 1 : v == "0" ? 0 : -1;
}

// Sets the folder's <ArePluginsOn> (makes the file when there is none and `on` is false: no
// file means plugins on), everything else in it kept. True when the file says `on` afterwards.
inline bool set_plugins(const std::wstring& dir, bool on) {
    const std::wstring path = settings_file(dir);
    const char* want = on ? "1" : "0";
    std::string x;
    if (!read_file(path, x)) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;   // there, but unreadable
        if (on) return true;
        x = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n<B2STableSettings>\r\n</B2STableSettings>\r\n";
    }
    Found f;
    if (!scan(x, f)) return false;   // never break the person's file
    if (f.at != std::string::npos && trim(f.value) == want) return true;
    const std::string el = std::string("<ArePluginsOn>") + want + "</ArePluginsOn>";
    if (f.at != std::string::npos) x.replace(f.at, f.end - f.at, el);
    else x.insert(f.close, "  " + el + "\r\n");
    const std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, x.data(), DWORD(x.size()), &put, nullptr) && put == x.size();
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return plugins_on(dir) == (on ? 1 : 0);   // what the file says now, not what was asked
}

}  // namespace unspike::b2s
