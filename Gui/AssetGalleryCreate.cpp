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
#include <string>

#include <QtCore/QCoreApplication>
#include <QtCore/QFileInfo>

#include "Engine/AppInstance.h"
#include "Engine/AssetGalleryScan.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/UndoRecorder.h"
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
    // Auto-connect follows the graph's selection, and each created node becomes the selection, so
    // without restoring it every later asset would connect to the one created before it.
    const NodesGuiList selection = graph->getSelectedNodes();
    NodesGuiList createdGuis;
    for (const QString& path : paths) {
        if (!scenePos && !created.empty()) {
            graph->setSelection(selection);
        }
        CreateNodeArgs args(PLUGINID_NATRON_USDREFERENCE, group);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName,
                                      AssetGalleryScan::nodeNameForAsset(QFileInfo(path).completeBaseName()).toStdString());
        args.addParamDefaultValue<std::string>(kUSDReferenceParamFile, AssetGalleryScan::fileKnobValue(project, path).toStdString());
        if (scenePos) {
            args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, position.x(), 0);
            args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, position.y(), 1);
        }
        const NodePtr node = app->createNode(args);
        if (!node) {
            continue;
        }
        created.push_back(node);
        if (const NodeGuiPtr nodeGui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui())) {
            createdGuis.push_back(nodeGui);
        }
        if (scenePos) {
            double w = 0., h = 0.;
            node->getSize(&w, &h);
            position.rx() += w + 10;
        }
    }
    if (!scenePos && (createdGuis.size() > 1)) {
        graph->setSelection(createdGuis);
    }

    return created;
}

} // namespace AssetGalleryCreate

NATRON_NAMESPACE_EXIT
