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
#include <QString>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOutput.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetViewer.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Project.h"
#include "Engine/ViewerInputLocks.h"

NATRON_NAMESPACE_USING

class CurveNetViewerLocksTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        container = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
        ASSERT_TRUE(networkOf() != nullptr);
        output = networkOf()->getResultNode();
        wave = create(PLUGINID_CURVE_WAVE, inside(), "Wave");
        ASSERT_TRUE(output && wave);
        viewerNode = networkOf()->getCurveViewerNode();
        ASSERT_TRUE(viewer() != nullptr);
        ASSERT_TRUE(viewerNode->getInput(0) == output);
        viewer()->setShownInput(1);
    }

    virtual void TearDown() OVERRIDE
    {
        container.reset();
        output.reset();
        wave.reset();
        viewerNode.reset();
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

    CurveNetViewer* viewer() const
    {
        return viewerNode ? dynamic_cast<CurveNetViewer*>(viewerNode->getEffectInstance().get()) : nullptr;
    }

    std::string label() const
    {
        const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(viewerNode->getKnobByName(kUserLabelKnobName));

        return knob ? knob->getValue() : std::string("<no label knob>");
    }

    std::string viewing(const NodePtr& node) const
    {
        return "Viewing: " + node->getScriptName();
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    NodePtr container;
    NodePtr output;
    NodePtr wave;
    NodePtr viewerNode;
};

TEST_F(CurveNetViewerLocksTest, LockKnobsAreSecretAndEmpty)
{
    EXPECT_TRUE(viewerInputLocksOf(viewerNode) == viewer());
    EXPECT_EQ(CurveNetViewer::kInputCount, viewer()->getLockableInputCount());
    for (int i = 0; i < CurveNetViewer::kInputCount; ++i) {
        const KnobIPtr knob = viewerNode->getKnobByName("lockedInput" + std::to_string(i + 1));
        ASSERT_TRUE(knob != nullptr) << i;
        EXPECT_TRUE(knob->getIsSecret()) << i;
        EXPECT_EQ(std::string("Locked Input ") + std::to_string(i + 1), knob->getLabel());
        EXPECT_EQ(std::string(), viewer()->getLockedInput(i));
    }
    viewer()->setLockedInput(-1, "Ignored");
    viewer()->setLockedInput(CurveNetViewer::kInputCount, "Ignored");
    EXPECT_EQ(std::string(), viewer()->getLockedInput(-1));
    EXPECT_EQ(std::string(), viewer()->getLockedInput(CurveNetViewer::kInputCount));
}

TEST_F(CurveNetViewerLocksTest, LabelShowsTheViewedNodeAndTheLocks)
{
    EXPECT_EQ(viewing(output), label());
    EXPECT_FALSE(viewerNode->hasUserColor());

    viewer()->setLockedInput(2, wave->getScriptName());
    EXPECT_EQ(viewing(output) + "\nLocked input 3 to " + wave->getScriptName(), label());
    EXPECT_TRUE(viewerNode->hasUserColor());

    const int second = viewer()->revealInput(2);
    ASSERT_TRUE(second >= 0);
    ASSERT_TRUE(viewerNode->connectInput(wave, second));
    viewer()->setShownInput(2);
    EXPECT_EQ(viewing(wave) + "\nLocked input 3 to " + wave->getScriptName(), label());

    const std::string lockedName = wave->getScriptName();
    wave->setScriptName("Sine");
    pumpPosted();
    EXPECT_EQ(std::string("Viewing: Sine\nLocked input 3 to ") + lockedName, label());

    // As on the image Viewer, a lock names its node, so a rename leaves it naming no node.
    EXPECT_TRUE(resolveLockedInput(*viewer(), *viewerNode, 2) == nullptr);
    EXPECT_EQ(std::string(), viewer()->getLockedInput(2));
    EXPECT_EQ(std::string("Viewing: Sine"), label());
    EXPECT_FALSE(viewerNode->hasUserColor());
}

TEST_F(CurveNetViewerLocksTest, UserTextStaysAheadOfTheViewerLines)
{
    const KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(viewerNode->getKnobByName(kUserLabelKnobName));
    ASSERT_TRUE(knob != nullptr);
    knob->setValue("Notes\nViewing angle");
    viewer()->setLockedInput(0, output->getScriptName());
    EXPECT_EQ("Notes\nViewing angle\n" + viewing(output) + "\nLocked input 1 to " + output->getScriptName(), label());
    viewer()->setLockedInput(0, std::string());
    EXPECT_EQ("Notes\nViewing angle\n" + viewing(output), label());
}

TEST_F(CurveNetViewerLocksTest, ALockedInputRecallsItsNode)
{
    viewer()->setLockedInput(1, wave->getScriptName());
    EXPECT_TRUE(resolveLockedInput(*viewer(), *viewerNode, 1) == wave);
    EXPECT_EQ(wave->getScriptName(), viewer()->getLockedInput(1));
    EXPECT_TRUE(resolveLockedInput(*viewer(), *viewerNode, 0) == nullptr);
}

TEST_F(CurveNetViewerLocksTest, ALockToAVanishedNodeClears)
{
    viewer()->setLockedInput(1, wave->getScriptName());
    wave->deactivate(std::list<NodePtr>(), true, false, true, false);
    EXPECT_TRUE(resolveLockedInput(*viewer(), *viewerNode, 1) == nullptr);
    EXPECT_EQ(std::string(), viewer()->getLockedInput(1));
    EXPECT_EQ(viewing(output), label());
    EXPECT_FALSE(viewerNode->hasUserColor());

    viewer()->setLockedInput(4, "NoSuchNode");
    EXPECT_TRUE(resolveLockedInput(*viewer(), *viewerNode, 4) == nullptr);
    EXPECT_EQ(std::string(), viewer()->getLockedInput(4));
}

TEST_F(CurveNetViewerLocksTest, UnlockingGivesBackTheUserColour)
{
    viewerNode->setColor(0.2, 0.4, 0.6);
    viewer()->setLockedInput(0, output->getScriptName());
    bool hasColour = false;
    double rgb[3] = { 0., 0., 0. };
    ASSERT_TRUE(viewer()->getColourToSave(&hasColour, rgb));
    EXPECT_TRUE(hasColour);
    EXPECT_NEAR(0.4, rgb[1], 1e-6);

    viewer()->setLockedInput(0, std::string());
    EXPECT_FALSE(viewer()->getColourToSave(&hasColour, rgb));
    double r, g, b;
    viewerNode->getUserColor(&r, &g, &b);
    EXPECT_NEAR(0.2, r, 1e-6);
    EXPECT_NEAR(0.4, g, 1e-6);
    EXPECT_NEAR(0.6, b, 1e-6);
}

TEST_F(CurveNetViewerLocksTest, LocksSurviveSaveAndLoad)
{
    viewer()->setLockedInput(0, output->getScriptName());
    viewer()->setLockedInput(9, wave->getScriptName());
    const std::string viewerName = viewerNode->getFullyQualifiedName();
    const std::string outputScript = output->getScriptName();
    const std::string waveScript = wave->getScriptName();
    const std::string saved = label();
    container.reset();
    output.reset();
    wave.reset();
    viewerNode.reset();

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("curve-viewer-locks.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    viewerNode = project->getNodeByFullySpecifiedName(viewerName);
    ASSERT_TRUE(viewer() != nullptr);
    EXPECT_EQ(outputScript, viewer()->getLockedInput(0));
    EXPECT_EQ(waveScript, viewer()->getLockedInput(9));
    EXPECT_EQ(std::string(), viewer()->getLockedInput(1));
    EXPECT_EQ(saved, label());
    EXPECT_TRUE(viewerNode->hasUserColor());
}
