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
#include <map>
#include <optional>
#include <set>
#include <span>
#include <system_error>
#include <thread>
#include <utility>

#include <QtCore/QByteArray>
#include <QtCore/QDebug>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRunnable>
#include <QtCore/QSaveFile>
#include <QtCore/QTemporaryDir>
#include <QtCore/QThreadPool>
#include <QtCore/QUuid>

#include "Serialization/Bundle/ProjectBundle.h"
#include "Serialization/Bundle/ZipStore.h"
#include "Serialization/Yaml/YamlScalars.h"

#include "Engine/Project.h"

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
decodeIndex(std::string_view bytes,
            const std::string& origin,
            Serialization::CatalogueIndex* index,
            std::vector<std::string>* warnings,
            std::string* error)
{
    try {
        *index = Serialization::decodeCatalogueIndexYaml(bytes, warnings);
    } catch (const std::exception& e) {
        if (error) {
            *error = origin + ": " + e.what();
        }

        return false;
    }

    return true;
}

bool
readIndexFile(const QString& path,
              Serialization::CatalogueIndex* index,
              std::vector<std::string>* warnings,
              std::string* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = "could not read " + path.toStdString() + ": " + file.errorString().toStdString();
        }

        return false;
    }
    const QByteArray bytes = file.readAll();

    return decodeIndex(std::string_view(bytes.constData(), (std::size_t)bytes.size()), path.toStdString(), index, warnings, error);
}

bool
writeIndexFile(const QString& folder,
               const Serialization::CatalogueIndex& index,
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
    QDir().mkpath(folder);
    QSaveFile file(QDir(folder).filePath(QString::fromUtf8(kIndexMember)));
    if (!file.open(QIODevice::WriteOnly) || (file.write(text.data(), (qint64)text.size()) != (qint64)text.size()) || !file.commit()) {
        if (error) {
            *error = "could not write " + file.fileName().toStdString() + ": " + file.errorString().toStdString();
        }

        return false;
    }

    return true;
}

bool
isEntryId(const std::string& id)
{
    return !id.empty() && (id.find('/') == std::string::npos) && (id.find("..") == std::string::npos);
}

std::span<const std::byte>
textSpan(const std::string& text)
{
    return std::as_bytes(std::span<const char>(text.data(), text.size()));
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

QString
CatalogueEntry::frameLabel(double frame)
{
    return QString::fromUtf8("x") + QString::number(frame);
}

std::string
CatalogueEntry::defaultName(const std::string& label,
                            double frame)
{
    return label + " " + frameLabel(frame).toStdString();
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
    record.incomplete = entry.incomplete;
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
    entry.incomplete = record.incomplete;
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
    const QString path = absolutePath(kIndexMember);
    if (!QFileInfo::exists(path)) {
        *index = Serialization::CatalogueIndex();

        return true;
    }

    return readIndexFile(path, index, warnings, error);
}

bool
DirectoryCatalogueStorage::writeIndex(const Serialization::CatalogueIndex& index,
                                      std::string* error)
{
    return writeIndexFile(root(), index, error);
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
    if (!isEntryId(id)) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove_all(fsPath(absolutePath(id)), ec);
}

namespace {

bool
addFileMember(Serialization::ZipWriter& writer,
              const std::string& name,
              const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const qint64 size = file.size();
    if (size <= 0) {
        writer.addMember(name, std::span<const std::byte>());

        return true;
    }
    // Mapped rather than read, so that a large image costs no heap and is read once, by the CRC.
    if (uchar* mapped = file.map(0, size)) {
        writer.addMember(name, std::span<const std::byte>(reinterpret_cast<const std::byte*>(mapped), (std::size_t)size));
        file.unmap(mapped);

        return true;
    }
    const QByteArray bytes = file.readAll();
    writer.addMember(name, std::as_bytes(std::span<const char>(bytes.constData(), (std::size_t)bytes.size())));

    return true;
}

const char* const kLockFileName = ".lock";
const char* const kExtractSuffix = ".extract";

} // anon namespace

QString
CatalogueStorage::location() const
{
    return root();
}

bool
CatalogueStorage::materialize(const std::string& member,
                              std::string* error) const
{
    if (exists(member)) {
        return true;
    }
    if (error) {
        *error = "the catalogue holds no " + member;
    }

    return false;
}

bool
CatalogueStorage::isMaterialized(const std::string& member) const
{
    return exists(member);
}

void
CatalogueStorage::copyMembers(Serialization::ZipWriter& writer,
                              const std::string& prefix,
                              const std::vector<std::string>& members,
                              std::vector<std::string>* missing) const
{
    for (const std::string& member : members) {
        if (!materialize(member, nullptr) || !addFileMember(writer, prefix + member, absolutePath(member))) {
            if (missing) {
                missing->push_back(member);
            }
        }
    }
}

void
CatalogueStorage::followBundle(const QString& /*bundlePath*/)
{
}

void
CatalogueStorage::keepFiles()
{
}

struct ProjectCatalogueStorage::Bundle {
    explicit Bundle(const std::string& path)
        : archive(path)
    {
    }

    const Serialization::ZipMember* find(const std::string& member) const
    {
        return archive.find(prefix + member);
    }

    Serialization::ZipReader archive;
    std::string prefix;
};

ProjectCatalogueStorage::ProjectCatalogueStorage(const QString& workFolder,
                                                 const QString& bundlePath,
                                                 const QString& baseFolder)
    : _work(QDir(workFolder).absolutePath())
    , _bundlePath(bundlePath)
    , _baseFolder(baseFolder)
{
    QDir().mkpath(_work);
    _lock.reset(new QLockFile(QDir(_work).filePath(QString::fromUtf8(kLockFileName))));
    // Any age would let a second Natron take the folder from a session left open for long; a
    // lock whose process is gone is still found stale.
    _lock->setStaleLockTime(0);
    _lock->tryLock(0);
}

ProjectCatalogueStorage::~ProjectCatalogueStorage()
{
    const bool locked = isLocked();
    bool keep = false;
    {
        std::lock_guard<std::mutex> locker(_mutex);
        keep = _keep;
        _bundle.reset();
    }
    _lock.reset();
    if (locked && !keep) {
        std::error_code ec;
        std::filesystem::remove_all(fsPath(_work), ec);
    }
}

bool
ProjectCatalogueStorage::isLocked() const
{
    return _lock && _lock->isLocked();
}

bool
ProjectCatalogueStorage::isWorkFolderInUse(const QString& folder)
{
    QLockFile probe(QDir(folder).filePath(QString::fromUtf8(kLockFileName)));
    probe.setStaleLockTime(0);
    if (probe.tryLock(0)) {
        probe.unlock();

        return false;
    }

    return true;
}

QString
ProjectCatalogueStorage::bundlePath() const
{
    std::lock_guard<std::mutex> locker(_mutex);

    return _bundlePath;
}

std::shared_ptr<const ProjectCatalogueStorage::Bundle>
ProjectCatalogueStorage::bundle() const
{
    std::lock_guard<std::mutex> locker(_mutex);
    if (!_bundleOpened && !_bundlePath.isEmpty()) {
        _bundleOpened = true;
        try {
            std::shared_ptr<Bundle> opened = std::make_shared<Bundle>(_bundlePath.toStdString());
            const std::optional<std::string> root = Serialization::findBundleRoot(opened->archive);
            if (root) {
                opened->prefix = *root + std::string(Serialization::kBundleCatalogueFolder);
                _bundle = opened;
            }
        } catch (const std::exception& e) {
            qWarning() << "Could not read the render catalogue of" << _bundlePath << ":" << e.what();
        }
    }

    return _bundle;
}

QString
ProjectCatalogueStorage::workPath(const std::string& member) const
{
    return QDir(_work).filePath(QString::fromStdString(member));
}

QString
ProjectCatalogueStorage::baseFolderPath(const std::string& member) const
{
    std::lock_guard<std::mutex> locker(_mutex);
    if (_baseFolder.isEmpty()) {
        return QString();
    }

    return QDir(_baseFolder).filePath(QString::fromStdString(member));
}

QString
ProjectCatalogueStorage::root() const
{
    return _work;
}

QString
ProjectCatalogueStorage::location() const
{
    {
        std::lock_guard<std::mutex> locker(_mutex);
        if (!_bundlePath.isEmpty()) {
            return _bundlePath;
        }
        if (!_baseFolder.isEmpty()) {
            return _baseFolder;
        }
    }

    return _work;
}

bool
ProjectCatalogueStorage::isTemporary() const
{
    std::lock_guard<std::mutex> locker(_mutex);

    return _bundlePath.isEmpty() && _baseFolder.isEmpty();
}

bool
ProjectCatalogueStorage::readIndex(Serialization::CatalogueIndex* index,
                                   std::vector<std::string>* warnings,
                                   std::string* error)
{
    const QString work = workPath(kIndexMember);
    if (QFileInfo::exists(work)) {
        return readIndexFile(work, index, warnings, error);
    }
    const QString base = baseFolderPath(kIndexMember);
    if (!base.isEmpty() && QFileInfo::exists(base)) {
        return readIndexFile(base, index, warnings, error);
    }
    const std::shared_ptr<const Bundle> source = bundle();
    if (source && source->find(kIndexMember)) {
        const std::string name = source->prefix + kIndexMember;
        std::span<const std::byte> bytes;
        try {
            source->archive.verify(name);
            bytes = source->archive.data(name);
        } catch (const std::exception& e) {
            if (error) {
                *error = bundlePath().toStdString() + ": " + e.what();
            }

            return false;
        }

        return decodeIndex(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), bundlePath().toStdString() + ":" + name, index, warnings, error);
    }
    *index = Serialization::CatalogueIndex();

    return true;
}

bool
ProjectCatalogueStorage::writeIndex(const Serialization::CatalogueIndex& index,
                                    std::string* error)
{
    return writeIndexFile(_work, index, error);
}

QString
ProjectCatalogueStorage::absolutePath(const std::string& member) const
{
    const QString work = workPath(member);
    if (!QFileInfo::exists(work)) {
        const QString base = baseFolderPath(member);
        if (!base.isEmpty() && QFileInfo::exists(base)) {
            return base;
        }
    }

    return work;
}

bool
ProjectCatalogueStorage::exists(const std::string& member) const
{
    if (member.empty()) {
        return false;
    }
    if (QFileInfo::exists(workPath(member))) {
        return true;
    }
    const QString base = baseFolderPath(member);
    if (!base.isEmpty() && QFileInfo::exists(base)) {
        return true;
    }
    const std::shared_ptr<const Bundle> source = bundle();

    return source && source->find(member);
}

bool
ProjectCatalogueStorage::isMaterialized(const std::string& member) const
{
    if (member.empty()) {
        return false;
    }
    if (QFileInfo::exists(workPath(member))) {
        return true;
    }
    const QString base = baseFolderPath(member);

    return !base.isEmpty() && QFileInfo::exists(base);
}

bool
ProjectCatalogueStorage::materialize(const std::string& member,
                                     std::string* error) const
{
    if (member.empty()) {
        if (error) {
            *error = "no member named";
        }

        return false;
    }
    const QString work = workPath(member);
    if (QFileInfo::exists(work)) {
        return true;
    }
    const QString base = baseFolderPath(member);
    if (!base.isEmpty() && QFileInfo::exists(base)) {
        return true;
    }
    const std::shared_ptr<const Bundle> source = bundle();
    const Serialization::ZipMember* found = source ? source->find(member) : nullptr;
    if (!found) {
        if (error) {
            *error = "the catalogue holds no " + member;
        }

        return false;
    }
    std::lock_guard<std::mutex> locker(_extractMutex);
    if (QFileInfo::exists(work)) {
        return true;
    }
    std::span<const std::byte> bytes;
    try {
        source->archive.verify(found->name);
        bytes = source->archive.data(*found);
    } catch (const std::exception& e) {
        if (error) {
            *error = bundlePath().toStdString() + ": " + e.what();
        }

        return false;
    }
    const QString staging = work + QString::fromUtf8(kExtractSuffix);
    QDir().mkpath(QFileInfo(work).absolutePath());
    QFile out(staging);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) || (out.write(reinterpret_cast<const char*>(bytes.data()), (qint64)bytes.size()) != (qint64)bytes.size())) {
        if (error) {
            *error = "could not write " + staging.toStdString() + ": " + out.errorString().toStdString();
        }
        out.close();
        QFile::remove(staging);

        return false;
    }
    out.close();
    std::error_code ec;
    std::filesystem::rename(fsPath(staging), fsPath(work), ec);
    if (ec) {
        if (error) {
            *error = "could not store " + member + ": " + ec.message();
        }
        QFile::remove(staging);

        return false;
    }

    return true;
}

QString
ProjectCatalogueStorage::stagingPath(const std::string& member)
{
    const QString path = workPath(member) + QString::fromUtf8(kStagingSuffix);
    QDir().mkpath(QFileInfo(path).absolutePath());

    return path;
}

bool
ProjectCatalogueStorage::commitMember(const std::string& member,
                                      std::string* error)
{
    std::error_code ec;
    std::filesystem::rename(fsPath(workPath(member) + QString::fromUtf8(kStagingSuffix)), fsPath(workPath(member)), ec);
    if (ec) {
        if (error) {
            *error = "could not store " + member + ": " + ec.message();
        }

        return false;
    }

    return true;
}

void
ProjectCatalogueStorage::abandonMember(const std::string& member)
{
    QFile::remove(workPath(member) + QString::fromUtf8(kStagingSuffix));
}

void
ProjectCatalogueStorage::removeEntry(const std::string& id)
{
    if (!isEntryId(id)) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove_all(fsPath(workPath(id)), ec);
}

void
ProjectCatalogueStorage::copyMembers(Serialization::ZipWriter& writer,
                                     const std::string& prefix,
                                     const std::vector<std::string>& members,
                                     std::vector<std::string>* missing) const
{
    const std::shared_ptr<const Bundle> source = bundle();
    for (const std::string& member : members) {
        QString path = workPath(member);
        if (!QFileInfo::exists(path)) {
            path = baseFolderPath(member);
        }
        if (!path.isEmpty() && QFileInfo::exists(path) && addFileMember(writer, prefix + member, path)) {
            continue;
        }
        // Copied with the CRC the bundle has for it: the bytes are not read twice, and a damaged
        // member stays detectable when it is read out.
        if (const Serialization::ZipMember* found = source ? source->find(member) : nullptr) {
            writer.addMember(prefix + member, source->archive.data(*found), found->crc32);
            continue;
        }
        if (missing) {
            missing->push_back(member);
        }
    }
}

void
ProjectCatalogueStorage::followBundle(const QString& bundlePath)
{
    std::lock_guard<std::mutex> locker(_mutex);
    _bundlePath = bundlePath;
    _baseFolder.clear();
    _bundle.reset();
    _bundleOpened = false;
}

void
ProjectCatalogueStorage::keepFiles()
{
    std::lock_guard<std::mutex> locker(_mutex);
    _keep = true;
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

struct RenderCatalogue::Shared {
    // Held while reaching owner, so the catalogue cannot go meanwhile; taken before owner->_mutex.
    std::mutex ownerMutex;
    RenderCatalogue* owner = nullptr;
    // The index the catalogue had when it went, for the saves it left queued.
    Serialization::CatalogueIndex finalIndex;
    // Whether finalIndex's auto options were set while a load was pending, so the load keeps them.
    bool finalAutoOptionsSet = false;
    // Missing images already reported this session, so each save does not repeat them.
    std::set<std::string> reportedMissing;
};

namespace {

// Saves into project files are tracked per file across every catalogue, since a catalogue that
// went may still be saving into the file another one opens or saves to.
struct BundleCopies {
    std::mutex mutex;
    std::condition_variable idle;
    std::map<QString, unsigned> generations;
    // The ids of the saves queued or running into each file, numbered in the order they were queued.
    std::map<QString, std::set<U64>> running;
    U64 lastCopy = 0;
    // Held from the last generation check to the rename of a publish, by whichever thread publishes.
    std::mutex publishMutex;
};

BundleCopies&
bundleCopies()
{
    // Never destroyed: pool threads may still use it while statics are torn down.
    static BundleCopies* copies = new BundleCopies;

    return *copies;
}

QString
bundleCopyKey(const QString& filePath)
{
    return QFileInfo(filePath).absoluteFilePath();
}

unsigned
bundleCopyGeneration(const QString& key)
{
    BundleCopies& copies = bundleCopies();
    std::lock_guard<std::mutex> locker(copies.mutex);

    return copies.generations[key];
}

class BundleCopyRunning {
public:
    BundleCopyRunning(const QString& key,
                      U64 id)
        : _key(key)
        , _id(id)
    {
    }

    BundleCopyRunning(const BundleCopyRunning&) = delete;
    BundleCopyRunning& operator=(const BundleCopyRunning&) = delete;

    ~BundleCopyRunning()
    {
        BundleCopies& copies = bundleCopies();
        {
            std::lock_guard<std::mutex> locker(copies.mutex);
            std::map<QString, std::set<U64>>::iterator it = copies.running.find(_key);
            if (it != copies.running.end()) {
                it->second.erase(_id);
                if (it->second.empty()) {
                    copies.running.erase(it);
                }
            }
        }
        copies.idle.notify_all();
    }

private:
    QString _key;
    U64 _id;
};

// Drops the last references to a catalogue's store and writer on a pool thread. The writer runs
// what is still queued first; a temporary store then deletes its folder, images included.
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
    , _shared(std::make_shared<Shared>())
{
    _shared->owner = this;
    const std::shared_ptr<Shared> shared = _shared;
    _writer.reset(new Writer([shared](const std::string& error) {
        std::lock_guard<std::mutex> ownerLocker(shared->ownerMutex);
        if (shared->owner) {
            shared->owner->recordSaveError(error);
        }
    }));
}

RenderCatalogue::~RenderCatalogue()
{
    _writer->detachOwner();
    {
        std::lock_guard<std::mutex> ownerLocker(_shared->ownerMutex);
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        _shared->finalIndex = indexLocked();
        _shared->finalAutoOptionsSet = _autoOptionsSetWhileLoading;
        _shared->owner = nullptr;
    }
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

void
RenderCatalogue::loadAfterBundleCopies(const QString& bundlePath)
{
    const QString key = bundleCopyKey(bundlePath);
    U64 barrier = 0;
    {
        BundleCopies& copies = bundleCopies();
        std::lock_guard<std::mutex> locker(copies.mutex);
        barrier = copies.lastCopy;
    }
    CatalogueStoragePtr storage;
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        storage = _storage;
        _loadPending = true;
        _editedWhileLoading = false;
        _autoOptionsSetWhileLoading = false;
    }
    Writer* writer = _writer.get();
    const std::shared_ptr<Shared> shared = _shared;
    _writer->post([shared, writer, storage, key, barrier]() {
        {
            BundleCopies& copies = bundleCopies();
            std::unique_lock<std::mutex> locker(copies.mutex);
            copies.idle.wait(locker, [&copies, &key, barrier]() {
                const std::map<QString, std::set<U64>>::const_iterator it = copies.running.find(key);

                return (it == copies.running.end()) || (*it->second.begin() > barrier);
            });
        }
        Serialization::CatalogueIndex index;
        std::vector<std::string> warnings;
        std::string error;
        const bool read = storage->readIndex(&index, &warnings, &error);
        std::vector<CatalogueEntry> loaded;
        if (read) {
            for (const Serialization::CatalogueIndexEntry& record : index.entries) {
                CatalogueEntry entry = fromIndexEntry(record);
                entry.imageMissing = !storage->exists(entry.imagePath);
                loaded.push_back(entry);
            }
        }
        {
            std::lock_guard<std::mutex> ownerLocker(shared->ownerMutex);
            RenderCatalogue* owner = shared->owner;
            if (owner) {
                {
                    std::lock_guard<std::recursive_mutex> locker(owner->_mutex);
                    if (read) {
                        std::set<std::string> ids;
                        for (const CatalogueEntry& entry : loaded) {
                            ids.insert(entry.id);
                        }
                        for (const CatalogueEntry& entry : owner->_entries) {
                            if (ids.insert(entry.id).second) {
                                loaded.push_back(entry);
                            }
                        }
                        owner->_entries.swap(loaded);
                        if (!owner->_autoOptionsSetWhileLoading) {
                            owner->_autoOptions = index.autoOptions;
                        }
                    }
                    owner->_loadPending = false;
                    // An index write queued meanwhile holds the entries without the loaded ones.
                    if (read && owner->_editedWhileLoading) {
                        owner->saveOrRecordLocked();
                    }
                }
                if (read) {
                    Q_EMIT owner->entriesReset();
                    Q_EMIT owner->autoOptionsChanged();
                }
            } else if (read) {
                // The catalogue went meanwhile: the saves it left queued take the loaded entries too.
                std::set<std::string> ids;
                for (const Serialization::CatalogueIndexEntry& record : index.entries) {
                    ids.insert(record.id);
                }
                for (const Serialization::CatalogueIndexEntry& record : shared->finalIndex.entries) {
                    if (ids.insert(record.id).second) {
                        index.entries.push_back(record);
                    }
                }
                shared->finalIndex.entries.swap(index.entries);
                if (!shared->finalAutoOptionsSet) {
                    shared->finalIndex.autoOptions = index.autoOptions;
                }
            }
        }
        if (!read) {
            writer->reportFailure(error);
        }
    });
}

bool
RenderCatalogue::isLoadPending() const
{
    return _loadPending;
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
    if (_loadPending) {
        _editedWhileLoading = true;
    }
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
        if (_loadPending) {
            _autoOptionsSetWhileLoading = true;
        }
        saveOrRecordLocked();
    }
    Q_EMIT autoOptionsChanged();
}

void
RenderCatalogue::saveIntoBundle(const QString& projectArchive,
                                const QString& filePath,
                                int saveVersions,
                                const std::function<void(BundleSaveOutcome)>& done)
{
    const QString key = bundleCopyKey(filePath);
    // Behind a pending load, the save must not supersede the saves that load waits for, or the
    // catalogue they carry would never reach the file the load reads: it supersedes once it runs.
    const bool afterLoad = _loadPending;
    unsigned generation = 0;
    U64 copyId = 0;
    {
        BundleCopies& copies = bundleCopies();
        std::lock_guard<std::mutex> locker(copies.mutex);
        if (!afterLoad) {
            generation = ++copies.generations[key];
        }
        copyId = ++copies.lastCopy;
        copies.running[key].insert(copyId);
    }
    CatalogueStoragePtr storage;
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        storage = _storage;
    }
    Writer* writer = _writer.get();
    const std::shared_ptr<Shared> shared = _shared;
    _writer->post([shared, writer, storage, projectArchive, filePath, key, saveVersions, afterLoad, generation, copyId, done]() mutable {
        const BundleCopyRunning running(key, copyId);
        if (afterLoad) {
            BundleCopies& copies = bundleCopies();
            std::lock_guard<std::mutex> locker(copies.mutex);
            generation = ++copies.generations[key];
        }
        const bool published = (projectArchive == filePath);
        auto finish = [&done](BundleSaveOutcome outcome) {
            if (done) {
                done(outcome);
            }
        };
        if (bundleCopyGeneration(key) != generation) {
            if (!published) {
                QFile::remove(projectArchive);
            }
            finish(BundleSaveOutcome::eSuperseded);

            return;
        }
        Serialization::CatalogueIndex index;
        {
            std::lock_guard<std::mutex> ownerLocker(shared->ownerMutex);
            if (shared->owner) {
                std::lock_guard<std::recursive_mutex> locker(shared->owner->_mutex);
                index = shared->owner->indexLocked();
            } else {
                index = shared->finalIndex;
            }
        }
        std::vector<std::string> members;
        for (const Serialization::CatalogueIndexEntry& record : index.entries) {
            const CatalogueEntry entry = fromIndexEntry(record);
            for (const std::string* member : { &entry.imagePath, &entry.thumbnailPath, &entry.graphPath }) {
                if (!member->empty()) {
                    members.push_back(*member);
                }
            }
        }
        QString combined;
        std::vector<std::string> missing;
        try {
            const Serialization::ZipReader source(projectArchive.toStdString());
            const std::optional<std::string> root = Serialization::findBundleRoot(source);
            if (!root) {
                throw std::runtime_error(projectArchive.toStdString() + " is not a project bundle");
            }
            std::string mimeType(Serialization::kNatronProjectMimeType);
            for (const std::string& name : { *root + "mimetype", std::string("mimetype") }) {
                if (const Serialization::ZipMember* member = source.find(name)) {
                    const std::span<const std::byte> bytes = source.data(*member);
                    mimeType.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                    break;
                }
            }
            const std::string indexYaml = Serialization::encodeCatalogueIndexYaml(index);
            const std::string folder(Serialization::kBundleCatalogueFolder);
            combined = Project::writeProjectFileToTemporary(filePath, [&](Serialization::ZipOutput& output) {
                Serialization::ZipWriter zip(output, mimeType, root->empty() ? std::string() : root->substr(0, root->size() - 1));
                for (const Serialization::ZipMember& member : source.members()) {
                    if (!member.name.starts_with(*root) || (member.name.back() == '/')) {
                        continue;
                    }
                    const std::string relative = member.name.substr(root->size());
                    if ((relative == "mimetype") || relative.starts_with(folder)) {
                        continue;
                    }
                    zip.addMember(relative, source.data(member), member.crc32);
                }
                zip.addMember(folder + kIndexMember, textSpan(indexYaml));
                storage->copyMembers(zip, folder, members, &missing);
                zip.finish();
            });
            {
                std::lock_guard<std::mutex> publishLocker(bundleCopies().publishMutex);
                if (bundleCopyGeneration(key) != generation) {
                    QFile::remove(combined);
                    if (!published) {
                        QFile::remove(projectArchive);
                    }
                    finish(BundleSaveOutcome::eSuperseded);

                    return;
                }
                if (!published) {
                    Project::rotateBackups(filePath, saveVersions);
                }
                Project::publishProjectFile(combined, filePath, false);
            }
            combined.clear();
            if (!published) {
                QFile::remove(projectArchive);
            }
        } catch (const std::exception& e) {
            if (!combined.isEmpty()) {
                QFile::remove(combined);
            }
            std::string error = "The render catalogue could not be saved in " + filePath.toStdString() + ": " + e.what() + ". Its snapshots are kept in " + storage->root().toStdString() + ".";
            BundleSaveOutcome outcome = published ? BundleSaveOutcome::eProjectOnly : BundleSaveOutcome::eFailed;
            if (!published) {
                // The project itself must not be lost with the catalogue.
                std::lock_guard<std::mutex> publishLocker(bundleCopies().publishMutex);
                if (bundleCopyGeneration(key) != generation) {
                    QFile::remove(projectArchive);
                    finish(BundleSaveOutcome::eSuperseded);

                    return;
                }
                try {
                    Project::rotateBackups(filePath, saveVersions);
                    Project::publishProjectFile(projectArchive, filePath, false);
                    outcome = BundleSaveOutcome::eProjectOnly;
                } catch (const std::exception& publishError) {
                    error += " The project was not saved either (" + std::string(publishError.what()) + "); it is in " + projectArchive.toStdString() + ".";
                }
            }
            storage->keepFiles();
            writer->reportFailure(error);
            finish(outcome);

            return;
        }
        storage->followBundle(filePath);
        std::vector<std::string> unreported;
        {
            std::lock_guard<std::mutex> ownerLocker(shared->ownerMutex);
            if (shared->owner) {
                Q_EMIT shared->owner->storageMoved();
            }
            for (const std::string& member : missing) {
                if (shared->reportedMissing.insert(member).second) {
                    unreported.push_back(member);
                }
            }
        }
        if (!unreported.empty()) {
            std::string list;
            for (const std::string& member : unreported) {
                list += (list.empty() ? "" : ", ") + member;
            }
            writer->reportFailure("The render catalogue saved in " + filePath.toStdString() + " lacks files that were missing: " + list);
        }
        finish(BundleSaveOutcome::eComplete);
    });
}

std::unique_lock<std::mutex>
RenderCatalogue::supersedeSaves(const QString& filePath)
{
    BundleCopies& copies = bundleCopies();
    std::unique_lock<std::mutex> publishLocker(copies.publishMutex);
    {
        std::lock_guard<std::mutex> locker(copies.mutex);
        ++copies.generations[bundleCopyKey(filePath)];
    }

    return publishLocker;
}

void
RenderCatalogue::waitForBundleCopies(const QString& filePath)
{
    const QString key = bundleCopyKey(filePath);
    BundleCopies& copies = bundleCopies();
    std::unique_lock<std::mutex> locker(copies.mutex);
    copies.idle.wait(locker, [&copies, &key]() { return copies.running.find(key) == copies.running.end(); });
}

bool
RenderCatalogue::bundleCopiesRunning(const QString& filePath)
{
    const QString key = bundleCopyKey(filePath);
    BundleCopies& copies = bundleCopies();
    std::lock_guard<std::mutex> locker(copies.mutex);

    return copies.running.find(key) != copies.running.end();
}

void
RenderCatalogue::afterQueuedWrites(std::function<void()> task)
{
    _writer->post(std::move(task));
}

void
RenderCatalogue::followBundle(const QString& filePath)
{
    CatalogueStoragePtr storage;
    {
        std::lock_guard<std::recursive_mutex> locker(_mutex);
        storage = _storage;
    }
    const std::shared_ptr<Shared> shared = _shared;
    _writer->post([shared, storage, filePath]() {
        storage->followBundle(filePath);
        std::lock_guard<std::mutex> ownerLocker(shared->ownerMutex);
        if (shared->owner) {
            Q_EMIT shared->owner->storageMoved();
        }
    });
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
