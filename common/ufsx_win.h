#ifndef UFSX_WIN_H
#define UFSX_WIN_H

// Single place that pulls in <windows.h>, so every translation unit gets the
// same lean, macro-clean view of the API.  Must be included before any header
// that might drag in windows.h on its own (the standard library headers do not,
// but <filesystem> does include <sys/stat.h> etc.).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <windows.h>
#include <shellapi.h> // CommandLineToArgvW (the stub's argument parser)

#endif // UFSX_WIN_H
