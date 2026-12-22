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
#include <functional>
#include <set>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDDiffWrite.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDSetAttribute.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kReferenceScene = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";
const int kFirstFrame = 1;
const int kLastFrame = 24;

// Base reads scene-reference.usda; Layer reads it again, sets /World/Ball's radius to 4 and
// deactivates /World/Box.
class USDDiffWriteTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        USDDiffWrite::setPrimHookForTests(std::function<void()>());
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    template <typename KNOB>
    static KNOB* getKnob(const NodePtr& node,
                         const char* name)
    {
        return dynamic_cast<KNOB*>(node->getKnobByName(name).get());
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const char* value)
    {
        KnobString* knob = getKnob<KnobString>(node, name);
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(std::string(value));
    }

    NodePtr read()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        KnobFile* file = node ? getKnob<KnobFile>(node, kUSDReadParamFile) : NULL;
        EXPECT_TRUE(file != NULL);
        if (!file) {
            return NodePtr();
        }
        file->setValue(std::string(kReferenceScene));

        return node;
    }

    NodePtr edited()
    {
        NodePtr reader = read();
        NodePtr setAttribute = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
        NodePtr prune = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPRUNE));
        EXPECT_TRUE(reader && setAttribute && prune);
        if (!(reader && setAttribute && prune)) {
            return NodePtr();
        }
        setString(setAttribute, kUSDSetAttributeParamPrimPattern, "/World/Ball");
        setString(setAttribute, kUSDSetAttributeParamAttributeName, "radius");
        KnobChoice* valueType = getKnob<KnobChoice>(setAttribute, kUSDSetAttributeParamValueType);
        EXPECT_TRUE(valueType != NULL);
        if (!valueType) {
            return NodePtr();
        }
        valueType->setValueFromID("double", 0);
        // Changing the type replaces the value knob, so it is looked up only afterwards.
        KnobDouble* value = getKnob<KnobDouble>(setAttribute, kUSDSetAttributeParamValue);
        EXPECT_TRUE(value != NULL);
        if (!value) {
            return NodePtr();
        }
        value->setValue(4.);
        setString(prune, kUSDPruneParamPrimPattern, "/World/Box");
        EXPECT_TRUE(setAttribute->connectInput(reader, 0));
        EXPECT_TRUE(prune->connectInput(setAttribute, 0));

        return prune;
    }

    NodePtr createWriter(const NodePtr& base,
                         const NodePtr& layer,
                         const QString& path)
    {
        NodePtr writer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDDIFFWRITE));
        EXPECT_TRUE(bool(writer));
        if (!writer) {
            return writer;
        }
        if (base) {
            EXPECT_TRUE(writer->connectInput(base, 0));
        }
        if (layer) {
            EXPECT_TRUE(writer->connectInput(layer, 1));
        }
        KnobOutputFile* file = getKnob<KnobOutputFile>(writer, kUSDDiffWriteParamFile);
        KnobChoice* frameRange = getKnob<KnobChoice>(writer, kUSDDiffWriteParamFrameRange);
        KnobInt* first = getKnob<KnobInt>(writer, kUSDDiffWriteParamFirstFrame);
        KnobInt* last = getKnob<KnobInt>(writer, kUSDDiffWriteParamLastFrame);
        EXPECT_TRUE(file && frameRange && first && last);
        if (file && frameRange && first && last) {
            file->setValue(path.toStdString());
            frameRange->setValue((int)USDWrite::eFrameRangeManual);
            first->setValue(kFirstFrame);
            last->setValue(kLastFrame);
        }

        return writer;
    }

    static USDDiffWrite* getWriter(const NodePtr& node)
    {
        return dynamic_cast<USDDiffWrite*>(node->getEffectInstance().get());
    }

    // As the output scheduler runs a write: on a render thread, inside a render abortInfo aborts.
    StatusEnum write(const NodePtr& node,
                     const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfo::create(true, 0))
    {
        StatusEnum status = eStatusFailed;
        TimeLine* timeline = getApp()->getTimeLine().get();
        std::thread renderThread([&]() {
            ParallelRenderArgsSetter frameRenderArgs(kFirstFrame,
                                                     ViewIdx(0),
                                                     false /*isRenderUserInteraction*/,
                                                     false /*isSequential*/,
                                                     abortInfo,
                                                     node,
                                                     0 /*textureIndex*/,
                                                     timeline,
                                                     NodePtr(),
                                                     false /*isAnalysis*/,
                                                     false /*draftMode*/,
                                                     RenderStatsPtr());
            status = getWriter(node)->writeFrameRange(kFirstFrame, kLastFrame, ViewIdx(0));
        });
        renderThread.join();

        return status;
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&message, &type, false);
        }

        return message.toStdString();
    }

    static PXR_NS::UsdStageRefPtr composeOutput(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(kFirstFrame, ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    static std::string exported(const PXR_NS::SdfLayerRefPtr& layer)
    {
        std::string text;
        EXPECT_TRUE(layer && layer->ExportToString(&text));

        return text;
    }

    static std::set<std::string> propertyNames(const PXR_NS::SdfPrimSpecHandle& prim)
    {
        std::set<std::string> names;
        for (const PXR_NS::SdfPropertySpecHandle& property : prim->GetProperties()) {
            names.insert(property->GetName());
        }

        return names;
    }

    static std::set<std::string> childNames(const PXR_NS::SdfPrimSpecHandle& prim)
    {
        std::set<std::string> names;
        for (const PXR_NS::SdfPrimSpecHandle& child : prim->GetNameChildren()) {
            names.insert(child->GetName());
        }

        return names;
    }
};

// The file holds only the edits: an over setting the radius and an over deactivating the pruned
// prim, and no prim the edits leave alone.
TEST_F(USDDiffWriteTest, WritesOnlyTheEdits)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = QDir(dir.path()).filePath(QString::fromUtf8("delta.usda"));
    NodePtr writer = createWriter(read(), edited(), path);
    ASSERT_TRUE(bool(writer));

    ASSERT_EQ(eStatusOK, write(writer)) << messageOf(writer);
    EXPECT_EQ(1u, getWriter(writer)->getWriteCount());
    EXPECT_EQ(std::string::npos, messageOf(writer).find("the same")) << messageOf(writer);

    const PXR_NS::SdfLayerRefPtr delta = PXR_NS::SdfLayer::OpenAsAnonymous(path.toStdString());
    ASSERT_TRUE(bool(delta)) << path.toStdString();
    const std::string text = exported(delta);

    ASSERT_EQ(1u, delta->GetRootPrims().size()) << text;
    const PXR_NS::SdfPrimSpecHandle world = delta->GetPrimAtPath(PXR_NS::SdfPath("/World"));
    ASSERT_TRUE(bool(world)) << text;
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, world->GetSpecifier()) << text;
    EXPECT_TRUE(propertyNames(world).empty()) << text;
    EXPECT_EQ((std::set<std::string> { "Ball", "Box" }), childNames(world)) << text;

    const PXR_NS::SdfPrimSpecHandle ball = delta->GetPrimAtPath(PXR_NS::SdfPath("/World/Ball"));
    ASSERT_TRUE(bool(ball)) << text;
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, ball->GetSpecifier()) << text;
    EXPECT_FALSE(ball->HasActive()) << text;
    EXPECT_TRUE(childNames(ball).empty()) << text;
    EXPECT_EQ((std::set<std::string> { "radius" }), propertyNames(ball)) << text;
    const PXR_NS::SdfAttributeSpecHandle radius = delta->GetAttributeAtPath(PXR_NS::SdfPath("/World/Ball.radius"));
    ASSERT_TRUE(bool(radius)) << text;
    const PXR_NS::VtValue radiusValue = radius->GetDefaultValue();
    ASSERT_TRUE(radiusValue.IsHolding<double>()) << text;
    EXPECT_EQ(4., radiusValue.UncheckedGet<double>()) << text;
    EXPECT_EQ(0u, delta->GetNumTimeSamplesForPath(radius->GetPath())) << text;

    const PXR_NS::SdfPrimSpecHandle box = delta->GetPrimAtPath(PXR_NS::SdfPath("/World/Box"));
    ASSERT_TRUE(bool(box)) << text;
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, box->GetSpecifier()) << text;
    ASSERT_TRUE(box->HasActive()) << text;
    EXPECT_FALSE(box->GetActive()) << text;
    EXPECT_TRUE(propertyNames(box).empty()) << text;
    EXPECT_TRUE(childNames(box).empty()) << text;
}

// The file sublayered over the read file composes what Layer does.
TEST_F(USDDiffWriteTest, SublayeredOverBaseReproducesLayer)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = QDir(dir.path()).filePath(QString::fromUtf8("delta.usda"));
    NodePtr layer = edited();
    NodePtr writer = createWriter(read(), layer, path);
    ASSERT_TRUE(bool(writer));
    ASSERT_EQ(eStatusOK, write(writer)) << messageOf(writer);

    const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("diff-write-check");
    root->InsertSubLayerPath(path.toStdString());
    root->InsertSubLayerPath(std::string(kReferenceScene));
    const PXR_NS::UsdStageRefPtr sublayered = PXR_NS::UsdStage::Open(root);
    ASSERT_TRUE(bool(sublayered));
    const PXR_NS::UsdStageRefPtr expected = composeOutput(layer);
    ASSERT_TRUE(bool(expected));

    SceneOps::SceneDiffTimes times;
    times.hasRange = true;
    times.firstTimeCode = kFirstFrame;
    times.lastTimeCode = kLastFrame;
    SceneOps::SceneStageDiff diff;
    ASSERT_TRUE(SceneOps::diffStages(expected, sublayered, times, std::function<bool()>(), &diff));
    std::string differing;
    for (const SceneOps::SceneStageDiff::Prim& prim : diff.prims) {
        differing += prim.path + " ";
    }
    EXPECT_TRUE(diff.prims.empty()) << differing;
    EXPECT_FALSE(sublayered->GetPrimAtPath(PXR_NS::SdfPath("/World/Box")).IsActive());
}

// The same scene on both inputs writes a file with no prims, and warns.
TEST_F(USDDiffWriteTest, IdenticalInputsWriteNoPrims)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = QDir(dir.path()).filePath(QString::fromUtf8("delta.usda"));
    NodePtr reader = read();
    NodePtr writer = createWriter(reader, reader, path);
    ASSERT_TRUE(bool(writer));

    ASSERT_EQ(eStatusOK, write(writer)) << messageOf(writer);
    EXPECT_NE(std::string::npos, messageOf(writer).find("Base and Layer are the same")) << messageOf(writer);
    const PXR_NS::SdfLayerRefPtr delta = PXR_NS::SdfLayer::OpenAsAnonymous(path.toStdString());
    ASSERT_TRUE(bool(delta));
    EXPECT_TRUE(delta->GetRootPrims().empty()) << exported(delta);
}

TEST_F(USDDiffWriteTest, EmptyFileIsAnError)
{
    NodePtr writer = createWriter(read(), edited(), QString());
    ASSERT_TRUE(bool(writer));

    EXPECT_EQ(eStatusFailed, write(writer));
    EXPECT_NE(std::string::npos, messageOf(writer).find("set File")) << messageOf(writer);
    EXPECT_EQ(0u, getWriter(writer)->getWriteCount());
}

// An abort in the middle of the comparison writes nothing: the file already there stays whole.
TEST_F(USDDiffWriteTest, AnAbortLeavesTheFileAlone)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = QDir(dir.path()).filePath(QString::fromUtf8("delta.usda"));
    const QByteArray before("#usda 1.0\n\ndef Xform \"Earlier\"\n{\n}\n\n");
    {
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ((qint64)before.size(), file.write(before));
    }
    NodePtr writer = createWriter(read(), edited(), path);
    ASSERT_TRUE(bool(writer));

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::atomic<int> prims(0);
    USDDiffWrite::setPrimHookForTests([&prims, abortInfo]() {
        if (++prims == 2) {
            abortInfo->setAborted();
        }
    });
    EXPECT_NE(eStatusFailed, write(writer, abortInfo)) << messageOf(writer);
    USDDiffWrite::setPrimHookForTests(std::function<void()>());

    EXPECT_GE(prims.load(), 2);
    EXPECT_EQ(0u, getWriter(writer)->getWriteCount());
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_EQ(before, file.readAll());

    ASSERT_EQ(eStatusOK, write(writer)) << messageOf(writer);
    EXPECT_EQ(1u, getWriter(writer)->getWriteCount());
}
} // anonymous namespace
