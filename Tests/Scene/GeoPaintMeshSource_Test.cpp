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

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/GeoPaintMeshSource.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/ScenePayload.h"

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {
const TfToken kSt("st");

// A unit cube's corners and its six faces wound outwards.
const double kCubePoints[8][3] = {
    { 0., 0., 0. },
    { 1., 0., 0. },
    { 1., 1., 0. },
    { 0., 1., 0. },
    { 0., 0., 1. },
    { 1., 0., 1. },
    { 1., 1., 1. },
    { 0., 1., 1. },
};
const GeoOffset kCubeFaces[6][4] = {
    { 0, 3, 2, 1 },
    { 4, 5, 6, 7 },
    { 0, 1, 5, 4 },
    { 2, 3, 7, 6 },
    { 1, 2, 6, 5 },
    { 0, 4, 7, 3 },
};

GeoAttributeDesc
floatDesc(const char* name,
          int tupleSize)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = tupleSize;

    return desc;
}

void
addCube(GeoDetailBuilder& b)
{
    const GeoOffset first = b.appendPoints(8);
    for (GeoOffset p = 0; p < 8; ++p) {
        b.setPointPosition(first + p, kCubePoints[p][0], kCubePoints[p][1], kCubePoints[p][2]);
    }
    for (const auto& face : kCubeFaces) {
        GeoOffset corners[4];
        for (int k = 0; k < 4; ++k) {
            corners[k] = first + face[k];
        }
        b.appendPrimitive(eGeoPrimitivePolygon, corners);
    }
}

// A quad in z = 0 from (x, 0) to (x + 1, 1).
GeoOffset
addQuad(GeoDetailBuilder& b,
        double x)
{
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, x, 0., 0.);
    b.setPointPosition(first + 1, x + 1., 0., 0.);
    b.setPointPosition(first + 2, x + 1., 1., 0.);
    b.setPointPosition(first + 3, x, 1., 0.);
    const GeoOffset corners[4] = { first, first + 1, first + 2, first + 3 };

    return b.appendPrimitive(eGeoPrimitivePolygon, corners);
}

void
setTuple(GeoAttribute& attribute,
         std::size_t offset,
         std::initializer_list<float> values)
{
    attribute.setTuple<float>(offset, std::span<const float>(values.begin(), values.size()));
}

// A point uv over every point of b, from its position.
void
addPointUv(GeoDetailBuilder& b,
           std::size_t pointCount)
{
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassPoint, floatDesc("uv", 2));
    for (std::size_t p = 0; p < pointCount; ++p) {
        setTuple(uv, p, { float(p) * 0.125f, 1.f - float(p) * 0.0625f });
    }
}

// The cube, its faces split between /geo/a and /geo/b alternately, with uv of class uvClass.
GeoDetailConstPtr
makeCube(GeoAttribClassEnum uvClass)
{
    GeoDetailBuilder b;
    addCube(b);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    for (std::size_t f = 0; f < 6; ++f) {
        path.setString(f, (f % 2 == 0) ? "/geo/a" : "/geo/b");
    }
    GeoAttribute& uv = b.addAttribute(uvClass, floatDesc("uv", 2));
    const std::size_t count = (uvClass == eGeoAttribClassPoint) ? 8 : (uvClass == eGeoAttribClassVertex) ? 24
                                                                                                         : 6;
    for (std::size_t e = 0; e < count; ++e) {
        setTuple(uv, e, { float(e) * 0.03125f, 0.75f - float(e) * 0.015625f });
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

UsdStageRefPtr
convertedStage(const GeoDetailConstPtr& detail)
{
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("geo.usda");
    std::string err;
    EXPECT_TRUE(convert.author(layer, UsdTimeCode::Default(), &err)) << err;

    return UsdStage::Open(layer);
}

std::shared_ptr<const GeoPaintMeshSource>
create(const GeoDetailConstPtr& detail,
       const std::string& group,
       const TfToken& stName = kSt,
       const ScenePayload& cameraScene = ScenePayload())
{
    std::shared_ptr<const GeoPaintMeshSource> source;
    std::string err;
    EXPECT_TRUE(GeoPaintMeshSource::create(detail, group, cameraScene, 1., 24., stName, &source, &err)) << err;

    return source;
}

std::string
createError(const GeoDetailConstPtr& detail,
            const std::string& group)
{
    std::shared_ptr<const GeoPaintMeshSource> source;
    std::string err;
    EXPECT_FALSE(GeoPaintMeshSource::create(detail, group, ScenePayload(), 1., 24., kSt, &source, &err));

    return err;
}

std::shared_ptr<const SceneRaster::TriangulatedMesh>
target(const GeoPaintMeshSource& source,
       std::size_t i)
{
    std::shared_ptr<const SceneRaster::TriangulatedMesh> mesh;
    std::string err;
    EXPECT_TRUE(source.triangulate(i, &mesh, &err)) << err;

    return mesh;
}

void
expectSameMesh(const SceneRaster::TriangulatedMesh& expected,
               const SceneRaster::TriangulatedMesh& actual)
{
    EXPECT_EQ(expected.path, actual.path);
    EXPECT_EQ(expected.worldPoints, actual.worldPoints);
    EXPECT_EQ(expected.triangles, actual.triangles);
    EXPECT_EQ(expected.faceIndices, actual.faceIndices);
    EXPECT_EQ(expected.normals, actual.normals);
    EXPECT_EQ(expected.st, actual.st);
    EXPECT_EQ(expected.hasSt, actual.hasSt);
}

// A camera at the origin looking down -Z with a square 36 mm aperture behind a 50 mm lens.
ScenePayload
cameraScene()
{
    SdfLayerRefPtr layer = SceneOps::createNodeLayer("GeoPaintMeshSourceTest");
    UsdStageRefPtr stage = UsdStage::Open(layer);
    UsdGeomCamera camera = UsdGeomCamera::Define(stage, SdfPath("/Cam"));
    camera.CreateFocalLengthAttr().Set(50.f);
    camera.CreateHorizontalApertureAttr().Set(36.f);
    camera.CreateVerticalApertureAttr().Set(36.f);

    return SceneOps::appendLayer(ScenePayload(), layer, 0x5a17c0deULL);
}
} // anonymous namespace

TEST(GeoPaintMeshSourceTest, MatchesConvertedMesh)
{
    const GeoAttribClassEnum classes[] = { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive };
    for (GeoAttribClassEnum uvClass : classes) {
        SCOPED_TRACE(int(uvClass));
        const GeoDetailConstPtr detail = makeCube(uvClass);
        const UsdStageRefPtr stage = convertedStage(detail);
        ASSERT_TRUE(static_cast<bool>(stage));
        const std::shared_ptr<const GeoPaintMeshSource> source = create(detail, std::string());
        ASSERT_NE(source, nullptr);
        ASSERT_EQ(source->targets(), (std::vector<SdfPath> { SdfPath("/geo/a"), SdfPath("/geo/b") }));
        for (std::size_t i = 0; i < source->targets().size(); ++i) {
            SCOPED_TRACE(source->targets()[i].GetString());
            SceneRaster::TriangulatedMesh expected;
            std::string err;
            ASSERT_TRUE(SceneRaster::triangulateMesh(stage, source->targets()[i], kSt, UsdTimeCode::Default(), &expected, &err)) << err;
            const std::shared_ptr<const SceneRaster::TriangulatedMesh> actual = target(*source, i);
            ASSERT_NE(actual, nullptr);
            EXPECT_EQ(actual->triangles.size(), 6u);
            EXPECT_EQ(actual->hasSt, std::vector<std::uint8_t>(6, 1));
            expectSameMesh(expected, *actual);
        }
    }
}

TEST(GeoPaintMeshSourceTest, GroupSelectsPartitions)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    addQuad(b, 2.);
    addQuad(b, 4.);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    path.setString(0, "/geo/a");
    path.setString(1, "/geo/a");
    path.setString(2, "/geo/b");
    addPointUv(b, 12);
    b.addGroup(eGeoAttribClassPrimitive, "sel").add(GeoOffset(1));
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());

    const std::shared_ptr<const GeoPaintMeshSource> all = create(detail, std::string());
    ASSERT_NE(all, nullptr);
    EXPECT_EQ(all->targets(), (std::vector<SdfPath> { SdfPath("/geo/a"), SdfPath("/geo/b") }));

    const std::shared_ptr<const GeoPaintMeshSource> sel = create(detail, "sel");
    ASSERT_NE(sel, nullptr);
    ASSERT_EQ(sel->targets(), std::vector<SdfPath> { SdfPath("/geo/a") });
    const std::shared_ptr<const SceneRaster::TriangulatedMesh> mesh = target(*sel, 0);
    ASSERT_NE(mesh, nullptr);
    // Only the second face of /geo/a, numbered as in the whole prim.
    EXPECT_EQ(mesh->faceIndices, (std::vector<int> { 1, 1 }));
    EXPECT_NE(all->hash(), sel->hash());

    // Every polygon occludes, whatever the group selects; the view draws the selection.
    std::shared_ptr<const std::vector<SceneRaster::TriangulatedMesh>> occluders;
    std::string err;
    ASSERT_TRUE(sel->occluders(&occluders, &err)) << err;
    ASSERT_NE(occluders, nullptr);
    ASSERT_EQ(occluders->size(), 2u);
    EXPECT_EQ((*occluders)[0].triangles.size() + (*occluders)[1].triangles.size(), 6u);
    std::shared_ptr<const std::vector<SceneRaster::TriangulatedMesh>> view;
    ASSERT_TRUE(sel->viewMeshes(&view, &err)) << err;
    ASSERT_NE(view, nullptr);
    ASSERT_EQ(view->size(), 1u);
    EXPECT_EQ((*view)[0].faceIndices, (std::vector<int> { 1, 1 }));
}

TEST(GeoPaintMeshSourceTest, NonPolygonInSelectionFails)
{
    GeoDetailBuilder inner;
    addQuad(inner, 0.);
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());

    GeoDetailBuilder b;
    addQuad(b, 0.);
    const GeoOffset line = b.appendPoints(2);
    b.setPointPosition(line, 0., 0., 1.);
    b.setPointPosition(line + 1, 1., 0., 1.);
    const GeoOffset lineCorners[2] = { line, line + 1 };
    b.appendPrimitive(eGeoPrimitivePolyline, lineCorners);
    const GeoOffset pivot = b.appendPoints(1);
    geoAppendPackedGeometry(b, pivot, contained);
    addPointUv(b, 7);
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());

    EXPECT_EQ(createError(detail, std::string()), "2 selected primitives are not polygons (polyline, packed geometry)");
    EXPECT_EQ(createError(detail, "1"), "1 selected primitives are not polygons (polyline)");
    EXPECT_EQ(createError(detail, "2"), "1 selected primitives are not polygons (packed geometry)");
}

TEST(GeoPaintMeshSourceTest, NonPolygonOutsideSelectionIgnored)
{
    GeoDetailBuilder inner;
    addQuad(inner, 0.);
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());

    GeoDetailBuilder b;
    const GeoOffset quad = addQuad(b, 0.);
    const GeoOffset line = b.appendPoints(2);
    b.setPointPosition(line, 0., 0., 1.);
    b.setPointPosition(line + 1, 1., 0., 1.);
    const GeoOffset lineCorners[2] = { line, line + 1 };
    b.appendPrimitive(eGeoPrimitivePolyline, lineCorners);
    const GeoOffset pivot = b.appendPoints(1);
    geoAppendPackedGeometry(b, pivot, contained);
    addPointUv(b, 7);
    b.addGroup(eGeoAttribClassPrimitive, "polys").add(quad);
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());

    const std::shared_ptr<const GeoPaintMeshSource> source = create(detail, "polys");
    ASSERT_NE(source, nullptr);
    ASSERT_EQ(source->targets().size(), 1u);
    const std::shared_ptr<const SceneRaster::TriangulatedMesh> mesh = target(*source, 0);
    ASSERT_NE(mesh, nullptr);
    EXPECT_EQ(mesh->triangles.size(), 2u);

    // The polyline and the packed primitive hide nothing.
    std::shared_ptr<const std::vector<SceneRaster::TriangulatedMesh>> occluders;
    std::string err;
    ASSERT_TRUE(source->occluders(&occluders, &err)) << err;
    ASSERT_NE(occluders, nullptr);
    ASSERT_EQ(occluders->size(), 1u);
    EXPECT_EQ((*occluders)[0].triangles.size(), 2u);
}

TEST(GeoPaintMeshSourceTest, MissingUvNamesCount)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    addQuad(b, 2.);
    const GeoOffset third = addQuad(b, 4.);
    GeoElementGroup& two = b.addGroup(eGeoAttribClassPrimitive, "two");
    two.add(GeoOffset(0));
    two.add(third);
    const GeoDetailConstPtr bare = std::make_shared<const GeoDetail>(b.finish());
    EXPECT_EQ(createError(bare, std::string()), "3 selected polygons have no uv attribute: add one with GeoUVProject or GeoUVFlatten");
    EXPECT_EQ(createError(bare, "two"), "2 selected polygons have no uv attribute: add one with GeoUVProject or GeoUVFlatten");

    // Without st nothing needs a uv.
    const std::shared_ptr<const GeoPaintMeshSource> view = create(bare, std::string(), TfToken());
    ASSERT_NE(view, nullptr);
    EXPECT_TRUE(view->targets().empty());

    GeoDetailBuilder withDetailUv;
    addQuad(withDetailUv, 0.);
    setTuple(withDetailUv.addAttribute(eGeoAttribClassDetail, floatDesc("uv", 2)), 0, { 0.5f, 0.5f });
    const GeoDetailConstPtr detailUv = std::make_shared<const GeoDetail>(withDetailUv.finish());
    EXPECT_EQ(createError(detailUv, std::string()), "1 selected polygons have no uv attribute (uv is a detail attribute): add one with GeoUVProject or GeoUVFlatten");
}

TEST(GeoPaintMeshSourceTest, UvTuple3UsesFirstTwo)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    GeoAttribute& uv = b.addAttribute(eGeoAttribClassPoint, floatDesc("uv", 3));
    for (std::size_t p = 0; p < 4; ++p) {
        setTuple(uv, p, { float(p) * 0.25f, 0.5f + float(p) * 0.125f, 9.f });
    }
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());

    const std::shared_ptr<const GeoPaintMeshSource> source = create(detail, std::string());
    ASSERT_NE(source, nullptr);
    ASSERT_EQ(source->targets().size(), 1u);
    const std::shared_ptr<const SceneRaster::TriangulatedMesh> mesh = target(*source, 0);
    ASSERT_NE(mesh, nullptr);
    ASSERT_EQ(mesh->st.size(), mesh->triangles.size() * 3);
    for (std::size_t t = 0; t < mesh->triangles.size(); ++t) {
        for (int k = 0; k < 3; ++k) {
            // The quad's points are its first four, in order, so a point's index is its offset.
            const float p = float(mesh->triangles[t][k]);
            EXPECT_EQ(mesh->st[t * 3 + (std::size_t)k], GfVec2f(p * 0.25f, 0.5f + p * 0.125f));
        }
    }

    const UsdStageRefPtr stage = convertedStage(detail);
    ASSERT_TRUE(static_cast<bool>(stage));
    SceneRaster::TriangulatedMesh expected;
    std::string err;
    ASSERT_TRUE(SceneRaster::triangulateMesh(stage, source->targets()[0], kSt, UsdTimeCode::Default(), &expected, &err)) << err;
    expectSameMesh(expected, *mesh);
}

TEST(GeoPaintMeshSourceTest, CdInterpolatesByClass)
{
    const GeoAttribClassEnum classes[] = { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail };
    for (GeoAttribClassEnum cdClass : classes) {
        SCOPED_TRACE(int(cdClass));
        GeoDetailBuilder b;
        addQuad(b, 0.);
        addQuad(b, 2.);
        addPointUv(b, 8);
        GeoAttribute& cd = b.addAttribute(cdClass, floatDesc("Cd", 3));
        // Point and vertex Cd are the position of the point; primitive Cd names the primitive.
        switch (cdClass) {
        case eGeoAttribClassPoint:
        case eGeoAttribClassVertex:
            for (std::size_t q = 0; q < 2; ++q) {
                const float x = float(q) * 2.f;
                const float corners[4][2] = { { x, 0.f }, { x + 1.f, 0.f }, { x + 1.f, 1.f }, { x, 1.f } };
                for (std::size_t k = 0; k < 4; ++k) {
                    setTuple(cd, q * 4 + k, { corners[k][0], corners[k][1], 0.f });
                }
            }
            break;
        case eGeoAttribClassPrimitive:
            setTuple(cd, 0, { 1.f, 0.f, 0.f });
            setTuple(cd, 1, { 0.f, 1.f, 0.f });
            break;
        case eGeoAttribClassDetail:
            setTuple(cd, 0, { 0.25f, 0.5f, 0.75f });
            break;
        }
        const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());
        const std::shared_ptr<const GeoPaintMeshSource> source = create(detail, std::string());
        ASSERT_NE(source, nullptr);
        EXPECT_TRUE(source->hasCd());
        ASSERT_EQ(source->targets().size(), 1u);
        const std::shared_ptr<const SceneRaster::TriangulatedMesh> mesh = target(*source, 0);
        ASSERT_NE(mesh, nullptr);
        ASSERT_EQ(mesh->triangles.size(), 4u);
        const float weights[3] = { 0.5f, 0.25f, 0.25f };
        for (std::size_t t = 0; t < mesh->triangles.size(); ++t) {
            const GfVec3f base = source->cornerBase(0, t, weights);
            GfVec3f expected(0.f);
            switch (cdClass) {
            case eGeoAttribClassPoint:
            case eGeoAttribClassVertex:
                for (int k = 0; k < 3; ++k) {
                    expected += weights[k] * mesh->worldPoints[(std::size_t)mesh->triangles[t][k]];
                }
                break;
            case eGeoAttribClassPrimitive:
                expected = (mesh->faceIndices[t] == 0) ? GfVec3f(1.f, 0.f, 0.f) : GfVec3f(0.f, 1.f, 0.f);
                break;
            case eGeoAttribClassDetail:
                expected = GfVec3f(0.25f, 0.5f, 0.75f);
                break;
            }
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(base[c], expected[c], 1e-6f) << "triangle " << t << " component " << c;
            }
        }
    }

    GeoDetailBuilder b;
    addQuad(b, 0.);
    addPointUv(b, 4);
    const std::shared_ptr<const GeoPaintMeshSource> plain = create(std::make_shared<const GeoDetail>(b.finish()), std::string());
    ASSERT_NE(plain, nullptr);
    EXPECT_FALSE(plain->hasCd());
}

TEST(GeoPaintMeshSourceTest, CameraFromScene)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    addPointUv(b, 4);
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());

    SceneRaster::CameraArgs args;
    args.cameraPath = SdfPath("/Cam");
    args.width = 64;
    args.height = 64;

    const std::shared_ptr<const GeoPaintMeshSource> source = create(detail, std::string(), kSt, cameraScene());
    ASSERT_NE(source, nullptr);
    ASSERT_TRUE(static_cast<bool>(source->cameraStage()));
    GfFrustum frustum;
    std::string err;
    ASSERT_TRUE(source->resolveCamera(args, &frustum, &err)) << err;
    EXPECT_EQ(frustum.GetProjectionType(), GfFrustum::Perspective);
    EXPECT_NEAR(frustum.GetPosition()[2], 0., 1e-9);
    GfFrustum direct;
    ASSERT_TRUE(SceneRaster::cameraFrustum(source->cameraStage(), args, &direct, &err)) << err;
    EXPECT_EQ(frustum, direct);

    // Without a camera scene a named camera cannot be found, an explicit one still can.
    const std::shared_ptr<const GeoPaintMeshSource> noScene = create(detail, std::string());
    ASSERT_NE(noScene, nullptr);
    EXPECT_FALSE(static_cast<bool>(noScene->cameraStage()));
    err.clear();
    EXPECT_FALSE(noScene->resolveCamera(args, &frustum, &err));
    EXPECT_FALSE(err.empty());
    args.explicitCamera = SceneRaster::ExplicitCamera();
    err.clear();
    EXPECT_TRUE(noScene->resolveCamera(args, &frustum, &err)) << err;
}
