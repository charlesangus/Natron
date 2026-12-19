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

#include "Tests/BaseTest.h"
#include "Tests/Scene/ShaderManifestTestUtils.h"
#include "Tests/TestBuiltInPlugins.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Pyro/PyroMerge.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"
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

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL { return false; }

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
