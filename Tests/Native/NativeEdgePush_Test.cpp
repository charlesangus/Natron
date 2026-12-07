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
#include "Engine/Nodes/Filter/EdgePushMath.h"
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

// A source for EdgePushFill::compute() over extent: smooth colour, opaque only in a few discs and a
// soft ramp, so that most pixels are filled and far from the solid ones.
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

class NativeEdgePushTest
    : public BaseTest {
protected:
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "nativeEdgePush64x48", 1.));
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

    // The matte: an opaque box of kColour over transparent black covering the format.
    NodePtr makeMatte()
    {
        return makeOver(makeConstant({ 0., 0., 0., 0. }, NULL), makeConstant({ kColour[0], kColour[1], kColour[2], 1. }, &kBox));
    }

    NodePtr makeEdgePush(const NodePtr& source)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEPUSH), PLUGIN_MAJOR_NATRON_EDGEPUSH);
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

TEST_F(NativeEdgePushTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_EDGEPUSH, PLUGIN_MAJOR_NATRON_EDGEPUSH, "EdgePush");
}

TEST_F(NativeEdgePushTest, InputsAndKnobs)
{
    resetProject();
    NodePtr node = makeEdgePush(NodePtr());
    ASSERT_TRUE(isNative(node));
    EXPECT_EQ(std::string("Source"), node->getInputLabel(0));
    EXPECT_EQ(std::string("Mask"), node->getInputLabel(1));
    EXPECT_EQ(std::string(kEdgeFillInputMatteLabel), node->getInputLabel(kEdgePushInputMatte));
    EXPECT_TRUE(node->getEffectInstance()->isInputMask(1));
    EXPECT_TRUE(bool(node->getKnobByName("enableMask_Mask")));

    KnobBoolPtr sourcePremultiplied = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kEdgeFillParamSourcePremultiplied));
    ASSERT_TRUE(bool(sourcePremultiplied));
    EXPECT_FALSE(sourcePremultiplied->getValue());
    KnobDoublePtr threshold = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeFillParamThreshold));
    ASSERT_TRUE(bool(threshold));
    EXPECT_EQ(1., threshold->getValue());
    EXPECT_EQ(0., threshold->getMinimum());
    EXPECT_EQ(1., threshold->getMaximum());
    KnobChoicePtr fillExtent = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kEdgeFillParamFillExtent));
    ASSERT_TRUE(bool(fillExtent));
    EXPECT_EQ((int)eEdgeFillExtentSourceRoD, fillExtent->getValue());
    EXPECT_FALSE(bool(node->getKnobByName("size")));
    EXPECT_FALSE(bool(node->getKnobByName("slices")));
    EXPECT_FALSE(bool(node->getKnobByName(kEdgeModeParam)));
    KnobBoolPtr premultiplyOutput = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kEdgeFillParamPremultiplyOutput));
    ASSERT_TRUE(bool(premultiplyOutput));
    EXPECT_FALSE(premultiplyOutput->getValue());

    // The panel order: the matte options, Fill Extent, then Premultiply Output last.
    const std::vector<KnobIPtr> knobs = node->getEffectInstance()->getKnobs_mt_safe();
    const std::vector<std::string> expected = { kEdgeFillParamMatte, kEdgeFillParamSourcePremultiplied, kEdgeFillParamThreshold, kEdgeFillParamSoftness, kEdgeFillParamErode, kEdgeFillParamFillExtent, kEdgeFillParamPremultiplyOutput };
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
// however far from the box, takes the box's colour.
TEST_F(NativeEdgePushTest, ExtendsTheEdgeColourOutwards)
{
    resetProject();
    NodePtr source = makeMatte();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
    ASSERT_TRUE(bool(node));
    RenderedPlane in, out;
    ASSERT_NO_FATAL_FAILURE(renderPair(source, node, &in, &out));

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            ASSERT_EQ(at(in, x, y, 3), at(out, x, y, 3)) << "alpha at (" << x << "," << y << ")";
            if (kBox.contains(x, y)) {
                for (int c = 0; c < 3; ++c) {
                    ASSERT_EQ(at(in, x, y, c), at(out, x, y, c)) << "opaque pixel (" << x << "," << y << ") channel " << c;
                }
            }
        }
    }
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            if (kBox.contains(x, y)) {
                continue;
            }
            ASSERT_EQ(0.f, at(in, x, y, 3));
            for (int c = 0; c < 3; ++c) {
                ASSERT_NEAR(kColour[c], at(out, x, y, c), 1e-4) << "(" << x << "," << y << ") channel " << c;
            }
        }
    }
}

// Solid pixels of several colours keep theirs bit for bit, and every alpha is the source's.
TEST_F(NativeEdgePushTest, SolidPixelsAreUnchanged)
{
    resetProject();
    const RectI strip(0, 0, 8, kHeight);
    NodePtr source = makeOver(makeMatte(), makeConstant({ 0.9, 0.2, 0.1, 1. }, &strip));
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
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
    EXPECT_EQ(kBox.width() * kBox.height() + strip.width() * strip.height(), solid);
}

// The fill has no reach limit: a pixel 500 pixels from the matte takes the colour of its edge.
TEST_F(NativeEdgePushTest, FarPixelTakesTheEdgeColour)
{
    resetProject();
    const int distance = 500;
    const RectI wide(0, 0, kBox.x2 + distance + 16, kHeight);
    NodePtr source = makeOver(makeConstant({ 0., 0., 0., 0. }, &wide), makeConstant({ kColour[0], kColour[1], kColour[2], 1. }, &kBox));
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
    ASSERT_TRUE(bool(node));
    ASSERT_EQ(wide, pixelRoD(node));

    const int x = kBox.x2 - 1 + distance;
    const int y = (kBox.y1 + kBox.y2) / 2;
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(node, RectI(x - 4, y - 4, x + 4, y + 4), &out));
    EXPECT_EQ(0.f, at(out, x, y, 3));
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(kColour[c], at(out, x, y, c), 1e-4) << "channel " << c;
    }
}

// Far from a box whose left half is red and right half blue, each side keeps its own edge colour
// rather than drifting to the average of the two.
TEST_F(NativeEdgePushTest, FarPixelsKeepTheirOwnSideColour)
{
    resetProject();
    const int distance = 500;
    const RectI red(distance + 20, 14, distance + 32, 34);
    const RectI blue(distance + 32, 14, distance + 44, 34);
    const RectI wide(0, 0, distance + 44 + distance + 20, kHeight);
    NodePtr redOnBlack = makeOver(makeConstant({ 0., 0., 0., 0. }, &wide), makeConstant({ 1., 0., 0., 1. }, &red));
    ASSERT_TRUE(bool(redOnBlack));
    NodePtr source = makeOver(redOnBlack, makeConstant({ 0., 0., 1., 1. }, &blue));
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
    ASSERT_TRUE(bool(node));
    ASSERT_EQ(wide, pixelRoD(node));

    const int y = (red.y1 + red.y2) / 2;
    const int redSide = red.x1 - distance;
    const int blueSide = blue.x2 - 1 + distance;
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(node, RectI(redSide - 4, y - 4, redSide + 4, y + 4), &out));
    EXPECT_NEAR(1.f, at(out, redSide, y, 0), 1e-3);
    EXPECT_NEAR(0.f, at(out, redSide, y, 2), 1e-3);
    ASSERT_TRUE(renderRGBA(node, RectI(blueSide - 4, y - 4, blueSide + 4, y + 4), &out));
    EXPECT_NEAR(0.f, at(out, blueSide, y, 0), 1e-3);
    EXPECT_NEAR(1.f, at(out, blueSide, y, 2), 1e-3);
}

// A 2x2 grid of distinct opaque colours: a pixel well outside each cell, in line with the cell's
// middle and away from the seams, takes that cell's colour, on every side.
TEST_F(NativeEdgePushTest, EachRegionPushesItsOwnColour)
{
    resetProject();
    const int cell = 60;
    const int x0 = 170;
    const int y0 = 170;
    const RectI wide(0, 0, 460, 460);
    const double colours[4][3] = { { 1., 0., 0. }, { 0., 1., 0. }, { 0., 0., 1. }, { 1., 1., 0. } };
    NodePtr source = makeConstant({ 0., 0., 0., 0. }, &wide);
    RectI cells[4];
    for (int i = 0; i < 4; ++i) {
        cells[i] = RectI(x0 + (i % 2) * cell, y0 + (i / 2) * cell, x0 + (i % 2 + 1) * cell, y0 + (i / 2 + 1) * cell);
        const RectI box = cells[i];
        source = makeOver(source, makeConstant({ colours[i][0], colours[i][1], colours[i][2], 1. }, &box));
        ASSERT_TRUE(bool(source));
    }
    NodePtr node = makeEdgePush(source);
    ASSERT_TRUE(bool(node));
    ASSERT_EQ(wide, pixelRoD(node));
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(node, wide, &out));

    const int away = 40;
    for (int i = 0; i < 4; ++i) {
        const RectI& c = cells[i];
        const int mx = (c.x1 + c.x2) / 2;
        const int my = (c.y1 + c.y2) / 2;
        // The side of each cell that faces the outside of the grid.
        const int outX = ((i % 2) == 0) ? (c.x1 - away) : (c.x2 - 1 + away);
        const int outY = ((i / 2) == 0) ? (c.y1 - away) : (c.y2 - 1 + away);
        const int points[2][2] = { { outX, my }, { mx, outY } };
        for (const auto& pt : points) {
            for (int ch = 0; ch < 3; ++ch) {
                EXPECT_NEAR(colours[i][ch], at(out, pt[0], pt[1], ch), 1e-3) << "cell " << i << " at (" << pt[0] << "," << pt[1] << ") channel " << ch;
            }
        }
    }
}

// Two colours meet along a vertical line above a box: close to the box the transition between them
// is a pixel or two, far from it the transition is many pixels wide and still centred on the line,
// and well clear of the line each side keeps its colour.
TEST_F(NativeEdgePushTest, SeamSoftensWithDistance)
{
    resetProject();
    const RectI wide(0, 0, 1200, 600);
    const RectI red(560, 0, 600, 20);
    const RectI blue(600, 0, 640, 20);
    NodePtr redOnBlack = makeOver(makeConstant({ 0., 0., 0., 0. }, &wide), makeConstant({ 1., 0., 0., 1. }, &red));
    ASSERT_TRUE(bool(redOnBlack));
    NodePtr source = makeOver(redOnBlack, makeConstant({ 0., 0., 1., 1. }, &blue));
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
    ASSERT_TRUE(bool(node));
    ASSERT_EQ(wide, pixelRoD(node));
    RenderedPlane out;
    ASSERT_TRUE(renderRGBA(node, wide, &out));

    const auto transitionWidth = [&](int y) {
        int count = 0;
        for (int x = 300; x < 900; ++x) {
            const float r = at(out, x, y, 0);
            if (r > 0.1f && r < 0.9f) {
                ++count;
            }
        }

        return count;
    };
    const int nearY = red.y2 - 1 + 4;
    const int farY = red.y2 - 1 + 400;
    const int nearWidth = transitionWidth(nearY);
    const int farWidth = transitionWidth(farY);

    EXPECT_LE(nearWidth, 8);
    EXPECT_GE(farWidth, 60);
    EXPECT_GE(farWidth, 4 * nearWidth);
    EXPECT_GT(at(out, 590, nearY, 0), 0.99f);
    EXPECT_LT(at(out, 610, nearY, 0), 0.01f);
    EXPECT_GT(at(out, 599, farY, 0), 0.4f);
    EXPECT_LT(at(out, 599, farY, 0), 0.6f);
    EXPECT_GT(at(out, 600, farY, 0), 0.4f);
    EXPECT_LT(at(out, 600, farY, 0), 0.6f);
    EXPECT_NEAR(1.f, at(out, 450, farY, 0), 1e-3);
    EXPECT_NEAR(1.f, at(out, 750, farY, 2), 1e-3);
}

// The Matte input read as alpha, on a coloured checker keyed into a soft rectangle and a hard Radial
// matte, with no seam blur: every pixel is exactly the source's colour at its nearest seed, found by
// brute force, or the source's own where solid, boundaries between seeds' regions included.
TEST_F(NativeEdgePushTest, MatteAlphaMatchesBruteForceNearestSeed)
{
    resetProject();
    ProjectPtr project = getApp()->getProject();
    project->setOrAddProjectFormat(Format(0, 0, EdgePushReference::kWidth, EdgePushReference::kHeight, "nativeEdgePush96x64", 1.));
    const EdgePushReference::Scene scene = EdgePushReference::makeMatteAlphaScene(
        [this](const char* id, int major) { return createNode(QString::fromUtf8(id), major); },
        [this](const NodePtr& from, const NodePtr& to, int input) { connectNodes(from, to, input, true); });
    ASSERT_TRUE(bool(scene.source) && bool(scene.matte));
    NodePtr node = makeEdgePush(scene.source);
    ASSERT_TRUE(bool(node));
    connectNodes(scene.matte, node, kEdgePushInputMatte, true);
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)));

    EdgePushReference::NoSeamBlur noBlur;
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

// The exact nearest-seed transform against brute force over random seed sets, in extents of every
// shape, with the lower index winning ties, and the case where an approximate flood picks the wrong
// seed: seeds (5,7) and (1,3) in 8 x 8, where pixel (7,2) is nearest to (5,7).
TEST(NativeEdgePushNearestSeeds, MatchesBruteForce)
{
    const auto check = [](int w, int h, const std::vector<int>& seedIndices) {
        std::vector<float> weights((std::size_t)w * h, 0.f);
        for (int s : seedIndices) {
            weights[(std::size_t)s] = 0.5f;
        }
        std::vector<uint32_t> nearest;
        RenderCancellation never([]() { return false; });
        EXPECT_TRUE(EdgePushFill::nearestSeeds(weights, w, h, &nearest, 1, never));
        std::vector<int> expected((std::size_t)w * h, -1);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                long best = -1;
                for (int s : seedIndices) {
                    const long dx = s % w - x;
                    const long dy = s / w - y;
                    const long d = dx * dx + dy * dy;
                    if ((best < 0) || (d < best) || ((d == best) && (s < expected[(std::size_t)y * w + x]))) {
                        best = d;
                        expected[(std::size_t)y * w + x] = s;
                    }
                }
            }
        }
        int bad = 0;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const uint32_t want = (expected[i] < 0) ? 0xFFFFFFFFu : (uint32_t)expected[i];
            bad += (nearest[i] != want) ? 1 : 0;
        }
        return bad;
    };

    EXPECT_EQ(0, check(8, 8, { 7 * 8 + 5, 3 * 8 + 1 }));
    unsigned state = 12345u;
    const auto next = [&state](unsigned n) {
        state = state * 1664525u + 1013904223u;
        return (state >> 8) % n;
    };
    int badCases = 0;
    for (int t = 0; t < 400; ++t) {
        const int w = 1 + (int)next(40);
        const int h = 1 + (int)next(40);
        std::vector<int> seeds;
        const int count = 1 + (int)next(12);
        for (int k = 0; k < count; ++k) {
            const int s = (int)next((unsigned)(w * h));
            if (std::find(seeds.begin(), seeds.end(), s) == seeds.end()) {
                seeds.push_back(s);
            }
        }
        std::sort(seeds.begin(), seeds.end());
        badCases += (check(w, h, seeds) != 0) ? 1 : 0;
    }
    EXPECT_EQ(0, badCases);
}

// The running totals of a long line of mixed-sign values give any window's sum to within float
// epsilon of that window's values, however far along the line the window lies.
TEST(NativeEdgePushMath, CompensatedWindowSumMatchesDoubleReference)
{
    const int n = 100000;
    unsigned state = 987654321u;
    const auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return (double)(state >> 8) / (double)(1u << 24);
    };
    std::vector<float> values((std::size_t)n);
    for (int i = 0; i < n; ++i) {
        const double magnitude = 0.5 + next();
        values[(std::size_t)i] = (float)(((i % 3) == 0 ? -1. : 1.) * (next() < 0.5 ? magnitude : 1. + 1e-3 * (next() - 0.5)));
    }
    std::vector<EdgePushMath::CompensatedTotal> totals((std::size_t)n);
    std::vector<double> prefix((std::size_t)n + 1, 0.);
    std::vector<double> prefixAbs((std::size_t)n + 1, 0.);
    EdgePushMath::CompensatedSum sum;
    for (int i = 0; i < n; ++i) {
        totals[(std::size_t)i] = sum.add(values[(std::size_t)i]);
        prefix[(std::size_t)i + 1] = prefix[(std::size_t)i] + (double)values[(std::size_t)i];
        prefixAbs[(std::size_t)i + 1] = prefixAbs[(std::size_t)i] + std::fabs((double)values[(std::size_t)i]);
    }

    int checked = 0;
    for (int size : { 1, 2, 7, 64, 1000, 25000, 100000 }) {
        for (int start : { 0, 1, 12345, n / 2, n - size - 1, n - size }) {
            if ((start < 0) || (start + size > n)) {
                continue;
            }
            const int last = start + size - 1;
            const EdgePushMath::CompensatedTotal none;
            const double want = prefix[(std::size_t)last + 1] - prefix[(std::size_t)start];
            const double scale = prefixAbs[(std::size_t)last + 1] - prefixAbs[(std::size_t)start];
            const float got = EdgePushMath::windowSum(totals[(std::size_t)last], (start > 0) ? totals[(std::size_t)start - 1] : none);
            EXPECT_NEAR(want, (double)got, 2e-7 * scale + 1e-6) << "window " << start << " + " << size;
            ++checked;
        }
    }
    EXPECT_GT(checked, 30);
}

// A dense random seed set, 30% of a 200 x 200 extent, against brute force by seed index.
TEST(NativeEdgePushNearestSeeds, DenseRandomSeedsMatchBruteForce)
{
    const int w = 200;
    const int h = 200;
    unsigned state = 2468013579u;
    std::vector<float> weights((std::size_t)w * h, 0.f);
    std::vector<int> seeds;
    for (int i = 0; i < w * h; ++i) {
        state = state * 1664525u + 1013904223u;
        if (((state >> 8) % 100u) < 30u) {
            weights[(std::size_t)i] = 0.5f;
            seeds.push_back(i);
        }
    }
    ASSERT_GT(seeds.size(), (std::size_t)10000);
    std::vector<uint32_t> nearest;
    RenderCancellation never([]() { return false; });
    ASSERT_TRUE(EdgePushFill::nearestSeeds(weights, w, h, &nearest, 1, never));
    ASSERT_EQ((std::size_t)w * h, nearest.size());

    int bad = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            long best = -1;
            int want = -1;
            for (int s : seeds) {
                const long dx = s % w - x;
                const long dy = s / w - y;
                const long d = dx * dx + dy * dy;
                if ((best < 0) || (d < best)) {
                    best = d;
                    want = s;
                }
            }
            bad += (nearest[(std::size_t)y * w + x] != (uint32_t)want) ? 1 : 0;
        }
    }
    EXPECT_EQ(0, bad);
}

// With no solid pixel, here eroded away, the replaced colour is black, never NaN, and the render
// succeeds; the alpha is the source's.
TEST_F(NativeEdgePushTest, NothingSolidIsBlack)
{
    resetProject();
    NodePtr source = makeMatte();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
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

// Source RoD And Format joins the project format to the region, and fills its pixels past the
// source, whose colour and alpha are 0 there, with the edge colour; Source RoD keeps the source's.
TEST_F(NativeEdgePushTest, RoDAndFormatFillsOutsideTheSourceRoD)
{
    resetProject();
    NodePtr source = makeConstant({ kColour[0], kColour[1], kColour[2], 1. }, &kBox);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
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
                if (inside) {
                    ASSERT_EQ((float)kColour[c], at(out, x, y, c)) << "(" << x << "," << y << ") channel " << c;
                } else {
                    ASSERT_NEAR(kColour[c], at(out, x, y, c), 1e-4) << "(" << x << "," << y << ") channel " << c;
                }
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

class NativeEdgePushSoftTest
    : public NativeEdgePushTest {
protected:
    // A soft matte: the box of kColour at kBoxAlpha over the ring of kRingColour at kRingAlpha,
    // over transparent black, with the colours premultiplied or straight. Over black the ring
    // keeps its values, and the straight box's colour is whatever over makes of it: the tests
    // read the box's values from the render.
    NodePtr makeSoftMatte(bool premultiplied)
    {
        const double box = premultiplied ? kBoxAlpha : 1.;
        const double ring = premultiplied ? kRingAlpha : 1.;
        NodePtr black = makeConstant({ 0., 0., 0., 0. }, NULL);
        NodePtr ringNode = makeConstant({ kRingColour[0] * ring, kRingColour[1] * ring, kRingColour[2] * ring, kRingAlpha }, &kRing);
        NodePtr boxNode = makeConstant({ kColour[0] * box, kColour[1] * box, kColour[2] * box, kBoxAlpha }, &kBox);

        return makeMerge(makeMerge(black, ringNode, "over"), boxNode, "over");
    }

    NodePtr makeMerge(const NodePtr& b,
                      const NodePtr& a,
                      const char* operation)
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
};

// A premultiplied input with Source Premultiplied and Premultiply Output comes back premultiplied:
// the solid box within a rounding, its alpha exactly, and the ring's colour replaced by the box's,
// times the ring's alpha. Without Premultiply Output the colour is the straight one.
TEST_F(NativeEdgePushSoftTest, PremultipliedRoundTrip)
{
    resetProject();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr premultiplied = makeEdgePush(source);
    NodePtr straight = makeEdgePush(source);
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
            EXPECT_NEAR(boxColour[c] * kRingAlpha, at(out, x, y, c), 1e-4) << "ring pixel " << d << " out, channel " << c;
            EXPECT_NEAR(boxColour[c], at(unpremultiplied, x, y, c), 1e-4) << "ring pixel " << d << " out, channel " << c;
        }
    }
}

// A straight input without Source Premultiplied or Premultiply Output gives back its solid pixels
// bit for bit, and fills the rest, the straight colour of its transparent pixels included, with
// the extended colour.
TEST_F(NativeEdgePushSoftTest, StraightRoundTrip)
{
    resetProject();
    NodePtr source = makeSoftMatte(false);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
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

// The threshold decides which pixels are solid: below the ring's alpha the ring keeps its own
// colour, and above the box's nothing is solid, so there is no colour to extend.
TEST_F(NativeEdgePushSoftTest, ThresholdSetsTheSolidPixels)
{
    resetProject();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr low = makeEdgePush(source);
    NodePtr high = makeEdgePush(source);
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
        // Two pixels into the ring, its colour unpremultiplied; and the box's.
        EXPECT_NEAR(kRingColour[c], at(lowOut, kBox.x1 - 2, y, c), 1e-6) << "channel " << c;
        EXPECT_NEAR(at(in, kBox.x1, y, c) / at(in, kBox.x1, y, 3), at(lowOut, kBox.x1, y, c), 1e-6) << "channel " << c;
    }
    for (std::size_t i = 0; i < highOut.pixels.size(); ++i) {
        if ((i % 4) == 3) {
            ASSERT_EQ(in.pixels[i], highOut.pixels[i]) << "float " << i;
        } else {
            ASSERT_EQ(0.f, highOut.pixels[i]) << "float " << i;
        }
    }
}

// The fill reads the whole extent whatever the window, so the two halves of the frame rendered
// apart equal the whole frame rendered at once, bit for bit.
TEST_F(NativeEdgePushTest, TiledRenderMatchesWholeFrame)
{
    resetProject();
    const RectI strip(0, 0, 8, kHeight);
    const RectI corner(54, 40, kWidth, kHeight);
    NodePtr matte = makeOver(makeMatte(), makeConstant({ 0.9, 0.2, 0.1, 1. }, &strip));
    NodePtr source = makeOver(matte, makeConstant({ 0.1, 0.3, 0.9, 1. }, &corner));
    ASSERT_TRUE(bool(source));
    NodePtr tiled = makeEdgePush(source);
    NodePtr whole = makeEdgePush(source);
    ASSERT_TRUE(bool(tiled) && bool(whole));
    for (const NodePtr& node : { tiled, whole }) {
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 1.5 }));
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 0.2 }));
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
                ASSERT_EQ(at(all, x, y, c), at(part, x, y, c)) << "(" << x << "," << y << ") channel " << c;
            }
        }
    }
}

// The same, split by columns: the fill reads the whole extent whatever the window, so the left and
// right parts rendered apart equal the whole frame, bit for bit.
TEST_F(NativeEdgePushTest, ColumnSplitTilesMatchWholeFrame)
{
    resetProject();
    const RectI strip(0, 0, 8, kHeight);
    const RectI corner(54, 40, kWidth, kHeight);
    NodePtr matte = makeOver(makeMatte(), makeConstant({ 0.9, 0.2, 0.1, 1. }, &strip));
    NodePtr source = makeOver(matte, makeConstant({ 0.1, 0.3, 0.9, 1. }, &corner));
    ASSERT_TRUE(bool(source));
    NodePtr tiled = makeEdgePush(source);
    NodePtr whole = makeEdgePush(source);
    ASSERT_TRUE(bool(tiled) && bool(whole));
    for (const NodePtr& node : { tiled, whole }) {
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 1.5 }));
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 0.2 }));
    }

    const RectI rod = pixelRoD(whole);
    ASSERT_EQ(rod, pixelRoD(tiled));
    const int half = (rod.x1 + rod.x2) / 2;
    RenderedPlane left, right, all;
    ASSERT_TRUE(renderRGBA(tiled, RectI(rod.x1, rod.y1, half, rod.y2), &left));
    ASSERT_TRUE(renderRGBA(tiled, RectI(half, rod.y1, rod.x2, rod.y2), &right));
    ASSERT_TRUE(renderRGBA(whole, rod, &all));
    for (int y = rod.y1; y < rod.y2; ++y) {
        for (int x = rod.x1; x < rod.x2; ++x) {
            const RenderedPlane& part = (x < half) ? left : right;
            for (int c = 0; c < 4; ++c) {
                ASSERT_EQ(at(all, x, y, c), at(part, x, y, c)) << "(" << x << "," << y << ") channel " << c;
            }
        }
    }
}

// Legacy and task-graph renders agree bit for bit, with the default and the opposite
// premultiplications, another threshold, an erosion and the format joined to the extent, and with
// a mask and mix.
TEST_F(NativeEdgePushTest, SameBothWays)
{
    resetProject();
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    NodePtr node = makeEdgePush(source);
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
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    expectSame("premultiplied-eroded-format");

    NodePtr mask = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(mask));
    setParitySourceOrigin(mask, 8, 4);
    connectNodes(mask, node, 1, true);
    ASSERT_TRUE(setKnobValues(node, "enableMask_Mask", { 1. }));
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 0.5 }));
    expectSame("premultiplied-eroded-format-mask-mix");
}

// The weights and the fill are split between threads by rows, each value computed by one thread
// in a fixed order, so any thread count gives the same floats.
TEST_F(NativeEdgePushTest, FillIsTheSameOnAnyThreadCount)
{
    const RectI extent(-13, 7, -13 + 257, 7 + 193);
    const std::vector<float> source = fillSource(extent);
    std::vector<float> reference;
    {
        RenderCancellation never([]() { return false; });
        ASSERT_TRUE(EdgePushFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 1.5, 1.5, 1, never, &reference));
    }
    ASSERT_EQ((std::size_t)extent.width() * extent.height() * 4, reference.size());
    for (int nThreads : { 2, 3, 8 }) {
        RenderCancellation never([]() { return false; });
        std::vector<float> result;
        ASSERT_TRUE(EdgePushFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 1.5, 1.5, nThreads, never, &result));
        ASSERT_EQ(reference.size(), result.size());
        EXPECT_EQ(0, std::memcmp(reference.data(), result.data(), reference.size() * sizeof(float))) << nThreads << " threads";
    }
}

// An abort raised halfway through the fill's checks stops it there: it returns false, without
// asking again.
TEST_F(NativeEdgePushTest, AbortedFillReturnsPromptly)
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
        ASSERT_TRUE(EdgePushFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 2., 2., 1, counting, &result));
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
        finished = EdgePushFill::compute(fillParams(), kFillLuma, nullptr, extent, source.data(), 2., 2., 1, aborting, &result);
    }
    EXPECT_FALSE(finished);
    EXPECT_EQ(abortAt, asked);
}

// The fill is computed once for the windows of a frame, and again once a knob changes.
TEST_F(NativeEdgePushTest, FillIsComputedOncePerFrame)
{
    resetProject();
    NodePtr node = makeEdgePush(makeMatte());
    ASSERT_TRUE(bool(node));
    appPTR->clearAllCaches();
    std::atomic<int> computes(0);
    std::mutex keysMutex;
    std::string keys;
    RawNodeSupport::setFrameComputedHookForTests([&computes, &keysMutex, &keys](const char* what, U64 key) {
        if (std::string(what) == kEdgePushFillCache) {
            ++computes;
            std::lock_guard<std::mutex> lock(keysMutex);
            keys += ' ' + std::to_string(key);
        }
    });

    const RectI rod = pixelRoD(node);
    const int half = (rod.y1 + rod.y2) / 2;
    RenderedPlane bottom, top, middle;
    EXPECT_TRUE(renderRGBA(node, RectI(rod.x1, rod.y1, rod.x2, half), &bottom, false));
    EXPECT_TRUE(renderRGBA(node, RectI(rod.x1, half, rod.x2, rod.y2), &top, false));
    EXPECT_EQ(1, computes.load()) << "keys:" << keys;

    EXPECT_TRUE(setKnobValues(node, kEdgeFillParamThreshold, { 0.5 }));
    EXPECT_TRUE(renderRGBA(node, RectI(rod.x1 + 4, rod.y1 + 4, rod.x2 - 4, rod.y2 - 4), &middle, false));
    EXPECT_EQ(2, computes.load()) << "keys:" << keys;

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

class NativeEdgePushMaskTest
    : public NativeEdgePushSoftTest {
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
TEST_F(NativeEdgePushMaskTest, MaskOfSoftSourceMatchesAnalytically)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr withMask = makeEdgePush(source);
    NodePtr without = makeEdgePush(source);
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
    const int y = (kBox.y1 + kBox.y2) / 2;
    const float boxAlpha = at(in, kBox.x1, y, 3);
    EXPECT_NEAR(boxAlpha * (1. - boxAlpha), mask.pixels[(std::size_t)(y - rod.y1) * rod.width() + (std::size_t)(kBox.x1 - rod.x1)], 1e-6);
    EXPECT_NEAR(kRingAlpha * (1. - kRingAlpha), mask.pixels[(std::size_t)(y - rod.y1) * rod.width() + (std::size_t)(kBox.x1 - 2 - rod.x1)], 1e-6);
}

// A step threshold above the ring and below the box: the ring's alpha is all edge, the box's none.
TEST_F(NativeEdgePushMaskTest, StepThresholdMask)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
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
TEST_F(NativeEdgePushMaskTest, MaskIsZeroOutsideSourceRoD)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeConstant({ 0.3 * kColour[0], 0.3 * kColour[1], 0.3 * kColour[2], 0.3 }, &kBox);
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgePush(source);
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
TEST_F(NativeEdgePushMaskTest, MaskAloneMatchesMaskWithColour)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeSoftMatte(true);
    ASSERT_TRUE(bool(source));
    NodePtr alone = makeEdgePush(source);
    NodePtr both = makeEdgePush(source);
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
TEST_F(NativeEdgePushMaskTest, MaskAloneFirstReadsTheMatteColour)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeConstant({ 0.1, 0.5, 0.9, 1. }, NULL);
    NodePtr matte = makeMatte();
    ASSERT_TRUE(bool(source) && bool(matte));
    NodePtr withMask = makeEdgePush(source);
    NodePtr plain = makeEdgePush(source);
    ASSERT_TRUE(bool(withMask) && bool(plain));
    for (const NodePtr& n : { withMask, plain }) {
        connectNodes(matte, n, kEdgePushInputMatte, true);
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
