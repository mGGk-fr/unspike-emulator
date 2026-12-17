#include "rom_slim.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace unspike::rom {
namespace {

constexpr uint64_t kHole = ~uint64_t{0};
constexpr uint32_t kBs = 4096;
constexpr uint32_t kGran = 65536;
constexpr uint32_t kIpG = 8192;
constexpr uint32_t kBpG = 32768;
constexpr uint64_t kMeg = 1024 * 1024;
constexpr int kLeafMax = 340;  // (4096 - 12) / 12
constexpr int kInodeExt = 4;   // 60-byte i_block: one header and four entries

uint16_t r16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t r32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
void w16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
void w32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}
uint32_t divUp(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

QString human(quint64 b) {
    if (b >= 1000000000ULL) return QStringLiteral("%1 GB").arg(double(b) / 1e9, 0, 'f', 2);
    if (b >= 1000000ULL) return QStringLiteral("%1 MB").arg(double(b) / 1e6, 0, 'f', 1);
    return QStringLiteral("%1 bytes").arg(b);
}

class MapFile {
public:
    MapFile() = default;
    MapFile(const MapFile&) = delete;
    MapFile& operator=(const MapFile&) = delete;
    ~MapFile() { close(); }

    bool open(const QString& path, QString& err) {
        close();
#ifdef _WIN32
        file_ = CreateFileW(reinterpret_cast<const wchar_t*>(path.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) {
            err = QStringLiteral("Cannot open %1.").arg(path);
            file_ = nullptr;
            return false;
        }
        LARGE_INTEGER sz;
        if (!GetFileSizeEx(file_, &sz) || sz.QuadPart <= 0) {
            err = QStringLiteral("Cannot read the size of %1.").arg(path);
            close();
            return false;
        }
        n_ = uint64_t(sz.QuadPart);
        map_ = CreateFileMappingW(file_, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!map_) {
            err = QStringLiteral("Cannot map %1.").arg(path);
            close();
            return false;
        }
        p_ = static_cast<const uint8_t*>(MapViewOfFile(map_, FILE_MAP_READ, 0, 0, 0));
        if (!p_) {
            err = QStringLiteral("Cannot map %1.").arg(path);
            close();
            return false;
        }
#else
        QByteArray local = QFile::encodeName(path);
        fd_ = ::open(local.constData(), O_RDONLY);
        if (fd_ < 0) {
            err = QStringLiteral("Cannot open %1.").arg(path);
            return false;
        }
        off_t sz = ::lseek(fd_, 0, SEEK_END);
        if (sz <= 0) {
            err = QStringLiteral("Cannot read the size of %1.").arg(path);
            close();
            return false;
        }
        n_ = uint64_t(sz);
        void* v = ::mmap(nullptr, size_t(n_), PROT_READ, MAP_PRIVATE, fd_, 0);
        if (v == MAP_FAILED) {
            err = QStringLiteral("Cannot map %1.").arg(path);
            close();
            return false;
        }
        p_ = static_cast<const uint8_t*>(v);
#endif
        return true;
    }

    void close() {
#ifdef _WIN32
        if (p_) UnmapViewOfFile(p_);
        if (map_) CloseHandle(map_);
        if (file_) CloseHandle(file_);
        file_ = nullptr;
        map_ = nullptr;
#else
        if (p_ && n_) ::munmap(const_cast<uint8_t*>(p_), size_t(n_));
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
#endif
        p_ = nullptr;
        n_ = 0;
    }

    bool slice(uint64_t off, uint64_t len, const uint8_t*& out) const {
        if (!p_ || len > n_ || off > n_ - len) return false;
        out = p_ + off;
        return true;
    }
    const uint8_t* data() const { return p_; }
    uint64_t size() const { return n_; }

private:
    const uint8_t* p_ = nullptr;
    uint64_t n_ = 0;
#ifdef _WIN32
    HANDLE file_ = nullptr;
    HANDLE map_ = nullptr;
#else
    int fd_ = -1;
#endif
};

struct Job {
    const std::atomic<bool>* cancel = nullptr;
    SlimReport report;
    SlimPhase phase = SlimPhase::Check;
    quint64 tick = 0;
    bool stop() const { return cancel && cancel->load(); }
    void setPhase(SlimPhase p) {
        phase = p;
        tick = 0;
        if (report) report(p, 0, 0, {});
    }
    void note(const QString& text) {
        if (report) report(phase, 0, 0, text);
    }
    void progress(quint64 done, quint64 total) {
        if (!report) return;
        if (done != total && done < tick + (8 << 20) && done != 0) return;
        tick = done;
        report(phase, done, total, {});
    }
};

enum class Kind { File, Dir, Link, Other };

struct Chunk {
    uint64_t off = 0;
    std::vector<uint8_t> data;
};
struct Run {
    uint64_t off = 0;
    uint64_t len = 0;
    uint64_t src = kHole;
};
struct OutExt {
    uint32_t lblk = 0;
    uint32_t len = 0;
    uint32_t pblk = 0;
};
struct Node {
    Kind kind = Kind::File;
    uint16_t mode = 0;
    uint16_t uid = 0;
    uint16_t gid = 0;
    uint32_t mtime = 0;
    uint32_t ino = 0;
    uint16_t nlink = 1;
    uint64_t size = 0;
    std::string link;
    std::vector<std::pair<std::string, int>> children;
    std::vector<uint8_t> blob;
    std::vector<Chunk> chunks;
    std::vector<Run> runs;
    std::vector<OutExt> outs;
    uint8_t iblock[60] = {};
};
struct Extra {
    uint32_t pblk = 0;
    std::vector<uint8_t> data;
};
struct Part {
    int slot = 0;
    uint8_t type = 0;
    bool ext4 = false;
    bool aligned = true;
    uint32_t trailing = 0;
    uint64_t srcOff = 0;
    uint64_t srcSize = 0;
    bool rawFromImage = false;
    uint64_t outOff = 0;
    uint64_t outSize = 0;
    std::vector<uint8_t> raw;
    std::vector<Node> nodes;
    std::vector<Extra> extras;
    uint32_t dataStart = 0;
    uint32_t groups = 1;
    uint32_t blocks = 0;
    std::vector<uint32_t> tables;
};

struct Ext {
    uint32_t lblk = 0;
    uint32_t len = 0;
    uint64_t pblk = 0;
    bool uninit = false;
};

bool alignedExtent(uint64_t partOff, uint32_t bs, uint64_t pblk, uint64_t lblk) {
    if (bs == 0 || (kGran % bs) != 0) return false;
    const uint64_t unit = kGran / bs;
    if ((partOff % kGran) != 0) return false;
    if (pblk >= lblk) return ((pblk - lblk) % unit) == 0;
    return ((lblk - pblk) % unit) == 0;
}

// ---------------------------------------------------------------- read ext4

struct Rd {
    const MapFile* img = nullptr;
    uint64_t base = 0;
    uint64_t partSize = 0;
    uint32_t bs = 0;
    uint32_t ipg = 0;
    uint32_t isize = 128;
    uint32_t dsz = 32;
    uint32_t gdt = 0;
    bool filetype = true;
    bool aligned = true;
    QString* err = nullptr;
    bool bad(const QString& m) {
        if (err) *err = m;
        return false;
    }
    bool bytes(uint64_t off, uint64_t len, const uint8_t*& out) const { return img->slice(off, len, out); }
    bool block(uint64_t b, const uint8_t*& out) const { return bytes(base + b * bs, bs, out); }
};

bool parseExtents(Rd& rd, const uint8_t* header, std::vector<Ext>& out);

bool parseExtentNode(Rd& rd, const uint8_t* h, std::vector<Ext>& out) {
    if (r16(h) != 0xF30A) return rd.bad(QStringLiteral("The filesystem has a damaged extent tree."));
    const uint16_t n = r16(h + 2);
    const uint16_t depth = r16(h + 6);
    if (uint32_t(12) + uint32_t(n) * 12 > rd.bs && depth) return rd.bad(QStringLiteral("The filesystem has a damaged extent tree."));
    for (uint16_t i = 0; i < n; i++) {
        const uint8_t* e = h + 12 + i * 12;
        if (depth == 0) {
            uint32_t len = r16(e + 4);
            const bool un = len > 32768;
            if (un) len -= 32768;
            if (len == 0) return rd.bad(QStringLiteral("The filesystem has an empty extent."));
            Ext x;
            x.lblk = r32(e);
            x.len = len;
            x.pblk = (uint64_t(r16(e + 6)) << 32) | r32(e + 8);
            x.uninit = un;
            out.push_back(x);
        } else {
            const uint64_t child = (uint64_t(r16(e + 8)) << 32) | r32(e + 4);
            const uint8_t* ch = nullptr;
            if (!rd.block(child, ch)) return rd.bad(QStringLiteral("The filesystem points outside the partition."));
            if (!parseExtentNode(rd, ch, out)) return false;
        }
    }
    return true;
}

void mapInd(Rd& rd, uint32_t b, int level, uint64_t& lblk, std::vector<Ext>& out, uint64_t nblocks, bool& ok) {
    if (!ok) return;
    const uint32_t per = rd.bs / 4;
    if (level == 0) {
        if (b) {
            if (!out.empty() && out.back().lblk + out.back().len == lblk && out.back().pblk + out.back().len == b && !out.back().uninit)
                out.back().len++;
            else
                out.push_back(Ext{uint32_t(lblk), 1, b, false});
        }
        lblk++;
        return;
    }
    uint64_t span = 1;
    for (int i = 0; i < level; i++) span *= per;
    if (!b) {
        lblk += span;
        return;
    }
    const uint8_t* p = nullptr;
    if (!rd.block(b, p)) {
        ok = rd.bad(QStringLiteral("The filesystem points outside the partition."));
        return;
    }
    for (uint32_t i = 0; i < per && lblk < nblocks; i++) mapInd(rd, r32(p + i * 4), level - 1, lblk, out, nblocks, ok);
}

bool readExtents(Rd& rd, const uint8_t* ino, uint64_t size, std::vector<Ext>& out) {
    const uint32_t flags = r32(ino + 0x20);
    if (flags & 0x80000) {
        if (!parseExtentNode(rd, ino + 0x28, out)) return false;
    } else {
        const uint64_t nb = (size + rd.bs - 1) / rd.bs;
        uint64_t l = 0;
        bool ok = true;
        for (int i = 0; i < 12 && l < nb && ok; i++) mapInd(rd, r32(ino + 0x28 + i * 4), 0, l, out, nb, ok);
        for (int lv = 1; lv <= 3 && l < nb && ok; lv++) mapInd(rd, r32(ino + 0x28 + (11 + lv) * 4), lv, l, out, nb, ok);
        if (!ok) return false;
    }
    std::sort(out.begin(), out.end(), [](const Ext& a, const Ext& b) { return a.lblk < b.lblk; });
    for (const Ext& e : out) {
        if (!e.uninit && !alignedExtent(rd.base, rd.bs, e.pblk, e.lblk)) rd.aligned = false;
        const uint8_t* ignore = nullptr;
        if (!e.uninit && e.len && !rd.block(e.pblk, ignore))
            return rd.bad(QStringLiteral("A file points outside the partition."));
        if (!e.uninit && e.len > 1) {
            const uint8_t* tail = nullptr;
            if (!rd.block(e.pblk + e.len - 1, tail)) return rd.bad(QStringLiteral("A file points outside the partition."));
        }
    }
    return true;
}

bool runsFromExts(Rd& rd, const std::vector<Ext>& exts, uint64_t size, std::vector<Run>& runs) {
    uint64_t pos = 0;
    auto add = [&](uint64_t off, uint64_t len, uint64_t src) {
        if (!len) return;
        if (!runs.empty() && runs.back().src == src && runs.back().off + runs.back().len == off &&
            (src == kHole || runs.back().src + runs.back().len == src)) {
            runs.back().len += len;
            return;
        }
        runs.push_back(Run{off, len, src});
    };
    for (const Ext& e : exts) {
        const uint64_t extOff = uint64_t(e.lblk) * rd.bs;
        if (extOff > size) break;
        if (extOff > pos) add(pos, extOff - pos, kHole), pos = extOff;
        if (pos >= size) break;
        const uint64_t extEnd = extOff + uint64_t(e.len) * rd.bs;
        const uint64_t take = std::min(extEnd, size) - pos;
        if (e.uninit) add(pos, take, kHole);
        else add(pos, take, rd.base + e.pblk * rd.bs + (pos - extOff));
        pos += take;
    }
    if (pos < size) add(pos, size - pos, kHole);
    return true;
}

bool copyLogical(const MapFile* img, const Node& n, uint64_t off, uint64_t len, uint8_t* dst);

const uint8_t* inodePtr(Rd& rd, uint32_t ino, QString& err) {
    if (ino == 0) {
        err = QStringLiteral("The filesystem has a null inode.");
        return nullptr;
    }
    const uint32_t g = (ino - 1) / rd.ipg;
    const uint32_t i = (ino - 1) % rd.ipg;
    const uint8_t* d = nullptr;
    if (!rd.block(rd.gdt, d)) {
        err = QStringLiteral("The filesystem group table is outside the partition.");
        return nullptr;
    }
    const uint64_t descOff = uint64_t(g) * rd.dsz;
    if (descOff + 12 > rd.bs) {
        const uint64_t block = rd.gdt + descOff / rd.bs;
        const uint32_t inner = uint32_t(descOff % rd.bs);
        if (!rd.block(block, d) || inner + 12 > rd.bs) {
            err = QStringLiteral("The filesystem group table is outside the partition.");
            return nullptr;
        }
        d += inner;
    } else {
        d += descOff;
    }
    uint64_t table = r32(d + 8);
    if (rd.dsz >= 64) table |= uint64_t(r32(d + 0x28)) << 32;
    const uint8_t* t = nullptr;
    const uint64_t byte = table * rd.bs + uint64_t(i) * rd.isize;
    if (!rd.bytes(rd.base + byte, rd.isize, t)) {
        err = QStringLiteral("An inode is outside the partition.");
        return nullptr;
    }
    return t;
}

bool loadBytes(Rd& rd, const std::vector<Run>& runs, uint64_t size, std::vector<uint8_t>& out) {
    if (size > (64ULL << 20)) return rd.bad(QStringLiteral("A directory is larger than 64 MB."));
    out.assign(size_t(size), 0);
    Node tmp;
    tmp.runs = runs;
    tmp.size = size;
    return copyLogical(rd.img, tmp, 0, size, out.data()) || rd.bad(QStringLiteral("A directory could not be read."));
}

bool parseDir(Rd& rd, const std::vector<uint8_t>& bytes, std::vector<std::pair<std::string, uint32_t>>& names) {
    const uint32_t bs = rd.bs ? rd.bs : uint32_t(bytes.size());
    for (size_t base = 0; base < bytes.size();) {
        const size_t block = std::min(size_t(bs), bytes.size() - base);
        size_t off = 0;
        while (off + 8 <= block) {
            const uint8_t* b = bytes.data() + base + off;
            const uint32_t ino = r32(b);
            const uint16_t rl = r16(b + 4);
            if (rl < 8 || off + rl > block) break;
            const uint8_t nl = b[6];
            if (ino && nl && off + 8 + nl <= block) {
                std::string name(reinterpret_cast<const char*>(b + 8), nl);
                if (name != "." && name != "..") names.push_back({name, ino});
            }
            off += rl;
        }
        base += block;
    }
    return true;
}

int readOne(Rd& rd, std::vector<Node>& nodes, std::unordered_map<uint32_t, int>& seen, uint32_t ino);

bool readDirNode(Rd& rd, std::vector<Node>& nodes, std::unordered_map<uint32_t, int>& seen, int idx, const uint8_t* in) {
    const uint64_t size = uint64_t(r32(in + 4)) | (uint64_t(r32(in + 0x6C)) << 32);
    const uint32_t flags = r32(in + 0x20);
    std::vector<uint8_t> bytes;
    if (flags & 0x10000000) {
        if (size > rd.isize - 0x28) return rd.bad(QStringLiteral("An inline directory does not fit in its inode."));
        bytes.assign(in + 0x28, in + 0x28 + size);
    } else {
        std::vector<Ext> exts;
        if (!readExtents(rd, in, size, exts)) return false;
        std::vector<Run> runs;
        if (!runsFromExts(rd, exts, size, runs)) return false;
        if (!loadBytes(rd, runs, size, bytes)) return false;
    }
    std::vector<std::pair<std::string, uint32_t>> names;
    if (!parseDir(rd, bytes, names)) return false;
    for (const auto& [name, child] : names) {
        const int c = readOne(rd, nodes, seen, child);
        if (c < 0) return false;
        nodes[idx].children.push_back({name, c});
    }
    return true;
}

int readOne(Rd& rd, std::vector<Node>& nodes, std::unordered_map<uint32_t, int>& seen, uint32_t ino) {
    auto it = seen.find(ino);
    if (it != seen.end()) return it->second;
    QString err;
    const uint8_t* in = inodePtr(rd, ino, err);
    if (!in) {
        if (rd.err) *rd.err = err;
        return -1;
    }
    const int idx = int(nodes.size());
    nodes.push_back(Node{});
    seen[ino] = idx;
    Node& n = nodes[idx];
    n.ino = ino;
    n.mode = r16(in);
    n.uid = r16(in + 2);
    n.gid = r16(in + 0x18);
    n.mtime = r32(in + 0x10);
    n.size = uint64_t(r32(in + 4)) | (uint64_t(r32(in + 0x6C)) << 32);
    const uint32_t flags = r32(in + 0x20);
    if (flags & 0x800) {
        rd.bad(QStringLiteral("The filesystem contains an encrypted file."));
        return -1;
    }
    const uint16_t fmt = n.mode & 0xF000;
    if (fmt == 0x4000) n.kind = Kind::Dir;
    else if (fmt == 0xA000) n.kind = Kind::Link;
    else if (fmt == 0x8000) n.kind = Kind::File;
    else n.kind = Kind::Other;

    if (n.kind == Kind::Link && n.size < 60 && !(flags & 0x80000)) {
        n.link.assign(reinterpret_cast<const char*>(in + 0x28), size_t(n.size));
        return idx;
    }
    if (flags & 0x10000000 && n.kind != Kind::Dir) {
        if (n.size > rd.isize - 0x28) {
            rd.bad(QStringLiteral("An inline file does not fit in its inode."));
            return -1;
        }
        n.blob.assign(in + 0x28, in + 0x28 + n.size);
        if (n.kind == Kind::Link) n.link.assign(reinterpret_cast<const char*>(n.blob.data()), size_t(n.size));
        return idx;
    }
    if (n.kind == Kind::Dir) {
        if (!readDirNode(rd, nodes, seen, idx, in)) return -1;
        return idx;
    }
    if (n.kind == Kind::Other || n.size == 0) return idx;
    std::vector<Ext> exts;
    if (!readExtents(rd, in, n.size, exts)) return -1;
    if (!runsFromExts(rd, exts, n.size, nodes[idx].runs)) return -1;
    if (n.kind == Kind::Link) {
        std::vector<uint8_t> buf(size_t(n.size));
        if (!copyLogical(rd.img, nodes[idx], 0, n.size, buf.data())) {
            rd.bad(QStringLiteral("A symbolic link could not be read."));
            return -1;
        }
        nodes[idx].link.assign(reinterpret_cast<const char*>(buf.data()), buf.size());
    }
    return idx;
}

bool readExt4(const MapFile& img, uint64_t base, uint64_t partSize, Part& part, QString& err) {
    Rd rd;
    rd.img = &img;
    rd.base = base;
    rd.partSize = partSize;
    rd.err = &err;
    const uint8_t* sb = nullptr;
    if (!img.slice(base + 1024, 256, sb)) return rd.bad(QStringLiteral("The partition is too small to be ext4."));
    if (r16(sb + 0x38) != 0xEF53) return rd.bad(QStringLiteral("A partition is not ext4."));
    const uint32_t logb = r32(sb + 0x18);
    if (logb > 6) return rd.bad(QStringLiteral("The filesystem block size is not one UnSpike can read."));
    rd.bs = 1024u << logb;
    if (r32(sb + 0x64) & 0x200) return rd.bad(QStringLiteral("The filesystem uses bigalloc, which UnSpike cannot repack."));
    rd.ipg = r32(sb + 0x28);
    const uint32_t rev = r32(sb + 0x4C);
    rd.isize = rev >= 1 ? r16(sb + 0x58) : 128;
    if (rd.isize < 128 || rd.ipg == 0 || rd.bs < 1024) return rd.bad(QStringLiteral("The filesystem superblock is not usable."));
    const uint32_t incompat = r32(sb + 0x60);
    const bool is64 = incompat & 0x80;
    rd.dsz = is64 ? r16(sb + 0xFE) : 32;
    if (rd.dsz < 32) return rd.bad(QStringLiteral("The filesystem group descriptor size is not usable."));
    rd.gdt = r32(sb + 0x14) + 1;
    rd.filetype = incompat & 0x2;
    part.nodes.clear();
    std::unordered_map<uint32_t, int> seen;
    if (readOne(rd, part.nodes, seen, 2) < 0) return false;
    part.aligned = rd.aligned;
    part.ext4 = true;
    return !part.nodes.empty();
}

// ---------------------------------------------------------------- logical bytes

bool copyLogical(const MapFile* img, const Node& n, uint64_t off, uint64_t len, uint8_t* dst) {
    if (len == 0) return true;
    if (!n.runs.empty()) {
        for (uint64_t done = 0; done < len;) {
            const uint64_t at = off + done;
            const Run* hit = nullptr;
            for (const Run& r : n.runs) {
                if (at >= r.off && at < r.off + r.len) {
                    hit = &r;
                    break;
                }
            }
            if (!hit) return false;
            const uint64_t inner = at - hit->off;
            const uint64_t take = std::min(len - done, hit->len - inner);
            if (hit->src == kHole) {
                memset(dst + done, 0, size_t(take));
            } else {
                const uint8_t* s = nullptr;
                if (!img || !img->slice(hit->src + inner, take, s)) return false;
                memcpy(dst + done, s, size_t(take));
            }
            done += take;
        }
        return true;
    }
    if (!n.chunks.empty()) {
        memset(dst, 0, size_t(len));
        for (const Chunk& c : n.chunks) {
            const uint64_t c0 = c.off;
            const uint64_t c1 = c.off + c.data.size();
            const uint64_t a0 = off;
            const uint64_t a1 = off + len;
            const uint64_t lo = std::max(c0, a0);
            const uint64_t hi = std::min(c1, a1);
            if (hi > lo) memcpy(dst + (lo - a0), c.data.data() + (lo - c0), size_t(hi - lo));
        }
        return true;
    }
    if (off + len < off || off + len > n.blob.size()) return false;
    memcpy(dst, n.blob.data() + off, size_t(len));
    return true;
}

uint8_t fileType(uint16_t mode) {
    switch (mode & 0xF000) {
    case 0x4000: return 2;
    case 0xA000: return 7;
    case 0x8000: return 1;
    case 0x2000: return 3;
    case 0x6000: return 4;
    case 0x1000: return 5;
    case 0xC000: return 6;
    default: return 0;
    }
}

bool blockIsHole(const Node& n, uint64_t blk, uint64_t size) {
    if (!n.blob.empty() || !n.chunks.empty()) {
        if (!n.chunks.empty()) {
            const uint64_t a = blk * kBs;
            const uint64_t b = std::min(a + kBs, size);
            for (uint64_t p = a; p < b;) {
                bool hole = true;
                uint64_t next = b;
                for (const Chunk& c : n.chunks) {
                    const uint64_t c1 = c.off + c.data.size();
                    if (p >= c.off && p < c1) return false;
                    if (c.off > p && c.off < next) next = c.off;
                }
                if (!hole) return false;
                if (next <= p) return false;
                p = next;
            }
            return true;
        }
        return false;
    }
    if (n.runs.empty()) return false;
    const uint64_t a = blk * kBs;
    const uint64_t b = std::min(a + kBs, size);
    for (uint64_t p = a; p < b;) {
        const Run* hit = nullptr;
        for (const Run& r : n.runs) {
            if (p >= r.off && p < r.off + r.len) {
                hit = &r;
                break;
            }
        }
        if (!hit) return false;
        if (hit->src != kHole) return false;
        p = hit->off + hit->len;
    }
    return true;
}

uint64_t logicalSize(const Node& n) {
    if (n.kind == Kind::Link) return n.link.size();
    if (!n.chunks.empty()) return n.size;
    if (!n.blob.empty() && n.kind != Kind::Dir) return n.blob.size();
    return n.size;
}

// ---------------------------------------------------------------- write ext4

bool buildDirBlob(std::vector<Node>& nodes, int idx, uint32_t parentIno, QString& err) {
    struct DE {
        uint32_t ino;
        uint8_t type;
        std::string name;
        int need = 0;
    };
    std::vector<DE> ents;
    auto add = [&](uint32_t ino, uint8_t type, const std::string& name) {
        if (name.size() > 255) return false;
        DE d;
        d.ino = ino;
        d.type = type;
        d.name = name;
        d.need = int((8 + name.size() + 3) & ~3u);
        if (d.need < 12) d.need = 12;
        ents.push_back(std::move(d));
        return true;
    };
    if (!add(nodes[idx].ino, 2, ".") || !add(parentIno, 2, "..")) {
        err = QStringLiteral("A directory name is too long.");
        return false;
    }
    for (const auto& [name, child] : nodes[idx].children) {
        if (child < 0 || child >= int(nodes.size())) {
            err = QStringLiteral("A directory entry is damaged.");
            return false;
        }
        if (!add(nodes[child].ino, fileType(nodes[child].mode), name)) {
            err = QStringLiteral("A directory name is too long.");
            return false;
        }
    }
    std::vector<std::vector<DE>> blocks;
    std::vector<DE> cur;
    int used = 0;
    for (auto& d : ents) {
        if (!cur.empty() && used + d.need > int(kBs)) {
            blocks.push_back(std::move(cur));
            cur.clear();
            used = 0;
        }
        used += d.need;
        cur.push_back(std::move(d));
    }
    if (!cur.empty()) blocks.push_back(std::move(cur));
    std::vector<uint8_t> blob;
    for (const auto& b : blocks) {
        const size_t origin = blob.size();
        blob.resize(origin + kBs, 0);
        int p = 0;
        for (size_t i = 0; i < b.size(); i++) {
            int rl = b[i].need;
            if (i + 1 == b.size()) rl = int(kBs) - p;
            uint8_t* e = blob.data() + origin + p;
            w32(e, b[i].ino);
            w16(e + 4, uint16_t(rl));
            e[6] = uint8_t(b[i].name.size());
            e[7] = b[i].type;
            memcpy(e + 8, b[i].name.data(), b[i].name.size());
            p += rl;
        }
    }
    nodes[idx].blob = std::move(blob);
    nodes[idx].runs.clear();
    nodes[idx].chunks.clear();
    nodes[idx].size = nodes[idx].blob.size();
    return true;
}

void genDirs(std::vector<Node>& nodes, int idx, uint32_t parentIno, QString& err, bool& ok) {
    if (!ok) return;
    if (!buildDirBlob(nodes, idx, parentIno, err)) {
        ok = false;
        return;
    }
    const uint32_t self = nodes[idx].ino;
    const auto children = nodes[idx].children;
    for (const auto& [name, child] : children) {
        Q_UNUSED(name);
        if (nodes[child].kind == Kind::Dir) genDirs(nodes, child, self, err, ok);
    }
}

void assignInodes(std::vector<Node>& nodes) {
    uint32_t next = 11;
    for (size_t i = 0; i < nodes.size(); i++) {
        nodes[i].ino = i == 0 ? 2 : next++;
        nodes[i].nlink = nodes[i].kind == Kind::Dir ? 2 : 0;
    }
    for (const Node& n : nodes) {
        if (n.kind != Kind::Dir) continue;
        for (const auto& [name, child] : n.children) {
            Q_UNUSED(name);
            if (nodes[child].kind == Kind::Dir) continue;
            nodes[child].nlink++;
        }
    }
    for (Node& n : nodes) {
        if (n.kind == Kind::Dir) {
            for (const auto& [name, child] : n.children) {
                Q_UNUSED(name);
                if (nodes[child].kind == Kind::Dir) n.nlink++;
            }
        } else if (n.nlink == 0) {
            n.nlink = 1;
        }
    }
}

bool planExtents(Node& n, QString& err) {
    n.outs.clear();
    memset(n.iblock, 0, sizeof n.iblock);
    if (n.kind == Kind::Link && n.link.size() < 60) return true;
    if (n.kind == Kind::Other) return true;
    const uint64_t size = n.kind == Kind::Dir ? n.blob.size() : logicalSize(n);
    n.size = size;
    if (size == 0) return true;
    const uint64_t nblk = (size + kBs - 1) / kBs;
    uint64_t b = 0;
    while (b < nblk) {
        if (blockIsHole(n, b, size)) {
            b++;
            continue;
        }
        const uint64_t s = b;
        while (b < nblk && b - s < 32768 && !blockIsHole(n, b, size)) b++;
        if (b == s) {
            err = QStringLiteral("A file's blocks could not be planned.");
            return false;
        }
        OutExt e;
        e.lblk = uint32_t(s);
        e.len = uint32_t(b - s);
        n.outs.push_back(e);
    }
    return true;
}

void putExtent(uint8_t* e, uint32_t lblk, uint32_t len, uint64_t pblk) {
    w32(e, lblk);
    w16(e + 4, uint16_t(len));
    w16(e + 6, uint16_t(pblk >> 32));
    w32(e + 8, uint32_t(pblk));
}

void putIndex(uint8_t* e, uint32_t lblk, uint32_t pblk) {
    w32(e, lblk);
    w32(e + 4, pblk);
    w16(e + 8, 0);
    w16(e + 10, 0);
}

void putHeader(uint8_t* h, uint16_t entries, uint16_t maxEntries, uint16_t depth) {
    w16(h, 0xF30A);
    w16(h + 2, entries);
    w16(h + 4, maxEntries);
    w16(h + 6, depth);
    w32(h + 8, 0);
}

bool buildTree(Node& n, std::vector<Extra>& extras, uint32_t& cursor, QString& err) {
    auto take = [&]() -> int {
        Extra e;
        e.pblk = cursor++;
        e.data.assign(kBs, 0);
        extras.push_back(std::move(e));
        return int(extras.size() - 1);
    };
    if (n.kind == Kind::Link && n.link.size() < 60) {
        memcpy(n.iblock, n.link.data(), n.link.size());
        return true;
    }
    if (n.outs.empty()) {
        if (n.size == 0 && n.kind != Kind::Dir) return true;
        putHeader(n.iblock, 0, kInodeExt, 0);
        return true;
    }
    if (n.outs.size() <= kInodeExt) {
        putHeader(n.iblock, uint16_t(n.outs.size()), kInodeExt, 0);
        for (size_t i = 0; i < n.outs.size(); i++) putExtent(n.iblock + 12 + i * 12, n.outs[i].lblk, n.outs[i].len, n.outs[i].pblk);
        return true;
    }
    const int leaves = divUp(uint32_t(n.outs.size()), kLeafMax);
    if (leaves > kInodeExt * kLeafMax) {
        err = QStringLiteral("A file is too fragmented to repack.");
        return false;
    }
    std::vector<int> leafId(leaves);
    std::vector<uint32_t> leafP(leaves);
    std::vector<uint32_t> leafL(leaves);
    for (int i = 0; i < leaves; i++) {
        leafId[i] = take();
        leafP[i] = extras[leafId[i]].pblk;
        const int begin = i * kLeafMax;
        const int count = std::min(kLeafMax, int(n.outs.size()) - begin);
        leafL[i] = n.outs[begin].lblk;
        putHeader(extras[leafId[i]].data.data(), uint16_t(count), kLeafMax, 0);
        for (int k = 0; k < count; k++) {
            const OutExt& e = n.outs[begin + k];
            putExtent(extras[leafId[i]].data.data() + 12 + k * 12, e.lblk, e.len, e.pblk);
        }
    }
    if (leaves <= kInodeExt) {
        putHeader(n.iblock, uint16_t(leaves), kInodeExt, 1);
        for (int i = 0; i < leaves; i++) putIndex(n.iblock + 12 + i * 12, leafL[i], leafP[i]);
        return true;
    }
    const int indexes = divUp(uint32_t(leaves), kLeafMax);
    if (indexes > kInodeExt) {
        err = QStringLiteral("A file is too fragmented to repack.");
        return false;
    }
    std::vector<int> idxId(indexes);
    std::vector<uint32_t> idxP(indexes);
    std::vector<uint32_t> idxL(indexes);
    for (int i = 0; i < indexes; i++) {
        idxId[i] = take();
        idxP[i] = extras[idxId[i]].pblk;
        const int begin = i * kLeafMax;
        const int count = std::min(kLeafMax, leaves - begin);
        idxL[i] = leafL[begin];
        putHeader(extras[idxId[i]].data.data(), uint16_t(count), kLeafMax, 1);
        for (int k = 0; k < count; k++) putIndex(extras[idxId[i]].data.data() + 12 + k * 12, leafL[begin + k], leafP[begin + k]);
    }
    putHeader(n.iblock, uint16_t(indexes), kInodeExt, 2);
    for (int i = 0; i < indexes; i++) putIndex(n.iblock + 12 + i * 12, idxL[i], idxP[i]);
    return true;
}

bool prepareExt4(Part& part, QString& err) {
    if (part.nodes.empty()) {
        err = QStringLiteral("An ext4 partition has no root directory.");
        return false;
    }
    assignInodes(part.nodes);
    bool ok = true;
    genDirs(part.nodes, 0, 2, err, ok);
    if (!ok) return false;
    for (Node& n : part.nodes) {
        if (n.kind == Kind::Link && n.link.size() >= 60) {
            n.blob.assign(n.link.begin(), n.link.end());
            n.runs.clear();
            n.chunks.clear();
            n.size = n.blob.size();
        }
        if (!planExtents(n, err)) return false;
    }
    uint32_t maxIno = 2;
    for (const Node& n : part.nodes) maxIno = std::max(maxIno, n.ino);
    part.groups = std::max(1u, divUp(maxIno, kIpG));
    const uint32_t gdtBlocks = std::max(1u, divUp(part.groups * 32, kBs));
    const uint32_t itable = kIpG * 256 / kBs;
    uint32_t cursor = 1 + gdtBlocks;
    part.tables.assign(part.groups, 0);
    for (uint32_t g = 0; g < part.groups; g++) {
        cursor += 2;  // bitmaps, kept so the image has a normal group header
        part.tables[g] = cursor;
        cursor += itable;
    }
    part.dataStart = (cursor + 15u) & ~15u;
    cursor = part.dataStart;
    auto alloc = [&](uint32_t lblk, uint32_t len) -> uint32_t {
        const uint32_t residue = lblk % 16u;
        uint32_t p = cursor;
        const uint32_t rem = p % 16u;
        if (rem != residue) p += (residue + 16u - rem) % 16u;
        cursor = p + len;
        return p;
    };
    for (Node& n : part.nodes) {
        for (OutExt& e : n.outs) {
            e.pblk = alloc(e.lblk, e.len);
            if (!alignedExtent(0, kBs, e.pblk, e.lblk)) {
                err = QStringLiteral("An extent could not be aligned to 64 KiB.");
                return false;
            }
        }
    }
    part.extras.clear();
    for (Node& n : part.nodes) {
        if (!buildTree(n, part.extras, cursor, err)) return false;
    }
    part.blocks = cursor + part.trailing;
    if (part.blocks < part.dataStart) part.blocks = part.dataStart;
    part.outSize = uint64_t(part.blocks) * kBs;
    return true;
}

bool writeAt(QFile& out, uint64_t at, const uint8_t* data, uint64_t len, QString& err) {
    if (len == 0) return true;
    if (!out.seek(qint64(at))) {
        err = QStringLiteral("Could not seek in the compact image.");
        return false;
    }
    uint64_t done = 0;
    while (done < len) {
        const qint64 n = out.write(reinterpret_cast<const char*>(data + done), qint64(std::min(len - done, uint64_t(1 << 20))));
        if (n <= 0) {
            err = QStringLiteral("Could not write the compact image.");
            return false;
        }
        done += uint64_t(n);
    }
    return true;
}

bool writeLogical(QFile& out, const MapFile* img, const Node& n, uint64_t fileOff, uint64_t len, uint64_t dest, Job& job,
                  uint64_t imageBytes, QString& err) {
    std::vector<uint8_t> buf(1 << 20);
    uint64_t done = 0;
    while (done < len) {
        if (job.stop()) {
            err = QStringLiteral("Cancelled.");
            return false;
        }
        const uint64_t take = std::min(len - done, uint64_t(buf.size()));
        if (!copyLogical(img, n, fileOff + done, take, buf.data())) {
            err = QStringLiteral("A file could not be copied.");
            return false;
        }
        if (!writeAt(out, dest + done, buf.data(), take, err)) return false;
        done += take;
        job.progress(std::min(imageBytes, dest + done), imageBytes);
    }
    return true;
}

bool writeExt4(QFile& out, const MapFile* img, Part& part, Job& job, uint64_t imageBytes, QString& err) {
    const uint64_t origin = part.outOff;
    if ((origin % kGran) != 0) {
        err = QStringLiteral("A partition is not aligned to 64 KiB.");
        return false;
    }
    std::vector<uint8_t> block0(kBs, 0);
    uint8_t* sb = block0.data() + 1024;
    w32(sb + 0x00, part.groups * kIpG);
    w32(sb + 0x04, part.blocks);
    w32(sb + 0x0C, part.trailing);
    w32(sb + 0x10, part.groups * kIpG - uint32_t(part.nodes.size()) - 10);
    w32(sb + 0x14, 0);
    w32(sb + 0x18, 2);
    w32(sb + 0x1C, 2);
    w32(sb + 0x20, kBpG);
    w32(sb + 0x24, kBpG);
    w32(sb + 0x28, kIpG);
    w16(sb + 0x38, 0xEF53);
    w16(sb + 0x3A, 1);
    w32(sb + 0x4C, 1);
    w32(sb + 0x54, 11);
    w16(sb + 0x58, 256);
    w32(sb + 0x60, 0x2 | 0x40);
    w32(sb + 0x64, 0x1 | 0x2);
    if (!writeAt(out, origin, block0.data(), block0.size(), err)) return false;

    const uint32_t gdtBlocks = std::max(1u, divUp(part.groups * 32, kBs));
    std::vector<uint8_t> gdt(size_t(gdtBlocks) * kBs, 0);
    const uint32_t itable = kIpG * 256 / kBs;
    uint32_t cursor = 1 + gdtBlocks;
    for (uint32_t g = 0; g < part.groups; g++) {
        uint8_t* d = gdt.data() + g * 32;
        w32(d + 0, cursor++);
        w32(d + 4, cursor++);
        w32(d + 8, part.tables[g]);
        cursor = part.tables[g] + itable;
    }
    if (!writeAt(out, origin + kBs, gdt.data(), gdt.size(), err)) return false;

    for (uint32_t g = 0; g < part.groups; g++) {
        std::vector<uint8_t> table(size_t(itable) * kBs, 0);
        for (const Node& n : part.nodes) {
            const uint32_t gg = (n.ino - 1) / kIpG;
            if (gg != g) continue;
            const uint32_t index = (n.ino - 1) % kIpG;
            uint8_t* in = table.data() + size_t(index) * 256;
            w16(in + 0, n.mode);
            w16(in + 2, n.uid);
            w32(in + 4, uint32_t(n.size));
            w32(in + 8, n.mtime);
            w32(in + 12, n.mtime);
            w32(in + 16, n.mtime);
            w16(in + 24, n.gid);
            w16(in + 26, n.nlink);
            uint32_t blocks512 = 0;
            for (const OutExt& e : n.outs) blocks512 += e.len * (kBs / 512);
            w32(in + 28, blocks512);
            uint32_t flags = 0;
            if (!(n.kind == Kind::Link && n.link.size() < 60) && (n.kind == Kind::Dir || n.size > 0 || !n.outs.empty()))
                flags = 0x80000;
            if (n.kind == Kind::Other || (n.kind == Kind::File && n.size == 0)) flags = 0;
            w32(in + 32, flags);
            memcpy(in + 40, n.iblock, 60);
            w32(in + 108, uint32_t(n.size >> 32));
        }
        if (!writeAt(out, origin + uint64_t(part.tables[g]) * kBs, table.data(), table.size(), err)) return false;
    }

    std::vector<uint8_t> zeros(kBs, 0);
    for (const Node& n : part.nodes) {
        const uint64_t size = n.kind == Kind::Dir ? n.blob.size() : logicalSize(n);
        for (const OutExt& e : n.outs) {
            if (!alignedExtent(origin, kBs, e.pblk, e.lblk)) {
                err = QStringLiteral("An extent is not aligned to 64 KiB.");
                return false;
            }
            const uint64_t fileOff = uint64_t(e.lblk) * kBs;
            const uint64_t span = uint64_t(e.len) * kBs;
            const uint64_t logical = std::min(span, size - fileOff);
            const uint64_t dest = origin + uint64_t(e.pblk) * kBs;
            if (!writeLogical(out, img, n, fileOff, logical, dest, job, imageBytes, err)) return false;
            uint64_t pad = span - logical;
            uint64_t at = dest + logical;
            while (pad) {
                const uint64_t take = std::min(pad, uint64_t(zeros.size()));
                if (!writeAt(out, at, zeros.data(), take, err)) return false;
                pad -= take;
                at += take;
            }
        }
    }
    for (const Extra& e : part.extras) {
        if (!writeAt(out, origin + uint64_t(e.pblk) * kBs, e.data.data(), e.data.size(), err)) return false;
    }
    if (part.trailing) {
        std::vector<uint8_t> mark(kBs, 0xA5);
        const uint32_t start = part.blocks - part.trailing;
        for (uint32_t i = 0; i < part.trailing; i++) {
            if (job.stop()) {
                err = QStringLiteral("Cancelled.");
                return false;
            }
            if (!writeAt(out, origin + uint64_t(start + i) * kBs, mark.data(), mark.size(), err)) return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------- disk

struct Disk {
    std::vector<Part> parts;
};

bool readDisk(const MapFile& img, Disk& disk, QString& err) {
    disk.parts.clear();
    if (img.size() < 512) {
        err = QStringLiteral("The card image is too small.");
        return false;
    }
    const uint8_t* mbr = nullptr;
    if (!img.slice(0, 512, mbr)) return false;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) {
        err = QStringLiteral("The card image has no partition table.");
        return false;
    }
    for (int slot = 1; slot <= 4; slot++) {
        const uint8_t* pe = mbr + 446 + (slot - 1) * 16;
        const uint8_t type = pe[4];
        const uint64_t base = uint64_t(r32(pe + 8)) * 512;
        const uint64_t sz = uint64_t(r32(pe + 12)) * 512;
        if (type == 0 || sz == 0) continue;
        // Stern's cards end with an extended partition (two small logical ones).
        // UnSpike reads primary partitions only (lowerfs: 1 to 4; roms.ini uses
        // 1 to 3), so the compact image leaves it out.
        if (type == 0x05 || type == 0x0F || type == 0x85) continue;
        if (base < 512 || base + sz < base || base + sz > img.size()) {
            err = QStringLiteral("A partition does not fit in the card image.");
            return false;
        }
        Part part;
        part.slot = slot;
        part.type = type;
        part.srcOff = base;
        part.srcSize = sz;
        const uint8_t* magic = nullptr;
        const bool looks = img.slice(base + 1024 + 0x38, 2, magic) && r16(magic) == 0xEF53;
        if (looks) {
            if (!readExt4(img, base, sz, part, err)) return false;
        } else {
            part.ext4 = false;
            part.rawFromImage = true;
        }
        disk.parts.push_back(std::move(part));
    }
    if (disk.parts.empty()) {
        err = QStringLiteral("The card image has no partitions.");
        return false;
    }
    return true;
}

uint64_t place(Disk& disk) {
    uint64_t cursor = kMeg;
    std::vector<Part*> order;
    for (Part& p : disk.parts) order.push_back(&p);
    std::sort(order.begin(), order.end(), [](const Part* a, const Part* b) {
        if (a->srcOff && b->srcOff) return a->srcOff < b->srcOff;
        return a->slot < b->slot;
    });
    for (Part* p : order) {
        cursor = (cursor + kMeg - 1) & ~(kMeg - 1);
        p->outOff = cursor;
        if (!p->ext4) p->outSize = p->rawFromImage ? p->srcSize : p->raw.size();
        cursor += p->outSize;
    }
    return cursor;
}

bool writeDisk(const QString& path, Disk& disk, const MapFile* img, Job& job, QString& err) {
    for (Part& p : disk.parts) {
        if (!p.ext4) continue;
        if (!prepareExt4(p, err)) return false;
    }
    const uint64_t bytes = place(disk);
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        err = QStringLiteral("Could not create the compact image.");
        return false;
    }
    if (!out.resize(qint64(bytes))) {
        err = QStringLiteral("Could not size the compact image.");
        return false;
    }
    std::vector<uint8_t> mbr(512, 0);
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    for (const Part& p : disk.parts) {
        if (p.outSize / 512 > 0xFFFFFFFFULL || p.outOff / 512 > 0xFFFFFFFFULL) {
            err = QStringLiteral("The compact image is too large for its partition table.");
            return false;
        }
        uint8_t* pe = mbr.data() + 446 + (p.slot - 1) * 16;
        pe[4] = p.ext4 ? 0x83 : p.type;
        pe[5] = 0xFE;
        pe[6] = 0xFF;
        pe[7] = 0xFF;
        w32(pe + 8, uint32_t(p.outOff / 512));
        w32(pe + 12, uint32_t(p.outSize / 512));
    }
    if (!writeAt(out, 0, mbr.data(), mbr.size(), err)) return false;
    for (Part& p : disk.parts) {
        if (job.stop()) {
            err = QStringLiteral("Cancelled.");
            return false;
        }
        if (p.ext4) {
            if (!writeExt4(out, img, p, job, bytes, err)) return false;
            continue;
        }
        if (p.rawFromImage) {
            const uint8_t* s = nullptr;
            if (!img || !img->slice(p.srcOff, p.srcSize, s)) {
                err = QStringLiteral("A partition could not be copied.");
                return false;
            }
            if (!writeAt(out, p.outOff, s, p.srcSize, err)) return false;
        } else if (!writeAt(out, p.outOff, p.raw.data(), p.raw.size(), err)) {
            return false;
        }
        job.progress(p.outOff + p.outSize, bytes);
    }
    out.close();
    return true;
}

QString cmpNodes(const MapFile& aImg, const Node& a, const MapFile& bImg, const Node& b, const std::vector<Node>& as,
                 const std::vector<Node>& bs, std::map<int, int>& paired, int ia, int ib, const std::string& path) {
    const QString at = QString::fromStdString(path.empty() ? std::string("/") : path);
    auto it = paired.find(ia);
    if (it != paired.end())
        return it->second == ib ? QString() : QStringLiteral("%1: a hard link no longer points at the same file.").arg(at);
    paired[ia] = ib;
    // a directory's size is its entry blocks', which the repack lays out anew
    // (4 KiB blocks where the root partition has 1 KiB ones): not compared
    if (a.kind != b.kind || a.mode != b.mode || a.uid != b.uid || a.gid != b.gid || a.mtime != b.mtime ||
        (a.kind != Kind::Dir && a.size != b.size))
        return QStringLiteral("%1: mode, owner, time or size changed (mode %2/%3, size %4/%5).")
            .arg(at)
            .arg(a.mode, 0, 8)
            .arg(b.mode, 0, 8)
            .arg(a.size)
            .arg(b.size);
    if (a.kind == Kind::Link && a.link != b.link) return QStringLiteral("%1: a symbolic link changed.").arg(at);
    if (a.kind == Kind::File || (a.kind == Kind::Link && a.size >= 60)) {
        std::vector<uint8_t> ba(1 << 20), bb(1 << 20);
        for (uint64_t off = 0; off < a.size;) {
            const uint64_t n = std::min(a.size - off, uint64_t(ba.size()));
            if (!copyLogical(&aImg, a, off, n, ba.data()) || !copyLogical(&bImg, b, off, n, bb.data()) ||
                memcmp(ba.data(), bb.data(), size_t(n)) != 0)
                return QStringLiteral("%1: the file's bytes changed.").arg(at);
            off += n;
        }
    }
    if (a.kind != Kind::Dir) return {};
    if (a.children.size() != b.children.size()) return QStringLiteral("%1: the directory gained or lost an entry.").arg(at);
    std::map<std::string, int> bb;
    for (const auto& [name, child] : b.children) bb[name] = child;
    for (const auto& [name, child] : a.children) {
        auto f = bb.find(name);
        if (f == bb.end()) return QStringLiteral("%1/%2: missing.").arg(at, QString::fromStdString(name));
        const QString e = cmpNodes(aImg, as[child], bImg, bs[f->second], as, bs, paired, child, f->second, path + "/" + name);
        if (!e.isEmpty()) return e;
    }
    return {};
}

QString compareDisks(const MapFile& aImg, const Disk& a, const MapFile& bImg, const Disk& b) {
    if (a.parts.size() != b.parts.size()) return QStringLiteral("The partition count changed.");
    for (size_t i = 0; i < a.parts.size(); i++) {
        const Part& pa = a.parts[i];
        const Part& pb = b.parts[i];
        if (pa.slot != pb.slot || pa.ext4 != pb.ext4) return QStringLiteral("A partition moved or changed type.");
        if (!pa.ext4) {
            const uint8_t *sa = nullptr, *sb = nullptr;
            const uint64_t na = pa.rawFromImage ? pa.srcSize : pa.raw.size();
            const uint64_t nb = pb.rawFromImage ? pb.srcSize : pb.raw.size();
            if (na != nb) return QStringLiteral("The boot partition changed size.");
            if (pa.rawFromImage) {
                if (!aImg.slice(pa.srcOff, na, sa)) return QStringLiteral("The boot partition could not be read.");
            } else sa = pa.raw.data();
            if (pb.rawFromImage) {
                if (!bImg.slice(pb.srcOff, nb, sb)) return QStringLiteral("The boot partition could not be read.");
            } else sb = pb.raw.data();
            if (memcmp(sa, sb, size_t(na)) != 0) return QStringLiteral("The boot partition changed.");
            continue;
        }
        if (pa.nodes.empty() || pb.nodes.empty()) return QStringLiteral("A partition lost its root directory.");
        std::map<int, int> paired;
        const QString e = cmpNodes(aImg, pa.nodes[0], bImg, pb.nodes[0], pa.nodes, pb.nodes, paired, 0, 0, "");
        if (!e.isEmpty()) return QStringLiteral("Partition %1, %2").arg(pa.slot).arg(e);
        if (!pb.aligned) return QStringLiteral("An extent is not aligned to 64 KiB.");
    }
    return {};
}

bool repackMapped(const MapFile& src, const QString& dest, Job& job, QString& err) {
    Disk disk;
    if (!readDisk(src, disk, err)) return false;
    for (Part& p : disk.parts) p.trailing = 0;
    return writeDisk(dest, disk, &src, job, err);
}

QString hashFile(const QString& path, quint64 size, const std::atomic<bool>& cancel, Job& job) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash md5(QCryptographicHash::Md5);
    quint64 done = 0;
    while (!f.atEnd()) {
        if (cancel.load()) return {};
        const QByteArray chunk = f.read(8 << 20);
        if (chunk.isEmpty()) break;
        md5.addData(chunk);
        done += quint64(chunk.size());
        job.progress(done, size);
    }
    if (size && done != size) return {};
    return QString::fromLatin1(md5.result().toHex());
}

}  // namespace

bool isBackupName(const QString& name) { return name.endsWith(QLatin1String(".original"), Qt::CaseInsensitive); }

QString backupSibling(const QString& path) { return path + QStringLiteral(".original"); }

QString withoutBackupSuffix(const QString& path) { return isBackupName(path) ? path.left(path.size() - 9) : path; }

bool restoreOriginal(const QString& backupPath, QString& err) {
    if (!isBackupName(backupPath)) {
        err = QStringLiteral("This is not an original card image.");
        return false;
    }
    const QString dest = withoutBackupSuffix(backupPath);
    if (QFileInfo::exists(dest)) {
        err = QStringLiteral("A file with the original name is already there.");
        return false;
    }
    QFile::remove(dest + QStringLiteral(".part"));
    if (!QFile::rename(backupPath, dest)) {
        err = QStringLiteral("Could not restore the original name.");
        return false;
    }
    return true;
}

bool slimCard(const QString& path, const QString& expectMd5, quint64 expectSize, const std::atomic<bool>& cancel,
              const SlimReport& report, quint64& before, quint64& after, QString& err) {
    Job job;
    job.cancel = &cancel;
    job.report = report;
    before = 0;
    after = 0;
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        err = QStringLiteral("The card image is not there.");
        return false;
    }
    if (isBackupName(info.fileName())) {
        err = QStringLiteral("Choose the card image, not its .original copy.");
        return false;
    }
    if (QFileInfo::exists(backupSibling(path))) {
        err = QStringLiteral("This card is already compressed.");
        return false;
    }
    before = quint64(info.size());
    if (before != expectSize) {
        err = QStringLiteral("This file is not the size of a card UnSpike knows.");
        return false;
    }
    job.setPhase(SlimPhase::Check);
    if (job.stop()) {
        err = QStringLiteral("Cancelled.");
        return false;
    }
    const QString md5 = hashFile(path, before, cancel, job);
    if (job.stop()) {
        err = QStringLiteral("Cancelled.");
        return false;
    }
    if (md5.isEmpty()) {
        err = QStringLiteral("The card image could not be read.");
        return false;
    }
    if (md5.compare(expectMd5, Qt::CaseInsensitive) != 0) {
        err = QStringLiteral("This is not the card UnSpike knows.");
        return false;
    }
    job.note(QStringLiteral("MD5 matches."));

    job.setPhase(SlimPhase::Read);
    if (job.stop()) {
        err = QStringLiteral("Cancelled.");
        return false;
    }
    MapFile src;
    if (!src.open(path, err)) return false;
    Disk planned;
    if (!readDisk(src, planned, err)) return false;
    for (Part& p : planned.parts) p.trailing = 0;
    for (Part& p : planned.parts) {
        if (p.ext4 && !prepareExt4(p, err)) return false;
    }
    after = place(planned);
    src.close();
    // prepareExt4 filled extent pointers; writeDisk prepares again from the file. Drop that work.
    job.note(QStringLiteral("Compact image will be %1 (this file is %2).").arg(human(after), human(before)));
    const QStorageInfo store(info.absolutePath());
    if (store.isValid() && store.bytesAvailable() >= 0 && quint64(store.bytesAvailable()) < after) {
        err = QStringLiteral("Not enough free space: the compact image needs %1 and the disk has %2.")
                  .arg(human(after), human(quint64(store.bytesAvailable())));
        return false;
    }

    const QString orig = backupSibling(path);
    const QString part = path + QStringLiteral(".part");
    QFile::remove(part);
    job.setPhase(SlimPhase::Rename);
    if (job.stop()) {
        err = QStringLiteral("Cancelled.");
        return false;
    }
    if (!QFile::rename(path, orig)) {
        err = QStringLiteral("Could not rename the original.");
        return false;
    }
    job.note(QStringLiteral("Kept the original as %1.").arg(QFileInfo(orig).fileName()));

    auto rollback = [&]() {
        QFile::remove(part);
        if (!QFileInfo::exists(path) && !QFile::rename(orig, path))
            err = QStringLiteral("The original is still named %1; it could not be renamed back.").arg(QFileInfo(orig).fileName());
    };

    job.setPhase(SlimPhase::Write);
    if (job.stop()) {
        err = QStringLiteral("Cancelled.");
        rollback();
        return false;
    }
    MapFile renamed;
    if (!renamed.open(orig, err) || !repackMapped(renamed, part, job, err)) {
        renamed.close();
        if (err.isEmpty()) err = QStringLiteral("Could not write the compact image.");
        rollback();
        return false;
    }
    renamed.close();

    job.setPhase(SlimPhase::Verify);
    if (job.stop()) {
        err = QStringLiteral("Cancelled.");
        rollback();
        return false;
    }
    MapFile a, b;
    QString cmp;
    if (!a.open(orig, err) || !b.open(part, err)) {
        a.close();
        b.close();
        rollback();
        return false;
    }
    Disk da, db;
    if (!readDisk(a, da, err) || !readDisk(b, db, err)) cmp = err;
    else cmp = compareDisks(a, da, b, db);
    a.close();
    b.close();
    if (!cmp.isEmpty()) {
        err = cmp;
        rollback();
        return false;
    }
    job.note(QStringLiteral("Every file matches the original."));

    if (!QFile::rename(part, path)) {
        err = QStringLiteral("Could not put the compact image in place.");
        rollback();
        return false;
    }
    job.setPhase(SlimPhase::Done);
    job.note(QStringLiteral("Was %1, now %2.").arg(human(before), human(after)));
    return true;
}

QString slimSelfCheck(const QString& workDir) {
    QDir().mkpath(workDir);
    const QString rawPath = QDir(workDir).filePath(QStringLiteral("card.raw"));
    const QString slimPath = QDir(workDir).filePath(QStringLiteral("card.slim"));
    QFile::remove(rawPath);
    QFile::remove(slimPath);

    Disk sample;
    Part fat;
    fat.slot = 1;
    fat.type = 0x0E;
    fat.raw.assign(8192, 0);
    for (size_t i = 0; i < fat.raw.size(); i++) fat.raw[i] = uint8_t(i);
    fat.raw[1024] = 0;
    fat.raw[1025] = 0;
    sample.parts.push_back(std::move(fat));

    auto make = [](Kind k, uint16_t mode) {
        Node n;
        n.kind = k;
        n.mode = mode;
        n.uid = 1;
        n.gid = 2;
        n.mtime = 1700000000;
        return n;
    };
    Part root;
    root.slot = 2;
    root.type = 0x83;
    root.ext4 = true;
    root.nodes.push_back(make(Kind::Dir, 0x41ED));
    {
        Node f = make(Kind::File, 0x81A4);
        const char* text = "hello";
        f.blob.assign(text, text + 5);
        f.size = f.blob.size();
        root.nodes.push_back(std::move(f));
        root.nodes[0].children.push_back({"hello.txt", 1});
    }
    {
        Node d = make(Kind::Dir, 0x41ED);
        root.nodes.push_back(std::move(d));
        root.nodes[0].children.push_back({"dir", 2});
    }
    {
        Node wide = make(Kind::File, 0x81A4);
        wide.blob.resize(1114112);
        for (size_t i = 0; i < wide.blob.size(); i++) wide.blob[i] = uint8_t(i * 17 + 3);
        wide.size = wide.blob.size();
        root.nodes.push_back(std::move(wide));
        root.nodes[2].children.push_back({"wide.bin", 3});
    }
    {
        Node hole = make(Kind::File, 0x81A4);
        hole.size = 9 * 4096;
        for (int i = 0; i < 5; i++) {
            Chunk c;
            c.off = uint64_t(i * 2) * 4096;
            c.data.assign(4096, uint8_t(0x40 + i));
            hole.chunks.push_back(std::move(c));
        }
        root.nodes.push_back(std::move(hole));
        root.nodes[2].children.push_back({"holes.bin", 4});
    }
    {
        Node link = make(Kind::Link, 0xA1FF);
        link.link = "hello.txt";
        link.size = link.link.size();
        root.nodes.push_back(std::move(link));
        root.nodes[2].children.push_back({"link", 5});
    }
    root.nodes[2].children.push_back({"again.txt", 1});
    {
        Node fifo = make(Kind::Other, 0x11A4);
        root.nodes.push_back(std::move(fifo));
        root.nodes[0].children.push_back({"pipe", 6});
    }
    sample.parts.push_back(std::move(root));

    Part games;
    games.slot = 3;
    games.type = 0x83;
    games.ext4 = true;
    games.trailing = 4096;  // 16 MB of free blocks the repack must drop
    games.nodes.push_back(make(Kind::Dir, 0x41ED));
    {
        Node f = make(Kind::File, 0x81A4);
        f.blob.assign(100000, 0x5A);
        f.size = f.blob.size();
        games.nodes.push_back(std::move(f));
        games.nodes[0].children.push_back({"asset.bin", 1});
    }
    sample.parts.push_back(std::move(games));

    Job quiet;
    QString err;
    if (!writeDisk(rawPath, sample, nullptr, quiet, err)) return QStringLiteral("sample: %1").arg(err);
    const quint64 rawSize = quint64(QFileInfo(rawPath).size());
    {  // slot 4: an extended partition, as Stern's cards have; the repack leaves it out
        QFile f(rawPath);
        if (!f.open(QIODevice::ReadWrite) || !f.seek(446 + 3 * 16)) return QStringLiteral("Could not edit the sample.");
        uint8_t pe[16] = {};
        pe[4] = 0x0F;
        w32(pe + 8, 2048);
        w32(pe + 12, 2048);
        if (f.write(reinterpret_cast<const char*>(pe), 16) != 16) return QStringLiteral("Could not edit the sample.");
    }

    MapFile rawMap;
    if (!rawMap.open(rawPath, err)) return err;
    Disk readBack;
    if (!readDisk(rawMap, readBack, err)) return QStringLiteral("read sample: %1").arg(err);
    if (!writeDisk(slimPath, readBack, &rawMap, quiet, err)) return QStringLiteral("repack: %1").arg(err);
    rawMap.close();

    MapFile a, b;
    if (!a.open(rawPath, err) || !b.open(slimPath, err)) return err;
    Disk da, db;
    if (!readDisk(a, da, err) || !readDisk(b, db, err)) return err;
    const QString cmp = compareDisks(a, da, b, db);
    a.close();
    b.close();
    if (!cmp.isEmpty()) return QStringLiteral("compare: %1").arg(cmp);
    const quint64 slimSize = quint64(QFileInfo(slimPath).size());
    if (slimSize + (8 << 20) >= rawSize)
        return QStringLiteral("repack did not shrink the image (%1 -> %2).").arg(rawSize).arg(slimSize);

    const QString live = QDir(workDir).filePath(QStringLiteral("live.raw"));
    QFile::remove(live);
    QFile::remove(live + QStringLiteral(".original"));
    QFile::remove(live + QStringLiteral(".part"));
    if (!QFile::copy(rawPath, live)) return QStringLiteral("Could not copy the sample.");
    QCryptographicHash md5(QCryptographicHash::Md5);
    {
        QFile f(live);
        if (!f.open(QIODevice::ReadOnly)) return QStringLiteral("Could not hash the sample.");
        md5.addData(&f);
    }
    const QString sum = QString::fromLatin1(md5.result().toHex());
    const quint64 liveSize = quint64(QFileInfo(live).size());

    std::atomic<bool> cancel{false};
    quint64 before = 0, after = 0;
    QString bad;
    if (slimCard(live, QStringLiteral("0123456789abcdef0123456789abcdef"), liveSize, cancel, {}, before, after, bad))
        return QStringLiteral("A wrong MD5 was accepted.");
    if (!QFileInfo::exists(live) || QFileInfo::exists(backupSibling(live)))
        return QStringLiteral("A rejected card was renamed.");

    int writes = 0;
    SlimReport stopOnWrite = [&](SlimPhase phase, quint64, quint64, const QString&) {
        if (phase == SlimPhase::Write) {
            writes++;
            cancel.store(true);
        }
    };
    QString cancelled;
    if (slimCard(live, sum, liveSize, cancel, stopOnWrite, before, after, cancelled))
        return QStringLiteral("A cancelled compress reported success.");
    if (!QFileInfo::exists(live) || QFileInfo::exists(backupSibling(live)) || QFileInfo::exists(live + QStringLiteral(".part")))
        return QStringLiteral("Cancel did not restore the original name (%1).").arg(cancelled);
    if (quint64(QFileInfo(live).size()) != liveSize) return QStringLiteral("Cancel changed the original.");
    if (writes < 1) return QStringLiteral("Cancel never reached the write step.");

    cancel.store(false);
    QString okErr;
    if (!slimCard(live, sum, liveSize, cancel, {}, before, after, okErr)) return QStringLiteral("compress: %1").arg(okErr);
    if (!QFileInfo::exists(backupSibling(live)) || !isBackupName(QFileInfo(backupSibling(live)).fileName()))
        return QStringLiteral("The original was not kept as .original.");
    if (after + (8 << 20) >= before) return QStringLiteral("slimCard did not shrink the image.");
    MapFile orig, compact;
    if (!orig.open(backupSibling(live), err) || !compact.open(live, err)) return err;
    Disk dOrig, dCompact;
    if (!readDisk(orig, dOrig, err) || !readDisk(compact, dCompact, err)) return err;
    const QString again = compareDisks(orig, dOrig, compact, dCompact);
    orig.close();
    compact.close();
    if (!again.isEmpty()) return QStringLiteral("slimCard output: %1").arg(again);

    QFile::remove(live);
    QString restored;
    if (!restoreOriginal(backupSibling(live), restored)) return restored;
    if (!QFileInfo::exists(live) || QFileInfo::exists(backupSibling(live))) return QStringLiteral("Restore did not put the original name back.");
    if (quint64(QFileInfo(live).size()) != liveSize) return QStringLiteral("Restore changed the file.");
    return {};
}

}  // namespace unspike::rom
