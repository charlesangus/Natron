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
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/types.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/reference.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/xformable.h>

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {

std::string
layerText(const SdfLayerRefPtr& layer)
{
    std::string text;
    layer->ExportToString(&text);
    return text;
}

VtValue
customDataValue(const SdfPrimSpecHandle& spec, const char* key)
{
    const VtDictionary data = spec->GetCustomData();
    const VtDictionary::const_iterator it = data.find(key);
    return it != data.end() ? it->second : VtValue();
}

const GeoOffset kQuad[] = { 0, 1, 2, 3 };

// One quad whose first point sits at (x, 0, 0): the points move per frame, the topology does not.
// A quad that should edit an input prim names it in `path`: unnamed geometry is numbered past the
// names the input holds.
GeoDetailConstPtr
quadAt(double x,
       const char* path = nullptr)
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
    if (path) {
        GeoAttributeDesc desc;
        desc.name = "path";
        desc.storage = eGeoStorageString;
        b.addAttribute(eGeoAttribClassPrimitive, desc).setString(0, path);
    }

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

GeoAttribute&
addAttribute(GeoDetailBuilder& b,
             GeoAttribClassEnum cls,
             const char* name,
             GeoStorageEnum storage,
             int tupleSize = 1)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = storage;
    desc.tupleSize = tupleSize;

    return b.addAttribute(cls, desc);
}

// A quad whose points carry a colour `Cd`, a string `name` ("a", "a", "b", "b") and an int flag;
// the primitive carries a string `tex` and a string `target`.
GeoDetailConstPtr
quadWithAttributes(double x = 0.)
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

    GeoAttribute& cd = addAttribute(b, eGeoAttribClassPoint, "Cd", eGeoStorageFloat32, 3);
    GeoAttribute& name = addAttribute(b, eGeoAttribClassPoint, "name", eGeoStorageString);
    GeoAttribute& flag = addAttribute(b, eGeoAttribClassPoint, "flag", eGeoStorageInt32);
    const char* names[4] = { "a", "a", "b", "b" };
    for (std::size_t i = 0; i < 4; ++i) {
        const float c[3] = { 0.25f * float(i), 0.5f, 1.f };
        cd.setTuple<float>(i, std::span<const float>(c, 3));
        name.setString(i, names[i]);
        flag.set<std::int32_t>(i, std::int32_t(i % 2 ? 7 : 0));
    }
    addAttribute(b, eGeoAttribClassPrimitive, "tex", eGeoStorageString).setString(0, "textures/wood.png");
    addAttribute(b, eGeoAttribClassPrimitive, "target", eGeoStorageString).setString(0, "/world/other");

    return std::make_shared<const GeoDetail>(b.finish());
}

// Two quads in one mesh partition; each primitive carries the usdmaterialpath value given for it
// (an empty string leaves it unbound), the reference attributes when given, and `path` when given.
GeoDetailConstPtr
twoQuadsWithMaterials(const char* first,
                      const char* second,
                      const char* refFile = nullptr,
                      const char* firstGroup = nullptr,
                      const char* path = nullptr)
{
    GeoDetailBuilder b;
    for (int quad = 0; quad < 2; ++quad) {
        const GeoOffset base = b.appendPoints(4);
        const double x = double(quad) * 2.;
        b.setPointPosition(base, x, 0., 0.);
        b.setPointPosition(base + 1, x + 1., 0., 0.);
        b.setPointPosition(base + 2, x + 1., 1., 0.);
        b.setPointPosition(base + 3, x, 1., 0.);
        GeoOffset corners[4];
        for (int i = 0; i < 4; ++i) {
            corners[i] = base + kQuad[i];
        }
        b.appendPrimitive(eGeoPrimitivePolygon, corners);
    }
    GeoAttribute& material = addAttribute(b, eGeoAttribClassPrimitive, "usdmaterialpath", eGeoStorageString);
    material.setString(0, first);
    material.setString(1, second);
    if (refFile) {
        GeoAttribute& file = addAttribute(b, eGeoAttribClassPrimitive, "usdmaterialreffile", eGeoStorageString);
        file.setString(0, refFile);
        file.setString(1, refFile);
    }
    if (firstGroup) {
        b.addGroup(eGeoAttribClassPrimitive, firstGroup).add(GeoOffset(0));
    }
    if (path) {
        GeoAttribute& named = addAttribute(b, eGeoAttribClassPrimitive, "path", eGeoStorageString);
        named.setString(0, path);
        named.setString(1, path);
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

SdfPath
bindingTarget(const SdfLayerRefPtr& layer,
              const SdfPath& prim)
{
    const SdfRelationshipSpecHandle rel = layer->GetRelationshipAtPath(prim.AppendProperty(TfToken("material:binding")));
    if (!rel) {
        return SdfPath();
    }
    const SdfPathVector targets = rel->GetTargetPathList().GetExplicitItems();

    return targets.size() == 1 ? targets.front() : SdfPath();
}

// One quad whose primitive carries the given string attribute.
GeoDetailConstPtr
quadWithPrimitiveString(const char* name,
                        const char* value)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    b.setPointPosition(first, 0., 0., 0.);
    b.setPointPosition(first + 1, 1., 0., 0.);
    b.setPointPosition(first + 2, 1., 1., 0.);
    b.setPointPosition(first + 3, 0., 1., 0.);
    GeoOffset corners[4];
    for (int i = 0; i < 4; ++i) {
        corners[i] = first + kQuad[i];
    }
    b.appendPrimitive(eGeoPrimitivePolygon, corners);
    addAttribute(b, eGeoAttribClassPrimitive, name, eGeoStorageString).setString(0, value);

    return std::make_shared<const GeoDetail>(b.finish());
}

GeoDetailConstPtr
quadWithActive(int active)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    GeoOffset corners[4];
    for (int i = 0; i < 4; ++i) {
        b.setPointPosition(first + i, double(i), 0., 0.);
        corners[i] = first + kQuad[i];
    }
    b.appendPrimitive(eGeoPrimitivePolygon, corners);
    addAttribute(b, eGeoAttribClassPrimitive, "usdactive", eGeoStorageInt32).set<std::int32_t>(0, std::int32_t(active));

    return std::make_shared<const GeoDetail>(b.finish());
}

// Two loose points: the first at (1, 2, 3) with a path and a type, the second without a type.
GeoDetailConstPtr
typedPoints(const char* type)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(2);
    b.setPointPosition(first, 1., 2., 3.);
    b.setPointPosition(first + 1, 4., 5., 6.);
    GeoAttribute& path = addAttribute(b, eGeoAttribClassPoint, "path", eGeoStorageString);
    path.setString(0, "/p");
    path.setString(1, "/q");
    GeoAttribute& primType = addAttribute(b, eGeoAttribClassPoint, "usdprimtype", eGeoStorageString);
    primType.setString(0, type);
    primType.setString(1, "");

    return std::make_shared<const GeoDetail>(b.finish());
}

SdfLayerRefPtr
authoredWith(GeoUsdConvertOptions options,
             const GeoDetailConstPtr& detail)
{
    // `name` is an attribute under test here, not a path attribute.
    options.pathAttributes = { "path" };
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("attributes.usda");
    const GeoUsdConvert convert(detail, options);
    std::string err;
    EXPECT_TRUE(convert.author(layer, UsdTimeCode::Default(), &err)) << err;

    return layer;
}

SdfPath
meshProperty(const char* name)
{
    return kMesh.AppendProperty(TfToken(name));
}

void
addTwoQuads(GeoDetailBuilder& b)
{
    for (int quad = 0; quad < 2; ++quad) {
        const GeoOffset base = b.appendPoints(4);
        const double x = double(quad) * 2.;
        b.setPointPosition(base, x, 0., 0.);
        b.setPointPosition(base + 1, x + 1., 0., 0.);
        b.setPointPosition(base + 2, x + 1., 1., 0.);
        b.setPointPosition(base + 3, x, 1., 0.);
        GeoOffset corners[4];
        for (int i = 0; i < 4; ++i) {
            corners[i] = base + kQuad[i];
        }
        b.appendPrimitive(eGeoPrimitivePolygon, corners);
    }
}

// Two quads in one mesh whose primitives carry the given string values.
GeoDetailConstPtr
twoQuadsWithStrings(const char* name,
                    const char* first,
                    const char* second)
{
    GeoDetailBuilder b;
    addTwoQuads(b);
    GeoAttribute& a = addAttribute(b, eGeoAttribClassPrimitive, name, eGeoStorageString);
    a.setString(0, first);
    a.setString(1, second);

    return std::make_shared<const GeoDetail>(b.finish());
}

// One quad packed once per entry; each packed primitive carries usdinstancerpath and
// usdprototypespath from its entry, where they are not empty.
GeoDetailConstPtr
packedQuads(const std::vector<std::pair<const char*, const char*>>& routes)
{
    GeoDetailBuilder inner;
    const GeoOffset first = inner.appendPoints(4);
    GeoOffset corners[4];
    for (int i = 0; i < 4; ++i) {
        inner.setPointPosition(first + i, double(i % 2), double(i / 2), 0.);
        corners[i] = first + kQuad[i];
    }
    inner.appendPrimitive(eGeoPrimitivePolygon, corners);
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());
    GeoDetailBuilder b;
    for (std::size_t i = 0; i < routes.size(); ++i) {
        const GeoOffset pivot = b.appendPoints(1);
        b.setPointPosition(pivot, double(i) * 3., 0., 0.);
        GfMatrix4d m(1.);
        m.SetTranslateOnly(GfVec3d(double(i) * 3., 0., 0.));
        geoAppendPackedGeometry(b, pivot, contained, geoMatrixFromUsd(m));
    }
    GeoAttribute& instancer = addAttribute(b, eGeoAttribClassPrimitive, "usdinstancerpath", eGeoStorageString);
    GeoAttribute& prototypes = addAttribute(b, eGeoAttribClassPrimitive, "usdprototypespath", eGeoStorageString);
    for (std::size_t i = 0; i < routes.size(); ++i) {
        instancer.setString(i, routes[i].first);
        prototypes.setString(i, routes[i].second);
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

// One quad packed once per matrix, each with that transform.
GeoDetailConstPtr
quadPackedAt(const std::vector<GfMatrix4d>& transforms)
{
    GeoDetailBuilder inner;
    const GeoOffset first = inner.appendPoints(4);
    GeoOffset corners[4];
    for (int i = 0; i < 4; ++i) {
        inner.setPointPosition(first + i, double(i % 2), double(i / 2), 0.);
        corners[i] = first + kQuad[i];
    }
    inner.appendPrimitive(eGeoPrimitivePolygon, corners);
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());
    GeoDetailBuilder b;
    for (const GfMatrix4d& m : transforms) {
        geoAppendPackedGeometry(b, b.appendPoints(1), contained, geoMatrixFromUsd(m));
    }

    return std::make_shared<const GeoDetail>(b.finish());
}

bool
hasWarning(const GeoUsdConvert& convert,
           const std::string& part)
{
    const std::vector<std::string>& warnings = convert.warnings();

    return std::any_of(warnings.begin(), warnings.end(), [&](const std::string& w) { return w.find(part) != std::string::npos; });
}

SdfLayerRefPtr
authoredBy(const GeoUsdConvert& convert)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("attributes.usda");
    std::string err;
    EXPECT_TRUE(convert.author(layer, UsdTimeCode::Default(), &err)) << err;

    return layer;
}

// The prim paths of the layer whose type is @p type.
std::vector<SdfPath>
primsOfType(const SdfLayerRefPtr& layer,
            const char* type)
{
    std::vector<SdfPath> found;
    layer->Traverse(SdfPath::AbsoluteRootPath(), [&](const SdfPath& path) {
        if (path.IsPrimPath()) {
            const SdfPrimSpecHandle prim = layer->GetPrimAtPath(path);
            if (prim && prim->GetTypeName() == TfToken(type)) {
                found.push_back(path);
            }
        }
    });
    std::sort(found.begin(), found.end());

    return found;
}

template <typename T>
T
defaultOf(const SdfLayerRefPtr& layer,
          const SdfPath& property)
{
    VtValue value;
    if (!layer->HasField(property, SdfFieldKeys->Default, &value)) {
        return T();
    }

    return value.GetWithDefault<T>();
}

// Every xformOp the layer holds on a prim is in that prim's xformOpOrder, and every op the order
// lists is held; returns the xformOp:transform properties.
std::vector<SdfPath>
expectOpsMatchOrder(const SdfLayerRefPtr& layer)
{
    std::map<SdfPath, std::set<TfToken>> held;
    std::vector<SdfPath> matrices;
    std::vector<SdfPath> ordered;
    layer->Traverse(SdfPath::AbsoluteRootPath(), [&](const SdfPath& path) {
        if (!path.IsPrimPropertyPath()) {
            return;
        }
        const std::string& name = path.GetName();
        if (name == "xformOpOrder") {
            ordered.push_back(path.GetPrimPath());
        } else if (name.rfind("xformOp:", 0) == 0) {
            held[path.GetPrimPath()].insert(path.GetNameToken());
            if (name == "xformOp:transform") {
                matrices.push_back(path);
            }
        }
    });
    for (const SdfPath& prim : ordered) {
        const VtTokenArray order = defaultOf<VtTokenArray>(layer, prim.AppendProperty(TfToken("xformOpOrder")));
        const std::set<TfToken> listed(order.begin(), order.end());
        EXPECT_EQ(listed, held[prim]) << prim.GetString();
        held.erase(prim);
    }
    EXPECT_TRUE(held.empty());
    std::sort(matrices.begin(), matrices.end());

    return matrices;
}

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
    const GeoDetailConstPtr detail = quadAt(0., "/geo/mesh_0");

    GeoUsdConvertOptions options;
    options.otherPrimitives = eGeoUsdOtherOverlay;
    options.placeAtSource = true;
    options.inputScene = geoUsdCaptureInputScene(stage, UsdTimeCode::Default(), std::vector<SdfPath> { kMesh }, std::vector<SdfPath>());
    options.topology = eGeoUsdTopologyNone;
    const GeoUsdConvert dropped(detail, options);
    ASSERT_EQ(size_t(1), dropped.droppedTopology().size());
    EXPECT_EQ(kMesh, dropped.droppedTopology().front());

    options.topology = eGeoUsdTopologyAnimated;
    const GeoUsdConvert kept(detail, options);
    EXPECT_TRUE(kept.droppedTopology().empty());
}

TEST(GeoToUSDAttributes, AttributesPatternDropsExcludedAttributes)
{
    GeoUsdConvertOptions options;
    EXPECT_TRUE(authoredWith(options, quadWithAttributes())->HasSpec(meshProperty("primvars:displayColor")));

    options.attributes = "* ^Cd";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:displayColor")));
    EXPECT_TRUE(layer->HasSpec(meshProperty("primvars:name")));
    EXPECT_TRUE(layer->HasSpec(meshProperty("points")));
}

TEST(GeoToUSDAttributes, AttributesPatternCanListNames)
{
    GeoUsdConvertOptions options;
    options.attributes = "Cd t*";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    EXPECT_TRUE(layer->HasSpec(meshProperty("primvars:displayColor")));
    EXPECT_TRUE(layer->HasSpec(meshProperty("primvars:tex")));
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:name")));
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:flag")));
}

TEST(GeoToUSDAttributes, ExcludingPAuthorsNoPoints)
{
    GeoUsdConvertOptions options;
    options.attributes = "* ^P";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    EXPECT_FALSE(layer->HasSpec(meshProperty("points")));
    EXPECT_FALSE(layer->HasSpec(meshProperty("extent")));
    EXPECT_TRUE(layer->HasSpec(meshProperty("faceVertexCounts")));
    EXPECT_TRUE(layer->HasSpec(meshProperty("primvars:displayColor")));
}

TEST(GeoToUSDAttributes, AssetPathAttributesAuthorAssets)
{
    GeoUsdConvertOptions options;
    options.assetPathAttributes = "tex";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    const SdfAttributeSpecHandle tex = layer->GetAttributeAtPath(meshProperty("primvars:tex"));
    ASSERT_TRUE(bool(tex));
    EXPECT_EQ(SdfValueTypeNames->AssetArray, tex->GetTypeName());
    const VtArray<SdfAssetPath> assets = tex->GetDefaultValue().GetWithDefault<VtArray<SdfAssetPath>>();
    ASSERT_EQ(size_t(1), assets.size());
    EXPECT_EQ(std::string("textures/wood.png"), assets[0].GetAssetPath());

    const SdfLayerRefPtr plainLayer = authoredWith(GeoUsdConvertOptions(), quadWithAttributes());
    const SdfAttributeSpecHandle plain = plainLayer->GetAttributeAtPath(meshProperty("primvars:tex"));
    ASSERT_TRUE(bool(plain));
    EXPECT_EQ(SdfValueTypeNames->StringArray, plain->GetTypeName());
}

TEST(GeoToUSDAttributes, IndexedAttributesAuthorAnIndexedPrimvar)
{
    GeoUsdConvertOptions options;
    options.indexedAttributes = "name";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    VtValue values;
    VtValue indices;
    ASSERT_TRUE(layer->HasField(meshProperty("primvars:name"), SdfFieldKeys->Default, &values));
    ASSERT_TRUE(layer->HasField(meshProperty("primvars:name:indices"), SdfFieldKeys->Default, &indices));
    EXPECT_EQ(VtStringArray({ "a", "b" }), values.GetWithDefault<VtStringArray>());
    EXPECT_EQ(VtIntArray({ 0, 0, 1, 1 }), indices.GetWithDefault<VtIntArray>());

    EXPECT_FALSE(authoredWith(GeoUsdConvertOptions(), quadWithAttributes())->HasSpec(meshProperty("primvars:name:indices")));
}

TEST(GeoToUSDAttributes, IndexedNumericAttributesShareDistinctValues)
{
    GeoUsdConvertOptions options;
    options.indexedAttributes = "flag";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    VtValue values;
    VtValue indices;
    ASSERT_TRUE(layer->HasField(meshProperty("primvars:flag"), SdfFieldKeys->Default, &values));
    ASSERT_TRUE(layer->HasField(meshProperty("primvars:flag:indices"), SdfFieldKeys->Default, &indices));
    EXPECT_EQ(VtIntArray({ 0, 7 }), values.GetWithDefault<VtIntArray>());
    EXPECT_EQ(VtIntArray({ 0, 1, 0, 1 }), indices.GetWithDefault<VtIntArray>());
}

TEST(GeoToUSDAttributes, BooleanAttributesAuthorBools)
{
    GeoUsdConvertOptions options;
    options.booleanAttributes = "flag";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    const SdfAttributeSpecHandle flag = layer->GetAttributeAtPath(meshProperty("primvars:flag"));
    ASSERT_TRUE(bool(flag));
    EXPECT_EQ(SdfValueTypeNames->BoolArray, flag->GetTypeName());
    EXPECT_EQ(VtBoolArray({ false, true, false, true }), flag->GetDefaultValue().GetWithDefault<VtBoolArray>());
}

TEST(GeoToUSDAttributes, RelationshipAttributesAuthorTargets)
{
    GeoUsdConvertOptions options;
    options.relationshipAttributes = "target";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:target")));
    const SdfRelationshipSpecHandle rel = layer->GetRelationshipAtPath(meshProperty("target"));
    ASSERT_TRUE(bool(rel));
    const SdfPathVector targets = rel->GetTargetPathList().GetExplicitItems();
    ASSERT_EQ(size_t(1), targets.size());
    EXPECT_EQ(SdfPath("/world/other"), targets.front());
}

TEST(GeoToUSDAttributes, SetDefaultValueAttributesAreNotTimeSampled)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("defaults.usda");
    GeoUsdConvertOptions options;
    options.setDefaultValueAttributes = "name";
    options.pathAttributes = { "path" };
    for (int frame = 1; frame <= 3; ++frame) {
        const GeoUsdConvert convert(quadWithAttributes(double(frame)), options);
        std::string err;
        ASSERT_TRUE(convert.author(layer, UsdTimeCode(double(frame)), &err)) << err;
    }
    const SdfPath name = meshProperty("primvars:name");
    EXPECT_TRUE(layer->HasField(name, SdfFieldKeys->Default));
    EXPECT_EQ(size_t(0), layer->ListTimeSamplesForPath(name).size());
    EXPECT_EQ(size_t(3), layer->ListTimeSamplesForPath(meshProperty("primvars:displayColor")).size());
}

TEST(GeoToUSDAttributes, DifferentMaterialPathsMakeBoundSubsets)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), twoQuadsWithMaterials("/mats/wood", "/mats/metal"));
    EXPECT_EQ(SdfPath(), bindingTarget(layer, kMesh));
    const SdfPath wood = kMesh.AppendChild(TfToken("wood"));
    const SdfPath metal = kMesh.AppendChild(TfToken("metal"));
    ASSERT_TRUE(layer->HasSpec(wood));
    ASSERT_TRUE(layer->HasSpec(metal));
    EXPECT_EQ(SdfPath("/mats/wood"), bindingTarget(layer, wood));
    EXPECT_EQ(SdfPath("/mats/metal"), bindingTarget(layer, metal));
    VtValue indices;
    ASSERT_TRUE(layer->HasField(wood.AppendProperty(UsdGeomTokens->indices), SdfFieldKeys->Default, &indices));
    EXPECT_EQ(VtIntArray({ 0 }), indices.GetWithDefault<VtIntArray>());
    ASSERT_TRUE(layer->HasField(metal.AppendProperty(UsdGeomTokens->indices), SdfFieldKeys->Default, &indices));
    EXPECT_EQ(VtIntArray({ 1 }), indices.GetWithDefault<VtIntArray>());
    VtValue family;
    ASSERT_TRUE(layer->HasField(wood.AppendProperty(TfToken("familyName")), SdfFieldKeys->Default, &family));
    EXPECT_EQ(TfToken("materialBind"), family.GetWithDefault<TfToken>());
}

TEST(GeoToUSDAttributes, OneMaterialPathBindsThePrim)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), twoQuadsWithMaterials("/mats/wood", "/mats/wood"));
    EXPECT_EQ(SdfPath("/mats/wood"), bindingTarget(layer, kMesh));
    EXPECT_FALSE(layer->HasSpec(kMesh.AppendChild(TfToken("wood"))));
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:usdmaterialpath")));
}

TEST(GeoToUSDAttributes, BindMaterialsOffAuthorsNoBinding)
{
    GeoUsdConvertOptions options;
    options.bindMaterials = false;
    const SdfLayerRefPtr layer = authoredWith(options, twoQuadsWithMaterials("/mats/wood", "/mats/metal"));
    EXPECT_FALSE(layer->HasSpec(meshProperty("material:binding")));
    EXPECT_FALSE(layer->HasSpec(kMesh.AppendChild(TfToken("wood"))));
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:usdmaterialpath")));
}

TEST(GeoToUSDAttributes, PrimitivesWithoutAMaterialStayOutOfTheSubsets)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), twoQuadsWithMaterials("/mats/wood", ""));
    EXPECT_EQ(SdfPath(), bindingTarget(layer, kMesh));
    EXPECT_EQ(SdfPath("/mats/wood"), bindingTarget(layer, kMesh.AppendChild(TfToken("wood"))));
}

TEST(GeoToUSDAttributes, MissingMaterialTargetBindsAndWarns)
{
    SdfLayerRefPtr input = SdfLayer::CreateAnonymous("input.usda");
    ASSERT_TRUE(input->ImportFromString("#usda 1.0\n"));
    const UsdStageRefPtr stage = UsdStage::Open(input);

    GeoUsdConvertOptions options;
    options.pathAttributes = { "path" };
    options.placeAtSource = true;
    options.inputScene = geoUsdCaptureInputScene(stage, UsdTimeCode::Default(), std::vector<SdfPath>(), std::vector<SdfPath>(), std::vector<SdfPath> { SdfPath("/mats/missing") });
    const GeoUsdConvert convert(twoQuadsWithMaterials("/mats/missing", "/mats/missing"), options);
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("missing.usda");
    std::string err;
    ASSERT_TRUE(convert.author(layer, UsdTimeCode::Default(), &err)) << err;
    EXPECT_EQ(SdfPath("/mats/missing"), bindingTarget(layer, kMesh));
    bool warned = false;
    for (const std::string& warning : convert.warnings()) {
        warned = warned || warning.find("/mats/missing") != std::string::npos;
    }
    EXPECT_TRUE(warned);
}

TEST(GeoToUSDAttributes, NonMaterialTargetCopiesItsBinding)
{
    SdfLayerRefPtr input = SdfLayer::CreateAnonymous("input.usda");
    ASSERT_TRUE(input->ImportFromString("#usda 1.0\n"
                                        "def Scope \"mats\"\n"
                                        "{\n"
                                        "    def Material \"wood\"\n"
                                        "    {\n"
                                        "    }\n"
                                        "}\n"
                                        "def Mesh \"donor\" (\n"
                                        "    prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                        ")\n"
                                        "{\n"
                                        "    rel material:binding = </mats/wood>\n"
                                        "}\n"));
    const UsdStageRefPtr stage = UsdStage::Open(input);

    GeoUsdConvertOptions options;
    options.pathAttributes = { "path" };
    options.placeAtSource = true;
    options.inputScene = geoUsdCaptureInputScene(stage, UsdTimeCode::Default(), std::vector<SdfPath>(), std::vector<SdfPath>(), std::vector<SdfPath> { SdfPath("/donor") });
    const GeoUsdConvert convert(twoQuadsWithMaterials("/donor", "/donor"), options);
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("copied.usda");
    std::string err;
    ASSERT_TRUE(convert.author(layer, UsdTimeCode::Default(), &err)) << err;
    EXPECT_EQ(SdfPath("/mats/wood"), bindingTarget(layer, kMesh));
}

namespace {

// /geo/mesh_0 as two faces bound to /mats/wood, the second face through the materialBind subset
// "second" bound to /mats/metal, converted from two quads carrying the given materials.
SdfLayerRefPtr
authoredOverBoundSubset(const char* first,
                        const char* second)
{
    SdfLayerRefPtr input = SdfLayer::CreateAnonymous("input.usda");
    EXPECT_TRUE(input->ImportFromString("#usda 1.0\n"
                                        "def Scope \"mats\"\n"
                                        "{\n"
                                        "    def Material \"wood\"\n"
                                        "    {\n"
                                        "    }\n"
                                        "    def Material \"metal\"\n"
                                        "    {\n"
                                        "    }\n"
                                        "}\n"
                                        "def Xform \"geo\"\n"
                                        "{\n"
                                        "    def Mesh \"mesh_0\" (\n"
                                        "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                        "    )\n"
                                        "    {\n"
                                        "        int[] faceVertexCounts = [4, 4]\n"
                                        "        int[] faceVertexIndices = [0, 1, 2, 3, 4, 5, 6, 7]\n"
                                        "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (2, 0, 0), (3, 0, 0), (3, 1, 0), (2, 1, 0)]\n"
                                        "        rel material:binding = </mats/wood>\n"
                                        "\n"
                                        "        def GeomSubset \"second\" (\n"
                                        "            prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                        "        )\n"
                                        "        {\n"
                                        "            uniform token elementType = \"face\"\n"
                                        "            uniform token familyName = \"materialBind\"\n"
                                        "            int[] indices = [1]\n"
                                        "            rel material:binding = </mats/metal>\n"
                                        "        }\n"
                                        "    }\n"
                                        "}\n"));
    const UsdStageRefPtr stage = UsdStage::Open(input);

    GeoUsdConvertOptions options;
    options.pathAttributes = { "path" };
    options.placeAtSource = true;
    options.inputScene = geoUsdCaptureInputScene(stage, UsdTimeCode::Default(), std::vector<SdfPath> { kMesh }, std::vector<SdfPath>(), std::vector<SdfPath> { SdfPath("/mats/wood"), SdfPath("/mats/metal") });
    const GeoUsdConvert convert(twoQuadsWithMaterials(first, second, nullptr, nullptr, "/geo/mesh_0"), options);
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("rebound.usda");
    std::string err;
    EXPECT_TRUE(convert.author(layer, UsdTimeCode::Default(), &err)) << err;

    return layer;
}

VtIntArray
subsetIndices(const SdfLayerRefPtr& layer,
              const SdfPath& subset)
{
    VtValue indices;
    EXPECT_TRUE(layer->HasField(subset.AppendProperty(UsdGeomTokens->indices), SdfFieldKeys->Default, &indices)) << subset;

    return indices.GetWithDefault<VtIntArray>();
}

} // anonymous namespace

TEST(GeoToUSDAttributes, MaterialsMatchingTheInputsBindingsWriteNoBinding)
{
    const SdfLayerRefPtr layer = authoredOverBoundSubset("/mats/wood", "/mats/metal");
    EXPECT_FALSE(layer->HasSpec(meshProperty("material:binding")));
    for (const char* name : { "second", "wood", "metal" }) {
        EXPECT_FALSE(layer->HasSpec(kMesh.AppendChild(TfToken(name)))) << name;
    }
}

TEST(GeoToUSDAttributes, ChangedMaterialsReuseTheInputsSubsetForTheSameMaterial)
{
    const SdfLayerRefPtr layer = authoredOverBoundSubset("/mats/metal", "/mats/wood");
    const SdfPath second = kMesh.AppendChild(TfToken("second"));
    const SdfPath wood = kMesh.AppendChild(TfToken("wood"));
    EXPECT_FALSE(layer->HasSpec(kMesh.AppendChild(TfToken("metal"))));
    EXPECT_EQ(SdfPath("/mats/metal"), bindingTarget(layer, second));
    EXPECT_EQ(VtIntArray({ 0 }), subsetIndices(layer, second));
    EXPECT_EQ(SdfPath("/mats/wood"), bindingTarget(layer, wood));
    EXPECT_EQ(VtIntArray({ 1 }), subsetIndices(layer, wood));
}

TEST(GeoToUSDAttributes, OneMaterialForTheWholeMeshEmptiesTheInputsSubsets)
{
    const SdfLayerRefPtr layer = authoredOverBoundSubset("/mats/wood", "/mats/wood");
    EXPECT_EQ(SdfPath("/mats/wood"), bindingTarget(layer, kMesh));
    EXPECT_TRUE(subsetIndices(layer, kMesh.AppendChild(TfToken("second"))).empty());
    EXPECT_FALSE(layer->HasSpec(kMesh.AppendChild(TfToken("wood"))));
}

TEST(GeoToUSDAttributes, MaterialReferenceFileAuthorsABoundMaterial)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), twoQuadsWithMaterials("", "", "looks/wood.usda"));
    const SdfPath material = kMesh.AppendChild(TfToken("material_0"));
    const SdfPrimSpecHandle prim = layer->GetPrimAtPath(material);
    ASSERT_TRUE(bool(prim));
    EXPECT_EQ(TfToken("Material"), prim->GetTypeName());
    const SdfReferenceVector refs = prim->GetReferenceList().GetPrependedItems();
    ASSERT_EQ(size_t(1), refs.size());
    EXPECT_EQ(std::string("looks/wood.usda"), refs.front().GetAssetPath());
    EXPECT_EQ(material, bindingTarget(layer, kMesh));
}

TEST(GeoToUSDAttributes, UsdActiveZeroDeactivatesThePrim)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), quadWithActive(0));
    const SdfPrimSpecHandle prim = layer->GetPrimAtPath(kMesh);
    ASSERT_TRUE(bool(prim));
    EXPECT_TRUE(prim->HasActive());
    EXPECT_FALSE(prim->GetActive());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:usdactive")));
}

TEST(GeoToUSDAttributes, UsdKindSetsTheKind)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), quadWithPrimitiveString("usdkind", "component"));
    const SdfPrimSpecHandle prim = layer->GetPrimAtPath(kMesh);
    ASSERT_TRUE(bool(prim));
    EXPECT_EQ(TfToken("component"), prim->GetKind());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:usdkind")));
}

TEST(GeoToUSDAttributes, UsdPurposeSetsThePurpose)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), quadWithPrimitiveString("usdpurpose", "guide"));
    VtValue purpose;
    ASSERT_TRUE(layer->HasField(meshProperty("purpose"), SdfFieldKeys->Default, &purpose));
    EXPECT_EQ(TfToken("guide"), purpose.GetWithDefault<TfToken>());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:usdpurpose")));
}

TEST(GeoToUSDAttributes, UsdVisibilitySetsTheVisibility)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), quadWithPrimitiveString("usdvisibility", "invisible"));
    VtValue visibility;
    ASSERT_TRUE(layer->HasField(meshProperty("visibility"), SdfFieldKeys->Default, &visibility));
    EXPECT_EQ(TfToken("invisible"), visibility.GetWithDefault<TfToken>());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:usdvisibility")));
}

TEST(GeoToUSDAttributes, UsdInheritsAndApiSchemasAreMetadata)
{
    SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), quadWithPrimitiveString("usdinherits", "/classes/a /classes/b"));
    SdfPrimSpecHandle prim = layer->GetPrimAtPath(kMesh);
    ASSERT_TRUE(bool(prim));
    EXPECT_EQ(SdfPathVector({ SdfPath("/classes/a"), SdfPath("/classes/b") }), prim->GetInheritPathList().GetPrependedItems());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:usdinherits")));

    layer = authoredWith(GeoUsdConvertOptions(), quadWithPrimitiveString("usdapischemas", "CollectionAPI:lights"));
    prim = layer->GetPrimAtPath(kMesh);
    ASSERT_TRUE(bool(prim));
    ASSERT_TRUE(prim->HasField(TfToken("apiSchemas")));
    const VtValue schemas = prim->GetField(TfToken("apiSchemas"));
    EXPECT_EQ(std::vector<TfToken>({ TfToken("CollectionAPI:lights") }), schemas.GetWithDefault<SdfTokenListOp>().GetPrependedItems());
}

TEST(GeoToUSDAttributes, PointWithPrimTypeAndPathBecomesAPrim)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), typedPoints("Xform"));
    const SdfPrimSpecHandle prim = layer->GetPrimAtPath(SdfPath("/p"));
    ASSERT_TRUE(bool(prim));
    EXPECT_EQ(TfToken("Xform"), prim->GetTypeName());
    VtValue transform;
    ASSERT_TRUE(layer->HasField(SdfPath("/p").AppendProperty(TfToken("xformOp:transform")), SdfFieldKeys->Default, &transform));
    EXPECT_EQ(GfVec3d(1., 2., 3.), transform.GetWithDefault<GfMatrix4d>().ExtractTranslation());
    EXPECT_FALSE(layer->HasSpec(SdfPath("/p").AppendProperty(TfToken("primvars:usdprimtype"))));
    const SdfPrimSpecHandle plain = layer->GetPrimAtPath(SdfPath("/q"));
    ASSERT_TRUE(bool(plain));
    EXPECT_EQ(TfToken("Points"), plain->GetTypeName());
    EXPECT_FALSE(layer->HasSpec(SdfPath("/q").AppendProperty(TfToken("primvars:usdprimtype"))));
}

TEST(GeoToUSDAttributes, SpecialAttributesIgnoreTheAttributesPattern)
{
    GeoUsdConvertOptions options;
    options.attributes = "^usd*";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithPrimitiveString("usdkind", "component"));
    EXPECT_EQ(TfToken("component"), layer->GetPrimAtPath(kMesh)->GetKind());
}

TEST(GeoToUSDAttributes, XformCommonAPIWritesComponentOperations)
{
    GeoUsdConvertOptions options;
    options.useXformCommonAPI = true;
    const SdfLayerRefPtr layer = authoredWith(options, typedPoints("Xform"));
    const SdfPath p("/p");
    EXPECT_FALSE(layer->HasSpec(p.AppendProperty(TfToken("xformOp:transform"))));
    EXPECT_EQ(GfVec3d(1., 2., 3.), defaultOf<GfVec3d>(layer, p.AppendProperty(TfToken("xformOp:translate"))));
    EXPECT_EQ(GfVec3f(0.f, 0.f, 0.f), defaultOf<GfVec3f>(layer, p.AppendProperty(TfToken("xformOp:rotateXYZ"))));
    EXPECT_EQ(GfVec3f(1.f, 1.f, 1.f), defaultOf<GfVec3f>(layer, p.AppendProperty(TfToken("xformOp:scale"))));
    EXPECT_EQ(VtTokenArray({ TfToken("xformOp:translate"), TfToken("xformOp:rotateXYZ"), TfToken("xformOp:scale") }),
              defaultOf<VtTokenArray>(layer, p.AppendProperty(TfToken("xformOpOrder"))));
}

TEST(GeoToUSDAttributes, XformCommonAPIKeepsAShearedInstanceAsAMatrix)
{
    GeoDetailBuilder inner;
    const GeoOffset first = inner.appendPoints(4);
    GeoOffset corners[4];
    for (int i = 0; i < 4; ++i) {
        inner.setPointPosition(first + i, double(i % 2), double(i / 2), 0.);
        corners[i] = first + kQuad[i];
    }
    inner.appendPrimitive(eGeoPrimitivePolygon, corners);
    const GeoDetailConstPtr contained = std::make_shared<const GeoDetail>(inner.finish());
    GfMatrix4d sheared(1.);
    sheared.SetRow(1, GfVec4d(0.5, 1., 0., 0.));
    GeoDetailBuilder b;
    for (const GfMatrix4d& m : { GfMatrix4d(1.), sheared }) {
        geoAppendPackedGeometry(b, b.appendPoints(1), contained, geoMatrixFromUsd(m));
    }
    GeoUsdConvertOptions options;
    options.useXformCommonAPI = true;
    options.packedMode = eGeoUsdPackedNativeInstances;
    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), options);
    EXPECT_TRUE(hasWarning(convert, "XformCommonAPI cannot hold"));
    const SdfLayerRefPtr layer = authoredBy(convert);
    std::vector<SdfPath> instances;
    layer->Traverse(SdfPath::AbsoluteRootPath(), [&](const SdfPath& path) {
        if (path.IsPrimPath() && path.GetName().rfind("instance_", 0) == 0) {
            instances.push_back(path);
        }
    });
    std::sort(instances.begin(), instances.end());
    ASSERT_EQ(size_t(2), instances.size());
    EXPECT_TRUE(layer->HasSpec(instances[0].AppendProperty(TfToken("xformOp:translate"))));
    EXPECT_FALSE(layer->HasSpec(instances[0].AppendProperty(TfToken("xformOp:transform"))));
    EXPECT_TRUE(layer->HasSpec(instances[1].AppendProperty(TfToken("xformOp:transform"))));
    EXPECT_FALSE(layer->HasSpec(instances[1].AppendProperty(TfToken("xformOp:translate"))));
}

TEST(GeoToUSDAttributes, XformCommonAPIUsesAMatrixOnEveryFrameWhenOneFrameShears)
{
    GfMatrix4d sheared(1.);
    sheared.SetRow(1, GfVec4d(0.5, 1., 0., 0.));
    GfMatrix4d moved(1.);
    moved.SetTranslateOnly(GfVec3d(2., 0., 0.));
    const std::vector<GfMatrix4d> frames = { GfMatrix4d(1.), sheared, moved };
    for (GeoUsdPackedModeEnum mode : { eGeoUsdPackedNativeInstances, eGeoUsdPackedCreateXforms }) {
        GeoUsdConvertOptions options;
        options.useXformCommonAPI = true;
        options.packedMode = mode;
        std::vector<std::unique_ptr<const GeoUsdConvert>> converts;
        std::vector<const GeoUsdConvert*> range;
        for (const GfMatrix4d& m : frames) {
            converts.push_back(std::make_unique<const GeoUsdConvert>(quadPackedAt({ m }), options));
            range.push_back(converts.back().get());
        }
        EXPECT_TRUE(converts.front()->matrixTransforms().empty());
        options.matrixTransforms = geoUsdRangeMatrixTransforms(range);
        ASSERT_EQ(size_t(1), options.matrixTransforms.size());
        SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("animated.usda");
        for (std::size_t i = 0; i < frames.size(); ++i) {
            const GeoUsdConvert convert(quadPackedAt({ frames[i] }), options);
            EXPECT_TRUE(hasWarning(convert, "XformCommonAPI cannot hold"));
            EXPECT_EQ(options.matrixTransforms, convert.matrixTransforms());
            std::string err;
            ASSERT_TRUE(convert.author(layer, UsdTimeCode(double(i + 1)), &err)) << err;
        }
        const std::vector<SdfPath> matrices = expectOpsMatchOrder(layer);
        ASSERT_EQ(size_t(1), matrices.size());
        EXPECT_EQ(options.matrixTransforms.front(), matrices.front().GetPrimPath());
        EXPECT_EQ((std::set<double> { 1., 2., 3. }), layer->ListTimeSamplesForPath(matrices.front()));
        VtValue last;
        ASSERT_TRUE(layer->QueryTimeSample(matrices.front(), 3., &last));
        EXPECT_EQ(moved, last.GetWithDefault<GfMatrix4d>());
    }
}

TEST(GeoToUSDAttributes, XformCommonAPIComponentsRebuildARotatedScaledMirroredTransform)
{
    GfMatrix4d scale(1.);
    scale.SetScale(GfVec3d(-2., 3., 0.5));
    GfMatrix4d rotate(1.);
    rotate.SetRotate(GfRotation(GfVec3d(1., 2., 3.).GetNormalized(), 37.));
    GfMatrix4d translate(1.);
    translate.SetTranslate(GfVec3d(4., -5., 6.));
    const GfMatrix4d m = scale * rotate * translate;
    GeoUsdConvertOptions options;
    options.useXformCommonAPI = true;
    options.packedMode = eGeoUsdPackedNativeInstances;
    const GeoUsdConvert convert(quadPackedAt({ m }), options);
    EXPECT_FALSE(hasWarning(convert, "XformCommonAPI cannot hold"));
    const SdfLayerRefPtr layer = authoredBy(convert);
    EXPECT_TRUE(expectOpsMatchOrder(layer).empty());
    SdfPath instance;
    layer->Traverse(SdfPath::AbsoluteRootPath(), [&](const SdfPath& path) {
        if (path.IsPrimPath() && path.GetName() == "instance_0") {
            instance = path;
        }
    });
    ASSERT_FALSE(instance.IsEmpty());
    const UsdStageRefPtr stage = UsdStage::Open(layer);
    GfMatrix4d local(1.);
    bool resets = false;
    ASSERT_TRUE(UsdGeomXformable(stage->GetPrimAtPath(instance)).GetLocalTransformation(&local, &resets, UsdTimeCode::Default()));
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            EXPECT_NEAR(m[row][column], local[row][column], 1e-5) << row << "," << column;
        }
    }
}

TEST(GeoToUSDAttributes, PolygonsAsSubdivisionSetsTheScheme)
{
    EXPECT_EQ(TfToken("none"), defaultOf<TfToken>(authoredWith(GeoUsdConvertOptions(), quadAt(0.)), meshProperty("subdivisionScheme")));
    GeoUsdConvertOptions options;
    options.polygonsAsSubdivision = true;
    EXPECT_EQ(TfToken("catmullClark"), defaultOf<TfToken>(authoredWith(options, quadAt(0.)), meshProperty("subdivisionScheme")));
}

TEST(GeoToUSDAttributes, PolygonsAsSubdivisionKeepsTheInputsOtherScheme)
{
    for (const char* scheme : { "loop", "none" }) {
        SdfLayerRefPtr input = SdfLayer::CreateAnonymous("input.usda");
        ASSERT_TRUE(input->ImportFromString(std::string("#usda 1.0\n"
                                                        "def Xform \"geo\"\n"
                                                        "{\n"
                                                        "    def Mesh \"mesh_0\"\n"
                                                        "    {\n"
                                                        "        int[] faceVertexCounts = [4]\n"
                                                        "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                                        "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                                        "        uniform token subdivisionScheme = \"")
                                            + scheme + "\"\n"
                                                       "    }\n"
                                                       "}\n"));
        const UsdStageRefPtr stage = UsdStage::Open(input);
        GeoUsdConvertOptions options;
        options.otherPrimitives = eGeoUsdOtherOverlay;
        options.polygonsAsSubdivision = true;
        options.placeAtSource = true;
        options.inputScene = geoUsdCaptureInputScene(stage, UsdTimeCode::Default(), std::vector<SdfPath> { kMesh }, std::vector<SdfPath>());
        const SdfLayerRefPtr layer = authoredBy(GeoUsdConvert(quadAt(0., "/geo/mesh_0"), options));
        if (std::string(scheme) == "loop") {
            EXPECT_FALSE(layer->HasSpec(meshProperty("subdivisionScheme")));
        } else {
            EXPECT_EQ(TfToken("catmullClark"), defaultOf<TfToken>(layer, meshProperty("subdivisionScheme")));
        }
    }
}

TEST(GeoToUSDAttributes, SubdivisionGroupSplitsAPrim)
{
    GeoDetailBuilder b;
    addTwoQuads(b);
    GeoAttribute& path = addAttribute(b, eGeoAttribClassPrimitive, "path", eGeoStorageString);
    path.setString(0, "/geo/m");
    path.setString(1, "/geo/m");
    b.addGroup(eGeoAttribClassPrimitive, "smooth").add(GeoOffset(0));
    GeoUsdConvertOptions options;
    options.polygonsAsSubdivision = true;
    options.subdivisionGroup = "smooth";
    options.pathAttributes = { "path" };
    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), options);
    EXPECT_TRUE(hasWarning(convert, "Polygons and subdivision surfaces share the path"));
    const SdfLayerRefPtr layer = authoredBy(convert);
    const std::vector<SdfPath> meshes = primsOfType(layer, "Mesh");
    ASSERT_EQ(size_t(2), meshes.size());
    std::multiset<TfToken> schemes;
    for (const SdfPath& mesh : meshes) {
        schemes.insert(defaultOf<TfToken>(layer, mesh.AppendProperty(TfToken("subdivisionScheme"))));
        EXPECT_EQ(VtIntArray({ 4 }), defaultOf<VtIntArray>(layer, mesh.AppendProperty(TfToken("faceVertexCounts"))));
    }
    EXPECT_EQ(std::multiset<TfToken>({ TfToken("catmullClark"), TfToken("none") }), schemes);
}

TEST(GeoToUSDAttributes, ReversePolygonsReversesEachFaceAndFlipsTheOrientation)
{
    const SdfLayerRefPtr plain = authoredWith(GeoUsdConvertOptions(), quadAt(0.));
    EXPECT_EQ(VtIntArray({ 0, 1, 2, 3 }), defaultOf<VtIntArray>(plain, meshProperty("faceVertexIndices")));
    EXPECT_FALSE(plain->HasSpec(meshProperty("orientation")));
    GeoUsdConvertOptions options;
    options.reversePolygons = true;
    const SdfLayerRefPtr layer = authoredWith(options, quadAt(0.));
    EXPECT_EQ(VtIntArray({ 3, 2, 1, 0 }), defaultOf<VtIntArray>(layer, meshProperty("faceVertexIndices")));
    EXPECT_EQ(TfToken("leftHanded"), defaultOf<TfToken>(layer, meshProperty("orientation")));
}

TEST(GeoToUSDAttributes, ReversePolygonsDoesNothingWithoutTopology)
{
    GeoUsdConvertOptions options;
    options.reversePolygons = true;
    options.topology = eGeoUsdTopologyNone;
    options.pathAttributes = { "path" };
    const GeoUsdConvert convert(quadAt(0.), options);
    EXPECT_TRUE(hasWarning(convert, "Reverse Polygon Vertex Ordering has no effect"));
    const SdfLayerRefPtr layer = authoredBy(convert);
    EXPECT_FALSE(layer->HasSpec(meshProperty("orientation")));
    GeoUsdConvertOptions plain;
    plain.topology = eGeoUsdTopologyNone;
    plain.pathAttributes = { "path" };
    EXPECT_EQ(layerText(authoredWith(plain, quadAt(0.))), layerText(layer));
}

TEST(GeoToUSDAttributes, SetMissingWidthsOffLeavesPointsWithoutWidths)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(2);
    b.setPointPosition(first, 0., 0., 0.);
    b.setPointPosition(first + 1, 1., 0., 0.);
    GeoAttribute& path = addAttribute(b, eGeoAttribClassPoint, "path", eGeoStorageString);
    path.setString(0, "/pts");
    path.setString(1, "/pts");
    const GeoDetailConstPtr points = std::make_shared<const GeoDetail>(b.finish());
    const SdfPath widths("/pts.widths");
    GeoUsdConvertOptions options;
    options.defaultPointWidth = 0.25;
    EXPECT_EQ(VtFloatArray({ 0.25f }), defaultOf<VtFloatArray>(authoredWith(options, points), widths));
    options.setMissingWidths = false;
    EXPECT_FALSE(authoredWith(options, points)->HasSpec(widths));
}

TEST(GeoToUSDAttributes, SetMissingWidthsCoversCurves)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(3);
    GeoOffset vertices[3];
    for (int i = 0; i < 3; ++i) {
        b.setPointPosition(first + i, double(i), 0., 0.);
        vertices[i] = first + i;
    }
    b.appendPrimitive(eGeoPrimitivePolyline, vertices);
    GeoAttribute& path = addAttribute(b, eGeoAttribClassPrimitive, "path", eGeoStorageString);
    path.setString(0, "/crv");
    const GeoDetailConstPtr curves = std::make_shared<const GeoDetail>(b.finish());
    const SdfPath widths("/crv.widths");
    GeoUsdConvertOptions options;
    options.defaultPointWidth = 0.25;
    EXPECT_EQ(VtFloatArray({ 0.25f }), defaultOf<VtFloatArray>(authoredWith(options, curves), widths));
    options.setMissingWidths = false;
    EXPECT_FALSE(authoredWith(options, curves)->HasSpec(widths));
}

TEST(GeoToUSDAttributes, SetDefaultPrimitiveNamesThePathPrefixRoot)
{
    EXPECT_EQ(TfToken(), authoredWith(GeoUsdConvertOptions(), quadAt(0.))->GetDefaultPrim());
    GeoUsdConvertOptions options;
    options.setDefaultPrim = true;
    EXPECT_EQ(TfToken("geo"), authoredWith(options, quadAt(0.))->GetDefaultPrim());
}

TEST(GeoToUSDAttributes, ConstantAttributesTakeTheFirstElement)
{
    GeoUsdConvertOptions options;
    options.constantAttributes = "Cd";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    const SdfAttributeSpecHandle cd = layer->GetAttributeAtPath(meshProperty("primvars:displayColor"));
    ASSERT_TRUE(bool(cd));
    EXPECT_EQ(TfToken("constant"), cd->GetField(TfToken("interpolation")).GetWithDefault<TfToken>());
    EXPECT_EQ(VtVec3fArray({ GfVec3f(0.f, 0.5f, 1.f) }), cd->GetDefaultValue().GetWithDefault<VtVec3fArray>());
}

TEST(GeoToUSDAttributes, SingleValueAttributesAuthorAScalar)
{
    GeoUsdConvertOptions options;
    options.singleValueAttributes = "name flag tex";
    options.assetPathAttributes = "tex";
    options.indexedAttributes = "name";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    const SdfAttributeSpecHandle name = layer->GetAttributeAtPath(meshProperty("primvars:name"));
    ASSERT_TRUE(bool(name));
    EXPECT_EQ(SdfValueTypeNames->String, name->GetTypeName());
    EXPECT_EQ(TfToken("constant"), name->GetField(TfToken("interpolation")).GetWithDefault<TfToken>());
    EXPECT_EQ(std::string("a"), name->GetDefaultValue().GetWithDefault<std::string>());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:name:indices")));
    const SdfAttributeSpecHandle flag = layer->GetAttributeAtPath(meshProperty("primvars:flag"));
    ASSERT_TRUE(bool(flag));
    EXPECT_EQ(SdfValueTypeNames->Int, flag->GetTypeName());
    EXPECT_EQ(0, flag->GetDefaultValue().GetWithDefault<int>(-1));
    const SdfAttributeSpecHandle tex = layer->GetAttributeAtPath(meshProperty("primvars:tex"));
    ASSERT_TRUE(bool(tex));
    EXPECT_EQ(SdfValueTypeNames->Asset, tex->GetTypeName());
    EXPECT_EQ(std::string("textures/wood.png"), tex->GetDefaultValue().GetWithDefault<SdfAssetPath>().GetAssetPath());
}

TEST(GeoToUSDAttributes, SubsetAttributesSplitTheMeshByValue)
{
    GeoUsdConvertOptions options;
    options.subsetAttributes = "part";
    const SdfLayerRefPtr layer = authoredWith(options, twoQuadsWithStrings("part", "left", "right"));
    EXPECT_EQ(TfToken("partition"), defaultOf<TfToken>(layer, meshProperty("subsetFamily:part:familyType")));
    const SdfPath left = kMesh.AppendChild(TfToken("left"));
    const SdfPrimSpecHandle subset = layer->GetPrimAtPath(left);
    ASSERT_TRUE(bool(subset));
    EXPECT_EQ(TfToken("GeomSubset"), subset->GetTypeName());
    EXPECT_EQ(std::string("left"), customDataValue(subset, "partitionValue").Get<std::string>());
    EXPECT_EQ(TfToken("part"), defaultOf<TfToken>(layer, left.AppendProperty(TfToken("familyName"))));
    EXPECT_EQ(TfToken("face"), defaultOf<TfToken>(layer, left.AppendProperty(TfToken("elementType"))));
    EXPECT_EQ(VtIntArray({ 0 }), defaultOf<VtIntArray>(layer, left.AppendProperty(TfToken("indices"))));
    EXPECT_EQ(VtIntArray({ 1 }), defaultOf<VtIntArray>(layer, kMesh.AppendChild(TfToken("right")).AppendProperty(TfToken("indices"))));
    EXPECT_TRUE(layer->HasSpec(meshProperty("primvars:part")));
}

TEST(GeoToUSDAttributes, SubsetAttributeNamesSkipChildPrims)
{
    GeoDetailBuilder b;
    addTwoQuads(b);
    GeoAttribute& path = addAttribute(b, eGeoAttribClassPrimitive, "path", eGeoStorageString);
    path.setString(0, "/m");
    path.setString(1, "/m/left");
    GeoAttribute& part = addAttribute(b, eGeoAttribClassPrimitive, "part", eGeoStorageString);
    part.setString(0, "left");
    part.setString(1, "");
    GeoUsdConvertOptions options;
    options.subsetAttributes = "part";
    const SdfLayerRefPtr layer = authoredWith(options, std::make_shared<const GeoDetail>(b.finish()));
    const SdfPrimSpecHandle child = layer->GetPrimAtPath(SdfPath("/m/left"));
    ASSERT_TRUE(bool(child));
    EXPECT_EQ(TfToken("Mesh"), child->GetTypeName());
    const SdfPrimSpecHandle subset = layer->GetPrimAtPath(SdfPath("/m/left_1"));
    ASSERT_TRUE(bool(subset));
    EXPECT_EQ(TfToken("GeomSubset"), subset->GetTypeName());
    EXPECT_EQ(std::string("left"), customDataValue(subset, "partitionValue").Get<std::string>());
}

TEST(GeoToUSDAttributes, SubsetAttributesLeaveEmptyValuesOutOfTheFamily)
{
    GeoUsdConvertOptions options;
    options.subsetAttributes = "part";
    options.prefixSubsets = true;
    const SdfLayerRefPtr layer = authoredWith(options, twoQuadsWithStrings("part", "", "right"));
    EXPECT_EQ(TfToken("nonOverlapping"), defaultOf<TfToken>(layer, meshProperty("subsetFamily:part:familyType")));
    EXPECT_FALSE(layer->HasSpec(kMesh.AppendChild(TfToken("right"))));
    EXPECT_EQ(VtIntArray({ 1 }), defaultOf<VtIntArray>(layer, kMesh.AppendChild(TfToken("part_right")).AppendProperty(TfToken("indices"))));
}

TEST(GeoToUSDAttributes, IntegerSubsetAttributesArePrefixed)
{
    GeoDetailBuilder b;
    addTwoQuads(b);
    GeoAttribute& id = addAttribute(b, eGeoAttribClassPrimitive, "id", eGeoStorageInt32);
    id.set<std::int32_t>(0, 3);
    id.set<std::int32_t>(1, 3);
    GeoUsdConvertOptions options;
    options.subsetAttributes = "id";
    const SdfLayerRefPtr layer = authoredWith(options, std::make_shared<const GeoDetail>(b.finish()));
    const SdfPrimSpecHandle subset = layer->GetPrimAtPath(kMesh.AppendChild(TfToken("id_3")));
    ASSERT_TRUE(bool(subset));
    EXPECT_EQ(3, customDataValue(subset, "partitionValue").Get<int>());
    EXPECT_EQ(VtIntArray({ 0, 1 }), defaultOf<VtIntArray>(layer, subset->GetPath().AppendProperty(TfToken("indices"))));
}

TEST(GeoToUSDAttributes, SubsetGroupsChooseTheGroupsWritten)
{
    const GeoDetailConstPtr detail = twoQuadsWithMaterials("", "", nullptr, "sel");
    const SdfPath sel = kMesh.AppendChild(TfToken("sel"));
    EXPECT_TRUE(authoredWith(GeoUsdConvertOptions(), detail)->HasSpec(sel));
    GeoUsdConvertOptions options;
    options.subsetGroups = "other";
    EXPECT_FALSE(authoredWith(options, detail)->HasSpec(sel));
}

TEST(GeoToUSDAttributes, CustomAttributesHaveNoNamespace)
{
    GeoUsdConvertOptions options;
    options.customAttributes = "flag Cd";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:flag")));
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:displayColor")));
    for (const char* name : { "flag", "Cd" }) {
        const SdfAttributeSpecHandle attr = layer->GetAttributeAtPath(meshProperty(name));
        ASSERT_TRUE(bool(attr)) << name;
        EXPECT_TRUE(attr->IsCustom()) << name;
        EXPECT_FALSE(attr->HasField(TfToken("interpolation"))) << name;
    }
}

TEST(GeoToUSDAttributes, TranslateUvToStOffKeepsTheName)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(4);
    GeoOffset corners[4];
    for (int i = 0; i < 4; ++i) {
        b.setPointPosition(first + i, double(i % 2), double(i / 2), 0.);
        corners[i] = first + kQuad[i];
    }
    b.appendPrimitive(eGeoPrimitivePolygon, corners);
    addAttribute(b, eGeoAttribClassPoint, "uv", eGeoStorageFloat32, 2);
    const GeoDetailConstPtr detail = std::make_shared<const GeoDetail>(b.finish());
    SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), detail);
    EXPECT_TRUE(layer->HasSpec(meshProperty("primvars:st")));
    GeoUsdConvertOptions options;
    options.translateUvToSt = false;
    layer = authoredWith(options, detail);
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:st")));
    EXPECT_TRUE(layer->HasSpec(meshProperty("primvars:uv")));
}

TEST(GeoToUSDAttributes, NonStringRelationshipAttributesAreWrittenAsPrimvars)
{
    GeoUsdConvertOptions options;
    options.relationshipAttributes = "flag";
    const SdfLayerRefPtr layer = authoredWith(options, quadWithAttributes());
    EXPECT_TRUE(layer->HasSpec(meshProperty("primvars:flag")));
    EXPECT_FALSE(bool(layer->GetRelationshipAtPath(meshProperty("flag"))));
}

TEST(GeoToUSDAttributes, MaterialReferenceNamesSkipTakenChildren)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), twoQuadsWithMaterials("", "", "looks/wood.usda", "material_0"));
    const SdfPrimSpecHandle group = layer->GetPrimAtPath(kMesh.AppendChild(TfToken("material_0")));
    ASSERT_TRUE(bool(group));
    EXPECT_EQ(TfToken("GeomSubset"), group->GetTypeName());
    const SdfPath material = kMesh.AppendChild(TfToken("material_1"));
    const SdfPrimSpecHandle prim = layer->GetPrimAtPath(material);
    ASSERT_TRUE(bool(prim));
    EXPECT_EQ(TfToken("Material"), prim->GetTypeName());
    EXPECT_EQ(material, bindingTarget(layer, kMesh));
}

TEST(GeoToUSDAttributes, UsdSpecializesAddsSpecializeArcs)
{
    const SdfLayerRefPtr layer = authoredWith(GeoUsdConvertOptions(), quadWithPrimitiveString("usdspecializes", "/classes/a,/classes/b"));
    const SdfPrimSpecHandle prim = layer->GetPrimAtPath(kMesh);
    ASSERT_TRUE(bool(prim));
    EXPECT_EQ(SdfPathVector({ SdfPath("/classes/a"), SdfPath("/classes/b") }), prim->GetSpecializesList().GetPrependedItems());
    EXPECT_FALSE(layer->HasSpec(meshProperty("primvars:usdspecializes")));
}

TEST(GeoToUSDAttributes, UsdPrimTypeOnAMeshWarns)
{
    const GeoUsdConvert convert(quadWithPrimitiveString("usdprimtype", "Sphere"), GeoUsdConvertOptions());
    EXPECT_TRUE(hasWarning(convert, "only gives a type to a point"));
    const SdfLayerRefPtr layer = authoredBy(convert);
    const SdfPrimSpecHandle prim = layer->GetPrimAtPath(kMesh);
    ASSERT_TRUE(bool(prim));
    EXPECT_EQ(TfToken("Mesh"), prim->GetTypeName());
}

TEST(GeoToUSDAttributes, UsdInstancerPathAndPrototypesPathPlaceTheInstancer)
{
    const GeoUsdConvert convert(packedQuads({ { "/inst", "/protos" }, { "/inst", "/protos" } }), GeoUsdConvertOptions());
    const SdfLayerRefPtr layer = authoredBy(convert);
    const SdfPrimSpecHandle instancer = layer->GetPrimAtPath(SdfPath("/inst"));
    ASSERT_TRUE(bool(instancer));
    EXPECT_EQ(TfToken("PointInstancer"), instancer->GetTypeName());
    EXPECT_TRUE(layer->HasSpec(SdfPath("/protos/proto_0")));
    EXPECT_FALSE(layer->HasSpec(SdfPath("/inst/Prototypes")));
    EXPECT_FALSE(layer->HasSpec(SdfPath("/inst.primvars:usdinstancerpath")));
    EXPECT_FALSE(layer->HasSpec(SdfPath("/inst.primvars:usdprototypespath")));
}

TEST(GeoToUSDAttributes, SharedPrototypesPathWarnsAndFallsBack)
{
    const GeoUsdConvert convert(packedQuads({ { "/a", "/protos" }, { "/b", "/protos" } }), GeoUsdConvertOptions());
    EXPECT_TRUE(hasWarning(convert, "is already used by another prim"));
    const SdfLayerRefPtr layer = authoredBy(convert);
    EXPECT_TRUE(layer->HasSpec(SdfPath("/protos/proto_0")));
    EXPECT_EQ(size_t(1), size_t(layer->HasSpec(SdfPath("/a/Prototypes"))) + size_t(layer->HasSpec(SdfPath("/b/Prototypes"))));
}

TEST(GeoToUSDAttributes, AncestorPrototypesPathWarnsAndFallsBack)
{
    const GeoUsdConvert convert(packedQuads({ { "/inst/deep", "/inst" } }), GeoUsdConvertOptions());
    EXPECT_TRUE(hasWarning(convert, "cannot hold the prototypes"));
    const SdfLayerRefPtr layer = authoredBy(convert);
    EXPECT_TRUE(layer->HasSpec(SdfPath("/inst/deep/Prototypes/proto_0")));
}

namespace {
// A quad with Cd on its points and a colour named @p vertexName on its vertices.
GeoDetailConstPtr
quadWithPointAndVertexColours(const char* vertexName)
{
    GeoDetailBuilder b(*quadAt(0.));
    GeoAttribute& points = addAttribute(b, eGeoAttribClassPoint, "Cd", eGeoStorageFloat32, 3);
    GeoAttribute& vertices = addAttribute(b, eGeoAttribClassVertex, vertexName, eGeoStorageFloat32, 3);
    for (std::size_t i = 0; i < 4; ++i) {
        const float p[3] = { 1.f, 0.f, 0.f };
        const float v[3] = { 0.f, 0.25f * float(i), 1.f };
        points.setTuple<float>(i, std::span<const float>(p, 3));
        vertices.setTuple<float>(i, std::span<const float>(v, 3));
    }

    return std::make_shared<const GeoDetail>(b.finish());
}
} // anonymous namespace

TEST(GeoToUSDAttributes, AnAttributeOnVerticesAndPointsExportsItsVerticesWithoutAWarning)
{
    GeoUsdConvertOptions options;
    options.pathAttributes = { "path" };
    const GeoUsdConvert convert(quadWithPointAndVertexColours("Cd"), options);
    EXPECT_FALSE(hasWarning(convert, "already fills"));
    const SdfLayerRefPtr layer = authoredBy(convert);
    const SdfAttributeSpecHandle colour = layer->GetAttributeAtPath(meshProperty("primvars:displayColor"));
    ASSERT_TRUE(bool(colour));
    EXPECT_EQ(TfToken("faceVarying"), colour->GetField(TfToken("interpolation")).GetWithDefault<TfToken>());
}

TEST(GeoToUSDAttributes, TwoAttributesFillingOnePropertyStillWarn)
{
    GeoUsdConvertOptions options;
    options.pathAttributes = { "path" };
    const GeoUsdConvert convert(quadWithPointAndVertexColours("displayColor"), options);
    EXPECT_TRUE(hasWarning(convert, "already fills"));
}
