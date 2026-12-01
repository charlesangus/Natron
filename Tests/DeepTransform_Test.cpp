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
#include <map>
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
#include "Engine/DeepPixelOps.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepTransform.h"
#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kTime = 1.;
const int kWidth = 16;
const int kHeight = 8;

struct Sample {
    float z;
    float zback;
    float r;
    float g;
    float b;
    float a;
};

typedef std::vector<Sample> Pixel;

// An image of kWidth x kHeight with channels R, G, B and A, pixel (x, y) holding the samples
// pixelAt(x, y) returns, front to back.
template <typename F>
DeepImagePtr
makeImage(F pixelAt)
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

// The front-to-back "over" of samples already in depth order, without splitting or merging.
std::map<std::string, double>
flattenInOrder(const std::vector<ReadSample>& samples)
{
    static const char* const names[] = { "R", "G", "B", "A" };
    std::map<std::string, double> out;
    double transmittance = 1.;

    for (int c = 0; c < 4; ++c) {
        out[names[c]] = 0.;
    }
    for (std::size_t s = 0; s < samples.size(); ++s) {
        for (int c = 0; c < 4; ++c) {
            out[names[c]] += transmittance * samples[s].value(names[c]);
        }
        transmittance *= 1. - samples[s].value("A");
    }

    return out;
}

bool
inDepthOrder(const std::vector<ReadSample>& samples)
{
    for (std::size_t s = 1; s < samples.size(); ++s) {
        if (samples[s].z < samples[s - 1].zback) {
            return false;
        }
        if ((samples[s].z == samples[s - 1].z) && (samples[s].zback == samples[s - 1].zback)) {
            return false;
        }
    }

    return true;
}

void
expectSameSamples(const std::vector<ReadSample>& expected,
                  const std::vector<ReadSample>& actual,
                  int x,
                  int y)
{
    static const char* const names[] = { "R", "G", "B", "A" };

    ASSERT_EQ(expected.size(), actual.size()) << "at " << x << "," << y;
    for (std::size_t s = 0; s < expected.size(); ++s) {
        EXPECT_EQ(expected[s].z, actual[s].z) << "at " << x << "," << y;
        EXPECT_EQ(expected[s].zback, actual[s].zback) << "at " << x << "," << y;
        for (int c = 0; c < 4; ++c) {
            EXPECT_EQ(expected[s].value(names[c]), actual[s].value(names[c])) << names[c] << " at " << x << "," << y;
        }
    }
}

// One to three samples per pixel, the count, depths and colours all depending on x and y
// differently, so that a mirrored, swapped or shifted layout shows. The last sample is
// volumetric.
Pixel
asymmetricPixel(int x,
                int y)
{
    Pixel pixel;
    const int count = 1 + ((x + (2 * y)) % 3);

    for (int s = 0; s < count; ++s) {
        const float z = 1.f + (0.5f * x) + (0.125f * y) + (10.f * s);
        const float zback = (s == count - 1) ? (z + 0.25f + (0.0625f * x)) : z;
        pixel.push_back(makeSample(z, zback, 0.0625f * x, 0.125f * y, 0.03125f * s, 0.25f + (0.0625f * ((x + y + s) % 8))));
    }

    return pixel;
}

// Two samples per pixel, a translucent one varying with x in front of one varying with y.
Pixel
layeredPixel(int x,
             int y)
{
    Pixel pixel;

    pixel.push_back(makeSample(1.f + (0.2f * x), 1.f + (0.2f * x), 0.05f * x, 0.1f, 0.2f, 0.1f + (0.05f * x)));
    pixel.push_back(makeSample(5.f + (0.5f * y), 6.f + (0.5f * y), 0.3f, 0.08f * y, 0.1f, 0.3f + (0.08f * y)));

    return pixel;
}

// Two volumetric samples per pixel whose depth ranges overlap those of the neighbouring pixels,
// so that gathering several pixels cuts them against each other.
Pixel
volumetricPixel(int x,
                int y)
{
    Pixel pixel;

    pixel.push_back(makeSample(2.f + (0.3f * x), 2.9f + (0.3f * x) + (0.1f * y), 0.04f * x, 0.2f, 0.1f * y, 0.2f + (0.03f * x)));
    pixel.push_back(makeSample(8.f + (0.2f * y), 9.5f + (0.2f * y), 0.3f, 0.05f * y, 0.02f * x, 0.4f + (0.05f * y)));

    return pixel;
}

std::size_t
totalSamples(const DeepImage& image,
             const RectI& window)
{
    std::size_t total = 0;

    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            total += samplesAt(image, x, y).size();
        }
    }

    return total;
}
} // namespace

class DeepTransformTest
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

    // A DeepTransform reading image with its centre at (centerX, centerY), or null when either
    // node cannot be created.
    NodePtr createTransformOf(const DeepImagePtr& image,
                              double centerX,
                              double centerY)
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

        NodePtr transform = createTrackedNode(PLUGINID_NATRON_DEEPTRANSFORM);
        if (!transform) {
            return NodePtr();
        }
        connectNodes(source, transform, 0, true);

        KnobDouble* center = dynamic_cast<KnobDouble*>(transform->getKnobByName(kDeepTransformParamCenter).get());
        if (!center) {
            return NodePtr();
        }
        center->setValue(centerX, ViewSpec::all(), 0);
        center->setValue(centerY, ViewSpec::all(), 1);

        return transform;
    }

    static void setDouble2(const NodePtr& node,
                           const char* name,
                           double x,
                           double y)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(x, ViewSpec::all(), 0);
        knob->setValue(y, ViewSpec::all(), 1);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(value);
    }

    EffectInstance::RenderRoIRetCode renderDeepFrame(const NodePtr& node,
                                                     const RectI& roi,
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
                                               roi,
                                               RectD(),
                                               0 /*caller*/,
                                               kTime);

        return node->getEffectInstance()->renderDeepRoI(args, outputDeepImage);
    }

    std::vector<NodePtr> _nodes;
    int _nextSlot;
};

TEST_F(DeepTransformTest, IdentityIsBitExact)
{
    const DeepImagePtr input = makeImage(&asymmetricPixel);
    NodePtr transform = createTransformOf(input, 8., 4.);

    ASSERT_TRUE(transform != NULL);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(transform, RectI(0, 0, kWidth, kHeight), &output));
    ASSERT_TRUE(output != NULL);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            expectSameSamples(samplesAt(*input, x, y), samplesAt(*output, x, y), x, y);
        }
    }
}

TEST_F(DeepTransformTest, IntegerTranslateMovesSamplesExactly)
{
    const DeepImagePtr input = makeImage(&asymmetricPixel);
    NodePtr transform = createTransformOf(input, 8., 4.);

    ASSERT_TRUE(transform != NULL);
    setDouble2(transform, kDeepTransformParamTranslate, 3., -2.);

    DeepImagePtr output;
    const RectI window(-4, -4, kWidth + 4, kHeight + 4);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(transform, window, &output));
    ASSERT_TRUE(output != NULL);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            expectSameSamples(samplesAt(*input, x, y), samplesAt(*output, x + 3, y - 2), x + 3, y - 2);
        }
    }
    EXPECT_EQ(totalSamples(*input, RectI(0, 0, kWidth, kHeight)), totalSamples(*output, window));
}

TEST_F(DeepTransformTest, QuarterTurnKeepsLayoutAndEverySample)
{
    const DeepImagePtr input = makeImage(&asymmetricPixel);
    NodePtr transform = createTransformOf(input, 8., 4.);

    ASSERT_TRUE(transform != NULL);
    setDouble(transform, kDeepTransformParamRotate, 90.);

    DeepImagePtr output;
    const RectI window(-8, -8, kWidth + 8, kHeight + 8);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(transform, window, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_TRUE(output->isTidy());

    TransformMath::TransformParams params;
    params.rotate = 90.;
    params.centerX = 8.;
    params.centerY = 4.;
    const TransformMath::Mat3 forward = TransformMath::inverseTransformCanonical(params, 1., true);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const TransformMath::Point3 p = forward * TransformMath::Point3(x + 0.5, y + 0.5, 1.);
            const int ox = (int)std::floor(p.x / p.z);
            const int oy = (int)std::floor(p.y / p.z);
            expectSameSamples(samplesAt(*input, x, y), samplesAt(*output, ox, oy), ox, oy);
        }
    }
    EXPECT_EQ(totalSamples(*input, RectI(0, 0, kWidth, kHeight)), totalSamples(*output, window));
}

TEST_F(DeepTransformTest, FractionalTranslatePreservesFlattenedAlpha)
{
    const DeepImagePtr input = makeImage(&layeredPixel);
    NodePtr transform = createTransformOf(input, 8., 4.);

    ASSERT_TRUE(transform != NULL);
    setDouble2(transform, kDeepTransformParamTranslate, 0.5, 0.25);

    DeepImagePtr output;
    const RectI window(-2, -2, kWidth + 2, kHeight + 2);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(transform, window, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_TRUE(output->isTidy());

    double before = 0.;
    double after = 0.;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            before += flattenInOrder(samplesAt(*input, x, y))["A"];
        }
    }
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const std::vector<ReadSample> samples = samplesAt(*output, x, y);
            EXPECT_TRUE(inDepthOrder(samples)) << "at " << x << "," << y;
            after += flattenInOrder(samples)["A"];
        }
    }
    EXPECT_GT(before, 0.);
    EXPECT_NEAR(before, after, 1e-4);

    // Output pixel (x, y) covers input x - 0.5 to x + 0.5 and y - 0.25 to y + 0.75.
    static const char* const names[] = { "R", "G", "B", "A" };
    for (int y = 1; y < kHeight; ++y) {
        for (int x = 1; x < kWidth; ++x) {
            std::map<std::string, double> in00 = flattenInOrder(samplesAt(*input, x - 1, y - 1));
            std::map<std::string, double> in10 = flattenInOrder(samplesAt(*input, x, y - 1));
            std::map<std::string, double> in01 = flattenInOrder(samplesAt(*input, x - 1, y));
            std::map<std::string, double> in11 = flattenInOrder(samplesAt(*input, x, y));
            std::map<std::string, double> out = flattenInOrder(samplesAt(*output, x, y));
            for (int c = 0; c < 4; ++c) {
                const std::string name = names[c];
                const double expected = (0.5 * 0.25 * in00[name]) + (0.5 * 0.25 * in10[name]) + (0.5 * 0.75 * in01[name]) + (0.5 * 0.75 * in11[name]);
                EXPECT_NEAR(expected, out[name], 1e-5) << name << " at " << x << "," << y;
            }
        }
    }
}

TEST_F(DeepTransformTest, RotatedVolumesFlattenToTheBilinearRotation)
{
    const DeepImagePtr input = makeImage(&volumetricPixel);
    NodePtr transform = createTransformOf(input, 8., 4.);

    ASSERT_TRUE(transform != NULL);
    setDouble(transform, kDeepTransformParamRotate, 45.);
    setChoice(transform, kDeepTransformParamFilter, (int)DeepTransform::eFilterBilinear);

    DeepImagePtr output;
    const RectI window(-8, -8, kWidth + 8, kHeight + 8);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(transform, window, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_TRUE(output->isTidy());

    TransformMath::TransformParams params;
    params.rotate = 45.;
    params.centerX = 8.;
    params.centerY = 4.;
    const TransformMath::Mat3 inverse = TransformMath::inverseTransformCanonical(params, 1., false);
    static const char* const names[] = { "R", "G", "B", "A" };
    int volumetric = 0;
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const std::vector<ReadSample> samples = samplesAt(*output, x, y);
            EXPECT_TRUE(inDepthOrder(samples)) << "at " << x << "," << y;
            for (std::size_t k = 0; k < samples.size(); ++k) {
                if (samples[k].zback > samples[k].z) {
                    ++volumetric;
                }
            }

            const TransformMath::Point3 q = inverse * TransformMath::Point3(x + 0.5, y + 0.5, 1.);
            const double fx = (q.x / q.z) - 0.5;
            const double fy = (q.y / q.z) - 0.5;
            const int x0 = (int)std::floor(fx);
            const int y0 = (int)std::floor(fy);
            const double tx = fx - x0;
            const double ty = fy - y0;
            std::map<std::string, double> in00 = flattenInOrder(samplesAt(*input, x0, y0));
            std::map<std::string, double> in10 = flattenInOrder(samplesAt(*input, x0 + 1, y0));
            std::map<std::string, double> in01 = flattenInOrder(samplesAt(*input, x0, y0 + 1));
            std::map<std::string, double> in11 = flattenInOrder(samplesAt(*input, x0 + 1, y0 + 1));
            std::map<std::string, double> out = flattenInOrder(samples);
            for (int c = 0; c < 4; ++c) {
                const std::string name = names[c];
                const double expected = ((1. - tx) * (1. - ty) * in00[name]) + (tx * (1. - ty) * in10[name]) + ((1. - tx) * ty * in01[name]) + (tx * ty * in11[name]);
                EXPECT_NEAR(expected, out[name], 1e-5) << name << " at " << x << "," << y;
            }
        }
    }
    EXPECT_GT(volumetric, 0);
}
