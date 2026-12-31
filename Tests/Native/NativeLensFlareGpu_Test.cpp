/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QString>
#include <QThread>

#include "BaseTest.h"
#include "Gpu/GpuTestSelector.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CacheDeviceTier.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuPlacement.h"
#include "Engine/GpuRegionStrips.h"
#include "Engine/GpuRegionTask.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Nodes/Generator/LensFlare.h"
#include "Engine/Nodes/Generator/LensFlareGhostImage.h"
#include "Engine/Nodes/Generator/LensFlareGhosts.h"
#include "Engine/Nodes/Generator/LensFlareRaster.h"
#include "Engine/Nodes/Generator/LensFlareStarburst.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Optics/Aperture.h"
#include "Engine/Optics/Coating.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Spectral.h"
#include "Engine/Optics/Trace.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuLensFlare.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Gpu/GpuSizeClass.h"
#include "Engine/Gpu/GpuTransfer.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

using LensFlareGhosts::GhostGrid;
using Optics::Prescription;
using Optics::TraceResult;
using Optics::TraceSystem;
using Optics::Vec3;

const Optics::GlassCatalogue kNoCatalogue;
const char* const kLensArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kAsphericLenses[] = { "Nikon/Nikon 1 Nikkor 10mm f2.8", "Canon/Canon EF-M22mm f2 STM" };
const char* const kAnamorphicLenses[] = { "Panavision/c50-50mm-t2.3", "Atlas/orion-40mm-t2" };

constexpr double kPositionToleranceMm = 1e-4;
// The GPU traces a float32 copy of the lens and the ray, so a ray lands as far from the CPU's as a 2^-24 relative change
// of its start, its direction and each surface would move it, times a few dozen for the roundings of the steps between.
// That sensitivity is the CPU trace's own, and rays that leave the last surface nearly parallel to the image plane or
// cross a surface near total internal reflection magnify it a hundred million times: a 1e-4 mm bound fails them however
// the float trace is written. 128 roundings leaves about three times the worst seen over every built-in lens; most rays
// stay within a few microns, a fraction of a pixel of a 2K scan of a 36 mm frame.
constexpr double kFloatRoundings = 128.;
constexpr double kFloatEpsilon = 0x1p-24;
// The central difference step of the sensitivity, in mm of start position and in units of direction.
constexpr double kSensitivityStep = 1e-5;
constexpr double kReflectanceTolerance = 1e-3;
constexpr double kIntensityTolerance = 1e-5;
constexpr uint32_t kInstances = 4;

struct NamedLens {
    std::string id;
    Prescription lens;
};

std::vector<NamedLens>
parityLenses()
{
    std::vector<NamedLens> out;
    for (const std::string& id : Optics::builtinLensIds()) {
        NamedLens l { id, Prescription() };
        EXPECT_TRUE(Optics::builtinLens(id, &l.lens)) << id;
        out.push_back(l);
    }
    Optics::LensDatabase database(kLensArchive);
    for (const char* id : kAsphericLenses) {
        NamedLens l { id, Prescription() };
        std::string error;
        EXPECT_TRUE(database.prescription(id, &l.lens, &error)) << error;
        EXPECT_TRUE(l.lens.hasAspheres()) << id;
        out.push_back(l);
    }
    for (const char* id : kAnamorphicLenses) {
        NamedLens l { id, Prescription() };
        std::string error;
        EXPECT_TRUE(database.prescription(id, &l.lens, &error)) << error;
        EXPECT_TRUE(l.lens.isAnamorphic()) << id;
        out.push_back(l);
    }

    return out;
}

TraceSystem
makeSystem(const Prescription& lens, std::vector<double> wavelengths)
{
    TraceSystem system(lens, kNoCatalogue, std::string(), 0., std::move(wavelengths));
    system.setUseAspheric(true);
    system.setCoatings(Optics::generateCoatings(lens, 7, { 390., 730. }, { 1.2, 1.6 }));

    return system;
}

// A light two thirds of the way from the centre to the top-right corner of a full-frame 3:2 film.
Vec3
offAxis()
{
    const LensFlareGhosts::FilmFormat format { 0., 0., 1920., 1280. };

    return LensFlareGhosts::lightDirection(1600., 1067., format, 36., 50.);
}

// The grids preprocessGhosts measures, seeded at its preprocessing wavelength.
std::vector<GhostGrid>
initialGrids(const Prescription& lens, const Vec3& direction)
{
    const TraceSystem system = makeSystem(lens, { LensFlareGhosts::kPreprocessWavelengthNm });
    const std::vector<Optics::GhostPath> paths = Optics::enumerateGhosts(lens);
    const double fStop = LensFlareGhosts::PreprocessSettings().fStop;
    std::vector<GhostGrid> grids;
    for (size_t i = 0; i < paths.size(); ++i) {
        grids.push_back(LensFlareGhosts::initialGrid(system, paths[i], (int)i, direction, 0, fStop));
    }

    return grids;
}

bool
download(gpu::GpuRuntime& runtime, gpu::GpuBuffer& buffer, void* data, std::size_t bytes)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { data, bytes };
    gpu::GpuStatus s = runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

template <typename T>
bool
downloadAll(gpu::GpuRuntime& runtime, gpu::GpuBuffer& buffer, size_t count, std::vector<T>& out)
{
    out.assign(count, T {});

    return count == 0 || download(runtime, buffer, out.data(), count * sizeof(T));
}

// How far the CPU's traced ray moves on the image plane per mm of start position and per unit of direction: the most of
// the central differences along x and y that stay valid.
struct Sensitivity {
    double position = 0.;
    double direction = 0.;
};

Sensitivity
traceSensitivity(const TraceSystem& system,
                 const Optics::Ray& start,
                 const TraceResult& traced,
                 int wavelength,
                 const Optics::GhostPath& path)
{
    Sensitivity out;
    for (int axis = 0; axis < 2; ++axis) {
        for (const double step : { -kSensitivityStep, kSensitivityStep }) {
            for (const bool alongDirection : { false, true }) {
                Optics::Ray moved = start;
                Vec3& v = alongDirection ? moved.direction : moved.position;
                (axis == 0 ? v.x : v.y) += step;
                const TraceResult r = system.traceGhost(moved, wavelength, path.bounce1, path.bounce2);
                if (!r.valid) {
                    continue;
                }
                const double rate = std::hypot(r.ray.position.x - traced.ray.position.x,
                                               r.ray.position.y - traced.ray.position.y)
                    / kSensitivityStep;
                double& worst = alongDirection ? out.direction : out.position;
                worst = std::max(worst, rate);
            }
        }
    }

    return out;
}

// Whether the CPU's own trace changes validity when the start moves by the float trace's rounding budget: kFloatRoundings
// float ulps of the grid radius in position, or of a unit in direction. Such a ray meets a validity boundary, such as
// total internal reflection with k a few 1e-7 from zero, closer than float32 resolves, so the GPU may classify it
// either way.
bool
nearValidityBoundary(const TraceSystem& system,
                     const Optics::Ray& start,
                     double radius,
                     bool valid,
                     int wavelength,
                     const Optics::GhostPath& path)
{
    const double positionStep = kFloatRoundings * kFloatEpsilon * radius;
    const double directionStep = kFloatRoundings * kFloatEpsilon;
    for (int axis = 0; axis < 2; ++axis) {
        for (const double sign : { -1., 1. }) {
            for (const bool alongDirection : { false, true }) {
                Optics::Ray moved = start;
                Vec3& v = alongDirection ? moved.direction : moved.position;
                (axis == 0 ? v.x : v.y) += sign * (alongDirection ? directionStep : positionStep);
                if (system.traceGhost(moved, wavelength, path.bounce1, path.bounce2).valid != valid) {
                    return true;
                }
            }
        }
    }

    return false;
}

TraceResult
asTraceResult(const gpu::GpuLensFlareRay& ray)
{
    TraceResult r;
    r.valid = ray.valid != 0;
    r.ray.position = Vec3 { ray.x, ray.y, 0. };
    r.ray.direction = Vec3 { ray.dx, ray.dy, ray.dz };
    r.rrel = ray.rrel;
    r.reflectance = ray.reflectance;
    r.stopX = ray.stopX;
    r.stopY = ray.stopY;

    return r;
}

// hadGrids is false when the lens has no ghost grid to compare.
void
expectTracedPositions(gpu::GpuRuntime& vk, const NamedLens& named, bool* hadGrids)
{
    SCOPED_TRACE(named.id);
    const Vec3 direction = offAxis();
    const TraceSystem system = makeSystem(named.lens, Optics::sampleWavelengths(3));
    const std::vector<GhostGrid> grids = initialGrids(named.lens, direction);
    *hadGrids = !grids.empty();
    if (grids.empty()) {
        return;
    }
    gpu::GpuLensFlareLensDesc desc;
    std::string why;
    ASSERT_TRUE(gpu::describeLensFlareLens(system, desc, &why)) << why;

    std::unique_ptr<gpu::GpuRecordContext> context;
    ASSERT_TRUE(bool(vk.newRecordContext(context)));
    gpu::GpuLensFlareLens lens;
    gpu::GpuStatus s = gpu::recordLensFlareLens(*context, desc, lens);
    ASSERT_TRUE(bool(s)) << s.message;
    gpu::GpuLensFlareTrace trace;
    s = gpu::recordLensFlareTrace(*context, lens, grids, direction, trace);
    ASSERT_TRUE(bool(s)) << s.message;
    s = context->submitAndWait();
    ASSERT_TRUE(bool(s)) << s.message;
    context.reset();

    std::vector<gpu::GpuLensFlareRay> rays;
    ASSERT_TRUE(downloadAll(vk, trace.rays, (size_t)trace.vertexTotal * trace.wavelengthCount, rays));

    size_t compared = 0;
    size_t validityMismatches = 0;
    size_t boundaryMismatches = 0;
    size_t positionMismatches = 0;
    size_t reflectanceMismatches = 0;
    double worstPosition = 0.;
    double worstPositionShare = 0.;
    double worstReflectance = 0.;
    int reported = 0;
    for (size_t g = 0; g < grids.size(); ++g) {
        for (int w = 0; w < (int)system.wavelengths().size(); ++w) {
            const std::vector<TraceResult> cpu = LensFlareGhosts::traceGrid(system, grids[g], direction, w);
            const std::vector<Optics::Ray> starts = LensFlareGhosts::gridRays(system, grids[g], direction);
            for (size_t v = 0; v < cpu.size(); ++v) {
                const gpu::GpuLensFlareRay& gpuRay
                    = rays[(size_t)w * trace.vertexTotal + trace.ghostRecords[g].vertexOffset + v];
                const std::string where = "ghost " + std::to_string(g) + " (" + std::to_string(grids[g].path.bounce1)
                    + ", " + std::to_string(grids[g].path.bounce2) + ") wavelength " + std::to_string(w) + " vertex "
                    + std::to_string(v);
                if (cpu[v].valid != (gpuRay.valid != 0)) {
                    if (nearValidityBoundary(system, starts[v], grids[g].radius, cpu[v].valid, w, grids[g].path)) {
                        ++boundaryMismatches;
                        continue;
                    }
                    ++validityMismatches;
                    if (reported++ < 10) {
                        ADD_FAILURE() << where << ": the CPU ray is " << (cpu[v].valid ? "valid" : "invalid")
                                      << ", the GPU ray is not";
                    }
                    continue;
                }
                if (!cpu[v].valid) {
                    continue;
                }
                ++compared;
                const double position
                    = std::hypot(gpuRay.x - cpu[v].ray.position.x, gpuRay.y - cpu[v].ray.position.y);
                const Sensitivity sensitivity = traceSensitivity(system, starts[v], cpu[v], w, grids[g].path);
                const double tolerance = std::max(
                    kPositionToleranceMm,
                    kFloatRoundings * kFloatEpsilon
                        * (grids[g].radius * sensitivity.position + sensitivity.direction));
                worstPosition = std::max(worstPosition, position);
                worstPositionShare = std::max(worstPositionShare, position / tolerance);
                if (!(position <= tolerance)) {
                    ++positionMismatches;
                    if (reported++ < 10) {
                        ADD_FAILURE() << where << ": CPU (" << cpu[v].ray.position.x << ", " << cpu[v].ray.position.y
                                      << "), GPU (" << gpuRay.x << ", " << gpuRay.y << "), tolerance " << tolerance
                                      << " mm";
                    }
                }
                if (std::isfinite(cpu[v].reflectance)) {
                    const double scale = std::max(std::fabs(cpu[v].reflectance), 1e-9);
                    const double reflectance = std::fabs(gpuRay.reflectance - cpu[v].reflectance) / scale;
                    worstReflectance = std::max(worstReflectance, reflectance);
                    if (!(reflectance <= kReflectanceTolerance)) {
                        ++reflectanceMismatches;
                        if (reported++ < 10) {
                            ADD_FAILURE() << where << ": CPU reflectance " << cpu[v].reflectance << ", GPU "
                                          << gpuRay.reflectance;
                        }
                    }
                }
            }
        }
    }
    EXPECT_EQ(validityMismatches, (size_t)0);
    EXPECT_EQ(positionMismatches, (size_t)0);
    EXPECT_EQ(reflectanceMismatches, (size_t)0);
    EXPECT_GT(compared, (size_t)0);
    std::printf("[  PARITY  ] %s: %zu rays, worst position %.3g mm, worst position %.3g of its tolerance, worst "
                "reflectance %.3g relative, %zu validity flips at a boundary\n",
                named.id.c_str(), compared, worstPosition, worstPositionShare, worstReflectance, boundaryMismatches);
}

// dgauss50 with one surface made toroidal at the same y-z curvature, a y^4 term and the given axis distance; the archive
// has no toroidal lens.
NamedLens
toroidalLens(int surface, double rotationRadius)
{
    NamedLens l { "dgauss50 toroidal surface " + std::to_string(surface) + " R " + std::to_string(rotationRadius),
                  Prescription() };
    EXPECT_TRUE(Optics::builtinLens("dgauss50", &l.lens));
    Optics::Surface& s = l.lens.surfaces[(size_t)surface];
    s.type = Optics::SurfaceType::Toroidal;
    s.rotationRadius = rotationRadius;
    s.coefficients = { 2e-6 };

    return l;
}

} // namespace

TEST(LensFlareGpu, TracedPositionsMatchTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (const NamedLens& named : parityLenses()) {
        bool hadGrids = false;
        expectTracedPositions(runtime->runtime(), named, &hadGrids);
        if (!hadGrids) {
            EXPECT_FALSE(named.lens.isAnamorphic()) << named.id << " has no ghost grid";
        }
    }
}

TEST(LensFlareGpu, ToroidalTracedPositionsMatchTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (const NamedLens& named : { toroidalLens(0, 35.), toroidalLens(1, 0.) }) {
        ASSERT_TRUE(named.lens.isAnamorphic());
        bool hadGrids = false;
        expectTracedPositions(runtime->runtime(), named, &hadGrids);
        EXPECT_TRUE(hadGrids) << named.id << " has no ghost grid";
    }
}

namespace {

void
expectTriangleWeights(gpu::GpuRuntime& vk, const std::string& id, const Prescription& defaultLens)
{
    SCOPED_TRACE(id);
    const Vec3 direction = offAxis();
    const TraceSystem single = makeSystem(defaultLens, { LensFlareGhosts::kPreprocessWavelengthNm });
    std::vector<GhostGrid> grids;
    ASSERT_TRUE(LensFlareGhosts::preprocessGhosts(
        single, 0, direction, LensFlareGhosts::PreprocessSettings(), 4, std::function<bool()>(), &grids));
    ASSERT_FALSE(grids.empty());
    const TraceSystem spectral = makeSystem(defaultLens, Optics::sampleWavelengths(3));
    const LensFlareGhosts::TriangleSettings settings;

    gpu::GpuLensFlareLensDesc desc;
    std::string why;
    ASSERT_TRUE(gpu::describeLensFlareLens(spectral, desc, &why)) << why;
    std::unique_ptr<gpu::GpuRecordContext> context;
    ASSERT_TRUE(bool(vk.newRecordContext(context)));
    gpu::GpuLensFlareLens lens;
    gpu::GpuStatus s = gpu::recordLensFlareLens(*context, desc, lens);
    ASSERT_TRUE(bool(s)) << s.message;
    gpu::GpuLensFlareTrace trace;
    s = gpu::recordLensFlareTrace(*context, lens, grids, direction, trace);
    ASSERT_TRUE(bool(s)) << s.message;
    context->computeBarrier();
    gpu::GpuLensFlareTriangles triangles;
    s = gpu::recordLensFlareTriangles(*context, trace, settings, kInstances, triangles);
    ASSERT_TRUE(bool(s)) << s.message;
    s = context->submitAndWait();
    ASSERT_TRUE(bool(s)) << s.message;
    context.reset();

    const size_t wavelengths = trace.wavelengthCount;
    std::vector<gpu::GpuLensFlareRay> rays;
    std::vector<float> intensities;
    std::vector<uint32_t> kept;
    std::vector<uint32_t> counts;
    std::vector<uint32_t> indices;
    std::vector<uint32_t> commands;
    ASSERT_TRUE(downloadAll(vk, trace.rays, (size_t)trace.vertexTotal * wavelengths, rays));
    ASSERT_TRUE(downloadAll(vk, triangles.intensities, (size_t)trace.triangleTotal * wavelengths, intensities));
    ASSERT_TRUE(downloadAll(vk, triangles.kept, trace.triangleTotal, kept));
    ASSERT_TRUE(downloadAll(vk, triangles.counts, trace.ghostCount, counts));
    ASSERT_TRUE(downloadAll(vk, triangles.indices, 3 * (size_t)trace.triangleTotal, indices));
    ASSERT_TRUE(downloadAll(vk, triangles.commands, 5 * (size_t)trace.ghostCount, commands));
    std::vector<uint32_t> orientations;
    ASSERT_TRUE(downloadAll(vk, triangles.orientations, trace.vertexTotal, orientations));

    size_t survivors = 0;
    size_t weighed = 0;
    size_t oriented = 0;
    size_t orientationMismatches = 0;
    for (size_t g = 0; g < grids.size(); ++g) {
        SCOPED_TRACE("ghost " + std::to_string(grids[g].ghostIndex));
        const GhostGrid& grid = grids[g];
        const gpu::GpuLensFlareGhost& record = trace.ghostRecords[g];
        const size_t vertexCount = (size_t)LensFlareGhosts::DiscMesh::vertexCount(grid.divisions);
        const std::vector<std::array<int, 3>> mesh = LensFlareGhosts::DiscMesh::triangles(grid.divisions);

        std::vector<std::vector<TraceResult>> cpuRays(wavelengths);
        std::vector<std::vector<TraceResult>> gpuRays(wavelengths);
        for (size_t w = 0; w < wavelengths; ++w) {
            cpuRays[w] = LensFlareGhosts::traceGrid(spectral, grid, direction, (int)w);
            for (size_t v = 0; v < vertexCount; ++v) {
                gpuRays[w].push_back(asTraceResult(rays[w * trace.vertexTotal + record.vertexOffset + v]));
            }
        }
        const LensFlareGhosts::GhostMesh cpuMesh = LensFlareGhosts::buildGhostMesh(grid, cpuRays, settings);
        const LensFlareGhosts::GhostMesh onGpuRays = LensFlareGhosts::buildGhostMesh(grid, gpuRays, settings);

        EXPECT_EQ(cpuMesh.indices.size() / 3, (size_t)counts[g]);
        survivors += counts[g];

        ASSERT_EQ(onGpuRays.orientations.size(), vertexCount);
        for (size_t v = 0; v < vertexCount; ++v) {
            oriented += onGpuRays.orientations[v] != 0u;
            orientationMismatches += onGpuRays.orientations[v] != orientations[record.vertexOffset + v];
        }

        EXPECT_EQ(commands[5 * g], 3 * counts[g]);
        EXPECT_EQ(commands[5 * g + 1], kInstances);
        EXPECT_EQ(commands[5 * g + 2], 3 * record.triangleOffset);
        EXPECT_EQ(commands[5 * g + 3], 0u);
        EXPECT_EQ(commands[5 * g + 4], 0u);

        std::set<std::array<uint32_t, 3>> expected;
        for (size_t i = 0; i + 2 < onGpuRays.indices.size(); i += 3) {
            expected.insert({ record.vertexOffset + (uint32_t)onGpuRays.indices[i],
                              record.vertexOffset + (uint32_t)onGpuRays.indices[i + 1],
                              record.vertexOffset + (uint32_t)onGpuRays.indices[i + 2] });
        }
        std::set<std::array<uint32_t, 3>> compacted;
        for (uint32_t k = 0; k < counts[g] && 3 * (size_t)(record.triangleOffset + k) + 2 < indices.size(); ++k) {
            const size_t first = 3 * (size_t)(record.triangleOffset + k);
            compacted.insert({ indices[first], indices[first + 1], indices[first + 2] });
        }
        EXPECT_EQ(compacted.size(), (size_t)counts[g]);
        EXPECT_TRUE(expected == compacted) << expected.size() << " triangles kept on the GPU's rays, " << compacted.size()
                                           << " compacted";

        const double originalArea = LensFlareGhosts::DiscMesh::triangleArea(grid.radius, grid.divisions);
        std::vector<char> keptOnGpuRays(mesh.size(), 0);
        {
            std::set<std::array<int, 3>> keptTriangles;
            for (size_t i = 0; i + 2 < onGpuRays.indices.size(); i += 3) {
                keptTriangles.insert({ onGpuRays.indices[i], onGpuRays.indices[i + 1], onGpuRays.indices[i + 2] });
            }
            for (size_t t = 0; t < mesh.size(); ++t) {
                keptOnGpuRays[t] = keptTriangles.count(mesh[t]) ? 1 : 0;
            }
        }
        for (size_t t = 0; t < mesh.size(); ++t) {
            EXPECT_EQ((uint32_t)keptOnGpuRays[t], kept[record.triangleOffset + t]) << "triangle " << t;
            if (!keptOnGpuRays[t]) {
                continue;
            }
            for (size_t w = 0; w < wavelengths; ++w) {
                const TraceResult& a = gpuRays[w][mesh[t][0]];
                const TraceResult& b = gpuRays[w][mesh[t][1]];
                const TraceResult& c = gpuRays[w][mesh[t][2]];
                const LensFlareGhosts::Vec2 pa { a.ray.position.x, a.ray.position.y };
                const LensFlareGhosts::Vec2 pb { b.ray.position.x, b.ray.position.y };
                const LensFlareGhosts::Vec2 pc { c.ray.position.x, c.ray.position.y };
                const double cpu = LensFlareGhosts::triangleIntensity(pa, pb, pc, originalArea, settings);
                const double onGpu = intensities[w * trace.triangleTotal + record.triangleOffset + t];
                // Where the sliver fade is near zero its smoothstep turns the area's rounding into a large relative
                // error of a negligible weight, so the bound also scales with the unfaded weight.
                const double area = std::fabs((pa.x - pb.x) * (pc.y - pa.y) - (pa.y - pb.y) * (pc.x - pa.x)) / 2.;
                const double unfaded = originalArea / std::max(area, settings.minArea * originalArea);
                EXPECT_LE(std::fabs(onGpu - cpu), kIntensityTolerance * (std::fabs(cpu) + 0.1 * unfaded))
                    << "triangle " << t << " wavelength " << w << ": CPU " << cpu << ", GPU " << onGpu;
                ++weighed;
            }
        }
    }
    EXPECT_GT(survivors, (size_t)0);
    EXPECT_GT(oriented, (size_t)0);
    // A triangle at the edge of triangleHealthy can fall either side of it in float.
    EXPECT_LE(orientationMismatches, oriented / 100 + 2) << oriented << " vertices oriented";
    std::printf("[  PARITY  ] %s: %zu ghosts, %zu kept triangles, %zu weights compared, %zu of %zu orientations differ\n",
                id.c_str(), grids.size(), survivors, weighed, orientationMismatches, oriented);
}

} // namespace

TEST(LensFlareGpu, TriangleWeightsMatchTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    Prescription defaultLens;
    ASSERT_TRUE(Optics::builtinLens("dgauss50", &defaultLens));
    expectTriangleWeights(vk, "dgauss50", defaultLens);
    Optics::LensDatabase database(kLensArchive);
    for (const char* id : kAnamorphicLenses) {
        Prescription lens;
        std::string error;
        ASSERT_TRUE(database.prescription(id, &lens, &error)) << error;
        ASSERT_TRUE(lens.isAnamorphic()) << id;
        expectTriangleWeights(vk, id, lens);
    }
}

namespace {

// The raster's tolerances: a pixel within this fraction of the CPU image's peak, the image's sum within kRasterEnergy.
constexpr double kRasterPixel = 1e-3;
constexpr double kRasterEnergy = 0.005;
// The wireframe's quads match LensFlareRaster's lines only where their snapped ends cross the same pixel centres.
constexpr double kWireframeEnergy = 0.05;
constexpr int kRasterSubWavelengths = 2;
constexpr int kGhostImageSize = 64;

struct RasterCase {
    const char* name = "";
    Vec3 direction { 0., 0., 1. };
    bool supersample = false;
    bool wireframe = false;
    bool isolate = false;
    bool ghostImage = false;
    // A lens of the archive in place of dgauss50.
    const char* lensId = nullptr;
    int maxDivisions = LensFlareGhosts::PreprocessSettings().maxDivisions;
    // RasterSettings::lightSize, in radians.
    double lightSize = 0.;
};

// A smooth ring that dims towards the edge, so the lookup's bilinear weights all show.
std::vector<float>
syntheticGhostImage()
{
    std::vector<float> pixels((size_t)kGhostImageSize * kGhostImageSize);
    for (int y = 0; y < kGhostImageSize; ++y) {
        for (int x = 0; x < kGhostImageSize; ++x) {
            const double u = (x + 0.5) / kGhostImageSize * 2. - 1.;
            const double v = (y + 0.5) / kGhostImageSize * 2. - 1.;
            const double r = std::hypot(u, v);
            pixels[(size_t)y * kGhostImageSize + x] = (float)(r < 1. ? 0.25 + 0.75 * std::cos(3. * r) * std::cos(3. * r) * (1. - r) : 0.);
        }
    }

    return pixels;
}

// The GPU raster of a lens's ghosts against LensFlareRaster::rasteriseGhosts of meshes built from the GPU's
// own traced rays: float32 tracing moves grazing rays by more than a pixel (see kFloatRoundings), which the raster
// tolerance is not meant to absorb.
void
expectRasterParity(gpu::GpuRuntime& vk, const RasterCase& c)
{
    SCOPED_TRACE(c.name);
    Prescription defaultLens;
    if (c.lensId) {
        std::string error;
        ASSERT_TRUE(Optics::LensDatabase(kLensArchive).prescription(c.lensId, &defaultLens, &error)) << error;
    } else {
        ASSERT_TRUE(Optics::builtinLens("dgauss50", &defaultLens));
    }
    const TraceSystem single = makeSystem(defaultLens, { LensFlareGhosts::kPreprocessWavelengthNm });
    std::vector<GhostGrid> grids;
    LensFlareGhosts::PreprocessSettings preprocess;
    preprocess.maxDivisions = c.maxDivisions;
    preprocess.minDivisions = std::min(preprocess.minDivisions, c.maxDivisions);
    ASSERT_TRUE(LensFlareGhosts::preprocessGhosts(single, 0, c.direction, preprocess, 4, std::function<bool()>(), &grids));
    ASSERT_FALSE(grids.empty());
    const std::vector<double> traced = Optics::sampleWavelengths(3);
    const TraceSystem spectral = makeSystem(defaultLens, traced);
    const LensFlareGhosts::TriangleSettings triangleSettings;

    std::vector<Optics::Rgb> colours;
    std::string error;
    ASSERT_TRUE(LensFlareRaster::sampleColours(traced, kRasterSubWavelengths, "D65", Optics::kXyzD65ToRec709,
                                               Optics::SpectralWhite::Physical, { 1., 1., 1. }, 1., &colours, &error))
        << error;

    LensFlareRaster::RasterSettings cpuSettings;
    cpuSettings.format = LensFlareGhosts::FilmFormat { 0., 0., 1920., 1280. };
    cpuSettings.sensorWidthMm = 36.;
    cpuSettings.renderScale = 0.5;
    cpuSettings.window = LensFlareRaster::PixelWindow { 0, 0, 960, 640 };
    cpuSettings.stopScale = 1.25;
    cpuSettings.subWavelengths = kRasterSubWavelengths;
    cpuSettings.supersample = c.supersample;
    cpuSettings.wireframe = c.wireframe;
    cpuSettings.lightSize = c.lightSize;
    if (c.isolate) {
        cpuSettings.isolateGhost = std::max_element(grids.begin(), grids.end(), [](const GhostGrid& a, const GhostGrid& b) {
                                       return a.meanIntensity < b.meanIntensity;
                                   })->ghostIndex;
    }
    gpu::GpuLensFlareRasterSettings gpuSettings;
    gpuSettings.format = cpuSettings.format;
    gpuSettings.sensorWidthMm = cpuSettings.sensorWidthMm;
    gpuSettings.pixelAspectRatio = cpuSettings.pixelAspectRatio;
    gpuSettings.renderScale = cpuSettings.renderScale;
    gpuSettings.windowX1 = cpuSettings.window.x1;
    gpuSettings.windowY1 = cpuSettings.window.y1;
    gpuSettings.windowX2 = cpuSettings.window.x2;
    gpuSettings.windowY2 = cpuSettings.window.y2;
    gpuSettings.stopScale = cpuSettings.stopScale;
    gpuSettings.subWavelengths = cpuSettings.subWavelengths;
    gpuSettings.supersample = cpuSettings.supersample;
    gpuSettings.wireframe = cpuSettings.wireframe;
    gpuSettings.isolateGhost = cpuSettings.isolateGhost;
    gpuSettings.lightSize = cpuSettings.lightSize;
    const uint32_t samples = gpu::lensFlareSampleCount((uint32_t)traced.size(), kRasterSubWavelengths);
    ASSERT_EQ((size_t)samples, colours.size());

    const std::vector<float> ghostImage = c.ghostImage ? syntheticGhostImage() : std::vector<float>();

    gpu::GpuLensFlareLensDesc desc;
    std::string why;
    ASSERT_TRUE(gpu::describeLensFlareLens(spectral, desc, &why)) << why;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus s = gpu::GpuRecordContext::createRaster(vk.registry(), context, &vk.pool(), &vk.pipelines());
    ASSERT_TRUE(bool(s)) << s.message;
    gpu::GpuBuffer imageBuffer;
    if (c.ghostImage) {
        const std::span<const std::byte> bytes = std::as_bytes(std::span(ghostImage));
        s = gpu::GpuBuffer::createDeviceLocal(vk.device(), bytes.size(), gpu::kGpuBufferDefaultUsage, imageBuffer);
        ASSERT_TRUE(bool(s)) << s.message;
        s = context->updateBuffer(imageBuffer, 0, bytes);
        ASSERT_TRUE(bool(s)) << s.message;
    }
    gpu::GpuLensFlareLens lens;
    s = gpu::recordLensFlareLens(*context, desc, lens);
    ASSERT_TRUE(bool(s)) << s.message;
    gpu::GpuLensFlareTrace trace;
    s = gpu::recordLensFlareTrace(*context, lens, grids, c.direction, trace);
    ASSERT_TRUE(bool(s)) << s.message;
    context->computeBarrier();
    gpu::GpuLensFlareTriangles triangles;
    s = gpu::recordLensFlareTriangles(*context, trace, triangleSettings, samples, triangles);
    ASSERT_TRUE(bool(s)) << s.message;
    context->computeBarrier();
    std::vector<std::array<double, 3>> gpuColours(colours.begin(), colours.end());
    gpu::GpuLensFlareRaster raster;
    s = gpu::recordLensFlareRaster(*context, trace, triangles, c.ghostImage ? &imageBuffer : nullptr, kGhostImageSize,
                                   kGhostImageSize, gpuColours, gpuSettings, raster);
    ASSERT_TRUE(bool(s)) << s.message;
    s = context->submitAndWait();
    ASSERT_TRUE(bool(s)) << s.message;
    context.reset();

    const size_t width = (size_t)cpuSettings.window.width();
    const size_t height = (size_t)cpuSettings.window.height();
    ASSERT_EQ(raster.width, width);
    ASSERT_EQ(raster.height, height);
    std::vector<float> onGpu;
    ASSERT_TRUE(downloadAll(vk, raster.image, width * height * 4, onGpu));
    std::vector<gpu::GpuLensFlareRay> rays;
    ASSERT_TRUE(downloadAll(vk, trace.rays, (size_t)trace.vertexTotal * trace.wavelengthCount, rays));

    std::vector<LensFlareGhosts::GhostMesh> meshes;
    for (size_t g = 0; g < grids.size(); ++g) {
        const size_t vertexCount = (size_t)LensFlareGhosts::DiscMesh::vertexCount(grids[g].divisions);
        std::vector<std::vector<TraceResult>> gpuRays(trace.wavelengthCount);
        for (size_t w = 0; w < trace.wavelengthCount; ++w) {
            for (size_t v = 0; v < vertexCount; ++v) {
                gpuRays[w].push_back(asTraceResult(rays[w * trace.vertexTotal + trace.ghostRecords[g].vertexOffset + v]));
            }
        }
        meshes.push_back(LensFlareGhosts::buildGhostMesh(grids[g], gpuRays, triangleSettings));
    }
    LensFlareRaster::GhostImage cpuImage;
    if (c.ghostImage) {
        cpuImage = LensFlareRaster::GhostImage { ghostImage.data(), kGhostImageSize, kGhostImageSize };
    }
    std::vector<float> cpu(width * height * 3, 0.f);
    ASSERT_TRUE(LensFlareRaster::rasteriseGhosts(meshes, cpuImage, colours, cpuSettings, 4, std::function<bool()>(),
                                                 cpu.data()));

    double peak = 0.;
    double cpuEnergy = 0.;
    double gpuEnergy = 0.;
    for (size_t p = 0; p < width * height; ++p) {
        for (size_t channel = 0; channel < 3; ++channel) {
            peak = std::max(peak, std::fabs((double)cpu[3 * p + channel]));
            cpuEnergy += cpu[3 * p + channel];
            gpuEnergy += onGpu[4 * p + channel];
        }
    }
    ASSERT_GT(peak, 0.);
    const double energyError = std::fabs(gpuEnergy - cpuEnergy) / std::fabs(cpuEnergy);
    EXPECT_LE(energyError, c.wireframe ? kWireframeEnergy : kRasterEnergy)
        << "CPU energy " << cpuEnergy << ", GPU " << gpuEnergy;
    double worst = 0.;
    size_t worstPixel = 0;
    for (size_t p = 0; p < width * height; ++p) {
        for (size_t channel = 0; channel < 3; ++channel) {
            const double d = std::fabs((double)onGpu[4 * p + channel] - (double)cpu[3 * p + channel]);
            if (d > worst) {
                worst = d;
                worstPixel = p;
            }
        }
    }
    if (!c.wireframe) {
        EXPECT_LE(worst, kRasterPixel * peak) << "pixel (" << worstPixel % width << ", " << worstPixel / width
                                              << "): CPU " << cpu[3 * worstPixel] << ", GPU " << onGpu[4 * worstPixel];
    }
    std::printf("[  PARITY  ] raster %s: %zu ghosts, peak %.6g, worst pixel %.3g of the peak, energy %.3g\n", c.name,
                grids.size(), peak, worst / peak, energyError);
}

bool
canBlendFloat(gpu::GpuRuntime& vk)
{
    if (!vk.device().info().rasterFloatBlend) {
        reportNoGpu("the device cannot blend float colour attachments");
        return false;
    }

    return true;
}

} // namespace

TEST(LensFlareGpu, RasterMatchesTheCpuOnAxis)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime) || !canBlendFloat(runtime->runtime())) {
        return;
    }
    RasterCase c;
    c.name = "on axis with a ghost image";
    c.ghostImage = true;
    expectRasterParity(runtime->runtime(), c);
}

TEST(LensFlareGpu, RasterMatchesTheCpuOffAxis)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime) || !canBlendFloat(runtime->runtime())) {
        return;
    }
    RasterCase c;
    c.name = "off axis";
    c.direction = offAxis();
    expectRasterParity(runtime->runtime(), c);
}

TEST(LensFlareGpu, RasterMatchesTheCpuForAnAnamorphicLens)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime) || !canBlendFloat(runtime->runtime())) {
        return;
    }
    RasterCase c;
    c.name = "anamorphic off axis";
    c.direction = offAxis();
    c.lensId = "Panavision/c50-50mm-t2.3";
    c.maxDivisions = 16;
    expectRasterParity(runtime->runtime(), c);
}

TEST(LensFlareGpu, RasterMatchesTheCpuForAnAnamorphicLensWithALightSize)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime) || !canBlendFloat(runtime->runtime())) {
        return;
    }
    RasterCase c;
    c.name = "anamorphic off axis, light size 0.25 degrees";
    c.direction = offAxis();
    c.lensId = "Panavision/c50-50mm-t2.3";
    c.maxDivisions = 16;
    c.lightSize = 0.25 * std::numbers::pi / 180.;
    expectRasterParity(runtime->runtime(), c);
}

TEST(LensFlareGpu, RasterMatchesTheCpuSupersampled)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime) || !canBlendFloat(runtime->runtime())) {
        return;
    }
    RasterCase c;
    c.name = "supersampled";
    c.direction = offAxis();
    c.supersample = true;
    expectRasterParity(runtime->runtime(), c);
}

TEST(LensFlareGpu, RasterMatchesTheCpuForAnIsolatedGhost)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime) || !canBlendFloat(runtime->runtime())) {
        return;
    }
    RasterCase c;
    c.name = "isolated ghost";
    c.direction = offAxis();
    c.isolate = true;
    c.ghostImage = true;
    expectRasterParity(runtime->runtime(), c);
}

TEST(LensFlareGpu, WireframeMatchesTheCpuEnergy)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime) || !canBlendFloat(runtime->runtime())) {
        return;
    }
    RasterCase c;
    c.name = "wireframe";
    c.direction = offAxis();
    c.wireframe = true;
    expectRasterParity(runtime->runtime(), c);
}

TEST(LensFlareGpu, GhostImageMatchesTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    LensFlareGhostImage::Settings cpuSettings;
    cpuSettings.resolution = 1024;
    std::vector<float> cpu;
    ASSERT_TRUE(LensFlareGhostImage::renderGhostImage(cpuSettings, 4, std::function<bool()>(), &cpu));

    gpu::GpuLensFlareGhostImageSettings settings;
    settings.resolution = (uint32_t)cpuSettings.resolution;
    settings.distance = cpuSettings.distance;
    settings.vignette = cpuSettings.vignette;
    settings.wavelengthMetres = LensFlareGhostImage::kWavelengthMetres;
    settings.windowMetres = LensFlareGhostImage::kWindowMetres;
    Optics::ApertureFrame frame;
    frame.width = cpuSettings.resolution;
    frame.height = cpuSettings.resolution;
    const std::vector<uint32_t> tables = Optics::buildApertureTables(cpuSettings.aperture, frame, 0, 0);
    const size_t pixels = (size_t)settings.resolution * settings.resolution;
    ASSERT_EQ(cpu.size(), pixels);

    gpu::GpuBuffer image;
    gpu::GpuStatus s = gpu::GpuBuffer::createDeviceLocal(vk.device(), pixels * sizeof(float),
                                                         gpu::kGpuBufferDefaultUsage, image);
    ASSERT_TRUE(bool(s)) << s.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    s = vk.newRecordContext(context);
    ASSERT_TRUE(bool(s)) << s.message;
    s = gpu::recordLensFlareGhostImage(*context, tables, nullptr, settings, image);
    ASSERT_TRUE(bool(s)) << s.message;
    s = context->submitAndWait();
    ASSERT_TRUE(bool(s)) << s.message;
    context.reset();
    std::vector<float> onGpu;
    ASSERT_TRUE(downloadAll(vk, image, pixels, onGpu));

    double peak = 0.;
    double worst = 0.;
    size_t worstPixel = 0;
    for (size_t i = 0; i < pixels; ++i) {
        peak = std::max(peak, (double)cpu[i]);
        const double d = std::fabs((double)onGpu[i] - (double)cpu[i]);
        if (d > worst) {
            worst = d;
            worstPixel = i;
        }
    }
    ASSERT_GT(peak, 0.);
    EXPECT_LE(worst, 1e-4 * peak) << "pixel (" << worstPixel % settings.resolution << ", "
                                  << worstPixel / settings.resolution << "): CPU " << cpu[worstPixel] << ", GPU "
                                  << onGpu[worstPixel];
    std::printf("[  PARITY  ] ghost image %u^2: worst pixel %.3g of the peak\n", settings.resolution, worst / peak);

    gpu::GpuLensFlareGhostImageCache cache;
    const std::vector<uint64_t> key = LensFlareGhostImage::cacheKey(cpuSettings);
    EXPECT_TRUE(cache.find(key) == nullptr);
    const auto cached = std::make_shared<const gpu::GpuBuffer>(std::move(image));
    cache.insert(key, cached);
    EXPECT_TRUE(cache.find(key) == cached);
    LensFlareGhostImage::Settings farther = cpuSettings;
    farther.distance = 3.;
    EXPECT_TRUE(cache.find(LensFlareGhostImage::cacheKey(farther)) == nullptr);
    EXPECT_EQ(cache.hits(), 1u);
    EXPECT_EQ(cache.misses(), 2u);
    cache.clear();
    EXPECT_EQ(cache.size(), 0u);
}

static_assert(gpu::kGpuLensFlareStarburstReferenceNm == LensFlareStarburst::kReferenceWavelengthNm);
static_assert(gpu::kGpuLensFlareStarburstMaxSampleBits == LensFlareStarburst::kMaxSampleBits);
static_assert(gpu::kGpuLensFlareStarburstVignetteBand == LensFlareStarburst::kVignetteBand);
static_assert(gpu::kGpuLensFlareSpectralMinNm == Optics::kSpectralMinNm);
static_assert(gpu::kGpuLensFlareSpectralMaxNm == Optics::kSpectralMaxNm);
static_assert((int)gpu::kGpuLensFlareStarburstEntries == LensFlareStarburst::kSpectrumEntries);

namespace {

// A pixel within this fraction of the CPU image's peak.
constexpr double kStarburstPixel = 1e-3;
// A texel of the table within this fraction of the CPU's brightest, the total within kStarburstTotal of the CPU's.
constexpr double kStarburstTexel = 1e-4;
constexpr double kStarburstTotal = 1e-5;
// The faint ring: pixels whose centres lie between these fractions of the pattern's radius at the reference
// wavelength, each within kStarburstRingPixel of the ring's mean, a level a float table cannot resolve.
constexpr double kStarburstRingInner = 0.7;
constexpr double kStarburstRingOuter = 0.95;
constexpr double kStarburstRingPixel = 1e-2;
// The ring's mean must lie below this fraction of the peak, so that the pixel bound alone would not see it.
constexpr double kStarburstRingFaint = 1e-3;
constexpr int kStarburstThreads = 4;

// Smooth colours over the band, different in each channel.
std::vector<Optics::Rgb>
syntheticSpectrumTable()
{
    std::vector<Optics::Rgb> table(LensFlareStarburst::kSpectrumEntries);
    for (int i = 0; i < LensFlareStarburst::kSpectrumEntries; ++i) {
        const double t = (double)i / (LensFlareStarburst::kSpectrumEntries - 1);
        table[i] = Optics::Rgb { 1. - 0.5 * t, 0.5 + 0.5 * std::sin(std::numbers::pi * t), 0.25 + 0.75 * t };
    }

    return table;
}

gpu::GpuLensFlareStarburstSettings
gpuStarburstSettings(const LensFlareStarburst::Sampler& sampler, const LensFlareStarburst::Layout& layout)
{
    gpu::GpuLensFlareStarburstSettings s;
    s.sampleBits = sampler.sampleBits;
    s.scale = sampler.scale;
    s.blur = sampler.blur;
    s.rotation = sampler.rotation;
    s.rotationWeight = sampler.rotationWeight;
    s.vignetting = sampler.vignetting;
    s.fNumber = sampler.fNumber;
    s.windowX1 = layout.window.x1;
    s.windowY1 = layout.window.y1;
    s.windowX2 = layout.window.x2;
    s.windowY2 = layout.window.y2;
    s.lightX = layout.lightX;
    s.lightY = layout.lightY;
    s.mmPerPixelX = layout.mmPerPixelX;
    s.mmPerPixelY = layout.mmPerPixelY;
    s.renderScale = layout.renderScale;

    return s;
}

// Records the starburst texture of settings into out.
bool
recordStarburstTexture(gpu::GpuRecordContext& context,
                       const LensFlareStarburst::Settings& settings,
                       gpu::GpuLensFlareStarburstTexture& out)
{
    Optics::ApertureFrame frame;
    frame.width = settings.resolution;
    frame.height = settings.resolution;
    if (LensFlareStarburst::parallaxApplies(settings.aperture)) {
        frame.lightX = settings.lightX;
        frame.lightY = settings.lightY;
    }
    const std::vector<uint32_t> tables = Optics::buildApertureTables(settings.aperture, frame, 0, 0);
    const gpu::GpuStatus s = gpu::recordLensFlareStarburstTexture(context, tables, nullptr, (uint32_t)settings.resolution,
                                                                  LensFlareStarburst::apertureOpening(settings.aperture),
                                                                  out);
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

// Every texel the GPU table holds against the CPU's, and the totals.
void
expectTableParity(gpu::GpuRuntime& vk,
                  gpu::GpuLensFlareStarburstTexture& texture,
                  const LensFlareStarburst::Texture& cpu)
{
    const int n = cpu.size;
    ASSERT_EQ(texture.size, (uint32_t)n);
    const size_t row = (size_t)n + 1;
    std::vector<float> pairs;
    ASSERT_TRUE(downloadAll(vk, texture.integral, 2 * row * row, pairs));
    const auto at = [&](int x, int y) {
        const size_t i = 2 * ((size_t)y * row + x);
        return (double)pairs[i] + (double)pairs[i + 1];
    };
    double worst = 0.;
    int worstX = 0;
    int worstY = 0;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const double texel = at(x + 1, y + 1) - at(x, y + 1) - at(x + 1, y) + at(x, y);
            const double d = std::fabs(texel - cpu.texel(x, y));
            if (d > worst) {
                worst = d;
                worstX = x;
                worstY = y;
            }
        }
    }
    ASSERT_GT(cpu.peak, 0.f);
    EXPECT_LE(worst, kStarburstTexel * cpu.peak) << "texel (" << worstX << ", " << worstY << "): CPU "
                                                 << cpu.texel(worstX, worstY);
    EXPECT_NEAR(at(n, n), cpu.total, kStarburstTotal * cpu.total);
    std::printf("[  PARITY  ] starburst table %d^2: worst texel %.3g of the peak\n", n, worst / cpu.peak);
}

// Draws the starburst of texture with sampler over layout on the CPU and with the GPU table, then compares every pixel
// against the CPU image's peak and, with ring, the faint ring against its own level.
void
expectStarburstParity(gpu::GpuRuntime& vk,
                      gpu::GpuLensFlareStarburstTexture& texture,
                      const LensFlareStarburst::Texture& cpuTexture,
                      const LensFlareStarburst::Sampler& sampler,
                      const LensFlareStarburst::Layout& layout,
                      bool ring)
{
    const std::vector<Optics::Rgb> table = syntheticSpectrumTable();
    const int width = layout.window.width();
    const int height = layout.window.height();
    const size_t pixels = (size_t)width * height;
    std::vector<float> cpu(3 * pixels, 0.f);
    ASSERT_TRUE(LensFlareStarburst::rasteriseStarburst(cpuTexture, table, sampler, layout, kStarburstThreads,
                                                       std::function<bool()>(), cpu.data()));

    gpu::GpuBuffer image;
    gpu::GpuStatus s = gpu::GpuBuffer::createDeviceLocal(vk.device(), pixels * 4 * sizeof(float),
                                                         gpu::kGpuBufferDefaultUsage, image);
    ASSERT_TRUE(bool(s)) << s.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    s = vk.newRecordContext(context);
    ASSERT_TRUE(bool(s)) << s.message;
    s = context->fillBuffer(image, pixels * 4 * sizeof(float), 0);
    ASSERT_TRUE(bool(s)) << s.message;
    s = gpu::recordLensFlareStarburst(*context, texture, table, gpuStarburstSettings(sampler, layout), image);
    ASSERT_TRUE(bool(s)) << s.message;
    s = context->submitAndWait();
    ASSERT_TRUE(bool(s)) << s.message;
    context.reset();
    std::vector<float> onGpu;
    ASSERT_TRUE(downloadAll(vk, image, 4 * pixels, onGpu));

    double peak = 0.;
    double worst = 0.;
    size_t worstPixel = 0;
    for (size_t i = 0; i < pixels; ++i) {
        for (int k = 0; k < 3; ++k) {
            peak = std::max(peak, std::fabs((double)cpu[3 * i + k]));
            const double d = std::fabs((double)onGpu[4 * i + k] - (double)cpu[3 * i + k]);
            if (d > worst) {
                worst = d;
                worstPixel = i;
            }
        }
        EXPECT_EQ(onGpu[4 * i + 3], 0.f);
    }
    ASSERT_GT(peak, 0.);
    EXPECT_LE(worst, kStarburstPixel * peak) << "pixel (" << worstPixel % width << ", " << worstPixel / width
                                             << "): CPU " << cpu[3 * worstPixel] << ", GPU " << onGpu[4 * worstPixel];
    std::printf("[  PARITY  ] starburst %dx%d at %d sample bits: worst pixel %.3g of the peak\n", width, height,
                sampler.sampleBits, worst / peak);
    if (!ring) {
        return;
    }

    const double texelMm = LensFlareStarburst::kReferenceWavelengthNm * 1e-6 * sampler.fNumber * sampler.scale
        * cpuTexture.opening;
    const double radiusMm = cpuTexture.size * 0.5 * texelMm;
    double level = 0.;
    size_t count = 0;
    std::vector<size_t> ringPixels;
    for (int row = 0; row < height; ++row) {
        const double dy = (layout.window.y1 + row + 0.5 - layout.lightY) * layout.mmPerPixelY;
        for (int col = 0; col < width; ++col) {
            const double dx = (layout.window.x1 + col + 0.5 - layout.lightX) * layout.mmPerPixelX;
            const double r = std::hypot(dx, dy) / radiusMm;
            if (r < kStarburstRingInner || r >= kStarburstRingOuter) {
                continue;
            }
            const size_t i = (size_t)row * width + col;
            ringPixels.push_back(i);
            for (int k = 0; k < 3; ++k) {
                level += std::fabs((double)cpu[3 * i + k]);
                ++count;
            }
        }
    }
    ASSERT_GT(count, 0u);
    level /= (double)count;
    ASSERT_GT(level, 0.);
    EXPECT_LT(level, kStarburstRingFaint * peak);
    double ringWorst = 0.;
    for (const size_t i : ringPixels) {
        for (int k = 0; k < 3; ++k) {
            ringWorst = std::max(ringWorst, std::fabs((double)onGpu[4 * i + k] - (double)cpu[3 * i + k]));
        }
    }
    EXPECT_LE(ringWorst, kStarburstRingPixel * level);
    std::printf("[  PARITY  ] starburst ring %.2f-%.2f of the radius: level %.3g of the peak, worst pixel %.3g of "
                "the level\n",
                kStarburstRingInner, kStarburstRingOuter, level / peak, ringWorst / level);
}

// A 2K frame: 2048 pixels across a 36 mm sensor, square pixels.
LensFlareStarburst::Layout
layout2K()
{
    LensFlareStarburst::Layout layout;
    layout.window = LensFlareRaster::PixelWindow { 0, 0, 2048, 1152 };
    layout.lightX = 911.3;
    layout.lightY = 517.6;
    layout.mmPerPixelX = 36. / 2048.;
    layout.mmPerPixelY = layout.mmPerPixelX;

    return layout;
}

} // namespace

TEST(LensFlareGpu, StarburstMatchesTheCpuAt2K)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    LensFlareStarburst::Settings settings;
    settings.resolution = 1024;
    LensFlareStarburst::Texture cpuTexture;
    ASSERT_TRUE(LensFlareStarburst::renderTexture(settings, kStarburstThreads, std::function<bool()>(), &cpuTexture));

    gpu::GpuLensFlareStarburstCache cache;
    const std::vector<uint64_t> key = LensFlareStarburst::cacheKey(settings);
    EXPECT_TRUE(cache.find(key) == nullptr);
    auto texture = std::make_shared<gpu::GpuLensFlareStarburstTexture>();
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus s = vk.newRecordContext(context);
    ASSERT_TRUE(bool(s)) << s.message;
    ASSERT_TRUE(recordStarburstTexture(*context, settings, *texture));
    s = context->submitAndWait();
    ASSERT_TRUE(bool(s)) << s.message;
    context.reset();
    cache.insert(key, texture);
    expectTableParity(vk, *texture, cpuTexture);

    // Scaled so that the pattern spans about a hundred pixels, five texels to a pixel.
    LensFlareStarburst::Sampler sampler;
    sampler.sampleBits = 7;
    sampler.scale = 3.;
    expectStarburstParity(vk, *texture, cpuTexture, sampler, layout2K(), true);

    const std::shared_ptr<const gpu::GpuLensFlareStarburstTexture> cached = cache.find(key);
    EXPECT_TRUE(cached == texture);
    // Without parallax the light's position is left out of the key.
    LensFlareStarburst::Settings moved = settings;
    moved.lightX = 0.4;
    EXPECT_TRUE(cache.find(LensFlareStarburst::cacheKey(moved)) == texture);
    LensFlareStarburst::Settings bladed = settings;
    bladed.aperture.blades = settings.aperture.blades + 1;
    EXPECT_TRUE(cache.find(LensFlareStarburst::cacheKey(bladed)) == nullptr);
    LensFlareStarburst::Settings finer = settings;
    finer.resolution = 2 * settings.resolution;
    EXPECT_TRUE(cache.find(LensFlareStarburst::cacheKey(finer)) == nullptr);
    EXPECT_EQ(cache.hits(), 2u);
    EXPECT_EQ(cache.misses(), 3u);
    EXPECT_EQ(cache.size(), 1u);
    cache.clear();
    EXPECT_EQ(cache.size(), 0u);
}

TEST(LensFlareGpu, StarburstMatchesTheCpuWithBlurAndRotation)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    LensFlareStarburst::Settings settings;
    settings.resolution = 512;
    settings.aperture.blades = 5;
    settings.aperture.rotation = 12.;
    LensFlareStarburst::Texture cpuTexture;
    ASSERT_TRUE(LensFlareStarburst::renderTexture(settings, kStarburstThreads, std::function<bool()>(), &cpuTexture));
    gpu::GpuLensFlareStarburstTexture texture;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus s = vk.newRecordContext(context);
    ASSERT_TRUE(bool(s)) << s.message;
    ASSERT_TRUE(recordStarburstTexture(*context, settings, texture));
    s = context->submitAndWait();
    ASSERT_TRUE(bool(s)) << s.message;
    context.reset();
    expectTableParity(vk, texture, cpuTexture);

    LensFlareStarburst::Sampler sampler;
    sampler.sampleBits = 5;
    sampler.scale = 4.;
    sampler.blur = 3.;
    sampler.rotation = 20.;
    sampler.rotationWeight = 0.8;
    sampler.vignetting = 0.5;
    sampler.fNumber = 4.;
    LensFlareStarburst::Layout layout;
    // A window that cuts the pattern, over pixels 1.25 times as wide as they are tall.
    layout.window = LensFlareRaster::PixelWindow { 700, 300, 1100, 620 };
    layout.lightX = 880.7;
    layout.lightY = 431.2;
    layout.mmPerPixelX = 1.25 * 36. / 2048.;
    layout.mmPerPixelY = 36. / 2048.;
    layout.renderScale = 0.5;
    expectStarburstParity(vk, texture, cpuTexture, sampler, layout, false);
}

namespace {

const int kRegionWidth = 96;
const int kRegionHeight = 64;
const double kRegionTime = 1.;
const qint64 kRegionFrameTimeoutMs = 120000;
// How long an aborted frame may take to end once a command buffer finished and the abort was set.
const qint64 kAbortDeadlineMs = 1000;
const char* const kGlassCatalogue = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";
const char* const kGrazingLens = "Classic Designs/sonnar50";

// Parity bars of a whole frame: total energy everywhere, and on lenses that trace in float without grazing rays
// every pixel against the brightest one.
constexpr double kEnergyTolerance = 0.005;
constexpr double kPixelTolerance = 1e-3;
// A float32 stop coordinate differs from the CPU's double one by up to ~3e-5, and the CheckerBoard's steep fringes
// magnify that in the ghost image; the ghost-only peak the bar scales with is dim, so this needs more than 1e-3.
constexpr double kCheckerGhostAperturePixelTolerance = 2e-3;

struct FrameRun {
    AbortableRenderInfoPtr abortInfo;
    RenderStatsPtr stats;
    FrameRenderContextPtr context;
    FrameGraph graph;
    FrameFuturePtr future;
};

int
taskOf(const FrameGraph& graph,
       const NodePtr& node)
{
    for (std::size_t i = 0; i < graph.tasks.size(); ++i) {
        if (graph.tasks[i].key.node == node) {
            return (int)i;
        }
    }

    return -1;
}

// The pixels of image over window, zero where it has none, as float RGBA rows from the bottom one.
std::vector<float>
readRgba(const ImagePtr& image,
         const RectI& window)
{
    std::vector<float> out((std::size_t)window.area() * 4, 0.f);

    if (!image || (image->getBitDepth() != eImageBitDepthFloat)) {
        return out;
    }
    const int nComps = (int)image->getComponentsCount();
    Image::ReadAccess access = image->getReadRights();
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const float* pixel = (const float*)access.pixelAt(x, y);
            if (!pixel) {
                continue;
            }
            float* dst = &out[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 4];
            for (int c = 0; c < std::min(nComps, 4); ++c) {
                dst[c] = pixel[c];
            }
        }
    }

    return out;
}

double
rgbEnergy(const std::vector<float>& rgba)
{
    double sum = 0.;
    for (std::size_t i = 0; i < rgba.size(); ++i) {
        if ((i % 4) != 3) {
            sum += rgba[i];
        }
    }

    return sum;
}

float
rgbPeak(const std::vector<float>& rgba)
{
    float peak = 0.f;
    for (std::size_t i = 0; i < rgba.size(); ++i) {
        if ((i % 4) != 3) {
            peak = std::max(peak, rgba[i]);
        }
    }

    return peak;
}

// The colour plane and every layer the flare produces, as one request asks for them all.
std::list<ImageLayerDesc>
everyFlarePlane()
{
    std::list<ImageLayerDesc> planes(1, ImageLayerDesc::getRGBAComponents());
    for (const LensFlareOutputEnum output : { eLensFlareOutputFlare, eLensFlareOutputStarburst, eLensFlareOutputGhost, eLensFlareOutputGhostAperture, eLensFlareOutputStarburstAperture }) {
        planes.push_back(LensFlare::outputLayer(output));
    }

    return planes;
}

// A plane read back on the CPU as readRgba() reads one: float RGBA rows from the bottom one, alpha 0 where it has none.
std::vector<float>
asRgba(const RenderedPlane& plane)
{
    const std::size_t nComps = plane.channels.size();
    const std::size_t count = nComps ? plane.pixels.size() / nComps : 0;
    std::vector<float> out(count * 4, 0.f);

    for (std::size_t i = 0; i < count; ++i) {
        for (std::size_t c = 0; c < std::min<std::size_t>(nComps, 4); ++c) {
            out[i * 4 + c] = plane.pixels[i * nComps + c];
        }
    }

    return out;
}

// Strips every region while it lives, so a failed assertion cannot leave the override on.
struct StripEveryRegion {
    StripEveryRegion()
    {
        // A storage buffer range under one 96x64 RGBA float image (96 KiB) that still holds the pool's smallest
        // buffer, which every strip is rounded up to.
        setGpuStripOverridesForTests(gpu::kMinSizeClass, 0);
    }

    ~StripEveryRegion()
    {
        setGpuStripOverridesForTests(0, 0);
    }

    StripEveryRegion(const StripEveryRegion&) = delete;
    StripEveryRegion& operator=(const StripEveryRegion&) = delete;
};

// Makes the device report that it cannot blend float attachments while it lives.
struct NoRasterFloatBlend {
    NoRasterFloatBlend()
    {
        gpu::GpuDevice::setRasterFloatBlendOffForTests(true);
    }

    ~NoRasterFloatBlend()
    {
        gpu::GpuDevice::setRasterFloatBlendOffForTests(false);
    }

    NoRasterFloatBlend(const NoRasterFloatBlend&) = delete;
    NoRasterFloatBlend& operator=(const NoRasterFloatBlend&) = delete;
};

// Splits a record context at every charge and runs hook after each command buffer finishes, while it lives.
struct SplitEveryCharge {
    explicit SplitEveryCharge(const std::function<void()>& hook)
    {
        gpu::GpuRecordContext::setBatchWorkForTests(1);
        gpu::GpuRecordContext::setBatchFinishedHookForTests(hook);
    }

    ~SplitEveryCharge()
    {
        gpu::GpuRecordContext::setBatchFinishedHookForTests(std::function<void()>());
        gpu::GpuRecordContext::setBatchWorkForTests(0);
    }

    SplitEveryCharge(const SplitEveryCharge&) = delete;
    SplitEveryCharge& operator=(const SplitEveryCharge&) = delete;
};

} // namespace

class LensFlareGpuRegionTest
    : public BaseTest {
protected:
    LensFlareGpuRegionTest()
        : BaseTest()
        , _scheduler(0)
        , _savedBody()
        , _swappedContext()
        , _swapped(false)
        , _gpuReady(false)
        , _skipReason()
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        // Both are false once another test loaded them, from the same bundled files.
        Optics::LensDatabase::setSharedArchivePath(kLensArchive);
        Optics::GlassCatalogue::setSharedPath(kGlassCatalogue);
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kRegionWidth, kRegionHeight, "lensFlareGpuRegion96x64", 1.));
        appPTR->clearAllCaches();

        _scheduler = appPTR->getRenderScheduler();
        _savedBody = _scheduler->getRegionBody();
        _scheduler->setRegionBody(&runGpuRegion);

        // The application's context may refuse the device (Auto ignores CPU-type ones), so a forced one stands in.
        GpuContext* app = appPTR->getGpuContext();
        if (app) {
            app->waitForInit(std::chrono::seconds(60));
        }
        if (app && app->isAvailable()) {
            _gpuReady = true;

            return;
        }
        GpuContextOptions options;
        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        // The context outlives SetUp() and logs again when it recovers from a device loss.
        std::shared_ptr<std::string> unavailable = std::make_shared<std::string>();
        options.infoLog = [unavailable](const std::string& line) {
            *unavailable = line;
        };
        std::unique_ptr<GpuContext> forced(new GpuContext(options));
        if (!forced->waitForInit(std::chrono::seconds(60)) || !forced->isAvailable()) {
            _skipReason = unavailable->empty() ? std::string("no Vulkan device") : *unavailable;

            return;
        }
        _swappedContext = appPTR->swapGpuContextForTests(std::move(forced));
        _swapped = true;
        _gpuReady = true;
    }

    virtual void TearDown() OVERRIDE
    {
        _scheduler->setRegionBody(_savedBody);
        appPTR->clearAllCaches();
        getApp()->getProject()->reset(false, true);
        if (_swapped) {
            std::unique_ptr<GpuContext> forced = appPTR->swapGpuContextForTests(std::move(_swappedContext));
            forced.reset();
            _swapped = false;
        }
        BaseTest::TearDown();
    }

    // The bundled gtest has no GTEST_SKIP, so each test returns early on false.
    bool gpuOrSkip()
    {
        if (_gpuReady) {
            return true;
        }
        const char* require = std::getenv("NATRON_TEST_REQUIRE_GPU");
        if (require && (std::strcmp(require, "1") == 0)) {
            ADD_FAILURE() << "NATRON_TEST_REQUIRE_GPU=1 but " << _skipReason;
        } else {
            std::printf("[  SKIPPED ] %s\n", _skipReason.c_str());
        }

        return false;
    }

    // The ghosts are drawn, which the GPU does only on a device that blends float attachments.
    static bool rasterRegionsOrSkip()
    {
        if (appPTR->getGpuContext()->runtime()->device().info().rasterFloatBlend) {
            return true;
        }
        std::printf("[  SKIPPED ] the device cannot blend float attachments\n");

        return false;
    }

    // A flare of one light off-centre, with few wavelengths and coarse grids so that a render takes little time.
    NodePtr makeFlare()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_LENSFLARE), PLUGIN_MAJOR_NATRON_LENSFLARE);

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        EXPECT_TRUE(setKnobValues(node, kLensFlareParamWavelengths, { 3. }));
        EXPECT_TRUE(setKnobValues(node, kLensFlareParamMinDivisions, { 4. }));
        EXPECT_TRUE(setKnobValues(node, kLensFlareParamMaxDivisions, { 8. }));
        EXPECT_TRUE(setKnobValues(node, kLensFlareParamGhostResolution, { 0. }));
        EXPECT_TRUE(setKnobValues(node, LensFlareOp::lightKnobName(1, kLensFlareLightPositionSuffix), { 30., 40. }));

        return node;
    }

    // Plans a frame of root over renderWindow asking for planes, by default the colour plane over the 96x64 frame.
    bool prepareFrame(const NodePtr& root,
                      FrameRun* run,
                      std::string* error,
                      const std::list<ImageLayerDesc>& planes = std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()),
                      const RectI& renderWindow = RectI(0, 0, kRegionWidth, kRegionHeight))
    {

        run->abortInfo = AbortableRenderInfo::create(true, 0);
        run->stats = std::make_shared<RenderStats>(false);
        run->stats->setTrackRenderRoICalls(true);

        ParallelRenderArgsSetter frameArgs(kRegionTime,
                                           ViewIdx(0),
                                           false /*isRenderUserInteraction*/,
                                           false /*isSequential*/,
                                           run->abortInfo,
                                           root,
                                           0 /*textureIndex*/,
                                           getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           false /*draftMode*/,
                                           run->stats);
        std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
        const RectD window(renderWindow.x1, renderWindow.y1, renderWindow.x2, renderWindow.y2);
        if (EffectInstance::computeRequestPass(kRegionTime, ViewIdx(0), 0, window, root, *request) == eStatusFailed) {
            *error = "request pass failed";

            return false;
        }
        frameArgs.updateNodesRequest(*request);

        run->context = FrameRenderContext::create(kRegionTime,
                                                  ViewIdx(0),
                                                  false /*isRenderUserInteraction*/,
                                                  false /*isSequential*/,
                                                  run->abortInfo,
                                                  root,
                                                  0 /*textureIndex*/,
                                                  getApp()->getTimeLine().get(),
                                                  NodePtr(),
                                                  false /*isAnalysis*/,
                                                  false /*draftMode*/,
                                                  run->stats);
        run->context->setRequest(request);
        run->graph = RenderScheduler::buildGraph(run->context, root, kRegionTime, ViewIdx(0), 0);
        if (run->graph.tasks.empty()) {
            *error = "empty graph";

            return false;
        }
        // The flare's layers are its default planes too, where a viewer asks for the colour plane alone.
        run->graph.tasks.front().components.assign(planes.begin(), planes.end());

        return true;
    }

    // Places, as placeGraph() would if every region were accepted, the tasks of node its effect can render on the GPU.
    static void placeOnGpu(FrameRun* run,
                           const NodePtr& node)
    {
        const Node* gpuNode = node.get();
        const FrameRenderContextPtr context = run->context;
        PlacementInputs inputs;
        inputs.canRenderOnGpu = [gpuNode, context](const FrameGraph::Task& task, GpuRefusal*) {
            std::vector<GpuTaskPlane> planes;

            return (task.key.node.get() == gpuNode) && makeGpuTaskPlanes(task, *context, &planes);
        };
        inputs.readsRaw = taskReadsRaw;
        placeGraph(run->graph, inputs);
    }

    // placeOnGpu() for the tasks of every node of gpuNodes.
    static void placeEachOnGpu(FrameRun* run,
                               const std::vector<NodePtr>& gpuNodes)
    {
        std::set<const Node*> gpu;
        for (const NodePtr& node : gpuNodes) {
            gpu.insert(node.get());
        }
        const FrameRenderContextPtr context = run->context;
        PlacementInputs inputs;
        inputs.canRenderOnGpu = [gpu, context](const FrameGraph::Task& task, GpuRefusal*) {
            std::vector<GpuTaskPlane> planes;

            return gpu.count(task.key.node.get()) && makeGpuTaskPlanes(task, *context, &planes);
        };
        inputs.readsRaw = taskReadsRaw;
        placeGraph(run->graph, inputs);
    }

    bool render(FrameRun* run)
    {
        run->future = _scheduler->submit(run->context, std::move(run->graph), RenderScheduler::Priority::Interactive);
        QElapsedTimer timer;
        timer.start();
        while (!run->future->isFinished()) {
            if (timer.elapsed() > kRegionFrameTimeoutMs) {
                _scheduler->abort(run->context);
                run->future->wait();

                return false;
            }
            QThread::msleep(1);
        }

        return run->future->wait() == EffectInstance::eRenderRoIRetCodeOk;
    }

    static std::vector<float> colourOf(const FrameRun& run)
    {
        const std::map<ImageLayerDesc, ImagePtr> rootPlanes = run.future->getRootPlanes();
        for (std::map<ImageLayerDesc, ImagePtr>::const_iterator it = rootPlanes.begin(); it != rootPlanes.end(); ++it) {
            if (it->first.isColorLayer()) {
                return readRgba(it->second, RectI(0, 0, kRegionWidth, kRegionHeight));
            }
        }
        ADD_FAILURE() << "the frame has no colour plane";

        return std::vector<float>();
    }

    // Every root plane of run over window, by layer name.
    static std::map<std::string, std::vector<float>> planesOf(const FrameRun& run,
                                                              const RectI& window)
    {
        std::map<std::string, std::vector<float>> planes;
        const std::map<ImageLayerDesc, ImagePtr> rootPlanes = run.future->getRootPlanes();
        for (std::map<ImageLayerDesc, ImagePtr>::const_iterator it = rootPlanes.begin(); it != rootPlanes.end(); ++it) {
            planes[it->first.getLayerID()] = readRgba(it->second, window);
        }

        return planes;
    }

    static int renderRoICallsOf(const FrameRun& run,
                                const NodePtr& node)
    {
        int calls = 0;
        const std::map<std::tuple<std::string, double, int>, int> all = run.stats->getRenderRoICalls();
        for (std::map<std::tuple<std::string, double, int>, int>::const_iterator it = all.begin(); it != all.end(); ++it) {
            if (std::get<0>(it->first) == node->getScriptName_mt_safe()) {
                calls += it->second;
            }
        }

        return calls;
    }

    static int gpuRunsOf(const FrameRun& run,
                         const NodePtr& node)
    {
        const std::map<std::string, int> runs = run.stats->getGpuTasksPerNode();
        const std::map<std::string, int>::const_iterator found = runs.find(node->getScriptName_mt_safe());

        return (found == runs.end()) ? 0 : found->second;
    }

    static int fallbacksOf(const FrameRun& run)
    {
        int total = 0;
        for (const std::pair<const std::string, int>& reason : run.stats->getCpuFallbackReasons()) {
            total += reason.second;
        }

        return total;
    }

    // Regions of one frame may run at once, so their reports are collected under a lock.
    struct RegionReports {
        std::mutex mutex;
        std::vector<RenderScheduler::RegionReport> reports;
    };

    // Runs the regions on the GPU and keeps a copy of each one's report.
    std::shared_ptr<RegionReports> collectRegionReports()
    {
        std::shared_ptr<RegionReports> collected = std::make_shared<RegionReports>();
        _scheduler->setRegionBody([collected](const FrameRenderContextPtr& context,
                                              const FrameGraph& graph,
                                              int region,
                                              const RenderScheduler::CpuFallbackLease& lease,
                                              std::map<ImageLayerDesc, ImagePtr>* rootPlanes,
                                              RenderScheduler::RegionReport* report) {
            const EffectInstance::RenderRoIRetCode code = runGpuRegion(context, graph, region, lease, rootPlanes, report);
            std::lock_guard<std::mutex> lock(collected->mutex);
            collected->reports.push_back(*report);

            return code;
        });

        return collected;
    }

    // Drops the images of earlier renders from both tiers, so that the next render runs the flare again. The flare's
    // own caches of traces stay.
    static void clearImageCaches()
    {
        appPTR->clearNodeCache();
        const CacheDeviceTierPtr tier = appPTR->getDeviceCacheTier();
        if (tier) {
            tier->clear();
        }
    }

    // Also drops the flare's caches of traces, as Clear All Caches does.
    static void clearCaches()
    {
        appPTR->clearAllCaches();
        clearImageCaches();
    }

    // Renders flare on the GPU as a region of its own, which must run there with no fallback, on the graphics queue
    // when it draws, and reads its colour into *pixels.
    void renderOnGpu(const NodePtr& flare,
                     FrameRun* run,
                     RenderScheduler::RegionReport* report,
                     std::vector<float>* pixels,
                     bool draws = true)
    {
        std::string error;
        ASSERT_TRUE(prepareFrame(flare, run, &error)) << error;
        placeOnGpu(run, flare);
        ASSERT_EQ(1u, run->graph.regions.size());
        ASSERT_EQ(1u, run->graph.regions[0].members.size());

        const std::shared_ptr<RegionReports> collected = collectRegionReports();
        ASSERT_TRUE(render(run));
        {
            std::lock_guard<std::mutex> lock(collected->mutex);
            ASSERT_EQ(1u, collected->reports.size());
            *report = collected->reports[0];
        }
        EXPECT_EQ(draws, report->graphicsQueue);
        EXPECT_TRUE(report->cpuFallback.empty()) << report->cpuFallback;
        EXPECT_EQ(0, fallbacksOf(*run));
        EXPECT_GE(gpuRunsOf(*run, flare), 1);
        EXPECT_EQ(0, renderRoICallsOf(*run, flare)) << "the flare rendered on the CPU";
        *pixels = colourOf(*run);
    }

    void renderOnCpu(const NodePtr& flare,
                     std::vector<float>* pixels)
    {
        GpuPlacementOffGuard off;
        std::vector<RenderedPlane> planes;
        std::string error;
        ASSERT_TRUE(renderNodePlanesDirect(flare, kRegionTime, ViewIdx(0), 0, RectI(0, 0, kRegionWidth, kRegionHeight), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) << error;
        ASSERT_EQ(1u, planes.size());
        *pixels = planes.front().pixels;
    }

    // Renders flare on the GPU, then on the CPU with every cache cleared, and compares the totals and, when
    // `perPixel`, every pixel against the brightest.
    void expectParity(const NodePtr& flare,
                      bool perPixel,
                      bool draws = true)
    {
        clearCaches();
        FrameRun run;
        RenderScheduler::RegionReport report;
        std::vector<float> gpuPixels;
        ASSERT_NO_FATAL_FAILURE(renderOnGpu(flare, &run, &report, &gpuPixels, draws));
        clearCaches();
        std::vector<float> cpuPixels;
        ASSERT_NO_FATAL_FAILURE(renderOnCpu(flare, &cpuPixels));
        expectMatches(cpuPixels, gpuPixels, perPixel);
    }

    // Compares the totals of a GPU render with the CPU's and, when `perPixel`, every pixel against the brightest.
    static void expectMatches(const std::vector<float>& cpuPixels,
                              const std::vector<float>& gpuPixels,
                              bool perPixel,
                              double pixelTolerance = kPixelTolerance)
    {
        ASSERT_EQ(cpuPixels.size(), gpuPixels.size());

        const double cpuEnergy = rgbEnergy(cpuPixels);
        const double gpuEnergy = rgbEnergy(gpuPixels);
        ASSERT_GT(cpuEnergy, 0.) << "the CPU render is black, which proves nothing";
        EXPECT_LE(std::fabs(gpuEnergy - cpuEnergy), kEnergyTolerance * cpuEnergy) << "CPU " << cpuEnergy << ", GPU " << gpuEnergy;
        if (!perPixel) {
            return;
        }
        const float peak = rgbPeak(cpuPixels);
        float worst = 0.f;
        std::size_t worstAt = 0;
        for (std::size_t i = 0; i < cpuPixels.size(); ++i) {
            const float diff = std::fabs(cpuPixels[i] - gpuPixels[i]);
            if (!(diff <= worst)) {
                worst = diff;
                worstAt = i;
            }
        }
        EXPECT_LE(worst, pixelTolerance * peak) << "worst at pixel " << (worstAt / 4) << " channel " << (worstAt % 4) << ": CPU " << cpuPixels[worstAt] << ", GPU " << gpuPixels[worstAt] << ", peak " << peak;
    }

    // Places flare's request for planes as a render would and expects it on the CPU for want of a GPU path, then
    // renders it there.
    void expectPlacedOnTheCpu(const NodePtr& flare,
                              const std::list<ImageLayerDesc>& planes = std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()))
    {
        clearCaches();
        FrameRun run;
        std::string error;
        ASSERT_TRUE(prepareFrame(flare, &run, &error, planes)) << error;
        placeGraph(run.graph, makeRenderPlacementInputs(run.context));
        const int task = taskOf(run.graph, flare);
        ASSERT_GE(task, 0);
        EXPECT_TRUE(run.graph.tasks[task].device == FrameGraph::Device::Cpu);
        EXPECT_TRUE(run.graph.tasks[task].placementReason == FrameGraph::PlacementReason::NoGpuPath);

        ASSERT_TRUE(render(&run));
        EXPECT_EQ(0, gpuRunsOf(run, flare));
        EXPECT_GT(renderRoICallsOf(run, flare), 0);
    }

    // Renders the flare and the CheckerBoard feeding it as one GPU region and expects the flare to read the
    // CheckerBoard's image on the device, with no upload.
    void renderApertureOnTheGpu(const NodePtr& flare, const NodePtr& checker, std::vector<float>* gpuPixels)
    {
        clearCaches();
        FrameRun run;
        std::string error;
        ASSERT_TRUE(prepareFrame(flare, &run, &error)) << error;
        placeEachOnGpu(&run, { checker, flare });
        ASSERT_EQ(1u, run.graph.regions.size());
        ASSERT_EQ(2u, run.graph.regions[0].members.size());
        ASSERT_EQ(0u, run.graph.regions[0].externalInputs.size());

        const std::shared_ptr<RegionReports> collected = collectRegionReports();
        ASSERT_TRUE(render(&run));
        {
            std::lock_guard<std::mutex> lock(collected->mutex);
            ASSERT_EQ(1u, collected->reports.size());
            EXPECT_TRUE(collected->reports[0].graphicsQueue);
            EXPECT_TRUE(collected->reports[0].cpuFallback.empty()) << collected->reports[0].cpuFallback;
        }
        EXPECT_EQ(0, run.stats->getUploadCount()) << "the CheckerBoard's image was uploaded";
        EXPECT_EQ(1, run.stats->getGpuRegionsRun());
        EXPECT_EQ(0, fallbacksOf(run));
        EXPECT_GE(gpuRunsOf(run, checker), 1);
        EXPECT_GE(gpuRunsOf(run, flare), 1);
        EXPECT_EQ(0, renderRoICallsOf(run, checker)) << "the CheckerBoard rendered on the CPU";
        EXPECT_EQ(0, renderRoICallsOf(run, flare)) << "the flare rendered on the CPU";
        *gpuPixels = colourOf(run);
    }

    // Puts a CheckerBoard smaller than the frame, and not square, on aperture input inputNb at Image Strength 1, renders
    // both in one region, where the flare must read the CheckerBoard's image on the device, and holds the result to
    // the CPU's. The flare shows output, which must be one the input shapes well above the parity bar: the parity bar
    // scales with the frame's peak, and the ghost image is normalised to its own maximum, so in the comp the bright
    // core hides what a ghost aperture image does to the dim ghosts. A non-null compOutput then renders that
    // output too and holds it to kPixelTolerance.
    void expectApertureReadOnTheGpu(int inputNb,
                                    const std::string& imageStrength,
                                    const char* output,
                                    double pixelTolerance = kPixelTolerance,
                                    const char* compOutput = nullptr)
    {
        const NodePtr flare = makeFlare();
        ASSERT_TRUE(flare != nullptr);
        ASSERT_TRUE(setKnobValue(flare, kLensFlareParamOutput, std::string(output)));
        const NodePtr checker = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD), PLUGIN_MAJOR_NATRON_CHECKERBOARD);
        ASSERT_TRUE(checker != nullptr);
        ASSERT_TRUE(setKnobValue(checker, kNativeGeneratorParamExtent, kNativeGeneratorExtentSize));
        ASSERT_TRUE(setKnobValues(checker, kNativeGeneratorParamBottomLeft, { 0., 0. }));
        ASSERT_TRUE(setKnobValues(checker, kNativeGeneratorParamSize, { 48., 40. }));
        ASSERT_TRUE(setKnobValues(checker, kCheckerBoardParamBoxSize, { 8., 8. }));
        connectNodes(checker, flare, inputNb, true);

        // Without the image the flare must differ, or the comparison below proves nothing about it.
        clearCaches();
        std::vector<float> unshaped;
        ASSERT_NO_FATAL_FAILURE(renderOnCpu(flare, &unshaped));
        ASSERT_TRUE(setKnobValues(flare, imageStrength, { 1. }));

        std::vector<float> gpuPixels;
        ASSERT_NO_FATAL_FAILURE(renderApertureOnTheGpu(flare, checker, &gpuPixels));

        clearCaches();
        std::vector<float> cpuPixels;
        ASSERT_NO_FATAL_FAILURE(renderOnCpu(flare, &cpuPixels));
        ASSERT_EQ(unshaped.size(), cpuPixels.size());
        float shaping = 0.f;
        for (std::size_t i = 0; i < cpuPixels.size(); ++i) {
            shaping = std::max(shaping, std::fabs(cpuPixels[i] - unshaped[i]));
        }
        EXPECT_GT(shaping, kPixelTolerance * rgbPeak(cpuPixels)) << "the aperture image leaves the CPU flare as it was";
        expectMatches(cpuPixels, gpuPixels, true, pixelTolerance);
        if (compOutput == nullptr) {
            return;
        }

        ASSERT_TRUE(setKnobValue(flare, kLensFlareParamOutput, std::string(compOutput)));
        clearCaches();
        std::vector<float> compGpuPixels;
        ASSERT_NO_FATAL_FAILURE(renderApertureOnTheGpu(flare, checker, &compGpuPixels));
        clearCaches();
        std::vector<float> compCpuPixels;
        ASSERT_NO_FATAL_FAILURE(renderOnCpu(flare, &compCpuPixels));
        expectMatches(compCpuPixels, compGpuPixels, true);
    }

    RenderScheduler* _scheduler;
    RenderScheduler::RegionBody _savedBody;
    std::unique_ptr<GpuContext> _swappedContext;
    bool _swapped;
    bool _gpuReady;
    std::string _skipReason;
};

TEST_F(LensFlareGpuRegionTest, DrawsInARegionOnTheGraphicsQueue)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    const NodePtr flare = makeFlare();
    ASSERT_TRUE(flare != nullptr);

    clearCaches();
    FrameRun run;
    RenderScheduler::RegionReport report;
    std::vector<float> pixels;
    ASSERT_NO_FATAL_FAILURE(renderOnGpu(flare, &run, &report, &pixels));
    EXPECT_EQ(1, run.stats->getGpuRegionsRun());
    EXPECT_EQ(0, report.strips);
    EXPECT_GT(rgbEnergy(pixels), 0.) << "the GPU render is black";
}

TEST_F(LensFlareGpuRegionTest, StripsMatchTheWholeRender)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    const NodePtr flare = makeFlare();
    ASSERT_TRUE(flare != nullptr);

    clearCaches();
    FrameRun wholeRun;
    RenderScheduler::RegionReport wholeReport;
    std::vector<float> whole;
    ASSERT_NO_FATAL_FAILURE(renderOnGpu(flare, &wholeRun, &wholeReport, &whole));
    ASSERT_EQ(0, wholeReport.strips);

    const std::uint64_t traces = LensFlare::gpuTraceCount();
    clearImageCaches();
    std::vector<float> stripped;
    {
        const StripEveryRegion strip;
        FrameRun stripRun;
        RenderScheduler::RegionReport stripReport;
        ASSERT_NO_FATAL_FAILURE(renderOnGpu(flare, &stripRun, &stripReport, &stripped));
        EXPECT_GT(stripReport.strips, 1);
    }
    EXPECT_EQ(traces, LensFlare::gpuTraceCount()) << "the strips traced the lens again";
    ASSERT_EQ(whole.size(), stripped.size());

    const float peak = rgbPeak(whole);
    ASSERT_GT(peak, 0.f) << "the GPU render is black, which proves nothing";
    float worst = 0.f;
    std::size_t worstAt = 0;
    for (std::size_t i = 0; i < whole.size(); ++i) {
        const float diff = std::fabs(whole[i] - stripped[i]);
        if (!(diff <= worst)) {
            worst = diff;
            worstAt = i;
        }
    }
    // A strip draws the same triangles in the same order over its own rows; only the blend's rounding may differ.
    EXPECT_LE(worst, 1e-5f * peak) << "worst at pixel " << (worstAt / 4) << " channel " << (worstAt % 4) << ": whole " << whole[worstAt] << ", stripped " << stripped[worstAt];
}

TEST_F(LensFlareGpuRegionTest, SecondRenderOfAFrameRunsNoNewPreprocess)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    const NodePtr flare = makeFlare();
    ASSERT_TRUE(flare != nullptr);

    clearCaches();
    const std::uint64_t preprocessesBefore = LensFlare::preprocessCount();
    const std::uint64_t tracesBefore = LensFlare::gpuTraceCount();
    {
        FrameRun run;
        RenderScheduler::RegionReport report;
        std::vector<float> pixels;
        ASSERT_NO_FATAL_FAILURE(renderOnGpu(flare, &run, &report, &pixels));
    }
    const std::uint64_t preprocesses = LensFlare::preprocessCount();
    const std::uint64_t traces = LensFlare::gpuTraceCount();
    EXPECT_GT(preprocesses, preprocessesBefore);
    EXPECT_GT(traces, tracesBefore);

    clearImageCaches();
    FrameRun again;
    RenderScheduler::RegionReport report;
    std::vector<float> pixels;
    ASSERT_NO_FATAL_FAILURE(renderOnGpu(flare, &again, &report, &pixels));
    EXPECT_EQ(preprocesses, LensFlare::preprocessCount()) << "the second render preprocessed the ghosts again";
    EXPECT_EQ(traces, LensFlare::gpuTraceCount()) << "the second render traced the lens again";
}

TEST_F(LensFlareGpuRegionTest, NoFloatBlendPlacesItOnTheCpu)
{
    if (!gpuOrSkip()) {
        return;
    }
    const NoRasterFloatBlend noBlend;
    const NodePtr flare = makeFlare();
    ASSERT_TRUE(flare != nullptr);
    ASSERT_NO_FATAL_FAILURE(expectPlacedOnTheCpu(flare));

    // With a colour plane that draws nothing, only the flare layer in the same task needs the blend.
    ASSERT_TRUE(setKnobValue(flare, kLensFlareParamOutput, std::string(kLensFlareOutputStarburst)));
    ASSERT_NO_FATAL_FAILURE(expectPlacedOnTheCpu(flare, everyFlarePlane()));

    // The starburst is compute only, so a device that cannot blend still renders it.
    ASSERT_NO_FATAL_FAILURE(expectParity(flare, true, false));
}

TEST_F(LensFlareGpuRegionTest, ConnectedDepthPlacesItOnTheCpu)
{
    if (!gpuOrSkip()) {
        return;
    }
    const NodePtr flare = makeFlare();
    ASSERT_TRUE(flare != nullptr);
    const NodePtr depth = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD), PLUGIN_MAJOR_NATRON_CHECKERBOARD);
    ASSERT_TRUE(depth != nullptr);
    connectNodes(depth, flare, kLensFlareInputDepth, true);
    expectPlacedOnTheCpu(flare);
}

TEST_F(LensFlareGpuRegionTest, GhostApertureInputIsReadOnTheGpu)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    expectApertureReadOnTheGpu(kLensFlareInputGhostAperture, std::string(kLensFlareGhostAperturePrefix) + "ImageStrength", kLensFlareOutputFlare,
                               kCheckerGhostAperturePixelTolerance, kLensFlareOutputComp);
}

TEST_F(LensFlareGpuRegionTest, StarburstApertureInputIsReadOnTheGpu)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    expectApertureReadOnTheGpu(kLensFlareInputStarburstAperture, std::string(kLensFlareStarburstAperturePrefix) + "ImageStrength", kLensFlareOutputComp);
}

TEST_F(LensFlareGpuRegionTest, DefaultLensMatchesTheCpuPerPixel)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    const NodePtr flare = makeFlare();
    ASSERT_TRUE(flare != nullptr);
    expectParity(flare, true);
}

// Float tracing moves grazing rays by more than a pixel, so only the energy is held to the CPU's.
TEST_F(LensFlareGpuRegionTest, GrazingLensMatchesTheCpuEnergy)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    const NodePtr flare = makeFlare();
    ASSERT_TRUE(flare != nullptr);
    ASSERT_TRUE(setKnobValue(flare, "lens", std::string(kGrazingLens)));
    expectParity(flare, false);
}

TEST_F(LensFlareGpuRegionTest, AbortBetweenGhostPassesEndsTheFrameWithinASecond)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    const NodePtr flare = makeFlare();
    ASSERT_TRUE(flare != nullptr);

    clearCaches();
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(flare, &run, &error)) << error;
    placeOnGpu(&run, flare);
    ASSERT_EQ(1u, run.graph.regions.size());

    const std::uint64_t passesBefore = gpu::lensFlareRasterPassCount();
    QElapsedTimer clock;
    std::atomic<int> batchesRun { 0 };
    std::atomic<qint64> abortedAtMs { -1 };
    const AbortableRenderInfoPtr abortInfo = run.abortInfo;
    {
        const SplitEveryCharge split([&]() {
            if (batchesRun.fetch_add(1) == 0) {
                abortedAtMs = clock.elapsed();
                abortInfo->setAborted();
            }
        });
        clock.start();
        run.future = _scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);
        while (!run.future->isFinished() && (clock.elapsed() < kRegionFrameTimeoutMs)) {
            QThread::msleep(1);
        }
        if (!run.future->isFinished()) {
            // A frame that never ends is leaked rather than waited on, so that it fails the test instead of wedging it.
            new FrameFuturePtr(run.future);
            FAIL() << "the frame did not end once aborted";
        }
    }
    const qint64 endedMs = clock.elapsed();
    const std::uint64_t passes = gpu::lensFlareRasterPassCount() - passesBefore;
    ASSERT_GE(abortedAtMs.load(), 0) << "no command buffer finished before the frame ended";
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, run.future->wait());
    EXPECT_LT(endedMs - abortedAtMs.load(), kAbortDeadlineMs);
    ASSERT_GT(passes, 1u) << "the ghosts were drawn in one pass, so no stop could fall between them";
    EXPECT_GE(batchesRun.load(), 1);
    // Every pass ends a command buffer, and one more holds the work after the last.
    EXPECT_LT((std::uint64_t)batchesRun.load(), passes) << "every recorded command buffer ran after the abort";
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_EQ(0, renderRoICallsOf(run, flare)) << "the aborted region fell back to the CPU";
    EXPECT_FALSE(appPTR->getGpuContext()->runtime()->isLost());

    ASSERT_NO_FATAL_FAILURE(expectParity(flare, true));
    EXPECT_FALSE(appPTR->getGpuContext()->runtime()->isLost());
}

// Every plane in one request renders as one task of one region, which preprocesses the light once, and each plane
// holds to the CPU's render of the same request.
TEST_F(LensFlareGpuRegionTest, EveryLayerRendersInOneTaskAndMatchesTheCpu)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    const NodePtr flare = makeFlare();
    ASSERT_TRUE(flare != nullptr);
    const std::list<ImageLayerDesc> planes = everyFlarePlane();
    const RectI window(0, 0, kRegionWidth, kRegionHeight);

    clearCaches();
    const std::uint64_t preprocessesBefore = LensFlare::preprocessCount();
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(flare, &run, &error, planes)) << error;
    placeOnGpu(&run, flare);
    ASSERT_EQ(1u, run.graph.regions.size());
    ASSERT_EQ(1u, run.graph.regions[0].members.size()) << "the planes were split over tasks";
    const int task = taskOf(run.graph, flare);
    ASSERT_GE(task, 0);
    EXPECT_EQ(planes.size(), run.graph.tasks[task].components.size());

    const std::shared_ptr<RegionReports> collected = collectRegionReports();
    ASSERT_TRUE(render(&run));
    {
        std::lock_guard<std::mutex> lock(collected->mutex);
        ASSERT_EQ(1u, collected->reports.size());
        EXPECT_EQ(1u, collected->reports[0].memberNs.size());
        EXPECT_TRUE(collected->reports[0].graphicsQueue);
        EXPECT_TRUE(collected->reports[0].cpuFallback.empty()) << collected->reports[0].cpuFallback;
    }
    EXPECT_EQ(1, run.stats->getGpuRegionsRun());
    EXPECT_EQ(0, fallbacksOf(run));
    EXPECT_EQ(0, renderRoICallsOf(run, flare)) << "the flare rendered on the CPU";
    EXPECT_EQ(preprocessesBefore + 1, LensFlare::preprocessCount()) << "the planes preprocessed the light more than once";
    const std::map<std::string, std::vector<float>> gpuPlanes = planesOf(run, window);
    EXPECT_EQ(planes.size(), gpuPlanes.size());

    clearCaches();
    std::vector<RenderedPlane> cpuPlanes;
    {
        GpuPlacementOffGuard off;
        ASSERT_TRUE(renderNodePlanesDirect(flare, kRegionTime, ViewIdx(0), 0, window, planes, &cpuPlanes, &error)) << error;
    }
    ASSERT_EQ(planes.size(), cpuPlanes.size());
    for (const RenderedPlane& plane : cpuPlanes) {
        const std::string id = plane.layer.getLayerID();
        SCOPED_TRACE(id);
        const std::map<std::string, std::vector<float>>::const_iterator found = gpuPlanes.find(id);
        ASSERT_TRUE(found != gpuPlanes.end()) << "the GPU frame has no " << id << " plane";
        expectMatches(asRgba(plane), found->second, true);
    }
}

// For information only: GPU timings are not gated.
TEST_F(LensFlareGpuRegionTest, Prints2KDefaultGpuAndCpuTimes)
{
    if (!gpuOrSkip() || !rasterRegionsOrSkip()) {
        return;
    }
    const int width = 2048;
    const int height = 1080;
    getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, width, height, "lensFlareGpu2K", 1.));
    const NodePtr flare = createNode(QString::fromUtf8(PLUGINID_NATRON_LENSFLARE), PLUGIN_MAJOR_NATRON_LENSFLARE);
    ASSERT_TRUE(flare != nullptr);
    const RectI window(0, 0, width, height);
    const std::list<ImageLayerDesc> colour(1, ImageLayerDesc::getRGBAComponents());

    clearCaches();
    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(flare, &run, &error, colour, window)) << error;
    placeOnGpu(&run, flare);
    ASSERT_EQ(1u, run.graph.regions.size());
    QElapsedTimer gpuClock;
    gpuClock.start();
    ASSERT_TRUE(render(&run));
    const qint64 gpuMs = gpuClock.elapsed();
    EXPECT_EQ(0, renderRoICallsOf(run, flare)) << "the flare rendered on the CPU, so the GPU time is not the GPU's";

    clearCaches();
    std::vector<RenderedPlane> cpuPlanes;
    qint64 cpuMs = 0;
    {
        GpuPlacementOffGuard off;
        QElapsedTimer cpuClock;
        cpuClock.start();
        ASSERT_TRUE(renderNodePlanesDirect(flare, kRegionTime, ViewIdx(0), 0, window, colour, &cpuPlanes, &error)) << error;
        cpuMs = cpuClock.elapsed();
    }
    std::printf("[   NOTE   ] LensFlare at %dx%d with default settings, caches cleared: GPU %lld ms, CPU %lld ms\n", width, height, (long long)gpuMs, (long long)cpuMs);
}

#else // NATRON_HAVE_GPU

TEST(LensFlareGpu, TracedPositionsMatchTheCpu)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
