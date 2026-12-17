// prepare.h - prepare a Visual Pinball table and list the copies already in vpx/.
// Compiled only where the patcher builds (Windows).
#pragma once
#include "catalog.h"

#include <QString>
#include <QVector>
#include <functional>

struct TableRow {
    QString name, status, source, base, stem, describe, fromDescribe, dstFile;
    bool system = false;
    bool current = false;
    bool known = false;
    bool buildsOn = false;
};

struct PrepOut {
    bool ok = false;
    bool registered = false;
    QString err, dst;
    int rev = 0;
};

QVector<TableRow> scanTables(const QString& root);
QString tablesBlurb(const QVector<TableRow>& rows);
QString patchBehind(const QString& root, const TableOpt& table);

using PrepProgress = std::function<void(int step, int steps, const QString& what)>;
PrepOut prepareOne(const QString& root, const QString& src, const QStringList& only, const QString& base,
                   const PrepProgress& progress = {});
bool writeSystemScript(const QString& dir);
