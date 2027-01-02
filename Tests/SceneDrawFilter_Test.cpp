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

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <latch>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/StormAddedPrimDedupe.h"

#ifdef emit
#define NATRON_SCENEDRAWFILTER_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/errorMark.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/filteringSceneIndex.h>
#include <pxr/imaging/hd/geomSubsetSchema.h>
#include <pxr/imaging/hd/instancedBySchema.h>
#include <pxr/imaging/hd/instancerTopologySchema.h>
#include <pxr/imaging/hd/materialBindingSchema.h>
#include <pxr/imaging/hd/materialBindingsSchema.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/overlayContainerDataSource.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/rprim.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/sprim.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/unitTestNullRenderDelegate.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/imaging/hdsi/unboundMaterialPruningSceneIndex.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#ifdef NATRON_SCENEDRAWFILTER_TEST_RESTORE_EMIT
#undef NATRON_SCENEDRAWFILTER_TEST_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {
using PathSet = std::set<std::string>;

bool
visible(const HdSceneIndexPrim& prim)
{
    const HdBoolDataSourceHandle visibility = HdVisibilitySchema::GetFromParent(prim.dataSource).GetVisibility();

    return !visibility || visibility->GetTypedValue(0.f);
}

// hides and shows hold every prim that stopped or started being drawn; leftHydra and invisible say
// which of the hides took the prim out of Hydra and which kept it there, invisible. enteredInvisible
// holds the prims that came into Hydra without being drawn, as a reveal brings them in.
class Recorder
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& sender,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            if (entry.primType.IsEmpty()) {
                hides.insert(entry.primPath.GetString());
                leftHydra.insert(entry.primPath.GetString());
            } else if (visible(sender.GetPrim(entry.primPath))) {
                shows.insert(entry.primPath.GetString());
            } else {
                enteredInvisible.insert(entry.primPath.GetString());
            }
            ++addedEntries;
        }
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& entries) override
    {
        for (const RemovedPrimEntry& entry : entries) {
            removed.insert(entry.primPath.GetString());
        }
    }

    void PrimsDirtied(const HdSceneIndexBase& sender,
                      const DirtiedPrimEntries& entries) override
    {
        static const HdDataSourceLocatorSet visibilityOnly { HdVisibilitySchema::GetDefaultLocator() };
        for (const DirtiedPrimEntry& entry : entries) {
            if (entry.dirtyLocators != visibilityOnly) {
                dirtied.insert(entry.primPath.GetString());
            } else if (visible(sender.GetPrim(entry.primPath))) {
                shows.insert(entry.primPath.GetString());
            } else {
                hides.insert(entry.primPath.GetString());
                invisible.insert(entry.primPath.GetString());
            }
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    void reset()
    {
        hides.clear();
        shows.clear();
        leftHydra.clear();
        invisible.clear();
        enteredInvisible.clear();
        removed.clear();
        dirtied.clear();
        addedEntries = 0;
    }

    bool empty() const
    {
        return hides.empty() && shows.empty() && enteredInvisible.empty() && removed.empty() && dirtied.empty();
    }

    PathSet hides;
    PathSet shows;
    PathSet leftHydra;
    PathSet invisible;
    PathSet enteredInvisible;
    PathSet removed;
    PathSet dirtied;
    std::size_t addedEntries = 0;
};

HdContainerDataSourceHandle
someData()
{
    return HdRetainedContainerDataSource::New(TfToken("marker"), HdRetainedTypedSampledDataSource<int>::New(1));
}

// /World
//   Looks (scope), Looks/mat (material)
//   cam (camera)
//   a (xform), a/m1 (mesh), a/Looks/mat (material), a/deep (xform), a/deep/m2 (mesh)
//   b (xform), b/m3 (mesh), b/ball (sphere)
//   inst (instancer)
//   c (mesh)
HdRetainedSceneIndexRefPtr
makeScene()
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const TfToken xform("xform");
    const auto add = [&scene](const char* path, const TfToken& type) {
        scene->AddPrims({ { SdfPath(path), type, someData() } });
    };
    add("/World", xform);
    add("/World/Looks", TfToken("scope"));
    add("/World/Looks/mat", HdPrimTypeTokens->material);
    add("/World/cam", HdPrimTypeTokens->camera);
    add("/World/a", xform);
    add("/World/a/m1", HdPrimTypeTokens->mesh);
    add("/World/a/Looks", TfToken("scope"));
    add("/World/a/Looks/mat", HdPrimTypeTokens->material);
    add("/World/a/deep", xform);
    add("/World/a/deep/m2", HdPrimTypeTokens->mesh);
    add("/World/b", xform);
    add("/World/b/m3", HdPrimTypeTokens->mesh);
    add("/World/b/ball", HdPrimTypeTokens->sphere);
    add("/World/inst", HdPrimTypeTokens->instancer);
    add("/World/c", HdPrimTypeTokens->mesh);

    return scene;
}

const PathSet kAllGeometry = { "/World/a/m1", "/World/a/deep/m2", "/World/b/m3", "/World/b/ball", "/World/inst", "/World/c" };

// /World/rig (xform), rig/key (a light row), rig/key/fill (light below a light), rig/dome (domeLight),
// rig/subrig/spot (sphereLight), rig/mesh (mesh)
void
addLights(const HdRetainedSceneIndexRefPtr& scene)
{
    const auto add = [&scene](const char* path, const TfToken& type) {
        scene->AddPrims({ { SdfPath(path), type, someData() } });
    };
    add("/World/rig", TfToken("xform"));
    add("/World/rig/key", HdPrimTypeTokens->rectLight);
    add("/World/rig/key/fill", HdPrimTypeTokens->distantLight);
    add("/World/rig/dome", HdPrimTypeTokens->domeLight);
    add("/World/rig/subrig", TfToken("xform"));
    add("/World/rig/subrig/spot", HdPrimTypeTokens->sphereLight);
    add("/World/rig/mesh", HdPrimTypeTokens->mesh);
}

// A native instancer as usdImaging propagates it, away from the instances it names.
HdContainerDataSourceHandle
instancerData(const std::vector<std::string>& locations,
              const std::vector<bool>& mask = std::vector<bool>())
{
    VtArray<SdfPath> paths;
    for (const std::string& location : locations) {
        paths.push_back(SdfPath(location));
    }
    HdInstancerTopologySchema::Builder builder;
    builder.SetInstanceLocations(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(paths));
    if (!mask.empty()) {
        builder.SetMask(HdRetainedTypedSampledDataSource<VtArray<bool>>::New(VtArray<bool>(mask.begin(), mask.end())));
    }

    return HdRetainedContainerDataSource::New(HdInstancerTopologySchema::GetSchemaToken(), builder.Build());
}

const char* const kNativeInstancer = "/UsdNiPropagatedPrototypes/Bindings/__Prototype_1/UsdNiInstancer";

// /World/a/i1, /World/a/i2 and /World/b/i3, drawn by kNativeInstancer.
void
addInstances(const HdRetainedSceneIndexRefPtr& scene,
             const std::vector<bool>& mask = std::vector<bool>())
{
    const auto add = [&scene](const char* path, const TfToken& type, const HdContainerDataSourceHandle& data) {
        scene->AddPrims({ { SdfPath(path), type, data } });
    };
    add("/World/a/i1", TfToken(), someData());
    add("/World/a/i2", TfToken(), someData());
    add("/World/b/i3", TfToken(), someData());
    add("/UsdNiPropagatedPrototypes", TfToken(), someData());
    add("/UsdNiPropagatedPrototypes/Bindings", TfToken(), someData());
    add("/UsdNiPropagatedPrototypes/Bindings/__Prototype_1", TfToken(), someData());
    add(kNativeInstancer, HdPrimTypeTokens->instancer, instancerData({ "/World/a/i1", "/World/a/i2", "/World/b/i3" }, mask));
    add("/UsdNiPropagatedPrototypes/Bindings/__Prototype_1/UsdNiInstancer/UsdNiPrototype", TfToken("xform"), someData());
    add("/UsdNiPropagatedPrototypes/Bindings/__Prototype_1/UsdNiInstancer/UsdNiPrototype/m", HdPrimTypeTokens->mesh, someData());
}

// Empty when the instancer draws every instance.
std::vector<bool>
maskOf(const HdSceneIndexBase& index,
       const char* path)
{
    const HdSceneIndexPrim prim = index.GetPrim(SdfPath(path));
    const HdBoolArrayDataSourceHandle mask = HdInstancerTopologySchema::GetFromParent(prim.dataSource).GetMask();
    if (!mask) {
        return std::vector<bool>();
    }
    const VtArray<bool> values = mask->GetTypedValue(0.f);
    std::vector<bool> result(values.cbegin(), values.cend());
    if (std::find(result.begin(), result.end(), false) == result.end()) {
        result.clear();
    }

    return result;
}

class NullLight
    : public HdSprim {
public:
    explicit NullLight(const SdfPath& id)
        : HdSprim(id)
    {
    }

    void Sync(HdSceneDelegate* /*sceneDelegate*/,
              HdRenderParam* /*renderParam*/,
              HdDirtyBits* dirtyBits) override
    {
        *dirtyBits = HdChangeTracker::Clean;
    }

    HdDirtyBits GetInitialDirtyBitsMask() const override
    {
        return HdChangeTracker::AllDirty;
    }
};

// Hd_UnitTestNullRenderDelegate is final and makes no lights, so this forwards to one and adds them.
class CountingRenderDelegate
    : public HdRenderDelegate {
public:
    const TfTokenVector& GetSupportedRprimTypes() const override { return _null.GetSupportedRprimTypes(); }
    const TfTokenVector& GetSupportedBprimTypes() const override { return _null.GetSupportedBprimTypes(); }
    HdResourceRegistrySharedPtr GetResourceRegistry() const override { return _null.GetResourceRegistry(); }

    const TfTokenVector& GetSupportedSprimTypes() const override
    {
        static const TfTokenVector types = [this]() {
            TfTokenVector all = _null.GetSupportedSprimTypes();
            all.push_back(HdPrimTypeTokens->rectLight);
            all.push_back(HdPrimTypeTokens->domeLight);

            return all;
        }();

        return types;
    }

    HdRenderPassSharedPtr CreateRenderPass(HdRenderIndex* index,
                                           const HdRprimCollection& collection) override
    {
        return _null.CreateRenderPass(index, collection);
    }

    HdInstancer* CreateInstancer(HdSceneDelegate* delegate,
                                 const SdfPath& id) override
    {
        return _null.CreateInstancer(delegate, id);
    }

    void DestroyInstancer(HdInstancer* instancer) override { _null.DestroyInstancer(instancer); }

    HdRprim* CreateRprim(const TfToken& typeId,
                         const SdfPath& id) override
    {
        return _null.CreateRprim(typeId, id);
    }

    void DestroyRprim(HdRprim* rprim) override
    {
        ++rprimsDestroyed;
        _null.DestroyRprim(rprim);
    }

    HdSprim* CreateSprim(const TfToken& typeId,
                         const SdfPath& id) override
    {
        return HdPrimTypeIsLight(typeId) ? new NullLight(id) : _null.CreateSprim(typeId, id);
    }

    HdSprim* CreateFallbackSprim(const TfToken& typeId) override
    {
        return HdPrimTypeIsLight(typeId) ? new NullLight(SdfPath::EmptyPath()) : _null.CreateFallbackSprim(typeId);
    }

    void DestroySprim(HdSprim* sprim) override
    {
        if (dynamic_cast<NullLight*>(sprim)) {
            delete sprim;
        } else {
            _null.DestroySprim(sprim);
        }
    }

    HdBprim* CreateBprim(const TfToken& typeId,
                         const SdfPath& id) override
    {
        return _null.CreateBprim(typeId, id);
    }

    HdBprim* CreateFallbackBprim(const TfToken& typeId) override { return _null.CreateFallbackBprim(typeId); }
    void DestroyBprim(HdBprim* bprim) override { _null.DestroyBprim(bprim); }
    void CommitResources(HdChangeTracker* tracker) override { _null.CommitResources(tracker); }

    int rprimsDestroyed = 0;

private:
    Hd_UnitTestNullRenderDelegate _null;
};

class SceneDrawFilterTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        scene = makeScene();
        filter = SceneDrawFilter::New(scene);
        filter->AddObserver(HdSceneIndexObserverPtr(&recorder));
    }

    bool drawn(const char* path) const
    {
        const HdSceneIndexPrim prim = filter->GetPrim(SdfPath(path));

        return !prim.primType.IsEmpty() && visible(prim);
    }

    PathSet drawnGeometry() const
    {
        PathSet result;
        for (const std::string& path : kAllGeometry) {
            if (drawn(path.c_str())) {
                result.insert(path);
            }
        }

        return result;
    }

    HdRetainedSceneIndexRefPtr scene;
    TfRefPtr<SceneDrawFilter> filter;
    Recorder recorder;
    SceneDrawStates states;
};
} // anon namespace

TEST_F(SceneDrawFilterTest, NoRulesPassEverythingThrough)
{
    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_TRUE(recorder.hides.empty());
    EXPECT_EQ(HdPrimTypeTokens->mesh, filter->GetPrim(SdfPath("/World/c")).primType);
    EXPECT_TRUE(filter->GetPrim(SdfPath("/World/c")).dataSource != nullptr);
}

TEST_F(SceneDrawFilterTest, PruneHidesOnlyRprimsAndInstancersBelow)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));

    EXPECT_EQ(kAllGeometry, recorder.hides);
    EXPECT_TRUE(recorder.removed.empty());
    EXPECT_TRUE(drawnGeometry().empty());
    EXPECT_EQ(HdPrimTypeTokens->material, filter->GetPrim(SdfPath("/World/Looks/mat")).primType);
    EXPECT_EQ(HdPrimTypeTokens->material, filter->GetPrim(SdfPath("/World/a/Looks/mat")).primType);
    EXPECT_EQ(HdPrimTypeTokens->camera, filter->GetPrim(SdfPath("/World/cam")).primType);
    EXPECT_TRUE(visible(filter->GetPrim(SdfPath("/World/cam"))));
}

TEST_F(SceneDrawFilterTest, BoxingKeepsPrimsInHydraInvisibleWithTheirData)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), recorder.invisible);
    EXPECT_TRUE(recorder.leftHydra.empty());
    const HdSceneIndexPrim boxed = filter->GetPrim(SdfPath("/World/a/m1"));
    EXPECT_EQ(HdPrimTypeTokens->mesh, boxed.primType);
    EXPECT_FALSE(visible(boxed));
    ASSERT_TRUE(boxed.dataSource != nullptr);
    EXPECT_TRUE(boxed.dataSource->Get(TfToken("marker")) != nullptr);
    EXPECT_EQ(2u, filter->getHeldInvisibleCount());
}

TEST_F(SceneDrawFilterTest, PruneKeepsTheHierarchy)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));

    EXPECT_EQ(scene->GetChildPrimPaths(SdfPath("/World")), filter->GetChildPrimPaths(SdfPath("/World")));
    EXPECT_EQ(scene->GetChildPrimPaths(SdfPath("/World/a")), filter->GetChildPrimPaths(SdfPath("/World/a")));
}

TEST_F(SceneDrawFilterTest, HiddenTakesPrimsOutOfHydraWhereBBoxKeepsThem)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateHidden));

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), recorder.leftHydra);
    EXPECT_TRUE(recorder.invisible.empty());
    const HdSceneIndexPrim hidden = filter->GetPrim(SdfPath("/World/a/m1"));
    EXPECT_TRUE(hidden.primType.IsEmpty());
    EXPECT_TRUE(hidden.dataSource == nullptr);
    EXPECT_EQ(0u, filter->getHeldInvisibleCount());
}

TEST_F(SceneDrawFilterTest, HidingABoxedRowTakesItsPrimsOutAndBoxingItAgainLeavesThemOut)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    recorder.reset();

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateHidden));

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), recorder.leftHydra);
    EXPECT_TRUE(recorder.shows.empty());
    EXPECT_EQ(0u, filter->getHeldInvisibleCount());
    recorder.reset();

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));

    EXPECT_TRUE(recorder.empty());
    EXPECT_TRUE(filter->GetPrim(SdfPath("/World/a/m1")).primType.IsEmpty());

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull));

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), recorder.shows);
    EXPECT_EQ(kAllGeometry, drawnGeometry());
}

TEST_F(SceneDrawFilterTest, ChangesAppliedTogetherThatCancelOutSendNothing)
{
    const SceneDrawDelta boxed = states.setState("/World/a", eSceneDrawStateBBox);
    const SceneDrawDelta full = states.setState("/World/a", eSceneDrawStateFull);
    const unsigned long long sentBefore = filter->getHiddenSentCount() + filter->getShownSentCount();

    filter->applyDeltas({ &boxed, &full });

    EXPECT_TRUE(recorder.empty());
    EXPECT_EQ(sentBefore, filter->getHiddenSentCount() + filter->getShownSentCount());
    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_TRUE(filter->getRules().empty());
}

TEST_F(SceneDrawFilterTest, ChangesAppliedTogetherAnnounceEachPrimOnce)
{
    const SceneDrawDelta boxed = states.setState("/World/a", eSceneDrawStateBBox);
    const SceneDrawDelta full = states.setState("/World/a", eSceneDrawStateFull);
    const SceneDrawDelta deepHidden = states.setState("/World/a/deep", eSceneDrawStateHidden);

    filter->applyDeltas({ &boxed, &full, &deepHidden });

    EXPECT_EQ((PathSet { "/World/a/deep/m2" }), recorder.leftHydra);
    EXPECT_TRUE(recorder.invisible.empty());
    EXPECT_TRUE(recorder.shows.empty());
    EXPECT_EQ(1u, filter->getHiddenSentCount());
    EXPECT_EQ(0u, filter->getShownSentCount());
    EXPECT_TRUE(drawn("/World/a/m1"));
}

TEST_F(SceneDrawFilterTest, RestoreAnnouncesWhatWasHiddenWithItsType)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    recorder.reset();

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull));

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), recorder.shows);
    EXPECT_TRUE(recorder.hides.empty());
    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_FALSE(filter->isRevealing());
    EXPECT_TRUE(filter->getRules().empty());
}

TEST_F(SceneDrawFilterTest, SiblingsDoNotHearAboutEachOther)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    recorder.reset();

    filter->applyDelta(states.setState("/World/b", eSceneDrawStateBBox));

    EXPECT_EQ((PathSet { "/World/b/m3", "/World/b/ball" }), recorder.hides);
    EXPECT_TRUE(recorder.shows.empty());
}

TEST_F(SceneDrawFilterTest, PassThroughRowKeepsItsOwnPrimAndHidesTheRest)
{
    filter->applyDelta(states.setState("/World/inst", eSceneDrawStatePassThrough));

    EXPECT_TRUE(recorder.hides.empty());
    EXPECT_TRUE(drawn("/World/inst"));

    filter->applyDelta(states.setState("/World", eSceneDrawStatePassThrough));

    EXPECT_EQ((PathSet { "/World/inst" }), drawnGeometry());
}

TEST_F(SceneDrawFilterTest, ExceptionBelowAPrunedPrefix)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    recorder.reset();

    filter->applyDelta(states.setState("/World/a/m1", eSceneDrawStateFull));

    EXPECT_EQ((PathSet { "/World/a/m1" }), recorder.shows);
    EXPECT_TRUE(recorder.hides.empty());
    EXPECT_EQ((PathSet { "/World/a/m1" }), drawnGeometry());
}

TEST_F(SceneDrawFilterTest, NestedExceptionsAndABoxWithinThem)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull));
    recorder.reset();
    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), drawnGeometry());

    filter->applyDelta(states.setState("/World/a/deep", eSceneDrawStateBBox));
    EXPECT_EQ((PathSet { "/World/a/deep/m2" }), recorder.hides);
    EXPECT_EQ((PathSet { "/World/a/m1" }), drawnGeometry());
    recorder.reset();

    filter->applyDelta(states.setState("/World/a/deep/m2", eSceneDrawStateFull));
    EXPECT_EQ((PathSet { "/World/a/deep/m2" }), recorder.shows);
    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), drawnGeometry());
}

TEST_F(SceneDrawFilterTest, RememberedRowsComeBackWithTheirAncestor)
{
    filter->applyDelta(states.setState("/World/a/deep", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    recorder.reset();

    filter->applyDelta(states.setState("/World", eSceneDrawStateFull));

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/b/m3", "/World/b/ball", "/World/inst", "/World/c" }), recorder.shows);
    EXPECT_FALSE(drawn("/World/a/deep/m2"));
}

TEST_F(SceneDrawFilterTest, ClearingARowReturnsItToTheRuleAbove)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStatePassThrough));
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull));
    recorder.reset();

    filter->applyDelta(states.clearState("/World/a"));

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), recorder.hides);
    EXPECT_TRUE(recorder.shows.empty());
}

TEST_F(SceneDrawFilterTest, ResetRestoresEverything)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStatePassThrough));
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull));
    filter->applyDelta(states.setState("/World/a/deep", eSceneDrawStateHidden));

    filter->applyDelta(states.clearAllStates());

    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_TRUE(filter->getRules().empty());
}

TEST_F(SceneDrawFilterTest, MissingPathsAreKeptAndAnnounceNothing)
{
    filter->applyDelta(states.setState("/World/notHere", eSceneDrawStateBBox));

    EXPECT_TRUE(recorder.hides.empty());
    EXPECT_EQ(1u, filter->getRules().size());
    recorder.reset();

    scene->AddPrims({ { SdfPath("/World/notHere"), HdPrimTypeTokens->mesh, someData() } });

    EXPECT_EQ((PathSet { "/World/notHere" }), recorder.hides);
    EXPECT_FALSE(drawn("/World/notHere"));
}

TEST_F(SceneDrawFilterTest, InputNoticesBelowARuleAreRewritten)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    recorder.reset();

    scene->AddPrims({ { SdfPath("/World/a/loaded"), HdPrimTypeTokens->mesh, someData() } });
    scene->AddPrims({ { SdfPath("/World/a/loadedMat"), HdPrimTypeTokens->material, someData() } });
    scene->AddPrims({ { SdfPath("/World/b/loaded"), HdPrimTypeTokens->mesh, someData() } });

    EXPECT_EQ((PathSet { "/World/a/loaded" }), recorder.hides);
    EXPECT_EQ((PathSet { "/World/a/loadedMat", "/World/b/loaded" }), recorder.shows);
}

TEST_F(SceneDrawFilterTest, DirtyingABoxedPrimReachesHydraAndAHiddenOneIsDropped)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World/b", eSceneDrawStateHidden));
    recorder.reset();
    const HdDataSourceLocatorSet all { HdDataSourceLocator::EmptyLocator() };

    scene->DirtyPrims({ { SdfPath("/World/a/m1"), all }, { SdfPath("/World/a/Looks/mat"), all }, { SdfPath("/World/b/m3"), all } });

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/Looks/mat" }), recorder.dirtied);
}

TEST_F(SceneDrawFilterTest, RemovalsPassThrough)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    recorder.reset();

    scene->RemovePrims({ { SdfPath("/World/a") } });

    EXPECT_EQ((PathSet { "/World/a" }), recorder.removed);
}

TEST_F(SceneDrawFilterTest, TwoFiltersOnOneSceneKeepSeparateStates)
{
    TfRefPtr<SceneDrawFilter> other = SceneDrawFilter::New(scene);
    Recorder otherRecorder;
    other->AddObserver(HdSceneIndexObserverPtr(&otherRecorder));
    SceneDrawStates otherStates;

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    other->applyDelta(otherStates.setState("/World/b", eSceneDrawStateHidden));

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), recorder.hides);
    EXPECT_EQ((PathSet { "/World/b/m3", "/World/b/ball" }), otherRecorder.hides);
    EXPECT_FALSE(drawn("/World/a/m1"));
    EXPECT_TRUE(drawn("/World/b/m3"));
    EXPECT_TRUE(!other->GetPrim(SdfPath("/World/a/m1")).primType.IsEmpty());
    EXPECT_TRUE(other->GetPrim(SdfPath("/World/b/m3")).primType.IsEmpty());
}

TEST_F(SceneDrawFilterTest, ARevealAnnouncesInBatchesAndFinishes)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    recorder.reset();

    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 2);

    EXPECT_TRUE(filter->isRevealing());
    EXPECT_TRUE(recorder.shows.empty());
    EXPECT_TRUE(drawnGeometry().empty());

    EXPECT_EQ(2u, filter->stepReveal(2));
    EXPECT_EQ(2u, drawnGeometry().size());
    EXPECT_EQ(recorder.shows, drawnGeometry());

    while (filter->isRevealing()) {
        filter->stepReveal(2);
    }
    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_EQ(kAllGeometry, recorder.shows);
}

TEST_F(SceneDrawFilterTest, ChangingTheStateStopsAReveal)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 2);
    filter->stepReveal(2);
    const PathSet announced = recorder.shows;
    recorder.reset();

    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));

    EXPECT_FALSE(filter->isRevealing());
    EXPECT_EQ(announced, recorder.hides);
    EXPECT_TRUE(recorder.shows.empty());
    EXPECT_TRUE(drawnGeometry().empty());
}

TEST_F(SceneDrawFilterTest, APrimAddedDuringARevealIsNotLost)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull), 1);
    filter->stepReveal(1);
    recorder.reset();

    scene->AddPrims({ { SdfPath("/World/a/loaded"), HdPrimTypeTokens->mesh, someData() } });

    EXPECT_EQ((PathSet { "/World/a/loaded" }), recorder.shows);
    while (filter->isRevealing()) {
        filter->stepReveal(1);
    }
    EXPECT_TRUE(drawn("/World/a/loaded"));
    EXPECT_EQ(kAllGeometry, drawnGeometry());
}

TEST_F(SceneDrawFilterTest, SeededRulesApplyWithoutNotices)
{
    SceneDrawFilter::Rules rules;
    SceneDrawFilter::applyToRules(states.setState("/World/a", eSceneDrawStateBBox), &rules);

    TfRefPtr<SceneDrawFilter> fresh = SceneDrawFilter::New(scene);
    Recorder freshRecorder;
    fresh->AddObserver(HdSceneIndexObserverPtr(&freshRecorder));
    fresh->seedRules(rules);

    EXPECT_TRUE(freshRecorder.hides.empty());
    EXPECT_TRUE(fresh->GetPrim(SdfPath("/World/a/m1")).primType.IsEmpty());
    EXPECT_FALSE(fresh->GetPrim(SdfPath("/World/b/m3")).primType.IsEmpty());
}

TEST_F(SceneDrawFilterTest, LightsKeepLightingInBBox)
{
    addLights(scene);
    ASSERT_TRUE(drawn("/World/rig/key"));
    recorder.reset();

    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateBBox));

    EXPECT_TRUE(drawn("/World/rig/key"));
    EXPECT_TRUE(drawn("/World/rig/key/fill"));
    EXPECT_TRUE(drawn("/World/rig/dome"));
    EXPECT_TRUE(drawn("/World/rig/subrig/spot"));
    EXPECT_FALSE(drawn("/World/rig/mesh"));
    EXPECT_EQ((PathSet { "/World/rig/mesh" }), recorder.hides);
    EXPECT_TRUE(filter->hasDrawnLights());
}

TEST_F(SceneDrawFilterTest, LightsStopInHidden)
{
    addLights(scene);

    filter->applyDelta(states.setState("/World/rig/subrig", eSceneDrawStateHidden));

    EXPECT_FALSE(drawn("/World/rig/subrig/spot"));
    EXPECT_TRUE(drawn("/World/rig/dome"));
    EXPECT_EQ((PathSet { "/World/rig/subrig/spot" }), recorder.hides);

    recorder.reset();
    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateHidden));

    EXPECT_FALSE(drawn("/World/rig/key"));
    EXPECT_FALSE(drawn("/World/rig/key/fill"));
    EXPECT_EQ(1u, recorder.hides.count("/World/rig/dome"));
    EXPECT_TRUE(filter->GetPrim(SdfPath("/World/rig/dome")).dataSource == nullptr);
}

TEST_F(SceneDrawFilterTest, LightsComeBackWithTheirTypeWhenAHiddenRowIsBoxedOrDrawn)
{
    addLights(scene);
    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateHidden));
    recorder.reset();

    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateBBox));

    EXPECT_EQ(1u, recorder.shows.count("/World/rig/dome"));
    EXPECT_EQ(HdPrimTypeTokens->domeLight, filter->GetPrim(SdfPath("/World/rig/dome")).primType);
    EXPECT_EQ(HdPrimTypeTokens->sphereLight, filter->GetPrim(SdfPath("/World/rig/subrig/spot")).primType);
    EXPECT_FALSE(drawn("/World/rig/mesh"));

    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateFull));

    EXPECT_TRUE(drawn("/World/rig/dome"));
    EXPECT_TRUE(drawn("/World/rig/mesh"));
}

TEST_F(SceneDrawFilterTest, APassThroughRowKeepsEveryLightAndOnlyBoxesItsGeometry)
{
    addLights(scene);

    filter->applyDelta(states.setState("/World/rig", eSceneDrawStatePassThrough));

    EXPECT_TRUE(drawn("/World/rig/key"));
    EXPECT_TRUE(drawn("/World/rig/key/fill"));
    EXPECT_TRUE(drawn("/World/rig/dome"));
    EXPECT_TRUE(drawn("/World/rig/subrig/spot"));
    EXPECT_FALSE(drawn("/World/rig/mesh"));
}

TEST_F(SceneDrawFilterTest, ALightRigBesideADeepFullRowKeepsLighting)
{
    addLights(scene);

    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World/a/deep/m2", eSceneDrawStateFull));

    EXPECT_TRUE(drawn("/World/a/deep/m2"));
    EXPECT_FALSE(drawn("/World/b/m3"));
    EXPECT_TRUE(drawn("/World/rig/key"));
    EXPECT_TRUE(drawn("/World/rig/dome"));
    EXPECT_TRUE(drawn("/World/rig/subrig/spot"));
    EXPECT_TRUE(filter->hasDrawnLights());
}

TEST_F(SceneDrawFilterTest, ALightAddedBelowABoxedRowReachesHydraAndBelowAHiddenRowDoesNot)
{
    filter->applyDelta(states.setState("/World/b", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateHidden));
    recorder.reset();

    scene->AddPrims({ { SdfPath("/World/b/late"), HdPrimTypeTokens->rectLight, someData() } });
    EXPECT_TRUE(recorder.hides.empty());
    EXPECT_TRUE(drawn("/World/b/late"));

    scene->AddPrims({ { SdfPath("/World/a/late"), HdPrimTypeTokens->rectLight, someData() } });
    EXPECT_EQ((PathSet { "/World/a/late" }), recorder.hides);
    EXPECT_FALSE(drawn("/World/a/late"));
}

TEST_F(SceneDrawFilterTest, NoDrawnLightsUntilOneIsDrawn)
{
    EXPECT_FALSE(filter->hasDrawnLights());

    addLights(scene);
    EXPECT_TRUE(filter->hasDrawnLights());

    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateHidden));
    EXPECT_FALSE(filter->hasDrawnLights());

    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateBBox), 1);
    EXPECT_FALSE(filter->hasDrawnLights());
    while (filter->isRevealing()) {
        filter->stepReveal(1);
    }
    EXPECT_TRUE(filter->hasDrawnLights());
}

// A renderer's own light, such as the viewer's headlight, reaches the filter beside the stage's.
TEST_F(SceneDrawFilterTest, OnlyHiddenRowsHideLightsAndARendererLightCanBeLeftOut)
{
    addLights(scene);
    scene->AddPrims({ { SdfPath("/_Renderer/headlight"), HdPrimTypeTokens->simpleLight, someData() } });
    const SceneDrawFilter::LightPredicate ofTheStage = [](const SdfPath& light) {
        return light.HasPrefix(SdfPath("/World"));
    };
    EXPECT_FALSE(filter->hidesLights());

    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateBBox));
    EXPECT_FALSE(filter->hidesLights());
    EXPECT_TRUE(filter->hasDrawnLights(ofTheStage));

    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateHidden));
    EXPECT_TRUE(filter->hidesLights());
    EXPECT_FALSE(filter->hasDrawnLights(ofTheStage));
    EXPECT_TRUE(filter->hasDrawnLights()) << "the renderer's light is drawn";

    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateFull), 1);
    EXPECT_TRUE(filter->hidesLights()) << "the reveal has not reached the lights yet";
    while (filter->isRevealing()) {
        filter->stepReveal(1);
    }
    EXPECT_FALSE(filter->hidesLights());
    EXPECT_TRUE(filter->hasDrawnLights(ofTheStage));
}

TEST_F(SceneDrawFilterTest, RemovingTheLightsLeavesNoneDrawn)
{
    addLights(scene);
    ASSERT_TRUE(filter->hasDrawnLights());

    scene->RemovePrims({ { SdfPath("/World/rig") } });

    EXPECT_FALSE(filter->hasDrawnLights());
}

TEST_F(SceneDrawFilterTest, HiddenPrimsLeaveARealRenderIndex)
{
    addLights(scene);
    CountingRenderDelegate delegate;
    std::unique_ptr<HdRenderIndex> index(HdRenderIndex::New(&delegate, HdDriverVector()));
    ASSERT_TRUE(index != nullptr);
    index->InsertSceneIndex(filter, SdfPath::AbsoluteRootPath());
    const SdfPath mesh("/World/a/m1");
    const SdfPath mat("/World/a/Looks/mat");
    const SdfPath light("/World/rig/key");
    const SdfPath dome("/World/rig/dome");
    ASSERT_TRUE(index->GetRprim(mesh));
    ASSERT_TRUE(index->GetSprim(HdPrimTypeTokens->rectLight, light));
    ASSERT_TRUE(index->GetSprim(HdPrimTypeTokens->domeLight, dome));

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World/rig", eSceneDrawStateHidden));

    EXPECT_FALSE(index->GetRprim(mesh));
    EXPECT_FALSE(index->GetRprim(SdfPath("/World/a/deep/m2")));
    EXPECT_FALSE(index->GetSprim(HdPrimTypeTokens->rectLight, light));
    EXPECT_FALSE(index->GetSprim(HdPrimTypeTokens->domeLight, dome));
    EXPECT_EQ(3, delegate.rprimsDestroyed);
    EXPECT_TRUE(index->GetRprim(SdfPath("/World/b/m3")));
    EXPECT_TRUE(index->GetSprim(HdPrimTypeTokens->material, mat));

    filter->applyDelta(states.clearState("/World/a"));
    filter->applyDelta(states.clearState("/World/rig"));

    EXPECT_TRUE(index->GetRprim(mesh));
    EXPECT_TRUE(index->GetSprim(HdPrimTypeTokens->rectLight, light));
}

// A geomSubset dirties its mesh in Hydra: while the mesh is out of the render index, its subset is
// out too, so that neither a change to the subset nor its resync dirties a mesh Hydra lacks.
TEST_F(SceneDrawFilterTest, AGeomSubsetLeavesHydraWithItsMesh)
{
    const SdfPath mesh("/World/a/m1");
    const SdfPath subset("/World/a/m1/faces");
    scene->AddPrims({ { subset, HdPrimTypeTokens->geomSubset, someData() } });
    CountingRenderDelegate delegate;
    std::unique_ptr<HdRenderIndex> index(HdRenderIndex::New(&delegate, HdDriverVector()));
    ASSERT_TRUE(index != nullptr);
    index->InsertSceneIndex(filter, SdfPath::AbsoluteRootPath());
    ASSERT_TRUE(index->GetRprim(mesh));
    const HdDataSourceLocatorSet all { HdDataSourceLocator::EmptyLocator() };

    TfErrorMark mark;
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateHidden));
    EXPECT_FALSE(index->GetRprim(mesh));
    EXPECT_TRUE(filter->GetPrim(subset).primType.IsEmpty());
    scene->DirtyPrims({ { subset, all } });
    scene->AddPrims({ { subset, HdPrimTypeTokens->geomSubset, someData() } });
    EXPECT_TRUE(mark.IsClean()) << "Hydra was told of the subset of a mesh it does not hold";

    filter->applyDelta(states.clearState("/World/a"));
    EXPECT_TRUE(index->GetRprim(mesh));
    EXPECT_EQ(HdPrimTypeTokens->geomSubset, filter->GetPrim(subset).primType);
    scene->DirtyPrims({ { subset, all } });
    EXPECT_TRUE(mark.IsClean());
    mark.Clear();
}

// What makes boxing a row cheap in Storm: no rprim enters or leaves the render index, so the draw
// items are not gathered again and the draw batches are kept.
TEST_F(SceneDrawFilterTest, BoxingOnePrimChangesItsVisibilityAndNotTheRenderIndex)
{
    CountingRenderDelegate delegate;
    std::unique_ptr<HdRenderIndex> index(HdRenderIndex::New(&delegate, HdDriverVector()));
    ASSERT_TRUE(index != nullptr);
    index->InsertSceneIndex(filter, SdfPath::AbsoluteRootPath());
    const SdfPath mesh("/World/a/deep/m2");
    ASSERT_TRUE(index->GetRprim(mesh));
    HdChangeTracker& tracker = index->GetChangeTracker();
    tracker.MarkRprimClean(mesh);
    const unsigned indexVersion = tracker.GetRprimIndexVersion();
    const unsigned visibilityChanges = tracker.GetVisibilityChangeCount();

    filter->applyDelta(states.setState("/World/a/deep", eSceneDrawStateBBox));

    EXPECT_EQ(indexVersion, tracker.GetRprimIndexVersion());
    EXPECT_NE(visibilityChanges, tracker.GetVisibilityChangeCount());
    EXPECT_NE(0u, tracker.GetRprimDirtyBits(mesh) & HdChangeTracker::DirtyVisibility);
    ASSERT_TRUE(index->GetRprim(mesh));
    HdSceneDelegate* sceneDelegate = index->GetSceneDelegateForRprim(mesh);
    ASSERT_TRUE(sceneDelegate != nullptr);
    EXPECT_FALSE(sceneDelegate->GetVisible(mesh));
    EXPECT_EQ(0, delegate.rprimsDestroyed);

    tracker.MarkRprimClean(mesh);
    filter->applyDelta(states.setState("/World/a/deep", eSceneDrawStateFull));

    EXPECT_EQ(indexVersion, tracker.GetRprimIndexVersion());
    EXPECT_NE(0u, tracker.GetRprimDirtyBits(mesh) & HdChangeTracker::DirtyVisibility);
    EXPECT_TRUE(sceneDelegate->GetVisible(mesh));

    filter->applyDelta(states.setState("/World/a/deep", eSceneDrawStateHidden));

    EXPECT_NE(indexVersion, tracker.GetRprimIndexVersion());
    EXPECT_FALSE(index->GetRprim(mesh));
    EXPECT_EQ(1, delegate.rprimsDestroyed);
}

TEST_F(SceneDrawFilterTest, ChangesToSeveralRowsAppliedTogetherAnnounceEachPrimOnce)
{
    const SceneDrawDelta world = states.setState("/World", eSceneDrawStateBBox);
    const SceneDrawDelta a = states.setState("/World/a", eSceneDrawStateFull);
    const SceneDrawDelta deep = states.setState("/World/a/deep", eSceneDrawStateHidden);

    filter->applyDeltas({ &world, &a, &deep });

    EXPECT_EQ((PathSet { "/World/a/deep/m2" }), recorder.leftHydra);
    EXPECT_EQ((PathSet { "/World/b/m3", "/World/b/ball", "/World/inst", "/World/c" }), recorder.invisible);
    EXPECT_TRUE(recorder.shows.empty());
    EXPECT_EQ(5u, filter->getHiddenSentCount());
    EXPECT_EQ(0u, filter->getShownSentCount());
    EXPECT_EQ((PathSet { "/World/a/m1" }), drawnGeometry());
}

TEST_F(SceneDrawFilterTest, AWideChangeAnnouncesOnlyThePrimsItChanges)
{
    filter->applyDelta(states.setState("/World/a/deep", eSceneDrawStateBBox));
    recorder.reset();
    const unsigned long long hiddenBefore = filter->getHiddenSentCount();

    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/b/m3", "/World/b/ball", "/World/inst", "/World/c" }), recorder.hides);
    EXPECT_EQ(5u, filter->getHiddenSentCount() - hiddenBefore);
    EXPECT_EQ(6u, filter->getHeldInvisibleCount());
}

TEST_F(SceneDrawFilterTest, AChangeDuringARevealKeepsWhatItAnnouncedThatTheNewRulesShow)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 2);
    filter->stepReveal(2);
    const PathSet announced = recorder.shows;
    ASSERT_EQ(2u, announced.size());
    recorder.reset();

    filter->applyDelta(states.setState("/World/a/deep", eSceneDrawStateBBox));

    EXPECT_FALSE(filter->isRevealing());
    PathSet expected = kAllGeometry;
    expected.erase("/World/a/deep/m2");
    EXPECT_EQ(expected, drawnGeometry());
    for (const std::string& path : recorder.hides) {
        EXPECT_EQ("/World/a/deep/m2", path);
    }
    for (const std::string& path : recorder.shows) {
        EXPECT_EQ(0u, announced.count(path)) << path << " was announced twice";
    }
}

TEST_F(SceneDrawFilterTest, APrimHiddenDuringARevealAndShownAgainIsRevealed)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    filter->applyDelta(states.setState("/World/b", eSceneDrawStateBBox), 1);
    filter->applyDelta(states.clearState("/World/b"), 1);

    while (filter->isRevealing()) {
        filter->stepReveal(1);
    }

    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_EQ(0u, filter->getHeldInvisibleCount());
}

namespace {
bool
hiddenByRules(const SceneDrawFilter::Rules& rules,
              const SdfPath& path,
              bool light)
{
    const SceneDrawFilter::Rules::const_iterator rule = SdfPathFindLongestPrefix(rules, path);
    if (rule == rules.end()) {
        return false;
    }
    if (light) {
        return rule->second == SceneDrawFilter::eRuleHidden;
    }
    switch (rule->second) {
    case SceneDrawFilter::eRuleShow:
        return false;
    case SceneDrawFilter::eRuleHide:
    case SceneDrawFilter::eRuleHidden:
        return true;
    case SceneDrawFilter::eRulePassThrough:
        return rule->first != path;
    }

    return false;
}

// Every geometry prim and light of the input is drawn exactly when the filter's rules show it, and a
// Hidden row keeps it out of Hydra.
void
expectFilteredSceneFollowsTheRules(const HdSceneIndexBase& input,
                                   const SceneDrawFilter& filter)
{
    const std::set<TfToken> geometry = { HdPrimTypeTokens->mesh, HdPrimTypeTokens->sphere, HdPrimTypeTokens->instancer };
    SdfPathVector stack = input.GetChildPrimPaths(SdfPath::AbsoluteRootPath());
    std::size_t checked = 0;
    while (!stack.empty()) {
        const SdfPath path = stack.back();
        stack.pop_back();
        const SdfPathVector children = input.GetChildPrimPaths(path);
        stack.insert(stack.end(), children.begin(), children.end());
        const TfToken primType = input.GetPrim(path).primType;
        const bool light = HdPrimTypeIsLight(primType);
        if (!light && (geometry.count(primType) == 0)) {
            continue;
        }
        ++checked;
        const HdSceneIndexPrim prim = filter.GetPrim(path);
        const bool hidden = hiddenByRules(filter.getRules(), path, light);
        EXPECT_EQ(!hidden, !prim.primType.IsEmpty() && visible(prim)) << path;
        const SceneDrawFilter::Rules::const_iterator rule = SdfPathFindLongestPrefix(filter.getRules(), path);
        if (hidden && (rule != filter.getRules().end()) && (rule->second == SceneDrawFilter::eRuleHidden)) {
            EXPECT_TRUE(prim.primType.IsEmpty()) << path << " is under a Hidden row";
        }
    }
    EXPECT_LT(0u, checked);
}
} // anon namespace

TEST_F(SceneDrawFilterTest, TheFilteredSceneFollowsTheRulesThroughBatchedChangesAndInputChanges)
{
    addLights(scene);
    const SceneDrawDelta world = states.setState("/World", eSceneDrawStateBBox);
    const SceneDrawDelta a = states.setState("/World/a", eSceneDrawStateFull);
    const SceneDrawDelta deep = states.setState("/World/a/deep", eSceneDrawStateHidden);
    const SceneDrawDelta b = states.setState("/World/b", eSceneDrawStatePassThrough);
    const SceneDrawDelta rig = states.setState("/World/rig/subrig", eSceneDrawStateHidden);
    filter->applyDeltas({ &world, &a, &deep, &b, &rig });
    expectFilteredSceneFollowsTheRules(*scene, *filter);

    scene->AddPrims({ { SdfPath("/World/a/deep/late"), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath("/World/b/late"), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath("/World/d/e/late"), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath("/World/rig/subrig/late"), HdPrimTypeTokens->sphereLight, someData() } });
    expectFilteredSceneFollowsTheRules(*scene, *filter);

    scene->RemovePrims({ { SdfPath("/World/a") } });
    const SceneDrawDelta deepCleared = states.clearState("/World/a/deep");
    const SceneDrawDelta worldFull = states.setState("/World", eSceneDrawStateFull);
    const SceneDrawDelta rigBoxed = states.setState("/World/rig", eSceneDrawStateBBox);
    filter->applyDeltas({ &deepCleared, &worldFull, &rigBoxed });
    expectFilteredSceneFollowsTheRules(*scene, *filter);

    scene->AddPrims({ { SdfPath("/World/a/m1"), HdPrimTypeTokens->mesh, someData() } });
    const SceneDrawDelta cHidden = states.setState("/World/c", eSceneDrawStateHidden);
    const SceneDrawDelta rigHidden = states.setState("/World/rig", eSceneDrawStateHidden);
    filter->applyDeltas({ &cHidden, &rigHidden }, 1);
    expectFilteredSceneFollowsTheRules(*scene, *filter);
    EXPECT_TRUE(drawn("/World/a/m1"));
}

namespace {
SceneDrawFilter::Rules
mixedRules(SceneDrawStates& states)
{
    SceneDrawFilter::Rules rules;
    // Hiding /World/a/deep under a boxed /World/a would switch /World/a, so the ancestor is boxed last.
    SceneDrawFilter::applyToRules(states.setState("/World/a/deep", eSceneDrawStateHidden), &rules);
    SceneDrawFilter::applyToRules(states.setState("/World/a", eSceneDrawStateBBox), &rules);
    SceneDrawFilter::applyToRules(states.setState("/World/b", eSceneDrawStatePassThrough), &rules);
    SceneDrawFilter::applyToRules(states.setState("/World/c", eSceneDrawStateHidden), &rules);

    return rules;
}
} // anon namespace

TEST_F(SceneDrawFilterTest, ReplacingRulesWithTheCurrentRulesSendsNothing)
{
    const SceneDrawFilter::Rules rules = mixedRules(states);
    filter->seedRules(rules);

    filter->replaceRules(rules);

    EXPECT_TRUE(recorder.empty());
    EXPECT_EQ(0u, filter->getHiddenSentCount() + filter->getShownSentCount());
}

TEST_F(SceneDrawFilterTest, ReplacingRulesGoingToNoneAndBackSendsOnlyWhatChanged)
{
    const SceneDrawFilter::Rules rules = mixedRules(states);
    filter->seedRules(rules);
    const PathSet before = drawnGeometry();
    ASSERT_NE(kAllGeometry, before);

    filter->replaceRules(SceneDrawFilter::Rules());

    PathSet changed;
    for (const std::string& path : kAllGeometry) {
        if (before.count(path) == 0) {
            changed.insert(path);
        }
    }
    EXPECT_EQ(changed, recorder.shows);
    EXPECT_TRUE(recorder.hides.empty());
    EXPECT_TRUE(filter->getRules().empty());
    EXPECT_EQ(kAllGeometry, drawnGeometry());

    recorder.reset();
    filter->replaceRules(rules);

    EXPECT_EQ(changed, recorder.hides);
    EXPECT_TRUE(recorder.shows.empty());
    EXPECT_EQ(before, drawnGeometry());
    EXPECT_EQ((PathSet { "/World/c" }), recorder.leftHydra);
    PathSet boxed = changed;
    boxed.erase("/World/c");
    EXPECT_EQ(boxed, recorder.invisible);

    // A fresh filter's boxed prims were never in Hydra, so they are out of it, where this filter's
    // were shown a moment ago and are held invisible: both draw the same, and Hidden rows match.
    TfRefPtr<SceneDrawFilter> fresh = SceneDrawFilter::New(scene);
    fresh->seedRules(rules);
    for (const std::string& path : kAllGeometry) {
        const HdSceneIndexPrim a = filter->GetPrim(SdfPath(path));
        const HdSceneIndexPrim b = fresh->GetPrim(SdfPath(path));
        EXPECT_EQ(!b.primType.IsEmpty() && visible(b), !a.primType.IsEmpty() && visible(a)) << path;
        if (boxed.count(path) != 0) {
            EXPECT_FALSE(a.primType.IsEmpty()) << path;
            EXPECT_FALSE(visible(a)) << path;
            EXPECT_TRUE(b.primType.IsEmpty()) << path;
        } else {
            EXPECT_EQ(b.primType, a.primType) << path;
            EXPECT_EQ(visible(b), visible(a)) << path;
        }
    }
    EXPECT_EQ(fresh->getRules(), filter->getRules());
}

TEST_F(SceneDrawFilterTest, ReplacingRulesChangesOnlyTheRowsThatDiffer)
{
    SceneDrawFilter::Rules from = mixedRules(states);
    filter->seedRules(from);
    SceneDrawFilter::Rules to = from;
    to[SdfPath("/World/a")] = SceneDrawFilter::eRuleShow;

    filter->replaceRules(to);

    EXPECT_TRUE(recorder.hides.empty());
    EXPECT_TRUE(recorder.shows.count("/World/a/m1") == 1);
    for (const std::string& path : recorder.shows) {
        EXPECT_EQ(0u, path.find("/World/a/")) << path;
    }
    expectFilteredSceneFollowsTheRules(*scene, *filter);
}

TEST_F(SceneDrawFilterTest, ASubtreeRemovedAndAddedAgainFollowsTheRules)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    ASSERT_EQ(2u, filter->getHeldInvisibleCount());

    scene->RemovePrims({ { SdfPath("/World/a") } });

    EXPECT_EQ((PathSet { "/World/a" }), recorder.removed);
    EXPECT_EQ(0u, filter->getHeldInvisibleCount());
    recorder.reset();

    scene->AddPrims({ { SdfPath("/World/a"), TfToken("xform"), someData() }, { SdfPath("/World/a/m1"), HdPrimTypeTokens->mesh, someData() } });

    EXPECT_EQ((PathSet { "/World/a/m1" }), recorder.leftHydra);
    EXPECT_FALSE(drawn("/World/a/m1"));
    recorder.reset();

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull));

    EXPECT_EQ((PathSet { "/World/a/m1" }), recorder.shows);
    EXPECT_TRUE(drawn("/World/a/m1"));
}

TEST_F(SceneDrawFilterTest, RemovingPrimsDuringARevealLetsItFinish)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    filter->stepReveal(1);

    scene->RemovePrims({ { SdfPath("/World/b") }, { SdfPath("/World/a/deep") } });
    while (filter->isRevealing()) {
        filter->stepReveal(1);
    }

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/inst", "/World/c" }), drawnGeometry());
    EXPECT_EQ(0u, filter->getHeldInvisibleCount());
}

TEST_F(SceneDrawFilterTest, AFilterOnAnEmptySceneLearnsThePrimsAsTheyArrive)
{
    HdRetainedSceneIndexRefPtr empty = HdRetainedSceneIndex::New();
    TfRefPtr<SceneDrawFilter> late = SceneDrawFilter::New(empty);
    Recorder lateRecorder;
    late->AddObserver(HdSceneIndexObserverPtr(&lateRecorder));
    SceneDrawStates lateStates;
    late->applyDelta(lateStates.setState("/World/a", eSceneDrawStateBBox));
    EXPECT_TRUE(lateRecorder.empty());

    HdRetainedSceneIndex::AddedPrimEntries entries;
    SdfPathVector stack = scene->GetChildPrimPaths(SdfPath::AbsoluteRootPath());
    while (!stack.empty()) {
        const SdfPath path = stack.back();
        stack.pop_back();
        entries.push_back({ path, scene->GetPrim(path).primType, someData() });
        const SdfPathVector children = scene->GetChildPrimPaths(path);
        stack.insert(stack.end(), children.begin(), children.end());
    }
    empty->AddPrims(entries);

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), lateRecorder.leftHydra);
    EXPECT_TRUE(late->GetPrim(SdfPath("/World/a/m1")).primType.IsEmpty());
    EXPECT_FALSE(late->GetPrim(SdfPath("/World/b/m3")).primType.IsEmpty());
    lateRecorder.reset();

    late->applyDelta(lateStates.setState("/World", eSceneDrawStateHidden));

    EXPECT_EQ((PathSet { "/World/b/m3", "/World/b/ball", "/World/inst", "/World/c" }), lateRecorder.leftHydra);
    lateRecorder.reset();

    late->applyDelta(lateStates.clearAllStates());

    EXPECT_EQ(kAllGeometry, lateRecorder.shows);
}

TEST_F(SceneDrawFilterTest, RegisteringTwiceIsHarmless)
{
    SceneDrawFilter::registerForAllRenderers();
    SceneDrawFilter::registerForAllRenderers();

    EXPECT_FALSE(get_pointer(SceneDrawFilter::find("no such engine")));
}

namespace {
std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>>
makeCyclesEngine()
{
    UsdImagingGLEngine::Parameters parameters;
    parameters.rendererPluginId = TfToken(kRenderDelegateCyclesId);
    parameters.gpuEnabled = false;
    CyclesAovs::registerSceneIndices();
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> engine;
    CyclesAovs::withThreadBudget(2, [&]() {
        const EngineLifecycle::Section section;

        engine.reset(new UsdImagingGLEngine(parameters));
    });

    return engine;
}
} // anon namespace

TEST_F(SceneDrawFilterTest, ACyclesEngineBuiltUnderAScopeHasAFilterFindCanLocate)
{
    if (!RenderDelegates::unavailableMessage(kRenderDelegateCyclesId).empty()) {
        return;
    }
    SceneDrawFilter::registerForAllRenderers();
    std::string id;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> engine;
    {
        const SceneDrawFilter::EngineScope scope;
        engine = makeCyclesEngine();
        id = scope.getInstanceId();
    }
    ASSERT_TRUE(engine != nullptr);
    ASSERT_EQ(TfToken(kRenderDelegateCyclesId), engine->GetCurrentRendererId());

    EXPECT_FALSE(id.empty());
    EXPECT_TRUE(get_pointer(SceneDrawFilter::find(id)) != nullptr);
}

namespace {
std::set<std::string>
liveFilterIds()
{
    const std::vector<std::string> ids = SceneDrawFilter::getInstanceIds();

    return std::set<std::string>(ids.begin(), ids.end());
}

bool
chainHasDrawFilter(const HdSceneIndexBaseRefPtr& scene)
{
    HdSceneIndexBase* const base = get_pointer(scene);
    if (dynamic_cast<SceneDrawFilter*>(base)) {
        return true;
    }
    const HdFilteringSceneIndexBase* const filtering = dynamic_cast<const HdFilteringSceneIndexBase*>(base);
    if (!filtering) {
        return false;
    }
    for (const HdSceneIndexBaseRefPtr& input : filtering->GetInputScenes()) {
        if (chainHasDrawFilter(input)) {
            return true;
        }
    }

    return false;
}

const char* const kChainRenderer = "NatronDrawFilterTestRenderer";
} // anon namespace

TEST_F(SceneDrawFilterTest, ACyclesEngineBuiltOnAnotherThreadWhileAScopeLivesHasNoFilter)
{
    if (!RenderDelegates::unavailableMessage(kRenderDelegateCyclesId).empty()) {
        return;
    }
    SceneDrawFilter::registerForAllRenderers();
    const std::set<std::string> before = liveFilterIds();
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> unscoped;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> scoped;
    std::string id;
    {
        const SceneDrawFilter::EngineScope scope;
        std::thread other([&]() { unscoped = makeCyclesEngine(); });
        other.join();
        ASSERT_TRUE(unscoped != nullptr);
        ASSERT_EQ(TfToken(kRenderDelegateCyclesId), unscoped->GetCurrentRendererId());

        EXPECT_EQ(before, liveFilterIds());
        EXPECT_TRUE(scope.getInstanceId().empty());

        scoped = makeCyclesEngine();
        id = scope.getInstanceId();
    }
    ASSERT_TRUE(scoped != nullptr);

    std::set<std::string> expected = before;
    expected.insert(id);
    EXPECT_FALSE(id.empty());
    EXPECT_EQ(expected, liveFilterIds());
}

TEST_F(SceneDrawFilterTest, ConcurrentChainsGetAFilterOnlyWhereAScopeAskedForIt)
{
    SceneDrawFilter::registerForAllRenderers();
    HdSceneIndexPluginRegistry& registry = HdSceneIndexPluginRegistry::GetInstance();
    EXPECT_FALSE(chainHasDrawFilter(registry.AppendSceneIndicesForRenderer(kChainRenderer, HdRetainedSceneIndex::New(), "warm-up")));

    const int kThreads = 8;
    for (int round = 0; round < 20; ++round) {
        std::vector<HdSceneIndexBaseRefPtr> chains(kThreads);
        std::vector<std::string> scopeIds(kThreads);
        std::latch start(kThreads);
        std::vector<std::thread> threads;
        for (int i = 0; i < kThreads; ++i) {
            threads.emplace_back([&, i]() {
                const std::string instanceId = "chain-" + std::to_string(round) + "-" + std::to_string(i);
                start.arrive_and_wait();
                if (i % 2 == 0) {
                    const SceneDrawFilter::EngineScope scope;
                    chains[i] = registry.AppendSceneIndicesForRenderer(kChainRenderer, HdRetainedSceneIndex::New(), instanceId);
                    scopeIds[i] = scope.getInstanceId();
                } else {
                    chains[i] = registry.AppendSceneIndicesForRenderer(kChainRenderer, HdRetainedSceneIndex::New(), instanceId);
                }
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }

        for (int i = 0; i < kThreads; ++i) {
            const std::string instanceId = "chain-" + std::to_string(round) + "-" + std::to_string(i);
            if (i % 2 == 0) {
                EXPECT_TRUE(chainHasDrawFilter(chains[i])) << instanceId;
                EXPECT_EQ(instanceId, scopeIds[i]);
                EXPECT_TRUE(get_pointer(SceneDrawFilter::find(instanceId)) != nullptr) << instanceId;
            } else {
                EXPECT_FALSE(chainHasDrawFilter(chains[i])) << instanceId;
                EXPECT_FALSE(get_pointer(SceneDrawFilter::find(instanceId))) << instanceId;
            }
        }
    }
}

TEST_F(SceneDrawFilterTest, ABoxedRowMasksTheNativeInstancesBelowItAndKeepsTheirInstancer)
{
    addInstances(scene);
    recorder.reset();

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));

    EXPECT_EQ((std::vector<bool> { false, false, true }), maskOf(*filter, kNativeInstancer));
    EXPECT_EQ(2u, filter->getMaskedInstanceCount());
    EXPECT_EQ(1u, recorder.dirtied.count(kNativeInstancer));
    EXPECT_EQ(HdPrimTypeTokens->instancer, filter->GetPrim(SdfPath(kNativeInstancer)).primType);
    EXPECT_TRUE(drawn("/UsdNiPropagatedPrototypes/Bindings/__Prototype_1/UsdNiInstancer/UsdNiPrototype/m"));
    recorder.reset();

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull));

    EXPECT_TRUE(maskOf(*filter, kNativeInstancer).empty());
    EXPECT_EQ(0u, filter->getMaskedInstanceCount());
    EXPECT_EQ(1u, recorder.dirtied.count(kNativeInstancer));
}

TEST_F(SceneDrawFilterTest, AHiddenRowMasksItsInstancesAndARowOnOneInstanceMasksOnlyIt)
{
    addInstances(scene);

    filter->applyDelta(states.setState("/World/b", eSceneDrawStateHidden));

    EXPECT_EQ((std::vector<bool> { true, true, false }), maskOf(*filter, kNativeInstancer));
    EXPECT_EQ(HdPrimTypeTokens->instancer, filter->GetPrim(SdfPath(kNativeInstancer)).primType);

    filter->applyDelta(states.setState("/World/a/i2", eSceneDrawStatePassThrough));

    EXPECT_EQ((std::vector<bool> { true, false, false }), maskOf(*filter, kNativeInstancer));

    filter->applyDelta(states.clearAllStates());

    EXPECT_TRUE(maskOf(*filter, kNativeInstancer).empty());
}

TEST_F(SceneDrawFilterTest, RowsOutsideTheInstancesLeaveTheirMaskAlone)
{
    addInstances(scene);
    recorder.reset();

    filter->applyDelta(states.setState("/World/c", eSceneDrawStateBBox));

    EXPECT_TRUE(maskOf(*filter, kNativeInstancer).empty());
    EXPECT_EQ(0u, recorder.dirtied.count(kNativeInstancer));
}

TEST_F(SceneDrawFilterTest, TheMaskKeepsWhatTheInputMasks)
{
    addInstances(scene, { true, false, true });

    filter->applyDelta(states.setState("/World/b", eSceneDrawStateBBox));

    EXPECT_EQ((std::vector<bool> { true, false, false }), maskOf(*filter, kNativeInstancer));
}

TEST_F(SceneDrawFilterTest, AnInstancerAddedOrSeededUnderRulesStartsMasked)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    addInstances(scene);

    EXPECT_EQ((std::vector<bool> { false, false, true }), maskOf(*filter, kNativeInstancer));

    SceneDrawFilter::Rules rules;
    SceneDrawFilter::applyToRules(states.setState("/World/b", eSceneDrawStateBBox), &rules);
    TfRefPtr<SceneDrawFilter> fresh = SceneDrawFilter::New(scene);
    fresh->seedRules(rules);

    EXPECT_EQ((std::vector<bool> { true, true, false }), maskOf(*fresh, kNativeInstancer));
    EXPECT_EQ(1u, fresh->getMaskedInstanceCount());
}

TEST_F(SceneDrawFilterTest, ANewInstanceListIsReadWhenTheInputAddsItAgain)
{
    addInstances(scene);
    filter->applyDelta(states.setState("/World/b", eSceneDrawStateBBox));

    scene->AddPrims({ { SdfPath(kNativeInstancer), HdPrimTypeTokens->instancer, instancerData({ "/World/b/i3", "/World/a/i1" }) } });

    EXPECT_EQ((std::vector<bool> { false, true }), maskOf(*filter, kNativeInstancer));
    EXPECT_EQ(1u, filter->getMaskedInstanceCount());

    scene->RemovePrims({ SdfPath("/UsdNiPropagatedPrototypes") });

    EXPECT_EQ(0u, filter->getMaskedInstanceCount());
}

namespace {
// A PointInstancer as usdImaging gives it: an instancer at its own path naming no instance location.
void
addPointInstancer(const HdRetainedSceneIndexRefPtr& scene,
                  const std::vector<bool>& mask = std::vector<bool>())
{
    HdInstancerTopologySchema::Builder builder;
    if (!mask.empty()) {
        builder.SetMask(HdRetainedTypedSampledDataSource<VtArray<bool>>::New(VtArray<bool>(mask.begin(), mask.end())));
    }
    scene->AddPrims({ { SdfPath("/World/pi"), HdPrimTypeTokens->instancer, HdRetainedContainerDataSource::New(HdInstancerTopologySchema::GetSchemaToken(), builder.Build()) } });
}

SceneViewBudget::Unit
meshUnit(const char* path,
         U64 faces)
{
    SceneViewBudget::Unit unit;
    unit.path = SdfPath(path);
    unit.faces = faces;
    unit.mesh = true;

    return unit;
}
} // anon namespace

TEST_F(SceneDrawFilterTest, TheBudgetHoldsADemotedFullPrimInvisibleAndClearingItRestoresTheRules)
{
    filter->applyDelta(states.setState("/World/c", eSceneDrawStateFull));
    filter->setBudgetBound(true);
    recorder.reset();
    SceneDrawFilter::Budget budget;
    budget.hidden.insert(SdfPath("/World/c"));

    filter->applyBudget(budget);

    EXPECT_FALSE(drawn("/World/c"));
    EXPECT_EQ(HdPrimTypeTokens->mesh, filter->GetPrim(SdfPath("/World/c")).primType);
    EXPECT_EQ(PathSet { "/World/c" }, recorder.invisible);
    EXPECT_TRUE(recorder.leftHydra.empty());
    EXPECT_EQ(1u, filter->getBudgetHiddenCount());
    recorder.reset();

    filter->clearBudget();

    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_EQ(PathSet { "/World/c" }, recorder.shows);
    EXPECT_EQ(0u, filter->getBudgetHiddenCount());
}

TEST_F(SceneDrawFilterTest, TheBudgetOnlyTakesAwayAndOutlastsARuleChange)
{
    filter->setBudgetBound(true);
    SceneDrawFilter::Budget budget;
    budget.hidden.insert(SdfPath("/World/c"));
    budget.hidden.insert(SdfPath("/World/a/m1"));
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateHidden));

    filter->applyBudget(budget);

    EXPECT_FALSE(drawn("/World/c"));
    EXPECT_TRUE(filter->GetPrim(SdfPath("/World/a/m1")).primType.IsEmpty());
    EXPECT_EQ(1u, filter->getBudgetHiddenCount());

    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    filter->applyDelta(states.clearAllStates());

    EXPECT_FALSE(drawn("/World/c"));
    EXPECT_FALSE(drawn("/World/a/m1"));

    filter->clearBudget();

    EXPECT_EQ(kAllGeometry, drawnGeometry());
}

TEST_F(SceneDrawFilterTest, AnInstanceTheBudgetAndARuleBothMaskReadsHiddenOnceAndClearingTheBudgetLeavesTheRule)
{
    addInstances(scene);
    filter->setBudgetBound(true);
    filter->applyDelta(states.setState("/World/b", eSceneDrawStateBBox));
    recorder.reset();
    SceneDrawFilter::Budget budget;
    budget.hidden.insert(SdfPath("/World/b/i3/m"));
    budget.hidden.insert(SdfPath("/World/a/i1/m"));

    filter->applyBudget(budget);

    EXPECT_EQ((std::vector<bool> { false, true, false }), maskOf(*filter, kNativeInstancer));
    EXPECT_EQ(1u, filter->getMaskedInstanceCount());
    EXPECT_EQ(2u, filter->getBudgetMaskedInstanceCount());
    EXPECT_EQ(1u, recorder.dirtied.count(kNativeInstancer));
    EXPECT_TRUE(filter->isInstanceMasked(SdfPath(kNativeInstancer), 2));
    recorder.reset();

    filter->clearBudget();

    EXPECT_EQ((std::vector<bool> { true, true, false }), maskOf(*filter, kNativeInstancer));
    EXPECT_EQ(1u, filter->getMaskedInstanceCount());
    EXPECT_EQ(0u, filter->getBudgetMaskedInstanceCount());
    EXPECT_EQ(1u, recorder.dirtied.count(kNativeInstancer));
}

TEST_F(SceneDrawFilterTest, TheBudgetMasksPointInstancerInstancesByIndexOverWhatTheInputMasks)
{
    addPointInstancer(scene, { true, true, false, true });
    filter->setBudgetBound(true);
    recorder.reset();
    SceneDrawFilter::Budget budget;
    budget.instances[SdfPath("/World/pi")] = { false, true, false, true };

    filter->applyBudget(budget);

    EXPECT_EQ((std::vector<bool> { true, false, false, false }), maskOf(*filter, "/World/pi"));
    EXPECT_EQ(2u, filter->getBudgetMaskedInstanceCount());
    EXPECT_EQ(1u, recorder.dirtied.count("/World/pi"));
    recorder.reset();

    filter->applyBudget(budget);

    EXPECT_TRUE(recorder.empty());

    filter->clearBudget();

    EXPECT_EQ((std::vector<bool> { true, true, false, true }), maskOf(*filter, "/World/pi"));
    EXPECT_EQ(1u, recorder.dirtied.count("/World/pi"));
}

TEST_F(SceneDrawFilterTest, ReapplyingALargeUnchangedBudgetSendsNothingAndAChangeSendsOnlyItsPrims)
{
    // Several chunks of paths, so the budget's visibility diff is taken in parallel.
    const int kMeshes = 5000;
    HdRetainedSceneIndex::AddedPrimEntries entries;
    SceneDrawFilter::Budget budget;
    for (int index = 0; index < kMeshes; ++index) {
        const SdfPath path("/World/b/many" + std::to_string(index));
        entries.push_back({ path, HdPrimTypeTokens->mesh, someData() });
        budget.hidden.insert(path);
    }
    scene->AddPrims(entries);
    filter->setBudgetBound(true);
    recorder.reset();

    filter->applyBudget(budget);

    EXPECT_EQ(std::size_t(kMeshes), recorder.invisible.size());
    EXPECT_EQ(std::size_t(kMeshes), filter->getBudgetHiddenCount());
    recorder.reset();

    filter->applyBudget(budget);

    EXPECT_TRUE(recorder.empty());
    EXPECT_EQ(0u, recorder.addedEntries);

    budget.hidden.erase(SdfPath("/World/b/many7"));
    budget.hidden.insert(SdfPath("/World/c"));
    filter->applyBudget(budget);

    EXPECT_EQ((PathSet { "/World/b/many7" }), recorder.shows);
    EXPECT_EQ((PathSet { "/World/c" }), recorder.invisible);
    EXPECT_TRUE(recorder.dirtied.empty());
    EXPECT_TRUE(recorder.removed.empty());
    recorder.reset();

    filter->applyBudget(budget);

    EXPECT_TRUE(recorder.empty());
}

TEST_F(SceneDrawFilterTest, AResultTurnsDemotedCulledAndFractionedOutInstancesOff)
{
    SceneViewBudget::Result result;
    result.valid = true;
    result.demoted.insert(SdfPath("/World/c"));
    result.culled.insert(SdfPath("/World/b/m3"));
    SceneViewBudget::InstancerResult& record = result.instancers[SdfPath("/World/pi")];
    record.demoted = { false, true, false, false, false };
    record.culled = { false, false, true, false, false };
    record.kept = { true, true, true, false, true };

    const SceneDrawFilter::Budget budget = SceneDrawFilter::budgetFrom(result, std::vector<SceneViewBudget::Unit>());

    EXPECT_EQ(2u, budget.hidden.size());
    EXPECT_EQ(1u, budget.hidden.count(SdfPath("/World/c")));
    EXPECT_EQ(1u, budget.hidden.count(SdfPath("/World/b/m3")));
    ASSERT_EQ(1u, budget.instances.count(SdfPath("/World/pi")));
    EXPECT_EQ((std::vector<bool> { false, true, true, true, false }), budget.instances.at(SdfPath("/World/pi")));
    EXPECT_TRUE(SceneDrawFilter::budgetFrom(SceneViewBudget::Result(), std::vector<SceneViewBudget::Unit>()).empty());
}

TEST_F(SceneDrawFilterTest, AResultOfManyInstancersTurnsOffEachOnesInstancesAlone)
{
    SceneViewBudget::Result result;
    result.valid = true;
    const std::size_t large = 70000;
    SceneViewBudget::InstancerResult& wide = result.instancers[SdfPath("/World/wide")];
    wide.demoted.assign(large, false);
    wide.demoted[3] = true;
    wide.demoted[large - 1] = true;
    SceneViewBudget::InstancerResult& kept = result.instancers[SdfPath("/World/kept")];
    kept.kept.assign(10, true);
    for (int at = 0; at < 50; ++at) {
        SceneViewBudget::InstancerResult& small = result.instancers[SdfPath("/World/s" + std::to_string(at))];
        small.culled.assign(5, false);
        small.culled[std::size_t(at % 5)] = true;
    }

    const SceneDrawFilter::Budget budget = SceneDrawFilter::budgetFrom(result, std::vector<SceneViewBudget::Unit>());

    EXPECT_EQ(51u, budget.instances.size());
    EXPECT_EQ(0u, budget.instances.count(SdfPath("/World/kept")));
    ASSERT_EQ(1u, budget.instances.count(SdfPath("/World/wide")));
    const std::vector<bool>& off = budget.instances.at(SdfPath("/World/wide"));
    ASSERT_EQ(large, off.size());
    EXPECT_EQ(2, std::count(off.begin(), off.end(), true));
    EXPECT_TRUE(off[3]);
    EXPECT_TRUE(off[large - 1]);
    for (int at = 0; at < 50; ++at) {
        std::vector<bool> expected(5, false);
        expected[std::size_t(at % 5)] = true;
        const SdfPath path("/World/s" + std::to_string(at));
        ASSERT_EQ(1u, budget.instances.count(path)) << at;
        EXPECT_EQ(expected, budget.instances.at(path)) << at;
    }
}

TEST_F(SceneDrawFilterTest, AFractionedMeshOmitsItsHashedFacesThroughAnInvisibleSubset)
{
    filter->setBudgetBound(true);
    SceneViewBudget::Result result;
    result.valid = true;
    result.keptFaceFraction[SdfPath("/World/c")] = 0.25;
    const SceneDrawFilter::Budget budget = SceneDrawFilter::budgetFrom(result, { meshUnit("/World/c", 200), meshUnit("/World/b/m3", 50) });
    VtIntArray expected;
    for (int face = 0; face < 200; ++face) {
        if (!SceneViewBudget::keepsFace(SdfPath("/World/c"), std::size_t(face), 0.25)) {
            expected.push_back(face);
        }
    }
    ASSERT_FALSE(expected.empty());
    ASSERT_LT(expected.size(), 200u);
    ASSERT_EQ(1u, budget.invisibleFaces.count(SdfPath("/World/c")));
    EXPECT_EQ(expected, budget.invisibleFaces.at(SdfPath("/World/c")));
    recorder.reset();

    filter->applyBudget(budget);

    const SdfPath child = SdfPath("/World/c").AppendChild(SceneDrawFilter::budgetFacesChildName());
    EXPECT_EQ(expected, filter->getBudgetInvisibleFaces(SdfPath("/World/c")));
    EXPECT_EQ(1u, filter->getBudgetFacedMeshCount());
    const SdfPathVector children = filter->GetChildPrimPaths(SdfPath("/World/c"));
    EXPECT_NE(children.end(), std::find(children.begin(), children.end(), child));
    const HdSceneIndexPrim subset = filter->GetPrim(child);
    EXPECT_EQ(HdPrimTypeTokens->geomSubset, subset.primType);
    EXPECT_FALSE(visible(subset));
    const HdIntArrayDataSourceHandle indices = HdGeomSubsetSchema::GetFromParent(subset.dataSource).GetIndices();
    ASSERT_TRUE(indices != nullptr);
    EXPECT_EQ(expected, indices->GetTypedValue(0.f));
    EXPECT_EQ(1u, recorder.enteredInvisible.count(child.GetString()));
    EXPECT_EQ(1u, recorder.dirtied.count("/World/c"));
    EXPECT_TRUE(drawn("/World/c"));
    recorder.reset();

    filter->clearBudget();

    EXPECT_EQ(1u, recorder.removed.count(child.GetString()));
    EXPECT_EQ(1u, recorder.dirtied.count("/World/c"));
    EXPECT_TRUE(filter->getBudgetInvisibleFaces(SdfPath("/World/c")).empty());
    const SdfPathVector after = filter->GetChildPrimPaths(SdfPath("/World/c"));
    EXPECT_EQ(after.end(), std::find(after.begin(), after.end(), child));
}

TEST_F(SceneDrawFilterTest, HidingAFractionedMeshTakesItsFaceSubsetOutOfHydraWithItAndShowingItBringsItBack)
{
    filter->setBudgetBound(true);
    SceneDrawFilter::Budget budget;
    budget.invisibleFaces[SdfPath("/World/c")] = VtIntArray { 0, 2 };
    filter->applyBudget(budget);
    const SdfPath child = SdfPath("/World/c").AppendChild(SceneDrawFilter::budgetFacesChildName());
    ASSERT_EQ(HdPrimTypeTokens->geomSubset, filter->GetPrim(child).primType);
    recorder.reset();

    filter->applyDelta(states.setState("/World/c", eSceneDrawStateHidden));

    EXPECT_EQ(1u, recorder.leftHydra.count("/World/c"));
    EXPECT_EQ(1u, recorder.leftHydra.count(child.GetString()));
    EXPECT_TRUE(filter->GetPrim(child).primType.IsEmpty());
    EXPECT_EQ(1u, filter->getBudgetFacedMeshCount());
    recorder.reset();

    filter->applyDelta(states.clearAllStates());

    EXPECT_EQ(1u, recorder.shows.count("/World/c"));
    EXPECT_EQ(1u, recorder.enteredInvisible.count(child.GetString()));
    EXPECT_EQ(HdPrimTypeTokens->geomSubset, filter->GetPrim(child).primType);
}

TEST_F(SceneDrawFilterTest, ABudgetAppliedUnderAMeshARuleHidesSendsNoTypedSubsetNorDirtiesTheMesh)
{
    filter->setBudgetBound(true);
    filter->applyDelta(states.setState("/World/c", eSceneDrawStateHidden));
    recorder.reset();
    SceneDrawFilter::Budget budget;
    budget.invisibleFaces[SdfPath("/World/c")] = VtIntArray { 0, 2 };
    const SdfPath child = SdfPath("/World/c").AppendChild(SceneDrawFilter::budgetFacesChildName());

    filter->applyBudget(budget);

    EXPECT_TRUE(recorder.enteredInvisible.empty());
    EXPECT_TRUE(recorder.shows.empty());
    EXPECT_TRUE(recorder.dirtied.empty());
    EXPECT_EQ(1u, recorder.leftHydra.count(child.GetString()));
    EXPECT_TRUE(filter->GetPrim(child).primType.IsEmpty());
    recorder.reset();

    budget.invisibleFaces[SdfPath("/World/c")] = VtIntArray { 1 };
    filter->applyBudget(budget);

    EXPECT_TRUE(recorder.empty());

    filter->applyDelta(states.clearAllStates());

    EXPECT_EQ(1u, recorder.enteredInvisible.count(child.GetString()));
    EXPECT_EQ(VtIntArray { 1 }, filter->getBudgetInvisibleFaces(SdfPath("/World/c")));
    filter->applyDelta(states.setState("/World/c", eSceneDrawStateHidden));
    recorder.reset();

    filter->clearBudget();

    EXPECT_EQ(1u, recorder.removed.count(child.GetString()));
    EXPECT_TRUE(recorder.dirtied.empty());
    EXPECT_EQ(0u, filter->getBudgetFacedMeshCount());
}

TEST_F(SceneDrawFilterTest, AFilterTheBudgetIsNotBoundToIgnoresIt)
{
    addPointInstancer(scene);
    recorder.reset();
    SceneDrawFilter::Budget budget;
    budget.hidden.insert(SdfPath("/World/c"));
    budget.instances[SdfPath("/World/pi")] = { true };
    budget.invisibleFaces[SdfPath("/World/a/m1")] = VtIntArray { 0, 2 };

    filter->applyBudget(budget);

    EXPECT_FALSE(filter->isBudgetBound());
    EXPECT_TRUE(recorder.empty());
    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_TRUE(maskOf(*filter, "/World/pi").empty());
    EXPECT_EQ(0u, filter->getBudgetFacedMeshCount());

    filter->setBudgetBound(true);
    filter->applyBudget(budget);
    filter->setBudgetBound(false);

    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_TRUE(maskOf(*filter, "/World/pi").empty());
    EXPECT_EQ(0u, filter->getBudgetFacedMeshCount());
}

// A chunk of loads lands while a budget solved before it is in place: what it brings in never
// draws whole, but waits for a budget that knows it, which then demotes it or shows it.
TEST_F(SceneDrawFilterTest, ALoadArrivingUnderABudgetIsHeldUntilABudgetThatKnowsIt)
{
    filter->setBudgetBound(true);
    filter->setBudgetHolding(true);
    recorder.reset();

    scene->AddPrims({ { SdfPath("/World/a/loaded"), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath("/World/b/loaded"), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath("/World/a/loadedMat"), HdPrimTypeTokens->material, someData() } });

    EXPECT_FALSE(drawn("/World/a/loaded"));
    EXPECT_FALSE(drawn("/World/b/loaded"));
    EXPECT_EQ((PathSet { "/World/a/loaded", "/World/b/loaded" }), recorder.enteredInvisible);
    EXPECT_EQ(2u, filter->getBudgetHeldCount());
    EXPECT_EQ(kAllGeometry, drawnGeometry());

    filter->stampBudgetHolds(5);
    // A budget for an earlier epoch was solved without them.
    filter->releaseBudgetHolds(4);
    EXPECT_EQ(2u, filter->getBudgetHeldCount());
    EXPECT_FALSE(drawn("/World/a/loaded"));
    recorder.reset();

    SceneDrawFilter::Budget budget;
    budget.hidden.insert(SdfPath("/World/a/loaded"));
    filter->applyBudget(budget);
    filter->releaseBudgetHolds(5);

    EXPECT_EQ(0u, filter->getBudgetHeldCount());
    EXPECT_FALSE(drawn("/World/a/loaded"));
    EXPECT_TRUE(drawn("/World/b/loaded"));
    EXPECT_EQ(PathSet { "/World/b/loaded" }, recorder.shows);
    EXPECT_EQ(1u, filter->getBudgetHiddenCount());
}

TEST_F(SceneDrawFilterTest, AHoldIsStampedOnlyOnceAndALaterArrivalWaitsForItsOwnEpoch)
{
    filter->setBudgetBound(true);
    filter->setBudgetHolding(true);
    scene->AddPrims({ { SdfPath("/World/a/loaded"), HdPrimTypeTokens->mesh, someData() } });
    filter->stampBudgetHolds(3);
    scene->AddPrims({ { SdfPath("/World/b/loaded"), HdPrimTypeTokens->mesh, someData() } });
    filter->stampBudgetHolds(7);

    filter->releaseBudgetHolds(3);

    EXPECT_TRUE(drawn("/World/a/loaded"));
    EXPECT_FALSE(drawn("/World/b/loaded"));
    EXPECT_EQ(1u, filter->getBudgetHeldCount());

    // Unstamped, a hold is released by no epoch short of everything.
    scene->AddPrims({ { SdfPath("/World/a/later"), HdPrimTypeTokens->mesh, someData() } });
    filter->releaseBudgetHolds(7);
    EXPECT_TRUE(drawn("/World/b/loaded"));
    EXPECT_FALSE(drawn("/World/a/later"));
}

TEST_F(SceneDrawFilterTest, APrimTheInputResyncsWithinARenderComesBackAsTheBudgetHadIt)
{
    filter->setBudgetBound(true);
    SceneDrawFilter::Budget budget;
    budget.hidden.insert(SdfPath("/World/c"));
    filter->applyBudget(budget);
    filter->setBudgetHolding(true);
    recorder.reset();

    scene->RemovePrims({ { SdfPath("/World/c") }, { SdfPath("/World/b/m3") } });
    scene->AddPrims({ { SdfPath("/World/c"), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath("/World/b/m3"), HdPrimTypeTokens->mesh, someData() } });
    filter->endRender();

    EXPECT_FALSE(drawn("/World/c"));
    EXPECT_TRUE(drawn("/World/b/m3"));
    EXPECT_EQ(0u, filter->getBudgetHeldCount());
    EXPECT_EQ(1u, filter->getBudgetHiddenCount());
    EXPECT_EQ(0u, recorder.shows.count("/World/c"));

    // Not holding, a demoted prim still comes back demoted.
    filter->setBudgetHolding(false);
    scene->RemovePrims({ { SdfPath("/World/c") } });
    scene->AddPrims({ { SdfPath("/World/c"), HdPrimTypeTokens->mesh, someData() } });
    filter->endRender();
    EXPECT_FALSE(drawn("/World/c"));

    // Gone past the end of a render, it is forgotten: what comes later is new.
    scene->RemovePrims({ { SdfPath("/World/c") } });
    filter->endRender();
    EXPECT_EQ(0u, filter->getBudgetHiddenCount());
    scene->AddPrims({ { SdfPath("/World/c"), HdPrimTypeTokens->mesh, someData() } });
    EXPECT_TRUE(drawn("/World/c"));
}

TEST_F(SceneDrawFilterTest, HoldingOffKeepsWhatIsHeldAndUnbindingShowsIt)
{
    filter->setBudgetBound(true);
    filter->setBudgetHolding(true);
    scene->AddPrims({ { SdfPath("/World/a/loaded"), HdPrimTypeTokens->mesh, someData() } });

    filter->setBudgetHolding(false);
    scene->AddPrims({ { SdfPath("/World/b/loaded"), HdPrimTypeTokens->mesh, someData() } });

    EXPECT_FALSE(drawn("/World/a/loaded"));
    EXPECT_TRUE(drawn("/World/b/loaded"));
    recorder.reset();

    filter->setBudgetBound(false);

    EXPECT_TRUE(drawn("/World/a/loaded"));
    EXPECT_EQ(PathSet { "/World/a/loaded" }, recorder.shows);
    EXPECT_EQ(0u, filter->getBudgetHeldCount());
    // An unbound filter holds nothing.
    filter->setBudgetHolding(true);
    EXPECT_FALSE(filter->isBudgetHolding());
}

// The viewer services the holds every frame. Frames while the budget catches up with a load, or
// with a draw-state change during it, must change nothing in Hydra; the budget that knows the load
// shows what it keeps once, and every frame after sends nothing more.
TEST_F(SceneDrawFilterTest, LoadChunksAndADrawStateChangeUnderABudgetSettleInOnePass)
{
    filter->setBudgetBound(true);
    SceneDrawFilter::Budget first;
    first.hidden.insert(SdfPath("/World/c"));
    filter->applyBudget(first);
    filter->setBudgetHolding(true);
    const unsigned long long firstEpoch = 1;
    unsigned long long epoch = firstEpoch;
    const auto frame = [&](unsigned long long applied) {
        filter->stampBudgetHolds(epoch);
        filter->releaseBudgetHolds(applied);
        filter->endRender();
    };

    std::vector<std::string> loaded;
    for (int chunk = 0; chunk < 4; ++chunk) {
        loaded.push_back("/World/b/load" + std::to_string(chunk));
        scene->AddPrims({ { SdfPath(loaded.back()), HdPrimTypeTokens->mesh, someData() } });
        ++epoch;
        recorder.reset();
        for (int i = 0; i < 3; ++i) {
            frame(firstEpoch);
        }
        EXPECT_TRUE(recorder.empty());
        EXPECT_EQ(std::size_t(chunk + 1), filter->getBudgetHeldCount());
        for (const std::string& path : loaded) {
            EXPECT_FALSE(drawn(path.c_str()));
        }
    }
    PathSet keptDrawn = kAllGeometry;
    keptDrawn.erase("/World/c");
    EXPECT_EQ(keptDrawn, drawnGeometry());

    filter->applyDelta(states.setState("/World/b", eSceneDrawStateHidden));
    frame(firstEpoch);
    filter->applyDelta(states.clearState("/World/b"));
    recorder.reset();
    for (int i = 0; i < 3; ++i) {
        frame(firstEpoch);
    }
    EXPECT_TRUE(recorder.empty());
    EXPECT_EQ(loaded.size(), filter->getBudgetHeldCount());
    EXPECT_TRUE(drawn("/World/b/m3"));
    for (const std::string& path : loaded) {
        EXPECT_FALSE(drawn(path.c_str()));
    }

    SceneDrawFilter::Budget known = first;
    known.hidden.insert(SdfPath(loaded[1]));
    filter->applyBudget(known);
    recorder.reset();
    frame(epoch);

    EXPECT_EQ(0u, filter->getBudgetHeldCount());
    EXPECT_EQ((PathSet { loaded[0], loaded[2], loaded[3] }), recorder.shows);
    EXPECT_FALSE(drawn(loaded[1].c_str()));
    EXPECT_FALSE(drawn("/World/c"));

    recorder.reset();
    for (int i = 0; i < 5; ++i) {
        frame(epoch);
    }
    EXPECT_TRUE(recorder.empty());
    EXPECT_EQ(0u, recorder.addedEntries);

    // A resync of what the load brought, as a later chunk's commit makes, comes back as the budget
    // has it and is not held again.
    scene->RemovePrims({ { SdfPath(loaded[0]) }, { SdfPath(loaded[1]) } });
    scene->AddPrims({ { SdfPath(loaded[0]), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath(loaded[1]), HdPrimTypeTokens->mesh, someData() } });
    frame(epoch);
    EXPECT_EQ(0u, filter->getBudgetHeldCount());
    EXPECT_TRUE(drawn(loaded[0].c_str()));
    EXPECT_FALSE(drawn(loaded[1].c_str()));
    recorder.reset();
    for (int i = 0; i < 5; ++i) {
        frame(epoch);
    }
    EXPECT_TRUE(recorder.empty());
}

namespace {
// The prims announced with their type, in the order they went.
class ShowOrder
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& sender,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            if (!entry.primType.IsEmpty() && visible(sender.GetPrim(entry.primPath))) {
                shown.push_back(entry.primPath.GetString());
            }
        }
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& /*entries*/) override
    {
    }

    void PrimsDirtied(const HdSceneIndexBase& sender,
                      const DirtiedPrimEntries& entries) override
    {
        static const HdDataSourceLocatorSet visibilityOnly { HdVisibilitySchema::GetDefaultLocator() };
        for (const DirtiedPrimEntry& entry : entries) {
            if ((entry.dirtyLocators == visibilityOnly) && visible(sender.GetPrim(entry.primPath))) {
                shown.push_back(entry.primPath.GetString());
            }
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& /*sender*/,
                      const RenamedPrimEntries& /*entries*/) override
    {
    }

    std::vector<std::string> shown;
};

PathSet
toSet(const std::vector<std::string>& paths)
{
    return PathSet(paths.begin(), paths.end());
}

void
revealAll(SceneDrawFilter& filter,
          std::size_t batch)
{
    while (filter.isRevealing()) {
        filter.stepReveal(batch);
    }
}

// What a payload landing at /World/a brings in, as usdImaging resyncs it.
void
addPayload(const HdRetainedSceneIndexRefPtr& scene)
{
    scene->AddPrims({ { SdfPath("/World/a/payload"), TfToken("xform"), someData() },
                      { SdfPath("/World/a/payload/p1"), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath("/World/a/payload/p2"), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath("/World/a/payload/lamp"), HdPrimTypeTokens->sphereLight, someData() } });
}

void
appendInputOrder(const HdSceneIndexBase& scene,
                 const SdfPath& path,
                 std::vector<std::string>* order)
{
    if (kAllGeometry.count(path.GetString()) != 0) {
        order->push_back(path.GetString());
    }
    for (const SdfPath& child : scene.GetChildPrimPaths(path)) {
        appendInputOrder(scene, child, order);
    }
}

// The geometry below root, depth first in the order the input lists children. A retained scene
// index lists them newest first, not in the order they were added.
std::vector<std::string>
inputOrder(const HdSceneIndexBase& scene,
           const char* root)
{
    std::vector<std::string> order;
    appendInputOrder(scene, SdfPath(root), &order);

    return order;
}
} // anon namespace

TEST_F(SceneDrawFilterTest, ARevealGoesDepthFirstInTheInputsOrder)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    ShowOrder order;
    filter->AddObserver(HdSceneIndexObserverPtr(&order));

    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    revealAll(*filter, 1);

    const std::vector<std::string> expected = inputOrder(*scene, "/World");
    EXPECT_EQ(kAllGeometry.size(), expected.size());
    EXPECT_EQ(expected, order.shown);
    filter->RemoveObserver(HdSceneIndexObserverPtr(&order));
}

TEST_F(SceneDrawFilterTest, ARevealOfSeveralRowsFinishesOneBeforeTheNextAndTheLatestChangeComesFirst)
{
    const SceneDrawDelta boxA = states.setState("/World/a", eSceneDrawStateBBox);
    const SceneDrawDelta boxB = states.setState("/World/b", eSceneDrawStateBBox);
    filter->applyDeltas({ &boxA, &boxB });
    ShowOrder order;
    filter->AddObserver(HdSceneIndexObserverPtr(&order));

    const SceneDrawDelta fullA = states.setState("/World/a", eSceneDrawStateFull);
    const SceneDrawDelta fullB = states.setState("/World/b", eSceneDrawStateFull);
    filter->applyDeltas({ &fullA, &fullB }, 1);
    revealAll(*filter, 1);

    const std::vector<std::string> rowA = inputOrder(*scene, "/World/a");
    const std::vector<std::string> rowB = inputOrder(*scene, "/World/b");
    ASSERT_EQ(2u, rowA.size());
    ASSERT_EQ(2u, rowB.size());
    std::vector<std::string> expected = rowA;
    expected.insert(expected.end(), rowB.begin(), rowB.end());
    EXPECT_EQ(expected, order.shown);
    order.shown.clear();

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World/b", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World/b", eSceneDrawStateFull), 1);
    EXPECT_EQ(1u, filter->stepReveal(1));
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull), 1);
    revealAll(*filter, 1);

    expected = { rowB.front() };
    expected.insert(expected.end(), rowA.begin(), rowA.end());
    expected.insert(expected.end(), rowB.begin() + 1, rowB.end());
    EXPECT_EQ(expected, order.shown);
    filter->RemoveObserver(HdSceneIndexObserverPtr(&order));
}

TEST_F(SceneDrawFilterTest, BoxingTheRowOfARevealStopsItWithinOneStep)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    filter->stepReveal(1);
    const PathSet announced = recorder.shows;
    ASSERT_EQ(1u, announced.size());
    recorder.reset();

    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox), 1);

    EXPECT_EQ(announced, recorder.hides);
    EXPECT_EQ(0u, filter->stepReveal(1));
    EXPECT_FALSE(filter->isRevealing());
    EXPECT_TRUE(recorder.shows.empty());
    EXPECT_TRUE(drawnGeometry().empty());
}

TEST_F(SceneDrawFilterTest, BoxingARevealFromHiddenStillBringsBackItsLightsAndNothingElse)
{
    addLights(scene);
    filter->applyDelta(states.setState("/World", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    filter->stepReveal(1);
    recorder.reset();

    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox), 1);
    std::size_t steps = 0;
    while (filter->isRevealing()) {
        filter->stepReveal(1);
        ++steps;
    }

    // One step a light, and one to find nothing is left.
    EXPECT_LE(steps, 5u);
    EXPECT_TRUE(drawnGeometry().empty());
    EXPECT_FALSE(drawn("/World/rig/mesh"));
    for (const char* light : { "/World/rig/key", "/World/rig/key/fill", "/World/rig/dome", "/World/rig/subrig/spot" }) {
        EXPECT_TRUE(drawn(light)) << light;
    }
    for (const std::string& path : recorder.shows) {
        EXPECT_EQ(0u, kAllGeometry.count(path)) << path;
    }
}

TEST_F(SceneDrawFilterTest, OverlappingRevealsAnnounceEachPrimOnceAndFinish)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));
    ShowOrder order;
    filter->AddObserver(HdSceneIndexObserverPtr(&order));

    // A row below a reveal under way, then the reveal's own row again, then a row above both.
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateFull), 1);
    filter->stepReveal(1);
    filter->applyDelta(states.setState("/World/a/deep", eSceneDrawStateFull), 1);
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateLoadAll), 1);
    filter->stepReveal(1);
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    revealAll(*filter, 1);

    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_EQ(kAllGeometry, toSet(order.shown));
    EXPECT_EQ(kAllGeometry.size(), order.shown.size());
    filter->RemoveObserver(HdSceneIndexObserverPtr(&order));
}

TEST_F(SceneDrawFilterTest, ARowChangedAgainDuringItsRevealStillRevealsWhatItHadLeft)
{
    SceneDrawDelta box;
    box.boxed = { "/World/b" };
    SceneDrawDelta show;
    show.drawn = { "/World/b" };
    filter->applyDelta(box);
    filter->applyDelta(show, 1);
    ASSERT_EQ(1u, filter->stepReveal(1));

    // The row's rule is what it was, so only the frontier left there knows what is still to come.
    filter->applyDelta(show, 1);
    revealAll(*filter, 1);

    EXPECT_EQ(kAllGeometry, drawnGeometry());
}

TEST_F(SceneDrawFilterTest, WhatALoadAllBringsInJoinsAReveal)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateLoadAll), 1);
    recorder.reset();

    addPayload(scene);

    EXPECT_TRUE(filter->isRevealing());
    EXPECT_EQ((PathSet { "/World/a/payload/p1", "/World/a/payload/p2" }), recorder.enteredInvisible);
    EXPECT_TRUE(recorder.leftHydra.empty());
    EXPECT_EQ((PathSet { "/World/a/payload", "/World/a/payload/lamp" }), recorder.shows);
    EXPECT_FALSE(drawn("/World/a/payload/p1"));

    scene->AddPrims({ { SdfPath("/World/c2"), HdPrimTypeTokens->mesh, someData() } });
    EXPECT_TRUE(drawn("/World/c2"));

    EXPECT_EQ(1u, filter->stepReveal(1));
    EXPECT_TRUE(drawn("/World/a/payload/p1"));
    EXPECT_FALSE(drawn("/World/a/payload/p2"));
    revealAll(*filter, 1);
    EXPECT_TRUE(drawn("/World/a/payload/p2"));
    EXPECT_EQ(kAllGeometry, drawnGeometry());
}

TEST_F(SceneDrawFilterTest, APrimResyncedWithinARenderComesBackAsHydraHeldIt)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateLoadAll), 1);
    addPayload(scene);
    revealAll(*filter, 1);
    filter->endRender();
    recorder.reset();

    scene->RemovePrims({ SdfPath("/World/a/payload") });
    addPayload(scene);

    EXPECT_FALSE(filter->isRevealing());
    EXPECT_TRUE(drawn("/World/a/payload/p1"));
    EXPECT_TRUE(drawn("/World/a/payload/p2"));
    EXPECT_TRUE(recorder.leftHydra.empty());
    filter->endRender();

    scene->RemovePrims({ SdfPath("/World/a/payload") });
    filter->endRender();
    addPayload(scene);

    EXPECT_TRUE(filter->isRevealing());
    EXPECT_FALSE(drawn("/World/a/payload/p1"));
}

TEST_F(SceneDrawFilterTest, AChangeShownAtOnceLetsLoadsArriveAtOnce)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateLoadAll), 1);
    filter->applyDelta(states.setState("/World/c", eSceneDrawStateBBox));

    addPayload(scene);

    EXPECT_FALSE(filter->isRevealing());
    EXPECT_TRUE(drawn("/World/a/payload/p1"));
    EXPECT_TRUE(drawn("/World/a/payload/p2"));
}

TEST_F(SceneDrawFilterTest, BoxingTheRowOfALoadAllLeavesWhatArrivesBoxed)
{
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateLoadAll), 1);
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox), 1);

    addPayload(scene);
    revealAll(*filter, 1);

    EXPECT_FALSE(drawn("/World/a/payload/p1"));
    EXPECT_FALSE(drawn("/World/a/payload/p2"));
    EXPECT_TRUE(drawn("/World/a/payload/lamp"));
}

// What keeps a reveal's steps cheap in Storm: its prims enter the render index once, at its start,
// and every step after only changes visibility, so the draw batches are not rebuilt step by step.
TEST_F(SceneDrawFilterTest, ARevealBringsItsPrimsInOnceAndThenOnlyChangesVisibility)
{
    CountingRenderDelegate delegate;
    std::unique_ptr<HdRenderIndex> index(HdRenderIndex::New(&delegate, HdDriverVector()));
    ASSERT_TRUE(index != nullptr);
    index->InsertSceneIndex(filter, SdfPath::AbsoluteRootPath());
    const SdfPathVector meshes = { SdfPath("/World/a/m1"), SdfPath("/World/a/deep/m2"), SdfPath("/World/b/m3"), SdfPath("/World/c") };
    filter->applyDelta(states.setState("/World", eSceneDrawStateHidden));
    for (const SdfPath& mesh : meshes) {
        ASSERT_FALSE(index->GetRprim(mesh)) << mesh;
    }
    recorder.reset();
    const unsigned long long insertedBefore = filter->getInsertedSentCount();
    const int destroyedBefore = delegate.rprimsDestroyed;

    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);

    EXPECT_TRUE(filter->isRevealing());
    EXPECT_EQ(kAllGeometry, recorder.enteredInvisible);
    EXPECT_EQ(kAllGeometry.size(), recorder.addedEntries);
    EXPECT_TRUE(recorder.shows.empty());
    EXPECT_TRUE(drawnGeometry().empty());
    EXPECT_EQ(kAllGeometry.size(), filter->getInsertedSentCount() - insertedBefore);
    HdChangeTracker& tracker = index->GetChangeTracker();
    for (const SdfPath& mesh : meshes) {
        ASSERT_TRUE(index->GetRprim(mesh)) << mesh;
        EXPECT_FALSE(index->GetSceneDelegateForRprim(mesh)->GetVisible(mesh)) << mesh;
        tracker.MarkRprimClean(mesh);
    }
    const unsigned indexVersion = tracker.GetRprimIndexVersion();
    const unsigned visibilityChanges = tracker.GetVisibilityChangeCount();
    const unsigned long long shownBefore = filter->getShownSentCount();
    recorder.reset();

    std::size_t steps = 0;
    while (filter->isRevealing()) {
        filter->stepReveal(1);
        ++steps;
    }

    EXPECT_LE(kAllGeometry.size(), steps);
    EXPECT_EQ(indexVersion, tracker.GetRprimIndexVersion());
    EXPECT_NE(visibilityChanges, tracker.GetVisibilityChangeCount());
    EXPECT_EQ(0u, recorder.addedEntries);
    EXPECT_EQ(kAllGeometry, recorder.shows);
    EXPECT_EQ(kAllGeometry.size(), filter->getShownSentCount() - shownBefore);
    EXPECT_EQ(kAllGeometry.size(), filter->getInsertedSentCount() - insertedBefore);
    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_EQ(0u, filter->getHeldInvisibleCount());
    for (const SdfPath& mesh : meshes) {
        EXPECT_NE(0u, tracker.GetRprimDirtyBits(mesh) & HdChangeTracker::DirtyVisibility) << mesh;
        EXPECT_TRUE(index->GetSceneDelegateForRprim(mesh)->GetVisible(mesh)) << mesh;
    }
    EXPECT_EQ(destroyedBefore, delegate.rprimsDestroyed);
}

TEST_F(SceneDrawFilterTest, BoxingARevealMidwayKeepsWhatItBroughtInInvisible)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    filter->stepReveal(2);
    const PathSet announced = recorder.shows;
    ASSERT_EQ(2u, announced.size());
    recorder.reset();

    filter->applyDelta(states.setState("/World", eSceneDrawStateBBox));

    EXPECT_FALSE(filter->isRevealing());
    EXPECT_EQ(announced, recorder.invisible);
    EXPECT_TRUE(recorder.leftHydra.empty());
    EXPECT_EQ(0u, recorder.addedEntries);
    EXPECT_TRUE(drawnGeometry().empty());
    EXPECT_EQ(kAllGeometry.size(), filter->getHeldInvisibleCount());
}

TEST_F(SceneDrawFilterTest, HidingARevealMidwayTakesEverythingItBroughtInOut)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    filter->stepReveal(2);
    recorder.reset();

    filter->applyDelta(states.setState("/World", eSceneDrawStateHidden));

    EXPECT_FALSE(filter->isRevealing());
    EXPECT_EQ(kAllGeometry, recorder.leftHydra);
    EXPECT_TRUE(drawnGeometry().empty());
    EXPECT_EQ(0u, filter->getHeldInvisibleCount());
}

TEST_F(SceneDrawFilterTest, HidingARowDuringARevealTakesOnlyItOutAndTheRevealFinishes)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    filter->stepReveal(1);
    recorder.reset();

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateHidden), 1);

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2" }), recorder.leftHydra);
    revealAll(*filter, 1);

    EXPECT_EQ((PathSet { "/World/b/m3", "/World/b/ball", "/World/inst", "/World/c" }), drawnGeometry());
    EXPECT_TRUE(recorder.enteredInvisible.empty());
    EXPECT_EQ(0u, filter->getHeldInvisibleCount());
}

TEST_F(SceneDrawFilterTest, ARowBoxedAndClearedDuringARevealIsShownWithoutEnteringHydraAgain)
{
    filter->applyDelta(states.setState("/World", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 1);
    filter->stepReveal(1);
    recorder.reset();

    filter->applyDelta(states.setState("/World/b", eSceneDrawStateBBox), 1);
    filter->applyDelta(states.clearState("/World/b"), 1);
    revealAll(*filter, 1);

    EXPECT_EQ(0u, recorder.addedEntries);
    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_EQ(0u, filter->getHeldInvisibleCount());
}

TEST_F(SceneDrawFilterTest, AStepStopsAtItsDeadline)
{
    const std::size_t wide = 3000;
    HdRetainedSceneIndex::AddedPrimEntries entries { { SdfPath("/Wide"), TfToken("xform"), someData() } };
    for (std::size_t i = 0; i < wide; ++i) {
        entries.push_back({ SdfPath("/Wide/m" + std::to_string(i)), HdPrimTypeTokens->mesh, someData() });
    }
    scene->AddPrims(entries);
    filter->applyDelta(states.setState("/Wide", eSceneDrawStateBBox));
    filter->applyDelta(states.setState("/Wide", eSceneDrawStateFull), 1);

    const std::size_t shown = filter->stepReveal(wide, SceneDrawFilter::Clock::now() - std::chrono::seconds(1));

    EXPECT_TRUE(filter->wasStepCut());
    EXPECT_LT(shown, wide);
    EXPECT_TRUE(filter->isRevealing());

    EXPECT_EQ(wide - shown, filter->stepReveal(wide));
    EXPECT_FALSE(filter->wasStepCut());
    EXPECT_FALSE(filter->isRevealing());
}

TEST_F(SceneDrawFilterTest, ADeepSceneIsIndexedAndRevealedWithoutRecursing)
{
    std::string path = "/Deep";
    for (int i = 0; i < 3000; ++i) {
        path += "/x";
    }
    const std::string leaf = path + "/m";
    scene->AddPrims({ { SdfPath(leaf), HdPrimTypeTokens->mesh, someData() } });
    filter->applyDelta(states.setState("/Deep", eSceneDrawStateBBox));
    ASSERT_FALSE(drawn(leaf.c_str()));

    filter->applyDelta(states.setState("/Deep", eSceneDrawStateFull), 1);
    revealAll(*filter, 1);

    EXPECT_TRUE(drawn(leaf.c_str()));
    scene->RemovePrims({ SdfPath("/Deep") });
    EXPECT_FALSE(filter->isRevealing());
}

namespace {
// Feeds the pacer frames costing fixedMs plus perPrimMs a prim, and returns the batches it chose.
std::vector<std::size_t>
pace(SceneRevealPacer& pacer,
     double fixedMs,
     double perPrimMs,
     int frames)
{
    std::vector<std::size_t> batches;
    for (int i = 0; i < frames; ++i) {
        const std::size_t batch = pacer.nextBatch();
        batches.push_back(batch);
        pacer.observe(batch, fixedMs + perPrimMs * double(batch));
    }
    batches.push_back(pacer.nextBatch());

    return batches;
}
} // anon namespace

TEST(SceneRevealPacerTest, BatchesFillTheTargetFrame)
{
    SceneRevealPacer pacer(33., 1024);
    pace(pacer, 0., 0.01, 30);

    EXPECT_NEAR(3300., double(pacer.nextBatch()), 33.);
}

TEST(SceneRevealPacerTest, ThePrimsGetWhatTheFixedPartLeavesOfTheTarget)
{
    SceneRevealPacer pacer(33., 1024);
    pace(pacer, 10., 0.001, 30);

    EXPECT_NEAR(23000., double(pacer.nextBatch()), 230.);
    EXPECT_NEAR(10., pacer.getFixedMs(), 0.1);
    EXPECT_NEAR(0.001, pacer.getPerPrimMs(), 1e-5);
}

TEST(SceneRevealPacerTest, AFixedPartBeyondTheTargetTakesABatchWhosePrimWorkIsAtMostTheFixedPart)
{
    SceneRevealPacer pacer(33., 1024);
    const double fixedMs = 50.;
    const double perPrimMs = 0.01;
    const std::vector<std::size_t> batches = pace(pacer, fixedMs, perPrimMs, 30);

    EXPECT_NEAR(5000., double(batches.back()), 50.);
    EXPECT_NEAR(fixedMs, pacer.getFixedMs(), 0.5);
    for (std::size_t i = 8; i < batches.size(); ++i) {
        EXPECT_LE(perPrimMs * double(batches[i]), 1.01 * fixedMs) << "frame " << i;
        EXPECT_LE(fixedMs + perPrimMs * double(batches[i]), 2.02 * fixedMs) << "frame " << i;
    }
}

TEST(SceneRevealPacerTest, AFasterMachineTakesLargerBatches)
{
    SceneRevealPacer modest(33., 1024);
    SceneRevealPacer manyCore(33., 1024);
    pace(modest, 5., 0.02, 30);
    pace(manyCore, 5., 0.002, 30);

    EXPECT_GT(manyCore.nextBatch(), 5 * modest.nextBatch());
}

TEST(SceneRevealPacerTest, AFixedPartManyTimesTheTargetKeepsAFillShortAtAboutTwiceTheFixedPart)
{
    SceneRevealPacer pacer(33., 1024);
    const double fixedMs = 600.;
    const double perPrimMs = 0.0006;
    const std::vector<std::size_t> batches = pace(pacer, fixedMs, perPrimMs, 30);

    EXPECT_NEAR(1000000., double(batches.back()), 10000.);
    EXPECT_NEAR(fixedMs, pacer.getFixedMs(), 1.);
    for (std::size_t i = 16; i < batches.size(); ++i) {
        EXPECT_LE(fixedMs + perPrimMs * double(batches[i]), 2.02 * fixedMs) << "frame " << i;
    }
}

// A fill whose frames cost a part per prim admitted and a fixed part per prim Hydra already holds.
TEST(SceneRevealPacerTest, AFillsBatchStaysBoundedAsItsFixedPartGrowsWithThePrimsHydraHolds)
{
    const double targetMs = 33.;
    const double perPrimMs = 0.01;
    const double fixedPerHeldMs = 0.0001;
    SceneRevealPacer pacer(targetMs, 1024);
    std::size_t held = 0;
    bool fixedFilled = false;
    int frames = 0;
    for (; held < 400000; ++frames) {
        ASSERT_LT(frames, 100000);
        const std::size_t batch = pacer.nextBatch();
        ASSERT_GE(batch, 1u);
        const double fixedMs = fixedPerHeldMs * double(held + batch);
        const double primMs = perPrimMs * double(batch);
        // The first frames double and halve the batch to tell the two parts apart.
        if (frames >= 3) {
            if (fixedMs + perPrimMs * double(SceneRevealPacer::kMinBatch) <= targetMs) {
                EXPECT_LE(fixedMs + primMs, 1.05 * targetMs) << "frame " << frames << " batch " << batch;
            } else if (fixedMs >= targetMs) {
                fixedFilled = true;
                EXPECT_LE(primMs, 1.05 * fixedMs + 1.) << "frame " << frames << " batch " << batch;
                EXPECT_LE(fixedMs + primMs, 2.1 * fixedMs + 1.) << "frame " << frames << " batch " << batch;
            }
        }
        pacer.observe(batch, fixedMs + primMs);
        held += batch;
    }
    EXPECT_TRUE(fixedFilled);
    EXPECT_LT(frames, 1000);
    EXPECT_NEAR(perPrimMs, pacer.getPerPrimMs(), 0.1 * perPrimMs);
}

TEST(SceneRevealPacerTest, ASlowFirstFrameHalvesTheBatch)
{
    SceneRevealPacer pacer(33., 1024);
    pacer.observe(1024, 10000.);

    EXPECT_EQ(512u, pacer.nextBatch());
    pacer.observe(0, 50.);
    EXPECT_EQ(512u, pacer.nextBatch());
    for (int i = 0; i < 20; ++i) {
        pacer.observe(pacer.nextBatch(), 10000.);
    }
    EXPECT_GE(pacer.nextBatch(), 1u);
}

namespace {
SceneDrawFilter::Order
rowsOf(const std::vector<const char*>& paths)
{
    std::vector<SdfPath> rows;
    for (const char* path : paths) {
        rows.push_back(SdfPath(path));
    }

    return std::make_shared<const std::vector<SdfPath>>(std::move(rows));
}

void
addPrims(const HdRetainedSceneIndexRefPtr& scene,
         const std::vector<std::pair<const char*, TfToken>>& prims)
{
    HdRetainedSceneIndex::AddedPrimEntries entries;
    for (const auto& prim : prims) {
        entries.push_back({ SdfPath(prim.first), prim.second, someData() });
    }
    scene->AddPrims(entries);
}
} // anon namespace

TEST_F(SceneDrawFilterTest, AdmittingKeepsGeometryOutOfHydraUntilAdmittedInTheOrderGiven)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());

    EXPECT_TRUE(recorder.empty());
    EXPECT_TRUE(drawnGeometry().empty());
    EXPECT_TRUE(filter->GetPrim(SdfPath("/World/c")).primType.IsEmpty());
    EXPECT_EQ(HdPrimTypeTokens->material, filter->GetPrim(SdfPath("/World/a/Looks/mat")).primType);
    EXPECT_EQ(HdPrimTypeTokens->camera, filter->GetPrim(SdfPath("/World/cam")).primType);
    EXPECT_EQ(kAllGeometry.size(), filter->pendingCount());
    EXPECT_TRUE(filter->isFilling());
    EXPECT_TRUE(filter->hasPendingAt(SdfPath("/World/b")));

    const SceneDrawFilter::Order rows = rowsOf({ "/World/c", "/World/b", "/World/a" });
    EXPECT_EQ(1u, filter->admit(rows, 1));
    EXPECT_EQ((PathSet { "/World/c" }), drawnGeometry());
    EXPECT_EQ((PathSet { "/World/c" }), recorder.shows);
    EXPECT_EQ(1u, recorder.addedEntries);
    recorder.reset();

    EXPECT_EQ(2u, filter->admit(rows, 2));
    EXPECT_EQ((PathSet { "/World/b/m3", "/World/b/ball" }), recorder.shows);
    EXPECT_EQ(2u, recorder.addedEntries);
    EXPECT_FALSE(filter->hasPendingAt(SdfPath("/World/b")));
    recorder.reset();

    EXPECT_EQ(1u, filter->admit(rows, 1));
    EXPECT_EQ(1u, recorder.addedEntries);
    EXPECT_EQ(1u, filter->admit(rows, 1));
    EXPECT_FALSE(filter->hasPendingAt(SdfPath("/World/a")));
    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/deep/m2", "/World/b/m3", "/World/b/ball", "/World/c" }), drawnGeometry());
    EXPECT_EQ(5u, filter->admittedCount());
    EXPECT_EQ(1u, filter->pendingCount());

    // Past the order, what is left comes in the input's order.
    EXPECT_EQ(1u, filter->admit(rows, 10));
    EXPECT_EQ(kAllGeometry, drawnGeometry());
    EXPECT_FALSE(filter->isFilling());
    EXPECT_EQ(kAllGeometry.size(), filter->admittedCount());
    recorder.reset();
    EXPECT_EQ(0u, filter->admit(rows, 10));
    EXPECT_TRUE(recorder.empty());
}

TEST_F(SceneDrawFilterTest, EachAdmissionAnnouncesAtMostItsBatch)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());

    std::size_t admitted = 0;
    for (int i = 0; filter->isFilling() && (i < 10); ++i) {
        recorder.reset();
        const std::size_t batch = filter->admit(SceneDrawFilter::Order(), 4);
        EXPECT_LE(batch, 4u);
        EXPECT_EQ(batch, recorder.addedEntries);
        admitted += batch;
    }
    EXPECT_EQ(kAllGeometry.size(), admitted);
    EXPECT_EQ(kAllGeometry, drawnGeometry());
}

TEST_F(SceneDrawFilterTest, AFixedFillBatchAdmitsExactlyThatManyEachPass)
{
    std::vector<std::string> paths;
    std::vector<std::pair<const char*, TfToken>> city = { { "/World/city", TfToken("xform") } };
    for (int i = 0; i < 34; ++i) {
        paths.push_back("/World/city/m" + std::to_string(i));
    }
    for (const std::string& path : paths) {
        city.push_back({ path.c_str(), HdPrimTypeTokens->mesh });
    }
    addPrims(scene, city);
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    const std::size_t total = filter->pendingCount();
    ASSERT_EQ(kAllGeometry.size() + paths.size(), total);
    const std::size_t batch = 8;

    std::size_t passes = 0;
    while (filter->isFilling() && (passes < 100)) {
        const std::size_t pending = filter->pendingCount();
        recorder.reset();
        const std::size_t admitted = filter->admit(SceneDrawFilter::Order(), batch);
        ++passes;
        EXPECT_EQ((std::min)(batch, pending), admitted) << "pass " << passes;
        EXPECT_EQ(admitted, recorder.addedEntries) << "pass " << passes;
    }
    EXPECT_EQ((total + batch - 1) / batch, passes);
    EXPECT_EQ(total, filter->admittedCount());
}

TEST_F(SceneDrawFilterTest, DirtiesOfWaitingPrimsAreDropped)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    filter->admit(rowsOf({ "/World/a/m1" }), 1);
    recorder.reset();
    const HdDataSourceLocatorSet all { HdDataSourceLocator::EmptyLocator() };

    scene->DirtyPrims({ { SdfPath("/World/a/m1"), all }, { SdfPath("/World/a/Looks/mat"), all }, { SdfPath("/World/b/m3"), all } });

    EXPECT_EQ((PathSet { "/World/a/m1", "/World/a/Looks/mat" }), recorder.dirtied);
}

TEST_F(SceneDrawFilterTest, WhatALoadBringsInWaitsToBeAdmittedAndItsLightsComeAtOnce)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    filter->admit(SceneDrawFilter::Order(), 100);
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateLoadAll), 1);
    recorder.reset();

    addPayload(scene);

    EXPECT_FALSE(filter->isRevealing());
    EXPECT_EQ((PathSet { "/World/a/payload/p1", "/World/a/payload/p2" }), recorder.leftHydra);
    EXPECT_EQ((PathSet { "/World/a/payload", "/World/a/payload/lamp" }), recorder.shows);
    EXPECT_EQ(2u, filter->pendingCount());
    EXPECT_EQ(0u, filter->admittedCount());

    EXPECT_EQ(1u, filter->admit(rowsOf({ "/World/a/payload" }), 1));
    EXPECT_NE(drawn("/World/a/payload/p1"), drawn("/World/a/payload/p2"));
    EXPECT_EQ(1u, filter->admit(rowsOf({ "/World/a/payload" }), 1));
    EXPECT_TRUE(drawn("/World/a/payload/p1"));
    EXPECT_TRUE(drawn("/World/a/payload/p2"));
    EXPECT_FALSE(filter->isFilling());
}

TEST_F(SceneDrawFilterTest, WhatHydraHoldsFollowsTheRulesAtOnceAndWhatItLacksWaitsAgain)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    filter->admit(rowsOf({ "/World/c" }), 1);

    filter->applyDelta(states.setState("/World/c", eSceneDrawStateBBox));
    EXPECT_FALSE(drawn("/World/c"));
    filter->applyDelta(states.setState("/World/b", eSceneDrawStateBBox));
    EXPECT_EQ(3u, filter->pendingCount());
    EXPECT_FALSE(filter->hasPendingAt(SdfPath("/World/b")));
    recorder.reset();

    filter->applyDelta(states.clearAllStates());

    EXPECT_EQ((PathSet { "/World/c" }), recorder.shows);
    EXPECT_TRUE(recorder.enteredInvisible.empty());
    EXPECT_EQ((PathSet { "/World/c" }), drawnGeometry());
    EXPECT_EQ(5u, filter->pendingCount());
}

TEST_F(SceneDrawFilterTest, APrimResyncedWhileAdmittingComesBackAsHydraHeldIt)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    filter->admit(SceneDrawFilter::Order(), 100);
    filter->endRender();
    recorder.reset();
    const std::vector<std::pair<const char*, TfToken>> b = { { "/World/b", TfToken("xform") }, { "/World/b/m3", HdPrimTypeTokens->mesh }, { "/World/b/ball", HdPrimTypeTokens->sphere } };

    scene->RemovePrims({ SdfPath("/World/b") });
    addPrims(scene, b);

    EXPECT_TRUE(drawn("/World/b/m3"));
    EXPECT_TRUE(drawn("/World/b/ball"));
    EXPECT_TRUE(recorder.leftHydra.empty());
    EXPECT_FALSE(filter->isFilling());
    filter->endRender();

    scene->RemovePrims({ SdfPath("/World/b") });
    filter->endRender();
    addPrims(scene, b);

    EXPECT_FALSE(drawn("/World/b/m3"));
    EXPECT_EQ(2u, filter->pendingCount());
}

TEST_F(SceneDrawFilterTest, AnInstancerComesInWithItsPrototypesAndItsMaskGrowsAsItsInstancesAreAdmitted)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    filter->admit(SceneDrawFilter::Order(), 100);
    addInstances(scene);
    const char* const prototype = "/UsdNiPropagatedPrototypes/Bindings/__Prototype_1/UsdNiInstancer/UsdNiPrototype/m";

    EXPECT_TRUE(filter->GetPrim(SdfPath(kNativeInstancer)).primType.IsEmpty());
    EXPECT_FALSE(drawn(prototype));
    EXPECT_EQ(5u, filter->pendingCount());
    EXPECT_TRUE(filter->hasPendingAt(SdfPath("/World/a")));
    recorder.reset();

    const SceneDrawFilter::Order rows = rowsOf({ "/World/b/i3", "/World/a/i1" });
    EXPECT_EQ(2u, filter->admit(rows, 1));
    EXPECT_EQ(HdPrimTypeTokens->instancer, filter->GetPrim(SdfPath(kNativeInstancer)).primType);
    EXPECT_TRUE(drawn(prototype));
    EXPECT_EQ((std::vector<bool> { false, false, true }), maskOf(*filter, kNativeInstancer));
    EXPECT_FALSE(filter->hasPendingAt(SdfPath("/World/b")));
    recorder.reset();

    // Instances count a prim a batch of kInstancesPerPrim, so the rest come in one call.
    filter->admit(rows, 1);
    EXPECT_TRUE(maskOf(*filter, kNativeInstancer).empty());
    EXPECT_EQ(1u, recorder.dirtied.count(kNativeInstancer));
    EXPECT_FALSE(filter->isFilling());
    EXPECT_EQ(5u, filter->admittedCount());
}

TEST_F(SceneDrawFilterTest, AManyInstancesInstancerUnmasksABatchOfInstancesACall)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    filter->admit(SceneDrawFilter::Order(), 100);
    const std::size_t count = 3 * SceneDrawFilter::kInstancesPerPrim;
    std::vector<std::string> locations;
    for (std::size_t i = 0; i < count; ++i) {
        locations.push_back("/World/many/i" + std::to_string(i));
    }
    scene->AddPrims({ { SdfPath("/World/many"), TfToken("xform"), someData() } });
    scene->AddPrims({ { SdfPath(kNativeInstancer), HdPrimTypeTokens->instancer, instancerData(locations) } });
    const auto shownInstances = [this, count]() {
        const std::vector<bool> mask = maskOf(*filter, kNativeInstancer);

        return mask.empty() ? count : std::size_t(std::count(mask.begin(), mask.end(), true));
    };

    EXPECT_EQ(1u, filter->admit(SceneDrawFilter::Order(), 1));
    EXPECT_EQ(HdPrimTypeTokens->instancer, filter->GetPrim(SdfPath(kNativeInstancer)).primType);
    EXPECT_EQ(0u, shownInstances());
    for (std::size_t batch = 1; batch <= 3; ++batch) {
        EXPECT_EQ(1u, filter->admit(SceneDrawFilter::Order(), 1));
        EXPECT_EQ(batch * SceneDrawFilter::kInstancesPerPrim, shownInstances());
    }
    EXPECT_FALSE(filter->isFilling());
}

TEST_F(SceneDrawFilterTest, AnInstancerResyncedWhileAdmittingKeepsEveryInstanceAdmitted)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    filter->admit(SceneDrawFilter::Order(), 100);
    const std::size_t count = 1000;
    std::vector<std::string> locations;
    for (std::size_t i = 0; i < count; ++i) {
        locations.push_back("/World/many/i" + std::to_string(i));
    }
    scene->AddPrims({ { SdfPath("/World/many"), TfToken("xform"), someData() } });
    scene->AddPrims({ { SdfPath(kNativeInstancer), HdPrimTypeTokens->instancer, instancerData(locations) } });
    for (std::size_t pass = 0; filter->isFilling() && (pass < count); ++pass) {
        filter->admit(SceneDrawFilter::Order(), 1);
    }
    ASSERT_FALSE(filter->isFilling());
    ASSERT_TRUE(maskOf(*filter, kNativeInstancer).empty());
    filter->endRender();
    recorder.reset();

    scene->RemovePrims({ SdfPath(kNativeInstancer) });
    scene->AddPrims({ { SdfPath(kNativeInstancer), HdPrimTypeTokens->instancer, instancerData(locations) } });

    EXPECT_EQ(HdPrimTypeTokens->instancer, filter->GetPrim(SdfPath(kNativeInstancer)).primType);
    EXPECT_TRUE(maskOf(*filter, kNativeInstancer).empty());
    EXPECT_EQ(0u, filter->pendingCount());
    EXPECT_FALSE(filter->isFilling());
    filter->endRender();

    // Taken away in one render and added in the next, its instances wait to be admitted again.
    scene->RemovePrims({ SdfPath(kNativeInstancer) });
    filter->endRender();
    scene->AddPrims({ { SdfPath(kNativeInstancer), HdPrimTypeTokens->instancer, instancerData(locations) } });

    EXPECT_TRUE(filter->isFilling());
}

TEST_F(SceneDrawFilterTest, AnInstanceTheRulesHideWaitsForNothingAndTurningAdmittingOffLetsEverythingIn)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    addInstances(scene);

    // Four rprims, the instancer and its prototype, and the instance below /World/b.
    filter->applyDelta(states.setState("/World/a", eSceneDrawStateBBox));
    EXPECT_EQ(7u, filter->pendingCount());

    filter->setAdmitting(false);
    EXPECT_FALSE(filter->isFilling());
    EXPECT_EQ((PathSet { "/World/b/m3", "/World/b/ball", "/World/inst", "/World/c" }), drawnGeometry());
    EXPECT_EQ((std::vector<bool> { false, false, true }), maskOf(*filter, kNativeInstancer));
}

TEST_F(SceneDrawFilterTest, WhileAdmittingOnlyAdmitLetsGeometryInWhateverTheLoadsAndRulesDo)
{
    const std::size_t paced = static_cast<std::size_t>(-1);
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    filter->setAdmitting(true);
    EXPECT_EQ(kAllGeometry.size(), filter->pendingCount());

    filter->applyDelta(states.setState("/World/a", eSceneDrawStateLoadAll), paced);
    filter->applyDelta(states.setState("/World/b", eSceneDrawStateLoadAll), 1);
    filter->applyDelta(states.setState("/World/c", eSceneDrawStateLoadAll), 0);
    addPayload(scene);
    filter->applyDelta(states.setState("/World", eSceneDrawStateFull), 0);
    filter->replaceRules(SceneDrawFilter::Rules());
    filter->setAdmitting(true);

    EXPECT_TRUE(drawnGeometry().empty());
    EXPECT_FALSE(drawn("/World/a/payload/p1"));
    EXPECT_FALSE(drawn("/World/a/payload/p2"));
    EXPECT_TRUE(recorder.enteredInvisible.empty());
    EXPECT_FALSE(filter->isRevealing());
    EXPECT_EQ(kAllGeometry.size() + 2, filter->pendingCount());
    EXPECT_EQ(0u, filter->admittedCount());

    EXPECT_EQ(1u, filter->admit(SceneDrawFilter::Order(), 1));
    EXPECT_EQ(kAllGeometry.size() + 1, filter->pendingCount());
}

namespace {
// Each path's adds in the order they came, by type, and the locators each path was dirtied on.
class AddCounter
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            adds[entry.primPath.GetString()].push_back(entry.primType);
        }
        entriesAdded += entries.size();
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& /*entries*/) override
    {
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            dirtied[entry.primPath.GetString()].insert(entry.dirtyLocators);
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& sender,
                      const RenamedPrimEntries& entries) override
    {
        ConvertPrimsRenamedToRemovedAndAdded(sender, entries, this);
    }

    std::size_t addsOf(const std::string& path) const
    {
        const auto found = adds.find(path);

        return (found == adds.end()) ? 0 : found->second.size();
    }

    std::map<std::string, std::vector<TfToken>> adds;
    std::map<std::string, HdDataSourceLocatorSet> dirtied;
    std::size_t entriesAdded = 0;
};

const HdDataSourceLocatorSet&
maskLocator()
{
    static const HdDataSourceLocatorSet locator { HdInstancerTopologySchema::GetDefaultLocator().Append(HdInstancerTopologySchemaTokens->mask) };

    return locator;
}
} // anon namespace

TEST_F(SceneDrawFilterTest, AFillAddsEachPrimOnceAndItsInstancesOnlyChangeTheMask)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    AddCounter counter;
    filter->AddObserver(HdSceneIndexObserverPtr(&counter));
    const std::size_t count = 3 * SceneDrawFilter::kInstancesPerPrim;
    std::vector<std::string> locations;
    for (std::size_t i = 0; i < count; ++i) {
        locations.push_back("/World/many/i" + std::to_string(i));
    }
    scene->AddPrims({ { SdfPath("/World/many"), TfToken("xform"), someData() } });
    scene->AddPrims({ { SdfPath(kNativeInstancer), HdPrimTypeTokens->instancer, instancerData(locations) } });
    // The instancer arrives waiting, so Hydra first holds it untyped.
    EXPECT_EQ((std::vector<TfToken> { TfToken() }), counter.adds[kNativeInstancer]);
    const std::size_t placeholders = counter.entriesAdded;
    counter.adds.clear();
    counter.entriesAdded = 0;

    std::size_t batches = 0;
    for (; filter->isFilling() && (batches < 100); ++batches) {
        const std::size_t before = counter.entriesAdded;
        filter->admit(SceneDrawFilter::Order(), 1);
        EXPECT_LE(counter.entriesAdded - before, 1u);
    }

    EXPECT_FALSE(filter->isFilling());
    EXPECT_GT(batches, kAllGeometry.size() + 1);
    PathSet geometry = kAllGeometry;
    geometry.insert(kNativeInstancer);
    EXPECT_EQ(geometry.size(), counter.entriesAdded);
    for (const std::string& path : geometry) {
        ASSERT_EQ(1u, counter.addsOf(path)) << path;
        EXPECT_FALSE(counter.adds[path].front().IsEmpty()) << path;
    }
    EXPECT_EQ(geometry.size(), counter.adds.size());
    EXPECT_EQ(maskLocator(), counter.dirtied[kNativeInstancer]);
    EXPECT_TRUE(maskOf(*filter, kNativeInstancer).empty());
    EXPECT_EQ(2u, placeholders);
}

TEST_F(SceneDrawFilterTest, AdmittingAManyInstancesRowDoesNotWalkWhatItAdmittedAgain)
{
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    filter->admit(SceneDrawFilter::Order(), 100);
    const std::size_t count = 4 * SceneDrawFilter::kInstancesPerPrim;
    std::vector<std::string> locations;
    for (std::size_t i = 0; i < count; ++i) {
        locations.push_back("/World/many/i" + std::to_string(i));
    }
    scene->AddPrims({ { SdfPath("/World/many"), TfToken("xform"), someData() } });
    scene->AddPrims({ { SdfPath(kNativeInstancer), HdPrimTypeTokens->instancer, instancerData(locations) } });
    const SceneDrawFilter::Order rows = rowsOf({ "/World/many" });
    const auto shownInstances = [this, count]() {
        const std::vector<bool> mask = maskOf(*filter, kNativeInstancer);

        return mask.empty() ? count : std::size_t(std::count(mask.begin(), mask.end(), true));
    };

    EXPECT_TRUE(filter->hasPendingAt(SdfPath("/World/many")));
    std::size_t shown = 0;
    while (filter->hasPendingAt(SdfPath("/World/many"))) {
        filter->admit(rows, 1);
        ASSERT_GT(shownInstances(), shown);
        shown = shownInstances();
        // Asked about other rows in between, as the viewer does for its stand-ins.
        filter->hasPendingAt(SdfPath("/World"));
        filter->hasPendingAt(SdfPath("/World/many/i0"));
    }
    EXPECT_EQ(count, shownInstances());
    EXPECT_FALSE(filter->isFilling());

    // Seeding makes every instance wait again, behind where the scans stopped as much as ahead.
    filter->seedRules(SceneDrawFilter::Rules());
    EXPECT_TRUE(filter->hasPendingAt(SdfPath("/World/many")));
    EXPECT_TRUE(filter->hasPendingAt(SdfPath("/World/many/i0")));
    for (int i = 0; filter->hasPendingAt(SdfPath("/World/many")) && (i < 100); ++i) {
        filter->admit(rows, 1);
    }
    EXPECT_FALSE(filter->hasPendingAt(SdfPath("/World/many")));
    EXPECT_EQ(count, shownInstances());
}

namespace {
HdContainerDataSourceHandle
boundTo(const char* material)
{
    const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder().SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(SdfPath(material))).Build();

    return HdRetainedContainerDataSource::New(HdMaterialBindingsSchema::GetSchemaToken(), HdRetainedContainerDataSource::New(HdMaterialBindingsSchemaTokens->allPurpose, binding));
}
} // anon namespace

// Storm prunes a material no drawn prim binds, and adds it back once for each prim of the notice
// that binds it; the dedupe ahead of its dependency forwarding makes that one add.
TEST(StormAddedPrimDedupeTest, AMaterialAPrimBatchBindsAddsOnceThroughStormsPruningOfUnboundMaterials)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    const char* const material = "/World/Looks/mat";
    scene->AddPrims({ { SdfPath("/World"), TfToken("xform"), someData() },
                      { SdfPath("/World/Looks"), TfToken("scope"), someData() },
                      { SdfPath(material), HdPrimTypeTokens->material, someData() },
                      { SdfPath("/World/g"), TfToken("xform"), someData() } });
    const std::size_t meshes = 8;
    for (std::size_t i = 0; i < meshes; ++i) {
        scene->AddPrims({ { SdfPath("/World/g/m" + std::to_string(i)), HdPrimTypeTokens->mesh, boundTo(material) } });
    }
    TfRefPtr<SceneDrawFilter> filter = SceneDrawFilter::New(scene);
    filter->setAdmitting(true);
    filter->seedRules(SceneDrawFilter::Rules());
    const HdContainerDataSourceHandle args = HdRetainedContainerDataSource::New(
        HdsiUnboundMaterialPruningSceneIndexTokens->materialBindingPurposes,
        HdRetainedTypedSampledDataSource<VtArray<TfToken>>::New(VtArray<TfToken> { HdMaterialBindingsSchemaTokens->allPurpose }));
    const HdSceneIndexBaseRefPtr pruning = HdsiUnboundMaterialPruningSceneIndex::New(filter, args);
    const HdSceneIndexBaseRefPtr dedupe = StormAddedPrimDedupe::New(pruning);
    AddCounter fromPruning;
    AddCounter fromDedupe;
    pruning->AddObserver(HdSceneIndexObserverPtr(&fromPruning));
    dedupe->AddObserver(HdSceneIndexObserverPtr(&fromDedupe));
    EXPECT_TRUE(dedupe->GetPrim(SdfPath(material)).primType.IsEmpty());

    EXPECT_EQ(meshes, filter->admit(SceneDrawFilter::Order(), meshes));

    EXPECT_GE(fromPruning.addsOf(material), 1u);
    EXPECT_EQ((std::vector<TfToken> { HdPrimTypeTokens->material }), fromDedupe.adds[material]);
    EXPECT_EQ(HdPrimTypeTokens->material, dedupe->GetPrim(SdfPath(material)).primType);
    for (std::size_t i = 0; i < meshes; ++i) {
        EXPECT_EQ(1u, fromDedupe.addsOf("/World/g/m" + std::to_string(i)));
    }
    EXPECT_EQ(meshes + 1, fromDedupe.entriesAdded);
    EXPECT_FALSE(filter->isFilling());

    // Later prims bound to it leave the material alone.
    scene->AddPrims({ { SdfPath("/World/g/late"), HdPrimTypeTokens->mesh, boundTo(material) } });
    filter->admit(SceneDrawFilter::Order(), 1);
    EXPECT_EQ(1u, fromDedupe.addsOf(material));
}

namespace {
const char* const kOwnInstancer = "/UsdNiPropagatedPrototypes/Bindings/__Prototype_2/UsdNiInstancer";
const char* const kOwnMain = "/UsdNiPropagatedPrototypes/Bindings/__Prototype_2/UsdNiInstancer/UsdNiPrototype/geometry/main";
const char* const kOwnXg = "/UsdNiPropagatedPrototypes/Bindings/__Prototype_2/UsdNiInstancer/UsdNiPrototype/geometry/xg";
const char* const kOwnLeaf = "/UsdNiPropagatedPrototypes/Bindings/__Prototype_2/UsdNiInstancer/UsdNiPrototype/geometry/xg/proto/leaf";
const char* const kSharedInstancer = "/UsdNiPropagatedPrototypes/Bindings/__Prototype_3/UsdNiInstancer";
const char* const kSharedMesh = "/UsdNiPropagatedPrototypes/Bindings/__Prototype_3/UsdNiInstancer/UsdNiPrototype/m";

HdContainerDataSourceHandle
prototypedInstancerData(const std::vector<std::string>& locations,
                        const std::string& prototype)
{
    VtArray<SdfPath> paths;
    for (const std::string& location : locations) {
        paths.push_back(SdfPath(location));
    }
    HdInstancerTopologySchema::Builder builder;
    builder.SetInstanceLocations(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(paths));
    builder.SetPrototypes(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(VtArray<SdfPath> { SdfPath(prototype) }));

    return HdRetainedContainerDataSource::New(HdInstancerTopologySchema::GetSchemaToken(), builder.Build());
}

// Native instances as usdImaging propagates them, each instancer naming its one prototype root:
// /World/a/i1 alone draws kOwnInstancer's prototype, whose geometry holds a mesh and a point
// instancer, and /World/b/s1 and /World/b/s2 share kSharedInstancer's. In one notice, with the
// prototypes' prims ahead of their instancers, as a payload's load may bring them.
void
addPrototypedInstances(const HdRetainedSceneIndexRefPtr& scene)
{
    const TfToken xform("xform");
    const std::string own = std::string(kOwnInstancer) + "/UsdNiPrototype";
    const std::string shared = std::string(kSharedInstancer) + "/UsdNiPrototype";
    HdRetainedSceneIndex::AddedPrimEntries entries;
    const auto add = [&entries](const std::string& path, const TfToken& type, const HdContainerDataSourceHandle& data) {
        entries.push_back({ SdfPath(path), type, data });
    };
    add("/World/a/i1", TfToken(), someData());
    add("/World/b/s1", TfToken(), someData());
    add("/World/b/s2", TfToken(), someData());
    add("/UsdNiPropagatedPrototypes", TfToken(), someData());
    add("/UsdNiPropagatedPrototypes/Bindings", TfToken(), someData());
    add(own, xform, someData());
    add(own + "/geometry", xform, someData());
    add(kOwnMain, HdPrimTypeTokens->mesh, someData());
    add(kOwnXg, HdPrimTypeTokens->instancer, someData());
    add(std::string(kOwnXg) + "/proto", xform, someData());
    add(kOwnLeaf, HdPrimTypeTokens->mesh, someData());
    add(shared, xform, someData());
    add(kSharedMesh, HdPrimTypeTokens->mesh, someData());
    add(kOwnInstancer, HdPrimTypeTokens->instancer, prototypedInstancerData({ "/World/a/i1" }, own));
    add(kSharedInstancer, HdPrimTypeTokens->instancer, prototypedInstancerData({ "/World/b/s1", "/World/b/s2" }, shared));
    scene->AddPrims(entries);
}

bool
drawnIn(const HdSceneIndexBase& index,
        const SdfPath& path)
{
    const HdSceneIndexPrim prim = index.GetPrim(path);

    return !prim.primType.IsEmpty() && visible(prim);
}
} // anon namespace

TEST_F(SceneDrawFilterTest, AHiddenRowInsideANativeInstanceHidesWhatItsPrototypeDrawsThere)
{
    addPrototypedInstances(scene);
    ASSERT_TRUE(drawn(kOwnLeaf));
    recorder.reset();

    filter->applyDelta(states.setState("/World/a/i1/geometry/xg", eSceneDrawStateHidden));

    EXPECT_TRUE(filter->GetPrim(SdfPath(kOwnXg)).primType.IsEmpty());
    EXPECT_TRUE(filter->GetPrim(SdfPath(kOwnLeaf)).primType.IsEmpty());
    EXPECT_EQ(1u, recorder.leftHydra.count(kOwnLeaf));
    EXPECT_TRUE(drawn(kOwnMain));
    EXPECT_TRUE(drawn(kSharedMesh));
    EXPECT_TRUE(maskOf(*filter, kOwnInstancer).empty());
    EXPECT_EQ(1u, filter->getRules().count(SdfPath("/World/a/i1/geometry/xg")));

    filter->applyDelta(states.setState("/World/a/i1/geometry/xg", eSceneDrawStateFull));

    EXPECT_TRUE(drawn(kOwnLeaf));
    EXPECT_EQ(HdPrimTypeTokens->instancer, filter->GetPrim(SdfPath(kOwnXg)).primType);
    EXPECT_TRUE(drawn(kOwnMain));
}

TEST_F(SceneDrawFilterTest, ARowInsideANativeInstanceSetBeforeItLoadsGovernsItsPrototypeOnArrival)
{
    filter->applyDelta(states.setState("/World/a/i1/geometry/xg", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World/a/i1/geometry/main", eSceneDrawStateBBox));
    recorder.reset();

    addPrototypedInstances(scene);

    EXPECT_TRUE(filter->GetPrim(SdfPath(kOwnLeaf)).primType.IsEmpty());
    EXPECT_EQ(0u, recorder.shows.count(kOwnLeaf));
    EXPECT_FALSE(drawn(kOwnMain));
    EXPECT_EQ(0u, recorder.shows.count(kOwnMain));
    EXPECT_TRUE(drawn(kSharedMesh));

    filter->applyDelta(states.clearAllStates());

    EXPECT_TRUE(drawn(kOwnLeaf));
    EXPECT_TRUE(drawn(kOwnMain));
}

TEST_F(SceneDrawFilterTest, AFullRowBelowABoxedNativeInstanceDrawsOnlyThatPartOfIt)
{
    addPrototypedInstances(scene);

    filter->applyDelta(states.setState("/World/a/i1", eSceneDrawStateBBox));

    EXPECT_EQ((std::vector<bool> { false }), maskOf(*filter, kOwnInstancer));

    filter->applyDelta(states.setState("/World/a/i1/geometry/main", eSceneDrawStateFull));

    EXPECT_TRUE(maskOf(*filter, kOwnInstancer).empty());
    EXPECT_TRUE(drawn(kOwnMain));
    EXPECT_FALSE(drawn(kOwnLeaf));
    EXPECT_FALSE(drawn(kOwnXg));
}

TEST_F(SceneDrawFilterTest, RowsOnInstancesOfASharedPrototypeThatDisagreeDrawTheLeast)
{
    addPrototypedInstances(scene);

    filter->applyDelta(states.setState("/World/b/s1/m", eSceneDrawStateHidden));

    EXPECT_TRUE(filter->GetPrim(SdfPath(kSharedMesh)).primType.IsEmpty());
    EXPECT_TRUE(maskOf(*filter, kSharedInstancer).empty());
    EXPECT_TRUE(drawn(kOwnMain));

    filter->applyDelta(states.setState("/World/b/s2/m", eSceneDrawStateFull));

    EXPECT_TRUE(filter->GetPrim(SdfPath(kSharedMesh)).primType.IsEmpty());

    filter->applyDelta(states.clearState("/World/b/s1/m"));

    EXPECT_TRUE(drawn(kSharedMesh));

    filter->applyDelta(states.setState("/World/b/s1", eSceneDrawStateHidden));
    filter->applyDelta(states.setState("/World/b/s2/m", eSceneDrawStateBBox));

    // The instance turned off draws nothing, so the other's row alone decides.
    EXPECT_EQ((std::vector<bool> { false, true }), maskOf(*filter, kSharedInstancer));
    EXPECT_FALSE(drawn(kSharedMesh));
    EXPECT_EQ(HdPrimTypeTokens->mesh, filter->GetPrim(SdfPath(kSharedMesh)).primType);
}

TEST_F(SceneDrawFilterTest, TheBudgetHidesAPrimOfAnUnsharedNativeInstanceAndMasksAnInstanceOfASharedOne)
{
    addPrototypedInstances(scene);
    filter->setBudgetBound(true);
    SceneDrawFilter::Budget budget;
    budget.hidden.insert(SdfPath("/World/a/i1/geometry/main"));
    budget.hidden.insert(SdfPath("/World/b/s2/m"));
    budget.instances[SdfPath("/World/a/i1/geometry/xg")] = { false, true };

    filter->applyBudget(budget);

    EXPECT_FALSE(drawn(kOwnMain));
    EXPECT_EQ(HdPrimTypeTokens->mesh, filter->GetPrim(SdfPath(kOwnMain)).primType);
    EXPECT_TRUE(drawn(kOwnLeaf));
    EXPECT_TRUE(maskOf(*filter, kOwnInstancer).empty());
    EXPECT_EQ((std::vector<bool> { true, false }), maskOf(*filter, kOwnXg));
    EXPECT_EQ((std::vector<bool> { true, false }), maskOf(*filter, kSharedInstancer));
    EXPECT_TRUE(drawn(kSharedMesh));
    EXPECT_EQ(1u, filter->getBudgetHiddenCount());

    filter->clearBudget();

    EXPECT_TRUE(drawn(kOwnMain));
    EXPECT_TRUE(maskOf(*filter, kOwnXg).empty());
    EXPECT_TRUE(maskOf(*filter, kSharedInstancer).empty());
}

namespace {
HdContainerDataSourceHandle
quadsData(int faces)
{
    VtIntArray counts(std::size_t(faces), 4);
    VtIntArray indices(std::size_t(faces) * 4, 0);
    HdMeshSchema::Builder mesh;
    mesh.SetTopology(HdMeshTopologySchema::Builder()
                         .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(counts))
                         .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(indices))
                         .Build());

    return HdOverlayContainerDataSource::OverlayedContainerDataSources(
        someData(), HdRetainedContainerDataSource::New(HdMeshSchema::GetSchemaToken(), mesh.Build()));
}

void
resyncOwnPrototype(const HdRetainedSceneIndexRefPtr& scene,
                   int mainFaces)
{
    const TfToken xform("xform");
    const std::string own = std::string(kOwnInstancer) + "/UsdNiPrototype";
    scene->RemovePrims({ { SdfPath(own) }, { SdfPath(kSharedMesh) } });
    scene->AddPrims({ { SdfPath(own), xform, someData() },
                      { SdfPath(own + "/geometry"), xform, someData() },
                      { SdfPath(kOwnMain), HdPrimTypeTokens->mesh, quadsData(mainFaces) },
                      { SdfPath(kOwnXg), HdPrimTypeTokens->instancer, someData() },
                      { SdfPath(std::string(kOwnXg) + "/proto"), xform, someData() },
                      { SdfPath(kOwnLeaf), HdPrimTypeTokens->mesh, someData() },
                      { SdfPath(kSharedMesh), HdPrimTypeTokens->mesh, someData() } });
}
} // anon namespace

// A prototype the input resyncs, as a draw-state change upstream or a load elsewhere on the stage
// makes it, is not a load of its own: holding, it comes back as the budget had it, never held.
TEST_F(SceneDrawFilterTest, APrototypeResyncedWhileHoldingComesBackAsTheBudgetHadIt)
{
    addPrototypedInstances(scene);
    scene->AddPrims({ { SdfPath(kOwnMain), HdPrimTypeTokens->mesh, quadsData(4) } });
    filter->setBudgetBound(true);
    SceneDrawFilter::Budget budget;
    budget.invisibleFaces[SdfPath(kOwnMain)] = VtIntArray { 1, 3 };
    budget.hidden.insert(SdfPath(kSharedMesh));
    filter->applyBudget(budget);
    filter->setBudgetHolding(true);
    recorder.reset();

    resyncOwnPrototype(scene, 4);
    filter->endRender();

    const SdfPath child = SdfPath(kOwnMain).AppendChild(SceneDrawFilter::budgetFacesChildName());
    EXPECT_EQ(0u, filter->getBudgetHeldCount());
    EXPECT_TRUE(drawn(kOwnMain));
    EXPECT_TRUE(drawn(kOwnLeaf));
    EXPECT_FALSE(drawn(kSharedMesh));
    EXPECT_EQ(1u, filter->getBudgetHiddenCount());
    EXPECT_EQ((VtIntArray { 1, 3 }), filter->getBudgetInvisibleFaces(SdfPath(kOwnMain)));
    EXPECT_EQ(1u, recorder.enteredInvisible.count(child.GetString()));
    const SdfPathVector children = filter->GetChildPrimPaths(SdfPath(kOwnMain));
    EXPECT_NE(children.end(), std::find(children.begin(), children.end(), child));
    EXPECT_EQ(HdPrimTypeTokens->geomSubset, filter->GetPrim(child).primType);

    // Back with fewer faces than the budget hid, it comes back whole.
    resyncOwnPrototype(scene, 2);
    filter->endRender();

    EXPECT_EQ(0u, filter->getBudgetHeldCount());
    EXPECT_TRUE(drawn(kOwnMain));
    EXPECT_EQ(0u, filter->getBudgetFacedMeshCount());
    const SdfPathVector whole = filter->GetChildPrimPaths(SdfPath(kOwnMain));
    EXPECT_EQ(whole.end(), std::find(whole.begin(), whole.end(), child));

    filter->clearBudget();
    EXPECT_TRUE(drawn(kSharedMesh));

    filter->setBudgetHolding(false);
    filter->setBudgetBound(false);
    resyncOwnPrototype(scene, 4);
    filter->endRender();

    EXPECT_EQ(0u, filter->getBudgetHeldCount());
    EXPECT_TRUE(drawn(kOwnMain));
    EXPECT_TRUE(drawn(kOwnLeaf));
    EXPECT_TRUE(drawn(kSharedMesh));
}

namespace {
// /World/root/a alone instances </Own>; /World/root/b and /World/root/c share </Shared>.
const char* const kInstancedLayer = R"(#usda 1.0
class Xform "Own"
{
    def Xform "geometry"
    {
        def Mesh "main"
        {
            int[] faceVertexCounts = [4]
            int[] faceVertexIndices = [0, 1, 2, 3]
            point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]
        }

        def PointInstancer "xg"
        {
            point3f[] positions = [(0, 0, 0), (2, 0, 0)]
            int[] protoIndices = [0, 0]
            rel prototypes = </Own/geometry/xg/leaf>

            def Mesh "leaf"
            {
                int[] faceVertexCounts = [3]
                int[] faceVertexIndices = [0, 1, 2]
                point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]
            }
        }
    }
}

class Xform "Shared"
{
    def Mesh "m"
    {
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]
    }
}

def Xform "World"
{
    def Xform "root"
    {
        def Xform "a" (
            instanceable = true
            prepend references = </Own>
        )
        {
        }

        def Xform "b" (
            instanceable = true
            prepend references = </Shared>
        )
        {
        }

        def Xform "c" (
            instanceable = true
            prepend references = </Shared>
        )
        {
            double3 xformOp:translate = (5, 0, 0)
            uniform token[] xformOpOrder = ["xformOp:translate"]
        }
    }
}
)";

// The prototype root of the instancer that names location among its instances.
SdfPath
prototypeDrawing(const HdSceneIndexBase& index,
                 const SdfPath& location)
{
    SdfPathVector stack { SdfPath::AbsoluteRootPath() };
    while (!stack.empty()) {
        const SdfPath path = stack.back();
        stack.pop_back();
        const HdSceneIndexPrim prim = index.GetPrim(path);
        if (prim.primType == HdPrimTypeTokens->instancer) {
            const HdInstancerTopologySchema topology = HdInstancerTopologySchema::GetFromParent(prim.dataSource);
            const HdPathArrayDataSourceHandle locations = topology.GetInstanceLocations();
            const HdPathArrayDataSourceHandle prototypes = topology.GetPrototypes();
            if (locations && prototypes) {
                const VtArray<SdfPath> named = locations->GetTypedValue(0.f);
                const VtArray<SdfPath> roots = prototypes->GetTypedValue(0.f);
                if ((roots.size() == 1) && (std::find(named.cbegin(), named.cend(), location) != named.cend())) {
                    return roots[0];
                }
            }
        }
        const SdfPathVector children = index.GetChildPrimPaths(path);
        stack.insert(stack.end(), children.begin(), children.end());
    }

    return SdfPath();
}
} // anon namespace

TEST_F(SceneDrawFilterTest, RowsInsideUsdNativeInstancesGovernWhatTheirPrototypesDraw)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    ASSERT_TRUE(stage->GetRootLayer()->ImportFromString(kInstancedLayer));
    const UsdImagingSceneIndices indices = UsdImagingCreateSceneIndices(UsdImagingCreateSceneIndicesInfo());
    const TfRefPtr<SceneDrawFilter> usdFilter = SceneDrawFilter::New(indices.finalSceneIndex);
    indices.stageSceneIndex->SetStage(stage);
    indices.stageSceneIndex->ApplyPendingUpdates();

    const SdfPath own = prototypeDrawing(*usdFilter, SdfPath("/World/root/a"));
    const SdfPath shared = prototypeDrawing(*usdFilter, SdfPath("/World/root/b"));
    ASSERT_FALSE(own.IsEmpty());
    ASSERT_FALSE(shared.IsEmpty());
    EXPECT_NE(own, shared);
    EXPECT_EQ(shared, prototypeDrawing(*usdFilter, SdfPath("/World/root/c")));
    const SdfPath main = own.AppendPath(SdfPath("geometry/main"));
    const SdfPath xg = own.AppendPath(SdfPath("geometry/xg"));
    const SdfPath sharedMesh = shared.AppendChild(TfToken("m"));
    ASSERT_TRUE(drawnIn(*usdFilter, main));
    ASSERT_EQ(HdPrimTypeTokens->instancer, usdFilter->GetPrim(xg).primType);
    ASSERT_TRUE(drawnIn(*usdFilter, sharedMesh));

    SceneDrawStates usdStates;
    usdFilter->applyDelta(usdStates.setState("/World/root/a/geometry/xg", eSceneDrawStateHidden));

    EXPECT_TRUE(usdFilter->GetPrim(xg).primType.IsEmpty());
    EXPECT_TRUE(drawnIn(*usdFilter, main));
    EXPECT_TRUE(drawnIn(*usdFilter, sharedMesh));

    usdFilter->applyDelta(usdStates.setState("/World/root/a/geometry/main", eSceneDrawStateBBox));

    EXPECT_FALSE(drawnIn(*usdFilter, main));

    usdFilter->applyDelta(usdStates.setState("/World/root/c/m", eSceneDrawStateHidden));

    EXPECT_FALSE(drawnIn(*usdFilter, sharedMesh));

    usdFilter->applyDelta(usdStates.clearAllStates());

    EXPECT_EQ(HdPrimTypeTokens->instancer, usdFilter->GetPrim(xg).primType);
    EXPECT_TRUE(drawnIn(*usdFilter, main));
    EXPECT_TRUE(drawnIn(*usdFilter, sharedMesh));
}

TEST(SceneDrawFilterRules, TheChangedRulesAreThoseGainedLostOrChangedInPathOrder)
{
    SceneDrawFilter::Rules before;
    before[SdfPath("/World/a")] = SceneDrawFilter::eRuleHide;
    before[SdfPath("/World/b")] = SceneDrawFilter::eRulePassThrough;
    before[SdfPath("/World/c")] = SceneDrawFilter::eRuleShow;
    SceneDrawFilter::Rules after;
    after[SdfPath("/World/a")] = SceneDrawFilter::eRuleHide;
    after[SdfPath("/World/b")] = SceneDrawFilter::eRuleHidden;
    after[SdfPath("/World/b/x")] = SceneDrawFilter::eRuleShow;
    after[SdfPath("/World/d")] = SceneDrawFilter::eRuleHide;

    const std::vector<SdfPath> changed = SceneDrawFilter::changedRules(before, after);
    const std::vector<SdfPath> expected { SdfPath("/World/b"), SdfPath("/World/b/x"), SdfPath("/World/c"), SdfPath("/World/d") };
    EXPECT_EQ(changed, expected);
    EXPECT_TRUE(SceneDrawFilter::changedRules(after, after).empty());
    EXPECT_EQ(SceneDrawFilter::changedRules(SceneDrawFilter::Rules(), after).size(), after.size());
    EXPECT_EQ(SceneDrawFilter::changedRules(before, SceneDrawFilter::Rules()).size(), before.size());
}

TEST(SceneDrawFilterRules, AChangeReachesAllOfItsOwnPathAndBelowAndOnlyPartOfWhatLiesAboveIt)
{
    const std::vector<SdfPath> changed { SdfPath("/World/a/x"), SdfPath("/World/c") };

    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(changed, SdfPath("/World/a/x")), SceneDrawFilter::eRuleReachAll);
    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(changed, SdfPath("/World/a/x/deep")), SceneDrawFilter::eRuleReachAll);
    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(changed, SdfPath("/World/a")), SceneDrawFilter::eRuleReachBelow);
    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(changed, SdfPath("/World")), SceneDrawFilter::eRuleReachBelow);
    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(changed, SdfPath("/World/a/y")), SceneDrawFilter::eRuleReachNone);
    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(changed, SdfPath("/World/b")), SceneDrawFilter::eRuleReachNone);
    // A sibling whose name starts with a changed one's lies outside it.
    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(changed, SdfPath("/World/c2")), SceneDrawFilter::eRuleReachNone);
    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(changed, SdfPath("/World/a/x2")), SceneDrawFilter::eRuleReachNone);
    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(std::vector<SdfPath>(), SdfPath("/World")), SceneDrawFilter::eRuleReachNone);

    const std::vector<SdfPath> root { SdfPath::AbsoluteRootPath() };
    EXPECT_EQ(SceneDrawFilter::ruleChangeReach(root, SdfPath("/World/b")), SceneDrawFilter::eRuleReachAll);
}

namespace {
// Each notice entry in the order it came, with the locators of each dirtied one.
class NoticeLog
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            added.push_back(entry.primPath.GetString());
        }
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& entries) override
    {
        for (const RemovedPrimEntry& entry : entries) {
            removed.push_back(entry.primPath.GetString());
        }
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            dirtied.emplace_back(entry.primPath.GetString(), entry.dirtyLocators);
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

    bool empty() const { return added.empty() && removed.empty() && dirtied.empty(); }

    // The locators the entries for path dirtied, together.
    HdDataSourceLocatorSet dirtiedAt(const std::string& path) const
    {
        HdDataSourceLocatorSet locators;
        for (const auto& entry : dirtied) {
            if (entry.first == path) {
                locators.insert(entry.second);
            }
        }

        return locators;
    }

    std::vector<std::string> added;
    std::vector<std::string> removed;
    std::vector<std::pair<std::string, HdDataSourceLocatorSet>> dirtied;
};

HdContainerDataSourceHandle
bindingsTo(const char* material)
{
    const HdDataSourceBaseHandle binding = HdMaterialBindingSchema::Builder().SetPath(HdRetainedTypedSampledDataSource<SdfPath>::New(SdfPath(material))).Build();
    const TfToken purposes[] = { HdMaterialBindingsSchemaTokens->allPurpose, HdTokens->preview };
    const HdDataSourceBaseHandle bindings[] = { binding, binding };

    return HdMaterialBindingsSchema::BuildRetained(2, purposes, bindings);
}

// Red and indexed: an override has to mask the indices along with the value.
HdContainerDataSourceHandle
boundMeshData(const char* material)
{
    const HdDataSourceBaseHandle displayColor = HdPrimvarSchema::Builder()
                                                    .SetIndexedPrimvarValue(HdRetainedTypedSampledDataSource<VtVec3fArray>::New(VtVec3fArray { GfVec3f(1.f, 0.f, 0.f) }))
                                                    .SetIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(VtIntArray { 0, 0, 0, 0 }))
                                                    .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex))
                                                    .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->color))
                                                    .Build();

    return HdRetainedContainerDataSource::New(TfToken("marker"), HdRetainedTypedSampledDataSource<int>::New(1),
                                              HdPrimvarsSchema::GetSchemaToken(), HdRetainedContainerDataSource::New(HdTokens->displayColor, displayColor),
                                              HdMaterialBindingsSchema::GetSchemaToken(), bindingsTo(material));
}

HdContainerDataSourceHandle
boundSubsetData(const char* material)
{
    return HdRetainedContainerDataSource::New(
        HdGeomSubsetSchema::GetSchemaToken(),
        HdGeomSubsetSchema::Builder()
            .SetType(HdGeomSubsetSchema::BuildTypeDataSource(HdGeomSubsetSchemaTokens->typeFaceSet))
            .SetIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(VtIntArray { 0 }))
            .Build(),
        HdMaterialBindingsSchema::GetSchemaToken(), bindingsTo(material));
}

// Equal at every locator, compared by value.
bool
sameData(const HdDataSourceBaseHandle& a,
         const HdDataSourceBaseHandle& b,
         const std::string& at,
         std::string* where)
{
    *where = at;
    if (!a || !b) {
        return !a && !b;
    }
    if (const HdContainerDataSourceHandle containerA = HdContainerDataSource::Cast(a)) {
        const HdContainerDataSourceHandle containerB = HdContainerDataSource::Cast(b);
        if (!containerB) {
            return false;
        }
        TfTokenVector namesA = containerA->GetNames();
        TfTokenVector namesB = containerB->GetNames();
        std::sort(namesA.begin(), namesA.end());
        std::sort(namesB.begin(), namesB.end());
        if (namesA != namesB) {
            return false;
        }
        for (const TfToken& name : namesA) {
            if (!sameData(containerA->Get(name), containerB->Get(name), at + "/" + name.GetString(), where)) {
                return false;
            }
        }

        return true;
    }
    if (const HdVectorDataSourceHandle vectorA = HdVectorDataSource::Cast(a)) {
        const HdVectorDataSourceHandle vectorB = HdVectorDataSource::Cast(b);
        if (!vectorB || (vectorA->GetNumElements() != vectorB->GetNumElements())) {
            return false;
        }
        for (std::size_t i = 0; i < vectorA->GetNumElements(); ++i) {
            if (!sameData(vectorA->GetElement(i), vectorB->GetElement(i), at + "[" + std::to_string(i) + "]", where)) {
                return false;
            }
        }

        return true;
    }
    if (const HdSampledDataSourceHandle sampledA = HdSampledDataSource::Cast(a)) {
        const HdSampledDataSourceHandle sampledB = HdSampledDataSource::Cast(b);

        return sampledB && (sampledA->GetValue(0.f) == sampledB->GetValue(0.f));
    }

    return a.get() == b.get();
}

SdfPath
boundMaterial(const HdContainerDataSourceHandle& data)
{
    const HdPathDataSourceHandle path = HdMaterialBindingsSchema::GetFromParent(data).GetMaterialBinding().GetPath();

    return path ? path->GetTypedValue(0.f) : SdfPath();
}

HdDataSourceBaseHandle
dataAt(const HdContainerDataSourceHandle& data,
       const std::vector<TfToken>& names)
{
    return HdContainerDataSource::Get(data, HdDataSourceLocator(names.size(), names.data()));
}

TfToken
tokenAt(const HdContainerDataSourceHandle& data,
        const std::vector<TfToken>& names)
{
    const HdSampledDataSourceHandle sampled = HdSampledDataSource::Cast(dataAt(data, names));
    if (!sampled) {
        return TfToken();
    }
    const VtValue value = sampled->GetValue(0.f);

    return value.IsHolding<TfToken>() ? value.UncheckedGet<TfToken>() : TfToken();
}

const VtVec3fArray kGreenBlue { GfVec3f(0.f, 1.f, 0.f), GfVec3f(0.f, 0.f, 1.f), GfVec3f(0.f, 0.f, 1.f), GfVec3f(0.f, 1.f, 0.f) };

// /Over
//   Looks/red, Looks/blue (materials)
//   mesh (mesh bound to red), mesh/faces (geomSubset bound to blue)
//   other (mesh bound to red)
class SceneDisplayOverrideTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        scene = HdRetainedSceneIndex::New();
        scene->AddPrims({ { SdfPath("/Over"), TfToken("xform"), someData() },
                          { SdfPath("/Over/Looks"), TfToken("scope"), someData() },
                          { SdfPath("/Over/Looks/red"), HdPrimTypeTokens->material, someData() },
                          { SdfPath("/Over/Looks/blue"), HdPrimTypeTokens->material, someData() },
                          { mesh, HdPrimTypeTokens->mesh, boundMeshData("/Over/Looks/red") },
                          { subset, HdPrimTypeTokens->geomSubset, boundSubsetData("/Over/Looks/blue") },
                          { other, HdPrimTypeTokens->mesh, boundMeshData("/Over/Looks/red") } });
        filter = SceneDrawFilter::New(scene);
        filter->AddObserver(HdSceneIndexObserverPtr(&log));
    }

    static SceneDisplayOverrides greenBlue()
    {
        SceneDisplayOverrides overrides;
        overrides[SdfPath("/Over/mesh")] = SceneDisplayOverride { kGreenBlue, HdPrimvarSchemaTokens->vertex };

        return overrides;
    }

    bool listsOverrideRoot() const
    {
        const SdfPathVector children = filter->GetChildPrimPaths(SdfPath::AbsoluteRootPath());

        return std::find(children.begin(), children.end(), SceneDisplayOverride::getRootPath()) != children.end();
    }

    const SdfPath mesh { "/Over/mesh" };
    const SdfPath subset { "/Over/mesh/faces" };
    const SdfPath other { "/Over/other" };
    HdRetainedSceneIndexRefPtr scene;
    TfRefPtr<SceneDrawFilter> filter;
    NoticeLog log;
    SceneDrawStates states;
};
} // anon namespace

TEST_F(SceneDisplayOverrideTest, AnOverrideRecoloursTheGprimAndBindsItAndItsSubsetToThePrivateMaterial)
{
    EXPECT_FALSE(listsOverrideRoot());
    EXPECT_TRUE(filter->GetPrim(SceneDisplayOverride::getMaterialPath()).primType.IsEmpty());

    filter->applyDisplayOverrides(greenBlue());

    const HdSceneIndexPrim prim = filter->GetPrim(mesh);
    EXPECT_EQ(HdPrimTypeTokens->mesh, prim.primType);
    const HdPrimvarSchema displayColor = HdPrimvarsSchema::GetFromParent(prim.dataSource).GetPrimvar(HdTokens->displayColor);
    const HdSampledDataSourceHandle value = displayColor.GetPrimvarValue();
    ASSERT_TRUE(value != nullptr);
    ASSERT_TRUE(value->GetValue(0.f).IsHolding<VtVec3fArray>());
    EXPECT_EQ(kGreenBlue, value->GetValue(0.f).UncheckedGet<VtVec3fArray>());
    EXPECT_TRUE(displayColor.GetIndices() == nullptr) << "the input's indices showed through";
    ASSERT_TRUE(displayColor.GetInterpolation() != nullptr);
    EXPECT_EQ(HdPrimvarSchemaTokens->vertex, displayColor.GetInterpolation()->GetTypedValue(0.f));
    ASSERT_TRUE(displayColor.GetRole() != nullptr);
    EXPECT_EQ(HdPrimvarSchemaTokens->color, displayColor.GetRole()->GetTypedValue(0.f));
    EXPECT_TRUE(prim.dataSource->Get(TfToken("marker")) != nullptr);

    // The whole container goes, so no purpose the input binds can win over the override.
    EXPECT_EQ(SceneDisplayOverride::getMaterialPath(), boundMaterial(prim.dataSource));
    const HdContainerDataSourceHandle bindings = HdMaterialBindingsSchema::GetFromParent(prim.dataSource).GetContainer();
    ASSERT_TRUE(bindings != nullptr);
    EXPECT_EQ(TfTokenVector { HdMaterialBindingsSchemaTokens->allPurpose }, bindings->GetNames());

    const HdSceneIndexPrim subsetPrim = filter->GetPrim(subset);
    EXPECT_EQ(HdPrimTypeTokens->geomSubset, subsetPrim.primType);
    EXPECT_EQ(SceneDisplayOverride::getMaterialPath(), boundMaterial(subsetPrim.dataSource));
    EXPECT_TRUE(HdGeomSubsetSchema::GetFromParent(subsetPrim.dataSource).GetIndices() != nullptr);

    EXPECT_EQ(SdfPath("/Over/Looks/red"), boundMaterial(filter->GetPrim(other).dataSource));

    EXPECT_TRUE(listsOverrideRoot());
    EXPECT_EQ(SdfPathVector { SceneDisplayOverride::getMaterialPath() }, filter->GetChildPrimPaths(SceneDisplayOverride::getRootPath()));
    const HdSceneIndexPrim material = filter->GetPrim(SceneDisplayOverride::getMaterialPath());
    EXPECT_EQ(HdPrimTypeTokens->material, material.primType);
    const TfToken network[] = { HdMaterialSchema::GetSchemaToken(), HdMaterialSchemaTokens->universalRenderContext };
    const TfToken surface = tokenAt(material.dataSource, { network[0], network[1], HdMaterialNetworkSchemaTokens->terminals, HdMaterialTerminalTokens->surface, HdMaterialConnectionSchemaTokens->upstreamNodePath });
    ASSERT_FALSE(surface.IsEmpty());
    const TfToken nodes = HdMaterialNetworkSchemaTokens->nodes;
    EXPECT_EQ(TfToken("UsdPreviewSurface"), tokenAt(material.dataSource, { network[0], network[1], nodes, surface, HdMaterialNodeSchemaTokens->nodeIdentifier }));
    const HdVectorDataSourceHandle diffuse = HdVectorDataSource::Cast(dataAt(material.dataSource, { network[0], network[1], nodes, surface, HdMaterialNodeSchemaTokens->inputConnections, TfToken("diffuseColor") }));
    ASSERT_TRUE(diffuse != nullptr);
    ASSERT_EQ(std::size_t(1), diffuse->GetNumElements());
    const HdContainerDataSourceHandle connection = HdContainerDataSource::Cast(diffuse->GetElement(0));
    const TfToken reader = tokenAt(connection, { HdMaterialConnectionSchemaTokens->upstreamNodePath });
    EXPECT_EQ(TfToken("UsdPrimvarReader_float3"), tokenAt(material.dataSource, { network[0], network[1], nodes, reader, HdMaterialNodeSchemaTokens->nodeIdentifier }));
    EXPECT_EQ(HdTokens->displayColor, tokenAt(material.dataSource, { network[0], network[1], nodes, reader, HdMaterialNodeSchemaTokens->parameters, TfToken("varname"), HdMaterialNodeParameterSchemaTokens->value }));

    EXPECT_EQ(std::vector<std::string> { SceneDisplayOverride::getMaterialPath().GetString() }, log.added);
    EXPECT_TRUE(log.removed.empty());
    EXPECT_TRUE(log.dirtiedAt(mesh.GetString()) == SceneDisplayOverride::getGprimLocators());
    EXPECT_TRUE(log.dirtiedAt(subset.GetString()) == SceneDisplayOverride::getBindingLocators());
    EXPECT_TRUE(log.dirtiedAt(other.GetString()).IsEmpty());
    EXPECT_EQ(1u, filter->getOverrideAddedSentCount());
    EXPECT_EQ(0u, filter->getOverrideRemovedSentCount());
    EXPECT_EQ(1u, filter->getDisplayColorDirtiedSentCount());
    EXPECT_EQ(2u, filter->getMaterialBindingsDirtiedSentCount());
}

TEST_F(SceneDisplayOverrideTest, AValuesOnlyChangeDirtiesOnlyTheDisplayColor)
{
    filter->applyDisplayOverrides(greenBlue());
    log.clear();
    const unsigned long long added = filter->getOverrideAddedSentCount();
    const unsigned long long removed = filter->getOverrideRemovedSentCount();
    const unsigned long long colours = filter->getDisplayColorDirtiedSentCount();
    const unsigned long long bindings = filter->getMaterialBindingsDirtiedSentCount();

    SceneDisplayOverrides overrides;
    overrides[mesh] = SceneDisplayOverride { VtVec3fArray { GfVec3f(1.f, 1.f, 0.f) }, HdPrimvarSchemaTokens->constant };
    filter->applyDisplayOverrides(overrides);

    EXPECT_TRUE(log.added.empty());
    EXPECT_TRUE(log.removed.empty());
    ASSERT_EQ(std::size_t(1), log.dirtied.size());
    EXPECT_EQ(mesh.GetString(), log.dirtied.front().first);
    EXPECT_TRUE(log.dirtied.front().second == SceneDisplayOverride::getDisplayColorLocators());
    EXPECT_EQ(added, filter->getOverrideAddedSentCount());
    EXPECT_EQ(removed, filter->getOverrideRemovedSentCount());
    EXPECT_EQ(colours + 1, filter->getDisplayColorDirtiedSentCount());
    EXPECT_EQ(bindings, filter->getMaterialBindingsDirtiedSentCount());
    const HdPrimvarSchema displayColor = HdPrimvarsSchema::GetFromParent(filter->GetPrim(mesh).dataSource).GetPrimvar(HdTokens->displayColor);
    ASSERT_TRUE(displayColor.GetInterpolation() != nullptr);
    EXPECT_EQ(HdPrimvarSchemaTokens->constant, displayColor.GetInterpolation()->GetTypedValue(0.f));

    log.clear();
    filter->applyDisplayOverrides(overrides);
    EXPECT_TRUE(log.empty()) << "the same overrides sent notices";
}

TEST_F(SceneDisplayOverrideTest, ClearingGivesBackTheInputDataAtEveryLocator)
{
    filter->applyDisplayOverrides(greenBlue());
    log.clear();

    filter->clearDisplayOverrides();

    std::string where;
    for (const SdfPath& path : { mesh, subset, other }) {
        const HdSceneIndexPrim input = scene->GetPrim(path);
        const HdSceneIndexPrim output = filter->GetPrim(path);
        EXPECT_EQ(input.primType, output.primType) << path;
        EXPECT_TRUE(sameData(input.dataSource, output.dataSource, path.GetString(), &where)) << where;
    }
    EXPECT_TRUE(filter->GetPrim(SceneDisplayOverride::getMaterialPath()).primType.IsEmpty());
    EXPECT_FALSE(listsOverrideRoot());

    EXPECT_TRUE(log.added.empty());
    EXPECT_EQ(std::vector<std::string> { SceneDisplayOverride::getMaterialPath().GetString() }, log.removed);
    EXPECT_TRUE(log.dirtiedAt(mesh.GetString()) == SceneDisplayOverride::getGprimLocators());
    EXPECT_TRUE(log.dirtiedAt(subset.GetString()) == SceneDisplayOverride::getBindingLocators());
    EXPECT_EQ(1u, filter->getOverrideRemovedSentCount());

    log.clear();
    filter->clearDisplayOverrides();
    EXPECT_TRUE(log.empty());
}

TEST_F(SceneDisplayOverrideTest, ASecondFilterOnTheSameInputSeesNoOverride)
{
    TfRefPtr<SceneDrawFilter> second = SceneDrawFilter::New(scene);
    NoticeLog secondLog;
    second->AddObserver(HdSceneIndexObserverPtr(&secondLog));

    filter->applyDisplayOverrides(greenBlue());

    EXPECT_TRUE(secondLog.empty());
    std::string where;
    for (const SdfPath& path : { mesh, subset }) {
        EXPECT_TRUE(sameData(scene->GetPrim(path).dataSource, second->GetPrim(path).dataSource, path.GetString(), &where)) << where;
    }
    EXPECT_TRUE(second->GetPrim(SceneDisplayOverride::getMaterialPath()).primType.IsEmpty());
    const SdfPathVector children = second->GetChildPrimPaths(SdfPath::AbsoluteRootPath());
    EXPECT_TRUE(std::find(children.begin(), children.end(), SceneDisplayOverride::getRootPath()) == children.end());
    EXPECT_EQ(0u, second->getOverrideAddedSentCount());
}

TEST_F(SceneDisplayOverrideTest, APrimOutOfHydraIsNotDirtiedAndComesBackOverridden)
{
    filter->applyDelta(states.setState("/Over", eSceneDrawStateHidden));
    log.clear();

    filter->applyDisplayOverrides(greenBlue());

    EXPECT_EQ(std::vector<std::string> { SceneDisplayOverride::getMaterialPath().GetString() }, log.added);
    EXPECT_TRUE(log.dirtied.empty());
    EXPECT_TRUE(filter->GetPrim(mesh).primType.IsEmpty());

    filter->applyDelta(states.clearState("/Over"));

    EXPECT_EQ(SceneDisplayOverride::getMaterialPath(), boundMaterial(filter->GetPrim(mesh).dataSource));
    EXPECT_EQ(SceneDisplayOverride::getMaterialPath(), boundMaterial(filter->GetPrim(subset).dataSource));
}

TEST(SceneDisplayOverrideChecker, TheCheckerCopyReadsThreeComponentAndDoubleCoordinatesAsFloat2)
{
    const VtVec3fArray uv3 { GfVec3f(0.25f, 0.5f, 7.f), GfVec3f(0.75f, 1.f, 9.f) };
    const VtVec2dArray uv2d { GfVec2d(0.125, 0.375) };
    const VtIntArray indices { 0, 0, 0 };
    const TfToken uvName("uv");
    const TfToken stName("st");
    const HdDataSourceBaseHandle primvars[] = {
        HdPrimvarSchema::Builder()
            .SetPrimvarValue(HdRetainedTypedSampledDataSource<VtVec3fArray>::New(uv3))
            .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex))
            .Build(),
        HdPrimvarSchema::Builder()
            .SetIndexedPrimvarValue(HdRetainedTypedSampledDataSource<VtVec2dArray>::New(uv2d))
            .SetIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(indices))
            .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->faceVarying))
            .Build()
    };
    const TfToken names[] = { uvName, stName };
    const HdContainerDataSourceHandle primData = HdRetainedContainerDataSource::New(HdPrimvarsSchema::GetSchemaToken(), HdRetainedContainerDataSource::New(2, names, primvars));

    SceneDisplayOverride fromUV;
    fromUV.checkerPrimvar = uvName;
    const HdPrimvarSchema copy = HdPrimvarsSchema::GetFromParent(fromUV.applyTo(HdPrimTypeTokens->mesh, primData)).GetPrimvar(TfToken("natronViewerCheckerUV"));
    ASSERT_TRUE(copy.GetPrimvarValue() != nullptr);
    const VtValue value = copy.GetPrimvarValue()->GetValue(0.f);
    ASSERT_TRUE(value.IsHolding<VtVec2fArray>());
    EXPECT_EQ((VtVec2fArray { GfVec2f(0.25f, 0.5f), GfVec2f(0.75f, 1.f) }), value.UncheckedGet<VtVec2fArray>());
    ASSERT_TRUE(copy.GetInterpolation() != nullptr);
    EXPECT_EQ(HdPrimvarSchemaTokens->vertex, copy.GetInterpolation()->GetTypedValue(0.f));

    SceneDisplayOverride fromST;
    fromST.checkerPrimvar = stName;
    const HdPrimvarSchema indexed = HdPrimvarsSchema::GetFromParent(fromST.applyTo(HdPrimTypeTokens->mesh, primData)).GetPrimvar(TfToken("natronViewerCheckerUV"));
    ASSERT_TRUE(indexed.GetIndexedPrimvarValue() != nullptr);
    const VtValue indexedValue = indexed.GetIndexedPrimvarValue()->GetValue(0.f);
    ASSERT_TRUE(indexedValue.IsHolding<VtVec2fArray>());
    EXPECT_EQ(VtVec2fArray { GfVec2f(0.125f, 0.375f) }, indexedValue.UncheckedGet<VtVec2fArray>());
    ASSERT_TRUE(indexed.GetIndices() != nullptr);
    EXPECT_EQ(indices, indexed.GetIndices()->GetTypedValue(0.f));
}

TEST_F(SceneDrawFilterTest, AnInstancersMaskIsComposedOncePerChangeAndTheBudgetCountFollowsEachApply)
{
    addPointInstancer(scene, { true, true, false, true });
    scene->AddPrims({ { SdfPath("/World/other"), HdPrimTypeTokens->instancer, HdRetainedContainerDataSource::New(HdInstancerTopologySchema::GetSchemaToken(), HdInstancerTopologySchema::Builder().Build()) } });
    filter->setBudgetBound(true);
    SceneDrawFilter::Budget budget;
    budget.instances[SdfPath("/World/pi")] = { false, true, false, true };
    filter->applyBudget(budget);
    EXPECT_EQ(2u, filter->getBudgetMaskedInstanceCount());

    EXPECT_EQ((std::vector<bool> { true, false, false, false }), maskOf(*filter, "/World/pi"));
    const unsigned long long composed = filter->getMasksComposed();
    EXPECT_EQ((std::vector<bool> { true, false, false, false }), maskOf(*filter, "/World/pi"));
    EXPECT_EQ(composed, filter->getMasksComposed());

    budget.instances[SdfPath("/World/pi")] = { true, false, false, false };
    filter->applyBudget(budget);
    EXPECT_EQ(1u, filter->getBudgetMaskedInstanceCount());
    EXPECT_EQ((std::vector<bool> { false, true, false, true }), maskOf(*filter, "/World/pi"));
    EXPECT_GT(filter->getMasksComposed(), composed);

    budget.instances[SdfPath("/World/other")] = { true, true, true };
    filter->applyBudget(budget);
    EXPECT_EQ(4u, filter->getBudgetMaskedInstanceCount());

    budget.instances.erase(SdfPath("/World/pi"));
    filter->applyBudget(budget);
    EXPECT_EQ(3u, filter->getBudgetMaskedInstanceCount());
    EXPECT_EQ((std::vector<bool> { true, true, false, true }), maskOf(*filter, "/World/pi"));

    filter->clearBudget();
    EXPECT_EQ(0u, filter->getBudgetMaskedInstanceCount());
}

namespace {
class DirtyLocatorLog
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
            locators[entry.primPath.GetString()].insert(entry.dirtyLocators);
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& /*sender*/,
                      const RenamedPrimEntries& /*entries*/) override
    {
    }

    std::map<std::string, HdDataSourceLocatorSet> locators;
};
} // anon namespace

// Storm re-syncs an rprim's material only for material, binding or primvar dirties, so a budget that
// stays within visibility and the instancer's mask leaves every material as it was.
TEST_F(SceneDrawFilterTest, ABudgetDirtiesOnlyVisibilityAndTheInstanceMask)
{
    addPointInstancer(scene, { true, true, false, true });
    filter->setBudgetBound(true);
    DirtyLocatorLog log;
    filter->AddObserver(HdSceneIndexObserverPtr(&log));
    SceneDrawFilter::Budget budget;
    budget.hidden.insert(SdfPath("/World/c"));
    budget.instances[SdfPath("/World/pi")] = { false, true, false, true };

    filter->applyBudget(budget);
    filter->clearBudget();
    filter->RemoveObserver(HdSceneIndexObserverPtr(&log));

    const HdDataSourceLocatorSet allowed {
        HdVisibilitySchema::GetDefaultLocator(),
        HdInstancerTopologySchema::GetDefaultLocator().Append(HdInstancerTopologySchemaTokens->mask),
    };
    EXPECT_EQ(1u, log.locators.count("/World/c"));
    EXPECT_EQ(1u, log.locators.count("/World/pi"));
    for (const auto& prim : log.locators) {
        for (const HdDataSourceLocator& locator : prim.second) {
            EXPECT_TRUE(allowed.Contains(locator)) << prim.first << " " << locator.GetString();
        }
        EXPECT_FALSE(prim.second.Intersects(HdMaterialBindingsSchema::GetDefaultLocator())) << prim.first;
        EXPECT_FALSE(prim.second.Intersects(HdPrimvarsSchema::GetDefaultLocator())) << prim.first;
    }
}

TEST(SceneInstancerSplitCost, APrototypeCostsItsInstancesTimesItsTrianglesAndItsLargestItemByItsLargestGprim)
{
    SceneInstancerSplit::PrototypeLoad load;
    load.root = SdfPath("/pi/proto");
    load.instances = 1000;
    load.gprimTriangles = { 100, 300 };

    const SceneInstancerSplit::PrototypeCost cost = SceneInstancerSplit::cost(load);

    EXPECT_EQ(SdfPath("/pi/proto"), cost.root);
    EXPECT_EQ(1000u, cost.instances);
    EXPECT_EQ(400u, cost.prototypeTriangles);
    EXPECT_EQ(300u, cost.largestGprim);
    EXPECT_EQ(400000u, cost.triangles);
    EXPECT_EQ(300000u, cost.largestItem);
}

TEST(SceneInstancerSplitCost, AFrameSumsItsPrototypesAndKeepsItsLargestItem)
{
    SceneInstancerSplit::InstancerLoad trees;
    trees.path = SdfPath("/trees");
    trees.prototypes.resize(2);
    trees.prototypes[0].instances = 100;
    trees.prototypes[0].gprimTriangles = { 1000000 };
    trees.prototypes[1].instances = 100000000;
    trees.prototypes[1].gprimTriangles = { 100 };
    SceneInstancerSplit::InstancerLoad rocks;
    rocks.path = SdfPath("/rocks");
    rocks.prototypes.resize(1);
    rocks.prototypes[0].instances = 0;
    rocks.prototypes[0].gprimTriangles = { 50 };

    const SceneInstancerSplit::FrameCost frame = SceneInstancerSplit::cost(std::vector<SceneInstancerSplit::InstancerLoad> { trees, rocks });

    ASSERT_EQ(2u, frame.instancers.size());
    EXPECT_EQ(SdfPath("/trees"), frame.instancers[0].path);
    ASSERT_EQ(2u, frame.instancers[0].prototypes.size());
    EXPECT_EQ(100000000u, frame.instancers[0].prototypes[0].triangles);
    EXPECT_EQ(10000000000ull, frame.instancers[0].prototypes[1].triangles);
    EXPECT_EQ(0u, frame.instancers[1].prototypes[0].triangles);
    EXPECT_EQ(10100000000ull, frame.triangles);
    EXPECT_EQ(10000000000ull, frame.largestItem);
    EXPECT_GT(frame.largestItem, SceneInstancerSplit::kMaxItemTriangles);
}

TEST(SceneInstancerSplitCost, CostsSaturateRatherThanWrap)
{
    SceneInstancerSplit::PrototypeLoad load;
    load.instances = (std::numeric_limits<std::uint64_t>::max)() / 2;
    load.gprimTriangles = { 4, (std::numeric_limits<std::uint64_t>::max)() };

    const SceneInstancerSplit::PrototypeCost cost = SceneInstancerSplit::cost(load);

    EXPECT_EQ((std::numeric_limits<std::uint64_t>::max)(), cost.prototypeTriangles);
    EXPECT_EQ((std::numeric_limits<std::uint64_t>::max)(), cost.triangles);
    EXPECT_EQ((std::numeric_limits<std::uint64_t>::max)(), cost.largestItem);
}

TEST(SceneInstancerSplitCost, MeshTrianglesFanEachFaceAndSkipDegenerateOnes)
{
    EXPECT_EQ(6u, SceneInstancerSplit::meshTriangles(VtIntArray { 3, 4, 5, 2, 0 }));
    EXPECT_EQ(0u, SceneInstancerSplit::meshTriangles(VtIntArray()));
    EXPECT_EQ(4u, SceneInstancerSplit::primTriangles(quadsData(2)));
    EXPECT_EQ(0u, SceneInstancerSplit::primTriangles(someData()));
}

TEST(SceneInstancerSplitCost, AnItemHoldsTheLimitOverTheGprimsTrianglesAndAtLeastOneInstance)
{
    EXPECT_EQ(20000u, SceneInstancerSplit::instancesPerItem(1000, SceneInstancerSplit::kMaxItemTriangles));
    EXPECT_EQ(2u, SceneInstancerSplit::instancesPerItem(7, 20));
    EXPECT_EQ(1u, SceneInstancerSplit::instancesPerItem(30000000, SceneInstancerSplit::kMaxItemTriangles));
    EXPECT_EQ((std::numeric_limits<std::size_t>::max)(), SceneInstancerSplit::instancesPerItem(0, SceneInstancerSplit::kMaxItemTriangles));
}

TEST(SceneInstancerSplitCost, RunsCoverEveryInstanceOnceInOrder)
{
    const std::vector<SceneInstancerSplit::Run> split = SceneInstancerSplit::runs(10, 4, 12);

    ASSERT_EQ(4u, split.size());
    std::size_t next = 0;
    for (const SceneInstancerSplit::Run& run : split) {
        EXPECT_EQ(next, run.begin);
        EXPECT_GT(run.end, run.begin);
        EXPECT_LE(run.end - run.begin, 3u);
        next = run.end;
    }
    EXPECT_EQ(10u, next);

    const std::vector<SceneInstancerSplit::Run> whole = SceneInstancerSplit::runs(3, 4, 12);

    ASSERT_EQ(1u, whole.size());
    EXPECT_EQ(0u, whole[0].begin);
    EXPECT_EQ(3u, whole[0].end);
    EXPECT_EQ(1u, SceneInstancerSplit::runs(0, 4, 12).size());
}

namespace {
const char* const kSplitInstancer = "/World/spi";
const char* const kSplitPrototype = "/World/spi/proto";
const char* const kSplitMesh = "/World/spi/proto/mesh";
const char* const kSplitSubset = "/World/spi/proto/mesh/subset";

// An instancer of instances instances of one two-quad mesh, four triangles, with a geomSubset. Its
// instance-rate primvar "value" holds ten times each instance's index.
void
addSplitInstancer(const HdRetainedSceneIndexRefPtr& scene,
                  int instances,
                  const std::vector<bool>& mask = std::vector<bool>())
{
    VtIntArray ids(static_cast<std::size_t>(instances));
    VtFloatArray values(static_cast<std::size_t>(instances));
    for (int i = 0; i < instances; ++i) {
        ids[i] = i;
        values[i] = 10.f * float(i);
    }
    const HdDataSourceBaseHandle indices = HdRetainedTypedSampledDataSource<VtIntArray>::New(ids);
    HdInstancerTopologySchema::Builder topology;
    topology.SetPrototypes(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(VtArray<SdfPath> { SdfPath(kSplitPrototype) }));
    topology.SetInstanceIndices(HdRetainedSmallVectorDataSource::New(1, &indices));
    if (!mask.empty()) {
        topology.SetMask(HdRetainedTypedSampledDataSource<VtArray<bool>>::New(VtArray<bool>(mask.begin(), mask.end())));
    }
    const HdDataSourceBaseHandle value = HdPrimvarSchema::Builder()
                                             .SetPrimvarValue(HdRetainedTypedSampledDataSource<VtFloatArray>::New(values))
                                             .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->instance))
                                             .Build();
    const HdContainerDataSourceHandle instancer = HdRetainedContainerDataSource::New(
        HdInstancerTopologySchema::GetSchemaToken(), topology.Build(),
        HdPrimvarsSchema::GetSchemaToken(), HdRetainedContainerDataSource::New(TfToken("value"), value));
    const HdContainerDataSourceHandle instancedBy = HdRetainedContainerDataSource::New(
        HdInstancedBySchema::GetSchemaToken(),
        HdInstancedBySchema::Builder()
            .SetPaths(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(VtArray<SdfPath> { SdfPath(kSplitInstancer) }))
            .SetPrototypeRoots(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(VtArray<SdfPath> { SdfPath(kSplitPrototype) }))
            .Build());
    const HdContainerDataSourceHandle subset = HdRetainedContainerDataSource::New(
        HdGeomSubsetSchema::GetSchemaToken(),
        HdGeomSubsetSchema::Builder()
            .SetType(HdGeomSubsetSchema::BuildTypeDataSource(HdGeomSubsetSchemaTokens->typeFaceSet))
            .SetIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(VtIntArray { 0 }))
            .Build());
    scene->AddPrims({ { SdfPath(kSplitInstancer), HdPrimTypeTokens->instancer, instancer },
                      { SdfPath(kSplitPrototype), TfToken("xform"), someData() },
                      { SdfPath(kSplitMesh), HdPrimTypeTokens->mesh, HdOverlayContainerDataSource::OverlayedContainerDataSources(instancedBy, quadsData(2)) },
                      { SdfPath(kSplitSubset), HdPrimTypeTokens->geomSubset, subset } });
}

std::string
splitChild(int run)
{
    return std::string(kSplitInstancer) + "/__natronSplit_0_" + std::to_string(run);
}

std::string
splitCopy(int run)
{
    return std::string(kSplitMesh) + "/__natronSplit_" + std::to_string(run);
}

// The instance ids the instancer instanced by the prim at path draws it with.
std::vector<int>
drawnIds(const HdSceneIndexBase& index,
         const SdfPath& path)
{
    const HdSceneIndexPrim prim = index.GetPrim(path);
    const HdPathArrayDataSourceHandle paths = HdInstancedBySchema::GetFromParent(prim.dataSource).GetPaths();
    if (!paths) {
        return std::vector<int>();
    }
    const VtArray<SdfPath> instancers = paths->GetTypedValue(0.f);
    if (instancers.empty()) {
        return std::vector<int>();
    }
    const VtIntArray ids = HdInstancerTopologySchema::GetFromParent(index.GetPrim(instancers.cdata()[0]).dataSource).ComputeInstanceIndicesForProto(path);

    return std::vector<int>(ids.cbegin(), ids.cend());
}

SdfPath
instancerOf(const HdSceneIndexBase& index,
            const SdfPath& path)
{
    const HdPathArrayDataSourceHandle paths = HdInstancedBySchema::GetFromParent(index.GetPrim(path).dataSource).GetPaths();
    const VtArray<SdfPath> instancers = paths ? paths->GetTypedValue(0.f) : VtArray<SdfPath>();

    return instancers.empty() ? SdfPath() : instancers.cdata()[0];
}

std::vector<float>
primvarValues(const HdSceneIndexBase& index,
              const SdfPath& path)
{
    const HdPrimvarSchema value = HdPrimvarsSchema::GetFromParent(index.GetPrim(path).dataSource).GetPrimvar(TfToken("value"));
    const HdSampledDataSourceHandle source = value.GetPrimvarValue();
    if (!source) {
        return std::vector<float>();
    }
    const VtValue held = source->GetValue(0.f);
    if (!held.IsHolding<VtFloatArray>()) {
        return std::vector<float>();
    }
    const VtFloatArray values = held.UncheckedGet<VtFloatArray>();

    return std::vector<float>(values.cbegin(), values.cend());
}

bool
hasSplitChild(const HdSceneIndexBase& index,
              const char* path)
{
    for (const SdfPath& child : index.GetChildPrimPaths(SdfPath(path))) {
        if (SceneInstancerSplit::isSplitName(child.GetNameToken())) {
            return true;
        }
    }

    return false;
}

class SplitLog
    : public HdSceneIndexObserver {
public:
    void PrimsAdded(const HdSceneIndexBase& /*sender*/,
                    const AddedPrimEntries& entries) override
    {
        for (const AddedPrimEntry& entry : entries) {
            added.insert(entry.primPath.GetString());
        }
    }

    void PrimsRemoved(const HdSceneIndexBase& /*sender*/,
                      const RemovedPrimEntries& entries) override
    {
        for (const RemovedPrimEntry& entry : entries) {
            removed.insert(entry.primPath.GetString());
        }
    }

    void PrimsDirtied(const HdSceneIndexBase& /*sender*/,
                      const DirtiedPrimEntries& entries) override
    {
        for (const DirtiedPrimEntry& entry : entries) {
            dirtied[entry.primPath.GetString()].insert(entry.dirtyLocators);
        }
    }

    void PrimsRenamed(const HdSceneIndexBase& /*sender*/,
                      const RenamedPrimEntries& /*entries*/) override
    {
    }

    void reset()
    {
        added.clear();
        removed.clear();
        dirtied.clear();
    }

    PathSet added;
    PathSet removed;
    std::map<std::string, HdDataSourceLocatorSet> dirtied;
};
} // anon namespace

TEST(SceneInstancerSplitTest, DescribeReadsEachInstancersPrototypesAndTheirGprimsTriangles)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addSplitInstancer(scene, 10);

    const std::vector<SceneInstancerSplit::InstancerLoad> loads = SceneInstancerSplit::describe(scene);

    ASSERT_EQ(1u, loads.size());
    EXPECT_EQ(SdfPath(kSplitInstancer), loads[0].path);
    ASSERT_EQ(1u, loads[0].prototypes.size());
    EXPECT_EQ(SdfPath(kSplitPrototype), loads[0].prototypes[0].root);
    EXPECT_EQ(10u, loads[0].prototypes[0].instances);
    EXPECT_EQ((std::vector<std::uint64_t> { 4 }), loads[0].prototypes[0].gprimTriangles);
    EXPECT_EQ(40u, SceneInstancerSplit::cost(loads).largestItem);
}

TEST(SceneInstancerSplitTest, AnInstancerWithinTheLimitPassesThrough)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addSplitInstancer(scene, 10);

    const TfRefPtr<SceneInstancerSplit> split = SceneInstancerSplit::New(scene, 40);

    EXPECT_EQ(0u, split->getSplitInstancerCount());
    EXPECT_FALSE(hasSplitChild(*split, kSplitInstancer));
    EXPECT_FALSE(hasSplitChild(*split, kSplitMesh));
    EXPECT_EQ((std::vector<int> { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 }), drawnIds(*split, SdfPath(kSplitMesh)));
}

TEST(SceneInstancerSplitTest, NoItemExceedsTheLimitAndEveryInstanceIsDrawnOnce)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addSplitInstancer(scene, 10);

    const TfRefPtr<SceneInstancerSplit> split = SceneInstancerSplit::New(scene, 12);

    EXPECT_EQ(1u, split->getSplitInstancerCount());
    EXPECT_EQ((std::vector<int> { 0, 1, 2 }), drawnIds(*split, SdfPath(kSplitMesh)));
    std::vector<int> every = drawnIds(*split, SdfPath(kSplitMesh));
    for (int run = 1; run <= 3; ++run) {
        const SdfPath child(splitChild(run));
        const SdfPath copy(splitCopy(run));
        EXPECT_EQ(HdPrimTypeTokens->instancer, split->GetPrim(child).primType) << child;
        EXPECT_EQ(HdPrimTypeTokens->mesh, split->GetPrim(copy).primType) << copy;
        EXPECT_EQ(HdPrimTypeTokens->geomSubset, split->GetPrim(copy.AppendChild(TfToken("subset"))).primType) << copy;
        EXPECT_EQ(child, instancerOf(*split, copy));
        EXPECT_EQ(4u, SceneInstancerSplit::primTriangles(split->GetPrim(copy).dataSource));
        const std::vector<int> local = drawnIds(*split, copy);
        EXPECT_LE(local.size() * 4u, 12u) << copy;
        for (const int id : local) {
            SdfPath source;
            int sourceId = -1;
            ASSERT_TRUE(SceneInstancerSplit::sourceInstance(*split, child, id, &source, &sourceId)) << child;
            EXPECT_EQ(SdfPath(kSplitInstancer), source);
            every.push_back(sourceId);
        }
    }
    EXPECT_EQ(HdPrimTypeTokens->mesh, split->GetPrim(SdfPath(kSplitMesh)).primType);
    EXPECT_TRUE(split->GetPrim(SdfPath(splitChild(4))).primType.IsEmpty());
    std::sort(every.begin(), every.end());
    EXPECT_EQ((std::vector<int> { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 }), every);
}

TEST(SceneInstancerSplitTest, AChildHoldsItsRunsInstanceRatePrimvarsAndMask)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addSplitInstancer(scene, 10, { true, true, true, true, false, true, true, true, true, true });

    const TfRefPtr<SceneInstancerSplit> split = SceneInstancerSplit::New(scene, 12);

    EXPECT_EQ((std::vector<float> { 30.f, 40.f, 50.f }), primvarValues(*split, SdfPath(splitChild(1))));
    EXPECT_EQ((std::vector<float> { 90.f }), primvarValues(*split, SdfPath(splitChild(3))));
    EXPECT_EQ((std::vector<float> { 0.f, 10.f, 20.f, 30.f, 40.f, 50.f, 60.f, 70.f, 80.f, 90.f }), primvarValues(*split, SdfPath(kSplitInstancer)));
    EXPECT_EQ((std::vector<bool> { true, false, true }), maskOf(*split, splitChild(1).c_str()));
    EXPECT_TRUE(maskOf(*split, splitChild(2).c_str()).empty());
    const std::vector<int> local = drawnIds(*split, SdfPath(splitCopy(1)));
    ASSERT_EQ((std::vector<int> { 0, 2 }), local);
    int sourceId = -1;
    EXPECT_TRUE(SceneInstancerSplit::sourceInstance(*split, SdfPath(splitChild(1)), local[1], nullptr, &sourceId));
    EXPECT_EQ(5, sourceId);
}

TEST(SceneInstancerSplitTest, MadePathsMapBackToWhatTheyWereMadeFrom)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addSplitInstancer(scene, 10);

    const TfRefPtr<SceneInstancerSplit> split = SceneInstancerSplit::New(scene, 12);

    EXPECT_EQ(SdfPath(kSplitInstancer), SceneInstancerSplit::sourcePath(SdfPath(splitChild(2))));
    EXPECT_EQ(SdfPath(kSplitMesh), SceneInstancerSplit::sourcePath(SdfPath(splitCopy(2))));
    EXPECT_EQ(SdfPath(kSplitSubset), SceneInstancerSplit::sourcePath(SdfPath(splitCopy(2) + "/subset")));
    EXPECT_EQ(SdfPath(kSplitMesh), SceneInstancerSplit::sourcePath(SdfPath(kSplitMesh)));
    SdfPathVector copies = SceneInstancerSplit::copiesOf(*split, SdfPath(kSplitMesh));
    std::sort(copies.begin(), copies.end());
    EXPECT_EQ((SdfPathVector { SdfPath(splitCopy(1)), SdfPath(splitCopy(2)), SdfPath(splitCopy(3)) }), copies);
    EXPECT_EQ(3u, SceneInstancerSplit::copiesOf(*split, SdfPath(kSplitSubset)).size());
    EXPECT_TRUE(SceneInstancerSplit::copiesOf(*split, SdfPath(kSplitPrototype)).empty());
    EXPECT_FALSE(SceneInstancerSplit::sourceInstance(*split, SdfPath(kSplitInstancer), 0, nullptr, nullptr));
    EXPECT_FALSE(SceneInstancerSplit::sourceInstance(*split, SdfPath(splitChild(1)), 3, nullptr, nullptr));
}

TEST(SceneInstancerSplitTest, FewerInstancesRemoveTheRunsThatAreGoneAndKeepTheRest)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addSplitInstancer(scene, 10);
    const TfRefPtr<SceneInstancerSplit> split = SceneInstancerSplit::New(scene, 12);
    SplitLog log;
    split->AddObserver(HdSceneIndexObserverPtr(&log));

    addSplitInstancer(scene, 4);

    EXPECT_EQ(1u, log.removed.count(splitChild(2)));
    EXPECT_EQ(1u, log.removed.count(splitChild(3)));
    EXPECT_EQ(1u, log.removed.count(splitCopy(2)));
    EXPECT_EQ(0u, log.removed.count(splitChild(1)));
    EXPECT_EQ(1u, log.added.count(splitChild(1)));
    EXPECT_TRUE(split->GetPrim(SdfPath(splitChild(2))).primType.IsEmpty());
    EXPECT_EQ((std::vector<float> { 30.f }), primvarValues(*split, SdfPath(splitChild(1))));
    EXPECT_EQ((std::vector<int> { 0, 1, 2 }), drawnIds(*split, SdfPath(kSplitMesh)));
}

TEST(SceneInstancerSplitTest, RemovingThePrototypesGprimUndoesTheSplit)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addSplitInstancer(scene, 10);
    const TfRefPtr<SceneInstancerSplit> split = SceneInstancerSplit::New(scene, 12);
    SplitLog log;
    split->AddObserver(HdSceneIndexObserverPtr(&log));

    scene->RemovePrims({ SdfPath(kSplitMesh) });

    EXPECT_EQ(0u, split->getSplitInstancerCount());
    for (int run = 1; run <= 3; ++run) {
        EXPECT_EQ(1u, log.removed.count(splitChild(run))) << run;
    }
    EXPECT_FALSE(hasSplitChild(*split, kSplitInstancer));
    EXPECT_EQ(1u, log.dirtied.count(kSplitInstancer));
    const HdIntArrayVectorSchema indices = HdInstancerTopologySchema::GetFromParent(split->GetPrim(SdfPath(kSplitInstancer)).dataSource).GetInstanceIndices();
    ASSERT_TRUE(bool(indices.GetElement(0)));
    EXPECT_EQ(10u, indices.GetElement(0)->GetTypedValue(0.f).size());
}

TEST(SceneInstancerSplitTest, AnInstancersDirtiesReachItsChildrenAndAGprimsItsCopies)
{
    HdRetainedSceneIndexRefPtr scene = HdRetainedSceneIndex::New();
    addSplitInstancer(scene, 10);
    const TfRefPtr<SceneInstancerSplit> split = SceneInstancerSplit::New(scene, 12);
    SplitLog log;
    split->AddObserver(HdSceneIndexObserverPtr(&log));
    const HdDataSourceLocator mask = HdInstancerTopologySchema::GetDefaultLocator().Append(HdInstancerTopologySchemaTokens->mask);

    scene->DirtyPrims({ { SdfPath(kSplitInstancer), HdDataSourceLocatorSet { mask } },
                        { SdfPath(kSplitMesh), HdDataSourceLocatorSet { HdVisibilitySchema::GetDefaultLocator() } } });

    EXPECT_TRUE(log.added.empty());
    EXPECT_TRUE(log.removed.empty());
    for (int run = 1; run <= 3; ++run) {
        EXPECT_EQ(HdDataSourceLocatorSet { mask }, log.dirtied[splitChild(run)]) << run;
        EXPECT_EQ(HdDataSourceLocatorSet { HdVisibilitySchema::GetDefaultLocator() }, log.dirtied[splitCopy(run)]) << run;
    }
}

TEST_F(SceneDrawFilterTest, ASplitChildDrawsTheBudgetsMaskForItsInstances)
{
    addSplitInstancer(scene, 10);
    const TfRefPtr<SceneInstancerSplit> split = SceneInstancerSplit::New(filter, 12);
    SplitLog log;
    split->AddObserver(HdSceneIndexObserverPtr(&log));
    filter->setBudgetBound(true);
    SceneDrawFilter::Budget budget;
    budget.instances[SdfPath(kSplitInstancer)] = { false, true, false, false, false, false, false, false, true, false };

    filter->applyBudget(budget);

    EXPECT_EQ((std::vector<bool> { true, false, true, true, true, true, true, true, false, true }), maskOf(*split, kSplitInstancer));
    EXPECT_TRUE(maskOf(*split, splitChild(1).c_str()).empty());
    EXPECT_EQ((std::vector<bool> { true, true, false }), maskOf(*split, splitChild(2).c_str()));
    EXPECT_EQ(1u, log.dirtied.count(splitChild(2)));
    EXPECT_TRUE(log.added.empty());
    EXPECT_TRUE(log.removed.empty());
    const std::vector<int> local = drawnIds(*split, SdfPath(splitCopy(2)));
    ASSERT_EQ((std::vector<int> { 0, 1 }), local);
    int sourceId = -1;
    EXPECT_TRUE(SceneInstancerSplit::sourceInstance(*split, SdfPath(splitChild(2)), local[1], nullptr, &sourceId));
    EXPECT_EQ(7, sourceId);
}
