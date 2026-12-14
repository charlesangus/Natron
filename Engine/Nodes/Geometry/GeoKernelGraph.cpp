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
    if (inputNb == 0) {
        return "Source";
    }

    return inputNb == 1 ? "Second" : std::string();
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
           "Source geometry, or once for the whole geometry, and Second supplies a second geometry "
           "to read.";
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
GeoKernelGraph::initializeKnobs()
{
    NodeGroup::initializeKnobs();

    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Controls"));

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
}

void
GeoKernelGraph::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    if (!graph || getNInputs() > 0) {
        return;
    }
    const GeoKernelContext& context = GeoKernelContext::instance();
    for (int i = 0; i < context.getInputCount(); ++i) {
        CreateNodeArgs args(PLUGINID_NATRON_INPUT, graph);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        // A saved project lists a group's nodes sorted by script name and a load recreates the
        // inputs in that order, so the script names must sort in input order; the label is what shows.
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, "Input" + std::to_string(i + 1));
        const NodePtr input = getApp()->createNode(args);
        if (input) {
            input->setLabel(context.getInputLabel(i));
        }
    }
    for (const char* pluginId : { PLUGINID_KERNEL_CONTEXT, PLUGINID_KERNEL_OUTPUT }) {
        CreateNodeArgs args(pluginId, graph);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        ignore_result(getApp()->createNode(args));
    }
}

GeoAttribClassEnum
GeoKernelGraph::runOver() const
{
    KnobChoicePtr knob = _runOver.lock();
    const int index = knob ? knob->getValue() : 0;

    return index >= 0 && index < int(std::size(kRunOverClasses)) ? kRunOverClasses[index] : eGeoAttribClassPoint;
}

namespace {

/**
 * Appends the nodes of group, and of the Groups nested in it, whose content the kernel depends on
 * though no result reads them: Write Attributes and Parameters, and the Group Inputs, whose type
 * the code converts to while the hashes of the nodes reading them skip them for what feeds the Group.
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
            || dynamic_cast<const KernelGroupInputNode*>(effect)) {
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
}

void
GeoKernelGraph::onNodeHashChanged(U64 hash)
{
    NetworkBuilder::onNodeHashChanged(hash);
    // An inner node's edit reaches the graph only through its hash: a cook still running has
    // the network it was generated from.
    _cook.noteEdit();
}

RenderContextReadSet
GeoKernelGraph::getExtraContextReads() const
{
    RenderContextReadSet reads = NetworkBuilder::getExtraContextReads();
    const KernelGenResult generated = generateKernelCode(*this, GeoKernelContext::instance());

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
    const KernelGenResult generated = generateKernelCode(*this, GeoKernelContext::instance(), options);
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

    KernelGenOptions options;
    options.time = args.time;
    options.view = args.view;
    options.attributeExists = [&primary, cls](const std::string& name) {
        return geoKernelFindsAttribute(primary, cls, name);
    };
    const KernelGenResult generated = generateKernelCode(*this, GeoKernelContext::instance(), options);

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
    std::string summary;
    for (const KernelGenMessage& error : generated.errors) {
        note(error.node, eMessageTypeError, error.message);
        summary += "\n" + (error.node ? innerPath(error.node) + ": " : std::string()) + error.message;
    }
    for (const KernelGenMessage& warning : generated.warnings) {
        note(warning.node, eMessageTypeWarning, warning.message);
    }
    if (generated.hasErrors()) {
        postInnerMessages(messages);
        *errorMessage = "The network has errors:" + summary;
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (isBlank(generated.source)) {
        postInnerMessages(messages);
        clearPersistentMessage(false);
        *outputDetail = source ? source : std::make_shared<const GeoDetail>();

        return eStatusOK;
    }

    GeoKernelParameters parameters = KernelParameterNode::readParameters(*this, args.time, args.view);
    for (const std::pair<const std::string, GeoKernelParameter>& parameter : generated.nodeParameters) {
        parameters[parameter.first] = parameter.second;
    }
    const std::shared_ptr<const GeoKernelCook::Compiled> compiled = _cook.compile(this, generated.source, cls, parameters);
    if (!compiled->program) {
        const NodePtr node = generated.nodeAtLine(compiled->error.line);
        // An error in lines the user wrote is told by their own numbering, not the generated source's.
        KernelCompileError reported = compiled->error;
        const int userLine = generated.userLineAt(reported.line);
        if (userLine > 0) {
            reported.line = userLine;
        }
        const std::string text = GeoKernelCook::compileErrorText(reported);
        if (node) {
            messages[node] = InnerMessage { eMessageTypeError, (userLine > 0) ? text : compiled->error.message };
        }
        postInnerMessages(messages);
        *errorMessage = node ? innerPath(node) + ": " + text : text;
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    postInnerMessages(messages);

    KnobStringPtr groupKnob = _group.lock();
    GeoKernelRunOptions runOptions;
    GeoKernelCook::fillRunOptions(*this, args.time, cls, groupKnob ? groupKnob->getValue() : std::string(), parameters, &runOptions);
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
