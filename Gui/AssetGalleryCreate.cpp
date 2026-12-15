/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "Gui/AssetGalleryCreate.h"

#include <memory>
#include <set>
#include <string>

#include <QtCore/QCoreApplication>
#include <QtCore/QFileInfo>

#include "Engine/AppInstance.h"
#include "Engine/AssetGalleryScan.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/UndoRecorder.h"
#include "Gui/BackdropGui.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER

namespace AssetGalleryCreate {

std::vector<NodePtr>
createReferences(Gui* gui,
                 const QStringList& paths,
                 NodeGraph* graph,
                 const std::optional<QPointF>& scenePos)
{
    std::vector<NodePtr> created;
    if (!gui || !graph || paths.isEmpty()) {
        return created;
    }
    const AppInstancePtr app = gui->getApp();
    const NodeCollectionPtr group = graph->getGroup();
    if (!app || !group) {
        return created;
    }
    const ProjectPtr project = app->getProject();
    const QString label = (paths.size() == 1) ? QCoreApplication::translate("AssetGalleryCreate", "Create USDReference")
                                              : QCoreApplication::translate("AssetGalleryCreate", "Create USDReferences");
    UndoStepGuard undoStep(app, label.toStdString(), true);

    QPointF position = scenePos.value_or(QPointF());
    NodePtr anchor;
    if (!scenePos) {
        const NodesGuiList& selection = graph->getSelectedNodes();
        if ((selection.size() == 1) && !dynamic_cast<BackdropGui*>(selection.front().get())) {
            anchor = selection.front()->getNode();
        }
    }
    // Only the first node is auto-connected: auto-connect hands the selected node's outputs over to
    // the node it creates, so a second auto-connected node would take the first one as its output
    // and chain them. The others go beside the first and join the selected node the same way.
    // Prim paths already taken in the group, so a repeated asset name gets chair, chair1, ... as
    // node names do.
    std::set<std::string> usedPrimPaths;
    for (const NodePtr& existing : group->getNodes()) {
        const KnobStringPtr existingPrim = std::dynamic_pointer_cast<KnobString>(existing->getKnobByName(kSceneParamPrimPath));
        if (existingPrim) {
            usedPrimPaths.insert(existingPrim->getValue());
        }
    }
    bool firstFeedsAnchor = false;
    bool firstTakesAnchor = false;
    NodesGuiList createdGuis;
    for (const QString& path : paths) {
        const bool follower = !scenePos && !created.empty();
        CreateNodeArgs args(PLUGINID_NATRON_USDREFERENCE, group);
        args.addParamDefaultValue<std::string>(kUSDReferenceParamFile, AssetGalleryScan::fileKnobValue(project, path).toStdString());
        if (scenePos || follower) {
            args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, position.x(), 0);
            args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, position.y(), 1);
        }
        const NodePtr node = app->createNode(args);
        if (!node) {
            continue;
        }
        const std::string baseName = QFileInfo(path).completeBaseName().toStdString();
        // A value other than the node-name default is what stops the prim path following renames.
        const KnobStringPtr primKnob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kSceneParamPrimPath));
        if (primKnob) {
            const std::string stem = "/" + AssetGalleryScan::nodeNameForAsset(QString::fromStdString(baseName)).toStdString();
            std::string primPath = stem;
            for (int suffix = 1; usedPrimPaths.count(primPath) > 0; ++suffix) {
                primPath = stem + std::to_string(suffix);
            }
            usedPrimPaths.insert(primPath);
            primKnob->setValue(primPath);
        }
        const KnobStringPtr labelKnob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUserLabelKnobName));
        if (labelKnob) {
            labelKnob->setValue(baseName);
        }
        const NodeGuiPtr nodeGui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui());
        if (nodeGui) {
            createdGuis.push_back(nodeGui);
        }
        if (!scenePos && created.empty()) {
            if (nodeGui) {
                position = nodeGui->scenePos();
            }
            if (anchor) {
                for (int i = 0; i < anchor->getNInputs(); ++i) {
                    firstFeedsAnchor = firstFeedsAnchor || (anchor->getInput(i) == node);
                }
                for (int i = 0; i < node->getNInputs(); ++i) {
                    firstTakesAnchor = firstTakesAnchor || (node->getInput(i) == anchor);
                }
            }
        } else if (follower && anchor) {
            if (firstTakesAnchor) {
                const int input = node->getPreferredInputForConnection();
                if (input != -1) {
                    ignore_result(node->connectInput(anchor, input));
                }
            } else if (firstFeedsAnchor) {
                const int input = anchor->getPreferredInputForConnection();
                if (input != -1) {
                    ignore_result(NodeCollection::connectNodes(input, node, anchor, true));
                }
            }
        }
        created.push_back(node);
        double w = 0., h = 0.;
        node->getSize(&w, &h);
        position.rx() += w + 10;
    }
    if (!scenePos && (createdGuis.size() > 1)) {
        graph->setSelection(createdGuis);
    }

    return created;
}

} // namespace AssetGalleryCreate

NATRON_NAMESPACE_EXIT
