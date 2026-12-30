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

#include <set>
#include <string>

#include <gtest/gtest.h>

#include "Gui/GeoDragPreview.h"

NATRON_NAMESPACE_USING

namespace {

const int kNodeA = 1;
const int kNodeB = 2;

GeoDragPreviewInputs
eligible()
{
    GeoDragPreviewInputs in;
    in.stormFromIndex = true;
    in.viewedNode = &kNodeA;
    in.handleNode = &kNodeA;
    in.createsOnRelease = false;
    in.componentHandles = false;
    in.synced = true;
    in.nodeAnswers = true;

    return in;
}

} // namespace

TEST(GeoDragPreview, EveryInputAllowingItPreviews)
{
    EXPECT_EQ(geoDragPreviewEligibility(eligible()), eGeoDragPreviewYes);
    EXPECT_STREQ(geoDragPreviewReasonName(eGeoDragPreviewYes), "yes");
}

TEST(GeoDragPreview, AnotherDelegateOrALayerIsNotStorm)
{
    GeoDragPreviewInputs in = eligible();
    in.stormFromIndex = false;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewNotStorm);
}

TEST(GeoDragPreview, AnotherViewedNodeOrNoneIsNotViewed)
{
    GeoDragPreviewInputs in = eligible();
    in.viewedNode = &kNodeB;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewNotViewed);
    in.viewedNode = nullptr;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewNotViewed);
    in.handleNode = nullptr;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewNotViewed);
}

TEST(GeoDragPreview, CreatingOnReleaseRefuses)
{
    GeoDragPreviewInputs in = eligible();
    in.createsOnRelease = true;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewCreates);
}

TEST(GeoDragPreview, ComponentHandlesRefuse)
{
    GeoDragPreviewInputs in = eligible();
    in.componentHandles = true;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewComponents);
}

TEST(GeoDragPreview, AViewBehindItsLastRequestIsNotSynced)
{
    GeoDragPreviewInputs in = eligible();
    in.synced = false;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewNotSynced);
}

TEST(GeoDragPreview, ANodeWithNoAnswerRefuses)
{
    GeoDragPreviewInputs in = eligible();
    in.nodeAnswers = false;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewNodeRefuses);
}

TEST(GeoDragPreview, TheFirstReasonWinsAndEachHasItsOwnName)
{
    GeoDragPreviewInputs in;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewNotStorm);
    in.stormFromIndex = true;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewNotViewed);
    in.viewedNode = in.handleNode = &kNodeA;
    in.createsOnRelease = in.componentHandles = true;
    EXPECT_EQ(geoDragPreviewEligibility(in), eGeoDragPreviewCreates);

    std::set<std::string> names;
    for (int r = eGeoDragPreviewYes; r <= eGeoDragPreviewNodeRefuses; ++r) {
        names.insert(geoDragPreviewReasonName(GeoDragPreviewEnum(r)));
    }
    EXPECT_EQ(names.size(), std::size_t(eGeoDragPreviewNodeRefuses) + 1);
    EXPECT_STREQ(geoDragPreviewReasonName(eGeoDragPreviewNotViewed), "not-viewed");
    EXPECT_STREQ(geoDragPreviewReasonName(eGeoDragPreviewNodeRefuses), "node-refuses");
}
