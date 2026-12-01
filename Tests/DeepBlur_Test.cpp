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
#include "Engine/Nodes/Deep/DeepBlur.h"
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
pointSample(float z,
            float r,
            float g,
            float b,
            float a)
{
    Sample s;

    s.z = z;
    s.zback = z;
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
} // namespace

class DeepBlurTest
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

    // A DeepBlur reading image, or null when either node cannot be created.
    NodePtr createBlurOf(const DeepImagePtr& image)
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

        NodePtr blur = createTrackedNode(PLUGINID_NATRON_DEEPBLUR);
        if (!blur) {
            return NodePtr();
        }
        connectNodes(source, blur, 0, true);

        return blur;
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(value);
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

    static void setBlur(const NodePtr& node,
                        double width,
                        double height)
    {
        setDouble(node, kDeepBlurParamBlurWidth, width);
        setDouble(node, kDeepBlurParamBlurHeight, height);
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

namespace {
// Two point samples per pixel: a half-transparent one whose depth and colour vary across the
// image, in front of an opaque one at a depth varying the other way.
Pixel
coveredPixel(int x,
             int y)
{
    Pixel pixel;

    pixel.push_back(pointSample(1.f + (0.25f * x), 0.3f * 0.6f, 0.1f * 0.6f, (0.05f * y) * 0.6f, 0.6f));
    pixel.push_back(pointSample(20.f - (0.5f * y), 0.2f, 0.7f, 0.4f, 1.f));

    return pixel;
}

Pixel
centreSpots(int x,
            int y)
{
    Pixel pixel;

    if ((x == 7) && (y == 3)) {
        pixel.push_back(pointSample(2.f, 0.5f, 0.2f, 0.1f, 0.5f));
        pixel.push_back(pointSample(4.f, 0.4f, 0.4f, 0.4f, 1.f));
    } else if ((x == 9) && (y == 4)) {
        Sample volume = pointSample(3.f, 0.25f, 0.f, 0.5f, 0.75f);
        volume.zback = 6.f;
        pixel.push_back(volume);
    }

    return pixel;
}

Pixel
splitColour(int x,
            int /*y*/)
{
    Pixel pixel;

    if (x < (kWidth / 2)) {
        pixel.push_back(pointSample(1.f, 1.f, 0.f, 0.f, 1.f));
    } else {
        pixel.push_back(pointSample(5.f, 0.f, 0.f, 1.f, 1.f));
    }

    return pixel;
}

Pixel
leftColumn(int x,
           int /*y*/)
{
    Pixel pixel;

    if (x == 0) {
        pixel.push_back(pointSample(1.f, 1.f, 1.f, 1.f, 1.f));
    }

    return pixel;
}

Pixel
manyDepths(int x,
           int y)
{
    Pixel pixel;

    for (int s = 0; s < 4; ++s) {
        pixel.push_back(pointSample(1.f + s + (0.1f * x) + (0.01f * y), 0.1f * (s + 1) * 0.3f, 0.05f, 0.02f * x * 0.3f, 0.3f));
    }

    return pixel;
}
} // namespace

TEST_F(DeepBlurTest, ZeroRadiusIsIdentity)
{
    const DeepImagePtr input = makeImage(&coveredPixel);
    NodePtr blur = createBlurOf(input);

    ASSERT_TRUE(blur != NULL);
    setBlur(blur, 0., 0.);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(blur, RectI(0, 0, kWidth, kHeight), &output));
    ASSERT_TRUE(output != NULL);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const std::vector<ReadSample> in = samplesAt(*input, x, y);
            const std::vector<ReadSample> out = samplesAt(*output, x, y);
            ASSERT_EQ(in.size(), out.size());
            for (std::size_t s = 0; s < in.size(); ++s) {
                EXPECT_EQ(in[s].z, out[s].z);
                EXPECT_EQ(in[s].zback, out[s].zback);
                EXPECT_EQ(in[s].value("R"), out[s].value("R"));
                EXPECT_EQ(in[s].value("A"), out[s].value("A"));
            }
        }
    }
}

TEST_F(DeepBlurTest, FullyCoveredRegionStaysOpaque)
{
    const int filters[] = { (int)DeepBlur::eFilterBox, (int)DeepBlur::eFilterGaussian };

    for (int f = 0; f < 2; ++f) {
        NodePtr blur = createBlurOf(makeImage(&coveredPixel));
        ASSERT_TRUE(blur != NULL);
        setChoice(blur, kDeepBlurParamFilter, filters[f]);
        setChoice(blur, kDeepBlurParamEdgeHandling, (int)DeepBlur::eEdgeHandlingClamp);
        setBlur(blur, 2.5, 1.5);

        DeepImagePtr output;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(blur, RectI(0, 0, kWidth, kHeight), &output));
        ASSERT_TRUE(output != NULL);
        EXPECT_TRUE(output->isTidy());
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const std::vector<ReadSample> samples = samplesAt(*output, x, y);
                EXPECT_TRUE(inDepthOrder(samples));
                EXPECT_NEAR(1., flattenInOrder(samples)["A"], 1e-5) << "filter " << f << " at " << x << "," << y;
            }
        }
    }
}

TEST_F(DeepBlurTest, BoxPreservesFlattenedEnergy)
{
    const DeepImagePtr input = makeImage(&centreSpots);
    NodePtr blur = createBlurOf(input);

    ASSERT_TRUE(blur != NULL);
    setChoice(blur, kDeepBlurParamFilter, (int)DeepBlur::eFilterBox);
    setBlur(blur, 2.5, 2.);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(blur, RectI(0, 0, kWidth, kHeight), &output));
    ASSERT_TRUE(output != NULL);

    static const char* const names[] = { "R", "G", "B", "A" };
    for (int c = 0; c < 4; ++c) {
        double before = 0.;
        double after = 0.;
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                before += flattenInOrder(samplesAt(*input, x, y))[names[c]];
                after += flattenInOrder(samplesAt(*output, x, y))[names[c]];
            }
        }
        EXPECT_GT(before, 0.);
        EXPECT_NEAR(before, after, 1e-5) << names[c];
    }
}

TEST_F(DeepBlurTest, BlursSmoothlyAcrossDepthsAndKeepsThem)
{
    NodePtr blur = createBlurOf(makeImage(&splitColour));

    ASSERT_TRUE(blur != NULL);
    setChoice(blur, kDeepBlurParamEdgeHandling, (int)DeepBlur::eEdgeHandlingClamp);
    setBlur(blur, 4., 0.);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(blur, RectI(0, 0, kWidth, kHeight), &output));
    ASSERT_TRUE(output != NULL);

    const int y = kHeight / 2;
    double previousRed = 2.;
    for (int x = 0; x < kWidth; ++x) {
        const std::vector<ReadSample> samples = samplesAt(*output, x, y);
        for (std::size_t s = 0; s < samples.size(); ++s) {
            EXPECT_TRUE((samples[s].z == 1.f) || (samples[s].z == 5.f)) << samples[s].z;
        }
        std::map<std::string, double> flat = flattenInOrder(samples);
        EXPECT_NEAR(1., flat["A"], 1e-5);
        EXPECT_NEAR(1., flat["R"] + flat["B"], 1e-5);
        EXPECT_LE(flat["R"], previousRed + 1e-6);
        previousRed = flat["R"];
    }

    const std::map<std::string, double> left = flattenInOrder(samplesAt(*output, (kWidth / 2) - 1, y));
    const std::map<std::string, double> right = flattenInOrder(samplesAt(*output, kWidth / 2, y));
    EXPECT_GT(left.at("R"), 0.5);
    EXPECT_LT(left.at("R"), 1.);
    EXPECT_LT(right.at("R"), 0.5);
    EXPECT_GT(right.at("R"), 0.);
    EXPECT_EQ(2u, samplesAt(*output, kWidth / 2, y).size());
}

TEST_F(DeepBlurTest, EdgeHandlingDecidesWhatLiesPastTheEdge)
{
    const int modes[] = {
        (int)DeepBlur::eEdgeHandlingPad, (int)DeepBlur::eEdgeHandlingClamp, (int)DeepBlur::eEdgeHandlingWrap
    };
    double rightEdgeAlpha[3];
    double leftEdgeAlpha[3];

    for (int m = 0; m < 3; ++m) {
        NodePtr blur = createBlurOf(makeImage(&leftColumn));
        ASSERT_TRUE(blur != NULL);
        setChoice(blur, kDeepBlurParamFilter, (int)DeepBlur::eFilterBox);
        setChoice(blur, kDeepBlurParamEdgeHandling, modes[m]);
        setBlur(blur, 1., 0.);

        DeepImagePtr output;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(blur, RectI(0, 0, kWidth, kHeight), &output));
        ASSERT_TRUE(output != NULL);
        rightEdgeAlpha[m] = flattenInOrder(samplesAt(*output, kWidth - 1, 2))["A"];
        leftEdgeAlpha[m] = flattenInOrder(samplesAt(*output, 0, 2))["A"];
    }

    // A box of radius 1 averages three pixels.
    EXPECT_NEAR(1. / 3., leftEdgeAlpha[0], 1e-5);
    EXPECT_NEAR(0., rightEdgeAlpha[0], 1e-6);
    EXPECT_NEAR(2. / 3., leftEdgeAlpha[1], 1e-5);
    EXPECT_NEAR(0., rightEdgeAlpha[1], 1e-6);
    EXPECT_NEAR(1. / 3., leftEdgeAlpha[2], 1e-5);
    EXPECT_NEAR(1. / 3., rightEdgeAlpha[2], 1e-5);
}

TEST_F(DeepBlurTest, PadGrowsTheRegionOfDefinition)
{
    NodePtr blur = createBlurOf(makeImage(&leftColumn));

    ASSERT_TRUE(blur != NULL);
    setChoice(blur, kDeepBlurParamFilter, (int)DeepBlur::eFilterBox);
    setBlur(blur, 2., 0.);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(blur, RectI(-4, 0, kWidth, kHeight), &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_LE(output->getBounds().x1, -2);
    EXPECT_NEAR(0.2, flattenInOrder(samplesAt(*output, -2, 1))["A"], 1e-5);
    EXPECT_NEAR(0., flattenInOrder(samplesAt(*output, -3, 1))["A"], 1e-6);
}

TEST_F(DeepBlurTest, MaxSamplesKeepsTheFlattenedResult)
{
    NodePtr unlimited = createBlurOf(makeImage(&manyDepths));
    NodePtr capped = createBlurOf(makeImage(&manyDepths));

    ASSERT_TRUE(unlimited != NULL);
    ASSERT_TRUE(capped != NULL);
    setBlur(unlimited, 2., 2.);
    setBlur(capped, 2., 2.);
    setInt(unlimited, kDeepBlurParamMaxSamples, 0);
    setDouble(unlimited, kDeepBlurParamMergeTolerance, 0.);
    setInt(capped, kDeepBlurParamMaxSamples, 3);

    DeepImagePtr full;
    DeepImagePtr reduced;
    const RectI window(0, 0, kWidth, kHeight);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(unlimited, window, &full));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(capped, window, &reduced));
    ASSERT_TRUE(full != NULL);
    ASSERT_TRUE(reduced != NULL);

    bool sawMoreThanCap = false;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const std::vector<ReadSample> a = samplesAt(*full, x, y);
            const std::vector<ReadSample> b = samplesAt(*reduced, x, y);
            sawMoreThanCap = sawMoreThanCap || (a.size() > 3);
            EXPECT_LE(b.size(), 3u);
            EXPECT_TRUE(inDepthOrder(b));
            std::map<std::string, double> fa = flattenInOrder(a);
            std::map<std::string, double> fb = flattenInOrder(b);
            EXPECT_NEAR(fa["R"], fb["R"], 1e-5);
            EXPECT_NEAR(fa["B"], fb["B"], 1e-5);
            EXPECT_NEAR(fa["A"], fb["A"], 1e-5);
        }
    }
    EXPECT_TRUE(sawMoreThanCap);
}

TEST(DeepBlurKernel, WeightsSumToOneAndSpanTheRadius)
{
    const DeepBlur::KernelQualityEnum qualities[] = { DeepBlur::eKernelQualityMedium, DeepBlur::eKernelQualityHigh };

    EXPECT_EQ(1u, DeepBlur::kernelWeights(DeepBlur::eFilterGaussian, DeepBlur::eKernelQualityMedium, 0.).size());
    EXPECT_EQ(7u, DeepBlur::kernelWeights(DeepBlur::eFilterBox, DeepBlur::eKernelQualityMedium, 2.5).size());
    for (int q = 0; q < 2; ++q) {
        for (double radius = 0.5; radius < 12.; radius += 1.25) {
            const std::vector<float> gaussian = DeepBlur::kernelWeights(DeepBlur::eFilterGaussian, qualities[q], radius);
            const std::vector<float> box = DeepBlur::kernelWeights(DeepBlur::eFilterBox, qualities[q], radius);
            ASSERT_EQ((std::size_t)((2 * DeepBlur::kernelRadius(radius)) + 1), gaussian.size());
            ASSERT_EQ(gaussian.size(), box.size());
            double gaussianSum = 0.;
            double boxSum = 0.;
            for (std::size_t i = 0; i < gaussian.size(); ++i) {
                EXPECT_FLOAT_EQ(gaussian[i], gaussian[gaussian.size() - 1 - i]);
                gaussianSum += gaussian[i];
                boxSum += box[i];
            }
            EXPECT_NEAR(1., gaussianSum, 1e-5);
            EXPECT_NEAR(1., boxSum, 1e-5);
        }
    }
}
