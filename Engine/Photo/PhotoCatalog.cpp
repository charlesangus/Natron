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
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>

#include <sys/stat.h>

#include <sqlite3.h>

#include "Engine/Photo/PhotoImport.h"
#include "Engine/Photo/PhotoMetadata.h"
#include "Engine/Photo/PhotoTakes.h"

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
    latitude REAL,
    longitude REAL,
    altitude REAL,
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
CREATE INDEX images_rating ON images(rating);
CREATE INDEX images_pick ON images(pick);
CREATE INDEX images_label ON images(label);
CREATE INDEX images_lens ON images(lens);
CREATE INDEX images_missing ON images(missing) WHERE missing = 1;
CREATE INDEX images_sidecar_newer ON images(sidecar_newer) WHERE sidecar_newer = 1;

CREATE TABLE keywords (
    id INTEGER PRIMARY KEY,
    parent_id INTEGER REFERENCES keywords(id) ON DELETE CASCADE,
    name TEXT NOT NULL
);
CREATE UNIQUE INDEX keywords_parent_name ON keywords(COALESCE(parent_id, 0), name);
CREATE INDEX keywords_parent ON keywords(parent_id);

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
    latest_mtime INTEGER NOT NULL DEFAULT 0,
    rating INTEGER NOT NULL DEFAULT 0,
    pick INTEGER NOT NULL DEFAULT 0,
    label INTEGER NOT NULL DEFAULT 0,
    UNIQUE (image_id, name)
);

-- kind: 0 a set (holds collections), 1 a manual collection (holds collection_images rows),
-- 2 a smart collection (smart_query is its filter as JSON).
CREATE TABLE collections (
    id INTEGER PRIMARY KEY,
    parent_id INTEGER REFERENCES collections(id) ON DELETE CASCADE,
    name TEXT NOT NULL,
    kind INTEGER NOT NULL DEFAULT 1,
    smart_query TEXT
);
CREATE INDEX collections_parent ON collections(parent_id);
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

std::string
PhotoCatalog::Statement::columnBlob(int index) const
{
    const void* data = sqlite3_column_blob(_stmt, index);
    if (!data) {
        return std::string();
    }
    return std::string(static_cast<const char*>(data), static_cast<size_t>(sqlite3_column_bytes(_stmt, index)));
}

const char*
PhotoCatalog::extension()
{
    return ".ntcat";
}

const char* const kCatalogBusyText = "catalog busy: import in progress";

PhotoCatalog::PhotoCatalog() = default;

const char*
PhotoCatalog::busyError()
{
    return kCatalogBusyText;
}

namespace {

// The PreemptibleReads of the current thread; a thread reads at most one catalog this way.
thread_local PhotoCatalog::PreemptibleReads* t_preemptibleReads = nullptr;

// How long a preemptible read waits for a holder to let go before reporting the catalog busy:
// long enough for any GUI-thread call, far shorter than an import.
constexpr auto kPreemptibleWait = std::chrono::milliseconds(100);

// Virtual machine steps between checks for a pending interruption; sub-millisecond apart.
constexpr int kProgressSteps = 1000;

} // namespace

PhotoCatalog::PreemptibleReads::PreemptibleReads(PhotoCatalog& catalog, const std::atomic<bool>* cancel)
    : _catalog(catalog)
    , _cancel(cancel)
    , _previous(t_preemptibleReads)
{
    t_preemptibleReads = this;
}

PhotoCatalog::PreemptibleReads::~PreemptibleReads()
{
    t_preemptibleReads = _previous;
}

PhotoCatalog::ImportLease::ImportLease(PhotoCatalog& catalog)
    : _catalog(catalog)
    , _held(false)
{
    _held = catalog.acquireLease(&_preemptible);
}

PhotoCatalog::ImportLease::~ImportLease()
{
    release();
}

void
PhotoCatalog::ImportLease::release()
{
    if (_held) {
        _held = false;
        _catalog.releaseLease(_preemptible);
        _preemptible = false;
    }
}

bool
PhotoCatalog::acquireLease(bool* preemptible)
{
    *preemptible = false;
    PreemptibleReads* reads = t_preemptibleReads;
    if (reads && &reads->_catalog == this) {
        *preemptible = acquirePreemptible(*reads);
        return *preemptible;
    }
    return !_busy.exchange(true) || preemptHolder();
}

bool
PhotoCatalog::acquirePreemptible(PreemptibleReads& reads)
{
    std::unique_lock<std::mutex> lock(_leaseMutex);
    bool timed = false;
    std::chrono::steady_clock::time_point deadline;
    // A thread waiting to preempt goes first, or a worker issuing call after call could keep
    // taking the catalog back before the waiter wakes.
    while (_leaseWaiters > 0 || _busy.exchange(true)) {
        if ((reads._cancel && reads._cancel->load()) || _shuttingDown.load()) {
            reads._interrupted = true;
            return false;
        }
        // Another worker's reads are background work too, and the busy error is meant for an
        // import: wait them out, with only cancel and shutdown ending the wait.
        if (reads._waitsOutHolders || (_leaseWaiters == 0 && _preemptibleHeld.load())) {
            timed = false;
            _leaseReleased.wait(lock);
            continue;
        }
        if (!timed) {
            timed = true;
            deadline = std::chrono::steady_clock::now() + kPreemptibleWait;
        }
        if (_leaseReleased.wait_until(lock, deadline) == std::cv_status::timeout && (_leaseWaiters > 0 || _busy.load())) {
            return false;
        }
    }
    _preemptibleHeld = true;
    _preemptRequested = false;
    _readCancel = reads._cancel;
    _readInterrupted = false;
    if (_db) {
        sqlite3_progress_handler(_db, kProgressSteps, &PhotoCatalog::progressCallback, this);
    }
    return true;
}

std::string
PhotoCatalog::runQueuedWrite(const std::function<std::string()>& edit)
{
    for (;;) {
        PreemptibleReads writes(*this);
        writes._waitsOutHolders = true;
        const std::string error = edit();
        // A call that finished is never repeated, even when its last statement saw a preemption
        // request, so an edit that is not idempotent cannot land twice.
        if (error.empty() || !writes.interrupted() || _shuttingDown.load()) {
            return error;
        }
    }
}

void
PhotoCatalog::wakePreemptibleReads()
{
    {
        // Taken so a reader that has just checked its cancel flag is already waiting when notified.
        std::lock_guard<std::mutex> lock(_leaseMutex);
    }
    _leaseReleased.notify_all();
}

bool
PhotoCatalog::preemptHolder()
{
    std::unique_lock<std::mutex> lock(_leaseMutex);
    for (;;) {
        if (!_busy.exchange(true)) {
            return true;
        }
        if (!_preemptibleHeld.load()) {
            return false;
        }
        _preemptRequested = true;
        ++_leaseWaiters;
        _leaseReleased.wait(lock);
        --_leaseWaiters;
    }
}

void
PhotoCatalog::releaseLease(bool preemptible)
{
    {
        std::lock_guard<std::mutex> lock(_leaseMutex);
        if (preemptible) {
            if (_db) {
                sqlite3_progress_handler(_db, 0, nullptr, nullptr);
            }
            if (_readInterrupted && t_preemptibleReads) {
                t_preemptibleReads->_interrupted = true;
            }
            _readInterrupted = false;
            _readCancel = nullptr;
            _preemptRequested = false;
            _preemptibleHeld = false;
        }
        _busy = false;
    }
    _leaseReleased.notify_all();
}

int
PhotoCatalog::progressCallback(void* catalog)
{
    PhotoCatalog* self = static_cast<PhotoCatalog*>(catalog);
    if (self->_preemptRequested.load() || self->_shuttingDown.load() || (self->_readCancel && self->_readCancel->load())) {
        self->_readInterrupted = true;
        return 1;
    }
    return 0;
}

PhotoCatalog::~PhotoCatalog()
{
    _shuttingDown = true;
    wakePreemptibleReads();
    // A running import sees shuttingDown() and ends; the connection must outlive its worker.
    while (_busy.exchange(true)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    closeConnection();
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
    closeConnection();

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
        closeConnection();
        if (createFile) {
            std::filesystem::remove(std::filesystem::path(path), ec);
        }
        return failure;
    }
    _open = true;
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
        const std::string cameraIndex = "CREATE INDEX images_camera ON images(" + PhotoFilter::cameraNameSql(std::string()) + ")";
        error = exec(cameraIndex.c_str());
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
    Lease lease(*this);
    if (!lease.ok()) {
        return kCatalogBusyText;
    }
    std::string error = connect(path, true);
    if (!error.empty()) {
        return error;
    }
    error = createSchema();
    if (!error.empty()) {
        error = "Cannot create photo catalog schema: " + error;
        closeConnection();
        std::error_code ec;
        std::filesystem::remove(std::filesystem::path(path), ec);
    }
    return error;
}

std::string
PhotoCatalog::open(const std::string& path)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return kCatalogBusyText;
    }
    std::string error = connect(path, false);
    if (!error.empty()) {
        return error;
    }
    error = checkSchemaVersion();
    if (!error.empty()) {
        closeConnection();
    }
    return error;
}

std::string
PhotoCatalog::close()
{
    Lease lease(*this);
    if (!lease.ok()) {
        return kCatalogBusyText;
    }
    closeConnection();
    return std::string();
}

void
PhotoCatalog::closeConnection()
{
    _open = false;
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

struct PhotoCatalog::KeywordLinker {
    explicit KeywordLinker(sqlite3* d)
        : db(d)
        , selectKeyword(d, "SELECT id FROM keywords WHERE COALESCE(parent_id, 0) = ? AND name = ?")
        , insertKeyword(d, "INSERT INTO keywords (parent_id, name) VALUES (?, ?)")
        , linkKeyword(d, "INSERT OR IGNORE INTO image_keywords (image_id, keyword_id) VALUES (?, ?)")
    {
    }

    bool ok() const { return selectKeyword.ok() && insertKeyword.ok() && linkKeyword.ok(); }

    std::string error() const
    {
        for (const Statement* s : { &selectKeyword, &insertKeyword, &linkKeyword }) {
            if (!s->ok()) {
                return s->error();
            }
        }
        return std::string();
    }

    /// Rows added in a rolled-back transaction are gone, so their cached ids are stale.
    void clear() { keywordIds.clear(); }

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

    /// Walks "a|b|c" from the top level, creating missing levels when create is set; empty
    /// levels are skipped. *leaf is 0 when the path has no level or a level is absent. Every
    /// level name met is added to *levels when given.
    std::string resolvePath(const std::string& path, bool create, std::int64_t* leaf, std::set<std::string>* levels)
    {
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
            std::string error = create ? keywordId(parent, name, &id) : findKeyword(parent, name, &id);
            if (!error.empty()) {
                return error;
            }
            if (levels) {
                levels->insert(name);
            }
            if (id == 0) {
                parent = 0;
                break;
            }
            parent = id;
        }
        *leaf = parent;
        return std::string();
    }

    std::string findKeyword(std::int64_t parent, const std::string& name, std::int64_t* id)
    {
        *id = 0;
        selectKeyword.reset();
        selectKeyword.bindInt(1, parent);
        selectKeyword.bindText(2, name);
        if (selectKeyword.step()) {
            *id = selectKeyword.columnInt(0);
        } else if (!selectKeyword.error().empty()) {
            return "Cannot look up keyword " + name + ": " + selectKeyword.error();
        }
        return std::string();
    }

    std::string unlink(std::int64_t imageId, std::int64_t keyword)
    {
        Statement remove(db, "DELETE FROM image_keywords WHERE image_id = ? AND keyword_id = ?");
        remove.bindInt(1, imageId);
        remove.bindInt(2, keyword);
        remove.step();
        return remove.error();
    }

    // A flat keyword that names a level of one of the image's hierarchical keywords is that
    // level, not a separate top-level keyword; writers list every level in dc:subject.
    std::string linkKeywords(std::int64_t imageId, const PhotoUserFields& user)
    {
        std::set<std::string> levels;
        for (const std::string& path : user.hierarchicalKeywords) {
            std::int64_t leaf = 0;
            const std::string error = resolvePath(path, true, &leaf, &levels);
            if (!error.empty()) {
                return error;
            }
            if (leaf != 0) {
                const std::string linkError = link(imageId, leaf);
                if (!linkError.empty()) {
                    return linkError;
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
    Statement selectKeyword;
    Statement insertKeyword;
    Statement linkKeyword;
    std::map<std::pair<std::int64_t, std::string>, std::int64_t> keywordIds;
};

struct PhotoCatalog::ImageWriter::Private {
    Private(PhotoCatalog& catalog, bool leaseHeld)
        : lease(leaseHeld ? nullptr : new Lease(catalog))
        , leased(leaseHeld || lease->ok())
        , db(leased ? catalog._db : nullptr)
        , selectFolder(db, "SELECT id FROM folders WHERE path = ?")
        , insertFolder(db, "INSERT INTO folders (path) VALUES (?)")
        , selectImage(db, "SELECT 1 FROM images WHERE folder_id = ? AND filename = ?")
        , selectDuplicate(db,
                          "SELECT 1 FROM images WHERE original_filename = ? AND file_size = ? AND capture_time = ?"
                          " AND (capture_time <> '' OR original_mtime = ?) LIMIT 1")
        , insertImage(db,
                      "INSERT INTO images (folder_id, filename, file_size, mtime, capture_time, make, model, lens,"
                      " iso, aperture, shutter, focal, width, height, orientation, rating, pick, label, title, caption,"
                      " sidecar_mtime_read, original_filename, original_mtime, latitude, longitude, altitude)"
                      " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"
                      " ON CONFLICT (folder_id, filename) DO NOTHING")
        , keywords(db)
    {
        if (!leased) {
            error = kCatalogBusyText;
            return;
        }
        if (!db) {
            error = "Photo catalog is not open";
            return;
        }
        for (const Statement* s : { &selectFolder, &insertFolder, &selectImage, &selectDuplicate, &insertImage }) {
            if (!s->ok()) {
                error = "Cannot prepare photo catalog statement: " + s->error();
                return;
            }
        }
        if (!keywords.ok()) {
            error = "Cannot prepare photo catalog statement: " + keywords.error();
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

    std::unique_ptr<Lease> lease;
    bool leased;
    sqlite3* db;
    Statement selectFolder;
    Statement insertFolder;
    Statement selectImage;
    Statement selectDuplicate;
    Statement insertImage;
    KeywordLinker keywords;
    std::map<std::string, std::int64_t> folderIds;
    bool inTransaction = false;
    std::string error;
};

PhotoCatalog::ImageWriter::ImageWriter(PhotoCatalog& catalog, bool leaseHeld)
    : _imp(new Private(catalog, leaseHeld))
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
    _imp->keywords.clear();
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
        if (m->gps) {
            s.bindDouble(24, m->gps->latitude);
            s.bindDouble(25, m->gps->longitude);
            if (m->gps->altitude) {
                s.bindDouble(26, *m->gps->altitude);
            }
        }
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
        error = _imp->keywords.linkKeywords(sqlite3_last_insert_rowid(_imp->db), m->user);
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

struct RescanRow {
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

/// What syncTakes records as latest_mtime for a take whose highest version on disk is
/// latestVersion: the mtime of that version's file as found in the folder, 0 when the folder's
/// highest version is another one.
std::int64_t
latestTakeFileMtime(const std::string& folder, const std::string& filename, const std::string& takeName, int latestVersion)
{
    for (const TakeVersions& take : listTakes(joinPath(folder, filename))) {
        if (take.take == takeName && !take.versions.empty() && take.versions.back() == latestVersion) {
            return PhotoCatalog::modificationTime(joinPath(folder, take.latestFile));
        }
    }
    return 0;
}

} // namespace

std::string
PhotoCatalog::rescan(const std::vector<std::string>& folders, RescanResult* result)
{
    Lease lease(*this);
    if (!lease.ok()) {
        if (result) {
            *result = RescanResult();
        }
        return std::string(kCatalogBusyText);
    }
    return rescan(folders, result, lease);
}

std::string
PhotoCatalog::rescan(const std::vector<std::string>& folders, RescanResult* result, ImportLease& lease)
{
    RescanResult local;
    RescanResult& out = result ? *result : local;
    out = RescanResult();
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }

    std::map<std::int64_t, RescanRow> rows;
    std::set<std::pair<std::string, std::string>> known;
    std::set<std::pair<std::string, std::string>> onDisk;
    std::map<std::string, std::vector<std::string>> projectFilesByFolder;
    std::vector<std::string> listedRoots;
    std::set<std::string> listedFolders;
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
            // A root that cannot be examined proves nothing about its files, so it is skipped, not marked missing.
            struct stat rootStat;
            if (::stat(scope.path.c_str(), &rootStat) != 0 && errno != ENOENT && errno != ENOTDIR) {
                out.problems.push_back(scope.path + ": cannot check the folder: " + std::strerror(errno));
                continue;
            }
            select.reset();
            scope.bind(select);
            while (select.step()) {
                RescanRow row;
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
            std::vector<std::pair<std::string, std::string>> projectFiles;
            std::vector<std::string> unlisted;
            const std::string error = PhotoImport::listImageFiles(scope.path, true, &files, &projectFiles, &listedFolders, &unlisted);
            out.problems.insert(out.problems.end(), unlisted.begin(), unlisted.end());
            if (!error.empty()) {
                out.problems.push_back(error);
            } else {
                listedRoots.push_back(scope.path);
                for (const auto& project : projectFiles) {
                    projectFilesByFolder[project.first].push_back(project.second);
                }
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
            const RescanRow& row = entry.second;
            const std::string path = joinPath(row.folder, row.filename);
            // The listing skips hidden entries and unsupported extensions, so only a stat saying the path does not
            // exist proves the file is gone; any other failure leaves the flag as it was.
            bool present = onDisk.count(std::make_pair(row.folder, row.filename)) != 0;
            if (!present) {
                struct stat st;
                if (::stat(path.c_str(), &st) == 0) {
                    present = S_ISREG(st.st_mode);
                } else if (errno != ENOENT && errno != ENOTDIR) {
                    out.problems.push_back(path + ": cannot check the file: " + std::strerror(errno));
                    continue;
                }
            }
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
    options.syncTakes = false;
    for (const auto& file : onDisk) {
        if (!known.count(file)) {
            options.sources.push_back(joinPath(file.first, file.second));
        }
    }
    std::string importError;
    if (!options.sources.empty()) {
        PhotoImport import(*this, options);
        const PhotoImportResult imported = import.runLeased(PhotoImport::ProgressCallback());
        out.added = imported.added;
        out.problems.insert(out.problems.end(), imported.problems.begin(), imported.problems.end());
        importError = imported.error;
    }

    std::vector<std::int64_t> takeChanged;
    const std::string takeError = syncTakes(listedRoots, listedFolders, projectFilesByFolder, out, &takeChanged);
    if (takeError.empty() && !takeChanged.empty()) {
        Change change;
        change.kind = ItemKind::eImage;
        change.ids = takeChanged;
        change.fields = eFieldTakes;
        lease.release();
        notify(change);
    }
    return importError.empty() ? takeError : importError;
}

std::string
PhotoCatalog::syncTakes(const std::vector<std::string>& listedRoots, const std::set<std::string>& listedFolders, const std::map<std::string, std::vector<std::string>>& projectFilesByFolder, RescanResult& out,
                        std::vector<std::int64_t>* changed)
{
    struct ImageInfo {
        std::int64_t id;
        std::string folder;
        std::string filename;
        bool missing;
    };
    std::vector<ImageInfo> images;
    {
        Statement select(_db, (std::string("SELECT i.id, f.path, i.filename, i.missing FROM images i JOIN folders f ON f.id = i.folder_id WHERE ") + kInScope).c_str());
        if (!select.ok()) {
            return "Cannot scan the takes: " + select.error();
        }
        std::set<std::int64_t> seen;
        for (const std::string& root : listedRoots) {
            select.reset();
            Scope(root).bind(select);
            while (select.step()) {
                ImageInfo info;
                info.id = select.columnInt(0);
                info.folder = select.columnText(1);
                if (!listedFolders.count(info.folder)) {
                    continue;
                }
                info.filename = select.columnText(2);
                info.missing = select.columnInt(3) != 0;
                if (seen.insert(info.id).second) {
                    images.push_back(std::move(info));
                }
            }
            if (!select.error().empty()) {
                return "Cannot scan the takes: " + select.error();
            }
        }
    }

    std::map<std::string, std::vector<std::string>> namesByFolder;
    for (const ImageInfo& info : images) {
        namesByFolder[info.folder].push_back(info.filename);
    }
    std::map<std::string, std::map<std::string, std::vector<TakeVersions>>> grouped;
    for (const auto& folder : projectFilesByFolder) {
        const auto names = namesByFolder.find(folder.first);
        if (names != namesByFolder.end()) {
            grouped[folder.first] = groupTakeFiles(folder.second, names->second);
        }
    }

    Statement selectTakes(_db, "SELECT id, name, latest_version, latest_mtime FROM takes WHERE image_id = ?1");
    Statement insert(_db, "INSERT INTO takes (image_id, name, latest_version, latest_mtime) VALUES (?1, ?2, ?3, ?4)");
    Statement update(_db, "UPDATE takes SET latest_version = ?1, latest_mtime = ?2 WHERE id = ?3");
    Statement remove(_db, "DELETE FROM takes WHERE id = ?1");
    Statement dropThumbnails(_db, "DELETE FROM thumbnails WHERE image_id = ?1 AND take_id = ?2");
    for (const Statement* statement : { &selectTakes, &insert, &update, &remove, &dropThumbnails }) {
        if (!statement->ok()) {
            return "Cannot scan the takes: " + statement->error();
        }
    }
    struct Existing {
        std::int64_t id;
        std::string name;
        std::int64_t latestVersion;
        std::int64_t latestMtime;
    };
    const std::vector<TakeVersions> noTakes;
    int added = 0;
    int updated = 0;
    int removed = 0;
    std::vector<std::int64_t> staged;

    Transaction tx(_db);
    std::string error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    for (const ImageInfo& info : images) {
        if (info.missing) {
            continue;
        }
        std::vector<Existing> existing;
        selectTakes.reset();
        selectTakes.bindInt(1, info.id);
        while (selectTakes.step()) {
            existing.push_back(Existing { selectTakes.columnInt(0), selectTakes.columnText(1), selectTakes.columnInt(2), selectTakes.columnInt(3) });
        }
        if (!selectTakes.error().empty()) {
            return "Cannot scan the takes: " + selectTakes.error();
        }

        const std::vector<TakeVersions>* onDisk = &noTakes;
        const auto folder = grouped.find(info.folder);
        if (folder != grouped.end()) {
            const auto image = folder->second.find(info.filename);
            if (image != folder->second.end()) {
                onDisk = &image->second;
            }
        }

        bool imageChanged = false;
        std::set<std::string> found;
        for (const TakeVersions& take : *onDisk) {
            found.insert(take.take);
            const std::int64_t latest = take.versions.back();
            const std::int64_t mtime = modificationTime(joinPath(info.folder, take.latestFile));
            const auto row = std::find_if(existing.begin(), existing.end(), [&](const Existing& e) { return e.name == take.take; });
            if (row == existing.end()) {
                insert.reset();
                insert.bindInt(1, info.id);
                insert.bindText(2, take.take);
                insert.bindInt(3, latest);
                insert.bindInt(4, mtime);
                insert.step();
                if (!insert.error().empty()) {
                    return "Cannot record take \"" + take.take + "\" of " + joinPath(info.folder, info.filename) + ": " + insert.error();
                }
                ++added;
                imageChanged = true;
            } else if (row->latestVersion != latest || row->latestMtime != mtime) {
                update.reset();
                update.bindInt(1, latest);
                update.bindInt(2, mtime);
                update.bindInt(3, row->id);
                update.step();
                dropThumbnails.reset();
                dropThumbnails.bindInt(1, info.id);
                dropThumbnails.bindInt(2, row->id);
                dropThumbnails.step();
                if (!update.error().empty() || !dropThumbnails.error().empty()) {
                    return "Cannot update take \"" + take.take + "\" of " + joinPath(info.folder, info.filename) + ": " + (update.error().empty() ? dropThumbnails.error() : update.error());
                }
                ++updated;
                imageChanged = true;
            }
        }
        for (const Existing& row : existing) {
            if (found.count(row.name)) {
                continue;
            }
            dropThumbnails.reset();
            dropThumbnails.bindInt(1, info.id);
            dropThumbnails.bindInt(2, row.id);
            dropThumbnails.step();
            remove.reset();
            remove.bindInt(1, row.id);
            remove.step();
            if (!dropThumbnails.error().empty() || !remove.error().empty()) {
                return "Cannot remove take \"" + row.name + "\" of " + joinPath(info.folder, info.filename) + ": " + (remove.error().empty() ? dropThumbnails.error() : remove.error());
            }
            ++removed;
            imageChanged = true;
        }
        if (imageChanged) {
            staged.push_back(info.id);
        }
    }
    error = tx.commit();
    if (!error.empty()) {
        return error;
    }
    out.takesAdded += added;
    out.takesUpdated += updated;
    out.takesRemoved += removed;
    changed->insert(changed->end(), staged.begin(), staged.end());
    return std::string();
}

std::string
PhotoCatalog::syncFolderTakes(const std::set<std::string>& folders, RescanResult& out)
{
    std::vector<std::string> listedRoots;
    std::set<std::string> listedFolders;
    std::map<std::string, std::vector<std::string>> projectFilesByFolder;
    for (const std::string& folder : folders) {
        std::vector<std::pair<std::string, std::string>> files;
        std::vector<std::pair<std::string, std::string>> projectFiles;
        std::set<std::string> listed;
        std::vector<std::string> unlisted;
        const std::string error = PhotoImport::listImageFiles(folder, false, &files, &projectFiles, &listed, &unlisted);
        if (!error.empty() || !listed.count(folder)) {
            out.problems.push_back(error.empty() ? folder + ": cannot list the folder" : error);
            continue;
        }
        listedRoots.push_back(folder);
        listedFolders.insert(folder);
        std::vector<std::string>& names = projectFilesByFolder[folder];
        for (const auto& project : projectFiles) {
            names.push_back(project.second);
        }
    }
    if (listedRoots.empty()) {
        return std::string();
    }
    std::vector<std::int64_t> changed;
    return syncTakes(listedRoots, listedFolders, projectFilesByFolder, out, &changed);
}

std::string
PhotoCatalog::relocateFolder(const std::string& oldPath, const std::string& newPath)
{
    namespace fs = std::filesystem;
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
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

namespace {

std::vector<std::int64_t>
uniqueIds(const std::vector<std::int64_t>& ids)
{
    std::vector<std::int64_t> out;
    std::set<std::int64_t> seen;
    for (std::int64_t id : ids) {
        if (seen.insert(id).second) {
            out.push_back(id);
        }
    }
    return out;
}

const char*
kindName(PhotoCatalog::ItemKind kind)
{
    return kind == PhotoCatalog::ItemKind::eImage ? "image" : "take";
}

int
pickOf(const PhotoUserFields& user)
{
    return user.rejected ? -1 : (user.picked ? 1 : 0);
}

} // namespace

std::uint64_t
PhotoCatalog::subscribe(ChangeCallback callback)
{
    std::lock_guard<std::mutex> lock(_subscribersMutex);
    const std::uint64_t token = _nextToken++;
    _subscribers[token] = std::move(callback);
    return token;
}

void
PhotoCatalog::unsubscribe(std::uint64_t token)
{
    std::lock_guard<std::mutex> lock(_subscribersMutex);
    _subscribers.erase(token);
}

void
PhotoCatalog::notify(const Change& change)
{
    if (!change.ids.empty()) {
        notifySubscribers(change);
    }
}

void
PhotoCatalog::notifySubscribers(const Change& change)
{
    // Copied so a callback may subscribe or unsubscribe without deadlocking.
    std::vector<ChangeCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(_subscribersMutex);
        for (const auto& entry : _subscribers) {
            callbacks.push_back(entry.second);
        }
    }
    for (const ChangeCallback& callback : callbacks) {
        callback(change);
    }
}

std::string
PhotoCatalog::setColumn(ItemKind kind, const std::vector<std::int64_t>& ids, const char* column,
                        const std::function<void(Statement&)>& bindValue, unsigned field)
{
    if (kind == ItemKind::eCollection) {
        return std::string("Collections have no ") + column;
    }
    const std::vector<std::int64_t> none;
    return kind == ItemKind::eImage ? setColumns(ids, none, column, bindValue, field) : setColumns(none, ids, column, bindValue, field);
}

std::string
PhotoCatalog::setColumns(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const char* column,
                         const std::function<void(Statement&)>& bindValue, unsigned field)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    if (imageIds.empty() && takeIds.empty()) {
        return std::string();
    }
    Transaction tx(_db);
    std::string error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    std::vector<Change> changes;
    const ItemKind kinds[] = { ItemKind::eImage, ItemKind::eTake };
    for (ItemKind kind : kinds) {
        const std::vector<std::int64_t>& ids = kind == ItemKind::eImage ? imageIds : takeIds;
        if (ids.empty()) {
            continue;
        }
        const char* table = kind == ItemKind::eImage ? "images" : "takes";
        Statement update(_db, (std::string("UPDATE ") + table + " SET " + column + " = ?1 WHERE id = ?2").c_str());
        if (!update.ok()) {
            return "Cannot edit the photo catalog: " + update.error();
        }
        Change change;
        change.kind = kind;
        change.fields = field;
        change.ids = uniqueIds(ids);
        for (std::int64_t id : change.ids) {
            update.reset();
            bindValue(update);
            update.bindInt(2, id);
            update.step();
            if (!update.error().empty()) {
                return std::string("Cannot edit ") + kindName(kind) + " " + std::to_string(id) + ": " + update.error();
            }
            if (sqlite3_changes(_db) != 1) {
                return std::string("No ") + kindName(kind) + " with id " + std::to_string(id);
            }
        }
        changes.push_back(std::move(change));
    }
    error = tx.commit();
    if (!error.empty()) {
        return error;
    }
    lease.release();
    for (const Change& change : changes) {
        notify(change);
    }
    return std::string();
}

std::string
PhotoCatalog::setRating(ItemKind kind, const std::vector<std::int64_t>& ids, int rating)
{
    if (rating < 0 || rating > 5) {
        return "A rating is 0 to 5, not " + std::to_string(rating);
    }
    return setColumn(kind, ids, "rating", [rating](Statement& s) { s.bindInt(1, rating); }, eFieldRating);
}

std::string
PhotoCatalog::setPick(ItemKind kind, const std::vector<std::int64_t>& ids, int pick)
{
    if (pick < -1 || pick > 1) {
        return "A pick is -1 (rejected), 0 or 1 (picked), not " + std::to_string(pick);
    }
    return setColumn(kind, ids, "pick", [pick](Statement& s) { s.bindInt(1, pick); }, eFieldPick);
}

std::string
PhotoCatalog::setLabel(ItemKind kind, const std::vector<std::int64_t>& ids, PhotoColorLabel label)
{
    const int value = static_cast<int>(label);
    if (value < static_cast<int>(PhotoColorLabel::eNone) || value > static_cast<int>(PhotoColorLabel::ePurple)) {
        return "Unknown colour label " + std::to_string(value);
    }
    return setColumn(kind, ids, "label", [value](Statement& s) { s.bindInt(1, value); }, eFieldLabel);
}

std::string
PhotoCatalog::setRating(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, int rating)
{
    if (rating < 0 || rating > 5) {
        return "A rating is 0 to 5, not " + std::to_string(rating);
    }
    return setColumns(imageIds, takeIds, "rating", [rating](Statement& s) { s.bindInt(1, rating); }, eFieldRating);
}

std::string
PhotoCatalog::setPick(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, int pick)
{
    if (pick < -1 || pick > 1) {
        return "A pick is -1 (rejected), 0 or 1 (picked), not " + std::to_string(pick);
    }
    return setColumns(imageIds, takeIds, "pick", [pick](Statement& s) { s.bindInt(1, pick); }, eFieldPick);
}

std::string
PhotoCatalog::setLabel(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, PhotoColorLabel label)
{
    const int value = static_cast<int>(label);
    if (value < static_cast<int>(PhotoColorLabel::eNone) || value > static_cast<int>(PhotoColorLabel::ePurple)) {
        return "Unknown colour label " + std::to_string(value);
    }
    return setColumns(imageIds, takeIds, "label", [value](Statement& s) { s.bindInt(1, value); }, eFieldLabel);
}

std::string
PhotoCatalog::setTitle(const std::vector<std::int64_t>& imageIds, const std::string& title)
{
    return setColumn(ItemKind::eImage, imageIds, "title", [&title](Statement& s) { s.bindText(1, title); }, eFieldTitle);
}

std::string
PhotoCatalog::setCaption(const std::vector<std::int64_t>& imageIds, const std::string& caption)
{
    return setColumn(ItemKind::eImage, imageIds, "caption", [&caption](Statement& s) { s.bindText(1, caption); }, eFieldCaption);
}

// mode: 0 add, 1 remove, 2 replace.
std::string
PhotoCatalog::editKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const std::vector<std::string>& paths, int mode)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    for (const std::string& path : paths) {
        if (path.find_first_not_of('|') == std::string::npos) {
            return "A keyword path needs at least one non-empty level";
        }
    }
    if ((imageIds.empty() && takeIds.empty()) || (paths.empty() && mode != 2)) {
        return std::string();
    }
    KeywordLinker linker(_db);
    Statement exists(_db, "SELECT 1 FROM images WHERE id = ?");
    Statement clearAll(_db, "DELETE FROM image_keywords WHERE image_id = ?");
    if (!linker.ok() || !exists.ok() || !clearAll.ok()) {
        return "Cannot edit the photo catalog: " + (!linker.ok() ? linker.error() : (!exists.ok() ? exists.error() : clearAll.error()));
    }
    Transaction tx(_db);
    std::string error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    Change change;
    change.fields = eFieldKeywords;
    change.ids = uniqueIds(imageIds);
    error = imagesOfTakes(takeIds, &change.ids);
    if (!error.empty()) {
        return error;
    }
    for (std::int64_t id : change.ids) {
        exists.reset();
        exists.bindInt(1, id);
        if (!exists.step()) {
            return exists.error().empty() ? "No image with id " + std::to_string(id) : exists.error();
        }
        if (mode == 2) {
            clearAll.reset();
            clearAll.bindInt(1, id);
            clearAll.step();
            if (!clearAll.error().empty()) {
                return "Cannot clear keywords of image " + std::to_string(id) + ": " + clearAll.error();
            }
        }
        for (const std::string& path : paths) {
            std::int64_t leaf = 0;
            error = linker.resolvePath(path, mode != 1, &leaf, nullptr);
            if (error.empty() && leaf != 0) {
                error = mode == 1 ? linker.unlink(id, leaf) : linker.link(id, leaf);
            }
            if (!error.empty()) {
                return error;
            }
        }
    }
    error = tx.commit();
    if (!error.empty()) {
        return error;
    }
    lease.release();
    notify(change);
    return std::string();
}

std::string
PhotoCatalog::addKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::string>& paths)
{
    return editKeywords(imageIds, std::vector<std::int64_t>(), paths, 0);
}

std::string
PhotoCatalog::addKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const std::vector<std::string>& paths)
{
    return editKeywords(imageIds, takeIds, paths, 0);
}

std::string
PhotoCatalog::removeKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::string>& paths)
{
    return editKeywords(imageIds, std::vector<std::int64_t>(), paths, 1);
}

std::string
PhotoCatalog::removeKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const std::vector<std::string>& paths)
{
    return editKeywords(imageIds, takeIds, paths, 1);
}

std::string
PhotoCatalog::setKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::string>& paths)
{
    return editKeywords(imageIds, std::vector<std::int64_t>(), paths, 2);
}

std::string
PhotoCatalog::saveMetadataToFile(ItemKind kind, const std::vector<std::int64_t>& ids, SidecarResult* result)
{
    SidecarResult local;
    SidecarResult& out = result ? *result : local;
    out = SidecarResult();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    std::vector<Change> changes;
    std::size_t done = 0;
    const std::string error = writeSidecarFiles(kind, ids, out, SidecarProgress(), &done, ids.size(), &changes);
    lease.release();
    for (const Change& change : changes) {
        notify(change);
    }
    return error;
}

std::string
PhotoCatalog::readMetadataFromFile(ItemKind kind, const std::vector<std::int64_t>& ids, SidecarResult* result)
{
    SidecarResult local;
    SidecarResult& out = result ? *result : local;
    out = SidecarResult();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    std::vector<Change> changes;
    std::size_t done = 0;
    const std::string error = readSidecarFiles(kind, ids, out, SidecarProgress(), &done, ids.size(), &changes);
    lease.release();
    for (const Change& change : changes) {
        notify(change);
    }
    return error;
}

std::string
PhotoCatalog::transferSidecars(SidecarTransfer transfer, const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds,
                               SidecarResult* imageResult, SidecarResult* takeResult, ImportLease& lease, const SidecarProgress& progress)
{
    *imageResult = SidecarResult();
    *takeResult = SidecarResult();
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    const std::vector<std::int64_t> images = uniqueIds(imageIds);
    const std::vector<std::int64_t> takes = uniqueIds(takeIds);
    const std::size_t total = images.size() + takes.size();
    std::size_t done = 0;
    std::vector<Change> changes;
    std::string error;
    const std::pair<ItemKind, std::pair<const std::vector<std::int64_t>*, SidecarResult*>> groups[] = {
        { ItemKind::eImage, { &images, imageResult } },
        { ItemKind::eTake, { &takes, takeResult } },
    };
    for (const auto& group : groups) {
        if (group.second.first->empty()) {
            continue;
        }
        error = transfer == SidecarTransfer::eSaveToFile ? writeSidecarFiles(group.first, *group.second.first, *group.second.second, progress, &done, total, &changes)
                                                         : readSidecarFiles(group.first, *group.second.first, *group.second.second, progress, &done, total, &changes);
        if (!error.empty()) {
            break;
        }
    }
    lease.release();
    for (const Change& change : changes) {
        notify(change);
    }
    return error;
}

std::string
PhotoCatalog::writeSidecarFiles(ItemKind kind, const std::vector<std::int64_t>& ids, SidecarResult& out, const SidecarProgress& progress,
                                std::size_t* done, std::size_t total, std::vector<Change>* changes)
{
    if (!_db) {
        return "The photo catalog is not open";
    }
    if (kind == ItemKind::eCollection) {
        return "Collections have no sidecar";
    }
    const bool images = kind == ItemKind::eImage;
    Statement select(_db, images ? "SELECT f.path, i.filename, '', i.rating, i.pick, i.label, i.title, i.caption "
                                   "FROM images i JOIN folders f ON f.id = i.folder_id WHERE i.id = ?"
                                 : "SELECT f.path, i.filename, t.name, t.rating, t.pick, t.label, '', '' "
                                   "FROM takes t JOIN images i ON i.id = t.image_id JOIN folders f ON f.id = i.folder_id WHERE t.id = ?");
    Statement keywordsOf(_db, "SELECT keyword_id FROM image_keywords WHERE image_id = ?");
    Statement tree(_db, "SELECT id, parent_id, name FROM keywords");
    for (const Statement* s : { &select, &keywordsOf, &tree }) {
        if (!s->ok()) {
            return "Cannot read the photo catalog: " + s->error();
        }
    }

    std::map<std::int64_t, std::pair<std::int64_t, std::string>> keywordTree;
    if (images) {
        while (tree.step()) {
            keywordTree[tree.columnInt(0)] = std::make_pair(tree.columnIsNull(1) ? 0 : tree.columnInt(1), tree.columnText(2));
        }
        if (!tree.error().empty()) {
            return "Cannot read keywords: " + tree.error();
        }
    }

    std::vector<std::pair<std::int64_t, std::int64_t>> written; // image id, sidecar mtime
    for (std::int64_t id : uniqueIds(ids)) {
        if (progress.cancel && progress.cancel->load()) {
            break;
        }
        if (progress.step) {
            progress.step(*done, total);
        }
        ++*done;
        select.reset();
        select.bindInt(1, id);
        if (!select.step()) {
            out.failures.emplace_back(id, select.error().empty() ? std::string("No ") + kindName(kind) + " with id " + std::to_string(id) : select.error());
            continue;
        }
        const std::string imagePath = joinPath(select.columnText(0), select.columnText(1));
        PhotoUserFields fields;
        fields.rating = static_cast<int>(select.columnInt(3));
        const std::int64_t pick = select.columnInt(4);
        fields.picked = pick > 0;
        fields.rejected = pick < 0;
        fields.colorLabel = static_cast<PhotoColorLabel>(select.columnInt(5));
        if (images) {
            fields.title = select.columnText(6);
            fields.caption = select.columnText(7);
            keywordsOf.reset();
            keywordsOf.bindInt(1, id);
            std::set<std::string> levels;
            while (keywordsOf.step()) {
                std::vector<std::string> names;
                for (std::int64_t k = keywordsOf.columnInt(0); k != 0;) {
                    const auto node = keywordTree.find(k);
                    if (node == keywordTree.end()) {
                        break;
                    }
                    names.insert(names.begin(), node->second.second);
                    k = node->second.first;
                }
                std::string path;
                for (const std::string& name : names) {
                    path += (path.empty() ? "" : "|") + name;
                    if (levels.insert(name).second) {
                        fields.keywords.push_back(name);
                    }
                }
                if (!path.empty()) {
                    fields.hierarchicalKeywords.push_back(path);
                }
            }
            if (!keywordsOf.error().empty()) {
                out.failures.emplace_back(id, "Cannot read keywords: " + keywordsOf.error());
                continue;
            }
        }
        const std::string source = images ? imagePath : imagePath + "." + select.columnText(2);
        const std::string error = PhotoMetadata::writeSidecar(source, fields);
        if (!error.empty()) {
            out.failures.emplace_back(id, error);
            continue;
        }
        out.succeeded.push_back(id);
        written.emplace_back(id, modificationTime(PhotoMetadata::sidecarPath(source)));
    }

    select.reset();
    keywordsOf.reset();
    tree.reset();
    if (!images || written.empty()) {
        return std::string();
    }
    Statement update(_db, "UPDATE images SET sidecar_mtime_read = ?1, sidecar_newer = 0 WHERE id = ?2");
    if (!update.ok()) {
        return "Cannot update the photo catalog: " + update.error();
    }
    Transaction tx(_db);
    std::string error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    for (const auto& entry : written) {
        update.reset();
        update.bindInt(1, entry.second);
        update.bindInt(2, entry.first);
        update.step();
        if (!update.error().empty()) {
            return "Cannot update image " + std::to_string(entry.first) + ": " + update.error();
        }
    }
    error = tx.commit();
    if (!error.empty()) {
        return error;
    }
    Change change;
    change.kind = kind;
    change.ids = out.succeeded;
    change.fields = eFieldSidecarState;
    changes->push_back(change);
    return std::string();
}

std::string
PhotoCatalog::readSidecarFiles(ItemKind kind, const std::vector<std::int64_t>& ids, SidecarResult& out, const SidecarProgress& progress,
                               std::size_t* done, std::size_t total, std::vector<Change>* changes)
{
    if (!_db) {
        return "The photo catalog is not open";
    }
    if (kind == ItemKind::eCollection) {
        return "Collections have no sidecar";
    }
    const bool images = kind == ItemKind::eImage;
    Statement select(_db, images ? "SELECT f.path, i.filename, '' FROM images i JOIN folders f ON f.id = i.folder_id WHERE i.id = ?" : "SELECT f.path, i.filename, t.name FROM takes t JOIN images i ON i.id = t.image_id "
                                                                                                                                       "JOIN folders f ON f.id = i.folder_id WHERE t.id = ?");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }

    struct Loaded {
        std::int64_t id;
        std::int64_t sidecarMtime;
        PhotoUserFields user;
        bool setGps;
        std::optional<PhotoGps> gps;
    };
    std::vector<Loaded> loaded;
    for (std::int64_t id : uniqueIds(ids)) {
        if (progress.cancel && progress.cancel->load()) {
            break;
        }
        if (progress.step) {
            progress.step(*done, total);
        }
        ++*done;
        select.reset();
        select.bindInt(1, id);
        if (!select.step()) {
            out.failures.emplace_back(id, select.error().empty() ? std::string("No ") + kindName(kind) + " with id " + std::to_string(id) : select.error());
            continue;
        }
        const std::string imagePath = joinPath(select.columnText(0), select.columnText(1));
        const std::string source = images ? imagePath : imagePath + "." + select.columnText(2);
        // Taken before the read so a write landing in between still shows as newer on the next rescan.
        const std::int64_t mtime = modificationTime(PhotoMetadata::sidecarPath(source));
        const PhotoMetadata m = PhotoMetadata::read(source);
        if (!m.sidecarParsed) {
            out.failures.emplace_back(id, m.warning.empty() ? "No readable sidecar: " + PhotoMetadata::sidecarPath(source) : m.warning);
            continue;
        }
        loaded.push_back({ id, mtime, m.user, images && m.ok(), m.gps });
    }
    select.reset();
    if (loaded.empty()) {
        return std::string();
    }

    Statement update(_db, images ? "UPDATE images SET rating = ?1, pick = ?2, label = ?3, title = ?4, caption = ?5, "
                                   "sidecar_mtime_read = ?6, sidecar_newer = 0 WHERE id = ?7"
                                 : "UPDATE takes SET rating = ?1, pick = ?2, label = ?3 WHERE id = ?7");
    Statement updateGps(_db, "UPDATE images SET latitude = ?1, longitude = ?2, altitude = ?3 WHERE id = ?4");
    Statement clearKeywords(_db, "DELETE FROM image_keywords WHERE image_id = ?");
    KeywordLinker linker(_db);
    if (!update.ok() || !updateGps.ok() || !clearKeywords.ok() || !linker.ok()) {
        return "Cannot update the photo catalog: "
            + (!update.ok() ? update.error() : (!updateGps.ok() ? updateGps.error() : (!clearKeywords.ok() ? clearKeywords.error() : linker.error())));
    }
    Transaction tx(_db);
    std::string error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    bool locationChanged = false;
    for (const Loaded& item : loaded) {
        update.reset();
        update.bindInt(1, item.user.rating.value_or(0));
        update.bindInt(2, pickOf(item.user));
        update.bindInt(3, static_cast<int>(item.user.colorLabel));
        if (images) {
            update.bindText(4, item.user.title);
            update.bindText(5, item.user.caption);
            update.bindInt(6, item.sidecarMtime);
        }
        update.bindInt(7, item.id);
        update.step();
        if (!update.error().empty()) {
            return std::string("Cannot update ") + kindName(kind) + " " + std::to_string(item.id) + ": " + update.error();
        }
        if (item.setGps) {
            locationChanged = true;
            updateGps.reset();
            if (item.gps) {
                updateGps.bindDouble(1, item.gps->latitude);
                updateGps.bindDouble(2, item.gps->longitude);
                if (item.gps->altitude) {
                    updateGps.bindDouble(3, *item.gps->altitude);
                }
            }
            updateGps.bindInt(4, item.id);
            updateGps.step();
            if (!updateGps.error().empty()) {
                return "Cannot update the location of image " + std::to_string(item.id) + ": " + updateGps.error();
            }
        }
        if (images) {
            clearKeywords.reset();
            clearKeywords.bindInt(1, item.id);
            clearKeywords.step();
            error = clearKeywords.error();
            if (error.empty()) {
                error = linker.linkKeywords(item.id, item.user);
            }
            if (!error.empty()) {
                return "Cannot update keywords of image " + std::to_string(item.id) + ": " + error;
            }
        }
        out.succeeded.push_back(item.id);
    }
    error = tx.commit();
    if (!error.empty()) {
        out.succeeded.clear();
        return error;
    }
    Change change;
    change.kind = kind;
    change.ids = out.succeeded;
    change.fields = eFieldRating | eFieldPick | eFieldLabel;
    if (images) {
        change.fields |= eFieldTitle | eFieldCaption | eFieldKeywords | eFieldSidecarState;
        if (locationChanged) {
            change.fields |= eFieldLocation;
        }
    }
    changes->push_back(change);
    return std::string();
}

std::string
PhotoCatalog::imagePath(std::int64_t imageId, std::string* path)
{
    path->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement select(_db, "SELECT f.path, i.filename FROM images i JOIN folders f ON f.id = i.folder_id WHERE i.id = ?");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, imageId);
    if (!select.step()) {
        return select.error().empty() ? "No image with id " + std::to_string(imageId) : select.error();
    }
    *path = joinPath(select.columnText(0), select.columnText(1));
    return std::string();
}

std::string
PhotoCatalog::setTakeLatestVersion(std::int64_t imageId, const std::string& takeName, int latestVersion, std::int64_t* takeId, bool dropThumbnails)
{
    if (takeId) {
        *takeId = 0;
    }
    if (latestVersion < 0) {
        return "A take version cannot be negative";
    }
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement where(_db, "SELECT f.path, i.filename FROM images i JOIN folders f ON f.id = i.folder_id WHERE i.id = ?1");
    Statement upsert(_db, "INSERT INTO takes (image_id, name, latest_version, latest_mtime) VALUES (?1, ?2, ?3, ?4) "
                          "ON CONFLICT(image_id, name) DO UPDATE SET latest_version = excluded.latest_version, latest_mtime = excluded.latest_mtime");
    if (!where.ok() || !upsert.ok()) {
        return "Cannot edit the photo catalog: " + (where.ok() ? upsert.error() : where.error());
    }
    where.bindInt(1, imageId);
    // Recorded as a rescan would record it, so a rescan with no outside edit leaves the take and
    // its thumbnails alone.
    const std::int64_t latestMtime = where.step() ? latestTakeFileMtime(where.columnText(0), where.columnText(1), takeName, latestVersion) : 0;
    if (!where.error().empty()) {
        return "Cannot read the photo catalog: " + where.error();
    }
    where.reset();
    Transaction tx(_db);
    std::string txError = tx.begin();
    if (!txError.empty()) {
        return txError;
    }
    upsert.bindInt(1, imageId);
    upsert.bindText(2, takeName);
    upsert.bindInt(3, latestVersion);
    upsert.bindInt(4, latestMtime);
    upsert.step();
    if (!upsert.error().empty()) {
        return "Cannot record take \"" + takeName + "\" of image " + std::to_string(imageId) + ": " + upsert.error();
    }
    Statement select(_db, "SELECT id FROM takes WHERE image_id = ?1 AND name = ?2");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, imageId);
    select.bindText(2, takeName);
    if (!select.step()) {
        return select.error().empty() ? "Cannot record take \"" + takeName + "\" of image " + std::to_string(imageId) : select.error();
    }
    const std::int64_t id = select.columnInt(0);
    if (dropThumbnails) {
        Statement remove(_db, "DELETE FROM thumbnails WHERE image_id = ?1 AND take_id = ?2");
        if (!remove.ok()) {
            return "Cannot edit the photo catalog: " + remove.error();
        }
        remove.bindInt(1, imageId);
        remove.bindInt(2, id);
        remove.step();
        if (!remove.error().empty()) {
            return remove.error();
        }
    }
    txError = tx.commit();
    if (!txError.empty()) {
        return txError;
    }
    if (takeId) {
        *takeId = id;
    }
    Change change;
    change.kind = ItemKind::eImage;
    change.ids.push_back(imageId);
    change.fields = eFieldTakes;
    lease.release();
    notify(change);
    return std::string();
}

std::string
PhotoCatalog::imageIdForPath(const std::string& path, std::int64_t* imageId)
{
    *imageId = 0;
    const std::size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) {
        return std::string();
    }
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement select(_db, "SELECT i.id FROM images i JOIN folders f ON f.id = i.folder_id WHERE f.path = ?1 AND i.filename = ?2");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindText(1, path.substr(0, slash));
    select.bindText(2, path.substr(slash + 1));
    if (select.step()) {
        *imageId = select.columnInt(0);
    }
    return select.error();
}

std::string
PhotoCatalog::removeTake(std::int64_t imageId, const std::string& takeName)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement dropThumbnails(_db, "DELETE FROM thumbnails WHERE image_id = ?1 AND take_id IN (SELECT id FROM takes WHERE image_id = ?1 AND name = ?2)");
    Statement remove(_db, "DELETE FROM takes WHERE image_id = ?1 AND name = ?2");
    for (const Statement* statement : { &dropThumbnails, &remove }) {
        if (!statement->ok()) {
            return "Cannot edit the photo catalog: " + statement->error();
        }
    }
    Transaction tx(_db);
    std::string txError = tx.begin();
    if (!txError.empty()) {
        return txError;
    }
    dropThumbnails.bindInt(1, imageId);
    dropThumbnails.bindText(2, takeName);
    dropThumbnails.step();
    if (!dropThumbnails.error().empty()) {
        return "Cannot remove take \"" + takeName + "\" of image " + std::to_string(imageId) + ": " + dropThumbnails.error();
    }
    remove.bindInt(1, imageId);
    remove.bindText(2, takeName);
    remove.step();
    if (!remove.error().empty()) {
        return "Cannot remove take \"" + takeName + "\" of image " + std::to_string(imageId) + ": " + remove.error();
    }
    const bool removed = sqlite3_changes(_db) > 0;
    txError = tx.commit();
    if (!txError.empty()) {
        return txError;
    }
    if (!removed) {
        return std::string();
    }
    Change change;
    change.kind = ItemKind::eImage;
    change.ids.push_back(imageId);
    change.fields = eFieldTakes;
    lease.release();
    notify(change);
    return std::string();
}

namespace {

const char* const kImageRowSelect = "SELECT i.id, i.folder_id, f.path, i.filename, i.capture_time, i.mtime, i.rating, i.pick, i.label, i.missing, i.sidecar_newer, "
                                    "(SELECT COUNT(*) FROM takes t WHERE t.image_id = i.id) FROM images i JOIN folders f ON f.id = i.folder_id";

// The unary + keeps the planner off images_capture_time for the ordering. Every matching row is
// returned, so walking that index saves no sort; it only turns the scan into one table lookup per
// image in capture order, about five times slower than scanning and sorting for a free-text search
// over 100,000 images.
const char* const kImageRowOrder = "ORDER BY +i.capture_time, i.filename, i.id";

PhotoColorLabel
labelFromColumn(std::int64_t value)
{
    return value >= 0 && value <= static_cast<std::int64_t>(PhotoColorLabel::ePurple) ? static_cast<PhotoColorLabel>(value) : PhotoColorLabel::eNone;
}

std::string
parentFolderPath(const std::string& path)
{
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos || slash == 0 ? std::string() : path.substr(0, slash);
}

} // namespace

PhotoCatalog::ImageRow
PhotoCatalog::readImageRow(const Statement& select)
{
    ImageRow row;
    row.id = select.columnInt(0);
    row.folderId = select.columnInt(1);
    row.folder = select.columnText(2);
    row.filename = select.columnText(3);
    row.captureTime = select.columnText(4);
    row.mtime = select.columnInt(5);
    row.rating = static_cast<int>(select.columnInt(6));
    row.pick = static_cast<int>(select.columnInt(7));
    row.label = labelFromColumn(select.columnInt(8));
    row.missing = select.columnInt(9) != 0;
    row.sidecarNewer = select.columnInt(10) != 0;
    row.takeCount = static_cast<int>(select.columnInt(11));
    return row;
}

std::string
PhotoCatalog::listImages(std::int64_t folderId, bool includeSubfolders, std::vector<ImageRow>* rows)
{
    rows->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    std::string sql = kImageRowSelect;
    if (folderId != 0) {
        sql += includeSubfolders ? " WHERE f.id = ?1 OR substr(f.path, 1, length((SELECT path FROM folders WHERE id = ?1)) + 1) = (SELECT path FROM folders WHERE id = ?1) || '/'"
                                 : " WHERE f.id = ?1";
    }
    sql += " ";
    sql += kImageRowOrder;
    Statement select(_db, sql.c_str());
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    if (folderId != 0) {
        select.bindInt(1, folderId);
    }
    while (select.step()) {
        rows->push_back(readImageRow(select));
    }
    if (!select.error().empty()) {
        rows->clear();
    }
    return select.error();
}

std::string
PhotoCatalog::imageRow(std::int64_t imageId, ImageRow* row, bool* found)
{
    *found = false;
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement select(_db, (std::string(kImageRowSelect) + " WHERE i.id = ?1").c_str());
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, imageId);
    if (select.step()) {
        *row = readImageRow(select);
        *found = true;
    }
    return select.error();
}

const PhotoCatalog::TakeRow*
PhotoCatalog::defaultTake(const std::vector<TakeRow>& takes)
{
    for (const TakeRow& take : takes) {
        if (take.name.empty()) {
            return &take;
        }
    }

    return takes.empty() ? nullptr : &takes.front();
}

std::string
PhotoCatalog::takesOfImage(std::int64_t imageId, std::vector<TakeRow>* takes)
{
    takes->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement select(_db, "SELECT id, image_id, name, latest_version, rating, pick, label FROM takes WHERE image_id = ?1 ORDER BY name, id");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, imageId);
    while (select.step()) {
        TakeRow take;
        take.id = select.columnInt(0);
        take.imageId = select.columnInt(1);
        take.name = select.columnText(2);
        take.latestVersion = static_cast<int>(select.columnInt(3));
        take.rating = static_cast<int>(select.columnInt(4));
        take.pick = static_cast<int>(select.columnInt(5));
        take.label = labelFromColumn(select.columnInt(6));
        takes->push_back(take);
    }
    if (!select.error().empty()) {
        takes->clear();
    }
    return select.error();
}

std::string
PhotoCatalog::listFolders(std::vector<FolderRow>* folders)
{
    folders->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement select(_db, "SELECT id, path FROM folders ORDER BY path");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    std::map<std::string, std::int64_t> idByPath;
    while (select.step()) {
        FolderRow folder;
        folder.id = select.columnInt(0);
        folder.path = select.columnText(1);
        idByPath[folder.path] = folder.id;
        folders->push_back(folder);
    }
    if (!select.error().empty()) {
        folders->clear();
        return select.error();
    }
    for (FolderRow& folder : *folders) {
        for (std::string up = parentFolderPath(folder.path); !up.empty(); up = parentFolderPath(up)) {
            const auto it = idByPath.find(up);
            if (it != idByPath.end()) {
                folder.parentId = it->second;
                break;
            }
        }
    }
    return std::string();
}

std::string
PhotoCatalog::listKeywords(std::vector<KeywordRow>* keywords)
{
    keywords->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement select(_db, "SELECT id, COALESCE(parent_id, 0), name FROM keywords");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    std::map<std::int64_t, KeywordRow> byId;
    while (select.step()) {
        KeywordRow row;
        row.id = select.columnInt(0);
        row.parentId = select.columnInt(1);
        row.name = select.columnText(2);
        byId[row.id] = row;
    }
    if (!select.error().empty()) {
        return select.error();
    }
    for (auto& entry : byId) {
        KeywordRow& row = entry.second;
        row.path = row.name;
        std::set<std::int64_t> seen { row.id };
        for (std::int64_t up = row.parentId; up != 0 && seen.insert(up).second;) {
            const auto parent = byId.find(up);
            if (parent == byId.end()) {
                break;
            }
            row.path = parent->second.name + "|" + row.path;
            up = parent->second.parentId;
        }
        keywords->push_back(row);
    }
    std::sort(keywords->begin(), keywords->end(), [](const KeywordRow& a, const KeywordRow& b) { return a.path < b.path; });
    return std::string();
}

std::string
PhotoCatalog::listDistinct(const std::string& expression, std::vector<std::string>* values)
{
    values->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    const std::string sql = "SELECT DISTINCT " + expression + " FROM images WHERE " + expression + " <> '' ORDER BY 1";
    Statement select(_db, sql.c_str());
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    while (select.step()) {
        values->push_back(select.columnText(0));
    }
    if (!select.error().empty()) {
        values->clear();
        return select.error();
    }
    return std::string();
}

std::string
PhotoCatalog::listCameras(std::vector<std::string>* names)
{
    return listDistinct(PhotoFilter::cameraNameSql(std::string()), names);
}

std::string
PhotoCatalog::listLenses(std::vector<std::string>* names)
{
    return listDistinct("lens", names);
}

std::string
PhotoCatalog::thumbnail(std::int64_t imageId, std::int64_t takeId, int longEdge, ThumbnailData* out, bool* found)
{
    *found = false;
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement select(_db, "SELECT source_key, data FROM thumbnails WHERE image_id = ?1 AND take_id = ?2 AND long_edge = ?3");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, imageId);
    select.bindInt(2, takeId);
    select.bindInt(3, longEdge);
    if (select.step()) {
        out->sourceKey = select.columnText(0);
        out->bytes = select.columnBlob(1);
        *found = true;
    }
    return select.error();
}

std::string
PhotoCatalog::takesNeedingThumbnail(std::int64_t afterTakeId, int limit, std::vector<TakeThumbnailWork>* out)
{
    out->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement select(_db, "SELECT t.image_id, t.id, t.latest_version FROM takes t "
                          "WHERE t.id > ?1 AND t.latest_version >= 1 "
                          "AND NOT EXISTS (SELECT 1 FROM thumbnails th WHERE th.image_id = t.image_id AND th.take_id = t.id AND th.long_edge = ?2) "
                          "ORDER BY t.id LIMIT ?3");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, afterTakeId);
    select.bindInt(2, kTakeThumbnailLongEdge);
    select.bindInt(3, limit);
    while (select.step()) {
        TakeThumbnailWork work;
        work.imageId = select.columnInt(0);
        work.takeId = select.columnInt(1);
        work.latestVersion = static_cast<int>(select.columnInt(2));
        out->push_back(work);
    }
    if (!select.error().empty()) {
        out->clear();
    }
    return select.error();
}

std::string
PhotoCatalog::imageTakesNeedingThumbnail(std::int64_t imageId, std::vector<TakeThumbnailWork>* out)
{
    out->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement select(_db, "SELECT t.image_id, t.id, t.latest_version FROM takes t "
                          "WHERE t.image_id = ?1 AND t.latest_version >= 1 "
                          "AND NOT EXISTS (SELECT 1 FROM thumbnails th WHERE th.image_id = t.image_id AND th.take_id = t.id AND th.long_edge = ?2) "
                          "ORDER BY t.id");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, imageId);
    select.bindInt(2, kTakeThumbnailLongEdge);
    while (select.step()) {
        TakeThumbnailWork work;
        work.imageId = select.columnInt(0);
        work.takeId = select.columnInt(1);
        work.latestVersion = static_cast<int>(select.columnInt(2));
        out->push_back(work);
    }
    if (!select.error().empty()) {
        out->clear();
    }
    return select.error();
}

std::string
PhotoCatalog::countTakesNeedingThumbnail(std::int64_t afterTakeId, int examine, std::int64_t* count, std::int64_t* lastTakeId, bool* done)
{
    *count = 0;
    *lastTakeId = afterTakeId;
    *done = false;
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    // The window limits the takes looked at, not the matches, so a table whose takes nearly all
    // have thumbnails still costs only examine rows per call.
    Statement select(_db, "SELECT COUNT(*), COALESCE(SUM(w.needs), 0), MAX(w.id) FROM ("
                          "SELECT t.id AS id, (t.latest_version >= 1 "
                          "AND NOT EXISTS (SELECT 1 FROM thumbnails th WHERE th.image_id = t.image_id AND th.take_id = t.id AND th.long_edge = ?2)) AS needs "
                          "FROM takes t WHERE t.id > ?1 ORDER BY t.id LIMIT ?3) w");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, afterTakeId);
    select.bindInt(2, kTakeThumbnailLongEdge);
    select.bindInt(3, examine);
    if (select.step()) {
        const std::int64_t examined = select.columnInt(0);
        *count = select.columnInt(1);
        if (examined > 0) {
            *lastTakeId = select.columnInt(2);
        }
        *done = examined < examine;
    }
    return select.error();
}

std::string
PhotoCatalog::dropTakeThumbnails(const std::vector<std::pair<std::int64_t, std::int64_t>>& takes)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement dropTake(_db, "DELETE FROM thumbnails WHERE image_id = ?1 AND take_id = ?2");
    Statement dropImageTakes(_db, "DELETE FROM thumbnails WHERE image_id = ?1 AND take_id > 0");
    if (!dropTake.ok() || !dropImageTakes.ok()) {
        return "Cannot edit the photo catalog: " + (dropTake.ok() ? dropImageTakes.error() : dropTake.error());
    }
    Transaction tx(_db);
    std::string txError = tx.begin();
    if (!txError.empty()) {
        return txError;
    }
    for (const std::pair<std::int64_t, std::int64_t>& take : takes) {
        Statement& drop = take.second > 0 ? dropTake : dropImageTakes;
        drop.bindInt(1, take.first);
        if (take.second > 0) {
            drop.bindInt(2, take.second);
        }
        drop.step();
        if (!drop.error().empty()) {
            return "Cannot edit the photo catalog: " + drop.error();
        }
        drop.reset();
    }
    return tx.commit();
}

std::string
PhotoCatalog::storeThumbnail(std::int64_t imageId, std::int64_t takeId, int longEdge, const std::string& sourceKey, const std::string& bytes)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return "The photo catalog is not open";
    }
    Statement store(_db, "INSERT OR REPLACE INTO thumbnails (image_id, take_id, long_edge, source_key, data) VALUES (?1, ?2, ?3, ?4, ?5)");
    if (!store.ok()) {
        return "Cannot edit the photo catalog: " + store.error();
    }
    store.bindInt(1, imageId);
    store.bindInt(2, takeId);
    store.bindInt(3, longEdge);
    store.bindText(4, sourceKey);
    store.bindBlob(5, bytes.data(), static_cast<int>(bytes.size()));
    store.step();
    return store.error();
}

namespace {

template <class S>
bool
bindFragment(S& s, const PhotoSqlFragment& fragment)
{
    int index = 1;
    for (const PhotoSqlFragment::Param& param : fragment.params) {
        const bool ok = std::holds_alternative<std::int64_t>(param) ? s.bindInt(index, std::get<std::int64_t>(param))
                                                                    : s.bindText(index, std::get<std::string>(param));
        if (!ok) {
            return false;
        }
        ++index;
    }
    return true;
}

bool
isBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n\f\v") == std::string::npos;
}

const char* const kNotOpenText = "The photo catalog is not open";

} // namespace

std::string
PhotoCatalog::collectUnknownKeywords(const PhotoFilter& filter, std::set<std::string>* unknown)
{
    if (filter.keywords.empty()) {
        return std::string();
    }
    KeywordLinker linker(_db);
    if (!linker.ok()) {
        return "Cannot read the photo catalog: " + linker.error();
    }
    for (const std::string& path : filter.keywords) {
        std::int64_t leaf = 0;
        const std::string error = linker.resolvePath(path, false, &leaf, nullptr);
        if (!error.empty()) {
            return error;
        }
        if (leaf == 0) {
            unknown->insert(path);
        }
    }
    return std::string();
}

std::string
PhotoCatalog::collectionCondition(std::int64_t id, PhotoSqlFragment* condition, std::set<std::string>* unknown, std::set<std::int64_t>* covered, bool* found)
{
    *found = false;
    struct Node {
        std::int64_t parent = 0;
        CollectionKind kind = CollectionKind::eManual;
        std::string smartQuery;
    };
    std::map<std::int64_t, Node> nodes;
    std::multimap<std::int64_t, std::int64_t> children;
    Statement select(_db, "SELECT id, COALESCE(parent_id, 0), kind, COALESCE(smart_query, '') FROM collections");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    while (select.step()) {
        Node node;
        node.parent = select.columnInt(1);
        node.kind = static_cast<CollectionKind>(select.columnInt(2));
        node.smartQuery = select.columnText(3);
        nodes[select.columnInt(0)] = node;
        children.emplace(node.parent, select.columnInt(0));
    }
    if (!select.error().empty()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    if (nodes.find(id) == nodes.end()) {
        return std::string();
    }
    *found = true;

    std::vector<std::int64_t> manual;
    std::vector<PhotoSqlFragment> smart;
    std::set<std::int64_t>& visited = *covered;
    visited.clear();
    std::vector<std::int64_t> pending { id };
    while (!pending.empty()) {
        const std::int64_t current = pending.back();
        pending.pop_back();
        if (!visited.insert(current).second) {
            continue;
        }
        const Node& node = nodes[current];
        if (node.kind == CollectionKind::eManual) {
            manual.push_back(current);
        } else if (node.kind == CollectionKind::eSmart) {
            PhotoFilter filter;
            std::string error = PhotoFilter::fromJson(node.smartQuery, &filter);
            if (!error.empty()) {
                return "Smart collection " + std::to_string(current) + " has an unreadable filter: " + error;
            }
            error = collectUnknownKeywords(filter, unknown);
            if (!error.empty()) {
                return error;
            }
            smart.push_back(filter.condition());
        } else {
            const auto range = children.equal_range(current);
            for (auto it = range.first; it != range.second; ++it) {
                pending.push_back(it->second);
            }
        }
    }

    std::vector<PhotoSqlFragment> parts;
    if (!manual.empty()) {
        parts.push_back(PhotoFilter::membershipCondition(manual));
    }
    parts.insert(parts.end(), smart.begin(), smart.end());
    PhotoSqlFragment out;
    if (parts.empty()) {
        out.sql = "0";
    }
    for (std::size_t n = 0; n < parts.size(); ++n) {
        out.sql += n == 0 ? "(" : " OR (";
        out.append(parts[n]);
        out.sql += ")";
    }
    *condition = std::move(out);
    return std::string();
}

std::string
PhotoCatalog::queryImages(const PhotoFilter& filter, const QueryScope& scope, std::vector<ImageRow>* rows, QueryInfo* info)
{
    rows->clear();
    if (info) {
        *info = QueryInfo();
    }
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    std::set<std::string> unknown;
    std::set<std::int64_t> covered;
    std::string error = collectUnknownKeywords(filter, &unknown);
    if (!error.empty()) {
        return error;
    }
    PhotoSqlFragment scopeCondition;
    switch (scope.kind) {
    case QueryScope::Kind::eCatalog:
        break;
    case QueryScope::Kind::eFolder:
        scopeCondition = PhotoFilter::folderCondition(scope.id, scope.includeSubfolders);
        break;
    case QueryScope::Kind::eCollection: {
        bool found = false;
        error = collectionCondition(scope.id, &scopeCondition, &unknown, &covered, &found);
        if (!error.empty()) {
            return error;
        }
        if (!found) {
            return "No collection with id " + std::to_string(scope.id);
        }
        break;
    }
    }
    const PhotoSqlFragment query = filter.buildQuery(kImageRowSelect, scopeCondition, kImageRowOrder);
    Statement select(_db, query.sql.c_str());
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    if (!bindFragment(select, query)) {
        return lastError("Cannot read the photo catalog");
    }
    while (select.step()) {
        rows->push_back(readImageRow(select));
    }
    if (!select.error().empty()) {
        rows->clear();
        return select.error();
    }
    if (info) {
        info->unknownKeywords.assign(unknown.begin(), unknown.end());
        info->collections.assign(covered.begin(), covered.end());
    }
    return std::string();
}

std::string
PhotoCatalog::deleteKeyword(const std::string& path)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    KeywordLinker linker(_db);
    if (!linker.ok()) {
        return "Cannot edit the photo catalog: " + linker.error();
    }
    std::int64_t leaf = 0;
    std::string error = linker.resolvePath(path, false, &leaf, nullptr);
    if (!error.empty()) {
        return error;
    }
    if (leaf == 0) {
        return "No keyword " + path;
    }
    Statement affected(_db, "WITH RECURSIVE d(id) AS (SELECT ?1 UNION SELECT k.id FROM keywords k JOIN d ON k.parent_id = d.id) "
                            "SELECT DISTINCT image_id FROM image_keywords WHERE keyword_id IN (SELECT id FROM d) ORDER BY image_id");
    Statement remove(_db, "DELETE FROM keywords WHERE id = ?1");
    if (!affected.ok() || !remove.ok()) {
        return "Cannot edit the photo catalog: " + (!affected.ok() ? affected.error() : remove.error());
    }
    Transaction tx(_db);
    error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    Change change;
    change.kind = ItemKind::eImage;
    change.fields = eFieldKeywords;
    affected.bindInt(1, leaf);
    while (affected.step()) {
        change.ids.push_back(affected.columnInt(0));
    }
    if (!affected.error().empty()) {
        return "Cannot read the photo catalog: " + affected.error();
    }
    // The foreign keys cascade the delete to the keywords below and to image_keywords.
    remove.bindInt(1, leaf);
    remove.step();
    if (!remove.error().empty()) {
        return "Cannot delete keyword " + path + ": " + remove.error();
    }
    error = tx.commit();
    if (!error.empty()) {
        return error;
    }
    lease.release();
    notifySubscribers(change);
    return std::string();
}

std::string
PhotoCatalog::imageCountUnderKeyword(const std::string& path, int* count)
{
    *count = 0;
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    KeywordLinker linker(_db);
    if (!linker.ok()) {
        return "Cannot read the photo catalog: " + linker.error();
    }
    std::int64_t leaf = 0;
    std::string error = linker.resolvePath(path, false, &leaf, nullptr);
    if (!error.empty() || leaf == 0) {
        return error;
    }
    Statement select(_db, "WITH RECURSIVE d(id) AS (SELECT ?1 UNION SELECT k.id FROM keywords k JOIN d ON k.parent_id = d.id) "
                          "SELECT count(DISTINCT image_id) FROM image_keywords WHERE keyword_id IN (SELECT id FROM d)");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, leaf);
    if (select.step()) {
        *count = static_cast<int>(select.columnInt(0));
    }
    return select.error();
}

namespace {

// SQLite's default limit on bound parameters is far above this; chunks keep each query short.
constexpr std::size_t kIdChunk = 500;

std::string
placeholders(std::size_t count)
{
    std::string out;
    for (std::size_t i = 0; i < count; ++i) {
        out += i == 0 ? "?" : ",?";
    }
    return out;
}

std::string
trimmed(const std::string& s)
{
    const std::size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return std::string();
    }
    const std::size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

/// "Places||Paris|" as "Places|Paris": the form listKeywords gives and filters store.
std::string
canonicalKeywordPath(const std::string& path)
{
    std::string out;
    std::size_t pos = 0;
    while (pos <= path.size()) {
        std::size_t end = path.find('|', pos);
        if (end == std::string::npos) {
            end = path.size();
        }
        if (end > pos) {
            out += (out.empty() ? "" : "|") + path.substr(pos, end - pos);
        }
        pos = end + 1;
    }
    return out;
}

void
appendUnique(std::vector<std::int64_t>* ids, const std::vector<std::int64_t>& more)
{
    std::set<std::int64_t> seen(ids->begin(), ids->end());
    for (std::int64_t id : more) {
        if (seen.insert(id).second) {
            ids->push_back(id);
        }
    }
}

} // namespace

std::string
PhotoCatalog::imagesOfTakes(const std::vector<std::int64_t>& takeIds, std::vector<std::int64_t>* imageIds)
{
    if (takeIds.empty()) {
        return std::string();
    }
    Statement select(_db, "SELECT image_id FROM takes WHERE id = ?1");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    std::vector<std::int64_t> found;
    for (std::int64_t id : uniqueIds(takeIds)) {
        select.reset();
        select.bindInt(1, id);
        if (!select.step()) {
            return select.error().empty() ? "No take with id " + std::to_string(id) : select.error();
        }
        found.push_back(select.columnInt(0));
    }
    appendUnique(imageIds, found);
    return std::string();
}

std::string
PhotoCatalog::keywordsOfImage(std::int64_t imageId, std::vector<std::string>* paths)
{
    paths->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    Statement select(_db, "WITH RECURSIVE up(next, path) AS ("
                          " SELECT k.parent_id, k.name FROM image_keywords ik JOIN keywords k ON k.id = ik.keyword_id WHERE ik.image_id = ?1"
                          " UNION ALL SELECT k.parent_id, k.name || '|' || up.path FROM up JOIN keywords k ON k.id = up.next)"
                          " SELECT path FROM up WHERE next IS NULL ORDER BY path");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, imageId);
    while (select.step()) {
        paths->push_back(select.columnText(0));
    }
    return select.error();
}

std::string
PhotoCatalog::keywordImageCounts(std::map<std::int64_t, int>* counts)
{
    counts->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    Statement select(_db, "SELECT keyword_id, count(*) FROM image_keywords GROUP BY keyword_id");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    while (select.step()) {
        (*counts)[select.columnInt(0)] = static_cast<int>(select.columnInt(1));
    }
    return select.error();
}

std::string
PhotoCatalog::keywordUsage(const std::vector<std::int64_t>& imageIds, std::map<std::int64_t, int>* counts)
{
    counts->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    const std::vector<std::int64_t> ids = uniqueIds(imageIds);
    for (std::size_t start = 0; start < ids.size(); start += kIdChunk) {
        const std::size_t n = std::min(kIdChunk, ids.size() - start);
        const std::string sql = "SELECT keyword_id, count(*) FROM image_keywords WHERE image_id IN (" + placeholders(n) + ") GROUP BY keyword_id";
        Statement select(_db, sql.c_str());
        if (!select.ok()) {
            return "Cannot read the photo catalog: " + select.error();
        }
        for (std::size_t i = 0; i < n; ++i) {
            select.bindInt(static_cast<int>(i + 1), ids[start + i]);
        }
        while (select.step()) {
            (*counts)[select.columnInt(0)] += static_cast<int>(select.columnInt(1));
        }
        if (!select.error().empty()) {
            return select.error();
        }
    }
    return std::string();
}

std::string
PhotoCatalog::imageDetails(const std::vector<std::int64_t>& imageIds, std::vector<ImageDetails>* rows)
{
    rows->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    const std::vector<std::int64_t> ids = uniqueIds(imageIds);
    std::map<std::int64_t, ImageDetails> byId;
    for (std::size_t start = 0; start < ids.size(); start += kIdChunk) {
        const std::size_t n = std::min(kIdChunk, ids.size() - start);
        const std::string sql = "SELECT i.id, f.path, i.filename, i.capture_time, " + PhotoFilter::cameraNameSql("i")
            + ", i.lens, COALESCE(i.iso, 0), COALESCE(i.aperture, 0), COALESCE(i.shutter, 0), COALESCE(i.focal, 0),"
              " i.width, i.height, i.rating, i.pick, i.label, i.title, i.caption"
              " FROM images i JOIN folders f ON f.id = i.folder_id WHERE i.id IN ("
            + placeholders(n) + ")";
        Statement select(_db, sql.c_str());
        if (!select.ok()) {
            return "Cannot read the photo catalog: " + select.error();
        }
        for (std::size_t i = 0; i < n; ++i) {
            select.bindInt(static_cast<int>(i + 1), ids[start + i]);
        }
        while (select.step()) {
            ImageDetails d;
            d.id = select.columnInt(0);
            d.folder = select.columnText(1);
            d.filename = select.columnText(2);
            d.captureTime = select.columnText(3);
            d.camera = select.columnText(4);
            d.lens = select.columnText(5);
            d.iso = static_cast<int>(select.columnInt(6));
            d.aperture = select.columnDouble(7);
            d.shutter = select.columnDouble(8);
            d.focal = select.columnDouble(9);
            d.width = static_cast<int>(select.columnInt(10));
            d.height = static_cast<int>(select.columnInt(11));
            d.rating = static_cast<int>(select.columnInt(12));
            d.pick = static_cast<int>(select.columnInt(13));
            d.label = static_cast<PhotoColorLabel>(select.columnInt(14));
            d.title = select.columnText(15);
            d.caption = select.columnText(16);
            byId[d.id] = std::move(d);
        }
        if (!select.error().empty()) {
            return select.error();
        }
    }
    rows->reserve(byId.size());
    for (std::int64_t id : ids) {
        auto it = byId.find(id);
        if (it != byId.end()) {
            rows->push_back(std::move(it->second));
        }
    }
    return std::string();
}

std::string
PhotoCatalog::takeRows(const std::vector<std::int64_t>& takeIds, std::vector<TakeRow>* rows)
{
    rows->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    const std::vector<std::int64_t> ids = uniqueIds(takeIds);
    std::map<std::int64_t, TakeRow> byId;
    for (std::size_t start = 0; start < ids.size(); start += kIdChunk) {
        const std::size_t n = std::min(kIdChunk, ids.size() - start);
        const std::string sql = "SELECT id, image_id, name, latest_version, rating, pick, label FROM takes WHERE id IN (" + placeholders(n) + ")";
        Statement select(_db, sql.c_str());
        if (!select.ok()) {
            return "Cannot read the photo catalog: " + select.error();
        }
        for (std::size_t i = 0; i < n; ++i) {
            select.bindInt(static_cast<int>(i + 1), ids[start + i]);
        }
        while (select.step()) {
            TakeRow t;
            t.id = select.columnInt(0);
            t.imageId = select.columnInt(1);
            t.name = select.columnText(2);
            t.latestVersion = static_cast<int>(select.columnInt(3));
            t.rating = static_cast<int>(select.columnInt(4));
            t.pick = static_cast<int>(select.columnInt(5));
            t.label = static_cast<PhotoColorLabel>(select.columnInt(6));
            byId[t.id] = t;
        }
        if (!select.error().empty()) {
            return select.error();
        }
    }
    for (std::int64_t id : ids) {
        const auto it = byId.find(id);
        if (it != byId.end()) {
            rows->push_back(it->second);
        }
    }
    return std::string();
}

std::string
PhotoCatalog::metadataOf(ItemKind kind, std::int64_t id, MetadataFields* fields, bool* found)
{
    *fields = MetadataFields();
    *found = false;
    if (kind == ItemKind::eCollection) {
        return "Collections have no metadata";
    }
    std::int64_t imageId = id;
    {
        Lease lease(*this);
        if (!lease.ok()) {
            return std::string(kCatalogBusyText);
        }
        if (!_db) {
            return kNotOpenText;
        }
        Statement own(_db, kind == ItemKind::eImage ? "SELECT rating, pick, label, id FROM images WHERE id = ?1" : "SELECT rating, pick, label, image_id FROM takes WHERE id = ?1");
        Statement text(_db, "SELECT title, caption FROM images WHERE id = ?1");
        if (!own.ok() || !text.ok()) {
            return "Cannot read the photo catalog: " + (!own.ok() ? own.error() : text.error());
        }
        own.bindInt(1, id);
        if (!own.step()) {
            return own.error();
        }
        fields->rating = static_cast<int>(own.columnInt(0));
        fields->pick = static_cast<int>(own.columnInt(1));
        fields->label = static_cast<PhotoColorLabel>(own.columnInt(2));
        imageId = own.columnInt(3);
        text.bindInt(1, imageId);
        if (!text.step()) {
            return text.error();
        }
        fields->title = text.columnText(0);
        fields->caption = text.columnText(1);
    }
    const std::string error = keywordsOfImage(imageId, &fields->keywords);
    if (!error.empty()) {
        *fields = MetadataFields();
        return error;
    }
    *found = true;
    return std::string();
}

std::string
PhotoCatalog::applyMetadata(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const MetadataFields& fields, unsigned mask)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    return applyMetadata(imageIds, takeIds, fields, mask, lease);
}

std::string
PhotoCatalog::applyMetadata(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const MetadataFields& fields, unsigned mask,
                            ImportLease& lease)
{
    const unsigned ownFields = eFieldRating | eFieldPick | eFieldLabel;
    const unsigned imageFields = eFieldTitle | eFieldCaption | eFieldKeywords;
    mask &= ownFields | imageFields;
    if ((mask & eFieldRating) && (fields.rating < 0 || fields.rating > 5)) {
        return "A rating is 0 to 5, not " + std::to_string(fields.rating);
    }
    if ((mask & eFieldPick) && (fields.pick < -1 || fields.pick > 1)) {
        return "A pick is -1 (rejected), 0 or 1 (picked), not " + std::to_string(fields.pick);
    }
    const int label = static_cast<int>(fields.label);
    if ((mask & eFieldLabel) && (label < static_cast<int>(PhotoColorLabel::eNone) || label > static_cast<int>(PhotoColorLabel::ePurple))) {
        return "Unknown colour label " + std::to_string(label);
    }
    if (mask & eFieldKeywords) {
        for (const std::string& path : fields.keywords) {
            if (path.find_first_not_of('|') == std::string::npos) {
                return "A keyword path needs at least one non-empty level";
            }
        }
    }
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    if (mask == 0 || (imageIds.empty() && takeIds.empty())) {
        return std::string();
    }
    Transaction tx(_db);
    std::string error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    const std::vector<std::int64_t> images = uniqueIds(imageIds);
    const std::vector<std::int64_t> takes = uniqueIds(takeIds);
    std::vector<Change> changes;
    if (mask & ownFields) {
        for (ItemKind kind : { ItemKind::eImage, ItemKind::eTake }) {
            const std::vector<std::int64_t>& ids = kind == ItemKind::eImage ? images : takes;
            if (ids.empty()) {
                continue;
            }
            const std::string sql = std::string("UPDATE ") + (kind == ItemKind::eImage ? "images" : "takes")
                + " SET rating = CASE WHEN ?1 THEN ?2 ELSE rating END, pick = CASE WHEN ?3 THEN ?4 ELSE pick END,"
                  " label = CASE WHEN ?5 THEN ?6 ELSE label END WHERE id = ?7";
            Statement update(_db, sql.c_str());
            if (!update.ok()) {
                return "Cannot edit the photo catalog: " + update.error();
            }
            for (std::int64_t id : ids) {
                update.reset();
                update.bindInt(1, (mask & eFieldRating) ? 1 : 0);
                update.bindInt(2, fields.rating);
                update.bindInt(3, (mask & eFieldPick) ? 1 : 0);
                update.bindInt(4, fields.pick);
                update.bindInt(5, (mask & eFieldLabel) ? 1 : 0);
                update.bindInt(6, label);
                update.bindInt(7, id);
                update.step();
                if (!update.error().empty()) {
                    return std::string("Cannot edit ") + kindName(kind) + " " + std::to_string(id) + ": " + update.error();
                }
                if (sqlite3_changes(_db) != 1) {
                    return std::string("No ") + kindName(kind) + " with id " + std::to_string(id);
                }
            }
            Change change;
            change.kind = kind;
            change.ids = ids;
            change.fields = mask & ownFields;
            changes.push_back(std::move(change));
        }
    }
    if (mask & imageFields) {
        std::vector<std::int64_t> targets = images;
        error = imagesOfTakes(takes, &targets);
        if (!error.empty()) {
            return error;
        }
        Statement update(_db, "UPDATE images SET title = CASE WHEN ?1 THEN ?2 ELSE title END,"
                              " caption = CASE WHEN ?3 THEN ?4 ELSE caption END WHERE id = ?5");
        Statement clearAll(_db, "DELETE FROM image_keywords WHERE image_id = ?1");
        KeywordLinker linker(_db);
        if (!update.ok() || !clearAll.ok() || !linker.ok()) {
            return "Cannot edit the photo catalog: " + (!update.ok() ? update.error() : (!clearAll.ok() ? clearAll.error() : linker.error()));
        }
        for (std::int64_t id : targets) {
            update.reset();
            update.bindInt(1, (mask & eFieldTitle) ? 1 : 0);
            update.bindText(2, fields.title);
            update.bindInt(3, (mask & eFieldCaption) ? 1 : 0);
            update.bindText(4, fields.caption);
            update.bindInt(5, id);
            update.step();
            if (!update.error().empty()) {
                return "Cannot edit image " + std::to_string(id) + ": " + update.error();
            }
            if (sqlite3_changes(_db) != 1) {
                return "No image with id " + std::to_string(id);
            }
            if (!(mask & eFieldKeywords)) {
                continue;
            }
            clearAll.reset();
            clearAll.bindInt(1, id);
            clearAll.step();
            if (!clearAll.error().empty()) {
                return "Cannot clear keywords of image " + std::to_string(id) + ": " + clearAll.error();
            }
            for (const std::string& path : fields.keywords) {
                std::int64_t leaf = 0;
                error = linker.resolvePath(path, true, &leaf, nullptr);
                if (error.empty() && leaf != 0) {
                    error = linker.link(id, leaf);
                }
                if (!error.empty()) {
                    return error;
                }
            }
        }
        const unsigned bits = mask & imageFields;
        bool merged = false;
        for (Change& change : changes) {
            if (change.kind == ItemKind::eImage && change.ids == targets) {
                change.fields |= bits;
                merged = true;
            }
        }
        if (!merged) {
            Change change;
            change.kind = ItemKind::eImage;
            change.ids = targets;
            change.fields = bits;
            changes.push_back(std::move(change));
        }
    }
    error = tx.commit();
    if (!error.empty()) {
        return error;
    }
    lease.release();
    for (const Change& change : changes) {
        notify(change);
    }
    return std::string();
}

std::string
PhotoCatalog::imagesUnderKeyword(std::int64_t keywordId, std::vector<std::int64_t>* imageIds)
{
    Statement affected(_db, "WITH RECURSIVE d(id) AS (SELECT ?1 UNION SELECT k.id FROM keywords k JOIN d ON k.parent_id = d.id) "
                            "SELECT DISTINCT image_id FROM image_keywords WHERE keyword_id IN (SELECT id FROM d) ORDER BY image_id");
    if (!affected.ok()) {
        return "Cannot read the photo catalog: " + affected.error();
    }
    affected.bindInt(1, keywordId);
    while (affected.step()) {
        imageIds->push_back(affected.columnInt(0));
    }
    return affected.error();
}

std::string
PhotoCatalog::rewriteSmartKeywords(const std::string& from, const std::string& to, std::vector<std::int64_t>* changed)
{
    Statement select(_db, "SELECT id, smart_query FROM collections WHERE kind = 2 AND smart_query IS NOT NULL");
    Statement update(_db, "UPDATE collections SET smart_query = ?1 WHERE id = ?2");
    if (!select.ok() || !update.ok()) {
        return "Cannot edit the photo catalog: " + (!select.ok() ? select.error() : update.error());
    }
    std::vector<std::pair<std::int64_t, std::string>> rewritten;
    while (select.step()) {
        PhotoFilter filter;
        if (!PhotoFilter::fromJson(select.columnText(1), &filter).empty()) {
            continue;
        }
        bool touched = false;
        std::vector<std::string> paths;
        std::set<std::string> seen;
        for (const std::string& stored : filter.keywords) {
            std::string path = canonicalKeywordPath(stored);
            if (path == from) {
                path = to;
                touched = true;
            } else if (path.size() > from.size() && path.compare(0, from.size(), from) == 0 && path[from.size()] == '|') {
                path = to + path.substr(from.size());
                touched = true;
            } else {
                path = stored;
            }
            if (seen.insert(path).second) {
                paths.push_back(path);
            }
        }
        if (touched) {
            filter.keywords = paths;
            rewritten.emplace_back(select.columnInt(0), filter.toJson());
        }
    }
    if (!select.error().empty()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    for (const auto& entry : rewritten) {
        update.reset();
        update.bindText(1, entry.second);
        update.bindInt(2, entry.first);
        update.step();
        if (!update.error().empty()) {
            return "Cannot update smart collection " + std::to_string(entry.first) + ": " + update.error();
        }
        changed->push_back(entry.first);
    }
    return std::string();
}

std::string
PhotoCatalog::editKeywordTree(const std::function<std::string(std::vector<std::int64_t>* images, std::vector<std::int64_t>* collections)>& edit)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    Transaction tx(_db);
    std::string error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    Change images;
    images.kind = ItemKind::eImage;
    images.fields = eFieldKeywords;
    Change collections;
    collections.kind = ItemKind::eCollection;
    collections.fields = eFieldCollections;
    const int changesBefore = sqlite3_total_changes(_db);
    error = edit(&images.ids, &collections.ids);
    if (!error.empty()) {
        return error;
    }
    const bool changed = sqlite3_total_changes(_db) != changesBefore;
    error = tx.commit();
    if (!error.empty()) {
        return error;
    }
    lease.release();
    if (!changed) {
        return std::string();
    }
    images.ids = uniqueIds(images.ids);
    std::sort(images.ids.begin(), images.ids.end());
    notifySubscribers(images);
    notify(collections);
    return std::string();
}

std::string
PhotoCatalog::createKeyword(const std::string& path)
{
    if (path.find_first_not_of('|') == std::string::npos) {
        return "A keyword path needs at least one non-empty level";
    }
    return editKeywordTree([&](std::vector<std::int64_t>*, std::vector<std::int64_t>*) -> std::string {
        KeywordLinker linker(_db);
        if (!linker.ok()) {
            return "Cannot edit the photo catalog: " + linker.error();
        }
        std::int64_t leaf = 0;
        return linker.resolvePath(path, true, &leaf, nullptr);
    });
}

std::string
PhotoCatalog::renameKeyword(const std::string& path, const std::string& newName)
{
    const std::string name = trimmed(newName);
    if (name.empty()) {
        return "A keyword needs a name";
    }
    if (name.find('|') != std::string::npos) {
        return "A keyword name cannot contain \"|\"";
    }
    return editKeywordTree([&](std::vector<std::int64_t>* images, std::vector<std::int64_t>* collections) -> std::string {
        KeywordLinker linker(_db);
        if (!linker.ok()) {
            return "Cannot edit the photo catalog: " + linker.error();
        }
        std::int64_t leaf = 0;
        std::string e = linker.resolvePath(path, false, &leaf, nullptr);
        if (!e.empty()) {
            return e;
        }
        if (leaf == 0) {
            return "No keyword " + path;
        }
        Statement info(_db, "SELECT COALESCE(parent_id, 0), name FROM keywords WHERE id = ?1");
        Statement clash(_db, "SELECT 1 FROM keywords WHERE COALESCE(parent_id, 0) = ?1 AND name = ?2 AND id <> ?3");
        Statement update(_db, "UPDATE keywords SET name = ?1 WHERE id = ?2");
        if (!info.ok() || !clash.ok() || !update.ok()) {
            return "Cannot edit the photo catalog: " + (!info.ok() ? info.error() : (!clash.ok() ? clash.error() : update.error()));
        }
        info.bindInt(1, leaf);
        if (!info.step()) {
            return "Cannot read keyword " + path + ": " + info.error();
        }
        const std::int64_t parent = info.columnInt(0);
        if (info.columnText(1) == name) {
            return std::string();
        }
        clash.bindInt(1, parent);
        clash.bindText(2, name);
        clash.bindInt(3, leaf);
        if (clash.step()) {
            return "There is already a keyword named \"" + name + "\" there; merge the two instead";
        }
        if (!clash.error().empty()) {
            return clash.error();
        }
        update.bindText(1, name);
        update.bindInt(2, leaf);
        update.step();
        if (!update.error().empty()) {
            return "Cannot rename keyword " + path + ": " + update.error();
        }
        e = imagesUnderKeyword(leaf, images);
        if (!e.empty()) {
            return e;
        }
        const std::string from = canonicalKeywordPath(path);
        const std::size_t cut = from.rfind('|');
        const std::string to = cut == std::string::npos ? name : from.substr(0, cut + 1) + name;
        return rewriteSmartKeywords(from, to, collections);
    });
}

std::string
PhotoCatalog::moveKeyword(const std::string& path, const std::string& newParentPath)
{
    return editKeywordTree([&](std::vector<std::int64_t>* images, std::vector<std::int64_t>* collections) -> std::string {
        KeywordLinker linker(_db);
        if (!linker.ok()) {
            return "Cannot edit the photo catalog: " + linker.error();
        }
        std::int64_t leaf = 0;
        std::string e = linker.resolvePath(path, false, &leaf, nullptr);
        if (!e.empty()) {
            return e;
        }
        if (leaf == 0) {
            return "No keyword " + path;
        }
        const std::string parentPath = canonicalKeywordPath(newParentPath);
        std::int64_t newParent = 0;
        if (!parentPath.empty()) {
            e = linker.resolvePath(parentPath, false, &newParent, nullptr);
            if (!e.empty()) {
                return e;
            }
            if (newParent == 0) {
                return "No keyword " + newParentPath;
            }
        }
        Statement info(_db, "SELECT COALESCE(parent_id, 0), name FROM keywords WHERE id = ?1");
        Statement clash(_db, "SELECT 1 FROM keywords WHERE COALESCE(parent_id, 0) = ?1 AND name = ?2 AND id <> ?3");
        Statement update(_db, "UPDATE keywords SET parent_id = ?1 WHERE id = ?2");
        if (!info.ok() || !clash.ok() || !update.ok()) {
            return "Cannot edit the photo catalog: " + (!info.ok() ? info.error() : (!clash.ok() ? clash.error() : update.error()));
        }
        info.bindInt(1, leaf);
        if (!info.step()) {
            return "Cannot read keyword " + path + ": " + info.error();
        }
        const std::int64_t oldParent = info.columnInt(0);
        const std::string name = info.columnText(1);
        if (oldParent == newParent) {
            return std::string();
        }
        for (std::int64_t up = newParent; up != 0;) {
            if (up == leaf) {
                return "Cannot move \"" + name + "\" into itself";
            }
            info.reset();
            info.bindInt(1, up);
            if (!info.step()) {
                if (!info.error().empty()) {
                    return info.error();
                }
                break;
            }
            up = info.columnInt(0);
        }
        clash.bindInt(1, newParent);
        clash.bindText(2, name);
        clash.bindInt(3, leaf);
        if (clash.step()) {
            return "There is already a keyword named \"" + name + "\" there; merge the two instead";
        }
        if (!clash.error().empty()) {
            return clash.error();
        }
        if (newParent == 0) {
            update.bindNull(1);
        } else {
            update.bindInt(1, newParent);
        }
        update.bindInt(2, leaf);
        update.step();
        if (!update.error().empty()) {
            return "Cannot move keyword " + path + ": " + update.error();
        }
        e = imagesUnderKeyword(leaf, images);
        if (!e.empty()) {
            return e;
        }
        return rewriteSmartKeywords(canonicalKeywordPath(path), parentPath.empty() ? name : parentPath + "|" + name, collections);
    });
}

std::string
PhotoCatalog::mergeKeywordRows(std::int64_t source, std::int64_t target)
{
    Statement links(_db, "INSERT OR IGNORE INTO image_keywords (image_id, keyword_id) SELECT image_id, ?2 FROM image_keywords WHERE keyword_id = ?1");
    // A unique name nothing else can hold, so the source never matches a child of the target.
    Statement park(_db, "UPDATE keywords SET name = char(1) || id WHERE id = ?1");
    Statement children(_db, "SELECT id, name FROM keywords WHERE parent_id = ?1");
    Statement sibling(_db, "SELECT id FROM keywords WHERE COALESCE(parent_id, 0) = ?1 AND name = ?2");
    Statement reparent(_db, "UPDATE keywords SET parent_id = ?1 WHERE id = ?2");
    Statement remove(_db, "DELETE FROM keywords WHERE id = ?1");
    for (const Statement* s : { &links, &park, &children, &sibling, &reparent, &remove }) {
        if (!s->ok()) {
            return "Cannot edit the photo catalog: " + s->error();
        }
    }
    links.bindInt(1, source);
    links.bindInt(2, target);
    links.step();
    if (!links.error().empty()) {
        return "Cannot merge keywords: " + links.error();
    }
    park.bindInt(1, source);
    park.step();
    if (!park.error().empty()) {
        return "Cannot merge keywords: " + park.error();
    }
    std::vector<std::pair<std::int64_t, std::string>> kids;
    children.bindInt(1, source);
    while (children.step()) {
        kids.emplace_back(children.columnInt(0), children.columnText(1));
    }
    if (!children.error().empty()) {
        return children.error();
    }
    for (const auto& kid : kids) {
        sibling.reset();
        sibling.bindInt(1, target);
        sibling.bindText(2, kid.second);
        std::int64_t same = 0;
        if (sibling.step()) {
            same = sibling.columnInt(0);
        } else if (!sibling.error().empty()) {
            return sibling.error();
        }
        std::string e;
        if (same != 0) {
            e = mergeKeywordRows(kid.first, same);
        } else {
            reparent.reset();
            reparent.bindInt(1, target);
            reparent.bindInt(2, kid.first);
            reparent.step();
            e = reparent.error();
        }
        if (!e.empty()) {
            return e;
        }
    }
    remove.bindInt(1, source);
    remove.step();
    return remove.error();
}

std::string
PhotoCatalog::mergeKeyword(const std::string& path, const std::string& intoPath)
{
    return editKeywordTree([&](std::vector<std::int64_t>* images, std::vector<std::int64_t>* collections) -> std::string {
        KeywordLinker linker(_db);
        if (!linker.ok()) {
            return "Cannot edit the photo catalog: " + linker.error();
        }
        std::int64_t source = 0;
        std::int64_t target = 0;
        std::string e = linker.resolvePath(path, false, &source, nullptr);
        if (e.empty()) {
            e = linker.resolvePath(intoPath, false, &target, nullptr);
        }
        if (!e.empty()) {
            return e;
        }
        if (source == 0) {
            return "No keyword " + path;
        }
        if (target == 0) {
            return "No keyword " + intoPath;
        }
        Statement parentOf(_db, "SELECT COALESCE(parent_id, 0) FROM keywords WHERE id = ?1");
        if (!parentOf.ok()) {
            return "Cannot read the photo catalog: " + parentOf.error();
        }
        for (std::int64_t up = target; up != 0;) {
            if (up == source) {
                return "Cannot merge a keyword into itself or a keyword below it";
            }
            parentOf.reset();
            parentOf.bindInt(1, up);
            if (!parentOf.step()) {
                if (!parentOf.error().empty()) {
                    return parentOf.error();
                }
                break;
            }
            up = parentOf.columnInt(0);
        }
        e = imagesUnderKeyword(source, images);
        if (!e.empty()) {
            return e;
        }
        e = mergeKeywordRows(source, target);
        if (!e.empty()) {
            return e;
        }
        return rewriteSmartKeywords(canonicalKeywordPath(path), canonicalKeywordPath(intoPath), collections);
    });
}

std::string
PhotoCatalog::editCollections(const std::function<std::string(Change*)>& edit)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    Transaction tx(_db);
    std::string error = tx.begin();
    if (!error.empty()) {
        return error;
    }
    Change change;
    change.kind = ItemKind::eCollection;
    error = edit(&change);
    if (!error.empty()) {
        return error;
    }
    error = tx.commit();
    if (!error.empty()) {
        return error;
    }
    lease.release();
    notify(change);
    return std::string();
}

std::string
PhotoCatalog::collectionInfo(std::int64_t id, CollectionRow* row, bool* found)
{
    *found = false;
    Statement select(_db, "SELECT COALESCE(parent_id, 0), name, kind FROM collections WHERE id = ?1");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, id);
    if (select.step()) {
        row->id = id;
        row->parentId = select.columnInt(0);
        row->name = select.columnText(1);
        row->kind = static_cast<CollectionKind>(select.columnInt(2));
        *found = true;
    }
    return select.error();
}

std::string
PhotoCatalog::checkCollectionParent(std::int64_t parentId)
{
    if (parentId == 0) {
        return std::string();
    }
    CollectionRow parent;
    bool found = false;
    const std::string error = collectionInfo(parentId, &parent, &found);
    if (!error.empty()) {
        return error;
    }
    if (!found) {
        return "No collection set with id " + std::to_string(parentId);
    }
    if (parent.kind != CollectionKind::eSet) {
        return "\"" + parent.name + "\" is not a collection set";
    }
    return std::string();
}

std::string
PhotoCatalog::checkCollectionName(std::int64_t parentId, const std::string& name, std::int64_t excludeId)
{
    if (isBlank(name)) {
        return "A collection needs a name";
    }
    Statement select(_db, "SELECT 1 FROM collections WHERE COALESCE(parent_id, 0) = ?1 AND name = ?2 AND id <> ?3");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, parentId);
    select.bindText(2, name);
    select.bindInt(3, excludeId);
    if (select.step()) {
        return "There is already a collection named \"" + name + "\" there";
    }
    return select.error();
}

std::string
PhotoCatalog::insertCollection(std::int64_t parentId, const std::string& name, CollectionKind kind, const std::string& smartJson, std::int64_t* id)
{
    if (kind != CollectionKind::eSet && kind != CollectionKind::eManual && kind != CollectionKind::eSmart) {
        return "Unknown collection kind " + std::to_string(static_cast<int>(kind));
    }
    std::int64_t newId = 0;
    const std::string error = editCollections([&](Change* change) -> std::string {
        std::string e = checkCollectionParent(parentId);
        if (e.empty()) {
            e = checkCollectionName(parentId, name, 0);
        }
        if (!e.empty()) {
            return e;
        }
        Statement insert(_db, "INSERT INTO collections (parent_id, name, kind, smart_query) VALUES (?1, ?2, ?3, ?4)");
        if (parentId == 0) {
            insert.bindNull(1);
        } else {
            insert.bindInt(1, parentId);
        }
        insert.bindText(2, name);
        insert.bindInt(3, static_cast<int>(kind));
        if (kind == CollectionKind::eSmart) {
            insert.bindText(4, smartJson);
        } else {
            insert.bindNull(4);
        }
        insert.step();
        if (!insert.error().empty()) {
            return "Cannot add collection " + name + ": " + insert.error();
        }
        newId = sqlite3_last_insert_rowid(_db);
        change->ids.push_back(newId);
        change->fields = eFieldCollections;
        return std::string();
    });
    if (error.empty() && id) {
        *id = newId;
    }
    return error;
}

std::string
PhotoCatalog::createCollection(std::int64_t parentId, const std::string& name, CollectionKind kind, std::int64_t* id)
{
    return insertCollection(parentId, name, kind, PhotoFilter().toJson(), id);
}

std::string
PhotoCatalog::createSmartCollection(std::int64_t parentId, const std::string& name, const PhotoFilter& filter, std::int64_t* id)
{
    return insertCollection(parentId, name, CollectionKind::eSmart, filter.toJson(), id);
}

std::string
PhotoCatalog::renameCollection(std::int64_t id, const std::string& name)
{
    return editCollections([&](Change* change) -> std::string {
        CollectionRow row;
        bool found = false;
        std::string e = collectionInfo(id, &row, &found);
        if (!e.empty()) {
            return e;
        }
        if (!found) {
            return "No collection with id " + std::to_string(id);
        }
        e = checkCollectionName(row.parentId, name, id);
        if (!e.empty()) {
            return e;
        }
        Statement update(_db, "UPDATE collections SET name = ?1 WHERE id = ?2");
        update.bindText(1, name);
        update.bindInt(2, id);
        update.step();
        if (!update.error().empty()) {
            return "Cannot rename collection " + row.name + ": " + update.error();
        }
        change->ids.push_back(id);
        change->fields = eFieldCollections;
        return std::string();
    });
}

std::string
PhotoCatalog::moveCollection(std::int64_t id, std::int64_t newParentId)
{
    return editCollections([&](Change* change) -> std::string {
        CollectionRow row;
        bool found = false;
        std::string e = collectionInfo(id, &row, &found);
        if (!e.empty()) {
            return e;
        }
        if (!found) {
            return "No collection with id " + std::to_string(id);
        }
        if (row.parentId == newParentId) {
            return std::string();
        }
        e = checkCollectionParent(newParentId);
        if (!e.empty()) {
            return e;
        }
        for (std::int64_t up = newParentId; up != 0;) {
            if (up == id) {
                return "Cannot move \"" + row.name + "\" into itself";
            }
            CollectionRow ancestor;
            bool known = false;
            e = collectionInfo(up, &ancestor, &known);
            if (!e.empty()) {
                return e;
            }
            up = known ? ancestor.parentId : 0;
        }
        e = checkCollectionName(newParentId, row.name, id);
        if (!e.empty()) {
            return e;
        }
        Statement update(_db, "UPDATE collections SET parent_id = ?1 WHERE id = ?2");
        if (newParentId == 0) {
            update.bindNull(1);
        } else {
            update.bindInt(1, newParentId);
        }
        update.bindInt(2, id);
        update.step();
        if (!update.error().empty()) {
            return "Cannot move collection " + row.name + ": " + update.error();
        }
        change->ids.push_back(id);
        change->fields = eFieldCollections;
        return std::string();
    });
}

std::string
PhotoCatalog::deleteCollection(std::int64_t id)
{
    return editCollections([&](Change* change) -> std::string {
        Statement remove(_db, "DELETE FROM collections WHERE id = ?1");
        remove.bindInt(1, id);
        remove.step();
        if (!remove.error().empty()) {
            return "Cannot delete collection " + std::to_string(id) + ": " + remove.error();
        }
        if (sqlite3_changes(_db) != 1) {
            return "No collection with id " + std::to_string(id);
        }
        change->ids.push_back(id);
        change->fields = eFieldCollections;
        return std::string();
    });
}

std::string
PhotoCatalog::addToCollection(std::int64_t id, const std::vector<std::int64_t>& imageIds)
{
    return editCollections([&](Change* change) -> std::string {
        CollectionRow row;
        bool found = false;
        std::string e = collectionInfo(id, &row, &found);
        if (!e.empty()) {
            return e;
        }
        if (!found) {
            return "No collection with id " + std::to_string(id);
        }
        if (row.kind != CollectionKind::eManual) {
            return "\"" + row.name + "\" does not hold images itself";
        }
        if (imageIds.empty()) {
            return std::string();
        }
        Statement exists(_db, "SELECT 1 FROM images WHERE id = ?1");
        Statement insert(_db, "INSERT OR IGNORE INTO collection_images (collection_id, image_id) VALUES (?1, ?2)");
        if (!exists.ok() || !insert.ok()) {
            return "Cannot edit the photo catalog: " + (!exists.ok() ? exists.error() : insert.error());
        }
        for (std::int64_t imageId : uniqueIds(imageIds)) {
            exists.reset();
            exists.bindInt(1, imageId);
            if (!exists.step()) {
                return exists.error().empty() ? "No image with id " + std::to_string(imageId) : exists.error();
            }
            insert.reset();
            insert.bindInt(1, id);
            insert.bindInt(2, imageId);
            insert.step();
            if (!insert.error().empty()) {
                return "Cannot add image " + std::to_string(imageId) + " to " + row.name + ": " + insert.error();
            }
        }
        change->ids.push_back(id);
        change->fields = eFieldMembership;
        return std::string();
    });
}

std::string
PhotoCatalog::removeFromCollection(std::int64_t id, const std::vector<std::int64_t>& imageIds)
{
    return editCollections([&](Change* change) -> std::string {
        CollectionRow row;
        bool found = false;
        std::string e = collectionInfo(id, &row, &found);
        if (!e.empty()) {
            return e;
        }
        if (!found) {
            return "No collection with id " + std::to_string(id);
        }
        if (row.kind != CollectionKind::eManual) {
            return "\"" + row.name + "\" does not hold images itself";
        }
        if (imageIds.empty()) {
            return std::string();
        }
        Statement remove(_db, "DELETE FROM collection_images WHERE collection_id = ?1 AND image_id = ?2");
        if (!remove.ok()) {
            return "Cannot edit the photo catalog: " + remove.error();
        }
        for (std::int64_t imageId : uniqueIds(imageIds)) {
            remove.reset();
            remove.bindInt(1, id);
            remove.bindInt(2, imageId);
            remove.step();
            if (!remove.error().empty()) {
                return "Cannot remove image " + std::to_string(imageId) + " from " + row.name + ": " + remove.error();
            }
        }
        change->ids.push_back(id);
        change->fields = eFieldMembership;
        return std::string();
    });
}

std::string
PhotoCatalog::setSmartFilter(std::int64_t id, const PhotoFilter& filter)
{
    return editCollections([&](Change* change) -> std::string {
        CollectionRow row;
        bool found = false;
        std::string e = collectionInfo(id, &row, &found);
        if (!e.empty()) {
            return e;
        }
        if (!found) {
            return "No collection with id " + std::to_string(id);
        }
        if (row.kind != CollectionKind::eSmart) {
            return "\"" + row.name + "\" is not a smart collection";
        }
        Statement update(_db, "UPDATE collections SET smart_query = ?1 WHERE id = ?2");
        update.bindText(1, filter.toJson());
        update.bindInt(2, id);
        update.step();
        if (!update.error().empty()) {
            return "Cannot edit collection " + row.name + ": " + update.error();
        }
        change->ids.push_back(id);
        change->fields = eFieldCollections;
        return std::string();
    });
}

std::string
PhotoCatalog::smartFilter(std::int64_t id, PhotoFilter* filter)
{
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    Statement select(_db, "SELECT name, kind, COALESCE(smart_query, '') FROM collections WHERE id = ?1");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    select.bindInt(1, id);
    if (!select.step()) {
        return select.error().empty() ? "No collection with id " + std::to_string(id) : select.error();
    }
    if (static_cast<CollectionKind>(select.columnInt(1)) != CollectionKind::eSmart) {
        return "\"" + select.columnText(0) + "\" is not a smart collection";
    }
    return PhotoFilter::fromJson(select.columnText(2), filter);
}

std::string
PhotoCatalog::listCollections(std::vector<CollectionRow>* collections)
{
    collections->clear();
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    Statement select(_db, "SELECT c.id, COALESCE(c.parent_id, 0), c.name, c.kind, COALESCE(c.smart_query, ''), "
                          "(SELECT COUNT(*) FROM collection_images ci WHERE ci.collection_id = c.id) "
                          "FROM collections c ORDER BY c.name, c.id");
    if (!select.ok()) {
        return "Cannot read the photo catalog: " + select.error();
    }
    std::vector<std::string> smartQueries;
    while (select.step()) {
        CollectionRow row;
        row.id = select.columnInt(0);
        row.parentId = select.columnInt(1);
        row.name = select.columnText(2);
        row.kind = static_cast<CollectionKind>(select.columnInt(3));
        row.imageCount = row.kind == CollectionKind::eManual ? static_cast<int>(select.columnInt(5)) : 0;
        collections->push_back(row);
        smartQueries.push_back(select.columnText(4));
    }
    if (!select.error().empty()) {
        collections->clear();
        return select.error();
    }
    for (std::size_t n = 0; n < collections->size(); ++n) {
        CollectionRow& row = (*collections)[n];
        if (row.kind != CollectionKind::eSmart) {
            continue;
        }
        PhotoFilter filter;
        if (!PhotoFilter::fromJson(smartQueries[n], &filter).empty()) {
            continue;
        }
        std::set<std::string> unknown;
        const std::string error = collectUnknownKeywords(filter, &unknown);
        if (!error.empty()) {
            collections->clear();
            return error;
        }
        row.unknownKeywords = !unknown.empty();
    }
    return std::string();
}

std::string
PhotoCatalog::collectionAncestors(std::int64_t id, std::vector<std::int64_t>* ancestors, bool* found)
{
    ancestors->clear();
    *found = false;
    Lease lease(*this);
    if (!lease.ok()) {
        return std::string(kCatalogBusyText);
    }
    if (!_db) {
        return kNotOpenText;
    }
    CollectionRow row;
    std::string error = collectionInfo(id, &row, found);
    if (!error.empty() || !*found) {
        return error;
    }
    std::set<std::int64_t> seen { id };
    for (std::int64_t up = row.parentId; up != 0 && seen.insert(up).second; up = row.parentId) {
        bool exists = false;
        error = collectionInfo(up, &row, &exists);
        if (!error.empty()) {
            ancestors->clear();
            *found = false;
            return error;
        }
        if (!exists) {
            break;
        }
        ancestors->push_back(up);
    }
    return std::string();
}

NATRON_NAMESPACE_EXIT
