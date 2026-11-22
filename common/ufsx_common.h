#ifndef UFSX_COMMON_H
#define UFSX_COMMON_H

/**
 * Definitions shared by the packer (uPack) and the stub (uSFX).
 *
 * Container layout, written by `uPack --sfx` and read by the stub:
 *
 *     [ stub.exe ][ config block ][ payload ]
 *
 * The config block is plain INI text framed by two ASCII flags:
 *
 *     #!%__uSFX_SPLIT_START_dd5de4df__%!#\r\n
 *     [app]\r\n
 *     entry="setup.exe"\r\n
 *     #!%__uSFX_SPLIT_END_dd5de4df__%!#\r\n
 *
 * Everything after the end flag is the payload: a zip archive whose bytes are
 * transformed with a bytewise NOT (0xFF - b).  The transformation is
 * obfuscation, not encryption - it only stops archive tools from opening the
 * payload by accident.  Do not store secrets in it.
 *
 * The flags are deliberately kept in the source of both binaries, so they also
 * appear inside the stub's read-only data; the stub therefore anchors on a
 * START_FLAG that is immediately followed by "[app]" (CRLF or LF both work)
 * and never on the bare start flag.
 *
 * This header is header-only on purpose: both projects just add
 * `INCLUDEPATH += $$PWD/../common`.
 */

#include <QByteArray>
#include <QString>
#include <QtGlobal>

namespace ufsx {

constexpr auto kVersion = "1.1.0";

constexpr auto kSplitFlagStart = "#!%__uSFX_SPLIT_START_dd5de4df__%!#";
constexpr auto kSplitFlagEnd = "#!%__uSFX_SPLIT_END_dd5de4df__%!#";

constexpr auto kConfigGroup = "app";
constexpr auto kEntryKey = "app/entry";

// First four bytes of a zip local file header; used to skip padding between the
// end flag and the archive.
constexpr auto kZipSignature = "PK\x03\x04";

// Exit codes shared by both tools.
enum ExitCode {
    ExitOk = 0,             // success
    ExitInvalidInput = 1,   // stub: markers missing/truncated, unusable config
                            // packer: bad command line
    ExitNoWorkDir = 2,      // stub: temporary directory could not be created
    ExitUnpackFailed = 3,   // stub: payload could not be written/deciphered
                            // packer: compress/encrypt/write failed
    ExitExtractFailed = 4,  // stub: payload could not be extracted
    ExitEntryFailed = 5,    // stub: entry program missing, did not start or crashed
};

// Rejects an entry name that could escape the extraction directory: ".."
// segments, drive-qualified ("C:\\setup.exe") or rooted ("\\setup.exe", "//srv/x")
// names.  uPack refuses to build with such an entry and the stub refuses to run
// one, so a hand-edited config block cannot launch something outside %TEMP%.
inline bool isSafeRelativePath(const QString &path) {
    if (path.isEmpty()) {
        return false;
    }
    if (path.at(0) == QLatin1Char('/') || path.at(0) == QLatin1Char('\\')) {
        return false;
    }
    if (path.size() > 1 && path.at(1) == QLatin1Char(':')) {
        return false;
    }
    QString segment;
    for (const QChar ch : path) {
        if (ch == QLatin1Char('/') || ch == QLatin1Char('\\')) {
            if (segment == QLatin1String("..")) {
                return false;
            }
            segment.clear();
        } else {
            segment.append(ch);
        }
    }
    return segment != QLatin1String("..") && segment != QLatin1String(".");
}

// Bytewise NOT.  `~` on a signed char is implementation friendly but sign
// extending, so always go through unsigned char.
inline char invertByte(char value) {
    return static_cast<char>(static_cast<unsigned char>(~static_cast<unsigned char>(value)));
}

inline void invertBytes(char *data, qint64 length) {
    for (qint64 i = 0; i < length; ++i) {
        data[i] = invertByte(data[i]);
    }
}

inline QByteArray inverted(const QByteArray &data) {
    QByteArray out(data);
    invertBytes(out.data(), out.size());
    return out;
}

} // namespace ufsx

#endif // UFSX_COMMON_H
