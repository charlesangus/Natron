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

#include "PhotoCatalog.h"

#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <set>
#include <system_error>
#include <utility>

#include <sys/stat.h>

#include <sqlite3.h>

#include "Engine/Photo/PhotoImport.h"
#include "Engine/Photo/PhotoMetadata.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kSchemaSql = R"sql(
CREATE TABLE meta (
    schema_version INTEGER NOT NULL
);

CREATE TABLE folders (
    id INTEGER PRIMARY KEY,
    path TEXT NOT NULL UNIQUE
);

CREATE TABLE images (
    id INTEGER PRIMARY KEY,
    folder_id INTEGER NOT NULL REFERENCES folders(id) ON DELETE CASCADE,
    filename TEXT NOT NULL,
    original_filename TEXT NOT NULL DEFAULT '',
    file_size INTEGER NOT NULL DEFAULT 0,
    mtime INTEGER NOT NULL DEFAULT 0,
    original_mtime INTEGER NOT NULL DEFAULT 0,
    capture_time TEXT NOT NULL DEFAULT '',
    make TEXT NOT NULL DEFAULT '',
    model TEXT NOT NULL DEFAULT '',
    lens TEXT NOT NULL DEFAULT '',
    iso INTEGER,
    aperture REAL,
    shutter REAL,
    focal REAL,
    width INTEGER NOT NULL DEFAULT 0,
    height INTEGER NOT NULL DEFAULT 0,
    orientation INTEGER,
    rating INTEGER NOT NULL DEFAULT 0,
    pick INTEGER NOT NULL DEFAULT 0,
    label INTEGER NOT NULL DEFAULT 0,
    title TEXT NOT NULL DEFAULT '',
    caption TEXT NOT NULL DEFAULT '',
    missing INTEGER NOT NULL DEFAULT 0,
    sidecar_mtime_read INTEGER NOT NULL DEFAULT 0,
    sidecar_newer INTEGER NOT NULL DEFAULT 0,
    UNIQUE (folder_id, filename)
);
CREATE INDEX images_capture_time ON images(capture_time);
CREATE INDEX images_original ON images(original_filename, file_size);

CREATE TABLE keywords (
    id INTEGER PRIMARY KEY,
    parent_id INTEGER REFERENCES keywords(id) ON DELETE CASCADE,
    name TEXT NOT NULL
);
CREATE UNIQUE INDEX keywords_parent_name ON keywords(COALESCE(parent_id, 0), name);

CREATE TABLE image_keywords (
    image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
    keyword_id INTEGER NOT NULL REFERENCES keywords(id) ON DELETE CASCADE,
    PRIMARY KEY (image_id, keyword_id)
);
CREATE INDEX image_keywords_keyword ON image_keywords(keyword_id);

CREATE TABLE takes (
    id INTEGER PRIMARY KEY,
    image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
    name TEXT NOT NULL,
    latest_version INTEGER NOT NULL DEFAULT 0,
    rating INTEGER NOT NULL DEFAULT 0,
    pick INTEGER NOT NULL DEFAULT 0,
    label INTEGER NOT NULL DEFAULT 0,
    UNIQUE (image_id, name)
);

CREATE TABLE collections (
    id INTEGER PRIMARY KEY,
    parent_id INTEGER REFERENCES collections(id) ON DELETE CASCADE,
    name TEXT NOT NULL,
    smart_query TEXT
);
CREATE UNIQUE INDEX collections_parent_name ON collections(COALESCE(parent_id, 0), name);

CREATE TABLE collection_images (
    collection_id INTEGER NOT NULL REFERENCES collections(id) ON DELETE CASCADE,
    image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
    PRIMARY KEY (collection_id, image_id)
);
CREATE INDEX collection_images_image ON collection_images(image_id);

-- take_id 0 is the image itself; it is not a foreign key because of that, and a take's
-- thumbnails are removed with the take by the code that deletes it.
CREATE TABLE thumbnails (
    image_id INTEGER NOT NULL REFERENCES images(id) ON DELETE CASCADE,
    take_id INTEGER NOT NULL DEFAULT 0,
    long_edge INTEGER NOT NULL,
    source_key TEXT NOT NULL DEFAULT '',
    data BLOB NOT NULL,
    PRIMARY KEY (image_id, take_id, long_edge)
);
)sql";

bool
isBusy(int rc)
{
    const int primary = rc & 0xff;
    return primary == SQLITE_BUSY || primary == SQLITE_LOCKED;
}

std::string
busyMessage(const std::string& path)
{
    return "Photo catalog in use: " + path + " is open in another window or process";
}

} // namespace

PhotoCatalog::Statement::Statement(sqlite3* db, const char* sql)
    : _db(db)
    , _stmt(nullptr)
{
    if (!db) {
        _error = "Photo catalog is not open";
        return;
    }
    if (sqlite3_prepare_v2(db, sql, -1, &_stmt, nullptr) != SQLITE_OK) {
        _error = sqlite3_errmsg(db);
        _stmt = nullptr;
    }
}

PhotoCatalog::Statement::~Statement()
{
    sqlite3_finalize(_stmt);
}

void
PhotoCatalog::Statement::reset()
{
    if (_stmt) {
        sqlite3_reset(_stmt);
        sqlite3_clear_bindings(_stmt);
    }
    _error.clear();
}

bool
PhotoCatalog::Statement::bindNull(int index)
{
    return _stmt && sqlite3_bind_null(_stmt, index) == SQLITE_OK;
}

bool
PhotoCatalog::Statement::bindInt(int index, std::int64_t value)
{
    return _stmt && sqlite3_bind_int64(_stmt, index, value) == SQLITE_OK;
}

bool
PhotoCatalog::Statement::bindDouble(int index, double value)
{
    return _stmt && sqlite3_bind_double(_stmt, index, value) == SQLITE_OK;
}

bool
PhotoCatalog::Statement::bindText(int index, const std::string& value)
{
    return _stmt && sqlite3_bind_text(_stmt, index, value.data(), static_cast<int>(value.size()), SQLITE_TRANSIENT) == SQLITE_OK;
}

bool
PhotoCatalog::Statement::bindBlob(int index, const void* data, int size)
{
    return _stmt && sqlite3_bind_blob(_stmt, index, data, size, SQLITE_TRANSIENT) == SQLITE_OK;
}

bool
PhotoCatalog::Statement::step()
{
    if (!_stmt) {
        return false;
    }
    const int rc = sqlite3_step(_stmt);
    if (rc == SQLITE_ROW) {
        return true;
    }
    if (rc != SQLITE_DONE) {
        _error = sqlite3_errmsg(_db);
    }
    return false;
}

std::int64_t
PhotoCatalog::Statement::columnInt(int index) const
{
    return sqlite3_column_int64(_stmt, index);
}

double
PhotoCatalog::Statement::columnDouble(int index) const
{
    return sqlite3_column_double(_stmt, index);
}

std::string
PhotoCatalog::Statement::columnText(int index) const
{
    const unsigned char* text = sqlite3_column_text(_stmt, index);
    if (!text) {
        return std::string();
    }
    return std::string(reinterpret_cast<const char*>(text), static_cast<size_t>(sqlite3_column_bytes(_stmt, index)));
}

bool
PhotoCatalog::Statement::columnIsNull(int index) const
{
    return sqlite3_column_type(_stmt, index) == SQLITE_NULL;
}

const char*
PhotoCatalog::extension()
{
    return ".ntcat";
}

PhotoCatalog::PhotoCatalog() = default;

PhotoCatalog::~PhotoCatalog()
{
    close();
}

std::string
PhotoCatalog::lastError(const char* what) const
{
    std::string message = what;
    if (_db) {
        message += ": ";
        message += sqlite3_errmsg(_db);
    }
    return message;
}

std::string
PhotoCatalog::exec(const char* sql)
{
    char* errmsg = nullptr;
    const int rc = sqlite3_exec(_db, sql, nullptr, nullptr, &errmsg);
    if (rc == SQLITE_OK) {
        return std::string();
    }
    std::string message = errmsg ? errmsg : "unknown error";
    sqlite3_free(errmsg);
    return message;
}

// Exclusive locking mode keeps SQLite's file lock for the connection's whole life, and WAL alone
// would still admit a second reader. Taking the lock in a throwaway BEGIN EXCLUSIVE (before the
// switch to WAL, so a fresh file works too) makes a second opener fail at once, in this process
// or another, with no lock file to go stale after a crash.
std::string
PhotoCatalog::connect(const std::string& path, bool createFile)
{
    close();

    std::error_code ec;
    const bool exists = std::filesystem::exists(std::filesystem::path(path), ec);
    if (createFile && exists) {
        return "Cannot create photo catalog: " + path + " already exists";
    }
    if (!createFile && !exists) {
        return "Photo catalog not found: " + path;
    }

    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX;
    if (createFile) {
        flags |= SQLITE_OPEN_CREATE;
    }
    const int openRc = sqlite3_open_v2(path.c_str(), &_db, flags, nullptr);
    if (openRc != SQLITE_OK) {
        std::string message = "Cannot open photo catalog " + path + ": " + (_db ? sqlite3_errmsg(_db) : sqlite3_errstr(openRc));
        sqlite3_close(_db);
        _db = nullptr;
        return message;
    }
    _path = path;
    sqlite3_busy_timeout(_db, 0);

    std::string failure;
    int rc = sqlite3_exec(_db, "PRAGMA locking_mode=EXCLUSIVE", nullptr, nullptr, nullptr);
    if (rc == SQLITE_OK) {
        rc = sqlite3_exec(_db, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr);
    }
    if (rc == SQLITE_OK) {
        rc = sqlite3_exec(_db, "COMMIT", nullptr, nullptr, nullptr);
    }
    if (rc != SQLITE_OK) {
        failure = isBusy(rc) ? busyMessage(path) : "Not a photo catalog: " + path + " (" + sqlite3_errmsg(_db) + ")";
    }

    if (failure.empty()) {
        Statement journal(_db, "PRAGMA journal_mode=WAL");
        if (!journal.step() || journal.columnText(0) != "wal") {
            failure = "Cannot enable WAL on photo catalog " + path;
        }
    }
    if (failure.empty()) {
        failure = exec("PRAGMA foreign_keys=ON; PRAGMA synchronous=NORMAL");
    }
    if (!failure.empty()) {
        close();
        if (createFile) {
            std::filesystem::remove(std::filesystem::path(path), ec);
        }
        return failure;
    }
    return std::string();
}

std::string
PhotoCatalog::createSchema()
{
    std::string error = exec("BEGIN");
    if (error.empty()) {
        error = exec(kSchemaSql);
    }
    if (error.empty()) {
        Statement insert(_db, "INSERT INTO meta (schema_version) VALUES (?)");
        insert.bindInt(1, kSchemaVersion);
        insert.step();
        error = insert.error();
    }
    if (error.empty()) {
        error = exec("COMMIT");
    } else {
        exec("ROLLBACK");
    }
    return error;
}

std::string
PhotoCatalog::checkSchemaVersion()
{
    Statement query(_db, "SELECT schema_version FROM meta");
    if (!query.ok()) {
        return "Not a photo catalog: " + _path;
    }
    if (!query.step()) {
        return query.error().empty() ? "Not a photo catalog: " + _path : lastError("Cannot read photo catalog");
    }
    const std::int64_t version = query.columnInt(0);
    if (version != kSchemaVersion) {
        return "Photo catalog " + _path + " has schema version " + std::to_string(version)
            + "; this version of the application needs " + std::to_string(kSchemaVersion)
            + ", and catalogs are not converted";
    }
    return std::string();
}

std::string
PhotoCatalog::create(const std::string& path)
{
    std::string error = connect(path, true);
    if (!error.empty()) {
        return error;
    }
    error = createSchema();
    if (!error.empty()) {
        error = "Cannot create photo catalog schema: " + error;
        close();
        std::error_code ec;
        std::filesystem::remove(std::filesystem::path(path), ec);
    }
    return error;
}

std::string
PhotoCatalog::open(const std::string& path)
{
    std::string error = connect(path, false);
    if (!error.empty()) {
        return error;
    }
    error = checkSchemaVersion();
    if (!error.empty()) {
        close();
    }
    return error;
}

void
PhotoCatalog::close()
{
    if (_db) {
        sqlite3_close(_db);
        _db = nullptr;
    }
    _path.clear();
}

std::int64_t
PhotoCatalog::modificationTime(const std::string& path)
{
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) {
        return 0;
    }
    return static_cast<std::int64_t>(st.st_mtim.tv_sec) * 1000000000LL + static_cast<std::int64_t>(st.st_mtim.tv_nsec);
}

struct PhotoCatalog::ImageWriter::Private {
    explicit Private(PhotoCatalog& catalog)
        : db(catalog._db)
        , selectFolder(db, "SELECT id FROM folders WHERE path = ?")
        , insertFolder(db, "INSERT INTO folders (path) VALUES (?)")
        , selectImage(db, "SELECT 1 FROM images WHERE folder_id = ? AND filename = ?")
        , selectDuplicate(db,
                          "SELECT 1 FROM images WHERE original_filename = ? AND file_size = ? AND capture_time = ?"
                          " AND (capture_time <> '' OR original_mtime = ?) LIMIT 1")
        , insertImage(db,
                      "INSERT INTO images (folder_id, filename, file_size, mtime, capture_time, make, model, lens,"
                      " iso, aperture, shutter, focal, width, height, orientation, rating, pick, label, title, caption,"
                      " sidecar_mtime_read, original_filename, original_mtime)"
                      " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"
                      " ON CONFLICT (folder_id, filename) DO NOTHING")
        , selectKeyword(db, "SELECT id FROM keywords WHERE COALESCE(parent_id, 0) = ? AND name = ?")
        , insertKeyword(db, "INSERT INTO keywords (parent_id, name) VALUES (?, ?)")
        , linkKeyword(db, "INSERT OR IGNORE INTO image_keywords (image_id, keyword_id) VALUES (?, ?)")
    {
        if (!db) {
            error = "Photo catalog is not open";
            return;
        }
        for (const Statement* s : { &selectFolder, &insertFolder, &selectImage, &selectDuplicate, &insertImage, &selectKeyword, &insertKeyword, &linkKeyword }) {
            if (!s->ok()) {
                error = "Cannot prepare photo catalog statement: " + s->error();
                return;
            }
        }
    }

    std::string exec(const char* sql)
    {
        if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK) {
            return std::string();
        }
        return sqlite3_errmsg(db);
    }

    /// *id is 0 when the folder is absent and create is false.
    std::string folderId(const std::string& folder, bool create, std::int64_t* id)
    {
        const auto cached = folderIds.find(folder);
        if (cached != folderIds.end()) {
            *id = cached->second;
            return std::string();
        }
        *id = 0;
        selectFolder.reset();
        selectFolder.bindText(1, folder);
        if (selectFolder.step()) {
            *id = selectFolder.columnInt(0);
        } else if (!selectFolder.error().empty()) {
            return "Cannot look up folder " + folder + ": " + selectFolder.error();
        } else if (create) {
            insertFolder.reset();
            insertFolder.bindText(1, folder);
            insertFolder.step();
            if (!insertFolder.error().empty()) {
                return "Cannot add folder " + folder + ": " + insertFolder.error();
            }
            *id = sqlite3_last_insert_rowid(db);
        }
        if (*id != 0) {
            folderIds[folder] = *id;
        }
        return std::string();
    }

    std::string keywordId(std::int64_t parent, const std::string& name, std::int64_t* id)
    {
        const std::pair<std::int64_t, std::string> key(parent, name);
        const auto cached = keywordIds.find(key);
        if (cached != keywordIds.end()) {
            *id = cached->second;
            return std::string();
        }
        selectKeyword.reset();
        selectKeyword.bindInt(1, parent);
        selectKeyword.bindText(2, name);
        if (selectKeyword.step()) {
            *id = selectKeyword.columnInt(0);
        } else if (!selectKeyword.error().empty()) {
            return "Cannot look up keyword " + name + ": " + selectKeyword.error();
        } else {
            insertKeyword.reset();
            if (parent == 0) {
                insertKeyword.bindNull(1);
            } else {
                insertKeyword.bindInt(1, parent);
            }
            insertKeyword.bindText(2, name);
            insertKeyword.step();
            if (!insertKeyword.error().empty()) {
                return "Cannot add keyword " + name + ": " + insertKeyword.error();
            }
            *id = sqlite3_last_insert_rowid(db);
        }
        keywordIds[key] = *id;
        return std::string();
    }

    std::string link(std::int64_t imageId, std::int64_t keyword)
    {
        linkKeyword.reset();
        linkKeyword.bindInt(1, imageId);
        linkKeyword.bindInt(2, keyword);
        linkKeyword.step();
        return linkKeyword.error();
    }

    // A flat keyword that names a level of one of the image's hierarchical keywords is that
    // level, not a separate top-level keyword; writers list every level in dc:subject.
    std::string linkKeywords(std::int64_t imageId, const PhotoUserFields& user)
    {
        std::set<std::string> levels;
        for (const std::string& path : user.hierarchicalKeywords) {
            std::int64_t parent = 0;
            size_t pos = 0;
            while (pos <= path.size()) {
                size_t end = path.find('|', pos);
                if (end == std::string::npos) {
                    end = path.size();
                }
                const std::string name = path.substr(pos, end - pos);
                pos = end + 1;
                if (name.empty()) {
                    continue;
                }
                std::int64_t id = 0;
                std::string error = keywordId(parent, name, &id);
                if (!error.empty()) {
                    return error;
                }
                levels.insert(name);
                parent = id;
            }
            if (parent != 0) {
                const std::string error = link(imageId, parent);
                if (!error.empty()) {
                    return error;
                }
            }
        }
        for (const std::string& name : user.keywords) {
            if (name.empty() || levels.count(name)) {
                continue;
            }
            std::int64_t id = 0;
            std::string error = keywordId(0, name, &id);
            if (error.empty()) {
                error = link(imageId, id);
            }
            if (!error.empty()) {
                return error;
            }
        }
        return std::string();
    }

    sqlite3* db;
    Statement selectFolder;
    Statement insertFolder;
    Statement selectImage;
    Statement selectDuplicate;
    Statement insertImage;
    Statement selectKeyword;
    Statement insertKeyword;
    Statement linkKeyword;
    std::map<std::string, std::int64_t> folderIds;
    std::map<std::pair<std::int64_t, std::string>, std::int64_t> keywordIds;
    bool inTransaction = false;
    std::string error;
};

PhotoCatalog::ImageWriter::ImageWriter(PhotoCatalog& catalog)
    : _imp(new Private(catalog))
{
}

PhotoCatalog::ImageWriter::~ImageWriter()
{
    rollback();
}

const std::string&
PhotoCatalog::ImageWriter::error() const
{
    return _imp->error;
}

bool
PhotoCatalog::ImageWriter::inTransaction() const
{
    return _imp->inTransaction;
}

std::string
PhotoCatalog::ImageWriter::begin()
{
    if (!_imp->error.empty()) {
        return _imp->error;
    }
    if (_imp->inTransaction) {
        return std::string();
    }
    const std::string error = _imp->exec("BEGIN");
    if (!error.empty()) {
        return "Cannot start photo catalog transaction: " + error;
    }
    _imp->inTransaction = true;
    return std::string();
}

std::string
PhotoCatalog::ImageWriter::commit()
{
    if (!_imp->inTransaction) {
        return std::string();
    }
    const std::string error = _imp->exec("COMMIT");
    if (!error.empty()) {
        rollback();
        return "Cannot commit photo catalog transaction: " + error;
    }
    _imp->inTransaction = false;
    return std::string();
}

void
PhotoCatalog::ImageWriter::rollback()
{
    if (!_imp->inTransaction) {
        return;
    }
    _imp->exec("ROLLBACK");
    _imp->inTransaction = false;
    // Rows added in the rolled-back transaction are gone, so their cached ids are stale.
    _imp->folderIds.clear();
    _imp->keywordIds.clear();
}

std::string
PhotoCatalog::ImageWriter::contains(const std::string& folder, const std::string& filename, bool* present)
{
    *present = false;
    if (!_imp->error.empty()) {
        return _imp->error;
    }
    std::int64_t folderId = 0;
    std::string error = _imp->folderId(folder, false, &folderId);
    if (!error.empty() || folderId == 0) {
        return error;
    }
    Statement& select = _imp->selectImage;
    select.reset();
    select.bindInt(1, folderId);
    select.bindText(2, filename);
    *present = select.step();
    if (!select.error().empty()) {
        return "Cannot look up image " + filename + ": " + select.error();
    }
    return std::string();
}

std::string
PhotoCatalog::ImageWriter::containsDuplicate(const std::string& originalFilename, std::int64_t fileSize, const std::string& captureTime,
                                             std::int64_t originalMtime, bool* present)
{
    *present = false;
    if (!_imp->error.empty()) {
        return _imp->error;
    }
    Statement& select = _imp->selectDuplicate;
    select.reset();
    select.bindText(1, originalFilename);
    select.bindInt(2, fileSize);
    select.bindText(3, captureTime);
    select.bindInt(4, originalMtime);
    *present = select.step();
    if (!select.error().empty()) {
        return "Cannot look up duplicates of " + originalFilename + ": " + select.error();
    }
    return std::string();
}

std::string
PhotoCatalog::ImageWriter::insert(const ImageRecord& record, bool* inserted)
{
    *inserted = false;
    if (!_imp->error.empty()) {
        return _imp->error;
    }
    std::int64_t folderId = 0;
    std::string error = _imp->folderId(record.folder, true, &folderId);
    if (!error.empty()) {
        return error;
    }

    Statement& s = _imp->insertImage;
    s.reset();
    s.bindInt(1, folderId);
    s.bindText(2, record.filename);
    s.bindInt(3, record.fileSize);
    s.bindInt(4, record.mtime);
    s.bindInt(21, record.sidecarMtimeRead);
    s.bindText(22, record.originalFilename.empty() ? record.filename : record.originalFilename);
    s.bindInt(23, record.originalMtime ? record.originalMtime : record.mtime);
    const PhotoMetadata* m = record.metadata;
    if (m) {
        s.bindText(5, m->captureTime);
        s.bindText(6, m->make);
        s.bindText(7, m->model);
        s.bindText(8, m->lens);
        if (m->iso) {
            s.bindInt(9, *m->iso);
        }
        if (m->aperture) {
            s.bindDouble(10, *m->aperture);
        }
        if (m->shutterSeconds) {
            s.bindDouble(11, *m->shutterSeconds);
        }
        if (m->focalLengthMm) {
            s.bindDouble(12, *m->focalLengthMm);
        }
        s.bindInt(13, m->pixelWidth);
        s.bindInt(14, m->pixelHeight);
        if (m->orientation) {
            s.bindInt(15, *m->orientation);
        }
        s.bindInt(16, m->user.rating.value_or(0));
        s.bindInt(17, m->user.rejected ? -1 : (m->user.picked ? 1 : 0));
        s.bindInt(18, static_cast<int>(m->user.colorLabel));
        s.bindText(19, m->user.title);
        s.bindText(20, m->user.caption);
    } else {
        for (int i : { 5, 6, 7, 8, 19, 20 }) {
            s.bindText(i, std::string());
        }
        for (int i : { 13, 14, 16, 17, 18 }) {
            s.bindInt(i, 0);
        }
    }
    s.step();
    if (!s.error().empty()) {
        return "Cannot add image " + record.filename + ": " + s.error();
    }
    if (sqlite3_changes(_imp->db) == 0) {
        return std::string();
    }
    *inserted = true;
    if (m) {
        error = _imp->linkKeywords(sqlite3_last_insert_rowid(_imp->db), m->user);
        if (!error.empty()) {
            return "Cannot add keywords of " + record.filename + ": " + error;
        }
    }
    return std::string();
}

namespace {

std::string
trimTrailingSlash(std::string path)
{
    while (path.size() > 1 && path.back() == '/') {
        path.pop_back();
    }
    return path;
}

/// A folder is in scope of root when it is root or below it.
const char* const kInScope = "f.path = ?1 OR substr(f.path, 1, ?2) = ?3";

struct Scope {
    explicit Scope(const std::string& root)
        : path(trimTrailingSlash(root))
        , prefix(path == "/" ? path : path + "/")
    {
    }
    template <class S>
    void bind(S& s) const
    {
        s.bindText(1, path);
        s.bindInt(2, static_cast<std::int64_t>(prefix.size()));
        s.bindText(3, prefix);
    }
    std::string path;
    std::string prefix;
};

struct Transaction {
    explicit Transaction(sqlite3* d)
        : db(d)
    {
    }
    std::string begin()
    {
        char* msg = nullptr;
        if (sqlite3_exec(db, "BEGIN", nullptr, nullptr, &msg) != SQLITE_OK) {
            std::string e = msg ? msg : "unknown error";
            sqlite3_free(msg);
            return "Cannot start photo catalog transaction: " + e;
        }
        open = true;
        return std::string();
    }
    std::string commit()
    {
        if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
            return "Cannot commit photo catalog transaction: " + std::string(sqlite3_errmsg(db));
        }
        open = false;
        return std::string();
    }
    ~Transaction()
    {
        if (open) {
            sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }
    sqlite3* db;
    bool open = false;
};

struct ImageRow {
    std::int64_t id = 0;
    std::string folder;
    std::string filename;
    bool missing = false;
    std::int64_t sidecarRead = 0;
    bool sidecarNewer = false;
};

std::string
joinPath(const std::string& folder, const std::string& filename)
{
    return (std::filesystem::path(folder) / filename).string();
}

} // namespace

std::string
PhotoCatalog::rescan(const std::vector<std::string>& folders, RescanResult* result)
{
    RescanResult local;
    RescanResult& out = result ? *result : local;
    out = RescanResult();
    if (!_db) {
        return "The photo catalog is not open";
    }

    std::map<std::int64_t, ImageRow> rows;
    std::set<std::pair<std::string, std::string>> known;
    std::set<std::pair<std::string, std::string>> onDisk;
    {
        Statement select(_db, (std::string("SELECT i.id, f.path, i.filename, i.missing, i.sidecar_mtime_read, i.sidecar_newer "
                                           "FROM images i JOIN folders f ON f.id = i.folder_id WHERE ")
                               + kInScope)
                                  .c_str());
        if (!select.ok()) {
            return "Cannot scan the photo catalog: " + select.error();
        }
        for (const std::string& folder : folders) {
            const Scope scope(folder);
            select.reset();
            scope.bind(select);
            while (select.step()) {
                ImageRow row;
                row.id = select.columnInt(0);
                row.folder = select.columnText(1);
                row.filename = select.columnText(2);
                row.missing = select.columnInt(3) != 0;
                row.sidecarRead = select.columnInt(4);
                row.sidecarNewer = select.columnInt(5) != 0;
                known.insert(std::make_pair(row.folder, row.filename));
                rows[row.id] = std::move(row);
            }
            if (!select.error().empty()) {
                return "Cannot scan the photo catalog: " + select.error();
            }

            std::vector<std::pair<std::string, std::string>> files;
            const std::string error = PhotoImport::listImageFiles(scope.path, true, &files);
            if (!error.empty()) {
                out.problems.push_back(error);
            }
            onDisk.insert(files.begin(), files.end());
        }
    }

    {
        Statement setMissing(_db, "UPDATE images SET missing = ?1 WHERE id = ?2");
        Statement setNewer(_db, "UPDATE images SET sidecar_newer = 1 WHERE id = ?1");
        if (!setMissing.ok() || !setNewer.ok()) {
            return "Cannot scan the photo catalog: " + (setMissing.ok() ? setNewer.error() : setMissing.error());
        }
        Transaction tx(_db);
        std::string error = tx.begin();
        if (!error.empty()) {
            return error;
        }
        for (const auto& entry : rows) {
            const ImageRow& row = entry.second;
            const std::string path = joinPath(row.folder, row.filename);
            // The listing skips hidden entries and unsupported extensions, so only a failed stat proves the file is gone.
            struct stat st;
            const bool present = onDisk.count(std::make_pair(row.folder, row.filename)) || ::stat(path.c_str(), &st) == 0;
            if (present == row.missing) {
                setMissing.reset();
                setMissing.bindInt(1, present ? 0 : 1);
                setMissing.bindInt(2, row.id);
                setMissing.step();
                if (!setMissing.error().empty()) {
                    return "Cannot update " + path + ": " + setMissing.error();
                }
                ++(present ? out.restored : out.markedMissing);
            }
            if (present && !row.sidecarNewer) {
                const std::int64_t sidecar = modificationTime(PhotoMetadata::sidecarPath(path));
                if (sidecar > row.sidecarRead) {
                    setNewer.reset();
                    setNewer.bindInt(1, row.id);
                    setNewer.step();
                    if (!setNewer.error().empty()) {
                        return "Cannot update " + path + ": " + setNewer.error();
                    }
                    ++out.sidecarNewer;
                }
            }
        }
        error = tx.commit();
        if (!error.empty()) {
            return error;
        }
    }

    PhotoImportOptions options;
    options.recursive = false;
    for (const auto& file : onDisk) {
        if (!known.count(file)) {
            options.sources.push_back(joinPath(file.first, file.second));
        }
    }
    if (options.sources.empty()) {
        return std::string();
    }
    PhotoImport import(*this, options);
    const PhotoImportResult imported = import.run();
    out.added = imported.added;
    out.problems.insert(out.problems.end(), imported.problems.begin(), imported.problems.end());
    return imported.error;
}

std::string
PhotoCatalog::relocateFolder(const std::string& oldPath, const std::string& newPath)
{
    namespace fs = std::filesystem;
    if (!_db) {
        return "The photo catalog is not open";
    }
    const Scope from(oldPath);
    std::error_code ec;
    const fs::path canonicalNew = fs::canonical(fs::path(newPath), ec);
    if (ec || !fs::is_directory(canonicalNew, ec)) {
        return "Not a folder: " + newPath;
    }
    const Scope to(canonicalNew.string());
    if (to.path == from.path || to.path.compare(0, from.prefix.size(), from.prefix) == 0) {
        return "The new location " + to.path + " is the old folder or inside it";
    }

    struct Moved {
        std::int64_t id;
        std::string oldFolder;
        std::string newFolder;
    };
    std::vector<Moved> moved;
    {
        Statement select(_db, (std::string("SELECT f.id, f.path FROM folders f WHERE ") + kInScope).c_str());
        if (!select.ok()) {
            return "Cannot relocate: " + select.error();
        }
        from.bind(select);
        while (select.step()) {
            Moved m;
            m.id = select.columnInt(0);
            m.oldFolder = select.columnText(1);
            m.newFolder = to.path + m.oldFolder.substr(from.path.size());
            moved.push_back(std::move(m));
        }
        if (!select.error().empty()) {
            return "Cannot relocate: " + select.error();
        }
    }
    if (moved.empty()) {
        return "No catalog folder " + from.path;
    }

    Statement names(_db, "SELECT filename FROM images WHERE folder_id = ? ORDER BY filename");
    Statement taken(_db, "SELECT 1 FROM folders WHERE path = ?");
    if (!names.ok() || !taken.ok()) {
        return "Cannot relocate: " + (names.ok() ? taken.error() : names.error());
    }
    for (const Moved& m : moved) {
        taken.reset();
        taken.bindText(1, m.newFolder);
        const bool exists = taken.step();
        if (!taken.error().empty()) {
            return "Cannot relocate: " + taken.error();
        }
        if (exists) {
            return "The catalog already has a folder " + m.newFolder;
        }

        std::set<std::string> present;
        std::error_code lec;
        for (fs::directory_iterator it(fs::path(m.newFolder), lec), end; !lec && it != end; it.increment(lec)) {
            present.insert(it->path().filename().string());
        }
        names.reset();
        names.bindInt(1, m.id);
        while (names.step()) {
            const std::string name = names.columnText(0);
            if (!present.count(name)) {
                return "Cannot relocate: " + joinPath(m.newFolder, name) + " does not exist";
            }
        }
        if (!names.error().empty()) {
            return "Cannot relocate: " + names.error();
        }
    }

    Statement update(_db, "UPDATE folders SET path = ?1 WHERE id = ?2");
    Statement clear(_db, "UPDATE images SET missing = 0 WHERE folder_id = ?1 AND missing != 0");
    if (!update.ok() || !clear.ok()) {
        return "Cannot relocate: " + (update.ok() ? clear.error() : update.error());
    }
    Transaction tx(_db);
    std::string error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    for (const Moved& m : moved) {
        update.reset();
        update.bindText(1, m.newFolder);
        update.bindInt(2, m.id);
        update.step();
        if (!update.error().empty()) {
            return "Cannot relocate " + m.oldFolder + ": " + update.error();
        }
        clear.reset();
        clear.bindInt(1, m.id);
        clear.step();
        if (!clear.error().empty()) {
            return "Cannot relocate: " + clear.error();
        }
    }
    return tx.commit();
}

NATRON_NAMESPACE_EXIT
