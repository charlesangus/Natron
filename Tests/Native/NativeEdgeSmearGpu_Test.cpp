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
#include <list>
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
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Filter/EdgeSmear.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/Resampler.h"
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

#ifdef NATRON_HAVE_GPU
// One band of eight rows of the format extent, 74 pixels wide, under Lanczos4's 8 x 8 taps: the
// resampling of the 56 rows then spans seven command buffers, after one each for the seeds and the
// two seam blurs, which each charge more than this.
constexpr std::uint64_t kSmallBatchWork = 8ull * 74ull * 64ull;
constexpr std::uint64_t kWholeSampleWork = 56ull * 74ull * 64ull;
constexpr int kBatchesBeforeAbort = 5;
constexpr double kAbortBoundMs = 2000.;
#endif

ImageLayerDesc
edgeMaskDesc()
{
    return ImageLayerDesc(kEdgeMaskLayerID, std::vector<std::string>(1, "mask"));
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

class NativeEdgeSmearGpuTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeEdgeSmearGpu64x48", 1.));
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

    // An EdgeSmear of `source`, its Matte `matte` when there is one.
    NodePtr makeNode(const NodePtr& source,
                     const NodePtr& matte,
                     bool keepDefaultEdgeMask = false)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGESMEAR), PLUGIN_MAJOR_NATRON_EDGESMEAR);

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
            connectNodes(matte, node, kEdgeSmearInputMatte, true);
        }

        return node;
    }

    static StagedImageEffect* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<StagedImageEffect*>(node->getEffectInstance().get()) : NULL;
    }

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

    // Renders node over window on the GPU and on the CPU, expects the node on the device and the
    // two within kTolerance, and returns the GPU frame, empty when there is no GPU.
    std::vector<float> expectParity(const std::vector<NodePtr>& graph,
                                    const NodePtr& node,
                                    const RectI& window,
                                    const std::string& name)
    {
        const EndToEndResult result = renderEndToEnd(graph, node, window, kTime);
        if (result.skipped) {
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
        const ImageDiff diff = compareImages(result.cpu, result.gpu, kTolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        if (diff.mismatches) {
            ADD_FAILURE() << name << ": " << describeGpuMismatch(result, std::vector<float>(), kTolerance);
        }

        return result.gpu;
    }
};

// Every setting renders on the GPU, but for an erosion beyond the GPU's radius, of either sign,
// and the edge mask's own plane, which the recorder does not compute; the filter does not change
// that.
TEST_F(NativeEdgeSmearGpuTest, EligibilityFollowsTheErosionAndThePlane)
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

    for (const char* filter : { "cubic", "impulse", "sinc" }) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
        for (const char* option : { kEdgeFillMatteNone, kEdgeFillMatteSourceAlpha, kEdgeFillMatteLuminance, kEdgeFillMatteAlpha }) {
            ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(option)));
            for (double erode : { 0., 3.5, -3.5, 255., -255. }) {
                ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { erode }));
                EXPECT_EQ(supported, effect->canRenderOnGpu(colourQuery())) << filter << ", " << option << ", erode " << erode;
            }
            for (double erode : { 300., -300. }) {
                ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { erode }));
                EXPECT_FALSE(effect->canRenderOnGpu(colourQuery())) << filter << ", " << option << ", erode " << erode;
            }
        }
    }

    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 0. }));
    setMaskLayer(node, kEdgeMaskLayerID);
    EXPECT_EQ(supported, effect->canRenderOnGpu(colourQuery())) << "the colour planes with an edge mask layer";
    GpuQuery mask = colourQuery();
    mask.plane = edgeMaskDesc();
    mask.nComps = 1;
    EXPECT_FALSE(effect->canRenderOnGpu(mask)) << "the edge mask's plane";
}

// Each buffer of the smear holds EdgePushFill::kGpuBufferFloats floats a pixel of the whole fill
// extent; an extent whose buffers the device cannot bind renders on the CPU.
TEST_F(NativeEdgeSmearGpuTest, ExtentPastTheScratchLimitRendersOnTheCpu)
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

// Every render fills the whole extent whatever its window, so the node weighs as the heaviest
// filter, whatever the filter.
TEST_F(NativeEdgeSmearGpuTest, GpuWeightIsTheFilterCap)
{
    NodePtr source = makeSource(kSourceX, kSourceY, false);
    NodePtr node = makeNode(source, NodePtr());
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    for (const char* filter : { "cubic", "impulse", "lanczos4" }) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
        const GpuWeight weight = effect->gpuWeight(kTime, ViewIdx(0), 0);
        EXPECT_EQ(GpuWeight::Class::Filter, weight.weightClass) << filter;
        EXPECT_EQ(kGpuFilterWeightCap, weight.weight) << filter;
    }
}

// The Matte is read in the layer the CPU reads it in, over the whole fill extent whatever the
// window.
TEST_F(NativeEdgeSmearGpuTest, MatteIsReadOverTheWholeExtent)
{
    NodePtr source = makeSource(kSourceX, kSourceY, false);
    NodePtr matte = makeSource(0, 0, true);
    NodePtr node = makeNode(source, matte);
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteLuminance)));

    const RectI rect(20, 12, 31, 27);
    const RectI matteRoI = effect->getGpuInputRoI(kEdgeSmearInputMatte, kTime, ViewIdx(0), rect, RenderScale::identity);
    EXPECT_TRUE(matteRoI.contains(kFormatExtent));
    const RectI sourceRoI = effect->getGpuInputRoI(0, kTime, ViewIdx(0), rect, RenderScale::identity);
    EXPECT_TRUE(sourceRoI.contains(kFormatExtent));
}

// Every filter, with and without its clamp, over a noisy source whose alpha bands leave clear rows
// to smear into.
TEST_F(NativeEdgeSmearGpuTest, MatchesTheCpuForEveryFilter)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 0.2 }));

    const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
    ASSERT_FALSE(filters.empty());
    for (std::size_t f = 0; f < filters.size(); ++f) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filters[f].id)));
        for (bool clamp : { false, true }) {
            ASSERT_TRUE(setKnobValues(node, kResamplerParamFilterClamp, { clamp ? 1. : 0. }));
            const std::string name = std::string(filters[f].id) + (clamp ? ", clamped" : "");
            (void)expectParity({ source, node }, node, kFormatExtent, name);
        }
    }

    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("sinc")));
    ASSERT_TRUE(setKnobValues(node, kResamplerParamLobes, { 2. }));
    (void)expectParity({ source, node }, node, kFormatExtent, "sinc, 2 lobes");
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("bicubic")));
    ASSERT_TRUE(setKnobValues(node, kResamplerParamBicubicB, { 0. }));
    ASSERT_TRUE(setKnobValues(node, kResamplerParamBicubicC, { 0.75 }));
    (void)expectParity({ source, node }, node, kFormatExtent, "bicubic, B 0, C 0.75");
}

// Both fill extents and every Matte option, a straight and a premultiplied source and output.
TEST_F(NativeEdgeSmearGpuTest, MatchesTheCpuForEveryMatteAndExtent)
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
TEST_F(NativeEdgeSmearGpuTest, MatchesTheCpuWithErosionAndSoftness)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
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

// A window inside the extent gives the same pixels as the whole frame, the smear being the whole
// extent's.
TEST_F(NativeEdgeSmearGpuTest, TileMatchesTheWholeFrame)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 0.2 }));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("lanczos4")));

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

// Windows inside the extent, against its edges and corners, one pixel wide or tall among them,
// match the CPU under filters of one, four and eight taps: only the window's pixels are resampled,
// from coordinates and a clean plate that cover the whole extent.
TEST_F(NativeEdgeSmearGpuTest, SubWindowMatchesTheCpu)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSoftness, { 0.2 }));

    const std::vector<RectI> windows = { RectI(3, 5, 41, 30), RectI(0, 0, 9, kFormatExtent.y2), RectI(60, 40, kFormatExtent.x2, kFormatExtent.y2),
                                         RectI(0, 20, kFormatExtent.x2, 21), RectI(37, 0, 38, kFormatExtent.y2), RectI(kSourceX, kSourceY, kSourceX + 13, kSourceY + 11) };
    for (const char* filter : { "impulse", "cubic", "lanczos4" }) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
        for (const RectI& window : windows) {
            const std::string name = std::string(filter) + ", window " + std::to_string(window.x1) + ',' + std::to_string(window.y1) + ' ' + std::to_string(window.x2) + ',' + std::to_string(window.y2);
            (void)expectParity({ source, node }, node, window, name);
        }
    }
}

// With an edge mask layer, a consumer that asks for colour only still gets it from the GPU: the
// node as the frame's root would be asked for the mask plane too, which only the CPU renders, and
// the engine places a node's planes together.
TEST_F(NativeEdgeSmearGpuTest, MatchesTheCpuWithAnEdgeMaskLayer)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(bool(grade));
    connectNodes(node, grade, 0, true);
    ASSERT_TRUE(setKnobValues(grade, "multiply", std::vector<double>(4, 1.5)));

    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ source, node, grade }), grade, kFormatExtent, kTime);
    if (result.skipped) {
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

// With an edge mask layer the GPU reads the Matte in its colour layer, as the CPU does: read in
// the edge mask layer, which it lacks, the Matte would be empty and the fill would differ.
TEST_F(NativeEdgeSmearGpuTest, MatteMatchesTheCpuWithAnEdgeMaskLayer)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr matte = makeSource(4, 2, true);
    NodePtr node = makeNode(source, matte);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(bool(grade));
    connectNodes(node, grade, 0, true);
    ASSERT_TRUE(setKnobValues(grade, "multiply", std::vector<double>(4, 1.5)));

    const RectI window = kFormatExtent;
    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ source, matte, node, grade }), grade, window, kTime);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.ranInRegion(node));
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(node->getScriptName_mt_safe())) << "the region fell back to the CPU";
    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    EXPECT_EQ((std::size_t)window.area() * 4, result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, kTolerance);
    EXPECT_GT(diff.compared, 0u);
    if (diff.mismatches) {
        ADD_FAILURE() << describeGpuMismatch(result, std::vector<float>(), kTolerance);
    }
}

#ifdef NATRON_HAVE_GPU
// The resampling runs as bands of rows charged as they are recorded, so a frame split into small
// command buffers stops within one of them once aborted, with nothing moved to the CPU.
TEST_F(NativeEdgeSmearGpuTest, BandedSampleStopsAtTheAbort)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamFillExtent, std::string(kEdgeFillExtentSourceRoDAndFormat)));
    ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("lanczos4")));

    const AbortedFrameResult result = renderAbortedFrame(std::vector<NodePtr>({ source, node }), node, kFormatExtent, kTime, kSmallBatchWork, kBatchesBeforeAbort);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.error.empty()) << result.error;
    EXPECT_TRUE(result.fired);
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, result.code);
    EXPECT_FALSE(result.hasPlanes);
    EXPECT_TRUE(result.fallbacks.empty()) << "the abort moved work to the CPU";
    EXPECT_EQ(0, result.batchesAfterAbort) << "work ran after the abort";
    EXPECT_LT(result.abortToEndMs, kAbortBoundMs);
    EXPECT_GT(result.largestBatchWork, 0u) << "the smear charged no work";
    EXPECT_LT(result.largestBatchWork, kWholeSampleWork) << "a command buffer held the whole resampling";
}
#endif // NATRON_HAVE_GPU
