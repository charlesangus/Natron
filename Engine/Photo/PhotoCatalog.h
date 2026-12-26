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

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Photo/PhotoFilter.h"
#include "Engine/Photo/PhotoMetadata.h"

struct sqlite3;
struct sqlite3_stmt;

NATRON_NAMESPACE_ENTER

/// The photo library: one SQLite file (".ntcat") holding folders, images, keywords, takes,
/// collections and thumbnails. At most one PhotoCatalog, in any process, has a given file open;
/// the lock is held until close(). Nothing here throws: failures come back as an error message,
/// empty on success.
///
/// Threading: the catalog has one connection and no queue. While an ImageWriter exists (that is,
/// while an import runs, on any thread) the catalog is busy, and every other call that touches the
/// connection (create, open, close, rescan, relocateFolder, the setters, the keyword edits and the
/// sidecar calls) returns "catalog busy: import in progress" without touching it. The same
/// refusal applies to a second ImageWriter, and to any of those calls while another is running.
/// An import takes the same hold (an ImportLease) before it walks its sources, so the refusal
/// covers the whole import. The destructor cancels a running import, waits for it to release the
/// catalog and only then closes the connection. Reads on a worker thread go under a
/// PreemptibleReads, so a call on any other thread interrupts them instead of being refused.
/// runQueuedWrite() runs a worker-thread call that waits for the catalog instead of being refused.
class PhotoCatalog {
public:
    /// Bumped whenever the schema changes; a catalog with another version is refused, not migrated.
    static constexpr int kSchemaVersion = 3;

    /// The long edge, in pixels, of the take thumbnails the Library shows.
    static constexpr int kTakeThumbnailLongEdge = 512;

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

    /// Releases the file and its lock. Safe on a closed catalog. Returns the busy error, and
    /// leaves the catalog open, while an import runs.
    std::string close();

    /// Safe against a close() or open() on another thread.
    bool isOpen() const { return _open.load(); }

    /// The text every refused call returns while the catalog is busy.
    static const char* busyError();

    /// True once the destructor has started; a running import stops at its next file.
    bool shuttingDown() const { return _shuttingDown.load(); }

    /// Wakes calls under a PreemptibleReads that are waiting for the catalog, so one whose cancel
    /// flag was set before this call gives up now instead of when the holder lets go.
    void wakePreemptibleReads();

    /// Claims the catalog for one operation; ok() is false when another holds it. An import holds
    /// one for its whole run.
    class ImportLease {
    public:
        explicit ImportLease(PhotoCatalog& catalog);
        ~ImportLease();
        ImportLease(const ImportLease&) = delete;
        ImportLease& operator=(const ImportLease&) = delete;
        bool ok() const { return _held; }
        void release();

    private:
        PhotoCatalog& _catalog;
        bool _held;
        bool _preemptible = false;
    };

    /// While one lives, the catalog calls its thread makes give way to every other thread: a call
    /// elsewhere that needs the catalog interrupts the running read and goes ahead instead of
    /// being refused, and the interrupted call returns an error. Meant for reads on a worker
    /// that a GUI-thread call must never wait for. A call that finds the catalog held by another
    /// PreemptibleReads waits until it is free; held by anyone else, it waits a short while, then
    /// returns the busy error as usual. cancel, when given, interrupts the same way once it is set,
    /// and ends a wait once wakePreemptibleReads() is called. One per thread at a time.
    class PreemptibleReads {
    public:
        explicit PreemptibleReads(PhotoCatalog& catalog, const std::atomic<bool>* cancel = nullptr);
        ~PreemptibleReads();
        PreemptibleReads(const PreemptibleReads&) = delete;
        PreemptibleReads& operator=(const PreemptibleReads&) = delete;

        /// A call made under this object was cut short, by another thread or by cancel; its
        /// result is not to be used.
        bool interrupted() const { return _interrupted; }

    private:
        friend class PhotoCatalog;
        PhotoCatalog& _catalog;
        const std::atomic<bool>* _cancel;
        PreemptibleReads* _previous;
        bool _interrupted = false;
        bool _waitsOutHolders = false;
    };

    /// Runs edit, one catalog call (usually a write), so that it is never refused: the call waits for
    /// as long as another thread holds the catalog, an import included, and gives way to calls
    /// on other threads as under PreemptibleReads. A call that gives way is rolled back and runs
    /// again once the catalog is free. Returns edit's result, or the busy error once the catalog
    /// shuts down. Meant for a worker thread that queues interactive edits; edit must leave the
    /// catalog unchanged whenever it fails.
    std::string runQueuedWrite(const std::function<std::string()>& edit);

    const std::string& path() const { return _path; }

    /// Modification time of a file in nanoseconds since the Unix epoch, the unit of the mtime
    /// and sidecar_mtime_read columns; 0 when the file does not exist.
    static std::int64_t modificationTime(const std::string& path);

    /// One image row to add; the metadata's GPS goes to the latitude, longitude and altitude
    /// columns, each null when absent. pick is 1 for picked, -1 for rejected, 0 otherwise.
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
    /// import. The catalog is busy for its whole life (see the threading note); destroying it
    /// rolls back an open transaction. With leaseHeld the caller already holds an ImportLease on
    /// the catalog and keeps it past the writer's life; otherwise the writer takes its own.
    class ImageWriter {
    public:
        explicit ImageWriter(PhotoCatalog& catalog, bool leaseHeld = false);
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
        std::size_t takesAdded = 0; ///< take rows created for project files found beside an image
        std::size_t takesUpdated = 0; ///< take rows whose latest version or latest file's mtime changed
        std::size_t takesRemoved = 0; ///< take rows whose project files are all gone
        std::vector<std::string> problems; ///< "path: message" for unlistable folders and unreadable files
    };

    /// Brings the catalog in line with the disk for each folder and every subfolder of it (catalog
    /// folder paths, as stored). New supported files are added; images whose file is gone get
    /// missing=1 (rows are never deleted) and lose it when the file returns; an image whose sidecar
    /// is newer than sidecar_mtime_read, or has appeared since none was read, gets sidecar_newer=1.
    /// The take rows of every present image then follow the project files beside it (listTakes):
    /// added, set to the highest version found, or removed with their thumbnails when no file is
    /// left; a changed version or a changed mtime of the latest file also clears the take's
    /// thumbnails. A folder that could not be listed is left alone, and so are missing images.
    /// Flag updates run in one transaction; new files are then added by an import in place, in
    /// its own transactions. One hold covers both steps, so nothing else may use the catalog
    /// meanwhile.
    std::string rescan(const std::vector<std::string>& folders, RescanResult* result = nullptr);

    /// rescan() for a caller that reserved the catalog beforehand; the lease is released before
    /// the change notification.
    std::string rescan(const std::vector<std::string>& folders, RescanResult* result, ImportLease& lease);

    /// Re-points oldPath and its subfolders in the catalog to newPath, for a folder moved or
    /// renamed on disk, and clears missing on their images. Refused, changing nothing, unless
    /// every image row of every affected folder (missing or not) has a file of the same name in
    /// the matching folder under newPath: the error names the first absent file. Also refused when
    /// newPath is oldPath or inside it, or a catalog folder outside the moved set already has a
    /// target path. One transaction.
    std::string relocateFolder(const std::string& oldPath, const std::string& newPath);

    /// What an edit applies to. A take has only a rating, pick and label of its own; title,
    /// caption and keywords belong to the image, so their setters take image ids only.
    /// eCollection appears only in a Change; the setters and sidecar calls refuse it.
    enum class ItemKind {
        eImage,
        eTake,
        eCollection,
    };

    enum ChangeField : unsigned {
        eFieldRating = 1u << 0,
        eFieldPick = 1u << 1,
        eFieldLabel = 1u << 2,
        eFieldTitle = 1u << 3,
        eFieldCaption = 1u << 4,
        eFieldKeywords = 1u << 5,
        eFieldSidecarState = 1u << 6, ///< sidecar_mtime_read and sidecar_newer
        eFieldLocation = 1u << 7, ///< latitude, longitude and altitude
        eFieldTakes = 1u << 8, ///< a take was added or its latest version changed; ids are the image's
        eFieldCollections = 1u << 9, ///< eCollection: created, renamed, moved, deleted or its filter replaced
        eFieldMembership = 1u << 10, ///< eCollection: images were added to or removed from it
    };

    struct Change {
        ItemKind kind = ItemKind::eImage;
        std::vector<std::int64_t> ids; ///< image, take or collection ids, per kind; each once
        unsigned fields = 0; ///< ChangeField bits
    };

    using ChangeCallback = std::function<void(const Change&)>;

    /// Registers a callback run once per successful edit, after its transaction has committed
    /// and with no catalog-internal lock held, on the thread that made the edit; it may call
    /// back into the catalog from that thread. A failed or rolled-back edit notifies nobody.
    /// subscribe() and unsubscribe() may be called from any thread, concurrently with edits; the
    /// rest of the catalog is for one thread at a time. A callback already collected for an edit
    /// may still run once after unsubscribe() returns on another thread. Returns the token for
    /// unsubscribe().
    std::uint64_t subscribe(ChangeCallback callback);
    void unsubscribe(std::uint64_t token);

    /// Each setter is one transaction over every id and returns an error message, empty on
    /// success. An unknown id or out-of-range value fails the whole call and changes nothing.
    /// Empty id lists succeed without notifying. rating is 0..5; pick is 1 picked, -1 rejected,
    /// 0 neither.
    std::string setRating(ItemKind kind, const std::vector<std::int64_t>& ids, int rating);
    std::string setPick(ItemKind kind, const std::vector<std::int64_t>& ids, int pick);
    std::string setLabel(ItemKind kind, const std::vector<std::int64_t>& ids, PhotoColorLabel label);

    /// The same edit on images and takes in one transaction: if any id fails, neither kind
    /// changes. One notification per kind, after the commit.
    std::string setRating(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, int rating);
    std::string setPick(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, int pick);
    std::string setLabel(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, PhotoColorLabel label);
    std::string setTitle(const std::vector<std::int64_t>& imageIds, const std::string& title);
    std::string setCaption(const std::vector<std::int64_t>& imageIds, const std::string& caption);

    /// Keywords are hierarchical paths such as "Places|France|Paris"; an image holds the leaf
    /// of each path. Missing keyword rows are created. A path needs at least one non-empty
    /// level. removeKeywords ignores paths the catalog does not know and images
    /// that do not hold them; it never deletes the keyword rows. setKeywords replaces all of
    /// each image's keywords.
    std::string addKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::string>& paths);
    std::string removeKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::string>& paths);
    std::string setKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::string>& paths);

    /// addKeywords and removeKeywords over images and takes in one transaction, a take standing
    /// for its image, since keywords belong to the image. An unknown take id fails the call. One
    /// eImage notification for the images edited.
    std::string addKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const std::vector<std::string>& paths);
    std::string removeKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const std::vector<std::string>& paths);

    /// The fields applyMetadata copies; which of them apply is given separately.
    struct MetadataFields {
        int rating = 0;
        int pick = 0;
        PhotoColorLabel label = PhotoColorLabel::eNone;
        std::string title;
        std::string caption;
        std::vector<std::string> keywords; ///< paths; applied, they replace the image's keywords
    };

    /// Reads the fields of an image or a take; a take's title, caption and keywords are its
    /// image's. *found is false, and no error, for an unknown id.
    std::string metadataOf(ItemKind kind, std::int64_t id, MetadataFields* fields, bool* found);

    /// Writes the fields named by mask (eFieldRating, eFieldPick, eFieldLabel, eFieldTitle,
    /// eFieldCaption, eFieldKeywords) to every image and take in one transaction. Rating, pick
    /// and label go to the rows given, a take's own for a take; title, caption and keywords go
    /// to the image, a take's image for a take. Any failure changes nothing. Notifies after the
    /// commit: the images and the takes edited, each with the fields that changed on them.
    std::string applyMetadata(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const MetadataFields& fields, unsigned mask);

    /// applyMetadata() for a caller that reserved the catalog beforehand; the lease is released
    /// before the change notifications.
    std::string applyMetadata(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const MetadataFields& fields, unsigned mask,
                              ImportLease& lease);

    struct SidecarResult {
        std::vector<std::int64_t> succeeded;
        std::vector<std::pair<std::int64_t, std::string>> failures; ///< id and message
    };

    /// Writes the rating, pick, label (and, for images, title, caption and keywords) of each id
    /// to its XMP sidecar: "<image>.xmp" for an image, "<image>.<take>.xmp" for a take, where a
    /// take's sidecar carries rating, pick and label only. Images then record the sidecar's
    /// mtime as read and lose sidecar_newer; takes have no such columns. Runs only when called:
    /// no edit writes a sidecar. A failing id lands in result->failures and the rest go on; the
    /// returned error is for catalog-level failures only.
    std::string saveMetadataToFile(ItemKind kind, const std::vector<std::int64_t>& ids, SidecarResult* result = nullptr);

    /// Overwrites each id's catalog fields from its sidecar (an image's keywords are replaced
    /// by the sidecar's), records the sidecar's mtime as read and clears sidecar_newer. An id
    /// with no readable sidecar is a failure and keeps its fields.
    std::string readMetadataFromFile(ItemKind kind, const std::vector<std::int64_t>& ids, SidecarResult* result = nullptr);

    enum class SidecarTransfer {
        eSaveToFile, ///< as saveMetadataToFile()
        eReadFromFile, ///< as readMetadataFromFile()
    };

    /// Lets a long sidecar transfer report and stop. Set, cancel stops it before the next file and
    /// keeps what is done; step, when given, is called before each file with the number done so
    /// far and the total, on the calling thread while the catalog is held.
    struct SidecarProgress {
        const std::atomic<bool>* cancel = nullptr;
        std::function<void(std::size_t done, std::size_t total)> step;
    };

    /// saveMetadataToFile() or readMetadataFromFile() for the images and the takes together, for a
    /// caller that reserved the catalog beforehand, as a worker does so the GUI never waits on the
    /// files. The lease is released before the change notifications.
    std::string transferSidecars(SidecarTransfer transfer, const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds,
                                 SidecarResult* imageResult, SidecarResult* takeResult, ImportLease& lease, const SidecarProgress& progress);

    /// The absolute path of an image's file, empty in *path when the id is unknown.
    std::string imagePath(std::int64_t imageId, std::string* path);

    /// Records that the named take of an image has files up to latestVersion: adds the row, or
    /// sets latest_version of the existing one and leaves its rating, pick and label. The main
    /// take is the row with an empty name. latest_mtime is set from the files beside the image as
    /// rescan sets it, so a later rescan sees the take as unchanged. dropThumbnails also clears the take's cached thumbnails in the same
    /// transaction. Notifies one eImage change of eFieldTakes for the image.
    /// *takeId, when given, receives the row's id.
    std::string setTakeLatestVersion(std::int64_t imageId, const std::string& takeName, int latestVersion, std::int64_t* takeId = nullptr, bool dropThumbnails = false);

    /// The id of the image whose file is at path (absolute, in the catalog's canonical folder
    /// form); 0 in *imageId, and no error, when the catalog does not hold it.
    std::string imageIdForPath(const std::string& path, std::int64_t* imageId);

    /// Deletes the named take's row of an image with its cached thumbnails, as a rescan does once
    /// none of its files is left. A take with no row is not an error and notifies nobody;
    /// otherwise notifies one eImage change of eFieldTakes for the image.
    std::string removeTake(std::int64_t imageId, const std::string& takeName);

    /// Read API. Like every other call these are for one thread at a time, and they return the
    /// busy error while an import holds the catalog. Off the GUI thread they belong under a
    /// PreemptibleReads. They never notify.

    /// The lightweight row the library grid shows for an image.
    struct ImageRow {
        std::int64_t id = 0;
        std::int64_t folderId = 0;
        std::string folder; ///< absolute, canonical directory
        std::string filename;
        std::string captureTime; ///< as stored; empty when unknown
        std::int64_t mtime = 0;
        int rating = 0;
        int pick = 0; ///< 1 picked, -1 rejected, 0 neither
        PhotoColorLabel label = PhotoColorLabel::eNone;
        bool missing = false;
        bool sidecarNewer = false;
        int takeCount = 0; ///< take rows of the image, the main take (empty name) included
    };

    struct TakeRow {
        std::int64_t id = 0;
        std::int64_t imageId = 0;
        std::string name; ///< empty for the main take
        int latestVersion = 0;
        int rating = 0;
        int pick = 0;
        PhotoColorLabel label = PhotoColorLabel::eNone;
    };

    struct FolderRow {
        std::int64_t id = 0;
        std::string path;
        std::int64_t parentId = 0; ///< the nearest catalog folder that contains this one; 0 for a root
    };

    /// Every image in one query, ordered by capture time, then file name, then id (images with no
    /// capture time first). folderId 0 lists the whole catalog; otherwise only that folder, and
    /// its subfolders (the catalog folders whose path lies under it) when includeSubfolders.
    std::string listImages(std::int64_t folderId, bool includeSubfolders, std::vector<ImageRow>* rows);

    /// One image's row; *found is false, and no error, for an unknown id.
    std::string imageRow(std::int64_t imageId, ImageRow* row, bool* found);

    /// The takes of an image, ordered by name (the main take first).
    std::string takesOfImage(std::int64_t imageId, std::vector<TakeRow>* takes);

    /// Where a query looks. A collection scope takes a manual collection's members, a smart
    /// collection's matches, or for a set everything its nested collections hold.
    struct QueryScope {
        enum class Kind {
            eCatalog,
            eFolder,
            eCollection,
        };
        Kind kind = Kind::eCatalog;
        std::int64_t id = 0; ///< folder or collection id
        bool includeSubfolders = true; ///< for a folder: also the catalog folders below it
    };

    struct QueryInfo {
        /// Keyword paths named by the filter, or by a smart collection in the scope, that the
        /// catalog does not have; each matches no image. Sorted, each once.
        std::vector<std::string> unknownKeywords;
        /// For a collection scope, the collection and every collection and set nested in it,
        /// sorted; empty for any other scope.
        std::vector<std::int64_t> collections;
    };

    /// The images in scope that pass filter, in one query, ordered as listImages orders them.
    /// An unknown collection id is an error.
    std::string queryImages(const PhotoFilter& filter, const QueryScope& scope, std::vector<ImageRow>* rows, QueryInfo* info = nullptr);

    /// The take an image stands for: the main take, else the first of takes; null when takes is empty.
    static const TakeRow* defaultTake(const std::vector<TakeRow>& takes);

    /// Every catalog folder, ordered by path.
    std::string listFolders(std::vector<FolderRow>* folders);

    struct KeywordRow {
        std::int64_t id = 0;
        std::int64_t parentId = 0; ///< 0 at the top level
        std::string name;
        std::string path; ///< the levels from the top joined by "|", as PhotoFilter::keywords names it
    };

    /// Every keyword, ordered by path.
    std::string listKeywords(std::vector<KeywordRow>* keywords);

    /// For each keyword at least one image holds, how many images hold it directly (not through
    /// a keyword below it).
    std::string keywordImageCounts(std::map<std::int64_t, int>* counts);

    /// For each keyword held by at least one of imageIds, how many of them hold it directly.
    /// Unknown ids count for nothing. Runs a bounded number of queries however many ids there are.
    std::string keywordUsage(const std::vector<std::int64_t>& imageIds, std::map<std::int64_t, int>* counts);

    /// The keyword paths an image holds, sorted.
    std::string keywordsOfImage(std::int64_t imageId, std::vector<std::string>* paths);

    /// What the metadata pane shows for an image: its stored EXIF summary and editable fields.
    struct ImageDetails {
        std::int64_t id = 0;
        std::string folder;
        std::string filename;
        std::string captureTime;
        std::string camera; ///< as PhotoFilter::cameraNameSql forms it
        std::string lens;
        int iso = 0; ///< 0 when unknown, as are the three below
        double aperture = 0.;
        double shutter = 0.; ///< seconds
        double focal = 0.; ///< millimetres
        int width = 0;
        int height = 0;
        int rating = 0;
        int pick = 0;
        PhotoColorLabel label = PhotoColorLabel::eNone;
        std::string title;
        std::string caption;
    };

    /// The details of each known id, in the order given; unknown ids are left out.
    std::string imageDetails(const std::vector<std::int64_t>& imageIds, std::vector<ImageDetails>* rows);

    /// The take rows of each known id, in the order given; unknown ids are left out.
    std::string takeRows(const std::vector<std::int64_t>& takeIds, std::vector<TakeRow>* rows);

    /// The distinct camera names (PhotoFilter::cameraNameSql) and lens names the images carry,
    /// sorted, without the empty name. Each reads an index, not the image rows.
    std::string listCameras(std::vector<std::string>* names);
    std::string listLenses(std::vector<std::string>* names);

    /// An encoded thumbnail as stored; the catalog does not interpret the bytes.
    struct ThumbnailData {
        std::string sourceKey; ///< what the caller recorded in storeThumbnail
        std::string bytes;
    };

    /// The thumbnail of an image (takeId 0) or of a take at a long edge; *found is false, and no
    /// error, when none is stored.
    std::string thumbnail(std::int64_t imageId, std::int64_t takeId, int longEdge, ThumbnailData* out, bool* found);

    /// Stores or replaces a thumbnail. sourceKey identifies what it was made from, so a reader can
    /// tell when it is stale.
    std::string storeThumbnail(std::int64_t imageId, std::int64_t takeId, int longEdge, const std::string& sourceKey, const std::string& bytes);

    /// Deletes the cached thumbnails of each (image id, take id) of takes in one transaction, so
    /// takesNeedingThumbnail finds them again; a take id of 0 stands for every take of the image,
    /// leaving the image's own thumbnails. Nothing is deleted when it fails. Notifies nobody.
    std::string dropTakeThumbnails(const std::vector<std::pair<std::int64_t, std::int64_t>>& takes);

    /// A take whose Library thumbnail has not been stored.
    struct TakeThumbnailWork {
        std::int64_t imageId = 0;
        std::int64_t takeId = 0;
        int latestVersion = 0;
    };

    /// Appends to out, ordered by take id, up to limit takes with an id above afterTakeId that
    /// have a project file (latest version of 1 or more) and no thumbnail stored at the
    /// Library's take thumbnail size. A take whose file changed has lost its thumbnail row
    /// (setTakeLatestVersion with dropThumbnails), so it is found again here. Refused, as the
    /// other reads are, while another thread holds the catalog.
    std::string takesNeedingThumbnail(std::int64_t afterTakeId, int limit, std::vector<TakeThumbnailWork>* out);

    /// Like takesNeedingThumbnail, for the takes of one image only, in take id order.
    std::string imageTakesNeedingThumbnail(std::int64_t imageId, std::vector<TakeThumbnailWork>* out);

    /// Looks at up to examine takes with an id above afterTakeId, in id order, and sets *count to
    /// how many of them takesNeedingThumbnail would list and *lastTakeId to the last id looked
    /// at, or to afterTakeId when there was none. *done is true once no take is left past the
    /// window, so a caller can count the whole table in bounded steps.
    std::string countTakesNeedingThumbnail(std::int64_t afterTakeId, int examine, std::int64_t* count, std::int64_t* lastTakeId, bool* done);

    /// Deletes the keyword at path, the keywords below it and their links to images. Notifies
    /// an eImage change of eFieldKeywords for the images that lost a keyword, with no ids when
    /// none held it, so keyword pickers and smart collections naming it still hear of it. An
    /// unknown path is an error.
    std::string deleteKeyword(const std::string& path);

    /// How many images hold the keyword at path or one below it; 0 for an unknown path.
    std::string imageCountUnderKeyword(const std::string& path, int* count);

    /// Keyword tree edits. Each is one transaction and refuses an unknown path. After the commit
    /// each notifies an eImage change of eFieldKeywords for the images holding an edited keyword
    /// or one below it (with no ids when none does, as deleteKeyword does), then an eCollection
    /// change of eFieldCollections for the smart collections whose filter followed the edit: a
    /// filter path at or below the edited keyword is rewritten to its new path. An edit that
    /// changes nothing, such as creating a path that exists or renaming to the same name, sends
    /// no notification.

    /// Creates the keyword rows of path that are missing; an existing path is not an error.
    std::string createKeyword(const std::string& path);

    /// Renames the last level of path. newName is trimmed of surrounding spaces and must be
    /// non-empty without "|"; a sibling already called newName refuses it (merge instead).
    std::string renameKeyword(const std::string& path, const std::string& newName);

    /// Moves the keyword at path, with everything below it, under newParentPath ("" for the top
    /// level). Refused when the new parent is the keyword itself or below it, or already has a
    /// child of the same name.
    std::string moveKeyword(const std::string& path, const std::string& newParentPath);

    /// Folds the keyword at path into the one at intoPath: images holding it hold intoPath
    /// instead, its children move under intoPath (merging into a child of the same name there),
    /// and it is deleted. Refused when intoPath is path or below it.
    std::string mergeKeyword(const std::string& path, const std::string& intoPath);

    enum class CollectionKind {
        eSet = 0, ///< holds other collections and sets, never images
        eManual = 1,
        eSmart = 2,
    };

    struct CollectionRow {
        std::int64_t id = 0;
        std::int64_t parentId = 0; ///< the enclosing set; 0 at the top level
        std::string name;
        CollectionKind kind = CollectionKind::eManual;
        int imageCount = 0; ///< members of a manual collection; 0 for sets and smart collections
        bool unknownKeywords = false; ///< a smart collection whose filter names a keyword the catalog does not have
    };

    /// Collections and sets live in a tree of sets; names are unique among siblings. Every edit
    /// below is one transaction and notifies one eCollection change after it commits: ids hold
    /// the collection edited (for a delete, the one named, not those nested in it).
    /// parentId 0 is the top level; any other parent must be a set. *id, when given, receives
    /// the new row's id.
    std::string createCollection(std::int64_t parentId, const std::string& name, CollectionKind kind, std::int64_t* id = nullptr);
    std::string createSmartCollection(std::int64_t parentId, const std::string& name, const PhotoFilter& filter, std::int64_t* id = nullptr);
    std::string renameCollection(std::int64_t id, const std::string& name);

    /// Refused when the new parent is not a set, or is the collection itself or nested in it.
    std::string moveCollection(std::int64_t id, std::int64_t newParentId);

    /// Removes the collection and, for a set, everything nested in it. Images are untouched.
    std::string deleteCollection(std::int64_t id);

    /// Manual collections only; empty id lists succeed without notifying. Adding a member twice,
    /// or removing a non-member, is not an error; adding an unknown image id fails the whole call.
    std::string addToCollection(std::int64_t id, const std::vector<std::int64_t>& imageIds);
    std::string removeFromCollection(std::int64_t id, const std::vector<std::int64_t>& imageIds);

    /// Smart collections only.
    std::string setSmartFilter(std::int64_t id, const PhotoFilter& filter);
    std::string smartFilter(std::int64_t id, PhotoFilter* filter);

    /// Every collection and set, ordered by name then id; parents may follow their children.
    std::string listCollections(std::vector<CollectionRow>* collections);

    /// The sets enclosing a collection, its parent first; *found is false, and no error, for an
    /// unknown id.
    std::string collectionAncestors(std::int64_t id, std::vector<std::int64_t>* ancestors, bool* found);

private:
    friend class PhotoImport;

    struct KeywordLinker;

    /// The condition selecting the images of a collection scope; appends to unknown the keyword
    /// paths of its smart collections that do not resolve, and fills covered with the collection
    /// and those nested in it. *found is false for an unknown id.
    std::string collectionCondition(std::int64_t id, PhotoSqlFragment* condition, std::set<std::string>* unknown, std::set<std::int64_t>* covered, bool* found);

    /// The distinct non-empty values of expression over the images, sorted.
    std::string listDistinct(const std::string& expression, std::vector<std::string>* values);

    /// The keyword paths of filter that do not name a keyword, added to unknown.
    std::string collectUnknownKeywords(const PhotoFilter& filter, std::set<std::string>* unknown);

    /// Runs edit inside a lease and a transaction, then notifies change if edit filled its ids.
    std::string editCollections(const std::function<std::string(Change*)>& edit);

    std::string insertCollection(std::int64_t parentId, const std::string& name, CollectionKind kind, const std::string& smartJson, std::int64_t* id);

    /// id, parentId, name and kind of one collection; *found is false for an unknown id.
    std::string collectionInfo(std::int64_t id, CollectionRow* row, bool* found);

    /// Fails unless parentId is 0 or a set.
    std::string checkCollectionParent(std::int64_t parentId);

    /// Fails when name is blank or a sibling under parentId other than excludeId has it.
    std::string checkCollectionName(std::int64_t parentId, const std::string& name, std::int64_t excludeId);

    /// The take step of rescan, under the hold rescan already has: brings the take rows of the
    /// present images under listedRoots in line with projectFilesByFolder (file names found per
    /// catalog folder path). Counts into out and appends the ids of the images that changed.
    std::string syncTakes(const std::vector<std::string>& listedRoots, const std::set<std::string>& listedFolders, const std::map<std::string, std::vector<std::string>>& projectFilesByFolder, RescanResult& out,
                          std::vector<std::int64_t>* changed);

    /// The take step of an import, under the hold the import already has: syncTakes over each of
    /// folders (canonical catalog folder paths) alone, not its subfolders, with the project files
    /// listed in it now. A folder that cannot be listed is left alone and reported in out.problems.
    std::string syncFolderTakes(const std::set<std::string>& folders, RescanResult& out);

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
        std::string columnBlob(int index) const;

    private:
        sqlite3* _db;
        sqlite3_stmt* _stmt;
        std::string _error;
    };

    using Lease = ImportLease;

    /// The work of saveMetadataToFile() and readMetadataFromFile() under a lease the caller holds;
    /// *done counts the files across calls. The change to notify, if any, is appended to changes.
    std::string writeSidecarFiles(ItemKind kind, const std::vector<std::int64_t>& ids, SidecarResult& out, const SidecarProgress& progress,
                                  std::size_t* done, std::size_t total, std::vector<Change>* changes);
    std::string readSidecarFiles(ItemKind kind, const std::vector<std::int64_t>& ids, SidecarResult& out, const SidecarProgress& progress,
                                 std::size_t* done, std::size_t total, std::vector<Change>* changes);

    /// Reads the columns of kImageRowSelect.
    static ImageRow readImageRow(const Statement& select);

    void closeConnection();

    /// Opens the file, takes the exclusive lock and applies the connection settings.
    std::string connect(const std::string& path, bool createFile);
    std::string createSchema();
    std::string checkSchemaVersion();
    std::string exec(const char* sql);
    std::string lastError(const char* what) const;

    std::string setColumn(ItemKind kind, const std::vector<std::int64_t>& ids, const char* column,
                          const std::function<void(Statement&)>& bindValue, unsigned field);
    std::string setColumns(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const char* column,
                           const std::function<void(Statement&)>& bindValue, unsigned field);
    std::string editKeywords(const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds, const std::vector<std::string>& paths, int mode);

    /// Appends the image of each take id, each once and after the ids already there; fails on
    /// an unknown take. For use inside a transaction.
    std::string imagesOfTakes(const std::vector<std::int64_t>& takeIds, std::vector<std::int64_t>* imageIds);

    /// The images holding the keyword id or one below it, sorted.
    std::string imagesUnderKeyword(std::int64_t keywordId, std::vector<std::int64_t>* imageIds);

    /// Rewrites smart collection filter paths equal to from, or below it, to the same place
    /// under to; appends the collections changed. For use inside a transaction.
    std::string rewriteSmartKeywords(const std::string& from, const std::string& to, std::vector<std::int64_t>* changed);

    /// Runs one keyword tree edit under a lease and a transaction. edit fills the images and
    /// smart collections to notify; both notifications follow the commit.
    std::string editKeywordTree(const std::function<std::string(std::vector<std::int64_t>* images, std::vector<std::int64_t>* collections)>& edit);

    /// Folds keyword source into target as mergeKeyword describes, inside a transaction.
    std::string mergeKeywordRows(std::int64_t source, std::int64_t target);
    void notify(const Change& change);
    void notifySubscribers(const Change& change);

    /// Takes the catalog for an ImportLease; *preemptible tells whether it was taken under the
    /// calling thread's PreemptibleReads.
    bool acquireLease(bool* preemptible);
    /// Takes the catalog for a call made under reads, waiting while another holds it.
    bool acquirePreemptible(PreemptibleReads& reads);
    /// Takes the catalog from a PreemptibleReads holder, interrupting its read; false when the
    /// catalog is held by anyone else.
    bool preemptHolder();
    void releaseLease(bool preemptible);
    static int progressCallback(void* catalog);

    sqlite3* _db = nullptr;
    std::atomic<bool> _open { false };
    std::atomic<bool> _shuttingDown { false };
    std::atomic<bool> _busy { false };
    std::mutex _leaseMutex;
    std::condition_variable _leaseReleased;
    std::atomic<bool> _preemptibleHeld { false };
    std::atomic<bool> _preemptRequested { false };
    const std::atomic<bool>* _readCancel = nullptr; ///< touched only by the preemptible holder
    bool _readInterrupted = false; ///< touched only by the preemptible holder
    int _leaseWaiters = 0; ///< threads in preemptHolder(); guarded by _leaseMutex
    std::string _path;
    std::mutex _subscribersMutex;
    std::map<std::uint64_t, ChangeCallback> _subscribers;
    std::uint64_t _nextToken = 1;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoCatalog_h
