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
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "DeepColorOpTestEffect.h"
#include "DeepRenderTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepAdd.h"
#include "Engine/Nodes/Deep/DeepClamp.h"
#include "Engine/Nodes/Deep/DeepGamma.h"
#include "Engine/Nodes/Deep/DeepGrade.h"
#include "Engine/Nodes/Deep/DeepInvert.h"
#include "Engine/Nodes/Deep/DeepMultiply.h"
#include "Engine/Nodes/Deep/DeepPosterize.h"
#include "Engine/Nodes/Deep/DeepSaturation.h"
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
const double kTolerance = 1e-6;
const char* const kColorNames[] = { "R", "G", "B" };

struct Sample {
    float z;
    float zback;
    float r;
    float g;
    float b;
    float a;
};

typedef std::vector<Sample> Pixel;

Sample
makeSample(float z,
           float zback,
           float r,
           float g,
           float b,
           float a)
{
    Sample s;

    s.z = z;
    s.zback = zback;
    s.r = r;
    s.g = g;
    s.b = b;
    s.a = a;

    return s;
}

// An image of kWidth x kHeight with channels R, G, B and A, pixel (x, y) holding the samples
// pixelAt(x, y) returns, front to back.
DeepImagePtr
makeImage(const std::function<Pixel(int, int)>& pixelAt)
{
    const RectI bounds(0, 0, kWidth, kHeight);
    DeepImagePtr image = std::make_shared<DeepImage>(bounds, RenderScale::identity, ViewIdx(0));
    SampleTable& table = image->getSampleTableForWriting();

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            table.setCount((std::size_t)((y * kWidth) + x), (U32)pixelAt(x, y).size());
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
            const Pixel pixel = pixelAt(x, y);
            const U64 offset = table.getOffset((std::size_t)((y * kWidth) + x));
            for (std::size_t s = 0; s < pixel.size(); ++s) {
                z[offset + s] = pixel[s].z;
                zback[offset + s] = pixel[s].zback;
                r[offset + s] = pixel[s].r;
                g[offset + s] = pixel[s].g;
                b[offset + s] = pixel[s].b;
                a[offset + s] = pixel[s].a;
            }
        }
    }
    image->setTidy(true);

    return image;
}

// Two samples per pixel: a translucent one varying with x and y, and a volumetric one behind
// it whose alpha is zero on every third diagonal. Every colour of a sample with alpha stays below
// that alpha, so the unpremultiplied values lie in 0..1; a zero-alpha sample still carries
// colour, so that processing it would show.
Pixel
mixedPixel(int x,
           int y)
{
    Pixel pixel;
    const float backAlpha = (((x + y) % 3) == 0) ? 0.f : 0.8f;
    const float backScale = (backAlpha == 0.f) ? 1.f : backAlpha;

    pixel.push_back(makeSample(1.f + (0.25f * x), 1.f + (0.25f * x), 0.05f * (x + 1), 0.0625f * (y + 1), 0.3f, 0.5f));
    pixel.push_back(makeSample(4.f + y, 5.f + y, (backScale * 0.1f) * (x % 4), backScale * 0.6f, backScale * 0.25f, backAlpha));

    return pixel;
}

struct ReadSample {
    float z;
    float zback;
    std::map<std::string, float> values;

    float value(const std::string& name) const
    {
        const std::map<std::string, float>::const_iterator found = values.find(name);

        return (found == values.end()) ? 0.f : found->second;
    }
};

// The samples of (x, y) in storage order; none outside the image.
std::vector<ReadSample>
samplesAt(const DeepImage& image,
          int x,
          int y)
{
    std::vector<ReadSample> out;
    std::vector<std::string> names;
    std::vector<DeepSample> samples;

    if (!image.getBounds().contains(x, y) || !DeepFlatten::getSamplesAtPixel(image, x, y, &names, &samples)) {
        return out;
    }
    for (std::size_t s = 0; s < samples.size(); ++s) {
        ReadSample sample;
        sample.z = samples[s].z;
        sample.zback = samples[s].zback;
        for (std::size_t c = 0; c < names.size(); ++c) {
            sample.values[names[c]] = samples[s].channels[c];
        }
        out.push_back(sample);
    }

    return out;
}

// The expected value of one colour channel at one sample, given the input sample and the
// colour index: what the node should write.
typedef std::function<double(const ReadSample&, int)> ExpectedChannel;

// Compares every sample of output against input: depths and alpha unchanged, each colour
// channel equal to expected within kTolerance.
void
expectEverySample(const DeepImage& input,
                  const DeepImage& output,
                  const std::function<double(int, int, const ReadSample&, int)>& expected)
{
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const std::vector<ReadSample> in = samplesAt(input, x, y);
            const std::vector<ReadSample> out = samplesAt(output, x, y);
            ASSERT_EQ(in.size(), out.size()) << "at " << x << "," << y;
            for (std::size_t s = 0; s < in.size(); ++s) {
                EXPECT_EQ(in[s].z, out[s].z) << "at " << x << "," << y;
                EXPECT_EQ(in[s].zback, out[s].zback) << "at " << x << "," << y;
                EXPECT_EQ(in[s].value("A"), out[s].value("A")) << "at " << x << "," << y;
                for (int c = 0; c < 3; ++c) {
                    EXPECT_NEAR(expected(x, y, in[s], c), out[s].value(kColorNames[c]), kTolerance)
                        << kColorNames[c] << " of sample " << s << " at " << x << "," << y;
                }
            }
        }
    }
}

// The base's per-channel pipeline written out independently: unpremult, op, blend by mask,
// premult, with a zero-alpha sample left alone when unpremultiplying.
double
throughBase(double original,
            double alpha,
            bool unpremult,
            double mask,
            const std::function<double(double)>& op)
{
    if (mask == 0.) {
        return original;
    }
    if (unpremult) {
        if (alpha == 0.) {
            return original;
        }
        const double v = original / alpha;

        return ((op(v) * mask) + (v * (1. - mask))) * alpha;
    }

    return (op(original) * mask) + (original * (1. - mask));
}

ExpectedChannel
perChannelOp(bool unpremult,
             const std::function<double(double, int)>& op)
{
    return [unpremult, op](const ReadSample& in, int c) {
        return throughBase(in.value(kColorNames[c]), in.value("A"), unpremult, 1., [op, c](double v) { return op(v, c); });
    };
}

// The R channel of ImageRenderTestSource at (x, y), as the side mask reads it.
double
sideMaskAt(int x,
           int y)
{
    return imageRenderTestValue(0, x, y, 0);
}
} // namespace

class DeepColorNodesTest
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

    // A source serving image.
    NodePtr createSourceOf(const DeepImagePtr& image)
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

        return source;
    }

    // A pluginID node reading image, or null when either node cannot be created.
    NodePtr createNodeOn(const char* pluginID,
                         const DeepImagePtr& image)
    {
        NodePtr source = createSourceOf(image);
        if (!source) {
            return NodePtr();
        }
        NodePtr node = createTrackedNode(pluginID);
        if (!node) {
            return NodePtr();
        }
        connectNodes(source, node, 0, true);

        return node;
    }

    // Connects an ImageRenderTestSource to node's Mask input and selects its R channel.
    bool connectSideMask(const NodePtr& node)
    {
        NodePtr mask = createTrackedNode(kTestPluginIDImageRenderSource);
        if (!mask) {
            return false;
        }
        connectNodes(mask, node, 1, true);

        KnobBool* maskEnabled = dynamic_cast<KnobBool*>(node->getKnobByName("enableMask_Mask").get());
        KnobChannelSelect* maskSelect = dynamic_cast<KnobChannelSelect*>(node->getKnobByName("maskChannel_Mask").get());
        if (!maskEnabled || !maskSelect) {
            return false;
        }
        maskEnabled->setValue(true);
        maskSelect->set(std::string(kNatronColorViewRGBA) + ".R");

        return true;
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setColor(const NodePtr& node,
                         const char* name,
                         double r,
                         double g,
                         double b)
    {
        KnobColor* knob = dynamic_cast<KnobColor*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(r, ViewSpec::all(), 0);
        knob->setValue(g, ViewSpec::all(), 1);
        knob->setValue(b, ViewSpec::all(), 2);
    }

    static void setColor(const NodePtr& node,
                         const char* name,
                         double value)
    {
        setColor(node, name, value, value, value);
    }

    static void setDeepMask(const NodePtr& node,
                            const std::string& channel)
    {
        KnobChannelSelect* knob = dynamic_cast<KnobChannelSelect*>(node->getKnobByName(kDeepColorOpParamDeepMask).get());

        ASSERT_TRUE(knob != NULL);
        knob->set(channel);
    }

    EffectInstance::RenderRoIRetCode renderDeepFrame(const NodePtr& node,
                                                     DeepImagePtr* outputDeepImage)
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
                                               RenderScale::identity,
                                               0 /*mipmapLevel*/,
                                               ViewIdx(0),
                                               false /*byPassCache*/,
                                               RectI(0, 0, kWidth, kHeight),
                                               RectD(),
                                               0 /*caller*/,
                                               kTime);

        return node->getEffectInstance()->renderDeepRoI(args, outputDeepImage);
    }

    // Renders node and checks every sample against expected.
    void expectRender(const NodePtr& node,
                      const DeepImagePtr& input,
                      const std::function<double(int, int, const ReadSample&, int)>& expected)
    {
        DeepImagePtr output;

        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
        ASSERT_TRUE(output != NULL);
        expectEverySample(*input, *output, expected);
    }

    void expectRender(const NodePtr& node,
                      const DeepImagePtr& input,
                      const ExpectedChannel& expected)
    {
        expectRender(node, input, [expected](int, int, const ReadSample& in, int c) { return expected(in, c); });
    }

    std::vector<NodePtr> _nodes;
    int _nextSlot;
};

TEST_F(DeepColorNodesTest, BaseUnpremultipliesAndLeavesZeroAlphaSamplesAlone)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return deepColorOpTestApply(v); }));
}

TEST_F(DeepColorNodesTest, BaseWithoutUnpremultProcessesStoredValuesIncludingZeroAlpha)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    setBool(node, kDeepColorOpParamUnpremult, false);
    expectRender(node, input, perChannelOp(false, [](double v, int) { return deepColorOpTestApply(v); }));
}

TEST_F(DeepColorNodesTest, BaseMixZeroIsBitExact)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    setDouble(node, kOfxMixParamName, 0.);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
    ASSERT_TRUE(output != NULL);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const std::vector<ReadSample> in = samplesAt(*input, x, y);
            const std::vector<ReadSample> out = samplesAt(*output, x, y);
            ASSERT_EQ(in.size(), out.size());
            for (std::size_t s = 0; s < in.size(); ++s) {
                EXPECT_EQ(in[s].z, out[s].z);
                EXPECT_EQ(in[s].zback, out[s].zback);
                EXPECT_EQ(in[s].values, out[s].values) << "at " << x << "," << y;
            }
        }
    }
}

TEST_F(DeepColorNodesTest, BaseMixHalfBlendsUnpremultipliedValues)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    setDouble(node, kOfxMixParamName, 0.5);
    expectRender(node, input, [](const ReadSample& in, int c) {
        return throughBase(in.value(kColorNames[c]), in.value("A"), true, 0.5, &deepColorOpTestApply);
    });
}

TEST_F(DeepColorNodesTest, BaseUnconnectedSideMaskIsIgnored)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    setBool(node, "enableMask_Mask", true);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return deepColorOpTestApply(v); }));
}

TEST_F(DeepColorNodesTest, BaseSideMaskScalesTheEffectPerPixel)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    ASSERT_TRUE(connectSideMask(node));
    expectRender(node, input, [](int x, int y, const ReadSample& in, int c) {
        return throughBase(in.value(kColorNames[c]), in.value("A"), true, sideMaskAt(x, y), &deepColorOpTestApply);
    });
}

TEST_F(DeepColorNodesTest, BaseInvertMaskUsesOneMinusTheSideMask)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    ASSERT_TRUE(connectSideMask(node));
    setBool(node, kOfxMaskInvertParamName, true);
    expectRender(node, input, [](int x, int y, const ReadSample& in, int c) {
        return throughBase(in.value(kColorNames[c]), in.value("A"), true, 1. - sideMaskAt(x, y), &deepColorOpTestApply);
    });
}

TEST_F(DeepColorNodesTest, BaseDeepMaskReadsAChannelOfEachSample)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    setDeepMask(node, std::string(kNatronColorViewRGBA) + ".G");
    setBool(node, kDeepColorOpParamUnpremultDeepMask, false);
    expectRender(node, input, [](const ReadSample& in, int c) {
        return throughBase(in.value(kColorNames[c]), in.value("A"), true, in.value("G"), &deepColorOpTestApply);
    });
}

TEST_F(DeepColorNodesTest, BaseDeepMaskChannelMissingFromSourcePassesInputThrough)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    setDeepMask(node, "MissingLayer.R");
    expectRender(node, input, [](const ReadSample& in, int c) {
        return in.value(kColorNames[c]);
    });
}

TEST_F(DeepColorNodesTest, BaseDeepMaskUnpremultipliedByAlpha)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    setDeepMask(node, std::string(kNatronColorViewRGBA) + ".G");
    expectRender(node, input, [](const ReadSample& in, int c) {
        const double alpha = in.value("A");
        const double deep = (alpha != 0.) ? (in.value("G") / alpha) : 0.;

        return throughBase(in.value(kColorNames[c]), alpha, true, deep, &deepColorOpTestApply);
    });
}

TEST_F(DeepColorNodesTest, BaseInvertDeepMask)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    setDeepMask(node, std::string(kNatronColorViewRGBA) + ".G");
    setBool(node, kDeepColorOpParamUnpremultDeepMask, false);
    setBool(node, kDeepColorOpParamInvertDeepMask, true);
    expectRender(node, input, [](const ReadSample& in, int c) {
        return throughBase(in.value(kColorNames[c]), in.value("A"), true, 1. - in.value("G"), &deepColorOpTestApply);
    });
}

TEST_F(DeepColorNodesTest, BaseLeavesAlphaUnchangedWhenSelected)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(kTestPluginIDDeepColorOp, input);

    ASSERT_TRUE(node != NULL);
    KnobChannelSet* channels = dynamic_cast<KnobChannelSet*>(node->getKnobByName(kDeepColorOpParamChannels).get());
    ASSERT_TRUE(channels != NULL);
    channels->setLayer(0, kNatronColorViewRGBA, NULL);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return deepColorOpTestApply(v); }));
}

TEST_F(DeepColorNodesTest, AddAddsPerChannelValues)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPADD, input);

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepScalarOpParamValue, 0.1, 0.2, 0.3);
    const double add[3] = { 0.1, 0.2, 0.3 };
    expectRender(node, input, perChannelOp(true, [add](double v, int c) { return v + add[c]; }));
}

TEST_F(DeepColorNodesTest, MultiplyMultipliesPerChannelValues)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPMULTIPLY, input);

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepScalarOpParamValue, 0.5, 2., 3.);
    const double mul[3] = { 0.5, 2., 3. };
    expectRender(node, input, perChannelOp(true, [mul](double v, int c) { return v * mul[c]; }));
}

TEST_F(DeepColorNodesTest, GammaRaisesToOneOverValue)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPGAMMA, input);

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepScalarOpParamValue, 2., 0.5, 1.);
    const double gamma[3] = { 2., 0.5, 1. };
    expectRender(node, input, perChannelOp(true, [gamma](double v, int c) { return (v > 0.) ? std::pow(v, 1. / gamma[c]) : v; }));
}

TEST_F(DeepColorNodesTest, ScalarOpsDefaultToIdentity)
{
    const char* const ids[] = { PLUGINID_NATRON_DEEPADD, PLUGINID_NATRON_DEEPMULTIPLY, PLUGINID_NATRON_DEEPGAMMA };

    for (int i = 0; i < 3; ++i) {
        const DeepImagePtr input = makeImage(&mixedPixel);
        NodePtr node = createNodeOn(ids[i], input);

        ASSERT_TRUE(node != NULL) << ids[i];
        expectRender(node, input, perChannelOp(true, [](double v, int) { return v; }));
    }
}

TEST_F(DeepColorNodesTest, InvertReplacesByOneMinus)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPINVERT, input);

    ASSERT_TRUE(node != NULL);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return 1. - v; }));
}

namespace {
// One sample per pixel spreading values from below 0 to above 1 across x and the channels.
Pixel
widePixel(int x,
          int y)
{
    Pixel pixel;
    const float base = -0.5f + (0.25f * x);

    pixel.push_back(makeSample(1.f + y, 1.f + y, base, base + 0.1f, base + 0.2f, 1.f));

    return pixel;
}

double
clampedTo01(double v)
{
    return std::min(1., std::max(0., v));
}
} // namespace

TEST_F(DeepColorNodesTest, InvertClampHoldsTheResultToZeroOne)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPINVERT, input);

    ASSERT_TRUE(node != NULL);
    setBool(node, kDeepInvertParamClamp, true);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return clampedTo01(1. - v); }));
}

TEST_F(DeepColorNodesTest, ClampDefaultsHoldToZeroOne)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCLAMP, input);

    ASSERT_TRUE(node != NULL);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return clampedTo01(v); }));
}

TEST_F(DeepColorNodesTest, ClampMinimumAlone)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCLAMP, input);

    ASSERT_TRUE(node != NULL);
    setBool(node, kDeepClampParamMaximumEnable, false);
    setColor(node, kDeepClampParamMinimum, 0.3);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return std::max(0.3, v); }));
}

TEST_F(DeepColorNodesTest, ClampMinimumEnableOffLeavesLowValues)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCLAMP, input);

    ASSERT_TRUE(node != NULL);
    setBool(node, kDeepClampParamMinimumEnable, false);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return std::min(1., v); }));
}

TEST_F(DeepColorNodesTest, ClampMaximumAlone)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCLAMP, input);

    ASSERT_TRUE(node != NULL);
    setBool(node, kDeepClampParamMinimumEnable, false);
    setColor(node, kDeepClampParamMaximum, 0.4);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return std::min(0.4, v); }));
}

TEST_F(DeepColorNodesTest, ClampMaximumEnableOffLeavesHighValues)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCLAMP, input);

    ASSERT_TRUE(node != NULL);
    setBool(node, kDeepClampParamMaximumEnable, false);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return std::max(0., v); }));
}

TEST_F(DeepColorNodesTest, ClampMinClampToSetsLowValuesToAConstant)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCLAMP, input);

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepClampParamMinClampTo, 0.9);
    setBool(node, kDeepClampParamMinClampToEnable, true);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return (v < 0.) ? 0.9 : std::min(1., v); }));
}

TEST_F(DeepColorNodesTest, ClampMinClampToWithoutEnableIsIgnored)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCLAMP, input);

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepClampParamMinClampTo, 0.9);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return clampedTo01(v); }));
}

TEST_F(DeepColorNodesTest, ClampMaxClampToSetsHighValuesToAConstant)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCLAMP, input);

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepClampParamMaxClampTo, 0.2);
    setBool(node, kDeepClampParamMaxClampToEnable, true);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return (v > 1.) ? 0.2 : std::max(0., v); }));
}

TEST_F(DeepColorNodesTest, ClampMaxClampToWithoutEnableIsIgnored)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCLAMP, input);

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepClampParamMaxClampTo, 0.2);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return clampedTo01(v); }));
}

namespace {
// The grade of v by the controls set in GradeForward, written out by hand.
double
handGrade(double v)
{
    const double a = 1.2 * (0.9 - 0.1) / (0.95 - 0.05);
    const double b = 0.02 + 0.1 - (a * 0.05);

    return std::pow((a * v) + b, 1. / 1.3);
}
} // namespace

class DeepColorNodesGradeTest
    : public DeepColorNodesTest {
protected:
    static void setGrade(const NodePtr& node)
    {
        setColor(node, kDeepGradeParamBlackPoint, 0.05);
        setColor(node, kDeepGradeParamWhitePoint, 0.95);
        setColor(node, kDeepGradeParamLift, 0.1);
        setColor(node, kDeepGradeParamGain, 0.9);
        setColor(node, kDeepGradeParamMultiply, 1.2);
        setColor(node, kDeepGradeParamOffset, 0.02);
        setColor(node, kDeepGradeParamGamma, 1.3);
    }
};

TEST_F(DeepColorNodesGradeTest, GradeForward)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPGRADE, input);

    ASSERT_TRUE(node != NULL);
    setGrade(node);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return handGrade(v); }));
}

TEST_F(DeepColorNodesGradeTest, GradeDefaultsAreIdentity)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPGRADE, input);

    ASSERT_TRUE(node != NULL);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return v; }));
}

TEST_F(DeepColorNodesGradeTest, GradeReverseUndoesForward)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr forward = createNodeOn(PLUGINID_NATRON_DEEPGRADE, input);

    ASSERT_TRUE(forward != NULL);
    setGrade(forward);
    NodePtr reverse = createTrackedNode(PLUGINID_NATRON_DEEPGRADE);
    ASSERT_TRUE(reverse != NULL);
    connectNodes(forward, reverse, 0, true);
    setGrade(reverse);
    setBool(reverse, kDeepGradeParamReverse, true);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(reverse, &output));
    ASSERT_TRUE(output != NULL);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const std::vector<ReadSample> in = samplesAt(*input, x, y);
            const std::vector<ReadSample> out = samplesAt(*output, x, y);
            ASSERT_EQ(in.size(), out.size());
            for (std::size_t s = 0; s < in.size(); ++s) {
                for (int c = 0; c < 3; ++c) {
                    EXPECT_NEAR(in[s].value(kColorNames[c]), out[s].value(kColorNames[c]), 1e-5)
                        << kColorNames[c] << " at " << x << "," << y;
                }
            }
        }
    }
}

TEST_F(DeepColorNodesGradeTest, GradeWhiteClamp)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPGRADE, input);

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepGradeParamGain, 2.);
    setBool(node, kDeepGradeParamWhiteClamp, true);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return std::min(1., 2. * v); }));
}

TEST_F(DeepColorNodesGradeTest, GradeBlackClamp)
{
    const DeepImagePtr input = makeImage(&widePixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPGRADE, input);

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepGradeParamOffset, -0.5);
    setBool(node, kDeepGradeParamBlackClamp, true);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return std::max(0., v - 0.5); }));
}

TEST_F(DeepColorNodesGradeTest, GradeMathMatchesTheHeaderFunction)
{
    DeepGradeMath::Params params;
    params.blackPoint = 0.05;
    params.whitePoint = 0.95;
    params.lift = 0.1;
    params.gain = 0.9;
    params.multiply = 1.2;
    params.offset = 0.02;
    params.gamma = 1.3;

    const DeepGradeMath::Coefficients forward = DeepGradeMath::prepare(params);
    params.reverse = true;
    const DeepGradeMath::Coefficients reverse = DeepGradeMath::prepare(params);
    for (int i = 0; i <= 10; ++i) {
        const double v = 0.1 * i;
        EXPECT_NEAR(handGrade(v), DeepGradeMath::apply(forward, v), 1e-12);
        EXPECT_NEAR(v, DeepGradeMath::apply(reverse, DeepGradeMath::apply(forward, v)), 1e-12);
    }
}

namespace {
// Values on and just below the steps of 4 levels, and a negative one.
Pixel
stepPixel(int x,
          int /*y*/)
{
    static const float values[] = { 0.25f, 0.2499f, 0.5f, 0.7499f, 0.75f, 1.f, -0.1f, 0.f };
    Pixel pixel;
    const float v = values[x % 8];

    pixel.push_back(makeSample(1.f, 1.f, v, v, v, 1.f));

    return pixel;
}
} // namespace

TEST_F(DeepColorNodesTest, PosterizeTruncatesToLevelSteps)
{
    const DeepImagePtr input = makeImage(&stepPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPPOSTERIZE, input);

    ASSERT_TRUE(node != NULL);
    setBool(node, kDeepColorOpParamUnpremult, false);
    setDouble(node, kDeepPosterizeParamLevels, 4.);

    static const double expected[] = { 0.25, 0., 0.5, 0.5, 0.75, 1., 0., 0. };
    expectRender(node, input, [](int x, int, const ReadSample&, int) { return expected[x % 8]; });
}

TEST_F(DeepColorNodesTest, PosterizeDefaultTenLevels)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPPOSTERIZE, input);

    ASSERT_TRUE(node != NULL);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return std::trunc(v * 10.) / 10.; }));
}

TEST_F(DeepColorNodesTest, SaturationPerLuminanceMode)
{
    for (int mode = 0; mode < 4; ++mode) {
        const DeepImagePtr input = makeImage(&mixedPixel);
        NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPSATURATION, input);

        ASSERT_TRUE(node != NULL);
        setDouble(node, kDeepSaturationParamSaturation, 0.25);
        setChoice(node, kDeepSaturationParamLuminanceMath, mode);
        expectRender(node, input, [mode](const ReadSample& in, int c) {
            const double alpha = in.value("A");
            if (alpha == 0.) {
                return (double)in.value(kColorNames[c]);
            }
            const double r = in.value("R") / alpha;
            const double g = in.value("G") / alpha;
            const double b = in.value("B") / alpha;
            double luma = 0.;
            switch (mode) {
            case 0:
                luma = (0.2125 * r) + (0.7154 * g) + (0.0721 * b);
                break;
            case 1:
                luma = (0.299 * r) + (0.587 * g) + (0.114 * b);
                break;
            case 2:
                luma = (r + g + b) / 3.;
                break;
            default:
                luma = std::max(r, std::max(g, b));
                break;
            }
            const double v = in.value(kColorNames[c]) / alpha;

            return ((v * 0.25) + (luma * 0.75)) * alpha;
        });
    }
}

TEST_F(DeepColorNodesTest, SaturationZeroTurnsSamplesGrey)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPSATURATION, input);

    ASSERT_TRUE(node != NULL);
    setDouble(node, kDeepSaturationParamSaturation, 0.);
    setChoice(node, kDeepSaturationParamLuminanceMath, 2);
    setBool(node, kDeepColorOpParamUnpremult, false);
    expectRender(node, input, [](const ReadSample& in, int) {
        return (in.value("R") + in.value("G") + in.value("B")) / 3.;
    });
}
