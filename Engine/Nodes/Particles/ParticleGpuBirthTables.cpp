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

#include "ParticleGpuBirthTables.h"

#include <algorithm>
#include <array>
#include <list>
#include <mutex>
#include <utility>

#include "Engine/GpuContext.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

// Tables not used by the last few frames any solver gave birth in are dropped: a source animated
// on every frame leaves one behind each frame.
constexpr std::uint64_t kKeptFrames = 4;

// The threads of a birth dispatch along a row, as ParticleGpuState's fills.
constexpr std::uint32_t kBirthRow = 16384u * 64u;

std::atomic<bool> gDisabled { false };
std::atomic<bool> gNoInt64 { false };

// One table being built or built: the threads after the first to need it wait for its upload.
// A table that could not be built is tried again on the next frame, since the device may have
// room by then.
struct Slot {
    std::mutex mutex;
    std::uint64_t failedFrame = 0;
    std::shared_ptr<const ParticleGpuBirthTable> table;
};

struct Entry {
    const void* runtime = nullptr;
    std::uint64_t generation = 0;
    std::uint64_t key = 0;
    std::vector<std::shared_ptr<const void>> pins;
    std::shared_ptr<Slot> slot;
    std::uint64_t lastFrame = 0;
};

struct Tables {
    std::mutex mutex;
    std::list<Entry> entries;
    std::uint64_t frame = 0;
    std::uint64_t uploads = 0;

    // Returns the entries pred picks rather than destroying them here, so their device memory is
    // freed outside the lock.
    template <typename Pred>
    std::list<Entry> take(Pred pred)
    {
        std::list<Entry> taken;
        std::lock_guard<std::mutex> lock(mutex);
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

Tables&
tables()
{
    static Tables* registry = new Tables;
    static std::once_flag registered;
    std::call_once(registered, []() {
        GpuContext::addLossReleaser([]() {
            (void)tables().take([](const Entry&) { return true; });
        });
        GpuContext::addTeardownWaiter([](const gpu::GpuRuntime& runtime) {
            const void* const gone = &runtime;
            (void)tables().take([gone](const Entry& e) { return e.runtime == gone; });

            return true;
        });
    });

    return *registry;
}

void
setError(std::string* error,
         const std::string& what)
{
    if (error) {
        *error = what;
    }
}

} // anonymous namespace

namespace ParticleGpuBirthTables {

std::uint64_t
uploadCount()
{
    Tables& t = tables();
    std::lock_guard<std::mutex> lock(t.mutex);

    return t.uploads;
}

void
clear()
{
    (void)tables().take([](const Entry&) { return true; });
}

void
disableForTests(bool disable)
{
    gDisabled.store(disable);
}

void
disableInt64ForTests(bool disable)
{
    gNoInt64.store(disable);
}

#ifndef NATRON_HAVE_GPU

std::shared_ptr<const ParticleGpuBirthTable>
find(ParticleGpuBirthFrame&,
     std::uint64_t,
     std::vector<std::shared_ptr<const void>>,
     const Build&)
{
    return std::shared_ptr<const ParticleGpuBirthTable>();
}

#else // NATRON_HAVE_GPU

std::shared_ptr<const ParticleGpuBirthTable>
find(ParticleGpuBirthFrame& frame,
     std::uint64_t key,
     std::vector<std::shared_ptr<const void>> pins,
     const Build& build)
{
    gpu::GpuRuntime& runtime = frame.runtime();
    const std::uint64_t generation = runtime.generation();
    Tables& t = tables();
    std::shared_ptr<Slot> slot;
    std::uint64_t now = 0;
    {
        std::lock_guard<std::mutex> lock(t.mutex);
        now = t.frame;
        for (Entry& e : t.entries) {
            if ((e.runtime == &runtime) && (e.generation == generation) && (e.key == key) && (e.pins == pins)) {
                e.lastFrame = now;
                slot = e.slot;
                break;
            }
        }
        if (!slot) {
            slot = std::make_shared<Slot>();
            t.entries.push_front(Entry { &runtime, generation, key, std::move(pins), slot, now });
        }
    }

    std::lock_guard<std::mutex> building(slot->mutex);
    if (slot->table) {
        slot->table->buffer->setCachedScore((double)now);

        return slot->table;
    }
    if (slot->failedFrame == now) {
        return std::shared_ptr<const ParticleGpuBirthTable>();
    }
    slot->failedFrame = now;

    std::vector<std::uint32_t> words;
    std::shared_ptr<const ParticleGpuBirthLayout> layout;
    if (!build(&words, &layout) || !layout) {
        return std::shared_ptr<const ParticleGpuBirthTable>();
    }
    // A buffer is never empty, and a kernel reads a table only where it holds words.
    words.resize(std::max<std::size_t>(words.size(), 4), 0u);
    if (words.size() > frame.maxBindWords()) {
        return std::shared_ptr<const ParticleGpuBirthTable>();
    }
    auto handle = std::make_shared<gpu::GpuBufferHandle>();
    const VkDeviceSize bytes = VkDeviceSize(words.size() * sizeof(std::uint32_t));
    gpu::GpuStatus st = runtime.acquire(bytes, *handle);
    if (!st || !*handle) {
        return std::shared_ptr<const ParticleGpuBirthTable>();
    }
    gpu::TimelineValue done;
    st = runtime.upload(gpu::HostRange { words.data(), bytes }, handle->buffer(), 0, done);
    if (st && done) {
        st = runtime.wait(done);
    }
    if (!st) {
        return std::shared_ptr<const ParticleGpuBirthTable>();
    }

    auto table = std::make_shared<ParticleGpuBirthTable>();
    table->buffer = handle;
    table->layout = std::move(layout);
    table->words = words.size();
    const std::weak_ptr<Slot> weak = slot;
    handle->markCached(
        [weak]() {
            const std::shared_ptr<Slot> evicted = weak.lock();
            if (evicted) {
                (void)tables().take([&evicted](const Entry& e) { return e.slot == evicted; });
            }
        },
        (double)now);
    slot->table = table;
    slot->failedFrame = 0;
    frame.countUpload();
    frame.countBytes((std::uint64_t)bytes);
    {
        std::lock_guard<std::mutex> lock(t.mutex);
        ++t.uploads;
    }

    return table;
} // find

#endif // NATRON_HAVE_GPU

} // namespace ParticleGpuBirthTables

#ifndef NATRON_HAVE_GPU

bool
ParticleGpuBirthItem::record(gpu::GpuRecordContext&,
                             const ParticleGpuChunk&,
                             std::size_t,
                             std::size_t,
                             std::string* error) const
{
    setError(error, "built without the GPU backend");

    return false;
}

std::unique_ptr<ParticleGpuBirthFrame>
ParticleGpuBirthFrame::create(const ParticleGpuState&)
{
    return std::unique_ptr<ParticleGpuBirthFrame>();
}

ParticleGpuBirthFrame::ParticleGpuBirthFrame(const ParticleGpuState& state)
    : _state(state)
{
}

ParticleGpuBirthFrame::~ParticleGpuBirthFrame() = default;

gpu::GpuRuntime&
ParticleGpuBirthFrame::runtime() const
{
    return _state.runtime();
}

bool
ParticleGpuBirthFrame::upload(std::span<const std::shared_ptr<ParticleGpuBirthItem>>,
                              std::vector<gpu::TimelineValue>*,
                              std::string* error)
{
    setError(error, "built without the GPU backend");

    return false;
}

#else // NATRON_HAVE_GPU

namespace {

// particlebirth.slang's slice.
struct BirthSlice {
    std::uint32_t take = 0;
    std::uint32_t stride = 0;
    std::uint32_t row = 0;
    std::uint32_t words = 0;
    std::uint32_t first = 0;
    std::uint32_t item = 0;
    std::uint32_t originColumn = 0;
    std::uint32_t originBase = 0;
};
static_assert(sizeof(BirthSlice) == 32);

gpu::GpuKernelId
kernelOf(ParticleGpuBirthItem::KernelEnum kernel)
{
    switch (kernel) {
    case ParticleGpuBirthItem::eKernelSurface:
        return gpu::GpuKernelId::particles_birth_surface;
    case ParticleGpuBirthItem::eKernelCurves:
        return gpu::GpuKernelId::particles_birth_curves;
    case ParticleGpuBirthItem::eKernelVolume:
        return gpu::GpuKernelId::particles_birth_volume;
    case ParticleGpuBirthItem::eKernelPoints:
    default:
        break;
    }

    return gpu::GpuKernelId::particles_birth_points;
}

} // anonymous namespace

bool
ParticleGpuBirthItem::record(gpu::GpuRecordContext& context,
                             const ParticleGpuChunk& chunk,
                             std::size_t first,
                             std::size_t take,
                             std::string* error) const
{
    if (take == 0) {
        return true;
    }
    if (!items || !chunk.data || !chunk.meta) {
        setError(error, "the GPU births have no items");

        return false;
    }
    BirthSlice slice;
    slice.take = (std::uint32_t)take;
    slice.stride = chunk.capacity;
    slice.row = kBirthRow;
    slice.first = (std::uint32_t)first;
    slice.item = offset;
    gpu::GpuBuffer* sliceBuffer = nullptr;
    gpu::GpuStatus st = context.scratch(VkDeviceSize(sizeof slice), sliceBuffer);
    if (st && !sliceBuffer) {
        st.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (st) {
        st = context.updateBuffer(*sliceBuffer, 0, std::as_bytes(std::span(&slice, 1)));
    }
    const gpu::GpuBuffer* const itemBuffer = &items->buffer();
    const gpu::GpuBuffer* const nearerBuffer = nearer ? &nearer->buffer->buffer() : itemBuffer;
    const gpu::GpuBuffer* const otherBuffer = other ? &other->buffer->buffer() : nearerBuffer;
    const gpu::GpuBuffer* const gridBuffer = grids ? &grids->buffer->buffer() : itemBuffer;
    if (st) {
        const std::uint32_t threads = slice.take;
        st = context.dispatch(kernelOf(kernel), { chunk.data, chunk.meta, sliceBuffer, itemBuffer, nearerBuffer, otherBuffer, gridBuffer },
                              std::span<const std::byte>(), { std::min(threads, kBirthRow), (threads + kBirthRow - 1) / kBirthRow, 1u });
    }
    if (!st) {
        setError(error, "the GPU could not record the births" + (st.message.empty() ? std::string() : ": " + st.message));

        return false;
    }
    context.hold(items);
    context.hold(host);
    for (const std::shared_ptr<const ParticleGpuBirthTable>& table : { nearer, other, grids }) {
        if (table) {
            context.hold(table->buffer);
        }
    }

    return true;
} // ParticleGpuBirthItem::record

std::unique_ptr<ParticleGpuBirthFrame>
ParticleGpuBirthFrame::create(const ParticleGpuState& state)
{
    gpu::GpuRuntime& runtime = state.runtime();
    if (gDisabled.load() || gNoInt64.load() || !runtime.device().supportsInt64() || runtime.isLost()) {
        return std::unique_ptr<ParticleGpuBirthFrame>();
    }
    std::uint64_t maxBytes = 0;
    {
        std::unique_ptr<gpu::GpuRecordContext> probe;
        const gpu::GpuStatus st = runtime.newRecordContext(probe);
        if (!st || !probe) {
            return std::unique_ptr<ParticleGpuBirthFrame>();
        }
        maxBytes = probe->maxStorageBufferBytes();
    }
    std::unique_ptr<ParticleGpuBirthFrame> frame(new ParticleGpuBirthFrame(state));
    // Word offsets are 32-bit, and the kernels number kNone past every word.
    frame->_maxBindWords = std::min<std::uint64_t>(maxBytes / sizeof(std::uint32_t), 0xFFFFFFFEull);

    Tables& t = tables();
    std::uint64_t now = 0;
    {
        std::lock_guard<std::mutex> lock(t.mutex);
        now = ++t.frame;
    }
    const void* const current = &runtime;
    const std::uint64_t generation = runtime.generation();
    (void)t.take([now, current, generation](const Entry& e) {
        return ((e.lastFrame + kKeptFrames) < now) || ((e.runtime == current) && (e.generation != generation));
    });

    return frame;
}

ParticleGpuBirthFrame::ParticleGpuBirthFrame(const ParticleGpuState& state)
    : _state(state)
{
}

ParticleGpuBirthFrame::~ParticleGpuBirthFrame() = default;

gpu::GpuRuntime&
ParticleGpuBirthFrame::runtime() const
{
    return _state.runtime();
}

bool
ParticleGpuBirthFrame::upload(std::span<const std::shared_ptr<ParticleGpuBirthItem>> items,
                              std::vector<gpu::TimelineValue>* waits,
                              std::string* error)
{
    auto host = std::make_shared<std::vector<std::uint32_t>>();
    for (const std::shared_ptr<ParticleGpuBirthItem>& item : items) {
        if (host->size() + item->words.size() > _maxBindWords) {
            setError(error, "the GPU births take more words than a GPU storage buffer holds");

            return false;
        }
        item->offset = (std::uint32_t)host->size();
        host->insert(host->end(), item->words.begin(), item->words.end());
    }
    if (host->empty()) {
        return true;
    }
    auto handle = std::make_shared<gpu::GpuBufferHandle>();
    gpu::GpuRuntime& rt = runtime();
    const VkDeviceSize bytes = VkDeviceSize(host->size() * sizeof(std::uint32_t));
    gpu::GpuStatus st = rt.acquire(bytes, *handle);
    if (st && !*handle) {
        st.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (!st) {
        setError(error, "the GPU has no room for the births" + (st.message.empty() ? std::string() : ": " + st.message));

        return false;
    }
    gpu::TimelineValue done;
    st = rt.upload(gpu::HostRange { host->data(), bytes }, handle->buffer(), 0, done);
    if (!st) {
        setError(error, "the GPU upload of the births failed" + (st.message.empty() ? std::string() : ": " + st.message));

        return false;
    }
    if (done) {
        waits->push_back(done);
    }
    countBytes((std::uint64_t)bytes);
    for (const std::shared_ptr<ParticleGpuBirthItem>& item : items) {
        item->items = handle;
        item->host = host;
    }

    return true;
} // ParticleGpuBirthFrame::upload

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
