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
#include <memory>
#include <vector>

#include <gtest/gtest.h>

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
        s.turbulence.control.remap.ramp.resize(kPyroControlRampSamples);
        for (int i = 0; i < kPyroControlRampSamples; ++i) {
            const double x = (double)i / (double)(kPyroControlRampSamples - 1);
            s.turbulence.control.remap.ramp[static_cast<std::size_t>(i)] = (float)(x * x);
        }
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

    const auto make = []() {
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
    };
    SparseTileField cpu = make();
    SparseTileField gpu = make();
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
