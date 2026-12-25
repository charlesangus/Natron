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

#include <list>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QCoreApplication>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QUndoCommand>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Anchor.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Link.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Settings.h"

#include "Gui/AnchorDialog.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/NodeGraphAnchorCycle.h"
#include "Gui/NodeGraphUndoRedo.h"
#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER

namespace {
const QColor kDefaultAnchorColor(0x6f, 0x33, 0x99);

bool
isAnchorNode(const NodeGuiPtr& node)
{
    return node && node->getNode()->getPluginID() == PLUGINID_NATRON_ANCHOR;
}

QColor
nodeColor(const NodePtr& node)
{
    double r, g, b;

    if (node->getColor(&r, &g, &b)) {
        return QColor::fromRgbF(qBound(0., r, 1.), qBound(0., g, 1.), qBound(0., b, 1.));
    }

    return QColor();
}

// The colour of the smallest Backdrop around the source, else the source's own tile colour.
QColor
defaultAnchorColor(const NodePtr& source)
{
    const NodePtr backdrop = Anchor::smallestBackdropContaining(source);
    QColor color = backdrop ? nodeColor(backdrop) : QColor();

    if (!color.isValid()) {
        color = nodeColor(source);
    }

    return color.isValid() ? color : kDefaultAnchorColor;
}

void
applyColor(const NodePtr& node,
           const QColor& color)
{
    node->setColor(color.redF(), color.greenF(), color.blueF());
}

// Creates a node of pluginID fed by source, with no undo command of its own, so a command can
// push everything it made as one step. Returns null, leaving nothing behind, when it cannot be
// connected.
NodeGuiPtr
createConnectedNode(NodeGraph* graph,
                    const std::string& pluginID,
                    const std::string& initialName,
                    const NodeGuiPtr& source)
{
    CreateNodeArgs args(pluginID, graph->getGroup());

    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    if (!initialName.empty()) {
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, initialName);
    }

    const NodePtr node = graph->getGui()->getApp()->createNode(args);
    if (!node) {
        return NodeGuiPtr();
    }
    const NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui());
    if (!gui || !NodeCollection::connectNodes(0, source->getNode(), node)) {
        node->destroyNode(false, false);

        return NodeGuiPtr();
    }

    return gui;
}

// The top-left of a node of size below parent, one node-height further down, horizontally
// centred on the parent or, with toTheRight, starting at its centre.
QPointF
positionBelow(const NodeGuiPtr& parent,
              const NodeGuiPtr& node,
              bool toTheRight)
{
    const QPointF parentPos = parent->getPos_mt_safe();
    const QSize parentSize = parent->getSize();
    const QSize size = node->getSize();
    const double centerX = parentPos.x() + parentSize.width() / 2.;
    const double x = toTheRight ? centerX : centerX - size.width() / 2.;

    return QPointF(x, parentPos.y() + parentSize.height() + size.height());
}

void
place(const NodeGuiPtr& parent,
      const NodeGuiPtr& node,
      bool toTheRight)
{
    const QPointF pos = positionBelow(parent, node, toTheRight);

    node->refreshPosition(pos.x(), pos.y(), true);
}

// One undo step for a rename and a recolour of an anchor, whose links follow on their own.
class AnchorEditCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(AnchorEditCommand)

public:
    AnchorEditCommand(const NodeGuiPtr& node,
                      const QString& oldName,
                      const QString& newName,
                      const QColor& oldColor,
                      const QColor& newColor)
        : QUndoCommand()
        , _node(node)
        , _oldName(oldName)
        , _newName(newName)
        , _oldColor(oldColor)
        , _newColor(newColor)
    {
        setText(tr("Edit anchor"));
    }

    virtual void undo() OVERRIDE FINAL
    {
        // Before the rename back, which the adopted links would otherwise follow.
        for (const Adopted& adopted : _adopted) {
            const NodePtr link = adopted.link.lock();
            Link* effect = link ? dynamic_cast<Link*>(link->getEffectInstance().get()) : nullptr;
            if (effect) {
                effect->restoreOrphan(adopted.state);
            }
        }
        _adopted.clear();
        apply(_oldName, _oldColor);
    }

    virtual void redo() OVERRIDE FINAL
    {
        const NodeGuiPtr node = _node.lock();
        const NodeCollectionPtr group = node ? node->getNode()->getGroup() : NodeCollectionPtr();
        std::list<std::pair<NodeWPtr, Link::OrphanState>> orphans;

        // The rename may adopt orphaned links, which the undo must make orphans again.
        if (group) {
            const NodesList nodes = group->getNodes();
            for (const NodePtr& candidate : nodes) {
                Link* link = dynamic_cast<Link*>(candidate->getEffectInstance().get());
                if (link && !link->isLocal() && candidate->isActivated() && !candidate->getRealInput(0)) {
                    orphans.push_back(std::make_pair(NodeWPtr(candidate), link->getOrphanState()));
                }
            }
        }
        apply(_newName, _newColor);
        _adopted.clear();
        for (const std::pair<NodeWPtr, Link::OrphanState>& orphan : orphans) {
            const NodePtr link = orphan.first.lock();
            if (node && link && (link->getRealInput(0) == node->getNode())) {
                _adopted.push_back(Adopted { orphan.first, orphan.second });
            }
        }
    }

private:
    struct Adopted {
        NodeWPtr link;
        Link::OrphanState state;
    };

    void apply(const QString& name,
               const QColor& color)
    {
        const NodeGuiPtr node = _node.lock();

        if (!node) {
            setObsolete(true);

            return;
        }
        if (QString::fromStdString(node->getNode()->getLabel_mt_safe()) != name) {
            node->setName(name);
        }
        if (nodeColor(node->getNode()) != color) {
            applyColor(node->getNode(), color);
        }
    }

    NodeGuiWPtr _node;
    QString _oldName, _newName;
    QColor _oldColor, _newColor;
    std::list<Adopted> _adopted;
};

AnchorDialog::NameValidator
nameValidator(const NodeCollectionPtr& group,
              const NodePtr& anchor)
{
    const std::weak_ptr<NodeCollection> weakGroup = group;

    return [weakGroup, anchor](const QString& name) {
        const NodeCollectionPtr group = weakGroup.lock();
        std::string checked;

        if (!group) {
            return QString();
        }
        try {
            group->checkNodeName(anchor.get(), name.toStdString(), false, true, &checked);
        } catch (const std::exception& e) {
            return QString::fromUtf8(e.what());
        }

        return QString();
    };
}

bool
isLinkNode(const NodeGuiPtr& node)
{
    return node && node->getNode()->getPluginID() == PLUGINID_NATRON_LINK;
}

// The rectangle of the node and everything upstream of it, in its group, that has a node graph item.
QRectF
upstreamBounds(const NodePtr& start)
{
    QRectF bounds;
    std::unordered_set<const Node*> visited;
    std::vector<NodePtr> pending(1, start);

    while (!pending.empty()) {
        const NodePtr node = pending.back();
        pending.pop_back();
        if (!node || !visited.insert(node.get()).second) {
            continue;
        }
        const NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui());
        if (gui && gui->isVisible()) {
            bounds = bounds.isNull() ? NodeGraph::nodeSceneRect(*gui) : bounds.united(NodeGraph::nodeSceneRect(*gui));
        }
        // A Link's input is another anchor's tree elsewhere in the graph; the visible tree ends at the Link tile.
        const std::string pluginID = node->getPluginID();
        if ((node != start) && ((pluginID == PLUGINID_NATRON_LINK) || (pluginID == PLUGINID_NATRON_LOCALLINK) || (pluginID == PLUGINID_NATRON_ANCHOR))) {
            continue;
        }
        const int nInputs = node->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            pending.push_back(node->getRealInput(i));
        }
    }

    return bounds;
}

void
showDialog(AnchorDialog* dialog)
{
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}
} // anonymous namespace

void
NodeGraph::createAnchor()
{
    const QString title = tr("Create Anchor");
    const NodesGuiList& selection = getSelectedNodes();

    if ((selection.size() != 1) || selection.front()->getNode()->isBackdropNode()) {
        Notifications::error(title.toStdString(), tr("You must select exactly 1 node to create an anchor on.").toStdString());

        return;
    }
    const NodeGuiPtr node = selection.front();
    const NodeGuiWPtr weakNode = node;
    const NodeCollectionPtr group = getGroup();

    if (isAnchorNode(node)) {
        const QString oldName = QString::fromStdString(node->getNode()->getLabel_mt_safe());
        const QColor oldColor = nodeColor(node->getNode());
        AnchorDialog* dialog = new AnchorDialog(tr("Edit Anchor"), oldName, oldColor.isValid() ? oldColor : kDefaultAnchorColor,
                                                nameValidator(group, node->getNode()), this);

        QObject::connect(dialog, &QDialog::accepted, this, [this, dialog, weakNode, group, oldName, oldColor]() {
            const NodeGuiPtr anchor = weakNode.lock();

            if (!anchor || !anchor->getNode()->isActivated()) {
                return;
            }
            std::string checked;
            try {
                group->checkNodeName(anchor->getNode().get(), dialog->getName().toStdString(), false, true, &checked);
            } catch (const std::exception&) {
                return;
            }
            const QString newName = QString::fromStdString(checked);
            const QColor newColor = dialog->getColor();

            if ((newName != oldName) || (newColor != oldColor)) {
                pushUndoCommand(new AnchorEditCommand(anchor, oldName, newName, oldColor, newColor), NodesGuiList(1, anchor));
            }
        });
        showDialog(dialog);

        return;
    }

    AnchorDialog* dialog = new AnchorDialog(title, QString::fromStdString(Anchor::suggestName(node->getNode())),
                                            defaultAnchorColor(node->getNode()), nameValidator(group, NodePtr()), this);

    QObject::connect(dialog, &QDialog::accepted, this, [this, dialog, weakNode, group, title]() {
        const NodeGuiPtr source = weakNode.lock();

        if (!source || !source->getNode()->isActivated()) {
            return;
        }
        std::string checked;
        try {
            group->checkNodeName(nullptr, dialog->getName().toStdString(), false, true, &checked);
        } catch (const std::exception&) {
            return;
        }
        const NodeGuiPtr anchor = createConnectedNode(this, PLUGINID_NATRON_ANCHOR, checked, source);
        if (!anchor) {
            Notifications::error(title.toStdString(), tr("The anchor could not be created.").toStdString());

            return;
        }
        applyColor(anchor->getNode(), dialog->getColor());
        place(source, anchor, false);

        NodesGuiList created(1, anchor);
        if (appPTR->getCurrentSettings()->isCreateLinkWithAnchorEnabled()) {
            const NodeGuiPtr link = createConnectedNode(this, PLUGINID_NATRON_LINK, std::string(), anchor);
            if (link) {
                place(anchor, link, false);
                created.push_back(link);
            }
        }
        pushUndoCommand(new AddMultipleNodesCommand(this, created), created);
        clearSelection();
        selectNode(anchor, false);
    });
    showDialog(dialog);
}

void
NodeGraph::createAnchorLink()
{
    const QString title = tr("Create Link");
    const NodesGuiList& selection = getSelectedNodes();

    if ((selection.size() != 1) || !isAnchorNode(selection.front())) {
        Notifications::error(title.toStdString(), tr("You must select exactly 1 anchor to create a link to.").toStdString());

        return;
    }
    const NodeGuiPtr anchor = selection.front();
    const NodeGuiPtr link = createConnectedNode(this, PLUGINID_NATRON_LINK, std::string(), anchor);

    if (!link) {
        Notifications::error(title.toStdString(), tr("The link could not be created.").toStdString());

        return;
    }
    place(anchor, link, true);
    pushUndoCommand(new AddMultipleNodesCommand(this, link), NodesGuiList(1, link));
    clearSelection();
    selectNode(link, false);
}

void
NodeGraph::createLinkToAnchor(const NodeGuiPtr& anchor,
                              const QPointF& scenePos)
{
    const QString title = tr("Link To Anchor");

    if (!isAnchorNode(anchor)) {
        return;
    }
    const NodeGuiPtr link = createConnectedNode(this, PLUGINID_NATRON_LINK, std::string(), anchor);

    if (!link) {
        Notifications::error(title.toStdString(), tr("The link could not be created.").toStdString());

        return;
    }
    const QSize size = link->getSize();

    link->refreshPosition(scenePos.x() - size.width() / 2., scenePos.y() - size.height() / 2., true);
    pushUndoCommand(new AddMultipleNodesCommand(this, link), NodesGuiList(1, link));
    clearSelection();
    selectNode(link, false);
}

void
NodeGraph::createLocalLink()
{
    const QString title = tr("Create Local Link");
    const NodesGuiList& selection = getSelectedNodes();

    if ((selection.size() != 1) || selection.front()->getNode()->isBackdropNode()) {
        Notifications::error(title.toStdString(), tr("You must select exactly 1 node to create a local link to.").toStdString());

        return;
    }
    const NodeGuiPtr source = selection.front();
    const NodeGuiPtr link = createConnectedNode(this, PLUGINID_NATRON_LOCALLINK, std::string(), source);

    if (!link) {
        Notifications::error(title.toStdString(), tr("The local link could not be created.").toStdString());

        return;
    }
    place(source, link, true);
    pushUndoCommand(new AddMultipleNodesCommand(this, link), NodesGuiList(1, link));
    clearSelection();
    selectNode(link, false);
}

void
NodeGraph::jumpToNode(const NodeGuiPtr& node)
{
    if (!node) {
        return;
    }
    const NodePtr effectNode = node->getNode();
    bool centerOnly = true;

    if (isAnchorNode(node)) {
        KnobBoolPtr only = std::dynamic_pointer_cast<KnobBool>(effectNode->getKnobByName(kAnchorParamJumpToAnchorOnly));
        centerOnly = only && only->getValue();
    }

    pushViewHistory();
    if (centerOnly) {
        setTransform(QTransform());
        centerOn(nodeSceneRect(*node).center());
    } else {
        QRectF bounds = upstreamBounds(effectNode);
        const QRectF limit = sceneRect();

        // A scene rect that does not reach the node would leave nothing to fit.
        if (limit.intersects(bounds)) {
            bounds = bounds.intersected(limit);
        }
        fitSceneRect(bounds);
    }
    refreshDetailLevel();
    refreshOverlays();
    clearSelection();
    selectNode(node, false);
}

void
NodeGraph::jumpToAnchor()
{
    const NodesGuiList& selection = getSelectedNodes();

    if ((selection.size() != 1) || !isLinkNode(selection.front())) {
        Notifications::error(tr("Jump To Anchor").toStdString(), tr("You must select exactly 1 link to jump to its anchor.").toStdString());

        return;
    }
    const NodePtr source = selection.front()->getNode()->getRealInput(0);
    const NodeGuiPtr anchor = source ? std::dynamic_pointer_cast<NodeGui>(source->getNodeGui()) : NodeGuiPtr();

    if (!anchor || !isAnchorNode(anchor)) {
        Notifications::error(tr("Jump To Anchor").toStdString(), tr("The link has no anchor.").toStdString());

        return;
    }
    jumpToNode(anchor);
}

void
NodeGraph::cycleAnchorLinks()
{
    const QString title = tr("Cycle Anchor Links");
    const NodesGuiList& selection = getSelectedNodes();

    if ((selection.size() != 1) || !(isAnchorNode(selection.front()) || isLinkNode(selection.front()))) {
        Notifications::error(title.toStdString(), tr("You must select exactly 1 anchor or link.").toStdString());

        return;
    }
    const NodeGuiPtr selected = selection.front();
    NodePtr anchorNode = selected->getNode();

    if (isLinkNode(selected)) {
        anchorNode = anchorNode->getRealInput(0);
    }
    if (!anchorNode || (anchorNode->getPluginID() != PLUGINID_NATRON_ANCHOR)) {
        Notifications::error(title.toStdString(), tr("The link has no anchor.").toStdString());

        return;
    }

    std::vector<NodeGuiPtr> links;
    std::vector<AnchorCyclePoint> points;
    const NodesList nodes = getGroup()->getNodes();

    for (const NodePtr& candidate : nodes) {
        if (!candidate->isActivated() || (candidate->getPluginID() != PLUGINID_NATRON_LINK) || (candidate->getRealInput(0) != anchorNode)) {
            continue;
        }
        const NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>(candidate->getNodeGui());
        if (gui) {
            const QPointF pos = nodeSceneRect(*gui).topLeft();
            AnchorCyclePoint point;
            point.x = pos.x();
            point.y = pos.y();
            links.push_back(gui);
            points.push_back(point);
        }
    }

    if (links.empty()) {
        return;
    }
    const std::vector<std::size_t> order = anchorCycleOrder(points);
    std::vector<NodeGuiPtr> stops(1, std::dynamic_pointer_cast<NodeGui>(anchorNode->getNodeGui()));
    for (std::size_t index : order) {
        stops.push_back(links[index]);
    }

    std::size_t current = 0;
    for (std::size_t i = 0; i < stops.size(); ++i) {
        if (stops[i] == selected) {
            current = i;
            break;
        }
    }
    jumpToNode(stops[anchorCycleNext(current, stops.size())]);
}

NATRON_NAMESPACE_EXIT
