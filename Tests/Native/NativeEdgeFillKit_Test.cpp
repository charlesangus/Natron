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

#include <bitset>
#include <cmath>
#include <cstddef>
#include <list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/EdgeClamp.h"
#include "Engine/Nodes/Filter/EdgeDistort.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Filter/EdgePushVector.h"
#include "Engine/Nodes/Filter/EdgeSmear.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_USING

namespace {

const double kLuma[3] = { 0.25, 0.5, 0.25 };

// A 4 x 1 window of source alpha values.
const RectI kWindow(0, 0, 4, 1);
const float kAlpha[4] = { 0.f, 0.25f, 0.75f, 1.f };

EdgeFillParams
paramsFor(EdgeFillMatteEnum matte,
          double threshold,
          double softness)
{
    EdgeFillParams params;

    params.matte = matte;
    params.threshold = threshold;
    params.softness = softness;

    return params;
}

// A 4 x 1 RGBA matte whose alpha is 0, 0.5, 1, 1 and whose colour is (0.2, 0.4, 0.8) throughout.
std::shared_ptr<EdgeFillMatte>
makeMatte()
{
    std::shared_ptr<EdgeFillMatte> matte = std::make_shared<EdgeFillMatte>();
    const float alpha[4] = { 0.f, 0.5f, 1.f, 1.f };

    matte->bounds = kWindow;
    matte->nComps = 4;
    for (int i = 0; i < 4; ++i) {
        matte->pixels.push_back(0.2f);
        matte->pixels.push_back(0.4f);
        matte->pixels.push_back(0.8f);
        matte->pixels.push_back(alpha[i]);
    }

    return matte;
}

std::vector<float>
weights(const EdgeFillParams& params,
        const EdgeFillMatte* matte)
{
    std::vector<float> w;

    EdgeFillKit::computeWeights(params, kLuma, kWindow, kAlpha, matte, &w);

    return w;
}

void
expectWeights(const std::vector<float>& actual,
              const std::vector<float>& expected)
{
    ASSERT_EQ(expected.size(), actual.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_NEAR(expected[i], actual[i], 1e-6) << "pixel " << i;
    }
}
} // namespace

TEST(NativeEdgeFillKitMath, SolidWeightStepAtTheThreshold)
{
    EXPECT_EQ(0.f, EdgeFillKit::solidWeight(0.49f, 0.5, 0.));
    EXPECT_EQ(1.f, EdgeFillKit::solidWeight(0.5f, 0.5, 0.));
    EXPECT_EQ(1.f, EdgeFillKit::solidWeight(1.f, 1., 0.));
    EXPECT_EQ(1.f, EdgeFillKit::solidWeight(3.f, 1., 0.));
}

TEST(NativeEdgeFillKitMath, SolidWeightRampsAcrossTheSoftness)
{
    // [0.3, 0.7] around 0.5. 0.3f is a little above 0.3, so its weight is a little above 0.
    EXPECT_NEAR(0., EdgeFillKit::solidWeight(0.3f, 0.5, 0.4), 1e-6);
    EXPECT_EQ(0.f, EdgeFillKit::solidWeight(0.25f, 0.5, 0.4));
    EXPECT_NEAR(0.25, EdgeFillKit::solidWeight(0.4f, 0.5, 0.4), 1e-6);
    EXPECT_NEAR(0.5, EdgeFillKit::solidWeight(0.5f, 0.5, 0.4), 1e-6);
    EXPECT_NEAR(0.75, EdgeFillKit::solidWeight(0.6f, 0.5, 0.4), 1e-6);
    EXPECT_EQ(1.f, EdgeFillKit::solidWeight(0.7f, 0.5, 0.4));
    EXPECT_EQ(1.f, EdgeFillKit::solidWeight(2.f, 0.5, 0.4));
    EXPECT_EQ(0.f, EdgeFillKit::solidWeight(-1.f, 0.5, 0.4));
}

TEST(NativeEdgeFillKitMath, SolidWeightIsBelowOneJustUnderTheUpperEnd)
{
    const float hi = (float)(0.5 + 0.4 * 0.5);
    const float below = std::nextafter(hi, 0.f);
    const float w = EdgeFillKit::solidWeight(below, 0.5, 0.4);
    EXPECT_LT(w, 1.f);
    EXPECT_GT(w, 0.99f);
    EXPECT_EQ(1.f, EdgeFillKit::solidWeight(hi, 0.5, 0.4));
}

TEST(NativeEdgeFillKitMath, SoftnessZeroAndRampDiffer)
{
    const std::vector<float> step = weights(paramsFor(eEdgeFillMatteSourceAlpha, 0.5, 0.), nullptr);
    const std::vector<float> ramp = weights(paramsFor(eEdgeFillMatteSourceAlpha, 0.4, 0.4), nullptr);

    expectWeights(weights(paramsFor(eEdgeFillMatteSourceAlpha, 0.4, 0.), nullptr), { 0.f, 0.f, 1.f, 1.f });
    expectWeights(step, { 0.f, 0.f, 1.f, 1.f });
    // [0.2, 0.6]: 0.25 is an eighth of the way up and 0.75 is past the end.
    expectWeights(ramp, { 0.f, 0.125f, 1.f, 1.f });
    const std::vector<float> wide = weights(paramsFor(eEdgeFillMatteSourceAlpha, 0.5, 1.), nullptr);
    // [0, 1]: the weight is the value.
    expectWeights(wide, { 0.f, 0.25f, 0.75f, 1.f });
}

TEST(NativeEdgeFillKitMath, NoneIsEverySolid)
{
    EdgeFillParams params = paramsFor(eEdgeFillMatteNone, 1., 0.);
    expectWeights(weights(params, nullptr), { 1.f, 1.f, 1.f, 1.f });
    params.softness = 0.5;
    expectWeights(weights(params, nullptr), { 1.f, 1.f, 1.f, 1.f });
}

TEST(NativeEdgeFillKitMath, SourceAlphaOptions)
{
    expectWeights(weights(paramsFor(eEdgeFillMatteSourceAlpha, 0.5, 0.), nullptr), { 0.f, 0.f, 1.f, 1.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteSourceInvertedAlpha, 0.5, 0.), nullptr), { 1.f, 1.f, 0.f, 0.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteSourceAlpha, 1., 0.), nullptr), { 0.f, 0.f, 0.f, 1.f });
}

TEST(NativeEdgeFillKitMath, MatteAlphaOptions)
{
    const std::shared_ptr<EdgeFillMatte> matte = makeMatte();

    expectWeights(weights(paramsFor(eEdgeFillMatteAlpha, 0.5, 0.), matte.get()), { 0.f, 1.f, 1.f, 1.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteAlpha, 1., 0.), matte.get()), { 0.f, 0.f, 1.f, 1.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteInvertedAlpha, 0.5, 0.), matte.get()), { 1.f, 1.f, 0.f, 0.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteAlpha, 0.5, 1.), matte.get()), { 0.f, 0.5f, 1.f, 1.f });
}

TEST(NativeEdgeFillKitMath, MatteLuminanceOptions)
{
    // Luminance 0.25 * 0.2 + 0.5 * 0.4 + 0.25 * 0.8 = 0.45 at every pixel, whatever its alpha.
    const std::shared_ptr<EdgeFillMatte> matte = makeMatte();

    expectWeights(weights(paramsFor(eEdgeFillMatteLuminance, 0.4, 0.), matte.get()), { 1.f, 1.f, 1.f, 1.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteLuminance, 0.5, 0.), matte.get()), { 0.f, 0.f, 0.f, 0.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteInvertedLuminance, 0.5, 0.), matte.get()), { 1.f, 1.f, 1.f, 1.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteInvertedLuminance, 0.6, 0.), matte.get()), { 0.f, 0.f, 0.f, 0.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteLuminance, 0.45, 0.2), matte.get()), { 0.5f, 0.5f, 0.5f, 0.5f });
}

TEST(NativeEdgeFillKitMath, MatteOutsideItsBoundsIsClear)
{
    std::shared_ptr<EdgeFillMatte> matte = makeMatte();

    matte->bounds = RectI(1, 0, 3, 1);
    matte->pixels.assign(matte->pixels.begin() + 4, matte->pixels.begin() + 12);
    expectWeights(weights(paramsFor(eEdgeFillMatteAlpha, 0.5, 0.), matte.get()), { 0.f, 1.f, 1.f, 0.f });
    expectWeights(weights(paramsFor(eEdgeFillMatteInvertedAlpha, 0.5, 0.), matte.get()), { 1.f, 1.f, 0.f, 1.f });
}

// A connected Matte whose pixels miss the window reads 0 everywhere, so an inverted option reads 1.
TEST(NativeEdgeFillKitMath, ConnectedMatteWithNoPixelsReadsZero)
{
    EdgeFillMatte disjoint;
    disjoint.connected = true;

    for (EdgeFillMatteEnum option : { eEdgeFillMatteLuminance, eEdgeFillMatteAlpha }) {
        expectWeights(weights(paramsFor(option, 0.5, 0.), &disjoint), { 0.f, 0.f, 0.f, 0.f });
    }
    for (EdgeFillMatteEnum option : { eEdgeFillMatteInvertedLuminance, eEdgeFillMatteInvertedAlpha }) {
        expectWeights(weights(paramsFor(option, 0.5, 0.), &disjoint), { 1.f, 1.f, 1.f, 1.f });
    }

    const std::shared_ptr<EdgeFillMatte> none = EdgeFillMatte::fromImage(ImagePtr(), kWindow);
    ASSERT_TRUE(none != nullptr);
    EXPECT_TRUE(none->connected);
    EXPECT_TRUE(none->empty());
    expectWeights(weights(paramsFor(eEdgeFillMatteInvertedAlpha, 0.5, 0.), none.get()), { 1.f, 1.f, 1.f, 1.f });
}

// The luminance is summed in float, left to right, with float coefficients: a Matte pixel whose
// luminance is exactly the threshold is solid, wherever a double sum would round to the other side.
TEST(NativeEdgeFillKitMath, LuminanceThresholdIsExactInFloat)
{
    const double luma[3] = { 0.2126, 0.7152, 0.0722 };
    int differing = 0;

    for (int i = 0; i < 4000; ++i) {
        const float px[3] = { (float)(i % 61) / 61.f, (float)((i * 7) % 67) / 67.f, (float)((i * 13) % 71) / 71.f };
        const float r = (float)luma[0] * px[0];
        const float g = (float)luma[1] * px[1];
        const float b = (float)luma[2] * px[2];
        const float expected = (r + g) + b;
        if (expected != (float)(luma[0] * px[0] + luma[1] * px[1] + luma[2] * px[2])) {
            ++differing;
        }
        EdgeFillMatte matte;
        matte.bounds = RectI(0, 0, 1, 1);
        matte.nComps = 3;
        matte.pixels = { px[0], px[1], px[2] };
        std::vector<float> w;
        EdgeFillKit::computeWeights(paramsFor(eEdgeFillMatteLuminance, expected, 0.), luma, RectI(0, 0, 1, 1), kAlpha, &matte, &w);
        ASSERT_EQ((std::size_t)1, w.size());
        EXPECT_EQ(1.f, w[0]) << "pixel " << i;
        if (expected > 0.f) {
            EdgeFillKit::computeWeights(paramsFor(eEdgeFillMatteLuminance, std::nextafter(expected, 2.f), 0.), luma, RectI(0, 0, 1, 1), kAlpha, &matte, &w);
            EXPECT_EQ(0.f, w[0]) << "pixel " << i;
        }
    }
    EXPECT_GT(differing, 0) << "no pixel where the double sum rounds differently";
}

TEST(NativeEdgeFillKitMath, DisconnectedMatteIsEmpty)
{
    const EdgeFillMatte empty;

    for (EdgeFillMatteEnum option : { eEdgeFillMatteLuminance, eEdgeFillMatteInvertedLuminance, eEdgeFillMatteAlpha, eEdgeFillMatteInvertedAlpha }) {
        EXPECT_TRUE(edgeFillMatteReadsInput(option));
        expectWeights(weights(paramsFor(option, 0., 0.), nullptr), { 0.f, 0.f, 0.f, 0.f });
        expectWeights(weights(paramsFor(option, 0., 0.), &empty), { 0.f, 0.f, 0.f, 0.f });
    }
    EXPECT_FALSE(edgeFillMatteReadsInput(eEdgeFillMatteNone));
    EXPECT_FALSE(edgeFillMatteReadsInput(eEdgeFillMatteSourceAlpha));
    EXPECT_FALSE(edgeFillMatteReadsInput(eEdgeFillMatteSourceInvertedAlpha));
}

TEST(NativeEdgeFillKitMath, ParamDefaults)
{
    const EdgeFillParams params;

    EXPECT_EQ(eEdgeFillMatteSourceAlpha, params.matte);
    EXPECT_FALSE(params.sourcePremultiplied);
    EXPECT_FALSE(params.premultiplyOutput);
    EXPECT_EQ(1., params.threshold);
    EXPECT_EQ(0., params.softness);
    EXPECT_EQ(0., params.erode);
    EXPECT_EQ(eEdgeFillExtentSourceRoD, params.fillExtent);
}

namespace {
// A 11 x 11 window of source alpha: a solid 5 x 5 block at 3..7 in x and y, 0 elsewhere.
const RectI kErodeWindow(0, 0, 11, 11);

std::vector<float>
blockAlpha()
{
    std::vector<float> alpha(121, 0.f);

    for (int y = 3; y < 8; ++y) {
        for (int x = 3; x < 8; ++x) {
            alpha[y * 11 + x] = 1.f;
        }
    }

    return alpha;
}

std::vector<float>
erodedWeights(double erode)
{
    const std::vector<float> alpha = blockAlpha();
    std::vector<float> w;

    EdgeFillKit::computeWeights(paramsFor(eEdgeFillMatteSourceAlpha, 1., 0.), kLuma, kErodeWindow, alpha.data(), nullptr, &w, erode, erode);

    return w;
}

int
solidCount(const std::vector<float>& w)
{
    int n = 0;

    for (float v : w) {
        n += (v > 0.f) ? 1 : 0;
    }

    return n;
}
} // namespace

TEST(NativeEdgeFillKitMath, ErodeZeroIsIdentity)
{
    const std::vector<float> w = erodedWeights(0.);
    const std::vector<float> alpha = blockAlpha();

    ASSERT_EQ(alpha.size(), w.size());
    for (std::size_t i = 0; i < w.size(); ++i) {
        EXPECT_EQ(alpha[i], w[i]) << "pixel " << i;
    }
}

TEST(NativeEdgeFillKitMath, ErodeShrinksTheSolidRegion)
{
    const std::vector<float> w = erodedWeights(1.);

    EXPECT_LT(solidCount(w), 25);
    EXPECT_GT(solidCount(w), 0);
    EXPECT_EQ(1.f, w[5 * 11 + 5]);
    EXPECT_EQ(0.f, w[3 * 11 + 3]);
    EXPECT_EQ(0.f, w[5 * 11 + 3]);
    EXPECT_EQ(1.f, w[5 * 11 + 4]);
}

TEST(NativeEdgeFillKitMath, NegativeErodeGrowsTheSolidRegion)
{
    const std::vector<float> w = erodedWeights(-1.);

    EXPECT_GT(solidCount(w), 25);
    EXPECT_EQ(1.f, w[5 * 11 + 2]);
    EXPECT_EQ(1.f, w[5 * 11 + 5]);
    EXPECT_EQ(0.f, w[5 * 11 + 1]);
}

TEST(NativeEdgeFillKitMath, ErodingPastTheMatteLeavesNothing)
{
    const std::vector<float> w = erodedWeights(6.);

    EXPECT_EQ(0, solidCount(w));
    for (float v : w) {
        EXPECT_EQ(0.f, v);
        EXPECT_FALSE(std::isnan(v));
    }
}

TEST(NativeEdgeFillKitMath, FractionalErodeIsBetweenItsWholeNeighbours)
{
    const int lo = solidCount(erodedWeights(2.));
    const int mid = solidCount(erodedWeights(1.5));
    const int hi = solidCount(erodedWeights(1.));

    EXPECT_LE(lo, mid);
    EXPECT_LE(mid, hi);
}

TEST(NativeEdgeFillKitMath, ErodeLeavesNoneAndEmptyMatteAlone)
{
    const std::vector<float> alpha = blockAlpha();
    std::vector<float> w;

    EdgeFillKit::computeWeights(paramsFor(eEdgeFillMatteNone, 1., 0.), kLuma, kErodeWindow, alpha.data(), nullptr, &w, 3., 3.);
    EXPECT_EQ(121, solidCount(w));
    EdgeFillKit::computeWeights(paramsFor(eEdgeFillMatteAlpha, 0., 0.), kLuma, kErodeWindow, alpha.data(), nullptr, &w, -3., -3.);
    EXPECT_EQ(0, solidCount(w));
}

TEST(NativeEdgeFillKitMath, ErodeFollowsTheRenderScale)
{
    const auto radii = [](double erode, unsigned int mipmapLevel, double par) {
        EdgeFillParams params;
        params.erode = erode;
        double x = 0.;
        double y = 0.;
        EdgeFillKit::erodeRadii(params, RenderScale::fromMipmapLevel(mipmapLevel), par, &x, &y);

        return std::make_pair(x, y);
    };

    EXPECT_EQ(std::make_pair(4., 4.), radii(4., 0, 1.));
    EXPECT_EQ(radii(2., 0, 1.), radii(4., 1, 1.));
    EXPECT_EQ(std::make_pair(4.5, 4.5), radii(4.5, 0, 1.));
    EXPECT_EQ(std::make_pair(-1., -2.), radii(-2., 0, 2.));
}

namespace {
const int kWidth = 64;
const int kHeight = 48;
const RectI kBox(20, 14, 44, 34);
const double kColour = 0.5;
} // namespace

class NativeEdgeFillKitTest
    : public BaseTest {
protected:
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "nativeEdgeFillKit64x48", 1.));
    }

    NodePtr makeConstant(const std::vector<double>& rgba,
                         const RectI* box)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        if (box) {
            EXPECT_TRUE(setKnobValue(node, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
            EXPECT_TRUE(setKnobValues(node, kNativeGeneratorParamBottomLeft, { (double)box->x1, (double)box->y1 }));
            EXPECT_TRUE(setKnobValues(node, kNativeGeneratorParamSize, { (double)box->width(), (double)box->height() }));
            setBlackOutside(node, true);
        } else {
            EXPECT_TRUE(setKnobValue(node, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentProject)));
        }
        EXPECT_TRUE(setKnobValues(node, kConstantParamColor, rgba));

        return node;
    }

    // An opaque box over transparent black covering the format.
    NodePtr makeBoxMatte()
    {
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
        EXPECT_TRUE(bool(merge));
        if (!merge) {
            return merge;
        }
        EXPECT_TRUE(setKnobValue(merge, kNativeMergeParamOperation, std::string("over")));
        connectNodes(makeConstant({ 0., 0., 0., 0. }, NULL), merge, 0, true);
        connectNodes(makeConstant({ 1., 1., 1., 1. }, &kBox), merge, 1, true);

        return merge;
    }

    // A node over an opaque constant grey that is solid under the default knobs.
    NodePtr makeEdgePush()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEPUSH), PLUGIN_MAJOR_NATRON_EDGEPUSH);
        EXPECT_TRUE(bool(node));
        if (node) {
            connectNodes(makeConstant({ kColour, kColour, kColour, 1. }, NULL), node, 0, true);
        }

        return node;
    }

    bool render(const NodePtr& node,
                RenderedPlane* plane)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        const RectI window(0, 0, kWidth, kHeight);
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error);
        EXPECT_TRUE(ok) << error;
        if (!ok || (planes.size() != 1) || (planes[0].channels.size() != 4)) {
            return false;
        }
        *plane = planes[0];

        return true;
    }

    static float at(const RenderedPlane& plane,
                    int x,
                    int y,
                    int c)
    {
        return plane.pixels[((std::size_t)y * kWidth + (std::size_t)x) * 4 + c];
    }
};

TEST_F(NativeEdgeFillKitTest, KnobDefaultsAndOrder)
{
    resetProject();
    NodePtr node = makeEdgePush();
    ASSERT_TRUE(bool(node));

    KnobChoicePtr matte = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kEdgeFillParamMatte));
    ASSERT_TRUE(bool(matte));
    EXPECT_EQ((int)eEdgeFillMatteSourceAlpha, matte->getValue());
    const std::vector<std::string> ids = { kEdgeFillMatteNone, kEdgeFillMatteSourceAlpha, kEdgeFillMatteSourceInvertedAlpha, kEdgeFillMatteLuminance, kEdgeFillMatteInvertedLuminance, kEdgeFillMatteAlpha, kEdgeFillMatteInvertedAlpha };
    ASSERT_EQ(ids.size(), matte->getNumEntries());
    for (std::size_t i = 0; i < ids.size(); ++i) {
        EXPECT_EQ(ids[i], matte->getEntry((int)i).id) << "option " << i;
    }
    KnobBoolPtr sourcePremultiplied = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kEdgeFillParamSourcePremultiplied));
    ASSERT_TRUE(bool(sourcePremultiplied));
    EXPECT_FALSE(sourcePremultiplied->getValue());
    KnobBoolPtr premultiplyOutput = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kEdgeFillParamPremultiplyOutput));
    ASSERT_TRUE(bool(premultiplyOutput));
    EXPECT_FALSE(premultiplyOutput->getValue());
    KnobDoublePtr threshold = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeFillParamThreshold));
    ASSERT_TRUE(bool(threshold));
    EXPECT_EQ(1., threshold->getValue());
    KnobDoublePtr softness = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeFillParamSoftness));
    ASSERT_TRUE(bool(softness));
    EXPECT_EQ(0., softness->getValue());
    KnobDoublePtr erode = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeFillParamErode));
    ASSERT_TRUE(bool(erode));
    EXPECT_EQ(0., erode->getValue());
    KnobChoicePtr fillExtent = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kEdgeFillParamFillExtent));
    ASSERT_TRUE(bool(fillExtent));
    EXPECT_EQ((int)eEdgeFillExtentSourceRoD, fillExtent->getValue());
    const std::vector<std::string> extents = { kEdgeFillExtentSourceRoD, kEdgeFillExtentSourceRoDAndFormat };
    ASSERT_EQ(extents.size(), fillExtent->getNumEntries());
    for (std::size_t i = 0; i < extents.size(); ++i) {
        EXPECT_EQ(extents[i], fillExtent->getEntry((int)i).id) << "extent option " << i;
    }
}

// Every fill node, created in a fresh project, writes its edge mask to edge.mask: the project
// gains the layer, so the node produces the plane EdgeDetail reads by default with no setup.
TEST_F(NativeEdgeFillKitTest, FreshNodesWriteTheEdgeMaskByDefault)
{
    const std::vector<std::pair<std::string, int>> plugins = {
        { PLUGINID_NATRON_EDGEPUSH, PLUGIN_MAJOR_NATRON_EDGEPUSH },
        { PLUGINID_NATRON_EDGECLAMP, PLUGIN_MAJOR_NATRON_EDGECLAMP },
        { PLUGINID_NATRON_EDGESMEAR, PLUGIN_MAJOR_NATRON_EDGESMEAR },
        { PLUGINID_NATRON_EDGEPUSHVECTOR, PLUGIN_MAJOR_NATRON_EDGEPUSHVECTOR },
        { PLUGINID_NATRON_EDGEDISTORT, PLUGIN_MAJOR_NATRON_EDGEDISTORT },
    };

    for (const std::pair<std::string, int>& plugin : plugins) {
        resetProject();
        ProjectPtr project = getApp()->getProject();
        ImageLayerDesc found;
        ASSERT_FALSE(project->findLayer(kEdgeFillDefaultEdgeMaskLayer, &found)) << "a reset project has no edge layer";
        NodePtr source = makeConstant({ kColour, kColour, kColour, 1. }, &kBox);
        NodePtr node = createNode(QString::fromUtf8(plugin.first.c_str()), plugin.second);
        ASSERT_TRUE(bool(source) && bool(node)) << plugin.first;
        connectNodes(source, node, 0, true);

        KnobLayerSelectPtr knob = std::dynamic_pointer_cast<KnobLayerSelect>(node->getKnobByName(kEdgeFillParamEdgeMaskLayer));
        ASSERT_TRUE(knob != nullptr) << plugin.first;
        EXPECT_EQ(std::string(kEdgeFillDefaultEdgeMaskLayer), knob->getLayer()) << plugin.first;
        EXPECT_TRUE(knob->getChannels().empty()) << plugin.first;
        ASSERT_TRUE(project->findLayer(kEdgeFillDefaultEdgeMaskLayer, &found)) << plugin.first;
        ASSERT_EQ(1, found.getNumComponents()) << plugin.first;
        EXPECT_EQ(std::string(kEdgeFillDefaultEdgeMaskChannel), found.getChannels()[0]) << plugin.first;

        std::list<ImageLayerDesc> present;
        node->getEffectInstance()->getPresentLayers(1., ViewIdx(0), -1, &present);
        bool hasMask = false;
        for (const ImageLayerDesc& layer : present) {
            hasMask = hasMask || (layer.getLayerID() == kEdgeFillDefaultEdgeMaskLayer);
        }
        EXPECT_TRUE(hasMask) << plugin.first << " does not produce edge.mask by default";

        knob->setLayer(std::string());
        present.clear();
        node->getEffectInstance()->getPresentLayers(1., ViewIdx(0), -1, &present);
        for (const ImageLayerDesc& layer : present) {
            EXPECT_NE(std::string(kEdgeFillDefaultEdgeMaskLayer), layer.getLayerID()) << plugin.first << " produces the edge mask with None";
        }
    }
}

// The edge mask is the node's own plane, so a Channels row without alpha, the bit a
// single-channel layer takes, must not narrow it on the CPU or the GPU, and the mask rendered
// under that row is the one rendered under the default row.
TEST_F(NativeEdgeFillKitTest, EdgeMaskKeepsEveryChannelUnderANarrowedChannelSet)
{
    const std::vector<std::pair<std::string, int>> plugins = {
        { PLUGINID_NATRON_EDGEPUSH, PLUGIN_MAJOR_NATRON_EDGEPUSH },
        { PLUGINID_NATRON_EDGECLAMP, PLUGIN_MAJOR_NATRON_EDGECLAMP },
        { PLUGINID_NATRON_EDGESMEAR, PLUGIN_MAJOR_NATRON_EDGESMEAR },
        { PLUGINID_NATRON_EDGEPUSHVECTOR, PLUGIN_MAJOR_NATRON_EDGEPUSHVECTOR },
        { PLUGINID_NATRON_EDGEDISTORT, PLUGIN_MAJOR_NATRON_EDGEDISTORT },
    };
    std::bitset<4> all;
    all.set();
    const RectI window(0, 0, kWidth, kHeight);

    for (const std::pair<std::string, int>& plugin : plugins) {
        resetProject();
        NodePtr source = makeConstant({ kColour, kColour, kColour, 1. }, &kBox);
        NodePtr node = createNode(QString::fromUtf8(plugin.first.c_str()), plugin.second);
        ASSERT_TRUE(bool(source) && bool(node)) << plugin.first;
        connectNodes(source, node, 0, true);
        ImageLayerDesc maskLayer;
        ASSERT_TRUE(getApp()->getProject()->findLayer(kEdgeFillDefaultEdgeMaskLayer, &maskLayer)) << plugin.first;

        std::vector<RenderedPlane> byDefault;
        std::string error;
        ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, window, std::list<ImageLayerDesc>(1, maskLayer), &byDefault, &error)) << plugin.first << ": " << error;

        KnobChannelSetPtr channels = std::dynamic_pointer_cast<KnobChannelSet>(node->getKnobByName(kNodeParamChannelSet));
        ASSERT_TRUE(channels != nullptr) << plugin.first;
        const std::vector<std::string> rgb = { "R", "G", "B" };
        channels->setLayer(0, kNatronColorViewRGBA, &rgb);

        EffectInstancePtr effect = node->getEffectInstance();
        const U64 hash = effect->getRenderHash();
        EffectInstance::ComponentsNeededMap comps;
        std::list<ImageLayerDesc> passThroughLayers;
        double passThroughTime = 0.;
        int passThroughView = 0;
        std::bitset<4> processChannels;
        EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
        int passThroughInput = -1;
        effect->getComponentsNeededAndProduced_public(hash, 1., ViewIdx(0), &comps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInput);
        EXPECT_FALSE(processChannels[3]) << plugin.first;
        bool produced = false;
        for (const ImageLayerDesc& plane : comps[-1]) {
            if (plane.getLayerID() == kEdgeFillDefaultEdgeMaskLayer) {
                produced = true;
                EXPECT_EQ(all, EffectInstance::processChannelsForPlane(processChannelsPerPlane, plane, processChannels)) << plugin.first << " on the CPU";
                EXPECT_EQ(all, effect->getProcessChannelsForPlane(hash, 1., ViewIdx(0), plane)) << plugin.first << " on the GPU";
            }
        }
        EXPECT_TRUE(produced) << plugin.first;

        std::vector<RenderedPlane> narrowed;
        ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, window, std::list<ImageLayerDesc>(1, maskLayer), &narrowed, &error)) << plugin.first << ": " << error;
        ASSERT_EQ(1u, byDefault.size()) << plugin.first;
        ASSERT_EQ(1u, narrowed.size()) << plugin.first;
        EXPECT_TRUE(byDefault[0].pixels == narrowed[0].pixels) << plugin.first;
    }
}

// With matte None every pixel is solid, so the colour passes through, outside the box too.
TEST_F(NativeEdgeFillKitTest, MatteNoneIsIdentity)
{
    resetProject();
    NodePtr node = makeEdgePush();
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteNone)));
    RenderedPlane out;
    ASSERT_TRUE(render(node, &out));
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (int c = 0; c < 3; ++c) {
                ASSERT_NEAR(kColour, at(out, x, y, c), 1e-6) << "(" << x << "," << y << ") channel " << c;
            }
            ASSERT_EQ(1.f, at(out, x, y, 3));
        }
    }
}

// A Matte option with no Matte connected is an empty matte: nothing is solid, the colour is black,
// the alpha is the source's, and nothing fails.
TEST_F(NativeEdgeFillKitTest, DisconnectedMatteGivesBlack)
{
    resetProject();
    NodePtr node = makeEdgePush();
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)));
    RenderedPlane out;
    ASSERT_TRUE(render(node, &out));
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (int c = 0; c < 3; ++c) {
                ASSERT_EQ(0.f, at(out, x, y, c)) << "(" << x << "," << y << ") channel " << c;
            }
            ASSERT_EQ(1.f, at(out, x, y, 3));
        }
    }
}

// The Matte's alpha picks the solid pixels. The source is the box matte too: with the alpha the
// white box is kept and fills the transparent black around it, however far; with the inverted
// alpha the black outside is kept and fills the box.
TEST_F(NativeEdgeFillKitTest, MatteAlphaSelectsTheSolidPixels)
{
    resetProject();
    NodePtr node = makeEdgePush();
    ASSERT_TRUE(bool(node));
    disconnectNodes(node->getInput(0), node, true);
    connectNodes(makeBoxMatte(), node, 0, true);
    connectNodes(makeBoxMatte(), node, kEdgePushInputMatte, true);
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)));
    RenderedPlane out;
    ASSERT_TRUE(render(node, &out));
    const int y = (kBox.y1 + kBox.y2) / 2;
    for (int c = 0; c < 3; ++c) {
        EXPECT_EQ(1.f, at(out, (kBox.x1 + kBox.x2) / 2, y, c)) << "channel " << c;
        EXPECT_NEAR(1., at(out, kBox.x1 - 1, y, c), 1e-4) << "channel " << c;
        EXPECT_NEAR(1., at(out, 0, 0, c), 1e-4) << "channel " << c;
    }
    EXPECT_EQ(0.f, at(out, 0, 0, 3));

    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteInvertedAlpha)));
    RenderedPlane inverted;
    ASSERT_TRUE(render(node, &inverted));
    for (int c = 0; c < 3; ++c) {
        EXPECT_EQ(0.f, at(inverted, 0, 0, c)) << "channel " << c;
        EXPECT_NEAR(0., at(inverted, kBox.x1, y, c), 1e-4) << "channel " << c;
        EXPECT_NEAR(0., at(inverted, (kBox.x1 + kBox.x2) / 2, y, c), 1e-4) << "channel " << c;
    }
    EXPECT_EQ(1.f, at(inverted, (kBox.x1 + kBox.x2) / 2, y, 3));
}
