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
#include <memory>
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
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDReference.h"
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

    std::snprintf(name, sizeof(name), "cache.%04d.usda", number);

    return dir.filePath(QString::fromUtf8(name)).toStdString();
}

// Clip files first to last of a default prim /Root: /Root/Ball's radius sampled at the file's
// number, to 10 x it.
void
writeBalls(const QTemporaryDir& dir,
           int first,
           int last)
{
    for (int n = first; n <= last; ++n) {
        std::ofstream out(numbered(dir, n), std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.good());
        out << "#usda 1.0\n(\n    defaultPrim = \"Root\"\n)\n\ndef Xform \"Root\"\n{\n    def Sphere \"Ball\"\n    {\n        double radius.timeSamples = {\n            "
            << n << ": " << n * 10 << ",\n        }\n    }\n}\n";
    }
}
} // anonymous namespace

class USDReferenceSequenceTest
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

    // A USDReference of the pattern cache.####.usda in dir at /World/Cache, with Sequence on.
    NodePtr createSequenceReference(const QTemporaryDir& dir,
                                    USDReference::ModeEnum mode)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREFERENCE));

        if (!node) {
            return node;
        }
        KnobFile* file = knob<KnobFile>(node, kUSDReferenceParamFile);
        KnobString* primPath = knob<KnobString>(node, kSceneParamPrimPath);
        KnobChoice* modeKnob = knob<KnobChoice>(node, kUSDReferenceParamMode);
        KnobBool* sequence = knob<KnobBool>(node, "sequence");
        if (!file || !primPath || !modeKnob || !sequence) {
            return NodePtr();
        }
        file->setValue(dir.filePath(QString::fromUtf8("cache.####.usda")).toStdString());
        primPath->setValue("/World/Cache");
        modeKnob->setValue((int)mode);
        sequence->setValue(true);

        return node;
    }

    static ScenePayload evaluate(const NodePtr& node,
                                 double frame)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0)), &payload, &error)) << error;

        return payload;
    }

    // The radius of /World/Cache/Ball at project frame frame with everything loaded, or -1.
    double radiusAtFrame(const NodePtr& node,
                         double frame)
    {
        const ScenePayload payload = evaluate(node, frame);
        std::string error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);

        if (!lease.isValid() || !lease.getStage()) {
            return -1.;
        }
        PXR_NS::UsdPrim prim = lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath("/World/Cache/Ball"));
        double radius = -1.;
        const double timeCode = SceneOps::frameToTimeCode(payload, frame, getApp()->getProjectFrameRate());
        if (!prim.IsValid() || !prim.GetAttribute(PXR_NS::TfToken("radius")).Get(&radius, PXR_NS::UsdTimeCode(timeCode))) {
            return -1.;
        }

        return radius;
    }
};

TEST_F(USDReferenceSequenceTest, ReferenceModePlaysTheSequence)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    NodePtr node = createSequenceReference(dir, USDReference::eModeReference);
    ASSERT_TRUE(bool(node));
    EXPECT_EQ(10, knob<KnobInt>(node, "endFrame")->getValue());

    EXPECT_DOUBLE_EQ(10., radiusAtFrame(node, 1.));
    EXPECT_DOUBLE_EQ(50., radiusAtFrame(node, 5.));
    EXPECT_DOUBLE_EQ(100., radiusAtFrame(node, 10.));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDReferenceSequenceTest, PayloadModePlaysTheSequenceWhenLoaded)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    NodePtr node = createSequenceReference(dir, USDReference::eModePayload);
    ASSERT_TRUE(bool(node));

    EXPECT_DOUBLE_EQ(30., radiusAtFrame(node, 3.));
    EXPECT_DOUBLE_EQ(80., radiusAtFrame(node, 8.));
}

TEST_F(USDReferenceSequenceTest, FrameOffsetMovesTheSequence)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    NodePtr node = createSequenceReference(dir, USDReference::eModeReference);
    ASSERT_TRUE(bool(node));
    knob<KnobDouble>(node, "frameOffset")->setValue(-10.);

    // Frame f shows the file numbered f - 10.
    EXPECT_DOUBLE_EQ(10., radiusAtFrame(node, 11.));
    EXPECT_DOUBLE_EQ(50., radiusAtFrame(node, 15.));
}

// Authoring with Automatic Time In File opens the first and last files only, as they agree on how
// numbers map to times; the clips behind an unloaded payload are never read. The files between
// are not USD at all, so opening any of them would fail.
TEST_F(USDReferenceSequenceTest, AnUnloadedPayloadOpensNoOtherFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeBalls(dir, 1, 10);
    for (int n = 2; n <= 9; ++n) {
        std::ofstream out(numbered(dir, n), std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.good());
        out << "not a USD file\n";
    }
    NodePtr node = createSequenceReference(dir, USDReference::eModePayload);
    ASSERT_TRUE(bool(node));
    ASSERT_EQ((int)SceneClips::eTimeInFileAutomatic, knob<KnobChoice>(node, "timeInFile")->getValue());

    const ScenePayload payload = evaluate(node, 5.);
    EXPECT_FALSE(node->hasPersistentMessage());
    {
        std::string error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        PXR_NS::UsdStageRefPtr stage = lease.getStage();
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdPrim cache = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Cache"));
        ASSERT_TRUE(cache.IsValid());
        EXPECT_FALSE(cache.IsLoaded());
        EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Cache/Ball")).IsValid());
        for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
            for (const PXR_NS::UsdAttribute& attribute : prim.GetAttributes()) {
                PXR_NS::VtValue value;
                attribute.Get(&value, PXR_NS::UsdTimeCode(5.));
            }
        }
    }
    for (int n = 2; n <= 10; ++n) {
        EXPECT_FALSE(bool(PXR_NS::SdfLayer::Find(numbered(dir, n)))) << numbered(dir, n);
    }
}

TEST_F(USDReferenceSequenceTest, TheSourceInputHidesTheSequence)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREFERENCE));
    ASSERT_TRUE(bool(node));
    KnobBool* sequence = knob<KnobBool>(node, "sequence");
    ASSERT_TRUE(sequence != NULL);
    EXPECT_FALSE(sequence->getIsSecret());

    knob<KnobChoice>(node, kUSDReferenceParamSource)->setValue((int)USDReference::eSourceInput);
    EXPECT_TRUE(sequence->getIsSecret());
}
