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
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>

#include "Engine/Nodes/Scene/StormVolumeMaterialFilter.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const SdfPath kMaterial("/Looks/smoke");
const SdfPath kShader("/Looks/smoke/shader");
const SdfPath kVolume("/World/Smoke");
const SdfPath kOtherMaterial("/Looks/other");
const SdfPath kMesh("/World/Ground");
const SdfPath kCurves("/World/Hair");

HdContainerDataSourceHandle
boundTo(const SdfPath& material)
{
    const TfToken purpose = HdMaterialBindingsSchemaTokens->allPurpose;
    const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder()
                                               .SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(material))
                                               .Build();

    return HdRetainedContainerDataSource::New(HdMaterialBindingsSchema::GetSchemaToken(), HdMaterialBindingsSchema::BuildRetained(1, &purpose, &binding));
}

// What the filter sends, in order: "removed <path>", "added <path>", and "rebound <path>" for a
// dirty of a prim's material bindings.
class NoticeRecorder
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            notices.push_back("added " + entry.primPath.GetString());
        }
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& entries) override
    {
        for (const RemovedPrimEntry& entry : entries) {
            notices.push_back("removed " + entry.primPath.GetString());
        }
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            if (entry.dirtyLocators.Intersects(HdMaterialBindingsSchema::GetDefaultLocator())) {
                notices.push_back("rebound " + entry.primPath.GetString());
            }
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    std::string joined() const
    {
        std::string result;
        for (const std::string& notice : notices) {
            result += (result.empty() ? "" : ", ") + notice;
        }

        return result;
    }

    // Whether notice comes after the first occurrence of earlier.
    bool sentAfter(const std::string& earlier,
                   const std::string& notice) const
    {
        const std::vector<std::string>::const_iterator first = std::find(notices.begin(), notices.end(), earlier);

        return (first != notices.end()) && (std::find(first + 1, notices.end(), notice) != notices.end());
    }

    std::vector<std::string> notices;
};

// A volume bound to kMaterial, which has a shader child, and an unbound kOtherMaterial; the
// filter has read the volume, as Storm does when it syncs it.
HdRetainedSceneIndexRefPtr
sceneWithABoundVolume(HdSceneIndexBaseRefPtr* filter)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    scene->AddPrims({ { kMaterial, HdPrimTypeTokens->material, HdRetainedContainerDataSource::New() },
                      { kShader, TfToken(), HdRetainedContainerDataSource::New() },
                      { kOtherMaterial, HdPrimTypeTokens->material, HdRetainedContainerDataSource::New() },
                      { kVolume, HdPrimTypeTokens->volume, boundTo(kMaterial) } });
    *filter = StormVolumeMaterialFilter::New(scene);
    (void)(*filter)->GetPrim(kVolume);

    return scene;
}

} // anonymous namespace

// A knob edit swaps the material node's layer, which USD reports as a resync of the material:
// an add of a prim Storm already has, which Storm only marks dirty and whose volume parameters
// it would keep. The filter must make it anew before rebinding the volume.
TEST(StormVolumeMaterialFilter, AMaterialAddedAgainIsMadeAnewBeforeItsVolumeIsRebound)
{
    HdSceneIndexBaseRefPtr filter;
    HdRetainedSceneIndexRefPtr scene = sceneWithABoundVolume(&filter);
    NoticeRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    scene->AddPrims({ { kMaterial, HdPrimTypeTokens->material, HdRetainedContainerDataSource::New() } });

    const std::vector<std::string> expected { "removed /Looks/smoke", "added /Looks/smoke", "added /Looks/smoke/shader", "rebound /World/Smoke" };
    EXPECT_EQ(recorder.notices, expected) << "sent: " << recorder.joined();
}

TEST(StormVolumeMaterialFilter, AMaterialDirtiedIsMadeAnewBeforeItsVolumeIsRebound)
{
    HdSceneIndexBaseRefPtr filter;
    HdRetainedSceneIndexRefPtr scene = sceneWithABoundVolume(&filter);
    NoticeRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    scene->DirtyPrims({ { kMaterial, HdMaterialSchema::GetDefaultLocator() } });

    const std::vector<std::string> expected { "removed /Looks/smoke", "added /Looks/smoke", "added /Looks/smoke/shader", "rebound /World/Smoke" };
    EXPECT_EQ(recorder.notices, expected) << "sent: " << recorder.joined();
}

TEST(StormVolumeMaterialFilter, AMaterialNoVolumeBindsPassesThrough)
{
    HdSceneIndexBaseRefPtr filter;
    HdRetainedSceneIndexRefPtr scene = sceneWithABoundVolume(&filter);
    NoticeRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    scene->AddPrims({ { kOtherMaterial, HdPrimTypeTokens->material, HdRetainedContainerDataSource::New() } });
    scene->DirtyPrims({ { kOtherMaterial, HdMaterialSchema::GetDefaultLocator() } });

    const std::vector<std::string> expected { "added /Looks/other" };
    EXPECT_EQ(recorder.notices, expected) << "sent: " << recorder.joined();
}

TEST(StormVolumeMaterialFilter, ARemovedMaterialRebindsItsVolumeWithoutComingBack)
{
    HdSceneIndexBaseRefPtr filter;
    HdRetainedSceneIndexRefPtr scene = sceneWithABoundVolume(&filter);
    NoticeRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    scene->RemovePrims({ { kMaterial } });

    const std::vector<std::string> expected { "removed /Looks/smoke", "rebound /World/Smoke" };
    EXPECT_EQ(recorder.notices, expected) << "sent: " << recorder.joined();
}

TEST(StormVolumeMaterialFilter, CurvesSharingAVolumesMaterialAreReboundWithTheVolume)
{
    HdSceneIndexBaseRefPtr filter;
    HdRetainedSceneIndexRefPtr scene = sceneWithABoundVolume(&filter);
    scene->AddPrims({ { kCurves, HdPrimTypeTokens->basisCurves, boundTo(kMaterial) } });
    (void)filter->GetPrim(kCurves);
    NoticeRecorder recorder;
    filter->AddObserver(HdSceneIndexObserverPtr(&recorder));

    scene->DirtyPrims({ { kMaterial, HdMaterialSchema::GetDefaultLocator() } });

    const std::vector<std::string> expected { "removed /Looks/smoke", "added /Looks/smoke", "added /Looks/smoke/shader", "rebound /World/Smoke", "rebound /World/Hair" };
    EXPECT_EQ(recorder.notices, expected) << "sent: " << recorder.joined();
}

// The filter leaves meshes to Storm's own dependency scene indices, which sit below it in every
// Storm chain: a mesh sharing the volume's material must still be rebound once the renewed
// material is back, or Storm would keep drawing it with the removed one.
TEST(StormVolumeMaterialFilter, StormRebindsAMeshSharingTheMaterialAfterItIsMadeAnew)
{
    HdSceneIndexBaseRefPtr filter;
    HdRetainedSceneIndexRefPtr scene = sceneWithABoundVolume(&filter);
    scene->AddPrims({ { kMesh, HdPrimTypeTokens->mesh, boundTo(kMaterial) } });
    HdSceneIndexPluginRegistry& registry = HdSceneIndexPluginRegistry::GetInstance();
    const HdSceneIndexBaseRefPtr dependencies = registry.AppendSceneIndex(TfToken("HdSt_DependencySceneIndexPlugin"), filter, HdContainerDataSourceHandle());
    const HdSceneIndexBaseRefPtr storm = registry.AppendSceneIndex(TfToken("HdSt_DependencyForwardingSceneIndexPlugin"), dependencies, HdContainerDataSourceHandle());
    ASSERT_TRUE(get_pointer(dependencies) != get_pointer(filter)) << "Storm's dependency scene index plugin did not load";
    ASSERT_TRUE(get_pointer(storm) != get_pointer(dependencies)) << "Storm's dependency forwarding scene index plugin did not load";
    (void)storm->GetPrim(kVolume);
    (void)storm->GetPrim(kMesh);
    NoticeRecorder recorder;
    storm->AddObserver(HdSceneIndexObserverPtr(&recorder));

    scene->DirtyPrims({ { kMaterial, HdMaterialSchema::GetDefaultLocator() } });

    EXPECT_TRUE(recorder.sentAfter("added /Looks/smoke", "rebound /World/Ground")) << "sent: " << recorder.joined();
    EXPECT_TRUE(recorder.sentAfter("added /Looks/smoke", "rebound /World/Smoke")) << "sent: " << recorder.joined();
}
