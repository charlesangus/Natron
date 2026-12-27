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
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroAdvect.h"
#include "Engine/Geo/Pyro/PyroProject.h"
#include "Engine/Geo/Sparse/SparseTileField.h"

NATRON_NAMESPACE_USING

namespace {

constexpr int kN = 32;
// Three tiles a side: wide enough to resolve the ring, small enough for many steps.
constexpr int kRingN = 24;
constexpr double kPi = 3.14159265358979323846;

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

SparseTileField
makeBlock(int n = kN)
{
    SparseTileField field(1., { 0., 0., 0. });
    field.setActiveTiles(cubeTiles(0, n / kSparseTileDim));

    return field;
}

PyroPressureSettings
closedBox(int n = kN)
{
    PyroPressureSettings settings;
    settings.tolerance = 1e-5;
    settings.walls.enabled = true;
    settings.walls.min = { 0, 0, 0 };
    settings.walls.max = { n, n, n };

    return settings;
}

// The vector potential of a vortex ring around the z axis through the centre of a box n voxels
// wide: g(rho, z) times the azimuthal direction scaled by rho, a Gaussian tube around the circle.
std::array<double, 3>
ringPotential(double x,
              double y,
              double z,
              int n)
{
    const double radius = n / 4.;
    const double width = 3.5 * n / 32.;
    const double c = 0.5 * n;
    const double px = x - c;
    const double py = y - c;
    const double pz = z - 0.4 * n;
    const double rho = std::sqrt(px * px + py * py);
    const double g = std::exp(-((rho - radius) * (rho - radius) + pz * pz) / (width * width));

    return { -py * g, px * g, 0. };
}

// The curl of ringPotential() at a face centre, by central differences of the analytic potential.
double
ringVelocity(int axis,
             double x,
             double y,
             double z,
             int n)
{
    constexpr double e = 1e-3;
    const auto d = [&](int component, int along) {
        double lo[3] = { x, y, z };
        double hi[3] = { x, y, z };
        lo[along] -= e;
        hi[along] += e;
        return (ringPotential(hi[0], hi[1], hi[2], n)[static_cast<std::size_t>(component)] - ringPotential(lo[0], lo[1], lo[2], n)[static_cast<std::size_t>(component)]) / (2. * e);
    };
    switch (axis) {
    case 0:
        return d(2, 1) - d(1, 2);
    case 1:
        return d(0, 2) - d(2, 0);
    default:
        return d(1, 0) - d(0, 1);
    }
}

// A projected vortex ring scaled to a peak face speed of 1.
SparseTileField
vortexRing(int n)
{
    SparseTileField field = makeBlock(n);
    for (int a = 0; a < 3; ++a) {
        for (int i = 0; i <= n; ++i) {
            for (int j = 0; j <= n; ++j) {
                for (int k = 0; k <= n; ++k) {
                    double p[3] = { i + 0.5, j + 0.5, k + 0.5 };
                    p[a] -= 0.5;
                    field.setVelocityValue(a, i, j, k, static_cast<float>(ringVelocity(a, p[0], p[1], p[2], n)));
                }
            }
        }
    }
    PyroPressureSolver solver;
    solver.project(field, closedBox(n));
    float peak = 0.f;
    const std::size_t cells = field.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < cells; ++i) {
            peak = std::max(peak, std::fabs(field.velocityData(a)[i]));
        }
    }
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < cells; ++i) {
            field.velocityData(a)[i] /= peak;
        }
    }

    return field;
}

double
kineticEnergy(const SparseTileField& field)
{
    double sum = 0.;
    const std::size_t cells = field.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < cells; ++i) {
            const double v = field.velocityData(a)[i];
            sum += v * v;
        }
    }

    return 0.5 * sum;
}

PyroAdvectSettings
semiLagrangian()
{
    PyroAdvectSettings advect;
    advect.fields.scheme = PyroAdvectionScheme::eSemiLagrangian;
    advect.fields.clampValues = PyroAdvectClamp::eNone;

    return advect;
}

// Semi-Lagrangian diffusion would swamp the energy the projection removes.
PyroAdvectSettings
maccormack()
{
    PyroAdvectSettings advect;
    advect.fields.scheme = PyroAdvectionScheme::eModifiedMacCormack;
    advect.fields.clampValues = PyroAdvectClamp::eRevert;

    return advect;
}

double
runRing(PyroAdvectionReflection reflection,
        int n,
        int steps,
        double dt)
{
    SparseTileField field = vortexRing(n);
    PyroProjectSettings settings;
    settings.reflection = reflection;
    settings.pressure = closedBox(n);
    PyroProjectStepper stepper;
    for (int s = 0; s < steps; ++s) {
        const PyroProjectStats stats = stepper.step(field, dt, maccormack(), settings);
        EXPECT_TRUE(stats.converged);
    }

    return kineticEnergy(field);
}

// The largest |div u - goal| over the n^3 cells of a field on makeBlock(n).
double
worstDivergenceBeyondGoal(const SparseTileField& field,
                          int goal,
                          int n)
{
    double worst = 0.;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            for (int k = 0; k < n; ++k) {
                double div = 0.;
                for (int a = 0; a < 3; ++a) {
                    int hi[3] = { i, j, k };
                    ++hi[a];
                    div += field.velocityValue(a, hi[0], hi[1], hi[2]) - field.velocityValue(a, i, j, k);
                }
                worst = std::max(worst, std::fabs(div - field.scalarValue(goal, i, j, k)));
            }
        }
    }

    return worst;
}

// A goal divergence of `rate` in the ball of radius 3 voxels around the centre of makeBlock(n).
void
setExpansion(SparseTileField& field,
             int goal,
             int n,
             float rate)
{
    const int c = n / 2;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            for (int k = 0; k < n; ++k) {
                const int di = i - c, dj = j - c, dk = k - c;
                (void)field.setScalarValue(goal, i, j, k, (di * di + dj * dj + dk * dk <= 9) ? rate : 0.f);
            }
        }
    }
}

float
largestReflection(const SparseTileField& field)
{
    const int r = field.staggeredFieldIndex(kPyroReflectionField);
    float largest = 0.f;
    if (r < 0) {
        return largest;
    }
    const std::size_t cells = field.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < cells; ++i) {
            largest = std::max(largest, std::fabs(field.staggeredData(r, a)[i]));
        }
    }

    return largest;
}

} // namespace

TEST(PyroProject, ReflectionKeepsVortexRingEnergy)
{
    // A CFL of 1 at the peak speed: few large steps, where each projection takes the most.
    const double initial = kineticEnergy(vortexRing(kRingN));
    const double disabled = runRing(PyroAdvectionReflection::eDisabled, kRingN, 10, 1.);
    const double single = runRing(PyroAdvectionReflection::eSingleProject, kRingN, 10, 1.);
    ASSERT_TRUE(std::isfinite(single));
    EXPECT_LT(disabled, initial);
    EXPECT_GT(single, 1.25 * disabled);
    // Reflection amount 1 stays bounded: no step adds energy beyond the advection's own error.
    EXPECT_LT(single, 1.05 * initial);
}

TEST(PyroProject, StepCountsProjections)
{
    SparseTileField field = vortexRing(kRingN);
    PyroProjectSettings settings;
    settings.pressure = closedBox(kRingN);
    PyroProjectStepper stepper;
    EXPECT_EQ(stepper.step(field, 0.5, semiLagrangian(), settings).projections, 1);
    settings.reflection = PyroAdvectionReflection::eSingleProject;
    EXPECT_EQ(stepper.step(field, 0.5, semiLagrangian(), settings).projections, 1);
    settings.reflection = PyroAdvectionReflection::eDoubleProject;
    EXPECT_EQ(stepper.step(field, 0.5, semiLagrangian(), settings).projections, 2);
}

TEST(PyroProject, ZeroReflectionAmountMatchesPlainHalfSteps)
{
    // With amount 0 the reflected field is the projected one, so Double-Project is two
    // advect-project halves.
    SparseTileField reflected = vortexRing(kRingN);
    SparseTileField halves = reflected;
    PyroProjectSettings settings;
    settings.pressure = closedBox(kRingN);
    settings.reflection = PyroAdvectionReflection::eDoubleProject;
    settings.reflectionAmount = 0.;
    PyroProjectStepper stepper;
    stepper.step(reflected, 0.5, semiLagrangian(), settings);

    PyroPressureSettings pressure = closedBox(kRingN);
    pressure.timeStep = 0.5;
    PyroPressureSolver solver;
    for (int s = 0; s < 2; ++s) {
        pyroAdvectVelocity(halves, 0.25, semiLagrangian());
        solver.project(halves, pressure);
    }
    const std::size_t cells = halves.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < cells; ++i) {
            ASSERT_FLOAT_EQ(reflected.velocityData(a)[i], halves.velocityData(a)[i]);
        }
    }
}

TEST(PyroProject, SingleProjectCarriesTheReflectionToTheNextStep)
{
    SparseTileField field = vortexRing(kRingN);
    PyroProjectSettings settings;
    settings.pressure = closedBox(kRingN);
    settings.reflection = PyroAdvectionReflection::eSingleProject;
    PyroProjectStepper stepper;
    EXPECT_EQ(field.staggeredFieldIndex(kPyroReflectionField), -1);
    stepper.step(field, 1., maccormack(), settings);
    ASSERT_GE(field.staggeredFieldIndex(kPyroReflectionField), 0);
    EXPECT_GT(largestReflection(field), 0.f);

    // The step leaves the velocity projected, so projecting it again changes it only within the
    // solver's tolerance.
    SparseTileField again = field;
    PyroPressureSolver solver;
    solver.project(again, closedBox(kRingN));
    const std::size_t cells = field.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < cells; ++i) {
            ASSERT_NEAR(field.velocityData(a)[i], again.velocityData(a)[i], 1e-3);
        }
    }
}

TEST(PyroProject, ZeroSingleProjectAmountMatchesDisabledAndClearsTheReflection)
{
    SparseTileField single = vortexRing(kRingN);
    PyroProjectSettings settings;
    settings.pressure = closedBox(kRingN);
    settings.reflection = PyroAdvectionReflection::eSingleProject;
    PyroProjectStepper stepper;
    stepper.step(single, 0.5, semiLagrangian(), settings);
    ASSERT_GT(largestReflection(single), 0.f);

    // The amount may animate down to 0 part way, and a stale reflection must not come back later.
    SparseTileField disabled = single;
    settings.reflectionAmount = 0.;
    PyroProjectSettings plain = settings;
    plain.reflection = PyroAdvectionReflection::eDisabled;
    for (int s = 0; s < 2; ++s) {
        stepper.step(single, 0.5, semiLagrangian(), settings);
        stepper.step(disabled, 0.5, semiLagrangian(), plain);
    }
    EXPECT_EQ(largestReflection(single), 0.f);
    const std::size_t cells = single.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < cells; ++i) {
            ASSERT_FLOAT_EQ(single.velocityData(a)[i], disabled.velocityData(a)[i]);
        }
    }
}

TEST(PyroProject, ViscosityDampsShearLayerAtAnalyticRate)
{
    constexpr double kViscosity = 0.5;
    constexpr int kSteps = 20;
    const double k = kPi / kN;
    // nu k^2 T = 1: the layer decays to 1/e.
    const double dt = 1. / (kViscosity * k * k * kSteps);

    SparseTileField field = makeBlock();
    std::vector<double> profile(kN);
    for (int j = 0; j < kN; ++j) {
        profile[static_cast<std::size_t>(j)] = std::cos(k * (j + 0.5));
        for (int i = 0; i <= kN; ++i) {
            for (int kk = 0; kk <= kN; ++kk) {
                field.setVelocityValue(0, i, j, kk, static_cast<float>(profile[static_cast<std::size_t>(j)]));
            }
        }
    }
    PyroViscositySettings viscosity;
    viscosity.viscosity = kViscosity;
    const PyroPressureSettings domain;
    for (int s = 0; s < kSteps; ++s) {
        const std::array<PyroSolveStats, 3> stats = pyroApplyViscosity(field, dt, viscosity, domain);
        EXPECT_TRUE(stats[0].converged);
    }

    const double expected = std::exp(-kViscosity * k * k * dt * kSteps);
    for (int i : { 1, kN / 2, kN - 1 }) {
        for (int kk : { 1, kN / 2, kN - 1 }) {
            double num = 0.;
            double den = 0.;
            for (int j = 0; j < kN; ++j) {
                const double c = profile[static_cast<std::size_t>(j)];
                num += field.velocityValue(0, i, j, kk) * c;
                den += c * c;
            }
            EXPECT_NEAR(num / den, expected, 0.1 * expected) << "face " << i << ", " << kk;
        }
    }
    EXPECT_EQ(field.velocityValue(1, kN / 2, kN / 2, kN / 2), 0.f);
}

TEST(PyroProject, ZeroViscosityLeavesVelocityAlone)
{
    SparseTileField field = vortexRing(kRingN);
    const SparseTileField before = field;
    const std::array<PyroSolveStats, 3> stats = pyroApplyViscosity(field, 1., PyroViscositySettings(), closedBox(kRingN));
    EXPECT_TRUE(stats[0].converged && stats[1].converged && stats[2].converged);
    const std::size_t cells = field.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < cells; ++i) {
            ASSERT_EQ(field.velocityData(a)[i], before.velocityData(a)[i]);
        }
    }
}

TEST(PyroProject, HourglassRemovesCheckerboard)
{
    SparseTileField field = makeBlock();
    for (int i = 0; i <= kN; ++i) {
        for (int j = 0; j <= kN; ++j) {
            for (int k = 0; k <= kN; ++k) {
                field.setVelocityValue(0, i, j, k, ((i + j + k) & 1) ? 1.f : -1.f);
            }
        }
    }
    PyroHourglassSettings hourglass;
    hourglass.amount = 1.;
    pyroFilterHourglass(field, hourglass, PyroPressureSettings());
    for (int i = 3; i < kN - 3; ++i) {
        for (int j = 3; j < kN - 3; ++j) {
            for (int k = 3; k < kN - 3; ++k) {
                ASSERT_NEAR(field.velocityValue(0, i, j, k), 0.f, 1e-5f);
            }
        }
    }
}

TEST(PyroProject, HourglassScaledByDivergenceSparesSolenoidalModes)
{
    // A checkerboard in y and z of the x component is divergence-free, so only the unscaled
    // filter touches it.
    SparseTileField field = makeBlock();
    for (int i = 0; i <= kN; ++i) {
        for (int j = 0; j <= kN; ++j) {
            for (int k = 0; k <= kN; ++k) {
                field.setVelocityValue(0, i, j, k, ((j + k) & 1) ? 1.f : -1.f);
            }
        }
    }
    SparseTileField unscaled = field;
    PyroHourglassSettings hourglass;
    hourglass.amount = 1.;
    hourglass.scaleByDivergence = true;
    pyroFilterHourglass(field, hourglass, PyroPressureSettings());
    hourglass.relativeDivergence = true;
    SparseTileField relative = unscaled;
    pyroFilterHourglass(relative, hourglass, PyroPressureSettings());
    hourglass.scaleByDivergence = false;
    pyroFilterHourglass(unscaled, hourglass, PyroPressureSettings());

    const int c = kN / 2;
    const float before = ((c + c) & 1) ? 1.f : -1.f;
    EXPECT_FLOAT_EQ(field.velocityValue(0, c, c, c), before);
    EXPECT_FLOAT_EQ(relative.velocityValue(0, c, c, c), before);
    // L L of the mode is 64 times it, against the full checkerboard's 144.
    EXPECT_NEAR(unscaled.velocityValue(0, c, c, c), before * (1.f - 64.f / 144.f), 1e-5f);
}

TEST(PyroProject, HourglassStrengthFollowsDivergence)
{
    // A single divergent face: the absolute measure saturates at divergence scale 1, a tiny scale
    // weakens the filter in proportion.
    const auto run = [](double scale) {
        SparseTileField field = makeBlock();
        field.setVelocityValue(0, kN / 2, kN / 2, kN / 2, 1.f);
        PyroHourglassSettings hourglass;
        hourglass.amount = 1.;
        hourglass.scaleByDivergence = true;
        hourglass.divergenceScale = scale;
        pyroFilterHourglass(field, hourglass, PyroPressureSettings());
        return 1.f - field.velocityValue(0, kN / 2, kN / 2, kN / 2);
    };
    const float full = run(1.);
    const float weak = run(0.01);
    EXPECT_GT(full, 0.f);
    EXPECT_NEAR(weak, 0.01f * full, 1e-6f);
}

namespace {

// A velocity with both checkerboard and divergent parts, so the divergence-scaled strength varies.
SparseTileField
mixedVelocity()
{
    SparseTileField field = makeBlock();
    for (int i = 0; i <= kN; ++i) {
        for (int j = 0; j <= kN; ++j) {
            for (int k = 0; k <= kN; ++k) {
                const float board = ((i + j + k) & 1) ? 0.5f : -0.5f;
                field.setVelocityValue(0, i, j, k, board + 0.02f * static_cast<float>(i * j % 7));
                field.setVelocityValue(1, i, j, k, 0.1f * std::sin(0.3f * static_cast<float>(i + 2 * k)));
                field.setVelocityValue(2, i, j, k, 0.05f * static_cast<float>((j * k) % 5));
            }
        }
    }

    return field;
}

// amount * pyroHourglassStrength of cell (i, j, k), from the velocity before the filter.
float
expectedStrength(const SparseTileField& field,
                 const PyroHourglassSettings& hourglass,
                 int i,
                 int j,
                 int k)
{
    float div = 0.f;
    float speed2 = 0.f;
    for (int a = 0; a < 3; ++a) {
        const float lo = field.velocityValue(a, i, j, k);
        const float hi = field.velocityValue(a, i + (a == 0), j + (a == 1), k + (a == 2));
        div += hi - lo;
        const float mid = 0.5f * (lo + hi);
        speed2 += mid * mid;
    }

    return static_cast<float>(hourglass.amount) * pyroHourglassStrength(hourglass, div, speed2, static_cast<float>(1. / field.velocityVoxelSize()));
}

} // namespace

TEST(PyroProject, TheFilterStrengthGuideHoldsAmountTimesStrength)
{
    for (int mode = 0; mode < 3; ++mode) {
        SparseTileField field = mixedVelocity();
        PyroHourglassSettings hourglass;
        hourglass.amount = 0.7;
        hourglass.scaleByDivergence = mode > 0;
        hourglass.relativeDivergence = mode > 1;
        // Relative divergence runs one to two orders above the absolute one on this field, so a
        // smaller scale keeps it below saturation and the strength still varies between cells.
        hourglass.divergenceScale = mode > 1 ? 0.05 : 0.8;
        hourglass.strengthField = field.addScalarField(kPyroFilterStrengthField, 5.f);
        const SparseTileField before = field;
        pyroFilterHourglass(field, hourglass, PyroPressureSettings());
        float peak = 0.f;
        float least = 1.f;
        for (int i = 3; i < kN - 3; ++i) {
            for (int j = 3; j < kN - 3; ++j) {
                for (int k = 3; k < kN - 3; ++k) {
                    const float expected = expectedStrength(before, hourglass, i, j, k);
                    ASSERT_NEAR(expected, field.scalarValue(hourglass.strengthField, i, j, k), 1e-6f) << mode << " " << i << " " << j << " " << k;
                    peak = std::max(peak, expected);
                    least = std::min(least, expected);
                }
            }
        }
        if (mode == 0) {
            EXPECT_FLOAT_EQ(0.7f, least);
        } else {
            EXPECT_LT(least, peak) << mode;
        }
    }
}

TEST(PyroProject, AZeroAmountZeroesTheFilterStrengthGuide)
{
    SparseTileField field = mixedVelocity();
    PyroHourglassSettings hourglass;
    hourglass.strengthField = field.addScalarField(kPyroFilterStrengthField, 0.f);
    const std::size_t cells = field.tileCount() * kSparseTileVoxels;
    std::fill(field.scalarData(hourglass.strengthField), field.scalarData(hourglass.strengthField) + cells, 3.f);
    const SparseTileField before = field;
    pyroFilterHourglass(field, hourglass, PyroPressureSettings());
    const float* guide = field.scalarData(hourglass.strengthField);
    EXPECT_TRUE(std::all_of(guide, guide + cells, [](float v) { return v == 0.f; }));
    for (int a = 0; a < 3; ++a) {
        EXPECT_TRUE(std::equal(before.velocityData(a), before.velocityData(a) + cells, field.velocityData(a))) << a;
    }

    hourglass.strengthField = field.scalarFieldCount();
    EXPECT_THROW(pyroFilterHourglass(field, hourglass, PyroPressureSettings()), std::invalid_argument);
}

TEST(PyroProject, ACoarserVelocityLatticeGivesEachVoxelItsCellsStrength)
{
    SparseTileField field(1., { 0., 0., 0. }, 2.);
    field.setActiveTiles(cubeTiles(0, kN / kSparseTileDim));
    PyroHourglassSettings hourglass;
    hourglass.amount = 0.5;
    hourglass.strengthField = field.addScalarField(kPyroFilterStrengthField, 0.f);
    pyroFilterHourglass(field, hourglass, PyroPressureSettings());
    for (int i = 4; i < kN - 4; ++i) {
        for (int j = 4; j < kN - 4; ++j) {
            for (int k = 4; k < kN - 4; ++k) {
                ASSERT_FLOAT_EQ(0.5f, field.scalarValue(hourglass.strengthField, i, j, k)) << i << " " << j << " " << k;
            }
        }
    }
}

TEST(PyroProject, DoubleProjectLeavesTheLastFilterPassInTheGuide)
{
    const double dt = 0.5;
    PyroProjectSettings settings;
    settings.reflection = PyroAdvectionReflection::eDoubleProject;
    settings.pressure = closedBox(kRingN);
    settings.hourglass.amount = 1.;
    settings.hourglass.scaleByDivergence = true;
    settings.hourglass.relativeDivergence = true;
    settings.hourglass.divergenceScale = 1e4;
    SparseTileField field = vortexRing(kRingN);
    settings.hourglass.strengthField = field.addScalarField(kPyroFilterStrengthField, 0.f);
    SparseTileField replay = field;
    PyroProjectStepper stepper;
    (void)stepper.step(field, dt, semiLagrangian(), settings);

    // The stepper's passes, one by one, keeping the guide of each filter pass.
    PyroPressureSettings pressure = settings.pressure;
    pressure.timeStep = dt;
    PyroPressureSolver solver;
    const std::size_t velocityCells = replay.velocityTileCount() * kSparseTileVoxels;
    const std::size_t cells = replay.tileCount() * kSparseTileVoxels;
    std::array<std::vector<float>, 3> removed;
    pyroAdvectVelocity(replay, 0.5 * dt, semiLagrangian());
    for (int a = 0; a < 3; ++a) {
        removed[a].assign(replay.velocityData(a), replay.velocityData(a) + velocityCells);
    }
    (void)solver.project(replay, pressure);
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < velocityCells; ++i) {
            removed[a][i] = static_cast<float>(settings.reflectionAmount) * (replay.velocityData(a)[i] - removed[a][i]);
        }
    }
    pyroFilterHourglass(replay, settings.hourglass, pressure);
    const float* guide = replay.scalarData(settings.hourglass.strengthField);
    const std::vector<float> firstPass(guide, guide + cells);
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < velocityCells; ++i) {
            const float projected = replay.velocityData(a)[i];
            replay.velocityData(a)[i] = projected + removed[a][i];
            removed[a][i] = projected;
        }
    }
    pyroAdvectVelocity(replay, 0.5 * dt, semiLagrangian(), { removed[0].data(), removed[1].data(), removed[2].data() });
    (void)solver.project(replay, pressure);
    pyroFilterHourglass(replay, settings.hourglass, pressure);

    const float* stepped = field.scalarData(settings.hourglass.strengthField);
    double lastDiff = 0.;
    double firstDiff = 0.;
    for (std::size_t i = 0; i < cells; ++i) {
        lastDiff = std::max(lastDiff, static_cast<double>(std::fabs(stepped[i] - guide[i])));
        firstDiff = std::max(firstDiff, static_cast<double>(std::fabs(stepped[i] - firstPass[i])));
    }
    EXPECT_LE(lastDiff, 1e-5);
    EXPECT_GT(firstDiff, 1e-3);
}

// A burning flame's expansion fades from step to step. The velocity a step leaves is the one the
// next step's scalars ride on, so any divergence it carries beyond the goal stretches or squeezes
// the smoke; carried with alternating sign, it makes the density pulse frame to frame.
TEST(PyroProject, AFadingExpansionLeavesNoDivergenceBeyondTheGoal)
{
    constexpr int n = 16;
    const float rates[] = { 7.f, 5.f, 3.f, 1.f, 0.f, 0.f };
    const PyroAdvectionReflection modes[] = { PyroAdvectionReflection::eDisabled, PyroAdvectionReflection::eSingleProject,
                                              PyroAdvectionReflection::eDoubleProject };
    for (const PyroAdvectionReflection mode : modes) {
        SparseTileField field = makeBlock(n);
        const int goal = field.addScalarField("goal", 0.f);
        PyroProjectSettings settings;
        settings.reflection = mode;
        settings.pressure.goalDivergenceField = goal;
        // The default tolerance: the solve measures its true residual in float, and the rounding of
        // the large potential an expansion this strong needs is already past 1e-6.
        PyroProjectStepper stepper;
        int step = 0;
        for (const float rate : rates) {
            setExpansion(field, goal, n, rate);
            const PyroProjectStats stats = stepper.step(field, 0.1, semiLagrangian(), settings);
            EXPECT_TRUE(stats.converged) << "mode " << (int)mode << ", step " << step;
            EXPECT_LE(worstDivergenceBeyondGoal(field, goal, n), 1e-3) << "mode " << (int)mode << ", step " << step << ", goal " << rate;
            ++step;
        }
    }
}

// At full reflection the part a projection removes comes back at the next step; it must come back
// beside the velocity, or each projection takes it out and puts it back with the opposite sign.
TEST(PyroProject, FullSingleProjectReflectionNeitherAlternatesNorGrowsTheDivergence)
{
    constexpr int n = 16;
    constexpr int steps = 20;
    SparseTileField field = vortexRing(n);
    const int goal = field.addScalarField("goal", 0.f);
    PyroProjectSettings settings;
    settings.reflection = PyroAdvectionReflection::eSingleProject;
    settings.reflectionAmount = 1.;
    settings.pressure.goalDivergenceField = goal;
    PyroProjectStepper stepper;
    float peakReflection = 0.f;
    for (int s = 0; s < steps; ++s) {
        // The expansion fades out over the first half, so the second half shows what is left over.
        const float rate = (s < steps / 2) ? 4.f * (1.f - (float)s / (steps / 2)) : 0.f;
        setExpansion(field, goal, n, rate);
        const PyroProjectStats stats = stepper.step(field, 0.1, maccormack(), settings);
        EXPECT_TRUE(stats.converged) << "step " << s;
        EXPECT_LE(worstDivergenceBeyondGoal(field, goal, n), 1e-3) << "step " << s << ", goal " << rate;
        const float reflection = largestReflection(field);
        ASSERT_TRUE(std::isfinite(reflection)) << "step " << s;
        if (s < steps / 2) {
            peakReflection = std::max(peakReflection, reflection);
        } else {
            // What is left goes on swapping sign at full reflection, but holds its size.
            EXPECT_LE(reflection, 1.5f * peakReflection) << "step " << s;
        }
        ASSERT_TRUE(std::isfinite(kineticEnergy(field))) << "step " << s;
    }
    EXPECT_GT(peakReflection, 0.f);
}

TEST(PyroProject, ValidatesSettings)
{
    PyroProjectSettings settings;
    EXPECT_NO_THROW(pyroValidateProjectSettings(settings));
    settings.reflectionAmount = -1.;
    EXPECT_THROW(pyroValidateProjectSettings(settings), std::invalid_argument);
    settings = PyroProjectSettings();
    settings.viscosity.viscosity = std::nan("");
    EXPECT_THROW(pyroValidateProjectSettings(settings), std::invalid_argument);
    settings = PyroProjectSettings();
    settings.hourglass.amount = 1.5;
    EXPECT_THROW(pyroValidateProjectSettings(settings), std::invalid_argument);
    settings = PyroProjectSettings();
    settings.hourglass.divergenceScale = -1.;
    EXPECT_THROW(pyroValidateProjectSettings(settings), std::invalid_argument);

    SparseTileField field = makeBlock();
    PyroProjectStepper stepper;
    EXPECT_THROW(stepper.step(field, -1., semiLagrangian(), PyroProjectSettings()), std::invalid_argument);
}
