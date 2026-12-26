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

void
expectDissipation(SparseTileField& field,
                  double dt,
                  const PyroDissipateField& f)
{
    const bool scalar = f.type == PyroResidentField::Type::eScalar;
    float* data = scalar ? field.scalarData(field.scalarFieldIndex(f.name)) : field.vectorData(field.vectorFieldIndex(f.name));
    const float* control = f.control.empty() ? nullptr : field.scalarData(field.scalarFieldIndex(f.control));
    const std::size_t stride = scalar ? 1 : 3;
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        const double weight = control ? expectedWeight(f.controlRemap, control[i]) : 1.;
        const double keep = std::pow(1. - std::clamp(f.rate * weight, 0., 1.), dt);
        for (std::size_t c = 0; c < stride; ++c) {
            data[i * stride + c] = (float)(f.target[c] + (data[i * stride + c] - f.target[c]) * keep);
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
    f.rate = rate;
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
    density.rate = rate;
    d.fields.push_back(density);
    PyroDissipateField color;
    color.name = kColorField;
    color.type = PyroResidentField::Type::eVector;
    color.rate = rate;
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
    fuel.rate = 0.5;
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
    controlled.rate = 0.5;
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
    density.rate = 0.5;
    density.control = "fuel";
    d.fields.push_back(density);
    PyroDissipateField fuel;
    fuel.name = "fuel";
    fuel.rate = 0.5;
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
    density.rate = 0.5;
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
    f.rate = -0.1;
    d.fields.push_back(f);
    EXPECT_THROW(PyroDissipateStep step(d), std::invalid_argument);
    d.fields[0].rate = 0.1;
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
