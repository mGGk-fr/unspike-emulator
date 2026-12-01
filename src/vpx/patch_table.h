// patch_table.h - prepare any table UnSpike has a map for (compat/vpx/, built in):
// find the map whose `detect` words are in the table's script, check the table's
// release and signature, patch it with the map's patcher and write the copy.
#pragma once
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

// Reads `src` (never writes it), writes `<out_dir>\<map's output>` and its .script.vbs beside it.
bool prepare_table(const std::wstring& src, const std::wstring& out_dir, Prepared& out, std::string& err);

}  // namespace unspike::vpx
