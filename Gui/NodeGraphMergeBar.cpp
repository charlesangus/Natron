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

#include "NodeGraphMergeBar.h"

#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Project.h"
#include "Engine/ProjectMerge.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/GuiDefines.h"
#include "Gui/MergePicks.h"
#include "Gui/MergePopover.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGraphDiffOverlay.h"
#include "Gui/SceneBarCommon.h"

NATRON_NAMESPACE_ENTER

namespace {

QPushButton*
addButton(QHBoxLayout* layout,
          QWidget* parent,
          const QString& text,
          const char* objectName,
          const QString& toolTip)
{
    QPushButton* button = new QPushButton(text, parent);
    button->setObjectName(QString::fromUtf8(objectName));
    button->setToolTip(toolTip);
    button->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(button);

    return button;
}

QIcon
iconOf(PixmapEnum pixmap)
{
    QIcon icon;
    appPTR->getIcon(pixmap, TO_DPIX(NATRON_MEDIUM_BUTTON_ICON_SIZE), &icon);

    return icon;
}

QPushButton*
addIconButton(QHBoxLayout* layout,
              QWidget* parent,
              PixmapEnum pixmap,
              const char* objectName,
              const QString& toolTip,
              const char* shortcut)
{
    QPushButton* button = addButton(layout, parent, QString(), objectName, toolTip);
    button->setIcon(iconOf(pixmap));
    const int size = TO_DPIX(NATRON_MEDIUM_BUTTON_SIZE);
    button->setFixedSize(size, size);
    if (shortcut) {
        SceneBar::setShortcutTip(button, kShortcutGroupNodegraph, shortcut, SceneBar::tipWithShortcut(toolTip));
    }

    return button;
}

QLabel*
addLabel(QHBoxLayout* layout,
         QWidget* parent,
         const char* objectName)
{
    QLabel* label = new QLabel(parent);
    label->setObjectName(QString::fromUtf8(objectName));
    layout->addWidget(label);

    return label;
}

// A legend entry: a swatch in colour, then a count label named objectName.
QWidget*
addCount(QHBoxLayout* layout,
         QWidget* parent,
         const QString& swatch,
         const QColor& color,
         const char* objectName,
         QLabel** count)
{
    QWidget* entry = new QWidget(parent);
    QHBoxLayout* box = new QHBoxLayout(entry);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(4);
    QLabel* mark = new QLabel(swatch, entry);
    if (color.isValid()) {
        mark->setStyleSheet(QString::fromUtf8("color: %1;").arg(color.name()));
    }
    box->addWidget(mark);
    *count = addLabel(box, entry, objectName);
    layout->addWidget(entry);

    return entry;
}

QLabel*
addCaption(QHBoxLayout* layout,
           QWidget* parent,
           const QString& text)
{
    QLabel* caption = new QLabel(text, parent);
    layout->addWidget(caption);
    layout->addSpacing(8);

    return caption;
}

std::vector<std::size_t>
allConflicts(Gui* gui)
{
    std::vector<std::size_t> indices;
    const std::size_t count = gui->getApp()->getProject()->getMergeConflicts().size();
    for (std::size_t i = 0; i < count; ++i) {
        indices.push_back(i);
    }

    return indices;
}

} // anon namespace

NodeGraphMergeBar::NodeGraphMergeBar(NodeGraph* graph)
    : QFrame(graph)
    , _graph(graph)
    , _mode(eModeNone)
    , _compared(0)
    , _addedEntry(0)
    , _added(0)
    , _incomingEntry(0)
    , _incoming(0)
    , _changed(0)
    , _removed(0)
    , _keptEntry(0)
    , _kept(0)
    , _waitingEntry(0)
    , _waitingConflicts(0)
    , _conflictEntry(0)
    , _conflictCount(0)
    , _comparisonCounts(0)
    , _comparisonButtons(0)
    , _conflictButtons(0)
    , _restoreSelected(0)
    , _revertSelected(0)
    , _applyUpdate(0)
    , _takeAll(0)
    , _error(0)
{
    setObjectName(QString::fromUtf8("NodeGraphMergeBar"));
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 2, 6, 2);
    layout->setSpacing(2);
    QHBoxLayout* legend = new QHBoxLayout;
    legend->setSpacing(12);
    QHBoxLayout* actions = new QHBoxLayout;
    actions->setSpacing(4);
    layout->addLayout(legend);
    layout->addLayout(actions);

    _compared = addLabel(legend, this, "mergeBarCompared");
    _comparisonCounts = new QWidget(this);
    QHBoxLayout* counts = new QHBoxLayout(_comparisonCounts);
    counts->setContentsMargins(0, 0, 0, 0);
    counts->setSpacing(12);
    const QString square = QString::fromUtf8("\xe2\x96\xa0");
    const QString cross = QString::fromUtf8("\xe2\x9c\x95");
    _incomingEntry = addCount(counts, _comparisonCounts, square, NodeGraphDiffOverlay::incomingColor(), "mergeBarIncomingCount", &_incoming);
    _addedEntry = addCount(counts, _comparisonCounts, square, NodeGraphDiffOverlay::tintColor(NodeGraphDiffOverlay::eTintAdded), "mergeBarAddedCount", &_added);
    addCount(counts, _comparisonCounts, square, NodeGraphDiffOverlay::tintColor(NodeGraphDiffOverlay::eTintChanged), "mergeBarChangedCount", &_changed);
    addCount(counts, _comparisonCounts, square, NodeGraphDiffOverlay::removedColor(), "mergeBarRemovedCount", &_removed);
    _keptEntry = addCount(counts, _comparisonCounts, square, NodeGraphDiffOverlay::tintColor(NodeGraphDiffOverlay::eTintLocal), "mergeBarKeptCount", &_kept);
    _waitingEntry = addCount(counts, _comparisonCounts, cross, QColor(), "mergeBarWaitingConflicts", &_waitingConflicts);
    _waitingEntry->setToolTip(tr("Clear the comparison to resolve them, including the splice choices Restore adds."));
    legend->addWidget(_comparisonCounts);
    _conflictEntry = addCount(legend, this, cross, QColor(), "mergeBarConflictCount", &_conflictCount);
    legend->addStretch(1);
    _error = new QLabel(this);
    _error->setObjectName(QString::fromUtf8("mergeBarError"));
    _error->setStyleSheet(QString::fromUtf8("color: rgb(230, 90, 80);"));
    // The error gives way first, so the legend stays whole in a narrow graph.
    _error->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _error->hide();
    legend->addWidget(_error, 1);

    _comparisonButtons = new QWidget(this);
    QHBoxLayout* comparison = new QHBoxLayout(_comparisonButtons);
    comparison->setContentsMargins(0, 0, 0, 0);
    comparison->setSpacing(4);
    QPushButton* previousChange = addIconButton(comparison, _comparisonButtons, NATRON_PIXMAP_PLAYER_PREVIOUS, "mergeBarPreviousChange",
                                                tr("Previous Change: frames the previous changed node."), kShortcutIDActionGraphPreviousComparisonChange);
    QPushButton* nextChange = addIconButton(comparison, _comparisonButtons, NATRON_PIXMAP_PLAYER_NEXT, "mergeBarNextChange",
                                            tr("Next Change: frames the next changed node."), kShortcutIDActionGraphNextComparisonChange);
    addCaption(comparison, _comparisonButtons, tr("changes"));
    _revertSelected = addButton(comparison, _comparisonButtons, tr("Revert Local Changes"), "mergeBarRevertSelected", QString());
    _revertSelected->setIcon(iconOf(NATRON_PIXMAP_UNDO));
    _restoreSelected = addButton(comparison, _comparisonButtons, QString::fromUtf8("\xe2\x86\xba ") + tr("Restore"), "mergeBarRestoreSelected",
                                 tr("Restore: brings the selected removed nodes back."));
    _applyUpdate = addButton(comparison, _comparisonButtons, tr("Apply Update"), "mergeBarApplyUpdate",
                             tr("Merge the template version into the graph, keeping the edits made here, and show a report of what changed."));
    _takeAll = addButton(comparison, _comparisonButtons, tr("Take All"), "mergeBarTakeAll",
                         tr("Take All: gives the whole graph the compared version's state, as one undo step."));
    comparison->addStretch(1);
    QPushButton* clear = addIconButton(comparison, _comparisonButtons, NATRON_PIXMAP_CLOSE_WIDGET, "mergeBarClearComparison",
                                       tr("Clear Comparison: stops showing the comparison."), 0);
    actions->addWidget(_comparisonButtons, 1);

    _conflictButtons = new QWidget(this);
    QHBoxLayout* conflicts = new QHBoxLayout(_conflictButtons);
    conflicts->setContentsMargins(0, 0, 0, 0);
    conflicts->setSpacing(4);
    QPushButton* previousConflict = addIconButton(conflicts, _conflictButtons, NATRON_PIXMAP_PLAYER_PREVIOUS_KEY, "mergeBarPreviousConflict",
                                                  tr("Previous Conflict: frames the previous node with a merge conflict, or shows the project's own conflicts."),
                                                  kShortcutIDActionGraphPreviousMergeConflict);
    QPushButton* nextConflict = addIconButton(conflicts, _conflictButtons, NATRON_PIXMAP_PLAYER_NEXT_KEY, "mergeBarNextConflict",
                                              tr("Next Conflict: frames the next node with a merge conflict, or shows the project's own conflicts."),
                                              kShortcutIDActionGraphNextMergeConflict);
    addCaption(conflicts, _conflictButtons, tr("conflicts"));
    QPushButton* allMine = addButton(conflicts, _conflictButtons, tr("Ours All"), "mergeBarAllMine", tr("Give every merge conflict the state this project had."));
    QPushButton* allTheirs = addButton(conflicts, _conflictButtons, tr("Theirs All"), "mergeBarAllTheirs", tr("Give every merge conflict the state the template had."));
    conflicts->addStretch(1);
    actions->addWidget(_conflictButtons, 1);

    QObject::connect(previousChange, &QPushButton::clicked, graph, &NodeGraph::goToPreviousComparisonChange);
    QObject::connect(nextChange, &QPushButton::clicked, graph, &NodeGraph::goToNextComparisonChange);
    QObject::connect(_restoreSelected, &QPushButton::clicked, this, [this]() {
        QString error;
        MergePicks::restore(_graph, MergePicks::selectedNodeIds(_graph), ProjectMerge::SpliceMode::eAsk, &error);
        showError(error);
    });
    QObject::connect(_revertSelected, &QPushButton::clicked, this, [this]() {
        QString error;
        MergePicks::revert(_graph, MergePicks::selectedNodeIds(_graph), &error);
        showError(error);
    });
    QObject::connect(_applyUpdate, &QPushButton::clicked, this, [this]() {
        _graph->getGui()->applyTemplateUpdate();
    });
    QObject::connect(_takeAll, &QPushButton::clicked, this, [this]() {
        QString error;
        _graph->getGui()->takeAllFromGraphComparison(&error);
        showError(error);
    });
    QObject::connect(clear, &QPushButton::clicked, this, [this]() {
        _graph->getGui()->clearGraphComparison();
    });
    QObject::connect(previousConflict, &QPushButton::clicked, graph, &NodeGraph::goToPreviousMergeConflict);
    QObject::connect(nextConflict, &QPushButton::clicked, graph, &NodeGraph::goToNextMergeConflict);
    const auto bindAll = [this](QPushButton* button, ProjectMerge::ConflictSide side) {
        QObject::connect(button, &QPushButton::clicked, this, [this, side]() {
            QString error;
            MergePopover::resolveSide(_graph->getGui(), allConflicts(_graph->getGui()), side, &error);
            showError(error);
        });
    };
    bindAll(allMine, ProjectMerge::ConflictSide::eMine);
    bindAll(allTheirs, ProjectMerge::ConflictSide::eTheirs);

    Gui* gui = graph->getGui();
    if (gui) {
        QObject::connect(gui, SIGNAL(graphComparisonChanged()), this, SLOT(refresh()));
        const ProjectPtr project = gui->getApp()->getProject();
        if (project) {
            QObject::connect(project.get(), SIGNAL(mergeConflictsChanged()), this, SLOT(refresh()));
        }
    }
    QObject::connect(graph, SIGNAL(selectionChanged()), this, SLOT(refresh()));
    if (NodeGraphDiffOverlay* overlay = graph->getDiffOverlay()) {
        QObject::connect(overlay, SIGNAL(ghostSelectionChanged()), this, SLOT(refresh()));
    }
    hide();
}

NodeGraphMergeBar::~NodeGraphMergeBar()
{
}

NodeGraphMergeBar::ModeEnum
NodeGraphMergeBar::modeOf(Gui* gui)
{
    if (!gui) {
        return eModeNone;
    }
    if (gui->getGraphComparison()) {
        return eModeComparison;
    }
    const ProjectPtr project = gui->getApp() ? gui->getApp()->getProject() : ProjectPtr();

    return (project && !project->getMergeConflicts().empty()) ? eModeConflicts : eModeNone;
}

QString
NodeGraphMergeBar::modeName(ModeEnum mode)
{
    switch (mode) {
    case eModeComparison:
        return QString::fromUtf8("comparison");
    case eModeConflicts:
        return QString::fromUtf8("conflicts");
    case eModeNone:
        break;
    }

    return QString::fromUtf8("none");
}

void
NodeGraphMergeBar::showError(const QString& error)
{
    _error->setText(error);
    _error->setToolTip(error);
    _error->setVisible(!error.isEmpty());
}

void
NodeGraphMergeBar::refresh()
{
    Gui* gui = _graph->getGui();
    const ModeEnum mode = modeOf(gui);
    if (mode != _mode) {
        showError(QString());
    }
    _comparisonCounts->setVisible(mode == eModeComparison);
    _comparisonButtons->setVisible(mode == eModeComparison);
    _conflictEntry->setVisible(mode == eModeConflicts);
    _conflictButtons->setVisible(mode == eModeConflicts);
    if (mode == eModeComparison) {
        const ProjectMerge::ChangeSummary* summary = gui->getGraphComparison();
        // An update preview compares the graph with what the update would make of it, so its
        // ghosts are what the update adds and its added nodes what the update removes.
        const bool update = gui->hasPendingTemplateUpdate();
        int added = 0;
        int changed = 0;
        int removed = 0;
        // Node picks: an incoming node left out is no longer incoming, and a node the update
        // removes but is kept is drawn and counted with the local changes the update keeps.
        int keptRemovals = 0;
        int leftOut = 0;
        for (const ProjectMerge::NodeChange& change : summary->nodes) {
            const bool turnedDown = update && gui->isNodeKeptInUpdate(change.nodeId);
            if (change.kind == ProjectMerge::NodeChange::eAdded) {
                ++added;
                keptRemovals += turnedDown ? 1 : 0;
            } else if (change.kind == ProjectMerge::NodeChange::eRemoved) {
                ++removed;
                leftOut += turnedDown ? 1 : 0;
            } else {
                ++changed;
            }
        }
        const QString description = gui->getGraphComparisonDescription();
        if (update) {
            _compared->setText(tr("Previewing %1").arg(description));
            _incoming->setText(tr("%1 incoming").arg(removed - leftOut));
            _removed->setText(tr("%1 removed").arg(added - keptRemovals));
            _kept->setText(tr("%1 kept").arg(summary->kept.size() + keptRemovals));
        } else {
            _compared->setText(description.isEmpty() ? tr("Comparing") : tr("Comparing with %1").arg(description));
            _added->setText(tr("%1 added").arg(added));
            _removed->setText(tr("%1 removed").arg(removed));
        }
        _changed->setText(tr("%1 changed").arg(changed));
        _incomingEntry->setVisible(update);
        _incomingEntry->setToolTip(tr("Nodes the update adds, drawn as blue ghosts, less those left out."));
        _addedEntry->setVisible(!update);
        _addedEntry->setToolTip(tr("Nodes added since the compared version, tinted green."));
        _removed->parentWidget()->setToolTip(update ? tr("Nodes the update removes, tinted red.") : tr("Nodes removed since the compared version, drawn as red ghosts."));
        _changed->parentWidget()->setToolTip(update ? tr("Nodes the update changes, tinted amber.") : tr("Nodes changed since the compared version, tinted amber."));
        _keptEntry->setVisible(update);
        _keptEntry->setToolTip(tr("Local edits the update keeps: changed nodes tinted green, deleted ones drawn as green ghosts, and nodes the update removes that are kept."));
        _compared->setToolTip(_compared->text());
        _applyUpdate->setVisible(update);
        _takeAll->setVisible(gui->canTakeAllFromGraphComparison());
        _takeAll->setEnabled(!summary->nodes.empty() || !summary->projectKnobs.empty() || summary->projectData);
        const std::size_t waiting = gui->getApp()->getProject()->getMergeConflicts().size();
        _waitingConflicts->setText((waiting == 1) ? tr("1 merge conflict waiting") : tr("%1 merge conflicts waiting").arg(waiting));
        _waitingEntry->setVisible(waiting > 0);
        bool anyRemoved = false;
        bool anyChanged = false;
        const std::vector<std::string> selected = MergePicks::selectedNodeIds(_graph);
        for (const std::string& id : selected) {
            const ProjectMerge::NodeChange* change = summary->find(id);
            const ProjectMerge::NodeChange* kept = update ? summary->findKept(id) : 0;
            anyRemoved |= (change && (change->kind == ProjectMerge::NodeChange::eRemoved)) || (kept && (kept->kind == ProjectMerge::NodeChange::eRemoved));
            anyChanged |= (change && (change->kind == ProjectMerge::NodeChange::eChanged)) || (kept && (kept->kind == ProjectMerge::NodeChange::eChanged));
        }
        _revertSelected->setText(MergePicks::revertLabel(gui, selected));
        _revertSelected->setToolTip(update ? tr("%1: gives the selected changed nodes what the update would make of them, and the local edits it keeps the template's state before it, now.").arg(_revertSelected->text())
                                           : tr("%1: gives the selected changed nodes the state the compared version has.").arg(_revertSelected->text()));
        _restoreSelected->setEnabled(anyRemoved);
        _revertSelected->setEnabled(anyChanged);
    } else if (mode == eModeConflicts) {
        _compared->setText(tr("Merge conflicts"));
        _compared->setToolTip(QString());
        const std::size_t count = gui->getApp()->getProject()->getMergeConflicts().size();
        _conflictCount->setText((count == 1) ? tr("1 merge conflict") : tr("%1 merge conflicts").arg(count));
    }
    if ((mode != _mode) || (isVisible() && (sizeHint().height() != height()))) {
        _mode = mode;
        _graph->layoutMergeBar();
    }
} // NodeGraphMergeBar::refresh

NATRON_NAMESPACE_EXIT
NATRON_NAMESPACE_USING
#include "moc_NodeGraphMergeBar.cpp"
