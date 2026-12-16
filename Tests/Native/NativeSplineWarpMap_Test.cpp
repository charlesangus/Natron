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
#include <cstring>
#include <functional>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"
#include "RenderBothWays.h"
#include "SplineWarpTestCurves.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/MapInput.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpContext.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

using namespace SplineWarpTestCurves;

// The Map input of SplineWarp: it scales the solved warp's displacement at each output pixel.

namespace {

// An extent past the 64x48 format on every side, so that a constant Map covers the pixels the
// gradient reads beyond the frame.
const RectI kWideExtent(-8, -8, kParitySourceWidth + 8, kParitySourceHeight + 8);

const RectI kFrame(0, 0, kParitySourceWidth, kParitySourceHeight);

// The right half of the frame and beyond, for a Map whose image stops in the middle.
const RectI kRightHalf(kParitySourceWidth / 2, kWideExtent.y1, kWideExtent.x2, kWideExtent.y2);

const char* const kFilters[] = { "impulse", "cubic" };

// Two renders that should agree up to the rounding of the coordinates they sample at.
const double kWarpTolerance = 1e-4;

bool
setChannelSelect(const NodePtr& node,
                 const std::string& name,
                 const std::string& value)
{
    KnobChannelSelect* select = node ? dynamic_cast<KnobChannelSelect*>(node->getKnobByName(name).get()) : NULL;

    EXPECT_TRUE(select != NULL) << name;
    if (!select) {
        return false;
    }
    select->set(value);

    return true;
}

bool
renderLayer(const NodePtr& node,
            double time,
            unsigned mipmapLevel,
            const RectI& window,
            const ImageLayerDesc& layer,
            RenderedPlane* plane)
{
    std::list<ImageLayerDesc> layers;
    layers.push_back(layer);
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, time, ViewIdx(0), mipmapLevel, window, layers, &planes, &error);
    EXPECT_TRUE(ok) << node->getScriptName() << ": " << error;
    if (!ok || (planes.size() != 1) || (planes[0].channels.size() != (std::size_t)layer.getNumComponents())) {
        return false;
    }
    *plane = planes[0];

    return true;
}

bool
renderRGBA(const NodePtr& node,
           const RectI& window,
           RenderedPlane* plane,
           unsigned mipmapLevel = 0,
           double time = kTime)
{
    return renderLayer(node, time, mipmapLevel, window, ImageLayerDesc::getRGBAComponents(), plane);
}

const float*
pixelAt(const RenderedPlane& plane,
        int x,
        int y)
{
    const std::size_t n = plane.channels.size();

    return &plane.pixels[((std::size_t)(y - plane.window.y1) * plane.window.width() + (x - plane.window.x1)) * n];
}

// Counts the pixels of `actual` over `window` that differ from `expected(x, y)` beyond `tolerance`,
// reporting the first. `expected` returns false for a pixel not to check.
std::size_t
countMismatches(const RenderedPlane& actual,
                const RectI& window,
                const std::function<bool(int, int, float*)>& expected,
                const ParityTolerance& tolerance,
                const std::string& what)
{
    std::size_t wrong = 0;
    float want[4];

    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            if (!expected(x, y, want)) {
                continue;
            }
            const float* got = pixelAt(actual, x, y);
            for (int c = 0; c < 4; ++c) {
                if (!tolerance.accepts(want[c], got[c])) {
                    if (wrong == 0) {
                        ADD_FAILURE() << what << ": first mismatch at (" << x << ", " << y << ") channel " << c << ": " << got[c] << " expected " << want[c];
                    }
                    ++wrong;
                    break;
                }
            }
        }
    }

    return wrong;
}

// The largest difference between a and b over window, which both planes hold.
double
maxDiff(const RenderedPlane& a,
        const RenderedPlane& b,
        const RectI& window)
{
    double diff = 0.;

    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const float* pa = pixelAt(a, x, y);
            const float* pb = pixelAt(b, x, y);
            for (int c = 0; c < 4; ++c) {
                diff = std::max(diff, (double)std::abs(pa[c] - pb[c]));
            }
        }
    }

    return diff;
}

// `a` and `b` hold the same floats, bit for bit.
void
expectSameFrame(const RenderedPlane& a,
                const RenderedPlane& b,
                const std::string& what)
{
    ASSERT_EQ(a.pixels.size(), b.pixels.size()) << what;
    EXPECT_EQ(0, std::memcmp(a.pixels.data(), b.pixels.data(), a.pixels.size() * sizeof(float))) << what;
}

// A thin-plate warp that scales and shifts the middle, pinned near a corner: its displacement and
// Jacobian change from pixel to pixel.
bool
addStretch(const NodePtr& node)
{
    SplineWarpContextPtr ctx = contextOf(node);
    if (!ctx) {
        return false;
    }
    BezierPtr from = makeQuad(ctx, 24., 18., 12.);
    BezierPtr to = makeQuad(ctx, 24., 18., 12., 3., -2., 1.4);
    BezierPtr pin = makeQuad(ctx, 4., 4., 6.);
    BezierPtr pinTo = makeQuad(ctx, 4., 4., 6.);

    return from && to && pin && pinTo && ctx->linkWithAlignment(from, to, 0., false) && ctx->linkWithAlignment(pin, pinTo, 0., false);
}

// Keys every dimension of a double knob at t0 and t1, interpolated linearly between them.
bool
animateLinearly(const NodePtr& node,
                const std::string& name,
                double t0,
                const std::vector<double>& v0,
                double t1,
                const std::vector<double>& v1)
{
    KnobDouble* knob = node ? dynamic_cast<KnobDouble*>(node->getKnobByName(name).get()) : NULL;
    EXPECT_TRUE(knob != NULL) << name;
    if (!knob || (v0.size() != v1.size())) {
        return false;
    }
    for (std::size_t d = 0; d < v0.size(); ++d) {
        knob->setValueAtTime(t0, v0[d], ViewSpec::all(), (int)d);
        knob->setValueAtTime(t1, v1[d], ViewSpec::all(), (int)d);
        KeyFrame key;
        knob->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), (int)d, t0, eKeyframeTypeLinear, &key);
        knob->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), (int)d, t1, eKeyframeTypeLinear, &key);
    }

    return true;
}

ImageLayerDesc
outputMaskLayer()
{
    return ImageLayerDesc(kSplineWarpOutputMaskLayer, std::vector<std::string>(1, kSplineWarpOutputMaskChannel));
}

float
maskAt(const RenderedPlane& mask,
       int x,
       int y)
{
    return mask.pixels[(std::size_t)(y - mask.window.y1) * mask.window.width() + (x - mask.window.x1)];
}

} // namespace

class NativeSplineWarpMapTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeSplineWarpMap64x48", 1.));
    }

    NodePtr makeSource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_TRUE(source != nullptr);
        if (source) {
            setParitySourceOrigin(source, 0, 0);
        }

        return source;
    }

    // A Constant of color over extent, read as black or as its nearest edge pixel beyond it.
    NodePtr makeConstant(const std::vector<double>& color,
                         const RectI& extent = kWideExtent,
                         bool blackOutside = true)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);

        EXPECT_TRUE(constant != nullptr);
        if (constant) {
            EXPECT_TRUE(setKnobValue(constant, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamBottomLeft, { (double)extent.x1, (double)extent.y1 }));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamSize, { (double)extent.width(), (double)extent.height() }));
            EXPECT_TRUE(setKnobValues(constant, kConstantParamColor, color));
            setBlackOutside(constant, blackOutside);
        }

        return constant;
    }

    // A Map of m in every channel.
    NodePtr makeMap(double m)
    {
        return makeConstant({ m, m, m, m });
    }

    // A SplineWarp of source with the given filter and Map. The format boundary is off, so that a
    // link moves the whole image.
    NodePtr makeWarp(const NodePtr& source,
                     const NodePtr& map,
                     const std::string& filter)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);

        EXPECT_TRUE(node != nullptr);
        if (!node) {
            return node;
        }
        if (source) {
            connectNodes(source, node, kSplineWarpInputSource, true);
        }
        if (map) {
            connectNodes(map, node, kSplineWarpInputMap, true);
        }
        EXPECT_TRUE(setKnobValues(node, kSplineWarpParamBoundaryBBox, { 0. }));
        EXPECT_TRUE(setKnobValue(node, kResamplerParamFilterType, filter));

        return node;
    }

    NodePtr makeStretchWarp(const NodePtr& source,
                            const NodePtr& map,
                            const std::string& filter)
    {
        NodePtr node = makeWarp(source, map, filter);

        if (node) {
            EXPECT_TRUE(addStretch(node));
        }

        return node;
    }

    NodePtr makeTranslateWarp(const NodePtr& source,
                              const NodePtr& map,
                              const std::string& filter,
                              double dx,
                              double dy)
    {
        NodePtr node = makeWarp(source, map, filter);

        if (node) {
            EXPECT_TRUE(linkQuad(contextOf(node), 20., 15., 16., dx, dy) != nullptr);
        }

        return node;
    }

    // `a` and `b` render the same frame, bit for bit.
    void expectSameRender(const NodePtr& a,
                          const NodePtr& b,
                          const std::string& what)
    {
        RenderedPlane pa;
        RenderedPlane pb;
        ASSERT_TRUE(renderRGBA(a, kFrame, &pa)) << what;
        ASSERT_TRUE(renderRGBA(b, kFrame, &pb)) << what;
        expectSameFrame(pa, pb, what);
    }

    // Over the columns `isSource` picks, `node` renders `source` bit for bit, and over the others
    // except `skipX`, `plain` bit for bit.
    void expectSourceOrPlain(const NodePtr& source,
                             const NodePtr& plain,
                             const NodePtr& node,
                             const std::function<bool(int)>& isSource,
                             int skipX,
                             const std::string& what)
    {
        RenderedPlane original;
        RenderedPlane unmapped;
        RenderedPlane mapped;
        ASSERT_TRUE(renderRGBA(source, kFrame, &original)) << what;
        ASSERT_TRUE(renderRGBA(plain, kFrame, &unmapped)) << what;
        ASSERT_TRUE(renderRGBA(node, kFrame, &mapped)) << what;
        std::size_t sourcePixels = 0;
        std::size_t plainPixels = 0;
        const std::size_t wrong = countMismatches(mapped, kFrame, [&](int x, int y, float* want) {
            if (x == skipX) {
                return false;
            }
            if (isSource(x)) {
                ++sourcePixels;
                std::memcpy(want, pixelAt(original, x, y), 4 * sizeof(float));
            } else {
                ++plainPixels;
                std::memcpy(want, pixelAt(unmapped, x, y), 4 * sizeof(float));
            }

            return true; }, ParityTolerance::exact(), what);
        EXPECT_EQ(0u, wrong) << what;
        EXPECT_GT(sourcePixels, 0u) << what;
        EXPECT_GT(plainPixels, 0u) << what;
        EXPECT_GT(maxDiff(original, unmapped, kFrame), 1e-3) << what << ": the warp moves nothing";
    }
};

// A black Map holds every pixel in place: the output is the Source, bit for bit, whatever the
// filter, through the left-in-place copy.
TEST_F(NativeSplineWarpMapTest, BlackMapIsTheSource)
{
    for (const char* filter : kFilters) {
        NodePtr source = makeSource();
        ASSERT_TRUE(source != nullptr);
        NodePtr plain = makeStretchWarp(source, NodePtr(), filter);
        NodePtr node = makeStretchWarp(source, makeMap(0.), filter);
        ASSERT_TRUE(plain != nullptr);
        ASSERT_TRUE(node != nullptr);
        expectSameRender(source, node, std::string("black Map, ") + filter);

        RenderedPlane original;
        RenderedPlane unmapped;
        ASSERT_TRUE(renderRGBA(source, kFrame, &original));
        ASSERT_TRUE(renderRGBA(plain, kFrame, &unmapped));
        EXPECT_GT(maxDiff(original, unmapped, kFrame), 1e-3) << "the warp moves nothing, " << filter;
    }
}

// A white Map scales nothing: the frame is the unmapped node's, bit for bit, over a warp whose
// Jacobian changes from pixel to pixel.
TEST_F(NativeSplineWarpMapTest, WhiteMapIsTheUnmappedRender)
{
    for (const char* filter : kFilters) {
        NodePtr source = makeSource();
        ASSERT_TRUE(source != nullptr);
        NodePtr plain = makeStretchWarp(source, NodePtr(), filter);
        NodePtr mapped = makeStretchWarp(source, makeMap(1.), filter);
        ASSERT_TRUE(plain != nullptr);
        ASSERT_TRUE(mapped != nullptr);
        expectSameRender(plain, mapped, std::string("white Map, ") + filter);
    }
}

// Connecting a Map and disconnecting it again gives back the render of a node that never had one.
TEST_F(NativeSplineWarpMapTest, DisconnectedMapRendersAsBefore)
{
    NodePtr source = makeSource();
    NodePtr map = makeMap(0.25);
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(map != nullptr);
    NodePtr node = makeStretchWarp(source, NodePtr(), "cubic");
    ASSERT_TRUE(node != nullptr);

    RenderedPlane before;
    RenderedPlane during;
    RenderedPlane after;
    ASSERT_TRUE(renderRGBA(node, kFrame, &before));
    connectNodes(map, node, kSplineWarpInputMap, true);
    ASSERT_TRUE(renderRGBA(node, kFrame, &during));
    EXPECT_GT(maxDiff(before, during, kFrame), 1e-3) << "a Map of 0.25 changes nothing";
    disconnectNodes(map, node, true);
    ASSERT_TRUE(renderRGBA(node, kFrame, &after));
    expectSameFrame(before, after, "Map disconnected");
}

// A Map of 0.5 moves each pixel half-way from its centre c to where the warp sends it, s: with the
// impulse filter the output is the Source sampled at c + 0.5 (s - c). The link is a translation by
// t, so s = c - t.
TEST_F(NativeSplineWarpMapTest, HalfMapMovesHalfWay)
{
    const double tx = 3.5;
    const double ty = -2.25;
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    setParitySourceNoise(source, true);
    NodePtr node = makeTranslateWarp(source, makeMap(0.5), "impulse", tx, ty);
    ASSERT_TRUE(node != nullptr);

    RenderedPlane original;
    RenderedPlane after;
    ASSERT_TRUE(renderRGBA(source, kFrame, &original));
    ASSERT_TRUE(renderRGBA(node, kFrame, &after));
    const Resampler::SourceImage image(original.pixels.data(), original.window, 4);
    std::size_t checked = 0;
    const std::size_t wrong = countMismatches(after, kFrame, [&](int x, int y, float* want) {
        const double cx = (double)x + 0.5;
        const double cy = (double)y + 0.5;
        const float sx = (float)(cx - tx);
        const float sy = (float)(cy - ty);
        const float hx = (float)(cx + 0.5 * ((double)sx - cx));
        const float hy = (float)(cy + 0.5 * ((double)sy - cy));
        // Beyond the Source the edge mode decides, which this case does not test.
        if ((hx < (float)kFrame.x1) || (hx >= (float)kFrame.x2) || (hy < (float)kFrame.y1) || (hy >= (float)kFrame.y2)) {
            return false;
        }
        ++checked;
        (void)Resampler::interpolate(Resampler::eFilterImpulse, false, hx, hy, image, EdgeMode::Black, want);

        return true; }, ParityTolerance::exact(), "Map 0.5");
    EXPECT_EQ(0u, wrong);
    EXPECT_GT(checked, (std::size_t)(kFrame.width() * kFrame.height() / 2));
}

// Under the Map's Black edge, beyond its image the Map reads a black pixel: a Map white over the
// right half holds the left half in place and leaves the right half warped. Only the column at the
// Map's edge, where the Map is 1 but its gradient is not 0, is neither; the column left of it is
// held in place.
TEST_F(NativeSplineWarpMapTest, MapOutsideItsImageReadsBlackUnderBlack)
{
    const int edge = kRightHalf.x1;
    for (const char* filter : kFilters) {
        NodePtr source = makeSource();
        ASSERT_TRUE(source != nullptr);
        NodePtr plain = makeStretchWarp(source, NodePtr(), filter);
        NodePtr node = makeStretchWarp(source, makeConstant({ 1., 1., 1., 1. }, kRightHalf, true), filter);
        ASSERT_TRUE(plain != nullptr);
        ASSERT_TRUE(node != nullptr);
        expectSourceOrPlain(source, plain, node, [edge](int x) { return x < edge; }, edge, std::string("Map white on the right, ") + filter);
    }
}

// Invert Map inverts the black read beyond the Map's image too: a Map black over the right half,
// inverted, warps the whole frame as without a Map; one white over the right half holds the right
// half in place and warps the left. The column left of the Map's edge, where the Map is 1 but its
// gradient is not 0, is neither.
TEST_F(NativeSplineWarpMapTest, InvertMapInvertsBeyondItsImage)
{
    const int edge = kRightHalf.x1;
    for (const char* filter : kFilters) {
        NodePtr source = makeSource();
        ASSERT_TRUE(source != nullptr);
        NodePtr plain = makeStretchWarp(source, NodePtr(), filter);
        NodePtr black = makeStretchWarp(source, makeConstant({ 0., 0., 0., 0. }, kRightHalf, true), filter);
        NodePtr white = makeStretchWarp(source, makeConstant({ 1., 1., 1., 1. }, kRightHalf, true), filter);
        ASSERT_TRUE(plain != nullptr);
        ASSERT_TRUE(black != nullptr);
        ASSERT_TRUE(white != nullptr);
        ASSERT_TRUE(setKnobValues(black, kMapInputParamInvert, { 1. }));
        ASSERT_TRUE(setKnobValues(white, kMapInputParamInvert, { 1. }));
        expectSameRender(plain, black, std::string("inverted black Map on the right, ") + filter);
        expectSourceOrPlain(source, plain, white, [edge](int x) { return x >= edge; }, edge - 1, std::string("inverted white Map on the right, ") + filter);
    }
}

// Under the Map's Stretch edge, beyond its image the Map repeats its nearest edge pixel: a Map
// white over the right half is white everywhere.
TEST_F(NativeSplineWarpMapTest, MapOutsideItsImageStretchesUnderStretch)
{
    for (const char* filter : kFilters) {
        NodePtr source = makeSource();
        ASSERT_TRUE(source != nullptr);
        NodePtr plain = makeStretchWarp(source, NodePtr(), filter);
        NodePtr node = makeStretchWarp(source, makeConstant({ 1., 1., 1., 1. }, kRightHalf, false), filter);
        ASSERT_TRUE(plain != nullptr);
        ASSERT_TRUE(node != nullptr);
        expectSameRender(plain, node, std::string("stretched white Map, ") + filter);
    }
}

// A Map Channel that does not resolve, to None or to a layer the Map lacks, reads black: the
// output is the Source, and with Invert Map the unmapped render.
TEST_F(NativeSplineWarpMapTest, UnresolvedChannelReadsBlack)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    NodePtr plain = makeStretchWarp(source, NodePtr(), "cubic");
    NodePtr absent = makeStretchWarp(source, makeMap(1.), "cubic");
    NodePtr none = makeStretchWarp(source, makeMap(1.), "cubic");
    ASSERT_TRUE(plain != nullptr);
    ASSERT_TRUE(absent != nullptr);
    ASSERT_TRUE(none != nullptr);
    ASSERT_TRUE(setChannelSelect(absent, kMapInputParamChannel, std::string(kParitySourceExtraLayerID) + ".R"));
    KnobChannelSelectPtr noneChannel = std::dynamic_pointer_cast<KnobChannelSelect>(none->getKnobByName(kMapInputParamChannel));
    ASSERT_TRUE(noneChannel != nullptr);
    noneChannel->setNone();

    expectSameRender(source, absent, "Map Channel on an absent layer");
    expectSameRender(source, none, "Map Channel None");
    ASSERT_TRUE(setKnobValues(absent, kMapInputParamInvert, { 1. }));
    ASSERT_TRUE(setKnobValues(none, kMapInputParamInvert, { 1. }));
    expectSameRender(plain, absent, "inverted Map Channel on an absent layer");
    expectSameRender(plain, none, "inverted Map Channel None");
}

// The Map scales the displacement in full-resolution pixels: at mipmap 1 a Map of 0.5 over a
// translation by (8, 4) moves the image by (2, 1), and the half-resolution render picks the
// full-resolution render's odd pixels.
TEST_F(NativeSplineWarpMapTest, RenderScaleMatchesTheDownscaledFullRender)
{
    for (const char* filter : kFilters) {
        const ParityTolerance tolerance = (std::string(filter) == "impulse") ? ParityTolerance::exact() : ParityTolerance::resampling();
        NodePtr source = makeSource();
        ASSERT_TRUE(source != nullptr);
        NodePtr node = makeTranslateWarp(source, makeMap(0.5), filter, 8., 4.);
        ASSERT_TRUE(node != nullptr);

        const RectI full = paritySourceWindow(source, kTime, 0);
        const RectI half = paritySourceWindow(source, kTime, 1);
        RenderedPlane fullPlane;
        RenderedPlane halfPlane;
        ASSERT_TRUE(renderRGBA(node, full, &fullPlane, 0)) << filter;
        ASSERT_TRUE(renderRGBA(node, half, &halfPlane, 1)) << filter;
        const std::size_t wrong = countMismatches(halfPlane, half, [&](int x, int y, float* want) {
            const int fx = 2 * x + 1;
            const int fy = 2 * y + 1;
            // A sample past the Source's edge lands on different pixels at the two scales.
            if ((fx - 4 - 3 < full.x1) || (fy - 2 - 3 < full.y1) || (fx + 3 >= full.x2) || (fy + 3 >= full.y2)) {
                return false;
            }
            std::memcpy(want, pixelAt(fullPlane, fx, fy), 4 * sizeof(float));

            return true; }, tolerance, std::string("mipmap 1 against mipmap 0, ") + filter);
        EXPECT_EQ(0u, wrong) << filter;
    }
}

// The gradient of the Map is taken per render-scale pixel, so the (s - c) (grad m)^T term of the
// Jacobian is the same at every scale. At mipmap 1, a Ramp Map rising across 16 pixels under a
// translation by 16 pixels doubles the x row of the Jacobian, which widens the filter; each pixel
// must be the Source resampled with that Jacobian, built from the half-resolution Map.
TEST_F(NativeSplineWarpMapTest, RenderScaleKeepsTheMapGradientTerm)
{
    const unsigned mip = 1;
    const double tx = -16.;
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    setParitySourceNoise(source, true);
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    ASSERT_TRUE(ramp != nullptr);
    ASSERT_TRUE(setKnobValue(ramp, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
    ASSERT_TRUE(setKnobValues(ramp, kNativeGeneratorParamBottomLeft, { (double)kWideExtent.x1, (double)kWideExtent.y1 }));
    ASSERT_TRUE(setKnobValues(ramp, kNativeGeneratorParamSize, { (double)kWideExtent.width(), (double)kWideExtent.height() }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint0, { 16., 24. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint1, { 32., 24. }));
    ASSERT_TRUE(setKnobValue(ramp, kRampParamFalloff, std::string("linear")));
    NodePtr node = makeTranslateWarp(source, ramp, "cubic", tx, 0.);
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(setKnobValues(node, kResamplerParamFilterClamp, { 0. }));

    const RectI half = paritySourceWindow(source, kTime, mip);
    const RectI mapWindow(half.x1 - 1, half.y1 - 1, half.x2 + 1, half.y2 + 1);
    RenderedPlane original;
    RenderedPlane mapPlane;
    RenderedPlane after;
    ASSERT_TRUE(renderRGBA(source, half, &original, mip));
    ASSERT_TRUE(renderRGBA(ramp, mapWindow, &mapPlane, mip));
    ASSERT_TRUE(renderRGBA(node, half, &after, mip));
    const Resampler::SourceImage image(original.pixels.data(), original.window, 4);
    const Resampler::FilterSpec filter(Resampler::eFilterCubic);
    // Past this distance from the Source's edge the widened cubic reads only inside the Source.
    const double margin = 6.;
    std::size_t checked = 0;
    std::size_t widened = 0;
    const std::size_t wrong = countMismatches(after, half, [&](int x, int y, float* want) {
        const double cx = (double)x + 0.5;
        const double cy = (double)y + 0.5;
        const double dx = (double)(float)(cx - 0.5 * tx) - cx;
        const float m = pixelAt(mapPlane, x, y)[3];
        const double gx = 0.5 * ((double)pixelAt(mapPlane, x + 1, y)[3] - (double)pixelAt(mapPlane, x - 1, y)[3]);
        const double gy = 0.5 * ((double)pixelAt(mapPlane, x, y + 1)[3] - (double)pixelAt(mapPlane, x, y - 1)[3]);
        const float fx = (float)(cx + (double)m * dx);
        const float fy = (float)cy;
        if ((fx - margin < half.x1) || (fx + margin > half.x2) || (fy - margin < half.y1) || (fy + margin > half.y2)) {
            return false;
        }
        ++checked;
        if (fx == (float)cx) {
            std::memcpy(want, pixelAt(original, x, y), 4 * sizeof(float));

            return true;
        }
        const float jxx = (float)(1. + dx * gx);
        const float jxy = (float)(dx * gy);
        if (jxx > 1.5f) {
            ++widened;
        }
        Resampler::interpolateSuper(filter, false, fx, fy, jxx, jxy, 0., 1., image, EdgeMode::Black, want);

        return true; }, ParityTolerance::resampling(), "Ramp Map at mipmap 1");
    EXPECT_EQ(0u, wrong);
    EXPECT_GT(checked, 0u);
    EXPECT_GT(widened, 0u) << "the Map's gradient never widens the filter";
}

// The Map's gradient reaches one pixel past each tile: two half windows rendered apart are the
// whole window, bit for bit, under a Map that varies everywhere.
TEST_F(NativeSplineWarpMapTest, TilesMatchTheWholeWindow)
{
    NodePtr source = makeSource();
    NodePtr map = makeSource();
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(map != nullptr);
    NodePtr plain = makeStretchWarp(source, NodePtr(), "cubic");
    NodePtr node = makeStretchWarp(source, map, "cubic");
    ASSERT_TRUE(plain != nullptr);
    ASSERT_TRUE(node != nullptr);

    const int split = kFrame.x1 + kFrame.width() / 2;
    const RectI left(kFrame.x1, kFrame.y1, split, kFrame.y2);
    const RectI right(split, kFrame.y1, kFrame.x2, kFrame.y2);
    RenderedPlane whole;
    RenderedPlane leftPlane;
    RenderedPlane rightPlane;
    RenderedPlane unmapped;
    ASSERT_TRUE(renderRGBA(node, kFrame, &whole));
    ASSERT_TRUE(renderRGBA(node, left, &leftPlane));
    ASSERT_TRUE(renderRGBA(node, right, &rightPlane));
    ASSERT_TRUE(renderRGBA(plain, kFrame, &unmapped));
    EXPECT_GT(maxDiff(whole, unmapped, kFrame), 1e-3) << "the Map changes nothing";

    const auto fromTiles = [&](int x, int y, float* want) {
        const RenderedPlane& tile = (x < split) ? leftPlane : rightPlane;
        std::memcpy(want, pixelAt(tile, x, y), 4 * sizeof(float));

        return true;
    };
    EXPECT_EQ(0u, countMismatches(whole, kFrame, fromTiles, ParityTolerance::exact(), "two tiles against the whole"));
}

class NativeSplineWarpMapMotionBlurTest
    : public NativeSplineWarpMapTest {
protected:
    // A translation by (dx, dy), its amount keyed from 0 at kTime to 1 one frame later, blurred
    // over a shutter of one frame opening at kTime.
    NodePtr makeMovingWarp(const NodePtr& source,
                           const NodePtr& map,
                           double dx,
                           double dy)
    {
        NodePtr node = makeTranslateWarp(source, map, "cubic", dx, dy);

        if (!node) {
            return node;
        }
        EXPECT_TRUE(setKnobValues(node, kSplineWarpParamCropToFormat, { 0. }));
        EXPECT_TRUE(animateLinearly(node, kSplineWarpParamAmount, kTime, { 0. }, kTime + 1., { 1. }));
        EXPECT_TRUE(setKnobValues(node, kSplineWarpParamMotionBlur, { 3. }));
        EXPECT_TRUE(setKnobValues(node, kSplineWarpParamShutter, { 1. }));
        EXPECT_TRUE(setKnobValue(node, kResamplerParamShutterOffset, std::string("start")));

        return node;
    }
};

// Every sub-frame of a motion-blurred render reads the same Map: a black Map gives the Source, up
// to the rounding of the sub-frame average, a white Map the unmapped blur bit for bit, and a Map
// of 0.5 the blur of a warp moving half as far.
TEST_F(NativeSplineWarpMapMotionBlurTest, EverySubFrameReadsTheMap)
{
    const double dx = 2.;
    const double dy = 1.;
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    NodePtr plain = makeMovingWarp(source, NodePtr(), dx, dy);
    NodePtr halfway = makeMovingWarp(source, NodePtr(), 0.5 * dx, 0.5 * dy);
    NodePtr black = makeMovingWarp(source, makeMap(0.), dx, dy);
    NodePtr white = makeMovingWarp(source, makeMap(1.), dx, dy);
    NodePtr half = makeMovingWarp(source, makeMap(0.5), dx, dy);
    ASSERT_TRUE(plain != nullptr);
    ASSERT_TRUE(halfway != nullptr);
    ASSERT_TRUE(black != nullptr);
    ASSERT_TRUE(white != nullptr);
    ASSERT_TRUE(half != nullptr);

    RenderedPlane original;
    RenderedPlane unmapped;
    RenderedPlane halfwayPlane;
    RenderedPlane blackPlane;
    RenderedPlane whitePlane;
    RenderedPlane halfPlane;
    ASSERT_TRUE(renderRGBA(source, kFrame, &original));
    ASSERT_TRUE(renderRGBA(plain, kFrame, &unmapped));
    ASSERT_TRUE(renderRGBA(halfway, kFrame, &halfwayPlane));
    ASSERT_TRUE(renderRGBA(black, kFrame, &blackPlane));
    ASSERT_TRUE(renderRGBA(white, kFrame, &whitePlane));
    ASSERT_TRUE(renderRGBA(half, kFrame, &halfPlane));
    EXPECT_GT(maxDiff(original, unmapped, kFrame), 1e-3) << "the blur moves nothing";
    EXPECT_GT(maxDiff(unmapped, halfwayPlane, kFrame), 1e-3) << "half the move blurs as the whole move does";

    const auto same = [](const RenderedPlane& plane) {
        return [&plane](int x, int y, float* want) {
            std::memcpy(want, pixelAt(plane, x, y), 4 * sizeof(float));

            return true;
        };
    };
    EXPECT_EQ(0u, countMismatches(blackPlane, kFrame, same(original), ParityTolerance::resampling(), "black Map, motion blur"));
    expectSameFrame(unmapped, whitePlane, "white Map, motion blur");
    EXPECT_EQ(0u, countMismatches(halfPlane, kFrame, same(halfwayPlane), ParityTolerance::make(kWarpTolerance, 0.), "Map 0.5, motion blur"));
}

// The outputMask plane is warped by the scaled displacement too: a cutter on a rectangle linked
// 28 pixels to the right stays put under a black Map, bit for bit the mask of the same cutter with
// no link, lands half-way under a Map of 0.5, and is unchanged under a white Map.
TEST_F(NativeSplineWarpMapTest, OutputMaskFollowsTheScaledWarp)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    NodePtr maps[] = { NodePtr(), makeMap(0.), makeMap(0.5), makeMap(1.) };
    RenderedPlane masks[4];
    for (int i = 0; i < 4; ++i) {
        NodePtr node = makeWarp(source, maps[i], "cubic");
        ASSERT_TRUE(node != nullptr);
        SplineWarpContextPtr ctx = contextOf(node);
        ASSERT_TRUE(ctx != nullptr);
        BezierPtr from = makeRectangle(ctx, 8., 12., 24., 28.);
        BezierPtr to = makeRectangle(ctx, 36., 12., 52., 28.);
        ASSERT_TRUE(from != nullptr);
        ASSERT_TRUE(to != nullptr);
        ASSERT_TRUE(ctx->linkWithAlignment(from, to, 0., false) != nullptr);
        ctx->setCookieCutter(from, true);
        ASSERT_TRUE(renderLayer(node, kTime, 0, kFrame, outputMaskLayer(), &masks[i])) << i;
    }
    NodePtr unlinked = makeWarp(source, NodePtr(), "cubic");
    ASSERT_TRUE(unlinked != nullptr);
    SplineWarpContextPtr unlinkedCtx = contextOf(unlinked);
    ASSERT_TRUE(unlinkedCtx != nullptr);
    BezierPtr cutter = makeRectangle(unlinkedCtx, 8., 12., 24., 28.);
    ASSERT_TRUE(cutter != nullptr);
    unlinkedCtx->setCookieCutter(cutter, true);
    RenderedPlane unwarped;
    ASSERT_TRUE(renderLayer(unlinked, kTime, 0, kFrame, outputMaskLayer(), &unwarped));

    const double tolerance = 0.05;
    EXPECT_NEAR(1., maskAt(masks[0], 44, 20), tolerance) << "no Map";
    EXPECT_NEAR(0., maskAt(masks[0], 16, 20), tolerance) << "no Map";
    EXPECT_NEAR(1., maskAt(unwarped, 16, 20), tolerance) << "no link";
    expectSameFrame(unwarped, masks[1], "black Map, outputMask");
    EXPECT_NEAR(1., maskAt(masks[2], 30, 20), tolerance) << "Map 0.5";
    EXPECT_NEAR(0., maskAt(masks[2], 16, 20), tolerance) << "Map 0.5";
    EXPECT_NEAR(0., maskAt(masks[2], 44, 20), tolerance) << "Map 0.5";
    expectSameFrame(masks[0], masks[3], "white Map, outputMask");
}

// Mask and Mix blend the Map-scaled warp with the Source: Mix 0.5 averages the two, and a Mask
// white over the right half keeps the Source on the left.
TEST_F(NativeSplineWarpMapTest, MaskAndMixApplyAfterTheMap)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(source != nullptr);
    NodePtr mapped = makeStretchWarp(source, makeMap(0.5), "cubic");
    NodePtr mixed = makeStretchWarp(source, makeMap(0.5), "cubic");
    NodePtr masked = makeStretchWarp(source, makeMap(0.5), "cubic");
    NodePtr mask = makeConstant({ 1., 1., 1., 1. }, kRightHalf, true);
    ASSERT_TRUE(mapped != nullptr);
    ASSERT_TRUE(mixed != nullptr);
    ASSERT_TRUE(masked != nullptr);
    ASSERT_TRUE(mask != nullptr);
    ASSERT_TRUE(setKnobValues(mixed, kOfxMixParamName, { 0.5 }));
    connectNodes(mask, masked, kSplineWarpInputMask, true);
    ASSERT_TRUE(setChannelSelect(masked, "maskChannel_Mask", "rgba.A"));
    ASSERT_TRUE(setKnobValues(masked, "enableMask_Mask", { 1. }));

    RenderedPlane original;
    RenderedPlane mappedPlane;
    RenderedPlane mixedPlane;
    ASSERT_TRUE(renderRGBA(source, kFrame, &original));
    ASSERT_TRUE(renderRGBA(mapped, kFrame, &mappedPlane));
    ASSERT_TRUE(renderRGBA(mixed, kFrame, &mixedPlane));
    const std::size_t wrong = countMismatches(mixedPlane, kFrame, [&](int x, int y, float* want) {
        const float* a = pixelAt(mappedPlane, x, y);
        const float* b = pixelAt(original, x, y);
        for (int c = 0; c < 4; ++c) {
            want[c] = 0.5f * a[c] + 0.5f * b[c];
        }

        return true; }, ParityTolerance::resampling(), "Mix 0.5");
    EXPECT_EQ(0u, wrong);

    const int edge = kRightHalf.x1;
    expectSourceOrPlain(source, mapped, masked, [edge](int x) { return x < edge; }, -1, "Mask on the right half");
}
