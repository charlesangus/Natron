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
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <list>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "EdgePushReference.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/EdgeClamp.h"
#include "Engine/Nodes/Filter/EdgeClampMath.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Raw/RawNodeSupport.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;
const int kWidth = 64;
const int kHeight = 48;

// The opaque box of the matte and its colour; transparent black around it.
const RectI kBox(20, 14, 44, 34);
const double kColour[3] = { 0.8, 0.4, 0.2 };

bool
isNative(const NodePtr& node)
{
    return node && dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
}

RectI
pixelRoD(const NodePtr& node)
{
    EffectInstancePtr effect = node->getEffectInstance();
    RectD rod;
    const StatusEnum stat = effect->getRegionOfDefinition(effect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &rod);
    EXPECT_NE(eStatusFailed, stat);

    return rod.toPixelEnclosing(0, 1.);
}

// byPassCache empties every cache before and after the render, the fill's too.
bool
renderRGBA(const NodePtr& node,
           const RectI& window,
           RenderedPlane* plane,
           bool byPassCache = true)
{
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error, byPassCache);
    EXPECT_TRUE(ok) << error;
    if (!ok || (planes.size() != 1) || (planes[0].channels.size() != 4)) {
        return false;
    }
    *plane = planes[0];

    return true;
}

// The float of channel c of pixel (x, y) of an RGBA plane.
float
at(const RenderedPlane& plane,
   int x,
   int y,
   int c)
{
    const RectI& w = plane.window;

    return plane.pixels[((std::size_t)(y - w.y1) * w.width() + (std::size_t)(x - w.x1)) * 4 + c];
}

// A source for EdgeClampFill::compute() over extent: smooth colour, opaque only in a few discs and
// a soft ramp, so that most pixels are filled and far from the solid ones.
std::vector<float>
fillSource(const RectI& extent)
{
    const int width = extent.width();
    const int height = extent.height();
    const std::size_t n = (std::size_t)width * height;
    std::vector<float> planes(n * 4, 0.f);

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = (std::size_t)y * width + x;
            planes[i] = 0.5f + 0.5f * std::sin(0.031f * x + 0.017f * y);
            planes[n + i] = 0.5f + 0.5f * std::cos(0.023f * x - 0.041f * y);
            planes[2 * n + i] = (float)((x * 7 + y * 13) % 97) / 96.f;
            float a = 0.f;
            for (int d = 0; d < 3; ++d) {
                const float cx = width * (0.2f + 0.3f * d);
                const float cy = height * (0.3f + 0.2f * d);
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) < 36.f) {
                    a = 1.f;
                }
            }
            if ((y < 4) && (x < width / 3)) {
                a = (float)x / (float)(width / 3);
            }
            planes[3 * n + i] = a;
        }
    }

    return planes;
}

EdgeFillParams
fillParams()
{
    EdgeFillParams params;

    params.matte = eEdgeFillMatteSourceAlpha;
    params.threshold = 0.5;
    params.softness = 0.2;

    return params;
}

const double kFillLuma[3] = { 0.2722287, 0.6740818, 0.0536895 };

} // namespace

class NativeEdgeClampTest
    : public BaseTest {
protected:
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "nativeEdgeClamp64x48", 1.));
    }

    // A Constant of colour rgba, over the project format or over box.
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

    // b with operation a, by default a over b.
    NodePtr makeOver(const NodePtr& b,
                     const NodePtr& a,
                     const char* operation = "over")
    {
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
        EXPECT_TRUE(bool(merge));
        if (!merge || !a || !b) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValue(merge, kNativeMergeParamOperation, std::string(operation)));
        connectNodes(b, merge, 0, true);
        connectNodes(a, merge, 1, true);

        return merge;
    }

    // The matte: an opaque box of kColour over transparent black covering the format.
    NodePtr makeMatte()
    {
        return makeOver(makeConstant({ 0., 0., 0., 0. }, NULL), makeConstant({ kColour[0], kColour[1], kColour[2], 1. }, &kBox));
    }

    // A red box left of a blue one, both on the bottom edge of wide and opaque, over transparent
    // black covering wide: above them the two colours meet in a seam on the line x = split.
    NodePtr makeTwoColours(const RectI& wide,
                           int split)
    {
        const RectI red(split - 20, 0, split, 20);
        const RectI blue(split, 0, split + 20, 20);
        NodePtr redOnBlack = makeOver(makeConstant({ 0., 0., 0., 0. }, &wide), makeConstant({ 1., 0., 0., 1. }, &red));

        return redOnBlack ? makeOver(redOnBlack, makeConstant({ 0., 0., 1., 1. }, &blue)) : NodePtr();
    }

    NodePtr makeEdgeClamp(const NodePtr& source)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGECLAMP), PLUGIN_MAJOR_NATRON_EDGECLAMP);
        EXPECT_TRUE(isNative(node));
        if (node && source) {
            connectNodes(source, node, 0, true);
        }

        return node;
    }

    // The source's and the node's renders over the node's region of definition, which must be
    // the source's.
    void renderPair(const NodePtr& source,
                    const NodePtr& node,
                    RenderedPlane* in,
                    RenderedPlane* out)
    {
        const RectI rod = pixelRoD(node);
        ASSERT_EQ(pixelRoD(source), rod);
        ASSERT_TRUE(renderRGBA(source, rod, in));
        ASSERT_TRUE(renderRGBA(node, rod, out));
        ASSERT_EQ(in->pixels.size(), out->pixels.size());
    }
};

TEST_F(NativeEdgeClampTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_EDGECLAMP, PLUGIN_MAJOR_NATRON_EDGECLAMP, "EdgeClamp");
}

TEST_F(NativeEdgeClampTest, InputsAndKnobs)
{
    resetProject();
    NodePtr node = makeEdgeClamp(NodePtr());
    ASSERT_TRUE(isNative(node));
    EXPECT_EQ(std::string("Source"), node->getInputLabel(0));
    EXPECT_EQ(std::string("Mask"), node->getInputLabel(1));
    EXPECT_EQ(std::string(kEdgeFillInputMatteLabel), node->getInputLabel(kEdgeClampInputMatte));
    EXPECT_TRUE(node->getEffectInstance()->isInputMask(1));
    EXPECT_TRUE(bool(node->getKnobByName("enableMask_Mask")));

    KnobChoicePtr matte = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kEdgeFillParamMatte));
    ASSERT_TRUE(bool(matte));
    EXPECT_EQ((int)eEdgeFillMatteSourceAlpha, matte->getValue());
    KnobBoolPtr sourcePremultiplied = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kEdgeFillParamSourcePremultiplied));
    ASSERT_TRUE(bool(sourcePremultiplied));
    EXPECT_FALSE(sourcePremultiplied->getValue());
    KnobDoublePtr threshold = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeFillParamThreshold));
    ASSERT_TRUE(bool(threshold));
    EXPECT_EQ(1., threshold->getValue());
    KnobDoublePtr softness = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeFillParamSoftness));
    ASSERT_TRUE(bool(softness));
    EXPECT_EQ(0., softness->getValue());
    KnobDoublePtr erode = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeFillParamErode));
    ASSERT_TRUE(bool(erode));
    EXPECT_EQ(0., erode->getValue());
    KnobDoublePtr smoothing = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeClampParamSmoothing));
    ASSERT_TRUE(bool(smoothing));
    EXPECT_EQ(std::string("Smoothing"), smoothing->getLabel());
    EXPECT_EQ(0., smoothing->getValue());
    EXPECT_EQ(0., smoothing->getMinimum());
    KnobChoicePtr fillExtent = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kEdgeFillParamFillExtent));
    ASSERT_TRUE(bool(fillExtent));
    EXPECT_EQ((int)eEdgeFillExtentSourceRoD, fillExtent->getValue());
    EXPECT_TRUE(bool(node->getKnobByName(kEdgeFillParamEdgeMaskLayer)));
    EXPECT_FALSE(bool(node->getKnobByName(kEdgeModeParam)));
    KnobBoolPtr premultiplyOutput = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kEdgeFillParamPremultiplyOutput));
    ASSERT_TRUE(bool(premultiplyOutput));
    EXPECT_FALSE(premultiplyOutput->getValue());

    // The panel order: the kit's, with Smoothing after Erode.
    const std::vector<KnobIPtr> knobs = node->getEffectInstance()->getKnobs_mt_safe();
    const std::vector<std::string> expected = { kEdgeFillParamMatte, kEdgeFillParamSourcePremultiplied, kEdgeFillParamThreshold, kEdgeFillParamSoftness, kEdgeFillParamErode, kEdgeClampParamSmoothing, kEdgeFillParamFillExtent, kEdgeFillParamEdgeMaskLayer, kEdgeFillParamPremultiplyOutput };
    std::vector<std::string> order;
    for (const KnobIPtr& knob : knobs) {
        const std::string name = knob->getName();
        if (std::find(expected.begin(), expected.end(), name) != expected.end()) {
            order.push_back(name);
        }
    }
    EXPECT_EQ(expected, order);
}

// The opaque pixels keep their colour and every alpha is the source's; every transparent pixel,
// however far from the box, takes the box's colour exactly.
TEST_F(NativeEdgeClampTest, ExtendsTheEdgeColourOutwards)
{
    resetProject();
    NodePtr source = makeMatte();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    RenderedPlane in, out;
    ASSERT_NO_FATAL_FAILURE(renderPair(source, node, &in, &out));

    const float boxColour[3] = { at(in, kBox.x1, kBox.y1, 0), at(in, kBox.x1, kBox.y1, 1), at(in, kBox.x1, kBox.y1, 2) };
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            ASSERT_EQ(at(in, x, y, 3), at(out, x, y, 3)) << "alpha at (" << x << "," << y << ")";
            for (int c = 0; c < 3; ++c) {
                if (kBox.contains(x, y)) {
                    ASSERT_EQ(at(in, x, y, c), at(out, x, y, c)) << "opaque pixel (" << x << "," << y << ") channel " << c;
                } else {
                    ASSERT_EQ(boxColour[c], at(out, x, y, c)) << "(" << x << "," << y << ") channel " << c;
                }
            }
        }
    }

    // A blur of one colour is that colour: the weights are normalised, so the mean of equal values
    // stays within a few ulps of them.
    NodePtr smooth = makeEdgeClamp(source);
    ASSERT_TRUE(bool(smooth));
    ASSERT_TRUE(setKnobValues(smooth, kEdgeClampParamSmoothing, { 12. }));
    RenderedPlane smoothIn, smoothOut;
    ASSERT_NO_FATAL_FAILURE(renderPair(source, smooth, &smoothIn, &smoothOut));
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            for (int c = 0; c < 3; ++c) {
                const float expected = kBox.contains(x, y) ? at(smoothIn, x, y, c) : boxColour[c];
                ASSERT_NEAR(expected, at(smoothOut, x, y, c), 4.f * std::numeric_limits<float>::epsilon() * std::fabs(expected)) << "smoothed (" << x << "," << y << ") channel " << c;
            }
        }
    }
}

// Solid pixels of several colours keep theirs bit for bit, with or without smoothing, and every
// alpha is the source's.
TEST_F(NativeEdgeClampTest, SolidPixelsAreUnchanged)
{
    resetProject();
    const RectI strip(0, 0, 8, kHeight);
    NodePtr source = makeOver(makeMatte(), makeConstant({ 0.9, 0.2, 0.1, 1. }, &strip));
    ASSERT_TRUE(bool(source));
    NodePtr hard = makeEdgeClamp(source);
    NodePtr smooth = makeEdgeClamp(source);
    ASSERT_TRUE(bool(hard) && bool(smooth));
    ASSERT_TRUE(setKnobValues(smooth, kEdgeClampParamSmoothing, { 12. }));

    for (const NodePtr& node : { hard, smooth }) {
        RenderedPlane in, out;
        ASSERT_NO_FATAL_FAILURE(renderPair(source, node, &in, &out));
        int solid = 0;
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                ASSERT_EQ(at(in, x, y, 3), at(out, x, y, 3)) << "alpha at (" << x << "," << y << ")";
                if (at(in, x, y, 3) < 1.f) {
                    continue;
                }
                ++solid;
                for (int c = 0; c < 3; ++c) {
                    ASSERT_EQ(at(in, x, y, c), at(out, x, y, c)) << "solid pixel (" << x << "," << y << ") channel " << c;
                }
            }
        }
        EXPECT_EQ(kBox.width() * kBox.height() + strip.width() * strip.height(), solid);
    }
}

// The fill has no reach limit: a pixel 500 pixels from the matte takes the colour of its edge.
TEST_F(NativeEdgeClampTest, FarPixelTakesTheEdgeColour)
{
    resetProject();
    const int distance = 500;
    const RectI wide(0, 0, kBox.x2 + distance + 16, kHeight);
    NodePtr source = makeOver(makeConstant({ 0., 0., 0., 0. }, &wide), makeConstant({ kColour[0], kColour[1], kColour[2], 1. }, &kBox));
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    ASSERT_EQ(wide, pixelRoD(node));

    const int x = kBox.x2 - 1 + distance;
    const int y = (kBox.y1 + kBox.y2) / 2;
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(node, RectI(x - 4, y - 4, x + 4, y + 4), &out));
    EXPECT_EQ(0.f, at(out, x, y, 3));
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(kColour[c], at(out, x, y, c), 1e-6) << "channel " << c;
    }
}

// With no smoothing the clamp is hard: above two boxes of different colour the seam between them is
// a single step from one colour to the other however far it lies from the matte.
TEST_F(NativeEdgeClampTest, HardClampKeepsTheSeamStep)
{
    resetProject();
    const RectI wide(0, 0, 400, 300);
    const int split = 200;
    NodePtr source = makeTwoColours(wide, split);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    ASSERT_EQ(wide, pixelRoD(node));
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(node, wide, &out));

    for (int y : { 20, 60, 250 }) {
        EXPECT_EQ(1.f, at(out, split - 1, y, 0)) << "row " << y;
        EXPECT_EQ(0.f, at(out, split - 1, y, 2)) << "row " << y;
        EXPECT_EQ(0.f, at(out, split, y, 0)) << "row " << y;
        EXPECT_EQ(1.f, at(out, split, y, 2)) << "row " << y;
    }
}

// The Matte input read as alpha, on a coloured checker keyed into a soft rectangle and a hard Radial
// matte: every pixel is exactly the source's colour at its nearest solid pixel, found by brute
// force, or the source's own where solid, boundaries between seeds' regions included. The nearest
// solid pixel of a pixel outside the matte is always on the matte's boundary, so EdgePush's
// boundary-seed reference gives the same pixel, ties included.
TEST_F(NativeEdgeClampTest, MatteAlphaMatchesBruteForceNearestSeed)
{
    resetProject();
    ProjectPtr project = getApp()->getProject();
    project->setOrAddProjectFormat(Format(0, 0, EdgePushReference::kWidth, EdgePushReference::kHeight, "nativeEdgeClamp96x64", 1.));
    const EdgePushReference::Scene scene = EdgePushReference::makeMatteAlphaScene(
        [this](const char* id, int major) { return createNode(QString::fromUtf8(id), major); },
        [this](const NodePtr& from, const NodePtr& to, int input) { connectNodes(from, to, input, true); });
    ASSERT_TRUE(bool(scene.source) && bool(scene.matte));
    NodePtr node = makeEdgeClamp(scene.source);
    ASSERT_TRUE(bool(node));
    connectNodes(scene.matte, node, kEdgeClampInputMatte, true);
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)));

    const RectI extent = EdgePushReference::nodeExtent(node, scene.source, kTime);
    RenderedPlane source, matte, out;
    ASSERT_TRUE(renderRGBA(scene.source, extent, &source));
    ASSERT_TRUE(renderRGBA(scene.matte, extent, &matte));
    ASSERT_TRUE(renderRGBA(node, extent, &out));

    std::vector<float> expected;
    EdgePushReference::brute(extent, source.pixels, matte.pixels, &expected);
    std::size_t solid = 0;
    for (std::size_t i = 0; i < (std::size_t)extent.area(); ++i) {
        solid += (matte.pixels[i * 4 + 3] >= 1.f) ? 1 : 0;
    }
    const EdgePushReference::Comparison comparison = EdgePushReference::compare(extent, expected, out.pixels);
    for (const std::string& message : comparison.firstMismatches) {
        ADD_FAILURE() << message;
    }
    EXPECT_GT(solid, (std::size_t)100) << "the matte holds pixels";
    EXPECT_GT((std::size_t)extent.area() - solid, (std::size_t)1000) << "the matte leaves pixels to fill";
    EXPECT_EQ((std::size_t)extent.area(), comparison.compared);
    EXPECT_EQ((std::size_t)0, comparison.mismatches);
}

// The exact nearest-seed transform against brute force, every pixel of positive weight a seed:
// random seed sets in extents of every shape, dense blobs whose inside is solid, the lower index
// winning ties, and seeds (5,7) and (1,3) in 8 x 8, where pixel (7,2) is nearest to (5,7).
TEST(NativeEdgeClampNearestSeeds, MatchesBruteForce)
{
    const auto check = [](int w, int h, const std::vector<float>& weights) {
        std::vector<uint32_t> nearest;
        RenderCancellation never([]() { return false; });
        EXPECT_TRUE(EdgeClampFill::nearestSeeds(weights, w, h, &nearest, 1, never));
        int bad = 0;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                long best = -1;
                uint32_t want = 0xFFFFFFFFu;
                for (int s = 0; s < w * h; ++s) {
                    if (!(weights[(std::size_t)s] > 0.f)) {
                        continue;
                    }
                    const long dx = s % w - x;
                    const long dy = s / w - y;
                    const long d = dx * dx + dy * dy;
                    if ((best < 0) || (d < best)) {
                        best = d;
                        want = (uint32_t)s;
                    }
                }
                bad += (nearest[(std::size_t)y * w + x] != want) ? 1 : 0;
            }
        }

        return bad;
    };

    {
        std::vector<float> weights(64, 0.f);
        weights[7 * 8 + 5] = 1.f;
        weights[3 * 8 + 1] = 0.25f;
        EXPECT_EQ(0, check(8, 8, weights));
    }
    unsigned state = 12345u;
    const auto next = [&state](unsigned n) {
        state = state * 1664525u + 1013904223u;
        return (state >> 8) % n;
    };
    int badCases = 0;
    for (int t = 0; t < 400; ++t) {
        const int w = 1 + (int)next(40);
        const int h = 1 + (int)next(40);
        std::vector<float> weights((std::size_t)w * h, 0.f);
        if ((t % 2) == 0) {
            const int count = 1 + (int)next(12);
            for (int k = 0; k < count; ++k) {
                weights[next((unsigned)(w * h))] = 0.1f + 0.1f * (float)next(10);
            }
        } else {
            const int cx = (int)next((unsigned)w);
            const int cy = (int)next((unsigned)h);
            const int r = 1 + (int)next(8);
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r) {
                        weights[(std::size_t)y * w + x] = 1.f;
                    }
                }
            }
        }
        badCases += (check(w, h, weights) != 0) ? 1 : 0;
    }
    EXPECT_EQ(0, badCases);
}

// With no solid pixel, here eroded away, the replaced colour is black, never NaN, and the render
// succeeds, smoothed or not; the alpha is the source's.
TEST_F(NativeEdgeClampTest, NothingSolidIsBlack)
{
    resetProject();
    NodePtr source = makeMatte();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 100. }));
    for (double smoothing : { 0., 10. }) {
        ASSERT_TRUE(setKnobValues(node, kEdgeClampParamSmoothing, { smoothing }));
        RenderedPlane in, out;
        ASSERT_NO_FATAL_FAILURE(renderPair(source, node, &in, &out));
        for (std::size_t i = 0; i < out.pixels.size(); ++i) {
            ASSERT_FALSE(std::isnan(out.pixels[i])) << "float " << i;
            if ((i % 4) == 3) {
                ASSERT_EQ(in.pixels[i], out.pixels[i]) << "float " << i;
            } else {
                ASSERT_EQ(0.f, out.pixels[i]) << "float " << i;
            }
        }
    }
}

// Source RoD And Format joins the project format to the region, and fills its pixels past the
// source, whose colour and alpha are 0 there, with the edge colour; Source RoD keeps the source's.
TEST_F(NativeEdgeClampTest, RoDAndFormatFillsOutsideTheSourceRoD)
{
    resetProject();
    NodePtr source = makeConstant({ kColour[0], kColour[1], kColour[2], 1. }, &kBox);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    EXPECT_EQ(kBox, pixelRoD(node));

    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    const RectI format(0, 0, kWidth, kHeight);
    ASSERT_EQ(format, pixelRoD(node));
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(node, format, &out));
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const bool inside = kBox.contains(x, y);
            ASSERT_EQ(inside ? 1.f : 0.f, at(out, x, y, 3)) << "alpha at (" << x << "," << y << ")";
            for (int c = 0; c < 3; ++c) {
                ASSERT_EQ((float)kColour[c], at(out, x, y, c)) << "(" << x << "," << y << ") channel " << c;
            }
        }
    }
}

// The colour of the contaminated ring, kRingColour, at alpha kRingAlpha around the box, which has
// alpha kBoxAlpha over the ring, 0.72: with a threshold of 0.5, the box is solid and the
// ring is not.
const RectI kRing(10, 6, 54, 42);
const double kRingColour[3] = { 0.1, 0.9, 0.1 };
const double kRingAlpha = 0.3;
const double kBoxAlpha = 0.6;

class NativeEdgeClampSoftTest
    : public NativeEdgeClampTest {
protected:
    // A soft matte: the box of kColour at kBoxAlpha over the ring of kRingColour at kRingAlpha,
    // over transparent black, with the colours premultiplied or straight.
    NodePtr makeSoftMatte(bool premultiplied)
    {
        const double box = premultiplied ? kBoxAlpha : 1.;
        const double ring = premultiplied ? kRingAlpha : 1.;
        NodePtr black = makeConstant({ 0., 0., 0., 0. }, NULL);
        NodePtr ringNode = makeConstant({ kRingColour[0] * ring, kRingColour[1] * ring, kRingColour[2] * ring, kRingAlpha }, &kRing);
        NodePtr boxNode = makeConstant({ kColour[0] * box, kColour[1] * box, kColour[2] * box, kBoxAlpha }, &kBox);

        return makeOver(makeOver(black, ringNode), boxNode);
    }
};

// A premultiplied input with Source Premultiplied and Premultiply Output comes back premultiplied:
// the solid box within a rounding, its alpha exactly, and the ring's colour replaced by the box's,
// times the ring's alpha. Without Premultiply Output the colour is the straight one.
TEST_F(NativeEdgeClampSoftTest, PremultipliedRoundTrip)
{
    resetProject();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr premultiplied = makeEdgeClamp(source);
    NodePtr straight = makeEdgeClamp(source);
    ASSERT_TRUE(bool(premultiplied) && bool(straight));
    for (const NodePtr& n : { premultiplied, straight }) {
        ASSERT_TRUE(setKnobValues(n, kEdgeFillParamSourcePremultiplied, { 1. }));
        ASSERT_TRUE(setKnobValues(n, kEdgeFillParamThreshold, { 0.5 }));
    }
    ASSERT_TRUE(setKnobValues(premultiplied, kEdgeFillParamPremultiplyOutput, { 1. }));
    RenderedPlane in, out, unpremultiplied;
    ASSERT_NO_FATAL_FAILURE(renderPair(source, premultiplied, &in, &out));
    ASSERT_NO_FATAL_FAILURE(renderPair(source, straight, &in, &unpremultiplied));
    const int y = (kBox.y1 + kBox.y2) / 2;
    const float boxAlpha = at(in, kBox.x1, y, 3);
    ASSERT_NEAR(kBoxAlpha + kRingAlpha * (1. - kBoxAlpha), boxAlpha, 1e-6);
    float boxColour[3];
    for (int c = 0; c < 3; ++c) {
        boxColour[c] = at(in, kBox.x1, y, c) / boxAlpha;
    }

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            ASSERT_EQ(at(in, x, y, 3), at(out, x, y, 3)) << "alpha at (" << x << "," << y << ")";
            ASSERT_EQ(at(in, x, y, 3), at(unpremultiplied, x, y, 3)) << "alpha at (" << x << "," << y << ")";
            if (kBox.contains(x, y)) {
                for (int c = 0; c < 3; ++c) {
                    ASSERT_NEAR(at(in, x, y, c), at(out, x, y, c), 1e-6) << "solid pixel (" << x << "," << y << ") channel " << c;
                    ASSERT_NEAR(boxColour[c], at(unpremultiplied, x, y, c), 1e-6) << "solid pixel (" << x << "," << y << ") channel " << c;
                }
            }
        }
    }
    for (int d : { 1, 3 }) {
        const int x = kBox.x1 - d;
        ASSERT_NEAR(kRingAlpha, at(in, x, y, 3), 1e-6);
        ASSERT_NEAR(kRingColour[1] * kRingAlpha, at(in, x, y, 1), 1e-6) << "the source is premultiplied";
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(boxColour[c] * kRingAlpha, at(out, x, y, c), 1e-6) << "ring pixel " << d << " out, channel " << c;
            EXPECT_NEAR(boxColour[c], at(unpremultiplied, x, y, c), 1e-6) << "ring pixel " << d << " out, channel " << c;
        }
    }
}

// A straight input without Source Premultiplied or Premultiply Output gives back its solid pixels
// bit for bit, and fills the rest, the straight colour of its transparent pixels included, with
// the extended colour.
TEST_F(NativeEdgeClampSoftTest, StraightRoundTrip)
{
    resetProject();
    NodePtr source = makeSoftMatte(false);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamThreshold, { 0.5 }));
    RenderedPlane in, out;
    ASSERT_NO_FATAL_FAILURE(renderPair(source, node, &in, &out));
    const int y = (kBox.y1 + kBox.y2) / 2;
    ASSERT_NEAR(kRingColour[1], at(in, kBox.x1 - 2, y, 1), 1e-6) << "the source is straight";

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            ASSERT_EQ(at(in, x, y, 3), at(out, x, y, 3)) << "alpha at (" << x << "," << y << ")";
            if (kBox.contains(x, y)) {
                for (int c = 0; c < 3; ++c) {
                    ASSERT_EQ(at(in, x, y, c), at(out, x, y, c)) << "solid pixel (" << x << "," << y << ") channel " << c;
                }
            }
        }
    }
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(at(in, kBox.x1, y, c), at(out, kBox.x1 - 2, y, c), 1e-4) << "ring pixel, channel " << c;
    }
}

// The threshold decides which pixels are solid: below the ring's alpha the ring is solid and keeps
// its own colour, and above the box's nothing is solid, so there is no colour to extend.
TEST_F(NativeEdgeClampSoftTest, ThresholdSetsTheSolidPixels)
{
    resetProject();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr low = makeEdgeClamp(source);
    NodePtr high = makeEdgeClamp(source);
    ASSERT_TRUE(bool(low) && bool(high));
    for (const NodePtr& n : { low, high }) {
        ASSERT_TRUE(setKnobValues(n, kEdgeFillParamSourcePremultiplied, { 1. }));
    }
    ASSERT_TRUE(setKnobValues(low, kEdgeFillParamThreshold, { 0.25 }));
    ASSERT_TRUE(setKnobValues(high, kEdgeFillParamThreshold, { 0.8 }));
    RenderedPlane in, lowOut, highOut;
    ASSERT_NO_FATAL_FAILURE(renderPair(source, low, &in, &lowOut));
    ASSERT_NO_FATAL_FAILURE(renderPair(source, high, &in, &highOut));

    const int y = (kBox.y1 + kBox.y2) / 2;
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(kRingColour[c], at(lowOut, kBox.x1 - 2, y, c), 1e-6) << "channel " << c;
        EXPECT_NEAR(at(in, kBox.x1, y, c) / at(in, kBox.x1, y, 3), at(lowOut, kBox.x1, y, c), 1e-6) << "channel " << c;
        EXPECT_NEAR(kRingColour[c], at(lowOut, 2, 2, c), 1e-6) << "outside the ring, channel " << c;
    }
    for (std::size_t i = 0; i < highOut.pixels.size(); ++i) {
        if ((i % 4) == 3) {
            ASSERT_EQ(in.pixels[i], highOut.pixels[i]) << "float " << i;
        } else {
            ASSERT_EQ(0.f, highOut.pixels[i]) << "float " << i;
        }
    }
}

// A partly solid pixel is a seed of its own: with a soft ramp across the ring's alpha, the ring's
// weight is between 0 and 1, and it keeps its own straight colour, where a boundary fill would
// blend in the box's.
TEST_F(NativeEdgeClampSoftTest, PartlySolidPixelsKeepTheirColour)
{
    resetProject();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSourcePremultiplied, { 1. }));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamThreshold, { 0.5 }));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 1. }));
    RenderedPlane in, out;
    ASSERT_NO_FATAL_FAILURE(renderPair(source, node, &in, &out));

    const int y = (kBox.y1 + kBox.y2) / 2;
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(kRingColour[c], at(out, kBox.x1 - 2, y, c), 1e-6) << "channel " << c;
        EXPECT_NEAR(kRingColour[c], at(out, kRing.x1 - 3, y, c), 1e-6) << "past the ring, channel " << c;
    }
}

// The fill reads the whole extent whatever the window, so the two halves of the frame rendered
// apart equal the whole frame rendered at once, bit for bit, smoothed or not.
TEST_F(NativeEdgeClampTest, TiledRenderMatchesWholeFrame)
{
    resetProject();
    const RectI strip(0, 0, 8, kHeight);
    const RectI corner(54, 40, kWidth, kHeight);
    NodePtr matte = makeOver(makeMatte(), makeConstant({ 0.9, 0.2, 0.1, 1. }, &strip));
    NodePtr source = makeOver(matte, makeConstant({ 0.1, 0.3, 0.9, 1. }, &corner));
    ASSERT_TRUE(bool(source));
    NodePtr tiled = makeEdgeClamp(source);
    NodePtr whole = makeEdgeClamp(source);
    ASSERT_TRUE(bool(tiled) && bool(whole));
    for (const NodePtr& node : { tiled, whole }) {
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 1.5 }));
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 0.2 }));
    }

    for (double smoothing : { 0., 9. }) {
        for (const NodePtr& node : { tiled, whole }) {
            ASSERT_TRUE(setKnobValues(node, kEdgeClampParamSmoothing, { smoothing }));
        }
        const RectI rod = pixelRoD(whole);
        ASSERT_EQ(rod, pixelRoD(tiled));
        const int half = (rod.y1 + rod.y2) / 2;
        RenderedPlane bottom, top, all;
        ASSERT_TRUE(renderRGBA(tiled, RectI(rod.x1, rod.y1, rod.x2, half), &bottom));
        ASSERT_TRUE(renderRGBA(tiled, RectI(rod.x1, half, rod.x2, rod.y2), &top));
        ASSERT_TRUE(renderRGBA(whole, rod, &all));
        for (int y = rod.y1; y < rod.y2; ++y) {
            const RenderedPlane& part = (y < half) ? bottom : top;
            for (int x = rod.x1; x < rod.x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    ASSERT_EQ(at(all, x, y, c), at(part, x, y, c)) << "smoothing " << smoothing << " (" << x << "," << y << ") channel " << c;
                }
            }
        }
    }
}

// Legacy and task-graph renders agree bit for bit, with the default and the opposite
// premultiplications, another threshold, an erosion, smoothing and the format joined to the extent,
// and with a mask and mix.
TEST_F(NativeEdgeClampTest, SameBothWays)
{
    resetProject();
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));

    const std::function<void(const std::string&)> expectSame = [&](const std::string& caseName) {
        std::vector<int> poolSizes;
        poolSizes.push_back(1);
        poolSizes.push_back(4);
        for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
            EffectInstancePtr effect = node->getEffectInstance();
            RectD rod;
            ASSERT_NE(eStatusFailed, effect->getRegionOfDefinition(effect->getRenderHash(), kTime, RenderScale::fromMipmapLevel(mipmapLevel), ViewIdx(0), &rod));
            const RectI window = rod.toPixelEnclosing(mipmapLevel, 1.);
            const RenderMismatch m = renderBothWaysDirect(node, kTime, ViewIdx(0), mipmapLevel, window, poolSizes);
            EXPECT_FALSE(m.any) << caseName << ", mipmap " << mipmapLevel << ": " << describe(m);
        }
    };
    expectSame("default");
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSourcePremultiplied, { 1. }));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamPremultiplyOutput, { 1. }));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamThreshold, { 0.2 }));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 1.5 }));
    ASSERT_TRUE(setKnobValues(node, kEdgeClampParamSmoothing, { 6. }));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    expectSame("premultiplied-eroded-smoothed-format");

    NodePtr mask = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(mask));
    setParitySourceOrigin(mask, 8, 4);
    connectNodes(mask, node, 1, true);
    ASSERT_TRUE(setKnobValues(node, "enableMask_Mask", { 1. }));
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 0.5 }));
    expectSame("premultiplied-eroded-smoothed-format-mask-mix");
}

// The weights, the fill and its smoothing are split between threads by rows and columns, each value
// computed by one thread in a fixed order, so any thread count gives the same floats.
TEST_F(NativeEdgeClampTest, FillIsTheSameOnAnyThreadCount)
{
    const RectI extent(-13, 7, -13 + 257, 7 + 193);
    const std::vector<float> source = fillSource(extent);
    for (double smoothing : { 0., 7.5 }) {
        std::vector<float> reference;
        {
            RenderCancellation never([]() { return false; });
            ASSERT_TRUE(EdgeClampFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 1.5, 1.5, smoothing, 1, never, &reference));
        }
        ASSERT_EQ((std::size_t)extent.width() * extent.height() * 4, reference.size());
        for (int nThreads : { 2, 3, 8 }) {
            RenderCancellation never([]() { return false; });
            std::vector<float> result;
            ASSERT_TRUE(EdgeClampFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 1.5, 1.5, smoothing, nThreads, never, &result));
            ASSERT_EQ(reference.size(), result.size());
            EXPECT_EQ(0, std::memcmp(reference.data(), result.data(), reference.size() * sizeof(float))) << nThreads << " threads, smoothing " << smoothing;
        }
    }
}

// An abort raised halfway through the fill's checks stops it there: it returns false, without
// asking again, smoothing included.
TEST_F(NativeEdgeClampTest, AbortedFillReturnsPromptly)
{
    const RectI extent(0, 0, 1536, 1024);
    const std::vector<float> source = fillSource(extent);

    int checks = 0;
    {
        RenderCancellation counting([&checks]() {
            ++checks;

            return false;
        });
        std::vector<float> result;
        ASSERT_TRUE(EdgeClampFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 2., 2., 8., 1, counting, &result));
    }
    ASSERT_GT(checks, 20);

    const int abortAt = checks / 2;
    int asked = 0;
    bool finished = true;
    {
        RenderCancellation aborting([&asked, abortAt]() {
            ++asked;

            return asked >= abortAt;
        });
        std::vector<float> result;
        finished = EdgeClampFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 2., 2., 8., 1, aborting, &result);
    }
    EXPECT_FALSE(finished);
    EXPECT_EQ(abortAt, asked);
}

// The fill is computed once for the windows of a frame, and again once a knob changes; the render
// hash covers each knob, Smoothing among them, so no key of its own is needed.
TEST_F(NativeEdgeClampTest, FillIsComputedOncePerFrame)
{
    resetProject();
    NodePtr node = makeEdgeClamp(makeMatte());
    ASSERT_TRUE(bool(node));
    appPTR->clearAllCaches();
    std::atomic<int> computes(0);
    std::mutex keysMutex;
    std::string keys;
    RawNodeSupport::setFrameComputedHookForTests([&computes, &keysMutex, &keys](const char* what, U64 key) {
        if (std::string(what) == kEdgeClampFillCache) {
            ++computes;
            std::lock_guard<std::mutex> lock(keysMutex);
            keys += ' ' + std::to_string(key);
        }
    });

    const RectI rod = pixelRoD(node);
    const int half = (rod.y1 + rod.y2) / 2;
    RenderedPlane bottom, top, middle, smoothed;
    EXPECT_TRUE(renderRGBA(node, RectI(rod.x1, rod.y1, rod.x2, half), &bottom, false));
    EXPECT_TRUE(renderRGBA(node, RectI(rod.x1, half, rod.x2, rod.y2), &top, false));
    EXPECT_EQ(1, computes.load()) << "keys:" << keys;

    EXPECT_TRUE(setKnobValues(node, kEdgeFillParamThreshold, { 0.5 }));
    EXPECT_TRUE(renderRGBA(node, RectI(rod.x1 + 4, rod.y1 + 4, rod.x2 - 4, rod.y2 - 4), &middle, false));
    EXPECT_EQ(2, computes.load()) << "keys:" << keys;

    EXPECT_TRUE(setKnobValues(node, kEdgeClampParamSmoothing, { 4. }));
    EXPECT_TRUE(renderRGBA(node, RectI(rod.x1 + 4, rod.y1 + 4, rod.x2 - 4, rod.y2 - 4), &smoothed, false));
    EXPECT_EQ(3, computes.load()) << "keys:" << keys;

    RawNodeSupport::setFrameComputedHookForTests(std::function<void(const char*, U64)>());
    appPTR->clearAllCaches();
}

// Smoothing 0 is the hard clamp, bit for bit: the fill is the straight colour of each pixel's
// nearest seed, with nothing blurred. A radius of at most 1, which a smoothing of sqrt(2) gives
// at most, has no taps beyond the pixel and leaves the fill as it is too.
TEST_F(NativeEdgeClampTest, SmoothingZeroIsBitIdenticalToNoSmoothing)
{
    const RectI extent(0, 0, 211, 157);
    const std::vector<float> source = fillSource(extent);
    const int width = extent.width();
    const std::size_t n = (std::size_t)width * extent.height();
    RenderCancellation never([]() { return false; });
    std::vector<float> hard;
    ASSERT_TRUE(EdgeClampFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 0., 0., 0., 4, never, &hard));
    ASSERT_EQ(n * 4, hard.size());

    const std::vector<float> weights(hard.begin(), hard.begin() + n);
    std::vector<uint32_t> seeds;
    ASSERT_TRUE(EdgeClampFill::nearestSeeds(weights, width, extent.height(), &seeds, 1, never));
    std::size_t filled = 0;
    for (std::size_t i = 0; i < n; ++i) {
        ASSERT_NE(0xFFFFFFFFu, seeds[i]);
        filled += (weights[i] > 0.f) ? 0 : 1;
        for (int c = 0; c < 3; ++c) {
            ASSERT_EQ(source[(std::size_t)c * n + seeds[i]], hard[(std::size_t)(c + 1) * n + i]) << "pixel " << i << " channel " << c;
        }
    }
    EXPECT_GT(filled, n / 2);

    std::vector<float> small;
    ASSERT_TRUE(EdgeClampFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 0., 0., 1.41421356, 4, never, &small));
    ASSERT_EQ(hard.size(), small.size());
    EXPECT_EQ(0, std::memcmp(hard.data(), small.data(), hard.size() * sizeof(float)));
}

// Raising Smoothing removes the step of the seam where two colours meet above two boxes: far from
// them the colour crosses the seam in small steps centred on it, each side well clear of it keeps
// its own colour, and right next to the boxes, closer than the radius can reach, the seam stays a
// single step.
TEST_F(NativeEdgeClampTest, SmoothingRemovesTheSeamStep)
{
    resetProject();
    const RectI wide(0, 0, 400, 300);
    const int split = 200;
    NodePtr source = makeTwoColours(wide, split);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeClampParamSmoothing, { 40. }));
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(node, wide, &out));

    const int farY = 250;
    float largestStep = 0.f;
    for (int x = split - 60; x < split + 60; ++x) {
        largestStep = std::max(largestStep, std::fabs(at(out, x + 1, farY, 0) - at(out, x, farY, 0)));
    }
    EXPECT_LT(largestStep, 0.1f);
    EXPECT_GT(at(out, split - 1, farY, 0), 0.4f);
    EXPECT_LT(at(out, split - 1, farY, 0), 0.6f);
    EXPECT_GT(at(out, split, farY, 2), 0.4f);
    EXPECT_LT(at(out, split, farY, 2), 0.6f);
    EXPECT_NEAR(1.f, at(out, split - 60, farY, 0), 1e-5);
    EXPECT_NEAR(1.f, at(out, split + 60, farY, 2), 1e-5);

    const int nearY = 20;
    EXPECT_EQ(1.f, at(out, split - 1, nearY, 0));
    EXPECT_EQ(0.f, at(out, split, nearY, 0));
}

// The blur's radius at each pixel is min(smoothing, d) / sqrt(2), its taps the offsets within it,
// and their weights fall to 0 at the radius, so that the blur grows continuously with it.
TEST(NativeEdgeClampSmoothing, RadiusAndWeights)
{
    EXPECT_FLOAT_EQ(10.f / std::sqrt(2.f), EdgeClampMath::smoothingRadius(10.f, 30.f));
    EXPECT_FLOAT_EQ(4.f / std::sqrt(2.f), EdgeClampMath::smoothingRadius(10.f, 4.f));
    EXPECT_EQ(0.f, EdgeClampMath::smoothingRadius(10.f, 0.f));
    EXPECT_EQ(0, EdgeClampMath::smoothingTaps(1.f));
    EXPECT_EQ(1, EdgeClampMath::smoothingTaps(1.5f));
    EXPECT_EQ(1, EdgeClampMath::smoothingTaps(2.f));
    EXPECT_EQ(2, EdgeClampMath::smoothingTaps(2.01f));
    EXPECT_NEAR(0.f, EdgeClampMath::smoothingWeight(4, 4.f), 1e-7);
    EXPECT_GT(EdgeClampMath::smoothingWeight(3, 4.f), 0.f);
    EXPECT_GT(EdgeClampMath::smoothingWeight(0, 4.f), EdgeClampMath::smoothingWeight(1, 4.f));

    // A step blurred at a radius just past 1 and just below it differs by little.
    float line[16];
    for (int i = 0; i < 16; ++i) {
        line[i] = (i < 8) ? 1.f : 0.f;
    }
    const float* const in[3] = { line, line, line };
    float below[3];
    float above[3];
    EdgeClampMath::smoothSample(in, 1, 16, 7, 1.f, below);
    EdgeClampMath::smoothSample(in, 1, 16, 7, 1.001f, above);
    EXPECT_EQ(1.f, below[0]);
    EXPECT_NEAR(below[0], above[0], 1e-3);
}

namespace {
const char kEdgeMaskLayerID[] = "edge";

ImageLayerDesc
edgeMaskDesc()
{
    return ImageLayerDesc(kEdgeMaskLayerID, std::vector<std::string>(1, "mask"));
}
} // namespace

class NativeEdgeClampMaskTest
    : public NativeEdgeClampSoftTest {
protected:
    void addMaskLayer()
    {
        std::string error;

        {

            const LayerRegistry::AddResultEnum added = getApp()->getProject()->addLayer(edgeMaskDesc(), LayerRegistryEntry::eOriginUser, &error);

            ASSERT_TRUE((added == LayerRegistry::eAddResultAdded) || (added == LayerRegistry::eAddResultUnchanged)) << error;
        }
    }

    void setMaskLayer(const NodePtr& node,
                      const std::string& layerID)
    {
        KnobLayerSelectPtr knob = std::dynamic_pointer_cast<KnobLayerSelect>(node->getEffectInstance()->getKnobByName(kEdgeFillParamEdgeMaskLayer));
        ASSERT_TRUE(knob != nullptr);
        knob->setLayer(layerID);
    }

    bool producesLayer(const NodePtr& node,
                       const std::string& layerID)
    {
        EffectInstancePtr effect = node->getEffectInstance();
        EffectInstance::ComponentsNeededMap comps;
        std::list<ImageLayerDesc> passThroughLayers;
        double passThroughTime = 0.;
        int passThroughView = 0;
        std::bitset<4> processChannels;
        EffectInstance::ProcessChannelsPerPlaneMap perPlane;
        int passThroughInput = -1;

        effect->getComponentsNeededAndProduced_public(effect->getRenderHash(), kTime, ViewIdx(0), &comps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &perPlane, &passThroughInput);
        const std::list<ImageLayerDesc>& produced = comps[-1];
        for (const ImageLayerDesc& layer : produced) {
            if (layer.getLayerID() == layerID) {
                return true;
            }
        }

        return false;
    }

    bool renderWithMask(const NodePtr& node,
                        const RectI& window,
                        RenderedPlane* colour,
                        RenderedPlane* mask)
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        layers.push_back(edgeMaskDesc());
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error);
        EXPECT_TRUE(ok) << error;
        if (!ok || (planes.size() != 2) || (planes[0].channels.size() != 4) || (planes[1].channels.size() != 1)) {
            return false;
        }
        *colour = planes[0];
        *mask = planes[1];

        return true;
    }
};

// With a softness of 1 and a threshold of 0.5 the solid weight is the matte value, so the edge
// mask of a soft source is alpha * (1 - alpha), in the layer the knob names; the colour and alpha
// are those of the same node with no mask layer.
TEST_F(NativeEdgeClampMaskTest, MaskOfSoftSourceMatchesAnalytically)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr withMask = makeEdgeClamp(source);
    NodePtr without = makeEdgeClamp(source);
    ASSERT_TRUE(bool(withMask) && bool(without));
    for (const NodePtr& n : { withMask, without }) {
        ASSERT_TRUE(setKnobValues(n, kEdgeFillParamSourcePremultiplied, { 1. }));
        ASSERT_TRUE(setKnobValues(n, kEdgeFillParamThreshold, { 0.5 }));
        ASSERT_TRUE(setKnobValues(n, kEdgeFillParamSoftness, { 1. }));
    }
    EXPECT_TRUE(producesLayer(withMask, kEdgeMaskLayerID)) << "the default Edge Mask Layer";
    ASSERT_NO_FATAL_FAILURE(setMaskLayer(without, std::string()));
    EXPECT_FALSE(producesLayer(without, kEdgeMaskLayerID));

    const RectI rod = pixelRoD(withMask);
    RenderedPlane colour, mask, in, plain;
    ASSERT_TRUE(renderWithMask(withMask, rod, &colour, &mask));
    ASSERT_TRUE(renderRGBA(source, rod, &in));
    ASSERT_TRUE(renderRGBA(without, rod, &plain));
    ASSERT_EQ(plain.pixels.size(), colour.pixels.size());
    for (std::size_t i = 0; i < plain.pixels.size(); ++i) {
        ASSERT_EQ(plain.pixels[i], colour.pixels[i]) << "float " << i;
    }
    ASSERT_EQ((std::size_t)rod.area(), mask.pixels.size());
    for (int y = rod.y1; y < rod.y2; ++y) {
        for (int x = rod.x1; x < rod.x2; ++x) {
            const float a = at(in, x, y, 3);
            const float m = mask.pixels[(std::size_t)(y - rod.y1) * rod.width() + (std::size_t)(x - rod.x1)];
            ASSERT_NEAR(a * (1.f - a), m, 1e-6) << "(" << x << "," << y << ")";
        }
    }
}

// A step threshold above the ring and below the box: the ring's alpha is all edge, the box's none.
TEST_F(NativeEdgeClampMaskTest, StepThresholdMask)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSourcePremultiplied, { 1. }));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamThreshold, { 0.5 }));
    ASSERT_NO_FATAL_FAILURE(setMaskLayer(node, kEdgeMaskLayerID));

    const RectI rod = pixelRoD(node);
    RenderedPlane colour, mask;
    ASSERT_TRUE(renderWithMask(node, rod, &colour, &mask));
    const int y = (kBox.y1 + kBox.y2) / 2;
    const std::size_t row = (std::size_t)(y - rod.y1) * rod.width();
    EXPECT_EQ(0.f, mask.pixels[row + (std::size_t)(kBox.x1 - rod.x1)]);
    EXPECT_NEAR(kRingAlpha, mask.pixels[row + (std::size_t)(kBox.x1 - 2 - rod.x1)], 1e-6);
    EXPECT_EQ(0.f, mask.pixels[row + (std::size_t)(0 - rod.x1)]);
}

// Past the source's region, in the format, the edge mask is 0; inside it the unsolid alpha is the mask.
TEST_F(NativeEdgeClampMaskTest, MaskIsZeroOutsideSourceRoD)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeConstant({ 0.3 * kColour[0], 0.3 * kColour[1], 0.3 * kColour[2], 0.3 }, &kBox);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeClamp(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamThreshold, { 0.5 }));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    ASSERT_NO_FATAL_FAILURE(setMaskLayer(node, kEdgeMaskLayerID));

    const RectI format(0, 0, kWidth, kHeight);
    ASSERT_EQ(format, pixelRoD(node));
    RenderedPlane colour, mask;
    ASSERT_TRUE(renderWithMask(node, format, &colour, &mask));
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const float m = mask.pixels[(std::size_t)y * kWidth + (std::size_t)x];
            if (kBox.contains(x, y)) {
                ASSERT_NEAR(0.3, m, 1e-6) << "(" << x << "," << y << ")";
            } else {
                ASSERT_EQ(0.f, m) << "(" << x << "," << y << ")";
            }
        }
    }
}

// A render of the edge mask layer alone reads the source's colour layer as a render of colour and
// mask does, so it gives the same mask.
TEST_F(NativeEdgeClampMaskTest, MaskAloneMatchesMaskWithColour)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr alone = makeEdgeClamp(source);
    NodePtr both = makeEdgeClamp(source);
    ASSERT_TRUE(bool(alone) && bool(both));
    for (const NodePtr& n : { alone, both }) {
        ASSERT_TRUE(setKnobValues(n, kEdgeFillParamSourcePremultiplied, { 1. }));
        ASSERT_TRUE(setKnobValues(n, kEdgeFillParamThreshold, { 0.5 }));
        ASSERT_TRUE(setKnobValues(n, kEdgeFillParamSoftness, { 1. }));
        ASSERT_NO_FATAL_FAILURE(setMaskLayer(n, kEdgeMaskLayerID));
    }

    const RectI rod = pixelRoD(alone);
    std::list<ImageLayerDesc> layers;
    layers.push_back(edgeMaskDesc());
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(alone, kTime, ViewIdx(0), 0, rod, layers, &planes, &error)) << error;
    ASSERT_EQ(1u, planes.size());
    ASSERT_EQ(1u, planes[0].channels.size());
    RenderedPlane colour, mask;
    ASSERT_TRUE(renderWithMask(both, rod, &colour, &mask));
    ASSERT_EQ(mask.pixels.size(), planes[0].pixels.size());
    bool anyEdge = false;
    for (std::size_t i = 0; i < mask.pixels.size(); ++i) {
        ASSERT_EQ(mask.pixels[i], planes[0].pixels[i]) << "float " << i;
        anyEdge = anyEdge || (mask.pixels[i] > 0.f);
    }
    EXPECT_TRUE(anyEdge);
}

// The fill is cached for every plane, so a render of the edge mask layer alone, made first, must
// read the Matte input's colour layer: a fill made from the Matte's edge mask layer, which it does
// not have, would find nothing solid and leave the colour black.
TEST_F(NativeEdgeClampMaskTest, MaskAloneFirstReadsTheMatteColour)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeConstant({ 0.1, 0.5, 0.9, 1. }, NULL);
    NodePtr matte = makeMatte();
    ASSERT_TRUE(bool(source) && bool(matte));
    NodePtr withMask = makeEdgeClamp(source);
    NodePtr plain = makeEdgeClamp(source);
    ASSERT_TRUE(bool(withMask) && bool(plain));
    for (const NodePtr& n : { withMask, plain }) {
        connectNodes(matte, n, kEdgeClampInputMatte, true);
        ASSERT_TRUE(setKnobValue(n, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)));
    }
    ASSERT_NO_FATAL_FAILURE(setMaskLayer(withMask, kEdgeMaskLayerID));
    ASSERT_NO_FATAL_FAILURE(setMaskLayer(plain, std::string()));

    const RectI rod = pixelRoD(withMask);
    std::list<ImageLayerDesc> layers;
    layers.push_back(edgeMaskDesc());
    std::vector<RenderedPlane> planes;
    std::string error;
    appPTR->clearAllCaches();
    ASSERT_TRUE(renderNodePlanesDirect(withMask, kTime, ViewIdx(0), 0, rod, layers, &planes, &error, false)) << error;
    ASSERT_EQ(1u, planes.size());
    ASSERT_EQ((std::size_t)rod.area(), planes[0].pixels.size());
    const int y = (kBox.y1 + kBox.y2) / 2;
    const std::size_t row = (std::size_t)(y - rod.y1) * rod.width();
    EXPECT_EQ(0.f, planes[0].pixels[row + (std::size_t)((kBox.x1 + kBox.x2) / 2 - rod.x1)]) << "the matte's box is solid";
    EXPECT_EQ(1.f, planes[0].pixels[row]) << "past the matte's box is all edge";

    RenderedPlane colour, expected;
    const bool colourRendered = renderRGBA(withMask, rod, &colour, false);
    appPTR->clearAllCaches();
    ASSERT_TRUE(colourRendered);
    ASSERT_TRUE(renderRGBA(plain, rod, &expected));
    ASSERT_EQ(expected.pixels.size(), colour.pixels.size());
    for (std::size_t i = 0; i < expected.pixels.size(); ++i) {
        ASSERT_EQ(expected.pixels[i], colour.pixels[i]) << "float " << i;
    }
    EXPECT_FLOAT_EQ(0.5f, at(colour, rod.x1, y, 1));
}
