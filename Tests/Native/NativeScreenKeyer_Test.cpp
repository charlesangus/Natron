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
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Generator/Rectangle.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Keyer/ScreenKeyer.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kKeyerID = PLUGINID_NATRON_SCREENKEYER;
const double kTime = 1.;
const RectI kSmall(0, 0, 4, 4);

const char* const kComponentIds[] = { "none", "luminance", "invertedLuminance", "alpha", "invertedAlpha" };
const char* const kReplaceIds[] = { "none", "source", "hardColor", "softColor" };
const char* const kSourceAlphaIds[] = { "ignore", "addToInsideMask", "normal" };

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

enum {
    eSourceAlphaIgnore = 0,
    eSourceAlphaAddToInside,
    eSourceAlphaNormal
};

// The node keys in float and the expectations are computed in double, on inputs chosen so that
// no step divides by a small difference: a few float ulps of the larger operand.
double
tolerance(double expected)
{
    return 1e-5 * (std::max)(1., std::abs(expected));
}

struct KeySettings {
    bool unpremultiplyResult;
    double screenColor[3];
    double screenGain;
    double screenBalance;
    double alphaBias[3];
    double despillBias[3];
    bool useAlphaBiasForDespill;
    double clipBlack;
    double clipWhite;
    int screenReplace;
    double screenReplaceColor[3];
    double midtonesAt;
    double shadowGain;
    double midtonesGain;
    double highlightsGain;
    int insideComponent;
    int sourceAlpha;
    int insideReplace;
    double insideReplaceColor[3];
    int outsideComponent;

    KeySettings()
        : unpremultiplyResult(true)
        , screenGain(1.)
        , screenBalance(0.5)
        , useAlphaBiasForDespill(true)
        , clipBlack(0.)
        , clipWhite(1.)
        , screenReplace(eReplaceSoftColor)
        , midtonesAt(0.5)
        , shadowGain(1.)
        , midtonesGain(1.)
        , highlightsGain(1.)
        , insideComponent(eComponentNone)
        , sourceAlpha(eSourceAlphaIgnore)
        , insideReplace(eReplaceSoftColor)
        , outsideComponent(eComponentNone)
    {
        for (int i = 0; i < 3; ++i) {
            screenColor[i] = 0.;
            alphaBias[i] = 0.5;
            despillBias[i] = 0.5;
            screenReplaceColor[i] = 0.5;
            insideReplaceColor[i] = 0.5;
        }
    }
};

double
luma(const double w[3],
     const double c[3])
{
    return w[0] * c[0] + w[1] * c[1] + w[2] * c[2];
}

double
unit(double v)
{
    return (std::min)(1., (std::max)(0., v));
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

    return unit(v);
}

// The amount of screen in fg, both divided by the bias as the node's documentation states it.
double
screenAmount(const double fg[3],
             const double screen[3],
             const double bias[3],
             double balance)
{
    double f[3];
    double s[3];
    for (int c = 0; c < 3; ++c) {
        const double scale = 0.5 / (std::max)(bias[c], 1e-3);
        f[c] = fg[c] * scale;
        s[c] = screen[c] * scale;
    }
    int p;
    if ((s[1] >= s[2]) && (s[1] >= s[0])) {
        p = 1;
    } else if (s[2] >= s[0]) {
        p = 2;
    } else {
        p = 0;
    }
    const auto saturation = [&](const double* c) {
        const double a = c[(p + 1) % 3];
        const double b = c[(p + 2) % 3];
        return c[p] - (balance * (std::min)(a, b) + (1. - balance) * (std::max)(a, b));
    };
    const double screenSat = saturation(s);
    const double fgSat = saturation(f);
    if ((screenSat <= 0.) || (fgSat <= 0.)) {
        return 0.;
    }

    return fgSat / screenSat;
}

double
smooth(double x)
{
    const double t = unit(x);

    return t * t * (3. - 2. * t);
}

double
tonalGain(const KeySettings& s,
          double y)
{
    if (s.midtonesAt <= 0.) {
        return (y > 0.) ? s.highlightsGain : s.shadowGain;
    }
    const double r = y / s.midtonesAt;
    if (r <= 1.) {
        return s.midtonesGain + (s.shadowGain - s.midtonesGain) * (1. - smooth(r));
    }

    return s.midtonesGain + (s.highlightsGain - s.midtonesGain) * smooth(r - 1.);
}

double
replaceAdd(int mode,
           const double w[3],
           const double color[3],
           double fg,
           double fgLuma,
           int c,
           double diff)
{
    switch (mode) {
    case eReplaceSource:
        return fg * diff;
    case eReplaceHardColor:
        return color[c] * diff;
    case eReplaceSoftColor: {
        const double l = luma(w, color);
        return ((l == 0.) ? 1. : color[c] / l) * fgLuma * diff;
    }
    default:
        return 0.;
    }
}

// The key as the node's documentation states it, in double. fg is the Source's RGBA; screen is
// null for Screen Color; inside and outside are the mask inputs' RGBA, null when unconnected.
void
referenceKey(const KeySettings& s,
             const double w[3],
             const double fg[4],
             const double* screenIn,
             const double* inside,
             const double* outside,
             double out[4])
{
    const double* screen = screenIn ? screenIn : s.screenColor;
    const double fgLuma = luma(w, fg);
    const double amount = screenAmount(fg, screen, s.alphaBias, s.screenBalance);
    const double matte = 1. - s.screenGain * tonalGain(s, fgLuma) * amount;
    const double despill = screenAmount(fg, screen, s.useAlphaBiasForDespill ? s.alphaBias : s.despillBias, s.screenBalance);
    double color[3];
    for (int c = 0; c < 3; ++c) {
        color[c] = fg[c] - despill * screen[c];
    }

    double clipped;
    if (matte <= s.clipBlack) {
        clipped = 0.;
    } else if (matte >= s.clipWhite) {
        clipped = 1.;
    } else {
        clipped = (matte - s.clipBlack) / (s.clipWhite - s.clipBlack);
    }
    const double held = unit(matte);
    for (int c = 0; c < 3; ++c) {
        if (clipped > held) {
            color[c] += replaceAdd(s.screenReplace, w, s.screenReplaceColor, fg[c], fgLuma, c, clipped - held);
        } else if (clipped < held) {
            color[c] *= clipped / held;
        }
    }

    double in = inside ? maskValue(s.insideComponent, w, inside) : 0.;
    const double outM = outside ? maskValue(s.outsideComponent, w, outside) : 0.;
    const double srcAlpha = unit(fg[3]);
    if ((s.sourceAlpha == eSourceAlphaAddToInside) && (srcAlpha > in)) {
        in = srcAlpha;
    }
    double alpha = clipped;
    double raise = 0.;
    double scale = 1.;
    if ((in > 0.) && (alpha < in)) {
        raise = in - alpha;
        alpha = in;
    }
    if ((outM > 0.) && (alpha > 1. - outM)) {
        scale = (alpha == 0.) ? 0. : (1. - outM) / alpha;
        alpha = 1. - outM;
    }
    if (s.sourceAlpha == eSourceAlphaNormal) {
        alpha *= srcAlpha;
        scale *= srcAlpha;
    }
    for (int c = 0; c < 3; ++c) {
        out[c] = (color[c] + replaceAdd(s.insideReplace, w, s.insideReplaceColor, fg[c], fgLuma, c, raise)) * scale;
        if (s.unpremultiplyResult && (alpha > FLT_EPSILON)) {
            out[c] /= alpha;
        }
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

std::vector<double>
vec3(const double v[3])
{
    return std::vector<double>(v, v + 3);
}

} // namespace

class NativeScreenKeyerTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    NodePtr makeKeyer(const NodePtr& source)
    {
        NodePtr keyer = createNode(QString::fromUtf8(kKeyerID), PLUGIN_MAJOR_NATRON_SCREENKEYER);

        EXPECT_TRUE(NativeShapeTest::isNative(keyer));
        if (keyer && source) {
            connectNodes(source, keyer, kScreenKeyerInputSource, true);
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
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamUnpremultiplyResult, { s.unpremultiplyResult ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenColor, vec3(s.screenColor)));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenGain, { s.screenGain }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenBalance, { s.screenBalance }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamAlphaBias, vec3(s.alphaBias)));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamDespillBias, vec3(s.despillBias)));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamUseAlphaBiasForDespill, { s.useAlphaBiasForDespill ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamClipBlack, { s.clipBlack }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamClipWhite, { s.clipWhite }));
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamScreenReplace, kReplaceIds[s.screenReplace]));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenReplaceColor, vec3(s.screenReplaceColor)));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamMidtonesAt, { s.midtonesAt }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamShadowGain, { s.shadowGain }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamMidtonesGain, { s.midtonesGain }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamHighlightsGain, { s.highlightsGain }));
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamInsideComponent, kComponentIds[s.insideComponent]));
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamSourceAlpha, kSourceAlphaIds[s.sourceAlpha]));
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamInsideReplace, kReplaceIds[s.insideReplace]));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamInsideReplaceColor, vec3(s.insideReplaceColor)));
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamOutsideComponent, kComponentIds[s.outsideComponent]));
    }

    void workingLuma(double w[3])
    {
        ProjectColorManagementPtr cm = getApp()->getProject()->getColorManagement();

        ASSERT_TRUE(bool(cm));
        cm->getWorkingLuma(w);
    }

    // Keys a constant RGBA fg with s, through the given constant masks, and checks it against the
    // reference.
    void expectConstantKey(const KeySettings& s,
                           const double fg[4],
                           const double* inside,
                           const double* outside,
                           const std::string& what)
    {
        NodePtr source = makeConstant(std::vector<double>(fg, fg + 4));
        NodePtr keyer = makeKeyer(source);
        ASSERT_TRUE(bool(source) && bool(keyer));
        if (inside) {
            NodePtr mask = makeConstant(std::vector<double>(inside, inside + 4));
            ASSERT_TRUE(bool(mask));
            connectNodes(mask, keyer, kScreenKeyerInputInsideMask, true);
        }
        if (outside) {
            NodePtr mask = makeConstant(std::vector<double>(outside, outside + 4));
            ASSERT_TRUE(bool(mask));
            connectNodes(mask, keyer, kScreenKeyerInputOutsideMask, true);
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
};

TEST_F(NativeScreenKeyerTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_SCREENKEYER, PLUGIN_MAJOR_NATRON_SCREENKEYER, "ScreenKeyer");
}

TEST_F(NativeScreenKeyerTest, ControlsInputsDefaultsAndLabels)
{
    NodePtr node = makeKeyer(NodePtr());
    ASSERT_TRUE(bool(node));

    EffectInstancePtr effect = node->getEffectInstance();
    ASSERT_EQ(5, effect->getNInputs());
    EXPECT_EQ("Source", effect->getInputLabel(kScreenKeyerInputSource));
    EXPECT_EQ("Screen", effect->getInputLabel(kScreenKeyerInputScreen));
    EXPECT_EQ("Inside Mask", effect->getInputLabel(kScreenKeyerInputInsideMask));
    EXPECT_EQ("Outside Mask", effect->getInputLabel(kScreenKeyerInputOutsideMask));
    EXPECT_EQ("Mask", effect->getInputLabel(kScreenKeyerInputMask));
    EXPECT_FALSE(effect->isInputOptional(kScreenKeyerInputSource));
    for (int i = kScreenKeyerInputScreen; i <= kScreenKeyerInputMask; ++i) {
        EXPECT_TRUE(effect->isInputOptional(i)) << i;
        EXPECT_EQ(i == kScreenKeyerInputMask, effect->isInputMask(i)) << i;
    }
    EXPECT_TRUE(bool(node->getKnobByName(kOfxMixParamName)));
    EXPECT_TRUE(bool(node->getKnobByName(kOfxMaskInvertParamName)));
    EXPECT_TRUE(bool(node->getKnobByName("enableMask_Mask")));

    // Labels are the readable script names, and each knob sits in its group or at the top.
    const struct {
        const char* name;
        const char* label;
        const char* group;
    } labels[] = {
        { kScreenKeyerParamView, "View", NULL },
        { kScreenKeyerParamUnpremultiplyResult, "Unpremultiply Result", NULL },
        { kScreenKeyerParamScreenColor, "Screen Color", NULL },
        { kScreenKeyerParamScreenGain, "Screen Gain", NULL },
        { kScreenKeyerParamScreenBalance, "Screen Balance", NULL },
        { kScreenKeyerParamAlphaBias, "Alpha Bias", NULL },
        { kScreenKeyerParamDespillBias, "Despill Bias", NULL },
        { kScreenKeyerParamUseAlphaBiasForDespill, "Use Alpha Bias For Despill", NULL },
        { kScreenKeyerParamScreenPreblur, "Screen Preblur", NULL },
        { kScreenKeyerParamScreenMatteGroup, "Screen Matte", NULL },
        { kScreenKeyerParamClipBlack, "Clip Black", kScreenKeyerParamScreenMatteGroup },
        { kScreenKeyerParamClipWhite, "Clip White", kScreenKeyerParamScreenMatteGroup },
        { kScreenKeyerParamClipRollback, "Clip Rollback", kScreenKeyerParamScreenMatteGroup },
        { kScreenKeyerParamScreenDilate, "Screen Dilate", kScreenKeyerParamScreenMatteGroup },
        { kScreenKeyerParamScreenSoftness, "Screen Softness", kScreenKeyerParamScreenMatteGroup },
        { kScreenKeyerParamScreenDespotBlack, "Screen Despot Black", kScreenKeyerParamScreenMatteGroup },
        { kScreenKeyerParamScreenDespotWhite, "Screen Despot White", kScreenKeyerParamScreenMatteGroup },
        { kScreenKeyerParamScreenReplace, "Screen Replace", kScreenKeyerParamScreenMatteGroup },
        { kScreenKeyerParamScreenReplaceColor, "Screen Replace Color", kScreenKeyerParamScreenMatteGroup },
        { kScreenKeyerParamTuningGroup, "Tuning", NULL },
        { kScreenKeyerParamMidtonesAt, "Midtones At", kScreenKeyerParamTuningGroup },
        { kScreenKeyerParamShadowGain, "Shadow Gain", kScreenKeyerParamTuningGroup },
        { kScreenKeyerParamMidtonesGain, "Midtones Gain", kScreenKeyerParamTuningGroup },
        { kScreenKeyerParamHighlightsGain, "Highlights Gain", kScreenKeyerParamTuningGroup },
        { kScreenKeyerParamInsideMaskGroup, "Inside Mask", NULL },
        { kScreenKeyerParamInsideComponent, "Inside Component", kScreenKeyerParamInsideMaskGroup },
        { kScreenKeyerParamSourceAlpha, "Source Alpha", kScreenKeyerParamInsideMaskGroup },
        { kScreenKeyerParamInsideReplace, "Inside Replace", kScreenKeyerParamInsideMaskGroup },
        { kScreenKeyerParamInsideReplaceColor, "Inside Replace Color", kScreenKeyerParamInsideMaskGroup },
        { kScreenKeyerParamOutsideComponent, "Outside Component", NULL },
    };
    for (const auto& l : labels) {
        KnobIPtr knob = node->getKnobByName(l.name);
        ASSERT_TRUE(bool(knob)) << l.name;
        EXPECT_EQ(l.label, knob->getLabel()) << l.name;
        KnobIPtr parent = knob->getParentKnob();
        if (l.group) {
            ASSERT_TRUE(bool(parent)) << l.name;
            EXPECT_EQ(l.group, parent->getName()) << l.name;
        } else {
            EXPECT_FALSE(parent && dynamic_cast<KnobGroup*>(parent.get())) << l.name;
        }
    }

    const char* const viewIds[] = { "source", "sourceAlpha", "screenMatte", "insideMask", "outsideMask", "combinedMatte", "status", "intermediateResult", "finalResult" };
    KnobChoicePtr view = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kScreenKeyerParamView));
    ASSERT_TRUE(bool(view));
    ASSERT_EQ(9, view->getNumEntries());
    for (int i = 0; i < 9; ++i) {
        EXPECT_EQ(viewIds[i], view->getEntry(i).id) << i;
    }

    const struct {
        const char* name;
        const char* id;
    } choices[] = {
        { kScreenKeyerParamView, "finalResult" },
        { kScreenKeyerParamScreenReplace, "softColor" },
        { kScreenKeyerParamInsideComponent, "none" },
        { kScreenKeyerParamSourceAlpha, "ignore" },
        { kScreenKeyerParamInsideReplace, "softColor" },
        { kScreenKeyerParamOutsideComponent, "none" },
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
        { kScreenKeyerParamUnpremultiplyResult, true },
        { kScreenKeyerParamUseAlphaBiasForDespill, true },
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
        { kScreenKeyerParamScreenGain, 1. },
        { kScreenKeyerParamScreenBalance, 0.5 },
        { kScreenKeyerParamScreenPreblur, 0. },
        { kScreenKeyerParamClipBlack, 0. },
        { kScreenKeyerParamClipWhite, 1. },
        { kScreenKeyerParamClipRollback, 0. },
        { kScreenKeyerParamScreenDilate, 0. },
        { kScreenKeyerParamScreenSoftness, 0. },
        { kScreenKeyerParamScreenDespotBlack, 0. },
        { kScreenKeyerParamScreenDespotWhite, 0. },
        { kScreenKeyerParamMidtonesAt, 0.5 },
        { kScreenKeyerParamShadowGain, 1. },
        { kScreenKeyerParamMidtonesGain, 1. },
        { kScreenKeyerParamHighlightsGain, 1. },
    };
    for (const auto& d : doubles) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(d.name));
        ASSERT_TRUE(bool(knob)) << d.name;
        EXPECT_EQ(d.value, knob->getValue()) << d.name;
    }
    const struct {
        const char* name;
        double value[3];
    } colors[] = {
        { kScreenKeyerParamScreenColor, { 0., 0., 0. } },
        { kScreenKeyerParamAlphaBias, { 0.5, 0.5, 0.5 } },
        { kScreenKeyerParamDespillBias, { 0.5, 0.5, 0.5 } },
        { kScreenKeyerParamScreenReplaceColor, { 0.5, 0.5, 0.5 } },
        { kScreenKeyerParamInsideReplaceColor, { 0.5, 0.5, 0.5 } },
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

TEST_F(NativeScreenKeyerTest, DependentKnobsFollowTheirControls)
{
    NodePtr node = makeKeyer(NodePtr());
    ASSERT_TRUE(bool(node));
    const auto enabled = [&](const char* name) {
        KnobIPtr knob = node->getKnobByName(name);
        EXPECT_TRUE(bool(knob)) << name;

        return knob && knob->isEnabled(0);
    };

    EXPECT_FALSE(enabled(kScreenKeyerParamDespillBias));
    EXPECT_TRUE(enabled(kScreenKeyerParamScreenReplaceColor));
    EXPECT_FALSE(enabled(kScreenKeyerParamInsideReplace));
    EXPECT_FALSE(enabled(kScreenKeyerParamInsideReplaceColor));

    ASSERT_TRUE(setKnobValues(node, kScreenKeyerParamUseAlphaBiasForDespill, { 0. }));
    EXPECT_TRUE(enabled(kScreenKeyerParamDespillBias));

    ASSERT_TRUE(setKnobValue(node, kScreenKeyerParamScreenReplace, "source"));
    EXPECT_FALSE(enabled(kScreenKeyerParamScreenReplaceColor));
    ASSERT_TRUE(setKnobValue(node, kScreenKeyerParamScreenReplace, "hardColor"));
    EXPECT_TRUE(enabled(kScreenKeyerParamScreenReplaceColor));

    ASSERT_TRUE(setKnobValue(node, kScreenKeyerParamSourceAlpha, "addToInsideMask"));
    EXPECT_TRUE(enabled(kScreenKeyerParamInsideReplace));
    EXPECT_TRUE(enabled(kScreenKeyerParamInsideReplaceColor));
    ASSERT_TRUE(setKnobValue(node, kScreenKeyerParamSourceAlpha, "normal"));
    EXPECT_FALSE(enabled(kScreenKeyerParamInsideReplace));

    ASSERT_TRUE(setKnobValue(node, kScreenKeyerParamInsideComponent, "alpha"));
    EXPECT_TRUE(enabled(kScreenKeyerParamInsideReplace));
    EXPECT_TRUE(enabled(kScreenKeyerParamInsideReplaceColor));
    ASSERT_TRUE(setKnobValue(node, kScreenKeyerParamInsideReplace, "none"));
    EXPECT_FALSE(enabled(kScreenKeyerParamInsideReplaceColor));
}

// With Screen Color left black, nothing is keyed: every pixel stays opaque and unchanged.
TEST_F(NativeScreenKeyerTest, BlackScreenColorKeysNothing)
{
    const double fg[4] = { 0.1, 0.8, 0.2, 1. };
    const double opaque[4] = { fg[0], fg[1], fg[2], 1. };
    NodePtr source = makeConstant(std::vector<double>(fg, fg + 4));
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(source) && bool(keyer));
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &out));
    expectPixel(out, 1, 1, opaque, "black screen");
}

// A foreground rectangle over a green screen: the screen keys to transparent black, the
// foreground stays whole, and every pixel, antialiased edge included, matches the reference. The
// Rectangle's region is its box plus a border of the screen colour; past it the plate has no
// image, so the keyer, whose region is its source's, has none either.
TEST_F(NativeScreenKeyerTest, GreenscreenPlate)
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

    const RectI window(0, 0, 16, 8);
    RenderedPlane platePixels;
    ASSERT_TRUE(NativeShapeTest::renderRgba(plate, window, &platePixels));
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

    // Premultiplied, so that the edge pixels compare without dividing by a small alpha; the
    // unpremultiplied output is checked on constants.
    for (bool unpremultiply : { false, true }) {
        KeySettings s;
        s.unpremultiplyResult = unpremultiply;
        std::copy(screen, screen + 3, s.screenColor);
        apply(keyer, s);
        RenderedPlane out;
        ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
        const std::string mode = unpremultiply ? "unpremultiplied" : "premultiplied";

        const double transparent[4] = { 0., 0., 0., 0. };
        const double opaque[4] = { fg[0], fg[1], fg[2], 1. };
        expectPixel(out, plateRegion.x1, plateRegion.y1, transparent, "screen, " + mode);
        expectPixel(out, 8, 4, opaque, "foreground, " + mode);
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                if (!plateRegion.contains(x, y)) {
                    expectPixel(out, x, y, transparent, "outside the plate, " + mode);
                    continue;
                }
                double pixel[4];
                for (int c = 0; c < 4; ++c) {
                    pixel[c] = NativeShapeTest::at(platePixels, x, y, c);
                }
                double expected[4];
                referenceKey(s, w, pixel, NULL, NULL, NULL, expected);
                if (unpremultiply && (expected[3] < 0.05)) {
                    continue;
                }
                expectPixel(out, x, y, expected, "plate, " + mode);
            }
        }
    }
}

// Nothing clamps the colour: an HDR foreground keeps values above 1, opaque or partly keyed, and
// a foreground more saturated than the screen keys to 0 with its colour removed.
TEST_F(NativeScreenKeyerTest, HdrForegroundIsNotClamped)
{
    KeySettings s;
    s.screenColor[0] = 0.1;
    s.screenColor[1] = 0.8;
    s.screenColor[2] = 0.1;
    const double hdr[4] = { 3., 0.5, 2.5, 1. };
    const double partial[4] = { 1.5, 2., 1.2, 1. };
    const double saturated[4] = { 0.2, 1.6, 0.2, 1. };
    double w[3];
    workingLuma(w);
    double expected[4];
    referenceKey(s, w, hdr, NULL, NULL, NULL, expected);
    EXPECT_GT(expected[0], 1.);
    EXPECT_EQ(1., expected[3]);
    expectConstantKey(s, hdr, NULL, NULL, "HDR");
    referenceKey(s, w, partial, NULL, NULL, NULL, expected);
    EXPECT_GT(expected[3], 0.);
    EXPECT_LT(expected[3], 1.);
    EXPECT_GT(expected[1], 1.);
    expectConstantKey(s, partial, NULL, NULL, "HDR partial");
    referenceKey(s, w, saturated, NULL, NULL, NULL, expected);
    EXPECT_EQ(0., expected[3]);
    expectConstantKey(s, saturated, NULL, NULL, "saturated");
    s.unpremultiplyResult = false;
    expectConstantKey(s, hdr, NULL, NULL, "HDR, premultiplied");
    expectConstantKey(s, partial, NULL, NULL, "HDR partial, premultiplied");
}

// Unpremultiply Result divides the premultiplied colour by the matte; off, the colour stays
// premultiplied.
TEST_F(NativeScreenKeyerTest, UnpremultiplyResult)
{
    const double fg[4] = { 0.3, 0.6, 0.25, 1. };
    NodePtr source = makeConstant(std::vector<double>(fg, fg + 4));
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(source) && bool(keyer));
    KeySettings s;
    s.screenColor[1] = 0.8;
    s.screenColor[2] = 0.1;
    RenderedPlane premultiplied;
    RenderedPlane straight;
    s.unpremultiplyResult = false;
    apply(keyer, s);
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &premultiplied));
    s.unpremultiplyResult = true;
    apply(keyer, s);
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &straight));

    const double alpha = NativeShapeTest::at(premultiplied, 1, 1, 3);
    ASSERT_GT(alpha, 0.2);
    ASSERT_LT(alpha, 0.9);
    EXPECT_EQ(alpha, NativeShapeTest::at(straight, 1, 1, 3));
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(NativeShapeTest::at(premultiplied, 1, 1, c), NativeShapeTest::at(straight, 1, 1, c) * alpha, 1e-6) << c;
    }
}

// Gain, balance, both biases, the tonal gains and the clip points with each screen replace, on
// foregrounds in the shadows, midtones and highlights of a blue and a green screen. The colour
// is compared premultiplied, so that a small matte does not magnify float rounding.
TEST_F(NativeScreenKeyerTest, MatteControls)
{
    const double blue[3] = { 0.1, 0.15, 0.7 };
    const double green[3] = { 0.1, 0.7, 0.15 };
    const double fgs[][4] = {
        { 0.05, 0.12, 0.2, 1. },
        { 0.3, 0.35, 0.6, 1. },
        { 0.4, 0.6, 0.35, 1. },
        { 1.2, 1.6, 1.1, 1. },
    };
    const double* screens[] = { blue, green };
    for (const double* screen : screens) {
        for (const double* fg : fgs) {
            std::ostringstream base;
            base << "screen (" << screen[0] << ", " << screen[1] << ", " << screen[2] << "), fg (" << fg[0] << ", " << fg[1] << ", " << fg[2] << ")";
            const auto fresh = [&]() {
                KeySettings k;
                std::copy(screen, screen + 3, k.screenColor);
                k.unpremultiplyResult = false;

                return k;
            };
            KeySettings s = fresh();
            for (double balance : { 0.05, 0.5, 0.95 }) {
                s.screenBalance = balance;
                s.screenGain = 1.3;
                std::ostringstream what;
                what << base.str() << ", balance " << balance;
                expectConstantKey(s, fg, NULL, NULL, what.str());
            }
            s = fresh();
            s.alphaBias[0] = 0.4;
            s.alphaBias[1] = 0.55;
            s.alphaBias[2] = 0.6;
            expectConstantKey(s, fg, NULL, NULL, base.str() + ", alpha bias");
            s.useAlphaBiasForDespill = false;
            s.despillBias[0] = 0.6;
            s.despillBias[1] = 0.45;
            s.despillBias[2] = 0.5;
            expectConstantKey(s, fg, NULL, NULL, base.str() + ", despill bias");
            s = fresh();
            s.midtonesAt = 0.3;
            s.shadowGain = 2.;
            s.midtonesGain = 0.5;
            s.highlightsGain = 1.5;
            expectConstantKey(s, fg, NULL, NULL, base.str() + ", tuning");
            for (int replace = eReplaceNone; replace <= eReplaceSoftColor; ++replace) {
                s = fresh();
                s.clipBlack = 0.1;
                s.clipWhite = 0.6;
                s.screenReplace = replace;
                s.screenReplaceColor[0] = 0.9;
                s.screenReplaceColor[1] = 0.2;
                s.screenReplaceColor[2] = 0.4;
                expectConstantKey(s, fg, NULL, NULL, base.str() + ", clip, screen replace " + kReplaceIds[replace]);
            }
        }
    }

    // A higher gain keys more.
    double w[3];
    workingLuma(w);
    const double fg[4] = { 0.3, 0.35, 0.6, 1. };
    KeySettings s;
    std::copy(blue, blue + 3, s.screenColor);
    double plain[4];
    double gained[4];
    referenceKey(s, w, fg, NULL, NULL, NULL, plain);
    s.screenGain = 1.5;
    referenceKey(s, w, fg, NULL, NULL, NULL, gained);
    EXPECT_LT(gained[3], plain[3] - 0.05);
}

// A connected Screen input replaces Screen Color per pixel: a ramped clean plate keys a flat
// foreground to a matte that follows the ramp, while Screen Color alone would key nothing.
TEST_F(NativeScreenKeyerTest, ScreenInputOverridesScreenColor)
{
    NativeShapeTest::resetProject(getApp(), 16, 8);
    const double fg[4] = { 0.1, 0.6, 0.15, 1. };
    NodePtr source = makeConstant(std::vector<double>(fg, fg + 4));
    NodePtr cleanPlate = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    ASSERT_TRUE(bool(source) && bool(cleanPlate));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamPoint0, { 0., 4. }));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamPoint1, { 16., 4. }));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamColor0, { 0.05, 0.7, 0.1, 1. }));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamColor1, { 0.1, 1.2, 0.2, 1. }));
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(keyer));
    KeySettings s;
    s.screenColor[0] = 0.8;
    s.screenColor[1] = 0.1;
    s.screenColor[2] = 0.1;
    s.unpremultiplyResult = false;
    apply(keyer, s);

    double w[3];
    workingLuma(w);
    double unkeyed[4];
    referenceKey(s, w, fg, NULL, NULL, NULL, unkeyed);
    ASSERT_EQ(1., unkeyed[3]);

    connectNodes(cleanPlate, keyer, kScreenKeyerInputScreen, true);
    const RectI window(0, 0, 16, 8);
    RenderedPlane screenPixels;
    ASSERT_TRUE(NativeShapeTest::renderRgba(cleanPlate, window, &screenPixels));
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
    for (int x = window.x1; x < window.x2; ++x) {
        double screen[3];
        for (int c = 0; c < 3; ++c) {
            screen[c] = NativeShapeTest::at(screenPixels, x, 3, c);
        }
        double expected[4];
        referenceKey(s, w, fg, screen, NULL, NULL, expected);
        expectPixel(out, x, 3, expected, "Screen input");
    }
    EXPECT_GT(NativeShapeTest::at(out, 15, 3, 3) - NativeShapeTest::at(out, 0, 3, 3), 0.2f);
}

// Each mask component, read from mask inputs whose values lie inside and outside [0, 1]: the
// inside mask raises the matte with each replace mode, the outside mask caps it, and the
// outside mask wins where both are full.
TEST_F(NativeScreenKeyerTest, InsideAndOutsideMasks)
{
    const double screenFg[4] = { 0.1, 0.7, 0.15, 1. };
    const double opaqueFg[4] = { 0.6, 0.5, 0.3, 1. };
    const double partialFg[4] = { 0.3, 0.6, 0.3, 1. };
    const double masks[][4] = {
        { 0.5, 0.5, 0.5, 0.8 },
        { 0.2, 0.9, 0.1, 0.3 },
        { 2., 2., 2., 1.5 },
        { -1., -1., -1., -0.5 },
    };
    const auto keyed = [](KeySettings* s) {
        s->screenColor[0] = 0.1;
        s->screenColor[1] = 0.7;
        s->screenColor[2] = 0.15;
        s->unpremultiplyResult = false;
    };
    for (const double* mask : masks) {
        for (int component = eComponentNone; component <= eComponentInvertedAlpha; ++component) {
            std::ostringstream what;
            what << kComponentIds[component] << ", mask (" << mask[0] << ", " << mask[1] << ", " << mask[2] << ", " << mask[3] << ")";
            KeySettings s;
            keyed(&s);
            s.insideComponent = component;
            for (int replace = eReplaceNone; replace <= eReplaceSoftColor; ++replace) {
                s.insideReplace = replace;
                s.insideReplaceColor[0] = 0.9;
                s.insideReplaceColor[1] = 0.2;
                s.insideReplaceColor[2] = 0.4;
                expectConstantKey(s, screenFg, mask, NULL, "inside " + what.str() + ", replace " + kReplaceIds[replace]);
            }
            s = KeySettings();
            keyed(&s);
            s.outsideComponent = component;
            expectConstantKey(s, opaqueFg, NULL, mask, "outside " + what.str());
            expectConstantKey(s, partialFg, NULL, mask, "outside partial " + what.str());
        }
    }

    const double full[4] = { 1., 1., 1., 1. };
    KeySettings s;
    keyed(&s);
    s.insideComponent = eComponentAlpha;
    s.outsideComponent = eComponentAlpha;
    double w[3];
    workingLuma(w);
    double expected[4];
    referenceKey(s, w, screenFg, NULL, full, full, expected);
    EXPECT_EQ(0., expected[3]);
    expectConstantKey(s, screenFg, full, full, "both masks full");
}

// Source Alpha: Ignore leaves the key alone, Add To Inside Mask raises the matte to the Source's
// alpha with each replace mode, and Normal multiplies matte and colour by it. Alphas outside
// [0, 1] are read clamped.
TEST_F(NativeScreenKeyerTest, SourceAlpha)
{
    const double alphas[] = { 0., 0.4, 1., 1.6, -0.3 };
    const double rgbs[][3] = {
        { 0.1, 0.7, 0.15 },
        { 0.3, 0.6, 0.3 },
        { 0.6, 0.5, 0.3 },
    };
    for (const double* rgb : rgbs) {
        for (double a : alphas) {
            const double fg[4] = { rgb[0], rgb[1], rgb[2], a };
            for (int mode = eSourceAlphaIgnore; mode <= eSourceAlphaNormal; ++mode) {
                for (int replace = eReplaceNone; replace <= eReplaceSoftColor; ++replace) {
                    KeySettings s;
                    s.screenColor[0] = 0.1;
                    s.screenColor[1] = 0.7;
                    s.screenColor[2] = 0.15;
                    s.unpremultiplyResult = false;
                    s.sourceAlpha = mode;
                    s.insideReplace = replace;
                    s.insideReplaceColor[0] = 0.2;
                    s.insideReplaceColor[1] = 0.3;
                    s.insideReplaceColor[2] = 0.8;
                    std::ostringstream what;
                    what << kSourceAlphaIds[mode] << ", replace " << kReplaceIds[replace] << ", fg (" << rgb[0] << ", " << rgb[1] << ", " << rgb[2] << ", " << a << ")";
                    expectConstantKey(s, fg, NULL, NULL, what.str());
                }
            }
        }
    }

    double w[3];
    workingLuma(w);
    const double fg[4] = { 0.1, 0.7, 0.15, 0.4 };
    KeySettings s;
    s.screenColor[0] = 0.1;
    s.screenColor[1] = 0.7;
    s.screenColor[2] = 0.15;
    double expected[4];
    referenceKey(s, w, fg, NULL, NULL, NULL, expected);
    EXPECT_NEAR(0., expected[3], 1e-12);
    s.sourceAlpha = eSourceAlphaAddToInside;
    referenceKey(s, w, fg, NULL, NULL, NULL, expected);
    EXPECT_NEAR(0.4, expected[3], 1e-12);
}

TEST_F(NativeScreenKeyerTest, HostMaskAndMixBlendTheKey)
{
    const double fg[4] = { 0.3, 0.6, 0.25, 1. };
    NodePtr source = makeConstant(std::vector<double>(fg, fg + 4));
    NodePtr mask = makeConstant({ 0., 0., 0., 0.25 });
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(source) && bool(mask) && bool(keyer));
    connectNodes(mask, keyer, kScreenKeyerInputMask, true);
    KnobChannelSelect* maskChannel = dynamic_cast<KnobChannelSelect*>(keyer->getKnobByName("maskChannel_Mask").get());
    ASSERT_TRUE(maskChannel != NULL);
    maskChannel->set("rgba.A");
    ASSERT_TRUE(setKnobValues(keyer, "enableMask_Mask", { 1. }));
    KeySettings s;
    s.screenColor[1] = 0.8;
    s.screenColor[2] = 0.1;
    apply(keyer, s);
    double w[3];
    workingLuma(w);
    double keyed[4];
    referenceKey(s, w, fg, NULL, NULL, NULL, keyed);
    ASSERT_GT(std::abs(keyed[3] - 1.), 0.1);
    const auto blend = [&](double amount, double* out) {
        for (int c = 0; c < 4; ++c) {
            out[c] = fg[c] + amount * (keyed[c] - fg[c]);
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

TEST_F(NativeScreenKeyerTest, DirectAndScheduledAgreeWithNoUnplannedPull)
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
    connectNodes(screen, keyer, kScreenKeyerInputScreen, true);
    connectNodes(inside, keyer, kScreenKeyerInputInsideMask, true);
    connectNodes(outside, keyer, kScreenKeyerInputOutsideMask, true);
    connectNodes(mask, keyer, kScreenKeyerInputMask, true);
    ASSERT_TRUE(setKnobValues(keyer, "enableMask_Mask", { 1. }));
    KeySettings s;
    s.screenGain = 1.2;
    s.clipBlack = 0.05;
    s.clipWhite = 0.9;
    s.insideComponent = eComponentLuminance;
    s.outsideComponent = eComponentAlpha;
    s.sourceAlpha = eSourceAlphaAddToInside;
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
