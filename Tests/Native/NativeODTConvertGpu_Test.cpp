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
#include <bitset>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "Tests/BaseTest.h"
#include "Tests/Native/NativeGpuParity.h"
#include "Tests/NativeParity.h"

#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/CameraColour.h"
#include "Engine/Nodes/Color/ODTGamutConvert.h"
#include "Engine/Nodes/Color/ODTLogConvert.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// colormatrix_wrapped sums as CameraColour::applyMatrix() does, unfused and in the same order.
const ParityTolerance kGamutGpuTolerance = ParityTolerance::arithmetic().flushing();
// The device's log2, exp2 and pow are within a few ulp, and its log10 and exp10 are composed from
// them.
const ParityTolerance kLogGpuTolerance = ParityTolerance::transcendental().flushing();

struct GamutCase {
    CameraColour::Gamut in;
    CameraColour::Gamut out;
    CameraColour::Adaptation adaptation;
    bool invert;
};

const GamutCase kGamutCases[] = {
    { CameraColour::Gamut::ACES2065_1, CameraColour::Gamut::Rec709, CameraColour::Adaptation::CAT02, false },
    { CameraColour::Gamut::ArriWideGamut4, CameraColour::Gamut::ACEScg, CameraColour::Adaptation::Bradford, true },
    { CameraColour::Gamut::XYZ, CameraColour::Gamut::P3DCI, CameraColour::Adaptation::None, false },
};

bool
setGamutCase(const NodePtr& node,
             const GamutCase& c)
{
    return setKnobValues(node, kODTGamutConvertParamInGamut, std::vector<double>(1, static_cast<int>(c.in))) && setKnobValues(node, kODTGamutConvertParamOutGamut, std::vector<double>(1, static_cast<int>(c.out))) && setKnobValues(node, kODTGamutConvertParamChromaticAdaptation, std::vector<double>(1, static_cast<int>(c.adaptation))) && setKnobValues(node, kODTGamutConvertParamInvert, std::vector<double>(1, c.invert ? 1. : 0.));
}

bool
setCurve(const NodePtr& node,
         int curve,
         bool decode)
{
    return setKnobValues(node, kODTLogConvertParamCurve, std::vector<double>(1, curve)) && setKnobValues(node, kODTLogConvertParamInvert, std::vector<double>(1, decode ? 1. : 0.));
}

bool
renderRgba(const NodePtr& node,
           const RectI& window,
           RenderedPlane* plane)
{
    std::list<ImageLayerDesc> layers(1, ImageLayerDesc::mapNCompsToColorLayer(4));
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error);

    EXPECT_TRUE(ok) << error;
    if (!ok || (planes.size() != 1)) {
        return false;
    }
    *plane = planes[0];

    return true;
}

#ifdef NATRON_HAVE_GPU
std::string
gamutLabel(const GamutCase& c)
{
    return std::string(CameraColour::gamutInfo(c.in).id) + " -> " + CameraColour::gamutInfo(c.out).id + (c.invert ? " inverted" : "");
}

std::string
curveLabel(int curve,
           bool decode)
{
    return std::string(CameraColour::curveInfo(static_cast<CameraColour::Curve>(curve)).id) + (decode ? " decode" : " encode");
}

GpuParityImage
imageOf(const RenderedPlane& plane)
{
    GpuParityImage image;

    image.bounds = plane.window;
    image.nComps = (int)plane.channels.size();
    image.pixels = plane.pixels;

    return image;
}

GpuQuery
queryFor(const NodePtr& op)
{
    StagedImageEffect* effect = dynamic_cast<StagedImageEffect*>(op->getEffectInstance().get());
    const ImageLayerDesc plane = ImageLayerDesc::mapNCompsToColorLayer(4);
    GpuQuery q;

    q.time = kTime;
    q.view = ViewIdx(0);
    q.nComps = 4;
    q.bitDepth = eImageBitDepthFloat;
    const int maskInput = effect->getMaskInput();
    q.hasMask = (maskInput >= 0) && effect->getInput(maskInput) && effect->isMaskEnabled(maskInput);
    if (q.hasMask) {
        ImageLayerDesc maskLayer;
        int maskChannel = -1;
        q.maskInPlane = !effect->resolveInputPlaneForRender(maskInput, kTime, ViewIdx(0), &maskLayer, &maskChannel) || (maskChannel < 0) || (Node::getUnPremultSkipChannel(plane, maskLayer, maskChannel) >= 0);
    }
    KnobDoublePtr mix = std::dynamic_pointer_cast<KnobDouble>(effect->getKnobByName(kOfxMixParamName));
    q.mix = mix ? mix->getValueAtTime(kTime, 0, ViewIdx(0)) : 1.;
    const std::bitset<4> channels = effect->getProcessChannelsForPlane(effect->getRenderHash(), kTime, ViewIdx(0), plane);
    for (int i = 0; i < 4; ++i) {
        q.processChannels[i] = channels[i];
    }
    KnobChannelSelectPtr unPremultBy = op->getUnPremultBySelector();
    if (unPremultBy && !unPremultBy->isNone() && effect->getInput(0)) {
        std::list<ImageLayerDesc> available;
        effect->getAvailableLayers(kTime, ViewIdx(0), 0, &available);
        ImageLayerDesc divisorLayer;
        const int divisorChannel = op->getUnPremultChannel(available, &divisorLayer);
        if (divisorLayer.getNumComponents() > 0) {
            q.unPremultChannel = divisorChannel;
            q.unPremultInPlane = (divisorChannel >= 0) && (Node::getUnPremultSkipChannel(plane, divisorLayer, divisorChannel) >= 0);
        }
    }

    return q;
}

// Runs `row` over every row of `src` the way the CPU stages hand rows to an op.
std::vector<float>
cpuRows(const std::vector<float>& src,
        int width,
        int height,
        int nComps,
        unsigned channelMask,
        const std::function<void(const RowIO&)>& row)
{
    const std::bitset<4> channels(channelMask);
    std::vector<float> dst(src);

    for (int y = 0; y < height; ++y) {
        RowIO io;
        io.nSrc = 1;
        io.src[0] = src.data() + (size_t)y * width * nComps;
        io.dst = dst.data() + (size_t)y * width * nComps;
        io.divisor = NULL;
        io.y = y;
        io.width = width;
        io.nComps = nComps;
        io.channels = channels;
        row(io);
    }

    return dst;
}

// Values in [lo, hi], in a fixed pseudo-random order so that the channels of a pixel differ.
std::vector<float>
testImage(int width,
          int height,
          int nComps,
          int seed,
          float lo,
          float hi)
{
    std::vector<float> src((size_t)width * height * nComps);
    const size_t steps = 37;

    for (size_t i = 0; i < src.size(); ++i) {
        const size_t k = (i * 7 + (size_t)seed) % steps;
        src[i] = lo + (hi - lo) * (float)k / (float)(steps - 1);
    }

    return src;
}

GpuQuery
plainQuery(int nComps,
           unsigned channelMask)
{
    GpuQuery query;

    query.time = kTime;
    query.nComps = nComps;
    for (int i = 0; i < 4; ++i) {
        query.processChannels[i] = ((channelMask >> i) & 1u) != 0;
    }

    return query;
}
#endif // NATRON_HAVE_GPU

} // namespace

class NativeODTConvertGpuTest
    : public BaseTest {
protected:
#ifdef NATRON_HAVE_GPU
    struct Layout {
        int nComps;
        unsigned channelMask;
    };

    // The wrapped kernel against the node's CPU row on RGB and RGBA images, with all and with some
    // of the colour channels.
    void expectKernelMatchesRows(GpuParityRuntime& runtime,
                                 StagedImageEffect& effect,
                                 const std::function<void(const RowIO&)>& row,
                                 float lo,
                                 float hi,
                                 const ParityTolerance& tolerance,
                                 const std::string& label,
                                 int* nCase)
    {
        const Layout layouts[] = { { 3, 0x7 }, { 4, 0xF }, { 4, 0x5 } };
        const int width = 19;
        const int height = 7;

        for (const Layout& layout : layouts) {
            const GpuQuery query = plainQuery(layout.nComps, layout.channelMask);
            ASSERT_TRUE(effect.canRenderOnGpu(query)) << label;
            const std::vector<float> src = testImage(width, height, layout.nComps, (*nCase)++, lo, hi);
            const std::vector<float> want = cpuRows(src, width, height, layout.nComps, layout.channelMask, row);
            GpuParityImage image;
            image.bounds = RectI(0, 0, width, height);
            image.nComps = layout.nComps;
            image.pixels = src;
            const GpuRunResult run = runRenderGpu(runtime, effect, query, std::vector<GpuParityImage>(1, image), nullptr, image.bounds);
            ASSERT_TRUE(run.ok) << label;
            EXPECT_EQ(0u, run.writtenOutside) << label;
            ASSERT_EQ(want.size(), run.pixels.size()) << label;
            const ImageDiff diff = compareImages(want, run.pixels, tolerance);
            EXPECT_EQ(0u, diff.mismatches) << label << ", components " << layout.nComps << ", channels " << layout.channelMask << ": first at float "
                                           << diff.firstMismatchIndex << " in " << src[diff.firstMismatchIndex] << " gpu " << run.pixels[diff.firstMismatchIndex] << " cpu "
                                           << want[diff.firstMismatchIndex];
        }
    }

    // The wrapped render against the node's own render over the parity sources, plain, masked,
    // at mix 0.5 and divided by alpha. `configure` sets the node up for case `i`; it returns false
    // past the last one.
    void expectRenderMatchesCpu(GpuParityRuntime& runtime,
                                const char* pluginId,
                                int major,
                                const std::function<bool(const NodePtr&, int, std::string*)>& configure,
                                const ParityTolerance& tolerance)
    {
        struct Case {
            const char* name;
            bool masked;
            bool inverted;
            double mix;
            bool divide;
        };
        const Case cases[] = {
            { "plain", false, false, 1., false },
            { "mask", true, false, 1., false },
            { "inverted mask", true, true, 1., false },
            { "mix 0.5", false, false, 0.5, false },
            { "masked, mix 0.5, divide by A", true, false, 0.5, true },
        };

        NodePtr source = createNode(QString::fromUtf8(kTestPluginIDParitySource));
        NodePtr mask = createNode(QString::fromUtf8(kTestPluginIDParitySource));
        NodePtr op = createNode(QString::fromUtf8(pluginId), major);
        ASSERT_TRUE(bool(source) && bool(mask) && bool(op));
        setParitySourceOrigin(mask, 8, 4);
        connectNodes(source, op, 0, true);
        int maskInput = -1;
        for (int i = 0; i < op->getNInputs(); ++i) {
            if (op->getInputLabel(i) == "Mask") {
                maskInput = i;
            }
        }
        ASSERT_GE(maskInput, 0);
        connectNodes(mask, op, maskInput, true);
        KnobChannelSelect* maskChannel = dynamic_cast<KnobChannelSelect*>(op->getKnobByName("maskChannel_Mask").get());
        ASSERT_TRUE(maskChannel != NULL);
        maskChannel->set("rgba.A");
        StagedImageEffect* effect = dynamic_cast<StagedImageEffect*>(op->getEffectInstance().get());
        ASSERT_TRUE(effect != NULL);
        KnobChannelSelect* unPremultBy = dynamic_cast<KnobChannelSelect*>(op->getKnobByName(kUnPremultByKnobName).get());
        ASSERT_TRUE(unPremultBy != NULL);

        const RectI window = paritySourceWindow(source, kTime, 0);
        RenderedPlane sourcePlane;
        RenderedPlane maskPlane;
        ASSERT_TRUE(renderRgba(source, window, &sourcePlane));
        ASSERT_TRUE(renderRgba(mask, paritySourceWindow(mask, kTime, 0), &maskPlane));

        int nCase = 0;
        std::string label;
        for (int i = 0; configure(op, i, &label); ++i) {
            for (const Case& c : cases) {
                ASSERT_TRUE(setKnobValues(op, "enableMask_Mask", std::vector<double>(1, c.masked ? 1. : 0.)));
                ASSERT_TRUE(setKnobValues(op, kOfxMaskInvertParamName, std::vector<double>(1, c.inverted ? 1. : 0.)));
                ASSERT_TRUE(setKnobValues(op, kOfxMixParamName, std::vector<double>(1, c.mix)));
                if (c.divide) {
                    unPremultBy->set("rgba.A");
                } else {
                    unPremultBy->setNone();
                }
                const GpuQuery query = queryFor(op);
                ASSERT_TRUE(effect->canRenderOnGpu(query)) << label << " " << c.name;

                RenderedPlane cpu;
                ASSERT_TRUE(renderRgba(op, window, &cpu)) << label << " " << c.name;

                std::vector<GpuParityImage> inputs(1, imageOf(sourcePlane));
                GpuParityImage maskImage = imageOf(maskPlane);
                GpuViewLayout layout;
                if (nCase++ % 2) {
                    inputs[0].layout.padFloats = 16;
                    inputs[0].layout.rowPadFloats = 3;
                    maskImage.layout.padFloats = 5;
                    maskImage.layout.rowPadFloats = 7;
                    layout.padFloats = 8;
                    layout.rowPadFloats = 5;
                    layout.marginLeft = 3;
                    layout.marginBottom = 2;
                    layout.marginRight = 4;
                    layout.marginTop = 1;
                }
                const GpuRunResult run = runRenderGpu(runtime, *effect, query, inputs, query.hasMask ? &maskImage : nullptr, window, layout);
                ASSERT_TRUE(run.ok) << label << " " << c.name;
                EXPECT_EQ(0u, run.writtenOutside) << label << " " << c.name;
                ASSERT_EQ(cpu.pixels.size(), run.pixels.size()) << label << " " << c.name;

                const ImageDiff diff = compareImages(cpu.pixels, run.pixels, tolerance);
                EXPECT_EQ(0u, diff.mismatches) << label << " " << c.name << ": first at float " << diff.firstMismatchIndex << " gpu "
                                               << run.pixels[diff.firstMismatchIndex] << " cpu " << cpu.pixels[diff.firstMismatchIndex];
            }
        }
    }
#endif // NATRON_HAVE_GPU
};

#ifdef NATRON_HAVE_GPU

TEST_F(NativeODTConvertGpuTest, GamutKernelMatchesTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTGAMUTCONVERT), PLUGIN_MAJOR_NATRON_ODTGAMUTCONVERT);
    ASSERT_TRUE(bool(node));
    ODTGamutConvert* effect = dynamic_cast<ODTGamutConvert*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    int nCase = 0;
    for (const GamutCase& c : kGamutCases) {
        ASSERT_TRUE(setGamutCase(node, c));
        const ODTGamutConvertOp::Params params = effect->bakeGamutConvert(kTime, ViewIdx(0));
        expectKernelMatchesRows(*runtime, *effect, [effect, &params](const RowIO& io) { effect->gamutConvertRow(params, io); }, -1.f, 8.f, kGamutGpuTolerance, gamutLabel(c), &nCase);
    }
}

// Every curve both ways: encoders over linear values from -0.1 to 100, decoders over code values
// from -0.1 to 1.2.
TEST_F(NativeODTConvertGpuTest, LogKernelMatchesTheCpuForEveryCurve)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTLOGCONVERT), PLUGIN_MAJOR_NATRON_ODTLOGCONVERT);
    ASSERT_TRUE(bool(node));
    ODTLogConvert* effect = dynamic_cast<ODTLogConvert*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    int nCase = 0;
    for (int curve = 0; curve < CameraColour::kCurveCount; ++curve) {
        for (int decode = 0; decode < 2; ++decode) {
            ASSERT_TRUE(setCurve(node, curve, decode != 0));
            const ODTLogConvertOp::Params params = effect->bakeLogConvert(kTime, ViewIdx(0));
            expectKernelMatchesRows(*runtime, *effect, [effect, &params](const RowIO& io) { effect->logConvertRow(params, io); }, -0.1f, decode ? 1.2f : 100.f, kLogGpuTolerance, curveLabel(curve, decode != 0), &nCase);
        }
    }
}

TEST_F(NativeODTConvertGpuTest, GamutRenderMatchesTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const int count = (int)(sizeof(kGamutCases) / sizeof(kGamutCases[0]));
    expectRenderMatchesCpu(*runtime, PLUGINID_NATRON_ODTGAMUTCONVERT, PLUGIN_MAJOR_NATRON_ODTGAMUTCONVERT, [count](const NodePtr& op, int i, std::string* label) {
        if (i >= count) {
            return false;
        }
        *label = gamutLabel(kGamutCases[i]);
        EXPECT_TRUE(setGamutCase(op, kGamutCases[i])) << *label;

        return true; }, kGamutGpuTolerance);
}

TEST_F(NativeODTConvertGpuTest, LogRenderMatchesTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const struct {
        CameraColour::Curve curve;
        bool decode;
    } curves[] = {
        { CameraColour::Curve::ArriLogC4, false },
        { CameraColour::Curve::SonySLog3, true },
        { CameraColour::Curve::ACEScc, true },
    };
    const int count = (int)(sizeof(curves) / sizeof(curves[0]));
    expectRenderMatchesCpu(*runtime, PLUGINID_NATRON_ODTLOGCONVERT, PLUGIN_MAJOR_NATRON_ODTLOGCONVERT, [&curves, count](const NodePtr& op, int i, std::string* label) {
        if (i >= count) {
            return false;
        }
        *label = curveLabel(static_cast<int>(curves[i].curve), curves[i].decode);
        EXPECT_TRUE(setCurve(op, static_cast<int>(curves[i].curve), curves[i].decode)) << *label;

        return true; }, kLogGpuTolerance);
}

#endif // NATRON_HAVE_GPU

// Gamut in, log encode, log decode and gamut back run as one GPU region and match the CPU frame.
TEST_F(NativeODTConvertGpuTest, ChainRunsAsOneRegion)
{
    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDParitySource));
    NodePtr toCamera = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTGAMUTCONVERT), PLUGIN_MAJOR_NATRON_ODTGAMUTCONVERT);
    NodePtr encode = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTLOGCONVERT), PLUGIN_MAJOR_NATRON_ODTLOGCONVERT);
    NodePtr decode = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTLOGCONVERT), PLUGIN_MAJOR_NATRON_ODTLOGCONVERT);
    NodePtr back = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTGAMUTCONVERT), PLUGIN_MAJOR_NATRON_ODTGAMUTCONVERT);
    ASSERT_TRUE(bool(source) && bool(toCamera) && bool(encode) && bool(decode) && bool(back));
    const std::vector<NodePtr> chain({ toCamera, encode, decode, back });
    connectNodes(source, toCamera, 0, true);
    for (std::size_t i = 1; i < chain.size(); ++i) {
        connectNodes(chain[i - 1], chain[i], 0, true);
    }
    const GamutCase forward = { CameraColour::Gamut::ACEScg, CameraColour::Gamut::ArriWideGamut4, CameraColour::Adaptation::CAT02, false };
    GamutCase inverse = forward;
    inverse.invert = true;
    ASSERT_TRUE(setGamutCase(toCamera, forward));
    ASSERT_TRUE(setCurve(encode, static_cast<int>(CameraColour::Curve::ArriLogC4), false));
    ASSERT_TRUE(setCurve(decode, static_cast<int>(CameraColour::Curve::ArriLogC4), true));
    ASSERT_TRUE(setGamutCase(back, inverse));

    const RectI window = paritySourceWindow(source, kTime, 0);
    const EndToEndResult result = renderEndToEnd(chain, back, window, kTime);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;

    int holding = 0;
    for (const std::vector<NodePtr>& nodes : result.regionNodes) {
        int held = 0;
        for (const NodePtr& node : chain) {
            if (std::find(nodes.begin(), nodes.end(), node) != nodes.end()) {
                ++held;
            }
        }
        if (held > 0) {
            ++holding;
            EXPECT_EQ((int)chain.size(), held);
        }
    }
    EXPECT_EQ(1, holding);

    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, kLogGpuTolerance);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex;
}
