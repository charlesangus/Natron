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

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/GpuWeight.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/EdgeDetail.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// Where the Original sits when its region differs from the Source's: off the format's origin, so
// that its region cuts the Source's on two sides.
const int kOriginalX = 10;
const int kOriginalY = 8;

// The Source's extra layer channel the Source Layer mask reads.
const char kSpecMaskChannel[] = "spec.G";

const char* const kMaskSources[] = { kEdgeDetailMaskSourceSourceLayer, kEdgeDetailMaskSourceMaskAlpha, kEdgeDetailMaskSourceMaskLuminance };

GpuQuery
colourQuery()
{
    GpuQuery q;
    q.time = kTime;
    q.nComps = 4;
    q.bitDepth = eImageBitDepthFloat;
    q.plane = ImageLayerDesc::getRGBAComponents();

    return q;
}

const ParityTolerance kTolerance = ParityTolerance::make(0., 1e-4);

} // namespace

class NativeEdgeDetailGpuTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeEdgeDetailGpu64x48", 1.));
        std::string error;
        const LayerRegistry::AddResultEnum added = project->addLayer(paritySourceExtraLayer(), LayerRegistryEntry::eOriginUser, &error);
        EXPECT_TRUE((added == LayerRegistry::eAddResultAdded) || (added == LayerRegistry::eAddResultUnchanged)) << error;
    }

    // A noisy parity source with its bottom-left pixel at (x, y), with the spec layer when
    // `extraLayer`.
    NodePtr makeSource(int x,
                       int y,
                       bool extraLayer)
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_TRUE(bool(source));
        if (source) {
            setParitySourceOrigin(source, x, y);
            setParitySourceNoise(source, true);
            setParitySourceExtraLayer(source, extraLayer);
        }

        return source;
    }

    // An EdgeDetail of `source`, its Original `original` and its Mask `mask` when given, its Mask
    // Layer the spec layer's green.
    NodePtr makeNode(const NodePtr& source,
                     const NodePtr& original,
                     const NodePtr& mask)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEDETAIL), PLUGIN_MAJOR_NATRON_EDGEDETAIL);

        EXPECT_TRUE(bool(node));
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
        setMaskChannel(node, kSpecMaskChannel);

        return node;
    }

    static void setMaskChannel(const NodePtr& node,
                               const std::string& channel)
    {
        KnobChannelSelect* knob = dynamic_cast<KnobChannelSelect*>(node->getEffectInstance()->getKnobByName(kEdgeDetailParamMaskLayer).get());
        ASSERT_TRUE(knob != nullptr);
        knob->set(channel);
    }

    static void setPremultiplied(const NodePtr& node,
                                 bool source,
                                 bool original,
                                 bool output)
    {
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSourcePremultiplied, { source ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamOriginalPremultiplied, { original ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamPremultiplyOutput, { output ? 1. : 0. }));
    }

    static StagedImageEffect* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<StagedImageEffect*>(node->getEffectInstance().get()) : NULL;
    }

    static RectI pixelRoD(const NodePtr& node)
    {
        EffectInstancePtr effect = node->getEffectInstance();
        RectD rod;
        EXPECT_NE(eStatusFailed, effect->getRegionOfDefinition(effect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &rod));

        return rod.toPixelEnclosing(0, 1.);
    }

    // Renders node over window on the GPU and on the CPU and expects the two within kTolerance,
    // and the node on the device when `onDevice`; an identity node never renders.
    void expectParity(const std::vector<NodePtr>& graph,
                      const NodePtr& node,
                      const RectI& window,
                      const std::string& name,
                      bool onDevice = true)
    {
        const EndToEndResult result = renderEndToEnd(graph, node, window, kTime);
        if (result.skipped) {
            return;
        }
        EXPECT_TRUE(result.ok) << name << ": " << result.error;
        if (!result.ok) {
            return;
        }
        if (onDevice) {
            EXPECT_TRUE(result.ranInRegion(node)) << name;
            EXPECT_EQ(1u, result.gpuTasksPerNode.count(node->getScriptName_mt_safe())) << name << ": the region fell back to the CPU";
        }

        EXPECT_EQ(result.cpu.size(), result.gpu.size()) << name;
        EXPECT_EQ((std::size_t)window.area() * 4, result.gpu.size()) << name;
        if (result.cpu.size() != result.gpu.size()) {
            return;
        }
        const ImageDiff diff = compareImages(result.cpu, result.gpu, kTolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        if (diff.mismatches) {
            ADD_FAILURE() << name << ": " << describeGpuMismatch(result, std::vector<float>(), kTolerance);
        }
    }
};

// Every Mask Source renders the colour planes on the GPU; a Gaussian wider than the GPU blur's
// radius and any other plane render on the CPU.
TEST_F(NativeEdgeDetailGpuTest, EligibilityFollowsTheSizeAndThePlane)
{
#ifdef NATRON_HAVE_GPU
    const bool supported = true;
#else
    const bool supported = false;
#endif
    NodePtr source = makeSource(0, 0, true);
    NodePtr original = makeSource(0, 0, false);
    NodePtr mask = makeSource(4, 2, false);
    NodePtr node = makeNode(source, original, mask);
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    for (const char* option : kMaskSources) {
        ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(option)));
        for (double size : { 0., 2., 40. }) {
            ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamSize, { size }));
            EXPECT_EQ(supported, effect->canRenderOnGpu(colourQuery())) << option << ", size " << size;
        }
        ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamSize, { 2000. }));
        EXPECT_FALSE(effect->canRenderOnGpu(colourQuery())) << option << ", a Gaussian past the GPU blur's radius";
        ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamSize, { 2. }));
    }

    GpuQuery spec = colourQuery();
    spec.plane = paritySourceExtraLayer();
    spec.nComps = 3;
    EXPECT_FALSE(effect->canRenderOnGpu(spec)) << "the spec plane";
}

// The node weighs as a filter whose size is the Gaussian's radius.
TEST_F(NativeEdgeDetailGpuTest, GpuWeightGrowsWithTheSize)
{
    NodePtr source = makeSource(0, 0, true);
    NodePtr original = makeSource(0, 0, false);
    NodePtr node = makeNode(source, original, NodePtr());
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    const GpuWeight small = effect->gpuWeight(kTime, ViewIdx(0), 0);
    EXPECT_EQ(GpuWeight::Class::Filter, small.weightClass);
    ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamSize, { 60. }));
    const GpuWeight large = effect->gpuWeight(kTime, ViewIdx(0), 0);
    EXPECT_EQ(GpuWeight::Class::Filter, large.weightClass);
    EXPECT_GT(large.weight, small.weight);
    EXPECT_LE(large.weight, kGpuFilterWeightCap);
}

// Each Mask Source with every premultiplication option, then other Amounts and Sizes.
TEST_F(NativeEdgeDetailGpuTest, MatchesTheCpuForEveryMaskSource)
{
    NodePtr source = makeSource(0, 0, true);
    NodePtr original = makeSource(0, 0, false);
    NodePtr mask = makeSource(4, 2, false);
    NodePtr node = makeNode(source, original, mask);
    ASSERT_TRUE(bool(node));
    const RectI rod = pixelRoD(node);
    const std::vector<NodePtr> graph = { source, original, mask, node };

    for (const char* option : kMaskSources) {
        ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(option)));
        for (int bits = 0; bits < 8; ++bits) {
            const bool sourcePremultiplied = (bits & 1) != 0;
            const bool originalPremultiplied = (bits & 2) != 0;
            const bool premultiplyOutput = (bits & 4) != 0;
            setPremultiplied(node, sourcePremultiplied, originalPremultiplied, premultiplyOutput);
            const std::string name = std::string(option) + (sourcePremultiplied ? ", source premultiplied" : "") + (originalPremultiplied ? ", original premultiplied" : "") + (premultiplyOutput ? ", premultiply output" : "");
            expectParity(graph, node, rod, name);
        }
    }

    setPremultiplied(node, true, true, true);
    for (const char* option : kMaskSources) {
        ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(option)));
        for (double amount : { 0.5, 2.5 }) {
            for (double size : { 0.3, 6., 25. }) {
                ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamAmount, { amount }));
                ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamSize, { size }));
                const std::string name = std::string(option) + ", amount " + std::to_string(amount) + ", size " + std::to_string(size);
                expectParity(graph, node, rod, name);
            }
        }
    }
}

// An Original whose region cuts the Source's: no detail past it, and its own edge repeated by the
// Gaussian, as on the CPU, for every Mask Source.
TEST_F(NativeEdgeDetailGpuTest, OriginalRegionBoundsTheDetail)
{
    NodePtr source = makeSource(0, 0, true);
    NodePtr original = makeSource(kOriginalX, kOriginalY, false);
    NodePtr mask = makeSource(4, 2, false);
    NodePtr node = makeNode(source, original, mask);
    ASSERT_TRUE(bool(node));
    const RectI rod = pixelRoD(source);
    const std::vector<NodePtr> graph = { source, original, mask, node };

    for (const char* option : kMaskSources) {
        ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(option)));
        for (double size : { 2., 12. }) {
            ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamSize, { size }));
            expectParity(graph, node, rod, std::string(option) + ", size " + std::to_string(size));
        }
    }
}

// Windows inside the region, against its edges and the Original's, one pixel wide or tall among
// them, match the CPU for every Mask Source.
TEST_F(NativeEdgeDetailGpuTest, SubWindowMatchesTheCpu)
{
    NodePtr source = makeSource(0, 0, true);
    NodePtr original = makeSource(kOriginalX, kOriginalY, false);
    NodePtr mask = makeSource(4, 2, false);
    NodePtr node = makeNode(source, original, mask);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamSize, { 6. }));
    const RectI rod = pixelRoD(source);
    const std::vector<NodePtr> graph = { source, original, mask, node };

    const std::vector<RectI> windows = { RectI(rod.x1 + 3, rod.y1 + 5, rod.x1 + 41, rod.y1 + 30), RectI(rod.x1, rod.y1, rod.x1 + 9, rod.y2),
                                         RectI(rod.x1, rod.y1 + 20, rod.x2, rod.y1 + 21), RectI(rod.x1 + 37, rod.y1, rod.x1 + 38, rod.y2),
                                         RectI(kOriginalX - 2, kOriginalY - 2, kOriginalX + 5, kOriginalY + 5) };
    for (const char* option : kMaskSources) {
        ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(option)));
        for (const RectI& window : windows) {
            const std::string name = std::string(option) + ", window " + std::to_string(window.x1) + ',' + std::to_string(window.y1) + ' ' + std::to_string(window.x2) + ',' + std::to_string(window.y2);
            expectParity(graph, node, window, name);
        }
    }
}

// A Mask Layer in the Source's colour plane, the plane rendered, reads the mask from it on the GPU
// as on the CPU.
TEST_F(NativeEdgeDetailGpuTest, MaskLayerInTheRenderedPlaneMatchesTheCpu)
{
    NodePtr source = makeSource(0, 0, false);
    NodePtr original = makeSource(0, 0, false);
    NodePtr node = makeNode(source, original, NodePtr());
    ASSERT_TRUE(bool(node));
    setMaskChannel(node, "rgba.A");
    setPremultiplied(node, true, false, true);

    expectParity({ source, original, node }, node, pixelRoD(node), "mask from rgba.A");
}

// The cases that restore nothing pass the Source through alike on the GPU and on the CPU: Amount
// 0, the Original disconnected, the Mask disconnected under Mask Alpha and Mask Luminance, and the
// Mask Layer missing from the Source.
TEST_F(NativeEdgeDetailGpuTest, IdentityCasesMatchTheCpu)
{
    NodePtr source = makeSource(0, 0, true);
    NodePtr original = makeSource(0, 0, false);
    NodePtr mask = makeSource(4, 2, false);
    NodePtr node = makeNode(source, original, mask);
    ASSERT_TRUE(bool(node));
    const RectI rod = pixelRoD(node);
    setPremultiplied(node, true, true, true);

    ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamAmount, { 0. }));
    expectParity({ source, original, mask, node }, node, rod, "amount 0", false);
    ASSERT_TRUE(setKnobValues(node, kEdgeDetailParamAmount, { 1. }));

    disconnectNodes(original, node, true);
    expectParity({ source, mask, node }, node, rod, "the Original disconnected", false);
    connectNodes(original, node, kEdgeDetailInputOriginal, true);

    disconnectNodes(mask, node, true);
    for (const char* option : { kEdgeDetailMaskSourceMaskAlpha, kEdgeDetailMaskSourceMaskLuminance }) {
        ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(option)));
        expectParity({ source, original, node }, node, rod, std::string(option) + ", the Mask disconnected", false);
    }

    ASSERT_TRUE(setKnobValue(node, kEdgeDetailParamMaskSource, std::string(kEdgeDetailMaskSourceSourceLayer)));
    setParitySourceExtraLayer(source, false);
    expectParity({ source, original, node }, node, rod, "the Mask Layer missing", false);
}
