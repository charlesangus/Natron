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

#ifndef Gui_HeldOverlayPress_h
#define Gui_HeldOverlayPress_h

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

NATRON_NAMESPACE_ENTER

// How a press arriving at the viewer's overlays was dispatched, before any replay.
enum class OverlayPressPath {
    // No overlay took it.
    None,
    // An overlay took it without a warp chain's pen map.
    Direct,
    // An overlay took it through its chain's map for the current state.
    CurrentMap,
    // An overlay took it through the map last prepared for the same legs, frame and view.
    EarlierMap,
    // It waits for an overlay's pen map.
    Held
};

// The name a script sees: "none", "direct", "current", "earlier" or "held".
const char* overlayPressPathName(OverlayPressPath path);

/*
 * Holds a viewer press whose overlay cannot yet map the pen back through its warps, with the
 * motions and the release that follow it, until the map is ready, then hands the whole gesture
 * back in order. A held press never falls through to the viewer's own press handling: when the
 * map does not arrive by the deadline, the gesture is handed to the overlays after the held one,
 * and when none of them takes it, or a key or another press cancels the hold, the gesture is
 * dropped and the input up to its release is swallowed. Times are in milliseconds on any
 * monotonic clock; the caller re-checks the map and calls advance() at nextCheckMs().
 */
class HeldOverlayPress {
public:
    // How long a press waits for its map, from the press.
    static constexpr std::int64_t kDeadlineMs = 3000;
    // How often the map is re-checked while a press is held.
    static constexpr std::int64_t kRecheckMs = 20;
    // The most events queued after the press; past it the oldest motion gives way.
    static constexpr std::size_t kMaxQueuedEvents = 1024;

    struct PenEvent {
        enum class Kind {
            Press,
            Motion,
            Release
        };
        Kind kind = Kind::Press;
        double viewportX = 0.;
        double viewportY = 0.;
        double x = 0.;
        double y = 0.;
        double pressure = 1.;
        double timestamp = 0.;
    };

    // What the map of the held overlay is at a re-check.
    enum class MapState {
        Pending,
        Ready,
        // The node is gone or the time or view changed: the held press means nothing any more.
        Invalid
    };

    // What the caller does after an operation.
    struct Action {
        enum class Kind {
            KeepWaiting,
            // Send press, then events, to the overlays, and report the press with finishReplay().
            Replay,
            // The deadline passed with the map still pending: send press, then events, to the
            // overlays after the held one only, and report the press with finishReplay().
            PassOn,
            Drop,
            // Nothing was held.
            None
        };
        Kind kind = Kind::None;
        PenEvent press;
        std::vector<PenEvent> events;
    };

    // How the replayed press went.
    enum class ReplayOutcome {
        Taken,
        Declined,
        PendingAgain
    };

    enum class Phase {
        Idle,
        Waiting,
        // A replay is under way: the caller is sending the press.
        Replaying,
        // The gesture was dropped before its release, which ends the swallowing.
        Swallowing
    };

    // Starts holding press at nowMs, replacing any held gesture.
    void hold(const PenEvent& press,
              std::int64_t nowMs);

    // Queues a motion or release after the held press. False when nothing is waiting. Once a
    // release ended the queue, later events are dropped and return true until the hold ends, so
    // that none reaches the overlays ahead of the replayed gesture. While swallowing, a release
    // ends the swallowing and returns true, as does a motion, which is dropped.
    bool queue(const PenEvent& event);

    // Re-checks at nowMs with the held overlay's map in state.
    Action advance(std::int64_t nowMs,
                   MapState state);

    // A key was pressed: the held gesture is dropped.
    Action keyPress();

    // Another press began: the held gesture is dropped and the new press is handled normally,
    // so nothing is swallowed.
    Action secondPress();

    // After a Replay or PassOn, how its press went. Taken ends the hold and Declined drops it. A
    // replayed press pending again waits again with the events it had before the original
    // deadline and is passed on after it; a press passed on that is pending again is dropped.
    Action finishReplay(ReplayOutcome outcome,
                        std::int64_t nowMs);

    Phase phase() const { return _phase; }
    bool waiting() const { return _phase == Phase::Waiting; }
    bool swallowing() const { return _phase == Phase::Swallowing; }
    bool releaseQueued() const { return _releaseQueued; }
    std::int64_t deadlineMs() const { return _startMs + kDeadlineMs; }
    const PenEvent& press() const { return _press; }
    const std::deque<PenEvent>& queued() const { return _queued; }

    // When the caller next re-checks, or none while nothing waits.
    std::optional<std::int64_t> nextCheckMs(std::int64_t nowMs) const;

private:
    Action drop();
    Action replay(Action::Kind kind);

    Phase _phase = Phase::Idle;
    PenEvent _press;
    std::deque<PenEvent> _queued;
    bool _releaseQueued = false;
    bool _passingOn = false;
    std::int64_t _startMs = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_HeldOverlayPress_h
