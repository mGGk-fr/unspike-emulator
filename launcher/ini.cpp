#include "ini.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

Ini::Ini(QString path) : path_(std::move(path)) {
    QFile f(path_);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QByteArray raw = f.readAll();
    QString text;
    if (raw.size() >= 2 && uchar(raw[0]) == 0xFF && uchar(raw[1]) == 0xFE) {
        text = QString::fromUtf16(reinterpret_cast<const char16_t*>(raw.constData() + 2), (raw.size() - 2) / 2);
    } else if (raw.startsWith("\xEF\xBB\xBF")) {
        text = QString::fromUtf8(raw.mid(3));
    } else if (raw.contains('\0')) {
        text = QString::fromUtf16(reinterpret_cast<const char16_t*>(raw.constData()), raw.size() / 2);
    } else {
        text = QString::fromUtf8(raw);
    }
    QString section;
    for (QString line : text.split('\n')) {
        if (line.endsWith('\r')) line.chop(1);
        const QString t = line.trimmed();
        if (t.isEmpty() || t.startsWith(';') || t.startsWith('#')) continue;
        if (t.startsWith('[') && t.contains(']')) {
            section = t.mid(1, t.indexOf(']') - 1).trimmed();
            ensure(section);
            continue;
        }
        const int eq = t.indexOf('=');
        if (eq < 0 || section.isEmpty()) continue;
        const int s = ensure(section);
        sections_[s].second.push_back({t.left(eq).trimmed(), t.mid(eq + 1).trimmed()});
    }
}

int Ini::ensure(const QString& section) {
    for (int i = 0; i < sections_.size(); ++i)
        if (sections_[i].first.compare(section, Qt::CaseInsensitive) == 0) return i;
    sections_.push_back({section, {}});
    return sections_.size() - 1;
}

QString Ini::get(const QString& section, const QString& key, const QString& fallback) const {
    for (const auto& s : sections_) {
        if (s.first.compare(section, Qt::CaseInsensitive) != 0) continue;
        for (const auto& kv : s.second)
            if (kv.first.compare(key, Qt::CaseInsensitive) == 0) return kv.second;
    }
    return fallback;
}

void Ini::set(const QString& section, const QString& key, const QString& value) {
    auto& keys = sections_[ensure(section)].second;
    for (auto& kv : keys)
        if (kv.first.compare(key, Qt::CaseInsensitive) == 0) {
            kv.second = value;
            return;
        }
    keys.push_back({key, value});
}

bool Ini::save() const {
    QDir().mkpath(QFileInfo(path_).absolutePath());
    QSaveFile f(path_);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    QByteArray out;
    for (const auto& s : sections_) {
        out += '[';
        out += s.first.toUtf8();
        out += "]\r\n";
        for (const auto& kv : s.second) {
            out += kv.first.toUtf8();
            out += '=';
            out += kv.second.toUtf8();
            out += "\r\n";
        }
    }
    if (f.write(out) != out.size()) return false;
    return f.commit();
}
