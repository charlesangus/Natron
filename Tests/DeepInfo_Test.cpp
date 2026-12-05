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
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "DeepRenderTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepInfo.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kTime = 1.;
const int kWidth = 8;
const int kHeight = 4;

// Pixel (x, y) holds (x + y) % 4 samples, the s-th spanning [2 + x + s, 2.5 + x + s].
U32
sampleCountAt(int x,
              int y)
{
    return (U32)((x + y) % 4);
}

float
frontAt(int x,
        int s)
{
    return 2.f + (float)x + (float)s;
}

DeepImagePtr
makeImage(float zOffset = 0.f)
{
    const RectI bounds(0, 0, kWidth, kHeight);
    DeepImagePtr image = std::make_shared<DeepImage>(bounds, RenderScale::identity, ViewIdx(0));
    SampleTable& table = image->getSampleTableForWriting();

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            table.setCount((std::size_t)((y * kWidth) + x), sampleCountAt(x, y));
        }
    }
    table.recomputeOffsets();

    float* z = image->getChannelForWriting("Z").dataForWriting();
    float* zback = image->getChannelForWriting("ZBack").dataForWriting();
    float* r = image->getChannelForWriting("R").dataForWriting();
    float* g = image->getChannelForWriting("G").dataForWriting();
    float* b = image->getChannelForWriting("B").dataForWriting();
    float* a = image->getChannelForWriting("A").dataForWriting();
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const U64 offset = table.getOffset((std::size_t)((y * kWidth) + x));
            for (U32 s = 0; s < sampleCountAt(x, y); ++s) {
                z[offset + s] = frontAt(x, (int)s) + zOffset;
                zback[offset + s] = frontAt(x, (int)s) + zOffset + 0.5f;
                r[offset + s] = 0.1f * (float)(s + 1);
                g[offset + s] = 0.2f;
                b[offset + s] = 0.3f;
                a[offset + s] = 0.5f;
            }
        }
    }
    image->setTidy(true);

    return image;
}
} // namespace

class DeepInfoTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        deepSyntheticSourceImages().clear();
        _nextSlot = 1;
    }

    virtual void TearDown() OVERRIDE
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
        deepSyntheticSourceImages().clear();
        BaseTest::TearDown();
    }

    NodePtr createTrackedNode(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    // A DeepInfo reading image, or null when either node cannot be created.
    NodePtr createInfoOf(const DeepImagePtr& image,
                         NodePtr* sourceOut = nullptr)
    {
        const int slot = _nextSlot++;

        deepSyntheticSourceImages()[slot] = image;
        NodePtr source = createTrackedNode(kTestPluginIDDeepSyntheticSource);
        if (!source) {
            return NodePtr();
        }
        KnobInt* slotKnob = dynamic_cast<KnobInt*>(source->getKnobByName("slot").get());
        if (!slotKnob) {
            return NodePtr();
        }
        slotKnob->setValue(slot);

        NodePtr info = createTrackedNode(PLUGINID_NATRON_DEEPINFO);
        if (!info) {
            return NodePtr();
        }
        connectNodes(source, info, 0, true);
        if (sourceOut) {
            *sourceOut = source;
        }

        return info;
    }

    EffectInstance::RenderRoIRetCode renderDeepFrame(const NodePtr& node,
                                                     const RectI& roi,
                                                     DeepImagePtr* outputDeepImage,
                                                     unsigned int mipmapLevel = 0)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(kTime,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        EffectInstance::RenderDeepRoIArgs args(kTime,
                                               RenderScale::fromMipmapLevel(mipmapLevel),
                                               mipmapLevel,
                                               ViewIdx(0),
                                               false /*byPassCache*/,
                                               roi,
                                               RectD(),
                                               0 /*caller*/,
                                               kTime);

        return node->getEffectInstance()->renderDeepRoI(args, outputDeepImage);
    }

    // A new image slot holding image, for a source to switch to.
    int addSlot(const DeepImagePtr& image)
    {
        const int slot = _nextSlot++;

        deepSyntheticSourceImages()[slot] = image;

        return slot;
    }

    static void setSlot(const NodePtr& source,
                        int slot)
    {
        KnobInt* slotKnob = dynamic_cast<KnobInt*>(source->getKnobByName("slot").get());

        ASSERT_TRUE(slotKnob != NULL);
        slotKnob->setValue(slot);
    }

    static void expectKnobsShow(const NodePtr& info,
                                const DeepInfo::Stats& expected)
    {
        KnobDouble* minZ = dynamic_cast<KnobDouble*>(info->getKnobByName(kDeepInfoParamMinZ).get());
        KnobDouble* maxZBack = dynamic_cast<KnobDouble*>(info->getKnobByName(kDeepInfoParamMaxZBack).get());
        KnobInt* maxSamples = dynamic_cast<KnobInt*>(info->getKnobByName(kDeepInfoParamMaxSamplesPerPixel).get());
        ASSERT_TRUE(minZ != NULL);
        ASSERT_TRUE(maxZBack != NULL);
        ASSERT_TRUE(maxSamples != NULL);
        EXPECT_DOUBLE_EQ((double)expected.minZ, minZ->getValue());
        EXPECT_DOUBLE_EQ((double)expected.maxZBack, maxZBack->getValue());
        EXPECT_EQ((int)expected.maxSamplesPerPixel, maxSamples->getValue());
        EXPECT_EQ(std::to_string((unsigned long long)expected.totalSamples), stringValue(info, kDeepInfoParamTotalSamples));
        EXPECT_EQ(expected.channels, stringValue(info, kDeepInfoParamChannels));
    }

    static std::string stringValue(const NodePtr& node,
                                   const char* name)
    {
        KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

        return knob ? knob->getValue() : std::string("<missing knob>");
    }

    std::vector<NodePtr> _nodes;
    int _nextSlot;
};

TEST(DeepInfoStats, ReportsDepthRangeAndSampleCounts)
{
    const DeepImagePtr image = makeImage();
    const DeepInfo::Stats stats = DeepInfo::computeStats(*image);

    U64 total = 0;
    U32 most = 0;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            total += sampleCountAt(x, y);
            most = std::max(most, sampleCountAt(x, y));
        }
    }

    EXPECT_EQ(total, stats.totalSamples);
    EXPECT_EQ(most, stats.maxSamplesPerPixel);
    EXPECT_FLOAT_EQ(2.f, stats.minZ);
    // The deepest sample is the third one of pixel x = 7, y = 0 (index 7 % 4 = 3 samples).
    EXPECT_FLOAT_EQ(frontAt(kWidth - 1, 2) + 0.5f, stats.maxZBack);
    EXPECT_EQ(std::string("A, B, G, R, Z, ZBack"), stats.channels);
}

TEST(DeepInfoStats, EmptyImageReportsZeros)
{
    DeepImagePtr image = std::make_shared<DeepImage>(RectI(0, 0, 2, 2), RenderScale::identity, ViewIdx(0));
    const DeepInfo::Stats stats = DeepInfo::computeStats(*image);

    EXPECT_EQ((U64)0, stats.totalSamples);
    EXPECT_EQ((U32)0, stats.maxSamplesPerPixel);
    EXPECT_FLOAT_EQ(0.f, stats.minZ);
    EXPECT_FLOAT_EQ(0.f, stats.maxZBack);
}

TEST_F(DeepInfoTest, PassesTheInputThroughUnchanged)
{
    const DeepImagePtr input = makeImage();
    NodePtr info = createInfoOf(input);

    ASSERT_TRUE(info != NULL);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(info, RectI(0, 0, kWidth, kHeight), &output));
    ASSERT_TRUE(output != NULL);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            std::vector<std::string> inNames;
            std::vector<std::string> outNames;
            std::vector<DeepSample> in;
            std::vector<DeepSample> out;
            ASSERT_EQ(DeepFlatten::getSamplesAtPixel(*input, x, y, &inNames, &in), DeepFlatten::getSamplesAtPixel(*output, x, y, &outNames, &out));
            ASSERT_EQ(in.size(), out.size());
            for (std::size_t s = 0; s < in.size(); ++s) {
                EXPECT_EQ(in[s].z, out[s].z);
                EXPECT_EQ(in[s].zback, out[s].zback);
                ASSERT_EQ(in[s].channels.size(), out[s].channels.size());
                for (std::size_t c = 0; c < in[s].channels.size(); ++c) {
                    EXPECT_EQ(in[s].channels[c], out[s].channels[c]);
                }
            }
        }
    }
}

TEST_F(DeepInfoTest, KnobsShowTheWholeImageStatsAfterARender)
{
    const DeepImagePtr input = makeImage();
    NodePtr info = createInfoOf(input);

    ASSERT_TRUE(info != NULL);

    // Only part of the image is asked for; the statistics still cover all of it.
    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(info, RectI(0, 0, 2, 2), &output));

    DeepInfo* effect = dynamic_cast<DeepInfo*>(info->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    effect->refreshStatsDisplay(kTime);
    expectKnobsShow(info, DeepInfo::computeStats(*input));
}

TEST_F(DeepInfoTest, UndoingAnUpstreamEditShowsTheEarlierStatsWithoutARender)
{
    const DeepImagePtr first = makeImage();
    const DeepImagePtr second = makeImage(100.f);
    NodePtr source;
    NodePtr info = createInfoOf(first, &source);

    ASSERT_TRUE(info != NULL);
    ASSERT_TRUE(source != NULL);
    DeepInfo* effect = dynamic_cast<DeepInfo*>(info->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const int firstSlot = (int)dynamic_cast<KnobInt*>(source->getKnobByName("slot").get())->getValue();
    const int secondSlot = addSlot(second);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(info, RectI(0, 0, kWidth, kHeight), &output));
    effect->refreshStatsDisplay(kTime);
    expectKnobsShow(info, DeepInfo::computeStats(*first));

    setSlot(source, secondSlot);
    effect->refreshStatsDisplay(kTime);
    expectKnobsShow(info, DeepInfo::Stats());

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(info, RectI(0, 0, kWidth, kHeight), &output));
    effect->refreshStatsDisplay(kTime);
    expectKnobsShow(info, DeepInfo::computeStats(*second));

    // Back at a state already rendered, a viewer would take the output from the cache and
    // renderDeep would not run, so nothing is rendered here.
    setSlot(source, firstSlot);
    effect->refreshStatsDisplay(kTime);
    expectKnobsShow(info, DeepInfo::computeStats(*first));
}

TEST_F(DeepInfoTest, AReducedRenderDoesNotReplaceTheFullResolutionStats)
{
    const DeepImagePtr full = makeImage();
    NodePtr source;
    NodePtr info = createInfoOf(full, &source);

    ASSERT_TRUE(info != NULL);
    ASSERT_TRUE(source != NULL);
    DeepInfo* effect = dynamic_cast<DeepInfo*>(info->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const int slot = (int)dynamic_cast<KnobInt*>(source->getKnobByName("slot").get())->getValue();

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(info, RectI(0, 0, kWidth, kHeight), &output));

    // The slot's image changes behind the hash, so whatever the half-scale render reads differs
    // from the full-resolution image in depth as well as in sample count.
    deepSyntheticSourceImages()[slot] = makeImage(100.f);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(info, RectI(0, 0, kWidth / 2, kHeight / 2), &output, 1));

    effect->refreshStatsDisplay(kTime);
    expectKnobsShow(info, DeepInfo::computeStats(*full));
}
