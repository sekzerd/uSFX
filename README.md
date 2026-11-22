# uSFX

[English](README.md) · [简体中文](README.zh-CN.md) — this file is the English version; the Chinese one lives in `README.zh-CN.md`.

Pack any program or file tree into a single self-extracting executable: when the resulting
`setup.exe` runs it first unpacks the embedded payload into a temporary directory, then launches
the configured entry program, and cleans everything up once that program exits. That suits
portable-app distribution, single-file installers, and small standalone programs that should not
ship a separate zip alongside them.

Windows only, Qt 5 + MSVC with Qt linked statically, so **the packages it builds need no Qt DLLs**.

## Components

| Component | Role | Output |
| --- | --- | --- |
| `uPack` | Packer (command line): directory → zip → invert every byte → append to the stub | `release/uPack.exe` |
| `uSFX` | Self-extracting stub: scans itself, unpacks, runs the entry program, cleans up | `release/uSFX.exe` |
| `quazip/` | QuaZip archive library bundled with the repo (zip read/write) | static library (compiled from source) |
| `common/ufsx_common.h` | Shared container constants, exit codes, byte inversion, path validation | header only |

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
  matches its own string constants. CRLF and LF both work.
- Everything after the end marker is the payload: a standard zip whose bytes have each been
  replaced by `0xFF - b`.
- **The inversion is obfuscation, not encryption.** Anyone can undo it; the only purpose is to
  keep archive tools and antivirus scanners from treating the embedded zip as a separate file and
  flagging or opening it. Do not put secrets in a payload.
- While unpacking, the stub reads, decodes and writes to disk in 4 MiB chunks, so memory use does
  not depend on payload size; the config block is capped at 64 KiB.

## Build

Requires the Qt 5.14.2 static libraries plus MSVC (Qt 6 will not work: the bundled QuaZip 0.9
depends on `QTextCodec`, an API removed in Qt 6).

```bat
call "D:\SDK\VisualStudio\18C\VC\Auxiliary\Build\vcvars64.bat"
mkdir build-base && cd build-base
"D:\SDK\Qt\toolchain\qt_5.14.2_static_x64_MSVC2026\bin\qmake.exe" ..\uSFX.pro
nmake
```

- The root `uSFX.pro` is `TEMPLATE = subdirs` and builds both the `uPack` and `uSFX` subprojects
  in one run.
- Build output goes to `release/` at the repo root (`DESTDIR`) and intermediate files to
  `build-base/`; both are in `.gitignore`. Seeing `release/` and `debug/` directories at the root
  is normal.
- The sources are plain ASCII English now, but `.pro` still sets `QMAKE_CXXFLAGS += /utf-8`.
  Keeping it means any non-ASCII literal added later is parsed correctly; without it MSVC reads
  the sources in the local code page (936) and fails with
  `C2001: newline in character constant`.
- `uPack` also calls `SetConsoleOutputCP(CP_UTF8)`, so non-ASCII text in console output (a
  Chinese directory name, for instance) is not garbled.
- The static Qt libraries require the `/MT` runtime (otherwise `LNK2038: mismatch detected for
  'RuntimeLibrary'`); qmake's default configuration already does this.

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
| `--sfx <stub.exe>` | append the payload to the self-extracting stub (that is, `release/uSFX.exe`) |
| `--entry <name>` | program to launch after unpacking, relative to the payload root, e.g. `setup.exe` or `bin/app.exe` |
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
Created self-extracting program: dist\MySetup.exe (payload 436 B, 0.02 s)
```

### pack.bat

`pack.bat` in the repo root is a thin wrapper around that command; it looks for `uPack.exe` /
`uSFX.exe` in `release\`, `build\release\`, or the directory named by `%UFSX_BIN%`:

```bat
pack.bat <payload_dir> <output.exe> <entry>
pack.bat dist setup.exe setup.exe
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
directly.

The config block is plain-text INI and stays editable after packing, so **the stub validates
`entry` again on its own**: a package that breaks the relative-path rule is refused (exit code 1),
which means editing the config block cannot make the package run a program outside `%TEMP%`.

## Runtime behavior

1. Scan its own file for the config block (256 KiB chunks with overlapping boundaries so a marker
   is never cut in half);
2. Parse the config block with `QSettings` and read `entry`;
3. Stream-decode the bytes after the marker into `payload.zip`;
4. Extract with QuaZip into `%TEMP%\uSFX_<uuid>` (a fresh directory per run, so runs never collide);
5. Launch the entry program with that directory as its CWD and wait for it to finish;
6. Delete the work directory and return the entry program's exit code.

Any failed step shows a message box first (it can be turned off with an environment variable) and
then cleans up the work directory.

| Environment variable | Effect |
| --- | --- |
| `UFSX_NO_UI=1` | no message boxes; meant for CI / unattended runs, combine with exit codes |
| `UFSX_KEEP_WORKDIR=1` | keep the work directory for debugging (by default it is always deleted) |

Log: `%TEMP%\uSFX.log`, truncated automatically past 256 KiB. Release builds write it too — the
stub is a windowed program, so a failed run with no log leaves no clue at all. The log also goes
to `OutputDebugString`, which DebugView can show.

## Exit codes

The stub and the packer share one set of codes (see `common/ufsx_common.h`):

| Code | Name | Meaning |
| --- | --- | --- |
| 0 | `ExitOk` | success |
| 1 | `ExitInvalidInput` | stub: config block missing or corrupted, or an illegal entry path<br>uPack: bad command-line arguments |
| 2 | `ExitNoWorkDir` | cannot create the work directory (permissions or disk space) |
| 3 | `ExitUnpackFailed` | stub: the payload cannot be written or decoded<br>uPack: compression / inversion / write failed |
| 4 | `ExitExtractFailed` | the payload cannot be extracted (corrupted, truncated, out of space) |
| 5 | `ExitEntryFailed` | entry program missing, cannot start, or crashed |

When the entry program exits normally **its own exit code is returned unchanged**, so any value
outside `0`–`5` (or one that collides with the table above) comes from the program that was
launched and does not mean the stub failed: an entry returning `7` makes the package return `7`.

## Security notes

- Extraction is confined to `%TEMP%\uSFX_<uuid>`; QuaZip's `extractDir` skips path-traversal
  entries.
- The entry program is checked twice by `isSafeRelativePath()` (`uPack` refuses to build it, the
  stub refuses to run it).
- The payload is not encrypted; do not rely on it to keep data secret. Encrypt the outer layer
  yourself if you need confidentiality.

## Repository layout

```
uSFX/
├── common/ufsx_common.h          shared constants and helpers (container, exit codes, inversion, paths)
├── uPack/main.cpp                packer
├── uPack/uPack.pro
├── uSFX/main.cpp                 stub: scan / decode / extract / run / cleanup
├── uSFX/utils.h
├── uSFX/utils.cpp                logging, message boxes, work directory
├── uSFX/uSFX.pro
├── uSFX/icon.ico
├── quazip/                       bundled QuaZip
├── pack.bat                      packing wrapper script
├── config.txt                    sample config block
└── uSFX.pro                      subdirs project                              subdirs project
```

## Known limitations

- A single entry program only; no multi-step install flow and no language-selection UI.
- The package is neither signed nor integrity-checked; sign it yourself (`signtool`) when you
  distribute it.
- Compression settings are not tunable (QuaZip defaults to deflate), and encrypted zips or
  passwords are not supported.
- Qt is linked statically, so the stub is about 3.4 MB; payload size = compressed contents plus
  the config block (about 100 B).
- The work directory must exist while the entry program runs, so the stub waits until it exits.
  If the entry spawns background processes and returns immediately, cleanup deletes files those
  processes still use (in that case the entry has to keep them alive itself).
- Windows only.
