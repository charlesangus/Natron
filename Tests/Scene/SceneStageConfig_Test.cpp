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
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
// /World/A and /World/B load a payload each, /World/A with a "look" variant set nothing selects;
// extra.usda, a sublayer of the root, adds /World/Extra.
class ConfigScene {
public:
    ConfigScene()
    {
        static std::atomic<int> counter(0);

        _dir = std::filesystem::temp_directory_path() / ("scene_stage_config_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
        _dir = std::filesystem::canonical(_dir);
        for (const char* name : { "a", "b" }) {
            std::ofstream payload((_dir / (std::string(name) + ".usda")).string());
            payload << "#usda 1.0\n(\n    defaultPrim = \"Geo\"\n)\ndef Xform \"Geo\"\n{\n    def Cube \"Cube\"\n    {\n    }\n}\n";
        }
        std::ofstream extra((_dir / "extra.usda").string());
        extra << "#usda 1.0\nover \"World\"\n{\n    def Xform \"Extra\"\n    {\n    }\n}\n";
        std::ofstream root((_dir / "root.usda").string());
        root << "#usda 1.0\n(\n    defaultPrim = \"World\"\n    subLayers = [@./extra.usda@]\n)\n"
                "def Xform \"World\"\n{\n"
                "    def Xform \"A\" (\n        prepend payload = @./a.usda@\n        variantSets = \"look\"\n    )\n    {\n"
                "        variantSet \"look\" = {\n            \"red\" {\n            }\n            \"blue\" {\n            }\n        }\n    }\n"
                "    def Xform \"B\" (\n        prepend payload = @./b.usda@\n    )\n    {\n    }\n"
                "}\n";
    }

    ~ConfigScene()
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

    std::string extraIdentifier() const
    {
        return (_dir / "extra.usda").string();
    }

    QString output(const char* name) const
    {
        return QString::fromStdString((_dir / name).string());
    }

private:
    std::filesystem::path _dir;
};

SceneLoadSetPtr
populating(const std::vector<std::string>& paths)
{
    SceneLoadSet::Masks masks;
    masks.populationMasked = true;
    masks.populationPaths = paths;

    return std::make_shared<const SceneLoadSet>(std::vector<SceneLoadSet::Entry>(), masks);
}

SceneLoadSetPtr
configWith(const std::function<void(SceneLoadSet::Masks*)>& edit,
           const std::vector<SceneLoadSet::Entry>& rules = std::vector<SceneLoadSet::Entry>())
{
    SceneLoadSet::Masks masks;
    edit(&masks);

    return std::make_shared<const SceneLoadSet>(rules, masks);
}

bool
hasPrim(const PXR_NS::UsdStageRefPtr& stage,
        const char* path)
{
    return stage && stage->GetPrimAtPath(PXR_NS::SdfPath(path)).IsValid();
}

bool
isLoaded(const PXR_NS::UsdStageRefPtr& stage,
         const char* path)
{
    const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(path)) : PXR_NS::UsdPrim();

    return prim.IsValid() && prim.IsLoaded();
}

const SceneStage::LockedSection kNoLock = [](const std::function<void()>& section) { section(); };
} // anonymous namespace

TEST(SceneStageConfig, AConfigThatIncludesEverythingIsNone)
{
    ConfigScene scene;
    const ScenePayload plain = scene.payload();

    EXPECT_FALSE(SceneOps::getStageConfig(plain));
    EXPECT_FALSE(SceneOps::getStageConfig(SceneOps::withStageConfig(plain, std::make_shared<const SceneLoadSet>())));
    EXPECT_TRUE(SceneOps::withStageConfig(plain, SceneLoadSetPtr()).isSameStack(plain));

    const ScenePayload configured = SceneOps::withStageConfig(plain, populating({ "/World/A" }));
    ASSERT_TRUE(bool(SceneOps::getStageConfig(configured)));
    EXPECT_FALSE(configured.isSameStack(plain));
    EXPECT_NE(configured.getContentHash(), plain.getContentHash());
    EXPECT_TRUE(SceneOps::withStageConfig(configured, SceneLoadSetPtr()).isSameStack(plain));
}

TEST(SceneStageConfig, ComposeAppliesEachSetting)
{
    ConfigScene scene;
    const std::string extra = scene.extraIdentifier();
    const SceneLoadSetPtr config = configWith([&extra](SceneLoadSet::Masks* masks) {
        masks->populationMasked = true;
        masks->populationPaths = { "/World/A", "/World/Extra" };
        masks->mutedLayers = { extra };
        masks->variantFallbacks["look"] = std::vector<std::string>({ "missing", "blue" });
    },
                                              SceneLoadSet::none().getEntries());
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(SceneOps::withStageConfig(scene.payload(), config));
    ASSERT_TRUE(bool(stage));

    EXPECT_TRUE(hasPrim(stage, "/World/A"));
    EXPECT_FALSE(hasPrim(stage, "/World/B"));
    EXPECT_FALSE(hasPrim(stage, "/World/Extra"));
    EXPECT_FALSE(isLoaded(stage, "/World/A"));
    PXR_NS::UsdVariantSet look = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).GetVariantSet("look");
    EXPECT_EQ("blue", look.GetVariantSelection());
}

TEST(SceneStageConfig, AFallbackLayersSelectionIsNoAuthoredOpinion)
{
    ConfigScene scene;
    const auto over = [&scene](bool tagged) {
        const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("over");
        if (tagged) {
            SceneOps::markFallbackLayer(layer);
        }
        PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/World/A"))->SetVariantSelection("look", "red");

        return SceneOps::appendLayer(scene.payload(), layer, tagged ? 2 : 3);
    };
    const SceneLoadSetPtr blue = configWith([](SceneLoadSet::Masks* masks) {
        masks->variantFallbacks["look"] = std::vector<std::string>({ "blue" });
    });

    const ScenePayload tagged = over(true);
    EXPECT_EQ("blue", SceneOps::compose(SceneOps::withStageConfig(tagged, blue))->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).GetVariantSet("look").GetVariantSelection());
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(SceneOps::withStageConfig(tagged, blue)));
    EXPECT_EQ("blue", stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).GetVariantSet("look").GetVariantSelection());

    const ScenePayload authored = over(false);
    EXPECT_EQ("red", SceneOps::compose(SceneOps::withStageConfig(authored, blue))->GetPrimAtPath(PXR_NS::SdfPath("/World/A")).GetVariantSet("look").GetVariantSelection());
}

TEST(SceneStageConfig, ABorrowerAskingForEverythingGetsTheConfiguredStage)
{
    ConfigScene scene;
    const ScenePayload configured = SceneOps::withStageConfig(scene.payload(), populating({ "/World/A" }));
    SceneQueryPool pool(2);
    {
        std::string error;
        SceneQueryPool::Lease lease = pool.borrow(configured, SceneLoadSetPtr(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_TRUE(isLoaded(lease.getStage(), "/World/A"));
        EXPECT_FALSE(hasPrim(lease.getStage(), "/World/B"));
    }
    {
        // A viewer's mask narrows the configured population, never widens it.
        std::string error;
        SceneQueryPool::Lease lease = pool.borrow(configured, populating({ "/World" }), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_TRUE(hasPrim(lease.getStage(), "/World/A"));
        EXPECT_FALSE(hasPrim(lease.getStage(), "/World/B"));
    }
    pool.releaseIdle();
}

TEST(SceneStageConfig, ConfiguredLoadRulesHoldForABorrowerAskingForEverything)
{
    ConfigScene scene;
    const std::vector<SceneLoadSet::Entry> onlyA = SceneLoadSet::withPaths(std::make_shared<const SceneLoadSet>(SceneLoadSet::none()), { "/World/A" })->getEntries();
    const ScenePayload configured = SceneOps::withStageConfig(scene.payload(), std::make_shared<const SceneLoadSet>(onlyA, SceneLoadSet::Masks()));
    SceneQueryPool pool(2);
    {
        std::string error;
        SceneQueryPool::Lease lease = pool.borrow(configured, SceneLoadSetPtr(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_TRUE(isLoaded(lease.getStage(), "/World/A"));
        EXPECT_FALSE(isLoaded(lease.getStage(), "/World/B"));
    }
    pool.releaseIdle();
}

TEST(SceneStageConfig, AViewerStageMasksWithinTheConfig)
{
    ConfigScene scene;
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(stage.sync(scene.payload()));
    EXPECT_TRUE(hasPrim(stage.getStage(), "/World/B"));

    ASSERT_TRUE(stage.sync(SceneOps::withStageConfig(scene.payload(), populating({ "/World/A" }))));
    EXPECT_FALSE(hasPrim(stage.getStage(), "/World/B"));

    SceneLoadSet::Masks masks;
    masks.populationMasked = true;
    masks.populationPaths = { "/World" };
    stage.requestMasks(masks);
    stage.serviceLoads(kNoLock, kNoLock);
    EXPECT_TRUE(hasPrim(stage.getStage(), "/World/A"));
    EXPECT_FALSE(hasPrim(stage.getStage(), "/World/B"));

    // Dropping the configuration brings the viewer's own mask back.
    ASSERT_TRUE(stage.sync(scene.payload()));
    EXPECT_TRUE(hasPrim(stage.getStage(), "/World/B"));
}

TEST(SceneStageConfig, AConfigOnlyChangeLeavesTheStageUnsynced)
{
    ConfigScene scene;
    SceneStage stage(PXR_NS::UsdStage::LoadNone);
    const ScenePayload plain = scene.payload();
    ASSERT_TRUE(stage.sync(plain));
    EXPECT_TRUE(stage.isSyncedTo(plain));

    const ScenePayload onlyA = SceneOps::withStageConfig(plain, populating({ "/World/A" }));
    EXPECT_FALSE(stage.isSyncedTo(onlyA));
    ASSERT_TRUE(stage.sync(onlyA));
    EXPECT_TRUE(stage.isSyncedTo(onlyA));
    EXPECT_TRUE(stage.isSyncedTo(SceneOps::withStageConfig(plain, populating({ "/World/A" }))));

    const ScenePayload onlyB = SceneOps::withStageConfig(plain, populating({ "/World/B" }));
    EXPECT_FALSE(stage.isSyncedTo(onlyB));
    ASSERT_TRUE(stage.sync(onlyB));
    EXPECT_TRUE(hasPrim(stage.getStage(), "/World/B"));
    EXPECT_FALSE(hasPrim(stage.getStage(), "/World/A"));

    EXPECT_FALSE(stage.isSyncedTo(plain));
    ASSERT_TRUE(stage.sync(plain));
    EXPECT_TRUE(stage.isSyncedTo(plain));
}

TEST(SceneStageConfig, AMergeUnitesItsInputsPopulations)
{
    ConfigScene scene;
    const ScenePayload a = SceneOps::withStageConfig(scene.payload(), populating({ "/World/A" }));
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("merge-input");
    PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/World/C"));
    const ScenePayload c = SceneOps::withStageConfig(SceneOps::appendLayer(ScenePayload(), layer, 1), populating({ "/World/C" }));

    const SceneLoadSetPtr merged = SceneOps::getStageConfig(USDMerge::mergeStacks({ a, c }));
    ASSERT_TRUE(bool(merged));
    EXPECT_TRUE(merged->hasPopulationMask());
    EXPECT_EQ(std::vector<std::string>({ "/World/A", "/World/C" }), merged->getPopulationPaths());

    // An input with no configuration populates everything.
    const ScenePayload plain = SceneOps::appendLayer(ScenePayload(), layer, 1);
    const SceneLoadSetPtr widened = SceneOps::getStageConfig(USDMerge::mergeStacks({ a, plain }));
    EXPECT_TRUE(!widened || !widened->hasPopulationMask());
}

TEST(SceneStageConfig, AFlattenedWriteHoldsOnlyTheConfiguredStage)
{
    ConfigScene scene;
    const ScenePayload configured = SceneOps::withStageConfig(scene.payload(), populating({ "/World/A" }));
    ExportSettings settings;
    settings.outputPath = scene.output("flat.usda");
    settings.exportMode = USDWrite::eExportModeFlattened;

    const ExportPlan plan = planExport(configured, settings);
    ASSERT_TRUE(bool(plan.layout)) << (plan.errors.empty() ? std::string() : plan.errors.front().message.toStdString());
    ASSERT_FALSE(plan.layout->stacks.empty());
    const PXR_NS::SdfLayerRefPtr& output = plan.layout->stacks[0].layout.output;
    ASSERT_TRUE(bool(output));
    EXPECT_TRUE(bool(output->GetPrimAtPath(PXR_NS::SdfPath("/World/A"))));
    EXPECT_FALSE(bool(output->GetPrimAtPath(PXR_NS::SdfPath("/World/B"))));
    EXPECT_TRUE(plan.warnings.isEmpty());
}

TEST(SceneStageConfig, ALayeredWriteLeavesMutedFilesOutAndWarns)
{
    ConfigScene scene;
    const std::string extra = scene.extraIdentifier();
    const SceneLoadSetPtr config = configWith([&extra](SceneLoadSet::Masks* masks) {
        masks->populationMasked = true;
        masks->populationPaths = { "/World/A" };
        masks->mutedLayers = { extra };
    });
    ExportSettings settings;
    settings.outputPath = scene.output("layered.usda");
    settings.exportMode = USDWrite::eExportModeLayered;

    const ExportPlan plain = planExport(scene.payload(), settings);
    ASSERT_TRUE(bool(plain.layout));
    EXPECT_TRUE(plain.warnings.isEmpty());

    const ExportPlan plan = planExport(SceneOps::withStageConfig(scene.payload(), config), settings);
    ASSERT_TRUE(bool(plan.layout));
    EXPECT_EQ(2, plan.warnings.size());
    for (const ExportPlanFile& file : plan.files) {
        EXPECT_EQ(file.externalSublayers.end(), std::find(file.externalSublayers.begin(), file.externalSublayers.end(), extra)) << file.path.toStdString();
    }
}
