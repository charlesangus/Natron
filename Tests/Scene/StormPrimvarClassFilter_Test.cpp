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

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/dataSourceLocator.h>
#include <pxr/imaging/hd/legacyDisplayStyleSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/tokens.h>

#include "Engine/Nodes/Scene/StormPrimvarClassFilter.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const SdfPath kMesh("/World/Mesh");

// A prim whose data can change in place, as a dirty without an add says it has.
class SwappablePrim
    : public HdContainerDataSource {
public:
    HD_DECLARE_DATASOURCE(SwappablePrim);

    void set(const HdContainerDataSourceHandle& inner)
    {
        _inner = inner;
    }

    TfTokenVector GetNames() override
    {
        return _inner ? _inner->GetNames() : TfTokenVector();
    }

    HdDataSourceBaseHandle Get(const TfToken& name) override
    {
        return _inner ? _inner->Get(name) : HdDataSourceBaseHandle();
    }

private:
    HdContainerDataSourceHandle _inner;
};

// Prim data with primvar name at interpolation, or without it for an empty interpolation; value
// tells apart data of one interpolation.
HdContainerDataSourceHandle
withPrimvar(const TfToken& name,
            const TfToken& interpolation,
            float value = 0.f)
{
    if (interpolation.IsEmpty()) {
        return HdRetainedContainerDataSource::New(HdPrimvarsSchema::GetSchemaToken(), HdRetainedContainerDataSource::New());
    }
    const HdContainerDataSourceHandle primvar = HdPrimvarSchema::Builder()
                                                    .SetPrimvarValue(HdRetainedTypedSampledDataSource<float>::New(value))
                                                    .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(interpolation))
                                                    .Build();

    return HdRetainedContainerDataSource::New(HdPrimvarsSchema::GetSchemaToken(), HdRetainedContainerDataSource::New(name, primvar));
}

// What the filter sends for each dirty: "all <path>" when it dirties every primvar, else
// "<primvar> <path>" for each of normals and widths it dirties.
class DirtyRecorder
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& /*entries*/) override
    {
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& /*entries*/) override
    {
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            lastLocators = entry.dirtyLocators;
            if (entry.dirtyLocators.Contains(HdPrimvarsSchema::GetDefaultLocator())) {
                notices.push_back("all " + entry.primPath.GetString());
                continue;
            }
            for (const TfToken& name : { HdTokens->normals, HdTokens->widths }) {
                if (entry.dirtyLocators.Intersects(HdPrimvarsSchema::GetDefaultLocator().Append(name))) {
                    notices.push_back(name.GetString() + " " + entry.primPath.GetString());
                }
            }
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    // The notices since the last take().
    std::vector<std::string> take()
    {
        std::vector<std::string> taken;
        taken.swap(notices);

        return taken;
    }

    std::vector<std::string> notices;
    // Every locator of the last entry dirtied, which take() leaves.
    HdDataSourceLocatorSet lastLocators;
};

// kMesh with name at interpolation behind the filter, which recorder observes.
struct Scene {
    explicit Scene(const TfToken& name,
                   const TfToken& interpolation,
                   const TfToken& primType = HdPrimTypeTokens->mesh)
        : primvar(name)
        , data(SwappablePrim::New())
        , retained(HdRetainedSceneIndex::New())
    {
        data->set(withPrimvar(name, interpolation));
        retained->AddPrims({ { kMesh, primType, data } });
        filter = StormPrimvarClassFilter::New(retained);
        filter->AddObserver(HdSceneIndexObserverPtr(&recorder));
    }

    ~Scene()
    {
        filter->RemoveObserver(HdSceneIndexObserverPtr(&recorder));
    }

    // Sets the primvar to interpolation, then dirties it alone; what the filter sent for it.
    std::vector<std::string> dirtyAt(const TfToken& interpolation,
                                     float value = 0.f)
    {
        data->set(withPrimvar(primvar, interpolation, value));
        (void)recorder.take();
        retained->DirtyPrims({ { kMesh, HdPrimvarsSchema::GetDefaultLocator().Append(primvar) } });

        return recorder.take();
    }

    std::vector<std::string> wide() const
    {
        return { "all " + kMesh.GetString() };
    }

    std::vector<std::string> narrow() const
    {
        return { primvar.GetString() + " " + kMesh.GetString() };
    }

    TfToken primvar;
    SwappablePrim::Handle data;
    HdRetainedSceneIndexRefPtr retained;
    HdSceneIndexBaseRefPtr filter;
    DirtyRecorder recorder;
};

void
expectEachClassChangeDirtiesEveryPrimvar(const TfToken& name)
{
    Scene scene(name, HdPrimvarSchemaTokens->faceVarying);

    EXPECT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->faceVarying), scene.wide()) << "nothing was seen yet";
    for (const TfToken& next : { HdPrimvarSchemaTokens->vertex, HdPrimvarSchemaTokens->uniform, TfToken(), HdPrimvarSchemaTokens->faceVarying }) {
        const std::string what = next.IsEmpty() ? std::string("absent") : next.GetString();
        EXPECT_EQ(scene.dirtyAt(next), scene.wide()) << name << " to " << what;
        EXPECT_EQ(scene.dirtyAt(next, 1.f), scene.narrow()) << name << " values alone at " << what;
    }
}

void
expectValuesAloneSendTheNarrowDirtyFromTheSecondTimeOn(const TfToken& name)
{
    Scene scene(name, HdPrimvarSchemaTokens->vertex);

    EXPECT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->vertex, 1.f), scene.wide());
    EXPECT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->vertex, 2.f), scene.narrow());
    EXPECT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->vertex, 3.f), scene.narrow());
}

void
expectRemovingOrAddingAgainForgetsThePrim(const TfToken& name)
{
    Scene scene(name, HdPrimvarSchemaTokens->vertex);
    (void)scene.dirtyAt(HdPrimvarSchemaTokens->vertex);
    ASSERT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->vertex), scene.narrow());

    scene.retained->RemovePrims({ { kMesh } });
    scene.retained->AddPrims({ { kMesh, HdPrimTypeTokens->mesh, scene.data } });
    EXPECT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->vertex), scene.wide()) << "removed and added again";
    ASSERT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->vertex), scene.narrow());

    scene.retained->AddPrims({ { kMesh, HdPrimTypeTokens->mesh, scene.data } });
    EXPECT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->vertex), scene.wide()) << "added again";
}

// Each widened dirty of a prim of primType also dirties shader, which picks Storm's geometric
// shader again; a dirty of values alone does not.
void
expectWidenedDirtiesPickTheShaderAgain(const TfToken& name,
                                       const TfToken& primType,
                                       const HdDataSourceLocator& shader)
{
    Scene scene(name, HdPrimvarSchemaTokens->faceVarying, primType);

    for (const TfToken& next : { HdPrimvarSchemaTokens->faceVarying, HdPrimvarSchemaTokens->vertex, TfToken(), HdPrimvarSchemaTokens->uniform }) {
        const std::string what = next.IsEmpty() ? std::string("absent") : next.GetString();
        ASSERT_EQ(scene.dirtyAt(next), scene.wide()) << name << " to " << what;
        EXPECT_TRUE(scene.recorder.lastLocators.Intersects(shader)) << name << " to " << what;
        ASSERT_EQ(scene.dirtyAt(next, 1.f), scene.narrow()) << name << " values alone at " << what;
        EXPECT_FALSE(scene.recorder.lastLocators.Intersects(shader)) << name << " values alone at " << what;
    }
}

} // anonymous namespace

// HdStMesh keeps the shader that reads scene normals until a dirty such as doubleSided picks
// it again, so a mesh whose normals go away would draw black with every primvar rebuilt.
TEST(StormPrimvarClassFilter, MeshNormalsChangingInterpolationPickTheShaderAgain)
{
    expectWidenedDirtiesPickTheShaderAgain(HdTokens->normals, HdPrimTypeTokens->mesh, HdMeshSchema::GetDoubleSidedLocator());
}

TEST(StormPrimvarClassFilter, CurveWidthsChangingInterpolationPickTheShaderAgain)
{
    expectWidenedDirtiesPickTheShaderAgain(HdTokens->widths, HdPrimTypeTokens->basisCurves, HdLegacyDisplayStyleSchema::GetRefineLevelLocator());
}

TEST(StormPrimvarClassFilter, NormalsChangingInterpolationDirtyEveryPrimvar)
{
    expectEachClassChangeDirtiesEveryPrimvar(HdTokens->normals);
}

TEST(StormPrimvarClassFilter, WidthsChangingInterpolationDirtyEveryPrimvar)
{
    expectEachClassChangeDirtiesEveryPrimvar(HdTokens->widths);
}

TEST(StormPrimvarClassFilter, NormalValuesAloneSendTheNarrowDirtyFromTheSecondTimeOn)
{
    expectValuesAloneSendTheNarrowDirtyFromTheSecondTimeOn(HdTokens->normals);
}

TEST(StormPrimvarClassFilter, WidthValuesAloneSendTheNarrowDirtyFromTheSecondTimeOn)
{
    expectValuesAloneSendTheNarrowDirtyFromTheSecondTimeOn(HdTokens->widths);
}

TEST(StormPrimvarClassFilter, RemovingOrAddingAgainForgetsNormals)
{
    expectRemovingOrAddingAgainForgetsThePrim(HdTokens->normals);
}

TEST(StormPrimvarClassFilter, RemovingOrAddingAgainForgetsWidths)
{
    expectRemovingOrAddingAgainForgetsThePrim(HdTokens->widths);
}

// A dirty of every primvar already rebuilds them all: it passes as it is, and what was seen goes,
// as Storm then holds whatever interpolation the prim has.
TEST(StormPrimvarClassFilter, ADirtyOfEveryPrimvarPassesAndForgetsThePrim)
{
    Scene scene(HdTokens->normals, HdPrimvarSchemaTokens->vertex);
    (void)scene.dirtyAt(HdPrimvarSchemaTokens->vertex);
    ASSERT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->vertex), scene.narrow());

    scene.data->set(withPrimvar(HdTokens->normals, HdPrimvarSchemaTokens->faceVarying));
    scene.retained->DirtyPrims({ { kMesh, HdPrimvarsSchema::GetDefaultLocator() } });
    EXPECT_EQ(scene.recorder.take(), scene.wide());
    EXPECT_EQ(scene.dirtyAt(HdPrimvarSchemaTokens->faceVarying), scene.wide());

    const HdDataSourceLocator points = HdPrimvarsSchema::GetDefaultLocator().Append(HdTokens->points);
    scene.retained->DirtyPrims({ { kMesh, points } });
    EXPECT_EQ(scene.recorder.take(), std::vector<std::string>()) << "a dirty of neither primvar was widened";
}
