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

#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"

#include <pxr/usd/sdf/schema.h>

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {

const GeoOffset kQuad[] = { 0, 1, 2, 3 };

// One quad whose first point sits at (x, 0, 0): the points move per frame, the topology does not.
GeoDetailConstPtr
quadAt(double x)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, x, 0., 0.);
    b.setPointPosition(first + 1, x + 1., 0., 0.);
    b.setPointPosition(first + 2, x + 1., 1., 0.);
    b.setPointPosition(first + 3, x, 1., 0.);
    GeoOffset corners[4];
    for (int i = 0; i < 4; ++i) {
        corners[i] = first + kQuad[i];
    }
    b.appendPrimitive(eGeoPrimitivePolygon, corners);

    return std::make_shared<const GeoDetail>(b.finish());
}

SdfLayerRefPtr
authoredFrames(GeoUsdTopologyEnum topology,
               int frames)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("topology.usda");
    for (int frame = 1; frame <= frames; ++frame) {
        GeoUsdConvertOptions options;
        options.topology = topology;
        const GeoUsdConvert convert(quadAt(double(frame)), options);
        std::string err;
        EXPECT_TRUE(convert.author(layer, UsdTimeCode(double(frame)), &err)) << err;
    }

    return layer;
}

const SdfPath kMesh("/geo/mesh_0");

} // anonymous namespace

TEST(GeoToUSDAttributes, AnimatedTopologyIsTimeSampled)
{
    const SdfLayerRefPtr layer = authoredFrames(eGeoUsdTopologyAnimated, 3);
    EXPECT_EQ(size_t(3), layer->ListTimeSamplesForPath(kMesh.AppendProperty(UsdGeomTokens->points)).size());
    EXPECT_EQ(size_t(3), layer->ListTimeSamplesForPath(kMesh.AppendProperty(UsdGeomTokens->faceVertexCounts)).size());
    EXPECT_EQ(size_t(3), layer->ListTimeSamplesForPath(kMesh.AppendProperty(UsdGeomTokens->faceVertexIndices)).size());
}

TEST(GeoToUSDAttributes, StaticTopologyAuthorsCountsOnceAndPointsPerFrame)
{
    const SdfLayerRefPtr layer = authoredFrames(eGeoUsdTopologyStatic, 3);
    EXPECT_EQ(size_t(3), layer->ListTimeSamplesForPath(kMesh.AppendProperty(UsdGeomTokens->points)).size());
    for (const TfToken& name : { UsdGeomTokens->faceVertexCounts, UsdGeomTokens->faceVertexIndices }) {
        const SdfPath path = kMesh.AppendProperty(name);
        EXPECT_TRUE(layer->HasField(path, SdfFieldKeys->Default)) << name.GetText();
        EXPECT_EQ(size_t(0), layer->ListTimeSamplesForPath(path).size()) << name.GetText();
    }
    VtValue counts;
    EXPECT_TRUE(layer->HasField(kMesh.AppendProperty(UsdGeomTokens->faceVertexCounts), SdfFieldKeys->Default, &counts));
    EXPECT_EQ(VtIntArray({ 4 }), counts.GetWithDefault<VtIntArray>());
}

TEST(GeoToUSDAttributes, NoneTopologyAuthorsNoCounts)
{
    const SdfLayerRefPtr layer = authoredFrames(eGeoUsdTopologyNone, 3);
    EXPECT_EQ(size_t(3), layer->ListTimeSamplesForPath(kMesh.AppendProperty(UsdGeomTokens->points)).size());
    for (const TfToken& name : { UsdGeomTokens->faceVertexCounts, UsdGeomTokens->faceVertexIndices }) {
        EXPECT_FALSE(layer->HasSpec(kMesh.AppendProperty(name))) << name.GetText();
    }
}

TEST(GeoToUSDAttributes, NoneTopologyWarnsWhenTheInputsTopologyDiffers)
{
    SdfLayerRefPtr input = SdfLayer::CreateAnonymous("input.usda");
    ASSERT_TRUE(input->ImportFromString("#usda 1.0\n"
                                        "def Xform \"geo\"\n"
                                        "{\n"
                                        "    def Mesh \"mesh_0\"\n"
                                        "    {\n"
                                        "        int[] faceVertexCounts = [3]\n"
                                        "        int[] faceVertexIndices = [0, 1, 2]\n"
                                        "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0)]\n"
                                        "    }\n"
                                        "}\n"));
    const UsdStageRefPtr stage = UsdStage::Open(input);
    const GeoDetailConstPtr detail = quadAt(0.);

    GeoUsdConvertOptions options;
    options.otherPrimitives = eGeoUsdOtherOverlay;
    options.inputScene = geoUsdCaptureInputScene(stage, UsdTimeCode::Default(), std::vector<SdfPath> { kMesh }, std::vector<SdfPath>());
    options.topology = eGeoUsdTopologyNone;
    const GeoUsdConvert dropped(detail, options);
    ASSERT_EQ(size_t(1), dropped.droppedTopology().size());
    EXPECT_EQ(kMesh, dropped.droppedTopology().front());

    options.topology = eGeoUsdTopologyAnimated;
    const GeoUsdConvert kept(detail, options);
    EXPECT_TRUE(kept.droppedTopology().empty());
}
