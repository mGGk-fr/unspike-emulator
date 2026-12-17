// win32.h - the launcher calls that stay on Windows: the engine's console, the
// job that stops the game with this process, COM registration, and B2S.
#pragma once
#include <QString>

class QProcess;

namespace platform {

QString fileStamp(const QString& path, quint64 size);
void hideEngineConsole(QProcess& proc);
void assignKillOnClose(qint64 pid);
void errorBox(const QString& text);
struct RegNote {
    bool needed = false;
    QString text;
};
RegNote registration(const QString& root);
bool registerDll(const QString& dll);
void syncB2s(const QString& vpxDir, bool pluginsOn);

}  // namespace platform
