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

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "NativeParity.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GraphOpApply.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"

#include "Serialization/KnobSerialization.h"
#include "Serialization/Merge/MergeHandler.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/GraphOp.h"
#include "Serialization/Ops/SnapshotDiff.h"
#include "Serialization/ProjectSerialization.h"
#include "Serialization/Yaml/BlobSink.h"
#include "Serialization/Yaml/ProjectYaml.h"

NATRON_NAMESPACE_USING
using namespace Serialization;

class NodeLabelTest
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

    ProjectPtr project() const
    {
        return getApp()->getProject();
    }

    NodePtr create(const char* pluginID)
    {
        CreateNodeArgs args(pluginID, project());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return getApp()->createNode(args);
    }

    ProjectSerialization snapshot() const
    {
        ProjectSerialization serialization;
        project()->toSerialization(&serialization);

        return serialization;
    }

    static void expectAllApplied(const std::vector<OpResult>& results)
    {
        for (std::size_t i = 0; i < results.size(); ++i) {
            EXPECT_TRUE(results[i].applied()) << "operation " << i << ": " << results[i].message;
        }
    }

    static KnobDoublePtr center(const NodePtr& transform)
    {
        return std::dynamic_pointer_cast<KnobDouble>(transform->getKnobByName(kTransformNodeParamCenter));
    }

    // A Constant whose extent is centred away from the project format's centre, so that
    // re-centring a Transform below it moves the centre off its default.
    NodePtr offCentreConstant()
    {
        NodePtr constant = create(PLUGINID_NATRON_CONSTANT);
        if (constant) {
            EXPECT_TRUE(setKnobValue(constant, kNativeGeneratorParamExtent, kNativeGeneratorExtentSize));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamBottomLeft, { 100., 50. }));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamSize, { 200., 100. }));
        }

        return constant;
    }

    static NodeSerializationPtr findSaved(const ProjectSerialization& project,
                                          const std::string& scriptName)
    {
        for (const NodeSerializationPtr& node : project.nodes.nodes) {
            if (node && (node->scriptName == scriptName)) {
                return node;
            }
        }

        return NodeSerializationPtr();
    }
};

TEST_F(NodeLabelTest, ConnectingThroughGraphOpsKeepsTheTransformCenter)
{
    NodePtr constant = offCentreConstant();
    NodePtr grade = create(PLUGINID_NATRON_GRADE);
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM);
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(grade, nullptr);
    ASSERT_NE(transform, nullptr);
    ASSERT_NE(center(transform), nullptr);
    expectAllApplied(applyGraphOps(project(), { SetInputOp { grade->getNodeId(), grade->getInputLabel(0), constant->getNodeId() } }));

    const double x = center(transform)->getValue(0);
    const double y = center(transform)->getValue(1);
    expectAllApplied(applyGraphOps(project(), { SetInputOp { transform->getNodeId(), transform->getInputLabel(0), grade->getNodeId() } }));
    ASSERT_EQ(transform->getRealInput(0), grade);
    EXPECT_DOUBLE_EQ(x, center(transform)->getValue(0));
    EXPECT_DOUBLE_EQ(y, center(transform)->getValue(1));

    KnobSerialization saved;
    center(transform)->toSerialization(&saved);
    ASSERT_EQ(saved.dimensions.size(), 2u);
    EXPECT_TRUE(isDefaultDimension(saved.dimensions[0])) << "a normalized default is saved as the value it gives";
    EXPECT_TRUE(isDefaultDimension(saved.dimensions[1]));

    transform->disconnectInput(0);
    ASSERT_TRUE(NodeCollection::connectNodes(0, grade, transform, false));
    EXPECT_NE(x, center(transform)->getValue(0)) << "a connection the user makes still re-centres";
}

TEST_F(NodeLabelTest, ImportingATransformGradeConstantChainKeepsTheCenter)
{
    NodePtr constant = offCentreConstant();
    NodePtr grade = create(PLUGINID_NATRON_GRADE);
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM);
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(grade, nullptr);
    ASSERT_NE(transform, nullptr);
    expectAllApplied(applyGraphOps(project(), {
                                                  SetInputOp { grade->getNodeId(), grade->getInputLabel(0), constant->getNodeId() },
                                                  SetInputOp { transform->getNodeId(), transform->getInputLabel(0), grade->getNodeId() },
                                              }));
    const std::string transformId = transform->getNodeId();
    const double x = center(transform)->getValue(0);
    const double y = center(transform)->getValue(1);
    const ProjectSerialization chain = snapshot();

    project()->reset(false, true);
    const ProjectSerialization empty = snapshot();
    expectAllApplied(applyGraphOps(project(), diffSnapshots(empty, chain)));

    NodePtr imported = project()->findNodeById(transformId);
    ASSERT_NE(imported, nullptr);
    ASSERT_NE(imported->getRealInput(0), nullptr);
    EXPECT_DOUBLE_EQ(x, center(imported)->getValue(0));
    EXPECT_DOUBLE_EQ(y, center(imported)->getValue(1));
}

TEST_F(NodeLabelTest, TheLabelIsTheScriptNameAfterARename)
{
    NodePtr dot = create(PLUGINID_NATRON_DOT);
    ASSERT_NE(dot, nullptr);
    EXPECT_EQ(dot->getLabel(), dot->getScriptName());

    dot->setScriptName("Renamed");
    EXPECT_EQ(dot->getScriptName(), "Renamed");
    EXPECT_EQ(dot->getLabel(), dot->getScriptName());
    EXPECT_EQ(dot->getLabel_mt_safe(), dot->getScriptName_mt_safe());

    expectAllApplied(applyGraphOps(project(), { RenameOp { dot->getNodeId(), "Feed" } }));
    EXPECT_EQ(dot->getScriptName(), "Feed");
    EXPECT_EQ(dot->getLabel(), "Feed");
}

TEST_F(NodeLabelTest, ARenamedNodeSavesNoLabel)
{
    NodePtr dot = create(PLUGINID_NATRON_DOT);
    ASSERT_NE(dot, nullptr);
    dot->setScriptName("Renamed");

    const ProjectSerialization saved = snapshot();
    NodeSerializationPtr node = findSaved(saved, "Renamed");
    ASSERT_NE(node, nullptr);

    MemoryBlobStore blobs;
    const std::string text = encodeProjectYaml(saved, blobs);
    EXPECT_EQ(text.find("label:"), std::string::npos) << text;

    const ProjectSerialization loaded = decodeProjectYaml(text, blobs);
    NodeSerializationPtr reloaded = findSaved(loaded, "Renamed");
    ASSERT_NE(reloaded, nullptr);
    EXPECT_EQ(reloaded->scriptName, "Renamed");
}
