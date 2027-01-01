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

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QString>
#include <QTemporaryDir>

#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribFromMap.h"

NATRON_NAMESPACE_USING

static_assert(GeoAttribFromMap::kNodeSpec.outputKind == eDataKindGeometry, "GeoAttribFromMap produces geometry");

namespace {
// A grid of quads over [x0, x1] x [y0, y1] at depth z, with point uv running 0 to 1 across it
// when withUV.
GeoDetail
grid(int cells,
     bool withUV,
     double x0 = 0.,
     double x1 = 1.,
     double y0 = 0.,
     double y1 = 1.,
     double z = 0.)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)((cells + 1) * (cells + 1)));
    GeoAttribute* uv = withUV ? &b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoTextureCoord, false }) : nullptr;
    for (int j = 0; j <= cells; ++j) {
        for (int i = 0; i <= cells; ++i) {
            const GeoOffset p = first + j * (cells + 1) + i;
            const double s = (double)i / cells;
            const double t = (double)j / cells;
            b.setPointPosition(p, x0 + s * (x1 - x0), y0 + t * (y1 - y0), z);
            if (uv) {
                uv->set<float>((std::size_t)p, (float)s, 0);
                uv->set<float>((std::size_t)p, (float)t, 1);
            }
        }
    }
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const GeoOffset p = first + j * (cells + 1) + i;
            counts.push_back(4);
            corners.insert(corners.end(), { p, p + 1, p + cells + 2, p + cells + 1 });
        }
    }
    b.appendPrimitives(eGeoPrimitivePolygon, counts, corners);

    return b.finish();
}

// A one-channel image read as grey, alpha 1.
GeoAttribFromMapTexture
greyImage(int width,
          int height,
          const std::vector<float>& values)
{
    GeoAttribFromMapTexture texture;
    texture.image.width = width;
    texture.image.height = height;
    texture.image.channels = 1;
    texture.image.values = values;
    texture.channelOf = { 0, 0, 0, -1 };

    return texture;
}

GeoAttribFromMapTexture
constantImage(float r,
              float g,
              float b)
{
    GeoAttribFromMapTexture texture;
    texture.image.width = 4;
    texture.image.height = 4;
    texture.image.channels = 3;
    for (int i = 0; i < 16; ++i) {
        texture.image.values.insert(texture.image.values.end(), { r, g, b });
    }
    texture.channelOf = { 0, 1, 2, -1 };

    return texture;
}

// Red runs from 0 to 1 left to right and green bottom to top, one value per pixel centre.
GeoAttribFromMapTexture
gradientImage(int size)
{
    GeoAttribFromMapTexture texture;
    texture.image.width = size;
    texture.image.height = size;
    texture.image.channels = 3;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            texture.image.values.insert(texture.image.values.end(), { (x + 0.5f) / size, (y + 0.5f) / size, 0.f });
        }
    }
    texture.channelOf = { 0, 1, 2, -1 };

    return texture;
}

GeoAttribFromMapTextureSource
single(const GeoAttribFromMapTexture& texture)
{
    return [&texture](int /*tile*/) { return &texture; };
}

GeoAttribFromMapParams
floatParams(const std::string& name = "mask")
{
    GeoAttribFromMapParams params;
    params.exportAttribute = name;
    params.exportType = eGeoAttribFromMapExportFloat;

    return params;
}

GeoDetail
run(const GeoDetail& source,
    const GeoAttribFromMapParams& params,
    const GeoAttribFromMapTextureSource& textures,
    std::string* warning = nullptr)
{
    GeoDetailBuilder b { GeoDetail(source) };
    std::string error;
    std::string ignored;
    EXPECT_TRUE(geoAttribFromMap(b, params, textures, warning ? warning : &ignored, &error)) << error;

    return b.finish();
}

float
pointValue(const GeoDetail& d,
           const std::string& name,
           GeoOffset point,
           int component = 0)
{
    const GeoAttribute* attribute = d.findAttribute(eGeoAttribClassPoint, name);

    return attribute ? attribute->get<float>((std::size_t)point, component) : -1.f;
}
} // anonymous namespace

TEST(GeoAttribFromMap, ABlackAndWhiteImageMapsTheLeftPointsToZeroAndTheRightToOne)
{
    const GeoDetail plane = grid(1, true);
    const GeoAttribFromMapTexture image = greyImage(2, 1, { 0.f, 1.f });
    GeoAttribFromMapParams params = floatParams();
    params.wrap = eGeoAttribFromMapWrapStreak;
    const GeoDetail out = run(plane, params, single(image));

    out.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        const double x = out.pointPosition(point)[0];
        EXPECT_NEAR(x < 0.5 ? 0. : 1., pointValue(out, "mask", point), 1e-6) << "x " << x;
    });
}

TEST(GeoAttribFromMap, PixelCentresReadTheirPixelsAndTheMiddleBlends)
{
    const GeoAttribFromMapTexture image = greyImage(2, 1, { 0.f, 1.f });
    GeoAttribFromMapParams params = floatParams();
    EXPECT_NEAR(0., geoAttribFromMapSample(image, 0.25, 0.5, params)[0], 1e-9);
    EXPECT_NEAR(1., geoAttribFromMapSample(image, 0.75, 0.5, params)[0], 1e-9);
    EXPECT_NEAR(0.5, geoAttribFromMapSample(image, 0.5, 0.5, params)[0], 1e-9);
    params.filterType = eGeoAttribFromMapFilterPoint;
    EXPECT_NEAR(1., geoAttribFromMapSample(image, 0.6, 0.5, params)[0], 1e-9);
}

TEST(GeoAttribFromMap, InvertUFlipsTheMap)
{
    const GeoDetail plane = grid(1, true);
    const GeoAttribFromMapTexture image = greyImage(2, 1, { 0.f, 1.f });
    GeoAttribFromMapParams params = floatParams();
    params.invertU = true;
    const GeoDetail out = run(plane, params, single(image));

    out.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        const double x = out.pointPosition(point)[0];
        EXPECT_NEAR(x < 0.5 ? 1. : 0., pointValue(out, "mask", point), 1e-6) << "x " << x;
    });
}

TEST(GeoAttribFromMap, WrapModesDecideWhatLookupsPastTheEdgeRead)
{
    const GeoAttribFromMapTexture image = greyImage(2, 1, { 0.25f, 1.f });
    GeoAttribFromMapParams params = floatParams();
    params.filterType = eGeoAttribFromMapFilterPoint;
    params.borderColor = { 0.5, 0.5, 0.5, 1. };
    params.wrap = eGeoAttribFromMapWrapRepeat;
    EXPECT_NEAR(0.25, geoAttribFromMapSample(image, 1.25, 0.5, params)[0], 1e-9);
    params.wrap = eGeoAttribFromMapWrapStreak;
    EXPECT_NEAR(1., geoAttribFromMapSample(image, 1.25, 0.5, params)[0], 1e-9);
    params.wrap = eGeoAttribFromMapWrapDecal;
    EXPECT_NEAR(0.5, geoAttribFromMapSample(image, 1.25, 0.5, params)[0], 1e-9);
    EXPECT_NEAR(0.25, geoAttribFromMapSample(image, 0.25, 0.5, params)[0], 1e-9);
}

TEST(GeoAttribFromMap, EveryFilterKeepsAConstantImageConstant)
{
    const GeoAttribFromMapTexture image = constantImage(0.2f, 0.4f, 0.6f);
    for (int f = (int)eGeoAttribFromMapFilterPoint; f <= (int)eGeoAttribFromMapFilterBlackman; ++f) {
        GeoAttribFromMapParams params;
        params.filterType = (GeoAttribFromMapFilterEnum)f;
        params.filterWidth = 0.4;
        const std::array<double, 4> rgba = geoAttribFromMapSample(image, 0.37, 0.81, params);
        EXPECT_NEAR(0.2, rgba[0], 1e-6) << "filter " << f;
        EXPECT_NEAR(0.4, rgba[1], 1e-6) << "filter " << f;
        EXPECT_NEAR(0.6, rgba[2], 1e-6) << "filter " << f;
        EXPECT_NEAR(1., rgba[3], 1e-6) << "filter " << f;
    }
}

TEST(GeoAttribFromMap, AConstantImageWritesItsValueEverywhere)
{
    const GeoDetail plane = grid(5, true);
    const GeoAttribFromMapTexture image = constantImage(0.2f, 0.4f, 0.6f);
    GeoAttribFromMapParams params;
    params.filterType = eGeoAttribFromMapFilterGaussian;
    const GeoDetail out = run(plane, params, single(image));

    const GeoAttribute* cd = out.findAttribute(eGeoAttribClassPoint, "Cd");
    ASSERT_NE(nullptr, cd);
    EXPECT_EQ(3, cd->tupleSize());
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        EXPECT_NEAR(0.2f, cd->get<float>((std::size_t)point, 0), 1e-6);
        EXPECT_NEAR(0.4f, cd->get<float>((std::size_t)point, 1), 1e-6);
        EXPECT_NEAR(0.6f, cd->get<float>((std::size_t)point, 2), 1e-6);
    });
}

TEST(GeoAttribFromMap, FloatReadsTheColorChannelOrTheInfluenceWeightedGrey)
{
    GeoAttribFromMapParams params = floatParams();
    const std::array<double, 4> rgba = { 0.2, 0.4, 0.6, 0.8 };
    EXPECT_NEAR(0.2 * 0.299 + 0.4 * 0.587 + 0.6 * 0.114, geoAttribFromMapValue(rgba, params)[0], 1e-12);
    params.colorInfluence = { 0., 0., 1. };
    EXPECT_NEAR(0.6, geoAttribFromMapValue(rgba, params)[0], 1e-12);
    params.colorChannel = eGeoAttribFromMapChannelGreen;
    EXPECT_NEAR(0.4, geoAttribFromMapValue(rgba, params)[0], 1e-12);
    params.colorChannel = eGeoAttribFromMapChannelAlpha;
    EXPECT_NEAR(0.8, geoAttribFromMapValue(rgba, params)[0], 1e-12);
}

TEST(GeoAttribFromMap, RemapClampsThenAppliesContrastTheRampAndScale)
{
    GeoAttribFromMapParams params = floatParams();
    params.colorChannel = eGeoAttribFromMapChannelRed;
    const auto value = [&params](double v) { return geoAttribFromMapValue({ v, 0., 0., 1. }, params)[0]; };

    EXPECT_NEAR(1.5, value(1.5), 1e-12);
    params.doRemap = true;
    EXPECT_NEAR(1., value(1.5), 1e-12);
    EXPECT_NEAR(0., value(-0.5), 1e-12);

    params.contrast = 2.;
    EXPECT_NEAR(0.9, value(0.7), 1e-12);
    EXPECT_NEAR(0.1, value(0.3), 1e-12);
    // A rolloff of 0.5 limits contrast to within a quarter of mid grey, fading out linearly.
    params.contrastRolloff = 0.5;
    EXPECT_NEAR(0.55 + 0.8 * (0.6 - 0.55), value(0.55), 1e-12);
    EXPECT_NEAR(0.8, value(0.8), 1e-12);
    params.contrastRolloff = 1.;
    params.contrast = 1.;

    params.remapInfluence = [](double t) { return 1. - t; };
    EXPECT_NEAR(0.75, value(0.25), 1e-12);
    params.colorScale = 2.;
    EXPECT_NEAR(1.5, value(0.25), 1e-12);

    params.exportType = eGeoAttribFromMapExportVector;
    const std::array<double, 3> rgb = geoAttribFromMapValue({ 0.25, 2., -1., 1. }, params);
    EXPECT_NEAR(0.5, rgb[0], 1e-12);
    EXPECT_NEAR(2., rgb[1], 1e-12);
    EXPECT_NEAR(0., rgb[2], 1e-12);
}

TEST(GeoAttribFromMap, GeometryWithoutUVsFallsBackToOrthographicWithAWarning)
{
    const GeoDetail plane = grid(2, false, -3., 5., 10., 12.);
    const GeoAttribFromMapTexture image = greyImage(2, 1, { 0.f, 1.f });
    std::string warning;
    const GeoDetail out = run(plane, floatParams(), single(image), &warning);

    EXPECT_FALSE(warning.empty());
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        const double x = out.pointPosition(point)[0];
        const double expected = (x < 0.) ? 0. : ((x > 2.) ? 1. : 0.5);
        EXPECT_NEAR(expected, pointValue(out, "mask", point), 1e-6) << "x " << x;
    });
}

TEST(GeoAttribFromMap, OrthographicAlongXSpreadsTheMapOverYAndZ)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(2);
    b.setPointPosition(first, 7., -1., 0.);
    b.setPointPosition(first + 1, 7., 1., 0.);
    const GeoDetail points = b.finish();
    const GeoAttribFromMapTexture image = greyImage(2, 1, { 0.f, 1.f });
    GeoAttribFromMapParams params = floatParams();
    params.lookup = eGeoAttribFromMapLookupOrthographic;
    params.orthographicAxis = eGeoAttribFromMapAxisX;
    const GeoDetail out = run(points, params, single(image));

    EXPECT_NEAR(0., pointValue(out, "mask", first), 1e-6);
    EXPECT_NEAR(1., pointValue(out, "mask", first + 1), 1e-6);
}

TEST(GeoAttribFromMap, CameraLookupOnAPlaneFacingTheCameraMatchesUVLookup)
{
    // Looking down -Z, frame x = 0.5 x / -z + 0.5 and likewise for y: the plane at z = -1 over
    // [-1, 1] fills the frame exactly as its uvs do.
    const GeoDetail plane = grid(6, true, -1., 1., -1., 1., -1.);
    const GeoAttribFromMapTexture image = gradientImage(16);
    GeoAttribFromMapParams params;
    params.exportAttribute = "colour";
    const GeoDetail byUV = run(plane, params, single(image));

    params.lookup = eGeoAttribFromMapLookupCamera;
    params.cameraWorldToFrame = { 0.5, 0., 0., 0., 0., 0.5, 0., 0., -0.5, -0.5, 0., -1., 0., 0., 0., 0. };
    const GeoDetail byCamera = run(plane, params, single(image));

    const GeoAttribute* a = byUV.findAttribute(eGeoAttribClassPoint, "colour");
    const GeoAttribute* c = byCamera.findAttribute(eGeoAttribClassPoint, "colour");
    ASSERT_NE(nullptr, a);
    ASSERT_NE(nullptr, c);
    byUV.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        for (int k = 0; k < 3; ++k) {
            EXPECT_NEAR(a->get<float>((std::size_t)point, k), c->get<float>((std::size_t)point, k), 1e-3) << "point " << point;
        }
    });
}

TEST(GeoAttribFromMap, PointsBehindTheCameraOrOffItsFrameReadTheOutsideValue)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(3);
    b.setPointPosition(first, 0., 0., -1.);
    b.setPointPosition(first + 1, 0., 0., 1.);
    b.setPointPosition(first + 2, 5., 0., -1.);
    const GeoDetail points = b.finish();
    const GeoAttribFromMapTexture image = constantImage(1.f, 1.f, 1.f);
    GeoAttribFromMapParams params = floatParams();
    params.lookup = eGeoAttribFromMapLookupCamera;
    params.cameraWorldToFrame = { 0.5, 0., 0., 0., 0., 0.5, 0., 0., -0.5, -0.5, 0., -1., 0., 0., 0., 0. };
    params.outsideValue = { 0.25, 0.25, 0.25, 1. };
    params.colorInfluence = { 1., 0., 0. };
    const GeoDetail out = run(points, params, single(image));

    EXPECT_NEAR(1., pointValue(out, "mask", first), 1e-6);
    EXPECT_NEAR(0.25, pointValue(out, "mask", first + 1), 1e-6);
    EXPECT_NEAR(0.25, pointValue(out, "mask", first + 2), 1e-6);
}

TEST(GeoAttribFromMap, UdimTilesComeFromTheirOwnImages)
{
    EXPECT_EQ("tex.1012.exr", geoAttribFromMapExpandUdim("tex.<UDIM>.exr", 1012));
    EXPECT_EQ("tex_1001_1001.tif", geoAttribFromMapExpandUdim("tex_%(UDIM)d_<UDIM>.tif", 1001));
    EXPECT_TRUE(geoAttribFromMapHasUdimToken("a/<UDIM>.png"));
    EXPECT_FALSE(geoAttribFromMapHasUdimToken("a/1001.png"));

    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(3);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoTextureCoord, false });
    const float coords[3][2] = { { 0.5f, 0.5f }, { 1.5f, 0.5f }, { 0.5f, 1.5f } };
    for (int i = 0; i < 3; ++i) {
        uv.set<float>((std::size_t)(first + i), coords[i][0], 0);
        uv.set<float>((std::size_t)(first + i), coords[i][1], 1);
    }
    const GeoDetail points = b.finish();
    const GeoAttribFromMapTexture tile1001 = constantImage(0.1f, 0.1f, 0.1f);
    const GeoAttribFromMapTexture tile1002 = constantImage(0.7f, 0.7f, 0.7f);
    GeoAttribFromMapParams params = floatParams();
    params.udim = true;
    params.colorInfluence = { 1., 0., 0. };
    params.borderColor = { 0.4, 0., 0., 1. };
    const GeoDetail out = run(points, params, [&](int tile) -> const GeoAttribFromMapTexture* {
        if (tile == 1001) {
            return &tile1001;
        }
        if (tile == 1002) {
            return &tile1002;
        }

        return nullptr;
    });

    EXPECT_NEAR(0.1, pointValue(out, "mask", first), 1e-6);
    EXPECT_NEAR(0.7, pointValue(out, "mask", first + 1), 1e-6);
    EXPECT_NEAR(0.4, pointValue(out, "mask", first + 2), 1e-6);
}

TEST(GeoAttribFromMap, TheImageTransformMovesTheLookup)
{
    const GeoAttribFromMapTexture image = greyImage(2, 1, { 0.f, 1.f });
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(1);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoTextureCoord, false });
    uv.set<float>((std::size_t)first, 0.25f, 0);
    uv.set<float>((std::size_t)first, 0.5f, 1);
    const GeoDetail point = b.finish();

    GeoAttribFromMapParams params = floatParams();
    params.uvTranslate = { 0.5, 0. };
    EXPECT_NEAR(1., pointValue(run(point, params, single(image)), "mask", first), 1e-6);
    params.uvTranslate = { 0., 0. };
    params.uvRotate = 180.;
    EXPECT_NEAR(1., pointValue(run(point, params, single(image)), "mask", first), 1e-6);
    params.uvRotate = 0.;
    // Scaling about the centre pulls 0.25 in to 0.375, a quarter of the way into the white pixel.
    params.uvScale = { 0.5, 1. };
    EXPECT_NEAR(0.25, pointValue(run(point, params, single(image)), "mask", first), 1e-6);
}

TEST(GeoAttribFromMap, VertexUVsPromoteByAverageOrFirstMatch)
{
    // One point shared by two triangles whose vertices give it uvs 0.25 and 0.75 across a seam.
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(5);
    for (int i = 0; i < 5; ++i) {
        b.setPointPosition(first + i, (double)i, 0., 0.);
    }
    b.appendPrimitives(eGeoPrimitivePolygon, std::vector<std::int32_t> { 3, 3 },
                       std::vector<GeoOffset> { first, first + 1, first + 2, first, first + 3, first + 4 });
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassVertex, GeoAttributeDesc { "uv", eGeoStorageFloat32, 2, eGeoTypeInfoTextureCoord, false });
    const GeoDetail& d = b.detail();
    const GeoOffset firstPrimitive = d.primitiveMap().offsetFromIndex(0);
    d.vertexMap().forEachLive([&](GeoIndex, GeoOffset vertex) {
        const bool second = d.vertexPrimitive(vertex) != firstPrimitive;
        uv.set<float>((std::size_t)vertex, second ? 0.75f : 0.25f, 0);
        uv.set<float>((std::size_t)vertex, 0.5f, 1);
    });
    const GeoDetail tris = b.finish();
    const GeoAttribFromMapTexture image = greyImage(2, 1, { 0.f, 1.f });

    GeoAttribFromMapParams params = floatParams();
    EXPECT_NEAR(0.5, pointValue(run(tris, params, single(image)), "mask", first), 1e-6);
    params.vertexUVPromotion = eGeoAttribFromMapPromotionFirstMatch;
    const float firstMatch = pointValue(run(tris, params, single(image)), "mask", first);
    EXPECT_TRUE((std::fabs(firstMatch) < 1e-6) || (std::fabs(firstMatch - 1.f) < 1e-6)) << firstMatch;
}

TEST(GeoAttribFromMap, PrimitivesSampleAtTheMeanOfTheirUVs)
{
    const GeoDetail plane = grid(2, true);
    const GeoAttribFromMapTexture image = greyImage(2, 1, { 0.f, 1.f });
    GeoAttribFromMapParams params = floatParams();
    params.attributeClass = eGeoAttribClassPrimitive;
    const GeoDetail out = run(plane, params, single(image));

    const GeoAttribute* mask = out.findAttribute(eGeoAttribClassPrimitive, "mask");
    ASSERT_NE(nullptr, mask);
    EXPECT_EQ(nullptr, out.findAttribute(eGeoAttribClassPoint, "mask"));
    out.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        const GeoVertexRange range = out.primitiveVertices(prim);
        double x = 0.;
        for (GeoOffset v = 0; v < range.count; ++v) {
            x += out.pointPosition(out.vertexPoint(range.start + v))[0] / range.count;
        }
        EXPECT_NEAR(x < 0.5 ? 0. : 1., mask->get<float>((std::size_t)prim, 0), 1e-6) << "x " << x;
    });
}

TEST(GeoAttribFromMap, TheGroupLimitsTheElementsWritten)
{
    GeoDetailBuilder source { grid(1, true) };
    source.addGroup(eGeoAttribClassPoint, "corner").add(source.detail().pointMap().offsetFromIndex(1));
    const GeoDetail plane = source.finish();
    const GeoAttribFromMapTexture image = constantImage(1.f, 1.f, 1.f);
    GeoAttribFromMapParams params = floatParams();
    params.group = "corner";
    const GeoDetail out = run(plane, params, single(image));

    out.pointMap().forEachLive([&](GeoIndex index, GeoOffset point) {
        EXPECT_NEAR(index == 1 ? 1. : 0., pointValue(out, "mask", point), 1e-6) << "index " << index;
    });
}

TEST(GeoAttribFromMap, ColorAttributeReadsTheGeometrysCd)
{
    GeoDetailBuilder b { grid(1, false) };
    GeoAttribute& cd = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "Cd", eGeoStorageFloat32, 3, eGeoTypeInfoColour, false });
    b.detail().pointMap().forEachLive([&](GeoIndex index, GeoOffset point) {
        cd.set<float>((std::size_t)point, 0.1f * (float)index, 0);
    });
    const GeoDetail coloured = b.finish();
    GeoAttribFromMapParams params = floatParams();
    params.mapSource = eGeoAttribFromMapSourceColorAttribute;
    params.colorChannel = eGeoAttribFromMapChannelRed;
    params.visualize = true;
    const GeoDetail out = run(coloured, params, GeoAttribFromMapTextureSource());

    out.pointMap().forEachLive([&](GeoIndex index, GeoOffset point) {
        EXPECT_NEAR(0.1 * index, pointValue(out, "mask", point), 1e-6);
        EXPECT_NEAR(0.1 * index, pointValue(out, "Cd", point, 1), 1e-6);
    });

    GeoDetailBuilder plain { grid(1, false) };
    std::string error;
    std::string warning;
    EXPECT_FALSE(geoAttribFromMap(plain, params, GeoAttribFromMapTextureSource(), &warning, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoAttribFromMap, NoTextureReadsTheBorderColorAndBadExportsFail)
{
    GeoAttribFromMapParams params = floatParams();
    params.borderColor = { 0.5, 0.5, 0.5, 1. };
    params.colorInfluence = { 1., 0., 0. };
    const GeoDetail out = run(grid(1, true), params, GeoAttribFromMapTextureSource());
    out.pointMap().forEachLive([&](GeoIndex, GeoOffset point) { EXPECT_NEAR(0.5, pointValue(out, "mask", point), 1e-6); });

    GeoDetailBuilder named { grid(1, true) };
    named.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "name", eGeoStorageString, 1, eGeoTypeInfoNone, false });
    params.exportAttribute = "name";
    std::string error;
    std::string warning;
    EXPECT_FALSE(geoAttribFromMap(named, params, GeoAttribFromMapTextureSource(), &warning, &error));
    EXPECT_FALSE(error.empty());

    params.exportAttribute.clear();
    GeoDetailBuilder empty { grid(1, true) };
    error.clear();
    EXPECT_FALSE(geoAttribFromMap(empty, params, GeoAttribFromMapTextureSource(), &warning, &error));
    EXPECT_FALSE(error.empty());
}

TEST(GeoAttribFromMap, AFileReadsBottomUpWithItsLayer)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("map.exr")).toStdString();
    // Top row white, bottom row black, in the "mask" layer; the plain RGB is a flat 0.5.
    OIIO::ImageSpec spec(1, 2, 4, OIIO::TypeDesc::FLOAT);
    spec.channelnames = { "R", "G", "B", "mask.R" };
    const std::vector<float> pixels = { 0.5f, 0.5f, 0.5f, 1.f, 0.5f, 0.5f, 0.5f, 0.f };
    {
        OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
        ASSERT_TRUE(out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) && out->close());
    }

    GeoAttribFromMapTexture texture;
    std::string error;
    ASSERT_TRUE(geoAttribFromMapReadFile(path, "mask", &texture, &error)) << error;
    EXPECT_EQ(1, texture.image.width);
    EXPECT_EQ(2, texture.image.height);
    GeoAttribFromMapParams params;
    EXPECT_NEAR(1., geoAttribFromMapSample(texture, 0.5, 0.75, params)[0], 1e-6);
    EXPECT_NEAR(0., geoAttribFromMapSample(texture, 0.5, 0.25, params)[0], 1e-6);
    EXPECT_NEAR(0., geoAttribFromMapSample(texture, 0.5, 0.75, params)[1], 1e-6);
    EXPECT_NEAR(1., geoAttribFromMapSample(texture, 0.5, 0.75, params)[3], 1e-6);

    ASSERT_TRUE(geoAttribFromMapReadFile(path, std::string(), &texture, &error)) << error;
    EXPECT_NEAR(0.5, geoAttribFromMapSample(texture, 0.5, 0.75, params)[2], 1e-6);

    EXPECT_FALSE(geoAttribFromMapReadFile(path, "missing", &texture, &error));
    EXPECT_FALSE(geoAttribFromMapReadFile(dir.filePath(QString::fromUtf8("none.exr")).toStdString(), std::string(), &texture, &error));
}

TEST(GeoAttribFromMap, AVolumeLyingFlatInXZIsReadAcrossXAndZ)
{
    geoInitializeOpenVDB();
    const openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    openvdb::FloatGrid::Accessor accessor = grid->getAccessor();
    for (int x = 0; x < 20; ++x) {
        for (int z = 0; z < 20; ++z) {
            accessor.setValue(openvdb::Coord(x, 0, z), z < 10 ? 0.f : 1.f);
        }
    }
    GeoDetailBuilder b;
    geoAppendVDB(b, grid, "mask");
    const GeoOffset first = b.appendPoints(4);
    const double ys[4] = { 0., 0.1, 0.9, 1. };
    // The orthographic bounds are the points' own, so these points at the largest x read the
    // grid's last column of voxels.
    for (int i = 0; i < 4; ++i) {
        b.setPointPosition(first + i, 0.25, ys[i], 0.);
    }
    const GeoDetail source = b.finish();
    GeoAttribFromMapParams params = floatParams("sampled");
    params.mapSource = eGeoAttribFromMapSourceVolume;
    params.lookup = eGeoAttribFromMapLookupOrthographic;
    params.orthographicAxis = eGeoAttribFromMapAxisZ;
    const GeoDetail out = run(source, params, GeoAttribFromMapTextureSource());

    EXPECT_NEAR(0., pointValue(out, "sampled", first), 1e-6);
    EXPECT_NEAR(0., pointValue(out, "sampled", first + 1), 1e-6);
    EXPECT_NEAR(1., pointValue(out, "sampled", first + 2), 1e-6);
    EXPECT_NEAR(1., pointValue(out, "sampled", first + 3), 1e-6);
}

TEST(GeoAttribFromMap, AnAbortedCookFailsWithoutAnError)
{
    GeoDetailBuilder b;
    b.appendPoints(40);
    const GeoDetail points = b.finish();
    const GeoAttribFromMapTexture image = constantImage(1.f, 1.f, 1.f);
    GeoAttribFromMapParams params = floatParams();
    params.aborted = []() { return true; };
    GeoDetailBuilder target { GeoDetail(points) };
    std::string warning;
    std::string error = "unset";

    EXPECT_FALSE(geoAttribFromMap(target, params, single(image), &warning, &error));
    EXPECT_TRUE(error.empty());
}
