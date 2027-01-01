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

#include "ShaderParameter.h"

#include <algorithm>
#include <cctype>
#include <exception>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/PortDescriptor.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const int kTypeCount = (int)ShaderParameterType::Filename + 1;

OutputPortDescriptor
valueOutput(const char* type,
            PortTypeClass typeClass,
            const std::vector<std::string>& targets = std::vector<std::string>())
{
    OutputPortDescriptor output;

    output.name = "value";
    output.type = type;
    output.typeClass = typeClass;
    output.targets = targets;

    return output;
}

// Built once and never changed, so that readers on any thread can hold them.
const std::vector<OutputPortDescriptor>&
outputsOf(ShaderParameterType type)
{
    static const std::vector<std::vector<OutputPortDescriptor>> outputs = {
        { valueOutput("float", PortTypeClass::Float) },
        { valueOutput("int", PortTypeClass::Int) },
        // Every renderer reads a boolean as an integer.
        { valueOutput("bool", PortTypeClass::Int) },
        { valueOutput("vector", PortTypeClass::Vector3) },
        { valueOutput("color", PortTypeClass::Color) },
        { valueOutput("string", PortTypeClass::String) },
        // MaterialX spells these types out, and has no conversions between them. Other renderers
        // may share a spelling, such as Cycles' boolean, but read these as their own types.
        { valueOutput("boolean", PortTypeClass::Custom, { kShaderTargetMaterialX }) },
        { valueOutput("color4", PortTypeClass::Custom, { kShaderTargetMaterialX }) },
        { valueOutput("vector2", PortTypeClass::Custom, { kShaderTargetMaterialX }) },
        { valueOutput("vector4", PortTypeClass::Custom, { kShaderTargetMaterialX }) },
        { valueOutput("filename", PortTypeClass::String, { kShaderTargetMaterialX }) },
    };

    return outputs[std::max(0, std::min(kTypeCount - 1, (int)type))];
}

NetworkAttribute
valueAttributeOf(ShaderParameterType type,
                 const std::string& label,
                 NetworkKnobKind knob,
                 int dimensions,
                 const std::string& hint)
{
    NetworkAttribute attribute;

    attribute.name = ShaderParameter::valueAttribute(type);
    attribute.label = label;
    attribute.hint = hint;
    attribute.page = "Parameter";
    attribute.knob = knob;
    attribute.dimensions = dimensions;
    attribute.defaults.assign(dimensions, 0.);
    attribute.port.attribute = attribute.name;
    attribute.port.type = outputsOf(type).front().type;
    attribute.port.typeClass = outputsOf(type).front().typeClass;

    return attribute;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

ShaderParameter::ShaderParameter(NodePtr node)
    : NetworkNode(node)
    , _sourceProperty()
{
}

void
ShaderParameter::setSourceProperty(const std::string& propertyPath)
{
    if (const KnobStringPtr knob = _sourceProperty.lock()) {
        knob->setValue(propertyPath);
    }
}

std::string
ShaderParameter::getSourceProperty() const
{
    const KnobStringPtr knob = _sourceProperty.lock();

    return knob ? knob->getValue() : std::string();
}

ShaderParameter::~ShaderParameter()
{
}

const char*
ShaderParameter::valueAttribute(ShaderParameterType type)
{
    switch (type) {
    case ShaderParameterType::Float:
        return kShaderParameterParamFloatValue;
    case ShaderParameterType::Int:
        return kShaderParameterParamIntValue;
    case ShaderParameterType::Bool:
        return kShaderParameterParamBoolValue;
    case ShaderParameterType::Vector:
        return kShaderParameterParamVectorValue;
    case ShaderParameterType::Color:
        return kShaderParameterParamColorValue;
    case ShaderParameterType::String:
        return kShaderParameterParamStringValue;
    case ShaderParameterType::Boolean:
        return kShaderParameterParamBooleanValue;
    case ShaderParameterType::Color4:
        return kShaderParameterParamColor4Value;
    case ShaderParameterType::Vector2:
        return kShaderParameterParamVector2Value;
    case ShaderParameterType::Vector4:
        return kShaderParameterParamVector4Value;
    case ShaderParameterType::Filename:
        return kShaderParameterParamFilenameValue;
    }

    return kShaderParameterParamFloatValue;
}

ShaderParameterType
ShaderParameter::getType() const
{
    const KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kShaderParameterParamType));

    return type ? (ShaderParameterType)std::max(0, std::min(kTypeCount - 1, type->getValue())) : ShaderParameterType::Float;
}

std::string
ShaderParameter::getParameterName() const
{
    const KnobStringPtr name = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kShaderParameterParamName));

    return name ? name->getValue() : getDefaultParameterName();
}

KnobIPtr
ShaderParameter::getValueKnob() const
{
    return getAttributeKnob(valueAttribute(getType()));
}

bool
ShaderParameter::isValueKnob(const KnobI* knob) const
{
    for (int t = 0; t < kTypeCount; ++t) {
        const KnobIPtr value = getAttributeKnob(valueAttribute((ShaderParameterType)t));
        if (knob && (value.get() == knob)) {
            return true;
        }
    }

    return false;
}

KnobBoolPtr
ShaderParameter::getShowOnBuilderPanelKnob() const
{
    return std::dynamic_pointer_cast<KnobBool>(getAttributeKnob(kShaderParameterParamShowOnBuilderPanel));
}

KnobIPtr
ShaderParameter::getBuilderControl() const
{
    const KnobIPtr value = getValueKnob();
    const KnobIPtr master = value ? value->getAliasMaster() : KnobIPtr();
    const NodePtr node = getNode();
    const NodeCollectionPtr group = node ? node->getGroup() : NodeCollectionPtr();
    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(group.get());

    return (master && builder && (master->getHolder() == builder)) ? master : KnobIPtr();
}

std::string
ShaderParameter::sanitizeName(const std::string& name)
{
    std::string ret = name;

    for (char& c : ret) {
        if (!std::isalnum((unsigned char)c) && (c != '_')) {
            c = '_';
        }
    }
    if (ret.empty()) {
        return kShaderParameterFallbackName;
    }
    if (std::isdigit((unsigned char)ret[0])) {
        ret.insert(ret.begin(), '_');
    }

    return ret;
}

std::string
ShaderParameter::getDefaultParameterName() const
{
    return sanitizeName(getScriptName_mt_safe());
}

const std::vector<OutputPortDescriptor>&
ShaderParameter::getOutputPorts() const
{
    return outputsOf(getType());
}

void
ShaderParameter::initializeKnobs()
{
    NetworkNode::initializeKnobs();
    if (const KnobStringPtr value = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kShaderParameterParamStringValue))) {
        value->setAnimationEnabled(true);
    }
    if (const KnobStringPtr name = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kShaderParameterParamName))) {
        name->setDefaultValue(getDefaultParameterName());
    }
    KnobStringPtr sourceProperty = AppManager::createKnob<KnobString>(this, std::string("Source Property"));
    sourceProperty->setName(kShaderParameterParamSourceProperty);
    sourceProperty->setAnimationEnabled(false);
    sourceProperty->setEvaluateOnChange(false);
    sourceProperty->setSecret(true);
    if (const KnobPagePtr page = getFirstPage()) {
        page->addKnob(sourceProperty);
    }
    _sourceProperty = sourceProperty;
    refreshValueKnobs();
    if (const NodePtr node = getNode()) {
        QObject::connect(node.get(), &Node::deactivated, this, [this]() { releaseBuilderControl(); });
        QObject::connect(node.get(), &Node::activated, this, [this]() { syncBuilderControl(); });
    }
}

void
ShaderParameter::onKnobsLoaded()
{
    NetworkNode::onKnobsLoaded();
    refreshValueKnobs();
}

void
ShaderParameter::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kShaderParameterParamName)), getDefaultParameterName());
}

bool
ShaderParameter::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread)
{
    if (NetworkNode::knobChanged(k, reason, view, time, originatedFromMainThread)) {
        return true;
    }
    if (QThread::currentThread() != qApp->thread()) {
        return false;
    }
    const KnobIPtr type = getAttributeKnob(kShaderParameterParamType);
    if (type && (k == type.get())) {
        refreshValueKnobs();
        syncBuilderControl();
        if (const NodePtr node = getNode()) {
            Q_EMIT node->outputsChanged();
        }

        return true;
    }
    const KnobIPtr name = getAttributeKnob(kShaderParameterParamName);
    const KnobIPtr show = getAttributeKnob(kShaderParameterParamShowOnBuilderPanel);
    if ((name && (k == name.get())) || (show && (k == show.get()))) {
        syncBuilderControl();

        return true;
    }

    return false;
}

void
ShaderParameter::followPipeInput(const PortDescriptor& input,
                                 const std::vector<std::string>& inputTargets)
{
    const KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kShaderParameterParamType));
    if (!typeKnob) {
        return;
    }
    std::vector<ShaderParameterType> candidates;
    switch (input.typeClass) {
    case PortTypeClass::Float:
        candidates.push_back(ShaderParameterType::Float);
        break;
    case PortTypeClass::Int:
        candidates.push_back(((input.type == "boolean") || (input.type == "bool") || (input.type == "Bool")) ? ShaderParameterType::Bool : ShaderParameterType::Int);
        break;
    case PortTypeClass::Vector3:
    case PortTypeClass::Normal:
    case PortTypeClass::Point:
        candidates.push_back(ShaderParameterType::Vector);
        break;
    case PortTypeClass::Color:
        candidates.push_back(ShaderParameterType::Color);
        break;
    case PortTypeClass::String:
        candidates.push_back(ShaderParameterType::String);
        break;
    default:
        break;
    }
    for (int t = 0; t < kTypeCount; ++t) {
        candidates.push_back((ShaderParameterType)t);
    }
    for (ShaderParameterType type : candidates) {
        if (canConnectPorts(layout().targets, outputsOf(type).front(), inputTargets, input)) {
            if (type != getType()) {
                typeKnob->setValue((int)type);
            }

            return;
        }
    }
}

void
ShaderParameter::refreshValueKnobs()
{
    const ShaderParameterType current = getType();

    for (int t = 0; t < kTypeCount; ++t) {
        if (const KnobIPtr knob = getAttributeKnob(valueAttribute((ShaderParameterType)t))) {
            knob->setSecret((ShaderParameterType)t != current);
        }
    }
}

void
ShaderParameter::syncBuilderControl()
{
    const NodePtr node = getNode();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    // A load restores the controls and their aliases itself.
    if (!node || !node->isNodeCreated() || !project || project->isLoadingProject()) {
        return;
    }
    const std::shared_ptr<NetworkBuilder> builder = std::dynamic_pointer_cast<NetworkBuilder>(node->getGroup());
    if (!builder) {
        return;
    }
    const KnobBoolPtr show = std::dynamic_pointer_cast<KnobBool>(getAttributeKnob(kShaderParameterParamShowOnBuilderPanel));
    const bool shown = show && show->getValue();
    const std::string name = getParameterName();
    const KnobIPtr active = getValueKnob();
    const KnobHolder* builderHolder = builder.get();

    for (int t = 0; t < kTypeCount; ++t) {
        const KnobIPtr knob = getAttributeKnob(valueAttribute((ShaderParameterType)t));
        const KnobIPtr master = knob ? knob->getAliasMaster() : KnobIPtr();
        if (!master || (master->getHolder() != builderHolder)) {
            continue;
        }
        if (shown && (knob == active) && (master->getName() == name)) {
            continue;
        }
        (void)knob->setKnobAsAliasOfThis(master, false);
        // Shader knobs connected to the control since keep it.
        if (master->getAliasesOfThis().empty()) {
            builder->deleteKnob(master.get(), true);
        }
    }

    std::string warning;
    if (shown && active && !active->getAliasMaster()) {
        if (NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(name) != name) {
            warning = "The parameter name " + name + " cannot name a control of the builder: it is not shown on the builder's panel.";
        } else if (builder->getKnobByName(name)) {
            warning = "The builder already has a parameter named " + name + ": rename this Parameter to show it on the builder's panel.";
        } else {
            KnobIPtr control;
            try {
                control = active->createDuplicateOnHolder(builder.get(), KnobPagePtr(), KnobGroupPtr(), -1, true, name, name, active->getHintToolTip(), true, true);
            } catch (const std::exception& e) {
                warning = e.what();
            }
            if (!control && warning.empty()) {
                warning = "Could not show the parameter " + name + " on the builder's panel.";
            }
        }
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }
} // syncBuilderControl

void
ShaderParameter::releaseBuilderControl()
{
    const NodePtr node = getNode();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!node || !project || project->isLoadingProject() || project->isProjectClosing()) {
        return;
    }
    const std::shared_ptr<NetworkBuilder> builder = std::dynamic_pointer_cast<NetworkBuilder>(node->getGroup());
    const NodePtr builderNode = builder ? builder->getNode() : NodePtr();
    // A builder being deleted takes its controls with it, and gets them back when undone.
    if (!builderNode || !builderNode->isActivated() || builder->getIsDeactivatingGroup()) {
        return;
    }
    const KnobHolder* builderHolder = builder.get();
    for (int t = 0; t < kTypeCount; ++t) {
        const KnobIPtr knob = getAttributeKnob(valueAttribute((ShaderParameterType)t));
        const KnobIPtr master = knob ? knob->getAliasMaster() : KnobIPtr();
        if (!master || (master->getHolder() != builderHolder) || (master->getAliasesOfThis().size() > 1)) {
            continue;
        }
        (void)knob->setKnobAsAliasOfThis(master, false);
        builder->deleteKnob(master.get(), true);
    }
}

NetworkNodeLayout
shaderParameterLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_NATRON_SHADERPARAMETER;
    layout.label = "Parameter";
    layout.description = "A value of the material rather than of one shader: its output feeds any shader input "
                         "of a type it converts to, in any renderer's network, and the material carries it as "
                         "its input inputs:<Parameter Name>, which every input it feeds reads, in a MaterialX network as "
                         "in the others. A look or override downstream can then change the value on the "
                         "material alone. Animated, it is written as time samples. Show On Builder Panel "
                         "adds a control for it to the builder's panel.";
    layout.grouping = "Shader";
    layout.targets = { kShaderTargetCycles, kShaderTargetMoonRay, kShaderTargetMaterialX, kShaderTargetPreview };
    layout.pages = { "Parameter" };
    layout.searchAliases = { "parameter", "interface", "input", "value" };
    layout.buildEffect = &ShaderParameter::BuildEffect;

    NetworkAttribute type;
    type.name = kShaderParameterParamType;
    type.label = "Type";
    type.hint = "The type of the value, which decides its output's type and which shader inputs it can feed. "
                "The types marked MaterialX feed MaterialX inputs only.";
    type.page = "Parameter";
    type.knob = NetworkKnobKind::Choice;
    type.choices = {
        { "float", "Float", "float" },
        { "int", "Integer", "int" },
        { "bool", "Boolean", "bool" },
        { "vector", "Vector", "vector" },
        { "color", "Color", "color" },
        { "string", "String", "string" },
        { "boolean", "Boolean (MaterialX)", "boolean" },
        { "color4", "Color4 (MaterialX)", "color4" },
        { "vector2", "Vector2 (MaterialX)", "vector2" },
        { "vector4", "Vector4 (MaterialX)", "vector4" },
        { "filename", "Filename (MaterialX)", "filename" },
    };
    layout.attributes.push_back(type);

    NetworkAttribute name;
    name.name = kShaderParameterParamName;
    name.label = "Parameter Name";
    name.hint = "The name of the material's input, inputs:<Parameter Name>, and of the builder's control when the "
                "parameter is shown on its panel. It defaults to the node's name. Two Parameters of one builder "
                "must not share a name.";
    name.page = "Parameter";
    name.knob = NetworkKnobKind::String;
    name.defaultText = kShaderParameterFallbackName;
    layout.attributes.push_back(name);

    NetworkAttribute show;
    show.name = kShaderParameterParamShowOnBuilderPanel;
    show.label = "Show On Builder Panel";
    show.hint = "Adds a control for the value to the builder's panel, named after the parameter: editing either "
                "edits both. Unchecked, the control is removed unless shader parameters were connected to it.";
    show.page = "Parameter";
    show.knob = NetworkKnobKind::Bool;
    show.defaults = { 0. };
    layout.attributes.push_back(show);

    NetworkAttribute floatValue = valueAttributeOf(ShaderParameterType::Float, "Float Value", NetworkKnobKind::Double, 1, "The value, for a Float parameter.");
    floatValue.hasDisplayMinimum = true;
    floatValue.displayMinimum = 0.;
    floatValue.hasDisplayMaximum = true;
    floatValue.displayMaximum = 1.;
    layout.attributes.push_back(floatValue);

    NetworkAttribute intValue = valueAttributeOf(ShaderParameterType::Int, "Int Value", NetworkKnobKind::Int, 1, "The value, for an Integer parameter.");
    intValue.hasDisplayMinimum = true;
    intValue.displayMinimum = 0.;
    intValue.hasDisplayMaximum = true;
    intValue.displayMaximum = 10.;
    layout.attributes.push_back(intValue);

    layout.attributes.push_back(valueAttributeOf(ShaderParameterType::Bool, "Bool Value", NetworkKnobKind::Bool, 1, "The value, for a Boolean parameter."));

    NetworkAttribute vectorValue = valueAttributeOf(ShaderParameterType::Vector, "Vector Value", NetworkKnobKind::Double, 3, "The value, for a Vector parameter.");
    vectorValue.dimensionNames = { "x", "y", "z" };
    vectorValue.hasDisplayMinimum = true;
    vectorValue.displayMinimum = -1.;
    vectorValue.hasDisplayMaximum = true;
    vectorValue.displayMaximum = 1.;
    layout.attributes.push_back(vectorValue);

    NetworkAttribute colorValue = valueAttributeOf(ShaderParameterType::Color, "Color Value", NetworkKnobKind::Color, 3, "The value, for a Color parameter.");
    colorValue.defaults = { 0.8, 0.8, 0.8 };
    colorValue.hasDisplayMinimum = true;
    colorValue.displayMinimum = 0.;
    colorValue.hasDisplayMaximum = true;
    colorValue.displayMaximum = 1.;
    layout.attributes.push_back(colorValue);

    layout.attributes.push_back(valueAttributeOf(ShaderParameterType::String, "String Value", NetworkKnobKind::String, 1, "The value, for a String parameter."));

    layout.attributes.push_back(valueAttributeOf(ShaderParameterType::Boolean, "Boolean Value", NetworkKnobKind::Bool, 1, "The value, for a Boolean (MaterialX) parameter."));

    NetworkAttribute color4Value = valueAttributeOf(ShaderParameterType::Color4, "Color4 Value", NetworkKnobKind::Color, 4, "The value, for a Color4 (MaterialX) parameter.");
    color4Value.defaults = { 0.8, 0.8, 0.8, 1. };
    color4Value.hasDisplayMinimum = true;
    color4Value.displayMinimum = 0.;
    color4Value.hasDisplayMaximum = true;
    color4Value.displayMaximum = 1.;
    layout.attributes.push_back(color4Value);

    NetworkAttribute vector2Value = valueAttributeOf(ShaderParameterType::Vector2, "Vector2 Value", NetworkKnobKind::Double, 2, "The value, for a Vector2 (MaterialX) parameter.");
    vector2Value.dimensionNames = { "x", "y" };
    vector2Value.hasDisplayMinimum = true;
    vector2Value.displayMinimum = -1.;
    vector2Value.hasDisplayMaximum = true;
    vector2Value.displayMaximum = 1.;
    layout.attributes.push_back(vector2Value);

    NetworkAttribute vector4Value = valueAttributeOf(ShaderParameterType::Vector4, "Vector4 Value", NetworkKnobKind::Double, 4, "The value, for a Vector4 (MaterialX) parameter.");
    vector4Value.dimensionNames = { "x", "y", "z", "w" };
    vector4Value.hasDisplayMinimum = true;
    vector4Value.displayMinimum = -1.;
    vector4Value.hasDisplayMaximum = true;
    vector4Value.displayMaximum = 1.;
    layout.attributes.push_back(vector4Value);

    layout.attributes.push_back(valueAttributeOf(ShaderParameterType::Filename, "Filename Value", NetworkKnobKind::File, 1, "The value, for a Filename (MaterialX) parameter."));

    layout.outputs = outputsOf(ShaderParameterType::Float);
    for (int t = 0; t < kTypeCount; ++t) {
        layout.possibleOutputs.push_back(outputsOf((ShaderParameterType)t).front());
    }

    return layout;
} // shaderParameterLayout

void
registerShaderParameterPlugin()
{
    static bool done = false;

    if (done) {
        return;
    }
    done = true;
    const NetworkNodeLayout* layout = NetworkNode::addLayout(shaderParameterLayout());
    if (layout) {
        (void)NetworkNode::registerPlugin(*layout);
    }
}

NATRON_NAMESPACE_EXIT
