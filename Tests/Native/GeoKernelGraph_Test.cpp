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

#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Network/Kernel/KernelContext.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

std::vector<float>
positions(const GeoDetail& detail)
{
    const GeoAttribute& p = detail.position();
    std::vector<float> out(p.size() * 3);
    p.copyDense<float>(0, p.size(), std::span<float>(out));

    return out;
}

KnobChoicePtr
choiceKnob(const NodePtr& node,
           const char* name)
{
    return std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
}

} // namespace

class GeoKernelGraphTest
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

    NodePtr createGraph()
    {
        return createShaderNode(getApp(), PLUGINID_NATRON_GEOKERNELGRAPH, getApp()->getProject());
    }

    static NodeGroup* groupOf(const NodePtr& node)
    {
        return node ? dynamic_cast<NodeGroup*>(node->getEffectInstance().get()) : nullptr;
    }

    static void expectShell(const NodePtr& graph)
    {
        NodeGroup* group = groupOf(graph);
        ASSERT_TRUE(group != nullptr);
        EXPECT_EQ(2, group->getNInputs());
        EXPECT_EQ("Source", group->getInputLabel(0));
        EXPECT_EQ("Second", group->getInputLabel(1));
        EXPECT_EQ(eDataKindGeometry, group->getOutputDataKind());
        EXPECT_EQ(eDataKindGeometry, group->getInputDataKind(0));
        EXPECT_EQ(eDataKindGeometry, group->getInputDataKind(1));
    }
};

TEST_F(GeoKernelGraphTest, Shell)
{
    NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    expectShell(graph);

    NodePtr wrangle = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOWRANGLE));
    ASSERT_TRUE(wrangle != NULL);
    KnobChoicePtr runOver = choiceKnob(graph, kGeoKernelGraphParamRunOver);
    KnobChoicePtr reference = choiceKnob(wrangle, kGeoWrangleParamRunOver);
    ASSERT_TRUE(runOver != NULL);
    ASSERT_TRUE(reference != NULL);
    EXPECT_EQ("Run Over", runOver->getLabel());
    const std::vector<ChoiceOption> entries = runOver->getEntries_mt_safe();
    const std::vector<ChoiceOption> wrangleEntries = reference->getEntries_mt_safe();
    ASSERT_EQ(wrangleEntries.size(), entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        EXPECT_EQ(wrangleEntries[i].id, entries[i].id);
        EXPECT_EQ(wrangleEntries[i].label, entries[i].label);
        EXPECT_EQ(wrangleEntries[i].tooltip, entries[i].tooltip);
    }
    EXPECT_EQ(reference->getValue(), runOver->getValue());

    KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(graph->getKnobByName(kGeoKernelGraphParamGroup));
    ASSERT_TRUE(group != NULL);
    EXPECT_EQ("Group", group->getLabel());

    NodePtr cube = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
    ASSERT_TRUE(cube != NULL);
    KnobChoicePtr type = choiceKnob(cube, kGeoPrimitiveParamType);
    ASSERT_TRUE(type != NULL);
    type->setValue((int)eGeoShapeCube);
    connectNodes(cube, graph, 0, true);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    GeoDetailConstPtr passed;
    GeoDetailConstPtr expected;
    std::string error;
    {
        ParallelRenderArgsSetter frameRenderArgs(1., ViewIdx(0), true, false, abortInfo, graph, 0,
                                                 getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  graph->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), &passed, &error))
            << error;
    }
    {
        ParallelRenderArgsSetter frameRenderArgs(1., ViewIdx(0), true, false, abortInfo, cube, 0,
                                                 getApp()->getTimeLine().get(), NodePtr(), false, false, RenderStatsPtr());
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  cube->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), &expected, &error))
            << error;
    }
    ASSERT_TRUE(passed != NULL);
    ASSERT_TRUE(expected != NULL);
    EXPECT_EQ(positions(*expected), positions(*passed));

    wrangle->destroyNode(false, false);
}

TEST_F(GeoKernelGraphTest, ShellSurvivesSaveLoad)
{
    NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    const std::string name = graph->getScriptName();
    NodeGroup* group = groupOf(graph);
    ASSERT_TRUE(group != nullptr);
    const std::size_t innerCount = group->getNodes().size();
    EXPECT_EQ(2u, innerCount);
    choiceKnob(graph, kGeoKernelGraphParamRunOver)->setValue(3);

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("geokernelgraph.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    expectShell(loaded);
    EXPECT_EQ(innerCount, groupOf(loaded)->getNodes().size());
    EXPECT_NE(nullptr, groupOf(loaded)->getGroupInputNode(0).get());
    EXPECT_EQ(3, choiceKnob(loaded, kGeoKernelGraphParamRunOver)->getValue());
}

TEST_F(GeoKernelGraphTest, ContextReachableFromInnerNodes)
{
    NodePtr graph = createGraph();
    ASSERT_TRUE(graph != NULL);
    NodeGroup* group = groupOf(graph);
    ASSERT_TRUE(group != nullptr);
    const NodePtr inner = group->getGroupInputNode(0);
    ASSERT_TRUE(bool(inner));

    const KernelContext* context = findKernelContext(*inner);
    ASSERT_TRUE(context != nullptr);
    EXPECT_EQ(&GeoKernelContext::instance(), context);
    EXPECT_EQ(nullptr, findKernelContext(*graph));

    const std::unique_ptr<KernelBinding> binding = context->createBinding(eGeoAttribClassPoint);
    ASSERT_TRUE(binding != nullptr);
    for (const KernelContextBuiltin& builtin : context->getBuiltins()) {
        EXPECT_TRUE(binding->builtinVariable(builtin.name).has_value()) << builtin.name;
    }
    std::vector<std::string> attributes;
    for (const KernelContextAttribute& attribute : context->getStandardAttributes()) {
        attributes.push_back(attribute.name);
    }
    EXPECT_EQ((std::vector<std::string> { "P", "N", "Cd", "v", "force", "id" }), attributes);
    EXPECT_EQ(2, context->getInputCount());
}
