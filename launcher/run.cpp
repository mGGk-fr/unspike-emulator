#include "run.h"

#include "ini.h"
#include "rom_slim.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextStream>

#ifdef UNSPIKE_WINDOWS
#include "win32.h"
#endif

namespace {

QString cfgPath(const QString& root) { return QDir(root).filePath(QStringLiteral("config/launcher.ini")); }
QString keysPath(const QString& root) { return QDir(root).filePath(QStringLiteral("config/keys.ini")); }
QString cachePath(const QString& root) { return QDir(root).filePath(QStringLiteral("config/romcache.ini")); }

QString native(const QString& path) { return QDir::toNativeSeparators(path); }

void appendArg(QString& cmd, const QString& a) {
    if (!cmd.isEmpty()) cmd += QLatin1Char(' ');
    if (!a.isEmpty() && !a.contains(QRegularExpression(QStringLiteral("[\\s\"]")))) {
        cmd += a;
        return;
    }
    cmd += QLatin1Char('"');
    int bs = 0;
    for (QChar c : a) {
        if (c == QLatin1Char('\\')) {
            ++bs;
            continue;
        }
        if (c == QLatin1Char('"')) cmd += QString(bs * 2 + 1, QLatin1Char('\\'));
        else cmd += QString(bs, QLatin1Char('\\'));
        bs = 0;
        cmd += c;
    }
    cmd += QString(bs * 2, QLatin1Char('\\'));
    cmd += QLatin1Char('"');
}

QStringList splitBar(const QString& s) {
    QStringList out;
    for (const QString& p : s.split(QLatin1Char('|')))
        if (!p.isEmpty()) out.push_back(p);
    return out;
}

QStringList splitWords(const QString& s) {
    QStringList out;
    QString cur;
    bool q = false, any = false;
    for (QChar c : s) {
        if (c == QLatin1Char('"')) {
            q = !q;
            any = true;
            continue;
        }
        if (!q && c.isSpace()) {
            if (any || !cur.isEmpty()) out.push_back(cur);
            cur.clear();
            any = false;
            continue;
        }
        cur += c;
    }
    if (any || !cur.isEmpty()) out.push_back(cur);
    return out;
}

QString exeName(const char* win, const char* other) {
#ifdef UNSPIKE_WINDOWS
    Q_UNUSED(other);
    return QString::fromLatin1(win);
#else
    Q_UNUSED(win);
    return QString::fromLatin1(other);
#endif
}

void refuse(const QString& handoff, const QString& why) {
    if (!handoff.isEmpty()) {
        QSaveFile f(handoff);
        if (f.open(QIODevice::WriteOnly)) {
            f.write("error=" + why.toUtf8() + "\n");
            f.commit();
        }
    }
#ifdef UNSPIKE_WINDOWS
    platform::errorBox(why);
#else
    QTextStream(stderr) << why << '\n';
#endif
}

}  // namespace

Settings loadSettings(const QString& root) {
    Ini ini(cfgPath(root));
    Settings s;
    s.display = ini.get(QStringLiteral("launcher"), QStringLiteral("display"), QStringLiteral("1")) == QLatin1String("1");
    s.splash = ini.get(QStringLiteral("launcher"), QStringLiteral("splash"), QStringLiteral("1")) == QLatin1String("1");
    s.verbose = ini.get(QStringLiteral("launcher"), QStringLiteral("verbose"), QStringLiteral("0")) == QLatin1String("1");
    s.strace = ini.get(QStringLiteral("launcher"), QStringLiteral("strace"), QStringLiteral("0")) == QLatin1String("1");
    s.perf = ini.get(QStringLiteral("launcher"), QStringLiteral("perf"), QStringLiteral("0")) == QLatin1String("1");
    s.hwvideo = ini.get(QStringLiteral("launcher"), QStringLiteral("hwvideo"), QStringLiteral("1")) == QLatin1String("1");
    s.hz50 = ini.get(QStringLiteral("launcher"), QStringLiteral("hz"), QStringLiteral("60")) == QLatin1String("50");
    s.azahar = ini.get(QStringLiteral("launcher"), QStringLiteral("jit"), QStringLiteral("vita3k")) == QLatin1String("azahar");
    s.extra = ini.get(QStringLiteral("launcher"), QStringLiteral("extra_env"));
    s.last = ini.get(QStringLiteral("launcher"), QStringLiteral("last"));
    s.dofBackend = ini.get(QStringLiteral("dof"), QStringLiteral("backend"), QStringLiteral("off"));
    s.dof = s.dofBackend != QLatin1String("off");
    s.noBackglass = ini.get(QStringLiteral("dof"), QStringLiteral("b2s_backglass"), QStringLiteral("on")) == QLatin1String("off");
    return s;
}

void saveSettings(const QString& root, const Settings& s) {
    Ini ini(cfgPath(root));
    auto put = [&](const char* k, const QString& v) { ini.set(QStringLiteral("launcher"), QLatin1String(k), v); };
    put("display", s.display ? QStringLiteral("1") : QStringLiteral("0"));
    put("splash", s.splash ? QStringLiteral("1") : QStringLiteral("0"));
    put("verbose", s.verbose ? QStringLiteral("1") : QStringLiteral("0"));
    put("strace", s.strace ? QStringLiteral("1") : QStringLiteral("0"));
    put("perf", s.perf ? QStringLiteral("1") : QStringLiteral("0"));
    put("hwvideo", s.hwvideo ? QStringLiteral("1") : QStringLiteral("0"));
    put("hz", s.hz50 ? QStringLiteral("50") : QStringLiteral("60"));
    put("jit", s.azahar ? QStringLiteral("azahar") : QStringLiteral("vita3k"));
    put("extra_env", s.extra);
    put("last", s.last);
    QString backend = s.dofBackend;
    if (!s.dof) backend = QStringLiteral("off");
    else if (backend.isEmpty() || backend == QLatin1String("off")) backend = QStringLiteral("auto");
    ini.set(QStringLiteral("dof"), QStringLiteral("backend"), backend);
    ini.set(QStringLiteral("dof"), QStringLiteral("b2s_backglass"), s.noBackglass ? QStringLiteral("off") : QStringLiteral("on"));
    ini.save();
#ifdef UNSPIKE_WINDOWS
    const bool unspikeDof = s.dof && !s.noBackglass;
    platform::syncB2s(QDir(root).filePath(QStringLiteral("vpx")), !unspikeDof);
#endif
}

void loadKeys(const QString& root, unsigned keys[kKeyCount]) {
    Ini ini(keysPath(root));
    for (int i = 0; i < kKeyCount; ++i) {
        const QString def = QStringLiteral("0x%1").arg(kKeys[i].vk, 2, 16, QChar('0'));
        keys[i] = ini.get(QStringLiteral("keys"), QString::fromLatin1(kKeys[i].name), def).toUInt(nullptr, 0);
    }
}

void saveKeys(const QString& root, const unsigned keys[kKeyCount]) {
    Ini ini(keysPath(root));
    for (int i = 0; i < kKeyCount; ++i)
        ini.set(QStringLiteral("keys"), QString::fromLatin1(kKeys[i].name), QStringLiteral("0x%1").arg(keys[i], 2, 16, QChar('0')));
    ini.save();
}

QString keysSpec(const unsigned keys[kKeyCount]) {
    QString s;
    for (int i = 0; i < kKeyCount; ++i) {
        if (!s.isEmpty()) s += QLatin1Char(',');
        s += QString::fromLatin1(kKeys[i].name) + QStringLiteral("=0x%1").arg(keys[i], 2, 16, QChar('0'));
    }
    return s;
}

QString engineFile(const QString& root, const Settings& s) {
    const QString vita = QDir(root).filePath(exeName("unspike.exe", "unspike"));
    const QString aza = QDir(root).filePath(exeName("unspike-azahar.exe", "unspike-azahar"));
    if (!s.azahar) return QFileInfo::exists(vita) ? vita : QString();
    if (QFileInfo::exists(aza)) return aza;
    return QFileInfo::exists(vita) ? vita : QString();
}

bool enginePresent(const QString& root, const Settings& s) { return !engineFile(root, s).isEmpty(); }

QString buildCommand(const QString& root, const Settings& s, const Catalog& cat, const Card& card, const RomRow& rom,
                     const unsigned keys[kKeyCount], bool vpx, QString* note) {
    QString exe = engineFile(root, s);
    if (s.azahar && !QFileInfo::exists(QDir(root).filePath(exeName("unspike-azahar.exe", "unspike-azahar")))) {
        if (note && !vpx) *note = QStringLiteral("unspike-azahar is missing: the Vita3K engine is used.\n");
    }
    QString cmd;
    appendArg(cmd, native(exe));
    appendArg(cmd, QStringLiteral("--card"));
    appendArg(cmd, native(rom.path));
    appendArg(cmd, QStringLiteral("--root-part"));
    appendArg(cmd, QString::number(card.root));
    if (card.boot) {
        appendArg(cmd, QStringLiteral("--boot-part"));
        appendArg(cmd, QString::number(card.boot));
    }
    appendArg(cmd, QStringLiteral("--part"));
    appendArg(cmd, QStringLiteral("%1:/%2:/games/%2").arg(card.games).arg(card.game));
    appendArg(cmd, QStringLiteral("--overlay"));
    appendArg(cmd, native(QDir(root).filePath(QStringLiteral("runtime/guest"))) + QStringLiteral(":/opt/unspike"));
    appendArg(cmd, QStringLiteral("--upper"));
    appendArg(cmd, native(QDir(root).filePath(QStringLiteral("nvram/") + card.id)));
    appendArg(cmd, QStringLiteral("--volatile"));
    appendArg(cmd, native(QDir(root).filePath(QStringLiteral("tmp/") + card.id)));
    if (s.hz50) {
        appendArg(cmd, QStringLiteral("--mains-hz"));
        appendArg(cmd, QStringLiteral("50"));
    }
    if (!card.switches.isEmpty()) {
        appendArg(cmd, QStringLiteral("--switches"));
        appendArg(cmd, card.switches);
        appendArg(cmd, QStringLiteral("--keys"));
        appendArg(cmd, keysSpec(keys));
    }
    appendArg(cmd, QStringLiteral("--clearenv"));
    QStringList env = splitBar(cat.commonEnv);
    env += splitBar(card.env);
    if (!card.nodes.isEmpty()) env.push_back(QStringLiteral("PAD_NB_IDENT=/unspike/node_ident.txt"));
    if (!s.hwvideo) env.push_back(QStringLiteral("UNSPIKE_VIDEO_HW=0"));
    env += splitWords(s.extra);
    for (const QString& e : env) {
        appendArg(cmd, QStringLiteral("--env"));
        appendArg(cmd, e);
    }
    appendArg(cmd, QStringLiteral("--cwd"));
    appendArg(cmd, QStringLiteral("/games/") + card.game);
    const bool screen = vpx || s.display;
    if (vpx) {
        appendArg(cmd, QStringLiteral("--display"));
        appendArg(cmd, QStringLiteral("--no-activate"));
    } else if (s.display) {
        appendArg(cmd, QStringLiteral("--display"));
    }
    if (screen && s.splash) appendArg(cmd, QStringLiteral("--splash"));
    if (screen) {
        appendArg(cmd, QStringLiteral("--title"));
        appendArg(cmd, card.title);
    }
    if (s.strace) appendArg(cmd, QStringLiteral("--strace"));
    if (s.perf) {
        QDir().mkpath(QDir(root).filePath(QStringLiteral("logs/perf")));
        const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-"));
        appendArg(cmd, QStringLiteral("--perf"));
        appendArg(cmd, native(QDir(root).filePath(QStringLiteral("logs/perf/") + stamp + card.id + QStringLiteral(".jsonl"))));
    }
    if (s.verbose) appendArg(cmd, QStringLiteral("-v"));
    appendArg(cmd, QStringLiteral("--"));
    appendArg(cmd, QStringLiteral("./game"));
    return cmd;
}

void writeNodes(const QString& root, const Card& card) {
    if (card.nodes.isEmpty()) return;
    const QString dir = QDir(root).filePath(QStringLiteral("nvram/%1/unspike").arg(card.id));
    QDir().mkpath(dir);
    QString out = QStringLiteral("# from compat/roms.ini, written by unspike-launcher at each start\n");
    for (const QString& n : card.nodes.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QStringList f = n.split(QLatin1Char(':'));
        if (f.size() != 6) continue;
        out += QStringLiteral("node=%1 type=%2 part=%3 variant=%4 fw=%5 partno=%6\n")
                   .arg(f[0], f[1], f[2], f[3], f[4], f[5]);
    }
    QFile file(QDir(dir).filePath(QStringLiteral("node_ident.txt")));
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) file.write(out.toUtf8());
}

void ensureDirs(const QString& root) {
    for (const char* d : {"roms", "nvram", "config", "logs", "tmp", "vpx"}) QDir(root).mkpath(QString::fromLatin1(d));
}

QString md5File(const QString& path, quint64 size, std::atomic<bool>* cancel, int* pct) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash md5(QCryptographicHash::Md5);
    quint64 done = 0;
    while (!f.atEnd()) {
        if (cancel && *cancel) return {};
        const QByteArray chunk = f.read(8 << 20);
        if (chunk.isEmpty()) break;
        md5.addData(chunk);
        done += quint64(chunk.size());
        if (pct && size) *pct = int(done * 100 / size);
    }
    if (size && done != size) return {};
    return QString::fromLatin1(md5.result().toHex());
}

QString romStamp(const QString& path, quint64 size) {
#ifdef UNSPIKE_WINDOWS
    return platform::fileStamp(path, size);
#else
    return QString::number(size) + QLatin1Char('|') + QString::number(QFileInfo(path).lastModified().toMSecsSinceEpoch());
#endif
}

QString statusText(const RomRow& r) {
    switch (r.state) {
    case RomRow::Hashing: return QStringLiteral("checking %1 %").arg(r.pct);
    case RomRow::Ok:
        if (r.backup) return QStringLiteral("original kept");
        if (r.compact) return QStringLiteral("compressed");
        return QStringLiteral("ready");
    case RomRow::BadHash: return QStringLiteral("MD5 mismatch");
    case RomRow::Unknown: return QStringLiteral("unknown");
    case RomRow::Missing: return QStringLiteral("missing");
    }
    return {};
}

double LogWatch::fps() const {
    if (frames.size() < 2) return -1;
    const auto a = frames.first();
    const auto z = frames.last();
    if (z.second <= a.second) return -1;
    return 1000.0 * (z.first - a.first) / double(z.second - a.second);
}

void LogWatch::reset() {
    attractMs = -1;
    fatal.clear();
    line.clear();
    carry.clear();
    frames.clear();
}

QString LogWatch::take(const QByteArray& chunk, const QString& filter) {
    QString shown;
    const QString text = QString::fromLocal8Bit(chunk);
    for (QChar c : text) {
        if (c == QLatin1Char('\n')) {
            const QString full = line;
            line.clear();
            const QByteArray u = full.toUtf8();
            long framesN = 0, ms = 0;
            if (sscanf(u.constData(), "[eglshim] %ld frames in %ld ms", &framesN, &ms) == 2) {
                frames.push_back({framesN, ms});
                while (frames.size() > 8) frames.removeFirst();
                continue;
            }
            if (attractMs < 0 && full.contains(QLatin1String("[led] light show running"))) {
                const int cpos = full.lastIndexOf(QLatin1String(", "));
                attractMs = cpos >= 0 ? full.mid(cpos + 2).toLong() : 0;
            }
            if (full.contains(QLatin1String("FATAL")) || full.contains(QLatin1String("host exception")) ||
                full.contains(QLatin1String("SIGSEGV")))
                fatal = full;
            if (!filter.isEmpty() && !full.contains(filter)) continue;
            shown += full + QLatin1Char('\n');
        } else if (c != QLatin1Char('\r') && line.size() < 4096) {
            line += c;
        }
    }
    Q_UNUSED(carry);
    return shown;
}

namespace {

bool shimPresent(const QString& root) {
    return QFileInfo::exists(QDir(root).filePath(QStringLiteral("runtime/guest/lib/hwshim.so")));
}

int runEngine(const QString& root, const QString& cmd, const QString& logPath, const QString& handoff, const QString& ready) {
    QProcess proc;
    proc.setWorkingDirectory(root);
    proc.setProcessChannelMode(QProcess::MergedChannels);
    proc.setStandardInputFile(QProcess::nullDevice());
#ifdef UNSPIKE_WINDOWS
    platform::hideEngineConsole(proc);
#endif
    proc.startCommand(cmd);
    if (!proc.waitForStarted(15000)) return 1;
#ifdef UNSPIKE_WINDOWS
    platform::assignKillOnClose(proc.processId());
#endif
    QFile log(logPath);
    log.open(QIODevice::WriteOnly | QIODevice::Truncate);
    if (log.isOpen()) log.write("> " + cmd.toUtf8() + "\n");
    bool said = false;
    QString line;
    while (proc.state() != QProcess::NotRunning || proc.bytesAvailable()) {
        proc.waitForReadyRead(200);
        const QByteArray chunk = proc.readAll();
        if (chunk.isEmpty()) continue;
        if (log.isOpen()) {
            log.write(chunk);
            log.flush();
        }
        if (said) continue;
        for (char c : chunk) {
            if (c != '\n') {
                if (line.size() < 512) line += QLatin1Char(c);
                continue;
            }
            if (line.startsWith(QLatin1String("[input] "))) {
                QSaveFile f(handoff);
                if (!handoff.isEmpty() && f.open(QIODevice::WriteOnly)) {
                    f.write(ready.toUtf8());
                    f.commit();
                }
                said = true;
                break;
            }
            line.clear();
        }
    }
    proc.waitForFinished(3000);
    const int code = proc.exitCode();
    if (log.isOpen()) {
        log.write(QStringLiteral("\n[unspike-launcher] unspike exited, code %1 (0x%2)\n").arg(code).arg(uint(code), 0, 16).toUtf8());
    }
    if (!said && !handoff.isEmpty()) {
        QSaveFile f(handoff);
        if (f.open(QIODevice::WriteOnly)) {
            f.write("error=the game ended before its switches were up (see " + logPath.toUtf8() + ")\n");
            f.commit();
        }
    }
    return code;
}

RomRow findCard(const QString& root, const Catalog& cat, const QString& gameOrEmpty, const QString& path) {
    RomRow pick;
    const QFileInfo info(path);
    if (!info.exists()) return pick;
    auto sized = [&](quint64 sz) {
        for (const Card& c : cat.cards)
            if (c.size == sz && (gameOrEmpty.isEmpty() || c.game == gameOrEmpty)) return true;
        return false;
    };
    QString idPath = path;
    quint64 idSize = quint64(info.size());
    bool compact = false;
    if (!sized(idSize)) {
        if (unspike::rom::isBackupName(info.fileName())) return pick;
        const QString orig = unspike::rom::backupSibling(path);
        const QFileInfo oi(orig);
        if (!oi.exists()) return pick;
        idPath = orig;
        idSize = quint64(oi.size());
        compact = true;
        if (!sized(idSize)) return pick;
    }
    const QFileInfo idInfo(idPath);
    const QString stamp = romStamp(idPath, idSize);
    Ini cache(cachePath(root));
    QString md5;
    const QString cached = cache.get(QStringLiteral("md5"), idInfo.fileName());
    if (cached.startsWith(stamp + QLatin1Char('|'))) md5 = cached.mid(stamp.size() + 1);
    if (md5.isEmpty()) {
        md5 = md5File(idPath, idSize, nullptr, nullptr);
        if (!md5.isEmpty()) {
            cache.set(QStringLiteral("md5"), idInfo.fileName(), stamp + QLatin1Char('|') + md5);
            cache.save();
        }
    }
    for (int i = 0; i < cat.cards.size(); ++i) {
        if (cat.cards[i].size == idSize && cat.cards[i].md5.compare(md5, Qt::CaseInsensitive) == 0 &&
            (gameOrEmpty.isEmpty() || cat.cards[i].game == gameOrEmpty)) {
            pick.path = path;
            pick.name = info.fileName();
            pick.size = quint64(info.size());
            pick.state = RomRow::Ok;
            pick.card = i;
            pick.compact = compact;
            pick.backup = unspike::rom::isBackupName(info.fileName());
        }
    }
    return pick;
}

}  // namespace

int vpxMain(const QString& root, const QString& game, const QString& handoff) {
    ensureDirs(root);
    const Catalog cat = loadCatalog();
    if (cat.cards.isEmpty()) {
        refuse(handoff, QStringLiteral("This UnSpike build knows no card image."));
        return 1;
    }
    if (!shimPresent(root)) {
        refuse(handoff, QStringLiteral("runtime/guest/lib/hwshim.so is missing: the UnSpike folder is incomplete."));
        return 1;
    }
    const Settings settings = loadSettings(root);
    if (!enginePresent(root, settings)) {
        refuse(handoff, QStringLiteral("This system has no UnSpike engine, so a game cannot be started."));
        return 1;
    }
    unsigned keys[kKeyCount];
    loadKeys(root, keys);
    RomRow pick;
    const QDir roms(QDir(root).filePath(QStringLiteral("roms")));
    for (const QFileInfo& info : roms.entryInfoList(QDir::Files)) {
        const QString name = info.fileName();
        if (name.endsWith(QLatin1String(".part"), Qt::CaseInsensitive)) continue;
        if (unspike::rom::isBackupName(name) &&
            QFileInfo::exists(unspike::rom::withoutBackupSuffix(info.absoluteFilePath())))
            continue;
        pick = findCard(root, cat, game, info.absoluteFilePath());
        if (pick.card >= 0) break;
    }
    if (pick.card < 0) {
        QString titles;
        for (const Card& c : cat.cards)
            if (c.game == game) titles += QStringLiteral("\n  %1 (%2)").arg(c.title, c.file);
        refuse(handoff, QStringLiteral("No card image of %1 in %2.%3")
                            .arg(game, roms.absolutePath(), titles.isEmpty() ? QString() : QStringLiteral("\nUnSpike runs:") + titles));
        return 1;
    }
    const Card& card = cat.cards[pick.card];
    writeNodes(root, card);
    const QString cmd = buildCommand(root, settings, cat, card, pick, keys, true, nullptr);
    const QString logp = QDir(root).filePath(QStringLiteral("logs/%1.log").arg(card.id));
    const QString ready = QStringLiteral("tmp=%1\nlog=%2\n")
                              .arg(native(QDir(root).filePath(QStringLiteral("tmp/") + card.id)), native(logp));
    return runEngine(root, cmd, logp, handoff, ready);
}

int commandMain(const QString& root, const QString& cardPath, const QString& outPath) {
    auto say = [&](const QString& text, int code) {
        QFile f(outPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(text.toUtf8());
        return code;
    };
    ensureDirs(root);
    const Catalog cat = loadCatalog();
    if (cat.cards.isEmpty()) return say(QStringLiteral("no compat/roms.ini\n"), 1);
    if (!QFileInfo::exists(cardPath)) return say(QStringLiteral("no such file\n"), 1);
    const Settings settings = loadSettings(root);
    unsigned keys[kKeyCount];
    loadKeys(root, keys);
    // findCard knows a compact image by its .original sibling
    const RomRow pick = findCard(root, cat, {}, cardPath);
    if (pick.card < 0) {
        const quint64 size = quint64(QFileInfo(cardPath).size());
        bool sized = false;
        for (const Card& c : cat.cards) sized |= c.size == size;
        if (!sized) return say(QStringLiteral("not a known card size\n"), 1);
        Ini cache(cachePath(root));
        const QString md5 = cache.get(QStringLiteral("md5"), QFileInfo(cardPath).fileName());
        const int bar = md5.lastIndexOf(QLatin1Char('|'));
        return say(QStringLiteral("unknown card (MD5 %1)\n").arg(bar < 0 ? md5 : md5.mid(bar + 1)), 1);
    }
    const Card& card = cat.cards[pick.card];
    writeNodes(root, card);
    return say(card.id + QLatin1Char('\n') + buildCommand(root, settings, cat, card, pick, keys, true, nullptr) + QLatin1Char('\n'), 0);
}
