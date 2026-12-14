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

#include "KernelNodeLibrary.h"

#include <algorithm>
#include <cctype>
#include <mutex>

#include <QDebug>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QString>

#include "Engine/Nodes/Network/Kernel/KernelNode.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kControlsPage = "Controls";
const char* const kInputPrefix = "in.";
const char* const kOutputPrefix = "out.";

struct SpecRegistry {
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<const KernelNodeSpec>> byId;
};

SpecRegistry&
specRegistry()
{
    static SpecRegistry registry;

    return registry;
}

std::string
toStd(const QJsonValue& value)
{
    return value.toString().toStdString();
}

bool
isNameStart(char c)
{
    return std::isalpha((unsigned char)c) || (c == '_');
}

bool
isNameChar(char c)
{
    return std::isalnum((unsigned char)c) || (c == '_');
}

const NetworkAttribute*
findAttribute(const NetworkNodeLayout& layout,
              const std::string& name)
{
    for (const NetworkAttribute& attribute : layout.attributes) {
        if (attribute.name == name) {
            return &attribute;
        }
    }

    return nullptr;
}

bool
isKernelType(const std::string& type)
{
    return kernelPortTypeTable().count(type) != 0;
}

PortTypeClass
kernelTypeClass(const std::string& type)
{
    const std::map<std::string, PortTypeClass>::const_iterator it = kernelPortTypeTable().find(type);

    return (it == kernelPortTypeTable().end()) ? PortTypeClass::Custom : it->second;
}

bool
readSignature(const QJsonObject& json,
              const NetworkNodeLayout& layout,
              KernelSignature* signature,
              std::string* error)
{
    signature->name = toStd(json.value(QLatin1String("name")));
    if (signature->name.empty() || (signature->name == kKernelSignatureAuto)) {
        *error = "a signature needs a name other than \"" + std::string(kKernelSignatureAuto) + "\"";

        return false;
    }
    const QJsonObject inputs = json.value(QLatin1String("inputs")).toObject();
    for (QJsonObject::const_iterator it = inputs.constBegin(); it != inputs.constEnd(); ++it) {
        const std::string name = it.key().toStdString();
        const std::string type = toStd(it.value());
        const NetworkAttribute* attribute = findAttribute(layout, name);
        if (!attribute || !attribute->linkable) {
            *error = "signature " + signature->name + " types " + name + ", which is not a port of the node";

            return false;
        }
        if (!isKernelType(type)) {
            *error = "signature " + signature->name + " gives " + name + " the unknown type " + type;

            return false;
        }
        signature->inputs[name] = type;
    }
    const QJsonObject outputs = json.value(QLatin1String("outputs")).toObject();
    for (QJsonObject::const_iterator it = outputs.constBegin(); it != outputs.constEnd(); ++it) {
        const std::string name = it.key().toStdString();
        const bool known = std::any_of(layout.outputs.begin(), layout.outputs.end(), [&name](const OutputPortDescriptor& output) { return output.name == name; });
        if (!known) {
            *error = "signature " + signature->name + " types the output " + name + ", which the node does not have";

            return false;
        }
    }
    for (const OutputPortDescriptor& layoutOutput : layout.outputs) {
        const QJsonValue type = outputs.value(QString::fromStdString(layoutOutput.name));
        if (type.isUndefined()) {
            *error = "signature " + signature->name + " does not type the output " + layoutOutput.name;

            return false;
        }
        OutputPortDescriptor output;
        output.name = layoutOutput.name;
        output.type = toStd(type);
        output.typeClass = kernelTypeClass(output.type);
        if (!isKernelType(output.type)) {
            *error = "signature " + signature->name + " gives the output " + output.name + " the unknown type " + output.type;

            return false;
        }
        signature->outputs.push_back(output);
    }

    return true;
}

// A template reads only attributes of the node, other than the Signature, and assigns every
// output of its signature.
bool
checkTemplate(const NetworkNodeLayout& layout,
              KernelSignature* signature,
              std::string* error)
{
    if (!parseKernelTemplate(signature->code, &signature->pieces, error)) {
        *error = "the code of signature " + signature->name + ": " + *error;

        return false;
    }
    std::set<std::string> assigned;
    for (const KernelTemplatePiece& piece : signature->pieces) {
        if (piece.kind == KernelTemplatePiece::Kind::Input) {
            const NetworkAttribute* attribute = findAttribute(layout, piece.text);
            if (!attribute || (piece.text == kKernelNodeParamSignature) || ((attribute->knob == NetworkKnobKind::None) && !attribute->linkable)) {
                *error = "the code of signature " + signature->name + " reads $" + kInputPrefix + piece.text + ", which is not an attribute of the node";

                return false;
            }
            signature->reads.insert(piece.text);
        } else if (piece.kind == KernelTemplatePiece::Kind::Output) {
            const bool known = std::any_of(signature->outputs.begin(), signature->outputs.end(), [&piece](const OutputPortDescriptor& output) { return output.name == piece.text; });
            if (!known) {
                *error = "the code of signature " + signature->name + " assigns $" + kOutputPrefix + piece.text + ", which is not an output of the node";

                return false;
            }
            assigned.insert(piece.text);
        }
    }
    for (const OutputPortDescriptor& output : signature->outputs) {
        if (!assigned.count(output.name)) {
            *error = "the code of signature " + signature->name + " never assigns $" + kOutputPrefix + output.name;

            return false;
        }
    }

    return true;
}

bool
readSpec(const QJsonObject& node,
         NetworkNodeLayout* layout,
         KernelNodeSpec* spec,
         std::string* error)
{
    spec->pluginId = layout->pluginId;
    if (findAttribute(*layout, kKernelNodeParamSignature)) {
        *error = std::string("the attribute name ") + kKernelNodeParamSignature + " is reserved for the Signature choice";

        return false;
    }
    const QJsonArray signatures = node.value(QLatin1String("signatures")).toArray();
    if (signatures.isEmpty()) {
        // A node without signatures has one: its layout's types.
        KernelSignature signature;
        signature.name = "default";
        signature.outputs = layout->outputs;
        spec->signatures.push_back(signature);
    }
    for (const QJsonValue& item : signatures) {
        KernelSignature signature;
        if (!readSignature(item.toObject(), *layout, &signature, error)) {
            return false;
        }
        for (const KernelSignature& other : spec->signatures) {
            if (other.name == signature.name) {
                *error = "two signatures are named " + signature.name;

                return false;
            }
        }
        spec->signatures.push_back(signature);
    }

    const QJsonValue code = node.value(QLatin1String("code"));
    const QJsonObject perSignature = code.toObject();
    if (code.isObject()) {
        for (QJsonObject::const_iterator it = perSignature.constBegin(); it != perSignature.constEnd(); ++it) {
            const std::string name = it.key().toStdString();
            const bool known = std::any_of(spec->signatures.begin(), spec->signatures.end(), [&name](const KernelSignature& signature) { return signature.name == name; });
            if (!known) {
                *error = "there is code for " + name + ", which is not a signature of the node";

                return false;
            }
        }
    } else if (!code.isString()) {
        *error = "the node has no code";

        return false;
    }
    for (KernelSignature& signature : spec->signatures) {
        const QJsonValue text = code.isObject() ? perSignature.value(QString::fromStdString(signature.name)) : code;
        if (!text.isString()) {
            *error = "signature " + signature.name + " has no code";

            return false;
        }
        signature.code = toStd(text);
        if (!checkTemplate(*layout, &signature, error)) {
            return false;
        }
    }

    const bool retypesInputs = std::any_of(spec->signatures.begin(), spec->signatures.end(), [](const KernelSignature& signature) { return !signature.inputs.empty(); });
    spec->hasAuto = retypesInputs && (spec->signatures.size() > 1);
    layout->outputs = spec->signatures.front().outputs;
    if (layout->targets.empty()) {
        layout->targets.push_back(kKernelTarget);
    }
    layout->buildEffect = &KernelNode::BuildEffect;
    if (spec->signatures.size() < 2) {
        return true;
    }

    for (const KernelSignature& signature : spec->signatures) {
        for (const OutputPortDescriptor& output : signature.outputs) {
            if (std::find(layout->possibleOutputs.begin(), layout->possibleOutputs.end(), output) == layout->possibleOutputs.end()) {
                layout->possibleOutputs.push_back(output);
            }
        }
    }

    NetworkAttribute choice;
    choice.name = kKernelNodeParamSignature;
    choice.label = shaderLabelFromScriptName(choice.name);
    choice.knob = NetworkKnobKind::Choice;
    choice.hint = spec->hasAuto ? "The types the node computes in. Auto takes the first signature the connected inputs' types match." : "The types the node computes in.";
    if (layout->pages.empty()) {
        layout->pages.push_back(kControlsPage);
    }
    choice.page = layout->pages.front();
    if (spec->hasAuto) {
        NetworkChoice entry;
        entry.id = kKernelSignatureAuto;
        entry.label = shaderChoiceLabel(entry.id);
        entry.value = entry.id;
        choice.choices.push_back(entry);
    }
    for (const KernelSignature& signature : spec->signatures) {
        NetworkChoice entry;
        entry.id = signature.name;
        entry.label = shaderChoiceLabel(signature.name);
        entry.value = signature.name;
        choice.choices.push_back(entry);
    }
    const std::string defaultName = toStd(node.value(QLatin1String("default_signature")));
    if (!defaultName.empty()) {
        const std::vector<NetworkChoice>::const_iterator it = std::find_if(choice.choices.begin(), choice.choices.end(), [&defaultName](const NetworkChoice& entry) { return entry.id == defaultName; });
        if (it == choice.choices.end()) {
            *error = "the default signature " + defaultName + " is not a signature of the node";

            return false;
        }
        choice.defaultChoice = (int)(it - choice.choices.begin());
    }
    choice.port.attribute = choice.name;
    choice.port.page = choice.page;
    layout->attributes.insert(layout->attributes.begin(), choice);

    return true;
}

// A Parametric knob has no manifest type: the code generator hands the template the name of a
// ramp parameter it registers for the node, so the Ramp node is built here.
bool
registerRampPlugin()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_KERNEL_RAMP;
    layout.label = "Ramp";
    layout.description = "Reads a curve over 0 to 1 at its position: remaps a value through a shape drawn by hand.";
    layout.category = shaderLabelFromScriptName("arithmetic");
    layout.grouping = std::string(kKernelNodeGroup) + "/" + layout.category;
    layout.targets = { kKernelTarget };
    layout.pages = { kControlsPage };
    layout.searchAliases = { "curve", "remap", "lookup", "spline" };
    layout.buildEffect = &KernelNode::BuildEffect;

    NetworkAttribute ramp;
    ramp.name = kKernelRampParamRamp;
    ramp.label = shaderLabelFromScriptName(ramp.name);
    ramp.hint = "The curve the position is read in, over 0 to 1.";
    ramp.page = kControlsPage;
    ramp.knob = NetworkKnobKind::Parametric;
    ramp.port.attribute = ramp.name;
    ramp.port.page = ramp.page;
    layout.attributes.push_back(ramp);

    NetworkAttribute position;
    position.name = kKernelRampPositionPort;
    position.label = shaderLabelFromScriptName(position.name);
    position.hint = "Where the curve is read, from 0 to 1.";
    position.page = kControlsPage;
    position.knob = NetworkKnobKind::Double;
    position.defaults = { 0. };
    position.linkable = true;
    position.port.attribute = position.name;
    position.port.page = position.page;
    position.port.type = "float";
    position.port.typeClass = kernelTypeClass(position.port.type);
    position.port.varying = true;
    layout.attributes.push_back(position);
    layout.defaultPorts = { position.name };

    OutputPortDescriptor value;
    value.name = kKernelRampValueOutput;
    value.type = "float";
    value.typeClass = kernelTypeClass(value.type);
    layout.outputs = { value };

    KernelNodeSpec spec;
    spec.pluginId = layout.pluginId;
    KernelSignature signature;
    signature.name = "default";
    signature.outputs = layout.outputs;
    signature.code = std::string("$out.") + kKernelRampValueOutput + " = chramp($in." + kKernelRampParamRamp + ", $in." + kKernelRampPositionPort + ");";
    std::string error;
    if (!checkTemplate(layout, &signature, &error)) {
        qWarning() << "The Ramp kernel node cannot be built:" << QString::fromStdString(error);

        return false;
    }
    spec.signatures.push_back(signature);
    addKernelNodeSpec(spec);
    const NetworkNodeLayout* added = NetworkNode::addLayout(layout);

    return added && NetworkNode::registerPlugin(*added);
}

bool
readResource(const QString& path,
             QByteArray* data)
{
    QFile file(path);

    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    *data = file.readAll();

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
parseKernelTemplate(const std::string& code,
                    std::vector<KernelTemplatePiece>* pieces,
                    std::string* error)
{
    const std::size_t inLength = std::char_traits<char>::length(kInputPrefix);
    const std::size_t outLength = std::char_traits<char>::length(kOutputPrefix);
    std::string text;
    std::size_t i = 0;

    while (i < code.size()) {
        if (code[i] != '$') {
            text += code[i];
            ++i;
            continue;
        }
        KernelTemplatePiece piece;
        std::size_t start = i + 1;
        if (code.compare(start, inLength, kInputPrefix) == 0) {
            piece.kind = KernelTemplatePiece::Kind::Input;
            start += inLength;
        } else if (code.compare(start, outLength, kOutputPrefix) == 0) {
            piece.kind = KernelTemplatePiece::Kind::Output;
            start += outLength;
        } else {
            *error = "the '$' at " + std::to_string(i) + " starts neither $" + kInputPrefix + "<name> nor $" + kOutputPrefix + "<name>";

            return false;
        }
        std::size_t end = start;
        if ((end < code.size()) && isNameStart(code[end])) {
            while ((end < code.size()) && isNameChar(code[end])) {
                ++end;
            }
        }
        if (end == start) {
            *error = "the placeholder at " + std::to_string(i) + " names nothing";

            return false;
        }
        if (!text.empty()) {
            KernelTemplatePiece run;
            run.text = text;
            pieces->push_back(run);
            text.clear();
        }
        piece.text = code.substr(start, end - start);
        pieces->push_back(piece);
        i = end;
    }
    if (!text.empty()) {
        KernelTemplatePiece run;
        run.text = text;
        pieces->push_back(run);
    }

    return true;
}

std::string
expandKernelTemplate(const std::vector<KernelTemplatePiece>& pieces,
                     const std::function<std::string(const std::string&)>& input,
                     const std::function<std::string(const std::string&)>& output)
{
    std::string ret;

    for (const KernelTemplatePiece& piece : pieces) {
        switch (piece.kind) {
        case KernelTemplatePiece::Kind::Text:
            ret += piece.text;
            break;
        case KernelTemplatePiece::Kind::Input:
            ret += input(piece.text);
            break;
        case KernelTemplatePiece::Kind::Output:
            ret += output(piece.text);
            break;
        }
    }

    return ret;
}

bool
parseKernelManifest(const QByteArray& manifest,
                    const QByteArray& layout,
                    std::vector<NetworkNodeLayout>* layouts,
                    std::vector<KernelNodeSpec>* specs,
                    std::string* error)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(manifest, &parseError);

    if (!document.isObject()) {
        *error = "the manifest is not a JSON object: " + parseError.errorString().toStdString();

        return false;
    }
    const QJsonObject root = document.object();
    if (toStd(root.value(QLatin1String("renderer"))) != kKernelTarget) {
        *error = std::string("the manifest's renderer is not \"") + kKernelTarget + "\"";

        return false;
    }
    std::vector<NetworkNodeLayout> built;
    if (!parseShaderManifest(manifest, layout, &built, error)) {
        return false;
    }
    const QJsonArray nodes = root.value(QLatin1String("nodes")).toArray();
    if ((std::size_t)nodes.size() != built.size()) {
        *error = "the manifest's nodes and their layouts differ in number";

        return false;
    }
    for (std::size_t i = 0; i < built.size(); ++i) {
        KernelNodeSpec spec;
        if (!readSpec(nodes[(int)i].toObject(), &built[i], &spec, error)) {
            *error = built[i].pluginId + ": " + *error;

            return false;
        }
        specs->push_back(spec);
    }
    layouts->insert(layouts->end(), built.begin(), built.end());

    return true;
}

std::shared_ptr<const KernelNodeSpec>
findKernelNodeSpec(const std::string& pluginId)
{
    SpecRegistry& registry = specRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const std::map<std::string, std::shared_ptr<const KernelNodeSpec>>::const_iterator it = registry.byId.find(pluginId);

    return (it == registry.byId.end()) ? std::shared_ptr<const KernelNodeSpec>() : it->second;
}

void
addKernelNodeSpec(const KernelNodeSpec& spec)
{
    SpecRegistry& registry = specRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);

    registry.byId[spec.pluginId] = std::make_shared<const KernelNodeSpec>(spec);
}

std::size_t
registerBuiltinKernelPlugins()
{
    static std::size_t registered = 0;
    static bool done = false;

    if (done) {
        return registered;
    }
    done = true;
    if (registerRampPlugin()) {
        ++registered;
    }
    QByteArray manifest;
    QByteArray layout;
    if (!readResource(QString::fromUtf8(":/Kernel/kernel.json"), &manifest) || !readResource(QString::fromUtf8(":/Kernel/kernel_layout.json"), &layout)) {
        qWarning() << "The kernel node manifest is missing from the build.";

        return registered;
    }
    const QJsonDocument manifestDocument = QJsonDocument::fromJson(manifest);
    const QJsonDocument layoutDocument = QJsonDocument::fromJson(layout);
    if (!manifestDocument.isObject() || !layoutDocument.isObject()) {
        qWarning() << "The kernel node manifest cannot be read.";

        return registered;
    }
    const QJsonObject root = manifestDocument.object();
    const QJsonObject nodeLayouts = layoutDocument.object().value(QLatin1String("nodes")).toObject();
    // Registering needs a node's identity only; its layout and spec are built from a manifest of
    // that node alone when the first node of it is, so that one broken node leaves the others.
    for (const QJsonValue& item : root.value(QLatin1String("nodes")).toArray()) {
        const QJsonObject node = item.toObject();
        const QString id = node.value(QLatin1String("id")).toString();
        QJsonObject single = root;
        single.insert(QLatin1String("nodes"), QJsonArray { node });
        QJsonObject singleLayout;
        QJsonObject singleNodes;
        if (nodeLayouts.contains(id)) {
            singleNodes.insert(id, nodeLayouts.value(id));
        }
        singleLayout.insert(QLatin1String("nodes"), singleNodes);
        const QByteArray nodeManifest = QJsonDocument(single).toJson(QJsonDocument::Compact);
        const QByteArray nodeLayout = QJsonDocument(singleLayout).toJson(QJsonDocument::Compact);

        NetworkNodeLayout identity;
        const std::string pluginId = toStd(node.value(QLatin1String("plugin_id")));
        identity.pluginId = pluginId.empty() ? id.toStdString() : pluginId;
        identity.label = shaderLabelFromScriptName(toStd(node.value(QLatin1String("name"))));
        identity.category = shaderLabelFromScriptName(toStd(node.value(QLatin1String("kind"))));
        identity.grouping = std::string(kKernelNodeGroup) + "/" + identity.category;
        for (const QJsonValue& target : node.value(QLatin1String("targets")).toArray()) {
            identity.targets.push_back(toStd(target));
        }
        if (identity.targets.empty()) {
            identity.targets.push_back(kKernelTarget);
        }
        NetworkNode::addLayoutBuilder(identity.pluginId, [nodeManifest, nodeLayout](NetworkNodeLayout* built, std::string* buildError) {
            std::vector<NetworkNodeLayout> layouts;
            std::vector<KernelNodeSpec> specs;
            if (!parseKernelManifest(nodeManifest, nodeLayout, &layouts, &specs, buildError)) {
                return false;
            }
            if ((layouts.size() != 1) || (specs.size() != 1)) {
                *buildError = "the node's manifest does not hold one node";

                return false;
            }
            addKernelNodeSpec(specs.front());
            *built = layouts.front();

            return true;
        });
        if (NetworkNode::registerPlugin(identity)) {
            ++registered;
        }
    }

    return registered;
}

NATRON_NAMESPACE_EXIT
