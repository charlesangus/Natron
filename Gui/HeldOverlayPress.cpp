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

#include "HeldOverlayPress.h"

#include <algorithm>

NATRON_NAMESPACE_ENTER

const char*
overlayPressPathName(OverlayPressPath path)
{
    switch (path) {
    case OverlayPressPath::None:
        return "none";
    case OverlayPressPath::Direct:
        return "direct";
    case OverlayPressPath::CurrentMap:
        return "current";
    case OverlayPressPath::EarlierMap:
        return "earlier";
    case OverlayPressPath::Held:
        return "held";
    }

    return "none";
}

void
HeldOverlayPress::hold(const PenEvent& press,
                       std::int64_t nowMs)
{
    _phase = Phase::Waiting;
    _press = press;
    _press.kind = PenEvent::Kind::Press;
    _queued.clear();
    _releaseQueued = false;
    _passingOn = false;
    _startMs = nowMs;
}

bool
HeldOverlayPress::queue(const PenEvent& event)
{
    if (_phase == Phase::Swallowing) {
        if (event.kind == PenEvent::Kind::Release) {
            _phase = Phase::Idle;
        }

        return true;
    }
    if ((_phase != Phase::Waiting) || (event.kind == PenEvent::Kind::Press)) {
        return false;
    }
    if (_releaseQueued) {
        return true;
    }
    if (event.kind == PenEvent::Kind::Release) {
        _releaseQueued = true;
    } else if (_queued.size() >= kMaxQueuedEvents) {
        // A motion carries an absolute position, so the next one stands in for the oldest.
        _queued.pop_front();
    }
    _queued.push_back(event);

    return true;
}

HeldOverlayPress::Action
HeldOverlayPress::drop()
{
    _phase = _releaseQueued ? Phase::Idle : Phase::Swallowing;
    _queued.clear();
    _releaseQueued = false;
    _passingOn = false;
    Action action;
    action.kind = Action::Kind::Drop;

    return action;
}

HeldOverlayPress::Action
HeldOverlayPress::replay(Action::Kind kind)
{
    _phase = Phase::Replaying;
    _passingOn = (kind == Action::Kind::PassOn);
    Action action;
    action.kind = kind;
    action.press = _press;
    action.events.assign(_queued.begin(), _queued.end());

    return action;
}

HeldOverlayPress::Action
HeldOverlayPress::advance(std::int64_t nowMs,
                          MapState state)
{
    Action action;
    if (_phase != Phase::Waiting) {
        return action;
    }
    switch (state) {
    case MapState::Invalid:
        return drop();
    case MapState::Ready:
        return replay(Action::Kind::Replay);
    case MapState::Pending:
        break;
    }
    if (nowMs >= deadlineMs()) {
        return replay(Action::Kind::PassOn);
    }
    action.kind = Action::Kind::KeepWaiting;

    return action;
}

HeldOverlayPress::Action
HeldOverlayPress::keyPress()
{
    if ((_phase != Phase::Waiting) && (_phase != Phase::Replaying)) {
        return Action();
    }

    return drop();
}

HeldOverlayPress::Action
HeldOverlayPress::secondPress()
{
    const bool wasHolding = (_phase == Phase::Waiting) || (_phase == Phase::Replaying);
    _phase = Phase::Idle;
    _queued.clear();
    _releaseQueued = false;
    _passingOn = false;
    Action action;
    if (wasHolding) {
        action.kind = Action::Kind::Drop;
    }

    return action;
}

HeldOverlayPress::Action
HeldOverlayPress::finishReplay(ReplayOutcome outcome,
                               std::int64_t nowMs)
{
    if (_phase != Phase::Replaying) {
        return Action();
    }
    switch (outcome) {
    case ReplayOutcome::Taken:
        _phase = Phase::Idle;
        _queued.clear();
        _releaseQueued = false;
        _passingOn = false;

        return Action();
    case ReplayOutcome::Declined:
        return drop();
    case ReplayOutcome::PendingAgain:
        break;
    }
    if (_passingOn) {
        return drop();
    }
    if (nowMs >= deadlineMs()) {
        return replay(Action::Kind::PassOn);
    }
    _phase = Phase::Waiting;
    Action action;
    action.kind = Action::Kind::KeepWaiting;

    return action;
}

std::optional<std::int64_t>
HeldOverlayPress::nextCheckMs(std::int64_t nowMs) const
{
    if (_phase != Phase::Waiting) {
        return std::nullopt;
    }

    return std::max(nowMs, std::min(nowMs + kRecheckMs, deadlineMs()));
}

NATRON_NAMESPACE_EXIT
