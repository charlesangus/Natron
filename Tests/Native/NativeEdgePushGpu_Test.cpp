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
#include <cstdint>
#include <cstdio>
#include <list>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "EdgePushReference.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Channel/Shuffle.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// Where the source sits: off the project format's origin, so that Source RoD And Format fills past
// it on two sides and the format past it on the other two.
const int kSourceX = 10;
const int kSourceY = 8;

// The fill extent, which is the output's region, under Source RoD and under Source RoD And Format.
const RectI kSourceExtent(kSourceX, kSourceY, kSourceX + kParitySourceWidth, kSourceY + kParitySourceHeight);
const RectI kFormatExtent(0, 0, kSourceX + kParitySourceWidth, kSourceY + kParitySourceHeight);

const char kEdgeMaskLayerID[] = "edge";
const char kWideEdgeMaskLayerID[] = "edge4";

ImageLayerDesc
edgeMaskDesc()
{
    return ImageLayerDesc(kEdgeMaskLayerID, std::vector<std::string>(1, "mask"));
}

ImageLayerDesc
wideEdgeMaskDesc()
{
    return ImageLayerDesc(kWideEdgeMaskLayerID, std::vector<std::string>({ "m0", "m1", "m2", "m3" }));
}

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

class NativeEdgePushGpuTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeEdgePushGpu64x48", 1.));
    }

    // A parity source with its bottom-left pixel at (x, y), its colour noise when `noise`.
    NodePtr makeSource(int x,
                       int y,
                       bool noise)
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_TRUE(bool(source));
        if (source) {
            setParitySourceOrigin(source, x, y);
            setParitySourceNoise(source, noise);
        }

        return source;
    }

    // An EdgePush of `source`, its Matte `matte` when there is one.
    NodePtr makeNode(const NodePtr& source,
                     const NodePtr& matte,
                     bool keepDefaultEdgeMask = false)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEPUSH), PLUGIN_MAJOR_NATRON_EDGEPUSH);

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        if (!keepDefaultEdgeMask) {
            // As the frame's root the node renders every plane it produces, and the default edge.mask
            // would add a plane these colour cases do not compare.
            KnobLayerSelectPtr knob = std::dynamic_pointer_cast<KnobLayerSelect>(node->getEffectInstance()->getKnobByName(kEdgeFillParamEdgeMaskLayer));
            EXPECT_TRUE(knob != nullptr);
            if (knob) {
                knob->setLayer(std::string());
            }
        }
        if (source) {
            connectNodes(source, node, 0, true);
        }
        if (matte) {
            connectNodes(matte, node, kEdgePushInputMatte, true);
        }

        return node;
    }

    static StagedImageEffect* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<StagedImageEffect*>(node->getEffectInstance().get()) : NULL;
    }

    void addMaskLayer(const ImageLayerDesc& desc = edgeMaskDesc())
    {
        std::string error;

        const LayerRegistry::AddResultEnum added = getApp()->getProject()->addLayer(desc, LayerRegistryEntry::eOriginUser, &error);
        ASSERT_TRUE((added == LayerRegistry::eAddResultAdded) || (added == LayerRegistry::eAddResultUnchanged)) << error;
    }

    void setMaskLayer(const NodePtr& node,
                      const std::string& layerID)
    {
        KnobLayerSelectPtr knob = std::dynamic_pointer_cast<KnobLayerSelect>(node->getEffectInstance()->getKnobByName(kEdgeFillParamEdgeMaskLayer));
        ASSERT_TRUE(knob != nullptr);
        knob->setLayer(layerID);
    }

    // Renders node over window on the GPU and on the CPU, expects the node on the device and the
    // two within kTolerance, and returns the GPU frame, empty when there is no GPU.
    std::vector<float> expectParity(const std::vector<NodePtr>& graph,
                                    const NodePtr& node,
                                    const RectI& window,
                                    const std::string& name,
                                    const ParityTolerance& tolerance = kTolerance)
    {
        const EndToEndResult result = renderEndToEnd(graph, node, window, kTime);
        if (result.skipped) {
            std::printf("[  SKIPPED ] %s: no GPU device, the GPU frame was not compared\n", name.c_str());

            return std::vector<float>();
        }
        EXPECT_TRUE(result.ok) << name << ": " << result.error;
        if (!result.ok) {
            return std::vector<float>();
        }
        EXPECT_TRUE(result.ranInRegion(node)) << name;
        EXPECT_EQ(1u, result.gpuTasksPerNode.count(node->getScriptName_mt_safe())) << name << ": the region fell back to the CPU";

        EXPECT_EQ(result.cpu.size(), result.gpu.size()) << name;
        EXPECT_EQ((std::size_t)window.area() * 4, result.gpu.size()) << name;
        if (result.cpu.size() != result.gpu.size()) {
            return std::vector<float>();
        }
        const ImageDiff diff = compareImages(result.cpu, result.gpu, tolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        if (diff.mismatches) {
            ADD_FAILURE() << name << ": " << describeGpuMismatch(result, std::vector<float>(), tolerance);
        }

        return result.gpu;
    }

    // A Shuffle on the CPU writing node's edge mask to red and, with colour, node's red, green and
    // alpha to green, blue and alpha, else zero. Only the graph's nodes are offered the GPU, so the
    // planes node renders there are the ones this reads; without colour, the mask's plane alone.
    NodePtr makeMaskReader(const NodePtr& node,
                           bool colour)
    {
        NodePtr shuffle = createNode(QString::fromUtf8(PLUGINID_NATRON_SHUFFLE));

        EXPECT_TRUE(bool(shuffle));
        if (!shuffle) {
            return NodePtr();
        }
        connectNodes(node, shuffle, Shuffle::eInputMain, true);
        const char* knobs[] = { kShuffleParamIn1, kShuffleParamIn2, kShuffleParamOut1, kShuffleParamOut2 };
        const std::string layers[] = { colour ? std::string(kNatronColorViewRGBA) : std::string(kEdgeMaskLayerID), colour ? std::string(kEdgeMaskLayerID) : std::string(), kNatronColorViewRGBA, std::string() };
        for (int i = 0; i < 4; ++i) {
            KnobLayerSelectPtr knob = std::dynamic_pointer_cast<KnobLayerSelect>(shuffle->getKnobByName(knobs[i]));
            EXPECT_TRUE(bool(knob)) << knobs[i];
            if (!knob) {
                return NodePtr();
            }
            knob->setLayer(layers[i]);
        }
        KnobShuffleMapPtr mapping = std::dynamic_pointer_cast<KnobShuffleMap>(shuffle->getKnobByName(kShuffleParamMapping));
        EXPECT_TRUE(bool(mapping));
        if (!mapping) {
            return NodePtr();
        }
        mapping->setSource(1, 0, colour ? ShuffleSource::makeInput(2, 0) : ShuffleSource::makeInput(1, 0));
        mapping->setSource(1, 1, colour ? ShuffleSource::makeInput(1, 0) : ShuffleSource::makeZero());
        mapping->setSource(1, 2, colour ? ShuffleSource::makeInput(1, 1) : ShuffleSource::makeZero());
        mapping->setSource(1, 3, colour ? ShuffleSource::makeInput(1, 3) : ShuffleSource::makeZero());

        return shuffle;
    }

    // A Shuffle on the CPU writing the first nChannels channels of node's layerID to red, green,
    // blue and alpha, zero past them; node is asked for that plane alone.
    NodePtr makeLayerReader(const NodePtr& node,
                            const std::string& layerID,
                            int nChannels)
    {
        NodePtr shuffle = createNode(QString::fromUtf8(PLUGINID_NATRON_SHUFFLE));

        EXPECT_TRUE(bool(shuffle));
        if (!shuffle) {
            return NodePtr();
        }
        connectNodes(node, shuffle, Shuffle::eInputMain, true);
        const char* knobs[] = { kShuffleParamIn1, kShuffleParamIn2, kShuffleParamOut1, kShuffleParamOut2 };
        const std::string layers[] = { layerID, std::string(), kNatronColorViewRGBA, std::string() };
        for (int i = 0; i < 4; ++i) {
            KnobLayerSelectPtr knob = std::dynamic_pointer_cast<KnobLayerSelect>(shuffle->getKnobByName(knobs[i]));
            EXPECT_TRUE(bool(knob)) << knobs[i];
            if (!knob) {
                return NodePtr();
            }
            knob->setLayer(layers[i]);
        }
        KnobShuffleMapPtr mapping = std::dynamic_pointer_cast<KnobShuffleMap>(shuffle->getKnobByName(kShuffleParamMapping));
        EXPECT_TRUE(bool(mapping));
        if (!mapping) {
            return NodePtr();
        }
        for (int c = 0; c < 4; ++c) {
            mapping->setSource(1, c, (c < nChannels) ? ShuffleSource::makeInput(1, c) : ShuffleSource::makeZero());
        }

        return shuffle;
    }

    // Renders reader over window with only graph offered the GPU, expects node to have rendered
    // there and the two frames within kTolerance, and returns the GPU frame, empty when there is
    // no GPU or the frame failed.
    std::vector<float> expectMaskParity(const std::vector<NodePtr>& graph,
                                        const NodePtr& node,
                                        const NodePtr& reader,
                                        const RectI& window,
                                        const std::string& name)
    {
        const EndToEndResult result = renderEndToEnd(graph, reader, window, kTime);
        if (result.skipped) {
            std::printf("[  SKIPPED ] %s: no GPU device, the GPU frame was not compared\n", name.c_str());

            return std::vector<float>();
        }
        EXPECT_TRUE(result.ok) << name << ": " << result.error;
        if (!result.ok) {
            return std::vector<float>();
        }
        EXPECT_TRUE(result.ranInRegion(node)) << name;
        const std::map<std::string, int>::const_iterator runs = result.gpuTasksPerNode.find(node->getScriptName_mt_safe());
        EXPECT_TRUE((runs != result.gpuTasksPerNode.end()) && (runs->second > 0)) << name << ": the node fell back to the CPU";
        EXPECT_EQ(result.cpu.size(), result.gpu.size()) << name;
        EXPECT_EQ((std::size_t)window.area() * 4, result.gpu.size()) << name;
        if (result.cpu.size() != result.gpu.size()) {
            return std::vector<float>();
        }
        const ImageDiff diff = compareImages(result.cpu, result.gpu, kTolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        if (diff.mismatches) {
            ADD_FAILURE() << name << ": " << describeGpuMismatch(result, std::vector<float>(), kTolerance);
        }

        return result.gpu;
    }

    // Leaves the channels of processed (bits R, G, B, A) to the node, the rest to the source.
    void setProcessedChannels(const NodePtr& node,
                              unsigned processed)
    {
        KnobChannelSetPtr channelSet = std::dynamic_pointer_cast<KnobChannelSet>(node->getKnobByName(kNodeParamChannelSet));
        ASSERT_TRUE(bool(channelSet));
        std::vector<ChannelSetRow> rows = channelSet->getRows();
        ASSERT_FALSE(rows.empty());
        ASSERT_EQ(ChannelSetRow::eModeLayer, rows[0].mode);
        rows[0].channels.clear();
        const char* const names[4] = { "R", "G", "B", "A" };
        for (int c = 0; c < 4; ++c) {
            if ((processed >> c) & 1u) {
                rows[0].channels.push_back(names[c]);
            }
        }
        channelSet->setRows(rows);
    }
};

// Every setting renders on the GPU, but for an erosion beyond the GPU's radius, of either sign.
// The edge mask's plane renders there while the Edge Mask Layer names it, as it does by default,
// read from the source's and the Matte's colour layers.
TEST_F(NativeEdgePushGpuTest, EligibilityFollowsTheErosionAndThePlane)
{
#ifdef NATRON_HAVE_GPU
    const bool supported = true;
#else
    const bool supported = false;
#endif
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, false);
    NodePtr matte = makeSource(0, 0, true);
    NodePtr node = makeNode(source, matte, true);
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    for (const char* extent : { kEdgeFillExtentSourceRoD, kEdgeFillExtentSourceRoDAndFormat }) {
        ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(extent)));
        for (const char* option : { kEdgeFillMatteNone, kEdgeFillMatteSourceAlpha, kEdgeFillMatteSourceInvertedAlpha, kEdgeFillMatteLuminance,
                                    kEdgeFillMatteInvertedLuminance, kEdgeFillMatteAlpha, kEdgeFillMatteInvertedAlpha }) {
            ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(option)));
            for (double erode : { 0., 3.5, -3.5, 255., -255. }) {
                ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { erode }));
                EXPECT_EQ(supported, effect->canRenderOnGpu(colourQuery())) << extent << ", " << option << ", erode " << erode;
            }
            for (double erode : { 300., -300. }) {
                ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { erode }));
                EXPECT_FALSE(effect->canRenderOnGpu(colourQuery())) << extent << ", " << option << ", erode " << erode;
            }
        }
    }

    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 0. }));
    GpuQuery mask = colourQuery();
    mask.plane = edgeMaskDesc();
    mask.nComps = 1;
    EXPECT_EQ(supported, effect->canRenderOnGpu(mask)) << "the edge mask's plane, named by the default Edge Mask Layer";
    setMaskLayer(node, std::string());
    EXPECT_FALSE(effect->canRenderOnGpu(mask)) << "a plane the Edge Mask Layer does not name";
    EXPECT_EQ(supported, effect->canRenderOnGpu(colourQuery())) << "the colour planes with no edge mask layer";
    setMaskLayer(node, kEdgeMaskLayerID);
    EXPECT_EQ(supported, effect->canRenderOnGpu(colourQuery())) << "the colour planes with an edge mask layer";
    EXPECT_EQ(supported, effect->canRenderOnGpu(mask)) << "the edge mask's plane";

    ImageLayerDesc layer;
    ASSERT_TRUE(effect->getGpuInputLayer(0, edgeMaskDesc(), kTime, ViewIdx(0), &layer));
    EXPECT_TRUE(layer.isColorLayer()) << "the source, for the edge mask's plane: " << layer.getLayerID();
    EXPECT_EQ(4, layer.getNumComponents());
    ASSERT_TRUE(effect->getGpuInputLayer(kEdgePushInputMatte, edgeMaskDesc(), kTime, ViewIdx(0), &layer));
    EXPECT_TRUE(layer.isColorLayer()) << "the Matte, for the edge mask's plane: " << layer.getLayerID();
    ASSERT_TRUE(effect->getGpuInputLayer(kEdgePushInputMatte, ImageLayerDesc::getRGBAComponents(), kTime, ViewIdx(0), &layer));
    EXPECT_TRUE(layer.isColorLayer()) << "the Matte, for the colour planes: " << layer.getLayerID();

    for (double erode : { 300., -300. }) {
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { erode }));
        EXPECT_FALSE(effect->canRenderOnGpu(mask)) << "the edge mask's plane, erode " << erode;
    }
}

// Each fill buffer holds EdgePushFill::kGpuBufferFloats floats a pixel of the whole fill extent;
// an extent whose buffers the device cannot bind renders on the CPU.
TEST_F(NativeEdgePushGpuTest, ExtentPastTheScratchLimitRendersOnTheCpu)
{
#ifdef NATRON_HAVE_GPU
    const bool supported = true;
#else
    const bool supported = false;
#endif
    NodePtr source = makeSource(kSourceX, kSourceY, false);
    NodePtr node = makeNode(source, NodePtr());
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    GpuQuery query = colourQuery();
    query.maxScratchBytes = (uint64_t)kSourceExtent.area() * EdgePushFill::kGpuBufferFloats * sizeof(float);
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoD)));
    EXPECT_EQ(supported, effect->canRenderOnGpu(query)) << "the source's extent fits";
    query.maxScratchBytes -= sizeof(float);
    EXPECT_FALSE(effect->canRenderOnGpu(query)) << "the source's extent, one float short";
    query.maxScratchBytes = (uint64_t)kSourceExtent.area() * EdgePushFill::kGpuBufferFloats * sizeof(float);
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    EXPECT_FALSE(effect->canRenderOnGpu(query)) << "the extent joined by the format";
    query.maxScratchBytes = UINT64_MAX;
    EXPECT_EQ(supported, effect->canRenderOnGpu(query)) << "the extent joined by the format, no limit";
}

// The Matte is read in the layer the CPU reads it in, over the whole fill extent whatever the
// window.
TEST_F(NativeEdgePushGpuTest, MatteIsReadOverTheWholeExtent)
{
    NodePtr source = makeSource(kSourceX, kSourceY, false);
    NodePtr matte = makeSource(0, 0, true);
    NodePtr node = makeNode(source, matte);
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteLuminance)));

    const RectI rect(20, 12, 31, 27);
    const RectI matteRoI = effect->getGpuInputRoI(kEdgePushInputMatte, kTime, ViewIdx(0), rect, RenderScale::identity);
    EXPECT_TRUE(matteRoI.contains(kFormatExtent));
    const RectI sourceRoI = effect->getGpuInputRoI(0, kTime, ViewIdx(0), rect, RenderScale::identity);
    EXPECT_TRUE(sourceRoI.contains(kFormatExtent));
}

// Both fill extents and every Matte option, a straight and a premultiplied source and output.
TEST_F(NativeEdgePushGpuTest, MatchesTheCpuForEveryMatteAndExtent)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr matte = makeSource(4, 2, true);
    NodePtr node = makeNode(source, matte);
    ASSERT_TRUE(bool(node));

    for (const char* extent : { kEdgeFillExtentSourceRoD, kEdgeFillExtentSourceRoDAndFormat }) {
        ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(extent)));
        const RectI window = (std::string(extent) == kEdgeFillExtentSourceRoD) ? kSourceExtent : kFormatExtent;
        for (const char* option : { kEdgeFillMatteNone, kEdgeFillMatteSourceAlpha, kEdgeFillMatteSourceInvertedAlpha, kEdgeFillMatteLuminance,
                                    kEdgeFillMatteInvertedLuminance, kEdgeFillMatteAlpha, kEdgeFillMatteInvertedAlpha }) {
            ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(option)));
            for (bool premultiplied : { false, true }) {
                ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSourcePremultiplied, { premultiplied ? 1. : 0. }));
                ASSERT_TRUE(setKnobValues(node, kEdgeFillParamPremultiplyOutput, { premultiplied ? 1. : 0. }));
                const std::string name = std::string(extent) + ", " + option + (premultiplied ? ", premultiplied" : ", straight");
                (void)expectParity({ source, matte, node }, node, window, name);
            }
        }
    }
}

// Erosion either way, by a fraction of a pixel too, with and without softness, and a threshold
// inside the alpha ramp.
TEST_F(NativeEdgePushGpuTest, MatchesTheCpuWithErosionAndSoftness)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamThreshold, { 0.4 }));

    for (double erode : { 0., 2., 1.5, -2., -1.5 }) {
        for (double softness : { 0., 0.3 }) {
            ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { erode }));
            ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { softness }));
            const std::string name = "erode " + std::to_string(erode) + ", softness " + std::to_string(softness);
            (void)expectParity({ source, node }, node, kFormatExtent, name);
        }
    }
}

// A fill extent 8192 pixels wide, so that a row's running totals are long: with a wide spread the
// blur reads windows of thousands of pixels from them, and a total that dropped precision would
// show well above the tolerance whatever the driver. The extent is the 64 x 48 source joined by an
// 8192 x 4 format, 8192 x 48, the shortest the parity source allows.
TEST_F(NativeEdgePushGpuTest, WideExtentKeepsTheRunningTotalsPrecise)
{
    class Spread {
    public:
        Spread()
            : _previous(EdgePushFill::seamSpread())
        {
            EdgePushFill::setSeamSpread(1.f);
        }

        ~Spread() { EdgePushFill::setSeamSpread(_previous); }

    private:
        float _previous;
    };

    const int wide = 8192;
    getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, wide, 4, "nativeEdgePushGpu8192x4", 1.));
    NodePtr source = makeSource(0, 0, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));

    const Spread spread;
    const RectI window(0, 0, wide, kParitySourceHeight);
    (void)expectParity({ source, node }, node, window, "8192 wide", ParityTolerance::make(1e-6, 1e-5));
}

// A window inside the extent gives the same pixels as the whole frame, the fill being the whole
// extent's.
TEST_F(NativeEdgePushGpuTest, TileMatchesTheWholeFrame)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 0.2 }));

    const std::vector<float> whole = expectParity({ source, node }, node, kFormatExtent, "whole frame");
    if (whole.empty()) {
        return;
    }
    const RectI tile(3, 5, 41, 30);
    const std::vector<float> got = expectParity({ source, node }, node, tile, "tile");
    ASSERT_EQ((std::size_t)tile.area() * 4, got.size());

    std::vector<float> crop;
    crop.reserve(got.size());
    for (int y = tile.y1; y < tile.y2; ++y) {
        for (int x = tile.x1; x < tile.x2; ++x) {
            const std::size_t at = ((std::size_t)(y - kFormatExtent.y1) * kFormatExtent.width() + (std::size_t)(x - kFormatExtent.x1)) * 4;
            for (int c = 0; c < 4; ++c) {
                crop.push_back(whole[at + c]);
            }
        }
    }
    const ImageDiff diff = compareImages(crop, got, ParityTolerance::exact());
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}

// With an edge mask layer, a consumer that asks for colour only still gets it from the GPU, the
// node as the frame's root being asked for the mask plane too: the engine places a node's planes
// together.
TEST_F(NativeEdgePushGpuTest, MatchesTheCpuWithAnEdgeMaskLayer)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(bool(grade));
    connectNodes(node, grade, 0, true);
    ASSERT_TRUE(setKnobValues(grade, "multiply", std::vector<double>(4, 1.5)));

    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ source, node, grade }), grade, kFormatExtent, kTime);
    if (result.skipped) {
        std::printf("[  SKIPPED ] edge mask layer: no GPU device, the GPU frame was not compared\n");

        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.ranInRegion(node));
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(node->getScriptName_mt_safe())) << "the region fell back to the CPU";
    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    EXPECT_EQ((std::size_t)kFormatExtent.area() * 4, result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, kTolerance);
    EXPECT_GT(diff.compared, 0u);
    if (diff.mismatches) {
        ADD_FAILURE() << describeGpuMismatch(result, std::vector<float>(), kTolerance);
    }
}

// The scene of the CPU brute-force test, a Radial matte read as alpha over a checker, with no seam
// blur: every pixel, on the CPU and on the GPU, is the source's colour at the nearest seed, as the
// brute-force reference has it.
TEST_F(NativeEdgePushGpuTest, MatteAlphaMatchesBruteForceNearestSeed)
{
    getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, EdgePushReference::kWidth, EdgePushReference::kHeight, "nativeEdgePushGpu96x64", 1.));
    const EdgePushReference::Scene scene = EdgePushReference::makeMatteAlphaScene(
        [this](const char* id, int major) { return createNode(QString::fromUtf8(id), major); },
        [this](const NodePtr& from, const NodePtr& to, int input) { connectNodes(from, to, input, true); });
    ASSERT_TRUE(bool(scene.source) && bool(scene.matte));
    NodePtr node = makeNode(scene.source, scene.matte);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)));

    EdgePushReference::NoSeamBlur noBlur;
    const RectI extent = EdgePushReference::nodeExtent(node, scene.source, kTime);
    std::vector<RenderedPlane> planes;
    std::string error;
    const std::list<ImageLayerDesc> rgba(1, ImageLayerDesc::getRGBAComponents());
    ASSERT_TRUE(renderNodePlanesDirect(scene.source, kTime, ViewIdx(0), 0, extent, rgba, &planes, &error)) << error;
    const std::vector<float> source = planes[0].pixels;
    ASSERT_TRUE(renderNodePlanesDirect(scene.matte, kTime, ViewIdx(0), 0, extent, rgba, &planes, &error)) << error;
    const std::vector<float> matte = planes[0].pixels;
    std::vector<float> expected;
    EdgePushReference::brute(extent, source, matte, &expected);

    std::vector<NodePtr> graph = scene.nodes;
    graph.push_back(node);
    const EndToEndResult result = renderEndToEnd(graph, node, extent, kTime);
    if (result.skipped) {
        std::printf("[  SKIPPED ] brute-force nearest seed: no GPU device, the GPU frame was not compared\n");

        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(node->getScriptName_mt_safe())) << "the region fell back to the CPU";
    ASSERT_EQ(expected.size(), result.gpu.size());
    ASSERT_EQ(expected.size(), result.cpu.size());
    const EdgePushReference::Comparison gpu = EdgePushReference::compare(extent, expected, result.gpu);
    const EdgePushReference::Comparison cpu = EdgePushReference::compare(extent, expected, result.cpu);
    for (const std::string& message : gpu.firstMismatches) {
        ADD_FAILURE() << "gpu " << message;
    }
    for (const std::string& message : cpu.firstMismatches) {
        ADD_FAILURE() << "cpu " << message;
    }
    EXPECT_EQ((std::size_t)extent.area(), gpu.compared);
    EXPECT_EQ((std::size_t)0, gpu.mismatches);
    EXPECT_EQ((std::size_t)0, cpu.mismatches);
}

// The edge mask's plane renders on the GPU beside the colour planes, for every Matte option and
// both fill extents, as the CPU renders it: a consumer downstream reads that plane.
TEST_F(NativeEdgePushGpuTest, MaskPlaneMatchesTheCpu)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr matte = makeSource(4, 2, true);
    NodePtr node = makeNode(source, matte);
    ASSERT_TRUE(bool(node));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr reader = makeMaskReader(node, true);
    ASSERT_TRUE(bool(reader));
    // Asked for the mask alone, the node's only GPU task is the mask's.
    NodePtr maskReader = makeMaskReader(node, false);
    ASSERT_TRUE(bool(maskReader));

    for (const char* extent : { kEdgeFillExtentSourceRoD, kEdgeFillExtentSourceRoDAndFormat }) {
        ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(extent)));
        const RectI window = (std::string(extent) == kEdgeFillExtentSourceRoD) ? kSourceExtent : kFormatExtent;
        for (const char* option : { kEdgeFillMatteNone, kEdgeFillMatteSourceAlpha, kEdgeFillMatteSourceInvertedAlpha, kEdgeFillMatteLuminance,
                                    kEdgeFillMatteInvertedLuminance, kEdgeFillMatteAlpha, kEdgeFillMatteInvertedAlpha }) {
            ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(option)));
            const std::string name = std::string(extent) + ", " + option;
            const std::vector<float> alone = expectMaskParity(std::vector<NodePtr>({ source, matte, node }), node, maskReader, window, name + ", mask alone");
            const std::vector<float> gpu = expectMaskParity(std::vector<NodePtr>({ source, matte, node }), node, reader, window, name);
            if (!alone.empty() && (alone.size() == gpu.size())) {
                std::size_t differ = 0;
                for (std::size_t i = 0; i < gpu.size(); i += 4) {
                    differ += (alone[i] != gpu[i]) ? 1 : 0;
                }
                EXPECT_EQ(0u, differ) << name << ": the mask alone differs from the mask beside colour";
            }
            if (gpu.empty()) {
                if (HasFailure()) {
                    return;
                }
                continue;
            }
            if (std::string(option) == kEdgeFillMatteNone) {
                // Every pixel is solid with no matte, so the edge mask, alpha * (1 - weight), is 0.
                // Only red carries the mask; the reader's other channels are the node's colour.
                std::size_t lit = 0;
                for (std::size_t i = 0; i < gpu.size(); i += 4) {
                    lit += (gpu[i] != 0.f) ? 1 : 0;
                }
                EXPECT_EQ(0u, lit) << name << ": the mask is not black";
                continue;
            }
            bool anyEdge = false;
            for (std::size_t i = 0; i < gpu.size(); i += 4) {
                anyEdge = anyEdge || (gpu[i] > 0.f);
            }
            EXPECT_TRUE(anyEdge) << name << ": the mask is black";
        }
    }
}

// The edge mask ignores the processed channels, on the GPU as on the CPU, while the colour planes
// pass the unprocessed channels through.
TEST_F(NativeEdgePushGpuTest, MaskPlaneWithFewerProcessedChannels)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr reader = makeMaskReader(node, true);
    ASSERT_TRUE(bool(reader));

    for (unsigned processed : { 0x3u, 0x7u, 0x8u }) {
        ASSERT_NO_FATAL_FAILURE(setProcessedChannels(node, processed));
        const std::string name = "processed " + std::to_string(processed);
        const std::vector<float> gpu = expectMaskParity(std::vector<NodePtr>({ source, node }), node, reader, kFormatExtent, name);
        if (gpu.empty()) {
            return;
        }
        bool anyEdge = false;
        for (std::size_t i = 0; i < gpu.size(); i += 4) {
            anyEdge = anyEdge || (gpu[i] > 0.f);
        }
        EXPECT_TRUE(anyEdge) << name << ": the mask is black";
    }
}

// The edge mask's plane rendered alone, and first, on the GPU reads the Matte in its colour layer:
// where the source's alpha is exactly 1, the Matte, the same picture, is solid, so the mask is
// near 0 there; a Matte read in the edge mask layer, which it lacks, would leave it at 1.
TEST_F(NativeEdgePushGpuTest, MaskAloneFirstReadsTheMatteColourOnTheGpu)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, false);
    NodePtr matte = makeSource(kSourceX, kSourceY, false);
    NodePtr node = makeNode(source, matte);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoD)));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr reader = makeMaskReader(node, false);
    ASSERT_TRUE(bool(reader));

    appPTR->clearAllCaches();
    const std::vector<float> gpu = expectMaskParity(std::vector<NodePtr>({ source, matte, node }), node, reader, kSourceExtent, "mask alone");
    if (gpu.empty()) {
        return;
    }
    int solid = 0;
    int edge = 0;
    for (int y = kSourceExtent.y1; y < kSourceExtent.y2; ++y) {
        for (int x = kSourceExtent.x1; x < kSourceExtent.x2; ++x) {
            if (paritySourceColorValue(3, x - kSourceX, y - kSourceY, kTime) != 1.f) {
                continue;
            }
            const float mask = gpu[((std::size_t)(y - kSourceExtent.y1) * kSourceExtent.width() + (std::size_t)(x - kSourceExtent.x1)) * 4];
            if (mask < 0.5f) {
                ++solid;
            } else {
                ++edge;
            }
        }
    }
    EXPECT_GT(solid, 0) << "the Matte's solid pixels leave no mark on the mask";
    EXPECT_GT(solid, edge);
}

// A Matte of fewer components than RGBA is read in the same layer on both paths: the reader takes
// the colour planes and the edge mask's.
TEST_F(NativeEdgePushGpuTest, MatchesTheCpuWithAnRgbOrAlphaMatte)
{
    addMaskLayer();
    for (const char* components : { "rgb", "alpha" }) {
        NodePtr source = makeSource(kSourceX, kSourceY, true);
        NodePtr matte = makeSource(4, 2, true);
        ASSERT_TRUE(bool(matte));
        setParitySourceComponents(matte, components);
        NodePtr node = makeNode(source, matte);
        ASSERT_TRUE(bool(node));
        ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
        setMaskLayer(node, kEdgeMaskLayerID);
        NodePtr reader = makeMaskReader(node, true);
        ASSERT_TRUE(bool(reader));
        for (const char* option : { kEdgeFillMatteLuminance, kEdgeFillMatteAlpha, kEdgeFillMatteInvertedAlpha }) {
            ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(option)));
            const std::string name = std::string(components) + " matte, " + option;
            (void)expectMaskParity(std::vector<NodePtr>({ source, matte, node }), node, reader, kFormatExtent, name);
            if (HasFailure()) {
                return;
            }
        }
    }
}

// A window past the fill extent: the edge mask is 0 outside the extent on both paths.
TEST_F(NativeEdgePushGpuTest, MaskPlaneIsZeroOutsideTheExtent)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoD)));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr reader = makeMaskReader(node, false);
    ASSERT_TRUE(bool(reader));

    const std::vector<float> gpu = expectMaskParity(std::vector<NodePtr>({ source, node }), node, reader, kFormatExtent, "window past the extent");
    if (gpu.empty()) {
        return;
    }
    std::size_t lit = 0;
    bool anyEdge = false;
    for (int y = kFormatExtent.y1; y < kFormatExtent.y2; ++y) {
        for (int x = kFormatExtent.x1; x < kFormatExtent.x2; ++x) {
            const float mask = gpu[((std::size_t)(y - kFormatExtent.y1) * kFormatExtent.width() + (std::size_t)(x - kFormatExtent.x1)) * 4];
            if ((x >= kSourceExtent.x1) && (x < kSourceExtent.x2) && (y >= kSourceExtent.y1) && (y < kSourceExtent.y2)) {
                anyEdge = anyEdge || (mask > 0.f);
            } else {
                lit += (mask != 0.f) ? 1 : 0;
            }
        }
    }
    EXPECT_EQ(0u, lit) << "the mask outside the extent";
    EXPECT_TRUE(anyEdge) << "the mask inside the extent is black";
}

// A window of the edge mask's plane wholly outside the fill extent, recorded directly: the
// recorder writes zeros there and nothing past the window.
TEST_F(NativeEdgePushGpuTest, MaskWindowOutsideTheExtentRecordsZero)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoD)));
    setMaskLayer(node, kEdgeMaskLayerID);

    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(source, kTime, ViewIdx(0), 0, kSourceExtent, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error)) << error;
    ASSERT_FALSE(planes.empty());
    std::vector<GpuParityImage> inputs(1);
    inputs[0].bounds = kSourceExtent;
    inputs[0].nComps = 4;
    inputs[0].pixels = planes[0].pixels;
    ASSERT_EQ((std::size_t)kSourceExtent.area() * 4, inputs[0].pixels.size());

    GpuQuery query = colourQuery();
    query.plane = edgeMaskDesc();
    query.nComps = 1;
    const RectI window(kSourceExtent.x2 + 2, kSourceExtent.y1, kSourceExtent.x2 + 9, kSourceExtent.y1 + 6);
    const GpuRunResult run = runRenderGpu(*runtime, *effect, query, inputs, nullptr, window);
    ASSERT_TRUE(run.ok);
    EXPECT_EQ(0u, run.writtenOutside);
    ASSERT_EQ((std::size_t)window.area(), run.pixels.size());
    std::size_t lit = 0;
    for (float v : run.pixels) {
        lit += (v != 0.f) ? 1 : 0;
    }
    EXPECT_EQ(0u, lit);
#endif
}

// The node's own Mask input and Mix leave the edge mask alone, on the GPU as on the CPU.
TEST_F(NativeEdgePushGpuTest, MaskPlaneIgnoresTheMaskInputAndMix)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr reader = makeMaskReader(node, false);
    ASSERT_TRUE(bool(reader));

    const std::vector<float> plain = expectMaskParity(std::vector<NodePtr>({ source, node }), node, reader, kFormatExtent, "no mask, mix 1");
    if (plain.empty()) {
        return;
    }

    NodePtr mask = makeSource(8, 4, true);
    ASSERT_TRUE(bool(mask));
    const int maskInput = effect->getMaskInput();
    ASSERT_GE(maskInput, 0);
    connectNodes(mask, node, maskInput, true);
    ASSERT_TRUE(setKnobValues(node, "enableMask_Mask", { 1. }));
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 0.5 }));
    const std::vector<float> masked = expectMaskParity(std::vector<NodePtr>({ source, mask, node }), node, reader, kFormatExtent, "mask, mix 0.5");
    ASSERT_EQ(plain.size(), masked.size());
    const ImageDiff diff = compareImages(plain, masked, ParityTolerance::exact());
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}

// An Edge Mask Layer of four channels gets the mask in every one, on the GPU as on the CPU.
TEST_F(NativeEdgePushGpuTest, MaskPlaneOfFourChannels)
{
    addMaskLayer(wideEdgeMaskDesc());
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    setMaskLayer(node, kWideEdgeMaskLayerID);
    NodePtr reader = makeLayerReader(node, kWideEdgeMaskLayerID, 4);
    ASSERT_TRUE(bool(reader));

    const std::vector<float> gpu = expectMaskParity(std::vector<NodePtr>({ source, node }), node, reader, kFormatExtent, "four channels");
    if (gpu.empty()) {
        return;
    }
    std::size_t differ = 0;
    bool anyEdge = false;
    for (std::size_t i = 0; i < gpu.size(); i += 4) {
        anyEdge = anyEdge || (gpu[i] > 0.f);
        for (int c = 1; c < 4; ++c) {
            differ += (gpu[i + c] != gpu[i]) ? 1 : 0;
        }
    }
    EXPECT_TRUE(anyEdge) << "the mask is black";
    EXPECT_EQ(0u, differ) << "a channel differs from the first";
}
