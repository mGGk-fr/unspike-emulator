// rom_slim_test.cpp - the compact image keeps every file byte, stays 64 KiB
// aligned for map_image, and a cancelled compress restores the original name.
//
//   rom-slim-test [work dir]                     the self-check on a small sample
//   rom-slim-test --slim <image> <md5> <size>    compress a real card, as the launcher does
#include "rom_slim.h"

#include <QCoreApplication>
#include <QDir>

#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc == 5 && strcmp(argv[1], "--slim") == 0) {
        static const char* names[] = {"check", "read", "rename", "write", "verify", "done"};
        std::atomic<bool> cancel{false};
        quint64 before = 0, after = 0;
        QString err;
        int last = -1;
        const auto report = [&](unspike::rom::SlimPhase ph, quint64 done, quint64 total, const QString& note) {
            const int p = int(ph);
            if (!note.isEmpty()) printf("[%s] %s\n", names[p], note.toLocal8Bit().constData());
            else if (total && (done * 10 / total) != quint64(last)) {
                last = int(done * 10 / total);
                printf("[%s] %llu%%\n", names[p], done * 100 / total);
            } else if (!total) last = -1;
            fflush(stdout);
        };
        const bool ok = unspike::rom::slimCard(QString::fromLocal8Bit(argv[2]), QString::fromLatin1(argv[3]),
                                               strtoull(argv[4], nullptr, 10), cancel, report, before, after, err);
        if (!ok) {
            fprintf(stderr, "failed: %s\n", err.toLocal8Bit().constData());
            return 1;
        }
        printf("ok: %llu -> %llu\n", before, after);
        return 0;
    }
    const QString dir = argc > 1 ? QString::fromLocal8Bit(argv[1])
                                 : QDir(QDir::tempPath()).filePath(QStringLiteral("unspike-slim-test"));
    QDir(dir).removeRecursively();
    const QString err = unspike::rom::slimSelfCheck(dir);
    if (!err.isEmpty()) {
        fprintf(stderr, "%s\n", err.toLocal8Bit().constData());
        return 1;
    }
    QDir(dir).removeRecursively();
    printf("ok\n");
    return 0;
}
