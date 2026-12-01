// patch_godzilla.h - marty02's "Godzilla Limited Edition" v2.6 Visual Pinball
// table, rewired from Sega's 1998 ROM to the SPIKE 2 game UnSpike runs.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "json.h"
#include "vpxfile.h"

namespace unspike::vpx {

struct Patched {
    Bytes script;                          // the new table script
    std::vector<Bytes> items;              // new GameItem streams (retrofit lights, the magnet trigger, a timer)
    std::map<std::string, Bytes> streams;  // Sound<n> streams replaced by silence
    std::vector<std::string> report;
};

// Shared with patch_shadow (vpxsounds.py): the script's PlayMusic calls go nowhere; the
// table's own music, voices and effects become silence (`Sound<n>` streams), the
// playfield's mechanical sounds stay.
Bytes mute_music(const Bytes& script, std::vector<std::string>& rep);
std::map<std::string, Bytes> mute_sounds(const Table& t, const json::Value& map, std::vector<std::string>& rep);

// Every `detect` word of the map is in the script and none of `detect_not` (any case).
bool detect(const Bytes& script, const json::Value& map);
bool patch_godzilla(const Table& table, const json::Value& map, Patched& out, std::string& err);

}  // namespace unspike::vpx
