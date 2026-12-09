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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Serialization/ProjectBundleTestHelpers.h"

NATRON_NAMESPACE_USING

namespace {

MtlxShaderNode*
mtlxEffect(const NodePtr& node)
{
    return node ? dynamic_cast<MtlxShaderNode*>(node->getEffectInstance().get()) : nullptr;
}

KnobChoicePtr
typeKnobOf(const NodePtr& node)
{
    return node ? std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kMtlxShaderNodeParamType)) : KnobChoicePtr();
}

// The index of type among the variants of node's plug-in, -1 when it has none.
int
variantIndex(const NodePtr& node,
             const std::string& type)
{
    MtlxShaderNode* effect = mtlxEffect(node);
    const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;

    for (std::size_t i = 0; variants && (i < variants->size()); ++i) {
        if ((*variants)[i].type == type) {
            return (int)i;
        }
    }

    return -1;
}

std::string
currentType(const NodePtr& node)
{
    MtlxShaderNode* effect = mtlxEffect(node);
    const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;

    if (!variants || (effect->getVariantIndex() < 0) || (effect->getVariantIndex() >= (int)variants->size())) {
        return std::string();
    }

    return (*variants)[effect->getVariantIndex()].type;
}

std::string
warningOf(const NodePtr& node)
{
    QString message;
    int type = 0;

    if (!node || !node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);

    return (type == (int)eMessageTypeWarning) ? message.toStdString() : std::string();
}

class MtlxShaderNodeTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
    }

    virtual void TearDown() OVERRIDE
    {
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& node)
    {
        return createShaderNode(getApp(), mtlxPluginId(std::string(), node), _graph);
    }

    // A node of MaterialX node name node, set by hand to type.
    NodePtr createTyped(const std::string& node,
                        const std::string& type)
    {
        NodePtr created = create(node);
        KnobChoicePtr typeKnob = typeKnobOf(created);
        const int index = variantIndex(created, type);
        if (!typeKnob || (index < 0)) {
            return NodePtr();
        }
        typeKnob->setValue(index);

        return created;
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
};

} // anon namespace

TEST_F(MtlxShaderNodeTest, ConnectingAColor3OutputTypesANewAdd)
{
    NodePtr constant = createTyped("constant", "color3");
    NodePtr add = create("add");
    ASSERT_TRUE(bool(constant));
    ASSERT_TRUE(bool(add));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ(0, effect->getVariantIndex());
    EXPECT_FALSE(effect->isTypeSet());

    ASSERT_TRUE(connectShaderPort(constant, add, "in1"));

    EXPECT_EQ(std::string("color3"), currentType(add));
    EXPECT_EQ(std::string("ND_add_color3"), effect->getShaderId());
    EXPECT_FALSE(effect->isTypeSet());
    KnobChoicePtr typeKnob = typeKnobOf(add);
    ASSERT_TRUE(typeKnob != nullptr);
    EXPECT_EQ(variantIndex(add, "color3"), typeKnob->getValue());
    EXPECT_TRUE(bool(std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in1"))));
    EXPECT_EQ(NetworkNode::eConnectionOk, checkShaderConnection(constant, add, "in1"));
    EXPECT_EQ(constant, add->getInput(0));
}

TEST_F(MtlxShaderNodeTest, SwitchingAColor3AddToFloatCarriesTheFirstChannel)
{
    NodePtr add = createTyped("add", "color3");
    ASSERT_TRUE(bool(add));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    EXPECT_TRUE(effect->isTypeSet());
    KnobColorPtr colour = std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in1"));
    ASSERT_TRUE(colour != nullptr);
    colour->setValue(0.2, ViewSpec::all(), 0);
    colour->setValue(0.4, ViewSpec::all(), 1);
    colour->setValue(0.6, ViewSpec::all(), 2);

    KnobChoicePtr typeKnob = typeKnobOf(add);
    ASSERT_TRUE(typeKnob != nullptr);
    typeKnob->setValue(variantIndex(add, "float"));

    EXPECT_EQ(std::string("float"), currentType(add));
    KnobDoublePtr scalar = std::dynamic_pointer_cast<KnobDouble>(effect->getAttributeKnob("in1"));
    ASSERT_TRUE(scalar != nullptr);
    EXPECT_EQ(1, scalar->getDimension());
    EXPECT_DOUBLE_EQ(0.2, scalar->getValue());
    EXPECT_EQ(KnobIPtr(scalar), add->getKnobByName("in1"));

    scalar->setValue(0.7, ViewSpec::all(), 0);
    typeKnob->setValue(variantIndex(add, "color3"));
    KnobColorPtr broadcast = std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in1"));
    ASSERT_TRUE(broadcast != nullptr);
    for (int d = 0; d < 3; ++d) {
        EXPECT_DOUBLE_EQ(0.7, broadcast->getValue(d));
    }
}

TEST_F(MtlxShaderNodeTest, AnIncompatibleDownstreamLinkIsCutWithAWarning)
{
    NodePtr upstream = createTyped("add", "color3");
    NodePtr downstream = createTyped("add", "color3");
    ASSERT_TRUE(bool(upstream));
    ASSERT_TRUE(bool(downstream));
    ASSERT_TRUE(connectShaderPort(upstream, downstream, "in1"));
    ASSERT_EQ(upstream, downstream->getInput(0));
    EXPECT_TRUE(warningOf(upstream).empty());

    KnobChoicePtr typeKnob = typeKnobOf(upstream);
    ASSERT_TRUE(typeKnob != nullptr);
    typeKnob->setValue(variantIndex(upstream, "float"));

    EXPECT_EQ(std::string("float"), currentType(upstream));
    EXPECT_FALSE(bool(downstream->getInput(0)));
    const std::string warning = warningOf(upstream);
    const std::string link = upstream->getScriptName_mt_safe() + ".out -> " + downstream->getScriptName_mt_safe() + ".in1";
    EXPECT_NE(std::string::npos, warning.find(link)) << warning;
    EXPECT_EQ(std::string("color3"), currentType(downstream));
}

TEST_F(MtlxShaderNodeTest, ANonDefaultTypeSurvivesSaveAndLoad)
{
    NodePtr add = createTyped("add", "color3");
    ASSERT_TRUE(bool(add));
    MtlxShaderNode* effect = mtlxEffect(add);
    ASSERT_TRUE(effect != nullptr);
    KnobColorPtr colour = std::dynamic_pointer_cast<KnobColor>(effect->getAttributeKnob("in2"));
    ASSERT_TRUE(colour != nullptr);
    colour->setValue(0.3, ViewSpec::all(), 1);

    const std::string addName = add->getFullyQualifiedName();
    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("mtlx.ntpz"), &yaml));

    colour.reset();
    effect = nullptr;
    add.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("mtlx.ntpz")));
    NodePtr loaded = project->getNodeByFullySpecifiedName(addName);
    ASSERT_TRUE(bool(loaded));
    MtlxShaderNode* reloaded = mtlxEffect(loaded);
    ASSERT_TRUE(reloaded != nullptr);
    EXPECT_EQ(std::string("color3"), currentType(loaded));
    EXPECT_EQ(std::string("ND_add_color3"), reloaded->getShaderId());
    EXPECT_TRUE(reloaded->isTypeSet());
    KnobChoicePtr typeKnob = typeKnobOf(loaded);
    ASSERT_TRUE(typeKnob != nullptr);
    EXPECT_EQ(variantIndex(loaded, "color3"), typeKnob->getValue());
    KnobColorPtr in2 = std::dynamic_pointer_cast<KnobColor>(reloaded->getAttributeKnob("in2"));
    ASSERT_TRUE(in2 != nullptr);
    EXPECT_DOUBLE_EQ(0.3, in2->getValue(1));
}
