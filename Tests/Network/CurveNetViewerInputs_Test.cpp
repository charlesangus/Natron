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

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOutput.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetViewer.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

class CurveNetViewerInputsTest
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
        ASSERT_TRUE(viewerOf(viewerNode) != nullptr);
        viewerNode->disconnectInput(0);
    }

    virtual void TearDown() OVERRIDE
    {
        subscriptions.clear();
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

    static CurveNetViewer* viewerOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetViewer*>(node->getEffectInstance().get()) : nullptr;
    }

    CurveNetViewer* viewer() const
    {
        return viewerOf(viewerNode);
    }

    // The output input inputNb of the viewer names.
    std::string namedOutput(int inputNb) const
    {
        return viewer()->getOutputForInput(viewerNode->getInputLabel(inputNb));
    }

    // Runs the event loop until done() holds. The limit only ends a test that would hang.
    static bool pumpUntil(const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
            }
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }

        return true;
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    CurveNetCookScheduler& scheduler()
    {
        return *getApp()->getCurveNetCookScheduler();
    }

    NodePtr container;
    NodePtr output;
    NodePtr wave;
    NodePtr viewerNode;
    std::vector<std::unique_ptr<CurveNetCookScheduler::Subscription>> subscriptions;
};

TEST_F(CurveNetViewerInputsTest, EveryViewerInputReadsAWholeNode)
{
    for (int number = 1; number <= CurveNetViewer::kInputCount; ++number) {
        const int slot = viewer()->revealInput(number);
        ASSERT_TRUE(slot >= 0) << number;
        EXPECT_TRUE(viewer()->isWholeNodeInput(viewerNode->getInputLabel(slot))) << number;
    }
    EXPECT_FALSE(networkPortsOf(output)->isWholeNodeInput("in"));
}

TEST_F(CurveNetViewerInputsTest, OutputConnectsToInputOne)
{
    ASSERT_TRUE(networkPortsOf(output)->getOutputPorts().empty());
    std::string reason;
    EXPECT_TRUE(viewer()->canConnectPort(0, output, std::string(), &reason)) << reason;
    EXPECT_TRUE(viewerNode->canConnectInput(output, 0) == Node::eCanConnectInput_ok);
    ASSERT_TRUE(viewerNode->connectInput(output, 0));
    EXPECT_TRUE(viewerNode->getInput(0) == output);
    EXPECT_EQ(std::string(), namedOutput(0));
    EXPECT_TRUE(networkOf()->getEditorNode() == output);
}

TEST_F(CurveNetViewerInputsTest, AnOutputNameIsRefused)
{
    const std::vector<OutputPortDescriptor>& outputs = networkPortsOf(wave)->getOutputPorts();
    ASSERT_FALSE(outputs.empty());
    EXPECT_FALSE(viewer()->canConnectPort(0, wave, outputs.front().name));
    EXPECT_TRUE(viewer()->canConnectPort(0, wave, std::string()));
    ASSERT_TRUE(viewer()->connectPort(0, wave, std::string()));
    EXPECT_TRUE(viewerNode->getInput(0) == wave);
    EXPECT_EQ(std::string(), namedOutput(0));
}

TEST_F(CurveNetViewerInputsTest, DisconnectAndReconnectRestoreTheConnection)
{
    ASSERT_TRUE(viewerNode->connectInput(output, 0));
    ASSERT_TRUE(viewerNode->replaceInput(wave, 0));
    EXPECT_TRUE(viewerNode->getInput(0) == wave);
    EXPECT_EQ(std::string(), namedOutput(0));

    viewerNode->disconnectInput(0);
    EXPECT_TRUE(viewerNode->getInput(0) == nullptr);
    ASSERT_TRUE(viewerNode->connectInput(output, 0));
    EXPECT_TRUE(viewerNode->getInput(0) == output);
    EXPECT_EQ(std::string(), namedOutput(0));
}

TEST_F(CurveNetViewerInputsTest, NoCycleThroughTheViewer)
{
    EXPECT_FALSE(viewer()->canConnectPort(0, viewerNode, std::string()));
    EXPECT_FALSE(viewerNode->connectInput(viewerNode, 0));
    EXPECT_TRUE(viewerNode->getInput(0) == nullptr);

    ASSERT_TRUE(viewerNode->connectInput(output, 0));
    EXPECT_FALSE(networkPortsOf(output)->canConnectPort(0, viewerNode, std::string()));
}

TEST_F(CurveNetViewerInputsTest, ViewingOutputLeavesItsCookAlone)
{
    const std::vector<OutputPortDescriptor>& outputs = networkPortsOf(wave)->getOutputPorts();
    ASSERT_FALSE(outputs.empty());
    ASSERT_TRUE(networkPortsOf(output)->connectPort(0, wave, outputs.front().name));
    subscriptions.push_back(scheduler().subscribe(output, nullptr));
    ASSERT_TRUE(pumpUntil([&]() {
        const CurveNetCookScheduler::Published published = scheduler().published(output);

        return !published.cooking && published.set;
    }));
    const CurveNetSampleSetConstPtr before = scheduler().published(output).set;

    ASSERT_TRUE(viewerNode->connectInput(output, 0));
    pumpPosted();
    const CurveNetCookScheduler::Published after = scheduler().published(output);
    EXPECT_FALSE(after.cooking);
    EXPECT_TRUE(after.set == before);
    EXPECT_TRUE(output->getInput(0) == wave);
}

TEST_F(CurveNetViewerInputsTest, TheConnectionSurvivesSaveAndLoad)
{
    ASSERT_TRUE(viewerNode->connectInput(output, 0));
    const int second = viewer()->revealInput(2);
    ASSERT_TRUE(second >= 0);
    ASSERT_TRUE(viewerNode->connectInput(wave, second));
    const std::string viewerName = viewerNode->getFullyQualifiedName();
    const std::string outputName = output->getFullyQualifiedName();
    const std::string waveName = wave->getFullyQualifiedName();
    subscriptions.clear();
    container.reset();
    output.reset();
    wave.reset();
    viewerNode.reset();

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("curve-viewer-inputs.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    const NodePtr loadedViewer = project->getNodeByFullySpecifiedName(viewerName);
    const NodePtr loadedOutput = project->getNodeByFullySpecifiedName(outputName);
    const NodePtr loadedWave = project->getNodeByFullySpecifiedName(waveName);
    ASSERT_TRUE(loadedViewer && loadedOutput && loadedWave);
    CurveNetViewer* const loaded = viewerOf(loadedViewer);
    ASSERT_TRUE(loaded != nullptr);
    EXPECT_TRUE(loadedViewer->getInput(0) == loadedOutput);
    EXPECT_TRUE(loadedViewer->getInput(second) == loadedWave);
    EXPECT_EQ(std::string(), loaded->getOutputForInput(loadedViewer->getInputLabel(0)));
    EXPECT_EQ(std::string(), loaded->getOutputForInput(loadedViewer->getInputLabel(second)));
}

TEST_F(CurveNetViewerInputsTest, HideInputsDefaultsOn)
{
    const KnobBoolPtr hideInputs = std::dynamic_pointer_cast<KnobBool>(viewerNode->getKnobByName("hideInputs"));
    ASSERT_TRUE(hideInputs != nullptr);
    EXPECT_TRUE(hideInputs->getValue());
    EXPECT_TRUE(hideInputs->getDefaultValue(0));
    EXPECT_FALSE(hideInputs->hasModificationsForSerialization());

    const KnobBoolPtr waveHides = std::dynamic_pointer_cast<KnobBool>(wave->getKnobByName("hideInputs"));
    ASSERT_TRUE(waveHides != nullptr);
    EXPECT_FALSE(waveHides->getValue());
}
