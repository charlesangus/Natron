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

#include <cmath>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_USING

namespace {

const RectI kHd(0, 0, 1920, 1080);

LensAberrationParams
catEye(double amount,
       CatEyeOrientation orientation = CatEyeOrientation::Radial)
{
    LensAberrationParams params;

    params.catEye = amount;
    params.catEyeOrientation = orientation;

    return params;
}

bool
clips(const BokehClip& clip)
{
    return std::isfinite(clip.radius);
}

} // anonymous namespace

TEST(LensAberration, DefaultsChangeNothing)
{
    const LensAberration lens(LensAberrationParams(), kHd, 1., 1., 1.);

    EXPECT_FALSE(lens.hasCatEye());
    EXPECT_FALSE(lens.hasChromatic());
    EXPECT_EQ(lens.groupCount(), 1);
    EXPECT_EQ(lens.maxScale(), 1.);
    const RectI window(-100, -100, 3000, 2000);
    const LensCells cells = lens.cells(window);
    EXPECT_EQ(cells.columns * cells.rows, 1);
    EXPECT_FALSE(clips(lens.clip(lens.cellColumn(0), lens.cellRow(0))));
    const std::vector<LensBand> bands = lens.bands(window, 32);
    ASSERT_EQ(bands.size(), 1u);
    EXPECT_EQ(bands[0].y1, window.y1);
    EXPECT_EQ(bands[0].y2, window.y2);
    int calls = 0;
    lens.forEachSegment(window.x1, window.x2, [&](int xa, int xb, int i) {
        EXPECT_EQ(xa, window.x1);
        EXPECT_EQ(xb, window.x2);
        EXPECT_EQ(i, 0);
        ++calls;
    });
    EXPECT_EQ(calls, 1);
}

TEST(LensAberration, CentreCellIsUnclipped)
{
    const LensAberration lens(catEye(1.), kHd, 1., 1., 1.);

    ASSERT_TRUE(lens.hasCatEye());
    const int i = lens.cellColumn(960);
    const int j = lens.cellRow(540);
    EXPECT_EQ(i, 0);
    EXPECT_EQ(j, 0);
    EXPECT_FALSE(clips(lens.clip(i, j)));
    // The centre cell is centred on the format's centre.
    EXPECT_EQ(lens.columnStart(0), 960 - 16);
    EXPECT_EQ(lens.columnStart(1), 960 + 16);
}

TEST(LensAberration, CornerCellsClipRadially)
{
    const LensAberration lens(catEye(1.), kHd, 1., 1., 1.);
    const int corners[4][2] = { { 0, 0 }, { 1919, 0 }, { 0, 1079 }, { 1919, 1079 } };

    for (const auto& corner : corners) {
        const int i = lens.cellColumn(corner[0]);
        const int j = lens.cellRow(corner[1]);
        double px = 0.;
        double py = 0.;
        lens.cellPosition(i, j, &px, &py);
        EXPECT_GT(std::hypot(px, py), 0.9);
        const BokehClip clip = lens.clip(i, j);
        ASSERT_TRUE(clips(clip));
        EXPECT_EQ(clip.radius, 1.);
        // Towards the centre: the offset points from the corner back at the format's centre.
        const double dx = 960. - corner[0];
        const double dy = 540. - corner[1];
        EXPECT_GT(clip.offsetX * dx + clip.offsetY * dy, 0.);
        EXPECT_NEAR(clip.offsetX * dy - clip.offsetY * dx, 0., 0.05 * std::hypot(dx, dy));
        EXPECT_NEAR(std::hypot(clip.offsetX, clip.offsetY), std::hypot(px, py), 1e-12);
    }
}

TEST(LensAberration, SwirlClipsTangentially)
{
    const LensAberration radial(catEye(0.7), kHd, 1., 1., 1.);
    const LensAberration swirl(catEye(0.7, CatEyeOrientation::Tangential), kHd, 1., 1., 1.);

    for (int i : { -20, -3, 5, 29 }) {
        for (int j : { -16, 2, 11 }) {
            const BokehClip r = radial.clip(i, j);
            const BokehClip t = swirl.clip(i, j);
            ASSERT_TRUE(clips(t));
            // A quarter turn counter-clockwise of the radial offset.
            EXPECT_DOUBLE_EQ(t.offsetX, -r.offsetY);
            EXPECT_DOUBLE_EQ(t.offsetY, r.offsetX);
        }
    }
}

TEST(LensAberration, OffsetGrowsWithDistance)
{
    const LensAberration lens(catEye(1.2), kHd, 1., 1., 1.);
    double last = 0.;

    for (int i = 1; i < 40; ++i) {
        const BokehClip clip = lens.clip(i, 0);
        const double offset = std::hypot(clip.offsetX, clip.offsetY);
        EXPECT_GE(offset, last);
        EXPECT_LE(offset, 1.2 + 1e-12);
        last = offset;
    }
    // Beyond the corners the position is clamped.
    EXPECT_NEAR(last, 1.2, 1e-12);
}

TEST(LensAberration, GridIsIndependentOfTheWindow)
{
    const LensAberration lens(catEye(1.), kHd, 1., 1., 1.);
    const RectI windows[] = { RectI(0, 0, 1920, 1080), RectI(300, 200, 557, 457), RectI(-50, -70, 20, 30) };

    for (const RectI& window : windows) {
        const LensCells cells = lens.cells(window);
        for (int y = window.y1; y < window.y2; y += 37) {
            int count = 0;
            int x = window.x1;
            lens.forEachSegment(window.x1, window.x2, [&](int xa, int xb, int i) {
                EXPECT_EQ(xa, x);
                EXPECT_LT(xa, xb);
                EXPECT_GE(i, cells.i1);
                EXPECT_LT(i, cells.i1 + cells.columns);
                for (int xx = xa; xx < xb; ++xx) {
                    EXPECT_EQ(lens.cellColumn(xx), i);
                }
                x = xb;
                ++count;
            });
            EXPECT_EQ(x, window.x2);
            EXPECT_GE(count, 1);
        }
        // The bands tile the window's rows in whole cell rows.
        const std::vector<LensBand> bands = lens.bands(window, 48);
        ASSERT_FALSE(bands.empty());
        EXPECT_EQ(bands.front().y1, window.y1);
        EXPECT_EQ(bands.front().j1, cells.j1);
        EXPECT_EQ(bands.back().y2, window.y2);
        EXPECT_EQ(bands.back().j2, cells.j1 + cells.rows);
        for (std::size_t b = 0; b < bands.size(); ++b) {
            if (b > 0) {
                EXPECT_EQ(bands[b].y1, bands[b - 1].y2);
                EXPECT_EQ(bands[b].j1, bands[b - 1].j2);
            }
            if (b + 1 < bands.size()) {
                EXPECT_GE(bands[b].y2 - bands[b].y1, 48);
            }
            for (int y = bands[b].y1; y < bands[b].y2; ++y) {
                EXPECT_GE(lens.rowOf(y), bands[b].j1);
                EXPECT_LT(lens.rowOf(y), bands[b].j2);
            }
        }
    }
    // Every pixel's cell is that of its full-resolution pixel, whatever the window.
    for (int x = -40; x < 2000; ++x) {
        const int i = lens.cellColumn(x);
        EXPECT_LE(lens.columnStart(i), x);
        EXPECT_GT(lens.columnStart(i + 1), x);
    }
}

TEST(LensAberration, SpreadItemsCoversEachOnce)
{
    for (int nLines : { 1, 7, 100 }) {
        for (std::size_t nItems : { (std::size_t)0, (std::size_t)3, (std::size_t)100, (std::size_t)250 }) {
            std::size_t next = 0;
            for (int line = 0; line < nLines; ++line) {
                std::size_t first = 0;
                std::size_t end = 0;
                spreadItems(line, nLines, nItems, &first, &end);
                EXPECT_EQ(first, next);
                EXPECT_LE(end - first, (nItems + nLines - 1) / nLines);
                next = end;
            }
            EXPECT_EQ(next, nItems);
        }
    }
}

TEST(LensAberration, GridScalesWithTheRender)
{
    const LensAberration full(catEye(1.), kHd, 1., 1., 1.);
    const LensAberration half(catEye(1.), RectI(0, 0, 1920, 1080), 1., 0.5, 0.5);

    for (int i = -31; i <= 31; ++i) {
        EXPECT_EQ(half.columnStart(i), (int)std::ceil((full.columnStart(i) + 0.5) * 0.5 - 0.5)) << i;
        double fx = 0.;
        double fy = 0.;
        double hx = 0.;
        double hy = 0.;
        full.cellPosition(i, 3, &fx, &fy);
        half.cellPosition(i, 3, &hx, &hy);
        EXPECT_EQ(fx, hx);
        EXPECT_EQ(fy, hy);
    }
}

TEST(LensAberration, CellSizeSetsTheGrid)
{
    LensAberrationParams params = catEye(1.);
    const LensAberration standard(params, kHd, 1., 1., 1.);
    params.cellSize = kLensFineCellSize;
    const LensAberration fine(params, kHd, 1., 1., 1.);

    EXPECT_EQ(32., standard.cellSize());
    EXPECT_EQ(16., fine.cellSize());
    for (int i = -5; i <= 5; ++i) {
        EXPECT_EQ(32, standard.columnStart(i + 1) - standard.columnStart(i));
        EXPECT_EQ(16, fine.columnStart(i + 1) - fine.columnStart(i));
        EXPECT_EQ(i, fine.cellColumn(fine.columnStart(i)));
    }
    double sx = 0.;
    double sy = 0.;
    double fx = 0.;
    double fy = 0.;
    standard.cellPosition(2, 0, &sx, &sy);
    fine.cellPosition(4, 0, &fx, &fy);
    EXPECT_EQ(sx, fx);
    EXPECT_EQ(sy, fy);
    EXPECT_FALSE(LensAberrationParams() == params);
}

TEST(LensAberration, SmallTracedKernelsKeepTheBaseCell)
{
    for (double radius : { 0., 0.5, 1., 8., 16., 32., 45. }) {
        EXPECT_EQ(kLensCellSize, lensCellSizeFor(kLensCellSize, radius)) << radius;
    }
    for (double radius : { 0., 8., 16., 22. }) {
        EXPECT_EQ(kLensFineCellSize, lensCellSizeFor(kLensFineCellSize, radius)) << radius;
    }
    EXPECT_EQ(kLensCellSize, lensCellSizeFor(kLensCellSize, std::nan("")));
    EXPECT_EQ(kLensCellSize, lensCellSizeFor(kLensCellSize, -200.));
    EXPECT_EQ(kLensCellSize, lensCellSizeFor(0., 10.)) << "a side below a pixel falls back to the default";
}

TEST(LensAberration, TracedCellsGrowWithTheRadius)
{
    EXPECT_EQ(128., lensCellSizeFor(kLensCellSize, 128.));
    EXPECT_EQ(256., lensCellSizeFor(kLensCellSize, 256.));
    EXPECT_EQ(128., lensCellSizeFor(kLensFineCellSize, 128.));
    EXPECT_EQ(64., lensCellSizeFor(kLensFineCellSize, 64.));
    for (double base : { kLensFineCellSize, kLensCellSize }) {
        double last = base;
        for (double radius = 1.; radius <= 4096.; radius *= 1.05) {
            const double side = lensCellSizeFor(base, radius);
            EXPECT_GE(side, last) << base << " " << radius;
            last = side;
            // A whole power of two times the base, as near the radius as such a side gets.
            const double octaves = std::log2(side / base);
            EXPECT_EQ(octaves, std::round(octaves)) << base << " " << radius;
            if (side > base) {
                EXPECT_LE(side, radius * kLensCellRadiusFraction * std::sqrt(2.) * (1. + 1e-12)) << base << " " << radius;
                EXPECT_GE(side, radius * kLensCellRadiusFraction / std::sqrt(2.) * (1. - 1e-12)) << base << " " << radius;
            }
        }
    }
}

// A traced slice's kernels, one per held cell and group, number the same for a frame and a radius
// scaled together, so that a wide blur over a large frame builds no more kernels per slice than a
// mid-sized one over a small frame.
TEST(LensAberration, TracedKernelsPerSliceAreBounded)
{
    LensAberrationParams params;
    params.perCell = true;
    std::size_t first = 0;
    for (int m = 1; m <= 8; m *= 2) {
        const RectI format(0, 0, 3840 * m, 2160 * m);
        params.cellSize = kLensCellSize;
        const LensAberration base(params, format, 1., 1., 1.);
        params.cellSize = lensCellSizeFor(kLensCellSize, 128. * m);
        const LensAberration grown(params, format, 1., 1., 1.);
        const LensCells baseCells = base.cells(format);
        const LensCells grownCells = grown.cells(format);
        // With the ring of cells a traced lens's blend holds around the window.
        const std::size_t baseCount = (std::size_t)(baseCells.columns + 2) * (std::size_t)(baseCells.rows + 2);
        const std::size_t grownCount = (std::size_t)(grownCells.columns + 2) * (std::size_t)(grownCells.rows + 2);
        if (m == 1) {
            first = grownCount;
        }
        EXPECT_EQ(first, grownCount) << m;
        EXPECT_LE(grownCount, 700u) << m;
        EXPECT_LE(12 * grownCount, baseCount) << m;
    }
}

TEST(LensAberration, PositionIsCanonical)
{
    // Pixels of aspect 2: 960 pixels span the canonical width of 1920.
    const LensAberration square(catEye(1.), kHd, 1., 1., 1.);
    const LensAberration wide(catEye(1.), RectI(0, 0, 960, 1080), 2., 1., 1.);
    double sx = 0.;
    double sy = 0.;
    double wx = 0.;
    double wy = 0.;

    square.cellPosition(10, 4, &sx, &sy);
    wide.cellPosition(5, 4, &wx, &wy);
    EXPECT_NEAR(sx, wx, 1e-12);
    EXPECT_NEAR(sy, wy, 1e-12);
}

TEST(LensAberration, ChromaticScales)
{
    LensAberrationParams params;

    params.chromaticAberration = 0.25;
    const LensAberration lens(params, kHd, 1., 1., 1.);
    EXPECT_TRUE(lens.hasChromatic());
    EXPECT_FALSE(lens.hasCatEye());
    EXPECT_DOUBLE_EQ(lens.channelScale(0), 1.25);
    EXPECT_DOUBLE_EQ(lens.channelScale(1), 1.);
    EXPECT_DOUBLE_EQ(lens.channelScale(2), 0.75);
    // The alpha and any other channel take the green's.
    EXPECT_DOUBLE_EQ(lens.channelScale(3), 1.);
    EXPECT_EQ(lens.groupOf(3), lens.groupOf(1));
    EXPECT_EQ(lens.groupCount(), 3);
    EXPECT_DOUBLE_EQ(lens.maxScale(), 1.25);
    for (int c = 0; c < 4; ++c) {
        EXPECT_EQ(lens.groupScale(lens.groupOf(c)), lens.channelScale(c));
    }

    // Channels of one scale share a group; no scale is negative.
    params.chromaticAberration = 2.;
    params.chromaticOffset[0] = 0.;
    params.chromaticOffset[1] = 0.;
    params.chromaticOffset[2] = -1.;
    const LensAberration shared(params, kHd, 1., 1., 1.);
    EXPECT_EQ(shared.groupCount(), 2);
    EXPECT_EQ(shared.groupOf(0), shared.groupOf(1));
    EXPECT_EQ(shared.channelScale(2), 0.);
}

// Without a format there is no position to clip by: every kernel stays whole.
TEST(LensAberration, EmptyFormatLeavesKernelsWhole)
{
    const LensAberration lens(catEye(1.), RectI(), 1., 1., 1.);

    EXPECT_FALSE(lens.hasCatEye());
    for (int j = -3; j <= 3; ++j) {
        for (int i = -3; i <= 3; ++i) {
            EXPECT_FALSE(clips(lens.clip(i, j)));
        }
    }
    const LensCells cells = lens.cells(RectI(-100, -100, 100, 100));
    EXPECT_EQ(cells.columns * cells.rows, 1);
}

TEST(LensAberration, GroupsOfPlanes)
{
    LensAberrationParams params;

    params.chromaticAberration = 0.25;
    const LensAberration lens(params, kHd, 1., 1., 1.);
    const int alpha[1] = { 3 };
    EXPECT_EQ(lens.groupsOf(alpha, 1), 1u << lens.groupOf(1));
    const int rgba[4] = { 0, 1, 2, 3 };
    EXPECT_EQ(lens.groupsOf(rgba, 4), 7u);
    const int red[1] = { 0 };
    EXPECT_EQ(lens.groupsOf(red, 1), 1u << lens.groupOf(0));
    EXPECT_EQ(lens.groupsOf(rgba, 0), 0u);
}

namespace {

bool
sameRuns(const std::vector<BokehRun>& a,
         const std::vector<BokehRun>& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if ((a[i].dy != b[i].dy) || (a[i].dx0 != b[i].dx0) || (a[i].length != b[i].length) || (a[i].weight != b[i].weight)) {
            return false;
        }
    }

    return true;
}

BokehShapeParams
blades(int count)
{
    BokehShapeParams shape;

    shape.shape = BokehShape::Blades;
    shape.blades = count;

    return shape;
}

} // anonymous namespace

// Alternating shapes, as two nodes or two frames of an animated shape do, keep each other's runs.
TEST(BokehRunCache, KeepsEveryShape)
{
    BokehRunCache cache;
    const BokehShapeParams disc;
    const BokehShapeParams hexagon = blades(6);

    const BokehRunCache::Runs a = cache.runs(disc, 6., 6.);
    const BokehRunCache::Runs b = cache.runs(hexagon, 6., 6.);
    ASSERT_TRUE(bool(a) && bool(b));
    EXPECT_EQ(a.get(), cache.runs(disc, 6., 6.).get());
    EXPECT_EQ(b.get(), cache.runs(hexagon, 6., 6.).get());
    EXPECT_TRUE(sameRuns(*a, BokehKernel::gatherKernel(disc, 6., 6.).runs()));
    EXPECT_TRUE(sameRuns(*b, BokehKernel::gatherKernel(hexagon, 6., 6.).runs()));

    BokehShapeParams clipped = disc;
    clipped.clip.offsetX = 0.5;
    clipped.clip.radius = 1.;
    const BokehRunCache::Runs c = cache.runs(clipped, 6., 6.);
    EXPECT_NE(a.get(), c.get());
    EXPECT_TRUE(sameRuns(*c, BokehKernel::gatherKernel(clipped, 6., 6.).runs()));
}

// Past its budget the cache drops the least recently used entry, and only it.
TEST(BokehRunCache, EvictsTheLeastRecentlyUsed)
{
    const BokehShapeParams a;
    const BokehShapeParams b = blades(5);
    const BokehShapeParams c = blades(7);
    const std::size_t budget = BokehRunCache::entryBytes(BokehKernel::gatherKernel(a, 5., 5.).runs())
        + BokehRunCache::entryBytes(BokehKernel::gatherKernel(b, 5., 5.).runs())
        + BokehRunCache::entryBytes(BokehKernel::gatherKernel(c, 5., 5.).runs()) - 1;
    BokehRunCache cache(budget);

    const BokehRunCache::Runs first = cache.runs(a, 5., 5.);
    const BokehRunCache::Runs second = cache.runs(b, 5., 5.);
    EXPECT_EQ(first.get(), cache.runs(a, 5., 5.).get());
    const BokehRunCache::Runs third = cache.runs(c, 5., 5.);
    EXPECT_EQ(first.get(), cache.runs(a, 5., 5.).get());
    EXPECT_EQ(third.get(), cache.runs(c, 5., 5.).get());
    EXPECT_NE(second.get(), cache.runs(b, 5., 5.).get());
}

// An entry larger than the whole budget is built but never kept.
TEST(BokehRunCache, KeepsNothingPastTheBudget)
{
    BokehRunCache cache(1);
    const BokehShapeParams disc;

    const BokehRunCache::Runs a = cache.runs(disc, 4., 4.);
    ASSERT_TRUE(bool(a));
    EXPECT_NE(a.get(), cache.runs(disc, 4., 4.).get());
}

// Image kernels are kept by their values, size, radii and clip.
TEST(BokehRunCache, KeepsImageKernels)
{
    std::vector<float> ring(8 * 8, 0.f);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            const double d = std::hypot(x - 3.5, y - 3.5);
            ring[(std::size_t)y * 8 + x] = ((d > 2.) && (d < 4.)) ? 1.f : 0.f;
        }
    }
    std::vector<float> dot(8 * 8, 0.f);
    dot[3 * 8 + 3] = 1.f;
    const uint64_t ringHash = BokehRunCache::imageHash(ring.data(), 8, 8);
    const uint64_t dotHash = BokehRunCache::imageHash(dot.data(), 8, 8);
    EXPECT_NE(ringHash, dotHash);
    EXPECT_NE(ringHash, BokehRunCache::imageHash(ring.data(), 4, 16));

    BokehClip clip;
    clip.offsetX = 0.6;
    clip.radius = 1.;
    BokehRunCache cache;
    const BokehRunCache::Runs a = cache.imageRuns(ring.data(), 8, 8, ringHash, 7., 7., clip);
    ASSERT_TRUE(bool(a));
    EXPECT_TRUE(sameRuns(*a, BokehKernel::fromImage(ring.data(), 8, 8, 7., 7., nullptr, clip).runs()));
    EXPECT_EQ(a.get(), cache.imageRuns(ring.data(), 8, 8, ringHash, 7., 7., clip).get());
    EXPECT_NE(a.get(), cache.imageRuns(ring.data(), 8, 8, ringHash, 7., 7., BokehClip()).get());
    EXPECT_NE(a.get(), cache.imageRuns(ring.data(), 8, 8, ringHash, 6., 7., clip).get());
    const BokehRunCache::Runs d = cache.imageRuns(dot.data(), 8, 8, dotHash, 7., 7., clip);
    EXPECT_NE(a.get(), d.get());
    EXPECT_TRUE(sameRuns(*d, BokehKernel::fromImage(dot.data(), 8, 8, 7., 7., nullptr, clip).runs()));
    // A disc of the same radii is not the image's kernel.
    EXPECT_NE(a.get(), cache.runs(BokehShapeParams(), 7., 7.).get());
}
