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

#ifndef Tests_DeepColorNodesTestSupport_h
#define Tests_DeepColorNodesTestSupport_h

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

/**
 * The synthetic deep images, sample readers and node fixture the deep colour node tests share.
 **/
namespace DeepColorNodesTesting {

NATRON_NAMESPACE_USING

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

inline Sample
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
inline DeepImagePtr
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
inline Pixel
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
inline std::vector<ReadSample>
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
inline void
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
inline double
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

inline ExpectedChannel
perChannelOp(bool unpremult,
             const std::function<double(double, int)>& op)
{
    return [unpremult, op](const ReadSample& in, int c) {
        return throughBase(in.value(kColorNames[c]), in.value("A"), unpremult, 1., [op, c](double v) { return op(v, c); });
    };
}

// The R channel of ImageRenderTestSource at (x, y), as the side mask reads it.
inline double
sideMaskAt(int x,
           int y)
{
    return imageRenderTestValue(0, x, y, 0);
}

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

} // namespace DeepColorNodesTesting

#endif // Tests_DeepColorNodesTestSupport_h
