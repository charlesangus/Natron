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

#include "KernelParameter.h"

#include <algorithm>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Network/PortDescriptor.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kParameterPage = "Parameter";
const int kTypeCount = (int)KernelParameterType::Ramp + 1;

OutputPortDescriptor
valueOutput(const char* type,
            PortTypeClass typeClass)
{
    OutputPortDescriptor output;

    output.name = kKernelParameterValueOutput;
    output.type = type;
    output.typeClass = typeClass;

    return output;
}

// Built once and never changed, so that readers on any thread can hold them.
const std::vector<OutputPortDescriptor>&
outputsOf(KernelParameterType type)
{
    static const std::vector<std::vector<OutputPortDescriptor>> outputs = {
        { valueOutput("float", PortTypeClass::Float) },
        { valueOutput("int", PortTypeClass::Int) },
        { valueOutput("int", PortTypeClass::Int) },
        { valueOutput("vector", PortTypeClass::Vector3) },
        { valueOutput("vector", PortTypeClass::Vector3) },
        { valueOutput("string", PortTypeClass::String) },
        { valueOutput("float", PortTypeClass::Float) },
    };

    return outputs[(std::size_t)std::max(0, std::min(kTypeCount - 1, (int)type))];
}

NetworkAttribute
valueAttributeOf(KernelParameterType type,
                 const std::string& label,
                 NetworkKnobKind knob,
                 int dimensions,
                 const std::string& hint)
{
    NetworkAttribute attribute;

    attribute.name = KernelParameterNode::valueAttribute(type);
    attribute.label = label;
    attribute.hint = hint;
    attribute.page = kParameterPage;
    attribute.knob = knob;
    attribute.dimensions = dimensions;
    attribute.defaults.assign((std::size_t)dimensions, 0.);

    return attribute;
}

std::string
quoted(const std::string& text)
{
    std::string ret = "\"";

    for (const char c : text) {
        if ((c == '"') || (c == '\\')) {
            ret += '\\';
        }
        ret += c;
    }
    ret += '"';

    return ret;
}

std::string
floatLiteral(double value)
{
    std::ostringstream stream;

    stream.precision(9);
    stream << value;
    std::string text = stream.str();
    if (text.find_first_of(".eEn") == std::string::npos) {
        text += ".0";
    }

    return text;
}

bool
onMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

/**
 * The builder whose panel shows the Parameters of node's group: the group itself, or for a Group
 * the builder around the outermost Group holding it, whose kernel reads them all.
 **/
std::shared_ptr<NetworkBuilder>
topBuilderOf(const Node& node)
{
    std::shared_ptr<NetworkBuilder> builder = std::dynamic_pointer_cast<NetworkBuilder>(node.getGroup());

    while (std::dynamic_pointer_cast<KernelGroup>(builder)) {
        const NodePtr groupNode = builder->getNode();
        const std::shared_ptr<NetworkBuilder> outer = groupNode ? std::dynamic_pointer_cast<NetworkBuilder>(groupNode->getGroup()) : std::shared_ptr<NetworkBuilder>();
        if (!outer) {
            break;
        }
        builder = outer;
    }

    return builder;
}

NetworkBuilder*
builderOf(const KernelParameterNode& parameter)
{
    const NodePtr node = parameter.getNode();

    return node ? topBuilderOf(*node).get() : nullptr;
}

KernelParameterNode*
parameterOf(const NodePtr& node)
{
    return (node && node->isActivated()) ? dynamic_cast<KernelParameterNode*>(node->getEffectInstance().get()) : nullptr;
}

// The Parameter nodes of builder and of the active Groups in it, nested ones too, in graph order.
void
appendParameters(const NetworkBuilder& builder,
                 std::vector<KernelParameterNode*>* parameters)
{
    for (const NodePtr& node : builder.getNodes()) {
        if (KernelParameterNode* parameter = parameterOf(node)) {
            parameters->push_back(parameter);
        } else if (const KernelGroup* group = (node && node->isActivated()) ? dynamic_cast<const KernelGroup*>(node->getEffectInstance().get()) : nullptr) {
            appendParameters(*group, parameters);
        }
    }
}

std::vector<KernelParameterNode*>
parametersOf(const NetworkBuilder& builder)
{
    std::vector<KernelParameterNode*> parameters;

    appendParameters(builder, &parameters);

    return parameters;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

KernelParameterNode::KernelParameterNode(NodePtr node)
    : KernelNode(node)
{
}

KernelParameterNode::~KernelParameterNode()
{
}

const char*
KernelParameterNode::valueAttribute(KernelParameterType type)
{
    switch (type) {
    case KernelParameterType::Float:
        return kKernelParameterParamFloatValue;
    case KernelParameterType::Int:
        return kKernelParameterParamIntValue;
    case KernelParameterType::Toggle:
        return kKernelParameterParamToggleValue;
    case KernelParameterType::Vector:
        return kKernelParameterParamVectorValue;
    case KernelParameterType::Color:
        return kKernelParameterParamColorValue;
    case KernelParameterType::String:
        return kKernelParameterParamStringValue;
    case KernelParameterType::Ramp:
        return kKernelParameterParamRampValue;
    }

    return kKernelParameterParamFloatValue;
}

const char*
KernelParameterNode::readFunction(KernelParameterType type)
{
    switch (type) {
    case KernelParameterType::Float:
        return "chf";
    case KernelParameterType::Int:
    case KernelParameterType::Toggle:
        return "chi";
    case KernelParameterType::Vector:
    case KernelParameterType::Color:
        return "chv";
    case KernelParameterType::String:
        return "chs";
    case KernelParameterType::Ramp:
        return "chramp";
    }

    return "chf";
}

KernelParameterType
KernelParameterNode::getType() const
{
    const KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kKernelParameterParamType));

    return type ? (KernelParameterType)std::max(0, std::min(kTypeCount - 1, type->getValue())) : KernelParameterType::Float;
}

std::string
KernelParameterNode::getParameterName() const
{
    const KnobStringPtr name = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelParameterParamName));

    return name ? name->getValue() : getDefaultParameterName();
}

KnobIPtr
KernelParameterNode::getValueKnob() const
{
    return getAttributeKnob(valueAttribute(getType()));
}

KnobBoolPtr
KernelParameterNode::getShowOnBuilderPanelKnob() const
{
    return std::dynamic_pointer_cast<KnobBool>(getAttributeKnob(kKernelParameterParamShowOnBuilderPanel));
}

KnobIPtr
KernelParameterNode::getBuilderControl() const
{
    const KnobIPtr value = getValueKnob();
    const KnobIPtr master = value ? value->getAliasMaster() : KnobIPtr();
    const NetworkBuilder* builder = builderOf(*this);

    return (master && builder && (master->getHolder() == builder)) ? master : KnobIPtr();
}

std::string
KernelParameterNode::getNameProblem() const
{
    const NetworkBuilder* builder = builderOf(*this);
    const std::string name = getParameterName();

    if (name.empty()) {
        return "The parameter has no name.";
    }
    if (!builder) {
        return std::string();
    }
    std::string problem = geoWrangleParameterNameProblem(*builder, name);
    if (!problem.empty()) {
        return problem;
    }
    for (const KernelParameterNode* other : parametersOf(*builder)) {
        if (other == this) {
            break;
        }
        if (other->getParameterName() == name) {
            return "Another Parameter of the builder is already named '" + name + "'; give this one another name.";
        }
    }

    return std::string();
}

GeoKernelParameters
KernelParameterNode::readParameters(const NetworkBuilder& builder,
                                    double time,
                                    ViewIdx view)
{
    GeoKernelParameters parameters;

    for (const KernelParameterNode* parameter : parametersOf(builder)) {
        if (!parameter->getNameProblem().empty()) {
            continue;
        }
        const KnobIPtr knob = parameter->getValueKnob();
        GeoKernelParameter p;
        if (!knob) {
            continue;
        }
        switch (parameter->getType()) {
        case KernelParameterType::Ramp: {
            KnobParametric* ramp = dynamic_cast<KnobParametric*>(knob.get());
            const CurvePtr curve = ramp ? ramp->getParametricCurve(0) : CurvePtr();
            if (!curve) {
                continue;
            }
            const std::shared_ptr<const Curve> copy = curve->makeLockedCopy();
            p.kind = GeoKernelParameterKind::eRamp;
            p.ramp = [copy](double x) { return copy->getValueAt(x); };
            break;
        }
        case KernelParameterType::String: {
            KnobString* string = dynamic_cast<KnobString*>(knob.get());
            if (!string) {
                continue;
            }
            p.kind = GeoKernelParameterKind::eString;
            p.string = string->getValueAtTime(time, 0, view);
            break;
        }
        case KernelParameterType::Int: {
            KnobInt* integer = dynamic_cast<KnobInt*>(knob.get());
            if (!integer) {
                continue;
            }
            p.values[0] = integer->getValueAtTime(time, 0, view);
            break;
        }
        case KernelParameterType::Toggle: {
            KnobBool* toggle = dynamic_cast<KnobBool*>(knob.get());
            if (!toggle) {
                continue;
            }
            p.values[0] = toggle->getValueAtTime(time, 0, view) ? 1. : 0.;
            break;
        }
        case KernelParameterType::Float:
        case KernelParameterType::Vector:
        case KernelParameterType::Color: {
            KnobDoubleBase* number = dynamic_cast<KnobDoubleBase*>(knob.get());
            if (!number) {
                continue;
            }
            p.components = std::min(number->getDimension(), 3);
            for (int d = 0; d < p.components; ++d) {
                p.values[(std::size_t)d] = number->getValueAtTime(time, d, view);
            }
            break;
        }
        }
        parameters.emplace(parameter->getParameterName(), std::move(p));
    }

    return parameters;
} // readParameters

std::string
KernelParameterNode::expandCode(const std::function<std::string(const std::string&)>& input,
                                const std::function<std::string(const std::string&)>& output) const
{
    const KernelParameterType type = getType();
    std::string call = std::string(readFunction(type)) + "(" + quoted(getParameterName());

    if (type == KernelParameterType::Ramp) {
        std::string position;
        const std::vector<std::string> ports = getPorts();
        const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), kKernelParameterParamPosition);
        if (getNode() && (port != ports.end()) && networkInputOf(*getNode(), (int)(port - ports.begin()))) {
            position = input(kKernelParameterParamPosition);
        } else if (const KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(getAttributeKnob(kKernelParameterParamPosition))) {
            position = floatLiteral(knob->getValue());
        } else {
            position = "0.0";
        }
        call += ", " + position;
    }

    return output(kKernelParameterValueOutput) + " = " + call + ");\n";
}

const std::vector<OutputPortDescriptor>&
KernelParameterNode::getOutputPorts() const
{
    return outputsOf(getType());
}

std::string
KernelParameterNode::getDefaultParameterName() const
{
    std::string base = NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(getScriptName_mt_safe());
    if (base.empty()) {
        base = kKernelParameterFallbackName;
    }
    const NetworkBuilder* builder = builderOf(*this);
    if (!builder) {
        return base;
    }
    std::string candidate = base;
    for (int n = 2;; ++n) {
        bool taken = false;
        for (const KernelParameterNode* other : parametersOf(*builder)) {
            const KnobStringPtr name = (other != this) ? std::dynamic_pointer_cast<KnobString>(other->getAttributeKnob(kKernelParameterParamName)) : KnobStringPtr();
            if (name && (name->getValue() == candidate)) {
                taken = true;
                break;
            }
        }
        if (!taken) {
            return candidate;
        }
        candidate = base + "_" + std::to_string(n);
    }
}

void
KernelParameterNode::initializeKnobs()
{
    KernelNode::initializeKnobs();
    if (const KnobStringPtr value = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelParameterParamStringValue))) {
        value->setAnimationEnabled(true);
    }
    if (const KnobStringPtr name = std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelParameterParamName))) {
        name->setDefaultValue(getDefaultParameterName());
    }
    if (const KnobIPtr type = getAttributeKnob(kKernelParameterParamType)) {
        type->setAnimationEnabled(false);
    }
    refreshValueKnobs();
    if (const NodePtr node = getNode()) {
        QObject::connect(node.get(), &Node::deactivated, this, [this]() {
            releaseBuilderControl();
            syncSiblings();
        });
        QObject::connect(node.get(), &Node::activated, this, [this]() {
            syncBuilderControl();
            syncSiblings();
        });
    }
}

void
KernelParameterNode::onKnobsLoaded()
{
    KernelNode::onKnobsLoaded();
    refreshValueKnobs();
}

void
KernelParameterNode::onEffectCreated(bool /*mayCreateFileDialog*/,
                                     const CreateNodeArgs& /*args*/)
{
    followSceneNodeRename(std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelParameterParamName)), getDefaultParameterName());
    syncBuilderControl();
}

void
KernelParameterNode::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(std::dynamic_pointer_cast<KnobString>(getAttributeKnob(kKernelParameterParamName)), getDefaultParameterName());
}

bool
KernelParameterNode::knobChanged(KnobI* k,
                                 ValueChangedReasonEnum reason,
                                 ViewSpec view,
                                 double time,
                                 bool originatedFromMainThread)
{
    if (KernelNode::knobChanged(k, reason, view, time, originatedFromMainThread)) {
        return true;
    }
    if (!onMainThread()) {
        return false;
    }
    const KnobIPtr type = getAttributeKnob(kKernelParameterParamType);
    if (type && (k == type.get())) {
        refreshValueKnobs();
        refreshPositionPort();
        syncBuilderControl();
        if (const NodePtr node = getNode()) {
            Q_EMIT node->outputsChanged();
        }

        return true;
    }
    const KnobIPtr name = getAttributeKnob(kKernelParameterParamName);
    if (name && (k == name.get())) {
        syncBuilderControl();
        syncSiblings();

        return true;
    }
    const KnobIPtr show = getAttributeKnob(kKernelParameterParamShowOnBuilderPanel);
    if (show && (k == show.get())) {
        syncBuilderControl();

        return true;
    }

    return false;
}

void
KernelParameterNode::followPipeInput(const PortDescriptor& input,
                                     const std::vector<std::string>& inputTargets)
{
    const KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kKernelParameterParamType));
    if (!typeKnob) {
        return;
    }
    std::vector<KernelParameterType> candidates;
    switch (input.typeClass) {
    case PortTypeClass::Float:
        candidates.push_back(KernelParameterType::Float);
        break;
    case PortTypeClass::Int:
        candidates.push_back(KernelParameterType::Int);
        break;
    case PortTypeClass::Vector3:
    case PortTypeClass::Normal:
    case PortTypeClass::Point:
        candidates.push_back(KernelParameterType::Vector);
        break;
    case PortTypeClass::String:
        candidates.push_back(KernelParameterType::String);
        break;
    default:
        break;
    }
    for (int t = 0; t < kTypeCount; ++t) {
        candidates.push_back((KernelParameterType)t);
    }
    for (KernelParameterType type : candidates) {
        if (canConnectPorts(layout().targets, outputsOf(type).front(), inputTargets, input)) {
            if (type != getType()) {
                typeKnob->setValue((int)type);
            }

            return;
        }
    }
}

void
KernelParameterNode::refreshValueKnobs()
{
    const KernelParameterType current = getType();

    for (int t = 0; t < kTypeCount; ++t) {
        if (const KnobIPtr knob = getAttributeKnob(valueAttribute((KernelParameterType)t))) {
            knob->setSecret((KernelParameterType)t != current);
        }
    }
    if (const KnobIPtr position = getAttributeKnob(kKernelParameterParamPosition)) {
        position->setSecret(current != KernelParameterType::Ramp);
    }
}

void
KernelParameterNode::refreshPositionPort()
{
    const std::vector<std::string> ports = getPorts();
    const bool shown = std::find(ports.begin(), ports.end(), kKernelParameterParamPosition) != ports.end();
    const bool ramp = getType() == KernelParameterType::Ramp;

    if (ramp && !shown) {
        (void)showPort(kKernelParameterParamPosition);
    } else if (!ramp && shown) {
        (void)hidePort(kKernelParameterParamPosition);
    }
}

void
KernelParameterNode::syncBuilderControl()
{
    const NodePtr node = getNode();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();

    // A load restores the controls and their aliases itself.
    if (!node || !node->isNodeCreated() || !project || project->isLoadingProject()) {
        return;
    }
    const std::shared_ptr<NetworkBuilder> builder = topBuilderOf(*node);
    if (!builder) {
        return;
    }
    const KnobBoolPtr show = getShowOnBuilderPanelKnob();
    const std::string problem = getNameProblem();
    const bool shown = show && show->getValue() && node->isActivated() && problem.empty();
    const std::string name = getParameterName();
    const KnobIPtr active = getValueKnob();
    const KnobHolder* builderHolder = builder.get();

    for (int t = 0; t < kTypeCount; ++t) {
        const KnobIPtr knob = getAttributeKnob(valueAttribute((KernelParameterType)t));
        const KnobIPtr master = knob ? knob->getAliasMaster() : KnobIPtr();
        if (!master || (master->getHolder() != builderHolder)) {
            continue;
        }
        if (shown && (knob == active) && (master->getName() == name)) {
            continue;
        }
        (void)knob->setKnobAsAliasOfThis(master, false);
        if (master->getAliasesOfThis().empty()) {
            builder->deleteKnob(master.get(), true);
        }
    }

    std::string warning = problem;
    if (warning.empty() && shown && active && !active->getAliasMaster()) {
        if (builder->getKnobByName(name)) {
            warning = "The builder already has a control named '" + name + "': rename this Parameter to show it on the builder's panel.";
        } else {
            KnobIPtr control;
            try {
                control = active->createDuplicateOnHolder(builder.get(), KnobPagePtr(), KnobGroupPtr(), -1, true, name, name, active->getHintToolTip(), true, true);
            } catch (const std::exception& e) {
                warning = e.what();
            }
            if (!control && warning.empty()) {
                warning = "Could not show the parameter '" + name + "' on the builder's panel.";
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
KernelParameterNode::syncSiblings()
{
    const NetworkBuilder* builder = builderOf(*this);
    if (!builder) {
        return;
    }
    for (KernelParameterNode* other : parametersOf(*builder)) {
        if (other != this) {
            other->syncBuilderControl();
        }
    }
}

void
KernelParameterNode::releaseBuilderControl()
{
    const NodePtr node = getNode();
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!node || !project || project->isLoadingProject() || project->isProjectClosing()) {
        return;
    }
    const std::shared_ptr<NetworkBuilder> builder = topBuilderOf(*node);
    const NodePtr builderNode = builder ? builder->getNode() : NodePtr();
    // A builder being deleted takes its controls with it, and gets them back when undone.
    if (!builderNode || !builderNode->isActivated() || builder->getIsDeactivatingGroup()) {
        return;
    }
    const KnobHolder* builderHolder = builder.get();
    for (int t = 0; t < kTypeCount; ++t) {
        const KnobIPtr knob = getAttributeKnob(valueAttribute((KernelParameterType)t));
        const KnobIPtr master = knob ? knob->getAliasMaster() : KnobIPtr();
        if (!master || (master->getHolder() != builderHolder) || (master->getAliasesOfThis().size() > 1)) {
            continue;
        }
        (void)knob->setKnobAsAliasOfThis(master, false);
        builder->deleteKnob(master.get(), true);
    }
}

namespace {

NetworkNodeLayout
kernelParameterLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_KERNEL_PARAMETER;
    layout.label = "Parameter";
    layout.description = "A value the kernel reads by name with the ch function of its type, such as chf(\"name\"). "
                         "Show On Builder Panel adds a control for it to the builder's panel. Changing or animating "
                         "the value does not rebuild the kernel.";
    layout.category = "Context";
    layout.grouping = std::string(kKernelNodeGroup) + "/Context";
    layout.targets = { kKernelTarget };
    layout.pages = { kParameterPage };
    layout.searchAliases = { "parameter", "ch", "chf", "chramp", "control", "value" };
    layout.buildEffect = &KernelParameterNode::BuildEffect;

    NetworkAttribute type;
    type.name = kKernelParameterParamType;
    type.label = "Type";
    type.hint = "The type of the value, which decides the ch function that reads it and the type of the output.";
    type.page = kParameterPage;
    type.knob = NetworkKnobKind::Choice;
    type.choices = {
        { "float", "Float", "float" },
        { "int", "Int", "int" },
        { "toggle", "Toggle", "toggle" },
        { "vector", "Vector", "vector" },
        { "color", "Color", "color" },
        { "string", "String", "string" },
        { "ramp", "Ramp", "ramp" },
    };
    layout.attributes.push_back(type);

    NetworkAttribute name;
    name.name = kKernelParameterParamName;
    name.label = "Parameter Name";
    name.hint = "The name the kernel reads the value by, and the name of the builder's control when the parameter "
                "is shown on its panel. It defaults to the node's name. It must be letters, digits and underscores, "
                "must not be the name of one of the builder's own controls, and must not repeat that of another Parameter.";
    name.page = kParameterPage;
    name.knob = NetworkKnobKind::String;
    name.defaultText = kKernelParameterFallbackName;
    layout.attributes.push_back(name);

    NetworkAttribute show;
    show.name = kKernelParameterParamShowOnBuilderPanel;
    show.label = "Show On Builder Panel";
    show.hint = "Adds a control for the value to the builder's panel, named after the parameter: editing either edits both.";
    show.page = kParameterPage;
    show.knob = NetworkKnobKind::Bool;
    show.defaults = { 1. };
    layout.attributes.push_back(show);

    NetworkAttribute floatValue = valueAttributeOf(KernelParameterType::Float, "Float Value", NetworkKnobKind::Double, 1, "The value, for a Float parameter.");
    floatValue.hasDisplayMinimum = true;
    floatValue.displayMinimum = 0.;
    floatValue.hasDisplayMaximum = true;
    floatValue.displayMaximum = 1.;
    layout.attributes.push_back(floatValue);

    NetworkAttribute intValue = valueAttributeOf(KernelParameterType::Int, "Int Value", NetworkKnobKind::Int, 1, "The value, for an Int parameter.");
    intValue.hasDisplayMinimum = true;
    intValue.displayMinimum = 0.;
    intValue.hasDisplayMaximum = true;
    intValue.displayMaximum = 10.;
    layout.attributes.push_back(intValue);

    layout.attributes.push_back(valueAttributeOf(KernelParameterType::Toggle, "Toggle Value", NetworkKnobKind::Bool, 1, "The value, for a Toggle parameter: 1 when on, 0 when off."));

    NetworkAttribute vectorValue = valueAttributeOf(KernelParameterType::Vector, "Vector Value", NetworkKnobKind::Double, 3, "The value, for a Vector parameter.");
    vectorValue.dimensionNames = { "x", "y", "z" };
    vectorValue.hasDisplayMinimum = true;
    vectorValue.displayMinimum = -1.;
    vectorValue.hasDisplayMaximum = true;
    vectorValue.displayMaximum = 1.;
    layout.attributes.push_back(vectorValue);

    NetworkAttribute colorValue = valueAttributeOf(KernelParameterType::Color, "Color Value", NetworkKnobKind::Color, 3, "The value, for a Color parameter, read as a vector of its red, green and blue.");
    colorValue.defaults = { 0.8, 0.8, 0.8 };
    colorValue.hasDisplayMinimum = true;
    colorValue.displayMinimum = 0.;
    colorValue.hasDisplayMaximum = true;
    colorValue.displayMaximum = 1.;
    layout.attributes.push_back(colorValue);

    layout.attributes.push_back(valueAttributeOf(KernelParameterType::String, "String Value", NetworkKnobKind::String, 1, "The value, for a String parameter."));

    layout.attributes.push_back(valueAttributeOf(KernelParameterType::Ramp, "Ramp Value", NetworkKnobKind::Parametric, 1, "The curve over 0 to 1, for a Ramp parameter."));

    NetworkAttribute position = valueAttributeOf(KernelParameterType::Float, "Position", NetworkKnobKind::Double, 1, "Where a Ramp parameter is read, from 0 to 1.");
    position.name = kKernelParameterParamPosition;
    position.linkable = true;
    position.port.attribute = kKernelParameterParamPosition;
    position.port.page = kParameterPage;
    position.port.type = "float";
    position.port.typeClass = PortTypeClass::Float;
    position.port.varying = true;
    layout.attributes.push_back(position);

    layout.outputs = outputsOf(KernelParameterType::Float);
    for (int t = 0; t < kTypeCount; ++t) {
        layout.possibleOutputs.push_back(outputsOf((KernelParameterType)t).front());
    }

    return layout;
} // kernelParameterLayout

} // namespace

void
registerKernelParameterPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* added = NetworkNode::addLayout(kernelParameterLayout())) {
            (void)NetworkNode::registerPlugin(*added);
        }
    });
}

NATRON_NAMESPACE_EXIT
