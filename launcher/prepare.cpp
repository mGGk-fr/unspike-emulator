#include "prepare.h"

#include "catalog.h"
#include "win32.h"

#include "patch_table.h"
#include "unspike_vbs.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <algorithm>

namespace {

QString fromW(const std::wstring& s) { return QString::fromStdWString(s); }
std::wstring toW(const QString& s) { return s.toStdWString(); }

bool sameFile(const QString& a, const QString& b) { return a.compare(b, Qt::CaseInsensitive) == 0; }

}  // namespace

bool writeSystemScript(const QString& dir) {
    QDir().mkpath(dir);
    QFile f(QDir(dir).filePath(QStringLiteral("UnSpike.vbs")));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(reinterpret_cast<const char*>(kUnSpikeVbs), sizeof kUnSpikeVbs) == qint64(sizeof kUnSpikeVbs);
}

static bool scriptCurrent(const QString& dir) {
    QFile f(QDir(dir).filePath(QStringLiteral("UnSpike.vbs")));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray have = f.readAll();
    return have.size() == qint64(sizeof kUnSpikeVbs) &&
           memcmp(have.constData(), kUnSpikeVbs, sizeof kUnSpikeVbs) == 0;
}

QVector<TableRow> scanTables(const QString& root) {
    QVector<TableRow> rows;
    const QString dir = QDir(root).filePath(QStringLiteral("vpx"));
    const auto recs = unspike::vpx::read_prepared(toW(dir));
    for (const auto& ti : unspike::vpx::all_tables()) {
        if (ti.output.empty()) continue;
        const QString out = QString::fromUtf8(ti.output);
        if (!QFileInfo::exists(QDir(dir).filePath(out))) continue;
        const unspike::vpx::PreparedRecord* rec = nullptr;
        for (const auto& r : recs)
            if (sameFile(fromW(r.file), out)) rec = &r;
        TableRow row;
        row.dstFile = out;
        row.name = QString::fromUtf8(ti.name);
        row.stem = QString::fromUtf8(ti.stem);
        row.describe = QString::fromUtf8(ti.describe);
        row.fromDescribe = QString::fromUtf8(ti.from_describe);
        row.buildsOn = ti.builds_on;
        if (rec) {
            row.known = true;
            row.source = fromW(rec->source);
            row.base = fromW(rec->base);
            row.current = QString::fromUtf8(rec->stem) == row.stem && rec->rev >= ti.rev;
            row.status = row.current ? QStringLiteral("up to date") : QStringLiteral("to update");
        } else {
            row.status = QStringLiteral("patch not recorded");
        }
        bool replaced = false;
        for (auto& x : rows) {
            if (x.system || !sameFile(x.dstFile, out)) continue;
            if (rec && QString::fromUtf8(rec->stem) == row.stem) x = row;
            replaced = true;
            break;
        }
        if (!replaced) rows.push_back(row);
    }
    std::sort(rows.begin(), rows.end(), [](const TableRow& a, const TableRow& b) {
        const QString ka = sortKey(a.name), kb = sortKey(b.name);
        return ka != kb ? ka < kb : a.name < b.name;
    });
    if (!rows.isEmpty()) {
        TableRow vbs;
        vbs.system = true;
        vbs.name = QStringLiteral("UnSpike.vbs (system script)");
        vbs.current = scriptCurrent(dir);
        vbs.status = vbs.current ? QStringLiteral("up to date") : QStringLiteral("to update");
        rows.push_back(vbs);
    }
    return rows;
}

QString tablesBlurb(const QVector<TableRow>& rows) {
    int count = 0, todo = 0;
    bool vbs = false;
    for (const auto& r : rows) {
        if (r.system) vbs = !r.current;
        else {
            ++count;
            todo += !r.current;
        }
    }
    if (todo) return QStringLiteral("%1 table%2 to update").arg(todo).arg(todo == 1 ? QString() : QStringLiteral("s"));
    if (vbs) return QStringLiteral("UnSpike.vbs to update");
    if (!count) return QStringLiteral("Visual Pinball tables and their patch");
    return QStringLiteral("%1 table%2 prepared, all up to date").arg(count).arg(count == 1 ? QString() : QStringLiteral("s"));
}

QString patchBehind(const QString& root, const TableOpt& table) {
    const QString dir = QDir(root).filePath(QStringLiteral("vpx"));
    for (const auto& r : unspike::vpx::read_prepared(toW(dir))) {
        if (!sameFile(fromW(r.file), table.output)) continue;
        if (QString::fromUtf8(r.stem) == table.stem && r.rev >= table.rev) return {};
        return QStringLiteral("UnSpike patches it better now (patch rev %1 → %2)").arg(r.rev).arg(table.rev);
    }
    if (!QFileInfo::exists(QDir(dir).filePath(table.output))) return {};
    return QStringLiteral("it was prepared by an UnSpike that did not record its patch");
}

PrepOut prepareOne(const QString& root, const QString& src, const QStringList& only, const QString& base,
                   const PrepProgress& progress) {
    PrepOut out;
    const QString dir = QDir(root).filePath(QStringLiteral("vpx"));
    QDir().mkpath(dir);
    std::vector<std::string> stems;
    for (const QString& s : only) stems.push_back(s.toUtf8().toStdString());
    unspike::vpx::Prepared prep;
    std::string err;
    constexpr int steps = unspike::vpx::kPrepareSteps + 1;
    auto step = [&](int i, int, const char* what) {
        if (progress) progress(i, steps, QString::fromUtf8(what));
    };
    out.ok = unspike::vpx::prepare_table(toW(src), toW(dir), prep, err, stems, step, toW(base));
    if (!out.ok) {
        out.err = QString::fromStdString(err);
        return out;
    }
    step(steps, steps, "Registering UnSpike.Controller");
    writeSystemScript(dir);
    const QString dll = QDir(root).filePath(QStringLiteral("unspike-vpx.dll"));
    out.registered = QFileInfo::exists(dll) && platform::registerDll(dll);
    out.rev = prep.rev;
    out.dst = fromW(prep.dst);
    return out;
}
