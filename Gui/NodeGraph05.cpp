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
#include "NodeGraphPrivate.h"

#include <cstdlib>
#include <set>
#include <map>
#include <vector>
#include <locale>
#include <algorithm> // min, max
#include <stdexcept>

#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/Settings.h"
#include "Engine/ViewerInstance.h"

#include "Gui/BackdropGui.h"
#include "Gui/Edge.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER
//using std::cout; using std::endl;

// Node::connectInput() skips the port checks, so a port node with no output would otherwise be
// wired as a source it can never feed.
static bool
hasNoOutputPortNow(const NodePtr& node)
{
    const NetworkPorts* ports = networkPortsOf(node);

    return ports && ports->getOutputPorts().empty();
}

// A builder gets its outputs only after it is placed, so only a fixed set of outputs counts here.
static bool
neverHasOutputPorts(const NodePtr& node)
{
    const NetworkPorts* ports = networkPortsOf(node);

    return ports && !ports->hasVaryingOutputs() && ports->getOutputPorts().empty();
}

static int
idealPositionBehavior(const NodeGuiPtr& node,
                      const NodeGuiPtr& selected,
                      bool autoConnect)
{
    ///3 possible values:
    /// 0 = default , i.e: we pop the node in the middle of the graph's current view
    /// 1 = pop the node above the selected node and move the inputs of the selected node a little
    /// 2 = pop the node below the selected node and move the outputs of the selected node a little
    int behavior = 0;

    // A node nothing can read is placed like an output node: spliced in-line it would cut the
    // selected node's outputs off from it.
    const bool createdEndsTree = node->getNode()->isOutputNode() || node->getNode()->hasNoOutputs();

    if (!selected || !autoConnect) {
        behavior = 0;
    } else {
        ///this function is redundant with Project::autoConnect, depending on the node selected
        ///and this node we make some assumptions on to where we could put the node.

        //        1) selected is output
        //          a) created is output --> fail
        //          b) created is input --> connect input
        //          c) created is regular --> connect input
        //        2) selected is input
        //          a) created is output --> connect output
        //          b) created is input --> fail
        //          c) created is regular --> connect output
        //        3) selected is regular
        //          a) created is output--> connect output
        //          b) created is input --> connect input
        //          c) created is regular --> connect output

        ///1)
        if (selected->getNode()->isTerminalOutputNode()) {
            ///case 1-a) just do default we don't know what else to do
            if (createdEndsTree) {
                behavior = 0;
            } else {
                ///for either cases 1-b) or 1-c) we just connect the created node as input of the selected node.
                behavior = 1;
            }
        }
        /// 2) and 3) are similar except for case b)
        else {
            ///case 2 or 3- a): connect the created node as output of the selected node.
            if (createdEndsTree) {
                behavior = 2;
            }
            /// case b)
            else if (node->getNode()->isInputNode()) {
                if ( selected->getNode()->getEffectInstance()->isReader() ) {
                    ///case 2-b) just do default we don't know what else to do
                    behavior = 0;
                } else {
                    ///case 3-b): connect the created node as input of the selected node
                    behavior = 1;
                }
            }
            /// case c) connect created as output of the selected node
            else {
                behavior = 2;
            }
        }
    }

    ///if behaviour is 1 , just check that we can effectively connect the node to avoid moving them for nothing
    ///otherwise fallback on behaviour 0
    if (behavior == 1) {
        const std::vector<NodeWPtr> & inputs = selected->getNode()->getGuiInputs();
        bool oneInputEmpty = false;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            if ( !inputs[i].lock() ) {
                oneInputEmpty = true;
                break;
            }
        }
        if (!oneInputEmpty || neverHasOutputPorts(node->getNode())) {
            behavior = 0;
        }
    } else if ((behavior == 2) && hasNoOutputPortNow(selected->getNode())) {
        behavior = 0;
    }

    return behavior;
}

void
NodeGraph::moveNodesForIdealPosition(const NodeGuiPtr& node,
                                     const NodeGuiPtr& selected,
                                     bool autoConnect,
                                     bool connectToSelected)
{
    BackdropGui* isBd = dynamic_cast<BackdropGui*>(node.get());

    if (isBd) {
        return;
    }

    QRectF viewPos = visibleSceneRect();

    const int behavior = idealPositionBehavior(node, selected, autoConnect);

    NodePtr createdNodeInternal = node->getNode();
    const bool createdEndsTree = createdNodeInternal->isOutputNode() || createdNodeInternal->hasNoOutputs();
    NodePtr selectedNodeInternal;
    if (selected) {
        selectedNodeInternal = selected->getNode();
    }

    ProjectPtr proj = getGui()->getApp()->getProject();

    // Port graphs flow left to right, so upstream is to the left and downstream to the right, with
    // the nodes of one chain sharing a row.
    const bool horizontal = isPortGraph();

    ///default
    QPointF position;
    // Placed before any connection is made, so that its new edges are laid out once, at the
    // place it ends at, rather than from where it was created.
    bool placed = false;
    auto placeNode = [&node, &position, &placed]() {
        if (placed) {
            return;
        }
        placed = true;
        QPointF inParent = node->mapToParent(node->mapFromScene(position));
        node->setPosition(inParent.x(), inParent.y());
    };
    if (behavior == 0) {
        position.setX( ( viewPos.bottomRight().x() + viewPos.topLeft().x() ) / 2. );
        position.setY( ( viewPos.topLeft().y() + viewPos.bottomRight().y() ) / 2. );
    } else if (behavior == 1) {
        ///pop it above the selected node

        ///If this is the first connected input, insert it in a "linear" way so the tree remains vertical
        int nbConnectedInput = 0;
        const std::vector<Edge*> & selectedNodeInputs = selected->getInputsArrows();
        for (std::vector<Edge*>::const_iterator it = selectedNodeInputs.begin(); it != selectedNodeInputs.end(); ++it) {
            NodeGuiPtr input;
            if (*it) {
                input = (*it)->getSource();
            }
            if (input) {
                ++nbConnectedInput;
            }
        }

        ///connect it to the first input
        QSize selectedNodeSize = selected->getSize();
        QSize createdNodeSize = node->getSize();


        if (nbConnectedInput == 0) {
            QPointF selectedNodeMiddlePos = selected->scenePos() +
                                            QPointF(selectedNodeSize.width() / 2, selectedNodeSize.height() / 2);

            if (horizontal) {
                position.setX(selected->scenePos().x() - NodeGui::DEFAULT_OFFSET_BETWEEN_PORT_NODES - createdNodeSize.width());
                position.setY(selected->scenePos().y());
            } else {
                position.setX(selectedNodeMiddlePos.x() - createdNodeSize.width() / 2);
                position.setY(selectedNodeMiddlePos.y() - selectedNodeSize.height() / 2 - NodeGui::DEFAULT_OFFSET_BETWEEN_NODES
                              - createdNodeSize.height());
            }

            QRectF createdNodeRect( position.x(), position.y(), createdNodeSize.width(), createdNodeSize.height() );

            ///now that we have the position of the node, move the inputs of the selected node to make some space for this node

            for (std::vector<Edge*>::const_iterator it = selectedNodeInputs.begin(); it != selectedNodeInputs.end(); ++it) {
                if ( (*it)->hasSource() ) {
                    if (horizontal) {
                        (*it)->getSource()->moveLeftOfPositionRecursively(createdNodeRect);
                    } else {
                        (*it)->getSource()->moveAbovePositionRecursively(createdNodeRect);
                    }
                }
            }

            placeNode();
            int selectedInput = selectedNodeInternal->getPreferredInputForConnection(createdNodeInternal->getOutputDataKindIfKnown());
            if (connectToSelected && (selectedInput != -1)) {
                bool ok = proj->connectNodes(selectedInput, createdNodeInternal, selectedNodeInternal, true);
                Q_UNUSED(ok);
            }
        } else {
            //ViewerInstance* isSelectedViewer = selectedNodeInternal->isEffectViewer();
            //Don't pop a dot, it will most likely annoy the user, just fallback on behavior 0
            /*    position.setX( ( viewPos.bottomRight().x() + viewPos.topLeft().x() ) / 2. );
                position.setY( ( viewPos.topLeft().y() + viewPos.bottomRight().y() ) / 2. );
               }
               else {
             */
            QRectF selectedBbox = selected->mapToScene(selected->bodyRect()).boundingRect();
            QPointF selectedCenter = selectedBbox.center();
            if (horizontal) {
                position.setX(selected->scenePos().x() - NodeGui::DEFAULT_OFFSET_BETWEEN_PORT_NODES - createdNodeSize.width());
                position.setY(selected->scenePos().y()
                              + nbConnectedInput * (createdNodeSize.height() + NodeGui::DEFAULT_OFFSET_BETWEEN_NODES));
            } else {
                double y = selectedCenter.y() - selectedNodeSize.height() / 2.
                    - NodeGui::DEFAULT_OFFSET_BETWEEN_NODES - createdNodeSize.height();
                double x = selectedCenter.x() + nbConnectedInput * 150;

                position.setX(x - createdNodeSize.width() / 2.);
                position.setY(y);
            }

            placeNode();
            int index = selectedNodeInternal->getPreferredInputForConnection(createdNodeInternal->getOutputDataKindIfKnown());
            if (connectToSelected && (index != -1)) {
                bool ok = proj->connectNodes(index, createdNodeInternal, selectedNodeInternal, true);
                Q_UNUSED(ok);
            }
            //} // if (isSelectedViewer) {*/
        } // if (nbConnectedInput == 0) {
    } else {
        ///pop it below the selected node

        const NodesWList& outputs = selectedNodeInternal->getGuiOutputs();
        if (!createdEndsTree || outputs.empty()) {
            QSize selectedNodeSize = selected->getSize();
            QSize createdNodeSize = node->getSize();
            QPointF selectedNodeMiddlePos = selected->scenePos() +
                                            QPointF(selectedNodeSize.width() / 2, selectedNodeSize.height() / 2);

            const NodeGui::StyleEnum createdStyle = node->getStyle();
            QRectF createdNodeRect;
            if (horizontal) {
                position.setX(selected->scenePos().x() + selectedNodeSize.width() + NodeGui::DEFAULT_OFFSET_BETWEEN_PORT_NODES);
                position.setY(selected->scenePos().y());
                createdNodeRect = QRectF(position.x(), position.y(), createdNodeSize.width(), createdNodeSize.height());
            } else if (createdStyle == NodeGui::eStyleVertical) {
                // Under the body and whatever is drawn beside or below it, one output stub away, so
                // the pipe between them is as long as an unconnected output's stub.
                const QRectF selectedBody = selected->mapToScene(selected->bodyRect()).boundingRect();
                const QRectF createdBody = node->bodyRect();
                const double stubLength = TO_DPIY(appPTR->getCurrentSettings()->getOutputStubLength());
                position.setX(selectedBody.center().x() - createdBody.center().x());
                position.setY(selected->sceneFootprintWithName().bottom() + stubLength - createdBody.top());
                // Downstream nodes it covers move down past it and the stub below it.
                createdNodeRect = QRectF(position.x() + createdBody.left(), position.y() + createdBody.top(), createdBody.width(), createdBody.height() + stubLength);
            } else {
                /// actually move the created node where the selected node is
                position.setX(selectedNodeMiddlePos.x() - createdNodeSize.width() / 2);
                const double captionDrop = selected->messageCaptionDrop();
                position.setY(selectedNodeMiddlePos.y() + (selectedNodeSize.height() / 2) + captionDrop + NodeGui::DEFAULT_OFFSET_BETWEEN_NODES);

                createdNodeRect = QRectF(position.x(), position.y(), createdNodeSize.width(), createdNodeSize.height());
            }

            ///and move the selected node below recursively
            {
                NodeCreationStageLog::Scope moveStage("positioningMove");
                for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
                    NodePtr output = it->lock();
                    if (!output) {
                        continue;
                    }
                    NodeGuiIPtr output_i = output->getNodeGui();
                    if (!output_i) {
                        continue;
                    }
                    NodeGui* outputGui = dynamic_cast<NodeGui*>(output_i.get());
                    assert(outputGui);
                    if (outputGui && horizontal) {
                        outputGui->moveRightOfPositionRecursively(createdNodeRect);
                    } else if (outputGui) {
                        outputGui->moveBelowPositionRecursively(createdNodeRect);
                    }
                }
            }

            placeNode();
            NodeCreationStageLog::Scope connectStage("positioningConnect");
            ///Connect the created node to the selected node
            ///finally we connect the created node to the selected node
            int createdInput = createdNodeInternal->getPreferredInputForConnection(selectedNodeInternal->getOutputDataKindIfKnown());
            if (connectToSelected && (createdInput != -1)) {
                ignore_result(connectCreatedToSelection(node, selected, createdInput));
            }

            if (connectToSelected && !createdEndsTree && !neverHasOutputPorts(createdNodeInternal)) {
                ///we find all the nodes that were previously connected to the selected node,
                ///and connect them to the created node instead.
                std::map<NodePtr, int> outputsConnectedToSelectedNode;
                selectedNodeInternal->getOutputsConnectedToThisNode(&outputsConnectedToSelectedNode);

                // Each reconnection would otherwise refresh everything below its output, which on a fan-out
                // is the same nodes again. The created node's own connection above is refreshed first, so
                // each output's input-changed action reads its new input's data.
                std::unique_ptr<Node::InputEditBatch> reconnectBatch;
                if (outputsConnectedToSelectedNode.size() > 1) {
                    reconnectBatch.reset(new Node::InputEditBatch(getGui()->getApp()));
                }
                for (std::map<NodePtr, int>::iterator it = outputsConnectedToSelectedNode.begin();
                     it != outputsConnectedToSelectedNode.end(); ++it) {
                    if ( it->first->getParentMultiInstanceName().empty() && (it->first != createdNodeInternal) ) {
                        /*
                           Internal rotopaint nodes are connecting to the Rotopaint itself... make sure not to connect
                           internal nodes of the tree
                         */
                        RotoDrawableItemPtr stroke = it->first->getAttachedRotoItem();
                        if ( stroke && (stroke->getContext()->getNode() == selectedNodeInternal) ) {
                            continue;
                        }

                        ignore_result( it->first->replaceInput(createdNodeInternal, it->second) );
//                        bool ok = proj->disconnectNodes(selectedNodeInternal.get(), it->first);
//                        if (ok) {
//                            ignore_result(proj->connectNodes(it->second, createdNodeInternal, it->first));
//                        }
                        //assert(ok); Might not be ok if the disconnectNodes() action above was queued
                    }
                }
            }
        } else {
            ///the created node is an output node and the selected node already has several outputs, create it aside
            QSize createdNodeSize = node->getSize();
            QRectF selectedBbox = selected->mapToScene(selected->bodyRect()).boundingRect();
            QPointF selectedCenter = selectedBbox.center();
            if (horizontal) {
                position.setX(selectedBbox.right() + NodeGui::DEFAULT_OFFSET_BETWEEN_PORT_NODES);
                position.setY(selectedBbox.top()
                              + (int)outputs.size() * (createdNodeSize.height() + NodeGui::DEFAULT_OFFSET_BETWEEN_NODES));
            } else {
                const double captionDrop = selected->messageCaptionDrop();
                double y = selectedCenter.y() + selectedBbox.height() / 2. + captionDrop
                    + NodeGui::DEFAULT_OFFSET_BETWEEN_NODES;
                double x = selectedCenter.x() + (int)outputs.size() * 150;

                position.setX(x - createdNodeSize.width() / 2.);
                position.setY(y);
            }

            //Don't pop a dot, it will most likely annoy the user, just fallback on behavior 0

            placeNode();
            if (connectToSelected) {
                int index = createdNodeInternal->getPreferredInputForConnection(selectedNodeInternal->getOutputDataKindIfKnown());
                bool ok = proj->connectNodes(index, selectedNodeInternal, createdNodeInternal, true);
                Q_UNUSED(ok);
            }
        }
    }
    placeNode();
} // moveNodesForIdealPosition

void
NodeGraph::connectLateInputsToSelection(const NodeGuiPtr& node,
                                        const NodeGuiPtr& selected)
{
    if (!node || !selected || (node == selected) || dynamic_cast<BackdropGui*>(selected.get())) {
        return;
    }
    // Only below the selected node did placement leave the connection to the created node's inputs
    // undone; placed above it, the created node's output was connected already.
    if ((idealPositionBehavior(node, selected, true) != 2) || node->getNode()->isOutputNode()) {
        return;
    }
    NodePtr createdNodeInternal = node->getNode();
    NodePtr selectedNodeInternal = selected->getNode();
    if (!createdNodeInternal->getEffectInstance()->acceptsAutoConnectWith(selectedNodeInternal)) {
        return;
    }
    int createdInput = createdNodeInternal->getPreferredInputForConnection(selectedNodeInternal->getOutputDataKindIfKnown());
    if ((createdInput == -1) || createdNodeInternal->getInput(createdInput)) {
        return;
    }
    ignore_result(connectCreatedToSelection(node, selected, createdInput));
}

NATRON_NAMESPACE_EXIT

