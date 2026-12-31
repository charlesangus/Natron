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

#include <algorithm>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/Shaders/NetworkLayout.h"

NATRON_NAMESPACE_USING

namespace {

NetworkLayout::Edge
edge(int source,
     int target,
     int port = 0)
{
    NetworkLayout::Edge e;
    e.source = source;
    e.target = target;
    e.port = port;

    return e;
}

NetworkLayout::Input
uniformInput(int count,
             double width = 200.,
             double height = 80.)
{
    NetworkLayout::Input input;
    input.widths.assign(count, width);
    input.heights.assign(count, height);

    return input;
}

void
expectLeftToRight(const NetworkLayout::Input& input,
                  const NetworkLayout::Result& result)
{
    for (const NetworkLayout::Edge& e : input.edges) {
        EXPECT_GT(result.layer[e.source], result.layer[e.target]) << e.source << " -> " << e.target;
        EXPECT_LE(result.x[e.source] + input.widths[e.source], result.x[e.target]) << e.source << " -> " << e.target;
    }
}

void
expectNoOverlaps(const NetworkLayout::Input& input,
                 const NetworkLayout::Result& result)
{
    const std::size_t count = input.widths.size();
    for (std::size_t i = 0; i < count; ++i) {
        for (std::size_t j = i + 1; j < count; ++j) {
            const bool apart = (result.x[i] + input.widths[i] <= result.x[j]) || (result.x[j] + input.widths[j] <= result.x[i]) || (result.y[i] + input.heights[i] <= result.y[j]) || (result.y[j] + input.heights[j] <= result.y[i]);
            EXPECT_TRUE(apart) << i << " overlaps " << j;
        }
    }
}

// A sink 0 reading a chain 1 <- 2 <- 3; node 4 feeds both 1 (depth 1) and 3 (depth 3).
NetworkLayout::Input
sharedInput()
{
    NetworkLayout::Input input = uniformInput(5);
    input.edges = { edge(1, 0), edge(2, 1), edge(3, 2), edge(4, 1, 1), edge(4, 3) };
    input.pinnedRight = { 0 };

    return input;
}

// Two sources, a Parameter-like node and a node nothing reads, around a small diamond.
NetworkLayout::Input
mixedInput()
{
    NetworkLayout::Input input;
    input.widths = { 220., 200., 260., 200., 180., 240., 200., 200. };
    input.heights = { 90., 120., 66., 150., 80., 100., 70., 110. };
    input.edges = { edge(1, 0), edge(2, 1, 0), edge(3, 1, 1), edge(4, 2), edge(4, 3), edge(5, 3, 1), edge(6, 7) };
    input.pinnedRight = { 0 };

    return input;
}

TEST(NetworkLayout, SharedNodeFlowsLeftOfEveryReader)
{
    const NetworkLayout::Input input = sharedInput();
    const NetworkLayout::Result result = NetworkLayout::layout(input);
    EXPECT_EQ(0, result.layer[0]);
    EXPECT_EQ(4, result.layer[4]);
    expectLeftToRight(input, result);
    expectNoOverlaps(input, result);
}

TEST(NetworkLayout, UncrossesCrossedPairs)
{
    NetworkLayout::Input input = uniformInput(4);
    input.edges = { edge(2, 1), edge(3, 0) };
    input.pinnedLeft = { 2, 3 };
    EXPECT_EQ(1, NetworkLayout::crossings({ { 0, 1 }, { 2, 3 } }, input.edges));

    const NetworkLayout::Result result = NetworkLayout::layout(input);
    EXPECT_EQ(0, result.crossings);
    EXPECT_LT(result.y[2], result.y[3]);
    EXPECT_LT(result.y[1], result.y[0]);
    expectLeftToRight(input, result);
}

TEST(NetworkLayout, CountsCrossingsByPort)
{
    const std::vector<NetworkLayout::Edge> edges = { edge(1, 0, 1), edge(2, 0, 0) };
    EXPECT_EQ(1, NetworkLayout::crossings({ { 0 }, { 1, 2 } }, edges));
    EXPECT_EQ(0, NetworkLayout::crossings({ { 0 }, { 2, 1 } }, edges));
    EXPECT_EQ(0, NetworkLayout::crossings({ { 0 }, { 1 }, { 2 } }, edges));
}

TEST(NetworkLayout, OrdersInputsByPort)
{
    NetworkLayout::Input input = uniformInput(3);
    input.edges = { edge(1, 0, 1), edge(2, 0, 0) };
    const NetworkLayout::Result result = NetworkLayout::layout(input);
    EXPECT_EQ(0, result.crossings);
    EXPECT_LT(result.y[2], result.y[1]);
}

TEST(NetworkLayout, KeepsAChainOnOneRow)
{
    NetworkLayout::Input input = uniformInput(4);
    input.edges = { edge(1, 0), edge(2, 1), edge(3, 2) };
    input.anchorX = 500.;
    input.anchorY = 40.;
    const NetworkLayout::Result result = NetworkLayout::layout(input);
    for (int i = 0; i < 4; ++i) {
        EXPECT_DOUBLE_EQ(40., result.y[i]) << i;
        EXPECT_EQ(i, result.layer[i]);
    }
    EXPECT_DOUBLE_EQ(300., result.x[0]);
    EXPECT_DOUBLE_EQ(300. - 200. - input.columnGap, result.x[1]);
    expectLeftToRight(input, result);
}

TEST(NetworkLayout, IsDeterministic)
{
    const NetworkLayout::Input input = mixedInput();
    const NetworkLayout::Result first = NetworkLayout::layout(input);
    const NetworkLayout::Result second = NetworkLayout::layout(input);
    EXPECT_TRUE(first.x == second.x);
    EXPECT_TRUE(first.y == second.y);
    EXPECT_TRUE(first.layer == second.layer);
    EXPECT_EQ(first.crossings, second.crossings);
}

TEST(NetworkLayout, NeverOverlaps)
{
    const NetworkLayout::Input input = mixedInput();
    const NetworkLayout::Result result = NetworkLayout::layout(input);
    expectNoOverlaps(input, result);
    expectLeftToRight(input, result);
}

TEST(NetworkLayout, PutsUnreachedNodesInABlockBelow)
{
    const NetworkLayout::Input input = mixedInput();
    const NetworkLayout::Result result = NetworkLayout::layout(input);
    double mainBottom = 0.;
    for (int i = 0; i < 6; ++i) {
        EXPECT_EQ(0, result.block[i]) << i;
        mainBottom = std::max(mainBottom, result.y[i] + input.heights[i]);
    }
    EXPECT_EQ(1, result.block[6]);
    EXPECT_EQ(1, result.block[7]);
    EXPECT_GE(result.y[6], mainBottom);
    EXPECT_GE(result.y[7], mainBottom);
    EXPECT_LT(result.x[6], result.x[7]);
}

TEST(NetworkLayout, PinsConnectorsInPortOrder)
{
    const int outputB = 0;
    const int outputA = 1;
    const int middle = 2;
    const int inputB = 3;
    const int inputA = 4;
    const int loose = 5;
    NetworkLayout::Input input = uniformInput(6);
    input.edges = { edge(middle, outputB), edge(middle, outputA), edge(inputB, middle), edge(inputA, middle, 1), edge(inputB, outputA, 1) };
    input.pinnedLeft = { inputA, inputB };
    input.pinnedRight = { outputA, outputB };
    const NetworkLayout::Result result = NetworkLayout::layout(input);
    EXPECT_EQ(0, result.layer[outputB]);
    EXPECT_EQ(0, result.layer[outputA]);
    EXPECT_LT(result.y[outputA], result.y[outputB]);
    EXPECT_EQ(result.layer[inputB], result.layer[inputA]);
    EXPECT_GT(result.layer[inputA], result.layer[middle]);
    EXPECT_LT(result.y[inputA], result.y[inputB]);
    EXPECT_EQ(1, result.block[loose]);
    expectLeftToRight(input, result);
    expectNoOverlaps(input, result);
}

TEST(NetworkLayout, PinnedLeftStaysLeftOfAnUnreachedChain)
{
    const int output = 0;
    const int reader = 1;
    const int groupInput = 2;
    const int chainHead = 3;
    const int chainMiddle = 4;
    const int chainEnd = 5;
    NetworkLayout::Input input = uniformInput(6);
    input.edges = { edge(reader, output), edge(groupInput, reader), edge(groupInput, chainHead), edge(chainHead, chainMiddle), edge(chainMiddle, chainEnd) };
    input.pinnedLeft = { groupInput };
    input.pinnedRight = { output };
    const NetworkLayout::Result result = NetworkLayout::layout(input);
    EXPECT_EQ(0, result.block[groupInput]);
    EXPECT_EQ(1, result.block[chainHead]);
    EXPECT_GT(result.layer[groupInput], result.layer[chainHead]);
    EXPECT_LE(result.x[groupInput] + input.widths[groupInput], result.x[chainHead]);
    expectLeftToRight(input, result);
    expectNoOverlaps(input, result);
}

TEST(NetworkLayout, LaysOutAFewHundredNodes)
{
    const int count = 400;
    NetworkLayout::Input input = uniformInput(count);
    unsigned int state = 12345u;
    const auto next = [&state]() {
        state = state * 1103515245u + 12345u;

        return (int)((state >> 16) & 0x7fff);
    };
    for (int i = 1; i < count; ++i) {
        input.edges.push_back(edge(i, next() % i));
        if ((i > 8) && ((next() % 3) == 0)) {
            input.edges.push_back(edge(i, next() % i, 1));
        }
    }
    input.pinnedRight = { 0 };
    const NetworkLayout::Result result = NetworkLayout::layout(input);
    ASSERT_EQ((std::size_t)count, result.x.size());
    EXPECT_GE(result.crossings, 0);
    expectLeftToRight(input, result);
    expectNoOverlaps(input, result);
}

TEST(NetworkLayout, FinishesOnACycle)
{
    NetworkLayout::Input input = uniformInput(3);
    input.edges = { edge(1, 0), edge(2, 1), edge(1, 2) };
    input.pinnedRight = { 0 };
    const NetworkLayout::Result result = NetworkLayout::layout(input);
    ASSERT_EQ(3u, result.x.size());
    EXPECT_GT(result.layer[1], result.layer[0]);
    EXPECT_NE(result.layer[1], result.layer[2]);
    expectNoOverlaps(input, result);
}

} // anonymous namespace
