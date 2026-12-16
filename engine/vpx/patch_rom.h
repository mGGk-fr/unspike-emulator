// patch_rom.h - a ROM table (one rebuilt for VPinMAME) rewired to the SPIKE 2 game UnSpike
// runs, by the patcher its map names (`patcher`, spike2-vpx's Python file name):
//   patch_godzilla.py         marty02's Godzilla LE (2.6 and the 70th 3.1)   patch_godzilla.cpp
//   patch_beatles.py          The Beatles (Stern 2018) v007                  patch_beatles.cpp
//   patch_metallica_spike.py  VPW's Metallica Premium Monsters 2.0.2         patch_metallica.cpp
//   patch_turtles_le.py       Bigus / Cheese3075's TMNT mash-up v2.86d       patch_turtles.cpp
//   patch_star_wars.py        Star Wars LE v0.9.1 VPMU table (VPUniverse 33760) patch_star_wars.cpp
#pragma once
#include <string>

#include "json.h"
#include "patch_godzilla.h"
#include "vpxfile.h"

namespace unspike::vpx {

// the glider script patch_turtles writes for a map's `glider` (unspike-vpxtool glider, for tests)
std::vector<std::string> turtles_glider_subs(const json::Value& glider);
bool patch_beatles(const Table& table, const json::Value& map, Patched& out, std::string& err);
bool patch_metallica(const Table& table, const json::Value& map, Patched& out, std::string& err);
bool patch_turtles(const Table& table, const json::Value& map, Patched& out, std::string& err);
bool patch_star_wars(const Table& table, const json::Value& map, Patched& out, std::string& err);

inline bool patch_rom(const Table& table, const json::Value& map, Patched& out, std::string& err) {
    const std::string p = map["patcher"].str.empty() ? "patch_godzilla.py" : map["patcher"].str;
    if (p == "patch_godzilla.py") return patch_godzilla(table, map, out, err);
    if (p == "patch_beatles.py") return patch_beatles(table, map, out, err);
    if (p == "patch_metallica_spike.py") return patch_metallica(table, map, out, err);
    if (p == "patch_turtles_le.py") return patch_turtles(table, map, out, err);
    if (p == "patch_star_wars.py") return patch_star_wars(table, map, out, err);
    err = "the map names a patcher UnSpike does not have: " + p;
    return false;
}

}  // namespace unspike::vpx
