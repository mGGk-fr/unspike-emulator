// rom_import.h - put a downloaded card image into roms\ (the Add game wizard)
//
// The source is the .zip the user downloaded, or an image already extracted
// (.raw / .img). A .zip is read by Windows' own tar.exe (bsdtar), its image
// streamed out of it into roms\.import\<file>.part while its MD5 is computed:
// one pass over the 8 or 16 GB, and the progress is exact. Only an image whose
// size and MD5 are the card's ends up in roms\ (moved there, same volume).
#pragma once
#include <atomic>
#include <functional>
#include <string>

namespace unspike::rom {

enum class Phase {
    Archive,  // reading the archive's list of files
    Space,    // checking the free space
    Extract,  // streaming the image out of the archive (done / total bytes)
    Copy,     // copying an image that was already extracted (done / total bytes)
    Verify,   // the MD5 against the card's
    Done,
};

struct Card {
    std::wstring file;          // the image's usual name: what it is called in roms\ (roms.ini file=)
    std::wstring md5;           // lower case
    unsigned long long size = 0;
};

using Report = std::function<void(Phase, unsigned long long done, unsigned long long total, const std::wstring& note)>;

// Imports `source` into `roms_dir` as the card `card`. `dst` is the image's
// path in roms_dir once done (the card's file name, or "<name> (2).raw" when a
// different file already has it). Cancelled (`cancel` set) or failed: nothing
// is left behind and `err` says why.
bool import_card(const std::wstring& source, const std::wstring& roms_dir, const Card& card,
                 const std::atomic<bool>& cancel, const Report& report, std::wstring& dst, std::wstring& err);

}  // namespace unspike::rom
