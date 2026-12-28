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

#include "GeoKernelGraph.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <list>
#include <span>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QMetaObject>
#include <QString>
#include <QStringList>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Network/Kernel/KernelCodegen.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/Kernel/KernelParameter.h"
#include "Engine/Nodes/Network/Kernel/KernelPortTypes.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {

const GeoAttribClassEnum kRunOverClasses[] = {
    eGeoAttribClassPoint,
    eGeoAttribClassPrimitive,
    eGeoAttribClassVertex,
    eGeoAttribClassDetail,
};

bool
isBlank(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c); });
}

} // namespace

const GeoKernelContext&
GeoKernelContext::instance()
{
    static const GeoKernelContext context;

    return context;
}

std::string
GeoKernelContext::getName() const
{
    return "geometry";
}

std::unique_ptr<GeoKernelBinding>
GeoKernelContext::createGeoBinding(GeoAttribClassEnum runOver,
                                   const GeoKernelParameters* parameters) const
{
    return std::make_unique<GeoKernelBinding>(runOver, parameters);
}

std::unique_ptr<KernelBinding>
GeoKernelContext::createBinding(int domain) const
{
    return createGeoBinding(GeoAttribClassEnum(domain));
}

const std::vector<KernelContextBuiltin>&
GeoKernelContext::getBuiltins() const
{
    static const std::vector<KernelContextBuiltin> builtins = {
        { "ptnum", "int" },
        { "primnum", "int" },
        { "vtxnum", "int" },
        { "elemnum", "int" },
        { "numpt", "int" },
        { "numprim", "int" },
        { "numvtx", "int" },
        { "numelem", "int" },
        { "Frame", "float" },
        { "Time", "float" },
        { "TimeInc", "float" },
    };

    return builtins;
}

const std::vector<KernelContextAttribute>&
GeoKernelContext::getStandardAttributes() const
{
    static const std::vector<KernelContextAttribute> attributes = {
        { "P", "vector" },
        { "N", "vector" },
        { "Cd", "vector" },
        { "v", "vector" },
        { "force", "vector" },
        { "id", "int" },
    };

    return attributes;
}

std::string
GeoKernelContext::getInputLabel(int inputNb) const
{
    return (inputNb >= 0) && (inputNb < getInputCount()) ? "Input " + std::to_string(inputNb) : std::string();
}

std::string
GeoKernelContext::readInputBuiltin(int inputNb,
                                   const std::string& name) const
{
    if (inputNb <= 0) {
        return "@" + name;
    }
    const std::string input = std::to_string(inputNb);
    if (name == "numpt") {
        return "npoints(" + input + ")";
    }
    if (name == "numprim") {
        return "nprimitives(" + input + ")";
    }
    if (name == "numvtx") {
        return "nvertices(" + input + ")";
    }
    if (name == "numelem") {
        // The element numbers that do not apply to the run class are -1, which tells the class apart.
        return "(@vtxnum >= 0 ? nvertices(" + input + ") : (@primnum >= 0 ? nprimitives(" + input + ") : (@ptnum >= 0 ? npoints(" + input + ") : 1)))";
    }

    return "@" + name;
}

GeoKernelGraph::GeoKernelGraph(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
{
}

GeoKernelGraph::~GeoKernelGraph()
{
}

std::vector<std::string>
GeoKernelGraph::builderTargets()
{
    return { kKernelTarget };
}

std::string
GeoKernelGraph::getPluginDescription() const
{
    return "Builds a geometry kernel from a network of nodes. Dive into the node to add nodes and "
           "connect their ports. The kernel runs once for each point, primitive or vertex of the "
           "geometry of Input 0, or once for the whole geometry, and Input 1 supplies a second "
           "geometry to read. The Input 0 and Input 1 nodes inside read the element the kernel runs "
           "on, and the element with the same number of the second geometry.";
}

void
GeoKernelGraph::getPluginGrouping(std::list<std::string>* grouping) const
{
    const QStringList levels = QString::fromUtf8(PLUGIN_GROUP_GEOMETRY_SCRIPT).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& level : levels) {
        grouping->push_back(level.toStdString());
    }
}

void
GeoKernelGraph::getPluginSearchAliases(std::vector<std::string>* aliases) const
{
    aliases->push_back("geovop");
    aliases->push_back("vop");
}

void
GeoKernelGraph::initializeKnobs()
{
    NodeGroup::initializeKnobs();

    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Controls"));
    // A network builder's knobs are made after the Node page, so the panel would open on Node.
    removeKnobFromList(page.get());
    insertKnob(0, page);

    KnobChoicePtr runOver = AppManager::createKnob<KnobChoice>(this, tr("Run Over"));
    runOver->setName(kGeoKernelGraphParamRunOver);
    runOver->setHintToolTip(tr("What the kernel runs once for: each point, each primitive, each vertex, or the "
                               "geometry as a whole. @name attributes read and write that class.")
                                .toStdString());
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("points", tr("Points").toStdString(), tr("Run once per point.").toStdString()));
    options.push_back(ChoiceOption("primitives", tr("Primitives").toStdString(), tr("Run once per primitive.").toStdString()));
    options.push_back(ChoiceOption("vertices", tr("Vertices").toStdString(), tr("Run once per vertex.").toStdString()));
    options.push_back(ChoiceOption("detail", tr("Detail").toStdString(), tr("Run once for the whole geometry.").toStdString()));
    runOver->populateChoices(options);
    runOver->setDefaultValue(0);
    runOver->setAnimationEnabled(false);
    runOver->setSecret(runsOverPointsOnly());
    page->addKnob(runOver);
    _runOver = runOver;

    KnobStringPtr group = AppManager::createKnob<KnobString>(this, tr("Group"));
    group->setName(kGeoKernelGraphParamGroup);
    group->setHintToolTip(tr("When set, the kernel runs only for the members of this group of the Run Over class; "
                             "the others pass through unchanged. Ignored when running over the detail.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobButtonPtr viewCode = AppManager::createKnob<KnobButton>(this, tr("View Code"));
    viewCode->setName(kGeoKernelGraphParamViewCode);
    viewCode->setHintToolTip(tr("Shows the code the network generates, with the lines of the selected node and the line "
                                "that failed to compile highlighted.")
                                 .toStdString());
    viewCode->setEvaluateOnChange(false);
    page->addKnob(viewCode);

    KnobStringPtr generatedCode = AppManager::createKnob<KnobString>(this, tr("Generated Code"));
    generatedCode->setName(kGeoKernelGraphParamGeneratedCode);
    generatedCode->setHintToolTip(tr("The code the network generates, for scripts to read.").toStdString());
    generatedCode->setAsKernelCode(kernelCatalogueContextId(getKernelContext()));
    generatedCode->setAnimationEnabled(false);
    generatedCode->setEvaluateOnChange(false);
    generatedCode->setHashExempt(true);
    generatedCode->setIsPersistent(false);
    generatedCode->setAllDimensionsEnabled(false);
    generatedCode->setSecret(true);
    page->addKnob(generatedCode);
    _generatedCode = generatedCode;

    KnobIntPtr codeErrorLine = AppManager::createKnob<KnobInt>(this, tr("Code Error Line"));
    codeErrorLine->setName(kGeoKernelGraphParamCodeErrorLine);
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

    scheduleCodeRefresh();
}

void
GeoKernelGraph::scheduleCodeRefresh()
{
    const NodePtr node = getNode();
    if (!node || !qApp || _codeRefreshPending.exchange(true)) {
        return;
    }
    const NodeWPtr weakNode = node;
    QMetaObject::invokeMethod(qApp, [weakNode]() {
        const NodePtr locked = weakNode.lock();
        const std::shared_ptr<GeoKernelGraph> graph = locked ? std::dynamic_pointer_cast<GeoKernelGraph>(locked->getEffectInstance()) : std::shared_ptr<GeoKernelGraph>();
        if (graph) {
            graph->_codeRefreshPending.store(false);
            graph->refreshCodeKnobs();
        } }, Qt::QueuedConnection);
}

GeoKernelGraph::CodeSnapshot
GeoKernelGraph::getCodeSnapshot() const
{
    {
        std::lock_guard<std::mutex> lock(_codeLock);
        if (_cookedCode.valid && (_cookedCode.edits == _codeEdits.load())) {
            return _cookedCode.code;
        }
    }
    KernelGenOptions options;
    options.time = getCurrentTime();
    useCookedAttributes(&options, nullptr);
    const KernelGenResult generated = generateKernelCode(*this, getKernelContext(), options);
    CodeSnapshot snapshot;
    snapshot.source = generated.source;
    for (const std::pair<const NodePtr, std::vector<int>>& entry : generated.nodeLines) {
        snapshot.nodeLines.emplace(entry.first, entry.second);
    }

    return snapshot;
}

void
GeoKernelGraph::refreshCodeKnobs()
{
    const CodeSnapshot snapshot = getCodeSnapshot();
    const KnobStringPtr code = _generatedCode.lock();
    const KnobIntPtr errorLine = _codeErrorLine.lock();

    if (code && (code->getValue() != snapshot.source)) {
        (void)code->setValue(snapshot.source, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    }
    if (errorLine && (errorLine->getValue() != snapshot.errorLine)) {
        (void)errorLine->setValue(snapshot.errorLine, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    }
    clearFixedCodeError();
}

void
GeoKernelGraph::clearFixedCodeError()
{
    if (!_codeErrorPosted.load()) {
        return;
    }
    std::uint64_t cookCount = 0;
    {
        std::lock_guard<std::mutex> lock(_codeLock);
        if (!_cookedCode.valid || (_cookedCode.edits == _codeEdits.load())) {
            return;
        }
        cookCount = _cookCount;
    }
    const double time = getCurrentTime();
    KernelGenOptions options;
    options.time = time;
    bool unknown = false;
    useCookedAttributes(&options, &unknown);
    if (!options.attributeExists) {
        return;
    }
    const KernelGenResult generated = generateKernelCode(*this, getKernelContext(), options);
    // Code that reads an attribute the last cook never looked up may differ on the real input.
    if (unknown || generated.hasErrors()) {
        return;
    }
    if (!isBlank(generated.source)) {
        GeoKernelParameters parameters = KernelParameterNode::readParameters(*this, time, ViewIdx(0));
        for (const std::pair<const std::string, GeoKernelParameter>& parameter : generated.nodeParameters) {
            parameters[parameter.first] = parameter.second;
        }
        if (!_metadataCook.compile(this, generated.source, runOver(), parameters)->program) {
            return;
        }
    }
    std::map<NodePtr, InnerMessage> messages;
    for (const KernelGenMessage& warning : generated.warnings) {
        if (!warning.node) {
            continue;
        }
        const std::map<NodePtr, InnerMessage>::iterator found = messages.find(warning.node);
        if (found == messages.end()) {
            messages.emplace(warning.node, InnerMessage { eMessageTypeWarning, warning.message });
        } else {
            found->second.text += "\n" + warning.message;
        }
    }
    {
        std::lock_guard<std::mutex> lock(_codeLock);
        if (_cookCount != cookCount) {
            return;
        }
        _codeErrorPosted.store(false);
    }
    postInnerMessages(messages);
    clearPersistentMessage(false);
}

void
GeoKernelGraph::recordCooked(CookedCode cooked,
                             bool codeError)
{
    {
        std::lock_guard<std::mutex> lock(_codeLock);
        _cookedCode = std::move(cooked);
        ++_cookCount;
        _codeErrorPosted.store(codeError);
    }
    scheduleCodeRefresh();
}

void
GeoKernelGraph::useCookedAttributes(KernelGenOptions* options,
                                    bool* unknown) const
{
    const GeoAttribClassEnum cls = runOver();
    std::map<std::string, bool> attributes;
    {
        std::lock_guard<std::mutex> lock(_codeLock);
        if (!_cookedCode.valid || (_cookedCode.attributeClass != cls)) {
            return;
        }
        attributes = _cookedCode.attributes;
    }
    options->attributeExists = [attributes, unknown](const std::string& name) {
        const std::map<std::string, bool>::const_iterator found = attributes.find(name);
        if (found == attributes.end()) {
            if (unknown) {
                *unknown = true;
            }

            return true;
        }

        return found->second;
    };
}

void
GeoKernelGraph::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    if (!graph || getNInputs() > 0) {
        return;
    }
    const KernelContext& context = getKernelContext();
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
        const NodePtr input = create(kernelContextPluginId(context, KernelContextPlugin::GraphInput), "Input" + std::to_string(i));
        if (input) {
            inputs.push_back(input);
        }
    }
    const NodePtr output = create(kernelContextPluginId(context, KernelContextPlugin::Output), std::string());

    // Without a GUI the nodes have no size, so a typical one keeps them apart.
    const double fallbackWidth = 120.;
    const double fallbackHeight = 60.;
    const double gap = 30.;
    const auto sizeOf = [fallbackWidth, fallbackHeight](const NodePtr& node, double* width, double* height) {
        node->getSize(width, height);
        if ((*width <= 0.) || (*height <= 0.)) {
            *width = fallbackWidth;
            *height = fallbackHeight;
        }
    };
    // The graph flows left to right: the inputs stack in a column and the Output sits five node
    // widths to their right, leaving room for the nodes in between.
    double y = 0.;
    double columnWidth = 0.;
    for (const NodePtr& input : inputs) {
        double width = 0.;
        double height = 0.;
        sizeOf(input, &width, &height);
        input->setPosition(0., y);
        y += height + gap;
        columnWidth = std::max(columnWidth, width);
    }
    if (output) {
        output->setPosition(inputs.empty() ? 0. : columnWidth * 6., 0.);
    }
}

int
GeoKernelGraph::getGraphInputCount() const
{
    return getKernelContext().getInputCount();
}

std::string
GeoKernelGraph::getInputLabel(int inputNb) const
{
    const NodePtr input = getGroupInputNode(inputNb);
    const std::string label = (input && input->isActivated()) ? input->getLabel_mt_safe() : std::string();

    return label.empty() ? getKernelContext().getInputLabel(inputNb) : label;
}

GeoAttribClassEnum
GeoKernelGraph::runOver() const
{
    if (runsOverPointsOnly()) {
        return eGeoAttribClassPoint;
    }
    KnobChoicePtr knob = _runOver.lock();
    const int index = knob ? knob->getValue() : 0;

    return index >= 0 && index < int(std::size(kRunOverClasses)) ? kRunOverClasses[index] : eGeoAttribClassPoint;
}

namespace {

/**
 * Appends the nodes of group, and of the Groups nested in it, whose content the kernel depends on
 * though no result reads them: Write Attributes and Parameters, the Group Inputs, whose type the
 * code converts to, and the graph's Input nodes, whose input number the code reads; the hashes of
 * the nodes reading those inputs skip them for what feeds the group.
 **/
void
appendExtraHashNodes(const NodeGroup& group,
                     std::vector<NodePtr>* nodes)
{
    NodesList active;

    group.getActiveNodes(&active);
    for (const NodePtr& node : active) {
        const EffectInstance* effect = node ? node->getEffectInstance().get() : nullptr;
        if (dynamic_cast<const KernelWriteAttributeNode*>(effect) || dynamic_cast<const KernelParameterNode*>(effect)
            || dynamic_cast<const KernelGroupInputNode*>(effect) || dynamic_cast<const KernelGraphInputNode*>(effect)) {
            nodes->push_back(node);
        } else if (const KernelGroup* nested = dynamic_cast<const KernelGroup*>(effect)) {
            appendExtraHashNodes(*nested, nodes);
        }
    }
}

} // namespace

std::vector<NodePtr>
GeoKernelGraph::extraHashNodes() const
{
    std::vector<NodePtr> ret;

    appendExtraHashNodes(*this, &ret);

    return ret;
}

std::string
GeoKernelGraph::innerPath(const NodePtr& node) const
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

void
GeoKernelGraph::appendNodeContentHash(ContentHasher& h) const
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
GeoKernelGraph::appendExtraHashSources(std::vector<NodePtr>* sources) const
{
    NetworkBuilder::appendExtraHashSources(sources);

    const std::vector<NodePtr> nodes = extraHashNodes();
    sources->insert(sources->end(), nodes.begin(), nodes.end());
}

void
GeoKernelGraph::abortCooksStaleAfterEdit()
{
    NetworkBuilder::abortCooksStaleAfterEdit();
    _cook.noteEdit();
    _codeEdits.fetch_add(1);
    scheduleCodeRefresh();
}

void
GeoKernelGraph::onNodeHashChanged(U64 hash)
{
    NetworkBuilder::onNodeHashChanged(hash);
    // An inner node's edit reaches the graph only through its hash: a cook still running has
    // the network it was generated from.
    _cook.noteEdit();
    _codeEdits.fetch_add(1);
    scheduleCodeRefresh();
}

RenderContextReadSet
GeoKernelGraph::getExtraContextReads() const
{
    RenderContextReadSet reads = NetworkBuilder::getExtraContextReads();
    const KernelGenResult generated = generateKernelCode(*this, getKernelContext());

    // A text match rather than a compile: it may read loop.dt when it does not, never the reverse.
    if (generated.source.find("TimeInc") != std::string::npos) {
        reads.add(RenderContextName::loop("dt"));
    }

    return reads;
}

StatusEnum
GeoKernelGraph::getPreferredMetadataAt(double time,
                                       ViewIdx view,
                                       NodeMetadata& metadata)
{
    KernelGenOptions options;
    options.time = time;
    options.view = view;
    const KernelGenResult generated = generateKernelCode(*this, getKernelContext(), options);
    if (generated.hasErrors() || isBlank(generated.source)) {
        return eStatusOK;
    }
    // The inner nodes' knobs are not the graph's, so their animation does not make it vary on its own.
    for (const std::pair<const NodePtr, std::vector<int>>& entry : generated.nodeLines) {
        const EffectInstancePtr effect = entry.first ? entry.first->getEffectInstance() : EffectInstancePtr();
        if (effect && effect->getHasAnimation()) {
            metadata.setIsFrameVarying(true);

            return eStatusOK;
        }
    }
    // @Frame and @Time change the output every frame with nothing animated.
    GeoKernelParameters parameters = KernelParameterNode::readParameters(*this, time, view);
    for (const std::pair<const std::string, GeoKernelParameter>& parameter : generated.nodeParameters) {
        parameters[parameter.first] = parameter.second;
    }
    const std::shared_ptr<const GeoKernelCook::Compiled> compiled = _metadataCook.compile(this, generated.source, runOver(), parameters);
    if (compiled->program && geoKernelReadsTime(*compiled->program)) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

void
GeoKernelGraph::postInnerMessages(const std::map<NodePtr, InnerMessage>& messages)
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

std::shared_ptr<const GeoKernelCook::Compiled>
GeoKernelGraph::kernelSetup(double time,
                            ViewIdx view,
                            const std::function<bool(const std::string&)>& attributeExists,
                            KernelGenResult* generated,
                            GeoKernelSetup* setup) const
{
    KernelGenOptions options;
    options.time = time;
    options.view = view;
    options.attributeExists = attributeExists;
    *generated = generateKernelCode(*this, getKernelContext(), options);
    setup->runOver = runOver();
    if (generated->hasErrors()) {
        setup->blank = false;
        setup->compileError = "The network has errors:";
        for (const KernelGenMessage& error : generated->errors) {
            setup->compileError += "\n" + (error.node ? innerPath(error.node) + ": " : std::string()) + error.message;
        }

        return std::shared_ptr<const GeoKernelCook::Compiled>();
    }
    if (isBlank(generated->source)) {
        setup->blank = true;

        return std::shared_ptr<const GeoKernelCook::Compiled>();
    }
    setup->blank = false;
    setup->parameters = KernelParameterNode::readParameters(*this, time, view);
    for (const std::pair<const std::string, GeoKernelParameter>& parameter : generated->nodeParameters) {
        setup->parameters[parameter.first] = parameter.second;
    }
    const std::shared_ptr<const GeoKernelCook::Compiled> compiled = _cook.compile(this, generated->source, setup->runOver, setup->parameters);
    setup->program = compiled->program;
    if (!compiled->program) {
        const NodePtr node = generated->nodeAtLine(compiled->error.line);
        // An error in lines the user wrote is told by their own numbering, not the generated source's.
        KernelCompileError reported = compiled->error;
        const int userLine = generated->userLineAt(reported.line);
        if (userLine > 0) {
            reported.line = userLine;
        }
        const std::string text = GeoKernelCook::compileErrorText(reported);
        setup->compileError = node ? innerPath(node) + ": " + text : text;

        return compiled;
    }
    KnobStringPtr groupKnob = _group.lock();
    GeoKernelCook::fillRunOptions(*this, time, setup->runOver, groupKnob ? groupKnob->getValue() : std::string(), setup->parameters, &setup->options);

    return compiled;
}

StatusEnum
GeoKernelGraph::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const GeoDetailConstPtr source = args.getInputDetail(0);
    const GeoDetailConstPtr second = args.getInputDetail(1);
    const GeoDetail empty;
    const GeoDetail& primary = source ? *source : empty;
    const GeoAttribClassEnum cls = runOver();
    const std::uint64_t editsAtStart = _codeEdits.load();

    std::map<std::string, bool> attributes;
    const auto attributeExists = [&primary, cls, &attributes](const std::string& name) {
        const bool exists = geoKernelFindsAttribute(primary, cls, name);
        attributes[name] = exists;

        return exists;
    };
    KernelGenResult generated;
    GeoKernelSetup setup;
    const std::shared_ptr<const GeoKernelCook::Compiled> compiled = kernelSetup(args.time, args.view, attributeExists, &generated, &setup);
    const auto record = [this, &generated, &attributes, cls, editsAtStart](int errorLine,
                                                                           bool codeError) {
        CookedCode cooked;
        cooked.code.source = generated.source;
        for (const std::pair<const NodePtr, std::vector<int>>& entry : generated.nodeLines) {
            cooked.code.nodeLines.emplace(entry.first, entry.second);
        }
        cooked.code.errorLine = errorLine;
        cooked.edits = editsAtStart;
        cooked.valid = true;
        cooked.attributes = attributes;
        cooked.attributeClass = cls;
        recordCooked(std::move(cooked), codeError);
    };

    std::map<NodePtr, InnerMessage> messages;
    const auto note = [&messages](const NodePtr& node,
                                  MessageTypeEnum type,
                                  const std::string& text) {
        if (!node) {
            return;
        }
        const std::map<NodePtr, InnerMessage>::iterator found = messages.find(node);
        if (found == messages.end()) {
            messages.emplace(node, InnerMessage { type, text });
        } else if (found->second.type == type) {
            found->second.text += "\n" + text;
        }
    };
    for (const KernelGenMessage& error : generated.errors) {
        note(error.node, eMessageTypeError, error.message);
    }
    for (const KernelGenMessage& warning : generated.warnings) {
        note(warning.node, eMessageTypeWarning, warning.message);
    }
    if (generated.hasErrors()) {
        record(0, true);
        postInnerMessages(messages);
        *errorMessage = setup.compileError;
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (setup.blank) {
        record(0, false);
        postInnerMessages(messages);
        clearPersistentMessage(false);
        *outputDetail = source ? source : std::make_shared<const GeoDetail>();

        return eStatusOK;
    }

    record(compiled->program ? 0 : compiled->error.line, !compiled->program);
    if (!compiled->program) {
        const NodePtr node = generated.nodeAtLine(compiled->error.line);
        if (node) {
            KernelCompileError reported = compiled->error;
            const int userLine = generated.userLineAt(reported.line);
            if (userLine > 0) {
                reported.line = userLine;
            }
            messages[node] = InnerMessage { eMessageTypeError, (userLine > 0) ? GeoKernelCook::compileErrorText(reported) : compiled->error.message };
        }
        postInnerMessages(messages);
        *errorMessage = setup.compileError;
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    postInnerMessages(messages);

    GeoKernelRunOptions& runOptions = setup.options;
    const std::array<const GeoDetail*, 2> inputs = { &primary, second.get() };

    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    GeoKernelCook::RunContext context;
    context.render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    context.nodeAborted = [this]() { return aborted(); };
    const GeoKernelCook::Outcome outcome = _cook.run(*compiled, cls, std::span<const GeoDetail* const>(inputs), runOptions, context);
    if (outcome.status == GeoKernelCook::Status::eAborted) {
        return eStatusFailed;
    }
    if (outcome.status == GeoKernelCook::Status::eFailed) {
        setPersistentMessage(eMessageTypeError, outcome.error);
        *errorMessage = outcome.error;

        return eStatusFailed;
    }

    if (outcome.fallback.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeInfo, "Ran on the CPU: " + outcome.fallback);
    }
    *outputDetail = outcome.detail;

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
