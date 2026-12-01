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

#include <cmath>
#include <cstddef>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "DeepRenderTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Channel/Shuffle.h"
#include "Engine/Nodes/Deep/DeepAdjustBBox.h"
#include "Engine/Nodes/Deep/DeepConstant.h"
#include "Engine/Nodes/Deep/DeepCopyBBox.h"
#include "Engine/Nodes/Deep/DeepKeyMix.h"
#include "Engine/Nodes/Deep/DeepShuffle.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;
const int kWidth = 4;
const int kHeight = 3;

const char* const kColorChannels[] = { "R", "G", "B", "A" };

// samplesPerPixel samples per pixel at depths depth, depth + 1, ...; channel c of sample s at
// pixel index p holds value + 0.1 c + 0.01 p + 0.001 s, so every sample and channel differs.
DeepImagePtr
makeImage(const RectI& bounds,
          int samplesPerPixel,
          float value,
          float depth,
          const std::vector<std::string>& channels)
{
    DeepImagePtr image = std::make_shared<DeepImage>(bounds, RenderScale::identity, ViewIdx(0));
    SampleTable& table = image->getSampleTableForWriting();
    const std::size_t pixels = (std::size_t)bounds.width() * (std::size_t)bounds.height();

    for (std::size_t p = 0; p < pixels; ++p) {
        table.setCount(p, (U32)samplesPerPixel);
    }
    table.recomputeOffsets();

    float* z = image->getChannelForWriting("Z").dataForWriting();
    float* zback = image->getChannelForWriting("ZBack").dataForWriting();
    for (std::size_t p = 0; p < pixels; ++p) {
        for (int s = 0; s < samplesPerPixel; ++s) {
            const std::size_t i = p * samplesPerPixel + s;
            z[i] = depth + (float)s;
            zback[i] = z[i];
        }
    }
    for (std::size_t c = 0; c < channels.size(); ++c) {
        float* data = image->getChannelForWriting(channels[c]).dataForWriting();
        for (std::size_t p = 0; p < pixels; ++p) {
            for (int s = 0; s < samplesPerPixel; ++s) {
                data[p * samplesPerPixel + s] = value + 0.1f * (float)c + 0.01f * (float)p + 0.001f * (float)s;
            }
        }
    }
    image->setTidy(true);

    return image;
}

std::vector<std::string>
rgba()
{
    return std::vector<std::string>(kColorChannels, kColorChannels + 4);
}

std::size_t
pixelIndex(const DeepImage& image,
           int x,
           int y)
{
    const RectI& bounds = image.getBounds();

    return (std::size_t)(y - bounds.y1) * (std::size_t)bounds.width() + (std::size_t)(x - bounds.x1);
}

U32
countAt(const DeepImage& image,
        int x,
        int y)
{
    return image.getSampleTable().getCount(pixelIndex(image, x, y));
}

float
valueAt(const DeepImage& image,
        const std::string& channel,
        int x,
        int y,
        int sample)
{
    const DeepChannelBuffer* buffer = image.getChannel(channel);

    if (!buffer) {
        return NAN;
    }

    return buffer->data()[image.getSampleTable().getOffset(pixelIndex(image, x, y)) + sample];
}

// The alpha ImageRenderTestSource gives (x, y) at seed 0.
float
maskAt(int x,
       int y)
{
    return imageRenderTestValue(0, x, y, 3);
}

} // namespace

class DeepChannelMergeTest
    : public BaseTest {
protected:
    // Tests compare a node's output with its inputs' cached renders; see CacheMemoryPressureGuard.h.
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        deepSyntheticSourceImages().clear();
        _nextSlot = 1;
    }

    // Blocking destroys: a non-blocking one finishes from a queued signal no event loop runs.
    virtual void TearDown() OVERRIDE
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
        deepSyntheticSourceImages().clear();
        std::string error;
        getApp()->getProject()->removeLayer("spec2", &error);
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

    NodePtr createSyntheticSource(const DeepImagePtr& image)
    {
        const int slot = _nextSlot++;

        deepSyntheticSourceImages()[slot] = image;
        NodePtr node = createTrackedNode(kTestPluginIDDeepSyntheticSource);
        if (!node) {
            return node;
        }
        KnobInt* knob = dynamic_cast<KnobInt*>(node->getKnobByName("slot").get());
        if (!knob) {
            return NodePtr();
        }
        knob->setValue(slot);

        return node;
    }

    // A node of pluginID with input 0 fed by a synthetic source serving image.
    NodePtr createOn(const char* pluginID,
                     const DeepImagePtr& image)
    {
        NodePtr source = createSyntheticSource(image);
        NodePtr node = createTrackedNode(pluginID);

        if (!source || !node) {
            return NodePtr();
        }
        connectNodes(source, node, 0, true);

        return node;
    }

    static RectD regionOf(const NodePtr& node)
    {
        RectD rod;
        bool isProjectFormat = false;

        if (node->getEffectInstance()->getRegionOfDefinition_public(node->getHashValue(), kTime, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat) == eStatusFailed) {
            rod.clear();
        }

        return rod;
    }

    static bool isIdentityOfInput(const NodePtr& node,
                                  int expectedInput)
    {
        EffectInstancePtr effect = node->getEffectInstance();
        const RectI window(0, 0, kWidth, kHeight);
        double inputTime = 0.;
        ViewIdx inputView(0);
        int inputNb = -1;
        const bool identity = effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, window, ViewIdx(0), &inputTime, &inputView, &inputNb);

        return identity && (inputNb == expectedInput);
    }

    EffectInstance::RenderRoIRetCode renderDeepFrame(const NodePtr& node,
                                                     DeepImagePtr* outputDeepImage)
    {
        const RectI roi(0, 0, kWidth, kHeight);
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
                                               RenderScale::identity,
                                               0 /*mipmapLevel*/,
                                               ViewIdx(0),
                                               false /*byPassCache*/,
                                               roi,
                                               RectD(),
                                               0 /*caller*/,
                                               kTime);

        return node->getEffectInstance()->renderDeepRoI(args, outputDeepImage);
    }

    // Every pixel of the render window keeps input's sample counts and depths.
    static void expectSamplesAndDepthsOf(const DeepImage& input,
                                         const DeepImage& output)
    {
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const U32 count = countAt(input, x, y);
                ASSERT_EQ(count, countAt(output, x, y)) << "at " << x << "," << y;
                for (U32 s = 0; s < count; ++s) {
                    EXPECT_EQ(valueAt(input, "Z", x, y, (int)s), valueAt(output, "Z", x, y, (int)s));
                    EXPECT_EQ(valueAt(input, "ZBack", x, y, (int)s), valueAt(output, "ZBack", x, y, (int)s));
                }
            }
        }
    }

    // A DeepShuffle on the layered RGBA source, the source's image returned in *input.
    NodePtr createShuffle(DeepImagePtr* input)
    {
        *input = makeImage(RectI(0, 0, kWidth, kHeight), 2, 0.1f, 1.f, rgba());

        return createOn(PLUGINID_NATRON_DEEPSHUFFLE, *input);
    }

    static std::shared_ptr<KnobShuffleMap> mappingOf(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<KnobShuffleMap>(node->getKnobByName(kShuffleParamMapping));
    }

    // A DeepKeyMix with B two samples per pixel at depth 1 and A one sample at depth 5 holding
    // 0.9 + 0.1 c in channel c, returned in *b and *a.
    NodePtr createKeyMix(DeepImagePtr* b,
                         DeepImagePtr* a)
    {
        *b = makeImage(RectI(0, 0, kWidth, kHeight), 2, 0.1f, 1.f, rgba());
        *a = makeImage(RectI(0, 0, kWidth, kHeight), 1, 0.9f, 5.f, rgba());
        NodePtr sourceA = createSyntheticSource(*a);
        NodePtr keyMix = createOn(PLUGINID_NATRON_DEEPKEYMIX, *b);
        if (!sourceA || !keyMix) {
            return NodePtr();
        }
        connectNodes(sourceA, keyMix, kDeepKeyMixInputA, true);

        return keyMix;
    }

    // Connects an ImageRenderTestSource's alpha as keyMix's mask.
    void connectMask(const NodePtr& keyMix)
    {
        NodePtr mask = createTrackedNode(kTestPluginIDImageRenderSource);

        ASSERT_TRUE(bool(mask));
        connectNodes(mask, keyMix, kDeepKeyMixInputMask, true);
        KnobBool* enabled = dynamic_cast<KnobBool*>(keyMix->getKnobByName("enableMask_Mask").get());
        ASSERT_TRUE(enabled != NULL);
        enabled->setValue(true);
        KnobChannelSelect* channel = dynamic_cast<KnobChannelSelect*>(keyMix->getKnobByName("maskChannel_Mask").get());
        ASSERT_TRUE(channel != NULL);
        channel->set(ImageLayerDesc::getColorView(kNatronColorViewRGBA).getChannelOption(3).id);
    }

    // Checks (x, y) of output is B's samples scaled by 1 - m followed by A's scaled by m, or only
    // B's at m == 0 and only A's at m == 1.
    static void expectMixedPixel(const DeepImage& b,
                                 const DeepImage& a,
                                 const DeepImage& output,
                                 int x,
                                 int y,
                                 float m)
    {
        const U32 countB = countAt(b, x, y);
        const U32 countA = countAt(a, x, y);
        const U32 written = (m <= 0.f) ? countB : ((m >= 1.f) ? countA : (countB + countA));

        ASSERT_EQ(written, countAt(output, x, y)) << "at " << x << "," << y;
        int s = 0;
        if (m < 1.f) {
            for (U32 i = 0; i < countB; ++i, ++s) {
                EXPECT_FLOAT_EQ(valueAt(b, "Z", x, y, (int)i), valueAt(output, "Z", x, y, s));
                for (int c = 0; c < 4; ++c) {
                    EXPECT_NEAR(valueAt(b, kColorChannels[c], x, y, (int)i) * (1.f - m), valueAt(output, kColorChannels[c], x, y, s), 1e-5f);
                }
            }
        }
        if (m > 0.f) {
            for (U32 i = 0; i < countA; ++i, ++s) {
                EXPECT_FLOAT_EQ(valueAt(a, "Z", x, y, (int)i), valueAt(output, "Z", x, y, s));
                for (int c = 0; c < 4; ++c) {
                    EXPECT_NEAR(valueAt(a, kColorChannels[c], x, y, (int)i) * m, valueAt(output, kColorChannels[c], x, y, s), 1e-5f);
                }
            }
        }
    }

    // A DeepConstant over a 4x3 format.
    NodePtr createConstant()
    {
        NodePtr constant = createTrackedNode(PLUGINID_NATRON_DEEPCONSTANT);

        if (!constant) {
            return constant;
        }
        KnobInt* size = dynamic_cast<KnobInt*>(constant->getKnobByName(kNatronParamFormatSize).get());
        if (!size) {
            return NodePtr();
        }
        size->setValue(kWidth, ViewSpec::all(), 0);
        size->setValue(kHeight, ViewSpec::all(), 1);

        return constant;
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value,
                          int dimension = 0)
    {
        KnobDoubleBase* knob = dynamic_cast<KnobDoubleBase*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobInt* knob = dynamic_cast<KnobInt*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(value);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(value);
    }

    std::vector<NodePtr> _nodes;
    int _nextSlot;
};

TEST_F(DeepChannelMergeTest, ShuffleSwapsCopiesAndSetsConstantsPerSample)
{
    DeepImagePtr input;
    NodePtr shuffle = createShuffle(&input);
    ASSERT_TRUE(bool(shuffle));
    std::shared_ptr<KnobShuffleMap> mapping = mappingOf(shuffle);
    ASSERT_TRUE(bool(mapping));

    mapping->setSource(1, 0, ShuffleSource::makeInput(1, 1));
    mapping->setSource(1, 1, ShuffleSource::makeInput(1, 0));
    mapping->setSource(1, 2, ShuffleSource::makeOne());
    mapping->setSource(1, 3, ShuffleSource::makeZero());

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(shuffle, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_FALSE(shuffle->hasPersistentMessage());
    expectSamplesAndDepthsOf(*input, *output);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (U32 s = 0; s < countAt(*input, x, y); ++s) {
                EXPECT_EQ(valueAt(*input, "G", x, y, (int)s), valueAt(*output, "R", x, y, (int)s));
                EXPECT_EQ(valueAt(*input, "R", x, y, (int)s), valueAt(*output, "G", x, y, (int)s));
                EXPECT_EQ(1.f, valueAt(*output, "B", x, y, (int)s));
                EXPECT_EQ(0.f, valueAt(*output, "A", x, y, (int)s));
            }
        }
    }
}

TEST_F(DeepChannelMergeTest, ShuffleCopiesOneChannelIntoAnother)
{
    DeepImagePtr input;
    NodePtr shuffle = createShuffle(&input);
    ASSERT_TRUE(bool(shuffle));
    std::shared_ptr<KnobShuffleMap> mapping = mappingOf(shuffle);
    ASSERT_TRUE(bool(mapping));

    mapping->setSource(1, 3, ShuffleSource::makeInput(1, 0));

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(shuffle, &output));
    ASSERT_TRUE(output != NULL);
    expectSamplesAndDepthsOf(*input, *output);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (U32 s = 0; s < countAt(*input, x, y); ++s) {
                EXPECT_EQ(valueAt(*input, "R", x, y, (int)s), valueAt(*output, "R", x, y, (int)s));
                EXPECT_EQ(valueAt(*input, "R", x, y, (int)s), valueAt(*output, "A", x, y, (int)s));
            }
        }
    }
}

TEST_F(DeepChannelMergeTest, ShuffleToANewLayerCreatesItsChannels)
{
    std::vector<std::string> rgb(kColorChannels, kColorChannels + 3);
    std::string error;
    ASSERT_EQ(LayerRegistry::eAddResultAdded, getApp()->getProject()->addLayer(ImageLayerDesc("spec2", rgb), LayerRegistryEntry::eOriginUser, &error)) << error;

    DeepImagePtr input;
    NodePtr shuffle = createShuffle(&input);
    ASSERT_TRUE(bool(shuffle));
    KnobLayerSelectPtr out1 = std::dynamic_pointer_cast<KnobLayerSelect>(shuffle->getKnobByName(kShuffleParamOut1));
    ASSERT_TRUE(bool(out1));
    out1->setLayer("spec2");

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(shuffle, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_FALSE(shuffle->hasPersistentMessage());
    expectSamplesAndDepthsOf(*input, *output);
    for (int c = 0; c < 3; ++c) {
        const std::string name = std::string("spec2.") + kColorChannels[c];
        ASSERT_TRUE(output->hasChannel(name)) << name;
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                for (U32 s = 0; s < countAt(*input, x, y); ++s) {
                    EXPECT_EQ(valueAt(*input, kColorChannels[c], x, y, (int)s), valueAt(*output, name, x, y, (int)s));
                    EXPECT_EQ(valueAt(*input, kColorChannels[c], x, y, (int)s), valueAt(*output, kColorChannels[c], x, y, (int)s));
                }
            }
        }
    }
}

TEST_F(DeepChannelMergeTest, ShuffleOutputsNeverResolveTheDepthLayer)
{
    DeepImagePtr input;
    NodePtr shuffle = createShuffle(&input);
    ASSERT_TRUE(bool(shuffle));
    KnobLayerSelectPtr out1 = std::dynamic_pointer_cast<KnobLayerSelect>(shuffle->getKnobByName(kShuffleParamOut1));
    ASSERT_TRUE(bool(out1));
    out1->setLayer(kDeepShuffleDepthLayer);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(shuffle, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_FALSE(output->hasChannel(std::string(kDeepShuffleDepthLayer) + ".front"));
    EXPECT_FALSE(output->hasChannel(std::string(kDeepShuffleDepthLayer) + ".back"));
}

TEST_F(DeepChannelMergeTest, ShuffleReadsTheDepths)
{
    std::vector<std::string> depthCopy;
    depthCopy.push_back("front");
    depthCopy.push_back("back");
    std::string error;
    ASSERT_EQ(LayerRegistry::eAddResultAdded, getApp()->getProject()->addLayer(ImageLayerDesc("zcopy", depthCopy), LayerRegistryEntry::eOriginUser, &error)) << error;

    DeepImagePtr input = makeImage(RectI(0, 0, kWidth, kHeight), 2, 0.1f, 1.f, rgba());
    float* zback = input->getChannelForWriting("ZBack").dataForWriting();
    const float* z = input->getChannel("Z")->data();
    for (std::size_t i = 0; i < (std::size_t)(kWidth * kHeight * 2); ++i) {
        zback[i] = z[i] + 0.5f;
    }
    NodePtr shuffle = createOn(PLUGINID_NATRON_DEEPSHUFFLE, input);
    ASSERT_TRUE(bool(shuffle));
    KnobLayerSelectPtr in1 = std::dynamic_pointer_cast<KnobLayerSelect>(shuffle->getKnobByName(kShuffleParamIn1));
    KnobLayerSelectPtr in2 = std::dynamic_pointer_cast<KnobLayerSelect>(shuffle->getKnobByName(kShuffleParamIn2));
    KnobLayerSelectPtr out1 = std::dynamic_pointer_cast<KnobLayerSelect>(shuffle->getKnobByName(kShuffleParamOut1));
    std::shared_ptr<KnobShuffleMap> mapping = mappingOf(shuffle);
    ASSERT_TRUE(bool(in1));
    ASSERT_TRUE(bool(in2));
    ASSERT_TRUE(bool(out1));
    ASSERT_TRUE(bool(mapping));

    std::list<ImageLayerDesc> listed;
    shuffle->listLayersForKnob(in1, kTime, ViewIdx(0), &listed);
    bool depthListed = false;
    for (std::list<ImageLayerDesc>::const_iterator it = listed.begin(); it != listed.end(); ++it) {
        if (it->getLayerID() == kDeepShuffleDepthLayer) {
            EXPECT_EQ(depthCopy, it->getChannels());
            depthListed = true;
        }
    }
    EXPECT_TRUE(depthListed);

    in1->setLayer(kDeepShuffleDepthLayer);
    out1->setLayer("zcopy");

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(shuffle, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_FALSE(shuffle->hasPersistentMessage());
    expectSamplesAndDepthsOf(*input, *output);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (U32 s = 0; s < countAt(*input, x, y); ++s) {
                EXPECT_EQ(valueAt(*input, "Z", x, y, (int)s), valueAt(*output, "zcopy.front", x, y, (int)s));
                EXPECT_EQ(valueAt(*input, "ZBack", x, y, (int)s), valueAt(*output, "zcopy.back", x, y, (int)s));
                EXPECT_EQ(valueAt(*input, "R", x, y, (int)s), valueAt(*output, "R", x, y, (int)s));
            }
        }
    }

    in1->setLayer(kNatronColorViewRGBA);
    in2->setLayer(kDeepShuffleDepthLayer);
    mapping->setSource(1, 0, ShuffleSource::makeInput(2, 1));
    mapping->setSource(1, 1, ShuffleSource::makeInput(1, 0));

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(shuffle, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_FALSE(shuffle->hasPersistentMessage());
    expectSamplesAndDepthsOf(*input, *output);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (U32 s = 0; s < countAt(*input, x, y); ++s) {
                EXPECT_EQ(valueAt(*input, "ZBack", x, y, (int)s), valueAt(*output, "zcopy.front", x, y, (int)s));
                EXPECT_EQ(valueAt(*input, "R", x, y, (int)s), valueAt(*output, "zcopy.back", x, y, (int)s));
            }
        }
    }
}

TEST_F(DeepChannelMergeTest, KeyMixWithoutMaskPassesB)
{
    DeepImagePtr b;
    DeepImagePtr a;
    NodePtr keyMix = createKeyMix(&b, &a);
    ASSERT_TRUE(bool(keyMix));

    EXPECT_TRUE(isIdentityOfInput(keyMix, kDeepKeyMixInputB));

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(keyMix, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_FALSE(keyMix->hasPersistentMessage());
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            expectMixedPixel(*b, *a, *output, x, y, 0.f);
        }
    }
}

TEST_F(DeepChannelMergeTest, KeyMixWithoutMaskTakesBsRegion)
{
    NodePtr sourceA = createSyntheticSource(makeImage(RectI(-2, -1, 7, 5), 1, 0.9f, 5.f, rgba()));
    NodePtr keyMix = createOn(PLUGINID_NATRON_DEEPKEYMIX, makeImage(RectI(0, 0, kWidth, kHeight), 2, 0.1f, 1.f, rgba()));
    ASSERT_TRUE(bool(sourceA));
    ASSERT_TRUE(bool(keyMix));
    connectNodes(sourceA, keyMix, kDeepKeyMixInputA, true);

    EXPECT_TRUE(isIdentityOfInput(keyMix, kDeepKeyMixInputB));
    EXPECT_EQ(RectD(0, 0, kWidth, kHeight), regionOf(keyMix));
    setChoice(keyMix, kDeepKeyMixParamSetBBox, (int)DeepKeyMix::eBBoxA);
    EXPECT_EQ(RectD(0, 0, kWidth, kHeight), regionOf(keyMix));

    connectMask(keyMix);
    EXPECT_FALSE(isIdentityOfInput(keyMix, kDeepKeyMixInputB));
    EXPECT_EQ(RectD(-2, -1, 7, 5), regionOf(keyMix));

    KnobBool* enabled = dynamic_cast<KnobBool*>(keyMix->getKnobByName("enableMask_Mask").get());
    ASSERT_TRUE(enabled != NULL);
    enabled->setValue(false);
    EXPECT_TRUE(isIdentityOfInput(keyMix, kDeepKeyMixInputB));
    EXPECT_EQ(RectD(0, 0, kWidth, kHeight), regionOf(keyMix));
}

TEST_F(DeepChannelMergeTest, KeyMixFollowsTheMask)
{
    DeepImagePtr b;
    DeepImagePtr a;
    NodePtr keyMix = createKeyMix(&b, &a);
    ASSERT_TRUE(bool(keyMix));
    connectMask(keyMix);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(keyMix, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_FALSE(keyMix->hasPersistentMessage());
    int maskZeroPixels = 0;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const float m = maskAt(x, y);
            maskZeroPixels += (m == 0.f) ? 1 : 0;
            expectMixedPixel(*b, *a, *output, x, y, m);
        }
    }
    EXPECT_GT(maskZeroPixels, 0);
}

TEST_F(DeepChannelMergeTest, KeyMixInvertsTheMask)
{
    DeepImagePtr b;
    DeepImagePtr a;
    NodePtr keyMix = createKeyMix(&b, &a);
    ASSERT_TRUE(bool(keyMix));
    connectMask(keyMix);
    KnobBool* invert = dynamic_cast<KnobBool*>(keyMix->getKnobByName(kDeepKeyMixParamMaskInvert).get());
    ASSERT_TRUE(invert != NULL);
    invert->setValue(true);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(keyMix, &output));
    ASSERT_TRUE(output != NULL);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            expectMixedPixel(*b, *a, *output, x, y, 1.f - maskAt(x, y));
        }
    }
}

TEST_F(DeepChannelMergeTest, KeyMixScalesByMix)
{
    DeepImagePtr b;
    DeepImagePtr a;
    NodePtr keyMix = createKeyMix(&b, &a);
    ASSERT_TRUE(bool(keyMix));
    connectMask(keyMix);
    setDouble(keyMix, kDeepKeyMixParamMix, 0.25);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(keyMix, &output));
    ASSERT_TRUE(output != NULL);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            expectMixedPixel(*b, *a, *output, x, y, maskAt(x, y) * 0.25f);
        }
    }

    setDouble(keyMix, kDeepKeyMixParamMix, 0.);
    EXPECT_TRUE(isIdentityOfInput(keyMix, kDeepKeyMixInputB));
}

TEST_F(DeepChannelMergeTest, KeyMixRegionFollowsSetBBox)
{
    NodePtr sourceA = createSyntheticSource(makeImage(RectI(2, 1, 7, 5), 1, 0.9f, 5.f, rgba()));
    NodePtr keyMix = createOn(PLUGINID_NATRON_DEEPKEYMIX, makeImage(RectI(0, 0, kWidth, kHeight), 2, 0.1f, 1.f, rgba()));
    ASSERT_TRUE(bool(sourceA));
    ASSERT_TRUE(bool(keyMix));
    connectNodes(sourceA, keyMix, kDeepKeyMixInputA, true);
    connectMask(keyMix);

    EXPECT_EQ(RectD(0, 0, 7, 5), regionOf(keyMix));
    setChoice(keyMix, kDeepKeyMixParamSetBBox, (int)DeepKeyMix::eBBoxB);
    EXPECT_EQ(RectD(0, 0, kWidth, kHeight), regionOf(keyMix));
    setChoice(keyMix, kDeepKeyMixParamSetBBox, (int)DeepKeyMix::eBBoxA);
    EXPECT_EQ(RectD(2, 1, 7, 5), regionOf(keyMix));
}

TEST_F(DeepChannelMergeTest, ConstantSplitValueKeepsTheTotal)
{
    const float alpha = 0.6f;
    const int samples = 4;

    EXPECT_FLOAT_EQ(alpha, DeepConstant::splitValue(alpha, alpha, samples, DeepConstant::eSplitAlphaModeUniform));
    EXPECT_FLOAT_EQ(alpha / samples, DeepConstant::splitValue(alpha, alpha, samples, DeepConstant::eSplitAlphaModeAdditive));

    const float each = DeepConstant::splitValue(alpha, alpha, samples, DeepConstant::eSplitAlphaModeMultiplicative);
    EXPECT_NEAR(alpha, 1.f - std::pow(1.f - each, (float)samples), 1e-5f);
    // A colour channel splits with its alpha, so the sample stays premultiplied by it.
    EXPECT_NEAR(0.3f * each / alpha, DeepConstant::splitValue(0.3f, alpha, samples, DeepConstant::eSplitAlphaModeMultiplicative), 1e-6f);
}

TEST_F(DeepChannelMergeTest, ConstantSpreadsSamplesFromFrontToBack)
{
    NodePtr constant = createConstant();
    ASSERT_TRUE(bool(constant));
    setInt(constant, kDeepConstantParamSamples, 4);
    setDouble(constant, kDeepConstantParamFront, 2.);
    setDouble(constant, kDeepConstantParamBack, 10.);
    EXPECT_EQ(RectD(0, 0, kWidth, kHeight), regionOf(constant));

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(constant, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_FALSE(constant->hasPersistentMessage());
    EXPECT_TRUE(output->isTidy());
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            ASSERT_EQ(4u, countAt(*output, x, y));
            for (int s = 0; s < 4; ++s) {
                EXPECT_FLOAT_EQ(2.f + 2.f * s, valueAt(*output, "Z", x, y, s));
                EXPECT_FLOAT_EQ(4.f + 2.f * s, valueAt(*output, "ZBack", x, y, s));
            }
        }
    }
}

TEST_F(DeepChannelMergeTest, ConstantAlphaTotalsFollowTheSplitMode)
{
    const int samples = 5;
    const float alpha = 0.5f;
    NodePtr constant = createConstant();
    ASSERT_TRUE(bool(constant));
    setInt(constant, kDeepConstantParamSamples, samples);
    for (int c = 0; c < 4; ++c) {
        setDouble(constant, kDeepConstantParamColorFront, alpha, c);
        setDouble(constant, kDeepConstantParamColorBack, alpha, c);
    }

    const int modes[] = { DeepConstant::eSplitAlphaModeUniform, DeepConstant::eSplitAlphaModeAdditive, DeepConstant::eSplitAlphaModeMultiplicative };
    for (int mode : modes) {
        setChoice(constant, kDeepConstantParamSplitAlphaMode, mode);

        DeepImagePtr output;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(constant, &output));
        ASSERT_TRUE(output != NULL);
        ASSERT_EQ((U32)samples, countAt(*output, 1, 1));
        float sum = 0.f;
        float transmitted = 1.f;
        for (int s = 0; s < samples; ++s) {
            const float sampleAlpha = valueAt(*output, "A", 1, 1, s);
            sum += sampleAlpha;
            transmitted *= 1.f - sampleAlpha;
            if (mode == DeepConstant::eSplitAlphaModeUniform) {
                EXPECT_FLOAT_EQ(alpha, sampleAlpha);
            }
        }
        if (mode == DeepConstant::eSplitAlphaModeAdditive) {
            EXPECT_NEAR(alpha, sum, 1e-5f);
        } else if (mode == DeepConstant::eSplitAlphaModeMultiplicative) {
            EXPECT_NEAR(alpha, 1.f - transmitted, 1e-5f);
        }
    }
}

TEST_F(DeepChannelMergeTest, AdjustBBoxGrowsAndShrinksTheRegion)
{
    NodePtr adjust = createOn(PLUGINID_NATRON_DEEPADJUSTBBOX, makeImage(RectI(0, 0, kWidth, kHeight), 2, 0.1f, 1.f, rgba()));
    ASSERT_TRUE(bool(adjust));
    EXPECT_TRUE(isIdentityOfInput(adjust, 0));

    setDouble(adjust, kDeepAdjustBBoxParamAddPixels, 2., 0);
    setDouble(adjust, kDeepAdjustBBoxParamAddPixels, 3., 1);
    EXPECT_FALSE(isIdentityOfInput(adjust, 0));
    EXPECT_EQ(RectD(-2, -3, kWidth + 2, kHeight + 3), regionOf(adjust));

    setDouble(adjust, kDeepAdjustBBoxParamAddPixels, -1., 0);
    setDouble(adjust, kDeepAdjustBBoxParamAddPixels, -1., 1);
    EXPECT_EQ(RectD(1, 1, kWidth - 1, kHeight - 1), regionOf(adjust));

    setDouble(adjust, kDeepAdjustBBoxParamAddPixels, -5., 0);
    setDouble(adjust, kDeepAdjustBBoxParamAddPixels, -5., 1);
    EXPECT_TRUE(regionOf(adjust).isNull());
    EXPECT_FALSE(adjust->hasPersistentMessage());
}

TEST_F(DeepChannelMergeTest, AdjustBBoxLeavesTheSamples)
{
    DeepImagePtr input = makeImage(RectI(0, 0, kWidth, kHeight), 2, 0.1f, 1.f, rgba());
    NodePtr adjust = createOn(PLUGINID_NATRON_DEEPADJUSTBBOX, input);
    ASSERT_TRUE(bool(adjust));
    setDouble(adjust, kDeepAdjustBBoxParamAddPixels, 4., 0);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(adjust, &output));
    ASSERT_TRUE(output != NULL);
    expectSamplesAndDepthsOf(*input, *output);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (U32 s = 0; s < countAt(*input, x, y); ++s) {
                EXPECT_EQ(valueAt(*input, "R", x, y, (int)s), valueAt(*output, "R", x, y, (int)s));
            }
        }
    }
}

TEST_F(DeepChannelMergeTest, CopyBBoxTakesTheSecondInputsRegion)
{
    DeepImagePtr input = makeImage(RectI(0, 0, kWidth, kHeight), 2, 0.1f, 1.f, rgba());
    NodePtr copy = createOn(PLUGINID_NATRON_DEEPCOPYBBOX, input);
    NodePtr bbox = createSyntheticSource(makeImage(RectI(-1, -2, 6, 5), 1, 0.5f, 3.f, rgba()));
    ASSERT_TRUE(bool(copy));
    ASSERT_TRUE(bool(bbox));

    EXPECT_EQ(RectD(0, 0, kWidth, kHeight), regionOf(copy));
    EXPECT_TRUE(isIdentityOfInput(copy, kDeepCopyBBoxInputSource));

    connectNodes(bbox, copy, kDeepCopyBBoxInputBBox, true);
    EXPECT_EQ(RectD(-1, -2, 6, 5), regionOf(copy));

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(copy, &output));
    ASSERT_TRUE(output != NULL);
    expectSamplesAndDepthsOf(*input, *output);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (U32 s = 0; s < countAt(*input, x, y); ++s) {
                EXPECT_EQ(valueAt(*input, "G", x, y, (int)s), valueAt(*output, "G", x, y, (int)s));
            }
        }
    }
}
