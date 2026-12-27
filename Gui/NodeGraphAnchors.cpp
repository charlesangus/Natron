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
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAction>
#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDialog>
#include <QHBoxLayout>
#include <QMenu>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QStringList>
#include <QTextDocument>
#include <QUndoCommand>
#include <QVBoxLayout>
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
#include "Gui/DialogButtonBox.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/KnobGuiString.h"
#include "Gui/Label.h"
#include "Gui/LineEdit.h"
#include "Gui/NodeGraphAnchorCycle.h"
#include "Gui/NodeGraphUndoRedo.h"
#include "Gui/NodeGui.h"
#include "Gui/TabMenuBridge.h"

NATRON_NAMESPACE_ENTER

namespace {
const QColor kDefaultAnchorColor(0x6f, 0x33, 0x99);

bool
isAnchorNode(const NodeGuiPtr& node)
{
    return node && Anchor::isAnchor(node->getNode());
}

bool
isDotAnchorNode(const NodeGuiPtr& node)
{
    return node && Anchor::isDotAnchor(node->getNode());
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

// The anchor is not made yet, so its rectangle is the one place() will give it: centred under the
// source, a node height below it.
NodePtr
newAnchorBackdrop(const NodeGuiPtr& source)
{
    const NodePtr sourceNode = source->getNode();
    const QPointF pos = source->getPos_mt_safe();
    const QSize size = source->getSize();
    const double anchorHeight = TO_DPIY(NODE_HEIGHT);
    const double centreX = pos.x() + size.width() / 2.;
    const double centreY = pos.y() + size.height() + anchorHeight * 1.5;
    const NodePtr backdrop = Anchor::smallestBackdropContainingPoint(sourceNode->getGroup(), centreX, centreY, sourceNode);

    return backdrop ? backdrop : Anchor::smallestBackdropContaining(sourceNode);
}

QColor
defaultAnchorColor(const NodeGuiPtr& source,
                   const NodePtr& backdrop)
{
    const NodePtr sourceNode = source->getNode();
    QColor color = backdrop ? nodeColor(backdrop) : QColor();

    if (!color.isValid()) {
        color = nodeColor(sourceNode);
    }

    return color.isValid() ? color : kDefaultAnchorColor;
}

// Both Backdrop texts are rich-text knobs that the graph renders as HTML with newlines as breaks,
// so the plain text a user sees comes from rendering it the same way.
QString
firstDisplayedLine(const Node& node,
                   const char* knobName)
{
    KnobString* knob = dynamic_cast<KnobString*>(node.getKnobByName(knobName).get());
    if (!knob) {
        return QString();
    }
    QString html = QString::fromUtf8(knob->getValue().c_str());
    html.replace(QString::fromUtf8("\n"), QString::fromUtf8("<br>"));
    QTextDocument document;
    document.setHtml(html);
    const QStringList lines = document.toPlainText().split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty()) {
            return trimmed;
        }
    }

    return QString();
}

// A deleted node is only deactivated and stays alive in the undo stack, so a live weak pointer is
// not enough.
NodeGuiPtr
liveNodeIn(const NodeGuiWPtr& weak,
           const NodeCollectionPtr& group)
{
    const NodeGuiPtr gui = weak.lock();
    const NodePtr node = gui ? gui->getNode() : NodePtr();

    if (!node || !node->isActivated() || (node->getGroup() != group)) {
        return NodeGuiPtr();
    }

    return gui;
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
        _adoptions.restoreOrphans();
        apply(_oldName, _oldColor);
    }

    virtual void redo() OVERRIDE FINAL
    {
        const NodeGuiPtr node = _node.lock();
        const NodePtr anchor = node ? node->getNode() : NodePtr();

        _adoptions.recordOrphans(anchor);
        apply(_newName, _newColor);
        _adoptions.keepAdoptedBy(anchor);
    }

private:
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
    LinkAdoptions _adoptions;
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
        if ((node != start) && ((pluginID == PLUGINID_NATRON_LINK) || (pluginID == PLUGINID_NATRON_LOCALLINK) || Anchor::isAnchor(node))) {
            continue;
        }
        const int nInputs = node->getNInputs();
        for (int i = 0; i < nInputs; ++i) {
            pending.push_back(node->getRealInput(i));
        }
    }

    return bounds;
}

// Adds to parent the commands that move every input fed by from onto to. They rewire locked
// inputs too: a Link or Local Link downstream follows the node standing in for its old source.
void
rewireOutputs(NodeGraph* graph,
              const NodeGuiPtr& from,
              const NodeGuiPtr& to,
              QUndoCommand* parent,
              NodesGuiList* touched)
{
    const NodePtr fromNode = from->getNode();
    // An output fed by from on several inputs is listed once per input.
    std::set<NodePtr> rewired;
    const NodesWList outputs = fromNode->getGuiOutputs();

    for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
        const NodePtr output = it->lock();
        const NodeGuiPtr outputGui = output ? std::dynamic_pointer_cast<NodeGui>(output->getNodeGui()) : NodeGuiPtr();
        if (!outputGui || !rewired.insert(output).second) {
            continue;
        }
        const int inputCount = output->getNInputs();
        for (int i = 0; i < inputCount; ++i) {
            if (output->getRealInput(i) == fromNode) {
                new ConnectCommand(graph, outputGui, i, from, to, parent);
            }
        }
        touched->push_back(outputGui);
    }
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

bool
NodeGraph::isLockedInput(const NodeGuiPtr& node,
                         int inputNb)
{
    NodePtr internal = node ? node->getNode() : NodePtr();

    return internal && internal->isInputLocked(inputNb);
}

bool
NodeGraph::refuseLockedInput(const NodeGuiPtr& node,
                             int inputNb)
{
    if (!isLockedInput(node, inputNb)) {
        return false;
    }
    const bool isLink = (node->getNode()->getPluginID() == PLUGINID_NATRON_LINK);
    Notifications::warning(tr("Locked input").toStdString(),
                           (isLink ? tr("%1 follows its anchor. Rename or recreate the anchor to change what it shows.")
                                   : tr("%1 follows its source. Create a new Local Link to show another node."))
                               .arg(QString::fromUtf8(node->getNode()->getLabel().c_str()))
                               .toStdString());

    return true;
}

void
NodeGraph::editAnchor(const NodeGuiPtr& node)
{
    if (!isAnchorNode(node)) {
        return;
    }
    if (isDotAnchorNode(node)) {
        promptLabel(node, eLabelSizeKeep);

        return;
    }
    const NodeGuiWPtr weakNode = node;
    const NodeCollectionPtr group = getGroup();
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
}

void
NodeGraph::anchorShortcut()
{
    const NodesGuiList& selection = getSelectedNodes();

    if (selection.empty()) {
        linkToAnchor();
    } else if ((selection.size() == 1) && isAnchorNode(selection.front())) {
        editAnchor(selection.front());
    } else if ((selection.size() == 1) && selection.front()->getNode()->isBackdropNode()) {
        Notifications::warning(tr("Anchor").toStdString(), tr("A Backdrop cannot be anchored; select the node to anchor.").toStdString());
    } else {
        createAnchor();
    }
}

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
        editAnchor(node);

        return;
    }

    const NodePtr backdrop = newAnchorBackdrop(node);
    AnchorDialog* dialog = new AnchorDialog(title, QString::fromStdString(Anchor::suggestName(node->getNode(), backdrop)),
                                            defaultAnchorColor(node, backdrop), nameValidator(group, NodePtr()), this);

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
NodeGraph::popAnchorMenu(bool findMode,
                         const QPoint& globalPos)
{
    Gui* gui = getGui();
    if (!gui) {
        return;
    }
    const QString title = findMode ? tr("Find Anchor") : tr("Link To Anchor");
    const QPointF scenePos = mapToScene(mapFromGlobal(globalPos));
    const NodeCollectionPtr group = getGroup();
    const QString menuName = QString::fromUtf8(kAnchorMenuObjectName);
    QMenu* menu = gui->findChild<QMenu*>(menuName, Qt::FindDirectChildrenOnly);

    if (menu) {
        menu->clear();
    } else {
        menu = new QMenu(gui);
        menu->setObjectName(menuName);
    }

    int count = 0;
    const NodesGuiList nodes = getAllActiveNodes_mt_safe();
    for (const NodeGuiPtr& nodeGui : nodes) {
        const NodePtr node = nodeGui->getNode();
        QString label;
        QString itemGroup;
        QColor color;

        if (Anchor::isAnchor(node)) {
            label = QString::fromUtf8(Anchor::anchorName(node).c_str());
            itemGroup = QString::fromUtf8("Anchors");
            color = nodeColor(node);
            if (!color.isValid()) {
                color = kDefaultAnchorColor;
            }
        } else if (findMode && node->isBackdropNode()) {
            // A Backdrop paints two texts: its body "Label" and, beside its name, the Node tab's
            // "Name label". Either one is what a user reads on the frame.
            label = firstDisplayedLine(*node, "Label");
            if (label.isEmpty()) {
                label = firstDisplayedLine(*node, kUserLabelKnobName);
            }
            itemGroup = QString::fromUtf8("Backdrops");
            color = nodeColor(node);
        }
        if (label.isEmpty()) {
            continue;
        }
        QString text = label;
        text.replace(QLatin1Char('&'), QString::fromUtf8("&&"));
        QAction* action = new QAction(text, menu);
        menu->addAction(action);
        action->setProperty(kAnchorMenuGroupProperty, itemGroup);
        if (color.isValid()) {
            action->setProperty(kAnchorMenuColorProperty, color.name());
        }
        const NodeGuiWPtr weak = nodeGui;
        QObject::connect(action, &QAction::triggered, this, [this, weak, group, findMode, scenePos, title]() {
            const NodeGuiPtr target = liveNodeIn(weak, group);
            if (!target) {
                Notifications::warning(title.toStdString(), tr("The node chosen is gone.").toStdString());

                return;
            }
            if (findMode) {
                jumpToNode(target);
            } else {
                createLinkToAnchor(target, scenePos);
            }
        });
        ++count;
    }

    if (count == 0) {
        Notifications::warning(title.toStdString(), (findMode ? tr("This graph has no anchor or labelled Backdrop.") : tr("This graph has no anchor.")).toStdString());

        return;
    }
    if (!TabMenuBridge::launchAnchors(this, findMode)) {
        Notifications::error(title.toStdString(), tr("The anchor menu could not be opened.").toStdString());
    }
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

bool
NodeGraph::replaceDotByLink(const NodeGuiPtr& dot,
                            QUndoCommand* parent,
                            NodesGuiList* touched)
{
    const NodePtr dotNode = dot->getNode();
    const NodePtr sourceNode = dotNode ? dotNode->getRealInput(0) : NodePtr();
    const NodeGuiPtr source = sourceNode ? std::dynamic_pointer_cast<NodeGui>(sourceNode->getNodeGui()) : NodeGuiPtr();

    if (!source) {
        return false;
    }
    const std::string pluginID = isAnchorNode(source) ? PLUGINID_NATRON_LINK : PLUGINID_NATRON_LOCALLINK;
    const NodeGuiPtr link = createConnectedNode(this, pluginID, std::string(), source);

    if (!link) {
        Notifications::error(tr("Hide Inputs").toStdString(),
                             tr("%1 could not be replaced by a link.").arg(QString::fromUtf8(dotNode->getLabel().c_str())).toStdString());

        return false;
    }
    const QPointF dotPos = dot->getPos_mt_safe();
    const QSize dotSize = dot->getSize();
    const QSize linkSize = link->getSize();

    link->refreshPosition(dotPos.x() + (dotSize.width() - linkSize.width()) / 2.,
                          dotPos.y() + (dotSize.height() - linkSize.height()) / 2., true);
    new AddMultipleNodesCommand(this, link, parent);
    touched->push_back(dot);
    touched->push_back(link);
    touched->push_back(source);

    rewireOutputs(this, dot, link, parent, touched);
    new RemoveMultipleNodesCommand(this, NodesGuiList(1, dot), parent);

    return true;
}

bool
NodeGraph::replaceLinkByDot(const NodeGuiPtr& link,
                            QUndoCommand* parent,
                            NodesGuiList* touched)
{
    const NodePtr linkNode = link->getNode();
    const NodePtr sourceNode = linkNode ? linkNode->getRealInput(0) : NodePtr();
    const NodeGuiPtr source = sourceNode ? std::dynamic_pointer_cast<NodeGui>(sourceNode->getNodeGui()) : NodeGuiPtr();
    NodeGuiPtr dot;

    if (source) {
        dot = createConnectedNode(this, PLUGINID_NATRON_DOT, std::string(), source);
    } else {
        CreateNodeArgs args(PLUGINID_NATRON_DOT, getGroup());
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        const NodePtr node = getGui()->getApp()->createNode(args);
        dot = node ? std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()) : NodeGuiPtr();
    }
    if (!dot) {
        Notifications::error(tr("Hide Inputs").toStdString(),
                             tr("%1 could not be replaced by a Dot.").arg(QString::fromUtf8(linkNode->getLabel().c_str())).toStdString());

        return false;
    }
    const QPointF linkPos = link->getPos_mt_safe();
    const QSize linkSize = link->getSize();
    const QSize dotSize = dot->getSize();

    dot->refreshPosition(linkPos.x() + (linkSize.width() - dotSize.width()) / 2.,
                         linkPos.y() + (linkSize.height() - dotSize.height()) / 2., true);
    new AddMultipleNodesCommand(this, dot, parent);
    touched->push_back(link);
    touched->push_back(dot);
    if (source) {
        touched->push_back(source);
    }
    rewireOutputs(this, link, dot, parent, touched);
    new RemoveMultipleNodesCommand(this, NodesGuiList(1, link), parent);

    return true;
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
    if (!Anchor::isAnchor(anchorNode)) {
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

namespace {
const int kDotLabelSizeLarge = 111;
const int kDotLabelSizeMedium = 66;
const int kDotLabelSizeSmall = 33;
const int kNodeLabelSizeLarge = 33;

struct LabelState {
    std::string label;
    bool dotAnchor = false;
    QColor color;

    bool operator==(const LabelState& other) const
    {
        return (label == other.label) && (dotAnchor == other.dotAnchor) && (color == other.color);
    }
};

// A Backdrop shows its body text, not the name label the Node tab holds for every node.
const char*
labelKnobName(const NodePtr& node)
{
    return node->isBackdropNode() ? "Label" : kUserLabelKnobName;
}

KnobStringPtr
labelKnob(const NodePtr& node)
{
    return std::dynamic_pointer_cast<KnobString>(node->getKnobByName(labelKnobName(node)));
}

QString
customHtmlBlock(const QString& label)
{
    const QString startTag = QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_START);
    const QString endTag = QString::fromUtf8(NATRON_CUSTOM_HTML_TAG_END);
    const int start = label.indexOf(startTag);
    const int end = (start == -1) ? -1 : label.indexOf(endTag, start);

    if (end == -1) {
        return QString();
    }

    return label.mid(start, end + endTag.size() - start);
}

QString
plainLabelText(const QString& label)
{
    return QString::fromUtf8(Anchor::plainText(KnobGuiString::removeNatronHtmlTag(label).toStdString()).c_str());
}

// The label text plain in the font of current, at fontSize, or at current's size when fontSize
// is 0. Natron's own data in current is kept.
QString
composeLabel(const QString& current,
             const QString& plain,
             int fontSize)
{
    int currentSize = 0;
    QString colorName, family;
    const bool tagged = KnobGuiString::parseFontTagAttributes(current, &currentSize, &colorName, &family);
    const QString body = plain.toHtmlEscaped() + customHtmlBlock(current);

    if ((fontSize == 0) && (!tagged || (currentSize <= 0))) {
        return body;
    }
    if (fontSize == 0) {
        fontSize = currentSize;
    }
    if (family.isEmpty()) {
        family = QApplication::font().family();
    }
    const QColor color = (colorName.isEmpty() || KnobGuiString::isAutomaticLabelFontColorName(colorName)) ? QColor() : QColor(colorName);

    return KnobGuiString::decorateTextWithFontTag(family, fontSize, color, body);
}

LabelState
labelStateOf(const NodePtr& node)
{
    LabelState state;
    KnobStringPtr knob = labelKnob(node);

    state.label = knob ? knob->getValue() : std::string();
    state.dotAnchor = Anchor::isDotAnchor(node);
    state.color = nodeColor(node);
    if (!node->hasUserColor()) {
        state.color = QColor();
    }

    return state;
}

void
orphanLinksFedBy(const NodeGuiPtr& dot)
{
    const NodePtr dotNode = dot ? dot->getNode() : NodePtr();

    if (!dotNode) {
        return;
    }
    const NodesWList outputs = dotNode->getGuiOutputs();
    for (NodesWList::const_iterator it = outputs.begin(); it != outputs.end(); ++it) {
        const NodePtr output = it->lock();
        Link* link = output ? dynamic_cast<Link*>(output->getEffectInstance().get()) : nullptr;
        if (link && !link->isLocal() && (output->getRealInput(0) == dotNode)) {
            link->restoreOrphan(link->getOrphanState());
        }
    }
}

class LabelCommand
    : public QUndoCommand {
    Q_DECLARE_TR_FUNCTIONS(LabelCommand)

public:
    LabelCommand(const NodeGuiPtr& node,
                 const LabelState& before,
                 const LabelState& after,
                 QUndoCommand* parent = nullptr)
        : QUndoCommand(parent)
        , _node(node)
        , _before(before)
        , _after(after)
    {
        setText(tr("Label"));
    }

    virtual void undo() OVERRIDE FINAL
    {
        // Before the label goes back, which the adopted links would otherwise follow.
        _adoptions.restoreOrphans();
        if (_after.dotAnchor && !_before.dotAnchor) {
            // Links can reach the dot anchor outside this command (a panel edit of its label adopts
            // orphans), and a plain Dot must feed none; redo's promotion adopts them back.
            orphanLinksFedBy(_node.lock());
        }
        apply(_before);
    }

    virtual void redo() OVERRIDE FINAL
    {
        const NodeGuiPtr node = _node.lock();
        const NodePtr effectNode = node ? node->getNode() : NodePtr();

        _adoptions.recordOrphans(effectNode);
        apply(_after);
        _adoptions.keepAdoptedBy(effectNode);
    }

private:
    void apply(const LabelState& state)
    {
        const NodeGuiPtr node = _node.lock();
        const NodePtr effectNode = node ? node->getNode() : NodePtr();

        if (!effectNode) {
            setObsolete(true);

            return;
        }
        KnobStringPtr label = labelKnob(effectNode);
        if (label && (label->getValue() != state.label)) {
            label->setValue(state.label);
        }
        if (state.color.isValid()) {
            if (nodeColor(effectNode) != state.color) {
                applyColor(effectNode, state.color);
            }
        } else if (effectNode->hasUserColor()) {
            effectNode->resetColor();
        }
        // Last, so the links a promotion adopts take the label and colour it ends with.
        KnobBoolPtr flag = std::dynamic_pointer_cast<KnobBool>(effectNode->getKnobByName(kDotParamDotAnchor));
        if (flag && (flag->getValue() != state.dotAnchor)) {
            flag->setValue(state.dotAnchor);
        }
    }

    NodeGuiWPtr _node;
    LabelState _before, _after;
    LinkAdoptions _adoptions;
};

int
labelFontSize(bool isDot,
              NodeGraph::LabelSizeEnum size)
{
    switch (size) {
    case NodeGraph::eLabelSizeLarge:
        return isDot ? kDotLabelSizeLarge : kNodeLabelSizeLarge;
    case NodeGraph::eLabelSizeMedium:
        return isDot ? kDotLabelSizeMedium : 0;
    case NodeGraph::eLabelSizeSmall:
        return isDot ? kDotLabelSizeSmall : 0;
    case NodeGraph::eLabelSizeKeep:
    case NodeGraph::eLabelSizeAppend:
        break;
    }

    return 0;
}

// Creates a Dot centred on scenePos, labelled and made a dot anchor, as one undo step. Nothing is
// made when the text is empty, as an unnamed anchor has nothing to show.
void
createLabelledDot(NodeGraph* graph,
                  const QString& text,
                  NodeGraph::LabelSizeEnum size,
                  const QPointF& scenePos)
{
    if (text.trimmed().isEmpty()) {
        return;
    }
    CreateNodeArgs args(PLUGINID_NATRON_DOT, graph->getGroup());

    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    const NodePtr node = graph->getGui()->getApp()->createNode(args);
    const NodeGuiPtr dot = node ? std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()) : NodeGuiPtr();

    if (!dot) {
        Notifications::error(QCoreApplication::translate("NodeGraph", "Label").toStdString(),
                             QCoreApplication::translate("NodeGraph", "The Dot could not be created.").toStdString());

        return;
    }
    const QSize dotSize = dot->getSize();

    dot->refreshPosition(scenePos.x() - dotSize.width() / 2., scenePos.y() - dotSize.height() / 2., true);

    const LabelState before = labelStateOf(node);
    LabelState after = before;

    after.label = composeLabel(QString::fromUtf8(before.label.c_str()), text, labelFontSize(true, size)).toStdString();
    after.dotAnchor = true;
    after.color = kDefaultAnchorColor;

    QUndoCommand* step = new QUndoCommand(QCoreApplication::translate("NodeGraph", "Label"));
    new AddMultipleNodesCommand(graph, dot, step);
    new LabelCommand(dot, before, after, step);
    graph->pushUndoCommand(step, NodesGuiList(1, dot));
    graph->clearSelection();
    graph->selectNode(dot, false);
}
} // anonymous namespace

void
NodeGraph::promptLabel(const NodeGuiPtr& node,
                       LabelSizeEnum size,
                       bool newDot,
                       const QPointF& scenePos)
{
    const NodePtr effectNode = node ? node->getNode() : NodePtr();
    KnobStringPtr knob = effectNode ? labelKnob(effectNode) : KnobStringPtr();

    if (!newDot && !knob) {
        return;
    }
    const bool append = (size == eLabelSizeAppend);
    const QString title = append ? tr("Append To Label") : tr("Label");
    const QString currentPlain = knob ? plainLabelText(QString::fromUtf8(knob->getValue().c_str())) : QString();
    QDialog* dialog = new QDialog(this);

    dialog->setWindowTitle(title);
    dialog->setWindowFlags(Qt::Dialog);
    QVBoxLayout* mainLayout = new QVBoxLayout(dialog);
    QHBoxLayout* fieldLayout = new QHBoxLayout();
    fieldLayout->addWidget(new Label(append ? tr("Append to label:") : tr("Label:"), dialog));
    LineEdit* field = new LineEdit(dialog);
    field->setText(append ? QString() : currentPlain);
    field->selectAll();
    fieldLayout->addWidget(field);
    mainLayout->addLayout(fieldLayout);
    DialogButtonBox* buttons = new DialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, Qt::Horizontal, dialog);
    QObject::connect(buttons, SIGNAL(accepted()), dialog, SLOT(accept()));
    QObject::connect(buttons, SIGNAL(rejected()), dialog, SLOT(reject()));
    mainLayout->addWidget(buttons);
    field->setFocus(Qt::OtherFocusReason);

    const NodeGuiWPtr weakNode = node;
    const NodeCollectionPtr group = getGroup();
    QObject::connect(dialog, &QDialog::accepted, this, [this, field, weakNode, group, size, append, newDot, scenePos]() {
        if (newDot) {
            createLabelledDot(this, field->text(), size, scenePos);

            return;
        }
        const NodeGuiPtr target = liveNodeIn(weakNode, group);
        const NodePtr targetNode = target ? target->getNode() : NodePtr();
        KnobStringPtr targetKnob = targetNode ? labelKnob(targetNode) : KnobStringPtr();

        if (!targetKnob) {
            return;
        }
        const bool isDot = (targetNode->getPluginID() == PLUGINID_NATRON_DOT);
        const QString current = QString::fromUtf8(targetKnob->getValue().c_str());
        const QString plain = append ? plainLabelText(current) + field->text() : field->text();
        const LabelState before = labelStateOf(targetNode);
        LabelState after = before;

        // A dot anchor is named by its label, so its links would be left showing no name.
        if (isDot && before.dotAnchor && plain.trimmed().isEmpty()) {
            Notifications::warning(tr("Label").toStdString(), tr("A dot anchor needs a label: its links are named after it.").toStdString());

            return;
        }
        after.label = composeLabel(current, plain, labelFontSize(isDot, size)).toStdString();
        // Each label size names a Dot, which makes it a dot anchor; an unnamed one has nothing
        // for its links to show.
        const bool sized = (size == eLabelSizeLarge) || (size == eLabelSizeMedium) || (size == eLabelSizeSmall);
        if (isDot && sized && !plain.trimmed().isEmpty()) {
            after.dotAnchor = true;
            if (!before.dotAnchor && !before.color.isValid()) {
                after.color = kDefaultAnchorColor;
            }
        }
        if (after == before) {
            return;
        }
        pushUndoCommand(new LabelCommand(target, before, after), NodesGuiList(1, target));
    });
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void
NodeGraph::labelSelected(LabelSizeEnum size)
{
    const NodesGuiList& selection = getSelectedNodes();

    if (selection.empty()) {
        if (size == eLabelSizeAppend) {
            return;
        }
        QPoint viewPos = viewport()->mapFromGlobal(QCursor::pos());
        if (!viewport()->rect().contains(viewPos)) {
            viewPos = viewport()->rect().center();
        }
        promptLabel(NodeGuiPtr(), size, true, mapToScene(viewPos));

        return;
    }
    promptLabel(selection.front(), size);
}

void
NodeGraph::labelLarge()
{
    labelSelected(eLabelSizeLarge);
}

void
NodeGraph::labelMedium()
{
    labelSelected(eLabelSizeMedium);
}

void
NodeGraph::labelSmall()
{
    labelSelected(eLabelSizeSmall);
}

void
NodeGraph::appendToLabel()
{
    labelSelected(eLabelSizeAppend);
}

NATRON_NAMESPACE_EXIT
