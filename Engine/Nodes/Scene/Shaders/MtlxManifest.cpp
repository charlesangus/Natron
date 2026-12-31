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

#include "MtlxManifest.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <utility>

#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

namespace mx = MaterialX;

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kControlsPage = "Controls";

struct MtlxNodeEntry {
    std::string node;
    std::string nodeGroup;
    // Keeps the nodedefs' document alive: an element only points weakly at its document.
    mx::DocumentPtr document;
    std::vector<mx::NodeDefPtr> nodeDefs;
    bool built = false;
    std::vector<MtlxNodeVariant> variants;
};

// Never held while calling into NetworkNode: findLayout() runs a layout builder, which reads this
// registry, under NetworkNode's own lock.
struct MtlxRegistry {
    std::mutex mutex;
    std::map<std::string, MtlxNodeEntry> entries;
};

MtlxRegistry&
mtlxRegistry()
{
    static MtlxRegistry registry;

    return registry;
}

std::string
trimmed(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t\n\r");
    if (first == std::string::npos) {
        return std::string();
    }
    const std::size_t last = text.find_last_not_of(" \t\n\r");

    return text.substr(first, last - first + 1);
}

std::vector<std::string>
splitList(const std::string& text,
          char separator)
{
    std::vector<std::string> ret;

    if (trimmed(text).empty()) {
        return ret;
    }
    std::size_t start = 0;
    for (;;) {
        const std::size_t end = text.find(separator, start);
        ret.push_back(trimmed(text.substr(start, (end == std::string::npos) ? std::string::npos : end - start)));
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }

    return ret;
}

std::vector<double>
numbersOf(const std::string& text)
{
    std::vector<double> ret;

    for (const std::string& item : splitList(text, ',')) {
        ret.push_back(std::strtod(item.c_str(), nullptr));
    }

    return ret;
}

bool
endsWith(const std::string& text,
         const std::string& suffix)
{
    return (text.size() >= suffix.size()) && (text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0);
}

// The values of a MaterialX array or matrix as table rows of width values each.
std::string
tableRows(const std::string& value,
          std::size_t width)
{
    const std::vector<std::string> items = splitList(value, ',');
    std::string ret;

    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) {
            ret += ((i % width) == 0) ? '\n' : ' ';
        }
        ret += items[i];
    }

    return ret;
}

std::size_t
arrayWidth(const std::string& type)
{
    static const std::map<std::string, std::size_t> widths = {
        { "color3array", 3 },
        { "color4array", 4 },
        { "vector2array", 2 },
        { "vector3array", 3 },
        { "vector4array", 4 },
    };
    const std::map<std::string, std::size_t>::const_iterator it = widths.find(type);

    return (it == widths.end()) ? 1 : it->second;
}

void
setNumeric(NetworkAttribute* attribute,
           NetworkKnobKind knob,
           int dimensions,
           const std::string& value,
           const std::vector<std::string>& names)
{
    attribute->knob = knob;
    attribute->dimensions = dimensions;
    attribute->defaults = numbersOf(value);
    attribute->defaults.resize(dimensions, 0.);
    attribute->dimensionNames = names;
}

void
setChoices(const mx::InputPtr& input,
           const std::vector<std::string>& names,
           NetworkAttribute* attribute)
{
    const std::vector<std::string> values = splitList(input->getAttribute("enumvalues"), ',');
    const std::string value = trimmed(input->getValueString());
    const bool integer = (input->getType() == "integer");

    attribute->knob = NetworkKnobKind::Choice;
    for (std::size_t i = 0; i < names.size(); ++i) {
        NetworkChoice choice;
        choice.id = names[i];
        choice.label = shaderChoiceLabel(choice.id);
        if (i < values.size()) {
            choice.value = values[i];
        } else {
            choice.value = integer ? std::to_string(i) : names[i];
        }
        if (choice.value == value) {
            attribute->defaultChoice = (int)i;
        }
        attribute->choices.push_back(choice);
    }
}

void
setDisplayRange(const mx::InputPtr& input,
                NetworkAttribute* attribute)
{
    const std::string softMinimum = input->getAttribute("uisoftmin");
    const std::string softMaximum = input->getAttribute("uisoftmax");
    const std::vector<double> minimum = numbersOf(softMinimum.empty() ? input->getAttribute("uimin") : softMinimum);
    const std::vector<double> maximum = numbersOf(softMaximum.empty() ? input->getAttribute("uimax") : softMaximum);

    if (!minimum.empty()) {
        attribute->hasDisplayMinimum = true;
        attribute->displayMinimum = minimum.front();
    }
    if (!maximum.empty()) {
        attribute->hasDisplayMaximum = true;
        attribute->displayMaximum = maximum.front();
    }
}

bool
isLiveImageNodeDef(const std::string& name)
{
    for (const char* prefix : { "ND_image_", "ND_tiledimage_" }) {
        if (name.compare(0, std::strlen(prefix), prefix) == 0) {
            return true;
        }
    }

    return false;
}

NetworkAttribute
attributeOf(const mx::InputPtr& input)
{
    static const std::vector<std::string> xy = { "x", "y" };
    static const std::vector<std::string> xyz = { "x", "y", "z" };
    static const std::vector<std::string> xyzw = { "x", "y", "z", "w" };
    static const std::vector<std::string> rgb = { "r", "g", "b" };
    static const std::vector<std::string> rgba = { "r", "g", "b", "a" };
    const std::string type = input->getType();
    const std::string value = input->getValueString();
    const std::vector<std::string> enumNames = splitList(input->getAttribute("enum"), ',');
    // An input reading a geometric property when unconnected has no constant a knob could hold.
    const bool geomProp = trimmed(value).empty() && input->hasAttribute("defaultgeomprop");
    NetworkAttribute attribute;

    attribute.name = input->getName();
    attribute.label = shaderLabelFromScriptName(attribute.name);
    attribute.page = kControlsPage;
    attribute.group = input->getAttribute("uifolder");
    if (geomProp) {
        attribute.portOnly = true;
    } else if (type == "float") {
        setNumeric(&attribute, NetworkKnobKind::Double, 1, value, std::vector<std::string>());
    } else if ((type == "integer") && !enumNames.empty()) {
        setChoices(input, enumNames, &attribute);
    } else if (type == "integer") {
        setNumeric(&attribute, NetworkKnobKind::Int, 1, value, std::vector<std::string>());
    } else if (type == "boolean") {
        attribute.knob = NetworkKnobKind::Bool;
        attribute.defaults = { (trimmed(value) == "true") ? 1. : 0. };
    } else if (type == "color3") {
        setNumeric(&attribute, NetworkKnobKind::Color, 3, value, rgb);
    } else if (type == "color4") {
        setNumeric(&attribute, NetworkKnobKind::Color, 4, value, rgba);
    } else if (type == "vector2") {
        setNumeric(&attribute, NetworkKnobKind::Double, 2, value, xy);
    } else if (type == "vector3") {
        setNumeric(&attribute, NetworkKnobKind::Double, 3, value, xyz);
    } else if (type == "vector4") {
        setNumeric(&attribute, NetworkKnobKind::Double, 4, value, xyzw);
    } else if ((type == "matrix33") || (type == "matrix44")) {
        attribute.knob = NetworkKnobKind::Table;
        attribute.defaultText = tableRows(value, (type == "matrix33") ? 3 : 4);
    } else if (endsWith(type, "array")) {
        attribute.knob = NetworkKnobKind::Table;
        attribute.defaultText = tableRows(value, arrayWidth(type));
    } else if ((type == "string") && !enumNames.empty()) {
        setChoices(input, enumNames, &attribute);
    } else if ((type == "string") || (type == "geomname")) {
        attribute.knob = NetworkKnobKind::String;
        attribute.defaultText = value;
    } else if (type == "filename") {
        attribute.knob = NetworkKnobKind::File;
        attribute.defaultText = value;
    } else {
        attribute.portOnly = true;
    }
    if ((attribute.knob == NetworkKnobKind::Double) || (attribute.knob == NetworkKnobKind::Int) || (attribute.knob == NetworkKnobKind::Color)) {
        setDisplayRange(input, &attribute);
    }
    attribute.linkable = attribute.portOnly || (input->getAttribute("uniform") != "true");

    attribute.port.attribute = attribute.name;
    attribute.port.type = type;
    attribute.port.typeClass = mtlxPortTypeTable().count(type) ? mtlxPortTypeTable().at(type) : PortTypeClass::Custom;
    attribute.port.page = attribute.page;
    attribute.port.array = endsWith(type, "array");
    attribute.port.varying = attribute.linkable && !attribute.portOnly;
    // The file of an image node takes an Input of the builder, which the live texture filter reads
    // for these nodedefs only. MaterialX makes the file uniform, so no network node may feed it.
    const mx::ElementPtr parent = input->getParent();
    if ((type == "filename") && parent && isLiveImageNodeDef(parent->getName())) {
        attribute.image = true;
        attribute.linkable = true;
        attribute.port.varying = false;
    }

    attribute.hint = input->getAttribute("doc");
    if (!attribute.hint.empty()) {
        attribute.hint += "\n";
    }
    attribute.hint += "Type: " + type;
    if (geomProp) {
        attribute.hint += "\nDefault: the geometry's " + input->getAttribute("defaultgeomprop");
    } else if (!trimmed(value).empty()) {
        attribute.hint += "\nDefault: " + trimmed(value);
    }

    return attribute;
}

OutputPortDescriptor
outputOf(const std::string& name,
         const std::string& type)
{
    OutputPortDescriptor output;

    output.name = name;
    output.type = type;
    output.typeClass = mtlxPortTypeTable().count(type) ? mtlxPortTypeTable().at(type) : PortTypeClass::Custom;
    output.array = endsWith(type, "array");

    return output;
}

std::vector<OutputPortDescriptor>
outputsOf(const mx::NodeDefPtr& nodeDef)
{
    std::vector<OutputPortDescriptor> ret;

    for (const mx::OutputPtr& output : nodeDef->getActiveOutputs()) {
        ret.push_back(outputOf(output->getName(), output->getType()));
    }
    if (ret.empty() && !nodeDef->getType().empty()) {
        ret.push_back(outputOf("out", nodeDef->getType()));
    }

    return ret;
}

std::string
outputSignature(const mx::NodeDefPtr& nodeDef)
{
    std::string ret;

    for (const OutputPortDescriptor& output : outputsOf(nodeDef)) {
        ret += output.name + ":" + output.type + " ";
    }

    return ret;
}

std::string
variantTypeOf(const std::string& node,
              const mx::NodeDefPtr& nodeDef)
{
    const std::string prefix = "ND_" + node + "_";
    const std::string& name = nodeDef->getName();

    if ((name.size() > prefix.size()) && (name.compare(0, prefix.size(), prefix) == 0)) {
        return name.substr(prefix.size());
    }
    std::string ret;
    for (const OutputPortDescriptor& output : outputsOf(nodeDef)) {
        if (!ret.empty()) {
            ret += ", ";
        }
        ret += output.type;
    }

    return ret.empty() ? name : ret;
}

// A library carries the earlier versions of some nodedefs beside the current one, with the same
// outputs: the node offers the default version only.
void
dropSupersededVersions(std::vector<mx::NodeDefPtr>* nodeDefs)
{
    std::set<std::string> defaultSignatures;

    for (const mx::NodeDefPtr& nodeDef : *nodeDefs) {
        if (nodeDef->getAttribute("isdefaultversion") == "true") {
            defaultSignatures.insert(outputSignature(nodeDef));
        }
    }
    std::vector<mx::NodeDefPtr> kept;
    for (const mx::NodeDefPtr& nodeDef : *nodeDefs) {
        const bool superseded = nodeDef->hasAttribute("version") && (nodeDef->getAttribute("isdefaultversion") != "true")
            && defaultSignatures.count(outputSignature(nodeDef));
        if (!superseded) {
            kept.push_back(nodeDef);
        }
    }
    nodeDefs->swap(kept);
}

void
setIdentity(const std::string& pluginId,
            const MtlxNodeEntry& entry,
            NetworkNodeLayout* layout)
{
    layout->pluginId = pluginId;
    layout->label = shaderLabelFromScriptName(entry.node);
    layout->grouping = kShaderGroupMaterialX;
    layout->category = entry.nodeGroup.empty() ? std::string() : shaderLabelFromScriptName(entry.nodeGroup);
    layout->targets = { kShaderTargetMaterialX };
}

std::vector<const NetworkNodeLayout*>
variantLayoutsOf(const std::string& pluginId)
{
    std::vector<const NetworkNodeLayout*> ret;
    const std::vector<MtlxNodeVariant>* variants = findMtlxNodeVariants(pluginId);

    for (std::size_t i = 0; variants && (i < variants->size()); ++i) {
        ret.push_back(&(*variants)[i].layout);
    }

    return ret;
}

MtlxNodeVariant
variantOf(const std::string& pluginId,
          const MtlxNodeEntry& entry,
          const mx::NodeDefPtr& nodeDef)
{
    MtlxNodeVariant variant;
    NetworkNodeLayout& layout = variant.layout;

    variant.type = variantTypeOf(entry.node, nodeDef);
    setIdentity(pluginId, entry, &layout);
    layout.shaderId = nodeDef->getQualifiedName(nodeDef->getName());
    layout.description = nodeDef->getAttribute("doc");
    if (layout.description.empty()) {
        layout.description = "MaterialX " + (entry.nodeGroup.empty() ? std::string() : entry.nodeGroup + " ") + "node " + entry.node + ".";
    }
    bool knobs = false;
    for (const mx::InputPtr& input : nodeDef->getActiveInputs()) {
        const NetworkAttribute attribute = attributeOf(input);
        knobs = knobs || (attribute.knob != NetworkKnobKind::None);
        if (attribute.linkable && !attribute.image) {
            layout.defaultPorts.push_back(attribute.name);
        }
        layout.attributes.push_back(attribute);
    }
    if (knobs) {
        layout.pages.push_back(kControlsPage);
    }
    layout.outputs = outputsOf(nodeDef);
    for (const mx::NodeDefPtr& other : entry.nodeDefs) {
        for (const OutputPortDescriptor& output : outputsOf(other)) {
            const bool known = std::any_of(layout.possibleOutputs.begin(), layout.possibleOutputs.end(), [&output](const OutputPortDescriptor& possible) {
                return (possible.name == output.name) && (possible.type == output.type);
            });
            if (!known) {
                layout.possibleOutputs.push_back(output);
            }
        }
    }
    layout.buildEffect = &MtlxShaderNode::BuildEffect;
    layout.variantLayouts = &variantLayoutsOf;

    return variant;
}

// The menus build every plug-in's layout at startup, so this maps the first nodedef alone and
// leaves the other variants for findMtlxNodeVariants().
bool
buildFirstVariantLayout(const std::string& pluginId,
                        NetworkNodeLayout* layout,
                        std::string* error)
{
    MtlxRegistry& registry = mtlxRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const std::map<std::string, MtlxNodeEntry>::const_iterator it = registry.entries.find(pluginId);

    if ((it == registry.entries.end()) || it->second.nodeDefs.empty()) {
        *error = pluginId + ": no MaterialX nodedef";

        return false;
    }
    *layout = it->second.built ? it->second.variants.front().layout : variantOf(pluginId, it->second, it->second.nodeDefs.front()).layout;

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

const std::map<std::string, PortTypeClass>&
mtlxPortTypeTable()
{
    static const std::map<std::string, PortTypeClass> table = {
        { "float", PortTypeClass::Float },
        { "integer", PortTypeClass::Int },
        { "vector3", PortTypeClass::Vector3 },
        { "color3", PortTypeClass::Color },
        { "string", PortTypeClass::String },
        { "filename", PortTypeClass::String },
        { "geomname", PortTypeClass::String },
        { "surfaceshader", PortTypeClass::Closure },
        { "displacementshader", PortTypeClass::Displacement },
        { "boolean", PortTypeClass::Custom },
        { "color4", PortTypeClass::Custom },
        { "vector2", PortTypeClass::Custom },
        { "vector4", PortTypeClass::Custom },
        { "matrix33", PortTypeClass::Custom },
        { "matrix44", PortTypeClass::Custom },
        { "BSDF", PortTypeClass::Custom },
        { "EDF", PortTypeClass::Custom },
        { "VDF", PortTypeClass::Custom },
        { "volumeshader", PortTypeClass::Custom },
        { "lightshader", PortTypeClass::Custom },
        { "material", PortTypeClass::Custom },
    };

    return table;
}

std::string
mtlxPluginId(const std::string& nodeNamespace,
             const std::string& node)
{
    // MaterialX names may hold '_' but never '.', so only '.' keeps a namespace apart from the
    // node name.
    return std::string(kShaderTargetMaterialX) + "_" + (nodeNamespace.empty() ? std::string() : nodeNamespace + ".") + node;
}

bool
mtlxLibraryFileKept(const std::string& path)
{
    static const std::set<std::string> standardFolders = { "stdlib", "pbrlib", "bxdf", "cmlib", "nprlib", "lights", "targets" };
    static const std::set<std::string> keptFolders = { "stdlib", "pbrlib", "bxdf" };
    static const std::set<std::string> generatorFolders = { "genglsl", "genmsl", "genosl", "genmdl", "genslang", "genessl" };
    std::vector<std::string> folders = splitList(path, '/');

    if (!folders.empty()) {
        folders.pop_back();
    }
    std::string standard;
    for (const std::string& folder : folders) {
        if (generatorFolders.count(folder)) {
            return false;
        }
        if (standardFolders.count(folder)) {
            standard = folder;
        }
    }

    return standard.empty() || keptFolders.count(standard);
}

std::size_t
registerMtlxShaderPlugins(const MtlxLibrary& library)
{
    const mx::DocumentPtr& document = library.document();
    std::vector<std::string> order;
    std::map<std::string, MtlxNodeEntry> found;

    for (const mx::NodeDefPtr& nodeDef : document->getNodeDefs()) {
        if (!mtlxLibraryFileKept(nodeDef->getSourceUri())) {
            continue;
        }
        const std::string pluginId = mtlxPluginId(nodeDef->getNamespace(), nodeDef->getNodeString());
        MtlxNodeEntry& entry = found[pluginId];
        if (entry.nodeDefs.empty()) {
            order.push_back(pluginId);
            entry.node = nodeDef->getNodeString();
            entry.nodeGroup = nodeDef->getAttribute("nodegroup");
            entry.document = document;
        }
        entry.nodeDefs.push_back(nodeDef);
    }

    std::vector<NetworkNodeLayout> identities;
    {
        MtlxRegistry& registry = mtlxRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        for (const std::string& pluginId : order) {
            if (registry.entries.count(pluginId)) {
                continue;
            }
            MtlxNodeEntry& entry = found[pluginId];
            dropSupersededVersions(&entry.nodeDefs);
            NetworkNodeLayout identity;
            setIdentity(pluginId, entry, &identity);
            identities.push_back(identity);
            registry.entries[pluginId] = std::move(entry);
        }
    }

    std::size_t registered = 0;
    for (const NetworkNodeLayout& identity : identities) {
        const std::string pluginId = identity.pluginId;
        NetworkNode::addLayoutBuilder(pluginId, [pluginId](NetworkNodeLayout* layout, std::string* error) {
            return buildFirstVariantLayout(pluginId, layout, error);
        });
        if (NetworkNode::registerPlugin(identity)) {
            ++registered;
        }
    }

    return registered;
}

const std::vector<MtlxNodeVariant>*
findMtlxNodeVariants(const std::string& pluginId)
{
    MtlxRegistry& registry = mtlxRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const std::map<std::string, MtlxNodeEntry>::iterator it = registry.entries.find(pluginId);

    if (it == registry.entries.end()) {
        return nullptr;
    }
    MtlxNodeEntry& entry = it->second;
    if (!entry.built) {
        entry.built = true;
        for (const mx::NodeDefPtr& nodeDef : entry.nodeDefs) {
            entry.variants.push_back(variantOf(pluginId, entry, nodeDef));
        }
    }

    return &entry.variants;
}

NATRON_NAMESPACE_EXIT
