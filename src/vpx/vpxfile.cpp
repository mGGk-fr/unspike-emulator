// vpxfile.cpp - see vpxfile.h. A port of spike2-vpx's vpxfile.py (MIT).
//
// WHAT VPX HASHES (file version >= 1000; pintable.cpp LoadGameFromStorage,
// BiffReader.cpp, BiffWriter.cpp - as vpxfile.py documents them):
//
//   "Visual Pinball"                       the 14-byte key, first
//   GameStg/Version                        4 bytes
//   TableInfo/TableName, AuthorName, TableVersion, ReleaseDate, AuthorEmail,
//     AuthorWebSite, TableBlurb, TableDescription, TableRules
//                                          raw bytes, each only if present
//   TableInfo/Screenshot                   raw bytes, if present
//   GameStg/CustomInfoTags                 BIFF records (rule below)
//   TableInfo/<each custom tag>            raw bytes
//   GameStg/GameData                       BIFF records
//   GameStg/Collection0..n-1               BIFF records
//
// BIFF rule: each record is [u32 size][4-char tag][payload]; the size is never
// hashed, the tag is, the payload is - except CODE, whose record is
// [u32 4]["CODE"] followed by [u32 len][script] and only the script text is
// hashed. ENDB's tag is hashed and ends the object. GameItems, images, sounds
// and fonts are not hashed at all.
//
// verify() on an untouched table proves the rule: its digest equals its MAC.
#include "vpxfile.h"

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>

#include <algorithm>
#include <cstdarg>
#include <cstring>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ole32.lib")

namespace unspike::vpx {
namespace {

uint32_t u32_at(const Bytes& d, size_t o) {
    uint32_t v;
    memcpy(&v, d.data() + o, 4);
    return v;
}
Bytes u32_bytes(uint32_t v) { return Bytes(reinterpret_cast<const char*>(&v), 4); }

// all records from `start` without stopping at ENDB
std::vector<std::pair<Record, size_t>> records_no_stop(const Bytes& data, size_t start) {
    std::vector<std::pair<Record, size_t>> out;
    size_t i = start;
    const size_t n = data.size();
    while (i + 8 <= n) {
        const uint32_t size = u32_at(data, i);
        Record r;
        r.tag = data.substr(i + 4, 4);
        if (size >= 4 && i + 4 + size <= n) r.payload = data.substr(i + 8, size - 4);
        else if (size >= 4) r.payload = data.substr(i + 8);
        out.push_back({r, i});
        if (size < 4) break;
        i += 4 + size;
    }
    return out;
}

struct Md2 {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    bool ok = false;
    Md2() {
        ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_MD2_ALGORITHM, nullptr, 0) == 0 &&
             BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0;
    }
    ~Md2() {
        if (h) BCryptDestroyHash(h);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
    void update(const void* p, size_t n) {
        if (ok && n) BCryptHashData(h, PUCHAR(p), ULONG(n), 0);
    }
    void update(const Bytes& b) { update(b.data(), b.size()); }
    Bytes digest() {
        unsigned char d[16] = {};
        if (ok) BCryptFinishHash(h, d, 16, 0);
        return Bytes(reinterpret_cast<char*>(d), 16);
    }
};

// a BIFF object into the digest exactly as BiffReader does
void biff_hash(Md2& md, const Bytes& data) {
    for (auto& r : biff_records(data)) {
        md.update(r.tag);
        if (r.tag == "ENDB") return;
        if (r.tag == "CODE") md.update(r.payload.data() + 4, r.payload.size() - 4);
        else md.update(r.payload);
    }
}

// --- structured storage ---------------------------------------------------
struct Com {
    bool own;
    Com() : own(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {}
    ~Com() { if (own) CoUninitialize(); }
};

bool read_stream(IStorage* stg, const wchar_t* name, Bytes& out) {
    IStream* s = nullptr;
    if (FAILED(stg->OpenStream(name, nullptr, STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &s))) return false;
    STATSTG st{};
    s->Stat(&st, STATFLAG_NONAME);
    out.resize(size_t(st.cbSize.QuadPart));
    ULONG got = 0;
    const HRESULT hr = out.empty() ? S_OK : s->Read(out.data(), ULONG(out.size()), &got);
    s->Release();
    if (FAILED(hr) || got != out.size()) { out.clear(); return false; }
    return true;
}

std::string narrow_ascii(const wchar_t* w) {
    std::string s;
    for (; *w; w++) s += *w < 128 ? char(*w) : '?';
    return s;
}
std::wstring widen_ascii(const std::string& s) { return std::wstring(s.begin(), s.end()); }

const char* const kInfoHashed[] = {"TableName", "AuthorName", "TableVersion", "ReleaseDate", "AuthorEmail",
                                   "AuthorWebSite", "TableBlurb", "TableDescription", "TableRules"};
const char* const kItemTypes[] = {"Wall", "Flipper", "Timer", "Plunger", "Textbox", "Bumper", "Trigger", "Light",
                                  "Kicker", "Decal", "Gate", "Spinner", "Ramp", "Table", "LightCenter", "DragPoint",
                                  "Collection", "DispReel", "LightSeq", "Primitive", "Flasher", "Rubber",
                                  "HitTarget", "Light2", "PartGroup"};
}  // namespace

// ---------------------------------------------------------------- BIFF ----
std::vector<Record> biff_records(const Bytes& data, size_t start) {
    std::vector<Record> out;
    size_t i = start;
    const size_t n = data.size();
    while (i + 8 <= n) {
        const uint32_t size = u32_at(data, i);
        Record r;
        r.tag = data.substr(i + 4, 4);
        if (r.tag == "CODE" && size == 4 && i + 12 <= n) {
            // the script follows OUTSIDE the record: [u32 len][text]
            const uint32_t clen = u32_at(data, i + 8);
            r.payload = data.substr(i + 8, 4 + size_t(clen));
            out.push_back(r);
            i += 12 + size_t(clen);
            continue;
        }
        if (size < 4) break;
        r.payload = data.substr(i + 8, size - 4);
        out.push_back(r);
        i += 4 + size;
        if (r.tag == "ENDB") break;
    }
    return out;
}

std::vector<Record> item_records(const Bytes& data, size_t start) {
    std::vector<Record> out;
    int depth = 0;
    for (auto& [r, off] : records_no_stop(data, start)) {
        out.push_back(r);
        if (r.tag == "DPNT") depth++;
        else if (r.tag == "ENDB") {
            if (depth == 0) break;
            depth--;
        }
    }
    return out;
}

Bytes biff_record(const std::string& tag, const Bytes& payload) {
    if (tag == "CODE") return u32_bytes(4) + "CODE" + payload;
    return u32_bytes(uint32_t(4 + payload.size())) + tag + payload;
}

Bytes wide(const std::string& s) {
    Bytes b;
    for (unsigned char c : s) { b += char(c); b += '\0'; }
    return u32_bytes(uint32_t(b.size())) + b;
}

std::string unwide(const Bytes& p) {
    if (p.size() < 4) return {};
    const uint32_t n = std::min<uint32_t>(u32_at(p, 0), uint32_t(p.size() - 4));
    std::string s;
    for (uint32_t k = 0; k + 1 < n; k += 2) {
        const unsigned c = unsigned(uint8_t(p[4 + k])) | unsigned(uint8_t(p[5 + k])) << 8;
        s += c < 128 ? char(c) : '?';
    }
    return s;
}

std::string hex(const Bytes& b) {
    static const char* h = "0123456789abcdef";
    std::string s;
    for (unsigned char c : b) { s += h[c >> 4]; s += h[c & 15]; }
    return s;
}

// ---------------------------------------------------------------- read ----
bool Table::load(const std::wstring& file, std::string& err) {
    Com com;
    path = file;
    IStorage* root = nullptr;
    HRESULT hr = StgOpenStorage(file.c_str(), nullptr, STGM_READ | STGM_SHARE_DENY_WRITE, nullptr, 0, &root);
    if (FAILED(hr)) { err = "not a Visual Pinball table (cannot open it as a compound file)"; return false; }
    IStorage* gs = nullptr;
    hr = root->OpenStorage(L"GameStg", nullptr, STGM_READ | STGM_SHARE_EXCLUSIVE, nullptr, 0, &gs);
    if (FAILED(hr)) { root->Release(); err = "no GameStg storage: not a Visual Pinball table"; return false; }
    Bytes v;
    bool ok = read_stream(gs, L"Version", v) && v.size() >= 4 && read_stream(gs, L"GameData", gamedata);
    if (ok) {
        memcpy(&version, v.data(), 4);
        read_stream(gs, L"MAC", mac);
        has_custom_tags = read_stream(gs, L"CustomInfoTags", custom_tags);
        wchar_t name[64];
        for (int k = 0;; k++) {
            Bytes b;
            swprintf(name, 64, L"Collection%d", k);
            if (!read_stream(gs, name, b)) break;
            collections.push_back(b);
        }
        for (int k = 0;; k++) {
            Bytes b;
            swprintf(name, 64, L"GameItem%d", k);
            if (!read_stream(gs, name, b)) break;
            items.push_back(b);
        }
        for (int k = 0;; k++) {
            Bytes b;
            swprintf(name, 64, L"Sound%d", k);
            if (!read_stream(gs, name, b)) break;
            sounds.push_back(b);
        }
    }
    gs->Release();
    IStorage* ti = nullptr;
    if (ok && SUCCEEDED(root->OpenStorage(L"TableInfo", nullptr, STGM_READ | STGM_SHARE_EXCLUSIVE, nullptr, 0, &ti))) {
        IEnumSTATSTG* en = nullptr;
        if (SUCCEEDED(ti->EnumElements(0, nullptr, 0, &en))) {
            STATSTG st;
            while (en->Next(1, &st, nullptr) == S_OK) {
                if (st.type == STGTY_STREAM) {
                    Bytes b;
                    if (read_stream(ti, st.pwcsName, b)) info[narrow_ascii(st.pwcsName)] = b;
                }
                CoTaskMemFree(st.pwcsName);
            }
            en->Release();
        }
        ti->Release();
    }
    root->Release();
    if (!ok) err = "the table has no GameStg/Version or GameData";
    return ok;
}

Bytes Table::field(const char* tag) const {
    for (auto& r : biff_records(gamedata))
        if (r.tag == tag) return r.payload;
    return {};
}

Bytes Table::script() const {
    const Bytes p = field("CODE");
    return p.size() >= 4 ? p.substr(4) : Bytes();
}

int32_t Table::item_count() const {
    const Bytes p = field("SEDT");
    int32_t n = 0;
    if (p.size() >= 4) memcpy(&n, p.data(), 4);
    return n;
}

Bytes Table::digest(const Bytes* gd) const {
    Md2 md;
    md.update("Visual Pinball", 14);
    md.update(&version, 4);
    for (const char* n : kInfoHashed)
        if (auto it = info.find(n); it != info.end()) md.update(it->second);
    if (auto it = info.find("Screenshot"); it != info.end()) md.update(it->second);
    if (has_custom_tags) {
        biff_hash(md, custom_tags);
        for (auto& r : biff_records(custom_tags)) {
            if (r.tag != "CUST" || r.payload.size() < 4) continue;
            const uint32_t n = std::min<uint32_t>(u32_at(r.payload, 0), uint32_t(r.payload.size() - 4));
            if (auto it = info.find(r.payload.substr(4, n)); it != info.end()) md.update(it->second);
        }
    }
    biff_hash(md, gd ? *gd : gamedata);
    for (auto& c : collections) biff_hash(md, c);
    return md.digest();
}

ItemInfo item_info(const Bytes& data) {
    ItemInfo o;
    if (data.size() < 4) return o;
    const int32_t t = int32_t(u32_at(data, 0));
    o.kind = t >= 0 && t < int(sizeof kItemTypes / sizeof *kItemTypes) ? kItemTypes[t] : std::to_string(t);
    for (auto& r : biff_records(data, 4)) {
        if (r.tag == "NAME") {
            std::string n = unwide(r.payload);
            n.erase(std::remove(n.begin(), n.end(), '\0'), n.end());
            const size_t a = n.find_first_not_of(" \t\r\n"), b = n.find_last_not_of(" \t\r\n");
            o.name = a == std::string::npos ? std::string() : n.substr(a, b - a + 1);
        } else if (r.tag == "VCEN" && !o.has_pos && r.payload.size() >= 8) {
            memcpy(&o.x, r.payload.data(), 4);
            memcpy(&o.y, r.payload.data() + 4, 4);
            o.has_pos = true;
        }
    }
    return o;
}

// ---------------------------------------------------------------- patch ----
Bytes replace_field(const Bytes& gd, const char* tag, const Bytes& payload) {
    Bytes out;
    bool done = false;
    for (auto& r : biff_records(gd)) {
        if (r.tag == tag && !done) {
            out += biff_record(r.tag, payload);
            done = true;
        } else {
            out += biff_record(r.tag, r.payload);
        }
    }
    return done ? out : Bytes();
}

Bytes with_script(const Bytes& gd, const Bytes& text) {
    return replace_field(gd, "CODE", u32_bytes(uint32_t(text.size())) + text);
}

Bytes with_item_count(const Bytes& gd, int32_t n) { return replace_field(gd, "SEDT", u32_bytes(uint32_t(n))); }

Bytes clone_item(const Bytes& data, const std::string& name, double x, double y) {
    Bytes out = data.substr(0, 4);
    bool first = true;
    double dx = 0, dy = 0;   // in doubles, each point then stored as a float (as vpxfile.py)
    for (auto r : item_records(data, 4)) {
        if (r.tag == "VCEN" && r.payload.size() >= 8) {
            float ox, oy;
            memcpy(&ox, r.payload.data(), 4);
            memcpy(&oy, r.payload.data() + 4, 4);
            if (first) { dx = x - ox; dy = y - oy; first = false; }  // the first VCEN is the centre
            const float nx = float(ox + dx), ny = float(oy + dy);
            memcpy(r.payload.data(), &nx, 4);
            memcpy(r.payload.data() + 4, &ny, 4);
        } else if (r.tag == "NAME") {
            r.payload = wide(name);
        }
        out += biff_record(r.tag, r.payload);
    }
    return out;
}

Bytes set_fields(const Bytes& data, const std::map<std::string, Bytes>& fields, std::string& err) {
    Bytes out = data.substr(0, 4);
    std::map<std::string, Bytes> todo = fields;
    int depth = 0;
    for (auto r : item_records(data, 4)) {
        if (depth == 0) {
            if (auto it = todo.find(r.tag); it != todo.end()) {
                r.payload = it->second;
                todo.erase(it);
            }
        }
        out += biff_record(r.tag, r.payload);
        if (r.tag == "DPNT") depth++;
        else if (r.tag == "ENDB" && depth) depth--;
    }
    if (!todo.empty()) { err = "no " + todo.begin()->first + " record in the item"; return {}; }
    return out;
}

Bytes reshape_item(const Bytes& data, const std::vector<std::pair<double, double>>& pts, std::string& err) {
    if (pts.empty()) { err = "no drag points given"; return {}; }
    // the middle as Python sums it: in doubles, then each coordinate stored as a float
    double sx = 0, sy = 0;
    for (auto& p : pts) { sx += p.first; sy += p.second; }
    const float cx = float(sx / double(pts.size())), cy = float(sy / double(pts.size()));
    Bytes out = data.substr(0, 4);
    int depth = 0;
    size_t n = 0;
    for (auto r : item_records(data, 4)) {
        if (r.tag == "VCEN" && r.payload.size() >= 8) {
            float x = cx, y = cy;
            if (depth) {
                if (n == pts.size()) { err = "the item has more drag points than the " + std::to_string(pts.size()) + " given"; return {}; }
                x = float(pts[n].first);
                y = float(pts[n].second);
                n++;
            }
            memcpy(r.payload.data(), &x, 4);
            memcpy(r.payload.data() + 4, &y, 4);
        }
        out += biff_record(r.tag, r.payload);
        if (r.tag == "DPNT") depth++;
        else if (r.tag == "ENDB" && depth) depth--;
    }
    if (n != pts.size()) {
        err = "the item has " + std::to_string(n) + " drag points, " + std::to_string(pts.size()) + " given";
        return {};
    }
    return out;
}

bool write_patched(const Table& t, const std::wstring& dst, const Bytes* script, const std::vector<Bytes>& new_items,
                   const std::map<std::string, Bytes>& streams, Bytes& mac, std::string& err) {
    Bytes gd = t.gamedata;
    if (script) gd = with_script(gd, *script);
    const int32_t n0 = t.item_count();
    if (!new_items.empty() && !gd.empty()) gd = with_item_count(gd, n0 + int32_t(new_items.size()));
    if (gd.empty()) { err = "the table's GameData has no CODE or SEDT record"; return false; }
    if (n0 != int32_t(t.items.size())) { err = "the table's item count (SEDT) does not match its GameItem streams"; return false; }
    std::map<std::string, Bytes> all = streams;
    for (size_t k = 0; k < new_items.size(); k++) all["GameItem" + std::to_string(n0 + int(k))] = new_items[k];
    return write_table(t, dst, gd, all, {}, mac, err);
}

bool write_table(const Table& t, const std::wstring& dst, const Bytes& gd, const std::map<std::string, Bytes>& streams,
                 const std::vector<std::string>& drop, Bytes& mac, std::string& err) {
    mac = t.digest(&gd);
    if (!CopyFileW(t.path.c_str(), dst.c_str(), FALSE)) {
        err = "cannot write " + std::to_string(GetLastError()) + " (copy)";
        return false;
    }
    SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);  // a read-only source stays writable here
    Com com;
    const DWORD mode = STGM_READWRITE | STGM_SHARE_EXCLUSIVE | STGM_TRANSACTED;
    IStorage* root = nullptr;
    IStorage* stg = nullptr;
    HRESULT hr = StgOpenStorage(dst.c_str(), nullptr, mode, nullptr, 0, &root);
    if (SUCCEEDED(hr)) hr = root->OpenStorage(L"GameStg", nullptr, mode, nullptr, 0, &stg);
    std::vector<std::pair<std::wstring, const Bytes*>> todo = {{L"GameData", &gd}, {L"MAC", &mac}};
    for (auto& [name, data] : streams) todo.push_back({widen_ascii(name), &data});
    for (auto& [name, data] : todo) {
        if (FAILED(hr)) break;
        IStream* s = nullptr;
        hr = stg->CreateStream(name.c_str(), STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, 0, &s);
        if (FAILED(hr)) break;
        ULONG wrote = 0;
        hr = data->empty() ? S_OK : s->Write(data->data(), ULONG(data->size()), &wrote);
        if (SUCCEEDED(hr)) hr = s->Commit(STGC_DEFAULT);
        s->Release();
    }
    for (auto& name : drop) {
        if (FAILED(hr)) break;
        hr = stg->DestroyElement(widen_ascii(name).c_str());
    }
    if (SUCCEEDED(hr)) hr = stg->Commit(STGC_DEFAULT);
    if (stg) stg->Release();
    if (SUCCEEDED(hr)) hr = root->Commit(STGC_DEFAULT);
    if (root) root->Release();
    if (FAILED(hr)) {
        char b[96];
        snprintf(b, sizeof b, "writing the table's streams failed (0x%08lx)", (unsigned long)hr);
        err = b;
        DeleteFileW(dst.c_str());
        return false;
    }
    return true;
}

}  // namespace unspike::vpx
