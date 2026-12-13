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
    std::string stem;       // the map's file stem
    int rev = 0;            // the map's patch revision (compat/vpx/revisions.ini)
    std::string src_mac;    // the source table's signature, hex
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
    int rev = 1;             // its patch revision now, and why it last changed
    std::string note;
    // `builds_on`: the table is made on top of its author's own table (Msaint30's TMNT LE with
    // Glider), so preparing it takes two: the author's table (`url`) and the original download
    // it is made on (`from_describe`, at `from_url`)
    bool builds_on = false;
    std::string from_describe, from_url;
};
std::vector<TableInfo> tables_for_game(const std::string& game);
// the same, for maps named by stem (wizard.ini tables=)
std::vector<TableInfo> tables_by_stem(const std::vector<std::string>& stems);

// The patch revision of a map (compat/vpx/revisions.ini, built in): a table prepared
// with an older one is to prepare again. A map not listed there is rev 1.
struct MapRevision {
    int rev = 1;
    std::string note;
};
MapRevision map_revision(const std::string& stem);

// Every map, as TableInfo (the Tables page matches prepared copies by `output`)
std::vector<TableInfo> all_tables();

// What prepare_table recorded about each copy it wrote in a folder (<out_dir>\tables.ini,
// one section per copy, named by its file name).
struct PreparedRecord {
    std::wstring file;      // the copy's file name, in out_dir
    std::wstring source;    // the table it was made from
    std::wstring base;      // a `builds_on` table: the author's own table merged in
    std::string stem, unspike, src_mac, when;
    int rev = 0;
};
std::vector<PreparedRecord> read_prepared(const std::wstring& out_dir);
constexpr const wchar_t* kPreparedIni = L"tables.ini";

// prepare_table's steps, as they start: step 1..steps
using Progress = std::function<void(int step, int steps, const char* what)>;
constexpr int kPrepareSteps = 7;

// Reads `src` (never writes it), writes `<out_dir>\<map's output>` and its .script.vbs beside it,
// and records the map and revision used in <out_dir>\tables.ini.
// `only` (map stems), when not empty, limits the maps tried to those: the Add game wizard knows
// the card, and a Pro and an LE map can both match one table.
// `base`: for a map that `builds_on` its author's own table, that table (src is then the original
// download it is made on): the patch of src, with the author's own changes merged in
// (vpxmerge.h). Without `base` such maps are not tried; with it, only they are.
bool prepare_table(const std::wstring& src, const std::wstring& out_dir, Prepared& out, std::string& err,
                   const std::vector<std::string>& only = {}, const Progress& progress = {},
                   const std::wstring& base = L"");

// Whether `file` is an author's own table that a `builds_on` map is made on (a spike2-vpx patch
// of a table those maps fit, Msaint30's TMNT LE with Glider): then `map` says which, and what
// original download preparing it also takes.
bool author_table(const std::wstring& file, TableInfo& map);

}  // namespace unspike::vpx
