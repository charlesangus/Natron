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
    s.shredding.temperatureThreshold = 0.6;
    s.shredding.thresholdWidth = 0.4;
    s.shredding.clipGradient = 10.;

    return s;
}

// rampField(coords, 0, kRampSlope) holds exact float temperatures, 2.5 per world unit along x, and
// the x faces of voxel kRampNeutral sit exactly at rampShredding()'s threshold. The x faces up to
// kRampBelow are at least half the threshold width below it, those from kRampAbove on above it.
constexpr float kRampSlope = 0.25f;
constexpr float kRampSpeed = 0.3f;
constexpr int kRampBelow = 10;
constexpr int kRampNeutral = 12;
constexpr int kRampAbove = 14;

PyroShapeSettings
rampShredding()
{
    PyroShapeSettings s;
    s.shredding.amount = 4.;
    s.shredding.temperatureThreshold = 2.875;
    s.shredding.thresholdWidth = 1.;
    s.shredding.clipGradient = 1.;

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
    pyroApplyDisturbance(field, kStep, kTime, s.disturbance);
    pyroApplyTurbulence(field, kStep, kTime, s.turbulence);
    pyroApplyShredding(field, kStep, kTime, s.shredding);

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
    pyroApplyDisturbance(field, kStep, kTime, s.disturbance);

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
    pyroApplyTurbulence(field, kStep, kTime, s.turbulence);

    EXPECT_EQ(0., vorticity(field, outsideLow, outsideHigh));
    EXPECT_GT(vorticity(field, insideLow, insideHigh), 1e-6);
}

namespace {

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
    ePyroShapeStepDisturbanceRotational,
    ePyroShapeStepTurbulenceRange,
    ePyroShapeStepTurbulenceAbove,
    ePyroShapeStepTurbulenceAttenuated,
    ePyroShapeStepShreddingLinear,
    ePyroShapeStepShreddingStep,
    ePyroShapeStepCaseCount
};

struct StepCase {
    PyroShapeForceKind force = PyroShapeForceKind::eDisturbance;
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
    case ePyroShapeStepDisturbanceRotational:
        c.force = PyroShapeForceKind::eDisturbance;
        s.disturbance.amount = 2.;
        s.disturbance.rotational = (which == ePyroShapeStepDisturbanceRotational);
        s.disturbance.noise.mode = (which == ePyroShapeStepDisturbanceBlockBased) ? kPyroNoiseBlockBased : kPyroNoiseContinuous;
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
    case ePyroShapeStepTurbulenceAttenuated:
        c.force = PyroShapeForceKind::eTurbulence;
        s.turbulence.amount = 3.;
        s.turbulence.noise.scale = 0.8f;
        s.turbulence.noise.octaves = 2;
        s.turbulence.noise.attenuation = (which == ePyroShapeStepTurbulenceAttenuated) ? 2.f : 1.f;
        s.turbulence.noise.roughness = (which == ePyroShapeStepTurbulenceAttenuated) ? 0.8f : 0.5f;
        s.turbulence.useAsRange = (which != ePyroShapeStepTurbulenceAbove);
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
        s.shredding.temperatureThreshold = 0.5;
        s.shredding.thresholdWidth = (which == ePyroShapeStepShreddingStep) ? 0. : 0.4;
        s.shredding.squash = 0.7;
        s.shredding.stretch = 1.6;
        s.shredding.clipGradient = 1.2;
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
        return std::make_shared<const PyroDisturbanceStep>(s.disturbance, pyroUniformFrameClock(kSecondsPerFrame), guide);
    case PyroShapeForceKind::eTurbulence:
        return std::make_shared<const PyroTurbulenceStep>(s.turbulence, pyroUniformFrameClock(kSecondsPerFrame), guide);
    case PyroShapeForceKind::eShredding:
        break;
    }

    return std::make_shared<const PyroShreddingStep>(s.shredding, pyroUniformFrameClock(kSecondsPerFrame), guide);
}

// A scalar reference for the three forces on fields whose velocity lattice matches the scalar one,
// written from the formulas in PyroShape.h.

double
referenceScalar(const SparseTileField& field,
                int index,
                int axis,
                std::array<int, 3> cell,
                int offsetAxis = 0,
                int offset = 0)
{
    cell[static_cast<std::size_t>(offsetAxis)] += offset;
    const double above = field.scalarValue(index, cell[0], cell[1], cell[2]);
    cell[static_cast<std::size_t>(axis)] -= 1;

    return 0.5 * (above + (double)field.scalarValue(index, cell[0], cell[1], cell[2]));
}

double
referenceRange(double value,
               const std::array<double, 2>& range)
{
    return std::clamp((value - range[0]) / (range[1] - range[0]), 0., 1.);
}

double
referenceControl(const SparseTileField& field,
                 const PyroControlSettings& control,
                 int axis,
                 const std::array<int, 3>& cell)
{
    const int index = control.use ? field.scalarFieldIndex(control.field) : -1;
    if (index < 0) {
        return 1.;
    }
    const double t = referenceRange(referenceScalar(field, index, axis, cell), control.remap.range);
    if (!control.remap.remap) {
        return t;
    }
    const std::vector<float>& ramp = control.remap.ramp;
    const double x = t * (double)(ramp.size() - 1);
    const std::size_t i0 = std::min((std::size_t)x, ramp.size() - 2);
    const double f = x - (double)i0;

    return (1. - f) * (double)ramp[i0] + f * (double)ramp[i0 + 1];
}

std::array<double, 3>
referenceBlocks(PyroNoiseSettings noise,
                const std::array<float, 3>& p,
                float time)
{
    // The seed distance between block layers.
    constexpr std::uint32_t stride = 0x632BE5ABu;
    std::array<double, 3> sum = { 0., 0., 0. };
    double total = 0.;
    double amplitude = 1.;
    const std::uint32_t seed = noise.seed;
    for (int octave = 0; octave < noise.octaves; ++octave) {
        if ((octave > 0) && ((double)noise.blockSize < kVoxel)) {
            break;
        }
        noise.seed = seed + (std::uint32_t)octave * stride;
        const PyroNoiseVec3 n = pyroNoiseBlock(noise, p[0], p[1], p[2], time);
        sum[0] += amplitude * n.x;
        sum[1] += amplitude * n.y;
        sum[2] += amplitude * n.z;
        total += amplitude;
        amplitude *= noise.roughness;
        noise.blockSize /= noise.lacunarity;
    }
    for (double& s : sum) {
        s /= total;
    }

    return sum;
}

// The velocity at an @p axis face: its own value, and for each other component the mean of the four
// faces around it.
std::array<double, 3>
referenceFaceVelocity(const SparseTileField& field,
                      int axis,
                      const std::array<int, 3>& cell)
{
    std::array<double, 3> u;
    for (int a = 0; a < 3; ++a) {
        if (a == axis) {
            u[static_cast<std::size_t>(a)] = field.velocityValue(axis, cell[0], cell[1], cell[2]);
            continue;
        }
        double sum = 0.;
        for (int corner = 0; corner < 4; ++corner) {
            std::array<int, 3> at = cell;
            at[static_cast<std::size_t>(axis)] -= corner & 1;
            at[static_cast<std::size_t>(a)] += corner >> 1;
            sum += 0.25 * (double)field.velocityValue(a, at[0], at[1], at[2]);
        }
        u[static_cast<std::size_t>(a)] = sum;
    }

    return u;
}

double
referenceFace(const SparseTileField& field,
              PyroShapeForceKind force,
              const PyroShapeSettings& s,
              double dt,
              double time,
              int axis,
              const std::array<int, 3>& cell)
{
    // In the passes' float arithmetic, since a face can lie exactly on a block's edge.
    const float h = (float)kVoxel;
    std::array<float, 3> p;
    for (int a = 0; a < 3; ++a) {
        const float q = (a == axis) ? ((float)cell[a] - 0.5f) : (float)cell[a];
        p[a] = ((float)field.origin()[a] - 0.5f * h) + (q + 0.5f) * h;
    }
    const float t = (float)time;
    const double v = field.velocityValue(axis, cell[0], cell[1], cell[2]);

    if (force == PyroShapeForceKind::eDisturbance) {
        PyroNoiseSettings noise = s.disturbance.noise;
        noise.voxelSize = h;
        double n;
        if (noise.mode == kPyroNoiseBlockBased) {
            n = referenceBlocks(noise, p, t)[static_cast<std::size_t>(axis)];
        } else {
            const PyroNoiseVec3 c = pyroNoiseVector(noise, p[0], p[1], p[2], t);
            n = (axis == 0) ? c.x : ((axis == 1) ? c.y : c.z);
        }
        const int threshold = field.scalarFieldIndex(s.disturbance.thresholdField);
        const double w = (threshold < 0) ? 1. : referenceRange(referenceScalar(field, threshold, axis, cell), s.disturbance.thresholdRange);
        const double a = s.disturbance.amount * w * referenceControl(field, s.disturbance.control, axis, cell) * dt;
        if (!s.disturbance.rotational) {
            return v + a * n;
        }
        const std::array<double, 3> u = referenceFaceVelocity(field, axis, cell);
        const double speed = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if ((a == 0.) || (speed <= 1e-6)) {
            return v;
        }
        std::array<double, 3> all;
        if (noise.mode == kPyroNoiseBlockBased) {
            all = referenceBlocks(noise, p, t);
        } else {
            const PyroNoiseVec3 c = pyroNoiseVector(noise, p[0], p[1], p[2], t);
            all = { c.x, c.y, c.z };
        }
        std::array<double, 3> r;
        for (int b = 0; b < 3; ++b) {
            r[static_cast<std::size_t>(b)] = u[static_cast<std::size_t>(b)] + a * all[static_cast<std::size_t>(b)];
        }
        const double len = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);

        return (len <= 1e-6) ? v : speed * r[static_cast<std::size_t>(axis)] / len;
    }
    if (force == PyroShapeForceKind::eTurbulence) {
        PyroNoiseSettings noise = s.turbulence.noise;
        noise.voxelSize = h;
        const PyroNoiseVec3 c = pyroNoiseCurl(noise, p[0], p[1], p[2], t);
        const double n = (axis == 0) ? c.x : ((axis == 1) ? c.y : c.z);
        const double value = referenceScalar(field, field.scalarFieldIndex(s.turbulence.thresholdField), axis, cell);
        const double w = s.turbulence.useAsRange ? referenceRange(value, s.turbulence.influenceRange) : ((value > s.turbulence.influenceRange[0]) ? 1. : 0.);

        return v + s.turbulence.amount * w * referenceControl(field, s.turbulence.control, axis, cell) * n * dt;
    }

    const PyroShreddingSettings& shred = s.shredding;
    const int temperature = field.scalarFieldIndex(shred.temperatureField);
    const double value = referenceScalar(field, temperature, axis, cell);
    double sign;
    if (shred.thresholdWidth > 0.) {
        sign = std::clamp((value - shred.temperatureThreshold) / (0.5 * shred.thresholdWidth), -1., 1.);
    } else {
        // In float, as the pass samples it: faces of noisyField() lie on the threshold to within
        // float rounding, where a double comparison would pick the other side of the step.
        const float sampled = (float)value;
        const float threshold = (float)shred.temperatureThreshold;
        sign = (sampled > threshold) ? 1. : ((sampled < threshold) ? -1. : 0.);
    }
    const double factor = ((sign < 0.) ? -sign * shred.stretch : -sign * shred.squash) * referenceControl(field, shred.control, axis, cell);
    std::array<double, 3> gradient;
    double length = 0.;
    for (int a = 0; a < 3; ++a) {
        gradient[a] = 0.5 * (referenceScalar(field, temperature, axis, cell, a, 1) - referenceScalar(field, temperature, axis, cell, a, -1)) / kVoxel;
        length += gradient[a] * gradient[a];
    }
    length = std::sqrt(length);
    if ((factor == 0.) || (length <= 1e-6)) {
        return v;
    }
    const std::array<double, 3> u = referenceFaceVelocity(field, axis, cell);
    double along = 0.;
    for (int a = 0; a < 3; ++a) {
        along += u[static_cast<std::size_t>(a)] * gradient[a] / length;
    }
    const double k = std::clamp(shred.amount * factor * std::min(length, shred.clipGradient) * dt, -1., 1.);

    return v + k * along * gradient[axis] / length;
}

// @p after is @p before with one oneSubstep() of @p force applied.
void
expectMatchesReference(const SparseTileField& before,
                       const SparseTileField& after,
                       PyroShapeForceKind force,
                       const PyroShapeSettings& s)
{
    const PyroSubstep sub = oneSubstep();
    // Frame 31, half way through: 30.5 frames at 24 frames per second.
    const double time = 30.5 / 24.;
    double worst = 0.;
    double moved = 0.;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                for (int a = 0; a < 3; ++a) {
                    const double expected = referenceFace(before, force, s, sub.dt, time, a, { i, j, k });
                    worst = std::max(worst, std::abs(expected - (double)after.velocityValue(a, i, j, k)));
                    moved = std::max(moved, std::abs(expected - (double)before.velocityValue(a, i, j, k)));
                }
            }
        }
    }
    EXPECT_LT(worst, 1e-6);
    EXPECT_GT(moved, 1e-3);
}

// Null for shredding, which draws no noise.
std::uint32_t*
seedOf(PyroShapeForceKind force,
       PyroShapeSettings& s)
{
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        return &s.disturbance.noise.seed;
    case PyroShapeForceKind::eTurbulence:
        return &s.turbulence.noise.seed;
    case PyroShapeForceKind::eShredding:
        break;
    }

    return nullptr;
}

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

// Only the y faces are compared: they sample xRampField() at a voxel centre along x, where the guide
// is written. @p partial counts those whose guide is strictly between 0 and 1.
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
    pyroApplyShredding(a, kStep, kTime, s.shredding);
    pyroApplyShredding(b, kStep, kTime, s.shredding);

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

TEST(PyroShape, ShreddingLeavesAUniformTemperatureAlone)
{
    SparseTileField field = rampField(tileBox(3), 0.5f, 0.f);
    fillVelocity(field);
    const SparseTileField before = field;
    pyroApplyShredding(field, kStep, kTime, shredding().shredding);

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

TEST(PyroShape, ShreddingWithoutItsTemperatureFieldLeavesTheVelocityIdentical)
{
    SparseTileField field = rampField(tileBox(3), 0.f, 0.05f);
    fillVelocity(field);
    const SparseTileField before = field;
    PyroShapeSettings s = shredding();
    s.shredding.temperatureField = "missing";
    pyroApplyShredding(field, kStep, kTime, s.shredding);

    const std::size_t bytes = field.velocityTileCount() * kSparseTileVoxels * sizeof(float);
    for (int a = 0; a < 3; ++a) {
        EXPECT_EQ(0, std::memcmp(before.velocityData(a), field.velocityData(a), bytes)) << "axis " << a;
    }
}

TEST(PyroShape, ShreddingStretchesBelowTheThresholdAndSquashesAboveIt)
{
    PyroShapeSettings s = rampShredding();
    s.shredding.stretch = 1.5;
    s.shredding.squash = 0.5;
    SparseTileField field = rampField(tileBox(3), 0.f, kRampSlope);
    fillUniformAxis(field, 0, kRampSpeed);
    pyroApplyShredding(field, kStep, kTime, s.shredding);

    // The gradient, 2.5 per world unit, is clipped to 1.
    const float rate = (float)(s.shredding.amount * kStep);
    const float stretched = kRampSpeed + rate * (float)s.shredding.stretch * kRampSpeed;
    const float squashed = kRampSpeed - rate * (float)s.shredding.squash * kRampSpeed;
    int below = 0;
    int above = 0;
    int neutral = 0;
    int wrong = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                const float u = field.velocityValue(0, i, j, k);
                if (i <= kRampBelow) {
                    below += 1;
                    wrong += (std::abs(u - stretched) <= 1e-6f) ? 0 : 1;
                } else if (i >= kRampAbove) {
                    above += 1;
                    wrong += (std::abs(u - squashed) <= 1e-6f) ? 0 : 1;
                } else if (i == kRampNeutral) {
                    neutral += 1;
                    wrong += (std::abs(u - kRampSpeed) <= 1e-7f) ? 0 : 1;
                }
                wrong += (field.velocityValue(1, i, j, k) != 0.f) ? 1 : 0;
                wrong += (field.velocityValue(2, i, j, k) != 0.f) ? 1 : 0;
            }
        }
    }
    EXPECT_EQ(0, wrong);
    EXPECT_GT(below, 0);
    EXPECT_GT(above, 0);
    EXPECT_GT(neutral, 0);
}

TEST(PyroShape, AZeroThresholdWidthSwitchesStraightFromStretchToSquash)
{
    PyroShapeSettings s = rampShredding();
    s.shredding.thresholdWidth = 0.;
    SparseTileField field = rampField(tileBox(3), 0.f, kRampSlope);
    fillUniformAxis(field, 0, kRampSpeed);
    pyroApplyShredding(field, kStep, kTime, s.shredding);

    const float rate = (float)(s.shredding.amount * kStep);
    int wrong = 0;
    int checked = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                const float u = field.velocityValue(0, i, j, k);
                const float expected = (i < kRampNeutral) ? kRampSpeed * (1.f + rate) : ((i > kRampNeutral) ? kRampSpeed * (1.f - rate) : kRampSpeed);
                wrong += (std::abs(u - expected) <= 1e-6f) ? 0 : 1;
                checked += 1;
            }
        }
    }
    EXPECT_EQ(0, wrong);
    EXPECT_GT(checked, 0);
}

TEST(PyroShape, ClipGradientCapsASteepGradient)
{
    const auto change = [](double clip) {
        PyroShapeSettings s = rampShredding();
        s.shredding.clipGradient = clip;
        SparseTileField field = rampField(tileBox(3), 0.f, kRampSlope);
        fillUniformAxis(field, 0, kRampSpeed);
        pyroApplyShredding(field, kStep, kTime, s.shredding);
        const int i = kRampBelow;

        return (double)field.velocityValue(0, i, kExtent / 2, kExtent / 2) - (double)kRampSpeed;
    };
    const double capped = change(1.);
    const double steep = change(10.);
    EXPECT_GT(capped, 0.);
    // The ramp's gradient is 2.5 per world unit: a clip above it leaves it whole.
    EXPECT_NEAR(steep, 2.5 * capped, 1e-6);
    EXPECT_NEAR(steep, change(100.), 1e-7);
    EXPECT_NEAR(0.5 * capped, change(0.5), 1e-7);
}

TEST(PyroShape, ShreddingLeavesVelocityAcrossTheGradientAlone)
{
    SparseTileField field = rampField(tileBox(3), 0.f, 0.05f);
    fillUniformAxis(field, 1, 0.3f);
    const SparseTileField before = field;
    pyroApplyShredding(field, kStep, kTime, shredding().shredding);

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

TEST(PyroShape, ShiftGradientOnlyLeavesTheTemperatureAlone)
{
    PyroShapeSettings s = shredding();
    s.shredding.tempInfluenceRate = 1.;
    SparseTileField off = noisyField();
    SparseTileField gradientOnly = off;
    SparseTileField temperature = off;
    const SparseTileField before = off;
    pyroApplyShredding(off, kStep, kTime, s.shredding);
    s.shredding.modifyTemperature = PyroShredTemperatureShift::eShiftGradientOnly;
    pyroApplyShredding(gradientOnly, kStep, kTime, s.shredding);
    s.shredding.modifyTemperature = PyroShredTemperatureShift::eShiftTemperature;
    pyroApplyShredding(temperature, kStep, kTime, s.shredding);

    EXPECT_TRUE(sameScalar(before, off, kPyroTemperatureField));
    EXPECT_TRUE(sameScalar(before, gradientOnly, kPyroTemperatureField));
    EXPECT_FALSE(sameVelocity(off, gradientOnly));
    EXPECT_TRUE(sameVelocity(gradientOnly, temperature));
}

TEST(PyroShape, ShiftTemperatureMovesItBackAlongTheVelocity)
{
    PyroShapeSettings s = rampShredding();
    s.shredding.modifyTemperature = PyroShredTemperatureShift::eShiftTemperature;
    SparseTileField field = rampField(tileBox(3), 0.f, kRampSlope);
    fillUniformAxis(field, 0, kRampSpeed);
    pyroApplyShredding(field, kStep, kTime, s.shredding);

    // Each voxel reads the ramp Temp Influence Rate * dt * u world units upstream.
    const double back = s.shredding.tempInfluenceRate * kStep * (double)kRampSpeed / kVoxel;
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    int wrong = 0;
    int checked = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                const double expected = (double)kRampSlope * ((double)i - back);
                wrong += (std::abs((double)field.scalarValue(temperature, i, j, k) - expected) <= 1e-5) ? 0 : 1;
                checked += 1;
            }
        }
    }
    EXPECT_EQ(0, wrong);
    EXPECT_GT(checked, 0);
}

TEST(PyroShape, RotationalDisturbanceKeepsTheSpeed)
{
    // Blocks far larger than the field make the noise one vector over it, so every interior face
    // turns the same uniform velocity the same way.
    PyroShapeSettings s;
    s.disturbance.amount = 30.;
    s.disturbance.rotational = true;
    s.disturbance.thresholdField = "missing";
    s.disturbance.noise.mode = kPyroNoiseBlockBased;
    s.disturbance.noise.blockSize = 100.f;
    s.disturbance.noise.octaves = 1;
    SparseTileField field = rampField(tileBox(3), 0.f, 0.f);
    const std::array<float, 3> u0 = { 0.3f, -0.2f, 0.1f };
    for (int a = 0; a < 3; ++a) {
        fillUniformAxis(field, a, u0[static_cast<std::size_t>(a)]);
    }
    const double speed = std::sqrt((double)u0[0] * u0[0] + (double)u0[1] * u0[1] + (double)u0[2] * u0[2]);
    pyroApplyDisturbance(field, kStep, kTime, s.disturbance);

    int wrong = 0;
    int turned = 0;
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                if (!interior(i, j, k)) {
                    continue;
                }
                double sum = 0.;
                bool moved = false;
                for (int a = 0; a < 3; ++a) {
                    const double v = field.velocityValue(a, i, j, k);
                    sum += v * v;
                    moved = moved || (std::abs(v - (double)u0[static_cast<std::size_t>(a)]) > 1e-4);
                }
                wrong += (std::abs(std::sqrt(sum) - speed) <= 1e-5) ? 0 : 1;
                turned += moved ? 1 : 0;
            }
        }
    }
    EXPECT_EQ(0, wrong);
    EXPECT_GT(turned, 0);
}

TEST(PyroShape, RotationalDisturbanceLeavesStillAirStill)
{
    PyroShapeSettings s;
    s.disturbance.amount = 30.;
    s.disturbance.rotational = true;
    s.disturbance.thresholdField = "missing";
    s.disturbance.noise.scale = 0.4f;
    SparseTileField field = rampField(tileBox(3), 0.f, 0.f);
    const SparseTileField before = field;
    pyroApplyDisturbance(field, kStep, kTime, s.disturbance);
    EXPECT_TRUE(sameVelocity(before, field));

    s.disturbance.rotational = false;
    pyroApplyDisturbance(field, kStep, kTime, s.disturbance);
    EXPECT_FALSE(sameVelocity(before, field));
}

TEST(PyroShape, ABlockSizeBelowOneVoxelIsReportedAsClamped)
{
    PyroShapeSettings s;
    s.disturbance.amount = 1.;
    s.disturbance.noise.mode = kPyroNoiseBlockBased;
    s.disturbance.noise.blockSize = 0.5f;
    EXPECT_FALSE(pyroShapeBlockSizeClamped(s, kVoxel));
    s.disturbance.noise.blockSize = 0.01f;
    EXPECT_TRUE(pyroShapeBlockSizeClamped(s, kVoxel));
    s.disturbance.amount = 0.;
    EXPECT_FALSE(pyroShapeBlockSizeClamped(s, kVoxel));
}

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
    // Temperature 0.25 * i against the threshold 2.875 of width 1 and a control field at 0.5: the
    // guide is f * 0.5, f being Stretch * -s where s = clamp((T - 2.875) * 2, -1, 1) is negative and
    // Squash * -s elsewhere, so positive where it stretches and negative where it squashes.
    SparseTileField field = rampField(tileBox(3), 0.f, kRampSlope);
    const int density = field.scalarFieldIndex(kPyroDensityField);
    for (int i = 0; i < kExtent; ++i) {
        for (int j = 0; j < kExtent; ++j) {
            for (int k = 0; k < kExtent; ++k) {
                (void)field.setScalarValue(density, i, j, k, 0.5f);
            }
        }
    }
    fillUniformAxis(field, 0, kRampSpeed);
    PyroShapeSettings s = rampShredding();
    s.shredding.stretch = 1.5;
    s.shredding.squash = 0.5;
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
                const float t = std::clamp((kRampSlope * (float)i - 2.875f) * 2.f, -1.f, 1.f);
                const float expected = ((t < 0.f) ? -t * 1.5f : -t * 0.5f) * 0.5f;
                const float g = field.scalarValue(guide, i, j, k);
                wrong += (std::abs(g - expected) <= 1e-6f) ? 0 : 1;
                stretched += (g > 0.f) ? 1 : 0;
                squashed += (g < 0.f) ? 1 : 0;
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
    PyroShapeSettings s = stepCase(ePyroShapeStepShreddingLinear).settings;
    EXPECT_THROW(makeStep(PyroShapeForceKind::eShredding, s, kPyroTemperatureField), std::invalid_argument);
    EXPECT_THROW(makeStep(PyroShapeForceKind::eShredding, s, kPyroDensityField), std::invalid_argument);
    s.shredding.control.use = false;
    EXPECT_NO_THROW(makeStep(PyroShapeForceKind::eShredding, s, kPyroDensityField));
}

TEST(PyroShapeStep, AMissingThresholdFieldLeavesTheForceUngatedWithANote)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepDisturbanceContinuous).settings;
    s.disturbance.thresholdField = "missing";
    const SparseTileField before = noisyField();
    SparseTileField field = before;
    const PyroSubstep sub = oneSubstep();
    const std::shared_ptr<const PyroShapeStep> step = makeStep(PyroShapeForceKind::eDisturbance, s, std::string());
    step->applyCpu(field, sub);

    expectMatchesReference(before, field, PyroShapeForceKind::eDisturbance, s);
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

TEST(PyroShapeStep, ShreddingWithoutItsTemperatureFieldDoesNothingWithANote)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepShreddingLinear).settings;
    s.shredding.temperatureField = "missing";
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
    PyroShapeSettings s = stepCase(ePyroShapeStepDisturbanceBlockBased).settings;
    const SparseTileField field = noisyField();
    EXPECT_TRUE(makeStep(PyroShapeForceKind::eDisturbance, s, std::string())->note(field).empty());
    s.disturbance.noise.blockSize = 0.01f;
    EXPECT_FALSE(makeStep(PyroShapeForceKind::eDisturbance, s, std::string())->note(field).empty());
}

TEST(PyroShapeStep, OnlyPlainDisturbanceAndTurbulenceStartMotion)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepDisturbanceContinuous).settings;
    EXPECT_TRUE(makeStep(PyroShapeForceKind::eDisturbance, s, std::string())->startsMotion());
    s.disturbance.rotational = true;
    EXPECT_FALSE(makeStep(PyroShapeForceKind::eDisturbance, s, std::string())->startsMotion());
    EXPECT_TRUE(makeStep(PyroShapeForceKind::eTurbulence, stepCase(ePyroShapeStepTurbulenceRange).settings, std::string())->startsMotion());
    EXPECT_FALSE(makeStep(PyroShapeForceKind::eShredding, stepCase(ePyroShapeStepShreddingLinear).settings, std::string())->startsMotion());
}

TEST(PyroShapeStep, TheTemperatureIsResidentOnlyUnderShiftTemperatureWithAnAmount)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepShreddingLinear).settings;
    s.shredding.tempInfluenceRate = 0.5;
    for (PyroShredTemperatureShift shift : { PyroShredTemperatureShift::eOff, PyroShredTemperatureShift::eShiftGradientOnly }) {
        s.shredding.modifyTemperature = shift;
        EXPECT_TRUE(makeStep(PyroShapeForceKind::eShredding, s, std::string())->residentFields().empty()) << (int)shift;
    }
    s.shredding.modifyTemperature = PyroShredTemperatureShift::eShiftTemperature;
    const std::vector<PyroResidentField> resident = makeStep(PyroShapeForceKind::eShredding, s, std::string())->residentFields();
    ASSERT_EQ(1u, resident.size());
    EXPECT_EQ(s.shredding.temperatureField, resident[0].name);
    EXPECT_TRUE(resident[0].type == PyroResidentField::Type::eScalar);
    s.shredding.amount = 0.;
    EXPECT_TRUE(makeStep(PyroShapeForceKind::eShredding, s, std::string())->residentFields().empty());
}

TEST(PyroShapeStep, EachShiftModeStepMatchesThePass)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepShreddingLinear).settings;
    s.shredding.tempInfluenceRate = 0.5;
    const PyroSubstep sub = oneSubstep();
    for (PyroShredTemperatureShift shift : { PyroShredTemperatureShift::eShiftGradientOnly, PyroShredTemperatureShift::eShiftTemperature }) {
        s.shredding.modifyTemperature = shift;
        const SparseTileField before = noisyField();
        SparseTileField stepped = before;
        makeStep(PyroShapeForceKind::eShredding, s, std::string())->applyCpu(stepped, sub);
        SparseTileField passed = before;
        pyroApplyShredding(passed, sub.dt, pyroShapeNoiseTime(sub, pyroUniformFrameClock(kSecondsPerFrame)), s.shredding);
        EXPECT_FALSE(sameVelocity(before, stepped)) << (int)shift;
        EXPECT_TRUE(sameVelocity(passed, stepped)) << (int)shift;
        EXPECT_TRUE(sameScalar(passed, stepped, kPyroTemperatureField)) << (int)shift;
        EXPECT_EQ(shift == PyroShredTemperatureShift::eShiftTemperature, !sameScalar(before, stepped, kPyroTemperatureField)) << (int)shift;
    }
}

TEST(PyroShapeStep, ShiftTemperatureNotesAMissingTemperatureFieldOnceItIsResident)
{
    PyroShapeSettings s = stepCase(ePyroShapeStepShreddingLinear).settings;
    s.shredding.modifyTemperature = PyroShredTemperatureShift::eShiftTemperature;
    s.shredding.tempInfluenceRate = 0.5;
    EXPECT_TRUE(makeStep(PyroShapeForceKind::eShredding, s, std::string())->note(noisyField()).empty());

    s.shredding.temperatureField = "missing";
    const std::shared_ptr<const PyroShapeStep> step = makeStep(PyroShapeForceKind::eShredding, s, std::string());
    SparseTileField field = noisyField();
    EXPECT_NE(std::string::npos, step->note(field).find("missing"));
    std::vector<PyroMicrosolverStepConstPtr> steps;
    steps.push_back(step);
    pyroAddMicrosolverFields(field, steps);
    ASSERT_GE(field.scalarFieldIndex("missing"), 0);
    EXPECT_NE(std::string::npos, step->note(field).find("missing"));
}

class PyroShapeStepTest
    : public ::testing::TestWithParam<int> {
};

TEST_P(PyroShapeStepTest, EachStepMatchesAScalarReference)
{
    const StepCase c = stepCase(GetParam());
    const PyroSubstep sub = oneSubstep();
    const SparseTileField before = noisyField();
    SparseTileField plain = before;
    makeStep(c.force, c.settings, std::string())->applyCpu(plain, sub);
    EXPECT_FALSE(sameVelocity(before, plain));
    EXPECT_LT(plain.scalarFieldIndex(kGuide), 0);
    expectMatchesReference(before, plain, c.force, c.settings);

    SparseTileField guided = before;
    makeStep(c.force, c.settings, kGuide)->applyCpu(guided, sub);
    EXPECT_TRUE(sameVelocity(plain, guided));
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

    std::uint32_t* seed = seedOf(c.force, c.settings);
    if (!seed) {
        return;
    }
    *seed += 1u;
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
    // An attenuated curl differences the device pow(), which is not correctly rounded, over 2 *
    // kPyroNoiseCurlStep; PyroNoise.GpuMatchesCpu bounds the curl itself.
    const double tolerance = (GetParam() == ePyroShapeStepTurbulenceAttenuated) ? 1e-3 : 1e-4;
    int changed = 0;
    for (int a = 0; a < 3; ++a) {
        const float* x = cpu.velocityData(a);
        const float* y = gpu.velocityData(a);
        double worst = 0.;
        for (std::size_t at = 0; at < faces; ++at) {
            const double scale = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1e-3 });
            worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / scale);
        }
        EXPECT_LT(worst, tolerance) << "axis " << a;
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
    ePyroShapeParityDisturbanceRotational,
    ePyroShapeParityTurbulence,
    ePyroShapeParityTurbulenceAttenuated,
    ePyroShapeParityShreddingOff,
    ePyroShapeParityShreddingShiftGradientOnly,
    ePyroShapeParityShreddingShiftTemperature,
    ePyroShapeParityShreddingStep,
    ePyroShapeParityAllForces,
    ePyroShapeParityCaseCount
};

#ifdef NATRON_HAVE_GPU
// Turbulence has no mode: it is always continuous.
PyroShapeSettings
parityCase(int which)
{
    const bool disturbance = (which == ePyroShapeParityDisturbanceContinuous) || (which == ePyroShapeParityDisturbanceBlockBased)
        || (which == ePyroShapeParityDisturbanceRotational) || (which == ePyroShapeParityAllForces);
    const bool turbulence = (which == ePyroShapeParityTurbulence) || (which == ePyroShapeParityTurbulenceAttenuated) || (which == ePyroShapeParityAllForces);
    const bool shredding = (which >= ePyroShapeParityShreddingOff) && (which <= ePyroShapeParityAllForces);
    PyroShapeSettings s;
    if (disturbance) {
        s.disturbance.amount = 2.;
        s.disturbance.rotational = (which == ePyroShapeParityDisturbanceRotational);
        s.disturbance.noise.mode = (which == ePyroShapeParityDisturbanceBlockBased) ? kPyroNoiseBlockBased : kPyroNoiseContinuous;
        s.disturbance.noise.scale = 0.6f;
        s.disturbance.noise.blockSize = 0.35f;
        s.disturbance.noise.octaves = 3;
        s.disturbance.thresholdRange = { 0.2, 0.7 };
    }
    if (turbulence) {
        s.turbulence.amount = 3.;
        s.turbulence.noise.scale = 0.8f;
        s.turbulence.noise.octaves = 2;
        s.turbulence.noise.attenuation = (which == ePyroShapeParityTurbulenceAttenuated) ? 2.5f : 1.f;
        s.turbulence.useAsRange = true;
        s.turbulence.control.use = true;
        s.turbulence.control.field = kPyroDensityField;
        s.turbulence.control.remap.range = { 0.1, 0.9 };
        s.turbulence.control.remap.remap = true;
        s.turbulence.control.remap.ramp = squareRamp();
    }
    if (shredding) {
        s.shredding.amount = 4.;
        s.shredding.temperatureThreshold = 0.5;
        s.shredding.thresholdWidth = (which == ePyroShapeParityShreddingStep) ? 0. : 0.4;
        s.shredding.squash = 0.7;
        s.shredding.stretch = 1.6;
        s.shredding.clipGradient = 1.2;
        s.shredding.tempInfluenceRate = 0.5;
        if (which == ePyroShapeParityShreddingShiftGradientOnly) {
            s.shredding.modifyTemperature = PyroShredTemperatureShift::eShiftGradientOnly;
        } else if ((which == ePyroShapeParityShreddingShiftTemperature) || (which == ePyroShapeParityAllForces)) {
            s.shredding.modifyTemperature = PyroShredTemperatureShift::eShiftTemperature;
        }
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

    SparseTileField cpu = noisyField();
    SparseTileField gpu = noisyField();
    const SparseTileField before = cpu;
    pyroApplyDisturbance(cpu, kStep, kTime, s.disturbance);
    pyroApplyTurbulence(cpu, kStep, kTime, s.turbulence);
    pyroApplyShredding(cpu, kStep, kTime, s.shredding);

    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    for (const PyroShapeForceKind force : { PyroShapeForceKind::eDisturbance, PyroShapeForceKind::eTurbulence, PyroShapeForceKind::eShredding }) {
        const gpu::GpuStatus recorded = pyroApplyShapePassGpu(*context, gpu, device, force, kStep, kTime, s);
        ASSERT_TRUE(bool(recorded)) << recorded.message;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;

    ASSERT_EQ(cpu.velocityTileCount(), gpu.velocityTileCount());
    const std::size_t faces = cpu.velocityTileCount() * kSparseTileVoxels;
    // The noise kernels agree with the CPU only to about 1e-4, and attenuation adds a GPU pow()
    // that is not correctly rounded; shredding alone draws no noise, so it is held to 1e-5.
    const bool noiseFree = (GetParam() >= ePyroShapeParityShreddingOff) && (GetParam() <= ePyroShapeParityShreddingStep);
    const double tolerance = noiseFree ? 1e-5 : 1e-4;
    int changed = 0;
    for (int a = 0; a < 3; ++a) {
        const float* x = cpu.velocityData(a);
        const float* y = gpu.velocityData(a);
        double worst = 0.;
        for (std::size_t at = 0; at < faces; ++at) {
            const double scale = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1e-3 });
            worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / scale);
        }
        EXPECT_LT(worst, tolerance) << "axis " << a;
        changed += std::memcmp(before.velocityData(a), x, faces * sizeof(float)) != 0 ? 1 : 0;
    }
    EXPECT_GT(changed, 0);

    const int cpuTemperature = cpu.scalarFieldIndex(kPyroTemperatureField);
    const int gpuTemperature = gpu.scalarFieldIndex(kPyroTemperatureField);
    ASSERT_GE(cpuTemperature, 0);
    ASSERT_GE(gpuTemperature, 0);
    const std::size_t voxels = cpu.tileCount() * kSparseTileVoxels;
    double worstTemperature = 0.;
    for (std::size_t at = 0; at < voxels; ++at) {
        worstTemperature = std::max(worstTemperature, std::abs((double)cpu.scalarData(cpuTemperature)[at] - (double)gpu.scalarData(gpuTemperature)[at]));
    }
    EXPECT_LT(worstTemperature, 1e-5);
    const bool shifts = (s.shredding.amount != 0.) && (s.shredding.modifyTemperature == PyroShredTemperatureShift::eShiftTemperature);
    EXPECT_EQ(shifts, !sameScalar(before, cpu, kPyroTemperatureField));
#endif
}

INSTANTIATE_TEST_CASE_P(Forces, PyroShapeGpuTest, ::testing::Range(0, (int)ePyroShapeParityCaseCount));
