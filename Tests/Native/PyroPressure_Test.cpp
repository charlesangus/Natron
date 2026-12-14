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
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroPressure.h"
#include "Engine/Geo/Sparse/SparseTileField.h"

NATRON_NAMESPACE_USING

namespace {

constexpr int kN = 32;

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

// A 32^3 block of active scalar tiles at voxel size 1, on a shared velocity lattice.
SparseTileField
makeBlock()
{
    SparseTileField field(1., { 0., 0., 0. });
    field.setActiveTiles(cubeTiles(0, kN / kSparseTileDim));

    return field;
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

double
divergence(const SparseTileField& field,
           int i,
           int j,
           int k)
{
    const double flux = (field.velocityValue(0, i + 1, j, k) - field.velocityValue(0, i, j, k)) + (field.velocityValue(1, i, j + 1, k) - field.velocityValue(1, i, j, k))
        + (field.velocityValue(2, i, j, k + 1) - field.velocityValue(2, i, j, k));

    return flux / field.velocityVoxelSize();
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

TEST(PyroPressure, PoissonProblemConvergesToTolerance)
{
    PoissonProblem problem;
    PyroMultigrid mg;
    mg.build(problem.topology, problem.types, problem.weights, PyroMultigridSettings());
    ASSERT_GE(mg.levelCount(), 2);
    EXPECT_EQ(mg.level(0).fluidCells, static_cast<std::size_t>(kN * kN * kN));
    EXPECT_EQ(mg.floatingRegionCount(), 0u);
    for (int l = 1; l < mg.levelCount(); ++l) {
        const PyroMultigridLevel& level = mg.level(l);
        EXPECT_EQ(level.childSlots.size(), level.topology.tileCount() * 8);
        EXPECT_EQ(mg.level(l - 1).parentSlots.size(), mg.level(l - 1).topology.tileCount());
        EXPECT_FLOAT_EQ(level.coupling, mg.level(l - 1).coupling * 0.25f);
        EXPECT_LT(level.fluidCells, mg.level(l - 1).fluidCells);
    }

    std::vector<float> b = problem.b;
    std::vector<float> x;
    PyroSolveSettings settings;
    settings.tolerance = 1e-5;
    const PyroSolveStats stats = mg.solve(b, x, settings);
    EXPECT_TRUE(stats.converged);
    EXPECT_LE(stats.residual, settings.tolerance);
    EXPECT_GT(stats.iterations, 0);
    EXPECT_LE(stats.iterations, 30);
    EXPECT_FALSE(stats.removedNetSource);
    ASSERT_EQ(x.size(), problem.exact.size());

    std::vector<float> ax(x.size());
    mg.applyOperator(0, x.data(), ax.data());
    std::vector<float> residual(x.size());
    std::vector<float> error(x.size());
    for (std::size_t c = 0; c < x.size(); ++c) {
        residual[c] = problem.b[c] - ax[c];
        error[c] = x[c] - problem.exact[c];
        if (problem.types[c] != static_cast<std::uint8_t>(PyroCellType::eFluid)) {
            EXPECT_EQ(x[c], 0.f);
        }
    }
    EXPECT_LE(maxFluidAbs(mg.level(0), residual), 1.5 * settings.tolerance);
    EXPECT_LT(maxFluidAbs(mg.level(0), error), 2e-3);
}

TEST(PyroPressure, AnAbortedSolveStopsWithinItsIterations)
{
    PoissonProblem problem;
    PyroMultigrid mg;
    mg.build(problem.topology, problem.types, problem.weights, PyroMultigridSettings());
    std::vector<float> b = problem.b;
    std::vector<float> x;
    PyroSolveSettings settings;
    settings.tolerance = 0.;
    settings.maxIterations = 50;
    int polls = 0;
    settings.aborted = [&polls]() {
        ++polls;

        return polls > 3;
    };
    const PyroSolveStats stats = mg.solve(b, x, settings);
    EXPECT_FALSE(stats.converged);
    EXPECT_GT(polls, 3);
    EXPECT_EQ(2, stats.iterations) << "the solve went on after the abort";
    ASSERT_EQ(x.size(), problem.exact.size());
    for (const float v : x) {
        EXPECT_TRUE(std::isfinite(v));
    }
}

TEST(PyroPressure, SingleVCycleRunsOneCycle)
{
    PoissonProblem problem;
    PyroMultigrid mg;
    mg.build(problem.topology, problem.types, problem.weights, PyroMultigridSettings());
    std::vector<float> b = problem.b;
    std::vector<float> x;
    PyroSolveSettings settings;
    settings.method = PyroSolveMethod::eSingleVCycle;
    settings.tolerance = 0.;
    const PyroSolveStats stats = mg.solve(b, x, settings);
    EXPECT_EQ(stats.iterations, 1);
    EXPECT_FALSE(stats.converged);
    ASSERT_EQ(x.size(), problem.exact.size());
    // From x = 0 the error starts at the solution itself; the residual of this smooth problem is
    // no measure, as one cycle leaves high-frequency residual that is small in error.
    std::vector<float> error(x.size());
    for (std::size_t c = 0; c < x.size(); ++c) {
        error[c] = x[c] - problem.exact[c];
    }
    EXPECT_LT(maxFluidAbs(mg.level(0), error), 0.15 * maxFluidAbs(mg.level(0), problem.exact));

    settings.tolerance = 1.;
    std::vector<float> b2 = problem.b;
    const PyroSolveStats loose = mg.solve(b2, x, settings);
    EXPECT_TRUE(loose.converged);
    EXPECT_EQ(loose.iterations, 0);
}

TEST(PyroPressure, BuildRejectsMismatchedTables)
{
    PoissonProblem problem;
    PyroMultigrid mg;
    std::vector<std::uint8_t> types = problem.types;
    types.pop_back();
    EXPECT_THROW(mg.build(problem.topology, types, problem.weights, PyroMultigridSettings()), std::invalid_argument);

    SparseTileTopology core;
    core.assign(cubeTiles(0, kN / kSparseTileDim));
    const std::size_t cells = core.tileCount() * kSparseTileVoxels;
    std::array<std::vector<float>, 3> weights;
    for (auto& w : weights) {
        w.assign(cells, 1.f);
    }
    EXPECT_THROW(mg.build(core, std::vector<std::uint8_t>(cells, static_cast<std::uint8_t>(PyroCellType::eFluid)), weights, PyroMultigridSettings()),
                 std::invalid_argument);
}

TEST(PyroPressure, ProjectionRemovesDivergenceAndWritesTheUpperFaces)
{
    SparseTileField field = makeBlock();
    fillVelocity(field, kN);
    const float upperBefore = field.velocityValue(0, kN, 5, 9);

    PyroPressureSolver solver;
    PyroPressureSettings settings;
    settings.tolerance = 1e-4;
    const PyroPressureStats stats = solver.project(field, settings);
    EXPECT_TRUE(stats.converged);
    EXPECT_EQ(stats.fluidCells, static_cast<std::size_t>(kN * kN * kN));
    EXPECT_LE(stats.residual, settings.tolerance);
    EXPECT_LE(stats.maxDivergence, 1.5 * settings.tolerance);
    EXPECT_FALSE(stats.removedNetDivergence);

    double worst = 0.;
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                worst = std::max(worst, std::fabs(divergence(field, i, j, k)));
            }
        }
    }
    EXPECT_LE(worst, 1.5 * settings.tolerance);
    EXPECT_NE(field.velocityValue(0, kN, 5, 9), upperBefore);

    EXPECT_EQ(solver.cellType(kN, 3, 3), PyroCellType::eVacuum);
    EXPECT_EQ(solver.pressureAt(kN, 3, 3), 0.f);
    EXPECT_EQ(solver.pressureAt(-1, 3, 3), 0.f);
    EXPECT_EQ(solver.cellType(0, 0, 0), PyroCellType::eFluid);
}

TEST(PyroPressure, MovingSolidBoxHasNoRelativeNormalFlux)
{
    SparseTileField field = makeBlock();
    const int solid = field.addScalarField("solid", 0.f);
    const SparseTileVec3f boxVelocity = { 1.f, 0.5f, 0.f };
    const int solidVelocity = field.addVectorField("solidVelocity", boxVelocity);
    for (int i = 12; i < 20; ++i) {
        for (int j = 12; j < 20; ++j) {
            for (int k = 12; k < 20; ++k) {
                field.setScalarValue(solid, i, j, k, 1.f);
            }
        }
    }

    PyroPressureSolver solver;
    PyroPressureSettings settings;
    settings.solidFractionField = solid;
    settings.solidVelocityField = solidVelocity;
    settings.walls = closedBox(kN);
    settings.walls.closed[3] = false;
    const PyroPressureStats stats = solver.project(field, settings);
    EXPECT_TRUE(stats.converged);
    EXPECT_LE(stats.maxDivergence, 1.5 * settings.tolerance);

    for (int i = 12; i < 20; ++i) {
        for (int j = 12; j < 20; ++j) {
            for (int k = 12; k < 20; ++k) {
                EXPECT_EQ(solver.cellType(i, j, k), PyroCellType::eSolid);
                EXPECT_EQ(solver.pressureAt(i, j, k), 0.f);
                for (int a = 0; a < 3; ++a) {
                    const int c[3] = { i + (a == 0), j + (a == 1), k + (a == 2) };
                    EXPECT_NEAR(field.velocityValue(a, i, j, k), boxVelocity[a], 1e-6);
                    EXPECT_NEAR(field.velocityValue(a, c[0], c[1], c[2]), boxVelocity[a], 1e-6);
                }
            }
        }
    }
    double worst = 0.;
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                if (solver.cellType(i, j, k) == PyroCellType::eFluid) {
                    worst = std::max(worst, std::fabs(divergence(field, i, j, k)));
                }
            }
        }
    }
    EXPECT_LE(worst, 1.5 * settings.tolerance);
    for (int j = 0; j < kN; ++j) {
        EXPECT_EQ(field.velocityValue(0, 0, j, 7), 0.f);
        EXPECT_EQ(field.velocityValue(0, kN, j, 7), 0.f);
        EXPECT_EQ(field.velocityValue(1, j, 0, 7), 0.f);
    }
}

TEST(PyroPressure, VacuumCellsEndAtZeroPressure)
{
    // At velocity scale 2 one scalar tile overlaps only velocity voxels [0, 4)^3 of velocity tile 0.
    SparseTileField field(1., { 0., 0., 0. }, 2.);
    field.setActiveTiles({ { 0, 0, 0 } });
    fillVelocity(field, 8);

    PyroPressureSolver solver;
    PyroPressureSettings settings;
    const PyroPressureStats stats = solver.project(field, settings);
    EXPECT_TRUE(stats.converged);
    EXPECT_EQ(stats.fluidCells, 64u);
    EXPECT_LE(stats.maxDivergence, 1.5 * settings.tolerance);

    bool anyPressure = false;
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 8; ++j) {
            for (int k = 0; k < 8; ++k) {
                if (i < 4 && j < 4 && k < 4) {
                    EXPECT_EQ(solver.cellType(i, j, k), PyroCellType::eFluid);
                    anyPressure = anyPressure || solver.pressureAt(i, j, k) != 0.f;
                    EXPECT_LE(std::fabs(divergence(field, i, j, k)), 1.5 * settings.tolerance);
                } else {
                    EXPECT_EQ(solver.cellType(i, j, k), PyroCellType::eVacuum);
                    EXPECT_EQ(solver.pressureAt(i, j, k), 0.f);
                }
            }
        }
    }
    EXPECT_TRUE(anyPressure);
    EXPECT_EQ(field.velocityValue(0, 6, 6, 6), noise(6, 6, 6, 0));
}

TEST(PyroPressure, OpenAndClosedWalls)
{
    for (int open = 0; open < 2; ++open) {
        SparseTileField field = makeBlock();
        for (int i = 0; i <= kN; ++i) {
            for (int j = 0; j < kN; ++j) {
                for (int k = 0; k < kN; ++k) {
                    field.setVelocityValue(0, i, j, k, 1.f);
                }
            }
        }
        PyroPressureSolver solver;
        PyroPressureSettings settings;
        settings.walls = closedBox(kN);
        if (open) {
            settings.walls.closed[0] = false;
            settings.walls.closed[1] = false;
        }
        const PyroPressureStats stats = solver.project(field, settings);
        EXPECT_TRUE(stats.converged);
        EXPECT_FALSE(stats.removedNetDivergence);
        EXPECT_LE(stats.maxDivergence, 1.5 * settings.tolerance);
        EXPECT_EQ(solver.multigrid().floatingRegionCount(), open ? 0u : 1u);

        const float expected = open ? 1.f : 0.f;
        double worst = 0.;
        for (int i = 0; i <= kN; ++i) {
            for (int j = 0; j < kN; ++j) {
                for (int k = 0; k < kN; ++k) {
                    worst = std::max(worst, static_cast<double>(std::fabs(field.velocityValue(0, i, j, k) - expected)));
                }
            }
        }
        EXPECT_LT(worst, 1e-3) << (open ? "open" : "closed");
    }
}

TEST(PyroPressure, GoalDivergenceIsReached)
{
    SparseTileField field = makeBlock();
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

    PyroPressureSolver solver;
    PyroPressureSettings settings;
    settings.goalDivergenceField = goal;
    const PyroPressureStats stats = solver.project(field, settings);
    EXPECT_TRUE(stats.converged);
    EXPECT_FALSE(stats.removedNetDivergence);
    EXPECT_LE(stats.maxDivergence, 1.5 * settings.tolerance);
    double worst = 0.;
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                worst = std::max(worst, std::fabs(divergence(field, i, j, k) - field.scalarValue(goal, i, j, k)));
            }
        }
    }
    EXPECT_LE(worst, 1.5 * settings.tolerance);
    EXPECT_NEAR(divergence(field, 16, 16, 16), 0.5, 1.5 * settings.tolerance);
}

TEST(PyroPressure, ClosedRegionRemovesTheMeanDivergence)
{
    SparseTileField field = makeBlock();
    const int goal = field.addScalarField("goal", 0.f);
    for (int i = 8; i < 16; ++i) {
        for (int j = 8; j < 16; ++j) {
            for (int k = 8; k < 16; ++k) {
                field.setScalarValue(goal, i, j, k, 1.f);
            }
        }
    }

    PyroPressureSolver solver;
    PyroPressureSettings settings;
    settings.goalDivergenceField = goal;
    settings.walls = closedBox(kN);
    const PyroPressureStats stats = solver.project(field, settings);
    EXPECT_TRUE(stats.converged);
    EXPECT_TRUE(stats.removedNetDivergence);
    EXPECT_LE(stats.maxDivergence, 1.5 * settings.tolerance);
    EXPECT_EQ(solver.multigrid().floatingRegionCount(), 1u);

    const double mean = 512. / (kN * kN * kN);
    EXPECT_NEAR(divergence(field, 10, 10, 10), 1. - mean, 1.5 * settings.tolerance);
    EXPECT_NEAR(divergence(field, 24, 3, 30), -mean, 1.5 * settings.tolerance);

    double sum = 0.;
    double magnitude = 0.;
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                sum += solver.pressureAt(i, j, k);
                magnitude += std::fabs(solver.pressureAt(i, j, k));
            }
        }
    }
    EXPECT_GT(magnitude, 0.);
    EXPECT_LT(std::fabs(sum), 1e-4 * magnitude);
}

TEST(PyroPressure, TileFilledBySolidStaysActiveWithoutFluid)
{
    SparseTileField field = makeBlock();
    const int solid = field.addScalarField("solid", 0.f);
    for (int i = 8; i < 16; ++i) {
        for (int j = 8; j < 16; ++j) {
            for (int k = 8; k < 16; ++k) {
                field.setScalarValue(solid, i, j, k, 1.f);
            }
        }
    }
    fillVelocity(field, kN);

    PyroPressureSolver solver;
    PyroPressureSettings settings;
    settings.solidFractionField = solid;
    const PyroPressureStats stats = solver.project(field, settings);
    EXPECT_TRUE(stats.converged);
    EXPECT_LE(stats.maxDivergence, 1.5 * settings.tolerance);
    EXPECT_EQ(stats.fluidCells, static_cast<std::size_t>(kN * kN * kN - 512));

    const PyroMultigridLevel& level = solver.multigrid().level(0);
    const std::int32_t slot = level.topology.slotOf({ 1, 1, 1 });
    ASSERT_GE(slot, 0);
    EXPECT_EQ(level.tileHasFluid[static_cast<std::size_t>(slot)], 0);
    for (int i = 8; i < 16; ++i) {
        for (int j = 8; j < 16; ++j) {
            EXPECT_EQ(solver.cellType(i, j, 11), PyroCellType::eSolid);
            EXPECT_EQ(solver.pressureAt(i, j, 11), 0.f);
            EXPECT_EQ(field.velocityValue(2, i, j, 8), 0.f);
            EXPECT_EQ(field.velocityValue(2, i, j, 16), 0.f);
            EXPECT_EQ(field.velocityValue(0, 8, i, j), 0.f);
            EXPECT_EQ(field.velocityValue(0, 16, i, j), 0.f);
        }
    }
}

namespace {

// A level-0 problem on the tiles of a box with tiles missing, its upper boundary cells vacuum as
// build() requires, and random fluid, solid and vacuum cells and closed faces.
struct RandomTables {
    SparseTileTopology topology;
    std::vector<std::uint8_t> types;
    std::array<std::vector<float>, 3> weights;
};

RandomTables
randomTables(std::uint32_t seed,
             int box,
             double closedFaces)
{
    std::uint32_t state = seed * 2654435761u + 1u;
    const auto next = [&state] {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;

        return static_cast<double>(state) / 4294967296.;
    };
    std::vector<SparseTileCoord> coords;
    for (const SparseTileCoord& c : cubeTiles(0, box)) {
        if (next() < 0.8) {
            coords.push_back(c);
        }
    }
    RandomTables t;
    t.topology.assign(coords);
    const std::size_t cells = t.topology.tileCount() * kSparseTileVoxels;
    t.types.assign(cells, 0);
    for (std::vector<float>& w : t.weights) {
        w.assign(cells, 0.f);
    }
    for (std::int32_t slot = 0; slot < static_cast<std::int32_t>(t.topology.tileCount()); ++slot) {
        const SparseTileCoord& c = t.topology.coordOf(slot);
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            const int local[3] = { off >> 6, (off >> 3) & 7, off & 7 };
            bool edge = false;
            for (int a = 0; a < 3; ++a) {
                SparseTileCoord up = c;
                (a == 0 ? up.x : (a == 1 ? up.y : up.z)) += 1;
                edge = edge || (local[a] == kSparseTileDim - 1 && t.topology.slotOf(up) < 0);
            }
            const std::size_t at = static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off);
            const double r = next();
            const PyroCellType type = edge ? PyroCellType::eVacuum : (r < 0.03 ? PyroCellType::eSolid : (r < 0.04 ? PyroCellType::eVacuum : PyroCellType::eFluid));
            t.types[at] = static_cast<std::uint8_t>(type);
            for (std::vector<float>& w : t.weights) {
                w[at] = next() < closedFaces ? 0.f : 1.f;
            }
        }
    }

    return t;
}

std::int64_t
cellOf(const SparseTileTopology& topology,
       int i,
       int j,
       int k)
{
    const std::int32_t slot = topology.slotOf({ i >> 3, j >> 3, k >> 3 });

    return slot < 0 ? -1 : static_cast<std::int64_t>(slot) * kSparseTileVoxels + sparseTileVoxelOffset(i & 7, j & 7, k & 7);
}

// Floating regions by flood fill: fluid cells joined through open faces, a region floating when
// none of its cells has an open face to a non-fluid cell or past the tiles, numbered in the order
// of their first cell.
std::vector<std::int32_t>
floodFillRegions(const RandomTables& t,
                 std::size_t& count)
{
    const std::size_t cells = t.types.size();
    const std::uint8_t fluid = static_cast<std::uint8_t>(PyroCellType::eFluid);
    const auto at = [&t](std::size_t cell, int a, int d) {
        const SparseTileCoord& c = t.topology.coordOf(static_cast<std::int32_t>(cell / kSparseTileVoxels));
        const int off = static_cast<int>(cell % kSparseTileVoxels);
        int g[3] = { c.x * 8 + (off >> 6), c.y * 8 + ((off >> 3) & 7), c.z * 8 + (off & 7) };
        g[a] += d;

        return cellOf(t.topology, g[0], g[1], g[2]);
    };
    std::vector<std::int32_t> region(cells, -1);
    std::vector<std::int32_t> component(cells, -1);
    count = 0;
    std::int32_t components = 0;
    for (std::size_t seed = 0; seed < cells; ++seed) {
        if (t.types[seed] != fluid || component[seed] >= 0) {
            continue;
        }
        std::vector<std::size_t> members { seed };
        component[seed] = components;
        bool touches = false;
        for (std::size_t m = 0; m < members.size(); ++m) {
            const std::size_t cell = members[m];
            for (int a = 0; a < 3; ++a) {
                const std::int64_t lower = at(cell, a, -1);
                if (t.weights[static_cast<std::size_t>(a)][cell] > 0.f) {
                    if (lower < 0 || t.types[static_cast<std::size_t>(lower)] != fluid) {
                        touches = true;
                    } else if (component[static_cast<std::size_t>(lower)] < 0) {
                        component[static_cast<std::size_t>(lower)] = components;
                        members.push_back(static_cast<std::size_t>(lower));
                    }
                }
                const std::int64_t upper = at(cell, a, 1);
                if (upper < 0 || t.weights[static_cast<std::size_t>(a)][static_cast<std::size_t>(upper)] <= 0.f) {
                    continue;
                }
                if (t.types[static_cast<std::size_t>(upper)] != fluid) {
                    touches = true;
                } else if (component[static_cast<std::size_t>(upper)] < 0) {
                    component[static_cast<std::size_t>(upper)] = components;
                    members.push_back(static_cast<std::size_t>(upper));
                }
            }
        }
        ++components;
        if (!touches) {
            for (std::size_t cell : members) {
                region[cell] = static_cast<std::int32_t>(count);
            }
            ++count;
        }
    }

    return region;
}

} // namespace

TEST(PyroPressure, FloatingRegionsMatchAFloodFill)
{
    std::size_t floating = 0;
    for (std::uint32_t seed = 0; seed < 12; ++seed) {
        const double closedFaces = 0.1 * (seed % 6);
        const RandomTables t = randomTables(seed, 2 + static_cast<int>(seed % 3), closedFaces);
        PyroMultigrid mg;
        mg.build(t.topology, t.types, t.weights, PyroMultigridSettings());
        std::size_t count = 0;
        const std::vector<std::int32_t> expected = floodFillRegions(t, count);
        floating += count;
        ASSERT_EQ(mg.floatingRegionCount(), count) << "seed " << seed;
        if (count == 0) {
            EXPECT_TRUE(mg.floatingRegions().empty()) << "seed " << seed;
            continue;
        }
        ASSERT_EQ(mg.floatingRegions().size(), expected.size()) << "seed " << seed;
        for (std::size_t c = 0; c < expected.size(); ++c) {
            ASSERT_EQ(mg.floatingRegions()[c], expected[c]) << "seed " << seed << ", cell " << c;
        }
    }
    EXPECT_GT(floating, 100u);
}

TEST(PyroPressure, BuildKeepsTheHierarchyUntilItsInputsChange)
{
    const RandomTables t = randomTables(3, 3, 0.2);
    PyroMultigridSettings settings;
    PyroMultigrid mg;
    mg.build(t.topology, t.types, t.weights, settings);
    const std::uint64_t first = mg.revision();
    EXPECT_NE(first, 0u);
    const std::size_t regions = mg.floatingRegionCount();

    settings.smoothingSweeps = 3;
    settings.coarsestSweeps = 7;
    mg.build(t.topology, t.types, t.weights, settings);
    EXPECT_EQ(mg.revision(), first);
    EXPECT_EQ(mg.settings().smoothingSweeps, 3);
    EXPECT_EQ(mg.settings().coarsestSweeps, 7);
    EXPECT_EQ(mg.floatingRegionCount(), regions);

    std::uint64_t last = first;
    const auto expectRebuilt = [&](const SparseTileTopology& topology, const std::vector<std::uint8_t>& types, const std::array<std::vector<float>, 3>& weights,
                                   const PyroMultigridSettings& s, const char* what) {
        mg.build(topology, types, weights, s);
        EXPECT_NE(mg.revision(), last) << what;
        last = mg.revision();
        PyroMultigrid fresh;
        fresh.build(topology, types, weights, s);
        ASSERT_EQ(mg.levelCount(), fresh.levelCount()) << what;
        EXPECT_EQ(mg.floatingRegionCount(), fresh.floatingRegionCount()) << what;
        EXPECT_EQ(mg.floatingRegions(), fresh.floatingRegions()) << what;
        for (int l = 0; l < mg.levelCount(); ++l) {
            EXPECT_EQ(mg.level(l).cellTypes, fresh.level(l).cellTypes) << what << ", level " << l;
        }
    };

    std::size_t fluidCell = 0;
    while (t.types[fluidCell] != static_cast<std::uint8_t>(PyroCellType::eFluid)) {
        ++fluidCell;
    }
    std::vector<std::uint8_t> solid = t.types;
    solid[fluidCell] = static_cast<std::uint8_t>(PyroCellType::eSolid);
    expectRebuilt(t.topology, solid, t.weights, settings, "a cell turned solid");

    std::array<std::vector<float>, 3> weights = t.weights;
    weights[1][fluidCell] = weights[1][fluidCell] > 0.f ? 0.f : 1.f;
    expectRebuilt(t.topology, solid, weights, settings, "a face weight changed");

    PyroMultigridSettings shifted = settings;
    shifted.diagonalShift = 0.5;
    expectRebuilt(t.topology, solid, weights, shifted, "a diagonal shift");

    const RandomTables other = randomTables(3, 4, 0.2);
    expectRebuilt(other.topology, other.types, other.weights, settings, "other tiles");

    mg.build(other.topology, other.types, other.weights, settings);
    EXPECT_EQ(mg.revision(), last);
}

TEST(PyroPressure, RepeatedProjectionsMatchAFreshSolver)
{
    PyroPressureSolver solver;
    PyroPressureSettings settings;
    settings.tolerance = 1e-4;
    std::uint64_t revision = 0;
    for (int pass = 0; pass < 3; ++pass) {
        SparseTileField field = makeBlock();
        const int solid = field.addScalarField("solid", 0.f);
        const int solidEnd = pass < 2 ? 16 : 20;
        for (int i = 8; i < solidEnd; ++i) {
            for (int j = 8; j < solidEnd; ++j) {
                for (int k = 8; k < solidEnd; ++k) {
                    field.setScalarValue(solid, i, j, k, 1.f);
                }
            }
        }
        fillVelocity(field, kN);
        if (pass == 1) {
            for (int a = 0; a < 3; ++a) {
                float* v = field.velocityData(a);
                for (std::size_t c = 0; c < field.velocityTileCount() * kSparseTileVoxels; ++c) {
                    v[c] *= -0.5f;
                }
            }
        }
        settings.solidFractionField = solid;
        SparseTileField copy = field;

        solver.project(field, settings);
        PyroPressureSolver fresh;
        fresh.project(copy, settings);
        if (pass == 1) {
            EXPECT_EQ(solver.multigrid().revision(), revision);
        } else {
            EXPECT_NE(solver.multigrid().revision(), revision);
        }
        revision = solver.multigrid().revision();
        for (int a = 0; a < 3; ++a) {
            for (std::size_t c = 0; c < field.velocityTileCount() * kSparseTileVoxels; ++c) {
                ASSERT_EQ(field.velocityData(a)[c], copy.velocityData(a)[c]) << "pass " << pass << ", axis " << a << ", voxel " << c;
            }
        }
        EXPECT_EQ(solver.pressure(), fresh.pressure()) << "pass " << pass;
    }
}
