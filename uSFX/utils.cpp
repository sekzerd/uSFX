#include "utils.h"

#include <QDateTime>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QMutex>

#include <QUuid>
#include <QtDebug>
#include <QtGlobal>

#ifdef Q_OS_WIN
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace {

// The log is only a diagnostic aid; keep it small.
constexpr qint64 kLogLimit = 256 * 1024;

// Single sink for all logging.  Never call qDebug()/qWarning() from in here:
// the default handler would re-enter this function and recurse until the stack
// blows up (the previous implementation did exactly that in debug builds).
void logHandler(QtMsgType type, const QMessageLogContext &context, const QString &msg) {
    const char *level = "Debug";
    switch (type) {
    case QtDebugMsg:    level = "Debug";    break;
    case QtInfoMsg:     level = "Info";     break;
    case QtWarningMsg:  level = "Warning";  break;
    case QtCriticalMsg: level = "Critical"; break;
    case QtFatalMsg:    level = "Fatal";    break;
    }

    QString line = QStringLiteral("[%1] %2 %3")
                       .arg(level)
                       .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss.zzz")))
                       .arg(msg);
    if (context.file) {
        line += QStringLiteral(" (%1:%2)").arg(context.file).arg(context.line);
    }

#ifdef Q_OS_WIN
    // A windowed (console-less) process can only be observed through the
    // debugger channel; that is the cheap, allocation-light path for release.
    OutputDebugStringW(reinterpret_cast<const wchar_t *>(line.utf16()));
    OutputDebugStringW(L"\n");
#endif

    // Both builds also keep a log next to the extracted payload: the stub is a
    // windowed binary, so a failed run otherwise leaves nothing behind to look
    // at.  It is truncated once it grows past kLogLimit so it cannot grow
    // without bound on a machine that runs the installer often.
    static QMutex mutex;
    QMutexLocker locker(&mutex);
    const QString logPath = QDir(QDir::tempPath()).filePath(QStringLiteral("uSFX.log"));
    const bool truncate = QFileInfo(logPath).size() > kLogLimit;
    QFile file(logPath);
    if (file.open(QIODevice::WriteOnly | (truncate ? QIODevice::Truncate : QIODevice::Append) | QIODevice::Text)) {
        file.write(line.toUtf8());
        file.write("\n");
    }
}

} // namespace

namespace ufsx {

void installMessageHandler() {
    qInstallMessageHandler(logHandler);
}

void showMessage(const QString &text, bool isError) {
#ifdef Q_OS_WIN
    // Unattended runs (CI, scripted deployment) opt out with UFSX_NO_UI=1;
    // a modal dialog would otherwise block a windowed process forever.
    if (qEnvironmentVariableIsSet("UFSX_NO_UI")) {
        return;
    }
    MessageBoxW(nullptr, reinterpret_cast<const wchar_t *>(text.utf16()), L"uSFX",
                isError ? (MB_OK | MB_ICONERROR | MB_TOPMOST)
                        : (MB_OK | MB_ICONINFORMATION | MB_TOPMOST));
#else
    Q_UNUSED(text)
    Q_UNUSED(isError)
#endif
}

QString randomSuffix() {
    return QUuid::createUuid().toString().remove(QLatin1Char('{')).remove(QLatin1Char('}'));
}

QString workDirPath(const QString &suffix) {
    return QDir(QDir::tempPath()).filePath(QStringLiteral("uSFX_") + suffix);
}

bool ensureWorkDir(const QString &suffix) {
    return QDir().mkpath(workDirPath(suffix));
}

bool removeWorkDir(const QString &suffix) {
    return QDir(workDirPath(suffix)).removeRecursively();
}

} // namespace ufsx
