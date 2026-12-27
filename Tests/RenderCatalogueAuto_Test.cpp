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

#include <functional>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/RenderCatalogueAuto.h"

NATRON_NAMESPACE_USING

namespace {

struct FakeClock {
    double now = 0.;
    bool armed = false;
    double due = 0.;
    std::function<void()> fire;
};

class FakeAutoSnapTimer
    : public AutoSnapTimer {
public:
    explicit FakeAutoSnapTimer(const std::shared_ptr<FakeClock>& clock)
        : _clock(clock)
    {
    }

    double now() const override
    {
        return _clock->now;
    }

    void start(double delaySeconds,
               const std::function<void()>& fire) override
    {
        _clock->armed = true;
        _clock->due = _clock->now + delaySeconds;
        _clock->fire = fire;
    }

    void stop() override
    {
        _clock->armed = false;
    }

private:
    std::shared_ptr<FakeClock> _clock;
};

class AutoSnapHarness {
public:
    explicit AutoSnapHarness(double waitSeconds = 2.,
                             double limitSeconds = 10.)
        : clock(std::make_shared<FakeClock>())
        , scheduler(std::unique_ptr<AutoSnapTimer>(new FakeAutoSnapTimer(clock)), [this]() { requests.push_back(clock->now); }, [this]() { return unchanged; })
    {
        Serialization::CatalogueAutoOptions options;
        options.enabled = true;
        options.waitSeconds = waitSeconds;
        options.limitSeconds = limitSeconds;
        scheduler.setOptions(options);
    }

    // Moves the clock to t, firing the timer on the way when it falls due.
    void advanceTo(double t)
    {
        while (clock->armed && (clock->due <= t)) {
            clock->now = std::max(clock->now, clock->due);
            clock->armed = false;
            const std::function<void()> fire = clock->fire;
            fire();
        }
        clock->now = t;
    }

    void edit(double t)
    {
        advanceTo(t);
        scheduler.noteEdit();
    }

    void render(double start,
                double end)
    {
        advanceTo(start);
        scheduler.noteRenderStarted();
        advanceTo(end);
        scheduler.noteRenderFinished();
    }

    std::shared_ptr<FakeClock> clock;
    std::vector<double> requests;
    bool unchanged = false;
    AutoSnapScheduler scheduler;
};

} // anon namespace

TEST(RenderCatalogueAutoTest, FiresWaitSecondsAfterTheLastEdit)
{
    AutoSnapHarness harness;
    harness.edit(0.);
    harness.edit(1.);
    harness.render(1.2, 1.5);
    EXPECT_TRUE(harness.scheduler.isPending());
    harness.advanceTo(20.);
    ASSERT_EQ(harness.requests.size(), 1u);
    EXPECT_DOUBLE_EQ(harness.requests[0], 3.);
}

TEST(RenderCatalogueAutoTest, ANewerEditCancelsThePendingRequest)
{
    AutoSnapHarness harness;
    harness.edit(0.);
    harness.render(0.2, 0.5);
    harness.edit(1.);
    EXPECT_FALSE(harness.scheduler.isPending());
    harness.advanceTo(2.5);
    EXPECT_TRUE(harness.requests.empty());
    harness.render(2.6, 2.8);
    harness.advanceTo(20.);
    ASSERT_EQ(harness.requests.size(), 1u);
    EXPECT_DOUBLE_EQ(harness.requests[0], 3.);
}

TEST(RenderCatalogueAutoTest, ARenderStartedBeforeTheEditTakesNone)
{
    AutoSnapHarness harness;
    harness.edit(0.);
    harness.scheduler.noteRenderStarted();
    harness.edit(0.5);
    harness.advanceTo(1.);
    harness.scheduler.noteRenderFinished();
    harness.advanceTo(20.);
    EXPECT_TRUE(harness.requests.empty());
}

TEST(RenderCatalogueAutoTest, ConstantEditsFireAtMostOncePerLimit)
{
    AutoSnapHarness harness;
    for (int t = 0; t < 30; ++t) {
        harness.edit(t);
        harness.render(t + 0.2, t + 0.5);
    }
    harness.advanceTo(60.);
    EXPECT_LE(harness.requests.size(), 1u);

    AutoSnapHarness spaced;
    for (int t = 0; t < 30; t += 3) {
        spaced.edit(t);
        spaced.render(t + 0.2, t + 0.5);
    }
    spaced.advanceTo(60.);
    ASSERT_GE(spaced.requests.size(), 2u);
    for (std::size_t i = 1; i < spaced.requests.size(); ++i) {
        EXPECT_GE(spaced.requests[i] - spaced.requests[i - 1], 10.);
    }
    for (double t = 0.; t < 60.; t += 10.) {
        int inWindow = 0;
        for (double r : spaced.requests) {
            inWindow += ((r >= t) && (r < t + 10.)) ? 1 : 0;
        }
        EXPECT_LE(inWindow, 1);
    }
}

TEST(RenderCatalogueAutoTest, ARenderWithNoEditTakesNone)
{
    AutoSnapHarness harness;
    harness.render(0., 0.5);
    harness.render(5., 5.5);
    harness.advanceTo(30.);
    EXPECT_TRUE(harness.requests.empty());

    harness.edit(30.);
    harness.render(30.2, 30.5);
    harness.advanceTo(40.);
    ASSERT_EQ(harness.requests.size(), 1u);
    harness.render(41., 41.5);
    harness.advanceTo(80.);
    EXPECT_EQ(harness.requests.size(), 1u);
}

TEST(RenderCatalogueAutoTest, AnUnchangedGraphIsSkipped)
{
    AutoSnapHarness harness;
    harness.unchanged = true;
    harness.edit(0.);
    harness.render(0.2, 0.5);
    harness.advanceTo(20.);
    EXPECT_TRUE(harness.requests.empty());
    EXPECT_FALSE(harness.scheduler.isPending());

    harness.unchanged = false;
    harness.edit(20.);
    harness.render(20.2, 20.5);
    harness.advanceTo(30.);
    ASSERT_EQ(harness.requests.size(), 1u);
    EXPECT_DOUBLE_EQ(harness.requests[0], 22.);
}

TEST(RenderCatalogueAutoTest, DisabledTakesNone)
{
    AutoSnapHarness harness;
    Serialization::CatalogueAutoOptions options = harness.scheduler.getOptions();
    options.enabled = false;
    harness.scheduler.setOptions(options);
    harness.edit(0.);
    harness.render(0.2, 0.5);
    harness.advanceTo(20.);
    EXPECT_TRUE(harness.requests.empty());
}
