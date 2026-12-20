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
#include <cstddef>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroNoise.h"
#include "Engine/Geo/Pyro/PyroShape.h"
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
constexpr double kTime = 1.25;
constexpr int kExtent = 24;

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

// Density and temperature 0 below voxel column kExtent / 2 along x and 1 from it on.
SparseTileField
splitField(std::vector<SparseTileCoord> coords)
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(std::move(coords));
    const int density = field.scalarFieldIndex(kPyroDensityField);
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                const float v = (i < kExtent / 2) ? 0.f : 1.f;
                (void)field.setScalarValue(density, i, j, k, v);
                (void)field.setScalarValue(temperature, i, j, k, v);
            }
        }
    }

    return field;
}

// Temperature @p low + @p slope * i, rising along x; density 0.
SparseTileField
rampField(std::vector<SparseTileCoord> coords,
          float low,
          float slope)
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(std::move(coords));
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                (void)field.setScalarValue(temperature, i, j, k, low + slope * (float)i);
            }
        }
    }

    return field;
}

void
fillVelocity(SparseTileField& field)
{
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                for (int a = 0; a < 3; ++a) {
                    (void)field.setVelocityValue(a, i, j, k, (float)(0.5 + 0.3 * std::sin(0.4 * (i + a) + 0.3 * j - 0.2 * k)));
                }
            }
        }
    }
}

void
fillUniformVelocity(SparseTileField& field,
                    float vx)
{
    for (int i = 0; i <= kExtent; ++i) {
        for (int j = 0; j <= kExtent; ++j) {
            for (int k = 0; k <= kExtent; ++k) {
                (void)field.setVelocityValue(0, i, j, k, vx);
            }
        }
    }
}

void
fillUniformAxis(SparseTileField& field,
                int axis,
                float value)
{
    for (int i = 0; i <= kExtent; ++i) {
        for (int j = 0; j <= kExtent; ++j) {
            for (int k = 0; k <= kExtent; ++k) {
                (void)field.setVelocityValue(axis, i, j, k, value);
            }
        }
    }
}

// Faces at least two voxels from the active tiles' boundary, where the threshold gradient and the
// velocity samples read no background.
bool
interior(int i,
         int j,
         int k)
{
    const auto in = [](int c) { return (c >= 2) && (c < kExtent - 2); };

    return in(i) && in(j) && in(k);
}

PyroShapeSettings
shredding()
{
    PyroShapeSettings s;
    s.shredding.amount = 4.;
    s.shredding.noise.scale = 0.5f;
    s.shredding.thresholdRange = { 0.3, 0.8 };

    return s;
}

// A power of two, so a field whose origin moves by whole voxels gives the faces the same float
// world positions as one whose origin does not.
constexpr double kDyadicVoxel = 0.125;

// Temperature 0.05 * i and the velocity of fillVelocity() at voxel i, j, k stored at index
// (i, j, k) + @p shift, with the origin moved back by @p shift voxels so every voxel keeps its world
// position.
SparseTileField
shiftedShreddingField(std::vector<SparseTileCoord> coords,
                      int shift)
{
    const double origin = -shift * kDyadicVoxel;
    SparseTileField field(kDyadicVoxel, { origin, origin, origin }, 1.);
    const int temperature = field.addScalarField(kPyroTemperatureField, 0.f);
    field.setActiveTiles(std::move(coords));
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                (void)field.setScalarValue(temperature, i + shift, j + shift, k + shift, 0.05f * (float)i);
                for (int a = 0; a < 3; ++a) {
                    (void)field.setVelocityValue(a, i + shift, j + shift, k + shift, (float)(0.5 + 0.3 * std::sin(0.4 * (i + a) + 0.3 * j - 0.2 * k)));
                }
            }
        }
    }

    return field;
}

// The squared vorticity magnitude, summed over cells with i in [iLow, iHigh), from the face values.
double
vorticity(const SparseTileField& field,
          int iLow,
          int iHigh)
{
    double sum = 0.;
    for (int i = iLow; i < iHigh; ++i) {
        for (int j = 1; j < kExtent - 1; ++j) {
            for (int k = 1; k < kExtent - 1; ++k) {
                const double u = field.velocityValue(0, i, j, k);
                const double v = field.velocityValue(1, i, j, k);
                const double w = field.velocityValue(2, i, j, k);
                const double wx = (field.velocityValue(2, i, j + 1, k) - w) - (field.velocityValue(1, i, j, k + 1) - v);
                const double wy = (field.velocityValue(0, i, j, k + 1) - u) - (field.velocityValue(2, i + 1, j, k) - w);
                const double wz = (field.velocityValue(1, i + 1, j, k) - v) - (field.velocityValue(0, i, j + 1, k) - u);
                sum += wx * wx + wy * wy + wz * wz;
            }
        }
    }

    return sum;
}

} // namespace

TEST(PyroShape, AllForcesAtZeroLeaveTheVelocityIdentical)
{
    SparseTileField field = splitField(tileBox(3));
    fillVelocity(field);
    const SparseTileField before = field;

    PyroShapeSettings s;
    s.disturbance.noise.mode = kPyroNoiseBlockBased;
    s.disturbance.noise.blockSize = 0.3f;
    s.disturbance.control.use = true;
    s.turbulence.useAsRange = true;
    s.shredding.control.use = true;
    s.shredding.control.remap.range = { 0.2, 0.8 };
    EXPECT_FALSE(pyroShapeActive(s));
    pyroApplyShape(field, kStep, kTime, s);

    ASSERT_EQ(before.velocityTileCount(), field.velocityTileCount());
    const std::size_t bytes = field.velocityTileCount() * kSparseTileVoxels * sizeof(float);
    for (int a = 0; a < 3; ++a) {
        EXPECT_EQ(0, std::memcmp(before.velocityData(a), field.velocityData(a), bytes)) << "axis " << a;
    }
}

TEST(PyroShape, AThresholdRangeExcludesCellsOutsideIt)
{
    SparseTileField field = splitField(tileBox(3));
    PyroShapeSettings s;
    s.disturbance.amount = 5.;
    s.disturbance.noise.scale = 0.4f;
    s.disturbance.thresholdField = kPyroDensityField;
    s.disturbance.thresholdRange = { 0.5, 0.6 };
    ASSERT_TRUE(pyroShapeActive(s));
    pyroApplyShape(field, kStep, kTime, s);

    int outsideMoved = 0;
    int insideMoved = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                for (int a = 0; a < 3; ++a) {
                    const float v = field.velocityValue(a, i, j, k);
                    if (i < kExtent / 2 - 2) {
                        outsideMoved += (v != 0.f) ? 1 : 0;
                    } else if (i >= kExtent / 2 + 2) {
                        insideMoved += (v != 0.f) ? 1 : 0;
                    }
                }
            }
        }
    }
    EXPECT_EQ(0, outsideMoved);
    EXPECT_GT(insideMoved, 0);
}

TEST(PyroShape, TurbulenceRaisesVorticityOnlyInTheInfluenceRange)
{
    SparseTileField field = splitField(tileBox(3));
    fillUniformVelocity(field, 0.3f);
    const int outsideLow = 1;
    const int outsideHigh = kExtent / 2 - 2;
    const int insideLow = kExtent / 2 + 2;
    const int insideHigh = kExtent - 2;
    EXPECT_EQ(0., vorticity(field, outsideLow, outsideHigh));
    EXPECT_EQ(0., vorticity(field, insideLow, insideHigh));

    PyroShapeSettings s;
    s.turbulence.amount = 10.;
    s.turbulence.noise.scale = 0.5f;
    s.turbulence.thresholdField = kPyroDensityField;
    s.turbulence.influenceRange = { 0.5, 1. };
    s.turbulence.useAsRange = true;
    pyroApplyShape(field, kStep, kTime, s);

    EXPECT_EQ(0., vorticity(field, outsideLow, outsideHigh));
    EXPECT_GT(vorticity(field, insideLow, insideHigh), 1e-6);
}

TEST(PyroShape, ShreddingIsTheSameForTwoTileLayouts)
{
    PyroShapeSettings s = shredding();
    s.shredding.amount = 40.;

    // b holds a's voxels half a tile further along every axis, so the tile edges of a and b fall
    // between different voxels of the compared region.
    const int shift = kSparseTileDim / 2;
    SparseTileField a = shiftedShreddingField(tileBox(3), 0);
    SparseTileField b = shiftedShreddingField(tileBox(4), shift);
    const SparseTileField before = a;
    pyroApplyShape(a, kStep, kTime, s);
    pyroApplyShape(b, kStep, kTime, s);

    int mismatched = 0;
    int changed = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                for (int axis = 0; axis < 3; ++axis) {
                    const float x = a.velocityValue(axis, i, j, k);
                    mismatched += (x != b.velocityValue(axis, i + shift, j + shift, k + shift)) ? 1 : 0;
                    changed += (x != before.velocityValue(axis, i, j, k)) ? 1 : 0;
                }
            }
        }
    }
    EXPECT_EQ(0, mismatched);
    EXPECT_GT(changed, 0);
}

TEST(PyroShape, ShreddingLeavesAUniformThresholdFieldAlone)
{
    SparseTileField field = rampField(tileBox(3), 0.5f, 0.f);
    fillVelocity(field);
    const SparseTileField before = field;
    pyroApplyShape(field, kStep, kTime, shredding());

    int changed = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                for (int a = 0; a < 3; ++a) {
                    changed += (field.velocityValue(a, i, j, k) != before.velocityValue(a, i, j, k)) ? 1 : 0;
                }
            }
        }
    }
    EXPECT_EQ(0, changed);
}

TEST(PyroShape, ShreddingWithoutItsThresholdFieldLeavesTheVelocityIdentical)
{
    SparseTileField field = rampField(tileBox(3), 0.f, 0.05f);
    fillVelocity(field);
    const SparseTileField before = field;
    PyroShapeSettings s = shredding();
    s.shredding.thresholdField = "missing";
    ASSERT_TRUE(pyroShapeActive(s));
    pyroApplyShape(field, kStep, kTime, s);

    const std::size_t bytes = field.velocityTileCount() * kSparseTileVoxels * sizeof(float);
    for (int a = 0; a < 3; ++a) {
        EXPECT_EQ(0, std::memcmp(before.velocityData(a), field.velocityData(a), bytes)) << "axis " << a;
    }
}

TEST(PyroShape, ShreddingStretchesBelowTheRangeAndSquashesAboveIt)
{
    // Temperature 0.05 * i against the range [0.3, 0.8]: x faces of voxels up to 6 sit below it,
    // those from 18 on above it.
    SparseTileField field = rampField(tileBox(3), 0.f, 0.05f);
    const float speed = 0.3f;
    fillUniformAxis(field, 0, speed);
    pyroApplyShape(field, kStep, kTime, shredding());

    int stretched = 0;
    int squashed = 0;
    int wrong = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                const float u = std::abs(field.velocityValue(0, i, j, k));
                if (i <= 6) {
                    stretched += (u > speed) ? 1 : 0;
                    wrong += (u > speed) ? 0 : 1;
                } else if (i >= 18) {
                    squashed += (u < speed) ? 1 : 0;
                    wrong += (u < speed) ? 0 : 1;
                }
                wrong += (field.velocityValue(1, i, j, k) != 0.f) ? 1 : 0;
                wrong += (field.velocityValue(2, i, j, k) != 0.f) ? 1 : 0;
            }
        }
    }
    EXPECT_EQ(0, wrong);
    EXPECT_GT(stretched, 0);
    EXPECT_GT(squashed, 0);
}

TEST(PyroShape, ShreddingLeavesVelocityAcrossTheGradientAlone)
{
    SparseTileField field = rampField(tileBox(3), 0.f, 0.05f);
    fillUniformAxis(field, 1, 0.3f);
    const SparseTileField before = field;
    pyroApplyShape(field, kStep, kTime, shredding());

    int changed = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                for (int a = 0; a < 3; ++a) {
                    changed += (field.velocityValue(a, i, j, k) != before.velocityValue(a, i, j, k)) ? 1 : 0;
                }
            }
        }
    }
    EXPECT_EQ(0, changed);
}

TEST(PyroShape, ABlockSizeBelowOneVoxelIsReportedAsClamped)
{
    PyroShapeSettings s;
    s.shredding.amount = 1.;
    s.shredding.noise.mode = kPyroNoiseBlockBased;
    s.shredding.noise.blockSize = 0.5f;
    EXPECT_FALSE(pyroShapeBlockSizeClamped(s, kVoxel));
    s.shredding.noise.blockSize = 0.01f;
    EXPECT_TRUE(pyroShapeBlockSizeClamped(s, kVoxel));
    s.shredding.amount = 0.;
    EXPECT_FALSE(pyroShapeBlockSizeClamped(s, kVoxel));
}

namespace {

// Temperature and density varying smoothly over every axis, and a small velocity.
SparseTileField
noisyField()
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(tileBox(3));
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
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

bool
sameVelocity(const SparseTileField& a,
             const SparseTileField& b)
{
    if (a.velocityTileCount() != b.velocityTileCount()) {
        return false;
    }
    const std::size_t bytes = a.velocityTileCount() * kSparseTileVoxels * sizeof(float);
    for (int axis = 0; axis < 3; ++axis) {
        if (std::memcmp(a.velocityData(axis), b.velocityData(axis), bytes) != 0) {
            return false;
        }
    }

    return true;
}

bool
sameScalar(const SparseTileField& a,
           const SparseTileField& b,
           const std::string& name)
{
    const int x = a.scalarFieldIndex(name);
    const int y = b.scalarFieldIndex(name);
    if ((x < 0) || (y < 0) || (a.tileCount() != b.tileCount())) {
        return false;
    }

    return std::memcmp(a.scalarData(x), b.scalarData(y), a.tileCount() * kSparseTileVoxels * sizeof(float)) == 0;
}

constexpr double kSecondsPerFrame = 1. / 24.;
const char* const kGuide = "shape_guide";

PyroSubstep
oneSubstep()
{
    PyroSubstep sub;
    sub.frame = 31;
    sub.fraction = 0.5;
    sub.index = 0;
    sub.dt = kStep;

    return sub;
}

enum PyroShapeStepCase {
    ePyroShapeStepDisturbanceContinuous = 0,
    ePyroShapeStepDisturbanceBlockBased,
    ePyroShapeStepTurbulenceRange,
    ePyroShapeStepTurbulenceAbove,
    ePyroShapeStepShreddingContinuous,
    ePyroShapeStepShreddingBlockBased,
    ePyroShapeStepCaseCount
};

struct StepCase {
    PyroShapeForceKind force = PyroShapeForceKind::eDisturbance;
    // Only force's amount is non-zero, so pyroApplyShape() with these runs that force alone.
    PyroShapeSettings settings;
};

StepCase
stepCase(int which)
{
    StepCase c;
    PyroShapeSettings& s = c.settings;
    switch (which) {
    case ePyroShapeStepDisturbanceContinuous:
    case ePyroShapeStepDisturbanceBlockBased:
        c.force = PyroShapeForceKind::eDisturbance;
        s.disturbance.amount = 2.;
        s.disturbance.noise.mode = (which == ePyroShapeStepDisturbanceContinuous) ? kPyroNoiseContinuous : kPyroNoiseBlockBased;
        s.disturbance.noise.seed = 7;
        s.disturbance.noise.scale = 0.6f;
        s.disturbance.noise.blockSize = 0.35f;
        s.disturbance.noise.octaves = 3;
        s.disturbance.thresholdRange = { 0.2, 0.7 };
        s.disturbance.control.use = (which == ePyroShapeStepDisturbanceBlockBased);
        s.disturbance.control.field = kPyroTemperatureField;
        s.disturbance.control.remap.range = { 0.1, 0.9 };
        break;
    case ePyroShapeStepTurbulenceRange:
    case ePyroShapeStepTurbulenceAbove:
        c.force = PyroShapeForceKind::eTurbulence;
        s.turbulence.amount = 3.;
        s.turbulence.noise.scale = 0.8f;
        s.turbulence.noise.octaves = 2;
        s.turbulence.useAsRange = (which == ePyroShapeStepTurbulenceRange);
        s.turbulence.influenceRange = { 0.3, 0.9 };
        s.turbulence.control.use = (which == ePyroShapeStepTurbulenceRange);
        s.turbulence.control.field = kPyroTemperatureField;
        s.turbulence.control.remap.range = { 0.1, 0.9 };
        s.turbulence.control.remap.remap = true;
        s.turbulence.control.remap.ramp = squareRamp();
        break;
    default:
        c.force = PyroShapeForceKind::eShredding;
        s.shredding.amount = 4.;
        s.shredding.noise.mode = (which == ePyroShapeStepShreddingBlockBased) ? kPyroNoiseBlockBased : kPyroNoiseContinuous;
        s.shredding.noise.scale = 0.5f;
        s.shredding.noise.blockSize = 0.45f;
        s.shredding.noise.pulseLength = 0.5f;
        s.shredding.thresholdRange = { 0.3, 0.7 };
        s.shredding.control.use = true;
        s.shredding.control.field = kPyroDensityField;
        s.shredding.control.remap.range = { 0.1, 0.9 };
        break;
    }

    return c;
}

std::shared_ptr<const PyroShapeStep>
makeStep(PyroShapeForceKind force,
         const PyroShapeSettings& s,
         const std::string& guide)
{
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        return std::make_shared<const PyroDisturbanceStep>(s.disturbance, kSecondsPerFrame, guide);
    case PyroShapeForceKind::eTurbulence:
        return std::make_shared<const PyroTurbulenceStep>(s.turbulence, kSecondsPerFrame, guide);
    case PyroShapeForceKind::eShredding:
        break;
    }

    return std::make_shared<const PyroShreddingStep>(s.shredding, kSecondsPerFrame, guide);
}

std::uint32_t&
seedOf(PyroShapeForceKind force,
       PyroShapeSettings& s)
{
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        return s.disturbance.noise.seed;
    case PyroShapeForceKind::eTurbulence:
        return s.turbulence.noise.seed;
    case PyroShapeForceKind::eShredding:
        break;
    }

    return s.shredding.noise.seed;
}

// Density 0.04 * i and a second field, heat, 1 - 0.03 * i: both vary along x only. Velocity 0.
SparseTileField
xRampField()
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    const int heat = field.addScalarField("heat", 0.f);
    field.setActiveTiles(tileBox(3));
    const int density = field.scalarFieldIndex(kPyroDensityField);
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                (void)field.setScalarValue(density, i, j, k, 0.04f * (float)i);
                (void)field.setScalarValue(heat, i, j, k, 1.f - 0.03f * (float)i);
            }
        }
    }

    return field;
}

// On the y faces of interior voxels, which sample the x-only fields at a voxel centre along x,
// whether the masked step's change is the guide times the unmasked step's change. Counts the faces
// where the guide is strictly between 0 and 1 in @p partial.
void
expectGuideScalesTheForce(PyroShapeForceKind force,
                          const PyroShapeSettings& masked,
                          const PyroShapeSettings& unmasked,
                          int* partial)
{
    SparseTileField a = xRampField();
    SparseTileField b = xRampField();
    const PyroSubstep sub = oneSubstep();
    makeStep(force, masked, kGuide)->applyCpu(a, sub);
    makeStep(force, unmasked, std::string())->applyCpu(b, sub);
    const int guide = a.scalarFieldIndex(kGuide);
    ASSERT_GE(guide, 0);

    int wrong = 0;
    int moved = 0;
    *partial = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                const double g = a.scalarValue(guide, i, j, k);
                const double m = a.velocityValue(1, i, j, k);
                const double u = b.velocityValue(1, i, j, k);
                const double expected = g * u;
                wrong += (std::abs(m - expected) <= 1e-6 + 1e-5 * std::abs(u)) ? 0 : 1;
                moved += (u != 0.) ? 1 : 0;
                *partial += ((g > 0.) && (g < 1.)) ? 1 : 0;
            }
        }
    }
    EXPECT_EQ(0, wrong);
    EXPECT_GT(moved, 0);
}

} // namespace

TEST(PyroShapeStep, TheGuideOfDisturbanceIsTheMaskItApplied)
{
    PyroShapeSettings masked;
    masked.disturbance.amount = 5.;
    masked.disturbance.noise.scale = 0.4f;
    masked.disturbance.thresholdField = kPyroDensityField;
    masked.disturbance.thresholdRange = { 0.2, 0.7 };
    masked.disturbance.control.use = true;
    masked.disturbance.control.field = "heat";
    masked.disturbance.control.remap.range = { 0.2, 1. };
    PyroShapeSettings unmasked = masked;
    unmasked.disturbance.thresholdField = "missing";
    unmasked.disturbance.control.use = false;

    int partial = 0;
    expectGuideScalesTheForce(PyroShapeForceKind::eDisturbance, masked, unmasked, &partial);
    EXPECT_GT(partial, 0);
}

TEST(PyroShapeStep, TheGuideOfTurbulenceIsTheMaskItApplied)
{
    PyroShapeSettings masked;
    masked.turbulence.amount = 10.;
    masked.turbulence.noise.scale = 0.5f;
    masked.turbulence.thresholdField = kPyroDensityField;
    masked.turbulence.influenceRange = { 0.2, 0.7 };
    masked.turbulence.useAsRange = true;
    masked.turbulence.control.use = true;
    masked.turbulence.control.field = "heat";
    masked.turbulence.control.remap.range = { 0.2, 1. };
    PyroShapeSettings unmasked = masked;
    unmasked.turbulence.thresholdField = "missing";
    unmasked.turbulence.control.use = false;

    int partial = 0;
    expectGuideScalesTheForce(PyroShapeForceKind::eTurbulence, masked, unmasked, &partial);
    EXPECT_GT(partial, 0);
}

TEST(PyroShapeStep, TheGuideOfShreddingIsItsSignedMask)
{
    // Temperature 0.05 * i against the range [0.3, 0.8] and a control field at 0.5: the guide is
    // (1 - 2 * clamp((T - 0.3) / 0.5, 0, 1)) * 0.5, positive where it stretches, negative where it squashes.
    SparseTileField field = rampField(tileBox(3), 0.f, 0.05f);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                (void)field.setScalarValue(density, i, j, k, 0.5f);
            }
        }
    }
    const float speed = 0.3f;
    fillUniformAxis(field, 0, speed);
    PyroShapeSettings s = shredding();
    s.shredding.control.use = true;
    s.shredding.control.field = kPyroDensityField;
    makeStep(PyroShapeForceKind::eShredding, s, kGuide)->applyCpu(field, oneSubstep());
    const int guide = field.scalarFieldIndex(kGuide);
    ASSERT_GE(guide, 0);

    int wrong = 0;
    int stretched = 0;
    int squashed = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                const float t = std::clamp((0.05f * (float)i - 0.3f) * 2.f, 0.f, 1.f);
                const float expected = (1.f - 2.f * t) * 0.5f;
                const float g = field.scalarValue(guide, i, j, k);
                wrong += (std::abs(g - expected) <= 1e-6f) ? 0 : 1;
                // The x faces of voxels up to 6 sit below the range, those from 18 on above it.
                const float u = std::abs(field.velocityValue(0, i, j, k));
                if (i <= 6) {
                    wrong += (g > 0.f) ? 0 : 1;
                    stretched += (u > speed) ? 1 : 0;
                    wrong += (u > speed) ? 0 : 1;
                } else if (i >= 18) {
                    wrong += (g < 0.f) ? 0 : 1;
                    squashed += (u < speed) ? 1 : 0;
                    wrong += (u < speed) ? 0 : 1;
                }
            }
        }
    }
    EXPECT_EQ(0, wrong);
    EXPECT_GT(stretched, 0);
    EXPECT_GT(squashed, 0);
}

TEST(PyroShapeStep, AZeroAmountLeavesTheVelocityAloneAndTheGuideAtZero)
{
    SparseTileField field = noisyField();
    const SparseTileField before = field;
    PyroShapeSettings s = stepCase(ePyroShapeStepDisturbanceContinuous).settings;
    s.disturbance.amount = 0.;
    const std::shared_ptr<const PyroShapeStep> step = makeStep(PyroShapeForceKind::eDisturbance, s, kGuide);
    step->applyCpu(field, oneSubstep());

    EXPECT_TRUE(sameVelocity(before, field));
    const int guide = field.scalarFieldIndex(kGuide);
    ASSERT_GE(guide, 0);
    int nonZero = 0;
    for (std::size_t at = 0; at < field.tileCount() * kSparseTileVoxels; ++at) {
        nonZero += (field.scalarData(guide)[at] != 0.f) ? 1 : 0;
    }
    EXPECT_EQ(0, nonZero);
    EXPECT_TRUE(step->note(field).empty());
}

TEST(PyroShapeStep, TheGuideFieldIsResidentOnlyWhenNamed)
{
    const PyroShapeSettings s = stepCase(ePyroShapeStepTurbulenceRange).settings;
    const std::shared_ptr<const PyroShapeStep> without = makeStep(PyroShapeForceKind::eTurbulence, s, std::string());
    EXPECT_TRUE(without->residentFields().empty());
    EXPECT_TRUE(without->guideFields().empty());
    EXPECT_TRUE(without->writesVelocity());

    const std::shared_ptr<const PyroShapeStep> with = makeStep(PyroShapeForceKind::eTurbulence, s, kGuide);
    const std::vector<PyroResidentField> resident = with->residentFields();
    ASSERT_EQ(1u, resident.size());
    EXPECT_EQ(std::string(kGuide), resident[0].name);
    EXPECT_TRUE(resident[0].type == PyroResidentField::Type::eScalar);
    EXPECT_EQ(0.f, resident[0].defaultValue[0]);
    const std::vector<std::string> guides = with->guideFields();
    ASSERT_EQ(1u, guides.size());
    EXPECT_EQ(std::string(kGuide), guides[0]);

    SparseTileField field = noisyField();
    std::vector<PyroMicrosolverStepConstPtr> steps;
    steps.push_back(with);
    EXPECT_TRUE(pyroMicrosolverFieldsMissing(field, steps));
    pyroAddMicrosolverFields(field, steps);
    EXPECT_FALSE(pyroMicrosolverFieldsMissing(field, steps));
}

TEST(PyroShapeStep, AGuideNamingAFieldThePassReadsIsRefused)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepShreddingContinuous).settings;
    EXPECT_THROW(makeStep(PyroShapeForceKind::eShredding, s, kPyroTemperatureField), std::invalid_argument);
    EXPECT_THROW(makeStep(PyroShapeForceKind::eShredding, s, kPyroDensityField), std::invalid_argument);
    s.shredding.control.use = false;
    EXPECT_NO_THROW(makeStep(PyroShapeForceKind::eShredding, s, kPyroDensityField));
}

TEST(PyroShapeStep, AMissingThresholdFieldLeavesTheForceUngatedWithANote)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepDisturbanceContinuous).settings;
    s.disturbance.thresholdField = "missing";
    SparseTileField oracle = noisyField();
    SparseTileField field = noisyField();
    const PyroSubstep sub = oneSubstep();
    pyroApplyShape(oracle, sub.dt, pyroShapeNoiseTime(sub, kSecondsPerFrame), s);
    const std::shared_ptr<const PyroShapeStep> step = makeStep(PyroShapeForceKind::eDisturbance, s, std::string());
    step->applyCpu(field, sub);

    EXPECT_TRUE(sameVelocity(oracle, field));
    EXPECT_LT(field.scalarFieldIndex("missing"), 0);
    EXPECT_NE(std::string::npos, step->note(field).find("missing"));
}

TEST(PyroShapeStep, AMissingControlFieldIsNoted)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepTurbulenceRange).settings;
    s.turbulence.control.field = "nowhere";
    const SparseTileField field = noisyField();
    const std::shared_ptr<const PyroShapeStep> step = makeStep(PyroShapeForceKind::eTurbulence, s, std::string());
    EXPECT_NE(std::string::npos, step->note(field).find("nowhere"));
    const std::shared_ptr<const PyroShapeStep> present = makeStep(PyroShapeForceKind::eTurbulence, stepCase(ePyroShapeStepTurbulenceRange).settings, std::string());
    EXPECT_TRUE(present->note(field).empty());
}

TEST(PyroShapeStep, ShreddingWithoutItsThresholdFieldDoesNothingWithANote)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepShreddingContinuous).settings;
    s.shredding.thresholdField = "missing";
    SparseTileField field = noisyField();
    const SparseTileField before = field;
    const std::shared_ptr<const PyroShapeStep> step = makeStep(PyroShapeForceKind::eShredding, s, kGuide);
    step->applyCpu(field, oneSubstep());

    EXPECT_TRUE(sameVelocity(before, field));
    EXPECT_LT(field.scalarFieldIndex("missing"), 0);
    EXPECT_NE(std::string::npos, step->note(field).find("missing"));
    const int guide = field.scalarFieldIndex(kGuide);
    ASSERT_GE(guide, 0);
    int nonZero = 0;
    for (std::size_t at = 0; at < field.tileCount() * kSparseTileVoxels; ++at) {
        nonZero += (field.scalarData(guide)[at] != 0.f) ? 1 : 0;
    }
    EXPECT_EQ(0, nonZero);
}

TEST(PyroShapeStep, AClampedBlockSizeIsNoted)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepShreddingBlockBased).settings;
    s.shredding.noise.blockSize = 0.01f;
    const SparseTileField field = noisyField();
    EXPECT_FALSE(makeStep(PyroShapeForceKind::eShredding, s, std::string())->note(field).empty());
}

class PyroShapeStepTest
    : public ::testing::TestWithParam<int> {
};

TEST_P(PyroShapeStepTest, EachStepEqualsTheOracleWithOnlyItActive)
{
    const StepCase c = stepCase(GetParam());
    ASSERT_TRUE(pyroShapeActive(c.settings));
    const PyroSubstep sub = oneSubstep();
    SparseTileField oracle = noisyField();
    const SparseTileField before = oracle;
    pyroApplyShape(oracle, sub.dt, pyroShapeNoiseTime(sub, kSecondsPerFrame), c.settings);
    EXPECT_FALSE(sameVelocity(before, oracle));

    SparseTileField plain = noisyField();
    makeStep(c.force, c.settings, std::string())->applyCpu(plain, sub);
    EXPECT_TRUE(sameVelocity(oracle, plain));
    EXPECT_LT(plain.scalarFieldIndex(kGuide), 0);

    SparseTileField guided = noisyField();
    makeStep(c.force, c.settings, kGuide)->applyCpu(guided, sub);
    EXPECT_TRUE(sameVelocity(oracle, guided));
    EXPECT_GE(guided.scalarFieldIndex(kGuide), 0);
}

TEST_P(PyroShapeStepTest, ASeedMakesTheStepDeterministic)
{
    StepCase c = stepCase(GetParam());
    const PyroSubstep sub = oneSubstep();
    SparseTileField a = noisyField();
    SparseTileField b = noisyField();
    makeStep(c.force, c.settings, kGuide)->applyCpu(a, sub);
    makeStep(c.force, c.settings, kGuide)->applyCpu(b, sub);
    EXPECT_TRUE(sameVelocity(a, b));
    EXPECT_TRUE(sameScalar(a, b, kGuide));

    seedOf(c.force, c.settings) += 1u;
    SparseTileField reseeded = noisyField();
    makeStep(c.force, c.settings, kGuide)->applyCpu(reseeded, sub);
    EXPECT_FALSE(sameVelocity(a, reseeded));
}

TEST_P(PyroShapeStepTest, GpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const StepCase c = stepCase(GetParam());
    const std::shared_ptr<const PyroShapeStep> step = makeStep(c.force, c.settings, kGuide);
    std::vector<PyroMicrosolverStepConstPtr> steps;
    steps.push_back(step);
    const PyroSubstep sub = oneSubstep();

    SparseTileField cpu = noisyField();
    SparseTileField gpu = noisyField();
    pyroAddMicrosolverFields(cpu, steps);
    pyroAddMicrosolverFields(gpu, steps);
    const SparseTileField before = cpu;
    step->applyCpu(cpu, sub);

    std::string why;
    EXPECT_TRUE(step->gpuRuns(&why)) << why;
    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    {
        PyroMicrosolverGpu recorder(vk, context, std::function<bool()>());
        const gpu::GpuStatus recorded = step->recordGpu(recorder, gpu, device, sub);
        ASSERT_TRUE(bool(recorded)) << recorded.message;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;
    device.release();

    ASSERT_EQ(cpu.velocityTileCount(), gpu.velocityTileCount());
    const std::size_t faces = cpu.velocityTileCount() * kSparseTileVoxels;
    int changed = 0;
    for (int a = 0; a < 3; ++a) {
        const float* x = cpu.velocityData(a);
        const float* y = gpu.velocityData(a);
        double worst = 0.;
        for (std::size_t at = 0; at < faces; ++at) {
            const double scale = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1e-3 });
            worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / scale);
        }
        EXPECT_LT(worst, 1e-4) << "axis " << a;
        changed += std::memcmp(before.velocityData(a), x, faces * sizeof(float)) != 0 ? 1 : 0;
    }
    EXPECT_GT(changed, 0);

    const int cpuGuide = cpu.scalarFieldIndex(kGuide);
    const int gpuGuide = gpu.scalarFieldIndex(kGuide);
    ASSERT_GE(cpuGuide, 0);
    ASSERT_GE(gpuGuide, 0);
    ASSERT_EQ(cpu.tileCount(), gpu.tileCount());
    const std::size_t voxels = cpu.tileCount() * kSparseTileVoxels;
    double worstGuide = 0.;
    int masked = 0;
    for (std::size_t at = 0; at < voxels; ++at) {
        const float x = cpu.scalarData(cpuGuide)[at];
        worstGuide = std::max(worstGuide, std::abs((double)x - (double)gpu.scalarData(gpuGuide)[at]));
        masked += (x != 0.f) ? 1 : 0;
    }
    EXPECT_LT(worstGuide, 1e-5);
    EXPECT_GT(masked, 0);
#endif
}

INSTANTIATE_TEST_CASE_P(Steps, PyroShapeStepTest, ::testing::Range(0, (int)ePyroShapeStepCaseCount));

namespace {

enum PyroShapeParityCase {
    ePyroShapeParityDisturbanceContinuous = 0,
    ePyroShapeParityDisturbanceBlockBased,
    ePyroShapeParityTurbulence,
    ePyroShapeParityShreddingContinuous,
    ePyroShapeParityShreddingBlockBased,
    ePyroShapeParityAllForces,
    ePyroShapeParityCaseCount
};

#ifdef NATRON_HAVE_GPU
// Turbulence has no mode: it is always continuous.
PyroShapeSettings
parityCase(int which)
{
    const bool disturbance = (which == ePyroShapeParityDisturbanceContinuous) || (which == ePyroShapeParityDisturbanceBlockBased) || (which == ePyroShapeParityAllForces);
    const bool turbulence = (which == ePyroShapeParityTurbulence) || (which == ePyroShapeParityAllForces);
    const bool shredding = (which == ePyroShapeParityShreddingContinuous) || (which == ePyroShapeParityShreddingBlockBased) || (which == ePyroShapeParityAllForces);
    PyroShapeSettings s;
    if (disturbance) {
        s.disturbance.amount = 2.;
        s.disturbance.noise.mode = (which == ePyroShapeParityDisturbanceContinuous) ? kPyroNoiseContinuous : kPyroNoiseBlockBased;
        s.disturbance.noise.scale = 0.6f;
        s.disturbance.noise.blockSize = 0.35f;
        s.disturbance.noise.octaves = 3;
        s.disturbance.thresholdRange = { 0.2, 0.7 };
    }
    if (turbulence) {
        s.turbulence.amount = 3.;
        s.turbulence.noise.scale = 0.8f;
        s.turbulence.noise.octaves = 2;
        s.turbulence.useAsRange = true;
        s.turbulence.control.use = true;
        s.turbulence.control.field = kPyroDensityField;
        s.turbulence.control.remap.range = { 0.1, 0.9 };
        s.turbulence.control.remap.remap = true;
        s.turbulence.control.remap.ramp = squareRamp();
    }
    if (shredding) {
        s.shredding.amount = 4.;
        s.shredding.noise.mode = (which == ePyroShapeParityShreddingBlockBased) ? kPyroNoiseBlockBased : kPyroNoiseContinuous;
        s.shredding.noise.scale = 0.5f;
        s.shredding.noise.blockSize = 0.45f;
        s.shredding.noise.pulseLength = 0.5f;
        s.shredding.thresholdRange = { 0.3, 0.7 };
        s.shredding.control.use = true;
        s.shredding.control.field = kPyroDensityField;
        s.shredding.control.remap.range = { 0.1, 0.9 };
    }

    return s;
}
#endif

} // namespace

class PyroShapeGpuTest
    : public ::testing::TestWithParam<int> {
};

TEST_P(PyroShapeGpuTest, GpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const PyroShapeSettings s = parityCase(GetParam());
    ASSERT_TRUE(pyroShapeActive(s));

    SparseTileField cpu = noisyField();
    SparseTileField gpu = noisyField();
    const SparseTileField before = cpu;
    pyroApplyShape(cpu, kStep, kTime, s);

    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    const gpu::GpuStatus recorded = pyroApplyShapeGpu(*context, gpu, device, kStep, kTime, s);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;

    ASSERT_EQ(cpu.velocityTileCount(), gpu.velocityTileCount());
    const std::size_t faces = cpu.velocityTileCount() * kSparseTileVoxels;
    int changed = 0;
    for (int a = 0; a < 3; ++a) {
        const float* x = cpu.velocityData(a);
        const float* y = gpu.velocityData(a);
        double worst = 0.;
        for (std::size_t at = 0; at < faces; ++at) {
            const double scale = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1e-3 });
            worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / scale);
        }
        EXPECT_LT(worst, 1e-4) << "axis " << a;
        changed += std::memcmp(before.velocityData(a), x, faces * sizeof(float)) != 0 ? 1 : 0;
    }
    EXPECT_GT(changed, 0);
#endif
}

INSTANTIATE_TEST_CASE_P(Forces, PyroShapeGpuTest, ::testing::Range(0, (int)ePyroShapeParityCaseCount));
