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
#include "Engine/Nodes/Filter/EdgeDistort.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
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

// The disc's bounding box: a disc of radius 20 centred on (32, 24), transparent black around it.
const RectI kDiscBox(12, 4, 52, 44);
const double kDiscCentreX = 32.;
const double kDiscCentreY = 24.;
const double kDiscRadius = 20.;
const double kDiscColour[3] = { 0.8, 0.4, 0.2 };

bool
isNative(const NodePtr& node)
{
    return node && dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
}

RectI
pixelRoD(const NodePtr& node,
         unsigned mipmapLevel = 0)
{
    EffectInstancePtr effect = node->getEffectInstance();
    RectD rod;
    const StatusEnum stat = effect->getRegionOfDefinition(effect->getRenderHash(), kTime, RenderScale::fromMipmapLevel(mipmapLevel), ViewIdx(0), &rod);
    EXPECT_NE(eStatusFailed, stat);

    return rod.toPixelEnclosing(mipmapLevel, 1.);
}

bool
renderRGBA(const NodePtr& node,
           const RectI& window,
           RenderedPlane* plane,
           unsigned mipmapLevel = 0)
{
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), mipmapLevel, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error, true);
    EXPECT_TRUE(ok) << error;
    if (!ok || (planes.size() != 1) || (planes[0].channels.size() != 4)) {
        return false;
    }
    *plane = planes[0];

    return true;
}

float
at(const RenderedPlane& plane,
   int x,
   int y,
   int c)
{
    const RectI& w = plane.window;

    return plane.pixels[((std::size_t)(y - w.y1) * w.width() + (std::size_t)(x - w.x1)) * 4 + c];
}

bool
contains(const RectI& r,
         int x,
         int y)
{
    return (x >= r.x1) && (x < r.x2) && (y >= r.y1) && (y < r.y2);
}

// The displacement EdgeDistortWarp gives matte over domain with a Blur and Amount in pixels.
std::vector<float>
displacementOf(const RectI& domain,
               const std::vector<float>& matte,
               double blur,
               double amount)
{
    const EdgeDistortWarp::Axis axis = EdgeDistortWarp::axis(blur / 2.4, amount);
    RenderCancellation never([]() { return false; });
    std::vector<float> result;
    EXPECT_TRUE(EdgeDistortWarp::displacement(domain, matte.data(), nullptr, axis, axis, 1.f, 1, never, &result));

    return result;
}

} // namespace

class NativeEdgeDistortTest
    : public BaseTest {
protected:
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "nativeEdgeDistort64x48", 1.));
    }

    // A Constant of colour rgba over the project format.
    NodePtr makeConstant(const std::vector<double>& rgba)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        EXPECT_TRUE(setKnobValue(node, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentProject)));
        EXPECT_TRUE(setKnobValues(node, kConstantParamColor, rgba));

        return node;
    }

    // An opaque disc of kDiscColour over transparent black, with a hard edge, filling kDiscBox.
    NodePtr makeDisc()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_RADIAL), PLUGIN_MAJOR_NATRON_RADIAL);
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        EXPECT_TRUE(setKnobValue(node, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
        EXPECT_TRUE(setKnobValues(node, kNativeGeneratorParamBottomLeft, { (double)kDiscBox.x1, (double)kDiscBox.y1 }));
        EXPECT_TRUE(setKnobValues(node, kNativeGeneratorParamSize, { (double)kDiscBox.width(), (double)kDiscBox.height() }));
        EXPECT_TRUE(setKnobValues(node, kRadialParamSoftness, { 0. }));
        EXPECT_TRUE(setKnobValues(node, kRadialParamColor0, { 0., 0., 0., 0. }));
        EXPECT_TRUE(setKnobValues(node, kRadialParamColor1, { kDiscColour[0], kDiscColour[1], kDiscColour[2], 1. }));

        return node;
    }

    NodePtr makeParitySource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
        EXPECT_TRUE(bool(source));
        if (source) {
            setParitySourceOrigin(source, 0, 0);
        }

        return source;
    }

    NodePtr makeEdgeDistort(const NodePtr& source)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEDISTORT), PLUGIN_MAJOR_NATRON_EDGEDISTORT);
        EXPECT_TRUE(isNative(node));
        if (node && source) {
            connectNodes(source, node, 0, true);
        }

        return node;
    }
};

TEST_F(NativeEdgeDistortTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_EDGEDISTORT, PLUGIN_MAJOR_NATRON_EDGEDISTORT, "EdgeDistort");
}

TEST_F(NativeEdgeDistortTest, InputsAndKnobs)
{
    resetProject();
    NodePtr node = makeEdgeDistort(NodePtr());
    ASSERT_TRUE(isNative(node));
    EXPECT_EQ(std::string("Source"), node->getInputLabel(0));
    EXPECT_EQ(std::string("Mask"), node->getInputLabel(1));
    EXPECT_EQ(std::string(kEdgeFillInputMatteLabel), node->getInputLabel(kEdgeDistortInputMatte));
    EXPECT_EQ(std::string(kEdgeDistortInputVectorLabel), node->getInputLabel(kEdgeDistortInputVector));
    EXPECT_TRUE(node->getEffectInstance()->isInputMask(1));
    EXPECT_FALSE(node->getEffectInstance()->isInputMask(kEdgeDistortInputVector));

    KnobDoublePtr amount = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeDistortParamAmount));
    ASSERT_TRUE(bool(amount));
    EXPECT_EQ(std::string("Amount"), amount->getLabel());
    EXPECT_EQ(10., amount->getValue());
    KnobDoublePtr blur = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeDistortParamBlur));
    ASSERT_TRUE(bool(blur));
    EXPECT_EQ(std::string("Blur"), blur->getLabel());
    EXPECT_EQ(10., blur->getValue());
    KnobChoicePtr filter = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kResamplerParamFilterType));
    ASSERT_TRUE(bool(filter));
    EXPECT_EQ((int)Resampler::eFilterCubic, filter->getValue());
    KnobBoolPtr sourcePremultiplied = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kEdgeFillParamSourcePremultiplied));
    ASSERT_TRUE(bool(sourcePremultiplied));
    EXPECT_FALSE(sourcePremultiplied->getValue());
    KnobBoolPtr premultiplyOutput = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kEdgeFillParamPremultiplyOutput));
    ASSERT_TRUE(bool(premultiplyOutput));
    EXPECT_FALSE(premultiplyOutput->getValue());
    EXPECT_TRUE(bool(node->getKnobByName(kEdgeFillParamEdgeMaskLayer)));
    EXPECT_FALSE(bool(node->getKnobByName(kEdgeFillParamFillExtent)));

    const std::vector<KnobIPtr> knobs = node->getEffectInstance()->getKnobs_mt_safe();
    const std::vector<std::string> expected = { kEdgeFillParamMatte, kEdgeFillParamSourcePremultiplied, kEdgeFillParamThreshold, kEdgeFillParamSoftness, kEdgeFillParamErode, kEdgeDistortParamAmount, kEdgeDistortParamBlur, kResamplerParamFilterType, kResamplerParamFilterClamp, kEdgeFillParamEdgeMaskLayer, kEdgeFillParamPremultiplyOutput };
    std::vector<std::string> order;
    for (const KnobIPtr& knob : knobs) {
        const std::string name = knob->getName();
        if (std::find(expected.begin(), expected.end(), name) != expected.end()) {
            order.push_back(name);
        }
    }
    EXPECT_EQ(expected, order);
}

// An Amount of 0 moves no pixel and leaves the region of definition alone: the output is the
// source, bit for bit, whatever the filter.
TEST_F(NativeEdgeDistortTest, AmountZeroIsIdentity)
{
    resetProject();
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeDistort(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeDistortParamAmount, { 0. }));

    for (const char* filter : { "cubic", "impulse", "lanczos4" }) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
        const RectI rod = pixelRoD(node);
        ASSERT_EQ(pixelRoD(source), rod) << filter;
        RenderedPlane in, out;
        ASSERT_TRUE(renderRGBA(source, rod, &in));
        ASSERT_TRUE(renderRGBA(node, rod, &out));
        ASSERT_EQ(in.pixels.size(), out.pixels.size());
        EXPECT_EQ(0, std::memcmp(in.pixels.data(), out.pixels.data(), in.pixels.size() * sizeof(float))) << filter;
    }
}

// A hard straight edge moves the pixels either side of it by exactly Amount, towards the solid
// side and along the edge's normal only.
TEST(NativeEdgeDistortWarp, StraightEdgeDisplacesByAmount)
{
    const RectI domain(-7, 3, -7 + 80, 3 + 20);
    const int width = domain.width();
    const int height = domain.height();
    const int edge = 40;
    std::vector<float> matte((std::size_t)width * height, 0.f);
    for (int y = 0; y < height; ++y) {
        for (int x = edge; x < width; ++x) {
            matte[(std::size_t)y * width + x] = 1.f;
        }
    }

    for (double amount : { 10., 3.5 }) {
        const std::vector<float> d = displacementOf(domain, matte, 10., amount);
        ASSERT_EQ((std::size_t)width * height * 2, d.size());
        for (int y = 0; y < height; ++y) {
            for (int x : { edge - 1, edge }) {
                const std::size_t i = ((std::size_t)y * width + x) * 2;
                EXPECT_NEAR(amount, d[i], amount * 1e-5) << "amount " << amount << " at (" << x << "," << y << ")";
                EXPECT_EQ(0.f, d[i + 1]) << "amount " << amount << " at (" << x << "," << y << ")";
            }
            for (int x = 0; x < width; ++x) {
                const std::size_t i = ((std::size_t)y * width + x) * 2;
                EXPECT_GE(d[i], 0.f);
                EXPECT_LE(d[i], (float)amount);
            }
        }
    }
}

// Around a disc, the pixels just outside its edge move towards its centre, by nearly Amount.
TEST(NativeEdgeDistortWarp, DiscPixelsJustOutsideMoveInwards)
{
    const RectI domain(0, 0, 64, 64);
    const double cx = 32.;
    const double cy = 32.;
    const double radius = 16.;
    const double amount = 10.;
    std::vector<float> matte((std::size_t)domain.width() * domain.height(), 0.f);
    for (int y = 0; y < domain.height(); ++y) {
        for (int x = 0; x < domain.width(); ++x) {
            const double dx = x + 0.5 - cx;
            const double dy = y + 0.5 - cy;
            matte[(std::size_t)y * domain.width() + x] = (dx * dx + dy * dy < radius * radius) ? 1.f : 0.f;
        }
    }
    const std::vector<float> d = displacementOf(domain, matte, 10., amount);

    int checked = 0;
    for (int y = 0; y < domain.height(); ++y) {
        for (int x = 0; x < domain.width(); ++x) {
            const double px = x + 0.5 - cx;
            const double py = y + 0.5 - cy;
            const double r = std::sqrt(px * px + py * py);
            if ((r < radius) || (r >= radius + 1.5)) {
                continue;
            }
            ++checked;
            const std::size_t i = ((std::size_t)y * domain.width() + x) * 2;
            const double dx = d[i];
            const double dy = d[i + 1];
            const double length = std::sqrt(dx * dx + dy * dy);
            EXPECT_LE(length, amount * (1. + 1e-6)) << "(" << x << "," << y << ")";
            EXPECT_GE(length, 0.75 * amount) << "(" << x << "," << y << ")";
            // The cosine of the angle between the displacement and the way to the centre.
            const double inwards = -(dx * px + dy * py) / (length * r);
            EXPECT_GT(inwards, 0.95) << "(" << x << "," << y << ")";
        }
    }
    EXPECT_GT(checked, 50);
}

// Where the matte is flat, solid or clear, nothing moves.
TEST(NativeEdgeDistortWarp, FlatMatteGivesNoDisplacement)
{
    const RectI domain(-5, -9, 40, 30);
    for (float value : { 0.f, 1.f, 0.37f }) {
        const std::vector<float> matte((std::size_t)domain.width() * domain.height(), value);
        const std::vector<float> d = displacementOf(domain, matte, 10., 10.);
        ASSERT_EQ(matte.size() * 2, d.size());
        for (std::size_t i = 0; i < d.size(); ++i) {
            ASSERT_EQ(0.f, d[i]) << "matte " << value << " float " << i;
        }
    }
}

// A Vector input sets the displacement, Amount times its red and green, held to a length of
// Amount, 0 past its pixels, whatever the matte.
TEST(NativeEdgeDistortWarp, VectorSetsTheDisplacement)
{
    const RectI domain(0, 0, 16, 8);
    std::vector<float> matte((std::size_t)domain.width() * domain.height(), 0.f);
    for (std::size_t i = 0; i < matte.size(); i += 3) {
        matte[i] = 1.f;
    }
    EdgeFillMatte vector;
    vector.bounds = RectI(0, 0, 8, 8);
    vector.nComps = 4;
    vector.connected = true;
    vector.pixels.assign((std::size_t)vector.bounds.width() * vector.bounds.height() * 4, 0.f);
    for (std::size_t i = 0; i < (std::size_t)vector.bounds.width() * vector.bounds.height(); ++i) {
        vector.pixels[i * 4] = (i % 2) ? 0.5f : 3.f;
        vector.pixels[i * 4 + 1] = (i % 2) ? -0.25f : 4.f;
    }

    const EdgeDistortWarp::Axis axis = EdgeDistortWarp::axis(10. / 2.4, 10.);
    RenderCancellation never([]() { return false; });
    std::vector<float> d;
    ASSERT_TRUE(EdgeDistortWarp::displacement(domain, matte.data(), &vector, axis, axis, 1.f, 1, never, &d));
    for (int y = 0; y < domain.height(); ++y) {
        for (int x = 0; x < domain.width(); ++x) {
            const std::size_t i = ((std::size_t)y * domain.width() + x) * 2;
            if (x >= vector.bounds.x2) {
                EXPECT_EQ(0.f, d[i]) << "(" << x << "," << y << ")";
                EXPECT_EQ(0.f, d[i + 1]) << "(" << x << "," << y << ")";
            } else if (((std::size_t)y * vector.bounds.width() + x) % 2) {
                EXPECT_EQ(5.f, d[i]) << "(" << x << "," << y << ")";
                EXPECT_EQ(-2.5f, d[i + 1]) << "(" << x << "," << y << ")";
            } else {
                // (30, 40) shortened to a length of 10.
                EXPECT_NEAR(6., d[i], 1e-5) << "(" << x << "," << y << ")";
                EXPECT_NEAR(8., d[i + 1], 1e-5) << "(" << x << "," << y << ")";
            }
        }
    }
}

// On pixels twice as wide as tall, a size spans half as many pixels along x as along y: a hard
// edge moves by each axis's amount along its normal, a vector moves each axis by its own amount,
// and the length a displacement is held to is the same distance along either axis.
TEST(NativeEdgeDistortWarp, DisplacementFollowsThePixelAspectRatio)
{
    const EdgeDistortWarp::Axis x = EdgeDistortWarp::axis(5. / 2.4, 5.);
    const EdgeDistortWarp::Axis y = EdgeDistortWarp::axis(10. / 2.4, 10.);
    const float aspect = 0.5f;
    RenderCancellation never([]() { return false; });

    for (bool vertical : { true, false }) {
        const RectI domain = vertical ? RectI(0, 0, 80, 20) : RectI(0, 0, 20, 80);
        const int width = domain.width();
        const int height = domain.height();
        const int edge = 40;
        std::vector<float> matte((std::size_t)width * height, 0.f);
        for (int row = 0; row < height; ++row) {
            for (int col = 0; col < width; ++col) {
                matte[(std::size_t)row * width + col] = ((vertical ? col : row) >= edge) ? 1.f : 0.f;
            }
        }
        std::vector<float> d;
        ASSERT_TRUE(EdgeDistortWarp::displacement(domain, matte.data(), nullptr, x, y, aspect, 1, never, &d));
        ASSERT_EQ(matte.size() * 2, d.size());
        const double amount = vertical ? 5. : 10.;
        for (int across = 0; across < (vertical ? height : width); ++across) {
            for (int at : { edge - 1, edge }) {
                const int col = vertical ? at : across;
                const int row = vertical ? across : at;
                const std::size_t i = ((std::size_t)row * width + col) * 2;
                const float along = vertical ? d[i] : d[i + 1];
                const float normal = vertical ? d[i + 1] : d[i];
                EXPECT_NEAR(amount, along, amount * 1e-5) << (vertical ? "vertical" : "horizontal") << " edge at (" << col << "," << row << ")";
                EXPECT_EQ(0.f, normal) << (vertical ? "vertical" : "horizontal") << " edge at (" << col << "," << row << ")";
            }
        }
    }

    const RectI domain(0, 0, 3, 1);
    const std::vector<float> matte(3, 0.f);
    EdgeFillMatte vector;
    vector.bounds = domain;
    vector.nComps = 2;
    vector.connected = true;
    vector.pixels = { 0.5f, 0.f, 0.f, 0.5f, 1.f, 1.f };
    std::vector<float> d;
    ASSERT_TRUE(EdgeDistortWarp::displacement(domain, matte.data(), &vector, x, y, aspect, 1, never, &d));
    ASSERT_EQ((std::size_t)6, d.size());
    EXPECT_EQ(2.5f, d[0]);
    EXPECT_EQ(0.f, d[1]);
    EXPECT_EQ(0.f, d[2]);
    EXPECT_EQ(5.f, d[3]);
    // (5, 10), y measured in the pixels of x, has a length of 5 times the square root of 2, so it
    // is shortened to 5 along its own direction.
    EXPECT_NEAR(5. / std::sqrt(2.), d[4], 1e-5);
    EXPECT_NEAR(10. / std::sqrt(2.), d[5], 1e-5);
}

// Pixels just outside a disc read its colour from inside it, and keep the source's alpha, 0;
// pixels deep inside, where the blurred matte is flat, are unchanged.
TEST_F(NativeEdgeDistortTest, DiscPixelsJustOutsideSampleFromInside)
{
    resetProject();
    NodePtr source = makeDisc();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeDistort(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("impulse")));

    const RectI sourceRoD = pixelRoD(source);
    const RectI rod = pixelRoD(node);
    EXPECT_EQ(RectI(sourceRoD.x1 - 10, sourceRoD.y1 - 10, sourceRoD.x2 + 10, sourceRoD.y2 + 10), rod);
    RenderedPlane in, out;
    ASSERT_TRUE(renderRGBA(source, sourceRoD, &in));
    ASSERT_TRUE(renderRGBA(node, rod, &out));

    int outside = 0;
    int inside = 0;
    for (int y = rod.y1; y < rod.y2; ++y) {
        for (int x = rod.x1; x < rod.x2; ++x) {
            const double px = x + 0.5 - kDiscCentreX;
            const double py = y + 0.5 - kDiscCentreY;
            const double r = std::sqrt(px * px + py * py);
            const bool inSource = contains(sourceRoD, x, y);
            if ((r > kDiscRadius + 1.) && (r < kDiscRadius + 3.)) {
                ++outside;
                for (int c = 0; c < 3; ++c) {
                    EXPECT_EQ((float)kDiscColour[c], at(out, x, y, c)) << "(" << x << "," << y << ") channel " << c;
                }
                EXPECT_EQ(inSource ? at(in, x, y, 3) : 0.f, at(out, x, y, 3)) << "(" << x << "," << y << ")";
            } else if (r < 3.) {
                ++inside;
                for (int c = 0; c < 4; ++c) {
                    EXPECT_EQ(at(in, x, y, c), at(out, x, y, c)) << "(" << x << "," << y << ") channel " << c;
                }
            }
        }
    }
    EXPECT_GT(outside, 100);
    EXPECT_GT(inside, 10);
}

// The Vector input replaces the matte's slope: a constant vector moves every pixel by Amount
// times it, and a zero one moves none, though the matte has edges everywhere.
TEST_F(NativeEdgeDistortTest, VectorInputOverridesGradient)
{
    resetProject();
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeDistort(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("impulse")));
    const RectI sourceRoD = pixelRoD(source);
    RenderedPlane in;
    ASSERT_TRUE(renderRGBA(source, sourceRoD, &in));

    NodePtr still = makeConstant({ 0., 0., 0., 1. });
    ASSERT_TRUE(bool(still));
    connectNodes(still, node, kEdgeDistortInputVector, true);
    RenderedPlane unmoved;
    ASSERT_TRUE(renderRGBA(node, sourceRoD, &unmoved));
    ASSERT_EQ(in.pixels.size(), unmoved.pixels.size());
    EXPECT_EQ(0, std::memcmp(in.pixels.data(), unmoved.pixels.data(), in.pixels.size() * sizeof(float)));

    // Amount 10 times (0.5, -0.3): each pixel reads the source 5 pixels right and 3 down.
    NodePtr shift = makeConstant({ 0.5, -0.3, 0., 1. });
    ASSERT_TRUE(bool(shift));
    disconnectNodes(still, node, true);
    connectNodes(shift, node, kEdgeDistortInputVector, true);
    RenderedPlane moved;
    ASSERT_TRUE(renderRGBA(node, sourceRoD, &moved));
    int checked = 0;
    for (int y = sourceRoD.y1; y < sourceRoD.y2; ++y) {
        for (int x = sourceRoD.x1; x < sourceRoD.x2; ++x) {
            ASSERT_EQ(at(in, x, y, 3), at(moved, x, y, 3)) << "(" << x << "," << y << ")";
            if (!contains(sourceRoD, x + 5, y - 3)) {
                continue;
            }
            ++checked;
            for (int c = 0; c < 3; ++c) {
                ASSERT_EQ(at(in, x + 5, y - 3, c), at(moved, x, y, c)) << "(" << x << "," << y << ") channel " << c;
            }
        }
    }
    EXPECT_GT(checked, 1000);

    // Disconnected, the matte's slope moves the pixels again, as for a node that never had a
    // Vector input.
    disconnectNodes(shift, node, true);
    NodePtr fresh = makeEdgeDistort(source);
    ASSERT_TRUE(bool(fresh));
    ASSERT_TRUE(setKnobValue(fresh, kResamplerParamFilterType, std::string("impulse")));
    const RectI rod = pixelRoD(fresh);
    ASSERT_EQ(rod, pixelRoD(node));
    RenderedPlane disconnected, expected;
    ASSERT_TRUE(renderRGBA(node, rod, &disconnected));
    ASSERT_TRUE(renderRGBA(fresh, rod, &expected));
    ASSERT_EQ(expected.pixels.size(), disconnected.pixels.size());
    EXPECT_EQ(0, std::memcmp(expected.pixels.data(), disconnected.pixels.data(), expected.pixels.size() * sizeof(float)));
}

// At half the render scale every size halves: Amount 10 grows the region of definition by 5
// pixels, and a constant Vector moves every pixel half as far as at full scale.
TEST_F(NativeEdgeDistortTest, SizesFollowTheRenderScale)
{
    resetProject();
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeDistort(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("impulse")));
    ASSERT_TRUE(setKnobValues(node, kEdgeDistortParamAmount, { 10. }));

    for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
        const int grow = 10 >> mipmapLevel;
        const RectI sourceRoD = pixelRoD(source, mipmapLevel);
        EXPECT_EQ(RectI(sourceRoD.x1 - grow, sourceRoD.y1 - grow, sourceRoD.x2 + grow, sourceRoD.y2 + grow), pixelRoD(node, mipmapLevel)) << "mipmap " << mipmapLevel;
    }

    // Amount 10 times (0.4, -0.2): each pixel reads the source 4 pixels right and 2 down at full
    // scale, 2 right and 1 down at half.
    NodePtr shift = makeConstant({ 0.4, -0.2, 0., 1. });
    ASSERT_TRUE(bool(shift));
    connectNodes(shift, node, kEdgeDistortInputVector, true);
    for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
        const int dx = 4 >> mipmapLevel;
        const int dy = -(2 >> mipmapLevel);
        const RectI sourceRoD = pixelRoD(source, mipmapLevel);
        RenderedPlane in, moved;
        ASSERT_TRUE(renderRGBA(source, sourceRoD, &in, mipmapLevel));
        ASSERT_TRUE(renderRGBA(node, sourceRoD, &moved, mipmapLevel));
        int checked = 0;
        for (int y = sourceRoD.y1; y < sourceRoD.y2; ++y) {
            for (int x = sourceRoD.x1; x < sourceRoD.x2; ++x) {
                if (!contains(sourceRoD, x + dx, y + dy)) {
                    continue;
                }
                ++checked;
                for (int c = 0; c < 3; ++c) {
                    ASSERT_EQ(at(in, x + dx, y + dy, c), at(moved, x, y, c)) << "mipmap " << mipmapLevel << " (" << x << "," << y << ") channel " << c;
                }
            }
        }
        EXPECT_GT(checked, 200) << "mipmap " << mipmapLevel;
    }
}

// With the Matte None every pixel is solid: the matte is flat and the output is the source.
TEST_F(NativeEdgeDistortTest, FlatMatteIsUnchanged)
{
    resetProject();
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeDistort(source);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteNone)));
    const RectI sourceRoD = pixelRoD(source);
    RenderedPlane in, out;
    ASSERT_TRUE(renderRGBA(source, sourceRoD, &in));
    ASSERT_TRUE(renderRGBA(node, sourceRoD, &out));
    ASSERT_EQ(in.pixels.size(), out.pixels.size());
    EXPECT_EQ(0, std::memcmp(in.pixels.data(), out.pixels.data(), in.pixels.size() * sizeof(float)));
}

// Every stage reads within the halo, at absolute pixel positions, so tiles rendered apart equal
// the whole frame rendered at once, bit for bit, for each filter.
TEST_F(NativeEdgeDistortTest, TiledRenderMatchesWholeFrame)
{
    resetProject();
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    NodePtr tiled = makeEdgeDistort(source);
    NodePtr whole = makeEdgeDistort(source);
    ASSERT_TRUE(bool(tiled) && bool(whole));
    for (const NodePtr& node : { tiled, whole }) {
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 1.5 }));
        ASSERT_TRUE(setKnobValues(node, kEdgeDistortParamBlur, { 6. }));
    }

    for (const char* filter : { "cubic", "impulse", "lanczos4" }) {
        for (const NodePtr& node : { tiled, whole }) {
            ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
        }
        const RectI rod = pixelRoD(whole);
        ASSERT_EQ(rod, pixelRoD(tiled));
        const int midX = (rod.x1 + rod.x2) / 2;
        const int midY = (rod.y1 + rod.y2) / 2;
        const std::vector<RectI> tiles = { RectI(rod.x1, rod.y1, midX, midY), RectI(midX, rod.y1, rod.x2, midY), RectI(rod.x1, midY, midX, rod.y2), RectI(midX, midY, rod.x2, rod.y2) };
        RenderedPlane all;
        ASSERT_TRUE(renderRGBA(whole, rod, &all));
        for (const RectI& tile : tiles) {
            RenderedPlane part;
            ASSERT_TRUE(renderRGBA(tiled, tile, &part));
            for (int y = tile.y1; y < tile.y2; ++y) {
                for (int x = tile.x1; x < tile.x2; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        ASSERT_EQ(at(all, x, y, c), at(part, x, y, c)) << filter << " (" << x << "," << y << ") channel " << c;
                    }
                }
            }
        }
    }
}

// The displacement and the warp split rows between threads, each value computed by one thread in
// a fixed order, so any thread count gives the same floats.
TEST(NativeEdgeDistortWarp, WarpIsTheSameOnAnyThreadCount)
{
    const RectI domain(-13, 7, -13 + 97, 7 + 71);
    const std::size_t n = (std::size_t)domain.width() * domain.height();
    std::vector<float> matte(n);
    std::vector<float> plate(n * 3);
    for (std::size_t i = 0; i < n; ++i) {
        const int x = (int)(i % domain.width());
        const int y = (int)(i / domain.width());
        matte[i] = (((x / 9) + (y / 7)) % 3 == 0) ? 1.f : 0.f;
        for (int c = 0; c < 3; ++c) {
            plate[i * 3 + c] = 0.5f + 0.5f * std::sin(0.13f * x + 0.07f * y + c);
        }
    }
    const RectI window(domain.x1 + 12, domain.y1 + 12, domain.x2 - 12, domain.y2 - 12);
    const EdgeDistortWarp::Axis axis = EdgeDistortWarp::axis(4. / 2.4, 8.);

    for (Resampler::FilterEnum filter : { Resampler::eFilterCubic, Resampler::eFilterImpulse, Resampler::eFilterLanczos4 }) {
        std::vector<float> reference;
        {
            RenderCancellation never([]() { return false; });
            std::vector<float> d;
            ASSERT_TRUE(EdgeDistortWarp::displacement(domain, matte.data(), nullptr, axis, axis, 1.f, 1, never, &d));
            ASSERT_TRUE(EdgeDistortWarp::warp(domain, window, plate.data(), d, Resampler::FilterSpec(filter), false, 1, never, &reference));
        }
        ASSERT_EQ((std::size_t)window.width() * window.height() * 3, reference.size());
        for (int nThreads : { 2, 3, 8 }) {
            RenderCancellation never([]() { return false; });
            std::vector<float> d;
            std::vector<float> result;
            ASSERT_TRUE(EdgeDistortWarp::displacement(domain, matte.data(), nullptr, axis, axis, 1.f, nThreads, never, &d));
            ASSERT_TRUE(EdgeDistortWarp::warp(domain, window, plate.data(), d, Resampler::FilterSpec(filter), false, nThreads, never, &result));
            ASSERT_EQ(reference.size(), result.size());
            EXPECT_EQ(0, std::memcmp(reference.data(), result.data(), reference.size() * sizeof(float))) << nThreads << " threads, filter " << (int)filter;
        }
    }
}

// Legacy and task-graph renders agree bit for bit, with the defaults, with both premultiplications,
// an erosion, another filter with its clamp, with the Vector input, and with a mask and mix.
TEST_F(NativeEdgeDistortTest, SameBothWays)
{
    resetProject();
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    NodePtr node = makeEdgeDistort(source);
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
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 1.5 }));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("keys")));
    ASSERT_TRUE(setKnobValues(node, kResamplerParamFilterClamp, { 1. }));
    expectSame("premultiplied-eroded-keys-clamped");

    NodePtr vector = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(vector));
    setParitySourceOrigin(vector, 3, -2);
    connectNodes(vector, node, kEdgeDistortInputVector, true);
    expectSame("premultiplied-eroded-keys-clamped-vector");

    NodePtr mask = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(mask));
    setParitySourceOrigin(mask, 8, 4);
    connectNodes(mask, node, 1, true);
    ASSERT_TRUE(setKnobValues(node, "enableMask_Mask", { 1. }));
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 0.5 }));
    expectSame("premultiplied-eroded-keys-clamped-vector-mask-mix");
}

namespace {
const char kEdgeMaskLayerID[] = "edge";

ImageLayerDesc
edgeMaskDesc()
{
    return ImageLayerDesc(kEdgeMaskLayerID, std::vector<std::string>(1, "mask"));
}
} // namespace

class NativeEdgeDistortMaskTest
    : public NativeEdgeDistortTest {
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
TEST_F(NativeEdgeDistortMaskTest, MaskAloneFirstReadsTheMatteColour)
{
    resetProject();
    addMaskLayer();
    NodePtr source = makeConstant({ 0.1, 0.5, 0.9, 1. });
    NodePtr matte = makeDisc();
    ASSERT_TRUE(bool(source) && bool(matte));
    NodePtr withMask = makeEdgeDistort(source);
    NodePtr plain = makeEdgeDistort(source);
    ASSERT_TRUE(bool(withMask) && bool(plain));
    for (const NodePtr& n : { withMask, plain }) {
        connectNodes(matte, n, kEdgeDistortInputMatte, true);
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
    const int y = (int)kDiscCentreY;
    const std::size_t row = (std::size_t)(y - rod.y1) * rod.width();
    // The region of definition reaches Amount past the source, where there is no source alpha
    // for the mask to keep.
    const RectI sourceRoD = pixelRoD(source);
    ASSERT_LT(rod.x1, sourceRoD.x1);
    ASSERT_LT(sourceRoD.x1, kDiscBox.x1);
    EXPECT_EQ(0.f, planes[0].pixels[row + (std::size_t)((int)kDiscCentreX - rod.x1)]) << "the matte's disc is solid";
    EXPECT_EQ(1.f, planes[0].pixels[row + (std::size_t)(sourceRoD.x1 - rod.x1)]) << "past the matte's disc is all edge";
    EXPECT_EQ(0.f, planes[0].pixels[row]) << "past the source there is no alpha to mask";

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
    EXPECT_NEAR(0.5f, at(colour, kDiscBox.x1 - 2, y, 1), 1e-5) << "the warp outside the disc reads the flat source";
}
