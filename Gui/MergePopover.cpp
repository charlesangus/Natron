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

#include "MergePopover.h"

#include <algorithm>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Node.h"
#include "Engine/Project.h"

#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/MergeConflictPreview.h"
#include "Gui/MergeConflictResolve.h"
#include "Gui/MergePicks.h"
#include "Gui/NodeChangeRows.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kIndexProperty = "mergeConflictIndex";
const char* const kSideProperty = "mergeConflictSide";
const int kSpacing = 8;
// Keeps long values from widening the popover past the graph.
const int kCellWidth = 280;

NodeGuiPtr
nodeGuiOf(const ProjectPtr& project,
          const std::string& nodeId)
{
    const NodePtr node = (project && !nodeId.empty()) ? project->findNodeById(nodeId) : NodePtr();

    return node ? std::dynamic_pointer_cast<NodeGui>(node->getNodeGui()) : NodeGuiPtr();
}

QPushButton*
addButton(QLayout* layout,
          QWidget* parent,
          const QString& text,
          const QString& objectName,
          const QString& toolTip)
{
    QPushButton* button = new QPushButton(text, parent);
    button->setObjectName(objectName);
    button->setToolTip(toolTip);
    button->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(button);

    return button;
}

QLabel*
addLabel(QLayout* layout,
         QWidget* parent,
         const QString& text,
         bool bold)
{
    QLabel* label = new QLabel(text, parent);
    label->setWordWrap(true);
    if (bold) {
        QFont font = label->font();
        font.setBold(true);
        label->setFont(font);
    }
    layout->addWidget(label);

    return label;
}

QLabel*
addCell(QGridLayout* grid,
        int row,
        int column,
        QWidget* parent,
        const QString& text,
        bool bold)
{
    QLabel* label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    if (bold) {
        QFont font = label->font();
        font.setBold(true);
        label->setFont(font);
    }
    int widest = 0;
    for (const QString& line : text.split(QLatin1Char('\n'))) {
        widest = std::max(widest, label->fontMetrics().horizontalAdvance(line));
    }
    if (widest > kCellWidth) {
        // A wrapped label asks its layout for no more than one line's height unless told otherwise.
        label->setWordWrap(true);
        label->setFixedWidth(kCellWidth);
        label->setMinimumHeight(label->heightForWidth(kCellWidth));
        label->setToolTip(text);
    }
    grid->addWidget(label, row, column, Qt::AlignLeft | Qt::AlignVCenter);

    return label;
}

struct TableRow {
    int line = 0;
    QLabel* ours = 0;
    QLabel* theirs = 0;
};

// Marks the value a row keeps when no button is pressed.
void
markDefaultCell(QLabel* cell)
{
    QFont font = cell->font();
    font.setBold(true);
    cell->setFont(font);
    QColor tint = cell->palette().color(QPalette::Highlight);
    tint.setAlpha(60);
    cell->setStyleSheet(QString::fromUtf8("QLabel { background-color: rgba(%1, %2, %3, %4); border-radius: 3px; padding: 1px 4px; }")
                            .arg(tint.red())
                            .arg(tint.green())
                            .arg(tint.blue())
                            .arg(tint.alpha()));
    cell->setProperty("mergeDefault", true);
    if (cell->wordWrap()) {
        cell->ensurePolished();
        cell->setMinimumHeight(cell->heightForWidth(kCellWidth));
    }
}

QPushButton*
addRowButton(QGridLayout* grid,
             int row,
             int column,
             QWidget* parent,
             const QString& text,
             const QString& objectName,
             const QString& toolTip)
{
    QPushButton* button = new QPushButton(text, parent);
    button->setObjectName(objectName);
    button->setToolTip(toolTip);
    button->setFocusPolicy(Qt::NoFocus);
    button->setAutoDefault(false);
    button->setDefault(false);
    grid->addWidget(button, row, column);

    return button;
}

} // anon namespace

MergePopover::MergePopover(NodeGraph* graph)
    : QFrame(graph->viewport())
    , _graph(graph)
    , _open(false)
    , _forProject(false)
    , _forGhost(false)
    , _nodeId()
    , _rows()
    , _layout(0)
    , _content(0)
    , _error(0)
{
    setObjectName(QString::fromUtf8("MergePopover"));
    setFrameShape(QFrame::StyledPanel);
    setFrameShadow(QFrame::Raised);
    setAutoFillBackground(true);
    setFocusPolicy(Qt::StrongFocus);
    _layout = new QVBoxLayout(this);
    _layout->setContentsMargins(16, 12, 16, 12);
    _layout->setSpacing(kSpacing);
    _error = new QLabel(this);
    _error->setObjectName(QString::fromUtf8("mergePopoverError"));
    _error->setWordWrap(true);
    _error->setStyleSheet(QString::fromUtf8("color: rgb(230, 90, 80);"));
    _error->hide();
    _layout->addWidget(_error);
    hide();

    Gui* gui = graph->getGui();
    if (gui) {
        // Queued: a choice made from one of the popover's buttons rebuilds it, deleting the button.
        QObject::connect(gui, SIGNAL(graphComparisonChanged()), this, SLOT(rebuild()), Qt::QueuedConnection);
        const ProjectPtr project = gui->getApp()->getProject();
        if (project) {
            QObject::connect(project.get(), SIGNAL(mergeConflictsChanged()), this, SLOT(rebuild()), Qt::QueuedConnection);
        }
    }
}

MergePopover::~MergePopover()
{
    qApp->removeEventFilter(this);
}

std::vector<std::size_t>
MergePopover::conflictsOf(const ProjectPtr& project,
                          const std::string& nodeId)
{
    std::vector<std::size_t> indices;
    if (!project || nodeId.empty()) {
        return indices;
    }
    const std::vector<Serialization::MergeConflict>& conflicts = project->getMergeConflicts();
    for (std::size_t i = 0; i < conflicts.size(); ++i) {
        if (conflicts[i].nodeId == nodeId) {
            indices.push_back(i);
        }
    }

    return indices;
}

std::vector<std::size_t>
MergePopover::projectConflictsOf(const ProjectPtr& project)
{
    std::vector<std::size_t> indices;
    if (!project) {
        return indices;
    }
    const std::vector<Serialization::MergeConflict>& conflicts = project->getMergeConflicts();
    for (std::size_t i = 0; i < conflicts.size(); ++i) {
        if (!nodeGuiOf(project, conflicts[i].nodeId)) {
            indices.push_back(i);
        }
    }

    return indices;
}

bool
MergePopover::resolveSide(Gui* gui,
                          const std::vector<std::size_t>& indices,
                          ProjectMerge::ConflictSide side,
                          QString* error)
{
    error->clear();
    const ProjectPtr project = gui->getApp()->getProject();
    const std::vector<Serialization::MergeConflict>& conflicts = project->getMergeConflicts();
    // Conflicts that cannot take the side stay, for their own Accept.
    std::vector<std::size_t> choosable;
    for (std::size_t index : indices) {
        if ((index < conflicts.size()) && ProjectMerge::canChooseSide(project, conflicts[index], side)) {
            choosable.push_back(index);
        }
    }

    return choosable.empty() || MergeConflictResolve::resolve(gui, choosable, side, error);
}

bool
MergePopover::isOpen() const
{
    return _open;
}

bool
MergePopover::isOpenForProject() const
{
    return _open && _forProject;
}

std::string
MergePopover::nodeId() const
{
    return _nodeId;
}

QStringList
MergePopover::rows() const
{
    return _open ? _rows : QStringList();
}

void
MergePopover::open()
{
    if (!_open) {
        qApp->installEventFilter(this);
    }
    _open = true;
    _error->hide();
    rebuild();
    if (_open) {
        setFocus(Qt::PopupFocusReason);
    }
}

bool
MergePopover::openFor(const NodeGuiPtr& node)
{
    const NodePtr internal = node ? node->getNode() : NodePtr();
    if (!internal) {
        return false;
    }
    _forProject = false;
    _forGhost = false;
    _nodeId = internal->getNodeId();
    open();

    return _open;
}

bool
MergePopover::openForGhost(const std::string& nodeId)
{
    _forProject = false;
    _forGhost = true;
    _nodeId = nodeId;
    open();

    return _open;
}

bool
MergePopover::openForProject()
{
    _forProject = true;
    _forGhost = false;
    _nodeId.clear();
    open();

    return _open;
}

void
MergePopover::dismiss()
{
    if (!_open) {
        return;
    }
    _open = false;
    _forProject = false;
    _forGhost = false;
    _nodeId.clear();
    _rows.clear();
    qApp->removeEventFilter(this);
    // Before hide(): hiding the focus widget hands focus to the next widget in the window's tab
    // chain, which leaves the graph's keys (N to rename, ...) going elsewhere. The window's own
    // focus widget also counts while another window, such as the rename editor, is active.
    if (isAncestorOf(QApplication::focusWidget()) || isAncestorOf(window()->focusWidget())) {
        _graph->setFocus(Qt::OtherFocusReason);
    }
    hide();
    // Its buttons are bound to conflicts that may be resolved by the time the popover reopens.
    if (_content) {
        _content->deleteLater();
        _content = 0;
    }
    if (MergeConflictPreview* preview = _graph->getMergePreview()) {
        preview->clear();
    }
}

void
MergePopover::showError(const QString& error)
{
    _error->setText(error);
    _error->setVisible(!error.isEmpty());
    adjustSize();
    reposition();
}

void
MergePopover::rebuild()
{
    if (!_open) {
        return;
    }
    Gui* gui = _graph->getGui();
    const ProjectPtr project = gui ? gui->getApp()->getProject() : ProjectPtr();
    if (_forGhost) {
        rebuildGhost();

        return;
    }
    const NodeGuiPtr node = _forProject ? NodeGuiPtr() : nodeGuiOf(project, _nodeId);
    if (!project || (!_forProject && (!node || (node->getDagGui() != _graph)))) {
        dismiss();

        return;
    }
    const ProjectMerge::ChangeSummary* summary = gui->getGraphComparison();
    // A comparison hides the conflicts until it is cleared.
    std::vector<std::size_t> indices;
    if (!summary) {
        indices = _forProject ? projectConflictsOf(project) : conflictsOf(project, _nodeId);
    }
    const ProjectMerge::NodeChange* change = (summary && !_forProject) ? summary->find(_nodeId) : 0;
    if (change && (change->kind == ProjectMerge::NodeChange::eRemoved)) {
        change = 0;
    }
    const ProjectMerge::NodeChange* kept = (summary && !_forProject && gui->hasPendingTemplateUpdate()) ? summary->findKept(_nodeId) : 0;
    if (indices.empty() && !change && !kept) {
        dismiss();

        return;
    }

    if (_content) {
        _content->hide();
        _content->deleteLater();
    }
    _rows.clear();
    _content = new QWidget(this);
    QVBoxLayout* box = new QVBoxLayout(_content);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(kSpacing);
    const QString heading = _forProject ? tr("Project") : QString::fromStdString(node->getNode()->getScriptName());
    _rows << heading;
    addLabel(box, _content, heading, true);

    QGridLayout* grid = new QGridLayout;
    grid->setSpacing(kSpacing);
    addCell(grid, 0, 1, _content, tr("Ours"), true);
    addCell(grid, 0, 2, _content, tr("Theirs"), true);
    int line = 1;
    const auto addTableRow = [this, grid, &line](const NodeChangeRows::Row& row) {
        _rows << NodeChangeRows::text(row);
        TableRow cells;
        cells.line = line++;
        addCell(grid, cells.line, 0, _content, row.label, false);
        cells.ours = addCell(grid, cells.line, 1, _content, row.ours, false);
        cells.theirs = addCell(grid, cells.line, 2, _content, row.theirs, false);

        return cells;
    };
    // Rows a button resolves; the All buttons appear only when there is more than one.
    std::size_t resolvable = 0;

    const std::vector<Serialization::MergeConflict>& conflicts = project->getMergeConflicts();
    const auto nameOf = [project](const std::string& nodeId) {
        const NodePtr named = project->findNodeById(nodeId);

        return named ? QString::fromStdString(named->getScriptName()) : QString::fromStdString(nodeId);
    };
    for (std::size_t k = 0; k < indices.size(); ++k) {
        const std::size_t index = indices[k];
        const Serialization::MergeConflict& conflict = conflicts[index];
        NodeChangeRows::Row cells = NodeChangeRows::conflictRow(conflict, nameOf);
        if (_forProject && !(conflict.nodeId.empty() && conflict.baseNodeId.empty())) {
            cells.label = tr("A node not in the graph: %1").arg(cells.label);
        }
        const QString label = cells.label;
        const int at = addTableRow(cells).line;
        ++resolvable;
        QHBoxLayout* buttons = new QHBoxLayout;
        buttons->setSpacing(kSpacing);
        const std::vector<ProjectMerge::ConflictChoice> choices = ProjectMerge::availableChoices(project, conflict);
        for (std::size_t n = 0; n < choices.size(); ++n) {
            const ProjectMerge::ConflictChoice choice = choices[n];
            QPushButton* button = addButton(buttons, _content, choice.label, QString::fromUtf8("mergePopoverChoice_%1_%2").arg(k).arg(n),
                                            tr("%1: %2").arg(label, choice.label));
            if (choice.option.empty() && MergeConflictPreview::hasPreview(conflict.kind)) {
                button->setProperty(kIndexProperty, (qulonglong)index);
                button->setProperty(kSideProperty, (int)choice.side);
                button->installEventFilter(this);
            }
            QObject::connect(button, &QPushButton::clicked, this, [this, conflict, choice]() {
                Gui* g = _graph->getGui();
                const std::vector<std::size_t> now = MergeConflictResolve::indicesOf(g, std::vector<Serialization::MergeConflict>(1, conflict));
                if (now.empty()) {
                    return;
                }
                QString error;
                const bool done = choice.option.empty() ? MergeConflictResolve::resolve(g, now, choice.side, &error)
                                                        : MergeConflictResolve::resolveOption(g, now.front(), choice.option, &error);
                showError(done ? QString() : error);
            });
        }
        if (choices.empty()) {
            QPushButton* accept = addButton(buttons, _content, tr("Accept"), QString::fromUtf8("mergePopoverAccept_%1").arg(k),
                                            tr("The merge chose for you: keep what it chose."));
            QObject::connect(accept, &QPushButton::clicked, this, [this, conflict]() {
                Gui* g = _graph->getGui();
                const std::vector<std::size_t> now = MergeConflictResolve::indicesOf(g, std::vector<Serialization::MergeConflict>(1, conflict));
                if (!now.empty()) {
                    MergeConflictResolve::accept(g, now);
                }
            });
        }
        buttons->addStretch();
        grid->addLayout(buttons, at, 3, 1, 2);
    }
    if (MergeConflictPreview* preview = _graph->getMergePreview()) {
        // Indices shift as conflicts are resolved, so a hover from before may name another one.
        preview->clearHover();
        preview->setShownConflicts(indices);
    }

    const std::string nodeId = _nodeId;
    const bool update = gui->hasPendingTemplateUpdate();
    std::vector<std::string> knobNames;
    // keptEdit: a local edit the update keeps, whose Theirs is the version the update replaces.
    const auto addKnobButtons = [&](const NodeChangeRows::Row& row, const TableRow& cells, bool keptEdit) {
        const std::string knobName = row.knob;
        knobNames.push_back(knobName);
        ++resolvable;
        const QString name = QString::fromStdString(knobName);
        cells.ours->setObjectName(QString::fromUtf8("mergePopoverOurs_%1").arg(name));
        cells.theirs->setObjectName(QString::fromUtf8("mergePopoverTheirs_%1").arg(name));
        QPushButton* ours = addRowButton(grid, cells.line, 3, _content, tr("Use Ours"), QString::fromUtf8("mergePopoverUseOurs_%1").arg(name),
                                         update ? tr("Keep %1 as it is now when the update is applied.").arg(row.label)
                                                : tr("Keep %1 as it is in this graph.").arg(row.label));
        QPushButton* theirs = addRowButton(grid, cells.line, 4, _content, tr("Use Theirs"), QString::fromUtf8("mergePopoverUseTheirs_%1").arg(name),
                                           keptEdit     ? tr("Give %1 the value the template had before this update, now.").arg(row.label)
                                               : update ? tr("Give %1 the value the update brings, now.").arg(row.label)
                                                        : tr("Give %1 the value the compared version has.").arg(row.label));
        // Outside an update preview the graph keeps its own value until Theirs is chosen, and so
        // does a local edit the update keeps.
        const bool oursDefault = !update || keptEdit || gui->isKnobKeptInUpdate(nodeId, knobName);
        markDefaultCell(oursDefault ? cells.ours : cells.theirs);
        QObject::connect(ours, &QPushButton::clicked, this, [this, nodeId, knobName, update, keptEdit]() {
            if (update && !keptEdit) {
                _graph->getGui()->setKnobKeptInUpdate(nodeId, knobName, true);
            }
        });
        QObject::connect(theirs, &QPushButton::clicked, this, [this, nodeId, knobName]() {
            _graph->getGui()->setKnobKeptInUpdate(nodeId, knobName, false);
            QString error;
            showError(MergePicks::takeKnob(_graph, nodeId, knobName, &error) ? QString() : error);
        });
    };
    if (change) {
        for (const NodeChangeRows::Row& row : NodeChangeRows::table(*change)) {
            const TableRow cells = addTableRow(row);
            if (!row.knob.empty() && (change->kind == ProjectMerge::NodeChange::eChanged)) {
                addKnobButtons(row, cells, false);
            } else if (change->kind == ProjectMerge::NodeChange::eAdded) {
                // In an update preview the node is one the update removes.
                ++resolvable;
                cells.ours->setObjectName(QString::fromUtf8("mergePopoverOurs_node"));
                cells.theirs->setObjectName(QString::fromUtf8("mergePopoverTheirs_node"));
                markDefaultCell((!update || gui->isNodeKeptInUpdate(nodeId)) ? cells.ours : cells.theirs);
                QPushButton* ours = addRowButton(grid, cells.line, 3, _content, tr("Use Ours"), QString::fromUtf8("mergePopoverUseOurs_node"),
                                                 update ? tr("Keep the node, as it is now, when the update is applied.")
                                                        : tr("Keep the node in this graph."));
                QObject::connect(ours, &QPushButton::clicked, this, [this, nodeId, update]() {
                    if (update) {
                        MergePicks::keepInUpdate(_graph, std::vector<std::string>(1, nodeId), true);
                    }
                });
                QPushButton* theirs = addRowButton(grid, cells.line, 4, _content, tr("Use Theirs"), QString::fromUtf8("mergePopoverUseTheirs_node"),
                                                   update ? tr("Remove the node now, as the update would.")
                                                          : tr("Remove the node, which the compared version does not have."));
                QObject::connect(theirs, &QPushButton::clicked, this, [this, nodeId]() {
                    const std::vector<std::string> ids(1, nodeId);
                    MergePicks::keepInUpdate(_graph, ids, false);
                    QString error;
                    showError(MergePicks::removeAdded(_graph, ids, &error) ? QString() : error);
                });
            }
        }
    }
    std::vector<std::string> keptKnobs;
    if (kept) {
        for (const NodeChangeRows::Row& row : NodeChangeRows::table(*kept)) {
            if (!row.knob.empty() && (std::find(knobNames.begin(), knobNames.end(), row.knob) != knobNames.end())) {
                continue;
            }
            const TableRow cells = addTableRow(row);
            if (!row.knob.empty() && (kept->kind == ProjectMerge::NodeChange::eChanged)) {
                addKnobButtons(row, cells, true);
                keptKnobs.push_back(row.knob);
            }
        }
    }
    box->addLayout(grid);

    QHBoxLayout* footer = new QHBoxLayout;
    footer->setSpacing(kSpacing);
    const bool changed = (change && (change->kind == ProjectMerge::NodeChange::eChanged)) || (kept && (kept->kind == ProjectMerge::NodeChange::eChanged));
    if (changed) {
        const std::vector<std::string> ids(1, nodeId);
        QPushButton* revert = addButton(footer, _content, MergePicks::revertLabel(gui, ids), QString::fromUtf8("mergePopoverRevertNode"),
                                        (update && change) ? tr("Give the node what the update would make of it, now.")
                                            : update       ? tr("Give the node the state the template had before this update, now.")
                                                           : tr("Give the node the state the compared version has."));
        QObject::connect(revert, &QPushButton::clicked, this, [this, ids]() {
            QString error;
            showError(MergePicks::revert(_graph, ids, &error) ? QString() : error);
        });
    }
    footer->addStretch();
    box->addLayout(footer);
    if (resolvable > 1) {
        QPushButton* oursForAll = addButton(footer, _content, tr("Ours for All"), QString::fromUtf8("mergePopoverOursForAll"),
                                            indices.empty() ? tr("Keep every row listed here as it is in this graph.")
                                                            : tr("Give every conflict listed here the state this project had."));
        QPushButton* theirsForAll = addButton(footer, _content, tr("Theirs for All"), QString::fromUtf8("mergePopoverTheirsForAll"),
                                              indices.empty() ? tr("Give every row listed here the other side's state, now.")
                                                              : tr("Give every conflict listed here the state the other side had."));
        if (!indices.empty()) {
            std::vector<Serialization::MergeConflict> listed;
            for (std::size_t index : indices) {
                listed.push_back(conflicts[index]);
            }
            const auto bindAll = [this, listed](QPushButton* button, ProjectMerge::ConflictSide side) {
                QObject::connect(button, &QPushButton::clicked, this, [this, listed, side]() {
                    QString error;
                    Gui* g = _graph->getGui();
                    showError(resolveSide(g, MergeConflictResolve::indicesOf(g, listed), side, &error) ? QString() : error);
                });
            };
            bindAll(oursForAll, ProjectMerge::ConflictSide::eMine);
            bindAll(theirsForAll, ProjectMerge::ConflictSide::eTheirs);
        } else {
            // Outside an update preview, and for the edits an update keeps, the graph already has Ours.
            std::vector<std::string> pinnable;
            if (update && change && (change->kind == ProjectMerge::NodeChange::eChanged)) {
                for (const std::string& knobName : knobNames) {
                    if (std::find(keptKnobs.begin(), keptKnobs.end(), knobName) == keptKnobs.end()) {
                        pinnable.push_back(knobName);
                    }
                }
            }
            const bool added = change && (change->kind == ProjectMerge::NodeChange::eAdded);
            const bool keepNode = update && added;
            oursForAll->setEnabled(!pinnable.empty() || keepNode);
            QObject::connect(oursForAll, &QPushButton::clicked, this, [this, nodeId, pinnable, keepNode]() {
                for (const std::string& knobName : pinnable) {
                    _graph->getGui()->setKnobKeptInUpdate(nodeId, knobName, true);
                }
                if (keepNode) {
                    MergePicks::keepInUpdate(_graph, std::vector<std::string>(1, nodeId), true);
                }
                rebuild();
            });
            theirsForAll->setEnabled(added || changed);
            QObject::connect(theirsForAll, &QPushButton::clicked, this, [this, nodeId, knobNames, added]() {
                const std::vector<std::string> ids(1, nodeId);
                for (const std::string& knobName : knobNames) {
                    _graph->getGui()->setKnobKeptInUpdate(nodeId, knobName, false);
                }
                if (added) {
                    MergePicks::keepInUpdate(_graph, ids, false);
                }
                QString error;
                const bool done = added ? MergePicks::removeAdded(_graph, ids, &error) : MergePicks::revert(_graph, ids, &error);
                showError(done ? QString() : error);
            });
        }
    }

    _layout->insertWidget(0, _content);
    // A layout shows a widget added to a visible parent only once events run; the rows are
    // current now, so their buttons must be too.
    _content->show();
    adjustSize();
    show();
    raise();
    reposition();
} // MergePopover::rebuild

void
MergePopover::rebuildGhost()
{
    Gui* gui = _graph->getGui();
    const ProjectMerge::ChangeSummary* summary = gui->getGraphComparison();
    const bool update = gui->hasPendingTemplateUpdate();
    const ProjectMerge::NodeChange* change = summary ? summary->find(_nodeId) : 0;
    // An update preview's own ghosts are nodes it adds; its kept ones are local deletions.
    bool incoming = update;
    if (!change || (change->kind != ProjectMerge::NodeChange::eRemoved)) {
        change = (summary && update) ? summary->findKept(_nodeId) : 0;
        incoming = false;
    }
    if (!change || (change->kind != ProjectMerge::NodeChange::eRemoved)) {
        dismiss();

        return;
    }
    if (_content) {
        _content->hide();
        _content->deleteLater();
    }
    _rows.clear();
    _content = new QWidget(this);
    QVBoxLayout* box = new QVBoxLayout(_content);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(kSpacing);
    const QString heading = QString::fromStdString(change->scriptName);
    _rows << heading;
    addLabel(box, _content, heading, true);

    QGridLayout* grid = new QGridLayout;
    grid->setSpacing(kSpacing);
    addCell(grid, 0, 1, _content, tr("Ours"), true);
    addCell(grid, 0, 2, _content, tr("Theirs"), true);
    for (const NodeChangeRows::Row& row : NodeChangeRows::table(*change)) {
        _rows << NodeChangeRows::text(row);
        addCell(grid, 1, 0, _content, row.label, false);
        QLabel* ours = addCell(grid, 1, 1, _content, row.ours, false);
        QLabel* theirs = addCell(grid, 1, 2, _content, row.theirs, false);
        ours->setObjectName(QString::fromUtf8("mergePopoverOurs_node"));
        theirs->setObjectName(QString::fromUtf8("mergePopoverTheirs_node"));
        markDefaultCell((incoming && !gui->isNodeKeptInUpdate(_nodeId)) ? theirs : ours);
    }
    QPushButton* useOurs = addRowButton(grid, 1, 3, _content, tr("Use Ours"), QString::fromUtf8("mergePopoverUseOurs_node"),
                                        incoming ? tr("Leave the node out when the update is applied.")
                                                 : tr("Leave the node out of this graph."));
    const std::vector<std::string> ids(1, _nodeId);
    QObject::connect(useOurs, &QPushButton::clicked, this, [this, ids, incoming]() {
        if (incoming) {
            MergePicks::keepInUpdate(_graph, ids, true);
        }
    });
    QPushButton* useTheirs = addRowButton(grid, 1, 4, _content, tr("Use Theirs"), QString::fromUtf8("mergePopoverUseTheirs_node"),
                                          incoming ? tr("Add the node now, as the update would.") : tr("Bring the node back."));
    QObject::connect(useTheirs, &QPushButton::clicked, this, [this, ids, incoming]() {
        if (incoming) {
            MergePicks::keepInUpdate(_graph, ids, false);
        }
        QString error;
        showError(MergePicks::restore(_graph, ids, ProjectMerge::SpliceMode::eAsk, &error) ? QString() : error);
    });
    box->addLayout(grid);
    _layout->insertWidget(0, _content);
    _content->show();
    adjustSize();
    show();
    raise();
    reposition();
}

void
MergePopover::reposition()
{
    if (!_open) {
        return;
    }
    const QSize area = _graph->viewport()->size();
    const int gap = 8;
    if (_forProject) {
        // The merge bar runs along the bottom of the graph, just below its view.
        move(gap, std::max(0, area.height() - height() - gap));

        return;
    }
    Gui* gui = _graph->getGui();
    QRectF scene;
    if (_forGhost) {
        scene = _graph->getGhostRect(_nodeId);
    } else {
        const NodeGuiPtr node = nodeGuiOf(gui ? gui->getApp()->getProject() : ProjectPtr(), _nodeId);
        if (!node) {
            return;
        }
        scene = node->mapToScene(node->boundingRect()).boundingRect();
    }
    if (scene.isEmpty()) {
        return;
    }
    const QPoint right = _graph->mapFromScene(scene.topRight());
    const QPoint left = _graph->mapFromScene(scene.topLeft());
    int x = right.x() + gap;
    if ((x + width() > area.width()) && (left.x() - gap - width() >= 0)) {
        x = left.x() - gap - width();
    }
    x = std::max(0, std::min(x, area.width() - width()));
    const int y = std::max(0, std::min(right.y(), area.height() - height()));
    move(x, y);
}

void
MergePopover::keyPressEvent(QKeyEvent* e)
{
    if ((e->key() == Qt::Key_Escape) && (e->modifiers() == Qt::NoModifier)) {
        dismiss();
        e->accept();

        return;
    }
    QFrame::keyPressEvent(e);
}

bool
MergePopover::eventFilter(QObject* watched,
                          QEvent* e)
{
    if ((e->type() == QEvent::Enter) || (e->type() == QEvent::Leave)) {
        const QVariant index = watched->property(kIndexProperty);
        MergeConflictPreview* preview = _graph->getMergePreview();
        if (index.isValid() && preview) {
            if (e->type() == QEvent::Enter) {
                preview->hover((std::size_t)index.toULongLong(), (ProjectMerge::ConflictSide)watched->property(kSideProperty).toInt());
            } else {
                preview->clearHover();
            }
        }
    } else if (_open && (e->type() == QEvent::MouseButtonPress)) {
        QWidget* widget = qobject_cast<QWidget*>(watched);
        // The graph handles its own clicks: one on a preview ghost picks and leaves the popover open.
        if (widget && (widget != this) && !isAncestorOf(widget) && (widget != _graph) && !_graph->isAncestorOf(widget)) {
            dismiss();
        }
    }

    return QFrame::eventFilter(watched, e);
}

NATRON_NAMESPACE_EXIT
NATRON_NAMESPACE_USING
#include "moc_MergePopover.cpp"
