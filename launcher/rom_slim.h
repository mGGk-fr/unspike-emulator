// rom_slim.h - rewrite a card image without the space the game never reads.
//
// The user supplies the image Stern ships (size and MD5 from compat/roms.ini).
// slimCard checks that, renames it to <file>.original, and writes a shorter raw
// image at the old name: the same MBR slots, the boot partition copied byte for
// byte, and each ext4 rebuilt from the files the reader can see. File bytes,
// names, modes and link targets stay; free blocks do not. Extents are placed so
// a 64 KiB-aligned map still lands on a 64 KiB-aligned image offset (map_image).
#pragma once
#include <QString>
#include <atomic>
#include <functional>

namespace unspike::rom {

enum class SlimPhase { Check, Read, Rename, Write, Verify, Done };

using SlimReport = std::function<void(SlimPhase phase, quint64 done, quint64 total, const QString& note)>;

bool isBackupName(const QString& name);
QString backupSibling(const QString& path);
QString withoutBackupSuffix(const QString& path);

// `path` is the image to compress. On success it is the compact image and
// path + ".original" is the file that was checked. On failure the original
// name is restored.
bool slimCard(const QString& path, const QString& expectMd5, quint64 expectSize, const std::atomic<bool>& cancel,
              const SlimReport& report, quint64& before, quint64& after, QString& err);

// `backupPath` ends with .original and the compact sibling is absent.
bool restoreOriginal(const QString& backupPath, QString& err);

// Builds a small padded image, repacks it, checks bytes and 64 KiB alignment,
// then checks that a cancelled slimCard puts the original name back.
// Empty string means the check passed.
QString slimSelfCheck(const QString& workDir);

}  // namespace unspike::rom
