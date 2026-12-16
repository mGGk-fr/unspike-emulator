// register-vpx.exe - register, update or uninstall unspike-vpx.dll
// (UnSpike.Controller) for the current Windows user (HKCU\Software\Classes).
// Runs elevated (requireAdministrator in register_vpx.manifest).
//
//   register-vpx.exe              TaskDialog: install / update / reinstall / uninstall
//   register-vpx.exe /install     register the local DLL (silent)
//   register-vpx.exe /uninstall   unregister (silent); /u is an alias
//   register-vpx.exe /status      show registration state
//
// The launcher's "Prepare table" registers it too (without elevation); run this
// after moving or copying the UnSpike folder, or when a table cannot find
// UnSpike.Controller.
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <cstdint>
#include <string>

#include "version.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

namespace {

// Same CLSID / ProgID as engine/vpx/controller.cpp
constexpr wchar_t kClsid[] = L"{6F3B2A1E-8C4D-4E7A-9B15-2D7E0C9A4F61}";
constexpr wchar_t kProgId[] = L"UnSpike.Controller";
constexpr wchar_t kTitle[] = L"UnSpike Visual Pinball connector";

enum class Mode { Interactive, Install, Uninstall, Status };

enum class RegState {
    MissingLocal,   // unspike-vpx.dll not beside this exe
    NotRegistered,  // no HKCU keys
    Broken,         // keys present, registered file gone
    Current,        // same path, same version
    Outdated,       // older version and/or other path
};

struct Snapshot {
    RegState state = RegState::MissingLocal;
    std::wstring local_dll;
    std::wstring local_ver;
    std::wstring registered_dll;
    std::wstring registered_ver;
    bool path_differs = false;
    bool version_older = false;
};

using DllRegFn = HRESULT(__stdcall*)();

std::wstring exe_dir() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    std::wstring s(path, n);
    const size_t slash = s.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : s.substr(0, slash + 1);
}

bool file_exists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring normalize_path(const std::wstring& path) {
    wchar_t full[MAX_PATH];
    const DWORD n = GetFullPathNameW(path.c_str(), MAX_PATH, full, nullptr);
    if (n == 0 || n >= MAX_PATH) return path;
    return full;
}

bool paths_equal(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(normalize_path(a).c_str(), -1, normalize_path(b).c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::wstring pe_version(const std::wstring& path) {
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (!size) return L"(unknown)";
    std::string buf(size, '\0');
    if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data())) return L"(unknown)";
    // Prefer ProductVersion "0.1.0" when present
    struct LANGANDCODEPAGE {
        WORD lang;
        WORD cp;
    };
    LANGANDCODEPAGE* trans = nullptr;
    UINT tlen = 0;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&trans), &tlen) && trans &&
        tlen >= sizeof(LANGANDCODEPAGE)) {
        wchar_t key[64];
        swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\ProductVersion", trans[0].lang, trans[0].cp);
        wchar_t* str = nullptr;
        UINT slen = 0;
        if (VerQueryValueW(buf.data(), key, reinterpret_cast<void**>(&str), &slen) && str && slen > 1) return str;
    }
    void* p = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", &p, &len) || !p || len < sizeof(VS_FIXEDFILEINFO)) return L"(unknown)";
    const auto* fi = static_cast<const VS_FIXEDFILEINFO*>(p);
    wchar_t out[64];
    if (LOWORD(fi->dwFileVersionLS) == 0) {
        swprintf_s(out, L"%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS),
                   HIWORD(fi->dwFileVersionLS));
    } else {
        swprintf_s(out, L"%u.%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS),
                   HIWORD(fi->dwFileVersionLS), LOWORD(fi->dwFileVersionLS));
    }
    return out;
}

uint64_t pe_version_quad(const std::wstring& path) {
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (!size) return 0;
    std::string buf(size, '\0');
    if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data())) return 0;
    void* p = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", &p, &len) || !p || len < sizeof(VS_FIXEDFILEINFO)) return 0;
    const auto* fi = static_cast<const VS_FIXEDFILEINFO*>(p);
    return (uint64_t(fi->dwFileVersionMS) << 32) | fi->dwFileVersionLS;
}

std::wstring reg_read_default(const std::wstring& subkey) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return {};
    wchar_t buf[MAX_PATH];
    DWORD type = 0, bytes = sizeof(buf);
    const LONG st = RegQueryValueExW(key, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(buf), &bytes);
    RegCloseKey(key);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t)) return {};
    const size_t chars = bytes / sizeof(wchar_t);
    // bytes includes the null when present
    return std::wstring(buf, chars && buf[chars - 1] == 0 ? chars - 1 : chars);
}

std::wstring registered_inproc() {
    return reg_read_default(std::wstring(L"Software\\Classes\\CLSID\\") + kClsid + L"\\InprocServer32");
}

void cleanup_registry() {
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\CLSID\\") + kClsid).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\") + kProgId).c_str());
}

bool call_dll_export(const std::wstring& dll_path, const char* name, std::wstring* err) {
    HMODULE mod = LoadLibraryW(dll_path.c_str());
    if (!mod) {
        if (err) *err = L"Could not load \"" + dll_path + L"\".";
        return false;
    }
    auto fn = reinterpret_cast<DllRegFn>(GetProcAddress(mod, name));
    HRESULT hr = E_FAIL;
    if (fn) hr = fn();
    FreeLibrary(mod);
    if (!fn) {
        if (err) {
            *err = L"\"";
            *err += dll_path;
            *err += L"\" is missing ";
            while (*name) err->push_back(static_cast<wchar_t>(*name++));
            err->push_back(L'.');
        }
        return false;
    }
    if (FAILED(hr)) {
        if (err) *err = L"Dll call failed.";
        return false;
    }
    return true;
}

bool do_install(const std::wstring& local_dll, std::wstring* err) {
    return call_dll_export(local_dll, "DllRegisterServer", err);
}

bool do_uninstall(const Snapshot& snap, std::wstring* err) {
    // Prefer the registered DLL's own unregister; fall back to wiping HKCU keys.
    if (!snap.registered_dll.empty() && file_exists(snap.registered_dll)) {
        if (call_dll_export(snap.registered_dll, "DllUnregisterServer", err)) return true;
    }
    if (file_exists(snap.local_dll)) {
        std::wstring ignore;
        if (call_dll_export(snap.local_dll, "DllUnregisterServer", &ignore)) return true;
    }
    cleanup_registry();
    if (err) err->clear();
    return true;
}

Snapshot inspect() {
    Snapshot s;
    s.local_dll = exe_dir() + L"unspike-vpx.dll";
    if (!file_exists(s.local_dll)) {
        s.state = RegState::MissingLocal;
        return s;
    }
    s.local_ver = pe_version(s.local_dll);
    s.registered_dll = registered_inproc();
    if (s.registered_dll.empty()) {
        // ProgID alone would still be "registered" enough for CreateObject to look up CLSID
        const std::wstring prog_clsid =
            reg_read_default(std::wstring(L"Software\\Classes\\") + kProgId + L"\\CLSID");
        if (prog_clsid.empty()) {
            s.state = RegState::NotRegistered;
            return s;
        }
        s.state = RegState::Broken;
        return s;
    }
    if (!file_exists(s.registered_dll)) {
        s.state = RegState::Broken;
        return s;
    }
    s.registered_ver = pe_version(s.registered_dll);
    s.path_differs = !paths_equal(s.local_dll, s.registered_dll);
    const uint64_t local_q = pe_version_quad(s.local_dll);
    const uint64_t reg_q = pe_version_quad(s.registered_dll);
    s.version_older = (local_q != 0 && reg_q != 0 && reg_q < local_q);
    if (s.path_differs || s.version_older) {
        s.state = RegState::Outdated;
    } else {
        s.state = RegState::Current;
    }
    return s;
}

std::wstring status_text(const Snapshot& s) {
    std::wstring t = L"Local DLL:\n  " + s.local_dll + L"\n  version " + s.local_ver + L"\n\n";
    switch (s.state) {
        case RegState::MissingLocal:
            return L"unspike-vpx.dll is not beside this program:\n  " + s.local_dll;
        case RegState::NotRegistered:
            t += L"UnSpike.Controller is not registered for this Windows user.";
            return t;
        case RegState::Broken:
            t += L"UnSpike.Controller is registered, but the DLL is missing";
            if (!s.registered_dll.empty()) t += L":\n  " + s.registered_dll;
            else t += L".";
            return t;
        case RegState::Current:
            t += L"Registered:\n  " + s.registered_dll + L"\n  version " + s.registered_ver +
                 L"\n\nRegistration is current.";
            return t;
        case RegState::Outdated:
            t += L"Registered:\n  " + s.registered_dll + L"\n  version " + s.registered_ver + L"\n\n";
            if (s.version_older && s.path_differs)
                t += L"The registered DLL is older, and points at another folder.";
            else if (s.version_older)
                t += L"The registered DLL is older than this one.";
            else
                t += L"A different UnSpike folder is registered.";
            return t;
    }
    return t;
}

void show_error(const std::wstring& msg) {
    MessageBoxW(nullptr, msg.c_str(), kTitle, MB_OK | MB_ICONERROR);
}

void show_info(const std::wstring& msg) {
    MessageBoxW(nullptr, msg.c_str(), kTitle, MB_OK | MB_ICONINFORMATION);
}

enum : int {
    ID_INSTALL = 1001,
    ID_UPDATE = 1002,
    ID_REINSTALL = 1003,
    ID_UNINSTALL = 1004,
};

int interactive(const Snapshot& snap) {
    if (snap.state == RegState::MissingLocal) {
        show_error(status_text(snap));
        return 1;
    }

    TASKDIALOG_BUTTON buttons[4];
    UINT n = 0;
    const wchar_t* main = L"";
    PCWSTR icon = TD_INFORMATION_ICON;

    switch (snap.state) {
        case RegState::NotRegistered:
            main = L"UnSpike.Controller is not registered.";
            buttons[n++] = {ID_INSTALL, L"Install"};
            icon = TD_INFORMATION_ICON;
            break;
        case RegState::Broken:
            main = L"UnSpike.Controller registration is broken.";
            buttons[n++] = {ID_INSTALL, L"Install"};
            buttons[n++] = {ID_UNINSTALL, L"Remove leftover registration"};
            icon = TD_WARNING_ICON;
            break;
        case RegState::Current:
            main = L"UnSpike.Controller is registered and up to date.";
            buttons[n++] = {ID_REINSTALL, L"Reinstall"};
            buttons[n++] = {ID_UNINSTALL, L"Uninstall"};
            icon = TD_INFORMATION_ICON;
            break;
        case RegState::Outdated:
            main = L"UnSpike.Controller is registered, but not current.";
            buttons[n++] = {ID_UPDATE, L"Update"};
            buttons[n++] = {ID_REINSTALL, L"Reinstall"};
            buttons[n++] = {ID_UNINSTALL, L"Uninstall"};
            icon = TD_WARNING_ICON;
            break;
        default:
            break;
    }

    const std::wstring body = status_text(snap);
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.pszWindowTitle = kTitle;
    cfg.pszMainIcon = icon;
    cfg.pszMainInstruction = main;
    cfg.pszContent = body.c_str();
    cfg.cButtons = n;
    cfg.pButtons = buttons;
    cfg.nDefaultButton = buttons[0].nButtonID;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;

    int clicked = 0;
    if (FAILED(TaskDialogIndirect(&cfg, &clicked, nullptr, nullptr))) {
        show_error(L"Could not show the registration dialog.");
        return 1;
    }
    if (clicked == IDCANCEL || clicked == 0) return 0;

    std::wstring err;
    bool ok = false;
    const wchar_t* done = L"";
    switch (clicked) {
        case ID_INSTALL:
        case ID_UPDATE:
        case ID_REINSTALL:
            ok = do_install(snap.local_dll, &err);
            done = (clicked == ID_UPDATE)   ? L"UnSpike.Controller updated."
                   : (clicked == ID_REINSTALL) ? L"UnSpike.Controller reinstalled."
                                               : L"UnSpike.Controller registered.";
            break;
        case ID_UNINSTALL:
            ok = do_uninstall(snap, &err);
            done = L"UnSpike.Controller unregistered.";
            break;
        default:
            return 0;
    }
    if (!ok) {
        show_error(err.empty() ? L"The operation failed." : err);
        return 1;
    }
    // Confirm the registry matches what we expect after install
    if (clicked != ID_UNINSTALL) {
        const std::wstring now = registered_inproc();
        if (now.empty() || !paths_equal(now, snap.local_dll)) {
            show_error(L"Registration ran, but UnSpike.Controller is not pointing at this folder.");
            return 1;
        }
    }
    show_info(done);
    return 0;
}

Mode parse_mode(int argc, wchar_t** argv) {
    if (argc < 2) return Mode::Interactive;
    const std::wstring a = argv[1];
    if (_wcsicmp(a.c_str(), L"/install") == 0 || _wcsicmp(a.c_str(), L"-install") == 0) return Mode::Install;
    if (_wcsicmp(a.c_str(), L"/uninstall") == 0 || _wcsicmp(a.c_str(), L"-uninstall") == 0 ||
        _wcsicmp(a.c_str(), L"/u") == 0 || _wcsicmp(a.c_str(), L"-u") == 0)
        return Mode::Uninstall;
    if (_wcsicmp(a.c_str(), L"/status") == 0 || _wcsicmp(a.c_str(), L"-status") == 0) return Mode::Status;
    return Mode::Interactive;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const Mode mode = argv ? parse_mode(argc, argv) : Mode::Interactive;
    if (argv) LocalFree(argv);

    const Snapshot snap = inspect();

    if (mode == Mode::Interactive) return interactive(snap);

    if (snap.state == RegState::MissingLocal) {
        show_error(status_text(snap));
        return 1;
    }

    if (mode == Mode::Status) {
        show_info(status_text(snap));
        return 0;
    }

    std::wstring err;
    if (mode == Mode::Install) {
        if (!do_install(snap.local_dll, &err)) {
            show_error(err.empty() ? L"Could not register unspike-vpx.dll." : err);
            return 1;
        }
        const std::wstring now = registered_inproc();
        if (now.empty() || !paths_equal(now, snap.local_dll)) {
            show_error(L"Registration ran, but UnSpike.Controller is not in HKCU\\Software\\Classes.");
            return 1;
        }
        return 0;
    }

    // Uninstall
    if (snap.state == RegState::NotRegistered) return 0;
    if (!do_uninstall(snap, &err)) {
        show_error(err.empty() ? L"Could not unregister UnSpike.Controller." : err);
        return 1;
    }
    return 0;
}
