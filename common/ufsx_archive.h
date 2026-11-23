#ifndef UFSX_ARCHIVE_H
#define UFSX_ARCHIVE_H

/**
 * Zip container access for uSFX.
 *
 * This layer talks straight to minizip's zip.c / unzip.c (vendored from
 * zlib 1.3.1's contrib/minizip into third_party/minizip).  QuaZip used to
 * wrap those two files through its own Qt-based ioapi implementation
 * (qioapi.cpp); that glue is gone, so the only thing this header adds is:
 *
 *   - a UTF-16 file path for zipOpen2_64 / unzOpen2_64, so archives whose
 *     own path contains non-ASCII characters open correctly (minizip's
 *     default ioapi.c uses fopen() and therefore the ANSI code page),
 *   - std::filesystem friendly entry points for the packer and the stub,
 *   - UTF-8 entry names with the general purpose flag 11 set, which is what
 *     every modern unzip honours.
 *
 * No Qt, no QuaZip, no zlib wrapper objects: plain C++17 calling the
 * minizip C API.
 */

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ufsx {

/** Sequential zip writer around minizip's zipOpenNewFileInZip4_64. */
class ZipWriter {
public:
    ZipWriter() = default;
    ZipWriter(const ZipWriter &) = delete;
    ZipWriter &operator=(const ZipWriter &) = delete;
    ~ZipWriter();

    /** Creates (or truncates) @p path.  Returns false and fills @p error. */
    bool open(const std::filesystem::path &path, std::string *error);

    /** Appends one regular file, stored deflated, under @p entryName. */
    bool addFile(std::string_view entryName, const std::filesystem::path &source,
                 std::string *error);

    /** Appends a directory entry (zero length, trailing slash). */
    bool addDirectory(std::string_view entryName, std::string *error);

    /** Writes the central directory and closes the archive. */
    bool close(std::string *error);

    std::uint64_t entryCount() const { return m_entries; }

private:
    void abandon();

    void *m_zip = nullptr; // zipFile
    std::uint64_t m_entries = 0;
};

/** One central directory record, as read back by ZipReader. */
struct ZipEntry {
    std::string name;         // UTF-8, '/' separated
    std::uint16_t flags = 0;
    std::uint16_t method = 0; // 0 = stored, 8 = deflated
    std::uint32_t crc = 0;
    std::uint64_t compressedSize = 0;
    std::uint64_t uncompressedSize = 0;

    bool isDirectory() const
    {
        return !name.empty() && (name.back() == '/' || name.back() == '\\');
    }
};

/** Random access reader around minizip's unzOpen2_64. */
class ZipReader {
public:
    ZipReader() = default;
    ZipReader(const ZipReader &) = delete;
    ZipReader &operator=(const ZipReader &) = delete;
    ~ZipReader();

    bool open(const std::filesystem::path &path, std::string *error);
    bool close(std::string *error);

    const std::vector<ZipEntry> &entries() const { return m_entries; }

    /**
     * Extracts every entry below @p targetDir.  Entry names that could escape
     * the directory (absolute paths, "..", drive letters) are rejected before
     * anything is written; every file's CRC is verified by minizip.
     */
    bool extractAll(const std::filesystem::path &targetDir, std::string *error);

private:
    bool readEntries(std::string *error);
    bool extractCurrent(const std::filesystem::path &targetDir, const ZipEntry &entry,
                        std::string *error);
    void abandon();

    void *m_unz = nullptr; // unzFile
    std::vector<ZipEntry> m_entries;
};

} // namespace ufsx

#endif // UFSX_ARCHIVE_H
