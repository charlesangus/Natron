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

#include <filesystem>
#include <system_error>

#include <sqlite3.h>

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
    file_size INTEGER NOT NULL DEFAULT 0,
    mtime INTEGER NOT NULL DEFAULT 0,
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
    if (sqlite3_prepare_v2(db, sql, -1, &_stmt, nullptr) != SQLITE_OK) {
        _error = sqlite3_errmsg(db);
        _stmt = nullptr;
    }
}

PhotoCatalog::Statement::~Statement()
{
    sqlite3_finalize(_stmt);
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

NATRON_NAMESPACE_EXIT
