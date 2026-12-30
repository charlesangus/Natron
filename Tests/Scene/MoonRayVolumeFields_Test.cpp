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
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <openvdb/io/File.h>
#include <openvdb/openvdb.h>

#include <QFile>
#include <QTemporaryDir>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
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
#include <pxr/imaging/hd/xformSchema.h>
#include <pxr/usd/sdf/assetPath.h>

#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/MoonRayVolumeFields.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const SdfPath kVolume("/V");
const SdfPath kMine("/Mine");

// The field the volume binds as name, read from grid in file.
struct Binding {
    const char* name;
    std::string file;
    const char* grid;
};

HdContainerDataSourceHandle
fieldIn(const std::string& file,
        const char* grid)
{
    return HdRetainedContainerDataSource::New(HdVolumeFieldSchema::GetSchemaToken(),
                                              HdVolumeFieldSchema::Builder()
                                                  .SetFilePath(HdRetainedTypedSampledDataSource<SdfAssetPath>::New(SdfAssetPath(file, file)))
                                                  .SetFieldName(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken(grid)))
                                                  .Build());
}

HdContainerDataSourceHandle
volumeSource(const std::vector<Binding>& bindings,
             bool bound)
{
    TfTokenVector names;
    std::vector<HdDataSourceBaseHandle> paths;
    for (const Binding& binding : bindings) {
        names.push_back(TfToken(binding.name));
        paths.push_back(HdRetainedTypedSampledDataSource<SdfPath>::New(kVolume.AppendChild(TfToken(binding.name))));
    }
    const HdDataSourceBaseHandle fields = HdVolumeFieldBindingSchema::BuildRetained(names.size(), names.data(), paths.data());
    if (!bound) {
        return HdRetainedContainerDataSource::New(HdVolumeFieldBindingSchema::GetSchemaToken(), fields);
    }
    const TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
    const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder().SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(kMine)).Build();

    return HdRetainedContainerDataSource::New(HdVolumeFieldBindingSchema::GetSchemaToken(), fields,
                                              HdMaterialBindingsSchema::GetSchemaToken(), HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding));
}

// A volume at /V binding each field to a field prim below it of the binding's name.
HdRetainedSceneIndexRefPtr
sceneOf(const std::vector<Binding>& bindings,
        bool bound = false)
{
    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    for (const Binding& binding : bindings) {
        scene->AddPrims({ { kVolume.AppendChild(TfToken(binding.name)), TfToken("openvdbAsset"), fieldIn(binding.file, binding.grid) } });
    }
    scene->AddPrims({ { kVolume, HdPrimTypeTokens->volume, volumeSource(bindings, bound) } });

    return scene;
}

// The volume's field bindings, by name, as the filter gives them.
std::vector<std::pair<TfToken, SdfPath>>
fieldsOf(const HdSceneIndexBaseRefPtr& filter)
{
    std::vector<std::pair<TfToken, SdfPath>> fields;
    const HdVolumeFieldBindingSchema bindings = HdVolumeFieldBindingSchema::GetFromParent(filter->GetPrim(kVolume).dataSource);
    for (const TfToken& name : bindings.GetVolumeFieldBindingNames()) {
        const HdPathDataSourceHandle path = bindings.GetVolumeFieldBinding(name);
        fields.emplace_back(name, path ? path->GetTypedValue(0.f) : SdfPath());
    }
    std::sort(fields.begin(), fields.end());

    return fields;
}

SdfPath
fieldPath(const char* name)
{
    return kVolume.AppendChild(TfToken(name));
}

SdfPath
boundMaterial(const HdSceneIndexBaseRefPtr& filter,
              const TfToken& purpose)
{
    const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(filter->GetPrim(kVolume).dataSource);
    const HdPathDataSourceHandle path = bindings.GetMaterialBinding(purpose).GetPath();

    return path ? path->GetTypedValue(0.f) : SdfPath();
}

TfToken
tokenOf(const HdDataSourceBaseHandle& source)
{
    const HdTokenDataSourceHandle token = HdTokenDataSource::Cast(source);

    return token ? token->GetTypedValue(0.f) : TfToken();
}

template <typename GridType>
openvdb::GridBase::Ptr
gridOf(const char* name,
       const typename GridType::ValueType& value)
{
    const typename GridType::Ptr grid = GridType::create();
    grid->tree().setValue(openvdb::Coord(0, 0, 0), value);
    grid->setName(name);

    return grid;
}

// A fire's file: float density and flames, a vec3s emission and velocity, a double heat.
std::string
writeFire(const QTemporaryDir& dir)
{
    openvdb::initialize();
    const std::string path = dir.filePath(QString::fromUtf8("fire.vdb")).toStdString();
    openvdb::GridPtrVec grids;
    grids.push_back(gridOf<openvdb::FloatGrid>("density", 1.f));
    grids.push_back(gridOf<openvdb::FloatGrid>("flames", 0.5f));
    grids.push_back(gridOf<openvdb::Vec3SGrid>("emission", openvdb::Vec3s(1.f, 0.5f, 0.1f)));
    grids.push_back(gridOf<openvdb::Vec3SGrid>("velocity", openvdb::Vec3s(0.f, 1.f, 0.f)));
    grids.push_back(gridOf<openvdb::DoubleGrid>("heat", 1.));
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
            if (entry.dirtyLocators.Intersects(HdVolumeFieldBindingSchema::GetDefaultLocator())) {
                refielded.push_back(entry.primPath);
            }
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    SdfPathVector added;
    SdfPathVector refielded;
};

bool
contains(const SdfPathVector& paths,
         const SdfPath& path)
{
    return std::find(paths.begin(), paths.end(), path) != paths.end();
}

std::vector<std::pair<TfToken, SdfPath>>
expected(const std::vector<std::pair<const char*, const char*>>& fields)
{
    std::vector<std::pair<TfToken, SdfPath>> result;
    for (const std::pair<const char*, const char*>& field : fields) {
        result.emplace_back(TfToken(field.first), fieldPath(field.second));
    }
    std::sort(result.begin(), result.end());

    return result;
}

// The material /Mine with one shader, connected to terminal in context's network.
HdContainerDataSourceHandle
materialSource(const char* context,
               const TfToken& terminal)
{
    const TfToken shader("/Mine/Shader");
    const HdDataSourceBaseHandle node = HdMaterialNodeSchema::Builder()
                                            .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("BaseVolume")))
                                            .Build();
    const HdDataSourceBaseHandle connection = HdMaterialConnectionSchema::Builder()
                                                  .SetUpstreamNodePath(HdRetainedTypedSampledDataSource<TfToken>::New(shader))
                                                  .SetUpstreamNodeOutputName(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("out")))
                                                  .Build();
    const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                               .SetNodes(HdRetainedContainerDataSource::New(shader, node))
                                               .SetTerminals(HdRetainedContainerDataSource::New(terminal, connection))
                                               .Build();
    const TfToken name(context);

    return HdRetainedContainerDataSource::New(HdMaterialSchema::GetSchemaToken(), HdMaterialSchema::BuildRetained(1, &name, &network));
}
} // anonymous namespace

TEST(MoonRayVolumeFields, AVolumeMoonRayRendersAsItIsIsUntouched)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(sceneOf({ { "density", file, "density" }, { "velocity", file, "velocity" } }));

    EXPECT_EQ(expected({ { "density", "density" }, { "velocity", "velocity" } }), fieldsOf(filter));
    EXPECT_TRUE(boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose).IsEmpty());
}

// MoonRay drops the whole volume over a float emission grid; without it the volume still renders.
TEST(MoonRayVolumeFields, AFloatEmissionFieldIsLeftOut)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(sceneOf({ { "density", file, "density" }, { "emission", file, "flames" } }));

    EXPECT_EQ(expected({ { "density", "density" } }), fieldsOf(filter));
    EXPECT_TRUE(boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose).IsEmpty());
}

TEST(MoonRayVolumeFields, ADensityOfAnotherTypeThanFloatIsLeftOutForAFloatField)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(sceneOf({ { "density", file, "heat" }, { "smoke", file, "density" } }));

    EXPECT_EQ(expected({ { "density", "smoke" }, { "smoke", "smoke" } }), fieldsOf(filter));
}

// Neither velocity nor emission is a density, whatever their grids.
TEST(MoonRayVolumeFields, WithoutDensityTheChosenFloatFieldIsBoundAsDensity)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(sceneOf({ { "flames", file, "flames" }, { "velocity", file, "velocity" }, { "vel", file, "velocity" } }));

    EXPECT_EQ(expected({ { "density", "flames" }, { "flames", "flames" }, { "vel", "vel" }, { "velocity", "velocity" } }), fieldsOf(filter));
}

// hdMoonray's default volume shader has a black emission colour, which would multiply the grid away.
TEST(MoonRayVolumeFields, AnUnboundVolumeWithAnRgbEmissionFieldIsBoundToTheEmissionMaterial)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(sceneOf({ { "density", file, "density" }, { "emission", file, "emission" } }));

    EXPECT_EQ(expected({ { "density", "density" }, { "emission", "emission" } }), fieldsOf(filter));
    for (const TfToken& purpose : { HdMaterialBindingsSchemaTokens->allPurpose, HdTokens->preview, HdTokens->full }) {
        EXPECT_EQ(MoonRayVolumeFields::getEmissionMaterialPath(), boundMaterial(filter, purpose)) << purpose;
    }
}

TEST(MoonRayVolumeFields, AVolumeWithItsOwnMaterialKeepsIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(sceneOf({ { "density", file, "density" }, { "emission", file, "emission" } }, true));

    EXPECT_EQ(kMine, boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose));
    EXPECT_EQ(expected({ { "density", "density" }, { "emission", "emission" } }), fieldsOf(filter));
}

TEST(MoonRayVolumeFields, AFieldWhoseFileCannotBeReadIsKept)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string missing = dir.filePath(QString::fromUtf8("missing.vdb")).toStdString();
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(sceneOf({ { "density", missing, "density" }, { "emission", missing, "flames" } }));

    EXPECT_EQ(expected({ { "density", "density" }, { "emission", "emission" } }), fieldsOf(filter));
}

TEST(MoonRayVolumeFields, TheEmissionMaterialIsAMoonRayBaseVolumeWithAWhiteEmission)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(sceneOf({ { "density", file, "density" } }));
    const SdfPath& material = MoonRayVolumeFields::getEmissionMaterialPath();

    const HdSceneIndexPrim prim = filter->GetPrim(material);
    ASSERT_EQ(HdPrimTypeTokens->material, prim.primType);
    EXPECT_TRUE(contains(filter->GetChildPrimPaths(SdfPath::AbsoluteRootPath()), material.GetParentPath()));
    EXPECT_TRUE(contains(filter->GetChildPrimPaths(material.GetParentPath()), material));

    const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(prim.dataSource).GetMaterialNetwork(TfTokenVector { TfToken("moonray") });
    ASSERT_TRUE(network.IsDefined());
    const HdMaterialConnectionSchema terminal = network.GetTerminals().Get(HdMaterialSchemaTokens->volume);
    ASSERT_TRUE(terminal.IsDefined());
    const HdMaterialNodeSchema shader = network.GetNodes().Get(tokenOf(terminal.GetUpstreamNodePath()));
    ASSERT_TRUE(shader.IsDefined());
    EXPECT_EQ(TfToken("BaseVolume"), tokenOf(shader.GetNodeIdentifier()));
    const HdSampledDataSourceHandle color = shader.GetParameters().Get(TfToken("emission_color")).GetValue();
    ASSERT_TRUE(bool(color));
    EXPECT_EQ(VtValue(GfVec3f(1.f)), color->GetValue(0.f));
}

// A field prim that comes to read another grid can change what is kept of its volume, and the
// emission material reaches the render index with the first volume.
TEST(MoonRayVolumeFields, AFieldThatComesToReadAnotherGridChangesItsVolume)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    scene->AddPrims({ { fieldPath("density"), TfToken("openvdbAsset"), fieldIn(file, "density") },
                      { fieldPath("emission"), TfToken("openvdbAsset"), fieldIn(file, "emission") } });
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);
    DirtyRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    scene->AddPrims({ { kVolume, HdPrimTypeTokens->volume, volumeSource({ { "density", file, "density" }, { "emission", file, "emission" } }, false) } });
    EXPECT_TRUE(contains(recorder.added, MoonRayVolumeFields::getEmissionMaterialPath()));
    EXPECT_EQ(expected({ { "density", "density" }, { "emission", "emission" } }), fieldsOf(filter));

    scene->AddPrims({ { fieldPath("emission"), TfToken("openvdbAsset"), fieldIn(file, "flames") } });
    EXPECT_TRUE(contains(recorder.refielded, kVolume));
    EXPECT_EQ(expected({ { "density", "density" } }), fieldsOf(filter));
    EXPECT_TRUE(boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose).IsEmpty());
    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

TEST(MoonRayVolumeFields, PlanFieldsFollowsTheLimits)
{
    const DelegateSupport::VolumeLimits moonRay = DelegateSupport::VolumeLimits::moonRay();
    const std::vector<DelegateSupport::FieldGrid> fire = {
        { TfToken("emission"), "float", false },
        { TfToken("flames"), "float", false },
        { TfToken("sdf"), "float", true },
        { TfToken("velocity"), "vec3s", false },
    };
    const DelegateSupport::FieldPlan plan = DelegateSupport::planFields(fire, moonRay);
    EXPECT_EQ(TfTokenVector { TfToken("emission") }, plan.leftOut);
    EXPECT_EQ(TfToken("flames"), plan.density);

    const DelegateSupport::FieldPlan unlimited = DelegateSupport::planFields(fire, DelegateSupport::VolumeLimits());
    EXPECT_TRUE(unlimited.leftOut.empty());
    EXPECT_TRUE(unlimited.density.IsEmpty());

    const std::vector<DelegateSupport::FieldGrid> vectorsOnly = {
        { TfToken("color"), "vec3s", false },
        { TfToken("unknown"), std::string(), false },
    };
    EXPECT_EQ(TfToken("unknown"), DelegateSupport::planFields(vectorsOnly, moonRay).density);
}

namespace {

const SdfPath kFire("/Fire");
const SdfPath kSmoke("/Smoke");
const SdfPath kMaterial("/Mtl");

TfToken
nodeOf(const SdfPath& material,
       const char* name)
{
    return material.AppendChild(TfToken(name)).GetToken();
}

HdDataSourceBaseHandle
parameterOf(const VtValue& value)
{
    return HdMaterialNodeParameterSchema::Builder().SetValue(HdRetainedSampledDataSource::New(value)).Build();
}

HdDataSourceBaseHandle
connectionTo(const TfToken& node,
             const TfToken& output)
{
    return HdMaterialConnectionSchema::Builder()
        .SetUpstreamNodePath(HdRetainedTypedSampledDataSource<TfToken>::New(node))
        .SetUpstreamNodeOutputName(HdRetainedTypedSampledDataSource<TfToken>::New(output))
        .Build();
}

// vdb_source as Natron authors it: the choice name, which hdMoonray maps to the enum's value.
const VtValue kFromTexture(TfToken("from texture"));
const VtValue kFromGeometry(TfToken("from OpenVdbGeometry"));

// A MoonRay BaseVolume whose emission colour is an OpenVdbMap of gridName, of vdbSource and naming
// geometry when it is not empty.
HdContainerDataSourceHandle
mapMaterial(const VtValue& vdbSource,
            const std::string& geometry,
            const std::string& gridName = std::string("flames"))
{
    TfTokenVector names = { TfToken("vdb_source"), TfToken("grid_name") };
    std::vector<HdDataSourceBaseHandle> values = { parameterOf(vdbSource), parameterOf(VtValue(gridName)) };
    if (!geometry.empty()) {
        names.push_back(TfToken("openvdb_geometry"));
        values.push_back(parameterOf(VtValue(geometry)));
    }
    const HdDataSourceBaseHandle map = HdMaterialNodeSchema::Builder()
                                           .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("OpenVdbMap")))
                                           .SetParameters(HdRetainedContainerDataSource::New(names.size(), names.data(), values.data()))
                                           .Build();
    const HdDataSourceBaseHandle connection = connectionTo(nodeOf(kMaterial, "Vdb"), TfToken("out"));
    const HdDataSourceBaseHandle volume = HdMaterialNodeSchema::Builder()
                                              .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("BaseVolume")))
                                              .SetInputConnections(HdRetainedContainerDataSource::New(TfToken("emission_color"), HdMaterialConnectionVectorSchema::BuildRetained(1, &connection)))
                                              .Build();
    const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                               .SetNodes(HdRetainedContainerDataSource::New(nodeOf(kMaterial, "Vol"), volume, nodeOf(kMaterial, "Vdb"), map))
                                               .SetTerminals(HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->volume, connectionTo(nodeOf(kMaterial, "Vol"), HdMaterialSchemaTokens->volume)))
                                               .Build();
    const TfToken context("moonray");

    return HdRetainedContainerDataSource::New(HdMaterialSchema::GetSchemaToken(), HdMaterialSchema::BuildRetained(1, &context, &network));
}

// A matrix whose value a test changes in place, as a moved prim's flattened transform does.
class MatrixSource
    : public HdMatrixDataSource {
public:
    HD_DECLARE_DATASOURCE(MatrixSource);

    VtValue GetValue(Time /*shutterOffset*/) override
    {
        return VtValue(matrix);
    }

    GfMatrix4d GetTypedValue(Time /*shutterOffset*/) override
    {
        return matrix;
    }

    bool GetContributingSampleTimesForInterval(Time /*startTime*/,
                                               Time /*endTime*/,
                                               std::vector<Time>* /*outSampleTimes*/) override
    {
        return false;
    }

    GfMatrix4d matrix = GfMatrix4d(1.);

private:
    MatrixSource() = default;
};

HdContainerDataSourceHandle
volumeBoundTo(const SdfPath& volume,
              const SdfPath& material,
              const HdMatrixDataSourceHandle& xform = HdMatrixDataSourceHandle())
{
    const TfToken name("density");
    const HdDataSourceBaseHandle field = HdRetainedTypedSampledDataSource<SdfPath>::New(volume.AppendChild(name));
    const TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
    const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder().SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material)).Build();
    HdMatrixDataSourceHandle placed = xform;
    if (!placed) {
        placed = HdRetainedTypedSampledDataSource<GfMatrix4d>::New(GfMatrix4d(1.));
    }
    const HdDataSourceBaseHandle matrix = HdXformSchema::Builder().SetMatrix(placed).Build();

    return HdRetainedContainerDataSource::New(HdVolumeFieldBindingSchema::GetSchemaToken(), HdVolumeFieldBindingSchema::BuildRetained(1, &name, &field),
                                              HdMaterialBindingsSchema::GetSchemaToken(), HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding),
                                              HdXformSchema::GetSchemaToken(), matrix);
}

// Two volumes, each with a density field of its own reading grid from file, bound to material.
void
addVolumes(const HdRetainedSceneIndexRefPtr& scene,
           const std::string& file,
           const char* grid,
           const HdContainerDataSourceHandle& material)
{
    scene->AddPrims({ { kMaterial, HdPrimTypeTokens->material, material } });
    for (const SdfPath& volume : { kFire, kSmoke }) {
        scene->AddPrims({ { volume.AppendChild(TfToken("density")), TfToken("openvdbAsset"), fieldIn(file, grid) } });
        scene->AddPrims({ { volume, HdPrimTypeTokens->volume, volumeBoundTo(volume, kMaterial) } });
    }
}

SdfPath
materialOf(const HdSceneIndexBaseRefPtr& filter,
           const SdfPath& volume)
{
    const HdMaterialBindingsSchema bindings = HdMaterialBindingsSchema::GetFromParent(filter->GetPrim(volume).dataSource);
    const HdPathDataSourceHandle path = bindings.GetMaterialBinding(HdMaterialBindingsSchemaTokens->allPurpose).GetPath();

    return path ? path->GetTypedValue(0.f) : SdfPath();
}

VtValue
valueOf(const HdMaterialNodeSchema& node,
        const char* parameter)
{
    const HdSampledDataSourceHandle value = node.GetParameters().Get(TfToken(parameter)).GetValue();

    return value ? value->GetValue(0.f) : VtValue();
}

// What the copy's map has for texture, which changes whenever MoonRay must reload the map.
VtValue
loadKeyOf(const HdSceneIndexBaseRefPtr& filter,
          const SdfPath& copy)
{
    const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(filter->GetPrim(copy).dataSource).GetMaterialNetwork(TfTokenVector { TfToken("moonray") });

    return valueOf(network.GetNodes().Get(nodeOf(copy, "Vdb")), "texture");
}

class CopyRecorder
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
                      const RemovedPrimEntries& entries) override
    {
        for (const RemovedPrimEntry& entry : entries) {
            removed.push_back(entry.primPath);
        }
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            if (entry.dirtyLocators.Intersects(HdMaterialSchema::GetDefaultLocator())) {
                rematerialed.push_back(entry.primPath);
            }
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    void clear()
    {
        added.clear();
        removed.clear();
        rematerialed.clear();
    }

    SdfPathVector added;
    SdfPathVector removed;
    SdfPathVector rematerialed;
};
} // anonymous namespace

// Each copy names its own volume, which hdMoonray resolves to that volume's file, grids and
// transform; the nodes move under the copy, as hdMoonray names its shaders by node path.
TEST(MoonRayVolumeFields, EachVolumeBoundToABoundVolumeMapGetsItsOwnCopy)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);
    CopyRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));
    addVolumes(scene, file, "density", mapMaterial(kFromGeometry, std::string()));

    const SdfPath fireCopy = materialOf(filter, kFire);
    const SdfPath smokeCopy = materialOf(filter, kSmoke);
    EXPECT_NE(fireCopy, smokeCopy);
    EXPECT_TRUE(MoonRayVolumeFields::isBoundVolumeMaterialPath(fireCopy)) << fireCopy;
    EXPECT_TRUE(MoonRayVolumeFields::isBoundVolumeMaterialPath(smokeCopy)) << smokeCopy;
    EXPECT_EQ(kFire, fireCopy.GetParentPath());
    EXPECT_EQ(kSmoke, smokeCopy.GetParentPath());
    EXPECT_TRUE(contains(recorder.added, fireCopy));
    EXPECT_TRUE(contains(recorder.added, smokeCopy));
    EXPECT_TRUE(contains(filter->GetChildPrimPaths(kFire), fireCopy));
    EXPECT_FALSE(contains(filter->GetChildPrimPaths(kFire), smokeCopy));

    for (const std::pair<SdfPath, SdfPath>& volumeCopy : { std::make_pair(kFire, fireCopy), std::make_pair(kSmoke, smokeCopy) }) {
        const SdfPath& copy = volumeCopy.second;
        const HdSceneIndexPrim prim = filter->GetPrim(copy);
        ASSERT_EQ(HdPrimTypeTokens->material, prim.primType) << copy;
        const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(prim.dataSource).GetMaterialNetwork(TfTokenVector { TfToken("moonray") });
        ASSERT_TRUE(network.IsDefined());
        EXPECT_FALSE(network.GetNodes().Get(nodeOf(kMaterial, "Vdb")).IsDefined());
        const HdMaterialNodeSchema map = network.GetNodes().Get(nodeOf(copy, "Vdb"));
        ASSERT_TRUE(map.IsDefined()) << copy;
        EXPECT_EQ(VtValue(volumeCopy.first.GetString()), valueOf(map, "openvdb_geometry"));
        EXPECT_EQ(VtValue(std::string("flames")), valueOf(map, "grid_name"));
        EXPECT_EQ(kFromGeometry, valueOf(map, "vdb_source"));
        EXPECT_TRUE(valueOf(map, "texture").IsHolding<std::string>()) << copy;
        const HdMaterialNodeSchema volume = network.GetNodes().Get(nodeOf(copy, "Vol"));
        ASSERT_TRUE(volume.IsDefined());
        const HdMaterialConnectionVectorSchema emission = volume.GetInputConnections().Get(TfToken("emission_color"));
        ASSERT_EQ(size_t(1), emission.GetNumElements());
        EXPECT_EQ(nodeOf(copy, "Vdb"), tokenOf(emission.GetElement(0).GetUpstreamNodePath()));
        EXPECT_EQ(nodeOf(copy, "Vol"), tokenOf(network.GetTerminals().Get(HdMaterialSchemaTokens->volume).GetUpstreamNodePath()));
    }

    const HdMaterialNetworkSchema source = HdMaterialSchema::GetFromParent(filter->GetPrim(kMaterial).dataSource).GetMaterialNetwork(TfTokenVector { TfToken("moonray") });
    EXPECT_TRUE(valueOf(source.GetNodes().Get(nodeOf(kMaterial, "Vdb")), "openvdb_geometry").IsEmpty());
    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

// MoonRay never deletes a map, so a volume whose grids change keeps its copy, dirtied with a new
// texture, which reloads the map in place.
TEST(MoonRayVolumeFields, AGridChangeReloadsOnlyItsVolumesCopyInPlace)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);
    CopyRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));
    addVolumes(scene, file, "density", mapMaterial(kFromGeometry, std::string()));
    const SdfPath fireCopy = materialOf(filter, kFire);
    const SdfPath smokeCopy = materialOf(filter, kSmoke);
    const VtValue fireKey = loadKeyOf(filter, fireCopy);
    const VtValue smokeKey = loadKeyOf(filter, smokeCopy);
    ASSERT_TRUE(fireKey.IsHolding<std::string>());
    ASSERT_TRUE(smokeKey.IsHolding<std::string>());

    recorder.clear();
    scene->AddPrims({ { kFire.AppendChild(TfToken("density")), TfToken("openvdbAsset"), fieldIn(file, "flames") } });
    EXPECT_EQ(fireCopy, materialOf(filter, kFire));
    EXPECT_TRUE(contains(recorder.rematerialed, fireCopy));
    EXPECT_FALSE(contains(recorder.added, fireCopy));
    EXPECT_TRUE(recorder.removed.empty());
    EXPECT_NE(fireKey, loadKeyOf(filter, fireCopy));
    EXPECT_EQ(smokeCopy, materialOf(filter, kSmoke));
    EXPECT_FALSE(contains(recorder.rematerialed, smokeCopy));
    EXPECT_EQ(smokeKey, loadKeyOf(filter, smokeCopy));
    const VtValue newFireKey = loadKeyOf(filter, fireCopy);

    // Dirtied with nothing changed, the copy is dirtied and its map not reloaded.
    recorder.clear();
    scene->DirtyPrims({ { kSmoke.AppendChild(TfToken("density")), HdVolumeFieldSchema::GetDefaultLocator() } });
    EXPECT_EQ(smokeCopy, materialOf(filter, kSmoke));
    EXPECT_TRUE(contains(recorder.rematerialed, smokeCopy));
    EXPECT_FALSE(contains(recorder.rematerialed, fireCopy));
    EXPECT_TRUE(recorder.removed.empty());
    EXPECT_EQ(smokeKey, loadKeyOf(filter, smokeCopy));

    // A change of the source material that leaves its maps alone reloads none of them.
    recorder.clear();
    scene->DirtyPrims({ { kMaterial, HdMaterialSchema::GetDefaultLocator() } });
    EXPECT_TRUE(contains(recorder.rematerialed, fireCopy));
    EXPECT_TRUE(contains(recorder.rematerialed, smokeCopy));
    EXPECT_TRUE(recorder.removed.empty());
    EXPECT_EQ(newFireKey, loadKeyOf(filter, fireCopy));
    EXPECT_EQ(smokeKey, loadKeyOf(filter, smokeCopy));
    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

// Every change MoonRay reads only on load gives the map a new texture under the same copy: the
// field's file, its grid, the volume's transform (dirtied in place, as a flattened transform is)
// and the map's grid name. However many there are, the volume keeps one copy.
TEST(MoonRayVolumeFields, EachChangeTheMapReadsOnLoadReloadsItUnderTheSameCopy)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const std::string otherFile = dir.filePath(QString::fromUtf8("fire-next.vdb")).toStdString();
    ASSERT_TRUE(QFile::copy(QString::fromStdString(file), QString::fromStdString(otherFile)));
    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);
    CopyRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));
    const MatrixSource::Handle xform = MatrixSource::New();
    scene->AddPrims({ { kMaterial, HdPrimTypeTokens->material, mapMaterial(kFromGeometry, std::string()) } });
    scene->AddPrims({ { kFire.AppendChild(TfToken("density")), TfToken("openvdbAsset"), fieldIn(file, "density") } });
    scene->AddPrims({ { kFire, HdPrimTypeTokens->volume, volumeBoundTo(kFire, kMaterial, xform) } });
    const SdfPath copy = materialOf(filter, kFire);
    ASSERT_TRUE(MoonRayVolumeFields::isBoundVolumeMaterialPath(copy)) << copy;
    std::vector<VtValue> seen { loadKeyOf(filter, copy) };

    const auto expectReload = [&](const char* change) {
        EXPECT_EQ(copy, materialOf(filter, kFire)) << change;
        EXPECT_TRUE(contains(recorder.rematerialed, copy)) << change;
        EXPECT_FALSE(contains(recorder.added, copy)) << change;
        EXPECT_TRUE(recorder.removed.empty()) << change;
        const VtValue key = loadKeyOf(filter, copy);
        EXPECT_TRUE(key.IsHolding<std::string>()) << change;
        EXPECT_TRUE(std::find(seen.begin(), seen.end(), key) == seen.end()) << change;
        const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(filter->GetPrim(copy).dataSource).GetMaterialNetwork(TfTokenVector { TfToken("moonray") });
        EXPECT_EQ(VtValue(kFire.GetString()), valueOf(network.GetNodes().Get(nodeOf(copy, "Vdb")), "openvdb_geometry")) << change;
        seen.push_back(key);
        recorder.clear();
    };

    recorder.clear();
    scene->AddPrims({ { kFire.AppendChild(TfToken("density")), TfToken("openvdbAsset"), fieldIn(otherFile, "density") } });
    expectReload("field file");

    scene->AddPrims({ { kFire.AppendChild(TfToken("density")), TfToken("openvdbAsset"), fieldIn(otherFile, "flames") } });
    expectReload("field grid");

    xform->matrix = GfMatrix4d(1.).SetTranslate(GfVec3d(2., 0., 0.));
    scene->DirtyPrims({ { kFire, HdXformSchema::GetDefaultLocator() } });
    expectReload("transform");

    scene->AddPrims({ { kMaterial, HdPrimTypeTokens->material, mapMaterial(kFromGeometry, std::string(), "density") } });
    expectReload("map grid name");

    std::size_t copies = 0;
    for (const SdfPath& child : filter->GetChildPrimPaths(kFire)) {
        copies += MoonRayVolumeFields::isBoundVolumeMaterialPath(child) ? 1 : 0;
    }
    EXPECT_EQ(std::size_t(1), copies);
    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

// A map that no longer samples the bound volume takes the copies away and binds the material back.
TEST(MoonRayVolumeFields, AMaterialThatLosesItsBoundVolumeMapLosesItsCopies)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);
    CopyRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));
    addVolumes(scene, file, "density", mapMaterial(kFromGeometry, std::string()));
    const SdfPath fireCopy = materialOf(filter, kFire);
    const SdfPath smokeCopy = materialOf(filter, kSmoke);

    recorder.clear();
    scene->AddPrims({ { kMaterial, HdPrimTypeTokens->material, mapMaterial(kFromTexture, std::string()) } });
    EXPECT_TRUE(contains(recorder.removed, fireCopy));
    EXPECT_TRUE(contains(recorder.removed, smokeCopy));
    EXPECT_EQ(kMaterial, materialOf(filter, kFire));
    EXPECT_EQ(kMaterial, materialOf(filter, kSmoke));
    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

class MoonRayVolumeFieldsNoBoundVolumeMap
    : public ::testing::TestWithParam<std::pair<VtValue, std::string>> {
};

TEST_P(MoonRayVolumeFieldsNoBoundVolumeMap, LeavesTheVolumeAndItsMaterialAlone)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);
    CopyRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));
    addVolumes(scene, file, "density", mapMaterial(GetParam().first, GetParam().second));

    for (const SdfPath& volume : { kFire, kSmoke }) {
        EXPECT_EQ(kMaterial, materialOf(filter, volume));
        for (const SdfPath& added : recorder.added) {
            EXPECT_FALSE(MoonRayVolumeFields::isBoundVolumeMaterialPath(added)) << added;
        }
        for (const SdfPath& child : filter->GetChildPrimPaths(volume)) {
            EXPECT_FALSE(MoonRayVolumeFields::isBoundVolumeMaterialPath(child)) << child;
        }
    }
    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

// A map reading its texture, and one naming its geometry, which hdMoonray resolves itself.
INSTANTIATE_TEST_CASE_P(MoonRayVolumeFields,
                        MoonRayVolumeFieldsNoBoundVolumeMap,
                        ::testing::Values(std::make_pair(kFromTexture, std::string()), std::make_pair(kFromGeometry, std::string("/Fire"))));

namespace {

// A MoonRay BaseVolume and nothing else, as most volumes' materials are.
HdContainerDataSourceHandle
plainMaterial()
{
    const HdDataSourceBaseHandle density = parameterOf(VtValue(2.f));
    const TfToken densityName("attenuation_intensity");
    const HdDataSourceBaseHandle volume = HdMaterialNodeSchema::Builder()
                                              .SetNodeIdentifier(HdRetainedTypedSampledDataSource<TfToken>::New(TfToken("BaseVolume")))
                                              .SetParameters(HdRetainedContainerDataSource::New(1, &densityName, &density))
                                              .Build();
    const HdDataSourceBaseHandle network = HdMaterialNetworkSchema::Builder()
                                               .SetNodes(HdRetainedContainerDataSource::New(nodeOf(kMaterial, "Vol"), volume))
                                               .SetTerminals(HdRetainedContainerDataSource::New(HdMaterialSchemaTokens->volume, connectionTo(nodeOf(kMaterial, "Vol"), HdMaterialSchemaTokens->volume)))
                                               .Build();
    const TfToken context("moonray");

    return HdRetainedContainerDataSource::New(HdMaterialSchema::GetSchemaToken(), HdMaterialSchema::BuildRetained(1, &context, &network));
}

// Every notice a scene index sends, in order.
class NoticeRecorder
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            added.emplace_back(entry.primPath, entry.primType);
        }
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& entries) override
    {
        for (const RemovedPrimEntry& entry : entries) {
            removed.push_back(entry.primPath);
        }
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            dirtied.emplace_back(entry.primPath, entry.dirtyLocators);
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    void clear()
    {
        added.clear();
        removed.clear();
        dirtied.clear();
    }

    std::vector<std::pair<SdfPath, TfToken>> added;
    SdfPathVector removed;
    std::vector<std::pair<SdfPath, HdDataSourceLocatorSet>> dirtied;
};

void
expectSameNotices(const NoticeRecorder& input,
                  const NoticeRecorder& output,
                  const char* change)
{
    EXPECT_TRUE(input.added == output.added) << change;
    EXPECT_TRUE(input.removed == output.removed) << change;
    EXPECT_TRUE(input.dirtied == output.dirtied) << change;
}
} // anonymous namespace

// A volume whose material has no bound-volume map reaches MoonRay exactly as its scene has it: the
// same prims, the same data sources and the same notices, whatever changes.
TEST(MoonRayVolumeFields, AVolumeWithAnOrdinaryMaterialPassesThroughUnchanged)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);
    NoticeRecorder input;
    NoticeRecorder output;
    scene->AddObserver(HdSceneIndexObserverPtr(&input));
    filter->AddObserver(HdSceneIndexObserverPtr(&output));
    addVolumes(scene, file, "density", plainMaterial());

    // The defaults scope and its emission material come with the first volume, map or not.
    std::vector<std::pair<SdfPath, TfToken>> announced = input.added;
    announced.emplace_back(MoonRayVolumeFields::getEmissionMaterialPath().GetParentPath(), TfToken());
    announced.emplace_back(MoonRayVolumeFields::getEmissionMaterialPath(), HdPrimTypeTokens->material);
    std::sort(announced.begin(), announced.end());
    std::vector<std::pair<SdfPath, TfToken>> sent = output.added;
    std::sort(sent.begin(), sent.end());
    EXPECT_TRUE(announced == sent);
    EXPECT_TRUE(output.removed.empty());
    EXPECT_TRUE(output.dirtied.empty());

    for (const SdfPath& path : { kMaterial, kFire, kSmoke, kFire.AppendChild(TfToken("density")), kSmoke.AppendChild(TfToken("density")) }) {
        const HdSceneIndexPrim in = scene->GetPrim(path);
        const HdSceneIndexPrim out = filter->GetPrim(path);
        EXPECT_EQ(in.primType, out.primType) << path;
        EXPECT_TRUE(in.dataSource == out.dataSource) << path;
        EXPECT_EQ(scene->GetChildPrimPaths(path), filter->GetChildPrimPaths(path)) << path;
    }

    input.clear();
    output.clear();
    scene->DirtyPrims({ { kMaterial, HdMaterialSchema::GetDefaultLocator() } });
    expectSameNotices(input, output, "material");

    input.clear();
    output.clear();
    scene->DirtyPrims({ { kFire, HdXformSchema::GetDefaultLocator() } });
    expectSameNotices(input, output, "transform");

    input.clear();
    output.clear();
    scene->DirtyPrims({ { kFire, HdDataSourceLocatorSet { HdMaterialBindingsSchema::GetDefaultLocator(), HdVolumeFieldBindingSchema::GetDefaultLocator() } } });
    expectSameNotices(input, output, "bindings");

    input.clear();
    output.clear();
    scene->AddPrims({ { kMaterial, HdPrimTypeTokens->material, plainMaterial() } });
    expectSameNotices(input, output, "material replaced");

    input.clear();
    output.clear();
    scene->AddPrims({ { kFire, HdPrimTypeTokens->volume, volumeBoundTo(kFire, kMaterial) } });
    expectSameNotices(input, output, "volume replaced");

    filter->RemoveObserver(HdSceneIndexObserverPtr(&output));
    scene->RemoveObserver(HdSceneIndexObserverPtr(&input));
}

// A material without a volume terminal has nothing for a volume, which renders as an unbound one.
TEST(MoonRayVolumeFields, AMaterialWithoutAVolumeTerminalIsUnbound)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdRetainedSceneIndexRefPtr scene = sceneOf({ { "density", file, "density" } }, true);
    scene->AddPrims({ { kMine, HdPrimTypeTokens->material, materialSource("moonray", HdMaterialSchemaTokens->surface) } });
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);

    EXPECT_TRUE(boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose).IsEmpty());
    EXPECT_EQ(expected({ { "density", "density" } }), fieldsOf(filter));
}

TEST(MoonRayVolumeFields, AMaterialWithoutAVolumeTerminalGivesWayToTheEmissionMaterial)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdRetainedSceneIndexRefPtr scene = sceneOf({ { "density", file, "density" }, { "emission", file, "emission" } }, true);
    scene->AddPrims({ { kMine, HdPrimTypeTokens->material, materialSource("mtlx", HdMaterialSchemaTokens->surface) } });
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);

    EXPECT_EQ(MoonRayVolumeFields::getEmissionMaterialPath(), boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose));
}

TEST(MoonRayVolumeFields, AMaterialWithAMoonRayOrMaterialXVolumeTerminalIsKept)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    for (const char* context : { "moonray", "mtlx" }) {
        const HdRetainedSceneIndexRefPtr scene = sceneOf({ { "density", file, "density" } }, true);
        scene->AddPrims({ { kMine, HdPrimTypeTokens->material, materialSource(context, HdMaterialSchemaTokens->volume) } });
        const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);

        EXPECT_EQ(kMine, boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose)) << context;
    }
}

// The binding depends on the material's terminals, so a change of the material dirties the volume.
TEST(MoonRayVolumeFields, AMaterialThatGainsAVolumeTerminalIsBoundAgain)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    const HdRetainedSceneIndexRefPtr scene = sceneOf({ { "density", file, "density" } }, true);
    scene->AddPrims({ { kMine, HdPrimTypeTokens->material, materialSource("moonray", HdMaterialSchemaTokens->surface) } });
    const HdSceneIndexBaseRefPtr filter = MoonRayVolumeFields::New(scene);
    DirtyRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));
    EXPECT_TRUE(boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose).IsEmpty());

    scene->DirtyPrims({ { kMine, HdMaterialSchema::GetDefaultLocator() } });
    EXPECT_TRUE(contains(recorder.refielded, kVolume));
    recorder.refielded.clear();

    scene->AddPrims({ { kMine, HdPrimTypeTokens->material, materialSource("moonray", HdMaterialSchemaTokens->volume) } });
    EXPECT_TRUE(contains(recorder.refielded, kVolume));
    EXPECT_EQ(kMine, boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose));
    filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
}

// The volume terminal the filter keeps the binding for must survive a translation that fails, in
// whichever order the two scene indices run, or the volume reaches MoonRay without a volume shader.
TEST(MoonRayVolumeFields, AnUntranslatableMaterialXVolumeKeepsItsBindingAndAVolumeTerminal)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string file = writeFire(dir);
    static const TfTokenVector moonRay = { TfToken("moonray") };
    for (bool filterFirst : { false, true }) {
        const HdRetainedSceneIndexRefPtr scene = sceneOf({ { "density", file, "density" } }, true);
        scene->AddPrims({ { kMine, HdPrimTypeTokens->material, materialSource("mtlx", HdMaterialSchemaTokens->volume) } });
        const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(std::set<std::string>());
        const HdSceneIndexBaseRefPtr filter = filterFirst
            ? HdSceneIndexBaseRefPtr(MtlxSceneIndex::New(MoonRayVolumeFields::New(scene), backend, nullptr))
            : HdSceneIndexBaseRefPtr(MoonRayVolumeFields::New(MtlxSceneIndex::New(scene, backend, nullptr)));

        EXPECT_EQ(kMine, boundMaterial(filter, HdMaterialBindingsSchemaTokens->allPurpose)) << filterFirst;
        const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(filter->GetPrim(kMine).dataSource).GetMaterialNetwork(moonRay);
        const HdMaterialConnectionSchema volume = network.GetTerminals().Get(HdMaterialSchemaTokens->volume);
        ASSERT_TRUE(volume.IsDefined()) << filterFirst;
        const HdTokenDataSourceHandle shader = volume.GetUpstreamNodePath();
        ASSERT_TRUE(shader != nullptr) << filterFirst;
        const HdMaterialNodeSchema node = network.GetNodes().Get(shader->GetTypedValue(0.f));
        EXPECT_EQ(TfToken("BaseVolume"), tokenOf(node.GetNodeIdentifier())) << filterFirst;
    }
}
