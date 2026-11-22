#ifndef UFSX_UTILS_H
#define UFSX_UTILS_H

#include <QString>

// Helpers used only by the stub executable.  They are kept out of the header
// bodies on purpose: definitions in a header are one ODR violation away from
// "multiple definition" link errors as soon as a second translation unit
// appears.
namespace ufsx {

// Sends qDebug/qWarning/qCritical/qFatal to OutputDebugString (readable with
// DebugView or a debugger) and appends to %TEMP%/uSFX.log (truncated past
// 256 KiB).  Install it before anything logs: the stub is linked as a
// /SUBSYSTEM:WINDOWS binary, so Qt's default handler writes into a console
// that does not exist.
void installMessageHandler();

// Modal message box backed by the Win32 API - no QtGui/QtWidgets dependency,
// which would otherwise add megabytes to the stub.
void showMessage(const QString &text, bool isError = false);

// Per-run directory identity.  Concurrent runs of the same installer never
// share (or delete) each other's files.
QString randomSuffix();
QString workDirPath(const QString &suffix);
bool ensureWorkDir(const QString &suffix);
bool removeWorkDir(const QString &suffix);

} // namespace ufsx

#endif // UFSX_UTILS_H
