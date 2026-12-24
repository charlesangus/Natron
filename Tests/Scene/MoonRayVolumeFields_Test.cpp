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

#include <QTemporaryDir>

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
