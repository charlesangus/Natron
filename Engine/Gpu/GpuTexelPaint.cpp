#include "GpuTexelPaint.h"

#include "GpuKernelRegistry.h"
#include "GpuRaster.h"
#include "GpuRecord.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>

namespace gpu {

namespace {

    // The widest region of a tile one surface pass draws, in pages; far below every device's attachment limit.
    constexpr int kSurfaceChunkPages = 16;
    constexpr VkDeviceSize kMinBufferBytes = 16;
    constexpr VkDeviceSize kPageBytes = VkDeviceSize(GpuTexelPaint::kPageFloats) * sizeof(float);
    constexpr VkDeviceSize kTexelWordBytes = VkDeviceSize(GpuTexelPaint::kPageTexels) * sizeof(uint32_t);
    constexpr VkDeviceSize kSurfaceSlotBytes = VkDeviceSize(GpuTexelPaint::kPageTexels) * 4 * sizeof(uint32_t);
    constexpr int kDabFloats = 16;
    constexpr int kGutterEntryInts = 20;
    constexpr int kCameraFloats = 28;
    // PaintMeshIndex's least occlusion bias, which keeps a surface from hiding itself.
    constexpr double kMinimumBias = 1e-5;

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
        uint32_t pageCount;
        uint32_t pad;
    };
    static_assert(sizeof(StorePush) == 16);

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

    struct Staged {
        GpuBuffer staging;
        const GpuBuffer* dst = nullptr;
        VkDeviceSize offset = 0;
        VkDeviceSize bytes = 0;
    };

    GpuStatus
    stage(GpuDevice& device,
          std::span<const std::byte> bytes,
          const GpuBuffer& dst,
          VkDeviceSize offset,
          std::vector<Staged>& staged)
    {
        GpuStatus s;
        if (bytes.empty()) {
            return s;
        }
        Staged entry;
        s = GpuBuffer::createStaging(device, bytes.size(), kGpuBufferDefaultUsage, entry.staging);
        if (!s.ok()) {
            return s;
        }
        std::memcpy(entry.staging.mapped(), bytes.data(), bytes.size());
        entry.dst = &dst;
        entry.offset = offset;
        entry.bytes = bytes.size();
        staged.push_back(std::move(entry));

        return s;
    }

    GpuStatus
    recordStaged(GpuRecordContext& ctx,
                 const std::vector<Staged>& staged)
    {
        GpuStatus s;
        for (const Staged& entry : staged) {
            if (s.ok()) {
                s = ctx.copyBuffer(entry.staging, 0, *entry.dst, entry.offset, entry.bytes);
            }
        }

        return s;
    }

} // namespace

bool
GpuTexelPaint::supported(const GpuDevice& device)
{
    return device.info().rasterFloatBlend && device.info().rasterVisibility;
}

GpuTexelPaint::GpuTexelPaint(GpuKernelRegistry& registry)
    : registry_(registry)
    , device_(registry.device())
{
}

GpuTexelPaint::~GpuTexelPaint() = default;

void
GpuTexelPaint::setStop(std::function<bool()> stop)
{
    stop_ = std::move(stop);
}

int
GpuTexelPaint::pagesPerSide() const
{
    return (size_ + kPageSize - 1) / kPageSize;
}

GpuStatus
GpuTexelPaint::run(bool raster,
                   const std::function<GpuStatus(GpuRecordContext&)>& record)
{
    std::unique_ptr<GpuRecordContext> ctx;
    GpuStatus s = raster ? GpuRecordContext::createRaster(registry_, ctx) : GpuRecordContext::create(registry_, ctx);
    if (!s.ok()) {
        return s;
    }
    if (stop_) {
        ctx->setAbortCheck(stop_);
    }
    s = record(*ctx);
    if (!s.ok()) {
        return s;
    }

    return ctx->submitAndWait(30'000'000'000ull, stop_);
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
GpuTexelPaint::upload(std::span<const std::byte> bytes,
                      GpuBuffer& dst)
{
    GpuStatus s = ensureBuffer(dst, bytes.size());
    std::vector<Staged> staged;
    if (s.ok()) {
        s = stage(device_, bytes, dst, 0, staged);
    }
    if (s.ok() && !staged.empty()) {
        s = run(false, [&staged](GpuRecordContext& ctx) { return recordStaged(ctx, staged); });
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
    const uint64_t range = device_.info().maxStorageBufferRange;
    for (const std::pair<GpuBuffer*, VkDeviceSize>& atlas : atlases) {
        if (range > 0) {
            slots = std::min<uint64_t>(slots, range / atlas.second);
        }
    }
    if (slots < needed) {
        return failure(VK_ERROR_OUT_OF_DEVICE_MEMORY, "the page atlas would pass the device's storage buffer range");
    }
    std::vector<GpuBuffer> grown(atlases.size());
    GpuStatus s;
    for (std::size_t i = 0; (i < atlases.size()) && s.ok(); ++i) {
        s = GpuBuffer::createDeviceLocal(device_, slots * atlases[i].second, kGpuBufferDefaultUsage, grown[i]);
    }
    if (s.ok() && (capacity > 0)) {
        s = run(false, [&](GpuRecordContext& ctx) {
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
    GpuStatus s = upload(bytesOf(points), depthPoints_);
    if (s.ok()) {
        s = upload(bytesOf(depthTriangles), depthTriangles_);
    }
    if (s.ok()) {
        s = upload(bytesOf(st), targetSt_);
    }
    if (s.ok()) {
        s = upload(bytesOf(flags), targetFlags_);
    }
    if (s.ok()) {
        s = upload(bytesOf(triangles), targetTriangles_);
    }
    if (!s.ok()) {
        return s;
    }
    depthTriangleCount_ = uint32_t(depthTriangles.size() / 3);
    targetTriangleCount_ = uint32_t(flags.size());
    meshesSet_ = true;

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
    if (!cameraSet_ || (camera.mapWidth != camera_.mapWidth) || (camera.mapHeight != camera_.mapHeight)) {
        depthColour_.reset();
        depthAttachment_.reset();
    }
    cameraSet_ = false;
    depthCurrent_ = false;
    const GpuStatus s = upload(bytesOf(values), cameraBuffer_);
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
GpuTexelPaint::buildDepthMap()
{
    if (!meshesSet_ || !cameraSet_) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the depth map needs meshes and a camera");
    }
    if (depthCurrent_) {
        return {};
    }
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
    s = run(true, [&](GpuRecordContext& ctx) {
        GpuStatus r = ctx.beginRaster(*depthColour_, { infinity, infinity, infinity, infinity }, depthAttachment_.get(), 1.f);
        if (r.ok() && (depthTriangleCount_ > 0)) {
            r = ctx.draw(GpuRasterId::paint_depth, GpuRasterBlend::Replace, { &depthPoints_, &depthTriangles_ }, bytesOf(push),
                         3 * depthTriangleCount_);
        }
        if (r.ok()) {
            r = ctx.endRaster();
        }
        if (r.ok()) {
            r = ctx.copyToImage(depthMap_);
        }
        return r;
    });
    depthCurrent_ = s.ok();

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
        s = run(false, [&](GpuRecordContext& ctx) { return ctx.copyBuffer(depthMap_, 0, staging, 0, bytes); });
    }
    if (s.ok()) {
        depth.resize(std::size_t(camera_.mapWidth) * camera_.mapHeight);
        std::memcpy(depth.data(), staging.mapped(), bytes);
    }

    return s;
}

GpuStatus
GpuTexelPaint::drawSurfaceChunk(int tile,
                                int x1,
                                int y1,
                                int width,
                                int height,
                                const std::vector<std::pair<SurfaceKey, uint32_t>>& pages)
{
    GpuStatus s;
    if (!regionAttachment_ || (regionWidth_ != width) || (regionHeight_ != height)) {
        regionAttachment_.reset();
        s = GpuTexture::createAttachment(device_, uint32_t(width), uint32_t(height), VK_FORMAT_R32G32B32A32_UINT, regionAttachment_);
        regionWidth_ = s.ok() ? width : 0;
        regionHeight_ = s.ok() ? height : 0;
    }
    if (s.ok()) {
        s = ensureBuffer(region_, regionAttachment_->packedBytes());
    }
    std::vector<int32_t> entries;
    for (const std::pair<SurfaceKey, uint32_t>& page : pages) {
        entries.push_back(int32_t(page.second));
        entries.push_back(page.first.px * kPageSize - x1);
        entries.push_back(page.first.py * kPageSize - y1);
    }
    if (s.ok()) {
        s = ensureBuffer(storeEntries_, entries.size() * sizeof(int32_t));
    }
    if (!s.ok()) {
        return s;
    }
    const SurfacePush push { (tile - 1001) % 10, (tile - 1001) / 10, size_, x1, y1, width, height, 0 };
    const StorePush store { width, height, uint32_t(pages.size()), 0 };

    return run(true, [&](GpuRecordContext& ctx) {
        GpuStatus r = ctx.beginRasterUint(*regionAttachment_, { 0u, 0u, 0u, 0u });
        if (r.ok() && (targetTriangleCount_ > 0)) {
            r = ctx.draw(GpuRasterId::paint_surface, GpuRasterBlend::Replace, { &targetSt_, &targetFlags_ }, bytesOf(push),
                         3 * targetTriangleCount_);
        }
        if (r.ok()) {
            r = ctx.endRaster();
        }
        if (r.ok()) {
            r = ctx.copyToImage(region_);
        }
        if (r.ok()) {
            r = ctx.updateBuffer(storeEntries_, 0, bytesOf(entries));
        }
        if (r.ok()) {
            r = ctx.dispatch(GpuKernelId::paint_surface_store, { &region_, &storeEntries_, &surfaceAtlas_ }, store,
                             { uint32_t(kPageTexels), uint32_t(pages.size()), 1u });
        }
        return r;
    });
}

GpuStatus
GpuTexelPaint::prepareSurface(std::span<const PageKey> pages)
{
    if (!meshesSet_ || (size_ <= 0)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the surface map needs meshes and a tile size");
    }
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
    for (std::map<int, std::set<SurfaceKey>>::const_iterator tile = missing.begin(); (tile != missing.end()) && s.ok(); ++tile) {
        int px0 = side;
        int py0 = side;
        int px1 = 0;
        int py1 = 0;
        for (const SurfaceKey& key : tile->second) {
            px0 = std::min(px0, key.px);
            py0 = std::min(py0, key.py);
            px1 = std::max(px1, key.px + 1);
            py1 = std::max(py1, key.py + 1);
        }
        for (int cy = py0; (cy < py1) && s.ok(); cy += kSurfaceChunkPages) {
            for (int cx = px0; (cx < px1) && s.ok(); cx += kSurfaceChunkPages) {
                std::vector<std::pair<SurfaceKey, uint32_t>> chunk;
                for (const SurfaceKey& key : tile->second) {
                    if ((key.px >= cx) && (key.px < cx + kSurfaceChunkPages) && (key.py >= cy) && (key.py < cy + kSurfaceChunkPages)) {
                        const uint32_t slot = uint32_t(surfaceSlots_.size());
                        surfaceSlots_[key] = slot;
                        chunk.push_back(std::make_pair(key, slot));
                    }
                }
                if (chunk.empty()) {
                    continue;
                }
                const int x1 = cx * kPageSize;
                const int y1 = cy * kPageSize;
                s = drawSurfaceChunk(tile->first, x1, y1, std::min(kSurfaceChunkPages * kPageSize, size_ - x1),
                                     std::min(kSurfaceChunkPages * kPageSize, size_ - y1), chunk);
            }
        }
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
        s = run(false, [&](GpuRecordContext& ctx) {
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
GpuTexelPaint::uploadPages(std::span<const PageKey> keys,
                           std::span<const float> data)
{
    if (data.size() != keys.size() * std::size_t(kPageFloats)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "the page data does not match the pages");
    }
    std::set<PageKey> fresh;
    for (const PageKey& key : keys) {
        if (!paintSlots_.count(key)) {
            fresh.insert(key);
        }
    }
    GpuStatus s = growAtlases({ { &pre_, kPageBytes }, { &out_, kPageBytes }, { &fill_, kPageBytes }, { &mask_, kTexelWordBytes }, { &laid_, kTexelWordBytes }, { &filled_, kTexelWordBytes } },
                              paintCapacity_, uint32_t(paintSlots_.size() + fresh.size()));
    if (!s.ok()) {
        return s;
    }
    for (const PageKey& key : fresh) {
        const uint32_t slot = uint32_t(paintSlots_.size());
        paintSlots_[key] = slot;
    }
    if (keys.empty()) {
        return s;
    }
    GpuBuffer staging;
    GpuBuffer zeros;
    s = GpuBuffer::createStaging(device_, keys.size() * kPageBytes, kGpuBufferDefaultUsage, staging);
    if (s.ok()) {
        s = GpuBuffer::createStaging(device_, kTexelWordBytes, kGpuBufferDefaultUsage, zeros);
    }
    if (!s.ok()) {
        return s;
    }
    std::memcpy(staging.mapped(), data.data(), keys.size() * kPageBytes);
    std::memset(zeros.mapped(), 0, kTexelWordBytes);
    s = run(false, [&](GpuRecordContext& ctx) {
        GpuStatus r;
        for (std::size_t i = 0; (i < keys.size()) && r.ok(); ++i) {
            const VkDeviceSize slot = paintSlots_.find(keys[i])->second;
            r = ctx.copyBuffer(staging, i * kPageBytes, pre_, slot * kPageBytes, kPageBytes);
            if (r.ok()) {
                r = ctx.copyBuffer(staging, i * kPageBytes, out_, slot * kPageBytes, kPageBytes);
            }
            for (const GpuBuffer* words : { &mask_, &laid_, &filled_ }) {
                if (r.ok()) {
                    r = ctx.copyBuffer(zeros, 0, *words, slot * kTexelWordBytes, kTexelWordBytes);
                }
            }
        }
        return r;
    });
    if (!s.ok()) {
        dropPages();
    }

    return s;
}

GpuStatus
GpuTexelPaint::ensurePages(std::span<const PageKey> keys,
                           const ReadPage& readPage)
{
    std::vector<PageKey> missing;
    for (const PageKey& key : keys) {
        if (!paintSlots_.count(key)) {
            missing.push_back(key);
        }
    }
    if (missing.empty()) {
        return {};
    }
    if (!readPage) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "a page the stroke reaches was not uploaded");
    }
    std::vector<float> data(missing.size() * std::size_t(kPageFloats));
    for (std::size_t i = 0; i < missing.size(); ++i) {
        std::string error;
        if (!readPage(missing[i], data.data() + i * std::size_t(kPageFloats), &error)) {
            return failure(VK_ERROR_INITIALIZATION_FAILED, error.empty() ? std::string("a page could not be read") : error);
        }
    }

    return uploadPages(missing, data);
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
                       const ReadPage& readPage)
{
    if (!meshesSet_ || !cameraSet_ || (size_ <= 0)) {
        return failure(VK_ERROR_INITIALIZATION_FAILED, "laying dabs needs meshes, a camera and a tile size");
    }
    const int side = pagesPerSide();
    std::set<PageKey> candidateSet;
    for (const PageKey& page : pages) {
        if ((page.tile >= 1001) && (page.px >= 0) && (page.py >= 0) && (page.px < side) && (page.py < side)) {
            candidateSet.insert(page);
        }
    }
    if (dabs.empty() || candidateSet.empty()) {
        return {};
    }
    const std::vector<PageKey> candidates(candidateSet.begin(), candidateSet.end());
    const std::vector<PageKey> targets = brush.gutter ? gutterTargets(candidates) : std::vector<PageKey>();
    std::vector<PageKey> surfaceKeys = brush.gutter ? gutterTargets(targets) : candidates;
    std::vector<PageKey> paintKeys = brush.gutter ? targets : candidates;

    GpuStatus s = buildDepthMap();
    if (s.ok()) {
        s = prepareSurface(surfaceKeys);
    }
    if (s.ok()) {
        s = ensurePages(paintKeys, readPage);
    }
    if (!s.ok()) {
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
    const auto surfaceSlot = [this](const PageKey& key) -> int32_t {
        const std::map<SurfaceKey, uint32_t>::const_iterator it = surfaceSlots_.find(SurfaceKey { key.tile, key.px, key.py });
        return (it != surfaceSlots_.end()) ? int32_t(it->second) : -1;
    };
    const auto paintSlot = [this](const PageKey& key) -> int32_t {
        const std::map<PageKey, uint32_t>::const_iterator it = paintSlots_.find(key);
        return (it != paintSlots_.end()) ? int32_t(it->second) : -1;
    };
    std::vector<int32_t> dabEntries;
    for (const PageKey& key : candidates) {
        dabEntries.push_back(paintSlot(key));
        dabEntries.push_back(surfaceSlot(key));
        dabEntries.push_back(key.px * kPageSize);
        dabEntries.push_back(key.py * kPageSize);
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
        s = ensureBuffer(gutterEntries_, gutterEntries.size() * sizeof(int32_t));
    }
    std::vector<Staged> staged;
    if (s.ok()) {
        s = stage(device_, bytesOf(dabValues), dabs_, 0, staged);
    }
    if (s.ok()) {
        s = stage(device_, bytesOf(stopValues), stops_, 0, staged);
    }
    if (s.ok()) {
        s = stage(device_, bytesOf(dabEntries), dabEntries_, 0, staged);
    }
    if (s.ok()) {
        s = stage(device_, bytesOf(gutterEntries), gutterEntries_, 0, staged);
    }
    if (!s.ok()) {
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

    return run(false, [&](GpuRecordContext& ctx) {
        GpuStatus r = recordStaged(ctx, staged);
        if (r.ok()) {
            r = ctx.dispatch(GpuKernelId::paint_dabs,
                             { &dabEntries_, &surfaceAtlas_, &targetTriangles_, &targetFlags_, &cameraBuffer_, &depthMap_, &dabs_,
                               &stops_, &pre_, &out_, &mask_, &laid_ },
                             dabPush, { uint32_t(kPageTexels), uint32_t(candidates.size()), 1u });
        }
        if (r.ok() && !targets.empty()) {
            ctx.computeBarrier();
            r = ctx.dispatch(GpuKernelId::paint_gutter, { &gutterEntries_, &surfaceAtlas_, &out_, &laid_, &fill_, &filled_ },
                             gutterPush, { uint32_t(kPageTexels), uint32_t(targets.size()), 1u });
        }
        return r;
    });
}

GpuStatus
GpuTexelPaint::readPages(std::span<const PageKey> keys,
                         std::vector<float>& data,
                         std::vector<uint8_t>& laid)
{
    // Indices into keys of the pages uploaded, and their slots.
    std::vector<std::size_t> held;
    std::vector<uint32_t> slots;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const std::map<PageKey, uint32_t>::const_iterator it = paintSlots_.find(keys[i]);
        if (it != paintSlots_.end()) {
            held.push_back(i);
            slots.push_back(it->second);
        }
    }
    data.assign(keys.size() * std::size_t(kPageFloats), 0.f);
    laid.assign(keys.size(), 0);
    if (slots.empty()) {
        return {};
    }
    const VkDeviceSize perPage = 2 * kPageBytes + 2 * kTexelWordBytes;
    GpuBuffer staging;
    GpuStatus s = GpuBuffer::createStaging(device_, slots.size() * perPage, kGpuBufferDefaultUsage, staging);
    if (s.ok()) {
        s = run(false, [&](GpuRecordContext& ctx) {
            GpuStatus r;
            for (std::size_t i = 0; (i < slots.size()) && r.ok(); ++i) {
                const VkDeviceSize at = i * perPage;
                r = ctx.copyBuffer(out_, slots[i] * kPageBytes, staging, at, kPageBytes);
                if (r.ok()) {
                    r = ctx.copyBuffer(fill_, slots[i] * kPageBytes, staging, at + kPageBytes, kPageBytes);
                }
                if (r.ok()) {
                    r = ctx.copyBuffer(laid_, slots[i] * kTexelWordBytes, staging, at + 2 * kPageBytes, kTexelWordBytes);
                }
                if (r.ok()) {
                    r = ctx.copyBuffer(filled_, slots[i] * kTexelWordBytes, staging, at + 2 * kPageBytes + kTexelWordBytes,
                                       kTexelWordBytes);
                }
            }
            return r;
        });
    }
    if (!s.ok()) {
        return s;
    }
    const std::byte* base = static_cast<const std::byte*>(staging.mapped());
    for (std::size_t h = 0; h < held.size(); ++h) {
        const std::size_t i = held[h];
        const float* outValues = reinterpret_cast<const float*>(base + h * perPage);
        const float* fillValues = reinterpret_cast<const float*>(base + h * perPage + kPageBytes);
        const uint32_t* laidWords = reinterpret_cast<const uint32_t*>(base + h * perPage + 2 * kPageBytes);
        const uint32_t* filledWords = reinterpret_cast<const uint32_t*>(base + h * perPage + 2 * kPageBytes + kTexelWordBytes);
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

    return s;
}

void
GpuTexelPaint::dropPages()
{
    paintSlots_.clear();
}

void
GpuTexelPaint::dropSurface()
{
    surfaceSlots_.clear();
}

} // namespace gpu
