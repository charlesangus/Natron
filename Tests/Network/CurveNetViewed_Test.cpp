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
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNoise.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOutput.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetViewer.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::CurveNetViewer;
using NATRON_NAMESPACE::CurveNetwork;
using NATRON_NAMESPACE::KnobString;
using NATRON_NAMESPACE::NodeCollection;
using NATRON_NAMESPACE::NodeCollectionPtr;
using NATRON_NAMESPACE::NodePtr;

class CurveNetViewed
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
    }

    virtual void TearDown() OVERRIDE
    {
        container.reset();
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

    std::string viewedName() const
    {
        KnobString* knob = dynamic_cast<KnobString*>(container->getKnobByName(kCurveNetworkParamViewedNode).get());

        return knob ? knob->getValue() : std::string("<no knob>");
    }

    void setViewedName(const std::string& name)
    {
        KnobString* knob = dynamic_cast<KnobString*>(container->getKnobByName(kCurveNetworkParamViewedNode).get());
        ASSERT_TRUE(knob != nullptr);
        ignore_result(knob->setValue(name));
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
    NodePtr output;
    NodePtr wave;
    NodePtr noise;
};

TEST_F(CurveNetViewed, DefaultsToTheOutput)
{
    EXPECT_TRUE(networkOf()->getViewedNode() == output);
    EXPECT_TRUE(networkOf()->getEditorNode() == output);
    EXPECT_EQ("", viewedName());
}

TEST_F(CurveNetViewed, SetSavesTheNameAndFollowsRenames)
{
    networkOf()->setViewedNode(wave);
    EXPECT_TRUE(networkOf()->getViewedNode() == wave);
    EXPECT_EQ("Wave", viewedName());

    wave->setScriptName("Swell");
    EXPECT_EQ("Swell", viewedName());
    EXPECT_TRUE(networkOf()->getViewedNode() == wave);

    // The Output is the default, so viewing it saves no name.
    networkOf()->setViewedNode(output);
    EXPECT_TRUE(networkOf()->getViewedNode() == output);
    EXPECT_EQ("", viewedName());
}

TEST_F(CurveNetViewed, WritingTheNameViewsThatNode)
{
    networkOf()->setViewedNode(wave);
    setViewedName("Noise");
    EXPECT_TRUE(networkOf()->getViewedNode() == noise);
    setViewedName("Nothing");
    EXPECT_TRUE(networkOf()->getViewedNode() == output);
    setViewedName("");
    EXPECT_TRUE(networkOf()->getViewedNode() == output);
}

TEST_F(CurveNetViewed, OnlyCurveNodesOfTheNetworkAreViewed)
{
    const NodePtr outside = create(PLUGINID_CURVE_WAVE, getApp()->getProject(), "Outside");
    const NodePtr dot = create(PLUGINID_NATRON_DOT, inside(), "Dot");
    ASSERT_TRUE(outside && dot);

    networkOf()->setViewedNode(noise);
    networkOf()->setViewedNode(outside);
    networkOf()->setViewedNode(dot);
    EXPECT_TRUE(networkOf()->getViewedNode() == noise);
    EXPECT_EQ("Noise", viewedName());
    EXPECT_FALSE(networkOf()->canView(outside));
    EXPECT_FALSE(networkOf()->canView(dot));
    EXPECT_TRUE(networkOf()->canView(output));
}

TEST_F(CurveNetViewed, DeletedNodeFallsBackUntilRestored)
{
    networkOf()->setViewedNode(wave);
    deactivate(wave);
    EXPECT_TRUE(networkOf()->getViewedNode() == output);
    EXPECT_EQ("Wave", viewedName());
    activate(wave);
    EXPECT_TRUE(networkOf()->getViewedNode() == wave);
}

TEST_F(CurveNetViewed, CurveViewerTakesPrecedence)
{
    networkOf()->setViewedNode(wave);
    const NodePtr viewerNode = create(PLUGINID_CURVE_VIEWER, inside(), "CurveViewer");
    CurveNetViewer* const viewer = viewerOf(viewerNode);
    ASSERT_TRUE(viewer != nullptr);
    EXPECT_TRUE(networkOf()->getCurveViewerNode() == viewerNode);
    EXPECT_FALSE(networkOf()->canView(viewerNode));

    // With nothing connected to the shown input the editor shows nothing, not the Viewed node.
    EXPECT_TRUE(networkOf()->getEditorNode() == nullptr);

    const int first = viewer->revealInput(1);
    ASSERT_GE(first, 0);
    EXPECT_TRUE(viewerNode->connectInput(noise, first));
    EXPECT_TRUE(networkOf()->getEditorNode() == noise);

    const NodePtr grain = create(PLUGINID_CURVE_NOISE, inside(), "Grain");
    ASSERT_TRUE(bool(grain));
    const int third = viewer->revealInput(3);
    ASSERT_GE(third, 0);
    EXPECT_TRUE(viewerNode->connectInput(grain, third));
    viewer->setShownInput(3);
    EXPECT_EQ(3, viewer->getShownInput());
    EXPECT_TRUE(networkOf()->getEditorNode() == grain);

    viewer->setShownInput(2);
    EXPECT_TRUE(networkOf()->getEditorNode() == nullptr);
    viewer->setShownInput(42);
    EXPECT_EQ(CurveNetViewer::kInputCount, viewer->getShownInput());
    EXPECT_EQ(-1, viewer->revealInput(CurveNetViewer::kInputCount + 1));

    deactivate(viewerNode);
    EXPECT_TRUE(networkOf()->getCurveViewerNode() == nullptr);
    EXPECT_TRUE(networkOf()->getEditorNode() == wave);
}

TEST_F(CurveNetViewed, WatchersHearOnlyChanges)
{
    int heard = 0;
    const int watch = networkOf()->watchEditorNode([&heard]() { ++heard; });
    pumpPosted();
    const int settled = heard;

    networkOf()->setViewedNode(wave);
    networkOf()->setViewedNode(noise);
    pumpPosted();
    EXPECT_EQ(settled + 1, heard);

    networkOf()->setViewedNode(noise);
    networkOf()->requestEditorNodeRefresh();
    pumpPosted();
    EXPECT_EQ(settled + 1, heard);

    networkOf()->unwatchEditorNode(watch);
    networkOf()->setViewedNode(wave);
    pumpPosted();
    EXPECT_EQ(settled + 1, heard);
}

TEST_F(CurveNetViewed, WatchersHearTheCurveViewerGoAndComeBack)
{
    networkOf()->setViewedNode(wave);
    const NodePtr viewerNode = create(PLUGINID_CURVE_VIEWER, inside(), "CurveViewer");
    CurveNetViewer* const viewer = viewerOf(viewerNode);
    ASSERT_TRUE(viewer != nullptr);
    const int first = viewer->revealInput(1);
    ASSERT_GE(first, 0);
    EXPECT_TRUE(viewerNode->connectInput(noise, first));
    pumpPosted();

    int heard = 0;
    NodePtr heardEditor;
    const int watch = networkOf()->watchEditorNode([this, &heard, &heardEditor]() {
        ++heard;
        heardEditor = networkOf()->getEditorNode();
    });

    deactivate(viewerNode);
    pumpPosted();
    EXPECT_EQ(1, heard);
    EXPECT_TRUE(heardEditor == wave);

    activate(viewerNode);
    pumpPosted();
    EXPECT_EQ(2, heard);
    EXPECT_TRUE(heardEditor == noise);

    // Destroying a node skips notifyNodeDeactivated(); the editor still has to leave the viewer.
    viewerNode->destroyNode(true, false);
    pumpPosted();
    EXPECT_EQ(3, heard);
    EXPECT_TRUE(heardEditor == wave);

    networkOf()->unwatchEditorNode(watch);
}
