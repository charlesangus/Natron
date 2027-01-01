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
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/MemoryGuard.h"

NATRON_NAMESPACE_USING

namespace {
typedef MemoryGuard::Rule::Clock Clock;

const std::uint64_t kMiB = 1024ULL * 1024ULL;
const std::uint64_t kGiB = 1024ULL * kMiB;
const char* const kFloorVariable = "NATRON_RENDER_MEMORY_FLOOR_MB";

std::string
meminfoWith(std::uint64_t availableBytes)
{
    return "MemTotal:       16330000 kB\nMemFree:          200000 kB\nMemAvailable:   " + std::to_string(availableBytes / 1024ULL) + " kB\nBuffers:           1000 kB\n";
}

std::string
vmstatWith(std::uint64_t swapIns)
{
    return "nr_free_pages 12345\npswpin " + std::to_string(swapIns) + "\npswpout 99\n";
}

MemoryGuard::Sample
sampleOf(std::uint64_t headroom,
         std::uint64_t capacity,
         std::uint64_t swapIns = 0)
{
    MemoryGuard::Sample sample;
    sample.known = true;
    sample.headroom = headroom;
    sample.capacity = capacity;
    sample.swapInsKnown = true;
    sample.swapIns = swapIns;

    return sample;
}

class MemoryGuardTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        const char* floor = std::getenv(kFloorVariable);
        _hadFloor = (floor != nullptr);
        if (floor) {
            _floor = floor;
        }
        ::unsetenv(kFloorVariable);
    }

    virtual void TearDown() OVERRIDE
    {
        MemoryGuard::setFloorForTests(0);
        if (_hadFloor) {
            ::setenv(kFloorVariable, _floor.c_str(), 1);
        } else {
            ::unsetenv(kFloorVariable);
        }
    }

    bool _hadFloor = false;
    std::string _floor;
};
} // anon namespace

TEST_F(MemoryGuardTest, CgroupBytesParseACountAndRefuseNoLimit)
{
    std::uint64_t bytes = 0;
    EXPECT_TRUE(MemoryGuard::parseCgroupBytes("4294967296\n", &bytes));
    EXPECT_EQ(4294967296ULL, bytes);
    bytes = 7;
    EXPECT_FALSE(MemoryGuard::parseCgroupBytes("max\n", &bytes));
    EXPECT_FALSE(MemoryGuard::parseCgroupBytes("", &bytes));
    EXPECT_FALSE(MemoryGuard::parseCgroupBytes("-5\n", &bytes));
    EXPECT_FALSE(MemoryGuard::parseCgroupBytes("12 34\n", &bytes));
    EXPECT_EQ(7u, bytes);
}

TEST_F(MemoryGuardTest, SwapInsAreReadFromVmstat)
{
    std::uint64_t pages = 0;
    EXPECT_TRUE(MemoryGuard::parseSwapIns(vmstatWith(4242), &pages));
    EXPECT_EQ(4242u, pages);
    EXPECT_FALSE(MemoryGuard::parseSwapIns("nr_free_pages 1\npswpout 3\n", &pages));
}

TEST_F(MemoryGuardTest, TheCgroupV2PathIsTheUnifiedLine)
{
    EXPECT_EQ("/user.slice/session-2.scope", MemoryGuard::cgroupPathOf("12:memory:/legacy\n0::/user.slice/session-2.scope\n"));
    EXPECT_EQ("/", MemoryGuard::cgroupPathOf("0::/\n"));
    EXPECT_EQ("", MemoryGuard::cgroupPathOf("4:cpu:/only-v1\n"));
}

TEST_F(MemoryGuardTest, HeadroomIsTheTighterOfMemAvailableAndTheCgroup)
{
    std::vector<MemoryGuard::CgroupText> cgroups(2);
    cgroups[0].max = "max\n";
    cgroups[0].current = std::to_string(30 * kGiB) + "\n";
    cgroups[1].max = std::to_string(4 * kGiB) + "\n";
    cgroups[1].current = std::to_string(3 * kGiB) + "\n";
    const MemoryGuard::Sample sample = MemoryGuard::sampleOf(meminfoWith(8 * kGiB), 64 * kGiB, cgroups, vmstatWith(10));
    ASSERT_TRUE(sample.known);
    EXPECT_EQ(1 * kGiB, sample.headroom);
    EXPECT_EQ(4 * kGiB, sample.capacity);
    EXPECT_TRUE(sample.swapInsKnown);
    EXPECT_EQ(10u, sample.swapIns);

    const MemoryGuard::Sample unlimited = MemoryGuard::sampleOf(meminfoWith(8 * kGiB), 64 * kGiB, std::vector<MemoryGuard::CgroupText>(1, cgroups[0]), "");
    EXPECT_EQ(8 * kGiB, unlimited.headroom);
    EXPECT_EQ(64 * kGiB, unlimited.capacity);
    EXPECT_FALSE(unlimited.swapInsKnown);

    EXPECT_FALSE(MemoryGuard::sampleOf("MemTotal: 1 kB\n", 64 * kGiB, cgroups, "").known);
}

TEST_F(MemoryGuardTest, TheFloorIsAGibibyteOrAShareOfCapacityUnlessSet)
{
    EXPECT_EQ(kGiB, MemoryGuard::floorOf(8 * kGiB));
    EXPECT_EQ(64 * kGiB / 20, MemoryGuard::floorOf(64 * kGiB));
    ::setenv(kFloorVariable, "300", 1);
    EXPECT_EQ(300 * kMiB, MemoryGuard::floorOf(64 * kGiB));
    ::setenv(kFloorVariable, "nonsense", 1);
    EXPECT_EQ(kGiB, MemoryGuard::floorOf(8 * kGiB));
}

TEST_F(MemoryGuardTest, HeadroomUnderTheFloorTripsOnlyOnceConfirmed)
{
    MemoryGuard::Rule rule;
    const Clock::time_point start = Clock::now();
    const std::uint64_t capacity = 16 * kGiB;
    EXPECT_FALSE(rule.read(sampleOf(4 * kGiB, capacity), start));
    EXPECT_FALSE(rule.read(sampleOf(512 * kMiB, capacity), start + std::chrono::milliseconds(100)));
    EXPECT_FALSE(rule.read(sampleOf(512 * kMiB, capacity), start + std::chrono::milliseconds(500)));
    EXPECT_TRUE(rule.read(sampleOf(400 * kMiB, capacity), start + std::chrono::milliseconds(600)));
    EXPECT_FALSE(rule.swapping());
    EXPECT_EQ(400 * kMiB, rule.lowSample().headroom);
    EXPECT_EQ(kGiB, rule.lowFloor());

    EXPECT_TRUE(rule.read(sampleOf(2 * kGiB, capacity), start + std::chrono::milliseconds(700)));
    EXPECT_TRUE(rule.read(sampleOf(2 * kGiB, capacity), start + std::chrono::milliseconds(1100)));
    EXPECT_FALSE(rule.read(sampleOf(2 * kGiB, capacity), start + std::chrono::milliseconds(1200)));
    EXPECT_FALSE(rule.low());
}

TEST_F(MemoryGuardTest, HeadroomHoveringAtTheFloorStaysLow)
{
    MemoryGuard::Rule rule;
    const Clock::time_point start = Clock::now();
    const std::uint64_t capacity = 16 * kGiB;
    EXPECT_FALSE(rule.read(sampleOf(512 * kMiB, capacity), start));
    ASSERT_TRUE(rule.read(sampleOf(512 * kMiB, capacity), start + std::chrono::milliseconds(500)));
    // Just over the 1 GiB floor, and then back under it, read after read.
    for (int ms = 600; ms <= 3000; ms += 100) {
        const std::uint64_t headroom = ((ms / 100) % 2 == 0) ? kGiB + 50 * kMiB : kGiB - 50 * kMiB;
        EXPECT_TRUE(rule.read(sampleOf(headroom, capacity), start + std::chrono::milliseconds(ms))) << "at " << ms << " ms";
    }
    // Clear of the margin, but back under the floor before the confirmation is over.
    EXPECT_TRUE(rule.read(sampleOf(2 * kGiB, capacity), start + std::chrono::milliseconds(3100)));
    EXPECT_TRUE(rule.read(sampleOf(kGiB - 50 * kMiB, capacity), start + std::chrono::milliseconds(3400)));
    EXPECT_TRUE(rule.read(sampleOf(2 * kGiB, capacity), start + std::chrono::milliseconds(3700)));
    EXPECT_FALSE(rule.read(sampleOf(2 * kGiB, capacity), start + std::chrono::milliseconds(4200)));
}

TEST_F(MemoryGuardTest, ATestFloorWinsOverTheVariable)
{
    ::setenv(kFloorVariable, "300", 1);
    MemoryGuard::setFloorForTests(5 * kGiB);
    EXPECT_EQ(5 * kGiB, MemoryGuard::floorOf(64 * kGiB));
    MemoryGuard::setFloorForTests(0);
    EXPECT_EQ(300 * kMiB, MemoryGuard::floorOf(64 * kGiB));
}

TEST_F(MemoryGuardTest, AReadAboveTheFloorStartsTheConfirmationOver)
{
    MemoryGuard::Rule rule;
    const Clock::time_point start = Clock::now();
    const std::uint64_t capacity = 16 * kGiB;
    EXPECT_FALSE(rule.read(sampleOf(512 * kMiB, capacity), start));
    EXPECT_FALSE(rule.read(sampleOf(2 * kGiB, capacity), start + std::chrono::milliseconds(300)));
    EXPECT_FALSE(rule.read(sampleOf(512 * kMiB, capacity), start + std::chrono::milliseconds(600)));
    EXPECT_FALSE(rule.read(sampleOf(512 * kMiB, capacity), start + std::chrono::milliseconds(1000)));
    EXPECT_TRUE(rule.read(sampleOf(512 * kMiB, capacity), start + std::chrono::milliseconds(1100)));
}

TEST_F(MemoryGuardTest, AnUnknownReadChangesNothing)
{
    MemoryGuard::Rule rule;
    const Clock::time_point start = Clock::now();
    const std::uint64_t capacity = 16 * kGiB;
    EXPECT_FALSE(rule.read(MemoryGuard::Sample(), start));
    EXPECT_FALSE(rule.read(sampleOf(512 * kMiB, capacity), start));
    EXPECT_TRUE(rule.read(sampleOf(512 * kMiB, capacity), start + std::chrono::milliseconds(500)));
    EXPECT_TRUE(rule.read(MemoryGuard::Sample(), start + std::chrono::milliseconds(600)));
}

TEST_F(MemoryGuardTest, SwappingInWhileTightTripsAboveTheFloor)
{
    MemoryGuard::Rule rule;
    const Clock::time_point start = Clock::now();
    const std::uint64_t capacity = 64 * kGiB;
    // Above the 3.2 GiB floor, under a tenth of the capacity.
    const std::uint64_t headroom = 5 * kGiB;
    std::uint64_t swapIns = 1000;
    bool low = false;
    for (int ms = 0; ms <= 1900; ms += 100) {
        swapIns += 10;
        low = rule.read(sampleOf(headroom, capacity, swapIns), start + std::chrono::milliseconds(ms));
        EXPECT_FALSE(low) << "at " << ms << " ms";
    }
    for (int ms = 2000; ms <= 2500 && !low; ms += 100) {
        swapIns += 10;
        low = rule.read(sampleOf(headroom, capacity, swapIns), start + std::chrono::milliseconds(ms));
    }
    EXPECT_TRUE(low);
    EXPECT_TRUE(rule.swapping());
}

TEST_F(MemoryGuardTest, SwapInsThatStopRisingOrComeWithRoomDoNotTrip)
{
    const Clock::time_point start = Clock::now();
    const std::uint64_t capacity = 64 * kGiB;
    {
        MemoryGuard::Rule rule;
        std::uint64_t swapIns = 1000;
        for (int ms = 0; ms <= 5000; ms += 100) {
            // A second of swapping in, then a second of none, over and over.
            if ((ms / 1000) % 2 == 0) {
                swapIns += 10;
            }
            EXPECT_FALSE(rule.read(sampleOf(5 * kGiB, capacity, swapIns), start + std::chrono::milliseconds(ms))) << "at " << ms << " ms";
        }
    }
    {
        MemoryGuard::Rule rule;
        std::uint64_t swapIns = 1000;
        for (int ms = 0; ms <= 5000; ms += 100) {
            swapIns += 10;
            EXPECT_FALSE(rule.read(sampleOf(20 * kGiB, capacity, swapIns), start + std::chrono::milliseconds(ms))) << "at " << ms << " ms";
        }
    }
}

TEST_F(MemoryGuardTest, TheErrorNamesTheRendererTheHeadroomAndTheFloor)
{
    MemoryGuard::Rule rule;
    const Clock::time_point start = Clock::now();
    ::setenv(kFloorVariable, "2048", 1);
    EXPECT_FALSE(rule.read(sampleOf(512 * kMiB, 16 * kGiB), start));
    ASSERT_TRUE(rule.read(sampleOf(512 * kMiB, 16 * kGiB), start + std::chrono::milliseconds(500)));
    const std::string error = MemoryGuard::abortError("MoonRay", rule);
    EXPECT_NE(std::string::npos, error.find("MoonRay")) << error;
    EXPECT_NE(std::string::npos, error.find("512 MiB")) << error;
    EXPECT_NE(std::string::npos, error.find("2.0 GiB")) << error;
    EXPECT_NE(std::string::npos, error.find(kFloorVariable)) << error;
    const std::string warning = MemoryGuard::warningText("MoonRay", rule);
    EXPECT_NE(std::string::npos, warning.find("512 MiB")) << warning;
}
