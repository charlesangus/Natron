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

#include <cstdio>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneClips.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDWriteFiles.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
std::string
numbered(const QTemporaryDir& dir,
         int number)
{
    char name[64];

    std::snprintf(name, sizeof(name), "ball.%04d.usda", number);

    return dir.filePath(QString::fromUtf8(name)).toStdString();
}

// Clip files first to last: /Root/Ball's radius sampled at the file's number, to 10 x it.
void
writeBalls(const QTemporaryDir& dir,
           int first,
           int last)
{
    for (int n = first; n <= last; ++n) {
        std::ofstream out(numbered(dir, n), std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.good());
        out << "#usda 1.0\n\ndef Xform \"Root\"\n{\n    def Sphere \"Ball\"\n    {\n        double radius.timeSamples = {\n            " << n << ": "
            << n * 10 << ",\n        }\n    }\n}\n";
    }
}
} // anonymous namespace

class USDReadSequenceTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        KnobDouble* metersPerUnit = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("metersPerUnit").get());
        ASSERT_TRUE(metersPerUnit != NULL);
        metersPerUnit->setValue(0.01);
    }

    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    template <typename K>
    static K* knob(const NodePtr& node,
                   const char* name)
    {
        return dynamic_cast<K*>(node->getKnobByName(name).get());
    }

    // A reader of the pattern ball.####.usda in dir, with Sequence on.
    NodePtr createSequenceReader(const QTemporaryDir& dir)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));

        if (!reader) {
            return reader;
        }
        KnobFile* file = knob<KnobFile>(reader, kUSDReadParamFile);
        KnobBool* sequence = knob<KnobBool>(reader, "sequence");
        if (!file || !sequence) {
            return NodePtr();
        }
        file->setValue(dir.filePath(QString::fromUtf8("ball.####.usda")).toStdString());
        sequence->setValue(true);

        return reader;
    }

    // The text of reader's own layer, the strongest of its scene, or empty.
    static std::string nodeLayerText(const NodePtr& reader)
    {
        ScenePayload payload;
        std::string error;
        std::string text;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
        const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
        if (layers.empty() || !layers.back().layer) {
            return text;
        }
        layers.back().layer->ExportToString(&text);

        return text;
    }

    // The radius of /Root/Ball at project frame frame, or -1.
    double radiusAtFrame(const NodePtr& reader,
                         double frame)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0)), &payload, &error)) << error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        if (!lease.isValid() || !lease.getStage()) {
            return -1.;
        }
        PXR_NS::UsdPrim prim = lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/Root/Ball"));
        double radius = -1.;
        const double timeCode = SceneOps::frameToTimeCode(payload, frame, getApp()->getProjectFrameRate());
        if (!prim.IsValid() || !prim.GetAttribute(PXR_NS::TfToken("radius")).Get(&radius, PXR_NS::UsdTimeCode(timeCode))) {
            return -1.;
        }

        return radius;
    }
};

TEST_F(USDReadSequenceTest, TenFilesPlayAsOneAnimation)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    NodePtr reader = createSequenceReader(dir);
    ASSERT_TRUE(bool(reader));
    EXPECT_EQ(1, knob<KnobInt>(reader, "startFrame")->getValue());
    EXPECT_EQ(10, knob<KnobInt>(reader, "endFrame")->getValue());

    EXPECT_DOUBLE_EQ(10., radiusAtFrame(reader, 1.));
    EXPECT_DOUBLE_EQ(50., radiusAtFrame(reader, 5.));
    EXPECT_DOUBLE_EQ(100., radiusAtFrame(reader, 10.));
    EXPECT_FALSE(reader->hasPersistentMessage());
}

TEST_F(USDReadSequenceTest, FrameOffsetMovesTheSequence)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    NodePtr reader = createSequenceReader(dir);
    ASSERT_TRUE(bool(reader));
    KnobDouble* frameOffset = knob<KnobDouble>(reader, kUSDReadParamFrameOffset);
    ASSERT_TRUE(frameOffset != NULL);
    frameOffset->setValue(5.);

    // Frame f shows the file numbered f + 5.
    EXPECT_DOUBLE_EQ(60., radiusAtFrame(reader, 1.));
    EXPECT_DOUBLE_EQ(100., radiusAtFrame(reader, 5.));
}

TEST_F(USDReadSequenceTest, ReloadReadsFilesAddedOnDisk)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 5);
    NodePtr reader = createSequenceReader(dir);
    ASSERT_TRUE(bool(reader));
    EXPECT_DOUBLE_EQ(50., radiusAtFrame(reader, 5.));
    EXPECT_DOUBLE_EQ(50., radiusAtFrame(reader, 8.));

    writeBalls(dir, 6, 8);
    KnobButton* reload = knob<KnobButton>(reader, kUSDReadParamReload);
    ASSERT_TRUE(reload != NULL);
    reload->trigger();

    EXPECT_EQ(8, knob<KnobInt>(reader, "endFrame")->getValue());
    EXPECT_DOUBLE_EQ(70., radiusAtFrame(reader, 7.));
    EXPECT_DOUBLE_EQ(80., radiusAtFrame(reader, 8.));
}

TEST_F(USDReadSequenceTest, AMissingFrameIsANodeError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 3);
    writeBalls(dir, 5, 6);
    NodePtr reader = createSequenceReader(dir);
    ASSERT_TRUE(bool(reader));

    ScenePayload payload;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    EXPECT_NE(std::string::npos, error.find("No file numbered 4")) << error;
    EXPECT_TRUE(reader->hasPersistentMessage());

    knob<KnobChoice>(reader, "missingFrames")->setValue((int)SceneClips::eMissingFramesHoldPrevious);
    EXPECT_DOUBLE_EQ(30., radiusAtFrame(reader, 4.));
    EXPECT_DOUBLE_EQ(50., radiusAtFrame(reader, 5.));
}

// Sequence off reads File as one file, as before.
TEST_F(USDReadSequenceTest, SequenceOffReadsOneFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    knob<KnobFile>(reader, kUSDReadParamFile)->setValue(numbered(dir, 1));
    EXPECT_FALSE(knob<KnobBool>(reader, "sequence")->getValue());

    EXPECT_DOUBLE_EQ(10., radiusAtFrame(reader, 5.));
}

TEST_F(USDReadSequenceTest, SequenceOffAuthorsNoClips)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    knob<KnobFile>(reader, kUSDReadParamFile)->setValue(numbered(dir, 1));
    const std::string before = nodeLayerText(reader);
    ASSERT_FALSE(before.empty());
    EXPECT_EQ(std::string::npos, before.find("clips")) << before;

    KnobBool* sequence = knob<KnobBool>(reader, "sequence");
    sequence->setValue(true);
    sequence->setValue(false);
    EXPECT_EQ(before, nodeLayerText(reader));
}

// A single file of a numbered set stays pickable: the sequence dialog only opens with Sequence on.
TEST_F(USDReadSequenceTest, FileDialogPicksSequencesOnlyWithSequenceOn)
{
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    KnobFile* file = knob<KnobFile>(reader, kUSDReadParamFile);
    KnobBool* sequence = knob<KnobBool>(reader, "sequence");
    ASSERT_TRUE(file != NULL);
    ASSERT_TRUE(sequence != NULL);
    EXPECT_FALSE(file->opensSequences());

    sequence->setValue(true);
    EXPECT_TRUE(file->opensSequences());
    sequence->setValue(false);
    EXPECT_FALSE(file->opensSequences());
}

// The generated manifest lives in memory; an export writes it beside the file, which then plays alone.
TEST_F(USDReadSequenceTest, ExportWritesTheClipManifest)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    NodePtr reader = createSequenceReader(dir);
    ASSERT_TRUE(bool(reader));
    ScenePayload scene;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, reader->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &scene, &error)) << error;

    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattenLayers };
    for (USDWrite::ExportModeEnum mode : modes) {
        QTemporaryDir out;
        ASSERT_TRUE(out.isValid());
        ExportSettings settings;
        settings.outputPath = QDir::cleanPath(out.path() + QString::fromUtf8("/shot.usda"));
        settings.exportMode = mode;
        settings.firstFrame = 1;
        settings.lastFrame = 10;
        UsdExport::ExportReport report;
        ASSERT_TRUE(UsdExport::writeScene(scene, settings, &report)) << report.error.toStdString();

        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(settings.outputPath.toStdString());
        ASSERT_TRUE(bool(stage)) << (int)mode;
        PXR_NS::UsdPrim ball = stage->GetPrimAtPath(PXR_NS::SdfPath("/Root/Ball"));
        ASSERT_TRUE(ball.IsValid()) << (int)mode;
        // The clips are on the clip prim, the template's first root prim, which Ball inherits them from.
        PXR_NS::UsdPrim clipPrim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Root"));
        ASSERT_TRUE(clipPrim.IsValid()) << (int)mode;
        PXR_NS::SdfLayerHandle clipsLayer;
        for (const PXR_NS::SdfPrimSpecHandle& spec : clipPrim.GetPrimStack()) {
            if (spec->HasInfo(PXR_NS::UsdTokens->clips)) {
                clipsLayer = spec->GetLayer();
                break;
            }
        }
        ASSERT_TRUE(bool(clipsLayer)) << (int)mode;
        PXR_NS::VtDictionary clips;
        ASSERT_TRUE(PXR_NS::UsdClipsAPI(clipPrim).GetClips(&clips)) << (int)mode;
        bool sawManifest = false;
        for (const std::pair<const std::string, PXR_NS::VtValue>& clipSet : clips) {
            ASSERT_TRUE(clipSet.second.IsHolding<PXR_NS::VtDictionary>());
            const PXR_NS::VtDictionary& info = clipSet.second.UncheckedGet<PXR_NS::VtDictionary>();
            const PXR_NS::VtDictionary::const_iterator manifest = info.find(PXR_NS::UsdClipsAPIInfoKeys->manifestAssetPath.GetString());
            if ((manifest == info.end()) || !manifest->second.IsHolding<PXR_NS::SdfAssetPath>()) {
                continue;
            }
            sawManifest = true;
            const std::string path = manifest->second.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath();
            EXPECT_FALSE(PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(path)) << path;
            const std::string file = PXR_NS::SdfComputeAssetPathRelativeToLayer(clipsLayer, path);
            EXPECT_TRUE(QFileInfo::exists(QString::fromStdString(file))) << file;
        }
        EXPECT_TRUE(sawManifest) << (int)mode;

        PXR_NS::UsdAttribute radius = ball.GetAttribute(PXR_NS::TfToken("radius"));
        double value = -1.;
        EXPECT_TRUE(radius.Get(&value, PXR_NS::UsdTimeCode(1.)));
        EXPECT_DOUBLE_EQ(10., value) << (int)mode;
        EXPECT_TRUE(radius.Get(&value, PXR_NS::UsdTimeCode(5.)));
        EXPECT_DOUBLE_EQ(50., value) << (int)mode;
        EXPECT_TRUE(radius.Get(&value, PXR_NS::UsdTimeCode(10.)));
        EXPECT_DOUBLE_EQ(100., value) << (int)mode;
    }
}
