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

#include "CurveEditor.h"

#include <deque>
#include <list>
#include <memory>
#include <sstream> // stringstream
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QAction>
#include <QApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QSplitter>
#include <QTreeWidget>
#include <QTreeWidgetItem>
GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QMouseEvent>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON

#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetViewer.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoDrawableItem.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/CurveGui.h"
#include "Gui/CurveNetEditorContext.h"
#include "Gui/DockablePanel.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiMacros.h"
#include "Gui/KnobGui.h"
#include "Gui/KnobUndoCommand.h"
#include "Gui/Label.h"
#include "Gui/LineEdit.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/OverflowBar.h"
#include "Gui/TabWidget.h"
#include "Gui/UndoHistory.h"

#include "Gui/GuiFwd.h"

using std::make_pair;
using std::cout;
using std::endl;

NATRON_NAMESPACE_ENTER

class CurveEditorTreeWidget
    : public QTreeWidget
{
    Gui* _gui;
    bool _canResizeOtherWidget;

public:

    CurveEditorTreeWidget(Gui* gui,
                          QWidget* parent)
        : QTreeWidget(parent)
        , _gui(gui)
        , _canResizeOtherWidget(true)
    {
    }

    void setCanResizeOtherWidget(bool canResize)
    {
        _canResizeOtherWidget = canResize;
    }

    virtual ~CurveEditorTreeWidget() {}

private:

    virtual void resizeEvent(QResizeEvent* e)
    {
        QTreeWidget::resizeEvent(e);

        if ( _canResizeOtherWidget && _gui->isTripleSyncEnabled() ) {
            _gui->setDopeSheetTreeWidth( e->size().width() );
        }
    }
};

// The row of a curve network's curves. It sits under the network's own row while its panel is open and
// shows rows, and otherwise under a row of its own.
struct CurveNetRow {
    std::unique_ptr<QTreeWidgetItem> ownItem;
    std::unique_ptr<CurveNetEditorContext> context;
    QMetaObject::Connection nameChanged;
    bool underPanelRow = false;
};

struct CurveEditorPrivate
{
    std::list<NodeCurveEditorContext*> nodes;
    std::list<RotoCurveEditorContext*> rotos;
    // Where each node's contexts sit in the lists above, oldest first: a node added twice has two.
    std::unordered_map<const NodeGui*, std::deque<std::list<NodeCurveEditorContext*>::iterator>> nodesByGui;
    std::unordered_map<const NodeGui*, std::deque<std::list<RotoCurveEditorContext*>::iterator>> rotosByGui;
    std::unordered_map<const NodeGui*, CurveNetRow> curveNetsByGui;
    QVBoxLayout* mainLayout;
    QSplitter* splitter;
    CurveWidget* curveWidget;
    CurveEditorTreeWidget* tree;
    QWidget* filterContainer;
    QHBoxLayout* filterLayout;
    Label* filterLabel;
    LineEdit* filterEdit;
    QWidget* leftPaneContainer;
    QVBoxLayout* leftPaneLayout;
    QWidget* expressionContainer;
    QHBoxLayout* expressionLayout;
    Label* knobLabel;
    LineEdit* knobLineEdit;
    Label* resultLabel;
    KnobCurveGuiWPtr selectedKnobCurve;
    bool foldStateHeld;

    // A node panel's rows can only be in that node's contexts, so showing or hiding one does not walk the
    // elements of every node in the project.
    NodeCurveEditorElement* findNodeElement(const KnobGuiPtr& knob,
                                            int dimension) const
    {
        NodeSettingsPanel* panel = dynamic_cast<NodeSettingsPanel*>(knob->getContainer());
        NodeGuiPtr node = panel ? panel->getNode() : NodeGuiPtr();
        if (!node) {
            for (std::list<NodeCurveEditorContext*>::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
                if (NodeCurveEditorElement* elem = (*it)->findElement(knob, dimension)) {
                    return elem;
                }
            }

            return 0;
        }
        std::unordered_map<const NodeGui*, std::deque<std::list<NodeCurveEditorContext*>::iterator>>::const_iterator found = nodesByGui.find(node.get());
        if (found == nodesByGui.end()) {
            return 0;
        }
        for (std::deque<std::list<NodeCurveEditorContext*>::iterator>::const_iterator it = found->second.begin(); it != found->second.end(); ++it) {
            if (NodeCurveEditorElement* elem = (**it)->findElement(knob, dimension)) {
                return elem;
            }
        }

        return 0;
    }

    CurveEditorPrivate()
        : nodes()
        , rotos()
        , nodesByGui()
        , rotosByGui()
        , curveNetsByGui()
        , mainLayout(0)
        , splitter(0)
        , curveWidget(0)
        , tree(0)
        , filterContainer(0)
        , filterLayout(0)
        , filterLabel(0)
        , filterEdit(0)
        , leftPaneContainer(0)
        , leftPaneLayout(0)
        , expressionContainer(0)
        , expressionLayout(0)
        , knobLabel(0)
        , knobLineEdit(0)
        , resultLabel(0)
        , selectedKnobCurve()
        , foldStateHeld(false)
    {
    }
};

CurveEditor::CurveEditor(Gui* gui,
                         TimeLinePtr timeline,
                         QWidget *parent)
    : QWidget(parent)
    , CurveSelection()
    , PanelWidget(this, gui)
    , _imp( new CurveEditorPrivate() )
{
    setObjectName(QString::fromUtf8("CurveEditor"));

    _imp->mainLayout = new QVBoxLayout(this);
    _imp->mainLayout->setContentsMargins(0, 0, 0, 0);
    _imp->mainLayout->setSpacing(0);

    _imp->splitter = new QSplitter(Qt::Horizontal, this);
    _imp->splitter->setObjectName( QString::fromUtf8("CurveEditorSplitter") );

    _imp->curveWidget = new CurveWidget(gui, this, timeline, _imp->splitter);
    _imp->curveWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    _imp->leftPaneContainer = new QWidget(_imp->splitter);
    _imp->leftPaneLayout = new QVBoxLayout(_imp->leftPaneContainer);
    _imp->leftPaneLayout->setContentsMargins(0, 0, 0, 0);
    _imp->filterContainer = new QWidget(_imp->leftPaneContainer);

    _imp->filterLayout = new QHBoxLayout(_imp->filterContainer);
    _imp->filterLayout->setContentsMargins(0, 0, 0, 0);

    QString filterTt = tr("Show in the curve editor only nodes containing the following filter");
    _imp->filterLabel = new Label(tr("Filter:"), _imp->filterContainer);
    _imp->filterLabel->setToolTip(filterTt);
    _imp->filterEdit = new LineEdit(_imp->filterContainer);
    _imp->filterEdit->setToolTip(filterTt);
    QObject::connect( _imp->filterEdit, SIGNAL(textChanged(QString)), this, SLOT(onFilterTextChanged(QString)) );
    _imp->filterLayout->addWidget(_imp->filterLabel);
    _imp->filterLayout->addWidget(_imp->filterEdit);

    _imp->leftPaneLayout->addWidget(_imp->filterContainer);

    _imp->tree = new CurveEditorTreeWidget(gui, _imp->leftPaneContainer);
    _imp->tree->setObjectName( QString::fromUtf8("tree") );
    _imp->tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    _imp->tree->setColumnCount(1);
    _imp->tree->header()->close();
    _imp->tree->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    _imp->tree->setAttribute(Qt::WA_MacShowFocusRect, 0);

    _imp->leftPaneLayout->addWidget(_imp->tree);


    _imp->splitter->addWidget(_imp->leftPaneContainer);
    _imp->splitter->addWidget(_imp->curveWidget);


    _imp->mainLayout->addWidget(_imp->splitter);

    ClippingRow* expressionRow = new ClippingRow(this);
    _imp->expressionContainer = expressionRow;
    _imp->expressionLayout = new QHBoxLayout(expressionRow->content());
    _imp->expressionLayout->setContentsMargins(0, 0, 0, 0);

    _imp->knobLabel = new Label(_imp->expressionContainer);
    _imp->knobLabel->setAltered(true);
    _imp->knobLabel->setText( tr("No curve selected") );
    _imp->knobLineEdit = new LineEdit(_imp->expressionContainer);
    QObject::connect( _imp->knobLineEdit, SIGNAL(editingFinished()), this, SLOT(onExprLineEditFinished()) );
    _imp->resultLabel = new Label(_imp->expressionContainer);
    _imp->resultLabel->setAltered(true);
    _imp->resultLabel->setText( QString::fromUtf8("= ") );
    _imp->knobLineEdit->setReadOnly_NoFocusRect(true);

    _imp->expressionLayout->addWidget(_imp->knobLabel);
    _imp->expressionLayout->addWidget(_imp->knobLineEdit);
    _imp->expressionLayout->addWidget(_imp->resultLabel);

    _imp->mainLayout->addWidget(_imp->expressionContainer);

    QObject::connect( _imp->tree, SIGNAL(itemSelectionChanged()),
                      this, SLOT(onItemSelectionChanged()) );
    QObject::connect( _imp->tree, SIGNAL(itemDoubleClicked(QTreeWidgetItem*,int)),
                      this, SLOT(onItemDoubleClicked(QTreeWidgetItem*,int)) );
    if (GuiAppInstancePtr app = gui ? gui->getApp() : GuiAppInstancePtr()) {
        // A drive starting or stopping moves the plotted curves while none of their keys change.
        CurveWidget* const curveWidget = _imp->curveWidget;
        QObject::connect(app.get(), &GuiAppInstance::curveNetDrivesChanged, curveWidget, [curveWidget]() {
            curveWidget->update();
        });
    }
}

CurveEditor::~CurveEditor()
{
    _imp->tree->blockSignals(true);
    // Item rows hang under their host node's row, so they go before the node contexts.
    for (std::list<RotoCurveEditorContext*>::iterator it = _imp->rotos.begin(); it != _imp->rotos.end(); ++it) {
        delete *it;
    }
    _imp->rotos.clear();
    _imp->rotosByGui.clear();
    _imp->curveNetsByGui.clear();

    for (std::list<NodeCurveEditorContext*>::iterator it = _imp->nodes.begin();
         it != _imp->nodes.end(); ++it) {
        delete (*it);
    }
    _imp->nodes.clear();
    _imp->nodesByGui.clear();
}

void
CurveEditor::setTreeWidgetWidth(int width)
{
    _imp->tree->setCanResizeOtherWidget(false);
    QList<int> sizes;
    sizes << width << _imp->curveWidget->width();
    _imp->splitter->setSizes(sizes);
    _imp->tree->setCanResizeOtherWidget(true);
}

void
CurveEditor::onFilterTextChanged(const QString& filter)
{
    for (std::list<NodeCurveEditorContext*>::iterator it = _imp->nodes.begin();
         it != _imp->nodes.end(); ++it) {
        if ( filter.isEmpty() ||
             QString::fromUtf8( (*it)->getNode()->getNode()->getLabel().c_str() ).contains(filter, Qt::CaseInsensitive) ) {
            (*it)->setVisible(true);
        } else {
            (*it)->setVisible(false);
        }
    }

    for (std::list<RotoCurveEditorContext*>::iterator it = _imp->rotos.begin(); it != _imp->rotos.end(); ++it) {
        if ( filter.isEmpty() ||
             QString::fromUtf8( (*it)->getNode()->getNode()->getLabel().c_str() ).contains(filter, Qt::CaseInsensitive) ) {
            (*it)->setVisible(true);
        } else {
            (*it)->setVisible(false);
        }
    }

    for (const auto& curveNet : _imp->curveNetsByGui) {
        const NodeGuiPtr node = curveNet.second.context->getNodeGui();
        curveNet.second.context->setVisible(filter.isEmpty() || (node && QString::fromUtf8(node->getNode()->getLabel().c_str()).contains(filter, Qt::CaseInsensitive)));
    }
}

void
CurveEditor::recursiveSelect(QTreeWidgetItem* cur,
                             std::vector<CurveGuiPtr> *curves,
                             bool inspectRotos)
{
    if (!cur) {
        return;
    }
    if ( !cur->isSelected() ) {
        cur->setSelected(true);
    }
    if (CurveNetEditorContext::recursiveSelect(cur, curves)) {
        return;
    }
    for (std::list<NodeCurveEditorContext*>::const_iterator it = _imp->nodes.begin();
         it != _imp->nodes.end(); ++it) {
        NodeCurveEditorElement* elem = (*it)->findElement(cur);
        if ( elem && !elem->getTreeItem()->isHidden() ) {
            CurveGuiPtr curve = elem->getCurve();
            // A knob item shown only for the driver rows under it has no curve of its own to draw.
            if (curve && ((cur->childCount() == 0) || elem->showsOwnCurve())) {
                curves->push_back(curve);
            }
            break;
        }
    }
    for (int j = 0; j < cur->childCount(); ++j) {
        recursiveSelect(cur->child(j), curves, false);
    }

    if (inspectRotos) {
        for (std::list<RotoCurveEditorContext*>::const_iterator it = _imp->rotos.begin(); it != _imp->rotos.end(); ++it) {
            // Each context only answers for its own rows, and a host's node row now also
            // holds its knob curves, so a non-empty list does not mean the row was found.
            (*it)->recursiveSelectRoto(cur, curves);
        }
    }
}

void
CurveEditor::addNode(NodeGuiPtr node)
{
    addNodeRows(node);
}

static bool
isInsideCurveNetwork(const NodePtr& node)
{
    return dynamic_cast<CurveNetwork*>(node->getGroup().get()) != nullptr;
}

void
CurveEditor::addCurveNetwork(const NodeGuiPtr& node)
{
    const NodePtr internal = node ? node->getNode() : NodePtr();
    if (!internal || !dynamic_cast<CurveNetwork*>(internal->getEffectInstance().get()) || _imp->curveNetsByGui.count(node.get())) {
        return;
    }
    CurveNetRow& row = _imp->curveNetsByGui[node.get()];
    row.ownItem = std::make_unique<QTreeWidgetItem>();
    row.ownItem->setText(0, QString::fromUtf8(internal->getLabel().c_str()));
    QTreeWidgetItem* const ownItem = row.ownItem.get();
    row.nameChanged = QObject::connect(internal.get(), &Node::scriptNameChanged, this, [ownItem](const QString& name) { ownItem->setText(0, name); });
    row.context = std::make_unique<CurveNetEditorContext>(_imp->curveWidget, _imp->tree, node, internal, isVisible());
    const std::unordered_map<const NodeGui*, std::deque<std::list<NodeCurveEditorContext*>::iterator>>::const_iterator panelRows = _imp->nodesByGui.find(node.get());
    if (panelRows != _imp->nodesByGui.end()) {
        row.underPanelRow = true;
        row.context->attach((*panelRows->second.front())->getItem());
    } else {
        _imp->tree->addTopLevelItem(ownItem);
        row.context->attach(ownItem);
    }
    const QString filter = _imp->filterEdit->text();
    row.context->setVisible(filter.isEmpty() || QString::fromUtf8(internal->getLabel().c_str()).contains(filter, Qt::CaseInsensitive));
}

void
CurveEditor::removeCurveNetwork(NodeGui* node)
{
    const std::unordered_map<const NodeGui*, CurveNetRow>::iterator found = _imp->curveNetsByGui.find(node);
    if (found == _imp->curveNetsByGui.end()) {
        return;
    }
    const int selectedBefore = _imp->tree->selectedItems().size();
    const bool wasBlocked = _imp->tree->blockSignals(true);
    QObject::disconnect(found->second.nameChanged);
    // The context's rows hang under the row, so they go first.
    found->second.context.reset();
    found->second.ownItem.reset();
    _imp->curveNetsByGui.erase(found);
    _imp->tree->blockSignals(wasBlocked);
    if (!wasBlocked && (_imp->tree->selectedItems().size() != selectedBefore)) {
        onItemSelectionChanged();
    }
}

bool
CurveEditor::showCurveViewerInputForKey(QKeyEvent* e)
{
    static const char* const kInputKeys[CurveNetViewer::kInputCount] = {
        kShortcutIDActionConnectViewerToInput1,
        kShortcutIDActionConnectViewerToInput2,
        kShortcutIDActionConnectViewerToInput3,
        kShortcutIDActionConnectViewerToInput4,
        kShortcutIDActionConnectViewerToInput5,
        kShortcutIDActionConnectViewerToInput6,
        kShortcutIDActionConnectViewerToInput7,
        kShortcutIDActionConnectViewerToInput8,
        kShortcutIDActionConnectViewerToInput9,
        kShortcutIDActionConnectViewerToInput10
    };
    // Shift or Alt can turn a digit into another symbol, depending on the keyboard layout.
    const Qt::Key digitKey = (Qt::Key)Gui::handleNativeKeys(e->key(), e->nativeScanCode(), e->nativeVirtualKey());
    int number = 0;
    for (int i = 0; (i < CurveNetViewer::kInputCount) && !number; ++i) {
        if (isKeybind(kShortcutGroupGlobal, kInputKeys[i], e->modifiers(), digitKey)) {
            number = i + 1;
        }
    }
    if (!number) {
        return false;
    }
    std::vector<CurveNetViewer*> selected;
    std::vector<CurveNetViewer*> all;
    for (const auto& curveNet : _imp->curveNetsByGui) {
        const NodeGuiPtr gui = curveNet.second.context->getNodeGui();
        const NodePtr node = gui ? gui->getNode() : NodePtr();
        CurveNetwork* const network = node ? dynamic_cast<CurveNetwork*>(node->getEffectInstance().get()) : nullptr;
        const NodePtr viewerNode = network ? network->getCurveViewerNode() : NodePtr();
        CurveNetViewer* const viewer = viewerNode ? dynamic_cast<CurveNetViewer*>(viewerNode->getEffectInstance().get()) : nullptr;
        if (!viewer) {
            continue;
        }
        all.push_back(viewer);
        if (curveNet.second.context->hasSelection()) {
            selected.push_back(viewer);
        }
    }
    if (selected.empty() && (all.size() != 1)) {
        return false;
    }
    for (CurveNetViewer* viewer : selected.empty() ? all : selected) {
        const NodePtr viewerNode = viewer->getNode();
        const NodeGuiPtr viewerGui = (viewerNode && !viewer->getLockedInput(number - 1).empty()) ? std::dynamic_pointer_cast<NodeGui>(viewerNode->getNodeGui()) : NodeGuiPtr();
        NodeGraph* const graph = viewerGui ? viewerGui->getDagGui() : nullptr;
        if (!graph || !graph->showCurveViewerInput(number - 1)) {
            viewer->setShownInput(number);
        }
    }

    return true;
}

void
CurveEditor::addNodeRows(const NodeGuiPtr& node)
{
    const KnobsVec & knobs = node->getNode()->getKnobs();

    //Don't add to the curveeditor nodes that are used by Natron internally (such as rotopaint nodes or file dialog preview nodes)
    if ( knobs.empty() || !node->getSettingPanel() || !node->getNode()->getGroup() ) {
        return;
    }
    // What a network's nodes make shows in the network's row, whichever of their panels are open.
    if (isInsideCurveNetwork(node->getNode())) {
        return;
    }
    bool hasKnobsAnimating = false;
    for (U32 i = 0; i < knobs.size(); ++i) {
        if ( knobs[i]->canAnimate() ) {
            hasKnobsAnimating = true;
            break;
        }
    }
    const std::unordered_map<const NodeGui*, CurveNetRow>::iterator curveNet = _imp->curveNetsByGui.find(node.get());
    const bool hasCurveNet = curveNet != _imp->curveNetsByGui.end();
    if (!hasKnobsAnimating && !hasCurveNet) {
        return;
    }

    NodeCurveEditorContext* nodeContext = new NodeCurveEditorContext(_imp->tree, this, node);
    _imp->nodes.push_back(nodeContext);
    _imp->nodesByGui[nodeContext->getNode().get()].push_back(std::prev(_imp->nodes.end()));

    if (node->getNode()->getCurveContext()) {
        RotoCurveEditorContext* rotoEditorCtx = new RotoCurveEditorContext(this, _imp->tree, node, nodeContext->getItem(),
                                                                           nodeContext->hasKnobCurvesShown());
        _imp->rotos.push_back(rotoEditorCtx);
        _imp->rotosByGui[rotoEditorCtx->getNode().get()].push_back(std::prev(_imp->rotos.end()));
    }
    if (hasCurveNet && !curveNet->second.underPanelRow) {
        CurveNetRow& row = curveNet->second;
        const QSignalBlocker blocker(_imp->tree);
        row.context->detach();
        const int index = _imp->tree->indexOfTopLevelItem(row.ownItem.get());
        if (index >= 0) {
            _imp->tree->takeTopLevelItem(index);
        }
        row.context->attach(nodeContext->getItem());
        row.underPanelRow = true;
    }
}

void
CurveEditor::removeNode(NodeGui* node)
{
    removeNodeRows(node);
}

void
CurveEditor::refreshNode(const NodeGuiPtr& node)
{
    removeNodeRows(node.get());
    addNodeRows(node);
}

void
CurveEditor::removeNodeRows(NodeGui* node)
{
    // Deleting a selected row emits itemSelectionChanged from inside the context destructors,
    // and the handler would walk contexts that are half destroyed, so selection is recomputed
    // once after they are gone.
    const int selectedBefore = _imp->tree->selectedItems().size();
    const bool wasBlocked = _imp->tree->blockSignals(true);
    // The item and curve rows hang under the node's row, so they go first.
    const std::unordered_map<const NodeGui*, CurveNetRow>::iterator curveNet = _imp->curveNetsByGui.find(node);
    const std::unordered_map<const NodeGui*, std::deque<std::list<NodeCurveEditorContext*>::iterator>>::const_iterator panelRows = _imp->nodesByGui.find(node);
    if ((curveNet != _imp->curveNetsByGui.end()) && curveNet->second.underPanelRow && (panelRows != _imp->nodesByGui.end())) {
        // The row hangs under the oldest of the network's rows, the one going.
        CurveNetRow& row = curveNet->second;
        QTreeWidgetItem* const panelItem = (*panelRows->second.front())->getItem();
        row.context->detach();
        if (panelRows->second.size() > 1) {
            row.context->attach((*panelRows->second[1])->getItem());
        } else {
            const int index = _imp->tree->indexOfTopLevelItem(panelItem);
            _imp->tree->insertTopLevelItem((index >= 0) ? index : _imp->tree->topLevelItemCount(), row.ownItem.get());
            row.ownItem->setHidden(panelItem->isHidden());
            row.context->attach(row.ownItem.get());
            row.underPanelRow = false;
        }
    }
    std::unordered_map<const NodeGui*, std::deque<std::list<RotoCurveEditorContext*>::iterator>>::iterator roto = _imp->rotosByGui.find(node);
    if (roto != _imp->rotosByGui.end()) {
        std::list<RotoCurveEditorContext*>::iterator it = roto->second.front();
        roto->second.pop_front();
        if (roto->second.empty()) {
            _imp->rotosByGui.erase(roto);
        }
        RotoCurveEditorContext* removed = *it;
        _imp->rotos.erase(it);
        delete removed;
    }
    std::unordered_map<const NodeGui*, std::deque<std::list<NodeCurveEditorContext*>::iterator>>::iterator context = _imp->nodesByGui.find(node);
    if (context != _imp->nodesByGui.end()) {
        std::list<NodeCurveEditorContext*>::iterator it = context->second.front();
        context->second.pop_front();
        if (context->second.empty()) {
            _imp->nodesByGui.erase(context);
        }
        const NodeCurveEditorContext::Elements& elems = (*it)->getElements();
        for (NodeCurveEditorContext::Elements::const_iterator it2 = elems.begin(); it2 != elems.end(); ++it2) {
            if ((*it2)->getCurve() == _imp->selectedKnobCurve.lock()) {
                _imp->selectedKnobCurve.reset();
                break;
            }
        }
        NodeCurveEditorContext* removed = *it;
        _imp->nodes.erase(it);
        delete removed;
    }
    _imp->tree->blockSignals(wasBlocked);
    if (!wasBlocked && (_imp->tree->selectedItems().size() != selectedBefore)) {
        onItemSelectionChanged();
    }
}

static bool
isKnobFoldedInCurveEditor(const KnobGuiPtr& kgui,
                          const KnobIPtr& knob)
{
    if (!knob || (knob->getDimension() <= 1)) {
        return false;
    }
    if (kgui) {
        return !kgui->getAllDimensionsVisible();
    }
    if (knob->getKnobGuiPointer()) {
        return !knob->getAllDimensionVisible();
    }

    // Only a knob no panel shows, such as a roto item's, gets here: with no fold button to read,
    // use the knob's own fold state, or the rule a new panel folds a knob by when it has none.
    bool autoFold = false;
    if (knob->hasDimensionsFoldState()) {
        autoFold = !knob->getDimensionsUnfoldedInGui();
    } else if (dynamic_cast<KnobColor*>(knob.get())) {
        autoFold = true;
    } else if (KnobDouble* isDouble = dynamic_cast<KnobDouble*>(knob.get())) {
        autoFold = isDouble->isAutoFoldDimensionsEnabled();
    }
    if (!autoFold) {
        return false;
    }
    CurvePtr refCurve = knob->getCurve(ViewIdx(0), 0, true);
    const KeyFrameSet refKeys = refCurve ? refCurve->getKeyFrames_mt_safe() : KeyFrameSet();
    const std::string refExpr = knob->getExpression(0);
    for (int i = 1; i < knob->getDimension(); ++i) {
        if (knob->getExpression(i) != refExpr) {
            return false;
        }
        CurvePtr curve = knob->getCurve(ViewIdx(0), i, true);
        const KeyFrameSet keys = curve ? curve->getKeyFrames_mt_safe() : KeyFrameSet();
        if (keys != refKeys) {
            return false;
        }
    }

    return true;
}

static void
createElementsForKnob(QTreeWidgetItem* parent,
                      const KnobGuiPtr& kgui,
                      KnobIPtr k,
                      CurveEditor* curveEditor,
                      QTreeWidget* tree,
                      const RotoCurveContextPtr& rotoctx,
                      std::list<NodeCurveEditorElement*>& elements,
                      bool* hasCurveVisible)
{
    if (k) {
        assert(!kgui);
    } else {
        assert(kgui && !k);
        k = kgui->getKnob();
    }
    if (!k) {
        return;
    }
    if ( !k->canAnimate() || !k->isAnimationEnabled() ) {
        return;
    }

    CurveWidget* curveWidget = curveEditor->getCurveWidget();
    KnobHelper* helper = dynamic_cast<KnobHelper*>( k.get() );
    assert(helper);
    if (!helper) {
        // coverity[dead_error_line]
        return;
    }
    KnobSignalSlotHandlerPtr handler = helper->getSignalSlotHandler();
    QTreeWidgetItem* knobItem = new QTreeWidgetItem(parent);
    knobItem->setExpanded(true);
    knobItem->setText( 0, QString::fromUtf8( k->getLabel().c_str() ) );

    CurveGuiPtr knobCurve;
    bool hideKnob = true;
    std::vector<NodeCurveEditorElement*> dimElements;
    const bool folded = isKnobFoldedInCurveEditor(kgui, k);

    if (k->getDimension() == 1) {
        if (kgui) {
            knobCurve = std::make_shared<KnobCurveGui>(curveWidget, kgui->getCurve(ViewIdx(0), 0), kgui, 0, QString::fromUtf8( k->getLabel().c_str() ), QColor(255, 255, 255), 1.) ;
        } else {
            knobCurve = std::make_shared<KnobCurveGui>(curveWidget, k->getCurve(ViewIdx(0), 0, true), k, rotoctx, 0, QString::fromUtf8( k->getLabel().c_str() ), QColor(255, 255, 255), 1.);
        }
        curveWidget->addCurveAndSetColor(knobCurve);

        std::string expr = k->getExpression(0);
        if ( !k->getCurve(ViewIdx(0), 0)->isAnimated() && expr.empty() ) {
            knobItem->setHidden(true);
        } else {
            *hasCurveVisible = true;
            hideKnob = false;
        }
        knobCurve->setVisible(false);
    } else {
        for (int j = 0; j < k->getDimension(); ++j) {
            QTreeWidgetItem* dimItem = new QTreeWidgetItem(knobItem);
            dimItem->setExpanded(true);
            dimItem->setText( 0, QString::fromUtf8( k->getDimensionName(j).c_str() ) );
            QString curveName = QString::fromUtf8( k->getLabel().c_str() ) + QLatin1Char('.') + QString::fromUtf8( k->getDimensionName(j).c_str() );
            NodeCurveEditorElement* elem;
            KnobCurveGuiPtr dimCurve;
            if (kgui) {
                dimCurve = std::make_shared<KnobCurveGui>(curveWidget, kgui->getCurve(ViewIdx(0), j), kgui, j, curveName, QColor(255, 255, 255), 1.);
                elem = new NodeCurveEditorElement(tree, curveEditor, kgui, j, dimItem, dimCurve);
            } else {
                dimCurve = std::make_shared<KnobCurveGui>(curveWidget, k->getCurve(ViewIdx(0), j, true), k, rotoctx, j, curveName, QColor(255, 255, 255), 1.);
                elem = new NodeCurveEditorElement(tree, curveEditor, k, j, dimItem, dimCurve);
            }
            curveWidget->addCurveAndSetColor(dimCurve);

            elements.push_back(elem);
            dimElements.push_back(elem);
            std::string expr = k->getExpression(j);
            if ((folded && (j > 0)) || (!dimCurve->getInternalCurve()->isAnimated() && expr.empty())) {
                dimItem->setHidden(true);
            } else {
                *hasCurveVisible = true;
                hideKnob = false;
            }
            dimCurve->setVisible(false);
        }
    }

    // The start and end of the knob's loop drivers, for all the driven dimensions while their
    // curves agree and for each one otherwise.
    std::vector<NodeCurveEditorElement*> driverElements;
    if (!rotoctx && helper->canHaveDriver()) {
        const QString knobLabel = QString::fromUtf8(k->getLabel().c_str());
        const int nDims = k->getDimension();
        for (int end = 0; end < 2; ++end) {
            const QString rowLabel = end ? CurveEditor::tr("Driver End") : CurveEditor::tr("Driver Start");
            for (int d = -1; d < ((nDims > 1) ? nDims : 0); ++d) {
                const QString label = (d < 0) ? rowLabel : rowLabel + QLatin1Char('.') + QString::fromUtf8(k->getDimensionName(d).c_str());
                QTreeWidgetItem* driverItem = new QTreeWidgetItem(knobItem);
                driverItem->setText(0, label);
                DriverCurveGuiPtr driverCurve = std::make_shared<DriverCurveGui>(curveWidget, k, d, (bool)end, knobLabel + QLatin1Char(' ') + label, QColor(255, 255, 255), 1);
                curveWidget->addCurveAndSetColor(driverCurve);
                driverCurve->setVisible(false);
                NodeCurveEditorElement* driverElem = new NodeCurveEditorElement(tree, curveEditor, k, d, driverItem, driverCurve);
                elements.push_back(driverElem);
                driverElements.push_back(driverElem);
                if (driverCurve->isShown()) {
                    *hasCurveVisible = true;
                    hideKnob = false;
                } else {
                    driverItem->setHidden(true);
                }
            }
        }
    }

    if (hideKnob) {
        knobItem->setHidden(true);
    }
    NodeCurveEditorElement* elem;
    if (kgui) {
        elem = new NodeCurveEditorElement(tree, curveEditor, kgui, 0, knobItem, knobCurve);
    } else {
        elem = new NodeCurveEditorElement(tree, curveEditor, k, 0, knobItem, knobCurve);
    }
    elements.push_back(elem);
    for (std::size_t i = 0; i < driverElements.size(); ++i) {
        driverElements[i]->setDriverOwner(elem);
    }
    if (!dimElements.empty()) {
        elem->setKnobDimensionElements(dimElements);
    }
} // createElementsForKnob

NodeCurveEditorContext::NodeCurveEditorContext(QTreeWidget* tree,
                                               CurveEditor* curveWidget,
                                               const NodeGuiPtr& node)
    : _node(node)
    , _nodeElements()
    , _nameItem(0)
    , _hasKnobCurvesShown(false)
{
    QTreeWidgetItem* nameItem = new QTreeWidgetItem(tree);

    nameItem->setExpanded(true);
    nameItem->setText( 0, QString::fromUtf8( _node->getNode()->getLabel().c_str() ) );

    QObject::connect(node->getNode().get(), SIGNAL(scriptNameChanged(QString)), this, SLOT(onNameChanged(QString)));
    const std::list<std::pair<KnobIWPtr, KnobGuiPtr> > & knobs = node->getKnobs();
    bool hasAtLeast1KnobWithACurveShown = false;
    // A curve host's item rows go under this row too, so it stays shown for them.
    RotoCurveContextPtr curveContext = node->getNode()->getCurveContext();

    for (std::list<std::pair<KnobIWPtr, KnobGuiPtr> >::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        // The proxies of the selected item's knobs are shown under that item.
        if (curveContext && curveContext->isItemProxyKnob(it->first.lock())) {
            continue;
        }
        createElementsForKnob(nameItem, it->second, KnobIPtr(),
                              curveWidget, tree, RotoCurveContextPtr(), _nodeElements, &hasAtLeast1KnobWithACurveShown);
    }

    if (_nodeElements.size() > 0) {
        NodeCurveEditorElement* elem = new NodeCurveEditorElement( tree, curveWidget, KnobGuiPtr(), -1,
                                                                   nameItem, CurveGuiPtr() );
        _nodeElements.push_back(elem);
        if (!hasAtLeast1KnobWithACurveShown && !curveContext) {
            nameItem->setHidden(true);
        }
    } else if (!curveContext) {
        nameItem->setHidden(true);
    }
    _hasKnobCurvesShown = hasAtLeast1KnobWithACurveShown;
    _nameItem = nameItem;
}

NodeCurveEditorContext::~NodeCurveEditorContext()
{
    delete _nameItem;
    for (Elements::iterator it = _nodeElements.begin(); it != _nodeElements.end(); ++it) {
        delete *it;
    }
    _nodeElements.clear();
}

bool
NodeCurveEditorContext::isVisible() const
{
    return !_nameItem->isHidden();
}

void
NodeCurveEditorContext::setVisible(bool visible)
{
    for (Elements::iterator it = _nodeElements.begin(); it != _nodeElements.end(); ++it) {
        if (visible) {
            (*it)->checkVisibleState(false);
        } else {
            (*it)->setVisible(false);
        }
    }
}

void
NodeCurveEditorContext::onNameChanged(const QString & name)
{
    _nameItem->setText(0, name);
}

static void
checkIfHiddenRecursivly(QTreeWidget* tree,
                        QTreeWidgetItem* item)
{
    bool areAllChildrenHidden = true;

    for (int i = 0; i <  item->childCount(); ++i) {
        if ( !item->child(i)->isHidden() ) {
            areAllChildrenHidden = false;
            break;
        }
    }
    if (areAllChildrenHidden) {
        item->setHidden(true);
        //item->setExpanded(false);
    }
    bool isTopLvl = false;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        if (tree->topLevelItem(i) == item) {
            isTopLvl = true;
            break;
        }
    }
    if (!isTopLvl) {
        checkIfHiddenRecursivly( tree, item->parent() );
    }
}

KnobIPtr
NodeCurveEditorElement::getInternalKnob() const
{
    KnobGuiPtr k = _knob.lock();

    return k ? k->getKnob() : _internalKnob.lock();
}

void
NodeCurveEditorElement::setVisible(bool visible)
{
    if (_hiddenByFold) {
        visible = false;
    }
    if (visible) {
        //show the item
        if (!_curveDisplayed) {
            _curveDisplayed = true;
            _treeItem->setHidden(false);
            _treeItem->parent()->setHidden(false);
            _treeItem->parent()->setExpanded(true);
            if ( _treeItem->parent()->parent() ) {
                _treeItem->parent()->parent()->setHidden(false);
                _treeItem->parent()->parent()->setExpanded(true);
            }
        }
    } else {
        if (_curveWidget->getSelectedCurve() == _curve) {
            _curveWidget->setSelectedCurve( CurveGuiPtr() );
        }
        //hide the item
        //hiding is a bit more complex because we do not always hide the parent too,it also
        // depends on the item's siblings visibility
        if (_curveDisplayed || (_curve && !_treeItem->isHidden())) {
            _curveDisplayed = false;
            // A knob item stays while a driver row under it is shown.
            bool childShown = false;
            for (int i = 0; i < _treeItem->childCount(); ++i) {
                childShown = childShown || !_treeItem->child(i)->isHidden();
            }
            _treeItem->setHidden(!childShown);
            if (!childShown && !(_driverOwner && _driverOwner->isCurveVisible())) {
                checkIfHiddenRecursivly(_treeWidget, _treeItem->parent());
            }
            _curve->setVisibleAndRefresh(false);
        }
    }
}

void
NodeCurveEditorElement::checkVisibleState(bool autoSelectOnShow)
{
    if (!_curve) {
        if (!_dimensionElements.empty() && !_curveWidget->isFoldStateHeld()) {
            const bool folded = isKnobFoldedInCurveEditor(_knob.lock(), getInternalKnob());
            if (folded != _knobFolded) {
                applyFoldState(folded);
            }
        }

        return;
    }
    if (_hiddenByFold) {
        setVisible(false);

        return;
    }

    if (showsOwnCurve()) {
        setVisible(true);

        if (autoSelectOnShow) {
            QList<QTreeWidgetItem*> selectedItems = _treeWidget->selectedItems();
            bool wasEmpty = false;

            ///if there was no selection so far, select this item and its parents
            if ( selectedItems.empty() ) {
                _treeItem->setSelected(true);
                if ( _treeItem->parent() ) {
                    _treeItem->parent()->setSelected(true);
                }
                if ( _treeItem->parent()->parent() ) {
                    _treeItem->parent()->parent()->setSelected(true);
                }
                wasEmpty = true;
            } else {
                for (int i = 0; i < selectedItems.size(); ++i) {
                    if ( ( selectedItems.at(i) == _treeItem->parent() ) ||
                         ( selectedItems.at(i) == _treeItem->parent()->parent() ) ) {
                        _treeItem->setSelected(true);
                    }
                }
            }

            if ( _treeItem->isSelected() ) {
                CurveWidget* cw = _curveWidget->getCurveWidget();
                std::vector<CurveGuiPtr> curves;
                cw->getVisibleCurves(&curves);
                curves.push_back(_curve);
                cw->showCurvesAndHideOthers(curves);
                if (wasEmpty) {
                    cw->centerOn(curves, false);
                }
            }
        }
    } else {
        setVisible(false);
    }
} // NodeCurveEditorElement::checkVisibleState

// Whether a curve has more to show than a constant value.
static bool
isAnimatedOrReadOnly(const CurveGui& curve)
{
    return !curve.isEditable() || curve.getInternalCurve()->isAnimated();
}

bool
NodeCurveEditorElement::showsOwnCurve() const
{
    if (!_curve) {
        return false;
    }
    if (DriverCurveGui* isDriverCurve = dynamic_cast<DriverCurveGui*>(_curve.get())) {
        return isDriverCurve->isShown();
    }
    if (!_curve->isEditable()) {
        return true;
    }
    CurvePtr curve = _curve->getInternalCurve();
    KnobIPtr knob = getInternalKnob();
    std::string expr = knob ? knob->getExpression(_dimension) : std::string();

    // even when there is only one keyframe, there may be tangents!
    return curve && ((curve->getKeyFramesCount() > 0) || !expr.empty());
}

void
NodeCurveEditorElement::checkVisibleState()
{
    checkVisibleState(true);
} // checkVisibleState

void
NodeCurveEditorElement::setKnobDimensionElements(const std::vector<NodeCurveEditorElement*>& dimensionElements)
{
    _dimensionElements = dimensionElements;
    KnobGuiPtr kgui = _knob.lock();
    _knobFolded = isKnobFoldedInCurveEditor(kgui, getInternalKnob());
    for (std::size_t i = 0; i < _dimensionElements.size(); ++i) {
        NodeCurveEditorElement* dimElem = _dimensionElements[i];
        if (dimElem->_dimension == 0) {
            dimElem->_foldedKnobDimensionZero = _knobFolded;
        } else {
            dimElem->_hiddenByFold = _knobFolded;
            if (_knobFolded) {
                dimElem->_curveDisplayed = false;
            }
        }
    }
    if (_knobFolded && !_dimensionElements.empty()) {
        NodeCurveEditorElement* dimZero = _dimensionElements.front();
        KnobIPtr knob = getInternalKnob();
        if (knob && dimZero->_curve) {
            const QString label = QString::fromUtf8(knob->getLabel().c_str());
            dimZero->_treeItem->setText(0, label);
            dimZero->_curve->setName(label);
        }
    }
    if (kgui) {
        QObject::connect(kgui.get(), SIGNAL(dimensionsFoldedChanged(bool)), this, SLOT(onDimensionsFoldedChanged(bool)));
    }
}

void
NodeCurveEditorElement::onDimensionsFoldedChanged(bool folded)
{
    if (folded != _knobFolded) {
        applyFoldState(folded);
    }
}

void
NodeCurveEditorElement::applyFoldState(bool folded)
{
    _knobFolded = folded;
    KnobIPtr knob = getInternalKnob();
    if (!knob) {
        return;
    }
    const QString knobLabel = QString::fromUtf8(knob->getLabel().c_str());
    for (std::size_t i = 0; i < _dimensionElements.size(); ++i) {
        NodeCurveEditorElement* dimElem = _dimensionElements[i];
        if (dimElem->_dimension == 0) {
            dimElem->_foldedKnobDimensionZero = folded;
            if (dimElem->_curve) {
                const QString dimName = QString::fromUtf8(knob->getDimensionName(0).c_str());
                dimElem->_treeItem->setText(0, folded ? knobLabel : dimName);
                dimElem->_curve->setName(folded ? knobLabel : knobLabel + QLatin1Char('.') + dimName);
            }
        } else {
            dimElem->_hiddenByFold = folded;
        }
    }
    for (std::size_t i = 0; i < _dimensionElements.size(); ++i) {
        _dimensionElements[i]->checkVisibleState(false);
    }
    _curveWidget->onItemSelectionChanged();
    CurveGuiPtr selected = _curveWidget->getSelectedCurve();
    if (selected) {
        _curveWidget->setSelectedCurve(selected);
    }
}

void
NodeCurveEditorElement::onExpressionChanged()
{
    if (_curveWidget->getSelectedCurve() == _curve) {
        _curveWidget->refreshCurrentExpression();

        return;
    }
    checkVisibleState();
}

NodeCurveEditorElement::NodeCurveEditorElement(QTreeWidget* tree,
                                               CurveEditor* curveWidget,
                                               const KnobGuiPtr& knob,
                                               int dimension,
                                               QTreeWidgetItem* item,
                                               const CurveGuiPtr& curve)
    : _treeItem(item)
    , _curve(curve)
    , _curveDisplayed(false)
    , _curveWidget(curveWidget)
    , _treeWidget(tree)
    , _knob(knob)
    , _internalKnob()
    , _dimension(dimension)
    , _dimensionElements()
    , _knobFolded(false)
    , _hiddenByFold(false)
    , _foldedKnobDimensionZero(false)
    , _driverOwner(NULL)
{
    if (knob) {
        QObject::connect( knob.get(), SIGNAL(keyFrameSet()), this, SLOT(checkVisibleState()) );
        QObject::connect( knob.get(), SIGNAL(keyFrameRemoved()), this, SLOT(checkVisibleState()) );
        QObject::connect( knob.get(), SIGNAL(expressionChanged()), this, SLOT(onExpressionChanged()) );
        // A dimension being driven or released shows or hides a row without keyframes.
        QObject::connect(knob.get(), SIGNAL(refreshCurveEditor()), this, SLOT(checkVisibleState()));
    }
    if (curve) {
        // even when there is only one keyframe, there may be tangents!
        if (!curve->isEditable() || (curve->getInternalCurve()->getKeyFramesCount() > 0)) {
            _curveDisplayed = true;
        }
    } else {
        _dimension = -1; //set dimension to be meaningless
    }
}

NodeCurveEditorElement::NodeCurveEditorElement(QTreeWidget* tree,
                                               CurveEditor* curveWidget,
                                               const KnobIPtr& internalKnob,
                                               int dimension,
                                               QTreeWidgetItem* item,
                                               const CurveGuiPtr& curve)
    : _treeItem(item)
    , _curve(curve)
    , _curveDisplayed(false)
    , _curveWidget(curveWidget)
    , _treeWidget(tree)
    , _knob()
    , _internalKnob(internalKnob)
    , _dimension(dimension)
    , _dimensionElements()
    , _knobFolded(false)
    , _hiddenByFold(false)
    , _foldedKnobDimensionZero(false)
    , _driverOwner(NULL)
{
    if (internalKnob) {
        KnobSignalSlotHandlerPtr handler = internalKnob->getSignalSlotHandler();
        QObject::connect( handler.get(), SIGNAL(keyFrameSet(double,ViewSpec,int,int,bool)), this, SLOT(checkVisibleState()) );
        QObject::connect( handler.get(), SIGNAL(keyFrameRemoved(double,ViewSpec,int,int)), this, SLOT(checkVisibleState()) );
        QObject::connect( handler.get(), SIGNAL(animationRemoved(ViewSpec,int)), this, SLOT(checkVisibleState()) );
        if (dynamic_cast<DriverCurveGui*>(curve.get())) {
            // Queued, so that a change to several dimensions is seen once all are made.
            QObject::connect(handler.get(), SIGNAL(driverChanged(int)), this, SLOT(checkVisibleState()), Qt::QueuedConnection);
        }
    }
    if (DriverCurveGui* isDriverCurve = dynamic_cast<DriverCurveGui*>(curve.get())) {
        _curveDisplayed = isDriverCurve->isShown();
    } else if (curve) {
        // even when there is only one keyframe, there may be tangents!
        if (!curve->isEditable() || (curve->getInternalCurve()->getKeyFramesCount() > 0)) {
            _curveDisplayed = true;
        }
    } else {
        _dimension = -1; //set dimension to be meaningless
    }
}

NodeCurveEditorElement::~NodeCurveEditorElement()
{
    _curveWidget->getCurveWidget()->removeCurve( _curve.get() );
}

void
CurveEditor::centerOn(const std::vector<CurvePtr> & curves)
{
    // find the curve's gui
    std::vector<CurveGuiPtr> curvesGuis;

    for (std::list<NodeCurveEditorContext*>::const_iterator it = _imp->nodes.begin();
         it != _imp->nodes.end(); ++it) {
        const NodeCurveEditorContext::Elements & elems = (*it)->getElements();
        for (NodeCurveEditorContext::Elements::const_iterator it2 = elems.begin(); it2 != elems.end(); ++it2) {
            CurveGuiPtr curve = (*it2)->getCurve();
            if (curve && curve->isEditable()) {
                std::vector<CurvePtr>::const_iterator found =
                    std::find( curves.begin(), curves.end(), curve->getInternalCurve() );
                if ( found != curves.end() ) {
                    curvesGuis.push_back(curve);
                    (*it2)->getTreeItem()->setSelected(true);
                } else {
                    (*it2)->getTreeItem()->setSelected(false);
                }
            } else {
                (*it2)->getTreeItem()->setSelected(false);
            }
        }
    }
    for (const auto& curveNet : _imp->curveNetsByGui) {
        curveNet.second.context->clearSelection();
    }
    _imp->curveWidget->centerOn(curvesGuis, true);
    _imp->curveWidget->showCurvesAndHideOthers(curvesGuis);
}

void
CurveEditor::getSelectedCurves(std::vector<CurveGuiPtr>* selection)
{
    QList<QTreeWidgetItem*> selectedItems = _imp->tree->selectedItems();
    for (int i = 0; i < selectedItems.size(); ++i) {
        recursiveSelect(selectedItems[i], selection);
    }
}

void
CurveEditor::onItemSelectionChanged()
{
    _imp->tree->blockSignals(true);
    std::vector<CurveGuiPtr> curves;
    QList<QTreeWidgetItem*> selectedItems = _imp->tree->selectedItems();
    for (int i = 0; i < selectedItems.size(); ++i) {
        selectedItems[i]->setSelected(false);
        recursiveSelect(selectedItems[i], &curves);
    }

    _imp->curveWidget->showCurvesAndHideOthers(curves);
    _imp->tree->blockSignals(false);
    //_imp->curveWidget->centerOn(curves); //this will reframe the view on the curves
}

void
CurveEditor::onItemDoubleClicked(QTreeWidgetItem* item,
                                 int)
{
    NodeGuiPtr node;

    for (std::list<NodeCurveEditorContext*>::const_iterator it = _imp->nodes.begin();
         it != _imp->nodes.end(); ++it) {
        if ( item == (*it)->getItem() ) {
            node = (*it)->getNode();
            break;
        }

        const NodeCurveEditorContext::Elements & elems = (*it)->getElements();
        for (NodeCurveEditorContext::Elements::const_iterator it2 = elems.begin(); it2 != elems.end(); ++it2) {
            if ( (*it2)->getTreeItem() == item ) {
                node = (*it)->getNode();
                break;
            }
        }
        if (node) {
            break;
        }
    }


    for (std::list<RotoCurveEditorContext*>::const_iterator it = _imp->rotos.begin();
         it != _imp->rotos.end(); ++it) {
        if ( (*it)->getItem() == item ) {
            node = (*it)->getNode();
            break;
        }
        const std::list<RotoItemEditorContext*> & beziers = (*it)->getElements();
        for (std::list<RotoItemEditorContext*>::const_iterator it2 = beziers.begin(); it2 != beziers.end(); ++it2) {
            if ( (*it2)->getItem() == item ) {
                node = (*it)->getNode();
                break;
            }
            const std::list<NodeCurveEditorElement*> elements = (*it2)->getElements();
            for (std::list<NodeCurveEditorElement*> ::const_iterator it3 = elements.begin(); it3 != elements.end(); ++it3) {
                if ( (*it3)->getTreeItem() == item ) {
                    node = (*it)->getNode();
                    break;
                }
            }
            if (node) {
                break;
            }
        }
        if (node) {
            break;
        }
    }

    for (const auto& curveNet : _imp->curveNetsByGui) {
        if (curveNet.second.context->ownsItem(item) || (item == curveNet.second.ownItem.get())) {
            node = curveNet.second.context->getNodeGui();
        }
    }

    getGui()->showNodeSettingsPanel(node);
} // CurveEditor::onItemDoubleClicked

NodeCurveEditorElement*
NodeCurveEditorContext::findElement(CurveGui* curve) const
{
    for (Elements::const_iterator it = _nodeElements.begin(); it != _nodeElements.end(); ++it) {
        if ( (*it)->getCurve().get() == curve ) {
            return *it;
        }
    }

    return NULL;
}

NodeCurveEditorElement*
NodeCurveEditorContext::findElement(const KnobGuiPtr& knob,
                                    int dimension) const
{
    for (Elements::const_iterator it = _nodeElements.begin(); it != _nodeElements.end(); ++it) {
        if ( ( (*it)->getKnobGui() == knob ) && ( (*it)->getDimension() == dimension ) ) {
            return *it;
        }
    }

    return NULL;
}

NodeCurveEditorElement*
NodeCurveEditorContext::findElement(QTreeWidgetItem* item) const
{
    for (Elements::const_iterator it = _nodeElements.begin(); it != _nodeElements.end(); ++it) {
        if ( (*it)->getTreeItem() == item ) {
            return *it;
        }
    }

    return NULL;
}

std::list<CurveGuiPtr>
CurveEditor::findCurve(const KnobGuiPtr& knob,
                       int dimension) const
{
    KnobIPtr internalKnob = knob->getKnob();
    KnobHolder* holder = internalKnob->getHolder();

    assert(holder);
    EffectInstance* effect = dynamic_cast<EffectInstance*>(holder);

    std::list<CurveGuiPtr> ret;
    if (!effect) {
        // The editor lists only nodes' curves. The knob of another holder, such as a project
        // variable, gets a curve that is not shown, through which commands edit its animation.
        CurvePtr curve = knob->getCurve(ViewIdx(0), dimension);
        if (curve) {
            QString curveName = QString::fromUtf8(internalKnob->getLabel().c_str()) + QLatin1Char('.') + QString::fromUtf8(internalKnob->getDimensionName(dimension).c_str());
            ret.push_back(std::make_shared<KnobCurveGui>(getCurveWidget(), curve, knob, dimension, curveName, QColor(255, 255, 255), 1.));
        }
    } else {
        RotoCurveContextPtr roto = effect->getNode()->getCurveContext();
        if (roto && roto->isItemProxyKnob(internalKnob)) {
            for (std::list<RotoCurveEditorContext*>::const_iterator it = _imp->rotos.begin(); it != _imp->rotos.end(); ++it) {
                if (roto == (*it)->getNode()->getNode()->getCurveContext()) {
                    std::list<NodeCurveEditorElement*> elems = (*it)->findElement(knob, dimension);
                    if ( !elems.empty() ) {
                        for (std::list<NodeCurveEditorElement*>::iterator it2 = elems.begin(); it2 != elems.end(); ++it2) {
                            ret.push_back( (*it2)->getCurve() );
                        }

                        return ret;
                    }
                }
            }
        } else {
            for (std::list<NodeCurveEditorContext*>::const_iterator it = _imp->nodes.begin();
                 it != _imp->nodes.end(); ++it) {
                NodeCurveEditorElement* elem = (*it)->findElement(knob, dimension);
                if (elem) {
                    ret.push_back( elem->getCurve() );

                    return ret;
                }
            }
        }
    }

    return ret;
}

void
CurveEditor::hideCurve(const KnobGuiPtr& knob,
                       int dimension)
{
    if (NodeCurveEditorElement* elem = _imp->findNodeElement(knob, dimension)) {
        elem->getCurve()->setVisible(false);
        elem->getTreeItem()->setHidden(true);
        checkIfHiddenRecursivly(_imp->tree, elem->getTreeItem());
    }
    _imp->curveWidget->update();
}

void
CurveEditor::hideCurves(const KnobGuiPtr& knob)
{
    for (int i = 0; i < knob->getKnob()->getDimension(); ++i) {
        if (NodeCurveEditorElement* elem = _imp->findNodeElement(knob, i)) {
            elem->getCurve()->setVisible(false);
            elem->getTreeItem()->setHidden(true);
            checkIfHiddenRecursivly(_imp->tree, elem->getTreeItem());
        }
    }
    _imp->curveWidget->update();
}

void
CurveEditor::showCurve(const KnobGuiPtr& knob,
                       int dimension)
{
    NodeCurveEditorElement* elem = _imp->findNodeElement(knob, dimension);
    if (elem && !elem->isHiddenByFold() && isAnimatedOrReadOnly(*elem->getCurve())) {
        elem->getCurve()->setVisible(true);
        elem->getTreeItem()->setHidden(false);
        if (elem->getTreeItem()->parent()) {
            elem->getTreeItem()->parent()->setHidden(false);
            elem->getTreeItem()->parent()->setExpanded(true);
            if (elem->getTreeItem()->parent()->parent()) {
                elem->getTreeItem()->parent()->parent()->setHidden(false);
                elem->getTreeItem()->parent()->parent()->setExpanded(true);
            }
        }
    }
    _imp->curveWidget->update();
}

void
CurveEditor::showCurves(const KnobGuiPtr& knob)
{
    for (int i = 0; i < knob->getKnob()->getDimension(); ++i) {
        NodeCurveEditorElement* elem = _imp->findNodeElement(knob, i);
        if (elem && !elem->isHiddenByFold() && isAnimatedOrReadOnly(*elem->getCurve())) {
            elem->getCurve()->setVisible(true);
            elem->getTreeItem()->setHidden(false);
            if (elem->getTreeItem()->parent()) {
                elem->getTreeItem()->parent()->setHidden(false);
                elem->getTreeItem()->parent()->setExpanded(true);
                if (elem->getTreeItem()->parent()->parent()) {
                    elem->getTreeItem()->parent()->parent()->setHidden(false);
                    elem->getTreeItem()->parent()->parent()->setExpanded(true);
                }
            }
        }
    }
    _imp->curveWidget->update();
}

CurveWidget*
CurveEditor::getCurveWidget() const
{
    return _imp->curveWidget;
}

////RotoItemContext

struct RotoItemEditorContextPrivate
{
    CurveEditor* widget;
    RotoCurveEditorContext* context;
    RotoDrawableItemPtr curve;
    QTreeWidgetItem* nameItem;
    std::list<NodeCurveEditorElement*> knobs;

    RotoItemEditorContextPrivate(CurveEditor* widget,
                                 const RotoDrawableItemPtr& curve,
                                 RotoCurveEditorContext* context)
        : widget(widget)
        , context(context)
        , curve(curve)
        , nameItem(0)
        , knobs()
    {
    }
};

RotoItemEditorContext::RotoItemEditorContext(QTreeWidget* tree,
                                             CurveEditor* widget,
                                             const RotoDrawableItemPtr& curve,
                                             RotoCurveEditorContext* context)
    : _imp( new RotoItemEditorContextPrivate(widget, curve, context) )
{
    const std::list<KnobIPtr>& knobs = curve->getKnobs();

    _imp->nameItem = new QTreeWidgetItem( _imp->context->getItem() );
    QString name = QString::fromUtf8( _imp->curve->getLabel().c_str() );
    _imp->nameItem->setExpanded(true);
    _imp->nameItem->setText(0, name);

    RotoCurveContextPtr roto = context->getNode()->getNode()->getCurveContext();
    bool hasAtLeast1KnobWithACurveShown = false;

    for (std::list<KnobIPtr>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        createElementsForKnob(_imp->nameItem, KnobGuiPtr(), *it, widget, tree, roto, _imp->knobs, &hasAtLeast1KnobWithACurveShown);
    }
}

RotoItemEditorContext::~RotoItemEditorContext()
{
    delete _imp->nameItem;
    for (std::list<NodeCurveEditorElement*>::iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        delete *it;
    }
}

RotoDrawableItemPtr
RotoItemEditorContext::getRotoItem() const
{
    return _imp->curve;
}

QString
RotoItemEditorContext::getName() const
{
    return QString::fromUtf8( _imp->curve->getLabel().c_str() );
}

QTreeWidgetItem*
RotoItemEditorContext::getItem() const
{
    return _imp->nameItem;
}

RotoCurveContextPtr
RotoItemEditorContext::getContext() const
{
    return _imp->context->getNode()->getNode()->getCurveContext();
}

CurveEditor*
RotoItemEditorContext::getWidget() const
{
    return _imp->widget;
}

void
RotoItemEditorContext::onNameChanged(const QString & name)
{
    _imp->nameItem->setText(0, name);
}

static void
recursiveSelectElement(const std::list<NodeCurveEditorElement*>& elements,
                       QTreeWidgetItem* cur,
                       bool mustSelect,
                       std::vector<CurveGuiPtr> *curves)
{
    if (mustSelect) {
        for (std::list<NodeCurveEditorElement*>::const_iterator it = elements.begin(); it != elements.end(); ++it) {
            CurveGuiPtr curve = (*it)->getCurve();
            cur->setSelected(true);
            if (curve && !(*it)->isHiddenByFold() && isAnimatedOrReadOnly(*curve)) {
                curves->push_back(curve);
            }
        }
    } else {
        for (std::list<NodeCurveEditorElement*>::const_iterator it = elements.begin(); it != elements.end(); ++it) {
            if ( (*it)->getTreeItem() == cur ) {
                CurveGuiPtr curve = (*it)->getCurve();
                cur->setSelected(true);
                if (curve && isAnimatedOrReadOnly(*curve)) {
                    curves->push_back(curve);
                } else {
                    for (int i = 0; i < cur->childCount(); ++i) {
                        recursiveSelectElement(elements, cur->child(i), true, curves);
                    }
                }
                break;
            }
        }
    }
}

void
RotoItemEditorContext::recursiveSelect(QTreeWidgetItem* cur,
                                       bool mustSelect,
                                       std::vector<CurveGuiPtr> *curves)
{
    if (mustSelect) {
        cur->setSelected(true);
    }
    if (_imp->nameItem == cur) {
        cur->setSelected(true);
        recursiveSelectPoints(cur, true, curves);
        recursiveSelectElement(_imp->knobs, cur, true, curves);
    } else if (!recursiveSelectPoints(cur, false, curves)) {
        recursiveSelectElement(_imp->knobs, cur, false,  curves);
    }
}

const std::list<NodeCurveEditorElement*>&
RotoItemEditorContext::getElements() const
{
    return _imp->knobs;
}

NodeCurveEditorElement*
RotoItemEditorContext::findElement(const KnobGuiPtr& knob,
                                   int dimension) const
{
    const std::string& name = knob->getKnob()->getName();

    for (std::list<NodeCurveEditorElement*>::const_iterator it = _imp->knobs.begin(); it != _imp->knobs.end(); ++it) {
        if ( ( (*it)->getInternalKnob()->getName() == name ) && ( (*it)->getDimension() == dimension ) ) {
            return *it;
        }
    }

    return 0;
}

namespace {
struct ControlPointRow {
    QTreeWidgetItem* item;
    QTreeWidgetItem* coordItems[2];
    BezierCPCurveGuiPtr curves[2];
};
}

struct BezierEditorContextPrivate {
    QTreeWidget* tree;
    BezierWPtr bezier;
    std::list<ControlPointRow> points;
    // Point indices recorded before the shape replaces its points on clone, in 'points' order.
    std::list<int> indicesBeforeClone;

    BezierEditorContextPrivate(QTreeWidget* tree,
                               const BezierPtr& bezier)
        : tree(tree)
        , bezier(bezier)
        , points()
        , indicesBeforeClone()
    {
    }
};

BezierEditorContext::BezierEditorContext(QTreeWidget* tree,
                                         CurveEditor* widget,
                                         const BezierPtr& curve,
                                         RotoCurveEditorContext* context)
    : RotoItemEditorContext(tree, widget, std::dynamic_pointer_cast<RotoDrawableItem>(curve), context)
    , _imp(new BezierEditorContextPrivate(tree, curve))
{
    QObject::connect( curve.get(), SIGNAL(keyframeSet(double)), this, SLOT(onKeyframeAdded()) );
    QObject::connect( curve.get(), SIGNAL(keyframeRemoved(double)), this, SLOT(onKeyframeRemoved()) );
    QObject::connect(curve.get(), SIGNAL(aboutToClone()), this, SLOT(onShapeAboutToClone()));
    QObject::connect(curve.get(), SIGNAL(cloned()), this, SLOT(onShapeClonedRebindPoints()));
    QObject::connect(curve.get(), SIGNAL(controlPointRemoved()), this, SLOT(onControlPointRemoved()));
    QObject::connect(curve.get(), &Bezier::curveEditorPointsRequested, this, &BezierEditorContext::showControlPoints);
}

BezierEditorContext::~BezierEditorContext()
{
    CurveWidget* cw = getWidget()->getCurveWidget();

    for (std::list<ControlPointRow>::iterator it = _imp->points.begin(); it != _imp->points.end(); ++it) {
        cw->removeCurve(it->curves[0].get());
        cw->removeCurve(it->curves[1].get());
        // The rows are children of the shape row, which the base class deletes.
    }
}

void
BezierEditorContext::showControlPoints(const std::list<BezierCPPtr>& points,
                                       bool show)
{
    BezierPtr bezier = _imp->bezier.lock();

    if (!bezier) {
        return;
    }
    CurveWidget* cw = getWidget()->getCurveWidget();
    RotoCurveContextPtr roto = getContext();
    std::list<QTreeWidgetItem*> shownRows;

    for (std::list<BezierCPPtr>::const_iterator it = points.begin(); it != points.end(); ++it) {
        if (!*it || (*it)->isFeatherPoint() || (bezier->getControlPointIndex(*it) < 0)) {
            continue;
        }
        std::list<ControlPointRow>::iterator found = _imp->points.begin();
        for (; found != _imp->points.end(); ++found) {
            if (found->curves[0]->getControlPoint() == *it) {
                break;
            }
        }
        if (!show) {
            if (found != _imp->points.end()) {
                cw->removeCurve(found->curves[0].get());
                cw->removeCurve(found->curves[1].get());
                delete found->item;
                _imp->points.erase(found);
            }
            continue;
        }
        if (found != _imp->points.end()) {
            shownRows.push_back(found->item);
            continue;
        }
        ControlPointRow row;
        row.item = new QTreeWidgetItem(getItem());
        row.item->setExpanded(true);
        for (int d = 0; d < 2; ++d) {
            const QString coord = QString::fromUtf8(d == 0 ? "x" : "y");
            row.coordItems[d] = new QTreeWidgetItem(row.item);
            row.coordItems[d]->setText(0, coord);
            const QString name = tr("%1 Point %2 %3").arg(getName()).arg(bezier->getControlPointIndex(*it) + 1).arg(coord);
            row.curves[d] = std::make_shared<BezierCPCurveGui>(cw, bezier, *it, d, roto, name, QColor(255, 255, 255), 1);
            row.curves[d]->setVisible(false);
            cw->addCurveAndSetColor(row.curves[d]);
        }
        _imp->points.push_back(row);
        shownRows.push_back(row.item);
    }
    refreshPointLabels();

    if (!show) {
        if (_imp->points.empty()) {
            checkIfHiddenRecursivly(_imp->tree, getItem());
        }
        cw->update();

        return;
    }
    if (shownRows.empty()) {
        return;
    }
    for (QTreeWidgetItem* p = getItem(); p; p = p->parent()) {
        p->setHidden(false);
        p->setExpanded(true);
    }
    // Selecting the rows plots their curves.
    _imp->tree->clearSelection();
    for (std::list<QTreeWidgetItem*>::iterator it = shownRows.begin(); it != shownRows.end(); ++it) {
        (*it)->setSelected(true);
    }
    _imp->tree->scrollToItem(shownRows.front());
}

std::list<BezierCPCurveGuiPtr>
BezierEditorContext::getControlPointCurves() const
{
    std::list<BezierCPCurveGuiPtr> ret;

    for (std::list<ControlPointRow>::const_iterator it = _imp->points.begin(); it != _imp->points.end(); ++it) {
        ret.push_back(it->curves[0]);
        ret.push_back(it->curves[1]);
    }

    return ret;
}

void
BezierEditorContext::refreshPointLabels()
{
    BezierPtr bezier = _imp->bezier.lock();

    if (!bezier) {
        return;
    }
    for (std::list<ControlPointRow>::iterator it = _imp->points.begin(); it != _imp->points.end(); ++it) {
        int index = bezier->getControlPointIndex(it->curves[0]->getControlPoint());
        it->item->setText(0, tr("Point %1").arg(index + 1));
    }
}

void
BezierEditorContext::onShapeAboutToClone()
{
    BezierPtr bezier = _imp->bezier.lock();

    _imp->indicesBeforeClone.clear();
    for (std::list<ControlPointRow>::iterator it = _imp->points.begin(); it != _imp->points.end(); ++it) {
        _imp->indicesBeforeClone.push_back(bezier ? bezier->getControlPointIndex(it->curves[0]->getControlPoint()) : -1);
    }
}

void
BezierEditorContext::onShapeClonedRebindPoints()
{
    BezierPtr bezier = _imp->bezier.lock();
    CurveWidget* cw = getWidget()->getCurveWidget();

    if (bezier && (_imp->indicesBeforeClone.size() == _imp->points.size())) {
        const int count = (int)bezier->getControlPoints().size();
        std::list<int>::iterator index = _imp->indicesBeforeClone.begin();
        for (std::list<ControlPointRow>::iterator it = _imp->points.begin(); it != _imp->points.end(); ++index) {
            if ((*index < 0) || (*index >= count)) {
                cw->removeCurve(it->curves[0].get());
                cw->removeCurve(it->curves[1].get());
                delete it->item;
                it = _imp->points.erase(it);
                continue;
            }
            BezierCPPtr cp = bezier->getControlPointAtIndex(*index);
            it->curves[0]->setControlPoint(cp);
            it->curves[1]->setControlPoint(cp);
            ++it;
        }
    }
    _imp->indicesBeforeClone.clear();
    refreshPointLabels();
    onShapeCloned();
}

void
BezierEditorContext::onControlPointRemoved()
{
    BezierPtr bezier = _imp->bezier.lock();
    CurveWidget* cw = getWidget()->getCurveWidget();

    for (std::list<ControlPointRow>::iterator it = _imp->points.begin(); it != _imp->points.end();) {
        if (!bezier || (bezier->getControlPointIndex(it->curves[0]->getControlPoint()) < 0)) {
            cw->removeCurve(it->curves[0].get());
            cw->removeCurve(it->curves[1].get());
            delete it->item;
            it = _imp->points.erase(it);
        } else {
            ++it;
        }
    }
    refreshPointLabels();
    cw->update();
}

bool
BezierEditorContext::recursiveSelectPoints(QTreeWidgetItem* cur,
                                           bool all,
                                           std::vector<CurveGuiPtr>* curves)
{
    for (std::list<ControlPointRow>::iterator it = _imp->points.begin(); it != _imp->points.end(); ++it) {
        if (all || (cur == it->item)) {
            it->item->setSelected(true);
            for (int d = 0; d < 2; ++d) {
                it->coordItems[d]->setSelected(true);
                curves->push_back(it->curves[d]);
            }
            if (!all) {
                return true;
            }
            continue;
        }
        for (int d = 0; d < 2; ++d) {
            if (cur == it->coordItems[d]) {
                cur->setSelected(true);
                curves->push_back(it->curves[d]);

                return true;
            }
        }
    }

    return false;
}

////// Stroke

struct StrokeEditorContextPrivate
{
    CurveEditor* widget;
    RotoCurveEditorContext* context;
    RotoStrokeItemPtr curve;
    QTreeWidgetItem* nameItem;
    std::list<NodeCurveEditorElement*> knobs;
    bool doDeleteItem;

    StrokeEditorContextPrivate(CurveEditor* widget,
                               const RotoStrokeItemPtr& curve,
                               RotoCurveEditorContext* context)
        : widget(widget)
        , context(context)
        , curve(curve)
        , nameItem(0)
        , knobs()
        , doDeleteItem(true)
    {
    }
};

////////RotoContext
struct RotoCurveEditorContextPrivate
{
    CurveEditor* widget;
    QTreeWidget* tree;
    NodeGuiPtr node;
    QTreeWidgetItem* nameItem;
    bool hostHasKnobCurves;
    std::list<RotoItemEditorContext* > curves;

    void updateHostRowVisibility()
    {
        nameItem->setHidden(!hostHasKnobCurves && curves.empty());
    }

    RotoCurveEditorContextPrivate(CurveEditor* widget,
                                  QTreeWidget* tree,
                                  const NodeGuiPtr& node)
        : widget(widget)
        , tree(tree)
        , node(node)
        , nameItem(0)
        , hostHasKnobCurves(false)
        , curves()
    {
    }
};

RotoCurveEditorContext::RotoCurveEditorContext(CurveEditor* widget,
                                               QTreeWidget* tree,
                                               const NodeGuiPtr& node,
                                               QTreeWidgetItem* nodeItem,
                                               bool hostHasKnobCurves)
    : _imp(new RotoCurveEditorContextPrivate(widget, tree, node))
{
    RotoCurveContextPtr rotoCtx = node->getNode()->getCurveContext();

    assert(rotoCtx && nodeItem);

    _imp->nameItem = nodeItem;
    _imp->hostHasKnobCurves = hostHasKnobCurves;
    QObject::connect( rotoCtx.get(), SIGNAL(itemRemoved(RotoItemPtr,int)), this,
                      SLOT(onItemRemoved(RotoItemPtr,int)) );
    QObject::connect( rotoCtx.get(), SIGNAL(itemInserted(int,int)), this, SLOT(itemInserted(int,int)) );
    QObject::connect( rotoCtx.get(), SIGNAL(itemLabelChanged(RotoItemPtr)), this, SLOT(onItemNameChanged(RotoItemPtr)) );
    std::list<RotoDrawableItemPtr> curves = rotoCtx->getCurvesByRenderOrder();

    for (std::list<RotoDrawableItemPtr>::iterator it = curves.begin(); it != curves.end(); ++it) {
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        RotoStrokeItemPtr isStroke = std::dynamic_pointer_cast<RotoStrokeItem>(*it);
        if (isBezier) {
            BezierEditorContext* c = new BezierEditorContext(tree, widget, isBezier, this);
            _imp->curves.push_back(c);
        } else if (isStroke) {
            RotoItemEditorContext* c = new RotoItemEditorContext(tree, widget, isStroke, this);
            _imp->curves.push_back(c);
        }
    }
    _imp->updateHostRowVisibility();
}

RotoCurveEditorContext::~RotoCurveEditorContext()
{
    for (std::list<RotoItemEditorContext*>::iterator it = _imp->curves.begin(); it != _imp->curves.end(); ++it) {
        delete *it;
    }
}

void
RotoCurveEditorContext::setVisible(bool visible)
{
    for (std::list<RotoItemEditorContext*>::iterator it = _imp->curves.begin(); it != _imp->curves.end(); ++it) {
        (*it)->getItem()->setHidden(!visible);
    }
    // The node row is shared with the host's knob rows, which have already been filtered.
    _imp->nameItem->setHidden(!visible);
}

NodeGuiPtr
RotoCurveEditorContext::getNode() const
{
    return _imp->node;
}

QTreeWidgetItem*
RotoCurveEditorContext::getItem() const
{
    return _imp->nameItem;
}

void
RotoItemEditorContext::onKeyframeAdded()
{
    _imp->widget->getCurveWidget()->refreshDisplayedTangents();
    _imp->widget->getCurveWidget()->update();
}

void
RotoItemEditorContext::onKeyframeRemoved()
{
    _imp->widget->getCurveWidget()->refreshDisplayedTangents();
    _imp->widget->getCurveWidget()->update();
}

void
RotoItemEditorContext::onShapeCloned()
{
    _imp->widget->getCurveWidget()->refreshDisplayedTangents();
    _imp->widget->getCurveWidget()->update();
}

void
RotoCurveEditorContext::onItemNameChanged(const RotoItemPtr& item)
{
    for (std::list<RotoItemEditorContext*>::iterator it = _imp->curves.begin(); it != _imp->curves.end(); ++it) {
        if ( (*it)->getRotoItem() == item ) {
            (*it)->onNameChanged( QString::fromUtf8( item->getLabel().c_str() ) );
        }
    }
}

void
RotoCurveEditorContext::onItemRemoved(const RotoItemPtr& item,
                                      int)
{
    for (std::list<RotoItemEditorContext*>::iterator it = _imp->curves.begin(); it != _imp->curves.end(); ++it) {
        if ( (*it)->getRotoItem() == item ) {
            const int selectedBefore = _imp->tree->selectedItems().size();
            const bool wasBlocked = _imp->tree->blockSignals(true);
            RotoItemEditorContext* removed = *it;
            _imp->curves.erase(it);
            delete removed;
            _imp->updateHostRowVisibility();
            _imp->tree->blockSignals(wasBlocked);
            if (!wasBlocked && (_imp->tree->selectedItems().size() != selectedBefore)) {
                _imp->widget->onItemSelectionChanged();
            }

            return;
        }
    }
}

void
RotoCurveEditorContext::itemInserted(int,
                                     int)
{
    RotoCurveContextPtr roto = _imp->node->getNode()->getCurveContext();

    assert(roto);
    RotoItemPtr item = roto->getLastInsertedItem();
    BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(item);
    RotoStrokeItemPtr isStroke = std::dynamic_pointer_cast<RotoStrokeItem>(item);
    if (isBezier) {
        BezierEditorContext* b = new BezierEditorContext(_imp->tree, _imp->widget, isBezier, this);
        _imp->curves.push_back(b);
    } else if (isStroke) {
        RotoItemEditorContext* b = new RotoItemEditorContext(_imp->tree, _imp->widget, isStroke, this);
        _imp->curves.push_back(b);
    }
    _imp->updateHostRowVisibility();
}

void
RotoCurveEditorContext::recursiveSelectRoto(QTreeWidgetItem* cur,
                                            std::vector<CurveGuiPtr> *curves)
{
    if (cur == _imp->nameItem) {
        cur->setSelected(true);
        for (std::list<RotoItemEditorContext*>::iterator it = _imp->curves.begin(); it != _imp->curves.end(); ++it) {
            (*it)->recursiveSelect( (*it)->getItem(), true, curves );
        }
    } else {
        for (std::list<RotoItemEditorContext*>::iterator it = _imp->curves.begin(); it != _imp->curves.end(); ++it) {
            (*it)->recursiveSelect(cur, false, curves);
        }
    }
}

const std::list<RotoItemEditorContext*>&
RotoCurveEditorContext::getElements() const
{
    return _imp->curves;
}

std::list<NodeCurveEditorElement*>
RotoCurveEditorContext::findElement(const KnobGuiPtr& knob,
                                    int dimension) const
{
    std::list<NodeCurveEditorElement*> ret;
    KnobHolder* holder = knob->getKnob()->getHolder();

    if (!holder) {
        return ret;
    }

    EffectInstance* effect = dynamic_cast<EffectInstance*>(holder);
    if (!effect) {
        return ret;
    }

    RotoCurveContextPtr roto = effect->getNode()->getCurveContext();
    if (!roto) {
        return ret;
    }

    std::list<RotoDrawableItemPtr> selectedBeziers = roto->getSelectedCurves();

    for (std::list<RotoItemEditorContext*>::const_iterator it = _imp->curves.begin(); it != _imp->curves.end(); ++it) {
        for (std::list<RotoDrawableItemPtr>::iterator it2 = selectedBeziers.begin(); it2 != selectedBeziers.end(); ++it2) {
            if ( *it2 == (*it)->getRotoItem() ) {
                NodeCurveEditorElement* found = (*it)->findElement(knob, dimension);
                if (found) {
                    ret.push_back(found);
                }
                break;
            }
        }
    }

    return ret;
}

void
CurveEditor::keyPressEvent(QKeyEvent* e)
{
    Qt::KeyboardModifiers modifiers = e->modifiers();
    Qt::Key key = (Qt::Key)e->key();
    bool accept = true;

    if ( isKeybind(kShortcutGroupViewer, kShortcutIDActionFitViewer, modifiers, key) ) {
        _imp->filterEdit->setFocus();
    } else if (showCurveViewerInputForKey(e)) {
        // A curve network's Curve Viewer took the key.
    } else {
        accept = false;
    }
    if (accept) {
        takeClickFocus();
        e->accept();
    } else {
        handleUnCaughtKeyPressEvent(e);
        QWidget::keyPressEvent(e);
    }
}

void
CurveEditor::keyReleaseEvent(QKeyEvent* e)
{
    handleUnCaughtKeyUpEvent(e);
    QWidget::keyReleaseEvent(e);
}

void
CurveEditor::enterEvent(QEnterEvent* e)
{
    enterEventBase();
    QWidget::enterEvent(e);
}

void
CurveEditor::leaveEvent(QEvent* e)
{
    leaveEventBase();
    QWidget::leaveEvent(e);
}

void
CurveEditor::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    setCurveNetsShown(true);
}

void
CurveEditor::hideEvent(QHideEvent* e)
{
    QWidget::hideEvent(e);
    // A minimized window hides its widgets this way too, though isVisible() stays true.
    setCurveNetsShown(false);
}

void
CurveEditor::setCurveNetsShown(bool shown)
{
    for (const auto& curveNet : _imp->curveNetsByGui) {
        curveNet.second.context->setEditorShown(shown);
    }
}

void
CurveEditor::onInputEventCalled()
{
    takeClickFocus();
}

CurveGuiPtr
CurveEditor::getSelectedCurve() const
{
    return _imp->selectedKnobCurve.lock();
}

void
CurveEditor::setSelectedCurve(const CurveGuiPtr& curve)
{
    KnobCurveGuiPtr knobCurve = std::dynamic_pointer_cast<KnobCurveGui>(curve);

    // A read-only plot clears the selected knob curve: the expression line and the loop, negate and
    // reverse actions would otherwise edit a curve that no longer looks selected.
    if (curve && !knobCurve && curve->isEditable()) {
        return;
    }

    _imp->selectedKnobCurve = knobCurve;

    if (knobCurve) {
        std::stringstream ss;
        KnobIPtr knob = knobCurve->getInternalKnob();
        assert(knob);
        KnobHolder* holder = knob->getHolder();
        if (holder) {
            EffectInstance* effect = dynamic_cast<EffectInstance*>(holder);
            assert(effect);
            if (effect) {
                ss << effect->getNode()->getFullyQualifiedName();
                ss << '.';
                ss << knob->getName();
                if ((knob->getDimension() > 1) && !isFoldedKnobDimensionZero(knobCurve.get())) {
                    ss << '.';
                    ss << knob->getDimensionName( knobCurve->getDimension() );
                }
                _imp->knobLabel->setText( QString::fromUtf8( ss.str().c_str() ) );
                _imp->knobLabel->setAltered(false);
                std::string expr = knob->getExpression( knobCurve->getDimension() );
                if ( !expr.empty() ) {
                    _imp->knobLineEdit->setText( QString::fromUtf8( expr.c_str() ) );
                    double v = knob->getValueAtWithExpression( getGui()->getApp()->getTimeLine()->currentFrame(), ViewIdx(0), knobCurve->getDimension() );
                    _imp->resultLabel->setText( QString::fromUtf8("= ") + QString::number(v) );
                } else {
                    _imp->knobLineEdit->clear();
                    _imp->resultLabel->setText( QString::fromUtf8("= ") );
                }
                _imp->knobLineEdit->setReadOnly_NoFocusRect(false);
                _imp->resultLabel->setAltered(false);

                return;
            }
        }
    }
    _imp->knobLabel->setText( tr("No curve selected") );
    _imp->knobLabel->setAltered(true);
    _imp->knobLineEdit->clear();
    _imp->knobLineEdit->setReadOnly_NoFocusRect(true);
    _imp->resultLabel->setText( QString::fromUtf8("= ") );
    _imp->resultLabel->setAltered(true);
} // CurveEditor::setSelectedCurve

bool
CurveEditor::isFoldedKnobDimensionZero(const CurveGui* curve) const
{
    if (!curve) {
        return false;
    }
    for (std::list<NodeCurveEditorContext*>::const_iterator it = _imp->nodes.begin(); it != _imp->nodes.end(); ++it) {
        const NodeCurveEditorContext::Elements& elems = (*it)->getElements();
        for (NodeCurveEditorContext::Elements::const_iterator it2 = elems.begin(); it2 != elems.end(); ++it2) {
            if ((*it2)->getCurve().get() == curve) {
                return (*it2)->isFoldedKnobDimensionZero();
            }
        }
    }
    for (std::list<RotoCurveEditorContext*>::const_iterator it = _imp->rotos.begin(); it != _imp->rotos.end(); ++it) {
        const std::list<RotoItemEditorContext*>& items = (*it)->getElements();
        for (std::list<RotoItemEditorContext*>::const_iterator it2 = items.begin(); it2 != items.end(); ++it2) {
            const std::list<NodeCurveEditorElement*>& elems = (*it2)->getElements();
            for (std::list<NodeCurveEditorElement*>::const_iterator it3 = elems.begin(); it3 != elems.end(); ++it3) {
                if ((*it3)->getCurve().get() == curve) {
                    return (*it3)->isFoldedKnobDimensionZero();
                }
            }
        }
    }

    return false;
}

void
CurveEditor::setFoldStateHeld(bool held)
{
    _imp->foldStateHeld = held;
}

bool
CurveEditor::isFoldStateHeld() const
{
    return _imp->foldStateHeld;
}

void
CurveEditor::refreshCurrentExpression()
{
    KnobCurveGuiPtr curve = _imp->selectedKnobCurve.lock();

    if (!curve) {
        return;
    }
    KnobIPtr knob = curve->getInternalKnob();
    std::string expr = knob->getExpression( curve->getDimension() );
    double v = knob->getValueAtWithExpression( getGui()->getApp()->getTimeLine()->currentFrame(), ViewIdx(0), curve->getDimension() );
    _imp->knobLineEdit->setText( QString::fromUtf8( expr.c_str() ) );
    _imp->resultLabel->setText( QString::fromUtf8("= ") + QString::number(v) );
}

void
CurveEditor::setSelectedCurveExpression(const QString& expression)
{
    KnobCurveGuiPtr curve = _imp->selectedKnobCurve.lock();

    if (!curve) {
        return;
    }

    std::string expr = expression.toStdString();
    KnobGuiPtr knobgui = curve->getKnobGui();
    assert(knobgui);
    if (!knobgui) {
        throw std::logic_error("CurveEditor::setSelectedCurveExpression: knobgui is NULL");
    }
    KnobIPtr knob = knobgui->getKnob();
    assert(knob);
    if (!knob) {
        throw std::logic_error("CurveEditor::setSelectedCurveExpression: knob is NULL");
    }
    int dim = curve->getDimension();
    std::string exprResult;
    if ( !expr.empty() ) {
        try {
            knob->validateExpression(expr, dim, false, &exprResult);
        } catch (...) {
            _imp->resultLabel->setText( tr("Error") );

            return;
        }
    }
    UndoScope scope;
    scope.touchKnob(knob);
    scope.ownByOnlyTouched();
    pushUndoCommand(new SetExpressionCommand(knob, false, dim, expr), scope);
}

void
CurveEditor::onExprLineEditFinished()
{
    setSelectedCurveExpression( _imp->knobLineEdit->text() );
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_CurveEditor.cpp"
