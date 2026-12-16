// maps.h - the table maps built into UnSpike (compat/vpx/, from spike2-vpx, MIT)
//
// A map wires one Visual Pinball table to one SPIKE 2 title: its switches,
// coils, lamps and how the table is patched. `title` is the map's name, the one
// a patched table puts in Controller.GameName; a variant's `game` names the card
// it runs (JP's Deadpool 7.0.0 runs deadpool_pro). The list is maps_list.h,
// written by tools/import-vpx-maps.py.
#pragma once
#include <cstddef>
#include <string>

#include "json.h"
#include "maps_embed.h"  // kMap_<stem>: compat/vpx/<stem>.*.json

namespace vpx {

struct BuiltinMap {
    const char* stem;   // the file's name before the first dot
    const char* title;
    const unsigned char* text;
    size_t size;
    bool shadow;   // a scripted tribute kept as a shadow game (patch_shadow), else a ROM table (its map's `patcher`)
};

inline const BuiltinMap kMaps[] = {
#define S2_MAP(stem, title, shadow) {#stem, title, kMap_##stem, sizeof kMap_##stem, shadow},
#include "maps_list.h"
#undef S2_MAP
};

inline const BuiltinMap* find_map(const std::string& title) {
    for (auto& m : kMaps)
        if (title == m.title) return &m;
    return nullptr;
}

// A map's JSON with its `base_map` (a sibling shadow map whose wiring it shares) merged
// under it, as padlaunch.py's read_table_map: the base's keys in order, the map's own
// over them, the map's other keys after.
inline bool map_json(const BuiltinMap& b, unspike::json::Value& out) {
    using unspike::json::Value;
    Value m;
    if (!unspike::json::parse(reinterpret_cast<const char*>(b.text), b.size, m) || m.type != Value::Object) return false;
    const Value* base = m.get("base_map");
    if (!base) {
        out = std::move(m);
        return true;
    }
    const std::string stem = base->str.substr(0, base->str.find('.'));
    const BuiltinMap* bm = nullptr;
    for (auto& k : kMaps)
        if (stem == k.stem) bm = &k;
    Value w;
    if (!bm || !unspike::json::parse(reinterpret_cast<const char*>(bm->text), bm->size, w) || w.type != Value::Object ||
        w.get("base_map"))
        return false;
    for (auto& [k, v] : m.obj) {
        if (k == "base_map") continue;
        bool put = false;
        for (auto& [wk, wv] : w.obj)
            if (wk == k) { wv = v; put = true; }
        if (!put) w.obj.emplace_back(k, v);
    }
    out = std::move(w);
    return true;
}

inline bool map_json(const std::string& title, unspike::json::Value& out) {
    const BuiltinMap* b = find_map(title);
    return b && map_json(*b, out);
}

}  // namespace vpx
