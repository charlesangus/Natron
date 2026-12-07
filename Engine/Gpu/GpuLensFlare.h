#pragma once

#include "GpuBuffer.h"
#include "GpuDevice.h"

#include "Engine/Nodes/Generator/LensFlareGhosts.h"
#include "Engine/Optics/Trace.h"

#include <cmath>
#include <cstdint>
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
// LensFlareGhosts::selectGhosts.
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
};

// Records LensFlareGhosts::buildGhostMesh's triangle weights and housing cull over a trace, the compaction of the kept
// triangles and the draw commands. The trace must be ordered before this by a computeBarrier() when it was recorded
// on the same context; nothing orders this against later work.
GpuStatus recordLensFlareTriangles(GpuRecordContext& ctx,
                                   const GpuLensFlareTrace& trace,
                                   const NATRON_NAMESPACE::LensFlareGhosts::TriangleSettings& settings,
                                   uint32_t instanceCount,
                                   GpuLensFlareTriangles& out);

} // namespace gpu
