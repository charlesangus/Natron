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
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QByteArray>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/Kernel/KernelNode.h"
#include "Engine/Nodes/Network/Kernel/KernelNodeLibrary.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kSeedPlugins[] = { "kernel_Add", "kernel_Multiply", "kernel_Constant" };

std::vector<std::string>
targetsOf(const std::string& pluginId)
{
    for (const std::pair<std::string, std::vector<std::string>>& registered : NetworkNode::registeredPlugins()) {
        if (registered.first == pluginId) {
            return registered.second;
        }
    }

    return std::vector<std::string>();
}

// Nonzero, so that no template divides by zero.
std::string
literalOf(const std::string& type)
{
    static const std::map<std::string, std::string> literals {
        { "float", "0.5" },
        { "int", "2" },
        { "vector2", "set(0.5, 0.5)" },
        { "vector", "set(0.5, 0.5, 0.5)" },
        { "vector4", "set(0.5, 0.5, 0.5, 0.5)" },
        { "matrix3", "set(1, 0, 0, 0, 1, 0, 0, 0, 1)" },
        { "matrix", "set(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)" },
        { "string", "\"text\"" },
    };
    const std::map<std::string, std::string>::const_iterator it = literals.find(type);

    return (it == literals.end()) ? std::string() : it->second;
}

QByteArray
manifestWithCode(const std::string& code)
{
    const std::string json = std::string("{\"schema\":1,\"renderer\":\"kernel\",\"nodes\":[{\"id\":\"Broken\",\"name\":\"broken\",\"kind\":\"arithmetic\","
                                         "\"attributes\":[{\"name\":\"a\",\"type\":\"float\",\"default\":0.0,\"linkable\":true,\"port_only\":false}],"
                                         "\"outputs\":[{\"name\":\"result\",\"type\":\"float\"}],\"code\":\"")
        + code + "\"}]}";

    return QByteArray(json.c_str());
}

const QByteArray kEmptyLayout("{\"schema\":1,\"renderer\":\"kernel\",\"nodes\":{}}");

class KernelNodeLibraryTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        registerKernelPortTypes();
        (void)registerBuiltinKernelPlugins();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId)
    {
        CreateNodeArgs args(pluginId, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }

    static KernelNode* kernelOf(const NodePtr& node)
    {
        return node ? dynamic_cast<KernelNode*>(node->getEffectInstance().get()) : nullptr;
    }

    static void chooseSignature(KernelNode* kernel,
                                const std::string& name)
    {
        const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(kernel->getAttributeKnob(kKernelNodeParamSignature));
        ASSERT_TRUE(bool(knob));
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        const std::vector<ChoiceOption>::const_iterator it = std::find_if(entries.begin(), entries.end(), [&name](const ChoiceOption& entry) { return entry.id == name; });
        ASSERT_TRUE(it != entries.end());
        knob->setValue((int)(it - entries.begin()));
    }

    static int portIndex(const KernelNode* kernel,
                         const std::string& name)
    {
        const std::vector<std::string> ports = kernel->getPorts();
        const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), name);

        return (it == ports.end()) ? -1 : (int)(it - ports.begin());
    }
};

} // namespace

TEST_F(KernelNodeLibraryTest, SeedNodesRegisterForTheKernelTarget)
{
    for (const char* pluginId : kSeedPlugins) {
        const std::vector<std::string> targets = targetsOf(pluginId);
        EXPECT_EQ(std::vector<std::string> { kKernelTarget }, targets) << pluginId;
        const NetworkNodeLayout* layout = NetworkNode::findLayout(pluginId);
        ASSERT_TRUE(layout != nullptr) << pluginId;
        EXPECT_EQ(std::string(kKernelNodeGroup) + "/" + layout->category, layout->grouping) << pluginId;
        const std::shared_ptr<const KernelNodeSpec> spec = findKernelNodeSpec(pluginId);
        ASSERT_TRUE(bool(spec)) << pluginId;
        EXPECT_GE(spec->signatures.size(), 3u) << pluginId;
    }
    EXPECT_EQ(std::string("Add"), NetworkNode::findLayout("kernel_Add")->label);
}

TEST_F(KernelNodeLibraryTest, AKernelBuilderHostsThemAndTheMaterialBuilderDoesNot)
{
    for (const char* pluginId : kSeedPlugins) {
        const std::vector<std::string> targets = targetsOf(pluginId);
        EXPECT_TRUE(std::find(targets.begin(), targets.end(), std::string(kKernelTarget)) != targets.end()) << pluginId;
    }
    const NodePtr builder = create(PLUGINID_NATRON_USDMATERIALBUILDER);
    ASSERT_TRUE(bool(builder));
    const NetworkBuilder* material = dynamic_cast<const NetworkBuilder*>(builder->getEffectInstance().get());
    ASSERT_TRUE(material != nullptr);
    EXPECT_FALSE(material->supportsTarget(kKernelTarget));
    for (const char* pluginId : kSeedPlugins) {
        EXPECT_FALSE(material->hostsPlugin(pluginId)) << pluginId;
    }
}

TEST_F(KernelNodeLibraryTest, ConstantOutputTypeFollowsSignature)
{
    const NodePtr node = create("kernel_Constant");
    KernelNode* constant = kernelOf(node);
    ASSERT_TRUE(constant != nullptr);
    ASSERT_EQ(1u, constant->getOutputPorts().size());
    EXPECT_EQ(std::string("float"), constant->getOutputPorts()[0].type);
    EXPECT_TRUE(constant->hasVaryingOutputs());

    const std::map<std::string, std::string> expected { { "float", "floatValue" }, { "int", "intValue" }, { "vector", "vectorValue" } };
    const std::map<std::string, PortTypeClass> classes { { "float", PortTypeClass::Float }, { "int", PortTypeClass::Int }, { "vector", PortTypeClass::Vector3 } };
    for (const char* name : { "int", "vector", "float" }) {
        chooseSignature(constant, name);
        ASSERT_EQ(1u, constant->getOutputPorts().size()) << name;
        EXPECT_EQ(std::string(name), constant->getOutputPorts()[0].type);
        EXPECT_EQ(classes.at(name), constant->getOutputPorts()[0].typeClass) << name;
        const KernelSignature* active = constant->getActiveSignature();
        ASSERT_TRUE(active != nullptr);
        EXPECT_EQ(std::string(name), active->name);
        for (const std::pair<const std::string, std::string>& value : expected) {
            const KnobIPtr knob = constant->getAttributeKnob(value.second);
            ASSERT_TRUE(bool(knob)) << value.second;
            EXPECT_EQ(value.first != name, knob->getIsSecret()) << name << " " << value.second;
        }
        const std::string code = constant->expandCode([](const std::string& in) { return "IN_" + in; }, [](const std::string& out) { return "OUT_" + out; });
        EXPECT_EQ("OUT_value = IN_" + expected.at(name) + ";", code);
    }
}

TEST_F(KernelNodeLibraryTest, AutoFollowsTheConnectedInputType)
{
    const NodePtr source = create("kernel_Constant");
    const NodePtr sink = create("kernel_Add");
    KernelNode* constant = kernelOf(source);
    KernelNode* add = kernelOf(sink);
    ASSERT_TRUE(constant != nullptr);
    ASSERT_TRUE(add != nullptr);
    EXPECT_TRUE(add->isSignatureAuto());
    EXPECT_TRUE(add->hasVaryingInputs());
    chooseSignature(constant, "vector");
    const int input = portIndex(add, "input1");
    ASSERT_GE(input, 0);
    std::string reason;
    ASSERT_TRUE(add->connectPort(input, source, "value", &reason)) << reason;
    ASSERT_EQ(1u, add->getOutputPorts().size());
    EXPECT_EQ(std::string("vector"), add->getOutputPorts()[0].type);
    const NetworkAttribute* other = add->findAttribute("input2");
    ASSERT_TRUE(other != nullptr);
    EXPECT_EQ(std::string("vector"), add->describeInputPort(*other).type);

    chooseSignature(constant, "int");
    EXPECT_EQ(std::string("int"), add->getOutputPorts()[0].type);

    chooseSignature(add, "float");
    EXPECT_FALSE(add->isSignatureAuto());
    EXPECT_EQ(std::string("float"), add->getOutputPorts()[0].type);
}

TEST_F(KernelNodeLibraryTest, AnUnknownPlaceholderFailsTheLayoutBuild)
{
    std::vector<NetworkNodeLayout> layouts;
    std::vector<KernelNodeSpec> specs;
    std::string error;
    EXPECT_TRUE(parseKernelManifest(manifestWithCode("$out.result = $in.a;"), kEmptyLayout, &layouts, &specs, &error)) << error;
    ASSERT_EQ(1u, specs.size());
    EXPECT_EQ(1u, specs[0].signatures.size());

    for (const char* code : { "$out.result = $in.b;", "$out.other = $in.a;", "$out.result = $a;", "$out.result = $in.;", "$in.a;" }) {
        layouts.clear();
        specs.clear();
        error.clear();
        EXPECT_FALSE(parseKernelManifest(manifestWithCode(code), kEmptyLayout, &layouts, &specs, &error)) << code;
        EXPECT_FALSE(error.empty()) << code;
    }
}

TEST_F(KernelNodeLibraryTest, TemplatesSplitIntoTextAndPorts)
{
    std::vector<KernelTemplatePiece> pieces;
    std::string error;
    ASSERT_TRUE(parseKernelTemplate("$out.sum = $in.input1 + $in.input2;", &pieces, &error)) << error;
    const std::string expanded = expandKernelTemplate(pieces, [](const std::string& in) { return "<" + in + ">"; }, [](const std::string& out) { return "[" + out + "]"; });
    EXPECT_EQ(std::string("[sum] = <input1> + <input2>;"), expanded);
    EXPECT_FALSE(parseKernelTemplate("x = $foo;", &pieces, &error));
    EXPECT_FALSE(error.empty());
}

TEST_F(KernelNodeLibraryTest, EveryTemplateCompiles)
{
    // The code generator names a node's Parametric knob as a ramp parameter it registers.
    GeoKernelParameters parameters;
    parameters["ramp"].kind = GeoKernelParameterKind::eRamp;
    const GeoKernelBinding binding(eGeoAttribClassPoint, &parameters);
    std::size_t nodes = 0;
    std::size_t snippets = 0;

    for (const std::pair<std::string, std::vector<std::string>>& registered : NetworkNode::registeredPlugins()) {
        if (std::find(registered.second.begin(), registered.second.end(), std::string(kKernelTarget)) == registered.second.end()) {
            continue;
        }
        const NetworkNodeLayout* layout = NetworkNode::findLayout(registered.first);
        ASSERT_TRUE(layout != nullptr) << registered.first;
        const std::shared_ptr<const KernelNodeSpec> spec = findKernelNodeSpec(registered.first);
        if (!spec) {
            continue;
        }
        ++nodes;
        for (const KernelSignature& signature : spec->signatures) {
            std::vector<std::map<std::string, std::string>> settings(1);
            for (const std::string& name : signature.reads) {
                const NetworkAttribute* attribute = nullptr;
                for (const NetworkAttribute& candidate : layout->attributes) {
                    if (candidate.name == name) {
                        attribute = &candidate;
                    }
                }
                ASSERT_TRUE(attribute != nullptr) << registered.first << " " << name;
                for (const NetworkChoice& choice : attribute->choices) {
                    settings.push_back(std::map<std::string, std::string> { { name, choice.value } });
                }
            }
            for (const std::map<std::string, std::string>& chosen : settings) {
                const std::string code = expandKernelTemplate(
                    signature.pieces,
                    [&](const std::string& in) {
                        const NetworkAttribute* attribute = nullptr;
                        for (const NetworkAttribute& candidate : layout->attributes) {
                            if (candidate.name == in) {
                                attribute = &candidate;
                            }
                        }
                        if (!attribute) {
                            return std::string();
                        }
                        if (attribute->knob == NetworkKnobKind::Parametric) {
                            return std::string("\"ramp\"");
                        }
                        const std::map<std::string, std::string>::const_iterator typed = signature.inputs.find(in);
                        const std::string& type = (typed == signature.inputs.end()) ? attribute->port.type : typed->second;
                        if (!attribute->choices.empty()) {
                            const std::map<std::string, std::string>::const_iterator it = chosen.find(in);
                            const std::string& value = (it == chosen.end()) ? attribute->choices[(std::size_t)attribute->defaultChoice].value : it->second;
                            // The code generator writes an int menu as its option's index.
                            if (type == "int") {
                                for (std::size_t i = 0; i < attribute->choices.size(); ++i) {
                                    if (attribute->choices[i].value == value) {
                                        return "(" + std::to_string(i) + ")";
                                    }
                                }
                            }

                            return "\"" + value + "\"";
                        }

                        return "(" + literalOf(type) + ")";
                    },
                    [](const std::string& out) { return "out_" + out; });
                std::string snippet;
                for (const OutputPortDescriptor& output : signature.outputs) {
                    snippet += output.type + " out_" + output.name + "; ";
                }
                snippet += code;
                SCOPED_TRACE(registered.first + " / " + signature.name + ": " + snippet);
                KernelProgram program;
                KernelCompileError error;
                EXPECT_TRUE(kernelCompile(snippet, binding, program, error)) << error.line << ":" << error.column << ": " << error.message;
                ++snippets;
            }
        }
    }
    EXPECT_GE(nodes, 40u);
    EXPECT_GE(snippets, 129u);
}

NATRON_NAMESPACE_EXIT
