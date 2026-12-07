#include "GpuLensFlare.h"

#include "GpuKernel.h"
#include "GpuRecord.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <span>

namespace gpu {

namespace {

    namespace lfg = NATRON_NAMESPACE::LensFlareGhosts;
    namespace optics = NATRON_NAMESPACE::Optics;

    // Vulkan's guaranteed maxComputeWorkGroupCount; GpuKernel refuses a dispatch past the device's own.
    constexpr uint32_t kMaxGroups = 65535;
    constexpr VkDeviceSize kUpdateChunk = 65536;

    GpuStatus refused(const char* function, const std::string& what)
    {
        return { VK_ERROR_FEATURE_NOT_PRESENT, std::string(function) + ": " + what };
    }

    // Empty arrays still need a buffer to bind.
    GpuStatus createBuffer(GpuRecordContext& ctx, uint64_t bytes, VkBufferUsageFlags usage, GpuBuffer& out)
    {
        return GpuBuffer::createDeviceLocal(ctx.device(), std::max<uint64_t>(bytes, 16), usage, out);
    }

    GpuStatus upload(GpuRecordContext& ctx, const GpuBuffer& dst, std::span<const std::byte> data)
    {
        for (VkDeviceSize offset = 0; offset < data.size(); offset += kUpdateChunk) {
            const VkDeviceSize bytes = std::min<VkDeviceSize>(kUpdateChunk, data.size() - offset);
            if (GpuStatus s = ctx.updateBuffer(dst, offset, data.subspan(offset, bytes)); !s) {
                return s;
            }
        }
        return {};
    }

    template <typename T>
    GpuStatus createAndUpload(GpuRecordContext& ctx, const std::vector<T>& values, GpuBuffer& out)
    {
        const std::span<const std::byte> bytes = std::as_bytes(std::span(values));
        if (GpuStatus s = createBuffer(ctx, bytes.size(), kGpuBufferDefaultUsage, out); !s) {
            return s;
        }
        return upload(ctx, out, bytes);
    }

    template <typename T>
    GpuStatus createAndUploadOne(GpuRecordContext& ctx, const T& value, GpuBuffer& out)
    {
        return createAndUpload(ctx, std::vector<T> { value }, out);
    }

    // items threads along x, or items groups of groupSize with perGroup, in dispatches of at most kMaxGroups groups,
    // each told its first thread or group through GpuLensFlarePass.
    GpuStatus dispatchSplit(GpuRecordContext& ctx,
                            GpuKernelId kernel,
                            std::initializer_list<const GpuBuffer*> buffers,
                            uint32_t items,
                            uint32_t groupSize,
                            bool perGroup,
                            uint32_t height)
    {
        const uint64_t chunk = perGroup ? kMaxGroups : (uint64_t)kMaxGroups * groupSize;
        for (uint64_t base = 0; base < items; base += chunk) {
            const uint64_t count = std::min<uint64_t>(chunk, items - base);
            const GpuLensFlarePass pass { (uint32_t)base };
            const uint32_t threads = (uint32_t)(perGroup ? count * groupSize : count);
            if (GpuStatus s = ctx.dispatch(kernel, buffers, pass, { threads, height, 1 }); !s) {
                return s;
            }
        }
        return {};
    }

} // namespace

GpuStatus
recordLensFlareLens(GpuRecordContext& ctx, const GpuLensFlareLensDesc& desc, GpuLensFlareLens& out)
{
    out = GpuLensFlareLens();
    const size_t surfaces = desc.surfaces.size();
    const size_t wavelengths = desc.wavelengths.size();
    if (surfaces == 0 || wavelengths == 0 || desc.iors.size() != (surfaces + 1) * wavelengths) {
        return refused("recordLensFlareLens", "the lens has no surfaces, no wavelengths or a wrong index table");
    }
    if (GpuStatus s = createAndUpload(ctx, desc.surfaces, out.surfaces); !s) {
        return s;
    }
    if (GpuStatus s = createAndUpload(ctx, desc.iors, out.iors); !s) {
        return s;
    }
    if (GpuStatus s = createAndUpload(ctx, desc.wavelengths, out.wavelengths); !s) {
        return s;
    }
    out.surfaceCount = (uint32_t)surfaces;
    out.wavelengthCount = (uint32_t)wavelengths;
    out.probeZ = desc.probeZ;
    out.missZ = desc.missZ;
    return {};
}

GpuStatus
recordLensFlareTrace(GpuRecordContext& ctx,
                     const GpuLensFlareLens& lens,
                     const std::vector<lfg::GhostGrid>& grids,
                     const optics::Vec3& direction,
                     double fStop,
                     GpuLensFlareTrace& out)
{
    out = GpuLensFlareTrace();
    if (grids.empty() || lens.surfaceCount == 0 || lens.wavelengthCount == 0) {
        return refused("recordLensFlareTrace", "no grids or no lens");
    }
    const double length = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!(length > 0.) || !std::isfinite(length)) {
        return refused("recordLensFlareTrace", "the light direction has no length");
    }

    uint64_t vertexTotal = 0;
    uint64_t triangleTotal = 0;
    bool uniform = true;
    out.ghostRecords.reserve(grids.size());
    for (const lfg::GhostGrid& grid : grids) {
        if (grid.divisions < 1 || grid.divisions > lfg::kMaxDivisions) {
            return refused("recordLensFlareTrace", "a grid has " + std::to_string(grid.divisions) + " divisions");
        }
        uniform = uniform && grid.divisions == grids.front().divisions;
        GpuLensFlareGhost g {};
        g.bounce1 = grid.path.bounce1;
        g.bounce2 = grid.path.bounce2;
        g.divisions = (uint32_t)grid.divisions;
        g.vertexOffset = (uint32_t)vertexTotal;
        g.triangleOffset = (uint32_t)triangleTotal;
        g.radius = (float)grid.radius;
        g.centreX = (float)grid.centre.x;
        g.centreY = (float)grid.centre.y;
        g.axisX = (float)grid.axis.x;
        g.axisY = (float)grid.axis.y;
        g.triangleArea = (float)(std::numbers::pi * grid.radius * grid.radius
                                 / (6. * (double)grid.divisions * (double)grid.divisions));
        out.ghostRecords.push_back(g);
        vertexTotal += (uint64_t)lfg::DiscMesh::vertexCount(grid.divisions);
        triangleTotal += (uint64_t)lfg::DiscMesh::triangleCount(grid.divisions);
        if (vertexTotal > std::numeric_limits<uint32_t>::max() || 3 * triangleTotal > std::numeric_limits<uint32_t>::max()) {
            return refused("recordLensFlareTrace", "the grids have more vertices or triangle corners than uint32 counts");
        }
    }
    const uint64_t rayBytes = vertexTotal * lens.wavelengthCount * sizeof(GpuLensFlareRay);
    if (rayBytes > ctx.maxStorageBufferBytes()) {
        return refused("recordLensFlareTrace", "the " + std::to_string(rayBytes) + " byte ray buffer exceeds the device's storage buffer range");
    }

    GpuLensFlareTraceHeader header {};
    header.surfaceCount = lens.surfaceCount;
    header.wavelengthCount = lens.wavelengthCount;
    header.ghostCount = (uint32_t)grids.size();
    header.vertexTotal = (uint32_t)vertexTotal;
    if (uniform) {
        header.gridTriangles = (uint32_t)lfg::DiscMesh::triangleCount(grids.front().divisions);
        header.gridVertices = (uint32_t)lfg::DiscMesh::vertexCount(grids.front().divisions);
    }
    header.directionX = (float)(direction.x / length);
    header.directionY = (float)(direction.y / length);
    header.directionZ = (float)(direction.z / length);
    header.probeZ = lens.probeZ;
    header.missZ = lens.missZ;
    header.stopLimit = fStop > 0. ? (float)(1. / fStop) : std::numeric_limits<float>::infinity();

    if (GpuStatus s = createAndUploadOne(ctx, header, out.header); !s) {
        return s;
    }
    if (GpuStatus s = createAndUpload(ctx, out.ghostRecords, out.ghosts); !s) {
        return s;
    }
    if (GpuStatus s = createBuffer(ctx, rayBytes, kGpuBufferDefaultUsage, out.rays); !s) {
        return s;
    }
    out.ghostCount = header.ghostCount;
    out.vertexTotal = (uint32_t)vertexTotal;
    out.triangleTotal = (uint32_t)triangleTotal;
    out.wavelengthCount = lens.wavelengthCount;

    // The preprocessing kernels share the trace's bindings; the trace never reads them, so the rays stand in.
    return dispatchSplit(ctx,
                         GpuKernelId::lensflare_trace,
                         { &lens.surfaces, &lens.iors, &lens.wavelengths, &out.header, &out.ghosts, &out.rays,
                           &out.rays, &out.rays },
                         out.vertexTotal,
                         kGpuLensFlareGroup,
                         false,
                         lens.wavelengthCount);
}

GpuStatus
recordLensFlarePreprocess(GpuRecordContext& ctx,
                          const GpuLensFlareLens& lens,
                          const std::vector<lfg::GhostGrid>& grids,
                          const optics::Vec3& direction,
                          double fStop,
                          GpuLensFlarePreprocess& out)
{
    out = GpuLensFlarePreprocess();
    for (const lfg::GhostGrid& grid : grids) {
        if (grid.divisions != grids.front().divisions) {
            return refused("recordLensFlarePreprocess", "the grids do not share their divisions");
        }
    }
    if (GpuStatus s = recordLensFlareTrace(ctx, lens, grids, direction, fStop, out.trace); !s) {
        return s;
    }
    const uint64_t statBytes = (uint64_t)out.trace.triangleTotal * sizeof(GpuLensFlareTriangleStat);
    const uint64_t ghostBytes = (uint64_t)out.trace.ghostCount * sizeof(GpuLensFlareGhostStat);
    if (statBytes > ctx.maxStorageBufferBytes()) {
        return refused("recordLensFlarePreprocess", "the triangle statistics exceed the device's storage buffer range");
    }
    if (GpuStatus s = createBuffer(ctx, statBytes, kGpuBufferDefaultUsage, out.triangleStats); !s) {
        return s;
    }
    if (GpuStatus s = createBuffer(ctx, ghostBytes, kGpuBufferDefaultUsage, out.ghostStats); !s) {
        return s;
    }
    if (GpuStatus s = GpuBuffer::createStaging(ctx.device(), std::max<uint64_t>(ghostBytes, 16), kGpuBufferDefaultUsage,
                                               out.readback);
        !s) {
        return s;
    }

    const std::initializer_list<const GpuBuffer*> buffers { &lens.surfaces, &lens.iors, &lens.wavelengths,
                                                            &out.trace.header, &out.trace.ghosts, &out.trace.rays,
                                                            &out.triangleStats, &out.ghostStats };
    ctx.computeBarrier();
    if (GpuStatus s = dispatchSplit(ctx, GpuKernelId::lensflare_preprocess_triangles, buffers, out.trace.triangleTotal,
                                    kGpuLensFlareGroup, false, 1);
        !s) {
        return s;
    }
    ctx.computeBarrier();
    if (GpuStatus s = dispatchSplit(ctx, GpuKernelId::lensflare_preprocess_reduce, buffers, out.trace.ghostCount,
                                    kGpuLensFlareReduceGroup, true, 1);
        !s) {
        return s;
    }
    return ctx.copyBuffer(out.ghostStats, 0, out.readback, 0, ghostBytes);
}

std::vector<lfg::GhostStats>
lensFlarePreprocessStats(const GpuLensFlarePreprocess& pre)
{
    std::vector<lfg::GhostStats> stats(pre.trace.ghostCount);
    if (!pre.readback.mapped()) {
        return {};
    }
    const std::byte* bytes = static_cast<const std::byte*>(pre.readback.mapped());
    for (uint32_t g = 0; g < pre.trace.ghostCount; ++g) {
        GpuLensFlareGhostStat s;
        std::memcpy(&s, bytes + (size_t)g * sizeof(s), sizeof(s));
        lfg::GhostStats& out = stats[g];
        out.hasTriangles = s.hasTriangles != 0;
        out.meanIntensity = s.meanIntensity;
        out.meanArea = s.meanArea;
        out.areaVariance = s.areaVariance;
        out.hasBounds = s.hasBounds != 0;
        out.boundsCentre = lfg::Vec2 { s.boundsCentreX, s.boundsCentreY };
        out.boundsRadius = s.boundsRadius;
    }
    return stats;
}

GpuStatus
recordLensFlareTriangles(GpuRecordContext& ctx,
                         const GpuLensFlareTrace& trace,
                         const lfg::TriangleSettings& settings,
                         uint32_t instanceCount,
                         GpuLensFlareTriangles& out)
{
    out = GpuLensFlareTriangles();
    if (trace.ghostCount == 0) {
        return refused("recordLensFlareTriangles", "the trace has no ghosts");
    }
    const uint64_t intensityBytes = (uint64_t)trace.triangleTotal * trace.wavelengthCount * sizeof(float);
    const uint64_t indexBytes = 3 * (uint64_t)trace.triangleTotal * sizeof(uint32_t);
    if (intensityBytes > ctx.maxStorageBufferBytes() || indexBytes > ctx.maxStorageBufferBytes()) {
        return refused("recordLensFlareTriangles", "the triangle weights exceed the device's storage buffer range");
    }

    GpuLensFlarePrimHeader header {};
    header.ghostCount = trace.ghostCount;
    header.vertexTotal = trace.vertexTotal;
    header.triangleTotal = trace.triangleTotal;
    header.wavelengthCount = trace.wavelengthCount;
    header.instanceCount = instanceCount;
    header.minArea = (float)settings.minArea;
    header.minSliver = (float)settings.minSliver;
    if (GpuStatus s = createAndUploadOne(ctx, header, out.header); !s) {
        return s;
    }
    if (GpuStatus s = createBuffer(ctx, intensityBytes, kGpuBufferDefaultUsage, out.intensities); !s) {
        return s;
    }
    if (GpuStatus s = createBuffer(ctx, (uint64_t)trace.triangleTotal * sizeof(uint32_t), kGpuBufferDefaultUsage,
                                   out.kept);
        !s) {
        return s;
    }
    const uint64_t countBytes = (uint64_t)trace.ghostCount * sizeof(uint32_t);
    if (GpuStatus s = createBuffer(ctx, countBytes, kGpuBufferDefaultUsage, out.counts); !s) {
        return s;
    }
    if (GpuStatus s = createBuffer(ctx, indexBytes, kGpuBufferDefaultUsage | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                   out.indices);
        !s) {
        return s;
    }
    if (GpuStatus s = createBuffer(ctx, 5 * countBytes, kGpuBufferDefaultUsage | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                                   out.commands);
        !s) {
        return s;
    }
    if (GpuStatus s = ctx.fillBuffer(out.counts, countBytes, 0); !s) {
        return s;
    }

    const std::initializer_list<const GpuBuffer*> buffers { &out.header, &trace.ghosts, &trace.rays, &out.intensities,
                                                            &out.kept, &out.counts, &out.indices, &out.commands };
    if (GpuStatus s = dispatchSplit(ctx, GpuKernelId::lensflare_prim_weights, buffers, trace.triangleTotal,
                                    kGpuLensFlareGroup, false, 1);
        !s) {
        return s;
    }
    ctx.computeBarrier();
    return dispatchSplit(ctx, GpuKernelId::lensflare_prim_commands, buffers, trace.ghostCount, kGpuLensFlareGroup,
                         false, 1);
}

} // namespace gpu
