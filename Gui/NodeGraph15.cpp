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

#include "NodeGraph.h"
#include "NodeGraphClickSelect.h"
#include "NodeGraphPrivate.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QCursor>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"

#include "Gui/BackdropGui.h"
#include "Gui/ConnectorCycle.h"
#include "Gui/Edge.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiMacros.h"
#include "Gui/NodeGraphPickUp.h"
#include "Gui/NodeGraphUndoRedo.h"
#include "Gui/NodeGui.h"
#include "Gui/PortAttributeList.h"
#include "Gui/PortListLayout.h"
#include "Gui/PortNodeGui.h"
#include "Gui/TabMenuBridge.h"
#include "Gui/UndoHistory.h"
#include "Gui/VerticalLayout.h"

#include "Global/QtCompat.h"

#define NATRON_GRAPH_AUTO_SCROLL_OFFSET 20
#define NATRON_AUTO_SCROLL_TIMEOUT_MS 50


NATRON_NAMESPACE_ENTER
static bool
handleConnectionError(const NodeGuiPtr& outputNode,
                      const NodeGuiPtr& inputNode,
                      int inputNb)
{
    if (NodeGraph::refuseLockedInput(outputNode, inputNb)) {
        return false;
    }
    NodePtr conflictingNode;
    Node::CanConnectInputReturnValue linkRetCode = outputNode->getNode()->canConnectInput(inputNode->getNode(), inputNb, &conflictingNode);

    if ( (linkRetCode != Node::eCanConnectInput_ok) && (linkRetCode != Node::eCanConnectInput_inputAlreadyConnected) ) {
        // The check judged the current frame, so quote that frame's values.
        const double time = outputNode->getNode()->getApp()->getTimeLine()->currentFrame();
        const NodeMetadataConstPtr outputMetadata = outputNode->getNode()->getEffectInstance()->getMetadata(time, ViewIdx(0));
        const NodeMetadataConstPtr inputMetadata = inputNode->getNode()->getEffectInstance()->getMetadata(time, ViewIdx(0));
        const double outputPAR = outputMetadata ? outputMetadata->getPixelAspectRatio(-1) : 1.;
        const double inputPAR = inputMetadata ? inputMetadata->getPixelAspectRatio(-1) : 1.;
        const double outputFPS = outputMetadata ? outputMetadata->getOutputFrameRate() : 0.;
        const double inputFPS = inputMetadata ? inputMetadata->getOutputFrameRate() : 0.;
        if (linkRetCode == Node::eCanConnectInput_differentPars) {
            QString error = QCoreApplication::translate("NodeGraph", "%1 and %2 do not have the same pixel aspect ratio (%3 vs. %4), and %1 does not support inputs with different pixel aspect ratio.\n"
                                                                     "This might yield unwanted results.")
                                .arg(QString::fromUtf8(outputNode->getNode()->getLabel().c_str()))
                                .arg(QString::fromUtf8(inputNode->getNode()->getLabel().c_str()))
                                .arg(outputPAR)
                                .arg(inputPAR);
            Notifications::warning(QCoreApplication::translate("NodeGraph", "Different pixel aspect").toStdString(),
                                   error.toStdString());

            return true;
        } else if (linkRetCode == Node::eCanConnectInput_differentFPS) {
            QString error = QCoreApplication::translate("NodeGraph", "%1 and %2 do not have the same frame rate (%3 vs. %4).\n"
                                                                     "This might yield unwanted results.\n"
                                                                     "Either change the FPS from the Read node parameters or change the settings of the project.")
                                .arg(QString::fromUtf8(outputNode->getNode()->getLabel().c_str()))
                                .arg(QString::fromUtf8(inputNode->getNode()->getLabel().c_str()))
                                .arg(outputFPS)
                                .arg(inputFPS);
            Notifications::warning(QCoreApplication::translate("NodeGraph", "Different frame rate").toStdString(),
                                   error.toStdString());

            return true;
        } else if (linkRetCode == Node::eCanConnectInput_groupHasNoOutput) {
            QString error = QCoreApplication::translate("NodeGraph", "You cannot connect %1 to %2, because it is a group which does not have an Output node.")
                            .arg( QString::fromUtf8( outputNode->getNode()->getLabel().c_str() ) )
                            .arg( QString::fromUtf8( inputNode->getNode()->getLabel().c_str() ) );
            Notifications::error(QCoreApplication::translate("NodeGraph", "Different frame rate").toStdString(),
                                 error.toStdString());
        } else if (linkRetCode == Node::eCanConnectInput_multiResNotSupported) {
            QString error = QCoreApplication::translate("NodeGraph", "You cannot connect %1 to %2 because multi-resolution is not supported on %1, "
                                                        "which means that it cannot receive images with a lower left corner different than (0,0) and cannot have "
                                                        "multiple inputs/outputs with different image sizes.\n"
                                                        "To overcome this, use a Resize or Crop node upstream to change the image size. In some cases you might also need to make sure the input image size is the project size.").arg( QString::fromUtf8( outputNode->getNode()->getLabel().c_str() ) )
                            .arg( QString::fromUtf8( inputNode->getNode()->getLabel().c_str() ) );
            Notifications::error(QCoreApplication::translate("NodeGraph", "Multi-resolution not supported").toStdString(),
                                 error.toStdString());
        } else if (linkRetCode == Node::eCanConnectInput_incompatibleDataKind) {
            QString error = QCoreApplication::translate("NodeGraph", "You cannot connect %1 to %2 because the data produced is incompatible with %3.")
                                .arg(QString::fromUtf8(outputNode->getNode()->getLabel().c_str()))
                                .arg(QString::fromUtf8(inputNode->getNode()->getLabel().c_str()))
                                .arg(conflictingNode ? QString::fromUtf8(conflictingNode->getLabel().c_str()) : QString::fromUtf8(outputNode->getNode()->getLabel().c_str()));
            Notifications::error(QCoreApplication::translate("NodeGraph", "Incompatible data kind").toStdString(),
                                 error.toStdString());
        } else if (linkRetCode == Node::eCanConnectInput_refusedNode) {
            std::string reason;
            (void)outputNode->getNode()->refusesInputNode(inputNode->getNode(), inputNb, &reason);
            QString error = QCoreApplication::translate("NodeGraph", "You cannot connect %1 to %2: %3.")
                                .arg(QString::fromUtf8(inputNode->getNode()->getLabel().c_str()))
                                .arg(QString::fromUtf8(outputNode->getNode()->getLabel().c_str()))
                                .arg(QString::fromUtf8(reason.c_str()));
            Notifications::error(QCoreApplication::translate("NodeGraph", "Refused input").toStdString(),
                                 error.toStdString());
        } else if (linkRetCode == Node::eCanConnectInput_incompatiblePorts) {
            std::string reason;
            (void)NetworkNode::checkInputConnection(inputNode->getNode(), *outputNode->getNode(), inputNb, &reason);
            QString error = QCoreApplication::translate("NodeGraph", "You cannot connect %1 to %2: %3.")
                                .arg(QString::fromUtf8(inputNode->getNode()->getLabel().c_str()))
                                .arg(QString::fromUtf8(outputNode->getNode()->getLabel().c_str()))
                                .arg(QString::fromUtf8(reason.c_str()));
            Notifications::error(QCoreApplication::translate("NodeGraph", "Incompatible ports").toStdString(),
                                 error.toStdString());
        }

        return false;
    }

    if ( (linkRetCode == Node::eCanConnectInput_ok) && outputNode->getNode()->getEffectInstance()->isReader() &&
         ( inputNode->getNode()->getPluginID() != PLUGINID_OFX_RUNSCRIPT) &&
         !inputNode->getNode()->getEffectInstance()->isWriter() ) {
        Notifications::warning(QCoreApplication::translate("NodeGraph", "Reader input").toStdString(),
                               QCoreApplication::translate("NodeGraph", "Connecting an input to a Reader node "
                                                                        "is only useful when connecting to the output of a Writer "
                                                                        "or RunScript node "
                                                                        "so that the Reader automatically reads an image "
                                                                        "when the render of the Writer or RunScript is done.")
                                   .toStdString());
    }

    return true;
} // handleConnectionError

bool
NodeGraph::connectInputArrowToNode(Edge* arrow,
                                   const NodeGuiPtr& target,
                                   const std::string& output)
{
    assert(arrow && !arrow->isOutputEdge());
    NodeGuiPtr nodeHoldingEdge = arrow->getDest();
    assert(nodeHoldingEdge);

    bool ok = handleConnectionError(nodeHoldingEdge, target, arrow->getInputNumber());
    if (ok) {
        ConnectCommand* command = new ConnectCommand(this, arrow, arrow->getSource(), target);
        const NodePtr holder = nodeHoldingEdge->getNode();
        std::string layer;
        if (holder && holder->isEffectViewer() && target && viewedShaderLayerFor(holder, target->getNode(), output, &layer)) {
            command->setViewerLayer(layer);
        }
        pushUndoCommand(command, NodesGuiList { nodeHoldingEdge, arrow->getSource(), target });
    }

    return ok;
}

bool
NodeGraph::dropArrowOnConnector(Edge* arrow,
                                const QPoint& viewportPos,
                                bool* connected)
{
    NodeGuiPtr target;
    ConnectorHit hit;
    const bool taken = connectorTakingDrop(arrow, viewportPos, &target, &hit);
    *connected = taken && connectArrowToConnector(arrow, target, hit);

    return taken;
}

bool
NodeGraph::connectorTakingDrop(Edge* arrow,
                               const QPoint& viewportPos,
                               NodeGuiPtr* target,
                               ConnectorHit* hit)
{
    const double zoomFactor = transform().mapRect(QRectF(0, 0, 1, 1)).width();
    assert(zoomFactor != 0);
    const double reach = std::max(Edge::grabRadiusPixels(false) / zoomFactor, VerticalLayout::connectorHitRadius());
    NodeGuiPtr holder = arrow->isOutputEdge() ? arrow->getSource() : arrow->getDest();
    if (!holder) {
        return false;
    }
    if (!bodyConnectorAt(viewportPos, reach, target, hit)) {
        return false;
    }
    if (*target == holder) {
        return false;
    }
    if (!arrow->isOutputEdge()) {
        return hit->kind == eConnectorKindOutput;
    }

    return (hit->kind == eConnectorKindInput) && (*target)->getInputArrow(hit->inputNb);
}

bool
NodeGraph::connectArrowToConnector(Edge* arrow,
                                   const NodeGuiPtr& target,
                                   const ConnectorHit& hit)
{
    if (!arrow->isOutputEdge()) {
        return connectInputArrowToNode(arrow, target, (hit.kind == eConnectorKindOutput) ? hit.outputName : std::string());
    }
    NodeGuiPtr holder = arrow->getSource();
    Edge* input = target->getInputArrow(hit.inputNb);
    if (!handleConnectionError(target, holder, hit.inputNb)) {
        return false;
    }
    pushUndoCommand(new ConnectCommand(this, input, input->getSource(), holder),
                    NodesGuiList { target, input->getSource(), holder });

    return true;
}

// Connects the node owning an output stub to the target's preferred input, as one undo step.
bool
NodeGraph::connectOutputArrowToNode(Edge* arrow,
                                    const NodeGuiPtr& target)
{
    assert(arrow && arrow->isOutputEdge());

    return connectSourceToPreferredInput(arrow->getSource(), target);
}

// The kind of data a pipe carries: its source's output, or for an input with no source, what that
// input takes. Polymorphic when the source's kind is not resolved.
static DataKindEnum
arrowDataKind(Edge* arrow)
{
    NodeGuiPtr sourceGui = arrow->getSource();
    NodePtr source = sourceGui ? sourceGui->getNode() : NodePtr();
    if (source) {
        return source->getOutputDataKindIfKnown().value_or(eDataKindPolymorphic);
    }
    NodeGuiPtr destGui = arrow->isOutputEdge() ? NodeGuiPtr() : arrow->getDest();
    NodePtr dest = destGui ? destGui->getNode() : NodePtr();
    EffectInstancePtr effect = dest ? dest->getEffectInstance() : EffectInstancePtr();

    return effect ? effect->getInputDataKind(arrow->getInputNumber()) : eDataKindPolymorphic;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

// Moves a classic connection among the inputs of the node it feeds.
class ClassicWireRewire
    : public ConnectorCycle::Rewire {
public:
    ClassicWireRewire(NodeGraph* graph,
                      ClassicWireCommand* wire)
        : _graph(graph)
        , _wire(wire)
    {
    }

    virtual bool connectTo(const ConnectorHit& candidate) OVERRIDE FINAL
    {
        return _wire && (candidate.kind == eConnectorKindInput) && _wire->setInput(candidate.inputNb);
    }

    virtual void disconnectLifted(const NodeGuiPtr& lifted,
                                  int inputNb) OVERRIDE FINAL
    {
        Edge* input = lifted->getInputArrow(inputNb);
        NodeGuiPtr source = input ? input->getSource() : NodeGuiPtr();
        if (source) {
            _graph->pushUndoCommand(new ConnectCommand(_graph, lifted, inputNb, source, NodeGuiPtr()),
                                    NodesGuiList { lifted, source });
        }
    }

private:
    NodeGraph* const _graph;
    // Null when there is only one connection to keep.
    ClassicWireCommand* const _wire;
};

bool
acceptsConnection(Node::CanConnectInputReturnValue ret)
{
    return (ret == Node::eCanConnectInput_ok) || (ret == Node::eCanConnectInput_differentFPS) || (ret == Node::eCanConnectInput_differentPars);
}

// The inputs of created that source can feed, mask and side inputs and a whole unfolding run
// included: the one auto-connect prefers first, then the others in order.
std::vector<ConnectorHit>
classicInputsTaking(const NodeGuiPtr& created,
                    const NodeGuiPtr& source)
{
    std::vector<ConnectorHit> hits;
    NodePtr node = created->getNode();
    NodePtr src = source->getNode();
    if (!node || !src) {
        return hits;
    }
    const int count = node->getNInputs();
    const int preferred = node->getPreferredInputForConnection(src->getOutputDataKindIfKnown());
    ConnectorHit hit;
    hit.kind = eConnectorKindInput;
    if ((preferred >= 0) && (preferred < count) && !node->isInputLocked(preferred) && acceptsConnection(node->canConnectInput(src, preferred))) {
        hit.inputNb = preferred;
        hits.push_back(hit);
    }
    for (int i = 0; i < count; ++i) {
        if ((i != preferred) && !node->isInputLocked(i) && acceptsConnection(node->canConnectInput(src, i))) {
            hit.inputNb = i;
            hits.push_back(hit);
        }
    }

    return hits;
}

// The inputs a classic connect to input inputNb of dst cycles through: that input, connected or
// not, then the free inputs of dst that source can feed. Judged before connecting, since a
// connected input takes no other source.
std::vector<ConnectorHit>
classicConnectCandidates(const NodeGuiPtr& dst,
                         const NodeGuiPtr& source,
                         int inputNb)
{
    std::vector<ConnectorHit> hits = classicInputsTaking(dst, source);
    for (std::vector<ConnectorHit>::iterator it = hits.begin(); it != hits.end(); ++it) {
        if (it->inputNb == inputNb) {
            hits.erase(it);
            break;
        }
    }
    ConnectorHit hit;
    hit.kind = eConnectorKindInput;
    hit.inputNb = inputNb;
    hits.insert(hits.begin(), hit);

    return hits;
}

// Moves the selected node's connection among the inputs of the node a plain Tab creation made.
// It reconnects with no command of its own, because the creation's undo deactivates the node,
// which hands its outputs to its one connected input whichever it is. A command of its own would
// undo before that and leave no input to hand the selected node's former outputs back to.
class TabCreationRewire
    : public ConnectorCycle::Rewire {
public:
    TabCreationRewire(const NodeGuiPtr& created,
                      const NodeGuiPtr& source,
                      int inputNb)
        : _created(created)
        , _source(source)
        , _inputNb(inputNb)
    {
    }

    virtual bool connectTo(const ConnectorHit& candidate) OVERRIDE FINAL
    {
        NodeGuiPtr created = _created.lock();
        NodeGuiPtr source = _source.lock();
        if (!created || !source || (candidate.kind != eConnectorKindInput)) {
            return false;
        }
        if (candidate.inputNb == _inputNb) {
            return true;
        }
        NodePtr node = created->getNode();
        NodePtr src = source->getNode();
        if (node->getInput(_inputNb) == src) {
            node->disconnectInput(_inputNb);
        }
        const bool connected = node->connectInput(src, candidate.inputNb);
        if (connected) {
            _inputNb = candidate.inputNb;
        } else {
            ignore_result(node->connectInput(src, _inputNb));
        }
        created->refreshEdges();
        created->refreshEdgesVisility();
        source->refreshEdgesVisility();

        return connected;
    }

    virtual void disconnectLifted(const NodeGuiPtr& /*lifted*/,
                                  int /*inputNb*/) OVERRIDE FINAL
    {
    }

private:
    const NodeGuiWPtr _created;
    const NodeGuiWPtr _source;
    int _inputNb;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

// Moves the arrowhead end of a connected pipe: the input it fed is disconnected and the target's
// preferred input takes the same source, as one undo step.
bool
NodeGraph::moveInputArrowDestinationToNode(Edge* arrow,
                                           const NodeGuiPtr& target)
{
    assert(arrow && !arrow->isOutputEdge());
    NodeGuiPtr source = arrow->getSource();
    NodeGuiPtr oldDest = arrow->getDest();
    if (!source || !oldDest || !target) {
        return false;
    }
    int preferredInput = target->getNode()->getPreferredInputForConnection(source->getNode()->getOutputDataKindIfKnown());
    if (preferredInput == -1) {
        return false;
    }
    Edge* targetInput = target->getInputArrow(preferredInput);
    if (!targetInput || !handleConnectionError(target, source, preferredInput)) {
        return false;
    }

    const std::vector<ConnectorHit> candidates = classicConnectCandidates(target, source, preferredInput);
    _imp->_connectorCycle.forget();
    QUndoCommand* moveCommand = new QUndoCommand(tr("Move pipe"));
    new ConnectCommand(this, arrow, source, NodeGuiPtr(), moveCommand);
    ClassicWireCommand* wire = new ClassicWireCommand(this, source, target, preferredInput, moveCommand);
    pushUndoCommand(moveCommand, NodesGuiList { oldDest, source, target, targetInput->getSource() });
    if ((candidates.size() >= 2) && (target->getNode()->getInput(preferredInput) == source->getNode())) {
        _imp->_connectorCycle.prepare(target, candidates, 0, std::unique_ptr<ConnectorCycle::Rewire>(new ClassicWireRewire(this, wire)));
        _imp->_connectorCycle.begin(target);
    }

    return true;
}

bool
NodeGraph::connectSourceToPreferredInput(const NodeGuiPtr& source,
                                         const NodeGuiPtr& target)
{
    if (!source || !target || (target == source)) {
        return false;
    }
    int preferredInput = target->getNode()->getPreferredInputForConnection(source->getNode()->getOutputDataKindIfKnown());
    if (preferredInput == -1) {
        return false;
    }
    Edge* targetInput = target->getInputArrow(preferredInput);
    if (!targetInput || !handleConnectionError(target, source, preferredInput)) {
        return false;
    }
    const std::vector<ConnectorHit> candidates = classicConnectCandidates(target, source, preferredInput);
    _imp->_connectorCycle.forget();
    ClassicWireCommand* wire = new ClassicWireCommand(this, source, target, preferredInput);
    pushUndoCommand(wire, NodesGuiList { target, targetInput->getSource(), source });
    // A refused wire is deleted by the history, so the input is checked instead of the command.
    if ((candidates.size() >= 2) && (target->getNode()->getInput(preferredInput) == source->getNode())) {
        _imp->_connectorCycle.prepare(target, candidates, 0, std::unique_ptr<ConnectorCycle::Rewire>(new ClassicWireRewire(this, wire)));
        _imp->_connectorCycle.begin(target);
    }

    return true;
}

void
NodeGraph::armTabCreationCycle()
{
    _imp->_tabCreationCycleNode.reset();
    _imp->_tabCreationCycleArmed = (_imp->_selection.size() == 1);
}

void
NodeGraph::beginTabCreationCycle()
{
    const bool armed = _imp->_tabCreationCycleArmed;
    NodeGuiPtr created = _imp->_tabCreationCycleNode.lock();

    _imp->_tabCreationCycleArmed = false;
    _imp->_tabCreationCycleNode.reset();
    if (armed && created) {
        _imp->_connectorCycle.begin(created);
    }
}

bool
NodeGraph::connectCreatedToSelection(const NodeGuiPtr& created,
                                     const NodeGuiPtr& selected,
                                     int inputNb)
{
    NodePtr node = created->getNode();
    NodePtr src = selected->getNode();
    // Judged before connecting, since an input that is connected takes no other source.
    std::vector<ConnectorHit> candidates;
    if (_imp->_tabCreationCycleArmed && !_imp->_tabCreationCycleNode.lock()) {
        candidates = classicInputsTaking(created, selected);
    }
    if (!node->connectInput(src, inputNb)) {
        return false;
    }
    std::size_t start = candidates.size();
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if (candidates[i].inputNb == inputNb) {
            start = i;
            break;
        }
    }
    if ((candidates.size() >= 2) && (start < candidates.size())) {
        _imp->_connectorCycle.prepare(created, candidates, start,
                                      std::unique_ptr<ConnectorCycle::Rewire>(new TabCreationRewire(created, selected, inputNb)));
        _imp->_tabCreationCycleNode = created;
    }

    return true;
}

// The pipe is put back as it was before the gesture before the menu opens, so a menu closed with
// no choice leaves the graph as it was. The edge is looked up again once the node exists, since
// creating a node can rebuild a node's input edges.
bool
NodeGraph::launchClassicShiftDropMenu(Edge* arrow,
                                      const QPointF& dropScenePos)
{
    arrow->initLine();
    const bool isOutput = arrow->isOutputEdge();
    NodeGuiPtr holder = isOutput ? arrow->getSource() : arrow->getDest();
    if (!holder) {
        return false;
    }
    const int inputNb = isOutput ? -1 : arrow->getInputNumber();

    TabMenuBridge::LaunchContext context;
    if (isOutput) {
        context.inputKind = arrowDataKind(arrow);
    } else {
        EffectInstancePtr effect = holder->getNode()->getEffectInstance();
        context.outputKind = effect ? effect->getInputDataKind(inputNb) : eDataKindPolymorphic;
        // A connected pipe's old source is wired to the new node as well.
        if (arrow->getSource()) {
            context.sourceKind = arrowDataKind(arrow);
        }
    }
    context.network = TabMenuBridge::networkFilterOf(this);
    context.initialText = std::string();
    context.decorateArgs = [dropScenePos](CreateNodeArgs& args) {
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, dropScenePos.x(), 0);
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, dropScenePos.y(), 1);
    };
    const QPointer<NodeGraph> graph(this);
    const NodeGuiWPtr holderWeak = holder;
    context.created = [graph, holderWeak, isOutput, inputNb](const NodePtr& created) {
        if (!graph) {
            return;
        }
        graph->_imp->_connectorCycle.forget();
        NodeGuiPtr fixed = holderWeak.lock();
        NodeGuiPtr createdGui = created ? std::dynamic_pointer_cast<NodeGui>(created->getNodeGui()) : NodeGuiPtr();
        if (!fixed || !createdGui || (createdGui == fixed)) {
            return;
        }
        Edge* input = isOutput ? NULL : fixed->getInputArrow(inputNb);
        if (!isOutput && !input) {
            return;
        }
        NodeGuiPtr source = isOutput ? fixed : input->getSource();
        const QString createdLabel = QString::fromUtf8(created->getLabel().c_str());
        QString reason;
        std::vector<ConnectorHit> candidates;
        ClassicWireCommand* wire = NULL;
        NodeGuiPtr lifted;
        if (source) {
            const QString sourceLabel = QString::fromUtf8(source->getNode()->getLabel().c_str());
            candidates = classicInputsTaking(createdGui, source);
            if (candidates.empty()) {
                if (created->getNInputs() == 0) {
                    reason = tr("%1 has no input").arg(createdLabel);
                } else {
                    const int preferred = std::max(0, created->getPreferredInputForConnection(source->getNode()->getOutputDataKindIfKnown()));
                    (void)canConnectClassic(createdGui, preferred, source, &reason);
                }
                graph->getGui()->getApp()->showStatusMessage(tr("Cannot connect %1 to %2: %3.").arg(sourceLabel).arg(createdLabel).arg(reason));

                return;
            }
            if (!isOutput) {
                if (!canConnectClassic(fixed, inputNb, createdGui, &reason)) {
                    graph->getGui()->getApp()->showStatusMessage(tr("Cannot connect %1 to %2: %3.")
                                                                     .arg(createdLabel)
                                                                     .arg(QString::fromUtf8(fixed->getNode()->getLabel().c_str()))
                                                                     .arg(reason));

                    return;
                }
                graph->pushUndoCommand(new ConnectCommand(graph.data(), fixed, inputNb, source, createdGui),
                                       NodesGuiList { fixed, source, createdGui });
                lifted = fixed;
            }
            wire = new ClassicWireCommand(graph.data(), source, createdGui, candidates.front().inputNb);
            graph->pushUndoCommand(wire, NodesGuiList { createdGui, source });
            // A wire that failed is deleted by the history instead of joining the step.
            if (created->getInput(candidates.front().inputNb) != source->getNode()) {
                return;
            }
        } else {
            if (!canConnectClassic(fixed, inputNb, createdGui, &reason)) {
                graph->getGui()->getApp()->showStatusMessage(tr("Cannot connect %1 to %2: %3.")
                                                                 .arg(createdLabel)
                                                                 .arg(QString::fromUtf8(fixed->getNode()->getLabel().c_str()))
                                                                 .arg(reason));

                return;
            }
            graph->pushUndoCommand(new ClassicWireCommand(graph.data(), createdGui, fixed, inputNb), NodesGuiList { createdGui, fixed });
            if (fixed->getNode()->getInput(inputNb) != created) {
                return;
            }
            ConnectorHit output;
            output.kind = eConnectorKindOutput;
            candidates.push_back(output);
        }
        fixed->refreshEdges();
        createdGui->refreshEdges();
        graph->_imp->_connectorCycle.prepare(createdGui, candidates, 0, std::unique_ptr<ConnectorCycle::Rewire>(new ClassicWireRewire(graph.data(), wire)),
                                             lifted, lifted ? inputNb : -1);
    };
    context.stepClosed = [graph](const NodePtr& node) {
        if (graph) {
            graph->_imp->_connectorCycle.begin(std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()));
        }
    };

    holder->refreshEdges();
    scene()->update();

    return TabMenuBridge::launch(this, context);
} // NodeGraph::launchClassicShiftDropMenu

void
NodeGraph::setHoverEdge(Edge* edge)
{
    NodeGuiPtr previousNode = _imp->_hoverEdgeNode.lock();
    Edge* previous = previousNode ? previousNode->getInputArrow(_imp->_hoverEdgeInput) : 0;

    if (previous == edge) {
        return;
    }
    if (previous) {
        previous->setHoverHighlight(false);
    }
    _imp->_hoverEdgeNode.reset();
    _imp->_hoverEdgeInput = -1;
    if (!edge) {
        return;
    }
    NodeGuiPtr owner = edge->isOutputEdge() ? edge->getSource() : edge->getDest();
    const int input = edge->isOutputEdge() ? -1 : edge->getInputNumber();
    // The graph's own hint and preview edges belong to no node, so they could not be cleared later.
    if (!owner || (owner->getInputArrow(input) != edge)) {
        return;
    }
    _imp->_hoverEdgeNode = owner;
    _imp->_hoverEdgeInput = input;
    edge->setHoverHighlight(true);
}

bool
NodeGraph::hasPickedUpArrow() const
{
    if (_imp->_portPipe && _imp->_portPipe->held) {
        return true;
    }

    return _imp->_pickedUpArrowIsOutput || (_imp->_pickedUpArrowInput >= 0);
}

// An output stub is only drawn while its node feeds nothing, so once the node gains an output the
// stub is no longer held.
Edge*
NodeGraph::getPickedUpArrow() const
{
    if (!hasPickedUpArrow()) {
        return 0;
    }
    NodeGuiPtr node = _imp->_pickedUpArrowNode.lock();
    if (!node || !node->getNode() || !node->getNode()->isActivated()) {
        return 0;
    }
    if (_imp->_pickedUpArrowIsOutput) {
        Edge* stub = node->getOutputArrow();

        return (stub && stub->isVisible()) ? stub : 0;
    }

    return node->getInputArrow(_imp->_pickedUpArrowInput);
}

void
NodeGraph::pickUpArrow(Edge* arrow,
                       PickUpEndEnum end)
{
    assert(arrow);
    arrow->initLine();
    const bool isOutput = arrow->isOutputEdge();
    _imp->_pickedUpArrowNode = isOutput ? arrow->getSource() : arrow->getDest();
    _imp->_pickedUpArrowInput = isOutput ? -1 : arrow->getInputNumber();
    _imp->_pickedUpArrowIsOutput = isOutput;
    _imp->_pickedUpArrowEnd = carriedPickUpEnd(end, isOutput, arrow->hasSource());
    showCarriedEdge(arrow);
    dragPickedUpArrowToCursor();
}

void
NodeGraph::forgetPickedUpArrow()
{
    // Escape also comes here in the middle of a pipe drag, which must keep its edge drawn.
    const bool held = hasPickedUpArrow();
    _imp->_pickedUpArrowNode.reset();
    _imp->_pickedUpArrowInput = -1;
    _imp->_pickedUpArrowIsOutput = false;
    _imp->_pickedUpArrowEnd = ePickUpEndSource;
    if (held) {
        hideCarriedEdge();
    }
}

void
NodeGraph::showCarriedEdge(Edge* arrow)
{
    const bool isOutput = arrow->isOutputEdge();
    NodeGuiPtr holder = isOutput ? arrow->getSource() : arrow->getDest();
    if (_imp->_carriedEdgeNode.lock() != holder) {
        hideCarriedEdge();
    }
    if (!holder || holder->getConnectorLayout()->drawsDanglingEdges()) {
        return;
    }
    _imp->_carriedEdgeNode = holder;
    holder->setCarriedConnector(isOutput ? -1 : arrow->getInputNumber());
}

void
NodeGraph::hideCarriedEdge()
{
    NodeGuiPtr holder = _imp->_carriedEdgeNode.lock();
    _imp->_carriedEdgeNode.reset();
    if (holder) {
        holder->setCarriedConnector(std::nullopt);
    }
}

// _lastMousePos rather than QCursor::pos(): every mouse and wheel handler keeps it current, and it
// also follows synthesized events, which never move the system cursor.
void
NodeGraph::dragPickedUpArrowToCursor()
{
    if (_imp->_portPipe) {
        updatePortPipePreview();

        return;
    }
    Edge* arrow = getPickedUpArrow();
    if (!arrow) {
        return;
    }
    dragArrowEnd(arrow, _imp->_pickedUpArrowEnd == ePickUpEndDestination, _imp->_lastMousePos);
    update();
}

void
NodeGraph::dragArrowEnd(Edge* arrow,
                        bool movesDest,
                        const QPoint& viewportPos)
{
    const QPointF freeEnd = arrow->mapFromScene(mapToScene(viewportPos));
    NodeGuiPtr target;
    ConnectorHit hit;
    ConnectorAnchor targetAnchor;
    const ConnectorAnchor* towards = NULL;
    // connectorTakingDrop() expects an input's edge carried by its source end and an output's stub
    // by its destination end; a picked-up pipe carried by its other end has no target.
    if ((movesDest == arrow->isOutputEdge()) && connectorTakingDrop(arrow, viewportPos, &target, &hit)) {
        const ConnectorLayout* layout = target->getConnectorLayout();
        targetAnchor = (hit.kind == eConnectorKindInput) ? layout->inputAnchor(hit.inputNb, arrow) : layout->outputAnchor(hit.outputName, arrow);
        towards = &targetAnchor;
    }
    if (movesDest) {
        arrow->dragDest(freeEnd, towards);
    } else {
        arrow->dragSource(freeEnd, towards);
    }
}

// The arrow's connection is never changed while it is held, whichever end is carried, only its
// drawn line, so restoring the line restores the original connection and nothing reaches the undo
// stack.
void
NodeGraph::dropPickedUpArrow()
{
    cancelPortPipe();
    Edge* arrow = getPickedUpArrow();
    forgetPickedUpArrow();
    if (arrow) {
        arrow->initLine();
        update();
    }
}

bool
NodeGraph::handlePickUpPress(QMouseEvent* e)
{
    if (_imp->_portPipe) {
        return handlePortPipePress(e);
    }
    Edge* arrow = getPickedUpArrow();
    if (!arrow) {
        dropPickedUpArrow();

        return false;
    }

    PickUpButtonEnum button = ePickUpButtonOther;
    if (buttonDownIsLeft(e)) {
        button = ePickUpButtonLeft;
    } else if (buttonDownIsRight(e)) {
        button = ePickUpButtonRight;
    } else if (buttonDownIsMiddle(e)) {
        button = ePickUpButtonMiddle;
    }

    const bool carriesOutputStub = arrow->isOutputEdge();
    NodeGuiPtr nodeHoldingEdge = carriesOutputStub ? arrow->getSource() : arrow->getDest();
    NodeGuiPtr arrowSource = arrow->getSource();
    const bool carriesDestination = (_imp->_pickedUpArrowEnd == ePickUpEndDestination) && arrowSource;
    NodeGui* nearbyNode = 0;
    Edge* nearbyEdge = 0;
    PickUpClickTargetEnum target = ePickUpClickTargetOther;
    NearbyItemEnum nearbyCode = eNearbyItemNone;
    QPointF navigatorScenePos;
    if (isNearbyNavigator(e->pos(), navigatorScenePos)) {
        target = ePickUpClickTargetNavigator;
    } else {
        NodeGuiPtr connectorNode;
        ConnectorHit connector;
        // The connector's reach extends past its node's body, where the search below finds none.
        if ((button == ePickUpButtonLeft) && (carriesOutputStub || !carriesDestination) && connectorTakingDrop(arrow, e->pos(), &connectorNode, &connector)) {
            forgetPickedUpArrow();
            connectArrowToConnector(arrow, connectorNode, connector);
            connectorNode->refreshEdges();
            if (nodeHoldingEdge) {
                nodeHoldingEdge->refreshEdges();
            }
            arrow->initLine();
            scene()->update();
            update();

            return true;
        }
        nearbyCode = hasItemNearbyMouse(e->pos(), &nearbyNode, &nearbyEdge);
        if ((nearbyCode == eNearbyItemNode) && nearbyNode) {
            // With the arrowhead carried, the pipe hangs from its source: clicking either node it
            // already joins leaves the connection as it was.
            const bool isHoldingNode = (nearbyNode == nodeHoldingEdge.get()) || (carriesDestination && (nearbyNode == arrowSource.get()));
            target = isHoldingNode ? ePickUpClickTargetHoldingNode : ePickUpClickTargetNode;
        }
    }
    // The held pipe's free end follows the cursor, so it is always found near the click.
    const bool onEmptySpace = (target == ePickUpClickTargetOther) && ((nearbyCode == eNearbyItemNone) || (((nearbyCode == eNearbyItemNodeEdge) || (nearbyCode == eNearbyItemEdgeBendPoint)) && (nearbyEdge == arrow)));

    PickUpPressActionEnum action = decidePickUpPress(button, target, carriesOutputStub, onEmptySpace && modCASIsShift(e));
    if (action == ePickUpPressCreate) {
        forgetPickedUpArrow();
        if (launchClassicShiftDropMenu(arrow, mapToScene(e->pos()))) {
            update();

            return true;
        }
        action = decidePickUpPress(button, target, carriesOutputStub);
    }

    switch (action) {
    case ePickUpPressCreate:
        return true;
    case ePickUpPressPassThrough:
        return false;
    case ePickUpPressIgnore:
        return true;
    case ePickUpPressCancel:
        dropPickedUpArrow();

        return true;
    case ePickUpPressDisconnect: {
        forgetPickedUpArrow();
        if (!carriesOutputStub && arrow->getSource()) {
            pushUndoCommand(new ConnectCommand(this, arrow, arrow->getSource(), NodeGuiPtr()),
                            NodesGuiList { arrow->getDest(), arrow->getSource() });
        }
        if (nodeHoldingEdge) {
            nodeHoldingEdge->refreshEdges();
        }
        arrow->initLine();
        scene()->update();
        update();

        return true;
    }
    case ePickUpPressConnect: {
        NodeGuiPtr targetNode = nearbyNode->shared_from_this();
        // Let go of the arrow before connecting: a rejected connection opens a dialog, and the
        // focus loss that causes must not find the arrow still held.
        forgetPickedUpArrow();
        if (carriesOutputStub) {
            connectOutputArrowToNode(arrow, targetNode);
            targetNode->refreshEdges();
        } else if (carriesDestination) {
            moveInputArrowDestinationToNode(arrow, targetNode);
            targetNode->refreshEdges();
        } else {
            connectInputArrowToNode(arrow, targetNode);
        }
        if (nodeHoldingEdge) {
            nodeHoldingEdge->refreshEdges();
        }
        arrow->initLine();
        scene()->update();
        update();

        return true;
    }
    }

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

// The ports of the node of gui: a network node's, or a nested Group's.
NetworkPorts*
networkOf(const NodeGuiPtr& gui)
{
    NodePtr node = gui ? gui->getNode() : NodePtr();

    return node ? networkPortsOf(node) : NULL;
}

// The network node of gui, for what only a network node's layout has; null for a Group.
NetworkNode*
networkNodeOf(const NodeGuiPtr& gui)
{
    NodePtr node = gui ? gui->getNode() : NodePtr();

    return node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : NULL;
}

PortListLayout*
portLayoutOf(const NodeGuiPtr& gui)
{
    return gui ? dynamic_cast<PortListLayout*>(gui->getConnectorLayout()) : NULL;
}

// Whether input inputNb of dst reads a whole node (PortDescriptor::wholeNode).
bool
readsWholeNode(const NodeGuiPtr& dst,
               int inputNb)
{
    NetworkPorts* network = networkOf(dst);
    const std::optional<PortDescriptor> port = network ? network->getInputPortDescriptor(inputNb) : std::optional<PortDescriptor>();

    return port && port->wholeNode;
}

std::string
outputNamedForInput(const NodeGuiPtr& dst,
                    int inputNb)
{
    NetworkPorts* network = networkOf(dst);
    NodePtr node = dst ? dst->getNode() : NodePtr();

    if (!network || (inputNb < 0) || (inputNb >= node->getNInputs())) {
        return std::string();
    }

    return network->getOutputForInput(node->getInputLabel(inputNb));
}

// The output a connected input reads: the one it names, or the source's first when the source
// lacks it, as the engine resolves it.
std::string
outputReadByInput(const NodeGuiPtr& dst,
                  int inputNb,
                  const NodeGuiPtr& src)
{
    NetworkPorts* source = networkOf(src);
    const std::string named = outputNamedForInput(dst, inputNb);

    if (readsWholeNode(dst, inputNb)) {
        return std::string();
    }
    if (!source || source->findOutput(named) || source->getOutputPorts().empty()) {
        return named;
    }

    return source->getOutputPorts().front().name;
}

// The attributes a new node of layout has as its inputs, in input order, as NetworkNode makes them.
std::vector<const NetworkAttribute*>
initialPortsOf(const NetworkNodeLayout& layout)
{
    std::vector<const NetworkAttribute*> ports;
    std::set<std::string> seen;
    const auto find = [&layout](const std::string& name) -> const NetworkAttribute* {
        for (const NetworkAttribute& attribute : layout.attributes) {
            if (attribute.name == name) {
                return &attribute;
            }
        }

        return NULL;
    };

    for (const std::string& name : layout.defaultPorts) {
        const NetworkAttribute* attribute = find(name);
        if (attribute && NetworkNode::canShowPort(*attribute) && seen.insert(name).second) {
            ports.push_back(attribute);
        }
    }
    for (const NetworkAttribute& attribute : layout.attributes) {
        if (attribute.portOnly && seen.insert(attribute.name).second) {
            ports.push_back(&attribute);
        }
    }

    return ports;
}

// Whether a new node of layout has a port the fixed end of a pipe can connect to: an input for the
// output fixedOutput of fixed, when fromOutput, else an output for the input fixedInput of fixed.
bool
layoutTakesPipe(const NetworkNodeLayout& layout,
                const NetworkNode& fixed,
                bool fromOutput,
                const std::string& fixedOutput,
                int fixedInput)
{
    const std::vector<std::string>& fixedTargets = fixed.layout().targets;

    if (!portTargetsShared(layout.targets, fixedTargets)) {
        return false;
    }
    if (fromOutput) {
        const OutputPortDescriptor* output = fixed.findOutput(fixedOutput);
        if (!output) {
            return false;
        }
        // An untyped node takes what any of its variants takes on a port of the same name.
        for (const NetworkAttribute* attribute : initialPortsOf(layout)) {
            if (!NetworkNode::layoutsTakingOutput(layout, attribute->name, fixedTargets, *output).empty()) {
                return true;
            }
        }

        return false;
    }
    const std::optional<PortDescriptor> input = fixed.getInputPortDescriptor(fixedInput);
    if (!input) {
        return false;
    }
    const NetworkAttribute* fixedAttribute = fixed.findAttribute(input->attribute);
    const std::vector<std::string>& inputTargets = (fixedAttribute && !fixedAttribute->targets.empty()) ? fixedAttribute->targets : fixedTargets;
    for (const OutputPortDescriptor& output : layout.possibleOutputs.empty() ? layout.outputs : layout.possibleOutputs) {
        if (canConnectPorts(layout.targets, output, inputTargets, *input)) {
            return true;
        }
    }

    return false;
}

// The connectors of node that can take the fixed end of a pipe, as for layoutTakesPipe().
std::vector<ConnectorHit>
connectorsTakingPipe(const NodeGuiPtr& node,
                     const NodeGuiPtr& fixed,
                     bool fromOutput,
                     const std::string& fixedOutput,
                     int fixedInput)
{
    std::vector<ConnectorHit> found;
    NetworkPorts* network = networkOf(node);
    NetworkPorts* fixedNetwork = networkOf(fixed);

    if (!network || !fixedNetwork) {
        return found;
    }
    if (fromOutput) {
        const int inputCount = node->getNode()->getNInputs();
        for (int i = 0; i < inputCount; ++i) {
            if (network->canConnectPort(i, fixed->getNode(), fixedOutput)) {
                ConnectorHit hit;
                hit.kind = eConnectorKindInput;
                hit.inputNb = i;
                found.push_back(hit);
            }
        }
        // Cycling walks the ports top to bottom as drawn.
        if (const PortNodeGui* ports = dynamic_cast<const PortNodeGui*>(node.get())) {
            std::stable_sort(found.begin(), found.end(), [ports](const ConnectorHit& a, const ConnectorHit& b) {
                return ports->getInputRow(a.inputNb) < ports->getInputRow(b.inputNb);
            });
        }
    } else if (readsWholeNode(fixed, fixedInput)) {
        if (fixedNetwork->canConnectPort(fixedInput, node->getNode(), std::string())) {
            ConnectorHit hit;
            hit.kind = eConnectorKindOutput;
            found.push_back(hit);
        }
    } else {
        for (const OutputPortDescriptor& output : network->getOutputPorts()) {
            if (fixedNetwork->canConnectPort(fixedInput, node->getNode(), output.name)) {
                ConnectorHit hit;
                hit.kind = eConnectorKindOutput;
                hit.outputName = output.name;
                found.push_back(hit);
            }
        }
    }

    return found;
}

// Whether the connection hit names, between node and the fixed end of a pipe, is made.
bool
isWired(const NodeGuiPtr& node,
        const NodeGuiPtr& fixed,
        bool fromOutput,
        int fixedInput,
        const ConnectorHit& hit)
{
    if (fromOutput) {
        return node->getNode()->getRealInput(hit.inputNb) == fixed->getNode();
    }

    return (fixed->getNode()->getRealInput(fixedInput) == node->getNode()) && (outputReadByInput(fixed, fixedInput, node) == hit.outputName);
}

QPointF
inputPortScenePos(const NodeGuiPtr& gui,
                  int inputNb)
{
    PortListLayout* layout = portLayoutOf(gui);

    return layout ? gui->mapToScene(layout->inputPortPosition(inputNb)) : QPointF();
}

QPointF
outputPortScenePos(const NodeGuiPtr& gui,
                   const std::string& outputName)
{
    PortListLayout* layout = portLayoutOf(gui);

    return layout ? gui->mapToScene(layout->outputPortPosition(std::max(0, layout->outputIndexOf(outputName)))) : QPointF();
}

// Where the pipe of input inputNb of dst leaves src, which feeds it through outputName.
QPointF
pipeSourceScenePos(const NodeGuiPtr& dst,
                   int inputNb,
                   const NodeGuiPtr& src,
                   const std::string& outputName)
{
    PortListLayout* layout = portLayoutOf(src);

    if (layout && readsWholeNode(dst, inputNb)) {
        return src->mapToScene(layout->bodyPosition());
    }

    return outputPortScenePos(src, outputName);
}

// Moves a port-graph connection among the ports of the node at its far end.
class PortWireRewire
    : public ConnectorCycle::Rewire {
public:
    PortWireRewire(NodeGraph* graph,
                   PortWireCommand* wire)
        : _graph(graph)
        , _wire(wire)
    {
    }

    virtual bool connectTo(const ConnectorHit& candidate) OVERRIDE FINAL
    {
        return _wire->setPort(candidate);
    }

    virtual void disconnectLifted(const NodeGuiPtr& lifted,
                                  int inputNb) OVERRIDE FINAL
    {
        _graph->pushUndoCommand(new PortConnectCommand(_graph, lifted, inputNb, NodeGuiPtr(), outputNamedForInput(lifted, inputNb)),
                                NodesGuiList { lifted });
    }

private:
    NodeGraph* const _graph;
    PortWireCommand* const _wire;
};

// Moves the connection a pick from the body-drop list made among the inputs of the picked node.
class PortPromoteRewire
    : public ConnectorCycle::Rewire {
public:
    explicit PortPromoteRewire(PortPromoteConnectCommand* promote)
        : _promote(promote)
    {
    }

    virtual bool connectTo(const ConnectorHit& candidate) OVERRIDE FINAL
    {
        return (candidate.kind == eConnectorKindInput) && _promote->setInput(candidate.inputNb);
    }

    // Only a cycle on a created node has a lifted input to disconnect.
    virtual void disconnectLifted(const NodeGuiPtr& /*lifted*/,
                                  int /*inputNb*/) OVERRIDE FINAL
    {
    }

private:
    PortPromoteConnectCommand* const _promote;
};

// The inputs a connection from output of src to input inputNb of dst cycles through, top to
// bottom: inputNb, connected or not, then the other inputs of dst that take the output and are
// free, the lifted input among them. Occupied inputs are left out so that no other connection
// moves.
std::vector<ConnectorHit>
portInputCandidates(const NodeGuiPtr& dst,
                    const NodeGuiPtr& src,
                    const std::string& output,
                    int inputNb,
                    const NodeGuiPtr& lifted,
                    int liftedInput)
{
    std::vector<ConnectorHit> hits;

    for (const ConnectorHit& hit : connectorsTakingPipe(dst, src, true, output, -1)) {
        const bool freed = (lifted == dst) && (hit.inputNb == liftedInput);
        if ((hit.inputNb == inputNb) || freed || !dst->getNode()->getRealInput(hit.inputNb)) {
            hits.push_back(hit);
        }
    }

    return hits;
}

// The index of the connector hit names in hits, which gets it first when it is missing.
std::size_t
indexOfConnector(std::vector<ConnectorHit>* hits,
                 const ConnectorHit& hit)
{
    for (std::size_t i = 0; i < hits->size(); ++i) {
        const ConnectorHit& candidate = (*hits)[i];
        if ((candidate.kind == hit.kind) && (candidate.inputNb == hit.inputNb) && (candidate.outputName == hit.outputName)) {
            return i;
        }
    }
    hits->insert(hits->begin(), hit);

    return 0;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
NodeGraph::isPortGraph() const
{
    return dynamic_cast<NetworkBuilder*>(getGroup().get()) != NULL;
}

bool
NodeGraph::handlePortNodeClick(QMouseEvent* e)
{
    if (!buttonDownIsLeft(e) || !modCASIsNone(e) || !isPortGraph()) {
        return false;
    }
    const QPointF scenePos = mapToScene(e->pos());
    PortNodeGui* ports = portNodeAt(scenePos);

    return ports && ports->handleClick(scenePos);
}

PortNodeGui*
NodeGraph::portNodeAt(const QPointF& scenePos,
                      double margin) const
{
    PortNodeGui* found = NULL;

    for (const NodeGuiPtr& gui : getAllActiveNodes()) {
        PortNodeGui* ports = dynamic_cast<PortNodeGui*>(gui.get());
        if (!ports || !ports->isVisible()) {
            continue;
        }
        const QRectF body = ports->mapToScene(ports->bodyRect()).boundingRect().adjusted(-margin, -margin, margin, margin);
        if (body.contains(scenePos) && (!found || (ports->zValue() >= found->zValue()))) {
            found = ports;
        }
    }

    return found;
}

void
NodeGraph::updatePortReveal()
{
    const NodeGraphPrivate::PortPipe* pipe = _imp->_portPipe ? &*_imp->_portPipe : NULL;
    NodeGuiPtr anchor = pipe ? pipe->anchorNode.lock() : NodeGuiPtr();
    NetworkPorts* anchorNetwork = networkOf(anchor);
    if (!anchorNetwork) {
        endPortReveal();

        return;
    }
    // The margin lets the pipe reach a revealed port that ends up past the folded node's edge.
    PortNodeGui* target = portNodeAt(mapToScene(_imp->_lastMousePos), PortListLayout::rowHeight());
    if (target == anchor.get()) {
        target = NULL;
    }
    NodeGuiPtr previous = _imp->_revealedPortNode.lock();
    if (previous && (previous.get() != target)) {
        endPortReveal();
        // Folding the node back rebuilds its port items, which drops their highlights.
        setPortPipeHighlights(true);
    }
    if (!target || (!target->hidesPorts() && !target->isRevealing())) {
        return;
    }
    NodeGuiPtr targetPtr = target->shared_from_this();
    NetworkPorts* network = networkOf(targetPtr);
    if (!network) {
        return;
    }
    std::set<int> inputs;
    bool outputs = false;
    if (pipe->anchorIsOutput) {
        const int inputCount = targetPtr->getNode()->getNInputs();
        for (int i = 0; i < inputCount; ++i) {
            if (network->canConnectPort(i, anchor->getNode(), pipe->anchorOutput)) {
                inputs.insert(i);
            }
        }
    } else {
        for (const OutputPortDescriptor& output : network->getOutputPorts()) {
            if (anchorNetwork->canConnectPort(pipe->anchorInput, targetPtr->getNode(), output.name)) {
                outputs = true;
                break;
            }
        }
    }
    if (inputs.empty() && !outputs) {
        return;
    }
    const bool changed = !target->isRevealing() || (previous.get() != target);
    target->revealPorts(inputs, outputs);
    _imp->_revealedPortNode = targetPtr;
    if (changed) {
        // Revealing rebuilds the node's port items, which drops their highlights.
        setPortPipeHighlights(true);
    }
} // NodeGraph::updatePortReveal

void
NodeGraph::endPortReveal()
{
    NodeGuiPtr revealed = _imp->_revealedPortNode.lock();
    _imp->_revealedPortNode.reset();
    PortNodeGui* ports = dynamic_cast<PortNodeGui*>(revealed.get());
    if (ports && ports->isRevealing()) {
        ports->endReveal();
    }
}

bool
NodeGraph::beginPortPipe(QMouseEvent* e)
{
    NodeGraphPrivate::PortPipe pipe;
    NodeGuiPtr node;
    int inputNb = -1;
    std::string outputName;

    if (portPressedAt(e->pos(), &node, &inputNb, &outputName)) {
        if ((inputNb >= 0) && refuseLockedInput(node, inputNb)) {
            return false;
        }
        Edge* edge = (inputNb >= 0) ? node->getInputArrow(inputNb) : NULL;
        NodeGuiPtr source = edge ? edge->getSource() : NodeGuiPtr();
        if (inputNb < 0) {
            pipe.anchorNode = node;
            pipe.anchorIsOutput = true;
            pipe.anchorOutput = outputName;
        } else if (source && portLayoutOf(source)) {
            pipe.anchorNode = source;
            pipe.anchorIsOutput = true;
            pipe.anchorOutput = outputReadByInput(node, inputNb, source);
            pipe.liftedNode = node;
            pipe.liftedInput = inputNb;
        } else if (source) {
            return false;
        } else {
            pipe.anchorNode = node;
            pipe.anchorInput = inputNb;
        }
    } else {
        NodeGui* nearbyNode = NULL;
        Edge* nearbyEdge = NULL;
        if ((hasItemNearbyMouse(e->pos(), &nearbyNode, &nearbyEdge) != eNearbyItemNodeEdge) || !nearbyEdge || nearbyEdge->isOutputEdge()) {
            return false;
        }
        NodeGuiPtr dst = nearbyEdge->getDest();
        NodeGuiPtr src = nearbyEdge->getSource();
        if (!src || !portLayoutOf(dst) || !portLayoutOf(src)) {
            return false;
        }
        const int dstInput = nearbyEdge->getInputNumber();
        // The press goes on to the edge handling, which tells the user why.
        if (isLockedInput(dst, dstInput)) {
            return false;
        }
        const std::string output = outputReadByInput(dst, dstInput, src);
        const PickUpEndEnum end = pickedUpEnd(mapToScene(e->pos()), inputPortScenePos(dst, dstInput), pipeSourceScenePos(dst, dstInput, src, output));
        if (end == ePickUpEndDestination) {
            pipe.anchorNode = src;
            pipe.anchorIsOutput = true;
            pipe.anchorOutput = output;
        } else {
            pipe.anchorNode = dst;
            pipe.anchorInput = dstInput;
        }
        pipe.liftedNode = dst;
        pipe.liftedInput = dstInput;
    }

    _imp->_portPipe = pipe;
    NodeGuiPtr lifted = pipe.liftedNode.lock();
    Edge* liftedEdge = lifted ? lifted->getInputArrow(pipe.liftedInput) : NULL;
    if (liftedEdge) {
        liftedEdge->setVisible(false);
    }
    setPortPipeHighlights(true);
    updatePortPipePreview();

    return true;
} // NodeGraph::beginPortPipe

void
NodeGraph::releasePortPipe(QMouseEvent* e,
                           bool dragged)
{
    if (!_imp->_portPipe) {
        return;
    }
    if (dragged) {
        dropPortPipe(e->pos(), modCASIsShift(e));
    } else {
        _imp->_portPipe->held = true;
    }
}

bool
NodeGraph::handlePortPipePress(QMouseEvent* e)
{
    if (!_imp->_portPipe || !_imp->_portPipe->held) {
        return false;
    }
    if (buttonDownIsLeft(e)) {
        dropPortPipe(e->pos(), modCASIsShift(e));
    } else {
        cancelPortPipe();
    }

    return true;
}

void
NodeGraph::dropPortPipe(const QPoint& viewportPos,
                        bool shiftDrop)
{
    if (!_imp->_portPipe) {
        return;
    }
    if (shiftDrop) {
        NodeGuiPtr port;
        int portInput = -1;
        std::string portOutput;
        NodeGui* nearbyNode = NULL;
        Edge* nearbyEdge = NULL;
        if (!portNearbyMouse(viewportPos, &port, &portInput, &portOutput) && (hasItemNearbyMouse(viewportPos, &nearbyNode, &nearbyEdge) != eNearbyItemNode) && launchShiftDropMenu()) {
            return;
        }
    }
    const NodeGraphPrivate::PortPipe pipe = *_imp->_portPipe;
    // The target is found before cancelling, which folds a revealed node back.
    NodeGuiPtr target;
    int targetInput = -1;
    std::string targetOutput;
    bool onPort = portNearbyMouse(viewportPos, &target, &targetInput, &targetOutput);
    PortNodeGui* bodyNode = (!onPort && pipe.anchorIsOutput) ? portNodeAt(mapToScene(viewportPos)) : NULL;
    NodeGuiPtr body = bodyNode ? bodyNode->shared_from_this() : NodeGuiPtr();
    // A revealed node lists only the ports that take the pipe, so a drop anywhere on one's row
    // connects it.
    const int revealedInput = bodyNode ? bodyNode->revealedInputAt(mapToScene(viewportPos)) : -1;
    if (revealedInput >= 0) {
        onPort = true;
        target = body;
        targetInput = revealedInput;
        body.reset();
    }
    // An input reading a whole node takes the node dropped on, wherever on it the drop lands.
    const bool anchorWholeNode = !pipe.anchorIsOutput && readsWholeNode(pipe.anchorNode.lock(), pipe.anchorInput);
    if (anchorWholeNode && !onPort) {
        NodeGui* nearbyNode = NULL;
        Edge* nearbyEdge = NULL;
        if ((hasItemNearbyMouse(viewportPos, &nearbyNode, &nearbyEdge) == eNearbyItemNode) && nearbyNode) {
            onPort = true;
            target = nearbyNode->shared_from_this();
            targetInput = -1;
            targetOutput.clear();
        }
    }
    cancelPortPipe();

    NodeGuiPtr anchor = pipe.anchorNode.lock();
    NodeGuiPtr lifted = pipe.liftedNode.lock();
    if (!anchor) {
        return;
    }
    if (body && (body != anchor)) {
        openPortAttributeList(body, anchor, pipe.anchorOutput, lifted, pipe.liftedInput, viewportPos);

        return;
    }
    if (!onPort) {
        if (lifted && lifted->getNode()->getRealInput(pipe.liftedInput)) {
            pushUndoCommand(new PortConnectCommand(this, lifted, pipe.liftedInput, NodeGuiPtr(), outputNamedForInput(lifted, pipe.liftedInput)),
                            NodesGuiList { lifted });
        }

        return;
    }

    // An output is dropped on an input, an input on an output; the wrong side is no target.
    NodeGuiPtr dst, src;
    int inputNb = -1;
    std::string output;
    if (pipe.anchorIsOutput) {
        if (targetInput < 0) {
            return;
        }
        dst = target;
        inputNb = targetInput;
        src = anchor;
        output = pipe.anchorOutput;
    } else {
        if ((targetInput >= 0) && !anchorWholeNode) {
            return;
        }
        dst = anchor;
        inputNb = pipe.anchorInput;
        src = target;
        output = anchorWholeNode ? std::string() : targetOutput;
    }
    if (refuseLockedInput(dst, inputNb)) {
        return;
    }
    NetworkPorts* network = networkOf(dst);
    if (!network) {
        return;
    }
    NodePtr current = dst->getNode()->getRealInput(inputNb);
    const bool liftedElsewhere = lifted && ((lifted != dst) || (pipe.liftedInput != inputNb));
    if (!liftedElsewhere && (current == src->getNode()) && (outputReadByInput(dst, inputNb, src) == output)) {
        return;
    }
    std::string reason;
    if (!network->canConnectPort(inputNb, src->getNode(), output, &reason)) {
        getGui()->getApp()->showStatusMessage(tr("Cannot connect %1 to %2: %3.")
                                                  .arg(QString::fromUtf8(src->getNode()->getLabel().c_str()))
                                                  .arg(QString::fromUtf8(dst->getNode()->getLabel().c_str()))
                                                  .arg(QString::fromUtf8(reason.c_str())));

        return;
    }

    // The candidates are judged before connecting, while the lifted input still has its source.
    NodeGuiPtr fixed, other;
    ConnectorHit fixedEnd, port;
    std::vector<ConnectorHit> candidates;
    if (pipe.anchorIsOutput) {
        fixed = src;
        other = dst;
        fixedEnd.kind = eConnectorKindOutput;
        fixedEnd.outputName = output;
        port.kind = eConnectorKindInput;
        port.inputNb = inputNb;
        candidates = portInputCandidates(dst, src, output, inputNb, lifted, pipe.liftedInput);
    } else {
        fixed = dst;
        other = src;
        fixedEnd.kind = eConnectorKindInput;
        fixedEnd.inputNb = inputNb;
        port.kind = eConnectorKindOutput;
        port.outputName = output;
        candidates = connectorsTakingPipe(src, dst, false, std::string(), inputNb);
    }
    const std::size_t start = indexOfConnector(&candidates, port);

    _imp->_connectorCycle.forget();
    NodesGuiList touched { dst, src };
    PortWireCommand* wire = NULL;
    if (liftedElsewhere && lifted->getNode()->getRealInput(pipe.liftedInput)) {
        QUndoCommand* move = new QUndoCommand(tr("Move connection"));
        new PortConnectCommand(this, lifted, pipe.liftedInput, NodeGuiPtr(), outputNamedForInput(lifted, pipe.liftedInput), move);
        wire = new PortWireCommand(this, fixed, fixedEnd, other, port, move);
        touched.push_back(lifted);
        pushUndoCommand(move, touched);
    } else {
        wire = new PortWireCommand(this, fixed, fixedEnd, other, port);
        pushUndoCommand(wire, touched);
    }
    // A refused wire is deleted by the history, so the connection is checked instead of the command.
    if ((candidates.size() >= 2) && isWired(other, fixed, pipe.anchorIsOutput, fixedEnd.inputNb, port)) {
        _imp->_connectorCycle.prepare(other, candidates, start, std::unique_ptr<ConnectorCycle::Rewire>(new PortWireRewire(this, wire)));
        _imp->_connectorCycle.begin(other);
    }
} // NodeGraph::dropPortPipe

void
NodeGraph::openPortAttributeList(const NodeGuiPtr& target,
                                 const NodeGuiPtr& source,
                                 const std::string& output,
                                 const NodeGuiPtr& lifted,
                                 int liftedInput,
                                 const QPoint& viewportPos)
{
    const std::vector<PortAttributeEntry> entries = PortAttributeList::compatibleAttributes(target->getNode(), source->getNode(), output);
    if (entries.empty()) {
        getGui()->getApp()->showStatusMessage(tr("No hidden attribute of %1 can take this pipe: drop it on a port.")
                                                  .arg(QString::fromUtf8(target->getNode()->getLabel().c_str())));

        return;
    }
    const NetworkPorts* sourceNetwork = networkOf(source);
    const OutputPortDescriptor* out = sourceNetwork ? sourceNetwork->findOutput(output) : NULL;
    QString sourceName = QString::fromUtf8(source->getNode()->getLabel().c_str());
    if (out && (sourceNetwork->getOutputPorts().size() > 1)) {
        sourceName += QString::fromUtf8(".") + QString::fromUtf8(out->name.c_str());
    }
    PortAttributeList* list = new PortAttributeList(tr("Connect %1 to %2")
                                                        .arg(sourceName)
                                                        .arg(QString::fromUtf8(target->getNode()->getLabel().c_str())),
                                                    entries,
                                                    this);
    const NodeGuiWPtr targetRef = target;
    const NodeGuiWPtr sourceRef = source;
    const NodeGuiWPtr liftedRef = lifted;
    QObject::connect(list, &PortAttributeList::attributePicked, this, [this, targetRef, sourceRef, liftedRef, liftedInput, output](const QString& picked) {
        NodeGuiPtr dst = targetRef.lock();
        NodeGuiPtr src = sourceRef.lock();
        NodeGuiPtr from = liftedRef.lock();
        NetworkPorts* network = networkOf(dst);
        setFocus(Qt::PopupFocusReason);
        if (!network || !src) {
            return;
        }
        const std::string attribute = picked.toStdString();
        _imp->_connectorCycle.forget();
        PortPromoteConnectCommand* promote = NULL;
        if (from && from->getNode()->getRealInput(liftedInput)) {
            QUndoCommand* move = new QUndoCommand(tr("Move connection"));
            new PortConnectCommand(this, from, liftedInput, NodeGuiPtr(), outputNamedForInput(from, liftedInput), move);
            promote = new PortPromoteConnectCommand(this, dst, attribute, src, output, move);
            pushUndoCommand(move, NodesGuiList { dst, src, from });
        } else {
            promote = new PortPromoteConnectCommand(this, dst, attribute, src, output);
            pushUndoCommand(promote, NodesGuiList { dst, src });
        }
        // The picked attribute's input number is known only once it is shown; a refused pick
        // leaves it hidden.
        const std::vector<std::string> ports = network->getPorts();
        const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), attribute);
        const int inputNb = (port == ports.end()) ? -1 : (int)(port - ports.begin());
        if ((inputNb < 0) || (dst->getNode()->getRealInput(inputNb) != src->getNode())) {
            return;
        }
        std::vector<ConnectorHit> candidates = portInputCandidates(dst, src, output, inputNb, from, liftedInput);
        ConnectorHit pickedPort;
        pickedPort.kind = eConnectorKindInput;
        pickedPort.inputNb = inputNb;
        const std::size_t start = indexOfConnector(&candidates, pickedPort);
        if (candidates.size() >= 2) {
            _imp->_connectorCycle.prepare(dst, candidates, start, std::unique_ptr<ConnectorCycle::Rewire>(new PortPromoteRewire(promote)));
            _imp->_connectorCycle.begin(dst);
        }
    });
    list->popupAt(mapToGlobal(viewportPos));
} // NodeGraph::openPortAttributeList

void
NodeGraph::cancelPortPipe()
{
    if (!_imp->_portPipe) {
        return;
    }
    NodeGuiPtr lifted = _imp->_portPipe->liftedNode.lock();
    setPortPipeHighlights(false);
    _imp->_portPipe.reset();
    endPortReveal();
    if (_imp->_portPipePreview) {
        _imp->_portPipePreview->hide();
    }
    if (lifted) {
        lifted->refreshEdgesVisility();
    }
    update();
}

void
NodeGraph::updatePortPipePreview()
{
    if (!_imp->_portPipe) {
        return;
    }
    NodeGuiPtr anchor = _imp->_portPipe->anchorNode.lock();
    PortNodeGui* anchorGui = dynamic_cast<PortNodeGui*>(anchor.get());
    PortListLayout* layout = portLayoutOf(anchor);
    if (!anchorGui || !layout) {
        cancelPortPipe();

        return;
    }
    const bool fromOutput = _imp->_portPipe->anchorIsOutput;
    PortColor color;
    QPointF anchorPos;
    if (fromOutput) {
        const int index = layout->outputIndexOf(_imp->_portPipe->anchorOutput);
        const std::vector<PortNodeRow>& rows = anchorGui->getOutputRows();
        if ((index >= 0) && (index < (int)rows.size())) {
            color = rows[index].look.fill;
        }
        anchorPos = pipeSourceScenePos(_imp->_portPipe->liftedNode.lock(), _imp->_portPipe->liftedInput, anchor, _imp->_portPipe->anchorOutput);
    } else {
        const int index = _imp->_portPipe->anchorInput;
        const std::vector<PortNodeRow>& rows = anchorGui->getInputRows();
        if ((index >= 0) && (index < (int)rows.size())) {
            color = rows[index].look.fill;
        }
        anchorPos = inputPortScenePos(anchor, index);
    }
    updatePortReveal();
    if (!_imp->_portPipe) {
        return;
    }
    if (!_imp->_portPipePreview) {
        _imp->_portPipePreview = new QGraphicsPathItem(_imp->_nodeRoot);
        // Above the pipes, under the nodes, as the kiss preview.
        _imp->_portPipePreview->setZValue(16);
    }
    QGraphicsPathItem* preview = _imp->_portPipePreview;
    const QPointF cursor = preview->mapFromScene(mapToScene(_imp->_lastMousePos));
    const QPointF anchorPoint = preview->mapFromScene(anchorPos);
    const QPointF start = fromOutput ? anchorPoint : cursor;
    const QPointF end = fromOutput ? cursor : anchorPoint;
    QPainterPath path(start);
    if (appPTR->getCurrentSettings()->getPipeShape() == Settings::ePipeShapeBezier) {
        const double reach = std::max(std::abs(end.x() - start.x()) / 2., (double)TO_DPIX(40));
        path.cubicTo(start + QPointF(reach, 0.), end - QPointF(reach, 0.), end);
    } else {
        path.lineTo(end);
    }
    QPen pen(QColor(color.r, color.g, color.b));
    // As wide as the pipe it becomes. A Python script can store a Pipe Width under the knob minimum.
    pen.setWidthF(std::max(1, appPTR->getCurrentSettings()->getPipeWidth()));
    pen.setCapStyle(Qt::RoundCap);
    preview->setPen(pen);
    preview->setPath(path);
    preview->show();
    update();
} // NodeGraph::updatePortPipePreview

void
NodeGraph::setPortPipeHighlights(bool highlighted)
{
    const NodeGraphPrivate::PortPipe* pipe = _imp->_portPipe ? &*_imp->_portPipe : NULL;
    NodeGuiPtr anchor = pipe ? pipe->anchorNode.lock() : NodeGuiPtr();
    NetworkPorts* anchorNetwork = networkOf(anchor);

    for (const NodeGuiPtr& gui : getAllActiveNodes()) {
        PortNodeGui* ports = dynamic_cast<PortNodeGui*>(gui.get());
        if (!ports) {
            continue;
        }
        if (!highlighted || !anchorNetwork) {
            ports->clearPortHighlights();
            continue;
        }
        NetworkPorts* network = networkOf(gui);
        const std::size_t inputCount = ports->getInputRows().size();
        for (std::size_t i = 0; i < inputCount; ++i) {
            PortHighlightEnum highlight = ePortHighlightDimmed;
            if (pipe->anchorIsOutput) {
                highlight = (network && network->canConnectPort((int)i, anchor->getNode(), pipe->anchorOutput)) ? ePortHighlightHalo : ePortHighlightDimmed;
            } else if ((gui == anchor) && ((int)i == pipe->anchorInput)) {
                highlight = ePortHighlightNone;
            }
            ports->setInputPortHighlight((int)i, highlight);
        }
        const std::vector<PortNodeRow>& outputs = ports->getOutputRows();
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            PortHighlightEnum highlight = ePortHighlightDimmed;
            if (!pipe->anchorIsOutput) {
                highlight = anchorNetwork->canConnectPort(pipe->anchorInput, gui->getNode(), outputs[i].name) ? ePortHighlightHalo : ePortHighlightDimmed;
            } else if ((gui == anchor) && (outputs[i].name == pipe->anchorOutput)) {
                highlight = ePortHighlightNone;
            }
            ports->setOutputPortHighlight((int)i, highlight);
        }
    }
} // NodeGraph::setPortPipeHighlights

bool
NodeGraph::launchShiftDropMenu()
{
    if (!_imp->_portPipe) {
        return false;
    }
    const NodeGraphPrivate::PortPipe pipe = *_imp->_portPipe;
    NodeGuiPtr anchor = pipe.anchorNode.lock();
    NetworkNode* fixed = networkNodeOf(anchor);
    std::optional<TabMenuBridge::NetworkFilter> filter = TabMenuBridge::networkFilterOf(this);
    if (!fixed || !filter) {
        return false;
    }
    const std::vector<std::string>& fixedTargets = fixed->layout().targets;
    std::vector<std::string> targets;
    if (filter->targets.empty()) {
        targets = fixedTargets;
    } else {
        for (const std::string& target : filter->targets) {
            if (std::find(fixedTargets.begin(), fixedTargets.end(), target) != fixedTargets.end()) {
                targets.push_back(target);
            }
        }
    }
    std::vector<std::string> pluginIds;
    for (const std::pair<std::string, std::vector<std::string>>& registered : NetworkNode::registeredPlugins()) {
        if (!portTargetsShared(registered.second, targets)) {
            continue;
        }
        if (filter->pluginIds && (std::find(filter->pluginIds->begin(), filter->pluginIds->end(), registered.first) == filter->pluginIds->end())) {
            continue;
        }
        const NetworkNodeLayout* layout = NetworkNode::findLayout(registered.first);
        if (layout && layoutTakesPipe(*layout, *fixed, pipe.anchorIsOutput, pipe.anchorOutput, pipe.anchorInput)) {
            pluginIds.push_back(registered.first);
        }
    }
    cancelPortPipe();
    if (pluginIds.empty()) {
        getGui()->getApp()->showStatusMessage(tr("No node type can connect to %1.").arg(QString::fromUtf8(anchor->getNode()->getLabel().c_str())));

        return true;
    }
    filter->targets = targets;
    filter->pluginIds = pluginIds;
    filter->withUtilityNodes = false;

    TabMenuBridge::LaunchContext context;
    context.network = filter;
    context.created = [this, pipe](const NodePtr& node) {
        NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui());
        NodeGuiPtr fixedGui = pipe.anchorNode.lock();
        NodeGuiPtr lifted = pipe.liftedNode.lock();
        _imp->_connectorCycle.forget();
        if (!gui || !fixedGui) {
            return;
        }
        NetworkNode* created = networkNodeOf(gui);
        NetworkNode* fixedNetwork = networkNodeOf(fixedGui);
        if (!pipe.anchorIsOutput && created && fixedNetwork && created->hasVaryingOutputs()) {
            const std::optional<PortDescriptor> input = fixedNetwork->getInputPortDescriptor(pipe.anchorInput);
            const NetworkAttribute* fixedAttribute = input ? fixedNetwork->findAttribute(input->attribute) : NULL;
            if (input) {
                created->followPipeInput(*input, (fixedAttribute && !fixedAttribute->targets.empty()) ? fixedAttribute->targets : fixedNetwork->layout().targets);
            }
        }
        const std::vector<ConnectorHit> ports = connectorsTakingPipe(gui, fixedGui, pipe.anchorIsOutput, pipe.anchorOutput, pipe.anchorInput);
        if (ports.empty()) {
            return;
        }
        // The lifted input of a pipe held by its input end is that end, which the wire reconnects.
        if (lifted && pipe.anchorIsOutput && lifted->getNode()->getRealInput(pipe.liftedInput)) {
            pushUndoCommand(new PortConnectCommand(this, lifted, pipe.liftedInput, NodeGuiPtr(), outputNamedForInput(lifted, pipe.liftedInput)),
                            NodesGuiList { lifted });
        }
        ConnectorHit fixedEnd;
        fixedEnd.kind = pipe.anchorIsOutput ? eConnectorKindOutput : eConnectorKindInput;
        fixedEnd.inputNb = pipe.anchorInput;
        fixedEnd.outputName = pipe.anchorOutput;
        PortWireCommand* wire = new PortWireCommand(this, fixedGui, fixedEnd, gui, ports.front());
        pushUndoCommand(wire, NodesGuiList { gui, fixedGui });
        // A wire that failed is deleted by the history instead of joining the step.
        if (!isWired(gui, fixedGui, pipe.anchorIsOutput, pipe.anchorInput, ports.front())) {
            return;
        }
        _imp->_connectorCycle.prepare(gui, ports, 0, std::unique_ptr<ConnectorCycle::Rewire>(new PortWireRewire(this, wire)), lifted, pipe.liftedInput);
    };
    context.stepClosed = [this](const NodePtr& node) {
        _imp->_connectorCycle.begin(std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()));
    };
    TabMenuBridge::launch(this, context);

    return true;
} // NodeGraph::launchShiftDropMenu

void
NodeGraph::mouseReleaseEvent(QMouseEvent* e)
{
    EventStateEnum state = _imp->_evtState;

    _imp->_evtState = eEventStateNone;
    _imp->_dragGesture.end();
    _imp->endNavigatorDragDeferral();

    _imp->autoScrollTimer.stop();

    // A pipe press is a drag only once it travels the drag distance, however many move events
    // came in between and whatever modifiers are held.
    const double arrowDragDistance = TO_DPIX(QApplication::startDragDistance());
    const double arrowPressToRelease = (e->pos() - _imp->_pressPos).manhattanLength();
    const bool arrowDragged = isDragDistance(arrowPressToRelease, arrowDragDistance);
    if ((state == eEventStateDraggingArrow) && arrowDragged) {
        bool foundSrc = false;
        assert(_imp->_arrowSelected);
        NodeGuiPtr nodeHoldingEdge = _imp->_arrowSelected->isOutputEdge() ?
                                     _imp->_arrowSelected->getSource() : _imp->_arrowSelected->getDest();
        assert(nodeHoldingEdge);

        const bool onConnector = dropArrowOnConnector(_imp->_arrowSelected, e->pos(), &foundSrc);
        NodeGui* nearbyNode = NULL;
        Edge* nearbyEdge = NULL;
        NearbyItemEnum nearbyItemCode = onConnector ? eNearbyItemNone : hasItemNearbyMouse(e->pos(), &nearbyNode, &nearbyEdge);
        // The dragged pipe's free end sits under the cursor, so it is always found near the drop.
        const bool dropOnEmptySpace = !onConnector && ((nearbyItemCode == eNearbyItemNone) || (((nearbyItemCode == eNearbyItemNodeEdge) || (nearbyItemCode == eNearbyItemEdgeBendPoint)) && (nearbyEdge == _imp->_arrowSelected)));

        if (dropOnEmptySpace && modCASIsShift(e)) {
            if (launchClassicShiftDropMenu(_imp->_arrowSelected, mapToScene(e->pos()))) {
                // The node chosen is wired by the menu's callback; nothing to disconnect here.
                foundSrc = true;
            } else {
                static bool reported = false;
                if (!reported) {
                    reported = true;
                    std::cerr << "Node graph: the Tab menu is unavailable, so a Shift-dropped pipe is released as without Shift." << std::endl;
                }
            }
        } else if (nearbyItemCode == eNearbyItemNode) {
            NodeGuiPtr targetNode = nearbyNode->shared_from_this();
            if (targetNode != nodeHoldingEdge) {
                if ( !_imp->_arrowSelected->isOutputEdge() ) {
                    NodeGuiPtr droppedPort;
                    int droppedInput = -1;
                    std::string droppedOutput;
                    if (!portNearbyMouse(e->pos(), &droppedPort, &droppedInput, &droppedOutput) || (droppedPort != targetNode) || (droppedInput >= 0)) {
                        droppedOutput.clear();
                    }
                    foundSrc = connectInputArrowToNode(_imp->_arrowSelected, targetNode, droppedOutput);
                } else {
                    foundSrc = connectOutputArrowToNode(_imp->_arrowSelected, targetNode);
                }
            }
        }

        // A dragged input that found no new source is disconnected through the undo stack. An
        // output stub feeds nothing, so a drag of one that found no input leaves nothing to undo.
        if ( !foundSrc && !_imp->_arrowSelected->isOutputEdge() && _imp->_arrowSelected->getSource() ) {
            pushUndoCommand(new ConnectCommand(this, _imp->_arrowSelected, _imp->_arrowSelected->getSource(),
                                               NodeGuiPtr()),
                            NodesGuiList { nodeHoldingEdge, _imp->_arrowSelected->getSource() });
        }


        nodeHoldingEdge->refreshEdges();
        if (_imp->_carriedEdgeNode.lock()) {
            hideCarriedEdge();
            _imp->_arrowSelected->initLine();
        }
        scene()->update();
    } else if (state == eEventStateDraggingPortPipe) {
        releasePortPipe(e, arrowDragged);
    } else if ((state == eEventStateDraggingArrow) && _imp->_arrowSelected) {
        Edge* arrow = _imp->_arrowSelected;
        // Moves short of the drag distance still dragged the drawn line; put it back first.
        arrow->initLine();
        PickUpButtonEnum button = triggerButtonIsLeft(e) ? ePickUpButtonLeft : ePickUpButtonOther;
        if (shouldStartPickUp(button, arrowPressToRelease, arrowDragDistance)) {
            QPointF pressScene = mapToScene(_imp->_pressPos);
            PickUpEndEnum end = pickedUpEnd(pressScene, arrow->mapToScene(arrow->line().p1()), arrow->mapToScene(arrow->line().p2()));
            pickUpArrow(arrow, end);
        } else {
            hideCarriedEdge();
        }
    } else if (state == eEventStateDraggingNode) {
        const NodeGuiPtr collapseItem = _imp->_clickCollapseItem.lock();
        const bool collapseItemSelected = collapseItem && collapseItem->isVisible() && _imp->_selection.contains(collapseItem);
        const NodeReleaseEnum releaseAction = nodeReleaseAction(_imp->_hasMovedOnce, modCASIsControl(e), collapseItemSelected);
        if (releaseAction == eNodeReleaseOpenPanel) { // control-click is the same as double-click, see NodeGraph::mouseDoubleClickEvent
            NodeGui* nearbyNode;
            Edge* nearbyEdge;
            NearbyItemEnum nearbyItemCode = hasItemNearbyMouse(e->pos(), &nearbyNode, &nearbyEdge);

            if (nearbyItemCode == eNearbyItemNode || nearbyItemCode == eNearbyItemBackdropFrame) {
                showNodePanel(false, modCASIsShift(e), nearbyNode, e->globalPos());
            }
        } else if (releaseAction == eNodeReleaseCollapseSelection) {
            selectNode(collapseItem, false);
        } else if ((releaseAction == eNodeReleaseEndDrag) && !_imp->_selection.empty()) {
            NodesGuiList kissTouched;
            QUndoCommand* kissCommand = takeKissCommand(&kissTouched);
            // Alt returns the nodes to where they were picked up, with the pipes the drag kissed.
            if (kissCommand && modifierHasAlt(e)) {
                for (std::map<NodeGuiPtr, QPointF>::const_iterator it = _imp->_dragPickupPositions.begin(); it != _imp->_dragPickupPositions.end(); ++it) {
                    it->first->setPosition(it->second.x(), it->second.y());
                }
                _imp->_deltaSinceMousePress = QPointF(0, 0);
                resetSplicePlan();
            }

            if (_imp->_splicePipe) {
                Edge* pipe = _imp->_splicePipe;
                NodeGuiPtr entryGui = _imp->_spliceEntry;
                NodeGuiPtr exitGui = _imp->_spliceExit;
                int entryInput = _imp->_spliceEntryInput;
                resetSplicePlan();

                QUndoCommand* spliceCommand = kissCommand ? kissCommand : new QUndoCommand(tr("Insert nodes"));
                NodesGuiList touched;
                takeDragMoveCommand(spliceCommand, &touched);
                touched.insert(touched.end(), kissTouched.begin(), kissTouched.end());
                touched.push_back(pipe->getDest());
                touched.push_back(pipe->getSource());
                touched.push_back(exitGui);
                touched.push_back(entryGui);
                new InsertNodeCommand(this, pipe, exitGui, entryGui, entryInput, spliceCommand);
                pushUndoCommand(spliceCommand, touched);
            } else if (kissCommand) {
                NodesGuiList touched;
                takeDragMoveCommand(kissCommand, &touched);
                touched.insert(touched.end(), kissTouched.begin(), kissTouched.end());
                pushUndoCommand(kissCommand, touched);
            } else {
                NodesGuiList moved;
                QUndoCommand* moveCommand = takeDragMoveCommand(nullptr, &moved);
                if (moveCommand) {
                    pushUndoCommand(moveCommand, moved);
                }
            }
        }
    } else if (state == eEventStateSelectionRect) {
        _imp->editSelectionFromSelectionRectangle(modCASIsShift(e));
    } else if (state == eEventStateCutting) {
        commitCut();
    }
    // Kisses still held here were made by a drag that did not end in the move branch above.
    NodesGuiList kissTouched;
    QUndoCommand* kissCommand = takeKissCommand(&kissTouched);
    if (kissCommand) {
        pushUndoCommand(kissCommand, kissTouched);
    }
    resetSplicePlan();
    _imp->_nodesWithinBDAtPenDown.clear();
    _imp->_dragPickupPositions.clear();
    _imp->_clickCollapseItem.reset();

    // The viewport's default cursor is the arrow, so a release over the canvas must restore the crosshair.
    if (isGroupEdited()) {
        _imp->cursorSet = true;
        setCursor(QCursor(Qt::CrossCursor));
    } else {
        _imp->cursorSet = false;
        unsetCursor();
    }
    update();
} // mouseReleaseEvent

void
NodeGraph::scrollViewIfNeeded(const QPointF& scenePos)
{
    QPoint widgetPos = mapFromScene(scenePos);
    QRectF visibleRect = visibleWidgetRect();
    int scrollDeltaZone = 50;
    int dx = 0, dy = 0;

    if (widgetPos.x() <= visibleRect.x() + scrollDeltaZone) {
        dx = -NATRON_GRAPH_AUTO_SCROLL_OFFSET;
    } else if (widgetPos.x() >= ( visibleRect.x() + visibleRect.width() ) - scrollDeltaZone) {
        dx = NATRON_GRAPH_AUTO_SCROLL_OFFSET;
    }
    if (widgetPos.y() <= visibleRect.y() + scrollDeltaZone) {
        dy = -NATRON_GRAPH_AUTO_SCROLL_OFFSET;
    } else if (widgetPos.y() >= ( visibleRect.y() + visibleRect.height() ) - scrollDeltaZone) {
        dy = NATRON_GRAPH_AUTO_SCROLL_OFFSET;
    }


    if ( (dx != 0) || (dy != 0) ) {
        // The step is in scene units, so it is at least one pixel however far the view is zoomed out.
        const QTransform& t = transform();
        int px = (dx == 0) ? 0 : (dx > 0 ? 1 : -1) * std::max(1, qRound(std::abs(dx * t.m11())));
        int py = (dy == 0) ? 0 : (dy > 0 ? 1 : -1) * std::max(1, qRound(std::abs(dy * t.m22())));
        panContentBy(QPoint(-px, -py));
        if (_imp->_evtState == eEventStateSelectionRect) {
            // The band's far corner stays under the cursor, which the scroll moved over the scene.
            const QPointF cur = mapToScene(mapFromGlobal(QCursor::pos()));
            _imp->_selectionRect = QRectF(_imp->_lastSelectionStartPointScene, cur).normalized();
            viewport()->update();
        }
    } else {
        _imp->autoScrollTimer.stop();
    }
}

void
NodeGraph::checkAndStartAutoScrollTimer(const QPointF& scenePos)
{
    if ( _imp->autoScrollTimer.isActive() ) {
        return;
    }
    QPoint widgetPos = mapFromScene(scenePos);
    QRectF visibleRect = visibleWidgetRect();
    int scrollDeltaZone = 50;
    bool startScrolling = false;
    if (widgetPos.x() <= visibleRect.x() + scrollDeltaZone) {
        startScrolling = true;
    } else if (widgetPos.x() >= ( visibleRect.x() + visibleRect.width() ) - scrollDeltaZone) {
        startScrolling = true;
    }
    if (widgetPos.y() <= visibleRect.y() + scrollDeltaZone) {
        startScrolling = true;
    } else if (widgetPos.y() >= ( visibleRect.y() + visibleRect.height() ) - scrollDeltaZone) {
        startScrolling = true;
    }

    if (startScrolling) {
        _imp->autoScrollTimer.start(NATRON_AUTO_SCROLL_TIMEOUT_MS);
    }
}

void
NodeGraph::onAutoScrollTimerTriggered()
{
    bool isAutoScrollEnabled = appPTR->getCurrentSettings()->isAutoScrollEnabled();

    if (isAutoScrollEnabled) {
        QPointF cursorPos = mapToScene( mapFromGlobal( QCursor::pos() ) );
        scrollViewIfNeeded(cursorPos);
    }
}

NATRON_NAMESPACE_EXIT
