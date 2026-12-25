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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Geometry/GeoAttribPaintOps.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"

#include "GeoAttribPaintTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

using namespace GeoAttribPaintTest;

namespace {
constexpr GeoIndex kPoints = 121;

GeoIndex
at(int i,
   int j)
{
    return GeoIndex(j * 11 + i);
}

const GeoPaintMesh&
gridMesh()
{
    static const GeoDetail detail = makeGrid(10, 10, 0.1, { 0., 0., 0. }, true);
    static const GeoPaintMesh mesh = buildMesh(detail);

    return mesh;
}

GeoPaintStroke
paintStroke(GeoPaintModeEnum mode,
            std::array<double, 3> value)
{
    GeoPaintStroke stroke;
    stroke.operation = eGeoPaintStrokePaint;
    stroke.mode = mode;
    stroke.value = value;

    return stroke;
}

std::vector<float>
weightAt(GeoIndex point,
         float w)
{
    std::vector<float> weights((std::size_t)kPoints, 0.f);
    weights[(std::size_t)point] = w;

    return weights;
}

GeoPaintInput
floats(const std::vector<float>& values)
{
    GeoPaintInput input;
    input.values = values;

    return input;
}

GeoPaintInput
integers(const std::vector<std::int32_t>& values)
{
    GeoPaintInput input;
    input.ints = values;

    return input;
}
} // anonymous namespace

TEST(GeoAttribPaintOpsTest, FloatModes)
{
    const std::vector<float> in((std::size_t)kPoints, 0.4f);
    const GeoPaintInput input = floats(in);
    const GeoPaintModeEnum modes[] = { eGeoPaintModeOver, eGeoPaintModeAdd, eGeoPaintModeMaximum, eGeoPaintModeMinimum, eGeoPaintModeMultiply };
    // out' = lerp(0.4, blend(0.4, 0.5), 0.5).
    const double expected[] = { 0.45, 0.65, 0.45, 0.4, 0.3 };
    for (int k = 0; k < 5; ++k) {
        GeoPaintLayer layer;
        layer.reset(eGeoPaintAttribFloat, kPoints);
        ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(7, 0.5f), paintStroke(modes[k], { 0.5, 0., 0. }), gridMesh()));
        EXPECT_NEAR(geoPaintComposite(layer, input, 7, 0), expected[k], 1e-6) << "mode " << k;
        EXPECT_FLOAT_EQ(layer.mask[7], 0.5f);
        EXPECT_EQ(geoPaintComposite(layer, input, 8, 0), 0.4f);
        EXPECT_EQ(layer.mask[8], 0.f);
    }
}

TEST(GeoAttribPaintOpsTest, ColorModes)
{
    std::vector<float> in((std::size_t)kPoints * 3);
    for (GeoIndex p = 0; p < kPoints; ++p) {
        in[(std::size_t)p * 3] = 0.2f;
        in[(std::size_t)p * 3 + 1] = 0.4f;
        in[(std::size_t)p * 3 + 2] = 0.8f;
    }
    const GeoPaintInput input = floats(in);
    const GeoPaintModeEnum modes[] = { eGeoPaintModeOver, eGeoPaintModeAdd, eGeoPaintModeMaximum, eGeoPaintModeMinimum, eGeoPaintModeMultiply };
    const double expected[5][3] = {
        { 0.5, 0.5, 0.5 },
        { 0.7, 0.9, 1.3 },
        { 0.5, 0.5, 0.8 },
        { 0.2, 0.4, 0.5 },
        { 0.1, 0.2, 0.4 },
    };
    for (int k = 0; k < 5; ++k) {
        GeoPaintLayer layer;
        layer.reset(eGeoPaintAttribColor, kPoints);
        ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(at(5, 5), 1.f), paintStroke(modes[k], { 0.5, 0.5, 0.5 }), gridMesh()));
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(geoPaintComposite(layer, input, at(5, 5), c), expected[k][c], 1e-6) << "mode " << k << " component " << c;
        }
        EXPECT_EQ(layer.mask[(std::size_t)at(5, 5)], 1.f);
    }

    // At half weight, each component moves halfway.
    GeoPaintLayer layer;
    layer.reset(eGeoPaintAttribColor, kPoints);
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(0, 0.5f), paintStroke(eGeoPaintModeOver, { 1., 0., 0.5 }), gridMesh()));
    EXPECT_NEAR(geoPaintComposite(layer, input, 0, 0), 0.6, 1e-6);
    EXPECT_NEAR(geoPaintComposite(layer, input, 0, 1), 0.2, 1e-6);
    EXPECT_NEAR(geoPaintComposite(layer, input, 0, 2), 0.65, 1e-6);
}

TEST(GeoAttribPaintOpsTest, StrokesAccumulate)
{
    const std::vector<float> in((std::size_t)kPoints, 0.f);
    const GeoPaintInput input = floats(in);
    GeoPaintLayer layer;
    layer.reset(eGeoPaintAttribFloat, kPoints);
    const GeoPaintStroke over = paintStroke(eGeoPaintModeOver, { 1., 0., 0. });
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(3, 0.5f), over, gridMesh()));
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(3, 0.5f), over, gridMesh()));
    EXPECT_NEAR(geoPaintComposite(layer, input, 3, 0), 0.75, 1e-6);
    EXPECT_NEAR(layer.mask[3], 0.75, 1e-6);
}

TEST(GeoAttribPaintOpsTest, EraseAtFullWeightRestoresTheInput)
{
    std::vector<float> in((std::size_t)kPoints * 3);
    for (std::size_t i = 0; i < in.size(); ++i) {
        in[i] = 0.1f + 0.003f * (float)i;
    }
    const GeoPaintInput input = floats(in);
    GeoPaintLayer layer;
    layer.reset(eGeoPaintAttribColor, kPoints);
    const std::vector<float> all((std::size_t)kPoints, 0.7f);
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, all, paintStroke(eGeoPaintModeAdd, { 0.3, -0.2, 2. }), gridMesh()));
    EXPECT_NE(geoPaintComposite(layer, input, 10, 0), in[30]);

    GeoPaintStroke erase;
    erase.operation = eGeoPaintStrokeErase;
    const std::vector<float> full((std::size_t)kPoints, 1.f);
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, full, erase, gridMesh()));
    for (GeoIndex p = 0; p < kPoints; ++p) {
        EXPECT_EQ(layer.mask[(std::size_t)p], 0.f);
        for (int c = 0; c < 3; ++c) {
            EXPECT_EQ(geoPaintComposite(layer, input, p, c), in[(std::size_t)p * 3 + c]);
        }
    }

    // Partial erase scales the mask.
    GeoPaintLayer half;
    half.reset(eGeoPaintAttribColor, kPoints);
    ASSERT_TRUE(geoPaintApplyStroke(&half, input, all, paintStroke(eGeoPaintModeOver, { 1., 1., 1. }), gridMesh()));
    ASSERT_TRUE(geoPaintApplyStroke(&half, input, weightAt(4, 0.5f), erase, gridMesh()));
    EXPECT_NEAR(half.mask[4], 0.35, 1e-6);
    EXPECT_NEAR(half.mask[5], 0.7, 1e-6);
}

TEST(GeoAttribPaintOpsTest, SmoothFlattensASpike)
{
    std::vector<float> in((std::size_t)kPoints, 0.f);
    in[(std::size_t)at(5, 5)] = 1.f;
    const GeoPaintInput input = floats(in);
    GeoPaintLayer layer;
    layer.reset(eGeoPaintAttribFloat, kPoints);
    GeoPaintStroke smooth;
    smooth.operation = eGeoPaintStrokeSmooth;
    const std::vector<float> full((std::size_t)kPoints, 1.f);
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, full, smooth, gridMesh()));

    // Each point takes the mean of its edge neighbours from before the stroke.
    EXPECT_NEAR(geoPaintComposite(layer, input, at(5, 5), 0), 0., 1e-6);
    EXPECT_NEAR(geoPaintComposite(layer, input, at(4, 5), 0), 0.25, 1e-6);
    EXPECT_NEAR(geoPaintComposite(layer, input, at(5, 6), 0), 0.25, 1e-6);
    EXPECT_NEAR(geoPaintComposite(layer, input, at(4, 4), 0), 0., 1e-6);

    // At half weight the spike halves.
    GeoPaintLayer half;
    half.reset(eGeoPaintAttribFloat, kPoints);
    const std::vector<float> halfWeights((std::size_t)kPoints, 0.5f);
    ASSERT_TRUE(geoPaintApplyStroke(&half, input, halfWeights, smooth, gridMesh()));
    EXPECT_NEAR(geoPaintComposite(half, input, at(5, 5), 0), 0.5, 1e-6);
}

TEST(GeoAttribPaintOpsTest, SmoothUsesNearbyPointsWithoutEdges)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(3);
    b.setPointPosition(first, 0., 0., 0.);
    b.setPointPosition(first + 1, 0.1, 0., 0.);
    b.setPointPosition(first + 2, 0.2, 0., 0.);
    const GeoDetail cloud = b.finish();
    const GeoPaintMesh mesh = buildMesh(cloud);
    const std::vector<float> in = { 0.f, 0.9f, 0.3f };
    const GeoPaintInput input = floats(in);
    GeoPaintLayer layer;
    layer.reset(eGeoPaintAttribFloat, 3);
    GeoPaintStroke smooth;
    smooth.operation = eGeoPaintStrokeSmooth;
    smooth.radius = 0.15;
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, { 0.f, 1.f, 0.f }, smooth, mesh));
    EXPECT_NEAR(geoPaintComposite(layer, input, 1, 0), 0.15, 1e-6);
}

TEST(GeoAttribPaintOpsTest, IntegersApplyAtHalfWeight)
{
    const std::vector<std::int32_t> in((std::size_t)kPoints, 3);
    const GeoPaintInput input = integers(in);
    GeoPaintLayer layer;
    layer.reset(eGeoPaintAttribInteger, kPoints);
    GeoPaintStroke add;
    add.operation = eGeoPaintStrokePaint;
    add.mode = eGeoPaintModeAdd;
    add.intValue = 2;

    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(9, 0.4f), add, gridMesh()));
    EXPECT_EQ(geoPaintCompositeInt(layer, input, 9), 3);
    EXPECT_EQ(layer.mask[9], 0.f);

    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(9, 0.6f), add, gridMesh()));
    EXPECT_EQ(geoPaintCompositeInt(layer, input, 9), 5);
    EXPECT_EQ(layer.mask[9], 1.f);

    // Smooth leaves integers alone; Erase clears them at half weight or more.
    GeoPaintStroke smooth;
    smooth.operation = eGeoPaintStrokeSmooth;
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(9, 1.f), smooth, gridMesh()));
    EXPECT_EQ(geoPaintCompositeInt(layer, input, 9), 5);
    GeoPaintStroke erase;
    erase.operation = eGeoPaintStrokeErase;
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(9, 0.4f), erase, gridMesh()));
    EXPECT_EQ(geoPaintCompositeInt(layer, input, 9), 5);
    ASSERT_TRUE(geoPaintApplyStroke(&layer, input, weightAt(9, 0.5f), erase, gridMesh()));
    EXPECT_EQ(geoPaintCompositeInt(layer, input, 9), 3);
}

TEST(GeoAttribPaintOpsTest, OutputFollowsAChangedInput)
{
    std::vector<float> in((std::size_t)kPoints, 0.2f);
    GeoPaintLayer layer;
    layer.reset(eGeoPaintAttribFloat, kPoints);
    ASSERT_TRUE(geoPaintApplyStroke(&layer, floats(in), weightAt(2, 0.5f), paintStroke(eGeoPaintModeOver, { 1., 0., 0. }), gridMesh()));
    EXPECT_NEAR(geoPaintComposite(layer, floats(in), 2, 0), 0.6, 1e-6);
    EXPECT_NEAR(layer.values[2], 1., 1e-6);
    EXPECT_NEAR(layer.mask[2], 0.5, 1e-6);

    std::fill(in.begin(), in.end(), 0.8f);
    const double v = layer.values[2];
    const double m = layer.mask[2];
    EXPECT_NEAR(geoPaintComposite(layer, floats(in), 2, 0), 0.8 + (v - 0.8) * m, 1e-6);
    EXPECT_NEAR(geoPaintComposite(layer, floats(in), 2, 0), 0.9, 1e-6);
}

TEST(GeoAttribPaintOpsTest, AbortStopsTheStroke)
{
    const std::vector<float> in((std::size_t)kPoints, 0.f);
    GeoPaintLayer layer;
    layer.reset(eGeoPaintAttribFloat, kPoints);
    const std::vector<float> full((std::size_t)kPoints, 1.f);
    EXPECT_FALSE(geoPaintApplyStroke(&layer, floats(in), full, paintStroke(eGeoPaintModeOver, { 1., 0., 0. }), gridMesh(), []() {
        return true;
    }));
}

TEST(GeoAttribPaintOpsTest, CacheRoundTripIsExact)
{
    GeoPaintCache cache;
    cache.pointCount = 7;
    cache.strokesHash = 0xfedcba9876543210ULL;
    GeoPaintLayer& cd = cache.layers["Cd"];
    cd.reset(eGeoPaintAttribColor, 7);
    GeoPaintLayer& mask = cache.layers["mask"];
    mask.reset(eGeoPaintAttribFloat, 7);
    GeoPaintLayer& id = cache.layers["id"];
    id.reset(eGeoPaintAttribInteger, 7);
    for (int p = 0; p < 7; ++p) {
        for (int c = 0; c < 3; ++c) {
            cd.values[(std::size_t)p * 3 + c] = 1.f / (float)(p + c + 3);
        }
        cd.mask[(std::size_t)p] = (float)p / 7.f;
        mask.values[(std::size_t)p] = -1.5e-7f * (float)p;
        mask.mask[(std::size_t)p] = 1.f - (float)p / 9.f;
        id.ints[(std::size_t)p] = -1000 * p + 17;
        id.mask[(std::size_t)p] = (p % 2) ? 1.f : 0.f;
    }

    std::string encoded;
    std::string error;
    ASSERT_TRUE(encodePaintCache(cache, &encoded, &error)) << error;
    GeoPaintCache decoded;
    ASSERT_TRUE(decodePaintCache(encoded, &decoded, &error)) << error;
    EXPECT_TRUE(decoded == cache);
    EXPECT_EQ(decoded.strokesHash, cache.strokesHash);
    EXPECT_EQ(decoded.layers.size(), 3u);

    EXPECT_TRUE(decodePaintCache(std::string(), &decoded, &error));
    EXPECT_TRUE(decoded.layers.empty());
    EXPECT_FALSE(decodePaintCache("@@@", &decoded, &error));
    EXPECT_FALSE(error.empty());

    // A layer named P collides with the positions.
    cache.layers["P"].reset(eGeoPaintAttribColor, 7);
    EXPECT_FALSE(encodePaintCache(cache, &encoded, &error));
    EXPECT_FALSE(error.empty());
}
