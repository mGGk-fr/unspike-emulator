// rom_import.h - put a downloaded card image into roms/ (the Add game wizard).
//
// The source is the .zip the user downloaded, or an image already extracted
// (.raw / .img). A .zip is read by the system's tar, its image streamed out
// into roms/.import/<file>.part while its MD5 is computed. Only an image whose
// size and MD5 are the card's ends up in roms/.
#pragma once
#include <QString>
#include <atomic>
#include <functional>

namespace unspike::rom {

enum class Phase { Archive, Space, Extract, Copy, Verify, Done };

struct Card {
    QString file;
    QString md5;
    quint64 size = 0;
};

using Report = std::function<void(Phase, quint64 done, quint64 total, const QString& note)>;

bool importCard(const QString& source, const QString& romsDir, const Card& card, const std::atomic<bool>& cancel,
                const Report& report, QString& dst, QString& err);

}  // namespace unspike::rom
