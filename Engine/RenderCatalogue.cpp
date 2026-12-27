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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "RenderCatalogue.h"

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <future>
#include <system_error>
#include <thread>
#include <utility>

#include <QtCore/QByteArray>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRunnable>
#include <QtCore/QSaveFile>
#include <QtCore/QTemporaryDir>
#include <QtCore/QThreadPool>
#include <QtCore/QUuid>

#include "Serialization/Yaml/YamlScalars.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kIndexMember = "index.yaml";
const char* const kStagingSuffix = ".partial";

std::filesystem::path
fsPath(const QString& path)
{
    return std::filesystem::path(path.toStdString());
}

std::string
statusName(CatalogueEntryStatusEnum status)
{
    switch (status) {
    case eCatalogueEntryStatusStopped:
        return "stopped";
    case eCatalogueEntryStatusFailed:
        return "failed";
    case eCatalogueEntryStatusComplete:
        break;
    }

    return "complete";
}

CatalogueEntryStatusEnum
statusOf(const std::string& name)
{
    if (name == "stopped") {
        return eCatalogueEntryStatusStopped;
    }
    if (name == "failed") {
        return eCatalogueEntryStatusFailed;
    }

    return eCatalogueEntryStatusComplete;
}

bool
moveTree(const std::filesystem::path& from,
         const std::filesystem::path& to,
         std::string* error)
{
    std::error_code ec;
    std::filesystem::remove_all(to, ec);
    ec.clear();
    std::filesystem::rename(from, to, ec);
    if (!ec) {
        return true;
    }
    // rename() cannot cross file systems, as from the temporary folder to a project on another disk.
    ec.clear();
    std::filesystem::copy(from, to, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        if (error) {
            *error = "could not move " + from.string() + " to " + to.string() + ": " + ec.message();
        }

        return false;
    }
    std::filesystem::remove_all(from, ec);

    return true;
}

} // anon namespace

std::string
CatalogueEntry::imageMember(const std::string& id)
{
    return id + "/image.exr";
}

std::string
CatalogueEntry::thumbnailMember(const std::string& id)
{
    return id + "/thumb.png";
}

std::string
CatalogueEntry::graphMember(const std::string& id)
{
    return id + "/graph.ntpz";
}

Serialization::CatalogueIndexEntry
toIndexEntry(const CatalogueEntry& entry)
{
    Serialization::CatalogueIndexEntry record;
    record.id = entry.id;
    record.name = entry.name;
    record.autoSnap = entry.autoSnap;
    record.starred = entry.starred;
    record.notes = entry.notes;
    record.createdAt = entry.createdAt;
    record.sourceNodeId = entry.sourceNodeId;
    record.sourceNodeName = entry.sourceNodeName;
    record.frame = entry.frame;
    record.view = entry.view;
    record.renderMs = entry.renderMs;
    record.width = entry.width;
    record.height = entry.height;
    record.pixelAspectRatio = entry.pixelAspectRatio;
    record.status = statusName(entry.status);
    record.statusMessage = entry.statusMessage;
    record.imagePath = entry.imagePath;
    record.thumbnailPath = entry.thumbnailPath;
    record.graphPath = entry.graphPath;
    record.layers = entry.layers;

    return record;
}

CatalogueEntry
fromIndexEntry(const Serialization::CatalogueIndexEntry& record)
{
    CatalogueEntry entry;
    entry.id = record.id;
    entry.name = record.name;
    entry.autoSnap = record.autoSnap;
    entry.starred = record.starred;
    entry.notes = record.notes;
    entry.createdAt = record.createdAt;
    entry.sourceNodeId = record.sourceNodeId;
    entry.sourceNodeName = record.sourceNodeName;
    entry.frame = record.frame;
    entry.view = record.view;
    entry.renderMs = record.renderMs;
    entry.width = record.width;
    entry.height = record.height;
    entry.pixelAspectRatio = record.pixelAspectRatio;
    entry.status = statusOf(record.status);
    entry.statusMessage = record.statusMessage;
    entry.imagePath = record.imagePath;
    entry.thumbnailPath = record.thumbnailPath;
    entry.graphPath = record.graphPath;
    entry.layers = record.layers;

    return entry;
}

CatalogueStorage::~CatalogueStorage()
{
}

DirectoryCatalogueStorage::DirectoryCatalogueStorage(const QString& root)
    : _root(root)
    , _temporary(root.isEmpty())
{
    if (_temporary) {
        QTemporaryDir dir(QDir::tempPath() + QString::fromUtf8("/natron-catalogue-XXXXXX"));
        dir.setAutoRemove(false);
        _root = dir.path();
    }
}

DirectoryCatalogueStorage::~DirectoryCatalogueStorage()
{
    if (_temporary && !_root.isEmpty()) {
        std::error_code ec;
        std::filesystem::remove_all(fsPath(_root), ec);
    }
}

QString
DirectoryCatalogueStorage::folderForProject(const QString& projectFilePath)
{
    const QFileInfo info(projectFilePath);

    return info.absoluteDir().filePath(info.completeBaseName() + QString::fromUtf8(".catalogue"));
}

QString
DirectoryCatalogueStorage::root() const
{
    std::lock_guard<std::mutex> locker(_mutex);

    return _root;
}

bool
DirectoryCatalogueStorage::isTemporary() const
{
    std::lock_guard<std::mutex> locker(_mutex);

    return _temporary;
}

bool
DirectoryCatalogueStorage::readIndex(Serialization::CatalogueIndex* index,
                                     std::vector<std::string>* warnings,
                                     std::string* error)
{
    QFile file(absolutePath(kIndexMember));
    if (!file.exists()) {
        *index = Serialization::CatalogueIndex();

        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = "could not read " + file.fileName().toStdString() + ": " + file.errorString().toStdString();
        }

        return false;
    }
    const QByteArray bytes = file.readAll();
    try {
        *index = Serialization::decodeCatalogueIndexYaml(std::string_view(bytes.constData(), (std::size_t)bytes.size()), warnings);
    } catch (const std::exception& e) {
        if (error) {
            *error = file.fileName().toStdString() + ": " + e.what();
        }

        return false;
    }

    return true;
}

bool
DirectoryCatalogueStorage::writeIndex(const Serialization::CatalogueIndex& index,
                                      std::string* error)
{
    std::string text;
    try {
        text = Serialization::encodeCatalogueIndexYaml(index);
    } catch (const std::exception& e) {
        if (error) {
            *error = e.what();
        }

        return false;
    }
    QDir().mkpath(root());
    QSaveFile file(absolutePath(kIndexMember));
    if (!file.open(QIODevice::WriteOnly) || (file.write(text.data(), (qint64)text.size()) != (qint64)text.size()) || !file.commit()) {
        if (error) {
            *error = "could not write " + file.fileName().toStdString() + ": " + file.errorString().toStdString();
        }

        return false;
    }

    return true;
}

QString
DirectoryCatalogueStorage::absolutePath(const std::string& member) const
{
    return QDir(root()).filePath(QString::fromStdString(member));
}

bool
DirectoryCatalogueStorage::exists(const std::string& member) const
{
    return !member.empty() && QFileInfo::exists(absolutePath(member));
}

QString
DirectoryCatalogueStorage::stagingPath(const std::string& member)
{
    const QString path = absolutePath(member) + QString::fromUtf8(kStagingSuffix);
    QDir().mkpath(QFileInfo(path).absolutePath());

    return path;
}

bool
DirectoryCatalogueStorage::commitMember(const std::string& member,
                                        std::string* error)
{
    std::error_code ec;
    std::filesystem::rename(fsPath(absolutePath(member) + QString::fromUtf8(kStagingSuffix)), fsPath(absolutePath(member)), ec);
    if (ec) {
        if (error) {
            *error = "could not store " + member + ": " + ec.message();
        }

        return false;
    }

    return true;
}

void
DirectoryCatalogueStorage::abandonMember(const std::string& member)
{
    QFile::remove(absolutePath(member) + QString::fromUtf8(kStagingSuffix));
}

void
DirectoryCatalogueStorage::removeEntry(const std::string& id)
{
    if (id.empty() || (id.find('/') != std::string::npos) || (id.find("..") != std::string::npos)) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove_all(fsPath(absolutePath(id)), ec);
}

bool
DirectoryCatalogueStorage::moveTo(const QString& newRoot,
                                  std::string* error)
{
    std::lock_guard<std::mutex> locker(_mutex);
    const QString target = QDir(newRoot).absolutePath();
    if (QDir(_root).absolutePath() == target) {
        _temporary = false;

        return true;
    }
    if (!QDir().mkpath(target)) {
        if (error) {
            *error = "could not create " + target.toStdString();
        }

        return false;
    }
    const std::filesystem::path from = fsPath(_root);
    const std::filesystem::path to = fsPath(target);
    std::error_code ec;
    if (std::filesystem::exists(from, ec)) {
        for (const std::filesystem::directory_entry& member : std::filesystem::directory_iterator(from, ec)) {
            if (!moveTree(member.path(), to / member.path().filename(), error)) {
                return false;
            }
        }
        if (_temporary) {
            std::filesystem::remove_all(from, ec);
        }
    }
    _root = target;
    _temporary = false;

    return true;
}

class RenderCatalogue::Writer {
public:
    typedef std::function<void(const std::string&)> FailureHandler;

    explicit Writer(const FailureHandler& failed)
        : _failed(failed)
    {
        _thread = std::thread([this]() { run(); });
    }

    ~Writer()
    {
        {
            std::lock_guard<std::mutex> locker(_mutex);
            _stopping = true;
        }
        _wake.notify_all();
        _thread.join();
    }

    void post(std::function<void()> task)
    {
        {
            std::lock_guard<std::mutex> locker(_mutex);
            _tasks.push_back(std::move(task));
        }
        _wake.notify_all();
    }

    // Index writes fold into the one still queued, which then writes the latest index.
    void postIndex(const CatalogueStoragePtr& storage,
                   const Serialization::CatalogueIndex& index)
    {
        {
            std::lock_guard<std::mutex> locker(_mutex);
            _index = index;
            _indexStorage = storage;
            if (!_indexQueued) {
                _indexQueued = true;
                _tasks.push_back([this]() { writeQueuedIndex(); });
            }
        }
        _wake.notify_all();
    }

    bool runAndWait(const std::function<bool(std::string*)>& task,
                    std::string* error)
    {
        std::promise<std::pair<bool, std::string>> done;
        std::future<std::pair<bool, std::string>> result = done.get_future();
        post([&task, &done]() {
            std::string message;
            const bool ok = task(&message);
            done.set_value(std::make_pair(ok, message));
        });
        const std::pair<bool, std::string> outcome = result.get();
        if (!outcome.first && error) {
            *error = outcome.second;
        }

        return outcome.first;
    }

    void flush()
    {
        std::unique_lock<std::mutex> locker(_mutex);
        _idle.wait(locker, [this]() { return _tasks.empty() && !_busy; });
    }

    void reportFailure(const std::string& error)
    {
        FailureHandler failed;
        {
            std::lock_guard<std::mutex> locker(_mutex);
            failed = _failed;
        }
        if (failed) {
            failed(error);
        }
    }

    void detachOwner()
    {
        std::lock_guard<std::mutex> locker(_mutex);
        _failed = FailureHandler();
    }

private:
    void run()
    {
        std::unique_lock<std::mutex> locker(_mutex);
        for (;;) {
            _wake.wait(locker, [this]() { return _stopping || !_tasks.empty(); });
            if (_tasks.empty()) {
                return;
            }
            std::function<void()> task = std::move(_tasks.front());
            _tasks.pop_front();
            _busy = true;
            locker.unlock();
            task();
            locker.lock();
            _busy = false;
            if (_tasks.empty()) {
                _idle.notify_all();
            }
        }
    }

    void writeQueuedIndex()
    {
        Serialization::CatalogueIndex index;
        CatalogueStoragePtr storage;
        {
            std::lock_guard<std::mutex> locker(_mutex);
            index = std::move(_index);
            _index = Serialization::CatalogueIndex();
            storage = std::move(_indexStorage);
            _indexQueued = false;
        }
        std::string error;
        if (storage && !storage->writeIndex(index, &error)) {
            reportFailure(error);
        }
    }

    std::mutex _mutex;
    std::condition_variable _wake;
    std::condition_variable _idle;
    std::deque<std::function<void()>> _tasks;
    bool _indexQueued = false;
    Serialization::CatalogueIndex _index;
    CatalogueStoragePtr _indexStorage;
    bool _busy = false;
    bool _stopping = false;
    FailureHandler _failed;
    std::thread _thread;
};

namespace {

// Drops the last references to a catalogue's store and writer on a pool thread: a temporary
// store deletes its folder, images included, when it goes.
class CatalogueRelease
    : public QRunnable {
public:
    CatalogueRelease(CatalogueStoragePtr storage,
                     std::shared_ptr<void> writer)
        : _storage(std::move(storage))
        , _writer(std::move(writer))
    {
    }

    void run() override
    {
        _writer.reset();
        _storage.reset();
    }

private:
    CatalogueStoragePtr _storage;
    std::shared_ptr<void> _writer;
};

} // anon namespace

RenderCatalogue::RenderCatalogue(const CatalogueStoragePtr& storage,
                                 QObject* parent)
    : QObject(parent)
    , _storage(storage)
    , _writer(new Writer([this](const std::string& error) { recordSaveError(error); }))
{
}

RenderCatalogue::~RenderCatalogue()
{
    _writer->flush();
    _writer->detachOwner();
    std::shared_ptr<void> writer(_writer.release(), [](void* w) { delete static_cast<Writer*>(w); });
    CatalogueStoragePtr storage;
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        storage.swap(_storage);
    }
    QThreadPool::globalInstance()->start(new CatalogueRelease(std::move(storage), std::move(writer)));
}

std::string
RenderCatalogue::newEntryId()
{
    return QUuid::createUuid().toString(QUuid::Id128).toStdString();
}

CatalogueStoragePtr
RenderCatalogue::storage() const
{
    std::lock_guard<std::recursive_mutex> locker(_mutex);

    return _storage;
}

bool
RenderCatalogue::load(std::vector<std::string>* warnings,
                      std::string* error)
{
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        Serialization::CatalogueIndex index;
        if (!_storage->readIndex(&index, warnings, error)) {
            return false;
        }
        _entries.clear();
        for (const Serialization::CatalogueIndexEntry& record : index.entries) {
            CatalogueEntry entry = fromIndexEntry(record);
            entry.imageMissing = !_storage->exists(entry.imagePath);
            _entries.push_back(entry);
        }
        _autoOptions = index.autoOptions;
    }
    Q_EMIT entriesReset();
    Q_EMIT autoOptionsChanged();

    return true;
}

Serialization::CatalogueIndex
RenderCatalogue::indexLocked() const
{
    Serialization::CatalogueIndex index;
    index.autoOptions = _autoOptions;
    for (const CatalogueEntry& entry : _entries) {
        if (!entry.live) {
            index.entries.push_back(toIndexEntry(entry));
        }
    }

    return index;
}

void
RenderCatalogue::saveOrRecordLocked()
{
    _writer->postIndex(_storage, indexLocked());
}

void
RenderCatalogue::recordSaveError(const std::string& error)
{
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        _saveErrors.push_back(error);
    }
    Q_EMIT saveFailed(QString::fromStdString(error));
}

bool
RenderCatalogue::save(std::string* error)
{
    Serialization::CatalogueIndex index;
    CatalogueStoragePtr storage;
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        index = indexLocked();
        storage = _storage;
    }

    return _writer->runAndWait([&storage, &index](std::string* message) {
        return storage->writeIndex(index, message);
    },
                               error);
}

void
RenderCatalogue::flush()
{
    _writer->flush();
}

std::string
RenderCatalogue::add(const CatalogueEntry& entry)
{
    CatalogueEntry added = entry;
    if (added.id.empty()) {
        added.id = newEntryId();
    }
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        _entries.push_back(added);
        if (!added.live) {
            saveOrRecordLocked();
        }
    }
    Q_EMIT entryAdded(QString::fromStdString(added.id));

    return added.id;
}

bool
RenderCatalogue::remove(const std::string& id)
{
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        std::vector<CatalogueEntry>::iterator it = _entries.begin();
        while ((it != _entries.end()) && (it->id != id)) {
            ++it;
        }
        if (it == _entries.end()) {
            return false;
        }
        _entries.erase(it);
        saveOrRecordLocked();
        const CatalogueStoragePtr storage = _storage;
        _writer->post([storage, id]() { storage->removeEntry(id); });
    }
    Q_EMIT entryRemoved(QString::fromStdString(id));

    return true;
}

bool
RenderCatalogue::updateEntry(const std::string& id,
                             const std::function<void(CatalogueEntry&)>& edit)
{
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        CatalogueEntry* found = nullptr;
        for (CatalogueEntry& entry : _entries) {
            if (entry.id == id) {
                found = &entry;
                break;
            }
        }
        if (!found) {
            return false;
        }
        const bool wasLive = found->live;
        edit(*found);
        found->id = id;
        if (!found->live || !wasLive) {
            saveOrRecordLocked();
        }
    }
    Q_EMIT entryChanged(QString::fromStdString(id));

    return true;
}

bool
RenderCatalogue::rename(const std::string& id,
                        const std::string& name)
{
    return updateEntry(id, [&name](CatalogueEntry& entry) {
        entry.name = name;
        entry.autoSnap = false;
    });
}

bool
RenderCatalogue::setStarred(const std::string& id,
                            bool starred)
{
    return updateEntry(id, [starred](CatalogueEntry& entry) {
        entry.starred = starred;
        if (starred) {
            entry.autoSnap = false;
        }
    });
}

bool
RenderCatalogue::setNotes(const std::string& id,
                          const std::string& notes)
{
    return updateEntry(id, [&notes](CatalogueEntry& entry) {
        entry.notes = notes;
    });
}

std::vector<CatalogueEntry>
RenderCatalogue::entries() const
{
    std::lock_guard<std::recursive_mutex> locker(_mutex);

    return _entries;
}

bool
RenderCatalogue::find(const std::string& id,
                      CatalogueEntry* entry) const
{
    std::lock_guard<std::recursive_mutex> locker(_mutex);
    for (const CatalogueEntry& candidate : _entries) {
        if (candidate.id == id) {
            if (entry) {
                *entry = candidate;
            }

            return true;
        }
    }

    return false;
}

QString
RenderCatalogue::absolutePath(const std::string& member) const
{
    return storage()->absolutePath(member);
}

Serialization::CatalogueAutoOptions
RenderCatalogue::autoOptions() const
{
    std::lock_guard<std::recursive_mutex> locker(_mutex);

    return _autoOptions;
}

void
RenderCatalogue::setAutoOptions(const Serialization::CatalogueAutoOptions& options)
{
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        if (_autoOptions == options) {
            return;
        }
        _autoOptions = options;
        saveOrRecordLocked();
    }
    Q_EMIT autoOptionsChanged();
}

bool
RenderCatalogue::moveTo(const QString& root,
                        std::string* error)
{
    Serialization::CatalogueIndex index;
    CatalogueStoragePtr storage;
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        index = indexLocked();
        storage = _storage;
    }
    const bool moved = _writer->runAndWait([&storage, &index, &root](std::string* message) {
        return storage->moveTo(root, message) && storage->writeIndex(index, message);
    },
                                           error);
    if (moved) {
        Q_EMIT storageMoved();
    }

    return moved;
}

void
RenderCatalogue::moveToLater(const QString& root)
{
    std::lock_guard<std::recursive_mutex> locker(_mutex);
    const CatalogueStoragePtr storage = _storage;
    Writer* writer = _writer.get();
    _writer->post([this, writer, storage, root]() {
        std::string error;
        if (storage->moveTo(root, &error)) {
            Q_EMIT storageMoved();
        } else {
            writer->reportFailure(error);
        }
    });
    saveOrRecordLocked();
}

std::vector<std::string>
RenderCatalogue::takeSaveErrors()
{
    std::lock_guard<std::recursive_mutex> locker(_mutex);
    std::vector<std::string> errors;
    errors.swap(_saveErrors);

    return errors;
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_RenderCatalogue.cpp"
