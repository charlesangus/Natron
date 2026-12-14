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
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoFileCache.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Pyro/PyroBakeVolume.h"
#include "Engine/Nodes/Pyro/PyroPostProcess.h"
#include "Engine/Nodes/Pyro/PyroQuickSetups.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/Nodes/Pyro/PyroSourceNode.h"
#include "Engine/Nodes/Pyro/VolumeRasterizeAttributes.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::map<std::string, int> PluginCounts;

class PyroQuickSetupsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr makeSolver()
    {
        return createNode(QString::fromUtf8(PLUGINID_NATRON_PYROSOLVER));
    }

    static PluginCounts countsOf(const NodesList& nodes)
    {
        PluginCounts counts;

        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            ++counts[(*it)->getPluginID()];
        }

        return counts;
    }

    static NodePtr firstOf(const NodesList& nodes,
                           const char* pluginId)
    {
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            if ((*it)->getPluginID() == pluginId) {
                return *it;
            }
        }

        return NodePtr();
    }

    static bool boolOf(const NodePtr& node,
                       const char* name)
    {
        const KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));

        return knob && knob->getValue();
    }

    static PluginCounts expectedCounts(PyroQuickSetupEnum setup)
    {
        PluginCounts counts;

        switch (setup) {
        case ePyroQuickSetupInitializeSources:
        case ePyroQuickSetupInitializeSmoke:
        case ePyroQuickSetupInitializeFire:
        case ePyroQuickSetupInitializeExplosion:
        case ePyroQuickSetupAddColorSource:
            counts[PLUGINID_NATRON_PYROSOURCE] = 1;
            counts[PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES] = 1;
            counts[PLUGINID_NATRON_GEOPRIMITIVE] = 1;
            break;
        case ePyroQuickSetupReferenceBound:
        case ePyroQuickSetupSetupSdfCollision:
            counts[PLUGINID_NATRON_VDBFROMPOLYGONS] = 1;
            break;
        case ePyroQuickSetupCreatePyroLook:
            counts[PLUGINID_NATRON_PYROBAKEVOLUME] = 1;
            break;
        case ePyroQuickSetupCreateLights:
            counts[PLUGINID_NATRON_USDLIGHT] = 2;
            counts[PLUGINID_NATRON_USDMERGE] = 1;
            break;
        case ePyroQuickSetupCreateLightsCameras:
            counts[PLUGINID_NATRON_USDLIGHT] = 2;
            counts[PLUGINID_NATRON_USDCAMERA] = 1;
            counts[PLUGINID_NATRON_USDMERGE] = 1;
            break;
        case ePyroQuickSetupCreateRenderStage:
            counts[PLUGINID_NATRON_PYROBAKEVOLUME] = 1;
            counts[PLUGINID_NATRON_GEOTOUSD] = 1;
            counts[PLUGINID_NATRON_USDLIGHT] = 2;
            counts[PLUGINID_NATRON_USDCAMERA] = 1;
            counts[PLUGINID_NATRON_USDMERGE] = 1;
            counts[PLUGINID_NATRON_USDRENDER] = 1;
            break;
        case ePyroQuickSetupSharpenVolume:
            counts[PLUGINID_NATRON_PYROPOSTPROCESS] = 1;
            break;
        case ePyroQuickSetupCacheSimulation:
            counts[PLUGINID_NATRON_GEOFILECACHE] = 1;
            break;
        case ePyroQuickSetupNone:
        case ePyroQuickSetupCount:
        case ePyroQuickSetupCreateMaterial:
        case ePyroQuickSetupBreakMaterialReferences:
        case ePyroQuickSetupEnd:
            break;
        }

        return counts;
    }

    // The connections each setup makes, checked on the nodes it created.
    static void expectConnections(PyroQuickSetupEnum setup,
                                  const NodePtr& solver,
                                  const NodesList& created)
    {
        const NodePtr source = firstOf(created, PLUGINID_NATRON_PYROSOURCE);
        const NodePtr rasterize = firstOf(created, PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES);
        const NodePtr polygons = firstOf(created, PLUGINID_NATRON_VDBFROMPOLYGONS);
        const NodePtr bake = firstOf(created, PLUGINID_NATRON_PYROBAKEVOLUME);
        const NodePtr merge = firstOf(created, PLUGINID_NATRON_USDMERGE);
        const NodePtr toUsd = firstOf(created, PLUGINID_NATRON_GEOTOUSD);
        const NodePtr render = firstOf(created, PLUGINID_NATRON_USDRENDER);
        const NodePtr camera = firstOf(created, PLUGINID_NATRON_USDCAMERA);

        switch (setup) {
        case ePyroQuickSetupInitializeSources:
        case ePyroQuickSetupInitializeSmoke:
        case ePyroQuickSetupInitializeFire:
        case ePyroQuickSetupInitializeExplosion:
        case ePyroQuickSetupAddColorSource:
            ASSERT_TRUE(source != nullptr);
            ASSERT_TRUE(rasterize != nullptr);
            EXPECT_EQ(rasterize, solver->getGuiInput(0));
            EXPECT_EQ(source, rasterize->getGuiInput(0));
            ASSERT_TRUE(source->getGuiInput(0) != nullptr);
            EXPECT_EQ(std::string(PLUGINID_NATRON_GEOPRIMITIVE), source->getGuiInput(0)->getPluginID());
            EXPECT_TRUE(solver->getGuiInput(1) == nullptr);
            break;
        case ePyroQuickSetupReferenceBound:
            ASSERT_TRUE(polygons != nullptr);
            EXPECT_EQ(polygons, solver->getGuiInput(0));
            break;
        case ePyroQuickSetupSetupSdfCollision:
            ASSERT_TRUE(polygons != nullptr);
            EXPECT_EQ(polygons, solver->getGuiInput(1));
            EXPECT_TRUE(solver->getGuiInput(0) == nullptr);
            break;
        case ePyroQuickSetupCreatePyroLook:
            ASSERT_TRUE(bake != nullptr);
            EXPECT_EQ(solver, bake->getGuiInput(0));
            break;
        case ePyroQuickSetupCreateLights:
        case ePyroQuickSetupCreateLightsCameras:
            ASSERT_TRUE(merge != nullptr);
            ASSERT_TRUE(merge->getGuiInput(0) != nullptr);
            ASSERT_TRUE(merge->getGuiInput(1) != nullptr);
            EXPECT_EQ(std::string(PLUGINID_NATRON_USDLIGHT), merge->getGuiInput(0)->getPluginID());
            EXPECT_EQ(std::string(PLUGINID_NATRON_USDLIGHT), merge->getGuiInput(1)->getPluginID());
            if (setup == ePyroQuickSetupCreateLightsCameras) {
                ASSERT_TRUE(camera != nullptr);
                EXPECT_EQ(camera, merge->getGuiInput(2));
            }
            break;
        case ePyroQuickSetupCreateRenderStage:
            ASSERT_TRUE(bake != nullptr);
            ASSERT_TRUE(toUsd != nullptr);
            ASSERT_TRUE(merge != nullptr);
            ASSERT_TRUE(render != nullptr);
            ASSERT_TRUE(camera != nullptr);
            EXPECT_EQ(solver, bake->getGuiInput(0));
            EXPECT_EQ(bake, toUsd->getGuiInput(0));
            EXPECT_EQ(toUsd, merge->getGuiInput(0));
            EXPECT_EQ(camera, merge->getGuiInput(3));
            EXPECT_EQ(merge, render->getGuiInput(0));
            break;
        case ePyroQuickSetupSharpenVolume: {
            const NodePtr post = firstOf(created, PLUGINID_NATRON_PYROPOSTPROCESS);
            ASSERT_TRUE(post != nullptr);
            EXPECT_EQ(solver, post->getGuiInput(0));
            break;
        }
        case ePyroQuickSetupCacheSimulation: {
            const NodePtr cache = firstOf(created, PLUGINID_NATRON_GEOFILECACHE);
            ASSERT_TRUE(cache != nullptr);
            EXPECT_EQ(solver, cache->getGuiInput(0));
            break;
        }
        case ePyroQuickSetupNone:
        case ePyroQuickSetupCount:
        case ePyroQuickSetupCreateMaterial:
        case ePyroQuickSetupBreakMaterialReferences:
        case ePyroQuickSetupEnd:
            break;
        }
    }

    // The solver knobs each setup changes, as they read after the setup.
    static void expectKnobs(PyroQuickSetupEnum setup,
                            const NodePtr& solver,
                            bool applied)
    {
        switch (setup) {
        case ePyroQuickSetupInitializeSmoke:
            EXPECT_EQ(!applied, boolOf(solver, kPyroSolverParamCreateFlameField));
            break;
        case ePyroQuickSetupInitializeFire:
            EXPECT_TRUE(boolOf(solver, kPyroSolverParamCreateFlameField));
            break;
        case ePyroQuickSetupInitializeExplosion:
            EXPECT_TRUE(boolOf(solver, kPyroSolverParamCreateFlameField));
            EXPECT_EQ(applied, boolOf(solver, kPyroSolverParamAddExpansion));
            EXPECT_EQ(applied, boolOf(solver, kPyroSolverParamEmitTemperatureFromFlame));
            EXPECT_EQ(applied, boolOf(solver, kPyroSolverParamEmitDensityFromFlame));
            break;
        case ePyroQuickSetupAddColorSource:
            EXPECT_EQ(applied, boolOf(solver, kPyroSolverParamCreateCdAndAlphaFields));
            break;
        case ePyroQuickSetupSetupSdfCollision: {
            const KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(solver->getKnobByName(kPyroSolverParamCollisionType));
            ASSERT_TRUE(type != nullptr);
            EXPECT_EQ(applied ? (int)PyroCollisionType::eSource : (int)PyroCollisionType::eGeometry, type->getValue());
            break;
        }
        case ePyroQuickSetupReferenceBound: {
            const KnobStringPtr extra = std::dynamic_pointer_cast<KnobString>(solver->getKnobByName(kPyroSolverParamExtraFields));
            ASSERT_TRUE(extra != nullptr);
            EXPECT_EQ(applied, extra->getValue().find("bound") != std::string::npos);
            break;
        }
        case ePyroQuickSetupSharpenVolume: {
            const KnobDoublePtr sharpening = std::dynamic_pointer_cast<KnobDouble>(solver->getKnobByName(kPyroSolverParamSharpening));
            ASSERT_TRUE(sharpening != nullptr);
            EXPECT_EQ(applied, sharpening->getValue() > 0.);
            break;
        }
        default:
            break;
        }
    }
};

class PyroQuickSetupsEachTest
    : public PyroQuickSetupsTest,
      public ::testing::WithParamInterface<PyroQuickSetupEnum> {
};

class PyroQuickSetupsCookTest
    : public PyroQuickSetupsTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        const NodesList nodes = getApp()->getProject()->getNodes();
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
        }
        PyroQuickSetupsTest::TearDown();
    }

    template <typename KNOB, typename VALUE>
    static void set(const NodePtr& node,
                    const char* name,
                    VALUE value,
                    int dimension = 0)
    {
        const std::shared_ptr<KNOB> knob = std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    NodePtr sphere(double radius)
    {
        const NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        if (node) {
            set<KnobChoice>(node, kGeoPrimitiveParamType, (int)eGeoShapeSphere);
            set<KnobDouble>(node, kGeoPrimitiveParamSphereRadius, radius);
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

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }
};

} // anonymous namespace

TEST_F(PyroQuickSetupsTest, MenuListsEverySetupInOrder)
{
    const std::vector<PyroQuickSetupInfo>& infos = pyroQuickSetupInfos();

    ASSERT_EQ((std::size_t)ePyroQuickSetupCount, infos.size());
    for (std::size_t i = 0; i < infos.size(); ++i) {
        EXPECT_EQ((int)i, (int)infos[i].setup);
    }
    EXPECT_EQ(std::string("none"), std::string(infos[0].id));
}

TEST_F(PyroQuickSetupsTest, RefusesAnUnknownSetupAndANodeThatIsNoSolver)
{
    std::string error;

    EXPECT_TRUE(PyroQuickSetupCommand::create(ePyroQuickSetupNone, makeSolver(), getApp()->getProject(), &error) == nullptr);
    EXPECT_FALSE(error.empty());
    error.clear();
    const NodePtr other = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOMERGE));
    ASSERT_TRUE(other != nullptr);
    EXPECT_TRUE(PyroQuickSetupCommand::create(ePyroQuickSetupCreatePyroLook, other, getApp()->getProject(), &error) == nullptr);
    EXPECT_FALSE(error.empty());
}

TEST_P(PyroQuickSetupsEachTest, CreatesItsNodesAndOneUndoRemovesThem)
{
    const PyroQuickSetupEnum setup = GetParam();
    const NodePtr solver = makeSolver();
    ASSERT_TRUE(solver != nullptr);

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(setup, solver, getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr);
    EXPECT_TRUE(command->getCreatedNodes().empty());

    command->redo();
    const NodesList created = command->getCreatedNodes();
    EXPECT_EQ(solver, command->getSolver());
    EXPECT_TRUE(countsOf(created) == expectedCounts(setup));
    expectConnections(setup, solver, created);
    expectKnobs(setup, solver, true);
    for (NodesList::const_iterator it = created.begin(); it != created.end(); ++it) {
        EXPECT_TRUE((*it)->isActivated());
    }

    command->undo();
    for (NodesList::const_iterator it = created.begin(); it != created.end(); ++it) {
        EXPECT_FALSE((*it)->isActivated());
    }
    EXPECT_TRUE(solver->getGuiInput(0) == nullptr);
    EXPECT_TRUE(solver->getGuiInput(1) == nullptr);
    expectKnobs(setup, solver, false);

    command->redo();
    for (NodesList::const_iterator it = created.begin(); it != created.end(); ++it) {
        EXPECT_TRUE((*it)->isActivated());
    }
    expectConnections(setup, solver, created);
    expectKnobs(setup, solver, true);
}

INSTANTIATE_TEST_CASE_P(AllSetups,
                        PyroQuickSetupsEachTest,
                        ::testing::Values(ePyroQuickSetupInitializeSources,
                                          ePyroQuickSetupInitializeSmoke,
                                          ePyroQuickSetupInitializeFire,
                                          ePyroQuickSetupInitializeExplosion,
                                          ePyroQuickSetupAddColorSource,
                                          ePyroQuickSetupReferenceBound,
                                          ePyroQuickSetupSetupSdfCollision,
                                          ePyroQuickSetupCreatePyroLook,
                                          ePyroQuickSetupCreateLights,
                                          ePyroQuickSetupCreateLightsCameras,
                                          ePyroQuickSetupCreateRenderStage,
                                          ePyroQuickSetupSharpenVolume,
                                          ePyroQuickSetupCacheSimulation));

const char* const kFirePath = "/materials/fire";

class PyroBakeQuickSetupsTest
    : public PyroQuickSetupsTest,
      public ::testing::WithParamInterface<PyroQuickSetupEnum> {
protected:
    NodePtr makeBake(const NodePtr& source)
    {
        const NodePtr bake = createNode(QString::fromUtf8(PLUGINID_NATRON_PYROBAKEVOLUME));
        if (bake && source) {
            connectNodes(source, bake, 0, true);
        }

        return bake;
    }

    static std::string stringOf(const NodePtr& node,
                                const char* name)
    {
        const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));

        return knob ? knob->getValue() : std::string("<missing>");
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));
        if (knob) {
            ignore_result(knob->setValue(value));
        }
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        const KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        if (knob) {
            ignore_result(knob->setValue(value));
        }
    }

    static PluginCounts expectedBakeCounts(PyroQuickSetupEnum setup)
    {
        PluginCounts counts;

        switch (setup) {
        case ePyroQuickSetupCreateMaterial:
            counts[PLUGINID_NATRON_USDVOLUMEMATERIAL] = 1;
            counts[PLUGINID_NATRON_GEOTOUSD] = 1;
            break;
        case ePyroQuickSetupCreateLights:
            counts[PLUGINID_NATRON_USDLIGHT] = 2;
            counts[PLUGINID_NATRON_USDMERGE] = 1;
            break;
        case ePyroQuickSetupCreateLightsCameras:
            counts[PLUGINID_NATRON_USDLIGHT] = 2;
            counts[PLUGINID_NATRON_USDCAMERA] = 1;
            counts[PLUGINID_NATRON_USDMERGE] = 1;
            break;
        case ePyroQuickSetupCreateRenderStage:
            counts[PLUGINID_NATRON_GEOTOUSD] = 1;
            counts[PLUGINID_NATRON_USDLIGHT] = 2;
            counts[PLUGINID_NATRON_USDCAMERA] = 1;
            counts[PLUGINID_NATRON_USDMERGE] = 1;
            counts[PLUGINID_NATRON_USDRENDER] = 1;
            break;
        case ePyroQuickSetupSharpenVolume:
            counts[PLUGINID_NATRON_PYROPOSTPROCESS] = 1;
            break;
        case ePyroQuickSetupCacheSimulation:
            counts[PLUGINID_NATRON_GEOFILECACHE] = 1;
            break;
        default:
            break;
        }

        return counts;
    }

    static void expectBakeConnections(PyroQuickSetupEnum setup,
                                      const NodePtr& solver,
                                      const NodePtr& bake,
                                      const NodesList& created)
    {
        const NodePtr merge = firstOf(created, PLUGINID_NATRON_USDMERGE);
        const NodePtr toUsd = firstOf(created, PLUGINID_NATRON_GEOTOUSD);

        EXPECT_EQ(solver, bake->getGuiInput(0));
        switch (setup) {
        case ePyroQuickSetupCreateMaterial: {
            const NodePtr material = firstOf(created, PLUGINID_NATRON_USDVOLUMEMATERIAL);
            ASSERT_TRUE(material != nullptr);
            ASSERT_TRUE(toUsd != nullptr);
            EXPECT_EQ(bake, toUsd->getGuiInput(0));
            EXPECT_EQ(material, toUsd->getGuiInput(1));
            break;
        }
        case ePyroQuickSetupCreateLights:
        case ePyroQuickSetupCreateLightsCameras:
            ASSERT_TRUE(merge != nullptr);
            ASSERT_TRUE(merge->getGuiInput(1) != nullptr);
            EXPECT_EQ(std::string(PLUGINID_NATRON_USDLIGHT), merge->getGuiInput(0)->getPluginID());
            EXPECT_EQ(std::string(PLUGINID_NATRON_USDLIGHT), merge->getGuiInput(1)->getPluginID());
            EXPECT_EQ(setup == ePyroQuickSetupCreateLightsCameras, merge->getGuiInput(2) != nullptr);
            break;
        case ePyroQuickSetupCreateRenderStage: {
            const NodePtr render = firstOf(created, PLUGINID_NATRON_USDRENDER);
            ASSERT_TRUE(toUsd != nullptr);
            ASSERT_TRUE(merge != nullptr);
            ASSERT_TRUE(render != nullptr);
            EXPECT_EQ(bake, toUsd->getGuiInput(0));
            EXPECT_EQ(toUsd, merge->getGuiInput(0));
            EXPECT_EQ(merge, render->getGuiInput(0));
            break;
        }
        case ePyroQuickSetupSharpenVolume:
            EXPECT_EQ(bake, firstOf(created, PLUGINID_NATRON_PYROPOSTPROCESS)->getGuiInput(0));
            break;
        case ePyroQuickSetupCacheSimulation:
            EXPECT_EQ(bake, firstOf(created, PLUGINID_NATRON_GEOFILECACHE)->getGuiInput(0));
            break;
        default:
            break;
        }
    }

    // The knobs each setup changes, as they read after it (applied) or before it.
    static void expectBakeKnobs(PyroQuickSetupEnum setup,
                                const NodePtr& solver,
                                const NodePtr& bake,
                                const NodesList& created,
                                bool applied)
    {
        switch (setup) {
        case ePyroQuickSetupCreateMaterial: {
            const NodePtr material = firstOf(created, PLUGINID_NATRON_USDVOLUMEMATERIAL);
            ASSERT_TRUE(material != nullptr);
            const std::string path = stringOf(material, kSceneParamPrimPath);
            EXPECT_FALSE(path.empty());
            EXPECT_EQ(applied ? path : std::string(), stringOf(bake, kPyroBakeParamMaterialPath));
            EXPECT_EQ(applied, boolOf(bake, kPyroBakeParamAssignMaterial));
            break;
        }
        case ePyroQuickSetupBreakMaterialReferences:
            EXPECT_EQ(applied ? std::string() : std::string(kFirePath), stringOf(bake, kPyroBakeParamMaterialPath));
            break;
        case ePyroQuickSetupSharpenVolume: {
            const KnobDoublePtr sharpening = std::dynamic_pointer_cast<KnobDouble>(solver->getKnobByName(kPyroSolverParamSharpening));
            ASSERT_TRUE(sharpening != nullptr);
            EXPECT_EQ(applied, sharpening->getValue() > 0.);
            break;
        }
        case ePyroQuickSetupCacheSimulation:
            EXPECT_EQ(applied, boolOf(solver, kPyroSolverParamCacheSimulation));
            break;
        default:
            break;
        }
    }
};

TEST_F(PyroBakeQuickSetupsTest, BakeMenuListsItsSetupsAndTheSolverMenuHasNoMaterialEntries)
{
    const std::vector<PyroQuickSetupInfo>& infos = pyroBakeQuickSetupInfos();
    const PyroQuickSetupEnum expected[] = { ePyroQuickSetupNone, ePyroQuickSetupCreateMaterial, ePyroQuickSetupBreakMaterialReferences,
                                            ePyroQuickSetupCreateLights, ePyroQuickSetupCreateLightsCameras, ePyroQuickSetupCreateRenderStage,
                                            ePyroQuickSetupSharpenVolume, ePyroQuickSetupCacheSimulation };

    ASSERT_EQ(sizeof(expected) / sizeof(expected[0]), infos.size());
    for (std::size_t i = 0; i < infos.size(); ++i) {
        EXPECT_EQ((int)expected[i], (int)infos[i].setup);
    }
    EXPECT_EQ((std::size_t)ePyroQuickSetupCount, pyroQuickSetupInfos().size());
}

TEST_F(PyroBakeQuickSetupsTest, RefusesTheSetupsThatNeedAnotherAnchor)
{
    std::string error;
    const NodePtr solver = makeSolver();
    const NodePtr bake = makeBake(solver);
    ASSERT_TRUE(bake != nullptr);

    EXPECT_TRUE(PyroQuickSetupCommand::create(ePyroQuickSetupCreatePyroLook, bake, getApp()->getProject(), &error) == nullptr);
    EXPECT_FALSE(error.empty());
    error.clear();
    EXPECT_TRUE(PyroQuickSetupCommand::create(ePyroQuickSetupCreateMaterial, solver, getApp()->getProject(), &error) == nullptr);
    EXPECT_FALSE(error.empty());
    error.clear();
    EXPECT_TRUE(PyroQuickSetupCommand::create(ePyroQuickSetupBreakMaterialReferences, NodePtr(), getApp()->getProject(), &error) == nullptr);
    EXPECT_FALSE(error.empty());
}

TEST_P(PyroBakeQuickSetupsTest, CreatesItsNodesAndOneUndoRestoresThem)
{
    const PyroQuickSetupEnum setup = GetParam();
    const NodePtr solver = makeSolver();
    const NodePtr bake = makeBake(solver);
    ASSERT_TRUE(solver != nullptr);
    ASSERT_TRUE(bake != nullptr);
    if (setup == ePyroQuickSetupBreakMaterialReferences) {
        setString(bake, kPyroBakeParamMaterialPath, kFirePath);
    }
    // Cache Simulation is on by default, so the setup's edit only shows when it starts off.
    if (setup == ePyroQuickSetupCacheSimulation) {
        setBool(solver, kPyroSolverParamCacheSimulation, false);
    }

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(setup, bake, getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr);
    EXPECT_TRUE(command->getCreatedNodes().empty());

    command->redo();
    const NodesList created = command->getCreatedNodes();
    EXPECT_EQ(solver, command->getSolver());
    EXPECT_TRUE(countsOf(created) == expectedBakeCounts(setup));
    expectBakeConnections(setup, solver, bake, created);
    expectBakeKnobs(setup, solver, bake, created, true);
    for (NodesList::const_iterator it = created.begin(); it != created.end(); ++it) {
        EXPECT_TRUE((*it)->isActivated());
    }

    command->undo();
    for (NodesList::const_iterator it = created.begin(); it != created.end(); ++it) {
        EXPECT_FALSE((*it)->isActivated());
    }
    EXPECT_EQ(solver, bake->getGuiInput(0));
    expectBakeKnobs(setup, solver, bake, created, false);

    command->redo();
    for (NodesList::const_iterator it = created.begin(); it != created.end(); ++it) {
        EXPECT_TRUE((*it)->isActivated());
    }
    expectBakeConnections(setup, solver, bake, created);
    expectBakeKnobs(setup, solver, bake, created, true);
}

INSTANTIATE_TEST_CASE_P(AllBakeSetups,
                        PyroBakeQuickSetupsTest,
                        ::testing::Values(ePyroQuickSetupCreateMaterial,
                                          ePyroQuickSetupBreakMaterialReferences,
                                          ePyroQuickSetupCreateLights,
                                          ePyroQuickSetupCreateLightsCameras,
                                          ePyroQuickSetupCreateRenderStage,
                                          ePyroQuickSetupSharpenVolume,
                                          ePyroQuickSetupCacheSimulation));

TEST_F(PyroBakeQuickSetupsTest, WithNoSolverUpstreamSharpenAndCacheFollowTheBakeNode)
{
    const NodePtr bake = makeBake(NodePtr());
    ASSERT_TRUE(bake != nullptr);

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> sharpen = PyroQuickSetupCommand::create(ePyroQuickSetupSharpenVolume, bake, getApp()->getProject(), &error);
    ASSERT_TRUE(sharpen != nullptr);
    sharpen->redo();
    EXPECT_TRUE(sharpen->getSolver() == nullptr);
    ASSERT_EQ((std::size_t)1, sharpen->getCreatedNodes().size());
    EXPECT_EQ(bake, sharpen->getCreatedNodes().front()->getGuiInput(0));

    const std::shared_ptr<PyroQuickSetupCommand> cache = PyroQuickSetupCommand::create(ePyroQuickSetupCacheSimulation, bake, getApp()->getProject(), &error);
    ASSERT_TRUE(cache != nullptr);
    cache->redo();
    ASSERT_EQ((std::size_t)1, cache->getCreatedNodes().size());
    EXPECT_EQ(bake, cache->getCreatedNodes().front()->getGuiInput(0));
    EXPECT_EQ(std::string(PLUGINID_NATRON_GEOFILECACHE), cache->getCreatedNodes().front()->getPluginID());
}

TEST_F(PyroBakeQuickSetupsTest, CreateMaterialFeedsTheGeoToUsdThatAlreadyFollowsAndMergesWithItsScene)
{
    const NodePtr bake = makeBake(makeSolver());
    const NodePtr toUsd = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTOUSD));
    const NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bake != nullptr);
    ASSERT_TRUE(toUsd != nullptr);
    ASSERT_TRUE(light != nullptr);
    connectNodes(bake, toUsd, 0, true);
    connectNodes(light, toUsd, 1, true);

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(ePyroQuickSetupCreateMaterial, bake, getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr);
    command->redo();
    const NodesList created = command->getCreatedNodes();
    const NodePtr material = firstOf(created, PLUGINID_NATRON_USDVOLUMEMATERIAL);
    const NodePtr merge = firstOf(created, PLUGINID_NATRON_USDMERGE);
    ASSERT_TRUE(material != nullptr);
    ASSERT_TRUE(merge != nullptr);
    EXPECT_TRUE(firstOf(created, PLUGINID_NATRON_GEOTOUSD) == nullptr);
    EXPECT_EQ(merge, toUsd->getGuiInput(1));
    EXPECT_EQ(light, merge->getGuiInput(0));
    EXPECT_EQ(material, merge->getGuiInput(1));

    command->undo();
    EXPECT_EQ(light, toUsd->getGuiInput(1));
}

TEST_F(PyroQuickSetupsTest, FireSetupSourcesFlameAndTemperatureAndUndoRestoresTheList)
{
    const NodePtr solver = makeSolver();
    ASSERT_TRUE(solver != nullptr);
    const std::shared_ptr<PyroSolver> effect = std::dynamic_pointer_cast<PyroSolver>(solver->getEffectInstance());
    ASSERT_TRUE(effect != nullptr);
    const std::vector<PyroQuickSource> before = effect->getSourceEntries();

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(ePyroQuickSetupInitializeFire, solver, getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr);
    command->redo();
    const std::vector<PyroQuickSource> after = effect->getSourceEntries();
    ASSERT_EQ((std::size_t)2, after.size());
    EXPECT_EQ(std::string("flame"), after[0].target);
    EXPECT_EQ(std::string("temperature"), after[1].target);

    command->undo();
    EXPECT_TRUE(effect->getSourceEntries() == before);
}

TEST_F(PyroQuickSetupsTest, SetupsExportTheFieldsTheyCreateAndUndoRestoresTheList)
{
    const NodePtr solver = makeSolver();
    ASSERT_TRUE(solver != nullptr);
    const std::shared_ptr<PyroSolver> effect = std::dynamic_pointer_cast<PyroSolver>(solver->getEffectInstance());
    ASSERT_TRUE(effect != nullptr);
    const std::vector<PyroQuickExport> before = effect->getExportEntries();
    const auto exported = [&effect](const char* field) {
        for (const PyroQuickExport& entry : effect->getExportEntries()) {
            if (entry.enabled && (entry.field == field)) {
                return true;
            }
        }

        return false;
    };
    ASSERT_FALSE(exported("flame"));
    ASSERT_FALSE(exported("Cd"));
    ASSERT_FALSE(exported("alpha"));

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> fire = PyroQuickSetupCommand::create(ePyroQuickSetupInitializeFire, solver, getApp()->getProject(), &error);
    ASSERT_TRUE(fire != nullptr) << error;
    fire->redo();
    EXPECT_TRUE(exported("flame"));
    const std::vector<PyroQuickExport> afterFire = effect->getExportEntries();
    ASSERT_EQ(before.size() + 1, afterFire.size());
    EXPECT_TRUE(std::equal(before.begin(), before.end(), afterFire.begin())) << "the entries already listed changed";
    EXPECT_EQ((int)ePyroExportVisualizationInvisible, afterFire.back().visualization);

    fire->undo();
    EXPECT_TRUE(effect->getExportEntries() == before);
    fire->redo();
    EXPECT_TRUE(effect->getExportEntries() == afterFire);

    const std::shared_ptr<PyroQuickSetupCommand> color = PyroQuickSetupCommand::create(ePyroQuickSetupAddColorSource, solver, getApp()->getProject(), &error);
    ASSERT_TRUE(color != nullptr) << error;
    color->redo();
    EXPECT_TRUE(exported("flame"));
    EXPECT_TRUE(exported("Cd"));
    EXPECT_TRUE(exported("alpha"));
    EXPECT_EQ(afterFire.size() + 2, effect->getExportEntries().size());

    color->undo();
    EXPECT_TRUE(effect->getExportEntries() == afterFire);
}

TEST_F(PyroQuickSetupsTest, FireSetupRasterizesTheFlameAndTemperatureItSources)
{
    const NodePtr solver = makeSolver();
    ASSERT_TRUE(solver != nullptr);

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(ePyroQuickSetupInitializeExplosion, solver, getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr);
    command->redo();
    const NodesList created = command->getCreatedNodes();
    const NodePtr rasterize = firstOf(created, PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES);
    ASSERT_TRUE(rasterize != nullptr);
    const KnobStringPtr attributes = std::dynamic_pointer_cast<KnobString>(rasterize->getKnobByName(kVolumeRasterizeParamAttributes));
    ASSERT_TRUE(attributes != nullptr);
    EXPECT_EQ(std::string("flame temperature"), attributes->getValue());
}

TEST_F(PyroQuickSetupsTest, TheEmitterSpansSeveralVoxelsOfACoarseSolver)
{
    const NodePtr solver = makeSolver();
    ASSERT_TRUE(solver != nullptr);
    const KnobDoublePtr voxelSize = std::dynamic_pointer_cast<KnobDouble>(solver->getKnobByName(kPyroSolverParamVoxelSize));
    ASSERT_TRUE(voxelSize != nullptr);
    ignore_result(voxelSize->setValue(0.2));

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(ePyroQuickSetupInitializeExplosion, solver, getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr);
    command->redo();
    const NodePtr sphere = firstOf(command->getCreatedNodes(), PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(sphere != nullptr);
    const KnobDoublePtr radius = std::dynamic_pointer_cast<KnobDouble>(sphere->getKnobByName(kGeoPrimitiveParamSphereRadius));
    ASSERT_TRUE(radius != nullptr);
    EXPECT_GE(radius->getValue(), 3. * 0.2 - 1e-9);
}

TEST_F(PyroQuickSetupsTest, RenderStageCameraFramesTheSolverBox)
{
    const NodePtr solver = makeSolver();
    ASSERT_TRUE(solver != nullptr);
    const KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(solver->getKnobByName(kPyroSolverParamSize));
    const KnobDoublePtr center = std::dynamic_pointer_cast<KnobDouble>(solver->getKnobByName(kPyroSolverParamCenter));
    ASSERT_TRUE(size != nullptr);
    ASSERT_TRUE(center != nullptr);

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(ePyroQuickSetupCreateRenderStage, solver, getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr);
    command->redo();
    const NodePtr camera = firstOf(command->getCreatedNodes(), PLUGINID_NATRON_USDCAMERA);
    ASSERT_TRUE(camera != nullptr);
    const KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kSceneParamTranslate));
    const KnobDoublePtr focal = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kUSDCameraParamFocalLength));
    const KnobDoublePtr vertical = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kUSDCameraParamVerticalAperture));
    ASSERT_TRUE(translate != nullptr);
    ASSERT_TRUE(focal != nullptr);
    ASSERT_TRUE(vertical != nullptr);
    EXPECT_DOUBLE_EQ(center->getValue(0), translate->getValue(0));
    EXPECT_DOUBLE_EQ(center->getValue(1), translate->getValue(1));
    const double distance = translate->getValue(2) - (center->getValue(2) + 0.5 * size->getValue(2));
    ASSERT_GT(distance, 0.);
    // The box's front face fits the vertical film back at that distance.
    const double halfHeightSeen = distance * 0.5 * vertical->getValue() / focal->getValue();
    EXPECT_GE(halfHeightSeen, 0.5 * size->getValue(1));
}

TEST_F(PyroQuickSetupsTest, ASetupMergesWithWhatAlreadyFeedsTheSolverAndUndoReconnectsIt)
{
    const NodePtr solver = makeSolver();
    const NodePtr upstream = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOMERGE));
    ASSERT_TRUE(solver != nullptr);
    ASSERT_TRUE(upstream != nullptr);
    connectNodes(upstream, solver, 0, true);

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(ePyroQuickSetupInitializeSmoke, solver, getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr);
    command->redo();
    const NodesList created = command->getCreatedNodes();
    const NodePtr merge = firstOf(created, PLUGINID_NATRON_GEOMERGE);
    const NodePtr rasterize = firstOf(created, PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES);
    ASSERT_TRUE(merge != nullptr);
    ASSERT_TRUE(rasterize != nullptr);
    EXPECT_EQ(merge, solver->getGuiInput(0));
    EXPECT_EQ(upstream, merge->getGuiInput(0));
    EXPECT_EQ(rasterize, merge->getGuiInput(1));

    command->undo();
    EXPECT_EQ(upstream, solver->getGuiInput(0));
    EXPECT_FALSE(merge->isActivated());
}

TEST_F(PyroQuickSetupsTest, WithoutASolverTheSetupCreatesOneAndUndoRemovesIt)
{
    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(ePyroQuickSetupInitializeExplosion, NodePtr(), getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr);
    command->redo();

    const NodePtr solver = command->getSolver();
    ASSERT_TRUE(solver != nullptr);
    EXPECT_EQ(std::string(PLUGINID_NATRON_PYROSOLVER), solver->getPluginID());
    const NodesList created = command->getCreatedNodes();
    EXPECT_EQ(1, countsOf(created)[PLUGINID_NATRON_PYROSOLVER]);
    EXPECT_EQ(1, countsOf(created)[PLUGINID_NATRON_PYROSOURCE]);
    EXPECT_EQ(1, countsOf(created)[PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES]);
    EXPECT_EQ(1, countsOf(created)[PLUGINID_NATRON_GEOPRIMITIVE]);
    EXPECT_TRUE(boolOf(solver, kPyroSolverParamAddExpansion));
    const NodePtr source = firstOf(created, PLUGINID_NATRON_PYROSOURCE);
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(source->getGuiInput(0) != nullptr);
    EXPECT_EQ(std::string(PLUGINID_NATRON_GEOPRIMITIVE), source->getGuiInput(0)->getPluginID());

    command->undo();
    for (NodesList::const_iterator it = created.begin(); it != created.end(); ++it) {
        EXPECT_FALSE((*it)->isActivated());
    }
}

TEST_F(PyroQuickSetupsCookTest, ReferenceBoundSourcesTheBoundFieldItNamesSoTheSolverCooks)
{
    const double voxel = 0.2;
    const NodePtr emitter = sphere(0.5);
    const NodePtr density = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBFROMPOLYGONS));
    const NodePtr solver = makeSolver();
    ASSERT_TRUE(emitter != nullptr && density != nullptr && solver != nullptr);
    connectNodes(emitter, density, 0, true);
    set<KnobBool>(density, kVDBFromPolygonsParamFogVDB, true);
    set<KnobBool>(density, kVDBFromPolygonsParamDistanceVDB, false);
    set<KnobDouble>(density, kVDBFromPolygonsParamVoxelSize, voxel);
    connectNodes(density, solver, 0, true);
    set<KnobDouble>(solver, kPyroSolverParamVoxelSize, voxel);
    set<KnobChoice>(solver, kPyroSolverParamSimulationType, (int)ePyroSimulationSparse);
    for (int d = 0; d < 3; ++d) {
        set<KnobDouble>(solver, kPyroSolverParamSize, 2.4, d);
        set<KnobDouble>(solver, kPyroSolverParamCenter, 0., d);
    }

    std::string error;
    const std::shared_ptr<PyroQuickSetupCommand> command = PyroQuickSetupCommand::create(ePyroQuickSetupReferenceBound, solver, getApp()->getProject(), &error);
    ASSERT_TRUE(command != nullptr) << error;
    command->redo();

    const std::shared_ptr<PyroSolver> effect = std::dynamic_pointer_cast<PyroSolver>(solver->getEffectInstance());
    ASSERT_TRUE(effect != nullptr);
    const std::vector<PyroQuickSource> sources = effect->getSourceEntries();
    const bool sourcesBound = std::any_of(sources.begin(), sources.end(), [](const PyroQuickSource& source) {
        return (source.volume == "bound") && (source.target == "bound");
    });
    EXPECT_TRUE(sourcesBound);

    const NodePtr bound = firstOf(command->getCreatedNodes(), PLUGINID_NATRON_VDBFROMPOLYGONS);
    ASSERT_TRUE(bound != nullptr);
    const NodePtr boundShape = sphere(0.8);
    ASSERT_TRUE(boundShape != nullptr);
    connectNodes(boundShape, bound, 0, true);

    const KnobIntPtr startFrame = std::dynamic_pointer_cast<KnobInt>(solver->getKnobByName(kPyroSolverParamStartFrame));
    ASSERT_TRUE(startFrame != nullptr);
    GeoDetailConstPtr detail;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(solver, startFrame->getValue() + 2, &detail, &error)) << error;
    EXPECT_TRUE(detail != nullptr);
}
