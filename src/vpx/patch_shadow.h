// patch_shadow.h - a scripted tribute table (one that never ran a ROM) driven
// by the SPIKE 2 game UnSpike runs: its script stays as a "shadow game", the
// machine gets the ball. A C++ port of spike2-vpx's vpxshadow.py (MIT, (c) D.
// Vanderburgh, A. J. Bergh), for the maps UnSpike builds in (compat/vpx/*.shadow.json).
#pragma once
#include <string>
#include <vector>

#include "json.h"
#include "patch_godzilla.h"
#include "vpxfile.h"

namespace unspike::vpx {

// `map` is taken by value: lights the table has no object for are taken out of it.
bool patch_shadow(const Table& table, json::Value map, Patched& out, std::string& err);

// vpxshadow.pup_stub, shared with patch_beatles: every PuPlayer creation in `lines` made optional
// (or, with `force`, replaced); returns the PadNoPuP class text to append.
std::string pup_class(std::vector<std::string>& lines, std::vector<std::string>& rep, bool force);

}  // namespace unspike::vpx
