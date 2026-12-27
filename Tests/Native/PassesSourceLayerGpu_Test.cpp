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
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QStringList>

#include "BaseTest.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/ImagePipelineSpec.h"
#include "Engine/Nodes/Image/Op.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Plugin.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

#define kPassesSourceLayerTestOpPluginID "test.natron.built-in.PassesSourceLayerTestOp"
#define kCoverageLayerID "coverage"

NATRON_NAMESPACE_ENTER

namespace {

const double kTime = 1.;

// Whether the node maps the coverage plane to RGBA; false keeps it on the CPU.
std::atomic<bool> gMapsCoverage(true);

// When set, the op hands over no passes.
std::atomic<bool> gNoPasses(false);

// When set, the GPU also takes the colour planes, which the recorder fills with zero.
std::atomic<bool> gAcceptsColour(false);

// What the recorder last saw, -1 before it runs.
std::atomic<int> gRecordedSourceNComps(-1);
std::atomic<int> gRecordedNComps(-1);

ImageLayerDesc
coverageDesc()
{
    return ImageLayerDesc(kCoverageLayerID, std::vector<std::string>(1, "a"));
}

constexpr InputSpec kInputs[] = {
    InputSpec { .label = "Source" },
};

#ifdef NATRON_HAVE_GPU
// The coverage plane: the source's alpha, written by the edge-mask kernel with zero weights.
StatusEnum
recordCoverage(const PassGpuIO& io)
{
    gRecordedSourceNComps = io.sourceNComps;
    gRecordedNComps = io.nComps;
    gpu::GpuRecordContext& ctx = io.context;
    if (io.plane.isColorLayer()) {
        if ((io.sourceNComps != io.nComps) || !io.filtered.buffer || (io.filtered.byteOffset != 0) || (io.filtered.bounds != io.output) || (io.filtered.rowStrideFloats != io.output.width() * io.nComps)) {
            return eStatusFailed;
        }

        return ctx.fillBuffer(*io.filtered.buffer, (VkDeviceSize)io.output.area() * io.nComps * sizeof(float), 0u) ? eStatusOK : eStatusFailed;
    }
    if (io.plane.getLayerID() != kCoverageLayerID) {
        return eStatusFailed;
    }
    const RectI& window = io.domain;
    const std::uint64_t pixels = std::max<std::uint64_t>(1, (std::uint64_t)std::max(0, window.width()) * (std::uint64_t)std::max(0, window.height()));
    gpu::GpuBuffer* weights = nullptr;
    if (!ctx.scratch((VkDeviceSize)pixels * sizeof(float), weights) || !weights || !ctx.fillBuffer(*weights, (VkDeviceSize)pixels * sizeof(float), 0u)) {
        return eStatusFailed;
    }
    ctx.computeBarrier();

    return EdgeFillKit::recordEdgeMaskGpu(ctx, window, *weights, io.source, io.sourceNComps - 1, io.sourceValid, io.filtered, io.output) ? eStatusOK : eStatusFailed;
}
#endif

/**
 * @brief A Passes op whose GPU recorder renders only the one-channel coverage plane, from the
 * source's alpha. Its node reads the source in RGBA for that plane.
 **/
struct PassesSourceLayerTestOp {
    struct Params {
        int unused;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kPassesSourceLayerTestOpPluginID,
        .label = "Test Passes Source Layer Op",
        .grouping = "Other/Test",
        .inputs = kInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed },
        .layers = LayerPolicy::color(true, true, true, true),
        .op = OpKind::Passes,
    };

    Params bake(const KnobReader& /*reader*/) const
    {
        return Params { 0 };
    }

    bool isIdentity(const Params& /*params*/,
                    const PassContext& /*context*/) const
    {
        return false;
    }

    PassList passes(const Params& /*params*/,
                    const PassContext& /*context*/) const
    {
        PassList list;
        if (gNoPasses.load()) {
            return list;
        }
        list.passes.push_back(Pass::point(true, [](const PassScratch& /*scratch*/) {
            return PassRowFn([](int /*line*/) { });
        }));
#ifdef NATRON_HAVE_GPU
        list.gpuAccepts = [](const GpuQuery& query) {
            return (query.plane.getLayerID() == kCoverageLayerID) || (gAcceptsColour.load() && query.plane.isColorLayer());
        };
        list.gpu = recordCoverage;
#endif

        return list;
    }
};

static_assert(PassesOp<PassesSourceLayerTestOp>);

class PassesSourceLayerTestNode
    : public ImageNode<PassesSourceLayerTestOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PassesSourceLayerTestNode(node);
    }

    explicit PassesSourceLayerTestNode(NodePtr node)
        : ImageNode<PassesSourceLayerTestOp>(node)
    {
    }

protected:
    virtual bool opPassesSourceLayer(const ImageLayerDesc& plane,
                                     double /*time*/,
                                     ViewIdx /*view*/,
                                     ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        *layer = plane;
        if (plane.getLayerID() != kCoverageLayerID) {
            return true;
        }
        *layer = ImageLayerDesc::getRGBAComponents();

        return gMapsCoverage.load();
    }
};

void
registerTestNode()
{
    EffectInstancePtr node(PassesSourceLayerTestNode::BuildEffect(NodePtr()));
    std::map<std::string, void (*)()> functions;

    functions.insert(std::make_pair("BuildEffect", (void (*)())&PassesSourceLayerTestNode::BuildEffect));
    LibraryBinary* binary = new LibraryBinary(functions);

    std::list<std::string> grouping;
    node->getPluginGrouping(&grouping);
    QStringList qgrouping;
    for (std::list<std::string>::iterator it = grouping.begin(); it != grouping.end(); ++it) {
        qgrouping.push_back(QString::fromUtf8(it->c_str()));
    }

    Plugin* p = appPTR->registerPlugin(QString(), qgrouping, QString::fromUtf8(node->getPluginID().c_str()), QString::fromUtf8(node->getPluginLabel().c_str()),
                                       QString::fromUtf8(""), QStringList(), node->isReader(), node->isWriter(), binary, node->renderThreadSafety() == eRenderSafetyUnsafe, node->getMajorVersion(), node->getMinorVersion(), false);
    // Registered after AppManager::load(), so the label-without-suffix the script name is made
    // from was never assigned.
    p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(p->getPluginLabel()));
    p->setOpenGLRenderSupport(node->supportsOpenGLRender());
}

void
registerTestNodeOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        registerTestNode();
    });
}

GpuQuery
coverageQuery()
{
    GpuQuery q;

    q.time = kTime;
    q.view = ViewIdx(0);
    q.plane = coverageDesc();
    q.nComps = 1;
    q.bitDepth = eImageBitDepthFloat;

    return q;
}

GpuQuery
rgbaQuery()
{
    GpuQuery q = coverageQuery();

    q.plane = ImageLayerDesc::getRGBAComponents();
    q.nComps = 4;

    return q;
}

// An RGBA image over bounds with an alpha that differs at every pixel and is never zero.
GpuParityImage
makeSourceImage(const RectI& bounds)
{
    GpuParityImage image;

    image.bounds = bounds;
    image.nComps = 4;
    for (int y = bounds.y1; y < bounds.y2; ++y) {
        for (int x = bounds.x1; x < bounds.x2; ++x) {
            image.pixels.push_back(0.9f);
            image.pixels.push_back(0.5f);
            image.pixels.push_back(0.1f);
            image.pixels.push_back(0.25f + 0.002f * (float)(x - bounds.x1) + 0.003f * (float)(y - bounds.y1));
        }
    }

    return image;
}

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class PassesSourceLayerGpuTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerTestNodeOnce();
        BaseTest::SetUp();
    }

    virtual void TearDown() OVERRIDE
    {
        gMapsCoverage = true;
        gNoPasses = false;
        gAcceptsColour = false;
        gRecordedSourceNComps = -1;
        gRecordedNComps = -1;
        BaseTest::TearDown();
    }

    // An RGBA parity source connected to a new test node.
    NodePtr makeNode(NodePtr* sourceOut)
    {
        NodePtr source = createNode(QString::fromUtf8(kTestPluginIDParitySource));
        NodePtr node = createNode(QString::fromUtf8(kPassesSourceLayerTestOpPluginID));

        EXPECT_TRUE(bool(source));
        EXPECT_TRUE(bool(node));
        if (source && node) {
            setParitySourceComponents(source, "rgba");
            connectNodes(source, node, 0, true);
        }
        *sourceOut = source;

        return node;
    }

    static StagedImageEffect* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<StagedImageEffect*>(node->getEffectInstance().get()) : nullptr;
    }
};

// The hook names the layer the source is read in, for placement and for the recorder alike, and
// the plane renders on the GPU only through a recorder.
TEST_F(PassesSourceLayerGpuTest, PlacesThePlaneThroughTheSourceLayer)
{
#ifdef NATRON_HAVE_GPU
    NodePtr source;
    NodePtr node = makeNode(&source);
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);

    ImageLayerDesc layer;
    ASSERT_TRUE(effect->getGpuInputLayer(0, coverageDesc(), kTime, ViewIdx(0), &layer));
    EXPECT_EQ(ImageLayerDesc::getRGBAComponents(), layer);
    ASSERT_TRUE(effect->getGpuInputLayer(0, ImageLayerDesc::getRGBAComponents(), kTime, ViewIdx(0), &layer));
    EXPECT_EQ(ImageLayerDesc::getRGBAComponents(), layer);

    EXPECT_TRUE(effect->canRenderOnGpu(coverageQuery()));
    EXPECT_FALSE(effect->canRenderOnGpu(rgbaQuery()));

    gMapsCoverage = false;
    EXPECT_FALSE(effect->getGpuInputLayer(0, coverageDesc(), kTime, ViewIdx(0), &layer));
    EXPECT_FALSE(effect->canRenderOnGpu(coverageQuery()));
    gMapsCoverage = true;

    // With no passes the finish would hand over the source, from another layer than the plane.
    gNoPasses = true;
    EXPECT_FALSE(effect->canRenderOnGpu(coverageQuery()));
#endif
}

// The recorder sees the source in RGBA and writes the one-channel plane itself, unmixed and with
// every channel, inside the source's region of definition only.
TEST_F(PassesSourceLayerGpuTest, RendersThePlaneFromTheSourceLayer)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    NodePtr source;
    NodePtr node = makeNode(&source);
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);

    const RectI rod = paritySourceWindow(source, kTime, 0);
    ASSERT_GT(rod.width(), 4);
    ASSERT_GT(rod.height(), 4);
    // The input image runs past the source's region of definition, where the plane must read zero.
    const RectI window(rod.x1 - 3, rod.y1 - 2, rod.x2 + 4, rod.y2 + 3);
    const GpuParityImage image = makeSourceImage(window);

    for (int variant = 0; variant < 3; ++variant) {
        const std::string name = "variant " + std::to_string(variant);
        GpuQuery query = coverageQuery();
        GpuViewLayout layout;
        if (variant == 1) {
            query.mix = 0.5;
            query.processChannels[0] = false;
            query.processChannels[3] = false;
        } else if (variant == 2) {
            layout.padFloats = 8;
            layout.rowPadFloats = 5;
            layout.marginLeft = 3;
            layout.marginBottom = 2;
            layout.marginRight = 4;
            layout.marginTop = 1;
        }
        ASSERT_TRUE(effect->canRenderOnGpu(query)) << name;
        gRecordedSourceNComps = -1;
        gRecordedNComps = -1;
        const GpuRunResult run = runRenderGpu(*runtime, *effect, query, std::vector<GpuParityImage>(1, image), nullptr, window, layout);
        ASSERT_TRUE(run.ok) << name;
        EXPECT_EQ(4, gRecordedSourceNComps.load()) << name;
        EXPECT_EQ(1, gRecordedNComps.load()) << name;
        EXPECT_EQ(0u, run.writtenOutside) << name;
        ASSERT_EQ((std::size_t)window.area(), run.pixels.size()) << name;

        std::size_t mismatches = 0;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                const std::size_t i = (std::size_t)(y - window.y1) * window.width() + (std::size_t)(x - window.x1);
                const bool inside = (x >= rod.x1) && (x < rod.x2) && (y >= rod.y1) && (y < rod.y2);
                const float want = inside ? image.pixels[i * 4 + 3] : 0.f;
                if (run.pixels[i] != want) {
                    if (mismatches == 0) {
                        ADD_FAILURE() << name << ": pixel (" << x << ", " << y << ") gpu " << run.pixels[i] << " want " << want;
                    }
                    ++mismatches;
                }
            }
        }
        EXPECT_EQ(0u, mismatches) << name;
    }
#endif
}

// A colour plane of the same op still reads the source in its own layer and is finished against
// it: the recorder's zeros are mixed with the source in the processed channels, and the others
// pass the source through.
TEST_F(PassesSourceLayerGpuTest, ColourPlaneIsStillFinished)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gAcceptsColour = true;
    NodePtr source;
    NodePtr node = makeNode(&source);
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != nullptr);

    ImageLayerDesc layer;
    ASSERT_TRUE(effect->getGpuInputLayer(0, ImageLayerDesc::getRGBAComponents(), kTime, ViewIdx(0), &layer));
    EXPECT_EQ(ImageLayerDesc::getRGBAComponents(), layer);

    const RectI rod = paritySourceWindow(source, kTime, 0);
    ASSERT_GT(rod.width(), 4);
    ASSERT_GT(rod.height(), 4);
    const RectI window(rod.x1 + 1, rod.y1 + 2, rod.x2 - 1, rod.y2 - 2);
    const GpuParityImage image = makeSourceImage(rod);

    // The finish takes Mix from the node's knob, not from the query.
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, { 0.5 }));
    GpuQuery query = rgbaQuery();
    query.processChannels[0] = false;
    query.processChannels[3] = false;
    ASSERT_TRUE(effect->canRenderOnGpu(query));
    const GpuRunResult run = runRenderGpu(*runtime, *effect, query, std::vector<GpuParityImage>(1, image), nullptr, window);
    ASSERT_TRUE(run.ok);
    EXPECT_EQ(4, gRecordedSourceNComps.load());
    EXPECT_EQ(4, gRecordedNComps.load());
    EXPECT_EQ(0u, run.writtenOutside);
    ASSERT_EQ((std::size_t)window.area() * 4, run.pixels.size());

    std::size_t mismatches = 0;
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const std::size_t at = ((std::size_t)(y - rod.y1) * rod.width() + (std::size_t)(x - rod.x1)) * 4;
            const std::size_t i = ((std::size_t)(y - window.y1) * window.width() + (std::size_t)(x - window.x1)) * 4;
            for (int c = 0; c < 4; ++c) {
                const float src = image.pixels[at + c];
                const float want = query.processChannels[c] ? 0.5f * src : src;
                if (std::fabs(run.pixels[i + c] - want) > 1e-6f) {
                    if (mismatches == 0) {
                        ADD_FAILURE() << "pixel (" << x << ", " << y << ") channel " << c << ": gpu " << run.pixels[i + c] << " want " << want;
                    }
                    ++mismatches;
                }
            }
        }
    }
    EXPECT_EQ(0u, mismatches);
#endif
}
