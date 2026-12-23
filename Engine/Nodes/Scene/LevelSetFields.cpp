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

#include "LevelSetFields.h"

#include <algorithm>
#include <set>
#include <utility>

#include "Engine/FileStampRegistry.h"
#include "Engine/Geo/GeoVDBDisplayMesh.h"

#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/tokens.h>
#include <pxr/usd/usdVol/volume.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace LevelSetFields {

namespace {

    std::set<SdfPath>
    pathToRoot(UsdPrim prim)
    {
        std::set<SdfPath> paths;
        for (; prim && !prim.IsPseudoRoot(); prim = prim.GetParent()) {
            paths.insert(prim.GetPath());
        }

        return paths;
    }

    // Only the prims above one of the two and not the other move the field relative to the volume.
    bool
    placementMightBeTimeVarying(const UsdPrim& field,
                                const UsdPrim& volume)
    {
        const std::set<SdfPath> fieldPath = pathToRoot(field);
        const std::set<SdfPath> volumePath = pathToRoot(volume);
        const UsdStagePtr stage = field.GetStage();
        const auto varies = [&stage](const std::set<SdfPath>& paths,
                                     const std::set<SdfPath>& shared) {
            for (const SdfPath& path : paths) {
                if (shared.count(path)) {
                    continue;
                }
                const UsdGeomXformable xformable(stage->GetPrimAtPath(path));
                if (xformable && xformable.TransformMightBeTimeVarying()) {
                    return true;
                }
            }

            return false;
        };

        return varies(fieldPath, volumePath) || varies(volumePath, fieldPath);
    }

} // namespace

TfToken
typeNameIgnoring(const UsdPrim& prim,
                 const SdfLayerHandle& ignored)
{
    for (const SdfPrimSpecHandle& spec : prim.GetPrimStack()) {
        if (!spec || (ignored && (spec->GetLayer() == ignored))) {
            continue;
        }
        const TfToken type = spec->GetTypeName();
        if (!type.IsEmpty()) {
            return type;
        }
    }

    return TfToken();
}

bool
collectVolume(const UsdPrim& prim,
              UsdTimeCode time,
              Volume* volume)
{
    volume->path = prim.GetPath();
    volume->fields.clear();
    volume->toVolume.clear();
    volume->timeVarying = false;
    bool fog = false;
    const UsdStagePtr stage = prim.GetStage();
    UsdGeomXformCache xforms(time);
    GfMatrix4d worldToVolume(1.);
    bool volumePlaced = false;
    for (const auto& binding : UsdVolVolume(prim).GetFieldPaths()) {
        const UsdPrim fieldPrim = stage->GetPrimAtPath(binding.second);
        if (!fieldPrim || !fieldPrim.IsA<UsdVolOpenVDBAsset>()) {
            continue;
        }
        const UsdVolOpenVDBAsset asset(fieldPrim);
        const UsdAttribute classAttr = asset.GetFieldClassAttr();
        const UsdAttribute fileAttr = asset.GetFilePathAttr();
        const UsdAttribute nameAttr = asset.GetFieldNameAttr();
        const UsdAttribute indexAttr = asset.GetFieldIndexAttr();
        for (const UsdAttribute& attr : { classAttr, fileAttr, nameAttr, indexAttr }) {
            if (attr && attr.ValueMightBeTimeVarying()) {
                volume->timeVarying = true;
            }
        }
        TfToken fieldClass;
        classAttr.Get(&fieldClass, time);
        if (fieldClass == UsdVolTokens->fogVolume) {
            fog = true;
            continue;
        }
        if (fieldClass != UsdVolTokens->levelSet) {
            continue;
        }
        SdfAssetPath file;
        fileAttr.Get(&file, time);
        Field field;
        field.path = binding.second;
        field.file = file.GetResolvedPath().empty() ? file.GetAssetPath() : file.GetResolvedPath();
        if (field.file.empty()) {
            continue;
        }
        TfToken gridName;
        nameAttr.Get(&gridName, time);
        field.gridName = gridName.GetString();
        indexAttr.Get(&field.index, time);
        if (!volumePlaced) {
            worldToVolume = xforms.GetLocalToWorldTransform(prim).GetInverse();
            volumePlaced = true;
        }
        volume->toVolume.push_back(xforms.GetLocalToWorldTransform(fieldPrim) * worldToVolume);
        if (!volume->timeVarying && placementMightBeTimeVarying(fieldPrim, prim)) {
            volume->timeVarying = true;
        }
        volume->fields.push_back(std::move(field));
    }

    return !fog && !volume->fields.empty();
}

bool
readGrid(const Field& field,
         GeoVDBGridBaseConstPtr* grid,
         std::string* error,
         const GeoVDBAbortFunc& aborted)
{
    grid->reset();
    bool read = false;
    if (field.gridName.empty()) {
        // Only the first grid is read, not the whole file; the helper grid is never that one.
        std::vector<std::string> names;
        read = geoVDBFileGridNames(field.file, &names, error);
        names.erase(std::remove(names.begin(), names.end(), std::string(kGeoVDBOnesGridName)), names.end());
        read = read && !names.empty();
        if (read) {
            read = geoReadVDBGrid(field.file, names.front(), grid, error, 0, aborted);
        } else if (error->empty()) {
            *error = field.file + " holds no grid";
        }
    } else {
        read = geoReadVDBGrid(field.file, field.gridName, grid, error, field.index, aborted);
    }
    if (read && aborted && aborted()) {
        read = false;
        *error = "the read was stopped";
    }
    if (read && !geoVDBDisplaysAsSurface(**grid)) {
        read = false;
        *error = "the grid " + field.gridName + " of " + field.file + " is not a float or double level set";
    }
    if (!read) {
        grid->reset();
    }

    return read;
}

} // namespace LevelSetFields

std::size_t
LevelSetGridLoader::Key::Hash::operator()(const Key& key) const
{
    std::size_t h = SdfPath::Hash()(key.field.path);
    const auto mix = [&h](std::size_t v) {
        h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    };
    mix(std::hash<std::string>()(key.field.file));
    mix(std::hash<std::string>()(key.field.gridName));
    mix(std::hash<int>()(key.field.index));
    mix(std::hash<U64>()(key.stamp));

    return h;
}

namespace {

// Stopped reads still take disk bandwidth and memory until OpenVDB returns: past this many, the
// next read waits for the oldest to end.
const std::size_t kMaxStoppedReads = 4;

} // namespace

struct LevelSetGridLoader::Read {
    std::mutex mutex;
    std::condition_variable changed;
    bool done = false;
    std::atomic<bool> stopped { false };
    // Whether entry is the read's result: false when it was stopped.
    bool landed = false;
    Entry entry;

    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopped = true;
        }
        changed.notify_all();
    }

    bool hasEnded()
    {
        std::lock_guard<std::mutex> lock(mutex);

        return done;
    }
};

LevelSetGridLoader::LevelSetGridLoader(std::size_t budgetBytes)
    : _budget(budgetBytes)
{
    _thread = std::thread([this]() { run(); });
}

LevelSetGridLoader::~LevelSetGridLoader()
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _quit = true;
        _queue.clear();
        if (_read) {
            _read->stop();
        }
    }
    _wake.notify_all();
    if (_thread.joinable()) {
        _thread.join();
    }
    for (auto& stopped : _stopped) {
        if (stopped.first.joinable()) {
            stopped.first.join();
        }
    }
}

bool
LevelSetGridLoader::recordedKey(const LevelSetFields::Field& field,
                                Key* key)
{
    key->field = field;

    return FileStampRegistry::instance().recordedStamp(field.file, &key->stamp);
}

GeoVDBGridConstPtr
LevelSetGridLoader::find(const LevelSetFields::Field& field,
                         bool* failed,
                         std::string* error)
{
    if (failed) {
        *failed = false;
    }
    Key key;
    if (!recordedKey(field, &key)) {
        return GeoVDBGridConstPtr();
    }
    std::lock_guard<std::mutex> lock(_mutex);
    const auto it = _index.find(key);
    if (it == _index.end()) {
        return GeoVDBGridConstPtr();
    }
    _entries.splice(_entries.begin(), _entries, it->second);
    const Entry& entry = it->second->second;
    if (!entry.grid) {
        if (failed) {
            *failed = true;
        }
        if (error) {
            *error = entry.error;
        }
    }

    return entry.grid;
}

void
LevelSetGridLoader::insertLocked(const Key& key,
                                 Entry entry)
{
    const auto found = _index.find(key);
    if (found != _index.end()) {
        _bytes -= found->second->second.bytes;
        _entries.erase(found->second);
        _index.erase(found);
    }
    _bytes += entry.bytes;
    _entries.emplace_front(key, std::move(entry));
    _index.emplace(key, _entries.begin());
    while ((_bytes > _budget) && (_entries.size() > 1)) {
        _bytes -= _entries.back().second.bytes;
        _index.erase(_entries.back().first);
        _entries.pop_back();
    }
}

void
LevelSetGridLoader::request(const std::vector<LevelSetFields::Field>& fields)
{
    std::deque<LevelSetFields::Field> queue;
    std::vector<Key> recorded;
    for (const LevelSetFields::Field& field : fields) {
        if (std::find(queue.begin(), queue.end(), field) != queue.end()) {
            continue;
        }
        queue.push_back(field);
        Key key;
        if (recordedKey(field, &key)) {
            recorded.push_back(std::move(key));
        }
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_quit) {
            return;
        }
        for (const Key& key : recorded) {
            if (_index.count(key)) {
                queue.erase(std::find(queue.begin(), queue.end(), key.field));
            }
        }
        if (_busy && !_currentStopped) {
            const auto it = std::find(queue.begin(), queue.end(), _current);
            if (it != queue.end()) {
                queue.erase(it);
            } else {
                _currentStopped = true;
                if (_read) {
                    _read->stop();
                }
            }
        }
        _queue.swap(queue);
    }
    _wake.notify_all();
}

void
LevelSetGridLoader::setListener(const std::function<void()>& listener)
{
    std::lock_guard<std::mutex> lock(_listenerMutex);
    _listener = listener;
}

void
LevelSetGridLoader::notify()
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _notify = true;
    }
    _wake.notify_all();
}

void
LevelSetGridLoader::setStartHook(const std::function<void()>& hook)
{
    std::lock_guard<std::mutex> lock(_listenerMutex);
    _startHook = hook;
}

void
LevelSetGridLoader::setReadHook(const std::function<void(const LevelSetFields::Field&)>& hook)
{
    std::lock_guard<std::mutex> lock(_listenerMutex);
    _readHook = hook;
}

bool
LevelSetGridLoader::isIdle() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return !_busy && _queue.empty();
}

U64
LevelSetGridLoader::getLandedCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _landed;
}

U64
LevelSetGridLoader::getReadCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _reads;
}

std::size_t
LevelSetGridLoader::getSizeInBytes() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _bytes;
}

void
LevelSetGridLoader::reapStopped(std::size_t room)
{
    for (auto it = _stopped.begin(); it != _stopped.end();) {
        if (it->second->hasEnded()) {
            it->first.join();
            it = _stopped.erase(it);
        } else {
            ++it;
        }
    }
    while (_stopped.size() > room) {
        _stopped.front().first.join();
        _stopped.erase(_stopped.begin());
    }
}

void
LevelSetGridLoader::run()
{
    for (;;) {
        LevelSetFields::Field job;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            _busy = false;
            _wake.wait(lock, [this]() { return _quit || _notify || !_queue.empty(); });
            if (_quit) {
                return;
            }
            if (_notify) {
                _notify = false;
                lock.unlock();
                std::lock_guard<std::mutex> listenerLock(_listenerMutex);
                if (_listener) {
                    _listener();
                }
                continue;
            }
            job = std::move(_queue.front());
            _queue.pop_front();
            _busy = true;
            _current = job;
            _currentStopped = false;
        }
        std::function<void()> startHook;
        std::function<void(const LevelSetFields::Field&)> readHook;
        {
            std::lock_guard<std::mutex> lock(_listenerMutex);
            startHook = _startHook;
            readHook = _readHook;
        }
        if (startHook) {
            startHook();
        }
        reapStopped(kMaxStoppedReads - 1);
        FileIdentity recorded;
        Key key;
        key.field = job;
        key.stamp = FileStampRegistry::instance().stamp(job.file, &recorded);
        const std::shared_ptr<Read> read = std::make_shared<Read>();
        bool cached = false;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_quit) {
                return;
            }
            if (_currentStopped) {
                continue;
            }
            // Already read under this stamp: only its record was missing when find() looked.
            cached = _index.count(key) != 0;
            if (cached) {
                ++_landed;
            } else {
                _read = read;
                ++_reads;
            }
        }
        if (!cached) {
            std::thread worker([read, job, recorded, readHook]() {
                const GeoVDBAbortFunc aborted = [&read]() { return read->stopped.load(); };
                Entry entry;
                bool landed = true;
                if (readHook) {
                    readHook(job);
                }
                GeoVDBGridBaseConstPtr grid;
                std::string error;
                if (FileStampRegistry::statNow(job.file) != recorded) {
                    entry.error = FileStampRegistry::changedOnDiskMessage(job.file);
                } else if (!LevelSetFields::readGrid(job, &grid, &error, aborted)) {
                    landed = !aborted();
                    entry.error = error;
                } else if (FileStampRegistry::statNow(job.file) != recorded) {
                    // The file changed on disk during the read, so the grid may mix old and new data.
                    entry.error = FileStampRegistry::changedOnDiskMessage(job.file);
                } else {
                    GeoVDBGridConstPtr loaded = std::make_shared<const GeoVDBGrid>(std::move(grid));
                    landed = loaded->computeHashes(aborted);
                    entry.bytes = loaded->getSizeInBytes();
                    entry.grid = std::move(loaded);
                }
                {
                    std::lock_guard<std::mutex> lock(read->mutex);
                    read->landed = landed && !read->stopped;
                    read->entry = std::move(entry);
                    read->done = true;
                }
                read->changed.notify_all();
            });
            bool landed = false;
            Entry entry;
            {
                std::unique_lock<std::mutex> lock(read->mutex);
                read->changed.wait(lock, [&read]() { return read->done || read->stopped; });
                if (read->done) {
                    landed = read->landed;
                    entry = std::move(read->entry);
                }
            }
            if (read->hasEnded()) {
                worker.join();
            } else {
                _stopped.emplace_back(std::move(worker), read);
            }
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _read.reset();
                if (_quit) {
                    return;
                }
                if (!landed) {
                    continue;
                }
                insertLocked(key, std::move(entry));
                ++_landed;
            }
        }
        std::lock_guard<std::mutex> lock(_listenerMutex);
        if (_listener) {
            _listener();
        }
    }
}

NATRON_NAMESPACE_EXIT
