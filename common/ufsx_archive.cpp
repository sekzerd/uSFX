/**
 * ufsx_archive.cpp - minizip (zip.c / unzip.c) driven zip access for uSFX.
 *
 * The two C files from third_party/minizip do all of the container work; this
 * translation unit only adapts them to C++17 and supplies an ioapi that opens
 * UTF-16 paths (minizip's stock ioapi.c uses fopen() and hence the ANSI code
 * page, which breaks on any path containing a non-Latin-1 character).
 */

#include "ufsx_archive.h"

#include "ufsx_common.h"
#include "ufsx_text.h"
#include "ufsx_win.h"

extern "C" {
#include "ioapi.h"
#include "unzip.h"
#include "zip.h"
}

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <string>

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kCopyChunk = 64U * 1024U;
constexpr unsigned kUtf8NameFlag = 0x0800U;
constexpr std::size_t kMaxEntryName = 255U;

// ---------------------------------------------------------------------------
// ioapi callbacks over a UTF-16 path.
//
// minizip hands the `filename` pointer back untouched, so zipOpen2_64/
// unzOpen2_64 receive the address of a std::wstring's buffer and nothing in
// between assumes a char encoding.
// ---------------------------------------------------------------------------

voidpf ZCALLBACK openStream(voidpf, const void *filename, int mode) {
    const wchar_t *path = static_cast<const wchar_t *>(filename);
    const bool writing = (mode & ZLIB_FILEFUNC_MODE_WRITE) != 0 ||
                         (mode & ZLIB_FILEFUNC_MODE_CREATE) != 0;
    return ::_wfopen(path, writing ? L"wb" : L"rb");
}

uLong ZCALLBACK readStream(voidpf, voidpf stream, void *buffer, uLong size) {
    return static_cast<uLong>(
        ::fread(buffer, 1, static_cast<std::size_t>(size), static_cast<FILE *>(stream)));
}

uLong ZCALLBACK writeStream(voidpf, voidpf stream, const void *buffer, uLong size) {
    return static_cast<uLong>(
        ::fwrite(buffer, 1, static_cast<std::size_t>(size), static_cast<FILE *>(stream)));
}

ZPOS64_T ZCALLBACK tellStream(voidpf, voidpf stream) {
    return static_cast<ZPOS64_T>(::_ftelli64(static_cast<FILE *>(stream)));
}

long ZCALLBACK seekStream(voidpf, voidpf stream, ZPOS64_T offset, int origin) {
    const int stdioOrigin = origin == ZLIB_FILEFUNC_SEEK_CUR ? SEEK_CUR
                            : origin == ZLIB_FILEFUNC_SEEK_END ? SEEK_END
                                                               : SEEK_SET;
    return ::_fseeki64(static_cast<FILE *>(stream), static_cast<__int64>(offset), stdioOrigin) == 0
               ? 0
               : -1;
}

int ZCALLBACK closeStream(voidpf, voidpf stream) {
    return ::fclose(static_cast<FILE *>(stream));
}

int ZCALLBACK errorStream(voidpf, voidpf stream) {
    return ::ferror(static_cast<FILE *>(stream)) != 0 ? Z_ERRNO : Z_OK;
}

void fillWideFileFunc(zlib_filefunc64_def *funcs) {
    std::memset(funcs, 0, sizeof(*funcs));
    funcs->zopen64_file = openStream;
    funcs->zread_file = readStream;
    funcs->zwrite_file = writeStream;
    funcs->ztell64_file = tellStream;
    funcs->zseek64_file = seekStream;
    funcs->zclose_file = closeStream;
    funcs->zerror_file = errorStream;
    funcs->opaque = nullptr;
}

std::string zipErrorText(int code) {
    switch (code) {
    case ZIP_OK:
        return "ok";
    case ZIP_ERRNO:
        return "stdio error";
    case ZIP_PARAMERROR:
        return "invalid parameter";
    case ZIP_BADZIPFILE:
        return "bad zip file";
    case ZIP_INTERNALERROR:
        return "internal error";
    default:
        return "zip error " + std::to_string(code);
    }
}

std::string unzErrorText(int code) {
    switch (code) {
    case UNZ_OK:
        return "ok";
    case UNZ_END_OF_LIST_OF_FILE:
        return "no more entries";
    case UNZ_ERRNO:
        return "stdio error";
    case UNZ_PARAMERROR:
        return "invalid parameter";
    case UNZ_BADZIPFILE:
        return "bad zip file";
    case UNZ_INTERNALERROR:
        return "internal error";
    case UNZ_CRCERROR:
        return "crc mismatch";
    default:
        return "unzip error " + std::to_string(code);
    }
}

// Entry names are stored '/' separated in UTF-8.  Anything else that shows up
// in a foreign archive is normalised here before validation: backslashes
// become slashes and a leading "./" is dropped.
std::string normalizeEntryName(std::string_view raw) {
    std::string name;
    name.reserve(raw.size());
    for (char ch : raw) {
        name.push_back(ch == '\\' ? '/' : ch);
    }
    while (name.size() > 2 && name[0] == '.' && name[1] == '/') {
        name.erase(0, 2);
    }
    return name;
}

// mtime -> DOS date/time, so extracted files keep the build timestamp instead
// of the 1980-01-01 fallback.
bool fileTimestamp(const fs::path &source, zip_fileinfo *info) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!::GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &data)) {
        return false;
    }
    FILETIME local{};
    if (!::FileTimeToLocalFileTime(&data.ftLastWriteTime, &local)) {
        return false;
    }
    SYSTEMTIME stamp{};
    if (!::FileTimeToSystemTime(&local, &stamp)) {
        return false;
    }
    info->tmz_date.tm_sec = static_cast<int>(stamp.wSecond);
    info->tmz_date.tm_min = static_cast<int>(stamp.wMinute);
    info->tmz_date.tm_hour = static_cast<int>(stamp.wHour);
    info->tmz_date.tm_mday = static_cast<int>(stamp.wDay);
    info->tmz_date.tm_mon = static_cast<int>(stamp.wMonth) - 1; // 0 based
    info->tmz_date.tm_year = static_cast<int>(stamp.wYear);
    info->dosDate = 0; // minizip converts tmz_date when dosDate is zero
    return true;
}

bool setError(std::string *error, std::string_view text) {
    if (error != nullptr) {
        *error = std::string(text);
    }
    return false;
}

} // namespace

namespace ufsx {

// ---------------------------------------------------------------------------
// ZipWriter
// ---------------------------------------------------------------------------

ZipWriter::~ZipWriter() { abandon(); }

void ZipWriter::abandon() {
    if (m_zip != nullptr) {
        zipClose(static_cast<zipFile>(m_zip), nullptr);
        m_zip = nullptr;
    }
}

bool ZipWriter::open(const fs::path &path, std::string *error) {
    abandon();
    m_entries = 0;

    zlib_filefunc64_def funcs;
    fillWideFileFunc(&funcs);
    const std::wstring widePath = path.wstring();
    m_zip = zipOpen2_64(widePath.c_str(), APPEND_STATUS_CREATE, nullptr, &funcs);
    if (m_zip == nullptr) {
        return setError(error, "cannot create " + path.string());
    }
    return true;
}

bool ZipWriter::addFile(std::string_view entryName, const fs::path &source,
                        std::string *error) {
    if (m_zip == nullptr) {
        return setError(error, "archive is not open");
    }

    const std::string name = normalizeEntryName(entryName);
    if (!isSafeRelativePath(name)) {
        return setError(error, "unsafe entry name: " + name);
    }
    if (name.size() > kMaxEntryName) {
        return setError(error, "entry name too long: " + name);
    }

    std::error_code ec;
    const std::uintmax_t size = fs::file_size(source, ec);
    if (ec) {
        return setError(error, "cannot stat " + source.string() + ": " + ec.message());
    }

    zip_fileinfo info{};
    if (!fileTimestamp(source, &info)) {
        std::memset(&info.tmz_date, 0, sizeof(info.tmz_date));
        info.dosDate = 0;
    }

    int rc = zipOpenNewFileInZip4_64(static_cast<zipFile>(m_zip), name.c_str(), &info, nullptr, 0,
                                     nullptr, 0, nullptr, Z_DEFLATED, Z_DEFAULT_COMPRESSION,
                                     0 /* raw */, -MAX_WBITS, DEF_MEM_LEVEL, Z_DEFAULT_STRATEGY,
                                     nullptr, 0, 0x0014 /* version made by */,
                                     kUtf8NameFlag, size >= 0xFFFFFFFFULL ? 1 : 0);
    if (rc != ZIP_OK) {
        return setError(error, "cannot add " + name + ": " + zipErrorText(rc));
    }

    FILE *input = ::_wfopen(source.wstring().c_str(), L"rb");
    if (input == nullptr) {
        zipCloseFileInZip(static_cast<zipFile>(m_zip));
        return setError(error, "cannot read " + source.string());
    }

    std::string chunk(kCopyChunk, '\0');
    bool ok = true;
    std::uintmax_t copied = 0;
    for (;;) {
        const std::size_t read = ::fread(chunk.data(), 1, chunk.size(), input);
        if (read == 0) {
            if (::ferror(input) != 0) {
                ok = setError(error, "read error in " + source.string());
            }
            break;
        }
        copied += read;
        rc = zipWriteInFileInZip(static_cast<zipFile>(m_zip), chunk.data(),
                                 static_cast<unsigned>(read));
        if (rc != ZIP_OK) {
            ok = setError(error, "cannot compress " + name + ": " + zipErrorText(rc));
            break;
        }
    }
    ::fclose(input);

    if (!ok) {
        zipCloseFileInZip(static_cast<zipFile>(m_zip));
        return false;
    }

    if (copied != size) {
        zipCloseFileInZip(static_cast<zipFile>(m_zip));
        return setError(error, "file changed while packing: " + source.string());
    }

    rc = zipCloseFileInZip(static_cast<zipFile>(m_zip));
    if (rc != ZIP_OK) {
        return setError(error, "cannot finish " + name + ": " + zipErrorText(rc));
    }
    ++m_entries;
    return true;
}

bool ZipWriter::addDirectory(std::string_view entryName, std::string *error) {
    if (m_zip == nullptr) {
        return setError(error, "archive is not open");
    }

    std::string name = normalizeEntryName(entryName);
    if (name.empty() || name.back() != '/') {
        name.push_back('/');
    }
    if (!isSafeRelativePath(name)) {
        return setError(error, "unsafe entry name: " + name);
    }
    if (name.size() > kMaxEntryName) {
        return setError(error, "entry name too long: " + name);
    }

    zip_fileinfo info{};
    std::memset(&info, 0, sizeof(info));
    info.external_fa = 0x10; // MS-DOS directory attribute

    int rc = zipOpenNewFileInZip4_64(static_cast<zipFile>(m_zip), name.c_str(), &info, nullptr, 0,
                                     nullptr, 0, nullptr, 0 /* stored */, 0, 0, -MAX_WBITS,
                                     DEF_MEM_LEVEL, Z_DEFAULT_STRATEGY, nullptr, 0, 0x0014,
                                     kUtf8NameFlag, 0);
    if (rc != ZIP_OK) {
        return setError(error, "cannot add directory " + name + ": " + zipErrorText(rc));
    }
    rc = zipCloseFileInZip(static_cast<zipFile>(m_zip));
    if (rc != ZIP_OK) {
        return setError(error, "cannot finish directory " + name + ": " + zipErrorText(rc));
    }
    ++m_entries;
    return true;
}

bool ZipWriter::close(std::string *error) {
    if (m_zip == nullptr) {
        return true;
    }
    const int rc = zipClose(static_cast<zipFile>(m_zip), nullptr);
    m_zip = nullptr;
    if (rc != ZIP_OK) {
        return setError(error, "cannot write central directory: " + zipErrorText(rc));
    }
    return true;
}

// ---------------------------------------------------------------------------
// ZipReader
// ---------------------------------------------------------------------------

ZipReader::~ZipReader() { abandon(); }

void ZipReader::abandon() {
    if (m_unz != nullptr) {
        unzClose(static_cast<unzFile>(m_unz));
        m_unz = nullptr;
    }
    m_entries.clear();
}

bool ZipReader::open(const fs::path &path, std::string *error) {
    abandon();

    zlib_filefunc64_def funcs;
    fillWideFileFunc(&funcs);
    const std::wstring widePath = path.wstring();
    m_unz = unzOpen2_64(widePath.c_str(), &funcs);
    if (m_unz == nullptr) {
        return setError(error, "cannot open " + path.string() + " as a zip archive");
    }
    return readEntries(error);
}

bool ZipReader::readEntries(std::string *error) {
    m_entries.clear();

    unz_global_info64 global{};
    const int rc = unzGetGlobalInfo64(static_cast<unzFile>(m_unz), &global);
    if (rc != UNZ_OK) {
        return setError(error, "cannot read zip directory: " + unzErrorText(rc));
    }
    m_entries.reserve(static_cast<std::size_t>(global.number_entry));

    int step = unzGoToFirstFile(static_cast<unzFile>(m_unz));
    while (step == UNZ_OK) {
        unz_file_info64 info{};
        char nameBuffer[256] = {0};
        step = unzGetCurrentFileInfo64(static_cast<unzFile>(m_unz), &info, nameBuffer,
                                       sizeof(nameBuffer), nullptr, 0, nullptr, 0);
        if (step != UNZ_OK) {
            return setError(error, "cannot read zip entry: " + unzErrorText(step));
        }
        if (info.size_filename >= sizeof(nameBuffer)) {
            return setError(error, "zip entry name is too long");
        }

        ZipEntry entry;
        entry.name = normalizeEntryName(nameBuffer);
        entry.flags = static_cast<std::uint16_t>(info.flag);
        entry.method = static_cast<std::uint16_t>(info.compression_method);
        entry.crc = static_cast<std::uint32_t>(info.crc);
        entry.compressedSize = static_cast<std::uint64_t>(info.compressed_size);
        entry.uncompressedSize = static_cast<std::uint64_t>(info.uncompressed_size);
        if (!isSafeRelativePath(entry.name)) {
            return setError(error, "refusing unsafe entry name: " + entry.name);
        }
        m_entries.push_back(std::move(entry));

        step = unzGoToNextFile(static_cast<unzFile>(m_unz));
    }
    if (step != UNZ_END_OF_LIST_OF_FILE) {
        return setError(error, "cannot walk zip directory: " + unzErrorText(step));
    }
    return true;
}

bool ZipReader::extractAll(const fs::path &targetDir, std::string *error) {
    if (m_unz == nullptr) {
        return setError(error, "archive is not open");
    }

    std::error_code ec;
    fs::create_directories(targetDir, ec);
    if (ec && !fs::is_directory(targetDir)) {
        return setError(error, "cannot create " + targetDir.string() + ": " + ec.message());
    }

    int step = unzGoToFirstFile(static_cast<unzFile>(m_unz));
    while (step == UNZ_OK) {
        unz_file_info64 info{};
        char nameBuffer[256] = {0};
        step = unzGetCurrentFileInfo64(static_cast<unzFile>(m_unz), &info, nameBuffer,
                                       sizeof(nameBuffer), nullptr, 0, nullptr, 0);
        if (step != UNZ_OK) {
            return setError(error, "cannot read zip entry: " + unzErrorText(step));
        }

        ZipEntry entry;
        entry.name = normalizeEntryName(nameBuffer);
        entry.method = static_cast<std::uint16_t>(info.compression_method);
        entry.uncompressedSize = static_cast<std::uint64_t>(info.uncompressed_size);
        if (!isSafeRelativePath(entry.name)) {
            return setError(error, "refusing unsafe entry name: " + entry.name);
        }

        if (!extractCurrent(targetDir, entry, error)) {
            return false;
        }

        step = unzGoToNextFile(static_cast<unzFile>(m_unz));
    }
    if (step != UNZ_END_OF_LIST_OF_FILE) {
        return setError(error, "cannot walk zip directory: " + unzErrorText(step));
    }
    return true;
}

bool ZipReader::extractCurrent(const fs::path &targetDir, const ZipEntry &entry,
                               std::string *error) {
    const fs::path target = targetDir / fs::path(utf8ToWide(entry.name));

    std::error_code ec;
    if (entry.isDirectory()) {
        fs::create_directories(target, ec);
        if (ec && !fs::is_directory(target)) {
            return setError(error, "cannot create " + entry.name + ": " + ec.message());
        }
        return true;
    }

    if (target.has_parent_path()) {
        fs::create_directories(target.parent_path(), ec);
        if (ec && !fs::is_directory(target.parent_path())) {
            return setError(error, "cannot create " + target.parent_path().string() + ": " +
                                       ec.message());
        }
    }

    int rc = unzOpenCurrentFile(static_cast<unzFile>(m_unz));
    if (rc != UNZ_OK) {
        return setError(error, "cannot open " + entry.name + ": " + unzErrorText(rc));
    }

    FILE *output = ::_wfopen(target.wstring().c_str(), L"wb");
    if (output == nullptr) {
        unzCloseCurrentFile(static_cast<unzFile>(m_unz));
        return setError(error, "cannot write " + target.string());
    }

    std::string chunk(kCopyChunk, '\0');
    std::uint64_t written = 0;
    bool ok = true;
    for (;;) {
        const int read = unzReadCurrentFile(static_cast<unzFile>(m_unz), chunk.data(),
                                            static_cast<unsigned>(chunk.size()));
        if (read < 0) {
            ok = setError(error, "cannot extract " + entry.name + ": " + unzErrorText(read));
            break;
        }
        if (read == 0) {
            break;
        }
        const std::size_t got = static_cast<std::size_t>(read);
        if (::fwrite(chunk.data(), 1, got, output) != got) {
            ok = setError(error, "cannot write " + target.string());
            break;
        }
        written += got;
    }
    ::fclose(output);

    // Unpacks the pending buffer and verifies the CRC recorded in the header.
    const int closeCode = unzCloseCurrentFile(static_cast<unzFile>(m_unz));
    if (ok && closeCode != UNZ_OK) {
        ok = setError(error, "cannot finish " + entry.name + ": " + unzErrorText(closeCode));
    }
    if (ok && written != entry.uncompressedSize) {
        ok = setError(error, "size mismatch for " + entry.name);
    }
    if (!ok) {
        fs::remove(target, ec);
    }
    return ok;
}

bool ZipReader::close(std::string *error) {
    if (m_unz == nullptr) {
        return true;
    }
    const int rc = unzClose(static_cast<unzFile>(m_unz));
    m_unz = nullptr;
    m_entries.clear();
    if (rc != UNZ_OK) {
        return setError(error, "cannot close zip archive: " + unzErrorText(rc));
    }
    return true;
}

} // namespace ufsx
