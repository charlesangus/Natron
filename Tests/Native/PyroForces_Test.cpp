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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"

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

PyroForceSettings
noForces()
{
    PyroForceSettings s;
    s.buoyancyScale = 0.;

    return s;
}

PyroSourceVolume
vectorVolume(const std::string& name,
             const SparseTileVec3f& value)
{
    SparseTileField field(kVoxel, { 0., 0., 0. }, 1.);
    const int index = field.addVectorField(name, { 0.f, 0.f, 0.f });
    field.setActiveTiles(tileBox(2));
    float* data = field.vectorData(index);
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        for (std::size_t c = 0; c < 3; ++c) {
            data[i * 3 + c] = value[c];
        }
    }

    return { name, sparseTileExportVector(field, index) };
}

} // namespace

TEST(PyroForces, HotCellsAccelerateAgainstGravityAtTheBuoyancyScale)
{
    PyroForceSettings s;
    s.buoyancyScale = 2.;
    const double T = 0.5;
    const double expected = s.buoyancyScale * s.gravityAcceleration * T * (s.referenceTemperature - s.ambientTemperature) / s.ambientTemperature * kStep;

    SparseTileField hot = box((float)T, 0.f);
    pyroApplyForces(hot, kStep, s);
    EXPECT_NEAR(expected, hot.velocityValue(1, 6, 6, 6), 1e-5 * expected);
    EXPECT_NEAR(0., hot.velocityValue(0, 6, 6, 6), 1e-7);
    EXPECT_NEAR(0., hot.velocityValue(2, 6, 6, 6), 1e-7);

    SparseTileField cold = box(0.f, 0.f);
    pyroApplyForces(cold, kStep, s);
    EXPECT_NEAR(0., cold.velocityValue(1, 6, 6, 6), 1e-7);

    s.gravityDirection = { 2., 0., 0. };
    SparseTileField sideways = box((float)T, 0.f);
    pyroApplyForces(sideways, kStep, s);
    EXPECT_NEAR(-expected, sideways.velocityValue(0, 6, 6, 6), 1e-5 * expected);
    EXPECT_NEAR(0., sideways.velocityValue(1, 6, 6, 6), 1e-7);
}

TEST(PyroForces, TerminalVelocityCapsTheSpeed)
{
    PyroForceSettings s = noForces();
    s.densityInfluencesGravity = true;
    s.terminalVelocity = 0.5;
    SparseTileField limited = box(0.f, 1.f);
    SparseTileField free = box(0.f, 1.f);
    PyroForceSettings unlimited = s;
    unlimited.terminalVelocity = 0.;
    for (int n = 0; n < 48; ++n) {
        pyroApplyForces(limited, kStep, s);
        pyroApplyForces(free, kStep, unlimited);
        EXPECT_GE(limited.velocityValue(1, 6, 6, 6), -s.terminalVelocity - 1e-6) << "substep " << n;
    }
    EXPECT_NEAR(-s.terminalVelocity, limited.velocityValue(1, 6, 6, 6), 1e-6);
    EXPECT_NEAR(-s.gravityAcceleration * 48. * kStep, free.velocityValue(1, 6, 6, 6), 1e-3);
    EXPECT_NEAR(0., limited.velocityValue(0, 6, 6, 6), 1e-7);
}

TEST(PyroForces, DensityRampWeighsGravity)
{
    PyroForceSettings s = noForces();
    s.densityInfluencesGravity = true;
    s.densityRange = { 0., 2. };
    s.densityRamp.assign(kPyroDensityRampSamples, 0.f);
    for (int i = 0; i < kPyroDensityRampSamples; ++i) {
        s.densityRamp[static_cast<std::size_t>(i)] = (float)i / (float)(kPyroDensityRampSamples - 1);
    }
    SparseTileField field = box(0.f, 1.f);
    pyroApplyForces(field, kStep, s);
    EXPECT_NEAR(-s.gravityAcceleration * 0.5 * kStep, field.velocityValue(1, 6, 6, 6), 1e-5);
}

TEST(PyroForces, WindPullsTheVelocityAndBecomesTheBackground)
{
    PyroForceSettings s = noForces();
    s.windSpeed = 2.;
    s.windDirection = { 0., 0., 3. };
    SparseTileField field = box(0.f, 0.f);
    pyroApplyForces(field, kStep, s);
    EXPECT_NEAR(2. * (1. - std::exp(-kStep)), field.velocityValue(2, 6, 6, 6), 1e-6);
    const SparseTileVec3f background = field.velocityBackground();
    EXPECT_FLOAT_EQ(0.f, background[0]);
    EXPECT_FLOAT_EQ(2.f, background[2]);
}

TEST(PyroForces, AWindDroppingToZeroClearsTheBackground)
{
    PyroForceSettings s = noForces();
    s.windSpeed = 2.;
    SparseTileField field = box(0.f, 0.f);
    pyroApplyForces(field, kStep, s);
    ASSERT_FLOAT_EQ(2.f, field.velocityBackground()[0]);

    s.windSpeed = 0.;
    pyroApplyForces(field, kStep, s);
    const SparseTileVec3f background = field.velocityBackground();
    EXPECT_FLOAT_EQ(0.f, background[0]);
    EXPECT_FLOAT_EQ(0.f, background[1]);
    EXPECT_FLOAT_EQ(0.f, background[2]);
}

TEST(PyroForces, AnAbsoluteForceAddsItsAccelerationTimesTheStep)
{
    const std::vector<PyroSourceVolume> volumes = { vectorVolume("push", { 0.f, 3.f, -1.f }) };
    for (const float density : { 0.f, 5.f }) {
        SparseTileField field = box(0.f, density);
        PyroForceVolumes forces;
        std::vector<std::string> missing;
        std::string error;
        ASSERT_TRUE(pyroPrepareForceVolumes(field, std::string(), "push", volumes, &forces, &missing, &error)) << error;
        ASSERT_TRUE(missing.empty());
        pyroApplyForceVolumes(field, kStep, forces, kPyroDensityField);
        EXPECT_NEAR(3. * kStep, field.velocityValue(1, 6, 6, 6), 1e-6) << "density " << density;
        EXPECT_NEAR(-1. * kStep, field.velocityValue(2, 6, 6, 6), 1e-6) << "density " << density;
        EXPECT_NEAR(0., field.velocityValue(0, 6, 6, 6), 1e-7) << "density " << density;
    }
}

TEST(PyroForces, AScaledForceActsInProportionToTheDensity)
{
    const std::vector<PyroSourceVolume> volumes = { vectorVolume("push", { 0.f, 3.f, 0.f }) };
    SparseTileField field = box(0.f, 0.5f);
    PyroForceVolumes forces;
    std::vector<std::string> missing;
    std::string error;
    ASSERT_TRUE(pyroPrepareForceVolumes(field, "push gone", std::string(), volumes, &forces, &missing, &error)) << error;
    ASSERT_EQ(1u, missing.size());
    EXPECT_EQ("gone", missing.front());
    pyroApplyForceVolumes(field, kStep, forces, kPyroDensityField);
    EXPECT_NEAR(3. * 0.5 * kStep, field.velocityValue(1, 6, 6, 6), 1e-6);
}

TEST(PyroForces, GpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    PyroForceSettings s;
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
    s.windSpeed = 0.8;
    s.windDirection = { 1., 0., 1. };

    const auto make = []() {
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
    };
    SparseTileField cpu = make();
    SparseTileField gpu = make();
    pyroApplyForces(cpu, kStep, s);

    gpu.setVelocityBackground(pyroWindVelocity(s));
    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    const gpu::GpuStatus recorded = pyroApplyForcesGpu(*context, gpu, device, kStep, s);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;

    ASSERT_EQ(cpu.velocityTileCount(), gpu.velocityTileCount());
    const std::size_t faces = cpu.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        const float* x = cpu.velocityData(a);
        const float* y = gpu.velocityData(a);
        double worst = 0.;
        for (std::size_t at = 0; at < faces; ++at) {
            const double scale = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1e-3 });
            worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / scale);
        }
        EXPECT_LT(worst, 1e-4) << "axis " << a;
    }
#endif
}
