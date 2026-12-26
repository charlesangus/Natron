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
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/NativeGpuParity.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/Pyro/PyroDiffuse.h"
#include "Engine/Geo/Pyro/PyroDissipate.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Pyro/PyroBuoyancy.h"
#include "Engine/Nodes/Pyro/PyroDiffuse.h"
#include "Engine/Nodes/Pyro/PyroDissipate.h"
#include "Engine/Nodes/Pyro/PyroFieldForce.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/Nodes/Pyro/PyroSourceNode.h"
#include "Engine/Nodes/Pyro/PyroWind.h"
#include "Engine/Nodes/Pyro/VolumeRasterizeAttributes.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.1;
constexpr int kTiles = 3;
constexpr int kN = kTiles * kSparseTileDim;
constexpr double kSolveVoxel = 0.2;
constexpr int kForcesInput = 2;
constexpr const char* kControl = "control";
constexpr const char* kMissing = "smoke";

/** @brief A field over a cube of kTiles tiles a side, its density and temperature at 1. */
SparseTileField
cubeField()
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
    for (int i = 0; i < kN; ++i) {
        for (int j = 0; j < kN; ++j) {
            for (int k = 0; k < kN; ++k) {
                (void)field.setScalarValue(density, i, j, k, 1.f);
                (void)field.setScalarValue(temperature, i, j, k, 1.f);
            }
        }
    }

    return field;
}

// Calls @p fn with the index coordinates and data offset of every active voxel.
void
forEachVoxel(const SparseTileField& field,
             const std::function<void(int i, int j, int k, std::size_t at)>& fn)
{
    for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
        const SparseTileCoord c = field.topology().coordOf(static_cast<std::int32_t>(slot));
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    fn(c.x * kSparseTileDim + x, c.y * kSparseTileDim + y, c.z * kSparseTileDim + z,
                       slot * kSparseTileVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z)));
                }
            }
        }
    }
}

double
totalOf(const SparseTileField& field,
        const std::string& name)
{
    const float* data = field.scalarData(field.scalarFieldIndex(name));
    double total = 0.;
    for (std::size_t at = 0; at < field.tileCount() * kSparseTileVoxels; ++at) {
        total += data[at];
    }

    return total;
}

double
peakOf(const SparseTileField& field,
       const std::string& name)
{
    const float* data = field.scalarData(field.scalarFieldIndex(name));

    return *std::max_element(data, data + field.tileCount() * kSparseTileVoxels);
}

// The stepper adds a step's resident fields, then runs it substep by substep.
void
runFor(const PyroMicrosolverStepConstPtr& step,
       SparseTileField& field,
       double seconds,
       int substeps)
{
    pyroAddMicrosolverFields(field, { step });
    PyroSubstep sub;
    sub.dt = seconds / substeps;
    for (int s = 0; s < substeps; ++s) {
        sub.index = s;
        step->applyCpu(field, sub);
    }
}

PyroDissipateField
row(const std::string& name,
    double rate)
{
    PyroDissipateField f;
    f.name = name;
    f.amount = rate;

    return f;
}

PyroDissipateNodeSettings
rows(const std::vector<PyroDissipateField>& fields)
{
    PyroDissipateNodeSettings s;
    s.fields.fields = fields;

    return s;
}

} // namespace

TEST(PyroDissipateStep, ARowDecaysByItsRatePerSecondWhateverTheSubsteps)
{
    const PyroMicrosolverStepConstPtr step = PyroDissipate::makeDissipateStep(rows({ row(kPyroDensityField, 0.1) }));
    ASSERT_TRUE(step != NULL);
    for (const int substeps : { 1, 24 }) {
        SparseTileField field = cubeField();
        runFor(step, field, 2., substeps);
        EXPECT_NEAR(0.81, peakOf(field, kPyroDensityField), 1e-5) << substeps;
        EXPECT_NEAR(0.81 * kN * kN * kN, totalOf(field, kPyroDensityField), 1e-3 * kN * kN * kN) << substeps;
        EXPECT_EQ(1., peakOf(field, kPyroTemperatureField)) << substeps;
    }
}

TEST(PyroDissipateStep, AControlFieldMasksTheRate)
{
    PyroDissipateField f = row(kPyroDensityField, 0.5);
    f.control = kControl;
    const PyroMicrosolverStepConstPtr step = PyroDissipate::makeDissipateStep(rows({ f }));
    ASSERT_TRUE(step != NULL);
    SparseTileField field = cubeField();
    const int control = field.addScalarField(kControl, 0.f);
    forEachVoxel(field, [&](int i, int j, int k, std::size_t /*at*/) {
        (void)field.setScalarValue(control, i, j, k, (i < kN / 2) ? 0.f : 1.f);
    });
    runFor(step, field, 1., 4);

    const float* density = field.scalarData(field.scalarFieldIndex(kPyroDensityField));
    int masked = 0;
    int faded = 0;
    forEachVoxel(field, [&](int i, int /*j*/, int /*k*/, std::size_t at) {
        if (i < kN / 2) {
            masked += (density[at] == 1.f) ? 1 : 0;
        } else {
            faded += (std::abs(density[at] - 0.5f) < 1e-5f) ? 1 : 0;
        }
    });
    EXPECT_EQ(kN * kN * kN / 2, masked);
    EXPECT_EQ(kN * kN * kN / 2, faded);
}

TEST(PyroDissipateStep, AMissingFieldIsNotedAndNeverCreated)
{
    PyroDissipateNodeSettings s = rows({ row(kMissing, 0.5), row(kPyroDensityField, 0.5) });
    s.color.fields.push_back(row(kPyroDissipateAlphaField, 0.5));
    const PyroMicrosolverStepConstPtr step = PyroDissipate::makeDissipateStep(s);
    ASSERT_TRUE(step != NULL);
    SparseTileField field = cubeField();
    const std::string note = step->note(field);
    EXPECT_NE(std::string::npos, note.find(kMissing)) << note;
    EXPECT_NE(std::string::npos, note.find(kPyroDissipateAlphaField)) << note;

    runFor(step, field, 1., 2);
    EXPECT_LT(field.scalarFieldIndex(kMissing), 0);
    EXPECT_LT(field.vectorFieldIndex(kMissing), 0);
    EXPECT_LT(field.scalarFieldIndex(kPyroDissipateAlphaField), 0);
    EXPECT_NEAR(0.5, peakOf(field, kPyroDensityField), 1e-5);
}

TEST(PyroDissipateStep, AVectorFieldDissipatesEachComponent)
{
    const PyroMicrosolverStepConstPtr step = PyroDissipate::makeDissipateStep(rows({ row(kPyroDissipateColorField, 0.5) }));
    ASSERT_TRUE(step != NULL);
    SparseTileField field = cubeField();
    const int color = field.addVectorField(kPyroDissipateColorField, { 0.2f, 0.6f, 1.f });
    runFor(step, field, 1., 3);

    const float* data = field.vectorData(color);
    const float expected[3] = { 0.1f, 0.3f, 0.5f };
    for (std::size_t at = 0; at < field.tileCount() * kSparseTileVoxels; ++at) {
        for (std::size_t c = 0; c < 3; ++c) {
            ASSERT_NEAR(expected[c], data[at * 3 + c], 1e-5) << "component " << c;
        }
    }
}

TEST(PyroDissipateStep, ClampBelowZeroesWhatFallsUnderTheThreshold)
{
    PyroDissipateNodeSettings s = rows({ row(kPyroDensityField, 0.1) });
    s.fields.clampBelow = true;
    s.fields.clampThreshold = 0.05;
    const PyroMicrosolverStepConstPtr step = PyroDissipate::makeDissipateStep(s);
    ASSERT_TRUE(step != NULL);
    SparseTileField field = cubeField();
    const int density = field.scalarFieldIndex(kPyroDensityField);
    forEachVoxel(field, [&](int i, int j, int k, std::size_t /*at*/) {
        (void)field.setScalarValue(density, i, j, k, (i < kN / 2) ? 0.01f : 1.f);
    });
    runFor(step, field, 1., 1);

    const float* data = field.scalarData(density);
    forEachVoxel(field, [&](int i, int /*j*/, int /*k*/, std::size_t at) {
        EXPECT_NEAR((i < kN / 2) ? 0. : 0.9, data[at], 1e-5);
    });
}

TEST(PyroDissipateStep, ClampBelowSparesAFieldWhoseClampIsOff)
{
    PyroDissipateField temperature = row(kPyroTemperatureField, 0.1);
    temperature.clamp = false;
    PyroDissipateNodeSettings s = rows({ temperature });
    s.fields.clampBelow = true;
    s.fields.clampThreshold = 0.05;
    const PyroMicrosolverStepConstPtr step = PyroDissipate::makeDissipateStep(s);
    ASSERT_TRUE(step != NULL);
    SparseTileField field = cubeField();
    const int index = field.scalarFieldIndex(kPyroTemperatureField);
    forEachVoxel(field, [&](int i, int j, int k, std::size_t /*at*/) {
        (void)field.setScalarValue(index, i, j, k, (i < kN / 2) ? -1.f : 0.01f);
    });
    runFor(step, field, 1., 1);

    const float* data = field.scalarData(index);
    forEachVoxel(field, [&](int i, int /*j*/, int /*k*/, std::size_t at) {
        EXPECT_NEAR((i < kN / 2) ? -0.9 : 0.009, data[at], 1e-5);
    });
}

TEST(PyroDissipateStep, NothingToDissipateMakesNoStep)
{
    EXPECT_TRUE(PyroDissipate::makeDissipateStep(PyroDissipateNodeSettings()) == NULL);
}

class PyroFieldNodesTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    template <typename T>
    static std::shared_ptr<T> effect(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<T>(node->getEffectInstance());
    }

    static std::string rowKnob(const char* group,
                               int block,
                               const char* stem)
    {
        return NativeKnobRepeat::groupKnobName(group, block, stem);
    }

    static void setChoice(const NodePtr& node,
                          const std::string& name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setBool(const NodePtr& node,
                        const std::string& name,
                        bool value)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setInt(const NodePtr& node,
                       const std::string& name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setString(const NodePtr& node,
                          const std::string& name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    // A KnobColor is no KnobDouble, but both hold doubles.
    static void setDouble(const NodePtr& node,
                          const std::string& name,
                          double value,
                          int dimension = 0)
    {
        KnobDoubleBasePtr knob = std::dynamic_pointer_cast<KnobDoubleBase>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    static double doubleOf(const NodePtr& node,
                           const std::string& name,
                           int dimension = 0)
    {
        KnobDoubleBasePtr knob = std::dynamic_pointer_cast<KnobDoubleBase>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue(dimension) : 0.;
    }

    static int intOf(const NodePtr& node,
                     const std::string& name)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue() : 0;
    }

    static bool boolOf(const NodePtr& node,
                       const std::string& name)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue() : false;
    }

    static std::string stringOf(const NodePtr& node,
                                const std::string& name)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue() : std::string();
    }

    static bool secret(const NodePtr& node,
                       const std::string& name)
    {
        const KnobIPtr knob = node->getKnobByName(name);
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getIsSecret() : false;
    }

    static bool enabled(const NodePtr& node,
                        const std::string& name)
    {
        const KnobIPtr knob = node->getKnobByName(name);
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->isEnabled(0) : false;
    }

    static void expectLabel(const NodePtr& node,
                            const std::string& name,
                            const std::string& label)
    {
        const KnobIPtr knob = node->getKnobByName(name);
        ASSERT_TRUE(knob != NULL) << name;
        EXPECT_EQ(label, knob->getLabel()) << name;
    }

    // A sphere of `radius` around the origin, as a fog volume named density.
    NodePtr sphereVolume(double radius)
    {
        NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr volume = add(PLUGINID_NATRON_VDBFROMPOLYGONS);
        if (!sphere || !volume) {
            return NodePtr();
        }
        setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
        setDouble(sphere, kGeoPrimitiveParamSphereRadius, radius);
        connectNodes(sphere, volume, 0, true);
        setBool(volume, kVDBFromPolygonsParamFogVDB, true);
        setBool(volume, kVDBFromPolygonsParamDistanceVDB, false);
        setDouble(volume, kVDBFromPolygonsParamVoxelSize, kSolveVoxel);

        return volume;
    }

    // A CPU PyroSolver, its box 2.4 wide around the origin, sourcing density and temperature from `source`.
    NodePtr hotSolverOn(const NodePtr& source)
    {
        NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
        if (!node) {
            return node;
        }
        connectNodes(source, node, 0, true);
        setDouble(node, kPyroSolverParamVoxelSize, kSolveVoxel);
        setChoice(node, kPyroSolverParamSimulationType, (int)ePyroSimulationSparse);
        setChoice(node, kPyroSolverParamUseGpu, (int)ePyroUseGpuOff);
        for (int d = 0; d < 3; ++d) {
            setDouble(node, kPyroSolverParamSize, 2.4, d);
            setDouble(node, kPyroSolverParamCenter, 0., d);
        }
        setString(node, rowKnob(kPyroSolverSourceGroup, 2, kPyroSolverSourceVolume), kPyroDensityField);

        return node;
    }

    // The import only fills fields the target already holds, so any beyond density and temperature are named here.
    SparseTileField fieldAt(const NodePtr& node,
                            double time,
                            const std::vector<std::string>& extraScalars = std::vector<std::string>())
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), false), &detail, &error))
            << error;
        SparseTileField field = pyroMakeField(kSolveVoxel, 1.);
        for (const std::string& name : extraScalars) {
            (void)field.addScalarField(name, 0.f);
        }
        EXPECT_TRUE(detail != NULL);
        if (detail) {
            EXPECT_TRUE(sparseTileImportFromDetail(field, *detail, &error)) << error;
        }

        return field;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(PyroFieldNodesTest, DissipateKnobsKeepTheirScriptNamesLabelsAndDefaults)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    const char* g = kPyroDissipateFieldGroup;

    expectLabel(node, kPyroDissipateParamFieldsToDissipate, "Fields To Dissipate");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldName), "Field");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldDissipationRate), "Dissipation Rate");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldUseControlField), "Use Control Field");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldControlField), "Control Field");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldControlRange), "Control Range");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldComputeControlRange), "Compute Control Range");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldRemapControlField), "Remap Control Field");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldControlRamp), "Control Ramp");
    expectLabel(node, kPyroDissipateParamClampBelow, "Clamp Below");
    expectLabel(node, kPyroDissipateParamClampThreshold, "Clamp Threshold");
    expectLabel(node, kPyroDissipateParamDefaultColor, "Default Color");
    expectLabel(node, kPyroDissipateParamDefaultAlpha, "Default Alpha");
    expectLabel(node, kPyroDissipateParamColorDissipation, "Color Dissipation");
    expectLabel(node, kPyroDissipateParamOnlyDissipateAlpha, "Only Dissipate Alpha");
    expectLabel(node, kPyroDissipateParamColorControlField, "Color Control Field");
    expectLabel(node, kPyroDissipateParamColorControlRange, "Color Control Range");
    expectLabel(node, kPyroDissipateParamComputeColorControlRange, "Compute Color Control Range");
    expectLabel(node, kPyroDissipateParamRemapColorControlField, "Remap Color Control Field");
    expectLabel(node, kPyroDissipateParamColorControlFieldRamp, "Color Control Field Ramp");

    EXPECT_EQ(2, intOf(node, kPyroDissipateParamFieldsToDissipate));
    EXPECT_EQ(std::string(kPyroDensityField), stringOf(node, rowKnob(g, 1, kPyroDissipateFieldName)));
    EXPECT_EQ(0.1, doubleOf(node, rowKnob(g, 1, kPyroDissipateFieldDissipationRate)));
    EXPECT_EQ(std::string(kPyroTemperatureField), stringOf(node, rowKnob(g, 2, kPyroDissipateFieldName)));
    EXPECT_EQ(0.5, doubleOf(node, rowKnob(g, 2, kPyroDissipateFieldDissipationRate)));
    EXPECT_FALSE(boolOf(node, rowKnob(g, 1, kPyroDissipateFieldUseControlField)));
    EXPECT_EQ(std::string(kPyroDensityField), stringOf(node, rowKnob(g, 1, kPyroDissipateFieldControlField)));
    EXPECT_EQ(0., doubleOf(node, rowKnob(g, 1, kPyroDissipateFieldControlRange), 0));
    EXPECT_EQ(1., doubleOf(node, rowKnob(g, 1, kPyroDissipateFieldControlRange), 1));
    EXPECT_FALSE(boolOf(node, kPyroDissipateParamClampBelow));
    EXPECT_EQ(0.001, doubleOf(node, kPyroDissipateParamClampThreshold));
    for (int d = 0; d < 3; ++d) {
        EXPECT_EQ(1., doubleOf(node, kPyroDissipateParamDefaultColor, d));
    }
    EXPECT_EQ(0., doubleOf(node, kPyroDissipateParamDefaultAlpha));
    EXPECT_EQ(0., doubleOf(node, kPyroDissipateParamColorDissipation));
    EXPECT_TRUE(boolOf(node, kPyroDissipateParamOnlyDissipateAlpha));
    EXPECT_EQ(std::string(kPyroDensityField), stringOf(node, kPyroDissipateParamColorControlField));
    EXPECT_FALSE(boolOf(node, kPyroDissipateParamRemapColorControlField));

    // A third row starts empty, so it dissipates nothing until named.
    setInt(node, kPyroDissipateParamFieldsToDissipate, 3);
    EXPECT_EQ(std::string(), stringOf(node, rowKnob(g, 3, kPyroDissipateFieldName)));
    EXPECT_EQ(0.1, doubleOf(node, rowKnob(g, 3, kPyroDissipateFieldDissipationRate)));

    // The controls follow the switches that make them matter.
    EXPECT_FALSE(enabled(node, rowKnob(g, 1, kPyroDissipateFieldControlField)));
    EXPECT_FALSE(enabled(node, rowKnob(g, 1, kPyroDissipateFieldControlRamp)));
    setBool(node, rowKnob(g, 1, kPyroDissipateFieldUseControlField), true);
    EXPECT_TRUE(enabled(node, rowKnob(g, 1, kPyroDissipateFieldControlField)));
    EXPECT_TRUE(enabled(node, rowKnob(g, 1, kPyroDissipateFieldControlRange)));
    EXPECT_FALSE(enabled(node, rowKnob(g, 1, kPyroDissipateFieldControlRamp)));
    setBool(node, rowKnob(g, 1, kPyroDissipateFieldRemapControlField), true);
    EXPECT_TRUE(enabled(node, rowKnob(g, 1, kPyroDissipateFieldControlRamp)));
    EXPECT_FALSE(enabled(node, rowKnob(g, 2, kPyroDissipateFieldControlField)));
    EXPECT_FALSE(enabled(node, kPyroDissipateParamClampThreshold));
    setBool(node, kPyroDissipateParamClampBelow, true);
    EXPECT_TRUE(enabled(node, kPyroDissipateParamClampThreshold));
    EXPECT_FALSE(enabled(node, kPyroDissipateParamDefaultColor));
    setBool(node, kPyroDissipateParamOnlyDissipateAlpha, false);
    EXPECT_TRUE(enabled(node, kPyroDissipateParamDefaultColor));
    EXPECT_FALSE(enabled(node, kPyroDissipateParamColorControlField));
    setBool(node, kPyroDissipateParamRemapColorControlField, true);
    EXPECT_TRUE(enabled(node, kPyroDissipateParamColorControlField));
    EXPECT_TRUE(enabled(node, kPyroDissipateParamColorControlFieldRamp));
}

TEST_F(PyroFieldNodesTest, DissipateModeGoalLimitAndBoundKnobsKeepTheirLabelsAndDefaults)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    const char* g = kPyroDissipateFieldGroup;

    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldMode), "Mode");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldSubtractionRate), "Subtraction Rate");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldLifespan), "Lifespan");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldHalfLife), "Half Life");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldGoalValue), "Goal Value");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldGoalColor), "Goal Color");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldUseGoalTolerance), "Use Goal Tolerance");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldGoalTolerance), "Goal Tolerance");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldUseMaximumLimit), "Use Maximum Limit");
    expectLabel(node, rowKnob(g, 1, kPyroDissipateFieldMaximumLimit), "Maximum Limit");
    expectLabel(node, rowKnob(g, 1, kPyroBoundParamUseBoundControl), "Use Bound Control");
    expectLabel(node, rowKnob(g, 1, kPyroBoundParamBoundDirection), "Bound Direction");
    expectLabel(node, rowKnob(g, 1, kPyroBoundParamBoundRange), "Bound Range");
    expectLabel(node, rowKnob(g, 1, kPyroBoundParamBoundControlRamp), "Bound Control Ramp");

    for (const int block : { 1, 2 }) {
        KnobChoicePtr mode = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(rowKnob(g, block, kPyroDissipateFieldMode)));
        ASSERT_TRUE(mode != NULL);
        EXPECT_EQ(0, mode->getValue());
        EXPECT_EQ(4, mode->getNumEntries());
        EXPECT_EQ(0.1, doubleOf(node, rowKnob(g, block, kPyroDissipateFieldSubtractionRate)));
        EXPECT_EQ(10., doubleOf(node, rowKnob(g, block, kPyroDissipateFieldLifespan)));
        EXPECT_EQ(5., doubleOf(node, rowKnob(g, block, kPyroDissipateFieldHalfLife)));
        EXPECT_EQ(0., doubleOf(node, rowKnob(g, block, kPyroDissipateFieldGoalValue)));
        for (int d = 0; d < 3; ++d) {
            EXPECT_EQ(0., doubleOf(node, rowKnob(g, block, kPyroDissipateFieldGoalColor), d));
        }
        EXPECT_FALSE(boolOf(node, rowKnob(g, block, kPyroDissipateFieldUseGoalTolerance)));
        EXPECT_EQ(0.001, doubleOf(node, rowKnob(g, block, kPyroDissipateFieldGoalTolerance)));
        EXPECT_FALSE(boolOf(node, rowKnob(g, block, kPyroDissipateFieldUseMaximumLimit)));
        EXPECT_EQ(1., doubleOf(node, rowKnob(g, block, kPyroDissipateFieldMaximumLimit)));
        EXPECT_FALSE(boolOf(node, rowKnob(g, block, kPyroBoundParamUseBoundControl)));
        KnobChoicePtr direction = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(rowKnob(g, block, kPyroBoundParamBoundDirection)));
        ASSERT_TRUE(direction != NULL);
        EXPECT_EQ(1, direction->getValue());
        EXPECT_EQ(0., doubleOf(node, rowKnob(g, block, kPyroBoundParamBoundRange), 0));
        EXPECT_EQ(1., doubleOf(node, rowKnob(g, block, kPyroBoundParamBoundRange), 1));
    }

    const std::shared_ptr<PyroDissipate> dissipate = effect<PyroDissipate>(node);
    ASSERT_TRUE(dissipate != NULL);
    const PyroDissipateNodeSettings s = dissipate->readSettings(1., ViewIdx(0));
    ASSERT_EQ(2u, s.fields.fields.size());
    const PyroDissipateField& f = s.fields.fields[0];
    EXPECT_TRUE(f.mode == PyroDissipateField::Mode::eRate);
    EXPECT_EQ(0.1, f.amount);
    EXPECT_FALSE(f.useTolerance);
    EXPECT_FALSE(f.useMax);
    EXPECT_FALSE(f.bound.use);
    EXPECT_EQ(1, f.bound.axis);
    ASSERT_EQ((std::size_t)kPyroControlRampSamples, f.bound.remap.ramp.size());
    EXPECT_NEAR(0., f.bound.remap.ramp.front(), 1e-6);
    EXPECT_NEAR(1., f.bound.remap.ramp.back(), 1e-6);
}

TEST_F(PyroFieldNodesTest, OnlyTheActiveModesKnobShowsAndTogglesEnableTheirKnobs)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    const char* g = kPyroDissipateFieldGroup;
    const char* const modeKnobs[] = { kPyroDissipateFieldDissipationRate, kPyroDissipateFieldSubtractionRate,
                                      kPyroDissipateFieldLifespan, kPyroDissipateFieldHalfLife };
    for (int mode = 0; mode < 4; ++mode) {
        setChoice(node, rowKnob(g, 1, kPyroDissipateFieldMode), mode);
        for (int m = 0; m < 4; ++m) {
            EXPECT_EQ(m != mode, secret(node, rowKnob(g, 1, modeKnobs[m]))) << "mode " << mode << ", knob " << modeKnobs[m];
        }
        EXPECT_FALSE(secret(node, rowKnob(g, 2, kPyroDissipateFieldDissipationRate))) << "mode " << mode;
    }

    const std::pair<const char*, std::vector<const char*>> toggles[] = {
        { kPyroDissipateFieldUseGoalTolerance, { kPyroDissipateFieldGoalTolerance } },
        { kPyroDissipateFieldUseMaximumLimit, { kPyroDissipateFieldMaximumLimit } },
        { kPyroBoundParamUseBoundControl, { kPyroBoundParamBoundDirection, kPyroBoundParamBoundRange, kPyroBoundParamBoundControlRamp } },
    };
    for (const std::pair<const char*, std::vector<const char*>>& t : toggles) {
        for (const char* knob : t.second) {
            EXPECT_FALSE(enabled(node, rowKnob(g, 1, knob))) << knob;
        }
        setBool(node, rowKnob(g, 1, t.first), true);
        for (const char* knob : t.second) {
            EXPECT_TRUE(enabled(node, rowKnob(g, 1, knob))) << knob;
            EXPECT_FALSE(enabled(node, rowKnob(g, 2, knob))) << knob;
        }
    }
}

TEST_F(PyroFieldNodesTest, EachModeResolvesToItsKernelAndAmount)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    const char* g = kPyroDissipateFieldGroup;
    setInt(node, kPyroDissipateParamFieldsToDissipate, 1);
    setDouble(node, rowKnob(g, 1, kPyroDissipateFieldDissipationRate), 0.3);
    setDouble(node, rowKnob(g, 1, kPyroDissipateFieldSubtractionRate), 0.2);
    setDouble(node, rowKnob(g, 1, kPyroDissipateFieldLifespan), 4.);
    setDouble(node, rowKnob(g, 1, kPyroDissipateFieldHalfLife), 2.);
    setDouble(node, rowKnob(g, 1, kPyroDissipateFieldGoalValue), 0.25);
    const std::shared_ptr<PyroDissipate> dissipate = effect<PyroDissipate>(node);
    ASSERT_TRUE(dissipate != NULL);

    struct Case {
        PyroDissipateField::Mode mode;
        double amount;
    };
    const Case cases[] = {
        { PyroDissipateField::Mode::eRate, 0.3 },
        { PyroDissipateField::Mode::eSubtract, 0.2 },
        { PyroDissipateField::Mode::eSubtract, 0.25 },
        { PyroDissipateField::Mode::eRate, 1. - std::exp2(-0.5) },
    };
    for (int mode = 0; mode < 4; ++mode) {
        setChoice(node, rowKnob(g, 1, kPyroDissipateFieldMode), mode);
        const PyroDissipateNodeSettings s = dissipate->readSettings(1., ViewIdx(0));
        ASSERT_EQ(1u, s.fields.fields.size());
        const PyroDissipateField& f = s.fields.fields[0];
        EXPECT_TRUE(f.mode == cases[mode].mode) << "mode " << mode;
        EXPECT_NEAR(cases[mode].amount, f.amount, 1e-12) << "mode " << mode;
        EXPECT_EQ(0.25f, f.target[0]) << "mode " << mode;
    }

    // Half-Life: the gap to the goal halves in one Half-Life, whatever the substeps.
    const PyroMicrosolverStepConstPtr step = dissipate->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(step != NULL);
    SparseTileField field = cubeField();
    runFor(step, field, 2., 7);
    EXPECT_NEAR(0.25 + 0.75 * 0.5, peakOf(field, kPyroDensityField), 1e-5);
}

TEST_F(PyroFieldNodesTest, AVectorRowMovesTowardItsGoalColorAndAScalarRowTowardItsGoalValue)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    const char* g = kPyroDissipateFieldGroup;
    setInt(node, kPyroDissipateParamFieldsToDissipate, 2);
    setString(node, rowKnob(g, 1, kPyroDissipateFieldName), kPyroDissipateColorField);
    setDouble(node, rowKnob(g, 1, kPyroDissipateFieldDissipationRate), 1.);
    const double goalColor[3] = { 0.2, 0.4, 0.8 };
    for (int d = 0; d < 3; ++d) {
        setDouble(node, rowKnob(g, 1, kPyroDissipateFieldGoalColor), goalColor[d], d);
    }
    setDouble(node, rowKnob(g, 1, kPyroDissipateFieldGoalValue), 0.9);
    setString(node, rowKnob(g, 2, kPyroDissipateFieldName), kPyroDensityField);
    setDouble(node, rowKnob(g, 2, kPyroDissipateFieldDissipationRate), 1.);
    setDouble(node, rowKnob(g, 2, kPyroDissipateFieldGoalValue), 0.3);
    setDouble(node, rowKnob(g, 2, kPyroDissipateFieldGoalColor), 0.7, 0);
    const std::shared_ptr<PyroDissipate> dissipate = effect<PyroDissipate>(node);
    ASSERT_TRUE(dissipate != NULL);
    const PyroMicrosolverStepConstPtr step = dissipate->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(step != NULL);

    SparseTileField field = cubeField();
    const int color = field.addVectorField(kPyroDissipateColorField, { 1.f, 1.f, 1.f });
    runFor(step, field, 1., 2);
    const float* cd = field.vectorData(color);
    for (std::size_t c = 0; c < 3; ++c) {
        EXPECT_NEAR(goalColor[c], cd[c], 1e-6) << "component " << c;
    }
    EXPECT_NEAR(0.3, peakOf(field, kPyroDensityField), 1e-6);
}

TEST_F(PyroFieldNodesTest, DefaultRowsThinDensityAndCoolTemperature)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroDissipate> dissipate = effect<PyroDissipate>(node);
    ASSERT_TRUE(dissipate != NULL);
    const PyroDissipateNodeSettings s = dissipate->readSettings(1., ViewIdx(0));
    ASSERT_EQ(2u, s.fields.fields.size());
    EXPECT_TRUE(s.color.fields.empty());
    EXPECT_TRUE(s.fields.fields[0].control.empty());

    const PyroMicrosolverStepConstPtr step = dissipate->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(step != NULL);
    SparseTileField field = cubeField();
    runFor(step, field, 1., 6);
    EXPECT_NEAR(0.9, peakOf(field, kPyroDensityField), 1e-5);
    EXPECT_NEAR(0.5, peakOf(field, kPyroTemperatureField), 1e-5);
    EXPECT_FALSE(step->startsMotion());
}

TEST_F(PyroFieldNodesTest, ClampBelowAppliesToDensityOnly)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    setBool(node, kPyroDissipateParamClampBelow, true);
    const std::shared_ptr<PyroDissipate> dissipate = effect<PyroDissipate>(node);
    ASSERT_TRUE(dissipate != NULL);
    const PyroDissipateNodeSettings s = dissipate->readSettings(1., ViewIdx(0));
    EXPECT_TRUE(s.fields.clampBelow);
    ASSERT_EQ(2u, s.fields.fields.size());
    EXPECT_EQ(std::string(kPyroDensityField), s.fields.fields[0].name);
    EXPECT_TRUE(s.fields.fields[0].clamp);
    EXPECT_EQ(std::string(kPyroTemperatureField), s.fields.fields[1].name);
    EXPECT_FALSE(s.fields.fields[1].clamp);

    const PyroMicrosolverStepConstPtr step = dissipate->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(step != NULL);
    SparseTileField field = cubeField();
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    forEachVoxel(field, [&](int i, int j, int k, std::size_t /*at*/) {
        (void)field.setScalarValue(temperature, i, j, k, -1.f);
    });
    runFor(step, field, 1., 2);
    const float* data = field.scalarData(temperature);
    EXPECT_NEAR(-0.5, data[0], 1e-5);
}

TEST_F(PyroFieldNodesTest, ARowWithSeveralNamesListsEachOfThem)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    const char* g = kPyroDissipateFieldGroup;
    setInt(node, kPyroDissipateParamFieldsToDissipate, 1);
    setString(node, rowKnob(g, 1, kPyroDissipateFieldName), std::string(kPyroDensityField) + " " + kPyroTemperatureField);
    setDouble(node, rowKnob(g, 1, kPyroDissipateFieldDissipationRate), 0.5);
    const std::shared_ptr<PyroDissipate> dissipate = effect<PyroDissipate>(node);
    ASSERT_TRUE(dissipate != NULL);
    const PyroDissipateNodeSettings s = dissipate->readSettings(1., ViewIdx(0));
    ASSERT_EQ(2u, s.fields.fields.size());
    EXPECT_EQ(std::string(kPyroDensityField), s.fields.fields[0].name);
    EXPECT_EQ(std::string(kPyroTemperatureField), s.fields.fields[1].name);
    for (const PyroDissipateField& f : s.fields.fields) {
        EXPECT_EQ(0.5, f.amount) << f.name;
    }

    NodePtr diffuseNode = add(PLUGINID_NATRON_PYRODIFFUSE);
    ASSERT_TRUE(diffuseNode != NULL);
    setString(diffuseNode, rowKnob(kPyroDiffuseFieldGroup, 1, kPyroDiffuseFieldName), std::string(kPyroTemperatureField) + " " + kPyroDensityField);
    setDouble(diffuseNode, rowKnob(kPyroDiffuseFieldGroup, 1, kPyroDiffuseFieldRate), 0.02);
    const std::shared_ptr<PyroDiffuse> diffuse = effect<PyroDiffuse>(diffuseNode);
    ASSERT_TRUE(diffuse != NULL);
    const PyroDiffuseSettings d = diffuse->readSettings(1., ViewIdx(0));
    ASSERT_EQ(2u, d.fields.size());
    EXPECT_EQ(std::string(kPyroTemperatureField), d.fields[0].name);
    EXPECT_EQ(std::string(kPyroDensityField), d.fields[1].name);
    EXPECT_EQ(0.02, d.fields[1].rate);
}

TEST_F(PyroFieldNodesTest, ARowsControlFieldScalesItsRate)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    const char* g = kPyroDissipateFieldGroup;
    setInt(node, kPyroDissipateParamFieldsToDissipate, 1);
    setDouble(node, rowKnob(g, 1, kPyroDissipateFieldDissipationRate), 0.5);
    setBool(node, rowKnob(g, 1, kPyroDissipateFieldUseControlField), true);
    setString(node, rowKnob(g, 1, kPyroDissipateFieldControlField), kControl);
    const std::shared_ptr<PyroDissipate> dissipate = effect<PyroDissipate>(node);
    ASSERT_TRUE(dissipate != NULL);
    const PyroMicrosolverStepConstPtr step = dissipate->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(step != NULL);

    SparseTileField field = cubeField();
    const int control = field.addScalarField(kControl, 0.f);
    forEachVoxel(field, [&](int i, int j, int k, std::size_t /*at*/) {
        (void)field.setScalarValue(control, i, j, k, (i < kN / 2) ? 0.f : 1.f);
    });
    runFor(step, field, 1., 2);
    const float* density = field.scalarData(field.scalarFieldIndex(kPyroDensityField));
    forEachVoxel(field, [&](int i, int /*j*/, int /*k*/, std::size_t at) {
        EXPECT_NEAR((i < kN / 2) ? 1. : 0.5, density[at], 1e-5);
    });
}

TEST_F(PyroFieldNodesTest, ColourFadesTowardTheDefaults)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(node != NULL);
    setInt(node, kPyroDissipateParamFieldsToDissipate, 0);
    const std::shared_ptr<PyroDissipate> dissipate = effect<PyroDissipate>(node);
    ASSERT_TRUE(dissipate != NULL);
    EXPECT_TRUE(dissipate->makeStep(1., ViewIdx(0), PyroMicrosolverInputs()) == NULL);

    setDouble(node, kPyroDissipateParamColorDissipation, 0.5);
    setDouble(node, kPyroDissipateParamDefaultAlpha, 0.2);
    const double target[3] = { 0.2, 0.4, 0.6 };
    for (int d = 0; d < 3; ++d) {
        setDouble(node, kPyroDissipateParamDefaultColor, target[d], d);
    }
    for (const bool onlyAlpha : { true, false }) {
        setBool(node, kPyroDissipateParamOnlyDissipateAlpha, onlyAlpha);
        const PyroMicrosolverStepConstPtr step = dissipate->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
        ASSERT_TRUE(step != NULL);
        SparseTileField field = cubeField();
        const int alpha = field.addScalarField(kPyroDissipateAlphaField, 1.f);
        const int color = field.addVectorField(kPyroDissipateColorField, { 1.f, 1.f, 1.f });
        runFor(step, field, 1., 3);

        EXPECT_NEAR(0.6, field.scalarData(alpha)[0], 1e-5) << onlyAlpha;
        for (int d = 0; d < 3; ++d) {
            const double expected = onlyAlpha ? 1. : 0.5 * (1. + target[d]);
            EXPECT_NEAR(expected, field.vectorData(color)[d], 1e-5) << onlyAlpha << " component " << d;
        }
        EXPECT_EQ(1., peakOf(field, kPyroDensityField));
    }
}

TEST_F(PyroFieldNodesTest, DissipatedTemperatureCoolsAwayFromTheSource)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr plain = hotSolverOn(source);
    NodePtr cooled = hotSolverOn(source);
    ASSERT_TRUE(plain != NULL);
    ASSERT_TRUE(cooled != NULL);
    for (const NodePtr& solver : { plain, cooled }) {
        NodePtr buoyancy = add(PLUGINID_NATRON_PYROBUOYANCY);
        ASSERT_TRUE(buoyancy != NULL);
        if (solver == cooled) {
            NodePtr dissipate = add(PLUGINID_NATRON_PYRODISSIPATE);
            ASSERT_TRUE(dissipate != NULL);
            connectNodes(buoyancy, dissipate, 0, true);
            connectNodes(dissipate, solver, kForcesInput, true);
        } else {
            connectNodes(buoyancy, solver, kForcesInput, true);
        }
    }

    // Temperature away from the source: outside the sphere it is pulled to.
    const auto awayFromTheSource = [](const SparseTileField& field, double* total, double* peak) {
        *total = 0.;
        *peak = 0.;
        const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
        ASSERT_GE(temperature, 0);
        const float* data = field.scalarData(temperature);
        forEachVoxel(field, [&](int i, int j, int k, std::size_t at) {
            const SparseTileVec3d p = field.indexToWorld({ (double)i, (double)j, (double)k });
            if (std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]) > 0.5 + 2. * kSolveVoxel) {
                *total += data[at];
                *peak = std::max(*peak, (double)data[at]);
            }
        });
    };
    double plainTotal = 0.;
    double plainPeak = 0.;
    awayFromTheSource(fieldAt(plain, 12.), &plainTotal, &plainPeak);
    appPTR->removeAllCacheEntriesForHolder(plain.get(), true);
    double cooledTotal = 0.;
    double cooledPeak = 0.;
    awayFromTheSource(fieldAt(cooled, 12.), &cooledTotal, &cooledPeak);

    EXPECT_GT(plainTotal, 0.);
    EXPECT_LT(cooledTotal, 0.9 * plainTotal);
    EXPECT_LT(cooledPeak, plainPeak);
    EXPECT_LT(cooledPeak, 1.);
}

// PyroSource writes the alpha the fade reads, so the usual source chain is faded without renaming.
TEST_F(PyroFieldNodesTest, AlphaFromPyroSourceFadesWithColorDissipation)
{
    int alphaMenuIndex = 0;
    const std::vector<PyroSourceCommonAttribute>& common = pyroSourceCommonAttributes();
    for (std::size_t i = 0; i < common.size(); ++i) {
        if (std::string(common[i].id) == "alpha") {
            alphaMenuIndex = (int)i + 1;
        }
    }
    ASSERT_GT(alphaMenuIndex, 0);

    NodePtr sphere = add(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr source = add(PLUGINID_NATRON_PYROSOURCE);
    NodePtr raster = add(PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES);
    ASSERT_TRUE(sphere != NULL);
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(raster != NULL);
    setChoice(sphere, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
    setDouble(sphere, kGeoPrimitiveParamSphereRadius, 0.5);
    connectNodes(sphere, source, 0, true);
    setInt(source, kPyroSourceParamAttributes, 3);
    setChoice(source, rowKnob(kPyroSourceEntryGroup, 3, kPyroSourceEntryAttribute), alphaMenuIndex);
    setDouble(source, rowKnob(kPyroSourceEntryGroup, 3, kPyroSourceEntryDefaultValue), 1.);
    connectNodes(source, raster, 0, true);
    setString(raster, kVolumeRasterizeParamAttributes, std::string(kPyroDensityField) + " " + kPyroTemperatureField + " " + kPyroDissipateAlphaField);
    setDouble(raster, kVolumeRasterizeParamVoxelSize, kSolveVoxel);

    const auto solverOn = [&]() {
        NodePtr node = add(PLUGINID_NATRON_PYROSOLVER);
        if (!node) {
            return node;
        }
        connectNodes(raster, node, 0, true);
        setDouble(node, kPyroSolverParamVoxelSize, kSolveVoxel);
        setChoice(node, kPyroSolverParamSimulationType, (int)ePyroSimulationSparse);
        setChoice(node, kPyroSolverParamUseGpu, (int)ePyroUseGpuOff);
        for (int d = 0; d < 3; ++d) {
            setDouble(node, kPyroSolverParamSize, 2.4, d);
            setDouble(node, kPyroSolverParamCenter, 0., d);
        }
        setInt(node, kPyroSolverParamNumberOfSources, 3);
        setChoice(node, rowKnob(kPyroSolverSourceGroup, 3, kPyroSolverSourceOperation), (int)PyroSourceOperation::eMaximum);
        setChoice(node, rowKnob(kPyroSolverSourceGroup, 3, kPyroSolverSourceRank), (int)PyroSourceRank::eScalar);
        setString(node, rowKnob(kPyroSolverSourceGroup, 3, kPyroSolverSourceVolume), kPyroDissipateAlphaField);
        setString(node, rowKnob(kPyroSolverSourceGroup, 3, kPyroSolverSourceTargetField), kPyroDissipateAlphaField);
        setInt(node, kPyroSolverParamFieldsToExport, 4);
        setString(node, rowKnob(kPyroSolverExportGroup, 4, kPyroSolverExportField), kPyroDissipateAlphaField);

        return node;
    };
    NodePtr plain = solverOn();
    NodePtr faded = solverOn();
    ASSERT_TRUE(plain != NULL);
    ASSERT_TRUE(faded != NULL);
    NodePtr dissipate = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(dissipate != NULL);
    setInt(dissipate, kPyroDissipateParamFieldsToDissipate, 0);
    // A rate of 1 keeps none of the gap to Default Alpha, so whatever is sourced fades in the substep.
    setDouble(dissipate, kPyroDissipateParamColorDissipation, 1.);
    connectNodes(dissipate, faded, kForcesInput, true);

    const auto alphaPeak = [](const SparseTileField& field) {
        const int alpha = field.scalarFieldIndex(kPyroDissipateAlphaField);
        EXPECT_GE(alpha, 0) << "the solve holds no " << kPyroDissipateAlphaField << " field";
        if (alpha < 0) {
            return -1.;
        }
        const float* data = field.scalarData(alpha);

        return (double)*std::max_element(data, data + field.tileCount() * kSparseTileVoxels);
    };
    const double plainPeak = alphaPeak(fieldAt(plain, 3., { kPyroDissipateAlphaField }));
    appPTR->removeAllCacheEntriesForHolder(plain.get(), true);
    const double fadedPeak = alphaPeak(fieldAt(faded, 3., { kPyroDissipateAlphaField }));

    EXPECT_GT(plainPeak, 0.01);
    EXPECT_GE(fadedPeak, 0.);
    EXPECT_LT(fadedPeak, 1e-6);
}

TEST_F(PyroFieldNodesTest, DiffuseKnobsKeepTheirScriptNamesLabelsAndDefaults)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODIFFUSE);
    ASSERT_TRUE(node != NULL);
    const char* g = kPyroDiffuseFieldGroup;
    expectLabel(node, kPyroDiffuseParamFieldsToDiffuse, "Fields To Diffuse");
    expectLabel(node, rowKnob(g, 1, kPyroDiffuseFieldName), "Field");
    expectLabel(node, rowKnob(g, 1, kPyroDiffuseFieldRate), "Rate");
    expectLabel(node, kPyroDiffuseParamTolerance, "Tolerance");
    expectLabel(node, kPyroDiffuseParamMaxIterations, "Max Iterations");

    EXPECT_EQ(1, intOf(node, kPyroDiffuseParamFieldsToDiffuse));
    EXPECT_EQ(std::string(kPyroTemperatureField), stringOf(node, rowKnob(g, 1, kPyroDiffuseFieldName)));
    EXPECT_EQ(0., doubleOf(node, rowKnob(g, 1, kPyroDiffuseFieldRate)));
    EXPECT_EQ(1e-5, doubleOf(node, kPyroDiffuseParamTolerance));
    EXPECT_EQ(50, intOf(node, kPyroDiffuseParamMaxIterations));
    setInt(node, kPyroDiffuseParamFieldsToDiffuse, 2);
    EXPECT_EQ(std::string(), stringOf(node, rowKnob(g, 2, kPyroDiffuseFieldName)));

    // A rate of 0 diffuses nothing, so the defaults run no step.
    const std::shared_ptr<PyroDiffuse> diffuse = effect<PyroDiffuse>(node);
    ASSERT_TRUE(diffuse != NULL);
    EXPECT_TRUE(diffuse->makeStep(1., ViewIdx(0), PyroMicrosolverInputs()) == NULL);
}

TEST_F(PyroFieldNodesTest, StencilFieldIsEmptyByDefaultAndReachesEachStep)
{
    std::vector<NodePtr> nodes;
    for (const char* id : { PLUGINID_NATRON_PYROBUOYANCY, PLUGINID_NATRON_PYROWIND, PLUGINID_NATRON_PYROFIELDFORCE, PLUGINID_NATRON_PYRODIFFUSE }) {
        NodePtr node = add(id);
        ASSERT_TRUE(node != NULL) << id;
        expectLabel(node, kPyroMicrosolverParamStencilField, "Stencil Field");
        EXPECT_EQ(std::string(), stringOf(node, kPyroMicrosolverParamStencilField)) << id;
        setString(node, kPyroMicrosolverParamStencilField, "mask");
        nodes.push_back(node);
    }
    const std::shared_ptr<PyroBuoyancy> buoyancy = effect<PyroBuoyancy>(nodes[0]);
    const std::shared_ptr<PyroWind> wind = effect<PyroWind>(nodes[1]);
    const std::shared_ptr<PyroFieldForce> force = effect<PyroFieldForce>(nodes[2]);
    const std::shared_ptr<PyroDiffuse> diffuse = effect<PyroDiffuse>(nodes[3]);
    ASSERT_TRUE(buoyancy != NULL);
    ASSERT_TRUE(wind != NULL);
    ASSERT_TRUE(force != NULL);
    ASSERT_TRUE(diffuse != NULL);
    EXPECT_EQ(std::string("mask"), buoyancy->readSettings(1., ViewIdx(0)).stencil.field);
    EXPECT_EQ(std::string("mask"), wind->readSettings(1., ViewIdx(0)).stencil.field);
    EXPECT_EQ(std::string("mask"), force->readSettings(1., ViewIdx(0)).stencil.field);
    EXPECT_EQ(std::string("mask"), diffuse->readSettings(1., ViewIdx(0)).stencil.field);

    // The step reads the name the knob holds: a field the solve lacks is noted.
    const PyroMicrosolverStepConstPtr step = buoyancy->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(step != NULL);
    const SparseTileField field = cubeField();
    EXPECT_NE(std::string::npos, step->note(field).find("mask")) << step->note(field);
}

TEST_F(PyroFieldNodesTest, DiffusionKeepsTheTotalAndLowersThePeak)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODIFFUSE);
    ASSERT_TRUE(node != NULL);
    setDouble(node, rowKnob(kPyroDiffuseFieldGroup, 1, kPyroDiffuseFieldRate), 0.02);
    const std::shared_ptr<PyroDiffuse> diffuse = effect<PyroDiffuse>(node);
    ASSERT_TRUE(diffuse != NULL);
    const PyroDiffuseSettings s = diffuse->readSettings(1., ViewIdx(0));
    ASSERT_EQ(1u, s.fields.size());
    EXPECT_EQ(0.02, s.fields[0].rate);
    const PyroMicrosolverStepConstPtr step = diffuse->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(step != NULL);
    EXPECT_FALSE(step->startsMotion());

    SparseTileField field = cubeField();
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    const double centre = 0.5 * (kN - 2);
    forEachVoxel(field, [&](int i, int j, int k, std::size_t /*at*/) {
        const double r2 = (i - centre) * (i - centre) + (j - centre) * (j - centre) + (k - centre) * (k - centre);
        (void)field.setScalarValue(temperature, i, j, k, (float)std::exp(-r2 / 4.));
    });
    const double total = totalOf(field, kPyroTemperatureField);
    const double peak = peakOf(field, kPyroTemperatureField);
    runFor(step, field, 0.5, 4);

    EXPECT_NEAR(total, totalOf(field, kPyroTemperatureField), 1e-3 * total);
    EXPECT_LT(peakOf(field, kPyroTemperatureField), 0.8 * peak);
    EXPECT_EQ(1., peakOf(field, kPyroDensityField));
}

TEST_F(PyroFieldNodesTest, DiffusingAMissingFieldIsNotedAndNeverCreated)
{
    NodePtr node = add(PLUGINID_NATRON_PYRODIFFUSE);
    ASSERT_TRUE(node != NULL);
    setString(node, rowKnob(kPyroDiffuseFieldGroup, 1, kPyroDiffuseFieldName), kMissing);
    setDouble(node, rowKnob(kPyroDiffuseFieldGroup, 1, kPyroDiffuseFieldRate), 0.02);
    const std::shared_ptr<PyroDiffuse> diffuse = effect<PyroDiffuse>(node);
    ASSERT_TRUE(diffuse != NULL);
    const PyroMicrosolverStepConstPtr step = diffuse->makeStep(1., ViewIdx(0), PyroMicrosolverInputs());
    ASSERT_TRUE(step != NULL);
    SparseTileField field = cubeField();
    const std::string note = step->note(field);
    EXPECT_NE(std::string::npos, note.find(kMissing)) << note;
    runFor(step, field, 0.5, 1);
    EXPECT_LT(field.scalarFieldIndex(kMissing), 0);
    EXPECT_LT(field.vectorFieldIndex(kMissing), 0);
}

#ifdef NATRON_HAVE_GPU
namespace {

// Absolute up to 1 and relative above; 1e30 when the two hold different fields.
double
worstDifference(const SparseTileField& a,
                const SparseTileField& b)
{
    if ((a.tileCount() != b.tileCount()) || (a.scalarFieldCount() != b.scalarFieldCount()) || (a.vectorFieldCount() != b.vectorFieldCount())) {
        return 1e30;
    }
    const std::size_t voxels = a.tileCount() * kSparseTileVoxels;
    double worst = 0.;
    const auto compare = [&worst](const float* x, const float* y, std::size_t count) {
        for (std::size_t at = 0; at < count; ++at) {
            const double scale = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1. });
            worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / scale);
        }
    };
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

/** @brief cubeField() with a varying density, temperature, control, alpha and Cd. */
SparseTileField
variedField()
{
    SparseTileField field = cubeField();
    const int density = field.scalarFieldIndex(kPyroDensityField);
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    const int control = field.addScalarField(kControl, 0.f);
    const int alpha = field.addScalarField(kPyroDissipateAlphaField, 0.f);
    const int color = field.addVectorField(kPyroDissipateColorField, { 1.f, 1.f, 1.f });
    const auto wave = [](int i, int j, int k, double phase) {
        return (float)(0.5 + 0.5 * std::sin(0.31 * i + 0.17 * j - 0.23 * k + phase));
    };
    forEachVoxel(field, [&](int i, int j, int k, std::size_t /*at*/) {
        (void)field.setScalarValue(density, i, j, k, wave(i, j, k, 1.));
        (void)field.setScalarValue(temperature, i, j, k, wave(i, j, k, 2.));
        (void)field.setScalarValue(control, i, j, k, wave(i, j, k, 0.));
        (void)field.setScalarValue(alpha, i, j, k, wave(i, j, k, 4.));
        (void)field.setVectorValue(color, i, j, k, { wave(i, j, k, 5.), wave(i, j, k, 6.), wave(i, j, k, 7.) });
    });

    return field;
}

/** @brief Case 0 runs the default rows, 1 a remapped control with Clamp Below, 2 the colour list and a missing row, 3 diffusion. */
PyroMicrosolverStepConstPtr
parityStep(int c)
{
    if (c == 3) {
        PyroDiffuseSettings d;
        PyroDiffuseField temperature;
        temperature.name = kPyroTemperatureField;
        temperature.rate = 0.05;
        d.fields.push_back(temperature);
        PyroDiffuseField color;
        color.name = kPyroDissipateColorField;
        color.rate = pyroDiffusionForBlur(0.1);
        d.fields.push_back(color);

        return std::make_shared<PyroDiffuseStep>(d);
    }
    PyroDissipateNodeSettings s = rows({ row(kPyroDensityField, 0.1), row(kPyroTemperatureField, 0.5) });
    if (c == 1) {
        PyroDissipateField& f = s.fields.fields[0];
        f.amount = 0.6;
        f.control = kControl;
        f.controlRemap.range = { 0.2, 0.9 };
        f.controlRemap.remap = true;
        f.controlRemap.ramp.resize(kPyroControlRampSamples);
        for (int i = 0; i < kPyroControlRampSamples; ++i) {
            const float t = (float)i / (float)(kPyroControlRampSamples - 1);
            f.controlRemap.ramp[static_cast<std::size_t>(i)] = t * t;
        }
        s.fields.clampBelow = true;
        s.fields.clampThreshold = 0.3;
    } else if (c == 2) {
        s.fields.fields.push_back(row(kMissing, 0.5));
        PyroDissipateField alpha = row(kPyroDissipateAlphaField, 0.4);
        alpha.target = { 0.2f, 0.2f, 0.2f };
        alpha.control = kControl;
        s.color.fields.push_back(alpha);
        PyroDissipateField color = row(kPyroDissipateColorField, 0.4);
        color.type = PyroResidentField::Type::eVector;
        color.target = { 0.2f, 0.4f, 0.6f };
        color.control = kControl;
        s.color.fields.push_back(color);
    }

    return PyroDissipate::makeDissipateStep(s);
}

} // namespace
#endif

class PyroFieldNodesGpuTest
    : public ::testing::TestWithParam<int> {
};

TEST_P(PyroFieldNodesGpuTest, GpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const int c = GetParam();
    const PyroMicrosolverStepConstPtr step = parityStep(c);
    ASSERT_TRUE(step != NULL);
    PyroSubstep sub;
    sub.dt = 1. / 24.;

    SparseTileField cpu = variedField();
    SparseTileField gpu = variedField();
    pyroAddMicrosolverFields(cpu, { step });
    pyroAddMicrosolverFields(gpu, { step });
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

    EXPECT_LT(worstDifference(cpu, gpu), (c == 3) ? 1e-4 : 1e-5);
    EXPECT_GT(worstDifference(before, cpu), 1e-3);
    EXPECT_LT(gpu.scalarFieldIndex(kMissing), 0);
#endif
}

INSTANTIATE_TEST_CASE_P(Cases, PyroFieldNodesGpuTest, ::testing::Range(0, 4));
