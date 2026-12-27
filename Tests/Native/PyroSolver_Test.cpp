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

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <openvdb/openvdb.h>

#include <QCoreApplication>
#include <QString>
#include <QThreadPool>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "GeoRenderTestEffect.h"
#include "Native/NativeGpuParity.h"
#include "Native/PyroMicrosolverTestSupport.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Loop/GeoSimCache.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestSelector.h"

#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_USING

namespace {

constexpr double kStepVoxel = 0.1;
constexpr double kBuoyancy = 8.;

struct DensityMoments {
    double mass = 0.;
    double meanY = 0.;
    double maxAbsX = 0.;
};

DensityMoments
densityMoments(const SparseTileField& field)
{
    DensityMoments m;
    const int density = field.scalarFieldIndex(kPyroDensityField);
    if (density < 0) {
        return m;
    }
    const float* data = field.scalarData(density);
    double weightedY = 0.;
    for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
        const SparseTileCoord c = field.topology().coordOf(static_cast<std::int32_t>(slot));
        for (int z = 0; z < kSparseTileDim; ++z) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int x = 0; x < kSparseTileDim; ++x) {
                    const float d = data[slot * kSparseTileVoxels + sparseTileVoxelOffset(x, y, z)];
                    if (d <= 0.f) {
                        continue;
                    }
                    const SparseTileVec3d world = field.indexToWorld({ (double)(c.x * kSparseTileDim + x), (double)(c.y * kSparseTileDim + y),
                                                                       (double)(c.z * kSparseTileDim + z) });
                    m.mass += d;
                    weightedY += d * world[1];
                    m.maxAbsX = std::max(m.maxAbsX, std::abs(world[0]));
                }
            }
        }
    }
    m.meanY = (m.mass > 0.) ? weightedY / m.mass : 0.;

    return m;
}

// A ball of density 1 and radius `radius` voxels around the origin.
SparseTileField
ballField(int radius)
{
    SparseTileField field = pyroMakeField(kStepVoxel, 1.);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    const int tiles = (radius + kSparseTileDim - 1) / kSparseTileDim;
    std::vector<SparseTileCoord> coords;
    for (int x = -tiles; x < tiles; ++x) {
        for (int y = -tiles; y < tiles; ++y) {
            for (int z = -tiles; z < tiles; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }
    field.setActiveTiles(coords);
    for (int i = -radius; i <= radius; ++i) {
        for (int j = -radius; j <= radius; ++j) {
            for (int k = -radius; k <= radius; ++k) {
                if ((i * i + j * j + k * k) <= radius * radius) {
                    (void)field.setScalarValue(density, i, j, k, 1.f);
                }
            }
        }
    }

    return field;
}

// Adds strength * density * dt to every velocity y face, the density clamped to [0, 1].
PyroMicrosolverStepConstPtr
lift(double strength)
{
    PyroBuoyancySettings s;
    s.buoyancyScale = 0.;
    s.gravityAcceleration = 1.;
    s.gravityDirection = { 0., 1., 0. };
    s.densityInfluencesGravity = true;
    s.gravityScale = strength;
    s.densityRamp = { 0.f, 1.f };

    return std::make_shared<PyroBuoyancyStep>(s);
}

// The largest difference between the densities of two fields of the same tiles.
double
largestDensityDifference(const SparseTileField& a,
                         const SparseTileField& b)
{
    EXPECT_EQ(a.tileCount(), b.tileCount());
    const float* da = a.scalarData(a.scalarFieldIndex(kPyroDensityField));
    const float* db = b.scalarData(b.scalarFieldIndex(kPyroDensityField));
    double largest = 0.;
    for (std::size_t slot = 0; slot < a.tileCount(); ++slot) {
        const std::int32_t other = b.topology().slotOf(a.topology().coordOf(static_cast<std::int32_t>(slot)));
        EXPECT_GE(other, 0);
        if (other < 0) {
            return 1e30;
        }
        for (int v = 0; v < kSparseTileVoxels; ++v) {
            largest = std::max(largest, (double)std::abs(da[slot * kSparseTileVoxels + v] - db[static_cast<std::size_t>(other) * kSparseTileVoxels + v]));
        }
    }

    return largest;
}

// A dense box from y = -1.6 to 3.2, so the field's tiles never change and CPU and GPU runs line up.
PyroStepSettings
denseSettings()
{
    PyroStepSettings s;
    s.bounds.limitMaximumSize = true;
    s.bounds.dense = true;
    s.bounds.size = { 3.2, 4.8, 3.2 };
    s.bounds.center = { 0., 0.8, 0. };
    s.maxSubsteps = 2;

    return s;
}

} // namespace

TEST(PyroStep, BuoyancyMakesDensityRise)
{
    PyroStepper stepper(ballField(5));
    const PyroStepSettings settings = denseSettings();
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(kBuoyancy) });

    // Microsolvers run after the advection, and the still first frame takes a single substep, so the
    // smoke only starts moving on the second frame.
    std::string error;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, settings, hooks, NULL, &error)) << error;
    ASSERT_TRUE(stepper.syncHost(&error)) << error;
    double previous = densityMoments(stepper.field()).meanY;
    for (int frame = 2; frame <= 6; ++frame) {
        ASSERT_EQ(PyroStepResult::eOk, stepper.step(frame, settings, hooks, NULL, &error)) << error;
        ASSERT_TRUE(stepper.syncHost(&error)) << error;
        const double y = densityMoments(stepper.field()).meanY;
        EXPECT_GT(y, previous) << "frame " << frame;
        previous = y;
    }
}

TEST(PyroStep, StaticBoundsKeepTheFirstActiveSet)
{
    PyroStepSettings settings = denseSettings();
    settings.staticBounds = true;
    PyroStepper stepper(ballField(3));
    std::string error;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, settings, PyroStepHooks(), NULL, &error)) << error;
    const std::size_t tiles = stepper.field().tileCount();

    settings.bounds.size = { 0.8, 0.8, 0.8 };
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(2, settings, PyroStepHooks(), NULL, &error)) << error;
    EXPECT_EQ(tiles, stepper.field().tileCount());
}

TEST(PyroStep, NewlyOccupiedResetsListedFieldsInNewTiles)
{
    PyroStepSettings settings;
    settings.sourceOnly = true;
    settings.bounds.referenceFields = { kPyroDensityField };
    settings.bounds.referenceThreshold = 0.5f;
    settings.bounds.padding = 1.;
    settings.bounds.extrapolateVelocityIntoNewTiles = true;
    settings.bounds.blendwidth = 10.;
    settings.resetFields = { kSparseTileVelocityGridName };

    const auto run = [&](PyroResetRule rule) {
        SparseTileField field = ballField(3);
        for (int axis = 0; axis < 3; ++axis) {
            float* data = field.velocityData(axis);
            std::fill(data, data + field.velocityTileCount() * (std::size_t)kSparseTileVoxels, axis == 0 ? 1.f : 0.f);
        }
        const std::size_t tilesBefore = field.velocityTileCount();
        PyroStepper stepper(std::move(field));
        settings.resetRule = rule;
        std::string error;
        EXPECT_EQ(PyroStepResult::eOk, stepper.step(1, settings, PyroStepHooks(), NULL, &error)) << error;
        EXPECT_TRUE(stepper.syncHost(&error)) << error;
        const SparseTileField& out = stepper.field();
        EXPECT_GT(out.velocityTileCount(), tilesBefore);

        // The largest |vel.x| over the new tiles, and the smallest over the old ones. A face tile
        // that became a core tile is new even though its coordinate was already active.
        float newMax = 0.f;
        float oldMin = 1.f;
        const float* vx = out.velocityData(0);
        const std::vector<std::int32_t>& previous = out.velocityPreviousSlots();
        for (std::size_t slot = 0; slot < out.velocityTileCount(); ++slot) {
            const bool old = previous[slot] >= 0;
            for (std::size_t v = slot * (std::size_t)kSparseTileVoxels; v < (slot + 1) * (std::size_t)kSparseTileVoxels; ++v) {
                if (old) {
                    oldMin = std::min(oldMin, std::abs(vx[v]));
                } else {
                    newMax = std::max(newMax, std::abs(vx[v]));
                }
            }
        }

        return std::make_pair(newMax, oldMin);
    };
    const std::pair<float, float> extrapolated = run(PyroResetRule::eDisabled);
    EXPECT_GT(extrapolated.first, 0.f);
    EXPECT_EQ(1.f, extrapolated.second);

    const std::pair<float, float> cleared = run(PyroResetRule::eNewlyOccupied);
    EXPECT_EQ(0.f, cleared.first);
    EXPECT_EQ(1.f, cleared.second);
}

TEST(PyroStep, CpuAndGpuAgreeAtFrameTen)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const PyroStepSettings settings = denseSettings();
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(kBuoyancy) });

    PyroStepper cpu(ballField(5));
    PyroStepper gpu(ballField(5));
    gpu.setGpu(&rt->runtime());
    for (int frame = 1; frame <= 10; ++frame) {
        std::string error;
        ASSERT_EQ(PyroStepResult::eOk, cpu.step(frame, settings, hooks, NULL, &error)) << error;
        ASSERT_EQ(PyroStepResult::eOk, gpu.step(frame, settings, hooks, NULL, &error)) << error;
    }
    std::string error;
    ASSERT_TRUE(gpu.syncHost(&error)) << error;
    EXPECT_TRUE(gpu.usesGpu());

    const SparseTileField& a = cpu.field();
    const SparseTileField& b = gpu.field();
    EXPECT_LT(largestDensityDifference(a, b), 1e-2);
    const DensityMoments ma = densityMoments(a);
    const DensityMoments mb = densityMoments(b);
    EXPECT_NEAR(ma.mass, mb.mass, 1e-3 * ma.mass);
    EXPECT_NEAR(ma.meanY, mb.meanY, 1e-3);
#endif
}

TEST(PyroStep, MadeMicrosolversAgreeOnTheCpuAndTheGpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!pyrotest::createRampRuntime(rt)) {
        return;
    }
    PyroWindSettings wind;
    wind.windSpeed = 1.;
    const PyroStepSettings settings = denseSettings();
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = [wind](const SparseTileField&,
                                    const PyroSubstep&) {
        return std::vector<PyroMicrosolverStepConstPtr> { std::make_shared<PyroWindStep>(wind), std::make_shared<pyrotest::AddVelocityStep>(1, 0.1f, 0.f) };
    };

    PyroStepper cpu(ballField(5));
    PyroStepper gpu(ballField(5));
    gpu.setGpu(&rt->runtime());
    for (int frame = 1; frame <= 6; ++frame) {
        std::string error;
        PyroStepStats stats;
        ASSERT_EQ(PyroStepResult::eOk, cpu.step(frame, settings, hooks, NULL, &error)) << error;
        ASSERT_EQ(PyroStepResult::eOk, gpu.step(frame, settings, hooks, &stats, &error)) << error;
        EXPECT_TRUE(stats.cpuReason.empty()) << stats.cpuReason;
        EXPECT_EQ(-1, stats.cpuMicrosolver);
    }
    std::string error;
    ASSERT_TRUE(gpu.syncHost(&error)) << error;
    EXPECT_LT(largestDensityDifference(cpu.field(), gpu.field()), 1e-2);
    const DensityMoments a = densityMoments(cpu.field());
    const DensityMoments b = densityMoments(gpu.field());
    EXPECT_GT(a.meanY, densityMoments(ballField(5)).meanY + 0.01);
    EXPECT_NEAR(a.mass, b.mass, 1e-3 * a.mass);
    EXPECT_NEAR(a.meanY, b.meanY, 1e-3);
#endif
}

TEST(PyroStep, AMadeStepWithoutAGpuFormSolvesOnlyItsFrameOnTheCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!pyrotest::createRampRuntime(rt)) {
        return;
    }
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = [](const SparseTileField&,
                                const PyroSubstep& sub) {
        std::vector<PyroMicrosolverStepConstPtr> steps = { std::make_shared<pyrotest::AddVelocityStep>(1, 0.1f, 0.f) };
        if (sub.frame == 1) {
            steps.push_back(std::make_shared<pyrotest::CpuOnlyStep>());
        }

        return steps;
    };
    PyroStepper stepper(ballField(5));
    stepper.setGpu(&rt->runtime());
    std::string error;
    PyroStepStats stats;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, denseSettings(), hooks, &stats, &error)) << error;
    EXPECT_FALSE(stats.cpuReason.empty());
    EXPECT_EQ(1, stats.cpuMicrosolver);
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(2, denseSettings(), hooks, &stats, &error)) << error;
    EXPECT_TRUE(stats.cpuReason.empty()) << stats.cpuReason;
    EXPECT_EQ(-1, stats.cpuMicrosolver);
#endif
}

TEST(PyroSolverResume, AFrameStoppedPartWayGoesOnFromTheLastSolvedFrame)
{
    PyroStepSettings settings = denseSettings();
    settings.maxSubsteps = 4;
    settings.fixedSubsteps = true;
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(kBuoyancy) });

    PyroStepper whole(ballField(5));
    PyroStepper stopped(ballField(5));
    std::string error;
    ASSERT_EQ(PyroStepResult::eOk, whole.step(1, settings, hooks, NULL, &error)) << error;
    ASSERT_EQ(PyroStepResult::eOk, stopped.step(1, settings, hooks, NULL, &error)) << error;
    ASSERT_TRUE(stopped.syncHost(&error)) << error;
    GeoDetailBuilder builder;
    (void)sparseTileExportToDetail(stopped.field(), builder);
    const GeoDetailConstPtr frameOne = std::make_shared<const GeoDetail>(builder.finish());
    const DensityMoments one = densityMoments(stopped.field());

    // The abort lands inside the second substep; counting polls would tie the stop to how often
    // the step polls.
    PyroStepHooks stopping = hooks;
    bool stop = false;
    stopping.makeMicrosolvers = [&stop, &hooks](const SparseTileField& field,
                                                const PyroSubstep& sub) {
        stop = stop || (sub.index == 1);

        return hooks.makeMicrosolvers(field, sub);
    };
    stopping.aborted = [&stop]() {
        return stop;
    };
    PyroStepStats stats;
    ASSERT_EQ(PyroStepResult::eAborted, stopped.step(2, settings, stopping, &stats, &error)) << error;
    EXPECT_EQ(2, stats.substeps);
    ASSERT_TRUE(stopped.syncHost(&error)) << error;
    EXPECT_GT(densityMoments(stopped.field()).meanY, one.meanY) << "the stopped substeps changed nothing";

    std::unique_ptr<PyroStepper> resumed = PyroSolver::stepperFrom(frameOne, kStepVoxel, 1., &error);
    ASSERT_TRUE(resumed.get() != NULL) << error;
    const DensityMoments restored = densityMoments(resumed->field());
    EXPECT_NEAR(one.mass, restored.mass, 1e-6 * one.mass);
    EXPECT_NEAR(one.meanY, restored.meanY, 1e-6);

    ASSERT_EQ(PyroStepResult::eOk, resumed->step(2, settings, hooks, NULL, &error)) << error;
    ASSERT_EQ(PyroStepResult::eOk, whole.step(2, settings, hooks, NULL, &error)) << error;
    ASSERT_TRUE(resumed->syncHost(&error)) << error;
    ASSERT_TRUE(whole.syncHost(&error)) << error;
    const DensityMoments a = densityMoments(whole.field());
    const DensityMoments b = densityMoments(resumed->field());
    EXPECT_NEAR(a.mass, b.mass, 1e-3 * a.mass);
    EXPECT_NEAR(a.meanY, b.meanY, 1e-3);

    std::unique_ptr<PyroStepper> empty = PyroSolver::stepperFrom(GeoDetailConstPtr(), kStepVoxel, 1., &error);
    ASSERT_TRUE(empty.get() != NULL) << error;
    EXPECT_EQ(0u, empty->field().tileCount());
}

namespace {

// The largest difference between two fields' velocity lattice arrays: the velocity when
// @p staggered is empty, else the staggered field of that name. Both fields must have the same tiles.
double
largestStaggeredDifference(const SparseTileField& a,
                           const SparseTileField& b,
                           const std::string& staggered)
{
    const int fa = staggered.empty() ? -1 : a.staggeredFieldIndex(staggered);
    const int fb = staggered.empty() ? -1 : b.staggeredFieldIndex(staggered);
    EXPECT_EQ(fa < 0, fb < 0);
    EXPECT_EQ(a.velocityTileCount(), b.velocityTileCount());
    if ((a.velocityTileCount() != b.velocityTileCount()) || ((fa < 0) != (fb < 0)) || (!staggered.empty() && (fa < 0))) {
        return 1e30;
    }
    double largest = 0.;
    for (int axis = 0; axis < 3; ++axis) {
        const float* da = (fa < 0) ? a.velocityData(axis) : a.staggeredData(fa, axis);
        const float* db = (fb < 0) ? b.velocityData(axis) : b.staggeredData(fb, axis);
        for (std::size_t slot = 0; slot < a.velocityTileCount(); ++slot) {
            const std::int32_t other = b.velocityTopology().slotOf(a.velocityTopology().coordOf(static_cast<std::int32_t>(slot)));
            EXPECT_GE(other, 0);
            if (other < 0) {
                return 1e30;
            }
            for (int v = 0; v < kSparseTileVoxels; ++v) {
                largest = std::max(largest, (double)std::abs(da[slot * kSparseTileVoxels + v] - db[static_cast<std::size_t>(other) * kSparseTileVoxels + v]));
            }
        }
    }

    return largest;
}

} // namespace

// Single-Project's reflection is state a frame hands to the next, so a frame solved from a saved
// frame must find it where a continuous solve left it.
TEST(PyroSolverResume, SingleProjectGoesOnWithTheSavedReflection)
{
    PyroStepSettings settings = denseSettings();
    settings.maxSubsteps = 2;
    settings.fixedSubsteps = true;
    settings.project.reflection = PyroAdvectionReflection::eSingleProject;
    settings.project.reflectionAmount = 1.;
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = pyrotest::fixedMicrosolvers({ lift(kBuoyancy) });

    PyroStepper whole(ballField(5));
    std::string error;
    for (int frame = 1; frame <= 2; ++frame) {
        ASSERT_EQ(PyroStepResult::eOk, whole.step(frame, settings, hooks, NULL, &error)) << error;
    }
    ASSERT_TRUE(whole.syncHost(&error)) << error;
    const int carried = whole.field().staggeredFieldIndex(kPyroReflectionField);
    ASSERT_GE(carried, 0);
    double largest = 0.;
    for (int axis = 0; axis < 3; ++axis) {
        const float* r = whole.field().staggeredData(carried, axis);
        for (std::size_t i = 0; i < whole.field().velocityTileCount() * kSparseTileVoxels; ++i) {
            largest = std::max(largest, (double)std::abs(r[i]));
        }
    }
    ASSERT_GT(largest, 0.) << "the reflection is empty, so the resume would not test it";

    GeoDetailBuilder builder;
    (void)sparseTileExportToDetail(whole.field(), builder);
    const GeoDetailConstPtr saved = std::make_shared<const GeoDetail>(builder.finish());
    // As a checkpoint does, so tiles that hold only the background come back too.
    std::vector<SparseTileCoord> tiles;
    for (std::size_t slot = 0; slot < whole.field().tileCount(); ++slot) {
        tiles.push_back(whole.field().topology().coordOf(static_cast<std::int32_t>(slot)));
    }
    std::unique_ptr<PyroStepper> resumed = PyroSolver::stepperFrom(saved, kStepVoxel, 1., &error, tiles);
    ASSERT_TRUE(resumed.get() != NULL) << error;
    EXPECT_EQ(0., largestStaggeredDifference(whole.field(), resumed->field(), kPyroReflectionField));
    EXPECT_EQ(0., largestStaggeredDifference(whole.field(), resumed->field(), std::string()));

    for (int frame = 3; frame <= 4; ++frame) {
        ASSERT_EQ(PyroStepResult::eOk, whole.step(frame, settings, hooks, NULL, &error)) << error;
        ASSERT_EQ(PyroStepResult::eOk, resumed->step(frame, settings, hooks, NULL, &error)) << error;
    }
    ASSERT_TRUE(whole.syncHost(&error)) << error;
    ASSERT_TRUE(resumed->syncHost(&error)) << error;
    EXPECT_LE(largestDensityDifference(whole.field(), resumed->field()), 1e-5);
    EXPECT_LE(largestStaggeredDifference(whole.field(), resumed->field(), std::string()), 1e-5);
    EXPECT_LE(largestStaggeredDifference(whole.field(), resumed->field(), kPyroReflectionField), 1e-5);
}

#ifdef NATRON_HAVE_GPU
namespace {

// Installs a forced GPU context for its lifetime: the application's own may refuse the device, as
// Auto ignores CPU-type ones.
class ForcedGpuContext {
public:
    ForcedGpuContext()
    {
        GpuContextOptions options;
        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        std::shared_ptr<std::string> unavailable = std::make_shared<std::string>();
        options.infoLog = [unavailable](const std::string& line) {
            *unavailable = line;
        };
        std::unique_ptr<GpuContext> forced(new GpuContext(options));
        if (!forced->waitForInit(std::chrono::seconds(60)) || !forced->isAvailable()) {
            _reason = unavailable->empty() ? std::string("no Vulkan device") : *unavailable;

            return;
        }
        _previous = appPTR->swapGpuContextForTests(std::move(forced));
        _installed = true;
    }

    ~ForcedGpuContext()
    {
        if (_installed) {
            std::unique_ptr<GpuContext> forced = appPTR->swapGpuContextForTests(std::move(_previous));
            forced.reset();
        }
    }

    ForcedGpuContext(const ForcedGpuContext&) = delete;
    ForcedGpuContext& operator=(const ForcedGpuContext&) = delete;

    bool installed() const { return _installed; }
    const std::string& reason() const { return _reason; }

private:
    std::unique_ptr<GpuContext> _previous;
    bool _installed = false;
    std::string _reason;
};

} // namespace
#endif

class PyroSolverTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    // A sphere of `radius` around the origin, as a fog volume named density of `voxelSize`.
    NodePtr sphereVolume(double radius,
                         double voxelSize)
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        if (!sphere || !volume) {
            return NodePtr();
        }
        setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        setDouble(sphere, kGeoPrimitiveParamSphereRadius, radius);
        connectNodes(sphere, volume, 0, true);
        setBool(volume, kVDBFromPolygonsParamFogVDB, true);
        setBool(volume, kVDBFromPolygonsParamDistanceVDB, false);
        setDouble(volume, kVDBFromPolygonsParamVoxelSize, voxelSize);

        return volume;
    }

    // A PyroSolver of `voxelSize` sourcing `source`, its Dense box 2.4 wide around the origin.
    NodePtr solverOn(const NodePtr& source,
                     double voxelSize,
                     PyroSimulationTypeEnum type = ePyroSimulationSparse)
    {
        NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
        if (!node) {
            return node;
        }
        connectNodes(source, node, 0, true);
        setDouble(node, kPyroSolverParamVoxelSize, voxelSize);
        setChoice(node, kPyroSolverParamSimulationType, (int)type);
        for (int d = 0; d < 3; ++d) {
            setDouble(node, kPyroSolverParamSize, 2.4, d);
            setDouble(node, kPyroSolverParamCenter, 0., d);
        }

        return node;
    }

    static std::shared_ptr<PyroSolver> solver(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<PyroSolver>(node->getEffectInstance());
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setString(const NodePtr& node,
                          const std::string& name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value,
                          int dimension = 0)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error,
                                          const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfoPtr())
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo ? abortInfo : AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

    // The bound only guards against a hang: a debug build can take tens of seconds a frame.
    static bool waitForSolvedFrames(const PyroSolver& pyro,
                                    std::uint64_t count,
                                    const std::atomic<bool>& walkEnded)
    {
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        while (pyro.getSolvedFrameCount() < count) {
            if (walkEnded.load()) {
                return pyro.getSolvedFrameCount() >= count;
            }
            if (std::chrono::steady_clock::now() - start > std::chrono::minutes(10)) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        return true;
    }

    // The output at `time` read back into a field of `voxelSize`.
    DensityMoments solvedAt(const NodePtr& node,
                            double time,
                            double voxelSize)
    {
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &detail, &error)) << error;
        EXPECT_TRUE(detail != NULL);
        if (!detail) {
            return DensityMoments();
        }
        SparseTileField field = pyroMakeField(voxelSize, 1.);
        EXPECT_TRUE(sparseTileImportFromDetail(field, *detail, &error)) << error;

        return densityMoments(field);
    }

    NodePtr push(double velocity)
    {
        NodePtr node = add(kPyroTestPushMicrosolverID);
        if (node) {
            setDouble(node, kPyroTestPushParamVelocity, velocity);
        }

        return node;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(PyroSolverTest, OutputIsEmptyBeforeStartFrame)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.1), 0.1);
    ASSERT_TRUE(node != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 0., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    EXPECT_TRUE(detail->primitiveMap().empty());
    EXPECT_EQ(0u, solver(node)->getSolvedFrameCount());
}

TEST_F(PyroSolverTest, SourcesTheInputAtStartFrame)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.1), 0.1);
    ASSERT_TRUE(node != NULL);
    const DensityMoments m = solvedAt(node, 1., 0.1);
    EXPECT_GT(m.mass, 0.);
    EXPECT_EQ(1u, solver(node)->getSolvedFrameCount());
}

TEST_F(PyroSolverTest, CachedFrameRunsNoStep)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    for (int frame = 1; frame <= 20; ++frame) {
        (void)solvedAt(node, frame, 0.2);
    }
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    EXPECT_EQ(20u, pyro->getSolvedFrameCount());
    EXPECT_EQ(20u, pyro->getSimCache().ramFrameCount());

    (void)solvedAt(node, 10., 0.2);
    EXPECT_EQ(20u, pyro->getSolvedFrameCount());
}

TEST_F(PyroSolverTest, KeptFramesAndTheOutputAreReadFromTheCache)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    EXPECT_TRUE(pyro->getKeptFrames().empty());
    EXPECT_FALSE(pyro->outputKeptFrame(1));

    for (int frame = 1; frame <= 6; ++frame) {
        (void)solvedAt(node, frame, 0.2);
    }
    const std::map<int, bool> kept = pyro->getKeptFrames();
    ASSERT_EQ(6u, kept.size());
    for (int frame = 1; frame <= 6; ++frame) {
        EXPECT_EQ(1u, kept.count(frame)) << frame;
    }
    EXPECT_FALSE(pyro->outputKeptFrame(6));

    // Whether the engine's geometry cache or the solver answers, frame 3 is one kept.
    (void)solvedAt(node, 3., 0.2);
    EXPECT_TRUE(pyro->outputKeptFrame(3));
    EXPECT_EQ(6u, pyro->getSolvedFrameCount());
    // The engine's geometry cache may show frame 6 again without asking the solver.
    EXPECT_TRUE(pyro->outputKeptFrame(6));

    setDouble(node, kPyroSolverParamTimeScale, 0.5);
    (void)node->getHashValue();
    EXPECT_TRUE(pyro->getKeptFrames().empty());
    (void)solvedAt(node, 2., 0.2);
    const std::map<int, bool> edited = pyro->getKeptFrames();
    EXPECT_EQ(2u, edited.size());
    EXPECT_EQ(0u, edited.count(3));
    EXPECT_FALSE(pyro->outputKeptFrame(2));

    pyro->resetSimulation();
    (void)solvedAt(node, 1., 0.2);
    EXPECT_EQ(1u, pyro->getKeptFrames().size());
}

TEST_F(PyroSolverTest, EditResetsTheSimulation)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    (void)solvedAt(node, 5., 0.2);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_EQ(5u, pyro->getSolvedFrameCount());

    setDouble(node, kPyroSolverParamTimeScale, 0.5);
    (void)solvedAt(node, 5., 0.2);
    EXPECT_EQ(10u, pyro->getSolvedFrameCount());

    pyro->resetSimulation();
    (void)solvedAt(node, 3., 0.2);
    EXPECT_EQ(13u, pyro->getSolvedFrameCount());
}

TEST_F(PyroSolverTest, LimitMaximumSizeClipsTheActiveRegion)
{
    NodePtr source = sphereVolume(1., 0.05);
    ASSERT_TRUE(source != NULL);
    NodePtr open = solverOn(source, 0.05);
    NodePtr clipped = solverOn(source, 0.05);
    ASSERT_TRUE(open != NULL);
    ASSERT_TRUE(clipped != NULL);
    setBool(clipped, kPyroSolverParamLimitMaximumSize, true);
    setDouble(clipped, kPyroSolverParamSize, 0.8, 0);

    const double tile = 0.05 * kSparseTileDim;
    const DensityMoments wide = solvedAt(open, 1., 0.05);
    const DensityMoments narrow = solvedAt(clipped, 1., 0.05);
    EXPECT_GT(wide.maxAbsX, 0.9);
    EXPECT_GT(narrow.mass, 0.);
    EXPECT_LE(narrow.maxAbsX, 0.4 + tile);
}

TEST_F(PyroSolverTest, MinimalGpuKeepsNoCacheAndMatchesDense)
{
    NodePtr source = sphereVolume(0.5, 0.2);
    ASSERT_TRUE(source != NULL);
    NodePtr minimal = solverOn(source, 0.2, ePyroSimulationMinimalGpu);
    NodePtr dense = solverOn(source, 0.2, ePyroSimulationDense);
    ASSERT_TRUE(minimal != NULL);
    ASSERT_TRUE(dense != NULL);

    DensityMoments a;
    for (int frame = 1; frame <= 20; ++frame) {
        a = solvedAt(minimal, frame, 0.2);
    }
    const std::shared_ptr<PyroSolver> pyro = solver(minimal);
    EXPECT_EQ(20u, pyro->getSolvedFrameCount());
    EXPECT_EQ(0u, pyro->getSimCache().ramFrameCount());

    const DensityMoments b = solvedAt(dense, 20., 0.2);
    EXPECT_GT(b.mass, 0.);
    EXPECT_NEAR(a.mass, b.mass, 1e-3 * b.mass);
    EXPECT_NEAR(a.meanY, b.meanY, 1e-3);
}

TEST_F(PyroSolverTest, ModeKnobsAreDisabledNotHidden)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2, ePyroSimulationMinimalGpu);
    ASSERT_TRUE(node != NULL);
    const char* minimalOff[] = { kPyroSolverParamUseGpu, kPyroSolverParamCflCondition, kPyroSolverParamCacheSimulation,
                                 kPyroSolverParamCacheMemory, kPyroSolverParamLimitMaximumSize, kPyroSolverParamPadding,
                                 kPyroSolverParamLimitSourceRange };
    for (const char* name : minimalOff) {
        KnobIPtr knob = node->getKnobByName(name);
        ASSERT_TRUE(knob != NULL) << name;
        EXPECT_FALSE(knob->isEnabled(0)) << name;
        EXPECT_FALSE(knob->getIsSecret()) << name;
    }
    setChoice(node, kPyroSolverParamSimulationType, (int)ePyroSimulationSparse);
    for (const char* name : minimalOff) {
        EXPECT_TRUE(node->getKnobByName(name)->isEnabled(0)) << name;
    }
}

class PyroSolverForcesTest
    : public PyroSolverTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        pyrotest::registerPushMicrosolverOnce();
        pyrotest::registerMicrosolverOnce<pyrotest::CpuOnlyMicrosolver>();
        PyroSolverTest::SetUp();
    }

    // The test microsolver's kernel is not in the application's GPU runtime.
    NodePtr cpuSolverOn(const NodePtr& source)
    {
        NodePtr node = solverOn(source, 0.2);
        if (node) {
            setChoice(node, kPyroSolverParamUseGpu, (int)ePyroUseGpuOff);
        }

        return node;
    }

    // cpuSolverOn() with a temperature nothing moves, which every frame notes.
    NodePtr hotSolverOn(const NodePtr& source)
    {
        NodePtr node = cpuSolverOn(source);
        if (node) {
            setString(node, NativeKnobRepeat::groupKnobName(kPyroSolverSourceGroup, 2, kPyroSolverSourceVolume), kPyroDensityField);
        }

        return node;
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    static bool saysNothingMoves(const NodePtr& node)
    {
        return messageOf(node).find("Nothing in Forces moves the smoke") != std::string::npos;
    }
};

TEST_F(PyroSolverForcesTest, AMicrosolverMovesTheSmoke)
{
    NodePtr source = sphereVolume(0.5, 0.2);
    NodePtr up = push(0.5);
    ASSERT_TRUE(source && up);
    NodePtr still = cpuSolverOn(source);
    NodePtr pushed = cpuSolverOn(source);
    ASSERT_TRUE(still && pushed);
    connectNodes(up, pushed, 2, true);

    const DensityMoments a = solvedAt(still, 6., 0.2);
    const DensityMoments b = solvedAt(pushed, 6., 0.2);
    EXPECT_GT(a.mass, 0.);
    EXPECT_GT(b.meanY, a.meanY + 0.02);
}

TEST_F(PyroSolverForcesTest, EditsInTheChainSolveAgain)
{
    NodePtr source = sphereVolume(0.5, 0.2);
    NodePtr side = sphereVolume(0.4, 0.2);
    NodePtr a = push(0.1);
    NodePtr b = push(0.2);
    ASSERT_TRUE(source && side && a && b);
    NodePtr node = cpuSolverOn(source);
    ASSERT_TRUE(node != NULL);
    connectNodes(side, a, pyrotest::kPushSideInput, true);
    connectNodes(a, b, 0, true);
    connectNodes(b, node, 2, true);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);

    (void)solvedAt(node, 1., 0.2);
    ASSERT_EQ(1u, pyro->getSolvedFrameCount());
    (void)solvedAt(node, 1., 0.2);
    EXPECT_EQ(1u, pyro->getSolvedFrameCount());

    setDouble(a, kPyroTestPushParamVelocity, 0.3);
    (void)solvedAt(node, 1., 0.2);
    EXPECT_EQ(2u, pyro->getSolvedFrameCount()) << "a microsolver's knob";

    setDouble(side, kVDBFromPolygonsParamVoxelSize, 0.15);
    (void)solvedAt(node, 1., 0.2);
    EXPECT_EQ(3u, pyro->getSolvedFrameCount()) << "a side input's knob";

    disconnectNodes(b, node, true);
    disconnectNodes(a, b, true);
    connectNodes(b, a, 0, true);
    connectNodes(a, node, 2, true);
    (void)solvedAt(node, 1., 0.2);
    EXPECT_EQ(4u, pyro->getSolvedFrameCount()) << "the order";

    const KnobBoolPtr disabled = b->getDisabledKnob();
    ASSERT_TRUE(disabled != nullptr);
    disabled->setValue(true);
    (void)solvedAt(node, 1., 0.2);
    EXPECT_EQ(5u, pyro->getSolvedFrameCount()) << "a bypass";
}

TEST_F(PyroSolverForcesTest, ADotInTheChainChangesNothing)
{
    NodePtr source = sphereVolume(0.5, 0.2);
    NodePtr up = push(0.5);
    NodePtr dot = add(PLUGINID_NATRON_DOT);
    ASSERT_TRUE(source && up && dot);
    NodePtr direct = cpuSolverOn(source);
    NodePtr dotted = cpuSolverOn(source);
    ASSERT_TRUE(direct && dotted);
    connectNodes(up, direct, 2, true);
    connectNodes(up, dot, 0, true);
    connectNodes(dot, dotted, 2, true);

    const DensityMoments a = solvedAt(direct, 4., 0.2);
    const DensityMoments b = solvedAt(dotted, 4., 0.2);
    EXPECT_GT(a.mass, 0.);
    EXPECT_EQ(a.mass, b.mass);
    EXPECT_EQ(a.meanY, b.meanY);
    EXPECT_EQ(a.maxAbsX, b.maxAbsX);
}

TEST_F(PyroSolverForcesTest, TemperatureWithNothingMovingItIsNoted)
{
    NodePtr source = sphereVolume(0.5, 0.2);
    NodePtr up = push(0.5);
    ASSERT_TRUE(source && up);
    NodePtr cold = cpuSolverOn(source);
    NodePtr hot = hotSolverOn(source);
    NodePtr moved = hotSolverOn(source);
    NodePtr stopped = hotSolverOn(source);
    ASSERT_TRUE(cold && hot && moved && stopped);
    connectNodes(up, moved, 2, true);
    setDouble(stopped, kPyroSolverParamTimeScale, 0.);

    for (const NodePtr& node : { cold, hot, moved, stopped }) {
        (void)solvedAt(node, 2., 0.2);
    }
    EXPECT_FALSE(saysNothingMoves(cold));
    EXPECT_TRUE(saysNothingMoves(hot));
    EXPECT_FALSE(saysNothingMoves(moved));
    EXPECT_FALSE(saysNothingMoves(stopped)) << "nothing would move with the time stopped";
}

TEST_F(PyroSolverForcesTest, NotesOfASolvedFrameComeBackWhenItIsShownAgain)
{
    NodePtr node = hotSolverOn(sphereVolume(0.5, 0.2));
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    (void)solvedAt(node, 3., 0.2);
    ASSERT_TRUE(saysNothingMoves(node));

    for (const int frame : { 1, 3, 3, 2 }) {
        (void)solvedAt(node, frame, 0.2);
        EXPECT_TRUE(saysNothingMoves(node)) << "frame " << frame;
    }
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 0., &detail, &error)) << error;
    EXPECT_FALSE(saysNothingMoves(node));

    setString(node, NativeKnobRepeat::groupKnobName(kPyroSolverExportGroup, 2, kPyroSolverExportField), "nowhere");
    for (const int frame : { 2, 4 }) {
        (void)solvedAt(node, frame, 0.2);
        EXPECT_TRUE(saysNothingMoves(node)) << "frame " << frame;
        EXPECT_NE(std::string::npos, messageOf(node).find("nowhere")) << "frame " << frame;
    }
    EXPECT_EQ(4u, pyro->getSolvedFrameCount());

    NodePtr up = push(0.5);
    ASSERT_TRUE(up != NULL);
    connectNodes(up, node, 2, true);
    for (const int frame : { 3, 2 }) {
        (void)solvedAt(node, frame, 0.2);
        EXPECT_FALSE(saysNothingMoves(node)) << "frame " << frame;
    }
}

TEST_F(PyroSolverForcesTest, AMicrosolverWithoutAGpuFormIsNamedAndTheNextFrameSolvesOnTheGpu)
{
#ifdef NATRON_HAVE_GPU
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    NodePtr microsolver = add(kPyroTestCpuOnlyMicrosolverID);
    ASSERT_TRUE(node && microsolver);
    setChoice(node, kPyroSolverParamUseGpu, (int)ePyroUseGpuOn);
    connectNodes(microsolver, node, 2, true);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    const std::string refusal = microsolver->getScriptName_mt_safe() + " does not run on the GPU";

    (void)solvedAt(node, 1., 0.2);
    EXPECT_NE(std::string::npos, messageOf(node).find(refusal + " (")) << messageOf(node);
    EXPECT_EQ(0u, pyro->getGpuSolvedFrameCount());

    (void)solvedAt(node, 2., 0.2);
    EXPECT_EQ(std::string::npos, messageOf(node).find(refusal)) << messageOf(node);
    EXPECT_EQ(1u, pyro->getGpuSolvedFrameCount()) << messageOf(node);

    (void)solvedAt(node, 3., 0.2);
    EXPECT_NE(std::string::npos, messageOf(node).find(refusal + ": the CPU")) << "a refusal without a reason: " << messageOf(node);
    EXPECT_EQ(1u, pyro->getGpuSolvedFrameCount());

    // The resident state may hold device buffers, which must not outlive the context.
    pyro->resetSimulation();
#endif
}

TEST_F(PyroSolverForcesTest, ANodeThatIsNotAMicrosolverIsRefusedAndFailsTheFrame)
{
    NodePtr node = cpuSolverOn(sphereVolume(0.5, 0.2));
    NodePtr shader = createShaderNode(getApp(), "cycles_principled_bsdf", getApp()->getProject());
    ASSERT_TRUE(node && shader);
    _nodes.push_back(shader);
    EXPECT_EQ(Node::eCanConnectInput_refusedNode, node->canConnectInput(shader, 2));

    // Loading a project connects without asking.
    ASSERT_TRUE(node->connectInput(shader, 2));
    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &detail, &error));
    EXPECT_NE(std::string::npos, error.find(shader->getScriptName_mt_safe())) << error;
}

TEST_F(PyroSolverTest, ExportingOnlyDensityOutputsOnePrimitive)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    for (int block = 2; block <= 3; ++block) {
        setBool(node, NativeKnobRepeat::groupKnobName(kPyroSolverExportGroup, block, kPyroSolverExportEnabled).c_str(), false);
    }

    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    ASSERT_TRUE(detail != NULL);
    std::vector<std::string> names;
    detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        EXPECT_EQ(eGeoPrimitiveVDB, detail->primitiveType(prim));
        names.push_back(std::string(geoVDBName(*detail, prim)));
    });
    ASSERT_EQ(1u, names.size());
    EXPECT_EQ(std::string(kPyroDensityField), names.front());
}

TEST_F(PyroSolverTest, VisualizeFilterStrengthOutputsTheFilterStrengthGuide)
{
    for (const bool visualize : { false, true }) {
        NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
        ASSERT_TRUE(node != NULL);
        for (int block = 2; block <= 3; ++block) {
            setBool(node, NativeKnobRepeat::groupKnobName(kPyroSolverExportGroup, block, kPyroSolverExportEnabled).c_str(), false);
        }
        setDouble(node, kPyroSolverParamHourglassAmount, 0.5);
        setBool(node, kPyroSolverParamVisualizeFilterStrength, visualize);
        const std::shared_ptr<PyroSolver> pyro = solver(node);
        ASSERT_TRUE(pyro != NULL);
        EXPECT_EQ(visualize ? std::string(kPyroFilterStrengthField) : std::string(), pyro->readStepSettings(1.).filterStrengthField);

        GeoDetailConstPtr detail;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
        ASSERT_TRUE(detail != NULL);
        std::vector<std::string> names;
        detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            names.push_back(std::string(geoVDBName(*detail, prim)));
        });
        EXPECT_EQ(1, static_cast<int>(std::count(names.begin(), names.end(), std::string(kPyroDensityField)))) << visualize;
        EXPECT_EQ(visualize ? 1 : 0, static_cast<int>(std::count(names.begin(), names.end(), std::string(kPyroFilterStrengthField)))) << visualize;
        EXPECT_EQ(visualize ? 2u : 1u, names.size()) << visualize;
    }
}

TEST_F(PyroSolverTest, ExportFieldsEditsKeepTheSolvedFrames)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 3., &detail, &error)) << error;
    ASSERT_EQ(3u, pyro->getSolvedFrameCount());
    // solveHash() is private: the frames still kept after each edit tell an edit that dropped
    // them from a render that looked them up under another hash.
    const auto keptNow = [&]() {
        int resident = 0;
        const bool hasResident = pyro->getResidentFrame(&resident);

        return std::to_string(pyro->getKeptFrames().size()) + " kept, " + std::to_string(pyro->getSimCache().ramFrameCount()) + " in RAM, resident frame " + (hasResident ? std::to_string(resident) : std::string("none"));
    };
    std::string kept = "after the first pull: " + keptNow();

    setInt(node, kPyroSolverParamFieldsToExport, 4);
    kept += "; after Fields To Export: " + keptNow();
    setString(node, NativeKnobRepeat::groupKnobName(kPyroSolverExportGroup, 4, kPyroSolverExportField).c_str(), kPyroTemperatureField);
    kept += "; after Field 4: " + keptNow();
    for (int block = 2; block <= 3; ++block) {
        setBool(node, NativeKnobRepeat::groupKnobName(kPyroSolverExportGroup, block, kPyroSolverExportEnabled).c_str(), false);
    }
    kept += "; after Export 2 and 3: " + keptNow();
    setChoice(node, NativeKnobRepeat::groupKnobName(kPyroSolverExportGroup, 1, kPyroSolverExportVisualization).c_str(), (int)ePyroExportVisualizationInvisible);
    kept += "; after Visualization 1: " + keptNow();

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 3., &detail, &error)) << error;
    EXPECT_EQ(3u, pyro->getSolvedFrameCount()) << "an Export Fields edit solved the simulation again; " << kept;
    ASSERT_TRUE(detail != NULL);
    std::vector<std::string> names;
    detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail->primitiveType(prim) == eGeoPrimitiveVDB) {
            names.push_back(std::string(geoVDBName(*detail, prim)));
        }
    });
    const std::vector<std::string> expected = { kPyroDensityField, kPyroTemperatureField };
    EXPECT_EQ(expected, names);
}

namespace {

struct TriangleInputScope {
    ~TriangleInputScope()
    {
        geoRenderTestTriangleHook() = std::function<void()>();
        geoRenderTestTriangleError().clear();
    }
};

} // namespace

TEST_F(PyroSolverTest, AnInputThatAbortsOrFailsKeepsTheSolvedState)
{
    const TriangleInputScope restore;
    NodePtr input = add(kTestPluginIDGeoRenderTriangle);
    ASSERT_TRUE(input != NULL);
    NodePtr node = solverOn(input, 0.2);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);

    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 4., &detail, &error)) << error;
    ASSERT_EQ(4u, pyro->getSolvedFrameCount());

    for (int fails = 0; fails < 2; ++fails) {
        SCOPED_TRACE(fails ? "failed" : "aborted");
        const int frame = 5 + fails;
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        if (fails) {
            geoRenderTestTriangleError() = "the input failed";
        } else {
            geoRenderTestTriangleHook() = [abortInfo]() {
                abortInfo->setAborted();
            };
        }
        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(node, (double)frame, &detail, &error, abortInfo));
        geoRenderTestTriangleHook() = std::function<void()>();
        geoRenderTestTriangleError().clear();

        int kept = 0;
        EXPECT_TRUE(pyro->getResidentFrame(&kept));
        EXPECT_EQ(frame - 1, kept);
        const std::uint64_t solved = pyro->getSolvedFrameCount();
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, (double)frame, &detail, &error)) << error;
        EXPECT_EQ(solved + 1, pyro->getSolvedFrameCount());
    }
}

TEST_F(PyroSolverForcesTest, ASideInputThatFailsKeepsTheSolvedState)
{
    const TriangleInputScope restore;
    NodePtr source = sphereVolume(0.5, 0.2);
    NodePtr side = add(kTestPluginIDGeoRenderTriangle);
    NodePtr up = push(0.5);
    ASSERT_TRUE(source && side && up);
    NodePtr node = cpuSolverOn(source);
    ASSERT_TRUE(node != NULL);
    connectNodes(side, up, pyrotest::kPushSideInput, true);
    connectNodes(up, node, 2, true);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    (void)solvedAt(node, 4., 0.2);
    ASSERT_EQ(4u, pyro->getSolvedFrameCount());

    geoRenderTestTriangleError() = "the input failed";
    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(node, 5., &detail, &error));
    EXPECT_NE(std::string::npos, error.find(up->getScriptName_mt_safe())) << error;
    geoRenderTestTriangleError().clear();

    int kept = 0;
    EXPECT_TRUE(pyro->getResidentFrame(&kept));
    EXPECT_EQ(4, kept);
    (void)solvedAt(node, 5., 0.2);
    EXPECT_EQ(5u, pyro->getSolvedFrameCount());
}

TEST_F(PyroSolverTest, AResetDuringAFrameKeepsNoFrameOfTheOldSeries)
{
    const TriangleInputScope restore;
    NodePtr input = add(kTestPluginIDGeoRenderTriangle);
    ASSERT_TRUE(input != NULL);
    NodePtr node = solverOn(input, 0.2);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);

    // The input is read during each frame's solve, after the walk's last check for an edit and
    // before the frame is kept. A render that cannot abort never runs that check at all.
    bool resetDuringFrame = false;
    geoRenderTestTriangleHook() = [&]() {
        if (!resetDuringFrame && (pyro->getSolvedFrameCount() == 2)) {
            resetDuringFrame = true;
            pyro->resetSimulation();
        }
    };
    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(node, 6., &detail, &error, AbortableRenderInfo::create(false, 0)));
    geoRenderTestTriangleHook() = std::function<void()>();
    ASSERT_TRUE(resetDuringFrame);

    EXPECT_TRUE(pyro->getKeptFrames().empty());
    EXPECT_EQ(0u, pyro->getSimCache().ramFrameCount() + pyro->getSimCache().spilledFrameCount());
    int resident = 0;
    EXPECT_FALSE(pyro->getResidentFrame(&resident)) << resident;

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    EXPECT_EQ(2u, pyro->getKeptFrames().size());
}

TEST_F(PyroSolverTest, AnAbortAfterAnEditKeepsNoStaleState)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    // One substep a frame, so the abort is seen between frames, where the state is whole and the
    // walk would keep it.
    setInt(node, kPyroSolverParamMaxSubsteps, 1);
    const std::shared_ptr<PyroSolver> pyro = solver(node);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeOk;
    std::atomic<bool> walkEnded(false);
    std::thread walker([&]() {
        GeoDetailConstPtr result;
        std::string error;
        code = pull(node, 100000., &result, &error, abortInfo);
        walkEnded = true;
    });
    const bool reached = waitForSolvedFrames(*pyro, 3, walkEnded);
    setDouble(node, kPyroSolverParamTimeScale, 0.5);
    // The new hash reaches the solver while the walk still holds its state.
    (void)node->getHashValue();
    abortInfo->setAborted();
    walker.join();

    ASSERT_TRUE(reached) << "the walk solved " << pyro->getSolvedFrameCount() << " frames before it ended or the hang guard ran out";
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, code);
    int frame = 0;
    EXPECT_FALSE(pyro->getResidentFrame(&frame)) << "the state of frame " << frame << " outlived the edit";
}

TEST_F(PyroSolverTest, AnAbortWithoutAnEditKeepsTheLastSolvedFrame)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.1), 0.1, ePyroSimulationMinimalGpu);
    ASSERT_TRUE(node != NULL);
    // Many substeps a frame, so the abort almost always lands part way through one.
    setInt(node, kPyroSolverParamMaxSubsteps, 8);
    const std::shared_ptr<PyroSolver> pyro = solver(node);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeOk;
    std::atomic<bool> walkEnded(false);
    std::thread walker([&]() {
        GeoDetailConstPtr result;
        std::string error;
        code = pull(node, 100000., &result, &error, abortInfo);
        walkEnded = true;
    });
    const bool reached = waitForSolvedFrames(*pyro, 3, walkEnded);
    abortInfo->setAborted();
    walker.join();

    ASSERT_TRUE(reached) << "the walk solved " << pyro->getSolvedFrameCount() << " frames before it ended or the hang guard ran out";
    const std::uint64_t solved = pyro->getSolvedFrameCount();
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, code);
    int kept = 0;
    ASSERT_TRUE(pyro->getResidentFrame(&kept));
    EXPECT_EQ((int)solved, kept);

    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, (double)(kept + 1), &detail, &error)) << error;
    EXPECT_EQ(solved + 1, pyro->getSolvedFrameCount());
}

namespace {

// The density's mass and its first and second moments about the origin, so a solve that moves the
// smoke differently shows up even when the mass is the same.
std::vector<double>
densitySignature(const SparseTileField& field)
{
    std::vector<double> sig(5, 0.);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    if (density < 0) {
        return sig;
    }
    const float* data = field.scalarData(density);
    for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
        const SparseTileCoord c = field.topology().coordOf(static_cast<std::int32_t>(slot));
        for (int z = 0; z < kSparseTileDim; ++z) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int x = 0; x < kSparseTileDim; ++x) {
                    const double d = data[slot * kSparseTileVoxels + sparseTileVoxelOffset(x, y, z)];
                    const SparseTileVec3d world = field.indexToWorld({ (double)(c.x * kSparseTileDim + x), (double)(c.y * kSparseTileDim + y),
                                                                       (double)(c.z * kSparseTileDim + z) });
                    sig[0] += d;
                    sig[1] += d * world[0];
                    sig[2] += d * world[1];
                    sig[3] += d * world[2];
                    sig[4] += d * (world[0] * world[0] + world[2] * world[2]);
                }
            }
        }
    }

    return sig;
}

} // namespace

class PyroSolverCollisionTest
    : public PyroSolverTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        pyrotest::registerPushMicrosolverOnce();
        PyroSolverTest::SetUp();
    }

    // Smoke pushed up from a sphere of radius 0.4 at the origin, in the Dense box. The test
    // microsolver's kernel is not in the application's GPU runtime.
    NodePtr risingSmoke(const NodePtr& source)
    {
        NodePtr node = solverOn(source, 0.2, ePyroSimulationDense);
        NodePtr up = push(0.4);
        if (node && up) {
            setChoice(node, kPyroSolverParamUseGpu, (int)ePyroUseGpuOff);
            connectNodes(up, node, 2, true);
        }

        return node;
    }

    // A polygon sphere of radius 0.35 around (0, 0.9, 0), in the smoke's way.
    NodePtr sphereCollider()
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr moved = add(PLUGINID_NATRON_GEOTRANSFORM);
        if (!sphere || !moved) {
            return NodePtr();
        }
        setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        setDouble(sphere, kGeoPrimitiveParamSphereRadius, 0.35);
        connectNodes(sphere, moved, 0, true);
        setDouble(moved, kGeoTransformParamTranslate, 0.9, 1);

        return moved;
    }

    SparseTileField fieldAt(const NodePtr& node,
                            double time)
    {
        SparseTileField field = pyroMakeField(0.2, 1.);
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &detail, &error)) << error;
        EXPECT_TRUE(detail != NULL);
        if (detail) {
            EXPECT_TRUE(sparseTileImportFromDetail(field, *detail, &error)) << error;
        }

        return field;
    }

    // The largest density among the voxels whose centre `where` accepts, and how many there are.
    static float largestDensityWhere(const SparseTileField& field,
                                     const std::function<bool(const SparseTileVec3d&)>& where,
                                     int* count)
    {
        float largest = 0.f;
        *count = 0;
        const int density = field.scalarFieldIndex(kPyroDensityField);
        if (density < 0) {
            return largest;
        }
        const float* data = field.scalarData(density);
        for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
            const SparseTileCoord c = field.topology().coordOf(static_cast<std::int32_t>(slot));
            for (int z = 0; z < kSparseTileDim; ++z) {
                for (int y = 0; y < kSparseTileDim; ++y) {
                    for (int x = 0; x < kSparseTileDim; ++x) {
                        const SparseTileVec3d world = field.indexToWorld({ (double)(c.x * kSparseTileDim + x), (double)(c.y * kSparseTileDim + y),
                                                                           (double)(c.z * kSparseTileDim + z) });
                        if (!where(world)) {
                            continue;
                        }
                        ++*count;
                        largest = std::max(largest, data[slot * kSparseTileVoxels + sparseTileVoxelOffset(x, y, z)]);
                    }
                }
            }
        }

        return largest;
    }
};

TEST_F(PyroSolverCollisionTest, CollisionLabelsAreTheirScriptNames)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    const struct {
        const char* name;
        const char* label;
    } expected[] = {
        { kPyroSolverParamLimitCollisionRange, "Limit Collision Range" },
        { kPyroSolverParamCollisionRangeType, "Collision Range Type" },
        { kPyroSolverParamCollisionFrame, "Collision Frame" },
        { kPyroSolverParamCollisionFrameRange, "Collision Frame Range" },
        { kPyroSolverParamCollisionCycleLength, "Collision Cycle Length" },
        { kPyroSolverParamCollisionType, "Collision Type" },
        { kPyroSolverParamCollisionVoxelSize, "Collision Voxel Size" },
        { kPyroSolverParamCollisionOffset, "Collision Offset" },
        { kPyroSolverParamCollisionVelocityScale, "Collision Velocity Scale" },
        { kPyroSolverParamCollisionSdf, "Collision Sdf" },
        { kPyroSolverParamCollisionVelocityVolume, "Collision Velocity Volume" },
        { kPyroSolverParamCollisionDeformingGeometry, "Collision Deforming Geometry" },
        { kPyroSolverParamCollisionXGroundPlane, "Collision X Ground Plane" },
        { kPyroSolverParamCollisionXGroundPlanePosition, "Collision X Ground Plane Position" },
        { kPyroSolverParamCollisionYGroundPlane, "Collision Y Ground Plane" },
        { kPyroSolverParamCollisionYGroundPlanePosition, "Collision Y Ground Plane Position" },
        { kPyroSolverParamCollisionZGroundPlane, "Collision Z Ground Plane" },
        { kPyroSolverParamCollisionZGroundPlanePosition, "Collision Z Ground Plane Position" },
        { kPyroSolverParamBuildCollisionMask, "Build Collision Mask" },
        { kPyroSolverParamLimitCollisionBandwidth, "Limit Collision Bandwidth" },
        { kPyroSolverParamCollisionBandwidth, "Collision Bandwidth" },
        { kPyroSolverParamUsePointVelocityForCollisions, "Use Point Velocity For Collisions" },
        { kPyroSolverParamUseVolumeVelocityForCollisions, "Use Volume Velocity For Collisions" },
        { kPyroSolverParamCollideWithNonSdf, "Collide With Non Sdf" },
        { kPyroSolverParamCorrectCollisions, "Correct Collisions" },
        { kPyroSolverParamFieldsToCorrect, "Fields To Correct" },
    };
    for (const auto& e : expected) {
        const KnobIPtr knob = node->getKnobByName(e.name);
        ASSERT_TRUE(knob != NULL) << e.name;
        EXPECT_EQ(std::string(e.label), knob->getLabel()) << e.name;
    }
}

TEST_F(PyroSolverCollisionTest, NoColliderAndOpenPlanesChangeNothing)
{
    NodePtr source = sphereVolume(0.4, 0.2);
    ASSERT_TRUE(source != NULL);
    NodePtr plain = risingSmoke(source);
    NodePtr tuned = risingSmoke(source);
    ASSERT_TRUE(plain != NULL);
    ASSERT_TRUE(tuned != NULL);
    // With nothing on the collision input and every plane open, none of these apply.
    setChoice(tuned, kPyroSolverParamCollisionType, (int)PyroCollisionType::eSdfVolumeVelocity);
    setDouble(tuned, kPyroSolverParamCollisionOffset, 0.3);
    setDouble(tuned, kPyroSolverParamCollisionBandwidth, 5.);
    setBool(tuned, kPyroSolverParamUseVolumeVelocityForCollisions, true);
    setDouble(tuned, kPyroSolverParamCollisionYGroundPlanePosition, 0.2);
    setString(tuned, kPyroSolverParamFieldsToCorrect, kPyroDensityField);

    const SparseTileField a = fieldAt(plain, 6.);
    const SparseTileField b = fieldAt(tuned, 6.);
    const std::vector<double> sa = densitySignature(a);
    const std::vector<double> sb = densitySignature(b);
    ASSERT_EQ(sa.size(), sb.size());
    EXPECT_GT(sa[0], 0.);
    for (std::size_t i = 0; i < sa.size(); ++i) {
        EXPECT_NEAR(sa[i], sb[i], 1e-6 * (std::abs(sa[i]) + 1.)) << "moment " << i;
    }
}

TEST_F(PyroSolverCollisionTest, ASphereColliderKeepsTheSmokeOut)
{
    NodePtr source = sphereVolume(0.4, 0.2);
    ASSERT_TRUE(source != NULL);
    NodePtr plain = risingSmoke(source);
    NodePtr blocked = risingSmoke(source);
    NodePtr collider = sphereCollider();
    ASSERT_TRUE(plain != NULL);
    ASSERT_TRUE(blocked != NULL);
    ASSERT_TRUE(collider != NULL);
    connectNodes(collider, blocked, 1, true);

    const std::vector<double> a = densitySignature(fieldAt(plain, 8.));
    const SparseTileField field = fieldAt(blocked, 8.);
    const std::vector<double> b = densitySignature(field);
    ASSERT_EQ(a.size(), b.size());
    EXPECT_GT(b[0], 0.);
    double largest = 0.;
    for (std::size_t i = 0; i < a.size(); ++i) {
        largest = std::max(largest, std::abs(a[i] - b[i]) / (std::abs(a[i]) + 1.));
    }
    EXPECT_GT(largest, 1e-3);

    // A voxel's width inside the surface, clear of the polygon sphere's facets.
    const auto deepInside = [](const SparseTileVec3d& p) {
        const double dy = p[1] - 0.9;

        return std::sqrt(p[0] * p[0] + dy * dy + p[2] * p[2]) < 0.35 - 0.2;
    };
    int inside = 0;
    const float densest = largestDensityWhere(field, deepInside, &inside);
    EXPECT_GT(inside, 0);
    EXPECT_LT(densest, 1e-6f);
}

TEST_F(PyroSolverCollisionTest, AClosedGroundPlaneKeepsTheSmokeAbove)
{
    NodePtr source = sphereVolume(0.4, 0.2);
    ASSERT_TRUE(source != NULL);
    NodePtr open = risingSmoke(source);
    NodePtr floored = risingSmoke(source);
    ASSERT_TRUE(open != NULL);
    ASSERT_TRUE(floored != NULL);
    setChoice(floored, kPyroSolverParamCollisionYGroundPlane, (int)PyroGroundPlaneMode::eClosedBelow);

    const auto below = [](const SparseTileVec3d& p) {
        return p[1] < -0.1;
    };
    int count = 0;
    EXPECT_GT(largestDensityWhere(fieldAt(open, 3.), below, &count), 1e-3f);
    EXPECT_GT(count, 0);
    const SparseTileField field = fieldAt(floored, 3.);
    EXPECT_GT(densitySignature(field)[0], 0.);
    EXPECT_LT(largestDensityWhere(field, below, &count), 1e-6f);
}

namespace {
void
expectSameScheme(const PyroAdvectSchemeSettings& a,
                 const PyroAdvectSchemeSettings& b)
{
    EXPECT_EQ((int)a.scheme, (int)b.scheme);
    EXPECT_EQ((int)a.clampValues, (int)b.clampValues);
    EXPECT_EQ(a.blend, b.blend);
    EXPECT_EQ((int)a.traceMethod, (int)b.traceMethod);
    EXPECT_EQ(a.useCfl, b.useCfl);
    EXPECT_EQ(a.cflCondition, b.cflCondition);
}
} // namespace

TEST_F(PyroSolverTest, AdvectionLabelsAreTheirScriptNames)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    const struct {
        const char* name;
        const char* label;
    } expected[] = {
        { kPyroSolverParamAdvectionScheme, "Advection Scheme" },
        { kPyroSolverParamAdvectionClampValues, "Advection Clamp Values" },
        { kPyroSolverParamAdvectionBlend, "Advection Blend" },
        { kPyroSolverParamAdvectionTraceMethod, "Advection Trace Method" },
        { kPyroSolverParamAdvectionCflCondition, "Advection Cfl Condition" },
        { kPyroSolverParamAdvectionLimitSteps, "Advection Limit Steps" },
        { kPyroSolverParamAdvectionMaxSteps, "Advection Max Steps" },
        { kPyroSolverParamAdvectionLimitBatchSize, "Advection Limit Batch Size" },
        { kPyroSolverParamAdvectionMaxBatchSize, "Advection Max Batch Size" },
        { kPyroSolverParamAdvectionExtraFields, "Advection Extra Fields" },
        { kPyroSolverParamUseFieldAdvectionSettingsForVelocity, "Use Field Advection Settings For Velocity" },
        { kPyroSolverParamVelocityAdvectionScheme, "Velocity Advection Scheme" },
        { kPyroSolverParamVelocityAdvectionClampValues, "Velocity Advection Clamp Values" },
        { kPyroSolverParamVelocityAdvectionBlend, "Velocity Advection Blend" },
        { kPyroSolverParamVelocityAdvectionTraceMethod, "Velocity Advection Trace Method" },
        { kPyroSolverParamVelocityAdvectionCflCondition, "Velocity Advection Cfl Condition" },
    };
    for (const auto& e : expected) {
        const KnobIPtr knob = node->getKnobByName(e.name);
        ASSERT_TRUE(knob != NULL) << e.name;
        EXPECT_EQ(std::string(e.label), knob->getLabel()) << e.name;
    }
}

TEST_F(PyroSolverTest, DefaultAdvectionKnobsMatchTheEngineDefaults)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    const PyroAdvectSettings defaults;
    const PyroAdvectSettings read = pyro->readStepSettings(1.).advect;
    expectSameScheme(defaults.fields, read.fields);
    expectSameScheme(defaults.velocity, read.velocity);
    EXPECT_EQ(defaults.velocityUsesFieldSettings, read.velocityUsesFieldSettings);
    EXPECT_EQ(defaults.limitSteps, read.limitSteps);
    EXPECT_EQ(defaults.maxSteps, read.maxSteps);
    EXPECT_EQ(defaults.limitBatchSize, read.limitBatchSize);
    EXPECT_EQ(defaults.maxBatchSize, read.maxBatchSize);
    EXPECT_TRUE(read.extraFields.empty());
}

TEST_F(PyroSolverTest, AdvectionKnobsReachTheStepSettings)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    setChoice(node, kPyroSolverParamAdvectionScheme, (int)PyroAdvectionScheme::eBFECC);
    setChoice(node, kPyroSolverParamAdvectionClampValues, (int)PyroAdvectClamp::eClamp);
    setDouble(node, kPyroSolverParamAdvectionBlend, 0.25);
    setChoice(node, kPyroSolverParamAdvectionTraceMethod, (int)PyroTraceMethod::eTraceRungeKutta4);
    setDouble(node, kPyroSolverParamAdvectionCflCondition, 0.5);
    setBool(node, kPyroSolverParamAdvectionLimitSteps, false);
    setInt(node, kPyroSolverParamAdvectionMaxSteps, 7);
    setBool(node, kPyroSolverParamAdvectionLimitBatchSize, true);
    setInt(node, kPyroSolverParamAdvectionMaxBatchSize, 3);
    setString(node, kPyroSolverParamAdvectionExtraFields, "dye  smoke2");
    setBool(node, kPyroSolverParamUseFieldAdvectionSettingsForVelocity, false);
    setChoice(node, kPyroSolverParamVelocityAdvectionScheme, (int)PyroAdvectionScheme::eSemiLagrangian);
    setChoice(node, kPyroSolverParamVelocityAdvectionClampValues, (int)PyroAdvectClamp::eNone);
    setDouble(node, kPyroSolverParamVelocityAdvectionBlend, 0.5);
    setChoice(node, kPyroSolverParamVelocityAdvectionTraceMethod, (int)PyroTraceMethod::eTraceForwardEuler);
    setDouble(node, kPyroSolverParamVelocityAdvectionCflCondition, 2.);

    const PyroAdvectSettings a = pyro->readStepSettings(1.).advect;
    EXPECT_EQ((int)PyroAdvectionScheme::eBFECC, (int)a.fields.scheme);
    EXPECT_EQ((int)PyroAdvectClamp::eClamp, (int)a.fields.clampValues);
    EXPECT_EQ(0.25, a.fields.blend);
    EXPECT_EQ((int)PyroTraceMethod::eTraceRungeKutta4, (int)a.fields.traceMethod);
    EXPECT_EQ(0.5, a.fields.cflCondition);
    EXPECT_FALSE(a.limitSteps);
    EXPECT_EQ(7, a.maxSteps);
    EXPECT_TRUE(a.limitBatchSize);
    EXPECT_EQ(3, a.maxBatchSize);
    ASSERT_EQ((std::size_t)2, a.extraFields.size());
    EXPECT_EQ(std::string("dye"), a.extraFields[0]);
    EXPECT_EQ(std::string("smoke2"), a.extraFields[1]);
    EXPECT_FALSE(a.velocityUsesFieldSettings);
    EXPECT_EQ((int)PyroAdvectionScheme::eSemiLagrangian, (int)a.velocity.scheme);
    EXPECT_EQ((int)PyroAdvectClamp::eNone, (int)a.velocity.clampValues);
    EXPECT_EQ(0.5, a.velocity.blend);
    EXPECT_EQ((int)PyroTraceMethod::eTraceForwardEuler, (int)a.velocity.traceMethod);
    EXPECT_EQ(2., a.velocity.cflCondition);
    expectSameScheme(a.velocity, a.velocitySettings());
}

TEST_F(PyroSolverTest, VelocityAdvectionKnobsFollowTheSharedToggle)
{
    NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
    ASSERT_TRUE(node != NULL);
    const KnobIPtr velocityScheme = node->getKnobByName(kPyroSolverParamVelocityAdvectionScheme);
    ASSERT_TRUE(velocityScheme != NULL);
    EXPECT_FALSE(velocityScheme->isEnabled(0));
    setBool(node, kPyroSolverParamUseFieldAdvectionSettingsForVelocity, false);
    EXPECT_TRUE(velocityScheme->isEnabled(0));
}

TEST_F(PyroSolverTest, EveryKnobIsOnItsPageUnderItsReadableName)
{
    NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
    ASSERT_TRUE(node != NULL);
    const struct {
        const char* page;
        const char* name;
        const char* label;
    } expected[] = {
        { "Setup", "resetSimulation", "Reset Simulation" },
        { "Setup", "simulationEpoch", "Simulation Epoch" },
        { "Setup", "startFrame", "Start Frame" },
        { "Setup", "voxelSize", "Voxel Size" },
        { "Setup", "velocityVoxelScale", "Velocity Voxel Scale" },
        { "Setup", "simulationType", "Simulation Type" },
        { "Setup", "useGpu", "Use Gpu" },
        { "Setup", "globalSubsteps", "Global Substeps" },
        { "Setup", "maxSubsteps", "Max Substeps" },
        { "Setup", "cflCondition", "Cfl Condition" },
        { "Setup", "advectionReflection", "Advection Reflection" },
        { "Setup", "reflectionAmount", "Reflection Amount" },
        { "Setup", "cacheSimulation", "Cache Simulation" },
        { "Setup", "cacheMemory", "Cache Memory" },
        { "Setup", "saveCheckpoints", "Save Checkpoints" },
        { "Setup", "checkpointBaseName", "Checkpoint Base Name" },
        { "Setup", "checkpointFolder", "Checkpoint Folder" },
        { "Setup", "checkpointVersion", "Checkpoint Version" },
        { "Setup", "checkpointTrailLength", "Checkpoint Trail Length" },
        { "Setup", "checkpointInterval", "Checkpoint Interval" },
        { "Bounds", "limitMaximumSize", "Limit Maximum Size" },
        { "Bounds", "size", "Size" },
        { "Bounds", "center", "Center" },
        { "Bounds", "padding", "Padding" },
        { "Bounds", "referenceFields", "Reference Fields" },
        { "Bounds", "referenceThreshold", "Reference Threshold" },
        { "Bounds", "extraFields", "Extra Fields" },
        { "Bounds", "resizeInFullTiles", "Resize In Full Tiles" },
        { "Bounds", "extrapolateVelocityIntoNewTiles", "Extrapolate Velocity Into New Tiles" },
        { "Bounds", "falloff", "Falloff" },
        { "Bounds", "blendWidth", "Blend Width" },
        { "Bounds", "expandByVelocity", "Expand By Velocity" },
        { "Bounds", "minPadding", "Min Padding" },
        { "Bounds", "maxPadding", "Max Padding" },
        { "Bounds", "expansionRate", "Expansion Rate" },
        { "Bounds", "tangentialRate", "Tangential Rate" },
        { "Sourcing", "numberOfSources", "Number Of Sources" },
        { "Sourcing", "limitSourceRange", "Limit Source Range" },
        { "Sourcing", "rangeType", "Range Type" },
        { "Sourcing", "frame", "Frame" },
        { "Sourcing", "sourceFrameRange", "Source Frame Range" },
        { "Sourcing", "cycleLength", "Cycle Length" },
        { "Sourcing", "sourceInstances", "Source Instances" },
        { "Collision", "limitCollisionRange", "Limit Collision Range" },
        { "Collision", "collisionRangeType", "Collision Range Type" },
        { "Collision", "collisionFrame", "Collision Frame" },
        { "Collision", "collisionFrameRange", "Collision Frame Range" },
        { "Collision", "collisionCycleLength", "Collision Cycle Length" },
        { "Collision", "collisionType", "Collision Type" },
        { "Collision", "collisionVoxelSize", "Collision Voxel Size" },
        { "Collision", "collisionOffset", "Collision Offset" },
        { "Collision", "collisionVelocityScale", "Collision Velocity Scale" },
        { "Collision", "collisionSdf", "Collision Sdf" },
        { "Collision", "collisionVelocityVolume", "Collision Velocity Volume" },
        { "Collision", "collisionDeformingGeometry", "Collision Deforming Geometry" },
        { "Collision", "collisionXGroundPlane", "Collision X Ground Plane" },
        { "Collision", "collisionXGroundPlanePosition", "Collision X Ground Plane Position" },
        { "Collision", "collisionYGroundPlane", "Collision Y Ground Plane" },
        { "Collision", "collisionYGroundPlanePosition", "Collision Y Ground Plane Position" },
        { "Collision", "collisionZGroundPlane", "Collision Z Ground Plane" },
        { "Collision", "collisionZGroundPlanePosition", "Collision Z Ground Plane Position" },
        { "Collision", "buildCollisionMask", "Build Collision Mask" },
        { "Collision", "limitCollisionBandwidth", "Limit Collision Bandwidth" },
        { "Collision", "collisionBandwidth", "Collision Bandwidth" },
        { "Collision", "usePointVelocityForCollisions", "Use Point Velocity For Collisions" },
        { "Collision", "useVolumeVelocityForCollisions", "Use Volume Velocity For Collisions" },
        { "Collision", "collideWithNonSdf", "Collide With Non Sdf" },
        { "Collision", "correctCollisions", "Correct Collisions" },
        { "Collision", "fieldsToCorrect", "Fields To Correct" },
        { "Combustion", "createFlameField", "Create Flame Field" },
        { "Combustion", "flameLifespan", "Flame Lifespan" },
        { "Combustion", "emitDensityFromFlame", "Emit Density From Flame" },
        { "Combustion", "densityOperation", "Density Operation" },
        { "Combustion", "densityEmissionScale", "Density Emission Scale" },
        { "Combustion", "densityFlameRange", "Density Flame Range" },
        { "Combustion", "computeDensityFlameRange", "Compute Density Flame Range" },
        { "Combustion", "remapDensityFlameRange", "Remap Density Flame Range" },
        { "Combustion", "densityFlameRamp", "Density Flame Ramp" },
        { "Combustion", "useDensityControlField", "Use Density Control Field" },
        { "Combustion", "densityControlField", "Density Control Field" },
        { "Combustion", "densityControlRange", "Density Control Range" },
        { "Combustion", "computeDensityControlRange", "Compute Density Control Range" },
        { "Combustion", "remapDensityControlField", "Remap Density Control Field" },
        { "Combustion", "densityControlRamp", "Density Control Ramp" },
        { "Combustion", "emitTemperatureFromFlame", "Emit Temperature From Flame" },
        { "Combustion", "temperatureOperation", "Temperature Operation" },
        { "Combustion", "temperatureStrength", "Temperature Strength" },
        { "Combustion", "temperatureEmissionScale", "Temperature Emission Scale" },
        { "Combustion", "temperatureFlameRange", "Temperature Flame Range" },
        { "Combustion", "computeTemperatureFlameRange", "Compute Temperature Flame Range" },
        { "Combustion", "remapTemperatureFlameRange", "Remap Temperature Flame Range" },
        { "Combustion", "temperatureFlameRamp", "Temperature Flame Ramp" },
        { "Combustion", "useTemperatureControlField", "Use Temperature Control Field" },
        { "Combustion", "temperatureControlField", "Temperature Control Field" },
        { "Combustion", "temperatureControlRange", "Temperature Control Range" },
        { "Combustion", "computeTemperatureControlRange", "Compute Temperature Control Range" },
        { "Combustion", "remapTemperatureControlField", "Remap Temperature Control Field" },
        { "Combustion", "temperatureControlRamp", "Temperature Control Ramp" },
        { "Combustion", "addExpansion", "Add Expansion" },
        { "Combustion", "flameExpansionRate", "Flame Expansion Rate" },
        { "Combustion", "expansionFlameRange", "Expansion Flame Range" },
        { "Combustion", "remapExpansionFlameRange", "Remap Expansion Flame Range" },
        { "Combustion", "expansionFlameRamp", "Expansion Flame Ramp" },
        { "Combustion", "useExpansionControlField", "Use Expansion Control Field" },
        { "Combustion", "expansionControlField", "Expansion Control Field" },
        { "Combustion", "expansionControlRange", "Expansion Control Range" },
        { "Combustion", "computeExpansionControlRange", "Compute Expansion Control Range" },
        { "Combustion", "remapExpansionControlField", "Remap Expansion Control Field" },
        { "Combustion", "expansionControlRamp", "Expansion Control Ramp" },
        { "Simulation", "timeScale", "Time Scale" },
        { "Simulation", "calculateSpeedField", "Calculate Speed Field" },
        { "Simulation", "viscosity", "Viscosity" },
        { "Simulation", "hourglassAmount", "Hourglass Amount" },
        { "Simulation", "hourglassScaleByDivergence", "Hourglass Scale By Divergence" },
        { "Simulation", "hourglassUseRelativeDivergence", "Hourglass Use Relative Divergence" },
        { "Simulation", "hourglassDivergenceScale", "Hourglass Divergence Scale" },
        { "Simulation", "visualizeFilterStrength", "Visualize Filter Strength" },
        { "Advanced", "minimalGpuSolve", "Minimal Gpu Solve" },
        { "Advanced", "enableSparseSolving", "Enable Sparse Solving" },
        { "Advanced", "quantizeToMaxSubsteps", "Quantize To Max Substeps" },
        { "Advanced", "framesBeforeSolve", "Frames Before Solve" },
        { "Advanced", "singleVCycleForPressureProjection", "Single V Cycle For Pressure Projection" },
        { "Advanced", "resetRule", "Reset Rule" },
        { "Advanced", "fieldsToReset", "Fields To Reset" },
        { "Advanced", "advectionScheme", "Advection Scheme" },
        { "Advanced", "advectionClampValues", "Advection Clamp Values" },
        { "Advanced", "advectionBlend", "Advection Blend" },
        { "Advanced", "advectionTraceMethod", "Advection Trace Method" },
        { "Advanced", "advectionCflCondition", "Advection Cfl Condition" },
        { "Advanced", "advectionLimitSteps", "Advection Limit Steps" },
        { "Advanced", "advectionMaxSteps", "Advection Max Steps" },
        { "Advanced", "advectionLimitBatchSize", "Advection Limit Batch Size" },
        { "Advanced", "advectionMaxBatchSize", "Advection Max Batch Size" },
        { "Advanced", "advectionExtraFields", "Advection Extra Fields" },
        { "Advanced", "useFieldAdvectionSettingsForVelocity", "Use Field Advection Settings For Velocity" },
        { "Advanced", "velocityAdvectionScheme", "Velocity Advection Scheme" },
        { "Advanced", "velocityAdvectionClampValues", "Velocity Advection Clamp Values" },
        { "Advanced", "velocityAdvectionBlend", "Velocity Advection Blend" },
        { "Advanced", "velocityAdvectionTraceMethod", "Velocity Advection Trace Method" },
        { "Advanced", "velocityAdvectionCflCondition", "Velocity Advection Cfl Condition" },
        { "Output", "fieldsToExport", "Fields To Export" },
    };
    std::set<std::string> names;
    for (const auto& e : expected) {
        names.insert(e.name);
        const KnobIPtr knob = node->getKnobByName(e.name);
        ASSERT_TRUE(knob != NULL) << e.name;
        EXPECT_EQ(std::string(e.label), knob->getLabel()) << e.name;
        const KnobPagePtr page = knob->getTopLevelPage();
        ASSERT_TRUE(page != NULL) << e.name;
        EXPECT_EQ(std::string(e.page), page->getLabel()) << e.name;
    }
    const struct {
        const char* group;
        const char* name;
        const char* label;
    } repeated[] = {
        { kPyroSolverSourceGroup, kPyroSolverSourceActivation, "Activation" },
        { kPyroSolverSourceGroup, kPyroSolverSourceOperation, "Operation" },
        { kPyroSolverSourceGroup, kPyroSolverSourceRank, "Source Rank" },
        { kPyroSolverSourceGroup, kPyroSolverSourceVolume, "Source Volume" },
        { kPyroSolverSourceGroup, kPyroSolverSourceTargetField, "Target Field" },
        { kPyroSolverSourceGroup, kPyroSolverSourceWeight, "Source Weight" },
        { kPyroSolverSourceGroup, kPyroSolverSourceTargetWeight, "Target Weight" },
        { kPyroSolverSourceGroup, kPyroSolverSourceScale, "Source Scale" },
        { kPyroSolverSourceGroup, kPyroSolverSourceUseTimestep, "Use Timestep" },
        { kPyroSolverSourceGroup, kPyroSolverSourceAccelerationStrength, "Acceleration Strength" },
        { kPyroSolverSourceGroup, kPyroSolverSourceDecelerationStrength, "Deceleration Strength" },
        { kPyroSolverSourceGroup, kPyroSolverSourceDirectionStrength, "Direction Strength" },
        { kPyroSolverSourceGroup, kPyroSolverSourceUseVectorLength, "Use Vector Length" },
        { kPyroSolverSourceGroup, kPyroSolverSourceAvoidNegatives, "Avoid Negatives" },
        { kPyroSolverExportGroup, kPyroSolverExportEnabled, "Export" },
        { kPyroSolverExportGroup, kPyroSolverExportField, "Field" },
        { kPyroSolverExportGroup, kPyroSolverExportVisualization, "Visualization" },
    };
    for (const auto& e : repeated) {
        const std::string name = NativeKnobRepeat::groupKnobName(e.group, 1, e.name);
        const KnobIPtr knob = node->getKnobByName(name);
        ASSERT_TRUE(knob != NULL) << name;
        EXPECT_EQ(std::string(e.label), knob->getLabel()) << name;
    }

    // Combustion and Simulation hold nothing else, groups aside.
    std::set<std::string> pages;
    for (const KnobIPtr& knob : node->getEffectInstance()->getKnobs_mt_safe()) {
        const KnobPagePtr page = knob->getTopLevelPage();
        if (!page || (std::dynamic_pointer_cast<KnobGroup>(knob) != NULL) || (std::dynamic_pointer_cast<KnobPage>(knob) != NULL)) {
            continue;
        }
        const std::string label = page->getLabel();
        pages.insert(label);
        if ((label == "Combustion") || (label == "Simulation")) {
            EXPECT_EQ(1u, names.count(knob->getName())) << knob->getName();
        }
    }
    // Forces and shading are nodes of their own, before and after this one.
    for (const char* page : { "Buoyancy", "Wind", "External Forces", "Density", "Temperature", "Color", "Shape", "Field Guides", "Look", "Post-Process" }) {
        EXPECT_EQ(0u, pages.count(page)) << page;
    }
}

TEST_F(PyroSolverTest, CombustionMakesSmokeFromFlameByDefault)
{
    NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
    ASSERT_TRUE(node != NULL);
    const PyroCombustionPassSettings read = solver(node)->readStepSettings(1.).combustion;
    EXPECT_TRUE(read.flame.createFlame);
    EXPECT_TRUE(read.emitDensity);
    EXPECT_EQ((int)PyroDensityEmission::eMax, (int)read.densityOperation);
    EXPECT_EQ(0.5, read.densityScale);
    EXPECT_FALSE(read.emitTemperature);
    EXPECT_FALSE(read.flame.addExpansion);
}

namespace {

struct CombustionControlNames {
    const char* use;
    const char* field;
    const char* range;
    const char* compute;
    const char* remap;
    const char* ramp;
    const PyroControlSettings& (*of)(const PyroCombustionPassSettings&);
};

const CombustionControlNames kCombustionControls[] = {
    { kPyroSolverParamUseDensityControlField, kPyroSolverParamDensityControlField, kPyroSolverParamDensityControlRange,
      kPyroSolverParamComputeDensityControlRange, kPyroSolverParamRemapDensityControlField, kPyroSolverParamDensityControlRamp,
      [](const PyroCombustionPassSettings& c) -> const PyroControlSettings& { return c.densityControl; } },
    { kPyroSolverParamUseTemperatureControlField, kPyroSolverParamTemperatureControlField, kPyroSolverParamTemperatureControlRange,
      kPyroSolverParamComputeTemperatureControlRange, kPyroSolverParamRemapTemperatureControlField, kPyroSolverParamTemperatureControlRamp,
      [](const PyroCombustionPassSettings& c) -> const PyroControlSettings& { return c.temperatureControl; } },
    { kPyroSolverParamUseExpansionControlField, kPyroSolverParamExpansionControlField, kPyroSolverParamExpansionControlRange,
      kPyroSolverParamComputeExpansionControlRange, kPyroSolverParamRemapExpansionControlField, kPyroSolverParamExpansionControlRamp,
      [](const PyroCombustionPassSettings& c) -> const PyroControlSettings& { return c.flame.expansionControl; } },
};

} // namespace

TEST_F(PyroSolverTest, CombustionControlDefaultsMatchTheEngine)
{
    NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
    ASSERT_TRUE(node != NULL);
    const PyroCombustionPassSettings read = solver(node)->readStepSettings(1.).combustion;
    const PyroControlSettings defaults;
    for (const CombustionControlNames& names : kCombustionControls) {
        const PyroControlSettings& c = names.of(read);
        EXPECT_EQ(defaults.use, c.use) << names.use;
        EXPECT_EQ(defaults.field, c.field) << names.field;
        EXPECT_EQ(defaults.remap.range[0], c.remap.range[0]) << names.range;
        EXPECT_EQ(defaults.remap.range[1], c.remap.range[1]) << names.range;
        EXPECT_EQ(defaults.remap.remap, c.remap.remap) << names.remap;
        ASSERT_EQ((std::size_t)kPyroControlRampSamples, c.remap.ramp.size()) << names.ramp;
        EXPECT_NEAR(0., c.remap.ramp.front(), 1e-6) << names.ramp;
        EXPECT_NEAR(0.5, c.remap.ramp[kPyroControlRampSamples / 2], 0.01) << names.ramp;
        EXPECT_NEAR(1., c.remap.ramp.back(), 1e-6) << names.ramp;
    }
}

TEST_F(PyroSolverTest, CombustionControlKnobsReachTheStepSettings)
{
    NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
    ASSERT_TRUE(node != NULL);
    double low = 0.1;
    for (const CombustionControlNames& names : kCombustionControls) {
        setBool(node, names.use, true);
        setString(node, names.field, "temperature  smoke2");
        setDouble(node, names.range, low, 0);
        setDouble(node, names.range, low + 0.5, 1);
        setBool(node, names.remap, true);
        low += 0.1;
    }
    const PyroCombustionPassSettings read = solver(node)->readStepSettings(1.).combustion;
    low = 0.1;
    for (const CombustionControlNames& names : kCombustionControls) {
        const PyroControlSettings& c = names.of(read);
        EXPECT_TRUE(c.use) << names.use;
        EXPECT_EQ(std::string("temperature"), c.field) << names.field;
        EXPECT_DOUBLE_EQ(low, c.remap.range[0]) << names.range;
        EXPECT_DOUBLE_EQ(low + 0.5, c.remap.range[1]) << names.range;
        EXPECT_TRUE(c.remap.remap) << names.remap;
        low += 0.1;
    }
}

TEST_F(PyroSolverTest, CombustionControlKnobsFollowTheirOutput)
{
    NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
    ASSERT_TRUE(node != NULL);
    const auto enabled = [&node](const char* name) {
        const KnobIPtr knob = node->getKnobByName(name);
        EXPECT_TRUE(knob != NULL) << name;

        return knob && knob->isEnabled(0);
    };
    const auto expectSet = [&](const CombustionControlNames& names, bool use, bool controlled, bool ramp) {
        EXPECT_EQ(use, enabled(names.use)) << names.use;
        for (const char* name : { names.field, names.range, names.compute, names.remap }) {
            EXPECT_EQ(controlled, enabled(name)) << name;
        }
        EXPECT_EQ(ramp, enabled(names.ramp)) << names.ramp;
    };
    const CombustionControlNames& density = kCombustionControls[0];
    const CombustionControlNames& temperature = kCombustionControls[1];
    const CombustionControlNames& expansion = kCombustionControls[2];

    expectSet(density, true, false, false);
    setBool(node, density.use, true);
    expectSet(density, true, true, false);
    setBool(node, density.remap, true);
    expectSet(density, true, true, true);
    setBool(node, kPyroSolverParamEmitDensityFromFlame, false);
    expectSet(density, false, false, false);

    expectSet(temperature, false, false, false);
    setBool(node, temperature.use, true);
    expectSet(temperature, false, false, false);
    setBool(node, kPyroSolverParamEmitTemperatureFromFlame, true);
    expectSet(temperature, true, true, false);

    setBool(node, expansion.use, true);
    setBool(node, expansion.remap, true);
    expectSet(expansion, false, false, false);
    setBool(node, kPyroSolverParamAddExpansion, true);
    expectSet(expansion, true, true, true);
    setBool(node, kPyroSolverParamCreateFlameField, false);
    expectSet(expansion, false, false, false);
    expectSet(temperature, false, false, false);
}

TEST_F(PyroSolverTest, HourglassKnobsReachTheStepSettings)
{
    NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroSolver> pyro = solver(node);
    ASSERT_TRUE(pyro != NULL);
    const PyroHourglassSettings defaults = pyro->readStepSettings(1.).project.hourglass;
    EXPECT_EQ(0., defaults.amount);
    EXPECT_FALSE(defaults.scaleByDivergence);
    EXPECT_FALSE(defaults.relativeDivergence);
    EXPECT_EQ(1., defaults.divergenceScale);

    setDouble(node, kPyroSolverParamHourglassAmount, 0.75);
    setBool(node, kPyroSolverParamHourglassScaleByDivergence, true);
    setBool(node, kPyroSolverParamHourglassUseRelativeDivergence, true);
    setDouble(node, kPyroSolverParamHourglassDivergenceScale, 2.5);
    const PyroHourglassSettings set = pyro->readStepSettings(1.).project.hourglass;
    EXPECT_EQ(0.75, set.amount);
    EXPECT_TRUE(set.scaleByDivergence);
    EXPECT_TRUE(set.relativeDivergence);
    EXPECT_EQ(2.5, set.divergenceScale);
}

class PyroSolverRangeTest
    : public PyroSolverTest {
protected:
    // A solver filling flame from a fog sphere, its Density Flame Range set to @p low and @p high.
    NodePtr burning(double low,
                    double high)
    {
        NodePtr node = solverOn(sphereVolume(0.5, 0.2), 0.2);
        if (!node) {
            return node;
        }
        setString(node, NativeKnobRepeat::groupKnobName(kPyroSolverSourceGroup, 1, kPyroSolverSourceTargetField), kPyroFlameField);
        setDouble(node, kPyroSolverParamDensityFlameRange, low, 0);
        setDouble(node, kPyroSolverParamDensityFlameRange, high, 1);
        _compute = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kPyroSolverParamComputeDensityFlameRange));
        _range = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kPyroSolverParamDensityFlameRange));
        EXPECT_TRUE(_compute != NULL);
        EXPECT_TRUE(_range != NULL);

        return (_compute && _range) ? node : NodePtr();
    }

    virtual void TearDown() OVERRIDE
    {
        _compute.reset();
        _range.reset();
        PyroSolverTest::TearDown();
    }

    KnobButtonPtr _compute;
    KnobDoublePtr _range;
};

TEST_F(PyroSolverRangeTest, WithNoSolvedFrameTheRangeIsKept)
{
    NodePtr node = burning(0.25, 0.75);
    ASSERT_TRUE(node != NULL);
    _compute->trigger();
    QCoreApplication::processEvents();
    EXPECT_DOUBLE_EQ(0.25, _range->getValue(0));
    EXPECT_DOUBLE_EQ(0.75, _range->getValue(1));
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_FALSE(message.isEmpty());
    EXPECT_EQ((int)eMessageTypeInfo, type);
}

TEST_F(PyroSolverRangeTest, ComputeControlRangeWithNoSolvedFrameKeepsTheRange)
{
    NodePtr node = burning(0., 1.);
    ASSERT_TRUE(node != NULL);
    for (const CombustionControlNames& names : kCombustionControls) {
        setDouble(node, names.range, 0.25, 0);
        setDouble(node, names.range, 0.75, 1);
        const KnobButtonPtr compute = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(names.compute));
        const KnobDoublePtr range = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(names.range));
        ASSERT_TRUE(compute != NULL) << names.compute;
        ASSERT_TRUE(range != NULL) << names.range;
        compute->trigger();
        QCoreApplication::processEvents();
        EXPECT_DOUBLE_EQ(0.25, range->getValue(0)) << names.range;
        EXPECT_DOUBLE_EQ(0.75, range->getValue(1)) << names.range;
    }
}

TEST_F(PyroSolverRangeTest, TheRangeIsSetOnceTheWorkerIsDone)
{
    NodePtr node = burning(-5., -4.);
    ASSERT_TRUE(node != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;

    _compute->trigger();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while ((_range->getValue(1) == -4.) && (std::chrono::steady_clock::now() < deadline)) {
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_GE(_range->getValue(0), 0.);
    EXPECT_GT(_range->getValue(1), _range->getValue(0));
}

// A job superseded by the next press never sets the range, even once its worker has finished.
TEST_F(PyroSolverRangeTest, ASupersededJobDoesNotSetTheRange)
{
    NodePtr node = burning(-5., -4.);
    ASSERT_TRUE(node != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;

    _compute->trigger();
    _compute->trigger();
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    EXPECT_GT(_range->getValue(1), _range->getValue(0));
    EXPECT_GE(_range->getValue(0), 0.);

    // Both workers are done, so a delivery from the first job would land on the next drain.
    setDouble(node, kPyroSolverParamDensityFlameRange, -5., 0);
    setDouble(node, kPyroSolverParamDensityFlameRange, -4., 1);
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    EXPECT_DOUBLE_EQ(-5., _range->getValue(0));
    EXPECT_DOUBLE_EQ(-4., _range->getValue(1));
}

// Deleting a node leaves it on the undo stack, so a job still running must not set its range.
TEST_F(PyroSolverRangeTest, AJobOfADeactivatedNodeDoesNotSetTheRange)
{
    NodePtr node = burning(-5., -4.);
    ASSERT_TRUE(node != NULL);
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;

    _compute->trigger();
    node->deactivate(NodesList(), true, false, true, false, true);
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    EXPECT_DOUBLE_EQ(-5., _range->getValue(0));
    EXPECT_DOUBLE_EQ(-4., _range->getValue(1));
}
