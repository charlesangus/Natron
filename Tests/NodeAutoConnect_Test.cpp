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

#include <fstream>
#include <optional>

#include <gtest/gtest.h>

#include <QtCore/QString>
#include <QtCore/QTemporaryDir>

#include "BaseTest.h"
#include "DataKindTestEffect.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_USING

namespace {
class NodeAutoConnectTest
    : public BaseTest {
};
}

TEST_F(NodeAutoConnectTest, UntypedBlurPicksSource)
{
    const NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    ASSERT_TRUE(blur != nullptr);
    EXPECT_EQ(0, blur->getPreferredInputForConnection());
    EXPECT_EQ(0, blur->getPreferredInputForConnection(std::optional<DataKindEnum>(eDataKindImage)));
    EXPECT_EQ(0, blur->getPreferredInputForConnection(std::optional<DataKindEnum>()));
}

TEST_F(NodeAutoConnectTest, UntypedAndImageMergeAgree)
{
    const NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
    ASSERT_TRUE(merge != nullptr);
    const int untyped = merge->getPreferredInputForConnection();
    EXPECT_EQ(appPTR->getCurrentSettings()->useInputAForMergeAutoConnect() ? kNativeMergeInputA : kNativeMergeInputB, untyped);
    EXPECT_EQ(untyped, merge->getPreferredInputForConnection(std::optional<DataKindEnum>(eDataKindImage)));
    EXPECT_EQ(untyped, merge->getPreferredInputForConnection(std::optional<DataKindEnum>(eDataKindPolymorphic)));
    EXPECT_EQ(untyped, merge->getPreferredInputForConnection(std::optional<DataKindEnum>()));
}

TEST_F(NodeAutoConnectTest, MergeNeverReusesATakenInputWithAKind)
{
    const NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
    const NodePtr first = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    ASSERT_TRUE(merge != nullptr);
    ASSERT_TRUE(first != nullptr);
    const std::optional<DataKindEnum> image(eDataKindImage);
    const int taken = merge->getPreferredInputForConnection(image);
    ASSERT_NE(-1, taken);
    ASSERT_TRUE(merge->connectInput(first, taken));
    const int next = merge->getPreferredInputForConnection(image);
    EXPECT_NE(taken, next);
}

TEST_F(NodeAutoConnectTest, USDProject3DFollowsTheKind)
{
    const NodePtr project = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    ASSERT_TRUE(project != nullptr);
    EXPECT_EQ(kUSDProject3DInputImage, project->getPreferredInputForConnection());
    EXPECT_EQ(kUSDProject3DInputImage, project->getPreferredInputForConnection(std::optional<DataKindEnum>(eDataKindImage)));
    EXPECT_EQ(kUSDProject3DInputCamera, project->getPreferredInputForConnection(std::optional<DataKindEnum>(eDataKindScene)));
    EXPECT_EQ(kUSDProject3DInputImage, project->getPreferredInputForConnection(std::optional<DataKindEnum>(eDataKindPolymorphic)));
}

TEST_F(NodeAutoConnectTest, USDProject3DSkipsAnExcludedCamera)
{
    const NodePtr project = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    ASSERT_TRUE(project != nullptr);
    const std::optional<DataKindEnum> scene(eDataKindScene);
    EXPECT_EQ(kUSDProject3DInputImage, project->getPreferredInputForConnection(scene, std::vector<int>(1, kUSDProject3DInputCamera)));
    EXPECT_EQ(-1, project->getPreferredInputForConnection(scene, std::vector<int> { kUSDProject3DInputImage, kUSDProject3DInputCamera }));
}

TEST_F(NodeAutoConnectTest, ADirectMatchBeatsAnAdapterMatch)
{
    const NodePtr choice = createNode(QString::fromUtf8(kTestPluginIDDataKindAdapterChoice));
    ASSERT_TRUE(choice != nullptr);
    EXPECT_EQ(0, choice->getPreferredInputForConnection());
    EXPECT_EQ(0, choice->getPreferredInputForConnection(std::optional<DataKindEnum>(eDataKindImage)));
    EXPECT_EQ(2, choice->getPreferredInputForConnection(std::optional<DataKindEnum>(eDataKindDeep)));
}

TEST_F(NodeAutoConnectTest, AnAdapterMatchBeatsTheKindBlindChoice)
{
    const NodePtr choice = createNode(QString::fromUtf8(kTestPluginIDDataKindAdapterChoice));
    ASSERT_TRUE(choice != nullptr);
    EXPECT_EQ(1, choice->getPreferredInputForConnection(std::optional<DataKindEnum>(eDataKindDeep), std::vector<int>(1, 2)));
}

TEST_F(NodeAutoConnectTest, ADotCarryingASceneFeedsTheCamera)
{
    const NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    const NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(camera != nullptr);
    ASSERT_TRUE(dot != nullptr);
    ASSERT_TRUE(dot->connectInput(camera, 0));
    ASSERT_TRUE(dot->getOutputDataKindIfKnown() == std::optional<DataKindEnum>(eDataKindScene));

    const NodePtr project = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    ASSERT_TRUE(project != nullptr);
    ASSERT_TRUE(getApp()->getProject()->autoConnectNodes(dot, project));
    EXPECT_EQ(dot, project->getInput(kUSDProject3DInputCamera));
    EXPECT_TRUE(project->getInput(kUSDProject3DInputImage) == nullptr);
}

TEST_F(NodeAutoConnectTest, AnUnfedDotMatchesEveryInput)
{
    const NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(dot != nullptr);
    ASSERT_TRUE(dot->getOutputDataKindIfKnown() == std::optional<DataKindEnum>(eDataKindPolymorphic));
}

namespace {
NodePtr
createWrite(const AppInstancePtr& app,
            const std::string& file,
            bool readBack)
{
    CreateNodeArgs args(PLUGINID_NATRON_WRITE, app->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    const NodePtr write = app->createNode(args);
    if (write) {
        write->setOutputFilesForWriter(file);
        KnobBool* readBackKnob = dynamic_cast<KnobBool*>(write->getKnobByName(kNatronWriteParamReadBack).get());
        if (readBackKnob) {
            readBackKnob->setValue(readBack);
        }
    }

    return write;
}
} // namespace

TEST_F(NodeAutoConnectTest, AWriteWithoutReadBackIsATerminalOutput)
{
    const NodePtr write = createWrite(getApp(), "autoconnect.exr", false);
    ASSERT_TRUE(write != nullptr);
    EXPECT_TRUE(write->isTerminalOutputNode());
}

TEST_F(NodeAutoConnectTest, AReadBackWriteIsNotATerminalOutput)
{
    const NodePtr write = createWrite(getApp(), "autoconnect.exr", true);
    ASSERT_TRUE(write != nullptr);
    EXPECT_FALSE(write->isTerminalOutputNode());
}

TEST_F(NodeAutoConnectTest, ReadBackIsOnlyOfferedForAnExrFile)
{
    const NodePtr write = createWrite(getApp(), "autoconnect.png", true);
    ASSERT_TRUE(write != nullptr);
    EXPECT_TRUE(write->isTerminalOutputNode());
}

TEST_F(NodeAutoConnectTest, ANodeCreatedWithAReadBackWriteSelectedIsFedByIt)
{
    const NodePtr write = createWrite(getApp(), "autoconnect.exr", true);
    const NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    ASSERT_TRUE(write != nullptr);
    ASSERT_TRUE(blur != nullptr);
    ASSERT_TRUE(getApp()->getProject()->autoConnectNodes(write, blur));
    EXPECT_EQ(write, blur->getInput(0));
}

TEST_F(NodeAutoConnectTest, TheReadBackStatusFollowsTheFile)
{
    const NodePtr write = createWrite(getApp(), "autoconnect-missing-file.exr", false);
    ASSERT_TRUE(write != nullptr);
    NativeWrite* effect = dynamic_cast<NativeWrite*>(write->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    std::string path;
    EXPECT_EQ(NativeWrite::eReadBackStatusOff, effect->readBackStatus(1., ViewIdx(0), &path));
    EXPECT_TRUE(effect->readBackStatusText().empty());

    KnobBool* readBackKnob = dynamic_cast<KnobBool*>(write->getKnobByName(kNatronWriteParamReadBack).get());
    ASSERT_TRUE(readBackKnob != nullptr);
    readBackKnob->setValue(true);
    EXPECT_EQ(NativeWrite::eReadBackStatusFileMissing, effect->readBackStatus(1., ViewIdx(0), &path));
    EXPECT_NE(std::string::npos, effect->readBackStatusText().find("Needs render"));
}

TEST_F(NodeAutoConnectTest, ReloadMovesTheNodeHashButNotTheOutputHashForAChangedFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string file = (tmp.path() + QLatin1String("/autoconnect-reload.exr")).toStdString();
    {
        std::ofstream out(file, std::ios::binary);
        out << "x";
    }
    const NodePtr write = createWrite(getApp(), file, true);
    ASSERT_TRUE(write != nullptr);
    NativeWrite* effect = dynamic_cast<NativeWrite*>(write->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    KnobButton* reload = dynamic_cast<KnobButton*>(write->getKnobByName(kNatronWriteParamReload).get());
    ASSERT_TRUE(reload != nullptr);

    const U64 nodeHashBefore = write->getHashValue();
    const U64 outputHashBefore = effect->getOutputContentHash();
    std::string path;
    const NativeWrite::ReadBackStatusEnum statusBefore = effect->readBackStatus(1., ViewIdx(0), &path);

    reload->trigger();
    EXPECT_EQ(nodeHashBefore, write->getHashValue());

    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << "changed";
    }
    EXPECT_EQ(nodeHashBefore, write->getHashValue());

    reload->trigger();

    EXPECT_NE(nodeHashBefore, write->getHashValue());
    EXPECT_EQ(outputHashBefore, effect->getOutputContentHash());
    EXPECT_EQ(statusBefore, effect->readBackStatus(1., ViewIdx(0), &path));
}
