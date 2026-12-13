// vpxfile.h - read, patch and re-sign a Visual Pinball X table (.vpx).
//
// A C++ port of spike2-vpx's vpxfile.py (MIT, (c) D. Vanderburgh, A. J. Bergh).
// A .vpx is an OLE compound file: GameStg/GameData (the table's fields as BIFF
// records, the script under CODE), GameStg/GameItem<n> (one per playfield
// object), Collection<n>, images, sounds, TableInfo/* strings, and GameStg/MAC,
// a 16-byte MD2 digest Visual Pinball recomputes on load and refuses the table
// over when it does not match. So an edit made outside the editor is followed
// by the digest VPX would have written: digest() below (the rule is in
// vpxfile.cpp). Windows' structured storage reads and writes the file; Windows'
// CNG computes MD2.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace unspike::vpx {

using Bytes = std::string;  // raw bytes

struct Record {
    std::string tag;  // 4 characters
    Bytes payload;    // CODE: [u32 len][script text]
};

// The BIFF records of a stream from `start`; stops after the first ENDB.
std::vector<Record> biff_records(const Bytes& data, size_t start = 0);
// Every record of a GameItem stream, drag points (DPNT ... ENDB) included:
// only the ENDB at depth zero ends the item.
std::vector<Record> item_records(const Bytes& data, size_t start = 4);
Bytes biff_record(const std::string& tag, const Bytes& payload);
Bytes wide(const std::string& ascii);           // a BIFF wide string: u32 byte length + UTF-16LE
std::string unwide(const Bytes& payload);       // its ASCII (other characters as '?')

struct Table {
    std::wstring path;
    int32_t version = 0;
    Bytes gamedata, mac;
    std::map<std::string, Bytes> info;          // TableInfo/<name>
    bool has_custom_tags = false;
    Bytes custom_tags;
    std::vector<Bytes> collections, items, sounds;

    bool load(const std::wstring& file, std::string& err);
    Bytes field(const char* tag) const;         // first GameData record's payload ("" if none)
    Bytes script() const;                       // the CODE text, as stored
    int32_t item_count() const;                 // SEDT
    Bytes digest(const Bytes* gamedata = nullptr) const;
    bool verify() const { return !mac.empty() && digest() == mac; }
};

// An item's type name, object name and centre (the first VCEN).
struct ItemInfo { std::string kind, name; float x = 0, y = 0; bool has_pos = false; };
ItemInfo item_info(const Bytes& item);

Bytes replace_field(const Bytes& gamedata, const char* tag, const Bytes& payload);
Bytes with_script(const Bytes& gamedata, const Bytes& text);
Bytes with_item_count(const Bytes& gamedata, int32_t n);
// A GameItem renamed and moved: every VCEN shifts by the centre's delta.
Bytes clone_item(const Bytes& item, const std::string& name, double x, double y);
// The first top-level record of each tag given a new payload.
Bytes set_fields(const Bytes& item, const std::map<std::string, Bytes>& fields, std::string& err);
// A GameItem with its drag points moved to `points`, one each, in order, and its centre to
// their middle ("" and `err` when the item has another number of drag points).
Bytes reshape_item(const Bytes& item, const std::vector<std::pair<double, double>>& points, std::string& err);

// Copy `src` to `dst`, then replace GameData (with `script`, if given), append
// `new_items`, replace `streams` (names under GameStg) and re-sign.
bool write_patched(const Table& src, const std::wstring& dst, const Bytes* script, const std::vector<Bytes>& new_items,
                   const std::map<std::string, Bytes>& streams, Bytes& mac_out, std::string& err);

// Copy `src` to `dst`, then put `gamedata` in place of its GameData, write `streams` (names
// under GameStg), take out the streams named in `drop` and re-sign (vpxfile.py's write_patched
// with `drop`: a merge that ends with fewer objects than `src` has).
bool write_table(const Table& src, const std::wstring& dst, const Bytes& gamedata, const std::map<std::string, Bytes>& streams,
                 const std::vector<std::string>& drop, Bytes& mac_out, std::string& err);

std::string hex(const Bytes& b);

}  // namespace unspike::vpx
