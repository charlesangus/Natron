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

#include <list>
#include <map>
#include <stdexcept>
#include <vector>

GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QCheckBox>
#include <QKeyEvent>
#include <QRegularExpression>
#include <QThread>
#include <QUndoCommand>
#include <QVBoxLayout>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Anchor.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/OutputSchedulerThread.h" // RenderEngine
#include "Engine/Project.h"
#include "Engine/RotoLayer.h"
#include "Engine/Settings.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Engine/ViewerProcess.h"

#include "Gui/BackdropGui.h"
#include "Gui/DialogButtonBox.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/KnobGui.h"
#include "Gui/Label.h"
#include "Gui/LineEdit.h"
#include "Gui/NodeClipBoard.h"
#include "Gui/NodeGui.h"
#include "Gui/TabWidget.h"
#include "Gui/ViewerTab.h"

#include "Global/QtCompat.h"

#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
class HideInputsKnobCommand
    : public QUndoCommand {
public:
    HideInputsKnobCommand(const NodePtr& node,
                          bool hidden,
                          QUndoCommand* parent)
        : QUndoCommand(parent)
        , _node(node)
        , _hidden(hidden)
    {
    }

    virtual void undo() OVERRIDE FINAL
    {
        set(!_hidden);
    }

    virtual void redo() OVERRIDE FINAL
    {
        set(_hidden);
    }

private:
    void set(bool hidden)
    {
        const NodePtr node = _node.lock();

        if (node) {
            node->setHideInputsKnobValue(hidden);
        }
    }

    NodeWPtr _node;
    bool _hidden;
};
} // anonymous namespace

void
NodeGraph::toggleHideInputs()
{
    // A copy, as replacing a Dot changes the selection.
    const NodesGuiList selectedNodes = getSelectedNodes();

    if ( selectedNodes.empty() ) {
        Notifications::warning(tr("Hide Inputs").toStdString(), tr("You must select a node first").toStdString());

        return;
    }

    QUndoCommand* replaceDots = new QUndoCommand(tr("Hide Inputs"));
    NodesGuiList touched;
    std::list<std::pair<NodeGuiPtr, bool>> toggled;

    for (NodesGuiList::const_iterator it = selectedNodes.begin(); it != selectedNodes.end(); ++it) {
        const NodePtr node = (*it)->getNode();
        const std::string pluginID = node->getPluginID();
        // A link's input is never drawn, so showing it turns the link back into the Dot it was made from.
        if ((pluginID == PLUGINID_NATRON_LINK) || (pluginID == PLUGINID_NATRON_LOCALLINK)) {
            replaceLinkByDot(*it, replaceDots, &touched);
            continue;
        }
        const bool hidden = !node->getHideInputsKnobValue();
        // Hiding a wired Dot's input is how a link is made by hand, so the Dot becomes one; a dot
        // anchor stays, as its links would lose it.
        if (hidden && (pluginID == PLUGINID_NATRON_DOT) && !Anchor::isDotAnchor(node) && replaceDotByLink(*it, replaceDots, &touched)) {
            continue;
        }
        node->setHideInputsKnobValue(hidden);
        toggled.push_back(std::make_pair(*it, hidden));
    }
    if (replaceDots->childCount() > 0) {
        // Undo must restore the whole selection, not only the swapped Dots and links.
        for (std::list<std::pair<NodeGuiPtr, bool>>::const_iterator it = toggled.begin(); it != toggled.end(); ++it) {
            new HideInputsKnobCommand(it->first->getNode(), it->second, replaceDots);
            touched.push_back(it->first);
        }
        pushUndoCommand(replaceDots, touched);
    } else {
        delete replaceDots;
    }
}

NodesGuiList
NodeGraph::getNodesWithinBackdrop(const NodeGuiPtr& bd) const
{
    BackdropGui* isBd = dynamic_cast<BackdropGui*>( bd.get() );

    if (!isBd) {
        return NodesGuiList();
    }

    QRectF bbox = bd->mapToScene(bd->bodyRect()).boundingRect();
    NodesGuiList ret;
    QMutexLocker l(&_imp->_nodesMutex);

    for (NodesGuiList::const_iterator it = _imp->_nodes.begin(); it != _imp->_nodes.end(); ++it) {
        QRectF nodeBbox = (*it)->mapToScene((*it)->bodyRect()).boundingRect();
        if ( bbox.contains(nodeBbox) ) {
            ret.push_back(*it);
        }
    }

    return ret;
}

void
NodeGraph::refreshNodesKnobsAtTime(bool onlyTimeEvaluationKnobs,
                                   SequenceTime time)
{
    ///Refresh all knobs at the current time
    for (NodesGuiList::iterator it = _imp->_nodes.begin(); it != _imp->_nodes.end(); ++it) {
        (*it)->refreshKnobsAfterTimeChange(onlyTimeEvaluationKnobs, time);
    }
}

void
NodeGraph::refreshAllKnobsGui()
{
    for (NodesGuiList::iterator it = _imp->_nodes.begin(); it != _imp->_nodes.end(); ++it) {
        if ( (*it)->isSettingsPanelVisible() ) {
            const std::list<std::pair<KnobIWPtr, KnobGuiPtr> > & knobs = (*it)->getKnobs();

            for (std::list<std::pair<KnobIWPtr, KnobGuiPtr> >::const_iterator it2 = knobs.begin(); it2 != knobs.end(); ++it2) {
                KnobIPtr knob = it2->first.lock();
                if ( !knob->getIsSecret() ) {
                    for (int i = 0; i < knob->getDimension(); ++i) {
                        if ( knob->isAnimated(i) ) {
                            it2->second->onInternalValueChanged(ViewSpec::all(), i, eValueChangedReasonPluginEdited);
                            it2->second->onAnimationLevelChanged(ViewSpec::all(), i);
                        }
                    }
                }
            }
        }
    }
}

void
NodeGraph::focusInEvent(QFocusEvent* e)
{
    QGraphicsView::focusInEvent(e);

    if ( getGui() ) {
        getGui()->setLastSelectedGraph(this);
    }
}

void
NodeGraph::focusOutEvent(QFocusEvent* e)
{
    if (_imp->_bendPointsVisible) {
        _imp->setNodesBendPointsVisible(false);
    }
    cancelSplice();
    _imp->_kissAiming = false;
    clearKissPreview();
    if (_imp->_evtState == eEventStateCutting) {
        clearCutLine();
        _imp->_evtState = eEventStateNone;
        update();
    }
    dropPickedUpArrow();
    QGraphicsView::focusOutEvent(e);
}

void
NodeGraph::toggleSelectedNodesEnabled()
{
    _imp->toggleSelectedNodesEnabled();
}

bool
NodeGraph::areKnobLinksVisible() const
{
    return _imp->_knobLinksVisible;
}

void
NodeGraph::popFindDialog(const QPoint& p)
{
    QPoint realPos = p;
    FindNodeDialog* dialog = new FindNodeDialog(this, this);

    if ( (realPos.x() == 0) && (realPos.y() == 0) ) {
        QPoint global = QCursor::pos();
        QSize sizeH = dialog->sizeHint();
        global.rx() -= sizeH.width() / 2;
        global.ry() -= sizeH.height() / 2;
        realPos = global;
    }

    QObject::connect( dialog, SIGNAL(rejected()), this, SLOT(onFindNodeDialogFinished()) );
    QObject::connect( dialog, SIGNAL(accepted()), this, SLOT(onFindNodeDialogFinished()) );
    dialog->move( realPos.x(), realPos.y() );
    dialog->raise();
    dialog->show();
}

void
NodeGraph::findAnchor()
{
    popAnchorMenu(true, QCursor::pos());
}

void
NodeGraph::linkToAnchor()
{
    popAnchorMenu(false, QCursor::pos());
}

void
NodeGraph::renameNode()
{
    NodeGuiPtr node;

    if (_imp->_selection.size() == 1) {
        node = _imp->_selection.front();
    } else {
        Notifications::error(tr("Rename node").toStdString(), tr("You must select exactly 1 node to rename.").toStdString());

        return;
    }

    assert(node);

    if (Anchor::isAnchor(node->getNode())) {
        editAnchor(node);

        return;
    }

    QPointF realPos = node->getPos_mt_safe();
    //qDebug() << "getPos" << realPos.x() << realPos.y();
    realPos = node->mapFromParent(realPos);
    //qDebug() << "fromParent" << realPos.x() << realPos.y();
    realPos = node->mapToScene(realPos);
    QPoint global = this->mapFromScene(realPos);
    global = this->mapToGlobal(global);
    //qDebug() << "toGlobal" << global.x() << global.y();
    EditNodeNameDialog* dialog = new EditNodeNameDialog(node, this);

    {
        QSize sizeH = dialog->sizeHint();
        global.rx() -= sizeH.width() / 2;
        global.ry() += sizeH.height() / 2;
        realPos = global;
        //qDebug() << realPos.x() << realPos.y();
    }
    QObject::connect( dialog, SIGNAL(rejected()), this, SLOT(onNodeNameEditDialogFinished()) );
    QObject::connect( dialog, SIGNAL(accepted()), this, SLOT(onNodeNameEditDialogFinished()) );
    dialog->move( realPos.x(), realPos.y() );
    dialog->raise();
    dialog->show();
    // A window manager need not focus a new frameless window, and the keys typed would then
    // reach the graph as shortcuts.
    dialog->activateWindow();
}

void
NodeGraph::onFindNodeDialogFinished()
{
    FindNodeDialog* dialog = qobject_cast<FindNodeDialog*>( sender() );

    if (dialog) {
        dialog->deleteLater();
    }
}

struct FindNodeDialogPrivate
{
    NodeGraph* graph;
    QString currentFilter;
    NodesGuiList nodeResults;
    int currentFindIndex;
    QVBoxLayout* mainLayout;
    Label* label;
    QCheckBox* matchWhole;
    QCheckBox* caseSensitivity;
    Label* resultLabel;
    LineEdit* filter;
    DialogButtonBox* buttons;
    QPushButton* nextButton;


    FindNodeDialogPrivate(NodeGraph* graph)
        : graph(graph)
        , currentFilter()
        , nodeResults()
        , currentFindIndex(-1)
        , mainLayout(0)
        , label(0)
        , matchWhole(0)
        , caseSensitivity(0)
        , resultLabel(0)
        , filter(0)
        , buttons(0)
        , nextButton(0)
    {
    }
};

FindNodeDialog::FindNodeDialog(NodeGraph* graph,
                               QWidget* parent)
    : QDialog(parent)
    , _imp( new FindNodeDialogPrivate(graph) )
{
    setWindowFlags(Qt::Popup);

    _imp->mainLayout = new QVBoxLayout(this);
    _imp->mainLayout->setContentsMargins(0, 0, 0, 0);

    _imp->label = new Label(tr("Select all nodes matching:"), this);
    //_imp->label->setFont(QFont(appFont,appFontSize));
    _imp->mainLayout->addWidget(_imp->label);

    _imp->filter = new LineEdit(this);
    _imp->filter->setToolTip( tr("Search pattern. May contain wildcards:\n"
                                 "? Matches any single character.\n"
                                 "* Matches zero or more of any characters.\n"
                                 "[...] Matches any character within the set in square brackets.") );
    QObject::connect( _imp->filter, SIGNAL(editingFinished()), this, SLOT(updateFindResultsWithCurrentFilter()) );
    QObject::connect( _imp->filter, SIGNAL(textEdited(QString)), this, SLOT(updateFindResults(QString)) );

    _imp->mainLayout->addWidget(_imp->filter);

    _imp->matchWhole = new QCheckBox(tr("Match whole pattern"), this);
    _imp->filter->setToolTip( tr("When checked, the given pattern must match the whole node name.") );
    _imp->matchWhole->setChecked(false);
    QObject::connect( _imp->matchWhole, SIGNAL(toggled(bool)), this, SLOT(forceUpdateFindResults()) );
    _imp->mainLayout->addWidget(_imp->matchWhole);

    _imp->caseSensitivity = new QCheckBox(tr("Case sensitive"), this);
    _imp->caseSensitivity->setChecked(false);
    QObject::connect( _imp->caseSensitivity, SIGNAL(toggled(bool)), this, SLOT(forceUpdateFindResults()) );
    _imp->mainLayout->addWidget(_imp->caseSensitivity);


    _imp->resultLabel = new Label(this);
    _imp->mainLayout->addWidget(_imp->resultLabel);
    //_imp->resultLabel->setFont(QFont(appFont,appFontSize));

    _imp->buttons = new DialogButtonBox(QDialogButtonBox::NoButton, Qt::Horizontal, this);
    _imp->nextButton = _imp->buttons->addButton(tr("&Next"), QDialogButtonBox::ActionRole);
    QObject::connect( _imp->buttons, SIGNAL(clicked(QAbstractButton*)), this, SLOT(onButtonClicked(QAbstractButton*)) );

    _imp->mainLayout->addWidget(_imp->buttons);
    _imp->filter->setFocus();

    selectNextResult();
}

FindNodeDialog::~FindNodeDialog()
{
}

void
FindNodeDialog::updateFindResults(const QString& filter)
{
    if (filter == _imp->currentFilter) {
        return;
    }

    _imp->currentFilter = filter;
    _imp->currentFindIndex = 0;
    _imp->nodeResults.clear();

    _imp->graph->deselect();

    if ( _imp->currentFilter.isEmpty() ) {
        _imp->resultLabel->setText( QString() );
        selectNextResult();

        return;
    }
    Qt::CaseSensitivity sensitivity = _imp->caseSensitivity->isChecked() ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const NodesGuiList& activeNodes = _imp->graph->getAllActiveNodes();
    // wildcardToRegularExpression() anchors, which is what exactMatch() did.
    QRegularExpression exp(QRegularExpression::wildcardToRegularExpression(
                               _imp->matchWhole->isChecked() ? filter :
                               ( QChar::fromLatin1('*') + filter + QChar::fromLatin1('*') ) ),
                           sensitivity == Qt::CaseInsensitive ?
                           QRegularExpression::CaseInsensitiveOption :
                           QRegularExpression::NoPatternOption);

    if ( exp.isValid() ) {
        for (NodesGuiList::const_iterator it = activeNodes.begin(); it != activeNodes.end(); ++it) {
            if ( (*it)->isVisible() && exp.match( QString::fromUtf8( (*it)->getNode()->getLabel().c_str() ) ).hasMatch() ) {
                _imp->nodeResults.push_back(*it);
            }
        }

        if ( ( _imp->nodeResults.size() ) == 0 ) {
            _imp->resultLabel->setText( QString() );
        }
    }

    selectNextResult();
}

void
FindNodeDialog::selectNextResult()
{
    if ( _imp->currentFindIndex >= (int)( _imp->nodeResults.size() ) ) {
        _imp->currentFindIndex = 0;
    }

    _imp->buttons->setEnabled(_imp->nodeResults.size() > 1);

    if ( _imp->nodeResults.empty() ) {
        return;
    }

    NodesGuiList::iterator it = _imp->nodeResults.begin();
    std::advance(it, _imp->currentFindIndex);

    _imp->graph->selectNode(*it, false);
    _imp->graph->centerOnItem( it->get() );


    QString text = QString::fromUtf8("Selecting result %1 of %2").arg(_imp->currentFindIndex + 1).arg( _imp->nodeResults.size() );
    _imp->resultLabel->setText(text);


    ++_imp->currentFindIndex;
}

void
FindNodeDialog::updateFindResultsWithCurrentFilter()
{
    updateFindResults( _imp->filter->text() );
}

void
FindNodeDialog::forceUpdateFindResults()
{
    _imp->currentFilter.clear();
    updateFindResultsWithCurrentFilter();
}

void
FindNodeDialog::onButtonClicked(QAbstractButton* button)
{
    if (button == (QAbstractButton*)_imp->nextButton) {
        QString filterText = _imp->filter->text();

        if (_imp->currentFilter != filterText) {
            updateFindResults(filterText);
        } else {
            selectNextResult();
        }
    }
}

void
FindNodeDialog::keyPressEvent(QKeyEvent* e)
{
    if ( (e->key() == Qt::Key_Return) || (e->key() == Qt::Key_Enter) ) {
        selectNextResult();
        _imp->filter->setFocus();
    } else if (e->key() == Qt::Key_Escape) {
        reject();
    } else {
        QDialog::keyPressEvent(e);
    }
}

void
FindNodeDialog::changeEvent(QEvent* e)
{
    if (e->type() == QEvent::ActivationChange) {
        if ( !isActiveWindow() ) {
            reject();

            return;
        }
    }
    QDialog::changeEvent(e);
}

struct EditNodeNameDialogPrivate
{
    LineEdit* field;
    NodeGuiPtr node;
    bool closing;

    EditNodeNameDialogPrivate(const NodeGuiPtr& node)
        : field(0)
        , node(node)
        , closing(false)
    {
    }
};

EditNodeNameDialog::EditNodeNameDialog(const NodeGuiPtr& node,
                                       QWidget* parent)
    : QDialog(parent)
    , _imp( new EditNodeNameDialogPrivate(node) )
{
    QVBoxLayout* mainLayout = new QVBoxLayout(this);

    mainLayout->setContentsMargins(0, 0, 0, 0);
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    _imp->field = new LineEdit(this);
    _imp->field->setText( QString::fromUtf8( node->getNode()->getLabel().c_str() ) );
    _imp->field->selectAll();
    mainLayout->addWidget(_imp->field);
    setFocusProxy(_imp->field);
}

EditNodeNameDialog::~EditNodeNameDialog()
{
}

void
EditNodeNameDialog::changeEvent(QEvent* e)
{
    if (e->type() == QEvent::ActivationChange) {
        // Hiding on Enter can deactivate the window before accept() returns; rejecting then would
        // overwrite the accepted result and drop the rename.
        if (!isActiveWindow() && !_imp->closing) {
            _imp->closing = true;
            reject();

            return;
        }
    }
    QDialog::changeEvent(e);
}

void
EditNodeNameDialog::keyPressEvent(QKeyEvent* e)
{
    if ( (e->key() == Qt::Key_Return) || (e->key() == Qt::Key_Enter) ) {
        _imp->closing = true;
        accept();
    } else if (e->key() == Qt::Key_Escape) {
        _imp->closing = true;
        reject();
    } else {
        QDialog::keyPressEvent(e);
    }
}

QString
EditNodeNameDialog::getTypedName() const
{
    return _imp->field->text();
}

NodeGuiPtr
EditNodeNameDialog::getNode() const
{
    return _imp->node;
}

void
NodeGraph::onNodeNameEditDialogFinished()
{
    EditNodeNameDialog* dialog = qobject_cast<EditNodeNameDialog*>( sender() );

    if (dialog) {
        QDialog::DialogCode code =  (QDialog::DialogCode)dialog->result();
        if (code == QDialog::Accepted) {
            QString newName = dialog->getTypedName();
            if ( NATRON_PYTHON_NAMESPACE::isKeyword(newName.toStdString()) ) {
                Notifications::error(dialog->getNode()->getNode()->getLabel(), newName.toStdString() + " is a Python keyword");
            } else {
                QString oldName = QString::fromUtf8( dialog->getNode()->getNode()->getLabel().c_str() );
                pushUndoCommand(new RenameNodeUndoRedoCommand(dialog->getNode(), oldName, newName), NodesGuiList(1, dialog->getNode()));
            }
        }
        dialog->deleteLater();
    }
}

void
NodeGraph::extractSelectedNode()
{
    if (_imp->_selection.empty()) {
        return;
    }
    // Extracting cuts every pipe between the selection and the rest of the graph, both its inputs and
    // the outputs it feeds, so a locked input on either side of the cut refuses the whole gesture.
    std::set<NodePtr> selected;
    for (NodesGuiList::const_iterator it = _imp->_selection.begin(); it != _imp->_selection.end(); ++it) {
        selected.insert((*it)->getNode());
    }
    for (NodesGuiList::const_iterator it = _imp->_selection.begin(); it != _imp->_selection.end(); ++it) {
        NodePtr node = (*it)->getNode();
        if (!node) {
            continue;
        }
        NodePtr input = node->getRealInput(0);
        if (input && !selected.count(input) && refuseLockedInput(*it, 0)) {
            return;
        }
        const NodesWList outputs = node->getGuiOutputs();
        for (NodesWList::const_iterator o = outputs.begin(); o != outputs.end(); ++o) {
            NodePtr output = o->lock();
            if (!output || selected.count(output)) {
                continue;
            }
            const std::vector<NodeWPtr> outputInputs = output->getGuiInputs();
            for (std::size_t i = 0; i < outputInputs.size(); ++i) {
                if ((outputInputs[i].lock() == node) && refuseLockedInput(std::dynamic_pointer_cast<NodeGui>(output->getNodeGui()), (int)i)) {
                    return;
                }
            }
        }
    }
    pushUndoCommand(new ExtractNodeUndoRedoCommand(this, _imp->_selection), _imp->_selection);
}

void
NodeGraph::createGroupFromSelection()
{
    if ( !_imp->_selection.empty() ) {
        pushUndoCommand(new GroupFromSelectionCommand(this, _imp->_selection), _imp->_selection);
    }
}

void
NodeGraph::wrapSelectionAsViewerProcess()
{
    const NodePtr group = createViewerProcessFromSelection();
    (void)group;
}

NodePtr
NodeGraph::createViewerProcessFromSelection()
{
    if (_imp->_selection.empty()) {
        return NodePtr();
    }
    GroupFromSelectionCommand* command = new GroupFromSelectionCommand(this, _imp->_selection);
    pushUndoCommand(command, _imp->_selection);
    const NodeGuiPtr groupGui = command->getGroup();
    const NodePtr group = groupGui ? groupGui->getNode() : NodePtr();
    if (!group || !ViewerProcess::convertGroup(group)) {
        return NodePtr();
    }
    ViewerProcess::refreshAll(group->getApp());

    return group;
}

void
NodeGraph::expandSelectedGroups()
{
    NodesGuiList nodes;

    for (NodesGuiList::iterator it = _imp->_selection.begin(); it != _imp->_selection.end(); ++it) {
        NodeGroup* isGroup = (*it)->getNode()->isEffectGroup();
        if ( isGroup && (isGroup->getPluginID() == PLUGINID_NATRON_GROUP) ) {
            nodes.push_back(*it);
        }
    }
    if ( !nodes.empty() ) {
        pushUndoCommand(new InlineGroupCommand(this, nodes), nodes);
    } else {
        Notifications::warning(tr("Expand group").toStdString(), tr("You must select a group to expand first").toStdString());
    }
}

void
NodeGraph::onGroupNameChanged(const QString& /*name*/)
{
    NodeGroup* isGrp = dynamic_cast<NodeGroup*>( getGroup().get() );

    assert(isGrp);
    if (isGrp) {
        std::string label;
        makeFullyQualifiedLabel(isGrp->getNode().get(), &label);
        setLabel(label);
        TabWidget* parent = dynamic_cast<TabWidget*>( parentWidget() );
        if (parent) {
            parent->setTabLabel( this, QString::fromUtf8( label.c_str() ) );
        }
    }
}

void
NodeGraph::onGroupScriptNameChanged(const QString& /*name*/)
{
    assert( qApp && qApp->thread() == QThread::currentThread() );

    NodeCollectionPtr group = getGroup();
    if (!group) {
        return;
    }
    NodeGroup* isGrp = dynamic_cast<NodeGroup*>( group.get() );
    if (!isGrp) {
        return;
    }
    std::string newName = isGrp->getNode()->getFullyQualifiedName();
    if ( NATRON_PYTHON_NAMESPACE::isKeyword(newName) ) {
        Notifications::error(isGrp->getNode()->getLabel(), newName + " is a Python keyword");

        return;
    }
    for (std::size_t i = 0; i < newName.size(); ++i) {
        if (newName[i] == '.') {
            newName[i] = '_';
        }
    }
    std::string oldName = getScriptName();
    for (std::size_t i = 0; i < oldName.size(); ++i) {
        if (oldName[i] == '.') {
            oldName[i] = '_';
        }
    }
    getGui()->unregisterTab(this);
    setScriptName(newName);
    getGui()->registerTab(this, this);
    TabWidget* parent = dynamic_cast<TabWidget*>( parentWidget() );
    if (parent) {
        parent->onTabScriptNameChanged(this, oldName, newName);
    }
}

void
NodeGraph::copyNodesAndCreateInGroup(const NodesGuiList& nodes,
                                     const NodeCollectionPtr& group,
                                     std::list<std::pair<std::string, NodeGuiPtr> >& createdNodes)
{
    {
        CreatingNodeTreeFlag_RAII createNodeTree( getGui()->getApp() );
        const NodeCollection::NamingBatch namingBatch(group);
        NodeClipBoard clipboard;
        _imp->copyNodesInternal(nodes, clipboard);

        std::map<std::string, std::string> oldNewScriptNamesMapping;
        std::list<Serialization::NodeSerializationPtr>::const_iterator itOther = clipboard.nodes.begin();
        std::list<NodePtr>::const_iterator itSource = clipboard.sourceNodes.begin();
        for (; itOther != clipboard.nodes.end(); ++itOther, ++itSource) {
            NodeGuiPtr node = _imp->pasteNode(*itOther, *itSource, QPointF(0, 0), group, std::string(), 0, &oldNewScriptNamesMapping,
                                              NodeGraphPrivate::ePasteAnchorIdsReplace);
            assert(node);
            if (node) {
                oldNewScriptNamesMapping[(*itOther)->scriptName] = node->getNode()->getScriptName();
                createdNodes.push_back(std::make_pair((*itOther)->scriptName, node));
            }
        }
        assert( clipboard.nodes.size() == createdNodes.size() );
        if ( clipboard.nodes.size() != createdNodes.size() ) {
            return;
        }

        ///Now that all nodes have been duplicated, try to restore nodes connections
        _imp->restoreConnections(clipboard.nodes, createdNodes, oldNewScriptNamesMapping);

        //Restore links once all children are created for alias knobs/expressions
        NodesList allNodes;
        getGui()->getApp()->getProject()->getActiveNodesExpandGroups(&allNodes);

        std::list<Serialization::NodeSerializationPtr>::const_iterator itSerialization = clipboard.nodes.begin();
        NodesList copies;
        for (std::list<std::pair<std::string, NodeGuiPtr> > ::iterator it = createdNodes.begin(); it != createdNodes.end(); ++it, ++itSerialization) {
            it->second->getNode()->storeKnobsLinks(**itSerialization, oldNewScriptNamesMapping);
            it->second->getNode()->restoreKnobsLinks(allNodes, oldNewScriptNamesMapping, true); // may not fail
            copies.push_back(it->second->getNode());
        }
        // The copies keep the links of the nodes they replace.
        KnobHelper::restoreLinkGroups(copies, true);
    }

    getGui()->getApp()->getProject()->forceComputeInputDependentDataOnAllTrees();
}

NATRON_NAMESPACE_EXIT
