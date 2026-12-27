#include "GpuLensFlare.h"

#include "GpuAperture.h"
#include "GpuFft.h"
#include "GpuKernel.h"
#include "GpuRecord.h"

#include <algorithm>
#include <atomic>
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
    // Each compacted triangle's wireframe: three edges of two triangles each.
    constexpr uint32_t kWireVertices = 18;
    // Ghosts per raster pass, the smallest piece of a flare a stop can fall between. Each pass loads and stores the
    // whole attachment, about what one ghost covering it costs, so eight ghosts keep that traffic near a tenth of
    // the pass while a pass stays a small share of the dozens of ghosts a lens keeps after culling.
    constexpr uint32_t kGhostsPerPass = 8;
    constexpr uint32_t kDownsampleGroup = 16;
    constexpr uint32_t kOutputGroup = 16;
    constexpr uint32_t kGhostImageGroup = 16;
    constexpr uint32_t kStarburstGroup = 8;

    std::atomic<uint64_t> gRasterPasses { 0 };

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

    // value as the float nearest it and the float nearest what that leaves.
    void splitDouble(double value, float* out)
    {
        out[0] = (float)value;
        out[1] = (float)(value - (double)out[0]);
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
    out.ghostIndices.reserve(grids.size());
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
        out.ghostIndices.push_back(grid.ghostIndex);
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
    if (!pre.readback.mapped() || !pre.readback.invalidate(0, pre.readback.size())) {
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
    out.instanceCount = instanceCount;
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

GpuStatus
recordLensFlareRaster(GpuRecordContext& ctx,
                      const GpuLensFlareTrace& trace,
                      const GpuLensFlareTriangles& triangles,
                      const GpuBuffer* image,
                      uint32_t imageWidth,
                      uint32_t imageHeight,
                      const std::vector<std::array<double, 3>>& colours,
                      const GpuLensFlareRasterSettings& settings,
                      GpuLensFlareRaster& out)
{
    out = GpuLensFlareRaster();
    if (trace.ghostCount == 0 || trace.ghostIndices.size() != trace.ghostCount) {
        return refused("recordLensFlareRaster", "the trace has no ghosts");
    }
    const GpuLensFlareRasterLight light { &trace, &triangles, colours };
    return recordLensFlareRasterLights(ctx, std::span(&light, 1), image, imageWidth, imageHeight, settings, out);
}

GpuStatus
recordLensFlareRasterLights(GpuRecordContext& ctx,
                            std::span<const GpuLensFlareRasterLight> lights,
                            const GpuBuffer* image,
                            uint32_t imageWidth,
                            uint32_t imageHeight,
                            const GpuLensFlareRasterSettings& settings,
                            GpuLensFlareRaster& out)
{
    out = GpuLensFlareRaster();
    if (!ctx.isRaster()) {
        return refused("recordLensFlareRaster", "not a raster context");
    }
    if (!ctx.device().info().rasterFloatBlend) {
        return refused("recordLensFlareRaster", "the device cannot blend float colour attachments");
    }
    for (const GpuLensFlareRasterLight& light : lights) {
        if (light.trace == nullptr || light.triangles == nullptr) {
            return refused("recordLensFlareRaster", "a light has no trace or no triangles");
        }
        if (light.trace->ghostIndices.size() != light.trace->ghostCount) {
            return refused("recordLensFlareRaster", "a light's trace does not index its ghosts");
        }
        if (light.trace->ghostCount == 0) {
            continue;
        }
        const uint32_t samples = lensFlareSampleCount(light.trace->wavelengthCount, settings.subWavelengths);
        if (samples == 0 || light.colours.size() != samples || light.triangles->instanceCount != samples) {
            return refused("recordLensFlareRaster", "the colours or the draw commands do not have one entry per sample");
        }
    }
    if (image != nullptr && (imageWidth == 0 || imageHeight == 0 || (uint64_t)imageWidth * imageHeight * sizeof(float) > image->size())) {
        return refused("recordLensFlareRaster", "the ghost image is smaller than its size");
    }
    const double formatWidth = settings.format.x2 - settings.format.x1;
    const double formatHeight = settings.format.y2 - settings.format.y1;
    if (settings.windowX2 <= settings.windowX1 || settings.windowY2 <= settings.windowY1 || !(formatWidth > 0.)
        || !(formatHeight > 0.) || !(settings.sensorWidthMm > 0.) || !(settings.renderScale > 0.)
        || !(settings.pixelAspectRatio > 0.)) {
        return refused("recordLensFlareRaster", "the window or the film is empty");
    }

    const uint32_t factor = settings.supersample ? 2 : 1;
    out.width = (uint32_t)(settings.windowX2 - settings.windowX1);
    out.height = (uint32_t)(settings.windowY2 - settings.windowY1);
    const uint32_t targetWidth = out.width * factor;
    const uint32_t targetHeight = out.height * factor;
    if (GpuStatus s = GpuTexture::createAttachment(ctx.device(), targetWidth, targetHeight, 4, out.attachment); !s) {
        return s;
    }
    const uint64_t imageBytes = (uint64_t)out.width * out.height * 4 * sizeof(float);
    if (imageBytes > ctx.maxStorageBufferBytes()
        || (factor > 1 && out.attachment->packedBytes() > ctx.maxStorageBufferBytes())) {
        return refused("recordLensFlareRaster", "the image exceeds the device's storage buffer range");
    }
    if (GpuStatus s = createBuffer(ctx, imageBytes, kGpuBufferDefaultUsage, out.image); !s) {
        return s;
    }
    if (factor > 1) {
        if (GpuStatus s = createBuffer(ctx, out.attachment->packedBytes(), kGpuBufferDefaultUsage, out.supersampled);
            !s) {
            return s;
        }
    }

    out.colours.resize(lights.size());
    for (size_t l = 0; l < lights.size(); ++l) {
        if (lights[l].trace->ghostCount == 0) {
            continue;
        }
        std::vector<float> weights;
        weights.reserve(4 * lights[l].colours.size());
        for (const std::array<double, 3>& c : lights[l].colours) {
            weights.insert(weights.end(), { (float)c[0], (float)c[1], (float)c[2], 0.f });
        }
        if (GpuStatus s = createAndUpload(ctx, weights, out.colours[l]); !s) {
            return s;
        }
    }
    if (image == nullptr) {
        if (GpuStatus s = createBuffer(ctx, 0, kGpuBufferDefaultUsage, out.noImage); !s) {
            return s;
        }
    }

    // LensFlareRaster's film map, made relative to the window so the floats keep their precision near it.
    const double scale = settings.renderScale * factor;
    const double sensorHeightMm = settings.sensorWidthMm * formatHeight / formatWidth;
    GpuLensFlareRasterPass pass;
    splitDouble(scale * formatWidth / (settings.pixelAspectRatio * settings.sensorWidthMm), &pass.mapX[0]);
    splitDouble(scale * (settings.format.x1 + formatWidth / 2.) / settings.pixelAspectRatio
                    - (double)settings.windowX1 * factor,
                &pass.mapX[2]);
    splitDouble(scale * formatHeight / sensorHeightMm, &pass.mapY[0]);
    splitDouble(scale * (settings.format.y1 + formatHeight / 2.) - (double)settings.windowY1 * factor, &pass.mapY[2]);
    pass.clipScale[0] = (float)(2. / targetWidth);
    pass.clipScale[1] = (float)(2. / targetHeight);
    pass.stopScale = (float)settings.stopScale;
    pass.subWavelengths = (uint32_t)std::max(settings.subWavelengths, 1);
    pass.imageWidth = image != nullptr ? imageWidth : 0;
    pass.imageHeight = image != nullptr ? imageHeight : 0;

    // The first pass clears the attachment and every later one adds into what the passes before it left.
    bool cleared = false;
    const auto beginPass = [&]() -> GpuStatus {
        gRasterPasses.fetch_add(1, std::memory_order_relaxed);
        if (cleared) {
            return ctx.beginRasterKeep(*out.attachment);
        }
        cleared = true;
        return ctx.beginRaster(*out.attachment, { 0.f, 0.f, 0.f, 0.f });
    };
    const uint64_t targetPixels = (uint64_t)targetWidth * targetHeight;
    for (size_t l = 0; l < lights.size(); ++l) {
        const GpuLensFlareTrace& trace = *lights[l].trace;
        const GpuLensFlareTriangles& triangles = *lights[l].triangles;
        if (trace.ghostCount == 0) {
            continue;
        }
        const uint32_t samples = lensFlareSampleCount(trace.wavelengthCount, settings.subWavelengths);
        uint32_t firstGhost = 0;
        uint32_t ghostCount = trace.ghostCount;
        if (settings.isolateGhost >= 0) {
            const auto it = std::find(trace.ghostIndices.begin(), trace.ghostIndices.end(), settings.isolateGhost);
            firstGhost = (uint32_t)(it - trace.ghostIndices.begin());
            ghostCount = it != trace.ghostIndices.end() ? 1 : 0;
        }
        const std::initializer_list<const GpuBuffer*> buffers { &triangles.header, &trace.ghosts, &trace.rays,
                                                                &triangles.intensities, &triangles.kept,
                                                                &triangles.counts, &triangles.indices,
                                                                &out.colours[l],
                                                                image != nullptr ? image : &out.noImage };
        for (uint32_t chunkFirst = firstGhost; chunkFirst < firstGhost + ghostCount;) {
            const uint32_t chunkCount = std::min(kGhostsPerPass, firstGhost + ghostCount - chunkFirst);
            if (GpuStatus s = beginPass(); !s) {
                return s;
            }
            if (!settings.wireframe) {
                pass.slotBase = 0;
                if (GpuStatus s = ctx.drawIndexedIndirect(GpuRasterId::lensflare_raster, GpuRasterBlend::Additive,
                                                          buffers, std::as_bytes(std::span(&pass, 1)),
                                                          triangles.indices, triangles.commands, chunkCount,
                                                          chunkFirst);
                    !s) {
                    return s;
                }
            } else {
                // Slots past a ghost's kept triangles draw nothing, so the draws cover every slot of the ghosts drawn.
                const uint32_t firstSlot = trace.ghostRecords[chunkFirst].triangleOffset;
                const uint32_t endSlot = chunkFirst + chunkCount < trace.ghostCount
                    ? trace.ghostRecords[chunkFirst + chunkCount].triangleOffset
                    : trace.triangleTotal;
                const uint32_t chunk = std::numeric_limits<uint32_t>::max() / kWireVertices;
                for (uint32_t slot = firstSlot; slot < endSlot;) {
                    const uint32_t count = std::min(chunk, endSlot - slot);
                    pass.slotBase = slot;
                    if (GpuStatus s = ctx.draw(GpuRasterId::lensflare_wireframe, GpuRasterBlend::Additive, buffers,
                                               std::as_bytes(std::span(&pass, 1)), count * kWireVertices, samples);
                        !s) {
                        return s;
                    }
                    slot += count;
                }
            }
            if (GpuStatus s = ctx.endRaster(); !s) {
                return s;
            }
            // Fragments are not known on the host, so each ghost is charged as covering the whole attachment.
            if (GpuStatus s = ctx.chargeWork((uint64_t)chunkCount * samples * targetPixels, false); !s) {
                return s;
            }
            chunkFirst += chunkCount;
        }
    }
    if (!cleared) {
        if (GpuStatus s = beginPass(); !s) {
            return s;
        }
        if (GpuStatus s = ctx.endRaster(); !s) {
            return s;
        }
    }
    if (factor == 1) {
        return ctx.copyToImage(out.image);
    }
    if (GpuStatus s = ctx.copyToImage(out.supersampled); !s) {
        return s;
    }
    const GpuLensFlareDownsamplePass downsample { out.width, out.height };
    if (out.width > kMaxGroups * kDownsampleGroup || out.height > kMaxGroups * kDownsampleGroup) {
        return refused("recordLensFlareRaster", "the image is larger than one dispatch");
    }
    return ctx.dispatch(GpuKernelId::lensflare_downsample, { &out.supersampled, &out.image }, downsample,
                        { out.width, out.height, 1 });
}

uint64_t
lensFlareRasterPassCount()
{
    return gRasterPasses.load(std::memory_order_relaxed);
}

GpuStatus
recordLensFlareOutput(GpuRecordContext& ctx,
                      const GpuBuffer& image,
                      uint32_t width,
                      uint32_t height,
                      const GpuBuffer& output,
                      uint32_t offset,
                      uint32_t rowStride,
                      uint32_t channels,
                      uint32_t nComps)
{
    if (width == 0 || height == 0) {
        return {};
    }
    if (nComps != 3 && nComps != 4) {
        return refused("recordLensFlareOutput", "the output has " + std::to_string(nComps) + " channels, not 3 or 4");
    }
    if ((uint64_t)width * height * 4 * sizeof(float) > image.size() || rowStride < (uint64_t)nComps * width
        || ((uint64_t)offset + (uint64_t)(height - 1) * rowStride + (uint64_t)nComps * width) * sizeof(float) > output.size()) {
        return refused("recordLensFlareOutput", "the image or the output is smaller than the copy");
    }
    if (width > kMaxGroups * kOutputGroup || height > kMaxGroups * kOutputGroup) {
        return refused("recordLensFlareOutput", "the copy is larger than one dispatch");
    }
    const GpuLensFlareOutputPass pass { width, height, offset, rowStride, channels, nComps };
    return ctx.dispatch(GpuKernelId::lensflare_output, { &image, &output }, pass, { width, height, 1 });
}

GpuStatus
recordLensFlareCentred(GpuRecordContext& ctx,
                       const GpuBuffer& source,
                       uint32_t size,
                       int32_t rectX1,
                       int32_t rectY1,
                       double renderScale,
                       int32_t windowX1,
                       int32_t windowY1,
                       uint32_t width,
                       uint32_t height,
                       const GpuBuffer& image)
{
    if (width == 0 || height == 0) {
        return {};
    }
    if (size == 0 || !(renderScale > 0.) || (uint64_t)size * size * sizeof(float) > source.size()
        || (uint64_t)width * height * 4 * sizeof(float) > image.size()) {
        return refused("recordLensFlareCentred", "the source or the image is smaller than the window, or the scale is not positive");
    }
    if (width > kMaxGroups * kOutputGroup || height > kMaxGroups * kOutputGroup) {
        return refused("recordLensFlareCentred", "the window is larger than one dispatch");
    }
    const GpuLensFlareCentredPass pass { width, height, windowX1, windowY1, rectX1, rectY1, size, (float)renderScale };
    return ctx.dispatch(GpuKernelId::lensflare_centred, { &source, &image }, pass, { width, height, 1 });
}

GpuStatus
recordLensFlareApertureImage(GpuRecordContext& ctx,
                             const GpuBuffer& source,
                             uint32_t offset,
                             uint32_t rowStride,
                             uint32_t nComps,
                             uint32_t width,
                             uint32_t height,
                             const GpuBuffer& out)
{
    if (width == 0 || height == 0) {
        return {};
    }
    if (nComps == 0 || rowStride < (uint64_t)nComps * width || (uint64_t)width * height * sizeof(float) > out.size()
        || ((uint64_t)offset + (uint64_t)(height - 1) * rowStride + (uint64_t)nComps * (width - 1) + 1) * sizeof(float) > source.size()) {
        return refused("recordLensFlareApertureImage", "the source or the packed image is smaller than the copy");
    }
    if (width > kMaxGroups * kOutputGroup || height > kMaxGroups * kOutputGroup) {
        return refused("recordLensFlareApertureImage", "the copy is larger than one dispatch");
    }
    const GpuLensFlareApertureImagePass pass { width, height, offset, rowStride, nComps };
    return ctx.dispatch(GpuKernelId::lensflare_aperture, { &source, &out }, pass, { width, height, 1 });
}

std::vector<float>
lensFlareGhostImageTransfer(const GpuLensFlareGhostImageSettings& settings)
{
    const uint32_t width = settings.resolution / 2 + 1;
    std::vector<float> out(2 * (size_t)width * width, 0.f);
    const double k = 2. * std::numbers::pi / settings.wavelengthMetres;
    const double kSquared = k * k;
    const double twoPi = 2. * std::numbers::pi;
    for (uint32_t my = 0; my < width; ++my) {
        const double ky = twoPi * ((double)my / settings.windowMetres);
        for (uint32_t mx = 0; mx < width; ++mx) {
            const double kx = twoPi * ((double)mx / settings.windowMetres);
            const double radial = kx * kx + ky * ky;
            if (radial > kSquared) {
                continue;
            }
            const double root = std::sqrt(kSquared - radial);
            const double phase = -settings.distance * radial / (root + k);
            out[2 * ((size_t)my * width + mx)] = (float)std::cos(phase);
            out[2 * ((size_t)my * width + mx) + 1] = (float)std::sin(phase);
        }
    }
    return out;
}

GpuStatus
recordLensFlareGhostImage(GpuRecordContext& ctx,
                          std::span<const uint32_t> apertureTables,
                          const GpuBuffer* apertureImage,
                          const GpuLensFlareGhostImageSettings& settings,
                          const GpuBuffer& out)
{
    const uint32_t n = settings.resolution;
    if (!gpuFftSupportsSize(n, n)) {
        return refused("recordLensFlareGhostImage", "the GPU FFT cannot transform " + std::to_string(n) + " pixels");
    }
    if (!(settings.wavelengthMetres > 0.) || !(settings.windowMetres > 0.)) {
        return refused("recordLensFlareGhostImage", "no wavelength or no window");
    }
    const uint64_t pixels = (uint64_t)n * n;
    if (out.size() < pixels * sizeof(float)) {
        return refused("recordLensFlareGhostImage", "the output is smaller than the image");
    }
    const std::vector<float> table = lensFlareGhostImageTransfer(settings);
    GpuBuffer* mask = nullptr;
    GpuBuffer* spectrum = nullptr;
    GpuBuffer* field = nullptr;
    GpuBuffer* transfer = nullptr;
    GpuBuffer* maximum = nullptr;
    if (GpuStatus s = ctx.scratch(pixels * sizeof(float), mask); !s) {
        return s;
    }
    if (GpuStatus s = ctx.scratch(pixels * 2 * sizeof(float), spectrum); !s) {
        return s;
    }
    if (GpuStatus s = ctx.scratch(pixels * 2 * sizeof(float), field); !s) {
        return s;
    }
    if (GpuStatus s = ctx.scratch(table.size() * sizeof(float), transfer); !s) {
        return s;
    }
    if (GpuStatus s = ctx.scratch(16, maximum); !s) {
        return s;
    }
    if (GpuStatus s = upload(ctx, *transfer, std::as_bytes(std::span(table))); !s) {
        return s;
    }
    if (GpuStatus s = ctx.fillBuffer(*maximum, 4, 0); !s) {
        return s;
    }

    if (GpuStatus s = recordAperture(ctx, apertureTables, apertureImage, GpuApertureView { mask, 0, n }); !s) {
        return s;
    }
    ctx.computeBarrier();
    if (GpuStatus s = recordFft2D(ctx, GpuFft2D { mask, spectrum, n, n, false, true }); !s) {
        return s;
    }
    ctx.computeBarrier();

    GpuLensFlareGhostImagePass pass;
    pass.size = n;
    pass.tableWidth = n / 2 + 1;
    if (settings.vignette > 0.) {
        pass.margin = (float)settings.vignette;
        pass.inner = (float)(1. - settings.vignette);
    }
    if (GpuStatus s = ctx.dispatch(GpuKernelId::lensflare_ghostimage_transfer, { spectrum, transfer, maximum, &out },
                                   pass, { n, n, 1 });
        !s) {
        return s;
    }
    ctx.computeBarrier();
    if (GpuStatus s = recordFft2D(ctx, GpuFft2D { spectrum, field, n, n, true, false }); !s) {
        return s;
    }
    ctx.computeBarrier();
    // The groups cover whole 16 x 16 tiles, so the reduction's groupshared array is always filled.
    const uint32_t tiled = (n + kGhostImageGroup - 1) / kGhostImageGroup * kGhostImageGroup;
    if (GpuStatus s = ctx.dispatch(GpuKernelId::lensflare_ghostimage_maximum, { field, transfer, maximum, &out },
                                   pass, { tiled, tiled, 1 });
        !s) {
        return s;
    }
    ctx.computeBarrier();
    return ctx.dispatch(GpuKernelId::lensflare_ghostimage_normalise, { field, transfer, maximum, &out }, pass,
                        { n, n, 1 });
}

GpuStatus
recordLensFlareStarburstTexture(GpuRecordContext& ctx,
                                std::span<const uint32_t> apertureTables,
                                const GpuBuffer* apertureImage,
                                uint32_t resolution,
                                double opening,
                                GpuLensFlareStarburstTexture& out)
{
    out = GpuLensFlareStarburstTexture();
    const uint32_t n = resolution;
    if (n < 2 || !gpuFftSupportsSize(n, n)) {
        return refused("recordLensFlareStarburstTexture", "the GPU FFT cannot transform " + std::to_string(n) + " pixels");
    }
    const uint64_t pixels = (uint64_t)n * n;
    const uint64_t tableBytes = (uint64_t)(n + 1) * (n + 1) * 2 * sizeof(float);
    if (tableBytes > ctx.maxStorageBufferBytes() || pixels * 2 * sizeof(float) > ctx.maxStorageBufferBytes()) {
        return refused("recordLensFlareStarburstTexture", "the table exceeds the device's storage buffer range");
    }
    GpuBuffer* mask = nullptr;
    GpuBuffer* spectrum = nullptr;
    if (GpuStatus s = ctx.scratch(pixels * sizeof(float), mask); !s) {
        return s;
    }
    if (GpuStatus s = ctx.scratch(pixels * 2 * sizeof(float), spectrum); !s) {
        return s;
    }
    if (GpuStatus s = createBuffer(ctx, tableBytes, kGpuBufferDefaultUsage, out.integral); !s) {
        return s;
    }

    if (GpuStatus s = recordAperture(ctx, apertureTables, apertureImage, GpuApertureView { mask, 0, n }); !s) {
        return s;
    }
    ctx.computeBarrier();
    if (GpuStatus s = recordFft2D(ctx, GpuFft2D { mask, spectrum, n, n, false, true }); !s) {
        return s;
    }
    ctx.computeBarrier();

    GpuLensFlareStarburstPass pass;
    pass.size = n;
    const double count = (double)pixels;
    pass.norm = (float)(1. / (count * count));
    // The scans bind no colours and no image; the table stands in for both.
    const std::initializer_list<const GpuBuffer*> buffers { spectrum, &out.integral, &out.integral, &out.integral };
    if (GpuStatus s = ctx.dispatch(GpuKernelId::lensflare_starburst_rows, buffers, pass, { n, 1, 1 }); !s) {
        return s;
    }
    ctx.computeBarrier();
    if (GpuStatus s = ctx.dispatch(GpuKernelId::lensflare_starburst_columns, buffers, pass, { n + 1, 1, 1 }); !s) {
        return s;
    }
    out.size = n;
    out.opening = opening;
    return {};
}

GpuStatus
recordLensFlareStarburst(GpuRecordContext& ctx,
                         const GpuLensFlareStarburstTexture& texture,
                         std::span<const std::array<double, 3>> colours,
                         const GpuLensFlareStarburstSettings& settings,
                         const GpuBuffer& image)
{
    const uint32_t n = texture.size;
    if (n < 2 || texture.integral.size() < (uint64_t)(n + 1) * (n + 1) * 2 * sizeof(float)) {
        return refused("recordLensFlareStarburst", "the texture was not recorded");
    }
    if (colours.size() != kGpuLensFlareStarburstEntries) {
        return refused("recordLensFlareStarburst", "the colours do not have one entry per nanometre of the band");
    }
    const int64_t width = std::max<int64_t>((int64_t)settings.windowX2 - settings.windowX1, 0);
    const int64_t height = std::max<int64_t>((int64_t)settings.windowY2 - settings.windowY1, 0);
    if (width == 0 || height == 0) {
        return {};
    }
    if ((uint64_t)width * height * 4 * sizeof(float) > image.size()) {
        return refused("recordLensFlareStarburst", "the image is smaller than the window");
    }
    if (width > (int64_t)kMaxGroups * kStarburstGroup || height > (int64_t)kMaxGroups * kStarburstGroup) {
        return refused("recordLensFlareStarburst", "the window is larger than one dispatch");
    }
    if (!(settings.mmPerPixelX > 0.) || !(settings.mmPerPixelY > 0.) || !(settings.scale > 0.)
        || !(settings.fNumber > 0.) || !(texture.opening > 0.)) {
        return {};
    }
    const double floorX = std::floor(settings.lightX);
    const double floorY = std::floor(settings.lightY);
    const double offsetX = (double)settings.windowX1 - floorX;
    const double offsetY = (double)settings.windowY1 - floorY;
    constexpr double kIntLimit = (double)std::numeric_limits<int32_t>::max() / 2;
    if (!(std::fabs(offsetX) < kIntLimit) || !(std::fabs(offsetY) < kIntLimit)) {
        return refused("recordLensFlareStarburst", "the light is too far from the window");
    }

    const int sampleCount = 1 << std::clamp(settings.sampleBits, 0, kGpuLensFlareStarburstMaxSampleBits);
    const double half = n * 0.5;
    const double blurPixels = std::max(settings.blur, 0.) * settings.renderScale;
    const double texelMm = kGpuLensFlareStarburstReferenceNm * 1e-6 * settings.fNumber * settings.scale * texture.opening;
    GpuLensFlareStarburstPass pass;
    pass.size = n;
    pass.width = (uint32_t)width;
    pass.height = (uint32_t)height;
    pass.sampleCount = (uint32_t)sampleCount;
    pass.windowX1 = settings.windowX1;
    pass.windowY1 = settings.windowY1;
    pass.offsetX = (int32_t)offsetX;
    pass.offsetY = (int32_t)offsetY;
    pass.fractionX = (float)(floorX - settings.lightX + 0.5);
    pass.fractionY = (float)(floorY - settings.lightY + 0.5);
    pass.mmX = (float)settings.mmPerPixelX;
    pass.mmY = (float)settings.mmPerPixelY;
    pass.invTexelMm = (float)(1. / texelMm);
    pass.pixelTexelsX = (float)(settings.mmPerPixelX / texelMm);
    pass.pixelTexelsY = (float)(settings.mmPerPixelY / texelMm);
    pass.reachMm = (float)(half * texelMm * (kGpuLensFlareSpectralMaxNm / kGpuLensFlareStarburstReferenceNm)
                           + blurPixels * std::max(settings.mmPerPixelX, settings.mmPerPixelY));
    pass.band = (float)(kGpuLensFlareStarburstVignetteBand * std::clamp(settings.vignetting, 0., 1.));
    pass.blurPixels = (float)blurPixels;
    pass.maxAngle = (float)(std::max(settings.rotation, 0.) * settings.rotationWeight * std::numbers::pi / 180.);
    pass.bandStart = (float)kGpuLensFlareSpectralMinNm;
    pass.bandWidth = (float)(kGpuLensFlareSpectralMaxNm - kGpuLensFlareSpectralMinNm);
    pass.strataWidth = (float)(1. / (double)sampleCount);
    pass.entries = kGpuLensFlareStarburstEntries;

    std::vector<float> table;
    table.reserve(4 * colours.size());
    for (const std::array<double, 3>& c : colours) {
        table.insert(table.end(), { (float)c[0], (float)c[1], (float)c[2], 0.f });
    }
    GpuBuffer* colourBuffer = nullptr;
    if (GpuStatus s = ctx.scratch(table.size() * sizeof(float), colourBuffer); !s) {
        return s;
    }
    if (GpuStatus s = upload(ctx, *colourBuffer, std::as_bytes(std::span(table))); !s) {
        return s;
    }
    // The sampler reads no spectrum; the table stands in for it.
    return ctx.dispatch(GpuKernelId::lensflare_starburst_sample,
                        { &texture.integral, &texture.integral, colourBuffer, &image },
                        pass,
                        { (uint32_t)width, (uint32_t)height, 1 });
}

} // namespace gpu
