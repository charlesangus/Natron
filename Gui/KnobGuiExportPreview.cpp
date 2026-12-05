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

#include "KnobGuiExportPreview.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QStandardItemModel>
#include <QTreeView>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <QtCore/QEvent>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"

#include "Gui/Gui.h"
#include "Gui/GuiMacros.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/SceneSelectionActions.h"
#include "Gui/SceneViewport.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kFilePathRole = Qt::UserRole + 1;
} // anonymous namespace

KnobGuiExportPreview::KnobGuiExportPreview(KnobIPtr knob,
                                           KnobGuiContainerI* container)
    : KnobGui(knob, container)
    , _knob(std::dynamic_pointer_cast<KnobExportPreview>(knob))
    , _widget(0)
    , _fileFilter(0)
    , _status(0)
    , _tree(0)
    , _model(0)
    , _runWatcher(new QFutureWatcher<ExportPreviewResultPtr>(this))
    , _treeWatcher(new QFutureWatcher<ExportPreviewTreePtr>(this))
    , _cancel()
    , _result()
    , _filterPath()
    , _listener(-1)
    , _stale(true)
    , _running(false)
    , _building(false)
    , _resettingModel(false)
{
    QObject::connect(_runWatcher, &QFutureWatcherBase::finished, this, [this]() {
        onRunFinished();
    });
    QObject::connect(_treeWatcher, &QFutureWatcherBase::finished, this, [this]() {
        onTreeBuilt();
    });
}

KnobGuiExportPreview::~KnobGuiExportPreview()
{
    stopListening();
    cancelRun();
}

KnobIPtr
KnobGuiExportPreview::getKnob() const
{
    return _knob.lock();
}

QTreeView*
KnobGuiExportPreview::getTreeView() const
{
    return _tree;
}

ExportPreviewModel*
KnobGuiExportPreview::getModel() const
{
    return _model;
}

QComboBox*
KnobGuiExportPreview::getFileFilter() const
{
    return _fileFilter;
}

bool
KnobGuiExportPreview::isUpdating() const
{
    return _running || _building;
}

void
KnobGuiExportPreview::createWidget(QHBoxLayout* layout)
{
    _widget = new QWidget(layout->parentWidget());
    QVBoxLayout* column = new QVBoxLayout(_widget);
    column->setContentsMargins(0, 0, 0, 0);

    QHBoxLayout* header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    _fileFilter = new QComboBox(_widget);
    _fileFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    _fileFilter->setToolTip(tr("Shows only the prims one written file holds. Files the export reads "
                               "and keeps as sublayers are listed, greyed, but are not written."));
    QObject::connect(_fileFilter, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        onFileFilterChosen(index);
    });
    header->addWidget(_fileFilter);
    _fileFilter->setObjectName(QString::fromUtf8("ExportPreviewFileFilter"));
    _status = new QLabel(_widget);
    _status->setObjectName(QString::fromUtf8("ExportPreviewStatus"));
    _status->setWordWrap(true);
    header->addWidget(_status, 1);
    column->addLayout(header);

    _model = new ExportPreviewModel(this);
    const KnobExportPreviewWPtr weakKnob = _knob;
    _model->setNodeResolver([weakKnob](const std::string& name) {
        const KnobExportPreviewPtr knob = weakKnob.lock();
        KnobHolder* holder = knob ? knob->getHolder() : 0;
        const AppInstancePtr app = holder ? holder->getApp() : AppInstancePtr();

        return app ? app->getNodeByFullySpecifiedName(name) : NodePtr();
    });
    _tree = new QTreeView(_widget);
    _tree->setObjectName(QString::fromUtf8("ExportPreviewTree"));
    _tree->setModel(_model);
    _tree->setUniformRowHeights(true);
    _tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    _tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    _tree->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    _tree->setMinimumHeight(TO_DPIY(240));
    _tree->header()->setStretchLastSection(true);
    _tree->header()->resizeSection(ExportPreviewModel::eColumnPrim, TO_DPIX(220));
    _tree->header()->resizeSection(ExportPreviewModel::eColumnSpec, TO_DPIX(50));
    _tree->header()->resizeSection(ExportPreviewModel::eColumnFiles, TO_DPIX(160));
    QObject::connect(_tree, &QAbstractItemView::clicked, this, [this](const QModelIndex& index) {
        onCellClicked(index);
    });
    QObject::connect(_tree->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this]() {
        onRowsSelected();
    });
    column->addWidget(_tree, 1);

    _widget->installEventFilter(this);
    layout->addWidget(_widget, 1);

    if (KnobExportPreviewPtr knob = _knob.lock()) {
        _listener = knob->addStaleListener([this]() {
            refresh();
        });
    }
    refreshFileFilter();
    refreshStatus();
}

void
KnobGuiExportPreview::stopListening()
{
    if (_listener < 0) {
        return;
    }
    if (KnobExportPreviewPtr knob = _knob.lock()) {
        knob->removeStaleListener(_listener);
    }
    _listener = -1;
}

void
KnobGuiExportPreview::removeSpecificGui()
{
    stopListening();
    cancelRun();
    if (_widget) {
        _widget->removeEventFilter(this);
        _widget->deleteLater();
        _widget = 0;
        _fileFilter = 0;
        _status = 0;
        _tree = 0;
    }
}

void
KnobGuiExportPreview::_hide()
{
    if (_widget) {
        _widget->hide();
    }
}

void
KnobGuiExportPreview::_show()
{
    if (_widget) {
        _widget->show();
    }
}

bool
KnobGuiExportPreview::eventFilter(QObject* watched,
                                  QEvent* event)
{
    if (watched == _widget) {
        // Closing the panel or switching its page hides the widget as well as hiding it directly.
        if ((event->type() == QEvent::Show) && _stale) {
            startRun();
        } else if ((event->type() == QEvent::Hide) && _running) {
            cancelRun();
            _stale = true;
        }
    }

    return KnobGui::eventFilter(watched, event);
}

bool
KnobGuiExportPreview::isTreeShown() const
{
    return _widget && _widget->isVisible();
}

void
KnobGuiExportPreview::refresh()
{
    _stale = true;
    if (isTreeShown()) {
        startRun();
    }
}

void
KnobGuiExportPreview::cancelRun()
{
    if (_cancel) {
        *_cancel = true;
        _cancel.reset();
    }
    _runWatcher->setFuture(QFuture<ExportPreviewResultPtr>());
    _running = false;
}

void
KnobGuiExportPreview::startRun()
{
    const KnobExportPreviewPtr knob = _knob.lock();
    if (!knob) {
        return;
    }
    cancelRun();
    _stale = false;
    _cancel = std::make_shared<std::atomic<bool>>(false);
    _running = true;
    refreshStatus();
    _runWatcher->setFuture(knob->startPreview(_cancel));
}

void
KnobGuiExportPreview::onRunFinished()
{
    if (!_running || !_cancel) {
        return;
    }
    // A run cancelled by anything but a newer one, such as quitPreviews(), leaves the preview to
    // rerun when next shown or changed.
    const bool cancelled = *_cancel;
    _running = false;
    _cancel.reset();
    const QFuture<ExportPreviewResultPtr> future = _runWatcher->future();
    const ExportPreviewResultPtr result = future.resultCount() ? future.result() : ExportPreviewResultPtr();
    if (cancelled || (result && result->preview.cancelled)) {
        _stale = true;
        refreshStatus();

        return;
    }
    _result = result;
    refreshFileFilter();
    startTreeBuild();
}

void
KnobGuiExportPreview::startTreeBuild()
{
    _building = true;
    refreshStatus();
    const ExportPreviewResultPtr result = _result;
    const QString file = _filterPath;
    _treeWatcher->setFuture(QtConcurrent::run([result, file]() {
        return buildExportPreviewTree(result, file);
    }));
}

void
KnobGuiExportPreview::onTreeBuilt()
{
    const QFuture<ExportPreviewTreePtr> future = _treeWatcher->future();
    const ExportPreviewTreePtr tree = future.resultCount() ? future.result() : ExportPreviewTreePtr();
    if (!tree || (tree->result != _result) || (tree->file != _filterPath)) {
        return;
    }
    _building = false;
    if (_model) {
        _resettingModel = true;
        _model->setTree(tree);
        _resettingModel = false;
    }
    refreshStatus();
}

void
KnobGuiExportPreview::onCellClicked(const QModelIndex& index)
{
    if (!_model || !index.isValid() || (index.column() != ExportPreviewModel::eColumnNodes)) {
        return;
    }
    const std::vector<NodeWPtr> nodes = _model->nodesAt(index);
    const std::vector<std::string> names = _model->nodeNamesAt(index);
    if (nodes.size() == 1) {
        revealNode(nodes[0].lock());

        return;
    }
    QMenu menu(_tree);
    std::vector<NodeWPtr> live;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].expired()) {
            continue;
        }
        const QString label = (i < names.size()) ? QString::fromStdString(names[i]) : QString();
        menu.addAction(label)->setData(int(live.size()));
        live.push_back(nodes[i]);
    }
    if (live.empty()) {
        return;
    }
    const QAction* chosen = menu.exec(QCursor::pos());
    if (chosen) {
        revealNode(live[chosen->data().toInt()].lock());
    }
}

void
KnobGuiExportPreview::revealNode(const NodePtr& node)
{
    const NodeGuiPtr nodeGui = node ? std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()) : NodeGuiPtr();
    NodeGraph* graph = nodeGui ? nodeGui->getDagGui() : 0;
    if (!graph) {
        return;
    }
    graph->selectNode(nodeGui, false);
    nodeGui->centerGraphOnIt();
}

void
KnobGuiExportPreview::onRowsSelected()
{
    Gui* gui = getGui();
    ViewerTab* viewer = SceneSelectionActions::selectionViewer(gui);
    SceneViewport* viewport = (viewer && viewer->isShowingScene()) ? viewer->getSceneViewport() : 0;
    if (_resettingModel || !viewport || !_model || !_tree) {
        return;
    }
    QStringList paths;
    const QModelIndexList rows = _tree->selectionModel()->selectedRows(ExportPreviewModel::eColumnPrim);
    for (const QModelIndex& row : rows) {
        const QString path = _model->primPathOf(row);
        if (!path.isEmpty() && !paths.contains(path)) {
            paths.push_back(path);
        }
    }
    viewport->setSelection(paths);
}

void
KnobGuiExportPreview::onFileFilterChosen(int index)
{
    if (!_fileFilter || (index < 0)) {
        return;
    }
    const QString path = _fileFilter->itemData(index, kFilePathRole).toString();
    if (path == _filterPath) {
        return;
    }
    _filterPath = path;
    startTreeBuild();
}

void
KnobGuiExportPreview::refreshFileFilter()
{
    if (!_fileFilter) {
        return;
    }
    const std::vector<ExportPreviewFileChoice> choices = exportPreviewFileChoices(_result);
    bool kept = _filterPath.isEmpty();
    for (const ExportPreviewFileChoice& choice : choices) {
        if (!choice.external && !choice.path.isEmpty() && (choice.path == _filterPath)) {
            kept = true;
        }
    }
    if (!kept) {
        _filterPath.clear();
    }

    _fileFilter->blockSignals(true);
    _fileFilter->clear();
    int current = 0;
    for (const ExportPreviewFileChoice& choice : choices) {
        _fileFilter->addItem(choice.label);
        const int index = _fileFilter->count() - 1;
        _fileFilter->setItemData(index, choice.external ? QString() : choice.path, kFilePathRole);
        _fileFilter->setItemData(index, choice.path, Qt::ToolTipRole);
        if (choice.external) {
            if (QStandardItemModel* items = qobject_cast<QStandardItemModel*>(_fileFilter->model())) {
                items->item(index)->setEnabled(false);
            }
        } else if (!choice.path.isEmpty() && (choice.path == _filterPath)) {
            current = index;
        }
    }
    _fileFilter->setCurrentIndex(current);
    _fileFilter->blockSignals(false);
}

void
KnobGuiExportPreview::refreshStatus()
{
    if (!_status) {
        return;
    }
    QString text;
    if (isUpdating()) {
        text = tr("Updating…");
    } else if (_result) {
        text = _result->message;
    }
    _status->setText(text);
    _status->setVisible(!text.isEmpty());
}

NATRON_NAMESPACE_EXIT

#include "moc_KnobGuiExportPreview.cpp"
