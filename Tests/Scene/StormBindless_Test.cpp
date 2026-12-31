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

#include <string>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/StormBindless.h"

NATRON_NAMESPACE_USING

namespace {
using StormBindless::Decision;
using StormBindless::Driver;
using StormBindless::Outcome;
using StormBindless::Request;

Driver
driverOf(const char* vendor,
         const char* renderer,
         bool bindless = true,
         bool multiDrawIndirect = true)
{
    Driver driver;
    driver.vendor = vendor;
    driver.renderer = renderer;
    driver.bindlessTextures = bindless;
    driver.multiDrawIndirect = multiDrawIndirect;

    return driver;
}

const Driver kNvidia = driverOf("NVIDIA Corporation", "NVIDIA GeForce RTX 3090/PCIe/SSE2");
const Driver kRadeonsi = driverOf("AMD", "AMD Radeon RX 6800 XT (radeonsi, navi21, LLVM 17.0.6, DRM 3.57, 6.8.0)");
const Driver kOldRadeonsi = driverOf("X.Org", "AMD Radeon RX 580 Series (radeonsi, polaris10, LLVM 10.0.0, DRM 3.35)");
const Driver kAmdPro = driverOf("ATI Technologies Inc.", "AMD Radeon PRO W6800");
const Driver kLlvmpipe = driverOf("Mesa", "llvmpipe (LLVM 17.0.6, 256 bits)");
const Driver kIntel = driverOf("Intel", "Mesa Intel(R) UHD Graphics 630 (CFL GT2)");
const Driver kNouveau = driverOf("nouveau", "NV134");
const Driver kZink = driverOf("Mesa", "zink Vulkan 1.3(NVIDIA GeForce RTX 3090 (NVIDIA_PROPRIETARY))");

Decision
automatic(const Driver& driver)
{
    return StormBindless::decide(driver, Request::automatic, false);
}
} // anonymous namespace

TEST(StormBindless, ParsesTheRequest)
{
    EXPECT_EQ(Request::automatic, StormBindless::parseRequest(nullptr));
    EXPECT_EQ(Request::automatic, StormBindless::parseRequest(""));
    EXPECT_EQ(Request::automatic, StormBindless::parseRequest("auto"));
    EXPECT_EQ(Request::automatic, StormBindless::parseRequest("maybe"));
    EXPECT_EQ(Request::on, StormBindless::parseRequest("on"));
    EXPECT_EQ(Request::on, StormBindless::parseRequest("1"));
    EXPECT_EQ(Request::on, StormBindless::parseRequest("TRUE"));
    EXPECT_EQ(Request::off, StormBindless::parseRequest("off"));
    EXPECT_EQ(Request::off, StormBindless::parseRequest("0"));
    EXPECT_EQ(Request::off, StormBindless::parseRequest("No"));
}

TEST(StormBindless, EnablesOnNvidiasOwnDriver)
{
    const Decision decision = automatic(kNvidia);
    EXPECT_TRUE(decision.enable);
    EXPECT_EQ(Outcome::enabled, decision.outcome);
}

TEST(StormBindless, KeepsTodaysPathElsewhere)
{
    EXPECT_FALSE(automatic(kLlvmpipe).enable);
    EXPECT_EQ(Outcome::softwareRenderer, automatic(kLlvmpipe).outcome);
    for (const Driver& driver : { kRadeonsi, kOldRadeonsi, kAmdPro, kIntel, kNouveau, kZink }) {
        const Decision decision = automatic(driver);
        EXPECT_FALSE(decision.enable) << driver.renderer;
        EXPECT_EQ(Outcome::untestedDriver, decision.outcome) << driver.renderer;
    }
}

TEST(StormBindless, NeedsTheExtensionAndMultiDrawIndirect)
{
    const Driver noExtension = driverOf("NVIDIA Corporation", "NVIDIA GeForce GT 710/PCIe/SSE2", false);
    EXPECT_FALSE(automatic(noExtension).enable);
    EXPECT_EQ(Outcome::noExtension, automatic(noExtension).outcome);
    EXPECT_FALSE(StormBindless::decide(noExtension, Request::on, false).enable);
    EXPECT_EQ(Outcome::noExtension, StormBindless::decide(noExtension, Request::on, false).outcome);

    const Driver noMdi = driverOf("NVIDIA Corporation", "NVIDIA GeForce GT 220/PCIe/SSE2", true, false);
    EXPECT_FALSE(automatic(noMdi).enable);
    EXPECT_EQ(Outcome::noMultiDrawIndirect, automatic(noMdi).outcome);
}

TEST(StormBindless, OverridesWinOverTheDriverCheck)
{
    EXPECT_TRUE(StormBindless::decide(kIntel, Request::on, false).enable);
    EXPECT_EQ(Outcome::forcedOn, StormBindless::decide(kIntel, Request::on, false).outcome);
    EXPECT_TRUE(StormBindless::decide(kLlvmpipe, Request::on, false).enable);
    for (const Driver& driver : { kRadeonsi, kAmdPro }) {
        EXPECT_TRUE(StormBindless::decide(driver, Request::on, false).enable) << driver.renderer;
        EXPECT_EQ(Outcome::forcedOn, StormBindless::decide(driver, Request::on, false).outcome) << driver.renderer;
    }

    EXPECT_FALSE(StormBindless::decide(kNvidia, Request::off, false).enable);
    EXPECT_EQ(Outcome::turnedOff, StormBindless::decide(kNvidia, Request::off, false).outcome);
}

TEST(StormBindless, LeavesAnHgiVariableAlone)
{
    for (Request request : { Request::automatic, Request::on, Request::off }) {
        const Decision decision = StormBindless::decide(kNvidia, request, true);
        EXPECT_FALSE(decision.enable);
        EXPECT_EQ(Outcome::setInEnvironment, decision.outcome);
    }
}

TEST(StormBindless, DescribesEveryOutcome)
{
    for (Outcome outcome : { Outcome::enabled, Outcome::forcedOn, Outcome::setInEnvironment, Outcome::noExtension, Outcome::turnedOff, Outcome::noMultiDrawIndirect, Outcome::softwareRenderer, Outcome::untestedDriver }) {
        EXPECT_STRNE("unknown", StormBindless::describe(outcome));
    }
}

TEST(StormBindless, SetsGpuCullingOnlyWhenAsked)
{
    EXPECT_EQ(nullptr, StormBindless::gpuCullingValue(Request::automatic, false));
    EXPECT_STREQ("0", StormBindless::gpuCullingValue(Request::off, false));
    EXPECT_STREQ("1", StormBindless::gpuCullingValue(Request::on, false));
}

TEST(StormBindless, LeavesAHydraCullingVariableAlone)
{
    for (Request request : { Request::automatic, Request::on, Request::off }) {
        EXPECT_EQ(nullptr, StormBindless::gpuCullingValue(request, true));
    }
}
