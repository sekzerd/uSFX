#include "ufsx_common.h"
#include "utils.h"

#include "quazip/JlCompress.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStringList>
#include <QTemporaryFile>
#include <QtDebug>

// Self-extracting stub.
//
// Reads its own executable, decodes the appended payload and runs the entry
// program from a private temporary directory.  The whole thing is streamed:
// peak memory is one chunk (4 MiB) no matter whether the package is 3 MB or
// 3 GB, and the package file is read sequentially exactly once for the marker
// search plus once for the payload copy.

namespace {

constexpr qint64 kScanChunk = 256 * 1024;      // window used while hunting for markers
constexpr qint64 kCopyChunk = 4 * 1024 * 1024; // window used while streaming the payload
constexpr int kMaxConfigBytes = 64 * 1024;     // sanity limit for the INI block
constexpr int kSignatureProbe = 4096;          // bytes inspected for the zip signature

struct Layout {
    QByteArray ini;          // INI text between the two flags
    qint64 payloadOffset = -1; // absolute offset of the first zip byte
    QString error;           // user readable reason when payloadOffset < 0
};

// Finds `marker` at or after `from` without loading the file into memory.
// Windows overlap by marker.size()-1 bytes so a marker straddling two reads is
// still found.
qint64 findMarker(QFile &file, const QByteArray &marker, qint64 from) {
    if (marker.isEmpty() || from < 0) {
        return -1;
    }
    const qint64 size = file.size();
    const qint64 overlap = marker.size() - 1;
    qint64 offset = from;
    while (offset < size) {
        if (!file.seek(offset)) {
            return -1;
        }
        const qint64 window = qMin<qint64>(kScanChunk + overlap, size - offset);
        const QByteArray chunk = file.read(window);
        if (chunk.size() != window) {
            return -1; // short read: treat as corrupt/unreadable
        }
        const int hit = chunk.indexOf(marker);
        if (hit >= 0) {
            return offset + hit;
        }
        if (window <= overlap) {
            return -1;
        }
        offset += window - overlap;
    }
    return -1;
}

// Locates the embedded config block and the archive that follows it.
Layout locatePayload(QFile &file) {
    Layout layout;

    // Anchor on the start flag followed by the [app] header, not on the bare
    // flag: the flag is a string literal inside the stub itself, so it also
    // occurs in the executable's read-only data.  Whitespace between the two
    // is tolerated so hand-written config.txt files with LF endings work too.
    const QByteArray startFlag(ufsx::kSplitFlagStart);
    QByteArray sectionTag("[");
    sectionTag += ufsx::kConfigGroup;
    sectionTag += "]";
    const QByteArray endFlag(ufsx::kSplitFlagEnd);

    qint64 start = -1;
    for (qint64 from = 0;;) {
        const qint64 hit = findMarker(file, startFlag, from);
        if (hit < 0) {
            break;
        }
        const qint64 tagAt = hit + startFlag.size();
        QByteArray window;
        if (tagAt < file.size() && file.seek(tagAt)) {
            window = file.read(64).trimmed();
        }
        if (window.startsWith(sectionTag)) {
            start = hit;
            break;
        }
        from = hit + 1;
    }
    if (start < 0) {
        layout.error = QStringLiteral("This file contains no uSFX payload "
                                      "(start flag not found).\n"
                                      "Build the package with uPack --sfx.");
        return layout;
    }
    const qint64 end = findMarker(file, endFlag, start + startFlag.size());
    if (end < 0) {
        layout.error = QStringLiteral("The config block is truncated: no end flag, the package is corrupted.");
        return layout;
    }

    const qint64 iniLength = end - start;
    if (iniLength <= 0 || iniLength > kMaxConfigBytes) {
        layout.error = QStringLiteral("Unexpected config block length (%1 bytes), the package is corrupted.").arg(iniLength);
        return layout;
    }
    if (!file.seek(start)) {
        layout.error = QStringLiteral("Cannot locate the config block.");
        return layout;
    }
    layout.ini = file.read(iniLength);
    if (layout.ini.size() != iniLength) {
        layout.error = QStringLiteral("Cannot read the config block.");
        return layout;
    }

    // The archive starts right after the end flag, possibly behind a CRLF (or a
    // little padding).  Verify the signature instead of trusting the layout, so
    // a truncated package fails here with a clear message.
    qint64 payload = end + endFlag.size();
    if (payload >= file.size() || !file.seek(payload)) {
        layout.error = QStringLiteral("Empty payload: nothing follows the end flag.");
        return layout;
    }
    QByteArray probe = file.read(kSignatureProbe);
    // The archive is stored obfuscated, so the probe has to be decoded before
    // looking for a signature; positions are unaffected by the transform.
    ufsx::invertBytes(probe.data(), probe.size());
    const int zipLocal = probe.indexOf(QByteArray(ufsx::kZipSignature));
    const int zipEmpty = probe.indexOf(QByteArray("PK\x05\x06")); // empty archive
    int signature = zipLocal;
    if (signature < 0 || (zipEmpty >= 0 && zipEmpty < signature)) {
        signature = zipEmpty;
    }
    if (signature < 0) {
        layout.error = QStringLiteral("The payload is not a valid zip archive, the package is corrupted.");
        return layout;
    }
    layout.payloadOffset = payload + signature;
    return layout;
}

// Streams [offset, EOF) into `target`, undoing the bytewise NOT on the fly.
bool streamPayload(QFile &source, qint64 offset, const QString &target) {
    if (!source.seek(offset)) {
        qWarning() << "streamPayload: seek failed at" << offset;
        return false;
    }
    QFile out(target);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qWarning() << "streamPayload: cannot open" << target << out.errorString();
        return false;
    }
    while (!source.atEnd()) {
        QByteArray chunk = source.read(kCopyChunk);
        if (chunk.isEmpty()) {
            qWarning() << "streamPayload: read failed:" << source.errorString();
            return false;
        }
        ufsx::invertBytes(chunk.data(), chunk.size());
        if (out.write(chunk) != chunk.size()) {
            qWarning() << "streamPayload: write failed:" << out.errorString();
            return false;
        }
    }
    return out.flush();
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    ufsx::installMessageHandler();

    const QString suffix = ufsx::randomSuffix();
    const QString workDir = ufsx::workDirPath(suffix);

    // The work directory never survives a run: leaving <random> megabytes of
    // extracted files in %TEMP% after a failed install is worse than losing the
    // evidence.  UFSX_KEEP_WORKDIR=1 keeps it for diagnosis instead.
    struct Cleanup {
        const QString &dir;
        ~Cleanup() {
            if (!qEnvironmentVariableIsSet("UFSX_KEEP_WORKDIR")) {
                QDir(dir).removeRecursively();
            }
        }
    } cleanup{workDir};

    const auto fail = [&](int code, const QString &message) {
        qWarning().noquote() << message;
        ufsx::showMessage(message, /*isError=*/true);
        return code;
    };

    if (!ufsx::ensureWorkDir(suffix)) {
        return fail(ufsx::ExitNoWorkDir,
                    QStringLiteral("Cannot create the temporary directory. Check the\n"
                                   "permissions and free space of %%TEMP%%:\n%1").arg(workDir));
    }
    qDebug() << "work dir" << workDir;

    const QString selfPath = QCoreApplication::applicationFilePath();
    QFile self(selfPath);
    if (!self.open(QIODevice::ReadOnly)) {
        return fail(ufsx::ExitInvalidInput,
                    QStringLiteral("Cannot read its own executable:\n%1\n%2").arg(selfPath, self.errorString()));
    }

    const Layout layout = locatePayload(self);
    if (layout.payloadOffset < 0) {
        return fail(ufsx::ExitInvalidInput, layout.error);
    }

    // QSettings needs a file; it is created inside the work directory so a crash
    // cannot leak it.
    QString entry;
    {
        QTemporaryFile iniFile(QDir(workDir).filePath(QStringLiteral("config.XXXXXX.ini")));
        if (!iniFile.open()) {
            return fail(ufsx::ExitUnpackFailed, QStringLiteral("Cannot write the temporary config file."));
        }
        if (iniFile.write(layout.ini) != layout.ini.size() || !iniFile.flush()) {
            return fail(ufsx::ExitUnpackFailed, QStringLiteral("Writing the temporary config file failed."));
        }
        QSettings settings(iniFile.fileName(), QSettings::IniFormat);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        settings.setIniCodec("UTF-8");
#endif
        entry = settings.value(QLatin1String(ufsx::kEntryKey)).toString().trimmed();
        if (settings.status() != QSettings::NoError) {
            return fail(ufsx::ExitInvalidInput, QStringLiteral("The config block cannot be parsed, the package is corrupted."));
        }
    }
    if (entry.isEmpty()) {
        return fail(ufsx::ExitInvalidInput,
                    QStringLiteral("The config block has no entry program ([app] entry)."));
    }
    // uPack already rejects escaping entries, but the config block is plain text
    // and stays editable after the package has been built.
    if (!ufsx::isSafeRelativePath(entry)) {
        return fail(ufsx::ExitInvalidInput,
                    QStringLiteral("The entry program in the config block must be a relative\n"
                                   "path inside the payload: %1").arg(entry));
    }

    const QString zipPath = QDir(workDir).filePath(QStringLiteral("payload.zip"));
    if (!streamPayload(self, layout.payloadOffset, zipPath)) {
        return fail(ufsx::ExitUnpackFailed,
                    QStringLiteral("Unpacking failed: cannot write the payload.\nWork directory: %1").arg(workDir));
    }
    self.close();

    const QStringList extracted = JlCompress::extractDir(zipPath, workDir);
    if (extracted.isEmpty()) {
        return fail(ufsx::ExitExtractFailed,
                    QStringLiteral("Extraction failed: the payload is corrupted or the disk is full.\n"
                                 "Work directory: %1").arg(workDir));
    }
    QFile::remove(zipPath);
    qDebug() << "extracted" << extracted.size() << "entries";

    // A sub-directory entry such as "bin/app.exe" is fine; QDir resolves it.
    QString program = QDir(workDir).filePath(entry);
    QStringList arguments;
    const QFileInfo entryInfo(program);
    if (!entryInfo.isFile()) {
        return fail(ufsx::ExitEntryFailed,
                    QStringLiteral("Entry program not found: %1\nWork directory: %2").arg(entry, workDir));
    }
    const QString suffixLower = entryInfo.suffix().toLower();
    if (suffixLower == QLatin1String("bat") || suffixLower == QLatin1String("cmd")) {
        // QProcess cannot run a script directly; let cmd.exe interpret it.
        arguments = QStringList{QStringLiteral("/c"), QDir::toNativeSeparators(program)};
        program = QStringLiteral("cmd.exe");
    }

    QProcess process;
    process.setWorkingDirectory(workDir);
    process.start(program, arguments);
    if (!process.waitForStarted(30000)) {
        return fail(ufsx::ExitEntryFailed,
                    QStringLiteral("Cannot start the entry program: %1\nWork directory: %2").arg(entry, workDir));
    }
    // Installers normally finish; the extracted files must stay alive until they
    // do, so waiting is what keeps the cleanup below safe.
    process.waitForFinished(-1);

    if (process.exitStatus() != QProcess::NormalExit) {
        return fail(ufsx::ExitEntryFailed,
                    QStringLiteral("The entry program terminated abnormally (crash): %1\n"
                                   "Work directory: %2").arg(entry, workDir));
    }

    const int exitCode = process.exitCode();
    qDebug() << "entry finished with" << exitCode;
    return exitCode;
}
