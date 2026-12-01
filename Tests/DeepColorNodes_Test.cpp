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
#include "DeepColorNodesTestSupport.h"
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
using namespace DeepColorNodesTesting;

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
