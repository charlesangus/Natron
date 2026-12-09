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

#include <cstdint>

#include "Gui/SceneDragWritePacer.h"

NATRON_NAMESPACE_USING

namespace {
constexpr std::int64_t kInterval = 16;
constexpr std::int64_t kTimeout = 250;
} // namespace

TEST(SceneDragWritePacer, FirstWriteGoesAtOnce)
{
    SceneDragWritePacer p(kInterval, kTimeout);
    EXPECT_TRUE(p.mayWrite(0, 0));
    EXPECT_FALSE(p.awaitsSync(0));
}

TEST(SceneDragWritePacer, WaitsForTheSyncOfTheLastWrite)
{
    SceneDragWritePacer p(kInterval, kTimeout);
    p.noteWrite(5, 1000);
    EXPECT_TRUE(p.awaitsSync(5));
    EXPECT_FALSE(p.mayWrite(5, 1000 + kInterval));
    EXPECT_FALSE(p.mayWrite(5, 1000 + kTimeout - 1));
    EXPECT_EQ(1000 + kTimeout, p.nextWriteMs(5));
    EXPECT_TRUE(p.mayWrite(6, 1000 + kInterval));
    EXPECT_FALSE(p.awaitsSync(6));
}

TEST(SceneDragWritePacer, FastSyncStillKeepsTheMinimumInterval)
{
    SceneDragWritePacer p(kInterval, kTimeout);
    p.noteWrite(5, 1000);
    EXPECT_FALSE(p.mayWrite(6, 1000 + kInterval - 1));
    EXPECT_EQ(1000 + kInterval, p.nextWriteMs(6));
    EXPECT_TRUE(p.mayWrite(6, 1000 + kInterval));
}

TEST(SceneDragWritePacer, StuckSyncFallsBackToTheTimeout)
{
    SceneDragWritePacer p(kInterval, kTimeout);
    p.noteWrite(5, 1000);
    EXPECT_TRUE(p.mayWrite(5, 1000 + kTimeout));
    p.noteWrite(5, 1000 + kTimeout);
    EXPECT_FALSE(p.mayWrite(5, 1000 + kTimeout + kInterval));
    EXPECT_TRUE(p.mayWrite(5, 1000 + 2 * kTimeout));
}

TEST(SceneDragWritePacer, ResetLetsTheNextDragWriteAtOnce)
{
    SceneDragWritePacer p(kInterval, kTimeout);
    p.noteWrite(5, 1000);
    p.reset();
    EXPECT_TRUE(p.mayWrite(5, 1000));
    EXPECT_FALSE(p.awaitsSync(5));
}

TEST(SceneDragWritePacer, TimeoutNeverBelowTheInterval)
{
    SceneDragWritePacer p(100, 10);
    p.noteWrite(1, 0);
    EXPECT_EQ(100, p.nextWriteMs(1));
    EXPECT_FALSE(p.mayWrite(1, 99));
    EXPECT_TRUE(p.mayWrite(1, 100));
}
