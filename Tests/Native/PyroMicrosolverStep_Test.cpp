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
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Native/NativeGpuParity.h"
#include "Native/PyroMicrosolverTestSupport.h"

#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroSideInputCache.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileFilter.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING
using namespace pyrotest;

namespace {

constexpr double kVoxel = 0.1;
constexpr double kDt = 1. / 24.;

// Adds a constant to a scalar field.
class AddConstantStep : public PyroMicrosolverStep {
public:
    AddConstantStep(std::string name,
                    float value)
        : _name(std::move(name))
        , _value(value)
    {
    }

    std::vector<PyroResidentField> residentFields() const override
    {
        PyroResidentField f;
        f.name = _name;

        return { f };
    }

    bool gpuRuns(std::string* /*why*/) const override { return true; }

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& /*sub*/) const override
    {
        const int index = field.scalarFieldIndex(_name);
        addRamp(field.scalarData(index), field.tileCount() * kSparseTileVoxels, 0, _value, 0.f);
    }

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& /*sub*/) const override
    {
        const int index = field.scalarFieldIndex(_name);

        return recordRamp(recorder.context(), device.scalarData(index), static_cast<std::uint64_t>(device.tileCount()) * kSparseTileVoxels, 0, _value, 0.f);
    }
#endif

private:
    std::string _name;
    float _value;
};

// A box blur of a scalar field, which reads its neighbours. On the GPU it flushes first, so the
// blur also proves a step can submit and go on recording in a fresh context.
class BlurStep : public PyroMicrosolverStep {
public:
    BlurStep(std::string name,
             double radius)
        : _name(std::move(name))
    {
        _settings.kernel = SparseTileFilterKernel::eBox;
        _settings.radius = { radius, radius, radius };
    }

    bool gpuRuns(std::string* /*why*/) const override { return true; }

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& /*sub*/) const override
    {
        sparseTileBlurScalar(field, field.scalarFieldIndex(_name), _settings);
    }

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& /*sub*/) const override
    {
        if (gpu::GpuStatus s = recorder.flush(); !s) {
            return s;
        }
        const int index = field.scalarFieldIndex(_name);
        const float background = field.scalarBackground(index);

        return sparseTileBlurGpu(recorder.context(), device, false, device.scalarData(index), 1, &background, _settings);
    }
#endif

private:
    std::string _name;
    SparseTileBlurSettings _settings;
};

// Asks for a field the field may lack, and records whether it was there each time it ran.
class EnsureFieldStep : public PyroMicrosolverStep {
public:
    EnsureFieldStep(PyroResidentField resident,
                    std::shared_ptr<int> runsWithoutField)
        : _resident(std::move(resident))
        , _runsWithoutField(std::move(runsWithoutField))
    {
    }

    std::vector<PyroResidentField> residentFields() const override { return { _resident }; }

    bool gpuRuns(std::string* /*why*/) const override { return true; }

    void applyCpu(SparseTileField& field,
                  const PyroSubstep& /*sub*/) const override
    {
        check(field);
    }

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& /*recorder*/,
                             const SparseTileField& field,
                             SparseTileFieldGpu& /*device*/,
                             const PyroSubstep& /*sub*/) const override
    {
        check(field);

        return {};
    }
#endif

private:
    void check(const SparseTileField& field) const
    {
        const bool scalar = _resident.type == PyroResidentField::Type::eScalar;
        const int index = scalar ? field.scalarFieldIndex(_resident.name) : field.vectorFieldIndex(_resident.name);
        if ((index < 0) && _runsWithoutField) {
            ++*_runsWithoutField;
        }
    }

    PyroResidentField _resident;
    std::shared_ptr<int> _runsWithoutField;
};

// Counts its runs, on either path, and changes nothing.
class CountingStep : public PyroMicrosolverStep {
public:
    explicit CountingStep(std::shared_ptr<int> runs)
        : _runs(std::move(runs))
    {
    }

    bool gpuRuns(std::string* /*why*/) const override { return true; }

    void applyCpu(SparseTileField& /*field*/,
                  const PyroSubstep& /*sub*/) const override
    {
        ++*_runs;
    }

#ifdef NATRON_HAVE_GPU
    gpu::GpuStatus recordGpu(PyroMicrosolverGpu& /*recorder*/,
                             const SparseTileField& /*field*/,
                             SparseTileFieldGpu& /*device*/,
                             const PyroSubstep& /*sub*/) const override
    {
        ++*_runs;

        return {};
    }
#endif

private:
    std::shared_ptr<int> _runs;
};

// A dense 2x2x2-tile box around the origin, so the tiles never change between substeps.
PyroStepSettings
boxSettings()
{
    PyroStepSettings s;
    s.bounds.limitMaximumSize = true;
    s.bounds.dense = true;
    s.bounds.size = { 1.6, 1.6, 1.6 };
    s.bounds.center = { 0., 0., 0. };
    s.maxSubsteps = 1;

    return s;
}

std::vector<SparseTileCoord>
tileBox(int lo,
        int hi)
{
    std::vector<SparseTileCoord> coords;
    for (int x = lo; x < hi; ++x) {
        for (int y = lo; y < hi; ++y) {
            for (int z = lo; z < hi; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }

    return coords;
}

SparseTileField
emptyBox()
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(tileBox(-1, 1));

    return field;
}

// Smooth density and temperature and a swirling velocity over 3x3x3 tiles.
SparseTileField
patternedField()
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(tileBox(0, 3));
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

PyroSubstep
oneSubstep()
{
    PyroSubstep sub;
    sub.frame = 1;
    sub.dt = kDt;

    return sub;
}

// The largest difference between the values of two fields of the same topology and fields.
double
worstDifference(const SparseTileField& a,
                const SparseTileField& b)
{
    double worst = 0.;
    EXPECT_EQ(a.tileCount(), b.tileCount());
    EXPECT_EQ(a.velocityTileCount(), b.velocityTileCount());
    EXPECT_EQ(a.scalarFieldCount(), b.scalarFieldCount());
    EXPECT_EQ(a.vectorFieldCount(), b.vectorFieldCount());
    if ((a.tileCount() != b.tileCount()) || (a.velocityTileCount() != b.velocityTileCount()) || (a.scalarFieldCount() != b.scalarFieldCount())
        || (a.vectorFieldCount() != b.vectorFieldCount())) {
        return 1e30;
    }
    const std::size_t voxels = a.tileCount() * kSparseTileVoxels;
    for (int f = 0; f < a.scalarFieldCount(); ++f) {
        for (std::size_t i = 0; i < voxels; ++i) {
            worst = std::max(worst, std::abs((double)a.scalarData(f)[i] - (double)b.scalarData(f)[i]));
        }
    }
    for (int f = 0; f < a.vectorFieldCount(); ++f) {
        for (std::size_t i = 0; i < voxels * 3; ++i) {
            worst = std::max(worst, std::abs((double)a.vectorData(f)[i] - (double)b.vectorData(f)[i]));
        }
    }
    const std::size_t faces = a.velocityTileCount() * kSparseTileVoxels;
    for (int axis = 0; axis < 3; ++axis) {
        for (std::size_t i = 0; i < faces; ++i) {
            worst = std::max(worst, std::abs((double)a.velocityData(axis)[i] - (double)b.velocityData(axis)[i]));
        }
    }

    return worst;
}

bool
bitIdentical(const SparseTileField& a,
             const SparseTileField& b)
{
    if ((a.tileCount() != b.tileCount()) || (a.velocityTileCount() != b.velocityTileCount()) || (a.scalarFieldCount() != b.scalarFieldCount())
        || (a.vectorFieldCount() != b.vectorFieldCount()) || (a.topology().coords() != b.topology().coords())) {
        return false;
    }
    const std::size_t voxels = a.tileCount() * kSparseTileVoxels;
    for (int f = 0; f < a.scalarFieldCount(); ++f) {
        if (std::memcmp(a.scalarData(f), b.scalarData(f), voxels * sizeof(float)) != 0) {
            return false;
        }
    }
    for (int f = 0; f < a.vectorFieldCount(); ++f) {
        if (std::memcmp(a.vectorData(f), b.vectorData(f), voxels * 3 * sizeof(float)) != 0) {
            return false;
        }
    }
    const std::size_t faces = a.velocityTileCount() * kSparseTileVoxels;
    for (int axis = 0; axis < 3; ++axis) {
        if (std::memcmp(a.velocityData(axis), b.velocityData(axis), faces * sizeof(float)) != 0) {
            return false;
        }
    }

    return true;
}

// The largest |div u| over the cells of [lo, hi)^3, per unit time.
double
maxDivergence(const SparseTileField& field,
              int lo,
              int hi)
{
    double worst = 0.;
    for (int i = lo; i < hi; ++i) {
        for (int j = lo; j < hi; ++j) {
            for (int k = lo; k < hi; ++k) {
                const double flux = (field.velocityValue(0, i + 1, j, k) - field.velocityValue(0, i, j, k))
                    + (field.velocityValue(1, i, j + 1, k) - field.velocityValue(1, i, j, k))
                    + (field.velocityValue(2, i, j, k + 1) - field.velocityValue(2, i, j, k));
                worst = std::max(worst, std::abs(flux / field.velocityVoxelSize()));
            }
        }
    }

    return worst;
}

std::pair<float, float>
densityRange(const SparseTileField& field)
{
    const int density = field.scalarFieldIndex(kPyroDensityField);
    const float* d = field.scalarData(density);
    const std::size_t voxels = field.tileCount() * kSparseTileVoxels;
    float lo = d[0];
    float hi = d[0];
    for (std::size_t i = 1; i < voxels; ++i) {
        lo = std::min(lo, d[i]);
        hi = std::max(hi, d[i]);
    }

    return { lo, hi };
}

SparseTileField
stepOnce(SparseTileField field,
         const PyroStepSettings& settings,
         const PyroStepHooks& hooks)
{
    PyroStepper stepper(std::move(field));
    std::string error;
    EXPECT_EQ(PyroStepResult::eOk, stepper.step(1, settings, hooks, NULL, &error)) << error;
    EXPECT_TRUE(stepper.syncHost(&error)) << error;

    return stepper.field();
}

#ifdef NATRON_HAVE_GPU
// Runs @p step on the host copy of @p field and on its upload, and returns the largest difference.
double
cpuGpuDifference(GpuParityRuntime& rt,
                 const PyroMicrosolverStep& step)
{
    SparseTileField cpu = patternedField();
    SparseTileField gpu = patternedField();
    const std::vector<PyroResidentField> resident = step.residentFields();
    for (const PyroResidentField& f : resident) {
        if (f.type == PyroResidentField::Type::eScalar) {
            if (cpu.scalarFieldIndex(f.name) < 0) {
                (void)cpu.addScalarField(f.name, f.defaultValue[0]);
                (void)gpu.addScalarField(f.name, f.defaultValue[0]);
            }
        } else if (cpu.vectorFieldIndex(f.name) < 0) {
            (void)cpu.addVectorField(f.name, f.defaultValue);
            (void)gpu.addVectorField(f.name, f.defaultValue);
        }
    }
    const PyroSubstep sub = oneSubstep();
    step.applyCpu(cpu, sub);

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

    return worstDifference(cpu, gpu);
}
#endif // NATRON_HAVE_GPU

} // namespace

TEST(PyroMicrosolverStep, StepOrderChangesTheResult)
{
    // Density starts at 0 and nothing moves, so only the steps change it. Adding then blurring
    // pulls the voxels at the edge of the box toward the background outside; blurring the zeros
    // then adding leaves every voxel at the constant.
    const PyroStepSettings settings = boxSettings();
    const float c = 0.5f;
    PyroStepHooks addThenBlur;
    addThenBlur.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<AddConstantStep>(kPyroDensityField, c), std::make_shared<BlurStep>(kPyroDensityField, 2.) });
    PyroStepHooks blurThenAdd;
    blurThenAdd.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<BlurStep>(kPyroDensityField, 2.), std::make_shared<AddConstantStep>(kPyroDensityField, c) });

    const std::pair<float, float> blurred = densityRange(stepOnce(emptyBox(), settings, addThenBlur));
    EXPECT_NEAR(c, blurred.second, 1e-6);
    EXPECT_LT(blurred.first, 0.7f * c);

    const std::pair<float, float> added = densityRange(stepOnce(emptyBox(), settings, blurThenAdd));
    EXPECT_EQ(c, added.first);
    EXPECT_EQ(c, added.second);
}

TEST(PyroMicrosolverStep, AnEmptyListIsBitIdenticalToNoSlot)
{
    PyroStepSettings settings = boxSettings();
    settings.maxSubsteps = 3;
    PyroStepHooks none;
    PyroStepHooks empty;
    empty.makeMicrosolvers = fixedMicrosolvers({});

    PyroStepper a(patternedField());
    PyroStepper b(patternedField());
    for (int frame = 1; frame <= 3; ++frame) {
        std::string error;
        ASSERT_EQ(PyroStepResult::eOk, a.step(frame, settings, none, NULL, &error)) << error;
        ASSERT_EQ(PyroStepResult::eOk, b.step(frame, settings, empty, NULL, &error)) << error;
    }
    EXPECT_TRUE(bitIdentical(a.field(), b.field()));

    // A step that changes nothing leaves the solve as it was too.
    PyroStepHooks noOp;
    noOp.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<CountingStep>(std::make_shared<int>(0)) });
    PyroStepper c(patternedField());
    for (int frame = 1; frame <= 3; ++frame) {
        std::string error;
        ASSERT_EQ(PyroStepResult::eOk, c.step(frame, settings, noOp, NULL, &error)) << error;
    }
    EXPECT_TRUE(bitIdentical(a.field(), c.field()));
}

TEST(PyroMicrosolverStep, ANewFieldExistsAtItsDefaultBeforeTheStepRuns)
{
    PyroResidentField scalar;
    scalar.name = "fuel";
    scalar.defaultValue = { 0.25f, 0.f, 0.f };
    PyroResidentField vector;
    vector.name = "guide";
    vector.type = PyroResidentField::Type::eVector;
    vector.defaultValue = { 1.f, -2.f, 3.f };
    const std::shared_ptr<int> missing = std::make_shared<int>(0);
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<EnsureFieldStep>(scalar, missing), std::make_shared<EnsureFieldStep>(vector, missing) });

    const SparseTileField out = stepOnce(emptyBox(), boxSettings(), hooks);
    EXPECT_EQ(0, *missing);
    const int fuel = out.scalarFieldIndex("fuel");
    ASSERT_GE(fuel, 0);
    EXPECT_EQ(0.25f, out.scalarBackground(fuel));
    const std::size_t voxels = out.tileCount() * kSparseTileVoxels;
    ASSERT_GT(voxels, 0u);
    for (std::size_t i = 0; i < voxels; ++i) {
        ASSERT_EQ(0.25f, out.scalarData(fuel)[i]) << i;
    }
    const int guide = out.vectorFieldIndex("guide");
    ASSERT_GE(guide, 0);
    EXPECT_TRUE(out.vectorBackground(guide) == vector.defaultValue);
    for (std::size_t i = 0; i < voxels; ++i) {
        ASSERT_EQ(1.f, out.vectorData(guide)[i * 3]) << i;
        ASSERT_EQ(-2.f, out.vectorData(guide)[i * 3 + 1]) << i;
        ASSERT_EQ(3.f, out.vectorData(guide)[i * 3 + 2]) << i;
    }
}

TEST(PyroMicrosolverStep, TheVelocityBackgroundIsZeroOnceNoStepSetsIt)
{
    PyroWindSettings wind;
    wind.windSpeed = 2.;
    PyroStepHooks windy;
    windy.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<PyroWindStep>(wind) });
    const PyroStepSettings settings = boxSettings();
    PyroStepper stepper(patternedField());
    std::string error;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, settings, windy, NULL, &error)) << error;
    EXPECT_FLOAT_EQ(2.f, stepper.field().velocityBackground()[0]);

    ASSERT_EQ(PyroStepResult::eOk, stepper.step(2, settings, PyroStepHooks(), NULL, &error)) << error;
    const SparseTileVec3f calm = stepper.field().velocityBackground();
    EXPECT_EQ(0.f, calm[0]);
    EXPECT_EQ(0.f, calm[1]);
    EXPECT_EQ(0.f, calm[2]);

    ASSERT_EQ(PyroStepResult::eOk, stepper.step(3, settings, windy, NULL, &error)) << error;
    ASSERT_FLOAT_EQ(2.f, stepper.field().velocityBackground()[0]);
    wind.windSpeed = 0.;
    windy.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<PyroWindStep>(wind) });
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(4, settings, windy, NULL, &error)) << error;
    EXPECT_EQ(0.f, stepper.field().velocityBackground()[0]);
}

TEST(PyroMicrosolverStep, AFieldAskedForAsBothKindsFailsTheFrame)
{
    PyroResidentField scalar;
    scalar.name = "fuel";
    PyroResidentField vector = scalar;
    vector.type = PyroResidentField::Type::eVector;
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<EnsureFieldStep>(scalar, nullptr), std::make_shared<EnsureFieldStep>(vector, nullptr) });
    PyroStepper stepper(emptyBox());
    std::string error;
    EXPECT_EQ(PyroStepResult::eFailed, stepper.step(1, boxSettings(), hooks, NULL, &error));
    EXPECT_NE(std::string::npos, error.find("fuel")) << error;
}

TEST(PyroMicrosolverStep, AnAbortBetweenStepsKeepsTheSubstepCountConsistent)
{
    // Three steps per substep: the abort turns on after the first step of the second substep, so
    // the stop lands between steps, and that substep counts as run.
    PyroStepSettings settings = boxSettings();
    settings.maxSubsteps = 3;
    settings.fixedSubsteps = true;
    const std::shared_ptr<int> runs = std::make_shared<int>(0);
    PyroStepHooks hooks;
    const PyroMicrosolverStepConstPtr counting = std::make_shared<CountingStep>(runs);
    hooks.makeMicrosolvers = fixedMicrosolvers({ counting, counting, counting });
    hooks.aborted = [runs]() {
        return *runs >= 4;
    };

    PyroStepper stepper(patternedField());
    PyroStepStats stats;
    std::string error;
    EXPECT_EQ(PyroStepResult::eAborted, stepper.step(1, settings, hooks, &stats, &error)) << error;
    EXPECT_EQ(4, *runs);
    EXPECT_EQ(2, stats.substeps);
}

TEST(PyroMicrosolverStep, TheProjectionRemovesTheVelocityStepsDivergence)
{
    const std::shared_ptr<const PyroMicrosolverStep> push = std::make_shared<AddVelocityStep>(0, 0.1f, 0.05f);
    EXPECT_TRUE(push->writesVelocity());

    SparseTileField pushed = emptyBox();
    push->applyCpu(pushed, oneSubstep());
    EXPECT_GT(maxDivergence(pushed, -7, 7), 0.4);

    PyroStepHooks hooks;
    hooks.makeMicrosolvers = fixedMicrosolvers({ push });
    const SparseTileField out = stepOnce(emptyBox(), boxSettings(), hooks);
    double moved = 0.;
    for (int i = -4; i < 4; ++i) {
        moved = std::max(moved, std::abs((double)out.velocityValue(0, i, 0, 0)));
    }
    EXPECT_GT(moved, 0.01);
    EXPECT_LT(maxDivergence(out, -7, 7), 1e-3);
}

TEST(PyroMicrosolverStep, GpuMatchesCpuPerStep)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRampRuntime(rt)) {
        return;
    }
    PyroResidentField fuel;
    fuel.name = "fuel";
    fuel.defaultValue = { 0.25f, 0.f, 0.f };

    EXPECT_LT(cpuGpuDifference(*rt, AddConstantStep(kPyroDensityField, 0.375f)), 1e-5);
    EXPECT_LT(cpuGpuDifference(*rt, BlurStep(kPyroDensityField, 1.5)), 1e-5);
    EXPECT_LT(cpuGpuDifference(*rt, AddVelocityStep(1, 0.2f, -0.03f)), 1e-5);
    EXPECT_LT(cpuGpuDifference(*rt, EnsureFieldStep(fuel, nullptr)), 1e-5);
#endif
}

TEST(PyroMicrosolverStep, TheStepperRunsTheSlotOnTheGpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRampRuntime(rt)) {
        return;
    }
    // Nothing moves, so the advection and the projection leave the density alone on both paths
    // and only the steps change it.
    PyroResidentField fuel;
    fuel.name = "fuel";
    fuel.defaultValue = { 0.25f, 0.f, 0.f };
    const std::shared_ptr<int> missing = std::make_shared<int>(0);
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<EnsureFieldStep>(fuel, missing), std::make_shared<AddConstantStep>(kPyroDensityField, 0.5f),
                                                 std::make_shared<BlurStep>(kPyroDensityField, 2.) });
    PyroStepSettings settings = boxSettings();
    settings.maxSubsteps = 2;
    settings.fixedSubsteps = true;

    PyroStepper cpu(emptyBox());
    PyroStepper gpu(emptyBox());
    gpu.setGpu(&rt->runtime());
    for (int frame = 1; frame <= 2; ++frame) {
        std::string error;
        PyroStepStats stats;
        ASSERT_EQ(PyroStepResult::eOk, cpu.step(frame, settings, hooks, NULL, &error)) << error;
        ASSERT_EQ(PyroStepResult::eOk, gpu.step(frame, settings, hooks, &stats, &error)) << error;
        EXPECT_TRUE(stats.cpuReason.empty()) << stats.cpuReason;
    }
    std::string error;
    ASSERT_TRUE(gpu.syncHost(&error)) << error;
    EXPECT_EQ(0, *missing);
    ASSERT_GE(gpu.field().scalarFieldIndex("fuel"), 0);
    EXPECT_LT(worstDifference(cpu.field(), gpu.field()), 1e-5);
#endif
}

TEST(PyroMicrosolverStep, TheGpuProjectionRemovesTheVelocityStepsDivergence)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRampRuntime(rt)) {
        return;
    }
    // A slot recorded after the projection, or without a barrier before it, leaves the step's
    // divergence in the field.
    PyroStepSettings settings = boxSettings();
    settings.project.pressure.tolerance = 1e-6;
    settings.project.pressure.maxIterations = 200;
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<AddVelocityStep>(0, 0.1f, 0.05f) });

    PyroStepper cpu(emptyBox());
    PyroStepper gpu(emptyBox());
    gpu.setGpu(&rt->runtime());
    std::string error;
    PyroStepStats stats;
    ASSERT_EQ(PyroStepResult::eOk, cpu.step(1, settings, hooks, NULL, &error)) << error;
    ASSERT_EQ(PyroStepResult::eOk, gpu.step(1, settings, hooks, &stats, &error)) << error;
    EXPECT_TRUE(stats.cpuReason.empty()) << stats.cpuReason;
    ASSERT_TRUE(gpu.syncHost(&error)) << error;
    EXPECT_TRUE(gpu.usesGpu());

    const SparseTileField& out = gpu.field();
    double moved = 0.;
    for (int i = -4; i < 4; ++i) {
        moved = std::max(moved, std::abs((double)out.velocityValue(0, i, 0, 0)));
    }
    EXPECT_GT(moved, 0.01);
    EXPECT_LT(maxDivergence(out, -7, 7), 1e-3);
    EXPECT_LT(worstDifference(cpu.field(), out), 1e-3);
#endif
}

TEST(PyroMicrosolverStep, AStepWithoutAGpuFormSolvesTheFrameOnTheCpu)
{
    const std::vector<PyroMicrosolverStepConstPtr> steps = { std::make_shared<AddConstantStep>(kPyroDensityField, 1.f), std::make_shared<CpuOnlyStep>() };
    std::string why;
    EXPECT_FALSE(pyroMicrosolversRunOnGpu(steps, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_TRUE(pyroMicrosolversRunOnGpu(std::vector<PyroMicrosolverStepConstPtr>(), &why));

#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRampRuntime(rt)) {
        return;
    }
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = fixedMicrosolvers(steps);
    const PyroStepSettings settings = boxSettings();
    PyroStepper cpu(patternedField());
    PyroStepper gpu(patternedField());
    gpu.setGpu(&rt->runtime());
    std::string error;
    PyroStepStats stats;
    ASSERT_EQ(PyroStepResult::eOk, cpu.step(1, settings, hooks, NULL, &error)) << error;
    ASSERT_EQ(PyroStepResult::eOk, gpu.step(1, settings, hooks, &stats, &error)) << error;
    EXPECT_EQ(why, stats.cpuReason);
    ASSERT_TRUE(gpu.syncHost(&error)) << error;
    EXPECT_TRUE(bitIdentical(cpu.field(), gpu.field()));
#endif
}

TEST(PyroMicrosolverStep, ARefusalWithoutAReasonStillNamesTheStep)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRampRuntime(rt)) {
        return;
    }
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<AddConstantStep>(kPyroDensityField, 1.f), std::make_shared<SilentCpuOnlyStep>() });
    PyroStepper stepper(patternedField());
    stepper.setGpu(&rt->runtime());
    std::string error;
    PyroStepStats stats;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, boxSettings(), hooks, &stats, &error)) << error;
    EXPECT_EQ(1, stats.cpuMicrosolver);
    EXPECT_TRUE(stats.cpuReason.empty()) << stats.cpuReason;
#endif
}

#ifdef NATRON_HAVE_GPU
namespace {

// A force from a side input whose upload the device refuses with `kind`.
class FaultyUploadStep : public PyroFieldForceStep {
public:
    FaultyUploadStep(PyroSideInputTilesConstPtr volumes,
                     gpu::GpuFaultPlan::Kind kind)
        : PyroFieldForceStep(PyroFieldForceSettings(), std::move(volumes))
        , _kind(kind)
    {
    }

    gpu::GpuStatus uploadSideInputs(gpu::GpuRuntime& runtime,
                                    const SparseTileField& field) const override
    {
        runtime.device().injectFault(_kind, 1);
        const gpu::GpuStatus status = PyroFieldForceStep::uploadSideInputs(runtime, field);
        runtime.device().injectFault(gpu::GpuFaultPlan::Kind::Off, 0);

        return status;
    }

private:
    gpu::GpuFaultPlan::Kind _kind;
};

PyroSideInputTilesConstPtr
upwardForce()
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    (void)field.addVectorField("force", { 0.f, 5.f, 0.f });
    field.setActiveTiles(tileBox(0, 3));

    return std::make_shared<const PyroSideInputTiles>(GeoDetailConstPtr(), std::move(field));
}

} // namespace
#endif

TEST(PyroMicrosolverStep, ASideInputTheDeviceCannotHoldSolvesOnlyItsFrameOnTheCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRampRuntime(rt)) {
        return;
    }
    const PyroMicrosolverStepConstPtr first = std::make_shared<AddVelocityStep>(1, 0.1f, 0.f);
    const PyroMicrosolverStepConstPtr refused = std::make_shared<FaultyUploadStep>(upwardForce(), gpu::GpuFaultPlan::Kind::OutOfMemory);
    const PyroMicrosolverStepConstPtr accepted = std::make_shared<PyroFieldForceStep>(PyroFieldForceSettings(), upwardForce());
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = [&](const SparseTileField& /*field*/,
                                 const PyroSubstep& sub) {
        return std::vector<PyroMicrosolverStepConstPtr> { first, (sub.frame == 1) ? refused : accepted };
    };
    const PyroStepSettings settings = boxSettings();
    PyroStepper cpu(patternedField());
    PyroStepper gpu(patternedField());
    gpu.setGpu(&rt->runtime());
    std::string error;
    PyroStepStats stats;
    ASSERT_EQ(PyroStepResult::eOk, cpu.step(1, settings, hooks, NULL, &error)) << error;
    ASSERT_EQ(PyroStepResult::eOk, gpu.step(1, settings, hooks, &stats, &error)) << error;
    EXPECT_EQ(1, stats.cpuMicrosolver);
    EXPECT_NE(std::string::npos, stats.cpuReason.find("GPU memory")) << stats.cpuReason;
    ASSERT_TRUE(gpu.syncHost(&error)) << error;
    EXPECT_TRUE(bitIdentical(cpu.field(), gpu.field()));

    ASSERT_EQ(PyroStepResult::eOk, gpu.step(2, settings, hooks, &stats, &error)) << error;
    EXPECT_EQ(-1, stats.cpuMicrosolver) << stats.cpuReason;
#endif
}

TEST(PyroMicrosolverStep, ADeviceLostWhileCopyingASideInputFailsTheFrame)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRampRuntime(rt)) {
        return;
    }
    PyroStepHooks hooks;
    hooks.makeMicrosolvers = fixedMicrosolvers({ std::make_shared<FaultyUploadStep>(upwardForce(), gpu::GpuFaultPlan::Kind::DeviceLost) });
    PyroStepper stepper(patternedField());
    stepper.setGpu(&rt->runtime());
    std::string error;
    EXPECT_EQ(PyroStepResult::eFailed, stepper.step(1, boxSettings(), hooks, NULL, &error));
    EXPECT_NE(std::string::npos, error.find("side input")) << error;
#endif
}

TEST(PyroSimulationClock, AnAnimatedTimeScaleAddsUpEachFrameOnce)
{
    const double fps = 24.;
    // Time Scale 1 up to frame 4, then 0.25.
    const auto secondsPerFrameAt = [fps](int frame) {
        return ((frame <= 4) ? 1. : 0.25) / fps;
    };
    PyroSimulationClock walked;
    std::vector<PyroFrameClock> clocks;
    for (int frame = 1; frame <= 8; ++frame) {
        clocks.push_back(walked.at(frame, secondsPerFrameAt));
    }
    double sum = 0.;
    for (int frame = 1; frame <= 8; ++frame) {
        const PyroFrameClock& clock = clocks[(std::size_t)(frame - 1)];
        EXPECT_EQ(frame, clock.frame);
        EXPECT_EQ(secondsPerFrameAt(frame), clock.secondsPerFrame);
        EXPECT_EQ(frame <= 4, clock.uniform) << frame;
        EXPECT_NEAR(sum, pyroFrameClockSeconds(clock, (double)(frame - 1)), 1e-12) << frame;
        EXPECT_NEAR(sum + 0.5 * clock.secondsPerFrame, pyroFrameClockSeconds(clock, (double)(frame - 1) + 0.5), 1e-12) << frame;
        sum += clock.secondsPerFrame;
        EXPECT_NEAR(sum, pyroFrameClockSeconds(clock, (double)frame), 1e-12) << frame;
    }
    // Slowing down from frame 5 on leaves the time already simulated alone.
    EXPECT_NEAR(4. / fps, pyroFrameClockSeconds(clocks[4], 4.), 1e-12);
    EXPECT_GT(pyroFrameClockSeconds(clocks[4], 4.5), pyroFrameClockSeconds(clocks[3], 4.));

    // A solve going on from frame 6, or asking for frames out of order, sees the very same times.
    PyroSimulationClock resumed;
    const PyroFrameClock fromSix = resumed.at(6, secondsPerFrameAt);
    EXPECT_EQ(clocks[5].startSeconds, fromSix.startSeconds);
    EXPECT_EQ(pyroFrameClockSeconds(clocks[5], 5.5), pyroFrameClockSeconds(fromSix, 5.5));
    const PyroFrameClock backToTwo = resumed.at(2, secondsPerFrameAt);
    EXPECT_EQ(pyroFrameClockSeconds(clocks[1], 1.5), pyroFrameClockSeconds(backToTwo, 1.5));
    const PyroFrameClock onToEight = resumed.at(8, secondsPerFrameAt);
    EXPECT_EQ(clocks[7].startSeconds, onToEight.startSeconds);
}

TEST(PyroSimulationClock, AConstantTimeScaleGivesTheProductOfFrameAndLength)
{
    const double secondsPerFrame = 0.7 / 24.;
    const auto constant = [secondsPerFrame](int) {
        return secondsPerFrame;
    };
    PyroSimulationClock clock;
    for (int frame : { 1, 2, 7, 31, 120 }) {
        const PyroFrameClock at = clock.at(frame, constant);
        EXPECT_TRUE(at.uniform) << frame;
        const double substepTime = (double)(frame - 1) + 0.25;
        EXPECT_EQ(substepTime * secondsPerFrame, pyroFrameClockSeconds(at, substepTime)) << frame;
    }
    for (int frame : { 0, -3 }) {
        const PyroFrameClock at = clock.at(frame, constant);
        EXPECT_TRUE(at.uniform) << frame;
        const double substepTime = (double)(frame - 1) + 0.5;
        EXPECT_EQ(substepTime * secondsPerFrame, pyroFrameClockSeconds(at, substepTime)) << frame;
    }

    const auto faster = [secondsPerFrame](int frame) {
        return (frame < -1) ? 2. * secondsPerFrame : secondsPerFrame;
    };
    PyroSimulationClock before;
    const PyroFrameClock atMinusThree = before.at(-3, faster);
    EXPECT_FALSE(atMinusThree.uniform);
    // Frames -3 and -2 last twice as long as frames -1 and 0, and the time is 0 at the start of frame 1.
    EXPECT_NEAR(-6. * secondsPerFrame, pyroFrameClockSeconds(atMinusThree, -4.), 1e-12);
    EXPECT_NEAR(-5. * secondsPerFrame, pyroFrameClockSeconds(atMinusThree, -3.5), 1e-12);
}
