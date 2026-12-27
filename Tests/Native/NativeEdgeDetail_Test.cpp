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
#include <cstring>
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
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Filter/EdgeDetail.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Generator/Constant.h"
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

const char kEdgeLayerID[] = "edge";

// A soft matte: a premultiplied ring of alpha kRingAlpha with an opaque box over it, transparent
// black around, whose edge mask, with a threshold of 0.5 and a softness of 1, is alpha * (1 - alpha):
// nonzero over the ring only.
const RectI kRing(10, 6, 54, 42);
const RectI kBox(20, 14, 44, 34);
const double kRingAlpha = 0.3;

bool
isNativeNode(const NodePtr& node)
{
    return node && dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
}

RectI
nodePixelRoD(const NodePtr& node)
{
    EffectInstancePtr effect = node->getEffectInstance();
    RectD rod;
    const StatusEnum stat = effect->getRegionOfDefinition(effect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &rod);
    EXPECT_NE(eStatusFailed, stat);

    return rod.toPixelEnclosing(0, 1.);
}

bool
renderLayers(const NodePtr& node,
             const RectI& window,
             const std::list<ImageLayerDesc>& layers,
             std::vector<RenderedPlane>* planes)
{
    std::string error;
    const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, planes, &error, true);
    EXPECT_TRUE(ok) << error;

    return ok && (planes->size() == layers.size());
}

bool
renderColour(const NodePtr& node,
             const RectI& window,
             RenderedPlane* plane)
{
    std::vector<RenderedPlane> planes;
    if (!renderLayers(node, window, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes) || (planes[0].channels.size() != 4)) {
        return false;
    }
    *plane = planes[0];

    return true;
}

float
pixel(const RenderedPlane& plane,
      int x,
      int y,
      int c)
{
    const RectI& w = plane.window;
    const std::size_t nComps = plane.channels.size();

    return plane.pixels[((std::size_t)(y - w.y1) * w.width() + (std::size_t)(x - w.x1)) * nComps + c];
}

ImageLayerDesc
edgeLayerDesc()
{
    return ImageLayerDesc(kEdgeLayerID, std::vector<std::string>(1, "mask"));
}

// The variance over the pixels of window, shrunk by margin, of a's colour minus b's.
double
residualVariance(const RenderedPlane& a,
                 const RenderedPlane& b,
                 const RectI& window,
                 int margin)
{
    double sum = 0.;
    double sumSq = 0.;
    std::size_t n = 0;
    for (int y = window.y1 + margin; y < window.y2 - margin; ++y) {
        for (int x = window.x1 + margin; x < window.x2 - margin; ++x) {
            for (int c = 0; c < 3; ++c) {
                const double d = (double)pixel(a, x, y, c) - (double)pixel(b, x, y, c);
                sum += d;
                sumSq += d * d;
                ++n;
            }
        }
    }
    if (!n) {
        return 0.;
    }
    const double mean = sum / (double)n;

    return sumSq / (double)n - mean * mean;
}

} // namespace

class NativeEdgeDetailTest
    : public BaseTest {
protected:
    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "nativeEdgeDetail64x48", 1.));
    }

    // A Constant of colour rgba, over the project format or over box with black outside.
    NodePtr makeFlat(const std::vector<double>& rgba,
                     const RectI* box = nullptr)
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

    NodePtr makeParity(bool noise)
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
        EXPECT_TRUE(bool(source));
        if (source) {
            setParitySourceOrigin(source, 0, 0);
            setParitySourceNoise(source, noise);
        }

        return source;
    }

    // a over b.
    NodePtr makeOverMerge(const NodePtr& b,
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

    NodePtr makeEdgeDetail(const NodePtr& source,
                           const NodePtr& original,
                           const NodePtr& mask)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEDETAIL), PLUGIN_MAJOR_NATRON_EDGEDETAIL);
        EXPECT_TRUE(isNativeNode(node));
        if (!node) {
            return node;
        }
        if (source) {
            connectNodes(source, node, kEdgeDetailInputSource, true);
        }
        if (original) {
            connectNodes(original, node, kEdgeDetailInputOriginal, true);
        }
        if (mask) {
            connectNodes(mask, node, kEdgeDetailInputMask, true);
        }

        return node;
    }

    // The node's render is the source's, bit for bit, over the source's region of definition.
    void expectPassesSourceThrough(const NodePtr& source,
                                   const NodePtr& node,
                                   const char* what)
    {
        const RectI rod = nodePixelRoD(source);
        RenderedPlane in, out;
        ASSERT_TRUE(renderColour(source, rod, &in)) << what;
        ASSERT_TRUE(renderColour(node, rod, &out)) << what;
        ASSERT_EQ(in.pixels.size(), out.pixels.size()) << what;
        EXPECT_EQ(0, std::memcmp(in.pixels.data(), out.pixels.data(), in.pixels.size() * sizeof(float))) << what;
    }
};

TEST_F(NativeEdgeDetailTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_EDGEDETAIL, PLUGIN_MAJOR_NATRON_EDGEDETAIL, "EdgeDetail");
}

TEST_F(NativeEdgeDetailTest, InputsAndKnobs)
{
    resetProject();
    NodePtr node = makeEdgeDetail(NodePtr(), NodePtr(), NodePtr());
    ASSERT_TRUE(isNativeNode(node));
    EXPECT_EQ(std::string("Source"), node->getInputLabel(kEdgeDetailInputSource));
    EXPECT_EQ(std::string(kEdgeDetailInputOriginalLabel), node->getInputLabel(kEdgeDetailInputOriginal));
    EXPECT_EQ(std::string(kEdgeDetailInputMaskLabel), node->getInputLabel(kEdgeDetailInputMask));

    KnobDoublePtr amount = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeDetailParamAmount));
    ASSERT_TRUE(amount != nullptr);
    EXPECT_EQ(std::string("Amount"), amount->getLabel());
    EXPECT_EQ(1., amount->getValue());
    KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kEdgeDetailParamSize));
    ASSERT_TRUE(size != nullptr);
    EXPECT_EQ(std::string("Size"), size->getLabel());
    EXPECT_EQ(2., size->getValue());
    KnobChoicePtr maskSource = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kEdgeDetailParamMaskSource));
    ASSERT_TRUE(maskSource != nullptr);
    EXPECT_EQ(std::string("Mask Source"), maskSource->getLabel());
    EXPECT_EQ((int)EdgeDetailMaskSource::SourceLayer, maskSource->getValue());
    KnobChannelSelectPtr maskLayer = std::dynamic_pointer_cast<KnobChannelSelect>(node->getKnobByName(kEdgeDetailParamMaskLayer));
    ASSERT_TRUE(maskLayer != nullptr);
    EXPECT_EQ(std::string("Mask Layer"), maskLayer->getLabel());
    EXPECT_EQ(std::string(kEdgeDetailDefaultMaskLayer), maskLayer->get());
    const char* const toggles[][2] = {
        { kEdgeFillParamSourcePremultiplied, "Source Premultiplied" },
        { kEdgeDetailParamOriginalPremultiplied, "Original Premultiplied" },
        { kEdgeFillParamPremultiplyOutput, "Premultiply Output" },
    };
    for (const auto& toggle : toggles) {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(toggle[0]));
        ASSERT_TRUE(knob != nullptr) << toggle[0];
        EXPECT_EQ(std::string(toggle[1]), knob->getLabel());
        EXPECT_FALSE(knob->getValue()) << toggle[0];
    }
}

// Amount 0 adds nothing, whatever the mask: the output is the source, bit for bit.
TEST_F(NativeEdgeDetailTest, AmountZeroIsIdentity)
{
    resetProject();
    NodePtr source = makeParity(false);
    NodePtr original = makeParity(true);
    NodePtr mask = makeFlat({ 1., 1., 1., 1. });
    ASSERT_TRUE(source && original && mask);
    NodePtr node = makeEdgeDetail(source, original, mask);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(kEdgeDetailMaskSourceMaskAlpha)));
    ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamAmount, { 0. }));

    ASSERT_NO_FATAL_FAILURE(expectPassesSourceThrough(source, node, "amount 0"));
}

TEST_F(NativeEdgeDetailTest, OriginalDisconnectedIsIdentity)
{
    resetProject();
    NodePtr source = makeParity(false);
    NodePtr mask = makeFlat({ 1., 1., 1., 1. });
    ASSERT_TRUE(source && mask);
    NodePtr node = makeEdgeDetail(source, NodePtr(), mask);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(kEdgeDetailMaskSourceMaskAlpha)));

    ASSERT_NO_FATAL_FAILURE(expectPassesSourceThrough(source, node, "no original"));
}

TEST_F(NativeEdgeDetailTest, MaskInputChoicesWithoutMaskAreIdentity)
{
    resetProject();
    NodePtr source = makeParity(false);
    NodePtr original = makeParity(true);
    ASSERT_TRUE(source && original);
    NodePtr node = makeEdgeDetail(source, original, NodePtr());
    ASSERT_TRUE(bool(node));

    for (const char* choice : { kEdgeDetailMaskSourceMaskAlpha, kEdgeDetailMaskSourceMaskLuminance }) {
        ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(choice)));
        ASSERT_NO_FATAL_FAILURE(expectPassesSourceThrough(source, node, choice));
    }
}

// The default Mask Layer, edge.mask, is missing from a source that has no such layer: no error,
// and the source passes through.
TEST_F(NativeEdgeDetailTest, MissingSourceLayerIsIdentity)
{
    resetProject();
    NodePtr source = makeParity(false);
    NodePtr original = makeParity(true);
    ASSERT_TRUE(source && original);
    NodePtr node = makeEdgeDetail(source, original, NodePtr());
    ASSERT_TRUE(bool(node));

    ASSERT_NO_FATAL_FAILURE(expectPassesSourceThrough(source, node, "missing layer"));
}

// A source that carries the low frequencies of a noisy original, its blur by the same Gaussian,
// gets the noise back under a full mask: the noise's variance in the output is the original's,
// where the source alone holds far less of it. The noise is measured against the same picture
// rendered without it, away from the borders, where the blurs see the edge.
TEST_F(NativeEdgeDetailTest, RestoresNoiseVariance)
{
    resetProject();
    NodePtr original = makeParity(true);
    NodePtr clean = makeParity(false);
    NodePtr mask = makeFlat({ 1., 1., 1., 1. });
    ASSERT_TRUE(original && clean && mask);
    NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    ASSERT_TRUE(bool(blur));
    connectNodes(original, blur, 0, true);
    ASSERT_TRUE(setKnobValue(blur, kBlurParamFilter, std::string(kBlurParamFilterFIRGaussian)));
    ASSERT_TRUE(setKnobValues(blur, kBlurParamSize, { 2., 2. }));
    NodePtr node = makeEdgeDetail(blur, original, mask);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(kEdgeDetailMaskSourceMaskAlpha)));

    const RectI window = nodePixelRoD(original);
    RenderedPlane out, orig, flat, smooth;
    ASSERT_TRUE(renderColour(node, window, &out));
    ASSERT_TRUE(renderColour(original, window, &orig));
    ASSERT_TRUE(renderColour(clean, window, &flat));
    ASSERT_TRUE(renderColour(blur, window, &smooth));

    const int margin = 8;
    const double originalVariance = residualVariance(orig, flat, window, margin);
    const double restoredVariance = residualVariance(out, flat, window, margin);
    const double sourceVariance = residualVariance(smooth, flat, window, margin);
    ASSERT_GT(originalVariance, 0.);
    EXPECT_NEAR(1., restoredVariance / originalVariance, 0.1);
    EXPECT_LT(sourceVariance, 0.5 * originalVariance);
}

// EdgePush with its edge mask written to the edge layer feeds EdgeDetail with nothing else
// wired: the default Source Layer and Mask Layer pick the mask up, and the detail added is the
// one a full mask adds, times the mask.
TEST_F(NativeEdgeDetailTest, PicksUpEdgePushMaskLayer)
{
    resetProject();
    std::string error;
    {
        const LayerRegistry::AddResultEnum added = getApp()->getProject()->addLayer(edgeLayerDesc(), LayerRegistryEntry::eOriginUser, &error);
        ASSERT_TRUE((added == LayerRegistry::eAddResultAdded) || (added == LayerRegistry::eAddResultUnchanged)) << error;
    }

    NodePtr black = makeFlat({ 0., 0., 0., 0. });
    NodePtr ring = makeFlat({ 0.1 * kRingAlpha, 0.9 * kRingAlpha, 0.1 * kRingAlpha, kRingAlpha }, &kRing);
    NodePtr box = makeFlat({ 0.8, 0.4, 0.2, 1. }, &kBox);
    NodePtr matte = makeOverMerge(makeOverMerge(black, ring), box);
    ASSERT_TRUE(bool(matte));
    NodePtr push = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEPUSH), PLUGIN_MAJOR_NATRON_EDGEPUSH);
    ASSERT_TRUE(isNativeNode(push));
    connectNodes(matte, push, 0, true);
    ASSERT_TRUE(setKnobValues(push, kEdgeFillParamSourcePremultiplied, { 1. }));
    ASSERT_TRUE(setKnobValues(push, kEdgeFillParamThreshold, { 0.5 }));
    ASSERT_TRUE(setKnobValues(push, kEdgeFillParamSoftness, { 1. }));
    KnobLayerSelectPtr pushLayer = std::dynamic_pointer_cast<KnobLayerSelect>(push->getEffectInstance()->getKnobByName(kEdgeFillParamEdgeMaskLayer));
    ASSERT_TRUE(pushLayer != nullptr);
    pushLayer->setLayer(kEdgeLayerID);

    NodePtr original = makeParity(true);
    NodePtr full = makeFlat({ 1., 1., 1., 1. });
    ASSERT_TRUE(original && full);
    NodePtr node = makeEdgeDetail(push, original, NodePtr());
    NodePtr reference = makeEdgeDetail(push, original, full);
    ASSERT_TRUE(node && reference);
    ASSERT_TRUE(setKnobValue(reference, kEdgeDetailParamMaskSource, std::string(kEdgeDetailMaskSourceMaskAlpha)));

    const RectI window = nodePixelRoD(node);
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(edgeLayerDesc());
    std::vector<RenderedPlane> pushPlanes;
    ASSERT_TRUE(renderLayers(push, window, layers, &pushPlanes));
    ASSERT_EQ(4u, pushPlanes[0].channels.size());
    ASSERT_EQ(1u, pushPlanes[1].channels.size());
    const RenderedPlane& src = pushPlanes[0];
    const RenderedPlane& edge = pushPlanes[1];
    RenderedPlane out, unmasked;
    ASSERT_TRUE(renderColour(node, window, &out));
    ASSERT_TRUE(renderColour(reference, window, &unmasked));

    int restored = 0;
    int ringPixels = 0;
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const float m = pixel(edge, x, y, 0);
            if (m > 0.f) {
                ++ringPixels;
            }
            for (int c = 0; c < 4; ++c) {
                const float s = pixel(src, x, y, c);
                const float o = pixel(out, x, y, c);
                if ((c == 3) || (m == 0.f)) {
                    ASSERT_EQ(s, o) << "(" << x << "," << y << ") channel " << c;
                    continue;
                }
                const float expected = s + m * (pixel(unmasked, x, y, c) - s);
                ASSERT_NEAR(expected, o, 1e-5f) << "(" << x << "," << y << ") channel " << c;
                if (std::fabs(o - s) > 1e-4f) {
                    ++restored;
                }
            }
        }
    }
    EXPECT_GT(ringPixels, 100);
    EXPECT_GT(restored, 100);
}

// A fresh EdgePush wired into a fresh EdgeDetail's Source, with the image before it on the
// Original, restores detail with every knob at its default and no layer created by hand.
TEST_F(NativeEdgeDetailTest, DefaultEdgePushChainRestoresDetail)
{
    resetProject();
    ImageLayerDesc registered;
    ASSERT_FALSE(getApp()->getProject()->findLayer(kEdgeLayerID, &registered)) << "a reset project has no edge layer";

    NodePtr black = makeFlat({ 0., 0., 0., 0. });
    NodePtr ring = makeFlat({ 0.1 * kRingAlpha, 0.9 * kRingAlpha, 0.1 * kRingAlpha, kRingAlpha }, &kRing);
    NodePtr box = makeFlat({ 0.8, 0.4, 0.2, 1. }, &kBox);
    NodePtr plate = makeOverMerge(makeOverMerge(black, ring), box);
    ASSERT_TRUE(bool(plate));
    NodePtr push = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEPUSH), PLUGIN_MAJOR_NATRON_EDGEPUSH);
    ASSERT_TRUE(isNativeNode(push));
    connectNodes(plate, push, 0, true);
    NodePtr node = makeEdgeDetail(push, plate, NodePtr());
    ASSERT_TRUE(bool(node));

    const RectI window = nodePixelRoD(node);
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(edgeLayerDesc());
    std::vector<RenderedPlane> pushPlanes;
    ASSERT_TRUE(renderLayers(push, window, layers, &pushPlanes));
    ASSERT_EQ(2u, pushPlanes.size());
    const RenderedPlane& src = pushPlanes[0];
    const RenderedPlane& edge = pushPlanes[1];
    RenderedPlane out;
    ASSERT_TRUE(renderColour(node, window, &out));
    ASSERT_EQ(src.pixels.size(), out.pixels.size());

    int masked = 0;
    int changed = 0;
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            if (pixel(edge, x, y, 0) > 0.f) {
                ++masked;
            }
            for (int c = 0; c < 3; ++c) {
                if (std::fabs(pixel(out, x, y, c) - pixel(src, x, y, c)) > 1e-4f) {
                    ++changed;
                    break;
                }
            }
        }
    }
    EXPECT_GT(masked, 100) << "the default Edge Mask Layer wrote no mask";
    EXPECT_GT(changed, 0) << "the default chain passed EdgePush's colour through unchanged";
}

// An Original whose region is offset from the Source's adds no detail past its own region: there
// the output is the Source, bit for bit, while inside it the detail changes the Source.
TEST_F(NativeEdgeDetailTest, NoDetailOutsideTheOriginalRegion)
{
    resetProject();
    NodePtr source = makeParity(false);
    NodePtr original = makeParity(true);
    NodePtr mask = makeFlat({ 1., 1., 1., 1. });
    ASSERT_TRUE(source && original && mask);
    const int originalX = 10;
    const int originalY = 8;
    setParitySourceOrigin(original, originalX, originalY);
    NodePtr node = makeEdgeDetail(source, original, mask);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(kEdgeDetailMaskSourceMaskAlpha)));

    const RectI rod = nodePixelRoD(source);
    const RectI originalRoD = nodePixelRoD(original);
    ASSERT_EQ(originalX, originalRoD.x1);
    ASSERT_EQ(originalY, originalRoD.y1);
    RenderedPlane in, out;
    ASSERT_TRUE(renderColour(source, rod, &in));
    ASSERT_TRUE(renderColour(node, rod, &out));
    ASSERT_EQ(in.pixels.size(), out.pixels.size());

    int outside = 0;
    int changedInside = 0;
    for (int y = rod.y1; y < rod.y2; ++y) {
        for (int x = rod.x1; x < rod.x2; ++x) {
            const bool inOriginal = originalRoD.contains(x, y);
            outside += inOriginal ? 0 : 1;
            for (int c = 0; c < 4; ++c) {
                const float s = pixel(in, x, y, c);
                const float o = pixel(out, x, y, c);
                if (!inOriginal) {
                    ASSERT_EQ(0, std::memcmp(&s, &o, sizeof(float))) << "(" << x << "," << y << ") channel " << c;
                } else if ((c < 3) && (s != o)) {
                    ++changedInside;
                }
            }
        }
    }
    EXPECT_GT(outside, 100);
    EXPECT_GT(changedInside, 100);
}

// Size is in pixels at the render scale: at half scale the Gaussian is the one a full-scale render
// of half the Size uses, and along x it is divided by the pixel aspect ratio.
TEST_F(NativeEdgeDetailTest, SizeFollowsTheRenderScale)
{
    EdgeDetailParams params;
    params.size = 8.;
    PassContext half;
    half.scale = RenderScale::fromMipmapLevel(1);
    const EdgeDetailGeometry scaled = EdgeDetailOp::geometry(params, half);

    EdgeDetailParams halfSize = params;
    halfSize.size = 4.;
    PassContext full;
    full.scale = RenderScale::identity;
    const EdgeDetailGeometry reference = EdgeDetailOp::geometry(halfSize, full);
    const EdgeDetailGeometry unscaled = EdgeDetailOp::geometry(params, full);

    EXPECT_GT(scaled.radiusX, 0);
    EXPECT_DOUBLE_EQ(reference.sigmaX, scaled.sigmaX);
    EXPECT_DOUBLE_EQ(reference.sigmaY, scaled.sigmaY);
    EXPECT_EQ(reference.radiusX, scaled.radiusX);
    EXPECT_EQ(reference.radiusY, scaled.radiusY);
    EXPECT_DOUBLE_EQ(2. * scaled.sigmaY, unscaled.sigmaY);
    EXPECT_LT(scaled.radiusY, unscaled.radiusY);

    PassContext wide = full;
    wide.pixelAspectRatio = 2.;
    const EdgeDetailGeometry anamorphic = EdgeDetailOp::geometry(params, wide);
    EXPECT_DOUBLE_EQ(reference.sigmaX, anamorphic.sigmaX);
    EXPECT_DOUBLE_EQ(unscaled.sigmaY, anamorphic.sigmaY);
}

// With Source Premultiplied and Premultiply Output the detail is added to the straight Source and
// the sum multiplied by its alpha: out = (source / alpha + detail) * alpha. The detail is read from
// the same Original added to an opaque black Source.
TEST_F(NativeEdgeDetailTest, PremultipliedSourceFollowsTheFormula)
{
    resetProject();
    const double alpha = 0.5;
    const double straight[3] = { 0.4, 0.6, 0.2 };
    NodePtr source = makeFlat({ straight[0] * alpha, straight[1] * alpha, straight[2] * alpha, alpha });
    NodePtr black = makeFlat({ 0., 0., 0., 1. });
    NodePtr original = makeParity(true);
    NodePtr mask = makeFlat({ 1., 1., 1., 1. });
    ASSERT_TRUE(source && black && original && mask);
    NodePtr node = makeEdgeDetail(source, original, mask);
    NodePtr detailOnly = makeEdgeDetail(black, original, mask);
    ASSERT_TRUE(node && detailOnly);
    for (const NodePtr& n : { node, detailOnly }) {
        ASSERT_TRUE(setKnobValue(n, kEdgeDetailParamMaskSource, std::string(kEdgeDetailMaskSourceMaskAlpha)));
    }
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSourcePremultiplied, { 1. }));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamPremultiplyOutput, { 1. }));

    const RectI window = nodePixelRoD(original);
    RenderedPlane out, detail;
    ASSERT_TRUE(renderColour(node, window, &out));
    ASSERT_TRUE(renderColour(detailOnly, window, &detail));

    int restored = 0;
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            for (int c = 0; c < 3; ++c) {
                const double d = pixel(detail, x, y, c);
                ASSERT_NEAR((straight[c] + d) * alpha, pixel(out, x, y, c), 1e-6) << "(" << x << "," << y << ") channel " << c;
                restored += (std::fabs(d) > 1e-4) ? 1 : 0;
            }
            ASSERT_EQ((float)alpha, pixel(out, x, y, 3)) << "(" << x << "," << y << ")";
        }
    }
    EXPECT_GT(restored, 100);
}
