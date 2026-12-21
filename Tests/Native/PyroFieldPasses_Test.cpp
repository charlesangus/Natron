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
constexpr double kStep = 1. / 24.;
constexpr int kTiles = 3;
constexpr int kN = kTiles * kSparseTileDim;
constexpr const char* kControl = "control";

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
        const int alpha = field.addScalarField(kPyroAlphaField, 0.f);
        const int color = field.addVectorField(kPyroColorField, { 1.f, 1.f, 1.f });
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
    static bool runGpu(GpuParityRuntime& rt,
                       const std::shared_ptr<const PyroMicrosolverStep>& step,
                       SparseTileField& field,
                       double dt)
    {
        pyroAddMicrosolverFields(field, { step });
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
            PyroMicrosolverGpu recorder(vk, context, std::function<bool()>());
            s = step->recordGpu(recorder, field, device, substep(dt));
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

PyroCombustionPassSettings
combustionFrom(const PyroFieldSettings& s,
               const PyroCombustionSettings& c)
{
    PyroCombustionPassSettings p;
    p.flame = c;
    p.emitDensity = s.density.emitFromFlame;
    p.densityOperation = s.density.operation;
    p.densityScale = s.density.emissionScale;
    p.densityFlame = s.density.flame;
    p.emitTemperature = s.temperature.emitFromFlame;
    p.temperatureOperation = s.temperature.operation;
    p.temperatureStrength = s.temperature.strength;
    p.temperatureScale = s.temperature.emissionScale;
    p.temperatureFlame = s.temperature.flame;

    return p;
}

PyroDissipateField
dissipateEntry(const std::string& name,
               double rate,
               const PyroControlSettings& control)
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

PyroDissipateSettings
dissipateFrom(const PyroFieldSettings& s)
{
    PyroDissipateSettings d;
    if (s.density.dissipate || s.density.clampBelow) {
        d.fields.push_back(dissipateEntry(kPyroDensityField, s.density.dissipate ? s.density.dissipation : 0., s.density.control));
    }
    d.clampBelow = s.density.clampBelow;
    d.clampThreshold = s.density.clampThreshold;
    if (s.temperature.coolingRate > 0.) {
        d.fields.push_back(dissipateEntry(kPyroTemperatureField, s.temperature.coolingRate, PyroControlSettings()));
    }
    if (s.color.create && (s.color.dissipation > 0.)) {
        PyroDissipateField alpha = dissipateEntry(kPyroAlphaField, s.color.dissipation, s.color.control);
        alpha.target = { s.color.defaultAlpha, 0.f, 0.f };
        d.fields.push_back(alpha);
        if (!s.color.onlyDissipateAlpha) {
            PyroDissipateField color = dissipateEntry(kPyroColorField, s.color.dissipation, s.color.control);
            color.type = PyroResidentField::Type::eVector;
            color.target = s.color.defaultColor;
            d.fields.push_back(color);
        }
    }

    return d;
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

void
emissionSettings(PyroFieldSettings& s,
                 PyroCombustionSettings& c,
                 PyroDensityEmission densityOperation,
                 PyroTemperatureEmission temperatureOperation)
{
    s.density.emitFromFlame = true;
    s.density.operation = densityOperation;
    s.density.emissionScale = 2.;
    s.density.flame.range = { 0.1, 0.9 };
    s.temperature.emitFromFlame = true;
    s.temperature.operation = temperatureOperation;
    s.temperature.strength = 3.;
    s.temperature.emissionScale = 4.;
    s.temperature.flame.remap = true;
    s.temperature.flame.ramp = rampedControl().remap.ramp;
    c.createFlame = true;
    c.flameLifespan = 0.5;
}

std::shared_ptr<const PyroMicrosolverStep>
combustionStep(const PyroCombustionPassSettings& settings)
{
    return std::make_shared<PyroCombustionStep>(settings);
}

std::shared_ptr<const PyroMicrosolverStep>
dissipateStep(const PyroDissipateSettings& settings)
{
    return std::make_shared<PyroDissipateStep>(settings);
}

} // namespace

TEST_F(PyroFieldPasses, CombustionEqualsTheFusedFlameUpdate)
{
    const PyroDensityEmission densityOps[] = { PyroDensityEmission::eMax, PyroDensityEmission::eAdd };
    const PyroTemperatureEmission temperatureOps[] = { PyroTemperatureEmission::ePull, PyroTemperatureEmission::eAdd };
    for (PyroDensityEmission densityOp : densityOps) {
        for (PyroTemperatureEmission temperatureOp : temperatureOps) {
            PyroFieldSettings s;
            PyroCombustionSettings c;
            emissionSettings(s, c, densityOp, temperatureOp);
            SparseTileField oracle = makeField();
            pyroApplyFieldsPointwise(oracle, kStep, s, c);
            SparseTileField pass = makeField();
            runCpu(combustionStep(combustionFrom(s, c)), pass, kStep);
            EXPECT_LT(worstDifference(oracle, pass), 1e-6) << int(densityOp) << " " << int(temperatureOp);
        }
    }
}

TEST_F(PyroFieldPasses, EachCombustionFeatureAloneEqualsTheFusedUpdate)
{
    for (int feature = 0; feature < 3; ++feature) {
        PyroFieldSettings s;
        PyroCombustionSettings c;
        s.density.emitFromFlame = feature == 0;
        s.density.flame.range = { 0.1, 0.9 };
        s.temperature.emitFromFlame = feature == 1;
        s.temperature.emissionScale = 2.;
        c.createFlame = feature == 2;
        c.flameLifespan = 0.25;
        SparseTileField oracle = makeField();
        pyroApplyFieldsPointwise(oracle, kStep, s, c);
        SparseTileField pass = makeField();
        runCpu(combustionStep(combustionFrom(s, c)), pass, kStep);
        EXPECT_LT(worstDifference(oracle, pass), 1e-6) << feature;
    }
}

TEST_F(PyroFieldPasses, ExpansionReadsTheFlameBeforeItBurns)
{
    PyroFieldSettings s;
    PyroCombustionSettings c;
    c.createFlame = true;
    c.flameLifespan = 0.5;
    c.addExpansion = true;
    c.expansionRate = 3.;
    c.expansionFlame.range = { 0.25, 0.75 };
    c.expansionFlame.remap = true;
    c.expansionFlame.ramp = rampedControl().remap.ramp;
    SparseTileField oracle = makeField();
    const int divergence = pyroApplyExpansion(oracle, c);
    ASSERT_GE(divergence, 0);
    pyroApplyFieldsPointwise(oracle, kStep, s, c);
    SparseTileField pass = makeField();
    runCpu(combustionStep(combustionFrom(s, c)), pass, kStep);
    EXPECT_LT(worstDifference(oracle, pass), 1e-6);

    c.createFlame = false;
    SparseTileField expansionOnly = makeField();
    (void)pyroApplyExpansion(expansionOnly, c);
    SparseTileField alone = makeField();
    runCpu(combustionStep(combustionFrom(s, c)), alone, kStep);
    EXPECT_LT(worstDifference(expansionOnly, alone), 1e-6);
}

TEST_F(PyroFieldPasses, DensityDissipationAndClampBelowEqualTheFusedUpdate)
{
    for (int variant = 0; variant < 3; ++variant) {
        PyroFieldSettings s;
        s.density.dissipate = variant != 1;
        s.density.dissipation = 0.6;
        s.density.clampBelow = variant != 0;
        s.density.clampThreshold = 0.5;
        if (variant == 2) {
            s.density.control = rampedControl();
        }
        SparseTileField oracle = makeField();
        pyroApplyFieldsPointwise(oracle, kStep, s, PyroCombustionSettings());
        SparseTileField pass = makeField();
        runCpu(dissipateStep(dissipateFrom(s)), pass, kStep);
        EXPECT_LT(worstDifference(oracle, pass), 1e-6) << variant;
    }
}

TEST_F(PyroFieldPasses, CoolingIsTemperatureDissipationAtTheFusedCoolingRate)
{
    for (double rate : { 0.15, 0.5, 0.9 }) {
        PyroFieldSettings s;
        s.temperature.coolingRate = rate;
        SparseTileField oracle = makeField();
        pyroApplyFieldsPointwise(oracle, kStep, s, PyroCombustionSettings());
        SparseTileField pass = makeField();
        const PyroDissipateSettings d = dissipateFrom(s);
        ASSERT_EQ(d.fields.size(), 1u);
        EXPECT_EQ(d.fields[0].target[0], 0.f);
        runCpu(dissipateStep(d), pass, kStep);
        EXPECT_LT(worstDifference(oracle, pass), 1e-6) << rate;
    }
}

TEST_F(PyroFieldPasses, ColourDissipationEqualsTheFusedUpdate)
{
    for (bool onlyAlpha : { true, false }) {
        PyroFieldSettings s;
        s.color.create = true;
        s.color.defaultColor = { 0.9f, 0.8f, 0.7f };
        s.color.defaultAlpha = 0.1f;
        s.color.dissipation = 0.4;
        s.color.onlyDissipateAlpha = onlyAlpha;
        s.color.control = rampedControl();
        SparseTileField oracle = makeField();
        pyroApplyFieldsPointwise(oracle, kStep, s, PyroCombustionSettings());
        SparseTileField pass = makeField();
        runCpu(dissipateStep(dissipateFrom(s)), pass, kStep);
        EXPECT_LT(worstDifference(oracle, pass), 1e-6) << onlyAlpha;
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
    color.name = kPyroColorField;
    color.type = PyroResidentField::Type::eVector;
    color.rate = rate;
    color.target = target;
    d.fields.push_back(color);
    const std::shared_ptr<const PyroMicrosolverStep> step = dissipateStep(d);
    for (int substeps : { 1, 7, 24 }) {
        SparseTileField field = makeField();
        const int densityIndex = field.scalarFieldIndex(kPyroDensityField);
        const int colorIndex = field.vectorFieldIndex(kPyroColorField);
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
    color.name = kPyroColorField;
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
    d.fields[0].name = kPyroColorField;
    SparseTileField field = makeField();
    EXPECT_THROW(pyroApplyDissipate(field, kStep, d), std::invalid_argument);

    PyroCombustionPassSettings c;
    c.flame.createFlame = true;
    c.flame.flameLifespan = 0.;
    EXPECT_THROW(PyroCombustionStep step(c), std::invalid_argument);
}

TEST_F(PyroFieldPasses, GpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    {
        PyroFieldSettings s;
        PyroCombustionSettings c;
        emissionSettings(s, c, PyroDensityEmission::eAdd, PyroTemperatureEmission::ePull);
        c.addExpansion = true;
        c.expansionRate = -2.;
        c.expansionFlame.range = { 0.3, 0.3 };
        EXPECT_LT(cpuGpuDifference(*rt, combustionStep(combustionFrom(s, c))), 1e-5) << "combustion";
        emissionSettings(s, c, PyroDensityEmission::eMax, PyroTemperatureEmission::eAdd);
        EXPECT_LT(cpuGpuDifference(*rt, combustionStep(combustionFrom(s, c))), 1e-5) << "combustion max/add";
    }
    {
        PyroFieldSettings s;
        s.density.dissipate = true;
        s.density.dissipation = 0.6;
        s.density.clampBelow = true;
        s.density.clampThreshold = 0.5;
        s.density.control = rampedControl();
        s.temperature.coolingRate = 0.3;
        s.color.create = true;
        s.color.defaultColor = { 0.9f, 0.8f, 0.7f };
        s.color.defaultAlpha = 0.1f;
        s.color.dissipation = 0.4;
        s.color.onlyDissipateAlpha = false;
        s.color.control.use = true;
        s.color.control.field = kControl;
        s.color.control.remap.range = { 0.6, 0.6 };
        EXPECT_LT(cpuGpuDifference(*rt, dissipateStep(dissipateFrom(s))), 1e-5) << "dissipate";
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
    const int color = field.addVectorField(kPyroColorField, { 0.f, 0.f, 0.f });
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
    const int color = field.vectorFieldIndex(kPyroColorField);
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

TEST_F(PyroFieldPasses, DiffusingTemperatureEqualsPyroDiffuseTemperature)
{
    PyroTemperatureSettings t;
    t.diffusion = 0.05;
    t.tolerance = kReachableTolerance;
    t.maxIterations = 200;
    SparseTileField expected = makeField();
    PyroMultigrid multigrid;
    const PyroSolveStats stats = pyroDiffuseTemperature(expected, kStep, t, multigrid);
    EXPECT_TRUE(stats.converged);

    SparseTileField field = makeField();
    PyroDiffuseSettings d = diffuseOne(kPyroTemperatureField, t.diffusion);
    runCpu(diffuseStep(d), field, kStep);
    EXPECT_LT(worstDifference(expected, field), 1e-6);
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    EXPECT_NE(makeField().scalarValue(temperature, 5, 5, 5), field.scalarValue(temperature, 5, 5, 5));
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
    PyroDiffuseSettings d = diffuseOne(kPyroColorField, 0.01);
    // The 1e-6 symmetry limits are tighter than a 1e-5 residual leaves the lopsided smoother error.
    d.tolerance = 1e-7;
    runCpu(diffuseStep(d), field, 1.);
    const int color = field.vectorFieldIndex(kPyroColorField);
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

TEST_F(PyroFieldPasses, ColourDiffusionSpreadsAsTheColourBlur)
{
    PyroColorSettings blur;
    blur.create = true;
    blur.blur = true;
    blur.blurRadius = 0.15;
    // A second of blur spreads by the radius, here 1.5 voxels: both variances should be 2.25.
    const double expected = (blur.blurRadius / kVoxel) * (blur.blurRadius / kVoxel);
    SparseTileField blurred = colourDelta({ 1.f, 1.f, 1.f });
    pyroFilterColor(blurred, 1., blur);
    PyroDiffuseSettings d = diffuseOne(kPyroColorField, pyroDiffusionForBlur(blur.blurRadius));
    d.tolerance = 1e-8;
    SparseTileField field = colourDelta({ 1.f, 1.f, 1.f });
    runCpu(diffuseStep(d), field, 1.);
    const ColourMoments a = colourMoments(blurred);
    const ColourMoments b = colourMoments(field);
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_NEAR(a.variance[axis], expected, 0.02 * expected) << axis;
        EXPECT_NEAR(b.variance[axis], expected, 0.02 * expected) << axis;
    }
    EXPECT_NEAR(b.sum[0], a.sum[0], 1e-3);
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
    color.name = kPyroColorField;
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
