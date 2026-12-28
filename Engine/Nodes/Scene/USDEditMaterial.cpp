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

#include "USDEditMaterial.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MaterialEditAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.h"
#include "Engine/Nodes/Scene/Shaders/MaterialReader.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderBuilderSupport.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/Shaders/ShaderPlaceholder.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Plugin.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

using MaterialNetworkLoader::BaselineEntry;
using MaterialNetworkLoader::MaterialBaseline;

const char kOutputTargetPrefix[] = "<Output>.";

QString
tr(const char* text)
{
    return QCoreApplication::translate("USDEditMaterial", text);
}

USDEditMaterial::LoadHandler&
loadHandler()
{
    static USDEditMaterial::LoadHandler handler;

    return handler;
}

// The prim or property a loaded node was read from; empty for a node the user added.
std::string
sourceOf(const NodePtr& node)
{
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect.get())) {
        return mtlx->getSourcePrim();
    }
    if (const ShaderPlaceholder* placeholder = dynamic_cast<const ShaderPlaceholder*>(effect.get())) {
        return placeholder->getPrimPath();
    }
    if (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect.get())) {
        return group->getSourcePrim();
    }
    if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
        return parameter->getSourceProperty();
    }
    if (const ShaderGroupConnectorNode* connector = dynamic_cast<const ShaderGroupConnectorNode*>(effect.get())) {
        return connector->getSourceProperty();
    }

    return std::string();
}

// The prim of a loaded shader or nodegraph node, whose outputs other nodes read; empty otherwise.
std::string
outputPrimOf(const NodePtr& node)
{
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (dynamic_cast<const MtlxShaderNode*>(effect.get()) || dynamic_cast<const ShaderPlaceholder*>(effect.get()) || dynamic_cast<const ShaderGroup*>(effect.get())) {
        return sourceOf(node);
    }

    return std::string();
}

// The builder's own nodes, which a load never replaces. Its Viewer is one of them: it can't be
// deleted, so it is never an edit.
bool
isFixedNode(const NodePtr& node)
{
    const std::string id = node->getPluginID();

    return (id == PLUGINID_NATRON_SHADERSCENEINPUT) || (id == PLUGINID_NATRON_SHADEROUTPUT) || (id == PLUGINID_NATRON_INPUT) || node->isEffectViewer();
}

NodesList
activeNodes(const NodeCollectionPtr& graph,
            bool recursive)
{
    NodesList nodes;
    if (!graph) {
        return nodes;
    }
    if (recursive) {
        graph->getNodes_recursive(nodes, true);
    } else {
        for (const NodePtr& node : graph->getNodes()) {
            if (node && node->isActivated()) {
                nodes.push_back(node);
            }
        }
    }

    return nodes;
}

/**
 * @brief The stage property upstream's output outputName stands for, as a baseline source names
 * it; empty for nothing and for a node not read from the stage.
 **/
std::string
upstreamKey(const NodePtr& upstream,
            const std::string& outputName)
{
    if (!upstream) {
        return std::string();
    }
    const EffectInstancePtr effect = upstream->getEffectInstance();
    if (dynamic_cast<const ShaderParameter*>(effect.get()) || dynamic_cast<const ShaderGroupConnectorNode*>(effect.get())) {
        return sourceOf(upstream);
    }
    const std::string prim = outputPrimOf(upstream);
    if (prim.empty()) {
        return std::string();
    }
    std::string name = outputName;
    if (name.empty()) {
        const NetworkPorts* ports = networkPortsOf(effect.get());
        const OutputPortDescriptor* first = ports ? ports->findOutput(std::string()) : nullptr;
        if (first) {
            name = first->name;
        }
    }

    return name.empty() ? std::string() : prim + ".outputs:" + name;
}

// By the stage property each stands for, the output of a node of the network that reads it.
typedef std::map<std::string, std::pair<NodePtr, std::string>> UpstreamIndex;

UpstreamIndex
indexUpstreams(const NodesList& nodes)
{
    UpstreamIndex index;
    for (const NodePtr& node : nodes) {
        const EffectInstancePtr effect = node->getEffectInstance();
        if (dynamic_cast<const ShaderParameter*>(effect.get()) || dynamic_cast<const ShaderGroupInputNode*>(effect.get())) {
            const std::string property = sourceOf(node);
            if (!property.empty()) {
                index.emplace(property, std::make_pair(node, std::string()));
            }
            continue;
        }
        const std::string prim = outputPrimOf(node);
        const NetworkPorts* ports = networkPortsOf(effect.get());
        if (prim.empty() || !ports) {
            continue;
        }
        for (const OutputPortDescriptor& output : ports->getOutputPorts()) {
            index.emplace(prim + ".outputs:" + output.name, std::make_pair(node, output.name));
        }
    }

    return index;
}

// One port of a loaded node, against what the baseline says it read.
struct PortLink {
    NodePtr node;
    int inputNb = -1;
    // The port's stage property, or the Output's port behind kOutputTargetPrefix.
    std::string target;
    std::string loaded;
    NodePtr upstream;
    std::string output;
    // upstreamKey() of what the port reads.
    std::string current;

    bool isEdited() const
    {
        return (current != loaded) || (upstream && current.empty());
    }
};

// The property path of an output, split; false for any other path.
bool
splitOutputPath(const std::string& propertyPath,
                std::string* prim,
                std::string* name)
{
    const std::string::size_type dot = propertyPath.rfind(".outputs:");
    if (dot == std::string::npos) {
        return false;
    }
    *prim = propertyPath.substr(0, dot);
    *name = propertyPath.substr(dot + 9);

    return !prim->empty() && !name->empty();
}

void
addPort(const NodePtr& node,
        const NetworkPorts& ports,
        int inputNb,
        const std::string& label,
        const std::string& target,
        const BaselineEntry* entry,
        std::vector<PortLink>* links)
{
    PortLink link;
    link.node = node;
    link.inputNb = inputNb;
    link.target = target;
    link.loaded = entry ? entry->source : std::string();
    link.upstream = ShaderAuthoring::realSource(node, inputNb);
    link.output = link.upstream ? ports.getOutputForInput(label) : std::string();
    link.current = upstreamKey(link.upstream, link.output);
    links->push_back(link);
}

// Every port of nodes that the stage could connect, with what baseline says each read.
std::vector<PortLink>
scanPorts(const NodesList& nodes,
          const MaterialBaseline& baseline)
{
    std::vector<PortLink> links;
    for (const NodePtr& node : nodes) {
        const EffectInstancePtr effect = node->getEffectInstance();
        const NetworkPorts* ports = networkPortsOf(effect.get());
        const NetworkNode* network = dynamic_cast<const NetworkNode*>(effect.get());
        if (!ports || !network) {
            continue;
        }
        const std::vector<std::string> labels = ports->getPorts();
        if (node->getPluginID() == PLUGINID_NATRON_SHADEROUTPUT) {
            for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
                const int inputNb = (terminal.target == "mtlx") ? ShaderAuthoring::portInput(*network, terminal.port) : -1;
                if (inputNb < 0) {
                    continue;
                }
                const BaselineEntry* entry = baseline.findOutput(baseline.material, "mtlx:" + terminal.output);
                if (!entry) {
                    entry = baseline.findOutput(baseline.material, terminal.output);
                }
                addPort(node, *ports, inputNb, terminal.port, kOutputTargetPrefix + terminal.port, entry, &links);
            }
            continue;
        }
        if (dynamic_cast<const ShaderGroupOutputNode*>(effect.get())) {
            std::string prim;
            std::string name;
            const std::string property = sourceOf(node);
            if (labels.empty() || !splitOutputPath(property, &prim, &name)) {
                continue;
            }
            addPort(node, *ports, 0, labels.front(), property, baseline.findOutput(prim, name), &links);
            continue;
        }
        const std::string prim = outputPrimOf(node);
        if (prim.empty()) {
            continue;
        }
        for (std::size_t i = 0; i < labels.size(); ++i) {
            std::string name = labels[i];
            std::replace(name.begin(), name.end(), '.', ':');
            addPort(node, *ports, (int)i, labels[i], prim + ".inputs:" + name, baseline.findInput(prim, name), &links);
        }
    }

    return links;
}

// By stage property, the knob holding the value of each input of the nodes, as gatherEdits() reads them.
std::map<std::string, KnobIPtr>
valueKnobs(const NodesList& nodes)
{
    std::map<std::string, KnobIPtr> knobs;
    for (const NodePtr& node : nodes) {
        const EffectInstancePtr effect = node->getEffectInstance();
        if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect.get())) {
            const std::string prim = mtlx->getSourcePrim();
            const NetworkNode::AttributeKnobsPtr attributes = mtlx->getAttributeKnobs();
            if (prim.empty() || !attributes || !attributes->layout) {
                continue;
            }
            for (const NetworkAttribute& attribute : attributes->layout->attributes) {
                const KnobIPtr knob = (attribute.knob == NetworkKnobKind::None) ? KnobIPtr() : attributes->knob(attribute.name);
                if (!knob) {
                    continue;
                }
                std::string name = attribute.name;
                std::replace(name.begin(), name.end(), '.', ':');
                knobs.emplace(prim + ".inputs:" + name, knob);
            }
        } else if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
            const KnobIPtr knob = parameter->getValueKnob();
            if (knob && !parameter->getSourceProperty().empty()) {
                knobs.emplace(parameter->getSourceProperty(), knob);
            }
        } else if (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect.get())) {
            for (int i = 0; i < node->getNInputs(); ++i) {
                const ShaderGroupInputNode* connector = group->getShaderGroupInput(i);
                const KnobIPtr knob = connector ? connector->getValueKnob() : KnobIPtr();
                if (knob && !connector->getSourceProperty().empty()) {
                    knobs.emplace(connector->getSourceProperty(), knob);
                }
            }
        }
    }

    return knobs;
}

std::string
primOfProperty(const std::string& property)
{
    const std::string::size_type dot = property.rfind('.');

    return (dot == std::string::npos) ? property : property.substr(0, dot);
}

// Whether description still holds prim, as a shader, a nodegraph or the material itself.
bool
holdsPrim(const MaterialReader::MaterialDescription& description,
          const std::string& prim)
{
    if (prim.empty() || !PXR_NS::SdfPath::IsValidPathString(prim)) {
        return false;
    }
    const PXR_NS::SdfPath path(prim);

    return (path == description.material) || description.findShader(path) || description.findGraph(path);
}

void
deactivateNode(const NodePtr& node)
{
    if (node && node->isActivated()) {
        node->deactivate(NodesList(), true, false, true, false, true);
    }
}

void
activateNode(const NodePtr& node)
{
    if (node && !node->isActivated()) {
        node->activate(NodesList(), true, true);
    }
}

KnobStringBasePtr
baselineKnobOf(const NodePtr& builder)
{
    const EffectInstancePtr effect = builder ? builder->getEffectInstance() : EffectInstancePtr();

    return effect ? std::dynamic_pointer_cast<KnobStringBase>(effect->getKnobByName(kMaterialNetworkLoaderParamBaseline)) : KnobStringBasePtr();
}

void
setBaselineText(const NodePtr& builder,
                const std::string& text)
{
    const KnobStringBasePtr knob = baselineKnobOf(builder);
    if (knob && (knob->getValue() != text)) {
        ignore_result(knob->setValue(text));
    }
}

// A value edit carried to the new network: the old knob holds it.
struct CarriedValue {
    std::string property;
    KnobIPtr knob;
};

// A link edit carried to the new network. A node the user added is linked as itself; any other
// upstream by the stage property it stands for, empty for a disconnected port.
struct CarriedLink {
    std::string target;
    NodeWPtr userUpstream;
    bool user = false;
    std::string key;
    std::string output;
};

// An input of a node the user added that read a node the load replaces.
struct CarriedReader {
    NodeWPtr node;
    int inputNb = -1;
    std::string key;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

std::string
MaterialLoadReport::toString() const
{
    std::vector<std::string> lines;
    if (!message.empty()) {
        lines.push_back(message);
    }
    if (!droppedEdits.empty()) {
        lines.push_back(QCoreApplication::translate("USDEditMaterial", "These edits could not be kept:").toStdString());
        for (const std::string& edit : droppedEdits) {
            lines.push_back("  " + edit);
        }
    }
    lines.insert(lines.end(), warnings.begin(), warnings.end());
    std::string text;
    for (const std::string& line : lines) {
        if (!text.empty()) {
            text += '\n';
        }
        text += line;
    }

    return text;
}

struct MaterialLoadCommand::Implementation {
    NodeWPtr builder;
    MaterialReader::MaterialDescription description;
    bool merge = false;
    bool dropsEdits = false;
    std::vector<CarriedValue> values;
    std::vector<CarriedLink> links;
    std::vector<CarriedReader> readers;
    std::vector<CarriedReader> viewerInputs;
    std::vector<std::string> lostNodes;
    std::vector<std::string> gatherWarnings;
    std::vector<PXR_NS::SdfPath> deletedPrims;
    std::vector<NodeWPtr> replaced;
    std::vector<NodeWPtr> loaded;
    std::vector<NodeWPtr> deleted;
    std::map<std::string, NodeWPtr> loadedNodes;
    std::string oldBaseline;
    std::string newBaseline;
    MaterialLoadReport report;
    bool created = false;
    bool done = false;

    void measure(const NodeCollectionPtr& graph,
                 const PXR_NS::UsdStageRefPtr& composed);

    void create(const NodePtr& node,
                const NodeCollectionPtr& graph);

    void carryValues(const NodesList& nodes);

    void carryLinks(const NodesList& nodes,
                    const UpstreamIndex& upstreams);

    void carryReaders(const UpstreamIndex& upstreams);

    void carryViewerInputs(const UpstreamIndex& upstreams);

    void drop(const std::string& what,
              const std::string& why)
    {
        report.droppedEdits.push_back(what + ": " + why);
    }
};

void
MaterialLoadCommand::Implementation::measure(const NodeCollectionPtr& graph,
                                             const PXR_NS::UsdStageRefPtr& composed)
{
    const NodePtr node = builder.lock();
    MaterialBaseline baseline;
    const KnobStringBasePtr baselineKnob = baselineKnobOf(node);
    oldBaseline = baselineKnob ? baselineKnob->getValue() : std::string();
    if (!MaterialBaseline::fromString(oldBaseline, &baseline)) {
        baseline = MaterialBaseline();
    }

    std::set<const Node*> replacedSet;
    std::vector<NodePtr> userNodes;
    std::vector<NodePtr> viewers;
    for (const NodePtr& top : activeNodes(graph, false)) {
        if (top->isEffectViewer()) {
            viewers.push_back(top);
        }
        if (isFixedNode(top)) {
            continue;
        }
        if (merge && sourceOf(top).empty()) {
            userNodes.push_back(top);
            continue;
        }
        if (!merge && sourceOf(top).empty()) {
            dropsEdits = true;
        }
        replaced.push_back(top);
        replacedSet.insert(top.get());
    }
    for (const NodePtr& viewer : viewers) {
        for (int i = 0; i < viewer->getNInputs(); ++i) {
            const NodePtr input = viewer->getInput(i);
            if (input && replacedSet.count(input.get())) {
                viewerInputs.push_back(CarriedReader { viewer, i, upstreamKey(input, std::string()) });
            }
        }
    }

    const MaterialEditAuthoring::MaterialEdits edits = MaterialEditAuthoring::gatherEdits(node, baseline, composed, SceneLayerEdit());
    // Measured without the stage too, which would skip the edits of prims it no longer holds:
    // those are the edits this load drops, and the report has to name them.
    const MaterialEditAuthoring::MaterialEdits allValues = composed ? MaterialEditAuthoring::gatherEdits(node, baseline, PXR_NS::UsdStageRefPtr(), SceneLayerEdit()) : edits;
    const NodesList everything = activeNodes(graph, true);
    const std::vector<PortLink> ports = scanPorts(everything, baseline);
    const bool linksEdited = std::any_of(ports.begin(), ports.end(), [](const PortLink& link) { return link.isEdited(); });
    if (!merge) {
        dropsEdits = dropsEdits || !allValues.values.empty() || !allValues.deactivated.empty() || linksEdited;

        return;
    }
    gatherWarnings = edits.warnings;
    deletedPrims = allValues.deactivated;

    const std::map<std::string, KnobIPtr> knobs = valueKnobs(everything);
    for (const MaterialEditAuthoring::ValueEdit& edit : allValues.values) {
        const std::string property = edit.prim.AppendProperty(edit.name).GetString();
        const std::map<std::string, KnobIPtr>::const_iterator found = knobs.find(property);
        if (found != knobs.end()) {
            values.push_back(CarriedValue { property, found->second });
        }
    }

    for (const PortLink& port : ports) {
        if (!port.isEdited()) {
            continue;
        }
        CarriedLink link;
        link.target = port.target;
        link.user = port.upstream && port.current.empty();
        link.userUpstream = link.user ? port.upstream : NodePtr();
        link.key = port.current;
        link.output = port.output;
        links.push_back(link);
    }

    for (const NodePtr& user : userNodes) {
        const NetworkPorts* ports = networkPortsOf(user->getEffectInstance().get());
        const std::vector<std::string> labels = ports ? ports->getPorts() : std::vector<std::string>();
        for (int i = 0; i < user->getNInputs(); ++i) {
            const NodePtr input = user->getInput(i);
            if (!input || !replacedSet.count(input.get())) {
                continue;
            }
            const std::string output = (ports && (i < (int)labels.size())) ? ports->getOutputForInput(labels[i]) : std::string();
            CarriedReader reader;
            reader.node = user;
            reader.inputNb = i;
            reader.key = upstreamKey(input, output);
            readers.push_back(reader);
        }
    }

    // Nodes the user put inside a nodegraph go with the Group the load replaces.
    for (const NodePtr& top : activeNodes(graph, false)) {
        if (!replacedSet.count(top.get())) {
            continue;
        }
        const NodeCollectionPtr inner = std::dynamic_pointer_cast<NodeCollection>(top->getEffectInstance());
        for (const NodePtr& child : activeNodes(inner, true)) {
            if (sourceOf(child).empty() && (child->getPluginID() != PLUGINID_NATRON_DOT) && !child->isEffectViewer()) {
                lostNodes.push_back(child->getFullyQualifiedName());
            }
        }
    }
} // MaterialLoadCommand::Implementation::measure

void
MaterialLoadCommand::Implementation::carryViewerInputs(const UpstreamIndex& upstreams)
{
    for (const CarriedReader& input : viewerInputs) {
        const NodePtr viewer = input.node.lock();
        if (!viewer || !viewer->isActivated()) {
            continue;
        }
        const UpstreamIndex::const_iterator source = input.key.empty() ? upstreams.end() : upstreams.find(input.key);
        if (source != upstreams.end()) {
            ignore_result(viewer->replaceInput(source->second.first, input.inputNb));
        }
    }
    viewerInputs.clear();
}

void
MaterialLoadCommand::Implementation::carryValues(const NodesList& nodes)
{
    const std::map<std::string, KnobIPtr> knobs = valueKnobs(nodes);
    for (const CarriedValue& value : values) {
        const std::map<std::string, KnobIPtr>::const_iterator found = knobs.find(value.property);
        if (found == knobs.end()) {
            const std::string prim = primOfProperty(value.property);
            drop(value.property, holdsPrim(description, prim) ? tr("the input is no longer on %1.").arg(QString::fromStdString(prim)).toStdString() : tr("%1 is no longer in the material.").arg(QString::fromStdString(prim)).toStdString());
            continue;
        }
        const KnobIPtr& knob = found->second;
        if ((knob->typeName() != value.knob->typeName()) || (knob->getDimension() != value.knob->getDimension())) {
            drop(value.property, tr("the input changed type.").toStdString());
            continue;
        }
        knob->cloneAndUpdateGui(value.knob.get());
    }
}

void
MaterialLoadCommand::Implementation::carryLinks(const NodesList& nodes,
                                                const UpstreamIndex& upstreams)
{
    MaterialBaseline baseline;
    ignore_result(MaterialBaseline::fromString(newBaseline, &baseline));
    std::map<std::string, PortLink> ports;
    for (const PortLink& port : scanPorts(nodes, baseline)) {
        ports.emplace(port.target, port);
    }
    for (const CarriedLink& link : links) {
        const std::string what = (link.target.compare(0, sizeof(kOutputTargetPrefix) - 1, kOutputTargetPrefix) == 0) ? tr("Output %1").arg(QString::fromStdString(link.target.substr(sizeof(kOutputTargetPrefix) - 1))).toStdString() : link.target;
        const std::map<std::string, PortLink>::const_iterator port = ports.find(link.target);
        if (port == ports.end()) {
            const std::string prim = primOfProperty(link.target);
            drop(what, holdsPrim(description, prim) ? tr("the input is no longer on %1.").arg(QString::fromStdString(prim)).toStdString() : tr("%1 is no longer in the material.").arg(QString::fromStdString(prim)).toStdString());
            continue;
        }
        NodePtr upstream;
        std::string output;
        if (link.user) {
            upstream = link.userUpstream.lock();
            output = link.output;
            if (!upstream || !upstream->isActivated() || (upstream->getGroup() != port->second.node->getGroup())) {
                drop(what, tr("the node it read is gone.").toStdString());
                continue;
            }
            if ((port->second.upstream == upstream) && (port->second.output == output)) {
                continue;
            }
        } else if (port->second.current == link.key) {
            continue;
        } else if (!link.key.empty()) {
            const UpstreamIndex::const_iterator source = upstreams.find(link.key);
            if (source == upstreams.end()) {
                drop(what, tr("%1, which it read, is no longer in the material.").arg(QString::fromStdString(link.key)).toStdString());
                continue;
            }
            upstream = source->second.first;
            output = source->second.second;
            if (upstream->getGroup() != port->second.node->getGroup()) {
                drop(what, tr("%1, which it read, is now in another nodegraph.").arg(QString::fromStdString(link.key)).toStdString());
                continue;
            }
        }
        NetworkPorts* networkPorts = networkPortsOf(port->second.node);
        std::string reason;
        if (!networkPorts || !networkPorts->connectPort(port->second.inputNb, upstream, output, &reason)) {
            drop(what, reason.empty() ? tr("it could not be connected again.").toStdString() : reason);
        }
    }
}

void
MaterialLoadCommand::Implementation::carryReaders(const UpstreamIndex& upstreams)
{
    for (const CarriedReader& reader : readers) {
        const NodePtr node = reader.node.lock();
        if (!node || !node->isActivated()) {
            continue;
        }
        const std::string what = node->getScriptName_mt_safe() + " " + node->getInputLabel(reader.inputNb);
        const UpstreamIndex::const_iterator source = reader.key.empty() ? upstreams.end() : upstreams.find(reader.key);
        if (source == upstreams.end()) {
            drop(what, tr("what it read is no longer in the material.").toStdString());
            continue;
        }
        NetworkPorts* ports = networkPortsOf(node);
        std::string reason;
        const bool connected = ports ? ports->connectPort(reader.inputNb, source->second.first, source->second.second, &reason) : node->replaceInput(source->second.first, reader.inputNb);
        if (!connected) {
            drop(what, reason.empty() ? tr("it could not be connected again.").toStdString() : reason);
        }
    }
}

void
MaterialLoadCommand::Implementation::create(const NodePtr& node,
                                            const NodeCollectionPtr& graph)
{
    for (const NodeWPtr& weak : replaced) {
        deactivateNode(weak.lock());
    }
    const MaterialNetworkLoader::LoadResult result = MaterialNetworkLoader::loadMaterialNetwork(description, node);
    for (const NodePtr& made : result.created) {
        if (made && (made->getGroup() == graph)) {
            loaded.push_back(made);
        }
    }
    report.warnings.insert(report.warnings.end(), result.warnings.begin(), result.warnings.end());
    if (!result.loaded) {
        for (const NodeWPtr& weak : loaded) {
            deactivateNode(weak.lock());
        }
        for (const NodeWPtr& weak : replaced) {
            activateNode(weak.lock());
        }
        setBaselineText(node, oldBaseline);
        report.loaded = false;
        report.message = tr("%1 could not be loaded.").arg(QString::fromStdString(description.material.GetString())).toStdString();

        return;
    }
    for (const std::pair<const std::string, NodePtr>& entry : result.nodes) {
        loadedNodes.emplace(entry.first, entry.second);
    }
    newBaseline = result.baseline.toString();
    setBaselineText(node, newBaseline);
    for (const PXR_NS::SdfPath& prim : deletedPrims) {
        const std::map<std::string, NodePtr>::const_iterator found = result.nodes.find(prim.GetString());
        if ((found != result.nodes.end()) && found->second) {
            deactivateNode(found->second);
            deleted.push_back(found->second);
        }
    }
    deletedPrims.clear();

    const NodesList nodes = activeNodes(graph, true);
    const UpstreamIndex upstreams = indexUpstreams(nodes);
    carryValues(nodes);
    carryLinks(nodes, upstreams);
    carryReaders(upstreams);
    carryViewerInputs(upstreams);
    for (const std::string& lost : lostNodes) {
        drop(lost, tr("the node was inside a nodegraph that was loaded again.").toStdString());
    }
    report.warnings.insert(report.warnings.end(), gatherWarnings.begin(), gatherWarnings.end());
    values.clear();
    links.clear();
    readers.clear();
    report.loaded = true;
    report.message = tr("Loaded %1.").arg(QString::fromStdString(description.material.GetString())).toStdString();
    done = true;
} // MaterialLoadCommand::Implementation::create

MaterialLoadCommand::MaterialLoadCommand(const NodePtr& builder,
                                         const MaterialReader::MaterialDescription& description,
                                         const PXR_NS::UsdStageRefPtr& composed,
                                         bool merge)
    : UndoCommand(tr("Load Material").toStdString())
    , _imp(new Implementation())
{
    _imp->builder = builder;
    _imp->description = description;
    _imp->merge = merge;
    const NodeCollectionPtr graph = builder ? std::dynamic_pointer_cast<NodeCollection>(builder->getEffectInstance()) : NodeCollectionPtr();
    if (graph) {
        _imp->measure(graph, composed);
    }
}

MaterialLoadCommand::~MaterialLoadCommand()
{
    // Whichever network is out of the graph can no longer come back.
    std::vector<NodeWPtr> gone = _imp->done ? _imp->replaced : _imp->loaded;
    if (_imp->done) {
        gone.insert(gone.end(), _imp->deleted.begin(), _imp->deleted.end());
    }
    for (const NodeWPtr& weak : gone) {
        const NodePtr node = weak.lock();
        if (node && !node->isActivated()) {
            node->destroyNode(false, false);
        }
    }
}

bool
MaterialLoadCommand::dropsEdits() const
{
    return _imp->dropsEdits;
}

const MaterialLoadReport&
MaterialLoadCommand::getReport() const
{
    return _imp->report;
}

std::map<std::string, NodePtr>
MaterialLoadCommand::getLoadedNodes() const
{
    std::map<std::string, NodePtr> nodes;
    for (const std::pair<const std::string, NodeWPtr>& entry : _imp->loadedNodes) {
        nodes.emplace(entry.first, entry.second.lock());
    }

    return nodes;
}

void
MaterialLoadCommand::redo()
{
    const NodePtr node = _imp->builder.lock();
    const NodeCollectionPtr graph = node ? std::dynamic_pointer_cast<NodeCollection>(node->getEffectInstance()) : NodeCollectionPtr();
    if (!graph || _imp->done) {
        return;
    }
    Node::InputEditBatch batch(node->getApp());
    if (!_imp->created) {
        _imp->created = true;
        _imp->create(node, graph);

        return;
    }
    if (!_imp->report.loaded) {
        return;
    }
    for (const NodeWPtr& weak : _imp->replaced) {
        deactivateNode(weak.lock());
    }
    for (const NodeWPtr& weak : _imp->loaded) {
        activateNode(weak.lock());
    }
    // Activating a Group activates every node inside it, those the user had deleted included.
    for (const NodeWPtr& weak : _imp->deleted) {
        deactivateNode(weak.lock());
    }
    setBaselineText(node, _imp->newBaseline);
    _imp->done = true;
}

void
MaterialLoadCommand::undo()
{
    const NodePtr node = _imp->builder.lock();
    if (!node || !_imp->done) {
        return;
    }
    Node::InputEditBatch batch(node->getApp());
    for (const NodeWPtr& weak : _imp->loaded) {
        deactivateNode(weak.lock());
    }
    for (const NodeWPtr& weak : _imp->replaced) {
        activateNode(weak.lock());
    }
    setBaselineText(node, _imp->oldBaseline);
    _imp->done = false;
}

USDEditMaterial::USDEditMaterial(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
{
}

std::vector<std::string>
USDEditMaterial::builderTargets()
{
    return USDMaterialBuilder::builderTargets();
}

void
USDEditMaterial::describePlugin(Plugin* plugin)
{
    if (!plugin) {
        return;
    }
    plugin->setFirstInputDataKind(true, eDataKindScene);
    plugin->setInputDataKinds({ eDataKindScene, eDataKindImage });
    plugin->setOutputDataKind(eDataKindScene);
    plugin->setPrimPathKnob(kUSDEditMaterialParamMaterialPath, false);
}

USDEditMaterial::~USDEditMaterial()
{
}

std::string
USDEditMaterial::getPluginDescription() const
{
    return "Edits a material already in the scene as a network of shader nodes. Pick the material "
           "with Material Path, then dive into the node to change its shaders. Only what is "
           "changed is written back, at the material's own path, so the prims it is assigned to "
           "keep it. With nothing changed, or no material at Material Path, the scene passes "
           "through as it came in.";
}

void
USDEditMaterial::getPluginGrouping(std::list<std::string>* grouping) const
{
    const QStringList levels = QString::fromUtf8(PLUGIN_GROUP_USD_MATERIALS).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& level : levels) {
        grouping->push_back(level.toStdString());
    }
}

DataKindEnum
USDEditMaterial::getInputDataKind(int inputNb) const
{
    const NodePtr input = getGroupInputNode(inputNb);
    const EffectInstancePtr effect = input ? input->getEffectInstance() : EffectInstancePtr();

    return dynamic_cast<const ShaderSceneInputNode*>(effect.get()) ? eDataKindScene : eDataKindImage;
}

void
USDEditMaterial::initializeKnobs()
{
    NodeGroup::initializeKnobs();

    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Controls"));

    KnobStringPtr materialPath = AppManager::createKnob<KnobString>(this, tr("Material Path"));
    materialPath->setName(kUSDEditMaterialParamMaterialPath);
    materialPath->setHintToolTip(tr("The material in the scene to edit, such as /materials/Metal. The edited material "
                                    "keeps this path. Empty, or a path holding no material, passes the scene through."));
    materialPath->setAnimationEnabled(false);
    materialPath->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(materialPath);
    _materialPath = materialPath;

    KnobButtonPtr load = AppManager::createKnob<KnobButton>(this, tr("Load"));
    load->setName(kUSDEditMaterialParamLoad);
    load->setHintToolTip(tr("Builds the network of the material at Material Path from the input scene, as the "
                            "viewer has it loaded. Loading the same material again keeps your edits and takes "
                            "everything else from the scene as it is now; edits whose shader is gone are listed. "
                            "The knobs show what was loaded until Load is pressed again."));
    load->setEvaluateOnChange(false);
    page->addKnob(load);
    _load = load;

    KnobButtonPtr reset = AppManager::createKnob<KnobButton>(this, tr("Reset To Scene"));
    reset->setName(kUSDEditMaterialParamResetToScene);
    reset->setHintToolTip(tr("Replaces the whole network with the material as the input scene has it now, "
                             "dropping every edit made since it was loaded. Asks first when there are edits."));
    reset->setEvaluateOnChange(false);
    page->addKnob(reset);
    _resetToScene = reset;

    // Write-back compares the network against what was read, so the record outlives the session;
    // it describes the network, not what it renders.
    KnobStringPtr baseline = AppManager::createKnob<KnobString>(this, tr("Material Baseline"));
    baseline->setName(kMaterialNetworkLoaderParamBaseline);
    baseline->setAnimationEnabled(false);
    baseline->setEvaluateOnChange(false);
    baseline->setSecret(true);
    baseline->setHashExempt(true);
    page->addKnob(baseline);

    _rendererCheck.createKnobs(this, page);
}

bool
USDEditMaterial::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread)
{
    const KnobButtonPtr load = _load.lock();
    const KnobButtonPtr reset = _resetToScene.lock();
    const bool isLoad = load && (k == load.get());
    const bool isReset = reset && (k == reset.get());
    if (isLoad || isReset) {
        const LoadHandler& handler = loadHandler();
        if (handler) {
            handler(getNode(), isReset);
        } else {
            ignore_result(loadMaterial(false, isReset));
        }

        return true;
    }
    if (_rendererCheck.isCheckKnob(k)) {
        ignore_result(refreshRendererCheck());

        return true;
    }

    return NetworkBuilder::knobChanged(k, reason, view, time, originatedFromMainThread);
}

void
USDEditMaterial::onNetworkEdited()
{
    _rendererCheck.scheduleRefresh(*this);
}

void
USDEditMaterial::onKnobsLoaded()
{
    NetworkBuilder::onKnobsLoaded();
    _rendererCheck.scheduleRefresh(*this);
}

std::vector<RendererSupport::UnsupportedNode>
USDEditMaterial::refreshRendererCheck()
{
    return _rendererCheck.refresh(*this);
}

void
USDEditMaterial::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    if (!graph || (getNInputs() > 0) || getResultNode()) {
        return;
    }
    const auto create = [this, &graph](const std::string& pluginId, const std::string& name) {
        CreateNodeArgs args(pluginId, graph);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        if (!name.empty()) {
            args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
        }

        return getApp()->createNode(args);
    };
    const NodePtr scene = create(PLUGINID_NATRON_SHADERSCENEINPUT, "Scene");
    const NodePtr output = create(PLUGINID_NATRON_SHADEROUTPUT, std::string());
    if (!scene || !output) {
        return;
    }
    // Without a GUI the nodes have no size, so a typical one keeps them apart.
    double width = 0.;
    double height = 0.;
    scene->getSize(&width, &height);
    scene->setPosition(0., 0.);
    output->setPosition(std::max(width, 120.) * 6., 0.);
    ignore_result(createGraphViewer(output));
}

void
USDEditMaterial::setLoadHandler(const LoadHandler& handler)
{
    loadHandler() = handler;
}

std::string
USDEditMaterial::getMaterialPathValue() const
{
    const KnobStringPtr knob = _materialPath.lock();

    return knob ? QString::fromStdString(knob->getValue()).trimmed().toStdString() : std::string();
}

std::string
USDEditMaterial::getLoadRefusal(const MaterialReader::MaterialDescription& description)
{
    std::string refusal;
    const auto add = [&refusal](const std::string& message) {
        if (!refusal.empty()) {
            refusal += '\n';
        }
        refusal += message;
    };
    if (!description.read) {
        for (const MaterialReader::Problem& problem : description.problems) {
            add(problem.message);
        }
        if (refusal.empty()) {
            add(tr("%1 could not be read.").arg(QString::fromStdString(description.material.GetString())).toStdString());
        }

        return refusal;
    }
    for (const MaterialReader::Problem& problem : description.problems) {
        if (problem.kind == MaterialReader::eProblemKindNoMaterialXNetwork) {
            add(problem.message);
        }
    }
    if (refusal.empty() && description.terminals.empty()) {
        add(tr("%1 has no MaterialX network.").arg(QString::fromStdString(description.material.GetString())).toStdString());
    }

    return refusal;
}

std::shared_ptr<MaterialLoadCommand>
USDEditMaterial::prepareMaterialLoad(const MaterialReader::MaterialDescription& description,
                                     const PXR_NS::UsdStageRefPtr& composed,
                                     bool replaceEdits,
                                     MaterialLoadReport* report,
                                     bool reset)
{
    *report = MaterialLoadReport();
    report->message = getLoadRefusal(description);
    if (!report->message.empty()) {
        return std::shared_ptr<MaterialLoadCommand>();
    }
    const KnobStringBasePtr baselineKnob = baselineKnobOf(getNode());
    MaterialNetworkLoader::MaterialBaseline baseline;
    const bool hasBaseline = baselineKnob && MaterialNetworkLoader::MaterialBaseline::fromString(baselineKnob->getValue(), &baseline) && !baseline.material.empty();
    const bool merge = !reset && hasBaseline && (baseline.material == description.material.GetString());
    std::shared_ptr<MaterialLoadCommand> command = std::make_shared<MaterialLoadCommand>(getNode(), description, composed, merge);
    if (command->dropsEdits() && !replaceEdits) {
        report->needsConfirmation = true;
        report->message = reset ? tr("Resetting %1 to the scene drops the edits of its network.").arg(QString::fromStdString(description.material.GetString())).toStdString() : hasBaseline ? tr("Loading %1 replaces the network of %2, and its edits are lost.").arg(QString::fromStdString(description.material.GetString())).arg(QString::fromStdString(baseline.material)).toStdString()
                                                                                                                                                                                            : tr("Loading %1 replaces the nodes already in the network.").arg(QString::fromStdString(description.material.GetString())).toStdString();

        return std::shared_ptr<MaterialLoadCommand>();
    }

    return command;
}

MaterialLoadReport
USDEditMaterial::loadMaterialFrom(const MaterialReader::MaterialDescription& description,
                                  const PXR_NS::UsdStageRefPtr& composed,
                                  bool replaceEdits)
{
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> command = prepareMaterialLoad(description, composed, replaceEdits, &report);

    return commitMaterialLoad(command, report);
}

MaterialLoadReport
USDEditMaterial::commitMaterialLoad(const std::shared_ptr<MaterialLoadCommand>& command,
                                    const MaterialLoadReport& refused,
                                    const PushUndoFunc& push)
{
    MaterialLoadReport report = refused;
    if (command) {
        if (push) {
            push(command);
        } else {
            getNode()->pushUndoCommand(command);
        }
        report = command->getReport();
    }
    _lastLoadReport = report.toString();

    return report;
}

std::shared_ptr<MaterialLoadCommand>
USDEditMaterial::prepareMaterialLoadFromInput(bool replaceEdits,
                                              MaterialLoadReport* report,
                                              bool reset)
{
    *report = MaterialLoadReport();
    const auto refuse = [report](const std::string& message) {
        report->message = message;

        return std::shared_ptr<MaterialLoadCommand>();
    };
    const NodePtr input = getNode()->getInput(kUSDEditMaterialInputScene);
    const EffectInstancePtr effect = input ? input->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        return refuse(tr("The Scene input is not connected.").toStdString());
    }
    const AppInstancePtr app = getApp();
    const TimeLinePtr timeline = app ? app->getTimeLine() : TimeLinePtr();
    const double time = timeline ? (double)timeline->currentFrame() : 0.;
    // An id of its own keeps a load from evicting the layers memoized for renders and viewers.
    static const U64 contextId = SceneEvaluationContext::makeId();
    const SceneLoadSetPtr loadSet = std::make_shared<const SceneLoadSet>(SceneLoadSet::none());
    const std::string materialPath = getMaterialPathValue();
    // Composing can load a USD plugin, whose Python module import needs the GIL while it holds the
    // registry lock; a Python caller holding the GIL would then deadlock against it.
    std::optional<PythonUnlockedWhileWaiting> unlocked;
    unlocked.emplace();
    ScenePayload payload;
    std::string error;
    const EffectInstance::RenderRoIRetCode code = effect->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0), SceneEvaluationContext(contextId, loadSet)), &payload, &error);
    if (code != EffectInstance::eRenderRoIRetCodeOk) {
        return refuse(error.empty() ? tr("The Scene input could not be evaluated.").toStdString() : error);
    }
    std::shared_ptr<MaterialLoadCommand> command;
    {
        // The lease is given back before the nodes are built: it reads the stage under the scene
        // write barrier, which building must not hold.
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, loadSet, &error);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            return refuse(error.empty() ? tr("USD could not compose the input scene.").toStdString() : error);
        }
        const MaterialReader::MaterialDescription description = MaterialReader::readMaterial(stage, materialPath);
        // Measuring walks the node graph, which a Python thread could change without the GIL. The
        // read above loaded the plugins of these prims, and a writer waiting on the lease releases
        // the GIL, so taking it back here cannot deadlock.
        unlocked.reset();
        command = prepareMaterialLoad(description, stage, replaceEdits, report, reset);
    }

    return command;
}

MaterialLoadReport
USDEditMaterial::loadMaterial(bool replaceEdits,
                              bool reset)
{
    MaterialLoadReport report;
    const std::shared_ptr<MaterialLoadCommand> command = prepareMaterialLoadFromInput(replaceEdits, &report, reset);

    return commitMaterialLoad(command, report);
}

std::string
USDEditMaterial::getLastLoadReport() const
{
    return _lastLoadReport;
}

StatusEnum
USDEditMaterial::getPreferredMetadataAt(double /*time*/,
                                        ViewIdx /*view*/,
                                        NodeMetadata& metadata)
{
    ShaderBuilderSupport::addNetworkFrameVarying(*this, metadata);

    return eStatusOK;
}

namespace {

std::string
materialPathChangedWarning(const std::string& current,
                           const std::string& loaded)
{
    return "Material Path is " + (current.empty() ? std::string("empty") : current) + " but the edits still target the loaded material " + loaded + ": Load to switch.";
}

std::vector<std::string>
mergedWarnings(std::vector<std::string> first,
               const std::vector<std::string>& more)
{
    for (const std::string& warning : more) {
        if (std::find(first.begin(), first.end(), warning) == first.end()) {
            first.push_back(warning);
        }
    }

    return first;
}

// A warning naming the renderers whose own terminal outputs on material hide MaterialX edits, unless
// the user edited that terminal; empty when there are none.
std::string
shadowedByNativeOutputs(const PXR_NS::UsdPrim& material,
                        const MaterialEditAuthoring::MaterialEdits& edits)
{
    std::set<std::string> renderers;
    for (const PXR_NS::UsdShadeOutput& output : PXR_NS::UsdShadeMaterial(material).GetOutputs()) {
        const std::string name = output.GetBaseName().GetString();
        const std::size_t colon = name.find(':');
        if ((colon == std::string::npos) || (colon == 0)) {
            continue;
        }
        const std::string renderer = name.substr(0, colon);
        if ((renderer != "mtlx") && !output.GetConnectedSources().empty()) {
            renderers.insert(renderer);
        }
    }
    std::string names;
    int count = 0;
    for (const std::string& renderer : renderers) {
        const std::string prefix = "outputs:" + renderer + ":";
        const bool edited = std::any_of(edits.links.begin(), edits.links.end(), [&](const MaterialEditAuthoring::LinkEdit& link) {
            return (link.prim == material.GetPath()) && (link.name.GetString().compare(0, prefix.size(), prefix) == 0);
        });
        if (!edited) {
            names += (names.empty() ? std::string() : std::string(", ")) + renderer;
            ++count;
        }
    }
    if (names.empty()) {
        return std::string();
    }

    return material.GetPath().GetString() + " also has an output for " + names + ", which " + (count == 1 ? "uses" : "use") + " it and will not show the MaterialX edits.";
}
} // namespace

StatusEnum
USDEditMaterial::renderScene(const SceneRenderActionArgs& args,
                             ScenePayload* outputScene,
                             std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(kUSDEditMaterialInputScene);

    // Taken before any knob is read, so that an edit landing during the reads moves the key the
    // layer is emitted under past this one and the values read are not memoized under it.
    SceneLayerMemo::Key layerKey;
    if (!SceneLayerEmitter::getKey(*this, SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }

    const KnobStringPtr pathKnob = _materialPath.lock();
    const std::string materialPath = pathKnob ? QString::fromStdString(pathKnob->getValue()).trimmed().toStdString() : std::string();
    const KnobStringBasePtr baselineKnob = std::dynamic_pointer_cast<KnobStringBase>(getKnobByName(kMaterialNetworkLoaderParamBaseline));
    MaterialNetworkLoader::MaterialBaseline baseline;
    const bool loaded = baselineKnob && MaterialNetworkLoader::MaterialBaseline::fromString(baselineKnob->getValue(), &baseline) && !baseline.material.empty();
    std::vector<std::string> warnings;
    const auto passThrough = [this, &upstream, outputScene, &warnings]() {
        *outputScene = upstream;
        ShaderBuilderSupport::showWarnings(*this, warnings);

        return eStatusOK;
    };
    if (!loaded) {
        return passThrough();
    }
    if (materialPath != baseline.material) {
        warnings.push_back(materialPathChangedWarning(materialPath, baseline.material));
    }
    if (upstream.isEmpty() || !PXR_NS::SdfPath::IsValidPathString(baseline.material)) {
        return passThrough();
    }
    const PXR_NS::SdfPath path(baseline.material);
    if (!path.IsAbsolutePath() || !path.IsPrimPath()) {
        return passThrough();
    }

    // The images fed to the Image inputs, by identity and hash without rendering them: an upstream
    // image edit re-authors this layer and no other.
    ShaderAuthoring::InputTextures textures;
    ContentHasher facts;
    ShaderBuilderSupport::gatherInputTextures(*this, &textures, &facts);
    MaterialEditAuthoring::MaterialEdits edits;
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(upstream, args.getInputContext(kUSDEditMaterialInputScene).loadSet, errorMessage);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        const PXR_NS::UsdPrim materialPrim = stage->GetPrimAtPath(path);
        if (!PXR_NS::UsdShadeMaterial(materialPrim)) {
            warnings.push_back(path.GetString() + " is no longer a material on the input scene: nothing is written.");

            return passThrough();
        }
        if (materialPrim.IsInstanceProxy()) {
            warnings.push_back(path.GetString() + " is now inside an instance, where it cannot be edited: nothing is written.");

            return passThrough();
        }
        SceneLayerEdit sampling;
        sampling.upstream = upstream;
        sampling.firstFrame = layerKey.firstFrame;
        sampling.lastFrame = layerKey.lastFrame;
        sampling.framesPerSecond = layerKey.framesPerSecond;
        edits = MaterialEditAuthoring::gatherEdits(getNode(), baseline, stage, sampling, textures);
        warnings = mergedWarnings(warnings, edits.warnings);
        if (!edits.isEmpty()) {
            const std::string shadowed = shadowedByNativeOutputs(materialPrim, edits);
            if (!shadowed.empty()) {
                warnings.push_back(shadowed);
            }
        }
    }

    facts.appendString(baseline.material);
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    edits.appendFacts(&facts);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = edits.isAnimated();
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    const SceneLayerMemo::AuthorFunc author = [&edits](const SceneLayerEdit& edit, std::string* error) {
        const PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);

        return stage && MaterialEditAuthoring::authorEdits(edits, stage, edit, error);
    };
    if (!_sceneLayer.emitLayer(*this, upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    // Repeated here because a consumer's prepare() warns once, and this clears messages.
    ShaderBuilderSupport::appendLiveTextureWarnings(textures, args.time, &warnings);
    ShaderBuilderSupport::showWarnings(*this, warnings);

    return eStatusOK;
} // USDEditMaterial::renderScene

ShaderSceneInputNode::ShaderSceneInputNode(NodePtr node)
    : NetworkNode(node)
{
}

void
registerShaderSceneInputPlugin()
{
    static bool done = false;

    if (done) {
        return;
    }
    done = true;
    NetworkNodeLayout layout;
    layout.pluginId = PLUGINID_NATRON_SHADERSCENEINPUT;
    layout.label = "Scene";
    layout.description = "The scene the material is edited in, on the node's first input. The material "
                         "the node edits is read from it, and the edited material goes back into it.";
    layout.grouping = "Shader";
    layout.targets = USDEditMaterial::builderTargets();
    layout.graphInput = true;
    layout.unlisted = true;
    layout.buildEffect = &ShaderSceneInputNode::BuildEffect;
    const NetworkNodeLayout* added = NetworkNode::addLayout(layout);
    if (added) {
        (void)NetworkNode::registerPlugin(*added);
    }
}

NATRON_NAMESPACE_EXIT
