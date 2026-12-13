// vpxmerge.h - a table made on top of someone's own table (a map's `builds_on`): a C++ port of
// spike2-vpx's vpxmerge.py (MIT, (c) D. Vanderburgh, A. J. Bergh), PAD-1872 / PAD-2027.
//
// Msaint30's "TMNT LE with Glider" is spike2-vpx's patch of the TMNT remix with a glider
// built in: the author's own (PAD) table. UnSpike cannot patch that table (its script is already a
// patch), so, as spike2-vpx's Patch again does, three tables say who changed what:
//
//     O  the original download the author started from
//     E  the author's table: some patch of O, plus the author's own edits
//     N  UnSpike's patch of O with the map, made in memory
//
// and the result starts from E (its images, materials, settings, collections, objects added and
// taken out all stay) with N's work put in: the script is a three-way merge (E's changes to the
// patch E was made from, and N's; where both changed the same lines, N's), an object O
// has and N changed is E's with N's fields, an object only N has is N's, an object only E has
// is E's unless an older patch added it, and a sound N quietened is N's.
//
// E's script was written by spike2-vpx's patcher, N's by UnSpike's port of it: the same lines
// but for the marks each puts in its comments and the system script each loads (PADSPIKE2.vbs,
// UnSpike.vbs). E's script is put in UnSpike's words first (unspike_flavour), so the merge
// tells the author's own lines from the patch's.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "vpxfile.h"

namespace unspike::vpx {

// A patched table held in memory: O's objects with the patch's changes, its new objects after.
struct TableImage {
    std::vector<Bytes> items, sounds;
    Bytes script;
};

struct MergePlan {
    std::vector<Bytes> items;          // every object of the result, in order
    std::map<int, Bytes> sounds;       // E's sound streams N's version replaces, by index
    Bytes script;
    std::vector<std::string> edits;    // what the author changed (empty: nothing)
    std::vector<std::string> report;   // the lines to show (vpxmerge.py's report)
};

// E's script in UnSpike's words: spike2-vpx's patch marks (' PAD: ...), PADSPIKE2.vbs and its
// test hook file as UnSpike's patchers write them. With `patch`, a line is put in UnSpike's words
// only when that line is one of the patch's (a map's own text, which both patchers copy as it
// is, keeps its "PAD").
Bytes unspike_flavour(const Bytes& pad_script, const Bytes* patch = nullptr);

// The title a patched script was made for (Controller.GameName = "x", Const cGameName = "x");
// "" when it names none (padvpx.py's script_title).
std::string script_title(const Bytes& script);

// The merge of O, E and N. `base_script`: the script of the patch E was made from (UnSpike's
// patch of O with that title's map); null: E's own script changes are not kept, N's is taken
// whole. `base_items`: the objects that patch wrote, by lower-case name; null: an object of E
// whose name starts with "pad" and that O has not is taken to be an older patch's own.
MergePlan merge_plan(const Table& o, const Table& e, const TableImage& n, const Bytes* base_script,
                     const std::map<std::string, Bytes>* base_items);

// Writes the merge as `dst`, made from E and re-signed.
bool write_merge(const Table& e, const std::wstring& dst, const MergePlan& p, Bytes& mac, std::string& err);

// The three-way merge of a script, line by line (vpxmerge.py's merge_text): the author's
// changes (base -> theirs) and the patch's (base -> ours); where both changed the same lines,
// ours. `clashes`: each clash's first line in the base, counted from 1.
Bytes merge_text(const Bytes& base, const Bytes& theirs, const Bytes& ours, std::vector<int>& clashes);

}  // namespace unspike::vpx
