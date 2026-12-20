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

#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kSignatureTestPluginID = "test.natron.network.SignatureNode";

class SignatureTestNode
    : public NetworkNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new SignatureTestNode(node);
    }

    explicit SignatureTestNode(NodePtr node)
        : NetworkNode(node)
    {
    }

    virtual PortDescriptor describeInputPort(const NetworkAttribute& attribute) const OVERRIDE
    {
        PortDescriptor port = attribute.port;

        if (_asString) {
            port.type = "string";
            port.typeClass = PortTypeClass::String;
        }

        return port;
    }

    virtual bool hasVaryingInputs() const OVERRIDE
    {
        return true;
    }

    void setAsString(bool asString)
    {
        _asString = asString;
        refreshInputPorts();
    }

private:
    bool _asString = false;
};

NetworkNodeLayout
signatureTestLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = kSignatureTestPluginID;
    layout.label = "Test Signature Node";
    layout.grouping = "Test/Network";
    layout.targets = { "test" };
    layout.pages = { "Main" };
    NetworkAttribute attribute;
    attribute.name = "in";
    attribute.label = "In";
    attribute.page = "Main";
    attribute.knob = NetworkKnobKind::None;
    attribute.linkable = true;
    attribute.portOnly = true;
    attribute.port.attribute = "in";
    attribute.port.type = "float";
    attribute.port.typeClass = PortTypeClass::Float;
    attribute.port.page = "Main";
    layout.attributes = { attribute };
    OutputPortDescriptor out;
    out.name = "out";
    out.type = "float";
    out.typeClass = PortTypeClass::Float;
    layout.outputs = { out };
    layout.defaultPorts = { "in" };
    layout.buildEffect = &SignatureTestNode::build;

    return layout;
}

void
registerSignatureTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        const NetworkNodeLayout* layout = NetworkNode::addLayout(signatureTestLayout());
        testRegisteredPluginIds().insert(layout->pluginId);
        (void)NetworkNode::registerPlugin(*layout);
        PortConversions conversions;
        conversions.classes = numericPortConversions();
        registerPortConversions("test", conversions);
    });
}

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class NetworkNodeSignatureTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerSignatureTestPluginOnce();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr createSignatureNode()
    {
        CreateNodeArgs args(kSignatureTestPluginID, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }
};

TEST_F(NetworkNodeSignatureTest, SwitchingTheSignatureChangesTheInputTypeAndTheCheck)
{
    NodePtr upstream = createSignatureNode();
    NodePtr downstream = createSignatureNode();

    ASSERT_TRUE(bool(upstream) && bool(downstream));
    SignatureTestNode* from = dynamic_cast<SignatureTestNode*>(upstream->getEffectInstance().get());
    SignatureTestNode* to = dynamic_cast<SignatureTestNode*>(downstream->getEffectInstance().get());
    ASSERT_TRUE(from != nullptr);
    ASSERT_TRUE(to != nullptr);

    std::optional<PortDescriptor> port = downstream->getInputPortDescriptor(0);
    ASSERT_TRUE(port.has_value());
    EXPECT_EQ(std::string("float"), port->type);
    EXPECT_EQ(PortTypeClass::Float, port->typeClass);
    EXPECT_EQ(NetworkNode::eConnectionOk, NetworkNode::checkConnection(*from, "out", *to, "in"));

    to->setAsString(true);
    port = downstream->getInputPortDescriptor(0);
    ASSERT_TRUE(port.has_value());
    EXPECT_TRUE(port->shown);
    EXPECT_EQ(std::string("string"), port->type);
    EXPECT_EQ(PortTypeClass::String, port->typeClass);
    const std::vector<PortDescriptor> all = to->getPortDescriptors();
    ASSERT_EQ(1u, all.size());
    EXPECT_EQ(PortTypeClass::String, all[0].typeClass);
    std::string reason;
    EXPECT_EQ(NetworkNode::eConnectionTypeMismatch, NetworkNode::checkConnection(*from, "out", *to, "in", &reason));
    EXPECT_FALSE(reason.empty());

    to->setAsString(false);
    EXPECT_EQ(NetworkNode::eConnectionOk, NetworkNode::checkConnection(*from, "out", *to, "in"));
}

TEST_F(NetworkNodeSignatureTest, AConnectionThatNoLongerTypeChecksStaysConnected)
{
    NodePtr upstream = createSignatureNode();
    NodePtr downstream = createSignatureNode();

    ASSERT_TRUE(bool(upstream) && bool(downstream));
    ASSERT_TRUE(downstream->connectInput(upstream, 0));
    SignatureTestNode* from = dynamic_cast<SignatureTestNode*>(upstream->getEffectInstance().get());
    SignatureTestNode* to = dynamic_cast<SignatureTestNode*>(downstream->getEffectInstance().get());
    ASSERT_TRUE(from != nullptr);
    ASSERT_TRUE(to != nullptr);

    to->setAsString(true);
    EXPECT_TRUE(downstream->getInput(0) == upstream);
    EXPECT_EQ(NetworkNode::eConnectionTypeMismatch, NetworkNode::checkConnection(*from, "out", *to, "in"));
}
