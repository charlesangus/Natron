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

#ifndef Gui_NodeGraphMergeBar_h
#define Gui_NodeGraphMergeBar_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QFrame>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/GuiFwd.h"

class QLabel;
class QPushButton;
class QWidget;

NATRON_NAMESPACE_ENTER

/**
 * @brief A bar along the bottom of a node graph, below its view, in two rows. While the Gui shows
 * a graph comparison, the first row names what is compared and counts the nodes beside swatches of
 * the overlay's colours, which serve as its legend: added, changed and removed, or in an update
 * preview incoming, changed, removed and kept. The second offers Previous and Next Change, Revert
 * Local Changes (Take Update in an update preview), Restore, Apply Update in an update preview,
 * Take All when the comparison was given one (see Gui::setGraphComparison()), and Clear
 * Comparison. Otherwise, while the project has merge conflicts, it counts them and
 * offers Previous and Next Conflict, Ours All and Theirs All; stepping reaches the conflicts of no
 * node in the graph too, shown in a popover above the bar. It is hidden when there is neither.
 **/
class NodeGraphMergeBar
    : public QFrame {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum ModeEnum {
        eModeNone,
        eModeComparison,
        eModeConflicts
    };

    explicit NodeGraphMergeBar(NodeGraph* graph);

    virtual ~NodeGraphMergeBar() OVERRIDE;

    // A comparison takes the bar over from the conflicts.
    static ModeEnum modeOf(Gui* gui);

    // "comparison", "conflicts" or "none".
    static QString modeName(ModeEnum mode);

    ModeEnum mode() const
    {
        return _mode;
    }

public Q_SLOTS:
    void refresh();

private:
    void showError(const QString& error);

    NodeGraph* _graph;
    ModeEnum _mode;
    QLabel* _compared;
    QWidget* _addedEntry;
    QLabel* _added;
    QWidget* _incomingEntry;
    QLabel* _incoming;
    QLabel* _changed;
    QLabel* _removed;
    QWidget* _keptEntry;
    QLabel* _kept;
    // In comparison mode, the merge conflicts waiting for the comparison to be cleared, such as
    // the splice choices a Restore adds; hidden when there are none.
    QWidget* _waitingEntry;
    QLabel* _waitingConflicts;
    QWidget* _conflictEntry;
    QLabel* _conflictCount;
    QWidget* _comparisonCounts;
    QWidget* _comparisonButtons;
    QWidget* _conflictButtons;
    QPushButton* _restoreSelected;
    QPushButton* _revertSelected;
    QPushButton* _applyUpdate;
    QPushButton* _takeAll;
    QLabel* _error;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_NodeGraphMergeBar_h
