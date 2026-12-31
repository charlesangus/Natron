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

#include "ShaderPlaceholder.h"

#include <algorithm>
#include <sstream>

#include <QCoreApplication>
#include <QThread>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/PortDescriptor.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// A name or type with a tab or line break would break the list: those characters are dropped.
std::string
cleaned(const std::string& text)
{
    std::string ret;

    for (char c : text) {
        if ((c != '\t') && (c != '\n') && (c != '\r')) {
            ret.push_back(c);
        }
    }

    return ret;
}

std::string
encodeOutputs(const std::vector<OutputPortDescriptor>& outputs)
{
    std::string ret;

    for (const OutputPortDescriptor& output : outputs) {
        if (!ret.empty()) {
            ret.push_back('\n');
        }
        ret += cleaned(output.name) + '\t' + cleaned(output.type);
    }

    return ret;
}

std::vector<OutputPortDescriptor>
decodeOutputs(const std::string& text)
{
    std::vector<OutputPortDescriptor> ret;
    std::istringstream stream(text);
    std::string line;

    while (std::getline(stream, line)) {
        const std::size_t tab = line.find('\t');
        OutputPortDescriptor output;

        output.name = line.substr(0, tab);
        output.type = (tab == std::string::npos) ? std::string() : line.substr(tab + 1);
        if (output.name.empty()) {
            continue;
        }
        output.typeClass = portTypeClassFor(kShaderTargetMaterialX, output.type);
        output.targets = { kShaderTargetMaterialX };
        ret.push_back(output);
    }

    return ret;
}

KnobStringPtr
stringKnob(const ShaderPlaceholder& node,
           const char* attribute)
{
    return std::dynamic_pointer_cast<KnobString>(node.getAttributeKnob(attribute));
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

ShaderPlaceholder::ShaderPlaceholder(NodePtr node)
    : NetworkNode(node)
    , _historyMutex()
    , _history()
    , _outputs(nullptr)
{
    _history.emplace_back();
    _outputs.store(&_history.back(), std::memory_order_release);
}

ShaderPlaceholder::~ShaderPlaceholder()
{
}

void
ShaderPlaceholder::initializeKnobs()
{
    NetworkNode::initializeKnobs();
    if (const KnobStringPtr path = stringKnob(*this, kShaderPlaceholderParamPrimPath)) {
        path->setAllDimensionsEnabled(false);
    }
    if (const KnobStringPtr id = stringKnob(*this, kShaderPlaceholderParamShaderId)) {
        id->setAllDimensionsEnabled(false);
    }
    if (const KnobStringPtr outputs = stringKnob(*this, kShaderPlaceholderParamOutputs)) {
        outputs->setEvaluateOnChange(false);
        outputs->setSecret(true);
    }
}

void
ShaderPlaceholder::onKnobsLoaded()
{
    NetworkNode::onKnobsLoaded();
    refreshOutputs();
}

bool
ShaderPlaceholder::knobChanged(KnobI* k,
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
    const KnobStringPtr outputs = stringKnob(*this, kShaderPlaceholderParamOutputs);
    if (outputs && (k == outputs.get())) {
        refreshOutputs();

        return true;
    }

    return false;
}

void
ShaderPlaceholder::refreshOutputs()
{
    const KnobStringPtr knob = stringKnob(*this, kShaderPlaceholderParamOutputs);
    const std::vector<OutputPortDescriptor> next = decodeOutputs(knob ? knob->getValue() : std::string());
    {
        std::lock_guard<std::mutex> lock(_historyMutex);
        if (next == *_outputs.load(std::memory_order_acquire)) {
            return;
        }
        _history.push_back(next);
        _outputs.store(&_history.back(), std::memory_order_release);
    }
    if (const NodePtr node = getNode()) {
        Q_EMIT node->outputsChanged();
    }
}

const std::vector<OutputPortDescriptor>&
ShaderPlaceholder::getOutputPorts() const
{
    return *_outputs.load(std::memory_order_acquire);
}

void
ShaderPlaceholder::setPlaceholderShape(const std::string& primPath,
                                       const std::string& shaderId,
                                       const std::vector<OutputPortDescriptor>& outputs)
{
    if (const KnobStringPtr path = stringKnob(*this, kShaderPlaceholderParamPrimPath)) {
        path->setValue(primPath);
    }
    if (const KnobStringPtr id = stringKnob(*this, kShaderPlaceholderParamShaderId)) {
        id->setValue(shaderId);
    }
    if (const KnobStringPtr knob = stringKnob(*this, kShaderPlaceholderParamOutputs)) {
        knob->setValue(encodeOutputs(outputs));
    }
    refreshOutputs();
}

std::string
ShaderPlaceholder::getPrimPath() const
{
    const KnobStringPtr knob = stringKnob(*this, kShaderPlaceholderParamPrimPath);

    return knob ? knob->getValue() : std::string();
}

std::string
ShaderPlaceholder::getPlaceholderShaderId() const
{
    const KnobStringPtr knob = stringKnob(*this, kShaderPlaceholderParamShaderId);

    return knob ? knob->getValue() : std::string();
}

NetworkNodeLayout
shaderPlaceholderLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_NATRON_SHADERPLACEHOLDER;
    layout.label = "Placeholder";
    layout.description = "A shader of the material that has no node here: its prim is left as it is, "
                         "and shaders connected to its outputs read them from the prim.";
    layout.grouping = "Shader";
    layout.targets = { kShaderTargetMaterialX };
    layout.unlisted = true;
    layout.buildEffect = &ShaderPlaceholder::BuildEffect;

    NetworkAttribute primPath;
    primPath.name = kShaderPlaceholderParamPrimPath;
    primPath.label = "Prim Path";
    primPath.hint = "The prim of the stage this placeholder stands for.";
    primPath.knob = NetworkKnobKind::String;
    layout.attributes.push_back(primPath);

    NetworkAttribute shaderId;
    shaderId.name = kShaderPlaceholderParamShaderId;
    shaderId.label = "Shader Id";
    shaderId.hint = "The info:id of the shader, which has no node here.";
    shaderId.knob = NetworkKnobKind::String;
    layout.attributes.push_back(shaderId);

    NetworkAttribute outputs;
    outputs.name = kShaderPlaceholderParamOutputs;
    outputs.label = "Outputs";
    outputs.knob = NetworkKnobKind::String;
    layout.attributes.push_back(outputs);

    return layout;
}

void
registerShaderPlaceholderPlugin()
{
    static bool done = false;

    if (done) {
        return;
    }
    done = true;
    const NetworkNodeLayout* layout = NetworkNode::addLayout(shaderPlaceholderLayout());
    if (layout) {
        (void)NetworkNode::registerPlugin(*layout);
    }
}

NATRON_NAMESPACE_EXIT
