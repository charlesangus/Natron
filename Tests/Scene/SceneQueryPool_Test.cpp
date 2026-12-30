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

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "SceneTestEffect.h"

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"
#include "Tests/Scene/SceneTestAuthoring.h"
#include "Tests/Scene/SlowScenePayloads.h"

NATRON_NAMESPACE_USING

namespace {
// /World/Block_<b>/B_<n> on disk, one payload file per building.
class PoolCity {
public:
    PoolCity(int blocks,
             int buildingsPerBlock)
    {
        static std::atomic<int> counter(0);

        _dir = std::filesystem::temp_directory_path() / ("scene_pool_city_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir / "buildings");
        _dir = std::filesystem::canonical(_dir);
        std::ofstream root((_dir / "root.usda").string());
        root << "#usda 1.0\n(\n    defaultPrim = \"World\"\n)\ndef Xform \"World\"\n{\n";
        for (int b = 0; b < blocks; ++b) {
            root << "    def Xform \"Block_" << b << "\"\n    {\n";
            for (int n = 0; n < buildingsPerBlock; ++n) {
                const std::string name = "b" + std::to_string(b) + "_" + std::to_string(n) + ".usda";
                std::ofstream building((_dir / "buildings" / name).string());
                building << "#usda 1.0\n(\n    defaultPrim = \"Building\"\n)\ndef Xform \"Building\"\n{\n    def Cube \"Geo\"\n    {\n    }\n}\n";
                root << "        def Xform \"B_" << n << "\" (\n            prepend payload = @./buildings/" << name << "@\n        )\n        {\n        }\n";
            }
            root << "    }\n";
        }
        root << "}\n";
    }

    ~PoolCity()
    {
        std::error_code ignored;
        std::filesystem::remove_all(_dir, ignored);
    }

    ScenePayload payload() const
    {
        const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen((_dir / "root.usda").string());

        EXPECT_TRUE(bool(layer));

        return SceneOps::appendLayer(ScenePayload(), layer, 1);
    }

    // The buildings' files open anywhere in the process, by file name.
    std::vector<std::string> loadedBuildings() const
    {
        const std::string prefix = (_dir / "buildings").string();
        std::vector<std::string> names;

        for (const PXR_NS::SdfLayerHandle& layer : PXR_NS::SdfLayer::GetLoadedLayers()) {
            const std::string path = layer->GetRealPath();
            if (path.compare(0, prefix.size(), prefix) == 0) {
                names.push_back(std::filesystem::path(path).filename().string());
            }
        }
        std::sort(names.begin(), names.end());

        return names;
    }

private:
    std::filesystem::path _dir;
};

// Loads nothing but the subtrees of paths.
SceneLoadSetPtr
loading(const std::vector<std::string>& paths)
{
    std::vector<SceneLoadSet::Entry> entries;
    SceneLoadSet::Entry none;

    none.path = "/";
    none.rule = SceneLoadSet::eRuleNone;
    entries.push_back(none);
    for (const std::string& path : paths) {
        SceneLoadSet::Entry all;
        all.path = path;
        all.rule = SceneLoadSet::eRuleAll;
        entries.push_back(all);
    }

    return std::make_shared<const SceneLoadSet>(entries);
}
} // anonymous namespace

TEST(SceneQueryPoolLoadSets, ABorrowedStageLoadsOnlyTheSetsPayloads)
{
    PoolCity city(2, 2);
    SceneQueryPool pool(2);
    std::string error;

    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), loading({ "/World/Block_1/B_0" }), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b1_0.usda" }));
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_1/B_0")).IsLoaded());
        const PXR_NS::UsdPrim unloaded = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_0/B_0"));
        ASSERT_TRUE(bool(unloaded));
        EXPECT_FALSE(unloaded.IsLoaded());
    }
    pool.releaseIdle();
    EXPECT_TRUE(city.loadedBuildings().empty());
}

TEST(SceneQueryPoolLoadSets, ANullSetLoadsEveryPayload)
{
    PoolCity city(1, 2);
    SceneQueryPool pool(2);
    std::string error;

    SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error);
    ASSERT_TRUE(lease.isValid()) << error;
    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda" }));
}

TEST(SceneQueryPoolLoadSets, TheSameSetAgainChangesNoLoads)
{
    PoolCity city(1, 3);
    SceneQueryPool pool(2);
    std::string error;
    const SceneLoadSetPtr set = loading({ "/World/Block_0/B_1" });
    PXR_NS::UsdStage* first = nullptr;
    U64 loadEdits = 0;
    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), set, &error);
        ASSERT_TRUE(lease.isValid()) << error;
        first = lease.getStage().operator->();
        loadEdits = lease.getLoadEditCount();
    }
    {
        // An equal set, not the same object.
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), loading({ "/World/Block_0/B_1" }), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(first, lease.getStage().operator->());
        EXPECT_EQ(loadEdits, lease.getLoadEditCount());
    }
    {
        // Another set changes the idle stage's loads rather than opening a stage.
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), loading({ "/World/Block_0/B_2" }), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(first, lease.getStage().operator->());
        EXPECT_GT(lease.getLoadEditCount(), loadEdits);
        EXPECT_FALSE(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_0/B_1")).IsLoaded());
        EXPECT_TRUE(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_0/B_2")).IsLoaded());
    }
}

TEST(SceneQueryPoolLoadSets, WithPathsLoadsOnlyTheChainOfAKnownPath)
{
    CarCity city(2, 3);
    SceneQueryPool pool(2);
    std::string error;
    const std::string car = carPath(0, 1);
    const SceneLoadSetPtr none = std::make_shared<const SceneLoadSet>(SceneLoadSet::none());
    const SceneLoadSetPtr set = SceneLoadSet::withPaths(none, std::vector<std::string>(1, car));

    ASSERT_TRUE(bool(set));
    EXPECT_EQ(*set, *SceneLoadSet::withPaths(none, std::vector<std::string>(1, car)));
    EXPECT_FALSE(SceneLoadSet::withPaths(SceneLoadSetPtr(), std::vector<std::string>(1, car)));

    PXR_NS::TfToken type;
    std::vector<PXR_NS::TfToken> properties;
    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), set, &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(city.openedBuildings(), 1);
        const PXR_NS::UsdPrim prim = lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath(car));
        ASSERT_TRUE(bool(prim));
        type = prim.GetTypeName();
        properties = prim.GetPropertyNames();
    }
    pool.releaseIdle();

    SceneQueryPool::Lease full = pool.borrow(city.payload(), SceneLoadSetPtr(), &error);
    ASSERT_TRUE(full.isValid()) << error;
    EXPECT_EQ(city.openedBuildings(), city.getNumBuildings());
    const PXR_NS::UsdPrim reference = full.getStage()->GetPrimAtPath(PXR_NS::SdfPath(car));
    ASSERT_TRUE(bool(reference));
    EXPECT_EQ(type, reference.GetTypeName());
    EXPECT_EQ(properties, reference.GetPropertyNames());
}

namespace {
SceneLoadSetPtr
withRules(const std::vector<SceneLoadSet::Entry>& entries)
{
    return std::make_shared<const SceneLoadSet>(entries);
}
} // anonymous namespace

TEST(SceneLoadSetUnite, IncludesExactlyWhatEitherSetDoesOnEveryPrim)
{
    CarCity city(2, 3);
    SceneQueryPool pool(1);
    std::string error;
    const SceneLoadSetPtr none = std::make_shared<const SceneLoadSet>(SceneLoadSet::none());
    const std::string building = "/World/Block_0/B_1";
    const std::vector<std::pair<SceneLoadSetPtr, SceneLoadSetPtr>> pairs = {
        { loadingOnly({ building }), SceneLoadSet::withPaths(none, { carPath(1, 2) }) },
        { SceneLoadSet::withPaths(none, { carPath(0, 0) }), loadingOnly({ "/World/Block_0" }) },
        { none, loadingOnly({ "/World/Block_1/B_0" }) },
        { withRules({ { "/", SceneLoadSet::eRuleAll }, { "/World/Block_1", SceneLoadSet::eRuleNone } }),
          withRules({ { "/", SceneLoadSet::eRuleNone }, { "/World/Block_1/B_0", SceneLoadSet::eRuleAll } }) },
        { withRules({ { "/", SceneLoadSet::eRuleNone }, { building, SceneLoadSet::eRuleOnly } }),
          withRules({ { "/", SceneLoadSet::eRuleNone }, { building, SceneLoadSet::eRuleNone }, { building + "/car_0", SceneLoadSet::eRuleAll } }) },
        { withRules({ { "/World", SceneLoadSet::eRuleOnly } }), withRules({ { "/World/Block_0", SceneLoadSet::eRuleAll }, { "/World/Block_1", SceneLoadSet::eRuleNone } }) },
    };

    SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error);
    ASSERT_TRUE(lease.isValid()) << error;
    std::vector<PXR_NS::SdfPath> prims;
    for (const PXR_NS::UsdPrim& prim : lease.getStage()->TraverseAll()) {
        prims.push_back(prim.GetPath());
    }
    ASSERT_GT(prims.size(), (std::size_t)city.getNumBuildings());

    for (std::size_t i = 0; i < pairs.size(); ++i) {
        const SceneLoadSetPtr united = SceneLoadSet::unite(pairs[i].first, pairs[i].second);
        const PXR_NS::UsdStageLoadRules a = SceneOps::getLoadRules(pairs[i].first.get());
        const PXR_NS::UsdStageLoadRules b = SceneOps::getLoadRules(pairs[i].second.get());
        const PXR_NS::UsdStageLoadRules u = SceneOps::getLoadRules(united.get());
        int loaded = 0;
        for (const PXR_NS::SdfPath& path : prims) {
            const bool either = a.IsLoaded(path) || b.IsLoaded(path);
            EXPECT_EQ(u.IsLoaded(path), either) << "pair " << i << " at " << path.GetString();
            loaded += either ? 1 : 0;
        }
        EXPECT_LT(loaded, (int)prims.size()) << "pair " << i;
        EXPECT_EQ(*united, *SceneLoadSet::unite(pairs[i].second, pairs[i].first)) << "pair " << i;
    }
}

TEST(SceneLoadSetUnite, EverythingWins)
{
    const SceneLoadSetPtr some = loadingOnly({ "/World/Block_0" });

    EXPECT_FALSE(SceneLoadSet::unite(SceneLoadSetPtr(), some));
    EXPECT_FALSE(SceneLoadSet::unite(some, SceneLoadSetPtr()));
    EXPECT_FALSE(SceneLoadSet::unite(some, std::make_shared<const SceneLoadSet>()));
    EXPECT_FALSE(SceneLoadSet::unite(withRules({ { "/World", SceneLoadSet::eRuleNone } }), withRules({ { "/World", SceneLoadSet::eRuleAll } })));
    const SceneLoadSetPtr same = SceneLoadSet::unite(some, loadingOnly({ "/World/Block_0" }));
    ASSERT_TRUE(bool(same));
    EXPECT_EQ(*same, *some);
}

class SceneInputContextTest
    : public BaseTest {
protected:
    std::shared_ptr<SceneTestContextProbe> probe(NodePtr* node,
                                                 const NodePtr& inputA = NodePtr(),
                                                 const NodePtr& inputB = NodePtr())
    {
        *node = createNode(QString::fromUtf8(kTestPluginIDSceneContextProbe));
        EXPECT_TRUE(bool(*node));
        if (!*node) {
            return std::shared_ptr<SceneTestContextProbe>();
        }
        if (inputA) {
            EXPECT_TRUE((*node)->connectInput(inputA, 0));
        }
        if (inputB) {
            EXPECT_TRUE((*node)->connectInput(inputB, 1));
        }

        return std::dynamic_pointer_cast<SceneTestContextProbe>((*node)->getEffectInstance());
    }

    static void evaluate(const NodePtr& node,
                         const SceneEvaluationContext& context)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), context), &payload, &error), EffectInstance::eRenderRoIRetCodeOk) << error;
    }

    static SceneEvaluationContext viewerContext()
    {
        return SceneEvaluationContext(SceneEvaluationContext::makeId(), loadingOnly({ "/Grp/World/Block_0" }), std::make_shared<SceneLoadReach>());
    }
};

TEST_F(SceneInputContextTest, AnIdentityNodePassesItsOwnContextOn)
{
    NodePtr sourceNode, identityNode, equalNode;
    std::shared_ptr<SceneTestContextProbe> source = probe(&sourceNode);
    std::shared_ptr<SceneTestContextProbe> identity = probe(&identityNode, sourceNode);
    ASSERT_TRUE(source && identity);
    const SceneEvaluationContext context = viewerContext();

    evaluate(identityNode, context);
    std::vector<SceneEvaluationContext> seen = source->getSeenContexts();
    ASSERT_EQ(seen.size(), 1u);
    EXPECT_EQ(seen[0].id, context.id);
    EXPECT_EQ(seen[0].loadSet.get(), context.loadSet.get());
    EXPECT_EQ(seen[0].reach.get(), context.reach.get());
    const std::vector<SceneEvaluationContext> inputs = identity->getSeenInputContexts();
    ASSERT_FALSE(inputs.empty());
    EXPECT_EQ(inputs[0].loadSet.get(), context.loadSet.get());
    EXPECT_EQ(inputs[0].reach.get(), context.reach.get());

    // An equal set, not the same object, maps nothing either.
    std::shared_ptr<SceneTestContextProbe> equal = probe(&equalNode, sourceNode);
    ASSERT_TRUE(bool(equal));
    equal->inputLoadSet = [](const SceneLoadSetPtr&) { return loadingOnly({ "/Grp/World/Block_0" }); };
    source->clearSeen();
    evaluate(equalNode, context);
    seen = source->getSeenContexts();
    ASSERT_EQ(seen.size(), 1u);
    EXPECT_EQ(seen[0].id, context.id);
    EXPECT_EQ(seen[0].loadSet.get(), context.loadSet.get());
    EXPECT_EQ(seen[0].reach.get(), context.reach.get());
}

TEST_F(SceneInputContextTest, AMappedInputsReachComesBackMapped)
{
    NodePtr sourceNode, mappingNode;
    std::shared_ptr<SceneTestContextProbe> source = probe(&sourceNode);
    std::shared_ptr<SceneTestContextProbe> mapping = probe(&mappingNode, sourceNode);
    ASSERT_TRUE(source && mapping);
    const SceneLoadSetPtr inputSet = loadingOnly({ "/World/Block_0" });
    source->reachToAdd = { "/World/Block_0/B_1" };
    mapping->inputLoadSet = [inputSet](const SceneLoadSetPtr&) { return inputSet; };
    mapping->reachPrefix = "/Grp";
    const SceneEvaluationContext context = viewerContext();

    evaluate(mappingNode, context);
    const std::vector<SceneEvaluationContext> seen = source->getSeenContexts();
    ASSERT_EQ(seen.size(), 1u);
    EXPECT_NE(seen[0].id, context.id);
    EXPECT_NE(seen[0].id, 0u);
    ASSERT_TRUE(bool(seen[0].loadSet));
    EXPECT_EQ(*seen[0].loadSet, *inputSet);
    ASSERT_TRUE(bool(seen[0].reach));
    EXPECT_NE(seen[0].reach.get(), context.reach.get());
    EXPECT_EQ(seen[0].reach->getPrefixes(), std::vector<std::string>({ "/World/Block_0/B_1" }));
    EXPECT_EQ(context.reach->getPrefixes(), std::vector<std::string>({ "/Grp/World/Block_0/B_1" }));
    const std::vector<SceneEvaluationContext> inputs = mapping->getSeenInputContexts();
    ASSERT_FALSE(inputs.empty());
    EXPECT_EQ(inputs[0].id, seen[0].id);
    EXPECT_EQ(inputs[0].reach.get(), seen[0].reach.get());

    source->clearSeen();
    evaluate(mappingNode, context);
    ASSERT_EQ(source->getSeenContexts().size(), 1u);
    EXPECT_EQ(source->getSeenContexts()[0].id, seen[0].id);

    // Without a reach to gather into, the input gathers none.
    source->clearSeen();
    evaluate(mappingNode, SceneEvaluationContext(context.id, context.loadSet));
    ASSERT_EQ(source->getSeenContexts().size(), 1u);
    EXPECT_EQ(source->getSeenContexts()[0].id, seen[0].id);
    EXPECT_FALSE(source->getSeenContexts()[0].reach);
}

TEST_F(SceneInputContextTest, ANodeReachedThroughAMappingAndDirectlyKeepsTwoSlots)
{
    NodePtr sourceNode, mappingNode, topNode;
    std::shared_ptr<SceneTestContextProbe> source = probe(&sourceNode);
    std::shared_ptr<SceneTestContextProbe> mapping = probe(&mappingNode, sourceNode);
    std::shared_ptr<SceneTestContextProbe> top = probe(&topNode, mappingNode, sourceNode);
    ASSERT_TRUE(source && mapping && top);
    mapping->inputLoadSet = [](const SceneLoadSetPtr&) { return loadingOnly({ "/World/Block_0" }); };
    const SceneEvaluationContext context = viewerContext();

    std::vector<U64> firstIds;
    for (int pass = 0; pass < 2; ++pass) {
        source->clearSeen();
        evaluate(topNode, context);
        std::vector<U64> ids;
        for (const SceneEvaluationContext& seen : source->getSeenContexts()) {
            ids.push_back(seen.id);
        }
        std::sort(ids.begin(), ids.end());
        ASSERT_EQ(ids.size(), 2u);
        EXPECT_NE(ids[0], ids[1]);
        EXPECT_TRUE(std::find(ids.begin(), ids.end(), context.id) != ids.end());
        if (pass == 0) {
            firstIds = ids;
        } else {
            EXPECT_EQ(ids, firstIds);
        }
    }
}

TEST(SceneQueryPoolLoadSets, WithPathsKeepsWhatABaseWithNoRootRuleLoads)
{
    CarCity city(2, 3);
    SceneQueryPool pool(1);
    std::string error;
    const SceneLoadSetPtr unloadedBlock = SceneLoadSet::minimal({ { "/World/Block_1", SceneLoadSet::eRuleNone } });
    const SceneLoadSetPtr united = SceneLoadSet::unite(loadingOnly({ "/World/Block_0" }), withRules({ { "/World/Block_1", SceneLoadSet::eRuleNone } }));

    for (const SceneLoadSetPtr& base : { unloadedBlock, united }) {
        ASSERT_TRUE(bool(base));
        ASSERT_TRUE(std::none_of(base->getEntries().begin(), base->getEntries().end(), [](const SceneLoadSet::Entry& entry) {
            return entry.path == "/";
        }));
        const SceneLoadSetPtr set = SceneLoadSet::withPaths(base, { carPath(1, 0) });
        ASSERT_TRUE(bool(set));
        {
            SceneQueryPool::Lease lease = pool.borrow(city.payload(), set, &error);
            ASSERT_TRUE(lease.isValid()) << error;
            EXPECT_EQ(city.openedBuildings(), 4);
            EXPECT_TRUE(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_0/B_2")).IsLoaded());
            EXPECT_TRUE(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_1/B_0")).IsLoaded());
            EXPECT_FALSE(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_1/B_1")).IsLoaded());
        }
        pool.releaseIdle();
    }
}

TEST(SceneQueryPoolLoadSets, AnOnlyRuleUnderEverythingKeepsItsSiblingsUnloaded)
{
    CarCity city(2, 3);
    SceneQueryPool pool(1);
    std::string error;
    const std::vector<SceneLoadSetPtr> sets = {
        withRules({ { "/World/Block_0", SceneLoadSet::eRuleOnly }, { "/World/Block_0/B_1", SceneLoadSet::eRuleAll } }),
        withRules({ { "/", SceneLoadSet::eRuleAll }, { "/World/Block_0", SceneLoadSet::eRuleOnly }, { "/World/Block_0/B_1", SceneLoadSet::eRuleAll } }),
    };

    for (std::size_t i = 0; i < sets.size(); ++i) {
        PXR_NS::UsdStageLoadRules rules = SceneOps::getLoadRules(sets[i].get());
        PXR_NS::UsdStageLoadRules minimized = rules;
        minimized.Minimize();
        for (const PXR_NS::UsdStageLoadRules* r : { &rules, &minimized }) {
            EXPECT_TRUE(r->IsLoaded(PXR_NS::SdfPath("/World/Block_0/B_1"))) << "set " << i;
            EXPECT_FALSE(r->IsLoaded(PXR_NS::SdfPath("/World/Block_0/B_0"))) << "set " << i;
            EXPECT_TRUE(r->IsLoaded(PXR_NS::SdfPath("/World/Block_1/B_0"))) << "set " << i;
        }
        {
            SceneQueryPool::Lease lease = pool.borrow(city.payload(), sets[i], &error);
            ASSERT_TRUE(lease.isValid()) << error;
            EXPECT_EQ(city.openedBuildings(), 4) << "set " << i;
        }
        pool.releaseIdle();
    }
}

namespace {
SceneLoadSetPtr
masked(const std::vector<SceneLoadSet::Entry>& entries,
       const SceneLoadSet::Masks& masks)
{
    return std::make_shared<const SceneLoadSet>(entries, masks);
}

SceneLoadSet::Masks
populating(const std::vector<std::string>& paths)
{
    SceneLoadSet::Masks masks;
    masks.populationMasked = true;
    masks.populationPaths = paths;

    return masks;
}

SceneLoadSet::Masks
muting(const std::vector<std::string>& layers)
{
    SceneLoadSet::Masks masks;
    masks.mutedLayers = layers;

    return masks;
}

SceneLoadSet::Masks
fallingBack(const SceneLoadSet::VariantFallbacks& fallbacks)
{
    SceneLoadSet::Masks masks;
    masks.variantFallbacks = fallbacks;

    return masks;
}
} // anonymous namespace

TEST(SceneLoadSetMasks, EachMaskTellsSetsApart)
{
    const std::vector<SceneLoadSet::Entry> rules = SceneLoadSet::none().getEntries();
    const SceneLoadSetPtr plain = masked(rules, SceneLoadSet::Masks());
    const std::vector<SceneLoadSetPtr> sets = {
        plain,
        masked(rules, populating({ "/a" })),
        masked(rules, populating({ "/b" })),
        masked(rules, populating({})),
        masked(rules, muting({ "a.usda" })),
        masked(rules, fallingBack({ { "shadingVariant", { "red" } } })),
        masked(rules, fallingBack({ { "shadingVariant", { "red", "blue" } } })),
    };
    for (std::size_t i = 0; i < sets.size(); ++i) {
        for (std::size_t j = 0; j < sets.size(); ++j) {
            EXPECT_EQ(i == j, *sets[i] == *sets[j]) << i << " " << j;
            if (i != j) {
                EXPECT_NE(sets[i]->getHash(), sets[j]->getHash()) << i << " " << j;
            }
        }
    }
    EXPECT_EQ(*plain, SceneLoadSet::none());
    EXPECT_EQ(*masked(rules, populating({ "/b", "/a" })), *masked(rules, populating({ "/a", "/b", "/a/c" })));
}

TEST(SceneLoadSetMasks, OnlyASetWithNoRuleAndNoMaskIncludesEverything)
{
    const std::vector<SceneLoadSet::Entry> noRules;
    EXPECT_TRUE(SceneLoadSet().includesEverything());
    EXPECT_FALSE(masked(noRules, populating({ "/a" }))->includesEverything());
    EXPECT_FALSE(masked(noRules, populating({}))->includesEverything());
    EXPECT_FALSE(masked(noRules, muting({ "a.usda" }))->includesEverything());
    EXPECT_FALSE(masked(noRules, fallingBack({ { "v", { "x" } } }))->includesEverything());
    // The root populates every prim.
    EXPECT_TRUE(masked(noRules, populating({ "/", "/a" }))->includesEverything());

    SceneEvaluationContext context;
    context.loadSet = masked(noRules, populating({ "/a" }));
    EXPECT_FALSE(context.includesEverything());
    EXPECT_FALSE(SceneLoadSet::withMasks(SceneLoadSetPtr(), SceneLoadSet::Masks()));
    EXPECT_TRUE(bool(SceneLoadSet::withMasks(SceneLoadSetPtr(), muting({ "a.usda" }))));
}

TEST(SceneLoadSetMasks, UniteCombinesEachMaskByItsRule)
{
    const std::vector<SceneLoadSet::Entry> rules = SceneLoadSet::none().getEntries();

    const SceneLoadSetPtr populations = SceneLoadSet::unite(masked(rules, populating({ "/a" })), masked(rules, populating({ "/b" })));
    ASSERT_TRUE(bool(populations));
    EXPECT_TRUE(populations->hasPopulationMask());
    EXPECT_EQ(std::vector<std::string>({ "/a", "/b" }), populations->getPopulationPaths());
    EXPECT_FALSE(SceneLoadSet::unite(masked(std::vector<SceneLoadSet::Entry>(), populating({ "/a" })), SceneLoadSetPtr()));
    const SceneLoadSetPtr unmasked = SceneLoadSet::unite(masked(rules, populating({ "/a" })), masked(rules, muting({})));
    ASSERT_TRUE(bool(unmasked));
    EXPECT_FALSE(unmasked->hasPopulationMask());

    const SceneLoadSetPtr mutes = SceneLoadSet::unite(masked(rules, muting({ "a.usda", "b.usda" })), masked(rules, muting({ "b.usda", "c.usda" })));
    ASSERT_TRUE(bool(mutes));
    EXPECT_EQ(std::vector<std::string>({ "b.usda" }), mutes->getMutedLayers());

    const SceneLoadSetPtr fallbacks = SceneLoadSet::unite(masked(rules, fallingBack({ { "shading", { "red" } }, { "lod", { "low" } }, { "only", { "x" } } })),
                                                          masked(rules, fallingBack({ { "shading", { "red" } }, { "lod", { "high" } } })));
    ASSERT_TRUE(bool(fallbacks));
    EXPECT_EQ(SceneLoadSet::VariantFallbacks({ { "shading", { "red" } } }), fallbacks->getVariantFallbacks());

    // Rules that load everything keep the masks.
    const SceneLoadSetPtr loadsAll = SceneLoadSet::unite(masked(rules, muting({ "a.usda" })), masked(std::vector<SceneLoadSet::Entry>(), muting({ "a.usda" })));
    ASSERT_TRUE(bool(loadsAll));
    EXPECT_TRUE(loadsAll->getEntries().empty());
    EXPECT_EQ(std::vector<std::string>({ "a.usda" }), loadsAll->getMutedLayers());
}

TEST(SceneLoadSetMasks, WithPathsAndMinimalKeepTheMasks)
{
    SceneLoadSet::Masks masks = populating({ "/a" });
    masks.mutedLayers.push_back("a.usda");
    masks.variantFallbacks["shading"] = std::vector<std::string>({ "red" });
    const SceneLoadSetPtr base = masked(SceneLoadSet::none().getEntries(), masks);

    const SceneLoadSetPtr widened = SceneLoadSet::withPaths(base, { "/a/b" });
    ASSERT_TRUE(bool(widened));
    EXPECT_EQ(base->getMasks(), widened->getMasks());
    EXPECT_NE(base->getEntries(), widened->getEntries());

    const SceneLoadSetPtr minimal = SceneLoadSet::minimal(std::vector<SceneLoadSet::Entry>(), masks);
    ASSERT_TRUE(bool(minimal));
    EXPECT_EQ(base->getMasks(), minimal->getMasks());
}

TEST(SceneLoadSetMasks, MaskChangedPathsNameWhatAMaskEditReaches)
{
    const std::vector<SceneLoadSet::Entry> rules = SceneLoadSet::none().getEntries();
    const SceneLoadSetPtr a = masked(rules, populating({ "/a", "/b" }));
    const SceneLoadSetPtr ab = masked(rules, populating({ "/a", "/b/c" }));

    EXPECT_TRUE(SceneLoadSet::getMaskChangedPaths(a.get(), a.get()).empty());
    EXPECT_EQ(std::vector<std::string>({ "/b" }), SceneLoadSet::getMaskChangedPaths(a.get(), ab.get()));
    EXPECT_EQ(std::vector<std::string>({ "/" }), SceneLoadSet::getMaskChangedPaths(a.get(), nullptr));
    EXPECT_EQ(std::vector<std::string>({ "/" }), SceneLoadSet::getMaskChangedPaths(masked(rules, muting({ "x" })).get(), nullptr));
    // The rules alone differ: no mask changed.
    EXPECT_TRUE(SceneLoadSet::getMaskChangedPaths(loading({ "/x" }).get(), loading({ "/y" }).get()).empty());
}

TEST(SceneLoadSetMasks, TheUsdConversionsGiveTheMaskAndTheMutes)
{
    EXPECT_EQ(PXR_NS::UsdStagePopulationMask::All(), SceneOps::toPopulationMask(nullptr));
    EXPECT_EQ(PXR_NS::UsdStagePopulationMask::All(), SceneOps::toPopulationMask(loading({ "/x" }).get()));

    const SceneLoadSetPtr set = masked(std::vector<SceneLoadSet::Entry>(), populating({ "/World/B", "/World/A" }));
    const PXR_NS::UsdStagePopulationMask mask = SceneOps::toPopulationMask(set.get());
    EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/World/A"), PXR_NS::SdfPath("/World/B") }), mask.GetPaths());
    EXPECT_TRUE(SceneOps::toPopulationMask(masked(std::vector<SceneLoadSet::Entry>(), populating({})).get()).IsEmpty());

    EXPECT_TRUE(SceneOps::toMuteList(nullptr).empty());
    EXPECT_EQ(std::vector<std::string>({ "a.usda", "b.usda" }), SceneOps::toMuteList(masked(std::vector<SceneLoadSet::Entry>(), muting({ "b.usda", "a.usda", "a.usda" })).get()));
}

TEST(SceneLoadSetMasks, MovedRulesKeepTheMasksThatNameNoPrim)
{
    SceneLoadSet::Masks masks = populating({ "/Target" });
    masks.mutedLayers.push_back("a.usda");
    masks.variantFallbacks["shading"] = std::vector<std::string>({ "red" });
    const SceneLoadSetPtr set = SceneLoadSet::withPaths(masked(SceneLoadSet::none().getEntries(), masks), { "/Target/x" });

    const SceneLoadSetPtr mapped = SceneOps::mapReferenceLoadSet(set, "/Target", "/Source");
    ASSERT_TRUE(bool(mapped));
    EXPECT_FALSE(mapped->hasPopulationMask());
    EXPECT_EQ(masks.mutedLayers, mapped->getMutedLayers());
    EXPECT_EQ(masks.variantFallbacks, mapped->getVariantFallbacks());
}

TEST(SceneQueryPoolMasks, APopulationMaskOpensOnlyThePopulatedPayloads)
{
    PoolCity city(2, 2);
    SceneQueryPool pool(2);
    std::string error;
    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), masked(std::vector<SceneLoadSet::Entry>(), populating({ "/World/Block_1" })), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b1_0.usda", "b1_1.usda" }));
        EXPECT_FALSE(bool(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_0"))));
        EXPECT_TRUE(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_1/B_0")).IsLoaded());
    }
    pool.releaseIdle();
    {
        // Rules and a mask together: only the loaded payload inside the mask opens.
        std::vector<SceneLoadSet::Entry> rules = loading({ "/World/Block_0/B_1", "/World/Block_1/B_0" })->getEntries();
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), masked(rules, populating({ "/World/Block_1" })), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b1_0.usda" }));
    }
}

TEST(SceneQueryPoolMasks, AnotherMaskReusesTheIdleStage)
{
    PoolCity city(2, 1);
    SceneQueryPool pool(2);
    std::string error;
    PXR_NS::UsdStage* first = nullptr;
    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), masked(std::vector<SceneLoadSet::Entry>(), populating({ "/World/Block_0" })), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        first = lease.getStage().operator->();
    }
    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), masked(std::vector<SceneLoadSet::Entry>(), populating({ "/World/Block_1" })), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(first, lease.getStage().operator->());
        EXPECT_FALSE(bool(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_0"))));
        EXPECT_TRUE(bool(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_1/B_0"))));
    }
    {
        // A borrow for everything gets every prim back.
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_TRUE(bool(lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Block_0/B_0"))));
    }
}

TEST(SceneStageStop, AStopBetweenLoadBatchesLeavesTheAppliedSetAsTheStageHolds)
{
    PoolCity city(2, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    stage.sync(city.payload());
    const SceneLoadSetPtr target = loading({ "/World/Block_0", "/World/Block_1/B_0" });

    int asked = 0;
    bool stopped = false;
    stage.applyLoadSet(target, [&asked]() { return ++asked > 1; }, &stopped);

    EXPECT_TRUE(stopped);
    ASSERT_TRUE(stage.getAppliedLoadSet() != nullptr);
    ASSERT_TRUE(stage.getLoadSet() != nullptr);
    EXPECT_TRUE(*stage.getAppliedLoadSet() == *stage.getLoadSet());
    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda" }));

    stopped = true;
    EXPECT_TRUE(stage.applyLoadSet(target, std::function<bool()>(), &stopped));
    EXPECT_FALSE(stopped);
    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda", "b1_0.usda" }));
}

TEST(SceneStageStop, AStopBeforeSyncLeavesThePayloadUnchanged)
{
    PoolCity first(1, 1);
    PoolCity second(1, 2);
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    stage.sync(first.payload());
    const std::vector<std::string> before = SceneOps::getSubLayerPaths(stage.getPayload());

    bool stopped = false;
    const ScenePayload other = second.payload();
    EXPECT_FALSE(stage.sync(other, []() { return true; }, &stopped));

    EXPECT_TRUE(stopped);
    EXPECT_EQ(SceneOps::getSubLayerPaths(stage.getPayload()), before);
    EXPECT_FALSE(stage.isSyncedTo(other));
    EXPECT_TRUE(stage.sync(other));
    EXPECT_TRUE(stage.isSyncedTo(other));
}

namespace {
using namespace SlowSceneTest;

std::function<bool()>
abortingAt(Clock::time_point when)
{
    return [when]() { return Clock::now() >= when; };
}

bool
neverAborted()
{
    return false;
}

// Holds the first build that reaches its sync until open(); later builds pass.
class BuildGate {
public:
    std::function<void()> hook()
    {
        return [this]() {
            std::unique_lock<std::mutex> lock(_mutex);
            if (++_arrived == 1) {
                _opened.wait(lock, [this]() { return _open; });
            }
        };
    }

    bool isHolding() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return (_arrived > 0) && !_open;
    }

    void open()
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _open = true;
        }
        _opened.notify_all();
    }

private:
    mutable std::mutex _mutex;
    std::condition_variable _opened;
    int _arrived = 0;
    bool _open = false;
};

// Opens the gate when it goes, so that a failed assertion does not leave the pool's destructor
// waiting on a held build.
class GateOpener {
public:
    explicit GateOpener(BuildGate& gate)
        : _gate(gate)
    {
    }

    ~GateOpener()
    {
        _gate.open();
    }

private:
    BuildGate& _gate;
};
} // anonymous namespace

TEST(SceneQueryPoolAbort, AbortReturnsWithinBound)
{
    const SlowPayloads& slow = SlowPayloads::get();
    ASSERT_GE(toMs(slow.composeTime), kMinCompose.count()) << slow.describe();
    SceneQueryPool pool(2);
    std::string error;

    const Clock::time_point abortAt = Clock::now() + kAbortAfter;
    SceneQueryPool::Lease lease = pool.borrow(slow.payload, SceneLoadSetPtr(), &error, abortingAt(abortAt));
    const long long latency = toMs(Clock::now() - abortAt);

    EXPECT_TRUE(lease.wasAborted());
    EXPECT_FALSE(lease.isValid());
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_LE(latency, kCancelBound.count()) << "borrow() returned " << latency << " ms after the abort";
    EXPECT_EQ(pool.getNumBuilding(), 1u) << "the build was over before the abort: " << slow.describe();
    EXPECT_EQ(pool.getNumBuildsStarted(), 1u);
}

TEST(SceneQueryPoolAbort, AbandonedBuildIsPooled)
{
    const SlowPayloads& slow = SlowPayloads::get();
    ASSERT_GE(toMs(slow.composeTime), kMinCompose.count()) << slow.describe();
    SceneQueryPool pool(2);
    std::string error;

    {
        SceneQueryPool::Lease lease = pool.borrow(slow.payload, SceneLoadSetPtr(), &error, abortingAt(Clock::now() + kAbortAfter));
        ASSERT_TRUE(lease.wasAborted());
    }
    ASSERT_TRUE(waitUntil([&pool]() { return pool.getNumBuilding() == 0; })) << "the abandoned build never finished";
    EXPECT_EQ(pool.getNumIdle(), 1u);

    const Clock::time_point start = Clock::now();
    SceneQueryPool::Lease lease = pool.borrow(slow.payload, SceneLoadSetPtr(), &error, neverAborted);
    const long long took = toMs(Clock::now() - start);

    ASSERT_TRUE(lease.isValid()) << error;
    EXPECT_FALSE(lease.wasAborted());
    EXPECT_TRUE(slow.isComplete(lease.getStage()));
    EXPECT_EQ(pool.getNumBuildsStarted(), 1u);
    EXPECT_EQ(pool.getNumIdle(), 0u);
    EXPECT_LT(took, kCancelBound.count()) << "taking the pooled stage took " << took << " ms";
}

TEST(SceneQueryPoolAbort, LaterBorrowerAdoptsAbandonedBuild)
{
    const SlowPayloads& slow = SlowPayloads::get();
    ASSERT_GE(toMs(slow.composeTime), kMinCompose.count()) << slow.describe();
    SceneQueryPool pool(2);
    std::string error;

    {
        SceneQueryPool::Lease lease = pool.borrow(slow.payload, SceneLoadSetPtr(), &error, abortingAt(Clock::now() + kAbortAfter));
        ASSERT_TRUE(lease.wasAborted());
    }
    ASSERT_EQ(pool.getNumBuilding(), 1u) << "the build was over before the second borrow: " << slow.describe();

    SceneQueryPool::Lease lease = pool.borrow(slow.payload, SceneLoadSetPtr(), &error, neverAborted);

    ASSERT_TRUE(lease.isValid()) << error;
    EXPECT_FALSE(lease.wasAborted());
    EXPECT_TRUE(slow.isComplete(lease.getStage()));
    EXPECT_EQ(pool.getNumBuildsStarted(), 1u);
    EXPECT_EQ(pool.getNumBuilding(), 0u);
}

TEST(SceneQueryPoolAbort, LiveBorrowersBuildInParallel)
{
    const SlowPayloads& slow = SlowPayloads::get();
    ASSERT_GE(toMs(slow.composeTime), kMinCompose.count()) << slow.describe();
    SceneQueryPool pool(2);

    struct Outcome {
        bool valid = false;
        bool complete = false;
        bool waited = false;
        PXR_NS::UsdStage* stage = nullptr;
        std::string error;
    };
    Outcome outcomes[2];
    std::atomic<int> borrowed(0);
    // Each holds its lease until both have one, so neither can take the other's stage once given back.
    const std::function<void(Outcome*)> borrowOne = [&pool, &slow, &borrowed](Outcome* outcome) {
        SceneQueryPool::Lease lease = pool.borrow(slow.payload, SceneLoadSetPtr(), &outcome->error, neverAborted);
        outcome->valid = lease.isValid();
        outcome->complete = outcome->valid && slow.isComplete(lease.getStage());
        outcome->stage = lease.getStage().operator->();
        ++borrowed;
        outcome->waited = waitUntil([&borrowed]() { return borrowed.load() == 2; });
    };
    std::thread first(borrowOne, &outcomes[0]);
    // The second borrows while the first build runs, so that it could join it.
    const bool firstStarted = waitUntil([&pool, &borrowed]() { return (pool.getNumBuilding() == 1) || (borrowed.load() > 0); });
    const bool firstRunning = firstStarted && (borrowed.load() == 0);
    std::thread second(borrowOne, &outcomes[1]);
    bool sawBoth = false;
    waitUntil([&pool, &borrowed, &sawBoth]() {
        sawBoth = sawBoth || (pool.getNumBuilding() == 2);

        return sawBoth || (borrowed.load() > 0);
    });
    first.join();
    second.join();

    ASSERT_TRUE(firstRunning) << "the first build was over before the second borrow: " << slow.describe();
    EXPECT_TRUE(sawBoth) << "the second borrower did not build its own stage while the first built";
    for (const Outcome& outcome : outcomes) {
        EXPECT_TRUE(outcome.valid) << outcome.error;
        EXPECT_TRUE(outcome.complete);
        EXPECT_TRUE(outcome.waited);
    }
    EXPECT_NE(outcomes[0].stage, outcomes[1].stage);
    EXPECT_EQ(pool.getNumBuildsStarted(), 2u);
    EXPECT_EQ(pool.getNumIdle(), 2u);
}

TEST(SceneQueryPoolAbort, AnAbortedBorrowerStartsNoBuild)
{
    PoolCity city(1, 2);
    SceneQueryPool pool(2);
    std::string error;

    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error, []() { return true; });
        EXPECT_TRUE(lease.wasAborted());
        EXPECT_FALSE(lease.isValid());
        EXPECT_TRUE(error.empty()) << error;
    }
    EXPECT_EQ(pool.getNumBuildsStarted(), 0u);
    EXPECT_EQ(pool.getNumBuilding(), 0u);
    EXPECT_TRUE(city.loadedBuildings().empty());

    PXR_NS::UsdStage* idle = nullptr;
    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        idle = lease.getStage().operator->();
    }
    // A stage composing the payload already is taken however the borrower stands.
    SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error, []() { return true; });
    ASSERT_TRUE(lease.isValid()) << error;
    EXPECT_FALSE(lease.wasAborted());
    EXPECT_EQ(idle, lease.getStage().operator->());
    EXPECT_EQ(pool.getNumBuildsStarted(), 0u);
}

TEST(SceneQueryPoolAbort, ABuildAbandonedBeforeReleaseIdleIsNeitherAdoptedNorPooled)
{
    PoolCity city(1, 2);
    BuildGate gate;
    SceneQueryPool pool(2);
    const GateOpener opener(gate);
    pool.setBuildSyncHookForTests(gate.hook());
    std::string error;

    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error, abortingAt(Clock::now() + kAbortAfter));
        ASSERT_TRUE(lease.wasAborted());
    }
    ASSERT_TRUE(waitUntil([&gate]() { return gate.isHolding(); })) << "the abandoned build never reached its sync";
    pool.releaseIdle();
    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error, neverAborted);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda" }));
    }
    EXPECT_EQ(pool.getNumBuildsStarted(), 2u);
    EXPECT_EQ(pool.getNumBuilding(), 1u);

    gate.open();
    ASSERT_TRUE(waitUntil([&pool]() { return pool.getNumBuilding() == 0; })) << "the abandoned build never ended";
    EXPECT_EQ(pool.getNumBuildsStopped(), 1u) << "the abandoned build was not stopped at its sync";
    EXPECT_EQ(pool.getNumIdle(), 1u);
}

TEST(SceneQueryPoolAbort, StopBuildsEndsAnAbandonedBuild)
{
    PoolCity city(1, 2);
    BuildGate gate;
    SceneQueryPool pool(2);
    const GateOpener opener(gate);
    pool.setBuildSyncHookForTests(gate.hook());
    std::string error;

    {
        SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error, abortingAt(Clock::now() + kAbortAfter));
        ASSERT_TRUE(lease.wasAborted());
    }
    ASSERT_TRUE(waitUntil([&gate]() { return gate.isHolding(); })) << "the abandoned build never reached its sync";
    EXPECT_FALSE(pool.stopBuilds(0)) << "the held build ended before the gate opened";

    gate.open();
    EXPECT_TRUE(pool.stopBuilds(-1));
    EXPECT_EQ(pool.getNumBuildsStopped(), 1u) << "the abandoned build was not stopped at its sync";
    EXPECT_EQ(pool.getNumBuilding(), 0u);
    EXPECT_EQ(pool.getNumIdle(), 0u);
    EXPECT_TRUE(city.loadedBuildings().empty());

    // Built on the calling thread once the builds are stopped.
    SceneQueryPool::Lease lease = pool.borrow(city.payload(), SceneLoadSetPtr(), &error, neverAborted);
    ASSERT_TRUE(lease.isValid()) << error;
    EXPECT_EQ(city.loadedBuildings(), std::vector<std::string>({ "b0_0.usda", "b0_1.usda" }));
    EXPECT_EQ(pool.getNumBuildsStarted(), 1u);
    EXPECT_EQ(pool.getNumBuildsStopped(), 1u);
}
