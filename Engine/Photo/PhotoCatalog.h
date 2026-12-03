/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef Engine_Photo_PhotoCatalog_h
#define Engine_Photo_PhotoCatalog_h

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

NATRON_NAMESPACE_ENTER

struct PhotoMetadata;

/// The photo library: one SQLite file (".ntcat") holding folders, images, keywords, takes,
/// collections and thumbnails. At most one PhotoCatalog, in any process, has a given file open;
/// the lock is held until close(). Nothing here throws: failures come back as an error message,
/// empty on success.
class PhotoCatalog {
public:
    /// Bumped whenever the schema changes; a catalog with another version is refused, not migrated.
    static constexpr int kSchemaVersion = 1;

    /// Including the dot.
    static const char* extension();

    PhotoCatalog();
    ~PhotoCatalog();

    PhotoCatalog(const PhotoCatalog&) = delete;
    PhotoCatalog& operator=(const PhotoCatalog&) = delete;

    /// Creates a new catalog and leaves it open. Fails when the file already exists.
    std::string create(const std::string& path);

    /// Opens an existing catalog. Fails with "catalog in use" when another instance or process
    /// has it open, and with a version message when its schema_version is not kSchemaVersion.
    std::string open(const std::string& path);

    /// Releases the file and its lock. Safe on a closed catalog.
    void close();

    bool isOpen() const { return _db != nullptr; }
    const std::string& path() const { return _path; }

    /// Modification time of a file in nanoseconds since the Unix epoch, the unit of the mtime
    /// and sidecar_mtime_read columns; 0 when the file does not exist.
    static std::int64_t modificationTime(const std::string& path);

    /// One image row to add. pick is 1 for picked, -1 for rejected, 0 otherwise.
    struct ImageRecord {
        std::string folder; ///< absolute, canonical directory
        std::string filename;
        std::string originalFilename; ///< name the file had before a copy renamed it; empty means filename
        std::int64_t fileSize = 0;
        std::int64_t mtime = 0;
        std::int64_t originalMtime = 0; ///< mtime of the file that was imported; 0 means mtime
        std::int64_t sidecarMtimeRead = 0; ///< 0 when no sidecar was read
        const PhotoMetadata* metadata = nullptr; ///< null leaves every metadata column empty
    };

    /// Adds images in explicit transactions with prepared statements kept across rows, for bulk
    /// import. While one exists nothing else may use the catalog: a transaction spans calls, so
    /// any other write would land in it. Destroying it rolls back an open transaction.
    class ImageWriter {
    public:
        explicit ImageWriter(PhotoCatalog& catalog);
        ~ImageWriter();
        ImageWriter(const ImageWriter&) = delete;
        ImageWriter& operator=(const ImageWriter&) = delete;

        /// Why the statements could not be prepared; every other call fails while it is set.
        const std::string& error() const;

        std::string begin();
        std::string commit();
        void rollback();
        bool inTransaction() const;

        /// Whether the catalog already holds folder/filename.
        std::string contains(const std::string& folder, const std::string& filename, bool* present);

        /// Whether an image with this original name, size and capture time is already there; an
        /// empty captureTime matches only images with none and also requires originalMtime to match.
        std::string containsDuplicate(const std::string& originalFilename, std::int64_t fileSize, const std::string& captureTime,
                                      std::int64_t originalMtime, bool* present);

        /// Adds the image with its keywords, creating its folder and keyword rows as needed.
        /// *inserted is false, and nothing changes, when folder/filename is already there.
        std::string insert(const ImageRecord& record, bool* inserted);

    private:
        struct Private;
        std::unique_ptr<Private> _imp;
    };

    struct RescanResult {
        std::size_t added = 0; ///< new files, added as an import in place would
        std::size_t markedMissing = 0;
        std::size_t restored = 0; ///< missing images whose file is back
        std::size_t sidecarNewer = 0; ///< images newly flagged sidecar_newer
        std::vector<std::string> problems; ///< "path: message" for unlistable folders and unreadable files
    };

    /// Brings the catalog in line with the disk for each folder and every subfolder of it (catalog
    /// folder paths, as stored). New supported files are added; images whose file is gone get
    /// missing=1 (rows are never deleted) and lose it when the file returns; an image whose sidecar
    /// is newer than sidecar_mtime_read, or has appeared since none was read, gets sidecar_newer=1.
    /// Flag updates run in one transaction; new files are then added by an import in place, in
    /// its own transactions. Nothing else may use the catalog meanwhile.
    std::string rescan(const std::vector<std::string>& folders, RescanResult* result = nullptr);

    /// Re-points oldPath and its subfolders in the catalog to newPath, for a folder moved or
    /// renamed on disk, and clears missing on their images. Refused, changing nothing, unless
    /// every image row of every affected folder (missing or not) has a file of the same name in
    /// the matching folder under newPath: the error names the first absent file. Also refused when
    /// newPath is oldPath or inside it, or a catalog folder outside the moved set already has a
    /// target path. One transaction.
    std::string relocateFolder(const std::string& oldPath, const std::string& newPath);

private:
    /// A prepared statement that finalizes itself. The first failure is kept in error().
    class Statement {
    public:
        Statement(sqlite3* db, const char* sql);
        ~Statement();
        Statement(const Statement&) = delete;
        Statement& operator=(const Statement&) = delete;

        bool ok() const { return _stmt != nullptr; }
        const std::string& error() const { return _error; }

        /// Makes the statement runnable again with every parameter unbound and the error cleared.
        void reset();

        /// Parameter indices are 1-based. Each returns false on failure.
        bool bindNull(int index);
        bool bindInt(int index, std::int64_t value);
        bool bindDouble(int index, double value);
        bool bindText(int index, const std::string& value);
        bool bindBlob(int index, const void* data, int size);

        /// True when a row is available; false when done or failed (see error()).
        bool step();

        std::int64_t columnInt(int index) const;
        double columnDouble(int index) const;
        std::string columnText(int index) const;
        bool columnIsNull(int index) const;

    private:
        sqlite3* _db;
        sqlite3_stmt* _stmt;
        std::string _error;
    };

    /// Opens the file, takes the exclusive lock and applies the connection settings.
    std::string connect(const std::string& path, bool createFile);
    std::string createSchema();
    std::string checkSchemaVersion();
    std::string exec(const char* sql);
    std::string lastError(const char* what) const;

    sqlite3* _db = nullptr;
    std::string _path;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoCatalog_h
