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

#include "Engine/AppInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoFileCache.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Pyro/PyroBakeVolume.h"
#include "Engine/Nodes/Pyro/PyroPostProcess.h"
#include "Engine/Nodes/Pyro/PyroQuickSetups.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"
#include "Engine/Nodes/Pyro/PyroSourceNode.h"
#include "Engine/Nodes/Pyro/VolumeRasterizeAttributes.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Project.h"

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
    EXPECT_TRUE(boolOf(solver, kPyroSolverParamAddExpansion));

    command->undo();
    for (NodesList::const_iterator it = created.begin(); it != created.end(); ++it) {
        EXPECT_FALSE((*it)->isActivated());
    }
}
