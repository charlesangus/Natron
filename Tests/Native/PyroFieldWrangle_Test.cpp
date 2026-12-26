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
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/Pyro/PyroMicrosolver.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Pyro/PyroDissipate.h"
#include "Engine/Nodes/Pyro/PyroFieldWrangle.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kSolveVoxel = 0.2;
constexpr int kForcesInput = 2;

} // namespace

class PyroFieldWrangleTest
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

    static std::shared_ptr<PyroFieldWrangle> wrangle(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<PyroFieldWrangle>(node->getEffectInstance());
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
                           const std::string& name)
    {
        KnobDoubleBasePtr knob = std::dynamic_pointer_cast<KnobDoubleBase>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue(0) : 0.;
    }

    static std::string stringOf(const NodePtr& node,
                                const std::string& name)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        EXPECT_TRUE(knob != NULL) << name;

        return knob ? knob->getValue() : std::string();
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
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

    // A CPU PyroSolver, its box 2.4 wide around the origin, sourcing density and temperature from
    // `source`, with `microsolver` alone on its Forces input.
    NodePtr hotSolverOn(const NodePtr& source,
                        const NodePtr& microsolver)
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
        if (microsolver) {
            connectNodes(microsolver, node, kForcesInput, true);
        }

        return node;
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error)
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

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), false), detail, error);
    }

    SparseTileField fieldAt(const NodePtr& node,
                            double time)
    {
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, time, &detail, &error)) << error;
        SparseTileField field = pyroMakeField(kSolveVoxel, 1.);
        EXPECT_TRUE(detail != NULL);
        if (detail) {
            EXPECT_TRUE(sparseTileImportFromDetail(field, *detail, &error)) << error;
        }

        return field;
    }

    // The largest difference of the density of `a` and `b` over the voxels either holds.
    static double densityGap(const SparseTileField& a,
                             const SparseTileField& b,
                             double* peak)
    {
        const int da = a.scalarFieldIndex(kPyroDensityField);
        const int db = b.scalarFieldIndex(kPyroDensityField);
        EXPECT_GE(da, 0);
        EXPECT_GE(db, 0);
        if ((da < 0) || (db < 0)) {
            return 1e30;
        }
        double gap = 0.;
        *peak = 0.;
        const auto scan = [&](const SparseTileField& from) {
            for (std::size_t slot = 0; slot < from.tileCount(); ++slot) {
                const SparseTileCoord c = from.topology().coordOf(static_cast<std::int32_t>(slot));
                for (int x = 0; x < kSparseTileDim; ++x) {
                    for (int y = 0; y < kSparseTileDim; ++y) {
                        for (int z = 0; z < kSparseTileDim; ++z) {
                            const int i = c.x * kSparseTileDim + x;
                            const int j = c.y * kSparseTileDim + y;
                            const int k = c.z * kSparseTileDim + z;
                            const double va = a.scalarValue(da, i, j, k);
                            const double vb = b.scalarValue(db, i, j, k);
                            gap = std::max(gap, std::abs(va - vb));
                            *peak = std::max(*peak, std::max(va, vb));
                        }
                    }
                }
            }
        };
        scan(a);
        scan(b);

        return gap;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(PyroFieldWrangleTest, KnobsKeepTheirScriptNamesLabelsAndDefaults)
{
    NodePtr node = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(node != NULL);

    const struct {
        const char* name;
        const char* label;
    } knobs[] = {
        { kPyroFieldWrangleParamGroup, "Group" },
        { kPyroFieldWrangleParamSnippet, "Snippet" },
        { kPyroFieldWrangleParamWritableFields, "Writable Fields" },
        { kPyroFieldWrangleParamCreateParameters, "Create Parameters" },
    };
    for (const auto& k : knobs) {
        const KnobIPtr knob = node->getKnobByName(k.name);
        ASSERT_TRUE(knob != NULL) << k.name;
        EXPECT_EQ(std::string(k.label), knob->getLabel()) << k.name;
    }
    EXPECT_EQ(std::string("*"), stringOf(node, kPyroFieldWrangleParamGroup));
    EXPECT_EQ(std::string(), stringOf(node, kPyroFieldWrangleParamSnippet));
    EXPECT_EQ(std::string("*"), stringOf(node, kPyroFieldWrangleParamWritableFields));
    EXPECT_TRUE(node->getKnobByName(kPyroMicrosolverParamExportGuideField) == NULL);
}

TEST_F(PyroFieldWrangleTest, MakeStepCompilesAndReportsWhatTheSnippetTouches)
{
    NodePtr node = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroFieldWrangle> effect = wrangle(node);
    ASSERT_TRUE(effect != nullptr);
    SparseTileField field = pyroMakeField(kSolveVoxel, 1.);
    PyroMicrosolverInputs inputs;
    inputs.field = &field;

    EXPECT_TRUE(effect->makeStep(1., ViewIdx(0), inputs) == nullptr);

    setString(node, kPyroFieldWrangleParamSnippet, "@vel += set(0, 1, 0) * @TimeInc;\n@heat = @density;");
    const PyroMicrosolverStepConstPtr step = effect->makeStep(1., ViewIdx(0), inputs);
    ASSERT_TRUE(step != nullptr);
    EXPECT_TRUE(step->writesVelocity());
    EXPECT_TRUE(step->startsMotion());
    const std::vector<PyroResidentField> resident = step->residentFields();
    ASSERT_EQ(1u, resident.size());
    EXPECT_EQ(std::string("heat"), resident[0].name);
    EXPECT_TRUE(resident[0].type == PyroResidentField::Type::eScalar);
    std::string why;
    EXPECT_FALSE(step->gpuRuns(&why));
    EXPECT_FALSE(why.empty());
}

TEST_F(PyroFieldWrangleTest, ScalingTheDensityMatchesDissipateAtTheMatchingRate)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr wrangleNode = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    NodePtr dissipate = add(PLUGINID_NATRON_PYRODISSIPATE);
    ASSERT_TRUE(wrangleNode && dissipate);
    setString(wrangleNode, kPyroFieldWrangleParamSnippet, "@density *= 0.99;");
    NodePtr wrangled = hotSolverOn(source, wrangleNode);
    NodePtr dissipated = hotSolverOn(source, dissipate);
    ASSERT_TRUE(wrangled && dissipated);

    // Global Substeps and Max Substeps default to 1, so a frame is one substep and Dissipate keeps
    // (1 - rate)^dt of the density each frame: 0.99 for the rate below.
    const double fps = getApp()->getProjectFrameRate();
    ASSERT_GT(fps, 0.);
    const double dt = doubleOf(dissipated, kPyroSolverParamTimeScale) / fps;
    const double rate = 1. - std::pow(0.99, 1. / dt);
    setInt(dissipate, kPyroDissipateParamFieldsToDissipate, 1);
    const char* g = kPyroDissipateFieldGroup;
    setString(dissipate, rowKnob(g, 1, kPyroDissipateFieldName), kPyroDensityField);
    setDouble(dissipate, rowKnob(g, 1, kPyroDissipateFieldDissipationRate), rate);
    setBool(dissipate, kPyroDissipateParamClampBelow, false);
    setDouble(dissipate, kPyroDissipateParamColorDissipation, 0.);

    const SparseTileField a = fieldAt(wrangled, 6.);
    appPTR->removeAllCacheEntriesForHolder(wrangled.get(), true);
    const SparseTileField b = fieldAt(dissipated, 6.);

    double peak = 0.;
    const double gap = densityGap(a, b, &peak);
    EXPECT_GT(peak, 0.1);
    EXPECT_LT(gap, 1e-5) << "rate " << rate;
}

TEST_F(PyroFieldWrangleTest, AUserParameterIsReadAtTheSubstep)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr byParameter = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    NodePtr byLiteral = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(byParameter && byLiteral);
    setString(byParameter, kPyroFieldWrangleParamSnippet, "@density *= chf(\"keep\");");
    const std::shared_ptr<PyroFieldWrangle> effect = wrangle(byParameter);
    ASSERT_TRUE(effect != nullptr);
    const std::vector<std::string> added = effect->createParameters();
    ASSERT_EQ(1u, added.size());
    EXPECT_EQ(std::string("keep"), added[0]);
    setDouble(byParameter, "keep", 0.5);
    setString(byLiteral, kPyroFieldWrangleParamSnippet, "@density *= 0.5;");
    NodePtr a = hotSolverOn(source, byParameter);
    NodePtr b = hotSolverOn(source, byLiteral);
    ASSERT_TRUE(a && b);

    const SparseTileField fa = fieldAt(a, 3.);
    appPTR->removeAllCacheEntriesForHolder(a.get(), true);
    const SparseTileField fb = fieldAt(b, 3.);

    double peak = 0.;
    EXPECT_EQ(0., densityGap(fa, fb, &peak));
    EXPECT_GT(peak, 0.);
}

TEST_F(PyroFieldWrangleTest, ASnippetEditChangesTheSolveHash)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr wrangleNode = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(wrangleNode != NULL);
    setString(wrangleNode, kPyroFieldWrangleParamSnippet, "@density *= 0.99;");
    NodePtr node = hotSolverOn(source, wrangleNode);
    ASSERT_TRUE(node != NULL);

    const SparseTileField before = fieldAt(node, 2.);
    const U64 hashBefore = node->getHashValue();
    setString(wrangleNode, kPyroFieldWrangleParamSnippet, "@density *= 0.5;");
    EXPECT_NE(hashBefore, node->getHashValue());

    const SparseTileField after = fieldAt(node, 2.);
    double peak = 0.;
    EXPECT_GT(densityGap(before, after, &peak), 1e-3);
}

TEST_F(PyroFieldWrangleTest, ACompileErrorShowsOnTheNodeAndTheSolverNamesIt)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr wrangleNode = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(wrangleNode != NULL);
    setString(wrangleNode, kPyroFieldWrangleParamSnippet, "@density *= 0.5;\n@density = undefinedName;");
    NodePtr node = hotSolverOn(source, wrangleNode);
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error));
    EXPECT_NE(std::string::npos, messageOf(wrangleNode).find("line 2")) << messageOf(wrangleNode);
    const std::string named = wrangleNode->getScriptName_mt_safe() + ": line 2";
    EXPECT_NE(std::string::npos, messageOf(node).find(named)) << messageOf(node);

    setString(wrangleNode, kPyroFieldWrangleParamSnippet, "@density *= 0.5;");
    appPTR->removeAllCacheEntriesForHolder(node.get(), true);
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error)) << error;
    EXPECT_EQ(std::string(), messageOf(wrangleNode));
}

TEST_F(PyroFieldWrangleTest, WritingANonWritableFieldFailsTheFrame)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr wrangleNode = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(wrangleNode != NULL);
    setString(wrangleNode, kPyroFieldWrangleParamSnippet, "@temperature = 0;");
    setString(wrangleNode, kPyroFieldWrangleParamWritableFields, "density");
    NodePtr node = hotSolverOn(source, wrangleNode);
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(node, 2., &detail, &error));
    EXPECT_NE(std::string::npos, messageOf(wrangleNode).find("temperature")) << messageOf(wrangleNode);
    EXPECT_NE(std::string::npos, messageOf(node).find(wrangleNode->getScriptName_mt_safe() + ": line 1")) << messageOf(node);
}

TEST_F(PyroFieldWrangleTest, ACancelStopsARunawayLoopOnTheCpu)
{
    NodePtr node = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroFieldWrangle> effect = wrangle(node);
    ASSERT_TRUE(effect != nullptr);
    setString(node, kPyroFieldWrangleParamSnippet, "while (1) { @density += 1; }");
    SparseTileField field = pyroMakeField(kSolveVoxel, 1.);
    field.setActiveTiles({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 } });
    PyroMicrosolverInputs inputs;
    inputs.field = &field;
    const PyroMicrosolverStepConstPtr step = effect->makeStep(1., ViewIdx(0), inputs);
    ASSERT_TRUE(step != nullptr);

    std::atomic<int> polls { 0 };
    PyroSubstep cancelled;
    cancelled.dt = 1. / 24.;
    cancelled.aborted = [&polls]() { return ++polls > 3; };
    EXPECT_NO_THROW(step->applyCpu(field, cancelled));
    EXPECT_GT(polls.load(), 3);

    // A stop the stepper does not see itself must fail the frame rather than pass a half-run step.
    PyroSubstep unseen;
    unseen.dt = cancelled.dt;
    unseen.aborted = []() { return false; };
    unseen.abortedOnAnyThread = []() { return true; };
    EXPECT_THROW(step->applyCpu(field, unseen), std::runtime_error);
}

TEST_F(PyroFieldWrangleTest, AGoodCompileTakesBackOnlyItsOwnError)
{
    NodePtr node = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroFieldWrangle> effect = wrangle(node);
    ASSERT_TRUE(effect != nullptr);
    SparseTileField field = pyroMakeField(kSolveVoxel, 1.);
    PyroMicrosolverInputs inputs;
    inputs.field = &field;

    setString(node, kPyroFieldWrangleParamSnippet, "@density = undefinedName;");
    EXPECT_THROW((void)effect->makeStep(1., ViewIdx(0), inputs), std::runtime_error);
    EXPECT_FALSE(messageOf(node).empty());

    setString(node, kPyroFieldWrangleParamSnippet, "@density *= 0.5;");
    EXPECT_EQ(std::string(), messageOf(node));

    setString(node, kPyroFieldWrangleParamSnippet, "@density = undefinedName;");
    EXPECT_THROW((void)effect->makeStep(1., ViewIdx(0), inputs), std::runtime_error);
    node->setPersistentMessage(eMessageTypeError, "posted by another owner");
    setString(node, kPyroFieldWrangleParamSnippet, "@density *= 0.5;");
    EXPECT_TRUE(effect->makeStep(1., ViewIdx(0), inputs) != nullptr);
    EXPECT_EQ(std::string("posted by another owner"), messageOf(node));
    node->clearPersistentMessage(false);
}

TEST_F(PyroFieldWrangleTest, AFieldReadAsTheOtherKindIsANodeErrorWithItsLine)
{
    NodePtr node = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(node != NULL);
    const std::shared_ptr<PyroFieldWrangle> effect = wrangle(node);
    ASSERT_TRUE(effect != nullptr);
    SparseTileField field = pyroMakeField(kSolveVoxel, 1.);
    PyroMicrosolverInputs inputs;
    inputs.field = &field;

    setString(node, kPyroFieldWrangleParamSnippet, "@density *= 0.5;\n@density = volumesample(0, \"vel\", @P);");
    EXPECT_THROW((void)effect->makeStep(1., ViewIdx(0), inputs), std::runtime_error);
    EXPECT_NE(std::string::npos, messageOf(node).find("line 2")) << messageOf(node);
    EXPECT_NE(std::string::npos, messageOf(node).find("holds vectors")) << messageOf(node);

    setString(node, kPyroFieldWrangleParamSnippet, "@density = length(volumesamplev(0, \"vel\", @P));");
    EXPECT_TRUE(effect->makeStep(1., ViewIdx(0), inputs) != nullptr);
    EXPECT_EQ(std::string(), messageOf(node));
}

TEST_F(PyroFieldWrangleTest, TimeAddsUpAnAnimatedTimeScaleAndAResumeSeesTheSame)
{
    NodePtr source = sphereVolume(0.5);
    ASSERT_TRUE(source != NULL);
    NodePtr clockNode = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    NodePtr resumedClock = add(PLUGINID_NATRON_PYROFIELDWRANGLE);
    ASSERT_TRUE(clockNode && resumedClock);
    // The microsolvers run after advection and only the projection follows, so the solved density is
    // @Time at the end of the frame's last substep.
    setString(clockNode, kPyroFieldWrangleParamSnippet, "@density = @Time;");
    setString(resumedClock, kPyroFieldWrangleParamSnippet, "@density = @Time;");
    NodePtr straight = hotSolverOn(source, clockNode);
    NodePtr resumed = hotSolverOn(source, resumedClock);
    ASSERT_TRUE(straight && resumed);
    for (const NodePtr& node : { straight, resumed }) {
        KnobDoublePtr timeScale = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kPyroSolverParamTimeScale));
        ASSERT_TRUE(timeScale != NULL);
        timeScale->setValueAtTime(1., 1., ViewSpec::all(), 0);
        timeScale->setValueAtTime(3., 1., ViewSpec::all(), 0);
        timeScale->setValueAtTime(4., 0.25, ViewSpec::all(), 0);
        timeScale->setValueAtTime(6., 0.25, ViewSpec::all(), 0);
    }
    const double fps = getApp()->getProjectFrameRate();
    ASSERT_GT(fps, 0.);
    KnobDoublePtr timeScale = std::dynamic_pointer_cast<KnobDouble>(straight->getKnobByName(kPyroSolverParamTimeScale));
    double elapsed = 0.;
    for (int frame = 1; frame <= 6; ++frame) {
        elapsed += timeScale->getValueAtTime((double)frame, 0) / fps;
    }
    const double lastFrameOnly = 6. * timeScale->getValueAtTime(6., 0) / fps;
    ASSERT_GT(std::abs(elapsed - lastFrameOnly), 0.05);

    const SparseTileField whole = fieldAt(straight, 6.);
    appPTR->removeAllCacheEntriesForHolder(straight.get(), true);
    double peak = 0.;
    (void)densityGap(whole, whole, &peak);
    EXPECT_NEAR(elapsed, peak, 1e-5) << "@Time scaled the frame count by the last frame's Time Scale";

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    setBool(resumed, kPyroSolverParamSaveCheckpoints, true);
    KnobPathPtr folder = std::dynamic_pointer_cast<KnobPath>(resumed->getKnobByName(kPyroSolverParamCheckpointFolder));
    ASSERT_TRUE(folder != NULL);
    folder->setValue(dir.path().toStdString());
    setInt(resumed, kPyroSolverParamCheckpointInterval, 2);
    (void)fieldAt(resumed, 4.);
    const std::shared_ptr<PyroSolver> solver = std::dynamic_pointer_cast<PyroSolver>(resumed->getEffectInstance());
    ASSERT_TRUE(solver != nullptr);
    solver->forgetSolvedFrames();
    const SparseTileField goneOn = fieldAt(resumed, 6.);
    int resumeFrame = 0;
    ASSERT_TRUE(solver->getResumedFrame(&resumeFrame));
    EXPECT_EQ(4, resumeFrame);
    double resumedPeak = 0.;
    EXPECT_EQ(0., densityGap(whole, goneOn, &resumedPeak));
    EXPECT_EQ(peak, resumedPeak);
}
