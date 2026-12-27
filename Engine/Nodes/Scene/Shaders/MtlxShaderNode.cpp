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

#include "MtlxShaderNode.h"

#include <algorithm>
#include <list>
#include <set>
#include <stdexcept>
#include <variant>

#include <QCoreApplication>
#include <QThread>
#include <QTimer>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/UndoCommand.h"

#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

struct MtlxShaderNode::TypeState {
    struct Input {
        std::string label;
        // The node the input is connected to, a Dot or the source.
        NodeWPtr node;
        std::string output;
    };

    struct Output {
        NodeWPtr downstream;
        std::string label;
        // What the downstream input is connected to: this node, or a Dot leading to it.
        NodeWPtr node;
        std::string output;
    };

    int variant = 0;
    bool typeSet = false;
    std::string authoredId;
    std::vector<std::string> ports;
    // By attribute name.
    std::vector<std::pair<std::string, Serialization::KnobSerialization>> knobs;
    std::vector<Input> inputs;
    std::vector<Output> outputs;
    std::string warning;
};

NATRON_NAMESPACE_ANONYMOUS_ENTER

const NetworkAttribute*
attributeIn(const NetworkNodeLayout& layout,
            const std::string& name)
{
    for (const NetworkAttribute& attribute : layout.attributes) {
        if (attribute.name == name) {
            return &attribute;
        }
    }

    return nullptr;
}

const OutputPortDescriptor*
outputIn(const NetworkNodeLayout& layout,
         const std::string& name)
{
    if (name.empty()) {
        return layout.outputs.empty() ? nullptr : &layout.outputs.front();
    }
    for (const OutputPortDescriptor& output : layout.outputs) {
        if (output.name == name) {
            return &output;
        }
    }

    return nullptr;
}

bool
holdsReals(NetworkKnobKind kind)
{
    return (kind == NetworkKnobKind::Double) || (kind == NetworkKnobKind::Color);
}

bool
sameChoices(const NetworkAttribute& a,
            const NetworkAttribute& b)
{
    if (a.choices.size() != b.choices.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.choices.size(); ++i) {
        if (a.choices[i].id != b.choices[i].id) {
            return false;
        }
    }

    return true;
}

// Whether input label of a node with layout takes output outputName of upstream.
bool
variantTakes(const NetworkNodeLayout& layout,
             const std::string& label,
             const NetworkNode& upstream,
             const std::string& outputName)
{
    const NetworkAttribute* attribute = attributeIn(layout, label);
    const OutputPortDescriptor* output = upstream.findOutput(outputName);

    if (!attribute || !attribute->linkable || attribute->image || !output) {
        return false;
    }
    const std::vector<std::string>& targets = attribute->targets.empty() ? layout.targets : attribute->targets;

    return portTargetsShared(upstream.layout().targets, targets) && canConnectPorts(upstream.layout().targets, *output, targets, attribute->port);
}

// Whether output outputName of a node with layout feeds input label of downstream.
bool
variantFeeds(const NetworkNodeLayout& layout,
             const std::string& outputName,
             const NetworkNode& downstream,
             const std::string& label)
{
    const OutputPortDescriptor* output = outputIn(layout, outputName);
    const NetworkAttribute* attribute = downstream.findAttribute(label);

    if (!output || !attribute || attribute->image) {
        return false;
    }
    const std::vector<std::string>& targets = attribute->targets.empty() ? downstream.layout().targets : attribute->targets;
    if (!portTargetsShared(layout.targets, targets)) {
        return false;
    }
    for (const PortDescriptor& port : downstream.acceptedInputPorts(*attribute)) {
        if (canConnectPorts(layout.targets, *output, targets, port)) {
            return true;
        }
    }

    return false;
}

const NetworkNode*
networkNodeOf(const NodePtr& node)
{
    return node ? dynamic_cast<const NetworkNode*>(node->getEffectInstance().get()) : nullptr;
}

NetworkNode*
mutableNetworkNodeOf(const NodePtr& node)
{
    return node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;
}

int
portIndex(const std::vector<std::string>& ports,
          const std::string& label)
{
    const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), label);

    return (it == ports.end()) ? -1 : (int)(it - ports.begin());
}

/**
 * @brief Undoes and redoes a change of a MaterialX node's Type, applying the node's states from
 * before and after it.
 **/
class MtlxShaderNodeTypeCommand
    : public UndoCommand {
public:
    MtlxShaderNodeTypeCommand(const NodePtr& node,
                              const MtlxShaderNode::TypeState& before,
                              const MtlxShaderNode::TypeState& after,
                              const std::string& text)
        : UndoCommand(text)
        , _node(node)
        , _before(before)
        , _after(after)
    {
    }

    virtual void redo() OVERRIDE FINAL
    {
        apply(_after);
    }

    virtual void undo() OVERRIDE FINAL
    {
        apply(_before);
    }

private:
    void apply(const MtlxShaderNode::TypeState& state)
    {
        NodePtr node = _node.lock();
        MtlxShaderNode* effect = node ? dynamic_cast<MtlxShaderNode*>(node->getEffectInstance().get()) : nullptr;
        if (effect) {
            effect->applyTypeState(state);
        }
    }

    NodeWPtr _node;
    MtlxShaderNode::TypeState _before;
    MtlxShaderNode::TypeState _after;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
MtlxShaderNode::BuildEffect(NodePtr node)
{
    return new MtlxShaderNode(node);
}

MtlxShaderNode::MtlxShaderNode(NodePtr node)
    : NetworkNode(node)
    , _variants(nullptr)
    , _variant(0)
    , _typeKnob()
    , _typeSetKnob()
    , _authoredIdKnob()
    , _sourcePrimKnob()
    , _colorSpacesKnob()
    , _keptInputsKnob()
    , _settingType(false)
    , _applyingTypeState(false)
    , _guiRefreshPending(false)
{
    _variants = findMtlxNodeVariants(layout().pluginId);
}

MtlxShaderNode::~MtlxShaderNode()
{
}

bool
MtlxShaderNode::isTypeSet() const
{
    KnobBoolPtr typeSet = _typeSetKnob.lock();

    return typeSet && typeSet->getValue();
}

void
MtlxShaderNode::initializeKnobs()
{
    NetworkNode::initializeKnobs();

    KnobChoicePtr type = createKnob<KnobChoice>(tr("Node Type").toStdString());
    type->setName(kMtlxShaderNodeParamType);
    type->setHintToolTip(tr("The MaterialX nodedef the node is: its inputs' and outputs' types. Until it is set, the "
                            "first connection to the node sets it. Changing it cuts the connections that no longer "
                            "type-check.")
                             .toStdString());
    std::vector<ChoiceOption> options;
    if (_variants) {
        for (const MtlxNodeVariant& variant : *_variants) {
            options.push_back(ChoiceOption(variant.type, variant.type, variant.layout.getShaderId()));
        }
    }
    (void)type->populateChoices(options);
    type->setDefaultValue(0);
    type->setAnimationEnabled(false);
    // Re-picking the current type in the panel then reaches knobChanged, which marks it set.
    type->setNotifiesOnReselect(true);
    type->setSecret(options.size() < 2);
    KnobPagePtr page = getFirstPage();
    if (page) {
        (void)page->insertKnob(0, type);
    }
    _typeKnob = type;

    KnobBoolPtr typeSet = createKnob<KnobBool>(tr("Node Type Set").toStdString());
    typeSet->setName(kMtlxShaderNodeParamTypeSet);
    typeSet->setDefaultValue(false);
    typeSet->setAnimationEnabled(false);
    typeSet->setEvaluateOnChange(false);
    typeSet->setSecret(true);
    if (page) {
        page->addKnob(typeSet);
    }
    _typeSetKnob = typeSet;

    const auto addSecretString = [this, &page](const char* label, const char* name) {
        KnobStringPtr knob = createKnob<KnobString>(tr(label).toStdString());
        knob->setName(name);
        knob->setAnimationEnabled(false);
        knob->setEvaluateOnChange(false);
        knob->setSecret(true);
        if (page) {
            page->addKnob(knob);
        }

        return knob;
    };
    _authoredIdKnob = addSecretString("Authored Shader Id", kMtlxShaderNodeParamAuthoredId);
    _sourcePrimKnob = addSecretString("Source Prim", kMtlxShaderNodeParamSourcePrim);
    _colorSpacesKnob = addSecretString("Input Color Spaces", kMtlxShaderNodeParamColorSpaces);
    _keptInputsKnob = addSecretString("Kept Inputs", kMtlxShaderNodeParamKeptInputs);
}

std::string
MtlxShaderNode::getShaderId() const
{
    const std::string authored = getAuthoredShaderId();

    return authored.empty() ? NetworkNode::getShaderId() : authored;
}

std::string
MtlxShaderNode::getAuthoredShaderId() const
{
    KnobStringPtr knob = _authoredIdKnob.lock();

    return knob ? knob->getValue() : std::string();
}

void
MtlxShaderNode::setLoadedType(int index,
                              const std::string& authoredId)
{
    KnobChoicePtr type = _typeKnob.lock();
    if (!type || !_variants || (index < 0) || (index >= (int)_variants->size())) {
        return;
    }
    _settingType = true;
    if (type->getValue() != index) {
        type->setValue(index);
    }
    _settingType = false;
    switchVariant(index, false);
    if (KnobBoolPtr typeSet = _typeSetKnob.lock()) {
        typeSet->setValue(true);
    }
    if (KnobStringPtr authored = _authoredIdKnob.lock()) {
        authored->setValue((authoredId == layout().getShaderId()) ? std::string() : authoredId);
    }
}

void
MtlxShaderNode::setSourcePrim(const std::string& primPath)
{
    if (KnobStringPtr knob = _sourcePrimKnob.lock()) {
        knob->setValue(primPath);
    }
}

std::string
MtlxShaderNode::getSourcePrim() const
{
    KnobStringPtr knob = _sourcePrimKnob.lock();

    return knob ? knob->getValue() : std::string();
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

// Fields are tab separated and records newline separated, so both are escaped inside a field.
std::string
escapeField(const std::string& field)
{
    std::string ret;

    ret.reserve(field.size());
    for (char c : field) {
        if (c == '\\') {
            ret += "\\\\";
        } else if (c == '\t') {
            ret += "\\t";
        } else if (c == '\n') {
            ret += "\\n";
        } else {
            ret += c;
        }
    }

    return ret;
}

std::vector<std::vector<std::string>>
splitRecords(const std::string& text)
{
    std::vector<std::vector<std::string>> records;
    std::vector<std::string> fields;
    std::string field;
    bool any = false;

    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if ((c == '\\') && (i + 1 < text.size())) {
            const char next = text[++i];
            field += (next == 't') ? '\t' : ((next == 'n') ? '\n' : next);
            any = true;
        } else if (c == '\t') {
            fields.push_back(field);
            field.clear();
            any = true;
        } else if (c == '\n') {
            fields.push_back(field);
            records.push_back(fields);
            fields.clear();
            field.clear();
            any = false;
        } else {
            field += c;
            any = true;
        }
    }
    if (any) {
        fields.push_back(field);
        records.push_back(fields);
    }

    return records;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
MtlxShaderNode::setInputColorSpaces(const std::map<std::string, std::string>& colorSpaces)
{
    std::string text;

    for (const std::pair<const std::string, std::string>& entry : colorSpaces) {
        text += escapeField(entry.first) + '\t' + escapeField(entry.second) + '\n';
    }
    if (KnobStringPtr knob = _colorSpacesKnob.lock()) {
        knob->setValue(text);
    }
}

std::map<std::string, std::string>
MtlxShaderNode::getInputColorSpaces() const
{
    std::map<std::string, std::string> ret;
    KnobStringPtr knob = _colorSpacesKnob.lock();

    for (const std::vector<std::string>& record : splitRecords(knob ? knob->getValue() : std::string())) {
        if (record.size() >= 2) {
            ret[record[0]] = record[1];
        }
    }

    return ret;
}

void
MtlxShaderNode::setKeptInputs(const std::vector<KeptInput>& inputs)
{
    std::string text;

    for (const KeptInput& input : inputs) {
        text += escapeField(input.name) + '\t' + escapeField(input.typeName) + '\t' + escapeField(input.value) + '\t' + escapeField(input.source) + '\n';
    }
    if (KnobStringPtr knob = _keptInputsKnob.lock()) {
        knob->setValue(text);
    }
}

std::vector<MtlxShaderNode::KeptInput>
MtlxShaderNode::getKeptInputs() const
{
    std::vector<KeptInput> ret;
    KnobStringPtr knob = _keptInputsKnob.lock();

    for (const std::vector<std::string>& record : splitRecords(knob ? knob->getValue() : std::string())) {
        if (record.size() < 4) {
            continue;
        }
        KeptInput input;
        input.name = record[0];
        input.typeName = record[1];
        input.value = record[2];
        input.source = record[3];
        ret.push_back(input);
    }

    return ret;
}

bool
MtlxShaderNode::isUntyped() const
{
    if ((getVariantIndex() != 0) || isTypeSet()) {
        return false;
    }
    NodePtr node = getNode();
    const int inputs = (int)getPorts().size();
    for (int i = 0; node && (i < inputs); ++i) {
        if (node->getInput(i)) {
            return false;
        }
    }

    return true;
}

std::vector<PortDescriptor>
MtlxShaderNode::acceptedInputPorts(const NetworkAttribute& attribute) const
{
    std::vector<PortDescriptor> ret = NetworkNode::acceptedInputPorts(attribute);

    if (!_variants || (_variants->size() < 2) || !isUntyped()) {
        return ret;
    }
    for (const MtlxNodeVariant& variant : *_variants) {
        const NetworkAttribute* other = attributeIn(variant.layout, attribute.name);
        if (other && other->linkable && !other->image) {
            ret.push_back(other->port);
        }
    }

    return ret;
}

void
MtlxShaderNode::followPipeInput(const PortDescriptor& input,
                                const std::vector<std::string>& inputTargets)
{
    if (!_variants) {
        return;
    }
    for (const OutputPortDescriptor& output : layout().outputs) {
        if (canConnectPorts(layout().targets, output, inputTargets, input)) {
            return;
        }
    }
    for (std::size_t i = 0; i < _variants->size(); ++i) {
        const NetworkNodeLayout& candidate = (*_variants)[i].layout;
        for (const OutputPortDescriptor& output : candidate.outputs) {
            if (canConnectPorts(candidate.targets, output, inputTargets, input)) {
                setTypeInternally((int)i);

                return;
            }
        }
    }
}

void
MtlxShaderNode::setTypeInternally(int index,
                                  const std::string& newLink)
{
    KnobChoicePtr type = _typeKnob.lock();
    const UndoRecorderPtr recorder = recordingUndoRecorder();
    TypeState before;
    if (recorder) {
        before = captureTypeState();
        before.inputs.erase(std::remove_if(before.inputs.begin(), before.inputs.end(), [&newLink](const TypeState::Input& link) { return link.label == newLink; }),
                            before.inputs.end());
    }

    _settingType = true;
    if (type && (type->getValue() != index)) {
        type->setValue(index);
    }
    _settingType = false;
    // Setting the knob switches already, unless its change is not reported.
    switchVariant(index, true);
    if (recorder) {
        recordTypeChange(recorder, before);
    }
}

bool
MtlxShaderNode::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool originatedFromMainThread)
{
    if (NetworkNode::knobChanged(k, reason, view, time, originatedFromMainThread)) {
        return true;
    }
    KnobChoicePtr type = _typeKnob.lock();
    if (!type || (k != type.get())) {
        return false;
    }
    if (QThread::currentThread() != qApp->thread()) {
        return false;
    }
    if (_applyingTypeState) {
        return true;
    }
    NodePtr node = getNode();
    const bool loading = node && node->isRestoringKnobs();
    const int index = type->getValue();
    // setTypeInternally() records its own change.
    const UndoRecorderPtr recorder = (loading || _settingType) ? UndoRecorderPtr() : recordingUndoRecorder();
    TypeState before;
    if (recorder) {
        before = captureTypeState();
    }
    KnobBoolPtr typeSet = _typeSetKnob.lock();
    if (!loading && !_settingType && typeSet) {
        // Restoring the default makes the node untyped again, so that a connection types it.
        if (reason == eValueChangedReasonRestoreDefault) {
            typeSet->setValue(false);
        } else if ((reason == eValueChangedReasonUserEdited) || (index != getVariantIndex())) {
            // Re-picking the current type by hand also keeps the next connection from retyping.
            typeSet->setValue(true);
        }
        // A Type the user picks is authored as its own nodedef, even when it is the loaded one.
        KnobStringPtr authored = _authoredIdKnob.lock();
        if (authored && !authored->getValue().empty() && ((reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonRestoreDefault) || (index != getVariantIndex()))) {
            authored->setValue(std::string());
        }
    }
    switchVariant(index, !loading);
    if (recorder) {
        recordTypeChange(recorder, before);
    }

    return true;
}

void
MtlxShaderNode::onAboutToLoadKnobs(const Serialization::NodeSerializationPtr& serialization)
{
    KnobChoicePtr type = _typeKnob.lock();
    if (!_variants || !type) {
        return;
    }
    for (const Serialization::KnobSerialization& saved : serialization->knobs) {
        if (saved.name != kMtlxShaderNodeParamType) {
            continue;
        }
        // A project file saves the choice as its option ID in place of the index.
        const Serialization::KnobSerialization knob = completeKnobSerializationForKnob(*type, saved);
        int index = -1;
        if (knob.choiceOptionID) {
            for (std::size_t i = 0; i < _variants->size(); ++i) {
                if ((*_variants)[i].type == *knob.choiceOptionID) {
                    index = (int)i;
                    break;
                }
            }
        }
        if ((index < 0) && !knob.dimensions.empty() && knob.dimensions[0].value) {
            if (const int* saved = std::get_if<int>(&*knob.dimensions[0].value)) {
                index = *saved;
            }
        }
        if ((index >= 0) && (index < (int)_variants->size())) {
            switchVariant(index, false);
        }
    }
}

void
MtlxShaderNode::onPortConnected(int inputNb)
{
    if (_settingType || _applyingTypeState || !_variants || (_variants->size() < 2) || isTypeSet()) {
        return;
    }
    NodePtr node = getNode();
    const std::vector<std::string> ports = getPorts();
    if (!node || (inputNb < 0) || (inputNb >= (int)ports.size())) {
        return;
    }
    const NetworkNode* from = networkNodeOf(sourceThroughDots(node->getInput(inputNb)));
    const std::string& label = ports[inputNb];
    const std::string output = getOutputForInput(label);
    if (!from || (checkConnection(*from, output, *this, label) == eConnectionOk)) {
        return;
    }
    std::vector<Link> inputs;
    std::vector<Link> outputs;
    collectLinks(&inputs, &outputs);
    // Of the types taking the new link, the one keeping the most other links, the first on a tie.
    int best = -1;
    int bestKept = -1;
    for (std::size_t i = 0; i < _variants->size(); ++i) {
        const NetworkNodeLayout& candidate = (*_variants)[i].layout;
        if (!variantTakes(candidate, label, *from, output)) {
            continue;
        }
        int kept = 0;
        for (const Link& link : inputs) {
            const NetworkNode* upstream = networkNodeOf(link.upstream.lock());
            if ((link.input != label) && upstream && variantTakes(candidate, link.input, *upstream, link.output)) {
                ++kept;
            }
        }
        for (const Link& link : outputs) {
            const NetworkNode* downstream = networkNodeOf(link.downstream.lock());
            if (downstream && variantFeeds(candidate, link.output, *downstream, link.input)) {
                ++kept;
            }
        }
        if (kept > bestKept) {
            best = (int)i;
            bestKept = kept;
        }
    }
    if (best >= 0) {
        setTypeInternally(best, label);
    }
}

void
MtlxShaderNode::collectLinks(std::vector<Link>* inputs,
                             std::vector<Link>* outputs) const
{
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    const std::string nodeName = node->getScriptName_mt_safe();
    const std::vector<std::string> ports = getPorts();
    for (std::size_t i = 0; i < ports.size(); ++i) {
        NodePtr source = sourceThroughDots(node->getInput((int)i));
        if (!source) {
            continue;
        }
        Link link;
        link.downstream = node;
        link.input = ports[i];
        link.upstream = source;
        link.output = getOutputForInput(ports[i]);
        std::string shownOutput = link.output;
        const NetworkNode* upstream = networkNodeOf(source);
        if (shownOutput.empty() && upstream && upstream->findOutput(std::string())) {
            shownOutput = upstream->findOutput(std::string())->name;
        }
        link.description = source->getScriptName_mt_safe() + (shownOutput.empty() ? std::string() : "." + shownOutput) + " -> " + nodeName + "." + ports[i];
        inputs->push_back(link);
    }

    const OutputPortDescriptor* first = findOutput(std::string());
    std::list<NodePtr> pending;
    NodesWList direct;
    node->getOutputs_mt_safe(direct);
    for (const NodeWPtr& output : direct) {
        if (NodePtr o = output.lock()) {
            pending.push_back(o);
        }
    }
    std::set<Node*> seen;
    while (!pending.empty()) {
        NodePtr o = pending.front();
        pending.pop_front();
        if (!seen.insert(o.get()).second) {
            continue;
        }
        if (o->getPluginID() == PLUGINID_NATRON_DOT) {
            NodesWList further;
            o->getOutputs_mt_safe(further);
            for (const NodeWPtr& output : further) {
                if (NodePtr next = output.lock()) {
                    pending.push_back(next);
                }
            }
            continue;
        }
        const NetworkNode* downstream = networkNodeOf(o);
        if (!downstream) {
            continue;
        }
        const std::vector<std::string> downstreamPorts = downstream->getPorts();
        for (std::size_t j = 0; j < downstreamPorts.size(); ++j) {
            if (sourceThroughDots(o->getInput((int)j)) != node) {
                continue;
            }
            Link link;
            link.downstream = o;
            link.input = downstreamPorts[j];
            link.upstream = node;
            link.output = downstream->getOutputForInput(downstreamPorts[j]);
            const std::string shownOutput = (link.output.empty() && first) ? first->name : link.output;
            link.description = nodeName + (shownOutput.empty() ? std::string() : "." + shownOutput) + " -> " + o->getScriptName_mt_safe() + "." + downstreamPorts[j];
            outputs->push_back(link);
        }
    }
}

void
MtlxShaderNode::carryValues(const NetworkNodeLayout& before,
                            const std::map<std::string, KnobIPtr>& previous)
{
    std::set<KnobI*> done;

    for (const NetworkAttribute& attribute : layout().attributes) {
        const std::map<std::string, KnobIPtr>::const_iterator old = previous.find(attribute.name);
        const NetworkAttribute* oldAttribute = attributeIn(before, attribute.name);
        KnobIPtr knob = getAttributeKnob(attribute.name);
        if ((old == previous.end()) || !old->second || !oldAttribute || !knob || !done.insert(knob.get()).second) {
            continue;
        }
        KnobI* from = old->second.get();
        const int dimensions = knob->getDimension();
        const bool same = (oldAttribute->knob == attribute.knob) && (from->getDimension() == dimensions)
            && ((attribute.knob != NetworkKnobKind::Choice) || sameChoices(*oldAttribute, attribute));
        const bool fromScalar = (oldAttribute->knob == NetworkKnobKind::Double) && (from->getDimension() == 1);
        const bool toScalar = (attribute.knob == NetworkKnobKind::Double) && (dimensions == 1);
        if (same) {
            knob->clone(from);
        } else if (fromScalar && holdsReals(attribute.knob)) {
            for (int d = 0; d < dimensions; ++d) {
                knob->clone(from, d, 0);
            }
        } else if (toScalar && holdsReals(oldAttribute->knob)) {
            knob->clone(from, 0, 0);
        }
    }
}

std::vector<std::string>
MtlxShaderNode::cutBrokenLinks(const std::vector<Link>& inputs,
                               const std::vector<Link>& outputs)
{
    std::vector<std::string> cut;
    NodePtr node = getNode();
    if (!node) {
        return cut;
    }

    for (const Link& link : inputs) {
        const std::vector<std::string> ports = getPorts();
        const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), link.input);
        const int inputNb = (it == ports.end()) ? -1 : (int)(it - ports.begin());
        NodePtr input = (inputNb >= 0) ? node->getInput(inputNb) : NodePtr();
        if (!input) {
            cut.push_back(link.description);
        } else if (checkInputConnection(input, *node, inputNb) != eConnectionOk) {
            (void)node->disconnectInput(inputNb);
            cut.push_back(link.description);
        }
    }
    for (const Link& link : outputs) {
        NodePtr o = link.downstream.lock();
        const NetworkNode* downstream = networkNodeOf(o);
        if (!downstream) {
            continue;
        }
        const std::vector<std::string> ports = downstream->getPorts();
        const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), link.input);
        if (it == ports.end()) {
            continue;
        }
        const int inputNb = (int)(it - ports.begin());
        if (sourceThroughDots(o->getInput(inputNb)) != node) {
            continue;
        }
        if (checkConnection(*this, link.output, *downstream, link.input) != eConnectionOk) {
            (void)o->disconnectInput(inputNb);
            cut.push_back(link.description);
        }
    }

    return cut;
}

void
MtlxShaderNode::switchVariant(int index,
                              bool adapt)
{
    if (!_variants || (index < 0) || (index >= (int)_variants->size()) || (index == getVariantIndex())) {
        return;
    }
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    const NetworkNodeLayout& before = layout();
    std::vector<Link> inputs;
    std::vector<Link> outputs;
    if (adapt) {
        collectLinks(&inputs, &outputs);
    }
    const std::map<std::string, KnobIPtr> previous = replaceLayout((*_variants)[index].layout);
    _variant.store(index, std::memory_order_release);
    if (adapt) {
        carryValues(before, previous);
        const std::vector<std::string> cut = cutBrokenLinks(inputs, outputs);
        if (cut.empty()) {
            clearPersistentMessage(false);
        } else {
            std::string links;
            for (const std::string& description : cut) {
                links += (links.empty() ? std::string() : std::string(", ")) + description;
            }
            setPersistentMessage(eMessageTypeWarning,
                                 tr("Type %1 cut the connections that no longer type-check: %2")
                                     .arg(QString::fromUtf8((*_variants)[index].type.c_str()))
                                     .arg(QString::fromUtf8(links.c_str()))
                                     .toStdString());
        }
    }
    if (node->isNodeCreated()) {
        try {
            node->declarePythonFields();
        } catch (const std::logic_error&) {
            // The node is not in Python yet: adding it there declares every knob.
        }
        scheduleGuiRefresh();
    }
    Q_EMIT node->outputsChanged();
}

UndoRecorderPtr
MtlxShaderNode::recordingUndoRecorder() const
{
    AppInstancePtr app = getApp();

    return app ? app->getRecordingUndoRecorder() : UndoRecorderPtr();
}

MtlxShaderNode::TypeState
MtlxShaderNode::captureTypeState() const
{
    TypeState state;
    NodePtr node = getNode();

    state.variant = getVariantIndex();
    state.typeSet = isTypeSet();
    state.authoredId = getAuthoredShaderId();
    state.ports = getPorts();
    if (!node) {
        return state;
    }
    std::set<KnobI*> seen;
    for (const NetworkAttribute& attribute : layout().attributes) {
        KnobIPtr knob = getAttributeKnob(attribute.name);
        if (!knob || !seen.insert(knob.get()).second) {
            continue;
        }
        Serialization::KnobSerialization serialization;
        knob->toSerialization(&serialization);
        state.knobs.emplace_back(attribute.name, serialization);
    }
    for (std::size_t i = 0; i < state.ports.size(); ++i) {
        NodePtr input = node->getInput((int)i);
        if (input) {
            TypeState::Input link;
            link.label = state.ports[i];
            link.node = input;
            link.output = getOutputForInput(state.ports[i]);
            state.inputs.push_back(link);
        }
    }
    std::vector<Link> inputs;
    std::vector<Link> outputs;
    collectLinks(&inputs, &outputs);
    for (const Link& link : outputs) {
        NodePtr downstream = link.downstream.lock();
        const NetworkNode* network = networkNodeOf(downstream);
        const int inputNb = network ? portIndex(network->getPorts(), link.input) : -1;
        if (inputNb < 0) {
            continue;
        }
        TypeState::Output saved;
        saved.downstream = downstream;
        saved.label = link.input;
        saved.node = downstream->getInput(inputNb);
        saved.output = link.output;
        state.outputs.push_back(saved);
    }
    if (node->hasPersistentMessage()) {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);
        if (type == (int)eMessageTypeWarning) {
            state.warning = message.toStdString();
        }
    }

    return state;
}

void
MtlxShaderNode::applyTypeState(const TypeState& state)
{
    NodePtr node = getNode();
    KnobChoicePtr type = _typeKnob.lock();
    KnobBoolPtr typeSet = _typeSetKnob.lock();
    if (!node || !type || !typeSet || !_variants || (state.variant < 0) || (state.variant >= (int)_variants->size())) {
        return;
    }
    const bool wasApplying = _applyingTypeState;
    _applyingTypeState = true;

    if (type->getValue() != state.variant) {
        type->setValue(state.variant);
    }
    switchVariant(state.variant, false);
    if (typeSet->getValue() != state.typeSet) {
        typeSet->setValue(state.typeSet);
    }
    KnobStringPtr authored = _authoredIdKnob.lock();
    if (authored && (authored->getValue() != state.authoredId)) {
        authored->setValue(state.authoredId);
    }
    setPorts(state.ports);

    for (const std::pair<std::string, Serialization::KnobSerialization>& saved : state.knobs) {
        KnobIPtr knob = getAttributeKnob(saved.first);
        if (!knob) {
            continue;
        }
        knob->beginChanges();
        for (int i = 0; i < knob->getDimension(); ++i) {
            knob->clearExpression(i, true);
            knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(i);
        }
        knob->fromSerialization(saved.second);
        knob->restoreExpressionsFromSerialization(saved.second, std::map<std::string, std::string>());
        knob->endChanges();
    }

    const std::vector<std::string> ports = getPorts();
    for (std::size_t i = 0; i < ports.size(); ++i) {
        const TypeState::Input* wanted = nullptr;
        for (const TypeState::Input& link : state.inputs) {
            if (link.label == ports[i]) {
                wanted = &link;
                break;
            }
        }
        NodePtr want = wanted ? wanted->node.lock() : NodePtr();
        if (node->getInput((int)i) != want) {
            if (node->getInput((int)i)) {
                (void)node->disconnectInput((int)i);
            }
            if (want) {
                (void)node->connectInput(want, (int)i);
            }
        }
        if (want && (getOutputForInput(ports[i]) != wanted->output)) {
            setOutputForInput(ports[i], wanted->output);
        }
    }

    std::vector<Link> inputs;
    std::vector<Link> outputs;
    collectLinks(&inputs, &outputs);
    for (const Link& link : outputs) {
        NodePtr downstream = link.downstream.lock();
        const bool kept = std::any_of(state.outputs.begin(), state.outputs.end(), [&](const TypeState::Output& saved) {
            return (saved.downstream.lock() == downstream) && (saved.label == link.input);
        });
        const NetworkNode* network = networkNodeOf(downstream);
        const int inputNb = network ? portIndex(network->getPorts(), link.input) : -1;
        if (!kept && (inputNb >= 0)) {
            (void)downstream->disconnectInput(inputNb);
        }
    }
    for (const TypeState::Output& saved : state.outputs) {
        NodePtr downstream = saved.downstream.lock();
        NodePtr want = saved.node.lock();
        NetworkNode* network = mutableNetworkNodeOf(downstream);
        const int inputNb = network ? portIndex(network->getPorts(), saved.label) : -1;
        if (!want || (inputNb < 0)) {
            continue;
        }
        if (downstream->getInput(inputNb) != want) {
            if (downstream->getInput(inputNb)) {
                (void)downstream->disconnectInput(inputNb);
            }
            (void)downstream->connectInput(want, inputNb);
        }
        if (network->getOutputForInput(saved.label) != saved.output) {
            network->setOutputForInput(saved.label, saved.output);
        }
    }

    if (state.warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, state.warning);
    }
    _applyingTypeState = wasApplying;
}

void
MtlxShaderNode::recordTypeChange(const UndoRecorderPtr& recorder,
                                 const TypeState& before)
{
    NodePtr node = getNode();
    if (!recorder || !node) {
        return;
    }
    TypeState after = captureTypeState();
    if ((after.variant == before.variant) && (after.typeSet == before.typeSet)) {
        return;
    }
    KnobChoicePtr type = _typeKnob.lock();
    UndoTouched touched;
    touched.nodes.push_back(node);
    recorder->record(std::make_shared<MtlxShaderNodeTypeCommand>(node, before, after, type ? type->getLabel() : std::string()), touched);
}

void
MtlxShaderNode::scheduleGuiRefresh()
{
    if (_guiRefreshPending.exchange(true)) {
        return;
    }
    // Deferred: the Type's own widget, which may be the one being edited, is rebuilt too.
    QTimer::singleShot(0, this, [this]() {
        _guiRefreshPending.store(false);
        recreateKnobs(true);
    });
}

NATRON_NAMESPACE_EXIT
