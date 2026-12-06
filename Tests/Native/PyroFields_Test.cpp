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
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroFields.h"
#include "Engine/Geo/Pyro/PyroPressure.h"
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
constexpr int kTiles = 2;
constexpr int kN = kTiles * kSparseTileDim;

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
     int index,
     float value)
{
    float* data = field.scalarData(index);
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        data[i] = value;
    }
}

SparseTileField
box()
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(tileBox(kTiles));

    return field;
}

// Runs the CPU updates for one second of 24 substeps.
void
runSecond(SparseTileField& field,
          const PyroFieldSettings& settings,
          const PyroCombustionSettings& combustion = PyroCombustionSettings())
{
    PyroFieldStepper stepper;
    for (int i = 0; i < 24; ++i) {
        (void)stepper.apply(field, kStep, settings, combustion);
    }
}

std::vector<float>
risingRamp()
{
    std::vector<float> ramp(kPyroControlRampSamples);
    for (int i = 0; i < kPyroControlRampSamples; ++i) {
        const double x = (double)i / (double)(kPyroControlRampSamples - 1);
        ramp[static_cast<std::size_t>(i)] = (float)(x * x);
    }

    return ramp;
}

void
setColor(SparseTileField& field,
         int color,
         int i,
         int j,
         int k,
         float grey)
{
    (void)field.setVectorValue(color, i, j, k, { grey, grey, grey });
}

// A grey Cd stepping from 0.5 to 0.5 + step at x = kN / 2.
SparseTileField
colorStep(const PyroFieldSettings& settings,
          float step)
{
    SparseTileField field = box();
    (void)pyroAddFields(field, settings, PyroCombustionSettings());
    const int color = field.vectorFieldIndex(kPyroColorField);
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                setColor(field, color, i, j, k, (i < kN / 2) ? 0.5f : 0.5f + step);
            }
        }
    }

    return field;
}

#ifdef NATRON_HAVE_GPU
double
worstRelative(const float* x,
              const float* y,
              std::size_t count)
{
    double worst = 0.;
    for (std::size_t at = 0; at < count; ++at) {
        const double scale = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1e-3 });
        worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / scale);
    }

    return worst;
}

float
wave(int i,
     int j,
     int k,
     double phase)
{
    return (float)(0.5 + 0.5 * std::sin(0.31 * i + 0.17 * j - 0.23 * k + phase));
}
#endif

} // namespace

TEST(PyroFields, DissipationScalesDensityPerSecond)
{
    SparseTileField field = box();
    const int density = field.scalarFieldIndex(kPyroDensityField);
    fill(field, density, 1.f);
    PyroFieldSettings s;
    s.density.dissipate = true;
    s.density.dissipation = 0.1;
    runSecond(field, s);
    EXPECT_NEAR(field.scalarValue(density, 3, 4, 5), 0.9, 0.009);
    EXPECT_NEAR(field.scalarValue(density, 12, 9, 14), 0.9, 0.009);
}

TEST(PyroFields, ZeroControlRampDisablesDissipationWhereTheControlIsLow)
{
    SparseTileField field = box();
    const int density = field.scalarFieldIndex(kPyroDensityField);
    fill(field, density, 1.f);
    const int control = field.addScalarField("control", 0.f);
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                (void)field.setScalarValue(control, i, j, k, (i < kN / 2) ? 0.1f : 0.9f);
            }
        }
    }
    PyroFieldSettings s;
    s.density.dissipate = true;
    s.density.dissipation = 0.1;
    s.density.control.use = true;
    s.density.control.field = "control";
    s.density.control.remap.remap = true;
    s.density.control.remap.ramp.assign(kPyroControlRampSamples, 0.f);
    for (int i = kPyroControlRampSamples / 2; i < kPyroControlRampSamples; ++i) {
        s.density.control.remap.ramp[static_cast<std::size_t>(i)] = 1.f;
    }
    runSecond(field, s);
    EXPECT_FLOAT_EQ(1.f, field.scalarValue(density, 2, 5, 7));
    EXPECT_NEAR(field.scalarValue(density, 12, 5, 7), 0.9, 0.009);
}

TEST(PyroFields, CoolingReducesTemperatureAtTheRate)
{
    SparseTileField field = box();
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    fill(field, temperature, 2.f);
    PyroFieldSettings s;
    s.temperature.coolingRate = 0.2;
    runSecond(field, s);
    EXPECT_NEAR(field.scalarValue(temperature, 6, 6, 6), 1.6, 0.016);
}

TEST(PyroFields, OnlyDissipateAlphaKeepsCd)
{
    PyroFieldSettings s;
    s.color.create = true;
    s.color.defaultAlpha = 0.f;
    s.color.dissipation = 0.5;
    s.color.onlyDissipateAlpha = true;
    SparseTileField field = box();
    ASSERT_TRUE(pyroAddFields(field, s, PyroCombustionSettings()));
    const int color = field.vectorFieldIndex(kPyroColorField);
    const int alpha = field.scalarFieldIndex(kPyroAlphaField);
    ASSERT_GE(color, 0);
    ASSERT_GE(alpha, 0);
    fill(field, alpha, 1.f);
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                (void)field.setVectorValue(color, i, j, k, { 0.2f, 0.4f, 0.6f });
            }
        }
    }
    runSecond(field, s);
    EXPECT_NEAR(field.scalarValue(alpha, 5, 5, 5), 0.5, 0.005);
    const SparseTileVec3f cd = field.vectorValue(color, 5, 5, 5);
    EXPECT_FLOAT_EQ(0.2f, cd[0]);
    EXPECT_FLOAT_EQ(0.4f, cd[1]);
    EXPECT_FLOAT_EQ(0.6f, cd[2]);

    s.color.onlyDissipateAlpha = false;
    runSecond(field, s);
    EXPECT_GT(field.vectorValue(color, 5, 5, 5)[0], 0.2f);
}

TEST(PyroFields, SpeedIsTheVelocityLengthAtCellCentres)
{
    SparseTileField field = box();
    PyroFieldSettings s;
    s.calculateSpeed = true;
    ASSERT_TRUE(pyroAddFields(field, s, PyroCombustionSettings()));
    for (int i = 0; i <= kN; ++i) {
        for (int j = 0; j <= kN; ++j) {
            for (int k = 0; k <= kN; ++k) {
                (void)field.setVelocityValue(0, i, j, k, (float)(0.2 + 0.01 * i));
                (void)field.setVelocityValue(1, i, j, k, (float)(-0.3 + 0.02 * j));
                (void)field.setVelocityValue(2, i, j, k, 0.1f);
            }
        }
    }
    pyroCalculateSpeed(field);
    const int speed = field.scalarFieldIndex(kPyroSpeedField);
    ASSERT_GE(speed, 0);
    double worst = 0.;
    for (int i = 1; i < kN - 1; ++i) {
        for (int j = 1; j < kN - 1; ++j) {
            for (int k = 1; k < kN - 1; ++k) {
                const double vx = 0.2 + 0.01 * (i + 0.5);
                const double vy = -0.3 + 0.02 * (j + 0.5);
                const double vz = 0.1;
                const double expected = std::sqrt(vx * vx + vy * vy + vz * vz);
                worst = std::max(worst, std::abs(field.scalarValue(speed, i, j, k) - expected));
            }
        }
    }
    EXPECT_LT(worst, 1e-5);
}

TEST(PyroFields, SharpeningRaisesContrastOnlyAboveTheThreshold)
{
    PyroFieldSettings s;
    s.color.create = true;
    s.color.sharpening = 2.;
    s.color.sharpenRadius = 0.2;
    s.color.sharpenThreshold = 0.05;

    SparseTileField faint = colorStep(s, 0.02f);
    const int faintColor = faint.vectorFieldIndex(kPyroColorField);
    pyroFilterColor(faint, kStep, s.color);
    double moved = 0.;
    for (int i = 0; i < kN; ++i) {
        const float expected = (i < kN / 2) ? 0.5f : 0.52f;
        moved = std::max(moved, (double)std::abs(faint.vectorValue(faintColor, i, 8, 8)[0] - expected));
    }
    EXPECT_EQ(0., moved);

    SparseTileField strong = colorStep(s, 0.4f);
    const int strongColor = strong.vectorFieldIndex(kPyroColorField);
    pyroFilterColor(strong, kStep, s.color);
    const float low = strong.vectorValue(strongColor, kN / 2 - 1, 8, 8)[0];
    const float high = strong.vectorValue(strongColor, kN / 2, 8, 8)[0];
    EXPECT_LT(low, 0.5f);
    EXPECT_GT(high, 0.9f);
    EXPECT_GT(high - low, 0.4f);
}

TEST(PyroFields, NegativeRatesAreRefused)
{
    PyroFieldSettings s;
    s.density.dissipation = -0.1;
    EXPECT_THROW(pyroValidateFieldSettings(s), std::invalid_argument);
    s = PyroFieldSettings();
    s.color.sharpenThreshold = -1.;
    EXPECT_THROW(pyroValidateFieldSettings(s), std::invalid_argument);
}

TEST(PyroFields, GpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    PyroFieldSettings s;
    s.density.dissipate = true;
    s.density.dissipation = 0.3;
    s.density.clampBelow = true;
    s.density.clampThreshold = 0.001;
    s.density.control.use = true;
    s.density.control.field = "control";
    s.density.control.remap.range = { 0.2, 0.8 };
    s.density.control.remap.remap = true;
    s.density.control.remap.ramp = risingRamp();
    s.density.emitFromFlame = true;
    s.density.operation = PyroDensityEmission::eAdd;
    s.density.emissionScale = 2.;
    s.density.flame.range = { 0.1, 0.9 };
    s.temperature.coolingRate = 0.15;
    s.temperature.emitFromFlame = true;
    s.temperature.operation = PyroTemperatureEmission::ePull;
    s.temperature.strength = 3.;
    s.temperature.emissionScale = 4.;
    s.temperature.flame.remap = true;
    s.temperature.flame.ramp = risingRamp();
    s.color.create = true;
    s.color.defaultColor = { 0.9f, 0.8f, 0.7f };
    s.color.defaultAlpha = 0.1f;
    s.color.dissipation = 0.4;
    s.color.onlyDissipateAlpha = false;
    s.color.control.use = true;
    s.color.control.field = "control";
    s.color.blur = true;
    s.color.blurRadius = 0.15;
    s.color.sharpening = 0.5;
    s.color.sharpenRadius = 0.2;
    PyroCombustionSettings c;
    c.createFlame = true;
    c.flameLifespan = 0.5;

    const auto make = [&s, &c]() {
        SparseTileField field = pyroMakeField(kVoxel, 1.);
        field.setActiveTiles(tileBox(3));
        (void)pyroAddFields(field, s, c);
        const int control = field.addScalarField("control", 0.f);
        const int density = field.scalarFieldIndex(kPyroDensityField);
        const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
        const int flame = field.scalarFieldIndex(kPyroFlameField);
        const int alpha = field.scalarFieldIndex(kPyroAlphaField);
        const int color = field.vectorFieldIndex(kPyroColorField);
        for (int i = 0; i < 24; ++i) {
            for (int j = 0; j < 24; ++j) {
                for (int k = 0; k < 24; ++k) {
                    (void)field.setScalarValue(control, i, j, k, wave(i, j, k, 0.));
                    (void)field.setScalarValue(density, i, j, k, 0.2f + wave(i, j, k, 1.));
                    (void)field.setScalarValue(temperature, i, j, k, wave(i, j, k, 2.));
                    (void)field.setScalarValue(flame, i, j, k, wave(i, j, k, 3.));
                    (void)field.setScalarValue(alpha, i, j, k, wave(i, j, k, 4.));
                    (void)field.setVectorValue(color, i, j, k, { wave(i, j, k, 5.), wave(i, j, k, 6.), wave(i, j, k, 7.) });
                }
            }
        }

        return field;
    };
    SparseTileField cpu = make();
    SparseTileField gpu = make();
    pyroApplyFieldsPointwise(cpu, kStep, s, c);
    pyroFilterColor(cpu, kStep, s.color);

    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    const gpu::GpuStatus recorded = pyroApplyFieldsGpu(*context, gpu, device, kStep, s, c);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;

    const std::size_t voxels = cpu.tileCount() * kSparseTileVoxels;
    for (const char* name : { kPyroDensityField, kPyroTemperatureField, kPyroFlameField, kPyroAlphaField }) {
        const int index = cpu.scalarFieldIndex(name);
        EXPECT_LT(worstRelative(cpu.scalarData(index), gpu.scalarData(gpu.scalarFieldIndex(name)), voxels), 1e-4) << name;
    }
    const int color = cpu.vectorFieldIndex(kPyroColorField);
    EXPECT_LT(worstRelative(cpu.vectorData(color), gpu.vectorData(gpu.vectorFieldIndex(kPyroColorField)), voxels * 3), 1e-4) << "Cd";
#endif
}

TEST(PyroFields, GpuDiffusionMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    PyroFieldSettings s;
    s.temperature.diffusion = 0.05;
    s.temperature.tolerance = 1e-7;
    s.temperature.maxIterations = 200;
    const auto make = []() {
        SparseTileField field = pyroMakeField(kVoxel, 1.);
        field.setActiveTiles(tileBox(3));
        const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
        for (int i = 0; i < 24; ++i) {
            for (int j = 0; j < 24; ++j) {
                for (int k = 0; k < 24; ++k) {
                    (void)field.setScalarValue(temperature, i, j, k, 0.5f + wave(i, j, k, 0.5));
                }
            }
        }

        return field;
    };
    SparseTileField cpu = make();
    SparseTileField gpu = make();
    PyroFieldStepper cpuStepper;
    (void)cpuStepper.apply(cpu, kStep, s, PyroCombustionSettings());

    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    PyroFieldStepper gpuStepper;
    PyroSolveStats stats;
    const gpu::GpuStatus diffused = gpuStepper.diffuseGpu(vk, gpu, device, kStep, s.temperature, stats);
    ASSERT_TRUE(bool(diffused)) << diffused.message;
    EXPECT_GT(stats.iterations, 0);
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;
    gpuStepper.releaseGpu();

    const int temperature = cpu.scalarFieldIndex(kPyroTemperatureField);
    const std::size_t voxels = cpu.tileCount() * kSparseTileVoxels;
    EXPECT_LT(worstRelative(cpu.scalarData(temperature), gpu.scalarData(gpu.scalarFieldIndex(kPyroTemperatureField)), voxels), 1e-4);
    EXPECT_NE(make().scalarValue(temperature, 5, 5, 5), cpu.scalarValue(temperature, 5, 5, 5));
#endif
}

TEST(PyroFields, GpuSpeedMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    PyroFieldSettings s;
    s.calculateSpeed = true;
    const auto make = [&s]() {
        SparseTileField field = pyroMakeField(kVoxel, 1.);
        field.setActiveTiles(tileBox(3));
        (void)pyroAddFields(field, s, PyroCombustionSettings());
        for (int i = 0; i <= 24; ++i) {
            for (int j = 0; j <= 24; ++j) {
                for (int k = 0; k <= 24; ++k) {
                    for (int a = 0; a < 3; ++a) {
                        (void)field.setVelocityValue(a, i, j, k, wave(i, j, k, a) - 0.5f);
                    }
                }
            }
        }

        return field;
    };
    SparseTileField cpu = make();
    SparseTileField gpu = make();
    pyroCalculateSpeed(cpu);

    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    const gpu::GpuStatus recorded = pyroCalculateSpeedGpu(*context, gpu, device);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;

    const int speed = cpu.scalarFieldIndex(kPyroSpeedField);
    const std::size_t voxels = cpu.tileCount() * kSparseTileVoxels;
    EXPECT_LT(worstRelative(cpu.scalarData(speed), gpu.scalarData(gpu.scalarFieldIndex(kPyroSpeedField)), voxels), 1e-4);
#endif
}
