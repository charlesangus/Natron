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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <chrono>
#include <string>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/MoonRayStall.h"
#include "Tests/Scene/MoonRayTestProcesses.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

using namespace HydraStall;
using MoonRayTestProcesses::ScopedEnv;

namespace {
typedef std::chrono::steady_clock Clock;

const char* const kStartupVariable = "NATRON_DELEGATE_STARTUP_STALL_S";
const char* const kEngineVariable = "NATRON_DELEGATE_ENGINE_STALL_S";
const char* const kMidRenderVariable = "NATRON_DELEGATE_STALL_S";

VtDictionary
heartbeatStats(double clock,
               const std::string& annotation)
{
    VtDictionary stats;
    stats["percentDone"] = VtValue(0.0);
    stats["totalClockTime"] = VtValue(clock);
    stats["renderProgressAnnotation"] = VtValue(annotation);

    return stats;
}

VtDictionary
framedStats(double percent,
            double clock)
{
    VtDictionary stats = heartbeatStats(clock, "Shading");
    stats["percentDone"] = VtValue(percent);

    return stats;
}

struct DefaultBounds {
    ScopedEnv startup { kStartupVariable, nullptr };
    ScopedEnv engine { kEngineVariable, nullptr };
    ScopedEnv midRender { kMidRenderVariable, nullptr };
};
} // namespace

TEST(MoonRayStallTest, AStatsLessSessionStallsAtTheStartupBound)
{
    const ScopedEnv startupBound(kStartupVariable, nullptr);
    ProgressStall stall;
    const Clock::time_point start = Clock::now();

    EXPECT_FALSE(stall.stalled(VtDictionary(), start));
    EXPECT_EQ(std::chrono::milliseconds(std::chrono::seconds(60)), stall.bound());
    EXPECT_FALSE(stall.stalled(VtDictionary(), start + std::chrono::seconds(59)));
    EXPECT_TRUE(stall.stalled(VtDictionary(), start + std::chrono::seconds(60)));
    EXPECT_FALSE(stall.framed());
    EXPECT_FALSE(stall.waitingForEngine());
}

TEST(MoonRayStallTest, AHeartbeatOnlyStatsStreamNeverStalls)
{
    const ScopedEnv startupBound(kStartupVariable, nullptr);
    ProgressStall stall;
    const Clock::time_point start = Clock::now();

    for (int second = 0; second < 600; second += 10) {
        const std::string annotation = (second < 300) ? "Connected" : "Render Prep " + std::to_string(second / 6) + "%";
        EXPECT_FALSE(stall.stalled(heartbeatStats(double(second), annotation), start + std::chrono::seconds(second))) << "at " << second << " s";
    }
    EXPECT_FALSE(stall.framed());
}

TEST(MoonRayStallTest, ASessionLoadingItsSceneIsNotBounded)
{
    const ScopedEnv startupBound(kStartupVariable, nullptr);
    ProgressStall stall;
    const Clock::time_point start = Clock::now();

    EXPECT_FALSE(stall.stalled(heartbeatStats(0., kMoonRayLoadingScene), start));
    EXPECT_FALSE(stall.stalled(heartbeatStats(0., kMoonRayLoadingScene), start + std::chrono::hours(1)));
}

TEST(MoonRayStallTest, TheStartupBoundComesFromTheEnvironmentWhenSet)
{
    const ScopedEnv startupBound(kStartupVariable, "5");
    ProgressStall stall;
    const Clock::time_point start = Clock::now();

    EXPECT_FALSE(stall.stalled(VtDictionary(), start));
    EXPECT_EQ(std::chrono::milliseconds(5000), stall.bound());
    EXPECT_FALSE(stall.stalled(VtDictionary(), start + std::chrono::milliseconds(4999)));
    EXPECT_TRUE(stall.stalled(VtDictionary(), start + std::chrono::seconds(5)));
}

TEST(MoonRayStallTest, TheStartupFailureNamesTheBoundAndSaysNoFrameCame)
{
    const std::string error = delegateStallError(std::chrono::seconds(60), false, false, std::string());

    EXPECT_NE(std::string::npos, error.find("sent no frame within 60 s")) << error;
    EXPECT_EQ(std::string::npos, error.find("stopped answering")) << error;
    EXPECT_NE(std::string::npos, delegateStallError(std::chrono::seconds(30), true, false, std::string()).find("stopped answering"));
}

// The failure describes the remade session only: the first one may have framed and met another
// bound before it went silent.
TEST(MoonRayStallTest, TheFailureDescribesOnlyTheRemadeSession)
{
    const std::string startup = delegateStallError(std::chrono::seconds(60), false, false, std::string());
    const std::string midRender = delegateStallError(std::chrono::seconds(30), true, false, std::string());
    const std::string engine = delegateStallError(std::chrono::seconds(30), false, true, std::string());

    EXPECT_NE(std::string::npos, startup.find("the new session sent no frame within 60 s")) << startup;
    EXPECT_EQ(startup.find("60 s"), startup.rfind("60 s")) << startup;
    EXPECT_NE(std::string::npos, midRender.find("the new session's progress held still for 30 s")) << midRender;
    EXPECT_NE(std::string::npos, engine.find("never came ready")) << engine;
    EXPECT_NE(std::string::npos, engine.find("the new render process sent nothing for 30 s")) << engine;
}

TEST(MoonRayStallTest, AHeartbeatThatStopsStallsAtTheBoundFromItsLastChange)
{
    const DefaultBounds bounds;
    ProgressStall stall;
    const Clock::time_point start = Clock::now();
    const int kLastBeat = 200;

    for (int second = 0; second <= kLastBeat; second += 10) {
        EXPECT_FALSE(stall.stalled(heartbeatStats(double(second), "Connected"), start + std::chrono::seconds(second))) << "at " << second << " s";
    }
    const VtDictionary frozen = heartbeatStats(double(kLastBeat), "Connected");
    EXPECT_FALSE(stall.stalled(frozen, start + std::chrono::seconds(kLastBeat + 59)));
    EXPECT_FALSE(stall.stalled(frozen, start + std::chrono::seconds(kLastBeat + 60) - std::chrono::milliseconds(1)));
    EXPECT_TRUE(stall.stalled(frozen, start + std::chrono::seconds(kLastBeat + 60)));
}

// A render process stuck while it is configured sends nothing, so hdMoonray's stats hold still at
// "Waiting for engine" and the engine bound, not the startup one, ends the wait.
TEST(MoonRayStallTest, ASessionWaitingForItsEngineStallsAtTheEngineBound)
{
    const DefaultBounds bounds;
    const ScopedEnv engineBound(kEngineVariable, "30");
    ProgressStall stall;
    const Clock::time_point start = Clock::now();
    const VtDictionary waiting = heartbeatStats(0., kMoonRayWaitingForEngine);

    EXPECT_FALSE(stall.stalled(waiting, start));
    EXPECT_TRUE(stall.waitingForEngine());
    EXPECT_EQ(std::chrono::milliseconds(30000), stall.bound());
    EXPECT_FALSE(stall.stalled(waiting, start + std::chrono::seconds(29)));
    EXPECT_TRUE(stall.stalled(waiting, start + std::chrono::seconds(30)));
}

TEST(MoonRayStallTest, AFramedSessionStallsAtTheMidRenderBound)
{
    const DefaultBounds bounds;
    ProgressStall stall;
    const Clock::time_point start = Clock::now();

    EXPECT_FALSE(stall.stalled(heartbeatStats(0., "Connected"), start));
    EXPECT_FALSE(stall.stalled(framedStats(10., 1.), start + std::chrono::seconds(5)));
    EXPECT_TRUE(stall.framed());
    EXPECT_EQ(std::chrono::milliseconds(std::chrono::seconds(30)), stall.bound());
    EXPECT_FALSE(stall.stalled(framedStats(10., 1.), start + std::chrono::seconds(34)));
    EXPECT_TRUE(stall.stalled(framedStats(10., 1.), start + std::chrono::seconds(35)));
}

TEST(MoonRayStallTest, AResetStartsAFreshWaitAtTheStartupBound)
{
    const DefaultBounds bounds;
    ProgressStall stall;
    const Clock::time_point start = Clock::now();
    const VtDictionary framed = framedStats(50., 3.);

    EXPECT_FALSE(stall.stalled(framed, start));
    EXPECT_TRUE(stall.stalled(framed, start + std::chrono::seconds(30)));
    stall.reset();
    EXPECT_FALSE(stall.framed());
    const Clock::time_point remade = start + std::chrono::seconds(31);
    EXPECT_FALSE(stall.stalled(VtDictionary(), remade));
    EXPECT_EQ(std::chrono::milliseconds(std::chrono::seconds(60)), stall.bound());
    EXPECT_FALSE(stall.stalled(VtDictionary(), remade + std::chrono::seconds(59)));
    EXPECT_TRUE(stall.stalled(VtDictionary(), remade + std::chrono::seconds(60)));
}

// The callers reset the wait once the engine is made again, as here.
TEST(MoonRayStallTest, AStuckStartupIsRemadeOnceThenFailsWithinTheBound)
{
    const DefaultBounds bounds;
    RemakeOnceStall stall;
    const Clock::time_point start = Clock::now();
    const VtDictionary connected = heartbeatStats(0., "Connected");

    EXPECT_EQ(StallVerdict::Waiting, stall.read(connected, start));
    EXPECT_EQ(StallVerdict::Waiting, stall.read(connected, start + std::chrono::seconds(59)));
    EXPECT_EQ(StallVerdict::Remake, stall.read(connected, start + std::chrono::seconds(60)));
    EXPECT_TRUE(stall.remade());
    stall.reset();

    const Clock::time_point remade = start + std::chrono::seconds(61);
    EXPECT_EQ(StallVerdict::Waiting, stall.read(connected, remade));
    EXPECT_EQ(StallVerdict::Waiting, stall.read(connected, remade + std::chrono::seconds(59)));
    EXPECT_EQ(StallVerdict::Fail, stall.read(connected, remade + std::chrono::seconds(60)));
    EXPECT_LE(remade + std::chrono::seconds(60) - start, std::chrono::seconds(2 * 60 + 1));
    const std::string failure = stall.failure(std::string());
    EXPECT_NE(std::string::npos, failure.find("sent no frame within 60 s")) << failure;
}

TEST(MoonRayStallTest, AClearedRemakeAllowsAnotherOne)
{
    const DefaultBounds bounds;
    RemakeOnceStall stall;
    const Clock::time_point start = Clock::now();

    EXPECT_EQ(StallVerdict::Waiting, stall.read(VtDictionary(), start));
    EXPECT_EQ(StallVerdict::Remake, stall.read(VtDictionary(), start + std::chrono::seconds(60)));
    stall.reset();
    stall.clearRemake();
    EXPECT_FALSE(stall.remade());
    const Clock::time_point next = start + std::chrono::seconds(61);
    EXPECT_EQ(StallVerdict::Waiting, stall.read(VtDictionary(), next));
    EXPECT_EQ(StallVerdict::Remake, stall.read(VtDictionary(), next + std::chrono::seconds(60)));
}
