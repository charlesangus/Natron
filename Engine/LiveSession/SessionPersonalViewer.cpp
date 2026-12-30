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

#include "SessionPersonalViewer.h"

#include <algorithm>
#include <string>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Project.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_ENTER
namespace LiveSession {

namespace {

    // The node graph's NODE_WIDTH, NODE_HEIGHT and DEFAULT_OFFSET_BETWEEN_NODES, which live in Gui.
    constexpr double kNodeWidth = 80.;
    constexpr double kNodeHeight = 30.;
    constexpr double kNodeSpacing = 30.;

    bool
    isTopLevelViewer(const NodePtr& node,
                     const ProjectPtr& project)
    {
        return node && node->isActivated() && node->isEffectViewer() && (node->getGroup() == project);
    }

    NodesList
    topLevelViewers(const ProjectPtr& project)
    {
        NodesList viewers;
        if (!project) {
            return viewers;
        }
        const NodesList nodes = project->getNodes();
        for (const NodePtr& node : nodes) {
            if (isTopLevelViewer(node, project)) {
                viewers.push_back(node);
            }
        }

        return viewers;
    }

    RectD
    nodeRect(const Node& node)
    {
        double x = 0., y = 0., w = 0., h = 0.;
        node.getPosition(&x, &y);
        node.getSize(&w, &h);
        if (w <= 0.) {
            w = kNodeWidth;
        }
        if (h <= 0.) {
            h = kNodeHeight;
        }

        return RectD(x, y, x + w, y + h);
    }

    // RectD::intersects counts rects that only share an edge.
    bool
    overlaps(const RectD& a,
             const RectD& b)
    {
        return (a.x1 < b.x2) && (b.x1 < a.x2) && (a.y1 < b.y2) && (b.y1 < a.y2);
    }

    std::string
    ownerOf(const NodePtr& viewer)
    {
        ViewerInstance* instance = viewer ? viewer->isEffectViewer() : nullptr;

        return instance ? instance->getOwner() : std::string();
    }

    void
    setOwner(const NodePtr& viewer,
             const QString& name)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(viewer->getKnobByName(kViewerParamOwner));
        if (knob) {
            knob->setValue(name.toStdString());
        }
    }

    void
    copyIntKnob(const NodePtr& from,
                const NodePtr& to,
                const char* name)
    {
        KnobIntPtr source = std::dynamic_pointer_cast<KnobInt>(from->getKnobByName(name));
        KnobIntPtr target = std::dynamic_pointer_cast<KnobInt>(to->getKnobByName(name));
        if (source && target) {
            target->setValue(source->getValue());
        }
    }

    NodePtr
    claimUnownedViewer(const AppInstancePtr& app,
                       const ProjectPtr& project,
                       const NodesList& viewers,
                       const QString& name)
    {
        NodePtr claimed;
        NodePtr active = app->getActiveViewerNode();
        if (isTopLevelViewer(active, project) && ownerOf(active).empty()) {
            claimed = active;
        }
        for (NodesList::const_iterator it = viewers.begin(); !claimed && it != viewers.end(); ++it) {
            if (ownerOf(*it).empty()) {
                claimed = *it;
            }
        }
        if (claimed) {
            setOwner(claimed, name);
        }

        return claimed;
    }

    QPointF
    placementAmong(const ProjectPtr& project,
                   const NodesList& viewers,
                   const NodePtr& placed)
    {
        std::vector<RectD> viewerRects;
        for (const NodePtr& viewer : viewers) {
            if (viewer != placed) {
                viewerRects.push_back(nodeRect(*viewer));
            }
        }
        RectD graphBounds;
        bool anyNode = false;
        const NodesList nodes = project->getNodes();
        for (const NodePtr& node : nodes) {
            if (!node || !node->isActivated() || (node == placed)) {
                continue;
            }
            const RectD rect = nodeRect(*node);
            if (anyNode) {
                graphBounds.merge(rect);
            } else {
                graphBounds = rect;
                anyNode = true;
            }
        }

        return personalViewerPosition(viewerRects, graphBounds);
    }

    NodePtr
    createPersonalViewer(const AppInstancePtr& app,
                         const ProjectPtr& project,
                         const NodesList& viewers,
                         const QString& name)
    {
        const QPointF position = placementAmong(project, viewers, NodePtr());
        const NodePtr wiring = viewers.empty() ? NodePtr() : viewers.front();

        // One scope makes the creation, position, inputs and owner a single recorded creation of the
        // finished node, rather than a creation followed by edits a peer could see half applied.
        GraphEditRecorder::CreationScope creation(app.get());
        CreateNodeArgs args(PLUGINID_NATRON_VIEWER, project);
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, "Viewer_" + NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(name.toStdString()));
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, position.x(), 0);
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, position.y(), 1);
        NodePtr viewer = app->createNode(args);
        if (!viewer) {
            return NodePtr();
        }
        // Only the GUI honours the initial position.
        viewer->setPosition(position.x(), position.y());
        setOwner(viewer, name);
        if (wiring) {
            const int nInputs = std::min(wiring->getNInputs(), viewer->getNInputs());
            for (int i = 0; i < nInputs; ++i) {
                if (NodePtr source = wiring->getRealGuiInput(i)) {
                    viewer->connectInput(source, i);
                }
            }
            // After the connections, which move the active inputs.
            copyIntKnob(wiring, viewer, kViewerParamAInput);
            copyIntKnob(wiring, viewer, kViewerParamBInput);
        }

        return viewer;
    }

} // anonymous namespace

NodePtr
findPersonalViewer(const ProjectPtr& project,
                   const QString& name)
{
    const std::string owner = name.toStdString();
    const NodesList viewers = topLevelViewers(project);
    for (const NodePtr& viewer : viewers) {
        if (ownerOf(viewer) == owner) {
            return viewer;
        }
    }

    return NodePtr();
}

QPointF
personalViewerPosition(const std::vector<RectD>& viewerRects,
                       const RectD& graphBounds)
{
    if (!viewerRects.empty()) {
        const RectD* rightMost = &viewerRects.front();
        for (const RectD& rect : viewerRects) {
            if (rect.x2 > rightMost->x2) {
                rightMost = &rect;
            }
        }

        return QPointF(rightMost->x1 + rightMost->width() + kNodeSpacing, rightMost->y1);
    }
    if (graphBounds.isNull()) {
        return QPointF(0., 0.);
    }

    return QPointF(graphBounds.x1, graphBounds.y2 + kNodeSpacing);
}

NodePtr
ensurePersonalViewer(const AppInstancePtr& app,
                     const QString& name,
                     bool claimUnowned)
{
    const QString owner = name.trimmed();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (owner.isEmpty() || !project) {
        return NodePtr();
    }
    if (NodePtr found = findPersonalViewer(project, owner)) {
        return found;
    }
    UndoSuppressGuard noUndo(app);
    const NodesList viewers = topLevelViewers(project);
    if (claimUnowned) {
        if (NodePtr claimed = claimUnownedViewer(app, project, viewers, owner)) {
            return claimed;
        }
    }

    return createPersonalViewer(app, project, viewers, owner);
}

bool
placePersonalViewer(const NodePtr& viewer,
                    const QString& name,
                    QPointF* position)
{
    const QString owner = name.trimmed();
    AppInstancePtr app = viewer ? viewer->getApp() : AppInstancePtr();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (owner.isEmpty() || !project || !isTopLevelViewer(viewer, project) || (findPersonalViewer(project, owner) != viewer)) {
        return false;
    }
    const NodesList viewers = topLevelViewers(project);
    const RectD rect = nodeRect(*viewer);
    bool collides = false;
    for (NodesList::const_iterator it = viewers.begin(); !collides && it != viewers.end(); ++it) {
        collides = (*it != viewer) && overlaps(rect, nodeRect(**it));
    }
    if (!collides) {
        return false;
    }
    const QPointF placed = placementAmong(project, viewers, viewer);
    viewer->setPosition(placed.x(), placed.y());
    if (position) {
        *position = placed;
    }

    return true;
}

void
removePersonalViewer(const AppInstancePtr& app,
                     const QString& name)
{
    const std::string owner = name.trimmed().toStdString();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (owner.empty() || !project) {
        return;
    }
    UndoSuppressGuard noUndo(app);
    const NodesList viewers = topLevelViewers(project);
    for (const NodePtr& viewer : viewers) {
        if (ownerOf(viewer) == owner) {
            // Blocking, so the deletion is recorded before the host lets the name join again.
            viewer->destroyNode(true, false);
        }
    }
}

} // namespace LiveSession
NATRON_NAMESPACE_EXIT
