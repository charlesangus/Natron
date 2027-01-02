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

#ifndef Engine_RenderCatalogue_h
#define Engine_RenderCatalogue_h

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <QtCore/QLockFile>
#include <QtCore/QObject>
#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Serialization/Yaml/CatalogueIndexYaml.h"

NATRON_NAMESPACE_ENTER

namespace Serialization {
class ZipReader;
class ZipWriter;
}

enum CatalogueEntryStatusEnum {
    eCatalogueEntryStatusComplete,
    eCatalogueEntryStatusStopped,
    eCatalogueEntryStatusFailed,
};

/**
 * @brief A snapshot in the render catalogue: an image of one node's output with what made it.
 * Paths are relative to the catalogue folder.
 **/
struct CatalogueEntry {
    // 32 hexadecimal digits.
    std::string id;
    std::string name;
    // Taken by the automatic snapshot scheduler; starring or renaming makes it a kept one.
    bool autoSnap = false;
    bool starred = false;
    std::string notes;
    // Milliseconds since the epoch, UTC.
    long long createdAt = 0;
    std::string sourceNodeId;
    std::string sourceNodeName;
    double frame = 0.;
    int view = 0;
    double renderMs = 0.;
    int width = 0;
    int height = 0;
    double pixelAspectRatio = 1.;
    std::vector<std::string> layers;
    CatalogueEntryStatusEnum status = eCatalogueEntryStatusComplete;
    std::string statusMessage;
    // The image is what the viewer showed before its render finished, such as a progressive
    // render's pass before the last.
    bool incomplete = false;
    std::string imagePath;
    std::string thumbnailPath;
    std::string graphPath;

    // Not saved: true while a render still feeds the entry. A live entry is left out of the index.
    bool live = false;
    // Not saved: from 0 to 1 while live.
    double progress = 0.;
    // Not saved: set when the index names an image the folder does not hold.
    bool imageMissing = false;

    static std::string imageMember(const std::string& id);
    static std::string thumbnailMember(const std::string& id);
    static std::string graphMember(const std::string& id);

    // How the catalogue writes a frame: x12, or x12.5 for a frame between two.
    static QString frameLabel(double frame);
    // The name a new entry of the node labelled label at frame gets: "<label> x<frame>".
    static std::string defaultName(const std::string& label, double frame);
};

Serialization::CatalogueIndexEntry toIndexEntry(const CatalogueEntry& entry);
CatalogueEntry fromIndexEntry(const Serialization::CatalogueIndexEntry& record);

/**
 * @brief Where a catalogue keeps its index and entry files. Members are named by paths relative
 * to the root. Every write goes to a staging file first and is renamed into place, so a reader
 * never sees half a file.
 **/
class CatalogueStorage {
public:
    virtual ~CatalogueStorage();

    virtual QString root() const = 0;

    // Where the user finds the saved catalogue: the project file holding it, or root().
    virtual QString location() const;

    // The catalogue of a project never saved: it goes when the project closes unless a save puts it in the project file.
    virtual bool isTemporary() const = 0;

    // A store without an index reads as an empty catalogue.
    virtual bool readIndex(Serialization::CatalogueIndex* index, std::vector<std::string>* warnings, std::string* error) = 0;
    virtual bool writeIndex(const Serialization::CatalogueIndex& index, std::string* error) = 0;

    // Where the member is read from once materialize() has made it a file.
    virtual QString absolutePath(const std::string& member) const = 0;
    virtual bool exists(const std::string& member) const = 0;

    /**
     * @brief Makes absolutePath(member) a file that can be read, copying it out of the project
     * bundle when only the bundle holds it. Safe from any thread.
     **/
    virtual bool materialize(const std::string& member, std::string* error) const;

    // Whether absolutePath(member) is a file already, so materialize() would not copy anything.
    virtual bool isMaterialized(const std::string& member) const;

    // The path to write a member to before commitMember() renames it into place.
    virtual QString stagingPath(const std::string& member) = 0;
    virtual bool commitMember(const std::string& member, std::string* error) = 0;
    virtual void abandonMember(const std::string& member) = 0;

    virtual void removeEntry(const std::string& id) = 0;

    /**
     * @brief Adds each member to writer, its name prefixed with prefix. A member found nowhere is
     * skipped and listed in missing. Throws what the writer throws.
     **/
    virtual void copyMembers(Serialization::ZipWriter& writer,
                             const std::string& prefix,
                             const std::vector<std::string>& members,
                             std::vector<std::string>* missing) const;

    // The project file at bundlePath holds the catalogue now; a store that reads one reads it from there.
    virtual void followBundle(const QString& bundlePath);

    // Something the store holds is in no project file yet, so its folder must outlive it.
    virtual void keepFiles();
};

typedef std::shared_ptr<CatalogueStorage> CatalogueStoragePtr;

/**
 * @brief A catalogue in a folder: index.yaml plus one folder per entry.
 **/
class DirectoryCatalogueStorage
    : public CatalogueStorage {
public:
    // An empty root makes a temporary store under the system temporary folder.
    explicit DirectoryCatalogueStorage(const QString& root = QString());
    ~DirectoryCatalogueStorage() override;

    QString root() const override;
    bool isTemporary() const override;
    bool readIndex(Serialization::CatalogueIndex* index, std::vector<std::string>* warnings, std::string* error) override;
    bool writeIndex(const Serialization::CatalogueIndex& index, std::string* error) override;
    QString absolutePath(const std::string& member) const override;
    bool exists(const std::string& member) const override;
    QString stagingPath(const std::string& member) override;
    bool commitMember(const std::string& member, std::string* error) override;
    void abandonMember(const std::string& member) override;
    void removeEntry(const std::string& id) override;

private:
    mutable std::mutex _mutex;
    QString _root;
    bool _temporary;
};

/**
 * @brief The catalogue of an open project. The project file holds the catalogue it was last
 * saved with, in its catalogue/ folder; a project opened from a folder holds it in a catalogue
 * subfolder. Both are only read. Everything written since, the index included, goes to a work
 * folder, which is also where a member is copied out of the project file to be read.
 *
 * The work folder is locked while the store lives, and removed with it unless keepFiles() was
 * called: after a crash it is left behind, and the auto-saves that name it find it again.
 **/
class ProjectCatalogueStorage
    : public CatalogueStorage {
public:
    /**
     * @brief bundlePath is the project file whose catalogue is read, baseFolder a folder holding a
     * catalogue to read instead; either or both may be empty. workFolder is made when missing.
     **/
    ProjectCatalogueStorage(const QString& workFolder,
                            const QString& bundlePath,
                            const QString& baseFolder);
    ~ProjectCatalogueStorage() override;

    // False when another process holds the work folder, which this store must then not write to.
    bool isLocked() const;

    // Whether a running process holds the lock of the work folder at folder.
    static bool isWorkFolderInUse(const QString& folder);

    QString bundlePath() const;

    QString root() const override;
    QString location() const override;
    bool isTemporary() const override;
    bool readIndex(Serialization::CatalogueIndex* index, std::vector<std::string>* warnings, std::string* error) override;
    bool writeIndex(const Serialization::CatalogueIndex& index, std::string* error) override;
    QString absolutePath(const std::string& member) const override;
    bool exists(const std::string& member) const override;
    bool materialize(const std::string& member, std::string* error) const override;
    bool isMaterialized(const std::string& member) const override;
    QString stagingPath(const std::string& member) override;
    bool commitMember(const std::string& member, std::string* error) override;
    void abandonMember(const std::string& member) override;
    void removeEntry(const std::string& id) override;
    void copyMembers(Serialization::ZipWriter& writer,
                     const std::string& prefix,
                     const std::vector<std::string>& members,
                     std::vector<std::string>* missing) const override;
    void followBundle(const QString& bundlePath) override;
    void keepFiles() override;

private:
    struct Bundle;

    std::shared_ptr<const Bundle> bundle() const;
    QString workPath(const std::string& member) const;
    QString baseFolderPath(const std::string& member) const;

    mutable std::mutex _mutex;
    mutable std::mutex _extractMutex;
    QString _work;
    QString _bundlePath;
    QString _baseFolder;
    mutable std::shared_ptr<const Bundle> _bundle;
    mutable bool _bundleOpened = false;
    bool _keep = false;
    std::unique_ptr<QLockFile> _lock;
};

/**
 * @brief The snapshots of one project. Every method is safe from any thread; the notifications are
 * sent from the thread that made the change, outside the lock.
 *
 * Index writes, entry deletions and saves into the project file run in order on a writer thread
 * of the catalogue's own, so an edit made on the main thread never waits on the disk. save() and
 * flush() wait for the writes queued before them. The destructor never waits: the writer and the
 * store go to the global thread pool, which runs the writes still queued, saves into project files
 * included, and then deletes the store's work folder.
 **/
class RenderCatalogue
    : public QObject {
    Q_OBJECT

public:
    explicit RenderCatalogue(const CatalogueStoragePtr& storage, QObject* parent = nullptr);
    ~RenderCatalogue() override;

    static std::string newEntryId();

    CatalogueStoragePtr storage() const;

    // Replaces the entries with the index's. warnings get the index entries that could not be read.
    bool load(std::vector<std::string>* warnings, std::string* error);

    /**
     * @brief load() on the writer thread, once every save into bundlePath started before the call,
     * by any catalogue alive or gone, has ended, so the index read is the one those saves put in.
     * Entries added meanwhile are kept after the loaded ones, and auto options set meanwhile win
     * over the loaded ones. Saves into bundles queued meanwhile run after the load, with its
     * entries; a failure to load is reported as saveFailed().
     **/
    void loadAfterBundleCopies(const QString& bundlePath);

    // Whether a loadAfterBundleCopies() has not run yet.
    bool isLoadPending() const;
    bool save(std::string* error);

    // Gives entry an id when it has none, appends it and returns the id.
    std::string add(const CatalogueEntry& entry);
    bool remove(const std::string& id);
    bool rename(const std::string& id, const std::string& name);
    bool setStarred(const std::string& id, bool starred);
    bool setNotes(const std::string& id, const std::string& notes);

    // Runs edit on the entry under the lock. The index is saved unless the entry stays live.
    bool updateEntry(const std::string& id, const std::function<void(CatalogueEntry&)>& edit);

    std::vector<CatalogueEntry> entries() const;
    bool find(const std::string& id, CatalogueEntry* entry) const;
    QString absolutePath(const std::string& member) const;

    Serialization::CatalogueAutoOptions autoOptions() const;
    void setAutoOptions(const Serialization::CatalogueAutoOptions& options);

    enum class BundleSaveOutcome {
        // filePath holds the project and the catalogue.
        eComplete,
        // The catalogue could not go in; filePath holds the project without it.
        eProjectOnly,
        // Neither went in; the project is left in projectArchive.
        eFailed,
        // A later save, or followBundle(), took over before anything was published.
        eSuperseded,
    };

    /**
     * @brief Puts the catalogue into the project file at filePath on the writer thread, with the
     * index it has then. projectArchive is a complete bundle of the project without it, in
     * filePath's folder. When projectArchive is filePath, that bundle is published already, and a
     * bundle holding the catalogue as well later takes its place. Otherwise filePath keeps its previous contents
     * until the whole new bundle replaces it, after saveVersions backups were made; should the
     * catalogue fail to go in, projectArchive is published as it is and saveFailed() says so.
     * A later save to the same filePath, by any catalogue, supersedes a save still queued; saves to
     * other files still run, so each file a save published gets its catalogue. done, when given,
     * is called on the writer thread once the outcome is known, even after the catalogue is gone.
     **/
    void saveIntoBundle(const QString& projectArchive, const QString& filePath, int saveVersions,
                        const std::function<void(BundleSaveOutcome)>& done = std::function<void(BundleSaveOutcome)>());

    /**
     * @brief For a project file written at filePath outside the writer thread: makes every save
     * into filePath still queued or running give up, and keeps every writer from publishing until
     * the returned lock is released, so an older catalogue save can never replace the file written
     * under it.
     **/
    static std::unique_lock<std::mutex> supersedeSaves(const QString& filePath);

    // Blocks until no save into filePath is queued or running, in any catalogue alive or gone.
    static void waitForBundleCopies(const QString& filePath);

    // Whether a save into filePath is queued or running, in any catalogue alive or gone.
    static bool bundleCopiesRunning(const QString& filePath);

    // Runs task on the writer thread once every write queued so far has run.
    void afterQueuedWrites(std::function<void()> task);

    // After a save of the project that holds no catalogue: the store follows filePath all the same.
    void followBundle(const QString& filePath);

    // Blocks until every write queued so far has run.
    void flush();

    // The errors of saves done on the way, such as by add() or rename(), since the last call.
    std::vector<std::string> takeSaveErrors();

Q_SIGNALS:
    void entryAdded(const QString& id);
    void entryRemoved(const QString& id);
    void entryChanged(const QString& id);
    void entriesReset();
    void autoOptionsChanged();
    // The store reads from another project file or folder, so absolutePath() may have changed.
    void storageMoved();
    // A queued write failed; takeSaveErrors() returns it as well.
    void saveFailed(const QString& error);

private:
    class Writer;
    struct Shared;

    Serialization::CatalogueIndex indexLocked() const;
    void saveOrRecordLocked();
    void recordSaveError(const std::string& error);

    mutable std::recursive_mutex _mutex;
    CatalogueStoragePtr _storage;
    std::vector<CatalogueEntry> _entries;
    Serialization::CatalogueAutoOptions _autoOptions;
    std::vector<std::string> _saveErrors;
    std::atomic<bool> _loadPending { false };
    // Edits made while _loadPending, under _mutex: the load keeps them.
    bool _editedWhileLoading = false;
    bool _autoOptionsSetWhileLoading = false;
    // What the writer's tasks reach the catalogue through; they outlive it.
    std::shared_ptr<Shared> _shared;
    std::unique_ptr<Writer> _writer;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RenderCatalogue_h
