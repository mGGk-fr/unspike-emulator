// ini.h - read and write the launcher's ini files (config/launcher.ini, keys.ini,
// romcache.ini). The same text GetPrivateProfileString reads, so a file written
// by an older launcher still loads, and Visual Pinball's connector still reads it.
#pragma once
#include <QString>
#include <QList>
#include <utility>

class Ini {
public:
    explicit Ini(QString path);
    QString get(const QString& section, const QString& key, const QString& fallback = {}) const;
    void set(const QString& section, const QString& key, const QString& value);
    bool save() const;

private:
    QString path_;
    QList<QPair<QString, QList<QPair<QString, QString>>>> sections_;
    int ensure(const QString& section);
};
