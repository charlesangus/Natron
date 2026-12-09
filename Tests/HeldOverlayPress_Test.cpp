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

#include "Global/Macros.h"

#include <gtest/gtest.h>

#include "Gui/HeldOverlayPress.h"

NATRON_NAMESPACE_USING

namespace {
using PenEvent = HeldOverlayPress::PenEvent;
using Kind = PenEvent::Kind;
using ActionKind = HeldOverlayPress::Action::Kind;
using MapState = HeldOverlayPress::MapState;

constexpr std::int64_t kStart = 1000;

PenEvent
event(Kind kind,
      double x,
      double y = 0.)
{
    PenEvent e;

    e.kind = kind;
    e.viewportX = x * 10.;
    e.viewportY = y * 10.;
    e.x = x;
    e.y = y;
    e.timestamp = x;

    return e;
}

// Re-checks at every check time up to untilMs with the map pending, as the viewer's timer would,
// and returns the last action.
HeldOverlayPress::Action
waitPendingUntil(HeldOverlayPress& held,
                 std::int64_t untilMs)
{
    HeldOverlayPress::Action last;
    std::int64_t now = kStart;
    while (true) {
        std::optional<std::int64_t> next = held.nextCheckMs(now);
        if (!next || (*next > untilMs)) {
            break;
        }
        now = (*next == now) ? now + 1 : *next;
        last = held.advance(now, MapState::Pending);
    }

    return last;
}
} // namespace

TEST(HeldOverlayPress, PendingThenReadyReplaysTheGestureInOrder)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.waiting());
    EXPECT_TRUE(held.queue(event(Kind::Motion, 2.)));
    EXPECT_TRUE(held.queue(event(Kind::Motion, 3.)));
    EXPECT_TRUE(held.queue(event(Kind::Release, 4.)));
    // The release ends the queue: a hover motion after it is swallowed, not replayed.
    EXPECT_TRUE(held.queue(event(Kind::Motion, 5.)));

    EXPECT_EQ(ActionKind::KeepWaiting, held.advance(kStart + 20, MapState::Pending).kind);
    EXPECT_TRUE(held.waiting());

    const HeldOverlayPress::Action action = held.advance(kStart + 40, MapState::Ready);
    ASSERT_EQ(ActionKind::Replay, action.kind);
    EXPECT_EQ(Kind::Press, action.press.kind);
    EXPECT_EQ(1., action.press.x);
    ASSERT_EQ(3u, action.events.size());
    EXPECT_EQ(Kind::Motion, action.events[0].kind);
    EXPECT_EQ(2., action.events[0].x);
    EXPECT_EQ(Kind::Motion, action.events[1].kind);
    EXPECT_EQ(3., action.events[1].x);
    EXPECT_EQ(Kind::Release, action.events[2].kind);
    EXPECT_EQ(4., action.events[2].x);
    EXPECT_FALSE(held.waiting());

    EXPECT_EQ(ActionKind::None, held.finishReplay(HeldOverlayPress::ReplayOutcome::Taken, kStart + 40).kind);
    EXPECT_EQ(HeldOverlayPress::Phase::Idle, held.phase());
    EXPECT_FALSE(held.nextCheckMs(kStart + 40).has_value());
}

TEST(HeldOverlayPress, ReplayWithoutReleaseLeavesTheGestureLive)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Motion, 2.)));
    const HeldOverlayPress::Action action = held.advance(kStart + 20, MapState::Ready);
    ASSERT_EQ(ActionKind::Replay, action.kind);
    ASSERT_EQ(1u, action.events.size());
    held.finishReplay(HeldOverlayPress::ReplayOutcome::Taken, kStart + 20);
    // Later motions and the release are no longer queued: they reach the overlays as usual.
    EXPECT_FALSE(held.queue(event(Kind::Motion, 3.)));
    EXPECT_FALSE(held.queue(event(Kind::Release, 4.)));
}

TEST(HeldOverlayPress, NeverReadyPassesOnAtTheDeadlineThenDropsWhenDeclined)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Motion, 2.)));
    EXPECT_EQ(ActionKind::KeepWaiting, waitPendingUntil(held, kStart + HeldOverlayPress::kDeadlineMs - 1).kind);
    EXPECT_TRUE(held.waiting());

    const HeldOverlayPress::Action action = held.advance(kStart + 3000, MapState::Pending);
    ASSERT_EQ(ActionKind::PassOn, action.kind);
    EXPECT_EQ(1., action.press.x);
    ASSERT_EQ(1u, action.events.size());
    EXPECT_EQ(2., action.events[0].x);
    EXPECT_FALSE(held.waiting());

    EXPECT_EQ(ActionKind::Drop, held.finishReplay(HeldOverlayPress::ReplayOutcome::Declined, kStart + 3000).kind);

    // Input is swallowed until the release, which ends the swallowing.
    EXPECT_TRUE(held.swallowing());
    EXPECT_TRUE(held.queue(event(Kind::Motion, 3.)));
    EXPECT_TRUE(held.queue(event(Kind::Release, 4.)));
    EXPECT_EQ(HeldOverlayPress::Phase::Idle, held.phase());
    EXPECT_FALSE(held.queue(event(Kind::Motion, 5.)));
    // A late ready finds nothing to replay.
    EXPECT_EQ(ActionKind::None, held.advance(kStart + 4000, MapState::Ready).kind);
}

TEST(HeldOverlayPress, DeadlineAfterTheReleaseSwallowsNothing)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Release, 2.)));
    ASSERT_EQ(ActionKind::PassOn, held.advance(kStart + 3000, MapState::Pending).kind);
    EXPECT_EQ(ActionKind::Drop, held.finishReplay(HeldOverlayPress::ReplayOutcome::Declined, kStart + 3000).kind);
    EXPECT_EQ(HeldOverlayPress::Phase::Idle, held.phase());
    EXPECT_FALSE(held.queue(event(Kind::Motion, 3.)));
}

TEST(HeldOverlayPress, NextCheckStopsAtTheDeadline)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_EQ(kStart + HeldOverlayPress::kRecheckMs, held.nextCheckMs(kStart).value());
    EXPECT_EQ(kStart + HeldOverlayPress::kDeadlineMs, held.nextCheckMs(kStart + 2990).value());
}

TEST(HeldOverlayPress, KeyPressDropsTheHold)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Motion, 2.)));
    const HeldOverlayPress::Action action = held.keyPress();
    EXPECT_EQ(ActionKind::Drop, action.kind);
    EXPECT_TRUE(action.events.empty());
    EXPECT_FALSE(held.waiting());
    EXPECT_EQ(ActionKind::None, held.advance(kStart + 40, MapState::Ready).kind);
    // A key with nothing held does nothing.
    EXPECT_EQ(ActionKind::None, held.keyPress().kind);
}

TEST(HeldOverlayPress, SecondPressDropsTheHoldWithoutSwallowing)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Motion, 2.)));
    EXPECT_EQ(ActionKind::Drop, held.secondPress().kind);
    EXPECT_EQ(HeldOverlayPress::Phase::Idle, held.phase());
    // The new press's events are handled as usual.
    EXPECT_FALSE(held.queue(event(Kind::Motion, 3.)));
    EXPECT_FALSE(held.queue(event(Kind::Release, 4.)));
    EXPECT_EQ(ActionKind::None, held.advance(kStart + 40, MapState::Ready).kind);
}

TEST(HeldOverlayPress, SecondPressEndsSwallowing)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    held.keyPress();
    EXPECT_TRUE(held.swallowing());
    EXPECT_EQ(ActionKind::None, held.secondPress().kind);
    EXPECT_EQ(HeldOverlayPress::Phase::Idle, held.phase());
}

TEST(HeldOverlayPress, InvalidStateDropsTheHold)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_EQ(ActionKind::Drop, held.advance(kStart + 20, MapState::Invalid).kind);
    EXPECT_FALSE(held.waiting());
}

TEST(HeldOverlayPress, StateChangeKeepsWaitingUntilTheOriginalDeadline)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    // An edit while the press waits makes a new map, still pending at each re-check.
    EXPECT_EQ(ActionKind::KeepWaiting, held.advance(kStart + 1500, MapState::Pending).kind);
    EXPECT_EQ(ActionKind::KeepWaiting, held.advance(kStart + 2999, MapState::Pending).kind);
    EXPECT_EQ(kStart + 3000, held.deadlineMs());
    EXPECT_EQ(ActionKind::PassOn, held.advance(kStart + 3000, MapState::Pending).kind);
}

TEST(HeldOverlayPress, ReplayPendingAgainWaitsUntilTheOriginalDeadline)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Motion, 2.)));
    ASSERT_EQ(ActionKind::Replay, held.advance(kStart + 100, MapState::Ready).kind);
    EXPECT_EQ(ActionKind::KeepWaiting, held.finishReplay(HeldOverlayPress::ReplayOutcome::PendingAgain, kStart + 100).kind);
    EXPECT_TRUE(held.waiting());
    EXPECT_EQ(1u, held.queued().size());

    ASSERT_EQ(ActionKind::Replay, held.advance(kStart + 3100, MapState::Ready).kind);
    // Past the deadline, the press pending again goes to the overlays after the pending one.
    const HeldOverlayPress::Action passOn = held.finishReplay(HeldOverlayPress::ReplayOutcome::PendingAgain, kStart + 3100);
    ASSERT_EQ(ActionKind::PassOn, passOn.kind);
    EXPECT_EQ(1u, passOn.events.size());
    EXPECT_FALSE(held.waiting());
    EXPECT_EQ(ActionKind::Drop, held.finishReplay(HeldOverlayPress::ReplayOutcome::PendingAgain, kStart + 3100).kind);
    EXPECT_TRUE(held.swallowing());
}

TEST(HeldOverlayPress, PassOnTakenEndsTheHold)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Motion, 2.)));
    EXPECT_TRUE(held.queue(event(Kind::Release, 3.)));
    const HeldOverlayPress::Action action = held.advance(kStart + 3000, MapState::Pending);
    ASSERT_EQ(ActionKind::PassOn, action.kind);
    ASSERT_EQ(2u, action.events.size());
    EXPECT_EQ(Kind::Release, action.events[1].kind);
    EXPECT_EQ(ActionKind::None, held.finishReplay(HeldOverlayPress::ReplayOutcome::Taken, kStart + 3000).kind);
    EXPECT_EQ(HeldOverlayPress::Phase::Idle, held.phase());
    EXPECT_FALSE(held.queue(event(Kind::Motion, 4.)));
}

TEST(HeldOverlayPress, InvalidAtTheDeadlineDropsWithoutPassingOn)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_EQ(ActionKind::Drop, held.advance(kStart + 3000, MapState::Invalid).kind);
}

TEST(HeldOverlayPress, EventsAfterTheQueuedReleaseAreSwallowedUntilTheHoldEnds)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Release, 2.)));
    EXPECT_TRUE(held.queue(event(Kind::Motion, 3.)));
    EXPECT_TRUE(held.queue(event(Kind::Motion, 4.)));
    EXPECT_EQ(1u, held.queued().size());
    EXPECT_TRUE(held.waiting());

    const HeldOverlayPress::Action action = held.advance(kStart + 20, MapState::Ready);
    ASSERT_EQ(ActionKind::Replay, action.kind);
    ASSERT_EQ(1u, action.events.size());
    EXPECT_EQ(Kind::Release, action.events[0].kind);
    held.finishReplay(HeldOverlayPress::ReplayOutcome::Taken, kStart + 20);
    // Once replayed, hover motions go to the overlays as usual.
    EXPECT_FALSE(held.queue(event(Kind::Motion, 5.)));
}

TEST(HeldOverlayPress, KeyPressAfterTheQueuedReleaseSwallowsNothing)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Release, 2.)));
    EXPECT_EQ(ActionKind::Drop, held.keyPress().kind);
    EXPECT_EQ(HeldOverlayPress::Phase::Idle, held.phase());
    EXPECT_FALSE(held.queue(event(Kind::Motion, 3.)));
}

TEST(HeldOverlayPress, SecondPressAfterTheQueuedReleaseDropsTheHold)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Release, 2.)));
    EXPECT_EQ(ActionKind::Drop, held.secondPress().kind);
    EXPECT_EQ(HeldOverlayPress::Phase::Idle, held.phase());
    EXPECT_EQ(ActionKind::None, held.advance(kStart + 20, MapState::Ready).kind);
}

TEST(HeldOverlayPress, DeclinedReplayDropsTheRest)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 1.), kStart);
    EXPECT_TRUE(held.queue(event(Kind::Motion, 2.)));
    ASSERT_EQ(ActionKind::Replay, held.advance(kStart + 20, MapState::Ready).kind);
    EXPECT_EQ(ActionKind::Drop, held.finishReplay(HeldOverlayPress::ReplayOutcome::Declined, kStart + 20).kind);
    // No release came yet, so the gesture's remaining input is swallowed.
    EXPECT_TRUE(held.swallowing());
    EXPECT_TRUE(held.queue(event(Kind::Release, 3.)));
    EXPECT_EQ(HeldOverlayPress::Phase::Idle, held.phase());
}

TEST(HeldOverlayPress, MotionCapMergesTheOldest)
{
    HeldOverlayPress held;
    held.hold(event(Kind::Press, 0.), kStart);
    const std::size_t extra = 10;
    for (std::size_t i = 1; i <= HeldOverlayPress::kMaxQueuedEvents + extra; ++i) {
        EXPECT_TRUE(held.queue(event(Kind::Motion, (double)i)));
    }
    EXPECT_EQ(HeldOverlayPress::kMaxQueuedEvents, held.queued().size());
    EXPECT_EQ((double)(extra + 1), held.queued().front().x);
    EXPECT_EQ((double)(HeldOverlayPress::kMaxQueuedEvents + extra), held.queued().back().x);

    // The release is always kept.
    EXPECT_TRUE(held.queue(event(Kind::Release, -1.)));
    EXPECT_EQ(HeldOverlayPress::kMaxQueuedEvents + 1, held.queued().size());
    const HeldOverlayPress::Action action = held.advance(kStart + 20, MapState::Ready);
    ASSERT_EQ(ActionKind::Replay, action.kind);
    EXPECT_EQ(Kind::Release, action.events.back().kind);
}

// Scripts compare these names to tell a held press from one an overlay took at once.
TEST(HeldOverlayPress, PressPathNamesAreTheScriptNames)
{
    EXPECT_STREQ("none", overlayPressPathName(OverlayPressPath::None));
    EXPECT_STREQ("direct", overlayPressPathName(OverlayPressPath::Direct));
    EXPECT_STREQ("current", overlayPressPathName(OverlayPressPath::CurrentMap));
    EXPECT_STREQ("earlier", overlayPressPathName(OverlayPressPath::EarlierMap));
    EXPECT_STREQ("held", overlayPressPathName(OverlayPressPath::Held));
}
