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
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroDiffuse.h"
#include "Engine/Geo/Pyro/PyroDissipate.h"
#include "Engine/Geo/Pyro/PyroFields.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroPressure.h"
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
// Single precision passes against a double precision reference.
constexpr double kReferenceTolerance = 2e-6;
constexpr double kStep = 1. / 24.;
constexpr int kTiles = 3;
constexpr int kN = kTiles * kSparseTileDim;
constexpr const char* kControl = "control";
constexpr const char* kColorField = "Cd";
constexpr const char* kAlphaField = "alpha";

} // namespace

class PyroFieldPasses : public ::testing::Test {
protected:
    static float wave(int i,
                      int j,
                      int k,
                      double phase)
    {
        return (float)(0.5 + 0.5 * std::sin(0.31 * i + 0.17 * j - 0.23 * k + phase));
    }

    static SparseTileField makeField()
    {
        SparseTileField field = pyroMakeField(kVoxel, 1.);
        std::vector<SparseTileCoord> coords;
        for (int x = 0; x < kTiles; ++x) {
            for (int y = 0; y < kTiles; ++y) {
                for (int z = 0; z < kTiles; ++z) {
                    coords.push_back({ x, y, z });
                }
            }
        }
        field.setActiveTiles(coords);
        const int density = field.scalarFieldIndex(kPyroDensityField);
        const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
        const int flame = field.addScalarField(kPyroFlameField, 0.f);
        const int control = field.addScalarField(kControl, 0.f);
        const int alpha = field.addScalarField(kAlphaField, 0.f);
        const int color = field.addVectorField(kColorField, { 1.f, 1.f, 1.f });
        for (int i = 0; i < kN; ++i) {
            for (int j = 0; j < kN; ++j) {
                for (int k = 0; k < kN; ++k) {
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
    }

    // Absolute up to 1 and relative above; 1e30 when a field of one is missing from the other.
    static double worstDifference(const SparseTileField& a,
                                  const SparseTileField& b)
    {
        double worst = 0.;
        const std::size_t voxels = a.tileCount() * kSparseTileVoxels;
        if (b.tileCount() != a.tileCount()) {
            return 1e30;
        }
        const auto compare = [&worst](const float* x, const float* y, std::size_t count) {
            for (std::size_t at = 0; at < count; ++at) {
                const double scale = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1. });
                worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / scale);
            }
        };
        if ((a.scalarFieldCount() != b.scalarFieldCount()) || (a.vectorFieldCount() != b.vectorFieldCount())) {
            return 1e30;
        }
        for (int f = 0; f < a.scalarFieldCount(); ++f) {
            const int other = b.scalarFieldIndex(a.scalarFieldName(f));
            if (other < 0) {
                return 1e30;
            }
            compare(a.scalarData(f), b.scalarData(other), voxels);
        }
        for (int f = 0; f < a.vectorFieldCount(); ++f) {
            const int other = b.vectorFieldIndex(a.vectorFieldName(f));
            if (other < 0) {
                return 1e30;
            }
            compare(a.vectorData(f), b.vectorData(other), voxels * 3);
        }

        return worst;
    }

    static PyroSubstep substep(double dt)
    {
        PyroSubstep sub;
        sub.dt = dt;

        return sub;
    }

    // The stepper adds a step's fields before running it.
    static void runCpu(const std::shared_ptr<const PyroMicrosolverStep>& step,
                       SparseTileField& field,
                       double dt)
    {
        pyroAddMicrosolverFields(field, { step });
        step->applyCpu(field, substep(dt));
    }

#ifdef NATRON_HAVE_GPU
    using GpuPass = std::function<gpu::GpuStatus(std::unique_ptr<gpu::GpuRecordContext>&, SparseTileFieldGpu&)>;

    // Uploads @p field, records and submits @p pass on it, and reads the result back.
    static bool runGpuPass(GpuParityRuntime& rt,
                           SparseTileField& field,
                           const GpuPass& pass)
    {
        gpu::GpuRuntime& vk = rt.runtime();
        SparseTileFieldGpu device;
        gpu::GpuStatus s = device.upload(vk, field);
        EXPECT_TRUE(bool(s)) << s.message;
        std::unique_ptr<gpu::GpuRecordContext> context;
        if (s) {
            s = vk.newRecordContext(context);
            EXPECT_TRUE(bool(s)) << s.message;
        }
        if (s) {
            s = pass(context, device);
            EXPECT_TRUE(bool(s)) << s.message;
        }
        if (s) {
            s = context->submitAndWait();
            EXPECT_TRUE(bool(s)) << s.message;
        }
        if (s) {
            s = device.download(vk, field);
            EXPECT_TRUE(bool(s)) << s.message;
        }
        device.release();

        return bool(s);
    }

    static bool runGpu(GpuParityRuntime& rt,
                       const std::shared_ptr<const PyroMicrosolverStep>& step,
                       SparseTileField& field,
                       double dt)
    {
        pyroAddMicrosolverFields(field, { step });

        return runGpuPass(rt, field, [&](std::unique_ptr<gpu::GpuRecordContext>& context, SparseTileFieldGpu& device) {
            PyroMicrosolverGpu recorder(rt.runtime(), context, std::function<bool()>());

            return step->recordGpu(recorder, field, device, substep(dt));
        });
    }

    static double cpuGpuDifference(GpuParityRuntime& rt,
                                   const std::shared_ptr<const PyroMicrosolverStep>& step)
    {
        SparseTileField cpu = makeField();
        SparseTileField gpu = makeField();
        runCpu(step, cpu, kStep);
        if (!runGpu(rt, step, gpu, kStep)) {
            return 1e30;
        }

        return worstDifference(cpu, gpu);
    }
#endif
};

namespace {

// The reference the passes are held to: the documented formulas in double precision, voxel by voxel.
double
expectedWeight(const PyroRemapSettings& s,
               double value)
{
    const double low = s.range[0];
    const double high = s.range[1];
    const double t = (high > low) ? std::clamp((value - low) / (high - low), 0., 1.) : ((value >= low) ? 1. : 0.);
    if (!s.remap || s.ramp.empty()) {
        return t;
    }
    const double at = t * (double)(s.ramp.size() - 1);
    const std::size_t below = std::min((std::size_t)at, s.ramp.size() - 2);
    const double f = at - (double)below;

    return s.ramp[below] * (1. - f) + s.ramp[below + 1] * f;
}

// 1 without a scalar control field.
double
expectedControl(const SparseTileField& field,
                const PyroControlSettings& c,
                std::size_t i)
{
    const int index = c.use ? field.scalarFieldIndex(c.field) : -1;

    return (index >= 0) ? expectedWeight(c.remap, field.scalarData(index)[i]) : 1.;
}

void
expectCombustion(SparseTileField& field,
                 double dt,
                 const PyroCombustionPassSettings& s)
{
    float* density = field.scalarData(field.scalarFieldIndex(kPyroDensityField));
    float* temperature = field.scalarData(field.scalarFieldIndex(kPyroTemperatureField));
    float* flame = field.scalarData(field.scalarFieldIndex(kPyroFlameField));
    std::vector<float> goal(field.tileCount() * kSparseTileVoxels);
    for (std::size_t i = 0; i < goal.size(); ++i) {
        const double densityWeight = expectedControl(field, s.densityControl, i);
        const double temperatureWeight = expectedControl(field, s.temperatureControl, i);
        const double expansionWeight = expectedControl(field, s.flame.expansionControl, i);
        const double fuel = flame[i];
        goal[i] = (float)(s.flame.expansionRate * expectedWeight(s.flame.expansionFlame, fuel) * expansionWeight);
        if (s.emitDensity) {
            const double emitted = s.densityScale * expectedWeight(s.densityFlame, fuel) * densityWeight;
            density[i] = (float)((s.densityOperation == PyroDensityEmission::eMax) ? std::max((double)density[i], emitted) : density[i] + emitted * dt);
        }
        if (s.emitTemperature) {
            const double emitted = s.temperatureScale * expectedWeight(s.temperatureFlame, fuel) * temperatureWeight;
            if (s.temperatureOperation == PyroTemperatureEmission::eAdd) {
                temperature[i] = (float)(temperature[i] + emitted * dt);
            } else if (emitted > temperature[i]) {
                temperature[i] = (float)(emitted + (temperature[i] - emitted) * std::exp(-s.temperatureStrength * dt));
            }
        }
        if (s.flame.createFlame) {
            flame[i] = (float)std::max(0., fuel - dt / s.flame.flameLifespan);
        }
    }
    if (s.flame.addExpansion) {
        std::copy(goal.begin(), goal.end(), field.scalarData(field.addScalarField(kPyroDivergenceField, 0.f)));
    }
}

// The bound weight of the voxels at @p index along the bound's axis, from the world coordinate of their centre.
double
expectedBoundWeight(const SparseTileField& field,
                    const PyroBoundSettings& bound,
                    int index)
{
    SparseTileVec3d at = { 0., 0., 0. };
    at[static_cast<std::size_t>(bound.axis)] = (double)index;
    PyroRemapSettings remap = bound.remap;
    remap.remap = true;

    return expectedWeight(remap, field.indexToWorld(at)[static_cast<std::size_t>(bound.axis)]);
}

void
expectDissipation(SparseTileField& field,
                  double dt,
                  const PyroDissipateField& f)
{
    const bool scalar = f.type == PyroResidentField::Type::eScalar;
    float* data = scalar ? field.scalarData(field.scalarFieldIndex(f.name)) : field.vectorData(field.vectorFieldIndex(f.name));
    const float* control = f.control.empty() ? nullptr : field.scalarData(field.scalarFieldIndex(f.control));
    const std::size_t stride = scalar ? 1 : 3;
    const std::vector<SparseTileCoord>& coords = field.topology().coords();
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        double weight = control ? expectedWeight(f.controlRemap, control[i]) : 1.;
        if (f.bound.use) {
            const std::size_t slot = i / kSparseTileVoxels;
            weight *= expectedBoundWeight(field, f.bound, pyroVoxelIndexAlongAxis(coords[slot], i - slot * kSparseTileVoxels, f.bound.axis));
        }
        for (std::size_t c = 0; c < stride; ++c) {
            const double target = f.target[c];
            double v = data[i * stride + c];
            if (f.amount > 0.) {
                if (f.mode == PyroDissipateField::Mode::eSubtract) {
                    const double distance = std::max(f.amount * weight * dt, 0.);
                    v = (v > target) ? std::max(v - distance, target) : std::min(v + distance, target);
                } else {
                    v = target + (v - target) * std::pow(1. - std::clamp(f.amount * weight, 0., 1.), dt);
                }
            }
            if (f.useTolerance && (std::abs(v - target) <= f.tolerance)) {
                v = target;
            }
            if (f.useMax) {
                v = std::min(v, f.max);
            }
            data[i * stride + c] = (float)v;
        }
    }
}

// Only the emission a test turns on runs.
PyroCombustionPassSettings
quietCombustion()
{
    PyroCombustionPassSettings s;
    s.emitDensity = false;

    return s;
}

PyroDissipateField
dissipateEntry(const std::string& name,
               double rate,
               const PyroControlSettings& control = PyroControlSettings())
{
    PyroDissipateField f;
    f.name = name;
    f.amount = rate;
    if (control.use) {
        f.control = control.field;
        f.controlRemap = control.remap;
    }

    return f;
}

PyroDissipateField
colourEntry(double rate,
            const PyroControlSettings& control)
{
    PyroDissipateField f = dissipateEntry(kColorField, rate, control);
    f.type = PyroResidentField::Type::eVector;
    f.target = { 0.9f, 0.8f, 0.7f };

    return f;
}

PyroDissipateField
alphaEntry(double rate,
           const PyroControlSettings& control)
{
    PyroDissipateField f = dissipateEntry(kAlphaField, rate, control);
    f.target = { 0.1f, 0.f, 0.f };

    return f;
}

PyroControlSettings
rampedControl()
{
    PyroControlSettings control;
    control.use = true;
    control.field = kControl;
    control.remap.range = { 0.2, 0.8 };
    control.remap.remap = true;
    std::vector<float> ramp(kPyroControlRampSamples);
    for (int i = 0; i < kPyroControlRampSamples; ++i) {
        const double x = (double)i / (double)(kPyroControlRampSamples - 1);
        ramp[static_cast<std::size_t>(i)] = (float)(x * x);
    }
    control.remap.ramp = ramp;

    return control;
}

PyroCombustionPassSettings
emissionSettings(PyroDensityEmission densityOperation,
                 PyroTemperatureEmission temperatureOperation)
{
    PyroCombustionPassSettings s;
    s.emitDensity = true;
    s.densityOperation = densityOperation;
    s.densityScale = 2.;
    s.densityFlame.range = { 0.1, 0.9 };
    s.emitTemperature = true;
    s.temperatureOperation = temperatureOperation;
    s.temperatureStrength = 3.;
    s.temperatureScale = 4.;
    s.temperatureFlame.remap = true;
    s.temperatureFlame.ramp = rampedControl().remap.ramp;
    s.flame.createFlame = true;
    s.flame.flameLifespan = 0.5;

    return s;
}

std::shared_ptr<const PyroMicrosolverStep>
combustionStep(const PyroCombustionPassSettings& settings)
{
    return std::make_shared<PyroCombustionStep>(settings);
}

// Every output a control can scale is on.
PyroCombustionPassSettings
controlledCombustion()
{
    PyroCombustionPassSettings s = emissionSettings(PyroDensityEmission::eAdd, PyroTemperatureEmission::eAdd);
    s.flame.addExpansion = true;
    s.flame.expansionRate = 2.;

    return s;
}

PyroControlSettings
linearControl()
{
    PyroControlSettings control;
    control.use = true;
    control.field = kControl;
    control.remap.range = { 0.25, 0.75 };

    return control;
}

PyroControlSettings
stepControl()
{
    PyroControlSettings control = linearControl();
    control.remap.range = { 0.5, 0.5 };

    return control;
}

constexpr int kControlledOutputs = 3;
constexpr const char* kControlledFields[kControlledOutputs] = { kPyroDensityField, kPyroTemperatureField, kPyroDivergenceField };
constexpr const char* kControlledNames[kControlledOutputs] = { "density emission", "temperature emission", "expansion" };

PyroControlSettings&
controlOf(PyroCombustionPassSettings& s,
          int output)
{
    if (output == 0) {
        return s.densityControl;
    }

    return (output == 1) ? s.temperatureControl : s.flame.expansionControl;
}

double
scalarDifference(const SparseTileField& a,
                 const SparseTileField& b,
                 const char* name)
{
    const float* x = a.scalarData(a.scalarFieldIndex(name));
    const float* y = b.scalarData(b.scalarFieldIndex(name));
    double worst = 0.;
    for (std::size_t i = 0; i < a.tileCount() * kSparseTileVoxels; ++i) {
        worst = std::max(worst, std::abs((double)x[i] - (double)y[i]));
    }

    return worst;
}

std::shared_ptr<const PyroMicrosolverStep>
dissipateStep(const PyroDissipateSettings& settings)
{
    return std::make_shared<PyroDissipateStep>(settings);
}

// A ramp of kPyroControlRampSamples samples, 0 over its lower half and 1 over its upper half.
std::vector<float>
stepRamp()
{
    std::vector<float> ramp(kPyroControlRampSamples, 0.f);
    std::fill(ramp.begin() + kPyroControlRampSamples / 2, ramp.end(), 1.f);

    return ramp;
}

PyroBoundSettings
boundAlong(int axis,
           double low,
           double high,
           std::vector<float> ramp = std::vector<float>())
{
    PyroBoundSettings b;
    b.use = true;
    b.axis = axis;
    b.remap.range = { low, high };
    b.remap.ramp = std::move(ramp);

    return b;
}

void
fillScalar(SparseTileField& field,
           const char* name,
           const std::function<float(int, int, int)>& value)
{
    const int index = field.scalarFieldIndex(name);
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                (void)field.setScalarValue(index, i, j, k, value(i, j, k));
            }
        }
    }
}

} // namespace

TEST_F(PyroFieldPasses, CombustionEmitsAndBurnsAsDocumented)
{
    const PyroDensityEmission densityOps[] = { PyroDensityEmission::eMax, PyroDensityEmission::eAdd };
    const PyroTemperatureEmission temperatureOps[] = { PyroTemperatureEmission::ePull, PyroTemperatureEmission::eAdd };
    for (PyroDensityEmission densityOp : densityOps) {
        for (PyroTemperatureEmission temperatureOp : temperatureOps) {
            const PyroCombustionPassSettings s = emissionSettings(densityOp, temperatureOp);
            SparseTileField expected = makeField();
            expectCombustion(expected, kStep, s);
            SparseTileField pass = makeField();
            runCpu(combustionStep(s), pass, kStep);
            EXPECT_LT(worstDifference(expected, pass), kReferenceTolerance) << int(densityOp) << " " << int(temperatureOp);
            EXPECT_GT(worstDifference(makeField(), pass), 1e-2);
        }
    }
}

TEST_F(PyroFieldPasses, EachCombustionFeatureWorksAlone)
{
    for (int feature = 0; feature < 3; ++feature) {
        PyroCombustionPassSettings s = quietCombustion();
        s.emitDensity = feature == 0;
        s.densityScale = 1.;
        s.densityFlame.range = { 0.1, 0.9 };
        s.emitTemperature = feature == 1;
        s.temperatureScale = 2.;
        s.flame.createFlame = feature == 2;
        s.flame.flameLifespan = 0.25;
        SparseTileField expected = makeField();
        expectCombustion(expected, kStep, s);
        SparseTileField pass = makeField();
        runCpu(combustionStep(s), pass, kStep);
        EXPECT_LT(worstDifference(expected, pass), kReferenceTolerance) << feature;
        EXPECT_GT(worstDifference(makeField(), pass), 1e-2) << feature;
    }
}

TEST_F(PyroFieldPasses, ExpansionReadsTheFlameBeforeItBurns)
{
    PyroCombustionPassSettings s = quietCombustion();
    s.flame.createFlame = true;
    s.flame.flameLifespan = 0.5;
    s.flame.addExpansion = true;
    s.flame.expansionRate = 3.;
    s.flame.expansionFlame.range = { 0.25, 0.75 };
    s.flame.expansionFlame.remap = true;
    s.flame.expansionFlame.ramp = rampedControl().remap.ramp;
    for (bool burns : { true, false }) {
        s.flame.createFlame = burns;
        SparseTileField expected = makeField();
        expectCombustion(expected, kStep, s);
        SparseTileField pass = makeField();
        runCpu(combustionStep(s), pass, kStep);
        EXPECT_LT(worstDifference(expected, pass), kReferenceTolerance) << burns;
    }
}

TEST_F(PyroFieldPasses, EachCombustionControlScalesOnlyItsOwnOutput)
{
    const PyroControlSettings controls[] = { linearControl(), rampedControl(), stepControl() };
    SparseTileField uncontrolled = makeField();
    runCpu(combustionStep(controlledCombustion()), uncontrolled, kStep);
    for (int output = 0; output < kControlledOutputs; ++output) {
        for (int kind = 0; kind < 3; ++kind) {
            PyroCombustionPassSettings s = controlledCombustion();
            controlOf(s, output) = controls[kind];
            SparseTileField expected = makeField();
            expectCombustion(expected, kStep, s);
            SparseTileField pass = makeField();
            runCpu(combustionStep(s), pass, kStep);
            EXPECT_LT(worstDifference(expected, pass), kReferenceTolerance) << output << " " << kind;
            for (int other = 0; other < kControlledOutputs; ++other) {
                const double d = scalarDifference(pass, uncontrolled, kControlledFields[other]);
                if (other == output) {
                    EXPECT_GT(d, 1e-3) << output << " " << kind;
                } else {
                    EXPECT_EQ(d, 0.) << output << " " << kind << " " << other;
                }
            }
        }
    }
}

TEST_F(PyroFieldPasses, AMissingCombustionControlRunsAtFullStrengthWithANote)
{
    SparseTileField uncontrolled = makeField();
    (void)pyroApplyCombustion(uncontrolled, kStep, controlledCombustion());
    for (const std::string& name : { std::string("missing"), std::string(kColorField), std::string() }) {
        for (int output = 0; output < kControlledOutputs; ++output) {
            PyroCombustionPassSettings s = controlledCombustion();
            controlOf(s, output) = linearControl();
            controlOf(s, output).field = name;
            SparseTileField field = makeField();
            const std::string note = pyroApplyCombustion(field, kStep, s);
            const std::string missing = name.empty() ? std::string("there is no control field") : "there is no scalar " + name + " field";
            EXPECT_NE(note.find(missing + ", so the " + kControlledNames[output] + " is not scaled"), std::string::npos) << note;
            EXPECT_EQ(worstDifference(field, uncontrolled), 0.) << name << " " << output;

            SparseTileField still = makeField();
            const std::string stillNote = pyroApplyCombustion(still, 0., s);
            const bool expands = (output == kControlledOutputs - 1);
            EXPECT_EQ(stillNote.find(missing + ", so the " + kControlledNames[output] + " is not scaled") != std::string::npos, expands) << stillNote;
        }
    }

    PyroCombustionPassSettings off = quietCombustion();
    off.flame.createFlame = true;
    for (int output = 0; output < kControlledOutputs; ++output) {
        controlOf(off, output) = linearControl();
        controlOf(off, output).field = "missing";
    }
    SparseTileField field = makeField();
    const std::string note = pyroApplyCombustion(field, kStep, off);
    EXPECT_EQ(note.find("not scaled"), std::string::npos) << note;
}

TEST_F(PyroFieldPasses, ACombustionControlReadsItsFieldBeforeThePassWrites)
{
    PyroCombustionPassSettings s = controlledCombustion();
    s.densityControl = linearControl();
    s.densityControl.field = kPyroDensityField;
    s.densityControl.remap.range = { 0.2, 1.2 };
    s.temperatureControl = stepControl();
    s.temperatureControl.field = kPyroTemperatureField;
    s.flame.expansionControl = linearControl();
    s.flame.expansionControl.field = kPyroFlameField;
    SparseTileField expected = makeField();
    expectCombustion(expected, kStep, s);
    SparseTileField pass = makeField();
    runCpu(combustionStep(s), pass, kStep);
    EXPECT_LT(worstDifference(expected, pass), kReferenceTolerance);

    const SparseTileField before = makeField();
    const double d0 = before.scalarValue(before.scalarFieldIndex(kPyroDensityField), 3, 4, 5);
    const double f0 = before.scalarValue(before.scalarFieldIndex(kPyroFlameField), 3, 4, 5);
    const double density = d0 + s.densityScale * expectedWeight(s.densityFlame, f0) * std::clamp(d0 - 0.2, 0., 1.) * kStep;
    EXPECT_NEAR(pass.scalarValue(pass.scalarFieldIndex(kPyroDensityField), 3, 4, 5), density, 1e-6);
    const double divergence = s.flame.expansionRate * f0 * std::clamp((f0 - 0.25) / 0.5, 0., 1.);
    EXPECT_NEAR(pass.scalarValue(pass.scalarFieldIndex(kPyroDivergenceField), 3, 4, 5), divergence, 1e-6);
}

TEST_F(PyroFieldPasses, DensityDissipatesAndClampsBelowTheThreshold)
{
    for (int variant = 0; variant < 3; ++variant) {
        PyroDissipateSettings d;
        d.fields.push_back(dissipateEntry(kPyroDensityField, (variant != 1) ? 0.6 : 0., (variant == 2) ? rampedControl() : PyroControlSettings()));
        d.clampBelow = variant != 0;
        d.clampThreshold = 0.5;
        SparseTileField expected = makeField();
        expectDissipation(expected, kStep, d.fields[0]);
        const int density = expected.scalarFieldIndex(kPyroDensityField);
        std::size_t clamped = 0;
        for (std::size_t i = 0; d.clampBelow && (i < expected.tileCount() * kSparseTileVoxels); ++i) {
            float& v = expected.scalarData(density)[i];
            if (v < 0.5f) {
                v = 0.f;
                ++clamped;
            }
        }
        EXPECT_EQ(clamped > 0, d.clampBelow);
        SparseTileField pass = makeField();
        runCpu(dissipateStep(d), pass, kStep);
        EXPECT_LT(worstDifference(expected, pass), kReferenceTolerance) << variant;
    }
}

TEST_F(PyroFieldPasses, AZeroControlRampKeepsTheFieldWhereTheControlIsLow)
{
    SparseTileField field = makeField();
    const int density = field.scalarFieldIndex(kPyroDensityField);
    const int control = field.scalarFieldIndex(kControl);
    std::fill(field.scalarData(density), field.scalarData(density) + field.tileCount() * kSparseTileVoxels, 1.f);
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                (void)field.setScalarValue(control, i, j, k, (i < kN / 2) ? 0.1f : 0.9f);
            }
        }
    }
    PyroControlSettings upperHalf;
    upperHalf.use = true;
    upperHalf.field = kControl;
    upperHalf.remap.remap = true;
    upperHalf.remap.ramp.assign(kPyroControlRampSamples, 0.f);
    std::fill(upperHalf.remap.ramp.begin() + kPyroControlRampSamples / 2, upperHalf.remap.ramp.end(), 1.f);
    PyroDissipateSettings d;
    d.fields.push_back(dissipateEntry(kPyroDensityField, 0.1, upperHalf));
    const std::shared_ptr<const PyroMicrosolverStep> step = dissipateStep(d);
    for (int n = 0; n < 24; ++n) {
        runCpu(step, field, kStep);
    }
    EXPECT_FLOAT_EQ(1.f, field.scalarValue(density, 2, 5, 7));
    EXPECT_NEAR(field.scalarValue(density, kN - 4, 5, 7), 0.9, 1e-4);
}

TEST_F(PyroFieldPasses, CoolingIsTemperatureDissipationTowardZero)
{
    for (double rate : { 0.15, 0.5, 0.9 }) {
        PyroDissipateSettings d;
        d.fields.push_back(dissipateEntry(kPyroTemperatureField, rate));
        SparseTileField pass = makeField();
        runCpu(dissipateStep(d), pass, 1.);
        const int temperature = pass.scalarFieldIndex(kPyroTemperatureField);
        for (int i = 0; i < kN; ++i) {
            EXPECT_NEAR(pass.scalarValue(temperature, i, 5, 9), (1. - rate) * wave(i, 5, 9, 2.), 1e-6) << rate << " " << i;
        }
    }
}

TEST_F(PyroFieldPasses, ColourDissipatesTowardItsTarget)
{
    for (bool onlyAlpha : { true, false }) {
        PyroDissipateSettings d;
        d.fields.push_back(alphaEntry(0.4, rampedControl()));
        if (!onlyAlpha) {
            d.fields.push_back(colourEntry(0.4, rampedControl()));
        }
        SparseTileField expected = makeField();
        for (const PyroDissipateField& f : d.fields) {
            expectDissipation(expected, kStep, f);
        }
        SparseTileField pass = makeField();
        runCpu(dissipateStep(d), pass, kStep);
        EXPECT_LT(worstDifference(expected, pass), kReferenceTolerance) << onlyAlpha;
        const int color = pass.vectorFieldIndex(kColorField);
        EXPECT_EQ(pass.vectorValue(color, 12, 11, 10) == makeField().vectorValue(color, 12, 11, 10), onlyAlpha);
    }
}

TEST_F(PyroFieldPasses, DissipationDecaysExponentiallyWhateverTheSubsteps)
{
    const double rate = 0.3;
    const double lambda = -std::log(1. - rate);
    const float start = 0.8f;
    const SparseTileVec3f target = { 0.9f, 0.5f, 0.1f };
    PyroDissipateSettings d;
    PyroDissipateField density;
    density.name = kPyroDensityField;
    density.amount = rate;
    d.fields.push_back(density);
    PyroDissipateField color;
    color.name = kColorField;
    color.type = PyroResidentField::Type::eVector;
    color.amount = rate;
    color.target = target;
    d.fields.push_back(color);
    const std::shared_ptr<const PyroMicrosolverStep> step = dissipateStep(d);
    for (int substeps : { 1, 7, 24 }) {
        SparseTileField field = makeField();
        const int densityIndex = field.scalarFieldIndex(kPyroDensityField);
        const int colorIndex = field.vectorFieldIndex(kColorField);
        std::fill(field.scalarData(densityIndex), field.scalarData(densityIndex) + field.tileCount() * kSparseTileVoxels, start);
        std::fill(field.vectorData(colorIndex), field.vectorData(colorIndex) + field.tileCount() * kSparseTileVoxels * 3, start);
        const double dt = 1.5 / substeps;
        for (int n = 0; n < substeps; ++n) {
            runCpu(step, field, dt);
        }
        const double decay = std::exp(-lambda * 1.5);
        const float* out = field.scalarData(densityIndex);
        const float* outColor = field.vectorData(colorIndex);
        double worst = 0.;
        double worstColor = 0.;
        for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
            worst = std::max(worst, std::abs(out[i] - start * decay));
            for (std::size_t c = 0; c < 3; ++c) {
                const double expected = target[c] + (start - target[c]) * decay;
                worstColor = std::max(worstColor, std::abs(outColor[i * 3 + c] - expected));
            }
        }
        EXPECT_LT(worst, 1e-5) << substeps;
        EXPECT_LT(worstColor, 1e-5) << substeps;
    }
}

TEST_F(PyroFieldPasses, AMissingWrittenFieldIsAddedAtItsTargetWithANote)
{
    PyroDissipateSettings d;
    PyroDissipateField fuel;
    fuel.name = "fuel";
    fuel.amount = 0.5;
    fuel.target = { 0.25f, 0.f, 0.f };
    d.fields.push_back(fuel);
    SparseTileField field = makeField();
    const std::string note = pyroApplyDissipate(field, kStep, d);
    EXPECT_NE(note.find("fuel"), std::string::npos) << note;
    const int index = field.scalarFieldIndex("fuel");
    ASSERT_GE(index, 0);
    EXPECT_EQ(field.scalarBackground(index), 0.25f);
    EXPECT_EQ(field.scalarValue(index, 3, 4, 5), 0.25f);
    EXPECT_TRUE(pyroApplyDissipate(field, kStep, d).empty());

    PyroCombustionPassSettings c;
    c.flame.addExpansion = true;
    SparseTileField noDivergence = makeField();
    const std::string combustionNote = pyroApplyCombustion(noDivergence, kStep, c);
    EXPECT_NE(combustionNote.find(kPyroDivergenceField), std::string::npos) << combustionNote;
    EXPECT_GE(noDivergence.scalarFieldIndex(kPyroDivergenceField), 0);
}

TEST_F(PyroFieldPasses, AMissingReadOnlyFieldIsANoOpWithANote)
{
    PyroCombustionPassSettings c;
    c.emitDensity = true;
    c.emitTemperature = true;
    c.temperatureOperation = PyroTemperatureEmission::eAdd;
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles({ { 0, 0, 0 } });
    const int density = field.scalarFieldIndex(kPyroDensityField);
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    (void)field.setScalarValue(density, 1, 2, 3, 0.5f);
    (void)field.setScalarValue(temperature, 1, 2, 3, 0.25f);
    const std::string note = pyroApplyCombustion(field, kStep, c);
    EXPECT_NE(note.find(kPyroFlameField), std::string::npos) << note;
    EXPECT_LT(field.scalarFieldIndex(kPyroFlameField), 0);
    EXPECT_EQ(field.scalarValue(density, 1, 2, 3), 0.5f);
    EXPECT_EQ(field.scalarValue(temperature, 1, 2, 3), 0.25f);

    PyroDissipateSettings d;
    PyroDissipateField controlled;
    controlled.name = kPyroDensityField;
    controlled.amount = 0.5;
    controlled.control = "missing";
    d.fields.push_back(controlled);
    PyroDissipateSettings plain = d;
    plain.fields[0].control.clear();
    SparseTileField withControl = makeField();
    SparseTileField without = makeField();
    const std::string controlNote = pyroApplyDissipate(withControl, kStep, d);
    EXPECT_NE(controlNote.find("missing"), std::string::npos) << controlNote;
    EXPECT_TRUE(pyroApplyDissipate(without, kStep, plain).empty());
    EXPECT_EQ(worstDifference(withControl, without), 0.);
}

TEST_F(PyroFieldPasses, AControlListedLaterIsReadAtItsTarget)
{
    PyroDissipateSettings d;
    PyroDissipateField density;
    density.name = kPyroDensityField;
    density.amount = 0.5;
    density.control = "fuel";
    d.fields.push_back(density);
    PyroDissipateField fuel;
    fuel.name = "fuel";
    fuel.amount = 0.5;
    fuel.target = { 0.25f, 0.f, 0.f };
    d.fields.push_back(fuel);

    SparseTileField missing = makeField();
    const std::string note = pyroApplyDissipate(missing, kStep, d);
    EXPECT_NE(note.find("added fuel"), std::string::npos) << note;
    EXPECT_EQ(note.find("full strength"), std::string::npos) << note;
    SparseTileField present = makeField();
    (void)present.addScalarField("fuel", 0.25f);
    EXPECT_TRUE(pyroApplyDissipate(present, kStep, d).empty());
    EXPECT_EQ(worstDifference(missing, present), 0.);

    PyroDissipateSettings uncontrolled = d;
    uncontrolled.fields[0].control.clear();
    SparseTileField fullStrength = makeField();
    (void)pyroApplyDissipate(fullStrength, kStep, uncontrolled);
    EXPECT_GT(worstDifference(missing, fullStrength), 1e-4);
}

TEST_F(PyroFieldPasses, AVectorUnderTheControlsNameIsNoControl)
{
    PyroDissipateSettings d;
    PyroDissipateField fuel;
    fuel.name = "fuel";
    fuel.type = PyroResidentField::Type::eVector;
    fuel.target = { 0.25f, 0.25f, 0.25f };
    d.fields.push_back(fuel);
    PyroDissipateField density;
    density.name = kPyroDensityField;
    density.amount = 0.5;
    density.control = "fuel";
    d.fields.push_back(density);

    SparseTileField field = makeField();
    const std::string note = pyroApplyDissipate(field, kStep, d);
    EXPECT_NE(note.find("no scalar fuel field"), std::string::npos) << note;
    PyroDissipateSettings uncontrolled = d;
    uncontrolled.fields[1].control.clear();
    SparseTileField fullStrength = makeField();
    (void)pyroApplyDissipate(fullStrength, kStep, uncontrolled);
    EXPECT_EQ(worstDifference(field, fullStrength), 0.);
}

TEST_F(PyroFieldPasses, StepsDeclareTheFieldsTheyWrite)
{
    PyroCombustionPassSettings c;
    c.emitDensity = true;
    c.flame.createFlame = true;
    c.flame.addExpansion = true;
    const PyroCombustionStep combustion(c);
    std::vector<std::string> names;
    for (const PyroResidentField& f : combustion.residentFields()) {
        names.push_back(f.name);
        EXPECT_EQ(f.type, PyroResidentField::Type::eScalar);
        EXPECT_EQ(f.defaultValue[0], 0.f);
    }
    EXPECT_EQ(names, (std::vector<std::string> { kPyroDensityField, kPyroFlameField, kPyroDivergenceField }));
    EXPECT_FALSE(combustion.writesVelocity());
    EXPECT_TRUE(combustion.gpuRuns(nullptr));

    PyroDissipateSettings d;
    PyroDissipateField color;
    color.name = kColorField;
    color.type = PyroResidentField::Type::eVector;
    color.target = { 0.9f, 0.8f, 0.7f };
    d.fields.push_back(color);
    const PyroDissipateStep dissipate(d);
    const std::vector<PyroResidentField> resident = dissipate.residentFields();
    ASSERT_EQ(resident.size(), 1u);
    EXPECT_EQ(resident[0].type, PyroResidentField::Type::eVector);
    EXPECT_EQ(resident[0].defaultValue[1], 0.8f);
    EXPECT_TRUE(dissipate.gpuRuns(nullptr));
}

TEST_F(PyroFieldPasses, InvalidSettingsAreRefused)
{
    PyroDissipateSettings d;
    PyroDissipateField f;
    f.name = kPyroDensityField;
    f.amount = -0.1;
    d.fields.push_back(f);
    EXPECT_THROW(PyroDissipateStep step(d), std::invalid_argument);
    d.fields[0].amount = 0.1;
    d.fields[0].name.clear();
    EXPECT_THROW(PyroDissipateStep step(d), std::invalid_argument);
    d.fields[0].name = kColorField;
    SparseTileField field = makeField();
    EXPECT_THROW(pyroApplyDissipate(field, kStep, d), std::invalid_argument);

    PyroCombustionPassSettings c;
    c.flame.createFlame = true;
    c.flame.flameLifespan = 0.;
    EXPECT_THROW(PyroCombustionStep step(c), std::invalid_argument);

    const char* const controlNames[kControlledOutputs] = { "density control", "temperature control", "expansion control" };
    for (int output = 0; output < kControlledOutputs; ++output) {
        for (bool badRamp : { false, true }) {
            PyroCombustionPassSettings bad;
            if (badRamp) {
                controlOf(bad, output).remap.ramp = { 0.f, std::numeric_limits<float>::quiet_NaN() };
            } else {
                controlOf(bad, output).remap.range = { 0., std::numeric_limits<double>::infinity() };
            }
            try {
                PyroCombustionStep step(bad);
                ADD_FAILURE() << output << " " << badRamp;
            } catch (const std::invalid_argument& e) {
                EXPECT_NE(std::string(e.what()).find(controlNames[output]), std::string::npos) << e.what();
            }
        }
    }
}

TEST_F(PyroFieldPasses, BoundWeightIsZeroBelowTheRangeAndOneAbove)
{
    const SparseTileField field(kVoxel, { 0.3, -0.25, 0.7 }, 1.);
    const PyroBoundSettings b = boundAlong(1, 0.5, 1.5);
    pyroValidateBound(b, "bound");
    const PyroBoundTerms t = pyroBoundTerms(field, b);
    EXPECT_EQ(t.axis, 1);
    EXPECT_FLOAT_EQ(t.origin, -0.25f);
    EXPECT_FLOAT_EQ(t.voxelSize, (float)kVoxel);
    std::size_t below = 0;
    std::size_t above = 0;
    for (int j = -10; j < 40; ++j) {
        const double y = field.indexToWorld({ 0., (double)j, 0. })[1];
        const float w = pyroBoundWeight(t, b.remap.ramp, j);
        if (y < 0.45) {
            EXPECT_EQ(w, 0.f) << j;
            ++below;
        } else if (y > 1.55) {
            EXPECT_EQ(w, 1.f) << j;
            ++above;
        }
        EXPECT_NEAR(w, std::clamp(y - 0.5, 0., 1.), 1e-6) << j;
    }
    EXPECT_GT(below, 0u);
    EXPECT_GT(above, 0u);
}

TEST_F(PyroFieldPasses, BoundWeightFollowsItsRampWhateverTheRemapToggle)
{
    const SparseTileField field(kVoxel, { 0., 0.05, 0. }, 1.);
    PyroBoundSettings b = boundAlong(1, 0., 2.);
    b.remap.ramp = stepRamp();
    b.remap.remap = false;
    const PyroBoundTerms t = pyroBoundTerms(field, b);
    for (int j = 0; j < kN; ++j) {
        const double y = field.indexToWorld({ 0., (double)j, 0. })[1];
        const float w = pyroBoundWeight(t, b.remap.ramp, j);
        EXPECT_NEAR(w, expectedBoundWeight(field, b, j), 1e-6) << j;
        if (y < 0.95) {
            EXPECT_EQ(w, 0.f) << j;
        } else if (y > 1.05) {
            EXPECT_EQ(w, 1.f) << j;
        }
    }
}

TEST_F(PyroFieldPasses, ABoundRangeWithoutWidthIsAStep)
{
    const SparseTileField field(kVoxel, { 0., 0., 0.02 }, 1.);
    for (double high : { 1.03, 0.5 }) {
        const PyroBoundSettings b = boundAlong(2, 1.03, high);
        const PyroBoundTerms t = pyroBoundTerms(field, b);
        EXPECT_TRUE(t.remap.step);
        for (int k = 0; k < kN; ++k) {
            const double z = field.indexToWorld({ 0., 0., (double)k })[2];
            EXPECT_EQ(pyroBoundWeight(t, b.remap.ramp, k), (z >= 1.03) ? 1.f : 0.f) << k;
        }
    }
}

TEST_F(PyroFieldPasses, TheVoxelIndexAlongAnAxisReadsTheTileAndTheOffset)
{
    const SparseTileCoord tile = { 2, -1, 3 };
    const std::size_t offset = (5u << 6) | (6u << 3) | 7u;
    EXPECT_EQ(pyroVoxelIndexAlongAxis(tile, offset, 0), 21);
    EXPECT_EQ(pyroVoxelIndexAlongAxis(tile, offset, 1), -2);
    EXPECT_EQ(pyroVoxelIndexAlongAxis(tile, offset, 2), 31);
}

TEST_F(PyroFieldPasses, AStencilIsOpenOnlyAboveOneHalf)
{
    EXPECT_FALSE(pyroStencilOpen(0.5f));
    EXPECT_TRUE(pyroStencilOpen(0.5001f));
    EXPECT_FALSE(pyroStencilOpen(0.f));
    EXPECT_FALSE(pyroStencilOpen(-1.f));
    EXPECT_TRUE(pyroStencilOpen(1.f));
    EXPECT_FALSE(pyroStencilOpen(std::numeric_limits<float>::quiet_NaN()));
}

TEST_F(PyroFieldPasses, AStencilRunsEverywhereWithoutAScalarField)
{
    const SparseTileField field = makeField();
    PyroStencilSettings s;
    EXPECT_EQ(pyroStencilIndex(field, s), -1);
    EXPECT_TRUE(pyroStencilNote(field, s).empty());

    s.field = kControl;
    EXPECT_EQ(pyroStencilIndex(field, s), field.scalarFieldIndex(kControl));
    EXPECT_TRUE(pyroStencilNote(field, s).empty());

    s.field = "fuel";
    EXPECT_EQ(pyroStencilIndex(field, s), -1);
    EXPECT_NE(pyroStencilNote(field, s).find("fuel"), std::string::npos);

    s.field = kColorField;
    EXPECT_EQ(pyroStencilIndex(field, s), -1);
    const std::string note = pyroStencilNote(field, s);
    EXPECT_NE(note.find(kColorField), std::string::npos) << note;
    EXPECT_NE(note.find("vector"), std::string::npos) << note;
}

TEST_F(PyroFieldPasses, SubtractionIsLinearAndStopsAtTheGoalFromEitherSide)
{
    PyroDissipateSettings d;
    PyroDissipateField density = dissipateEntry(kPyroDensityField, 0.3);
    density.mode = PyroDissipateField::Mode::eSubtract;
    density.target = { 0.4f, 0.f, 0.f };
    d.fields.push_back(density);
    const std::shared_ptr<const PyroMicrosolverStep> step = dissipateStep(d);
    SparseTileField field = makeField();
    fillScalar(field, kPyroDensityField, [](int i, int, int) { return (i < kN / 2) ? 0.8f : 0.1f; });
    const int index = field.scalarFieldIndex(kPyroDensityField);
    for (int n = 0; n < 12; ++n) {
        runCpu(step, field, kStep);
    }
    EXPECT_NEAR(field.scalarValue(index, 2, 3, 4), 0.8 - 0.3 * 0.5, 1e-5);
    EXPECT_NEAR(field.scalarValue(index, kN - 2, 3, 4), 0.1 + 0.3 * 0.5, 1e-5);
    for (int n = 0; n < 48; ++n) {
        runCpu(step, field, kStep);
    }
    EXPECT_EQ(field.scalarValue(index, 2, 3, 4), 0.4f);
    EXPECT_EQ(field.scalarValue(index, kN - 2, 3, 4), 0.4f);
}

TEST_F(PyroFieldPasses, ALifespanSubtractsOneOverItsLength)
{
    PyroDissipateField lifespan;
    pyroResolveDissipateMode(lifespan, PyroDissipateMode::eLifespan, 4.);
    EXPECT_EQ(lifespan.mode, PyroDissipateField::Mode::eSubtract);
    EXPECT_DOUBLE_EQ(lifespan.amount, 0.25);
    PyroDissipateField subtraction;
    pyroResolveDissipateMode(subtraction, PyroDissipateMode::eSubtractionRate, 0.25);
    EXPECT_EQ(subtraction.mode, PyroDissipateField::Mode::eSubtract);
    EXPECT_DOUBLE_EQ(subtraction.amount, 0.25);
    PyroDissipateField rate;
    pyroResolveDissipateMode(rate, PyroDissipateMode::eDissipationRate, 0.3);
    EXPECT_EQ(rate.mode, PyroDissipateField::Mode::eRate);
    EXPECT_DOUBLE_EQ(rate.amount, 0.3);

    // A density of 1 lasts exactly the lifespan.
    PyroDissipateSettings d;
    lifespan.name = kPyroDensityField;
    d.fields.push_back(lifespan);
    SparseTileField field = makeField();
    fillScalar(field, kPyroDensityField, [](int, int, int) { return 1.f; });
    const int index = field.scalarFieldIndex(kPyroDensityField);
    const std::shared_ptr<const PyroMicrosolverStep> step = dissipateStep(d);
    for (int n = 0; n < 48; ++n) {
        runCpu(step, field, kStep);
    }
    EXPECT_NEAR(field.scalarValue(index, 5, 6, 7), 0.5, 1e-5);
    for (int n = 0; n < 48; ++n) {
        runCpu(step, field, kStep);
    }
    EXPECT_NEAR(field.scalarValue(index, 5, 6, 7), 0., 1e-5);
}

TEST_F(PyroFieldPasses, AHalfLifeHalvesInItsLengthWhateverTheSubsteps)
{
    const double halfLife = 0.75;
    PyroDissipateField density;
    pyroResolveDissipateMode(density, PyroDissipateMode::eHalfLife, halfLife);
    EXPECT_EQ(density.mode, PyroDissipateField::Mode::eRate);
    EXPECT_DOUBLE_EQ(density.amount, 1. - std::exp2(-1. / halfLife));
    density.name = kPyroDensityField;
    density.target = { 0.2f, 0.f, 0.f };
    PyroDissipateSettings d;
    d.fields.push_back(density);
    const std::shared_ptr<const PyroMicrosolverStep> step = dissipateStep(d);
    for (int substeps : { 1, 5, 18 }) {
        SparseTileField field = makeField();
        fillScalar(field, kPyroDensityField, [](int, int, int) { return 1.f; });
        for (int n = 0; n < substeps; ++n) {
            runCpu(step, field, halfLife / substeps);
        }
        EXPECT_NEAR(field.scalarValue(field.scalarFieldIndex(kPyroDensityField), 3, 9, 4), 0.2 + 0.8 * 0.5, 1e-5) << substeps;
    }
}

TEST_F(PyroFieldPasses, ALifespanOrHalfLifeOfZeroEmptiesToTheGoalAtOnce)
{
    for (PyroDissipateMode mode : { PyroDissipateMode::eLifespan, PyroDissipateMode::eHalfLife }) {
        PyroDissipateField f;
        pyroResolveDissipateMode(f, mode, 0.);
        f.name = kPyroTemperatureField;
        f.target = { 0.25f, 0.f, 0.f };
        PyroDissipateSettings d;
        d.fields.push_back(f);
        SparseTileField field = makeField();
        runCpu(dissipateStep(d), field, kStep);
        const int index = field.scalarFieldIndex(kPyroTemperatureField);
        for (int i = 0; i < kN; ++i) {
            EXPECT_EQ(field.scalarValue(index, i, 7, 3), 0.25f) << i;
        }
    }
}

TEST_F(PyroFieldPasses, AnAmountBeyondFloatRangeLeavesTheVoxelsOfWeightZeroAlone)
{
    for (PyroDissipateMode mode : { PyroDissipateMode::eLifespan, PyroDissipateMode::eSubtractionRate, PyroDissipateMode::eDissipationRate }) {
        PyroDissipateField f;
        f.name = kPyroDensityField;
        pyroResolveDissipateMode(f, mode, (mode == PyroDissipateMode::eLifespan) ? 1e-300 : 1e300);
        f.bound = boundAlong(1, 1000., 1001.);
        PyroDissipateSettings d;
        d.fields.push_back(f);
        const SparseTileField before = makeField();
        SparseTileField field = makeField();
        runCpu(dissipateStep(d), field, kStep);
        const float* after = field.scalarData(field.scalarFieldIndex(kPyroDensityField));
        const float* was = before.scalarData(before.scalarFieldIndex(kPyroDensityField));
        int changed = 0;
        for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
            changed += (after[i] == was[i]) ? 0 : 1;
        }
        EXPECT_EQ(0, changed) << (int)mode;
    }
}

TEST_F(PyroFieldPasses, EveryModeMatchesTheReference)
{
    for (int variant = 0; variant < 4; ++variant) {
        PyroDissipateField density = dissipateEntry(kPyroDensityField, (variant < 2) ? 0.6 : 2.5, rampedControl());
        density.mode = (variant % 2) ? PyroDissipateField::Mode::eSubtract : PyroDissipateField::Mode::eRate;
        density.target = { 0.35f, 0.f, 0.f };
        density.bound = boundAlong(1, 0.4, 1.9, (variant >= 2) ? rampedControl().remap.ramp : std::vector<float>());
        density.useMax = variant >= 2;
        density.max = 0.9;
        PyroDissipateField color = colourEntry(0.4, PyroControlSettings());
        color.mode = density.mode;
        color.bound = boundAlong(0, 1.13, 1.13);
        color.useMax = true;
        color.max = 0.6;
        PyroDissipateSettings d;
        d.fields.push_back(density);
        d.fields.push_back(color);
        SparseTileField expected = makeField();
        for (const PyroDissipateField& f : d.fields) {
            expectDissipation(expected, kStep, f);
        }
        SparseTileField pass = makeField();
        runCpu(dissipateStep(d), pass, kStep);
        EXPECT_LT(worstDifference(expected, pass), kReferenceTolerance) << variant;
    }
}

TEST_F(PyroFieldPasses, AValueWithinTheGoalToleranceSnapsToTheGoal)
{
    for (double amount : { 0., 0.2 }) {
        PyroDissipateField density = dissipateEntry(kPyroDensityField, amount);
        density.target = { 0.5f, 0.f, 0.f };
        density.useTolerance = true;
        density.tolerance = 0.1;
        PyroDissipateField color = colourEntry(amount, PyroControlSettings());
        color.useTolerance = true;
        color.tolerance = 0.1;
        PyroDissipateSettings d;
        d.fields.push_back(density);
        d.fields.push_back(color);
        SparseTileField moved = makeField();
        PyroDissipateSettings untoleranced = d;
        for (PyroDissipateField& f : untoleranced.fields) {
            f.useTolerance = false;
        }
        runCpu(dissipateStep(untoleranced), moved, kStep);
        SparseTileField field = makeField();
        runCpu(dissipateStep(d), field, kStep);
        std::size_t snapped = 0;
        std::size_t kept = 0;
        for (std::size_t f = 0; f < d.fields.size(); ++f) {
            const bool scalar = d.fields[f].type == PyroResidentField::Type::eScalar;
            const std::size_t stride = scalar ? 1 : 3;
            const int index = scalar ? field.scalarFieldIndex(d.fields[f].name) : field.vectorFieldIndex(d.fields[f].name);
            const float* out = scalar ? field.scalarData(index) : field.vectorData(index);
            const float* reference = scalar ? moved.scalarData(index) : moved.vectorData(index);
            for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels * stride; ++i) {
                const float goal = d.fields[f].target[i % stride];
                if (std::abs(reference[i] - goal) <= 0.1f) {
                    EXPECT_EQ(out[i], goal) << amount << " " << i;
                    ++snapped;
                } else {
                    EXPECT_EQ(out[i], reference[i]) << amount << " " << i;
                    ++kept;
                }
            }
        }
        EXPECT_GT(snapped, 0u) << amount;
        EXPECT_GT(kept, 0u) << amount;
    }
}

TEST_F(PyroFieldPasses, TheMaximumLimitCapsEachComponentEvenAtARateOfZero)
{
    PyroDissipateField density = dissipateEntry(kPyroDensityField, 0.);
    density.useMax = true;
    density.max = 0.7;
    PyroDissipateField color = colourEntry(0., PyroControlSettings());
    color.useMax = true;
    color.max = 0.7;
    PyroDissipateSettings d;
    d.fields.push_back(density);
    d.fields.push_back(color);
    const SparseTileField before = makeField();
    SparseTileField field = makeField();
    runCpu(dissipateStep(d), field, kStep);
    const int densityIndex = field.scalarFieldIndex(kPyroDensityField);
    const int colorIndex = field.vectorFieldIndex(kColorField);
    std::size_t capped = 0;
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        const float v = before.scalarData(densityIndex)[i];
        EXPECT_EQ(field.scalarData(densityIndex)[i], std::min(v, 0.7f)) << i;
        capped += (v > 0.7f) ? 1u : 0u;
        for (std::size_t c = 0; c < 3; ++c) {
            EXPECT_EQ(field.vectorData(colorIndex)[i * 3 + c], std::min(before.vectorData(colorIndex)[i * 3 + c], 0.7f)) << i;
        }
    }
    EXPECT_GT(capped, 0u);
}

TEST_F(PyroFieldPasses, ClampBelowRunsAfterTheGoal)
{
    PyroDissipateField density = dissipateEntry(kPyroDensityField, 1.);
    density.target = { 0.3f, 0.f, 0.f };
    PyroDissipateSettings d;
    d.fields.push_back(density);
    d.clampBelow = true;
    d.clampThreshold = 0.5;
    SparseTileField field = makeField();
    runCpu(dissipateStep(d), field, kStep);
    const int index = field.scalarFieldIndex(kPyroDensityField);
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        EXPECT_EQ(field.scalarData(index)[i], 0.f) << i;
    }
}

TEST_F(PyroFieldPasses, ABoundSplitDissipatesOnlyTheUpperHalf)
{
    // Voxel centres sit at multiples of kVoxel, so the step at 1.15 falls between the two halves.
    PyroDissipateField density = dissipateEntry(kPyroDensityField, 0.5);
    density.bound = boundAlong(1, 1.15, 1.15);
    PyroDissipateSettings d;
    d.fields.push_back(density);
    SparseTileField field = makeField();
    fillScalar(field, kPyroDensityField, [](int, int, int) { return 1.f; });
    runCpu(dissipateStep(d), field, 1.);
    const int index = field.scalarFieldIndex(kPyroDensityField);
    for (int j = 0; j < kN; ++j) {
        EXPECT_NEAR(field.scalarValue(index, 4, j, 9), (j < kN / 2) ? 1. : 0.5, 1e-6) << j;
    }
}

TEST_F(PyroFieldPasses, InvalidModeGoalAndBoundSettingsAreRefused)
{
    PyroDissipateSettings d;
    d.fields.push_back(dissipateEntry(kPyroDensityField, 0.1));
    EXPECT_NO_THROW(PyroDissipateStep step(d));
    PyroDissipateSettings negativeLifespan = d;
    pyroResolveDissipateMode(negativeLifespan.fields[0], PyroDissipateMode::eLifespan, -1.);
    EXPECT_THROW(PyroDissipateStep step(negativeLifespan), std::invalid_argument);
    PyroDissipateSettings negativeTolerance = d;
    negativeTolerance.fields[0].tolerance = -0.1;
    EXPECT_THROW(PyroDissipateStep step(negativeTolerance), std::invalid_argument);
    PyroDissipateSettings infiniteMax = d;
    infiniteMax.fields[0].max = std::numeric_limits<double>::infinity();
    EXPECT_THROW(PyroDissipateStep step(infiniteMax), std::invalid_argument);
    PyroDissipateSettings badAxis = d;
    badAxis.fields[0].bound = boundAlong(3, 0., 1.);
    EXPECT_THROW(PyroDissipateStep step(badAxis), std::invalid_argument);
    PyroDissipateSettings badRange = d;
    badRange.fields[0].bound = boundAlong(1, 0., std::numeric_limits<double>::quiet_NaN());
    EXPECT_THROW(PyroDissipateStep step(badRange), std::invalid_argument);
}

TEST_F(PyroFieldPasses, GpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    {
        PyroCombustionPassSettings s = emissionSettings(PyroDensityEmission::eAdd, PyroTemperatureEmission::ePull);
        s.flame.addExpansion = true;
        s.flame.expansionRate = -2.;
        s.flame.expansionFlame.range = { 0.3, 0.3 };
        EXPECT_LT(cpuGpuDifference(*rt, combustionStep(s)), 1e-5) << "combustion";
        s.densityOperation = PyroDensityEmission::eMax;
        s.temperatureOperation = PyroTemperatureEmission::eAdd;
        EXPECT_LT(cpuGpuDifference(*rt, combustionStep(s)), 1e-5) << "combustion max/add";
    }
    {
        PyroCombustionPassSettings s = controlledCombustion();
        s.densityOperation = PyroDensityEmission::eMax;
        s.temperatureOperation = PyroTemperatureEmission::ePull;
        s.densityControl = rampedControl();
        s.temperatureControl = stepControl();
        s.flame.expansionControl = linearControl();
        s.flame.expansionControl.field = kPyroDensityField;
        EXPECT_LT(cpuGpuDifference(*rt, combustionStep(s)), 1e-5) << "combustion controls";
        s.densityControl.field = kPyroDensityField;
        s.temperatureControl.field = kPyroFlameField;
        EXPECT_LT(cpuGpuDifference(*rt, combustionStep(s)), 1e-5) << "combustion controls on written fields";
    }
    {
        PyroControlSettings threshold;
        threshold.use = true;
        threshold.field = kControl;
        threshold.remap.range = { 0.6, 0.6 };
        PyroDissipateSettings d;
        d.fields.push_back(dissipateEntry(kPyroDensityField, 0.6, rampedControl()));
        d.fields.push_back(dissipateEntry(kPyroTemperatureField, 0.3));
        d.fields.push_back(alphaEntry(0.4, threshold));
        d.fields.push_back(colourEntry(0.4, threshold));
        d.clampBelow = true;
        d.clampThreshold = 0.5;
        EXPECT_LT(cpuGpuDifference(*rt, dissipateStep(d)), 1e-5) << "dissipate";
    }
    for (PyroDissipateMode mode : { PyroDissipateMode::eDissipationRate, PyroDissipateMode::eSubtractionRate,
                                    PyroDissipateMode::eLifespan, PyroDissipateMode::eHalfLife }) {
        for (double value : { 0., 0.8 }) {
            PyroDissipateField density = dissipateEntry(kPyroDensityField, 0., rampedControl());
            pyroResolveDissipateMode(density, mode, value);
            density.target = { 0.35f, 0.f, 0.f };
            density.bound = boundAlong(1, 0.4, 1.9, rampedControl().remap.ramp);
            density.useMax = true;
            density.max = 0.9;
            PyroDissipateField temperature = dissipateEntry(kPyroTemperatureField, 0.);
            pyroResolveDissipateMode(temperature, mode, value);
            temperature.target = { 0.2f, 0.f, 0.f };
            temperature.bound = boundAlong(2, 1.13, 1.13);
            temperature.clamp = false;
            PyroDissipateField color = colourEntry(0., PyroControlSettings());
            pyroResolveDissipateMode(color, mode, value);
            color.bound = boundAlong(0, 0.2, 2.1);
            color.useMax = true;
            color.max = 0.6;
            PyroDissipateField alpha = alphaEntry(0., PyroControlSettings());
            alpha.useMax = true;
            alpha.max = 0.5;
            PyroDissipateSettings d;
            d.fields = { density, temperature, color, alpha };
            // pow() may differ by an ulp between the two, which could flip a voxel at the threshold.
            d.clampBelow = (mode == PyroDissipateMode::eSubtractionRate) || (mode == PyroDissipateMode::eLifespan);
            d.clampThreshold = 0.3;
            EXPECT_LT(cpuGpuDifference(*rt, dissipateStep(d)), 1e-5) << "dissipate mode " << (int)mode << " " << value;
        }
    }
    {
        // No pow() is involved, so the values the tolerance compares differ by at most an ulp.
        PyroDissipateField density = dissipateEntry(kPyroDensityField, 0.5, rampedControl());
        density.mode = PyroDissipateField::Mode::eSubtract;
        density.target = { 0.6f, 0.f, 0.f };
        density.useTolerance = true;
        density.tolerance = 0.05;
        density.bound = boundAlong(1, 0.4, 1.9, rampedControl().remap.ramp);
        PyroDissipateField color = colourEntry(0.7, PyroControlSettings());
        color.mode = PyroDissipateField::Mode::eSubtract;
        color.useTolerance = true;
        color.tolerance = 0.1;
        PyroDissipateField alpha = alphaEntry(0., PyroControlSettings());
        alpha.useTolerance = true;
        alpha.tolerance = 0.2;
        PyroDissipateSettings d;
        d.fields = { density, color, alpha };
        EXPECT_LT(cpuGpuDifference(*rt, dissipateStep(d)), 1e-5) << "dissipate tolerance";
    }
#endif
}

namespace {

// The middle of the solved voxels of makeField()'s cube, whose last voxel on each axis is not solved.
constexpr int kCentre = (kN - 2) / 2;

// The solver measures its residual in single precision, whose rounding stalls it near 4e-7 of the
// peak on makeField()'s waves. A tolerance below that never reports convergence.
constexpr double kReachableTolerance = 1e-5;

std::shared_ptr<const PyroMicrosolverStep>
diffuseStep(const PyroDiffuseSettings& settings)
{
    return std::make_shared<PyroDiffuseStep>(settings);
}

PyroDiffuseSettings
diffuseOne(const std::string& name,
           double rate)
{
    PyroDiffuseSettings d;
    PyroDiffuseField f;
    f.name = name;
    f.rate = rate;
    d.fields.push_back(f);
    d.tolerance = kReachableTolerance;
    d.maxIterations = 200;

    return d;
}

SparseTileField
colourDelta(const SparseTileVec3f& value)
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    std::vector<SparseTileCoord> coords;
    for (int x = 0; x < kTiles; ++x) {
        for (int y = 0; y < kTiles; ++y) {
            for (int z = 0; z < kTiles; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }
    field.setActiveTiles(coords);
    const int color = field.addVectorField(kColorField, { 0.f, 0.f, 0.f });
    (void)field.setVectorValue(color, kCentre, kCentre, kCentre, value);

    return field;
}

struct ColourMoments {
    std::array<double, 3> sum = { 0., 0., 0. };
    // Per axis, of the first component about the centre voxel, in voxels squared.
    std::array<double, 3> variance = { 0., 0., 0. };
};

ColourMoments
colourMoments(const SparseTileField& field)
{
    ColourMoments m;
    const int color = field.vectorFieldIndex(kColorField);
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                const SparseTileVec3f v = field.vectorValue(color, i, j, k);
                for (int c = 0; c < 3; ++c) {
                    m.sum[c] += v[c];
                }
                const double d[3] = { (double)(i - kCentre), (double)(j - kCentre), (double)(k - kCentre) };
                for (int a = 0; a < 3; ++a) {
                    m.variance[a] += v[0] * d[a] * d[a];
                }
            }
        }
    }
    for (double& v : m.variance) {
        v /= m.sum[0];
    }

    return m;
}

} // namespace

TEST_F(PyroFieldPasses, DiffusionScalesACosineByItsBackwardEulerFactor)
{
    // The solved voxels are a cube of kSolved per axis with no flux across its edge, so a product
    // of these cosines is an eigenvector of the discrete laplacian.
    constexpr int kSolved = kN - 1;
    const double pi = 3.14159265358979323846;
    const double wx = pi * 2. / kSolved;
    const double wy = pi * 3. / kSolved;
    const double rate = 0.05;
    const double eigenvalue = (2. - 2. * std::cos(wx)) + (2. - 2. * std::cos(wy));
    const double factor = 1. / (1. + kStep * rate / (kVoxel * kVoxel) * eigenvalue);
    SparseTileField field = makeField();
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    const auto mode = [&](int i, int j) {
        return std::cos(wx * (i + 0.5)) * std::cos(wy * (j + 0.5));
    };
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                (void)field.setScalarValue(temperature, i, j, k, (float)(0.5 + mode(i, j)));
            }
        }
    }
    runCpu(diffuseStep(diffuseOne(kPyroTemperatureField, rate)), field, kStep);
    EXPECT_LT(factor, 0.97);
    double worst = 0.;
    for (int i = 0; i < kSolved; ++i) {
        for (int j = 0; j < kSolved; ++j) {
            for (int k = 0; k < kSolved; ++k) {
                worst = std::max(worst, std::abs(field.scalarValue(temperature, i, j, k) - (0.5 + factor * mode(i, j))));
            }
        }
    }
    EXPECT_LT(worst, 5e-5);
    EXPECT_FLOAT_EQ((float)(0.5 + mode(kN - 1, 3)), field.scalarValue(temperature, kN - 1, 3, 3));
}

TEST_F(PyroFieldPasses, AnyScalarDiffusesAsTemperatureDoes)
{
    SparseTileField start = makeField();
    const int density = start.scalarFieldIndex(kPyroDensityField);
    const int temperature = start.scalarFieldIndex(kPyroTemperatureField);
    const std::size_t voxels = start.tileCount() * kSparseTileVoxels;
    std::copy(start.scalarData(temperature), start.scalarData(temperature) + voxels, start.scalarData(density));

    SparseTileField densityRun = start;
    SparseTileField temperatureRun = start;
    PyroMultigrid multigrid;
    PyroSolveStats stats;
    const std::string note = pyroApplyDiffuse(densityRun, kStep, diffuseOne(kPyroDensityField, 0.05), multigrid, &stats);
    EXPECT_TRUE(note.empty()) << note;
    EXPECT_TRUE(stats.converged);
    EXPECT_GT(stats.iterations, 0);
    (void)pyroApplyDiffuse(temperatureRun, kStep, diffuseOne(kPyroTemperatureField, 0.05), multigrid, &stats);
    EXPECT_TRUE(stats.converged);

    double worst = 0.;
    double moved = 0.;
    double leaked = 0.;
    for (std::size_t i = 0; i < voxels; ++i) {
        const double before = start.scalarData(density)[i];
        const double diffused = densityRun.scalarData(density)[i];
        worst = std::max(worst, std::abs(diffused - (double)temperatureRun.scalarData(temperature)[i]));
        moved = std::max(moved, std::abs(diffused - before));
        leaked = std::max(leaked, std::abs((double)densityRun.scalarData(temperature)[i] - before));
        leaked = std::max(leaked, std::abs((double)temperatureRun.scalarData(density)[i] - before));
    }
    EXPECT_LT(worst, 1e-6);
    EXPECT_GT(moved, 1e-3);
    EXPECT_EQ(leaked, 0.);
}

TEST_F(PyroFieldPasses, ColourDiffusionOfADeltaSpreadsSymmetrically)
{
    const SparseTileVec3f delta = { 1.f, 0.5f, 0.25f };
    SparseTileField field = colourDelta(delta);
    PyroDiffuseSettings d = diffuseOne(kColorField, 0.01);
    // The 1e-6 symmetry limits are tighter than a 1e-5 residual leaves the lopsided smoother error.
    d.tolerance = 1e-7;
    runCpu(diffuseStep(d), field, 1.);
    const int color = field.vectorFieldIndex(kColorField);
    const float peak = field.vectorValue(color, kCentre, kCentre, kCentre)[0];
    EXPECT_LT(peak, 0.5f);
    EXPECT_GT(peak, 0.f);
    for (int r = 1; r <= 4; ++r) {
        const float ref = field.vectorValue(color, kCentre + r, kCentre, kCentre)[0];
        EXPECT_GT(ref, 0.f) << r;
        const int around[6][3] = { { r, 0, 0 }, { -r, 0, 0 }, { 0, r, 0 }, { 0, -r, 0 }, { 0, 0, r }, { 0, 0, -r } };
        for (const auto& o : around) {
            const SparseTileVec3f v = field.vectorValue(color, kCentre + o[0], kCentre + o[1], kCentre + o[2]);
            EXPECT_NEAR(v[0], ref, 1e-6) << r;
            EXPECT_NEAR(v[1], ref * delta[1], 1e-6) << r;
            EXPECT_NEAR(v[2], ref * delta[2], 1e-6) << r;
        }
    }
    const ColourMoments m = colourMoments(field);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(m.sum[c], delta[c], 1e-3) << c;
    }
    EXPECT_NEAR(m.variance[0], m.variance[1], 1e-4);
    EXPECT_NEAR(m.variance[0], m.variance[2], 1e-4);
}

TEST_F(PyroFieldPasses, ColourDiffusionSpreadsByTheBlurRadius)
{
    const double radius = 0.15;
    // A second of blur spreads by the radius, here 1.5 voxels: the variance should be 2.25.
    const double expected = (radius / kVoxel) * (radius / kVoxel);
    PyroDiffuseSettings d = diffuseOne(kColorField, pyroDiffusionForBlur(radius));
    d.tolerance = 1e-8;
    SparseTileField field = colourDelta({ 1.f, 1.f, 1.f });
    runCpu(diffuseStep(d), field, 1.);
    const ColourMoments m = colourMoments(field);
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_NEAR(m.variance[axis], expected, 0.02 * expected) << axis;
    }
    EXPECT_NEAR(m.sum[0], 1., 1e-3);
}

namespace {

// Velocity stored on the faces of every active voxel and one layer past them.
void
setVelocity(SparseTileField& field,
            const std::function<float(int, int, int, int)>& value)
{
    for (int i = 0; i <= kN; ++i) {
        for (int j = 0; j <= kN; ++j) {
            for (int k = 0; k <= kN; ++k) {
                for (int a = 0; a < 3; ++a) {
                    (void)field.setVelocityValue(a, i, j, k, value(a, i, j, k));
                }
            }
        }
    }
}

} // namespace

TEST_F(PyroFieldPasses, SpeedIsTheVelocityLengthAtCellCentres)
{
    SparseTileField field = makeField();
    pyroCalculateSpeed(field);
    EXPECT_LT(field.scalarFieldIndex(kPyroSpeedField), 0);
    const int speed = field.addScalarField(kPyroSpeedField, 0.f);
    setVelocity(field, [](int a, int i, int j, int /*k*/) {
        return (float)((a == 0) ? 0.2 + 0.01 * i : ((a == 1) ? -0.3 + 0.02 * j : 0.1));
    });
    pyroCalculateSpeed(field);
    double worst = 0.;
    for (int i = 1; i < kN - 1; ++i) {
        for (int j = 1; j < kN - 1; ++j) {
            for (int k = 1; k < kN - 1; ++k) {
                const double vx = 0.2 + 0.01 * (i + 0.5);
                const double vy = -0.3 + 0.02 * (j + 0.5);
                const double expected = std::sqrt(vx * vx + vy * vy + 0.1 * 0.1);
                worst = std::max(worst, std::abs(field.scalarValue(speed, i, j, k) - expected));
            }
        }
    }
    EXPECT_LT(worst, 1e-5);
}

TEST_F(PyroFieldPasses, SpeedGpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    SparseTileField cpu = makeField();
    (void)cpu.addScalarField(kPyroSpeedField, 0.f);
    setVelocity(cpu, [](int a, int i, int j, int k) { return wave(i, j, k, a) - 0.5f; });
    SparseTileField gpu = cpu;
    pyroCalculateSpeed(cpu);
    const bool ran = runGpuPass(*rt, gpu, [&gpu](std::unique_ptr<gpu::GpuRecordContext>& context, SparseTileFieldGpu& device) {
        return pyroCalculateSpeedGpu(*context, gpu, device);
    });
    ASSERT_TRUE(ran);
    EXPECT_LT(worstDifference(cpu, gpu), 1e-5);
#endif
}

TEST_F(PyroFieldPasses, DiffusingAMissingFieldIsANoOpWithANote)
{
    PyroDiffuseSettings d = diffuseOne("fuel", 0.1);
    const PyroDiffuseStep step(d);
    EXPECT_TRUE(step.residentFields().empty());
    EXPECT_FALSE(step.writesVelocity());
    EXPECT_TRUE(step.gpuRuns(nullptr));
    SparseTileField field = makeField();
    EXPECT_NE(step.note(field).find("fuel"), std::string::npos) << step.note(field);
    PyroMultigrid multigrid;
    const std::string note = pyroApplyDiffuse(field, kStep, d, multigrid);
    EXPECT_NE(note.find("fuel"), std::string::npos) << note;
    EXPECT_LT(field.scalarFieldIndex("fuel"), 0);
    EXPECT_LT(field.vectorFieldIndex("fuel"), 0);
    EXPECT_EQ(worstDifference(field, makeField()), 0.);

    SparseTileField zeroRate = makeField();
    EXPECT_TRUE(pyroApplyDiffuse(zeroRate, kStep, diffuseOne(kPyroTemperatureField, 0.), multigrid).empty());
    EXPECT_EQ(worstDifference(zeroRate, makeField()), 0.);
}

TEST_F(PyroFieldPasses, AnAbortedDiffusionStopsAndLeavesTheFieldAlone)
{
    const PyroDiffuseSettings d = diffuseOne(kPyroTemperatureField, 0.05);
    PyroMultigrid multigrid;
    SparseTileField full = makeField();
    PyroSolveStats fullStats;
    int fullPolls = 0;
    (void)pyroApplyDiffuse(full, kStep, d, multigrid, &fullStats, [&fullPolls]() {
        ++fullPolls;

        return false;
    });
    EXPECT_TRUE(fullStats.converged);
    ASSERT_GT(fullStats.iterations, 0);
    EXPECT_GT(worstDifference(full, makeField()), 0.);

    // The pass polls once before building and once before the solve, so the third poll is the solve's own.
    SparseTileField stopped = makeField();
    PyroSolveStats stats;
    int polls = 0;
    (void)pyroApplyDiffuse(stopped, kStep, d, multigrid, &stats, [&polls]() {
        return ++polls > 2;
    });
    EXPECT_LT(polls, fullPolls);
    EXPECT_FALSE(stats.converged);
    EXPECT_EQ(worstDifference(stopped, makeField()), 0.);

    const std::shared_ptr<const PyroMicrosolverStep> step = diffuseStep(d);
    SparseTileField viaStep = makeField();
    pyroAddMicrosolverFields(viaStep, { step });
    PyroSubstep sub = substep(kStep);
    int stepPolls = 0;
    sub.aborted = [&stepPolls]() {
        ++stepPolls;

        return true;
    };
    step->applyCpu(viaStep, sub);
    EXPECT_GT(stepPolls, 0);
    EXPECT_EQ(worstDifference(viaStep, makeField()), 0.);

#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileField onGpu = makeField();
    pyroAddMicrosolverFields(onGpu, { step });
    SparseTileFieldGpu device;
    gpu::GpuStatus s = device.upload(vk, onGpu);
    ASSERT_TRUE(bool(s)) << s.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    s = vk.newRecordContext(context);
    ASSERT_TRUE(bool(s)) << s.message;
    {
        PyroMicrosolverGpu recorder(vk, context, std::function<bool()>());
        s = step->recordGpu(recorder, onGpu, device, sub);
    }
    EXPECT_FALSE(bool(s));
    EXPECT_TRUE(s.aborted) << s.message;
    s = context->submitAndWait();
    EXPECT_TRUE(bool(s)) << s.message;
    s = device.download(vk, onGpu);
    EXPECT_TRUE(bool(s)) << s.message;
    device.release();
    EXPECT_EQ(worstDifference(onGpu, makeField()), 0.);
#endif
}

TEST_F(PyroFieldPasses, InvalidDiffuseSettingsAreRefused)
{
    PyroDiffuseSettings d = diffuseOne(kPyroTemperatureField, -0.1);
    EXPECT_THROW(PyroDiffuseStep step(d), std::invalid_argument);
    d.fields[0].rate = 0.1;
    d.fields[0].name.clear();
    EXPECT_THROW(PyroDiffuseStep step(d), std::invalid_argument);
    d.fields[0].name = kSparseTileVelocityGridName;
    EXPECT_THROW(PyroDiffuseStep step(d), std::invalid_argument);
    d.fields[0].name = kPyroTemperatureField;
    d.tolerance = 0.;
    EXPECT_THROW(PyroDiffuseStep step(d), std::invalid_argument);
    d.tolerance = 1e-5;
    d.maxIterations = 0;
    EXPECT_THROW(PyroDiffuseStep step(d), std::invalid_argument);
    d.maxIterations = 1;
    EXPECT_NO_THROW(PyroDiffuseStep step(d));
}

TEST_F(PyroFieldPasses, DiffuseGpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    PyroDiffuseSettings d = diffuseOne(kPyroTemperatureField, 0.05);
    PyroDiffuseField density;
    density.name = kPyroDensityField;
    density.rate = 0.02;
    d.fields.push_back(density);
    PyroDiffuseField color;
    color.name = kColorField;
    color.rate = pyroDiffusionForBlur(0.1);
    d.fields.push_back(color);
    EXPECT_LT(cpuGpuDifference(*rt, diffuseStep(d)), 1e-4);
#endif
}

namespace {

constexpr const char* kStencilField = "mask";
constexpr int kStencilEdge = 12;

// @p field with a stencil open (0.9) at i < kStencilEdge, or everywhere with @p allOpen, and
// closed (0.1) elsewhere; the temperature and colour are 0 at i >= kStencilEdge, so any flux across
// the edge would show in the sums.
SparseTileField
stencilledField(SparseTileField field,
                bool allOpen)
{
    const int mask = field.addScalarField(kStencilField, 0.f);
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    const int color = field.vectorFieldIndex(kColorField);
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                const bool open = allOpen || (i < kStencilEdge);
                (void)field.setScalarValue(mask, i, j, k, open ? 0.9f : 0.1f);
                if (i >= kStencilEdge) {
                    (void)field.setScalarValue(temperature, i, j, k, 0.f);
                    (void)field.setVectorValue(color, i, j, k, { 0.f, 0.f, 0.f });
                }
            }
        }
    }

    return field;
}

PyroDiffuseSettings
stencilledDiffusion()
{
    PyroDiffuseSettings d = diffuseOne(kPyroTemperatureField, 0.05);
    PyroDiffuseField color;
    color.name = kColorField;
    color.rate = 0.05;
    d.fields.push_back(color);
    d.stencil.field = kStencilField;

    return d;
}

// The sums of the temperature and the colour's components over the voxels at i < kStencilEdge.
std::array<double, 4>
openSums(const SparseTileField& field)
{
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    const int color = field.vectorFieldIndex(kColorField);
    std::array<double, 4> sums = { 0., 0., 0., 0. };
    for (int i = 0; i < kStencilEdge; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                sums[0] += field.scalarValue(temperature, i, j, k);
                const SparseTileVec3f c = field.vectorValue(color, i, j, k);
                for (int n = 0; n < 3; ++n) {
                    sums[static_cast<std::size_t>(n + 1)] += c[static_cast<std::size_t>(n)];
                }
            }
        }
    }

    return sums;
}

} // namespace

TEST_F(PyroFieldPasses, AStencilKeepsClosedVoxelsAndNothingCrossesItsEdge)
{
    const SparseTileField before = stencilledField(makeField(), false);
    SparseTileField field = before;
    PyroMultigrid multigrid;
    PyroSolveStats stats;
    const std::string note = pyroApplyDiffuse(field, kStep, stencilledDiffusion(), multigrid, &stats);
    EXPECT_TRUE(note.empty()) << note;
    EXPECT_TRUE(stats.converged);

    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    const int color = field.vectorFieldIndex(kColorField);
    double moved = 0.;
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                const float t = field.scalarValue(temperature, i, j, k);
                const SparseTileVec3f c = field.vectorValue(color, i, j, k);
                if (i >= kStencilEdge) {
                    ASSERT_EQ(before.scalarValue(temperature, i, j, k), t) << i << " " << j << " " << k;
                    ASSERT_TRUE(before.vectorValue(color, i, j, k) == c) << i << " " << j << " " << k;
                } else {
                    moved = std::max(moved, std::abs((double)t - (double)before.scalarValue(temperature, i, j, k)));
                }
            }
        }
    }
    EXPECT_GT(moved, 1e-3);
    const std::array<double, 4> was = openSums(before);
    const std::array<double, 4> now = openSums(field);
    for (std::size_t n = 0; n < was.size(); ++n) {
        EXPECT_NEAR(now[n], was[n], 1e-4 * was[n]) << n;
    }

    // Without the stencil the closed side warms up from the open one.
    SparseTileField unstencilled = before;
    PyroDiffuseSettings plain = stencilledDiffusion();
    plain.stencil.field.clear();
    (void)pyroApplyDiffuse(unstencilled, kStep, plain, multigrid);
    EXPECT_LT(openSums(unstencilled)[0], was[0] * (1. - 1e-3));
}

TEST_F(PyroFieldPasses, AnAllOpenStencilDiffusesAsNoStencil)
{
    const SparseTileField before = stencilledField(makeField(), true);
    SparseTileField stencilled = before;
    SparseTileField plain = before;
    PyroMultigrid multigrid;
    PyroDiffuseSettings d = stencilledDiffusion();
    (void)pyroApplyDiffuse(stencilled, kStep, d, multigrid);
    d.stencil.field.clear();
    (void)pyroApplyDiffuse(plain, kStep, d, multigrid);
    EXPECT_EQ(worstDifference(stencilled, plain), 0.);
    EXPECT_GT(worstDifference(stencilled, before), 1e-3);
}

TEST_F(PyroFieldPasses, AMissingDiffuseStencilDiffusesEverywhereWithANote)
{
    const SparseTileField before = stencilledField(makeField(), false);
    PyroDiffuseSettings d = stencilledDiffusion();
    SparseTileField plain = before;
    PyroMultigrid multigrid;
    d.stencil.field.clear();
    (void)pyroApplyDiffuse(plain, kStep, d, multigrid);
    d.stencil.field = "nowhere";
    const PyroDiffuseStep step(d);
    EXPECT_NE(step.note(before).find("nowhere"), std::string::npos) << step.note(before);
    SparseTileField field = before;
    runCpu(std::make_shared<PyroDiffuseStep>(d), field, kStep);
    EXPECT_EQ(worstDifference(field, plain), 0.);

    d.stencil.field = kColorField;
    EXPECT_NE(PyroDiffuseStep(d).note(before).find("vector"), std::string::npos) << PyroDiffuseStep(d).note(before);
}

TEST_F(PyroFieldPasses, StencilledDiffusionGpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    // Declared after the runtime, whose pool must outlive the buffers it holds.
    const std::shared_ptr<PyroDiffuseCache> cache = std::make_shared<PyroDiffuseCache>();
    const std::shared_ptr<const PyroMicrosolverStep> step = std::make_shared<PyroDiffuseStep>(stencilledDiffusion(), cache);
    // The same tiles with another open set: the cached hierarchy must be rebuilt for it.
    for (const bool allOpen : { false, true, false }) {
        const SparseTileField start = stencilledField(makeField(), allOpen);
        SparseTileField cpu = start;
        runCpu(step, cpu, kStep);
        SparseTileField gpu = start;
        ASSERT_TRUE(runGpu(*rt, step, gpu, kStep));
        EXPECT_LT(worstDifference(cpu, gpu), 1e-4) << "all open " << allOpen;
        if (!allOpen) {
            const int temperature = gpu.scalarFieldIndex(kPyroTemperatureField);
            for (int i = kStencilEdge; i < kN; ++i) {
                ASSERT_EQ(start.scalarValue(temperature, i, 3, 5), gpu.scalarValue(temperature, i, 3, 5)) << i;
            }
        }
    }
    cache->releaseGpu();
#endif
}

TEST_F(PyroFieldPasses, ASharedDiffuseCacheFollowsTheGpuDevice)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> first;
    std::unique_ptr<GpuParityRuntime> second;
    if (!createRuntime(first) || !createRuntime(second)) {
        return;
    }
    // Declared after the runtimes, whose pools must outlive the buffers it holds.
    const std::shared_ptr<PyroDiffuseCache> cache = std::make_shared<PyroDiffuseCache>();
    const std::shared_ptr<const PyroMicrosolverStep> step
        = std::make_shared<PyroDiffuseStep>(diffuseOne(kPyroTemperatureField, 0.05), cache);
    // Copies share the topology's identity, so only the device can make the cache prepare again.
    const SparseTileField start = makeField();
    SparseTileField expected = start;
    runCpu(step, expected, kStep);

    SparseTileField onFirst = start;
    ASSERT_TRUE(runGpu(*first, step, onFirst, kStep));
    EXPECT_LT(worstDifference(expected, onFirst), 1e-4);
    EXPECT_EQ(cache->preparedGeneration, first->runtime().generation());

    SparseTileField onSecond = start;
    ASSERT_TRUE(runGpu(*second, step, onSecond, kStep));
    EXPECT_LT(worstDifference(expected, onSecond), 1e-4);
    EXPECT_EQ(cache->preparedGeneration, second->runtime().generation());

    cache->releaseGpu();
    EXPECT_FALSE(cache->prepared);
    const gpu::GpuStatus recreated = second->runtime().recreate();
    ASSERT_TRUE(bool(recreated)) << recreated.message;
    SparseTileField afterRecreate = start;
    ASSERT_TRUE(runGpu(*second, step, afterRecreate, kStep));
    EXPECT_LT(worstDifference(expected, afterRecreate), 1e-4);
    EXPECT_EQ(cache->preparedGeneration, second->runtime().generation());
#endif
}
