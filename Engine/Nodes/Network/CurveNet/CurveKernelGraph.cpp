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

#include "CurveKernelGraph.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QMetaObject>
#include <QString>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportFlag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/Kernel/KernelCodegen.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// The frame a whole cook reads its settings and generates its code at, as every curve node does.
const double kWholeCookFrame = 1.;

const std::vector<std::string> kInterpolationChoices = { "fromInput", "hold", "linear", "cubic" };
const std::vector<std::string> kExtendChoices = { "fromInput", "hold", "defaultValue", "cycle", "mirror", "slope" };

bool
isBlank(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](char c) { return std::isspace((unsigned char)c) != 0; });
}

std::vector<ChoiceOption>
choiceOptions(const std::vector<std::string>& ids)
{
    std::vector<ChoiceOption> options;

    for (const std::string& id : ids) {
        options.push_back(ChoiceOption(id, shaderLabelFromScriptName(id), std::string()));
    }

    return options;
}

bool
isNumberKnob(const KnobIPtr& knob)
{
    return dynamic_cast<const KnobDoubleBase*>(knob.get()) || dynamic_cast<const KnobIntBase*>(knob.get())
        || dynamic_cast<const KnobBoolBase*>(knob.get());
}

// The Parameter nodes of builder and of the active Groups in it, nested ones too, in graph order.
void
appendParameterNodes(const NodeCollection& builder,
                     std::vector<const KernelParameterNode*>* parameters)
{
    for (const NodePtr& node : builder.getNodes()) {
        if (!node || !node->isActivated()) {
            continue;
        }
        const EffectInstancePtr effect = node->getEffectInstance();
        if (const KernelParameterNode* parameter = dynamic_cast<const KernelParameterNode*>(effect.get())) {
            parameters->push_back(parameter);
        } else if (const KernelGroup* group = dynamic_cast<const KernelGroup*>(effect.get())) {
            appendParameterNodes(*group, parameters);
        }
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

CurveKernelGraph::CurveKernelGraph(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
    , NetworkPorts()
{
}

CurveKernelGraph::~CurveKernelGraph()
{
    if (_hashMarks && qApp && (QThread::currentThread() != qApp->thread())) {
        Node::HashMarkObserver* const observer = _hashMarks.release();
        QMetaObject::invokeMethod(qApp, [observer]() { delete observer; }, Qt::QueuedConnection);
    }
}

std::vector<std::string>
CurveKernelGraph::builderTargets()
{
    return { kKernelTarget };
}

std::vector<std::string>
CurveKernelGraph::hostTargets()
{
    return { kCurveNetTarget };
}

std::string
CurveKernelGraph::getPluginDescription() const
{
    return "Builds a curve kernel from a network of nodes. Dive into the node to add nodes and connect their "
           "ports. The kernel runs once for every sample of each curve of in whose name Scope matches, with "
           "the attribute V the sample's value, and in1 supplies more curves to read by name. The value "
           "connected to the Output's V changes the curve; the other curves pass through. Kernel arithmetic is single "
           "precision: a sample the kernel changes comes out within float rounding of its result (about 7 "
           "significant digits); a sample it leaves unchanged keeps its full precision.";
}

void
CurveKernelGraph::getPluginGrouping(std::list<std::string>* grouping) const
{
    // The curve network's menu files a builder under its innermost grouping.
    grouping->push_back("Curves");
    grouping->push_back("Kernels");
}

void
CurveKernelGraph::initializeKnobs()
{
    NodeGroup::initializeKnobs();

    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Controls"));
    // A network builder's knobs are made after the Node page, so the panel would open on Node.
    removeKnobFromList(page.get());
    insertKnob(0, page);

    KnobStringPtr scope = AppManager::createKnob<KnobString>(this, tr("Scope"));
    scope->setName(kCurveKernelGraphParamScope);
    scope->setHintToolTip(tr("The input curves the kernel runs on: names separated by spaces, where * matches any "
                             "run of characters and ? any one character. The other curves pass through unchanged.")
                              .toStdString());
    scope->setDefaultValue("*");
    scope->setAnimationEnabled(false);
    page->addKnob(scope);
    _scope = scope;

    KnobButtonPtr viewCode = AppManager::createKnob<KnobButton>(this, tr("View Code"));
    viewCode->setName(kCurveKernelGraphParamViewCode);
    viewCode->setHintToolTip(tr("Shows the code the network generates, with the lines of the selected node and the line "
                                "that failed to compile highlighted.")
                                 .toStdString());
    viewCode->setEvaluateOnChange(false);
    page->addKnob(viewCode);

    KnobStringPtr generatedCode = AppManager::createKnob<KnobString>(this, tr("Generated Code"));
    generatedCode->setName(kCurveKernelGraphParamGeneratedCode);
    generatedCode->setHintToolTip(tr("The code the network generates, for scripts to read.").toStdString());
    generatedCode->setAsMultiLine();
    generatedCode->setAnimationEnabled(false);
    generatedCode->setEvaluateOnChange(false);
    generatedCode->setHashExempt(true);
    generatedCode->setIsPersistent(false);
    generatedCode->setAllDimensionsEnabled(false);
    generatedCode->setSecret(true);
    page->addKnob(generatedCode);
    _generatedCode = generatedCode;

    KnobIntPtr codeErrorLine = AppManager::createKnob<KnobInt>(this, tr("Code Error Line"));
    codeErrorLine->setName(kCurveKernelGraphParamCodeErrorLine);
    codeErrorLine->setHintToolTip(tr("The line of the generated code that failed to compile, or 0.").toStdString());
    codeErrorLine->setDefaultValue(0);
    codeErrorLine->setAnimationEnabled(false);
    codeErrorLine->setEvaluateOnChange(false);
    codeErrorLine->setHashExempt(true);
    codeErrorLine->setIsPersistent(false);
    codeErrorLine->setAllDimensionsEnabled(false);
    codeErrorLine->setSecret(true);
    page->addKnob(codeErrorLine);
    _codeErrorLine = codeErrorLine;

    KnobPagePtr curvePage = AppManager::createKnob<KnobPage>(this, tr(kCurveNetNodePage));
    removeKnobFromList(curvePage.get());
    insertKnob(1, curvePage);

    KnobChoicePtr interpolation = AppManager::createKnob<KnobChoice>(this, tr("Interpolation"));
    interpolation->setName(kCurveNetNodeParamInterpolation);
    interpolation->setHintToolTip(tr("How the curves are read between two samples. From Input keeps each input curve's own.")
                                      .toStdString());
    interpolation->populateChoices(choiceOptions(kInterpolationChoices));
    interpolation->setDefaultValue(0);
    interpolation->setAnimationEnabled(false);
    curvePage->addKnob(interpolation);
    _interpolation = interpolation;

    const auto makeExtend = [this, &curvePage](const char* name,
                                               const QString& label,
                                               const QString& where) {
        KnobChoicePtr extend = AppManager::createKnob<KnobChoice>(this, label);
        extend->setName(name);
        extend->setHintToolTip(tr("What the curves return %1. From Input keeps each input curve's own, Hold repeats the "
                                  "nearest sample, Default Value returns the curve's default value, Cycle repeats the "
                                  "curve, Mirror repeats it back and forth, and Slope continues in a straight line.")
                                   .arg(where)
                                   .toStdString());
        extend->populateChoices(choiceOptions(kExtendChoices));
        extend->setDefaultValue(0);
        extend->setAnimationEnabled(false);
        curvePage->addKnob(extend);

        return extend;
    };
    _extendLeft = makeExtend(kCurveNetNodeParamExtendLeft, tr("Extend Left"), tr("before the first sample"));
    _extendRight = makeExtend(kCurveNetNodeParamExtendRight, tr("Extend Right"), tr("after the last sample"));

    KnobBoolPtr useDefaultValue = AppManager::createKnob<KnobBool>(this, tr("Use Default Value"));
    useDefaultValue->setName(kCurveNetNodeParamUseDefaultValue);
    useDefaultValue->setHintToolTip(tr("Give the curves Default Value as their default value, instead of each input curve's own.")
                                        .toStdString());
    useDefaultValue->setDefaultValue(false);
    useDefaultValue->setAnimationEnabled(false);
    curvePage->addKnob(useDefaultValue);
    _useDefaultValue = useDefaultValue;

    KnobDoublePtr defaultValue = AppManager::createKnob<KnobDouble>(this, tr("Default Value"));
    defaultValue->setName(kCurveNetNodeParamDefaultValue);
    defaultValue->setHintToolTip(tr("The value outside the samples where the extend is Default Value, and of a curve without "
                                    "samples, when Use Default Value is on.")
                                     .toStdString());
    defaultValue->setDefaultValue(0.);
    defaultValue->setDisplayMinimum(-1.);
    defaultValue->setDisplayMaximum(1.);
    defaultValue->setAnimationEnabled(false);
    curvePage->addKnob(defaultValue);
    _defaultValue = defaultValue;

    CurveNetExportFlag::createKnobs(this, curvePage);
    _exportFlag = CurveNetExportFlag::watch(getNode());

    KnobStringPtr inputOutputs = AppManager::createKnob<KnobString>(this, tr("Input Outputs"));
    inputOutputs->setName(kNetworkNodeParamInputOutputs);
    inputOutputs->setAnimationEnabled(false);
    inputOutputs->setEvaluateOnChange(false);
    inputOutputs->setSecret(true);
    if (KnobPagePtr extra = std::dynamic_pointer_cast<KnobPage>(getKnobByName(NATRON_PARAMETER_PAGE_NAME_EXTRA))) {
        extra->addKnob(inputOutputs);
    }
    _inputOutputs = inputOutputs;

    // An edit inside the graph marks only the edited node, and nothing may read the graph's hash
    // while no cook needs it: reading it here lets onNodeHashChanged() keep the code knobs and the
    // inner messages current for a graph that nothing cooks.
    const NodeWPtr weakNode = getNode();
    _hashMarks = Node::observeHashMarks([weakNode]() {
        if (const NodePtr node = weakNode.lock()) {
            (void)node->getHashValue();
        }
    });

    scheduleCodeRefresh();
} // CurveKernelGraph::initializeKnobs

void
CurveKernelGraph::onKnobsLoaded()
{
    NetworkBuilder::onKnobsLoaded();
    scheduleCodeRefresh();
    if (_exportFlag) {
        _exportFlag->refresh();
    }
}

void
CurveKernelGraph::onReadDependenciesChanged(const KnobIPtr& reader,
                                            int /*dimension*/,
                                            KnobReadDependencyChangeEnum change,
                                            const std::string& /*oldName*/,
                                            const std::string& /*newName*/)
{
    if (_exportFlag) {
        _exportFlag->onReadDependenciesChanged(reader, change);
    }
}

void
CurveKernelGraph::onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                                const NodesList& pasted)
{
    if (_exportFlag) {
        _exportFlag->retargetPasted(oldNewScriptNames, pasted);
    }
}

void
CurveKernelGraph::onInputChanged(int inputNb)
{
    NetworkBuilder::onInputChanged(inputNb);
    noteInputChanged(inputNb);
}

void
CurveKernelGraph::onInputConnectionChanged(int inputNb)
{
    NetworkBuilder::onInputConnectionChanged(inputNb);
    noteInputConnected(inputNb);
}

KnobStringPtr
CurveKernelGraph::getInputOutputsKnob() const
{
    return _inputOutputs.lock();
}

void
CurveKernelGraph::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    if (!graph || getNInputs() > 0) {
        return;
    }
    const CurveKernelContext& context = CurveKernelContext::instance();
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
    std::vector<NodePtr> inputs;
    for (int i = 0; i < context.getInputCount(); ++i) {
        const std::string label = context.getInputLabel(i);
        const NodePtr input = create(kernelContextPluginId(context, KernelContextPlugin::GraphInput), label.empty() ? "Input" + std::to_string(i) : label);
        if (input) {
            inputs.push_back(input);
        }
    }
    const NodePtr output = create(kernelContextPluginId(context, KernelContextPlugin::Output), std::string());

    // Without a GUI the nodes have no size, so a typical one keeps them apart.
    const double fallbackWidth = 120.;
    const double fallbackHeight = 60.;
    const double gap = 30.;
    double y = 0.;
    double columnWidth = 0.;
    for (const NodePtr& input : inputs) {
        double width = 0.;
        double height = 0.;
        input->getSize(&width, &height);
        if ((width <= 0.) || (height <= 0.)) {
            width = fallbackWidth;
            height = fallbackHeight;
        }
        input->setPosition(0., y);
        y += height + gap;
        columnWidth = std::max(columnWidth, width);
    }
    if (output) {
        output->setPosition(inputs.empty() ? 0. : columnWidth * 6., 0.);
    }
} // CurveKernelGraph::populateNewGraph

int
CurveKernelGraph::getGraphInputCount() const
{
    return CurveKernelContext::instance().getInputCount();
}

bool
CurveKernelGraph::acceptsResultPlugin(const std::string& pluginId) const
{
    return pluginId == kernelContextPluginId(CurveKernelContext::instance(), KernelContextPlugin::Output);
}

std::string
CurveKernelGraph::getInputLabel(int inputNb) const
{
    return CurveNetOperator::inputName(inputNb);
}

std::vector<NodePtr>
CurveKernelGraph::extraHashNodes() const
{
    std::vector<NodePtr> ret;

    appendKernelExtraHashNodes(*this, &ret);

    return ret;
}

void
CurveKernelGraph::appendNodeContentHash(ContentHasher& h) const
{
    NetworkBuilder::appendNodeContentHash(h);

    const std::vector<NodePtr> nodes = extraHashNodes();
    h.appendU64(nodes.size());
    for (const NodePtr& node : nodes) {
        h.appendU64(node->getStoredContentHash());
        h.appendString(node->getScriptName_mt_safe());
    }
}

void
CurveKernelGraph::appendExtraHashSources(std::vector<NodePtr>* sources) const
{
    NetworkBuilder::appendExtraHashSources(sources);

    const std::vector<NodePtr> nodes = extraHashNodes();
    sources->insert(sources->end(), nodes.begin(), nodes.end());
}

void
CurveKernelGraph::abortCooksStaleAfterEdit()
{
    NetworkBuilder::abortCooksStaleAfterEdit();
    scheduleCodeRefresh();
}

void
CurveKernelGraph::onNodeHashChanged(U64 hash)
{
    NetworkBuilder::onNodeHashChanged(hash);
    scheduleCodeRefresh();
}

NodePtr
CurveKernelGraph::getPortsNode() const
{
    return getNode();
}

const std::vector<std::string>&
CurveKernelGraph::getPortTargets() const
{
    static const std::vector<std::string> targets = hostTargets();

    return targets;
}

std::vector<std::string>
CurveKernelGraph::getPorts() const
{
    std::vector<std::string> ports;
    const int count = getNInputs();

    for (int i = 0; i < count; ++i) {
        ports.push_back(getInputLabel(i));
    }

    return ports;
}

std::optional<PortDescriptor>
CurveKernelGraph::getInputPortDescriptor(int inputNb) const
{
    if ((inputNb < 0) || (inputNb >= getNInputs())) {
        return std::nullopt;
    }
    PortDescriptor port;
    port.attribute = getInputLabel(inputNb);
    port.type = kCurveNetPortType;
    port.typeClass = PortTypeClass::Curve;
    port.shown = true;

    return port;
}

const std::vector<OutputPortDescriptor>&
CurveKernelGraph::getOutputPorts() const
{
    static const std::vector<OutputPortDescriptor> outputs = { CurveNetGenerator::outputPort("out") };

    return outputs;
}

NetworkPorts::ConnectionCheckEnum
CurveKernelGraph::checkPortInput(const std::string& inputLabel,
                                 const std::vector<std::string>& outputTargets,
                                 const OutputPortDescriptor& output,
                                 std::string* reason) const
{
    const std::vector<std::string> ports = getPorts();
    const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), inputLabel);
    const std::optional<PortDescriptor> port = (it == ports.end()) ? std::nullopt : getInputPortDescriptor((int)(it - ports.begin()));

    if (!port) {
        return eConnectionNoSuchInput;
    }
    if (!portTargetsShared(outputTargets, getPortTargets())) {
        return eConnectionNoCommonTarget;
    }

    return canConnectPorts(outputTargets, output, getPortTargets(), *port, reason) ? eConnectionOk : eConnectionTypeMismatch;
}

NetworkPorts::ConnectionCheckEnum
CurveKernelGraph::checkGroupInputConnection(const Node& source,
                                            int /*inputNb*/) const
{
    return (source.getPluginID() == PLUGINID_NATRON_INPUT) ? eConnectionNotAnImage : eConnectionOk;
}

std::string
CurveKernelGraph::innerPath(const NodePtr& node) const
{
    std::string path = node->getLabel_mt_safe();
    const NodeCollection* graph = this;

    for (NodeCollectionPtr group = node->getGroup(); group && (group.get() != graph);) {
        const NodeGroup* enclosing = dynamic_cast<const NodeGroup*>(group.get());
        const NodePtr enclosingNode = enclosing ? enclosing->getNode() : NodePtr();
        if (!enclosingNode) {
            break;
        }
        path = enclosingNode->getLabel_mt_safe() + " / " + path;
        group = enclosingNode->getGroup();
    }

    return path;
}

std::vector<std::pair<std::string, KnobIPtr>>
CurveKernelGraph::parameterNodeKnobs(const CurveKernelParameters& parameters) const
{
    std::vector<std::pair<std::string, KnobIPtr>> knobs;
    std::set<std::string> taken;
    std::vector<const KernelParameterNode*> nodes;

    appendParameterNodes(*this, &nodes);
    for (const KernelParameterNode* node : nodes) {
        if (!node->getNameProblem().empty()) {
            continue;
        }
        const std::string name = node->getParameterName();
        const CurveKernelParameters::const_iterator found = parameters.find(name);
        // Of two Parameters with one name the earlier is the one the kernel reads.
        if ((found == parameters.end()) || (found->second.kind != CurveKernelParameterKind::eNumber) || !taken.insert(name).second) {
            continue;
        }
        const KnobIPtr knob = node->getValueKnob();
        if (isNumberKnob(knob)) {
            knobs.emplace_back(name, knob);
        }
    }

    return knobs;
}

std::shared_ptr<const CurveKernelGraph::Setup>
CurveKernelGraph::makeSetup(std::map<NodePtr, InnerMessage>* messages,
                            CodeSnapshot* code) const
{
    std::shared_ptr<Setup> setup = std::make_shared<Setup>();
    const KnobStringPtr scope = _scope.lock();
    setup->scope = scope ? scope->getValue() : std::string("*");

    KernelGenOptions options;
    options.time = kWholeCookFrame;
    const KernelGenResult generated = generateKernelCode(*this, CurveKernelContext::instance(), options);
    code->source = generated.source;
    code->nodeLines.clear();
    for (const std::pair<const NodePtr, std::vector<int>>& entry : generated.nodeLines) {
        code->nodeLines.emplace(entry.first, entry.second);
    }
    code->errorLine = 0;

    const auto note = [messages](const NodePtr& node,
                                 MessageTypeEnum type,
                                 const std::string& text) {
        if (!node) {
            return;
        }
        const std::map<NodePtr, InnerMessage>::iterator found = messages->find(node);
        if (found == messages->end()) {
            messages->emplace(node, InnerMessage { type, text });
        } else if (found->second.type == type) {
            found->second.text += "\n" + text;
        }
    };
    std::string summary;
    for (const KernelGenMessage& error : generated.errors) {
        note(error.node, eMessageTypeError, error.message);
        summary += "\n" + (error.node ? innerPath(error.node) + ": " : std::string()) + error.message;
    }
    for (const KernelGenMessage& warning : generated.warnings) {
        note(warning.node, eMessageTypeWarning, warning.message);
    }
    if (generated.hasErrors()) {
        setup->error = "The network has errors:" + summary;

        return setup;
    }
    if (isBlank(generated.source)) {
        setup->blank = true;

        return setup;
    }

    GeoKernelParameters read = KernelParameterNode::readParameters(*this, kWholeCookFrame, ViewIdx(0));
    for (const std::pair<const std::string, GeoKernelParameter>& parameter : generated.nodeParameters) {
        read[parameter.first] = parameter.second;
    }
    setup->parameters = curveKernelParametersFrom(read);
    setup->sampled = parameterNodeKnobs(setup->parameters);
    for (const std::pair<const std::string, KnobIWPtr>& entry : generated.parameterKnobs) {
        const KnobIPtr knob = entry.second.lock();
        if (knob && isNumberKnob(knob) && setup->parameters.count(entry.first)) {
            setup->sampled.emplace_back(entry.first, knob);
        }
    }

    const std::shared_ptr<const CurveKernelCook::Compiled> compiled = _cook.compile(this, generated.source, setup->parameters);
    setup->compiled = compiled;
    if (!compiled->program) {
        code->errorLine = compiled->error.line;
        const NodePtr node = generated.nodeAtLine(compiled->error.line);
        // An error in lines the user wrote is told by their own numbering, not the generated source's.
        KernelCompileError reported = compiled->error;
        const int userLine = generated.userLineAt(reported.line);
        if (userLine > 0) {
            reported.line = userLine;
        }
        const std::string text = CurveKernelCook::compileErrorText(reported);
        if (node) {
            (*messages)[node] = InnerMessage { eMessageTypeError, (userLine > 0) ? text : compiled->error.message };
        }
        setup->error = node ? innerPath(node) + ": " + text : text;
    }

    return setup;
} // CurveKernelGraph::makeSetup

void
CurveKernelGraph::postInnerMessages(const std::map<NodePtr, InnerMessage>& messages) const
{
    std::lock_guard<std::mutex> lock(_innerMessagesLock);

    for (const std::pair<NodeWPtr, InnerMessage>& posted : _innerMessages) {
        const NodePtr node = posted.first.lock();
        if (!node || messages.count(node)) {
            continue;
        }
        QString current;
        int type = 0;
        node->getPersistentMessage(&current, &type, false);
        // A message the node posted itself since is not the graph's to clear.
        if ((type == (int)posted.second.type) && (current == QString::fromUtf8(posted.second.text.c_str()))) {
            node->clearPersistentMessage(false);
        }
    }
    _innerMessages.clear();
    for (const std::pair<const NodePtr, InnerMessage>& message : messages) {
        message.first->setPersistentMessage(message.second.type, message.second.text);
        _innerMessages.emplace_back(message.first, message.second);
    }
}

CurveKernelGraph::CodeSnapshot
CurveKernelGraph::getCodeSnapshot() const
{
    std::map<NodePtr, InnerMessage> messages;
    CodeSnapshot code;

    (void)makeSetup(&messages, &code);

    return code;
}

void
CurveKernelGraph::refreshCode()
{
    std::map<NodePtr, InnerMessage> messages;
    CodeSnapshot code;

    (void)makeSetup(&messages, &code);
    postInnerMessages(messages);

    const KnobStringPtr generatedCode = _generatedCode.lock();
    const KnobIntPtr errorLine = _codeErrorLine.lock();
    if (generatedCode && (generatedCode->getValue() != code.source)) {
        (void)generatedCode->setValue(code.source, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    }
    if (errorLine && (errorLine->getValue() != code.errorLine)) {
        (void)errorLine->setValue(code.errorLine, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    }
}

void
CurveKernelGraph::scheduleCodeRefresh()
{
    const NodePtr node = getNode();
    if (!node || !qApp || _codeRefreshPending.exchange(true)) {
        return;
    }
    const NodeWPtr weakNode = node;
    QMetaObject::invokeMethod(qApp, [weakNode]() {
        const NodePtr locked = weakNode.lock();
        const std::shared_ptr<CurveKernelGraph> graph = locked ? std::dynamic_pointer_cast<CurveKernelGraph>(locked->getEffectInstance()) : std::shared_ptr<CurveKernelGraph>();
        if (graph) {
            graph->_codeRefreshPending.store(false);
            graph->refreshCode();
        } }, Qt::QueuedConnection);
}

bool
CurveKernelGraph::resolveCookSettings(CurveNetCookSettings* settings,
                                      std::string* error) const
{
    const AppInstancePtr app = getApp();
    if (!app) {
        if (error) {
            *error = "The node is in no project";
        }

        return false;
    }
    const ProjectPtr project = app->getProject();
    CurveNetCookSettings ret;
    ret.fps = project->getProjectFrameRate();
    ret.sampleRate = ret.fps;
    project->getFrameRange(&ret.startFrame, &ret.endFrame);

    const KnobChoicePtr interpolation = _interpolation.lock();
    const KnobChoicePtr extendLeft = _extendLeft.lock();
    const KnobChoicePtr extendRight = _extendRight.lock();
    const KnobBoolPtr useDefaultValue = _useDefaultValue.lock();
    const KnobDoublePtr defaultValue = _defaultValue.lock();
    // Choice 0 is From Input, and the others are the curve enums', one further on.
    const int interpolationIndex = interpolation ? interpolation->getValueAtTime(kWholeCookFrame) : 0;
    const int extendLeftIndex = extendLeft ? extendLeft->getValueAtTime(kWholeCookFrame) : 0;
    const int extendRightIndex = extendRight ? extendRight->getValueAtTime(kWholeCookFrame) : 0;
    ret.interpolationFromInput = interpolationIndex <= 0;
    ret.extendLeftFromInput = extendLeftIndex <= 0;
    ret.extendRightFromInput = extendRightIndex <= 0;
    ret.defaultValueFromInput = !(useDefaultValue && useDefaultValue->getValueAtTime(kWholeCookFrame));
    if (!ret.interpolationFromInput) {
        ret.interpolation = (CurveNetInterpolation)std::clamp(interpolationIndex - 1, 0, (int)CurveNetInterpolation::Cubic);
    }
    if (!ret.extendLeftFromInput) {
        ret.extendLeft = (CurveNetExtend)std::clamp(extendLeftIndex - 1, 0, (int)CurveNetExtend::Slope);
    }
    if (!ret.extendRightFromInput) {
        ret.extendRight = (CurveNetExtend)std::clamp(extendRightIndex - 1, 0, (int)CurveNetExtend::Slope);
    }
    if (!ret.defaultValueFromInput && defaultValue) {
        ret.defaultValue = defaultValue->getValueAtTime(kWholeCookFrame);
    }
    if (!CurveNetNode::checkCookSettings(&ret, error)) {
        return false;
    }

    std::map<NodePtr, InnerMessage> messages;
    CodeSnapshot code;
    std::shared_ptr<const Setup> setup = makeSetup(&messages, &code);
    postInnerMessages(messages);
    {
        std::lock_guard<std::mutex> lock(_setupLock);
        _setup = std::move(setup);
    }
    *settings = ret;

    return true;
} // CurveKernelGraph::resolveCookSettings

bool
CurveKernelGraph::passesFirstInputThrough() const
{
    NodePtr node = getNode();

    while (node) {
        const KnobBoolPtr disabled = node->getDisabledKnob();
        if (disabled && disabled->getValueAtTime(kWholeCookFrame)) {
            return true;
        }
        const NodeCollectionPtr collection = node->getGroup();
        const NodeGroup* const group = dynamic_cast<const NodeGroup*>(collection.get());
        node = group ? group->getNode() : NodePtr();
    }

    return false;
}

bool
CurveKernelGraph::cook(const CurveNetCookContext& context,
                       CurveNetSampleSet* out,
                       std::string* error)
{
    std::shared_ptr<const Setup> setup;
    {
        std::lock_guard<std::mutex> lock(_setupLock);
        setup = _setup;
    }
    if (!setup) {
        *error = "The network was not compiled before the cook";

        return false;
    }
    if (!setup->error.empty()) {
        *error = setup->error;

        return false;
    }
    // Input k is port k: getPorts() names the inputs in order.
    const CurveNetSampleSetConstPtr input = context.input(0);
    const CurveNetSampleSetConstPtr second = context.input(1);
    if (setup->blank) {
        return CurveKernelCook::cook(context, input, second, setup->scope, [](std::size_t) { return (const KernelProgram*)nullptr; }, CurveKernelParameters(), out, error);
    }
    if (!setup->compiled || !setup->compiled->program) {
        *error = "The network did not compile";

        return false;
    }

    CurveKernelParameters parameters = setup->parameters;
    for (const std::pair<std::string, KnobIPtr>& sampled : setup->sampled) {
        const CurveKernelParameters::iterator found = parameters.find(sampled.first);
        if ((found == parameters.end()) || (found->second.kind != CurveKernelParameterKind::eNumber)) {
            continue;
        }
        if (!CurveKernelCook::sampleKnob(context, input, setup->scope, sampled.second, &found->second, error)) {
            return false;
        }
    }
    const KernelProgram* program = setup->compiled->program.get();

    return CurveKernelCook::cook(context, input, second, setup->scope, [program](std::size_t) { return program; }, parameters, out, error);
} // CurveKernelGraph::cook

void
CurveKernelGraph::quitBackgroundWork(bool blocking)
{
    NetworkBuilder::quitBackgroundWork(blocking);
    CurveNetCookScheduler::quitCooksOf(this, blocking);
}

NATRON_NAMESPACE_EXIT
