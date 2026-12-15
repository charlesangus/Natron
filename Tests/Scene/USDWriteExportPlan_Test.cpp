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
#include <cstddef>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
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
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/Nodes/Scene/USDWriteFiles.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include <pxr/usd/sdf/listOp.h>

NATRON_NAMESPACE_USING

namespace {
const char* const kLayerStackScene = NATRON_TESTS_FIXTURES_DIR "/m52-layer-stack.usda";
const char* const kReferencedScene = NATRON_TESTS_FIXTURES_DIR "/m52-referenced.usda";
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
        return planFor(merged, path, USDWrite::eExportModeLayered, true, scene);
    }

    static ExportPlan planFor(const NodePtr& node,
                              const QString& path,
                              USDWrite::ExportModeEnum mode,
                              bool stripLayerBreaks,
                              ScenePayload* scene)
    {
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), scene, &error))
            << error;
        ExportSettings settings;
        settings.outputPath = path;
        settings.exportMode = mode;
        settings.stripLayerBreaks = stripLayerBreaks;

        return planExport(*scene, settings);
    }

    NodePtr readFile(const char* path)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(node));
        KnobFile* file = node ? dynamic_cast<KnobFile*>(node->getKnobByName(kUSDReadParamFile).get()) : NULL;
        EXPECT_TRUE(file != NULL);
        if (!file) {
            return NodePtr();
        }
        file->setValue(std::string(path));

        return node;
    }

    // A USDReference at /Ext over a read of the layer-stack fixture, referencing its Source input:
    // the referenced fixture under a prune, an in-memory stack.
    NodePtr referenceGraph()
    {
        NodePtr main = readFile(kLayerStackScene);
        NodePtr marker = readFile(kReferencedScene);
        NodePtr source = marker ? connected(PLUGINID_NATRON_USDPRUNE, marker) : NodePtr();
        NodePtr reference = main ? connected(PLUGINID_NATRON_USDREFERENCE, main) : NodePtr();
        if (!source || !reference) {
            ADD_FAILURE() << "the reference graph could not be built";

            return NodePtr();
        }
        KnobString* pattern = dynamic_cast<KnobString*>(source->getKnobByName(kUSDPruneParamPrimPattern).get());
        KnobString* primPath = dynamic_cast<KnobString*>(reference->getKnobByName(kSceneParamPrimPath).get());
        KnobChoice* sourceKnob = dynamic_cast<KnobChoice*>(reference->getKnobByName(kUSDReferenceParamSource).get());
        if (!pattern || !primPath || !sourceKnob) {
            ADD_FAILURE() << "a knob of the reference graph is missing";

            return NodePtr();
        }
        pattern->setValue(std::string("/Root/Nothing"));
        primPath->setValue(std::string("/Ext"));
        sourceKnob->setValueFromID("input", 0);
        EXPECT_TRUE(reference->connectInput(source, 1));

        return reference;
    }

    static ExportSettings layeredSettings(const QString& path)
    {
        ExportSettings settings;
        settings.outputPath = path;
        settings.exportMode = USDWrite::eExportModeLayered;

        return settings;
    }

    static std::size_t countSidecars(const ExportPlan& plan,
                                     const QString& output)
    {
        const QRegularExpression sidecar = UsdExportLayout::sidecarNamePattern(QFileInfo(output));
        std::size_t count = 0;
        for (const ExportPlanFile& file : plan.files) {
            if (sidecar.match(QFileInfo(file.path).fileName()).hasMatch()) {
                ++count;
            }
        }

        return count;
    }

    // The asset paths of the references and payloads layer authors.
    static std::vector<std::string> arcAssetPaths(const PXR_NS::SdfLayerRefPtr& layer)
    {
        std::vector<std::string> paths;
        layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
            if (!path.IsPrimPath()) {
                return;
            }
            PXR_NS::SdfReferenceListOp references;
            if (layer->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
                for (const PXR_NS::SdfReference& reference : references.GetAppliedItems()) {
                    paths.push_back(reference.GetAssetPath());
                }
            }
            PXR_NS::SdfPayloadListOp payloads;
            if (layer->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
                for (const PXR_NS::SdfPayload& payload : payloads.GetAppliedItems()) {
                    paths.push_back(payload.GetAssetPath());
                }
            }
        });

        return paths;
    }

    static bool listsFile(const ExportPreview& preview,
                          const char* name)
    {
        for (const std::string& file : preview.externalFiles) {
            if (QString::fromStdString(file).endsWith(QString::fromUtf8(name))) {
                return true;
            }
        }

        return false;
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

// Flattened mode writes the read file's prims into the output: the preview walks the file and
// lists it.
TEST_F(USDWriteExportPlanTest, DescribeFlattenedWalksTheReadFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    reader = readFile(kLayerStackScene);
    ASSERT_TRUE(bool(reader));
    ScenePayload scene;
    const ExportPlan exportPlan = planFor(reader, tmp.path() + QString::fromUtf8("/flat.usda"), USDWrite::eExportModeFlattened, false, &scene);
    ASSERT_TRUE(exportPlan.errors.empty());
    ASSERT_EQ((std::size_t)1, exportPlan.files.size());

    const std::atomic<bool> cancel(false);
    const ExportPreview preview = describeExport(scene, exportPlan, &cancel);
    EXPECT_TRUE(listsFile(preview, "m52-layer-stack.usda"));
    const ExportPreviewRow* geo = find(preview, "/World/Asset/Geo");
    ASSERT_TRUE(geo != NULL);
    EXPECT_FALSE(geo->contextOnly);
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, geo->specifier);
    ASSERT_EQ((std::size_t)1, geo->files.size());
    EXPECT_EQ(exportPlan.files[0].path, geo->files[0]);
    const ExportPreviewSpec* spec = writtenSpec(*geo);
    ASSERT_TRUE(spec != NULL);
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, spec->specifier);
    EXPECT_TRUE(spec->author.lock() == reader);
}

// Flattened mode bakes an in-memory referenced stack at the prim holding the arc.
TEST_F(USDWriteExportPlanTest, DescribeFlattenedShowsAReferencedStackWhereItIsBaked)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reference = referenceGraph();
    ASSERT_TRUE(bool(reference));
    ScenePayload scene;
    const ExportPlan exportPlan = planFor(reference, tmp.path() + QString::fromUtf8("/flat.usda"), USDWrite::eExportModeFlattened, false, &scene);
    ASSERT_TRUE(exportPlan.errors.empty());

    const std::atomic<bool> cancel(false);
    const ExportPreview preview = describeExport(scene, exportPlan, &cancel);
    const ExportPreviewRow* marker = find(preview, "/Ext/Marker");
    ASSERT_TRUE(marker != NULL);
    EXPECT_FALSE(marker->contextOnly);
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, marker->specifier);
    EXPECT_TRUE(find(preview, "/Root/Marker") == NULL) << "the referenced stack's own paths are not written";
    EXPECT_TRUE(listsFile(preview, "m52-referenced.usda"));
}

// Flatten Layers copies an in-memory referenced stack under its class in the one file.
TEST_F(USDWriteExportPlanTest, DescribeFlattenLayersShowsAReferencedStackWhereItIsInlined)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reference = referenceGraph();
    ASSERT_TRUE(bool(reference));
    ScenePayload scene;
    const ExportPlan exportPlan = planFor(reference, tmp.path() + QString::fromUtf8("/shot.usda"), USDWrite::eExportModeFlattenLayers, false, &scene);
    ASSERT_TRUE(exportPlan.errors.empty());
    ASSERT_TRUE(exportPlan.layout.get() != NULL);
    ASSERT_EQ((std::size_t)1, exportPlan.layout->stackOfLayer.size());
    const std::size_t stack = exportPlan.layout->stackOfLayer.begin()->second;

    const std::atomic<bool> cancel(false);
    const ExportPreview preview = describeExport(scene, exportPlan, &cancel);
    const std::string inlined = UsdExportLayout::inlinedStackPrefix(stack).AppendPath(PXR_NS::SdfPath("Root/Marker")).GetString();
    EXPECT_EQ(std::string("/_references/stack") + std::to_string(stack) + "/Root/Marker", inlined);
    const ExportPreviewRow* marker = find(preview, inlined.c_str());
    ASSERT_TRUE(marker != NULL);
    EXPECT_FALSE(marker->contextOnly);
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, marker->specifier);
    ASSERT_EQ((std::size_t)1, marker->files.size());
    EXPECT_EQ(exportPlan.files[0].path, marker->files[0]);
    EXPECT_TRUE(listsFile(preview, "m52-referenced.usda"));
    EXPECT_TRUE(find(preview, "/World/Asset/Geo") != NULL) << "the main read file is flattened in too";
}

TEST_F(USDWriteExportPlanTest, NamedStackPathsReplaceLayerSidecars)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reference = referenceGraph();
    ASSERT_TRUE(bool(reference));
    const QString output = QDir::cleanPath(tmp.path() + QString::fromUtf8("/shot.usda"));
    ScenePayload scene;
    const ExportPlan sidecarPlan = planFor(reference, output, USDWrite::eExportModeLayered, false, &scene);
    ASSERT_TRUE(sidecarPlan.errors.empty());
    ASSERT_TRUE(sidecarPlan.layout.get() != NULL);
    ASSERT_EQ((std::size_t)1, sidecarPlan.layout->stackOfLayer.size());
    const std::string referenced = sidecarPlan.layout->stackOfLayer.begin()->first;
    const UsdExportLayout::WrittenStack& sidecarStack = sidecarPlan.layout->stacks[sidecarPlan.layout->stackOfLayer.begin()->second];
    EXPECT_FALSE(sidecarStack.named);
    EXPECT_TRUE(UsdExportLayout::sidecarNamePattern(QFileInfo(output)).match(QFileInfo(sidecarStack.path).fileName()).hasMatch()) << sidecarStack.path.toStdString();

    ExportSettings settings = layeredSettings(output);
    settings.stackPaths[referenced] = QString::fromUtf8("geo.usdc");
    const QString geo = QDir::cleanPath(tmp.path() + QString::fromUtf8("/geo.usdc"));
    const ExportPlan namedPlan = planExport(scene, settings);
    ASSERT_TRUE(namedPlan.errors.empty()) << namedPlan.errors.front().message.toStdString();
    ASSERT_TRUE(namedPlan.layout.get() != NULL);
    ASSERT_EQ((std::size_t)1, namedPlan.layout->stackOfLayer.count(referenced));
    const UsdExportLayout::WrittenStack& namedStack = namedPlan.layout->stacks[namedPlan.layout->stackOfLayer.at(referenced)];
    EXPECT_TRUE(namedStack.named);
    EXPECT_EQ(geo.toStdString(), namedStack.path.toStdString());
    EXPECT_EQ((std::size_t)1, namedPlan.layout->keep.count(geo));
    bool listed = false;
    for (const ExportPlanFile& file : namedPlan.files) {
        listed = listed || (file.path == geo);
    }
    EXPECT_TRUE(listed);
    EXPECT_EQ(countSidecars(sidecarPlan, output), countSidecars(namedPlan, output) + 1) << "the named stack takes no sidecar";

    UsdExport::ExportReport report;
    ASSERT_TRUE(UsdExport::writeScene(scene, settings, &report)) << report.error.toStdString();
    EXPECT_TRUE(QFileInfo::exists(output));
    EXPECT_TRUE(QFileInfo::exists(geo));
    EXPECT_FALSE(QFileInfo::exists(sidecarStack.path)) << sidecarStack.path.toStdString();
    ASSERT_FALSE(report.files.empty());
    EXPECT_EQ(output.toStdString(), QDir::cleanPath(report.files.front()).toStdString());
    bool reported = false;
    for (const QString& file : report.files) {
        reported = reported || (QDir::cleanPath(file) == geo);
    }
    EXPECT_TRUE(reported);
}

TEST_F(USDWriteExportPlanTest, NamedStackPathCollisionIsError)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reference = referenceGraph();
    ASSERT_TRUE(bool(reference));
    const QString output = QDir::cleanPath(tmp.path() + QString::fromUtf8("/shot.usda"));
    ScenePayload scene;
    const ExportPlan sidecarPlan = planFor(reference, output, USDWrite::eExportModeLayered, false, &scene);
    ASSERT_TRUE(sidecarPlan.layout.get() != NULL);
    ASSERT_EQ((std::size_t)1, sidecarPlan.layout->stackOfLayer.size());
    const std::string referenced = sidecarPlan.layout->stackOfLayer.begin()->first;

    std::vector<ExportSettings> colliding;
    // The output file.
    colliding.push_back(layeredSettings(output));
    colliding.back().stackPaths[referenced] = QString::fromUtf8("shot.usda");
    // Another stack's file, spelt another way.
    colliding.push_back(layeredSettings(output));
    colliding.back().stackPaths[referenced] = QString::fromUtf8("parts/geo.usdc");
    colliding.back().stackPaths["anon:0xother:natron-unmet"] = tmp.path() + QString::fromUtf8("/parts/../parts/geo.usdc");
    // A file the scene reads.
    colliding.push_back(layeredSettings(output));
    colliding.back().stackPaths[referenced] = QString::fromUtf8(kLayerStackScene);

    for (std::size_t i = 0; i < colliding.size(); ++i) {
        const ExportPlan collision = planExport(scene, colliding[i]);
        EXPECT_FALSE(collision.errors.empty()) << i;
        EXPECT_TRUE(collision.layout.get() == NULL) << i;
        EXPECT_TRUE(collision.files.empty()) << i;

        UsdExport::ExportReport report;
        EXPECT_FALSE(UsdExport::writeScene(scene, colliding[i], &report)) << i;
        EXPECT_FALSE(report.error.isEmpty()) << i;
        EXPECT_TRUE(report.files.empty()) << i;
    }
    EXPECT_TRUE(QDir(tmp.path()).entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot).isEmpty()) << "nothing is written";
}

TEST_F(USDWriteExportPlanTest, NamedStackArcsStayRelativeInAbsoluteMode)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reference = referenceGraph();
    ASSERT_TRUE(bool(reference));
    const QString output = QDir::cleanPath(tmp.path() + QString::fromUtf8("/shot.usda"));
    ScenePayload scene;
    const ExportPlan sidecarPlan = planFor(reference, output, USDWrite::eExportModeLayered, false, &scene);
    ASSERT_TRUE(sidecarPlan.layout.get() != NULL);
    ASSERT_EQ((std::size_t)1, sidecarPlan.layout->stackOfLayer.size());
    const std::string referenced = sidecarPlan.layout->stackOfLayer.begin()->first;

    ExportSettings settings = layeredSettings(output);
    settings.pathMode = USDWrite::ePathModeAbsolute;
    settings.stackPaths[referenced] = QString::fromUtf8("parts/geo.usdc");
    UsdExport::ExportReport report;
    ASSERT_TRUE(UsdExport::writeScene(scene, settings, &report)) << report.error.toStdString();
    ASSERT_TRUE(QFileInfo::exists(tmp.path() + QString::fromUtf8("/parts/geo.usdc")));

    PXR_NS::SdfLayerRefPtr written = PXR_NS::SdfLayer::FindOrOpen(output.toStdString());
    ASSERT_TRUE(static_cast<bool>(written));
    const std::vector<std::string> arcs = arcAssetPaths(written);
    bool named = false;
    for (const std::string& arc : arcs) {
        EXPECT_FALSE(PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(arc)) << arc;
        named = named || (arc == "./parts/geo.usdc");
    }
    EXPECT_TRUE(named) << "the arc to the named stack is relative";

    // Absolute mode still applies to the files the scene reads.
    const std::vector<std::string> subLayers = written->GetSubLayerPaths();
    ASSERT_FALSE(subLayers.empty());
    for (const std::string& subLayer : subLayers) {
        EXPECT_TRUE(QDir::isAbsolutePath(QString::fromStdString(subLayer))) << subLayer;
    }
}
