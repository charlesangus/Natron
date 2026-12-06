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
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/Scene/USDProject3D.h"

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
    EXPECT_NE(-1, untyped);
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
