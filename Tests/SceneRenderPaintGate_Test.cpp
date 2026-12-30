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

#include "Gui/SceneRenderPaintGate.h"

NATRON_NAMESPACE_USING

TEST(SceneRenderPaintGate, AnyJobPostedHoldsPaints)
{
    SceneRenderPaintGate gate;

    EXPECT_FALSE(gate.holds(0));
    EXPECT_TRUE(gate.holds(1));
    EXPECT_TRUE(gate.holds(3));
}

TEST(SceneRenderPaintGate, JobWaitingForStageHoldsNothing)
{
    SceneRenderPaintGate gate;

    gate.beginWait();
    EXPECT_TRUE(gate.isWaiting());
    EXPECT_FALSE(gate.holds(1));
    // Jobs queued behind it still hold the paints.
    EXPECT_TRUE(gate.holds(2));
}

TEST(SceneRenderPaintGate, ClaimWithoutComposeEndsWaitAndHoldsAgain)
{
    SceneRenderPaintGate gate;

    gate.beginWait();
    EXPECT_TRUE(gate.claim(false));
    EXPECT_FALSE(gate.isWaiting());
    EXPECT_TRUE(gate.holds(1));
}

TEST(SceneRenderPaintGate, ComposeUnderWayRefusesClaim)
{
    SceneRenderPaintGate gate;

    gate.beginWait();
    gate.beginCompose();
    EXPECT_FALSE(gate.claim(false));
    EXPECT_TRUE(gate.isWaiting());
    EXPECT_FALSE(gate.holds(1));
    gate.endCompose();
    EXPECT_TRUE(gate.claim(false));
    EXPECT_TRUE(gate.holds(1));
}

TEST(SceneRenderPaintGate, ForcedClaimStartsDuringCompose)
{
    SceneRenderPaintGate gate;

    gate.beginWait();
    gate.beginCompose();
    EXPECT_TRUE(gate.claim(true));
    EXPECT_FALSE(gate.isWaiting());
    EXPECT_TRUE(gate.holds(1));
}

// Whichever of the compose's check and the job's claim comes second sees the other.
TEST(SceneRenderPaintGate, ComposeAfterClaimIsHeld)
{
    SceneRenderPaintGate gate;

    gate.beginWait();
    EXPECT_TRUE(gate.claim(false));
    gate.beginCompose();
    EXPECT_TRUE(gate.holds(1));
    gate.endCompose();
}

TEST(SceneRenderPaintGate, ClaimAfterComposeCheckIsRefused)
{
    SceneRenderPaintGate gate;

    gate.beginWait();
    gate.beginCompose();
    EXPECT_FALSE(gate.holds(1));
    EXPECT_FALSE(gate.claim(false));
    gate.endCompose();
}

TEST(SceneRenderPaintGate, NestedComposesEndTogether)
{
    SceneRenderPaintGate gate;

    gate.beginCompose();
    gate.beginCompose();
    gate.endCompose();
    EXPECT_TRUE(gate.isComposing());
    gate.endCompose();
    EXPECT_FALSE(gate.isComposing());
    gate.endCompose();
    EXPECT_FALSE(gate.isComposing());
}

TEST(SceneRenderPaintGate, JobEndingWhileWaitingLeavesLaterJobsHolding)
{
    SceneRenderPaintGate gate;

    gate.beginWait();
    gate.endJob();
    EXPECT_FALSE(gate.isWaiting());
    EXPECT_TRUE(gate.holds(1));
}

TEST(SceneRenderPaintGate, ClaimWithoutWaitAlwaysStarts)
{
    SceneRenderPaintGate gate;

    gate.beginCompose();
    EXPECT_TRUE(gate.claim(false));
    gate.endCompose();
}
