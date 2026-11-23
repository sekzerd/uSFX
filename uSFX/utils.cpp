#include "utils.h"

#include "ufsx_text.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <system_error>
#include <vector>

namespace ufsx {

namespace {

std::wstring temporaryBase() {
    std::vector<wchar_t> buffer(MAX_PATH + 1);
    for (;;) {
        const DWORD length = ::GetTempPathW(static_cast<DWORD>(buffer.size()), buffer.data());
        if (length == 0) {
            return L".";
        }
        if (length < buffer.size()) {
            return std::wstring(buffer.data(), length);
        }
        buffer.resize(static_cast<std::size_t>(length) + 1);
    }
}

std::wstring randomSuffix() {
    static const wchar_t kDigits[] = L"0123456789abcdef";
    std::wstring suffix;
    suffix.reserve(8);
    const std::uint64_t seed = ::GetTickCount64() ^ (static_cast<std::uint64_t>(::GetCurrentProcessId()) << 17);
    std::uint64_t state = seed | 1;
    for (int i = 0; i < 8; ++i) {
        // xorshift64* keeps this dependency free and is random enough for a
        // directory name inside %TEMP%.
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        suffix.push_back(kDigits[state & 0xF]);
    }
    return suffix;
}

} // namespace

bool createTemporaryDirectory(std::wstring *path, std::string *error) {
    const std::wstring base = temporaryBase();
    for (int attempt = 0; attempt < 64; ++attempt) {
        std::wstring candidate = base;
        if (!candidate.empty() && candidate.back() != L'\\' && candidate.back() != L'/') {
            candidate.push_back(L'\\');
        }
        candidate += L"uSFX-";
        candidate += randomSuffix();

        if (::CreateDirectoryW(candidate.c_str(), nullptr) != 0) {
            *path = candidate;
            return true;
        }
        const DWORD code = ::GetLastError();
        if (code != ERROR_ALREADY_EXISTS) {
            *error = "Cannot create a temporary directory under " + wideToUtf8(base) + ": " +
                     win32ErrorMessage(code) + ".";
            return false;
        }
    }
    *error = "Cannot create a temporary directory under " + wideToUtf8(base) + ".";
    return false;
}

void removeTreeBestEffort(const std::wstring &path) {
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(path), ec);
    (void)ec; // deliberately ignored, see utils.h
}

std::wstring quoteArgument(std::wstring_view argument) {
    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        return std::wstring(argument);
    }
    std::wstring out;
    out.push_back(L'"');
    for (std::size_t i = 0; i < argument.size(); ++i) {
        std::size_t backslashes = 0;
        while (i < argument.size() && argument[i] == L'\\') {
            ++i;
            ++backslashes;
        }
        if (i == argument.size()) {
            // Trailing backslashes must be doubled, otherwise they escape the
            // closing quote.
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (argument[i] == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(argument[i]);
        }
    }
    out.push_back(L'"');
    return out;
}

ProcessResult runProgram(const std::wstring &commandLine, const std::wstring &workingDirectory,
                         const std::wstring &subject) {
    ProcessResult result;

    std::wstring line = commandLine;
    line.push_back(L'\0');
    std::vector<wchar_t> mutableLine(line.begin(), line.end());

    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};

    if (::CreateProcessW(nullptr, mutableLine.data(), nullptr, nullptr, FALSE, 0, nullptr,
                         workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startup,
                         &process) == 0) {
        result.error = "Cannot start the entry program: " +
                       win32ErrorMessage(::GetLastError(), subject) + ".";
        return result;
    }

    ::CloseHandle(process.hThread);
    result.started = true;
    ::WaitForSingleObject(process.hProcess, INFINITE);
    if (::GetExitCodeProcess(process.hProcess, &result.exitCode) == 0) {
        result.error = "Cannot read the exit code of the entry program: " +
                       win32ErrorMessage(::GetLastError()) + ".";
    }
    ::CloseHandle(process.hProcess);
    return result;
}

bool selfPath(std::wstring *path, std::string *error) {
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            *error = "Cannot locate this executable: " + win32ErrorMessage(::GetLastError()) + ".";
            return false;
        }
        if (length < buffer.size()) {
            *path = std::wstring(buffer.data(), length);
            return true;
        }
        if (buffer.size() >= 32768) {
            *error = "The path of this executable is too long.";
            return false;
        }
        buffer.resize(buffer.size() * 2);
    }
}

} // namespace ufsx
