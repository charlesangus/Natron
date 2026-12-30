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
const char* const kViewIds[] = { "source", "sourceAlpha", "screenMatte", "insideMask", "outsideMask", "combinedMatte", "status", "intermediateResult", "finalResult" };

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

enum {
    eViewSource = 0,
    eViewSourceAlpha,
    eViewScreenMatte,
    eViewInsideMask,
    eViewOutsideMask,
    eViewCombinedMatte,
    eViewStatus,
    eViewIntermediateResult,
    eViewFinalResult,
    eViewCount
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
        : unpremultiplyResult(false)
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

double
clipMatte(const KeySettings& s,
          double matte)
{
    if (matte <= s.clipBlack) {
        return 0.;
    }
    if (matte >= s.clipWhite) {
        return 1.;
    }

    return (matte - s.clipBlack) / (s.clipWhite - s.clipBlack);
}

// The key as the node's documentation states it, in double. fg is the Source's RGBA; screen is
// null for Screen Color; inside and outside are the mask inputs' RGBA, null when unconnected.
// spatialMatte, when given, is the matte after the spatial steps, which stands for the clip.
void
referenceKey(const KeySettings& s,
             const double w[3],
             const double fg[4],
             const double* screenIn,
             const double* inside,
             const double* outside,
             double out[4],
             const double* spatialMatte = NULL)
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

    const double clipped = spatialMatte ? *spatialMatte : clipMatte(s, matte);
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

// The screen matte after the clip, before the masks.
double
referenceScreenMatte(const KeySettings& s,
                     const double w[3],
                     const double fg[4],
                     const double* screenIn)
{
    const double* screen = screenIn ? screenIn : s.screenColor;
    const double amount = screenAmount(fg, screen, s.alphaBias, s.screenBalance);

    return clipMatte(s, 1. - s.screenGain * tonalGain(s, luma(w, fg)) * amount);
}

// The view's output as the node's documentation states it, for a Source with alpha. The arguments
// are referenceKey()'s.
void
referenceView(int view,
              const KeySettings& s,
              const double w[3],
              const double fg[4],
              const double* screen,
              const double* inside,
              const double* outside,
              double out[4])
{
    double value = 0.;
    double key[4];

    switch (view) {
    case eViewSource:
        std::copy(fg, fg + 4, out);

        return;
    case eViewIntermediateResult:
        std::copy(fg, fg + 3, out);
        out[3] = referenceScreenMatte(s, w, fg, screen);

        return;
    case eViewSourceAlpha:
        value = unit(fg[3]);
        break;
    case eViewScreenMatte:
        value = referenceScreenMatte(s, w, fg, screen);
        break;
    case eViewInsideMask:
        value = inside ? maskValue(s.insideComponent, w, inside) : 0.;
        if (s.sourceAlpha == eSourceAlphaAddToInside) {
            value = (std::max)(value, unit(fg[3]));
        }
        break;
    case eViewOutsideMask:
        value = outside ? maskValue(s.outsideComponent, w, outside) : 0.;
        break;
    case eViewCombinedMatte:
        referenceKey(s, w, fg, screen, inside, outside, key);
        value = key[3];
        break;
    case eViewStatus:
        referenceKey(s, w, fg, screen, inside, outside, key);
        value = (key[3] <= 0.) ? 0. : ((key[3] >= 1.) ? 1. : 0.5);
        break;
    default:
        referenceKey(s, w, fg, screen, inside, outside, out);

        return;
    }
    std::fill(out, out + 4, value);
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

const char* const kSpatialKnobs[] = {
    kScreenKeyerParamScreenPreblur, kScreenKeyerParamClipRollback, kScreenKeyerParamScreenDilate,
    kScreenKeyerParamScreenSoftness, kScreenKeyerParamScreenDespotBlack, kScreenKeyerParamScreenDespotWhite
};

// Every pixel of a and b, the same window, bit for bit the same except where differs(x, y).
template <typename DIFFERS>
void
expectSameExcept(const RenderedPlane& a,
                 const RenderedPlane& b,
                 DIFFERS differs,
                 const std::string& what)
{
    const RectI& w = a.window;
    int mismatches = 0;
    for (int y = w.y1; y < w.y2; ++y) {
        for (int x = w.x1; x < w.x2; ++x) {
            if (differs(x, y)) {
                continue;
            }
            for (int c = 0; c < 4; ++c) {
                if (!NativeShapeTest::sameBits(NativeShapeTest::at(a, x, y, c), NativeShapeTest::at(b, x, y, c)) && (++mismatches <= 5)) {
                    ADD_FAILURE() << what << ": pixel (" << x << ", " << y << ") channel " << c << ": " << NativeShapeTest::at(a, x, y, c) << " != " << NativeShapeTest::at(b, x, y, c);
                }
            }
        }
    }
    EXPECT_EQ(0, mismatches) << what;
}

// The Chebyshev distance from (x, y) to the nearest pixel of box, 0 inside it.
int
distanceTo(const RectI& box,
           int x,
           int y)
{
    const int dx = (std::max)((std::max)(box.x1 - x, x - (box.x2 - 1)), 0);
    const int dy = (std::max)((std::max)(box.y1 - y, y - (box.y2 - 1)), 0);

    return (std::max)(dx, dy);
}

// The Chebyshev distance from (x, y) to box's edge: to the nearest pixel outside box from inside,
// to the nearest pixel inside from outside.
int
distanceToEdge(const RectI& box,
               int x,
               int y)
{
    if (!box.contains(x, y)) {
        return distanceTo(box, x, y);
    }

    return (std::min)((std::min)(x - box.x1, box.x2 - 1 - x), (std::min)(y - box.y1, box.y2 - 1 - y)) + 1;
}

const RectI kPlateWindow(0, 0, 16, 8);
const double kPlateScreen[3] = { 0.05, 0.7, 0.1 };
const double kPlateFg[3] = { 0.6, 0.4, 0.3 };

// The synthetic greenscreen plate keyed by a keyer, with the pixels the keyer reads.
struct PlateKeyer {
    NodePtr plate;
    NodePtr keyer;
    // The plate's region of definition, the only pixels the keyer has an image for.
    RectI region;
    RenderedPlane pixels;
    bool masks;
    RenderedPlane insidePixels;
    RenderedPlane outsidePixels;

    PlateKeyer()
        : masks(false)
    {
    }
};

// Plate keyed with the plate's own screen colour.
KeySettings
plateSettings()
{
    KeySettings s;

    std::copy(kPlateScreen, kPlateScreen + 3, s.screenColor);

    return s;
}

// The colour knob holds at most DBL_MAX, which the node reads as a float infinity.
const double kInfinite = DBL_MAX;

struct ProblemPixel {
    const char* name;
    double rgba[4];
};

// Infinities in and out of a green screen's primary, opposed infinities, and float max alone and
// against its negative. NaN comes from a parity source instead: a knob does not keep a NaN.
const ProblemPixel kProblemPixels[] = {
    { "infinite red", { kInfinite, 0.5, 0.2, 1. } },
    { "negative infinite green", { 0.3, -kInfinite, 0.2, 1. } },
    { "infinite green", { 0.2, kInfinite, 0.1, 1. } },
    { "infinite white", { kInfinite, kInfinite, kInfinite, 1. } },
    { "negative infinite white", { -kInfinite, -kInfinite, -kInfinite, 1. } },
    { "infinite alpha", { 0.3, 0.6, 0.2, kInfinite } },
    { "float max white", { FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX } },
    { "float max opposed", { FLT_MAX, 0., -FLT_MAX, 0.5 } },
    { "float max green", { 0., FLT_MAX, -FLT_MAX, 1. } },
    { "float max blue", { -FLT_MAX, -FLT_MAX, FLT_MAX, 1. } },
    { "negative float max", { -FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX } },
};

const double kGreenScreen[3] = { 0.1, 0.8, 0.1 };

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
// ordinary pixels key near the sign changes of the saturation, where float and double disagree.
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

    // A Constant of colour keyed against a Screen input that is a Rectangle of the same colour
    // over hole: the screen matte is 0 in the hole and 1 elsewhere, where the Screen input has no
    // image.
    void makeHoleKeyer(const double colour[3],
                       const RectI& hole,
                       NodePtr* keyer)
    {
        NodePtr source = makeConstant(rgba(colour));
        NodePtr screen = createNode(QString::fromUtf8(PLUGINID_NATRON_RECTANGLE), PLUGIN_MAJOR_NATRON_RECTANGLE);
        ASSERT_TRUE(bool(source) && bool(screen));
        ASSERT_TRUE(setKnobValues(screen, kNativeGeneratorParamBottomLeft, { (double)hole.x1, (double)hole.y1 }));
        ASSERT_TRUE(setKnobValues(screen, kNativeGeneratorParamSize, { (double)hole.width(), (double)hole.height() }));
        ASSERT_TRUE(setKnobValues(screen, kShapeParamColor1, rgba(colour)));
        *keyer = makeKeyer(source);
        ASSERT_TRUE(bool(*keyer));
        connectNodes(screen, *keyer, kScreenKeyerInputScreen, true);
    }

    // The hole keyer's output, colour outside the hole and black in it, keyed again by keyer: with
    // Screen Color set to colour, a matte of 1 in the hole and 0 around it.
    void makeChainedKeyer(const double colour[3],
                          const RectI& hole,
                          NodePtr* plate,
                          NodePtr* keyer)
    {
        makeHoleKeyer(colour, hole, plate);
        ASSERT_TRUE(bool(*plate));
        *keyer = makeKeyer(*plate);
        ASSERT_TRUE(bool(*keyer));
    }

    // A rectangle of kPlateFg over a border of kPlateScreen with a linear falloff, as in
    // GreenscreenPlate, with the given alphas, keyed by a fresh keyer. With masks, a horizontal
    // grey ramp feeds the Inside Mask and a vertical alpha ramp the Outside Mask, both running
    // past [0, 1].
    void makePlateKeyer(double fgAlpha,
                        double screenAlpha,
                        bool masks,
                        PlateKeyer* p)
    {
        NativeShapeTest::resetProject(getApp(), kPlateWindow.width(), kPlateWindow.height());
        p->plate = createNode(QString::fromUtf8(PLUGINID_NATRON_RECTANGLE), PLUGIN_MAJOR_NATRON_RECTANGLE);
        ASSERT_TRUE(bool(p->plate));
        ASSERT_TRUE(setKnobValues(p->plate, kNativeGeneratorParamBottomLeft, { 4.25, 2. }));
        ASSERT_TRUE(setKnobValues(p->plate, kNativeGeneratorParamSize, { 8., 4. }));
        ASSERT_TRUE(setKnobValue(p->plate, kShapeParamFalloff, "linear"));
        ASSERT_TRUE(setKnobValues(p->plate, kShapeParamColor0, rgba(kPlateScreen, screenAlpha)));
        ASSERT_TRUE(setKnobValues(p->plate, kShapeParamColor1, rgba(kPlateFg, fgAlpha)));
        p->keyer = makeKeyer(p->plate);
        ASSERT_TRUE(bool(p->keyer));
        ASSERT_TRUE(NativeShapeTest::renderRgba(p->plate, kPlateWindow, &p->pixels));

        const EffectInstancePtr effect = p->plate->getEffectInstance();
        RectD rod;
        bool isProjectFormat = false;
        ASSERT_EQ(eStatusOK, effect->getRegionOfDefinition_public(effect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat));
        p->region = rod.toPixelEnclosing(0, 1.).intersect(kPlateWindow);
        ASSERT_FALSE(p->region.isNull());

        p->masks = masks;
        if (!masks) {
            return;
        }
        NodePtr inside = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
        NodePtr outside = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
        ASSERT_TRUE(bool(inside) && bool(outside));
        ASSERT_TRUE(setKnobValues(inside, kRampParamPoint0, { 0., 4. }));
        ASSERT_TRUE(setKnobValues(inside, kRampParamPoint1, { 16., 4. }));
        ASSERT_TRUE(setKnobValues(inside, kRampParamColor0, { -0.5, -0.5, -0.5, 1. }));
        ASSERT_TRUE(setKnobValues(inside, kRampParamColor1, { 1.5, 1.5, 1.5, 1. }));
        ASSERT_TRUE(setKnobValues(outside, kRampParamPoint0, { 8., 0. }));
        ASSERT_TRUE(setKnobValues(outside, kRampParamPoint1, { 8., 8. }));
        ASSERT_TRUE(setKnobValues(outside, kRampParamColor0, { 0., 0., 0., -0.3 }));
        ASSERT_TRUE(setKnobValues(outside, kRampParamColor1, { 0., 0., 0., 1.2 }));
        connectNodes(inside, p->keyer, kScreenKeyerInputInsideMask, true);
        connectNodes(outside, p->keyer, kScreenKeyerInputOutsideMask, true);
        ASSERT_TRUE(NativeShapeTest::renderRgba(inside, kPlateWindow, &p->insidePixels));
        ASSERT_TRUE(NativeShapeTest::renderRgba(outside, kPlateWindow, &p->outsidePixels));
    }

    // Renders the plate keyer in view with s and checks every pixel of the plate's region against
    // referenceView(), except where skip(final alpha) holds. Returns the pixels checked.
    int expectViewOnPlate(const PlateKeyer& p,
                          int view,
                          const KeySettings& s,
                          const std::function<bool(double)>& skip,
                          const std::string& what)
    {
        apply(p.keyer, s);
        EXPECT_TRUE(setKnobValue(p.keyer, kScreenKeyerParamView, kViewIds[view]));
        double w[3];
        workingLuma(w);
        RenderedPlane out;
        if (!NativeShapeTest::renderRgba(p.keyer, kPlateWindow, &out)) {
            ADD_FAILURE() << what << ": render failed";

            return 0;
        }
        int checked = 0;
        for (int y = p.region.y1; y < p.region.y2; ++y) {
            for (int x = p.region.x1; x < p.region.x2; ++x) {
                double fg[4];
                double inside[4];
                double outside[4];
                for (int c = 0; c < 4; ++c) {
                    fg[c] = NativeShapeTest::at(p.pixels, x, y, c);
                    inside[c] = p.masks ? NativeShapeTest::at(p.insidePixels, x, y, c) : 0.;
                    outside[c] = p.masks ? NativeShapeTest::at(p.outsidePixels, x, y, c) : 0.;
                }
                const double* insideIn = p.masks ? inside : NULL;
                const double* outsideIn = p.masks ? outside : NULL;
                double key[4];
                referenceKey(s, w, fg, NULL, insideIn, outsideIn, key);
                if (skip && skip(key[3])) {
                    continue;
                }
                double expected[4];
                referenceView(view, s, w, fg, NULL, insideIn, outsideIn, expected);
                expectPixel(out, x, y, expected, what);
                ++checked;
            }
        }

        return checked;
    }

    void setSpatial(const NodePtr& keyer,
                    const char* name,
                    double value)
    {
        ASSERT_TRUE(setKnobValues(keyer, name, { value }));
    }

    void clearSpatial(const NodePtr& keyer)
    {
        for (const char* name : kSpatialKnobs) {
            setSpatial(keyer, name, 0.);
        }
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
        const RectI window = paritySourceWindow(parity, kTime, 0);
        setParitySourceNonFinite(parity, RectI(10, 8, 22, 18));
        NodePtr parityKeyer = makeKeyer(parity);
        ASSERT_TRUE(bool(parityKeyer));
        apply(parityKeyer, s);
        if (HasFatalFailure()) {
            return;
        }
        checkKeyedPixels(parity, parityKeyer, window, "parity source", counted);

        EXPECT_GT(nonFiniteCount, 0) << "no infinite or NaN pixel reached the keyer";
        EXPECT_GT(nanCount, 0) << "no NaN pixel reached the keyer";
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
        { kScreenKeyerParamUnpremultiplyResult, false },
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

// With every spatial knob back at 0, or at a size below one pixel, the render is the point render
// bit for bit.
TEST_F(NativeScreenKeyerTest, SpatialStepsAtZeroAreThePointRender)
{
    NativeShapeTest::resetProject(getApp(), 40, 32);
    const double colour[3] = { 0.05, 0.7, 0.1 };
    const RectI hole(16, 12, 24, 20);
    const RectI window(4, 4, 36, 28);
    NodePtr keyer;
    makeHoleKeyer(colour, hole, &keyer);
    ASSERT_TRUE(bool(keyer));
    KeySettings s;
    s.clipBlack = 0.1;
    s.clipWhite = 0.9;
    apply(keyer, s);
    RenderedPlane point;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &point));

    for (const char* name : kSpatialKnobs) {
        setSpatial(keyer, name, 2.);
        RenderedPlane on;
        ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &on));
        setSpatial(keyer, name, 0.);
        RenderedPlane off;
        ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &off));
        EXPECT_TRUE(NativeShapeTest::sameAsWhole(off, point)) << name;
    }

    const double belowOnePixel[] = { 0.04, 0., 0., 0.04, 0.9, 0.9 };
    for (std::size_t i = 0; i < sizeof(kSpatialKnobs) / sizeof(kSpatialKnobs[0]); ++i) {
        setSpatial(keyer, kSpatialKnobs[i], belowOnePixel[i]);
    }
    RenderedPlane small;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &small));
    EXPECT_TRUE(NativeShapeTest::sameAsWhole(small, point));
}

// Despot Black fills a one-pixel hole in an opaque matte and leaves the rest alone; Despot White
// leaves that hole. On a one-pixel opaque speck in a transparent matte the roles swap.
TEST_F(NativeScreenKeyerTest, DespotRemovesOnlyItsSpeck)
{
    NativeShapeTest::resetProject(getApp(), 40, 32);
    const double colour[3] = { 0.05, 0.7, 0.1 };
    const RectI speck(20, 16, 21, 17);
    const RectI window(8, 8, 32, 24);
    const auto isSpeck = [&](int x, int y) {
        return speck.contains(x, y);
    };

    NodePtr hole;
    makeHoleKeyer(colour, speck, &hole);
    ASSERT_TRUE(bool(hole));
    RenderedPlane base;
    ASSERT_TRUE(NativeShapeTest::renderRgba(hole, window, &base));
    ASSERT_LT(NativeShapeTest::at(base, 20, 16, 3), 1e-4f);
    ASSERT_GT(NativeShapeTest::at(base, 19, 16, 3), 0.9999f);

    setSpatial(hole, kScreenKeyerParamScreenDespotWhite, 1.);
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(hole, window, &out));
    expectSameExcept(out, base, [](int, int) { return false; }, "despot white on a hole");
    setSpatial(hole, kScreenKeyerParamScreenDespotWhite, 0.);
    setSpatial(hole, kScreenKeyerParamScreenDespotBlack, 1.);
    ASSERT_TRUE(NativeShapeTest::renderRgba(hole, window, &out));
    EXPECT_NEAR(1., NativeShapeTest::at(out, 20, 16, 3), 1e-6);
    expectSameExcept(out, base, isSpeck, "despot black on a hole");

    NodePtr plate;
    NodePtr keyer;
    makeChainedKeyer(colour, speck, &plate, &keyer);
    ASSERT_TRUE(bool(keyer));
    KeySettings s;
    std::copy(colour, colour + 3, s.screenColor);
    apply(keyer, s);
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &base));
    ASSERT_GT(NativeShapeTest::at(base, 20, 16, 3), 0.9999f);
    ASSERT_LT(NativeShapeTest::at(base, 19, 16, 3), 1e-4f);

    setSpatial(keyer, kScreenKeyerParamScreenDespotBlack, 1.);
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
    expectSameExcept(out, base, [](int, int) { return false; }, "despot black on a speck");
    setSpatial(keyer, kScreenKeyerParamScreenDespotBlack, 0.);
    setSpatial(keyer, kScreenKeyerParamScreenDespotWhite, 1.);
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
    EXPECT_NEAR(0., NativeShapeTest::at(out, 20, 16, 3), 1e-6);
    expectSameExcept(out, base, isSpeck, "despot white on a speck");
}

// Dilate moves the hole's edges by its amount: whole pixels exactly, a fraction as a blend
// towards one pixel more. Pixels beyond its reach are untouched.
TEST_F(NativeScreenKeyerTest, DilateMovesTheEdge)
{
    NativeShapeTest::resetProject(getApp(), 40, 32);
    const double colour[3] = { 0.05, 0.7, 0.1 };
    const RectI hole(16, 12, 24, 20);
    const RectI window(4, 4, 36, 28);
    NodePtr keyer;
    makeHoleKeyer(colour, hole, &keyer);
    ASSERT_TRUE(bool(keyer));
    RenderedPlane base;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &base));
    const int y = 16;

    struct Case {
        double dilate;
        int x;
        double alpha;
    };
    // Growing the matte shrinks the hole, and shrinking it grows the hole.
    const Case cases[] = {
        { 2., 17, 1. },
        { 2., 18, 0. },
        { 2., 21, 0. },
        { 2., 22, 1. },
        { -2., 13, 1. },
        { -2., 14, 0. },
        { -2., 25, 0. },
        { -2., 26, 1. },
        { 1.5, 16, 1. },
        { 1.5, 17, 0.5 },
        { 1.5, 18, 0. },
        { 1.5, 22, 0.5 },
        { 1.5, 23, 1. },
        { -1.25, 14, 0.75 },
        { -1.25, 15, 0. },
        { -1.25, 24, 0. },
        { -1.25, 25, 0.75 },
    };
    double current = 0.;
    RenderedPlane out;
    for (const Case& c : cases) {
        if (c.dilate != current) {
            current = c.dilate;
            setSpatial(keyer, kScreenKeyerParamScreenDilate, current);
            ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
            const int reach = (int)std::ceil(std::abs(current));
            std::ostringstream what;
            what << "dilate " << current;
            expectSameExcept(out, base, [&](int x, int yy) { return distanceToEdge(hole, x, yy) <= reach; }, what.str());
        }
        EXPECT_NEAR(c.alpha, NativeShapeTest::at(out, c.x, y, 3), 1e-6) << "dilate " << c.dilate << " at x " << c.x;
    }
}

// Softness blurs the matte across the edge and leaves the matte away from it.
TEST_F(NativeScreenKeyerTest, SoftnessBlursTheMatte)
{
    NativeShapeTest::resetProject(getApp(), 40, 32);
    const double colour[3] = { 0.05, 0.7, 0.1 };
    // Tall enough that row 16 is beyond the blur's reach of the top and bottom edges.
    const RectI hole(16, 10, 24, 22);
    const RectI window(4, 4, 36, 28);
    NodePtr keyer;
    makeHoleKeyer(colour, hole, &keyer);
    ASSERT_TRUE(bool(keyer));
    RenderedPlane base;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &base));
    setSpatial(keyer, kScreenKeyerParamScreenSoftness, 3.);
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));

    // sigma = 3 / 2.4 reads ceil(3 sigma) = 4 pixels each side.
    const int reach = 4;
    const float outside = NativeShapeTest::at(out, 15, 16, 3);
    const float inside = NativeShapeTest::at(out, 16, 16, 3);
    EXPECT_GT(outside, 0.5f);
    EXPECT_LT(outside, 0.99f);
    EXPECT_GT(inside, 0.01f);
    EXPECT_LT(inside, 0.5f);
    EXPECT_NEAR(1., outside + inside, 1e-5);
    for (int yy = window.y1; yy < window.y2; ++yy) {
        for (int x = window.x1; x < window.x2; ++x) {
            if (distanceToEdge(hole, x, yy) > reach) {
                EXPECT_NEAR(NativeShapeTest::at(base, x, yy, 3), NativeShapeTest::at(out, x, yy, 3), 1e-6) << "(" << x << ", " << yy << ")";
            }
        }
    }
}

// Preblur softens the matte, and the colour is still the despill of the unblurred Source measured
// against that matte.
TEST_F(NativeScreenKeyerTest, PreblurShapesOnlyTheMatte)
{
    NativeShapeTest::resetProject(getApp(), 40, 32);
    const double fg[3] = { 0.3, 0.6, 0.25 };
    const RectI hole(16, 12, 24, 20);
    const RectI window(4, 4, 36, 28);
    NodePtr plate;
    NodePtr keyer;
    makeChainedKeyer(fg, hole, &plate, &keyer);
    ASSERT_TRUE(bool(keyer));
    KeySettings s;
    s.unpremultiplyResult = false;
    s.screenColor[0] = 0.05;
    s.screenColor[1] = 0.7;
    s.screenColor[2] = 0.1;
    apply(keyer, s);
    RenderedPlane platePixels;
    ASSERT_TRUE(NativeShapeTest::renderRgba(plate, window, &platePixels));
    RenderedPlane base;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &base));
    setSpatial(keyer, kScreenKeyerParamScreenPreblur, 3.);
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));

    double w[3];
    workingLuma(w);
    int changed = 0;
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const double alpha = NativeShapeTest::at(out, x, y, 3);
            if (std::abs(alpha - NativeShapeTest::at(base, x, y, 3)) > 0.01) {
                ++changed;
            }
            double pixel[4];
            for (int c = 0; c < 4; ++c) {
                pixel[c] = NativeShapeTest::at(platePixels, x, y, c);
            }
            double expected[4];
            referenceKey(s, w, pixel, NULL, NULL, NULL, expected, &alpha);
            expectPixel(out, x, y, expected, "preblur");
        }
    }
    EXPECT_GT(changed, 0);
    EXPECT_NEAR(NativeShapeTest::at(base, 8, 8, 3), NativeShapeTest::at(out, 8, 8, 3), 1e-5);
}

// Clip Black clears the partial matte around the opaque hole; rollback brings it back within its
// radius of the hole, with a fractional radius blending the next pixel, and nowhere else.
TEST_F(NativeScreenKeyerTest, RollbackRestoresNearTheClippedEdge)
{
    NativeShapeTest::resetProject(getApp(), 40, 32);
    const double fg[3] = { 0.3, 0.6, 0.25 };
    const RectI hole(16, 12, 24, 20);
    const RectI window(4, 4, 36, 28);
    NodePtr plate;
    NodePtr keyer;
    makeChainedKeyer(fg, hole, &plate, &keyer);
    ASSERT_TRUE(bool(keyer));
    KeySettings s;
    s.screenColor[0] = 0.05;
    s.screenColor[1] = 0.7;
    s.screenColor[2] = 0.1;
    apply(keyer, s);
    RenderedPlane unclipped;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &unclipped));
    const double partial = NativeShapeTest::at(unclipped, 8, 16, 3);
    ASSERT_GT(partial, 0.2);
    ASSERT_LT(partial, 0.55);
    ASSERT_GT(NativeShapeTest::at(unclipped, 20, 16, 3), 0.9999f);

    s.clipBlack = 0.6;
    apply(keyer, s);
    RenderedPlane clipped;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &clipped));
    ASSERT_EQ(0.f, NativeShapeTest::at(clipped, 15, 16, 3));

    setSpatial(keyer, kScreenKeyerParamClipRollback, 2.);
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
    EXPECT_NEAR(partial, NativeShapeTest::at(out, 15, 16, 3), 1e-6);
    EXPECT_NEAR(partial, NativeShapeTest::at(out, 14, 16, 3), 1e-6);
    EXPECT_NEAR(partial, NativeShapeTest::at(out, 14, 10, 3), 1e-6);
    EXPECT_EQ(0.f, NativeShapeTest::at(out, 13, 16, 3));
    expectSameExcept(out, clipped, [&](int x, int y) { return distanceTo(hole, x, y) <= 2; }, "rollback 2");

    setSpatial(keyer, kScreenKeyerParamClipRollback, 1.5);
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
    EXPECT_NEAR(partial, NativeShapeTest::at(out, 15, 16, 3), 1e-6);
    EXPECT_NEAR(0.5 * partial, NativeShapeTest::at(out, 14, 16, 3), 1e-6);
    EXPECT_EQ(0.f, NativeShapeTest::at(out, 13, 16, 3));
    expectSameExcept(out, clipped, [&](int x, int y) { return distanceTo(hole, x, y) <= 2; }, "rollback 1.5");
}

// With every step on, a render window inside another gets the same pixels, at full and half
// scale.
TEST_F(NativeScreenKeyerTest, SpatialRenderWindowsAgree)
{
    NativeShapeTest::resetProject(getApp(), 48, 40);
    const double fg[3] = { 0.3, 0.6, 0.25 };
    const RectI hole(18, 14, 30, 24);
    NodePtr plate;
    NodePtr keyer;
    makeChainedKeyer(fg, hole, &plate, &keyer);
    ASSERT_TRUE(bool(keyer));
    KeySettings s;
    s.screenColor[0] = 0.05;
    s.screenColor[1] = 0.7;
    s.screenColor[2] = 0.1;
    s.clipBlack = 0.4;
    s.clipWhite = 0.95;
    apply(keyer, s);
    setSpatial(keyer, kScreenKeyerParamScreenPreblur, 1.5);
    setSpatial(keyer, kScreenKeyerParamClipRollback, 1.3);
    setSpatial(keyer, kScreenKeyerParamScreenDespotBlack, 1.);
    setSpatial(keyer, kScreenKeyerParamScreenDespotWhite, 1.);
    setSpatial(keyer, kScreenKeyerParamScreenDilate, -0.7);
    setSpatial(keyer, kScreenKeyerParamScreenSoftness, 2.);

    const ParityTolerance tolerance = ParityTolerance::iir();
    for (unsigned level = 0; level <= 1; ++level) {
        const int d = 1 << level;
        const RectI whole(0, 0, 48 / d, 40 / d);
        const RectI parts[] = { RectI(16 / d, 12 / d, 26 / d, 20 / d), RectI(0, 0, 20 / d, 16 / d), RectI(25 / d, 18 / d, 48 / d, 40 / d) };
        RenderedPlane all;
        ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, whole, &all, level));
        for (const RectI& part : parts) {
            RenderedPlane piece;
            ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, part, &piece, level));
            int mismatches = 0;
            for (int y = part.y1; y < part.y2; ++y) {
                for (int x = part.x1; x < part.x2; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        const float a = NativeShapeTest::at(all, x, y, c);
                        const float b = NativeShapeTest::at(piece, x, y, c);
                        if (!tolerance.accepts(a, b) && (++mismatches <= 5)) {
                            ADD_FAILURE() << "level " << level << " (" << x << ", " << y << ") channel " << c << ": " << a << " != " << b;
                        }
                    }
                }
            }
            EXPECT_EQ(0, mismatches) << "level " << level;
        }
    }
}

// Past the Source's region the keyer outputs nothing, with every step on; inside it, a uniform
// Source keys to its point matte up to the edge, since the steps repeat the edge pixels.
TEST_F(NativeScreenKeyerTest, SpatialStepsStayInsideTheSourceRegion)
{
    NativeShapeTest::resetProject(getApp(), 32, 24);
    const double fg[3] = { 0.3, 0.6, 0.25 };
    // A Constant, not a Rectangle: Rectangle's region carries a border of colour 0, which the
    // edge replication would repeat as black, so opaque, matte.
    NodePtr plate = makeConstant(rgba(fg));
    ASSERT_TRUE(bool(plate));
    ASSERT_TRUE(setKnobValue(plate, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
    ASSERT_TRUE(setKnobValues(plate, kNativeGeneratorParamBottomLeft, { 8., 6. }));
    ASSERT_TRUE(setKnobValues(plate, kNativeGeneratorParamSize, { 16., 12. }));
    NodePtr keyer = makeKeyer(plate);
    ASSERT_TRUE(bool(keyer));
    KeySettings s;
    s.screenColor[0] = 0.05;
    s.screenColor[1] = 0.7;
    s.screenColor[2] = 0.1;
    apply(keyer, s);
    const RectI window(0, 0, 32, 24);
    const RectI region(8, 6, 24, 18);
    RenderedPlane point;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &point));
    const double partial = NativeShapeTest::at(point, 12, 12, 3);
    ASSERT_GT(partial, 0.2);
    ASSERT_LT(partial, 0.8);

    setSpatial(keyer, kScreenKeyerParamScreenPreblur, 2.);
    setSpatial(keyer, kScreenKeyerParamScreenDespotBlack, 1.);
    setSpatial(keyer, kScreenKeyerParamScreenDilate, 1.5);
    setSpatial(keyer, kScreenKeyerParamScreenSoftness, 2.);
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, window, &out));
    const double transparent[4] = { 0., 0., 0., 0. };
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            if (!region.contains(x, y)) {
                expectPixel(out, x, y, transparent, "outside the source");
            } else {
                EXPECT_NEAR(partial, NativeShapeTest::at(out, x, y, 3), 1e-5) << "(" << x << ", " << y << ")";
            }
        }
    }
}

TEST_F(NativeScreenKeyerTest, SpatialDirectAndScheduledAgreeWithNoUnplannedPull)
{
    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDParitySource));
    NodePtr screen = createNode(QString::fromUtf8(kTestPluginIDParitySource));
    NodePtr inside = createNode(QString::fromUtf8(kTestPluginIDParitySource));
    ASSERT_TRUE(bool(source) && bool(screen) && bool(inside));
    setParitySourceOrigin(screen, 8, 4);
    setParitySourceOrigin(inside, -3, 5);
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(keyer));
    connectNodes(screen, keyer, kScreenKeyerInputScreen, true);
    connectNodes(inside, keyer, kScreenKeyerInputInsideMask, true);
    KeySettings s;
    s.screenGain = 1.2;
    s.clipBlack = 0.05;
    s.clipWhite = 0.9;
    s.insideComponent = eComponentLuminance;
    apply(keyer, s);
    setSpatial(keyer, kScreenKeyerParamScreenPreblur, 1.5);
    setSpatial(keyer, kScreenKeyerParamClipRollback, 1.2);
    setSpatial(keyer, kScreenKeyerParamScreenDespotBlack, 1.);
    setSpatial(keyer, kScreenKeyerParamScreenDespotWhite, 1.);
    setSpatial(keyer, kScreenKeyerParamScreenDilate, -0.6);
    setSpatial(keyer, kScreenKeyerParamScreenSoftness, 1.3);

    std::vector<int> poolSizes;
    poolSizes.push_back(1);
    poolSizes.push_back(4);
    for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
        const RectI window = paritySourceWindow(source, kTime, mipmapLevel);
        std::vector<int> unplannedPulls;
        const RenderMismatch m = renderBothWaysDirect(keyer, kTime, ViewIdx(0), mipmapLevel, window, poolSizes, std::function<void()>(), 1e-4f, &unplannedPulls);
        EXPECT_FALSE(m.any) << "mipmap " << mipmapLevel << ": " << describe(m);
        ASSERT_EQ(poolSizes.size(), unplannedPulls.size());
        for (std::size_t i = 0; i < unplannedPulls.size(); ++i) {
            EXPECT_EQ(0, unplannedPulls[i]) << "mipmap " << mipmapLevel << ", pool " << poolSizes[i];
        }
    }
}

// Unpremultiply Result is enabled in Final Result only, and changes no other view's output.
TEST_F(NativeScreenKeyerTest, UnpremultiplyResultIsForFinalResultOnly)
{
    const double fg[4] = { 0.3, 0.6, 0.25, 1. };
    NodePtr source = makeConstant(std::vector<double>(fg, fg + 4));
    NodePtr keyer = makeKeyer(source);
    ASSERT_TRUE(bool(source) && bool(keyer));
    KnobIPtr unpremultiply = keyer->getKnobByName(kScreenKeyerParamUnpremultiplyResult);
    ASSERT_TRUE(bool(unpremultiply));
    KeySettings s;
    s.screenColor[1] = 0.8;
    s.screenColor[2] = 0.1;
    for (int view = 0; view < eViewCount; ++view) {
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamView, kViewIds[view]));
        EXPECT_EQ(view == eViewFinalResult, unpremultiply->isEnabled(0)) << kViewIds[view];
        if (view == eViewFinalResult) {
            continue;
        }
        RenderedPlane on;
        RenderedPlane off;
        s.unpremultiplyResult = true;
        apply(keyer, s);
        ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &on));
        s.unpremultiplyResult = false;
        apply(keyer, s);
        ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &off));
        EXPECT_TRUE(NativeShapeTest::sameAsWhole(off, on)) << kViewIds[view];
    }
}

// Source outputs the plate as it is, whatever the masks and the spatial steps.
TEST_F(NativeScreenKeyerTest, ViewSource)
{
    PlateKeyer p;
    makePlateKeyer(1., 0.4, true, &p);
    ASSERT_FALSE(HasFatalFailure());
    KeySettings s = plateSettings();
    s.insideComponent = eComponentLuminance;
    s.outsideComponent = eComponentAlpha;
    EXPECT_GT(expectViewOnPlate(p, eViewSource, s, std::function<bool(double)>(), "source"), 0);
    setSpatial(p.keyer, kScreenKeyerParamScreenSoftness, 3.);
    EXPECT_GT(expectViewOnPlate(p, eViewSource, s, std::function<bool(double)>(), "source, softness"), 0);
}

// Source Alpha is the plate's alpha held to [0, 1] in all four channels.
TEST_F(NativeScreenKeyerTest, ViewSourceAlpha)
{
    PlateKeyer p;
    makePlateKeyer(1.4, 0.3, false, &p);
    ASSERT_FALSE(HasFatalFailure());
    ASSERT_GT(NativeShapeTest::at(p.pixels, 8, 4, 3), 1.f);
    EXPECT_GT(expectViewOnPlate(p, eViewSourceAlpha, plateSettings(), std::function<bool(double)>(), "source alpha"), 0);
}

// Screen Matte is the clipped matte before the masks; with a spatial step on, it is the matte
// after the step, which with no mask is Final Result's alpha.
TEST_F(NativeScreenKeyerTest, ViewScreenMatte)
{
    PlateKeyer p;
    makePlateKeyer(1., 1., true, &p);
    ASSERT_FALSE(HasFatalFailure());
    KeySettings s = plateSettings();
    s.clipBlack = 0.1;
    s.clipWhite = 0.8;
    s.insideComponent = eComponentLuminance;
    s.outsideComponent = eComponentAlpha;
    s.sourceAlpha = eSourceAlphaNormal;
    EXPECT_GT(expectViewOnPlate(p, eViewScreenMatte, s, std::function<bool(double)>(), "screen matte"), 0);

    s.insideComponent = eComponentNone;
    s.outsideComponent = eComponentNone;
    s.sourceAlpha = eSourceAlphaIgnore;
    apply(p.keyer, s);
    setSpatial(p.keyer, kScreenKeyerParamScreenSoftness, 2.);
    RenderedPlane matte;
    RenderedPlane result;
    ASSERT_TRUE(setKnobValue(p.keyer, kScreenKeyerParamView, "screenMatte"));
    ASSERT_TRUE(NativeShapeTest::renderRgba(p.keyer, kPlateWindow, &matte));
    ASSERT_TRUE(setKnobValue(p.keyer, kScreenKeyerParamView, "finalResult"));
    ASSERT_TRUE(NativeShapeTest::renderRgba(p.keyer, kPlateWindow, &result));
    double w[3];
    workingLuma(w);
    int softened = 0;
    for (int y = p.region.y1; y < p.region.y2; ++y) {
        for (int x = p.region.x1; x < p.region.x2; ++x) {
            const float alpha = NativeShapeTest::at(result, x, y, 3);
            for (int c = 0; c < 4; ++c) {
                EXPECT_NEAR(alpha, NativeShapeTest::at(matte, x, y, c), 1e-6) << "(" << x << ", " << y << "), channel " << c;
            }
            double fg[4];
            for (int c = 0; c < 4; ++c) {
                fg[c] = NativeShapeTest::at(p.pixels, x, y, c);
            }
            if (std::abs(alpha - referenceScreenMatte(s, w, fg, NULL)) > 0.01) {
                ++softened;
            }
        }
    }
    EXPECT_GT(softened, 0);
}

// Inside Mask is the inside ramp read through its component and held to [0, 1], raised to the
// plate's alpha by Add To Inside Mask.
TEST_F(NativeScreenKeyerTest, ViewInsideMask)
{
    PlateKeyer p;
    makePlateKeyer(0.6, 0.3, true, &p);
    ASSERT_FALSE(HasFatalFailure());
    KeySettings s = plateSettings();
    s.insideComponent = eComponentLuminance;
    s.outsideComponent = eComponentAlpha;
    EXPECT_GT(expectViewOnPlate(p, eViewInsideMask, s, std::function<bool(double)>(), "inside mask"), 0);
    s.sourceAlpha = eSourceAlphaAddToInside;
    EXPECT_GT(expectViewOnPlate(p, eViewInsideMask, s, std::function<bool(double)>(), "inside mask, add to inside"), 0);
    s.insideComponent = eComponentNone;
    s.sourceAlpha = eSourceAlphaIgnore;
    EXPECT_GT(expectViewOnPlate(p, eViewInsideMask, s, std::function<bool(double)>(), "inside mask, none"), 0);
}

// Outside Mask is the outside ramp's alpha held to [0, 1].
TEST_F(NativeScreenKeyerTest, ViewOutsideMask)
{
    PlateKeyer p;
    makePlateKeyer(1., 1., true, &p);
    ASSERT_FALSE(HasFatalFailure());
    KeySettings s = plateSettings();
    s.insideComponent = eComponentLuminance;
    s.outsideComponent = eComponentAlpha;
    EXPECT_GT(expectViewOnPlate(p, eViewOutsideMask, s, std::function<bool(double)>(), "outside mask"), 0);
    s.outsideComponent = eComponentInvertedAlpha;
    EXPECT_GT(expectViewOnPlate(p, eViewOutsideMask, s, std::function<bool(double)>(), "outside mask, inverted"), 0);
}

// Combined Matte is Final Result's alpha in all four channels, through both masks and each
// Source Alpha mode.
TEST_F(NativeScreenKeyerTest, ViewCombinedMatte)
{
    PlateKeyer p;
    makePlateKeyer(0.8, 0.5, true, &p);
    ASSERT_FALSE(HasFatalFailure());
    for (int mode = eSourceAlphaIgnore; mode <= eSourceAlphaNormal; ++mode) {
        KeySettings s = plateSettings();
        s.clipBlack = 0.1;
        s.clipWhite = 0.9;
        s.insideComponent = eComponentLuminance;
        s.outsideComponent = eComponentAlpha;
        s.sourceAlpha = mode;
        EXPECT_GT(expectViewOnPlate(p, eViewCombinedMatte, s, std::function<bool(double)>(), std::string("combined matte, ") + kSourceAlphaIds[mode]), 0);
    }
}

// Status is black, white or mid grey by the combined matte: the plate's screen, foreground and
// antialiased edge show all three. Pixels whose matte lies within rounding of 0 or 1 without being
// on it could fall either side, so they are not compared.
TEST_F(NativeScreenKeyerTest, ViewStatus)
{
    const auto nearEdge = [](double alpha) {
        return ((alpha > 0.) && (alpha < 1e-4)) || ((alpha < 1.) && (alpha > 1. - 1e-4));
    };
    // A little more gain keys the screen past 0, so that it is black whatever the rounding.
    KeySettings s = plateSettings();
    s.screenGain = 1.05;
    PlateKeyer p;
    makePlateKeyer(1., 1., false, &p);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_GT(expectViewOnPlate(p, eViewStatus, s, nearEdge, "status"), 0);
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(p.keyer, kPlateWindow, &out));
    bool seen[3] = { false, false, false };
    for (int y = p.region.y1; y < p.region.y2; ++y) {
        for (int x = p.region.x1; x < p.region.x2; ++x) {
            const float v = NativeShapeTest::at(out, x, y, 0);
            seen[0] = seen[0] || (v == 0.f);
            seen[1] = seen[1] || (v == 0.5f);
            seen[2] = seen[2] || (v == 1.f);
        }
    }
    EXPECT_TRUE(seen[0]) << "black";
    EXPECT_TRUE(seen[1]) << "grey";
    EXPECT_TRUE(seen[2]) << "white";

    PlateKeyer masked;
    makePlateKeyer(1., 1., true, &masked);
    ASSERT_FALSE(HasFatalFailure());
    s.insideComponent = eComponentLuminance;
    s.outsideComponent = eComponentAlpha;
    EXPECT_GT(expectViewOnPlate(masked, eViewStatus, s, nearEdge, "status, masks"), 0);
}

// Intermediate Result is the plate's colour, not despilled, with the screen matte as alpha: the
// masks do not shape it.
TEST_F(NativeScreenKeyerTest, ViewIntermediateResult)
{
    PlateKeyer p;
    makePlateKeyer(1., 1., true, &p);
    ASSERT_FALSE(HasFatalFailure());
    KeySettings s = plateSettings();
    s.clipBlack = 0.05;
    s.insideComponent = eComponentLuminance;
    s.outsideComponent = eComponentAlpha;
    EXPECT_GT(expectViewOnPlate(p, eViewIntermediateResult, s, std::function<bool(double)>(), "intermediate result"), 0);
}

// Final Result through both masks, premultiplied and unpremultiplied. The unpremultiplied colour
// is not compared where a small alpha magnifies float rounding.
TEST_F(NativeScreenKeyerTest, ViewFinalResult)
{
    PlateKeyer p;
    makePlateKeyer(1., 1., true, &p);
    ASSERT_FALSE(HasFatalFailure());
    KeySettings s = plateSettings();
    s.insideComponent = eComponentLuminance;
    s.outsideComponent = eComponentAlpha;
    s.unpremultiplyResult = false;
    EXPECT_GT(expectViewOnPlate(p, eViewFinalResult, s, std::function<bool(double)>(), "final result, premultiplied"), 0);
    s.unpremultiplyResult = true;
    const auto smallAlpha = [](double alpha) {
        return alpha < 0.05;
    };
    EXPECT_GT(expectViewOnPlate(p, eViewFinalResult, s, smallAlpha, "final result, unpremultiplied"), 0);
}

// Intermediate Result keyed again with Source Alpha on Add To Inside Mask keeps the first key: a
// second key with more gain eats the plate's edge on its own, but not with the first key's
// matte raising its inside mask.
TEST_F(NativeScreenKeyerTest, IntermediateResultKeyedAgainKeepsTheFirstKey)
{
    PlateKeyer p;
    makePlateKeyer(1., 1., false, &p);
    ASSERT_FALSE(HasFatalFailure());
    apply(p.keyer, plateSettings());
    ASSERT_TRUE(setKnobValue(p.keyer, kScreenKeyerParamView, "intermediateResult"));
    RenderedPlane intermediate;
    ASSERT_TRUE(NativeShapeTest::renderRgba(p.keyer, kPlateWindow, &intermediate));

    NodePtr second = makeKeyer(p.keyer);
    ASSERT_TRUE(bool(second));
    KeySettings s = plateSettings();
    s.screenGain = 1.6;
    s.unpremultiplyResult = false;
    apply(second, s);
    RenderedPlane alone;
    ASSERT_TRUE(NativeShapeTest::renderRgba(second, kPlateWindow, &alone));
    s.sourceAlpha = eSourceAlphaAddToInside;
    apply(second, s);
    RenderedPlane kept;
    ASSERT_TRUE(NativeShapeTest::renderRgba(second, kPlateWindow, &kept));

    double w[3];
    workingLuma(w);
    int eaten = 0;
    for (int y = p.region.y1; y < p.region.y2; ++y) {
        for (int x = p.region.x1; x < p.region.x2; ++x) {
            double pixel[4];
            for (int c = 0; c < 4; ++c) {
                pixel[c] = NativeShapeTest::at(intermediate, x, y, c);
            }
            double expected[4];
            referenceKey(s, w, pixel, NULL, NULL, NULL, expected);
            expectPixel(kept, x, y, expected, "keyed again");
            EXPECT_GE(NativeShapeTest::at(kept, x, y, 3), pixel[3] - 1e-6) << "(" << x << ", " << y << ")";
            if (NativeShapeTest::at(alone, x, y, 3) < pixel[3] - 0.01) {
                ++eaten;
            }
        }
    }
    EXPECT_GT(eaten, 0);
}

// The luma weights are the project working space's. The tonal gain reads the foreground's luma
// and Soft Color normalises its colour by the colour's own luma, so a saturated replace colour
// keys apart under ACEScg and linear Rec.709, and the node follows the space that is set.
TEST_F(NativeScreenKeyerTest, LumaWeightsFollowTheWorkingSpace)
{
    KeySettings s;
    std::copy(kGreenScreen, kGreenScreen + 3, s.screenColor);
    s.clipWhite = 0.6;
    s.screenReplaceColor[0] = 1.;
    s.screenReplaceColor[1] = 0.05;
    s.screenReplaceColor[2] = 0.05;
    s.midtonesAt = 1.;
    s.shadowGain = 1.5;
    const double fg[4] = { 0.3, 0.6, 0.2, 1. };
    NodePtr source = makeConstant(std::vector<double>(fg, fg + 4));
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

    EXPECT_GT(std::fabs(weights[0][0] - weights[1][0]), 0.01) << "the two spaces share their red weight";
    double apart = 0.;
    for (int c = 0; c < 4; ++c) {
        apart = (std::max)(apart, std::fabs(expected[0][c] - expected[1][c]));
    }
    EXPECT_GT(apart, 0.05) << "the case keys alike under both spaces, so it cannot tell whether the node reads the weights";
}

// A request without a version gets the native node at its current major version, with the
// documented defaults, and it keys a Source.
TEST_F(NativeScreenKeyerTest, UnversionedRequestGetsTheCurrentNativeNode)
{
    NodePtr keyer = createNode(QString::fromUtf8(kKeyerID));
    ASSERT_TRUE(bool(keyer));
    EXPECT_TRUE(NativeShapeTest::isNative(keyer));
    EXPECT_EQ(PLUGIN_MAJOR_NATRON_SCREENKEYER, keyer->getMajorVersion());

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
    expectChoice(kScreenKeyerParamView, kViewIds[eViewFinalResult]);
    expectBool(kScreenKeyerParamUnpremultiplyResult, d.unpremultiplyResult);
    expectColor(kScreenKeyerParamScreenColor, d.screenColor);
    expectDouble(kScreenKeyerParamScreenGain, d.screenGain);
    expectDouble(kScreenKeyerParamScreenBalance, d.screenBalance);
    expectColor(kScreenKeyerParamAlphaBias, d.alphaBias);
    expectColor(kScreenKeyerParamDespillBias, d.despillBias);
    expectBool(kScreenKeyerParamUseAlphaBiasForDespill, d.useAlphaBiasForDespill);
    expectDouble(kScreenKeyerParamClipBlack, d.clipBlack);
    expectDouble(kScreenKeyerParamClipWhite, d.clipWhite);
    expectChoice(kScreenKeyerParamScreenReplace, kReplaceIds[d.screenReplace]);
    expectColor(kScreenKeyerParamScreenReplaceColor, d.screenReplaceColor);
    expectDouble(kScreenKeyerParamMidtonesAt, d.midtonesAt);
    expectDouble(kScreenKeyerParamShadowGain, d.shadowGain);
    expectDouble(kScreenKeyerParamMidtonesGain, d.midtonesGain);
    expectDouble(kScreenKeyerParamHighlightsGain, d.highlightsGain);
    expectChoice(kScreenKeyerParamInsideComponent, kComponentIds[d.insideComponent]);
    expectChoice(kScreenKeyerParamSourceAlpha, kSourceAlphaIds[d.sourceAlpha]);
    expectChoice(kScreenKeyerParamInsideReplace, kReplaceIds[d.insideReplace]);
    expectColor(kScreenKeyerParamInsideReplaceColor, d.insideReplaceColor);
    expectChoice(kScreenKeyerParamOutsideComponent, kComponentIds[d.outsideComponent]);
    for (const char* name : kSpatialKnobs) {
        expectDouble(name, 0.);
    }

    const double fg[4] = { 0.3, 0.6, 0.2, 0.8 };
    NodePtr source = makeConstant(std::vector<double>(fg, fg + 4));
    ASSERT_TRUE(bool(source));
    connectNodes(source, keyer, kScreenKeyerInputSource, true);
    double w[3];
    workingLuma(w);
    double expected[4];
    referenceKey(d, w, fg, NULL, NULL, NULL, expected);
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(keyer, kSmall, &out));
    expectPixel(out, 1, 1, expected, "unversioned");
}

// Problem pixels against a green screen. The clip keeps alpha in [0, 1] or NaN whatever the input,
// so it is never infinite, and an input with finite RGB, float max included, keys to a number. A
// pixel whose green does not exceed the mix of red and blue has no screen in it and keeps alpha 1,
// infinite or not; one infinite in green alone is all screen.
TEST_F(NativeScreenKeyerTest, ProblemPixelsKeepTheMatteInRange)
{
    KeySettings s;
    std::copy(kGreenScreen, kGreenScreen + 3, s.screenColor);
    sweepProblemPixels(s, [&](const float* fg, const float* out, const std::string& what) {
        EXPECT_FALSE((out[3] < 0.f) || (out[3] > 1.f)) << what << ": alpha " << out[3];
        if (isFiniteRgb(fg)) {
            EXPECT_FALSE(std::isnan(out[3])) << what;

            return;
        }
        if (hasNaN(fg) || !isExtreme(fg)) {
            return;
        }
        const double rgb[3] = { fg[0], fg[1], fg[2] };
        const double amount = screenAmount(rgb, s.screenColor, s.alphaBias, s.screenBalance);
        if (amount == 0.) {
            EXPECT_EQ(1.f, out[3]) << what;
        } else if (std::isinf(amount)) {
            EXPECT_EQ(0.f, out[3]) << what;
        }
    });
}

// With no inside replace, a pixel with no screen in it comes out as it went in, infinities
// included: the despill takes nothing from it and a matte of 1 leaves it unscaled.
TEST_F(NativeScreenKeyerTest, ProblemPixelsWithoutScreenPassThrough)
{
    KeySettings s;
    std::copy(kGreenScreen, kGreenScreen + 3, s.screenColor);
    s.insideReplace = eReplaceNone;
    int passed = 0;
    sweepProblemPixels(s, [&](const float* fg, const float* out, const std::string& what) {
        if (hasNaN(fg) || !isExtreme(fg)) {
            return;
        }
        const double rgb[3] = { fg[0], fg[1], fg[2] };
        if (screenAmount(rgb, s.screenColor, s.alphaBias, s.screenBalance) != 0.) {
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

// A black screen has no primary, so every pixel keeps alpha 1, NaN and infinite ones too, and
// with no inside replace its colour passes through untouched.
TEST_F(NativeScreenKeyerTest, ProblemPixelsOnABlackScreenKeepEverything)
{
    KeySettings s;
    s.insideReplace = eReplaceNone;
    sweepProblemPixels(s, [&](const float* fg, const float* out, const std::string& what) {
        EXPECT_EQ(1.f, out[3]) << what;
        for (int c = 0; c < 3; ++c) {
            EXPECT_TRUE(sameValue(fg[c], out[c])) << what << ", channel " << c << ": " << fg[c] << " became " << out[c];
        }
    });
}
