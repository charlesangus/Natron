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
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroSideInputCache.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"

#ifdef NATRON_HAVE_GPU
#include "Native/NativeGpuParity.h"

#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.1;
constexpr double kStep = 1. / 24.;

std::vector<SparseTileCoord>
tileBox(int tiles)
{
    std::vector<SparseTileCoord> coords;
    for (int x = 0; x < tiles; ++x) {
        for (int y = 0; y < tiles; ++y) {
            for (int z = 0; z < tiles; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }

    return coords;
}

void
fill(SparseTileField& field,
     const char* name,
     float value)
{
    float* data = field.scalarData(field.scalarFieldIndex(name));
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        data[i] = value;
    }
}

SparseTileField
box(float temperature,
    float density)
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(tileBox(2));
    fill(field, kPyroTemperatureField, temperature);
    fill(field, kPyroDensityField, density);

    return field;
}

PyroBuoyancySettings
noBuoyancy()
{
    PyroBuoyancySettings s;
    s.buoyancyScale = 0.;

    return s;
}

PyroWindSettings
wind(double speed,
     const std::array<double, 3>& direction)
{
    PyroWindSettings s;
    s.windSpeed = speed;
    s.windDirection = direction;

    return s;
}

SparseTileField
varied()
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(tileBox(3));
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    for (int i = 0; i < 24; ++i) {
        for (int j = 0; j < 24; ++j) {
            for (int k = 0; k < 24; ++k) {
                (void)field.setScalarValue(temperature, i, j, k, (float)(0.5 + 0.5 * std::sin(0.3 * i + 0.2 * j - 0.1 * k)));
                (void)field.setScalarValue(density, i, j, k, (float)(0.5 + 0.5 * std::cos(0.25 * i - 0.15 * j + 0.35 * k)));
                for (int a = 0; a < 3; ++a) {
                    (void)field.setVelocityValue(a, i, j, k, (float)(0.1 * std::sin(0.4 * (i + a) + 0.3 * j * k)));
                }
            }
        }
    }

    return field;
}

PyroBuoyancySettings
everyBuoyancy()
{
    PyroBuoyancySettings s;
    s.buoyancyScale = 1.5;
    s.gravityDirection = { 0.3, -1., 0.2 };
    s.densityInfluencesGravity = true;
    s.gravityScale = 0.7;
    s.densityRange = { 0.1, 0.9 };
    s.densityRamp.resize(kPyroDensityRampSamples);
    for (int i = 0; i < kPyroDensityRampSamples; ++i) {
        const double x = (double)i / (double)(kPyroDensityRampSamples - 1);
        s.densityRamp[static_cast<std::size_t>(i)] = (float)(x * x);
    }
    s.terminalVelocity = 0.05;

    return s;
}

// The value of scalar @p index at the @p axis face of voxel (i, j, k): the mean of the two voxels sharing it.
double
atFace(const SparseTileField& field,
       int index,
       int axis,
       int i,
       int j,
       int k)
{
    const int below[3] = { i - (axis == 0), j - (axis == 1), k - (axis == 2) };

    return 0.5 * ((double)field.scalarValue(index, below[0], below[1], below[2]) + (double)field.scalarValue(index, i, j, k));
}

// The largest difference between @p field's velocity and @p expected(axis, i, j, k, velocity before)
// over the faces of voxels [lo, hi) on each axis, @p before holding the velocity before.
double
worstAgainst(const SparseTileField& before,
             const SparseTileField& field,
             int lo,
             int hi,
             const std::function<double(int, int, int, int, double)>& expected)
{
    double worst = 0.;
    for (int a = 0; a < 3; ++a) {
        for (int i = lo; i < hi; ++i) {
            for (int j = lo; j < hi; ++j) {
                for (int k = lo; k < hi; ++k) {
                    const double want = expected(a, i, j, k, before.velocityValue(a, i, j, k));
                    worst = std::max(worst, std::abs(want - field.velocityValue(a, i, j, k)));
                }
            }
        }
    }

    return worst;
}

PyroSubstep
substep()
{
    PyroSubstep sub;
    sub.frame = 1;
    sub.dt = kStep;

    return sub;
}

// With @p asScalars, the volume is the scalar fields <name>.x/.y/.z instead of a vector field.
PyroSideInputTilesConstPtr
sideTiles(const std::string& name,
          const SparseTileVec3d& origin,
          const std::function<SparseTileVec3f(int, int, int)>& value,
          bool asScalars)
{
    SparseTileField field(kVoxel, origin, 1.);
    int vector = -1;
    int scalars[3] = { -1, -1, -1 };
    if (asScalars) {
        scalars[0] = field.addScalarField(name + ".x", 0.f);
        scalars[1] = field.addScalarField(name + ".y", 0.f);
        scalars[2] = field.addScalarField(name + ".z", 0.f);
    } else {
        vector = field.addVectorField(name, { 0.f, 0.f, 0.f });
    }
    field.setActiveTiles(tileBox(2));
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            for (int k = 0; k < 16; ++k) {
                const SparseTileVec3f v = value(i, j, k);
                if (asScalars) {
                    for (int c = 0; c < 3; ++c) {
                        (void)field.setScalarValue(scalars[c], i, j, k, v[static_cast<std::size_t>(c)]);
                    }
                } else {
                    (void)field.setVectorValue(vector, i, j, k, v);
                }
            }
        }
    }

    return std::make_shared<const PyroSideInputTiles>(GeoDetailConstPtr(), std::move(field));
}

// Side tiles holding scalar fields, each named and filled by one of @p fields.
PyroSideInputTilesConstPtr
sideScalars(const std::vector<std::pair<std::string, std::function<float(int, int, int)>>>& fields,
            const SparseTileVec3d& origin)
{
    SparseTileField field(kVoxel, origin, 1.);
    std::vector<int> indices;
    for (const auto& f : fields) {
        indices.push_back(field.addScalarField(f.first, 0.f));
    }
    field.setActiveTiles(tileBox(2));
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            for (int k = 0; k < 16; ++k) {
                for (std::size_t n = 0; n < fields.size(); ++n) {
                    (void)field.setScalarValue(indices[n], i, j, k, fields[n].second(i, j, k));
                }
            }
        }
    }

    return std::make_shared<const PyroSideInputTiles>(GeoDetailConstPtr(), std::move(field));
}

// Side tiles holding the vector fields "push", at constant(), and "gust", at (1, -1, 2).
PyroSideInputTilesConstPtr
twoVectorVolumes()
{
    SparseTileField field(kVoxel, { 0., 0., 0. }, 1.);
    const int push = field.addVectorField("push", { 0.f, 0.f, 0.f });
    const int gust = field.addVectorField("gust", { 0.f, 0.f, 0.f });
    field.setActiveTiles(tileBox(2));
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            for (int k = 0; k < 16; ++k) {
                (void)field.setVectorValue(push, i, j, k, { 0.5f, 3.f, -1.f });
                (void)field.setVectorValue(gust, i, j, k, { 1.f, -1.f, 2.f });
            }
        }
    }

    return std::make_shared<const PyroSideInputTiles>(GeoDetailConstPtr(), std::move(field));
}

SparseTileVec3f
constant(int /*i*/,
         int /*j*/,
         int /*k*/)
{
    return { 0.5f, 3.f, -1.f };
}

SparseTileVec3f
wavy(int i,
     int j,
     int k)
{
    return { (float)std::sin(0.3 * i + 0.1 * k), (float)(2. * std::cos(0.2 * j - 0.4 * i)), (float)(0.5 * std::sin(0.25 * (i + j + k))) };
}

// Relative to the larger value or 1e-3.
double
worstVelocityDifference(const SparseTileField& x,
                        const SparseTileField& y)
{
    EXPECT_EQ(x.velocityTileCount(), y.velocityTileCount());
    if (x.velocityTileCount() != y.velocityTileCount()) {
        return 1e30;
    }
    const std::size_t faces = x.velocityTileCount() * kSparseTileVoxels;
    double worst = 0.;
    for (int a = 0; a < 3; ++a) {
        const float* p = x.velocityData(a);
        const float* q = y.velocityData(a);
        for (std::size_t at = 0; at < faces; ++at) {
            const double scale = std::max({ std::abs((double)p[at]), std::abs((double)q[at]), 1e-3 });
            worst = std::max(worst, std::abs((double)p[at] - (double)q[at]) / scale);
        }
    }

    return worst;
}

bool
sameVelocity(const SparseTileField& x,
             const SparseTileField& y)
{
    if (x.velocityTileCount() != y.velocityTileCount()) {
        return false;
    }
    const std::size_t faces = x.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        if (!std::equal(x.velocityData(a), x.velocityData(a) + faces, y.velocityData(a))) {
            return false;
        }
    }

    return true;
}

constexpr const char* kStencil = "mask";

// varied() with a stencil open (0.9) for voxels at i >= 12 and closed (0.2) below. With a background
// of 0 or 1, no face samples it near 0.5, so the CPU and GPU agree on every face.
SparseTileField
stencilled(float background)
{
    SparseTileField field = varied();
    const int mask = field.addScalarField(kStencil, background);
    for (int i = 0; i < 24; ++i) {
        for (int j = 0; j < 24; ++j) {
            for (int k = 0; k < 24; ++k) {
                (void)field.setScalarValue(mask, i, j, k, (i >= 12) ? 0.9f : 0.2f);
            }
        }
    }

    return field;
}

PyroStencilSettings
maskStencil()
{
    PyroStencilSettings s;
    s.field = kStencil;

    return s;
}

// Whether the stencil is open at the @p axis face of voxel (i, j, k), sampled at its world position.
bool
openAtWorld(const SparseTileField& field,
            int axis,
            int i,
            int j,
            int k)
{
    return pyroStencilOpen(field.sampleScalar(field.scalarFieldIndex(kStencil), field.velocityFaceToWorld(axis, i, j, k)));
}

// The same in scalar index space, where buoyancy samples its fields.
bool
openAtIndex(const SparseTileField& field,
            int axis,
            int i,
            int j,
            int k)
{
    SparseTileVec3d p = { (double)i, (double)j, (double)k };
    p[static_cast<std::size_t>(axis)] -= 0.5;

    return pyroStencilOpen(field.sampleScalarIndex(field.scalarFieldIndex(kStencil), p));
}

// Each face of @p field must equal @p plain, the pass without a stencil, where @p open says so and
// @p before elsewhere; and the plain pass must change faces on both sides, or the check proves nothing.
void
expectOnlyOpenFacesChange(const SparseTileField& before,
                          const SparseTileField& plain,
                          const SparseTileField& field,
                          const std::function<bool(int, int, int, int)>& open,
                          const char* pass)
{
    ASSERT_EQ(before.velocityTileCount(), field.velocityTileCount()) << pass;
    ASSERT_EQ(plain.velocityTileCount(), field.velocityTileCount()) << pass;
    const SparseTileTopology& topology = field.velocityTopology();
    int openChanged = 0;
    int closedKept = 0;
    for (std::int32_t slot = 0; slot < (std::int32_t)field.velocityTileCount(); ++slot) {
        const SparseTileCoord c = topology.coordOf(slot);
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            const int i = c.x * kSparseTileDim + (off >> 6);
            const int j = c.y * kSparseTileDim + ((off >> 3) & 7);
            const int k = c.z * kSparseTileDim + (off & 7);
            const std::size_t at = static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off);
            for (int a = 0; a < 3; ++a) {
                const float was = before.velocityData(a)[at];
                const float moved = plain.velocityData(a)[at];
                const bool isOpen = open(a, i, j, k);
                ASSERT_EQ(isOpen ? moved : was, field.velocityData(a)[at]) << pass << " axis " << a << " at " << i << " " << j << " " << k;
                if (moved != was) {
                    ++(isOpen ? openChanged : closedKept);
                }
            }
        }
    }
    EXPECT_GT(openChanged, 0) << pass;
    EXPECT_GT(closedKept, 0) << pass;
}

} // namespace

TEST(PyroForces, HotCellsAccelerateAgainstGravityAtTheBuoyancyScale)
{
    PyroBuoyancySettings s;
    s.buoyancyScale = 2.;
    const double T = 0.5;
    const double expected = s.buoyancyScale * s.gravityAcceleration * T * (s.referenceTemperature - s.ambientTemperature) / s.ambientTemperature * kStep;

    SparseTileField hot = box((float)T, 0.f);
    pyroApplyBuoyancy(hot, kStep, s);
    EXPECT_NEAR(expected, hot.velocityValue(1, 6, 6, 6), 1e-5 * expected);
    EXPECT_NEAR(0., hot.velocityValue(0, 6, 6, 6), 1e-7);
    EXPECT_NEAR(0., hot.velocityValue(2, 6, 6, 6), 1e-7);

    SparseTileField cold = box(0.f, 0.f);
    pyroApplyBuoyancy(cold, kStep, s);
    EXPECT_NEAR(0., cold.velocityValue(1, 6, 6, 6), 1e-7);

    s.gravityDirection = { 2., 0., 0. };
    SparseTileField sideways = box((float)T, 0.f);
    pyroApplyBuoyancy(sideways, kStep, s);
    EXPECT_NEAR(-expected, sideways.velocityValue(0, 6, 6, 6), 1e-5 * expected);
    EXPECT_NEAR(0., sideways.velocityValue(1, 6, 6, 6), 1e-7);
}

TEST(PyroForces, TerminalVelocityCapsTheSpeed)
{
    PyroBuoyancySettings s = noBuoyancy();
    s.densityInfluencesGravity = true;
    s.terminalVelocity = 0.5;
    SparseTileField limited = box(0.f, 1.f);
    SparseTileField free = box(0.f, 1.f);
    PyroBuoyancySettings unlimited = s;
    unlimited.terminalVelocity = 0.;
    for (int n = 0; n < 48; ++n) {
        pyroApplyBuoyancy(limited, kStep, s);
        pyroApplyBuoyancy(free, kStep, unlimited);
        EXPECT_GE(limited.velocityValue(1, 6, 6, 6), -s.terminalVelocity - 1e-6) << "substep " << n;
    }
    EXPECT_NEAR(-s.terminalVelocity, limited.velocityValue(1, 6, 6, 6), 1e-6);
    EXPECT_NEAR(-s.gravityAcceleration * 48. * kStep, free.velocityValue(1, 6, 6, 6), 1e-3);
    EXPECT_NEAR(0., limited.velocityValue(0, 6, 6, 6), 1e-7);
}

TEST(PyroForces, DensityRampWeighsGravity)
{
    PyroBuoyancySettings s = noBuoyancy();
    s.densityInfluencesGravity = true;
    s.densityRange = { 0., 2. };
    s.densityRamp.assign(kPyroDensityRampSamples, 0.f);
    for (int i = 0; i < kPyroDensityRampSamples; ++i) {
        s.densityRamp[static_cast<std::size_t>(i)] = (float)i / (float)(kPyroDensityRampSamples - 1);
    }
    SparseTileField field = box(0.f, 1.f);
    pyroApplyBuoyancy(field, kStep, s);
    EXPECT_NEAR(-s.gravityAcceleration * 0.5 * kStep, field.velocityValue(1, 6, 6, 6), 1e-5);
}

TEST(PyroForces, WindPullsTheVelocityAndBecomesTheBackground)
{
    const PyroWindSettings s = wind(2., { 0., 0., 3. });
    SparseTileField field = box(0.f, 0.f);
    pyroApplyWind(field, kStep, s);
    EXPECT_NEAR(2. * (1. - std::exp(-kStep)), field.velocityValue(2, 6, 6, 6), 1e-6);
    const SparseTileVec3f background = field.velocityBackground();
    EXPECT_FLOAT_EQ(0.f, background[0]);
    EXPECT_FLOAT_EQ(2.f, background[2]);
}

TEST(PyroForces, AWindDroppingToZeroClearsTheBackground)
{
    PyroWindSettings s = wind(2., { 1., 0., 0. });
    SparseTileField field = box(0.f, 0.f);
    pyroApplyWind(field, kStep, s);
    ASSERT_FLOAT_EQ(2.f, field.velocityBackground()[0]);

    s.windSpeed = 0.;
    pyroApplyWind(field, kStep, s);
    const SparseTileVec3f background = field.velocityBackground();
    EXPECT_FLOAT_EQ(0.f, background[0]);
    EXPECT_FLOAT_EQ(0.f, background[1]);
    EXPECT_FLOAT_EQ(0.f, background[2]);
}

TEST(PyroForces, TheBuoyancyStepFollowsTheFieldsAtEachFace)
{
    const PyroBuoyancySettings s = everyBuoyancy();
    const PyroBuoyancyStep step(s);
    EXPECT_TRUE(step.writesVelocity());
    EXPECT_FALSE(step.setsVelocityBackground());
    const SparseTileField before = varied();
    SparseTileField field = varied();
    EXPECT_TRUE(step.note(field).empty());
    field.setVelocityBackground({ 0.f, 0.25f, 0.f });
    step.applyCpu(field, substep());
    EXPECT_FLOAT_EQ(0.25f, field.velocityBackground()[1]);

    const int temperature = before.scalarFieldIndex(kPyroTemperatureField);
    const int density = before.scalarFieldIndex(kPyroDensityField);
    const double length = std::sqrt(0.3 * 0.3 + 1. + 0.2 * 0.2);
    std::size_t held = 0;
    const double worst = worstAgainst(before, field, 1, 24, [&](int a, int i, int j, int k, double v) {
        const double g = s.gravityDirection[(std::size_t)a] / length;
        const double T = atFace(before, temperature, a, i, j, k);
        const double rise = 1.5 * 9.81 * T * (590. - 295.) / 295. * kStep;
        const double remapped = std::clamp((atFace(before, density, a, i, j, k) - 0.1) / 0.8, 0., 1.);
        const double fall = 0.7 * 9.81 * remapped * remapped * std::abs(g) * kStep;
        const double alongGravity = (g > 0.) ? v : -v;
        const double room = std::max(0., 0.05 * std::abs(g) - alongGravity);
        held += (room < fall) ? 1 : 0;

        return v - rise * g + std::copysign(std::min(fall, room), g);
    });
    EXPECT_LT(worst, 1e-5);
    EXPECT_GT(held, 0u);
}

TEST(PyroForces, TheWindStepPullsEveryFaceTowardTheWind)
{
    const PyroWindStep step(wind(0.8, { 1., 0., 1. }));
    EXPECT_TRUE(step.writesVelocity());
    EXPECT_TRUE(step.setsVelocityBackground());
    EXPECT_TRUE(step.residentFields().empty());
    const SparseTileField before = varied();
    SparseTileField field = varied();
    step.applyCpu(field, substep());
    const double along = 0.8 / std::sqrt(2.);
    const double target[3] = { along, 0., along };
    EXPECT_LT(worstAgainst(before, field, 0, 24, [&](int a, int /*i*/, int /*j*/, int /*k*/, double v) { return target[a] + (v - target[a]) * std::exp(-kStep); }), 1e-6);
    const SparseTileVec3f background = field.velocityBackground();
    const SparseTileVec3f stepWind = step.velocityBackground(field);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_FLOAT_EQ((float)target[c], background[c]) << "component " << c;
        EXPECT_FLOAT_EQ((float)target[c], stepWind[c]) << "component " << c;
    }
}

namespace {

void
uniformVelocity(SparseTileField& field,
                const SparseTileVec3f& u)
{
    for (int a = 0; a < 3; ++a) {
        std::fill(field.velocityData(a), field.velocityData(a) + field.velocityTileCount() * kSparseTileVoxels, u[static_cast<std::size_t>(a)]);
    }
}

std::array<double, 3>
velocityAt(const SparseTileField& field,
           int i,
           int j,
           int k)
{
    return { field.velocityValue(0, i, j, k), field.velocityValue(1, i, j, k), field.velocityValue(2, i, j, k) };
}

double
dot(const std::array<double, 3>& x,
    const std::array<double, 3>& y)
{
    return x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
}

std::array<double, 3>
unit(const std::array<double, 3>& d)
{
    const double l = std::sqrt(dot(d, d));

    return { d[0] / l, d[1] / l, d[2] / l };
}

std::vector<float>
squareRamp()
{
    std::vector<float> ramp(kPyroControlRampSamples);
    for (int i = 0; i < kPyroControlRampSamples; ++i) {
        const double x = (double)i / (double)(kPyroControlRampSamples - 1);
        ramp[static_cast<std::size_t>(i)] = (float)(x * x);
    }

    return ramp;
}

} // namespace

TEST(PyroForces, EqualTurnAndJoinSpeedsPullEachFaceTowardItsWindComponent)
{
    const PyroWindSettings s = wind(0.8, { 1., 0., 1. });
    const SparseTileVec3f windVelocity = pyroWindVelocity(s);
    const SparseTileField before = varied();
    SparseTileField field = varied();
    pyroApplyWind(field, kStep, s);
    const double weight = 1. - std::exp(-kStep);
    const std::size_t faces = field.velocityTileCount() * kSparseTileVoxels;
    std::size_t different = 0;
    for (int a = 0; a < 3; ++a) {
        const double target = windVelocity[static_cast<std::size_t>(a)];
        for (std::size_t at = 0; at < faces; ++at) {
            double v = before.velocityData(a)[at];
            v += (target - v) * weight;
            different += (static_cast<float>(v) != field.velocityData(a)[at]) ? 1 : 0;
        }
    }
    EXPECT_EQ(0u, different);

    PyroWindSettings fast = s;
    fast.turnSpeed = 2.5;
    fast.joinSpeed = 2.5;
    SparseTileField quick = varied();
    pyroApplyWind(quick, kStep, fast);
    EXPECT_LT(worstAgainst(before, quick, 0, 24, [&](int a, int, int, int, double v) {
                  const double target = windVelocity[static_cast<std::size_t>(a)];

                  return target + (v - target) * std::exp(-2.5 * kStep);
              }),
              1e-6);
}

TEST(PyroForces, JoinSpeedAloneClosesTheAlongWindGapAndKeepsTheCrossWind)
{
    const double J = 3.;
    PyroWindSettings axis = wind(2., { 1., 0., 0. });
    axis.turnSpeed = 0.;
    axis.joinSpeed = J;
    const SparseTileField before = varied();
    SparseTileField field = varied();
    pyroApplyWind(field, kStep, axis);
    EXPECT_LT(worstAgainst(before, field, 0, 24, [&](int a, int, int, int, double v) {
                  return (a == 0) ? v * std::exp(-J * kStep) + 2. * (1. - std::exp(-J * kStep)) : v;
              }),
              1e-6);

    PyroWindSettings oblique = wind(2., { 1., 1., 0. });
    oblique.turnSpeed = 0.;
    oblique.joinSpeed = J;
    const std::array<double, 3> d = unit(oblique.windDirection);
    const std::array<double, 3> u = { 0.3, -0.2, 0.5 };
    SparseTileField uniform = box(0.f, 0.f);
    uniformVelocity(uniform, { (float)u[0], (float)u[1], (float)u[2] });
    pyroApplyWind(uniform, kStep, oblique);
    const std::array<double, 3> v = velocityAt(uniform, 8, 8, 8);
    const double along = dot(u, d) * std::exp(-J * kStep) + 2. * (1. - std::exp(-J * kStep));
    EXPECT_NEAR(along, dot(v, d), 1e-6);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR(u[c] - dot(u, d) * d[c], v[c] - dot(v, d) * d[c], 1e-6) << "component " << c;
    }
}

TEST(PyroForces, TurnSpeedAloneKeepsTheAlongWindSpeed)
{
    const double T = 3.;
    PyroWindSettings oblique = wind(2., { 1., 1., 0. });
    oblique.turnSpeed = T;
    oblique.joinSpeed = 0.;
    const std::array<double, 3> d = unit(oblique.windDirection);
    const std::array<double, 3> u = { 0.3, -0.2, 0.5 };
    SparseTileField field = box(0.f, 0.f);
    uniformVelocity(field, { (float)u[0], (float)u[1], (float)u[2] });
    pyroApplyWind(field, kStep, oblique);
    const std::array<double, 3> v = velocityAt(field, 8, 8, 8);
    EXPECT_NEAR(dot(u, d), dot(v, d), 1e-6);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR((u[c] - dot(u, d) * d[c]) * std::exp(-T * kStep), v[c] - dot(v, d) * d[c], 1e-6) << "component " << c;
    }
}

TEST(PyroForces, TheWindDoesNotDependOnTheSubstep)
{
    PyroWindSettings s = wind(1.5, { 1., 1., -0.5 });
    s.turnSpeed = 2.;
    s.joinSpeed = 0.5;
    SparseTileField once = box(0.f, 0.f);
    SparseTileField twice = box(0.f, 0.f);
    uniformVelocity(once, { 0.3f, -0.2f, 0.5f });
    uniformVelocity(twice, { 0.3f, -0.2f, 0.5f });
    pyroApplyWind(once, 2. * kStep, s);
    pyroApplyWind(twice, kStep, s);
    pyroApplyWind(twice, kStep, s);
    EXPECT_LT(worstAgainst(once, twice, 4, 12, [](int, int, int, int, double v) { return v; }), 1e-6);
}

TEST(PyroForces, AControlAtZeroLeavesTheVelocityAloneAndWeighsTheBackground)
{
    PyroWindSettings s = wind(2., { 1., 0., 1. });
    s.turnSpeed = 2.;
    s.joinSpeed = 0.5;
    s.control.use = true;
    SparseTileField still = varied();
    fill(still, kPyroDensityField, 0.f);
    SparseTileField stillBefore = still;
    pyroApplyWind(still, kStep, s);
    EXPECT_TRUE(sameVelocity(stillBefore, still));
    const SparseTileVec3f quiet = still.velocityBackground();
    EXPECT_FLOAT_EQ(0.f, quiet[0]);
    EXPECT_FLOAT_EQ(0.f, quiet[2]);

    SparseTileField full = varied();
    fill(full, kPyroDensityField, 1.f);
    pyroApplyWind(full, kStep, s);
    SparseTileField uncontrolled = varied();
    PyroWindSettings plain = s;
    plain.control.use = false;
    pyroApplyWind(uncontrolled, kStep, plain);
    EXPECT_LT(worstAgainst(uncontrolled, full, 1, 23, [](int, int, int, int, double v) { return v; }), 1e-6);

    s.control.field = "missing";
    const PyroWindStep step(s);
    SparseTileField missing = varied();
    EXPECT_NE(std::string::npos, step.note(missing).find("missing")) << step.note(missing);
    step.applyCpu(missing, substep());
    EXPECT_TRUE(sameVelocity(uncontrolled, missing));
    EXPECT_FLOAT_EQ(pyroWindVelocity(s)[0], missing.velocityBackground()[0]);
}

TEST(PyroForces, ANoteSeesTheFieldsTheOtherStepsAdd)
{
    SparseTileField field(kVoxel, { 0., 0., 0. });
    (void)field.addScalarField(kPyroDensityField, 0.f);
    field.setActiveTiles(tileBox(2));
    PyroWindSettings w = wind(2., { 1., 0., 0. });
    w.control.use = true;
    w.control.field = kPyroTemperatureField;
    const std::vector<PyroMicrosolverStepConstPtr> windOnly = { std::make_shared<PyroWindStep>(w) };
    const std::vector<PyroMicrosolverStepConstPtr> both = { std::make_shared<PyroBuoyancyStep>(everyBuoyancy()), windOnly[0], nullptr };

    const std::vector<std::string> alone = pyroMicrosolverNotes(field, windOnly);
    ASSERT_EQ(1u, alone.size());
    EXPECT_NE(std::string::npos, alone[0].find(kPyroTemperatureField)) << alone[0];

    const std::vector<std::string> notes = pyroMicrosolverNotes(field, both);
    ASSERT_EQ(3u, notes.size());
    EXPECT_NE(std::string::npos, notes[0].find(kPyroTemperatureField)) << notes[0];
    EXPECT_TRUE(notes[1].empty()) << notes[1];
    EXPECT_TRUE(notes[2].empty());
    EXPECT_LT(field.scalarFieldIndex(kPyroTemperatureField), 0);
}

TEST(PyroForces, ABoundSplitActsOnHalfTheDomainAndLeavesTheBackground)
{
    PyroWindSettings s = wind(2., { 1., 0., 0. });
    s.bound.use = true;
    s.bound.axis = 1;
    // An empty range is a step: faces at y >= 0.75 get the wind, those below none.
    s.bound.remap.range = { 0.75, 0.75 };
    const SparseTileField before = varied();
    SparseTileField field = varied();
    pyroApplyWind(field, kStep, s);
    SparseTileField unbound = varied();
    PyroWindSettings plain = s;
    plain.bound.use = false;
    pyroApplyWind(unbound, kStep, plain);
    for (int a = 0; a < 3; ++a) {
        for (int i = 0; i < 24; ++i) {
            for (int j = 0; j < 24; ++j) {
                for (int k = 0; k < 24; ++k) {
                    const SparseTileField& want = (j >= 8) ? unbound : before;
                    ASSERT_EQ(want.velocityValue(a, i, j, k), field.velocityValue(a, i, j, k)) << a << " " << i << " " << j << " " << k;
                }
            }
        }
    }
    EXPECT_FLOAT_EQ(2.f, field.velocityBackground()[0]);
}

TEST(PyroForces, NegativeOrNonFiniteWindSpeedsThrow)
{
    const double nan = std::nan("");
    for (const double bad : { -1., nan, HUGE_VAL }) {
        PyroWindSettings turn = wind(1., { 1., 0., 0. });
        turn.turnSpeed = bad;
        PyroWindSettings join = wind(1., { 1., 0., 0. });
        join.joinSpeed = bad;
        SparseTileField field = box(0.f, 0.f);
        EXPECT_THROW(pyroApplyWind(field, kStep, turn), std::invalid_argument) << bad;
        EXPECT_THROW(pyroApplyWind(field, kStep, join), std::invalid_argument) << bad;
    }
    PyroWindSettings zero = wind(1., { 1., 0., 0. });
    zero.turnSpeed = 0.;
    zero.joinSpeed = 0.;
    EXPECT_NO_THROW(pyroValidateWind(zero));
}

TEST(PyroForces, BuoyancyWithoutATemperatureFieldAsksForItAndSaysSo)
{
    PyroBuoyancySettings s;
    s.buoyancyScale = 2.;
    s.densityInfluencesGravity = true;
    s.densityField = "smoke";
    const PyroBuoyancyStep step(s);
    const std::vector<PyroResidentField> resident = step.residentFields();
    ASSERT_EQ(1u, resident.size());
    EXPECT_EQ(std::string(kPyroTemperatureField), resident.front().name);
    EXPECT_TRUE(resident.front().type == PyroResidentField::Type::eScalar);
    EXPECT_FLOAT_EQ(0.f, resident.front().defaultValue[0]);

    SparseTileField field(kVoxel, { 0., 0., 0. }, 1.);
    (void)field.addScalarField(kPyroDensityField, 0.f);
    field.setActiveTiles(tileBox(1));
    const std::string note = step.note(field);
    EXPECT_NE(std::string::npos, note.find(kPyroTemperatureField)) << note;
    EXPECT_NE(std::string::npos, note.find("smoke")) << note;
    step.applyCpu(field, substep());
    EXPECT_FLOAT_EQ(0.f, field.velocityValue(1, 3, 3, 3));

    PyroBuoyancySettings none;
    none.buoyancyScale = 0.;
    EXPECT_TRUE(PyroBuoyancyStep(none).residentFields().empty());
}

TEST(PyroForces, AFieldForceAddsItsAccelerationTimesTheStep)
{
    const SparseTileField before = varied();
    const int density = before.scalarFieldIndex(kPyroDensityField);
    const SparseTileVec3f push = constant(0, 0, 0);
    for (const PyroFieldForceMode mode : { PyroFieldForceMode::eAbsolute, PyroFieldForceMode::eScaled }) {
        for (const bool asScalars : { false, true }) {
            PyroFieldForceSettings s;
            s.mode = mode;
            s.volumes = { "push" };
            const PyroFieldForceStep step(s, sideTiles("push", { 0., 0., 0. }, constant, asScalars));
            EXPECT_TRUE(step.writesVelocity());
            SparseTileField field = varied();
            EXPECT_TRUE(step.note(field).empty()) << step.note(field);
            step.applyCpu(field, substep());
            // The volume fills voxels [0, 16) of the simulation's 24.
            const bool scaled = mode == PyroFieldForceMode::eScaled;
            const double inside = worstAgainst(before, field, 1, 15, [&](int a, int i, int j, int k, double v) {
                const double weight = scaled ? atFace(before, density, a, i, j, k) : 1.;

                return v + push[(std::size_t)a] * weight * kStep;
            });
            EXPECT_LT(inside, 1e-6) << "scalars " << asScalars << " scaled " << scaled;
            const double outside = worstAgainst(before, field, 18, 24, [](int, int, int, int, double v) { return v; });
            EXPECT_EQ(outside, 0.) << "scalars " << asScalars << " scaled " << scaled;
        }
    }
}

TEST(PyroForces, TheFieldForceScaleMultipliesTheAcceleration)
{
    PyroFieldForceSettings s;
    s.scale = -2.;
    const PyroFieldForceStep step(s, sideTiles("push", { 0., 0., 0. }, constant, false));
    SparseTileField field = box(0.f, 0.f);
    step.applyCpu(field, substep());
    EXPECT_NEAR(-2. * 3. * kStep, field.velocityValue(1, 6, 6, 6), 1e-6);
    EXPECT_NEAR(-2. * -1. * kStep, field.velocityValue(2, 6, 6, 6), 1e-6);
}

TEST(PyroForces, AFieldForceWithoutItsVolumesDoesNothingAndSaysSo)
{
    const SparseTileField before = varied();

    PyroFieldForceSettings named;
    named.volumes = { "gone" };
    const PyroFieldForceStep missing(named, sideTiles("push", { 0., 0., 0. }, constant, false));
    SparseTileField field = varied();
    EXPECT_NE(std::string::npos, missing.note(field).find("gone")) << missing.note(field);
    missing.applyCpu(field, substep());
    EXPECT_TRUE(sameVelocity(before, field));

    const PyroFieldForceStep unconnected { PyroFieldForceSettings {}, PyroSideInputTilesConstPtr {} };
    EXPECT_FALSE(unconnected.note(field).empty());
    unconnected.applyCpu(field, substep());
    EXPECT_TRUE(sameVelocity(before, field));

    PyroFieldForceSettings scaled;
    scaled.mode = PyroFieldForceMode::eScaled;
    scaled.densityField = "smoke";
    const PyroFieldForceStep noDensity(scaled, sideTiles("push", { 0., 0., 0. }, constant, false));
    EXPECT_NE(std::string::npos, noDensity.note(field).find("smoke")) << noDensity.note(field);
    noDensity.applyCpu(field, substep());
    EXPECT_TRUE(sameVelocity(before, field));
}

TEST(PyroForces, TheFieldForceNoteSaysHowToUseWhatItIsGiven)
{
    const SparseTileField before = varied();
    const PyroFieldForceSettings all;

    const std::string unconnected = pyroFieldForceVolumesNote(all, nullptr);
    EXPECT_NE(std::string::npos, unconnected.find("Connect VDB volumes to Force Volumes")) << unconnected;

    const PyroSideInputTiles noVolumes(GeoDetailConstPtr(), SparseTileField(kVoxel, { 0., 0., 0. }, 1.));
    const std::string meshesOnly = pyroFieldForceVolumesNote(all, &noVolumes);
    EXPECT_NE(std::string::npos, meshesOnly.find("no Float or Vec3f VDB volume")) << meshesOnly;

    const PyroSideInputTilesConstPtr ramp = sideScalars({ { "height", [](int i, int, int) { return (float)(2. * i * kVoxel); } } }, { 0., 0., 0. });
    const std::string scalarsOnly = pyroFieldForceVolumesNote(all, ramp.get());
    EXPECT_NE(std::string::npos, scalarsOnly.find("only the scalar volumes height")) << scalarsOnly;
    SparseTileField untouched = varied();
    PyroFieldForceStep(all, ramp).applyCpu(untouched, substep());
    EXPECT_TRUE(sameVelocity(before, untouched));

    PyroFieldForceSettings wrong;
    wrong.volumes = { "gone" };
    const std::string missing = pyroFieldForceVolumesNote(wrong, ramp.get());
    EXPECT_NE(std::string::npos, missing.find("Not among the force volumes: gone")) << missing;
    EXPECT_NE(std::string::npos, missing.find("Force Volumes holds height")) << missing;

    PyroFieldForceSettings named;
    named.volumes = { "height" };
    EXPECT_EQ(std::string(), pyroFieldForceVolumesNote(named, ramp.get()));
    SparseTileField pushed = varied();
    PyroFieldForceStep(named, ramp).applyCpu(pushed, substep());
    EXPECT_FALSE(sameVelocity(before, pushed));
}

TEST(PyroForces, TreatAsWindEasesTowardTheTargetAndStopsThere)
{
    PyroFieldForceSettings s;
    s.treatAsWind = true;
    s.scale = 2.;
    s.volumes = { "push" };
    const PyroFieldForceStep step(s, sideTiles("push", { 0., 0., 0. }, constant, false));
    SparseTileField field = box(0.f, 0.f);
    const SparseTileVec3f push = constant(0, 0, 0);
    step.applyCpu(field, substep());
    const double eased = 1. - std::exp(-kStep);
    for (int a = 0; a < 3; ++a) {
        EXPECT_NEAR(2. * push[(std::size_t)a] * eased, field.velocityValue(a, 6, 6, 6), 1e-6) << "axis " << a;
    }
    PyroSubstep sub = substep();
    for (int n = 0; n < 40; ++n) {
        sub.dt = 1.;
        step.applyCpu(field, sub);
    }
    const SparseTileField settled = field;
    step.applyCpu(field, substep());
    for (int a = 0; a < 3; ++a) {
        EXPECT_NEAR(2. * push[(std::size_t)a], field.velocityValue(a, 6, 6, 6), 1e-5) << "axis " << a;
        EXPECT_NEAR(settled.velocityValue(a, 6, 6, 6), field.velocityValue(a, 6, 6, 6), 1e-5) << "axis " << a;
    }
}

TEST(PyroForces, TreatAsWindPullsTowardTheSumOfItsVolumes)
{
    PyroFieldForceSettings s;
    s.treatAsWind = true;
    s.volumes = { "push", "gust" };
    const PyroFieldForceStep step(s, twoVectorVolumes());
    SparseTileField field = box(0.f, 0.f);
    uniformVelocity(field, { 0.2f, 0.1f, -0.3f });
    const SparseTileField before = field;
    step.applyCpu(field, substep());
    const double target[3] = { 1.5, 2., 1. };
    const double w = 1. - std::exp(-kStep);
    EXPECT_LT(worstAgainst(before, field, 1, 15, [&](int a, int, int, int, double v) { return v + (target[a] - v) * w; }), 1e-6);
}

TEST(PyroForces, AFasterJoinSpeedClosesTheGapFaster)
{
    double gaps[2] = { 0., 0. };
    for (int n = 0; n < 2; ++n) {
        PyroFieldForceSettings s;
        s.treatAsWind = true;
        s.joinSpeed = (n == 0) ? 1. : 2.;
        const PyroFieldForceStep step(s, sideTiles("push", { 0., 0., 0. }, constant, false));
        SparseTileField field = box(0.f, 0.f);
        step.applyCpu(field, substep());
        gaps[n] = 3. - field.velocityValue(1, 6, 6, 6);
        EXPECT_NEAR(3. * std::exp(-s.joinSpeed * kStep), gaps[n], 1e-6) << "join speed " << s.joinSpeed;
    }
    EXPECT_LT(gaps[1], gaps[0]);
}

TEST(PyroForces, TreatAsWindInTheScaledModeEasesAtTheDensity)
{
    PyroFieldForceSettings s;
    s.treatAsWind = true;
    s.mode = PyroFieldForceMode::eScaled;
    const PyroFieldForceStep step(s, sideTiles("push", { 0., 0., 0. }, constant, false));
    for (const float density : { 0.f, -1.f }) {
        SparseTileField field = box(0.f, density);
        uniformVelocity(field, { 0.2f, 0.1f, -0.3f });
        const SparseTileField before = field;
        step.applyCpu(field, substep());
        EXPECT_TRUE(sameVelocity(before, field)) << "density " << density;
    }
    SparseTileField dense = box(0.f, 2.f);
    step.applyCpu(dense, substep());
    EXPECT_NEAR(3. * (1. - std::exp(-2. * kStep)), dense.velocityValue(1, 6, 6, 6), 1e-6);
}

TEST(PyroForces, TreatAsWindOffIgnoresTheJoinSpeed)
{
    PyroFieldForceSettings plain;
    plain.volumes = { "push" };
    PyroFieldForceSettings other = plain;
    other.joinSpeed = 5.;
    const PyroSideInputTilesConstPtr side = sideTiles("push", { 0., 0., 0. }, wavy, false);
    SparseTileField x = varied();
    SparseTileField y = varied();
    PyroFieldForceStep(plain, side).applyCpu(x, substep());
    PyroFieldForceStep(other, side).applyCpu(y, substep());
    EXPECT_TRUE(sameVelocity(x, y));

    PyroFieldForceSettings bad;
    bad.treatAsWind = true;
    bad.joinSpeed = -1.;
    SparseTileField field = box(0.f, 0.f);
    EXPECT_THROW(pyroApplyFieldForce(field, kStep, bad, side->field()), std::invalid_argument);
    bad.treatAsWind = false;
    EXPECT_NO_THROW(pyroApplyFieldForce(field, kStep, bad, side->field()));
}

TEST(PyroForces, AScalarVolumePushesAlongItsGradient)
{
    PyroFieldForceSettings s;
    s.volumes = { "height" };
    // 2 per world unit along x: voxel i sits at x = i * kVoxel.
    const PyroFieldForceStep ramp(s, sideScalars({ { "height", [](int i, int, int) { return (float)(2. * i * kVoxel); } } }, { 0., 0., 0. }));
    const SparseTileField before = box(0.f, 0.f);
    SparseTileField field = box(0.f, 0.f);
    EXPECT_TRUE(ramp.note(field).empty()) << ramp.note(field);
    ramp.applyCpu(field, substep());
    EXPECT_LT(worstAgainst(before, field, 2, 14, [](int a, int, int, int, double v) { return v + ((a == 0) ? 2. * kStep : 0.); }), 1e-5);

    const PyroFieldForceStep flat(s, sideScalars({ { "height", [](int, int, int) { return 4.f; } } }, { 0., 0., 0. }));
    SparseTileField still = box(0.f, 0.f);
    flat.applyCpu(still, substep());
    EXPECT_EQ(0., worstAgainst(before, still, 2, 14, [](int, int, int, int, double v) { return v; }));
}

TEST(PyroForces, AStencilLimitsEachForceToItsOpenFaces)
{
    // An open background lets the wind set the velocity background with and without the stencil,
    // so the faces sampling it agree.
    const SparseTileField before = stencilled(1.f);
    const auto atIndex = [&before](int a, int i, int j, int k) { return openAtIndex(before, a, i, j, k); };
    const auto atWorld = [&before](int a, int i, int j, int k) { return openAtWorld(before, a, i, j, k); };
    {
        PyroBuoyancySettings s = everyBuoyancy();
        SparseTileField plain = before;
        pyroApplyBuoyancy(plain, kStep, s);
        s.stencil = maskStencil();
        SparseTileField field = before;
        pyroApplyBuoyancy(field, kStep, s);
        expectOnlyOpenFacesChange(before, plain, field, atIndex, "buoyancy");
    }
    PyroWindSettings oblique = wind(0.8, { 1., 0.5, -0.7 });
    oblique.turnSpeed = 3.;
    oblique.joinSpeed = 0.4;
    for (const PyroWindSettings& w : { wind(0.8, { 1., 0., 1. }), oblique }) {
        PyroWindSettings s = w;
        SparseTileField plain = before;
        pyroApplyWind(plain, kStep, s);
        s.stencil = maskStencil();
        SparseTileField field = before;
        pyroApplyWind(field, kStep, s);
        expectOnlyOpenFacesChange(before, plain, field, atWorld, "wind");
    }
    for (const bool treatAsWind : { false, true }) {
        PyroFieldForceSettings s;
        s.volumes = { "push" };
        s.treatAsWind = treatAsWind;
        const PyroSideInputTilesConstPtr volumes = sideTiles("push", { 0., 0., 0. }, constant, false);
        SparseTileField plain = before;
        pyroApplyFieldForce(plain, kStep, s, volumes->field());
        s.stencil = maskStencil();
        SparseTileField field = before;
        pyroApplyFieldForce(field, kStep, s, volumes->field());
        expectOnlyOpenFacesChange(before, plain, field, atWorld, treatAsWind ? "field force as wind" : "field force");
    }
}

TEST(PyroForces, TheWindBackgroundFollowsTheStencilBackground)
{
    PyroWindSettings s = wind(2., { 1., 0., 0. });
    s.stencil = maskStencil();
    SparseTileField closed = stencilled(0.f);
    closed.setVelocityBackground({ 0.25f, 0.f, 0.f });
    EXPECT_FLOAT_EQ(0.25f, pyroWindBackground(closed, s)[0]);
    pyroApplyWind(closed, kStep, s);
    EXPECT_FLOAT_EQ(0.25f, closed.velocityBackground()[0]);

    SparseTileField open = stencilled(1.f);
    open.setVelocityBackground({ 0.25f, 0.f, 0.f });
    EXPECT_FLOAT_EQ(2.f, pyroWindBackground(open, s)[0]);
    pyroApplyWind(open, kStep, s);
    EXPECT_FLOAT_EQ(2.f, open.velocityBackground()[0]);

    const PyroWindStep step(s);
    SparseTileField prepared = stencilled(0.f);
    prepared.setVelocityBackground({ 0.25f, 0.f, 0.f });
    step.prepareGpu(prepared, substep());
    EXPECT_FLOAT_EQ(0.25f, prepared.velocityBackground()[0]);
}

TEST(PyroForces, AMissingOrVectorStencilRunsEverywhereWithANote)
{
    const SparseTileField before = stencilled(0.f);
    PyroBuoyancySettings s = everyBuoyancy();
    SparseTileField plain = before;
    pyroApplyBuoyancy(plain, kStep, s);
    s.stencil.field = "nowhere";
    const PyroBuoyancyStep step(s);
    EXPECT_NE(std::string::npos, step.note(before).find("nowhere")) << step.note(before);
    SparseTileField field = before;
    step.applyCpu(field, substep());
    EXPECT_TRUE(sameVelocity(plain, field));

    PyroWindSettings w = wind(0.8, { 1., 0., 1. });
    w.stencil.field = "dir";
    SparseTileField withVector = before;
    (void)withVector.addVectorField("dir", { 1.f, 1.f, 1.f });
    const PyroWindStep windStep(w);
    EXPECT_NE(std::string::npos, windStep.note(withVector).find("vector")) << windStep.note(withVector);
    SparseTileField windPlain = withVector;
    PyroWindSettings unstencilled = w;
    unstencilled.stencil.field.clear();
    pyroApplyWind(windPlain, kStep, unstencilled);
    windStep.applyCpu(withVector, substep());
    EXPECT_TRUE(sameVelocity(windPlain, withVector));
    PyroFieldForceSettings f;
    f.stencil.field = "nowhere";
    const PyroFieldForceStep forceStep(f, sideTiles("push", { 0., 0., 0. }, constant, false));
    EXPECT_NE(std::string::npos, forceStep.note(before).find("nowhere")) << forceStep.note(before);
}

#ifdef NATRON_HAVE_GPU
namespace {

// Recording the wind step needs the host field to have its @p background already.
double
gpuDifference(GpuParityRuntime& rt,
              const PyroMicrosolverStep& step,
              const SparseTileVec3f& background,
              const SparseTileField& start = varied())
{
    SparseTileField cpu = start;
    SparseTileField gpu = start;
    const PyroSubstep sub = substep();
    step.applyCpu(cpu, sub);

    gpu.setVelocityBackground(background);
    gpu::GpuRuntime& vk = rt.runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    EXPECT_TRUE(bool(uploaded)) << uploaded.message;
    if (!uploaded) {
        return 1e30;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus s = vk.newRecordContext(context);
    EXPECT_TRUE(bool(s)) << s.message;
    if (s) {
        PyroMicrosolverGpu recorder(vk, context, std::function<bool()>());
        s = step.recordGpu(recorder, gpu, device, sub);
        EXPECT_TRUE(bool(s)) << s.message;
    }
    if (s) {
        s = context->submitAndWait();
        EXPECT_TRUE(bool(s)) << s.message;
    }
    if (s) {
        s = device.download(vk, gpu);
        EXPECT_TRUE(bool(s)) << s.message;
    }
    device.release();
    if (!s) {
        return 1e30;
    }

    return worstVelocityDifference(cpu, gpu);
}

} // namespace
#endif // NATRON_HAVE_GPU

TEST(PyroForces, TheBuoyancyStepRunsTheSameOnTheGpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const PyroBuoyancyStep step(everyBuoyancy());
    std::string why;
    EXPECT_TRUE(step.gpuRuns(&why)) << why;
    EXPECT_LT(gpuDifference(*rt, step, { 0.f, 0.f, 0.f }), 1e-4);
#endif
}

TEST(PyroForces, TheWindStepRunsTheSameOnTheGpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const PyroWindStep step(wind(0.8, { 1., 0., 1. }));
    std::string why;
    EXPECT_TRUE(step.gpuRuns(&why)) << why;
    EXPECT_LT(gpuDifference(*rt, step, step.velocityBackground(varied())), 1e-4);

    PyroWindSettings unequal = wind(0.8, { 1., 0.5, -0.7 });
    unequal.turnSpeed = 3.;
    unequal.joinSpeed = 0.4;
    PyroWindSettings controlled = unequal;
    controlled.control.use = true;
    controlled.control.remap.range = { 0.2, 0.9 };
    controlled.control.remap.remap = true;
    controlled.control.remap.ramp = squareRamp();
    PyroWindSettings bounded = wind(1.2, { 0., 0., 1. });
    bounded.joinSpeed = 2.;
    bounded.bound.use = true;
    bounded.bound.axis = 0;
    bounded.bound.remap.range = { 0.4, 1.9 };
    bounded.bound.remap.ramp = squareRamp();
    PyroWindSettings both = controlled;
    both.bound = bounded.bound;
    both.bound.axis = 2;
    struct Case {
        const char* name;
        PyroWindSettings settings;
    };
    for (const Case& c : { Case { "unequal oblique", unequal }, Case { "ramped control", controlled }, Case { "ramped bound", bounded },
                           Case { "control and bound", both } }) {
        const PyroWindStep windStep(c.settings);
        EXPECT_TRUE(windStep.gpuRuns(&why)) << why;
        EXPECT_LT(gpuDifference(*rt, windStep, windStep.velocityBackground(varied())), 1e-4) << c.name;
    }
#endif
}

TEST(PyroForces, TheFieldForceStepRunsTheSameOnTheGpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    // Half a voxel off the simulation's lattice, so the GPU samples between the side voxels too.
    const SparseTileVec3d offset = { 0.5 * kVoxel, 0.25 * kVoxel, 0. };
    for (const bool asScalars : { false, true }) {
        for (const PyroFieldForceMode mode : { PyroFieldForceMode::eAbsolute, PyroFieldForceMode::eScaled }) {
            PyroFieldForceSettings s;
            s.mode = mode;
            s.scale = 0.75;
            const PyroFieldForceStep step(s, sideTiles("push", offset, wavy, asScalars));
            std::string why;
            EXPECT_TRUE(step.gpuRuns(&why)) << why;
            EXPECT_LT(gpuDifference(*rt, step, { 0.f, 0.f, 0.f }), 1e-4)
                << "scalars " << asScalars << " scaled " << (mode == PyroFieldForceMode::eScaled);
        }
    }
    const PyroSideInputTilesConstPtr gradient = sideScalars({ { "height", [](int i, int j, int k) { return (float)std::sin(0.3 * i + 0.2 * j - 0.15 * k); } } }, offset);
    for (const bool treatAsWind : { false, true }) {
        for (const bool scalar : { false, true }) {
            for (const PyroFieldForceMode mode : { PyroFieldForceMode::eAbsolute, PyroFieldForceMode::eScaled }) {
                PyroFieldForceSettings s;
                s.mode = mode;
                s.scale = 0.75;
                s.treatAsWind = treatAsWind;
                s.joinSpeed = 2.;
                s.volumes = { scalar ? "height" : "push" };
                const PyroFieldForceStep step(s, scalar ? gradient : sideTiles("push", offset, wavy, false));
                std::string why;
                EXPECT_TRUE(step.gpuRuns(&why)) << why;
                EXPECT_LT(gpuDifference(*rt, step, { 0.f, 0.f, 0.f }), 1e-4) << "treat as wind " << treatAsWind << " scalar " << scalar << " scaled "
                                                                             << (mode == PyroFieldForceMode::eScaled);
            }
        }
    }
#endif
}

TEST(PyroForces, StencilledForcesRunTheSameOnTheGpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    for (const float background : { 0.f, 1.f }) {
        const SparseTileField start = stencilled(background);
        PyroBuoyancySettings buoyancy = everyBuoyancy();
        buoyancy.stencil = maskStencil();
        EXPECT_LT(gpuDifference(*rt, PyroBuoyancyStep(buoyancy), start.velocityBackground(), start), 1e-4) << "buoyancy " << background;

        PyroWindSettings oblique = wind(0.8, { 1., 0.5, -0.7 });
        oblique.turnSpeed = 3.;
        oblique.joinSpeed = 0.4;
        for (PyroWindSettings w : { wind(0.8, { 1., 0., 1. }), oblique }) {
            w.stencil = maskStencil();
            const PyroWindStep step(w);
            EXPECT_LT(gpuDifference(*rt, step, step.velocityBackground(start), start), 1e-4) << "wind " << background;
        }

        const SparseTileVec3d offset = { 0.5 * kVoxel, 0.25 * kVoxel, 0. };
        for (const bool treatAsWind : { false, true }) {
            PyroFieldForceSettings f;
            f.mode = PyroFieldForceMode::eScaled;
            f.scale = 0.75;
            f.treatAsWind = treatAsWind;
            f.joinSpeed = 2.;
            f.stencil = maskStencil();
            const PyroFieldForceStep step(f, sideTiles("push", offset, wavy, false));
            EXPECT_LT(gpuDifference(*rt, step, start.velocityBackground(), start), 1e-4) << "field force " << treatAsWind << " " << background;
        }
    }
#endif
}
