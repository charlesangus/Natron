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

#include <cstdint>
#include <string>

#include <gtest/gtest.h>

#include <QString>

#include "Engine/RefinementReadout.h"

NATRON_NAMESPACE_USING

namespace {
const std::int64_t kMiB = 1024LL * 1024LL;
const std::int64_t kGiB = 1024LL * kMiB;

std::string
readout(int samples,
        int targetSamples,
        bool paused,
        const char* status,
        std::int64_t memoryBytes)
{
    return refinementReadout(samples, targetSamples, paused, QString::fromUtf8(status), memoryBytes).toStdString();
}
} // anon namespace

TEST(RefinementReadout, BeforeTheFirstFrameTheStatusStandsAlone)
{
    EXPECT_EQ("Connected", readout(-1, 64, false, "Connected", -1));
    EXPECT_EQ("Render Prep 42%", readout(-1, 64, false, "Render Prep 42%", -1));
}

TEST(RefinementReadout, AFrameShownCountsItsSamples)
{
    EXPECT_EQ("12 / 64 samples", readout(12, 64, false, "Shading", -1));
    EXPECT_EQ("12 samples", readout(12, 0, false, "", -1));
}

TEST(RefinementReadout, MemoryFollowsEitherForm)
{
    const std::int64_t memory = (std::int64_t)(4.4 * (double)kGiB);
    EXPECT_EQ("12 / 64 samples \u00b7 4.4 GB", readout(12, 64, false, "", memory));
    EXPECT_EQ("Loading scene \u00b7 4.4 GB", readout(-1, 64, false, "Loading scene", memory));
    EXPECT_EQ("Connected \u00b7 512 MB", readout(-1, 64, false, "Connected", 512 * kMiB));
}

TEST(RefinementReadout, PausedIsKept)
{
    EXPECT_EQ("12 / 64 samples (paused)", readout(12, 64, true, "", -1));
    EXPECT_EQ("12 / 64 samples (paused) \u00b7 1.0 GB", readout(12, 64, true, "", kGiB));
}

TEST(RefinementReadout, NothingToSayIsEmpty)
{
    EXPECT_EQ("", readout(-1, 64, false, "", -1));
    EXPECT_EQ("", readout(-1, 64, true, "", kGiB));
}

TEST(RefinementReadout, AnUncountedFrameWritesADashForItsCount)
{
    EXPECT_EQ("- / 64 samples", refinementReadout(-1, 64, false, QString(), -1, true).toStdString());
    EXPECT_EQ("- samples (paused) \u00b7 1.0 GB", refinementReadout(-1, 0, true, QString(), kGiB, true).toStdString());
    EXPECT_EQ("Connected", refinementReadout(-1, 64, false, QString::fromUtf8("Connected"), -1, true).toStdString());
    EXPECT_EQ("12 / 64 samples", refinementReadout(12, 64, false, QString(), -1, true).toStdString());
}
