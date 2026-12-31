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
#include <array>
#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoBezier.h"
#include "Engine/Geo/GeoDict.h"
#include "Engine/Geo/GeoDictJson.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"

#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/modelAPI.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/points.h>
#include <pxr/usd/usdGeom/subset.h>

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {

const GeoOffset kQuad[] = { 0, 1, 2, 3 };

void
addQuad(GeoDetailBuilder& b,
        double x)
{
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
}

// Two quads at /geo/a and /geo/b with a point colour; the first quad is in the group "sel".
GeoDetailConstPtr
makeTwoPartitions()
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    addQuad(b, 5.);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    path.setString(0, "/geo/a");
    path.setString(1, "/geo/b");
    GeoAttributeDesc cdDesc;
    cdDesc.name = "Cd";
    cdDesc.storage = eGeoStorageFloat32;
    cdDesc.tupleSize = 3;
    cdDesc.typeInfo = eGeoTypeInfoColour;
    GeoAttribute& cd = b.addAttribute(eGeoAttribClassPoint, cdDesc);
    for (std::size_t p = 0; p < 8; ++p) {
        const float c[3] = { float(p) * 0.125f, 0.5f, 1.f - float(p) * 0.125f };
        cd.setTuple<float>(p, std::span<const float>(c, 3));
    }
    b.addGroup(eGeoAttribClassPrimitive, "sel").add(GeoOffset(0));

    return std::make_shared<const GeoDetail>(b.finish());
}

SdfLayerRefPtr
authored(const GeoUsdConvert& convert)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("geo.usda");
    std::string err;
    EXPECT_TRUE(convert.author(layer, UsdTimeCode::Default(), &err)) << err;

    return layer;
}

// The quad at the origin, packed once per matrix (USD row-vector convention).
GeoDetailConstPtr
makePacked(const std::vector<GfMatrix4d>& transforms)
{
    GeoDetailBuilder inner;
    addQuad(inner, 0.);
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());
    GeoDetailBuilder b;
    for (const GfMatrix4d& m : transforms) {
        const GeoOffset pivot = b.appendPoints(1);
        const GfVec3d t = m.ExtractTranslation();
        b.setPointPosition(pivot, t[0], t[1], t[2]);
        geoAppendPackedGeometry(b, pivot, contained, geoMatrixFromUsd(m));
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

void
expectMatrixNear(const GfMatrix4d& expected,
                 const GfMatrix4d& actual,
                 double tolerance)
{
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(expected[r][c], actual[r][c], tolerance) << "row " << r << " column " << c;
        }
    }
}

// Reading from USD records on every primitive the prim it came from, which changes what GeoToUSD
// authors and so stays in the content hash, and the transforms baked into it; the round trip is
// otherwise the identity.
GeoDetail
withoutUsdSource(const GeoDetail& detail)
{
    const GeoAttribute* source = detail.findAttribute(eGeoAttribClassPrimitive, kGeoUsdSourcePathAttr);
    EXPECT_TRUE(source != nullptr);
    for (GeoIndex p = 0; source && p < detail.primitiveCount(); ++p) {
        EXPECT_FALSE(source->getString(std::size_t(p)).empty()) << p;
    }
    GeoDetailBuilder b(detail);
    for (const char* recorded : { kGeoUsdSourcePathAttr, kGeoUsdRootPathAttr, kGeoUsdXformAttr, kGeoUsdRootXformAttr }) {
        b.removeAttribute(eGeoAttribClassPrimitive, recorded);
    }

    return b.finish();
}

GeoDictConstPtr
makeDict(std::int64_t id)
{
    const GeoDictConstPtr inner = GeoDict::make({ { "x", GeoDictValue(0.25) } });

    return GeoDict::make({ { "id", GeoDictValue(id) },
                           { "ratio", GeoDictValue(0.5) },
                           { "name", GeoDictValue(std::string("n") + std::to_string(id)) },
                           { "ids", GeoDictValue(std::vector<std::int64_t> { id, id + 1 }) },
                           { "weights", GeoDictValue(std::vector<double> { 0.5, 1.5 }) },
                           { "tags", GeoDictValue(std::vector<std::string> { "a", "b" }) },
                           { "inner", GeoDictValue(inner) },
                           { "list", GeoDictValue(std::vector<GeoDictConstPtr> { inner, GeoDict::emptyDict() }) } });
}

GeoAttribute&
addDictAttribute(GeoDetailBuilder& b,
                 GeoAttribClassEnum cls,
                 const char* name)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = eGeoStorageDict;

    return b.addAttribute(cls, desc);
}

// Two quads at /geo/a with a detail dict and a point dict, and the primitive dict "kind" and
// the vertex dict "corner" varying from one quad to the other. With @p splitPaths the quads are
// at /geo/a and /geo/b, so each is alone in its partition.
GeoDetailConstPtr
makeDictDetail(bool splitPaths)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    addQuad(b, 5.);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    path.setString(0, "/geo/a");
    path.setString(1, splitPaths ? "/geo/b" : "/geo/a");
    addDictAttribute(b, eGeoAttribClassDetail, "info").setDict(0, makeDict(7));
    GeoAttribute& kind = addDictAttribute(b, eGeoAttribClassPrimitive, "kind");
    kind.setDict(0, makeDict(1));
    kind.setDict(1, makeDict(2));
    GeoAttribute& pointDict = addDictAttribute(b, eGeoAttribClassPoint, "pd");
    GeoAttribute& cornerDict = addDictAttribute(b, eGeoAttribClassVertex, "corner");
    for (std::size_t i = 0; i < 8; ++i) {
        pointDict.setDict(i, makeDict(std::int64_t(10 + i % 3)));
        cornerDict.setDict(i, makeDict(std::int64_t(20 + i % 4)));
    }
    GeoAttributeDesc labelDesc;
    labelDesc.name = "label";
    labelDesc.storage = eGeoStorageString;
    GeoAttribute& label = b.addAttribute(eGeoAttribClassPoint, labelDesc);
    for (std::size_t i = 0; i < 8; ++i) {
        label.setString(i, "{}");
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

} // namespace

TEST(GeoUsdConvert, DetailAndUniformPrimitiveDictsBecomeCustomData)
{
    const GeoUsdConvert convert(makeDictDetail(true), GeoUsdConvertOptions());
    ASSERT_EQ(convert.partitionCount(), 2u);
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));

    const std::int64_t expectedKind[] = { 1, 2 };
    int index = 0;
    for (const char* name : { "/geo/a", "/geo/b" }) {
        const UsdPrim prim = stage->GetPrimAtPath(SdfPath(name));
        ASSERT_TRUE(static_cast<bool>(prim)) << name;
        EXPECT_EQ(7, prim.GetCustomDataByKey(TfToken("info:id")).GetWithDefault<std::int64_t>(-1)) << name;
        EXPECT_EQ(0.5, prim.GetCustomDataByKey(TfToken("info:ratio")).GetWithDefault<double>(-1.)) << name;
        EXPECT_EQ(std::string("n7"), prim.GetCustomDataByKey(TfToken("info:name")).GetWithDefault<std::string>()) << name;
        EXPECT_EQ(VtArray<std::int64_t>({ 7, 8 }), prim.GetCustomDataByKey(TfToken("info:ids")).GetWithDefault<VtArray<std::int64_t>>()) << name;
        EXPECT_EQ(VtArray<double>({ 0.5, 1.5 }), prim.GetCustomDataByKey(TfToken("info:weights")).GetWithDefault<VtArray<double>>()) << name;
        EXPECT_EQ(VtStringArray({ "a", "b" }), prim.GetCustomDataByKey(TfToken("info:tags")).GetWithDefault<VtStringArray>()) << name;
        EXPECT_EQ(0.25, prim.GetCustomDataByKey(TfToken("info:inner:x")).GetWithDefault<double>(-1.)) << name;
        EXPECT_TRUE(prim.GetCustomDataByKey(TfToken("info:list")).IsHolding<VtDictionary>()) << name;
        EXPECT_EQ(expectedKind[index], prim.GetCustomDataByKey(TfToken("kind:id")).GetWithDefault<std::int64_t>(-1)) << name;
        EXPECT_EQ(VtStringArray({ "info" }), prim.GetCustomDataByKey(TfToken("natron:dictKeys:detail")).GetWithDefault<VtStringArray>()) << name;
        EXPECT_EQ(VtStringArray({ "kind" }), prim.GetCustomDataByKey(TfToken("natron:dictKeys:primitive")).GetWithDefault<VtStringArray>()) << name;
        EXPECT_FALSE(prim.HasProperty(TfToken("primvars:info"))) << name;
        EXPECT_FALSE(prim.HasProperty(TfToken("primvars:kind"))) << name;
        ++index;
    }
}

TEST(GeoUsdConvert, VaryingDictsBecomeTaggedJsonPrimvars)
{
    const GeoDetailConstPtr detail = makeDictDetail(false);
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    ASSERT_EQ(convert.partitionCount(), 1u);
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    const UsdPrim prim = stage->GetPrimAtPath(SdfPath("/geo/a"));
    ASSERT_TRUE(static_cast<bool>(prim));
    const UsdGeomPrimvarsAPI primvars(prim);

    const struct {
        const char* name;
        GeoAttribClassEnum cls;
        TfToken interpolation;
        std::size_t count;
    } expected[] = {
        { "kind", eGeoAttribClassPrimitive, UsdGeomTokens->uniform, 2 },
        { "pd", eGeoAttribClassPoint, UsdGeomTokens->vertex, 8 },
        { "corner", eGeoAttribClassVertex, UsdGeomTokens->faceVarying, 8 },
    };
    for (const auto& e : expected) {
        const UsdGeomPrimvar pv = primvars.GetPrimvar(TfToken(e.name));
        ASSERT_TRUE(static_cast<bool>(pv)) << e.name;
        EXPECT_EQ(SdfValueTypeNames->StringArray, pv.GetTypeName()) << e.name;
        EXPECT_EQ(e.interpolation, pv.GetInterpolation()) << e.name;
        EXPECT_TRUE(pv.GetAttr().GetCustomDataByKey(TfToken("natron:dict")).GetWithDefault<bool>(false)) << e.name;
        VtStringArray json;
        ASSERT_TRUE(pv.Get(&json)) << e.name;
        ASSERT_EQ(e.count, json.size()) << e.name;
        const GeoAttribute* a = detail->findAttribute(e.cls, e.name);
        ASSERT_TRUE(a != nullptr) << e.name;
        for (std::size_t i = 0; i < json.size(); ++i) {
            EXPECT_EQ(geoDictToJson(*a->getDict(i)), json[i]) << e.name << " " << i;
        }
        EXPECT_FALSE(prim.GetCustomData().count(e.name)) << e.name;
    }
    EXPECT_EQ(VtStringArray({ "info" }), prim.GetCustomDataByKey(TfToken("natron:dictKeys:detail")).GetWithDefault<VtStringArray>());
    EXPECT_FALSE(prim.GetCustomDataByKey(TfToken("natron:dictKeys:primitive")).IsHolding<VtStringArray>());

    const UsdGeomPrimvar label = primvars.GetPrimvar(TfToken("label"));
    ASSERT_TRUE(static_cast<bool>(label));
    EXPECT_FALSE(label.GetAttr().GetCustomDataByKey(TfToken("natron:dict")).GetWithDefault<bool>(false));
}

TEST(GeoUsdConvert, PathPartitionsBecomeMeshes)
{
    const GeoDetailConstPtr detail = makeTwoPartitions();
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    ASSERT_EQ(convert.partitionCount(), 2u);
    const SdfLayerRefPtr layer = authored(convert);
    const UsdStageRefPtr stage = UsdStage::Open(layer);
    ASSERT_TRUE(static_cast<bool>(stage));

    for (const char* name : { "/geo/a", "/geo/b" }) {
        const UsdGeomMesh mesh(stage->GetPrimAtPath(SdfPath(name)));
        ASSERT_TRUE(static_cast<bool>(mesh)) << name;
        VtVec3fArray points;
        ASSERT_TRUE(mesh.GetPointsAttr().Get(&points));
        ASSERT_EQ(points.size(), 4u);
        const float x = std::string(name) == "/geo/a" ? 0.f : 5.f;
        EXPECT_EQ(points[0], GfVec3f(x, 0.f, 0.f));
        EXPECT_EQ(points[2], GfVec3f(x + 1.f, 1.f, 0.f));
        VtIntArray counts;
        VtIntArray indices;
        mesh.GetFaceVertexCountsAttr().Get(&counts);
        mesh.GetFaceVertexIndicesAttr().Get(&indices);
        EXPECT_EQ(counts, VtIntArray({ 4 }));
        EXPECT_EQ(indices, VtIntArray({ 0, 1, 2, 3 }));

        const UsdGeomPrimvar colour = UsdGeomPrimvarsAPI(mesh.GetPrim()).GetPrimvar(TfToken("displayColor"));
        ASSERT_TRUE(colour.HasAuthoredValue()) << name;
        EXPECT_EQ(colour.GetInterpolation(), UsdGeomTokens->vertex);
        VtVec3fArray colours;
        colour.Get(&colours);
        EXPECT_EQ(colours.size(), 4u);
    }

    const UsdGeomSubset subset(stage->GetPrimAtPath(SdfPath("/geo/a/sel")));
    ASSERT_TRUE(static_cast<bool>(subset));
    VtIntArray members;
    subset.GetIndicesAttr().Get(&members);
    EXPECT_EQ(members, VtIntArray({ 0 }));
    TfToken elementType;
    subset.GetElementTypeAttr().Get(&elementType);
    EXPECT_EQ(elementType, UsdGeomTokens->face);
    EXPECT_FALSE(static_cast<bool>(stage->GetPrimAtPath(SdfPath("/geo/b/sel"))));
}

TEST(GeoUsdConvert, RoundTripKeepsContentHash)
{
    const GeoDetailConstPtr detail = makeTwoPartitions();
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    const SdfLayerRefPtr layer = authored(convert);
    const UsdStageRefPtr stage = UsdStage::Open(layer);
    ASSERT_TRUE(static_cast<bool>(stage));

    GeoDetailBuilder b;
    std::vector<std::string> warnings;
    for (const char* name : { "/geo/a", "/geo/b" }) {
        std::string err;
        ASSERT_TRUE(geoUsdReadPrim(stage->GetPrimAtPath(SdfPath(name)), UsdTimeCode::Default(), nullptr, b, &warnings, &err)) << err;
    }
    const GeoDetail back = b.finish();
    EXPECT_TRUE(warnings.empty()) << warnings.front();
    EXPECT_EQ(back.primitiveCount(), detail->primitiveCount());
    EXPECT_EQ(back.pointCount(), detail->pointCount());
    EXPECT_EQ(withoutUsdSource(back).contentHash(), detail->contentHash());
}

TEST(GeoUsdConvert, FieldQueryEqualsAuthoredLayer)
{
    const GeoUsdConvert convert(makeTwoPartitions(), GeoUsdConvertOptions());
    const SdfLayerRefPtr layer = authored(convert);
    std::size_t specs = 0;
    convert.visitSpecs([&](const SdfPath& path) {
        if (path == SdfPath::AbsoluteRootPath()) {
            return true;
        }
        ++specs;
        EXPECT_EQ(layer->GetSpecType(path), convert.specType(path)) << path.GetString();
        std::vector<TfToken> ours = convert.fieldNames(path);
        std::vector<TfToken> theirs = layer->ListFields(path);
        std::sort(ours.begin(), ours.end());
        std::sort(theirs.begin(), theirs.end());
        EXPECT_EQ(ours, theirs) << path.GetString();
        for (const TfToken& name : ours) {
            VtValue value;
            EXPECT_TRUE(convert.field(path, name, &value));
            EXPECT_EQ(value, layer->GetField(path, name)) << path.GetString() << "." << name.GetString();
        }

        return true;
    });
    EXPECT_GT(specs, 10u);
}

TEST(GeoUsdConvert, NoPathFallsBackToPerTypePrims)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    const GeoOffset line = b.appendPoints(3);
    for (int i = 0; i < 3; ++i) {
        b.setPointPosition(line + i, double(i), 2., 0.);
    }
    const GeoOffset linePoints[] = { line, line + 1, line + 2 };
    b.appendPrimitive(eGeoPrimitivePolyline, linePoints);
    const GeoOffset loose = b.appendPoints(2);
    b.setPointPosition(loose, 0., 0., 4.);
    b.setPointPosition(loose + 1, 1., 0., 4.);
    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), GeoUsdConvertOptions());

    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(static_cast<bool>(UsdGeomMesh(stage->GetPrimAtPath(SdfPath("/geo/mesh_0")))));
    const UsdGeomBasisCurves curves(stage->GetPrimAtPath(SdfPath("/geo/curves_0")));
    ASSERT_TRUE(static_cast<bool>(curves));
    VtIntArray counts;
    curves.GetCurveVertexCountsAttr().Get(&counts);
    EXPECT_EQ(counts, VtIntArray({ 3 }));
    const UsdGeomPoints points(stage->GetPrimAtPath(SdfPath("/geo/points_0")));
    ASSERT_TRUE(static_cast<bool>(points));
    VtVec3fArray positions;
    points.GetPointsAttr().Get(&positions);
    EXPECT_EQ(positions.size(), 2u);
}

TEST(GeoUsdConvert, AReflectedInstanceKeepsItsHandedness)
{
    GfMatrix4d mirrored(1.);
    mirrored.SetScale(GfVec3d(-1., 2., 1.));
    mirrored.SetTranslateOnly(GfVec3d(3., 0., 0.));
    GfMatrix4d mirroredRotated = GfMatrix4d(1.).SetScale(GfVec3d(1., 1., -0.5)) * GfMatrix4d(1.).SetRotate(GfRotation(GfVec3d(0., 1., 0.), 30.));
    mirroredRotated.SetTranslateOnly(GfVec3d(0., 4., 0.));
    const std::vector<GfMatrix4d> transforms { mirrored, mirroredRotated };
    const GeoUsdConvert convert(makePacked(transforms), GeoUsdConvertOptions());
    EXPECT_TRUE(convert.shearedInstances().empty());

    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    const UsdGeomPointInstancer instancer(stage->GetPrimAtPath(SdfPath("/geo/instancer_0")));
    ASSERT_TRUE(static_cast<bool>(instancer));
    VtArray<GfMatrix4d> computed;
    ASSERT_TRUE(instancer.ComputeInstanceTransformsAtTime(&computed, UsdTimeCode::Default(), UsdTimeCode::Default()));
    ASSERT_EQ(transforms.size(), computed.size());
    for (std::size_t i = 0; i < transforms.size(); ++i) {
        SCOPED_TRACE(i);
        EXPECT_LT(computed[i].GetDeterminant3(), 0.);
        // Orientations are half-precision quaternions.
        expectMatrixNear(transforms[i], computed[i], 2e-3);
    }
}

TEST(GeoUsdConvert, ShearedPackedGeometryBecomesNativeInstances)
{
    GfMatrix4d sheared(1.);
    sheared.SetRow(1, GfVec4d(0.5, 1., 0., 0.));
    sheared.SetTranslateOnly(GfVec3d(2., 0., 1.));
    const GeoUsdConvert convert(makePacked({ GfMatrix4d(1.), sheared }), GeoUsdConvertOptions());
    ASSERT_EQ(1u, convert.shearedInstances().size());
    EXPECT_EQ(SdfPath("/geo/instances_0"), convert.shearedInstances().front());

    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(SdfPath("/geo/instancer_0")).IsValid());
    const UsdPrim container = stage->GetPrimAtPath(SdfPath("/geo/instances_0"));
    ASSERT_TRUE(container.IsValid());
    std::vector<GfMatrix4d> worlds;
    for (const UsdPrim& child : container.GetChildren()) {
        if (child.IsInstance()) {
            worlds.push_back(UsdGeomXformable(child).ComputeLocalToWorldTransform(UsdTimeCode::Default()));
        }
    }
    ASSERT_EQ(2u, worlds.size());
    expectMatrixNear(GfMatrix4d(1.), worlds[0], 1e-9);
    expectMatrixNear(sheared, worlds[1], 1e-9);
}

namespace {

// @p packed with a viewport display per packed primitive, in primitive order.
GeoDetailConstPtr
withViewportLod(const GeoDetailConstPtr& packed,
                const std::vector<std::string>& lods)
{
    GeoDetailBuilder b(*packed);
    GeoAttribute& lod = b.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { kGeoViewportLodAttr, eGeoStorageString, 1, eGeoTypeInfoNone, false });
    std::size_t i = 0;
    b.detail().primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        lod.setString((std::size_t)primitive, lods[i++]);
    });

    return std::make_shared<const GeoDetail>(b.finish());
}

void
expectViewportLod(const UsdStageRefPtr& stage,
                  const char* path,
                  const TfToken& drawMode,
                  const std::string& lod)
{
    SCOPED_TRACE(path);
    const UsdPrim prim = stage->GetPrimAtPath(SdfPath(path));
    ASSERT_TRUE(prim.IsValid());
    EXPECT_TRUE(prim.HasAPI<UsdGeomModelAPI>());
    const UsdGeomModelAPI model(prim);
    TfToken mode;
    ASSERT_TRUE(model.GetModelDrawModeAttr().Get(&mode));
    EXPECT_EQ(drawMode, mode);
    bool apply = false;
    ASSERT_TRUE(model.GetModelApplyDrawModeAttr().Get(&apply));
    EXPECT_TRUE(apply);
    std::string value;
    ASSERT_TRUE(prim.GetAttribute(TfToken(std::string("primvars:") + kGeoViewportLodAttr)).Get(&value));
    EXPECT_EQ(lod, value);
}

} // namespace

TEST(GeoUsdConvert, NativeInstancesCarryTheirViewportDisplay)
{
    GfMatrix4d sheared(1.);
    sheared.SetRow(1, GfVec4d(0.5, 1., 0., 0.));
    const GeoUsdConvert convert(withViewportLod(makePacked({ GfMatrix4d(1.), sheared }), { "box", "hidden" }), GeoUsdConvertOptions());
    ASSERT_EQ(1u, convert.shearedInstances().size());

    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    expectViewportLod(stage, "/geo/instances_0/instance_0", UsdGeomTokens->bounds, "box");
    expectViewportLod(stage, "/geo/instances_0/instance_1", UsdGeomTokens->default_, "hidden");
}

TEST(GeoUsdConvert, EveryDisplayAsValueReadsBackAsDrawModePlusPrimvar)
{
    const struct {
        const char* lod;
        const TfToken& drawMode;
    } cases[] = {
        { "full", UsdGeomTokens->default_ },
        { "points", UsdGeomTokens->default_ },
        { "box", UsdGeomTokens->bounds },
        { "centroid", UsdGeomTokens->origin },
        { "hidden", UsdGeomTokens->default_ },
    };
    GfMatrix4d sheared(1.);
    sheared.SetRow(1, GfVec4d(0.5, 1., 0., 0.));
    for (const auto& c : cases) {
        SCOPED_TRACE(c.lod);
        const GeoUsdConvert convert(withViewportLod(makePacked({ GfMatrix4d(1.), sheared }), { c.lod, c.lod }), GeoUsdConvertOptions());
        const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
        ASSERT_TRUE(static_cast<bool>(stage));
        expectViewportLod(stage, "/geo/instances_0/instance_0", c.drawMode, c.lod);
        expectViewportLod(stage, "/geo/instances_0/instance_1", c.drawMode, c.lod);
    }
}

TEST(GeoUsdConvert, InstancerPrototypesTakeTheFirstInstanceViewportDisplay)
{
    GfMatrix4d moved(1.);
    moved.SetTranslateOnly(GfVec3d(3., 0., 0.));
    const GeoUsdConvert convert(withViewportLod(makePacked({ GfMatrix4d(1.), moved }), { "centroid", "box" }), GeoUsdConvertOptions());
    EXPECT_TRUE(convert.shearedInstances().empty());

    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    ASSERT_TRUE(stage->GetPrimAtPath(SdfPath("/geo/instancer_0")).IsValid());
    expectViewportLod(stage, "/geo/instancer_0/Prototypes/proto_0", UsdGeomTokens->origin, "centroid");
}

namespace {

// Two loose points; pscale is added in the storage asked for, or left out when @p storage is nullptr.
VtFloatArray
pointWidths(const GeoStorageEnum* storage,
            double pscaleValue,
            double defaultWidth)
{
    GeoDetailBuilder b;
    const GeoOffset loose = b.appendPoints(2);
    b.setPointPosition(loose, 0., 0., 0.);
    b.setPointPosition(loose + 1, 1., 0., 0.);
    if (storage) {
        GeoAttributeDesc desc;
        desc.name = "pscale";
        desc.storage = *storage;
        GeoAttribute& pscale = b.addAttribute(eGeoAttribClassPoint, desc);
        if (*storage == eGeoStorageFloat64) {
            pscale.set<double>(0, pscaleValue);
            pscale.set<double>(1, pscaleValue * 2.);
        } else {
            pscale.set<float>(0, float(pscaleValue));
            pscale.set<float>(1, float(pscaleValue * 2.));
        }
    }
    GeoUsdConvertOptions options;
    options.defaultPointWidth = defaultWidth;
    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), options);
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    VtFloatArray widths;
    if (stage) {
        const UsdGeomPoints points(stage->GetPrimAtPath(SdfPath("/geo/points_0")));
        EXPECT_TRUE(points.GetWidthsAttr().Get(&widths));
    }

    return widths;
}

} // anonymous namespace

TEST(GeoUsdConvert, Float32PscaleBecomesWidths)
{
    const GeoStorageEnum storage = eGeoStorageFloat32;
    EXPECT_EQ(VtFloatArray({ 1.f, 2.f }), pointWidths(&storage, 0.5, 0.01));
}

TEST(GeoUsdConvert, Float64PscaleBecomesWidths)
{
    const GeoStorageEnum storage = eGeoStorageFloat64;
    EXPECT_EQ(VtFloatArray({ 1.f, 2.f }), pointWidths(&storage, 0.5, 0.01));
}

TEST(GeoUsdConvert, MissingPscaleUsesTheDefaultPointWidth)
{
    EXPECT_EQ(VtFloatArray({ 0.03f }), pointWidths(nullptr, 0., 0.03));
    EXPECT_EQ(VtFloatArray({ 0.01f }), pointWidths(nullptr, 0., GeoUsdConvertOptions().defaultPointWidth));
}

TEST(GeoUsdConvert, PointsExtentMatchesUsdComputeExtentWithWidths)
{
    GeoDetailBuilder b;
    const GeoOffset loose = b.appendPoints(2);
    b.setPointPosition(loose, 0., 0., 0.);
    b.setPointPosition(loose + 1, 1., 2., 3.);
    GeoAttributeDesc desc;
    desc.name = "pscale";
    desc.storage = eGeoStorageFloat32;
    GeoAttribute& pscale = b.addAttribute(eGeoAttribClassPoint, desc);
    pscale.set<float>(0, 0.25f);
    pscale.set<float>(1, 0.5f);
    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), GeoUsdConvertOptions());
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    const UsdGeomPoints points(stage->GetPrimAtPath(SdfPath("/geo/points_0")));
    VtVec3fArray positions;
    VtFloatArray widths;
    VtVec3fArray extent;
    EXPECT_TRUE(points.GetPointsAttr().Get(&positions));
    EXPECT_TRUE(points.GetWidthsAttr().Get(&widths));
    EXPECT_TRUE(points.GetExtentAttr().Get(&extent));
    ASSERT_EQ(size_t(2), extent.size());
    VtVec3fArray expected;
    EXPECT_TRUE(UsdGeomPoints::ComputeExtent(positions, widths, &expected));
    ASSERT_EQ(size_t(2), expected.size());
    for (int c = 0; c < 3; ++c) {
        EXPECT_FLOAT_EQ(expected[0][c], extent[0][c]);
        EXPECT_FLOAT_EQ(expected[1][c], extent[1][c]);
    }
    EXPECT_FLOAT_EQ(positions[0][0] - 0.25f, extent[0][0]);
    EXPECT_FLOAT_EQ(positions[1][0] + 0.5f, extent[1][0]);
    EXPECT_FLOAT_EQ(positions[1][2] + 0.5f, extent[1][2]);
}

TEST(GeoUsdConvert, PointsExtentWithMissingPscaleUsesDefaultWidth)
{
    GeoDetailBuilder b;
    const GeoOffset loose = b.appendPoints(2);
    b.setPointPosition(loose, 0., 0., 0.);
    b.setPointPosition(loose + 1, 1., 2., 3.);
    GeoUsdConvertOptions options;
    options.defaultPointWidth = 0.5;
    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), options);
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    const UsdGeomPoints points(stage->GetPrimAtPath(SdfPath("/geo/points_0")));
    VtVec3fArray positions;
    VtVec3fArray extent;
    EXPECT_TRUE(points.GetPointsAttr().Get(&positions));
    EXPECT_TRUE(points.GetExtentAttr().Get(&extent));
    ASSERT_EQ(size_t(2), extent.size());
    VtVec3fArray expected;
    EXPECT_TRUE(UsdGeomPoints::ComputeExtent(positions, VtFloatArray(positions.size(), 0.5f), &expected));
    ASSERT_EQ(size_t(2), expected.size());
    for (int c = 0; c < 3; ++c) {
        EXPECT_FLOAT_EQ(expected[0][c], extent[0][c]);
        EXPECT_FLOAT_EQ(expected[1][c], extent[1][c]);
    }
    EXPECT_FLOAT_EQ(positions[0][0] - 0.25f, extent[0][0]);
    EXPECT_FLOAT_EQ(positions[1][0] + 0.25f, extent[1][0]);
}

TEST(GeoUsdConvert, InternalDetailAttributesAreNotExported)
{
    GeoDetailBuilder b;
    const GeoOffset loose = b.appendPoints(1);
    b.setPointPosition(loose, 0., 0., 0.);
    GeoAttributeDesc desc;
    desc.name = "__internal";
    desc.storage = eGeoStorageInt32;
    GeoAttribute& internal = b.addAttribute(eGeoAttribClassDetail, desc);
    internal.set<std::int32_t>(0, 5);
    desc.name = "visible";
    GeoAttribute& visible = b.addAttribute(eGeoAttribClassDetail, desc);
    visible.set<std::int32_t>(0, 6);
    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), GeoUsdConvertOptions());
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    const UsdPrim prim = stage->GetPrimAtPath(SdfPath("/geo/points_0"));
    ASSERT_TRUE(static_cast<bool>(prim));
    EXPECT_FALSE(prim.HasProperty(TfToken("primvars:__internal")));
    EXPECT_TRUE(prim.HasProperty(TfToken("primvars:visible")));
}

namespace {

// One Bezier curve of the given order per path, each over its own run of points.
GeoDetailConstPtr
makeBezierCurves(std::int32_t order,
                 const std::vector<std::pair<std::string, bool>>& curves,
                 std::int32_t vertexCount)
{
    GeoDetailBuilder b;
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    std::vector<std::string> paths;
    for (std::size_t c = 0; c < curves.size(); ++c) {
        const GeoOffset first = b.appendPoints(GeoIndex(vertexCount));
        std::vector<GeoOffset> corners;
        for (std::int32_t i = 0; i < vertexCount; ++i) {
            b.setPointPosition(first + i, double(c) * 10. + double(i), double(i % 3), double(c));
            corners.push_back(first + i);
        }
        const std::int32_t counts[] = { vertexCount };
        b.appendBezierCurves(order, curves[c].second, counts, corners);
        paths.push_back(curves[c].first);
    }
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    for (std::size_t c = 0; c < paths.size(); ++c) {
        path.setString(c, paths[c]);
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

GeoDetail
readBack(const GeoDetailConstPtr& detail,
         const std::vector<std::string>& primPaths,
         std::vector<std::string>* warnings)
{
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    const SdfLayerRefPtr layer = authored(convert);
    if (warnings) {
        *warnings = convert.warnings();
    }
    const UsdStageRefPtr stage = UsdStage::Open(layer);
    GeoDetailBuilder b;
    for (const std::string& name : primPaths) {
        std::string err;
        EXPECT_TRUE(geoUsdReadPrim(stage->GetPrimAtPath(SdfPath(name)), UsdTimeCode::Default(), nullptr, b, nullptr, &err)) << err;
    }

    return b.finish();
}

// Points at (0,0,0) and (1,0,0) with a float pscale of 0.25 and 0.5.
GeoDetailConstPtr
makePscalePoints()
{
    GeoDetailBuilder b;
    const GeoOffset loose = b.appendPoints(2);
    b.setPointPosition(loose, 0., 0., 0.);
    b.setPointPosition(loose + 1, 1., 0., 0.);
    GeoAttributeDesc desc;
    desc.name = "pscale";
    desc.storage = eGeoStorageFloat32;
    GeoAttribute& pscale = b.addAttribute(eGeoAttribClassPoint, desc);
    pscale.set<float>(0, 0.25f);
    pscale.set<float>(1, 0.5f);

    return std::make_shared<const GeoDetail>(b.finish());
}
} // anonymous namespace

TEST(GeoUsdConvert, PscaleIsARadiusAndWidthsAreDiameters)
{
    const GeoDetailConstPtr detail = makePscalePoints();
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    VtFloatArray widths;
    EXPECT_TRUE(UsdGeomPoints(stage->GetPrimAtPath(SdfPath("/geo/points_0"))).GetWidthsAttr().Get(&widths));
    EXPECT_EQ(VtFloatArray({ 0.5f, 1.f }), widths);

    const GeoDetail back = readBack(detail, { "/geo/points_0" }, nullptr);
    const GeoAttribute* pscale = back.findAttribute(eGeoAttribClassPoint, "pscale");
    ASSERT_TRUE(pscale != nullptr);
    std::multiset<float> radii;
    for (std::size_t off : geoLiveOffsets(back.pointMap())) {
        float value = 0.f;
        pscale->getTuple<float>(off, std::span<float>(&value, 1));
        radii.insert(value);
    }
    EXPECT_EQ(std::multiset<float>({ 0.25f, 0.5f }), radii);
}

TEST(GeoUsdConvert, CurveExtentReachesHalfTheWidestWidth)
{
    GeoDetailBuilder b;
    const GeoOffset line = b.appendPoints(3);
    for (int i = 0; i < 3; ++i) {
        b.setPointPosition(line + i, double(i), 2., 0.);
    }
    const GeoOffset linePoints[] = { line, line + 1, line + 2 };
    b.appendPrimitive(eGeoPrimitivePolyline, linePoints);
    GeoAttributeDesc desc;
    desc.name = "pscale";
    desc.storage = eGeoStorageFloat32;
    GeoAttribute& pscale = b.addAttribute(eGeoAttribClassPoint, desc);
    pscale.set<float>(0, 0.25f);
    pscale.set<float>(1, 0.5f);
    pscale.set<float>(2, 0.125f);
    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), GeoUsdConvertOptions());
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    VtVec3fArray extent;
    EXPECT_TRUE(UsdGeomBasisCurves(stage->GetPrimAtPath(SdfPath("/geo/curves_0"))).GetExtentAttr().Get(&extent));
    ASSERT_EQ(extent.size(), std::size_t(2));
    EXPECT_EQ(GfVec3f(-0.5f, 1.5f, -0.5f), extent[0]);
    EXPECT_EQ(GfVec3f(2.5f, 2.5f, 0.5f), extent[1]);
}

TEST(GeoUsdConvert, DoubleWidthsImportAsHalfPscale)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("double.usda");
    ASSERT_TRUE(layer->ImportFromString("#usda 1.0\n"
                                        "def Points \"p\"\n"
                                        "{\n"
                                        "    point3f[] points = [(0, 0, 0), (1, 0, 0)]\n"
                                        "    double[] widths = [0.5, 2] (interpolation = \"vertex\")\n"
                                        "}\n"));
    const UsdStageRefPtr stage = UsdStage::Open(layer);
    ASSERT_TRUE(static_cast<bool>(stage));
    GeoDetailBuilder b;
    std::string err;
    ASSERT_TRUE(geoUsdReadPrim(stage->GetPrimAtPath(SdfPath("/p")), UsdTimeCode::Default(), nullptr, b, nullptr, &err)) << err;
    const GeoDetail back = b.finish();
    const GeoAttribute* pscale = back.findAttribute(eGeoAttribClassPoint, "pscale");
    ASSERT_TRUE(pscale != nullptr);
    std::multiset<double> radii;
    for (std::size_t off : geoLiveOffsets(back.pointMap())) {
        double value = 0.;
        if (pscale->storage() == eGeoStorageFloat64) {
            pscale->getTuple<double>(off, std::span<double>(&value, 1));
        } else {
            float f = 0.f;
            pscale->getTuple<float>(off, std::span<float>(&f, 1));
            value = f;
        }
        radii.insert(value);
    }
    EXPECT_EQ(std::multiset<double>({ 0.25, 1. }), radii);
}

TEST(GeoUsdConvert, CubicBezierCurvesBecomeBezierBasisCurves)
{
    const GeoDetailConstPtr detail = makeBezierCurves(4, { { "/geo/open", false } }, 7);
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    const UsdGeomBasisCurves curves(stage->GetPrimAtPath(SdfPath("/geo/open")));
    ASSERT_TRUE(static_cast<bool>(curves));
    TfToken type;
    TfToken basis;
    TfToken wrap;
    curves.GetTypeAttr().Get(&type);
    curves.GetBasisAttr().Get(&basis);
    curves.GetWrapAttr().Get(&wrap);
    EXPECT_EQ(UsdGeomTokens->cubic, type);
    EXPECT_EQ(UsdGeomTokens->bezier, basis);
    EXPECT_EQ(UsdGeomTokens->nonperiodic, wrap);
}

TEST(GeoUsdConvert, OpenAndClosedBezierCurvesRoundTrip)
{
    GeoDetailBuilder b;
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    const GeoOffset openFirst = b.appendPoints(7);
    const GeoOffset closedFirst = b.appendPoints(6);
    std::vector<GeoOffset> openCorners;
    std::vector<GeoOffset> closedCorners;
    for (int i = 0; i < 7; ++i) {
        b.setPointPosition(openFirst + i, double(i), double(i * i), 0.5);
        openCorners.push_back(openFirst + i);
    }
    for (int i = 0; i < 6; ++i) {
        b.setPointPosition(closedFirst + i, 20. + double(i), -double(i), 2.);
        closedCorners.push_back(closedFirst + i);
    }
    const std::int32_t openCount[] = { 7 };
    const std::int32_t closedCount[] = { 6 };
    b.appendBezierCurves(4, false, openCount, openCorners);
    b.appendBezierCurves(4, true, closedCount, closedCorners);
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    path.setString(0, "/geo/open");
    path.setString(1, "/geo/closed");
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());

    std::vector<std::string> warnings;
    const GeoDetail back = readBack(detail, { "/geo/open", "/geo/closed" }, &warnings);
    EXPECT_TRUE(warnings.empty());
    ASSERT_EQ(GeoIndex(2), back.primitiveCount());
    ASSERT_EQ(GeoIndex(13), back.pointCount());
    for (GeoOffset prim = 0; prim < 2; ++prim) {
        ASSERT_EQ(eGeoPrimitiveBezierCurve, back.primitiveType(prim));
        const GeoBezierCurve curve(back, prim);
        const GeoBezierCurve expected(*detail, prim);
        EXPECT_EQ(expected.order(), curve.order());
        EXPECT_EQ(expected.closed(), curve.closed());
        ASSERT_EQ(expected.controlPoints().size(), curve.controlPoints().size());
        for (std::size_t i = 0; i < curve.controlPoints().size(); ++i) {
            for (int axis = 0; axis < 3; ++axis) {
                EXPECT_EQ(expected.controlPoints()[i][axis], curve.controlPoints()[i][axis]);
            }
        }
    }
}

TEST(GeoUsdConvert, NonCubicBezierCurvesBecomeLinearCurves)
{
    const GeoDetailConstPtr detail = makeBezierCurves(3, { { "/geo/quad", false } }, 5);
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    const UsdGeomBasisCurves curves(stage->GetPrimAtPath(SdfPath("/geo/quad")));
    ASSERT_TRUE(static_cast<bool>(curves));
    TfToken type;
    curves.GetTypeAttr().Get(&type);
    EXPECT_EQ(UsdGeomTokens->linear, type);
    EXPECT_FALSE(convert.warnings().empty());

    std::vector<std::string> warnings;
    const GeoDetail back = readBack(detail, { "/geo/quad" }, &warnings);
    ASSERT_EQ(GeoIndex(1), back.primitiveCount());
    EXPECT_EQ(eGeoPrimitivePolyline, back.primitiveType(0));
}

TEST(GeoUsdConvert, PackedBezierCurvesExportAsBezierBasisCurves)
{
    const GeoDetailConstPtr contained = makeBezierCurves(4, { { "/geo/curve", false } }, 7);
    GfMatrix4d moved(1.);
    moved.SetTranslateOnly(GfVec3d(10., 0., 0.));
    GeoDetailBuilder b;
    const GeoOffset pivot = b.appendPoints(1);
    b.setPointPosition(pivot, 10., 0., 0.);
    geoAppendPackedGeometry(b, pivot, contained, geoMatrixFromUsd(moved));
    const GeoDetailConstPtr packed = std::make_shared<const GeoDetail>(b.finish());

    GeoUsdConvertOptions options;
    options.packedMode = eGeoUsdPackedUnpack;
    const GeoUsdConvert convert(packed, options);
    EXPECT_TRUE(convert.warnings().empty());

    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    const UsdGeomBasisCurves curves(stage->GetPrimAtPath(SdfPath("/geo/curve")));
    ASSERT_TRUE(static_cast<bool>(curves));
    TfToken type;
    TfToken basis;
    curves.GetTypeAttr().Get(&type);
    curves.GetBasisAttr().Get(&basis);
    EXPECT_EQ(UsdGeomTokens->cubic, type);
    EXPECT_EQ(UsdGeomTokens->bezier, basis);

    VtIntArray counts;
    curves.GetCurveVertexCountsAttr().Get(&counts);
    ASSERT_EQ(std::size_t(1), counts.size());
    EXPECT_EQ(7, counts[0]);

    VtVec3fArray points;
    curves.GetPointsAttr().Get(&points);
    ASSERT_EQ(std::size_t(7), points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        EXPECT_NEAR(10. + double(i), double(points[i][0]), 1e-5);
        EXPECT_NEAR(double(i % 3), double(points[i][1]), 1e-5);
        EXPECT_NEAR(0., double(points[i][2]), 1e-5);
    }
}

TEST(GeoUsdConvert, UnsupportedPackedPrimitiveWarnsWithItsKind)
{
    GeoDetailBuilder inner;
    addQuad(inner, 0.);
    const GeoOffset usdPivot = inner.appendPoints(1);
    geoAppendPackedUSD(inner, usdPivot, "/World/Chair", geoMatrixIdentity(), geoMatrixIdentity(), GeoBounds { { 0., 0., 0. }, { 1., 1., 1. } });
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());
    GeoDetailBuilder b;
    const GeoOffset pivot = b.appendPoints(1);
    geoAppendPackedGeometry(b, pivot, contained);
    const GeoDetailConstPtr packed = std::make_shared<const GeoDetail>(b.finish());

    GeoUsdConvertOptions options;
    options.packedMode = eGeoUsdPackedUnpack;
    const GeoUsdConvert convert(packed, options);
    ASSERT_EQ(std::size_t(1), convert.warnings().size());
    const std::string& warning = convert.warnings()[0];
    EXPECT_NE(std::string::npos, warning.find("Packed USD references")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("Bezier")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("bezier")) << warning;
}

TEST(GeoUsdConvert, PackedClosedBezierExportsPeriodicAlongsideAPackedUSDReference)
{
    GeoDetailBuilder inner;
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    const GeoOffset first = inner.appendPoints(6);
    std::vector<GeoOffset> corners;
    for (int i = 0; i < 6; ++i) {
        inner.setPointPosition(first + i, double(i), -double(i), 2.);
        corners.push_back(first + i);
    }
    const std::int32_t ringCount[] = { 6 };
    inner.appendBezierCurves(4, true, ringCount, corners);
    addQuad(inner, 5.);
    const GeoOffset usdPivot = inner.appendPoints(1);
    geoAppendPackedUSD(inner, usdPivot, "/World/Chair", geoMatrixIdentity(), geoMatrixIdentity(), GeoBounds { { 0., 0., 0. }, { 1., 1., 1. } });
    GeoAttribute& path = inner.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    path.setString(0, "/geo/ring");
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());

    GeoDetailBuilder b;
    const GeoOffset pivot = b.appendPoints(1);
    geoAppendPackedGeometry(b, pivot, contained);
    const GeoDetailConstPtr packed = std::make_shared<const GeoDetail>(b.finish());

    GeoUsdConvertOptions options;
    options.packedMode = eGeoUsdPackedUnpack;
    const GeoUsdConvert convert(packed, options);

    // Only the USD reference is dropped, and the warning names that kind alone.
    ASSERT_EQ(std::size_t(1), convert.warnings().size());
    const std::string& warning = convert.warnings()[0];
    EXPECT_NE(std::string::npos, warning.find("Packed USD references")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("Bezier")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("bezier")) << warning;

    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    const UsdGeomBasisCurves ring(stage->GetPrimAtPath(SdfPath("/geo/ring")));
    ASSERT_TRUE(static_cast<bool>(ring));
    TfToken basis;
    TfToken wrap;
    ring.GetBasisAttr().Get(&basis);
    ring.GetWrapAttr().Get(&wrap);
    EXPECT_EQ(UsdGeomTokens->bezier, basis);
    EXPECT_EQ(UsdGeomTokens->periodic, wrap);
    VtIntArray counts;
    ring.GetCurveVertexCountsAttr().Get(&counts);
    ASSERT_EQ(std::size_t(1), counts.size());
    EXPECT_EQ(6, counts[0]);
}

TEST(GeoUsdConvert, PointVBecomesVelocitiesAndReadsBack)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    const GeoOffset line = b.appendPoints(2);
    b.setPointPosition(line, 0., 2., 0.);
    b.setPointPosition(line + 1, 1., 2., 0.);
    const GeoOffset linePoints[] = { line, line + 1 };
    b.appendPrimitive(eGeoPrimitivePolyline, linePoints);
    const GeoOffset loose = b.appendPoints(1);
    b.setPointPosition(loose, 0., 0., 4.);
    GeoAttributeDesc desc;
    desc.name = "v";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;
    desc.typeInfo = eGeoTypeInfoVector;
    GeoAttribute& v = b.addAttribute(eGeoAttribClassPoint, desc);
    for (GeoOffset p = 0; p < 7; ++p) {
        const float value[3] = { float(p), 24.f, -1.f };
        v.setTuple<float>((std::size_t)p, std::span<const float>(value, 3));
    }
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());

    const UsdStageRefPtr stage = UsdStage::Open(authored(GeoUsdConvert(detail, GeoUsdConvertOptions())));
    ASSERT_TRUE(static_cast<bool>(stage));
    const char* const prims[] = { "/geo/mesh_0", "/geo/curves_0", "/geo/points_0" };
    const std::size_t sizes[] = { 4, 2, 1 };
    for (int i = 0; i < 3; ++i) {
        const UsdGeomPointBased pointBased(stage->GetPrimAtPath(SdfPath(prims[i])));
        ASSERT_TRUE(static_cast<bool>(pointBased)) << prims[i];
        VtVec3fArray velocities;
        EXPECT_TRUE(pointBased.GetVelocitiesAttr().Get(&velocities)) << prims[i];
        ASSERT_EQ(velocities.size(), sizes[i]) << prims[i];
        EXPECT_EQ(velocities[0][1], 24.f) << prims[i];
        EXPECT_EQ(velocities[0][2], -1.f) << prims[i];
        EXPECT_FALSE(pointBased.GetPrim().HasProperty(TfToken("primvars:v"))) << prims[i];
    }

    const GeoDetail back = readBack(detail, { "/geo/mesh_0", "/geo/curves_0", "/geo/points_0" }, nullptr);
    const GeoAttribute* readV = back.findAttribute(eGeoAttribClassPoint, "v");
    ASSERT_NE(readV, nullptr);
    EXPECT_EQ(readV->tupleSize(), 3);
    ASSERT_EQ(back.pointCount(), (GeoIndex)7);
    std::multiset<float> xs;
    for (std::size_t off : geoLiveOffsets(back.pointMap())) {
        float value[3];
        readV->getTuple<float>(off, std::span<float>(value, 3));
        xs.insert(value[0]);
        EXPECT_EQ(value[1], 24.f);
        EXPECT_EQ(value[2], -1.f);
    }
    EXPECT_EQ(xs, (std::multiset<float> { 0.f, 1.f, 2.f, 3.f, 4.f, 5.f, 6.f }));
}

TEST(GeoUsdConvert, Float64PointVBecomesFloat32Velocities)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    GeoAttributeDesc desc;
    desc.name = "v";
    desc.storage = eGeoStorageFloat64;
    desc.tupleSize = 3;
    desc.typeInfo = eGeoTypeInfoVector;
    GeoAttribute& v = b.addAttribute(eGeoAttribClassPoint, desc);
    for (GeoOffset p = 0; p < 4; ++p) {
        const double value[3] = { double(p), 24.5, -1. };
        v.setTuple<double>((std::size_t)p, std::span<const double>(value, 3));
    }
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());

    const UsdStageRefPtr stage = UsdStage::Open(authored(GeoUsdConvert(detail, GeoUsdConvertOptions())));
    ASSERT_TRUE(static_cast<bool>(stage));
    const UsdGeomPointBased pointBased(stage->GetPrimAtPath(SdfPath("/geo/mesh_0")));
    ASSERT_TRUE(static_cast<bool>(pointBased));
    VtVec3fArray velocities;
    EXPECT_TRUE(pointBased.GetVelocitiesAttr().Get(&velocities));
    ASSERT_EQ(velocities.size(), std::size_t(4));
    EXPECT_EQ(velocities[3][0], 3.f);
    EXPECT_EQ(velocities[3][1], 24.5f);
    EXPECT_EQ(velocities[3][2], -1.f);
    EXPECT_FALSE(pointBased.GetPrim().HasProperty(TfToken("primvars:v")));
}

TEST(GeoUsdConvert, PointAccelBecomesAccelerationsAndReadsBack)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    GeoAttributeDesc desc;
    desc.name = "accel";
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = 3;
    desc.typeInfo = eGeoTypeInfoVector;
    GeoAttribute& accel = b.addAttribute(eGeoAttribClassPoint, desc);
    for (GeoOffset p = 0; p < 4; ++p) {
        const float value[3] = { float(p), -9.8f, 0.5f };
        accel.setTuple<float>((std::size_t)p, std::span<const float>(value, 3));
    }
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());

    const UsdStageRefPtr stage = UsdStage::Open(authored(GeoUsdConvert(detail, GeoUsdConvertOptions())));
    ASSERT_TRUE(static_cast<bool>(stage));
    const UsdGeomPointBased pointBased(stage->GetPrimAtPath(SdfPath("/geo/mesh_0")));
    ASSERT_TRUE(static_cast<bool>(pointBased));
    VtVec3fArray accelerations;
    EXPECT_TRUE(pointBased.GetAccelerationsAttr().Get(&accelerations));
    ASSERT_EQ(accelerations.size(), std::size_t(4));
    EXPECT_EQ(accelerations[3][0], 3.f);
    EXPECT_EQ(accelerations[3][1], -9.8f);
    EXPECT_EQ(accelerations[3][2], 0.5f);
    EXPECT_FALSE(pointBased.GetPrim().HasProperty(TfToken("primvars:accel")));
    EXPECT_FALSE(pointBased.GetVelocitiesAttr().HasAuthoredValue());

    const GeoDetail back = readBack(detail, { "/geo/mesh_0" }, nullptr);
    const GeoAttribute* readAccel = back.findAttribute(eGeoAttribClassPoint, "accel");
    ASSERT_NE(readAccel, nullptr);
    EXPECT_EQ(readAccel->tupleSize(), 3);
    EXPECT_EQ(readAccel->typeInfo(), eGeoTypeInfoVector);
    std::multiset<float> xs;
    for (std::size_t off : geoLiveOffsets(back.pointMap())) {
        float value[3];
        readAccel->getTuple<float>(off, std::span<float>(value, 3));
        xs.insert(value[0]);
        EXPECT_EQ(value[1], -9.8f);
        EXPECT_EQ(value[2], 0.5f);
    }
    EXPECT_EQ(xs, (std::multiset<float> { 0.f, 1.f, 2.f, 3.f }));
}

namespace {

// One colour per live element of a class, in dense order, from what each element is.
std::vector<GfVec3f>
denseColours(const GeoDetail& d,
             GeoAttribClassEnum cls)
{
    const GeoIndexMap& map = d.indexMap(cls);
    std::vector<GfVec3f> colours(std::size_t(map.size()));
    for (GeoIndex i = 0; i < map.size(); ++i) {
        const GeoOffset off = map.offsetFromIndex(i);
        GeoOffset point = off;
        if (cls == eGeoAttribClassVertex) {
            point = d.vertexPoint(off);
        }
        if (cls == eGeoAttribClassPrimitive) {
            colours[std::size_t(i)] = GfVec3f(float(i) + 10.f, 0.f, 0.f);
            continue;
        }
        const std::array<double, 3> p = d.pointPosition(point);
        colours[std::size_t(i)] = GfVec3f(float(p[0]), float(p[1]), float(p[2]));
    }

    return colours;
}

const VtVec3fArray&
servedPoints(const GeoUsdValueMap& values,
             const SdfPath& prim)
{
    return values.at(prim.AppendProperty(UsdGeomTokens->points)).Get<VtVec3fArray>();
}

}

TEST(GeoUsdConvert, ElementValuesFollowEachPrimsOrder)
{
    const GeoDetailConstPtr detail = makeTwoPartitions();
    const std::vector<GfVec3f> pointColours = denseColours(*detail, eGeoAttribClassPoint);
    const std::vector<GfVec3f> vertexColours = denseColours(*detail, eGeoAttribClassVertex);
    const std::vector<GfVec3f> primitiveColours = denseColours(*detail, eGeoAttribClassPrimitive);
    const GfVec3f detailColour(0.25f, 0.5f, 0.75f);
    for (const bool reverse : { false, true }) {
        GeoUsdConvertOptions options;
        options.reversePolygons = reverse;
        const GeoUsdConvert convert(detail, options);
        ASSERT_EQ(convert.partitionCount(), std::size_t(2));
        for (std::size_t part = 0; part < 2; ++part) {
            const SdfPath prim = convert.partitionPath(part);
            ASSERT_EQ(convert.partitionKind(part), eGeoUsdPrimMesh) << prim.GetString();
            const float expectedPrimitive = prim.GetName() == "a" ? 10.f : 11.f;
            const std::shared_ptr<const GeoUsdValueMap> values = convert.partitionValues(part);
            const VtVec3fArray& points = servedPoints(*values, prim);
            const VtIntArray& indices = values->at(prim.AppendProperty(UsdGeomTokens->faceVertexIndices)).Get<VtIntArray>();

            const GeoUsdConvert::ElementValues byPoint = convert.partitionElementValues(part, eGeoAttribClassPoint, pointColours);
            EXPECT_EQ(byPoint.interpolation, UsdGeomTokens->vertex);
            EXPECT_EQ(byPoint.values, points) << prim.GetString() << " reverse " << reverse;

            const GeoUsdConvert::ElementValues byVertex = convert.partitionElementValues(part, eGeoAttribClassVertex, vertexColours);
            EXPECT_EQ(byVertex.interpolation, UsdGeomTokens->faceVarying);
            ASSERT_EQ(byVertex.values.size(), indices.size());
            for (std::size_t i = 0; i < indices.size(); ++i) {
                EXPECT_EQ(byVertex.values[i], points[std::size_t(indices[i])]) << prim.GetString() << " vertex " << i << " reverse " << reverse;
            }

            const GeoUsdConvert::ElementValues byPrimitive = convert.partitionElementValues(part, eGeoAttribClassPrimitive, primitiveColours);
            EXPECT_EQ(byPrimitive.interpolation, UsdGeomTokens->uniform);
            ASSERT_EQ(byPrimitive.values.size(), std::size_t(1));
            EXPECT_EQ(byPrimitive.values[0], GfVec3f(expectedPrimitive, 0.f, 0.f)) << prim.GetString();

            const GeoUsdConvert::ElementValues byDetail = convert.partitionElementValues(part, eGeoAttribClassDetail, std::span<const GfVec3f>(&detailColour, 1));
            EXPECT_EQ(byDetail.interpolation, UsdGeomTokens->constant);
            ASSERT_EQ(byDetail.values.size(), std::size_t(1));
            EXPECT_EQ(byDetail.values[0], detailColour);
        }
    }
}

TEST(GeoUsdConvert, ElementValuesOnPointsTakePointsOnly)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    const GeoOffset loose = b.appendPoints(3);
    for (int i = 0; i < 3; ++i) {
        b.setPointPosition(loose + i, double(i), 2., 0.);
    }
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());
    const GeoUsdConvert convert(detail, GeoUsdConvertOptions());
    const std::vector<GfVec3f> pointColours = denseColours(*detail, eGeoAttribClassPoint);
    const std::vector<GfVec3f> vertexColours = denseColours(*detail, eGeoAttribClassVertex);
    const std::vector<GfVec3f> primitiveColours = denseColours(*detail, eGeoAttribClassPrimitive);
    bool sawPoints = false;
    for (std::size_t part = 0; part < convert.partitionCount(); ++part) {
        if (convert.partitionKind(part) != eGeoUsdPrimPoints) {
            continue;
        }
        sawPoints = true;
        const SdfPath prim = convert.partitionPath(part);
        const GeoUsdConvert::ElementValues byPoint = convert.partitionElementValues(part, eGeoAttribClassPoint, pointColours);
        EXPECT_EQ(byPoint.interpolation, UsdGeomTokens->vertex);
        EXPECT_EQ(byPoint.values, servedPoints(*convert.partitionValues(part), prim));
        EXPECT_EQ(byPoint.values.size(), std::size_t(3));
        EXPECT_TRUE(convert.partitionElementValues(part, eGeoAttribClassVertex, vertexColours).interpolation.IsEmpty());
        EXPECT_TRUE(convert.partitionElementValues(part, eGeoAttribClassPrimitive, primitiveColours).interpolation.IsEmpty());
    }
    EXPECT_TRUE(sawPoints);
}

TEST(GeoUsdConvert, VertexNormalsWinOverPrimitiveNormalsWithAWarningNamingN)
{
    GeoDetailBuilder b;
    addQuad(b, 0.);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    b.addAttribute(eGeoAttribClassPrimitive, pathDesc).setString(0, "/geo/a");
    GeoAttributeDesc nDesc;
    nDesc.name = "N";
    nDesc.storage = eGeoStorageFloat32;
    nDesc.tupleSize = 3;
    nDesc.typeInfo = eGeoTypeInfoNormal;
    GeoAttribute& corners = b.addAttribute(eGeoAttribClassVertex, nDesc);
    const GfVec3f expected[4] = { GfVec3f(1.f, 0.f, 0.f), GfVec3f(0.f, 1.f, 0.f), GfVec3f(0.f, 0.f, 1.f), GfVec3f(-1.f, 0.f, 0.f) };
    const GeoVertexRange r = b.detail().primitiveVertices(GeoOffset(0));
    ASSERT_EQ(r.count, GeoOffset(4));
    for (GeoOffset v = 0; v < 4; ++v) {
        corners.setTuple<float>(std::size_t(r.start + v), std::span<const float>(expected[v].data(), 3));
    }
    b.addAttribute(eGeoAttribClassPrimitive, nDesc);

    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), GeoUsdConvertOptions());
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    const UsdGeomPointBased mesh(stage->GetPrimAtPath(SdfPath("/geo/a")));
    ASSERT_TRUE(static_cast<bool>(mesh));
    EXPECT_EQ(mesh.GetNormalsInterpolation(), UsdGeomTokens->faceVarying);
    VtVec3fArray normals;
    ASSERT_TRUE(mesh.GetNormalsAttr().Get(&normals));
    ASSERT_EQ(normals.size(), std::size_t(4));
    for (std::size_t i = 0; i < 4; ++i) {
        EXPECT_EQ(normals[i], expected[i]) << "corner " << i;
    }
    const std::vector<std::string>& warnings = convert.warnings();
    EXPECT_TRUE(std::any_of(warnings.begin(), warnings.end(), [](const std::string& w) { return w.find("The attribute N maps to normals") != std::string::npos; }));
}

TEST(GeoUsdConvert, AMeshAndPointsReadTogetherExportTheirOwnNormals)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("normals.usda");
    ASSERT_TRUE(layer->ImportFromString("#usda 1.0\n"
                                        "def Mesh \"m\"\n"
                                        "{\n"
                                        "    int[] faceVertexCounts = [4]\n"
                                        "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                        "    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                        "    normal3f[] normals = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (-1, 0, 0)] (interpolation = \"faceVarying\")\n"
                                        "}\n"
                                        "def Points \"p\"\n"
                                        "{\n"
                                        "    point3f[] points = [(0, 0, 0), (1, 0, 0)]\n"
                                        "    normal3f[] normals = [(0, 1, 0), (0, 0, 1)] (interpolation = \"vertex\")\n"
                                        "}\n"));
    const UsdStageRefPtr input = UsdStage::Open(layer);
    ASSERT_TRUE(static_cast<bool>(input));
    GeoDetailBuilder b;
    for (const char* path : { "/m", "/p" }) {
        std::string err;
        ASSERT_TRUE(geoUsdReadPrim(input->GetPrimAtPath(SdfPath(path)), UsdTimeCode::Default(), nullptr, b, nullptr, &err)) << err;
    }
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());
    // The mesh's points take the points prim's point N as zeros.
    ASSERT_TRUE(detail->findAttribute(eGeoAttribClassVertex, "N") != nullptr);
    ASSERT_TRUE(detail->findAttribute(eGeoAttribClassPoint, "N") != nullptr);

    GeoUsdConvertOptions options;
    options.mode = eGeoUsdModeCreatePrims;
    const GeoUsdConvert convert(detail, options);
    const UsdStageRefPtr stage = UsdStage::Open(authored(convert));
    ASSERT_TRUE(static_cast<bool>(stage));
    const UsdGeomPointBased mesh(stage->GetPrimAtPath(SdfPath("/m")));
    ASSERT_TRUE(static_cast<bool>(mesh));
    EXPECT_EQ(mesh.GetNormalsInterpolation(), UsdGeomTokens->faceVarying);
    VtVec3fArray normals;
    ASSERT_TRUE(mesh.GetNormalsAttr().Get(&normals));
    EXPECT_EQ(normals, (VtVec3fArray { GfVec3f(1.f, 0.f, 0.f), GfVec3f(0.f, 1.f, 0.f), GfVec3f(0.f, 0.f, 1.f), GfVec3f(-1.f, 0.f, 0.f) }));

    const UsdGeomPointBased points(stage->GetPrimAtPath(SdfPath("/p")));
    ASSERT_TRUE(static_cast<bool>(points));
    EXPECT_EQ(points.GetNormalsInterpolation(), UsdGeomTokens->vertex);
    ASSERT_TRUE(points.GetNormalsAttr().Get(&normals));
    EXPECT_EQ(normals, (VtVec3fArray { GfVec3f(0.f, 1.f, 0.f), GfVec3f(0.f, 0.f, 1.f) }));
}
