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
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/vec3f.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/tokens.h>

#include "Engine/Nodes/Scene/NoMaterialFallback.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const SdfPath kLook("/Looks/grey");
const SdfPath kUnboundMesh("/unboundMesh");
const SdfPath kBoundMesh("/boundMesh");
const SdfPath kVolume("/volume");
const SdfPath kPoints("/points");
const SdfPath kTranslucentMesh("/translucentMesh");
const SdfPath kColoredMesh("/coloredMesh");
const SdfPath kColoredTranslucentMesh("/coloredTranslucentMesh");
const SdfPath kUnboundCube("/unboundCube");
const SdfPath kUnboundSphere("/unboundSphere");
const SdfPath kBoundCube("/boundCube");

HdContainerDataSourceHandle
boundTo(const SdfPath& material,
        const TfToken& purpose)
{
    const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
                                               .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material))
                                               .Build();

    return HdRetainedContainerDataSource::New(HdMaterialBindingsSchema::GetSchemaToken(), HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding));
}

HdContainerDataSourceHandle
withPrimvars(bool color,
             bool opacity,
             const TfToken& interpolation = HdPrimvarSchemaTokens->constant)
{
    std::vector<TfToken> names;
    std::vector<HdDataSourceBaseHandle> values;
    const auto add = [&](const TfToken& name, const VtValue& value) {
        names.push_back(name);
        values.push_back(HdPrimvarSchema::Builder()
                             .SetPrimvarValue(HdRetainedSampledDataSource::New(value))
                             .SetInterpolation(HdRetainedTypedSampledDataSource<TfToken>::New(interpolation))
                             .Build());
    };
    if (color) {
        add(HdTokens->displayColor, VtValue(GfVec3f(1.f, 0.f, 0.f)));
    }
    if (opacity) {
        add(HdTokens->displayOpacity, VtValue(0.5f));
    }

    return HdRetainedContainerDataSource::New(HdPrimvarsSchema::GetSchemaToken(), HdPrimvarsSchema::BuildRetained(names.size(), names.data(), values.data()));
}

HdContainerDataSourceHandle
withDisplayOpacity()
{
    return withPrimvars(false, true);
}

HdDataSourceBaseHandle
instancedBy(const SdfPath& instancer)
{
    return HdInstancedBySchema::Builder().SetPaths(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(VtArray<SdfPath> { instancer })).Build();
}

// An instanced prim, with its own primvars when given them.
HdContainerDataSourceHandle
instancedPrim(const SdfPath& instancer,
              const HdContainerDataSourceHandle& own = HdContainerDataSourceHandle())
{
    const HdContainerDataSourceHandle prim = HdRetainedContainerDataSource::New(HdInstancedBySchema::GetSchemaToken(), instancedBy(instancer));

    return own ? HdOverlayContainerDataSource::New(prim, own) : prim;
}

SdfPath
boundMaterial(const HdSceneIndexBaseRefPtr& scene,
              const SdfPath& path,
              const TfToken& purpose = HdMaterialBindingsSchemaTokens->allPurpose)
{
    const HdSceneIndexPrim prim = scene->GetPrim(path);
    const HdPathDataSourceHandle material = HdMaterialBindingsSchema::GetFromParent(prim.dataSource).GetMaterialBinding(purpose).GetPath();

    return material ? material->GetTypedValue(0.f) : SdfPath();
}

class Recorder
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            added.push_back(entry);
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
            if (entry.dirtyLocators.Contains(HdMaterialBindingsSchema::GetDefaultLocator())) {
                rebound.insert(entry.primPath);
            }
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    std::vector<AddedPrimEntry> added;
    std::set<SdfPath> rebound;
};

std::vector<HdSceneIndexObserver::AddedPrimEntry>::const_iterator
findAdded(const std::vector<HdSceneIndexObserver::AddedPrimEntry>& added,
          const SdfPath& path)
{
    return std::find_if(added.begin(), added.end(), [&path](const HdSceneIndexObserver::AddedPrimEntry& entry) { return entry.primPath == path; });
}

} // anonymous namespace

TEST(NoMaterialFallback, BindsUnboundGeometryOnly)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    scene->AddPrims({ { kUnboundMesh, HdPrimTypeTokens->mesh, HdRetainedContainerDataSource::New() },
                      { kBoundMesh, HdPrimTypeTokens->mesh, boundTo(kLook, HdTokens->full) },
                      { kVolume, HdPrimTypeTokens->volume, HdRetainedContainerDataSource::New() },
                      { kPoints, HdPrimTypeTokens->points, HdRetainedContainerDataSource::New() },
                      { kTranslucentMesh, HdPrimTypeTokens->mesh, withDisplayOpacity() },
                      { kColoredMesh, HdPrimTypeTokens->mesh, withPrimvars(true, false) },
                      { kColoredTranslucentMesh, HdPrimTypeTokens->mesh, withPrimvars(true, true) } });
    const HdSceneIndexBaseRefPtr filter = NoMaterialFallback::New(scene);
    ASSERT_TRUE(filter != nullptr);

    EXPECT_EQ(boundMaterial(filter, kUnboundMesh), NoMaterialFallback::getMaterialPath());
    EXPECT_EQ(boundMaterial(filter, kUnboundMesh, HdTokens->preview), NoMaterialFallback::getMaterialPath());
    EXPECT_EQ(boundMaterial(filter, kPoints), NoMaterialFallback::getMaterialPath());
    EXPECT_EQ(boundMaterial(filter, kTranslucentMesh), NoMaterialFallback::getOpacityMaterialPath());
    EXPECT_EQ(boundMaterial(filter, kColoredMesh), NoMaterialFallback::getColorMaterialPath());
    EXPECT_EQ(boundMaterial(filter, kColoredTranslucentMesh), NoMaterialFallback::getColorOpacityMaterialPath());

    // A binding for a purpose the renderer may not draw with still counts as bound.
    EXPECT_TRUE(boundMaterial(filter, kBoundMesh).IsEmpty());
    EXPECT_EQ(boundMaterial(filter, kBoundMesh, HdTokens->full), kLook);
    EXPECT_TRUE(boundMaterial(filter, kVolume).IsEmpty());
}

// Some delegates convert implicit shapes to meshes downstream of this filter, so it sees them unconverted.
TEST(NoMaterialFallback, BindsUnboundImplicitShapes)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    scene->AddPrims({ { kUnboundCube, HdPrimTypeTokens->cube, HdRetainedContainerDataSource::New() },
                      { kUnboundSphere, HdPrimTypeTokens->sphere, withPrimvars(true, false) },
                      { kBoundCube, HdPrimTypeTokens->cube, boundTo(kLook, HdMaterialBindingsSchemaTokens->allPurpose) } });
    const HdSceneIndexBaseRefPtr filter = NoMaterialFallback::New(scene);
    ASSERT_TRUE(filter != nullptr);

    EXPECT_EQ(filter->GetPrim(kUnboundCube).primType, HdPrimTypeTokens->cube);
    EXPECT_EQ(boundMaterial(filter, kUnboundCube), NoMaterialFallback::getMaterialPath());
    EXPECT_EQ(boundMaterial(filter, kUnboundCube, HdTokens->preview), NoMaterialFallback::getMaterialPath());
    EXPECT_EQ(boundMaterial(filter, kUnboundSphere), NoMaterialFallback::getColorMaterialPath());
    EXPECT_EQ(boundMaterial(filter, kBoundCube), kLook);
}

TEST(NoMaterialFallback, ListsAndAnnouncesTheMaterials)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdSceneIndexBaseRefPtr filter = NoMaterialFallback::New(scene);
    ASSERT_TRUE(filter != nullptr);
    Recorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    const SdfPath& material = NoMaterialFallback::getMaterialPath();
    const SdfPath scope = material.GetParentPath();
    const SdfPathVector rootChildren = filter->GetChildPrimPaths(SdfPath::AbsoluteRootPath());
    EXPECT_NE(std::find(rootChildren.begin(), rootChildren.end(), scope), rootChildren.end());
    const SdfPathVector scopeChildren = filter->GetChildPrimPaths(scope);
    EXPECT_NE(std::find(scopeChildren.begin(), scopeChildren.end(), material), scopeChildren.end());
    EXPECT_NE(std::find(scopeChildren.begin(), scopeChildren.end(), NoMaterialFallback::getOpacityMaterialPath()), scopeChildren.end());

    scene->AddPrims({ { kVolume, HdPrimTypeTokens->volume, HdRetainedContainerDataSource::New() } });
    EXPECT_EQ(findAdded(recorder.added, material), recorder.added.end());

    scene->AddPrims({ { kUnboundMesh, HdPrimTypeTokens->mesh, HdRetainedContainerDataSource::New() } });
    const std::vector<HdSceneIndexObserver::AddedPrimEntry>::const_iterator announced = findAdded(recorder.added, material);
    ASSERT_TRUE(announced != recorder.added.end());
    EXPECT_EQ(announced->primType, HdPrimTypeTokens->material);
    EXPECT_LT(findAdded(recorder.added, kUnboundMesh), announced);

    const std::size_t count = recorder.added.size();
    scene->AddPrims({ { kPoints, HdPrimTypeTokens->points, HdRetainedContainerDataSource::New() } });
    EXPECT_EQ(recorder.added.size(), count + 1);

    const SdfPath& colorMaterial = NoMaterialFallback::getColorMaterialPath();
    const HdSceneIndexPrim prim = filter->GetPrim(colorMaterial);
    EXPECT_EQ(prim.primType, HdPrimTypeTokens->material);
    HdMaterialSchema schema = HdMaterialSchema::GetFromParent(prim.dataSource);
    const HdMaterialNodeSchema reader = schema.GetMaterialNetwork().GetNodes().Get(colorMaterial.AppendChild(TfToken("displayColorReader")).GetToken());
    const HdTokenDataSourceHandle identifier = reader.GetNodeIdentifier();
    ASSERT_TRUE(identifier != nullptr);
    EXPECT_EQ(identifier->GetTypedValue(0.f), TfToken("UsdPrimvarReader_float3"));
    const HdSampledDataSourceHandle fallback = reader.GetParameters().Get(TfToken("fallback")).GetValue();
    ASSERT_TRUE(fallback != nullptr);
    EXPECT_EQ(fallback->GetValue(0.f), VtValue(GfVec3f(NoMaterialFallback::kDiffuseGrey)));
}

TEST(NoMaterialFallback, ShadesAPrimWithoutDisplayColorWithAConstant)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const HdSceneIndexBaseRefPtr filter = NoMaterialFallback::New(scene);
    ASSERT_TRUE(filter != nullptr);

    for (const SdfPath& path : { NoMaterialFallback::getMaterialPath(), NoMaterialFallback::getOpacityMaterialPath() }) {
        const HdSceneIndexPrim prim = filter->GetPrim(path);
        const HdMaterialNetworkSchema network = HdMaterialSchema::GetFromParent(prim.dataSource).GetMaterialNetwork();
        EXPECT_FALSE(bool(network.GetNodes().Get(path.AppendChild(TfToken("displayColorReader")).GetToken())));
        const HdMaterialNodeSchema surface = network.GetNodes().Get(path.AppendChild(TfToken("surface")).GetToken());
        const HdSampledDataSourceHandle diffuse = surface.GetParameters().Get(TfToken("diffuseColor")).GetValue();
        ASSERT_TRUE(diffuse != nullptr);
        EXPECT_EQ(diffuse->GetValue(0.f), VtValue(GfVec3f(NoMaterialFallback::kDiffuseGrey)));
        EXPECT_FALSE(bool(surface.GetInputConnections().Get(TfToken("diffuseColor"))));
    }
}

TEST(NoMaterialFallback, WidensBindingAndOpacityDirties)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    scene->AddPrims({ { kUnboundMesh, HdPrimTypeTokens->mesh, HdRetainedContainerDataSource::New() },
                      { kBoundMesh, HdPrimTypeTokens->mesh, boundTo(kLook, HdTokens->full) } });
    const HdSceneIndexBaseRefPtr filter = NoMaterialFallback::New(scene);
    ASSERT_TRUE(filter != nullptr);
    Recorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    scene->DirtyPrims({ { kBoundMesh, HdMaterialBindingsSchema::GetDefaultLocator().Append(HdTokens->full) },
                        { kUnboundMesh, HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayOpacity) } });
    EXPECT_EQ(recorder.rebound.count(kBoundMesh), 1u);
    EXPECT_EQ(recorder.rebound.count(kUnboundMesh), 1u);

    recorder.rebound.clear();
    scene->DirtyPrims({ { kUnboundMesh, HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayColor) } });
    EXPECT_EQ(recorder.rebound.count(kUnboundMesh), 1u);

    recorder.rebound.clear();
    scene->DirtyPrims({ { kUnboundMesh, HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->points) } });
    EXPECT_TRUE(recorder.rebound.empty());

    // A whole-primvars dirty, as native geometry edits send, rebinds only the prim shown the fallback.
    scene->DirtyPrims({ { kUnboundMesh, HdPrimvarsSchema::GetDefaultLocator() },
                        { kBoundMesh, HdPrimvarsSchema::GetDefaultLocator() } });
    EXPECT_EQ(recorder.rebound.count(kUnboundMesh), 1u);
    EXPECT_EQ(recorder.rebound.count(kBoundMesh), 0u);

    recorder.rebound.clear();
    scene->DirtyPrims({ { kBoundMesh, HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayColor) },
                        { kBoundMesh, HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayOpacity) } });
    EXPECT_TRUE(recorder.rebound.empty());

    scene->AddPrims({ { kBoundMesh, HdPrimTypeTokens->mesh, HdRetainedContainerDataSource::New() } });
    EXPECT_EQ(boundMaterial(filter, kBoundMesh), NoMaterialFallback::getMaterialPath());
}

TEST(NoMaterialFallback, ReadsInstancerPrimvarsWhereTheDelegateDoes)
{
    const SdfPath outer("/outer");
    const SdfPath instancer("/outer/instancer");
    const SdfPath prototype("/outer/instancer/prototype");
    const SdfPath boundPrototype("/outer/instancer/boundPrototype");
    const SdfPath constantInstancer("/constantInstancer");
    const SdfPath constantPrototype("/constantInstancer/prototype");
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    scene->AddPrims({ { outer, HdPrimTypeTokens->instancer, withPrimvars(false, true, HdPrimvarSchemaTokens->instance) },
                      { instancer, HdPrimTypeTokens->instancer, instancedPrim(outer, withPrimvars(true, false, HdPrimvarSchemaTokens->instance)) },
                      { prototype, HdPrimTypeTokens->mesh, instancedPrim(instancer) },
                      { boundPrototype, HdPrimTypeTokens->mesh, instancedPrim(instancer, boundTo(kLook, HdMaterialBindingsSchemaTokens->allPurpose)) },
                      { constantInstancer, HdPrimTypeTokens->instancer, withPrimvars(true, true) },
                      { constantPrototype, HdPrimTypeTokens->mesh, instancedPrim(constantInstancer) } });

    const HdSceneIndexBaseRefPtr storm = NoMaterialFallback::New(scene, true);
    const HdSceneIndexBaseRefPtr cycles = NoMaterialFallback::New(scene, false);
    ASSERT_TRUE(storm != nullptr);
    ASSERT_TRUE(cycles != nullptr);

    // Colour from the instancer, opacity from the one instancing it.
    EXPECT_EQ(boundMaterial(storm, prototype), NoMaterialFallback::getColorOpacityMaterialPath());
    EXPECT_EQ(boundMaterial(cycles, prototype), NoMaterialFallback::getMaterialPath());
    EXPECT_EQ(boundMaterial(storm, boundPrototype), kLook);
    // Storm does not read an instancer's constant primvars per instance either.
    EXPECT_EQ(boundMaterial(storm, constantPrototype), NoMaterialFallback::getMaterialPath());

    Recorder recorder;
    storm->AddObserver(HdSceneIndexObserverPtr(&recorder));
    scene->DirtyPrims({ { outer, HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayOpacity) } });
    EXPECT_EQ(recorder.rebound.count(prototype), 1u);
    EXPECT_EQ(recorder.rebound.count(boundPrototype), 0u);

    recorder.rebound.clear();
    scene->DirtyPrims({ { instancer, HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->points) } });
    EXPECT_TRUE(recorder.rebound.empty());

    recorder.rebound.clear();
    scene->RemovePrims({ outer });
    scene->DirtyPrims({ { outer, HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->displayOpacity) } });
    EXPECT_TRUE(recorder.rebound.empty());
}
