// lowerfs.cpp - read-only file systems the guest tree is built from:
//   * a tar archive (development: the guest tree as the WSL reference has it)
//   * an ext4 partition read in place from the card image (no copy, no mount)
#include <windows.h>

#include <algorithm>

#include "unspike.h"

namespace unspike {
static u64 hash_path(const std::string& s) {
    u64 h = 1469598103934665603ULL;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ULL;
    return ((h ^ (h >> 31)) & 0x7fffffffULL) | 0x40000000ULL;  // < 2^31: 32-bit readdir/stat fail with EOVERFLOW above
}

// section: if given, receives the file's section handle, kept open (for views
// of the card image in the guest's memory: Memory::map_image)
static const u8* map_whole_file(const std::string& path, u64& size, HANDLE* section = nullptr) {
    HANDLE h = CreateFileW(widen(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER sz;
    GetFileSizeEx(h, &sz);
    HANDLE m = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(h);
    if (!m) return nullptr;
    const u8* p = static_cast<const u8*>(MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0));
    if (section && p) *section = m;
    else CloseHandle(m);
    size = u64(sz.QuadPart);
    return p;
}

// A file whose bytes are contiguous in memory (a tar member).
class MemFile : public File {
public:
    MemFile(const u8* d, u64 n, const LNode& ln) : data_(d), size_(n), ln_(ln) {}
    s64 read(void* b, u32 n) override { s64 r = pread(b, n, pos_); if (r > 0) pos_ += r; return r; }
    s64 pread(void* b, u32 n, s64 off) override {
        if (off < 0) return -L_EINVAL;
        if (u64(off) >= size_) return 0;
        const u64 k = std::min<u64>(n, size_ - u64(off));
        memcpy(b, data_ + off, size_t(k));
        return s64(k);
    }
    s64 lseek(s64 off, int whence) override {
        const s64 np = whence == 0 ? off : whence == 1 ? pos_ + off : whence == 2 ? s64(size_) + off : -1;
        if (np < 0) return -L_EINVAL;
        return pos_ = np;
    }
    int fstat(Stat& st) override {
        st.mode = S_IFREG_ | ln_.mode; st.size = s64(size_); st.blocks = (size_ + 511) / 512;
        st.mtime = st.atime = st.ctime = ln_.mtime; st.ino = ln_.ino; st.uid = ln_.uid; st.gid = ln_.gid;
        return 0;
    }
private:
    const u8* data_;
    u64 size_;
    LNode ln_;
    s64 pos_ = 0;
};

// ------------------------------------------------------------------- tar
static u64 tar_num(const u8* f, size_t n) {
    if (f[0] & 0x80) {
        u64 v = 0;
        for (size_t i = 1; i < n; i++) v = (v << 8) | f[i];
        return v;
    }
    u64 v = 0;
    for (size_t i = 0; i < n && f[i]; i++)
        if (f[i] >= '0' && f[i] <= '7') v = v * 8 + (f[i] - '0');
    return v;
}

static std::string tar_str(const u8* f, size_t n) {
    return std::string(reinterpret_cast<const char*>(f), strnlen(reinterpret_cast<const char*>(f), n));
}

static std::string parent_of(const std::string& p) {
    const size_t k = p.rfind('/');
    return k == 0 ? "/" : p.substr(0, k);
}

class TarFs : public LowerFs {
public:
    bool load(const std::string& path) {
        tar_ = map_whole_file(path, size_);
        if (!tar_) return false;
        make("/").n.type = '5';
        std::vector<std::pair<std::string, std::string>> hardlinks;
        std::string longname, longlink;
        u64 off = 0;
        while (off + 512 <= size_) {
            const u8* hd = tar_ + off;
            if (std::all_of(hd, hd + 512, [](u8 b) { return b == 0; })) break;
            const char t = char(hd[156]);
            const u64 size = tar_num(hd + 124, 12);
            const u8* data = hd + 512;
            off += 512 + ((size + 511) & ~511ULL);
            if (t == 'L') { longname = tar_str(data, size_t(size)); continue; }
            if (t == 'K') { longlink = tar_str(data, size_t(size)); continue; }
            if (t == 'x' || t == 'g') continue;
            std::string name = longname.empty() ? tar_str(hd, 100) : longname;
            const std::string link = longlink.empty() ? tar_str(hd + 157, 100) : longlink;
            if (longname.empty() && memcmp(hd + 257, "ustar\0", 6) == 0 && hd[345])
                name = tar_str(hd + 345, 155) + "/" + name;
            longname.clear();
            longlink.clear();
            const std::string rel = path_normalize("/" + name);
            Ent& e = make(rel);
            e.n.mode = u32(tar_num(hd + 100, 8)) & 07777;
            e.n.uid = u32(tar_num(hd + 108, 8));
            e.n.gid = u32(tar_num(hd + 116, 8));
            e.n.mtime = s64(tar_num(hd + 136, 12));
            switch (t) {
            case '0': case '\0': case '7': e.n.type = '0'; e.n.size = size; e.data = data; break;
            case '2': e.n.type = '2'; e.n.link = link; e.n.size = link.size(); break;
            case '5': e.n.type = '5'; break;
            case '1': e.n.type = '0'; hardlinks.push_back({rel, path_normalize("/" + link)}); break;
            default: e.n.type = '0'; break;
            }
        }
        for (auto& [rel, target] : hardlinks) {
            auto it = ents_.find(target);
            if (it == ents_.end()) continue;
            Ent& e = ents_[rel];
            e.data = it->second.data;
            e.n.size = it->second.n.size;
            e.n.mode = it->second.n.mode;
        }
        return true;
    }
    bool lookup(const std::string& rel, LNode& n) override {
        auto it = ents_.find(rel);
        if (it == ents_.end()) return false;
        n = it->second.n;
        return true;
    }
    void list(const std::string& rel, std::vector<std::pair<std::string, char>>& out) override {
        auto it = ents_.find(rel);
        if (it == ents_.end()) return;
        for (auto& c : it->second.children) {
            auto ci = ents_.find(rel == "/" ? "/" + c : rel + "/" + c);
            if (ci != ents_.end()) out.push_back({c, ci->second.n.type});
        }
    }
    FilePtr open(const std::string& rel, const LNode& n) override {
        auto it = ents_.find(rel);
        if (it == ents_.end()) return nullptr;
        return std::make_shared<MemFile>(it->second.data, n.size, n);
    }
private:
    struct Ent { LNode n; const u8* data = nullptr; std::vector<std::string> children; };
    Ent& make(const std::string& rel) {
        auto it = ents_.find(rel);
        if (it != ents_.end()) return it->second;
        if (rel != "/") {
            Ent& parent = make(parent_of(rel));
            if (parent.n.type != '5') parent.n.type = '5', parent.n.mode = 0755;
            parent.children.push_back(rel.substr(rel.rfind('/') + 1));
        }
        Ent& e = ents_[rel];
        e.n.type = '5';
        e.n.mode = 0755;
        e.n.ino = hash_path(rel);
        return e;
    }
    std::unordered_map<std::string, Ent> ents_;
    const u8* tar_ = nullptr;
    u64 size_ = 0;
};

std::unique_ptr<LowerFs> open_tar_fs(const std::string& host_path) {
    auto fs = std::make_unique<TarFs>();
    if (!fs->load(host_path)) return nullptr;
    return fs;
}

// ------------------------------------------------------------------ ext4
static u16 le16(const u8* p) { return u16(p[0] | (p[1] << 8)); }
static u32 le32(const u8* p) { return u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24); }

struct Extent { u64 lblk, pblk; u32 len; bool uninit; };

class Ext4Fs;

class Ext4File : public File {
public:
    Ext4File(const Ext4Fs* fs, std::vector<Extent> ext, const LNode& ln, const u8* inline_data)
        : fs_(fs), ext_(std::move(ext)), ln_(ln), inline_(inline_data) {}
    s64 read(void* b, u32 n) override { s64 r = pread(b, n, pos_); if (r > 0) pos_ += r; return r; }
    s64 pread(void* b, u32 n, s64 off) override;
    void* image_runs(u64 off, u64 len, std::vector<ImageRun>& out) override;
    s64 lseek(s64 off, int whence) override {
        const s64 np = whence == 0 ? off : whence == 1 ? pos_ + off : whence == 2 ? s64(ln_.size) + off : -1;
        if (np < 0) return -L_EINVAL;
        return pos_ = np;
    }
    int fstat(Stat& st) override {
        st.mode = S_IFREG_ | ln_.mode; st.size = s64(ln_.size); st.blocks = (ln_.size + 511) / 512;
        st.mtime = st.atime = st.ctime = ln_.mtime; st.ino = ln_.ino; st.uid = ln_.uid; st.gid = ln_.gid;
        return 0;
    }
private:
    const Ext4Fs* fs_;
    std::vector<Extent> ext_;
    LNode ln_;
    const u8* inline_;
    s64 pos_ = 0;
};

class Ext4Fs : public LowerFs {
public:
    bool load(const std::string& card, int part, const std::string& subdir) {
        u64 size;
        img_ = map_whole_file(card, size, &section_);
        if (!img_ || size < 512 || part < 1 || part > 4) return false;
        const u8* pe = img_ + 446 + (part - 1) * 16;
        base_ = u64(le32(pe + 8)) * 512;
        const u64 psize = u64(le32(pe + 12)) * 512;
        if (!base_ || base_ + psize > size) return false;
        const u8* sb = img_ + base_ + 1024;
        if (le16(sb + 0x38) != 0xEF53) return false;
        bs_ = 1024u << le32(sb + 0x18);
        ipg_ = le32(sb + 0x28);
        isz_ = le32(sb + 0x4C) >= 1 ? le16(sb + 0x58) : 128;
        const u32 incompat = le32(sb + 0x60);
        is64_ = incompat & 0x80;
        dsz_ = is64_ ? le16(sb + 0xFE) : 32;
        gdt_ = le32(sb + 0x14) + 1;
        filetype_ = incompat & 0x2;
        sub_ = subdir == "/" ? "" : subdir;
        u32 ino;
        return walk(sub_.empty() ? "/" : sub_, ino);
    }
    const u8* block(u64 b) const { return img_ + base_ + b * bs_; }
    u64 block_offset(u64 b) const { return base_ + b * bs_; }  // in the image file
    void* section() const { return section_; }
    u32 bs() const { return bs_; }

    bool lookup(const std::string& rel, LNode& n) override {
        u32 ino;
        if (!walk(full(rel), ino)) return false;
        fill(ino, rel, n);
        return true;
    }
    void list(const std::string& rel, std::vector<std::pair<std::string, char>>& out) override {
        u32 ino;
        if (!walk(full(rel), ino)) return;
        for_each_dirent(ino, [&](const std::string& name, u32 child, u8 ft) {
            if (name == "." || name == "..") return false;
            char t = ft == 2 ? '5' : ft == 7 ? '2' : '0';
            if (!filetype_) {
                const u16 m = le16(inode(child));
                t = (m & 0xF000) == 0x4000 ? '5' : (m & 0xF000) == 0xA000 ? '2' : '0';
            }
            out.push_back({name, t});
            return false;
        });
    }
    FilePtr open(const std::string& rel, const LNode& n) override {
        u32 ino;
        if (!walk(full(rel), ino)) return nullptr;
        const u8* in = inode(ino);
        const bool inl = le32(in + 0x20) & 0x10000000;
        return std::make_shared<Ext4File>(this, inl ? std::vector<Extent>{} : extents(in), n, inl ? in + 0x28 : nullptr);
    }

private:
    std::string full(const std::string& rel) const {
        if (sub_.empty()) return rel;
        return rel == "/" ? sub_ : sub_ + rel;
    }
    const u8* inode(u32 ino) const {
        const u32 g = (ino - 1) / ipg_, i = (ino - 1) % ipg_;
        const u8* d = block(gdt_) + u64(g) * dsz_;
        u64 table = le32(d + 8);
        if (is64_ && dsz_ >= 64) table |= u64(le32(d + 0x28)) << 32;
        return block(table) + u64(i) * isz_;
    }
    static u64 isize(const u8* in) { return u64(le32(in + 4)) | (u64(le32(in + 0x6C)) << 32); }

    void ext_node(const u8* h, std::vector<Extent>& out) const {
        if (le16(h) != 0xF30A) return;
        const u16 n = le16(h + 2), depth = le16(h + 6);
        for (u16 i = 0; i < n; i++) {
            const u8* e = h + 12 + i * 12;
            if (depth == 0) {
                u32 len = le16(e + 4);
                const bool un = len > 32768;
                if (un) len -= 32768;
                out.push_back({le32(e), (u64(le16(e + 6)) << 32) | le32(e + 8), len, un});
            } else {
                ext_node(block((u64(le16(e + 8)) << 32) | le32(e + 4)), out);
            }
        }
    }
    void map_ind(u32 b, int level, u64& lblk, std::vector<Extent>& out, u64 nblocks) const {
        const u32 per = bs_ / 4;
        if (level == 0) {
            if (b) {
                if (!out.empty() && out.back().lblk + out.back().len == lblk && out.back().pblk + out.back().len == b)
                    out.back().len++;
                else
                    out.push_back({lblk, b, 1, false});
            }
            lblk++;
            return;
        }
        u64 span = 1;
        for (int i = 0; i < level; i++) span *= per;
        if (!b) { lblk += span; return; }
        const u8* p = block(b);
        for (u32 i = 0; i < per && lblk < nblocks; i++) map_ind(le32(p + i * 4), level - 1, lblk, out, nblocks);
    }
    std::vector<Extent> extents(const u8* in) const {
        std::vector<Extent> out;
        if (le32(in + 0x20) & 0x80000) {
            ext_node(in + 0x28, out);
        } else {
            const u64 nb = (isize(in) + bs_ - 1) / bs_;
            u64 l = 0;
            for (int i = 0; i < 12 && l < nb; i++) map_ind(le32(in + 0x28 + i * 4), 0, l, out, nb);
            for (int lv = 1; lv <= 3 && l < nb; lv++) map_ind(le32(in + 0x28 + (11 + lv) * 4), lv, l, out, nb);
        }
        std::sort(out.begin(), out.end(), [](const Extent& a, const Extent& b) { return a.lblk < b.lblk; });
        return out;
    }
    template <class F> void for_each_dirent(u32 dino, F&& f) const {
        const u8* in = inode(dino);
        const u64 size = isize(in);
        if (le32(in + 0x20) & 0x10000000) return;  // inline directories: not used on the cards seen
        for (const Extent& e : extents(in)) {
            for (u32 k = 0; k < e.len; k++) {
                if ((e.lblk + k) * bs_ >= size) return;
                const u8* b = block(e.pblk + k);
                u32 off = 0;
                while (off + 8 <= bs_) {
                    const u32 ino = le32(b + off);
                    const u16 rl = le16(b + off + 4);
                    if (rl < 8) break;
                    const u8 nl = b[off + 6];
                    if (ino && nl && off + 8 + nl <= bs_)
                        if (f(std::string(reinterpret_cast<const char*>(b + off + 8), nl), ino, b[off + 7])) return;
                    off += rl;
                }
            }
        }
    }
    bool walk(const std::string& path, u32& out) const {
        {
            std::lock_guard lk(mu_);
            auto it = cache_.find(path);
            if (it != cache_.end()) { out = it->second; return out != 0; }
        }
        u32 ino = 2;
        if (path != "/") {
            u32 parent;
            const std::string pp = parent_of(path), name = path.substr(path.rfind('/') + 1);
            if (!walk(pp, parent)) ino = 0;
            else if ((le16(inode(parent)) & 0xF000) != 0x4000) ino = 0;
            else {
                ino = 0;
                for_each_dirent(parent, [&](const std::string& n, u32 child, u8) {
                    if (n == name) { ino = child; return true; }
                    return false;
                });
            }
        }
        std::lock_guard lk(mu_);
        cache_[path] = ino;
        out = ino;
        return ino != 0;
    }
    void fill(u32 ino, const std::string& rel, LNode& n) const {
        const u8* in = inode(ino);
        const u16 mode = le16(in);
        n.mode = mode & 07777;
        n.uid = le16(in + 2);
        n.gid = le16(in + 0x18);
        n.mtime = s64(le32(in + 0x10));
        n.size = isize(in);
        n.ino = ino;
        switch (mode & 0xF000) {
        case 0x4000: n.type = '5'; break;
        case 0xA000: {
            n.type = '2';
            const bool ext = le32(in + 0x20) & 0x80000;
            if (n.size < 60 && !ext) {
                n.link.assign(reinterpret_cast<const char*>(in + 0x28), size_t(n.size));
            } else {
                n.link.resize(size_t(n.size));
                Ext4File f(this, extents(in), n, nullptr);
                f.pread(n.link.data(), u32(n.size), 0);
            }
            break;
        }
        default: n.type = '0'; break;
        }
        (void)rel;
    }

    const u8* img_ = nullptr;
    HANDLE section_ = nullptr;
    u64 base_ = 0, gdt_ = 0;
    u32 bs_ = 0, ipg_ = 0, isz_ = 0, dsz_ = 32;
    bool is64_ = false, filetype_ = true;
    std::string sub_;
    mutable std::mutex mu_;
    mutable std::unordered_map<std::string, u32> cache_;
};

s64 Ext4File::pread(void* b, u32 n, s64 off) {
    if (off < 0) return -L_EINVAL;
    if (u64(off) >= ln_.size) return 0;
    const u64 total = std::min<u64>(n, ln_.size - u64(off));
    u8* out = static_cast<u8*>(b);
    if (inline_) {
        memcpy(out, inline_ + off, size_t(total));
        return s64(total);
    }
    const u32 bs = fs_->bs();
    u64 done = 0;
    while (done < total) {
        const u64 pos = u64(off) + done;
        const u64 lb = pos / bs;
        const u32 in_blk = u32(pos % bs);
        // the extent containing lb, or the hole up to the next one
        auto it = std::upper_bound(ext_.begin(), ext_.end(), lb, [](u64 v, const Extent& e) { return v < e.lblk; });
        u64 chunk;
        if (it != ext_.begin() && lb < (it - 1)->lblk + (it - 1)->len) {
            const Extent& e = *(it - 1);
            chunk = std::min<u64>(total - done, (e.lblk + e.len - lb) * bs - in_blk);
            if (e.uninit) memset(out + done, 0, size_t(chunk));
            else memcpy(out + done, fs_->block(e.pblk + (lb - e.lblk)) + in_blk, size_t(chunk));
        } else {
            const u64 hole_end = it == ext_.end() ? ~0ULL : it->lblk * bs;
            chunk = std::min<u64>(total - done, hole_end - pos);
            memset(out + done, 0, size_t(chunk));
        }
        done += chunk;
    }
    return s64(total);
}

void* Ext4File::image_runs(u64 off, u64 len, std::vector<ImageRun>& out) {
    if (inline_ || !fs_->section()) return nullptr;
    const u32 bs = fs_->bs();
    const u64 end = std::min<u64>(off + len, ln_.size);
    for (u64 pos = off; pos < end;) {
        const u64 lb = pos / bs;
        auto it = std::upper_bound(ext_.begin(), ext_.end(), lb, [](u64 v, const Extent& e) { return v < e.lblk; });
        if (it == ext_.begin() || lb >= (it - 1)->lblk + (it - 1)->len || (it - 1)->uninit) break;  // a hole: stop
        const Extent& e = *(it - 1);
        const u64 n = std::min<u64>(end, (e.lblk + e.len) * bs) - pos;
        out.push_back({pos, n, fs_->block_offset(e.pblk + (lb - e.lblk)) + pos % bs});
        pos += n;
    }
    return fs_->section();
}

std::unique_ptr<LowerFs> open_ext4_fs(const std::string& card_path, int partition, const std::string& subdir) {
    auto fs = std::make_unique<Ext4Fs>();
    if (!fs->load(card_path, partition, subdir)) return nullptr;
    return fs;
}

// ------------------------------------------------------------------- FAT
// The card's boot partition (FAT12, a few MB: the kernel and the device
// tree, which the game checks). Read whole at mount time: every file is
// copied into memory once, with its long name when it has one.
class FatFs : public LowerFs {
public:
    bool load(const std::string& card, int part) {
        u64 size;
        img_ = map_whole_file(card, size);
        if (!img_ || size < 512 || part < 1 || part > 4) return false;
        const u8* pe = img_ + 446 + (part - 1) * 16;
        const u64 base = u64(le32(pe + 8)) * 512, psize = u64(le32(pe + 12)) * 512;
        if (!base || base + psize > size || psize < 512) return false;
        p_ = img_ + base;
        bps_ = le16(p_ + 11);
        spc_ = p_[13];
        const u32 rsvd = le16(p_ + 14), nfat = p_[16], rootent = le16(p_ + 17);
        const u32 fatsz = le16(p_ + 22);
        u32 total = le16(p_ + 19);
        if (!total) total = le32(p_ + 32);
        if (!bps_ || !spc_ || !fatsz || !rootent) return false;  // FAT32 is not needed here
        fat_ = p_ + u64(rsvd) * bps_;
        const u64 root_off = u64(rsvd + nfat * fatsz) * bps_;
        data_ = p_ + root_off + u64(rootent) * 32;
        const u32 clusters = (total - u32((data_ - p_) / bps_)) / spc_;
        fat12_ = clusters < 4085;
        limit_ = psize;
        LNode root;
        root.type = '5';
        root.mode = 0755;
        root.ino = hash_path("fat:/");
        nodes_["/"] = {root, {}};
        read_dir("/", p_ + root_off, rootent * 32);
        return true;
    }
    bool lookup(const std::string& rel, LNode& n) override {
        auto it = nodes_.find(rel);
        if (it == nodes_.end()) return false;
        n = it->second.n;
        return true;
    }
    void list(const std::string& rel, std::vector<std::pair<std::string, char>>& out) override {
        auto it = kids_.find(rel);
        if (it == kids_.end()) return;
        for (auto& k : it->second) out.push_back({k, nodes_[path_join(rel, k)].n.type});
    }
    FilePtr open(const std::string& rel, const LNode& n) override {
        auto it = nodes_.find(rel);
        if (it == nodes_.end()) return nullptr;
        return std::make_shared<MemFile>(it->second.data.data(), it->second.data.size(), n);
    }
private:
    struct Node { LNode n; std::vector<u8> data; };
    u32 next(u32 c) const {
        if (fat12_) {
            const u8* o = fat_ + (c * 3) / 2;
            const u32 v = o[0] | (o[1] << 8);
            return (c & 1) ? v >> 4 : v & 0xfff;
        }
        return le16(fat_ + c * 2);
    }
    bool end(u32 c) const { return c < 2 || c >= (fat12_ ? 0xff8u : 0xfff8u); }
    std::vector<u8> chain(u32 c, u64 max) const {
        std::vector<u8> out;
        const u32 csz = bps_ * spc_;
        for (int guard = 0; !end(c) && out.size() < max && guard < 1 << 20; guard++) {
            const u64 off = u64(data_ - p_) + u64(c - 2) * csz;
            if (off + csz > limit_) break;
            out.insert(out.end(), p_ + off, p_ + off + csz);
            c = next(c);
        }
        return out;
    }
    void read_dir(const std::string& dir, const u8* d, size_t bytes) {
        std::u16string lfn;
        for (size_t i = 0; i + 32 <= bytes; i += 32) {
            const u8* e = d + i;
            if (e[0] == 0) break;
            if (e[0] == 0xE5) { lfn.clear(); continue; }
            if (e[11] == 0x0F) {  // a long-name piece, last piece first
                static const int at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                std::u16string part;
                for (int k : at) {
                    const char16_t ch = char16_t(le16(e + k));
                    if (ch == 0 || ch == 0xFFFF) break;
                    part += ch;
                }
                lfn = part + lfn;
                continue;
            }
            if (e[11] & 0x08) { lfn.clear(); continue; }  // volume label
            std::string name;
            if (!lfn.empty()) {
                for (char16_t ch : lfn) name += ch < 0x80 ? char(ch) : '_';
            } else {
                std::string b(reinterpret_cast<const char*>(e), 8), x(reinterpret_cast<const char*>(e + 8), 3);
                while (!b.empty() && b.back() == ' ') b.pop_back();
                while (!x.empty() && x.back() == ' ') x.pop_back();
                name = x.empty() ? b : b + "." + x;
            }
            lfn.clear();
            if (name == "." || name == "..") continue;
            const std::string path = path_join(dir, name);
            Node nd;
            nd.n.type = (e[11] & 0x10) ? '5' : '0';
            nd.n.mode = nd.n.type == '5' ? 0755 : 0644;
            nd.n.ino = hash_path("fat:" + path);
            const u32 c0 = le16(e + 26), sz = le32(e + 28);
            if (nd.n.type == '0') {
                nd.data = chain(c0, sz);
                nd.data.resize(std::min<size_t>(nd.data.size(), sz));
                nd.n.size = nd.data.size();
            }
            kids_[dir].push_back(name);
            const bool is_dir = nd.n.type == '5';
            nodes_[path] = std::move(nd);
            if (is_dir && c0) {
                const std::vector<u8> sub = chain(c0, 1 << 20);
                read_dir(path, sub.data(), sub.size());
            }
        }
    }
    const u8* img_ = nullptr;
    const u8 *p_ = nullptr, *fat_ = nullptr, *data_ = nullptr;
    u32 bps_ = 512, spc_ = 1;
    u64 limit_ = 0;
    bool fat12_ = true;
    std::map<std::string, Node> nodes_;
    std::map<std::string, std::vector<std::string>> kids_;
};

std::unique_ptr<LowerFs> open_fat_fs(const std::string& card_path, int partition) {
    auto fs = std::make_unique<FatFs>();
    if (!fs->load(card_path, partition)) return nullptr;
    return fs;
}
}  // namespace unspike
