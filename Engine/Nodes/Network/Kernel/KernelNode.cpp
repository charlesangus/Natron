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

#include "KernelNode.h"

#include <algorithm>

#include <QCoreApplication>
#include <QThread>

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/PortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

NodePtr
throughDots(NodePtr node)
{
    while (node && (node->getPluginID() == PLUGINID_NATRON_DOT)) {
        node = node->getRealInput(0);
    }

    return node;
}

bool
onMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

KernelNode::KernelNode(NodePtr node)
    : NetworkNode(node)
    , _spec(findKernelNodeSpec(layout().pluginId))
    , _active(0)
    , _upstreamConnections()
{
}

KernelNode::~KernelNode()
{
    for (const QMetaObject::Connection& connection : _upstreamConnections) {
        QObject::disconnect(connection);
    }
}

const KernelSignature*
KernelNode::getActiveSignature() const
{
    if (!_spec || _spec->signatures.empty()) {
        return nullptr;
    }
    const int active = std::clamp(_active.load(), 0, (int)_spec->signatures.size() - 1);

    return &_spec->signatures[active];
}

bool
KernelNode::isSignatureAuto() const
{
    return chosenSignature() < 0;
}

std::string
KernelNode::expandCode(const std::function<std::string(const std::string&)>& input,
                       const std::function<std::string(const std::string&)>& output) const
{
    const KernelSignature* signature = getActiveSignature();

    return signature ? expandKernelTemplate(signature->pieces, input, output) : std::string();
}

const std::vector<OutputPortDescriptor>&
KernelNode::getOutputPorts() const
{
    const KernelSignature* signature = getActiveSignature();

    return signature ? signature->outputs : NetworkNode::getOutputPorts();
}

bool
KernelNode::hasVaryingOutputs() const
{
    return _spec && (_spec->signatures.size() > 1);
}

PortDescriptor
KernelNode::describeInputPort(const NetworkAttribute& attribute) const
{
    const KernelSignature* signature = getActiveSignature();

    return signature ? portUnder(*signature, attribute) : attribute.port;
}

bool
KernelNode::hasVaryingInputs() const
{
    if (!_spec || (_spec->signatures.size() < 2)) {
        return false;
    }

    return std::any_of(_spec->signatures.begin(), _spec->signatures.end(), [](const KernelSignature& signature) { return !signature.inputs.empty(); });
}

PortDescriptor
KernelNode::portUnder(const KernelSignature& signature,
                      const NetworkAttribute& attribute) const
{
    PortDescriptor port = attribute.port;
    const std::map<std::string, std::string>::const_iterator it = signature.inputs.find(attribute.name);

    if (it != signature.inputs.end()) {
        port.type = it->second;
        const std::map<std::string, PortTypeClass>::const_iterator typeClass = kernelPortTypeTable().find(it->second);
        port.typeClass = (typeClass == kernelPortTypeTable().end()) ? PortTypeClass::Custom : typeClass->second;
    }

    return port;
}

int
KernelNode::chosenSignature() const
{
    if (!_spec || _spec->signatures.empty()) {
        return 0;
    }
    const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kKernelNodeParamSignature));
    if (!knob) {
        return 0;
    }
    int choice = knob->getValue();
    if (_spec->hasAuto) {
        if (choice <= 0) {
            return -1;
        }
        --choice;
    }

    return std::clamp(choice, 0, (int)_spec->signatures.size() - 1);
}

std::vector<KernelNode::ConnectedInput>
KernelNode::connectedInputs(const std::string& excluded) const
{
    std::vector<ConnectedInput> ret;
    const NodePtr node = getNode();
    const std::vector<std::string> ports = getPorts();

    for (int i = 0; node && (i < (int)ports.size()); ++i) {
        if (ports[i] == excluded) {
            continue;
        }
        const NodePtr upstream = throughDots(node->getInput(i));
        const NetworkNode* network = upstream ? dynamic_cast<const NetworkNode*>(upstream->getEffectInstance().get()) : nullptr;
        const NetworkAttribute* attribute = findAttribute(ports[i]);
        const OutputPortDescriptor* output = network ? network->findOutput(getOutputForInput(ports[i])) : nullptr;
        if (attribute && output) {
            ret.push_back(ConnectedInput { attribute, *output, network->layout().targets });
        }
    }

    return ret;
}

int
KernelNode::firstSignatureTaking(const std::vector<ConnectedInput>& inputs,
                                 bool exact) const
{
    const int count = _spec ? (int)_spec->signatures.size() : 0;

    for (int s = 0; s < count; ++s) {
        const KernelSignature& signature = _spec->signatures[s];
        const bool takes = std::all_of(inputs.begin(), inputs.end(), [&](const ConnectedInput& input) {
            const PortDescriptor port = portUnder(signature, *input.attribute);
            return exact ? (port.type == input.output.type) : canConnectPorts(input.targets, input.output, layout().targets, port);
        });
        if (takes) {
            return s;
        }
    }

    return -1;
}

int
KernelNode::resolveSignature() const
{
    const int chosen = chosenSignature();

    if (chosen >= 0) {
        return chosen;
    }
    const std::vector<ConnectedInput> inputs = connectedInputs(std::string());
    if (inputs.empty()) {
        return 0;
    }
    int ret = firstSignatureTaking(inputs, true);
    if (ret < 0) {
        ret = firstSignatureTaking(inputs, false);
    }

    return std::max(ret, 0);
}

bool
KernelNode::acceptsInput(const NetworkAttribute& attribute,
                         const std::vector<std::string>& outputTargets,
                         const OutputPortDescriptor& output,
                         const std::vector<std::string>& inputTargets,
                         std::string* reason) const
{
    if (!_spec || (chosenSignature() >= 0)) {
        return NetworkNode::acceptsInput(attribute, outputTargets, output, inputTargets, reason);
    }
    std::vector<ConnectedInput> inputs = connectedInputs(attribute.name);
    const bool converts = std::any_of(_spec->signatures.begin(), _spec->signatures.end(), [&](const KernelSignature& signature) {
        return canConnectPorts(outputTargets, output, inputTargets, portUnder(signature, attribute));
    });
    if (converts) {
        inputs.push_back(ConnectedInput { &attribute, output, outputTargets });
        if (firstSignatureTaking(inputs, false) >= 0) {
            return true;
        }
    }
    if (reason) {
        *reason = "no signature of the node takes " + output.type + " here";
    }

    return false;
}

void
KernelNode::refreshSignature()
{
    applySignature(resolveSignature(), false);
}

void
KernelNode::applySignature(int signature,
                           bool force)
{
    const int previous = _active.exchange(signature);

    refreshValueKnobs();
    watchUpstreams();
    if (force || (previous != signature)) {
        refreshInputPorts();
    }
}

void
KernelNode::refreshValueKnobs()
{
    const KernelSignature* active = getActiveSignature();

    if (!active || (_spec->signatures.size() < 2)) {
        return;
    }
    for (const NetworkAttribute& attribute : layout().attributes) {
        if (attribute.linkable || (attribute.knob == NetworkKnobKind::None)) {
            continue;
        }
        const bool read = std::any_of(_spec->signatures.begin(), _spec->signatures.end(), [&attribute](const KernelSignature& signature) {
            return signature.reads.count(attribute.name) != 0;
        });
        if (!read) {
            continue;
        }
        if (const KnobIPtr knob = getAttributeKnob(attribute.name)) {
            knob->setSecret(active->reads.count(attribute.name) == 0);
        }
    }
}

void
KernelNode::watchUpstreams()
{
    for (const QMetaObject::Connection& connection : _upstreamConnections) {
        QObject::disconnect(connection);
    }
    _upstreamConnections.clear();
    const NodePtr node = getNode();
    if (!node || !isSignatureAuto()) {
        return;
    }
    const int count = (int)getPorts().size();
    for (int i = 0; i < count; ++i) {
        const NodePtr upstream = throughDots(node->getInput(i));
        if (upstream && dynamic_cast<const NetworkNode*>(upstream->getEffectInstance().get())) {
            _upstreamConnections.push_back(QObject::connect(upstream.get(), &Node::outputsChanged, this, [this]() { refreshSignature(); }));
        }
    }
}

void
KernelNode::followPipeInput(const PortDescriptor& input,
                            const std::vector<std::string>& inputTargets)
{
    const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(getAttributeKnob(kKernelNodeParamSignature));

    if (!knob || !_spec) {
        return;
    }
    const int count = (int)_spec->signatures.size();
    for (int pass = 0; pass < 2; ++pass) {
        for (int s = 0; s < count; ++s) {
            const std::vector<OutputPortDescriptor>& outputs = _spec->signatures[s].outputs;
            const bool feeds = std::any_of(outputs.begin(), outputs.end(), [&](const OutputPortDescriptor& output) {
                return ((pass == 1) || (output.type == input.type)) && canConnectPorts(layout().targets, output, inputTargets, input);
            });
            if (!feeds) {
                continue;
            }
            if (s != _active.load()) {
                knob->setValue(_spec->hasAuto ? (s + 1) : s);
            }

            return;
        }
    }
}

void
KernelNode::initializeKnobs()
{
    NetworkNode::initializeKnobs();
    if (const KnobIPtr knob = getAttributeKnob(kKernelNodeParamSignature)) {
        knob->setAnimationEnabled(false);
    }
    if (const NodePtr node = getNode()) {
        const auto refresh = [this]() {
            if (onMainThread()) {
                refreshSignature();
            }
        };
        QObject::connect(node.get(), &Node::inputChanged, this, refresh);
        QObject::connect(node.get(), &Node::inputsInitialized, this, refresh);
        QObject::connect(node.get(), &Node::connectionsCommitted, this, refresh);
    }
    applySignature(resolveSignature(), true);
}

void
KernelNode::onKnobsLoaded()
{
    NetworkNode::onKnobsLoaded();
    applySignature(resolveSignature(), true);
}

bool
KernelNode::knobChanged(KnobI* k,
                        ValueChangedReasonEnum reason,
                        ViewSpec view,
                        double time,
                        bool originatedFromMainThread)
{
    if (NetworkNode::knobChanged(k, reason, view, time, originatedFromMainThread)) {
        return true;
    }
    if (!onMainThread()) {
        return false;
    }
    const KnobIPtr signature = getAttributeKnob(kKernelNodeParamSignature);
    if (signature && (k == signature.get())) {
        refreshSignature();

        return true;
    }

    return false;
}

NATRON_NAMESPACE_EXIT
