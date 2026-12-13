// vfs.cpp - the guest file system: read-only lower file systems mounted at
// guest paths, a writable upper layer (host directory), synthesised /dev,
// /proc and /sys.
#include <windows.h>

#include <algorithm>
#include <deque>
#include <random>

#include "unspike.h"

namespace unspike {
// ARM open(2) flags
enum : int {
    O_ACCMODE_ = 3, O_CREAT_ = 0100, O_EXCL_ = 0200, O_TRUNC_ = 01000, O_APPEND_ = 02000,
    O_DIRECTORY_ = 040000, O_NOFOLLOW_ = 0100000,
};

struct Vfs::Entry {
    int where = 0;  // 0 none, 1 upper, 2 lower, 3 virtual directory
    bool dir = false;
    s64 size = 0, mtime = 0;
    LNode ln;         // lower entry (where == 2, or the lower one under an upper entry)
    bool has_lower = false;
    int mount = -1;
    std::string rel;  // path inside that mount
};

static u64 hash_path(const std::string& s) {
    u64 h = 1469598103934665603ULL;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ULL;
    return ((h ^ (h >> 31)) & 0x7fffffffULL) | 0x40000000ULL;  // < 2^31: 32-bit readdir/stat fail with EOVERFLOW above
}

static s64 filetime_to_unix(const FILETIME& ft) {
    const u64 t = (u64(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return s64(t / 10000000ULL) - 11644473600LL;
}

std::string path_normalize(const std::string& p) {
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= p.size()) {
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        std::string c = p.substr(i, j - i);
        if (c == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!c.empty() && c != ".") {
            parts.push_back(c);
        }
        i = j + 1;
    }
    std::string out;
    for (auto& c : parts) out += "/" + c;
    return out.empty() ? "/" : out;
}

std::string path_join(const std::string& base, const std::string& rel) {
    if (!rel.empty() && rel[0] == '/') return rel;
    return base == "/" ? "/" + rel : base + "/" + rel;
}

static std::string parent_of(const std::string& canon) {
    const size_t k = canon.rfind('/');
    return k == 0 ? "/" : canon.substr(0, k);
}

static bool under(const std::string& p, const char* prefix) {
    const size_t n = strlen(prefix);
    return p.compare(0, n, prefix) == 0 && (p.size() == n || p[n] == '/');
}

static bool synthetic(const std::string& c) {  // no lower / upper lookups below these
    return (under(c, "/dev") && !under(c, "/dev/shm")) || under(c, "/proc");
}

Vfs::Vfs() = default;
Vfs::~Vfs() = default;

void Vfs::mount(const std::string& prefix, std::unique_ptr<LowerFs> fs) {
    mounts_.push_back({path_normalize(prefix), std::move(fs)});
    std::sort(mounts_.begin(), mounts_.end(), [](const Mount& a, const Mount& b) { return a.prefix.size() > b.prefix.size(); });
}

void Vfs::set_upper(const std::wstring& host_dir) {
    upper_ = host_dir;
    CreateDirectoryW(upper_.c_str(), nullptr);
}

// the volatile directories (/tmp, /run, /dev/shm...) live in their own host
// directory, away from the persistent layer (the machine's NVRAM and settings)
void Vfs::set_volatile(const std::wstring& host_dir, std::vector<std::string> prefixes) {
    vol_ = host_dir;
    vol_prefixes_ = std::move(prefixes);
}

std::wstring Vfs::upper_path(const std::string& canon) const {
    std::wstring w = upper_;
    for (auto& p : vol_prefixes_)
        if (canon.compare(0, p.size(), p) == 0 && (canon.size() == p.size() || canon[p.size()] == '/')) {
            w = vol_;
            break;
        }
    if (canon != "/") {
        std::string c = canon;
        std::replace(c.begin(), c.end(), '/', '\\');
        w += widen(c);
    }
    return w;
}

int Vfs::find_mount(const std::string& canon, std::string& rel) const {
    for (size_t i = 0; i < mounts_.size(); i++) {
        const std::string& p = mounts_[i].prefix;
        if (p == "/") { rel = canon; return int(i); }
        if (under(canon, p.c_str())) {
            rel = canon.size() == p.size() ? "/" : canon.substr(p.size());
            return int(i);
        }
    }
    return -1;
}

Vfs::Entry Vfs::lookup(const std::string& canon) const {
    Entry e;
    if (synthetic(canon)) {
        if (canon == "/dev" || canon == "/proc" || canon == "/proc/self") { e.where = 3; e.dir = true; }
        return e;
    }
    bool whited = false;
    {
        std::lock_guard lk(const_cast<std::mutex&>(wh_mu_));
        if (!whiteouts_.empty())
            for (std::string p = canon;; p = parent_of(p)) {
                if (whiteouts_.count(p)) { whited = true; break; }
                if (p == "/") break;
            }
    }
    // lower entry (also a mount point's own directory)
    std::string rel;
    const int m = find_mount(canon, rel);
    if (!whited && m >= 0 && mounts_[m].fs->lookup(rel, e.ln)) {
        e.has_lower = true;
        e.mount = m;
        e.rel = rel;
    }
    if (!upper_.empty()) {
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (GetFileAttributesExW(upper_path(canon).c_str(), GetFileExInfoStandard, &a)) {
            e.where = 1;
            e.dir = a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
            e.size = (s64(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
            e.mtime = filetime_to_unix(a.ftLastWriteTime);
            return e;
        }
    }
    if (e.has_lower) {
        e.where = 2;
        e.dir = e.ln.type == '5';
        e.size = s64(e.ln.size);
        e.mtime = e.ln.mtime;
        return e;
    }
    if (canon == "/dev/shm") { e.where = 3; e.dir = true; return e; }
    // a mount point, or a directory leading to one, that the layer below lacks
    // (/opt/unspike on a card without /opt)
    for (auto& mt : mounts_)
        if (mt.prefix == canon || (canon != "/" && under(mt.prefix, canon.c_str()))) {
            e.where = 3;
            e.dir = true;
            return e;
        }
    return e;
}

int Vfs::resolve(const std::string& abs, std::string& out, bool follow) {
    std::deque<std::string> comps;
    auto push_path = [&](const std::string& p, bool front) {
        std::vector<std::string> v;
        size_t i = 0;
        while (i <= p.size()) {
            size_t j = p.find('/', i);
            if (j == std::string::npos) j = p.size();
            if (j > i) v.push_back(p.substr(i, j - i));
            i = j + 1;
        }
        if (front) comps.insert(comps.begin(), v.begin(), v.end());
        else comps.insert(comps.end(), v.begin(), v.end());
    };
    push_path(abs, false);
    std::string cur = "/";
    int links = 0;
    while (!comps.empty()) {
        const std::string c = comps.front();
        comps.pop_front();
        if (c == ".") continue;
        if (c == "..") { cur = parent_of(cur); continue; }
        const std::string next = cur == "/" ? "/" + c : cur + "/" + c;
        const bool last = comps.empty();
        if (synthetic(next)) {
            if ((next == "/proc/self/exe" || next == "/proc/self/cwd") && follow && last && !exe_path.empty() && next == "/proc/self/exe") {
                out = exe_path;
                return 0;
            }
            cur = next;
            continue;
        }
        const Entry e = lookup(next);
        if (e.where == 2 && e.ln.type == '2' && (follow || !last)) {
            if (++links > 40) return -L_ELOOP;
            if (!e.ln.link.empty() && e.ln.link[0] == '/') cur = "/";
            push_path(e.ln.link, true);
            continue;
        }
        if (!last) {
            if (e.where == 0) return -L_ENOENT;
            if (!e.dir) return -L_ENOTDIR;
        }
        cur = next;
    }
    out = cur;
    return 0;
}

bool Vfs::ensure_upper_parent(const std::string& canon) {
    if (upper_.empty()) return false;
    std::vector<std::string> chain;
    for (std::string p = parent_of(canon); p != "/"; p = parent_of(p)) chain.push_back(p);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        const std::wstring w = upper_path(*it);
        if (!CreateDirectoryW(w.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    }
    return true;
}

int Vfs::copy_up(const std::string& canon, const Entry& e, bool contents) {
    if (!ensure_upper_parent(canon)) return -L_EROFS;
    HANDLE h = CreateFileW(upper_path(canon).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -L_EIO;
    if (contents && e.has_lower && e.ln.type == '0') {
        FilePtr src = mounts_[e.mount].fs->open(e.rel, e.ln);
        std::vector<u8> buf(1 << 20);
        s64 off = 0;
        for (;;) {
            const s64 n = src ? src->pread(buf.data(), u32(buf.size()), off) : 0;
            if (n <= 0) break;
            DWORD w = 0;
            WriteFile(h, buf.data(), DWORD(n), &w, nullptr);
            off += n;
        }
    }
    CloseHandle(h);
    return 0;
}

std::vector<std::pair<std::string, u8>> Vfs::list_dir(const std::string& canon) const {
    enum { DT_DIR = 4, DT_REG = 8, DT_LNK = 10 };
    std::map<std::string, u8> out;
    std::string rel;
    const int m = find_mount(canon, rel);
    if (m >= 0) {
        std::vector<std::pair<std::string, char>> v;
        mounts_[m].fs->list(rel, v);
        for (auto& [name, t] : v) {
            const std::string full = canon == "/" ? "/" + name : canon + "/" + name;
            if (lookup(full).where == 0) continue;  // whited out
            out[name] = t == '5' ? DT_DIR : t == '2' ? DT_LNK : DT_REG;
        }
    }
    for (auto& mt : mounts_)  // mount points and the directories leading to them
        for (std::string q = mt.prefix; q != "/"; q = parent_of(q))
            if (parent_of(q) == canon) out[q.substr(q.rfind('/') + 1)] = DT_DIR;
    if (!upper_.empty()) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((upper_path(canon) + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                const std::string name = narrow(fd.cFileName);
                if (name == "." || name == "..") continue;
                out[name] = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? DT_DIR : DT_REG;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    for (auto& p : vol_prefixes_)  // a volatile directory shows in its parent even if the card has none
        if (parent_of(p) == canon && GetFileAttributesW(upper_path(p).c_str()) != INVALID_FILE_ATTRIBUTES)
            out[p.substr(p.rfind('/') + 1)] = DT_DIR;
    if (canon == "/") { out.emplace("dev", DT_DIR); out.emplace("proc", DT_DIR); out.emplace("sys", DT_DIR); }
    std::vector<std::pair<std::string, u8>> v{{".", DT_DIR}, {"..", DT_DIR}};
    for (auto& [k, t] : out) v.push_back({k, t});
    return v;
}

// ---------------------------------------------------------------- files
class StringFile : public File {  // a synthesised /proc or /sys file
public:
    explicit StringFile(std::string s, const std::function<void(const std::string&, const std::string&)>* on_write = nullptr)
        : s_(std::move(s)), on_write_(on_write) {}
    s64 read(void* b, u32 n) override { s64 r = pread(b, n, pos_); if (r > 0) pos_ += r; return r; }
    s64 pread(void* b, u32 n, s64 off) override {
        if (off < 0) return -L_EINVAL;
        if (u64(off) >= s_.size()) return 0;
        const size_t k = std::min<size_t>(n, s_.size() - size_t(off));
        memcpy(b, s_.data() + off, k);
        return s64(k);
    }
    s64 write(const void* b, u32 n) override {  // e.g. /proc/self/task/N/comm
        if (on_write_ && *on_write_) (*on_write_)(path, std::string(static_cast<const char*>(b), n));
        return n;
    }
    s64 lseek(s64 off, int whence) override {
        const s64 np = whence == 0 ? off : whence == 1 ? pos_ + off : s64(s_.size()) + off;
        if (np < 0) return -L_EINVAL;
        return pos_ = np;
    }
    int fstat(Stat& st) override { st.mode = S_IFREG_ | 0444; st.size = 0; return 0; }
private:
    std::string s_;
    s64 pos_ = 0;
    const std::function<void(const std::string&, const std::string&)>* on_write_;
};

class HostFile : public File {
public:
    HostFile(HANDLE h, u32 mode, u64 ino, bool append) : h_(h), mode_(mode), ino_(ino), append_(append) {}
    ~HostFile() override { CloseHandle(h_); }
    void* host_handle() override { return h_; }
    int sync() override { return FlushFileBuffers(h_) ? 0 : -L_EIO; }
    s64 read(void* b, u32 n) override {
        DWORD r = 0;
        if (!ReadFile(h_, b, n, &r, nullptr)) return -L_EIO;
        return r;
    }
    s64 write(const void* b, u32 n) override {
        if (append_) { LARGE_INTEGER z{}; SetFilePointerEx(h_, z, nullptr, FILE_END); }
        DWORD w = 0;
        if (!WriteFile(h_, b, n, &w, nullptr)) return -L_EIO;
        return w;
    }
    s64 pread(void* b, u32 n, s64 off) override {
        std::lock_guard lk(mu_);
        LARGE_INTEGER keep{}, z{}, at;
        SetFilePointerEx(h_, z, &keep, FILE_CURRENT);
        at.QuadPart = off;
        SetFilePointerEx(h_, at, nullptr, FILE_BEGIN);
        DWORD r = 0;
        const BOOL ok = ReadFile(h_, b, n, &r, nullptr);
        SetFilePointerEx(h_, keep, nullptr, FILE_BEGIN);
        return ok ? s64(r) : -L_EIO;
    }
    s64 pwrite(const void* b, u32 n, s64 off) override {
        std::lock_guard lk(mu_);
        LARGE_INTEGER keep{}, z{}, at;
        SetFilePointerEx(h_, z, &keep, FILE_CURRENT);
        at.QuadPart = off;
        SetFilePointerEx(h_, at, nullptr, FILE_BEGIN);
        DWORD w = 0;
        const BOOL ok = WriteFile(h_, b, n, &w, nullptr);
        SetFilePointerEx(h_, keep, nullptr, FILE_BEGIN);
        return ok ? s64(w) : -L_EIO;
    }
    s64 lseek(s64 off, int whence) override {
        LARGE_INTEGER d, np;
        d.QuadPart = off;
        if (whence > 2 || !SetFilePointerEx(h_, d, &np, DWORD(whence))) return -L_EINVAL;
        return np.QuadPart;
    }
    int fstat(Stat& st) override {
        BY_HANDLE_FILE_INFORMATION fi;
        if (!GetFileInformationByHandle(h_, &fi)) return -L_EIO;
        st.mode = S_IFREG_ | mode_;
        st.size = (s64(fi.nFileSizeHigh) << 32) | fi.nFileSizeLow;
        st.blocks = (u64(st.size) + 511) / 512;
        st.mtime = filetime_to_unix(fi.ftLastWriteTime);
        st.atime = filetime_to_unix(fi.ftLastAccessTime);
        st.ctime = st.mtime;
        st.ino = ino_;
        return 0;
    }
    int truncate(s64 len) override {
        FILE_END_OF_FILE_INFO e;
        e.EndOfFile.QuadPart = len;
        return SetFileInformationByHandle(h_, FileEndOfFileInfo, &e, sizeof e) ? 0 : -L_EIO;
    }
private:
    HANDLE h_;
    u32 mode_;
    u64 ino_;
    bool append_;
    std::mutex mu_;
};

// A host directory as a read-only lower layer: UnSpike's own guest libraries
// (hwshim, the GL bridge), next to the executable.
class HostDirFs : public LowerFs {
public:
    explicit HostDirFs(std::wstring root) : root_(std::move(root)) {}
    bool lookup(const std::string& rel, LNode& n) override {
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (!GetFileAttributesExW(host(rel).c_str(), GetFileExInfoStandard, &a)) return false;
        const bool dir = a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
        n = LNode{};
        n.type = dir ? '5' : '0';
        n.mode = 0755;
        n.size = dir ? 0 : (u64(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
        n.mtime = filetime_to_unix(a.ftLastWriteTime);
        n.ino = hash_path("hostdir:" + rel);
        return true;
    }
    void list(const std::string& rel, std::vector<std::pair<std::string, char>>& out) override {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((host(rel) + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            const std::string name = narrow(fd.cFileName);
            if (name == "." || name == "..") continue;
            out.push_back({name, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? '5' : '0'});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    FilePtr open(const std::string& rel, const LNode& n) override {
        HANDLE h = CreateFileW(host(rel).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return nullptr;
        return std::make_shared<HostFile>(h, n.mode, n.ino, false);
    }
private:
    std::wstring host(const std::string& rel) const {
        std::string r = rel == "/" ? "" : rel;
        std::replace(r.begin(), r.end(), '/', '\\');
        return root_ + widen(r);
    }
    std::wstring root_;
};

std::unique_ptr<LowerFs> open_host_dir_fs(const std::wstring& host_dir) {
    const DWORD a = GetFileAttributesW(host_dir.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) return nullptr;
    return std::make_unique<HostDirFs>(host_dir);
}

class DirFile : public File {
public:
    DirFile(std::vector<std::pair<std::string, u8>> ents, s64 mtime, u64 ino) : ents_(std::move(ents)), mtime_(mtime), ino_(ino) {}
    s64 getdents64(u8* buf, u32 n) override {
        u32 used = 0;
        while (pos_ < ents_.size()) {
            const auto& [name, type] = ents_[pos_];
            const u32 reclen = u32((19 + name.size() + 1 + 7) & ~size_t(7));
            if (used + reclen > n) {
                if (used == 0) return -L_EINVAL;
                break;
            }
            u8* r = buf + used;
            memset(r, 0, reclen);
            const u64 ino = hash_path(path + "/" + name);
            const s64 next = s64(pos_ + 1);
            const u16 rl = u16(reclen);
            memcpy(r, &ino, 8);
            memcpy(r + 8, &next, 8);
            memcpy(r + 16, &rl, 2);
            r[18] = type;
            memcpy(r + 19, name.data(), name.size());
            used += reclen;
            pos_++;
        }
        return used;
    }
    s64 lseek(s64 off, int whence) override {
        if (whence != 0 || off < 0) return -L_EINVAL;
        pos_ = size_t(off);
        return off;
    }
    int fstat(Stat& st) override {
        st.mode = S_IFDIR_ | 0755; st.nlink = 2; st.size = 4096; st.ino = ino_;
        st.mtime = st.atime = st.ctime = mtime_;
        return 0;
    }
private:
    std::vector<std::pair<std::string, u8>> ents_;
    s64 mtime_;
    u64 ino_;
    size_t pos_ = 0;
};

class DevFile : public File {
public:
    enum Kind { Null, Zero, Random };
    explicit DevFile(Kind k) : k_(k) {}
    s64 read(void* b, u32 n) override {
        if (k_ == Null) return 0;
        if (k_ == Zero) { memset(b, 0, n); return n; }
        static std::mutex mu;
        static std::random_device rd;
        std::lock_guard lk(mu);
        u8* p = static_cast<u8*>(b);
        for (u32 i = 0; i < n; i += 4) {
            const u32 v = rd();
            memcpy(p + i, &v, std::min<u32>(4, n - i));
        }
        return n;
    }
    s64 write(const void*, u32 n) override { return n; }
    s64 lseek(s64, int) override { return 0; }
    int ioctl(Process&, u32, u32) override { return k_ == Null ? 0 : -L_ENOTTY; }
    int fstat(Stat& st) override {
        st.mode = S_IFCHR_ | 0666;
        st.rdev = k_ == Null ? 0x103 : k_ == Zero ? 0x105 : 0x109;
        return 0;
    }
private:
    Kind k_;
};

// /dev nodes: the standard ones plus the cabinet's devices that are inert here
static int dev_kind(const std::string& c, const std::vector<std::string>& null_devs) {
    if (c == "/dev/null") return DevFile::Null;
    if (c == "/dev/zero") return DevFile::Zero;
    if (c == "/dev/urandom" || c == "/dev/random") return DevFile::Random;
    for (auto& d : null_devs)
        if (d == c) return DevFile::Null;
    return -1;
}

static u32 lower_mode(const Vfs::Entry& e, bool dir) {
    if (e.has_lower) return e.ln.mode & 07777;
    return dir ? 0755 : 0644;
}

int Vfs::open(const std::string& abs, int flags, u32 mode, FilePtr& out) {
    std::string canon;
    int r = resolve(abs, canon, !(flags & O_NOFOLLOW_));
    if (r < 0) return r;
    const int acc = flags & O_ACCMODE_;
    const bool wr = acc != 0;
    if (synthetic(canon)) {
        const Entry ve = lookup(canon);
        if (ve.where == 3) {
            if (wr) return -L_EISDIR;
            out = std::make_shared<DirFile>(list_dir(canon), 0, hash_path(canon));
        } else if (auto h = dev_hooks.find(canon); h != dev_hooks.end()) {
            out = h->second();
        } else if (const int k = dev_kind(canon, null_devs_); k >= 0) {
            out = std::make_shared<DevFile>(DevFile::Kind(k));
        } else {
            std::string s;
            if (!proc_gen || !proc_gen(canon, s)) return -L_ENOENT;
            out = std::make_shared<StringFile>(std::move(s), &proc_write);
        }
        out->path = canon;
        return 0;
    }
    const Entry e = lookup(canon);
    if (e.where != 0 && (flags & O_CREAT_) && (flags & O_EXCL_)) return -L_EEXIST;
    if (e.where == 3 || (e.where != 0 && e.dir)) {
        if (wr) return -L_EISDIR;
        out = std::make_shared<DirFile>(list_dir(canon), e.mtime, hash_path(canon));
        out->path = canon;
        return 0;
    }
    if (flags & O_DIRECTORY_) return e.where == 0 ? -L_ENOENT : -L_ENOTDIR;
    if (e.where == 0) {
        if (!(flags & O_CREAT_)) return -L_ENOENT;
        if (!ensure_upper_parent(canon)) return -L_EROFS;
    } else if (e.where == 2 && !wr) {
        out = mounts_[e.mount].fs->open(e.rel, e.ln);
        if (!out) return -L_EIO;
        out->path = canon;
        return 0;
    } else if (e.where == 2) {
        if ((r = copy_up(canon, e, !(flags & O_TRUNC_))) < 0) return r;
    }
    const DWORD access = acc == 0 ? GENERIC_READ : acc == 1 ? GENERIC_WRITE : GENERIC_READ | GENERIC_WRITE;
    const DWORD disp = e.where == 0 ? CREATE_NEW : ((flags & O_TRUNC_) && wr ? TRUNCATE_EXISTING : OPEN_EXISTING);
    HANDLE h = CreateFileW(upper_path(canon).c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, disp, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ? -L_ENOENT
             : err == ERROR_ACCESS_DENIED ? -L_EACCES : -L_EIO;
    }
    if (e.where == 0) {
        std::lock_guard lk(wh_mu_);
        whiteouts_.erase(canon);
    }
    out = std::make_shared<HostFile>(h, e.where == 0 ? (mode & 0777) : lower_mode(e, false), hash_path(canon), flags & O_APPEND_);
    out->path = canon;
    return 0;
}

int Vfs::stat(const std::string& abs, Stat& st, bool follow) {
    std::string canon;
    int r = resolve(abs, canon, follow);
    if (r < 0) return r;
    st = Stat{};
    st.ino = hash_path(canon);
    if (synthetic(canon)) {
        const Entry ve = lookup(canon);
        if (ve.where == 3) { st.mode = S_IFDIR_ | 0555; st.nlink = 2; return 0; }
        if (dev_hooks.count(canon)) { st.mode = S_IFIFO_ | 0666; return 0; }
        if (dev_kind(canon, null_devs_) >= 0) { st.mode = S_IFCHR_ | 0666; return 0; }
        std::string s;
        if (!proc_gen || !proc_gen(canon, s)) return -L_ENOENT;
        st.mode = S_IFREG_ | 0444;
        return 0;
    }
    const Entry e = lookup(canon);
    if (e.where == 0) return -L_ENOENT;
    st.mtime = st.atime = st.ctime = e.mtime;
    if (e.where == 2 && e.ln.type == '2') {
        st.mode = S_IFLNK_ | 0777;
        st.size = s64(e.ln.link.size());
    } else if (e.dir) {
        st.mode = S_IFDIR_ | lower_mode(e, true);
        st.nlink = 2;
        st.size = 4096;
    } else {
        st.mode = S_IFREG_ | lower_mode(e, false);
        st.size = e.size;
        st.blocks = (u64(e.size) + 511) / 512;
    }
    if (e.has_lower) { st.uid = e.ln.uid; st.gid = e.ln.gid; if (e.where == 2) st.ino = e.ln.ino; }
    return 0;
}

int Vfs::readlink(const std::string& abs, std::string& out) {
    std::string canon;
    int r = resolve(abs, canon, false);
    if (r < 0) return r;
    if (canon == "/proc/self/exe") { out = exe_path; return 0; }
    const Entry e = lookup(canon);
    if (e.where == 0) return -L_ENOENT;
    if (e.where != 2 || e.ln.type != '2') return -L_EINVAL;
    out = e.ln.link;
    return 0;
}

int Vfs::mkdir(const std::string& abs, u32) {
    std::string canon;
    int r = resolve(abs, canon, false);
    if (r < 0) return r;
    if (synthetic(canon)) return -L_EACCES;
    if (lookup(canon).where != 0) return -L_EEXIST;
    if (!ensure_upper_parent(canon)) return -L_EROFS;
    if (!CreateDirectoryW(upper_path(canon).c_str(), nullptr)) return -L_EIO;
    std::lock_guard lk(wh_mu_);
    whiteouts_.erase(canon);
    return 0;
}

int Vfs::unlink(const std::string& abs, bool dir) {
    std::string canon;
    int r = resolve(abs, canon, false);
    if (r < 0) return r;
    if (synthetic(canon)) return -L_EACCES;
    const Entry e = lookup(canon);
    if (e.where == 0) return -L_ENOENT;
    if (e.where == 3) return -L_EBUSY;
    if (dir && !e.dir) return -L_ENOTDIR;
    if (!dir && e.dir) return -L_EISDIR;
    if (dir && list_dir(canon).size() > 2) return -L_ENOTEMPTY;
    if (e.where == 1) {
        const std::wstring w = upper_path(canon);
        if (!(dir ? RemoveDirectoryW(w.c_str()) : DeleteFileW(w.c_str()))) return -L_EIO;
    }
    if (e.has_lower) {
        std::lock_guard lk(wh_mu_);
        whiteouts_[canon] = true;
    }
    return 0;
}

int Vfs::rename(const std::string& from, const std::string& to) {
    std::string a, b;
    int r = resolve(from, a, false);
    if (r < 0) return r;
    if ((r = resolve(to, b, false)) < 0) return r;
    if (synthetic(a) || synthetic(b)) return -L_EACCES;
    const Entry e = lookup(a);
    if (e.where == 0) return -L_ENOENT;
    if (e.dir) return -L_EXDEV;  // directory renames are not needed so far
    if (e.where == 2 && (r = copy_up(a, e, true)) < 0) return r;
    if (!ensure_upper_parent(b)) return -L_EROFS;
    if (!MoveFileExW(upper_path(a).c_str(), upper_path(b).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return -L_EIO;
    std::lock_guard lk(wh_mu_);
    whiteouts_.erase(b);
    if (e.has_lower) whiteouts_[a] = true;
    return 0;
}
}  // namespace unspike
