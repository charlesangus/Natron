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

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/reference.h>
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
// (an empty string leaves it unbound), and the reference attributes when given.
GeoDetailConstPtr
twoQuadsWithMaterials(const char* first,
                      const char* second,
                      const char* refFile = nullptr)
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
    options.inputScene = geoUsdCaptureInputScene(stage, UsdTimeCode::Default(), std::vector<SdfPath>(), std::vector<SdfPath>(), std::vector<SdfPath> { SdfPath("/donor") });
    const GeoUsdConvert convert(twoQuadsWithMaterials("/donor", "/donor"), options);
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("copied.usda");
    std::string err;
    ASSERT_TRUE(convert.author(layer, UsdTimeCode::Default(), &err)) << err;
    EXPECT_EQ(SdfPath("/mats/wood"), bindingTarget(layer, kMesh));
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
