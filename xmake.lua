-- uSFX: packer + self-extracting stub, built without Qt.
--
-- Two plain C++17 executables share common/ and a vendored zlib 1.3.1
-- (third_party/zlib, public domain).  No package manager, no external DLLs:
-- `xmake` is the only build requirement.
--
--   xmake            build both tools (release)
--   xmake -m debug   debug build
--   xmake -r         rebuild
--   xmake clean
--
-- Binaries land in build/<platform>/<arch>/<mode>/ and are copied to release/
-- afterwards so pack.bat finds them without %UFSX_BIN%.

add_rules("mode.debug", "mode.release")

set_project("uSFX")
set_version("2.0.0")
set_languages("c++17")
-- The sources are pure ASCII, but keeping UTF-8 for sources and the console is
-- a cheap guard against a stray character in a future edit.
set_encodings("utf-8")

local function ufsx_target(name, source, extra)
    target(name)
        set_kind("binary")
        add_deps("zlib", "minizip")
        add_includedirs("common")
        add_files(source, "common/ufsx_archive.cpp")
        if extra then
            add_files(extra)
        end
        add_syslinks("shell32", "advapi32", "user32")
        add_defines("UNICODE", "_UNICODE", "_CRT_SECURE_NO_WARNINGS",
                    "WIN32_LEAN_AND_MEAN", "NOMINMAX")
        set_warnings("all")
        -- /MT: the stub must be a single self-contained file.  With the default
        -- dynamic runtime it would need VCRUNTIME140.dll on the target machine.
        set_runtimes("MT")
        after_build(function (t)
            local dir = path.join(os.projectdir(), "release")
            if not os.isdir(dir) then
                os.mkdir(dir)
            end
            os.cp(t:targetfile(), dir)
        end)
end

-- Vendored zlib.  Only the core compression sources are compiled: gz*.c belong
-- to the gzip file API, which this project never calls.
target("zlib")
    set_kind("static")
    set_runtimes("MT")
    set_languages("c17")
    set_warnings("none")
    add_includedirs("third_party/zlib", {public = true})
    add_files("third_party/zlib/adler32.c",
              "third_party/zlib/compress.c",
              "third_party/zlib/crc32.c",
              "third_party/zlib/deflate.c",
              "third_party/zlib/infback.c",
              "third_party/zlib/inffast.c",
              "third_party/zlib/inflate.c",
              "third_party/zlib/inftrees.c",
              "third_party/zlib/trees.c",
              "third_party/zlib/uncompr.c",
              "third_party/zlib/zutil.c")

-- minizip: zip.c / unzip.c / ioapi.c, taken verbatim from zlib 1.3.1's
-- contrib/minizip.  These are the four files uSFX depends on instead of
-- QuaZip's C++ wrappers; ioapi.c is the stdio file layer that zip.c and
-- unzip.c call into (the wrapper passes its own UTF-16 callbacks at runtime,
-- ioapi.c merely provides the call_z* dispatch helpers).
target("minizip")
    set_kind("static")
    set_runtimes("MT")
    set_languages("c17")
    set_warnings("none")
    add_deps("zlib")
    add_includedirs("third_party/minizip", {public = true})
    add_files("third_party/minizip/ioapi.c",
              "third_party/minizip/zip.c",
              "third_party/minizip/unzip.c")

ufsx_target("uPack", "uPack/main.cpp")
ufsx_target("uSFX", "uSFX/main.cpp", "uSFX/utils.cpp")
