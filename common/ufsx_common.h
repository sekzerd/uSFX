#ifndef UFSX_COMMON_H
#define UFSX_COMMON_H

/**
 * Definitions shared by the packer (uPack) and the stub (uSFX).
 *
 * Both tools are plain C++17 + Win32.  The only third-party code in the tree is
 * zlib (third_party/zlib), used for the deflate streams inside the zip payload;
 * everything else comes from <filesystem>, the rest of the standard library or
 * the Windows API.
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
 * and never on the bare start flag.  The `[app] entry` shape is kept from the
 * Qt era so packages built by older uPack releases still unpack.
 *
 * This header is header-only on purpose: both targets just add `common/` to
 * their include path.
 */

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace ufsx {

constexpr std::string_view kVersion = "2.0.0";

constexpr std::string_view kSplitFlagStart = "#!%__uSFX_SPLIT_START_dd5de4df__%!#";
constexpr std::string_view kSplitFlagEnd = "#!%__uSFX_SPLIT_END_dd5de4df__%!#";

constexpr std::string_view kConfigGroup = "app";
constexpr std::string_view kEntryKey = "entry";

// First four bytes of a zip local file header; used to skip padding between the
// end flag and the archive.
constexpr std::string_view kZipSignature = "PK\x03\x04";
// End of central directory; a valid zip needs at least this much tail.
constexpr std::string_view kZipEmptySignature = "PK\x05\x06";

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

// ASCII-only helpers.  Paths are UTF-8 inside this project; the conversion to
// and from UTF-16 happens at the Win32 boundary (ufsx_text.h).
inline bool asciiEqualIgnoreCase(std::string_view lhs, std::string_view rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        char a = lhs[i];
        char b = rhs[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

inline bool startsWith(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

inline std::string_view trimAscii(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

// Rejects an entry name that could escape the extraction directory: ".."
// segments, drive-qualified ("C:\\setup.exe") or rooted ("\\setup.exe", "//srv/x")
// names.  uPack refuses to build with such an entry and the stub refuses to run
// one, so a hand-edited config block cannot launch something outside %TEMP%.
inline bool isSafeRelativePath(std::string_view path) {
    if (path.empty()) {
        return false;
    }
    if (path.front() == '/' || path.front() == '\\') {
        return false;
    }
    if (path.size() > 1 && path[1] == ':') {
        return false;
    }
    // Every segment but the last is terminated by a separator; the last one
    // ends at the end of the string.
    std::string_view segment;
    for (std::size_t i = 0, start = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/' || path[i] == '\\') {
            segment = path.substr(start, i - start);
            if (segment == "..") {
                return false;
            }
            start = i + 1;
        }
    }
    return segment != ".." && segment != ".";
}

// Bytewise NOT.  `~` on a signed char is implementation friendly but sign
// extending, so always go through unsigned char.
inline unsigned char invertByte(unsigned char value) {
    return static_cast<unsigned char>(~value);
}

inline void invertBytes(unsigned char *data, std::size_t length) {
    for (std::size_t i = 0; i < length; ++i) {
        data[i] = invertByte(data[i]);
    }
}

inline void invertBytes(char *data, std::size_t length) {
    invertBytes(reinterpret_cast<unsigned char *>(data), length);
}

// ---------------------------------------------------------------------------
// Config block (INI) formatting and parsing
//
// Both sides of the container share these rules, so they live here instead of
// in a Qt QSettings wrapper: uPack writes `[app] entry="..."` and the stub reads
// it back, including values with quotes or backslashes (an entry may be a
// nested path such as `bin\setup.exe`).
// ---------------------------------------------------------------------------

// Quotes and escapes a value.  Always quoted, which also keeps names with
// leading or trailing spaces intact.
inline std::string quoteIniValue(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (const char ch : value) {
        switch (ch) {
        case '\\': out += "\\\\"; break;
        case '"':  out += "\\\""; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:   out.push_back(ch); break;
        }
    }
    out.push_back('"');
    return out;
}

// Full config block: both flags, the group and the entry, CRLF separated.
inline std::string formatConfigBlock(std::string_view entry) {
    std::string block;
    block.reserve(256);
    block.append(kSplitFlagStart).append("\r\n");
    block.append("[").append(kConfigGroup).append("]\r\n");
    block.append(kEntryKey).append("=").append(quoteIniValue(entry)).append("\r\n");
    block.append(kSplitFlagEnd).append("\r\n");
    return block;
}

// Reads the quoted value that starts at `from` (just past the opening quote).
// Returns the index after the closing quote, or npos when the quote never ends.
inline std::size_t scanQuotedValue(std::string_view line, std::size_t from, std::string *value) {
    std::string out;
    for (std::size_t i = from; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '"') {
            *value = std::move(out);
            return i + 1;
        }
        if (ch == '\\' && i + 1 < line.size()) {
            const char next = line[++i];
            switch (next) {
            case 'n':  out.push_back('\n'); break;
            case 'r':  out.push_back('\r'); break;
            case 't':  out.push_back('\t'); break;
            case '\\': out.push_back('\\'); break;
            case '"':  out.push_back('"');  break;
            default:   out.push_back('\\'); out.push_back(next); break;
            }
        } else {
            out.push_back(ch);
        }
    }
    return std::string::npos; // unterminated quote
}

// Parses the text between the two split flags and returns `[app] entry`.  The
// parser is tolerant on purpose (comments, blank lines, unquoted values, LF or
// CRLF) because the block stays editable after a package was built.
inline bool parseEntry(std::string_view block, std::string *entry, std::string *error) {
    bool inAppSection = false;
    bool found = false;
    std::string value;

    std::size_t pos = 0;
    while (pos <= block.size()) {
        const std::size_t eol = block.find_first_of("\r\n", pos);
        const std::size_t end = eol == std::string_view::npos ? block.size() : eol;
        std::string_view line = trimAscii(block.substr(pos, end - pos));
        pos = eol == std::string_view::npos ? block.size() + 1 : eol + 1;

        if (line.empty() || line.front() == ';' || line.front() == '#') {
            continue;
        }
        if (line.front() == '[') {
            const std::size_t close = line.find(']');
            const std::string_view name = close == std::string_view::npos
                                              ? std::string_view()
                                              : trimAscii(line.substr(1, close - 1));
            inAppSection = asciiEqualIgnoreCase(name, kConfigGroup);
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string_view key = trimAscii(line.substr(0, eq));
        const std::string_view raw = trimAscii(line.substr(eq + 1));
        if (!inAppSection || !asciiEqualIgnoreCase(key, kEntryKey)) {
            continue;
        }
        // Quoted or not: an unquoted value cannot contain a quote, so both
        // forms are unambiguous.
        if (!raw.empty() && raw.front() == '"') {
            if (scanQuotedValue(raw, 1, &value) == std::string::npos) {
                *error = "The config block has an unterminated string.";
                return false;
            }
        } else {
            value.assign(raw);
        }
        found = true;
    }

    if (!found) {
        *error = "The config block has no entry program ([app] entry).";
        return false;
    }
    std::string_view trimmed = trimAscii(value);
    entry->assign(trimmed.data(), trimmed.size());
    if (entry->empty()) {
        *error = "The config block has no entry program ([app] entry).";
        return false;
    }
    return true;
}

// Escapes newlines so a value can be embedded in a one line error message.
inline std::string printable(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (const char ch : value) {
        if (ch == '\n') {
            out += "\\n";
        } else if (ch == '\r') {
            out += "\\r";
        } else if (ch == '\t') {
            out += "\\t";
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

} // namespace ufsx

#endif // UFSX_COMMON_H
