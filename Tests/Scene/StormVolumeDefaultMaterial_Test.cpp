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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/schemaTypeDefs.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/volumeFieldBindingSchema.h>
#include <pxr/imaging/hd/volumeFieldSchema.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>

#include "Engine/Nodes/Scene/StormVolumeDefaultMaterial.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

// /Dense has a density field beside a vector one; /Smoky only smoke and temperature float fields
// and a vector field named to sort before them; /Bound has a material of its own.
const char kLayer[] = R"(#usda 1.0
def Volume "Dense"
{
    rel field:albedo = </Dense/albedo>
    rel field:density = </Dense/density>

    def OpenVDBAsset "albedo"
    {
        asset filePath = @volume.vdb@
        token fieldName = "albedo"
        token fieldDataType = "float3"
    }

    def OpenVDBAsset "density"
    {
        asset filePath = @volume.vdb@
        token fieldName = "density"
        token fieldDataType = "float"
    }
}

def Volume "Smoky"
{
    rel field:color = </Smoky/color>
    rel field:smoke = </Smoky/smoke>
    rel field:temperature = </Smoky/temperature>

    def OpenVDBAsset "color"
    {
        asset filePath = @volume.vdb@
        token fieldName = "color"
        token fieldDataType = "float3"
    }

    def OpenVDBAsset "smoke"
    {
        asset filePath = @volume.vdb@
        token fieldName = "smoke"
        token fieldDataType = "float"
    }

    def OpenVDBAsset "temperature"
    {
        asset filePath = @volume.vdb@
        token fieldName = "temperature"
        token fieldDataType = "float"
    }
}

def Material "Mine"
{
}

def Volume "Bound" (
    prepend apiSchemas = ["MaterialBindingAPI"]
)
{
    rel material:binding = </Mine>
    rel field:density = </Bound/density>

    def OpenVDBAsset "density"
    {
        asset filePath = @volume.vdb@
        token fieldName = "density"
        token fieldDataType = "float"
    }
}
)";

SdfPath
boundMaterial(const HdSceneIndexBaseRefPtr& scene,
              const SdfPath& prim)
{
    const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(scene->GetPrim(prim).dataSource);
    const HdPathDataSourceHandle path = bindings.GetMaterialBinding(HdMaterialBindingsSchemaTokens->allPurpose).GetPath();

    return path ? path->GetTypedValue(0.f) : SdfPath();
}

// The field the default material reads on prim, through the field binding the filter adds.
SdfPath
defaultField(const HdSceneIndexBaseRefPtr& scene,
             const SdfPath& prim)
{
    const HdPathDataSourceHandle path = HdVolumeFieldBindingSchema::GetFromParent(scene->GetPrim(prim).dataSource).GetVolumeFieldBinding(StormVolumeDefaultMaterial::getFieldAlias());

    return path ? path->GetTypedValue(0.f) : SdfPath();
}

TfToken
tokenOf(const HdDataSourceBaseHandle& source)
{
    const HdTokenDataSourceHandle token = HdTokenDataSource::Cast(source);

    return token ? token->GetTypedValue(0.f) : TfToken();
}

HdSceneIndexBaseRefPtr
filteredStage(const UsdStageRefPtr& stage)
{
    const UsdImagingSceneIndices indices = UsdImagingCreateSceneIndices(UsdImagingCreateSceneIndicesInfo());
    indices.stageSceneIndex->SetStage(stage);
    indices.stageSceneIndex->ApplyPendingUpdates();

    return StormVolumeDefaultMaterial::New(indices.finalSceneIndex);
}

HdContainerDataSourceHandle
fieldOfType(const char* dataType)
{
    return HdRetainedContainerDataSource::New(HdVolumeFieldSchema::GetSchemaToken(),
                                              HdVolumeFieldSchema::Builder()
                                                  .SetFieldDataType(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken(dataType)))
                                                  .Build());
}

class DirtyRecorder
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            added.push_back(entry.primPath);
        }
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& /*entries*/) override
    {
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            if (entry.dirtyLocators.Intersects(HdMaterialBindingsSchema::GetDefaultLocator())) {
                rebound.push_back(entry.primPath);
            }
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    SdfPathVector added;
    SdfPathVector rebound;
};

bool
contains(const SdfPathVector& paths,
         const SdfPath& path)
{
    return std::find(paths.begin(), paths.end(), path) != paths.end();
}

} // anonymous namespace

TEST(StormVolumeDefaultMaterial, DensityIsChosenWheneverTheVolumeHasIt)
{
    const std::vector<StormVolumeDefaultMaterial::Field> fields = {
        { TfToken("albedo"), TfToken("float") },
        { TfToken("density"), TfToken("float3") },
    };

    EXPECT_EQ(TfToken("density"), StormVolumeDefaultMaterial::chooseField(fields));
}

TEST(StormVolumeDefaultMaterial, WithoutDensityTheFirstScalarFloatFieldInPropertyOrderIsChosen)
{
    const std::vector<StormVolumeDefaultMaterial::Field> fields = {
        { TfToken("temperature"), TfToken("float") },
        { TfToken("vel"), TfToken("float3") },
        { TfToken("smoke10"), TfToken("half") },
        { TfToken("smoke2"), TfToken("double") },
        { TfToken("color"), TfToken("float3") },
    };

    EXPECT_EQ(TfToken("smoke2"), StormVolumeDefaultMaterial::chooseField(fields));
}

TEST(StormVolumeDefaultMaterial, AFieldOfNoAuthoredTypeIsChosenOnlyWhenNoneIsFloat)
{
    const std::vector<StormVolumeDefaultMaterial::Field> untyped = {
        { TfToken("vel"), TfToken("float3") },
        { TfToken("heat"), TfToken() },
        { TfToken("flame"), TfToken("int") },
    };
    EXPECT_EQ(TfToken("heat"), StormVolumeDefaultMaterial::chooseField(untyped));

    const std::vector<StormVolumeDefaultMaterial::Field> typed = {
        { TfToken("aaa"), TfToken() },
        { TfToken("zzz"), TfToken("float") },
    };
    EXPECT_EQ(TfToken("zzz"), StormVolumeDefaultMaterial::chooseField(typed));

    const std::vector<StormVolumeDefaultMaterial::Field> none = {
        { TfToken("vel"), TfToken("float3") },
    };
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseField(none).IsEmpty());
}

TEST(StormVolumeDefaultMaterial, UnboundVolumesAreBoundToTheDefaultReadingTheChosenField)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    ASSERT_TRUE(stage->GetRootLayer()->ImportFromString(kLayer));
    const HdSceneIndexBaseRefPtr filter = filteredStage(stage);
    const SdfPath& material = StormVolumeDefaultMaterial::getMaterialPath();

    EXPECT_EQ(material, boundMaterial(filter, SdfPath("/Dense")));
    EXPECT_EQ(SdfPath("/Dense/density"), defaultField(filter, SdfPath("/Dense")));
    EXPECT_EQ(material, boundMaterial(filter, SdfPath("/Smoky")));
    EXPECT_EQ(SdfPath("/Smoky/smoke"), defaultField(filter, SdfPath("/Smoky")));

    // The volume's own field bindings are still there beside the one added.
    const HdVolumeFieldBindingSchema smokyFields = HdVolumeFieldBindingSchema::GetFromParent(filter->GetPrim(SdfPath("/Smoky")).dataSource);
    const TfTokenVector names = smokyFields.GetVolumeFieldBindingNames();
    EXPECT_TRUE(std::find(names.begin(), names.end(), TfToken("temperature")) != names.end());
    EXPECT_TRUE(std::find(names.begin(), names.end(), TfToken("smoke")) != names.end());
}

TEST(StormVolumeDefaultMaterial, AVolumeWithItsOwnMaterialIsUntouched)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    ASSERT_TRUE(stage->GetRootLayer()->ImportFromString(kLayer));
    const HdSceneIndexBaseRefPtr filter = filteredStage(stage);

    EXPECT_EQ(SdfPath("/Mine"), boundMaterial(filter, SdfPath("/Bound")));
    EXPECT_TRUE(defaultField(filter, SdfPath("/Bound")).IsEmpty());
}

TEST(StormVolumeDefaultMaterial, TheDefaultIsAStormVolumeNetworkThatTheStageNeverHas)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    ASSERT_TRUE(stage->GetRootLayer()->ImportFromString(kLayer));
    const HdSceneIndexBaseRefPtr filter = filteredStage(stage);
    const SdfPath& material = StormVolumeDefaultMaterial::getMaterialPath();

    const HdSceneIndexPrim prim = filter->GetPrim(material);
    ASSERT_EQ(HdPrimTypeTokens->material, prim.primType);
    const SdfPathVector top = filter->GetChildPrimPaths(SdfPath::AbsoluteRootPath());
    EXPECT_TRUE(contains(top, material.GetParentPath()));
    EXPECT_TRUE(contains(filter->GetChildPrimPaths(material.GetParentPath()), material));
    EXPECT_FALSE(stage->GetPrimAtPath(material.GetParentPath()).IsValid());

    const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(prim.dataSource).GetMaterialNetwork(TfTokenVector { TfToken("glslfx") });
    ASSERT_TRUE(network.IsDefined());
    const HdMaterialConnectionSchema terminal = network.GetTerminals().Get(HdMaterialSchemaTokens->volume);
    ASSERT_TRUE(terminal.IsDefined());
    const HdMaterialNodeSchema shader = network.GetNodes().Get(tokenOf(terminal.GetUpstreamNodePath()));
    ASSERT_TRUE(shader.IsDefined());
    EXPECT_FALSE(tokenOf(shader.GetNodeIdentifier()).IsEmpty());

    const HdMaterialConnectionVectorSchema density = shader.GetInputConnections().Get(TfToken("densityField"));
    ASSERT_EQ(1u, density.GetNumElements());
    const HdMaterialNodeSchema reader = network.GetNodes().Get(tokenOf(density.GetElement(0).GetUpstreamNodePath()));
    ASSERT_TRUE(reader.IsDefined());
    EXPECT_EQ(TfToken("HwFieldReader_float"), tokenOf(reader.GetNodeIdentifier()));
    const HdSampledDataSourceHandle fieldName = reader.GetParameters().Get(TfToken("fieldname")).GetValue();
    ASSERT_TRUE(bool(fieldName));
    EXPECT_EQ(VtValue(StormVolumeDefaultMaterial::getFieldAlias()), fieldName->GetValue(0.f));

    const HdSampledDataSourceHandle emission = shader.GetParameters().Get(TfToken("emissionStrength")).GetValue();
    ASSERT_TRUE(bool(emission));
    EXPECT_EQ(VtValue(0.f), emission->GetValue(0.f));
}

// A field whose type changes can change which field a volume reads, and the default material
// itself reaches Storm with the first volume.
TEST(StormVolumeDefaultMaterial, AFieldTypeChangeRebindsItsVolume)
{
    const SdfPath volume("/V");
    const SdfPath smoke("/V/smoke");
    const SdfPath temperature("/V/temperature");
    const TfToken fieldNames[] = { TfToken("smoke"), TfToken("temperature") };
    const HdDataSourceBaseHandle fieldPaths[] = { HdRetainedTypedSampledDataSource<SdfPath>::New(smoke), HdRetainedTypedSampledDataSource<SdfPath>::New(temperature) };
    const HdContainerDataSourceHandle volumeSource = HdRetainedContainerDataSource::New(HdVolumeFieldBindingSchema::GetSchemaToken(), HdVolumeFieldBindingSchema::BuildRetained(2, fieldNames, fieldPaths));

    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    scene->AddPrims({ { smoke, TfToken("openvdbAsset"), fieldOfType("float3") },
                      { temperature, TfToken("openvdbAsset"), fieldOfType("float") } });
    const HdSceneIndexBaseRefPtr filter = StormVolumeDefaultMaterial::New(scene);
    DirtyRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    scene->AddPrims({ { volume, HdPrimTypeTokens->volume, volumeSource } });
    EXPECT_TRUE(contains(recorder.added, StormVolumeDefaultMaterial::getMaterialPath()));
    EXPECT_EQ(temperature, defaultField(filter, volume));

    scene->AddPrims({ { smoke, TfToken("openvdbAsset"), fieldOfType("float") } });
    EXPECT_TRUE(contains(recorder.rebound, volume));
    EXPECT_EQ(smoke, defaultField(filter, volume));
    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}
