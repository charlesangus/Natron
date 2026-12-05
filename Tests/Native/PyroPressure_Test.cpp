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
