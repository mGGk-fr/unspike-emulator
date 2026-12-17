#include "catalog.h"

#include "compat_ini.h"
#include "wizard_ini.h"

#ifdef UNSPIKE_HAS_PATCHER
#include "patch_table.h"
#endif

#include <QHash>
#include <algorithm>

namespace {

QString trim(QString s) { return s.trimmed(); }

struct Sec {
    QString name;
    QList<QPair<QString, QString>> keys;
};

QVector<Sec> parse(const unsigned char* text, size_t n) {
    QVector<Sec> out;
    QString cur = QString::fromUtf8(reinterpret_cast<const char*>(text), int(n));
    if (cur.startsWith(QChar(0xFEFF))) cur.remove(0, 1);
    for (QString line : cur.split('\n')) {
        if (line.endsWith('\r')) line.chop(1);
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(';') || line.startsWith('#')) continue;
        if (line.startsWith('[') && line.contains(']')) {
            out.push_back({line.mid(1, line.indexOf(']') - 1).trimmed(), {}});
            continue;
        }
        const int eq = line.indexOf('=');
        if (eq < 0 || out.isEmpty()) continue;
        out.back().keys.push_back({trim(line.left(eq)), trim(line.mid(eq + 1))});
    }
    return out;
}

QString get(const Sec& s, const char* key, const QString& fallback = {}) {
    for (const auto& kv : s.keys)
        if (kv.first.compare(QLatin1String(key), Qt::CaseInsensitive) == 0) return kv.second;
    return fallback;
}

#ifdef UNSPIKE_HAS_PATCHER
TableOpt fromInfo(const unspike::vpx::TableInfo& t) {
    TableOpt o;
    o.stem = QString::fromUtf8(t.stem);
    o.name = QString::fromUtf8(t.name);
    o.by = QString::fromUtf8(t.by);
    o.describe = QString::fromUtf8(t.describe);
    o.url = QString::fromUtf8(t.url);
    o.output = QString::fromUtf8(t.output);
    o.fromDescribe = QString::fromUtf8(t.from_describe);
    o.fromUrl = QString::fromUtf8(t.from_url);
    o.rev = t.rev;
    o.buildsOn = t.builds_on;
    return o;
}
#endif

}  // namespace

QString sortKey(const QString& title) {
    QString k = title.toLower();
    if (k.startsWith(QLatin1String("the "))) k.remove(0, 4);
    return k;
}

Catalog loadCatalog() {
    Catalog cat;
    const auto roms = parse(kCompatIni, sizeof kCompatIni);
    for (const auto& s : roms) {
        if (s.name == QLatin1String("_common")) {
            cat.commonEnv = get(s, "env");
            continue;
        }
        if (s.name.isEmpty() || s.name.startsWith('_')) continue;
        Card c;
        c.id = s.name;
        c.title = get(s, "title", s.name);
        c.file = get(s, "file");
        c.md5 = get(s, "md5").toLower();
        c.game = get(s, "game");
        c.env = get(s, "env");
        c.switches = get(s, "switches");
        c.nodes = get(s, "nodes");
        c.size = get(s, "size", QStringLiteral("0")).toULongLong();
        c.root = get(s, "root_part", QStringLiteral("2")).toInt();
        c.boot = get(s, "boot_part", QStringLiteral("1")).toInt();
        c.games = get(s, "games_part", QStringLiteral("3")).toInt();
        if (!c.game.isEmpty() && c.size && c.md5.size() == 32) cat.cards.push_back(c);
    }
    std::stable_sort(cat.cards.begin(), cat.cards.end(), [](const Card& a, const Card& b) {
        const QString ka = sortKey(a.title), kb = sortKey(b.title);
        return ka != kb ? ka < kb : a.title < b.title;
    });

    const auto wiz = parse(kWizardIni, sizeof kWizardIni);
    QString commonUrl;
    QHash<QString, const Sec*> byId;
    for (const auto& s : wiz) {
        if (s.name == QLatin1String("_common")) commonUrl = get(s, "rom_url");
        else byId.insert(s.name.toLower(), &s);
    }
    for (int i = 0; i < cat.cards.size(); ++i) {
        WizCard w;
        w.card = i;
        w.romUrl = commonUrl;
        const Card& c = cat.cards[i];
        QStringList stems;
        if (const Sec* s = byId.value(c.id.toLower(), nullptr)) {
            if (const QString u = get(*s, "rom_url"); !u.isEmpty()) w.romUrl = u;
            w.tableUrl = get(*s, "table_url");
            w.romZip = get(*s, "rom_zip");
            for (const QString& t : get(*s, "tables").split(',', Qt::SkipEmptyParts)) {
                const QString st = t.trimmed();
                if (!st.isEmpty()) stems.push_back(st);
            }
        }
        if (w.romZip.isEmpty()) w.romZip = c.file + QStringLiteral(".zip");
#ifdef UNSPIKE_HAS_PATCHER
        const auto infos = stems.isEmpty() ? unspike::vpx::tables_for_game(c.game.toUtf8().toStdString())
                                           : unspike::vpx::tables_by_stem([&] {
                                                 std::vector<std::string> v;
                                                 for (const QString& st : stems) v.push_back(st.toUtf8().toStdString());
                                                 return v;
                                             }());
        for (const auto& t : infos) w.tables.push_back(fromInfo(t));
#else
        for (const QString& st : stems) {
            TableOpt o;
            o.stem = st;
            o.name = st;
            w.tables.push_back(o);
        }
#endif
        cat.wizard.push_back(w);
    }
    return cat;
}
