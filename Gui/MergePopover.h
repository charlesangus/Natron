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

#ifndef Gui_MergePopover_h
#define Gui_MergePopover_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QFrame>
#include <QString>
#include <QStringList>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/ProjectMerge.h"

#include "Gui/GuiFwd.h"

class QLabel;
class QVBoxLayout;

NATRON_NAMESPACE_ENTER

/**
 * @brief A frameless, non-modal popover beside one node of a graph: a button for each choice of
 * each of the node's merge conflicts, Accept for those the merge chose without a choice, with All
 * Mine and All Theirs. While the graph comparison shows the node as added or changed, it lists
 * every change instead: each changed knob reads "Knob <label> differs, use:" with Ours and
 * Theirs, followed by its values, then inputs, rename, user knobs, roto shapes, tracks, position
 * and the rest, with Revert Local Changes (Take Update in an update preview). Opened for the
 * project, it sits above the merge bar and lists the conflicts of no node in the graph, project
 * settings among them. Hovering a choice previews it on the graph. It closes on Escape, on a click
 * elsewhere than on the graph, and once nothing is left to show; the graph closes it on its own
 * clicks.
 **/
class MergePopover
    : public QFrame {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit MergePopover(NodeGraph* graph);

    virtual ~MergePopover() OVERRIDE;

    // Shows the popover for node; returns false, leaving it closed, when node has nothing to show.
    bool openFor(const NodeGuiPtr& node);

    // Shows the conflicts of no node in the graph; returns false, leaving it closed, when there are none.
    bool openForProject();

    bool isOpen() const;
    bool isOpenForProject() const;

    // The node the popover is open for, empty when closed or open for the project.
    std::string nodeId() const;

    // The texts the popover shows, heading first, without its buttons; empty when closed.
    QStringList rows() const;

    // Keeps the popover beside its node after the view moved.
    void reposition();

    /**
     * @brief Gives the conflicts at indices the state side had, leaving those that cannot take
     * it, as one undo step. Returns false with error set when it failed.
     **/
    static bool resolveSide(Gui* gui,
                            const std::vector<std::size_t>& indices,
                            ProjectMerge::ConflictSide side,
                            QString* error);

    // The indices of the project's merge conflicts about nodeId.
    static std::vector<std::size_t> conflictsOf(const ProjectPtr& project,
                                                const std::string& nodeId);

    // The indices of the project's merge conflicts about no node it holds.
    static std::vector<std::size_t> projectConflictsOf(const ProjectPtr& project);

public Q_SLOTS:
    void dismiss();
    void rebuild();

protected:
    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE FINAL;
    virtual bool eventFilter(QObject* watched, QEvent* e) OVERRIDE FINAL;

private:
    void showError(const QString& error);
    void open();

    NodeGraph* _graph;
    bool _open;
    bool _forProject;
    std::string _nodeId;
    QStringList _rows;
    QVBoxLayout* _layout;
    QWidget* _content;
    QLabel* _error;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_MergePopover_h
