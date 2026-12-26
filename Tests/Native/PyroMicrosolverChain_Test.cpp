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

#include <map>
#include <mutex>
#include <string>

#include <gtest/gtest.h>

#include <QString>
#include <QStringList>

#include "Engine/KnobTypes.h"
#include "Tests/BaseTest.h"
#include "Tests/Scene/ShaderManifestTestUtils.h"
#include "Tests/TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Pyro/PyroMerge.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverChain.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"
#include "Engine/Nodes/Pyro/PyroVortexConfine.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"

#define kPyroChainTestMicrosolverID "test.natron.built-in.PyroChainMicrosolver"

NATRON_NAMESPACE_ENTER

namespace {

class PyroChainTestMicrosolver
    : public PyroMicrosolverNode {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new PyroChainTestMicrosolver(n);
    }

    explicit PyroChainTestMicrosolver(NodePtr n)
        : PyroMicrosolverNode(n)
    {
    }

    virtual PyroMicrosolverStepConstPtr makeStep(double /*substepTime*/,
                                                 ViewIdx /*view*/,
                                                 const PyroMicrosolverInputs& /*inputs*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return PyroMicrosolverStepConstPtr();
    }

private:
    static constexpr NodeSpec kNodeSpec = PyroMicrosolverNode::makeSpec(kPyroChainTestMicrosolverID, "Test Pyro Chain Microsolver", "");

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

void
registerPyroChainTestPluginsOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        EffectInstancePtr node(PyroChainTestMicrosolver::BuildEffect(NodePtr()));
        std::map<std::string, void (*)()> functions;

        testRegisteredPluginIds().insert(node->getPluginID());
        functions.insert(std::make_pair("BuildEffect", (void (*)())&PyroChainTestMicrosolver::BuildEffect));
        LibraryBinary* binary = new LibraryBinary(functions);
        const QString label = QString::fromUtf8(node->getPluginLabel().c_str());
        Plugin* p = appPTR->registerPlugin(QString(), QStringList(QString::fromUtf8(PLUGIN_GROUP_OTHER)), QString::fromUtf8(node->getPluginID().c_str()), label,
                                           QString(), QStringList(), false, false, binary, false, node->getMajorVersion(), node->getMinorVersion(), false);
        // Registered after AppManager::load(), which assigns the label script names are made from.
        p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(label));
    });
}

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class PyroMicrosolverChainTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerPyroChainTestPluginsOnce();
        BaseTest::SetUp();
    }

    NodePtr createMicrosolver()
    {
        return createNode(QString::fromUtf8(kPyroChainTestMicrosolverID));
    }

    NodePtr createMerge()
    {
        return createNode(QString::fromUtf8(PLUGINID_NATRON_PYROMERGE));
    }

    NodePtr createIn(const NodeCollectionPtr& parent,
                     const std::string& pluginID)
    {
        CreateNodeArgs args(pluginID, parent);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return getApp()->createNode(args);
    }

    NodePtr createEmptyGroup()
    {
        CreateNodeArgs args(PLUGINID_NATRON_GROUP, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return getApp()->createNode(args);
    }

    // Node::connectInput does not run the refusal checks canConnectInput() does, as when a project loads.
    NodePtr createChain(const NodePtr& upstream)
    {
        NodePtr node = createMicrosolver();

        if (node && upstream) {
            EXPECT_TRUE(node->connectInput(upstream, 0));
        }

        return node;
    }

    static std::vector<const EffectInstance*> effectsOf(const std::vector<NodePtr>& nodes)
    {
        std::vector<const EffectInstance*> effects;

        for (const NodePtr& node : nodes) {
            EXPECT_TRUE(node != nullptr);
            if (!node) {
                continue;
            }
            effects.push_back(node->getEffectInstance().get());
        }

        return effects;
    }

    void expectChain(const NodePtr& head,
                     const std::vector<NodePtr>& expected)
    {
        std::vector<PyroChainedMicrosolver> chain;
        std::string reason;

        EXPECT_TRUE(pyroCollectMicrosolvers(head, 0., &chain, &reason)) << reason;
        std::vector<const EffectInstance*> effects;
        for (const PyroChainedMicrosolver& chained : chain) {
            effects.push_back(chained.effect.get());
        }
        EXPECT_TRUE(effects == effectsOf(expected));
        ASSERT_EQ(expected.size(), chain.size());
        for (std::size_t i = 0; i < chain.size(); ++i) {
            EXPECT_EQ(expected[i]->getScriptName_mt_safe(), chain[i].name);
        }
    }
};

TEST_F(PyroMicrosolverChainTest, AMergeInputTakesAMicrosolverAndAnotherMerge)
{
    NodePtr merge = createMerge();
    NodePtr otherMerge = createMerge();
    NodePtr microsolver = createMicrosolver();

    ASSERT_TRUE(merge && otherMerge && microsolver);
    EXPECT_EQ(Node::eCanConnectInput_ok, merge->canConnectInput(microsolver, 0));
    EXPECT_EQ(Node::eCanConnectInput_ok, merge->canConnectInput(microsolver, 1));
    EXPECT_EQ(Node::eCanConnectInput_ok, merge->canConnectInput(otherMerge, 0));
}

TEST_F(PyroMicrosolverChainTest, AMicrosolverInputTakesAMicrosolverThroughADot)
{
    NodePtr microsolver = createMicrosolver();
    NodePtr downstream = createMicrosolver();
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));

    ASSERT_TRUE(microsolver && downstream && dot);
    ASSERT_TRUE(dot->connectInput(microsolver, 0));
    EXPECT_EQ(Node::eCanConnectInput_ok, downstream->canConnectInput(microsolver, 0));
    EXPECT_EQ(Node::eCanConnectInput_ok, downstream->canConnectInput(dot, 0));
}

TEST_F(PyroMicrosolverChainTest, PyroInputsRefuseANetworkNodeThatIsNotAMicrosolver)
{
    NodePtr merge = createMerge();
    NodePtr microsolver = createMicrosolver();
    NodePtr shader = createShaderNode(getApp(), "cycles_principled_bsdf", getApp()->getProject());
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));

    ASSERT_TRUE(merge && microsolver && shader && dot);
    ASSERT_TRUE(dot->connectInput(shader, 0));
    EXPECT_EQ(Node::eCanConnectInput_refusedNode, merge->canConnectInput(shader, 0));
    EXPECT_EQ(Node::eCanConnectInput_refusedNode, merge->canConnectInput(dot, 1));
    EXPECT_EQ(Node::eCanConnectInput_refusedNode, microsolver->canConnectInput(shader, 0));
}

TEST_F(PyroMicrosolverChainTest, AChainRunsUpstreamFirst)
{
    NodePtr a = createMicrosolver();
    NodePtr b = createChain(a);
    NodePtr c = createChain(b);

    ASSERT_TRUE(a && b && c);
    expectChain(c, { a, b, c });
}

TEST_F(PyroMicrosolverChainTest, ADotAndABypassedMicrosolverAreSkipped)
{
    NodePtr a = createMicrosolver();
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(a && dot);
    ASSERT_TRUE(dot->connectInput(a, 0));
    NodePtr b = createChain(dot);
    NodePtr c = createChain(b);

    ASSERT_TRUE(b && c);
    expectChain(c, { a, b, c });
    KnobBoolPtr disabled = b->getDisabledKnob();
    ASSERT_TRUE(disabled != nullptr);
    disabled->setValue(true);
    expectChain(c, { a, c });
}

TEST_F(PyroMicrosolverChainTest, AMergeJoinsItsInputsInOrderAndBypassedRunsInputOne)
{
    NodePtr a = createMicrosolver();
    NodePtr b = createChain(a);
    NodePtr c = createMicrosolver();
    NodePtr merge = createMerge();

    ASSERT_TRUE(a && b && c && merge);
    ASSERT_TRUE(merge->connectInput(b, 0));
    ASSERT_TRUE(merge->connectInput(c, 1));
    expectChain(merge, { a, b, c });
    KnobBoolPtr disabled = merge->getDisabledKnob();
    ASSERT_TRUE(disabled != nullptr);
    disabled->setValue(true);
    expectChain(merge, { a, b });
}

TEST_F(PyroMicrosolverChainTest, AGroupIsEnteredThroughItsOutput)
{
    NodePtr a = createMicrosolver();
    NodePtr group = createEmptyGroup();

    ASSERT_TRUE(a && group);
    NodeCollectionPtr inside = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    ASSERT_TRUE(inside != nullptr);
    NodePtr input = createIn(inside, PLUGINID_NATRON_INPUT);
    NodePtr b = createIn(inside, kPyroChainTestMicrosolverID);
    NodePtr output = createIn(inside, PLUGINID_NATRON_OUTPUT);
    ASSERT_TRUE(input && b && output);
    ASSERT_TRUE(b->connectInput(input, 0));
    ASSERT_TRUE(output->connectInput(b, 0));
    ASSERT_TRUE(group->connectInput(a, 0));
    NodePtr c = createChain(group);

    ASSERT_TRUE(c != nullptr);
    expectChain(c, { a, b, c });
}

TEST_F(PyroMicrosolverChainTest, AGroupWithoutAnOutputFailsNamingIt)
{
    NodePtr a = createMicrosolver();
    NodePtr group = createEmptyGroup();

    ASSERT_TRUE(a && group);
    NodeCollectionPtr inside = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    ASSERT_TRUE(inside != nullptr);
    NodePtr input = createIn(inside, PLUGINID_NATRON_INPUT);
    ASSERT_TRUE(input != nullptr);
    ASSERT_TRUE(group->connectInput(a, 0));

    std::vector<PyroChainedMicrosolver> chain;
    std::string reason;
    EXPECT_FALSE(pyroCollectMicrosolvers(group, 0., &chain, &reason));
    EXPECT_NE(std::string::npos, reason.find(group->getFullyQualifiedName()));
}

TEST_F(PyroMicrosolverChainTest, ADiamondFailsNamingTheNodeReachedTwice)
{
    NodePtr a = createMicrosolver();
    NodePtr b = createChain(a);
    NodePtr c = createChain(a);
    NodePtr merge = createMerge();

    ASSERT_TRUE(a && b && c && merge);
    ASSERT_TRUE(merge->connectInput(b, 0));
    ASSERT_TRUE(merge->connectInput(c, 1));

    std::vector<PyroChainedMicrosolver> chain;
    std::string reason;
    EXPECT_FALSE(pyroCollectMicrosolvers(merge, 0., &chain, &reason));
    EXPECT_EQ(a->getFullyQualifiedName() + " is reached twice", reason);
}

TEST_F(PyroMicrosolverChainTest, ANetworkNodeThatIsNotAMicrosolverIsRefusedAndFailsAForcedWalk)
{
    NodePtr a = createMicrosolver();
    NodePtr shader = createShaderNode(getApp(), "cycles_principled_bsdf", getApp()->getProject());
    NodePtr b = createMicrosolver();

    ASSERT_TRUE(a && shader && b);
    EXPECT_EQ(Node::eCanConnectInput_refusedNode, b->canConnectInput(shader, 0));
    ASSERT_TRUE(b->connectInput(shader, 0));

    std::vector<PyroChainedMicrosolver> chain;
    std::string reason;
    EXPECT_FALSE(pyroCollectMicrosolvers(b, 0., &chain, &reason));
    EXPECT_NE(std::string::npos, reason.find(shader->getFullyQualifiedName()));
}

TEST_F(PyroMicrosolverChainTest, TwoGroupsExportingOneGuideFieldFailNamingBoth)
{
    NodePtr outer = createIn(getApp()->getProject(), PLUGINID_NATRON_PYROVORTEXCONFINE);
    NodePtr group = createEmptyGroup();

    ASSERT_TRUE(outer && group);
    NodeCollectionPtr inside = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    ASSERT_TRUE(inside != nullptr);
    NodePtr input = createIn(inside, PLUGINID_NATRON_INPUT);
    NodePtr inner = createIn(inside, PLUGINID_NATRON_PYROVORTEXCONFINE);
    NodePtr output = createIn(inside, PLUGINID_NATRON_OUTPUT);
    ASSERT_TRUE(input && inner && output);
    ASSERT_EQ(outer->getScriptName_mt_safe(), inner->getScriptName_mt_safe());
    ASSERT_TRUE(inner->connectInput(input, 0));
    ASSERT_TRUE(output->connectInput(inner, 0));
    ASSERT_TRUE(group->connectInput(outer, 0));

    const auto exportGuide = [](const NodePtr& node, bool on) {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kPyroVortexConfineParamExportGuideField));
        ASSERT_TRUE(knob != nullptr);
        (void)knob->setValue(on);
    };
    exportGuide(outer, true);
    expectChain(group, { outer, inner });

    exportGuide(inner, true);
    std::vector<PyroChainedMicrosolver> chain;
    std::string reason;
    EXPECT_FALSE(pyroCollectMicrosolvers(group, 0., &chain, &reason));
    EXPECT_TRUE(chain.empty());
    EXPECT_EQ(0u, reason.find(outer->getFullyQualifiedName() + " and " + inner->getFullyQualifiedName()));
    EXPECT_NE(std::string::npos, reason.find(outer->getScriptName_mt_safe() + "_guide"));
}
