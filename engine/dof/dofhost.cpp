// dofhost.cpp - unspike-dof.exe, UnSpike's DOF host (DirectOutput Framework: a
// cabinet's toys, contactors and light strips).
//
// unspike-vpx.dll starts it for a prepared table when Config > DOF is on, so the
// cabinet hears the machine's coils, lamps and switches. Under VPinMAME it hears
// them through B2S.Server's DOF plugin, but B2S.Server passes on only the
// script's own E events from any other controller. It runs in a process of its
// own, as spike2-vpx's _LibDofProcess does (padcontroller.py, MIT, (c) D.
// Vanderburgh, A. J. Bergh): one owner for the cabinet's devices, and none of
// Visual Pinball's own DOF plugin in the same process.
//
//   unspike-dof.exe --backend libdof --dll <dof64.dll> [--base <dir>] --table <vpx> --rom <name>
//   unspike-dof.exe --backend legacy --table <vpx> --rom <name>
//
//   libdof  VPX 10.9's plugins\dof\dof64.dll (vpinball/libdof), called through its
//           C++ exports. The base is the folder that holds directoutputconfig\.
//   legacy  DirectOutput's COM object (DirectOutput.ComObject), as B2S.Server
//           hosts it: Init("B2SServer", table, rom).
//
// stdout: "UP" once DOF is up, or "ERR <why>" and exit 1; later, "ERR <why>"
// once for each event that fails. stdin: one "<kind> <number> <value>" line per
// event (kind S, L, W or E), until "END" or the end of the pipe. Then DOF's
// Finish releases the outputs.
#include <windows.h>
#include <oleauto.h>
#include <io.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <utility>

namespace {

std::string ansi(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_ACP, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_ACP, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::string utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

struct Backend {
    virtual ~Backend() = default;
    virtual std::string init(const std::wstring& table, const std::wstring& rom) = 0;   // "" when up
    virtual std::string send(char kind, int number, int value) = 0;                      // "" when sent
    virtual void finish() = 0;
};

// ---- VPX 10.9's libdof (dof64.dll). The MSVC names are spike2-vpx's (padcontroller.py
// _LIBDOF_PY), as dof64.dll exports them; a member function takes `this` first.
class LibDof : public Backend {
    using GetInstance = void* (*)();
    using SetBasePath = void (*)(void*, const char*);
    using Ctor = void* (*)(void*);
    using Dtor = void (*)(void*);
    using Init = void (*)(void*, const char*, const char*);
    using Receive = void (*)(void*, char, int, int);
    using Finish = void (*)(void*);

    std::wstring dll_, base_;
    HMODULE lib_ = nullptr;
    Dtor dtor_ = nullptr;
    Receive recv_ = nullptr;
    Finish finish_ = nullptr;
    alignas(16) unsigned char obj_[65536] = {};   // a DOF::DOF: spike2-vpx gives it 64 bytes, this is room to spare
    bool built_ = false;

public:
    LibDof(std::wstring dll, std::wstring base) : dll_(std::move(dll)), base_(std::move(base)) {}
    std::string init(const std::wstring& table, const std::wstring& rom) override {
        const std::wstring dir = dll_.substr(0, dll_.find_last_of(L"\\/"));
        SetDllDirectoryW(dir.c_str());   // hidapi64.dll, libusb64-1.0.dll... beside it
        lib_ = LoadLibraryW(dll_.c_str());
        if (!lib_) return "cannot load " + utf8(dll_) + " (error " + std::to_string(GetLastError()) + ")";
        auto get = [&](const char* name) { return GetProcAddress(lib_, name); };
        auto inst = reinterpret_cast<GetInstance>(get("?GetInstance@Config@DOF@@SAPEAV12@XZ"));
        auto base = reinterpret_cast<SetBasePath>(get("?SetBasePath@Config@DOF@@QEAAXPEBD@Z"));
        auto ctor = reinterpret_cast<Ctor>(get("??0DOF@0@QEAA@XZ"));
        dtor_ = reinterpret_cast<Dtor>(get("??1DOF@0@QEAA@XZ"));
        auto init = reinterpret_cast<Init>(get("?Init@DOF@1@QEAAXPEBD0@Z"));
        recv_ = reinterpret_cast<Receive>(get("?DataReceive@DOF@1@QEAAXDHH@Z"));
        finish_ = reinterpret_cast<Finish>(get("?Finish@DOF@1@QEAAXXZ"));
        if (!inst || !base || !ctor || !dtor_ || !init || !recv_ || !finish_)
            return utf8(dll_) + " is not a libdof this host knows (an export is missing)";
        if (!base_.empty()) base(inst(), ansi(base_).c_str());
        ctor(obj_);
        built_ = true;
        init(obj_, ansi(table).c_str(), ansi(rom).c_str());
        return {};
    }
    std::string send(char kind, int number, int value) override {
        recv_(obj_, kind, number, value);
        return {};
    }
    void finish() override {
        if (!built_) return;
        finish_(obj_);
        dtor_(obj_);
        built_ = false;
    }
};

// ---- DirectOutput's COM object (legacy DOF, as B2S.Server loads it)
class Legacy : public Backend {
    IDispatch* dof_ = nullptr;
    DISPID init_ = 0, update_ = 0, finish_ = 0;

    HRESULT call(DISPID id, VARIANT* args, UINT n, std::string* why) {
        DISPPARAMS dp{args, nullptr, n, 0};
        EXCEPINFO ei{};
        VARIANT res;
        VariantInit(&res);
        const HRESULT hr = dof_->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &dp, &res, &ei, nullptr);
        VariantClear(&res);
        if (FAILED(hr) && why) {
            char b[64];
            snprintf(b, sizeof b, "0x%08lx", static_cast<unsigned long>(hr == DISP_E_EXCEPTION && ei.scode ? ei.scode : hr));
            *why = b;
            if (ei.bstrDescription) *why += std::string(" ") + utf8(ei.bstrDescription);
        }
        SysFreeString(ei.bstrSource);
        SysFreeString(ei.bstrDescription);
        SysFreeString(ei.bstrHelpFile);
        return hr;
    }

public:
    std::string init(const std::wstring& table, const std::wstring& rom) override {
        CLSID clsid;
        if (FAILED(CLSIDFromProgID(L"DirectOutput.ComObject", &clsid)))
            return "DirectOutput is not registered for COM (DirectOutput.ComObject): install DOF, or register it";
        const HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_ALL, IID_IDispatch, reinterpret_cast<void**>(&dof_));
        if (FAILED(hr)) {
            char b[96];
            snprintf(b, sizeof b, "DirectOutput.ComObject could not be created (0x%08lx)", static_cast<unsigned long>(hr));
            return b;
        }
        const wchar_t* names[] = {L"Init", L"UpdateTableElement", L"Finish"};
        DISPID* ids[] = {&init_, &update_, &finish_};
        for (int k = 0; k < 3; k++) {
            LPOLESTR n = const_cast<LPOLESTR>(names[k]);
            if (FAILED(dof_->GetIDsOfNames(IID_NULL, &n, 1, LOCALE_USER_DEFAULT, ids[k])))
                return "DirectOutput.ComObject has no " + utf8(names[k]);
        }
        VARIANT a[3];   // in reverse: GameName, TableFilename, HostingApplicationName
        a[0].vt = a[1].vt = a[2].vt = VT_BSTR;
        a[0].bstrVal = SysAllocString(rom.c_str());
        a[1].bstrVal = SysAllocString(table.c_str());
        a[2].bstrVal = SysAllocString(L"B2SServer");
        std::string why;
        const HRESULT r = call(init_, a, 3, &why);
        for (auto& v : a) VariantClear(&v);
        if (FAILED(r)) {
            call(finish_, nullptr, 0, nullptr);
            dof_->Release();
            dof_ = nullptr;
            return "DirectOutput's Init failed: " + why;
        }
        return {};
    }
    std::string send(char kind, int number, int value) override {
        VARIANT a[3];   // in reverse: Value, Number, TableElementTypeChar
        a[0].vt = VT_I4;
        a[0].lVal = value;
        a[1].vt = VT_I4;
        a[1].lVal = number;
        a[2].vt = VT_BSTR;
        const wchar_t k[2] = {wchar_t(kind), 0};
        a[2].bstrVal = SysAllocString(k);
        std::string why;
        const HRESULT r = call(update_, a, 3, &why);
        VariantClear(&a[2]);
        return FAILED(r) ? why : std::string();
    }
    void finish() override {
        if (!dof_) return;
        call(finish_, nullptr, 0, nullptr);
        dof_->Release();
        dof_ = nullptr;
    }
};

}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring backend, dll, base, table, rom;
    for (int k = 1; k + 1 < argc; k += 2) {
        const std::wstring a = argv[k], v = argv[k + 1];
        if (a == L"--backend") backend = v;
        else if (a == L"--dll") dll = v;
        else if (a == L"--base") base = v;
        else if (a == L"--table") table = v;
        else if (a == L"--rom") rom = v;
    }
    // DOF's own output must not reach the pipe the controller reads
    const int out = _dup(_fileno(stdout));
    FILE* reply = _fdopen(out, "w");
    freopen("NUL", "w", stdout);
    if (!reply) return 1;
    auto answer = [&](const std::string& l) {
        std::string s = l;
        for (char& c : s)
            if (c == '\r' || c == '\n') c = ' ';
        fprintf(reply, "%s\n", s.c_str());
        fflush(reply);
    };

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Backend* dof = nullptr;
    if (backend == L"libdof") {
        if (dll.empty()) { answer("ERR no --dll for libdof"); return 1; }
        dof = new LibDof(dll, base);
    } else if (backend == L"legacy") {
        dof = new Legacy();
    } else {
        answer("ERR unknown backend " + utf8(backend));
        return 1;
    }
    const std::string why = dof->init(table, rom);
    if (!why.empty()) {
        dof->finish();
        answer("ERR " + why);
        return 1;
    }
    answer("UP");

    std::set<std::pair<char, int>> failed;   // each failing event said once
    char line[256];
    while (fgets(line, sizeof line, stdin)) {
        if (strncmp(line, "END", 3) == 0) break;
        char kind = 0;
        int number = 0, value = 0;
        if (sscanf(line, " %c %d %d", &kind, &number, &value) != 3) continue;
        const std::string e = dof->send(kind, number, value);
        if (!e.empty() && failed.insert({kind, number}).second) answer("ERR " + std::string(1, kind) + std::to_string(number) + ": " + e);
    }
    dof->finish();
    delete dof;
    CoUninitialize();
    return 0;
}
