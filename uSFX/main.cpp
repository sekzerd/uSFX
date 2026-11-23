#include "ufsx_common.h"
#include "ufsx_text.h"
#include "ufsx_win.h"
#include "ufsx_archive.h"
#include "utils.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

// uSFX - the self-extracting stub.
//
// A uSFX package is `[this exe][config block][payload]`.  The stub scans its own
// file for the config block, reads `[app] entry` from it, copies the payload
// into a temporary directory while undoing the bytewise NOT, extracts the zip,
// runs the entry program from the extraction directory and cleans up.
//
// Standard library first: <filesystem> for paths, std::fstream for file I/O.
// The Windows API is used only where the standard library has nothing to offer
// (process launch, unique temp directory names, UTF-8 conversion).

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kScanChunk = 256 * 1024;       // marker search window
constexpr std::size_t kOverlap = ufsx::kSplitFlagStart.size() - 1;
constexpr std::size_t kMaxConfigBytes = 64 * 1024;   // guard against a bogus block
constexpr std::size_t kCopyChunk = 4 * 1024 * 1024;  // payload copy window
constexpr std::size_t kSignatureProbe = 4096;        // room for padding after the end flag

void printUsage(std::string_view name) {
    std::printf(
        "uSFX %s - self-extracting stub\n"
        "\n"
        "Usage:\n"
        "  %s [-q] [--keep]\n"
        "\n"
        "Options:\n"
        "  -q, --quiet, --silent   print errors only\n"
        "  --keep                  keep the extraction directory after a successful run\n"
        "  -h, --help              show this help\n"
        "  -v, --version           show the version\n",
        std::string(ufsx::kVersion).c_str(), std::string(name).c_str());
}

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

// Reads exactly `length` bytes at `offset`; the caller has already checked that
// the range is inside the file.
bool readRange(std::fstream &file, std::uint64_t offset, std::size_t length, std::string *out) {
    out->assign(length, '\0');
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset));
    file.read(out->data(), static_cast<std::streamsize>(length));
    return static_cast<std::size_t>(file.gcount()) == length;
}

bool isSpace(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

// Reads the block that follows a START flag found at `afterFlag`, checks that it
// really begins with the `[app]` group (which is what distinguishes the real
// config block from the flag constants inside the stub's own read-only data),
// and returns the offset of the first payload byte.
bool readConfigBlock(std::fstream &file, std::uint64_t afterFlag, std::uint64_t fileSize,
                     std::string *block, std::uint64_t *payloadOffset) {
    const std::uint64_t available = fileSize - afterFlag;
    const std::size_t window =
        static_cast<std::size_t>(std::min<std::uint64_t>(kMaxConfigBytes, available));
    std::string text;
    if (!readRange(file, afterFlag, window, &text)) {
        return false;
    }

    std::size_t begin = 0;
    while (begin < text.size() && isSpace(text[begin])) {
        ++begin;
    }
    if (!ufsx::startsWith(text.substr(begin), "[")) {
        return false;
    }
    const std::size_t close = text.find(']', begin);
    if (close == std::string::npos) {
        return false;
    }
    const std::string_view group(text.data() + begin + 1, close - begin - 1);
    if (!ufsx::asciiEqualIgnoreCase(ufsx::trimAscii(group), ufsx::kConfigGroup)) {
        return false;
    }

    const std::size_t end = text.find(ufsx::kSplitFlagEnd, close);
    if (end == std::string::npos) {
        return false;
    }
    *block = text.substr(begin, end - begin);

    // The config block is emitted with CRLF line endings, so the payload is
    // preceded by the terminator of the end flag line.  Skip it before the
    // caller probes for the inverted zip signature.
    std::size_t payload = afterFlag + end + ufsx::kSplitFlagEnd.size();
    const std::size_t absoluteEnd = afterFlag + text.size();
    while (payload < absoluteEnd && (text[payload - afterFlag] == '\r' || text[payload - afterFlag] == '\n')) {
        ++payload;
    }
    *payloadOffset = payload;
    return true;
}

struct Layout {
    std::string block;
    std::uint64_t payloadOffset = 0;
};

bool locateLayout(std::fstream &file, std::uint64_t fileSize, Layout *layout, std::string *error) {
    std::vector<char> buffer(kScanChunk + kOverlap);
    for (std::uint64_t pos = 0; pos + ufsx::kSplitFlagStart.size() <= fileSize; pos += kScanChunk) {
        const std::size_t window = static_cast<std::size_t>(
            std::min<std::uint64_t>(buffer.size(), fileSize - pos));
        file.clear();
        file.seekg(static_cast<std::streamoff>(pos));
        file.read(buffer.data(), static_cast<std::streamsize>(window));
        const std::size_t got = static_cast<std::size_t>(file.gcount());
        const std::string_view view(buffer.data(), got);

        std::size_t from = 0;
        for (;;) {
            const std::size_t hit = view.find(ufsx::kSplitFlagStart, from);
            if (hit == std::string_view::npos) {
                break;
            }
            if (readConfigBlock(file, pos + hit + ufsx::kSplitFlagStart.size(), fileSize,
                                &layout->block, &layout->payloadOffset)) {
                return true;
            }
            from = hit + 1;
        }
    }
    *error = "This file has no uSFX config block - it is not a package built by uPack.";
    return false;
}

// Finds the first byte of the archive after the end flag; the block is CRLF
// terminated today, but trailing blanks must not break older packages.
bool skipPadding(std::fstream &file, std::uint64_t *offset, std::uint64_t fileSize,
                 std::string *error) {
    const std::uint64_t available = fileSize - *offset;
    const std::size_t window =
        static_cast<std::size_t>(std::min<std::uint64_t>(kSignatureProbe, available));
    std::string text;
    if (!readRange(file, *offset, window, &text)) {
        *error = "The package is truncated: the payload could not be read.";
        return false;
    }
    std::size_t begin = 0;
    while (begin < text.size() && isSpace(text[begin])) {
        ++begin;
    }
    if (begin < text.size() && begin > 0) {
        *offset += begin;
        return true;
    }
    if (begin == text.size() && window == available) {
        *error = "The package has no payload after the config block.";
        return false;
    }
    return true;
}

// Copies the payload into `target` while undoing the bytewise NOT.
bool copyPayload(std::fstream &source, std::uint64_t offset, std::uint64_t size,
                 const fs::path &target, std::string *error) {
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) {
        *error = "Cannot create " + ufsx::wideToUtf8(target.wstring()) + ".";
        return false;
    }

    std::vector<unsigned char> chunk(kCopyChunk);
    for (std::uint64_t pos = 0; pos < size;) {
        const std::size_t window =
            static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(), size - pos));
        source.clear();
        source.seekg(static_cast<std::streamoff>(offset + pos));
        source.read(reinterpret_cast<char *>(chunk.data()), static_cast<std::streamsize>(window));
        if (static_cast<std::size_t>(source.gcount()) != window) {
            *error = "The package is truncated: the payload could not be read.";
            return false;
        }
        ufsx::invertBytes(chunk.data(), window);
        out.write(reinterpret_cast<const char *>(chunk.data()), static_cast<std::streamsize>(window));
        if (!out) {
            *error = "Cannot write the payload into " + ufsx::wideToUtf8(target.wstring()) + ".";
            return false;
        }
        pos += window;
    }
    out.close();
    if (!out) {
        *error = "Cannot write the payload into " + ufsx::wideToUtf8(target.wstring()) + ".";
        return false;
    }
    return true;
}

// Command line for the entry program.  Batch files need `cmd.exe /c`; the
// doubled quotes keep paths with spaces intact.
std::wstring entryCommandLine(const fs::path &entry) {
    std::wstring extension = entry.extension().wstring();
    for (wchar_t &ch : extension) {
        ch = static_cast<wchar_t>(::towlower(ch));
    }
    const std::wstring quoted = ufsx::quoteArgument(entry.wstring());
    if (extension == L".bat" || extension == L".cmd") {
        std::wstring comspec;
        if (!ufsx::readEnvironment(L"COMSPEC", &comspec) || comspec.empty()) {
            comspec = L"cmd.exe";
        }
        return ufsx::quoteArgument(comspec) + L" /c \"\"" + entry.wstring() + L"\"\"";
    }
    return quoted;
}

bool crashed(unsigned long exitCode) {
    return exitCode >= 0xC0000000ul;
}

} // namespace

int main() {
    ::SetConsoleOutputCP(CP_UTF8);

    std::vector<std::string> args = commandLineArguments();
    bool quiet = false;
    bool keep = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string &arg = args[i];
        if (arg == "-h" || arg == "--help" || arg == "-?") {
            printUsage(args.empty() ? std::string_view("uSFX") : std::string_view(args[0]));
            return ufsx::ExitOk;
        }
        if (arg == "-v" || arg == "--version") {
            std::printf("uSFX %s\n", std::string(ufsx::kVersion).c_str());
            return ufsx::ExitOk;
        }
        if (arg == "-q" || arg == "--quiet" || arg == "--silent") {
            quiet = true;
        } else if (arg == "--keep") {
            keep = true;
        } else {
            std::fprintf(stderr, "uSFX: unknown option %s\n", arg.c_str());
            return ufsx::ExitInvalidInput;
        }
    }

    std::string error;
    std::wstring selfPath;
    if (!ufsx::selfPath(&selfPath, &error)) {
        std::fprintf(stderr, "uSFX: %s\n", error.c_str());
        return ufsx::ExitInvalidInput;
    }

    std::error_code ec;
    const std::uint64_t fileSize = fs::file_size(fs::path(selfPath), ec);
    if (ec || fileSize == 0) {
        std::fprintf(stderr, "uSFX: cannot measure %s.\n", ufsx::wideToUtf8(selfPath).c_str());
        return ufsx::ExitInvalidInput;
    }

    std::fstream self(fs::path(selfPath), std::ios::binary | std::ios::in);
    if (!self) {
        std::fprintf(stderr, "uSFX: cannot open %s.\n", ufsx::wideToUtf8(selfPath).c_str());
        return ufsx::ExitInvalidInput;
    }

    const auto started = std::chrono::steady_clock::now();

    Layout layout;
    if (!locateLayout(self, fileSize, &layout, &error)) {
        std::fprintf(stderr, "uSFX: %s\n", error.c_str());
        return ufsx::ExitInvalidInput;
    }

    std::string entry;
    if (!ufsx::parseEntry(layout.block, &entry, &error)) {
        std::fprintf(stderr, "uSFX: %s\n", error.c_str());
        return ufsx::ExitInvalidInput;
    }
    // A package that points outside the extraction directory would be a way to
    // run arbitrary binaries on the host, so it is refused here as well.
    if (!ufsx::isSafeRelativePath(entry)) {
        std::fprintf(stderr, "uSFX: refused an entry program outside the payload: %s\n", entry.c_str());
        return ufsx::ExitInvalidInput;
    }
    if (!skipPadding(self, &layout.payloadOffset, fileSize, &error)) {
        std::fprintf(stderr, "uSFX: %s\n", error.c_str());
        return ufsx::ExitInvalidInput;
    }

    // The archive must start where the payload does; anything else means the
    // block was mismatched and the rest of the file is not ours to unpack.
    // The payload is stored bytewise-inverted, so the probe is the inverted
    // local-header signature.
    std::string expectedProbe(ufsx::kZipSignature.begin(), ufsx::kZipSignature.end());
    ufsx::invertBytes(reinterpret_cast<unsigned char *>(expectedProbe.data()), expectedProbe.size());
    std::string probe;
    const std::size_t probeLength = static_cast<std::size_t>(
        std::min<std::uint64_t>(expectedProbe.size(), fileSize - layout.payloadOffset));
    if (!readRange(self, layout.payloadOffset, probeLength, &probe) ||
        probe != expectedProbe) {
        std::fprintf(stderr, "uSFX: the payload after the config block is not a zip archive.\n");
        return ufsx::ExitUnpackFailed;
    }

    std::wstring tempDirectory;
    if (!ufsx::createTemporaryDirectory(&tempDirectory, &error)) {
        std::fprintf(stderr, "uSFX: %s\n", error.c_str());
        return ufsx::ExitNoWorkDir;
    }
    const fs::path tempPath(tempDirectory);
    const fs::path zipPath = tempPath / L"payload.zip";

    if (!quiet) {
        std::printf("uSFX %s\n  entry program: %s\n  extraction: %s\n",
                    std::string(ufsx::kVersion).c_str(), entry.c_str(),
                    ufsx::wideToUtf8(tempDirectory).c_str());
    }

    const std::uint64_t payloadSize = fileSize - layout.payloadOffset;
    bool ok = copyPayload(self, layout.payloadOffset, payloadSize, zipPath, &error);
    self.close();

    if (ok) {
        ufsx::ZipReader reader;
        if (!reader.open(zipPath, &error)) {
            ok = false;
        } else if (!reader.extractAll(tempPath, &error)) {
            ok = false;
        }
    }

    std::error_code removeError;
    fs::remove(zipPath, removeError); // the archive is only an intermediate file

    if (!ok) {
        std::fprintf(stderr, "uSFX: %s\n", error.c_str());
        std::fprintf(stderr, "uSFX: the extraction directory was kept: %s\n",
                     ufsx::wideToUtf8(tempDirectory).c_str());
        return ufsx::ExitExtractFailed;
    }

    const fs::path entryPath = (tempPath / fs::path(ufsx::utf8ToWide(entry))).lexically_normal();
    if (!fs::is_regular_file(entryPath, ec)) {
        std::fprintf(stderr, "uSFX: the entry program is missing from the payload: %s\n", entry.c_str());
        std::fprintf(stderr, "uSFX: the extraction directory was kept: %s\n",
                     ufsx::wideToUtf8(tempDirectory).c_str());
        return ufsx::ExitEntryFailed;
    }

    if (!quiet) {
        std::printf("  launching: %s\n", ufsx::wideToUtf8(entryPath.wstring()).c_str());
    }

    const ufsx::ProcessResult result = ufsx::runProgram(
        entryCommandLine(entryPath), tempDirectory, entryPath.filename().wstring());
    if (!result.started) {
        std::fprintf(stderr, "uSFX: %s\n", result.error.c_str());
        std::fprintf(stderr, "uSFX: the extraction directory was kept: %s\n",
                     ufsx::wideToUtf8(tempDirectory).c_str());
        return ufsx::ExitEntryFailed;
    }

    // 3010 (reboot required) and 1641 (reboot initiated) are success codes for
    // installers; anything else non-zero is reported as a failure.
    const bool rebootPending = result.exitCode == 3010ul || result.exitCode == 1641ul;
    const bool success = result.exitCode == 0 || rebootPending;
    if (!success) {
        std::fprintf(stderr, "uSFX: %s exited with code %lu%s\n", entry.c_str(),
                     static_cast<unsigned long>(result.exitCode),
                     crashed(result.exitCode) ? " (crash)" : ".");
        std::fprintf(stderr, "uSFX: the extraction directory was kept: %s\n",
                     ufsx::wideToUtf8(tempDirectory).c_str());
        return ufsx::ExitEntryFailed;
    }

    if (!quiet) {
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::printf("  finished in %.2f s%s\n", seconds,
                    rebootPending ? " (a reboot was requested)" : "");
        if (result.exitCode != 0) {
            std::printf("  exit code: %lu\n", static_cast<unsigned long>(result.exitCode));
        }
    }

    if (!keep) {
        ufsx::removeTreeBestEffort(tempDirectory);
    } else if (!quiet) {
        std::printf("  extraction kept at: %s\n", ufsx::wideToUtf8(tempDirectory).c_str());
    }
    return ufsx::ExitOk;
}
