#include "ufsx_common.h"
#include "ufsx_text.h"
#include "ufsx_win.h"
#include "ufsx_archive.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// uPack - builds the payload of a uSFX package.
//
//   uPack <output.zip> <input>                                    payload zip only
//   uPack --sfx <stub.exe> --entry <name> <output.exe> <input>    self-extracting exe
//
// The input may be a directory (packed recursively, names relative to it) or a
// single file (stored under its base name).

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kIoChunk = 8 * 1024 * 1024; // cipher / copy window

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
        std::string(ufsx::kVersion).c_str());
}

// Command line as UTF-8.  Windows hands us UTF-16, which is what the file APIs
// ultimately want; the project converts once here instead of everywhere else.
std::vector<std::string> commandLineArguments() {
    int count = 0;
    LPWSTR *args = ::CommandLineToArgvW(::GetCommandLineW(), &count);
    std::vector<std::string> out;
    if (args == nullptr) {
        return out;
    }
    out.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        out.push_back(ufsx::wideToUtf8(args[i]));
    }
    ::LocalFree(args);
    return out;
}

// Makes a user supplied path absolute against the current directory and
// collapses "." and ".." segments.
fs::path absolutePath(std::string_view text) {
    fs::path path(ufsx::utf8ToWide(text));
    if (path.is_relative()) {
        path = fs::current_path() / path;
    }
    return path.lexically_normal();
}

std::string nativeText(const fs::path &path) {
    std::wstring wide = path.wstring();
    for (wchar_t &ch : wide) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    return ufsx::wideToUtf8(wide);
}

std::string humanSize(std::uint64_t bytes) {
    static const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[64];
    if (unit == 0) {
        std::snprintf(buffer, sizeof(buffer), "%llu %s", static_cast<unsigned long long>(bytes),
                      units[unit]);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f %s", value, units[unit]);
    }
    return buffer;
}

// Relative archive name, always with '/' separators and UTF-8 encoded.
std::string entryNameFor(const fs::path &root, const fs::path &path, bool directory) {
    fs::path relative = path.lexically_relative(root);
    std::string name = relative.generic_u8string();
    std::replace(name.begin(), name.end(), '\\', '/');
    if (directory && !name.empty() && name.back() != '/') {
        name.push_back('/');
    }
    return name;
}

struct PackItem {
    std::string name;
    fs::path path;
    bool directory = false;
};

// Walks `root` in a stable order.  Symlinks are not followed, which keeps the
// walk from looping on a self-referencing directory.
bool collectDirectoryItems(const fs::path &root, const fs::path &skipA, const fs::path &skipB,
                           std::vector<PackItem> &items, std::string *error) {
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        *error = "Cannot read the input directory " + nativeText(root) + ".";
        return false;
    }
    for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) {
            *error = "Cannot read the input directory " + nativeText(root) + ".";
            return false;
        }
        const fs::path path = it->path();
        if (path == skipA || path == skipB) {
            continue;
        }
        PackItem item;
        item.path = path;
        if (it->is_directory(ec)) {
            if (ec) {
                // A directory whose status cannot be read is not worth aborting
                // the whole build for; its files will be reported below.
                continue;
            }
            item.directory = true;
        } else if (!it->is_regular_file(ec)) {
            continue; // devices, pipes and symlinks are not packed
        }
        item.name = entryNameFor(root, path, item.directory);
        if (item.name.empty()) {
            continue;
        }
        items.push_back(std::move(item));
    }
    std::sort(items.begin(), items.end(),
              [](const PackItem &lhs, const PackItem &rhs) { return lhs.name < rhs.name; });
    return true;
}

bool compressInto(const fs::path &zipPath, const fs::path &input, const fs::path &skipA,
                  const fs::path &skipB, std::string *error) {
    std::error_code ec;
    const fs::file_status status = fs::status(input, ec);
    if (ec || !fs::exists(status)) {
        *error = "Input does not exist: " + nativeText(input);
        return false;
    }

    ufsx::ZipWriter writer;
    if (!writer.open(zipPath, error)) {
        return false;
    }

    if (fs::is_directory(status)) {
        std::vector<PackItem> items;
        if (!collectDirectoryItems(input, skipA, skipB, items, error)) {
            return false;
        }
        for (const PackItem &item : items) {
            const bool ok = item.directory ? writer.addDirectory(item.name, error)
                                           : writer.addFile(item.name, item.path, error);
            if (!ok) {
                *error = "Compression failed: " + item.name + " (" + *error + ")";
                return false;
            }
        }
    } else if (fs::is_regular_file(status)) {
        const std::string name = entryNameFor(input.parent_path(), input, false);
        if (!writer.addFile(name, input, error)) {
            *error = "Compression failed: " + name + " (" + *error + ")";
            return false;
        }
    } else {
        *error = "Input is neither a file nor a directory: " + nativeText(input);
        return false;
    }

    if (!writer.close(error)) {
        return false;
    }
    return true;
}

// Applies the bytewise NOT to `path` in place, one chunk at a time.
bool invertInPlace(const fs::path &path, std::string *error) {
    std::error_code ec;
    const std::uint64_t size = fs::file_size(path, ec);
    if (ec) {
        *error = "Cannot open " + nativeText(path) + ".";
        return false;
    }

    std::fstream file;
    file.open(path, std::ios::binary | std::ios::in | std::ios::out);
    if (!file) {
        *error = "Cannot open " + nativeText(path) + ".";
        return false;
    }

    std::vector<unsigned char> chunk(kIoChunk);
    for (std::uint64_t pos = 0; pos < size;) {
        const std::size_t window =
            static_cast<std::size_t>(std::min<std::uint64_t>(kIoChunk, size - pos));
        file.seekg(static_cast<std::streamoff>(pos));
        file.read(reinterpret_cast<char *>(chunk.data()), static_cast<std::streamsize>(window));
        if (static_cast<std::size_t>(file.gcount()) != window) {
            *error = "Cannot read " + nativeText(path) + ".";
            return false;
        }
        ufsx::invertBytes(chunk.data(), window);
        file.seekp(static_cast<std::streamoff>(pos));
        file.write(reinterpret_cast<const char *>(chunk.data()), static_cast<std::streamsize>(window));
        if (!file) {
            *error = "Cannot write " + nativeText(path) + ".";
            return false;
        }
        pos += window;
    }
    file.flush();
    if (!file) {
        *error = "Cannot flush " + nativeText(path) + ".";
        return false;
    }
    return true;
}

// Copies one file into `out`, reporting the byte count it moved.
bool appendFile(const fs::path &source, std::fstream &out, std::string_view what,
                std::uint64_t *bytes, std::string *error) {
    std::ifstream in(source, std::ios::binary);
    if (!in) {
        *error = "Cannot read " + nativeText(source) + ".";
        return false;
    }
    std::vector<char> chunk(static_cast<std::size_t>(kIoChunk));
    while (in) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) {
            break;
        }
        out.write(chunk.data(), got);
        if (!out) {
            *error = "Cannot copy the " + std::string(what) + " into the package.";
            return false;
        }
        if (bytes != nullptr) {
            *bytes += static_cast<std::uint64_t>(got);
        }
    }
    if (in.bad()) {
        *error = "Cannot read " + nativeText(source) + ".";
        return false;
    }
    return true;
}

// Writes `data` in one go, with the same error style as appendFile.
bool writeBlock(std::fstream &out, std::string_view data, std::string_view what, std::string *error) {
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out) {
        *error = "Cannot write the " + std::string(what) + " into the package.";
        return false;
    }
    return true;
}

// stub.exe + config block + inverted zip.
bool buildSfx(const fs::path &stubPath, const fs::path &outputPath, const fs::path &payloadPath,
              std::string_view entry, std::string *error) {
    std::error_code ec;
    if (!fs::is_regular_file(stubPath, ec)) {
        *error = "Stub not found: " + nativeText(stubPath) + " (build the uSFX project first).";
        return false;
    }

    const std::string block = ufsx::formatConfigBlock(entry);

    std::fstream out;
    out.open(outputPath, std::ios::binary | std::ios::out | std::ios::trunc);
    if (!out) {
        *error = "Cannot write " + nativeText(outputPath) + ".";
        return false;
    }

    bool ok = appendFile(stubPath, out, "stub", nullptr, error) &&
              writeBlock(out, block, "config block", error) &&
              appendFile(payloadPath, out, "payload", nullptr, error);
    if (ok) {
        out.flush();
        if (!out) {
            *error = "Cannot flush " + nativeText(outputPath) + ".";
            ok = false;
        }
    }
    out.close();
    return ok;
}

// True when `path` names `entry` inside `input`, used to fail a typo before a
// package that only breaks on the user's machine is shipped.
bool entryExists(const fs::path &input, std::string_view entry) {
    std::error_code ec;
    const fs::path entryPath(ufsx::utf8ToWide(entry));
    if (fs::is_directory(input, ec)) {
        return fs::exists((input / entryPath).lexically_normal(), ec);
    }
    return ufsx::samePathIgnoreCase(input.filename().wstring(), entryPath.filename().wstring());
}

} // namespace

int main(int argc, char *argv[]) {
    ::SetConsoleOutputCP(CP_UTF8);
    (void)argc; // the wide command line is authoritative
    (void)argv;

    std::vector<std::string> args = commandLineArguments();
    if (args.empty()) {
        std::fprintf(stderr, "uPack: cannot read the command line\n");
        return ufsx::ExitInvalidInput;
    }

    std::vector<std::string> positional;
    std::string stubPath;
    std::string entry;
    bool quiet = false;
    bool keepZip = false;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string &arg = args[i];
        auto valueFor = [&](const char *option, std::string *target) {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "uPack: %s requires a value\n", option);
                return false;
            }
            *target = args[++i];
            return true;
        };

        if (arg == "-h" || arg == "--help") {
            printUsage();
            return ufsx::ExitOk;
        }
        if (arg == "-v" || arg == "--version") {
            std::printf("uPack %s\n", std::string(ufsx::kVersion).c_str());
            return ufsx::ExitOk;
        }
        if (arg == "-q" || arg == "--quiet") {
            quiet = true;
        } else if (arg == "--keep-zip") {
            keepZip = true;
        } else if (arg == "--sfx") {
            if (!valueFor("--sfx", &stubPath)) {
                return ufsx::ExitInvalidInput;
            }
        } else if (arg == "--entry") {
            if (!valueFor("--entry", &entry)) {
                return ufsx::ExitInvalidInput;
            }
        } else if (!arg.empty() && arg.front() == '-') {
            std::fprintf(stderr, "uPack: unknown option %s\n", arg.c_str());
            printUsage();
            return ufsx::ExitInvalidInput;
        } else {
            positional.push_back(arg);
        }
    }

    if (positional.size() != 2) {
        std::fprintf(stderr, "uPack: expected two arguments, <output> and <input>\n\n");
        printUsage();
        return ufsx::ExitInvalidInput;
    }

    const fs::path outputPath = absolutePath(positional[0]);
    const fs::path inputPath = absolutePath(positional[1]);
    const fs::path stub = stubPath.empty() ? fs::path() : absolutePath(stubPath);

    const bool sfxMode = !stubPath.empty();
    entry = std::string(ufsx::trimAscii(entry));
    if (sfxMode && entry.empty()) {
        std::fprintf(stderr, "uPack: --sfx mode requires --entry to name the entry program\n");
        return ufsx::ExitInvalidInput;
    }
    // The stub launches the entry from the extraction directory; an entry that
    // points outside it would let a payload run arbitrary host binaries.
    if (sfxMode && !ufsx::isSafeRelativePath(entry)) {
        std::fprintf(stderr, "uPack: the entry program must be a relative path inside the payload: %s\n",
                     entry.c_str());
        return ufsx::ExitInvalidInput;
    }
    if (!sfxMode && (keepZip || !entry.empty())) {
        std::fprintf(stderr, "uPack: --entry / --keep-zip can only be used together with --sfx\n");
        return ufsx::ExitInvalidInput;
    }

    // In --sfx mode the inverted archive is an intermediate file next to the
    // output, which keeps it on the same volume (and cheap to delete).
    const fs::path zipPath = sfxMode ? fs::path(outputPath.wstring() + L".payload.tmp") : outputPath;

    if (sfxMode && !entryExists(inputPath, entry)) {
        std::fprintf(stderr, "uPack: no such entry program in the input: %s\n", entry.c_str());
        return ufsx::ExitInvalidInput;
    }
    if (ufsx::samePathIgnoreCase(outputPath.wstring(), inputPath.wstring()) ||
        ufsx::samePathIgnoreCase(zipPath.wstring(), inputPath.wstring())) {
        std::fprintf(stderr, "uPack: output and input must differ: %s\n", nativeText(outputPath).c_str());
        return ufsx::ExitInvalidInput;
    }
    if (sfxMode && ufsx::samePathIgnoreCase(zipPath.wstring(), stub.wstring())) {
        std::fprintf(stderr, "uPack: the intermediate zip would overwrite the stub: %s\n",
                     nativeText(zipPath).c_str());
        return ufsx::ExitInvalidInput;
    }

    const auto started = std::chrono::steady_clock::now();
    std::string error;

    if (!compressInto(zipPath, inputPath, outputPath, zipPath, &error) ||
        !invertInPlace(zipPath, &error)) {
        if (sfxMode) {
            fs::remove(zipPath);
        }
        std::fprintf(stderr, "uPack: %s\n", error.c_str());
        return ufsx::ExitUnpackFailed;
    }

    std::error_code sizeError;
    const std::uint64_t zipSize = fs::file_size(zipPath, sizeError);
    if (sizeError) {
        std::fprintf(stderr, "uPack: cannot measure %s.\n", nativeText(zipPath).c_str());
        return ufsx::ExitUnpackFailed;
    }

    if (sfxMode) {
        if (!buildSfx(stub, outputPath, zipPath, entry, &error)) {
            fs::remove(zipPath);
            std::fprintf(stderr, "uPack: %s\n", error.c_str());
            return ufsx::ExitUnpackFailed;
        }
        if (!keepZip) {
            fs::remove(zipPath);
        }
    }

    if (!quiet) {
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::error_code finalError;
        const std::uint64_t finalSize =
            fs::file_size(sfxMode ? outputPath : zipPath, finalError);
        std::printf("Created %s %s (payload %s, %.2f s)\n",
                    sfxMode ? "self-extracting program:" : "package:",
                    nativeText(sfxMode ? outputPath : zipPath).c_str(),
                    humanSize(zipSize).c_str(), seconds);
        if (sfxMode) {
            std::printf("  entry program: %s\n  file size: %s\n", entry.c_str(),
                        finalError ? "?" : humanSize(finalSize).c_str());
        }
    }
    return ufsx::ExitOk;
}
