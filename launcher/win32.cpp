#include "win32.h"

#include "../engine/vpx/b2s_settings.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace platform {

QString fileStamp(const QString& path, quint64 size) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(reinterpret_cast<const wchar_t*>(path.utf16()), GetFileExInfoStandard, &fa))
        return QString::number(size) + QLatin1Char('|') + QString::number(QFileInfo(path).lastModified().toMSecsSinceEpoch());
    return QStringLiteral("%1|%2%3")
        .arg(size)
        .arg(fa.ftLastWriteTime.dwHighDateTime, 8, 16, QChar('0'))
        .arg(fa.ftLastWriteTime.dwLowDateTime, 8, 16, QChar('0'));
}

void hideEngineConsole(QProcess& proc) {
    proc.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) {
        a->flags |= CREATE_NO_WINDOW;
        a->startupInfo->dwFlags |= STARTF_USESHOWWINDOW;
        a->startupInfo->wShowWindow = SW_HIDE;
    });
}

void assignKillOnClose(qint64 pid) {
    static HANDLE job = nullptr;
    if (!job) {
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(pid));
    if (h) {
        AssignProcessToJobObject(job, h);
        CloseHandle(h);
    }
}

void errorBox(const QString& text) {
    MessageBoxW(nullptr, reinterpret_cast<const wchar_t*>(text.utf16()), L"UnSpike for Visual Pinball",
                MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
}

static QString fullPath(const QString& p) {
    wchar_t f[MAX_PATH * 2];
    const DWORD n = GetFullPathNameW(reinterpret_cast<const wchar_t*>(p.utf16()), MAX_PATH * 2, f, nullptr);
    return n && n < MAX_PATH * 2 ? QString::fromWCharArray(f) : p;
}

RegNote registration(const QString& root) {
    RegNote n;
    const QString local = QDir(root).filePath(QStringLiteral("unspike-vpx.dll"));
    if (!QFileInfo::exists(local)) return n;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Classes\\CLSID\\{6F3B2A1E-8C4D-4E7A-9B15-2D7E0C9A4F61}\\InprocServer32", 0, KEY_READ,
                      &key) != ERROR_SUCCESS)
        return n;
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD bytes = sizeof buf - sizeof(wchar_t);
    DWORD type = 0;
    const LONG st = RegQueryValueExW(key, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(buf), &bytes);
    RegCloseKey(key);
    if (st != ERROR_SUCCESS) return n;
    const QString registered = QString::fromWCharArray(buf);
    if (!registered.isEmpty() && fullPath(registered).compare(fullPath(local), Qt::CaseInsensitive) == 0) return n;
    const bool gone = registered.isEmpty() || !QFileInfo::exists(registered);
    n.needed = true;
    n.text = QStringLiteral(
                 "The Visual Pinball connector registered for Windows (UnSpike.Controller) is not this UnSpike's.\n\n"
                 "Registered:\n    %1%2\nThis UnSpike:\n    %3\n\n"
                 "Until it is updated, prepared tables start %4, not this one.\n\n"
                 "Register this folder's unspike-vpx.dll now?")
                 .arg(registered.isEmpty() ? QStringLiteral("(no file)") : registered,
                      gone ? QStringLiteral("\n    (this file no longer exists)") : QString(), local,
                      gone ? QStringLiteral("nothing") : QStringLiteral("the other folder's UnSpike"));
    return n;
}

bool registerDll(const QString& dll) {
    HMODULE m = LoadLibraryW(reinterpret_cast<const wchar_t*>(dll.utf16()));
    if (!m) return false;
    using Reg = HRESULT(__stdcall*)();
    auto fn = reinterpret_cast<Reg>(GetProcAddress(m, "DllRegisterServer"));
    const HRESULT hr = fn ? fn() : E_FAIL;
    FreeLibrary(m);
    return SUCCEEDED(hr);
}

void syncB2s(const QString& vpxDir, bool pluginsOn) {
    if (!QFileInfo::exists(vpxDir)) return;
    unspike::b2s::set_plugins(vpxDir.toStdWString(), pluginsOn);
}

}  // namespace platform
