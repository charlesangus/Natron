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
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "DeepColorNodesTestSupport.h"

#include "Engine/Curve.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepColorLookup.h"
#include "Engine/Nodes/Deep/DeepColorMatrix.h"
#include "Engine/Nodes/Deep/DeepHueShift.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING
using namespace DeepColorNodesTesting;

namespace {
typedef std::vector<double> Matrix3;

Matrix3
multiply3(const Matrix3& a,
          const Matrix3& b)
{
    Matrix3 m(9, 0.);

    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            for (int k = 0; k < 3; ++k) {
                m[r * 3 + c] += a[r * 3 + k] * b[k * 3 + c];
            }
        }
    }

    return m;
}

// Gauss-Jordan with partial pivoting, deliberately unlike the node's cofactor inverse.
Matrix3
invert3(const Matrix3& m)
{
    double work[3][6];

    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            work[r][c] = m[r * 3 + c];
            work[r][c + 3] = (r == c) ? 1. : 0.;
        }
    }
    for (int col = 0; col < 3; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 3; ++r) {
            if (std::fabs(work[r][col]) > std::fabs(work[pivot][col])) {
                pivot = r;
            }
        }
        for (int c = 0; c < 6; ++c) {
            std::swap(work[col][c], work[pivot][c]);
        }
        const double p = work[col][col];
        for (int c = 0; c < 6; ++c) {
            work[col][c] /= p;
        }
        for (int r = 0; r < 3; ++r) {
            if (r == col) {
                continue;
            }
            const double f = work[r][col];
            for (int c = 0; c < 6; ++c) {
                work[r][c] -= f * work[col][c];
            }
        }
    }
    Matrix3 inverse(9, 0.);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            inverse[r * 3 + c] = work[r][c + 3];
        }
    }

    return inverse;
}

Matrix3
handHueShift(double hue,
             double saturation,
             double value)
{
    const Matrix3 rgbToYiq = { 0.299, 0.587, 0.114, 0.596, -0.274, -0.321, 0.211, -0.523, 0.311 };
    const double phi = hue * M_PI / 180.;
    const double vs = value * saturation;
    const Matrix3 hsv = { value, 0., 0., 0., vs * std::cos(phi), -vs * std::sin(phi), 0., vs * std::sin(phi), vs * std::cos(phi) };

    return multiply3(invert3(rgbToYiq), multiply3(hsv, rgbToYiq));
}

// What a colour-mapping node writes into channel c of a sample with Unpremult on: the
// unpremultiplied colour times m, premultiplied again, a zero-alpha sample left alone.
std::function<double(int, int, const ReadSample&, int)>
throughMatrix(const Matrix3& m)
{
    return [m](int, int, const ReadSample& in, int c) {
        const double alpha = in.value("A");
        if (alpha == 0.) {
            return (double)in.value(kColorNames[c]);
        }
        double result = 0.;
        for (int k = 0; k < 3; ++k) {
            result += m[c * 3 + k] * (in.value(kColorNames[k]) / alpha);
        }

        return result * alpha;
    };
}

// One sample of unpremultiplied colour (r, g, b) at alpha 0.5 in every pixel.
std::function<Pixel(int, int)>
flatPixel(float r,
          float g,
          float b)
{
    return [r, g, b](int, int) {
        return Pixel(1, makeSample(1.f, 1.f, r * 0.5f, g * 0.5f, b * 0.5f, 0.5f));
    };
}

void
expectBitExact(const DeepImage& input,
               const DeepImage& output)
{
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const std::vector<ReadSample> in = samplesAt(input, x, y);
            const std::vector<ReadSample> out = samplesAt(output, x, y);
            ASSERT_EQ(in.size(), out.size());
            for (std::size_t s = 0; s < in.size(); ++s) {
                EXPECT_EQ(in[s].z, out[s].z);
                EXPECT_EQ(in[s].zback, out[s].zback);
                EXPECT_EQ(in[s].values, out[s].values) << "at " << x << "," << y;
            }
        }
    }
}

bool
hasCubicPoint(KnobParametric* lut,
              int curve,
              double x,
              double y)
{
    CurvePtr c = lut->getParametricCurve(curve);

    for (int i = 0; i < c->getKeyFramesCount(); ++i) {
        KeyFrame key;
        if (c->getKeyFrameWithIndex(i, &key) && (key.getTime() == x) && (key.getValue() == y) && (key.getInterpolation() == eKeyframeTypeCubic)) {
            return true;
        }
    }

    return false;
}
} // namespace

class DeepHueMatrixLookupTest
    : public DeepColorNodesTest {
protected:
    static void setMatrix(const NodePtr& node,
                          const Matrix3& m)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(kDeepColorMatrixParamMatrix).get());

        ASSERT_TRUE(knob != NULL);
        ASSERT_EQ(9, knob->getDimension());
        for (int i = 0; i < 9; ++i) {
            knob->setValue(m[i], ViewSpec::all(), i);
        }
    }

    static KnobParametric* lutOf(const NodePtr& node)
    {
        return dynamic_cast<KnobParametric*>(node->getKnobByName(kDeepColorLookupParamLut).get());
    }

    // The single sample of pixel (0, 0) of node's render, unpremultiplied.
    void renderFlatColor(const NodePtr& node,
                         double rgb[3])
    {
        DeepImagePtr output;

        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
        ASSERT_TRUE(output != NULL);
        const std::vector<ReadSample> samples = samplesAt(*output, 0, 0);
        ASSERT_EQ(1u, samples.size());
        for (int c = 0; c < 3; ++c) {
            rgb[c] = samples[0].value(kColorNames[c]) / samples[0].value("A");
        }
    }
};

TEST_F(DeepHueMatrixLookupTest, HueShiftDefaultsAreBitExact)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPHUESHIFT, input);

    ASSERT_TRUE(node != NULL);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
    ASSERT_TRUE(output != NULL);
    expectBitExact(*input, *output);
}

TEST_F(DeepHueMatrixLookupTest, HueShiftRotatesInYiq)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPHUESHIFT, input);

    ASSERT_TRUE(node != NULL);
    setDouble(node, kDeepHueShiftParamHue, 37.);
    setDouble(node, kDeepHueShiftParamSaturation, 0.7);
    setDouble(node, kDeepHueShiftParamValue, 1.3);
    expectRender(node, input, throughMatrix(handHueShift(37., 0.7, 1.3)));
}

TEST_F(DeepHueMatrixLookupTest, HueShiftNegative120TurnsRedGreenAndPositive120TurnsItBlue)
{
    const DeepImagePtr input = makeImage(flatPixel(1.f, 0.f, 0.f));
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPHUESHIFT, input);

    ASSERT_TRUE(node != NULL);

    double rgb[3];
    setDouble(node, kDeepHueShiftParamHue, -120.);
    renderFlatColor(node, rgb);
    EXPECT_GT(rgb[1], 0.5);
    EXPECT_GT(rgb[1], rgb[0]);
    EXPECT_GT(rgb[1], rgb[2]);

    setDouble(node, kDeepHueShiftParamHue, 120.);
    renderFlatColor(node, rgb);
    EXPECT_GT(rgb[2], 0.5);
    EXPECT_GT(rgb[2], rgb[0]);
    EXPECT_GT(rgb[2], rgb[1]);
}

TEST_F(DeepHueMatrixLookupTest, HueShiftValueScalesBrightness)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPHUESHIFT, input);

    ASSERT_TRUE(node != NULL);
    setDouble(node, kDeepHueShiftParamValue, 0.5);
    expectRender(node, input, perChannelOp(true, [](double v, int) { return v * 0.5; }));
}

TEST_F(DeepHueMatrixLookupTest, HueShiftSaturationZeroGreysEachSample)
{
    const DeepImagePtr input = makeImage(flatPixel(0.9f, 0.2f, 0.4f));
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPHUESHIFT, input);

    ASSERT_TRUE(node != NULL);
    setDouble(node, kDeepHueShiftParamSaturation, 0.);

    double rgb[3];
    renderFlatColor(node, rgb);
    const double luma = (0.299 * 0.9) + (0.587 * 0.2) + (0.114 * 0.4);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(luma, rgb[c], 0.005) << kColorNames[c];
    }
    expectRender(node, input, throughMatrix(handHueShift(0., 0., 1.)));
}

TEST_F(DeepHueMatrixLookupTest, ColorMatrixDefaultIsBitExact)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCOLORMATRIX, input);

    ASSERT_TRUE(node != NULL);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
    ASSERT_TRUE(output != NULL);
    expectBitExact(*input, *output);
}

TEST_F(DeepHueMatrixLookupTest, ColorMatrixMultipliesByRows)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCOLORMATRIX, input);
    const Matrix3 m = { 0.5, 0.25, 0., 0.1, 0.9, 0.2, -0.3, 0., 1.5 };

    ASSERT_TRUE(node != NULL);
    setMatrix(node, m);
    expectRender(node, input, throughMatrix(m));
}

TEST_F(DeepHueMatrixLookupTest, ColorMatrixInvertUsesTheInverse)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCOLORMATRIX, input);
    const Matrix3 m = { 0.5, 0.25, 0., 0.1, 0.9, 0.2, -0.3, 0., 1.5 };

    ASSERT_TRUE(node != NULL);
    setMatrix(node, m);
    setBool(node, kDeepColorMatrixParamInvert, true);
    expectRender(node, input, throughMatrix(invert3(m)));
}

TEST_F(DeepHueMatrixLookupTest, ColorMatrixInvertRoundTrips)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr forward = createNodeOn(PLUGINID_NATRON_DEEPCOLORMATRIX, input);
    const Matrix3 m = { 0.5, 0.25, 0., 0.1, 0.9, 0.2, -0.3, 0., 1.5 };

    ASSERT_TRUE(forward != NULL);
    NodePtr backward = createTrackedNode(PLUGINID_NATRON_DEEPCOLORMATRIX);
    ASSERT_TRUE(backward != NULL);
    connectNodes(forward, backward, 0, true);
    setMatrix(forward, m);
    setMatrix(backward, m);
    setBool(backward, kDeepColorMatrixParamInvert, true);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(backward, &output));
    ASSERT_TRUE(output != NULL);
    // The forward pass rounds to float before the inverse amplifies that error.
    const double roundTripTolerance = 1e-5;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const std::vector<ReadSample> in = samplesAt(*input, x, y);
            const std::vector<ReadSample> out = samplesAt(*output, x, y);
            ASSERT_EQ(in.size(), out.size());
            for (std::size_t s = 0; s < in.size(); ++s) {
                for (int c = 0; c < 3; ++c) {
                    EXPECT_NEAR(in[s].value(kColorNames[c]), out[s].value(kColorNames[c]), roundTripTolerance)
                        << kColorNames[c] << " of sample " << s << " at " << x << "," << y;
                }
            }
        }
    }
}

TEST_F(DeepHueMatrixLookupTest, ColorMatrixSingularInvertPassesThroughWithAnError)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCOLORMATRIX, input);

    ASSERT_TRUE(node != NULL);
    setMatrix(node, Matrix3 { 1., 2., 3., 2., 4., 6., 0., 0., 1. });
    setBool(node, kDeepColorMatrixParamInvert, true);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
    ASSERT_TRUE(output != NULL);
    expectBitExact(*input, *output);
    EXPECT_TRUE(node->hasPersistentMessage());

    setBool(node, kDeepColorMatrixParamInvert, false);
    DeepImagePtr cleared;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &cleared));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(DeepHueMatrixLookupTest, ColorLookupDefaultCurvesAreIdentity)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCOLORLOOKUP, input);

    ASSERT_TRUE(node != NULL);
    KnobParametric* lut = lutOf(node);
    ASSERT_TRUE(lut != NULL);
    ASSERT_EQ((int)DeepColorLookup::eCurveCount, lut->getDimension());
    for (int curve = 0; curve < DeepColorLookup::eCurveCount; ++curve) {
        EXPECT_TRUE(hasCubicPoint(lut, curve, 0., 0.)) << curve;
        EXPECT_TRUE(hasCubicPoint(lut, curve, 1., 1.)) << curve;
        EXPECT_EQ(2, lut->getParametricCurve(curve)->getKeyFramesCount()) << curve;
    }
    expectRender(node, input, perChannelOp(true, [](double v, int) { return v; }));
}

TEST_F(DeepHueMatrixLookupTest, ColorLookupChannelCurveChangesOnlyItsChannel)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCOLORLOOKUP, input);

    ASSERT_TRUE(node != NULL);
    KnobParametric* lut = lutOf(node);
    ASSERT_TRUE(lut != NULL);
    ASSERT_EQ(eStatusOK, lut->addControlPoint(eValueChangedReasonPluginEdited, DeepColorLookup::eCurveGreen, 0.5, 0.8, eKeyframeTypeCubic));

    const CurvePtr green = lut->getParametricCurve(DeepColorLookup::eCurveGreen);
    ASSERT_TRUE(green != NULL);
    EXPECT_NEAR(0.8, green->getValueAt(0.5), kTolerance);
    expectRender(node, input, perChannelOp(true, [green](double v, int c) { return (c == 1) ? green->getValueAt(v) : v; }));
}

TEST_F(DeepHueMatrixLookupTest, ColorLookupAppliesMasterBeforeTheChannelCurve)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCOLORLOOKUP, input);

    ASSERT_TRUE(node != NULL);
    KnobParametric* lut = lutOf(node);
    ASSERT_TRUE(lut != NULL);
    ASSERT_EQ(eStatusOK, lut->addControlPoint(eValueChangedReasonPluginEdited, DeepColorLookup::eCurveMaster, 0.5, 0.3, eKeyframeTypeCubic));
    ASSERT_EQ(eStatusOK, lut->addControlPoint(eValueChangedReasonPluginEdited, DeepColorLookup::eCurveRed, 0.25, 0.6, eKeyframeTypeCubic));

    const CurvePtr master = lut->getParametricCurve(DeepColorLookup::eCurveMaster);
    const CurvePtr red = lut->getParametricCurve(DeepColorLookup::eCurveRed);
    ASSERT_TRUE(master != NULL);
    ASSERT_TRUE(red != NULL);
    expectRender(node, input, perChannelOp(true, [master, red](double v, int c) {
                     const double m = master->getValueAt(v);

                     return (c == 0) ? red->getValueAt(m) : m;
                 }));
}

TEST_F(DeepHueMatrixLookupTest, ColorLookupSetRGBAddsSourceToTargetPoints)
{
    const DeepImagePtr input = makeImage(&mixedPixel);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCOLORLOOKUP, input);

    ASSERT_TRUE(node != NULL);
    KnobParametric* lut = lutOf(node);
    ASSERT_TRUE(lut != NULL);
    setColor(node, kDeepColorLookupParamSource, 0.2, 0.3, 0.4);
    setColor(node, kDeepColorLookupParamTarget, 0.6, 0.7, 0.8);

    KnobButton* setRGB = dynamic_cast<KnobButton*>(node->getKnobByName(kDeepColorLookupParamSetRGB).get());
    ASSERT_TRUE(setRGB != NULL);
    setRGB->trigger();

    EXPECT_TRUE(hasCubicPoint(lut, DeepColorLookup::eCurveRed, 0.2, 0.6));
    EXPECT_TRUE(hasCubicPoint(lut, DeepColorLookup::eCurveGreen, 0.3, 0.7));
    EXPECT_TRUE(hasCubicPoint(lut, DeepColorLookup::eCurveBlue, 0.4, 0.8));
    EXPECT_EQ(3, lut->getParametricCurve(DeepColorLookup::eCurveRed)->getKeyFramesCount());
    EXPECT_EQ(2, lut->getParametricCurve(DeepColorLookup::eCurveMaster)->getKeyFramesCount());
}

TEST_F(DeepHueMatrixLookupTest, ColorLookupPickersAreNotSavedOrAnimated)
{
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPCOLORLOOKUP, makeImage(&mixedPixel));

    ASSERT_TRUE(node != NULL);
    const char* const pickers[] = { kDeepColorLookupParamSource, kDeepColorLookupParamTarget };
    for (std::size_t i = 0; i < 2; ++i) {
        KnobColor* knob = dynamic_cast<KnobColor*>(node->getKnobByName(pickers[i]).get());
        ASSERT_TRUE(knob != NULL) << pickers[i];
        EXPECT_EQ(4, knob->getDimension()) << pickers[i];
        EXPECT_FALSE(knob->getIsPersistent()) << pickers[i];
        EXPECT_FALSE(knob->isAnimationEnabled()) << pickers[i];
        for (int c = 0; c < 4; ++c) {
            EXPECT_EQ(0., knob->getValue(c)) << pickers[i];
        }
    }
}
