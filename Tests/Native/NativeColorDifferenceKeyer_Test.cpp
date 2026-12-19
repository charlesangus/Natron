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
#include <cfloat>
#include <cmath>
#include <functional>
#include <limits>
#include <list>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "BaseTest.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "NativeShapeTestSupport.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Generator/Rectangle.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Keyer/ColorDifferenceKeyer.h"
#include "Engine/Nodes/Keyer/ScreenPlate.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kKeyerID = PLUGINID_NATRON_COLORDIFFERENCEKEYER;
const double kTime = 1.;
const RectI kSmall(0, 0, 4, 4);

const char* const kScreenTypeIds[] = { "blue", "green", "pick" };
const char* const kComponentIds[] = { "none", "luminance", "invertedLuminance", "alpha", "invertedAlpha" };
const char* const kReplaceIds[] = { "none", "source", "hardColor", "softColor" };

enum {
    eTypeBlue = 0,
    eTypeGreen,
    eTypePick
};

enum {
    eComponentNone = 0,
    eComponentLuminance,
    eComponentInvertedLuminance,
    eComponentAlpha,
    eComponentInvertedAlpha
};

enum {
    eReplaceNone = 0,
    eReplaceSource,
    eReplaceHardColor,
    eReplaceSoftColor
};

// The node keys in float and the expectations are computed in double, on inputs chosen so that
// no step divides by a small difference: a few float ulps of the larger operand.
double
tolerance(double expected)
{
    return 1e-5 * (std::max)(1., std::abs(expected));
}

struct KeySettings {
    int screenType;
    double screenColor[3];
    double redWeight;
    double blueGreenWeight;
    bool luminanceMatch;
    double screenRange;
    bool luminanceLevelEnable;
    double luminanceLevel;
    bool autolevels;
    bool keepYellow;
    bool keepCyan;
    bool keepMagenta;
    bool screenSubtraction;
    int insideComponent;
    int outsideComponent;
    int insideReplace;
    double insideReplaceColor[3];

    KeySettings()
        : screenType(eTypeBlue)
        , redWeight(0.5)
        , blueGreenWeight(0.5)
        , luminanceMatch(false)
        , screenRange(1.)
        , luminanceLevelEnable(false)
        , luminanceLevel(0.)
        , autolevels(false)
        , keepYellow(false)
        , keepCyan(false)
        , keepMagenta(false)
        , screenSubtraction(true)
        , insideComponent(eComponentNone)
        , outsideComponent(eComponentNone)
        , insideReplace(eReplaceSoftColor)
    {
        screenColor[0] = screenColor[1] = 0.;
        screenColor[2] = 1.;
        insideReplaceColor[0] = insideReplaceColor[1] = insideReplaceColor[2] = 0.5;
    }
};

double
luma(const double w[3],
     const double c[3])
{
    return w[0] * c[0] + w[1] * c[1] + w[2] * c[2];
}

double
ramp(double x)
{
    return (std::min)(1., (std::max)(0., 2. * x - 1.));
}

double
maskValue(int component,
          const double w[3],
          const double rgba[4])
{
    double v = 0.;
    switch (component) {
    case eComponentLuminance:
        v = luma(w, rgba);
        break;
    case eComponentInvertedLuminance:
        v = 1. - luma(w, rgba);
        break;
    case eComponentAlpha:
        v = rgba[3];
        break;
    case eComponentInvertedAlpha:
        v = 1. - rgba[3];
        break;
    default:
        break;
    }

    return (std::min)(1., (std::max)(0., v));
}

// The key as the node's documentation states it, in double. screen is null for the screen
// type's own colour; inside and outside are the mask inputs' RGBA, null when unconnected.
void
referenceKey(const KeySettings& s,
             const double w[3],
             const double fg[3],
             const double* screenIn,
             const double* inside,
             const double* outside,
             double out[4])
{
    double screen[3] = { 0., 0., 0. };
    if (screenIn) {
        std::copy(screenIn, screenIn + 3, screen);
    } else if (s.screenType == eTypeBlue) {
        screen[2] = 1.;
    } else if (s.screenType == eTypeGreen) {
        screen[1] = 1.;
    } else {
        std::copy(s.screenColor, s.screenColor + 3, screen);
    }
    int ch;
    if (s.screenType == eTypeBlue) {
        ch = 2;
    } else if (s.screenType == eTypeGreen) {
        ch = 1;
    } else {
        ch = (screen[1] >= screen[2]) ? 1 : 2;
    }
    const int comp = 3 - ch;

    double key[3] = { fg[0], fg[1], fg[2] };
    if (s.autolevels) {
        const double sv = fg[ch];
        const bool partnerIsRed = fg[0] > fg[comp];
        const double p = partnerIsRed ? fg[0] : fg[comp];
        const double l = partnerIsRed ? fg[comp] : fg[0];
        const bool keep = partnerIsRed ? ((ch == 2) ? s.keepMagenta : s.keepYellow) : s.keepCyan;
        if ((sv > p) && (sv > 0.) && !keep) {
            const double hue = (p - l) / (sv - l);
            const double saturation = (sv - l) / sv;
            key[ch] = sv - ramp(hue) * ramp(saturation) * (sv - p);
        }
    }
    const auto diff = [&](const double* c) {
        return c[ch] - s.redWeight * c[0] - s.blueGreenWeight * c[comp];
    };
    double alpha = 1.;
    if ((screen[ch] > 0.) && (diff(key) > 0.) && (diff(screen) > 0.)) {
        alpha = 1. - diff(key) / diff(screen);
    }
    const double yf = luma(w, key);
    const double ys = luma(w, screen);
    if (s.luminanceMatch && (ys > 0.)) {
        const double lowest = (std::min)(alpha, 0.);
        const double allowed = s.screenRange * (std::max)(yf, ys);
        alpha = (allowed <= 0.) ? lowest : (std::max)(1. - (1. - alpha) * ys / allowed, lowest);
    }
    if (s.luminanceLevelEnable && (ys > 0.)) {
        alpha = 1. - (1. - alpha) / (1. + s.luminanceLevel * (std::max)(yf - ys, 0.) / ys);
    }
    double color[3];
    for (int c = 0; c < 3; ++c) {
        color[c] = s.screenSubtraction ? key[c] - (1. - alpha) * screen[c] : key[c] * alpha;
    }

    const double in = inside ? maskValue(s.insideComponent, w, inside) : 0.;
    const double outM = outside ? maskValue(s.outsideComponent, w, outside) : 0.;
    double raise = 0.;
    double scale = 1.;
    if ((in > 0.) && (alpha < in)) {
        raise = in - alpha;
        alpha = in;
    }
    if ((outM > 0.) && (alpha > 1. - outM)) {
        scale = (1. - outM) / alpha;
        alpha = 1. - outM;
    }
    double replace[3];
    const double replaceLuma = luma(w, s.insideReplaceColor);
    for (int c = 0; c < 3; ++c) {
        switch (s.insideReplace) {
        case eReplaceSource:
            replace[c] = key[c];
            break;
        case eReplaceHardColor:
            replace[c] = s.insideReplaceColor[c];
            break;
        case eReplaceSoftColor:
            replace[c] = ((replaceLuma == 0.) ? 1. : s.insideReplaceColor[c] / replaceLuma) * yf;
            break;
        default:
            replace[c] = 0.;
            break;
        }
        out[c] = (color[c] + replace[c] * raise) * scale;
    }
    out[3] = alpha;
}

std::vector<double>
rgba(const double rgb[3],
     double a = 1.)
{
    return { rgb[0], rgb[1], rgb[2], a };
}

void
expectPixel(const RenderedPlane& plane,
            int x,
            int y,
            const double expected[4],
            const std::string& what)
{
    for (int c = 0; c < 4; ++c) {
        EXPECT_NEAR(expected[c], NativeShapeTest::at(plane, x, y, c), tolerance(expected[c])) << what << " at (" << x << ", " << y << "), channel " << c;
    }
}

// The colour knob holds at most DBL_MAX, which the node reads as a float infinity.
const double kInfinite = DBL_MAX;

struct ProblemPixel {
    const char* name;
    double rgba[4];
};

// Infinities on and off a blue screen's key channel, opposed infinities, and float max alone and
// against its negative. NaN comes from a parity source instead: a knob does not keep a NaN.
const ProblemPixel kProblemPixels[] = {
    { "infinite red", { kInfinite, 0.5, 0.2, 1. } },
    { "negative infinite green", { 0.3, -kInfinite, 0.2, 1. } },
    { "infinite blue", { 0.2, 0.1, kInfinite, 1. } },
    { "infinite white", { kInfinite, kInfinite, kInfinite, 1. } },
    { "negative infinite white", { -kInfinite, -kInfinite, -kInfinite, 1. } },
    { "infinite alpha", { 0.3, 0.6, 0.2, kInfinite } },
    { "float max white", { FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX } },
    { "float max opposed", { FLT_MAX, 0., -FLT_MAX, 0.5 } },
    { "float max green", { 0., FLT_MAX, -FLT_MAX, 1. } },
    { "float max blue", { -FLT_MAX, -FLT_MAX, FLT_MAX, 1. } },
    { "negative float max", { -FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX } },
};

// fg is the Source's RGBA, out the keyer's, what names the pixel.
typedef std::function<void(const float* fg, const float* out, const std::string& what)> PixelCheck;

bool
hasNaN(const float* rgb)
{
    return std::isnan(rgb[0]) || std::isnan(rgb[1]) || std::isnan(rgb[2]);
}

bool
isFiniteRgb(const float* rgb)
{
    return std::isfinite(rgb[0]) && std::isfinite(rgb[1]) && std::isfinite(rgb[2]);
}

// An infinity or float max in R, G or B: the pixels the sweep is about. The parity source's
// ordinary pixels key near the sign changes of the difference, where float and double disagree.
bool
isExtreme(const float* rgb)
{
    for (int c = 0; c < 3; ++c) {
        if (std::isinf(rgb[c]) || (std::fabs(rgb[c]) == FLT_MAX)) {
            return true;
        }
    }

    return false;
}

bool
sameValue(float a,
          float b)
{
    return (a == b) || (std::isnan(a) && std::isnan(b));
}

// The colour difference on a blue screen, in double.
double
blueDifference(const KeySettings& s,
               const float* rgb)
{
    return (double)rgb[2] - s.redWeight * (double)rgb[0] - s.blueGreenWeight * (double)rgb[1];
}

} // namespace

class NativeColorDifferenceKeyerTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    NodePtr makeKeyer(const NodePtr& source)
    {
        NodePtr keyer = createNode(QString::fromUtf8(kKeyerID), PLUGIN_MAJOR_NATRON_COLORDIFFERENCEKEYER);

        EXPECT_TRUE(NativeShapeTest::isNative(keyer));
        if (keyer && source) {
            connectNodes(source, keyer, kColorDifferenceKeyerInputSource, true);
        }

        return keyer;
    }

    NodePtr makeConstant(const std::vector<double>& color)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);

        EXPECT_TRUE(bool(constant));
        if (constant) {
            EXPECT_TRUE(setKnobValues(constant, kConstantParamColor, color));
        }

        return constant;
    }

    void apply(const NodePtr& keyer,
               const KeySettings& s)
    {
        ASSERT_TRUE(setKnobValue(keyer, kColorDifferenceKeyerParamScreenType, kScreenTypeIds[s.screenType]));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamScreenColor, std::vector<double>(s.screenColor, s.screenColor + 3)));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamRedWeight, { s.redWeight }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamBlueGreenWeight, { s.blueGreenWeight }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamLuminanceMatch, { s.luminanceMatch ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamScreenRange, { s.screenRange }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamLuminanceLevelEnable, { s.luminanceLevelEnable ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamLuminanceLevel, { s.luminanceLevel }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamAutolevels, { s.autolevels ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamKeepYellow, { s.keepYellow ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamKeepCyan, { s.keepCyan ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamKeepMagenta, { s.keepMagenta ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamScreenSubtraction, { s.screenSubtraction ? 1. : 0. }));
        ASSERT_TRUE(setKnobValue(keyer, kColorDifferenceKeyerParamInsideComponent, kComponentIds[s.insideComponent]));
        ASSERT_TRUE(setKnobValue(keyer, kColorDifferenceKeyerParamOutsideComponent, kComponentIds[s.outsideComponent]));
        ASSERT_TRUE(setKnobValue(keyer, kColorDifferenceKeyerParamInsideReplace, kReplaceIds[s.insideReplace]));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamInsideReplaceColor, std::vector<double>(s.insideReplaceColor, s.insideReplaceColor + 3)));
    }

    void workingLuma(double w[3])
    {
        ProjectColorManagementPtr cm = getApp()->getProject()->getColorManagement();

        ASSERT_TRUE(bool(cm));
        cm->getWorkingLuma(w);
    }

    // Keys a constant fg with s, through the given constant masks, and checks it against the
    // reference.
    void expectConstantKey(const KeySettings& s,
                           const double fg[3],
                           const double* inside,
                           const double* outside,
                           const std::string& what)
    {
        NodePtr source = makeConstant(rgba(fg));
        NodePtr keyer = makeKeyer(source);
        ASSERT_TRUE(bool(source) && bool(keyer));
        if (inside) {
            NodePtr mask = makeConstant(std::vector<double>(inside, inside + 4));
            ASSERT_TRUE(bool(mask));
            connectNodes(mask, keyer, kColorDifferenceKeyerInputInsideMask, true);
        }
        if (outside) {
            NodePtr mask = makeConstant(std::vector<double>(outside, outside + 4));
            ASSERT_TRUE(bool(mask));
            connectNodes(mask, keyer, kColorDifferenceKeyerInputOutsideMask, true);
        }
        apply(keyer, s);
        double w[3];
        workingLuma(w);
        double expected[4];
        referenceKey(s, w, fg, NULL, inside, outside, expected);
        RenderedPlane out;
        ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &out));
        expectPixel(out, 1, 1, expected, what);
    }

    void setWorkingSpace(const std::string& name)
    {
        KnobChoicePtr workingSpace = getApp()->getProject()->getKnobByNameAndType<KnobChoice>("workingSpace");

        ASSERT_TRUE(bool(workingSpace));
        workingSpace->setValueFromID(name, 0);
        ASSERT_EQ(name, getApp()->getProject()->getWorkingColorSpace());
    }

    // Renders source and keyer over window and passes every pixel to check.
    void checkKeyedPixels(const NodePtr& source,
                          const NodePtr& keyer,
                          const RectI& window,
                          const std::string& what,
                          const PixelCheck& check)
    {
        RenderedPlane in;
        RenderedPlane out;
        if (!NativeShapeTest::renderRgba(source, window, &in) || !NativeShapeTest::renderRgba(keyer, window, &out)) {
            return;
        }
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                float fg[4];
                float key[4];
                for (int c = 0; c < 4; ++c) {
                    fg[c] = NativeShapeTest::at(in, x, y, c);
                    key[c] = NativeShapeTest::at(out, x, y, c);
                }
                check(fg, key, what + " at (" + std::to_string(x) + ", " + std::to_string(y) + ")");
            }
        }
    }

    // Keys every problem pixel as a constant Source with s, then a parity source whose non-finite
    // region holds NaN, +inf and -inf in R, G and B, and passes each pixel to check.
    void sweepProblemPixels(const KeySettings& s,
                            const PixelCheck& check)
    {
        int nonFiniteCount = 0;
        int nanCount = 0;
        const PixelCheck counted = [&](const float* fg, const float* out, const std::string& what) {
            nonFiniteCount += isFiniteRgb(fg) ? 0 : 1;
            nanCount += hasNaN(fg) ? 1 : 0;
            check(fg, out, what);
        };

        NodePtr constant = makeConstant({ 0., 0., 0., 1. });
        NodePtr keyer = makeKeyer(constant);
        ASSERT_TRUE(bool(constant) && bool(keyer));
        apply(keyer, s);
        if (HasFatalFailure()) {
            return;
        }
        for (const ProblemPixel& p : kProblemPixels) {
            ASSERT_TRUE(setKnobValues(constant, kConstantParamColor, std::vector<double>(p.rgba, p.rgba + 4))) << p.name;
            checkKeyedPixels(constant, keyer, kSmall, p.name, counted);
        }

        NodePtr parity = createNode(QString::fromUtf8(kTestPluginIDParitySource));
        ASSERT_TRUE(bool(parity));
        setParitySourceNonFinite(parity, RectI(10, 8, 22, 18));
        NodePtr parityKeyer = makeKeyer(parity);
        ASSERT_TRUE(bool(parityKeyer));
        apply(parityKeyer, s);
        if (HasFatalFailure()) {
            return;
        }
        checkKeyedPixels(parity, parityKeyer, paritySourceWindow(parity, kTime, 0), "parity source", counted);

        EXPECT_GT(nonFiniteCount, 0) << "no infinite or NaN pixel reached the keyer";
        EXPECT_GT(nanCount, 0) << "no NaN pixel reached the keyer";
    }
};

TEST_F(NativeColorDifferenceKeyerTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_COLORDIFFERENCEKEYER, PLUGIN_MAJOR_NATRON_COLORDIFFERENCEKEYER, "ColorDifferenceKeyer");
}

TEST_F(NativeColorDifferenceKeyerTest, ControlsInputsAndDefaults)
{
    NodePtr node = makeKeyer(NodePtr());
    ASSERT_TRUE(bool(node));

    EffectInstancePtr effect = node->getEffectInstance();
    ASSERT_EQ(5, effect->getNInputs());
    EXPECT_EQ("Source", effect->getInputLabel(kColorDifferenceKeyerInputSource));
    EXPECT_EQ("Screen", effect->getInputLabel(kColorDifferenceKeyerInputScreen));
    EXPECT_EQ("Inside Mask", effect->getInputLabel(kColorDifferenceKeyerInputInsideMask));
    EXPECT_EQ("Outside Mask", effect->getInputLabel(kColorDifferenceKeyerInputOutsideMask));
    EXPECT_EQ("Mask", effect->getInputLabel(kColorDifferenceKeyerInputMask));
    EXPECT_FALSE(effect->isInputOptional(kColorDifferenceKeyerInputSource));
    for (int i = kColorDifferenceKeyerInputScreen; i <= kColorDifferenceKeyerInputMask; ++i) {
        EXPECT_TRUE(effect->isInputOptional(i)) << i;
        EXPECT_EQ(i == kColorDifferenceKeyerInputMask, effect->isInputMask(i)) << i;
    }
    EXPECT_TRUE(bool(node->getKnobByName(kOfxMixParamName)));
    EXPECT_TRUE(bool(node->getKnobByName(kOfxMaskInvertParamName)));
    EXPECT_TRUE(bool(node->getKnobByName("enableMask_Mask")));

    const struct {
        const char* name;
        const char* id;
    } choices[] = {
        { kColorDifferenceKeyerParamScreenType, "blue" },
        { kColorDifferenceKeyerParamInsideComponent, "none" },
        { kColorDifferenceKeyerParamOutsideComponent, "none" },
        { kColorDifferenceKeyerParamInsideReplace, "softColor" },
    };
    for (const auto& c : choices) {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(c.name));
        ASSERT_TRUE(bool(knob)) << c.name;
        EXPECT_EQ(c.id, knob->getEntry(knob->getValue()).id) << c.name;
    }
    const struct {
        const char* name;
        bool value;
    } bools[] = {
        { kColorDifferenceKeyerParamLuminanceMatch, false },
        { kColorDifferenceKeyerParamLuminanceLevelEnable, false },
        { kColorDifferenceKeyerParamAutolevels, false },
        { kColorDifferenceKeyerParamKeepYellow, false },
        { kColorDifferenceKeyerParamKeepCyan, false },
        { kColorDifferenceKeyerParamKeepMagenta, false },
        { kColorDifferenceKeyerParamScreenSubtraction, true },
    };
    for (const auto& b : bools) {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(b.name));
        ASSERT_TRUE(bool(knob)) << b.name;
        EXPECT_EQ(b.value, knob->getValue()) << b.name;
    }
    const struct {
        const char* name;
        double value;
    } doubles[] = {
        { kColorDifferenceKeyerParamRedWeight, 0.5 },
        { kColorDifferenceKeyerParamBlueGreenWeight, 0.5 },
        { kColorDifferenceKeyerParamScreenRange, 1. },
        { kColorDifferenceKeyerParamLuminanceLevel, 0. },
    };
    for (const auto& d : doubles) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(d.name));
        ASSERT_TRUE(bool(knob)) << d.name;
        EXPECT_EQ(d.value, knob->getValue()) << d.name;
    }
    KnobDoublePtr screenRange = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kColorDifferenceKeyerParamScreenRange));
    ASSERT_TRUE(bool(screenRange));
    EXPECT_EQ(0., screenRange->getMinimum());
    const struct {
        const char* name;
        double value[3];
    } colors[] = {
        { kColorDifferenceKeyerParamScreenColor, { 0., 0., 1. } },
        { kColorDifferenceKeyerParamInsideReplaceColor, { 0.5, 0.5, 0.5 } },
    };
    for (const auto& c : colors) {
        KnobColorPtr knob = std::dynamic_pointer_cast<KnobColor>(node->getKnobByName(c.name));
        ASSERT_TRUE(bool(knob)) << c.name;
        ASSERT_EQ(3, knob->getDimension()) << c.name;
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(c.value[i], knob->getValue(i)) << c.name << ", dimension " << i;
        }
    }
}

TEST_F(NativeColorDifferenceKeyerTest, DependentKnobsFollowTheirControls)
{
    NodePtr node = makeKeyer(NodePtr());
    ASSERT_TRUE(bool(node));
    const auto enabled = [&](const char* name) {
        KnobIPtr knob = node->getKnobByName(name);
        EXPECT_TRUE(bool(knob)) << name;

        return knob && knob->isEnabled(0);
    };

    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamScreenColor));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamScreenRange));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamLuminanceLevel));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamKeepYellow));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamKeepCyan));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamKeepMagenta));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamInsideReplace));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamInsideReplaceColor));

    ASSERT_TRUE(setKnobValue(node, kColorDifferenceKeyerParamScreenType, "pick"));
    EXPECT_TRUE(enabled(kColorDifferenceKeyerParamScreenColor));
    ASSERT_TRUE(setKnobValue(node, kColorDifferenceKeyerParamScreenType, "green"));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamScreenColor));

    ASSERT_TRUE(setKnobValues(node, kColorDifferenceKeyerParamLuminanceMatch, { 1. }));
    EXPECT_TRUE(enabled(kColorDifferenceKeyerParamScreenRange));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamLuminanceLevel));
    ASSERT_TRUE(setKnobValues(node, kColorDifferenceKeyerParamLuminanceLevelEnable, { 1. }));
    EXPECT_TRUE(enabled(kColorDifferenceKeyerParamLuminanceLevel));

    ASSERT_TRUE(setKnobValues(node, kColorDifferenceKeyerParamAutolevels, { 1. }));
    EXPECT_TRUE(enabled(kColorDifferenceKeyerParamKeepYellow));
    EXPECT_TRUE(enabled(kColorDifferenceKeyerParamKeepCyan));
    EXPECT_TRUE(enabled(kColorDifferenceKeyerParamKeepMagenta));

    ASSERT_TRUE(setKnobValue(node, kColorDifferenceKeyerParamInsideComponent, "alpha"));
    EXPECT_TRUE(enabled(kColorDifferenceKeyerParamInsideReplace));
    EXPECT_TRUE(enabled(kColorDifferenceKeyerParamInsideReplaceColor));
    ASSERT_TRUE(setKnobValue(node, kColorDifferenceKeyerParamInsideReplace, "source"));
    EXPECT_FALSE(enabled(kColorDifferenceKeyerParamInsideReplaceColor));
    ASSERT_TRUE(setKnobValue(node, kColorDifferenceKeyerParamInsideReplace, "hardColor"));
    EXPECT_TRUE(enabled(kColorDifferenceKeyerParamInsideReplaceColor));
}

// The unit primaries key out completely under their screen type, whatever Screen Color holds:
// it only drives Pick.
TEST_F(NativeColorDifferenceKeyerTest, UnitPrimariesKeyOut)
{
    const double zero[4] = { 0., 0., 0., 0. };
    for (int type = eTypeBlue; type <= eTypeGreen; ++type) {
        double primary[3] = { 0., 0., 0. };
        primary[type == eTypeBlue ? 2 : 1] = 1.;
        NodePtr source = makeConstant(rgba(primary));
        NodePtr keyer = makeKeyer(source);
        ASSERT_TRUE(bool(source) && bool(keyer));
        ASSERT_TRUE(setKnobValue(keyer, kColorDifferenceKeyerParamScreenType, kScreenTypeIds[type]));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamScreenColor, { 0.3, 0.2, 0.1 }));
        RenderedPlane out;
        ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &out));
        expectPixel(out, 1, 1, zero, kScreenTypeIds[type]);
    }
}

// A foreground rectangle over a green screen, keyed with Pick on the screen colour: the screen
// keys to transparent black, the foreground stays whole, and every pixel, antialiased edge
// included, matches the reference. The Rectangle's region is its box plus a border of the screen
// colour; past it the plate has no image, so the keyer, whose region is its source's, has none
// either, even though keying the black that the plate reads as there would give alpha 1.
TEST_F(NativeColorDifferenceKeyerTest, GreenscreenPlate)
{
    NativeShapeTest::resetProject(getApp(), 16, 8);
    const double screen[3] = { 0.05, 0.7, 0.1 };
    const double fg[3] = { 0.6, 0.4, 0.3 };
    NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_RECTANGLE), PLUGIN_MAJOR_NATRON_RECTANGLE);
    ASSERT_TRUE(bool(plate));
    ASSERT_TRUE(setKnobValues(plate, kNativeGeneratorParamBottomLeft, { 4.25, 2. }));
    ASSERT_TRUE(setKnobValues(plate, kNativeGeneratorParamSize, { 8., 4. }));
    ASSERT_TRUE(setKnobValue(plate, kShapeParamFalloff, "linear"));
    ASSERT_TRUE(setKnobValues(plate, kShapeParamColor0, rgba(screen)));
    ASSERT_TRUE(setKnobValues(plate, kShapeParamColor1, rgba(fg)));
    NodePtr keyer = makeKeyer(plate);
    ASSERT_TRUE(bool(keyer));
    KeySettings s;
    s.screenType = eTypePick;
    std::copy(screen, screen + 3, s.screenColor);
    apply(keyer, s);

    const RectI window(0, 0, 16, 8);
    RenderedPlane platePixels;
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(plate, window, &platePixels));
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
    double w[3];
    workingLuma(w);
    const EffectInstancePtr plateEffect = plate->getEffectInstance();
    RectD plateRoD;
    bool isProjectFormat = false;
    ASSERT_EQ(eStatusOK, plateEffect->getRegionOfDefinition_public(plateEffect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &plateRoD, &isProjectFormat));
    const RectI plateRegion = plateRoD.toPixelEnclosing(0, 1.);
    ASSERT_GT(plateRegion.x1, window.x1);
    ASSERT_LT(plateRegion.x1, 4);
    ASSERT_GT(plateRegion.y1, window.y1);

    const double transparent[4] = { 0., 0., 0., 0. };
    const double opaque[4] = { fg[0], fg[1], fg[2], 1. };
    expectPixel(out, plateRegion.x1, plateRegion.y1, transparent, "screen");
    expectPixel(out, 8, 4, opaque, "foreground");
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            if (!plateRegion.contains(x, y)) {
                expectPixel(out, x, y, transparent, "outside the plate");
                continue;
            }
            double pixel[3];
            for (int c = 0; c < 3; ++c) {
                pixel[c] = NativeShapeTest::at(platePixels, x, y, c);
            }
            double expected[4];
            referenceKey(s, w, pixel, NULL, NULL, NULL, expected);
            expectPixel(out, x, y, expected, "plate");
        }
    }
}

// Nothing clamps the colour or the key: an HDR foreground keeps values above 1, and a foreground
// more saturated than the screen keys below 0.
TEST_F(NativeColorDifferenceKeyerTest, HdrForegroundIsNotClamped)
{
    KeySettings s;
    const double hdr[3] = { 3., 0.5, 2.5 };
    const double saturated[3] = { 0., 0., 2. };
    double w[3];
    workingLuma(w);
    double expected[4];
    referenceKey(s, w, hdr, NULL, NULL, NULL, expected);
    EXPECT_GT(expected[0], 1.);
    expectConstantKey(s, hdr, NULL, NULL, "HDR");
    referenceKey(s, w, saturated, NULL, NULL, NULL, expected);
    EXPECT_LT(expected[3], 0.);
    expectConstantKey(s, saturated, NULL, NULL, "saturated");
    s.screenSubtraction = false;
    expectConstantKey(s, hdr, NULL, NULL, "HDR, no subtraction");
}

// A connected Screen input replaces the screen colour per pixel: a ramped clean plate keys a flat
// foreground to a matte that follows the ramp.
TEST_F(NativeColorDifferenceKeyerTest, ScreenInputRampsTheMatte)
{
    NativeShapeTest::resetProject(getApp(), 16, 8);
    const double fg[3] = { 0.1, 0.6, 0.15 };
    NodePtr source = makeConstant(rgba(fg));
    NodePtr cleanPlate = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    ASSERT_TRUE(bool(source) && bool(cleanPlate));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamPoint0, { 0., 4. }));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamPoint1, { 16., 4. }));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamColor0, { 0.05, 0.5, 0.1, 1. }));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamColor1, { 0.1, 0.9, 0.2, 1. }));
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(keyer));
    connectNodes(cleanPlate, keyer, kColorDifferenceKeyerInputScreen, true);

    double w[3];
    workingLuma(w);
    const RectI window(0, 0, 16, 8);
    RenderedPlane screenPixels;
    ASSERT_TRUE(NativeShapeTest::renderRgba(cleanPlate, window, &screenPixels));
    for (int type = eTypeGreen; type <= eTypePick; ++type) {
        KeySettings s;
        s.screenType = type;
        apply(keyer, s);
        RenderedPlane out;
        ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
        for (int x = window.x1; x < window.x2; ++x) {
            double screen[3];
            for (int c = 0; c < 3; ++c) {
                screen[c] = NativeShapeTest::at(screenPixels, x, 3, c);
            }
            double expected[4];
            referenceKey(s, w, fg, screen, NULL, NULL, expected);
            expectPixel(out, x, 3, expected, kScreenTypeIds[type]);
        }
        EXPECT_GT(NativeShapeTest::at(out, 15, 3, 3) - NativeShapeTest::at(out, 0, 3, 3), 0.3f) << kScreenTypeIds[type];
    }
}

// On a screen lit unevenly, a single picked colour leaves the darker side partly opaque and keys
// the brighter side below 0, while ScreenPlate's clean plate on the Screen input follows the
// gradient and keys the whole backing.
TEST_F(NativeColorDifferenceKeyerTest, ScreenPlateKeysAnUnevenScreenBetterThanPick)
{
    const int width = 128;
    const int height = 64;
    const double screenLeft[4] = { 0.05, 0.45, 0.10, 1. };
    const double screenRight[4] = { 0.10, 0.85, 0.20, 1. };
    const double discColor[4] = { 0.8, 0.3, 0.1, 1. };
    const int discCentreX = 64;
    const int discCentreY = 32;
    const int discRadius = 8;

    NativeShapeTest::resetProject(getApp(), width, height);
    NodePtr screen = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    NodePtr disc = createNode(QString::fromUtf8(PLUGINID_NATRON_RADIAL), PLUGIN_MAJOR_NATRON_RADIAL);
    NodePtr shot = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
    ASSERT_TRUE(bool(screen) && bool(disc) && bool(shot));
    ASSERT_TRUE(setKnobValue(screen, kRampParamFalloff, "linear"));
    ASSERT_TRUE(setKnobValues(screen, kRampParamPoint0, { 0., height / 2. }));
    ASSERT_TRUE(setKnobValues(screen, kRampParamPoint1, { (double)width, height / 2. }));
    ASSERT_TRUE(setKnobValues(screen, kRampParamColor0, std::vector<double>(screenLeft, screenLeft + 4)));
    ASSERT_TRUE(setKnobValues(screen, kRampParamColor1, std::vector<double>(screenRight, screenRight + 4)));
    ASSERT_TRUE(setKnobValue(disc, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
    ASSERT_TRUE(setKnobValues(disc, kNativeGeneratorParamBottomLeft, { (double)(discCentreX - discRadius), (double)(discCentreY - discRadius) }));
    ASSERT_TRUE(setKnobValues(disc, kNativeGeneratorParamSize, { 2. * discRadius, 2. * discRadius }));
    ASSERT_TRUE(setKnobValues(disc, kRadialParamSoftness, { 0. }));
    ASSERT_TRUE(setKnobValues(disc, kRadialParamColor0, { 0., 0., 0., 0. }));
    ASSERT_TRUE(setKnobValues(disc, kRadialParamColor1, std::vector<double>(discColor, discColor + 4)));
    ASSERT_TRUE(setKnobValue(shot, kNativeMergeParamOperation, "over"));
    connectNodes(screen, shot, 0, true);
    connectNodes(disc, shot, 1, true);

    NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_SCREENPLATE), PLUGIN_MAJOR_NATRON_SCREENPLATE);
    ASSERT_TRUE(bool(plate));
    connectNodes(shot, plate, kScreenPlateInputSource, true);
    ASSERT_TRUE(setKnobValue(plate, kScreenPlateParamScreenType, "green"));
    // At erode 0 the disc's antialiased rim keys as screen and carries its red into the plate.
    ASSERT_TRUE(setKnobValues(plate, kScreenPlateParamErode, { 1. }));

    NodePtr picked = makeKeyer(shot);
    NodePtr plated = makeKeyer(shot);
    ASSERT_TRUE(bool(picked) && bool(plated));
    connectNodes(plate, plated, kColorDifferenceKeyerInputScreen, true);
    KeySettings s;
    s.screenType = eTypePick;
    for (int c = 0; c < 3; ++c) {
        s.screenColor[c] = 0.5 * (screenLeft[c] + screenRight[c]);
    }
    apply(picked, s);
    apply(plated, s);

    const RectI window(0, 0, width, height);
    RenderedPlane platePixels;
    RenderedPlane pickedOut;
    RenderedPlane platedOut;
    ASSERT_TRUE(NativeShapeTest::renderRgba(plate, window, &platePixels));
    ASSERT_TRUE(NativeShapeTest::renderRgba(picked, window, &pickedOut));
    ASSERT_TRUE(NativeShapeTest::renderRgba(plated, window, &platedOut));
    EXPECT_EQ(0, NativeShapeTest::countNonFinite(platedOut));

    // Absolute values, so that the picked key's negative alpha on the brighter side counts as a
    // residual rather than cancelling the darker side's.
    double pickedResidual = 0.;
    double platedResidual = 0.;
    int backing = 0;
    for (int y = 16; y < height - 16; ++y) {
        for (int x = 16; x < width - 16; ++x) {
            const double dx = x + 0.5 - discCentreX;
            const double dy = y + 0.5 - discCentreY;
            if ((std::sqrt(dx * dx + dy * dy) <= discRadius + 16) || (NativeShapeTest::at(platePixels, x, y, 3) < 0.999f)) {
                continue;
            }
            ++backing;
            pickedResidual += std::abs(NativeShapeTest::at(pickedOut, x, y, 3));
            platedResidual += std::abs(NativeShapeTest::at(platedOut, x, y, 3));
        }
    }
    ASSERT_GT(backing, 500);
    pickedResidual /= backing;
    platedResidual /= backing;
    EXPECT_GT(pickedResidual, 0.05);
    EXPECT_LT(platedResidual, 0.01);
    EXPECT_LT(platedResidual, pickedResidual);
}

// Each mask component, read from mask inputs whose values lie inside and outside [0, 1]: the
// inside mask raises the matte with each replace mode, the outside mask caps it, and the
// outside mask wins where both are full.
TEST_F(NativeColorDifferenceKeyerTest, InsideAndOutsideMasks)
{
    const double screenFg[3] = { 0., 0., 1. };
    const double opaqueFg[3] = { 0.6, 0.5, 0.3 };
    const double partialFg[3] = { 0.2, 0.3, 0.8 };
    const double masks[][4] = {
        { 0.5, 0.5, 0.5, 0.8 },
        { 0.2, 0.9, 0.1, 0.3 },
        { 2., 2., 2., 1.5 },
        { -1., -1., -1., -0.5 },
    };
    for (const double* mask : masks) {
        for (int component = eComponentNone; component <= eComponentInvertedAlpha; ++component) {
            std::ostringstream what;
            what << kComponentIds[component] << ", mask (" << mask[0] << ", " << mask[1] << ", " << mask[2] << ", " << mask[3] << ")";
            KeySettings s;
            s.insideComponent = component;
            for (int replace = eReplaceNone; replace <= eReplaceSoftColor; ++replace) {
                s.insideReplace = replace;
                s.insideReplaceColor[0] = 0.9;
                s.insideReplaceColor[1] = 0.2;
                s.insideReplaceColor[2] = 0.4;
                expectConstantKey(s, screenFg, mask, NULL, "inside " + what.str() + ", replace " + kReplaceIds[replace]);
            }
            s = KeySettings();
            s.outsideComponent = component;
            expectConstantKey(s, opaqueFg, NULL, mask, "outside " + what.str());
            expectConstantKey(s, partialFg, NULL, mask, "outside partial " + what.str());
        }
    }

    const double full[4] = { 1., 1., 1., 1. };
    KeySettings s;
    s.insideComponent = eComponentAlpha;
    s.outsideComponent = eComponentAlpha;
    double w[3];
    workingLuma(w);
    double expected[4];
    referenceKey(s, w, screenFg, NULL, full, full, expected);
    EXPECT_EQ(0., expected[3]);
    expectConstantKey(s, screenFg, full, full, "both masks full");
}

TEST_F(NativeColorDifferenceKeyerTest, AutolevelsAndLuminanceControls)
{
    struct Case {
        const char* name;
        int screenType;
        double fg[3];
    };
    const Case cases[] = {
        { "cyan on green", eTypeGreen, { 0.1, 0.8, 0.7 } },
        { "yellow on green", eTypeGreen, { 0.7, 0.8, 0.1 } },
        { "magenta on blue", eTypeBlue, { 0.7, 0.1, 0.8 } },
        { "bright on green", eTypeGreen, { 2., 2.5, 2. } },
        { "dark on green", eTypeGreen, { 0.05, 0.3, 0.1 } },
    };
    for (const Case& c : cases) {
        for (int keep = 0; keep < 2; ++keep) {
            KeySettings s;
            s.screenType = c.screenType;
            s.autolevels = true;
            s.keepYellow = s.keepCyan = s.keepMagenta = (keep != 0);
            expectConstantKey(s, c.fg, NULL, NULL, std::string(c.name) + (keep ? ", autolevels kept" : ", autolevels"));
        }
        for (double range : { 1., 0.5, 2. }) {
            KeySettings s;
            s.screenType = c.screenType;
            s.luminanceMatch = true;
            s.screenRange = range;
            std::ostringstream what;
            what << c.name << ", luminance match, range " << range;
            expectConstantKey(s, c.fg, NULL, NULL, what.str());
        }
        for (double level : { 0., 0.5, 3. }) {
            KeySettings s;
            s.screenType = c.screenType;
            s.luminanceLevelEnable = true;
            s.luminanceLevel = level;
            std::ostringstream what;
            what << c.name << ", luminance level " << level;
            expectConstantKey(s, c.fg, NULL, NULL, what.str());
        }
    }

    // The bright pixel keys half transparent without help and opaquer with either control.
    double w[3];
    workingLuma(w);
    const double bright[3] = { 2., 2.5, 2. };
    KeySettings s;
    s.screenType = eTypeGreen;
    double plain[4];
    double matched[4];
    double leveled[4];
    referenceKey(s, w, bright, NULL, NULL, NULL, plain);
    s.luminanceMatch = true;
    referenceKey(s, w, bright, NULL, NULL, NULL, matched);
    s.luminanceMatch = false;
    s.luminanceLevelEnable = true;
    s.luminanceLevel = 1.;
    referenceKey(s, w, bright, NULL, NULL, NULL, leveled);
    EXPECT_NEAR(0.5, plain[3], 1e-12);
    EXPECT_GT(matched[3], plain[3] + 0.1);
    EXPECT_GT(leveled[3], plain[3] + 0.1);
}

TEST_F(NativeColorDifferenceKeyerTest, HostMaskAndMixBlendTheKey)
{
    const double fg[3] = { 0.2, 0.3, 0.8 };
    NodePtr source = makeConstant(rgba(fg));
    NodePtr mask = makeConstant({ 0., 0., 0., 0.25 });
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(source) && bool(mask) && bool(keyer));
    connectNodes(mask, keyer, kColorDifferenceKeyerInputMask, true);
    KnobChannelSelect* maskChannel = dynamic_cast<KnobChannelSelect*>(keyer->getKnobByName("maskChannel_Mask").get());
    ASSERT_TRUE(maskChannel != NULL);
    maskChannel->set("rgba.A");
    ASSERT_TRUE(setKnobValues(keyer, "enableMask_Mask", { 1. }));
    double w[3];
    workingLuma(w);
    double keyed[4];
    referenceKey(KeySettings(), w, fg, NULL, NULL, NULL, keyed);
    ASSERT_GT(std::abs(keyed[3] - 1.), 0.1);
    const double original[4] = { fg[0], fg[1], fg[2], 1. };
    const auto blend = [&](double amount, double* out) {
        for (int c = 0; c < 4; ++c) {
            out[c] = original[c] + amount * (keyed[c] - original[c]);
        }
    };
    double expected[4];
    RenderedPlane out;

    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &out));
    blend(0.25, expected);
    expectPixel(out, 1, 1, expected, "mask 0.25");

    ASSERT_TRUE(setKnobValues(keyer, kOfxMixParamName, { 0.5 }));
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &out));
    blend(0.125, expected);
    expectPixel(out, 1, 1, expected, "mask 0.25, mix 0.5");

    ASSERT_TRUE(setKnobValues(keyer, kOfxMaskInvertParamName, { 1. }));
    ASSERT_TRUE(setKnobValues(keyer, kOfxMixParamName, { 1. }));
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &out));
    blend(0.75, expected);
    expectPixel(out, 1, 1, expected, "inverted mask");
}

TEST_F(NativeColorDifferenceKeyerTest, DirectAndScheduledAgreeWithNoUnplannedPull)
{
    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDParitySource));
    NodePtr screen = createNode(QString::fromUtf8(kTestPluginIDParitySource));
    NodePtr inside = createNode(QString::fromUtf8(kTestPluginIDParitySource));
    NodePtr outside = createNode(QString::fromUtf8(kTestPluginIDParitySource));
    NodePtr mask = createNode(QString::fromUtf8(kTestPluginIDParitySource));
    ASSERT_TRUE(bool(source) && bool(screen) && bool(inside) && bool(outside) && bool(mask));
    setParitySourceOrigin(screen, 8, 4);
    setParitySourceOrigin(inside, -3, 5);
    setParitySourceOrigin(outside, 5, -7);
    setParitySourceOrigin(mask, -6, 10);
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(keyer));
    connectNodes(screen, keyer, kColorDifferenceKeyerInputScreen, true);
    connectNodes(inside, keyer, kColorDifferenceKeyerInputInsideMask, true);
    connectNodes(outside, keyer, kColorDifferenceKeyerInputOutsideMask, true);
    connectNodes(mask, keyer, kColorDifferenceKeyerInputMask, true);
    ASSERT_TRUE(setKnobValues(keyer, "enableMask_Mask", { 1. }));
    KeySettings s;
    s.screenType = eTypePick;
    s.autolevels = true;
    s.luminanceMatch = true;
    s.luminanceLevelEnable = true;
    s.luminanceLevel = 0.5;
    s.insideComponent = eComponentLuminance;
    s.outsideComponent = eComponentAlpha;
    apply(keyer, s);

    std::vector<int> poolSizes;
    poolSizes.push_back(1);
    poolSizes.push_back(4);
    for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
        const RectI window = paritySourceWindow(source, kTime, mipmapLevel);
        std::vector<int> unplannedPulls;
        const RenderMismatch m = renderBothWaysDirect(keyer, kTime, ViewIdx(0), mipmapLevel, window, poolSizes, std::function<void()>(), 0.f, &unplannedPulls);
        EXPECT_FALSE(m.any) << "mipmap " << mipmapLevel << ": " << describe(m);
        ASSERT_EQ(poolSizes.size(), unplannedPulls.size());
        for (std::size_t i = 0; i < unplannedPulls.size(); ++i) {
            EXPECT_EQ(0, unplannedPulls[i]) << "mipmap " << mipmapLevel << ", pool " << poolSizes[i];
        }
    }
}

// The luma weights are the project working space's. Luminance Match scales transparency by the
// screen's luminance over the brighter of the two, so a blue screen keys apart under ACEScg and
// linear Rec.709, whose blue weights differ most, and the node follows the space that is set.
TEST_F(NativeColorDifferenceKeyerTest, LumaWeightsFollowTheWorkingSpace)
{
    KeySettings s;
    s.luminanceMatch = true;
    s.screenRange = 0.25;
    const double fg[3] = { 0.3, 0.2, 0.6 };
    NodePtr source = makeConstant(rgba(fg));
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(source) && bool(keyer));
    apply(keyer, s);
    if (HasFatalFailure()) {
        return;
    }

    const std::string original = getApp()->getProject()->getWorkingColorSpace();
    const char* const spaces[] = { "ACEScg", "Linear Rec.709 (sRGB)" };
    double weights[2][3];
    double expected[2][4];
    for (int i = 0; i < 2; ++i) {
        setWorkingSpace(spaces[i]);
        workingLuma(weights[i]);
        referenceKey(s, weights[i], fg, NULL, NULL, NULL, expected[i]);
        RenderedPlane out;
        if (NativeShapeTest::renderRgba(keyer, kSmall, &out)) {
            expectPixel(out, 1, 1, expected[i], spaces[i]);
        }
    }
    setWorkingSpace(original);

    EXPECT_GT(std::fabs(weights[0][2] - weights[1][2]), 0.01) << "the two spaces share their blue weight";
    double apart = 0.;
    for (int c = 0; c < 4; ++c) {
        apart = (std::max)(apart, std::fabs(expected[0][c] - expected[1][c]));
    }
    EXPECT_GT(apart, 0.05) << "the case keys alike under both spaces, so it cannot tell whether the node reads the weights";
}

// A request without a version gets the native node at its current major version, with the
// documented defaults, and it keys a Source.
TEST_F(NativeColorDifferenceKeyerTest, UnversionedRequestGetsTheCurrentNativeNode)
{
    NodePtr keyer = createNode(QString::fromUtf8(kKeyerID));
    ASSERT_TRUE(bool(keyer));
    EXPECT_TRUE(NativeShapeTest::isNative(keyer));
    EXPECT_EQ(PLUGIN_MAJOR_NATRON_COLORDIFFERENCEKEYER, keyer->getMajorVersion());

    const KeySettings d;
    const auto expectChoice = [&](const char* name, const char* id) {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(keyer->getKnobByName(name));
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_EQ(id, knob->getEntry(knob->getValue()).id) << name;
    };
    const auto expectBool = [&](const char* name, bool value) {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(keyer->getKnobByName(name));
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_EQ(value, knob->getValue()) << name;
    };
    const auto expectDouble = [&](const char* name, double value) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(keyer->getKnobByName(name));
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_EQ(value, knob->getValue()) << name;
    };
    const auto expectColor = [&](const char* name, const double value[3]) {
        KnobColorPtr knob = std::dynamic_pointer_cast<KnobColor>(keyer->getKnobByName(name));
        ASSERT_TRUE(bool(knob)) << name;
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(value[i], knob->getValue(i)) << name << ", dimension " << i;
        }
    };
    expectChoice(kColorDifferenceKeyerParamScreenType, kScreenTypeIds[d.screenType]);
    expectColor(kColorDifferenceKeyerParamScreenColor, d.screenColor);
    expectDouble(kColorDifferenceKeyerParamRedWeight, d.redWeight);
    expectDouble(kColorDifferenceKeyerParamBlueGreenWeight, d.blueGreenWeight);
    expectBool(kColorDifferenceKeyerParamLuminanceMatch, d.luminanceMatch);
    expectDouble(kColorDifferenceKeyerParamScreenRange, d.screenRange);
    expectBool(kColorDifferenceKeyerParamLuminanceLevelEnable, d.luminanceLevelEnable);
    expectDouble(kColorDifferenceKeyerParamLuminanceLevel, d.luminanceLevel);
    expectBool(kColorDifferenceKeyerParamAutolevels, d.autolevels);
    expectBool(kColorDifferenceKeyerParamKeepYellow, d.keepYellow);
    expectBool(kColorDifferenceKeyerParamKeepCyan, d.keepCyan);
    expectBool(kColorDifferenceKeyerParamKeepMagenta, d.keepMagenta);
    expectBool(kColorDifferenceKeyerParamScreenSubtraction, d.screenSubtraction);
    expectChoice(kColorDifferenceKeyerParamInsideComponent, kComponentIds[d.insideComponent]);
    expectChoice(kColorDifferenceKeyerParamOutsideComponent, kComponentIds[d.outsideComponent]);
    expectChoice(kColorDifferenceKeyerParamInsideReplace, kReplaceIds[d.insideReplace]);
    expectColor(kColorDifferenceKeyerParamInsideReplaceColor, d.insideReplaceColor);

    const double fg[3] = { 0.3, 0.2, 0.6 };
    NodePtr source = makeConstant(rgba(fg));
    ASSERT_TRUE(bool(source));
    connectNodes(source, keyer, kColorDifferenceKeyerInputSource, true);
    double w[3];
    workingLuma(w);
    double expected[4];
    referenceKey(d, w, fg, NULL, NULL, NULL, expected);
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &out));
    expectPixel(out, 1, 1, expected, "unversioned");
}

// Problem pixels against a blue screen. Alpha is not clamped, so it may go to minus infinity, but
// it never passes 1, and an input with finite RGB, float max included, keys to a number. A pixel
// whose difference is 0 or less keys nothing and keeps alpha 1, infinite or not; an infinite
// difference keys to minus infinity.
TEST_F(NativeColorDifferenceKeyerTest, ProblemPixelsKeepAlphaAtMostOne)
{
    const KeySettings s;
    sweepProblemPixels(s, [&](const float* fg, const float* out, const std::string& what) {
        EXPECT_FALSE(out[3] > 1.f) << what << ": alpha " << out[3];
        if (isFiniteRgb(fg)) {
            EXPECT_FALSE(std::isnan(out[3])) << what;

            return;
        }
        if (hasNaN(fg) || !isExtreme(fg)) {
            return;
        }
        const double difference = blueDifference(s, fg);
        if (difference <= 0.) {
            EXPECT_EQ(1.f, out[3]) << what;
        } else if (std::isinf(difference)) {
            EXPECT_EQ(-std::numeric_limits<float>::infinity(), out[3]) << what;
        }
    });
}

// With no inside replace, a pixel that keys nothing comes out as it went in, infinities included:
// an alpha of 1 subtracts none of the screen.
TEST_F(NativeColorDifferenceKeyerTest, ProblemPixelsThatKeyNothingPassThrough)
{
    KeySettings s;
    s.insideReplace = eReplaceNone;
    int passed = 0;
    sweepProblemPixels(s, [&](const float* fg, const float* out, const std::string& what) {
        if (hasNaN(fg) || !isExtreme(fg)) {
            return;
        }
        // Infinite white gives inf - inf, a difference that is neither positive nor 0 or less.
        const double difference = blueDifference(s, fg);
        if (std::isnan(difference) || (difference > 0.)) {
            return;
        }
        ++passed;
        EXPECT_EQ(1.f, out[3]) << what;
        for (int c = 0; c < 3; ++c) {
            EXPECT_TRUE(sameValue(fg[c], out[c])) << what << ", channel " << c << ": " << fg[c] << " became " << out[c];
        }
    });
    EXPECT_GT(passed, 0);
}

// A picked screen with nothing in its key channel is a zero denominator: every pixel keeps alpha
// 1, NaN and infinite ones too, and with no inside replace its colour passes through untouched.
TEST_F(NativeColorDifferenceKeyerTest, ProblemPixelsOnAScreenWithoutKeyChannelKeepEverything)
{
    KeySettings s;
    s.screenType = eTypePick;
    s.screenColor[0] = 1.;
    s.screenColor[1] = 0.;
    s.screenColor[2] = 0.;
    s.insideReplace = eReplaceNone;
    sweepProblemPixels(s, [&](const float* fg, const float* out, const std::string& what) {
        EXPECT_EQ(1.f, out[3]) << what;
        for (int c = 0; c < 3; ++c) {
            EXPECT_TRUE(sameValue(fg[c], out[c])) << what << ", channel " << c << ": " << fg[c] << " became " << out[c];
        }
    });
}
