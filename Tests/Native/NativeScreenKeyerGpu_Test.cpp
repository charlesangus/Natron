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

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "Tests/BaseTest.h"
#include "Tests/Native/NativeGpuParity.h"
#include "Tests/NativeParity.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Keyer/ScreenKeyer.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

const char* const kViewIds[] = { "source", "sourceAlpha", "screenMatte", "insideMask", "outsideMask", "combinedMatte", "status", "intermediateResult", "finalResult" };
const int kViewCount = (int)(sizeof(kViewIds) / sizeof(kViewIds[0]));

const char* const kSpatialKnobs[] = {
    kScreenKeyerParamScreenPreblur,
    kScreenKeyerParamClipRollback,
    kScreenKeyerParamScreenDilate,
    kScreenKeyerParamScreenSoftness,
    kScreenKeyerParamScreenDespotBlack,
    kScreenKeyerParamScreenDespotWhite,
};

// The colour knob holds at most DBL_MAX, which the node reads as a float infinity.
const double kInfinite = DBL_MAX;

struct ProblemPixel {
    const char* name;
    double rgba[4];
};

// NaN comes from the parity source's non-finite region instead: a knob does not keep a NaN.
const ProblemPixel kProblemPixels[] = {
    { "infinite red", { kInfinite, 0.5, 0.2, 1. } },
    { "negative infinite green", { 0.3, -kInfinite, 0.2, 1. } },
    { "infinite green", { 0.2, kInfinite, 0.1, 1. } },
    { "infinite white", { kInfinite, kInfinite, kInfinite, 1. } },
    { "negative infinite white", { -kInfinite, -kInfinite, -kInfinite, 1. } },
    { "infinite alpha", { 0.3, 0.6, 0.2, kInfinite } },
    { "float max white", { FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX } },
    { "float max opposed", { FLT_MAX, 0., -FLT_MAX, 0.5 } },
    { "float max green", { 0., FLT_MAX, -FLT_MAX, 1. } },
    { "float max blue", { -FLT_MAX, -FLT_MAX, FLT_MAX, 1. } },
    { "negative float max", { -FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX } },
};

// The tolerance takes any value where the reference is infinite, so NaN and the infinities are
// compared on their own: the same class, and the same sign for an infinity, at every sample.
std::size_t
nonFiniteMismatches(const std::vector<float>& reference,
                    const std::vector<float>& other)
{
    std::size_t count = 0;
    for (std::size_t i = 0; (i < reference.size()) && (i < other.size()); ++i) {
        const float a = reference[i];
        const float b = other[i];
        const bool same = (std::isnan(a) == std::isnan(b)) && (std::isinf(a) == std::isinf(b)) && (!std::isinf(a) || (a == b));
        count += same ? 0 : 1;
    }

    return count;
}

#ifdef NATRON_HAVE_GPU
// Small enough that every pass of the frame spans several command buffers.
constexpr std::uint64_t kAbortBatchWork = 1ull << 12;
#endif

} // namespace

class NativeScreenKeyerGpuTest
    : public BaseTest {
protected:
    // A keyer on a parity source, with every spatial step off and clip points that leave a
    // partial matte on both sides.
    NodePtr makeKeyer(NodePtr* source)
    {
        *source = createNode(QString::fromUtf8(kTestPluginIDParitySource));

        return keyerOn(*source);
    }

    // makeKeyer()'s keyer on the given source.
    NodePtr keyerOn(const NodePtr& source)
    {
        NodePtr keyer = createNode(QString::fromUtf8(PLUGINID_NATRON_SCREENKEYER), PLUGIN_MAJOR_NATRON_SCREENKEYER);

        EXPECT_TRUE(bool(source) && bool(keyer));
        if (!source || !keyer) {
            return keyer;
        }
        connectNodes(source, keyer, kScreenKeyerInputSource, true);
        for (const char* name : kSpatialKnobs) {
            EXPECT_TRUE(setKnobValues(keyer, name, { 0. }));
        }
        EXPECT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenColor, { 0.2, 0.7, 0.3 }));
        EXPECT_TRUE(setKnobValues(keyer, kScreenKeyerParamClipBlack, { 0.15 }));
        EXPECT_TRUE(setKnobValues(keyer, kScreenKeyerParamClipWhite, { 0.85 }));

        return keyer;
    }

    // A parity source with its pattern moved to (x, y), so it covers part of the keyer's window.
    NodePtr makeShiftedSource(int x,
                              int y,
                              const char* componentsID = "rgba")
    {
        NodePtr node = createNode(QString::fromUtf8(kTestPluginIDParitySource));

        EXPECT_TRUE(bool(node));
        if (node) {
            setParitySourceOrigin(node, x, y);
            setParitySourceComponents(node, componentsID);
        }

        return node;
    }

    // A Screen and both masks over parts of the window, the masks read by luminance and alpha.
    void connectFurtherInputs(const NodePtr& keyer)
    {
        NodePtr screen = makeShiftedSource(8, 4);
        NodePtr inside = makeShiftedSource(-3, 5);
        NodePtr outside = makeShiftedSource(5, -7, "alpha");
        ASSERT_TRUE(bool(screen) && bool(inside) && bool(outside));
        connectNodes(screen, keyer, kScreenKeyerInputScreen, true);
        connectNodes(inside, keyer, kScreenKeyerInputInsideMask, true);
        connectNodes(outside, keyer, kScreenKeyerInputOutsideMask, true);
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamInsideComponent, "luminance"));
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamOutsideComponent, "alpha"));
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamInsideReplace, "softColor"));
    }

    // The source's region of definition, or that region shrunk by inset on every side.
    RectI windowOf(const NodePtr& source,
                   int inset)
    {
        const RectI rod = paritySourceWindow(source, kTime, 0);

        return RectI(rod.x1 + inset, rod.y1 + inset, rod.x2 - inset, rod.y2 - inset);
    }

    // Renders the keyer through the scheduler on the GPU and on the CPU over window and expects the
    // two within tolerance, the keyer having run on the device.
    void expectParity(const NodePtr& keyer,
                      const RectI& window,
                      const ParityTolerance& tolerance,
                      const std::string& name)
    {
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ keyer }), keyer, window, kTime);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << name << ": " << result.error;
        EXPECT_TRUE(result.ranInRegion(keyer)) << name;
        EXPECT_EQ(1u, result.gpuTasksPerNode.count(keyer->getScriptName_mt_safe())) << name << ": the keyer fell back to the CPU";

        ASSERT_EQ(result.cpu.size(), result.gpu.size()) << name;
        const ImageDiff diff = compareImages(result.cpu, result.gpu, tolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        EXPECT_EQ(0u, diff.mismatches) << name << ": " << describeGpuMismatch(result, std::vector<float>(), tolerance);
    }

    // expectParity() with the arithmetic tolerance, NaN and the infinities also matched by class.
    void expectProblemParity(const NodePtr& keyer,
                             const RectI& window,
                             const std::string& name)
    {
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ keyer }), keyer, window, kTime);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << name << ": " << result.error;
        EXPECT_TRUE(result.ranInRegion(keyer)) << name;
        EXPECT_EQ(1u, result.gpuTasksPerNode.count(keyer->getScriptName_mt_safe())) << name << ": the keyer fell back to the CPU";

        ASSERT_EQ(result.cpu.size(), result.gpu.size()) << name;
        const ParityTolerance tolerance = ParityTolerance::arithmetic();
        const ImageDiff diff = compareImages(result.cpu, result.gpu, tolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        EXPECT_EQ(0u, diff.mismatches) << name << ": " << describeGpuMismatch(result, std::vector<float>(), tolerance);
        EXPECT_EQ(0u, nonFiniteMismatches(result.cpu, result.gpu)) << name << ": " << describeGpuMismatch(result, std::vector<float>(), tolerance);
    }
};

// Every view with the spatial steps off, the Screen and both masks connected.
TEST_F(NativeScreenKeyerGpuTest, ViewsMatchTheCpu)
{
    for (int view = 0; view < kViewCount; ++view) {
        NodePtr source;
        NodePtr keyer = makeKeyer(&source);
        ASSERT_TRUE(bool(source) && bool(keyer));
        connectFurtherInputs(keyer);
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamView, kViewIds[view]));
        if (HasFatalFailure()) {
            return;
        }
        expectParity(keyer, windowOf(source, 0), ParityTolerance::arithmetic(), kViewIds[view]);
    }
}

// The Source alpha modes and the unpremultiplied result, over the final result.
TEST_F(NativeScreenKeyerGpuTest, SourceAlphaAndUnpremultiplyMatchTheCpu)
{
    const char* const alphas[] = { "ignore", "addToInsideMask", "normal" };
    for (const char* alpha : alphas) {
        for (int unpremultiply = 0; unpremultiply < 2; ++unpremultiply) {
            NodePtr source;
            NodePtr keyer = makeKeyer(&source);
            ASSERT_TRUE(bool(source) && bool(keyer));
            connectFurtherInputs(keyer);
            ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamSourceAlpha, alpha));
            ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamUnpremultiplyResult, { (double)unpremultiply }));
            ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamScreenReplace, "softColor"));
            ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamUseAlphaBiasForDespill, { 0. }));
            ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamDespillBias, { 0.9, 1.1, 1. }));
            if (HasFatalFailure()) {
                return;
            }
            expectParity(keyer, windowOf(source, 0), ParityTolerance::arithmetic(), std::string(alpha) + (unpremultiply ? ", unpremultiplied" : ""));
        }
    }
}

// Each spatial step alone, on the full window, where the buffer reaches past the Source, and on
// an inner one, where it reads the Source over its reach.
TEST_F(NativeScreenKeyerGpuTest, SpatialStepsMatchTheCpu)
{
    struct Step {
        const char* name;
        const char* knob;
        double value;
    };
    const Step steps[] = {
        { "preblur", kScreenKeyerParamScreenPreblur, 4. },
        { "rollback 2", kScreenKeyerParamClipRollback, 2. },
        { "rollback 0.5", kScreenKeyerParamClipRollback, 0.5 },
        { "rollback 2.5", kScreenKeyerParamClipRollback, 2.5 },
        { "despot black 2", kScreenKeyerParamScreenDespotBlack, 2. },
        { "despot white 4", kScreenKeyerParamScreenDespotWhite, 4. },
        { "dilate 1.5", kScreenKeyerParamScreenDilate, 1.5 },
        { "dilate -2.5", kScreenKeyerParamScreenDilate, -2.5 },
        { "dilate 0.25", kScreenKeyerParamScreenDilate, 0.25 },
        { "softness", kScreenKeyerParamScreenSoftness, 3. },
    };
    const int insets[2] = { 0, 6 };
    for (const Step& step : steps) {
        for (int inset : insets) {
            NodePtr source;
            NodePtr keyer = makeKeyer(&source);
            ASSERT_TRUE(bool(source) && bool(keyer));
            connectFurtherInputs(keyer);
            ASSERT_TRUE(setKnobValues(keyer, step.knob, { step.value }));
            if (HasFatalFailure()) {
                return;
            }
            expectParity(keyer, windowOf(source, inset), ParityTolerance::iir(), std::string(step.name) + ", inset " + std::to_string(inset));
        }
    }
}

// Every spatial step together, over the screen matte and the final result.
TEST_F(NativeScreenKeyerGpuTest, AllSpatialStepsMatchTheCpu)
{
    const char* const views[] = { "screenMatte", "finalResult" };
    for (const char* view : views) {
        NodePtr source;
        NodePtr keyer = makeKeyer(&source);
        ASSERT_TRUE(bool(source) && bool(keyer));
        connectFurtherInputs(keyer);
        ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamView, view));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenPreblur, { 2. }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamClipRollback, { 1.5 }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenDespotBlack, { 1. }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenDespotWhite, { 3. }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenDilate, { -1.5 }));
        ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenSoftness, { 2. }));
        if (HasFatalFailure()) {
            return;
        }
        expectParity(keyer, windowOf(source, 0), ParityTolerance::iir(), std::string("all steps, ") + view);
        expectParity(keyer, windowOf(source, 5), ParityTolerance::iir(), std::string("all steps, inner window, ") + view);
    }
}

// The host mask and mix over a key with a spatial step.
TEST_F(NativeScreenKeyerGpuTest, HostMaskAndMixMatchTheCpu)
{
    NodePtr source;
    NodePtr keyer = makeKeyer(&source);
    NodePtr mask = makeShiftedSource(-6, 10);
    ASSERT_TRUE(bool(source) && bool(keyer) && bool(mask));
    connectFurtherInputs(keyer);
    connectNodes(mask, keyer, kScreenKeyerInputMask, true);
    KnobChannelSelect* maskChannel = dynamic_cast<KnobChannelSelect*>(keyer->getKnobByName("maskChannel_Mask").get());
    ASSERT_TRUE(maskChannel != NULL);
    maskChannel->set("rgba.A");
    ASSERT_TRUE(setKnobValues(keyer, "enableMask_Mask", { 1. }));
    ASSERT_TRUE(setKnobValues(keyer, kOfxMixParamName, { 0.5 }));
    ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenSoftness, { 2. }));
    expectParity(keyer, windowOf(source, 0), ParityTolerance::iir(), "mask, mix 0.5");
}

// A black screen keys nothing even at a gain that reads as infinity, where gain times the zero
// screen amount would otherwise be NaN.
TEST_F(NativeScreenKeyerGpuTest, BlackScreenAtInfiniteGainKeysNothing)
{
    NodePtr source;
    NodePtr keyer = makeKeyer(&source);
    ASSERT_TRUE(bool(source) && bool(keyer));
    ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenColor, { 0., 0., 0. }));
    ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenGain, { 1e39 }));
    ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamView, "screenMatte"));

    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ keyer }), keyer, windowOf(source, 0), kTime);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(keyer->getScriptName_mt_safe())) << "the keyer fell back to the CPU";
    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    ASSERT_FALSE(result.gpu.empty());
    int wrong = 0;
    for (std::size_t i = 0; i < result.gpu.size(); ++i) {
        if (((result.gpu[i] != 1.f) || (result.cpu[i] != 1.f)) && (++wrong <= 10)) {
            ADD_FAILURE() << "sample " << i << ": gpu " << result.gpu[i] << ", cpu " << result.cpu[i];
        }
    }
    EXPECT_EQ(0, wrong);
}

// Infinite, float max and NaN Source pixels key on the GPU as on the CPU: the final result with
// its defaults, without inside replace and premultiplied, and the screen matte.
TEST_F(NativeScreenKeyerGpuTest, ProblemPixelsMatchTheCpu)
{
    const std::string configs[] = { "final result", "no inside replace, premultiplied", "screen matte" };
    for (const std::string& config : configs) {
        NodePtr parity;
        NodePtr parityKeyer = makeKeyer(&parity);
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);
        NodePtr constantKeyer = keyerOn(constant);
        ASSERT_TRUE(bool(parity) && bool(parityKeyer) && bool(constant) && bool(constantKeyer));
        setParitySourceNonFinite(parity, RectI(10, 8, 22, 18));
        for (const NodePtr& keyer : { parityKeyer, constantKeyer }) {
            if (config == configs[1]) {
                ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamInsideReplace, "none"));
                ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamUnpremultiplyResult, { 0. }));
            } else if (config == configs[2]) {
                ASSERT_TRUE(setKnobValue(keyer, kScreenKeyerParamView, "screenMatte"));
            }
        }
        expectProblemParity(parityKeyer, windowOf(parity, 0), config + ", parity source");
        for (const ProblemPixel& p : kProblemPixels) {
            ASSERT_TRUE(setKnobValues(constant, kConstantParamColor, std::vector<double>(p.rgba, p.rgba + 4)));
            expectProblemParity(constantKeyer, RectI(0, 0, 8, 8), config + ", " + p.name);
        }
    }
}

#ifdef NATRON_HAVE_GPU
// Every pass is charged on its own, so an abort after the first command buffer stops the frame
// within the next one and leaves no pool buffer held.
TEST_F(NativeScreenKeyerGpuTest, AbortStopsBetweenPasses)
{
    NodePtr source;
    NodePtr keyer = makeKeyer(&source);
    ASSERT_TRUE(bool(source) && bool(keyer));
    connectFurtherInputs(keyer);
    ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenPreblur, { 2. }));
    ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamClipRollback, { 1.5 }));
    ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenDespotBlack, { 1. }));
    ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenDilate, { 1.5 }));
    ASSERT_TRUE(setKnobValues(keyer, kScreenKeyerParamScreenSoftness, { 2. }));
    // The same frame renders on the device when it is not stopped.
    expectParity(keyer, windowOf(source, 0), ParityTolerance::iir(), "abort settings");
    if (HasFatalFailure()) {
        return;
    }
    const AbortedFrameResult result = renderAbortedFrame(std::vector<NodePtr>({ keyer }), keyer, windowOf(source, 0), kTime, kAbortBatchWork, 1);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.error.empty()) << result.error;
    EXPECT_TRUE(result.fired);
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, result.code);
    EXPECT_LE(result.batchesAfterAbort, 1) << "work ran past the command buffer the abort fell in";
    EXPECT_EQ(result.liveBefore, result.liveAfter) << "the aborted frame still holds pool buffers";
}
#endif // NATRON_HAVE_GPU
