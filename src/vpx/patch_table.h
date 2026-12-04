// patch_table.h - prepare any table UnSpike has a map for (compat/vpx/, built in):
// find the map whose `detect` words are in the table's script, check the table's
// release and signature, patch it with the map's patcher and write the copy.
#pragma once
#include <functional>
#include <string>
#include <vector>

namespace unspike::vpx {

struct Prepared {
    std::string title;      // the map's game (godzilla_le, batman)
    std::wstring dst;       // the patched copy
    std::vector<std::string> report;
};

// The tables UnSpike has maps for, one line each ("marty02's Godzilla Limited Edition v2.6 (VPUniverse)").
std::vector<std::string> supported_tables();

// A table that runs one card's game: a map whose `game` (or, without one, its title) is the card's game=.
struct TableInfo {
    std::string stem;        // the map file's stem (jaws_le, godzilla_le_70th)
    std::string name, by, where, url, output;
    std::string describe;    // "marty02's "Godzilla Limited Edition v2.6" (VPUniverse)"
};
std::vector<TableInfo> tables_for_game(const std::string& game);
// the same, for maps named by stem (wizard.ini tables=)
std::vector<TableInfo> tables_by_stem(const std::vector<std::string>& stems);

// prepare_table's steps, as they start: step 1..steps
using Progress = std::function<void(int step, int steps, const char* what)>;
constexpr int kPrepareSteps = 7;

// Reads `src` (never writes it), writes `<out_dir>\<map's output>` and its .script.vbs beside it.
// `only` (map stems), when not empty, limits the maps tried to those: the Add game wizard knows
// the card, and a Pro and an LE map can both match one table.
bool prepare_table(const std::wstring& src, const std::wstring& out_dir, Prepared& out, std::string& err,
                   const std::vector<std::string>& only = {}, const Progress& progress = {});

}  // namespace unspike::vpx
