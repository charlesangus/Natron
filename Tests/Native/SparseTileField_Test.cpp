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
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_USING

namespace {

// Dyadic coefficients keep every product and sum exact in float and double, so trilinear
// interpolation of the ramp at dyadic positions has no rounding to tolerate.
double
ramp(double i,
     double j,
     double k)
{
    return i / 16. + j / 32. - k / 64. + 0.5;
}

double
worldRamp(const SparseTileVec3d& p,
          int axis)
{
    return 0.25 * p[0] - 0.125 * p[1] + 0.0625 * p[2] + axis;
}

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
fillRamp(SparseTileField& field,
         int index)
{
    float* data = field.scalarData(index);
    const std::vector<SparseTileCoord>& coords = field.topology().coords();
    field.forEachTile([&](std::int32_t slot) {
        const SparseTileCoord c = coords[static_cast<std::size_t>(slot)];
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    data[static_cast<std::size_t>(slot) * kSparseTileVoxels + sparseTileVoxelOffset(x, y, z)]
                        = static_cast<float>(ramp(c.x * kSparseTileDim + x, c.y * kSparseTileDim + y, c.z * kSparseTileDim + z));
                }
            }
        }
    });
}

std::uint32_t
hashNoise(std::int32_t i,
          std::int32_t j,
          std::int32_t k)
{
    std::uint32_t h = static_cast<std::uint32_t>(i) * 73856093u ^ static_cast<std::uint32_t>(j) * 19349663u ^ static_cast<std::uint32_t>(k) * 83492791u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;

    return h;
}

struct Lcg {
    std::uint32_t state;

    double next(double lo,
                double hi)
    {
        state = state * 1664525u + 1013904223u;

        return lo + (hi - lo) * (double(state >> 8) / double(1u << 24));
    }
};

} // namespace

TEST(SparseTileField, VoxelLayoutMatchesTheLeafOrder)
{
    EXPECT_EQ(sparseTileVoxelOffset(1, 2, 3), (1 << 6) | (2 << 3) | 3);
    const SparseTileCoord negative = sparseTileOfVoxel(-1, -8, -9);
    EXPECT_EQ(negative.x, -1);
    EXPECT_EQ(negative.y, -1);
    EXPECT_EQ(negative.z, -2);

    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    field.setActiveTiles({ { -1, 0, 2 } });
    ASSERT_TRUE(field.setScalarValue(density, -7, 3, 21, 5.f));
    EXPECT_EQ(field.scalarData(density)[sparseTileVoxelOffset(1, 3, 5)], 5.f);
    EXPECT_FALSE(field.setScalarValue(density, 0, 3, 21, 5.f));
}

TEST(SparseTileField, TopologyIsSortedAndNeighboursMatchTheMap)
{
    std::vector<SparseTileCoord> coords = tileBlock(-2, 1);
    coords.push_back({ 5, 5, 5 });
    std::vector<SparseTileCoord> shuffled = coords;
    std::reverse(shuffled.begin(), shuffled.end());
    shuffled.push_back({ 0, 0, 0 });

    SparseTileTopology a;
    a.assign(coords);
    SparseTileTopology b;
    b.assign(shuffled);
    ASSERT_EQ(a.tileCount(), coords.size());
    EXPECT_TRUE(a.coords() == b.coords());
    EXPECT_TRUE(std::is_sorted(a.coords().begin(), a.coords().end()));
    ASSERT_EQ(a.neighbours().size(), a.tileCount() * kSparseTileNeighbourCount);

    for (std::size_t s = 0; s < a.tileCount(); ++s) {
        const SparseTileCoord c = a.coords()[s];
        EXPECT_EQ(a.slotOf(c), static_cast<std::int32_t>(s));
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    EXPECT_EQ(a.neighbour(static_cast<std::int32_t>(s), dx, dy, dz), a.slotOf({ c.x + dx, c.y + dy, c.z + dz }));
                }
            }
        }
    }
    const std::int32_t lonely = a.slotOf({ 5, 5, 5 });
    ASSERT_GE(lonely, 0);
    EXPECT_EQ(a.neighbour(lonely, -1, 0, 0), -1);
    EXPECT_EQ(a.neighbour(lonely, 0, 0, 0), lonely);
}

TEST(SparseTileField, TrilinearReproducesARampExactlyAcrossTileBorders)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", -3.f);
    field.setActiveTiles(tileBlock(-2, 1));
    fillRamp(field, density);

    // Voxels span [-16, 15]; a trilinear stencil reads floor(p) and floor(p) + 1.
    int checked = 0;
    for (int xi = -128; xi < 120; xi += 5) {
        for (int yi = -128; yi < 120; yi += 7) {
            for (int zi = -128; zi < 120; zi += 3) {
                const SparseTileVec3d p { xi / 8., yi / 8., zi / 8. };
                const float expected = static_cast<float>(ramp(p[0], p[1], p[2]));
                ASSERT_EQ(field.sampleScalarIndex(density, p), expected) << p[0] << " " << p[1] << " " << p[2];
                ++checked;
            }
        }
    }
    EXPECT_GT(checked, 10000);

    Lcg rng { 7u };
    for (int n = 0; n < 20000; ++n) {
        const SparseTileVec3d p { rng.next(-16., 15.), rng.next(-16., 15.), rng.next(-16., 15.) };
        EXPECT_NEAR(field.sampleScalarIndex(density, p), ramp(p[0], p[1], p[2]), 1e-6);
    }
}

TEST(SparseTileField, MonotoneCubicReproducesARampAcrossTileBorders)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", -3.f);
    field.setActiveTiles(tileBlock(-2, 1));
    fillRamp(field, density);

    // A cubic stencil reads floor(p) - 1 .. floor(p) + 2.
    Lcg rng { 11u };
    for (int n = 0; n < 20000; ++n) {
        const SparseTileVec3d p { rng.next(-15., 14.), rng.next(-15., 14.), rng.next(-15., 14.) };
        EXPECT_NEAR(field.sampleScalarIndex(density, p, SparseTileInterpolation::eMonotoneCubic), ramp(p[0], p[1], p[2]), 1e-5);
    }
    for (int b = -8; b <= 8; b += 8) {
        for (double off : { -0.875, -0.5, 0., 0.25, 0.75 }) {
            const SparseTileVec3d p { b + off, b + off, 3. + off };
            EXPECT_NEAR(field.sampleScalarIndex(density, p, SparseTileInterpolation::eMonotoneCubic), ramp(p[0], p[1], p[2]), 1e-5);
        }
    }
}

TEST(SparseTileField, WorldSamplingUsesTheFieldTransform)
{
    const double h = 0.5;
    SparseTileField field(h, { 0.25, -1., 2. });
    const int density = field.addScalarField("density", 0.f);
    field.setActiveTiles(tileBlock(-2, 1));
    fillRamp(field, density);

    Lcg rng { 3u };
    for (int n = 0; n < 2000; ++n) {
        const SparseTileVec3d index { rng.next(-14., 13.), rng.next(-14., 13.), rng.next(-14., 13.) };
        const SparseTileVec3d world = field.indexToWorld(index);
        const double expected = ramp(index[0], index[1], index[2]);
        EXPECT_NEAR(field.sampleScalar(density, world), expected, 1e-5);
        EXPECT_NEAR(field.sampleScalar(density, world, SparseTileInterpolation::eMonotoneCubic), expected, 1e-5);
    }
}

TEST(SparseTileField, StaggeredVelocityReproducesARampOnACoarserLattice)
{
    SparseTileField field(1., { 0., 0., 0. }, 2.);
    field.setActiveTiles(tileBlock(-2, 1));
    // Scalar voxels cover the world box [-16.5, 15.5); at twice the voxel size that is velocity
    // voxels [-8, 8), two tiles per axis, plus a 2x2 slab of face tiles past each positive side
    // for the upper faces of voxel 7.
    EXPECT_EQ(field.velocityTileCount(), 20u);
    EXPECT_DOUBLE_EQ(field.velocityIndexToWorld({ -8., 0., 0. })[0], -15.5);
    EXPECT_DOUBLE_EQ(field.velocityFaceToWorld(0, -8, 0, 0)[0], -16.5);

    const std::vector<SparseTileCoord>& coords = field.velocityTopology().coords();
    for (int axis = 0; axis < 3; ++axis) {
        float* data = field.velocityData(axis);
        field.forEachVelocityTile([&](std::int32_t slot) {
            const SparseTileCoord c = coords[static_cast<std::size_t>(slot)];
            for (int x = 0; x < kSparseTileDim; ++x) {
                for (int y = 0; y < kSparseTileDim; ++y) {
                    for (int z = 0; z < kSparseTileDim; ++z) {
                        const SparseTileVec3d face = field.velocityFaceToWorld(axis, c.x * kSparseTileDim + x, c.y * kSparseTileDim + y, c.z * kSparseTileDim + z);
                        data[static_cast<std::size_t>(slot) * kSparseTileVoxels + sparseTileVoxelOffset(x, y, z)] = static_cast<float>(worldRamp(face, axis));
                    }
                }
            }
        });
    }

    Lcg rng { 5u };
    for (int n = 0; n < 5000; ++n) {
        const SparseTileVec3d p { rng.next(-10., 10.), rng.next(-10., 10.), rng.next(-10., 10.) };
        const SparseTileVec3f linear = field.sampleVelocity(p);
        const SparseTileVec3f cubic = field.sampleVelocity(p, SparseTileInterpolation::eMonotoneCubic);
        for (int axis = 0; axis < 3; ++axis) {
            EXPECT_NEAR(linear[axis], worldRamp(p, axis), 1e-5);
            EXPECT_NEAR(cubic[axis], worldRamp(p, axis), 1e-5);
        }
    }
}

TEST(SparseTileField, RemovingATileMakesItsSamplesTheBackground)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 7.f);
    const int colour = field.addVectorField("Cd", { 1.f, 2.f, 3.f });
    field.setActiveTiles(tileBlock(-1, 1));
    fillRamp(field, density);
    ASSERT_TRUE(field.setVectorValue(colour, 12, 12, 12, { 4.f, 5.f, 6.f }));
    const float kept = field.scalarValue(density, 9, 10, 11);

    field.removeTiles({ { 0, 0, 0 } });
    EXPECT_FALSE(field.isTileActive({ 0, 0, 0 }));
    EXPECT_EQ(field.tileCount(), 26u);
    EXPECT_EQ(field.scalarValue(density, 9, 10, 11), kept);
    EXPECT_EQ(field.vectorValue(colour, 12, 12, 12)[1], 5.f);
    EXPECT_EQ(field.scalarValue(density, 3, 4, 5), 7.f);
    EXPECT_EQ(field.sampleScalarIndex(density, { 3.5, 4.25, 4. }), 7.f);
    EXPECT_EQ(field.sampleScalarIndex(density, { 4., 4., 4. }, SparseTileInterpolation::eMonotoneCubic), 7.f);
    EXPECT_EQ(field.sampleVector(colour, { 4., 4., 4. })[2], 3.f);
    // Half the trilinear stencil now reads the background.
    EXPECT_FLOAT_EQ(field.sampleScalarIndex(density, { 7.5, 4., 4. }), 0.5f * (7.f + static_cast<float>(ramp(8., 4., 4.))));
    const std::int32_t right = field.topology().slotOf({ 1, 0, 0 });
    ASSERT_GE(right, 0);
    EXPECT_EQ(field.topology().neighbour(right, -1, 0, 0), -1);

    field.setScalarBackground(density, -1.f);
    field.addTiles({ { 0, 0, 0 } });
    EXPECT_TRUE(field.isTileActive({ 0, 0, 0 }));
    EXPECT_EQ(field.scalarValue(density, 3, 4, 5), -1.f);
    EXPECT_EQ(field.scalarValue(density, 9, 10, 11), kept);
    const std::int32_t entered = field.topology().slotOf({ 0, 0, 0 });
    EXPECT_EQ(field.previousSlots()[static_cast<std::size_t>(entered)], -1);
    EXPECT_GE(field.previousSlots()[static_cast<std::size_t>(field.topology().slotOf({ 1, 0, 0 }))], 0);

    field.clearTiles();
    EXPECT_EQ(field.tileCount(), 0u);
    EXPECT_EQ(field.velocityTileCount(), 0u);
    EXPECT_EQ(field.sampleScalarIndex(density, { 9., 10., 11. }), -1.f);
}

TEST(SparseTileField, ResultsAreIdenticalAtOneAndEightThreads)
{
    const auto run = [](int threads) {
        AppTLS::ThreadBudgetScope budget(threads);
        SparseTileField field(0.1, { 0., 0., 0. });
        const int source = field.addScalarField("source", 0.f);
        const int out = field.addScalarField("out", 0.f);
        std::vector<SparseTileCoord> coords = tileBlock(-3, 2);
        coords.erase(coords.begin() + 17);
        coords.erase(coords.begin() + 80);
        field.setActiveTiles(coords);

        const std::vector<SparseTileCoord>& tileCoords = field.topology().coords();
        float* src = field.scalarData(source);
        field.forEachTile([&](std::int32_t slot) {
            const SparseTileCoord c = tileCoords[static_cast<std::size_t>(slot)];
            for (int v = 0; v < kSparseTileVoxels; ++v) {
                const int x = v >> 6, y = (v >> 3) & 7, z = v & 7;
                src[static_cast<std::size_t>(slot) * kSparseTileVoxels + v] = static_cast<float>(hashNoise(c.x * 8 + x, c.y * 8 + y, c.z * 8 + z) & 0xffff) / 65535.f;
            }
        });
        float* dst = field.scalarData(out);
        field.forEachTile([&](std::int32_t slot) {
            const SparseTileCoord c = tileCoords[static_cast<std::size_t>(slot)];
            for (int v = 0; v < kSparseTileVoxels; ++v) {
                const int x = v >> 6, y = (v >> 3) & 7, z = v & 7;
                const SparseTileVec3d p { c.x * 8 + x + 1.3, c.y * 8 + y - 2.6, c.z * 8 + z + 0.45 };
                dst[static_cast<std::size_t>(slot) * kSparseTileVoxels + v] = field.sampleScalarIndex(source, p, SparseTileInterpolation::eMonotoneCubic)
                    + field.sampleScalarIndex(source, p);
            }
        });

        return std::vector<float>(dst, dst + field.tileCount() * kSparseTileVoxels);
    };

    const std::vector<float> serial = run(1);
    const std::vector<float> parallel = run(8);
    ASSERT_EQ(serial.size(), parallel.size());
    EXPECT_EQ(std::memcmp(serial.data(), parallel.data(), serial.size() * sizeof(float)), 0);
}

TEST(SparseTileField, EmptyFieldSamplesTheBackground)
{
    SparseTileField field(1., { 0., 0., 0. }, 0.5);
    const int density = field.addScalarField("density", 2.f);
    EXPECT_EQ(field.sampleScalar(density, { 1., 2., 3. }), 2.f);
    EXPECT_EQ(field.sampleVelocity({ 1., 2., 3. })[0], 0.f);
    int calls = 0;
    field.forEachTile([&calls](std::int32_t) { ++calls; });
    EXPECT_EQ(calls, 0);
    EXPECT_EQ(field.addScalarField("temperature", 0.f), 1);
    EXPECT_EQ(field.scalarFieldIndex("temperature"), 1);
    EXPECT_EQ(field.scalarFieldIndex("missing"), -1);
    EXPECT_THROW(field.addScalarField("density", 0.f), std::invalid_argument);
    EXPECT_THROW(SparseTileField(0., { 0., 0., 0. }), std::invalid_argument);

    field.setActiveTiles({ { 0, 0, 0 } });
    EXPECT_EQ(field.velocityTileCount(), 20u);
}

TEST(SparseTileField, MonotoneCubicStaysWithinTheCentralSamples)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    field.setActiveTiles({ { 0, 0, 0 }, { 1, 0, 0 } });
    const float row[16] = { -100.f, 0.f, 1.f, 2.f, 5.f, 5.f, 5.f, -5.f, 5.f, -5.f, 5.f, 0.f, 0.f, 10.f, 10.f, 10.f };
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < kSparseTileDim; ++j) {
            for (int k = 0; k < kSparseTileDim; ++k) {
                ASSERT_TRUE(field.setScalarValue(density, i, j, k, row[i]));
            }
        }
    }

    // The stencil of cell [i, i + 1] reads i - 1 .. i + 2, all inside the two tiles.
    for (int i = 1; i <= 13; ++i) {
        const double lo = std::min(row[i], row[i + 1]);
        const double hi = std::max(row[i], row[i + 1]);
        for (int n = 0; n <= 20; ++n) {
            const double x = i + n / 20.;
            const float v = field.sampleScalarIndex(density, { x, 3.5, 3.5 }, SparseTileInterpolation::eMonotoneCubic);
            EXPECT_GE(v, lo - 1e-5) << "x = " << x;
            EXPECT_LE(v, hi + 1e-5) << "x = " << x;
        }
    }

    // The limited curve still interpolates and stays monotone between 0 and 1.
    float previous = 0.f;
    for (int n = 0; n <= 20; ++n) {
        const float v = field.sampleScalarIndex(density, { 1. + n / 20., 3.5, 3.5 }, SparseTileInterpolation::eMonotoneCubic);
        EXPECT_GE(v, previous) << "n = " << n;
        previous = v;
    }
    EXPECT_EQ(field.sampleScalarIndex(density, { 1., 3.5, 3.5 }, SparseTileInterpolation::eMonotoneCubic), 0.f);
    EXPECT_EQ(field.sampleScalarIndex(density, { 2., 3.5, 3.5 }, SparseTileInterpolation::eMonotoneCubic), 1.f);
}

// Each axis pass stays between its two central samples, so a sample stays within the eight voxels
// around it whatever the data.
TEST(SparseTileField, MonotoneCubicStaysWithinTheSurroundingVoxelsOnNoise)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 0.f);
    field.setActiveTiles(tileBlock(-1, 1));
    float* data = field.scalarData(density);
    for (std::size_t slot = 0; slot < field.tileCount(); ++slot) {
        const SparseTileCoord c = field.topology().coordOf(static_cast<std::int32_t>(slot));
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const std::uint32_t h = hashNoise(c.x * kSparseTileDim + x, c.y * kSparseTileDim + y, c.z * kSparseTileDim + z);
                    data[slot * kSparseTileVoxels + sparseTileVoxelOffset(x, y, z)] = (h & 1u) ? 10.f * static_cast<float>(h >> 24) : -static_cast<float>(h >> 28);
                }
            }
        }
    }

    Lcg rng { 23u };
    for (int n = 0; n < 20000; ++n) {
        const SparseTileVec3d p { rng.next(-7., 6.), rng.next(-7., 6.), rng.next(-7., 6.) };
        float lo = 1e30f;
        float hi = -1e30f;
        for (int c = 0; c < 8; ++c) {
            const float v = field.scalarValue(density, static_cast<int>(std::floor(p[0])) + (c & 1), static_cast<int>(std::floor(p[1])) + ((c >> 1) & 1),
                                              static_cast<int>(std::floor(p[2])) + (c >> 2));
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        const float s = field.sampleScalarIndex(density, p, SparseTileInterpolation::eMonotoneCubic);
        const float tolerance = 1e-4f * std::max(1.f, hi - lo);
        EXPECT_GE(s, lo - tolerance) << p[0] << " " << p[1] << " " << p[2];
        EXPECT_LE(s, hi + tolerance) << p[0] << " " << p[1] << " " << p[2];
    }
}

TEST(SparseTileField, TilesAtTheInt32VoxelLimitsAreSampled)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int density = field.addScalarField("density", 2.f);
    field.setActiveTiles({ { kSparseTileCoordMax, 0, 0 }, { kSparseTileCoordMin, 0, 0 } });
    // Each tile gets its +y and +z face tiles; only the lower one also gets a +x face tile.
    EXPECT_EQ(field.velocityTileCount(), 7u);
    EXPECT_GE(field.velocityTopology().slotOf({ kSparseTileCoordMin + 1, 0, 0 }), 0);
    EXPECT_GE(field.velocityTopology().slotOf({ kSparseTileCoordMax, 1, 0 }), 0);
    ASSERT_TRUE(field.setScalarValue(density, INT32_MAX, 3, 3, 7.f));
    ASSERT_TRUE(field.setScalarValue(density, INT32_MIN, 3, 3, -5.f));

    const SparseTileVec3d top { 2147483647., 3., 3. };
    const SparseTileVec3d bottom { -2147483648., 3., 3. };
    EXPECT_EQ(field.sampleScalarIndex(density, top), 7.f);
    EXPECT_EQ(field.sampleScalarIndex(density, top, SparseTileInterpolation::eMonotoneCubic), 7.f);
    EXPECT_EQ(field.sampleScalarIndex(density, bottom), -5.f);
    EXPECT_EQ(field.sampleScalarIndex(density, bottom, SparseTileInterpolation::eMonotoneCubic), -5.f);
    // Half the stencil lies past the last representable voxel and reads the background.
    EXPECT_FLOAT_EQ(field.sampleScalarIndex(density, { 2147483647.5, 3., 3. }), 0.5f * (7.f + 2.f));
    EXPECT_FLOAT_EQ(field.sampleScalarIndex(density, { -2147483648.5, 3., 3. }), 0.5f * (-5.f + 2.f));
    EXPECT_EQ(field.sampleScalarIndex(density, { 1e12, 3., 3. }), 2.f);
    EXPECT_EQ(field.sampleScalarIndex(density, { -1e300, 3., 3. }, SparseTileInterpolation::eMonotoneCubic), 2.f);
    EXPECT_EQ(field.sampleScalarIndex(density, { std::nan(""), 3., 3. }), 2.f);
}

TEST(SparseTileField, UnrepresentableTilesAreRejected)
{
    SparseTileField field(1., { 0., 0., 0. }, 0.5);
    const int density = field.addScalarField("density", 0.f);
    field.setActiveTiles(tileBlock(0, 1));
    fillRamp(field, density);
    const std::uint64_t identity = field.topology().identity();

    EXPECT_THROW(field.setActiveTiles({ { kSparseTileCoordMax + 1, 0, 0 } }), std::invalid_argument);
    EXPECT_THROW(field.addTiles({ { 0, kSparseTileCoordMin - 1, 0 } }), std::invalid_argument);
    // A velocity voxel half the size doubles the tile coordinates, past the limit for this tile.
    EXPECT_THROW(field.addTiles({ { 0, 0, kSparseTileCoordMax } }), std::invalid_argument);
    EXPECT_EQ(field.topology().identity(), identity);
    EXPECT_EQ(field.tileCount(), 8u);
    EXPECT_EQ(field.scalarValue(density, 3, 4, 5), static_cast<float>(ramp(3., 4., 5.)));

    SparseTileTopology topology;
    EXPECT_THROW(topology.assign({ { 0, 0, INT32_MIN } }), std::invalid_argument);
    EXPECT_TRUE(topology.empty());
    EXPECT_EQ(topology.identity(), 0u);
    topology.assign({ { 0, 0, 0 } });
    const std::uint64_t first = topology.identity();
    topology.assign({ { 0, 0, 1 } });
    EXPECT_NE(first, 0u);
    EXPECT_NE(topology.identity(), first);
}

TEST(SparseTileField, VelocityTilesHoldTheUpperFacesOfTheLastCells)
{
    SparseTileField field(1., { 0., 0., 0. });
    field.setVelocityBackground({ -1.f, -2.f, -3.f });
    field.setActiveTiles({ { 0, 0, 0 } });
    EXPECT_EQ(field.velocityTileCount(), 4u);
    const std::vector<std::uint8_t>& core = field.velocityCoreTiles();
    ASSERT_EQ(core.size(), field.velocityTileCount());
    EXPECT_EQ(core[static_cast<std::size_t>(field.velocityTopology().slotOf({ 0, 0, 0 }))], 1u);
    EXPECT_EQ(core[static_cast<std::size_t>(field.velocityTopology().slotOf({ 1, 0, 0 }))], 0u);

    // The upper face of every cell of the tile is writable; edge and corner tiles are not added.
    for (int u = 0; u < kSparseTileDim; ++u) {
        for (int v = 0; v < kSparseTileDim; ++v) {
            EXPECT_TRUE(field.setVelocityValue(0, kSparseTileDim, u, v, 1.f));
            EXPECT_TRUE(field.setVelocityValue(1, u, kSparseTileDim, v, 2.f));
            EXPECT_TRUE(field.setVelocityValue(2, u, v, kSparseTileDim, 3.f));
        }
    }
    EXPECT_FALSE(field.setVelocityValue(0, kSparseTileDim, kSparseTileDim, 0, 1.f));
    EXPECT_FALSE(field.setVelocityValue(0, -1, 0, 0, 1.f));
    // Sampling at the upper face plane reads the stored face, not the background.
    EXPECT_FLOAT_EQ(field.sampleVelocity(field.velocityFaceToWorld(0, kSparseTileDim, 3, 3))[0], 1.f);

    // A face tile that stays a face tile keeps its values; one that becomes a core tile enters
    // with the background.
    field.addTiles({ { 1, 0, 0 } });
    EXPECT_EQ(field.velocityTileCount(), 7u);
    const std::int32_t entered = field.velocityTopology().slotOf({ 1, 0, 0 });
    ASSERT_GE(entered, 0);
    EXPECT_EQ(field.velocityPreviousSlots()[static_cast<std::size_t>(entered)], -1);
    EXPECT_EQ(field.velocityCoreTiles()[static_cast<std::size_t>(entered)], 1u);
    EXPECT_EQ(field.velocityValue(0, kSparseTileDim, 3, 3), -1.f);
    EXPECT_EQ(field.velocityValue(1, 3, kSparseTileDim, 3), 2.f);
    EXPECT_EQ(field.velocityValue(2, 3, 3, kSparseTileDim), 3.f);
    EXPECT_TRUE(field.setVelocityValue(0, 2 * kSparseTileDim, 3, 3, 1.f));

    // Removing the tile turns the core tile back into a face tile, which keeps its values.
    ASSERT_TRUE(field.setVelocityValue(0, kSparseTileDim, 3, 3, 5.f));
    field.removeTiles({ { 1, 0, 0 } });
    EXPECT_EQ(field.velocityTileCount(), 4u);
    EXPECT_GE(field.velocityPreviousSlots()[static_cast<std::size_t>(field.velocityTopology().slotOf({ 1, 0, 0 }))], 0);
    EXPECT_EQ(field.velocityValue(0, kSparseTileDim, 3, 3), 5.f);
}

TEST(SparseTileField, StaggeredFieldsFollowTheVelocityTiles)
{
    SparseTileField field(1., { 0., 0., 0. });
    field.setVelocityBackground({ -1.f, -2.f, -3.f });
    field.setActiveTiles({ { 0, 0, 0 } });
    const int carried = field.addStaggeredField("carried");
    EXPECT_EQ(field.staggeredFieldIndex("carried"), carried);
    EXPECT_EQ(field.staggeredFieldName(carried), "carried");
    EXPECT_THROW(field.addStaggeredField("carried"), std::invalid_argument);
    const std::size_t cells = field.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        // A staggered field starts at 0 whatever the velocity background is.
        EXPECT_EQ(*std::max_element(field.staggeredData(carried, a), field.staggeredData(carried, a) + cells), 0.f);
        EXPECT_EQ(*std::min_element(field.staggeredData(carried, a), field.staggeredData(carried, a) + cells), 0.f);
    }
    const std::size_t offset = static_cast<std::size_t>(sparseTileVoxelOffset(3, 3, 3));
    const auto at = [&](const SparseTileCoord& tile) -> float& {
        const std::int32_t slot = field.velocityTopology().slotOf(tile);
        EXPECT_GE(slot, 0);

        return field.staggeredData(carried, 1)[static_cast<std::size_t>(std::max(slot, 0)) * kSparseTileVoxels + offset];
    };
    at({ 0, 0, 0 }) = 4.f;
    at({ 1, 0, 0 }) = 6.f;

    // Remapped as the velocity is: a kept tile keeps its values, a face tile that becomes a core
    // tile enters with 0.
    field.addTiles({ { 1, 0, 0 }, { 0, 1, 0 } });
    EXPECT_EQ(at({ 0, 0, 0 }), 4.f);
    EXPECT_EQ(at({ 1, 0, 0 }), 0.f);
    EXPECT_EQ(at({ 0, 1, 0 }), 0.f);
}

TEST(SparseTileField, FaceTilesFollowTheVelocityLattice)
{
    // At half the voxel size a scalar tile spans two velocity tiles per axis and its upper faces
    // lie in the third; at twice the voxel size an odd scalar tile ends on a velocity tile border.
    SparseTileField fine(1., { 0., 0., 0. }, 0.5);
    fine.setActiveTiles({ { 0, 0, 0 } });
    EXPECT_GE(fine.velocityTopology().slotOf({ 2, 0, 1 }), 0);
    EXPECT_EQ(fine.velocityTopology().slotOf({ 2, 2, 0 }), -1);
    EXPECT_TRUE(fine.setVelocityValue(0, 2 * kSparseTileDim, 5, 5, 1.f));

    SparseTileField coarse(1., { 0., 0., 0. }, 2.);
    coarse.setActiveTiles({ { 0, 0, 0 } });
    EXPECT_EQ(coarse.velocityTileCount(), 1u);
    coarse.setActiveTiles({ { 1, 0, 0 } });
    EXPECT_EQ(coarse.velocityTileCount(), 2u);
    EXPECT_GE(coarse.velocityTopology().slotOf({ 1, 0, 0 }), 0);
    EXPECT_TRUE(coarse.setVelocityValue(0, kSparseTileDim, 0, 0, 1.f));
}

TEST(SparseTileField, ScalarOnlyFieldHoldsNoVelocity)
{
    SparseTileField field(1., { 0., 0., 0. }, 1., SparseTileField::Lattices::eScalarOnly);
    EXPECT_FALSE(field.hasVelocityLattice());
    const int density = field.addScalarField("density", 0.f);
    const int colour = field.addVectorField("colour", { 0.f, 0.f, 0.f });
    field.setVelocityBackground({ -1.f, -2.f, -3.f });
    const std::vector<SparseTileCoord> tiles = tileBlock(0, 1);
    field.setActiveTiles(tiles);
    field.addTiles({ { 2, 0, 0 } });

    const std::size_t tileCount = tiles.size() + 1;
    ASSERT_EQ(field.tileCount(), tileCount);
    EXPECT_EQ(field.velocityTileCount(), 0u);
    EXPECT_TRUE(field.velocityTopology().empty());
    EXPECT_TRUE(field.velocityCoreTiles().empty());
    EXPECT_TRUE(field.velocityPreviousSlots().empty());

    const std::size_t dataBytes = tileCount * kSparseTileVoxels * (1 + 3) * sizeof(float);
    const std::size_t tableBytes = tileCount * (sizeof(SparseTileCoord) + kSparseTileNeighbourCount * sizeof(std::int32_t));
    EXPECT_EQ(field.byteSize(), dataBytes + tableBytes);

    EXPECT_FALSE(field.setVelocityValue(0, 3, 3, 3, 1.f));
    EXPECT_EQ(field.velocityValue(1, 3, 3, 3), -2.f);
    const SparseTileVec3f sampled = field.sampleVelocity({ 4., 4., 4. });
    EXPECT_EQ(sampled[0], -1.f);
    EXPECT_EQ(sampled[1], -2.f);
    EXPECT_EQ(sampled[2], -3.f);

    EXPECT_TRUE(field.setScalarValue(density, 3, 3, 3, 0.5f));
    EXPECT_TRUE(field.setVectorValue(colour, 20, 3, 3, { 1.f, 2.f, 3.f }));
    EXPECT_EQ(field.scalarValue(density, 3, 3, 3), 0.5f);
    EXPECT_EQ(field.vectorValue(colour, 20, 3, 3)[2], 3.f);

    SparseTileField both(1., { 0., 0., 0. });
    EXPECT_TRUE(both.hasVelocityLattice());
    both.setActiveTiles(tiles);
    EXPECT_GT(both.velocityTileCount(), 0u);
}
