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
#include <utility>

#include "Engine/FileStampRegistry.h"
#include "Engine/Geo/GeoVDBDisplayMesh.h"

#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/tokens.h>
#include <pxr/usd/usdVol/volume.h>

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace LevelSetFields {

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
    volume->timeVarying = false;
    bool fog = false;
    const UsdStagePtr stage = prim.GetStage();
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
        // Only the first grid is read, not the whole file.
        std::vector<std::string> names;
        read = geoVDBFileGridNames(field.file, &names, error) && !names.empty();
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
    }
    _abort = true;
    _wake.notify_all();
    if (_thread.joinable()) {
        _thread.join();
    }
}

LevelSetGridLoader::Key
LevelSetGridLoader::keyOf(const LevelSetFields::Field& field) const
{
    Key key;
    key.field = field;
    key.stamp = FileStampRegistry::instance().stamp(field.file);

    return key;
}

GeoVDBGridConstPtr
LevelSetGridLoader::find(const LevelSetFields::Field& field,
                         bool* failed,
                         std::string* error)
{
    const Key key = keyOf(field);
    std::lock_guard<std::mutex> lock(_mutex);
    const auto it = _index.find(key);
    if (failed) {
        *failed = false;
    }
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
    std::deque<Key> queue;
    for (const LevelSetFields::Field& field : fields) {
        Key key = keyOf(field);
        if (std::find(queue.begin(), queue.end(), key) == queue.end()) {
            queue.push_back(std::move(key));
        }
    }
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_quit) {
            return;
        }
        queue.erase(std::remove_if(queue.begin(), queue.end(), [this](const Key& key) { return _index.count(key) != 0; }), queue.end());
        if (_busy) {
            const auto it = std::find(queue.begin(), queue.end(), _current);
            if (it != queue.end()) {
                queue.erase(it);
            } else {
                _abort = true;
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
LevelSetGridLoader::run()
{
    for (;;) {
        Key job;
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
            _abort = false;
            ++_reads;
        }
        std::function<void()> startHook;
        {
            std::lock_guard<std::mutex> lock(_listenerMutex);
            startHook = _startHook;
        }
        if (startHook) {
            startHook();
        }
        const GeoVDBAbortFunc aborted = [this]() { return _abort.load(); };
        Entry entry;
        GeoVDBGridBaseConstPtr read;
        std::string error;
        if (LevelSetFields::readGrid(job.field, &read, &error, aborted)) {
            GeoVDBGridConstPtr grid = std::make_shared<const GeoVDBGrid>(std::move(read));
            if (!grid->computeHashes(aborted)) {
                continue;
            }
            entry.bytes = grid->getSizeInBytes();
            entry.grid = std::move(grid);
        } else if (_abort) {
            continue;
        } else {
            entry.error = error;
        }
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_quit) {
                return;
            }
            insertLocked(job, std::move(entry));
            ++_landed;
        }
        std::lock_guard<std::mutex> lock(_listenerMutex);
        if (_listener) {
            _listener();
        }
    }
}

NATRON_NAMESPACE_EXIT
