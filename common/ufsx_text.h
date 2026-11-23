#ifndef UFSX_TEXT_H
#define UFSX_TEXT_H

// UTF-8 <-> UTF-16 conversion at the Win32 boundary.  Inside the project every
// path and message is UTF-8 std::string; Windows APIs want UTF-16, so the only
// conversions happen here (MultiByteToWideChar / WideCharToMultiByte).

#include "ufsx_win.h"

#include <string>
#include <string_view>

namespace ufsx {

inline std::string wideToUtf8(std::wstring_view text) {
    if (text.empty()) {
        return std::string();
    }
    const int length = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                             nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return std::string();
    }
    std::string out(static_cast<std::size_t>(length), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length,
                          nullptr, nullptr);
    return out;
}

inline std::wstring utf8ToWide(std::string_view text) {
    if (text.empty()) {
        return std::wstring();
    }
    const int length = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                             nullptr, 0);
    if (length <= 0) {
        return std::wstring();
    }
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length);
    return out;
}

// Text of the last Win32 error (GetLastError inside) as UTF-8, e.g.
// "The system cannot find the file specified. (2)".
//
// System messages contain "%1"/"%2" placeholders.  FORMAT_MESSAGE_IGNORE_INSERTS
// leaves them in place, so pass the subject ("%1") when the caller knows it
// (a file name, say) and the rest is dropped: a message such as
// "%1 is not a valid Win32 application." then reads naturally instead of
// showing an unfilled template.
inline std::string win32ErrorMessage(unsigned long code, std::wstring_view subject = {}) {
    wchar_t buffer[512] = {};
    const DWORD flags = FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD capacity = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
    const DWORD length = ::FormatMessageW(flags, nullptr, code, 0, buffer, capacity, nullptr);
    std::wstring text(buffer, length);
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
        text.pop_back();
    }
    for (wchar_t digit = L'1'; digit <= L'9'; ++digit) {
        const std::wstring placeholder = std::wstring(L"%") + digit;
        const std::wstring replacement = digit == L'1' ? std::wstring(subject) : std::wstring();
        std::size_t at = text.find(placeholder);
        while (at != std::wstring::npos) {
            text.replace(at, placeholder.size(), replacement);
            at = text.find(placeholder, at + replacement.size());
        }
    }
    std::string out = wideToUtf8(text);
    if (out.empty()) {
        return "Win32 error " + std::to_string(code);
    }
    out += " (" + std::to_string(code) + ")";
    return out;
}

// Case-insensitive comparison of two UTF-16 paths, the way Windows compares
// file names.  Used to refuse `uPack` calls that would overwrite their input.
inline bool samePathIgnoreCase(std::wstring_view lhs, std::wstring_view rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    return ::CompareStringOrdinal(lhs.data(), static_cast<int>(lhs.size()), rhs.data(),
                                  static_cast<int>(rhs.size()), TRUE) == CSTR_EQUAL;
}

// Reads an environment variable.  Returns false when it is not set; an empty
// value counts as set (Windows allows FOO= ).
inline bool readEnvironment(std::wstring_view name, std::wstring *value) {
    std::wstring buffer(256, L'\0');
    for (;;) {
        ::SetLastError(ERROR_SUCCESS);
        const DWORD length = ::GetEnvironmentVariableW(
            name.data(), buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            const DWORD code = ::GetLastError();
            if (code == ERROR_SUCCESS) {
                *value = std::wstring();
                return true;
            }
            return false;
        }
        if (length < buffer.size()) {
            *value = std::wstring(buffer.data(), length);
            return true;
        }
        buffer.resize(static_cast<std::size_t>(length) + 1);
    }
}

} // namespace ufsx

#endif // UFSX_TEXT_H
