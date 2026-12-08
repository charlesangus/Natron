#include "GpuTexelPaint.h"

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
    // A page read back: its rgba and touched as laid, as the gutter filled them, then which texels were laid and filled.
    constexpr VkDeviceSize kReadPageBytes = 2 * kPageBytes + 2 * kTexelWordBytes;
    constexpr int kDabFloats = 16;
    constexpr int kDabEntryInts = 6;
    constexpr int kGutterEntryInts = 20;
    // paint_dabs reads the first 28; paintview the ray and map size after them.
    constexpr int kCameraFloats = 43;
    constexpr VkDeviceSize kViewPixelBytes = 4 * sizeof(uint32_t);
    constexpr int kProbeWords = 16;
    // PaintMeshIndex's least occlusion bias, which keeps a surface from hiding itself.
    constexpr double kMinimumBias = 1e-5;

    struct DepthPush {
        float rows[16];
        float depthColumn[4];
    };
    static_assert(sizeof(DepthPush) == 80);

    struct ViewPush {
        float rows[16];
    };
    static_assert(sizeof(ViewPush) == 64);

    struct ProbePush {
        uint32_t count;
        int32_t size;
        float viewWidth;
        float viewHeight;
    };
    static_assert(sizeof(ProbePush) == 16);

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
        uint32_t mode;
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

    // The inverse of a 4x4 row-major matrix, false when it is singular.
    bool
    invert(const std::array<double, 16>& m,
           std::array<double, 16>& inverse)
    {
        double a[4][8];
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                a[r][c] = m[std::size_t(4 * r + c)];
                a[r][c + 4] = (r == c) ? 1. : 0.;
            }
        }
        for (int c = 0; c < 4; ++c) {
            int pivot = c;
            for (int r = c + 1; r < 4; ++r) {
                if (std::abs(a[r][c]) > std::abs(a[pivot][c])) {
                    pivot = r;
                }
            }
            if (!(std::abs(a[pivot][c]) > 0.)) {
                return false;
            }
            for (int k = 0; k < 8; ++k) {
                std::swap(a[c][k], a[pivot][k]);
            }
            const double scale = 1. / a[c][c];
            for (int k = 0; k < 8; ++k) {
                a[c][k] *= scale;
            }
            for (int r = 0; r < 4; ++r) {
                const double f = a[r][c];
                for (int k = 0; (r != c) && (k < 8); ++k) {
                    a[r][k] -= f * a[c][k];
                }
            }
        }
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                inverse[std::size_t(4 * r + c)] = a[r][c + 4];
            }
        }

        return true;
    }

    // The world point on the near plane at (u, v) of the view, (0, 0) at its bottom-left, for row
    // vectors against the inverse of viewProjection.
    std::array<double, 3>
    nearPoint(const std::array<double, 16>& inverse,
              double u,
              double v)
    {
        const double ndc[4] = { 2. * u - 1., 2. * v - 1., -1., 1. };
        double p[4] = {};
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                p[c] += ndc[r] * inverse[std::size_t(4 * r + c)];
            }
        }

        return { p[0] / p[3], p[1] / p[3], p[2] / p[3] };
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
    // pre_, out_ and fill_, then mask_, laid_ and filled_.
    constexpr VkDeviceSize kPaintSlotBytes = 3 * kPageBytes + 3 * kTexelWordBytes;
    // A page's base: the rgba that leads its kPageFloats.
    constexpr VkDeviceSize kBaseSlotBytes = 4 * kTexelWordBytes;

    std::atomic<uint64_t> gBudgetForTests { 0 };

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

GpuTexelPaint::~GpuTexelPaint() = default;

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
    return uint64_t(paintCapacity_) * kPaintSlotBytes + uint64_t(baseCapacity_) * kBaseSlotBytes + uint64_t(surfaceCapacity_) * kSurfaceSlotBytes
        + viewMapBytes();
}

uint64_t
GpuTexelPaint::viewMapBytes() const
{
    return (viewColour_ ? uint64_t(viewColour_->packedBytes()) : 0u) + uint64_t(viewMap_.size());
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
GpuTexelPaint::run(const std::function<GpuStatus(GpuRecordContext&)>& record)
{
    std::unique_ptr<GpuRecordContext> ctx;
    GpuStatus s = GpuRecordContext::createRaster(registry_, ctx, nullptr, pipelines_);
    if (!s.ok()) {
        return s;
    }
    if (stop_) {
        ctx->setAbortCheck(stop_);
    }
    s = record(*ctx);
    if (s.ok()) {
        const std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
        s = ctx->submitAndWait(30'000'000'000ull, stop_);
        ++counters_.submits;
        counters_.submitWaitNs += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
    }
    if (!s.ok()) {
        uploadStaging_.reset();
        readStaging_.reset();
    }

    return s;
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
GpuTexelPaint::stage(const Upload& upload)
{
    if (upload.bytes.empty()) {
        return {};
    }
    if (uploadStaging_.size() < upload.bytes.size()) {
        uploadStaging_.reset();
        const GpuStatus s = GpuBuffer::createStaging(device_, stagingSize(upload.bytes.size()), kGpuBufferDefaultUsage, uploadStaging_);
        if (!s.ok()) {
            return s;
        }
    }
    std::memcpy(uploadStaging_.mapped(), upload.bytes.data(), upload.bytes.size());

    return {};
}

GpuStatus
GpuTexelPaint::recordUpload(GpuRecordContext& ctx,
                            const Upload& upload)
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
        s = ctx.copyBuffer(uploadStaging_, *order[i], regions[order[i]]);
    }

    return s;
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
    std::vector<float> points;
    std::vector<uint32_t> depthTriangles;
    std::vector<float> st;
    std::vector<uint32_t> flags;
    std::vector<float> triangles;
    std::vector<uint32_t> owners;
    meshFirst_.clear();
    drawnTargets_.clear();
    // firstTarget is the mesh's first triangle among the targets', -1 for an occluder.
    const auto addDepth = [this, &points, &depthTriangles, &owners](const Mesh& mesh, int64_t firstTarget) {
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
            if (inRange) {
                const bool hasSt = (firstTarget >= 0) && (t < mesh.hasSt.size()) && mesh.hasSt[t] && (6 * t + 6 <= mesh.st.size());
                const int64_t target = (firstTarget >= 0) ? firstTarget + int64_t(t) : -1;
                drawnTargets_.push_back(int32_t(target));
                owners.push_back(hasSt ? uint32_t(target + 1) : 0u);
            }
        }
    };
    for (const Mesh& mesh : targets) {
        meshFirst_.push_back(uint32_t(flags.size()));
        addDepth(mesh, int64_t(flags.size()));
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
        addDepth(mesh, -1);
    }

    meshesSet_ = false;
    depthCurrent_ = false;
    viewCurrent_ = false;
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
    if (s.ok()) {
        s = ensureBuffer(viewOwners_, owners.size() * sizeof(uint32_t));
    }
    Upload upload;
    upload.copy(bytesOf(points), depthPoints_);
    upload.copy(bytesOf(depthTriangles), depthTriangles_);
    upload.copy(bytesOf(st), targetSt_);
    upload.copy(bytesOf(flags), targetFlags_);
    upload.copy(bytesOf(triangles), targetTriangles_);
    upload.copy(bytesOf(owners), viewOwners_);
    if (s.ok()) {
        s = stage(upload);
    }
    if (s.ok() && !upload.copies.empty()) {
        s = run([this, &upload](GpuRecordContext& ctx) { return recordUpload(ctx, upload); });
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
    std::array<double, 16> inverse {};
    if (!invert(camera.viewProjection, inverse)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the camera's projection is singular");
    }
    // The ray's parts are taken apart in double, so that the device adds small vectors rather than
    // subtracting near points far from the origin.
    const std::array<double, 3> corner = nearPoint(inverse, 0., 0.);
    const std::array<double, 3> right = nearPoint(inverse, 1., 0.);
    const std::array<double, 3> top = nearPoint(inverse, 0., 1.);
    for (int i = 0; i < 3; ++i) {
        values.push_back(float(camera.perspective ? camera.eye[std::size_t(i)] : corner[std::size_t(i)]));
    }
    for (int i = 0; i < 3; ++i) {
        values.push_back(float(camera.perspective ? corner[std::size_t(i)] - camera.eye[std::size_t(i)] : -camera.towardCamera[std::size_t(i)]));
    }
    for (int i = 0; i < 3; ++i) {
        values.push_back(float(right[std::size_t(i)] - corner[std::size_t(i)]));
    }
    for (int i = 0; i < 3; ++i) {
        values.push_back(float(top[std::size_t(i)] - corner[std::size_t(i)]));
    }
    values.push_back(camera.perspective ? 1.f : 0.f);
    values.push_back(float(camera.mapWidth));
    values.push_back(float(camera.mapHeight));
    if (!cameraSet_ || (camera.mapWidth != camera_.mapWidth) || (camera.mapHeight != camera_.mapHeight)) {
        depthColour_.reset();
        depthAttachment_.reset();
        viewColour_.reset();
        viewMap_.reset();
    }
    cameraSet_ = false;
    depthCurrent_ = false;
    viewCurrent_ = false;
    GpuStatus s = ensureBuffer(cameraBuffer_, values.size() * sizeof(float));
    Upload upload;
    upload.copy(bytesOf(values), cameraBuffer_);
    if (s.ok()) {
        s = stage(upload);
    }
    if (s.ok()) {
        s = run([this, &upload](GpuRecordContext& ctx) { return recordUpload(ctx, upload); });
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
GpuTexelPaint::recordViewMap(GpuRecordContext& ctx)
{
    GpuStatus s;
    if (!viewColour_) {
        const uint64_t bytes = 2 * uint64_t(camera_.mapWidth) * camera_.mapHeight * kViewPixelBytes;
        s = withinBudget(bytes);
        if (s.ok()) {
            s = GpuTexture::createAttachment(device_, camera_.mapWidth, camera_.mapHeight, VK_FORMAT_R32G32B32A32_UINT, viewColour_);
        }
    }
    if (s.ok() && !depthAttachment_) {
        s = GpuTexture::createDepthAttachment(device_, camera_.mapWidth, camera_.mapHeight, depthAttachment_);
    }
    if (s.ok()) {
        s = ensureBuffer(viewMap_, viewColour_->packedBytes());
    }
    if (!s.ok()) {
        return s;
    }
    ViewPush push {};
    for (int i = 0; i < 16; ++i) {
        push.rows[i] = float(camera_.viewProjection[std::size_t(i)]);
    }
    s = ctx.beginRasterUint(*viewColour_, { 0u, 0u, 0u, 0u }, depthAttachment_.get(), 1.f);
    if (s.ok() && (depthTriangleCount_ > 0)) {
        s = ctx.draw(GpuRasterId::paint_view, GpuRasterBlend::Replace, { &depthPoints_, &depthTriangles_ }, bytesOf(push),
                     3 * depthTriangleCount_);
    }
    if (s.ok()) {
        s = ctx.endRaster();
    }
    if (s.ok()) {
        s = ctx.copyToImage(viewMap_);
    }

    return s;
}

GpuStatus
GpuTexelPaint::buildViewMap()
{
    if (!meshesSet_ || !cameraSet_) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the view map needs meshes and a camera");
    }
    if (viewCurrent_ && depthCurrent_) {
        return {};
    }
    const bool drawDepth = !depthCurrent_;
    const GpuStatus s = run([this, drawDepth](GpuRecordContext& ctx) {
        GpuStatus r = drawDepth ? recordDepthMap(ctx) : GpuStatus();
        if (r.ok()) {
            r = recordViewMap(ctx);
        }
        return r;
    });
    viewCurrent_ = s.ok();
    if (drawDepth) {
        depthCurrent_ = s.ok();
    }
    if (s.ok()) {
        counters_.depthMaps += drawDepth ? 1 : 0;
        ++counters_.viewMaps;
    }

    return s;
}

GpuStatus
GpuTexelPaint::readViewMap(std::vector<ViewPixel>& pixels)
{
    GpuStatus s = buildViewMap();
    const std::size_t count = std::size_t(camera_.mapWidth) * camera_.mapHeight;
    const VkDeviceSize bytes = VkDeviceSize(count) * kViewPixelBytes;
    GpuBuffer staging;
    if (s.ok()) {
        s = GpuBuffer::createStaging(device_, bytes, kGpuBufferDefaultUsage, staging);
    }
    if (s.ok()) {
        s = run([&](GpuRecordContext& ctx) { return ctx.copyBuffer(viewMap_, 0, staging, 0, bytes); });
    }
    if (!s.ok()) {
        return s;
    }
    const uint32_t* words = static_cast<const uint32_t*>(staging.mapped());
    pixels.assign(count, ViewPixel());
    for (std::size_t i = 0; i < count; ++i) {
        const uint32_t entry = words[4 * i];
        if ((entry == 0u) || (entry > drawnTargets_.size())) {
            continue;
        }
        const int32_t target = drawnTargets_[entry - 1u];
        if (target < 0) {
            pixels[i].occluder = true;
        } else {
            const std::size_t mesh = std::size_t(std::upper_bound(meshFirst_.begin(), meshFirst_.end(), uint32_t(target)) - meshFirst_.begin()) - 1;
            pixels[i].mesh = int(mesh);
            pixels[i].triangle = int(uint32_t(target) - meshFirst_[mesh]);
        }
        std::memcpy(pixels[i].weights.data(), words + 4 * i + 1, 3 * sizeof(float));
    }

    return s;
}

GpuStatus
GpuTexelPaint::probeView(std::span<const std::array<double, 2>> points,
                         std::vector<ViewHit>& hits)
{
    hits.assign(points.size(), ViewHit());
    GpuStatus s = buildViewMap();
    if (!s.ok() || points.empty()) {
        return s;
    }
    std::vector<float> at;
    at.reserve(2 * points.size());
    for (const std::array<double, 2>& point : points) {
        at.push_back(float(point[0]));
        at.push_back(float(point[1]));
    }
    const VkDeviceSize outBytes = VkDeviceSize(points.size()) * kProbeWords * sizeof(uint32_t);
    GpuBuffer in;
    GpuBuffer out;
    GpuBuffer staging;
    s = GpuBuffer::createDeviceLocal(device_, at.size() * sizeof(float), kGpuBufferDefaultUsage, in);
    if (s.ok()) {
        s = GpuBuffer::createDeviceLocal(device_, outBytes, kGpuBufferDefaultUsage, out);
    }
    if (s.ok()) {
        s = GpuBuffer::createStaging(device_, outBytes, kGpuBufferDefaultUsage, staging);
    }
    Upload upload;
    upload.copy(bytesOf(at), in);
    if (s.ok()) {
        s = stage(upload);
    }
    const ProbePush push { uint32_t(points.size()), int32_t(size_), float(camera_.viewWidth), float(camera_.viewHeight) };
    if (s.ok()) {
        s = run([&](GpuRecordContext& ctx) {
            GpuStatus r = recordUpload(ctx, upload);
            if (r.ok()) {
                r = ctx.dispatch(GpuKernelId::paint_view_probe,
                                 { &viewMap_, &cameraBuffer_, &depthPoints_, &depthTriangles_, &viewOwners_, &targetSt_, &in, &out }, push,
                                 { uint32_t(points.size()), 1u, 1u });
            }
            if (r.ok()) {
                r = ctx.copyBuffer(out, 0, staging, 0, outBytes);
            }
            return r;
        });
    }
    if (!s.ok()) {
        return s;
    }
    const uint32_t* words = static_cast<const uint32_t*>(staging.mapped());
    for (std::size_t i = 0; i < points.size(); ++i) {
        const uint32_t* w = words + i * kProbeWords;
        ViewHit& hit = hits[i];
        if (w[0] != 0u) {
            const uint32_t target = w[0] - 1u;
            const std::size_t mesh = std::size_t(std::upper_bound(meshFirst_.begin(), meshFirst_.end(), target) - meshFirst_.begin()) - 1;
            hit.mesh = int(mesh);
            hit.triangle = int(target - meshFirst_[mesh]);
        }
        std::memcpy(hit.weights.data(), w + 1, 3 * sizeof(float));
        std::memcpy(hit.position.data(), w + 4, 3 * sizeof(float));
        std::memcpy(hit.st.data(), w + 7, 2 * sizeof(float));
        hit.tile = int32_t(w[9]);
        hit.bilinearX = int32_t(w[10]);
        hit.bilinearY = int32_t(w[11]);
        std::memcpy(hit.bilinearWeights.data(), w + 12, 2 * sizeof(float));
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
        s = stage(upload);
    }
    if (s.ok() && !chunks.empty()) {
        s = run([&](GpuRecordContext& ctx) {
            GpuStatus r = recordUpload(ctx, upload);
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
    const GpuStatus s = growAtlases({ { &pre_, kPageBytes }, { &out_, kPageBytes }, { &fill_, kPageBytes }, { &mask_, kTexelWordBytes }, { &laid_, kTexelWordBytes }, { &filled_, kTexelWordBytes } },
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
                             VkDeviceSize at)
{
    if (keys.empty()) {
        return;
    }
    const VkDeviceSize zeros = upload.reserve(std::size_t(kTexelWordBytes));
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const VkDeviceSize slot = paintSlots_.find(keys[i])->second;
        const VkDeviceSize from = at + i * kPageBytes;
        upload.copies.push_back(Upload::Copy { &pre_, from, slot * kPageBytes, kPageBytes });
        upload.copies.push_back(Upload::Copy { &out_, from, slot * kPageBytes, kPageBytes });
        for (const GpuBuffer* words : { &mask_, &laid_, &filled_ }) {
            upload.copies.push_back(Upload::Copy { words, zeros, slot * kTexelWordBytes, kTexelWordBytes });
        }
    }
    counters_.pagesUploaded += keys.size();
}

GpuStatus
GpuTexelPaint::uploadPages(std::span<const PageKey> keys,
                           std::span<const float> data)
{
    if (data.size() != keys.size() * std::size_t(kPageFloats)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the page data does not match the pages");
    }
    GpuStatus s = assignPaintSlots(keys);
    if (!s.ok() || keys.empty()) {
        return s;
    }
    Upload upload;
    addPageCopies(upload, keys, upload.add(std::as_bytes(data)));
    s = stage(upload);
    if (s.ok()) {
        s = run([this, &upload](GpuRecordContext& ctx) { return recordUpload(ctx, upload); });
    }
    if (!s.ok()) {
        dropPages();
    }

    return s;
}

GpuStatus
GpuTexelPaint::planPages(std::span<const PageKey> keys,
                         const ReadPages& readPages,
                         Upload& upload)
{
    std::set<PageKey> unique;
    for (const PageKey& key : keys) {
        if (!paintSlots_.count(key)) {
            unique.insert(key);
        }
    }
    if (unique.empty()) {
        return {};
    }
    if (!readPages) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "a page the stroke reaches was not uploaded");
    }
    std::vector<PageKey> missing(unique.begin(), unique.end());
    std::sort(missing.begin(), missing.end(), rowMajor);
    const VkDeviceSize at = upload.reserve(missing.size() * std::size_t(kPageBytes));
    std::string error;
    if (!readPages(missing, reinterpret_cast<float*>(upload.bytes.data() + at), &error)) {
        GpuStatus stopped = failure(VK_INCOMPLETE, error.empty() ? std::string("the page reads were stopped") : error);
        stopped.aborted = error.empty();

        return stopped;
    }
    counters_.pagesRead += missing.size();
    const GpuStatus s = assignPaintSlots(missing);
    if (s.ok()) {
        addPageCopies(upload, missing, at);
    }

    return s;
}

GpuStatus
GpuTexelPaint::planBase(std::span<const PageKey> keys,
                        const ReadPages& readBase,
                        Upload& upload,
                        std::vector<PageKey>& read,
                        VkDeviceSize& at)
{
    read.clear();
    for (const PageKey& key : keys) {
        if (!basePages_.count(key)) {
            read.push_back(key);
        }
    }
    if (read.empty()) {
        return {};
    }
    if (!readBase) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the brush reads the base but has no way to read it");
    }
    std::sort(read.begin(), read.end(), rowMajor);
    at = upload.reserve(read.size() * std::size_t(kPageBytes));
    std::string error;
    if (!readBase(read, reinterpret_cast<float*>(upload.bytes.data() + at), &error)) {
        GpuStatus stopped = failure(VK_INCOMPLETE, error.empty() ? std::string("the base reads were stopped") : error);
        stopped.aborted = error.empty();

        return stopped;
    }
    counters_.pagesRead += read.size();

    return {};
}

GpuStatus
GpuTexelPaint::finishBase(Upload& upload,
                          std::span<const PageKey> read,
                          VkDeviceSize at)
{
    if (read.empty()) {
        return {};
    }
    const GpuStatus s = growAtlases({ { &base_, kBaseSlotBytes } }, baseCapacity_, uint32_t(paintSlots_.size()));
    if (!s.ok()) {
        return s;
    }
    for (std::size_t i = 0; i < read.size(); ++i) {
        const VkDeviceSize slot = paintSlots_.find(read[i])->second;
        upload.copies.push_back(Upload::Copy { &base_, at + i * kPageBytes, slot * kBaseSlotBytes, kBaseSlotBytes });
        basePages_.insert(read[i]);
    }
    counters_.pagesUploaded += read.size();

    return s;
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
                       const ReadBack* readBack)
{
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

    const bool readsBase = (brush.mode == Mode::eraser) || (brush.mode == Mode::reveal);

    // Pages are read before any slot is taken, so that a stopped read leaves the painter as it was.
    Upload upload;
    std::vector<PageKey> baseRead;
    VkDeviceSize baseAt = 0;
    GpuStatus s = readsBase ? planBase(candidates, brush.readBase, upload, baseRead, baseAt) : GpuStatus();
    if (!s.ok()) {
        return s;
    }
    s = planPages(paintKeys, readPages, upload);
    if (!s.ok()) {
        return s;
    }
    std::vector<SurfaceChunk> chunks;
    std::vector<int32_t> storeEntries;
    s = finishBase(upload, baseRead, baseAt);
    if (s.ok()) {
        s = planSurface(surfaceKeys, chunks, storeEntries);
    }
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
    if (s.ok()) {
        s = stage(upload);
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
                            uint32_t(brush.mode),
                            0u,
                            0u };
    const GutterPush gutterPush { uint32_t(targets.size()), int32_t(size_), 0u, 0u };
    const bool drawDepth = !depthCurrent_;

    s = run([&](GpuRecordContext& ctx) {
        GpuStatus r = recordUpload(ctx, upload);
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
                               &stops_, &pre_, &out_, &mask_, &laid_, &dabBins_, readsBase ? &base_ : &pre_ },
                             dabPush, { uint32_t(kPageTexels), uint32_t(candidates.size()), 1u });
        }
        if (r.ok() && !targets.empty()) {
            ctx.computeBarrier();
            r = ctx.dispatch(GpuKernelId::paint_gutter, { &gutterEntries_, &surfaceAtlas_, &out_, &laid_, &fill_, &filled_ },
                             gutterPush, { uint32_t(kPageTexels), uint32_t(targets.size()), 1u });
        }
        if (r.ok() && readBack) {
            r = recordRead(ctx, read, 0);
        }
        return r;
    });
    if (!s.ok()) {
        depthCurrent_ = false;
        viewCurrent_ = false;
        dropSurface();
        dropPages();

        return s;
    }
    if (drawDepth) {
        depthCurrent_ = true;
        ++counters_.depthMaps;
    }
    if (readBack) {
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
    std::vector<VkBufferCopy> outCopies;
    std::vector<VkBufferCopy> fillCopies;
    std::vector<VkBufferCopy> laidCopies;
    std::vector<VkBufferCopy> filledCopies;
    for (std::size_t i = first; i < end; ++i) {
        const VkDeviceSize at = (i - first) * kReadPageBytes;
        const VkDeviceSize slot = read.slotIndices[i];
        outCopies.push_back(VkBufferCopy { slot * kPageBytes, at, kPageBytes });
        fillCopies.push_back(VkBufferCopy { slot * kPageBytes, at + kPageBytes, kPageBytes });
        laidCopies.push_back(VkBufferCopy { slot * kTexelWordBytes, at + 2 * kPageBytes, kTexelWordBytes });
        filledCopies.push_back(VkBufferCopy { slot * kTexelWordBytes, at + 2 * kPageBytes + kTexelWordBytes, kTexelWordBytes });
    }
    GpuStatus s = ctx.copyBuffer(out_, readStaging_, outCopies);
    if (s.ok()) {
        s = ctx.copyBuffer(fill_, readStaging_, fillCopies);
    }
    if (s.ok()) {
        s = ctx.copyBuffer(laid_, readStaging_, laidCopies);
    }
    if (s.ok()) {
        s = ctx.copyBuffer(filled_, readStaging_, filledCopies);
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
        const std::byte* at = base + (h - first) * kReadPageBytes;
        const float* outValues = reinterpret_cast<const float*>(at);
        const float* fillValues = reinterpret_cast<const float*>(at + kPageBytes);
        const uint32_t* laidWords = reinterpret_cast<const uint32_t*>(at + 2 * kPageBytes);
        const uint32_t* filledWords = reinterpret_cast<const uint32_t*>(at + 2 * kPageBytes + kTexelWordBytes);
        float* page = data.data() + i * std::size_t(kPageFloats);
        for (int t = 0; t < kPageTexels; ++t) {
            const float* from = filledWords[t] ? fillValues : outValues;
            for (int c = 0; c < 4; ++c) {
                page[4 * t + c] = roundToHalf(from[4 * t + c]);
            }
            page[4 * kPageTexels + t] = roundToHalf(from[4 * kPageTexels + t]);
            if (laidWords[t] || filledWords[t]) {
                laid[i] = 1;
            }
        }
    }
    counters_.pagesReadBack += end - first;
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

void
GpuTexelPaint::dropPages()
{
    paintSlots_.clear();
    basePages_.clear();
    if (uploadStaging_.size() > kKeptStagingBytes) {
        uploadStaging_.reset();
    }
    if (VkDeviceSize(paintCapacity_) * kPaintSlotBytes > kKeptAtlasBytes) {
        for (GpuBuffer* atlas : { &pre_, &out_, &fill_, &mask_, &laid_, &filled_ }) {
            atlas->reset();
        }
        paintCapacity_ = 0;
    }
    if (VkDeviceSize(baseCapacity_) * kBaseSlotBytes > kKeptAtlasBytes) {
        base_.reset();
        baseCapacity_ = 0;
    }
}

void
GpuTexelPaint::dropSurface()
{
    surfaceSlots_.clear();
    if (VkDeviceSize(surfaceCapacity_) * kSurfaceSlotBytes > kKeptAtlasBytes) {
        surfaceAtlas_.reset();
        surfaceCapacity_ = 0;
    }
}

} // namespace gpu
