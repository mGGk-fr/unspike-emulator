// run.h - settings, the engine command line, the rom scan's MD5, and the
// headless --vpx / --command modes. The window is not involved.
#pragma once
#include "cabinet.h"
#include "catalog.h"

#include <QList>
#include <QPair>
#include <QString>
#include <atomic>

struct Settings {
    bool display = true;
    bool splash = true;
    bool verbose = false;
    bool strace = false;
    bool perf = false;
    bool hwvideo = true;
    bool hz50 = false;
    bool azahar = false;
    bool dof = false;
    bool noBackglass = false;
    QString extra, last;
    QString dofBackend;  // off, auto, libdof, legacy: a hand-set backend stays while DOF is on
};

struct RomRow {
    QString name, path;
    quint64 size = 0;
    enum State { Hashing, Ok, BadHash, Unknown, Missing } state = Unknown;
    int card = -1;
    int pct = 0;
    bool compact = false;  // path is the shorter image; the .original sibling identifies it
    bool backup = false;   // path is the .original and the shorter image is missing
};

Settings loadSettings(const QString& root);
void saveSettings(const QString& root, const Settings& s);
void loadKeys(const QString& root, unsigned keys[kKeyCount]);
void saveKeys(const QString& root, const unsigned keys[kKeyCount]);
QString keysSpec(const unsigned keys[kKeyCount]);

QString engineFile(const QString& root, const Settings& s);
bool enginePresent(const QString& root, const Settings& s);

// The command line one Start (or Visual Pinball) would use. `note` is set when
// the Azahar engine was asked for and is missing.
QString buildCommand(const QString& root, const Settings& s, const Catalog& cat, const Card& card, const RomRow& rom,
                     const unsigned keys[kKeyCount], bool vpx, QString* note);

void writeNodes(const QString& root, const Card& card);
void ensureDirs(const QString& root);
QString md5File(const QString& path, quint64 size, std::atomic<bool>* cancel, int* pct);
QString romStamp(const QString& path, quint64 size);
QString statusText(const RomRow& r);

struct LogWatch {
    long attractMs = -1;
    QString fatal;
    QString take(const QByteArray& chunk, const QString& filter);
    double fps() const;
    void reset();

private:
    QString line, carry;
    QList<QPair<long, long>> frames;
};

int vpxMain(const QString& root, const QString& game, const QString& handoff);
int commandMain(const QString& root, const QString& cardPath, const QString& outPath);
