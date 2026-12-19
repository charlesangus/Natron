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
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Native/NativeGpuParity.h"

#include "Engine/Geo/Pyro/PyroPressure.h"
#include "Engine/Geo/Sparse/SparseTileField.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Pyro/PyroPressureGpu.h"
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

constexpr int kN = 32;
// Relative to the larger of a value, the peak magnitude of its array and the problem's scale.
constexpr double kTolerance = 1e-4;
// The pressure is the solve's unknown, known only to the solve tolerance over the smallest
// eigenvalue, so it gets a looser bound than the velocity it corrects.
constexpr double kPressureTolerance = 1e-3;

std::vector<SparseTileCoord>
cubeTiles(int from,
          int to)
{
    std::vector<SparseTileCoord> coords;
    for (int x = from; x < to; ++x) {
        for (int y = from; y < to; ++y) {
            for (int z = from; z < to; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }

    return coords;
}

// Deterministic values in [-1, 1].
float
noise(int i,
      int j,
      int k,
      int axis)
{
    std::uint32_t h = static_cast<std::uint32_t>(i) * 73856093u ^ static_cast<std::uint32_t>(j) * 19349663u ^ static_cast<std::uint32_t>(k) * 83492791u
        ^ static_cast<std::uint32_t>(axis) * 2654435761u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;

    return static_cast<float>(h & 0xffffu) / 32767.5f - 1.f;
}

void
fillVelocity(SparseTileField& field,
             int extent)
{
    for (int a = 0; a < 3; ++a) {
        for (int i = 0; i <= extent; ++i) {
            for (int j = 0; j <= extent; ++j) {
                for (int k = 0; k <= extent; ++k) {
                    field.setVelocityValue(a, i, j, k, noise(i, j, k, a));
                }
            }
        }
    }
}

PyroMultigridWalls
closedBox(int size)
{
    PyroMultigridWalls walls;
    walls.enabled = true;
    walls.min = { 0, 0, 0 };
    walls.max = { size, size, size };
    walls.closed = { true, true, true, true, true, true };

    return walls;
}

double
bump(int i)
{
    return (i + 1.) * (kN - i) / 272.25;
}

// Tiles 0..4 hold fluid cells [0, 32)^3 with the upper face tiles they need; every face weight is 1.
struct PoissonProblem {
    SparseTileTopology topology;
    std::vector<std::uint8_t> types;
    std::array<std::vector<float>, 3> weights;
    std::vector<float> exact;
    std::vector<float> b;

    PoissonProblem()
    {
        topology.assign(cubeTiles(0, kN / kSparseTileDim + 1));
        const std::size_t cells = topology.tileCount() * kSparseTileVoxels;
        types.assign(cells, static_cast<std::uint8_t>(PyroCellType::eVacuum));
        for (auto& w : weights) {
            w.assign(cells, 1.f);
        }
        exact.assign(cells, 0.f);
        b.assign(cells, 0.f);
        const auto at = [this](int i, int j, int k) {
            const std::int32_t slot = topology.slotOf(sparseTileOfVoxel(i, j, k));

            return static_cast<std::size_t>(slot) * kSparseTileVoxels + sparseTileVoxelOffset(i & 7, j & 7, k & 7);
        };
        const auto xe = [](int i, int j, int k) {
            if (i < 0 || j < 0 || k < 0 || i >= kN || j >= kN || k >= kN) {
                return 0.;
            }

            return bump(i) * bump(j) * bump(k);
        };
        for (int i = 0; i < kN; ++i) {
            for (int j = 0; j < kN; ++j) {
                for (int k = 0; k < kN; ++k) {
                    const std::size_t c = at(i, j, k);
                    types[c] = static_cast<std::uint8_t>(PyroCellType::eFluid);
                    exact[c] = static_cast<float>(xe(i, j, k));
                    b[c] = static_cast<float>(6. * xe(i, j, k) - xe(i - 1, j, k) - xe(i + 1, j, k) - xe(i, j - 1, k) - xe(i, j + 1, k) - xe(i, j, k - 1)
                                              - xe(i, j, k + 1));
                }
            }
        }
    }
};

double
peakOf(const std::vector<float>& v)
{
    double peak = 0.;
    for (float f : v) {
        peak = std::max(peak, static_cast<double>(std::fabs(f)));
    }

    return peak;
}

// @p scale is the magnitude the arrays derive from, so an output that nearly cancels, such as a
// velocity projected to almost nothing, is not compared down to float noise.
void
expectArraysClose(const std::vector<float>& got,
                  const std::vector<float>& expected,
                  double tolerance,
                  const std::string& what,
                  double scale = 0.)
{
    ASSERT_EQ(got.size(), expected.size()) << what;
    const double peak = std::max(peakOf(expected), scale);
    double worst = 0.;
    std::size_t worstAt = 0;
    for (std::size_t i = 0; i < got.size(); ++i) {
        const double error = std::fabs(static_cast<double>(got[i]) - static_cast<double>(expected[i])) / std::max(static_cast<double>(std::fabs(expected[i])), peak);
        if (error > worst) {
            worst = error;
            worstAt = i;
        }
    }
    EXPECT_LE(worst, tolerance) << what << ": at " << worstAt << " got " << got[worstAt] << ", expected " << expected[worstAt] << ", peak " << peak;
}

std::vector<float>
velocityPlane(const SparseTileField& field,
              int axis)
{
    const float* data = field.velocityData(axis);

    return std::vector<float>(data, data + field.velocityTileCount() * kSparseTileVoxels);
}

using FieldSetup = std::function<void(SparseTileField&, PyroPressureSettings&)>;

SparseTileField
makeBlock()
{
    SparseTileField field(1., { 0., 0., 0. });
    field.setActiveTiles(cubeTiles(0, kN / kSparseTileDim));

    return field;
}

// Projects two copies of one problem on the CPU and the GPU and compares the velocity, the
// pressure and the statistics.
void
expectProjectionMatchesCpu(GpuParityRuntime& runtime,
                           const std::function<SparseTileField()>& makeField,
                           const FieldSetup& setup,
                           const std::string& what)
{
    SparseTileField cpu = makeField();
    PyroPressureSettings settings;
    setup(cpu, settings);
    SparseTileField gpu = makeField();
    PyroPressureSettings gpuSettings;
    setup(gpu, gpuSettings);

    double inputPeak = 0.;
    for (int a = 0; a < 3; ++a) {
        inputPeak = std::max(inputPeak, peakOf(velocityPlane(cpu, a)));
    }

    PyroPressureSolver solver;
    const PyroPressureStats expected = solver.project(cpu, settings);

    gpu::GpuRuntime& vk = runtime.runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << what << ": " << uploaded.message;
    PyroPressureSolverGpu gpuSolver;
    PyroPressureStats stats;
    const gpu::GpuStatus projected = gpuSolver.project(vk, gpu, device, gpuSettings, stats);
    ASSERT_TRUE(bool(projected)) << what << ": " << projected.message;
    std::vector<float> pressure;
    const gpu::GpuStatus pressureRead = gpuSolver.downloadPressure(vk, pressure);
    ASSERT_TRUE(bool(pressureRead)) << what << ": " << pressureRead.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << what << ": " << downloaded.message;

    EXPECT_EQ(stats.converged, expected.converged) << what;
    EXPECT_EQ(stats.fluidCells, expected.fluidCells) << what;
    EXPECT_EQ(stats.removedNetDivergence, expected.removedNetDivergence) << what;
    EXPECT_LE(std::abs(stats.iterations - expected.iterations), 1) << what << ": " << stats.iterations << " vs " << expected.iterations;
    if (expected.converged) {
        EXPECT_LE(stats.residual, settings.tolerance) << what;
        EXPECT_LE(stats.maxDivergence, 1.5 * settings.tolerance) << what;
    } else {
        EXPECT_NEAR(stats.residual, expected.residual, kTolerance * std::max(1., expected.residual)) << what;
    }

    for (int a = 0; a < 3; ++a) {
        expectArraysClose(velocityPlane(gpu, a), velocityPlane(cpu, a), kTolerance, what + ", velocity axis " + std::to_string(a), inputPeak);
    }
    expectArraysClose(pressure, solver.pressure(), kPressureTolerance, what + ", pressure");
    const std::vector<std::uint8_t>& types = solver.multigrid().level(0).cellTypes;
    ASSERT_EQ(pressure.size(), types.size()) << what;
    for (std::size_t c = 0; c < types.size(); ++c) {
        if (types[c] != static_cast<std::uint8_t>(PyroCellType::eFluid)) {
            ASSERT_EQ(pressure[c], 0.f) << what << ": cell " << c << " outside the fluid";
        }
    }
}

double
maxFluidAbs(const PyroMultigridLevel& level,
            const std::vector<float>& v)
{
    double m = 0.;
    for (std::size_t c = 0; c < v.size(); ++c) {
        if (level.cellTypes[c] == static_cast<std::uint8_t>(PyroCellType::eFluid)) {
            m = std::max(m, static_cast<double>(std::fabs(v[c])));
        }
    }

    return m;
}

} // namespace

TEST(PyroPressureGpu, PoissonProblemMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    PoissonProblem problem;
    PyroMultigrid mg;
    mg.build(problem.topology, problem.types, problem.weights, PyroMultigridSettings());
    PyroSolveSettings settings;
    settings.tolerance = 1e-5;

    std::vector<float> b = problem.b;
    std::vector<float> expected;
    const PyroSolveStats cpu = mg.solve(b, expected, settings);

    std::vector<float> gb = problem.b;
    std::vector<float> x;
    PyroSolveStats stats;
    PyroPressureSolverGpu solver;
    const gpu::GpuStatus solved = solver.solve(runtime->runtime(), mg, gb, x, settings, stats);
    ASSERT_TRUE(bool(solved)) << solved.message;
    EXPECT_TRUE(stats.converged);
    EXPECT_LE(stats.residual, settings.tolerance);
    EXPECT_GT(stats.iterations, 0);
    EXPECT_LE(stats.iterations, 30);
    EXPECT_LE(std::abs(stats.iterations - cpu.iterations), 1) << stats.iterations << " vs " << cpu.iterations;
    EXPECT_FALSE(stats.removedNetSource);
    expectArraysClose(x, expected, kTolerance, "Poisson solution");

    std::vector<float> ax(x.size());
    mg.applyOperator(0, x.data(), ax.data());
    std::vector<float> error(x.size());
    std::vector<float> residual(x.size());
    for (std::size_t c = 0; c < x.size(); ++c) {
        residual[c] = problem.b[c] - ax[c];
        error[c] = x[c] - problem.exact[c];
    }
    EXPECT_LE(maxFluidAbs(mg.level(0), residual), 1.5 * settings.tolerance);
    EXPECT_LT(maxFluidAbs(mg.level(0), error), 2e-3);
}

TEST(PyroPressureGpu, SingleVCycleAndIterationLimitMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    PoissonProblem problem;
    PyroMultigrid mg;
    mg.build(problem.topology, problem.types, problem.weights, PyroMultigridSettings());

    PyroSolveSettings settings;
    settings.method = PyroSolveMethod::eSingleVCycle;
    settings.tolerance = 0.;
    std::vector<float> b = problem.b;
    std::vector<float> expected;
    mg.solve(b, expected, settings);
    std::vector<float> gb = problem.b;
    std::vector<float> x;
    PyroSolveStats stats;
    PyroPressureSolverGpu solver;
    gpu::GpuStatus solved = solver.solve(runtime->runtime(), mg, gb, x, settings, stats);
    ASSERT_TRUE(bool(solved)) << solved.message;
    EXPECT_EQ(stats.iterations, 1);
    EXPECT_FALSE(stats.converged);
    expectArraysClose(x, expected, kTolerance, "one V-cycle");

    settings.tolerance = 1.;
    gb = problem.b;
    solved = solver.solve(runtime->runtime(), mg, gb, x, settings, stats);
    ASSERT_TRUE(bool(solved)) << solved.message;
    EXPECT_TRUE(stats.converged);
    EXPECT_EQ(stats.iterations, 0);

    // Fewer iterations than one command buffer records, so the limit stops CG inside it.
    settings.method = PyroSolveMethod::eMultigridPCG;
    settings.tolerance = 0.;
    settings.maxIterations = 3;
    b = problem.b;
    const PyroSolveStats cpu = mg.solve(b, expected, settings);
    gb = problem.b;
    solved = solver.solve(runtime->runtime(), mg, gb, x, settings, stats);
    ASSERT_TRUE(bool(solved)) << solved.message;
    EXPECT_EQ(stats.iterations, cpu.iterations);
    EXPECT_FALSE(stats.converged);
    expectArraysClose(x, expected, kTolerance, "three CG iterations");
}

TEST(PyroPressureGpu, ProjectionMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (double timeStep : { 1., 0.5 }) {
        expectProjectionMatchesCpu(
            *runtime, makeBlock,
            [timeStep](SparseTileField& field, PyroPressureSettings& settings) {
                fillVelocity(field, kN);
                settings.tolerance = 1e-4;
                settings.timeStep = timeStep;
            },
            "noise, time step " + std::to_string(timeStep));
    }
    expectProjectionMatchesCpu(
        *runtime, makeBlock,
        [](SparseTileField& field, PyroPressureSettings& settings) {
            fillVelocity(field, kN);
            settings.method = PyroSolveMethod::eSingleVCycle;
        },
        "noise, single V-cycle");
    expectProjectionMatchesCpu(
        *runtime, makeBlock,
        [](SparseTileField& field, PyroPressureSettings& settings) {
            fillVelocity(field, kN);
            settings.maxIterations = 3;
            settings.tolerance = 0.;
        },
        "noise, three iterations");
}

TEST(PyroPressureGpu, MovingSolidBoxMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    expectProjectionMatchesCpu(
        *runtime, makeBlock,
        [](SparseTileField& field, PyroPressureSettings& settings) {
            const int solid = field.addScalarField("solid", 0.f);
            const int solidVelocity = field.addVectorField("solidVelocity", { 1.f, 0.5f, 0.f });
            for (int i = 12; i < 20; ++i) {
                for (int j = 12; j < 20; ++j) {
                    for (int k = 12; k < 20; ++k) {
                        field.setScalarValue(solid, i, j, k, 1.f);
                    }
                }
            }
            settings.solidFractionField = solid;
            settings.solidVelocityField = solidVelocity;
            settings.walls = closedBox(kN);
            settings.walls.closed[3] = false;
        },
        "moving solid box");
}

TEST(PyroPressureGpu, VacuumCellsMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    // At velocity scale 2 one scalar tile overlaps only velocity voxels [0, 4)^3 of velocity tile 0.
    expectProjectionMatchesCpu(
        *runtime,
        [] {
            SparseTileField field(1., { 0., 0., 0. }, 2.);
            field.setActiveTiles({ { 0, 0, 0 } });

            return field;
        },
        [](SparseTileField& field, PyroPressureSettings&) { fillVelocity(field, 8); }, "vacuum");
}

TEST(PyroPressureGpu, OpenAndClosedWallsMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (int open = 0; open < 2; ++open) {
        expectProjectionMatchesCpu(
            *runtime, makeBlock,
            [open](SparseTileField& field, PyroPressureSettings& settings) {
                for (int i = 0; i <= kN; ++i) {
                    for (int j = 0; j < kN; ++j) {
                        for (int k = 0; k < kN; ++k) {
                            field.setVelocityValue(0, i, j, k, 1.f);
                        }
                    }
                }
                settings.walls = closedBox(kN);
                if (open) {
                    settings.walls.closed[0] = false;
                    settings.walls.closed[1] = false;
                }
            },
            open ? "open walls" : "closed walls");
    }
}

TEST(PyroPressureGpu, GoalDivergenceMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    expectProjectionMatchesCpu(
        *runtime, makeBlock,
        [](SparseTileField& field, PyroPressureSettings& settings) {
            const int goal = field.addScalarField("goal", 0.f);
            for (int i = 0; i < kN; ++i) {
                for (int j = 0; j < kN; ++j) {
                    for (int k = 0; k < kN; ++k) {
                        const int di = i - 16, dj = j - 16, dk = k - 16;
                        if (di * di + dj * dj + dk * dk <= 36) {
                            field.setScalarValue(goal, i, j, k, 0.5f);
                        }
                    }
                }
            }
            settings.goalDivergenceField = goal;
        },
        "goal divergence");
}

TEST(PyroPressureGpu, ClosedRegionMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    expectProjectionMatchesCpu(
        *runtime, makeBlock,
        [](SparseTileField& field, PyroPressureSettings& settings) {
            const int goal = field.addScalarField("goal", 0.f);
            for (int i = 8; i < 16; ++i) {
                for (int j = 8; j < 16; ++j) {
                    for (int k = 8; k < 16; ++k) {
                        field.setScalarValue(goal, i, j, k, 1.f);
                    }
                }
            }
            settings.goalDivergenceField = goal;
            settings.walls = closedBox(kN);
        },
        "closed region");
}

TEST(PyroPressureGpu, TileFilledBySolidMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    expectProjectionMatchesCpu(
        *runtime, makeBlock,
        [](SparseTileField& field, PyroPressureSettings& settings) {
            const int solid = field.addScalarField("solid", 0.f);
            for (int i = 8; i < 16; ++i) {
                for (int j = 8; j < 16; ++j) {
                    for (int k = 8; k < 16; ++k) {
                        field.setScalarValue(solid, i, j, k, 1.f);
                    }
                }
            }
            fillVelocity(field, kN);
            settings.solidFractionField = solid;
        },
        "tile filled by solid");
}

TEST(PyroPressureGpu, RepeatedProjectionsKeepTheUploadUntilTheHierarchyChanges)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();
    PyroPressureSolverGpu gpuSolver;
    std::uint64_t lastRevision = 0;
    const auto project = [&](int tiles, int solidEnd, float speed, bool rebuilds, const std::string& what) {
        const auto make = [&] {
            SparseTileField field(1., { 0., 0., 0. });
            field.setActiveTiles(cubeTiles(0, tiles));
            const int solid = field.addScalarField("solid", 0.f);
            for (int i = 8; i < solidEnd; ++i) {
                for (int j = 8; j < solidEnd; ++j) {
                    for (int k = 8; k < solidEnd; ++k) {
                        field.setScalarValue(solid, i, j, k, 1.f);
                    }
                }
            }
            const int extent = tiles * kSparseTileDim;
            for (int a = 0; a < 3; ++a) {
                for (int i = 0; i <= extent; ++i) {
                    for (int j = 0; j <= extent; ++j) {
                        for (int k = 0; k <= extent; ++k) {
                            field.setVelocityValue(a, i, j, k, speed * noise(i, j, k, a));
                        }
                    }
                }
            }

            return field;
        };
        SparseTileField cpu = make();
        SparseTileField gpu = make();
        PyroPressureSettings settings;
        settings.solidFractionField = 0;
        settings.tolerance = 1e-4;
        double inputPeak = 0.;
        for (int a = 0; a < 3; ++a) {
            inputPeak = std::max(inputPeak, peakOf(velocityPlane(cpu, a)));
        }

        PyroPressureSolver solver;
        solver.project(cpu, settings);
        SparseTileFieldGpu device;
        const gpu::GpuStatus uploaded = device.upload(vk, gpu);
        ASSERT_TRUE(bool(uploaded)) << what << ": " << uploaded.message;
        PyroPressureStats stats;
        const gpu::GpuStatus projected = gpuSolver.project(vk, gpu, device, settings, stats);
        ASSERT_TRUE(bool(projected)) << what << ": " << projected.message;
        const gpu::GpuStatus downloaded = device.download(vk, gpu);
        ASSERT_TRUE(bool(downloaded)) << what << ": " << downloaded.message;

        const std::uint64_t revision = gpuSolver.multigrid().revision();
        if (rebuilds) {
            EXPECT_NE(revision, lastRevision) << what;
        } else {
            EXPECT_EQ(revision, lastRevision) << what;
        }
        lastRevision = revision;
        EXPECT_TRUE(stats.converged) << what;
        for (int a = 0; a < 3; ++a) {
            expectArraysClose(velocityPlane(gpu, a), velocityPlane(cpu, a), kTolerance, what + ", velocity axis " + std::to_string(a), inputPeak);
        }
    };
    project(4, 16, 1.f, true, "first projection");
    project(4, 16, -0.5f, false, "new velocity");
    project(4, 20, 1.f, true, "larger solid");
    project(5, 20, 1.f, true, "more tiles");
    project(5, 20, 2.f, false, "new velocity on more tiles");
}

#else // NATRON_HAVE_GPU

TEST(PyroPressureGpu, PoissonProblemMatchesCpu)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
