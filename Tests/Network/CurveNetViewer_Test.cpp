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
#include <memory>
#include <string>

#include <QCoreApplication>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNoise.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOutput.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetViewer.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Project.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetViewer;
using NATRON_NAMESPACE::CurveNetwork;
using NATRON_NAMESPACE::NetworkPorts;
using NATRON_NAMESPACE::NodeCollection;
using NATRON_NAMESPACE::NodeCollectionPtr;
using NATRON_NAMESPACE::NodePtr;

class CurveNetViewerTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        container = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
        ASSERT_TRUE(networkOf() != nullptr);
        output = networkOf()->getResultNode();
        if (!output) {
            output = create(PLUGINID_CURVE_OUTPUT, inside(), "Output");
        }
        wave = create(PLUGINID_CURVE_WAVE, inside(), "Wave");
        noise = create(PLUGINID_CURVE_NOISE, inside(), "Noise");
        ASSERT_TRUE(output && wave && noise);
        ASSERT_TRUE(networkOf()->getResultNode() == output);
        viewerNode = networkOf()->getCurveViewerNode();
        ASSERT_TRUE(viewerOf(viewerNode) != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        container.reset();
        viewerNode.reset();
        output.reset();
        wave.reset();
        noise.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const std::string& name)
    {
        NATRON_NAMESPACE::CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr node = getApp()->createNode(args);
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    NodeCollectionPtr inside() const
    {
        return std::dynamic_pointer_cast<NodeCollection>(container->getEffectInstance());
    }

    CurveNetwork* networkOf() const
    {
        return container ? dynamic_cast<CurveNetwork*>(container->getEffectInstance().get()) : nullptr;
    }

    static CurveNetViewer* viewerOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetViewer*>(node->getEffectInstance().get()) : nullptr;
    }

    // Reconnects the network's viewer input number to node; null node leaves it disconnected.
    bool connectViewerInput(int number,
                            const NodePtr& node)
    {
        CurveNetViewer* const viewer = viewerOf(viewerNode);
        const int index = viewer ? viewer->revealInput(number) : -1;
        if (index < 0) {
            return false;
        }
        if (viewerNode->getInput(index)) {
            viewerNode->disconnectInput(index);
        }

        return !node || viewerNode->connectInput(node, index);
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    static void deactivate(const NodePtr& node)
    {
        node->deactivate(std::list<NodePtr>(), true, false, true, false);
    }

    static void activate(const NodePtr& node)
    {
        node->activate(std::list<NodePtr>(), true, false);
    }

    NodePtr container;
    NodePtr viewerNode;
    NodePtr output;
    NodePtr wave;
    NodePtr noise;
};

TEST_F(CurveNetViewerTest, ADisconnectedViewerInputShowsNothing)
{
    EXPECT_TRUE(networkOf()->getEditorNode() == output);
    ASSERT_TRUE(connectViewerInput(1, NodePtr()));
    EXPECT_TRUE(networkOf()->getCurveViewerNode() == viewerNode);
    EXPECT_EQ(1, viewerOf(viewerNode)->getShownInput());
    EXPECT_TRUE(networkOf()->getEditorNode() == nullptr);
}

TEST_F(CurveNetViewerTest, OnlyCurveNodesOfTheNetworkCanBeViewed)
{
    const NodePtr outside = create(PLUGINID_CURVE_WAVE, getApp()->getProject(), "Outside");
    const NodePtr dot = create(PLUGINID_NATRON_DOT, inside(), "Dot");
    ASSERT_TRUE(outside && dot);

    EXPECT_FALSE(networkOf()->canView(outside));
    EXPECT_FALSE(networkOf()->canView(dot));
    EXPECT_FALSE(networkOf()->canView(viewerNode));
    EXPECT_TRUE(networkOf()->canView(output));
    EXPECT_TRUE(networkOf()->canView(wave));
}

TEST_F(CurveNetViewerTest, EditorNodeIsTheShownInput)
{
    CurveNetViewer* const viewer = viewerOf(viewerNode);
    EXPECT_TRUE(networkOf()->getCurveViewerNode() == viewerNode);
    EXPECT_TRUE(networkOf()->getEditorNode() == output);

    EXPECT_TRUE(connectViewerInput(1, noise));
    EXPECT_TRUE(networkOf()->getEditorNode() == noise);

    const int third = viewer->revealInput(3);
    ASSERT_GE(third, 0);
    EXPECT_TRUE(viewerNode->connectInput(wave, third));
    viewer->setShownInput(3);
    EXPECT_EQ(3, viewer->getShownInput());
    EXPECT_TRUE(networkOf()->getEditorNode() == wave);

    viewer->setShownInput(2);
    EXPECT_TRUE(networkOf()->getEditorNode() == nullptr);
    viewer->setShownInput(42);
    EXPECT_EQ(CurveNetViewer::kInputCount, viewer->getShownInput());
    EXPECT_EQ(-1, viewer->revealInput(CurveNetViewer::kInputCount + 1));

    viewer->setShownInput(1);
    EXPECT_TRUE(networkOf()->getEditorNode() == noise);
    deactivate(viewerNode);
    EXPECT_TRUE(networkOf()->getCurveViewerNode() == nullptr);
    EXPECT_TRUE(networkOf()->getEditorNode() == nullptr);
}

TEST_F(CurveNetViewerTest, WatchersHearOnlyChanges)
{
    ASSERT_TRUE(connectViewerInput(1, noise));
    CurveNetViewer* const viewer = viewerOf(viewerNode);
    const int second = viewer->revealInput(2);
    ASSERT_GE(second, 0);
    EXPECT_TRUE(viewerNode->connectInput(wave, second));

    int heard = 0;
    NodePtr heardEditor;
    const int watch = networkOf()->watchEditorNode([this, &heard, &heardEditor]() {
        ++heard;
        heardEditor = networkOf()->getEditorNode();
    });
    networkOf()->requestEditorNodeRefresh();
    pumpPosted();
    const int settled = heard;
    EXPECT_TRUE(networkOf()->getEditorNode() == noise);

    viewer->setShownInput(2);
    pumpPosted();
    EXPECT_EQ(settled + 1, heard);
    EXPECT_TRUE(heardEditor == wave);

    viewer->setShownInput(2);
    networkOf()->requestEditorNodeRefresh();
    pumpPosted();
    EXPECT_EQ(settled + 1, heard);

    networkOf()->unwatchEditorNode(watch);
    viewer->setShownInput(1);
    pumpPosted();
    EXPECT_EQ(settled + 1, heard);
}

TEST_F(CurveNetViewerTest, WatchersHearTheViewerGoAndComeBack)
{
    ASSERT_TRUE(connectViewerInput(1, noise));
    pumpPosted();

    int heard = 0;
    NodePtr heardEditor = noise;
    const int watch = networkOf()->watchEditorNode([this, &heard, &heardEditor]() {
        ++heard;
        heardEditor = networkOf()->getEditorNode();
    });

    deactivate(viewerNode);
    pumpPosted();
    EXPECT_EQ(1, heard);
    EXPECT_TRUE(heardEditor == nullptr);

    activate(viewerNode);
    pumpPosted();
    EXPECT_EQ(2, heard);
    EXPECT_TRUE(heardEditor == noise);

    // Destroying a node skips notifyNodeDeactivated(); the editor still has to leave the viewer.
    viewerNode->destroyNode(true, false);
    pumpPosted();
    EXPECT_EQ(3, heard);
    EXPECT_TRUE(heardEditor == nullptr);

    networkOf()->unwatchEditorNode(watch);
}

TEST_F(CurveNetViewerTest, AutoConnectPutsTheViewerBelowWithoutSplicingIt)
{
    NetworkPorts* const outputPorts = NATRON_NAMESPACE::networkPortsOf(output);
    ASSERT_TRUE(outputPorts != nullptr);
    ASSERT_TRUE(outputPorts->connectPort(0, wave, std::string()));
    ASSERT_TRUE(connectViewerInput(1, NodePtr()));
    EXPECT_TRUE(viewerNode->hasNoOutputs());
    EXPECT_FALSE(viewerNode->isOutputNode());
    EXPECT_FALSE(wave->hasNoOutputs());

    EXPECT_TRUE(inside()->autoConnectNodes(wave, viewerNode));
    EXPECT_TRUE(output->getInput(0) == wave);
    bool readsWave = false;
    for (int i = 0; i < viewerNode->getNInputs(); ++i) {
        readsWave = readsWave || (viewerNode->getInput(i) == wave);
    }
    EXPECT_TRUE(readsWave);
}
