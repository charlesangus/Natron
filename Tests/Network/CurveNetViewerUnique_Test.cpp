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
#include <memory>
#include <string>
#include <vector>

#include <QString>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetViewer.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"

#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_USING

class CurveNetViewerUniqueTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        container = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject());
        ASSERT_TRUE(networkOf(container) != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        container.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const Serialization::NodeSerializationPtr& serialization = Serialization::NodeSerializationPtr())
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
        if (serialization) {
            args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, serialization);
        }

        return getApp()->createNode(args);
    }

    static CurveNetwork* networkOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetwork*>(node->getEffectInstance().get()) : nullptr;
    }

    static NodeCollectionPtr inside(const NodePtr& node)
    {
        return node ? std::dynamic_pointer_cast<NodeCollection>(node->getEffectInstance()) : NodeCollectionPtr();
    }

    static int viewerCount(const NodePtr& node)
    {
        int count = 0;
        for (const NodePtr& child : inside(node)->getNodes()) {
            if (child->isActivated() && (child->getPluginID() == PLUGINID_CURVE_VIEWER)) {
                ++count;
            }
        }

        return count;
    }

    // Exactly one viewer, input 1 reading the Output.
    static ::testing::AssertionResult holdsItsViewer(const NodePtr& node)
    {
        CurveNetwork* const network = networkOf(node);
        if (!network) {
            return ::testing::AssertionFailure() << "not a curve network";
        }
        const int count = viewerCount(node);
        if (count != 1) {
            return ::testing::AssertionFailure() << count << " viewers";
        }
        const NodePtr viewer = network->getCurveViewerNode();
        const NodePtr output = network->getResultNode();
        if (!viewer || !output) {
            return ::testing::AssertionFailure() << "no viewer or no Output";
        }
        if (viewer->getInput(0) != output) {
            return ::testing::AssertionFailure() << "input 1 does not read the Output";
        }

        return ::testing::AssertionSuccess();
    }

    static CurveNetViewer* viewerEffectOf(const NodePtr& node)
    {
        CurveNetwork* const network = networkOf(node);
        const NodePtr viewer = network ? network->getCurveViewerNode() : NodePtr();

        return viewer ? dynamic_cast<CurveNetViewer*>(viewer->getEffectInstance().get()) : nullptr;
    }

    // Pipes the viewer's input 2 from a new Wave, shows it and locks it there; the Wave's name.
    std::string giveTheViewerAState(const NodePtr& node)
    {
        CurveNetViewer* const effect = viewerEffectOf(node);
        const NodePtr wave = create(PLUGINID_CURVE_WAVE, inside(node));
        EXPECT_TRUE(effect != nullptr);
        EXPECT_TRUE(wave != nullptr);
        if (!effect || !wave) {
            return std::string();
        }
        const NodePtr viewer = networkOf(node)->getCurveViewerNode();
        const int index = effect->revealInput(2);
        EXPECT_LE(0, index);
        EXPECT_TRUE(viewer->connectInput(wave, index));
        effect->setShownInput(2);
        effect->setLockedInput(1, wave->getScriptName());
        EXPECT_TRUE(keepsTheViewerState(node, wave->getScriptName()));

        return wave->getScriptName();
    }

    // The state giveTheViewerAState() gave, the Wave being waveName inside node.
    static ::testing::AssertionResult keepsTheViewerState(const NodePtr& node,
                                                          const std::string& waveName)
    {
        CurveNetViewer* const effect = viewerEffectOf(node);
        if (!effect) {
            return ::testing::AssertionFailure() << "no viewer";
        }
        if (effect->getShownInput() != 2) {
            return ::testing::AssertionFailure() << "shows input " << effect->getShownInput();
        }
        const std::vector<std::string> ports = effect->getPorts();
        const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), CurveNetViewer::inputPortName(2));
        if (port == ports.end()) {
            return ::testing::AssertionFailure() << "input 2 is hidden";
        }
        const NodePtr source = networkOf(node)->getCurveViewerNode()->getInput((int)(port - ports.begin()));
        if (!source || (source->getScriptName() != waveName) || (source->getGroup() != inside(node))) {
            return ::testing::AssertionFailure() << "input 2 reads " << (source ? source->getFullyQualifiedName() : std::string("nothing"));
        }
        if (effect->getLockedInput(1) != waveName) {
            return ::testing::AssertionFailure() << "input 2 is locked to '" << effect->getLockedInput(1) << "'";
        }

        return ::testing::AssertionSuccess();
    }

    NodePtr container;
};

TEST_F(CurveNetViewerUniqueTest, ANewNetworkViewsItsOutput)
{
    EXPECT_TRUE(holdsItsViewer(container));
    CurveNetwork* const network = networkOf(container);
    const CurveNetViewer* const viewer = dynamic_cast<const CurveNetViewer*>(network->getCurveViewerNode()->getEffectInstance().get());
    ASSERT_TRUE(viewer != nullptr);
    EXPECT_EQ(1, viewer->getShownInput());
    EXPECT_TRUE(network->getEditorNode() == network->getResultNode());

    network->populateNewGraph();
    EXPECT_TRUE(holdsItsViewer(container));
}

TEST_F(CurveNetViewerUniqueTest, ASecondViewerIsRefused)
{
    CurveNetwork* const network = networkOf(container);
    std::string reason;
    EXPECT_TRUE(network->refusesNewNode(PLUGINID_CURVE_VIEWER, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(bool(create(PLUGINID_CURVE_VIEWER, inside(container))));
    EXPECT_TRUE(holdsItsViewer(container));
}

TEST_F(CurveNetViewerUniqueTest, PastingAViewerIntoANetworkDropsIt)
{
    const NodePtr viewer = networkOf(container)->getCurveViewerNode();
    ASSERT_TRUE(viewer != nullptr);
    Serialization::NodeSerializationPtr copy = std::make_shared<Serialization::NodeSerialization>();
    viewer->toSerialization(copy.get(), false);
    EXPECT_FALSE(bool(create(copy->pluginID, inside(container), copy)));
    EXPECT_TRUE(holdsItsViewer(container));
}

TEST_F(CurveNetViewerUniqueTest, TheViewerCannotBeDeleted)
{
    const NodePtr viewer = networkOf(container)->getCurveViewerNode();
    ASSERT_TRUE(viewer != nullptr);
    const CurveNetViewer* const effect = dynamic_cast<const CurveNetViewer*>(viewer->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    EXPECT_FALSE(effect->isUserDeletable());
}

TEST_F(CurveNetViewerUniqueTest, PythonCreatesTheViewerAndRefusesASecond)
{
    container->destroyNode(false, false);
    container.reset();
    getApp()->getProject()->reset(false, true);

    const std::string appVar = getApp()->getAppIDString();
    const std::string script = "_uniqueNet = " + appVar + ".createNode(\"" PLUGINID_NATRON_CURVENETWORK "\")\n"
                                                          "_uniqueSecond = "
        + appVar + ".createNode(\"" PLUGINID_CURVE_VIEWER "\", -1, _uniqueNet)\n"
                   "del _uniqueNet, _uniqueSecond\n";
    std::string error, output;
    EXPECT_TRUE(Natron::Python::interpretPythonScript(script, &error, &output)) << error;

    NodePtr made;
    for (const NodePtr& node : getApp()->getProject()->getNodes()) {
        if (node->getPluginID() == PLUGINID_NATRON_CURVENETWORK) {
            made = node;
        }
    }
    ASSERT_TRUE(made != nullptr);
    EXPECT_TRUE(holdsItsViewer(made));
}

TEST_F(CurveNetViewerUniqueTest, SaveAndLoadKeepOneViewer)
{
    const std::string waveName = giveTheViewerAState(container);
    ASSERT_FALSE(waveName.empty());
    const std::string name = container->getScriptName();
    container.reset();

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("curve-viewer-unique.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    container = project->getNodeByName(name);
    EXPECT_TRUE(holdsItsViewer(container));
    EXPECT_TRUE(keepsTheViewerState(container, waveName));
}

TEST_F(CurveNetViewerUniqueTest, APastedNetworkKeepsOneViewer)
{
    const std::string waveName = giveTheViewerAState(container);
    ASSERT_FALSE(waveName.empty());
    Serialization::NodeSerializationPtr copy = std::make_shared<Serialization::NodeSerialization>();
    container->toSerialization(copy.get(), false);
    const NodePtr pasted = create(copy->pluginID, getApp()->getProject(), copy);
    ASSERT_TRUE(pasted != nullptr);
    std::map<std::string, bool> moduleUpdatesProcessed;
    EXPECT_TRUE(NodeCollection::restoreFromSerialization(copy->children, inside(pasted), true, &moduleUpdatesProcessed));

    EXPECT_TRUE(holdsItsViewer(pasted));
    EXPECT_TRUE(keepsTheViewerState(pasted, waveName));
    EXPECT_TRUE(networkOf(pasted)->getCurveViewerNode() != networkOf(container)->getCurveViewerNode());
    EXPECT_TRUE(holdsItsViewer(container));
    EXPECT_TRUE(keepsTheViewerState(container, waveName));
}
