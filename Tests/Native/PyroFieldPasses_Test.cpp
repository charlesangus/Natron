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
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroDissipate.h"
#include "Engine/Geo/Pyro/PyroFields.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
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
constexpr int kTiles = 3;
constexpr int kN = kTiles * kSparseTileDim;
constexpr const char* kControl = "control";

} // namespace

// Fields with every voxel distinct, and the comparisons the field passes are checked with.
class PyroFieldPasses : public ::testing::Test {
protected:
    static float wave(int i,
                      int j,
                      int k,
                      double phase)
    {
        return (float)(0.5 + 0.5 * std::sin(0.31 * i + 0.17 * j - 0.23 * k + phase));
    }

    // density, temperature, flame, control, alpha and Cd over a cube of kTiles tiles a side.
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

    // The largest difference over every field of either, as an absolute difference up to 1 and a
    // relative one above; 1e30 when a field of one is missing from the other.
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

    // Runs @p step as the stepper does: its fields added first, then the step.
    static void runCpu(const std::shared_ptr<const PyroMicrosolverStep>& step,
                       SparseTileField& field,
                       double dt)
    {
        pyroAddMicrosolverFields(field, { step });
        step->applyCpu(field, substep(dt));
    }

#ifdef NATRON_HAVE_GPU
    // Runs @p step on the upload of @p field and downloads the result into it; false on a failure.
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

    // The largest difference between @p step run on the CPU and on the GPU from makeField().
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

// The combustion pass doing what @p s and @p c have the flame part of the round-1 updates do.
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

// The dissipation pass doing what @p s has the round-1 updates do after the flame part.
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

// Settings with every combustion feature on, in the given operations.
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

TEST_F(PyroFieldPasses, CombustionEqualsTheRoundOneFlameUpdate)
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

TEST_F(PyroFieldPasses, EachCombustionFeatureAloneEqualsTheRoundOneUpdate)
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

TEST_F(PyroFieldPasses, DensityDissipationAndClampBelowEqualTheRoundOneUpdate)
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

TEST_F(PyroFieldPasses, CoolingIsTemperatureDissipationAtTheRoundOneCoolingRate)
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

TEST_F(PyroFieldPasses, ColourDissipationEqualsTheRoundOneUpdate)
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
