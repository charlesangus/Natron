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
#include <cmath>
#include <cstddef>
#include <list>
#include <map>
#include <string>
#include <utility>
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
#include "Engine/DeepPixelOps.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepMerge.h"
#include "Engine/Nodes/Deep/DeepSlice.h"
#include "Engine/Nodes/Deep/DeepToImage.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

std::vector<std::string>
rgbaChannelNames()
{
    std::vector<std::string> names;

    names.push_back("R");
    names.push_back("G");
    names.push_back("B");
    names.push_back("A");

    return names;
}

DeepSample
pointSample(float z,
            float r,
            float g,
            float b,
            float a)
{
    std::vector<float> channels;

    channels.push_back(r);
    channels.push_back(g);
    channels.push_back(b);
    channels.push_back(a);

    return DeepSample(z, z, channels);
}

DeepSample
volumeSample(float z,
             float zback,
             float r,
             float g,
             float b,
             float a)
{
    DeepSample sample = pointSample(z, r, g, b, a);

    sample.zback = zback;

    return sample;
}

struct SynthPixel {
    int x;
    int y;
    std::vector<DeepSample> samples;

    SynthPixel(int x_,
               int y_)
        : x(x_)
        , y(y_)
        , samples()
    {
    }
};

typedef std::vector<SynthPixel> SynthPixels;

DeepImagePtr
makeDeepImage(const RectI& bounds,
              const std::vector<std::string>& channelNames,
              const SynthPixels& pixels,
              bool tidy)
{
    DeepImagePtr image = std::make_shared<DeepImage>(bounds, RenderScale::identity, ViewIdx(0));

    SampleTable& table = image->getSampleTableForWriting();
    for (std::size_t p = 0; p < pixels.size(); ++p) {
        std::size_t index;
        EXPECT_TRUE(deepRenderTestPixelIndex(*image, pixels[p].x, pixels[p].y, &index));
        table.setCount(index, (U32)pixels[p].samples.size());
    }
    table.recomputeOffsets();

    float* z = image->getChannelForWriting("Z").dataForWriting();
    float* zback = image->getChannelForWriting("ZBack").dataForWriting();
    std::vector<float*> channels(channelNames.size());
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        channels[c] = image->getChannelForWriting(channelNames[c]).dataForWriting();
    }

    for (std::size_t p = 0; p < pixels.size(); ++p) {
        std::size_t index;
        EXPECT_TRUE(deepRenderTestPixelIndex(*image, pixels[p].x, pixels[p].y, &index));
        const U64 offset = table.getOffset(index);
        for (std::size_t s = 0; s < pixels[p].samples.size(); ++s) {
            const DeepSample& sample = pixels[p].samples[s];
            z[offset + s] = sample.z;
            zback[offset + s] = sample.zback;
            for (std::size_t c = 0; c < channels.size(); ++c) {
                channels[c][offset + s] = (c < sample.channels.size()) ? sample.channels[c] : 0.f;
            }
        }
    }
    image->setTidy(tidy);

    return image;
}

struct ReadSample {
    float z;
    float zback;
    std::map<std::string, float> values;

    float value(const std::string& channel) const
    {
        const std::map<std::string, float>::const_iterator found = values.find(channel);

        return (found == values.end()) ? -1.f : found->second;
    }
};

std::vector<ReadSample>
samplesAt(const DeepImage& image,
          int x,
          int y)
{
    std::vector<std::string> channelNames;
    std::vector<DeepSample> samples;
    std::vector<ReadSample> out;

    if (!DeepFlatten::getSamplesAtPixel(image, x, y, &channelNames, &samples)) {
        return out;
    }
    for (std::size_t s = 0; s < samples.size(); ++s) {
        ReadSample sample;
        sample.z = samples[s].z;
        sample.zback = samples[s].zback;
        for (std::size_t c = 0; c < channelNames.size(); ++c) {
            sample.values[channelNames[c]] = samples[s].channels[c];
        }
        out.push_back(sample);
    }

    return out;
}

ReadSample
readSample(const DeepSample& sample)
{
    const std::vector<std::string> channels = rgbaChannelNames();
    ReadSample out;

    out.z = sample.z;
    out.zback = sample.zback;
    for (std::size_t c = 0; c < channels.size(); ++c) {
        out.values[channels[c]] = sample.channels[c];
    }

    return out;
}

bool
frontToBack(const ReadSample& a,
            const ReadSample& b)
{
    return a.z < b.z;
}

// The front-to-back "over" of samples that never overlap one another, written without any call
// into DeepPixelOps or DeepFlatten so it can check them.
std::vector<float>
flattenSerial(std::vector<ReadSample> samples)
{
    const std::vector<std::string> channels = rgbaChannelNames();
    std::vector<float> out(channels.size(), 0.f);
    float transmittance = 1.f;

    std::stable_sort(samples.begin(), samples.end(), &frontToBack);
    for (std::size_t s = 0; s < samples.size(); ++s) {
        for (std::size_t c = 0; c < channels.size(); ++c) {
            out[c] += transmittance * samples[s].value(channels[c]);
        }
        transmittance *= 1.f - samples[s].value("A");
    }

    return out;
}

void
expectSampleValues(const ReadSample& sample,
                   const DeepSample& expected,
                   float tolerance)
{
    const std::vector<std::string> channels = rgbaChannelNames();

    EXPECT_NEAR(expected.z, sample.z, tolerance);
    EXPECT_NEAR(expected.zback, sample.zback, tolerance);
    for (std::size_t c = 0; c < channels.size() && c < expected.channels.size(); ++c) {
        EXPECT_NEAR(expected.channels[c], sample.value(channels[c]), tolerance) << "channel " << channels[c];
    }
}

const float*
imagePixel(const Image::ReadAccess& access,
           int x,
           int y)
{
    return (const float*)access.pixelAt(x, y);
}

// A and B of the holdout fixture: the same A point sample held out by a different B at each
// pixel of the row, plus a volumetric A at x == 6 overlapping its B.
const RectI kHoldoutBoundsA(0, 0, 8, 1);
const RectI kHoldoutBoundsB(0, 0, 10, 1);

DeepSample
holdoutPointA()
{
    return pointSample(5.f, 0.4f, 0.2f, 0.1f, 0.5f);
}

SynthPixels
holdoutPixelsA()
{
    SynthPixels pixels;

    for (int x = 0; x < 8; ++x) {
        pixels.push_back(SynthPixel(x, 0));
        pixels.back().samples.push_back((x == 6) ? volumeSample(1.f, 3.f, 0.6f, 0.3f, 0.15f, 0.75f) : holdoutPointA());
    }

    return pixels;
}

SynthPixels
holdoutPixelsB()
{
    SynthPixels pixels;

    pixels.push_back(SynthPixel(0, 0));
    pixels.back().samples.push_back(pointSample(1.f, 1.f, 1.f, 1.f, 1.f));
    pixels.push_back(SynthPixel(1, 0));
    pixels.back().samples.push_back(pointSample(9.f, 1.f, 1.f, 1.f, 1.f));
    pixels.push_back(SynthPixel(2, 0));
    pixels.back().samples.push_back(pointSample(1.f, 0.5f, 0.5f, 0.5f, 0.5f));
    pixels.push_back(SynthPixel(3, 0));
    pixels.back().samples.push_back(volumeSample(1.f, 3.f, 0.75f, 0.75f, 0.75f, 0.75f));
    pixels.push_back(SynthPixel(4, 0));
    pixels.back().samples.push_back(pointSample(2.f, 0.5f, 0.5f, 0.5f, 0.5f));
    pixels.back().samples.push_back(pointSample(1.f, 0.5f, 0.5f, 0.5f, 0.5f));
    pixels.push_back(SynthPixel(5, 0));
    pixels.back().samples.push_back(volumeSample(4.f, 6.f, 0.75f, 0.75f, 0.75f, 0.75f));
    pixels.push_back(SynthPixel(6, 0));
    pixels.back().samples.push_back(volumeSample(2.f, 4.f, 0.75f, 0.75f, 0.75f, 0.75f));
    pixels.push_back(SynthPixel(7, 0));
    pixels.back().samples.push_back(pointSample(5.f, 0.5f, 0.5f, 0.5f, 0.5f));

    return pixels;
}

} // namespace

class DeepHoldoutOutputsTest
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
            (*it)->destroyNode(false, false);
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

    NodePtr createHoldout(DeepMerge::HoldoutOutputEnum output)
    {
        NodePtr merge = createTrackedNode(PLUGINID_NATRON_DEEPMERGE);

        if (!merge) {
            return merge;
        }
        KnobChoice* operation = dynamic_cast<KnobChoice*>(merge->getKnobByName("operation").get());
        KnobChoice* holdoutOutput = dynamic_cast<KnobChoice*>(merge->getKnobByName("holdoutOutput").get());
        if (!operation || !holdoutOutput) {
            return NodePtr();
        }
        operation->setValue((int)DeepMerge::eOperationHoldout);
        holdoutOutput->setValue((int)output);

        return merge;
    }

    NodePtr createDeepSlice(double nearZ,
                            double farZ,
                            double nearFade,
                            double farFade,
                            DeepSlice::KeepEnum keep)
    {
        NodePtr slice = createTrackedNode(PLUGINID_NATRON_DEEPSLICE);

        if (!slice) {
            return slice;
        }
        KnobDouble* nearKnob = dynamic_cast<KnobDouble*>(slice->getKnobByName("near").get());
        KnobDouble* farKnob = dynamic_cast<KnobDouble*>(slice->getKnobByName("far").get());
        KnobDouble* nearFadeKnob = dynamic_cast<KnobDouble*>(slice->getKnobByName("nearFade").get());
        KnobDouble* farFadeKnob = dynamic_cast<KnobDouble*>(slice->getKnobByName("farFade").get());
        KnobChoice* keepKnob = dynamic_cast<KnobChoice*>(slice->getKnobByName("keep").get());
        if (!nearKnob || !farKnob || !nearFadeKnob || !farFadeKnob || !keepKnob) {
            return NodePtr();
        }
        nearKnob->setValue(nearZ);
        farKnob->setValue(farZ);
        nearFadeKnob->setValue(nearFade);
        farFadeKnob->setValue(farFade);
        keepKnob->setValue((int)keep);

        return slice;
    }

    // The holdout fixture's two sources wired into node's A and B.
    bool connectHoldoutSources(const NodePtr& node)
    {
        if (!_holdoutA) {
            std::vector<std::string> channelsB = rgbaChannelNames();
            channelsB.push_back("AOV");
            SynthPixels pixelsB = holdoutPixelsB();
            for (std::size_t p = 0; p < pixelsB.size(); ++p) {
                for (std::size_t s = 0; s < pixelsB[p].samples.size(); ++s) {
                    pixelsB[p].samples[s].channels.push_back(42.f);
                }
            }
            _holdoutA = createSyntheticSource(makeDeepImage(kHoldoutBoundsA, rgbaChannelNames(), holdoutPixelsA(), true));
            _holdoutB = createSyntheticSource(makeDeepImage(kHoldoutBoundsB, channelsB, pixelsB, false));
        }
        if (!_holdoutA || !_holdoutB) {
            return false;
        }

        connectNodes(_holdoutA, node, 0, true);
        connectNodes(_holdoutB, node, 1, true);

        return true;
    }

    EffectInstance::RenderRoIRetCode renderDeepFrame(const NodePtr& node,
                                                     double time,
                                                     const RectI& roi,
                                                     DeepImagePtr* outputDeepImage)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time,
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
        EffectInstance::RenderDeepRoIArgs args(time,
                                               RenderScale::identity,
                                               0 /*mipmapLevel*/,
                                               ViewIdx(0),
                                               false /*byPassCache*/,
                                               roi,
                                               RectD(),
                                               0 /*caller*/,
                                               time);

        return node->getEffectInstance()->renderDeepRoI(args, outputDeepImage);
    }

    EffectInstance::RenderRoIRetCode renderImageFrame(const NodePtr& node,
                                                      double time,
                                                      const RectI& roi,
                                                      const ImageLayerDesc& plane,
                                                      ImagePtr* outputImage)
    {
        outputImage->reset();

        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(time,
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
        EffectInstancePtr effect = node->getEffectInstance();

        RectD rod;
        bool isProjectFormat = false;
        if (effect->getRegionOfDefinition_public(node->getHashValue(), time, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat) == eStatusFailed) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }

        FrameRequestMap request;
        if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0 /*mipmapLevel*/, rod, node, request) == eStatusFailed) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        frameRenderArgs.updateNodesRequest(request);

        std::list<ImageLayerDesc> components;
        components.push_back(plane);
        EffectInstance::RenderRoIArgs args(time,
                                           RenderScale::identity,
                                           0 /*mipmapLevel*/,
                                           ViewIdx(0),
                                           false /*byPassCache*/,
                                           roi,
                                           rod,
                                           components,
                                           eImageBitDepthFloat,
                                           false /*calledFromGetImage*/,
                                           0 /*caller*/,
                                           eStorageModeRAM,
                                           time);
        std::map<ImageLayerDesc, ImagePtr> layers;
        const EffectInstance::RenderRoIRetCode code = effect->renderRoI(args, &layers);
        if ((code == EffectInstance::eRenderRoIRetCodeOk) && !layers.empty()) {
            *outputImage = layers.begin()->second;
        }

        return code;
    }

    std::vector<NodePtr> _nodes;
    NodePtr _holdoutA;
    NodePtr _holdoutB;
    int _nextSlot;
};

TEST_F(DeepHoldoutOutputsTest, HoldoutOutputShowsOnlyInHoldoutAndDefaultsToDeep)
{
    NodePtr merge = createTrackedNode(PLUGINID_NATRON_DEEPMERGE);
    ASSERT_TRUE(merge != NULL);
    KnobChoice* operation = dynamic_cast<KnobChoice*>(merge->getKnobByName("operation").get());
    KnobChoice* holdoutOutput = dynamic_cast<KnobChoice*>(merge->getKnobByName("holdoutOutput").get());
    ASSERT_TRUE(operation != NULL);
    ASSERT_TRUE(holdoutOutput != NULL);

    EXPECT_EQ((int)DeepMerge::eHoldoutOutputDeep, holdoutOutput->getValue());
    EXPECT_TRUE(holdoutOutput->getIsSecret());
    EXPECT_EQ(eDataKindDeep, merge->getEffectInstance()->getOutputDataKind());

    holdoutOutput->setValue((int)DeepMerge::eHoldoutOutputFlattened);
    EXPECT_EQ(eDataKindDeep, merge->getEffectInstance()->getOutputDataKind());

    operation->setValue((int)DeepMerge::eOperationHoldout);
    EXPECT_FALSE(holdoutOutput->getIsSecret());
    EXPECT_EQ(eDataKindImage, merge->getEffectInstance()->getOutputDataKind());

    holdoutOutput->setValue((int)DeepMerge::eHoldoutOutputMatte);
    EXPECT_EQ(eDataKindImage, merge->getEffectInstance()->getOutputDataKind());

    holdoutOutput->setValue((int)DeepMerge::eHoldoutOutputDeep);
    EXPECT_EQ(eDataKindDeep, merge->getEffectInstance()->getOutputDataKind());

    operation->setValue((int)DeepMerge::eOperationCombine);
    EXPECT_TRUE(holdoutOutput->getIsSecret());
}

TEST_F(DeepHoldoutOutputsTest, DeepOutputMatchesTheHoldoutBeforeOutputsWereAdded)
{
    NodePtr merge = createHoldout(DeepMerge::eHoldoutOutputDeep);
    ASSERT_TRUE(merge != NULL);
    ASSERT_TRUE(connectHoldoutSources(merge));

    DeepImagePtr held;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(merge, 1., kHoldoutBoundsB, &held));
    ASSERT_TRUE(held != NULL);
    EXPECT_TRUE(kHoldoutBoundsA == held->getBounds());
    EXPECT_TRUE(held->isTidy());
    EXPECT_FALSE(held->hasChannel("AOV"));
    EXPECT_EQ((U64)9, held->getSampleTable().getTotalSampleCount());

    const float tolerance = 1e-5f;
    const DeepSample expected[8] = {
        pointSample(5.f, 0.f, 0.f, 0.f, 0.f),
        holdoutPointA(),
        pointSample(5.f, 0.2f, 0.1f, 0.05f, 0.25f),
        pointSample(5.f, 0.1f, 0.05f, 0.025f, 0.125f),
        pointSample(5.f, 0.1f, 0.05f, 0.025f, 0.125f),
        pointSample(5.f, 0.2f, 0.1f, 0.05f, 0.25f),
        DeepSample(),
        pointSample(5.f, 0.3f, 0.15f, 0.075f, 0.375f),
    };
    for (int x = 0; x < 8; ++x) {
        const std::vector<ReadSample> samples = samplesAt(*held, x, 0);
        if (x == 6) {
            ASSERT_EQ((std::size_t)2, samples.size());
            expectSampleValues(samples[0], volumeSample(1.f, 2.f, 0.4f, 0.2f, 0.1f, 0.5f), tolerance);
            expectSampleValues(samples[1], volumeSample(2.f, 3.f, 0.3f, 0.15f, 0.075f, 0.375f), tolerance);
            continue;
        }
        ASSERT_EQ((std::size_t)1, samples.size()) << "at x " << x;
        expectSampleValues(samples[0], expected[x], tolerance);
    }
}

TEST_F(DeepHoldoutOutputsTest, FlattenedOutputEqualsTheDeepOutputFlattenedByDeepToImage)
{
    NodePtr deepMerge = createHoldout(DeepMerge::eHoldoutOutputDeep);
    NodePtr flatMerge = createHoldout(DeepMerge::eHoldoutOutputFlattened);
    NodePtr toImage = createTrackedNode(PLUGINID_NATRON_DEEPTOIMAGE);
    ASSERT_TRUE(deepMerge != NULL);
    ASSERT_TRUE(flatMerge != NULL);
    ASSERT_TRUE(toImage != NULL);
    ASSERT_TRUE(connectHoldoutSources(deepMerge));
    ASSERT_TRUE(connectHoldoutSources(flatMerge));
    connectNodes(deepMerge, toImage, 0, true);
    EXPECT_EQ(eDataKindImage, flatMerge->getEffectInstance()->getOutputDataKind());

    ImagePtr reference;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderImageFrame(toImage, 1., kHoldoutBoundsA, ImageLayerDesc::getRGBAComponents(), &reference));
    ASSERT_TRUE(reference != NULL);
    ASSERT_EQ(4u, reference->getComponentsCount());

    ImagePtr flattened;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderImageFrame(flatMerge, 1., kHoldoutBoundsA, ImageLayerDesc::getRGBAComponents(), &flattened));
    ASSERT_TRUE(flattened != NULL);
    ASSERT_EQ(eImageBitDepthFloat, flattened->getBitDepth());
    ASSERT_EQ(4u, flattened->getComponentsCount());
    ASSERT_TRUE(flattened->getBounds().contains(kHoldoutBoundsA));

    Image::ReadAccess referenceAccess = reference->getReadRights();
    Image::ReadAccess flattenedAccess = flattened->getReadRights();
    for (int x = kHoldoutBoundsA.x1; x < kHoldoutBoundsA.x2; ++x) {
        const float* expected = imagePixel(referenceAccess, x, 0);
        const float* actual = imagePixel(flattenedAccess, x, 0);
        ASSERT_TRUE(expected != NULL);
        ASSERT_TRUE(actual != NULL);
        for (int c = 0; c < 4; ++c) {
            EXPECT_EQ(expected[c], actual[c]) << "at x " << x << " channel " << c;
        }
    }

    // x == 2: half of A's point survives a half-transparent B in front.
    EXPECT_NEAR(0.25f, imagePixel(flattenedAccess, 2, 0)[3], 1e-6f);
}

TEST_F(DeepHoldoutOutputsTest, MatteOutputIsTheAlphaOfTheHeldOutSamples)
{
    NodePtr flatMerge = createHoldout(DeepMerge::eHoldoutOutputFlattened);
    NodePtr matteMerge = createHoldout(DeepMerge::eHoldoutOutputMatte);
    ASSERT_TRUE(flatMerge != NULL);
    ASSERT_TRUE(matteMerge != NULL);
    ASSERT_TRUE(connectHoldoutSources(flatMerge));
    ASSERT_TRUE(connectHoldoutSources(matteMerge));
    EXPECT_EQ(eDataKindImage, matteMerge->getEffectInstance()->getOutputDataKind());

    ImagePtr flattened;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderImageFrame(flatMerge, 1., kHoldoutBoundsA, ImageLayerDesc::getRGBAComponents(), &flattened));
    ASSERT_TRUE(flattened != NULL);

    ImagePtr matte;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderImageFrame(matteMerge, 1., kHoldoutBoundsA, ImageLayerDesc::getAlphaComponents(), &matte));
    ASSERT_TRUE(matte != NULL);
    ASSERT_EQ(eImageBitDepthFloat, matte->getBitDepth());
    ASSERT_EQ(1u, matte->getComponentsCount());

    // Each held-out A pixel holds samples that never overlap, so the serial composite of the
    // expected deep samples gives the alpha the matte must carry.
    const float expectedAlpha[8] = { 0.f, 0.5f, 0.25f, 0.125f, 0.125f, 0.25f, 1.f - (1.f - 0.5f) * (1.f - 0.375f), 0.375f };

    Image::ReadAccess flattenedAccess = flattened->getReadRights();
    Image::ReadAccess matteAccess = matte->getReadRights();
    for (int x = kHoldoutBoundsA.x1; x < kHoldoutBoundsA.x2; ++x) {
        const float* flat = imagePixel(flattenedAccess, x, 0);
        const float* alpha = imagePixel(matteAccess, x, 0);
        ASSERT_TRUE(flat != NULL);
        ASSERT_TRUE(alpha != NULL);
        EXPECT_EQ(flat[3], alpha[0]) << "at x " << x;
        EXPECT_NEAR(expectedAlpha[x], alpha[0], 1e-5f) << "at x " << x;
    }
}

TEST_F(DeepHoldoutOutputsTest, DeepSliceIsRegisteredAndDefaultsToKeepingEverything)
{
    NodePtr slice = createTrackedNode(PLUGINID_NATRON_DEEPSLICE);
    ASSERT_TRUE(slice != NULL);
    EXPECT_EQ(eDataKindDeep, slice->getEffectInstance()->getOutputDataKind());

    KnobDouble* nearKnob = dynamic_cast<KnobDouble*>(slice->getKnobByName("near").get());
    KnobDouble* farKnob = dynamic_cast<KnobDouble*>(slice->getKnobByName("far").get());
    KnobDouble* nearFade = dynamic_cast<KnobDouble*>(slice->getKnobByName("nearFade").get());
    KnobDouble* farFade = dynamic_cast<KnobDouble*>(slice->getKnobByName("farFade").get());
    KnobChoice* keep = dynamic_cast<KnobChoice*>(slice->getKnobByName("keep").get());
    ASSERT_TRUE(nearKnob != NULL);
    ASSERT_TRUE(farKnob != NULL);
    ASSERT_TRUE(nearFade != NULL);
    ASSERT_TRUE(farFade != NULL);
    ASSERT_TRUE(keep != NULL);
    EXPECT_EQ(0., nearKnob->getValue());
    EXPECT_EQ(1e30, farKnob->getValue());
    EXPECT_EQ(0., nearFade->getValue());
    EXPECT_EQ(0., farFade->getValue());
    EXPECT_EQ((int)DeepSlice::eKeepInside, keep->getValue());

    const RectI bounds(0, 0, 2, 1);
    SynthPixels pixels;
    pixels.push_back(SynthPixel(0, 0));
    pixels.back().samples.push_back(pointSample(3.f, 0.2f, 0.2f, 0.2f, 0.5f));
    pixels.back().samples.push_back(volumeSample(4.f, 8.f, 0.3f, 0.3f, 0.3f, 0.6f));
    NodePtr source = createSyntheticSource(makeDeepImage(bounds, rgbaChannelNames(), pixels, true));
    ASSERT_TRUE(source != NULL);
    connectNodes(source, slice, 0, true);

    DeepImagePtr out;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(slice, 1., bounds, &out));
    ASSERT_TRUE(out != NULL);
    const std::vector<ReadSample> samples = samplesAt(*out, 0, 0);
    ASSERT_EQ((std::size_t)2, samples.size());
    expectSampleValues(samples[0], pixels[0].samples[0], 0.f);
    expectSampleValues(samples[1], pixels[0].samples[1], 0.f);
}

TEST_F(DeepHoldoutOutputsTest, DeepSliceSplitsAVolumeAcrossTheCutAndConservesItsAlpha)
{
    const RectI bounds(0, 0, 1, 1);
    const DeepSample volume = volumeSample(0.f, 10.f, 0.6f, 0.45f, 0.3f, 0.75f);
    SynthPixels pixels;
    pixels.push_back(SynthPixel(0, 0));
    pixels.back().samples.push_back(volume);
    NodePtr source = createSyntheticSource(makeDeepImage(bounds, rgbaChannelNames(), pixels, true));
    NodePtr inside = createDeepSlice(5., 1e30, 0., 0., DeepSlice::eKeepInside);
    NodePtr outside = createDeepSlice(5., 1e30, 0., 0., DeepSlice::eKeepOutside);
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(inside != NULL);
    ASSERT_TRUE(outside != NULL);
    connectNodes(source, inside, 0, true);
    connectNodes(source, outside, 0, true);

    DeepImagePtr back;
    DeepImagePtr front;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(inside, 1., bounds, &back));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(outside, 1., bounds, &front));
    ASSERT_TRUE(back != NULL);
    ASSERT_TRUE(front != NULL);
    EXPECT_TRUE(back->isTidy());

    const std::vector<ReadSample> backSamples = samplesAt(*back, 0, 0);
    const std::vector<ReadSample> frontSamples = samplesAt(*front, 0, 0);
    ASSERT_EQ((std::size_t)1, backSamples.size());
    ASSERT_EQ((std::size_t)1, frontSamples.size());

    // Halving a volume of alpha 0.75 leaves 1 - sqrt(1 - 0.75) = 0.5 in each half, with the
    // colour in the same proportion to alpha.
    const float tolerance = 1e-5f;
    expectSampleValues(frontSamples[0], volumeSample(0.f, 5.f, 0.4f, 0.3f, 0.2f, 0.5f), tolerance);
    expectSampleValues(backSamples[0], volumeSample(5.f, 10.f, 0.4f, 0.3f, 0.2f, 0.5f), tolerance);

    const float frontAlpha = frontSamples[0].value("A");
    const float backAlpha = backSamples[0].value("A");
    EXPECT_NEAR(0.75f, frontAlpha + (1.f - frontAlpha) * backAlpha, tolerance);
}

TEST_F(DeepHoldoutOutputsTest, DeepSliceFadesRampLinearlyFromEachCut)
{
    const RectI bounds(0, 0, 8, 1);
    const float depths[8] = { 9.f, 10.f, 11.f, 12.f, 14.f, 50.f, 98.f, 100.f };
    const float weights[8] = { 0.f, 0.f, 0.25f, 0.5f, 1.f, 1.f, 0.5f, 0.f };
    SynthPixels pixels;
    for (int x = 0; x < 8; ++x) {
        pixels.push_back(SynthPixel(x, 0));
        pixels.back().samples.push_back(pointSample(depths[x], 0.8f, 0.4f, 0.2f, 0.8f));
    }
    NodePtr source = createSyntheticSource(makeDeepImage(bounds, rgbaChannelNames(), pixels, true));
    NodePtr slice = createDeepSlice(10., 100., 4., 4., DeepSlice::eKeepInside);
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(slice != NULL);
    connectNodes(source, slice, 0, true);

    DeepImagePtr out;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(slice, 1., bounds, &out));
    ASSERT_TRUE(out != NULL);

    for (int x = 0; x < 8; ++x) {
        const std::vector<ReadSample> samples = samplesAt(*out, x, 0);
        if (weights[x] == 0.f) {
            EXPECT_TRUE(samples.empty()) << "at x " << x;
            continue;
        }
        ASSERT_EQ((std::size_t)1, samples.size()) << "at x " << x;
        const float w = weights[x];
        expectSampleValues(samples[0], pointSample(depths[x], 0.8f * w, 0.4f * w, 0.2f * w, 0.8f * w), 1e-6f);
    }
}

TEST_F(DeepHoldoutOutputsTest, DeepSliceInsideAndOutsideAreComplements)
{
    const RectI bounds(0, 0, 3, 1);
    SynthPixels pixels;
    pixels.push_back(SynthPixel(0, 0));
    pixels.back().samples.push_back(pointSample(1.f, 0.3f, 0.2f, 0.1f, 0.4f));
    pixels.back().samples.push_back(volumeSample(2.f, 7.f, 0.5f, 0.4f, 0.3f, 0.7f));
    pixels.back().samples.push_back(pointSample(9.f, 0.6f, 0.6f, 0.6f, 0.9f));
    pixels.push_back(SynthPixel(1, 0));
    pixels.back().samples.push_back(volumeSample(0.f, 20.f, 0.9f, 0.6f, 0.3f, 0.95f));
    pixels.push_back(SynthPixel(2, 0));
    pixels.back().samples.push_back(pointSample(4.f, 0.5f, 0.5f, 0.5f, 0.5f));
    pixels.back().samples.push_back(pointSample(12.f, 0.5f, 0.5f, 0.5f, 0.5f));
    NodePtr source = createSyntheticSource(makeDeepImage(bounds, rgbaChannelNames(), pixels, true));
    NodePtr inside = createDeepSlice(3., 10., 2., 1.5, DeepSlice::eKeepInside);
    NodePtr outside = createDeepSlice(3., 10., 2., 1.5, DeepSlice::eKeepOutside);
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(inside != NULL);
    ASSERT_TRUE(outside != NULL);
    connectNodes(source, inside, 0, true);
    connectNodes(source, outside, 0, true);

    DeepImagePtr in;
    DeepImagePtr out;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(inside, 1., bounds, &in));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(outside, 1., bounds, &out));
    ASSERT_TRUE(in != NULL);
    ASSERT_TRUE(out != NULL);

    const std::vector<std::string> channels = rgbaChannelNames();
    for (std::size_t p = 0; p < pixels.size(); ++p) {
        // Both sides cut a sample at the same depths, so a piece kept by both is the same
        // [z, zback] on each, and its two weighted copies add back up to the unweighted piece.
        std::map<std::pair<float, float>, ReadSample> summed;
        for (int side = 0; side < 2; ++side) {
            const std::vector<ReadSample> samples = samplesAt(*((side == 0) ? in : out), pixels[p].x, pixels[p].y);
            for (std::size_t s = 0; s < samples.size(); ++s) {
                const std::pair<float, float> key(samples[s].z, samples[s].zback);
                std::map<std::pair<float, float>, ReadSample>::iterator found = summed.find(key);
                if (found == summed.end()) {
                    summed[key] = samples[s];
                    continue;
                }
                for (std::size_t c = 0; c < channels.size(); ++c) {
                    found->second.values[channels[c]] += samples[s].value(channels[c]);
                }
            }
        }

        std::vector<ReadSample> combined;
        for (std::map<std::pair<float, float>, ReadSample>::const_iterator it = summed.begin(); it != summed.end(); ++it) {
            combined.push_back(it->second);
        }
        std::vector<ReadSample> original;
        for (std::size_t s = 0; s < pixels[p].samples.size(); ++s) {
            original.push_back(readSample(pixels[p].samples[s]));
        }

        const std::vector<float> expected = flattenSerial(original);
        const std::vector<float> actual = flattenSerial(combined);
        for (std::size_t c = 0; c < channels.size(); ++c) {
            EXPECT_NEAR(expected[c], actual[c], 1e-5f) << "at x " << pixels[p].x << " channel " << channels[c];
        }
    }
}

TEST_F(DeepHoldoutOutputsTest, DeepSliceWithNearAtOrPastFarIsEmptyWithAWarning)
{
    const RectI bounds(0, 0, 2, 1);
    SynthPixels pixels;
    pixels.push_back(SynthPixel(0, 0));
    pixels.back().samples.push_back(pointSample(5.f, 0.5f, 0.5f, 0.5f, 0.5f));
    pixels.push_back(SynthPixel(1, 0));
    pixels.back().samples.push_back(volumeSample(1.f, 9.f, 0.5f, 0.5f, 0.5f, 0.5f));
    NodePtr source = createSyntheticSource(makeDeepImage(bounds, rgbaChannelNames(), pixels, true));
    NodePtr equal = createDeepSlice(5., 5., 0., 0., DeepSlice::eKeepInside);
    NodePtr reversed = createDeepSlice(8., 2., 0., 0., DeepSlice::eKeepOutside);
    ASSERT_TRUE(source != NULL);
    ASSERT_TRUE(equal != NULL);
    ASSERT_TRUE(reversed != NULL);
    connectNodes(source, equal, 0, true);
    connectNodes(source, reversed, 0, true);

    const NodePtr slices[2] = { equal, reversed };
    for (int i = 0; i < 2; ++i) {
        DeepImagePtr out;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(slices[i], 1., bounds, &out));
        ASSERT_TRUE(out != NULL);
        EXPECT_EQ((U64)0, out->getSampleTable().getTotalSampleCount());

        ASSERT_TRUE(slices[i]->hasPersistentMessage());
        QString message;
        int type = 0;
        slices[i]->getPersistentMessage(&message, &type, false);
        EXPECT_EQ((int)eMessageTypeWarning, type);
    }
}
