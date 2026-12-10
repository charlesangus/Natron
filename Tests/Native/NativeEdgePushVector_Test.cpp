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
#include <cstdint>
#include <cstring>
#include <functional>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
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
#include "Engine/Nodes/Filter/EdgePushVector.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Nodes/NativeEffectBase.h"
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

bool
renderRGBA(const NodePtr& node,
           const RectI& window,
           RenderedPlane* plane)
{
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error, true);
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

// Planar red, green, blue and alpha over extent: colour inside the disc of radius around the
// extent's centre, opaque there, and transparent black outside it.
std::vector<float>
discSource(const RectI& extent,
           float radius,
           const float colour[3])
{
    const int width = extent.width();
    const int height = extent.height();
    const std::size_t n = (std::size_t)width * height;
    std::vector<float> planes(n * 4, 0.f);

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float dx = x + 0.5f - 0.5f * width;
            const float dy = y + 0.5f - 0.5f * height;
            if (dx * dx + dy * dy >= radius * radius) {
                continue;
            }
            const std::size_t i = (std::size_t)y * width + x;
            for (int c = 0; c < 3; ++c) {
                planes[(std::size_t)c * n + i] = colour[c];
            }
            planes[3 * n + i] = 1.f;
        }
    }

    return planes;
}

// The distance of pixel i's centre from the edge of the disc of discSource(), negative inside.
float
discDistance(const RectI& extent,
             float radius,
             std::size_t i)
{
    const float dx = (float)(i % extent.width()) + 0.5f - 0.5f * extent.width();
    const float dy = (float)(i / extent.width()) + 0.5f - 0.5f * extent.height();

    return std::sqrt(dx * dx + dy * dy) - radius;
}

// A smooth source over extent, opaque only in a few discs and a soft ramp.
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

    params.threshold = 0.5;
    params.softness = 0.2;

    return params;
}

bool
computeFill(const EdgeFillParams& params,
            const RectI& extent,
            const std::vector<float>& source,
            const EdgePushVectorFill::Settings& settings,
            std::vector<float>* result,
            int nThreads = 1)
{
    RenderCancellation never([]() { return false; });

    return EdgePushVectorFill::compute(params, kFillLuma, nullptr, extent, source.data(), 0., 0., settings, nThreads, never, result);
}

} // namespace

class NativeEdgePushVectorTest
    : public BaseTest {
protected:
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "nativeEdgePushVector64x48", 1.));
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

    // a over b.
    NodePtr makeOver(const NodePtr& b,
                     const NodePtr& a)
    {
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
        EXPECT_TRUE(bool(merge));
        if (!merge || !a || !b) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValue(merge, kNativeMergeParamOperation, std::string("over")));
        connectNodes(b, merge, 0, true);
        connectNodes(a, merge, 1, true);

        return merge;
    }

    // An opaque box of kColour over transparent black covering the format.
    NodePtr makeMatte()
    {
        return makeOver(makeConstant({ 0., 0., 0., 0. }, NULL), makeConstant({ kColour[0], kColour[1], kColour[2], 1. }, &kBox));
    }

    // The matte with a red strip on its left edge and a blue corner, so that the push has colours
    // to move.
    NodePtr makeColours()
    {
        const RectI strip(0, 0, 8, kHeight);
        const RectI corner(54, 40, kWidth, kHeight);
        NodePtr withStrip = makeOver(makeMatte(), makeConstant({ 0.9, 0.2, 0.1, 1. }, &strip));

        return withStrip ? makeOver(withStrip, makeConstant({ 0.1, 0.3, 0.9, 1. }, &corner)) : NodePtr();
    }

    NodePtr makeEdgePushVector(const NodePtr& source)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEPUSHVECTOR), PLUGIN_MAJOR_NATRON_EDGEPUSHVECTOR);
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

TEST_F(NativeEdgePushVectorTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_EDGEPUSHVECTOR, PLUGIN_MAJOR_NATRON_EDGEPUSHVECTOR, "EdgePushVector");
}

TEST_F(NativeEdgePushVectorTest, InputsAndKnobs)
{
    resetProject();
    NodePtr node = makeEdgePushVector(NodePtr());
    ASSERT_TRUE(isNative(node));
    EXPECT_EQ(std::string("Source"), node->getInputLabel(0));
    EXPECT_EQ(std::string("Mask"), node->getInputLabel(1));
    EXPECT_EQ(std::string(kEdgeFillInputMatteLabel), node->getInputLabel(kEdgePushVectorInputMatte));
    EXPECT_TRUE(node->getEffectInstance()->isInputMask(1));
    EXPECT_TRUE(bool(node->getKnobByName("enableMask_Mask")));

    KnobDoublePtr length = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgePushVectorParamLength));
    ASSERT_TRUE(bool(length));
    EXPECT_EQ(std::string("Length"), length->getLabel());
    EXPECT_EQ(3., length->getValue());
    KnobIntPtr iterations = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kEdgePushVectorParamIterations));
    ASSERT_TRUE(bool(iterations));
    EXPECT_EQ(std::string("Iterations"), iterations->getLabel());
    EXPECT_EQ(5, iterations->getValue());
    KnobDoublePtr matteBlur = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgePushVectorParamMatteBlur));
    ASSERT_TRUE(bool(matteBlur));
    EXPECT_EQ(std::string("Matte Blur"), matteBlur->getLabel());
    EXPECT_EQ(1., matteBlur->getValue());
    KnobDoublePtr vectorBlur = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgePushVectorParamVectorBlur));
    ASSERT_TRUE(bool(vectorBlur));
    EXPECT_EQ(std::string("Vector Blur"), vectorBlur->getLabel());
    EXPECT_EQ(1., vectorBlur->getValue());
    KnobChoicePtr fillExtent = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kEdgeFillParamFillExtent));
    ASSERT_TRUE(bool(fillExtent));
    EXPECT_EQ((int)eEdgeFillExtentSourceRoD, fillExtent->getValue());
    EXPECT_TRUE(bool(node->getKnobByName(kEdgeFillParamEdgeMaskLayer)));
    EXPECT_FALSE(bool(node->getKnobByName(kEdgeModeParam)));

    const std::vector<KnobIPtr> knobs = node->getEffectInstance()->getKnobs_mt_safe();
    const std::vector<std::string> expected = { kEdgeFillParamMatte, kEdgeFillParamSourcePremultiplied, kEdgeFillParamThreshold, kEdgeFillParamSoftness, kEdgeFillParamErode, kEdgePushVectorParamLength, kEdgePushVectorParamIterations, kEdgePushVectorParamMatteBlur, kEdgePushVectorParamVectorBlur, kEdgeFillParamFillExtent, kEdgeFillParamEdgeMaskLayer, kEdgeFillParamPremultiplyOutput };
    std::vector<std::string> order;
    for (const KnobIPtr& knob : knobs) {
        const std::string name = knob->getName();
        if (std::find(expected.begin(), expected.end(), name) != expected.end()) {
            order.push_back(name);
        }
    }
    EXPECT_EQ(expected, order);
}

// Around an opaque disc of one colour the fill is that colour out to Length x Iterations from the
// edge, less the last push, whose coverage thins towards its tip, and black past Length x
// Iterations plus a pixel for the disc's pixel edge. Fewer iterations stop the colour sooner.
TEST(NativeEdgePushVectorFill, DiscReachIsLengthTimesIterations)
{
    const RectI extent(0, 0, 96, 96);
    const float radius = 16.f;
    const float colour[3] = { 0.8f, 0.4f, 0.2f };
    const std::vector<float> source = discSource(extent, radius, colour);
    const std::size_t n = (std::size_t)extent.area();

    for (int iterations : { 5, 2 }) {
        EdgePushVectorFill::Settings settings;
        settings.iterations = iterations;
        std::vector<float> result;
        ASSERT_TRUE(computeFill(EdgeFillParams(), extent, source, settings, &result));
        ASSERT_EQ(n * 4, result.size());

        const float reached = settings.length * (float)(iterations - 1);
        const float stop = settings.length * (float)iterations + 1.f;
        float furthest = 0.f;
        for (std::size_t i = 0; i < n; ++i) {
            const float d = discDistance(extent, radius, i);
            if (d <= 0.f) {
                continue;
            }
            const bool coloured = (result[n + i] != 0.f);
            if (coloured) {
                furthest = std::max(furthest, d);
            }
            if (d <= reached) {
                ASSERT_TRUE(coloured) << iterations << " iterations, pixel " << i << " at " << d;
                for (int c = 0; c < 3; ++c) {
                    ASSERT_NEAR(colour[c], result[(std::size_t)(c + 1) * n + i], 1e-4 * colour[c]) << iterations << " iterations, pixel " << i << " channel " << c;
                }
            } else if (d > stop) {
                for (int c = 0; c < 3; ++c) {
                    ASSERT_EQ(0.f, result[(std::size_t)(c + 1) * n + i]) << iterations << " iterations, pixel " << i << " at " << d;
                }
            }
        }
        EXPECT_GT(furthest, settings.length * (float)iterations - 1.f) << iterations << " iterations";
        EXPECT_LE(furthest, stop) << iterations << " iterations";
    }
}

// A push never reads further than Length, so with a fractional Length the colour around an
// opaque disc still stops within Length x Iterations, plus a pixel for the disc's pixel edge, and a
// Length below a pixel moves no colour at all, however many iterations.
TEST(NativeEdgePushVectorFill, FractionalLengthReachStopsAtLengthTimesIterations)
{
    struct Case {
        float length;
        int iterations;
        int side;
    };
    const Case cases[] = { { 0.5f, 100, 160 }, { 4.5f, 5, 96 } };
    const float radius = 16.f;
    const float colour[3] = { 0.8f, 0.4f, 0.2f };

    for (const Case& test : cases) {
        const RectI extent(0, 0, test.side, test.side);
        const std::vector<float> source = discSource(extent, radius, colour);
        const std::size_t n = (std::size_t)extent.area();
        EdgePushVectorFill::Settings settings;
        settings.length = test.length;
        settings.iterations = test.iterations;
        std::vector<float> result;
        ASSERT_TRUE(computeFill(EdgeFillParams(), extent, source, settings, &result));
        ASSERT_EQ(n * 4, result.size());

        const float stop = test.length * (float)test.iterations + 1.f;
        ASSERT_LT(stop + 4.f, 0.5f * (float)test.side - radius) << "length " << test.length << ": the frame must leave room for an overreach";
        float furthest = 0.f;
        for (std::size_t i = 0; i < n; ++i) {
            const float d = discDistance(extent, radius, i);
            if ((d <= 0.f) || (result[n + i] == 0.f)) {
                continue;
            }
            furthest = std::max(furthest, d);
            for (int c = 0; c < 3; ++c) {
                ASSERT_NEAR(colour[c], result[(std::size_t)(c + 1) * n + i], 1e-4 * colour[c]) << "length " << test.length << ", pixel " << i << " channel " << c;
            }
        }
        EXPECT_LE(furthest, stop) << "length " << test.length;
        if (test.length >= 1.f) {
            EXPECT_GT(furthest, std::floor(test.length) * (float)(test.iterations - 1)) << "length " << test.length;
        } else {
            EXPECT_EQ(0.f, furthest) << "length " << test.length;
        }
    }
}

// Red solid on the left and blue solid on the right of a clear gap: the slope is horizontal
// everywhere, so each colour moves along its own edge's normal, the same on every row. With one
// push the two never meet: each side of the gap holds its own colour only. With more they meet in
// the middle, each still the stronger on its own side.
TEST(NativeEdgePushVectorFill, RedBlueSplitPushesAlongOwnNormals)
{
    const RectI extent(0, 0, 64, 32);
    const int width = extent.width();
    const int height = extent.height();
    const std::size_t n = (std::size_t)extent.area();
    const int redEnd = 20;
    const int blueStart = 44;
    std::vector<float> source(n * 4, 0.f);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = (std::size_t)y * width + x;
            if (x < redEnd) {
                source[i] = 1.f;
                source[3 * n + i] = 1.f;
            } else if (x >= blueStart) {
                source[2 * n + i] = 1.f;
                source[3 * n + i] = 1.f;
            }
        }
    }

    {
        EdgePushVectorFill::Settings settings;
        settings.iterations = 1;
        std::vector<float> result;
        ASSERT_TRUE(computeFill(EdgeFillParams(), extent, source, settings, &result));
        ASSERT_EQ(n * 4, result.size());
        for (int y = 0; y < height; ++y) {
            for (int x = redEnd; x < blueStart; ++x) {
                const std::size_t i = (std::size_t)y * width + x;
                for (int c = 0; c < 3; ++c) {
                    ASSERT_EQ(result[(std::size_t)(c + 1) * n + x], result[(std::size_t)(c + 1) * n + i]) << "(" << x << "," << y << ") channel " << c;
                }
                ASSERT_EQ(0.f, result[2 * n + i]) << "green at (" << x << "," << y << ")";
                if (x < redEnd + 3) {
                    ASSERT_NEAR(1.f, result[n + i], 1e-5f) << "red at (" << x << "," << y << ")";
                    ASSERT_EQ(0.f, result[3 * n + i]) << "blue at (" << x << "," << y << ")";
                } else if (x >= blueStart - 3) {
                    ASSERT_EQ(0.f, result[n + i]) << "red at (" << x << "," << y << ")";
                    ASSERT_NEAR(1.f, result[3 * n + i], 1e-5f) << "blue at (" << x << "," << y << ")";
                } else if ((x >= redEnd + 5) && (x < blueStart - 5)) {
                    ASSERT_EQ(0.f, result[n + i]) << "red at (" << x << "," << y << ")";
                    ASSERT_EQ(0.f, result[3 * n + i]) << "blue at (" << x << "," << y << ")";
                }
            }
        }
    }

    {
        EdgePushVectorFill::Settings settings;
        std::vector<float> result;
        ASSERT_TRUE(computeFill(EdgeFillParams(), extent, source, settings, &result));
        for (int y = 0; y < height; ++y) {
            for (int x = redEnd; x < blueStart; ++x) {
                const std::size_t i = (std::size_t)y * width + x;
                const float red = result[n + i];
                const float blue = result[3 * n + i];
                ASSERT_FALSE(std::isnan(red) || std::isnan(blue)) << "(" << x << "," << y << ")";
                ASSERT_EQ(result[n + x], red) << "red at (" << x << "," << y << ")";
                ASSERT_EQ(result[3 * n + x], blue) << "blue at (" << x << "," << y << ")";
                if (x < redEnd + 10) {
                    ASSERT_GT(red, blue) << "(" << x << "," << y << ")";
                } else if (x >= blueStart - 10) {
                    ASSERT_GT(blue, red) << "(" << x << "," << y << ")";
                }
            }
        }
    }
}

// A uniform half-solid weight has no slope, so nothing is pushed and the fill is the source's
// colour; no solid pixel at all gives black. Neither gives a NaN, with or without blurs.
TEST(NativeEdgePushVectorFill, ZeroGradientGivesNoNaN)
{
    const RectI extent(0, 0, 40, 30);
    const std::size_t n = (std::size_t)extent.area();
    for (float alpha : { 0.5f, 0.f }) {
        std::vector<float> source(n * 4, 0.f);
        for (std::size_t i = 0; i < n; ++i) {
            source[i] = 0.6f;
            source[n + i] = 0.3f;
            source[2 * n + i] = 0.1f;
            source[3 * n + i] = alpha;
        }
        EdgeFillParams params;
        params.threshold = 0.5;
        params.softness = 1.;
        for (float sigma : { 1.f, 0.f }) {
            EdgePushVectorFill::Settings settings;
            settings.matteSigma = sigma;
            settings.vectorSigma = sigma;
            std::vector<float> result;
            ASSERT_TRUE(computeFill(params, extent, source, settings, &result));
            ASSERT_EQ(n * 4, result.size());
            const float w = result[0];
            for (std::size_t i = 0; i < n; ++i) {
                ASSERT_EQ(w, result[i]) << "weight " << i;
                for (int c = 0; c < 3; ++c) {
                    const float v = result[(std::size_t)(c + 1) * n + i];
                    ASSERT_FALSE(std::isnan(v)) << alpha << ", sigma " << sigma << ", pixel " << i << " channel " << c;
                    if (w > 0.f) {
                        ASSERT_NEAR(source[(std::size_t)c * n + i], v, 1e-6f) << alpha << ", pixel " << i << " channel " << c;
                    } else {
                        ASSERT_EQ(0.f, v) << alpha << ", pixel " << i << " channel " << c;
                    }
                }
            }
            if (alpha == 0.5f) {
                EXPECT_GT(w, 0.f);
                EXPECT_LT(w, 1.f);
            } else {
                EXPECT_EQ(0.f, w);
            }
        }
    }
}

// Each value is computed by one thread in a fixed order, so any thread count gives the same floats.
TEST(NativeEdgePushVectorFill, FillIsTheSameOnAnyThreadCount)
{
    const RectI extent(-13, 7, -13 + 157, 7 + 93);
    const std::vector<float> source = fillSource(extent);
    EdgePushVectorFill::Settings settings;
    settings.length = 2.5f;
    settings.matteSigma = 1.5f;
    std::vector<float> reference;
    ASSERT_TRUE(computeFill(fillParams(), extent, source, settings, &reference));
    ASSERT_EQ((std::size_t)extent.area() * 4, reference.size());
    for (int nThreads : { 2, 3, 8 }) {
        std::vector<float> result;
        ASSERT_TRUE(computeFill(fillParams(), extent, source, settings, &result, nThreads));
        ASSERT_EQ(reference.size(), result.size());
        EXPECT_EQ(0, std::memcmp(reference.data(), result.data(), reference.size() * sizeof(float))) << nThreads << " threads";
    }
}

// The reach covers every read: the erosion, and for each iteration the blurs, the gradient and the
// push with its bilinear taps; no blur reads nothing, and with no push no iteration runs.
TEST(NativeEdgePushVectorFill, ReachCoversEveryRead)
{
    EdgePushVectorFill::Settings settings;
    EXPECT_EQ(3, EdgePushVectorFill::gaussianRadius(1.f));
    EXPECT_EQ(0, EdgePushVectorFill::gaussianRadius(0.f));
    EXPECT_EQ(5 * (4 + 3 + 1 + 3), EdgePushVectorFill::reach(settings, 0., 0.));
    EXPECT_EQ(2 + 5 * (4 + 3 + 1 + 3), EdgePushVectorFill::reach(settings, -1.5, 0.5));
    settings.length = 0.f;
    EXPECT_EQ(0, EdgePushVectorFill::reach(settings, 0., 0.));
    EXPECT_EQ(2, EdgePushVectorFill::reach(settings, -1.5, 0.5));
    settings.length = 3.f;
    settings.iterations = 0;
    EXPECT_EQ(0, EdgePushVectorFill::reach(settings, 0., 0.));

    const std::vector<float> taps = EdgePushVectorFill::gaussianTaps(1.f);
    ASSERT_EQ((std::size_t)4, taps.size());
    double sum = taps[0];
    for (std::size_t k = 1; k < taps.size(); ++k) {
        EXPECT_LT(taps[k], taps[k - 1]);
        sum += 2. * taps[k];
    }
    EXPECT_NEAR(1., sum, 1e-6);
    EXPECT_EQ(std::vector<float>(1, 1.f), EdgePushVectorFill::gaussianTaps(0.f));
}

// At half scale every size halves: Length 6 pushes 3 pixels, the blurs of 2 and 4 are Gaussians
// of 1 and 2, and Erode 3 erodes 1.5, rounded up to 2 in the halo. Each value differs at full
// scale, so a size that ignored the scale changes the halo.
TEST(NativeEdgePushVectorFill, SizesFollowTheRenderScale)
{
    EdgePushVectorParams params;
    params.fill.erode = 3.;
    params.length = 6.;
    params.iterations = 4;
    params.matteBlur = 2.;
    params.vectorBlur = 4.;
    PassContext context;
    context.scale = RenderScale::fromMipmapLevel(1);

    const EdgePushVectorFill::Settings settings = EdgePushVectorOp::settings(params, context);
    EXPECT_EQ(3.f, settings.length);
    EXPECT_EQ(4, settings.iterations);
    EXPECT_EQ(1.f, settings.matteSigma);
    EXPECT_EQ(2.f, settings.vectorSigma);
    // Erosion 2, then per iteration the push 3 + 1, the matte blur 3, the gradient 1 and the
    // vector blur 6.
    EXPECT_EQ(2 + 4 * ((3 + 1) + 3 + 1 + 6), EdgePushVectorOp::halo(params, context));
}

// Solid pixels keep their colour bit for bit and every alpha is the source's.
TEST_F(NativeEdgePushVectorTest, SolidPixelsAreUnchanged)
{
    resetProject();
    NodePtr source = makeColours();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePushVector(source);
    ASSERT_TRUE(bool(node));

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
    EXPECT_GT(solid, kBox.width() * kBox.height());
}

// With no solid pixel, here eroded away, the colour is black, never NaN; the alpha is the source's.
TEST_F(NativeEdgePushVectorTest, NothingSolidIsBlack)
{
    resetProject();
    NodePtr source = makeMatte();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePushVector(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 100. }));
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

// Each window reads the source over itself grown by the reach, so four quadrants rendered apart
// equal the whole frame rendered at once, bit for bit, with a reach shorter than the frame and with
// the defaults.
TEST_F(NativeEdgePushVectorTest, TiledRenderMatchesWholeFrame)
{
    resetProject();
    NodePtr source = makeColours();
    ASSERT_TRUE(bool(source));
    NodePtr tiled = makeEdgePushVector(source);
    NodePtr whole = makeEdgePushVector(source);
    ASSERT_TRUE(bool(tiled) && bool(whole));
    for (const NodePtr& node : { tiled, whole }) {
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 1.5 }));
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 0.2 }));
    }

    for (bool shortReach : { true, false }) {
        for (const NodePtr& node : { tiled, whole }) {
            ASSERT_TRUE(setKnobValues(node, kEdgePushVectorParamLength, { shortReach ? 2. : 3. }));
            ASSERT_TRUE(setKnobValues(node, kEdgePushVectorParamIterations, { shortReach ? 2. : 5. }));
            ASSERT_TRUE(setKnobValues(node, kEdgePushVectorParamMatteBlur, { shortReach ? 0.5 : 1. }));
            ASSERT_TRUE(setKnobValues(node, kEdgePushVectorParamVectorBlur, { shortReach ? 0.5 : 1. }));
        }
        const RectI rod = pixelRoD(whole);
        ASSERT_EQ(rod, pixelRoD(tiled));
        const int midX = (rod.x1 + rod.x2) / 2;
        const int midY = (rod.y1 + rod.y2) / 2;
        const RectI quadrants[4] = { RectI(rod.x1, rod.y1, midX, midY), RectI(midX, rod.y1, rod.x2, midY), RectI(rod.x1, midY, midX, rod.y2), RectI(midX, midY, rod.x2, rod.y2) };
        RenderedPlane parts[4], all;
        for (int q = 0; q < 4; ++q) {
            ASSERT_TRUE(renderRGBA(tiled, quadrants[q], &parts[q]));
        }
        ASSERT_TRUE(renderRGBA(whole, rod, &all));
        for (int y = rod.y1; y < rod.y2; ++y) {
            for (int x = rod.x1; x < rod.x2; ++x) {
                const RenderedPlane& part = parts[(y < midY ? 0 : 2) + (x < midX ? 0 : 1)];
                for (int c = 0; c < 4; ++c) {
                    ASSERT_EQ(at(all, x, y, c), at(part, x, y, c)) << (shortReach ? "short" : "default") << " (" << x << "," << y << ") channel " << c;
                }
            }
        }
    }
}

// Legacy and task-graph renders agree bit for bit, with the defaults, with other settings, the
// opposite premultiplications and the format joined to the extent, and with a mask and mix.
TEST_F(NativeEdgePushVectorTest, SameBothWays)
{
    resetProject();
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    NodePtr node = makeEdgePushVector(source);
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
    ASSERT_TRUE(setKnobValues(node, kEdgePushVectorParamLength, { 4.5 }));
    ASSERT_TRUE(setKnobValues(node, kEdgePushVectorParamIterations, { 3. }));
    ASSERT_TRUE(setKnobValues(node, kEdgePushVectorParamMatteBlur, { 2. }));
    ASSERT_TRUE(setKnobValues(node, kEdgePushVectorParamVectorBlur, { 0. }));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    expectSame("premultiplied-eroded-long-format");

    NodePtr mask = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(mask));
    setParitySourceOrigin(mask, 8, 4);
    connectNodes(mask, node, 1, true);
    ASSERT_TRUE(setKnobValues(node, "enableMask_Mask", { 1. }));
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 0.5 }));
    expectSame("premultiplied-eroded-long-format-mask-mix");
}

namespace {
const char kEdgeMaskLayerID[] = "edge";

ImageLayerDesc
edgeMaskDesc()
{
    return ImageLayerDesc(kEdgeMaskLayerID, std::vector<std::string>(1, "mask"));
}
} // namespace

class NativeEdgePushVectorMaskTest
    : public NativeEdgePushVectorTest {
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

// A render of the edge mask layer alone must read the Matte input's colour layer: read in the edge
// mask layer, which the Matte does not have, it would find nothing solid and leave the mask all
// edge. The colour rendered next still matches a node with no mask layer.
TEST_F(NativeEdgePushVectorMaskTest, MaskAloneFirstReadsTheMatteColour)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeConstant({ 0.1, 0.5, 0.9, 1. }, NULL);
    NodePtr matte = makeMatte();
    ASSERT_TRUE(bool(source) && bool(matte));
    NodePtr withMask = makeEdgePushVector(source);
    NodePtr plain = makeEdgePushVector(source);
    ASSERT_TRUE(bool(withMask) && bool(plain));
    for (const NodePtr& n : { withMask, plain }) {
        connectNodes(matte, n, kEdgePushVectorInputMatte, true);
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
    EXPECT_NEAR(0.5f, at(colour, kBox.x1 - 1, y, 1), 1e-5) << "the push reaches the pixel next to the box";
}
