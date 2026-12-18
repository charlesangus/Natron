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
