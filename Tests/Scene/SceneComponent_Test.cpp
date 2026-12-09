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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/usd/usdGeom/modelAPI.h>

#include "Engine/Nodes/Scene/SceneComponent.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kChair = R"usda(
def Xform "ASSET"
{
    def Scope "geo"
    {
        def Mesh "mesh"
        {
            float3[] extent = [(0, 0, 0), (1, 1, 1)]
            int[] faceVertexCounts = [3]
            int[] faceVertexIndices = [0, 1, 2]
            point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 1)]
            color3f[] primvars:displayColor = [(1, 0, 0)]
        }
    }
}
)usda";

const char* const kBlueLook = R"usda(
over "ASSET"
{
    over "geo"
    {
        over "mesh"
        {
            color3f[] primvars:displayColor = [(0, 0, 1)]
        }
    }
}
)usda";

const char* const kChairWithLooks = R"usda(
def Xform "ASSET" (
    variants = {
        string mtl = "red"
    }
    prepend variantSets = "mtl"
)
{
    def Scope "geo"
    {
        def Mesh "mesh"
        {
        }
    }
    variantSet "mtl" = {
        "blue" {
            over "geo"
            {
                over "mesh"
                {
                    rel material:binding = </ASSET/mtl/blue>
                }
            }
            def Scope "mtl"
            {
                def Material "blue"
                {
                }
            }
        }
        "red" {
            over "geo"
            {
                over "mesh"
                {
                    rel material:binding = </ASSET/mtl/red>
                }
            }
            def Scope "mtl"
            {
                def Material "red"
                {
                }
            }
        }
    }
}
)usda";

const char* const kGrowingChair = R"usda(
def Xform "ASSET"
{
    def Scope "geo"
    {
        def Mesh "mesh"
        {
            float3[] extent.timeSamples = {
                1: [(0, 0, 0), (1, 1, 1)],
                10: [(0, 0, 0), (5, 2, 3)],
            }
            int[] faceVertexCounts = [3]
            int[] faceVertexIndices = [0, 1, 2]
            point3f[] points.timeSamples = {
                1: [(0, 0, 0), (1, 0, 0), (1, 1, 1)],
                10: [(0, 0, 0), (5, 0, 0), (5, 2, 3)],
            }
        }
    }
}
)usda";

const char* const kNestedModel = R"usda(
def Xform "ASSET"
{
    def Scope "geo"
    {
        def Xform "chair" (
            kind = "component"
        )
        {
            def Mesh "mesh"
            {
            }
        }
    }
}
)usda";

PXR_NS::SdfLayerRefPtr
layerFrom(const std::string& body)
{
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");

    if (!layer->ImportFromString("#usda 1.0\n" + body)) {
        return PXR_NS::SdfLayerRefPtr();
    }

    return layer;
}

PXR_NS::SdfPath
path(const char* text)
{
    return PXR_NS::SdfPath(text);
}

PXR_NS::SdfVariantSelectionMap
selectionsAt(const PXR_NS::SdfLayerHandle& layer,
             const PXR_NS::SdfPath& primPath)
{
    const PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(primPath);
    if (!spec || !spec->HasInfo(PXR_NS::SdfFieldKeys->VariantSelection)) {
        return PXR_NS::SdfVariantSelectionMap();
    }

    return spec->GetInfo(PXR_NS::SdfFieldKeys->VariantSelection).Get<PXR_NS::SdfVariantSelectionMap>();
}

// One variant set "geo" at /ASSET whose variants are chairs: the copy of kChairWithLooks.
PXR_NS::SdfLayerRefPtr
chairVariants(const std::vector<std::string>& names)
{
    const PXR_NS::SdfLayerRefPtr source = layerFrom(kChairWithLooks);
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("variants");

    for (const std::string& name : names) {
        std::string error;
        if (!source || !SceneComponent::authorVariant(layer, path("/ASSET"), kComponentGeometryVariantSet, name, source, path("/ASSET"), &error)) {
            ADD_FAILURE() << error;

            return PXR_NS::SdfLayerRefPtr();
        }
    }

    return layer;
}

SceneLayerEntry
entry(const PXR_NS::SdfLayerRefPtr& layer,
      SceneComponentPart::Part part,
      const std::string& variantSet,
      const std::string& variantName,
      const std::string& authorName)
{
    SceneLayerEntry e;

    e.layer = layer;
    e.componentPart.part = part;
    e.componentPart.variantSet = variantSet;
    e.componentPart.variantName = variantName;
    e.authorName = authorName;

    return e;
}

std::size_t
countFindings(const std::vector<ComponentFinding>& findings,
              bool error,
              const QString& text)
{
    std::size_t count = 0;

    for (const ComponentFinding& finding : findings) {
        if ((finding.error == error) && finding.message.contains(text)) {
            ++count;
        }
    }

    return count;
}
} // anonymous namespace

TEST(SceneComponent, AssembleAuthorsKindAssetInfoClassAndPayload)
{
    ComponentParts parts;
    parts.geometry = layerFrom(kChair);
    ASSERT_TRUE(bool(parts.geometry));
    ComponentOptions options;
    options.name = "chair";
    options.assetVersion = "3";

    std::string error;
    const ComponentLayers layers = SceneComponent::assembleComponent(parts, options, &error);
    ASSERT_TRUE(bool(layers.top)) << error;
    ASSERT_TRUE(bool(layers.payload));
    ASSERT_TRUE(bool(layers.geo));
    ASSERT_TRUE(bool(layers.mtl));
    EXPECT_FALSE(bool(layers.extra));

    EXPECT_EQ(layers.top->GetDefaultPrim(), PXR_NS::TfToken("chair"));
    EXPECT_EQ(layers.payload->GetDefaultPrim(), PXR_NS::TfToken(kComponentWorkingRoot));
    EXPECT_EQ(layers.geo->GetDefaultPrim(), PXR_NS::TfToken(kComponentWorkingRoot));
    EXPECT_EQ(layers.mtl->GetDefaultPrim(), PXR_NS::TfToken(kComponentWorkingRoot));

    const PXR_NS::SdfPrimSpecHandle root = layers.top->GetPrimAtPath(path("/chair"));
    ASSERT_TRUE(bool(root));
    EXPECT_EQ(root->GetSpecifier(), PXR_NS::SdfSpecifierDef);
    EXPECT_EQ(root->GetTypeName(), PXR_NS::TfToken("Xform"));
    const PXR_NS::SdfPrimSpecHandle classPrim = layers.top->GetPrimAtPath(path("/__class__/chair"));
    ASSERT_TRUE(bool(classPrim));
    EXPECT_EQ(classPrim->GetSpecifier(), PXR_NS::SdfSpecifierClass);
    const std::vector<PXR_NS::SdfPath> inherits = root->GetInheritPathList().GetPrependedItems();
    ASSERT_EQ(inherits.size(), 1u);
    EXPECT_EQ(inherits[0], path("/__class__/chair"));
    const std::vector<PXR_NS::SdfPayload> payloads = root->GetPayloadList().GetPrependedItems();
    ASSERT_EQ(payloads.size(), 1u);
    EXPECT_EQ(payloads[0].GetAssetPath(), layers.payload->GetIdentifier());

    const PXR_NS::SdfPrimSpecHandle asset = layers.payload->GetPrimAtPath(path("/ASSET"));
    ASSERT_TRUE(bool(asset));
    const std::vector<PXR_NS::SdfReference> references = asset->GetReferenceList().GetPrependedItems();
    ASSERT_EQ(references.size(), 2u);
    EXPECT_EQ(references[0].GetAssetPath(), layers.mtl->GetIdentifier());
    EXPECT_EQ(references[1].GetAssetPath(), layers.geo->GetIdentifier());

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layers.top, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadAll);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim chair = stage->GetPrimAtPath(path("/chair"));
    ASSERT_TRUE(chair.IsValid());
    const PXR_NS::UsdModelAPI model(chair);
    PXR_NS::TfToken kind;
    EXPECT_TRUE(model.GetKind(&kind));
    EXPECT_EQ(kind, PXR_NS::KindTokens->component);
    std::string assetName;
    EXPECT_TRUE(model.GetAssetName(&assetName));
    EXPECT_EQ(assetName, "chair");
    PXR_NS::SdfAssetPath identifier;
    EXPECT_TRUE(model.GetAssetIdentifier(&identifier));
    EXPECT_EQ(identifier.GetAssetPath(), "./chair.usd");
    std::string version;
    EXPECT_TRUE(model.GetAssetVersion(&version));
    EXPECT_EQ(version, "3");
    EXPECT_TRUE(stage->GetPrimAtPath(path("/chair/geo/mesh")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(path("/ASSET")).IsValid());
}

TEST(SceneComponent, MaterialLayerStrongerThanGeometry)
{
    ComponentParts parts;
    parts.geometry = layerFrom(kChair);
    parts.material = layerFrom(kBlueLook);
    ASSERT_TRUE(bool(parts.geometry));
    ASSERT_TRUE(bool(parts.material));
    ComponentOptions options;
    options.name = "chair";

    std::string error;
    const ComponentLayers layers = SceneComponent::assembleComponent(parts, options, &error);
    ASSERT_TRUE(bool(layers.top)) << error;
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layers.top, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadAll);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute color = stage->GetPrimAtPath(path("/chair/geo/mesh")).GetAttribute(PXR_NS::TfToken("primvars:displayColor"));
    ASSERT_TRUE(color.IsValid());
    PXR_NS::VtVec3fArray value;
    ASSERT_TRUE(color.Get(&value));
    ASSERT_EQ(value.size(), 1u);
    EXPECT_EQ(value[0], PXR_NS::GfVec3f(0.f, 0.f, 1.f));
}

TEST(SceneComponent, VariantCopyKeepsNestedMaterialVariants)
{
    const PXR_NS::SdfLayerRefPtr layer = chairVariants({ "box" });
    ASSERT_TRUE(bool(layer));

    const PXR_NS::SdfPrimSpecHandle variant = layer->GetPrimAtPath(path("/ASSET{geo=box}"));
    ASSERT_TRUE(bool(variant));
    EXPECT_EQ(variant->GetVariantSets().size(), 1u);
    EXPECT_TRUE(bool(layer->GetPrimAtPath(path("/ASSET{geo=box}{mtl=blue}mtl/blue"))));

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadAll);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim asset = stage->GetPrimAtPath(path("/ASSET"));
    ASSERT_TRUE(asset.IsValid());
    EXPECT_TRUE(asset.GetVariantSet(kComponentGeometryVariantSet).SetVariantSelection("box"));
    EXPECT_EQ(asset.GetVariantSet(kComponentMaterialVariantSet).GetVariantSelection(), "red");
    EXPECT_TRUE(asset.GetVariantSet(kComponentMaterialVariantSet).SetVariantSelection("blue"));

    const PXR_NS::UsdRelationship binding = stage->GetPrimAtPath(path("/ASSET/geo/mesh")).GetRelationship(PXR_NS::TfToken("material:binding"));
    ASSERT_TRUE(binding.IsValid());
    PXR_NS::SdfPathVector targets;
    EXPECT_TRUE(binding.GetTargets(&targets));
    ASSERT_EQ(targets.size(), 1u);
    EXPECT_EQ(targets[0], path("/ASSET/mtl/blue"));
    EXPECT_TRUE(stage->GetPrimAtPath(path("/ASSET/mtl/blue")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(path("/ASSET/mtl/red")).IsValid());
}

TEST(SceneComponent, DefaultSelectionsOnRootAndParts)
{
    ComponentParts parts;
    parts.geometry = chairVariants({ "box", "ball" });
    parts.material = layerFrom(kBlueLook);
    ASSERT_TRUE(bool(parts.geometry));
    ASSERT_TRUE(bool(parts.material));
    ComponentOptions options;
    options.name = "chair";
    options.defaultVariants = { { kComponentGeometryVariantSet, "ball" }, { kComponentMaterialVariantSet, "blue" } };

    std::string error;
    const ComponentLayers layers = SceneComponent::assembleComponent(parts, options, &error);
    ASSERT_TRUE(bool(layers.top)) << error;

    const PXR_NS::SdfVariantSelectionMap root = selectionsAt(layers.top, path("/chair"));
    EXPECT_EQ(root.size(), 2u);
    EXPECT_EQ(root.count(kComponentGeometryVariantSet) ? root.at(kComponentGeometryVariantSet) : std::string(), "ball");
    EXPECT_EQ(root.count(kComponentMaterialVariantSet) ? root.at(kComponentMaterialVariantSet) : std::string(), "blue");

    // The geometry part has both sets, mtl nested in each geo variant; the material part neither.
    const PXR_NS::SdfVariantSelectionMap geo = selectionsAt(layers.geo, path("/ASSET"));
    EXPECT_EQ(geo.size(), 2u);
    EXPECT_EQ(geo.count(kComponentGeometryVariantSet) ? geo.at(kComponentGeometryVariantSet) : std::string(), "ball");
    EXPECT_EQ(geo.count(kComponentMaterialVariantSet) ? geo.at(kComponentMaterialVariantSet) : std::string(), "blue");
    EXPECT_TRUE(selectionsAt(layers.mtl, path("/ASSET")).empty());

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layers.top, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadAll);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim chair = stage->GetPrimAtPath(path("/chair"));
    ASSERT_TRUE(chair.IsValid());
    EXPECT_EQ(chair.GetVariantSet(kComponentGeometryVariantSet).GetVariantSelection(), "ball");
    EXPECT_EQ(chair.GetVariantSet(kComponentMaterialVariantSet).GetVariantSelection(), "blue");
    EXPECT_TRUE(stage->GetPrimAtPath(path("/chair/mtl/blue")).IsValid());
}

TEST(SceneComponent, ExtentsHintWithPayloadUnloaded)
{
    ComponentParts parts;
    parts.geometry = layerFrom(kGrowingChair);
    ASSERT_TRUE(bool(parts.geometry));
    ComponentOptions options;
    options.name = "chair";
    options.firstFrame = 1.;
    options.lastFrame = 10.;

    std::string error;
    const ComponentLayers layers = SceneComponent::assembleComponent(parts, options, &error);
    ASSERT_TRUE(bool(layers.top)) << error;

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layers.top, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim chair = stage->GetPrimAtPath(path("/chair"));
    ASSERT_TRUE(chair.IsValid());
    EXPECT_FALSE(chair.IsLoaded());
    EXPECT_FALSE(stage->GetPrimAtPath(path("/chair/geo")).IsValid());

    PXR_NS::VtVec3fArray hint;
    ASSERT_TRUE(PXR_NS::UsdGeomModelAPI(chair).GetExtentsHint(&hint));
    ASSERT_GE(hint.size(), 2u);
    EXPECT_EQ(hint[0], PXR_NS::GfVec3f(0.f, 0.f, 0.f));
    EXPECT_EQ(hint[1], PXR_NS::GfVec3f(5.f, 2.f, 3.f));
}

TEST(SceneComponent, ValidateReportsKindsBelowRootAndMissingDefaults)
{
    const PXR_NS::SdfLayerRefPtr nested = layerFrom(kNestedModel);
    const PXR_NS::SdfLayerRefPtr again = layerFrom(kNestedModel);
    const PXR_NS::SdfLayerRefPtr look = layerFrom(kBlueLook);
    ASSERT_TRUE(bool(nested));
    ASSERT_TRUE(bool(again));
    ASSERT_TRUE(bool(look));
    std::vector<SceneLayerEntry> stack;
    stack.push_back(entry(nested, SceneComponentPart::eComponentPartGeometry, kComponentGeometryVariantSet, "box", "Geometry1"));
    stack.push_back(entry(again, SceneComponentPart::eComponentPartGeometry, kComponentGeometryVariantSet, "box", "Geometry2"));
    stack.push_back(entry(look, SceneComponentPart::eComponentPartMaterial, std::string(), std::string(), "Material1"));
    SceneLayerEntry context = entry(look, SceneComponentPart::eComponentPartNone, std::string(), std::string(), "Context1");
    context.context = true;
    stack.push_back(context);

    const ComponentPartEntries entries = SceneComponent::sortEntries(stack);
    EXPECT_EQ(entries.geometry.size(), 2u);
    EXPECT_EQ(entries.material.size(), 1u);
    EXPECT_TRUE(entries.extra.empty());
    const ComponentParts parts = SceneComponent::flattenParts(entries);
    ASSERT_TRUE(bool(parts.geometry));
    ASSERT_TRUE(bool(parts.material));
    EXPECT_FALSE(bool(parts.extra));

    ComponentOptions options;
    options.name = "chair";
    options.defaultVariants = { { kComponentGeometryVariantSet, "missing" } };
    const std::vector<ComponentFinding> findings = SceneComponent::validateComponent(entries, parts, options);

    EXPECT_EQ(countFindings(findings, true, QString::fromUtf8("\"missing\"")), 1u);
    EXPECT_EQ(countFindings(findings, true, QString::fromUtf8("Geometry1")), 1u);
    EXPECT_EQ(countFindings(findings, true, QString::fromUtf8("Geometry2")), 1u);
    EXPECT_EQ(countFindings(findings, false, QString::fromUtf8("/ASSET/geo/chair")), 1u);
    EXPECT_EQ(countFindings(findings, true, QString::fromUtf8("geometry part")), 0u);
    bool warned = false;
    for (const ComponentFinding& finding : findings) {
        EXPECT_FALSE(warned && finding.error) << finding.message.toStdString();
        warned = warned || !finding.error;
    }
}
