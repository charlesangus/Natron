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

#include "UtilityVolumeGrid.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <set>
#include <tuple>
#include <utility>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/NanoVdbUpload.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/VolumeFields.h"

#pragma push_macro("foreach")
#pragma push_macro("emit")
#undef foreach
#undef emit
#include <nanovdb/NanoVDB.h>
#pragma pop_macro("emit")
#pragma pop_macro("foreach")

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {

const nanovdb::NanoGrid<float>*
floatGridOf(const NanoVdbGrid& grid)
{
    if ((grid.type() != eNanoVdbGridFloat) || grid.words().empty()) {
        return nullptr;
    }

    const nanovdb::NanoGrid<float>* nano = reinterpret_cast<const nanovdb::NanoGrid<float>*>(grid.words().data());

    return (nano->gridType() == nanovdb::GridType::Float) ? nano : nullptr;
}

const TfToken&
openVdbAssetType()
{
    static const TfToken type("openvdbAsset");

    return type;
}

bool
stopped(const std::atomic<bool>* stop)
{
    return stop && stop->load(std::memory_order_relaxed);
}

std::string
megabytes(std::uint64_t bytes)
{
    return std::to_string((bytes + (1u << 20) - 1) >> 20) + " MB";
}

// A grid read by one scene is handed to any other that reads the same grid of the same file, so that a viewer and a
// render of one shot hold one copy. Entries go once no scene holds their grid.
struct SharedKey {
    std::string filePath;
    std::string gridName;
    int gridIndex = 0;
    std::int64_t mtimeSec = 0;
    std::int64_t mtimeNsec = 0;
    std::uint64_t size = 0;
    std::uint64_t inode = 0;

    bool operator<(const SharedKey& other) const
    {
        return std::tie(filePath, gridName, gridIndex, mtimeSec, mtimeNsec, size, inode)
            < std::tie(other.filePath, other.gridName, other.gridIndex, other.mtimeSec, other.mtimeNsec, other.size, other.inode);
    }
};

SharedKey
sharedKey(const std::string& filePath,
          const std::string& gridName,
          int gridIndex,
          const FileIdentity& identity)
{
    SharedKey key;

    key.filePath = filePath;
    key.gridName = gridName;
    key.gridIndex = gridIndex;
    key.mtimeSec = identity.mtimeSec;
    key.mtimeNsec = identity.mtimeNsec;
    key.size = identity.size;
    key.inode = identity.inode;

    return key;
}

std::mutex&
sharedMutex()
{
    static std::mutex mutex;

    return mutex;
}

std::map<SharedKey, std::weak_ptr<const UtilityVolumeGrid>>&
sharedGrids()
{
    static std::map<SharedKey, std::weak_ptr<const UtilityVolumeGrid>> grids;

    return grids;
}

// The keys whose grid a thread is reading now.
std::set<SharedKey>&
sharedReading()
{
    static std::set<SharedKey> reading;

    return reading;
}

std::condition_variable&
sharedReadEnded()
{
    static std::condition_variable ended;

    return ended;
}

enum class SharedClaim {
    eHeld,
    eClaimed,
    eStopped
};

// A render and a prepare of one scene, or two scenes, can ask for a grid at once: the first to ask reads it and the
// others wait for that read rather than read the file again. eClaimed leaves the read to the caller, who must end it
// with a SharedRead.
SharedClaim
claimShared(const SharedKey& key,
            const std::atomic<bool>* stop,
            UtilityVolumeGridConstPtr* grid)
{
    std::unique_lock<std::mutex> lock(sharedMutex());

    for (;;) {
        const auto found = sharedGrids().find(key);

        if (found != sharedGrids().end()) {
            *grid = found->second.lock();
            if (*grid) {
                return SharedClaim::eHeld;
            }
        }
        if (sharedReading().insert(key).second) {
            return SharedClaim::eClaimed;
        }
        if (stopped(stop)) {
            return SharedClaim::eStopped;
        }
        // Stop is a flag that notifies no one, so the wait wakes now and then to look at it.
        sharedReadEnded().wait_for(lock, std::chrono::milliseconds(10));
    }
}

// Ends a claimed read on every path out of it, keeping the grid read if any, and wakes the threads waiting on it.
class SharedRead {
public:
    explicit SharedRead(const SharedKey& key)
        : _key(key)
    {
    }

    SharedRead(const SharedRead&) = delete;
    SharedRead& operator=(const SharedRead&) = delete;

    ~SharedRead()
    {
        {
            std::lock_guard<std::mutex> lock(sharedMutex());

            sharedReading().erase(_key);
        }
        sharedReadEnded().notify_all();
    }

    void keep(const UtilityVolumeGridConstPtr& grid)
    {
        std::lock_guard<std::mutex> lock(sharedMutex());
        std::map<SharedKey, std::weak_ptr<const UtilityVolumeGrid>>& grids = sharedGrids();

        for (auto it = grids.begin(); it != grids.end();) {
            it = it->second.expired() ? grids.erase(it) : std::next(it);
        }
        grids[_key] = grid;
    }

private:
    const SharedKey _key;
};

bool
isReadScalarType(const std::string& valueType)
{
    return (valueType == "float") || (valueType == "double") || (valueType == "half");
}

} // anon namespace

std::uint64_t
UtilityVolumeGrid::byteSize() const
{
    return nano ? nano->byteSize() : 0;
}

float
UtilityVolumeGrid::valueAt(const GfVec3d& point) const
{
    const nanovdb::NanoGrid<float>* grid = nano ? floatGridOf(*nano) : nullptr;

    if (!grid) {
        return 0.f;
    }

    const nanovdb::Vec3d index = grid->worldToIndex(nanovdb::Vec3d(point[0], point[1], point[2]));

    return grid->getAccessor().getValue(nanovdb::Coord::Floor(index + nanovdb::Vec3d(0.5)));
}

UtilityVolumeGridConstPtr
UtilityVolumeGridSet::find(const TfToken& binding) const
{
    const auto found = grids.find(binding);

    return (found == grids.end()) ? UtilityVolumeGridConstPtr() : found->second;
}

UtilityVolumeGridPool::UtilityVolumeGridPool()
{
}

UtilityVolumeGridPool::~UtilityVolumeGridPool()
{
}

bool
UtilityVolumeGridPool::load(const UtilityScene::Field& field,
                            const FileIdentity& identity,
                            const std::atomic<bool>* stop,
                            Entry* entry)
{
    if (!identity.exists) {
        entry->problem = Problem::Listed;

        return true;
    }

    std::vector<VolumeFields::Grid> listed;
    std::string error;

    if (!VolumeFields::readGridsCached(field.filePath, &listed, &error)) {
        entry->problem = Problem::Listed;

        return true;
    }

    const std::string name = field.fieldName.GetString();
    const std::vector<const VolumeFields::Grid*> bound = VolumeFields::boundGrids(listed, name, field.fieldIndex);

    if (bound.empty()) {
        const bool named = std::any_of(listed.begin(), listed.end(), [&name](const VolumeFields::Grid& grid) { return grid.name == name; });

        // The stage's check weighs only the grid's name, so a file holding it but not at the index is named here.
        entry->problem = named ? Problem::Unreadable : Problem::Listed;
        entry->problemDetail = field.filePath + " (no grid " + name + " at index " + std::to_string(field.fieldIndex) + ")";

        return true;
    }

    const VolumeFields::Grid& described = *bound.front();
    // With no name every grid binds, and the first of them, which no same-named grid precedes, is read.
    const int index = name.empty() ? 0 : field.fieldIndex;

    if (!isReadScalarType(described.valueType)) {
        entry->problem = Problem::WrongType;
        entry->problemDetail = described.name + " is " + described.valueType;

        return true;
    }
    if (described.gridClass == "level set") {
        entry->problem = Problem::WrongType;
        entry->problemDetail = described.name + " is a level set";

        return true;
    }

    const SharedKey key = sharedKey(field.filePath, described.name, index, identity);

    const SharedClaim claim = claimShared(key, stop, &entry->grid);

    if (claim == SharedClaim::eHeld) {
        return true;
    }
    if (claim == SharedClaim::eStopped) {
        return false;
    }

    SharedRead read(key);

    if (stopped(stop)) {
        return false;
    }

    GeoVDBGridBaseConstPtr vdb;

    if (!geoReadVDBGrid(field.filePath, described.name, &vdb, &error, index, [stop]() { return stopped(stop); })) {
        if (stopped(stop)) {
            return false;
        }
        entry->problem = Problem::Unreadable;
        entry->problemDetail = field.filePath + " (" + error + ")";

        return true;
    }
    if (!vdb) {
        entry->problem = Problem::Unreadable;
        entry->problemDetail = field.filePath;

        return true;
    }
    ++_reads;
    if (stopped(stop)) {
        return false;
    }

    std::shared_ptr<const NanoVdbGrid> nano = nanoVdbConvert(vdb, &error);

    vdb.reset();

    const nanovdb::NanoGrid<float>* floats = nano ? floatGridOf(*nano) : nullptr;

    if (!floats) {
        entry->problem = Problem::Unreadable;
        entry->problemDetail = field.filePath + " (" + (error.empty() ? std::string("its grid could not be converted to NanoVDB") : error) + ")";

        return true;
    }

    std::shared_ptr<UtilityVolumeGrid> grid = std::make_shared<UtilityVolumeGrid>();

    grid->filePath = field.filePath;
    grid->gridName = described.name;
    grid->nano = nano;

    const nanovdb::Vec3d voxel = floats->voxelSize();

    grid->voxelSize = GfVec3d(voxel[0], voxel[1], voxel[2]);

    const nanovdb::CoordBBox box = floats->indexBBox();

    if (!box.empty()) {
        // Voxel centres sit at integer index coordinates, so the extents reach half a voxel past them.
        const nanovdb::Vec3d lo = nanovdb::Vec3d(box.min()[0], box.min()[1], box.min()[2]) - nanovdb::Vec3d(0.5);
        const nanovdb::Vec3d hi = nanovdb::Vec3d(box.max()[0], box.max()[1], box.max()[2]) + nanovdb::Vec3d(0.5);

        for (int corner = 0; corner < 8; ++corner) {
            const nanovdb::Vec3d index((corner & 1) ? hi[0] : lo[0], (corner & 2) ? hi[1] : lo[1], (corner & 4) ? hi[2] : lo[2]);
            const nanovdb::Vec3d world = floats->indexToWorld(index);

            grid->bounds.UnionWith(GfVec3d(world[0], world[1], world[2]));
        }
    }
    entry->grid = grid;
    read.keep(entry->grid);

    return true;
}

bool
UtilityVolumeGridPool::prepare(const UtilityScene::Snapshot& snapshot,
                               std::uint64_t budget,
                               const std::atomic<bool>* stop,
                               UtilityVolumeGridMap* grids,
                               const BindingFilter& filter)
{
    grids->clear();

    std::set<UtilityScene::VolumeId> placed;

    for (const UtilityScene::VolumeInstance& instance : snapshot.volumeInstances) {
        placed.insert(instance.volume);
    }

    std::set<SdfPath> read;
    std::vector<std::string> unreadable;
    std::vector<std::string> wrongType;
    std::vector<std::string> overBudget;
    std::uint64_t total = 0;

    for (const UtilityScene::VolumeId id : placed) {
        const auto volume = snapshot.volumes.find(id);

        if (volume == snapshot.volumes.end()) {
            continue;
        }

        std::shared_ptr<UtilityVolumeGridSet> set = std::make_shared<UtilityVolumeGridSet>();

        for (const UtilityScene::VolumeField& binding : volume->second.fields) {
            if ((binding.fieldPrimType != openVdbAssetType()) || (filter && !filter(volume->second, binding.name))) {
                continue;
            }

            const auto field = snapshot.fields.find(binding.fieldId);

            if (field == snapshot.fields.end()) {
                continue;
            }
            read.insert(binding.fieldId);
            if (stopped(stop)) {
                return false;
            }

            const FileIdentity identity = FileStampRegistry::statNow(field->second.filePath);
            UtilityVolumeGridConstPtr grid;
            Problem problem = Problem::None;
            std::string detail;
            bool held = false;
            {
                std::lock_guard<std::mutex> lock(_mutex);
                const auto found = _fields.find(binding.fieldId);

                if ((found != _fields.end()) && (found->second.filePath == field->second.filePath)
                    && (found->second.fieldName == field->second.fieldName) && (found->second.fieldIndex == field->second.fieldIndex)
                    && (found->second.identity == identity)) {
                    grid = found->second.grid;
                    problem = found->second.problem;
                    detail = found->second.problemDetail;
                    held = true;
                }
            }
            if (!held) {
                Entry entry;

                entry.filePath = field->second.filePath;
                entry.fieldName = field->second.fieldName;
                entry.fieldIndex = field->second.fieldIndex;
                entry.identity = identity;
                if (!load(field->second, identity, stop, &entry)) {
                    return false;
                }
                grid = entry.grid;
                problem = entry.problem;
                detail = entry.problemDetail;

                std::lock_guard<std::mutex> lock(_mutex);

                _fields[binding.fieldId] = std::move(entry);
            }

            const std::string label = volume->second.path.GetString() + " (" + binding.name.GetString() + "): " + detail;

            if (problem == Problem::Unreadable) {
                unreadable.push_back(label);
            } else if (problem == Problem::WrongType) {
                wrongType.push_back(label);
            }
            if (grid) {
                set->byteSize += grid->byteSize();
                set->grids[binding.name] = grid;
            }
        }
        if ((budget > 0) && (set->byteSize > 0) && (set->byteSize > budget - std::min(total, budget))) {
            overBudget.push_back(volume->second.path.GetString() + ": " + megabytes(set->byteSize) + " of grids, " + megabytes(budget - std::min(total, budget)) + " left");
            set->grids.clear();
            set->overBudget = true;
        } else {
            total += set->byteSize;
        }
        (*grids)[id] = set;
    }

    std::lock_guard<std::mutex> lock(_mutex);

    for (auto it = _fields.begin(); it != _fields.end();) {
        it = read.count(it->first) ? std::next(it) : _fields.erase(it);
    }
    _unreadable = std::move(unreadable);
    _wrongType = std::move(wrongType);
    _overBudget = std::move(overBudget);

    return true;
}

std::vector<std::string>
UtilityVolumeGridPool::problems() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<std::string> lines;

    const std::string name = "Natron Utility";
    const std::string found[] = {
        DelegateSupport::unreadableFieldsLine(name, _unreadable),
        DelegateSupport::wrongGridTypeLine(name, "it reads float, double and half fog grids", _wrongType),
        DelegateSupport::overBudgetLine(name, _overBudget),
    };

    for (const std::string& line : found) {
        if (!line.empty()) {
            lines.push_back(line);
        }
    }

    return lines;
}

std::size_t
UtilityVolumeGridPool::readCount() const
{
    return _reads.load();
}

NATRON_NAMESPACE_EXIT
