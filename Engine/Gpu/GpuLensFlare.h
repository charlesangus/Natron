#pragma once

#include "GpuBuffer.h"
#include "GpuDevice.h"
#include "GpuTexture.h"

#include "Engine/Nodes/Generator/LensFlareGhosts.h"
#include "Engine/Optics/Trace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace gpu {

class GpuRecordContext;

inline constexpr uint32_t kGpuLensFlareGroup = 64;
inline constexpr uint32_t kGpuLensFlareReduceGroup = 256;
// Asphere terms the tracer evaluates; a lens with a non-zero term past them is refused.
inline constexpr uint32_t kGpuLensFlareCoefficients = 8;

// LensSurface::shape in Kernels/lensflare_trace.slang.
enum class GpuLensFlareShape : uint32_t {
    Plane,
    Sphere,
    CylinderX,
    CylinderY,
    EvenAsphere,
    OddAsphere,
};

// Mirrors LensSurface in Kernels/lensflare_trace.slang.
struct GpuLensFlareSurface {
    uint32_t shape;
    uint32_t isStop;
    float curvature;
    float conic;
    float semiDiameter;
    // From this vertex to the next one, or to the image plane after the last surface.
    float gap;
    float coatingWavelengthNm;
    // 0 for an uncoated surface.
    float coatingIor;
    float coefficients[kGpuLensFlareCoefficients];
};
static_assert(sizeof(GpuLensFlareSurface) == 64);

// Mirrors GhostJob in Kernels/lensflare_mesh.slang.
struct GpuLensFlareGhost {
    int32_t bounce1;
    int32_t bounce2;
    uint32_t divisions;
    uint32_t vertexOffset;
    uint32_t triangleOffset;
    float radius;
    float centreX;
    float centreY;
    float axisX;
    float axisY;
    float triangleArea;
    uint32_t reserved;
};
static_assert(sizeof(GpuLensFlareGhost) == 48);

// Mirrors TracedRay in Kernels/lensflare_mesh.slang: a TraceResult on the image plane.
struct GpuLensFlareRay {
    float x;
    float y;
    float dx;
    float dy;
    float dz;
    float rrel;
    float reflectance;
    float stopX;
    float stopY;
    uint32_t valid;
};
static_assert(sizeof(GpuLensFlareRay) == 40);

// Mirrors TraceHeader in Kernels/lensflare_trace.slang.
struct GpuLensFlareTraceHeader {
    uint32_t surfaceCount;
    uint32_t wavelengthCount;
    uint32_t ghostCount;
    uint32_t vertexTotal;
    uint32_t gridTriangles;
    uint32_t gridVertices;
    uint32_t reserved0;
    uint32_t reserved1;
    float directionX;
    float directionY;
    float directionZ;
    float probeZ;
    float missZ;
    float stopLimit;
    float reserved2;
    float reserved3;
};
static_assert(sizeof(GpuLensFlareTraceHeader) == 64);

// Mirrors TriangleStat in Kernels/lensflare_trace.slang.
struct GpuLensFlareTriangleStat {
    float area;
    float intensity;
    uint32_t kept;
    uint32_t reserved;
};
static_assert(sizeof(GpuLensFlareTriangleStat) == 16);

// Mirrors GhostStat in Kernels/lensflare_trace.slang: LensFlareGhosts::GhostStats.
struct GpuLensFlareGhostStat {
    uint32_t hasTriangles;
    uint32_t hasBounds;
    uint32_t triangles;
    uint32_t reserved0;
    float meanIntensity;
    float meanArea;
    float areaVariance;
    float boundsCentreX;
    float boundsCentreY;
    float boundsRadius;
    float reserved1;
    float reserved2;
};
static_assert(sizeof(GpuLensFlareGhostStat) == 48);

// Mirrors PrimHeader in Kernels/lensflare_prim.slang.
struct GpuLensFlarePrimHeader {
    uint32_t ghostCount;
    uint32_t vertexTotal;
    uint32_t triangleTotal;
    uint32_t wavelengthCount;
    uint32_t instanceCount;
    uint32_t reserved;
    float minArea;
    float minSliver;
};
static_assert(sizeof(GpuLensFlarePrimHeader) == 32);

// The push block of every lensflare kernel: the first thread, or first group of the reduction, of a dispatch split
// over the device's group count limit.
struct GpuLensFlarePass {
    uint32_t base;
};

// A traced lens as the kernels read it, in the frame of Optics::TraceSystem.
struct GpuLensFlareLensDesc {
    std::vector<GpuLensFlareSurface> surfaces;
    // Surface i's index at wavelength w at (i + 1) * wavelengths.size() + w; the first row is the air in front.
    std::vector<float> iors;
    std::vector<float> wavelengths;
    // TraceSystem::rayAtFrontSurface's probe start and its fallback start, relative to the first vertex.
    float probeZ = -1.f;
    float missZ = 0.f;
};

// The surfaces as TraceSystem::intersect traces them, and every wavelength's indices. False with why set for an empty
// lens or an asphere with a non-zero term past kGpuLensFlareCoefficients. Inline because TraceSystem::ior is in
// NatronEngine, which NatronGpu does not link.
inline bool
describeLensFlareLens(const NATRON_NAMESPACE::Optics::TraceSystem& system, GpuLensFlareLensDesc& out, std::string* why)
{
    namespace optics = NATRON_NAMESPACE::Optics;
    out = GpuLensFlareLensDesc();
    const std::vector<optics::Surface>& lens = system.prescription().surfaces;
    const std::vector<double>& wavelengths = system.wavelengths();
    if (lens.empty() || wavelengths.empty()) {
        if (why) {
            *why = "the lens has no surfaces or no wavelengths";
        }
        return false;
    }
    const std::vector<optics::Coating>& coatings = system.coatings();
    double vertexZ = 0.;
    for (size_t i = 0; i < lens.size(); ++i) {
        const optics::Surface& s = lens[i];
        GpuLensFlareSurface g {};
        const bool asphere = system.useAspheric() && s.isAspheric();
        if (asphere) {
            g.shape = (uint32_t)(s.type == optics::SurfaceType::ExtendedOddAsphere ? GpuLensFlareShape::OddAsphere
                                                                                   : GpuLensFlareShape::EvenAsphere);
            for (size_t c = kGpuLensFlareCoefficients; c < s.coefficients.size(); ++c) {
                if (s.coefficients[c] != 0.) {
                    if (why) {
                        *why = "surface " + std::to_string(i) + " has an asphere term past the "
                            + std::to_string(kGpuLensFlareCoefficients) + " the GPU evaluates";
                    }
                    return false;
                }
            }
        } else if (s.curvature == 0.) {
            g.shape = (uint32_t)GpuLensFlareShape::Plane;
        } else if (s.type == optics::SurfaceType::CylinderX) {
            g.shape = (uint32_t)GpuLensFlareShape::CylinderX;
        } else if (s.type == optics::SurfaceType::CylinderY) {
            g.shape = (uint32_t)GpuLensFlareShape::CylinderY;
        } else {
            g.shape = (uint32_t)GpuLensFlareShape::Sphere;
        }
        g.isStop = s.type == optics::SurfaceType::Stop ? 1u : 0u;
        g.curvature = (float)s.curvature;
        g.conic = (float)s.conic;
        g.semiDiameter = (float)s.semiDiameter;
        g.gap = (float)(i + 1 < lens.size() ? s.spacing : system.imagePlaneZ() - vertexZ);
        if (i < coatings.size() && coatings[i].present()) {
            g.coatingWavelengthNm = (float)coatings[i].wavelengthNm;
            g.coatingIor = (float)coatings[i].ior;
        }
        for (uint32_t c = 0; c < kGpuLensFlareCoefficients; ++c) {
            g.coefficients[c] = asphere ? (float)s.coefficient(c) : 0.f;
        }
        out.surfaces.push_back(g);
        vertexZ += s.spacing;
    }
    out.iors.reserve((lens.size() + 1) * wavelengths.size());
    for (int surface = -1; surface < (int)lens.size(); ++surface) {
        for (size_t w = 0; w < wavelengths.size(); ++w) {
            out.iors.push_back((float)system.ior(surface, (int)w));
        }
    }
    for (double w : wavelengths) {
        out.wavelengths.push_back((float)w);
    }

    return true;
}

// A lens's buffers, read by every trace of it.
struct GpuLensFlareLens {
    GpuBuffer surfaces;
    GpuBuffer iors;
    GpuBuffer wavelengths;
    uint32_t surfaceCount = 0;
    uint32_t wavelengthCount = 0;
    float probeZ = -1.f;
    float missZ = 0.f;
};

// Creates the lens's buffers and records their uploads.
GpuStatus recordLensFlareLens(GpuRecordContext& ctx, const GpuLensFlareLensDesc& desc, GpuLensFlareLens& out);

// Every grid traced at every wavelength of a lens, left on the device.
struct GpuLensFlareTrace {
    GpuBuffer header;
    GpuBuffer ghosts;
    // Wavelength w's ray of global vertex v at w * vertexTotal + v; ghost g's vertices start at its vertexOffset.
    GpuBuffer rays;
    // In grid order: where each grid's vertices and triangles start.
    std::vector<GpuLensFlareGhost> ghostRecords;
    // In grid order: each grid's GhostGrid::ghostIndex.
    std::vector<int> ghostIndices;
    uint32_t ghostCount = 0;
    uint32_t vertexTotal = 0;
    uint32_t triangleTotal = 0;
    uint32_t wavelengthCount = 0;
};

// Records the trace of each grid's DiscMesh vertices along direction, fStop setting the stop test of the
// preprocessing statistics (0 drops it). Refused for no grids, more vertices or triangles than uint32 counts, or rays
// past the device's storage buffer range. Nothing orders the trace against later dispatches.
GpuStatus recordLensFlareTrace(GpuRecordContext& ctx,
                               const GpuLensFlareLens& lens,
                               const std::vector<NATRON_NAMESPACE::LensFlareGhosts::GhostGrid>& grids,
                               const NATRON_NAMESPACE::Optics::Vec3& direction,
                               double fStop,
                               GpuLensFlareTrace& out);

// The preprocessing trace of every ghost's initial grid and its per-ghost statistics.
struct GpuLensFlarePreprocess {
    GpuLensFlareTrace trace;
    GpuBuffer triangleStats;
    GpuBuffer ghostStats;
    // Host-visible copy of ghostStats, valid once the context's work is done.
    GpuBuffer readback;
};

// Records the trace of grids at the lens's first wavelength, as LensFlareGhosts::measureGhost does at its
// wavelengthIndex, then the statistics and their copy to the host. The grids share their divisions; otherwise refused.
GpuStatus recordLensFlarePreprocess(GpuRecordContext& ctx,
                                    const GpuLensFlareLens& lens,
                                    const std::vector<NATRON_NAMESPACE::LensFlareGhosts::GhostGrid>& grids,
                                    const NATRON_NAMESPACE::Optics::Vec3& direction,
                                    double fStop,
                                    GpuLensFlarePreprocess& out);

// After the preprocessing's context was submitted and waited for: one GhostStats per grid, for
// LensFlareGhosts::selectGhosts. hasStopTriangles, which only initialGrid reads, stays false.
std::vector<NATRON_NAMESPACE::LensFlareGhosts::GhostStats> lensFlarePreprocessStats(const GpuLensFlarePreprocess& pre);

// The kept triangles of a trace, their weights and one draw command per ghost.
struct GpuLensFlareTriangles {
    GpuBuffer header;
    // Wavelength w's intensity of global triangle t at w * triangleTotal + t; ghost g's triangles start at its
    // triangleOffset, in DiscMesh::triangles() order.
    GpuBuffer intensities;
    // 1 per kept triangle.
    GpuBuffer kept;
    // Kept triangles per ghost.
    GpuBuffer counts;
    // Three global vertex indices per kept triangle; ghost g's start at 3 * triangleOffset, in no particular order.
    GpuBuffer indices;
    // One VkDrawIndexedIndirectCommand per ghost: its kept triangles, instanceCount instances, firstIndex
    // 3 * triangleOffset and vertexOffset 0.
    GpuBuffer commands;
    uint32_t instanceCount = 0;
};

// Records LensFlareGhosts::buildGhostMesh's triangle weights and housing cull over a trace, the compaction of the kept
// triangles and the draw commands. The trace must be ordered before this by a computeBarrier() when it was recorded
// on the same context; nothing orders this against later work.
GpuStatus recordLensFlareTriangles(GpuRecordContext& ctx,
                                   const GpuLensFlareTrace& trace,
                                   const NATRON_NAMESPACE::LensFlareGhosts::TriangleSettings& settings,
                                   uint32_t instanceCount,
                                   GpuLensFlareTriangles& out);

// LensFlareRaster::RasterSettings, which NatronGpu cannot include.
struct GpuLensFlareRasterSettings {
    NATRON_NAMESPACE::LensFlareGhosts::FilmFormat format;
    double sensorWidthMm = 36.;
    double pixelAspectRatio = 1.;
    double renderScale = 1.;
    // Pixels [windowX1, windowX2) x [windowY1, windowY2) at renderScale.
    int windowX1 = 0;
    int windowY1 = 0;
    int windowX2 = 0;
    int windowY2 = 0;
    double stopScale = 1.;
    int subWavelengths = 1;
    bool supersample = false;
    bool wireframe = false;
    // A GhostGrid::ghostIndex; -1 draws every ghost.
    int isolateGhost = -1;
};

// LensFlareRaster::sampleCount.
inline uint32_t
lensFlareSampleCount(uint32_t wavelengthCount, int subWavelengths)
{
    if (wavelengthCount <= 1) {
        return wavelengthCount;
    }
    return (wavelengthCount - 1) * (uint32_t)std::max(subWavelengths, 1) + 1;
}

// Mirrors RasterPass in Kernels/lensflare_raster.slang.
struct GpuLensFlareRasterPass {
    // The film map x = mapX[0] * mm + mapX[2], each factor carried as the float of it and the float of its remainder.
    float mapX[4] = {};
    float mapY[4] = {};
    float clipScale[2] = {};
    float stopScale = 1.f;
    uint32_t subWavelengths = 1;
    uint32_t imageWidth = 0;
    uint32_t imageHeight = 0;
    uint32_t slotBase = 0;
    uint32_t reserved = 0;
};
static_assert(sizeof(GpuLensFlareRasterPass) == 64);

// Mirrors DownsamplePass in Kernels/lensflare_downsample.slang.
struct GpuLensFlareDownsamplePass {
    uint32_t width = 0;
    uint32_t height = 0;
};

// The ghosts of a trace drawn over the window.
struct GpuLensFlareRaster {
    // At twice the window's size when supersampling.
    std::unique_ptr<GpuTexture> attachment;
    // The attachment's texels, when supersampling.
    GpuBuffer supersampled;
    // width x height RGBA floats, row windowY1 first; alpha is 0.
    GpuBuffer image;
    // Each light's sample weights and, without a ghost image, the empty one the draws bind.
    std::vector<GpuBuffer> colours;
    GpuBuffer noImage;
    uint32_t width = 0;
    uint32_t height = 0;
};

// Records LensFlareRaster::rasteriseGhosts of every ghost of trace with the weights of triangles: an indexed indirect
// draw of its commands into an RGBA32F attachment with additive blending, one instance per sample, and with
// supersampling a compute pass averaging each 2x2 block. colours holds one RGB weight per sample, as
// LensFlareRaster::sampleColours gives them, and triangles must have been recorded with that many instances. image,
// when not null, is the ghost aperture image of imageWidth x imageHeight floats. The trace and the triangles must be
// ordered before this by a computeBarrier() when recorded on the same context; out.image is visible to later
// dispatches and to the host once the work is done. Raster contexts only; refused without rasterFloatBlend.
GpuStatus recordLensFlareRaster(GpuRecordContext& ctx,
                                const GpuLensFlareTrace& trace,
                                const GpuLensFlareTriangles& triangles,
                                const GpuBuffer* image,
                                uint32_t imageWidth,
                                uint32_t imageHeight,
                                const std::vector<std::array<double, 3>>& colours,
                                const GpuLensFlareRasterSettings& settings,
                                GpuLensFlareRaster& out);

// One light of recordLensFlareRasterLights(): its trace, its triangles and their sample weights.
struct GpuLensFlareRasterLight {
    const GpuLensFlareTrace* trace = nullptr;
    const GpuLensFlareTriangles* triangles = nullptr;
    std::vector<std::array<double, 3>> colours;
};

// recordLensFlareRaster() of several lights into one attachment, in the order given, as LensFlare adds each light's
// ghosts into the same image. A light with no ghosts draws nothing, and no lights leave the image black. Every light
// must hold as many colours as its triangles have instances. Each light's ghosts are drawn a few per raster pass,
// with GpuRecordContext::chargeWork() after each pass, so that a stop can fall between command buffers of one image.
GpuStatus recordLensFlareRasterLights(GpuRecordContext& ctx,
                                      std::span<const GpuLensFlareRasterLight> lights,
                                      const GpuBuffer* image,
                                      uint32_t imageWidth,
                                      uint32_t imageHeight,
                                      const GpuLensFlareRasterSettings& settings,
                                      GpuLensFlareRaster& out);

// How many raster passes recordLensFlareRasterLights() has recorded in the process.
uint64_t lensFlareRasterPassCount();

// Mirrors OutputPass in Kernels/lensflare_output.slang.
struct GpuLensFlareOutputPass {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t offset = 0;
    uint32_t rowStride = 0;
    uint32_t channels = 7;
    uint32_t nComps = 4;
};

// Records the copy of image, width x height RGBA floats, into output, an RGB or RGBA image of nComps floats a pixel
// whose pixel (0, 0) of the copy starts at float offset and whose rows are rowStride floats apart, with LensFlare's
// finitePositive on each colour whose bit (1 red, 2 green, 4 blue) channels sets, 0 in every other colour and any
// alpha 0. image must be ordered before this by a computeBarrier() when written by a dispatch of the same context;
// nothing orders this against later work.
GpuStatus recordLensFlareOutput(GpuRecordContext& ctx,
                                const GpuBuffer& image,
                                uint32_t width,
                                uint32_t height,
                                const GpuBuffer& output,
                                uint32_t offset,
                                uint32_t rowStride,
                                uint32_t channels,
                                uint32_t nComps);

// Mirrors CentredPass in Kernels/lensflare_centred.slang.
struct GpuLensFlareCentredPass {
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t windowX1 = 0;
    int32_t windowY1 = 0;
    int32_t rectX1 = 0;
    int32_t rectY1 = 0;
    uint32_t size = 0;
    float renderScale = 1.f;
};

// Records into image, width x height RGBA floats over the window whose bottom-left pixel at renderScale is
// (windowX1, windowY1), the size x size floats of source, row 0 first, shown as grey with their bottom-left pixel at
// (rectX1, rectY1) at render scale 1: what LensFlare's CPU drawCentred writes, with alpha 0 and black where source
// does not reach. source must be ordered before this by a computeBarrier() when written by a dispatch of the same
// context; nothing orders this against later work.
GpuStatus recordLensFlareCentred(GpuRecordContext& ctx,
                                 const GpuBuffer& source,
                                 uint32_t size,
                                 int32_t rectX1,
                                 int32_t rectY1,
                                 double renderScale,
                                 int32_t windowX1,
                                 int32_t windowY1,
                                 uint32_t width,
                                 uint32_t height,
                                 const GpuBuffer& image);

// Mirrors ApertureImagePass in Kernels/lensflare_aperture.slang.
struct GpuLensFlareApertureImagePass {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t offset = 0;
    uint32_t rowStride = 0;
    uint32_t nComps = 1;
};

// Records the copy of channel 0 of width x height pixels of source into out as width x height floats with row 0 at
// the start, the layout recordAperture() reads an aperture image in. source holds nComps floats per pixel, its
// pixel (0, 0) of the copy at float offset and its rows rowStride floats apart. source must be ordered before this
// when written by the same context; nothing orders this against later work.
GpuStatus recordLensFlareApertureImage(GpuRecordContext& ctx,
                                       const GpuBuffer& source,
                                       uint32_t offset,
                                       uint32_t rowStride,
                                       uint32_t nComps,
                                       uint32_t width,
                                       uint32_t height,
                                       const GpuBuffer& out);

// LensFlareGhostImage::Settings past the aperture, which the caller turns into aperture tables, and its constants.
struct GpuLensFlareGhostImageSettings {
    // A power of two up to kGpuFftMaxSize.
    uint32_t resolution = 1024;
    double distance = 2.;
    double vignette = 0.1;
    double wavelengthMetres = 560e-9;
    double windowMetres = 0.1;
};

// Mirrors GhostImagePass in Kernels/lensflare_ghostimage.slang.
struct GpuLensFlareGhostImagePass {
    uint32_t size = 0;
    uint32_t tableWidth = 0;
    float margin = 0.f;
    float inner = 0.f;
};

// LensFlareGhostImage::fresnelIntensity's transfer by |frequency index| along x and y: (resolution / 2 + 1)^2
// interleaved complex values, rows along y, rounded to float as the CPU rounds them.
std::vector<float> lensFlareGhostImageTransfer(const GpuLensFlareGhostImageSettings& settings);

// Records LensFlareGhostImage::renderGhostImage into out, resolution x resolution floats: the aperture mask of
// apertureTables (Optics::buildApertureTables() for a resolution x resolution frame) with apertureImage as in
// recordAperture(), its forward FFT, the transfer, the inverse FFT, the squared magnitude over its maximum and the
// fade. The intermediates are scratch buffers of ctx's pool, which it needs. Refused for a resolution the GPU FFT
// rejects. Nothing orders this against later work.
GpuStatus recordLensFlareGhostImage(GpuRecordContext& ctx,
                                    std::span<const uint32_t> apertureTables,
                                    const GpuBuffer* apertureImage,
                                    const GpuLensFlareGhostImageSettings& settings,
                                    const GpuBuffer& out);

// Mirrors StarburstPass in Kernels/lensflare_starburst.slang.
struct GpuLensFlareStarburstPass {
    uint32_t size = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t sampleCount = 0;
    int32_t windowX1 = 0;
    int32_t windowY1 = 0;
    int32_t offsetX = 0;
    int32_t offsetY = 0;
    float fractionX = 0.f;
    float fractionY = 0.f;
    float mmX = 0.f;
    float mmY = 0.f;
    float invTexelMm = 0.f;
    float pixelTexelsX = 0.f;
    float pixelTexelsY = 0.f;
    float reachMm = 0.f;
    float band = 0.f;
    float blurPixels = 0.f;
    float maxAngle = 0.f;
    float bandStart = 0.f;
    float bandWidth = 0.f;
    float strataWidth = 0.f;
    float norm = 0.f;
    uint32_t entries = 0;
};
static_assert(sizeof(GpuLensFlareStarburstPass) == 96);

// LensFlareStarburst's constants, which NatronGpu cannot include; Tests/Native/NativeLensFlareGpu_Test.cpp checks
// that they match.
inline constexpr double kGpuLensFlareStarburstReferenceNm = 560.;
inline constexpr int kGpuLensFlareStarburstMaxSampleBits = 12;
inline constexpr double kGpuLensFlareStarburstVignetteBand = 0.25;
inline constexpr double kGpuLensFlareSpectralMinNm = 390.;
inline constexpr double kGpuLensFlareSpectralMaxNm = 730.;
inline constexpr uint32_t kGpuLensFlareStarburstEntries = (uint32_t)(kGpuLensFlareSpectralMaxNm - kGpuLensFlareSpectralMinNm) + 1;

// LensFlareStarburst::Texture on the device: the far field's summed-area table.
struct GpuLensFlareStarburstTexture {
    // (size + 1) x (size + 1) float pairs, row y at y * (size + 1): entry (x, y) sums the texels [0, x) x [0, y) as
    // a high part plus the float nearest what it leaves, which keeps the faint outer pattern a double table keeps.
    GpuBuffer integral;
    uint32_t size = 0;
    // LensFlareStarburst::apertureOpening() of the aperture.
    double opening = 1.;
};

// Records LensFlareStarburst::renderTexture into out: the aperture mask of apertureTables (Optics::buildApertureTables()
// for a resolution x resolution frame, at the light's position when parallax applies) with apertureImage as in
// recordAperture(), its forward FFT, the power spectrum |F|^2 / N^2, its fftshift, and the summed-area table, scanned
// along rows and then columns with one thread per line and error-free pair sums. out.integral is a buffer of its own,
// to be kept in a GpuLensFlareStarburstCache; the mask and the spectrum are scratch buffers of ctx's pool. Refused
// for a resolution the GPU FFT rejects or a table past the device's storage buffer range. Nothing orders this against
// later work.
GpuStatus recordLensFlareStarburstTexture(GpuRecordContext& ctx,
                                          std::span<const uint32_t> apertureTables,
                                          const GpuBuffer* apertureImage,
                                          uint32_t resolution,
                                          double opening,
                                          GpuLensFlareStarburstTexture& out);

// LensFlareStarburst::Sampler and Layout, which NatronGpu cannot include.
struct GpuLensFlareStarburstSettings {
    int sampleBits = 7;
    double scale = 1.;
    double blur = 0.;
    double rotation = 0.;
    double rotationWeight = 1.;
    double vignetting = 1.;
    double fNumber = 2.8;
    // Pixels [windowX1, windowX2) x [windowY1, windowY2).
    int windowX1 = 0;
    int windowY1 = 0;
    int windowX2 = 0;
    int windowY2 = 0;
    double lightX = 0.;
    double lightY = 0.;
    double mmPerPixelX = 0.;
    double mmPerPixelY = 0.;
    double renderScale = 1.;
};

// Records LensFlareStarburst::rasteriseStarburst of texture, adding into image, the window's width x height RGBA floats
// row windowY1 first, whose alpha is kept. colours holds kGpuLensFlareStarburstEntries colours, as
// LensFlareStarburst::spectrumTable gives them. Settings the CPU draws nothing for record nothing. Refused for a
// texture that was not recorded, colours of another length, an image smaller than the window, a window wider or taller
// than one dispatch, or a light too far off the window for its pixel offsets. The texture must be ordered before this
// by a computeBarrier() when it was recorded on the same context; nothing orders this against later work.
GpuStatus recordLensFlareStarburst(GpuRecordContext& ctx,
                                   const GpuLensFlareStarburstTexture& texture,
                                   std::span<const std::array<double, 3>> colours,
                                   const GpuLensFlareStarburstSettings& settings,
                                   const GpuBuffer& image);

// The most recently used device resources up to a count, keyed as the CPU's cache keys the same resource. Safe to call
// from several threads. Cleared before its device is destroyed.
template <typename T>
class GpuLensFlareCache {
public:
    explicit GpuLensFlareCache(size_t capacity = 4)
        : capacity_(std::max<size_t>(capacity, 1))
    {
    }

    // The resource of key, made the most recent; null on a miss.
    std::shared_ptr<const T> find(const std::vector<uint64_t>& key)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->key == key) {
                entries_.splice(entries_.begin(), entries_, it);
                ++hits_;
                return entries_.front().value;
            }
        }
        ++misses_;
        return nullptr;
    }

    // Adds or replaces the resource of key once the work that renders it is done, dropping the least recent past the
    // capacity.
    void insert(const std::vector<uint64_t>& key, std::shared_ptr<const T> value)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.remove_if([&](const Entry& e) { return e.key == key; });
        entries_.push_front(Entry { key, std::move(value) });
        while (entries_.size() > capacity_) {
            entries_.pop_back();
        }
    }

    size_t size() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_.size();
    }

    uint64_t hits() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return hits_;
    }

    uint64_t misses() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return misses_;
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
    }

private:
    struct Entry {
        std::vector<uint64_t> key;
        std::shared_ptr<const T> value;
    };

    mutable std::mutex mutex_;
    size_t capacity_;
    std::list<Entry> entries_;
    uint64_t hits_ = 0;
    uint64_t misses_ = 0;
};

// Ghost images keyed as LensFlareGhostImage::cacheKey keys them.
using GpuLensFlareGhostImageCache = GpuLensFlareCache<GpuBuffer>;
// Starburst textures keyed as LensFlareStarburst::cacheKey keys them.
using GpuLensFlareStarburstCache = GpuLensFlareCache<GpuLensFlareStarburstTexture>;

} // namespace gpu
