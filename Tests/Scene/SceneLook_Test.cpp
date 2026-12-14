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
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QTemporaryDir>

#include "Engine/Nodes/Scene/SceneLook.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kGeometry = R"usda(
def Xform "chair" (
    kind = "component"
)
{
    def Mesh "seat"
    {
        int[] faceVertexCounts = [3, 3]
        int[] faceVertexIndices = [0, 1, 2, 0, 2, 3]
        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]

        def GeomSubset "top"
        {
            uniform token elementType = "face"
            uniform token familyName = "materialBind"
            int[] indices = [0]
        }
    }

    def Mesh "leg1"
    {
        def Mesh "inner"
        {
        }
    }

    def Mesh "leg2"
    {
    }
}
)usda";

const char* const kLook = R"usda(
over "chair"
{
    over "seat" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </chair/mtl/wood>
        rel material:binding:full = </chair/mtl/wood> (
            bindMaterialAs = "weakerThanDescendants"
        )
        rel material:binding:preview = </chair/mtl/wood_preview> (
            bindMaterialAs = "strongerThanDescendants"
        )

        over "top" (
            prepend apiSchemas = ["MaterialBindingAPI"]
        )
        {
            rel material:binding = </chair/mtl/paint>
        }
    }

    def Scope "mtl"
    {
        def Material "wood"
        {
            token outputs:surface.connect = </chair/mtl/wood/surface.outputs:surface>

            def Shader "surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0.5, 0.25, 0.125)
                float inputs:roughness.timeSamples = {
                    1: 0.25,
                    10: 0.75,
                }
                token outputs:surface
            }
        }

        def Material "wood_preview"
        {
        }

        def Material "paint"
        {
        }

        def Material "unused"
        {
        }
    }
}
)usda";

const char* const kCollectionLook = R"usda(
over "chair" (
    prepend apiSchemas = ["CollectionAPI:legs", "CollectionAPI:others", "CollectionAPI:unrelated", "MaterialBindingAPI"]
)
{
    reorder properties = ["material:binding:collection:legs", "material:binding:collection:inner"]
    uniform token collection:legs:expansionRule = "expandPrims"
    rel collection:legs:excludes = </chair/leg1/inner>
    rel collection:legs:includes = [</chair/leg1>, </chair.collection:others>]
    uniform bool collection:others:includeRoot = 0
    rel collection:others:includes = </chair/leg2>
    rel collection:unrelated:includes = </chair/seat>
    rel material:binding:collection:inner = [</chair.collection:others>, </chair/mtl/metal_preview>]
    rel material:binding:collection:legs = [</chair.collection:legs>, </chair/mtl/metal>] (
        bindMaterialAs = "strongerThanDescendants"
    )
    rel material:binding:collection:preview:legs = [</chair.collection:legs>, </chair/mtl/metal_preview>]

    def Scope "mtl"
    {
        def Material "metal"
        {
        }

        def Material "metal_preview"
        {
        }
    }
}
)usda";

const char* const kSharedLook = R"usda(
def Scope "materials"
{
    def Material "steel"
    {
        token outputs:surface.connect = </materials/steel/surface.outputs:surface>

        def Shader "surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            token outputs:surface
        }
    }
}

over "chair"
{
    over "seat" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </materials/steel>
    }
}
)usda";

const char* const kCollidingLook = R"usda(
def Scope "lib1"
{
    def Material "steel"
    {
    }

    def Material "wood"
    {
    }
}

def Scope "lib2"
{
    def Material "steel"
    {
    }
}

over "chair"
{
    def Scope "mtl"
    {
        def Material "wood"
        {
        }
    }

    over "seat" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </lib1/steel>
        rel material:binding:full = </lib1/wood>
        rel material:binding:preview = </lib2/steel>
    }
}
)usda";

PXR_NS::SdfLayerRefPtr
layerFrom(const std::string& body)
{
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");

    if (!layer->ImportFromString("#usda 1.0\n" + body)) {
        ADD_FAILURE() << "the layer does not parse:\n"
                      << body;
    }

    return layer;
}

// layers composed as sublayers, strongest first. The stage keeps them alive.
PXR_NS::UsdStageRefPtr
stageOf(const std::vector<PXR_NS::SdfLayerRefPtr>& layers)
{
    const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    std::vector<std::string> identifiers;

    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        identifiers.push_back(layer->GetIdentifier());
    }
    root->SetSubLayerPaths(identifiers);

    return PXR_NS::UsdStage::Open(root);
}

struct Asset {
    PXR_NS::SdfLayerRefPtr geometry;
    PXR_NS::SdfLayerRefPtr look;
    PXR_NS::UsdStageRefPtr stage;
};

Asset
assetWith(const std::string& look)
{
    Asset asset;

    asset.geometry = layerFrom(kGeometry);
    asset.look = layerFrom(look);
    asset.stage = stageOf({ asset.look, asset.geometry });

    return asset;
}

PXR_NS::SdfLayerRefPtr
bake(const PXR_NS::UsdStageRefPtr& stage,
     const LookBakeOptions& options,
     LookReport* report)
{
    std::string error;
    const PXR_NS::SdfLayerRefPtr look = SceneLook::bakeLook(stage, options, report, &error);

    EXPECT_TRUE(static_cast<bool>(look)) << error;

    return look;
}

LookBakeOptions
chairOptions()
{
    LookBakeOptions options;

    options.root = PXR_NS::SdfPath("/chair");

    return options;
}

std::string
boundTo(const PXR_NS::UsdStageRefPtr& stage,
        const std::string& path,
        const PXR_NS::TfToken& purpose = PXR_NS::UsdShadeTokens->allPurpose)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    if (!prim) {
        return "no prim at " + path;
    }

    return PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(purpose).GetPath().GetString();
}

std::vector<std::string>
strings(const std::vector<PXR_NS::SdfPath>& paths)
{
    std::vector<std::string> result;

    for (const PXR_NS::SdfPath& path : paths) {
        result.push_back(path.GetString());
    }

    return result;
}

std::vector<std::string>
targetsOf(const PXR_NS::SdfLayerRefPtr& layer,
          const std::string& path,
          const PXR_NS::TfToken& field = PXR_NS::SdfFieldKeys->TargetPaths)
{
    const PXR_NS::SdfPropertySpecHandle spec = layer->GetPropertyAtPath(PXR_NS::SdfPath(path));

    if (!spec) {
        return std::vector<std::string>(1, "no spec at " + path);
    }
    const PXR_NS::VtValue value = spec->GetInfo(field);
    if (!value.IsHolding<PXR_NS::SdfPathListOp>()) {
        return std::vector<std::string>(1, "no path list at " + path);
    }

    return strings(value.UncheckedGet<PXR_NS::SdfPathListOp>().GetExplicitItems());
}

PXR_NS::VtValue
infoOf(const PXR_NS::SdfLayerRefPtr& layer,
       const std::string& path,
       const PXR_NS::TfToken& field)
{
    const PXR_NS::SdfSpecHandle spec = layer->GetObjectAtPath(PXR_NS::SdfPath(path));

    return spec ? spec->GetInfo(field) : PXR_NS::VtValue();
}

bool
hasSpec(const PXR_NS::SdfLayerRefPtr& layer,
        const std::string& path)
{
    return static_cast<bool>(layer->GetObjectAtPath(PXR_NS::SdfPath(path)));
}

PXR_NS::TfTokenVector
prependedSchemas(const PXR_NS::SdfLayerRefPtr& layer,
                 const std::string& path)
{
    const PXR_NS::VtValue value = infoOf(layer, path, PXR_NS::UsdTokens->apiSchemas);

    return value.IsHolding<PXR_NS::SdfTokenListOp>() ? value.UncheckedGet<PXR_NS::SdfTokenListOp>().GetPrependedItems() : PXR_NS::TfTokenVector();
}

bool
contains(const PXR_NS::TfTokenVector& tokens,
         const std::string& token)
{
    return std::find(tokens.begin(), tokens.end(), PXR_NS::TfToken(token)) != tokens.end();
}
} // anonymous namespace

TEST(SceneLook, BakeHoldsOnlyMaterialsAndBindings)
{
    Asset asset = assetWith(kLook);
    PXR_NS::VtDictionary customData;
    customData["natron:node"] = PXR_NS::VtValue(std::string("USDAssignMaterial1"));
    customData["keep"] = PXR_NS::VtValue(1);
    asset.look->GetPrimAtPath(PXR_NS::SdfPath("/chair/mtl/wood"))->SetInfo(PXR_NS::SdfFieldKeys->CustomData, PXR_NS::VtValue(customData));

    LookReport report;
    const PXR_NS::SdfLayerRefPtr look = bake(asset.stage, chairOptions(), &report);
    ASSERT_TRUE(static_cast<bool>(look));

    EXPECT_EQ(look->GetDefaultPrim(), PXR_NS::TfToken("chair"));
    EXPECT_EQ(strings(report.materials), (std::vector<std::string> { "/chair/mtl/paint", "/chair/mtl/unused", "/chair/mtl/wood", "/chair/mtl/wood_preview" }));
    EXPECT_TRUE(report.unresolvedMaterials.empty());
    EXPECT_TRUE(report.instanceProxyBindings.empty());

    look->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        const bool inMaterial = std::any_of(report.materials.begin(), report.materials.end(), [&path](const PXR_NS::SdfPath& material) {
            return path.HasPrefix(material);
        });
        if (inMaterial || path.IsAbsoluteRootPath()) {
            return;
        }
        if (path.IsPrimPath()) {
            EXPECT_EQ(look->GetPrimAtPath(path)->GetSpecifier(), PXR_NS::SdfSpecifierOver) << path.GetString();
        } else if (path.IsPropertyPath()) {
            EXPECT_EQ(path.GetName().rfind("material:binding", 0), 0u) << path.GetString();
        }
    });
    EXPECT_FALSE(hasSpec(look, "/chair/seat.points"));

    const PXR_NS::SdfPrimSpecHandle wood = look->GetPrimAtPath(PXR_NS::SdfPath("/chair/mtl/wood"));
    ASSERT_TRUE(static_cast<bool>(wood));
    EXPECT_EQ(wood->GetSpecifier(), PXR_NS::SdfSpecifierDef);
    EXPECT_EQ(wood->GetTypeName(), PXR_NS::TfToken("Material"));
    const PXR_NS::VtValue bakedCustomData = wood->GetInfo(PXR_NS::SdfFieldKeys->CustomData);
    ASSERT_TRUE(bakedCustomData.IsHolding<PXR_NS::VtDictionary>());
    EXPECT_EQ(bakedCustomData.UncheckedGet<PXR_NS::VtDictionary>().count("natron:node"), 0u);
    EXPECT_EQ(bakedCustomData.UncheckedGet<PXR_NS::VtDictionary>().count("keep"), 1u);

    EXPECT_EQ(infoOf(look, "/chair/mtl/wood/surface.inputs:diffuseColor", PXR_NS::SdfFieldKeys->Default), PXR_NS::VtValue(PXR_NS::GfVec3f(0.5f, 0.25f, 0.125f)));
    EXPECT_EQ(infoOf(look, "/chair/mtl/wood/surface.info:id", PXR_NS::SdfFieldKeys->Default), PXR_NS::VtValue(PXR_NS::TfToken("UsdPreviewSurface")));
    const PXR_NS::SdfPath roughness("/chair/mtl/wood/surface.inputs:roughness");
    EXPECT_EQ(look->ListTimeSamplesForPath(roughness).size(), 2u);
    PXR_NS::VtValue late;
    EXPECT_TRUE(look->QueryTimeSample(roughness, 10., &late));
    EXPECT_EQ(late, PXR_NS::VtValue(0.75f));
    EXPECT_EQ(targetsOf(look, "/chair/mtl/wood.outputs:surface", PXR_NS::SdfFieldKeys->ConnectionPaths), (std::vector<std::string> { "/chair/mtl/wood/surface.outputs:surface" }));
    EXPECT_EQ(targetsOf(look, "/chair/seat/top.material:binding"), (std::vector<std::string> { "/chair/mtl/paint" }));
    EXPECT_TRUE(contains(prependedSchemas(look, "/chair/seat/top"), "MaterialBindingAPI"));

    const PXR_NS::UsdStageRefPtr applied = stageOf({ look, layerFrom(kGeometry) });
    EXPECT_EQ(boundTo(applied, "/chair/seat"), "/chair/mtl/wood");
    EXPECT_EQ(boundTo(applied, "/chair/seat/top"), "/chair/mtl/paint");

    LookBakeOptions boundOnly = chairOptions();
    boundOnly.includeUnboundMaterials = false;
    LookReport boundReport;
    const PXR_NS::SdfLayerRefPtr boundLook = bake(asset.stage, boundOnly, &boundReport);
    ASSERT_TRUE(static_cast<bool>(boundLook));
    EXPECT_EQ(strings(boundReport.materials), (std::vector<std::string> { "/chair/mtl/paint", "/chair/mtl/wood", "/chair/mtl/wood_preview" }));
    EXPECT_FALSE(hasSpec(boundLook, "/chair/mtl/unused"));
}

TEST(SceneLook, BakeKeepsPurposesAndStrength)
{
    const Asset asset = assetWith(kLook);
    LookReport report;
    const PXR_NS::SdfLayerRefPtr look = bake(asset.stage, chairOptions(), &report);
    ASSERT_TRUE(static_cast<bool>(look));

    EXPECT_EQ(targetsOf(look, "/chair/seat.material:binding"), (std::vector<std::string> { "/chair/mtl/wood" }));
    EXPECT_EQ(targetsOf(look, "/chair/seat.material:binding:full"), (std::vector<std::string> { "/chair/mtl/wood" }));
    EXPECT_EQ(targetsOf(look, "/chair/seat.material:binding:preview"), (std::vector<std::string> { "/chair/mtl/wood_preview" }));
    // GetInfo returns the field's fallback when unauthored, so authorship is checked with HasInfo.
    ASSERT_TRUE(hasSpec(look, "/chair/seat.material:binding"));
    EXPECT_FALSE(look->GetObjectAtPath(PXR_NS::SdfPath("/chair/seat.material:binding"))->HasInfo(PXR_NS::UsdShadeTokens->bindMaterialAs));
    EXPECT_EQ(infoOf(look, "/chair/seat.material:binding:full", PXR_NS::UsdShadeTokens->bindMaterialAs), PXR_NS::VtValue(PXR_NS::UsdShadeTokens->weakerThanDescendants));
    EXPECT_EQ(infoOf(look, "/chair/seat.material:binding:preview", PXR_NS::UsdShadeTokens->bindMaterialAs), PXR_NS::VtValue(PXR_NS::UsdShadeTokens->strongerThanDescendants));
    EXPECT_TRUE(contains(prependedSchemas(look, "/chair/seat"), "MaterialBindingAPI"));

    const PXR_NS::UsdStageRefPtr applied = stageOf({ look, layerFrom(kGeometry) });
    EXPECT_EQ(boundTo(applied, "/chair/seat"), "/chair/mtl/wood");
    EXPECT_EQ(boundTo(applied, "/chair/seat", PXR_NS::UsdShadeTokens->full), "/chair/mtl/wood");
    EXPECT_EQ(boundTo(applied, "/chair/seat", PXR_NS::UsdShadeTokens->preview), "/chair/mtl/wood_preview");
    const PXR_NS::UsdRelationship preview = applied->GetPrimAtPath(PXR_NS::SdfPath("/chair/seat")).GetRelationship(PXR_NS::TfToken("material:binding:preview"));
    EXPECT_EQ(PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(preview), PXR_NS::UsdShadeTokens->strongerThanDescendants);
}

TEST(SceneLook, BakeCopiesCollectionBindings)
{
    const Asset asset = assetWith(kCollectionLook);
    LookReport report;
    const PXR_NS::SdfLayerRefPtr look = bake(asset.stage, chairOptions(), &report);
    ASSERT_TRUE(static_cast<bool>(look));

    EXPECT_TRUE(report.unresolvedCollections.empty());
    const PXR_NS::SdfPrimSpecHandle chair = look->GetPrimAtPath(PXR_NS::SdfPath("/chair"));
    ASSERT_TRUE(static_cast<bool>(chair));
    EXPECT_EQ(chair->GetSpecifier(), PXR_NS::SdfSpecifierOver);
    const PXR_NS::TfTokenVector schemas = prependedSchemas(look, "/chair");
    EXPECT_TRUE(contains(schemas, "MaterialBindingAPI"));
    EXPECT_TRUE(contains(schemas, "CollectionAPI:legs"));
    EXPECT_TRUE(contains(schemas, "CollectionAPI:others"));
    EXPECT_FALSE(contains(schemas, "CollectionAPI:unrelated"));
    EXPECT_FALSE(hasSpec(look, "/chair.collection:unrelated:includes"));

    EXPECT_EQ(targetsOf(look, "/chair.collection:legs:includes"), (std::vector<std::string> { "/chair/leg1", "/chair.collection:others" }));
    EXPECT_EQ(targetsOf(look, "/chair.collection:legs:excludes"), (std::vector<std::string> { "/chair/leg1/inner" }));
    EXPECT_EQ(infoOf(look, "/chair.collection:legs:expansionRule", PXR_NS::SdfFieldKeys->Default), PXR_NS::VtValue(PXR_NS::UsdTokens->expandPrims));
    EXPECT_EQ(infoOf(look, "/chair.collection:others:includeRoot", PXR_NS::SdfFieldKeys->Default), PXR_NS::VtValue(false));
    EXPECT_EQ(targetsOf(look, "/chair.collection:others:includes"), (std::vector<std::string> { "/chair/leg2" }));
    EXPECT_EQ(targetsOf(look, "/chair.material:binding:collection:legs"), (std::vector<std::string> { "/chair.collection:legs", "/chair/mtl/metal" }));
    EXPECT_EQ(targetsOf(look, "/chair.material:binding:collection:preview:legs"), (std::vector<std::string> { "/chair.collection:legs", "/chair/mtl/metal_preview" }));
    EXPECT_EQ(infoOf(look, "/chair.material:binding:collection:legs", PXR_NS::UsdShadeTokens->bindMaterialAs), PXR_NS::VtValue(PXR_NS::UsdShadeTokens->strongerThanDescendants));

    const PXR_NS::UsdStageRefPtr applied = stageOf({ look, layerFrom(kGeometry) });
    const PXR_NS::TfTokenVector order = applied->GetPrimAtPath(PXR_NS::SdfPath("/chair")).GetPropertyOrder();
    ASSERT_EQ(order.size(), 3u);
    EXPECT_EQ(order[0], PXR_NS::TfToken("material:binding:collection:legs"));
    EXPECT_EQ(order[1], PXR_NS::TfToken("material:binding:collection:inner"));
    EXPECT_EQ(order[2], PXR_NS::TfToken("material:binding:collection:preview:legs"));
    EXPECT_EQ(boundTo(applied, "/chair/leg1"), "/chair/mtl/metal");
    EXPECT_EQ(boundTo(applied, "/chair/leg2"), "/chair/mtl/metal");
    EXPECT_EQ(boundTo(applied, "/chair/leg1/inner"), "");
    EXPECT_EQ(boundTo(applied, "/chair/leg1", PXR_NS::UsdShadeTokens->preview), "/chair/mtl/metal_preview");
    for (const std::string& path : { "/chair/leg1", "/chair/leg2", "/chair/leg1/inner" }) {
        EXPECT_EQ(boundTo(applied, path), boundTo(asset.stage, path)) << path;
    }
}

TEST(SceneLook, BakeMovesSharedMaterialsUnderRoot)
{
    const Asset asset = assetWith(kSharedLook);
    LookReport report;
    const PXR_NS::SdfLayerRefPtr look = bake(asset.stage, chairOptions(), &report);
    ASSERT_TRUE(static_cast<bool>(look));

    ASSERT_EQ(report.movedMaterials.size(), 1u);
    EXPECT_EQ(report.movedMaterials[0].source.GetString(), "/materials/steel");
    EXPECT_EQ(report.movedMaterials[0].baked.GetString(), "/chair/mtl/steel");
    EXPECT_TRUE(report.collisions.empty());
    EXPECT_EQ(strings(report.materials), (std::vector<std::string> { "/chair/mtl/steel" }));

    EXPECT_FALSE(hasSpec(look, "/materials"));
    const PXR_NS::SdfPrimSpecHandle scope = look->GetPrimAtPath(PXR_NS::SdfPath("/chair/mtl"));
    ASSERT_TRUE(static_cast<bool>(scope));
    EXPECT_EQ(scope->GetSpecifier(), PXR_NS::SdfSpecifierDef);
    EXPECT_EQ(scope->GetTypeName(), PXR_NS::TfToken("Scope"));
    EXPECT_EQ(look->GetPrimAtPath(PXR_NS::SdfPath("/chair/mtl/steel"))->GetTypeName(), PXR_NS::TfToken("Material"));
    EXPECT_EQ(targetsOf(look, "/chair/mtl/steel.outputs:surface", PXR_NS::SdfFieldKeys->ConnectionPaths), (std::vector<std::string> { "/chair/mtl/steel/surface.outputs:surface" }));
    EXPECT_EQ(targetsOf(look, "/chair/seat.material:binding"), (std::vector<std::string> { "/chair/mtl/steel" }));

    const PXR_NS::UsdStageRefPtr applied = stageOf({ look, layerFrom(kGeometry) });
    EXPECT_EQ(boundTo(applied, "/chair/seat"), "/chair/mtl/steel");
    const PXR_NS::UsdShadeMaterial steel(applied->GetPrimAtPath(PXR_NS::SdfPath("/chair/mtl/steel")));
    EXPECT_EQ(steel.ComputeSurfaceSource().GetPath().GetString(), "/chair/mtl/steel/surface");
}

TEST(SceneLook, BakeUniquifiesLeafCollisions)
{
    const Asset asset = assetWith(kCollidingLook);
    LookReport report;
    const PXR_NS::SdfLayerRefPtr look = bake(asset.stage, chairOptions(), &report);
    ASSERT_TRUE(static_cast<bool>(look));

    ASSERT_EQ(report.collisions.size(), 2u);
    EXPECT_EQ(report.collisions[0].occupant.GetString(), "/chair/mtl/wood");
    EXPECT_EQ(report.collisions[0].source.GetString(), "/lib1/wood");
    EXPECT_EQ(report.collisions[0].bakedAs.GetString(), "/chair/mtl/wood_1");
    EXPECT_EQ(report.collisions[1].occupant.GetString(), "/lib1/steel");
    EXPECT_EQ(report.collisions[1].source.GetString(), "/lib2/steel");
    EXPECT_EQ(report.collisions[1].bakedAs.GetString(), "/chair/mtl/steel_1");
    EXPECT_EQ(strings(report.materials), (std::vector<std::string> { "/chair/mtl/steel", "/chair/mtl/steel_1", "/chair/mtl/wood", "/chair/mtl/wood_1" }));

    // The stage already holds the scope, so the look leaves its type to the stage.
    const PXR_NS::SdfPrimSpecHandle scope = look->GetPrimAtPath(PXR_NS::SdfPath("/chair/mtl"));
    ASSERT_TRUE(static_cast<bool>(scope));
    EXPECT_EQ(scope->GetSpecifier(), PXR_NS::SdfSpecifierDef);
    EXPECT_TRUE(scope->GetTypeName().IsEmpty());

    const PXR_NS::UsdStageRefPtr applied = stageOf({ look, layerFrom(kGeometry) });
    EXPECT_EQ(boundTo(applied, "/chair/seat"), "/chair/mtl/steel");
    EXPECT_EQ(boundTo(applied, "/chair/seat", PXR_NS::UsdShadeTokens->preview), "/chair/mtl/steel_1");
    EXPECT_EQ(boundTo(applied, "/chair/seat", PXR_NS::UsdShadeTokens->full), "/chair/mtl/wood_1");
}

TEST(SceneLook, BakeKeepPathsLeavesSharedScope)
{
    const Asset asset = assetWith(kSharedLook);
    LookBakeOptions options = chairOptions();
    options.materialsLocation = eLookMaterialsLocationKeepPaths;
    LookReport report;
    const PXR_NS::SdfLayerRefPtr look = bake(asset.stage, options, &report);
    ASSERT_TRUE(static_cast<bool>(look));

    EXPECT_TRUE(report.movedMaterials.empty());
    EXPECT_EQ(strings(report.materials), (std::vector<std::string> { "/materials/steel" }));
    EXPECT_FALSE(hasSpec(look, "/chair/mtl"));
    const PXR_NS::SdfPrimSpecHandle scope = look->GetPrimAtPath(PXR_NS::SdfPath("/materials"));
    ASSERT_TRUE(static_cast<bool>(scope));
    EXPECT_EQ(scope->GetSpecifier(), PXR_NS::SdfSpecifierDef);
    EXPECT_EQ(look->GetPrimAtPath(PXR_NS::SdfPath("/materials/steel"))->GetSpecifier(), PXR_NS::SdfSpecifierDef);
    EXPECT_EQ(targetsOf(look, "/materials/steel.outputs:surface", PXR_NS::SdfFieldKeys->ConnectionPaths), (std::vector<std::string> { "/materials/steel/surface.outputs:surface" }));
    EXPECT_EQ(targetsOf(look, "/chair/seat.material:binding"), (std::vector<std::string> { "/materials/steel" }));

    const PXR_NS::UsdStageRefPtr applied = stageOf({ look, layerFrom(kGeometry) });
    EXPECT_EQ(boundTo(applied, "/chair/seat"), "/materials/steel");
}

TEST(SceneLook, BakeReportsInstanceProxyAndUnresolvedBindings)
{
    const PXR_NS::UsdStageRefPtr stage = stageOf({ layerFrom(R"usda(
class "src"
{
    def Mesh "m" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </src/mat>
    }

    def Material "mat"
    {
    }
}

def Xform "chair"
{
    def Xform "inst" (
        instanceable = true
        references = </src>
    )
    {
    }

    def Mesh "seat" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </chair/missing>
    }
}
)usda") });
    LookReport report;
    const PXR_NS::SdfLayerRefPtr look = bake(stage, chairOptions(), &report);
    ASSERT_TRUE(static_cast<bool>(look));

    EXPECT_EQ(strings(report.instanceProxyBindings), (std::vector<std::string> { "/chair/inst/m.material:binding" }));
    ASSERT_EQ(report.unresolvedMaterials.size(), 1u);
    EXPECT_EQ(report.unresolvedMaterials[0].binding.GetString(), "/chair/seat.material:binding");
    EXPECT_EQ(report.unresolvedMaterials[0].material.GetString(), "/chair/missing");
    EXPECT_EQ(strings(report.materials), (std::vector<std::string> { "/chair/inst/mat" }));
    EXPECT_EQ(targetsOf(look, "/chair/inst/m.material:binding"), (std::vector<std::string> { "/chair/inst/mat" }));
}

TEST(SceneLook, BakeAnchorsRelativeAssetPaths)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string directory = QDir(dir.path()).canonicalPath().toStdString();
    const PXR_NS::SdfLayerRefPtr source = PXR_NS::SdfLayer::CreateNew(directory + "/asset.usda");
    ASSERT_TRUE(static_cast<bool>(source));
    ASSERT_TRUE(source->ImportFromString(R"usda(#usda 1.0
def Xform "chair"
{
    def Material "wood"
    {
        def Shader "texture"
        {
            uniform token info:id = "UsdUVTexture"
            asset inputs:file = @./textures/wood.png@
            asset inputs:fixed = @/library/textures/fixed.png@
        }
    }
}
)usda"));
    ASSERT_TRUE(source->Save());
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(source);

    LookReport report;
    const PXR_NS::SdfLayerRefPtr look = bake(stage, chairOptions(), &report);
    ASSERT_TRUE(static_cast<bool>(look));

    const PXR_NS::VtValue file = infoOf(look, "/chair/wood/texture.inputs:file", PXR_NS::SdfFieldKeys->Default);
    ASSERT_TRUE(file.IsHolding<PXR_NS::SdfAssetPath>());
    EXPECT_EQ(file.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath(), directory + "/textures/wood.png");
    const PXR_NS::VtValue fixed = infoOf(look, "/chair/wood/texture.inputs:fixed", PXR_NS::SdfFieldKeys->Default);
    ASSERT_TRUE(fixed.IsHolding<PXR_NS::SdfAssetPath>());
    EXPECT_EQ(fixed.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath(), "/library/textures/fixed.png");
}

TEST(SceneLook, BakeRejectsAMissingRoot)
{
    const Asset asset = assetWith(kLook);
    LookBakeOptions options;
    options.root = PXR_NS::SdfPath("/nowhere");
    LookReport report;
    std::string error;

    EXPECT_FALSE(static_cast<bool>(SceneLook::bakeLook(asset.stage, options, &report, &error)));
    EXPECT_FALSE(error.empty());
}

namespace {
std::string
geometryTextNamed(const std::string& name)
{
    std::string body = kGeometry;
    const std::string chair = "\"chair\"";

    body.replace(body.find(chair), chair.size(), "\"" + name + "\"");

    return body;
}

PXR_NS::SdfLayerRefPtr
geometryNamed(const std::string& name)
{
    return layerFrom(geometryTextNamed(name));
}

PXR_NS::SdfLayerRefPtr
remapped(const PXR_NS::SdfLayerRefPtr& look,
         const std::string& sourceRoot,
         const std::vector<std::string>& targets,
         LookRemapReport* report)
{
    const PXR_NS::SdfLayerRefPtr out = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    PXR_NS::SdfPathVector paths;
    std::string error;

    for (const std::string& target : targets) {
        paths.push_back(PXR_NS::SdfPath(target));
    }
    EXPECT_TRUE(SceneLook::remapLook(look, PXR_NS::SdfPath(sourceRoot), paths, out, report, &error)) << error;

    return out;
}

const char* const kMixedLook = R"usda(
def Scope "materials"
{
    def Material "steel"
    {
        token outputs:surface.connect = </materials/steel/surface.outputs:surface>

        def Shader "surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            token outputs:surface
        }
    }
}

over "chair"
{
    over "seat" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </materials/steel>
    }

    over "leg2" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </chair/mtl/paint>
    }

    def Scope "mtl"
    {
        def Material "paint"
        {
            token outputs:surface.connect = </chair/mtl/paint/surface.outputs:surface>

            def Shader "surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                token outputs:surface
            }
        }
    }
}
)usda";

const char* const kInstancedLook = R"usda(
over "chair"
{
    over "seat" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </chair/mtl/wood>
        rel material:binding:preview = </chair/mtl/wood>
    }

    over "inst"
    {
        over "m" (
            prepend apiSchemas = ["MaterialBindingAPI"]
        )
        {
            rel material:binding = </chair/mtl/wood>
        }
    }

    def Scope "mtl"
    {
        def Material "wood"
        {
        }

        def Material "paint"
        {
        }
    }
}
)usda";

PXR_NS::SdfLayerRefPtr
instancedGeometry(const std::string& name)
{
    return layerFrom("def Xform \"" + name + "\"\n{\n    def Mesh \"seat\"\n    {\n    }\n\n    def Xform \"inst\" (\n        instanceable = true\n        references = </src>\n    )\n    {\n    }\n}\n");
}
} // anonymous namespace

TEST(SceneLook, RemapMovesTargetsAndCollectionIncludes)
{
    const Asset asset = assetWith(kCollectionLook);
    const PXR_NS::SdfLayerRefPtr look = bake(asset.stage, chairOptions(), nullptr);
    ASSERT_TRUE(static_cast<bool>(look));

    LookRemapReport report;
    const PXR_NS::SdfLayerRefPtr out = remapped(look, "/chair", { "/set/hero" }, &report);

    EXPECT_TRUE(report.outsidePrims.empty());
    EXPECT_FALSE(hasSpec(out, "/chair"));
    const PXR_NS::SdfPrimSpecHandle set = out->GetPrimAtPath(PXR_NS::SdfPath("/set"));
    ASSERT_TRUE(static_cast<bool>(set));
    EXPECT_EQ(set->GetSpecifier(), PXR_NS::SdfSpecifierOver);
    EXPECT_EQ(targetsOf(out, "/set/hero.collection:legs:includes"), (std::vector<std::string> { "/set/hero/leg1", "/set/hero.collection:others" }));
    EXPECT_EQ(targetsOf(out, "/set/hero.collection:legs:excludes"), (std::vector<std::string> { "/set/hero/leg1/inner" }));
    EXPECT_EQ(targetsOf(out, "/set/hero.collection:others:includes"), (std::vector<std::string> { "/set/hero/leg2" }));
    EXPECT_EQ(targetsOf(out, "/set/hero.material:binding:collection:legs"), (std::vector<std::string> { "/set/hero.collection:legs", "/set/hero/mtl/metal" }));
    EXPECT_EQ(infoOf(out, "/set/hero.material:binding:collection:legs", PXR_NS::UsdShadeTokens->bindMaterialAs), PXR_NS::VtValue(PXR_NS::UsdShadeTokens->strongerThanDescendants));
    EXPECT_EQ(out->GetPrimAtPath(PXR_NS::SdfPath("/set/hero/mtl/metal"))->GetTypeName(), PXR_NS::TfToken("Material"));

    const PXR_NS::UsdStageRefPtr applied = stageOf({ out, layerFrom("def Xform \"set\"\n{\n" + geometryTextNamed("hero") + "\n}\n") });
    EXPECT_EQ(boundTo(applied, "/set/hero/leg1"), "/set/hero/mtl/metal");
    EXPECT_EQ(boundTo(applied, "/set/hero/leg2"), "/set/hero/mtl/metal");
    EXPECT_EQ(boundTo(applied, "/set/hero/leg1/inner"), "");
    EXPECT_EQ(boundTo(applied, "/set/hero/leg1", PXR_NS::UsdShadeTokens->preview), "/set/hero/mtl/metal_preview");
}

TEST(SceneLook, RemapManyTargetsCopiesPerTarget)
{
    const Asset asset = assetWith(kMixedLook);
    LookBakeOptions options = chairOptions();
    options.materialsLocation = eLookMaterialsLocationKeepPaths;
    const PXR_NS::SdfLayerRefPtr look = bake(asset.stage, options, nullptr);
    ASSERT_TRUE(static_cast<bool>(look));

    LookRemapReport report;
    const PXR_NS::SdfLayerRefPtr out = remapped(look, "/chair", { "/a", "/b", "/c" }, &report);

    EXPECT_EQ(strings(report.outsidePrims), (std::vector<std::string> { "/materials" }));
    EXPECT_TRUE(report.existingOutsidePrims.empty());
    EXPECT_FALSE(hasSpec(out, "/chair"));
    for (const std::string& name : { "a", "b", "c" }) {
        const std::string root = "/" + name;
        EXPECT_EQ(out->GetPrimAtPath(PXR_NS::SdfPath(root + "/mtl/paint"))->GetTypeName(), PXR_NS::TfToken("Material")) << root;
        EXPECT_EQ(targetsOf(out, root + "/mtl/paint.outputs:surface", PXR_NS::SdfFieldKeys->ConnectionPaths), (std::vector<std::string> { root + "/mtl/paint/surface.outputs:surface" })) << root;
        EXPECT_EQ(targetsOf(out, root + "/seat.material:binding"), (std::vector<std::string> { "/materials/steel" })) << root;
        EXPECT_EQ(targetsOf(out, root + "/leg2.material:binding"), (std::vector<std::string> { root + "/mtl/paint" })) << root;
    }
    EXPECT_EQ(out->GetPrimAtPath(PXR_NS::SdfPath("/materials"))->GetSpecifier(), PXR_NS::SdfSpecifierDef);
    EXPECT_EQ(out->GetPrimAtPath(PXR_NS::SdfPath("/materials/steel"))->GetSpecifier(), PXR_NS::SdfSpecifierDef);

    const PXR_NS::UsdStageRefPtr applied = stageOf({ out, geometryNamed("a"), geometryNamed("b"), geometryNamed("c") });
    for (const std::string& name : { "a", "b", "c" }) {
        const std::string root = "/" + name;
        EXPECT_EQ(boundTo(applied, root + "/seat"), "/materials/steel") << root;
        EXPECT_EQ(boundTo(applied, root + "/leg2"), root + "/mtl/paint") << root;
    }

    LookRemapReport again;
    std::string error;
    EXPECT_TRUE(SceneLook::remapLook(look, PXR_NS::SdfPath("/chair"), { PXR_NS::SdfPath("/d") }, out, &again, &error)) << error;
    EXPECT_EQ(strings(again.existingOutsidePrims), (std::vector<std::string> { "/materials" }));
}

TEST(SceneLook, CheckReportsMissingOverriddenAndInstanced)
{
    const PXR_NS::SdfLayerRefPtr look = layerFrom(kInstancedLook);
    LookRemapReport remap;
    const PXR_NS::SdfLayerRefPtr out = remapped(look, "/chair", { "/a", "/b", "/ghost" }, &remap);
    const PXR_NS::SdfLayerRefPtr stronger = layerFrom(R"usda(
over "b"
{
    over "seat" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </b/mtl/paint>
    }
}
)usda");
    const PXR_NS::SdfLayerRefPtr prototype = layerFrom("def Xform \"src\"\n{\n    def Mesh \"m\"\n    {\n    }\n}\n");
    const PXR_NS::UsdStageRefPtr stage = stageOf({ stronger, out, instancedGeometry("a"), instancedGeometry("b"), prototype });

    LookMapping mapping;
    mapping.sourceRoot = PXR_NS::SdfPath("/chair");
    mapping.targets = { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/b"), PXR_NS::SdfPath("/ghost") };
    const LookCheckReport report = SceneLook::checkLook(stage, look, mapping);

    EXPECT_EQ(report.missingCount, 2u);
    EXPECT_EQ(strings(report.missingPrims), (std::vector<std::string> { "/ghost/inst/m", "/ghost/seat" }));
    EXPECT_EQ(report.instanceBlockedCount, 2u);
    EXPECT_EQ(strings(report.instanceBlockedPrims), (std::vector<std::string> { "/a/inst/m", "/b/inst/m" }));
    ASSERT_EQ(report.overriddenCount, 1u);
    ASSERT_EQ(report.overriddenBindings.size(), 1u);
    EXPECT_EQ(report.overriddenBindings[0].prim.GetString(), "/b/seat");
    EXPECT_EQ(report.overriddenBindings[0].purpose, PXR_NS::UsdShadeTokens->allPurpose);
    EXPECT_EQ(report.overriddenBindings[0].authored.GetString(), "/b/mtl/wood");
    EXPECT_EQ(report.overriddenBindings[0].resolved.GetString(), "/b/mtl/paint");

    const LookCheckReport clean = SceneLook::checkLook(stageOf({ out, instancedGeometry("a"), prototype }), look, LookMapping { PXR_NS::SdfPath("/chair"), { PXR_NS::SdfPath("/a") } });
    EXPECT_EQ(clean.missingCount, 0u);
    EXPECT_EQ(clean.overriddenCount, 0u);
    EXPECT_EQ(clean.instanceBlockedCount, 1u);
}

namespace {
const char* const kPayloadSource = R"usda(
def Xform "src"
{
    def Mesh "seat" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </src/mtl/wood>
    }

    def Scope "mtl"
    {
        def Material "wood"
        {
        }
    }
}
)usda";

const char* const kPayloadShot = R"usda(
def Xform "chair"
{
    def Xform "hero"
    {
    }

    def Mesh "base" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </chair/mtl/stone>
    }

    def Scope "mtl"
    {
        def Material "stone"
        {
        }
    }
}
)usda";

// A stage whose /chair/hero holds source through a payload, loaded or not.
PXR_NS::UsdStageRefPtr
payloadStage(const PXR_NS::SdfLayerRefPtr& source,
             PXR_NS::UsdStage::InitialLoadSet load)
{
    const PXR_NS::SdfLayerRefPtr shot = layerFrom(kPayloadShot);

    shot->GetPrimAtPath(PXR_NS::SdfPath("/chair/hero"))->GetPayloadList().Prepend(PXR_NS::SdfPayload(source->GetIdentifier(), PXR_NS::SdfPath("/src")));

    return PXR_NS::UsdStage::Open(shot, load);
}

const char* const kExpressionLook = R"usda(
over "chair" (
    prepend apiSchemas = ["CollectionAPI:legs", "MaterialBindingAPI"]
)
{
    pathExpression collection:legs:membershipExpression = "/chair/leg1 /chair/leg2"
    rel material:binding:collection:legs = [</chair.collection:legs>, </chair/mtl/metal>]

    def Scope "mtl"
    {
        def Material "metal"
        {
        }
    }
}
)usda";

const char* const kAncestorCollectionLook = R"usda(
over "set" (
    prepend apiSchemas = ["CollectionAPI:chairs"]
)
{
    rel collection:chairs:includes = </set/chair/seat>

    over "chair" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding:collection:chairs = [</set.collection:chairs>, </set/chair/mtl/wood>]

        def Scope "mtl"
        {
            def Material "wood"
            {
            }
        }
    }
}
)usda";

const char* const kSeatLook = R"usda(
over "chair"
{
    over "seat" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </chair/mtl/wood>
    }

    def Scope "mtl"
    {
        def Material "wood"
        {
        }
    }
}
)usda";

std::string
manyChildren(const std::string& name,
             int count)
{
    std::string body = "def Xform \"" + name + "\"\n{\n";

    for (int i = 0; i < count; ++i) {
        body += "    def Xform \"c" + std::to_string(i) + "\"\n    {\n    }\n";
    }

    return body + "}\n";
}
} // anonymous namespace

TEST(SceneLook, NamePathsListsSomeAndCountsTheRest)
{
    const std::vector<PXR_NS::SdfPath> paths = { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/b"), PXR_NS::SdfPath("/c"), PXR_NS::SdfPath("/d") };

    EXPECT_EQ(SceneLook::namePaths(paths, 5).toStdString(), "/a, /b, /c and 2 more");
    EXPECT_EQ(SceneLook::namePaths({ PXR_NS::SdfPath("/a") }, 1).toStdString(), "/a");
}

TEST(SceneLook, BakeReportsUnloadedPayloadsAndLoadsNone)
{
    const PXR_NS::SdfLayerRefPtr source = layerFrom(kPayloadSource);

    const PXR_NS::UsdStageRefPtr unloaded = payloadStage(source, PXR_NS::UsdStage::LoadNone);
    LookReport report;
    const PXR_NS::SdfLayerRefPtr partial = bake(unloaded, chairOptions(), &report);
    ASSERT_TRUE(static_cast<bool>(partial));
    EXPECT_EQ(strings(report.unloadedPayloads), (std::vector<std::string> { "/chair/hero" }));
    EXPECT_FALSE(unloaded->GetPrimAtPath(PXR_NS::SdfPath("/chair/hero")).IsLoaded());
    EXPECT_TRUE(hasSpec(partial, "/chair/base.material:binding"));
    EXPECT_FALSE(hasSpec(partial, "/chair/hero/seat.material:binding"));

    const PXR_NS::UsdStageRefPtr loaded = payloadStage(source, PXR_NS::UsdStage::LoadAll);
    LookReport full;
    const PXR_NS::SdfLayerRefPtr complete = bake(loaded, chairOptions(), &full);
    ASSERT_TRUE(static_cast<bool>(complete));
    EXPECT_TRUE(full.unloadedPayloads.empty());
    EXPECT_EQ(targetsOf(complete, "/chair/hero/seat.material:binding"), (std::vector<std::string> { "/chair/hero/mtl/wood" }));
}

TEST(SceneLook, BakeStopsWhenAborted)
{
    const Asset asset = assetWith(kLook);
    const PXR_NS::UsdStageRefPtr stage = stageOf({ asset.look, layerFrom(manyChildren("chair", 2000)), asset.geometry });
    LookBakeOptions options = chairOptions();
    options.aborted = []() {
        return true;
    };
    std::string error;

    EXPECT_FALSE(static_cast<bool>(SceneLook::bakeLook(stage, options, nullptr, &error)));
    EXPECT_FALSE(error.empty());

    options.aborted = []() {
        return false;
    };
    EXPECT_TRUE(static_cast<bool>(SceneLook::bakeLook(stage, options, nullptr, &error))) << error;
}

TEST(SceneLook, RemapMovesMembershipExpressions)
{
    const PXR_NS::SdfLayerRefPtr look = layerFrom(kExpressionLook);
    LookRemapReport report;
    const PXR_NS::SdfLayerRefPtr out = remapped(look, "/chair", { "/set/hero" }, &report);

    const PXR_NS::VtValue expression = infoOf(out, "/set/hero.collection:legs:membershipExpression", PXR_NS::SdfFieldKeys->Default);
    ASSERT_TRUE(expression.IsHolding<PXR_NS::SdfPathExpression>());
    EXPECT_EQ(expression.UncheckedGet<PXR_NS::SdfPathExpression>().GetText(), PXR_NS::SdfPathExpression("/set/hero/leg1 /set/hero/leg2").GetText());

    LookMapping mapping;
    mapping.sourceRoot = PXR_NS::SdfPath("/chair");
    mapping.targets = { PXR_NS::SdfPath("/set/hero") };
    const PXR_NS::UsdStageRefPtr stage = stageOf({ out, layerFrom("def Xform \"set\"\n{\n" + geometryTextNamed("hero") + "\n}\n") });
    const LookCheckReport check = SceneLook::checkLook(stage, look, mapping);
    EXPECT_EQ(strings(check.expressionCollections), (std::vector<std::string> { "/chair.collection:legs" }));
    EXPECT_EQ(check.missingCount, 0u);
}

TEST(SceneLook, RemapScalesTimeSamplesToTheOutputRate)
{
    const PXR_NS::SdfLayerRefPtr look = layerFrom(kLook);
    look->SetTimeCodesPerSecond(48.);
    const PXR_NS::SdfLayerRefPtr out = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    out->SetTimeCodesPerSecond(24.);
    std::string error;

    ASSERT_TRUE(SceneLook::remapLook(look, PXR_NS::SdfPath("/chair"), { PXR_NS::SdfPath("/hero") }, out, nullptr, &error)) << error;
    const std::set<double> times = out->ListTimeSamplesForPath(PXR_NS::SdfPath("/hero/mtl/wood/surface.inputs:roughness"));
    EXPECT_EQ(times, (std::set<double> { 0.5, 5. }));

    const PXR_NS::SdfLayerRefPtr same = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    same->SetTimeCodesPerSecond(48.);
    ASSERT_TRUE(SceneLook::remapLook(look, PXR_NS::SdfPath("/chair"), { PXR_NS::SdfPath("/hero") }, same, nullptr, &error)) << error;
    EXPECT_EQ(same->ListTimeSamplesForPath(PXR_NS::SdfPath("/hero/mtl/wood/surface.inputs:roughness")), (std::set<double> { 1., 10. }));
}

TEST(SceneLook, CollectionsOutsideRootAreListed)
{
    const PXR_NS::SdfLayerRefPtr look = layerFrom(kAncestorCollectionLook);

    EXPECT_EQ(strings(SceneLook::collectionsOutsideRoot(look, PXR_NS::SdfPath("/set/chair"))), (std::vector<std::string> { "/set.collection:chairs" }));
    EXPECT_TRUE(SceneLook::collectionsOutsideRoot(look, PXR_NS::SdfPath("/set")).empty());
    EXPECT_TRUE(SceneLook::collectionsOutsideRoot(layerFrom(kCollectionLook), PXR_NS::SdfPath("/chair")).empty());
}

TEST(SceneLook, CheckCountsPrimsBelowUnloadedPayloads)
{
    const PXR_NS::SdfLayerRefPtr look = layerFrom(R"usda(
over "chair"
{
    over "hero"
    {
        over "seat" (
            prepend apiSchemas = ["MaterialBindingAPI"]
        )
        {
            rel material:binding = </chair/mtl/stone>
        }
    }

    over "ghost" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </chair/mtl/stone>
    }
}
)usda");
    const PXR_NS::SdfLayerRefPtr source = layerFrom(kPayloadSource);
    const PXR_NS::UsdStageRefPtr stage = payloadStage(source, PXR_NS::UsdStage::LoadNone);
    LookMapping mapping;
    mapping.sourceRoot = PXR_NS::SdfPath("/chair");

    const LookCheckReport report = SceneLook::checkLook(stage, look, mapping);
    EXPECT_EQ(report.unloadedCount, 1u);
    EXPECT_EQ(strings(report.missingPrims), (std::vector<std::string> { "/chair/ghost" }));

    stage->Load(PXR_NS::SdfPath("/chair/hero"));
    const LookCheckReport loaded = SceneLook::checkLook(stage, look, mapping);
    EXPECT_EQ(loaded.unloadedCount, 0u);
    EXPECT_EQ(loaded.missingCount, 1u);
    EXPECT_EQ(loaded.overriddenCount, 1u);
}

TEST(SceneLook, CheckViaReferenceLooksInsideInstances)
{
    const PXR_NS::SdfLayerRefPtr look = layerFrom(kSeatLook);
    const PXR_NS::SdfLayerRefPtr geometry = layerFrom(R"usda(
def Xform "a" (
    instanceable = true
    references = </src>
)
{
}

def Xform "c" (
    instanceable = true
    references = </nest>
)
{
}

def Xform "src"
{
    def Mesh "seat"
    {
    }
}

def Xform "nest"
{
    def Xform "inner"
    {
        def Mesh "seat"
        {
        }
    }
}
)usda");
    const PXR_NS::SdfLayerRefPtr arcs = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    for (const char* target : { "/a", "/c/inner" }) {
        PXR_NS::SdfCreatePrimInLayer(arcs, PXR_NS::SdfPath(target))->GetReferenceList().Prepend(PXR_NS::SdfReference(look->GetIdentifier(), PXR_NS::SdfPath("/chair")));
    }
    const PXR_NS::UsdStageRefPtr stage = stageOf({ arcs, geometry });
    ASSERT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/a/seat")).IsInstanceProxy());
    EXPECT_EQ(boundTo(stage, "/a/seat"), "/a/mtl/wood");

    LookMapping mapping;
    mapping.sourceRoot = PXR_NS::SdfPath("/chair");
    mapping.targets = { PXR_NS::SdfPath("/a"), PXR_NS::SdfPath("/c/inner") };
    LookCheckOptions options;
    options.viaReference = true;
    const LookCheckReport report = SceneLook::checkLook(stage, look, mapping, options);
    EXPECT_EQ(report.missingCount, 0u);
    EXPECT_EQ(report.overriddenCount, 0u);
    EXPECT_EQ(strings(report.instanceBlockedPrims), (std::vector<std::string> { "/c/inner" }));
    EXPECT_EQ(report.instanceBlockedCount, 1u);

    const LookCheckReport layered = SceneLook::checkLook(stage, look, mapping);
    EXPECT_EQ(strings(layered.instanceBlockedPrims), (std::vector<std::string> { "/a/seat", "/c/inner/seat" }));
}

TEST(SceneLook, CheckStopsWhenAborted)
{
    const PXR_NS::SdfLayerRefPtr look = layerFrom(kLook);
    const PXR_NS::UsdStageRefPtr stage = stageOf({ layerFrom(kGeometry) });
    LookMapping mapping;
    mapping.sourceRoot = PXR_NS::SdfPath("/chair");
    for (int i = 0; i < 1000; ++i) {
        mapping.targets.push_back(PXR_NS::SdfPath("/t" + std::to_string(i)));
    }
    LookCheckOptions options;
    options.aborted = []() {
        return true;
    };

    const LookCheckReport report = SceneLook::checkLook(stage, look, mapping, options);
    EXPECT_TRUE(report.aborted);
    EXPECT_LT(report.missingCount, 3000u);
}
