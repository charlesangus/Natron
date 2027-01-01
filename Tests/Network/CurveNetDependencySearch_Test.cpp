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

#include <list>
#include <set>
#include <string>
#include <vector>

#include <QCoreApplication>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetDependencySearch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

class CurveNetCycles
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

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const std::string& name)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr node = getApp()->createNode(args);
        if (node) {
            node->setScriptName(name);
        }
        EXPECT_TRUE(bool(node)) << pluginId;

        return node;
    }

    NodePtr createProject(const std::string& pluginId,
                          const std::string& name)
    {
        return create(pluginId, getApp()->getProject(), name);
    }

    NodePtr createIn(const NodePtr& network,
                     const std::string& pluginId,
                     const std::string& name)
    {
        const NodeCollectionPtr inside = network ? std::dynamic_pointer_cast<NodeCollection>(network->getEffectInstance()) : NodeCollectionPtr();

        return inside ? create(pluginId, inside, name) : NodePtr();
    }

    static KnobIPtr knobOf(const NodePtr& node,
                           const std::string& name)
    {
        const KnobIPtr knob = node ? node->getKnobByName(name) : KnobIPtr();
        EXPECT_TRUE(bool(knob)) << name;

        return knob;
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    CurveNetKnobDrivers& drivers()
    {
        return *getApp()->getCurveNetKnobDrivers();
    }
};

TEST_F(CurveNetCycles, NodeSearchFindsDrivenUpstreamKnob)
{
    const NodePtr net = createProject(PLUGINID_NATRON_CURVENETWORK, "Net");
    const NodePtr self = createIn(net, PLUGINID_CURVE_WAVE, "Self");
    const NodePtr driver = createIn(net, PLUGINID_CURVE_WAVE, "Driver");
    const NodePtr constant = createProject(PLUGINID_NATRON_CONSTANT, "Plate");
    const NodePtr upstream = createProject(PLUGINID_NATRON_GRADE, "Upstream");
    const NodePtr sampled = createProject(PLUGINID_NATRON_GRADE, "Sampled");
    ASSERT_TRUE(self && driver && constant && upstream && sampled);
    ASSERT_TRUE(upstream->connectInput(constant, 0));
    ASSERT_TRUE(sampled->connectInput(upstream, 0));
    const KnobIPtr multiply = knobOf(upstream, kGradeParamMultiply);
    ASSERT_TRUE(bool(multiply));

    {
        CurveNetDependencySearch search(self, KnobIPtr(), &drivers());
        EXPECT_FALSE(search.searchNode(sampled).isFound());
    }

    // The two waves are not connected: the network as a whole drives the parameter.
    drivers().setDriven(driver, { { multiply, 0 } });
    {
        CurveNetDependencySearch search(self, KnobIPtr(), &drivers());
        EXPECT_TRUE(search.isInNetwork());
        const CurveNetDependencySearch::Cycle cycle = search.searchNode(sampled);
        EXPECT_EQ((int)CurveNetDependencySearch::Closure::Driven, (int)cycle.closure);
        EXPECT_EQ(multiply, cycle.knob);
        EXPECT_EQ(0, cycle.dimension);

        // Not downstream of the driven knob.
        EXPECT_FALSE(search.searchNode(constant).isFound());
        const std::set<CurveNetKnobDrivers::Dimension> reached = search.takeReached();
        EXPECT_EQ(1u, reached.count(CurveNetKnobDrivers::Dimension(multiply.get(), 0)));
    }

    // Reaching self is a cycle too.
    {
        CurveNetDependencySearch search(self, KnobIPtr(), &drivers());
        const CurveNetDependencySearch::Cycle cycle = search.searchNode(self);
        EXPECT_EQ((int)CurveNetDependencySearch::Closure::Self, (int)cycle.closure);
        EXPECT_FALSE(bool(cycle.knob));
    }

    drivers().setDriven(driver, std::vector<std::pair<KnobIPtr, int>>());
    {
        CurveNetDependencySearch search(self, KnobIPtr(), &drivers());
        EXPECT_FALSE(search.searchNode(sampled).isFound());
    }
}

TEST_F(CurveNetCycles, NodeSearchListsForeignDrivers)
{
    const NodePtr net = createProject(PLUGINID_NATRON_CURVENETWORK, "Net");
    const NodePtr self = createIn(net, PLUGINID_CURVE_WAVE, "Self");
    const NodePtr other = createProject(PLUGINID_NATRON_CURVENETWORK, "Other");
    const NodePtr driver = createIn(other, PLUGINID_CURVE_WAVE, "Driver");
    const NodePtr gen = createIn(other, PLUGINID_CURVE_WAVE, "Gen");
    const NodePtr constant = createProject(PLUGINID_NATRON_CONSTANT, "Plate");
    const NodePtr grade = createProject(PLUGINID_NATRON_GRADE, "Grade");
    const NodePtr move = createProject(PLUGINID_NATRON_TRANSFORM, "Move");
    ASSERT_TRUE(self && driver && gen && constant && grade && move);
    ASSERT_TRUE(grade->connectInput(constant, 0));
    ASSERT_TRUE(move->connectInput(grade, 0));

    const KnobIPtr multiply = knobOf(grade, kGradeParamMultiply);
    const KnobIPtr rotate = knobOf(move, kTransformNodeParamRotate);
    ASSERT_TRUE(bool(multiply));
    ASSERT_TRUE(bool(rotate));
    drivers().setDriven(driver, { { multiply, 0 } });
    ASSERT_NO_THROW(rotate->setExpression(0, "curveNet(\"Other/Gen/out\")", false, false));
    pumpPosted();

    CurveNetDependencySearch search(self, KnobIPtr(), &drivers());
    EXPECT_FALSE(search.searchNode(move).isFound());
    const std::vector<NodePtr> foreign = search.takeForeignDrivers();
    const std::set<NodePtr> met(foreign.begin(), foreign.end());
    EXPECT_EQ(2u, foreign.size());
    EXPECT_EQ(1u, met.count(driver));
    EXPECT_EQ(1u, met.count(gen));

    // The same network seen from inside it is a cycle, and lists no driver of its own.
    CurveNetDependencySearch inside(gen, KnobIPtr(), &drivers());
    const CurveNetDependencySearch::Cycle cycle = inside.searchNode(move);
    EXPECT_TRUE(cycle.isFound());
    for (const NodePtr& node : inside.takeForeignDrivers()) {
        EXPECT_NE(driver, node);
        EXPECT_NE(gen, node);
    }
}
