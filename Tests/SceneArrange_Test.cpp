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

#include <gtest/gtest.h>

#include "Gui/SceneArrange.h"

#include <algorithm>
#include <cmath>

NATRON_NAMESPACE_USING

using namespace NATRON_NAMESPACE::SceneArrange;

namespace {
Item
makeBox(const std::string& key,
        double minX,
        double maxX,
        double minY = 0.,
        double maxY = 1.)
{
    Item item;
    item.key = key;
    item.boundsMin[0] = minX;
    item.boundsMax[0] = maxX;
    item.boundsMin[1] = minY;
    item.boundsMax[1] = maxY;
    item.boundsMin[2] = 0.;
    item.boundsMax[2] = 1.;
    item.world[12] = minX;

    return item;
}

// The item's bounds after its world delta, for a delta that translates.
void
moved(const Item& item,
      const Matrix& delta,
      double lo[3],
      double hi[3])
{
    for (int a = 0; a < 3; ++a) {
        lo[a] = item.boundsMin[a] + delta[12 + a];
        hi[a] = item.boundsMax[a] + delta[12 + a];
    }
}

std::vector<Item>
threeBoxes()
{
    std::vector<Item> items;
    items.push_back(makeBox("a", 5., 7.));
    items.push_back(makeBox("b", -2., 1.));
    items.push_back(makeBox("c", 10., 14.));

    return items;
}
} // namespace

TEST(SceneArrange, AlignMinXSharesBoundsMin)
{
    const std::vector<Item> items = threeBoxes();
    const std::vector<Matrix> deltas = align(items, 0, eAlignMin, eReferenceSelectionBounds);
    ASSERT_EQ(deltas.size(), items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        double lo[3], hi[3];
        moved(items[i], deltas[i], lo, hi);
        EXPECT_DOUBLE_EQ(lo[0], -2.);
        EXPECT_DOUBLE_EQ(deltas[i][13], 0.);
        EXPECT_DOUBLE_EQ(deltas[i][0], 1.);
    }
}

TEST(SceneArrange, AlignCentreAndMaxToSelectionBounds)
{
    const std::vector<Item> items = threeBoxes();
    std::vector<Matrix> deltas = align(items, 0, eAlignMax, eReferenceSelectionBounds);
    for (std::size_t i = 0; i < items.size(); ++i) {
        double lo[3], hi[3];
        moved(items[i], deltas[i], lo, hi);
        EXPECT_DOUBLE_EQ(hi[0], 14.);
    }
    deltas = align(items, 0, eAlignCentre, eReferenceSelectionBounds);
    for (std::size_t i = 0; i < items.size(); ++i) {
        double lo[3], hi[3];
        moved(items[i], deltas[i], lo, hi);
        EXPECT_DOUBLE_EQ(0.5 * (lo[0] + hi[0]), 6.);
    }
}

TEST(SceneArrange, AlignToLastSelectedKeepsLastStill)
{
    const std::vector<Item> items = threeBoxes();
    const std::vector<Matrix> deltas = align(items, 0, eAlignMin, eReferenceLastSelected);
    EXPECT_DOUBLE_EQ(deltas[2][12], 0.);
    for (std::size_t i = 0; i < items.size(); ++i) {
        double lo[3], hi[3];
        moved(items[i], deltas[i], lo, hi);
        EXPECT_DOUBLE_EQ(lo[0], 10.);
    }
}

TEST(SceneArrange, DistributeByGapsGivesEqualGaps)
{
    std::vector<Item> items;
    items.push_back(makeBox("a", 0., 1.));
    items.push_back(makeBox("b", 2., 5.));
    items.push_back(makeBox("c", 6., 7.));
    items.push_back(makeBox("d", 20., 22.));
    const std::vector<Matrix> deltas = distribute(items, 0, eDistributeGaps);
    EXPECT_DOUBLE_EQ(deltas[0][12], 0.);
    EXPECT_DOUBLE_EQ(deltas[3][12], 0.);

    double lo[4][3], hi[4][3];
    for (int i = 0; i < 4; ++i) {
        moved(items[i], deltas[i], lo[i], hi[i]);
    }
    const double gap = lo[1][0] - hi[0][0];
    EXPECT_NEAR(lo[2][0] - hi[1][0], gap, 1e-12);
    EXPECT_NEAR(lo[3][0] - hi[2][0], gap, 1e-12);
    EXPECT_GT(gap, 0.);
}

TEST(SceneArrange, DistributeByCentresGivesEqualSteps)
{
    std::vector<Item> items;
    items.push_back(makeBox("a", 0., 2.));
    items.push_back(makeBox("b", 3., 4.));
    items.push_back(makeBox("c", 5., 6.));
    items.push_back(makeBox("d", 18., 20.));
    const std::vector<Matrix> deltas = distribute(items, 0, eDistributeCentres);
    double centres[4];
    for (int i = 0; i < 4; ++i) {
        double lo[3], hi[3];
        moved(items[i], deltas[i], lo, hi);
        centres[i] = 0.5 * (lo[0] + hi[0]);
    }
    EXPECT_DOUBLE_EQ(centres[0], 1.);
    EXPECT_DOUBLE_EQ(centres[3], 19.);
    EXPECT_NEAR(centres[1] - centres[0], centres[2] - centres[1], 1e-12);
    EXPECT_NEAR(centres[3] - centres[2], centres[2] - centres[1], 1e-12);
}

TEST(SceneArrange, DistributeNeedsThreeItems)
{
    std::vector<Item> items = threeBoxes();
    items.pop_back();
    const std::vector<Matrix> deltas = distribute(items, 0, eDistributeGaps);
    for (std::size_t i = 0; i < deltas.size(); ++i) {
        EXPECT_DOUBLE_EQ(deltas[i][12], 0.);
    }
}

TEST(SceneArrange, RandomizeIsReproducibleAndWithinRanges)
{
    const std::vector<Item> items = threeBoxes();
    Command command;
    command.kind = eKindRandomize;
    command.seed = 1;
    command.translateRange[0] = 2.;
    command.translateRange[1] = 0.5;
    command.translateRange[2] = 0.;
    command.rotateRange[1] = 30.;
    command.upAxisOnly = true;
    command.scaleMin = 0.5;
    command.scaleMax = 2.;

    const std::vector<Matrix> first = arrange(items, command);
    const std::vector<Matrix> second = arrange(items, command);
    ASSERT_EQ(first.size(), items.size());
    bool anyMoved = false;
    for (std::size_t i = 0; i < items.size(); ++i) {
        for (int e = 0; e < 16; ++e) {
            EXPECT_EQ(first[i][e], second[i][e]);
        }

        const double cx = 0.5 * (items[i].boundsMin[0] + items[i].boundsMax[0]);
        const double cy = 0.5 * (items[i].boundsMin[1] + items[i].boundsMax[1]);
        const double cz = 0.5 * (items[i].boundsMin[2] + items[i].boundsMax[2]);
        // The centre maps to itself plus the translation.
        const Matrix& d = first[i];
        const double nx = cx * d[0] + cy * d[4] + cz * d[8] + d[12];
        const double ny = cx * d[1] + cy * d[5] + cz * d[9] + d[13];
        const double nz = cx * d[2] + cy * d[6] + cz * d[10] + d[14];
        EXPECT_LE(std::fabs(nx - cx), 2. + 1e-9);
        EXPECT_LE(std::fabs(ny - cy), 0.5 + 1e-9);
        EXPECT_NEAR(nz, cz, 1e-9);
        anyMoved = anyMoved || (std::fabs(nx - cx) > 1e-9);

        // Rotation about Y only: the Y axis row is a pure scale.
        const double scale = std::sqrt(d[4] * d[4] + d[5] * d[5] + d[6] * d[6]);
        EXPECT_GE(scale, 0.5 - 1e-9);
        EXPECT_LE(scale, 2. + 1e-9);
        EXPECT_NEAR(d[4], 0., 1e-12);
        EXPECT_NEAR(d[6], 0., 1e-12);

        const double angle = std::atan2(d[2], d[0]) * 180. / 3.14159265358979323846;
        EXPECT_LE(std::fabs(angle), 30. + 1e-9);
    }
    EXPECT_TRUE(anyMoved);

    command.seed = 2;
    const std::vector<Matrix> other = arrange(items, command);
    bool differs = false;
    for (std::size_t i = 0; i < items.size(); ++i) {
        differs = differs || (other[i][12] != first[i][12]);
    }
    EXPECT_TRUE(differs);
}

TEST(SceneArrange, RandomizeDependsOnKeyNotOrder)
{
    std::vector<Item> items = threeBoxes();
    Command command;
    command.kind = eKindRandomize;
    command.translateRange[0] = 5.;
    const std::vector<Matrix> forward = randomize(items, command);
    std::reverse(items.begin(), items.end());
    const std::vector<Matrix> backward = randomize(items, command);
    for (std::size_t i = 0; i < items.size(); ++i) {
        EXPECT_EQ(forward[i][12], backward[items.size() - 1 - i][12]);
    }
}
