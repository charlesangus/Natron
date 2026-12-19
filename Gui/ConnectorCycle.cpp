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

#include "ConnectorCycle.h"

#include <algorithm>
#include <utility>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QKeyEvent>
#include <QStatusBar>
#include <QUndoCommand>
#include <QWheelEvent>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/Node.h"

#include "Gui/Gui.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr int kStatusHintTimeoutMs = 0;
}

std::vector<const NodeGui*>
ConnectorCycle::selectionSnapshot() const
{
    std::vector<const NodeGui*> ret;
    for (const NodeGuiPtr& node : _graph->getSelectedNodes()) {
        ret.push_back(node.get());
    }
    std::sort(ret.begin(), ret.end());

    return ret;
}

void
ConnectorCycle::showHint() const
{
    if (_graph->getGui() && _graph->getGui()->statusBar()) {
        _graph->getGui()->statusBar()->showMessage(QObject::tr("Shift+scroll or Up/Down: move connection"), kStatusHintTimeoutMs);
    }
}

void
ConnectorCycle::clearHint() const
{
    if (_graph->getGui() && _graph->getGui()->statusBar()) {
        _graph->getGui()->statusBar()->clearMessage();
    }
}

void
ConnectorCycle::onSelectionChanged()
{
    if (_state && _state->entry && (selectionSnapshot() != _state->selection)) {
        end(true);
    }
}

ConnectorCycle::ConnectorCycle(NodeGraph* graph)
    : _graph(graph)
    , _state()
{
}

ConnectorCycle::~ConnectorCycle()
{
}

void
ConnectorCycle::prepare(const NodeGuiPtr& connected,
                        const std::vector<ConnectorHit>& candidates,
                        std::size_t start,
                        std::unique_ptr<Rewire> rewire,
                        const NodeGuiPtr& lifted,
                        int liftedInput)
{
    clear();
    if (!connected || !rewire || (start >= candidates.size())) {
        return;
    }
    State state;
    state.connected = connected;
    state.candidates = candidates;
    state.current = start;
    state.rewire = std::move(rewire);
    state.liftedNode = lifted;
    state.liftedInput = liftedInput;
    _state = std::move(state);
}

void
ConnectorCycle::forget()
{
    clear();
}

void
ConnectorCycle::clear()
{
    if (!_state) {
        return;
    }
    NodeGuiPtr connected = _state->connected.lock();
    const bool hinted = _state->entry && (_state->candidates.size() >= 2);
    _state.reset();
    if (hinted) {
        clearHint();
    }
    ConnectorLayout* layout = connected ? connected->getConnectorLayout() : NULL;
    if (layout) {
        layout->clearConnectorHighlights();
    }
    _graph->update();
}

void
ConnectorCycle::refresh()
{
    if (_state && _state->entry) {
        ignore_result(isLive());
    }
}

void
ConnectorCycle::highlight(const NodeGuiPtr& connected) const
{
    ConnectorLayout* layout = connected ? connected->getConnectorLayout() : NULL;

    if (layout && _state) {
        layout->highlightConnectors(_state->candidates);
    }
}

void
ConnectorCycle::begin(const NodeGuiPtr& connected)
{
    if (!_state) {
        return;
    }
    UndoHistory* history = _graph->getGui() ? _graph->getGui()->getUndoHistory() : NULL;
    const QUndoCommand* entry = history ? history->getLastCommand() : NULL;
    if (!connected || (_state->connected.lock() != connected) || !entry) {
        clear();

        return;
    }
    _state->entry = entry;
    _state->selection = selectionSnapshot();
    highlight(connected);
    if (_state->candidates.size() >= 2) {
        showHint();
    }
    _graph->setFocus(Qt::OtherFocusReason);
    _graph->update();
}

bool
ConnectorCycle::isLive()
{
    if (!_state) {
        return false;
    }
    UndoHistory* history = _graph->getGui() ? _graph->getGui()->getUndoHistory() : NULL;
    NodeGuiPtr connected = _state->connected.lock();
    if (history && connected && _state->rewire && _state->entry && !history->isReplaying() && (history->getLastCommand() == _state->entry)) {
        return true;
    }
    clear();

    return false;
}

void
ConnectorCycle::step(int step)
{
    if (!isLive()) {
        return;
    }
    const int count = (int)_state->candidates.size();
    if (count < 2) {
        return;
    }
    // A refused candidate is skipped, so that current always names the connection made.
    for (int tried = 1; tried < count; ++tried) {
        int next = ((int)_state->current + step * tried) % count;
        if (next < 0) {
            next += count;
        }
        if (_state->rewire->connectTo(_state->candidates[(std::size_t)next])) {
            _state->current = (std::size_t)next;
            break;
        }
    }
    highlight(_state->connected.lock());
    _graph->update();
}

void
ConnectorCycle::end(bool keep)
{
    if (!isLive()) {
        return;
    }
    State state = std::move(*_state);
    _state.reset();
    if (state.candidates.size() >= 2) {
        clearHint();
    }
    NodeGuiPtr connected = state.connected.lock();
    ConnectorLayout* layout = connected ? connected->getConnectorLayout() : NULL;
    if (layout) {
        layout->clearConnectorHighlights();
    }
    // Held here, the node would outlive the undo below that destroys it.
    connected.reset();
    if (keep) {
        _graph->update();

        return;
    }
    // Undone and then discarded, the node is destroyed, and no redo brings it back.
    UndoHistory* history = _graph->getGui()->getUndoHistory();
    history->undo();
    history->discardUndone();
    NodeGuiPtr lifted = state.liftedNode.lock();
    if (lifted && lifted->getNode()->getInput(state.liftedInput)) {
        state.rewire->disconnectLifted(lifted, state.liftedInput);
    }
    _graph->update();
} // ConnectorCycle::end

bool
ConnectorCycle::takesShortcut(const QKeyEvent* e)
{
    if (!isLive()) {
        return false;
    }
    const int key = e->key();

    return (key == Qt::Key_Up) || (key == Qt::Key_Down) || (key == Qt::Key_Return) || (key == Qt::Key_Enter) || (key == Qt::Key_Escape);
}

bool
ConnectorCycle::handleKey(const QKeyEvent* e)
{
    if (!isLive()) {
        return false;
    }
    switch (e->key()) {
    case Qt::Key_Down:
        step(1);

        return true;
    case Qt::Key_Up:
        step(-1);

        return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        end(true);

        return true;
    case Qt::Key_Escape:
        end(false);

        return true;
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Alt:
    case Qt::Key_Meta:

        return false;
    default:
        end(true);

        return false;
    }
} // ConnectorCycle::handleKey

bool
ConnectorCycle::handleWheel(QWheelEvent* e)
{
    if (!isLive()) {
        return false;
    }
    if (!(e->modifiers() & Qt::ShiftModifier)) {
        return false;
    }
    const QPoint angle = e->angleDelta();
    const int delta = (angle.y() != 0) ? angle.y() : angle.x();
    if (delta != 0) {
        step((delta < 0) ? 1 : -1);
    }
    e->accept();

    return true;
}

NATRON_NAMESPACE_EXIT
