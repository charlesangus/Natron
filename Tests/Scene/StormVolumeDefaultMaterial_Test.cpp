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

#include <openvdb/io/File.h>
#include <openvdb/openvdb.h>
#include <openvdb/tools/LevelSetSphere.h>

#include <QTemporaryDir>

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
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Nodes/Scene/StormVolumeDefaultMaterial.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

// /Dense has a density field beside a vector one; /Smoky only smoke and flame float fields
// and a vector field named to sort before them, so it glows by its flame; /Bound has a material of its own.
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
    rel field:flame = </Smoky/flame>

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

    def OpenVDBAsset "flame"
    {
        asset filePath = @volume.vdb@
        token fieldName = "flame"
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

// The field the default material glows by on prim, empty when it is bound without emission.
SdfPath
emissionField(const HdSceneIndexBaseRefPtr& scene,
              const SdfPath& prim)
{
    const HdPathDataSourceHandle path = HdVolumeFieldBindingSchema::GetFromParent(scene->GetPrim(prim).dataSource).GetVolumeFieldBinding(StormVolumeDefaultMaterial::getEmissionFieldAlias());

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

HdContainerDataSourceHandle
fieldIn(const std::string& file,
        const char* name)
{
    return HdRetainedContainerDataSource::New(HdVolumeFieldSchema::GetSchemaToken(),
                                              HdVolumeFieldSchema::Builder()
                                                  .SetFilePath(HdRetainedTypedSampledDataSource<SdfAssetPath>::New(SdfAssetPath(file, file)))
                                                  .SetFieldName(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken(name)))
                                                  .SetFieldDataType(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("float")))
                                                  .Build());
}

// A volume at /V whose fields, one per name, read the grid of that name in file.
HdSceneIndexBaseRefPtr
volumeReading(const std::string& file,
              const std::vector<const char*>& names)
{
    const SdfPath volume("/V");
    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    TfTokenVector fieldNames;
    std::vector<HdDataSourceBaseHandle> fieldPaths;
    for (const char* name : names) {
        const SdfPath field = volume.AppendChild(TfToken(name));
        scene->AddPrims({ { field, TfToken("openvdbAsset"), fieldIn(file, name) } });
        fieldNames.push_back(TfToken(name));
        fieldPaths.push_back(HdRetainedTypedSampledDataSource<SdfPath>::New(field));
    }
    scene->AddPrims({ { volume, HdPrimTypeTokens->volume, HdRetainedContainerDataSource::New(HdVolumeFieldBindingSchema::GetSchemaToken(), HdVolumeFieldBindingSchema::BuildRetained(fieldNames.size(), fieldNames.data(), fieldPaths.data())) } });

    return StormVolumeDefaultMaterial::New(scene);
}

openvdb::GridBase::Ptr
levelSet(const char* name)
{
    const openvdb::FloatGrid::Ptr grid = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(1.f, openvdb::Vec3f(0.f), 0.25f);
    grid->setName(name);

    return grid;
}

openvdb::GridBase::Ptr
fog(const char* name)
{
    const openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->tree().setValue(openvdb::Coord(0, 0, 0), 1.f);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    grid->setName(name);

    return grid;
}

// As a fire simulation exports its fields: floats saved as half, of no grid class.
openvdb::GridBase::Ptr
halfFloat(const char* name)
{
    const openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.f);
    grid->tree().setValue(openvdb::Coord(0, 0, 0), 0.5f);
    grid->setSaveFloatAsHalf(true);
    grid->setName(name);

    return grid;
}

std::string
writeVdb(const QTemporaryDir& dir,
         const char* fileName,
         const openvdb::GridPtrVec& grids)
{
    const std::string path = dir.filePath(QString::fromUtf8(fileName)).toStdString();
    openvdb::io::File file(path);
    file.write(grids);
    file.close();

    return path;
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
    EXPECT_TRUE(emissionField(filter, SdfPath("/Dense")).IsEmpty());
    // Its flame field makes /Smoky glow.
    EXPECT_EQ(StormVolumeDefaultMaterial::getEmissionMaterialPath(), boundMaterial(filter, SdfPath("/Smoky")));
    EXPECT_EQ(SdfPath("/Smoky/smoke"), defaultField(filter, SdfPath("/Smoky")));
    EXPECT_EQ(SdfPath("/Smoky/flame"), emissionField(filter, SdfPath("/Smoky")));

    // The volume's own field bindings are still there beside the one added.
    const HdVolumeFieldBindingSchema smokyFields = HdVolumeFieldBindingSchema::GetFromParent(filter->GetPrim(SdfPath("/Smoky")).dataSource);
    const TfTokenVector names = smokyFields.GetVolumeFieldBindingNames();
    EXPECT_TRUE(std::find(names.begin(), names.end(), TfToken("flame")) != names.end());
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

TEST(StormVolumeDefaultMaterial, ALevelSetIsNeverChosenEvenWhenNamedDensity)
{
    std::vector<StormVolumeDefaultMaterial::Field> fields(2);
    fields[0].name = TfToken("density");
    fields[0].dataType = TfToken("float");
    fields[0].isLevelSet = true;
    fields[1].name = TfToken("heat");
    fields[1].dataType = TfToken("float");
    EXPECT_EQ(TfToken("heat"), StormVolumeDefaultMaterial::chooseField(fields));

    fields.resize(1);
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseField(fields).IsEmpty());
}

// surface sorts before temperature, so only its class in the file keeps it from being chosen.
TEST(StormVolumeDefaultMaterial, TheGridClassInTheFileRulesOutLevelSets)
{
    openvdb::initialize();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeVdb(dir, "mixed.vdb", openvdb::GridPtrVec { levelSet("surface"), fog("temperature") });
    const HdSceneIndexBaseRefPtr filter = volumeReading(file, { "surface", "temperature" });

    EXPECT_EQ(StormVolumeDefaultMaterial::getMaterialPath(), boundMaterial(filter, SdfPath("/V")));
    EXPECT_EQ(SdfPath("/V/temperature"), defaultField(filter, SdfPath("/V")));
}

TEST(StormVolumeDefaultMaterial, AVolumeOfOnlyLevelSetsKeepsStormsFallback)
{
    openvdb::initialize();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeVdb(dir, "sdf.vdb", openvdb::GridPtrVec { levelSet("density") });
    const HdSceneIndexBaseRefPtr filter = volumeReading(file, { "density" });

    EXPECT_TRUE(boundMaterial(filter, SdfPath("/V")).IsEmpty());
    EXPECT_TRUE(defaultField(filter, SdfPath("/V")).IsEmpty());
}

TEST(StormVolumeDefaultMaterial, AFieldWhoseFileCannotBeReadIsStillChosen)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const HdSceneIndexBaseRefPtr filter = volumeReading(dir.filePath(QString::fromUtf8("missing.vdb")).toStdString(), { "density" });

    EXPECT_EQ(StormVolumeDefaultMaterial::getMaterialPath(), boundMaterial(filter, SdfPath("/V")));
    EXPECT_EQ(SdfPath("/V/density"), defaultField(filter, SdfPath("/V")));
}

TEST(StormVolumeDefaultMaterial, TheEmissionFieldIsChosenByNameNeverTheDensityField)
{
    const std::vector<StormVolumeDefaultMaterial::Field> fireAndSmoke = {
        { TfToken("density"), TfToken("float") },
        { TfToken("temperature"), TfToken("float") },
        { TfToken("flames"), TfToken("half") },
    };
    EXPECT_EQ(TfToken("flames"), StormVolumeDefaultMaterial::chooseEmissionField(fireAndSmoke, StormVolumeDefaultMaterial::chooseField(fireAndSmoke)));

    // Names match whatever their case, and a vector field of a matching name is passed over.
    const std::vector<StormVolumeDefaultMaterial::Field> cased = {
        { TfToken("density"), TfToken("float") },
        { TfToken("Heat"), TfToken("float3") },
        { TfToken("Temperature"), TfToken("float") },
        { TfToken("FIRE"), TfToken("float") },
    };
    EXPECT_EQ(TfToken("FIRE"), StormVolumeDefaultMaterial::chooseEmissionField(cased, TfToken("density")));

    // An emission name is never the density, though the lone flames field still glows.
    const std::vector<StormVolumeDefaultMaterial::Field> flamesOnly = {
        { TfToken("flames"), TfToken("float") },
    };
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseField(flamesOnly).IsEmpty());
    EXPECT_EQ(TfToken("flames"), StormVolumeDefaultMaterial::chooseEmissionField(flamesOnly, TfToken()));
}

TEST(StormVolumeDefaultMaterial, AFireOfFlamesAloneGlowsWithoutASmoke)
{
    openvdb::initialize();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeVdb(dir, "flames.vdb", openvdb::GridPtrVec { halfFloat("flames") });
    const HdSceneIndexBaseRefPtr filter = volumeReading(file, { "flames" });

    const SdfPath& material = StormVolumeDefaultMaterial::getFireOnlyMaterialPath();
    EXPECT_EQ(material, boundMaterial(filter, SdfPath("/V")));
    EXPECT_EQ(SdfPath("/V/flames"), emissionField(filter, SdfPath("/V")));
    EXPECT_EQ(SdfPath("/V/flames"), defaultField(filter, SdfPath("/V")));
    EXPECT_TRUE(contains(filter->GetChildPrimPaths(material.GetParentPath()), material));

    const HdSceneIndexPrim prim = filter->GetPrim(material);
    ASSERT_EQ(HdPrimTypeTokens->material, prim.primType);
    const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(prim.dataSource).GetMaterialNetwork(TfTokenVector { TfToken("glslfx") });
    ASSERT_TRUE(network.IsDefined());
    const HdMaterialConnectionSchema terminal = network.GetTerminals().Get(HdMaterialSchemaTokens->volume);
    ASSERT_TRUE(terminal.IsDefined());
    const HdMaterialNodeSchema shader = network.GetNodes().Get(tokenOf(terminal.GetUpstreamNodePath()));
    ASSERT_TRUE(shader.IsDefined());
    const HdSampledDataSourceHandle density = shader.GetParameters().Get(TfToken(kUSDVolumeMaterialParamDensity)).GetValue();
    ASSERT_TRUE(bool(density));
    EXPECT_EQ(VtValue(0.f), density->GetValue(0.f));
    const HdSampledDataSourceHandle strength = shader.GetParameters().Get(TfToken(kUSDVolumeMaterialParamEmissionStrength)).GetValue();
    ASSERT_TRUE(bool(strength));
    EXPECT_GT(strength->GetValue(0.f).Get<float>(), 0.f);
}

TEST(StormVolumeDefaultMaterial, TemperatureAndHeatNeverGlowByDefault)
{
    const std::vector<StormVolumeDefaultMaterial::Field> fields = {
        { TfToken("density"), TfToken("float") },
        { TfToken("temperature"), TfToken("float") },
        { TfToken("heat"), TfToken("float") },
    };
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseEmissionField(fields, StormVolumeDefaultMaterial::chooseField(fields)).IsEmpty());
}

TEST(StormVolumeDefaultMaterial, AFlameFieldGlowsAndIsNeverTheDensity)
{
    const std::vector<StormVolumeDefaultMaterial::Field> withDensity = {
        { TfToken("density"), TfToken("float") },
        { TfToken("flame"), TfToken("float") },
    };
    EXPECT_EQ(TfToken("flame"), StormVolumeDefaultMaterial::chooseEmissionField(withDensity, StormVolumeDefaultMaterial::chooseField(withDensity)));

    const std::vector<StormVolumeDefaultMaterial::Field> flameOnly = {
        { TfToken("flame"), TfToken("float") },
        { TfToken("Emission"), TfToken() },
    };
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseField(flameOnly).IsEmpty());
}

TEST(StormVolumeDefaultMaterial, ALevelSetIsNeverTheEmissionField)
{
    std::vector<StormVolumeDefaultMaterial::Field> fields(3);
    fields[0].name = TfToken("density");
    fields[0].dataType = TfToken("float");
    fields[1].name = TfToken("flames");
    fields[1].dataType = TfToken("float");
    fields[1].isLevelSet = true;
    fields[2].name = TfToken("fire");
    fields[2].dataType = TfToken("float");
    EXPECT_EQ(TfToken("fire"), StormVolumeDefaultMaterial::chooseEmissionField(fields, TfToken("density")));

    fields.resize(2);
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseEmissionField(fields, TfToken("density")).IsEmpty());
}

TEST(StormVolumeDefaultMaterial, WithoutAnEmissionCandidateTheVolumeIsBoundWithoutEmission)
{
    const std::vector<StormVolumeDefaultMaterial::Field> fields = {
        { TfToken("density"), TfToken("float") },
        { TfToken("vel"), TfToken("float3") },
        { TfToken("smoke"), TfToken("float") },
    };
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseEmissionField(fields, TfToken("density")).IsEmpty());

    openvdb::initialize();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeVdb(dir, "smoke.vdb", openvdb::GridPtrVec { halfFloat("density") });
    const HdSceneIndexBaseRefPtr filter = volumeReading(file, { "density" });

    EXPECT_EQ(StormVolumeDefaultMaterial::getMaterialPath(), boundMaterial(filter, SdfPath("/V")));
    EXPECT_EQ(SdfPath("/V/density"), defaultField(filter, SdfPath("/V")));
    EXPECT_TRUE(emissionField(filter, SdfPath("/V")).IsEmpty());
}

TEST(StormVolumeDefaultMaterial, AFireIsBoundToTheEmissionMaterialGlowingByItsFlames)
{
    openvdb::initialize();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeVdb(dir, "fire.vdb", openvdb::GridPtrVec { halfFloat("density"), halfFloat("flames") });
    const HdSceneIndexBaseRefPtr filter = volumeReading(file, { "density", "flames" });

    EXPECT_EQ(StormVolumeDefaultMaterial::getEmissionMaterialPath(), boundMaterial(filter, SdfPath("/V")));
    EXPECT_EQ(SdfPath("/V/density"), defaultField(filter, SdfPath("/V")));
    EXPECT_EQ(SdfPath("/V/flames"), emissionField(filter, SdfPath("/V")));
}

TEST(StormVolumeDefaultMaterial, LevelSetFlamesInTheFileDoNotGlow)
{
    openvdb::initialize();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeVdb(dir, "sdfFlames.vdb", openvdb::GridPtrVec { halfFloat("density"), levelSet("flames") });
    const HdSceneIndexBaseRefPtr filter = volumeReading(file, { "density", "flames" });

    EXPECT_EQ(StormVolumeDefaultMaterial::getMaterialPath(), boundMaterial(filter, SdfPath("/V")));
    EXPECT_EQ(SdfPath("/V/density"), defaultField(filter, SdfPath("/V")));
    EXPECT_TRUE(emissionField(filter, SdfPath("/V")).IsEmpty());
}

TEST(StormVolumeDefaultMaterial, TheEmissionMaterialGlowsThroughTheFireRamp)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    ASSERT_TRUE(stage->GetRootLayer()->ImportFromString(kLayer));
    const HdSceneIndexBaseRefPtr filter = filteredStage(stage);
    const SdfPath& material = StormVolumeDefaultMaterial::getEmissionMaterialPath();

    EXPECT_TRUE(contains(filter->GetChildPrimPaths(material.GetParentPath()), material));
    const HdSceneIndexPrim prim = filter->GetPrim(material);
    ASSERT_EQ(HdPrimTypeTokens->material, prim.primType);
    const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(prim.dataSource).GetMaterialNetwork(TfTokenVector { TfToken("glslfx") });
    ASSERT_TRUE(network.IsDefined());
    const HdMaterialConnectionSchema terminal = network.GetTerminals().Get(HdMaterialSchemaTokens->volume);
    ASSERT_TRUE(terminal.IsDefined());
    const HdMaterialNodeSchema shader = network.GetNodes().Get(tokenOf(terminal.GetUpstreamNodePath()));
    ASSERT_TRUE(shader.IsDefined());

    const HdMaterialConnectionVectorSchema emission = shader.GetInputConnections().Get(TfToken("emissionField"));
    ASSERT_EQ(1u, emission.GetNumElements());
    const HdMaterialNodeSchema reader = network.GetNodes().Get(tokenOf(emission.GetElement(0).GetUpstreamNodePath()));
    ASSERT_TRUE(reader.IsDefined());
    const HdSampledDataSourceHandle fieldName = reader.GetParameters().Get(TfToken("fieldname")).GetValue();
    ASSERT_TRUE(bool(fieldName));
    EXPECT_EQ(VtValue(StormVolumeDefaultMaterial::getEmissionFieldAlias()), fieldName->GetValue(0.f));

    const HdSampledDataSourceHandle strength = shader.GetParameters().Get(TfToken(kUSDVolumeMaterialParamEmissionStrength)).GetValue();
    ASSERT_TRUE(bool(strength));
    EXPECT_GT(strength->GetValue(0.f).Get<float>(), 0.f);
    const HdSampledDataSourceHandle useRamp = shader.GetParameters().Get(TfToken(kUSDVolumeMaterialStormUseEmissionRamp)).GetValue();
    ASSERT_TRUE(bool(useRamp));
    EXPECT_EQ(VtValue(1.f), useRamp->GetValue(0.f));
    for (int i = 0; i < USDVolumeMaterial::kStormRampStops; ++i) {
        const HdSampledDataSourceHandle stop = shader.GetParameters().Get(TfToken(USDVolumeMaterial::getStormRampStopName(i))).GetValue();
        ASSERT_TRUE(bool(stop)) << i;
        const USDVolumeMaterial::RampColor expected = USDVolumeMaterial::getFireRampColor(double(i) / (USDVolumeMaterial::kStormRampStops - 1));
        EXPECT_EQ(VtValue(GfVec3f(expected[0], expected[1], expected[2])), stop->GetValue(0.f)) << i;
    }
    const USDVolumeMaterial::RampColor black = USDVolumeMaterial::getFireRampColor(0.);
    const USDVolumeMaterial::RampColor hottest = USDVolumeMaterial::getFireRampColor(1.);
    EXPECT_EQ(0.f, black[0] + black[1] + black[2]);
    EXPECT_GT(hottest[0], hottest[2]);
    EXPECT_GT(hottest[1], hottest[2]);
}

// The grid of ones served volume files carry for MoonRay is never bound, and is never chosen
// even if it were.
TEST(StormVolumeDefaultMaterial, TheMoonRayOnesGridNeverGlows)
{
    const std::vector<StormVolumeDefaultMaterial::Field> fields = {
        { TfToken("density"), TfToken("float") },
        { TfToken(kGeoVDBOnesGridName), TfToken("float") },
        { TfToken(kGeoVDBOnesGridName), TfToken() },
    };
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseEmissionField(fields, StormVolumeDefaultMaterial::chooseField(fields)).IsEmpty());

    // Without a density, an untyped or float helper grid would otherwise be the fallback.
    const std::vector<StormVolumeDefaultMaterial::Field> onesOnly = {
        { TfToken(kGeoVDBOnesGridName), TfToken() },
        { TfToken(kGeoVDBOnesGridName), TfToken("float") },
    };
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseField(onesOnly).IsEmpty());
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseField(onesOnly, true).IsEmpty());
    EXPECT_TRUE(StormVolumeDefaultMaterial::chooseEmissionField(onesOnly, TfToken()).IsEmpty());
    const std::vector<StormVolumeDefaultMaterial::Field> onesAndSmoke = {
        { TfToken(kGeoVDBOnesGridName), TfToken("float") },
        { TfToken("smoke"), TfToken() },
    };
    EXPECT_EQ(TfToken("smoke"), StormVolumeDefaultMaterial::chooseField(onesAndSmoke));

    openvdb::initialize();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    openvdb::Vec3SGrid::Ptr ones = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    ones->setName(kGeoVDBOnesGridName);
    ones->fill(openvdb::CoordBBox(openvdb::Coord(0), openvdb::Coord(7)), openvdb::Vec3s(1.f), true);
    const std::string file = writeVdb(dir, "served.vdb", openvdb::GridPtrVec { halfFloat("density"), ones });
    const HdSceneIndexBaseRefPtr filter = volumeReading(file, { "density" });

    EXPECT_EQ(StormVolumeDefaultMaterial::getMaterialPath(), boundMaterial(filter, SdfPath("/V")));
    EXPECT_EQ(SdfPath("/V/density"), defaultField(filter, SdfPath("/V")));
    EXPECT_TRUE(emissionField(filter, SdfPath("/V")).IsEmpty());
}
