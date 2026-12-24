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

#ifndef NATRON_GUI_CONNECTORCYCLE_H
#define NATRON_GUI_CONNECTORCYCLE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QPointer>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Gui/ConnectorLayout.h"
#include "Gui/GuiFwd.h"

class QKeyEvent;
class QStatusBar;
class QUndoCommand;
class QWheelEvent;

NATRON_NAMESPACE_ENTER

/**
 * @brief After a gesture connected a node, moves that connection among the node's candidate
 * connectors (Shift+wheel, Up and Down) until the user keeps it (Enter, a mouse press, any other key,
 * a selection change, a new undo entry) or cancels (Escape). The gesture is one undo entry, which
 * must stay the history's newest while the cycle lasts: each step re-points one command of that
 * entry in place, so that one undo still restores the state from before the gesture.
 **/
class ConnectorCycle {
public:
    /**
     * @brief How one client moves the connection, and what it does after a cancel.
     **/
    class Rewire {
    public:
        virtual ~Rewire()
        {
        }

        /**
         * @brief Moves the connection to candidate by re-pointing, in place, the one undo command
         * that made it. Returns false, leaving the connection where it was, when candidate is refused.
         **/
        virtual bool connectTo(const ConnectorHit& candidate) = 0;

        /**
         * @brief Disconnects inputNb of lifted, the input the gesture's pipe was picked up from,
         * once a cancel undid and discarded a creation and that input is still connected.
         **/
        virtual void disconnectLifted(const NodeGuiPtr& lifted, int inputNb) = 0;
    };

    explicit ConnectorCycle(NodeGraph* graph);

    ~ConnectorCycle();

    /**
     * @brief Called while the gesture's undo step is still open, once candidates[start] of connected
     * is connected: records the cycle, which begin() starts after that step closes, or nothing when
     * there are fewer than two candidates. Replaces any cycle recorded or running, keeping its
     * connection and clearing its highlights. lifted is set
     * only by a gesture that created connected after lifting a connection; a cancel then
     * disconnects it. Other gestures leave it null.
     **/
    void prepare(const NodeGuiPtr& connected,
                 const std::vector<ConnectorHit>& candidates,
                 std::size_t start,
                 std::unique_ptr<Rewire> rewire,
                 const NodeGuiPtr& lifted = NodeGuiPtr(),
                 int liftedInput = -1);

    /**
     * @brief Drops the recorded or running cycle, keeping its connection and clearing its
     * highlights.
     **/
    void forget();

    /**
     * @brief Ends a running cycle that is no longer live, as isLive() does; called when the undo
     * history changes, so that an undo, a redo or a new entry clears the highlights at once. A cycle
     * recorded but not yet begun is left alone.
     **/
    void refresh();

    /**
     * @brief Starts the cycle prepare() recorded for connected, highlighting its candidates and
     * taking the keyboard focus, with the history's newest entry as the one it must stay and the
     * current selection as the one a later selection change is measured against. Shows a hint in
     * the status bar until the cycle ends. Forgets it instead when connected is another node or the
     * history is empty.
     **/
    void begin(const NodeGuiPtr& connected);

    /**
     * @brief Whether a cycle runs: its entry is still the history's newest, none is being undone or
     * redone, and its node is alive. Ends a cycle that no longer is, keeping what it connected.
     **/
    bool isLive();

    /**
     * @brief Moves the connection step candidates on, wrapping and skipping candidates refused.
     **/
    void step(int step);

    /**
     * @brief Clears the highlights and ends the cycle, keeping the node and its connection, or
     * undoing and discarding the whole entry and then disconnecting the lifted input.
     **/
    void end(bool keep);

    /**
     * @brief Keeps the connection and ends the cycle when the selection is no longer the one begin()
     * saw; the selection signal is deferred, so the gesture's own selection never matches this.
     **/
    void onSelectionChanged();

    /**
     * @brief Whether a ShortcutOverride for e must reach the graph's key press instead of an action.
     **/
    bool takesShortcut(const QKeyEvent* e);

    /**
     * @brief Whether e was the cycle's to take. Any other key than a modifier ends the cycle,
     * keeping it, and is left for the graph.
     **/
    bool handleKey(const QKeyEvent* e);

    /**
     * @brief Whether e was the cycle's to take: only a wheel turned with Shift held steps, on
     * whichever axis is non-zero. Any other wheel is left to zoom the graph.
     **/
    bool handleWheel(QWheelEvent* e);

private:
    struct State {
        NodeGuiWPtr connected;
        std::vector<const NodeGui*> selection;
        std::vector<ConnectorHit> candidates;
        std::size_t current = 0;
        std::unique_ptr<Rewire> rewire;
        const QUndoCommand* entry = nullptr;
        NodeGuiWPtr liftedNode;
        int liftedInput = -1;
    };

    std::vector<const NodeGui*> selectionSnapshot() const;
    void showHint();

    // Clears the hint unless another message replaced it.
    void clearHint();

    void highlight(const NodeGuiPtr& connected) const;

    // Drops the state, clearing the highlights of the node it was recorded for.
    void clear();

    NodeGraph* const _graph;
    std::optional<State> _state;
    QPointer<QStatusBar> _hintBar;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_CONNECTORCYCLE_H
