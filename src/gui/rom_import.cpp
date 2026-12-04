// rom_import.cpp - see rom_import.h
#include "rom_import.h"

#include <windows.h>
#include <bcrypt.h>

#include <thread>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace unspike::rom {
namespace {

std::wstring lower(std::wstring s) {
    for (auto& c : s) c = towlower(c);
    return s;
}
std::wstring ext_of(const std::wstring& p) {
    const size_t d = p.find_last_of(L"./\\");
    return d != std::wstring::npos && p[d] == L'.' ? lower(p.substr(d)) : L"";
}
std::wstring dir_of(const std::wstring& p) { return p.substr(0, p.find_last_of(L"\\/")); }
std::wstring name_of(const std::wstring& p) { return p.substr(p.find_last_of(L"\\/") + 1); }
bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

// tar.exe prints in UTF-8 or in the ANSI code page, depending on the build
std::wstring from_tool(const std::string& s) {
    if (s.empty()) return {};
    for (UINT cp : {UINT(CP_UTF8), UINT(CP_ACP)}) {
        const DWORD fl = cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
        const int n = MultiByteToWideChar(cp, fl, s.data(), int(s.size()), nullptr, 0);
        if (n <= 0) continue;
        std::wstring w(n, L'\0');
        MultiByteToWideChar(cp, fl, s.data(), int(s.size()), w.data(), n);
        return w;
    }
    return {};
}
std::wstring trim(std::wstring s) {
    const size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return {};
    return s.substr(a, s.find_last_not_of(L" \t\r\n") - a + 1);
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
std::wstring gb(unsigned long long b) {
    wchar_t s[32];
    swprintf(s, 32, L"%.2f GB", b / 1e9);
    return s;
}

class Md5 {
public:
    Md5() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_MD5_ALGORITHM, nullptr, 0) == 0)
            BCryptCreateHash(alg_, &h_, nullptr, 0, nullptr, 0, 0);
    }
    ~Md5() {
        if (h_) BCryptDestroyHash(h_);
        if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
    }
    bool ok() const { return h_ != nullptr; }
    void add(const void* p, DWORD n) { BCryptHashData(h_, PUCHAR(p), n, 0); }
    std::wstring hex() {
        unsigned char d[16];
        if (BCryptFinishHash(h_, d, 16, 0) != 0) return {};
        wchar_t s[33];
        for (int i = 0; i < 16; i++) swprintf(s + 2 * i, 3, L"%02x", d[i]);
        return s;
    }

private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE h_ = nullptr;
};

// tar.exe as a child: stdout to a pipe we read, stderr collected on a thread,
// inside a job that kills it if we go (or cancel)
struct Tar {
    HANDLE job = nullptr, proc = nullptr, out = nullptr;
    std::thread err_thread;
    std::string err;

    bool start(const std::vector<std::wstring>& args, std::wstring& why) {
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        const std::wstring exe = std::wstring(sys) + L"\\tar.exe";
        if (!exists(exe)) {
            why = L"Windows' tar.exe was not found (" + exe + L"): it comes with Windows 10 1803 and later. "
                  L"Extract the archive yourself and choose the .raw image instead.";
            return false;
        }
        std::wstring cmd;
        append_arg(cmd, exe);
        for (auto& a : args) append_arg(cmd, a);
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        HANDLE ow, er, ew;
        if (!CreatePipe(&out, &ow, &sa, 1 << 20)) { why = L"Cannot create a pipe."; return false; }
        if (!CreatePipe(&er, &ew, &sa, 1 << 16)) { CloseHandle(out); CloseHandle(ow); out = nullptr; why = L"Cannot create a pipe."; return false; }
        SetHandleInformation(out, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(er, HANDLE_FLAG_INHERIT, 0);
        HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        STARTUPINFOW si{sizeof si};
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = nul;
        si.hStdOutput = ow;
        si.hStdError = ew;
        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                       nullptr, nullptr, &si, &pi);
        CloseHandle(ow);
        CloseHandle(ew);
        CloseHandle(nul);
        if (!ok) {
            CloseHandle(out);
            CloseHandle(er);
            out = nullptr;
            why = L"Cannot start tar.exe (error " + std::to_wstring(GetLastError()) + L").";
            return false;
        }
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
        AssignProcessToJobObject(job, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        proc = pi.hProcess;
        err_thread = std::thread([this, er] {
            char b[4096];
            DWORD n;
            while (ReadFile(er, b, sizeof b, &n, nullptr) && n)
                if (err.size() < 16384) err.append(b, n);
            CloseHandle(er);
        });
        return true;
    }
    // waits for the end; the exit code
    DWORD finish() {
        if (out) { CloseHandle(out); out = nullptr; }
        DWORD code = 1;
        if (proc) {
            WaitForSingleObject(proc, INFINITE);
            GetExitCodeProcess(proc, &code);
        }
        if (err_thread.joinable()) err_thread.join();
        return code;
    }
    void kill() {
        if (job) TerminateJobObject(job, 1);
    }
    ~Tar() {
        kill();
        finish();
        if (proc) CloseHandle(proc);
        if (job) CloseHandle(job);
    }
    std::wstring error_text() const {
        std::wstring e = trim(from_tool(err));
        if (e.size() > 600) e = e.substr(0, 600) + L"...";
        return e;
    }
};

struct Member {
    std::wstring name;
    unsigned long long size = 0;
    bool dir = false;
};

// `tar -tvf`: "-rw-rw-rw-  0 0      0 15494807552 Jan 01  2024 name": the name
// is what follows the 8th field (the date is 3 fields)
bool list_archive(const std::wstring& zip, std::vector<Member>& out, const std::atomic<bool>& cancel, std::wstring& err) {
    Tar t;
    if (!t.start({L"-tvf", zip}, err)) return false;
    std::string all;
    char b[16384];
    DWORD n;
    while (ReadFile(t.out, b, sizeof b, &n, nullptr) && n) {
        if (cancel) { t.kill(); err = L"Cancelled."; return false; }
        all.append(b, n);
    }
    if (t.finish() != 0) {
        err = L"tar.exe could not read this archive.";
        if (auto e = t.error_text(); !e.empty()) err += L"\n" + e;
        return false;
    }
    const std::wstring text = from_tool(all);
    size_t i = 0;
    while (i < text.size()) {
        size_t e = text.find(L'\n', i);
        if (e == std::wstring::npos) e = text.size();
        std::wstring line = text.substr(i, e - i);
        i = e + 1;
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        size_t p = 0;
        std::vector<std::wstring> f;
        while (f.size() < 8) {
            const size_t a = line.find_first_not_of(L" \t", p);
            if (a == std::wstring::npos) break;
            const size_t z = line.find_first_of(L" \t", a);
            f.push_back(line.substr(a, z == std::wstring::npos ? std::wstring::npos : z - a));
            p = z == std::wstring::npos ? line.size() : z;
        }
        if (f.size() < 8) continue;
        const size_t a = line.find_first_not_of(L" \t", p);
        if (a == std::wstring::npos) continue;
        Member m;
        m.name = line.substr(a);
        m.size = _wcstoui64(f[4].c_str(), nullptr, 10);
        m.dir = f[0][0] == L'd' || (!m.name.empty() && m.name.back() == L'/');
        out.push_back(m);
    }
    if (out.empty()) {
        err = L"The archive is empty, or tar.exe printed a list it does not understand.";
        return false;
    }
    return true;
}

// streams `src` (a pipe or a file) into `dst_part` and hashes it; `total` is the size expected
bool stream(HANDLE src, HANDLE dst, unsigned long long total, Phase ph, const std::atomic<bool>& cancel,
            const Report& report, Md5& md5, unsigned long long& done, std::wstring& err) {
    const DWORD BLOCK = 8u << 20;
    std::vector<unsigned char> buf(BLOCK);
    DWORD fill = 0;
    auto flush = [&]() -> bool {
        if (!fill) return true;
        if (dst) {
            DWORD w = 0;
            if (!WriteFile(dst, buf.data(), fill, &w, nullptr) || w != fill) {
                err = L"Writing the image failed (error " + std::to_wstring(GetLastError()) + L"): is the disk full?";
                return false;
            }
        }
        md5.add(buf.data(), fill);
        done += fill;
        fill = 0;
        report(ph, done, total, L"");
        return true;
    };
    for (;;) {
        if (cancel) { err = L"Cancelled."; return false; }
        DWORD n = 0;
        if (!ReadFile(src, buf.data() + fill, BLOCK - fill, &n, nullptr) || n == 0) break;
        fill += n;
        if (done + fill > total) {
            err = L"The image is larger than the card (" + gb(total) + L"): this is not the right file.";
            return false;
        }
        if (fill == BLOCK && !flush()) return false;
    }
    return flush();
}

}  // namespace

bool import_card(const std::wstring& source, const std::wstring& roms_dir, const Card& card,
                 const std::atomic<bool>& cancel, const Report& report, std::wstring& dst, std::wstring& err) {
    const std::wstring ext = ext_of(source);
    const bool zip = ext == L".zip";
    const bool hash_only = !zip && _wcsicmp(dir_of(source).c_str(), roms_dir.c_str()) == 0;  // already in roms\: check it
    std::wstring member;

    if (zip) {
        report(Phase::Archive, 0, 0, name_of(source));
        std::vector<Member> ms;
        if (!list_archive(source, ms, cancel, err)) return false;
        const Member* pick = nullptr;
        for (auto& m : ms)  // the card's size, its usual name first
            if (!m.dir && m.size == card.size && (!pick || _wcsicmp(name_of(m.name).c_str(), card.file.c_str()) == 0)) pick = &m;
        if (!pick) {
            err = L"This archive does not hold the card image " + card.file + L" (" + gb(card.size) + L"). It holds:";
            int k = 0;
            for (auto& m : ms)
                if (!m.dir && k++ < 6) err += L"\n  " + m.name + L" (" + gb(m.size) + L")";
            return false;
        }
        member = pick->name;
        report(Phase::Archive, 1, 1, member);
    } else {
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &fa)) {
            err = L"Cannot read " + source + L".";
            return false;
        }
        const unsigned long long sz = (unsigned long long)(fa.nFileSizeHigh) << 32 | fa.nFileSizeLow;
        if (sz != card.size) {
            err = L"This file is " + gb(sz) + L"; the card image " + card.file + L" is " + gb(card.size) +
                  L" (" + std::to_wstring(card.size) + L" bytes). Choose the downloaded .zip, or the image it holds.";
            return false;
        }
    }

    // the space: the whole image, plus a little
    std::wstring part, tmp_dir;
    HANDLE out = nullptr;
    if (!hash_only) {
        report(Phase::Space, 0, 0, L"");
        CreateDirectoryW(roms_dir.c_str(), nullptr);
        ULARGE_INTEGER avail{};
        if (GetDiskFreeSpaceExW(roms_dir.c_str(), &avail, nullptr, nullptr) && avail.QuadPart < card.size + (256ull << 20)) {
            err = L"Not enough free space for the image: it needs " + gb(card.size) + L", the disk of " + roms_dir +
                  L" has " + gb(avail.QuadPart) + L" free.";
            return false;
        }
        // roms\.import\: a folder, which the roms scan skips, so a half-written image is never hashed
        tmp_dir = roms_dir + L"\\.import";
        CreateDirectoryW(tmp_dir.c_str(), nullptr);
        SetFileAttributesW(tmp_dir.c_str(), FILE_ATTRIBUTE_HIDDEN);
        part = tmp_dir + L"\\" + card.file + L".part";
        out = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (out == INVALID_HANDLE_VALUE) {
            err = L"Cannot write " + part + L" (error " + std::to_wstring(GetLastError()) + L").";
            RemoveDirectoryW(tmp_dir.c_str());
            return false;
        }
        LARGE_INTEGER full;  // the whole size at once: fails now if the disk cannot take it, and less fragmented
        full.QuadPart = LONGLONG(card.size);
        if (SetFilePointerEx(out, full, nullptr, FILE_BEGIN) && SetEndOfFile(out)) {
            full.QuadPart = 0;
            SetFilePointerEx(out, full, nullptr, FILE_BEGIN);
        }
        report(Phase::Space, 1, 1, L"");
    }
    auto drop = [&] {
        if (out && out != INVALID_HANDLE_VALUE) CloseHandle(out);
        out = nullptr;
        if (!part.empty()) DeleteFileW(part.c_str());
        if (!tmp_dir.empty()) RemoveDirectoryW(tmp_dir.c_str());
    };

    Md5 md5;
    if (!md5.ok()) { drop(); err = L"MD5 is not available (BCrypt)."; return false; }
    unsigned long long done = 0;
    if (zip) {
        Tar t;
        if (!t.start({L"-xOf", source, member}, err)) { drop(); return false; }
        report(Phase::Extract, 0, card.size, member);
        const bool ok = stream(t.out, out, card.size, Phase::Extract, cancel, report, md5, done, err);
        if (!ok) t.kill();
        const DWORD code = t.finish();
        if (ok && (code != 0 || done != card.size)) {
            err = L"tar.exe stopped after " + gb(done) + L" of " + gb(card.size) + L".";
            const std::wstring e = t.error_text();
            if (!e.empty()) err += L"\n" + e;
            if (lower(e).find(L"compression") != std::wstring::npos || lower(e).find(L"unsupported") != std::wstring::npos)
                err += L"\nThis archive uses a compression tar.exe does not read (Deflate64?): extract it with 7-Zip or "
                       L"Explorer, then choose the .raw image it holds.";
            drop();
            return false;
        }
        if (!ok) { drop(); return false; }
    } else {
        HANDLE in = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (in == INVALID_HANDLE_VALUE) { drop(); err = L"Cannot read " + source + L"."; return false; }
        const Phase ph = hash_only ? Phase::Verify : Phase::Copy;
        report(ph, 0, card.size, name_of(source));
        const bool ok = stream(in, hash_only ? nullptr : out, card.size, ph, cancel, report, md5, done, err);
        CloseHandle(in);
        if (!ok || done != card.size) {
            if (ok) err = L"The file ended after " + gb(done) + L".";
            drop();
            return false;
        }
    }

    report(Phase::Verify, 0, 0, L"");
    const std::wstring sum = md5.hex();
    if (sum != card.md5) {
        err = L"The image is the card's size but not the card: its MD5 is " + sum + L", " + card.file + L" has " +
              card.md5 + L". A different version, or a damaged download.";
        drop();
        return false;
    }
    if (hash_only) {
        dst = source;
    } else {
        CloseHandle(out);
        out = nullptr;
        // the card's usual name; never over a different file of that name
        dst = roms_dir + L"\\" + card.file;
        for (int k = 2; exists(dst); k++) {
            const size_t dot = card.file.find_last_of(L'.');
            const std::wstring stem = dot == std::wstring::npos ? card.file : card.file.substr(0, dot);
            const std::wstring e = dot == std::wstring::npos ? L"" : card.file.substr(dot);
            dst = roms_dir + L"\\" + stem + L" (" + std::to_wstring(k) + L")" + e;
        }
        if (!MoveFileExW(part.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH)) {
            err = L"Cannot move the image to " + dst + L" (error " + std::to_wstring(GetLastError()) + L").";
            drop();
            return false;
        }
        RemoveDirectoryW(tmp_dir.c_str());
    }
    report(Phase::Verify, 1, 1, sum);
    report(Phase::Done, 1, 1, dst);
    return true;
}

}  // namespace unspike::rom
