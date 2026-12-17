#include "rom_import.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStorageInfo>
#include <QVector>

namespace unspike::rom {
namespace {

QString extOf(const QString& path) {
    const int d = path.lastIndexOf('.');
    return d < 0 ? QString() : path.mid(d).toLower();
}
QString nameOf(const QString& path) { return QFileInfo(path).fileName(); }
QString gb(quint64 b) { return QStringLiteral("%1 GB").arg(b / 1e9, 0, 'f', 2); }

struct Member {
    QString name;
    quint64 size = 0;
    bool dir = false;
};

bool listArchive(const QString& zip, QVector<Member>& out, const std::atomic<bool>& cancel, QString& err) {
    QProcess tar;
    tar.start(QStringLiteral("tar"), {QStringLiteral("-tvf"), zip});
    if (!tar.waitForStarted(15000)) {
        err = QStringLiteral("tar could not be started. Install it, or extract the image and choose the .raw file.");
        return false;
    }
    QByteArray all;
    while (!cancel && tar.state() != QProcess::NotRunning) {
        tar.waitForReadyRead(200);
        all += tar.readAllStandardOutput();
    }
    all += tar.readAllStandardOutput();
    tar.waitForFinished(5000);
    if (cancel) {
        err = QStringLiteral("Cancelled.");
        return false;
    }
    if (tar.exitCode() != 0) {
        err = QStringLiteral("tar could not read this archive.");
        const QString e = QString::fromLocal8Bit(tar.readAllStandardError()).trimmed();
        if (!e.isEmpty()) err += QStringLiteral("\n") + e;
        return false;
    }
    for (const QByteArray& raw : all.split('\n')) {
        QString line = QString::fromLocal8Bit(raw).trimmed();
        if (line.endsWith('\r')) line.chop(1);
        if (line.isEmpty()) continue;
        QStringList f;
        int p = 0;
        while (f.size() < 8) {
            while (p < line.size() && line[p].isSpace()) ++p;
            if (p >= line.size()) break;
            int z = p;
            while (z < line.size() && !line[z].isSpace()) ++z;
            f.push_back(line.mid(p, z - p));
            p = z;
        }
        if (f.size() < 8) continue;
        while (p < line.size() && line[p].isSpace()) ++p;
        if (p >= line.size()) continue;
        Member m;
        m.name = line.mid(p);
        m.size = f[4].toULongLong();
        m.dir = f[0].startsWith('d') || m.name.endsWith('/');
        out.push_back(m);
    }
    if (out.isEmpty()) {
        err = QStringLiteral("The archive is empty, or tar printed a list this launcher does not understand.");
        return false;
    }
    return true;
}

bool streamIn(QIODevice& src, QFile* dst, quint64 total, Phase phase, const std::atomic<bool>& cancel, const Report& report,
              QCryptographicHash& md5, quint64& done, QString& err) {
    constexpr int BLOCK = 8 << 20;
    for (;;) {
        if (cancel) {
            err = QStringLiteral("Cancelled.");
            return false;
        }
        if (src.bytesAvailable() < 1 && !src.waitForReadyRead(200)) {
            if (auto* p = qobject_cast<QProcess*>(&src); p && p->state() == QProcess::NotRunning) break;
            if (!qobject_cast<QProcess*>(&src) && src.atEnd()) break;
            if (src.bytesAvailable() < 1) continue;
        }
        const QByteArray chunk = src.read(BLOCK);
        if (chunk.isEmpty()) {
            if (auto* p = qobject_cast<QProcess*>(&src); p && p->state() == QProcess::NotRunning) break;
            if (!qobject_cast<QProcess*>(&src)) break;
            continue;
        }
        if (done + quint64(chunk.size()) > total) {
            err = QStringLiteral("The image is larger than the card (%1): this is not the right file.").arg(gb(total));
            return false;
        }
        if (dst && dst->write(chunk) != chunk.size()) {
            err = QStringLiteral("Writing the image failed: is the disk full?");
            return false;
        }
        md5.addData(chunk);
        done += quint64(chunk.size());
        report(phase, done, total, {});
    }
    return true;
}

}  // namespace

bool importCard(const QString& source, const QString& romsDir, const Card& card, const std::atomic<bool>& cancel,
                const Report& report, QString& dst, QString& err) {
    const bool zip = extOf(source) == QLatin1String(".zip");
    const QString romsClean = QDir(romsDir).absolutePath();
    const bool hashOnly = !zip && QFileInfo(source).absolutePath() == romsClean;
    QString member;

    if (zip) {
        report(Phase::Archive, 0, 0, nameOf(source));
        QVector<Member> ms;
        if (!listArchive(source, ms, cancel, err)) return false;
        const Member* pick = nullptr;
        for (const auto& m : ms) {
            if (m.dir || m.size != card.size) continue;
            if (!pick || nameOf(m.name).compare(card.file, Qt::CaseInsensitive) == 0) pick = &m;
        }
        if (!pick) {
            err = QStringLiteral("This archive does not hold the card image %1 (%2). It holds:").arg(card.file, gb(card.size));
            int k = 0;
            for (const auto& m : ms)
                if (!m.dir && k++ < 6) err += QStringLiteral("\n  %1 (%2)").arg(m.name, gb(m.size));
            return false;
        }
        member = pick->name;
        report(Phase::Archive, 1, 1, member);
    } else {
        const quint64 sz = QFileInfo(source).size();
        if (!QFileInfo::exists(source)) {
            err = QStringLiteral("Cannot read %1.").arg(source);
            return false;
        }
        if (sz != card.size) {
            err = QStringLiteral("This file is %1; the card image %2 is %3 (%4 bytes). Choose the downloaded .zip, or the image it holds.")
                      .arg(gb(sz), card.file, gb(card.size))
                      .arg(card.size);
            return false;
        }
    }

    QString part, tmpDir;
    QFile out;
    if (!hashOnly) {
        report(Phase::Space, 0, 0, {});
        QDir().mkpath(romsDir);
        const QStorageInfo disk(romsDir);
        if (disk.isValid() && quint64(disk.bytesAvailable()) < card.size + (256ull << 20)) {
            err = QStringLiteral("Not enough free space for the image: it needs %1, the disk of %2 has %3 free.")
                      .arg(gb(card.size), romsDir, gb(quint64(disk.bytesAvailable())));
            return false;
        }
        tmpDir = QDir(romsDir).filePath(QStringLiteral(".import"));
        QDir().mkpath(tmpDir);
        part = QDir(tmpDir).filePath(card.file + QStringLiteral(".part"));
        out.setFileName(part);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            err = QStringLiteral("Cannot write %1.").arg(part);
            QDir(tmpDir).removeRecursively();
            return false;
        }
        out.resize(qint64(card.size));
        out.seek(0);
        report(Phase::Space, 1, 1, {});
    }
    auto drop = [&] {
        if (out.isOpen()) out.close();
        if (!part.isEmpty()) QFile::remove(part);
        if (!tmpDir.isEmpty()) QDir(tmpDir).removeRecursively();
    };

    QCryptographicHash md5(QCryptographicHash::Md5);
    quint64 done = 0;
    if (zip) {
        QProcess tar;
        tar.start(QStringLiteral("tar"), {QStringLiteral("-xOf"), source, member});
        if (!tar.waitForStarted(15000)) {
            drop();
            err = QStringLiteral("tar could not be started.");
            return false;
        }
        report(Phase::Extract, 0, card.size, member);
        const bool ok = streamIn(tar, &out, card.size, Phase::Extract, cancel, report, md5, done, err);
        if (!ok) tar.kill();
        tar.waitForFinished(15000);
        if (ok && (tar.exitCode() != 0 || done != card.size)) {
            err = QStringLiteral("tar stopped after %1 of %2.").arg(gb(done), gb(card.size));
            const QString e = QString::fromLocal8Bit(tar.readAllStandardError()).trimmed();
            if (!e.isEmpty()) err += QStringLiteral("\n") + e;
            if (e.toLower().contains(QLatin1String("compression")) || e.toLower().contains(QLatin1String("unsupported")))
                err += QStringLiteral(
                    "\nThis archive uses a compression tar does not read. Extract it, then choose the .raw image it holds.");
            drop();
            return false;
        }
        if (!ok) {
            drop();
            return false;
        }
    } else {
        QFile in(source);
        if (!in.open(QIODevice::ReadOnly)) {
            drop();
            err = QStringLiteral("Cannot read %1.").arg(source);
            return false;
        }
        const Phase ph = hashOnly ? Phase::Verify : Phase::Copy;
        report(ph, 0, card.size, nameOf(source));
        const bool ok = streamIn(in, hashOnly ? nullptr : &out, card.size, ph, cancel, report, md5, done, err);
        if (!ok || done != card.size) {
            if (ok) err = QStringLiteral("The file ended after %1.").arg(gb(done));
            drop();
            return false;
        }
    }

    report(Phase::Verify, 0, 0, {});
    const QString sum = QString::fromLatin1(md5.result().toHex());
    if (sum.compare(card.md5, Qt::CaseInsensitive) != 0) {
        err = QStringLiteral("The image is the card's size but not the card: its MD5 is %1, %2 has %3. A different version, or a damaged download.")
                  .arg(sum, card.file, card.md5);
        drop();
        return false;
    }
    if (hashOnly) {
        dst = source;
    } else {
        out.close();
        dst = QDir(romsDir).filePath(card.file);
        for (int k = 2; QFileInfo::exists(dst); ++k) {
            const int dot = card.file.lastIndexOf('.');
            const QString stem = dot < 0 ? card.file : card.file.left(dot);
            const QString e = dot < 0 ? QString() : card.file.mid(dot);
            dst = QDir(romsDir).filePath(QStringLiteral("%1 (%2)%3").arg(stem).arg(k).arg(e));
        }
        if (!QFile::rename(part, dst)) {
            err = QStringLiteral("Cannot move the image to %1.").arg(dst);
            drop();
            return false;
        }
        QDir(tmpDir).removeRecursively();
    }
    report(Phase::Verify, 1, 1, sum);
    report(Phase::Done, 1, 1, dst);
    return true;
}

}  // namespace unspike::rom
