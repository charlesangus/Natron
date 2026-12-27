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

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <QtCore/QObject>
#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Serialization/Yaml/CatalogueIndexYaml.h"

NATRON_NAMESPACE_ENTER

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

    // A temporary store holds the catalogue of a project not saved yet, and is deleted with it.
    virtual bool isTemporary() const = 0;

    // A store without an index reads as an empty catalogue.
    virtual bool readIndex(Serialization::CatalogueIndex* index, std::vector<std::string>* warnings, std::string* error) = 0;
    virtual bool writeIndex(const Serialization::CatalogueIndex& index, std::string* error) = 0;

    virtual QString absolutePath(const std::string& member) const = 0;
    virtual bool exists(const std::string& member) const = 0;

    // The path to write a member to before commitMember() renames it into place.
    virtual QString stagingPath(const std::string& member) = 0;
    virtual bool commitMember(const std::string& member, std::string* error) = 0;
    virtual void abandonMember(const std::string& member) = 0;

    virtual void removeEntry(const std::string& id) = 0;

    // Moves every file to root, which becomes the store's root and is not temporary.
    virtual bool moveTo(const QString& root, std::string* error) = 0;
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

    // <project folder>/<project name without extension>.catalogue
    static QString folderForProject(const QString& projectFilePath);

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
    bool moveTo(const QString& root, std::string* error) override;

private:
    mutable std::mutex _mutex;
    QString _root;
    bool _temporary;
};

/**
 * @brief The snapshots of one project. Every method is safe from any thread; the notifications are
 * sent from the thread that made the change, outside the lock.
 *
 * Index writes, entry deletions and moves run in order on a writer thread of the catalogue's own,
 * so an edit made on the main thread never waits on the disk. save(), moveTo() and flush() wait
 * for the writes queued before them; the destructor waits for them too, and hands the store to
 * the global thread pool so that a temporary store is deleted off the calling thread.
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

    bool moveTo(const QString& root, std::string* error);
    // As moveTo() without waiting: storageMoved() or saveFailed() follows.
    void moveToLater(const QString& root);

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
    // The store's root changed, so every absolutePath() did.
    void storageMoved();
    // A queued write failed; takeSaveErrors() returns it as well.
    void saveFailed(const QString& error);

private:
    class Writer;

    Serialization::CatalogueIndex indexLocked() const;
    void saveOrRecordLocked();
    void recordSaveError(const std::string& error);

    mutable std::recursive_mutex _mutex;
    CatalogueStoragePtr _storage;
    std::vector<CatalogueEntry> _entries;
    Serialization::CatalogueAutoOptions _autoOptions;
    std::vector<std::string> _saveErrors;
    std::unique_ptr<Writer> _writer;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_RenderCatalogue_h
