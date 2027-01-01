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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Scene/ShaderNodeTestUtils.h"
#include "Serialization/ProjectBundleTestHelpers.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kPrincipledBsdf = "cycles_principled_bsdf";

class USDMaterialBuilderStarterTest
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

    NodePtr createBuilder()
    {
        return createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
    }

    static std::vector<std::string> pluginIds(const NodePtr& builder)
    {
        std::vector<std::string> ids;
        const NodeCollectionPtr graph = builderGraph(builder);

        if (graph) {
            for (const NodePtr& node : graph->getNodes()) {
                ids.push_back(node->getPluginID());
            }
        }
        std::sort(ids.begin(), ids.end());

        return ids;
    }

    static std::vector<std::string> sorted(std::vector<std::string> ids)
    {
        std::sort(ids.begin(), ids.end());

        return ids;
    }
};

} // namespace

TEST_F(USDMaterialBuilderStarterTest, ANewBuilderHoldsOnlyItsOutputNodeAndViewer)
{
    NodePtr builder = createBuilder();
    ASSERT_TRUE(bool(builder));

    EXPECT_EQ(sorted({ PLUGINID_NATRON_SHADEROUTPUT, PLUGINID_NATRON_VIEWER }), pluginIds(builder));
    const NodePtr output = builderOutput(builder);
    ASSERT_TRUE(bool(output));
    for (const std::string& port : shaderEffect(output)->getPorts()) {
        EXPECT_FALSE(bool(portInput(output, port))) << port;
    }
    EXPECT_EQ(0, builder->getNInputs());
}

TEST_F(USDMaterialBuilderStarterTest, ABuilderAskedForNoInitialNodesStartsEmpty)
{
    CreateNodeArgs args(PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
    NodePtr builder = getApp()->createNode(args);
    ASSERT_TRUE(bool(builder));

    EXPECT_TRUE(pluginIds(builder).empty());
}

TEST_F(USDMaterialBuilderStarterTest, ALoadedBuilderHoldsWhatWasSavedAndNoSecondOutput)
{
    NodePtr builder = createBuilder();
    ASSERT_TRUE(bool(builder));
    NodePtr output = builderOutput(builder);
    NodePtr bsdf = createShaderNode(getApp(), kPrincipledBsdf, builderGraph(builder));
    ASSERT_TRUE(output && bsdf);
    ASSERT_TRUE(connectShaderPort(bsdf, output, "cycles_surface"));
    const std::string builderName = builder->getFullyQualifiedName();
    const std::string bsdfName = bsdf->getFullyQualifiedName();

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("starter.ntpz"), &yaml));
    bsdf.reset();
    output.reset();
    builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("starter.ntpz")));
    NodePtr loaded = project->getNodeByFullySpecifiedName(builderName);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(sorted({ PLUGINID_NATRON_SHADEROUTPUT, PLUGINID_NATRON_VIEWER, kPrincipledBsdf }), pluginIds(loaded));
    const NodePtr loadedOutput = builderOutput(loaded);
    ASSERT_TRUE(bool(loadedOutput));
    EXPECT_EQ(project->getNodeByFullySpecifiedName(bsdfName), portInput(loadedOutput, "cycles_surface"));
}

TEST_F(USDMaterialBuilderStarterTest, ALoadedBuilderSavedWithoutItsOutputGetsNoneBack)
{
    NodePtr builder = createBuilder();
    ASSERT_TRUE(bool(builder));
    NodePtr output = builderOutput(builder);
    NodePtr bsdf = createShaderNode(getApp(), kPrincipledBsdf, builderGraph(builder));
    ASSERT_TRUE(output && bsdf);
    output->destroyNode(true, false);
    output.reset();
    ASSERT_EQ(sorted({ PLUGINID_NATRON_VIEWER, kPrincipledBsdf }), pluginIds(builder));
    const std::string builderName = builder->getFullyQualifiedName();

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("starter.ntpz"), &yaml));
    bsdf.reset();
    builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("starter.ntpz")));
    NodePtr loaded = project->getNodeByFullySpecifiedName(builderName);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(sorted({ PLUGINID_NATRON_VIEWER, kPrincipledBsdf }), pluginIds(loaded));
    EXPECT_FALSE(bool(builderOutput(loaded)));
}
