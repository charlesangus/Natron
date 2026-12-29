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
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileResize.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_USING

namespace {

std::vector<SparseTileCoord>
tileBlock(int lo,
          int hi)
{
    std::vector<SparseTileCoord> coords;
    for (int x = lo; x <= hi; ++x) {
        for (int y = lo; y <= hi; ++y) {
            for (int z = lo; z <= hi; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }

    return coords;
}

void
fillVelocity(SparseTileField& field,
             float vx,
             float vy,
             float vz)
{
    const std::size_t n = field.velocityTileCount() * kSparseTileVoxels;
    std::fill(field.velocityData(0), field.velocityData(0) + n, vx);
    std::fill(field.velocityData(1), field.velocityData(1) + n, vy);
    std::fill(field.velocityData(2), field.velocityData(2) + n, vz);
}

struct TileSpan {
    int lo[3] = { 1 << 30, 1 << 30, 1 << 30 };
    int hi[3] = { -(1 << 30), -(1 << 30), -(1 << 30) };
};

TileSpan
spanOf(const SparseTileField& field)
{
    TileSpan s;
    for (const SparseTileCoord& c : field.topology().coords()) {
        const int v[3] = { c.x, c.y, c.z };
        for (int a = 0; a < 3; ++a) {
            s.lo[a] = std::min(s.lo[a], v[a]);
            s.hi[a] = std::max(s.hi[a], v[a]);
        }
    }

    return s;
}

// Voxel (4, 4, 4) of tile (0, 0, 0) is the only voxel above threshold.
void
seedSingleVoxel(SparseTileField& field,
                int density)
{
    field.setActiveTiles(tileBlock(-4, 4));
    EXPECT_TRUE(field.setScalarValue(density, 4, 4, 4, 1.f));
}

} // namespace

TEST(SparseTileResize, EmptyReferenceFieldsGiveAnEmptyValidSet)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    field.setActiveTiles(tileBlock(0, 1));
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.padding = 8.;

    const SparseTileResizeResult r = sparseTileResize(field, s);
    EXPECT_EQ(field.tileCount(), 0u);
    EXPECT_EQ(field.velocityTileCount(), 0u);
    EXPECT_EQ(r.tilesRemoved, 8u);
    EXPECT_EQ(r.tilesAdded, 0u);
    EXPECT_EQ(field.scalarValue(density, 3, 3, 3), 0.f);

    const SparseTileResizeResult again = sparseTileResize(field, s);
    EXPECT_EQ(field.tileCount(), 0u);
    EXPECT_EQ(again.tilesAdded, 0u);
    EXPECT_EQ(again.tilesRemoved, 0u);
}

TEST(SparseTileResize, FixedPaddingActivatesTheTilesItReaches)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    seedSingleVoxel(field, density);
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };

    s.padding = 0.;
    EXPECT_EQ(sparseTileResizeActiveSet(field, s).size(), 1u);
    s.padding = 3.;
    EXPECT_EQ(sparseTileResizeActiveSet(field, s).size(), 1u);
    s.padding = 4.;
    EXPECT_EQ(sparseTileResizeActiveSet(field, s).size(), 8u);
    s.padding = 11.;
    EXPECT_EQ(sparseTileResizeActiveSet(field, s).size(), 27u);
}

TEST(SparseTileResize, ReferenceThresholdSelectsVoxels)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    seedSingleVoxel(field, density);
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.referenceThreshold = 1.f;
    EXPECT_TRUE(sparseTileResizeActiveSet(field, s).empty());
    s.referenceThreshold = 0.5f;
    EXPECT_EQ(sparseTileResizeActiveSet(field, s).size(), 1u);
}

TEST(SparseTileResize, FullTilesPadFromTheWholeTile)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    field.setActiveTiles(tileBlock(-4, 4));
    EXPECT_TRUE(field.setScalarValue(density, 7, 0, 0, 1.f));
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.padding = 1.;

    EXPECT_EQ(sparseTileResizeActiveSet(field, s).size(), 8u);
    s.resizeInFullTiles = true;
    EXPECT_EQ(sparseTileResizeActiveSet(field, s).size(), 27u);
}

TEST(SparseTileResize, ExtraFieldsKeepTheirTilesAndAreClipped)
{
    SparseTileField field(1., { 0., 0., 0. });
    field.addScalarField("density", 0.f);
    const int extra = field.addScalarField("extra", 0.f);
    field.setActiveTiles(tileBlock(-4, 4));
    EXPECT_TRUE(field.setScalarValue(extra, 30, 2, 2, 1.f));
    EXPECT_TRUE(field.setScalarValue(extra, -30, 2, 2, 1.f));
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.extraFields = { "extra" };

    EXPECT_EQ(sparseTileResizeActiveSet(field, s).size(), 2u);

    s.limitMaximumSize = true;
    s.size = { 16., 16., 16. };
    s.center = { 36., 4., 4. };
    const std::vector<SparseTileCoord> set = sparseTileResizeActiveSet(field, s);
    ASSERT_EQ(set.size(), 1u);
    EXPECT_EQ(set[0], (SparseTileCoord { 3, 0, 0 }));
}

TEST(SparseTileResize, DenseActivatesEveryTileInTheBox)
{
    SparseTileField field(1., { 0., 0., 0. });
    field.addScalarField("density", 0.f);
    SparseTileResizeSettings s;
    s.dense = true;
    s.limitMaximumSize = true;
    s.size = { 32., 16., 8. };
    s.center = { 16., 8., 4. };
    sparseTileResize(field, s);
    EXPECT_EQ(field.tileCount(), 5u * 3u * 2u);
    const TileSpan span = spanOf(field);
    EXPECT_EQ(span.lo[0], 0);
    EXPECT_EQ(span.hi[0], 4);
    EXPECT_EQ(span.hi[1], 2);
    EXPECT_EQ(span.hi[2], 1);

    s.limitMaximumSize = false;
    EXPECT_THROW(sparseTileResizeActiveSet(field, s), std::invalid_argument);
}

TEST(SparseTileResize, InvalidSettingsAreRejected)
{
    SparseTileField field(1., { 0., 0., 0. });
    field.addScalarField("density", 0.f);
    SparseTileResizeSettings s;
    s.referenceFields = { "missing" };
    EXPECT_THROW(sparseTileResizeActiveSet(field, s), std::invalid_argument);
    s.referenceFields = { "density" };
    s.padding = -1.;
    EXPECT_THROW(sparseTileResizeActiveSet(field, s), std::invalid_argument);
    s.padding = 0.;
    s.expandByVelocity = true;
    s.minPadding = 4.;
    s.maxPadding = 2.;
    EXPECT_NO_THROW(sparseTileResizeActiveSet(field, s));
    s.maxPadding = std::nan("");
    EXPECT_THROW(sparseTileResizeActiveSet(field, s), std::invalid_argument);
}

TEST(SparseTileResize, MovingBlobIsFollowedAndStaysInsideTheBox)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.padding = 4.;
    s.limitMaximumSize = true;
    s.size = { 64., 64., 64. };
    s.center = { 32., 0., 0. };
    const int boxLo = 0;
    const int boxHi = 64 >> kSparseTileLog2;

    for (int frame = 0; frame < 12; ++frame) {
        const int cx = 4 + frame * 8;
        std::vector<SparseTileCoord> blobTiles;
        for (int x = (cx - 3) >> 3; x <= (cx + 3) >> 3; ++x) {
            blobTiles.push_back({ x, 0, 0 });
            blobTiles.push_back({ x, -1, 0 });
            blobTiles.push_back({ x, 0, -1 });
            blobTiles.push_back({ x, -1, -1 });
        }
        field.addTiles(blobTiles);
        std::fill(field.scalarData(density), field.scalarData(density) + field.tileCount() * kSparseTileVoxels, 0.f);
        for (int i = -3; i <= 3; ++i) {
            for (int j = -3; j <= 3; ++j) {
                for (int k = -3; k <= 3; ++k) {
                    if (i * i + j * j + k * k <= 9) {
                        field.setScalarValue(density, cx + i, j, k, 1.f);
                    }
                }
            }
        }

        sparseTileResize(field, s);
        const TileSpan span = spanOf(field);
        const bool paddedBlobTouchesBox = (cx - 3 - 4) <= (boxHi << kSparseTileLog2) + kSparseTileDim - 1;
        if (!paddedBlobTouchesBox) {
            EXPECT_EQ(field.tileCount(), 0u) << "frame " << frame;
            continue;
        }
        ASSERT_GT(field.tileCount(), 0u) << "frame " << frame;
        EXPECT_GE(span.lo[0], boxLo);
        EXPECT_LE(span.hi[0], boxHi);
        if (cx <= 64) {
            EXPECT_TRUE(field.isTileActive({ cx >> 3, 0, 0 })) << "frame " << frame;
            EXPECT_TRUE(field.isTileActive({ (cx + 3) >> 3, 0, 0 })) << "frame " << frame;
            EXPECT_EQ(field.scalarValue(density, cx, 0, 0), 1.f) << "frame " << frame;
        }
        if (frame >= 6) {
            EXPECT_FALSE(field.isTileActive({ 0, 0, 0 })) << "frame " << frame;
        }
    }
}

TEST(SparseTileResize, ExpandByVelocityGrowsPaddingAheadOfMotionOnly)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    seedSingleVoxel(field, density);
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.expandByVelocity = true;
    s.minPadding = 1.;
    s.maxPadding = 40.;
    s.expansionRate = 3.;
    s.tangentialRate = 0.;

    fillVelocity(field, 10.f, 0.f, 0.f);
    sparseTileResize(field, s);
    TileSpan span = spanOf(field);
    EXPECT_EQ(span.lo[0], 0);
    EXPECT_EQ(span.hi[0], 4);
    EXPECT_EQ(span.lo[1], 0);
    EXPECT_EQ(span.hi[1], 0);
    EXPECT_EQ(span.lo[2], 0);
    EXPECT_EQ(span.hi[2], 0);
    EXPECT_EQ(field.tileCount(), 5u);

    SparseTileField back(1., { 0., 0., 0. });
    const int bd = back.addScalarField("density", 0.f);
    seedSingleVoxel(back, bd);
    fillVelocity(back, -10.f, 0.f, 0.f);
    sparseTileResize(back, s);
    span = spanOf(back);
    EXPECT_EQ(span.lo[0], -4);
    EXPECT_EQ(span.hi[0], 0);
    EXPECT_EQ(back.tileCount(), 5u);

    SparseTileField lateral(1., { 0., 0., 0. });
    const int ld = lateral.addScalarField("density", 0.f);
    seedSingleVoxel(lateral, ld);
    fillVelocity(lateral, 10.f, 0.f, 0.f);
    s.tangentialRate = 1.;
    sparseTileResize(lateral, s);
    span = spanOf(lateral);
    EXPECT_EQ(span.lo[0], 0);
    EXPECT_EQ(span.hi[0], 4);
    EXPECT_EQ(span.lo[1], -1);
    EXPECT_EQ(span.hi[1], 1);
}

TEST(SparseTileResize, MaxPaddingClampsTheExpansion)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    seedSingleVoxel(field, density);
    fillVelocity(field, 10.f, 0.f, 0.f);
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.expandByVelocity = true;
    s.minPadding = 1.;
    s.maxPadding = 16.;
    s.expansionRate = 3.;
    sparseTileResize(field, s);
    EXPECT_EQ(spanOf(field).hi[0], 2);
}

TEST(SparseTileResize, ExtrapolatedVelocityMatchesTheNeighbourInsideAWideBand)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    field.setVelocityBackground({ 5.f, 5.f, 5.f });
    field.setActiveTiles({ { 0, 0, 0 } });
    fillVelocity(field, 2.f, -1.f, 0.5f);
    EXPECT_TRUE(field.setScalarValue(density, 4, 4, 4, 1.f));

    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.padding = 8.;
    s.extrapolateVelocityIntoNewTiles = true;
    s.blendwidth = 1000.;

    const SparseTileResizeResult r = sparseTileResize(field, s);
    EXPECT_EQ(r.tilesAdded, 26u);
    EXPECT_GT(r.velocityVoxelsExtrapolated, 0u);
    EXPECT_NEAR(field.velocityValue(0, 9, 4, 4), 2.f, 2e-2f);
    EXPECT_NEAR(field.velocityValue(1, -3, 4, 4), -1.f, 2e-2f);
    EXPECT_NEAR(field.velocityValue(2, 12, -5, 15), 0.5f, 2e-2f);
    EXPECT_NEAR(field.velocityValue(0, 3, 3, 3), 2.f, 0.f);
}

namespace {

SparseTileField
blendField(double padding,
           double falloff,
           double blend,
           bool extrapolate = true)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    field.setVelocityBackground({ 5.f, 5.f, 5.f });
    field.setActiveTiles({ { 0, 0, 0 } });
    fillVelocity(field, 2.f, 2.f, 2.f);
    field.setScalarValue(density, 4, 4, 4, 1.f);
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.padding = padding;
    s.extrapolateVelocityIntoNewTiles = extrapolate;
    s.falloff = falloff;
    s.blendwidth = blend;
    sparseTileResize(field, s);

    return field;
}

} // namespace

TEST(SparseTileResize, VelocityBlendsLinearlyOverBlendwidthTimesPadding)
{
    EXPECT_NEAR(blendField(8., 0., 2., false).velocityValue(0, 8, 4, 4), 5.f, 0.f);
    EXPECT_NEAR(blendField(8., 0., 0.).velocityValue(0, 8, 4, 4), 5.f, 0.f);
    EXPECT_NEAR(blendField(8., 0., 2.).velocityValue(0, 8, 4, 4), 5.f + 15.f / 16.f * (2.f - 5.f), 1e-5f);
    EXPECT_NEAR(blendField(8., 0., 2.).velocityValue(0, 9, 4, 4), 5.f + 14.f / 16.f * (2.f - 5.f), 1e-5f);
}

TEST(SparseTileResize, BlendBandScalesWithPadding)
{
    EXPECT_NEAR(blendField(8., 0., 1.).velocityValue(0, 8, 4, 4), 5.f + 7.f / 8.f * (2.f - 5.f), 1e-5f);
    EXPECT_NEAR(blendField(4., 0., 1.).velocityValue(0, 8, 4, 4), 5.f + 3.f / 4.f * (2.f - 5.f), 1e-5f);
    EXPECT_NEAR(blendField(4., 0., 1.).velocityValue(0, 9, 4, 4), 5.f + 2.f / 4.f * (2.f - 5.f), 1e-5f);
}

TEST(SparseTileResize, FalloffSetsAMinimumBlendingRate)
{
    const float flat = blendField(8., 0., 2.).velocityValue(0, 8, 4, 4);
    const float decayed = blendField(8., 1., 2.).velocityValue(0, 8, 4, 4);
    const float steep = blendField(8., 1000., 2.).velocityValue(0, 8, 4, 4);
    const float w = static_cast<float>(std::exp(-1.));
    EXPECT_NEAR(decayed, 5.f + w * (2.f - 5.f), 1e-5f);
    EXPECT_NEAR(steep, 5.f, 1e-5f);
    EXPECT_GT(std::abs(flat - 5.f), std::abs(decayed - 5.f));
    EXPECT_GT(std::abs(decayed - 5.f), std::abs(steep - 5.f));
}

TEST(SparseTileResize, MaxPaddingClampsPaddingForTheBlendBand)
{
    const auto build = [](double maxPadding) {
        SparseTileField field(1., { 0., 0., 0. });
        const int density = field.addScalarField("density", 0.f);
        field.setVelocityBackground({ 5.f, 5.f, 5.f });
        field.setActiveTiles({ { 0, 0, 0 } });
        fillVelocity(field, 0.f, 0.f, 0.f);
        field.setScalarValue(density, 4, 4, 4, 1.f);
        SparseTileResizeSettings s;
        s.referenceFields = { "density" };
        s.padding = 8.;
        s.expandByVelocity = true;
        s.minPadding = 4.;
        s.maxPadding = maxPadding;
        s.extrapolateVelocityIntoNewTiles = true;
        s.blendwidth = 1.;
        sparseTileResize(field, s);

        return field;
    };

    EXPECT_NEAR(build(8.).velocityValue(0, 8, 4, 4), 5.f * (1.f - 7.f / 8.f), 1e-5f);
    EXPECT_NEAR(build(4.).velocityValue(0, 8, 4, 4), 5.f * (1.f - 3.f / 4.f), 1e-5f);
    EXPECT_NEAR(build(100.).velocityValue(0, 8, 4, 4), 5.f * (1.f - 7.f / 8.f), 1e-5f);
}

TEST(SparseTileResize, ResultsAreIdenticalAtOneAndEightThreads)
{
    const auto run = [](int threads) {
        AppTLS::ThreadBudgetScope budget(threads);
        SparseTileField field(1., { 0., 0., 0. });
        const int density = field.addScalarField("density", 0.f);
        field.setVelocityBackground({ 1.f, 1.f, 1.f });
        field.setActiveTiles(tileBlock(-2, 1));
        for (int i = -10; i < 10; i += 3) {
            for (int j = -9; j < 12; j += 4) {
                field.setScalarValue(density, i, j, i + j, 1.f);
            }
        }
        const std::size_t n = field.velocityTileCount() * kSparseTileVoxels;
        for (int a = 0; a < 3; ++a) {
            for (std::size_t v = 0; v < n; ++v) {
                field.velocityData(a)[v] = static_cast<float>((v * 2654435761u + static_cast<std::size_t>(a) * 97u) & 0xff) / 16.f;
            }
        }
        SparseTileResizeSettings s;
        s.referenceFields = { "density" };
        s.expandByVelocity = true;
        s.minPadding = 2.;
        s.maxPadding = 20.;
        s.expansionRate = 0.5;
        s.tangentialRate = 0.25;
        s.extrapolateVelocityIntoNewTiles = true;
        s.padding = 6.;
        s.falloff = 0.1;
        s.blendwidth = 1.;
        sparseTileResize(field, s);

        std::vector<float> out;
        for (int a = 0; a < 3; ++a) {
            out.insert(out.end(), field.velocityData(a), field.velocityData(a) + field.velocityTileCount() * kSparseTileVoxels);
        }
        for (const SparseTileCoord& c : field.topology().coords()) {
            out.push_back(static_cast<float>(c.x + 64 * c.y + 4096 * c.z));
        }

        return out;
    };

    const std::vector<float> serial = run(1);
    const std::vector<float> parallel = run(8);
    ASSERT_EQ(serial.size(), parallel.size());
    EXPECT_EQ(std::memcmp(serial.data(), parallel.data(), serial.size() * sizeof(float)), 0);
}

// Two reference voxels of one tile moving apart at the same speed: each expands its own side.
TEST(SparseTileResize, ExpandByVelocityFollowsEveryVoxelOfATile)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    field.setActiveTiles(tileBlock(-4, 4));
    ASSERT_TRUE(field.setScalarValue(density, 1, 4, 4, 1.f));
    ASSERT_TRUE(field.setScalarValue(density, 6, 4, 4, 1.f));
    fillVelocity(field, 0.f, 0.f, 0.f);
    // Velocity voxel faces at x <= 3 move -x and the rest +x, so voxel 1 reads -10 and voxel 6 +10.
    const SparseTileTopology& vt = field.velocityTopology();
    for (std::size_t slot = 0; slot < vt.tileCount(); ++slot) {
        const SparseTileCoord c = vt.coordOf(static_cast<std::int32_t>(slot));
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    field.velocityData(0)[slot * kSparseTileVoxels + sparseTileVoxelOffset(x, y, z)] = (c.x * kSparseTileDim + x <= 3) ? -10.f : 10.f;
                }
            }
        }
    }
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.expandByVelocity = true;
    s.minPadding = 1.;
    s.maxPadding = 40.;
    s.expansionRate = 3.;

    // Forward padding 31: voxel 1 reaches -30 (tile -4) and voxel 6 reaches 37 (tile 4).
    sparseTileResize(field, s);
    const TileSpan span = spanOf(field);
    EXPECT_EQ(span.lo[0], -4);
    EXPECT_EQ(span.hi[0], 4);
    EXPECT_EQ(span.lo[1], 0);
    EXPECT_EQ(span.hi[1], 0);
    EXPECT_EQ(span.lo[2], 0);
    EXPECT_EQ(span.hi[2], 0);
    EXPECT_EQ(field.tileCount(), 9u);
}

TEST(SparseTileResize, BoxesPastTheRepresentableRangeAreClamped)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    seedSingleVoxel(field, density);
    SparseTileResizeSettings s;
    s.referenceFields = { "density" };
    s.padding = 8.;

    const std::vector<SparseTileCoord> unlimited = sparseTileResizeActiveSet(field, s);
    ASSERT_FALSE(unlimited.empty());

    // A box far larger than the representable range only clips nothing.
    s.limitMaximumSize = true;
    s.size = { 1e10, 1e10, 1e10 };
    s.center = { 0., 0., 0. };
    EXPECT_TRUE(sparseTileResizeActiveSet(field, s) == unlimited);

    // A box wholly past the range holds nothing.
    s.size = { 16., 16., 16. };
    s.center = { 3e9, 0., 0. };
    EXPECT_TRUE(sparseTileResizeActiveSet(field, s).empty());

    // A box straddling the end of the range is cut at it.
    s.center = { 2147483640., 0., 0. };
    s.size = { 40., 16., 16. };
    s.dense = true;
    const std::vector<SparseTileCoord> dense = sparseTileResizeActiveSet(field, s);
    ASSERT_EQ(dense.size(), 36u);
    EXPECT_EQ(dense.front().x, kSparseTileCoordMax - 3);
    EXPECT_EQ(dense.back().x, kSparseTileCoordMax);

    // Padding past the range is clipped by the box.
    s.dense = false;
    s.center = { 0., 0., 0. };
    s.size = { 16., 16., 16. };
    s.padding = 3e9;
    const std::vector<SparseTileCoord> padded = sparseTileResizeActiveSet(field, s);
    EXPECT_EQ(padded.size(), 27u);
    EXPECT_EQ(field.tileCount(), 729u);
}

namespace {

std::vector<SparseTileCoord>
randomSeeds(unsigned& state,
            int count,
            int extent)
{
    const auto next = [&state](int n) {
        state = state * 1664525u + 1013904223u;

        return static_cast<int>((state >> 8) % static_cast<unsigned>(n));
    };
    std::vector<SparseTileCoord> seeds;
    for (int i = 0; i < count; ++i) {
        seeds.push_back({ next(extent) - extent / 2, next(extent) - extent / 2, next(extent) - extent / 2 });
    }

    return seeds;
}

} // namespace

TEST(SparseTileResize, SeparableDilationMatchesTheBoxUnion)
{
    unsigned state = 12345u;
    const int offsets[][6] = { { 0, 0, 0, 0, 0, 0 }, { -1, -1, -1, 1, 1, 1 }, { -2, -3, -1, 1, 0, 3 }, { 0, -4, 0, 2, 4, 0 } };
    for (const auto& o : offsets) {
        const int lo[3] = { o[0], o[1], o[2] };
        const int hi[3] = { o[3], o[4], o[5] };
        const std::vector<SparseTileCoord> seeds = randomSeeds(state, 60, 14);
        const std::vector<SparseTileCoord> separable = sparseTileDilate(seeds, lo, hi);
        const std::vector<SparseTileCoord> general = sparseTileDilateByBoxes(seeds, lo, hi);
        EXPECT_FALSE(separable.empty());
        EXPECT_TRUE(separable == general);
    }

    // Seeds at the end of the range stay inside it on both paths.
    const std::vector<SparseTileCoord> edge = { { kSparseTileCoordMax, 0, 0 }, { kSparseTileCoordMin, 0, 0 } };
    const int lo[3] = { -1, 0, 0 };
    const int hi[3] = { 1, 0, 0 };
    EXPECT_TRUE(sparseTileDilate(edge, lo, hi) == sparseTileDilateByBoxes(edge, lo, hi));
    EXPECT_EQ(sparseTileDilate(edge, lo, hi).size(), 4u);
}
