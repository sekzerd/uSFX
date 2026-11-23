#ifndef UFSX_UTILS_H
#define UFSX_UTILS_H

/**
 * Win32 helpers used by the stub: a temporary directory, best-effort removal,
 * and starting the entry program.  Nothing here touches Qt; the obvious
 * standard library replacements (std::filesystem) are used for the filesystem
 * work, and the Windows API only where the standard library has no answer
 * (unique directory creation, process launch and exit codes).
 */

#include "ufsx_win.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace ufsx {

// Creates a unique directory under %TEMP% (falling back to the current
// directory).  `path` receives the absolute path, UTF-16 because it is handed
// straight to Win32 and the filesystem.
bool createTemporaryDirectory(std::wstring *path, std::string *error);

// Deletes `path` and everything below it.  Failures are swallowed: the
// extraction directory is disposable and a locked file must not turn a
// successful install into a failed one.
void removeTreeBestEffort(const std::wstring &path);

struct ProcessResult {
    bool started = false;
    unsigned long exitCode = 0;
    std::string error;
};

// Runs `commandLine` (the program is the first argument, already quoted) with
// `workingDirectory` as its current directory, and waits for it to finish.
// `subject` fills the "%1" placeholder of Win32 error messages, normally the
// name of the entry program that failed to start.
ProcessResult runProgram(const std::wstring &commandLine, const std::wstring &workingDirectory,
                         const std::wstring &subject = std::wstring());

// Quotes a single argument for a Windows command line, escaping embedded
// quotes so an entry such as `my "weird" setup.exe` still launches.
std::wstring quoteArgument(std::wstring_view argument);

// Full path of this executable.
bool selfPath(std::wstring *path, std::string *error);

} // namespace ufsx

#endif // UFSX_UTILS_H
