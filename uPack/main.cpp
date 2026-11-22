#include "ufsx_common.h"

#include "quazip/JlCompress.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStringList>
#include <QUuid>
#include <QtDebug>

#include <cstdio>

#ifdef Q_OS_WIN
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif

// uPack - builds the payload of a uSFX package.
//
//   uPack <output.zip> <input>                              encrypted zip only
//   uPack --sfx <stub.exe> --entry <name> <output.exe> <input>   self-extracting exe
//
// The input maybe a directory (packed recursively, names relative to it) or a
// single file (stored under its base name).

namespace {

constexpr qint64 kCipherChunk = 8 * 1024 * 1024; // window used by the cipher pass

// printf gets UTF-8 bytes here: qPrintable() emits the ANSI code page, which
// mangles every non-ASCII message once the console is switched to UTF-8.
// Returns a value (not a pointer into a temporary) so the buffer lives until the
// end of the printf statement that consumes it.
QByteArray utf8(const QString &text) {
    return text.toUtf8();
}

void printUsage() {
    std::printf(
        "uPack %s - payload packer for uSFX\n"
        "\n"
        "Usage:\n"
        "  uPack <output.zip> <input>\n"
        "  uPack --sfx <stub.exe> --entry <name> <output.exe> <input> [--keep-zip]\n"
        "\n"
        "Arguments:\n"
        "  <input>            directory to pack (recursive) or a single file\n"
        "  <output>           output file, overwritten if it already exists\n"
        "\n"
        "Options:\n"
        "  --sfx <stub.exe>   append the payload to the self-extracting stub uSFX.exe\n"
        "  --entry <name>     program to launch after extraction, relative to the\n"
        "                     payload root (for example setup.exe); \"..\" and\n"
        "                     absolute paths are rejected\n"
        "  --keep-zip         keep the intermediate zip in --sfx mode\n"
        "  -q, --quiet        print errors only\n"
        "  -h, --help         show this help\n"
        "  -v, --version      show the version\n",
        ufsx::kVersion);
}

// Makes a user supplied path absolute against the current directory.  The
// previous version resolved everything against applicationDirPath(), which made
// `uPack out.zip .` unusable from a build tree.
QString absolutePath(const QString &path) {
    return QDir::cleanPath(QDir::current().absoluteFilePath(path));
}

// Compresses `input` (file or directory) into `zipPath`.
bool compressInto(const QString &zipPath, const QString &input, QString *error) {
    const QFileInfo info(input);
    if (!info.exists()) {
        *error = QStringLiteral("Input does not exist: %1").arg(input);
        return false;
    }
    const bool ok = info.isDir() ? JlCompress::compressDir(zipPath, input, true)
                                 : JlCompress::compressFile(zipPath, input);
    if (!ok) {
        *error = QStringLiteral("Compression failed: %1 (target %2)").arg(input, zipPath);
        return false;
    }
    return true;
}

// Applies the bytewise NOT to `path` in place, one chunk at a time.
bool encryptInPlace(const QString &path, QString *error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadWrite)) {
        *error = QStringLiteral("Cannot open %1: %2").arg(path, file.errorString());
        return false;
    }
    const qint64 size = file.size();
    for (qint64 pos = 0; pos < size;) {
        const qint64 window = qMin<qint64>(kCipherChunk, size - pos);
        if (!file.seek(pos)) {
            *error = QStringLiteral("Cannot seek in %1 (offset %2)").arg(path).arg(pos);
            return false;
        }
        QByteArray chunk = file.read(window);
        if (chunk.size() != window) {
            *error = QStringLiteral("Cannot read %1: %2").arg(path, file.errorString());
            return false;
        }
        ufsx::invertBytes(chunk.data(), chunk.size());
        if (!file.seek(pos) || file.write(chunk) != chunk.size()) {
            *error = QStringLiteral("Cannot write %1: %2").arg(path, file.errorString());
            return false;
        }
        pos += window;
    }
    if (!file.flush()) {
        *error = QStringLiteral("Cannot flush %1: %2").arg(path, file.errorString());
        return false;
    }
    return true;
}

// Writes the config block.  Using QSettings instead of hand-rolled formatting
// keeps the escaping rules identical to the ones the stub parses with.
QByteArray configBlock(const QString &entry, QString *error) {
    // A plain UUID-named file, not a QTemporaryFile: QSettings writes through
    // QSaveFile (temp file + rename), and renaming onto a path that a
    // QTemporaryFile has created fails with AccessError on Windows.
    const QString iniPath = QDir(QDir::tempPath()).filePath(
        QStringLiteral("uPack-") + QUuid::createUuid().toString().mid(1, 36) + QStringLiteral(".ini"));
    struct RemoveGuard {
        QString path;
        ~RemoveGuard() { QFile::remove(path); }
    } guard{iniPath};
    {
        QSettings settings(iniPath, QSettings::IniFormat);
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        settings.setIniCodec("UTF-8");
#endif
        settings.setValue(QLatin1String(ufsx::kEntryKey), entry);
        settings.sync();
        if (settings.status() != QSettings::NoError) {
            *error = QStringLiteral("Cannot write the temporary config file.");
            return QByteArray();
        }
    }
    QFile reader(iniPath);
    if (!reader.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("Cannot read the temporary config file.");
        return QByteArray();
    }
    const QByteArray body = reader.readAll();
    reader.close();
    if (!body.contains("[app]")) {
        *error = QStringLiteral("The temporary config file has no [app] section.");
        return QByteArray();
    }
    return QByteArray(ufsx::kSplitFlagStart) + "\r\n" + body + ufsx::kSplitFlagEnd + "\r\n";
}

// stub.exe + config block + encrypted zip, appended byte by byte.
bool buildSfx(const QString &stubPath, const QString &outputPath, const QString &payloadPath,
              const QString &entry, QString *error) {
    const QFileInfo stub(stubPath);
    if (!stub.isFile()) {
        *error = QStringLiteral("stub not found: %1 (build the uSFX project first)").arg(stubPath);
        return false;
    }
    const QByteArray block = configBlock(entry, error);
    if (block.isEmpty()) {
        return false;
    }

    QFile out(outputPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        *error = QStringLiteral("Cannot write %1: %2").arg(outputPath, out.errorString());
        return false;
    }
    const auto appendFile = [&](const QString &path, const QString &what) {
        QFile in(path);
        if (!in.open(QIODevice::ReadOnly)) {
            *error = QStringLiteral("Cannot read %1: %2").arg(path, in.errorString());
            return false;
        }
        while (!in.atEnd()) {
            const QByteArray chunk = in.read(kCipherChunk);
            if (chunk.isEmpty() || out.write(chunk) != chunk.size()) {
                *error = QStringLiteral("Cannot copy %2 into %1").arg(outputPath, what);
                return false;
            }
        }
        return true;
    };

    if (!appendFile(stubPath, QStringLiteral("stub"))) {
        return false;
    }
    if (out.write(block) != block.size()) {
        *error = QStringLiteral("Cannot write the config block: %1").arg(outputPath);
        return false;
    }
    if (!appendFile(payloadPath, QStringLiteral("payload"))) {
        return false;
    }
    if (!out.flush()) {
        *error = QStringLiteral("Cannot flush %1: %2").arg(outputPath, out.errorString());
        return false;
    }
    return true;
}

QString humanSize(qint64 bytes) {
    static const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        ++unit;
    }
    return unit == 0 ? QStringLiteral("%1 %2").arg(bytes).arg(units[unit])
                     : QStringLiteral("%1 %2").arg(value, 0, 'f', 1).arg(units[unit]);
}

} // namespace

int main(int argc, char *argv[]) {
#ifdef Q_OS_WIN
    // The messages below are UTF-8; make the console render them instead of
    // falling back to the active ANSI code page.
    SetConsoleOutputCP(CP_UTF8);
#endif
    QCoreApplication app(argc, argv);

    QStringList positional;
    QString stubPath;
    QString entry;
    bool quiet = false;
    bool keepZip = false;

    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        auto valueFor = [&](const char *option, QString *target) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "uPack: %s requires a value\n", option);
                return false;
            }
            *target = QString::fromLocal8Bit(argv[++i]);
            return true;
        };

        if (arg == QLatin1String("-h") || arg == QLatin1String("--help")) {
            printUsage();
            return ufsx::ExitOk;
        }
        if (arg == QLatin1String("-v") || arg == QLatin1String("--version")) {
            std::printf("uPack %s\n", ufsx::kVersion);
            return ufsx::ExitOk;
        }
        if (arg == QLatin1String("-q") || arg == QLatin1String("--quiet")) {
            quiet = true;
        } else if (arg == QLatin1String("--keep-zip")) {
            keepZip = true;
        } else if (arg == QLatin1String("--sfx")) {
            if (!valueFor("--sfx", &stubPath)) {
                return ufsx::ExitInvalidInput;
            }
        } else if (arg == QLatin1String("--entry")) {
            if (!valueFor("--entry", &entry)) {
                return ufsx::ExitInvalidInput;
            }
        } else if (arg.startsWith(QLatin1Char('-'))) {
            std::fprintf(stderr, "uPack: unknown option %s\n", argv[i]);
            printUsage();
            return ufsx::ExitInvalidInput;
        } else {
            positional << arg;
        }
    }

    if (positional.size() != 2) {
        std::fprintf(stderr, "uPack: expected two arguments, <output> and <input>\n\n");
        printUsage();
        return ufsx::ExitInvalidInput;
    }
    const QString outputPath = absolutePath(positional.at(0));
    const QString inputPath = absolutePath(positional.at(1));

    const bool sfxMode = !stubPath.isEmpty();
    entry = entry.trimmed();
    if (sfxMode && entry.isEmpty()) {
        std::fprintf(stderr, "uPack: --sfx mode requires --entry to name the entry program\n");
        return ufsx::ExitInvalidInput;
    }
    // The stub launches the entry from the extraction directory; an entry that
    // points outside it would let a payload run arbitrary host binaries.
    if (sfxMode && !ufsx::isSafeRelativePath(entry)) {
        std::fprintf(stderr, "uPack: the entry program must be a relative path inside the payload: %s\n", utf8(entry).constData());
        return ufsx::ExitInvalidInput;
    }
    if (!sfxMode && (keepZip || !entry.isEmpty())) {
        std::fprintf(stderr, "uPack: --entry / --keep-zip can only be used together with --sfx\n");
        return ufsx::ExitInvalidInput;
    }
    // A typo in --entry would otherwise ship a package that only fails on the
    // user's machine, after the stub has already unpacked everything.
    if (sfxMode) {
        const QFileInfo inputInfo(inputPath);
        const bool found = inputInfo.isDir()
                               ? QFileInfo(inputPath + QLatin1Char('/') + entry).exists()
                               : (inputInfo.fileName().compare(entry, Qt::CaseInsensitive) == 0);
        if (!found) {
            std::fprintf(stderr, "uPack: no such entry program in the input: %s\n", utf8(entry).constData());
            return ufsx::ExitInvalidInput;
        }
    }
    if (outputPath == inputPath) {
        std::fprintf(stderr, "uPack: output and input must differ: %s\n", utf8(outputPath).constData());
        return ufsx::ExitInvalidInput;
    }

    QElapsedTimer timer;
    timer.start();
    QString error;

    // In --sfx mode the encrypted archive is an intermediate file next to the
    // output, which keeps it on the same volume (and cheap to delete).
    const QString zipPath = sfxMode ? outputPath + QStringLiteral(".payload.tmp") : outputPath;

    if (!compressInto(zipPath, inputPath, &error) || !encryptInPlace(zipPath, &error)) {
        if (sfxMode) {
            QFile::remove(zipPath);
        }
        std::fprintf(stderr, "uPack: %s\n", utf8(error).constData());
        return ufsx::ExitUnpackFailed;
    }
    const qint64 zipSize = QFileInfo(zipPath).size();

    if (sfxMode) {
        if (!buildSfx(absolutePath(stubPath), outputPath, zipPath, entry.trimmed(), &error)) {
            QFile::remove(zipPath);
            std::fprintf(stderr, "uPack: %s\n", utf8(error).constData());
            return ufsx::ExitUnpackFailed;
        }
        if (!keepZip) {
            QFile::remove(zipPath);
        }
    }

    if (!quiet) {
        const qint64 finalSize = QFileInfo(sfxMode ? outputPath : zipPath).size();
        std::printf("Created %s %s (payload %s, %.2f s)\n",
                    sfxMode ? "self-extracting program:" : "package:",
                    utf8(QDir::toNativeSeparators(sfxMode ? outputPath : zipPath)).constData(),
                    utf8(humanSize(zipSize)).constData(),
                    timer.elapsed() / 1000.0);
        if (sfxMode) {
            std::printf("  entry program: %s\n  file size: %s\n", utf8(entry).constData(),
                        utf8(humanSize(finalSize)).constData());
        }
    }
    return ufsx::ExitOk;
}
