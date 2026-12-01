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

#include <atomic>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "SceneTestEffect.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kLayerStackScene = NATRON_TESTS_FIXTURES_DIR "/m52-layer-stack.usda";
}

// The lighting-over-landscape graph: Read -> Break -> Prune /World/Cam, merged with a light.
class USDWriteExportPlanTest
    : public BaseTest {
protected:
    NodePtr connected(const char* pluginId,
                      const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginId));
        EXPECT_TRUE(bool(node));
        if (node && input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    void buildGraph()
    {
        reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        ASSERT_TRUE(bool(reader));
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        ASSERT_TRUE(file != NULL);
        file->setValue(std::string(kLayerStackScene));
        brk = connected(PLUGINID_NATRON_USDLAYERBREAK, reader);
        pruned = connected(PLUGINID_NATRON_USDPRUNE, brk);
        key = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
        merged = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
        ASSERT_TRUE(brk && pruned && key && merged);
        KnobString* pattern = dynamic_cast<KnobString*>(pruned->getKnobByName(kUSDPruneParamPrimPattern).get());
        KnobString* primPath = dynamic_cast<KnobString*>(key->getKnobByName(kSceneParamPrimPath).get());
        ASSERT_TRUE(pattern && primPath);
        pattern->setValue(std::string("/World/Cam"));
        primPath->setValue(std::string("/Key"));
        ASSERT_TRUE(merged->connectInput(pruned, 0));
        ASSERT_TRUE(merged->connectInput(key, 1));
    }

    ExportPlan plan(const QString& path,
                    ScenePayload* scene)
    {
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  merged->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), scene, &error))
            << error;
        ExportSettings settings;
        settings.outputPath = path;
        settings.exportMode = USDWrite::eExportModeLayered;
        settings.stripLayerBreaks = true;

        return planExport(*scene, settings);
    }

    static const ExportPreviewRow* find(const ExportPreview& preview,
                                        const char* path)
    {
        for (const ExportPreviewRow& row : preview.rows) {
            if (row.path == PXR_NS::SdfPath(path)) {
                return &row;
            }
        }

        return NULL;
    }

    static const ExportPreviewSpec* writtenSpec(const ExportPreviewRow& row)
    {
        for (const ExportPreviewSpec& spec : row.specs) {
            if (!spec.files.empty()) {
                return &spec;
            }
        }

        return NULL;
    }

    NodePtr reader;
    NodePtr brk;
    NodePtr pruned;
    NodePtr key;
    NodePtr merged;
};

TEST_F(USDWriteExportPlanTest, DescribeAttributesSpecsToNodesAndFiles)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph();
    const QString path = tmp.path() + QString::fromUtf8("/lighting.usda");
    ScenePayload scene;
    const ExportPlan exportPlan = plan(path, &scene);
    ASSERT_TRUE(exportPlan.errors.empty());

    const std::atomic<bool> cancel(false);
    const ExportPreview preview = describeExport(scene, exportPlan, &cancel);
    EXPECT_FALSE(preview.cancelled);
    EXPECT_TRUE(preview.externalFiles.empty());

    for (std::size_t i = 1; i < preview.rows.size(); ++i) {
        EXPECT_TRUE(preview.rows[i - 1].path < preview.rows[i].path) << "rows are sorted by path";
    }

    const ExportPreviewRow* cam = find(preview, "/World/Cam");
    ASSERT_TRUE(cam != NULL);
    EXPECT_FALSE(cam->contextOnly);
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, cam->specifier);
    ASSERT_EQ((std::size_t)1, cam->files.size());
    EXPECT_EQ(exportPlan.files[0].path, cam->files[0]);
    const ExportPreviewSpec* camSpec = writtenSpec(*cam);
    ASSERT_TRUE(camSpec != NULL);
    EXPECT_TRUE(camSpec->author.lock() == pruned);
    EXPECT_EQ(pruned->getFullyQualifiedName(), camSpec->authorName);
    EXPECT_GT(cam->specs.size(), (std::size_t)1) << "the fixture's own def is listed as context";

    const ExportPreviewRow* keyRow = find(preview, "/Key");
    ASSERT_TRUE(keyRow != NULL);
    EXPECT_FALSE(keyRow->contextOnly);
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, keyRow->specifier);
    const ExportPreviewSpec* keySpec = writtenSpec(*keyRow);
    ASSERT_TRUE(keySpec != NULL);
    EXPECT_TRUE(keySpec->author.lock() == key);
    EXPECT_EQ(key->getFullyQualifiedName(), keySpec->authorName);

    const ExportPreviewRow* geo = find(preview, "/World/Asset/Geo");
    ASSERT_TRUE(geo != NULL);
    EXPECT_TRUE(geo->contextOnly);
    EXPECT_TRUE(geo->files.empty());
    EXPECT_TRUE(writtenSpec(*geo) == NULL);
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, geo->specifier);
}

TEST_F(USDWriteExportPlanTest, DescribeStopsOnTheCancelFlag)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    buildGraph();
    ScenePayload scene;
    const ExportPlan exportPlan = plan(tmp.path() + QString::fromUtf8("/lighting.usda"), &scene);

    const std::atomic<bool> cancel(true);
    const ExportPreview preview = describeExport(scene, exportPlan, &cancel);
    EXPECT_TRUE(preview.cancelled);
    EXPECT_TRUE(preview.rows.empty());
}

// Without a break the read file is a written external sublayer: listed, never walked, so none of
// its prims is put down to the written file.
TEST_F(USDWriteExportPlanTest, DescribeListsAWrittenReadFileWithoutWalkingIt)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(file != NULL);
    file->setValue(std::string(kLayerStackScene));
    pruned = connected(PLUGINID_NATRON_USDPRUNE, reader);
    ASSERT_TRUE(bool(pruned));
    KnobString* pattern = dynamic_cast<KnobString*>(pruned->getKnobByName(kUSDPruneParamPrimPattern).get());
    ASSERT_TRUE(pattern != NULL);
    pattern->setValue(std::string("/World/Cam"));
    merged = pruned;
    ScenePayload scene;
    const ExportPlan exportPlan = plan(tmp.path() + QString::fromUtf8("/lighting.usda"), &scene);
    ASSERT_TRUE(exportPlan.errors.empty());

    const std::atomic<bool> cancel(false);
    const ExportPreview preview = describeExport(scene, exportPlan, &cancel);
    EXPECT_FALSE(preview.externalFiles.empty());
    EXPECT_TRUE(find(preview, "/World/Asset/Geo") == NULL) << "the read file's own prims are not walked";
    const ExportPreviewRow* cam = find(preview, "/World/Cam");
    ASSERT_TRUE(cam != NULL);
    EXPECT_FALSE(cam->contextOnly);
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, cam->specifier);
    for (const ExportPreviewSpec& spec : cam->specs) {
        EXPECT_TRUE(spec.author.lock() != reader) << "the reader authors nothing written";
    }
}
