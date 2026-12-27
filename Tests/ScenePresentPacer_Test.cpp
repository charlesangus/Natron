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

#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Gui/ScenePresentPacer.h"

NATRON_NAMESPACE_USING

namespace {
// Fences are the addresses of ints; a fence has signalled once its int is in signalled.
class ScenePresentPacerTest : public ::testing::Test {
protected:
    using Pacer = ScenePresentPacer<int>;

    Pacer::Fence fence(int i)
    {
        return &_fences[i];
    }

    void signal(int i)
    {
        _signalled.insert(fence(i));
    }

    std::unique_ptr<Pacer> makePacer()
    {
        return std::unique_ptr<Pacer>(new Pacer(
            [this](Pacer::Fence f) { return _signalled.count(f) != 0; },
            [this](Pacer::Fence f) { _released.push_back(f); }));
    }

    int _fences[8] = {};
    std::set<Pacer::Fence> _signalled;
    std::vector<Pacer::Fence> _released;
};
} // namespace

TEST_F(ScenePresentPacerTest, AFrameIsShownOnlyOnceItsFenceSignalsAndNeverWaits)
{
    std::unique_ptr<Pacer> pacer = makePacer();
    EXPECT_EQ(-1, pacer->frontTarget());
    const int back = pacer->backTarget();

    pacer->submitted(fence(0), 7);
    EXPECT_TRUE(pacer->inFlight());
    EXPECT_FALSE(pacer->poll()) << "the GPU has not finished the frame";
    EXPECT_FALSE(pacer->takeReady().has_value());
    EXPECT_TRUE(_released.empty());

    signal(0);
    EXPECT_TRUE(pacer->poll());
    EXPECT_FALSE(pacer->inFlight());
    EXPECT_EQ(back, pacer->frontTarget()) << "the finished target is the one shown";
    EXPECT_NE(back, pacer->backTarget()) << "the next frame draws into the other target";
    ASSERT_EQ(std::vector<Pacer::Fence> { fence(0) }, _released);
    std::optional<int> ready = pacer->takeReady();
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(7, *ready);
    EXPECT_FALSE(pacer->takeReady().has_value()) << "a frame is handed out once";
    EXPECT_FALSE(pacer->pending());
}

TEST_F(ScenePresentPacerTest, TheTargetsAlternateSoTheShownOneIsNeverDrawnInto)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    for (int i = 0; i < 4; ++i) {
        const int back = pacer->backTarget();
        pacer->submitted(fence(i), i);
        signal(i);
        ASSERT_TRUE(pacer->poll());
        ASSERT_TRUE(pacer->takeReady().has_value());
        EXPECT_EQ(back, pacer->frontTarget());
        EXPECT_NE(pacer->frontTarget(), pacer->backTarget());
    }
    EXPECT_EQ(4u, _released.size());
}

TEST_F(ScenePresentPacerTest, TheNewestFrameWinsAndEveryFenceIsReleasedOnce)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    pacer->submitted(fence(0), 0);
    pacer->submitted(fence(1), 1);
    ASSERT_EQ(std::vector<Pacer::Fence> { fence(0) }, _released) << "the replaced frame's fence goes at once";
    signal(0);
    EXPECT_FALSE(pacer->poll()) << "only the newest frame's fence counts";
    signal(1);
    ASSERT_TRUE(pacer->poll());
    std::optional<int> ready = pacer->takeReady();
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(1, *ready);
    EXPECT_EQ((std::vector<Pacer::Fence> { fence(0), fence(1) }), _released);
}

TEST_F(ScenePresentPacerTest, AFinishedFrameNotYetShownGivesWayToANewerOne)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    pacer->submitted(fence(0), 0);
    signal(0);
    ASSERT_TRUE(pacer->poll());
    const int first = pacer->frontTarget();
    pacer->submitted(fence(1), 1);
    EXPECT_NE(first, pacer->backTarget()) << "the finished frame's target is not drawn into";
    signal(1);
    ASSERT_TRUE(pacer->poll());
    std::optional<int> ready = pacer->takeReady();
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(1, *ready);
}

TEST_F(ScenePresentPacerTest, ClearReleasesTheFrameOnTheGpu)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    pacer->submitted(fence(0), 0);
    pacer->markOwed();
    pacer->clear();
    EXPECT_EQ(std::vector<Pacer::Fence> { fence(0) }, _released);
    EXPECT_FALSE(pacer->pending());
    EXPECT_EQ(-1, pacer->frontTarget());
    EXPECT_FALSE(pacer->takeOwed());
    pacer.reset();
    EXPECT_EQ(1u, _released.size()) << "the destructor releases nothing";
}

TEST_F(ScenePresentPacerTest, OwedIsTakenOnceAndASubmitPaysIt)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    pacer->markOwed();
    EXPECT_TRUE(pacer->takeOwed());
    EXPECT_FALSE(pacer->takeOwed());
    pacer->markOwed();
    pacer->submitted(fence(0), 0);
    EXPECT_FALSE(pacer->takeOwed()) << "the frame submitted draws what was asked for";
}

TEST_F(ScenePresentPacerTest, AMissingFenceCountsAsFinished)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    pacer->submitted(nullptr, 3);
    EXPECT_TRUE(pacer->poll());
    EXPECT_TRUE(_released.empty());
}

TEST_F(ScenePresentPacerTest, AFrameRenderedWhileAnotherWaitsDrawsIntoTheThirdTargetAndReplacesIt)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    pacer->submitted(fence(0), 0);
    signal(0);
    ASSERT_TRUE(pacer->poll());
    ASSERT_TRUE(pacer->takeReady().has_value());
    const int shown = pacer->shownTarget();

    pacer->submitted(fence(1), 1);
    signal(1);
    ASSERT_TRUE(pacer->poll());
    const int waiting = pacer->frontTarget();
    EXPECT_NE(shown, waiting);
    EXPECT_EQ(shown, pacer->shownTarget()) << "a finished frame is not shown until it is taken";
    EXPECT_TRUE(pacer->mayRenderAhead());

    const int ahead = pacer->backTarget();
    EXPECT_NE(shown, ahead);
    EXPECT_NE(waiting, ahead);
    pacer->submitted(fence(2), 2, ahead);
    EXPECT_FALSE(pacer->mayRenderAhead()) << "one frame on the GPU at a time";
    EXPECT_EQ(-1, pacer->backTarget()) << "every target is taken";
    pacer->poll();
    EXPECT_EQ(waiting, pacer->frontTarget()) << "the GPU has not finished it";

    signal(2);
    ASSERT_TRUE(pacer->poll());
    EXPECT_EQ(ahead, pacer->frontTarget());
    std::optional<int> ready = pacer->takeReady();
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(2, *ready) << "the replaced frame is dropped, never shown";
    EXPECT_FALSE(pacer->takeReady().has_value());
    EXPECT_EQ(ahead, pacer->shownTarget());
    EXPECT_EQ((std::vector<Pacer::Fence> { fence(0), fence(1), fence(2) }), _released);
}

TEST_F(ScenePresentPacerTest, AFrameThatReplacedAWaitingOneIsNotItselfReplaced)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    EXPECT_FALSE(pacer->mayRenderAhead()) << "nothing waits";
    pacer->submitted(fence(0), 0);
    EXPECT_FALSE(pacer->mayRenderAhead()) << "a frame is on the GPU";
    signal(0);
    ASSERT_TRUE(pacer->poll());
    ASSERT_TRUE(pacer->mayRenderAhead());
    pacer->submitted(fence(1), 1, pacer->backTarget());
    signal(1);
    ASSERT_TRUE(pacer->poll());
    EXPECT_FALSE(pacer->mayRenderAhead()) << "a chain of frames rendered ahead could keep any from being shown";
    std::optional<int> ready = pacer->takeReady();
    ASSERT_TRUE(ready.has_value());
    EXPECT_EQ(1, *ready);

    pacer->submitted(fence(2), 2);
    signal(2);
    ASSERT_TRUE(pacer->poll());
    EXPECT_TRUE(pacer->mayRenderAhead()) << "a frame started with nothing waiting may be replaced";
}

TEST_F(ScenePresentPacerTest, AFrameAheadWhoseWaitingFrameWasShownMayBeReplacedInTurn)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    pacer->submitted(fence(0), 0);
    signal(0);
    ASSERT_TRUE(pacer->poll());
    const int target = pacer->backTarget();
    pacer->submitted(fence(1), 1, target);
    std::optional<int> first = pacer->takeReady();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(0, *first);
    EXPECT_NE(target, pacer->shownTarget());
    signal(1);
    ASSERT_TRUE(pacer->poll());
    EXPECT_EQ(target, pacer->frontTarget()) << "the frame keeps the target it was started into";
    EXPECT_TRUE(pacer->mayRenderAhead());
    EXPECT_NE(pacer->shownTarget(), pacer->backTarget());
    EXPECT_NE(target, pacer->backTarget());
}

TEST_F(ScenePresentPacerTest, ClearForgetsTheShownAndWaitingFrames)
{
    std::unique_ptr<Pacer> pacer = makePacer();

    pacer->submitted(fence(0), 0);
    signal(0);
    ASSERT_TRUE(pacer->poll());
    ASSERT_TRUE(pacer->takeReady().has_value());
    pacer->submitted(fence(1), 1);
    signal(1);
    ASSERT_TRUE(pacer->poll());
    pacer->clear();
    EXPECT_EQ(-1, pacer->shownTarget());
    EXPECT_EQ(-1, pacer->frontTarget());
    EXPECT_FALSE(pacer->pending());
    EXPECT_FALSE(pacer->takeReady().has_value());
    EXPECT_EQ(0, pacer->backTarget());
}

TEST(SceneFrameLatchTest, UntimedFramesStartAtOnce)
{
    SceneFrameLatch latch;
    EXPECT_TRUE(latch.empty());
    EXPECT_EQ(0., latch.costP90());
    EXPECT_EQ(0., latch.latchMs(16.7, 3.));
}

TEST(SceneFrameLatchTest, WaitsThePeriodLessTheFrameCostAndMargin)
{
    SceneFrameLatch latch;
    for (int i = 0; i < 10; ++i) {
        latch.note(4.);
    }
    EXPECT_DOUBLE_EQ(4., latch.costP90());
    EXPECT_NEAR(9.7, latch.latchMs(16.7, 3.), 1e-9);
    EXPECT_NEAR(1.3, latch.latchMs(8.3, 3.), 1e-9) << "a faster screen leaves less to wait";
}

TEST(SceneFrameLatchTest, FollowsTheSlowFramesNotTheMedian)
{
    SceneFrameLatch latch;
    for (int i = 0; i < 8; ++i) {
        latch.note(2.);
    }
    latch.note(10.);
    latch.note(12.);
    EXPECT_DOUBLE_EQ(10., latch.costP90()) << "nearest rank 9 of 10";
    EXPECT_NEAR(3.7, latch.latchMs(16.7, 3.), 1e-9);
}

TEST(SceneFrameLatchTest, ASlowGpuNeverWaits)
{
    SceneFrameLatch latch;
    for (int i = 0; i < 5; ++i) {
        latch.note(20.);
    }
    EXPECT_EQ(0., latch.latchMs(16.7, 3.));
    EXPECT_EQ(0., SceneFrameLatch::latchMs(16.7, 14., 3.));
}

TEST(SceneFrameLatchTest, CountsTheLatchFromTheSwapNotItsNews)
{
    EXPECT_NEAR(6.7, SceneFrameLatch::remainingMs(9.7, 3.), 1e-9) << "the news of the swap came 3 ms late";
    EXPECT_NEAR(9.7, SceneFrameLatch::remainingMs(9.7, 0.), 1e-9);
    EXPECT_EQ(0., SceneFrameLatch::remainingMs(9.7, 12.)) << "news later than the latch starts the frame at once";
    EXPECT_NEAR(9.7, SceneFrameLatch::remainingMs(9.7, -0.5), 1e-9) << "a swap stamped after now waits the whole latch";
    EXPECT_EQ(0., SceneFrameLatch::remainingMs(0., 1.));
}

TEST(SceneOverlayDeferralTest, OutsideLivePaintTheOverlayNeverWaits)
{
    SceneOverlayDeferral deferral;
    EXPECT_FALSE(deferral.defer(false, 0.));
    EXPECT_FALSE(deferral.waiting());
    EXPECT_FALSE(deferral.expire(false, false, 100., 16.7)) << "nothing waits";
}

TEST(SceneOverlayDeferralTest, ShownWithTheFrameItWaitedFor)
{
    SceneOverlayDeferral deferral;
    EXPECT_TRUE(deferral.defer(true, 0.));
    EXPECT_TRUE(deferral.defer(true, 5.)) << "a later change waits with the first";
    EXPECT_TRUE(deferral.waiting());
    deferral.shown();
    EXPECT_FALSE(deferral.waiting());
    EXPECT_FALSE(deferral.expire(true, false, 20., 16.7)) << "the frame's compose showed it";
    EXPECT_TRUE(deferral.defer(true, 21.)) << "the next change waits again";
}

TEST(SceneOverlayDeferralTest, PresentedAloneWhenNoFrameComes)
{
    SceneOverlayDeferral deferral;
    EXPECT_TRUE(deferral.defer(true, 0.));
    EXPECT_TRUE(deferral.expire(true, false, 16.7, 16.7));
    EXPECT_FALSE(deferral.defer(true, 17.)) << "once due, the compose presents it";
    EXPECT_FALSE(deferral.expire(true, false, 18., 16.7)) << "already due";
    deferral.shown();
    EXPECT_TRUE(deferral.defer(true, 30.));
}

TEST(SceneOverlayDeferralTest, WaitsForAFrameOnItsWayButNotForever)
{
    SceneOverlayDeferral deferral;
    EXPECT_TRUE(deferral.defer(true, 100.));
    EXPECT_FALSE(deferral.expire(true, true, 116.7, 16.7));
    EXPECT_TRUE(deferral.defer(true, 120.)) << "the wait counts from the first change";
    EXPECT_FALSE(deferral.expire(true, true, 133.3, 16.7));
    EXPECT_TRUE(deferral.expire(true, true, 100. + SceneOverlayDeferral::kLongestPeriods * 16.7 + 0.1, 16.7));
    EXPECT_FALSE(deferral.defer(true, 134.));
}

TEST(SceneOverlayDeferralTest, PenUpPresentsTheWaitingOverlay)
{
    SceneOverlayDeferral deferral;
    EXPECT_TRUE(deferral.defer(true, 0.));
    EXPECT_TRUE(deferral.expire(false, true, 1., 16.7));
}

TEST(SceneFrameLatchTest, KeepsOnlyTheLatestFrames)
{
    SceneFrameLatch latch;
    for (std::size_t i = 0; i < SceneFrameLatch::kSamples; ++i) {
        latch.note(15.);
    }
    EXPECT_EQ(0., latch.latchMs(16.7, 3.));
    for (std::size_t i = 0; i < SceneFrameLatch::kSamples; ++i) {
        latch.note(1.);
    }
    EXPECT_DOUBLE_EQ(1., latch.costP90()) << "the slow frames have all been replaced";
}

TEST(SceneFrameLatchTest, IgnoresInvalidSamples)
{
    SceneFrameLatch latch;
    latch.note(-1.);
    latch.note(std::numeric_limits<double>::quiet_NaN());
    EXPECT_TRUE(latch.empty());
    latch.note(5.);
    latch.clear();
    EXPECT_TRUE(latch.empty());
}

namespace {
// Fences are the addresses of ints, as for the pacer.
class ScenePresentHandoffTest : public ::testing::Test {
protected:
    using Handoff = ScenePresentHandoff;

    Handoff::Fence fence(int i)
    {
        return &_fences[i];
    }

    Handoff::Frame frame(int i,
                         int width = 64,
                         int height = 32)
    {
        Handoff::Frame f;
        f.fence = fence(i);
        f.texture = 7;
        f.width = width;
        f.height = height;
        f.serial = std::uint64_t(i);

        return f;
    }

    // A compose that draws frame i, as the composing thread does it.
    void compose(Handoff& handoff,
                 int i,
                 int width = 64,
                 int height = 32)
    {
        const Handoff::Begin begin = handoff.beginCompose();
        ASSERT_TRUE(begin.may);
        handoff.composed(frame(i, width, height));
    }

    int _fences[8] = {};
};
} // namespace

TEST_F(ScenePresentHandoffTest, AFrameIsTakenThenCopiedThenSwappedInOrder)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    compose(handoff, 1);
    Handoff::Taken taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(fence(1), taken.frame.fence);
    EXPECT_EQ(1u, taken.frame.serial);
    EXPECT_TRUE(handoff.presenting());
    EXPECT_FALSE(handoff.take().taken);
    const Handoff::Copied copied = handoff.copied(fence(2));
    EXPECT_EQ(nullptr, copied.replaced);
    EXPECT_FALSE(copied.composeOwed);
    EXPECT_FALSE(handoff.presenting());
    EXPECT_EQ(0u, handoff.swappedSerial());
    handoff.swapped(taken.frame.serial);
    EXPECT_EQ(1u, handoff.swappedSerial());
    // The next compose waits on the copy before drawing over the target it read.
    const Handoff::Begin begin = handoff.beginCompose();
    EXPECT_TRUE(begin.may);
    EXPECT_EQ(fence(2), begin.copied);
    EXPECT_EQ(nullptr, begin.dropped);
}

TEST_F(ScenePresentHandoffTest, AComposeIsRefusedWhileTheTargetIsReadAndOwedAfter)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    compose(handoff, 1);
    ASSERT_TRUE(handoff.take().taken);
    EXPECT_FALSE(handoff.beginCompose().may);
    const Handoff::Copied copied = handoff.copied(fence(2));
    EXPECT_TRUE(copied.composeOwed);
    EXPECT_TRUE(handoff.beginCompose().may);
}

TEST_F(ScenePresentHandoffTest, NothingIsTakenWhileNotPresentable)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    compose(handoff, 1);
    EXPECT_FALSE(handoff.take().taken);
    handoff.setPresentable(true);
    handoff.setPresentable(false);
    EXPECT_FALSE(handoff.take().taken);
    EXPECT_FALSE(handoff.presenting());
    handoff.setPresentable(true);
    const Handoff::Taken taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(fence(1), taken.frame.fence);
}

TEST_F(ScenePresentHandoffTest, AFrameNotTakenIsDroppedByTheNextCompose)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    compose(handoff, 1);
    const Handoff::Begin begin = handoff.beginCompose();
    ASSERT_TRUE(begin.may);
    EXPECT_EQ(fence(1), begin.dropped);
    handoff.composed(frame(2));
    handoff.setPresentable(true);
    const Handoff::Taken taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(fence(2), taken.frame.fence);
}

TEST_F(ScenePresentHandoffTest, AFrameOfAnotherSizeThanTheWindowIsDropped)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    compose(handoff, 1);
    handoff.setWindowSize(80, 40);
    Handoff::Taken taken = handoff.take();
    EXPECT_FALSE(taken.taken);
    ASSERT_EQ(1u, taken.dropped.size());
    EXPECT_EQ(fence(1), taken.dropped[0]);
    EXPECT_FALSE(handoff.presenting());
    compose(handoff, 2, 80, 40);
    taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(80, taken.frame.width);
    EXPECT_EQ(40, taken.frame.height);
}

TEST_F(ScenePresentHandoffTest, ACopyNeverWaitedOnIsHandedBackWhenReplaced)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    compose(handoff, 1);
    ASSERT_TRUE(handoff.take().taken);
    EXPECT_EQ(nullptr, handoff.copied(fence(2)).replaced);
    // A frame composed before the copy was published needs no wait on it.
    handoff.composed(frame(3));
    ASSERT_TRUE(handoff.take().taken);
    EXPECT_EQ(fence(2), handoff.copied(fence(4)).replaced);
    const std::vector<Handoff::Fence> left = handoff.drain();
    ASSERT_EQ(1u, left.size());
    EXPECT_EQ(fence(4), left[0]);
    EXPECT_TRUE(handoff.drain().empty());
}

TEST_F(ScenePresentHandoffTest, WaitTakeWakesForAFrameAndForStop)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    Handoff::Taken taken;
    std::thread presenter([&handoff, &taken]() { taken = handoff.waitTake(); });
    compose(handoff, 1);
    handoff.setPresentable(true);
    presenter.join();
    EXPECT_TRUE(taken.taken);
    EXPECT_FALSE(taken.stopped);
    EXPECT_EQ(fence(1), taken.frame.fence);
    handoff.copied(nullptr);

    Handoff::Taken stopped;
    std::thread idle([&handoff, &stopped]() { stopped = handoff.waitTake(); });
    handoff.stop();
    idle.join();
    EXPECT_TRUE(stopped.stopped);
    EXPECT_FALSE(stopped.taken);
    compose(handoff, 2);
    EXPECT_TRUE(handoff.take().stopped);
    handoff.restart();
    const Handoff::Taken again = handoff.take();
    ASSERT_TRUE(again.taken);
    EXPECT_EQ(fence(2), again.frame.fence);
}

TEST_F(ScenePresentHandoffTest, PresentAgainCopiesTheLastFrameWithNoFence)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    EXPECT_EQ(0u, handoff.presentAgain(5)) << "nothing was taken to show again";
    compose(handoff, 1);
    ASSERT_TRUE(handoff.take().taken);
    EXPECT_EQ(nullptr, handoff.copied(fence(2)).replaced);
    handoff.swapped(1);

    EXPECT_EQ(5u, handoff.presentAgain(5));
    const Handoff::Taken again = handoff.take();
    ASSERT_TRUE(again.taken);
    EXPECT_EQ(nullptr, again.frame.fence);
    EXPECT_EQ(7u, again.frame.texture);
    EXPECT_EQ(5u, again.frame.serial);
    EXPECT_TRUE(handoff.presenting());
    EXPECT_FALSE(handoff.beginCompose().may) << "the target is being copied again";
    const Handoff::Copied copied = handoff.copied(fence(3));
    EXPECT_EQ(fence(2), copied.replaced);
    EXPECT_TRUE(copied.composeOwed);
    const Handoff::Begin begin = handoff.beginCompose();
    ASSERT_TRUE(begin.may);
    EXPECT_EQ(fence(3), begin.copied);
}

TEST_F(ScenePresentHandoffTest, PresentAgainWhileCopyingCopiesOnceMoreAfter)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    compose(handoff, 1);
    ASSERT_TRUE(handoff.take().taken);
    EXPECT_EQ(6u, handoff.presentAgain(6));
    EXPECT_FALSE(handoff.take().taken) << "one copy at a time";
    handoff.copied(fence(2));
    const Handoff::Taken again = handoff.take();
    ASSERT_TRUE(again.taken);
    EXPECT_EQ(nullptr, again.frame.fence);
    EXPECT_EQ(6u, again.frame.serial);
    handoff.copied(fence(3));
    EXPECT_FALSE(handoff.take().taken) << "asked once, copied once";
}

TEST_F(ScenePresentHandoffTest, AFrameWaitingStandsInForPresentAgain)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    compose(handoff, 1);
    ASSERT_TRUE(handoff.take().taken);
    handoff.copied(fence(2));
    compose(handoff, 3);
    EXPECT_EQ(3u, handoff.presentAgain(9));
    const Handoff::Taken taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(fence(3), taken.frame.fence);
    EXPECT_EQ(3u, taken.frame.serial);
    handoff.copied(fence(4));
    EXPECT_FALSE(handoff.take().taken);
}

TEST_F(ScenePresentHandoffTest, PresentAgainAfterDrainShowsNothing)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    compose(handoff, 1);
    ASSERT_TRUE(handoff.take().taken);
    handoff.copied(fence(2));
    handoff.drain();
    EXPECT_EQ(0u, handoff.presentAgain(4));
    EXPECT_FALSE(handoff.take().taken);
}

TEST_F(ScenePresentHandoffTest, AComposeDropsAFramePresentedAgainUntaken)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    compose(handoff, 1);
    ASSERT_TRUE(handoff.take().taken);
    handoff.copied(fence(2));
    EXPECT_EQ(4u, handoff.presentAgain(4));
    const Handoff::Begin begin = handoff.beginCompose();
    ASSERT_TRUE(begin.may);
    EXPECT_EQ(nullptr, begin.dropped) << "a frame shown again carries no fence";
    EXPECT_EQ(fence(2), begin.copied);
    handoff.composed(frame(5));
    const Handoff::Taken taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(fence(5), taken.frame.fence);
}

TEST_F(ScenePresentHandoffTest, PresentAgainCarriesTheOverlayItWasAskedFor)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    const Handoff::Begin begin = handoff.beginCompose();
    ASSERT_TRUE(begin.may);
    Handoff::Frame first = frame(1);
    first.overlaySequence = 2;
    handoff.composed(first);
    Handoff::Taken taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(2u, taken.frame.overlaySequence);
    handoff.copied(fence(2));

    EXPECT_EQ(5u, handoff.presentAgain(5, 3));
    taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(3u, taken.frame.overlaySequence);

    // Asked while copying: the copy after carries it.
    EXPECT_EQ(6u, handoff.presentAgain(6, 4));
    EXPECT_FALSE(handoff.take().taken);
    handoff.copied(fence(3));
    taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(6u, taken.frame.serial);
    EXPECT_EQ(4u, taken.frame.overlaySequence);
}

TEST_F(ScenePresentHandoffTest, AFrameWaitingForPresentAgainTakesTheNewerOverlay)
{
    Handoff handoff;
    handoff.setWindowSize(64, 32);
    handoff.setPresentable(true);
    compose(handoff, 1);
    ASSERT_TRUE(handoff.take().taken);
    handoff.copied(fence(2));
    const Handoff::Begin begin = handoff.beginCompose();
    ASSERT_TRUE(begin.may);
    Handoff::Frame waiting = frame(3);
    waiting.overlaySequence = 4;
    handoff.composed(waiting);
    EXPECT_EQ(3u, handoff.presentAgain(9, 6));
    const Handoff::Taken taken = handoff.take();
    ASSERT_TRUE(taken.taken);
    EXPECT_EQ(3u, taken.frame.serial);
    EXPECT_EQ(6u, taken.frame.overlaySequence);
}

namespace {
// Overlay images of 32-bit pixels, rows padded past the width as QImage pads them.
struct OverlayPixels {
    int width;
    int height;
    std::ptrdiff_t stride;
    std::vector<unsigned char> bytes;

    OverlayPixels(int w,
                  int h)
        : width(w)
        , height(h)
        , stride(std::ptrdiff_t(w) * 4 + 8)
        , bytes(std::size_t(stride) * std::size_t(h), 0)
    {
    }

    void set(int x,
             int y,
             unsigned char value)
    {
        bytes[std::size_t(y * stride + x * 4 + 3)] = value;
    }

    SceneOverlayRect damageTo(const OverlayPixels& after) const
    {
        return sceneOverlayDamage(bytes.data(), stride, after.bytes.data(), after.stride, width, height);
    }
};

SceneOverlayRect
overlayRect(int x,
            int y,
            int w,
            int h)
{
    return SceneOverlayRect { x, y, w, h };
}
} // namespace

TEST(SceneOverlayDamageTest, SameImagesHaveNoDamage)
{
    OverlayPixels a(16, 8);
    OverlayPixels b(16, 8);
    // Padding past the width is never part of the image.
    b.bytes[std::size_t(16 * 4)] = 9;
    EXPECT_TRUE(a.damageTo(b).empty());
    EXPECT_TRUE(a.damageTo(a).empty());
}

TEST(SceneOverlayDamageTest, BoundsEveryChangedPixel)
{
    OverlayPixels a(16, 8);
    OverlayPixels b(16, 8);
    b.set(3, 2, 255);
    EXPECT_EQ(overlayRect(3, 2, 1, 1), a.damageTo(b));
    b.set(12, 5, 10);
    EXPECT_EQ(overlayRect(3, 2, 10, 4), a.damageTo(b));
    // A pixel cleared is as much a change as one drawn.
    EXPECT_EQ(overlayRect(3, 2, 10, 4), b.damageTo(a));
    OverlayPixels c(16, 8);
    c.set(0, 7, 1);
    c.set(15, 0, 1);
    EXPECT_EQ(overlayRect(0, 0, 16, 8), a.damageTo(c));
}

TEST(SceneOverlayDamageTest, RowsBetweenChangesKeepTheWidestColumns)
{
    OverlayPixels a(32, 16);
    OverlayPixels b(32, 16);
    b.set(10, 1, 1);
    b.set(4, 7, 1);
    b.set(20, 9, 1);
    b.set(11, 14, 1);
    EXPECT_EQ(overlayRect(4, 1, 17, 14), a.damageTo(b));
}

TEST(SceneOverlayDamageTest, UnionOfRects)
{
    EXPECT_EQ(overlayRect(1, 2, 3, 4), SceneOverlayRect().united(overlayRect(1, 2, 3, 4)));
    EXPECT_EQ(overlayRect(1, 2, 3, 4), overlayRect(1, 2, 3, 4).united(SceneOverlayRect()));
    EXPECT_EQ(overlayRect(0, 0, 10, 10), overlayRect(0, 0, 2, 2).united(overlayRect(8, 8, 2, 2)));
    EXPECT_TRUE(overlayRect(5, 5, 0, 3).empty());
}

TEST(SceneOverlayQueueTest, TakeHasTheNewestImageAndEveryChangeSinceTheLastTake)
{
    SceneOverlayQueue<int> queue;
    SceneOverlayQueue<int>::Taken taken = queue.take();
    EXPECT_EQ(0, taken.image);
    EXPECT_TRUE(taken.damage.empty());

    queue.post(1, overlayRect(0, 0, 2, 2));
    queue.post(2, overlayRect(10, 10, 2, 2));
    // An image the same as the one before changes nothing, but is still the newest.
    queue.post(3, SceneOverlayRect());
    taken = queue.take();
    EXPECT_EQ(3, taken.image);
    EXPECT_EQ(overlayRect(0, 0, 12, 12), taken.damage);

    taken = queue.take();
    EXPECT_EQ(3, taken.image);
    EXPECT_TRUE(taken.damage.empty());

    queue.post(4, overlayRect(4, 4, 1, 1));
    taken = queue.take();
    EXPECT_EQ(4, taken.image);
    EXPECT_EQ(overlayRect(4, 4, 1, 1), taken.damage);
}

TEST(SceneOverlayQueueTest, ATakeUpToASequenceLeavesNewerImagesForLater)
{
    SceneOverlayQueue<int> queue;
    EXPECT_EQ(0u, queue.newest());
    EXPECT_EQ(1u, queue.post(1, overlayRect(0, 0, 2, 2)));
    EXPECT_EQ(2u, queue.post(2, overlayRect(10, 10, 2, 2)));
    EXPECT_EQ(3u, queue.post(3, overlayRect(20, 20, 1, 1)));
    EXPECT_EQ(3u, queue.newest());

    // The frame was handed over with image 2: image 3, drawn after, is not blended over it.
    SceneOverlayQueue<int>::Taken taken = queue.take(2);
    EXPECT_EQ(2, taken.image);
    EXPECT_EQ(2u, taken.sequence);
    EXPECT_EQ(overlayRect(0, 0, 12, 12), taken.damage);

    // A frame handed over before any image newer than the one taken keeps it, changing nothing.
    taken = queue.take(2);
    EXPECT_EQ(2, taken.image);
    EXPECT_EQ(2u, taken.sequence);
    EXPECT_TRUE(taken.damage.empty());

    taken = queue.take(3);
    EXPECT_EQ(3, taken.image);
    EXPECT_EQ(3u, taken.sequence);
    EXPECT_EQ(overlayRect(20, 20, 1, 1), taken.damage);
}

TEST(SceneOverlayQueueTest, MergedPostsNeverHandOutANewerImage)
{
    SceneOverlayQueue<int> queue;
    queue.post(1, overlayRect(0, 0, 1, 1));
    queue.take();
    const int posts = int(SceneOverlayQueue<int>::kKept) + 2;
    for (int i = 0; i < posts; ++i) {
        queue.post(2 + i, overlayRect(i + 1, 0, 1, 1));
    }
    // Image 2 was merged into a newer one: a frame handed over with it gets the image taken before.
    SceneOverlayQueue<int>::Taken taken = queue.take(2);
    EXPECT_EQ(1, taken.image);
    EXPECT_EQ(1u, taken.sequence);
    EXPECT_TRUE(taken.damage.empty());

    // Every change since the last take is still covered once a newer image is taken.
    taken = queue.take();
    EXPECT_EQ(1 + posts, taken.image);
    EXPECT_EQ(overlayRect(1, 0, posts, 1), taken.damage);
}

TEST(SceneOverlayQueueTest, PostsFromAnotherThreadAreAllCovered)
{
    SceneOverlayQueue<int> queue;
    std::thread drawer([&queue]() {
        for (int i = 0; i < 1000; ++i) {
            queue.post(i + 1, overlayRect(i % 50, i / 50, 1, 1));
        }
    });
    SceneOverlayRect covered;
    int newest = 0;
    for (int i = 0; i < 200; ++i) {
        const SceneOverlayQueue<int>::Taken taken = queue.take();
        EXPECT_GE(taken.image, newest);
        newest = taken.image;
        covered = covered.united(taken.damage);
    }
    drawer.join();
    const SceneOverlayQueue<int>::Taken last = queue.take();
    covered = covered.united(last.damage);
    EXPECT_EQ(1000, last.image);
    EXPECT_EQ(overlayRect(0, 0, 50, 20), covered);
}
