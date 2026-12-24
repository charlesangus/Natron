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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <vector>

#include <gtest/gtest.h>

#include "Gui/NodeGraphConnect.h"

NATRON_NAMESPACE_USING

namespace {
// Read(1) -> Blur(2) -> Grade(3), and a side Constant(4).
const ConnectNodeId kRead = 1;
const ConnectNodeId kBlur = 2;
const ConnectNodeId kGrade = 3;
const ConnectNodeId kConstant = 4;

int
pick(const std::vector<ViewerKeyCandidate>& candidates)
{
    std::map<ConnectNodeId, std::vector<ConnectNodeId>> outputs;
    outputs[kRead].push_back(kBlur);
    outputs[kBlur].push_back(kGrade);

    return pickViewerKeyNode(candidates, [&outputs](ConnectNodeId id, std::vector<ConnectNodeId>* out) {
        std::map<ConnectNodeId, std::vector<ConnectNodeId>>::const_iterator it = outputs.find(id);
        if (it != outputs.end()) {
            out->insert(out->end(), it->second.begin(), it->second.end());
        }
    });
}
}

TEST(NodeGraphViewerKeyPick, ChainAndSideNodePicksChainEndLowerThanSide)
{
    std::vector<ViewerKeyCandidate> c;
    c.push_back(ViewerKeyCandidate(kRead, 0, 0));
    c.push_back(ViewerKeyCandidate(kBlur, 0, 100));
    c.push_back(ViewerKeyCandidate(kGrade, 0, 200));
    c.push_back(ViewerKeyCandidate(kConstant, 300, 50));

    EXPECT_EQ(2, pick(c));
}

TEST(NodeGraphViewerKeyPick, ChainEndWinsEvenWhenPlacedAboveItsSources)
{
    std::vector<ViewerKeyCandidate> c;
    c.push_back(ViewerKeyCandidate(kRead, 0, 500));
    c.push_back(ViewerKeyCandidate(kGrade, 0, 0));

    EXPECT_EQ(1, pick(c));
}

TEST(NodeGraphViewerKeyPick, UnconnectedNodesPickTheLowerOne)
{
    std::vector<ViewerKeyCandidate> c;
    c.push_back(ViewerKeyCandidate(kRead, 0, 10));
    c.push_back(ViewerKeyCandidate(kConstant, 300, 90));

    EXPECT_EQ(1, pick(c));
}

TEST(NodeGraphViewerKeyPick, EqualYPicksTheLeftOne)
{
    std::vector<ViewerKeyCandidate> c;
    c.push_back(ViewerKeyCandidate(kConstant, 300, 40));
    c.push_back(ViewerKeyCandidate(kRead, -20, 40));

    EXPECT_EQ(1, pick(c));
}

TEST(NodeGraphViewerKeyPick, EmptyCandidatesPickNothing)
{
    EXPECT_EQ(-1, pick(std::vector<ViewerKeyCandidate>()));
}
