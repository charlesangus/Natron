#include "GpuTexelPaint.h"

#include "GlInterop.h"
#include "GpuKernelRegistry.h"
#include "GpuRaster.h"
#include "GpuRecord.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <tuple>

namespace gpu {

namespace {

    // The widest region of a tile one surface pass draws, in pages; far below every device's attachment limit.
    constexpr int kSurfaceChunkPages = 16;
    constexpr VkDeviceSize kMinBufferBytes = 16;
    constexpr VkDeviceSize kPageBytes = VkDeviceSize(GpuTexelPaint::kPageFloats) * sizeof(float);
    constexpr VkDeviceSize kTexelWordBytes = VkDeviceSize(GpuTexelPaint::kPageTexels) * sizeof(uint32_t);
    constexpr VkDeviceSize kSurfaceSlotBytes = VkDeviceSize(GpuTexelPaint::kPageTexels) * 4 * sizeof(uint32_t);
    // A page read back: its rgba and touched as laid, as the gutter filled them, then which texels were laid and
    // filled, then whether its slot carries paint.
    constexpr VkDeviceSize kReadPageBytes = 2 * kPageBytes + 2 * kTexelWordBytes + sizeof(uint32_t);
    constexpr int kDabFloats = 16;
    constexpr int kDabEntryInts = 6;
    constexpr int kGutterEntryInts = 20;
    constexpr int kCameraFloats = 28;
    // PaintMeshIndex's least occlusion bias, which keeps a surface from hiding itself.
    constexpr double kMinimumBias = 1e-5;
    constexpr uint64_t kComposeTimeoutNs = 30'000'000'000ull;
    // How often a wait for a compose checks the stop callback.
    constexpr uint64_t kStopPollNs = 20'000'000ull;

    struct DepthPush {
        float rows[16];
        float depthColumn[4];
    };
    static_assert(sizeof(DepthPush) == 80);

    struct SurfacePush {
        int32_t tileU;
        int32_t tileV;
        int32_t size;
        int32_t x1;
        int32_t y1;
        int32_t width;
        int32_t height;
        int32_t pad;
    };
    static_assert(sizeof(SurfacePush) == 32);

    struct StorePush {
        int32_t width;
        int32_t height;
        int32_t stride;
        uint32_t pageCount;
        uint32_t firstEntry;
        uint32_t pad0;
        uint32_t pad1;
        uint32_t pad2;
    };
    static_assert(sizeof(StorePush) == 32);

    struct DabPush {
        uint32_t dabCount;
        uint32_t pageCount;
        uint32_t flags;
        int32_t mapWidth;
        int32_t mapHeight;
        float red;
        float green;
        float blue;
        float bias;
        uint32_t pad0;
        uint32_t pad1;
        uint32_t pad2;
    };
    static_assert(sizeof(DabPush) == 48);

    struct GutterPush {
        uint32_t pageCount;
        int32_t size;
        uint32_t pad0;
        uint32_t pad1;
    };
    static_assert(sizeof(GutterPush) == 16);

    struct CarryPush {
        uint32_t slotCount;
        uint32_t pad0;
        uint32_t pad1;
        uint32_t pad2;
    };
    static_assert(sizeof(CarryPush) == 16);

    struct ComposePush {
        uint32_t rectCount;
        uint32_t stage;
        uint32_t flags;
        uint32_t firstRect;
    };
    static_assert(sizeof(ComposePush) == 16);

    struct FetchPush {
        uint32_t firstEntry;
        uint32_t entryCount;
        uint32_t tileSize;
        uint32_t pad0;
    };
    static_assert(sizeof(FetchPush) == 16);

    constexpr int kComposeRectInts = 16;
    constexpr uint32_t kComposePackStage = 9;
    constexpr VkDeviceSize kComposeTexelBytes = 4 * sizeof(float);
    // Bytes of a compose's scratch, colour and distance, per texel.
    constexpr VkDeviceSize kComposeScratchTexelBytes = kComposeTexelBytes + sizeof(uint32_t);
    // The scratch one batch of rectangles may take; a batch holds at least one rectangle however large.
    constexpr VkDeviceSize kComposeBatchBytes = VkDeviceSize(64) << 20;
    // The rectangles per batch, within every device's workgroup count.
    constexpr std::size_t kComposeBatchRects = 65535;

    GpuStatus
    failure(VkResult result, const std::string& what)
    {
        return { result, "texel paint: " + what };
    }

    template <typename T>
    std::span<const std::byte>
    bytesOf(const std::vector<T>& values)
    {
        return std::as_bytes(std::span<const T>(values));
    }

    template <typename T>
    std::span<const std::byte>
    bytesOf(const T& value)
    {
        return std::as_bytes(std::span<const T>(&value, 1));
    }

    float
    halfToFloat(uint32_t h)
    {
        const uint32_t sign = (h & 0x8000u) << 16;
        const uint32_t exponent = (h >> 10) & 0x1fu;
        const uint32_t mantissa = h & 0x3ffu;
        float value;
        if (exponent == 0u) {
            value = std::ldexp(float(mantissa), -24);
            if (sign) {
                value = -value;
            }
        } else {
            const uint32_t bits = (exponent == 31u) ? (sign | 0x7f800000u | (mantissa << 13)) : (sign | ((exponent + 112u) << 23) | (mantissa << 13));
            std::memcpy(&value, &bits, sizeof(value));
        }

        return value;
    }

    // v rounded to the nearest half, ties to even, as TexelPages stores it.
    float
    roundToHalf(float v)
    {
        uint32_t bits;
        std::memcpy(&bits, &v, sizeof(bits));
        const uint32_t sign = (bits >> 16) & 0x8000u;
        const uint32_t magnitude = bits & 0x7fffffffu;
        uint32_t h;
        if (magnitude >= 0x7f800000u) {
            h = sign | 0x7c00u | ((magnitude > 0x7f800000u) ? 0x200u : 0u);
        } else if (magnitude >= 0x477ff000u) {
            h = sign | 0x7c00u;
        } else if (magnitude < 0x38800000u) {
            float m;
            std::memcpy(&m, &magnitude, sizeof(m));
            h = sign | uint32_t(std::nearbyint(m * 16777216.f));
        } else {
            const uint32_t mantissa = magnitude & 0x7fffffu;
            h = (((magnitude >> 23) - 112u) << 10) | (mantissa >> 13);
            const uint32_t rest = mantissa & 0x1fffu;
            if ((rest > 0x1000u) || ((rest == 0x1000u) && (h & 1u))) {
                ++h;
            }
            h |= sign;
        }

        return halfToFloat(h);
    }

    // Whether TexelSplat lays paint on a triangle with these corners and normal.
    bool
    layable(const double corner[3][3],
            const double normal[3])
    {
        double e1[3];
        double e2[3];
        for (int i = 0; i < 3; ++i) {
            e1[i] = corner[1][i] - corner[0][i];
            e2[i] = corner[2][i] - corner[0][i];
        }
        const double g11 = e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2];
        const double g12 = e1[0] * e2[0] + e1[1] * e2[1] + e1[2] * e2[2];
        const double g22 = e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2];
        const double det = g11 * g22 - g12 * g12;

        return (det > 1e-12 * g11 * g22) && ((normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]) > 0.);
    }

    // A staging buffer past this is let go at the stroke's end rather than kept for the next.
    constexpr VkDeviceSize kKeptStagingBytes = VkDeviceSize(32) << 20;
    // Pages read back per submit, so that the read staging buffer stays within kKeptStagingBytes.
    constexpr std::size_t kReadChunkPages = std::size_t(kKeptStagingBytes / kReadPageBytes);
    static_assert(kReadChunkPages > 0);
    // An atlas past this is let go when its pages or surface map are dropped, rather than kept for the next stroke.
    constexpr VkDeviceSize kKeptAtlasBytes = VkDeviceSize(64) << 20;
    // pre_, out_ and fill_, then mask_, laid_ and filled_, then carried_.
    constexpr VkDeviceSize kPaintSlotBytes = 3 * kPageBytes + 3 * kTexelWordBytes + sizeof(uint32_t);

    std::atomic<uint64_t> gBudgetForTests { 0 };

    // Process-wide, so that a consumer keying its imports by buffer address and generation never takes
    // another painter's buffer, made at a freed one's address, for the one it imported.
    std::atomic<uint64_t> gComposedGeneration { 0 };

    uint64_t
    nextComposedGeneration()
    {
        return gComposedGeneration.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    GpuStatus
    pastBudget()
    {
        return { VK_ERROR_OUT_OF_DEVICE_MEMORY, "texel paint: the page atlases would pass the device's memory budget" };
    }

    VkDeviceSize
    stagingSize(VkDeviceSize needed)
    {
        VkDeviceSize size = VkDeviceSize(1) << 20;
        while (size < needed) {
            size *= 2;
        }

        return size;
    }

    bool
    rowMajor(const GpuTexelPaint::PageKey& a,
             const GpuTexelPaint::PageKey& b)
    {
        return std::tie(a.tile, a.plane, a.py, a.px) < std::tie(b.tile, b.plane, b.py, b.px);
    }

} // namespace

VkDeviceSize
GpuTexelPaint::Upload::reserve(std::size_t size)
{
    const VkDeviceSize at = (VkDeviceSize(bytes.size()) + 15) & ~VkDeviceSize(15);
    bytes.resize(std::size_t(at) + size);

    return at;
}

VkDeviceSize
GpuTexelPaint::Upload::add(std::span<const std::byte> data)
{
    const VkDeviceSize at = reserve(data.size());
    if (!data.empty()) {
        std::memcpy(bytes.data() + at, data.data(), data.size());
    }

    return at;
}

void
GpuTexelPaint::Upload::copy(std::span<const std::byte> data,
                            const GpuBuffer& dst,
                            VkDeviceSize to)
{
    if (data.empty()) {
        return;
    }
    Copy entry;
    entry.dst = &dst;
    entry.from = add(data);
    entry.to = to;
    entry.bytes = data.size();
    copies.push_back(entry);
}

bool
GpuTexelPaint::supported(const GpuDevice& device)
{
    return device.info().rasterFloatBlend && device.info().rasterVisibility;
}

GpuTexelPaint::GpuTexelPaint(GpuKernelRegistry& registry,
                             GpuPipelineCache* pipelines)
    : registry_(registry)
    , device_(registry.device())
    , pipelines_(pipelines)
{
}

GpuTexelPaint::~GpuTexelPaint()
{
    // The work must be waited for whatever a stop says. A deferred batch has nothing on the device yet.
    stop_ = nullptr;
    pendingLay_ = nullptr;
    awaitCompose();
    if (composeTimeline_ != VK_NULL_HANDLE) {
        const VkDevice vk = device_.device();
        const VkSemaphore timeline = composeTimeline_;
        device_.destroyWhenRetired([vk, timeline]() { vkDestroySemaphore(vk, timeline, nullptr); });
    }
}

GpuStatus
GpuTexelPaint::awaitCompose()
{
    if (composeReached_ == composeSubmitted_) {
        return {};
    }
    const std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
    GpuStatus s;
    for (uint64_t waitedNs = 0;;) {
        const uint64_t slice = stop_ ? std::min(kStopPollNs, kComposeTimeoutNs - waitedNs) : kComposeTimeoutNs - waitedNs;
        s = device_.waitSemaphore(composeTimeline_, composeSubmitted_, slice);
        waitedNs += slice;
        if ((s.result != VK_TIMEOUT) || (waitedNs >= kComposeTimeoutNs)) {
            break;
        }
        if (stop_()) {
            counters_.submitWaitNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
            // The work is still the device's: the next call waits for it again.
            GpuStatus stopped { VK_INCOMPLETE, "texel paint: the wait for a compose was stopped" };
            stopped.aborted = true;

            return stopped;
        }
    }
    counters_.submitWaitNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
    composeReached_ = composeSubmitted_;
    std::function<void()> failed = std::move(composeFailed_);
    composeFailed_ = nullptr;
    const bool lay = layRetiring_;
    layRetiring_ = false;
    if (!s.ok()) {
        if (s.result == VK_TIMEOUT) {
            device_.abandonInFlightWork("GpuTexelPaint::awaitCompose");
            s.result = VK_ERROR_DEVICE_LOST;
        }
        uploadStaging_.reset();
        readStaging_.reset();
        layStaging_.reset();
        if (lay) {
            loseLay(s);
        }
        if (failed) {
            failed();
        }
    }

    return s;
}

void
GpuTexelPaint::setStop(std::function<bool()> stop)
{
    stop_ = std::move(stop);
}

void
GpuTexelPaint::setBudgetForTests(uint64_t bytes)
{
    gBudgetForTests.store(bytes, std::memory_order_relaxed);
}

uint64_t
GpuTexelPaint::atlasBytes() const
{
    return uint64_t(paintCapacity_) * kPaintSlotBytes + uint64_t(surfaceCapacity_) * kSurfaceSlotBytes + uint64_t(belowCapacity_) * kPageBytes
        + uint64_t(composed_.size()) + uint64_t(composeScratch_.size()) + uint64_t(composeDistance_.size()) + uint64_t(composeRects_.size())
        + uint64_t(composePages_.size()) + residentBytes_;
}

int64_t
GpuTexelPaint::budgetRoom() const
{
    const uint64_t cap = gBudgetForTests.load(std::memory_order_relaxed);
    if (cap > 0) {
        return int64_t(cap) - int64_t(atlasBytes());
    }
    // VMA reports VK_EXT_memory_budget's figures where the device has it, and otherwise a share of the
    // heap against what it allocated itself.
    std::vector<VmaBudget> budgets;
    bool found = false;
    int64_t room = 0;
    if (device_.queryBudget(budgets).ok()) {
        const VkPhysicalDeviceMemoryProperties* props = nullptr;
        vmaGetMemoryProperties(device_.allocator(), &props);
        for (uint32_t i = 0; props && (i < props->memoryHeapCount) && (i < budgets.size()); ++i) {
            if (props->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                const int64_t heapRoom = int64_t(budgets[i].budget) - int64_t(budgets[i].usage);
                room = found ? std::max(room, heapRoom) : heapRoom;
                found = true;
            }
        }
    }
    if (!found) {
        room = int64_t(device_.info().deviceLocalHeapSize / 5 * 4) - int64_t(atlasBytes());
    }

    return room;
}

GpuStatus
GpuTexelPaint::withinBudget(uint64_t extra) const
{
    const int64_t room = budgetRoom();

    return ((room >= 0) && (extra <= uint64_t(room))) ? GpuStatus() : pastBudget();
}

int
GpuTexelPaint::pagesPerSide() const
{
    return (size_ + kPageSize - 1) / kPageSize;
}

int
GpuTexelPaint::surfaceSide() const
{
    return std::min(kSurfaceChunkPages * kPageSize, size_);
}

GpuStatus
GpuTexelPaint::run(const std::function<GpuStatus(GpuRecordContext&)>& record,
                   bool wait)
{
    std::function<GpuStatus(GpuRecordContext&)> lay = std::move(pendingLay_);
    pendingLay_ = nullptr;
    // layDabs() returned the deferred batch as laid, so no stop may cut it short; restored on return.
    struct KeptStop {
        std::function<bool()>& slot;
        std::function<bool()> kept;
        ~KeptStop() { slot = std::move(kept); }
    } keptStop { stop_, lay ? std::exchange(stop_, nullptr) : stop_ };
    GpuStatus s = awaitCompose();
    if (!s.ok() && !lay) {
        return s;
    }
    std::unique_ptr<GpuRecordContext> ctx;
    if (s.ok()) {
        s = GpuRecordContext::createRaster(registry_, ctx, nullptr, pipelines_);
    }
    if (s.ok() && stop_) {
        ctx->setAbortCheck(stop_);
    }
    if (s.ok() && !wait && (composeTimeline_ == VK_NULL_HANDLE)) {
        s = device_.createTimelineSemaphore(0, composeTimeline_);
    }
    if (s.ok() && lay) {
        s = lay(*ctx);
    }
    if (s.ok() && record) {
        s = record(*ctx);
    }
    if (s.ok() && !wait) {
        bool submitted = false;
        s = ctx->submitAndRetire({ composeTimeline_, composeSubmitted_ + 1 }, 30'000'000'000ull, stop_, &submitted);
        ++counters_.submits;
        if (submitted) {
            ++composeSubmitted_;
            layRetiring_ = bool(lay);
        }
    } else if (s.ok()) {
        const std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
        s = ctx->submitAndWait(30'000'000'000ull, stop_);
        ++counters_.submits;
        counters_.submitWaitNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
    }
    if (!s.ok()) {
        uploadStaging_.reset();
        readStaging_.reset();
        journalStaging_.reset();
        layStaging_.reset();
        if (lay) {
            loseLay(s);
        }
    }

    return s;
}

GpuStatus
GpuTexelPaint::submitLay()
{
    return pendingLay_ ? run({}, false) : GpuStatus();
}

GpuStatus
GpuTexelPaint::flush()
{
    GpuStatus s = submitLay();
    if (layFailure_) {
        s = *layFailure_;
        layFailure_.reset();
    }

    return s;
}

void
GpuTexelPaint::loseLay(const GpuStatus& s)
{
    pendingLay_ = nullptr;
    depthCurrent_ = false;
    dropSurface();
    dropPages();
    layFailure_ = s;
}

GpuStatus
GpuTexelPaint::ensureBuffer(GpuBuffer& buffer,
                            VkDeviceSize bytes)
{
    bytes = std::max(bytes, kMinBufferBytes);
    if (buffer.size() >= bytes) {
        return {};
    }
    buffer.reset();

    return GpuBuffer::createDeviceLocal(device_, bytes, kGpuBufferDefaultUsage, buffer);
}

GpuStatus
GpuTexelPaint::stage(const Upload& upload,
                     GpuBuffer& staging)
{
    if (upload.bytes.empty()) {
        return {};
    }
    if (GpuStatus s = awaitCompose(); !s.ok()) {
        return s;
    }
    if (staging.size() < upload.bytes.size()) {
        staging.reset();
        const GpuStatus s = GpuBuffer::createStaging(device_, stagingSize(upload.bytes.size()), kGpuBufferDefaultUsage, staging);
        if (!s.ok()) {
            return s;
        }
    }
    std::memcpy(staging.mapped(), upload.bytes.data(), upload.bytes.size());

    return {};
}

GpuStatus
GpuTexelPaint::recordUpload(GpuRecordContext& ctx,
                            const Upload& upload,
                            const GpuBuffer& staging)
{
    // One copy per destination, so that its barriers are paid once.
    std::vector<const GpuBuffer*> order;
    std::map<const GpuBuffer*, std::vector<VkBufferCopy>> regions;
    for (const Upload::Copy& entry : upload.copies) {
        std::vector<VkBufferCopy>& list = regions[entry.dst];
        if (list.empty()) {
            order.push_back(entry.dst);
        }
        list.push_back(VkBufferCopy { entry.from, entry.to, entry.bytes });
    }
    GpuStatus s;
    for (std::size_t i = 0; (i < order.size()) && s.ok(); ++i) {
        s = ctx.copyBuffer(staging, *order[i], regions[order[i]]);
    }
    std::vector<std::pair<const GpuBuffer*, const GpuBuffer*>> pairs;
    std::map<std::pair<const GpuBuffer*, const GpuBuffer*>, std::vector<VkBufferCopy>> between;
    for (const Upload::DeviceCopy& entry : upload.deviceCopies) {
        std::vector<VkBufferCopy>& list = between[{ entry.src, entry.dst }];
        if (list.empty()) {
            pairs.emplace_back(entry.src, entry.dst);
        }
        list.push_back(entry.region);
    }
    for (std::size_t i = 0; (i < pairs.size()) && s.ok(); ++i) {
        s = ctx.copyBuffer(*pairs[i].first, *pairs[i].second, between[pairs[i]]);
    }
    for (std::size_t i = 0; (i < upload.fetches.size()) && s.ok(); ++i) {
        const Upload::Fetch& fetch = upload.fetches[i];
        const FetchPush push { fetch.firstEntry, fetch.count, fetch.size, 0u };
        s = ctx.dispatch(GpuKernelId::paint_resident_fetch, { fetch.resident, &fetchEntries_, fetch.first, fetch.second }, push,
                         { uint32_t(kPageTexels), fetch.count, 1u });
    }

    return s;
}

bool
GpuTexelPaint::fromResident(const PageKey& key) const
{
    uint64_t identity = 0;
    if (!residentRead_ || !residentRead_(key, &identity)) {
        return false;
    }

    return residentReady(key.tile, key.plane, identity);
}

void
GpuTexelPaint::addFetches(Upload& upload,
                          std::span<const PageKey> keys,
                          std::span<const uint32_t> slots,
                          const GpuBuffer* first,
                          const GpuBuffer* second)
{
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const Resident& resident = residents_.find(std::make_pair(keys[i].tile, keys[i].plane))->second;
        const uint32_t entry = uint32_t(upload.fetchEntries.size() / 4);
        upload.fetchEntries.insert(upload.fetchEntries.end(), { int32_t(slots[i]), keys[i].px, keys[i].py, 0 });
        Upload::Fetch* last = upload.fetches.empty() ? nullptr : &upload.fetches.back();
        if (last && (last->resident == &resident.buffer) && (last->first == first) && (last->second == second)
            && (last->firstEntry + last->count == entry)) {
            ++last->count;
        } else {
            upload.fetches.push_back(Upload::Fetch { &resident.buffer, first, second, entry, 1u, uint32_t(resident.size) });
        }
    }
    counters_.pagesFromResident += keys.size();
}

GpuStatus
GpuTexelPaint::finishFetches(Upload& upload)
{
    if (upload.fetchEntries.empty()) {
        return {};
    }
    const GpuStatus s = ensureBuffer(fetchEntries_, upload.fetchEntries.size() * sizeof(int32_t));
    if (s.ok()) {
        upload.copy(bytesOf(upload.fetchEntries), fetchEntries_);
    }

    return s;
}

GpuStatus
GpuTexelPaint::uploadResident(int tile,
                              int plane,
                              uint64_t identity,
                              int size,
                              int firstRow,
                              int rows,
                              std::span<const uint16_t> halves)
{
    (void)submitLay();
    if ((size <= 0) || (rows <= 0) || (firstRow < 0) || (firstRow + rows > size)
        || (halves.size() != std::size_t(rows) * std::size_t(size) * 4u)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the resident rows do not match the tile");
    }
    const std::pair<int, int> at(tile, plane);
    std::map<std::pair<int, int>, Resident>::iterator it = residents_.find(at);
    if ((it != residents_.end()) && ((it->second.identity != identity) || (it->second.size != size))) {
        dropResident(tile, plane);
        it = residents_.end();
    }
    const uint64_t bytes = residentTileBytes(size);
    if (it == residents_.end()) {
        if (firstRow != 0) {
            return failure(VK_ERROR_INITIALIZATION_FAILED, "a resident tile's first upload must start at its first row");
        }
        const uint64_t range = device_.info().maxStorageBufferRange;
        if ((range > 0) && (bytes > range)) {
            return failure(VK_ERROR_OUT_OF_DEVICE_MEMORY, "the resident tile would pass the device's storage buffer range");
        }
        if (GpuStatus room = withinBudget(bytes); !room.ok()) {
            return room;
        }
        Resident made;
        made.identity = identity;
        made.size = size;
        const GpuStatus s = GpuBuffer::createDeviceLocal(device_, bytes, kGpuBufferDefaultUsage, made.buffer);
        if (!s.ok()) {
            return s;
        }
        it = residents_.emplace(at, std::move(made)).first;
        residentBytes_ += bytes;
    } else if (firstRow != it->second.rowsDone) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "a resident tile's rows must be uploaded in order");
    }
    const VkDeviceSize sliceBytes = VkDeviceSize(halves.size()) * sizeof(uint16_t);
    if (residentStaging_.size() < sliceBytes) {
        residentStaging_.reset();
        const GpuStatus s = GpuBuffer::createStaging(device_, sliceBytes, kGpuBufferDefaultUsage, residentStaging_);
        if (!s.ok()) {
            return s;
        }
    }
    std::memcpy(residentStaging_.mapped(), halves.data(), std::size_t(sliceBytes));
    const VkDeviceSize to = VkDeviceSize(firstRow) * VkDeviceSize(size) * 8u;
    const GpuBuffer& buffer = it->second.buffer;
    const GpuStatus s = run([this, &buffer, to, sliceBytes](GpuRecordContext& ctx) {
        return ctx.copyBuffer(residentStaging_, 0, buffer, to, sliceBytes);
    });
    if (!s.ok()) {
        dropResident(tile, plane);

        return s;
    }
    it->second.rowsDone = firstRow + rows;
    if (it->second.rowsDone == size) {
        residentStaging_.reset();
    }

    return s;
}

bool
GpuTexelPaint::residentReady(int tile,
                             int plane,
                             uint64_t identity) const
{
    const std::map<std::pair<int, int>, Resident>::const_iterator it = residents_.find(std::make_pair(tile, plane));

    return (it != residents_.end()) && (it->second.identity == identity) && (it->second.size == size_) && (it->second.rowsDone == it->second.size);
}

void
GpuTexelPaint::dropResident(int tile,
                            int plane)
{
    (void)submitLay();
    const std::map<std::pair<int, int>, Resident>::iterator it = residents_.find(std::make_pair(tile, plane));
    if (it == residents_.end()) {
        return;
    }
    residentBytes_ -= residentTileBytes(it->second.size);
    residents_.erase(it);
}

void
GpuTexelPaint::dropResidents()
{
    (void)submitLay();
    residents_.clear();
    residentBytes_ = 0;
    residentStaging_.reset();
}

void
GpuTexelPaint::setResidentRead(ResidentRead read)
{
    residentRead_ = std::move(read);
}

GpuStatus
GpuTexelPaint::growAtlases(std::vector<std::pair<GpuBuffer*, VkDeviceSize>> atlases,
                           uint32_t& capacity,
                           uint32_t needed)
{
    if (needed <= capacity) {
        return {};
    }
    uint64_t slots = std::max<uint64_t>({ needed, uint64_t(capacity) * 2, 16 });
    uint64_t slotBytes = 0;
    const uint64_t range = device_.info().maxStorageBufferRange;
    for (const std::pair<GpuBuffer*, VkDeviceSize>& atlas : atlases) {
        slotBytes += atlas.second;
        if (range > 0) {
            slots = std::min<uint64_t>(slots, range / atlas.second);
        }
    }
    if (slots < needed) {
        return failure(VK_ERROR_OUT_OF_DEVICE_MEMORY, "the page atlas would pass the device's storage buffer range");
    }
    // The grown atlases are allocated while the old ones are still held, so the room must hold them
    // whole; near the budget they grow only as far as it allows rather than doubling.
    const int64_t room = budgetRoom();
    const uint64_t affordable = (room > 0) ? uint64_t(room) / slotBytes : 0;
    if (affordable < needed) {
        return pastBudget();
    }
    slots = std::min(slots, affordable);
    std::vector<GpuBuffer> grown(atlases.size());
    GpuStatus s;
    for (std::size_t i = 0; (i < atlases.size()) && s.ok(); ++i) {
        s = GpuBuffer::createDeviceLocal(device_, slots * atlases[i].second, kGpuBufferDefaultUsage, grown[i]);
    }
    if (s.ok() && (capacity > 0)) {
        s = run([&](GpuRecordContext& ctx) {
            GpuStatus c;
            for (std::size_t i = 0; (i < atlases.size()) && c.ok(); ++i) {
                c = ctx.copyBuffer(*atlases[i].first, 0, grown[i], 0, VkDeviceSize(capacity) * atlases[i].second);
            }
            return c;
        });
    }
    if (!s.ok()) {
        return s;
    }
    for (std::size_t i = 0; i < atlases.size(); ++i) {
        *atlases[i].first = std::move(grown[i]);
    }
    capacity = uint32_t(slots);

    return s;
}

GpuStatus
GpuTexelPaint::setMeshes(std::span<const Mesh> targets,
                         std::span<const Mesh> occluders)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    std::vector<float> points;
    std::vector<uint32_t> depthTriangles;
    std::vector<float> st;
    std::vector<uint32_t> flags;
    std::vector<float> triangles;
    meshFirst_.clear();
    const auto addDepth = [&points, &depthTriangles](const Mesh& mesh) {
        const std::size_t base = points.size() / 3;
        const std::size_t pointCount = mesh.points.size() / 3;
        points.insert(points.end(), mesh.points.begin(), mesh.points.begin() + std::ptrdiff_t(3 * pointCount));
        for (std::size_t t = 0; t < mesh.triangles.size() / 3; ++t) {
            bool inRange = true;
            for (int k = 0; k < 3; ++k) {
                const int32_t index = mesh.triangles[3 * t + std::size_t(k)];
                inRange = inRange && (index >= 0) && (std::size_t(index) < pointCount);
            }
            for (int k = 0; (k < 3) && inRange; ++k) {
                depthTriangles.push_back(uint32_t(base + std::size_t(mesh.triangles[3 * t + std::size_t(k)])));
            }
        }
    };
    for (const Mesh& mesh : targets) {
        meshFirst_.push_back(uint32_t(flags.size()));
        addDepth(mesh);
        const std::size_t pointCount = mesh.points.size() / 3;
        for (std::size_t t = 0; t < mesh.triangles.size() / 3; ++t) {
            const bool hasSt = (t < mesh.hasSt.size()) && mesh.hasSt[t] && (6 * t + 6 <= mesh.st.size());
            bool inRange = true;
            for (int k = 0; k < 3; ++k) {
                const int32_t index = mesh.triangles[3 * t + std::size_t(k)];
                inRange = inRange && (index >= 0) && (std::size_t(index) < pointCount);
            }
            const bool hasNormal = 3 * t + 3 <= mesh.normals.size();
            double corner[3][3] = {};
            double normal[3] = {};
            for (int k = 0; (k < 3) && inRange; ++k) {
                const std::size_t index = std::size_t(mesh.triangles[3 * t + std::size_t(k)]);
                for (int i = 0; i < 3; ++i) {
                    corner[k][i] = mesh.points[3 * index + std::size_t(i)];
                }
            }
            for (int i = 0; (i < 3) && hasNormal; ++i) {
                normal[i] = mesh.normals[3 * t + std::size_t(i)];
            }
            for (int k = 0; k < 3; ++k) {
                for (int i = 0; i < 3; ++i) {
                    triangles.push_back(float(corner[k][i]));
                }
            }
            for (int i = 0; i < 3; ++i) {
                triangles.push_back(float(normal[i]));
            }
            for (int i = 0; i < 6; ++i) {
                st.push_back(hasSt ? mesh.st[6 * t + std::size_t(i)] : 0.f);
            }
            const bool valid = hasSt && inRange && hasNormal && layable(corner, normal);
            flags.push_back((hasSt ? 1u : 0u) | (valid ? 2u : 0u));
        }
    }
    meshFirst_.push_back(uint32_t(flags.size()));
    for (const Mesh& mesh : occluders) {
        addDepth(mesh);
    }

    meshesSet_ = false;
    depthCurrent_ = false;
    dropSurface();
    GpuStatus s = ensureBuffer(depthPoints_, points.size() * sizeof(float));
    if (s.ok()) {
        s = ensureBuffer(depthTriangles_, depthTriangles.size() * sizeof(uint32_t));
    }
    if (s.ok()) {
        s = ensureBuffer(targetSt_, st.size() * sizeof(float));
    }
    if (s.ok()) {
        s = ensureBuffer(targetFlags_, flags.size() * sizeof(uint32_t));
    }
    if (s.ok()) {
        s = ensureBuffer(targetTriangles_, triangles.size() * sizeof(float));
    }
    Upload upload;
    upload.copy(bytesOf(points), depthPoints_);
    upload.copy(bytesOf(depthTriangles), depthTriangles_);
    upload.copy(bytesOf(st), targetSt_);
    upload.copy(bytesOf(flags), targetFlags_);
    upload.copy(bytesOf(triangles), targetTriangles_);
    if (s.ok()) {
        s = stage(upload, uploadStaging_);
    }
    if (s.ok() && !upload.copies.empty()) {
        s = run([this, &upload](GpuRecordContext& ctx) { return recordUpload(ctx, upload, uploadStaging_); });
    }
    if (!s.ok()) {
        return s;
    }
    depthTriangleCount_ = uint32_t(depthTriangles.size() / 3);
    targetTriangleCount_ = uint32_t(flags.size());
    meshesSet_ = true;
    ++counters_.meshUploads;

    return s;
}

GpuStatus
GpuTexelPaint::setCamera(const Camera& camera)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    if (cameraSet_ && (camera == camera_)) {
        return {};
    }
    const uint32_t limit = device_.info().maxImageDimension2D;
    if ((camera.mapWidth == 0) || (camera.mapHeight == 0) || (camera.mapWidth > limit) || (camera.mapHeight > limit)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the depth map's size is empty or past the device's limit");
    }
    std::vector<float> values;
    values.reserve(kCameraFloats);
    for (double v : camera.viewProjection) {
        values.push_back(float(v));
    }
    for (int r = 0; r < 4; ++r) {
        values.push_back(float(camera.worldToCamera[std::size_t(4 * r + 2)]));
    }
    for (double v : camera.eye) {
        values.push_back(float(v));
    }
    for (double v : camera.towardCamera) {
        values.push_back(float(v));
    }
    values.push_back(float(camera.viewWidth));
    values.push_back(float(camera.viewHeight));
    if (!cameraSet_ || (camera.mapWidth != camera_.mapWidth) || (camera.mapHeight != camera_.mapHeight)) {
        depthColour_.reset();
        depthAttachment_.reset();
    }
    cameraSet_ = false;
    depthCurrent_ = false;
    GpuStatus s = ensureBuffer(cameraBuffer_, values.size() * sizeof(float));
    Upload upload;
    upload.copy(bytesOf(values), cameraBuffer_);
    if (s.ok()) {
        s = stage(upload, uploadStaging_);
    }
    if (s.ok()) {
        s = run([this, &upload](GpuRecordContext& ctx) { return recordUpload(ctx, upload, uploadStaging_); });
    }
    if (s.ok()) {
        camera_ = camera;
        cameraSet_ = true;
    }

    return s;
}

void
GpuTexelPaint::setTileSize(int size)
{
    (void)submitLay();
    if (size != size_) {
        size_ = size;
        dropSurface();
        dropPages();
    }
}

GpuStatus
GpuTexelPaint::recordDepthMap(GpuRecordContext& ctx)
{
    GpuStatus s;
    if (!depthColour_) {
        s = GpuTexture::createAttachment(device_, camera_.mapWidth, camera_.mapHeight, VK_FORMAT_R32_SFLOAT, depthColour_);
    }
    if (s.ok() && !depthAttachment_) {
        s = GpuTexture::createDepthAttachment(device_, camera_.mapWidth, camera_.mapHeight, depthAttachment_);
    }
    if (s.ok()) {
        s = ensureBuffer(depthMap_, VkDeviceSize(camera_.mapWidth) * camera_.mapHeight * sizeof(float));
    }
    if (!s.ok()) {
        return s;
    }
    DepthPush push {};
    for (int i = 0; i < 16; ++i) {
        push.rows[i] = float(camera_.viewProjection[std::size_t(i)]);
    }
    for (int r = 0; r < 4; ++r) {
        push.depthColumn[r] = float(camera_.worldToCamera[std::size_t(4 * r + 2)]);
    }
    const float infinity = std::numeric_limits<float>::infinity();
    s = ctx.beginRaster(*depthColour_, { infinity, infinity, infinity, infinity }, depthAttachment_.get(), 1.f);
    if (s.ok() && (depthTriangleCount_ > 0)) {
        s = ctx.draw(GpuRasterId::paint_depth, GpuRasterBlend::Replace, { &depthPoints_, &depthTriangles_ }, bytesOf(push),
                     3 * depthTriangleCount_);
    }
    if (s.ok()) {
        s = ctx.endRaster();
    }
    if (s.ok()) {
        s = ctx.copyToImage(depthMap_);
    }

    return s;
}

GpuStatus
GpuTexelPaint::buildDepthMap()
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    if (!meshesSet_ || !cameraSet_) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the depth map needs meshes and a camera");
    }
    if (depthCurrent_) {
        return {};
    }
    const GpuStatus s = run([this](GpuRecordContext& ctx) { return recordDepthMap(ctx); });
    depthCurrent_ = s.ok();
    if (s.ok()) {
        ++counters_.depthMaps;
    }

    return s;
}

GpuStatus
GpuTexelPaint::readDepthMap(std::vector<float>& depth)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    GpuStatus s = buildDepthMap();
    const VkDeviceSize bytes = VkDeviceSize(camera_.mapWidth) * camera_.mapHeight * sizeof(float);
    GpuBuffer staging;
    if (s.ok()) {
        s = GpuBuffer::createStaging(device_, bytes, kGpuBufferDefaultUsage, staging);
    }
    if (s.ok()) {
        s = run([&](GpuRecordContext& ctx) { return ctx.copyBuffer(depthMap_, 0, staging, 0, bytes); });
    }
    if (s.ok()) {
        depth.resize(std::size_t(camera_.mapWidth) * camera_.mapHeight);
        std::memcpy(depth.data(), staging.mapped(), bytes);
    }

    return s;
}

GpuStatus
GpuTexelPaint::planSurface(std::span<const PageKey> pages,
                           std::vector<SurfaceChunk>& chunks,
                           std::vector<int32_t>& entries)
{
    const int side = pagesPerSide();
    std::map<int, std::set<SurfaceKey>> missing;
    std::size_t count = 0;
    for (const PageKey& page : pages) {
        const SurfaceKey key { page.tile, page.px, page.py };
        if ((page.tile < 1001) || (page.px < 0) || (page.py < 0) || (page.px >= side) || (page.py >= side) || surfaceSlots_.count(key)) {
            continue;
        }
        if (missing[page.tile].insert(key).second) {
            ++count;
        }
    }
    if (count == 0) {
        return {};
    }
    GpuStatus s = growAtlases({ { &surfaceAtlas_, kSurfaceSlotBytes } }, surfaceCapacity_, uint32_t(surfaceSlots_.size() + count));
    if (!s.ok()) {
        return s;
    }
    const int region = surfaceSide();
    for (const std::pair<const int, std::set<SurfaceKey>>& tile : missing) {
        int px0 = side;
        int py0 = side;
        int px1 = 0;
        int py1 = 0;
        for (const SurfaceKey& key : tile.second) {
            px0 = std::min(px0, key.px);
            py0 = std::min(py0, key.py);
            px1 = std::max(px1, key.px + 1);
            py1 = std::max(py1, key.py + 1);
        }
        for (int cy = py0; cy < py1; cy += kSurfaceChunkPages) {
            for (int cx = px0; cx < px1; cx += kSurfaceChunkPages) {
                SurfaceChunk chunk;
                chunk.tile = tile.first;
                chunk.x1 = cx * kPageSize;
                chunk.y1 = cy * kPageSize;
                chunk.width = std::min(region, size_ - chunk.x1);
                chunk.height = std::min(region, size_ - chunk.y1);
                chunk.firstEntry = uint32_t(entries.size() / 3);
                for (const SurfaceKey& key : tile.second) {
                    if ((key.px >= cx) && (key.px < cx + kSurfaceChunkPages) && (key.py >= cy) && (key.py < cy + kSurfaceChunkPages)) {
                        const uint32_t slot = uint32_t(surfaceSlots_.size());
                        surfaceSlots_[key] = slot;
                        entries.push_back(int32_t(slot));
                        entries.push_back(key.px * kPageSize - chunk.x1);
                        entries.push_back(key.py * kPageSize - chunk.y1);
                        ++chunk.pageCount;
                    }
                }
                if (chunk.pageCount > 0) {
                    chunks.push_back(chunk);
                }
            }
        }
    }

    return s;
}

GpuStatus
GpuTexelPaint::recordSurface(GpuRecordContext& ctx,
                             const std::vector<SurfaceChunk>& chunks)
{
    if (chunks.empty()) {
        return {};
    }
    // Every chunk draws into one attachment of the widest chunk's size, so that a batch of them reuses
    // it; a chunk at the tile's edge stores only its part of it.
    const int side = surfaceSide();
    GpuStatus s;
    if (!regionAttachment_ || (regionSide_ != side)) {
        regionAttachment_.reset();
        s = GpuTexture::createAttachment(device_, uint32_t(side), uint32_t(side), VK_FORMAT_R32G32B32A32_UINT, regionAttachment_);
        regionSide_ = s.ok() ? side : 0;
    }
    if (s.ok()) {
        s = ensureBuffer(region_, regionAttachment_->packedBytes());
    }
    for (std::size_t i = 0; (i < chunks.size()) && s.ok(); ++i) {
        const SurfaceChunk& chunk = chunks[i];
        const SurfacePush push { (chunk.tile - 1001) % 10, (chunk.tile - 1001) / 10, size_, chunk.x1, chunk.y1, side, side, 0 };
        const StorePush store { chunk.width, chunk.height, side, chunk.pageCount, chunk.firstEntry, 0u, 0u, 0u };
        s = ctx.beginRasterUint(*regionAttachment_, { 0u, 0u, 0u, 0u });
        if (s.ok() && (targetTriangleCount_ > 0)) {
            s = ctx.draw(GpuRasterId::paint_surface, GpuRasterBlend::Replace, { &targetSt_, &targetFlags_ }, bytesOf(push),
                         3 * targetTriangleCount_);
        }
        if (s.ok()) {
            s = ctx.endRaster();
        }
        if (s.ok()) {
            s = ctx.copyToImage(region_);
        }
        if (s.ok()) {
            s = ctx.dispatch(GpuKernelId::paint_surface_store, { &region_, &storeEntries_, &surfaceAtlas_ }, store,
                             { uint32_t(kPageTexels), chunk.pageCount, 1u });
        }
        if (s.ok()) {
            ++counters_.surfaceChunks;
        }
    }

    return s;
}

GpuStatus
GpuTexelPaint::prepareSurface(std::span<const PageKey> pages)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    if (!meshesSet_ || (size_ <= 0)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the surface map needs meshes and a tile size");
    }
    std::vector<SurfaceChunk> chunks;
    std::vector<int32_t> entries;
    GpuStatus s = planSurface(pages, chunks, entries);
    Upload upload;
    if (s.ok() && !chunks.empty()) {
        s = ensureBuffer(storeEntries_, entries.size() * sizeof(int32_t));
        upload.copy(bytesOf(entries), storeEntries_);
    }
    if (s.ok() && !chunks.empty()) {
        s = stage(upload, uploadStaging_);
    }
    if (s.ok() && !chunks.empty()) {
        s = run([&](GpuRecordContext& ctx) {
            GpuStatus r = recordUpload(ctx, upload, uploadStaging_);
            if (r.ok()) {
                r = recordSurface(ctx, chunks);
            }
            return r;
        });
    }
    if (!s.ok()) {
        dropSurface();
    }

    return s;
}

GpuStatus
GpuTexelPaint::readSurface(const PageKey& page,
                           std::vector<SurfaceTexel>& texels)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    const std::map<SurfaceKey, uint32_t>::const_iterator it = surfaceSlots_.find(SurfaceKey { page.tile, page.px, page.py });
    if (it == surfaceSlots_.end()) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the page's surface map was not drawn");
    }
    GpuBuffer staging;
    GpuStatus s = GpuBuffer::createStaging(device_, kSurfaceSlotBytes, kGpuBufferDefaultUsage, staging);
    if (s.ok()) {
        s = run([&](GpuRecordContext& ctx) {
            return ctx.copyBuffer(surfaceAtlas_, VkDeviceSize(it->second) * kSurfaceSlotBytes, staging, 0, kSurfaceSlotBytes);
        });
    }
    if (!s.ok()) {
        return s;
    }
    const uint32_t* words = static_cast<const uint32_t*>(staging.mapped());
    texels.assign(std::size_t(kPageTexels), SurfaceTexel());
    for (std::size_t i = 0; i < texels.size(); ++i) {
        const uint32_t owner = words[4 * i];
        if (owner == 0u) {
            continue;
        }
        const uint32_t triangle = owner - 1u;
        const std::size_t mesh = std::size_t(std::upper_bound(meshFirst_.begin(), meshFirst_.end(), triangle) - meshFirst_.begin()) - 1;
        texels[i].mesh = int(mesh);
        texels[i].triangle = int(triangle - meshFirst_[mesh]);
        std::memcpy(texels[i].weights.data(), words + 4 * i + 1, 3 * sizeof(float));
    }

    return s;
}

GpuStatus
GpuTexelPaint::assignPaintSlots(std::span<const PageKey> keys)
{
    std::set<PageKey> fresh;
    for (const PageKey& key : keys) {
        if (!paintSlots_.count(key)) {
            fresh.insert(key);
        }
    }
    const GpuStatus s = growAtlases({ { &pre_, kPageBytes }, { &out_, kPageBytes }, { &fill_, kPageBytes }, { &mask_, kTexelWordBytes }, { &laid_, kTexelWordBytes }, { &filled_, kTexelWordBytes }, { &carried_, sizeof(uint32_t) } },
                                    paintCapacity_, uint32_t(paintSlots_.size() + fresh.size()));
    if (!s.ok()) {
        return s;
    }
    for (const PageKey& key : fresh) {
        const uint32_t slot = uint32_t(paintSlots_.size());
        paintSlots_[key] = slot;
    }

    return s;
}

void
GpuTexelPaint::addPageCopies(Upload& upload,
                             std::span<const PageKey> keys,
                             std::span<const VkDeviceSize> offsets)
{
    if (keys.empty()) {
        return;
    }
    const VkDeviceSize zeros = upload.reserve(std::size_t(kTexelWordBytes));
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const VkDeviceSize slot = paintSlots_.find(keys[i])->second;
        const VkDeviceSize from = offsets[i];
        upload.copies.push_back(Upload::Copy { &pre_, from, slot * kPageBytes, kPageBytes });
        upload.copies.push_back(Upload::Copy { &out_, from, slot * kPageBytes, kPageBytes });
        for (const GpuBuffer* words : { &mask_, &laid_, &filled_ }) {
            upload.copies.push_back(Upload::Copy { words, zeros, slot * kTexelWordBytes, kTexelWordBytes });
        }
        upload.copies.push_back(Upload::Copy { &carried_, zeros, slot * sizeof(uint32_t), sizeof(uint32_t) });
    }
    counters_.pagesUploaded += keys.size();
}

GpuStatus
GpuTexelPaint::uploadPages(std::span<const PageKey> keys,
                           std::span<const float> data)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    if (data.size() != keys.size() * std::size_t(kPageFloats)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the page data does not match the pages");
    }
    GpuStatus s = assignPaintSlots(keys);
    if (!s.ok() || keys.empty()) {
        return s;
    }
    Upload upload;
    const VkDeviceSize at = upload.add(std::as_bytes(data));
    std::vector<VkDeviceSize> offsets(keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i) {
        offsets[i] = at + i * kPageBytes;
    }
    addPageCopies(upload, keys, offsets);
    s = stage(upload, uploadStaging_);
    if (s.ok()) {
        s = run([this, &upload](GpuRecordContext& ctx) { return recordUpload(ctx, upload, uploadStaging_); });
    }
    if (s.ok()) {
        dirty_.insert(keys.begin(), keys.end());
    } else {
        dropPages();
    }

    return s;
}

GpuStatus
GpuTexelPaint::planPages(std::span<const PageKey> keys,
                         const ReadPages& readPages,
                         Upload& upload,
                         std::span<const PageKey> around)
{
    std::set<PageKey> unique;
    std::vector<PageKey> reused;
    std::set<PageKey> fetchedPainted;
    for (const PageKey& key : keys) {
        if (paintSlots_.count(key)) {
            continue;
        }
        // A page read as one around the stroke is copied on the device rather than read again.
        if (belowSlots_.count(key)) {
            reused.push_back(key);
        } else if (fromResident(key)) {
            fetchedPainted.insert(key);
        } else {
            unique.insert(key);
        }
    }
    std::sort(reused.begin(), reused.end());
    reused.erase(std::unique(reused.begin(), reused.end()), reused.end());
    if (unique.empty() && reused.empty() && fetchedPainted.empty()) {
        return {};
    }
    const std::set<PageKey> wanted(keys.begin(), keys.end());
    std::set<PageKey> ring;
    std::vector<PageKey> fetchedHeld;
    for (const PageKey& key : around) {
        if ((key.tile >= 1001) && !wanted.count(key) && !paintSlots_.count(key) && !belowSlots_.count(key)) {
            if (fromResident(key)) {
                fetchedHeld.push_back(key);
            } else {
                ring.insert(key);
            }
        }
    }
    std::sort(fetchedHeld.begin(), fetchedHeld.end());
    fetchedHeld.erase(std::unique(fetchedHeld.begin(), fetchedHeld.end()), fetchedHeld.end());
    std::vector<PageKey> painted;
    std::vector<VkDeviceSize> paintedFrom;
    std::vector<PageKey> held;
    std::vector<VkDeviceSize> heldFrom;
    if (!unique.empty() || !ring.empty()) {
        if (!readPages) {
            return failure(VK_ERROR_INITIALIZATION_FAILED, "a page the stroke reaches was not uploaded");
        }
        // One read, in row order, so that a row's file bands are decoded once for the painted pages and
        // the pages around them alike.
        std::vector<PageKey> missing(unique.begin(), unique.end());
        missing.insert(missing.end(), ring.begin(), ring.end());
        std::sort(missing.begin(), missing.end(), rowMajor);
        const VkDeviceSize at = upload.reserve(missing.size() * std::size_t(kPageBytes));
        std::string error;
        if (!readPages(missing, reinterpret_cast<float*>(upload.bytes.data() + at), &error)) {
            GpuStatus stopped = failure(VK_INCOMPLETE, error.empty() ? std::string("the page reads were stopped") : error);
            stopped.aborted = error.empty();

            return stopped;
        }
        for (std::size_t i = 0; i < missing.size(); ++i) {
            const bool paints = unique.count(missing[i]) != 0;
            (paints ? painted : held).push_back(missing[i]);
            (paints ? paintedFrom : heldFrom).push_back(at + i * kPageBytes);
        }
    }
    counters_.pagesRead += painted.size();
    counters_.belowPagesRead += held.size();
    std::vector<PageKey> slotted = painted;
    slotted.insert(slotted.end(), reused.begin(), reused.end());
    slotted.insert(slotted.end(), fetchedPainted.begin(), fetchedPainted.end());
    GpuStatus s = assignPaintSlots(slotted);
    if (!s.ok()) {
        return s;
    }
    addPageCopies(upload, painted, paintedFrom);
    if (!fetchedPainted.empty()) {
        const std::vector<PageKey> fetched(fetchedPainted.begin(), fetchedPainted.end());
        std::vector<uint32_t> slots;
        const VkDeviceSize zeros = upload.reserve(std::size_t(kTexelWordBytes));
        for (const PageKey& key : fetched) {
            const uint32_t slot = paintSlots_.find(key)->second;
            slots.push_back(slot);
            for (const GpuBuffer* words : { &mask_, &laid_, &filled_ }) {
                upload.copies.push_back(Upload::Copy { words, zeros, VkDeviceSize(slot) * kTexelWordBytes, kTexelWordBytes });
            }
            upload.copies.push_back(Upload::Copy { &carried_, zeros, VkDeviceSize(slot) * sizeof(uint32_t), sizeof(uint32_t) });
        }
        addFetches(upload, fetched, slots, &pre_, &out_);
    }
    if (!reused.empty()) {
        const VkDeviceSize zeros = upload.reserve(std::size_t(kTexelWordBytes));
        for (const PageKey& key : reused) {
            const VkDeviceSize from = VkDeviceSize(belowSlots_.find(key)->second) * kPageBytes;
            const VkDeviceSize slot = paintSlots_.find(key)->second;
            for (const GpuBuffer* dst : { &pre_, &out_ }) {
                upload.deviceCopies.push_back(Upload::DeviceCopy { &below_, dst, VkBufferCopy { from, slot * kPageBytes, kPageBytes } });
            }
            for (const GpuBuffer* words : { &mask_, &laid_, &filled_ }) {
                upload.copies.push_back(Upload::Copy { words, zeros, slot * kTexelWordBytes, kTexelWordBytes });
            }
            upload.copies.push_back(Upload::Copy { &carried_, zeros, slot * sizeof(uint32_t), sizeof(uint32_t) });
        }
        counters_.belowPagesReused += reused.size();
    }
    if (held.empty() && fetchedHeld.empty()) {
        return finishFetches(upload);
    }
    // Past the budget, compose() reads the pages around again when it needs them; any other failure
    // is the device's.
    const GpuStatus grown = growAtlases({ { &below_, kPageBytes } }, belowCapacity_, uint32_t(belowSlots_.size() + held.size() + fetchedHeld.size()));
    if ((grown.result == VK_ERROR_OUT_OF_DEVICE_MEMORY) || grown.budgetContention) {
        return finishFetches(upload);
    }
    if (!grown.ok()) {
        return grown;
    }
    for (std::size_t i = 0; i < held.size(); ++i) {
        const uint32_t slot = uint32_t(belowSlots_.size());
        belowSlots_[held[i]] = slot;
        upload.copies.push_back(Upload::Copy { &below_, heldFrom[i], VkDeviceSize(slot) * kPageBytes, kPageBytes });
    }
    std::vector<uint32_t> heldSlots;
    for (const PageKey& key : fetchedHeld) {
        const uint32_t slot = uint32_t(belowSlots_.size());
        belowSlots_[key] = slot;
        heldSlots.push_back(slot);
    }
    addFetches(upload, fetchedHeld, heldSlots, &below_, &below_);

    return finishFetches(upload);
}

std::vector<GpuTexelPaint::PageKey>
GpuTexelPaint::gutterTargets(std::span<const PageKey> pages) const
{
    const int side = pagesPerSide();
    std::set<PageKey> targets;
    for (const PageKey& page : pages) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const PageKey key { page.tile, page.plane, page.px + dx, page.py + dy };
                if ((key.px >= 0) && (key.py >= 0) && (key.px < side) && (key.py < side)) {
                    targets.insert(key);
                }
            }
        }
    }

    return std::vector<PageKey>(targets.begin(), targets.end());
}

GpuStatus
GpuTexelPaint::layDabs(const Brush& brush,
                       std::span<const Dab> dabs,
                       std::span<const PageKey> pages,
                       const ReadPages& readPages,
                       std::span<const std::vector<PageKey>> reached,
                       const ReadBack* readBack,
                       std::span<const PageKey> around,
                       const Journal* journal,
                       bool defer)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    if (!meshesSet_ || !cameraSet_ || (size_ <= 0)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "laying dabs needs meshes, a camera and a tile size");
    }
    if (!reached.empty() && (reached.size() != dabs.size())) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the pages each dab reaches do not match the dabs");
    }
    const int side = pagesPerSide();
    std::set<PageKey> candidateSet;
    for (const PageKey& page : pages) {
        if ((page.tile >= 1001) && (page.px >= 0) && (page.py >= 0) && (page.px < side) && (page.py < side)) {
            candidateSet.insert(page);
        }
    }
    if (dabs.empty() || candidateSet.empty()) {
        return readBack ? this->readPages(readBack->keys, *readBack->data, *readBack->laid) : GpuStatus();
    }
    // A device already past its budget gets nothing more; the caller lays the stroke elsewhere.
    if (GpuStatus room = withinBudget(0); !room.ok()) {
        return room;
    }
    const std::vector<PageKey> candidates(candidateSet.begin(), candidateSet.end());
    const std::vector<PageKey> targets = brush.gutter ? gutterTargets(candidates) : std::vector<PageKey>();
    const std::vector<PageKey> surfaceKeys = brush.gutter ? gutterTargets(targets) : candidates;
    const std::vector<PageKey> paintKeys = brush.gutter ? targets : candidates;

    // Pages are read before any slot is taken, so that a stopped read leaves the painter as it was.
    Upload upload;
    GpuStatus s = planPages(paintKeys, readPages, upload, around);
    if (!s.ok()) {
        return s;
    }
    std::vector<SurfaceChunk> chunks;
    std::vector<int32_t> storeEntries;
    s = planSurface(surfaceKeys, chunks, storeEntries);
    if (!s.ok()) {
        dropSurface();
        dropPages();

        return s;
    }

    std::vector<float> dabValues;
    std::vector<float> stopValues;
    dabValues.reserve(dabs.size() * kDabFloats);
    for (const Dab& dab : dabs) {
        const bool valid = !brush.surfaceFootprint || (dab.valid && (dab.worldPerUnit > 0.));
        const float values[kDabFloats] = { float(dab.centerX),
                                           float(dab.centerY),
                                           float(dab.internalRadius),
                                           float(dab.externalRadius),
                                           float(dab.opacity),
                                           float(stopValues.size() / 2),
                                           float(dab.opacityStops.size()),
                                           valid ? 1.f : 0.f,
                                           float(dab.centre[0]),
                                           float(dab.centre[1]),
                                           float(dab.centre[2]),
                                           float(dab.worldPerUnit),
                                           0.f,
                                           0.f,
                                           0.f,
                                           0.f };
        dabValues.insert(dabValues.end(), values, values + kDabFloats);
        for (const std::pair<double, double>& stop : dab.opacityStops) {
            stopValues.push_back(float(stop.first));
            stopValues.push_back(float(stop.second));
        }
    }
    // Per candidate page the dabs that reach it, in stroke order, so that a texel blends exactly the
    // dabs it would blend walking them all.
    std::vector<std::vector<uint32_t>> bins(candidates.size());
    if (reached.empty()) {
        for (std::vector<uint32_t>& bin : bins) {
            bin.resize(dabs.size());
            for (std::size_t d = 0; d < dabs.size(); ++d) {
                bin[d] = uint32_t(d);
            }
        }
    } else {
        for (std::size_t d = 0; d < dabs.size(); ++d) {
            for (const PageKey& key : reached[d]) {
                const std::vector<PageKey>::const_iterator it = std::lower_bound(candidates.begin(), candidates.end(), key);
                if ((it == candidates.end()) || (*it != key)) {
                    continue;
                }
                std::vector<uint32_t>& bin = bins[std::size_t(it - candidates.begin())];
                if (bin.empty() || (bin.back() != uint32_t(d))) {
                    bin.push_back(uint32_t(d));
                }
            }
        }
    }
    const auto surfaceSlot = [this](const PageKey& key) -> int32_t {
        const std::map<SurfaceKey, uint32_t>::const_iterator it = surfaceSlots_.find(SurfaceKey { key.tile, key.px, key.py });
        return (it != surfaceSlots_.end()) ? int32_t(it->second) : -1;
    };
    const auto paintSlot = [this](const PageKey& key) -> int32_t {
        const std::map<PageKey, uint32_t>::const_iterator it = paintSlots_.find(key);
        return (it != paintSlots_.end()) ? int32_t(it->second) : -1;
    };
    std::vector<int32_t> dabEntries;
    std::vector<uint32_t> binValues;
    dabEntries.reserve(candidates.size() * kDabEntryInts);
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const PageKey& key = candidates[i];
        dabEntries.push_back(paintSlot(key));
        dabEntries.push_back(surfaceSlot(key));
        dabEntries.push_back(key.px * kPageSize);
        dabEntries.push_back(key.py * kPageSize);
        dabEntries.push_back(int32_t(binValues.size()));
        dabEntries.push_back(int32_t(bins[i].size()));
        binValues.insert(binValues.end(), bins[i].begin(), bins[i].end());
    }
    std::vector<int32_t> gutterEntries;
    gutterEntries.reserve(targets.size() * kGutterEntryInts);
    for (const PageKey& key : targets) {
        gutterEntries.push_back(key.px);
        gutterEntries.push_back(key.py);
        for (int pass = 0; pass < 2; ++pass) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const PageKey around { key.tile, key.plane, key.px + dx, key.py + dy };
                    gutterEntries.push_back((pass == 0) ? paintSlot(around) : surfaceSlot(around));
                }
            }
        }
    }

    s = ensureBuffer(dabs_, dabValues.size() * sizeof(float));
    if (s.ok()) {
        s = ensureBuffer(stops_, stopValues.size() * sizeof(float));
    }
    if (s.ok()) {
        s = ensureBuffer(dabEntries_, dabEntries.size() * sizeof(int32_t));
    }
    if (s.ok()) {
        s = ensureBuffer(dabBins_, binValues.size() * sizeof(uint32_t));
    }
    if (s.ok()) {
        s = ensureBuffer(gutterEntries_, gutterEntries.size() * sizeof(int32_t));
    }
    if (s.ok()) {
        s = ensureBuffer(storeEntries_, storeEntries.size() * sizeof(int32_t));
    }
    upload.copy(bytesOf(dabValues), dabs_);
    upload.copy(bytesOf(stopValues), stops_);
    upload.copy(bytesOf(dabEntries), dabEntries_);
    upload.copy(bytesOf(binValues), dabBins_);
    upload.copy(bytesOf(gutterEntries), gutterEntries_);
    upload.copy(bytesOf(storeEntries), storeEntries_);
    PendingRead read;
    if (s.ok() && readBack) {
        s = planRead(readBack->keys, read);
    }
    std::vector<uint32_t> journalSlots;
    if (s.ok() && journal) {
        for (const PageKey& key : journal->keys) {
            const std::map<PageKey, uint32_t>::const_iterator it = paintSlots_.find(key);
            if (it == paintSlots_.end()) {
                s = failure(VK_ERROR_INITIALIZATION_FAILED, "a journalled page is not held");
                break;
            }
            journalSlots.push_back(it->second);
        }
        const VkDeviceSize bytes = VkDeviceSize(journalSlots.size()) * kReadPageBytes;
        if (s.ok() && (bytes > 0) && (journalStaging_.size() < bytes)) {
            journalStaging_.reset();
            s = withinBudget(stagingSize(bytes));
            if (s.ok()) {
                s = GpuBuffer::createStaging(device_, stagingSize(bytes), kGpuBufferDefaultUsage, journalStaging_);
            }
        }
    }
    defer = defer && !readBack && !journal;
    GpuBuffer& staging = defer ? layStaging_ : uploadStaging_;
    if (s.ok()) {
        s = stage(upload, staging);
    }
    if (!s.ok()) {
        dropSurface();
        dropPages();

        return s;
    }

    uint32_t flags = (brush.buildUp ? 1u : 0u) | (brush.surfaceFootprint ? 2u : 0u) | (camera_.perspective ? 4u : 0u);
    for (int c = 0; c < 4; ++c) {
        flags |= brush.channels[std::size_t(c)] ? (8u << c) : 0u;
    }
    const DabPush dabPush { uint32_t(dabs.size()),
                            uint32_t(candidates.size()),
                            flags,
                            int32_t(camera_.mapWidth),
                            int32_t(camera_.mapHeight),
                            brush.color[0],
                            brush.color[1],
                            brush.color[2],
                            float(std::max(brush.depthBias, kMinimumBias)),
                            0u,
                            0u,
                            0u };
    const GutterPush gutterPush { uint32_t(targets.size()), int32_t(size_), 0u, 0u };
    const bool drawDepth = !depthCurrent_;
    // Captures by value, as a deferred batch is recorded after this call returns.
    std::function<GpuStatus(GpuRecordContext&)> lay = [this, upload = std::move(upload), from = &staging, journalSlots, drawDepth, chunks = std::move(chunks),
                                                       dabPush, gutterPush, pageCount = uint32_t(candidates.size()),
                                                       gutterCount = uint32_t(targets.size())](GpuRecordContext& ctx) {
        GpuStatus r = recordUpload(ctx, upload, *from);
        // Before any dab, so that the journal holds the pages as they were.
        if (r.ok() && !journalSlots.empty()) {
            r = recordSlotCopies(ctx, journalSlots, journalStaging_);
        }
        if (r.ok() && drawDepth) {
            r = recordDepthMap(ctx);
        }
        if (r.ok()) {
            r = recordSurface(ctx, chunks);
        }
        if (r.ok()) {
            ctx.computeBarrier();
            r = ctx.dispatch(GpuKernelId::paint_dabs,
                             { &dabEntries_, &surfaceAtlas_, &targetTriangles_, &targetFlags_, &cameraBuffer_, &depthMap_, &dabs_,
                               &stops_, &pre_, &out_, &mask_, &laid_, &dabBins_ },
                             dabPush, { uint32_t(kPageTexels), pageCount, 1u });
        }
        if (r.ok() && (gutterCount > 0)) {
            ctx.computeBarrier();
            r = ctx.dispatch(GpuKernelId::paint_gutter, { &gutterEntries_, &surfaceAtlas_, &out_, &laid_, &fill_, &filled_ }, gutterPush,
                             { uint32_t(kPageTexels), gutterCount, 1u });
        }
        return r;
    };
    if (defer) {
        pendingLay_ = std::move(lay);
        ++counters_.deferredLays;
    } else {
        s = run([&](GpuRecordContext& ctx) {
            GpuStatus r = lay(ctx);
            if (r.ok() && readBack) {
                r = recordRead(ctx, read, 0);
            }
            return r;
        });
    }
    if (!s.ok()) {
        depthCurrent_ = false;
        dropSurface();
        dropPages();

        return s;
    }
    if (drawDepth) {
        depthCurrent_ = true;
        ++counters_.depthMaps;
    }
    dirty_.insert(paintKeys.begin(), paintKeys.end());
    if (journal) {
        journal->data->assign(journalSlots.size() * std::size_t(kPageFloats), 0.f);
        journal->laid->assign(journalSlots.size(), 0);
        const std::byte* base = static_cast<const std::byte*>(journalStaging_.mapped());
        for (std::size_t i = 0; i < journalSlots.size(); ++i) {
            unpackPage(base + i * kReadPageBytes, journal->data->data() + i * std::size_t(kPageFloats), (*journal->laid)[i]);
        }
        counters_.pagesJournalled += journalSlots.size();
    }
    if (readBack) {
        ++counters_.readBacks;
        readBack->data->assign(readBack->keys.size() * std::size_t(kPageFloats), 0.f);
        readBack->laid->assign(readBack->keys.size(), 0);
        finishRead(read, 0, *readBack->data, *readBack->laid);
        s = readChunks(read, kReadChunkPages, *readBack->data, *readBack->laid);
        if (!s.ok()) {
            // The pages hold this call's dabs, which the caller takes as not laid when it fails.
            dropPages();
        }
    }

    return s;
}

GpuStatus
GpuTexelPaint::planRead(std::span<const PageKey> keys,
                        PendingRead& read)
{
    read.held.clear();
    read.slotIndices.clear();
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const std::map<PageKey, uint32_t>::const_iterator it = paintSlots_.find(keys[i]);
        if (it != paintSlots_.end()) {
            read.held.push_back(i);
            read.slotIndices.push_back(it->second);
        }
    }
    const VkDeviceSize bytes = std::min(read.slotIndices.size(), kReadChunkPages) * kReadPageBytes;
    if ((bytes == 0) || (readStaging_.size() >= bytes)) {
        return {};
    }
    readStaging_.reset();

    return GpuBuffer::createStaging(device_, stagingSize(bytes), kGpuBufferDefaultUsage, readStaging_);
}

GpuStatus
GpuTexelPaint::recordRead(GpuRecordContext& ctx,
                          const PendingRead& read,
                          std::size_t first)
{
    const std::size_t end = std::min(read.slotIndices.size(), first + kReadChunkPages);
    if (first >= end) {
        return {};
    }

    return recordSlotCopies(ctx, std::span<const uint32_t>(read.slotIndices).subspan(first, end - first), readStaging_);
}

GpuStatus
GpuTexelPaint::recordSlotCopies(GpuRecordContext& ctx,
                                std::span<const uint32_t> slots,
                                const GpuBuffer& staging)
{
    std::vector<VkBufferCopy> outCopies;
    std::vector<VkBufferCopy> fillCopies;
    std::vector<VkBufferCopy> laidCopies;
    std::vector<VkBufferCopy> filledCopies;
    std::vector<VkBufferCopy> carriedCopies;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const VkDeviceSize at = i * kReadPageBytes;
        const VkDeviceSize slot = slots[i];
        outCopies.push_back(VkBufferCopy { slot * kPageBytes, at, kPageBytes });
        fillCopies.push_back(VkBufferCopy { slot * kPageBytes, at + kPageBytes, kPageBytes });
        laidCopies.push_back(VkBufferCopy { slot * kTexelWordBytes, at + 2 * kPageBytes, kTexelWordBytes });
        filledCopies.push_back(VkBufferCopy { slot * kTexelWordBytes, at + 2 * kPageBytes + kTexelWordBytes, kTexelWordBytes });
        carriedCopies.push_back(VkBufferCopy { slot * sizeof(uint32_t), at + 2 * kPageBytes + 2 * kTexelWordBytes, sizeof(uint32_t) });
    }
    GpuStatus s = ctx.copyBuffer(out_, staging, outCopies);
    if (s.ok()) {
        s = ctx.copyBuffer(fill_, staging, fillCopies);
    }
    if (s.ok()) {
        s = ctx.copyBuffer(laid_, staging, laidCopies);
    }
    if (s.ok()) {
        s = ctx.copyBuffer(filled_, staging, filledCopies);
    }
    if (s.ok()) {
        s = ctx.copyBuffer(carried_, staging, carriedCopies);
    }

    return s;
}

void
GpuTexelPaint::finishRead(const PendingRead& read,
                          std::size_t first,
                          std::vector<float>& data,
                          std::vector<uint8_t>& laid)
{
    const std::size_t end = std::min(read.held.size(), first + kReadChunkPages);
    if (first >= end) {
        return;
    }
    const std::byte* base = static_cast<const std::byte*>(readStaging_.mapped());
    for (std::size_t h = first; h < end; ++h) {
        const std::size_t i = read.held[h];
        unpackPage(base + (h - first) * kReadPageBytes, data.data() + i * std::size_t(kPageFloats), laid[i]);
    }
    counters_.pagesReadBack += end - first;
}

void
GpuTexelPaint::unpackPage(const std::byte* from,
                          float* page,
                          uint8_t& laid)
{
    const float* outValues = reinterpret_cast<const float*>(from);
    const float* fillValues = reinterpret_cast<const float*>(from + kPageBytes);
    const uint32_t* laidWords = reinterpret_cast<const uint32_t*>(from + 2 * kPageBytes);
    const uint32_t* filledWords = reinterpret_cast<const uint32_t*>(from + 2 * kPageBytes + kTexelWordBytes);
    uint32_t carried;
    std::memcpy(&carried, from + 2 * kPageBytes + 2 * kTexelWordBytes, sizeof(carried));
    if (carried) {
        laid = 1;
    }
    for (int t = 0; t < kPageTexels; ++t) {
        const float* values = filledWords[t] ? fillValues : outValues;
        for (int c = 0; c < 4; ++c) {
            page[4 * t + c] = roundToHalf(values[4 * t + c]);
        }
        page[4 * kPageTexels + t] = roundToHalf(values[4 * kPageTexels + t]);
        if (laidWords[t] || filledWords[t]) {
            laid = 1;
        }
    }
}

GpuStatus
GpuTexelPaint::readChunks(const PendingRead& read,
                          std::size_t first,
                          std::vector<float>& data,
                          std::vector<uint8_t>& laid)
{
    GpuStatus s;
    for (std::size_t from = first; (from < read.slotIndices.size()) && s.ok(); from += kReadChunkPages) {
        s = run([this, &read, from](GpuRecordContext& ctx) { return recordRead(ctx, read, from); });
        ++counters_.readBacks;
        if (s.ok()) {
            finishRead(read, from, data, laid);
        }
    }

    return s;
}

GpuStatus
GpuTexelPaint::readPages(std::span<const PageKey> keys,
                         std::vector<float>& data,
                         std::vector<uint8_t>& laid)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    PendingRead read;
    GpuStatus s = planRead(keys, read);
    if (!s.ok()) {
        return s;
    }
    std::vector<float> values(keys.size() * std::size_t(kPageFloats), 0.f);
    std::vector<uint8_t> laidPages(keys.size(), 0);
    s = readChunks(read, 0, values, laidPages);
    if (s.ok()) {
        data.swap(values);
        laid.swap(laidPages);
    }

    return s;
}

GpuTexelPaint::Download::Download(GpuDevice& device)
    : device_(device)
{
}

GpuTexelPaint::Download::~Download()
{
    if (timeline_ != VK_NULL_HANDLE) {
        const VkDevice vk = device_.device();
        const VkSemaphore timeline = timeline_;
        device_.destroyWhenRetired([vk, timeline]() { vkDestroySemaphore(vk, timeline, nullptr); });
    }
}

GpuStatus
GpuTexelPaint::Download::wait(uint64_t timeoutNs,
                              const std::function<bool()>& stop)
{
    if (reached_ || (timeline_ == VK_NULL_HANDLE)) {
        return {};
    }
    GpuStatus s;
    for (uint64_t waitedNs = 0;;) {
        const uint64_t slice = std::min(kStopPollNs / 4, timeoutNs - waitedNs);
        s = device_.waitSemaphore(timeline_, 1, slice);
        waitedNs += slice;
        if (s.result != VK_TIMEOUT) {
            break;
        }
        if (waitedNs >= timeoutNs) {
            return s;
        }
        if (stop && stop()) {
            GpuStatus stopped { VK_INCOMPLETE, "texel paint: the wait for a download was stopped" };
            stopped.aborted = true;

            return stopped;
        }
    }
    reached_ = s.ok();
    // What retired with the copy is released by a reap, which nothing else may run for a while.
    device_.reapRetired();

    return s;
}

void
GpuTexelPaint::Download::unpack(std::vector<float>& data,
                                std::vector<uint8_t>& laid) const
{
    data.assign(keys_.size() * std::size_t(kPageFloats), 0.f);
    laid.assign(keys_.size(), 0);
    for (std::size_t h = 0; h < held_.size(); ++h) {
        const GpuBuffer& staging = (*staging_)[h / kReadChunkPages];
        const std::byte* base = static_cast<const std::byte*>(staging.mapped());
        const std::size_t i = held_[h];
        unpackPage(base + (h % kReadChunkPages) * kReadPageBytes, data.data() + i * std::size_t(kPageFloats), laid[i]);
    }
}

GpuStatus
GpuTexelPaint::startDownload(std::span<const PageKey> keys,
                             std::shared_ptr<Download>& out)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    std::shared_ptr<Download> download(new Download(device_));
    download->keys_.assign(keys.begin(), keys.end());
    download->staging_ = std::make_shared<std::vector<GpuBuffer>>();
    std::vector<uint32_t> slots;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const std::map<PageKey, uint32_t>::const_iterator it = paintSlots_.find(keys[i]);
        if (it != paintSlots_.end()) {
            download->held_.push_back(i);
            slots.push_back(it->second);
        }
    }
    if (slots.empty()) {
        out = download;

        return {};
    }
    std::unique_ptr<GpuRecordContext> ctx;
    GpuStatus s = GpuRecordContext::createRaster(registry_, ctx, nullptr, pipelines_);
    if (s.ok()) {
        s = device_.createTimelineSemaphore(0, download->timeline_);
    }
    for (std::size_t first = 0; s.ok() && (first < slots.size()); first += kReadChunkPages) {
        const std::size_t count = std::min(kReadChunkPages, slots.size() - first);
        GpuBuffer staging;
        s = GpuBuffer::createStaging(device_, stagingSize(count * kReadPageBytes), kGpuBufferDefaultUsage, staging);
        if (s.ok()) {
            download->staging_->push_back(std::move(staging));
            s = recordSlotCopies(*ctx, std::span<const uint32_t>(slots).subspan(first, count), download->staging_->back());
        }
    }
    if (s.ok()) {
        ctx->hold(download->staging_);
        bool submitted = false;
        s = ctx->submitAndRetire({ download->timeline_, 1 }, 30'000'000'000ull, {}, &submitted);
        ++counters_.submits;
        counters_.pagesReadBack += slots.size();
        if (!submitted && s.ok()) {
            s = GpuStatus { VK_INCOMPLETE, "texel paint: the download was not submitted" };
        }
    }
    if (s.ok()) {
        out = download;
    }

    return s;
}

std::vector<GpuTexelPaint::PageKey>
GpuTexelPaint::dirtyPages() const
{
    return std::vector<PageKey>(dirty_.begin(), dirty_.end());
}

GpuStatus
GpuTexelPaint::ensureScratch(GpuBuffer& buffer,
                             VkDeviceSize bytes)
{
    bytes = std::max(bytes, kMinBufferBytes);
    if (buffer.size() >= bytes) {
        return {};
    }
    if (GpuStatus room = withinBudget(bytes - buffer.size()); !room.ok()) {
        return room;
    }

    return ensureBuffer(buffer, bytes);
}

GpuStatus
GpuTexelPaint::ensureComposed(VkDeviceSize bytes,
                              bool external)
{
    // GL imports a buffer only this much longer than what it reads of it.
    const VkDeviceSize needed = bytes + GlExternal::kImportSlackBytes;
    // A buffer a past stroke grew past what is kept goes once a compose needs far less of it.
    const bool oversized = (composed_.size() > kKeptAtlasBytes) && (stagingSize(needed) <= composed_.size() / 4);
    if (composed_ && (composedExternal_ == external) && (composed_.size() >= needed) && !oversized) {
        return {};
    }
    if (external && !device_.info().externalMemoryFd) {
        return failure(VK_ERROR_FEATURE_NOT_PRESENT, "the device cannot export the composed texels");
    }
    const VkDeviceSize size = stagingSize(needed);
    if (GpuStatus room = withinBudget(size - std::min(size, composed_.size())); !room.ok()) {
        return room;
    }
    composed_.reset();
    composedReleased_ = false;
    composedGeneration_ = nextComposedGeneration();
    composedExternal_ = external;

    return external ? GpuBuffer::createExportable(device_, size, kGpuBufferDefaultUsage, composed_)
                    : GpuBuffer::createDeviceLocal(device_, size, kGpuBufferDefaultUsage, composed_);
}

GpuStatus
GpuTexelPaint::compose(const Compose& request,
                       std::vector<ComposedRect>& rects)
{
    rects.clear();
    if (size_ <= 0) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "composing needs a tile size");
    }
    const int side = pagesPerSide();
    const std::vector<PageKey> dirty = dirtyPages();
    std::vector<PageKey> keys;
    for (const PageKey& key : request.pages.empty() ? std::span<const PageKey>(dirty) : request.pages) {
        if ((key.tile >= 1001) && (key.px >= 0) && (key.py >= 0) && (key.px < side) && (key.py < side)) {
            keys.push_back(key);
        }
    }
    std::sort(keys.begin(), keys.end(), rowMajor);
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    const auto forget = [this, &request, &keys]() {
        if (request.pages.empty()) {
            dirty_.clear();
        }
        for (const PageKey& key : keys) {
            dirty_.erase(key);
        }
    };
    if (keys.empty()) {
        composedBytes_ = 0;
        forget();

        return {};
    }

    // As TexturePaintBase's pageRuns() joins a row's pages and LiveTextureStore::rewriteFrozen() grows them.
    struct Planned {
        ComposedRect rect;
        int rendered[4] = { 0, 0, 0, 0 };
        int firstPage[2] = { 0, 0 };
        int pagesWide = 0;
        int pagesHigh = 0;
    };
    const int band = request.premultiplied ? 0 : kComposeFillBand;
    std::vector<Planned> planned;
    for (std::size_t first = 0; first < keys.size();) {
        std::size_t last = first;
        while ((last + 1 < keys.size()) && (keys[last + 1].tile == keys[first].tile) && (keys[last + 1].plane == keys[first].plane)
               && (keys[last + 1].py == keys[first].py) && (keys[last + 1].px == keys[last].px + 1)) {
            ++last;
        }
        Planned plan;
        plan.rect.tile = keys[first].tile;
        plan.rect.plane = keys[first].plane;
        std::array<int, 4> window = { 0, 0, size_, size_ };
        const std::map<std::pair<int, int>, std::array<int, 4>>::const_iterator windowed = request.windows.find(std::make_pair(plan.rect.tile, plan.rect.plane));
        if (windowed != request.windows.end()) {
            window = { std::max(0, windowed->second[0]), std::max(0, windowed->second[1]), std::min(size_, windowed->second[2]),
                       std::min(size_, windowed->second[3]) };
        }
        plan.rect.painted = { std::max(window[0], keys[first].px * kPageSize), std::max(window[1], keys[first].py * kPageSize),
                              std::min(window[2], (keys[last].px + 1) * kPageSize), std::min(window[3], (keys[first].py + 1) * kPageSize) };
        const std::array<int, 4>& painted = plan.rect.painted;
        if ((painted[0] >= painted[2]) || (painted[1] >= painted[3])) {
            first = last + 1;
            continue;
        }
        plan.rect.x = std::max(window[0], painted[0] - band);
        plan.rect.y = std::max(window[1], painted[1] - band);
        plan.rect.width = std::min(window[2], painted[2] + band) - plan.rect.x;
        plan.rect.height = std::min(window[3], painted[3] + band) - plan.rect.y;
        plan.rendered[0] = std::max(window[0], painted[0] - 2 * band);
        plan.rendered[1] = std::max(window[1], painted[1] - 2 * band);
        plan.rendered[2] = std::min(window[2], painted[2] + 2 * band) - plan.rendered[0];
        plan.rendered[3] = std::min(window[3], painted[3] + 2 * band) - plan.rendered[1];
        plan.firstPage[0] = plan.rendered[0] / kPageSize;
        plan.firstPage[1] = plan.rendered[1] / kPageSize;
        plan.pagesWide = (plan.rendered[0] + plan.rendered[2] - 1) / kPageSize - plan.firstPage[0] + 1;
        plan.pagesHigh = (plan.rendered[1] + plan.rendered[3] - 1) / kPageSize - plan.firstPage[1] + 1;
        planned.push_back(plan);
        first = last + 1;
    }
    if (planned.empty()) {
        composedBytes_ = 0;
        forget();

        return {};
    }

    // The pages around the stroke are read before any slot is taken, so that a stopped read leaves
    // the painter as it was.
    std::set<PageKey> unique;
    std::set<PageKey> fetched;
    for (const Planned& plan : planned) {
        for (int py = plan.firstPage[1]; py < plan.firstPage[1] + plan.pagesHigh; ++py) {
            for (int px = plan.firstPage[0]; px < plan.firstPage[0] + plan.pagesWide; ++px) {
                const PageKey key { plan.rect.tile, plan.rect.plane, px, py };
                if (!paintSlots_.count(key) && !belowSlots_.count(key)) {
                    (fromResident(key) ? fetched : unique).insert(key);
                }
            }
        }
    }
    Upload upload;
    GpuStatus s;
    if (!unique.empty()) {
        if (!request.below) {
            return failure(VK_ERROR_INITIALIZATION_FAILED, "a page around the stroke has no reader");
        }
        std::vector<PageKey> missing(unique.begin(), unique.end());
        std::sort(missing.begin(), missing.end(), rowMajor);
        const VkDeviceSize at = upload.reserve(missing.size() * std::size_t(kPageBytes));
        std::string error;
        if (!request.below(missing, reinterpret_cast<float*>(upload.bytes.data() + at), &error)) {
            GpuStatus stopped = failure(VK_INCOMPLETE, error.empty() ? std::string("the page reads were stopped") : error);
            stopped.aborted = error.empty();

            return stopped;
        }
        counters_.belowPagesRead += missing.size();
        s = growAtlases({ { &below_, kPageBytes } }, belowCapacity_, uint32_t(belowSlots_.size() + missing.size()));
        if (!s.ok()) {
            return s;
        }
        for (std::size_t i = 0; i < missing.size(); ++i) {
            const uint32_t slot = uint32_t(belowSlots_.size());
            belowSlots_[missing[i]] = slot;
            upload.copies.push_back(Upload::Copy { &below_, at + i * kPageBytes, VkDeviceSize(slot) * kPageBytes, kPageBytes });
        }
    }
    // After the host read, so that a stopped read leaves no slot taken.
    if (!fetched.empty()) {
        s = growAtlases({ { &below_, kPageBytes } }, belowCapacity_, uint32_t(belowSlots_.size() + fetched.size()));
        if (!s.ok()) {
            return s;
        }
        const std::vector<PageKey> keys(fetched.begin(), fetched.end());
        std::vector<uint32_t> slots;
        for (const PageKey& key : keys) {
            const uint32_t slot = uint32_t(belowSlots_.size());
            belowSlots_[key] = slot;
            slots.push_back(slot);
        }
        addFetches(upload, keys, slots, &below_, &below_);
    }

    struct Batch {
        std::size_t first = 0;
        std::size_t count = 0;
        uint32_t scratchThreads = 0;
        uint32_t packThreads = 0;
    };
    std::vector<Batch> batches;
    std::vector<int32_t> rectInts;
    std::vector<int32_t> table;
    rectInts.reserve(planned.size() * kComposeRectInts);
    VkDeviceSize outTexels = 0;
    VkDeviceSize scratchTexels = 0;
    VkDeviceSize batchTexels = 0;
    for (std::size_t i = 0; i < planned.size(); ++i) {
        Planned& plan = planned[i];
        const VkDeviceSize texels = VkDeviceSize(plan.rendered[2]) * VkDeviceSize(plan.rendered[3]);
        const VkDeviceSize written = VkDeviceSize(plan.rect.width) * VkDeviceSize(plan.rect.height);
        if (batches.empty() || (batches.back().count >= kComposeBatchRects)
            || ((batchTexels + texels) * kComposeScratchTexelBytes > kComposeBatchBytes)) {
            batches.push_back(Batch { i, 0, 0, 0 });
            batchTexels = 0;
        }
        Batch& batch = batches.back();
        plan.rect.offset = outTexels * kComposeTexelBytes;
        const int32_t values[kComposeRectInts] = { plan.rendered[0],
                                                   plan.rendered[1],
                                                   plan.rendered[2],
                                                   plan.rendered[3],
                                                   plan.rect.x,
                                                   plan.rect.y,
                                                   plan.rect.width,
                                                   plan.rect.height,
                                                   int32_t(batchTexels),
                                                   int32_t(outTexels),
                                                   int32_t(table.size()),
                                                   plan.firstPage[0],
                                                   plan.firstPage[1],
                                                   plan.pagesWide,
                                                   0,
                                                   0 };
        rectInts.insert(rectInts.end(), values, values + kComposeRectInts);
        for (int py = plan.firstPage[1]; py < plan.firstPage[1] + plan.pagesHigh; ++py) {
            for (int px = plan.firstPage[0]; px < plan.firstPage[0] + plan.pagesWide; ++px) {
                const PageKey key { plan.rect.tile, plan.rect.plane, px, py };
                const std::map<PageKey, uint32_t>::const_iterator painted = paintSlots_.find(key);
                const std::map<PageKey, uint32_t>::const_iterator below = belowSlots_.find(key);
                table.push_back((painted != paintSlots_.end()) ? int32_t(painted->second)
                                                               : ((below != belowSlots_.end()) ? -2 - int32_t(below->second) : -1));
            }
        }
        ++batch.count;
        batch.scratchThreads = std::max(batch.scratchThreads, uint32_t(texels));
        batch.packThreads = std::max(batch.packThreads, uint32_t(written));
        batchTexels += texels;
        scratchTexels = std::max(scratchTexels, batchTexels);
        outTexels += written;
    }
    // The kernel indexes the output and the scratch in 32 bits, and binds each buffer whole.
    const uint64_t range = device_.info().maxStorageBufferRange;
    if ((outTexels * kComposeTexelBytes > std::numeric_limits<uint32_t>::max())
        || ((range > 0) && (std::max(outTexels, scratchTexels) * kComposeTexelBytes > range))) {
        return failure(VK_ERROR_OUT_OF_DEVICE_MEMORY, "the composed texels would pass the device's storage buffer range");
    }

    s = ensureBuffer(composeRects_, rectInts.size() * sizeof(int32_t));
    if (s.ok()) {
        s = ensureBuffer(composePages_, table.size() * sizeof(int32_t));
    }
    if (s.ok()) {
        s = ensureScratch(composeScratch_, scratchTexels * kComposeTexelBytes);
    }
    if (s.ok()) {
        s = ensureScratch(composeDistance_, scratchTexels * sizeof(uint32_t));
    }
    if (s.ok()) {
        s = ensureBuffer(composeEmpty_, kMinBufferBytes);
    }
    if (s.ok()) {
        s = ensureComposed(outTexels * kComposeTexelBytes, request.external);
    }
    upload.copy(bytesOf(rectInts), composeRects_);
    upload.copy(bytesOf(table), composePages_);
    if (s.ok()) {
        s = finishFetches(upload);
    }
    if (s.ok()) {
        s = stage(upload, uploadStaging_);
    }
    if (!s.ok()) {
        belowSlots_.clear();

        return s;
    }

    const auto bound = [this](const GpuBuffer& buffer) { return buffer ? &buffer : &composeEmpty_; };
    const bool acquire = request.external && composedReleased_;
    const auto record = [&](GpuRecordContext& ctx) {
        for (VkSemaphore semaphore : request.waits) {
            ctx.waitExternalSemaphore(semaphore);
        }
        GpuStatus r = recordUpload(ctx, upload, uploadStaging_);
        if (r.ok() && acquire) {
            r = ctx.acquireFromExternal(composed_, 0, composed_.size());
        }
        for (std::size_t b = 0; (b < batches.size()) && r.ok(); ++b) {
            const Batch& batch = batches[b];
            const uint32_t lastStage = request.premultiplied ? 0u : uint32_t(kComposeFillBand);
            for (uint32_t stage = 0; (stage <= lastStage) && r.ok(); ++stage) {
                ctx.computeBarrier();
                const ComposePush push { uint32_t(batch.count), stage, request.premultiplied ? 1u : 0u, uint32_t(batch.first) };
                r = ctx.dispatch(GpuKernelId::paint_compose,
                                 { &composeRects_, &composePages_, bound(out_), bound(fill_), bound(filled_), bound(below_), &composeScratch_,
                                   &composeDistance_, &composed_ },
                                 push, { batch.scratchThreads, uint32_t(batch.count), 1u });
            }
            if (r.ok()) {
                ctx.computeBarrier();
                const ComposePush push { uint32_t(batch.count), kComposePackStage, request.premultiplied ? 1u : 0u, uint32_t(batch.first) };
                r = ctx.dispatch(GpuKernelId::paint_compose,
                                 { &composeRects_, &composePages_, bound(out_), bound(fill_), bound(filled_), bound(below_), &composeScratch_,
                                   &composeDistance_, &composed_ },
                                 push, { batch.packThreads, uint32_t(batch.count), 1u });
            }
        }
        if (r.ok() && request.external) {
            r = ctx.releaseToExternal(composed_, 0, composed_.size());
        }
        for (std::size_t i = 0; (i < request.signalSemaphores.size()) && r.ok(); ++i) {
            ctx.signalExternalSemaphore(request.signalSemaphores[i]);
        }
        return r;
    };
    s = run(record, request.wait);
    if (composeReached_ != composeSubmitted_) {
        composeFailed_ = request.failedLater;
    }
    if (!s.ok()) {
        belowSlots_.clear();
        // Whether the device handed the buffer over is not known, so another API must not keep it.
        composed_.reset();
        composedReleased_ = false;
        composedBytes_ = 0;
        composedGeneration_ = nextComposedGeneration();

        return s;
    }
    ++counters_.composes;
    composedReleased_ = request.external;
    composedBytes_ = outTexels * kComposeTexelBytes;
    rects.reserve(planned.size());
    for (const Planned& plan : planned) {
        rects.push_back(plan.rect);
    }
    forget();

    return s;
} // GpuTexelPaint::compose

GpuStatus
GpuTexelPaint::readComposed(std::vector<float>& texels)
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    if (composedBytes_ == 0) {
        texels.clear();

        return {};
    }
    GpuBuffer staging;
    GpuStatus s = GpuBuffer::createStaging(device_, composedBytes_, kGpuBufferDefaultUsage, staging);
    if (!s.ok()) {
        return s;
    }
    s = run([this, &staging](GpuRecordContext& ctx) {
        if (composedReleased_) {
            const VkBufferCopy region { 0, 0, composedBytes_ };
            return ctx.copyFromExternal(composed_, composed_.size(), staging, std::span<const VkBufferCopy>(&region, 1));
        }
        return ctx.copyBuffer(composed_, 0, staging, 0, composedBytes_);
    });
    if (s.ok()) {
        texels.resize(std::size_t(composedBytes_ / sizeof(float)));
        std::memcpy(texels.data(), staging.mapped(), std::size_t(composedBytes_));
    }

    return s;
}

void
GpuTexelPaint::dropPages()
{
    (void)submitLay();
    paintSlots_.clear();
    dirty_.clear();
    belowSlots_.clear();
    if (VkDeviceSize(belowCapacity_) * kPageBytes > kKeptAtlasBytes) {
        below_.reset();
        belowCapacity_ = 0;
    }
    if (uploadStaging_.size() > kKeptStagingBytes) {
        uploadStaging_.reset();
    }
    if (journalStaging_.size() > kKeptStagingBytes) {
        journalStaging_.reset();
    }
    if (layStaging_.size() > kKeptStagingBytes) {
        layStaging_.reset();
    }
    if (composeScratch_.size() + composeDistance_.size() > kKeptAtlasBytes) {
        composeScratch_.reset();
        composeDistance_.reset();
    }
    // An exported buffer may be read by a viewport's GL side outside this paint's lock: it goes with
    // the compose that replaces it, under the feed's lock on the node.
    if (!composedExternal_ && (composed_.size() > kKeptAtlasBytes)) {
        composed_.reset();
        composedReleased_ = false;
        composedBytes_ = 0;
        composedGeneration_ = nextComposedGeneration();
    }
    if (VkDeviceSize(paintCapacity_) * kPaintSlotBytes > kKeptAtlasBytes) {
        for (GpuBuffer* atlas : { &pre_, &out_, &fill_, &mask_, &laid_, &filled_, &carried_ }) {
            atlas->reset();
        }
        paintCapacity_ = 0;
    }
}

GpuStatus
GpuTexelPaint::carryPages()
{
    if (GpuStatus flushed = flush(); !flushed.ok()) {
        return flushed;
    }
    const uint32_t slots = uint32_t(paintSlots_.size());
    if (slots == 0) {
        return {};
    }
    const CarryPush push { slots, 0u, 0u, 0u };
    const GpuStatus s = run(
        [&](GpuRecordContext& ctx) {
            return ctx.dispatch(GpuKernelId::paint_carry, { &pre_, &out_, &fill_, &mask_, &laid_, &filled_, &carried_ }, push,
                                { uint32_t(kPageTexels), slots, 1u });
        },
        false);
    if (!s.ok()) {
        dropPages();
    }

    return s;
}

void
GpuTexelPaint::dropSurface()
{
    (void)submitLay();
    surfaceSlots_.clear();
    if (VkDeviceSize(surfaceCapacity_) * kSurfaceSlotBytes > kKeptAtlasBytes) {
        surfaceAtlas_.reset();
        surfaceCapacity_ = 0;
    }
}

} // namespace gpu
