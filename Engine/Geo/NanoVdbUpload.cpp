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

#include "NanoVdbUpload.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <iterator>
#include <list>
#include <mutex>
#include <new>
#include <utility>

#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/GpuContext.h"

#define NANOVDB_USE_OPENVDB
#pragma push_macro("foreach")
#pragma push_macro("emit")
#undef foreach
#undef emit
#include <nanovdb/tools/CreateNanoGrid.h>
#pragma pop_macro("emit")
#pragma pop_macro("foreach")

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

// NanoVDB's own alignment of a grid in memory, which PNanoVDB's node offsets assume.
constexpr std::uint64_t kGridAlignment = 32;

void
setError(std::string* error,
         const std::string& message)
{
    if (error) {
        *error = message;
    }
}

template <typename HandleT>
std::shared_ptr<const NanoVdbGrid>
copyOf(NanoVdbGridTypeEnum type,
       const HandleT& handle,
       std::string* error)
{
    const std::uint64_t bytes = handle.bufferSize();
    if (!handle.data() || (bytes == 0)) {
        setError(error, "the VDB could not be converted to NanoVDB");

        return std::shared_ptr<const NanoVdbGrid>();
    }

    return std::make_shared<const NanoVdbGrid>(type, handle.data(), (std::size_t)bytes);
}

template <typename GridT>
openvdb::FloatGrid::ConstPtr
floatCopyOf(const GridT& grid)
{
    const openvdb::FloatGrid::Ptr floats = openvdb::FloatGrid::create(std::make_shared<openvdb::FloatTree>(grid.tree()));

    floats->setTransform(grid.transform().copy());
    floats->setName(grid.getName());
    floats->setGridClass(grid.getGridClass());

    return floats;
}

#ifdef NATRON_HAVE_GPU
std::string
describe(const std::string& what,
         const gpu::GpuStatus& status)
{
    return what + (status.message.empty() ? std::string() : ": " + status.message);
}
#endif

} // anonymous namespace

void
NanoVdbGrid::AlignedDelete::operator()(std::uint32_t* words) const
{
    ::operator delete[](words, std::align_val_t(kGridAlignment));
}

void
NanoVdbGrid::allocate(std::size_t count)
{
    _count = count;
    _words.reset(static_cast<std::uint32_t*>(::operator new[](std::max<std::size_t>(count, 1) * sizeof(std::uint32_t), std::align_val_t(kGridAlignment))));
}

NanoVdbGrid::NanoVdbGrid(NanoVdbGridTypeEnum type,
                         const std::vector<std::uint32_t>& words)
    : _type(type)
{
    allocate(words.size());
    std::copy(words.begin(), words.end(), _words.get());
}

NanoVdbGrid::NanoVdbGrid(NanoVdbGridTypeEnum type,
                         const void* data,
                         std::size_t bytes)
    : _type(type)
{
    allocate((bytes + sizeof(std::uint32_t) - 1) / sizeof(std::uint32_t));
    _words[_count ? _count - 1 : 0] = 0u;
    std::memcpy(_words.get(), data, bytes);
}

std::shared_ptr<const NanoVdbGrid>
nanoVdbConvert(const GeoVDBGridBaseConstPtr& grid,
               std::string* error)
{
    if (!grid) {
        setError(error, "there is no VDB to convert to NanoVDB");

        return std::shared_ptr<const NanoVdbGrid>();
    }
    if (!grid->transform().isLinear()) {
        setError(error, "the VDB " + grid->getName() + " has a transform that is not linear, which NanoVDB cannot hold");

        return std::shared_ptr<const NanoVdbGrid>();
    }
    try {
        if (const openvdb::FloatGrid::ConstPtr floats = openvdb::GridBase::constGrid<openvdb::FloatGrid>(grid)) {
            return copyOf(eNanoVdbGridFloat, nanovdb::tools::createNanoGrid(*floats, nanovdb::tools::StatsMode::BBox, nanovdb::CheckMode::Disable), error);
        }
        if (const openvdb::Vec3SGrid::ConstPtr vectors = openvdb::GridBase::constGrid<openvdb::Vec3SGrid>(grid)) {
            return copyOf(eNanoVdbGridVec3f, nanovdb::tools::createNanoGrid(*vectors, nanovdb::tools::StatsMode::BBox, nanovdb::CheckMode::Disable), error);
        }
        // NanoVDB's float grids are what nanovdbgrid.slang reads, so wider and narrower scalars become floats.
        openvdb::FloatGrid::ConstPtr converted;
        if (const openvdb::DoubleGrid::ConstPtr doubles = openvdb::GridBase::constGrid<openvdb::DoubleGrid>(grid)) {
            converted = floatCopyOf(*doubles);
        } else if (const openvdb::HalfGrid::ConstPtr halves = openvdb::GridBase::constGrid<openvdb::HalfGrid>(grid)) {
            converted = floatCopyOf(*halves);
        }
        if (converted) {
            return copyOf(eNanoVdbGridFloat, nanovdb::tools::createNanoGrid(*converted, nanovdb::tools::StatsMode::BBox, nanovdb::CheckMode::Disable), error);
        }
    } catch (const std::exception& e) {
        setError(error, "the VDB " + grid->getName() + " could not be converted to NanoVDB: " + e.what());

        return std::shared_ptr<const NanoVdbGrid>();
    }
    setError(error, "the VDB " + grid->getName() + " holds neither floats nor float vectors");

    return std::shared_ptr<const NanoVdbGrid>();
}

struct NanoVdbDeviceGrids::Impl {
    std::vector<std::shared_ptr<const NanoVdbGrid>> grids;
    std::vector<std::uint32_t> offsets;
#ifdef NATRON_HAVE_GPU
    gpu::GpuBufferHandle buffer;
#endif
};

NanoVdbDeviceGrids::NanoVdbDeviceGrids()
    : _imp(new Impl)
{
}

NanoVdbDeviceGrids::~NanoVdbDeviceGrids() = default;

bool
NanoVdbDeviceGrids::holds(std::span<const std::shared_ptr<const NanoVdbGrid>> grids) const
{
    return std::equal(grids.begin(), grids.end(), _imp->grids.begin(), _imp->grids.end());
}

std::uint32_t
NanoVdbDeviceGrids::offset(std::size_t index) const
{
    return (index < _imp->offsets.size()) ? _imp->offsets[index] : kNoGrid;
}

#ifndef NATRON_HAVE_GPU

std::unique_ptr<NanoVdbDeviceGrids>
NanoVdbDeviceGrids::upload(gpu::GpuRuntime&,
                           std::span<const std::shared_ptr<const NanoVdbGrid>>,
                           std::string* error)
{
    setError(error, "built without the GPU backend");

    return std::unique_ptr<NanoVdbDeviceGrids>();
}

gpu::GpuBuffer*
NanoVdbDeviceGrids::buffer() const
{
    return nullptr;
}

#else // NATRON_HAVE_GPU

std::unique_ptr<NanoVdbDeviceGrids>
NanoVdbDeviceGrids::upload(gpu::GpuRuntime& runtime,
                           std::span<const std::shared_ptr<const NanoVdbGrid>> grids,
                           std::string* error)
{
    std::vector<std::uint64_t> offsets;
    std::uint64_t bytes = 0;
    for (const std::shared_ptr<const NanoVdbGrid>& grid : grids) {
        if (!grid) {
            offsets.push_back(kNoGrid);
            continue;
        }
        bytes = (bytes + kGridAlignment - 1) / kGridAlignment * kGridAlignment;
        offsets.push_back(bytes);
        bytes += grid->byteSize();
    }

    std::uint64_t maxBytes = 0;
    {
        std::unique_ptr<gpu::GpuRecordContext> probe;
        const gpu::GpuStatus st = runtime.newRecordContext(probe);
        if (!st || !probe) {
            setError(error, describe("the GPU could not record", st));

            return std::unique_ptr<NanoVdbDeviceGrids>();
        }
        maxBytes = probe->maxScratchBytes();
    }
    // PNanoVDB addresses bytes with 32 bits, and kNoGrid must name no grid.
    maxBytes = std::min<std::uint64_t>(maxBytes, kNoGrid);
    if (bytes > maxBytes) {
        setError(error, "the collision grids take " + std::to_string(bytes) + " bytes, more than a GPU storage buffer holds (" + std::to_string(maxBytes) + ")");

        return std::unique_ptr<NanoVdbDeviceGrids>();
    }

    std::unique_ptr<NanoVdbDeviceGrids> out(new NanoVdbDeviceGrids);
    Impl& imp = *out->_imp;
    imp.grids.assign(grids.begin(), grids.end());
    for (std::uint64_t o : offsets) {
        imp.offsets.push_back((std::uint32_t)o);
    }
    gpu::GpuStatus st = runtime.acquire(VkDeviceSize(std::max<std::uint64_t>(bytes, kGridAlignment)), imp.buffer);
    if (!st || !imp.buffer) {
        setError(error, describe("the GPU has no room for the collision grids", st));

        return std::unique_ptr<NanoVdbDeviceGrids>();
    }
    std::vector<gpu::TimelineValue> done;
    for (std::size_t i = 0; st && i < imp.grids.size(); ++i) {
        const std::shared_ptr<const NanoVdbGrid>& grid = imp.grids[i];
        if (!grid) {
            continue;
        }
        gpu::TimelineValue v;
        // The transfer only reads the range; the grid stays held until the waits below return.
        void* src = const_cast<std::uint32_t*>(grid->words().data());
        st = runtime.upload(gpu::HostRange { src, VkDeviceSize(grid->byteSize()) }, imp.buffer.buffer(), VkDeviceSize(imp.offsets[i]), v);
        if (st) {
            done.push_back(v);
        }
    }
    for (const gpu::TimelineValue& v : done) {
        const gpu::GpuStatus w = runtime.wait(v);
        if (st && !w) {
            st = w;
        }
    }
    if (!st) {
        setError(error, describe("the GPU upload of the collision grids failed", st));

        return std::unique_ptr<NanoVdbDeviceGrids>();
    }

    return out;
}

gpu::GpuBuffer*
NanoVdbDeviceGrids::buffer() const
{
    return _imp->buffer ? &_imp->buffer.buffer() : nullptr;
}

#endif // NATRON_HAVE_GPU

struct NanoVdbDeviceGridCache::Shared {
    struct Entry {
        const void* runtime = nullptr;
        std::uint64_t generation = 0;
        std::shared_ptr<NanoVdbDeviceGrids> grids;
    };

    mutable std::mutex mutex;
    // Most recently used first.
    std::list<Entry> entries;
    std::uint64_t uploads = 0;

    // Returns the entries pred picks rather than destroying them here, so their device memory
    // is freed outside the lock.
    template <typename Pred>
    std::list<Entry> take(Pred pred)
    {
        std::list<Entry> taken;
        std::lock_guard<std::mutex> l(mutex);
        for (auto it = entries.begin(); it != entries.end();) {
            const auto next = std::next(it);
            if (pred(*it)) {
                taken.splice(taken.end(), entries, it);
            }
            it = next;
        }

        return taken;
    }
};

namespace {
struct GridCaches {
    std::mutex mutex;
    std::vector<std::weak_ptr<NanoVdbDeviceGridCache::Shared>> caches;
};

GridCaches&
gridCaches()
{
    static GridCaches* registry = new GridCaches;

    return *registry;
}

std::vector<std::shared_ptr<NanoVdbDeviceGridCache::Shared>>
liveGridCaches()
{
    GridCaches& registry = gridCaches();
    std::lock_guard<std::mutex> l(registry.mutex);
    std::vector<std::shared_ptr<NanoVdbDeviceGridCache::Shared>> live;
    std::vector<std::weak_ptr<NanoVdbDeviceGridCache::Shared>> kept;
    for (const std::weak_ptr<NanoVdbDeviceGridCache::Shared>& weak : registry.caches) {
        if (std::shared_ptr<NanoVdbDeviceGridCache::Shared> cache = weak.lock()) {
            live.push_back(cache);
            kept.push_back(weak);
        }
    }
    registry.caches.swap(kept);

    return live;
}
} // anonymous namespace

NanoVdbDeviceGridCache::NanoVdbDeviceGridCache()
    : _shared(std::make_shared<Shared>())
{
    static std::once_flag registered;
    std::call_once(registered, []() {
        GpuContext::addLossReleaser([]() {
            for (const std::shared_ptr<Shared>& cache : liveGridCaches()) {
                cache->take([](const Shared::Entry&) { return true; });
            }
        });
        GpuContext::addTeardownWaiter([](const gpu::GpuRuntime& runtime) {
            const void* const gone = &runtime;
            for (const std::shared_ptr<Shared>& cache : liveGridCaches()) {
                cache->take([gone](const Shared::Entry& e) { return e.runtime == gone; });
            }

            return true;
        });
    });
    GridCaches& registry = gridCaches();
    std::lock_guard<std::mutex> l(registry.mutex);
    registry.caches.push_back(_shared);
}

NanoVdbDeviceGridCache::~NanoVdbDeviceGridCache() = default;

void
NanoVdbDeviceGridCache::clear()
{
    _shared->take([](const Shared::Entry&) { return true; });
}

std::uint64_t
NanoVdbDeviceGridCache::uploadCount() const
{
    std::lock_guard<std::mutex> l(_shared->mutex);

    return _shared->uploads;
}

#ifndef NATRON_HAVE_GPU

std::shared_ptr<NanoVdbDeviceGrids>
NanoVdbDeviceGridCache::find(gpu::GpuRuntime&,
                             std::span<const std::shared_ptr<const NanoVdbGrid>>,
                             std::string* error)
{
    setError(error, "built without the GPU backend");

    return std::shared_ptr<NanoVdbDeviceGrids>();
}

#else // NATRON_HAVE_GPU

std::shared_ptr<NanoVdbDeviceGrids>
NanoVdbDeviceGridCache::find(gpu::GpuRuntime& runtime,
                             std::span<const std::shared_ptr<const NanoVdbGrid>> grids,
                             std::string* error)
{
    const std::uint64_t generation = runtime.generation();
    {
        std::lock_guard<std::mutex> l(_shared->mutex);
        for (auto it = _shared->entries.begin(); it != _shared->entries.end(); ++it) {
            if ((it->runtime == &runtime) && (it->generation == generation) && it->grids->holds(grids)) {
                _shared->entries.splice(_shared->entries.begin(), _shared->entries, it);

                return _shared->entries.front().grids;
            }
        }
    }

    // Uploaded unlocked, since it waits for the device.
    const std::shared_ptr<NanoVdbDeviceGrids> uploaded(NanoVdbDeviceGrids::upload(runtime, grids, error));
    if (!uploaded) {
        return uploaded;
    }
    // Declared before the lock, so the evicted uploads are freed after it is released.
    std::list<Shared::Entry> evicted;
    std::lock_guard<std::mutex> l(_shared->mutex);
    ++_shared->uploads;
    // The loss releaser may have run during the upload, before this entry existed.
    if (runtime.isLost() || (runtime.generation() != generation)) {
        return uploaded;
    }
    _shared->entries.push_front(Shared::Entry { &runtime, generation, uploaded });
    while (_shared->entries.size() > kCapacity) {
        evicted.splice(evicted.end(), _shared->entries, std::prev(_shared->entries.end()));
    }

    return uploaded;
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
