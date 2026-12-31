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

#include <chrono>
#include <cstdlib>
#include <string>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/MoonRayStall.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::chrono::steady_clock Clock;

const char* const kStartupVariable = "NATRON_DELEGATE_STARTUP_STALL_S";

class ScopedEnv {
public:
    ScopedEnv(const char* name,
              const char* value)
        : _name(name)
    {
        const char* before = std::getenv(name);
        _had = (before != nullptr);
        if (_had) {
            _before = before;
        }
        if (value) {
            ::setenv(name, value, 1);
        } else {
            ::unsetenv(name);
        }
    }

    ~ScopedEnv()
    {
        if (_had) {
            ::setenv(_name.c_str(), _before.c_str(), 1);
        } else {
            ::unsetenv(_name.c_str());
        }
    }

    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    std::string _name;
    std::string _before;
    bool _had = false;
};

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
