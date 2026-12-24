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

#include <optional>

#include <gtest/gtest.h>

#include <QtCore/QString>

#include "BaseTest.h"
#include "DataKindTestEffect.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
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
