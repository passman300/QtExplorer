#include "elevation.h"

#include <QCoreApplication>
#include <QDir>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

namespace Elevation {

bool isElevated()
{
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION e = {};
    DWORD size = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &size);
    CloseHandle(token);
    return ok && e.TokenIsElevated;
#else
    return true;
#endif
}

bool relaunchElevated(const QStringList &args)
{
#ifdef Q_OS_WIN
    const std::wstring exe =
        QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
    QStringList quoted;
    for (const QString &a : args)
        quoted << (QLatin1Char('"') + a + QLatin1Char('"'));
    const std::wstring params = quoted.join(QLatin1Char(' ')).toStdWString();

    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC;
    sei.lpVerb = L"runas";
    sei.lpFile = exe.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei);
#else
    Q_UNUSED(args);
    return false;
#endif
}

} // namespace Elevation
