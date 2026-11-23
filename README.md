# uSFX

[English](README.md) · [简体中文](README.zh-CN.md) — this file is the English version; the Chinese one lives in `README.zh-CN.md`.

Pack any program or file tree into a single self-extracting executable: when the resulting
`setup.exe` runs it first unpacks the embedded payload into a temporary directory, then launches
the configured entry program, and cleans everything up once that program exits. That suits
portable-app distribution, single-file installers, and small standalone programs that should not
ship a separate zip alongside them.

Windows only, **no Qt and no third-party runtime**: C++17 standard library where it can, Win32 API
where it cannot, and a vendored zlib 1.3.1 compiled straight into both executables, so the tools
themselves and the packages they build need no external DLL.

## Components

| Component | Role | Output |
| --- | --- | --- |
| `uPack` | Packer (command line): directory → zip → invert every byte → append to the stub | `release/uPack.exe` |
| `uSFX` | Self-extracting stub: scans itself, unpacks, runs the entry program, cleans up | `release/uSFX.exe` |
| `third_party/zlib/` | Vendored zlib 1.3.1 core sources (deflate / inflate / crc32), public domain | static library |
| `third_party/minizip/` | Upstream `zip.c`, `unzip.c`, `ioapi.c` from zlib's `contrib/minizip` | static library |
| `common/ufsx_common.h` | Container constants, exit codes, byte inversion, path validation | header only |
| `common/ufsx_archive.{h,cpp}` | Thin C++ wrapper over minizip; UTF-16 file paths, UTF-8 entry names | linked into both tools |
| `common/ufsx_text.h` | UTF-8 ↔ UTF-16 conversion and Win32 error text | header only |
| `common/ufsx_win.h` | The single place `windows.h` is included (with the usual lean-and-mean macros) | header only |

The zip container layer is minizip's C code (`zip.c` / `unzip.c`, the same files QuaZip wrapped),
called through `common/ufsx_archive.cpp`. QuaZip itself is gone: no `QFile`, no `QTextCodec`, no
`QSettings`.

## How it works

A package is an ordinary PE file with the data appended as overlay bytes at the end of the
executable:

```
┌────────────┬────────────────────────┬──────────────────────────────────┐
│ stub.exe   │ config block (INI)     │ payload (zip, inverted bytes)    │
└────────────┴────────────────────────┴──────────────────────────────────┘
              ↑ delimited by two ASCII markers
```

The config block looks like this:

```
#!%__uSFX_SPLIT_START_dd5de4df__%!#\r\n
[app]\r\n
entry="setup.exe"\r\n
#!%__uSFX_SPLIT_END_dd5de4df__%!#\r\n
```

- Both markers also appear inside the stub's own `.rdata`, so the stub only accepts a position
  where the `START` marker is immediately followed by the `[app]` section header and never
  matches its own string constants. CRLF and LF both work, and leading CR/LF after the end marker
  is skipped.
- Everything after the end marker is the payload: a standard zip whose bytes have each been
  replaced by `0xFF - b`.
- **The inversion is obfuscation, not encryption.** Anyone can undo it; the only purpose is to
  keep archive tools and antivirus scanners from treating the embedded zip as a separate file and
  flagging or opening it. Do not put secrets in a payload.
- While unpacking, the stub reads, decodes and writes to disk in 4 MiB chunks, so memory use does
  not depend on payload size; the config block is capped at 64 KiB.

## Build

Requires MSVC and [xmake](https://xmake.io) — that is all. No Qt, no vcpkg, no external archives.

```bat
cd /d E:\Code\Cpp\uSFX
xmake f -p windows -a x64 --toolchain=msvc
xmake build
```

- `xmake` compiles zlib and minizip as static libraries, then links `uPack` and `uSFX` against
  them; both binaries are copied to `release\` after every build so `pack.bat` finds them.
- The platform and toolchain must be given explicitly when configuring: on a machine with a
  MinGW/MSYS toolchain in `PATH`, xmake otherwise guesses `msys` and fails with
  `toolchain not found!`.
- Targets are plain C++17 (`set_languages("c++17")`); the C sources in `third_party` are built as
  C17. `set_encodings("utf-8")` keeps MSVC from reading the sources in the local code page.
- `uPack` and `uSFX` also call `SetConsoleOutputCP(CP_UTF8)`, so non-ASCII text in console output
  (a Chinese directory name, for instance) is not garbled.
- `set_runtimes("MT")` links the MSVC runtime statically into all three targets (zlib, minizip and
  the tools). Without it a package would need `VCRUNTIME140.dll` on the machine that runs it,
  which contradicts the point of a single-file executable; `dumpbin /dependents` on the built
  binaries shows only `SHELL32.dll` and `KERNEL32.dll`.

## Packing

### Command line

```
uPack <output.zip> <input>
uPack --sfx <stub.exe> --entry <name> <output.exe> <input> [--keep-zip]
```

| Option | Description |
| --- | --- |
| `<input>` | directory to pack (recursive, relative paths preserved) or a single file |
| `<output>` | output file, overwritten if it already exists |
| `--sfx <stub.exe>` | append the payload to the self-extracting stub (that is, `release\uSFX.exe`) |
| `--entry <name>` | program to launch after unpacking, relative to the payload root, e.g. `setup.exe` or `bin/app.exe`; it must exist inside the payload |
| `--keep-zip` | keep the intermediate zip in `--sfx` mode; the file is `<output>.payload.tmp` |
| `-q, --quiet` | print errors only |
| `-h, --help` / `-v, --version` | help / version |

`--entry` and `--keep-zip` only apply to `--sfx` mode; used on their own they fail right away
(exit code 1) instead of being silently ignored.

Example:

```bat
release\uPack.exe -q --sfx release\uSFX.exe --entry setup.exe dist\MySetup.exe dist\payload
```

On success the output looks like:

```
Created self-extracting program: dist\MySetup.exe (payload 551 B, 0.01 s)
  entry program: setup.exe
  file size: 396.1 KiB
```

### pack.bat

`pack.bat` in the repo root is a thin wrapper around that command; it looks for `uPack.exe` /
`uSFX.exe` in `%UFSX_BIN%`, `release\`, or `build\release\`:

```bat
pack.bat <payload_dir> <output.exe> <entry>
pack.bat dist dist\MySetup.exe setup.exe
```

### Legacy layout

The original workflow concatenated the pieces by hand
(`copy /b uSFX.exe + config.txt + 1.zip output.exe /y`). Packages built that way contain nothing
from `uPack` and are still parsed correctly by the current stub, so there is no need to repack
them.

## Config block

| Key | Meaning |
| --- | --- |
| `[app] entry` | entry program, must be a path inside the payload (no `..`, `C:\...` or `\...`) |

An `entry` ending in `.bat` / `.cmd` is run through `cmd.exe /c`; anything else is started
directly. The parser is a small hand-written INI reader in `common/ufsx_common.h` — section names
are matched case-insensitively, values may be quoted or bare.

The config block is plain-text INI and stays editable after packing, so **the stub validates
`entry` again on its own**: a package that breaks the relative-path rule is refused (exit code 1),
which means editing the config block cannot make the package run a program outside `%TEMP%`.

## Runtime behavior

```
setup.exe [-q] [--keep]
```

1. Scan its own file for the config block (256 KiB chunks with overlapping boundaries so a marker
   is never cut in half, up to 64 KiB of config text);
2. Parse the config block and read `entry`;
3. Stream-decode the bytes after the marker into `payload.zip` in the work directory (4 MiB chunks);
4. Verify the decoded head really is an inverted zip local-header signature (`PK\x03\x04`);
5. Extract with minizip into `%TEMP%\uSFX-<random>` (a fresh directory per run, so runs never
   collide), re-checking every entry name against `isSafeRelativePath()`;
6. Launch the entry program with that directory as its CWD and wait for it to finish;
7. Delete the work directory (unless `--keep`) and return the stub's own exit code.

| Stub option | Effect |
| --- | --- |
| `-q, --quiet, --silent` | errors only; meant for CI / unattended runs, combine with exit codes |
| `--keep` | keep the extraction directory even after a successful run (debugging) |

The stub is a console program: it prints the version, the entry program and the extraction
directory before starting the entry, then `finished in <seconds>`. When the entry cannot be started
or exits non-zero the work directory is **always** kept (regardless of `--keep`) and its path is
printed, so a failed install can be inspected; delete `%TEMP%\uSFX-*` yourself once you are done.

## Exit codes

The stub and the packer share one set of codes (see `common/ufsx_common.h`):

| Code | Name | Meaning |
| --- | --- | --- |
| 0 | `ExitOk` | success |
| 1 | `ExitInvalidInput` | stub: config block missing or corrupted, or an illegal entry path<br>uPack: bad command-line arguments |
| 2 | `ExitNoWorkDir` | cannot create the work directory (permissions or disk space) |
| 3 | `ExitUnpackFailed` | stub: the payload cannot be read, decoded or written<br>uPack: compression / inversion / write failed |
| 4 | `ExitExtractFailed` | the payload cannot be extracted (corrupted, truncated, out of space) |
| 5 | `ExitEntryFailed` | entry program missing, cannot start, or crashed |

The success of the package is the success of the entry program: a zero exit code is success, and
`3010` (reboot required) / `1641` (reboot initiated) count as success too, because that is what
installers return after scheduling a restart. Any other exit code makes the stub print
`<entry> exited with code <n>` and return `5` (`ExitEntryFailed`), so a caller only needs to know
whether the install worked. The entry's own code therefore does not leak into the package's
return value; read the printed message when the number matters.

## Security notes

- Extraction is confined to `%TEMP%\uSFX-<random>`; `ZipReader` refuses entries that are absolute,
  contain `..`, or start at a drive root, in addition to the stub's own `entry` check.
- The entry program is checked twice by `isSafeRelativePath()` (`uPack` refuses to build it, the
  stub refuses to run it).
- The payload is not encrypted; do not rely on it to keep data secret. Encrypt the outer layer
  yourself if you need confidentiality.

## Repository layout

```
uSFX/
├── common/ufsx_common.h          shared constants and helpers (container, exit codes, inversion, paths)
├── common/ufsx_archive.h/.cpp    minizip wrapper: zip writing and extraction
├── common/ufsx_text.h            UTF-8 / UTF-16 conversion, Win32 error text
├── common/ufsx_win.h             windows.h include point
├── uPack/main.cpp                packer
├── uSFX/main.cpp                 stub: scan / decode / extract / run / cleanup
├── uSFX/utils.h/.cpp             work directory, process launch, path helpers
├── uSFX/icon.ico
├── third_party/zlib/             vendored zlib 1.3.1 core
├── third_party/minizip/          zip.c / unzip.c / ioapi.c from zlib contrib
├── xmake.lua                     build script
├── pack.bat                      packing wrapper script
└── config.txt                    sample config block
```

## Known limitations

- A single entry program only; no multi-step install flow and no language-selection UI.
- The package is neither signed nor integrity-checked; sign it yourself (`signtool`) when you
  distribute it.
- Compression settings are not tunable (deflate with minizip's default level), and encrypted zips
  or passwords are not supported.
- The stub is roughly 395 KiB (404,992 bytes with the default MSVC build); payload size =
  compressed contents plus the config block (about 100 B).
- The work directory must exist while the entry program runs, so the stub waits until it exits.
  If the entry spawns background processes and returns immediately, cleanup deletes files those
  processes still use (in that case the entry has to keep them alive itself).
- Windows only.
