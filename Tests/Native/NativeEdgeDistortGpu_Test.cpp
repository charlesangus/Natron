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
#include <cstring>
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
#include "Engine/Nodes/Filter/EdgeDistort.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// Where the source sits, off the project format's origin.
const int kSourceX = 10;
const int kSourceY = 8;

const char kEdgeMaskLayerID[] = "edge";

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

class NativeEdgeDistortGpuTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeEdgeDistortGpu64x48", 1.));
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

    // An EdgeDistort of `source`, its Matte `matte` and its Vector `vector` when given.
    NodePtr makeNode(const NodePtr& source,
                     const NodePtr& matte,
                     const NodePtr& vector,
                     bool keepDefaultEdgeMask = false)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_EDGEDISTORT), PLUGIN_MAJOR_NATRON_EDGEDISTORT);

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
            connectNodes(matte, node, kEdgeDistortInputMatte, true);
        }
        if (vector) {
            connectNodes(vector, node, kEdgeDistortInputVector, true);
        }

        return node;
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

    // Renders node over window on the GPU and on the CPU and expects the node on the device and
    // the two within kTolerance.
    void expectParity(const std::vector<NodePtr>& graph,
                      const NodePtr& node,
                      const RectI& window,
                      const std::string& name)
    {
        const EndToEndResult result = renderEndToEnd(graph, node, window, kTime);
        if (result.skipped) {
            return;
        }
        EXPECT_TRUE(result.ok) << name << ": " << result.error;
        if (!result.ok) {
            return;
        }
        EXPECT_TRUE(result.ranInRegion(node)) << name;
        EXPECT_EQ(1u, result.gpuTasksPerNode.count(node->getScriptName_mt_safe())) << name << ": the region fell back to the CPU";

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

// Every setting renders on the GPU, with or without the Vector input, but for an erosion beyond
// the GPU's radius and the edge mask's own plane, which the recorder does not compute.
TEST_F(NativeEdgeDistortGpuTest, EligibilityFollowsTheErosionAndThePlane)
{
#ifdef NATRON_HAVE_GPU
    const bool supported = true;
#else
    const bool supported = false;
#endif
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, false);
    NodePtr matte = makeSource(0, 0, true);
    NodePtr node = makeNode(source, matte, NodePtr(), true);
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
    NodePtr vector = makeSource(3, -2, true);
    connectNodes(vector, node, kEdgeDistortInputVector, true);
    EXPECT_EQ(supported, effect->canRenderOnGpu(colourQuery())) << "with the Vector input";
    setMaskLayer(node, kEdgeMaskLayerID);
    EXPECT_EQ(supported, effect->canRenderOnGpu(colourQuery())) << "the colour planes with an edge mask layer";
    GpuQuery mask = colourQuery();
    mask.plane = edgeMaskDesc();
    mask.nComps = 1;
    EXPECT_FALSE(effect->canRenderOnGpu(mask)) << "the edge mask's plane";
}

// The plate, four floats a pixel of the region of definition grown by the halo, is the largest
// buffer the recorder allocates; a region whose plate the device cannot bind renders on the CPU.
TEST_F(NativeEdgeDistortGpuTest, ExtentPastTheScratchLimitRendersOnTheCpu)
{
#ifdef NATRON_HAVE_GPU
    const bool supported = true;
#else
    const bool supported = false;
#endif
    NodePtr source = makeSource(kSourceX, kSourceY, false);
    NodePtr node = makeNode(source, NodePtr(), NodePtr());
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    EdgeDistortParams params;
    params.filter = Resampler::FilterSpec(Resampler::eFilterCubic);
    PassContext context;
    context.scale = RenderScale::identity;
    const int halo = EdgeDistortOp::geometry(params, context).halo;
    ASSERT_GT(halo, 0);
    const RectI rod = pixelRoD(node);
    const RectI domain(rod.x1 - halo, rod.y1 - halo, rod.x2 + halo, rod.y2 + halo);
    const uint64_t plateBytes = (uint64_t)domain.area() * 4 * sizeof(float);

    GpuQuery query = colourQuery();
    query.maxScratchBytes = plateBytes;
    EXPECT_EQ(supported, effect->canRenderOnGpu(query)) << "the plate fits";
    query.maxScratchBytes -= sizeof(float);
    EXPECT_FALSE(effect->canRenderOnGpu(query)) << "the plate, one float short";
    query.maxScratchBytes = (uint64_t)rod.area() * 4 * sizeof(float);
    EXPECT_FALSE(effect->canRenderOnGpu(query)) << "the region of definition fits, not grown by the halo";
    query.maxScratchBytes = UINT64_MAX;
    EXPECT_EQ(supported, effect->canRenderOnGpu(query)) << "no limit";
}

// The node weighs as a filter whose size is the larger of its reaches, Amount or Blur.
TEST_F(NativeEdgeDistortGpuTest, GpuWeightGrowsWithTheReach)
{
    NodePtr source = makeSource(kSourceX, kSourceY, false);
    NodePtr node = makeNode(source, NodePtr(), NodePtr());
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    const GpuWeight small = effect->gpuWeight(kTime, ViewIdx(0), 0);
    EXPECT_EQ(GpuWeight::Class::Filter, small.weightClass);
    ASSERT_TRUE(setKnobValues(node, kEdgeDistortParamAmount, { 200. }));
    const GpuWeight large = effect->gpuWeight(kTime, ViewIdx(0), 0);
    EXPECT_EQ(GpuWeight::Class::Filter, large.weightClass);
    EXPECT_GT(large.weight, small.weight);
    EXPECT_LE(large.weight, kGpuFilterWeightCap);
}

// Every filter, with and without its clamp, over a noisy source whose alpha bands give edges every
// four rows.
TEST_F(NativeEdgeDistortGpuTest, MatchesTheCpuForEveryFilter)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr(), NodePtr());
    ASSERT_TRUE(bool(node));
    const RectI rod = pixelRoD(node);

    const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
    ASSERT_FALSE(filters.empty());
    for (std::size_t f = 0; f < filters.size(); ++f) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filters[f].id)));
        for (bool clamp : { false, true }) {
            ASSERT_TRUE(setKnobValues(node, kResamplerParamFilterClamp, { clamp ? 1. : 0. }));
            const std::string name = std::string(filters[f].id) + (clamp ? ", clamped" : "");
            expectParity({ source, node }, node, rod, name);
        }
    }
}

// Every Matte option, erosion and softness, a straight and a premultiplied source and output, and
// other Amounts and Blurs, 0 among them.
TEST_F(NativeEdgeDistortGpuTest, MatchesTheCpuForEveryMatteAndSize)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr matte = makeSource(4, 2, true);
    NodePtr node = makeNode(source, matte, NodePtr());
    ASSERT_TRUE(bool(node));

    for (const char* option : { kEdgeFillMatteNone, kEdgeFillMatteSourceAlpha, kEdgeFillMatteSourceInvertedAlpha, kEdgeFillMatteLuminance,
                                kEdgeFillMatteInvertedLuminance, kEdgeFillMatteAlpha, kEdgeFillMatteInvertedAlpha }) {
        ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(option)));
        for (bool premultiplied : { false, true }) {
            ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSourcePremultiplied, { premultiplied ? 1. : 0. }));
            ASSERT_TRUE(setKnobValues(node, kEdgeFillParamPremultiplyOutput, { premultiplied ? 1. : 0. }));
            const std::string name = std::string(option) + (premultiplied ? ", premultiplied" : ", straight");
            expectParity({ source, matte, node }, node, pixelRoD(node), name);
        }
    }

    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteSourceAlpha)));
    for (double erode : { 0., 2., -1.5 }) {
        ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { erode }));
        expectParity({ source, matte, node }, node, pixelRoD(node), "erode " + std::to_string(erode));
    }
    ASSERT_TRUE(setKnobValues(node, kEdgeFillParamErode, { 0. }));
    for (double amount : { 0., 3.5, 25. }) {
        for (double blur : { 0., 4., 20. }) {
            ASSERT_TRUE(setKnobValues(node, kEdgeDistortParamAmount, { amount }));
            ASSERT_TRUE(setKnobValues(node, kEdgeDistortParamBlur, { blur }));
            const std::string name = "amount " + std::to_string(amount) + ", blur " + std::to_string(blur);
            expectParity({ source, matte, node }, node, pixelRoD(node), name);
        }
    }
}

// With the Vector input, its red and green set the displacement in place of the matte's slope.
TEST_F(NativeEdgeDistortGpuTest, MatchesTheCpuWithTheVectorInput)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr vector = makeSource(3, -2, true);
    NodePtr node = makeNode(source, NodePtr(), vector);
    ASSERT_TRUE(bool(node));

    for (const char* filter : { "impulse", "cubic", "lanczos4" }) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
        for (double amount : { 0., 4., 10. }) {
            ASSERT_TRUE(setKnobValues(node, kEdgeDistortParamAmount, { amount }));
            for (bool premultiplied : { false, true }) {
                ASSERT_TRUE(setKnobValues(node, kEdgeFillParamSourcePremultiplied, { premultiplied ? 1. : 0. }));
                ASSERT_TRUE(setKnobValues(node, kEdgeFillParamPremultiplyOutput, { premultiplied ? 1. : 0. }));
                const std::string name = std::string(filter) + ", amount " + std::to_string(amount) + (premultiplied ? ", premultiplied" : ", straight");
                expectParity({ source, vector, node }, node, pixelRoD(node), name);
            }
        }
    }
}

// With an edge mask layer the GPU reads the Matte in its colour layer, as the CPU does: read in
// the edge mask layer, which it lacks, the Matte would be empty and the fill would differ.
TEST_F(NativeEdgeDistortGpuTest, MatteMatchesTheCpuWithAnEdgeMaskLayer)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr matte = makeSource(4, 2, true);
    NodePtr node = makeNode(source, matte, NodePtr());
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kEdgeFillParamMatte, std::string(kEdgeFillMatteAlpha)));
    ASSERT_TRUE(setKnobValues(node, kEdgeDistortParamAmount, { 10. }));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(bool(grade));
    connectNodes(node, grade, 0, true);
    ASSERT_TRUE(setKnobValues(grade, "multiply", std::vector<double>(4, 1.5)));

    const RectI window = pixelRoD(node);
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

// With an edge mask layer the GPU reads the Vector in its colour layer, as the CPU does: read in
// the edge mask layer, which it lacks, the Vector would displace nothing.
TEST_F(NativeEdgeDistortGpuTest, VectorMatchesTheCpuWithAnEdgeMaskLayer)
{
    addMaskLayer();
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr vector = makeSource(3, -2, true);
    NodePtr node = makeNode(source, NodePtr(), vector);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kEdgeDistortParamAmount, { 10. }));
    setMaskLayer(node, kEdgeMaskLayerID);
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(bool(grade));
    connectNodes(node, grade, 0, true);
    ASSERT_TRUE(setKnobValues(grade, "multiply", std::vector<double>(4, 1.5)));

    const RectI window = pixelRoD(node);
    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ source, vector, node, grade }), grade, window, kTime);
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

// Windows inside the region, against its edges, one pixel wide or tall among them, match the CPU.
TEST_F(NativeEdgeDistortGpuTest, SubWindowMatchesTheCpu)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr node = makeNode(source, NodePtr(), NodePtr());
    ASSERT_TRUE(bool(node));
    const RectI rod = pixelRoD(node);

    const std::vector<RectI> windows = { RectI(rod.x1 + 3, rod.y1 + 5, rod.x1 + 41, rod.y1 + 30), RectI(rod.x1, rod.y1, rod.x1 + 9, rod.y2),
                                         RectI(rod.x1, rod.y1 + 20, rod.x2, rod.y1 + 21), RectI(rod.x1 + 37, rod.y1, rod.x1 + 38, rod.y2) };
    for (const char* filter : { "impulse", "cubic", "lanczos4" }) {
        ASSERT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string(filter)));
        for (const RectI& window : windows) {
            const std::string name = std::string(filter) + ", window " + std::to_string(window.x1) + ',' + std::to_string(window.y1) + ' ' + std::to_string(window.x2) + ',' + std::to_string(window.y2);
            expectParity({ source, node }, node, window, name);
        }
    }
}

// Disconnecting the Vector input returns the node to the matte's slope: it renders as a node that
// never had one, on the GPU and on the CPU.
TEST_F(NativeEdgeDistortGpuTest, DisconnectedVectorMatchesANodeWithoutIt)
{
    NodePtr source = makeSource(kSourceX, kSourceY, true);
    NodePtr vector = makeSource(3, -2, true);
    NodePtr node = makeNode(source, NodePtr(), vector);
    NodePtr fresh = makeNode(source, NodePtr(), NodePtr());
    ASSERT_TRUE(bool(node) && bool(fresh));
    const RectI rod = pixelRoD(fresh);
    ASSERT_EQ(rod, pixelRoD(node));

    expectParity({ source, vector, node }, node, rod, "with the Vector input");
    disconnectNodes(vector, node, true);
    const EndToEndResult disconnected = renderEndToEnd({ source, node }, node, rod, kTime);
    if (disconnected.skipped) {
        return;
    }
    ASSERT_TRUE(disconnected.ok) << disconnected.error;
    EXPECT_EQ(1u, disconnected.gpuTasksPerNode.count(node->getScriptName_mt_safe())) << "the region fell back to the CPU";
    const EndToEndResult expected = renderEndToEnd({ source, fresh }, fresh, rod, kTime);
    ASSERT_TRUE(expected.ok) << expected.error;
    EXPECT_EQ(1u, expected.gpuTasksPerNode.count(fresh->getScriptName_mt_safe())) << "the region fell back to the CPU";

    ASSERT_EQ((std::size_t)rod.area() * 4, expected.gpu.size());
    ASSERT_EQ(expected.gpu.size(), disconnected.gpu.size());
    EXPECT_EQ(0, std::memcmp(expected.gpu.data(), disconnected.gpu.data(), expected.gpu.size() * sizeof(float))) << "on the GPU";
    ASSERT_EQ(expected.cpu.size(), disconnected.cpu.size());
    EXPECT_EQ(0, std::memcmp(expected.cpu.data(), disconnected.cpu.data(), expected.cpu.size() * sizeof(float))) << "on the CPU";
}
