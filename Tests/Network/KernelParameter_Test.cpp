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

#include "BaseTest.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {

std::string
inName(const std::string& name)
{
    return "IN_" + name;
}

std::string
outName(const std::string& name)
{
    return "OUT_" + name;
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

} // namespace

class KernelParameterTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _graph = createShaderNode(getApp(), PLUGINID_NATRON_GEOKERNELGRAPH, getApp()->getProject());
    }

    virtual void TearDown() OVERRIDE
    {
        _graph.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodeGroupPtr group() const
    {
        return _graph ? std::dynamic_pointer_cast<NodeGroup>(_graph->getEffectInstance()) : NodeGroupPtr();
    }

    const NetworkBuilder* builder() const
    {
        return _graph ? dynamic_cast<const NetworkBuilder*>(_graph->getEffectInstance().get()) : nullptr;
    }

    // A Parameter of type named name, shown on the panel when show.
    NodePtr createParameter(KernelParameterType type,
                            const std::string& name,
                            bool show = true)
    {
        NodePtr node = createShaderNode(getApp(), PLUGINID_KERNEL_PARAMETER, group());
        KernelParameterNode* effect = effectOf(node);
        if (!effect) {
            return NodePtr();
        }
        const KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(effect->getAttributeKnob(kKernelParameterParamType));
        const KnobStringPtr nameKnob = std::dynamic_pointer_cast<KnobString>(effect->getAttributeKnob(kKernelParameterParamName));
        const KnobBoolPtr showKnob = effect->getShowOnBuilderPanelKnob();
        if (!typeKnob || !nameKnob || !showKnob) {
            return NodePtr();
        }
        showKnob->setValue(show);
        typeKnob->setValue((int)type);
        nameKnob->setValue(name);

        return node;
    }

    static KernelParameterNode* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<KernelParameterNode*>(node->getEffectInstance().get()) : nullptr;
    }

    template <class T>
    static std::shared_ptr<T> attributeKnob(const NodePtr& node,
                                            const char* attribute)
    {
        KernelParameterNode* effect = effectOf(node);

        return effect ? std::dynamic_pointer_cast<T>(effect->getAttributeKnob(attribute)) : std::shared_ptr<T>();
    }

    GeoKernelParameters read(double time) const
    {
        return KernelParameterNode::readParameters(*builder(), time, ViewIdx(0));
    }

    NodePtr _graph;
};

TEST_F(KernelParameterTest, ThePromotedKnobAppearsOnTheGraphAsAnAlias)
{
    NodePtr parameter = createParameter(KernelParameterType::Float, "amp");
    KernelParameterNode* effect = effectOf(parameter);
    ASSERT_TRUE(effect != nullptr);
    ASSERT_TRUE(builder() != nullptr);
    const KnobDoublePtr value = attributeKnob<KnobDouble>(parameter, kKernelParameterParamFloatValue);
    ASSERT_TRUE(value != nullptr);

    const KnobDoublePtr control = std::dynamic_pointer_cast<KnobDouble>(_graph->getKnobByName("amp"));
    ASSERT_TRUE(control != nullptr);
    EXPECT_EQ(KnobIPtr(control), value->getAliasMaster());
    EXPECT_EQ(KnobIPtr(control), effect->getBuilderControl());
    EXPECT_TRUE(effect->getNameProblem().empty());
    EXPECT_TRUE(warningOf(parameter).empty()) << warningOf(parameter);

    control->setValue(0.35, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(0.35, value->getValue());

    attributeKnob<KnobBool>(parameter, kKernelParameterParamShowOnBuilderPanel)->setValue(false);
    EXPECT_FALSE(bool(_graph->getKnobByName("amp")));
    EXPECT_FALSE(bool(effect->getBuilderControl()));
    EXPECT_DOUBLE_EQ(0.35, value->getValue());
}

TEST_F(KernelParameterTest, AnimatingTheValueChangesReadParametersAndNotTheSource)
{
    NodePtr parameter = createParameter(KernelParameterType::Float, "amp");
    KernelParameterNode* effect = effectOf(parameter);
    ASSERT_TRUE(effect != nullptr);
    const KnobDoublePtr control = std::dynamic_pointer_cast<KnobDouble>(_graph->getKnobByName("amp"));
    ASSERT_TRUE(control != nullptr);

    const std::string before = effect->expandCode(inName, outName);
    control->setValueAtTime(1., 1., ViewSpec::all(), 0);
    control->setValueAtTime(11., 6., ViewSpec::all(), 0);

    const GeoKernelParameters first = read(1.);
    const GeoKernelParameters last = read(11.);
    ASSERT_EQ(1u, first.count("amp"));
    ASSERT_EQ(1u, last.count("amp"));
    EXPECT_DOUBLE_EQ(1., first.at("amp").values[0]);
    EXPECT_DOUBLE_EQ(6., last.at("amp").values[0]);
    EXPECT_DOUBLE_EQ(3.5, read(6.).at("amp").values[0]);
    EXPECT_EQ(before, effect->expandCode(inName, outName));
    EXPECT_EQ(std::string("OUT_value = chf(\"amp\");\n"), before);
}

TEST_F(KernelParameterTest, AParameterNotShownOnThePanelIsStillRead)
{
    NodePtr parameter = createParameter(KernelParameterType::Float, "amp", false);
    ASSERT_TRUE(effectOf(parameter) != nullptr);
    EXPECT_FALSE(bool(_graph->getKnobByName("amp")));
    const KnobDoublePtr value = attributeKnob<KnobDouble>(parameter, kKernelParameterParamFloatValue);
    ASSERT_TRUE(value != nullptr);

    value->setValueAtTime(1., 2., ViewSpec::all(), 0);
    value->setValueAtTime(3., 4., ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(2., read(1.).at("amp").values[0]);
    EXPECT_DOUBLE_EQ(4., read(3.).at("amp").values[0]);
}

TEST_F(KernelParameterTest, RenamingUpdatesThePanel)
{
    NodePtr parameter = createParameter(KernelParameterType::Float, "amp");
    KernelParameterNode* effect = effectOf(parameter);
    ASSERT_TRUE(effect != nullptr);
    const KnobDoublePtr value = attributeKnob<KnobDouble>(parameter, kKernelParameterParamFloatValue);
    ASSERT_TRUE(bool(_graph->getKnobByName("amp")));

    attributeKnob<KnobString>(parameter, kKernelParameterParamName)->setValue(std::string("gain"));
    EXPECT_FALSE(bool(_graph->getKnobByName("amp")));
    const KnobDoublePtr control = std::dynamic_pointer_cast<KnobDouble>(_graph->getKnobByName("gain"));
    ASSERT_TRUE(control != nullptr);
    EXPECT_EQ(KnobIPtr(control), value->getAliasMaster());
    EXPECT_EQ(std::string("OUT_value = chf(\"gain\");\n"), effect->expandCode(inName, outName));
    EXPECT_EQ(1u, read(1.).count("gain"));
    EXPECT_EQ(0u, read(1.).count("amp"));
}

TEST_F(KernelParameterTest, ANameOfABuiltInControlIsRefused)
{
    NodePtr parameter = createParameter(KernelParameterType::Float, kGeoKernelGraphParamRunOver);
    KernelParameterNode* effect = effectOf(parameter);
    ASSERT_TRUE(effect != nullptr);

    EXPECT_FALSE(effect->getNameProblem().empty());
    EXPECT_FALSE(bool(effect->getBuilderControl()));
    EXPECT_FALSE(warningOf(parameter).empty());
    EXPECT_TRUE(std::dynamic_pointer_cast<KnobChoice>(_graph->getKnobByName(kGeoKernelGraphParamRunOver)) != nullptr);
    EXPECT_EQ(0u, read(1.).count(kGeoKernelGraphParamRunOver));

    attributeKnob<KnobString>(parameter, kKernelParameterParamName)->setValue(std::string("amp"));
    EXPECT_TRUE(effect->getNameProblem().empty());
    EXPECT_TRUE(warningOf(parameter).empty()) << warningOf(parameter);
    EXPECT_TRUE(bool(effect->getBuilderControl()));
    EXPECT_EQ(1u, read(1.).count("amp"));

    NodePtr groupParameter = createParameter(KernelParameterType::Float, kGeoKernelGraphParamGroup);
    ASSERT_TRUE(effectOf(groupParameter) != nullptr);
    EXPECT_FALSE(effectOf(groupParameter)->getNameProblem().empty());
}

TEST_F(KernelParameterTest, AnInvalidNameIsRefused)
{
    NodePtr parameter = createParameter(KernelParameterType::Float, "two words");
    KernelParameterNode* effect = effectOf(parameter);
    ASSERT_TRUE(effect != nullptr);

    EXPECT_FALSE(effect->getNameProblem().empty());
    EXPECT_FALSE(bool(effect->getBuilderControl()));
    EXPECT_TRUE(read(1.).empty());
}

TEST_F(KernelParameterTest, NamesAreUniqueAmongTheParameters)
{
    NodePtr first = createShaderNode(getApp(), PLUGINID_KERNEL_PARAMETER, group());
    NodePtr second = createShaderNode(getApp(), PLUGINID_KERNEL_PARAMETER, group());
    ASSERT_TRUE(effectOf(first) != nullptr);
    ASSERT_TRUE(effectOf(second) != nullptr);
    EXPECT_NE(effectOf(first)->getParameterName(), effectOf(second)->getParameterName());
    EXPECT_EQ(2u, read(1.).size());

    attributeKnob<KnobString>(second, kKernelParameterParamName)->setValue(effectOf(first)->getParameterName());
    EXPECT_TRUE(effectOf(first)->getNameProblem().empty());
    EXPECT_FALSE(effectOf(second)->getNameProblem().empty());
    EXPECT_FALSE(warningOf(second).empty());
    EXPECT_EQ(1u, read(1.).size());
}

TEST_F(KernelParameterTest, EachTypeReadsWithItsChFunction)
{
    struct Case {
        KernelParameterType type;
        const char* function;
        const char* outputType;
    };
    const Case cases[] = {
        { KernelParameterType::Float, "chf", "float" },
        { KernelParameterType::Int, "chi", "int" },
        { KernelParameterType::Toggle, "chi", "int" },
        { KernelParameterType::Vector, "chv", "vector" },
        { KernelParameterType::Color, "chv", "vector" },
        { KernelParameterType::String, "chs", "string" },
    };

    for (const Case& c : cases) {
        NodePtr parameter = createParameter(c.type, "p", false);
        KernelParameterNode* effect = effectOf(parameter);
        ASSERT_TRUE(effect != nullptr);
        EXPECT_EQ(std::string("OUT_value = ") + c.function + "(\"p\");\n", effect->expandCode(inName, outName)) << c.function;
        ASSERT_EQ(1u, effect->getOutputPorts().size());
        EXPECT_EQ(std::string(c.outputType), effect->getOutputPorts()[0].type) << c.function;
    }
}

TEST_F(KernelParameterTest, EveryTypeFillsItsKernelParameter)
{
    NodePtr toggle = createParameter(KernelParameterType::Toggle, "flag", false);
    NodePtr count = createParameter(KernelParameterType::Int, "count", false);
    NodePtr direction = createParameter(KernelParameterType::Vector, "direction", false);
    NodePtr text = createParameter(KernelParameterType::String, "caption", false);
    NodePtr curve = createParameter(KernelParameterType::Ramp, "falloff", false);
    ASSERT_TRUE(toggle && count && direction && text && curve);

    attributeKnob<KnobBool>(toggle, kKernelParameterParamToggleValue)->setValue(true);
    attributeKnob<KnobInt>(count, kKernelParameterParamIntValue)->setValue(4);
    const KnobDoublePtr vector = attributeKnob<KnobDouble>(direction, kKernelParameterParamVectorValue);
    ASSERT_TRUE(vector != nullptr);
    vector->setValue(1., ViewSpec::all(), 0);
    vector->setValue(2., ViewSpec::all(), 1);
    vector->setValue(3., ViewSpec::all(), 2);
    attributeKnob<KnobString>(text, kKernelParameterParamStringValue)->setValue(std::string("hello"));

    const GeoKernelParameters parameters = read(1.);
    ASSERT_EQ(5u, parameters.size());
    EXPECT_DOUBLE_EQ(1., parameters.at("flag").values[0]);
    EXPECT_DOUBLE_EQ(4., parameters.at("count").values[0]);
    EXPECT_EQ(3, parameters.at("direction").components);
    EXPECT_DOUBLE_EQ(2., parameters.at("direction").values[1]);
    EXPECT_DOUBLE_EQ(3., parameters.at("direction").values[2]);
    EXPECT_EQ(GeoKernelParameterKind::eString, parameters.at("caption").kind);
    EXPECT_EQ(std::string("hello"), parameters.at("caption").string);
    ASSERT_EQ(GeoKernelParameterKind::eRamp, parameters.at("falloff").kind);
    ASSERT_TRUE(bool(parameters.at("falloff").ramp));
    EXPECT_NEAR(0.25, parameters.at("falloff").ramp(0.25), 1e-6);
}

TEST_F(KernelParameterTest, ARampReadsAtItsPositionInput)
{
    NodePtr curve = createParameter(KernelParameterType::Ramp, "falloff", false);
    KernelParameterNode* effect = effectOf(curve);
    ASSERT_TRUE(effect != nullptr);

    const std::vector<std::string> ports = effect->getPorts();
    EXPECT_EQ(1u, std::count(ports.begin(), ports.end(), std::string(kKernelParameterParamPosition)));
    EXPECT_EQ(std::string("OUT_value = chramp(\"falloff\", 0.0);\n"), effect->expandCode(inName, outName));

    attributeKnob<KnobChoice>(curve, kKernelParameterParamType)->setValue((int)KernelParameterType::Float);
    const std::vector<std::string> after = effect->getPorts();
    EXPECT_EQ(0u, std::count(after.begin(), after.end(), std::string(kKernelParameterParamPosition)));
}
