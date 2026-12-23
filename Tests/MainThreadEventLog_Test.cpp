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

#include "Gui/MainThreadEventLog.h"

NATRON_NAMESPACE_USING

namespace {
const qint64 kMs = 1000000;
}

TEST(MainThreadEventLog, BusyCountsOnlyThePartInsideTheInterval)
{
    MainThreadEventLog log;

    log.add(0, 10 * kMs, QString::fromUtf8("before"));
    log.add(20 * kMs, 50 * kMs, QString::fromUtf8("inside"));
    log.add(90 * kMs, 120 * kMs, QString::fromUtf8("across the end"));
    log.add(200 * kMs, 210 * kMs, QString::fromUtf8("after"));

    const MainThreadEventLog::Overlap o = log.within(5 * kMs, 100 * kMs, 5 * kMs, 3);
    EXPECT_DOUBLE_EQ(5. + 30. + 10., o.busyMs);
    ASSERT_EQ(3u, o.longest.size());
    EXPECT_EQ(QString::fromUtf8("inside"), o.longest[0].what);
    EXPECT_DOUBLE_EQ(15., o.longest[0].atMs);
    EXPECT_DOUBLE_EQ(30., o.longest[0].ms);
    // Ranked by the part inside, but reported whole and from where it began.
    EXPECT_EQ(QString::fromUtf8("across the end"), o.longest[1].what);
    EXPECT_DOUBLE_EQ(30., o.longest[1].ms);
    EXPECT_EQ(QString::fromUtf8("before"), o.longest[2].what);
    EXPECT_DOUBLE_EQ(-5., o.longest[2].atMs);
}

TEST(MainThreadEventLog, KeepsOnlyTheLongestAsked)
{
    MainThreadEventLog log;

    log.add(0, 2 * kMs, QString::fromUtf8("a"));
    log.add(3 * kMs, 9 * kMs, QString::fromUtf8("b"));
    log.add(10 * kMs, 14 * kMs, QString::fromUtf8("c"));

    const MainThreadEventLog::Overlap o = log.within(0, 20 * kMs, 0, 2);
    EXPECT_DOUBLE_EQ(12., o.busyMs);
    ASSERT_EQ(2u, o.longest.size());
    EXPECT_EQ(QString::fromUtf8("b"), o.longest[0].what);
    EXPECT_EQ(QString::fromUtf8("c"), o.longest[1].what);
}

TEST(MainThreadEventLog, EmptyOrReversedIntervalHoldsNothing)
{
    MainThreadEventLog log;

    log.add(0, 10 * kMs, QString::fromUtf8("a"));
    EXPECT_DOUBLE_EQ(0., log.within(5 * kMs, 5 * kMs, 0, 2).busyMs);
    EXPECT_TRUE(log.within(8 * kMs, 2 * kMs, 0, 2).longest.empty());
    EXPECT_TRUE(log.within(20 * kMs, 30 * kMs, 0, 2).longest.empty());
}

TEST(MainThreadEventLog, OldestEntriesGiveWayAtCapacity)
{
    MainThreadEventLog log(2);

    log.add(0, 1 * kMs, QString::fromUtf8("first"));
    log.add(2 * kMs, 3 * kMs, QString::fromUtf8("second"));
    log.add(4 * kMs, 5 * kMs, QString::fromUtf8("third"));
    EXPECT_EQ(2u, log.size());

    const MainThreadEventLog::Overlap o = log.within(0, 10 * kMs, 0, 3);
    EXPECT_DOUBLE_EQ(2., o.busyMs);
    ASSERT_EQ(2u, o.longest.size());
    for (const MainThreadEventLog::Span& span : o.longest) {
        EXPECT_NE(QString::fromUtf8("first"), span.what);
    }

    log.clear();
    EXPECT_EQ(0u, log.size());
    EXPECT_DOUBLE_EQ(0., log.within(0, 10 * kMs, 0, 3).busyMs);
}

TEST(MainThreadEventLog, EndBeforeStartIsAnInstant)
{
    MainThreadEventLog log;

    log.add(5 * kMs, 2 * kMs, QString::fromUtf8("clock"));
    EXPECT_DOUBLE_EQ(0., log.within(0, 10 * kMs, 0, 1).busyMs);
}
