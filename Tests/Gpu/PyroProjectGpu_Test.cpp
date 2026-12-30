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
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Native/NativeGpuParity.h"

#include "Engine/Geo/Pyro/PyroProject.h"
#include "Engine/Geo/Sparse/SparseTileField.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

constexpr int kN = 16;
constexpr int kSteps = 3;
// Relative to the larger of a value, the peak magnitude of its array and the initial velocity's.
constexpr double kTolerance = 1e-4;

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

// A smooth swirl around the z axis with a little noise on top, so the filter has modes to remove.
// With @p slab, a layer of tiles past the box's +x wall changes the topology but not the domain.
SparseTileField
makeField(bool slab = false)
{
    SparseTileField field(1., { 0., 0., 0. });
    std::vector<SparseTileCoord> coords = cubeTiles(0, kN / kSparseTileDim);
    if (slab) {
        for (int y = 0; y < kN / kSparseTileDim; ++y) {
            for (int z = 0; z < kN / kSparseTileDim; ++z) {
                coords.push_back({ kN / kSparseTileDim, y, z });
            }
        }
    }
    field.setActiveTiles(coords);
    const double c = 0.5 * kN;
    for (int i = 0; i <= kN; ++i) {
        for (int j = 0; j <= kN; ++j) {
            for (int k = 0; k <= kN; ++k) {
                const double x = i - c;
                const double y = j + 0.5 - c;
                const double fall = std::exp(-(x * x + y * y) / 64.);
                field.setVelocityValue(0, i, j, k, static_cast<float>(-y * fall / 4. + 0.1 * noise(i, j, k, 0)));
                const double x1 = i + 0.5 - c;
                const double y1 = j - c;
                const double fall1 = std::exp(-(x1 * x1 + y1 * y1) / 64.);
                field.setVelocityValue(1, i, j, k, static_cast<float>(x1 * fall1 / 4. + 0.1 * noise(i, j, k, 1)));
                field.setVelocityValue(2, i, j, k, static_cast<float>(0.1 * noise(i, j, k, 2)));
            }
        }
    }

    return field;
}

PyroProjectSettings
settingsFor(PyroAdvectionReflection reflection,
            bool relativeDivergence)
{
    PyroProjectSettings settings;
    settings.reflection = reflection;
    settings.reflectionAmount = 0.75;
    settings.viscosity.viscosity = 0.2;
    settings.hourglass.amount = 0.8;
    settings.hourglass.scaleByDivergence = true;
    settings.hourglass.relativeDivergence = relativeDivergence;
    settings.hourglass.divergenceScale = 2.;
    settings.pressure.tolerance = 1e-5;
    settings.pressure.walls.enabled = true;
    settings.pressure.walls.min = { 0, 0, 0 };
    settings.pressure.walls.max = { kN, kN, kN };
    // An open top, so some faces border vacuum.
    settings.pressure.walls.closed[5] = false;

    return settings;
}

PyroAdvectSettings
advectSettings()
{
    PyroAdvectSettings advect;
    advect.fields.scheme = PyroAdvectionScheme::eSemiLagrangian;
    advect.fields.clampValues = PyroAdvectClamp::eNone;

    return advect;
}

std::vector<float>
velocityPlane(const SparseTileField& field,
              int axis)
{
    const float* data = field.velocityData(axis);

    return std::vector<float>(data, data + field.velocityTileCount() * kSparseTileVoxels);
}

// @p scale is the magnitude the arrays derive from, so a component that nearly cancels is not
// compared down to float noise.
void
expectArraysClose(const std::vector<float>& got,
                  const std::vector<float>& expected,
                  const std::string& what,
                  double scale)
{
    ASSERT_EQ(got.size(), expected.size()) << what;
    double peak = scale;
    for (float v : expected) {
        peak = std::max(peak, static_cast<double>(std::fabs(v)));
    }
    double worst = 0.;
    std::size_t worstAt = 0;
    for (std::size_t i = 0; i < got.size(); ++i) {
        const double error = std::fabs(static_cast<double>(got[i]) - static_cast<double>(expected[i])) / std::max(static_cast<double>(std::fabs(expected[i])), peak);
        if (error > worst) {
            worst = error;
            worstAt = i;
        }
    }
    EXPECT_LE(worst, kTolerance) << what << ": at " << worstAt << " got " << got[worstAt] << ", expected " << expected[worstAt] << ", peak " << peak;
}

std::vector<float>
reflectionPlane(const SparseTileField& field,
                int axis)
{
    const int r = field.staggeredFieldIndex(kPyroReflectionField);
    if (r < 0) {
        return std::vector<float>();
    }
    const float* data = field.staggeredData(r, axis);

    return std::vector<float>(data, data + field.velocityTileCount() * kSparseTileVoxels);
}

// Steps makeField(slab) on the CPU and with @p gpuStepper on the GPU, and compares the velocity,
// the carried reflection of Single-Project, and with @p guide the filter strength guide too.
void
expectStepsMatchCpu(GpuParityRuntime& runtime,
                    PyroProjectStepperGpu& gpuStepper,
                    const PyroProjectSettings& given,
                    const std::string& what,
                    bool slab = false,
                    bool guide = false)
{
    const double dt = 0.5;
    PyroProjectSettings settings = given;
    SparseTileField cpu = makeField(slab);
    SparseTileField gpu = makeField(slab);
    if (guide) {
        settings.hourglass.strengthField = cpu.addScalarField(kPyroFilterStrengthField, 0.f);
        ASSERT_EQ(settings.hourglass.strengthField, gpu.addScalarField(kPyroFilterStrengthField, 0.f));
        const std::size_t cells = gpu.tileCount() * kSparseTileVoxels;
        std::fill(gpu.scalarData(settings.hourglass.strengthField), gpu.scalarData(settings.hourglass.strengthField) + cells, 7.f);
    }
    double inputPeak = 0.;
    for (int a = 0; a < 3; ++a) {
        for (float v : velocityPlane(cpu, a)) {
            inputPeak = std::max(inputPeak, static_cast<double>(std::fabs(v)));
        }
    }
    PyroProjectStepper stepper;
    for (int s = 0; s < kSteps; ++s) {
        EXPECT_TRUE(stepper.step(cpu, dt, advectSettings(), settings).converged) << what;
    }

    const bool single = settings.reflection == PyroAdvectionReflection::eSingleProject;
    if (single) {
        (void)pyroAddReflectionField(gpu);
    }
    gpu::GpuRuntime& vk = runtime.runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << what << ": " << uploaded.message;
    for (int s = 0; s < kSteps; ++s) {
        PyroProjectStats stats;
        const gpu::GpuStatus stepped = gpuStepper.step(vk, gpu, device, dt, advectSettings(), settings, stats);
        ASSERT_TRUE(bool(stepped)) << what << ", step " << s << ": " << stepped.message;
        EXPECT_TRUE(stats.converged) << what << ", step " << s;
        EXPECT_EQ(stats.projections, settings.reflection == PyroAdvectionReflection::eDoubleProject ? 2 : 1) << what;
    }
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << what << ": " << downloaded.message;

    for (int a = 0; a < 3; ++a) {
        expectArraysClose(velocityPlane(gpu, a), velocityPlane(cpu, a), what + ", velocity axis " + std::to_string(a), inputPeak);
        if (single) {
            expectArraysClose(reflectionPlane(gpu, a), reflectionPlane(cpu, a), what + ", reflection axis " + std::to_string(a), inputPeak);
        }
    }
    if (guide) {
        const int g = settings.hourglass.strengthField;
        const std::size_t cells = cpu.tileCount() * kSparseTileVoxels;
        const std::vector<float> expected(cpu.scalarData(g), cpu.scalarData(g) + cells);
        const std::vector<float> got(gpu.scalarData(g), gpu.scalarData(g) + cells);
        expectArraysClose(got, expected, what + ", filter strength", std::max(settings.hourglass.amount, 1e-3));
    }
}

void
expectStepsMatchCpu(GpuParityRuntime& runtime,
                    const PyroProjectSettings& settings,
                    const std::string& what)
{
    PyroProjectStepperGpu gpuStepper;
    expectStepsMatchCpu(runtime, gpuStepper, settings, what);
    gpuStepper.release();
}

} // namespace

TEST(PyroProjectGpu, DisabledReflectionMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    expectStepsMatchCpu(*runtime, settingsFor(PyroAdvectionReflection::eDisabled, false), "disabled");
}

TEST(PyroProjectGpu, SingleProjectMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    expectStepsMatchCpu(*runtime, settingsFor(PyroAdvectionReflection::eSingleProject, false), "single project");
}

TEST(PyroProjectGpu, DoubleProjectRelativeDivergenceMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    expectStepsMatchCpu(*runtime, settingsFor(PyroAdvectionReflection::eDoubleProject, true), "double project");
}

TEST(PyroProjectGpu, UnscaledFilterWithoutViscosityMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    PyroProjectSettings settings = settingsFor(PyroAdvectionReflection::eSingleProject, false);
    settings.viscosity.viscosity = 0.;
    settings.hourglass.scaleByDivergence = false;
    settings.hourglass.amount = 1.;
    expectStepsMatchCpu(*runtime, settings, "unscaled filter");
}

// One stepper reused across a change of topology and walls rebuilds what it keeps on the device.
TEST(PyroProjectGpu, StepperFollowsDomainChanges)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    PyroProjectStepperGpu stepper;
    PyroProjectSettings settings = settingsFor(PyroAdvectionReflection::eSingleProject, false);
    expectStepsMatchCpu(*runtime, stepper, settings, "box");
    expectStepsMatchCpu(*runtime, stepper, settings, "box and slab", true);
    settings.pressure.walls.closed[5] = true;
    expectStepsMatchCpu(*runtime, stepper, settings, "closed box and slab", true);
    stepper.release();
}

TEST(PyroProjectGpu, InvalidSettingsFail)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    SparseTileField field = makeField();
    gpu::GpuRuntime& vk = runtime->runtime();
    SparseTileFieldGpu device;
    ASSERT_TRUE(bool(device.upload(vk, field)));
    PyroProjectSettings settings;
    settings.hourglass.amount = 2.;
    PyroProjectStats stats;
    PyroProjectStepperGpu stepper;
    EXPECT_FALSE(bool(stepper.step(vk, field, device, 0.5, advectSettings(), settings, stats)));
    EXPECT_FALSE(bool(stepper.step(vk, field, device, -1., advectSettings(), PyroProjectSettings(), stats)));
    // Single-Project carries its reflection in a field the device copy must already hold.
    EXPECT_FALSE(bool(stepper.step(vk, field, device, 0.5, advectSettings(), settingsFor(PyroAdvectionReflection::eSingleProject, false), stats)));
    stepper.release();
}

TEST(PyroProjectGpu, FilterStrengthGuideMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    PyroProjectStepperGpu stepper;
    for (const PyroAdvectionReflection reflection : { PyroAdvectionReflection::eDisabled, PyroAdvectionReflection::eDoubleProject }) {
        const std::string mode = reflection == PyroAdvectionReflection::eDisabled ? "disabled" : "double project";
        PyroProjectSettings settings = settingsFor(reflection, false);
        expectStepsMatchCpu(*runtime, stepper, settings, mode + ", scaled guide", false, true);
        settings.hourglass.relativeDivergence = true;
        expectStepsMatchCpu(*runtime, stepper, settings, mode + ", relative guide", false, true);
        settings.hourglass.scaleByDivergence = false;
        settings.hourglass.relativeDivergence = false;
        expectStepsMatchCpu(*runtime, stepper, settings, mode + ", unscaled guide", false, true);
        settings.hourglass.amount = 0.;
        expectStepsMatchCpu(*runtime, stepper, settings, mode + ", zero amount guide", false, true);
    }
    stepper.release();
}

#else // NATRON_HAVE_GPU

TEST(PyroProjectGpu, DisabledReflectionMatchesCpu)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
