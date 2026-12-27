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
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Filter/EdgeSmear.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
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

const double kFillLuma[3] = { 0.2722287, 0.6740818, 0.0536895 };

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

// byPassCache empties every cache before and after the render, the smear's too.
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

// A value in [0, 1) from the bits of i, the same on every run.
float
noise(uint32_t i)
{
    uint32_t h = i * 2654435761u + 0x9e3779b9u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    h *= 3266489917u;
    h ^= h >> 16;

    return (float)(h >> 8) / 16777216.f;
}

// Planar red, green, blue and alpha over extent: noise in each colour, opaque inside the disc of
// radius around the extent's centre and transparent outside it.
std::vector<float>
discSource(const RectI& extent,
           float radius)
{
    const int width = extent.width();
    const int height = extent.height();
    const std::size_t n = (std::size_t)width * height;
    std::vector<float> planes(n * 4, 0.f);
    const float cx = 0.5f * width;
    const float cy = 0.5f * height;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = (std::size_t)y * width + x;
            for (int c = 0; c < 3; ++c) {
                planes[(std::size_t)c * n + i] = noise((uint32_t)(i * 3 + c));
            }
            const float dx = x + 0.5f - cx;
            const float dy = y + 0.5f - cy;
            planes[3 * n + i] = (dx * dx + dy * dy < radius * radius) ? 1.f : 0.f;
        }
    }

    return planes;
}

// A smooth source over extent, opaque only in a few discs and a soft ramp, so that most pixels are
// smeared and far from the solid ones.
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

// The variance of the red, green and blue planes of result, the first at plane firstPlane, over the
// pixels band picks, the three channels pooled: firstPlane is 1 for a fill result, whose first plane
// is the weights, and 0 for a source.
double
bandVariance(const std::vector<float>& result,
             std::size_t n,
             const std::function<bool(std::size_t)>& band,
             std::size_t* count,
             int firstPlane = 1)
{
    double sum = 0.;
    double squares = 0.;
    std::size_t k = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (!band(i)) {
            continue;
        }
        for (int c = firstPlane; c < firstPlane + 3; ++c) {
            const double v = result[(std::size_t)c * n + i];
            sum += v;
            squares += v * v;
            ++k;
        }
    }
    *count = k;
    if (!k) {
        return 0.;
    }
    const double mean = sum / (double)k;

    return squares / (double)k - mean * mean;
}

} // namespace

class NativeEdgeSmearTest
    : public BaseTest {
protected:
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "nativeEdgeSmear64x48", 1.));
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

    // The matte with a red strip on its left edge and a blue corner, so that the smear has colours
    // to move.
    NodePtr makeColours()
    {
        const RectI strip(0, 0, 8, kHeight);
        const RectI corner(54, 40, kWidth, kHeight);
        NodePtr withStrip = makeOver(makeMatte(), makeConstant({ 0.9, 0.2, 0.1, 1. }, &strip));

        return withStrip ? makeOver(withStrip, makeConstant({ 0.1, 0.3, 0.9, 1. }, &corner)) : NodePtr();
    }

    NodePtr makeEdgeSmear(const NodePtr& source)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGESMEAR), PLUGIN_MAJOR_NATRON_EDGESMEAR);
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

TEST_F(NativeEdgeSmearTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_EDGESMEAR, PLUGIN_MAJOR_NATRON_EDGESMEAR, "EdgeSmear");
}

TEST_F(NativeEdgeSmearTest, InputsAndKnobs)
{
    resetProject();
    NodePtr node = makeEdgeSmear(NodePtr());
    ASSERT_TRUE(isNative(node));
    EXPECT_EQ(std::string("Source"), node->getInputLabel(0));
    EXPECT_EQ(std::string("Mask"), node->getInputLabel(1));
    EXPECT_EQ(std::string(kEdgeFillInputMatteLabel), node->getInputLabel(kEdgeSmearInputMatte));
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
    KnobChoicePtr filter = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kResamplerParamFilterType));
    ASSERT_TRUE(bool(filter));
    EXPECT_EQ(std::string("Filter"), filter->getLabel());
    EXPECT_EQ((int)Resampler::eFilterCubic, filter->getValue());
    KnobBoolPtr clamp = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kResamplerParamFilterClamp));
    ASSERT_TRUE(bool(clamp));
    EXPECT_EQ(std::string("Clamp"), clamp->getLabel());
    EXPECT_FALSE(clamp->getValue());
    KnobIntPtr lobes = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kResamplerParamLobes));
    ASSERT_TRUE(bool(lobes));
    EXPECT_EQ(std::string("Lobes"), lobes->getLabel());
    KnobDoublePtr bicubicB = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kResamplerParamBicubicB));
    ASSERT_TRUE(bool(bicubicB));
    EXPECT_EQ(std::string("Bicubic B"), bicubicB->getLabel());
    KnobDoublePtr bicubicC = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kResamplerParamBicubicC));
    ASSERT_TRUE(bool(bicubicC));
    EXPECT_EQ(std::string("Bicubic C"), bicubicC->getLabel());
    KnobChoicePtr fillExtent = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kEdgeFillParamFillExtent));
    ASSERT_TRUE(bool(fillExtent));
    EXPECT_EQ((int)eEdgeFillExtentSourceRoD, fillExtent->getValue());
    EXPECT_TRUE(bool(node->getKnobByName(kEdgeFillParamEdgeMaskLayer)));
    EXPECT_FALSE(bool(node->getKnobByName(kEdgeModeParam)));
    KnobBoolPtr premultiplyOutput = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kEdgeFillParamPremultiplyOutput));
    ASSERT_TRUE(bool(premultiplyOutput));
    EXPECT_FALSE(premultiplyOutput->getValue());

    // The panel order: the kit's, with the filter row after Erode.
    const std::vector<KnobIPtr> knobs = node->getEffectInstance()->getKnobs_mt_safe();
    const std::vector<std::string> expected = { kEdgeFillParamMatte, kEdgeFillParamSourcePremultiplied, kEdgeFillParamThreshold, kEdgeFillParamSoftness, kEdgeFillParamErode, kResamplerParamFilterType, kResamplerParamFilterClamp, kResamplerParamLobes, kResamplerParamBicubicB, kResamplerParamBicubicC, kEdgeFillParamFillExtent, kEdgeFillParamEdgeMaskLayer, kEdgeFillParamPremultiplyOutput };
    std::vector<std::string> order;
    for (const KnobIPtr& knob : knobs) {
        const std::string name = knob->getName();
        if (std::find(expected.begin(), expected.end(), name) != expected.end()) {
            order.push_back(name);
        }
    }
    EXPECT_EQ(expected, order);
}

// Solid pixels of several colours keep theirs bit for bit, whatever the filter, and every alpha is
// the source's.
TEST_F(NativeEdgeSmearTest, SolidPixelsAreUnchanged)
{
    resetProject();
    NodePtr source = makeColours();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeSmear(source);
    ASSERT_TRUE(bool(node));

    for (const char* filter : { "cubic", "impulse", "lanczos4" }) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
        RenderedPlane in, out;
        ASSERT_NO_FATAL_FAILURE(renderPair(source, node, &in, &out));
        int solid = 0;
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                ASSERT_EQ(at(in, x, y, 3), at(out, x, y, 3)) << filter << " alpha at (" << x << "," << y << ")";
                if (at(in, x, y, 3) < 1.f) {
                    continue;
                }
                ++solid;
                for (int c = 0; c < 3; ++c) {
                    ASSERT_EQ(at(in, x, y, c), at(out, x, y, c)) << filter << " solid pixel (" << x << "," << y << ") channel " << c;
                }
            }
        }
        EXPECT_GT(solid, kBox.width() * kBox.height()) << filter;
    }
}

// With no seam blur and the Impulse filter, each clear pixel reads the clean plate at its nearest
// seed exactly, which is the source's colour there: EdgePush's brute-force nearest seed, ties
// included. Cubic is exact at a pixel's centre, but the coordinates' Jacobians across a jump between
// seeds widen it, so only Impulse is compared.
TEST(NativeEdgeSmearFill, NoSeamBlurMatchesBruteForceNearestSeed)
{
    const RectI extent(5, -3, 5 + 61, -3 + 47);
    const int width = extent.width();
    const int height = extent.height();
    const std::size_t n = (std::size_t)width * height;
    std::vector<float> source = discSource(extent, 11.f);
    // A second solid region, so that seams between nearest seeds cross the extent.
    for (int y = 2; y < 9; ++y) {
        for (int x = 3; x < 13; ++x) {
            source[3 * n + (std::size_t)y * width + x] = 1.f;
        }
    }

    EdgeFillParams params;
    RenderCancellation never([]() { return false; });
    std::vector<float> result;
    ASSERT_TRUE(EdgeSmearFill::compute(params, kFillLuma, nullptr, extent, source.data(), 0., 0., Resampler::FilterSpec(Resampler::eFilterImpulse), false, 1, never, &result, 0.f));
    ASSERT_EQ(n * 4, result.size());

    std::vector<float> interleaved(n * 4);
    std::vector<char> solid(n);
    for (std::size_t i = 0; i < n; ++i) {
        for (int c = 0; c < 4; ++c) {
            interleaved[i * 4 + c] = source[(std::size_t)c * n + i];
        }
        solid[i] = source[3 * n + i] >= 1.f;
    }
    std::vector<float> expected;
    EdgePushReference::bruteFromSolid(extent, interleaved, solid, &expected);
    std::vector<float> actual(n * 4);
    for (std::size_t i = 0; i < n; ++i) {
        for (int c = 0; c < 3; ++c) {
            actual[i * 4 + c] = result[(std::size_t)(c + 1) * n + i];
        }
        actual[i * 4 + 3] = source[3 * n + i];
        ASSERT_EQ(solid[i] ? 1.f : 0.f, result[i]) << "weight " << i;
    }
    const EdgePushReference::Comparison comparison = EdgePushReference::compare(extent, expected, actual);
    for (const std::string& message : comparison.firstMismatches) {
        ADD_FAILURE() << message;
    }
    EXPECT_EQ(n, comparison.compared);
    EXPECT_EQ((std::size_t)0, comparison.mismatches);
}

// A noise texture inside a disc carries into the first ring of pixels around it better under the
// default Cubic filter than under EdgePush's colour fill, which averages the edge. The disc's
// variance is the source's: EdgePush's fill planes hold the nearest edge colour inside the disc
// too, not the source.
TEST(NativeEdgeSmearFill, DefaultFilterKeepsMoreGrainThanEdgePush)
{
    const RectI extent(0, 0, 256, 256);
    const float radius = 80.f;
    const std::size_t n = (std::size_t)extent.area();
    const std::vector<float> source = discSource(extent, radius);
    const auto distance = [&extent](std::size_t i) {
        const float dx = (float)(i % extent.width()) + 0.5f - 0.5f * extent.width();
        const float dy = (float)(i / extent.width()) + 0.5f - 0.5f * extent.height();

        return std::sqrt(dx * dx + dy * dy);
    };
    const auto inside = [&](std::size_t i) { return distance(i) < radius - 2.f; };
    const auto firstRing = [&](std::size_t i) {
        const float d = distance(i);

        return (d >= radius) && (d < radius + 1.f);
    };

    std::size_t count = 0;
    const double disc = bandVariance(source, n, inside, &count, 0);
    ASSERT_GT(count, (std::size_t)10000);
    ASSERT_GT(disc, 0.05);

    EdgeFillParams params;
    RenderCancellation never([]() { return false; });
    std::vector<float> pushed;
    ASSERT_TRUE(EdgePushFill::compute(params, kFillLuma, nullptr, extent, source.data(), 0., 0., 1, never, &pushed));
    std::vector<float> smeared;
    ASSERT_TRUE(EdgeSmearFill::compute(params, kFillLuma, nullptr, extent, source.data(), 0., 0., Resampler::FilterSpec(Resampler::eFilterCubic), false, 1, never, &smeared));

    std::size_t smearCount = 0;
    const double smear = bandVariance(smeared, n, firstRing, &smearCount);
    ASSERT_GT(smearCount, (std::size_t)400);
    std::size_t pushCount = 0;
    const double push = bandVariance(pushed, n, firstRing, &pushCount);
    EXPECT_GT(smear, push);
}

// With no solid pixel, here eroded away, the smeared colour is black, never NaN, and the render
// succeeds whatever the filter; the alpha is the source's.
TEST_F(NativeEdgeSmearTest, NothingSolidIsBlack)
{
    resetProject();
    NodePtr source = makeMatte();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeSmear(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 100. }));
    for (const char* filter : { "cubic", "impulse", "sinc" }) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
        RenderedPlane in, out;
        ASSERT_NO_FATAL_FAILURE(renderPair(source, node, &in, &out));
        for (std::size_t i = 0; i < out.pixels.size(); ++i) {
            ASSERT_FALSE(std::isnan(out.pixels[i])) << filter << " float " << i;
            if ((i % 4) == 3) {
                ASSERT_EQ(in.pixels[i], out.pixels[i]) << filter << " float " << i;
            } else {
                ASSERT_EQ(0.f, out.pixels[i]) << filter << " float " << i;
            }
        }
    }
}

// The smear reads the whole extent whatever the window, so the two halves of the frame rendered
// apart equal the whole frame rendered at once, bit for bit, for each filter.
TEST_F(NativeEdgeSmearTest, TiledRenderMatchesWholeFrame)
{
    resetProject();
    NodePtr source = makeColours();
    ASSERT_TRUE(bool(source));
    NodePtr tiled = makeEdgeSmear(source);
    NodePtr whole = makeEdgeSmear(source);
    ASSERT_TRUE(bool(tiled) && bool(whole));
    for (const NodePtr& node : { tiled, whole }) {
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 1.5 }));
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 0.2 }));
    }

    for (const char* filter : { "cubic", "impulse", "lanczos4" }) {
        for (const NodePtr& node : { tiled, whole }) {
            ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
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
                    ASSERT_EQ(at(all, x, y, c), at(part, x, y, c)) << filter << " (" << x << "," << y << ") channel " << c;
                }
            }
        }
    }
}

// Legacy and task-graph renders agree bit for bit, with the default and the opposite
// premultiplications, another threshold, an erosion, another filter with its clamp and the format
// joined to the extent, and with a mask and mix.
TEST_F(NativeEdgeSmearTest, SameBothWays)
{
    resetProject();
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    NodePtr node = makeEdgeSmear(source);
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
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("keys")));
    ASSERT_TRUE(setKnobValues(node, kResamplerParamFilterClamp, { 1. }));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    expectSame("premultiplied-eroded-keys-clamped-format");

    NodePtr mask = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(mask));
    setParitySourceOrigin(mask, 8, 4);
    connectNodes(mask, node, 1, true);
    ASSERT_TRUE(setKnobValues(node, "enableMask_Mask", { 1. }));
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 0.5 }));
    expectSame("premultiplied-eroded-keys-clamped-format-mask-mix");
}

// The weights, the fills and the resampling are split between threads by rows and columns, each
// value computed by one thread in a fixed order, so any thread count gives the same floats.
TEST(NativeEdgeSmearFill, FillIsTheSameOnAnyThreadCount)
{
    const RectI extent(-13, 7, -13 + 257, 7 + 193);
    const std::vector<float> source = fillSource(extent);
    for (Resampler::FilterEnum filter : { Resampler::eFilterCubic, Resampler::eFilterImpulse, Resampler::eFilterLanczos4 }) {
        std::vector<float> reference;
        {
            RenderCancellation never([]() { return false; });
            ASSERT_TRUE(EdgeSmearFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 1.5, 1.5, Resampler::FilterSpec(filter), false, 1, never, &reference));
        }
        ASSERT_EQ((std::size_t)extent.width() * extent.height() * 4, reference.size());
        for (int nThreads : { 2, 3, 8 }) {
            RenderCancellation never([]() { return false; });
            std::vector<float> result;
            ASSERT_TRUE(EdgeSmearFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 1.5, 1.5, Resampler::FilterSpec(filter), false, nThreads, never, &result));
            ASSERT_EQ(reference.size(), result.size());
            EXPECT_EQ(0, std::memcmp(reference.data(), result.data(), reference.size() * sizeof(float))) << nThreads << " threads, filter " << (int)filter;
        }
    }
}

// An abort raised halfway through the smear's checks stops it there: it returns false, without
// asking again.
TEST(NativeEdgeSmearFill, AbortedFillReturnsPromptly)
{
    const RectI extent(0, 0, 1536, 1024);
    const std::vector<float> source = fillSource(extent);
    const Resampler::FilterSpec filter(Resampler::eFilterLanczos4);

    int checks = 0;
    {
        RenderCancellation counting([&checks]() {
            ++checks;

            return false;
        });
        std::vector<float> result;
        ASSERT_TRUE(EdgeSmearFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 2., 2., filter, false, 1, counting, &result));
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
        finished = EdgeSmearFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 2., 2., filter, false, 1, aborting, &result);
    }
    EXPECT_FALSE(finished);
    EXPECT_EQ(abortAt, asked);
}

// The smear is computed once for the windows of a frame, and again once a knob changes, the filter
// among them.
TEST_F(NativeEdgeSmearTest, FillIsComputedOncePerFrame)
{
    resetProject();
    NodePtr node = makeEdgeSmear(makeMatte());
    ASSERT_TRUE(bool(node));
    appPTR->clearAllCaches();
    std::atomic<int> computes(0);
    std::mutex keysMutex;
    std::string keys;
    RawNodeSupport::setFrameComputedHookForTests([&computes, &keysMutex, &keys](const char* what, U64 key) {
        if (std::string(what) == kEdgeSmearFillCache) {
            ++computes;
            std::lock_guard<std::mutex> lock(keysMutex);
            keys += ' ' + std::to_string(key);
        }
    });

    const RectI rod = pixelRoD(node);
    const int half = (rod.y1 + rod.y2) / 2;
    const RectI middle(rod.x1 + 4, rod.y1 + 4, rod.x2 - 4, rod.y2 - 4);
    RenderedPlane bottom, top, thresholded, filtered;
    EXPECT_TRUE(renderRGBA(node, RectI(rod.x1, rod.y1, rod.x2, half), &bottom, false));
    EXPECT_TRUE(renderRGBA(node, RectI(rod.x1, half, rod.x2, rod.y2), &top, false));
    EXPECT_EQ(1, computes.load()) << "keys:" << keys;

    EXPECT_TRUE(setKnobValues(node, kEdgeFillParamThreshold, { 0.5 }));
    EXPECT_TRUE(renderRGBA(node, middle, &thresholded, false));
    EXPECT_EQ(2, computes.load()) << "keys:" << keys;

    EXPECT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("impulse")));
    EXPECT_TRUE(renderRGBA(node, middle, &filtered, false));
    EXPECT_EQ(3, computes.load()) << "keys:" << keys;

    RawNodeSupport::setFrameComputedHookForTests(std::function<void(const char*, U64)>());
    appPTR->clearAllCaches();
}

namespace {
const char kEdgeMaskLayerID[] = "edge";

ImageLayerDesc
edgeMaskDesc()
{
    return ImageLayerDesc(kEdgeMaskLayerID, std::vector<std::string>(1, "mask"));
}
} // namespace

class NativeEdgeSmearMaskTest
    : public NativeEdgeSmearTest {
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
};

// The fill is cached for every plane, so a render of the edge mask layer alone, made first, must
// read the Matte input's colour layer: a fill made from the Matte's edge mask layer, which it does
// not have, would find nothing solid and leave the colour black.
TEST_F(NativeEdgeSmearMaskTest, MaskAloneFirstReadsTheMatteColour)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeConstant({ 0.1, 0.5, 0.9, 1. }, NULL);
    NodePtr matte = makeMatte();
    ASSERT_TRUE(bool(source) && bool(matte));
    NodePtr withMask = makeEdgeSmear(source);
    NodePtr plain = makeEdgeSmear(source);
    ASSERT_TRUE(bool(withMask) && bool(plain));
    for (const NodePtr& n : { withMask, plain }) {
        connectNodes(matte, n, kEdgeSmearInputMatte, true);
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

    std::vector<RenderedPlane> colourPlanes;
    const bool colourRendered = renderNodePlanesDirect(withMask, kTime, ViewIdx(0), 0, rod, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &colourPlanes, &error, false);
    appPTR->clearAllCaches();
    ASSERT_TRUE(colourRendered) << error;
    ASSERT_EQ(1u, colourPlanes.size());
    const RenderedPlane& colour = colourPlanes[0];
    RenderedPlane expected;
    ASSERT_TRUE(renderRGBA(plain, rod, &expected));
    ASSERT_EQ(expected.pixels.size(), colour.pixels.size());
    for (std::size_t i = 0; i < expected.pixels.size(); ++i) {
        ASSERT_EQ(expected.pixels[i], colour.pixels[i]) << "float " << i;
    }
    EXPECT_FLOAT_EQ(0.5f, at(colour, rod.x1, y, 1));
}
