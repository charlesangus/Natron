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
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/GpuPlacement.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/BokehKnobs.h"
#include "Engine/Nodes/Filter/FrontFilterKnobs.h"
#include "Engine/Nodes/Filter/LensTableCache.h"
#include "Engine/Nodes/Filter/ZDefocus.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/AppManager.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// The window every case renders: the project format, which is the parity source's.
const RectI kWindow(0, 0, kParitySourceWidth, kParitySourceHeight);

// The CPU/GPU parity bound. Each occlusion group is laid over the ones behind it, so a pixel
// carries the float roundings of every layer's gather where the CPU sums its rows in double; and
// the GPU evaluates the circle of confusion in float, which may tip a pixel's tent weight slightly.
const ParityTolerance kZDefocusTolerance = ParityTolerance::make(1e-4, 1e-3);

// Whether the Result output renders on the GPU; each case of it then expects no CPU fallback.
const bool kResultOnGpu = true;

// A Max Size whose bokeh, twice as wide as tall, reaches 300 px across.
const double kWideHaloSize = 300.;
// A halo the tests check the GPU gathers beyond.
const int kWideHalo = 256;

// The frame of the opt-in 4K cases, and their Max Size.
const int kFourKWidth = 3840;
const int kFourKHeight = 2160;
const double kFourKMaxSize = 256.;

// The 4K cases take minutes on a real device, so they run only when asked for.
bool
fourKRequested()
{
    const char* v = std::getenv("NATRON_ZDEFOCUS_4K");

    return v && (std::string(v) == "1");
}

// The parity source cells that place exact depths.
const int kDepthCells = (kParitySourceWidth / kParitySourceCellSize) * (kParitySourceHeight / kParitySourceCellSize);

// Depths on either side of the focal plane of makeZDefocus(), each well out of focus.
const float kNearDepth = 0.1f;
const float kFarDepth = 0.9f;

// The depth of every parity source cell: nearDepth where `near` holds at a canonical position,
// farDepth elsewhere, each cell the mean of 4x4 samples across it so that a slanted edge's cells
// hold depths between the two, as a renderer's averaged depth does.
std::vector<float>
cellDepths(float nearDepth,
           float farDepth,
           const std::function<bool(double x, double y)>& near)
{
    const int columns = kParitySourceWidth / kParitySourceCellSize;
    std::vector<float> depths((std::size_t)kDepthCells, farDepth);

    for (int cell = 0; cell < kDepthCells; ++cell) {
        const double x0 = (double)(cell % columns) * kParitySourceCellSize;
        const double y0 = (double)(cell / columns) * kParitySourceCellSize;
        double sum = 0.;
        for (int j = 0; j < 4; ++j) {
            for (int i = 0; i < 4; ++i) {
                const double x = x0 + (i + 0.5) * kParitySourceCellSize / 4.;
                const double y = y0 + (j + 0.5) * kParitySourceCellSize / 4.;
                sum += near(x, y) ? nearDepth : farDepth;
            }
        }
        depths[(std::size_t)cell] = (float)(sum / 16.);
    }

    return depths;
}

// A card turned 20 degrees in front of the far depth, its edges averaged across their cells.
std::vector<float>
slantedCardDepths()
{
    const double angle = 20. * 3.14159265358979323846 / 180.;

    return cellDepths(kNearDepth, kFarDepth, [angle](double x, double y) {
        const double u = (x - 30.) * std::cos(angle) + (y - 24.) * std::sin(angle);
        const double v = (y - 24.) * std::cos(angle) - (x - 30.) * std::sin(angle);
        return (std::abs(u) <= 14.) && (std::abs(v) <= 9.);
    });
}

// A blurred foreground card over a background on the focal plane.
std::vector<float>
blurredCardDepths()
{
    return cellDepths(kNearDepth, 0.5f, [](double x, double y) {
        return (x >= 12.) && (x < 36.) && (y >= 10.) && (y < 30.);
    });
}

// A vertical depth step, the left at the near depth and the right at the far one.
std::vector<float>
depthStepDepths()
{
    return cellDepths(kNearDepth, kFarDepth, [](double x, double) {
        return x < 30.;
    });
}

GpuQuery
eligibleQuery()
{
    GpuQuery q;
    q.time = kTime;
    q.nComps = 4;
    q.bitDepth = eImageBitDepthFloat;

    return q;
}

std::string
extraChannel(const char* channel)
{
    return std::string(kParitySourceExtraLayerID) + "." + channel;
}

bool
setDepthChannel(const NodePtr& node,
                const std::string& channel)
{
    KnobChannelSelectPtr knob = std::dynamic_pointer_cast<KnobChannelSelect>(node->getKnobByName(kZDefocusParamDepth));

    EXPECT_TRUE(bool(knob));
    if (!knob) {
        return false;
    }
    knob->set(channel);

    return true;
}

// Sets the FFT gather's mode for both devices, and puts it back on leaving the scope.
class FftModeGuard {
public:
    explicit FftModeGuard(ZDefocusFftMode mode)
        : _mode(ZDefocus::fftMode())
    {
        ZDefocus::setFftMode(mode);
    }

    ~FftModeGuard() { ZDefocus::setFftMode(_mode); }

    FftModeGuard(const FftModeGuard&) = delete;
    FftModeGuard& operator=(const FftModeGuard&) = delete;

private:
    const ZDefocusFftMode _mode;
};

// Sets whether both devices' run gathers read a traced kernel's exact weights, and puts it back on
// leaving the scope.
class ExactTracedRunsGuard {
public:
    explicit ExactTracedRunsGuard(bool exact)
        : _exact(ZDefocus::exactTracedRuns())
    {
        ZDefocus::setExactTracedRuns(exact);
    }

    ~ExactTracedRunsGuard() { ZDefocus::setExactTracedRuns(_exact); }

    ExactTracedRunsGuard(const ExactTracedRunsGuard&) = delete;
    ExactTracedRunsGuard& operator=(const ExactTracedRunsGuard&) = delete;

private:
    const bool _exact;
};

// Sets the bytes of traced runs a GPU frame's run table may hold, and the CPU's run gather to the
// exact weights the GPU's FFT reads, and puts both back on leaving the scope.
class RunTableBudgetGuard {
public:
    explicit RunTableBudgetGuard(std::uint64_t bytes)
        : _bytes(ZDefocus::gpuRunTableBudget())
        , _exact(ZDefocus::exactTracedRuns())
    {
        ZDefocus::setGpuRunTableBudget(bytes);
        ZDefocus::setExactTracedRuns(true);
    }

    ~RunTableBudgetGuard()
    {
        ZDefocus::setGpuRunTableBudget(_bytes);
        ZDefocus::setExactTracedRuns(_exact);
    }

    RunTableBudgetGuard(const RunTableBudgetGuard&) = delete;
    RunTableBudgetGuard& operator=(const RunTableBudgetGuard&) = delete;

private:
    const std::uint64_t _bytes;
    const bool _exact;
};

// Sets the bytes one GPU FFT traced build may hold, and puts it back on leaving the scope.
class FftBuildBudgetGuard {
public:
    explicit FftBuildBudgetGuard(std::uint64_t bytes)
        : _bytes(ZDefocus::gpuFftBuildBudget())
    {
        ZDefocus::setGpuFftBuildBudget(bytes);
    }

    ~FftBuildBudgetGuard() { ZDefocus::setGpuFftBuildBudget(_bytes); }

    FftBuildBudgetGuard(const FftBuildBudgetGuard&) = delete;
    FftBuildBudgetGuard& operator=(const FftBuildBudgetGuard&) = delete;

private:
    const std::uint64_t _bytes;
};

// Sets the bytes a traced GPU gather's buffers may take before its per-cell work, and puts it
// back on leaving the scope.
class WorkEstimateBudgetGuard {
public:
    explicit WorkEstimateBudgetGuard(std::uint64_t bytes)
        : _bytes(ZDefocus::gpuWorkEstimateBudget())
    {
        ZDefocus::setGpuWorkEstimateBudget(bytes);
    }

    ~WorkEstimateBudgetGuard() { ZDefocus::setGpuWorkEstimateBudget(_bytes); }

    WorkEstimateBudgetGuard(const WorkEstimateBudgetGuard&) = delete;
    WorkEstimateBudgetGuard& operator=(const WorkEstimateBudgetGuard&) = delete;

private:
    const std::uint64_t _bytes;
};

// Sets the widest piece of a kernel one GPU transform convolves, and puts it back on leaving the
// scope.
class FftKernelPieceGuard {
public:
    explicit FftKernelPieceGuard(int taps)
        : _taps(ZDefocus::gpuFftKernelPiece())
    {
        ZDefocus::setGpuFftKernelPiece(taps);
    }

    ~FftKernelPieceGuard() { ZDefocus::setGpuFftKernelPiece(_taps); }

    FftKernelPieceGuard(const FftKernelPieceGuard&) = delete;
    FftKernelPieceGuard& operator=(const FftKernelPieceGuard&) = delete;

private:
    const int _taps;
};

#ifdef NATRON_HAVE_GPU
// Sets the work every command buffer ends at, and removes it on leaving the scope.
class BatchWorkGuard {
public:
    explicit BatchWorkGuard(std::uint64_t work)
    {
        gpu::GpuRecordContext::setBatchWorkForTests(work);
    }

    ~BatchWorkGuard() { gpu::GpuRecordContext::setBatchWorkForTests(0); }

    BatchWorkGuard(const BatchWorkGuard&) = delete;
    BatchWorkGuard& operator=(const BatchWorkGuard&) = delete;
};
#endif

// Turns the GPU's run table estimate off, and back on leaving the scope.
class NoRunTableEstimateGuard {
public:
    NoRunTableEstimateGuard()
        : _on(ZDefocus::gpuRunTableEstimates())
    {
        ZDefocus::setGpuRunTableEstimates(false);
    }

    ~NoRunTableEstimateGuard() { ZDefocus::setGpuRunTableEstimates(_on); }

    NoRunTableEstimateGuard(const NoRunTableEstimateGuard&) = delete;
    NoRunTableEstimateGuard& operator=(const NoRunTableEstimateGuard&) = delete;

private:
    const bool _on;
};

// Makes the GPU round traced kernels in single precision, as a device without shaderFloat64 does,
// and puts it back on leaving the scope.
class GpuRoundSinglePrecisionGuard {
public:
    GpuRoundSinglePrecisionGuard()
        : _single(ZDefocus::gpuRoundSinglePrecision())
    {
        ZDefocus::setGpuRoundSinglePrecision(true);
    }

    ~GpuRoundSinglePrecisionGuard() { ZDefocus::setGpuRoundSinglePrecision(_single); }

    GpuRoundSinglePrecisionGuard(const GpuRoundSinglePrecisionGuard&) = delete;
    GpuRoundSinglePrecisionGuard& operator=(const GpuRoundSinglePrecisionGuard&) = delete;

private:
    const bool _single;
};

// The host builds no traced kernel but the probe of each blurred slice and group the last GPU
// recording chose a gather with, and the device rounded the run slices' kernels itself.
void
expectOnlyProbesOnTheHost(const std::string& name)
{
    const std::vector<ZDefocusSliceChoice> choices = ZDefocus::lastGpuSliceChoices();
    EXPECT_LE(ZDefocus::lastGpuHostKernels(), ZDefocus::lastGpuProbeKernels()) << name;
    EXPECT_LE(ZDefocus::lastGpuProbeKernels(), (std::uint64_t)choices.size()) << name;
    const bool anyRuns = std::any_of(choices.begin(), choices.end(), [](const ZDefocusSliceChoice& c) { return !c.byFft; });
    if (anyRuns) {
        EXPECT_GT(ZDefocus::lastGpuRoundedKernels(), 0u) << name << ": no run slice's kernel was rounded on the GPU";
        EXPECT_FALSE(ZDefocus::lastGpuRoundVariant().empty()) << name;
    }
}

} // namespace

class NativeZDefocusGpuTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeZDefocusGpu64x48", 1.));
        // In Auto the GPU gathers every traced kernel past a few pixels by FFT over its exact
        // weights, where the CPU's cost choice may gather the same slice over the runs Kernel
        // Precision rounds. That rounding keeps a kernel's moments, not each pixel, so no pixel
        // bound covers it: both devices' run gathers read the exact weights instead, which leaves
        // the parity bound to the devices' float sums.
        _exactBefore = ZDefocus::exactTracedRuns();
        ZDefocus::setExactTracedRuns(true);
    }

    void TearDown() OVERRIDE
    {
        ZDefocus::setExactTracedRuns(_exactBefore);
        BaseTest::TearDown();
    }

    bool _exactBefore = false;

    // The parity source with its extra layer, whose red channel is the depth.
    NodePtr makeParitySource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_TRUE(bool(source));
        if (source) {
            setParitySourceExtraLayer(source, true);
            setParitySourceOrigin(source, 0, 0);
        }

        return source;
    }

    // A Constant of `color` over the canonical rectangle `extent`.
    NodePtr makeConstant(const RectI& extent,
                         const std::vector<double>& color)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);

        EXPECT_TRUE(bool(constant));
        if (constant) {
            EXPECT_TRUE(setKnobValue(constant, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamBottomLeft, { (double)extent.x1, (double)extent.y1 }));
            EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamSize, { (double)extent.width(), (double)extent.height() }));
            EXPECT_TRUE(setKnobValues(constant, kConstantParamColor, color));
        }

        return constant;
    }

    // Each step of classes at the first depth of it and the one below.
    static std::vector<float> stepDepths(const ZDefocusDepthClasses& classes)
    {
        std::vector<float> depths;
        for (uint32_t start : classes.starts) {
            depths.push_back(std::bit_cast<float>(start - 1u));
            depths.push_back(std::bit_cast<float>(start));
        }

        return depths;
    }

    // A ZDefocus of `source` reading its depth from spec.R, focused at 0.5 with a manual size.
    NodePtr makeZDefocus(const NodePtr& source)
    {
        NodePtr zdefocus = createNode(QString::fromUtf8(PLUGINID_NATRON_ZDEFOCUS), PLUGIN_MAJOR_NATRON_ZDEFOCUS);

        EXPECT_TRUE(bool(zdefocus));
        if (!zdefocus) {
            return zdefocus;
        }
        if (source) {
            connectNodes(source, zdefocus, kZDefocusInputSource, true);
        }
        EXPECT_TRUE(setDepthChannel(zdefocus, extraChannel("R")));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalPlane, { 0.5 }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamSize, { 9. }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 16. }));

        return zdefocus;
    }

    // Traces zdefocus through the database's Double-Gauss 50 mm at 50 mm f/2 on a 32 mm film back,
    // depths in distance, at High quality or Draft.
    bool setTracedDoubleGauss(const NodePtr& zdefocus,
                              bool high)
    {
        return setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)) && setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)) && setKnobValues(zdefocus, kZDefocusParamFocalLength, { 50. }) && setKnobValues(zdefocus, kZDefocusParamFStop, { 2. }) && setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 32. }) && setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(high ? kZDefocusParamLensQualityHigh : kZDefocusParamLensQualityDraft)) && setKnobValue(zdefocus, "lensModel", std::string("database")) && setKnobValue(zdefocus, "lens", std::string("Classic Designs/dgauss50"));
    }

    // A ZDefocus of the parity source traced as setTracedDoubleGauss() does, its lens's colour on,
    // the depth the colour plane's red in four layers. With the source's extra layer, which the GPU
    // defocuses in a recording of its own, and the automatic layers, High quality's cells took a
    // software device past the frame watchdog's minute.
    NodePtr makeTracedParityZDefocus(bool high)
    {
        NodePtr source = makeParitySource();
        NodePtr zdefocus = makeZDefocus(source);
        if (!source || !zdefocus) {
            return NodePtr();
        }
        setParitySourceExtraLayer(source, false);
        EXPECT_TRUE(setDepthChannel(zdefocus, std::string(kNatronColorViewRGBA) + ".R"));
        EXPECT_TRUE(setTracedDoubleGauss(zdefocus, high));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamLensColour, { 1. }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 4. }));

        return zdefocus;
    }

    static ZDefocus* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<ZDefocus*>(node->getEffectInstance().get()) : NULL;
    }

    // Whether zdefocus's output at kTime is one the GPU renders.
    static bool rendersOnGpu(const NodePtr& zdefocus)
    {
        const ZDefocus* effect = effectOf(zdefocus);

        return kResultOnGpu || !effect || !effect->getParams(kTime, ViewIdx(0)).gathers();
    }

    // `box` of `color` over `under`.
    NodePtr makeBoxOver(const NodePtr& under,
                        const RectI& box,
                        const std::vector<double>& color)
    {
        NodePtr inside = makeConstant(box, color);
        setBlackOutside(inside, true);
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);

        EXPECT_TRUE(bool(under) && bool(inside) && bool(merge));
        if (!under || !inside || !merge) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValue(merge, kNativeMergeParamOperation, std::string("over")));
        connectNodes(under, merge, 0, true);
        connectNodes(inside, merge, 1, true);

        return merge;
    }

    // An RGB aperture map: red on the left, blue on the right and a green square in the middle.
    NodePtr makeApertureMap()
    {
        NodePtr map = makeConstant(RectI(0, 0, 32, 32), { 1., 0.2, 0.2, 1. });
        map = makeBoxOver(map, RectI(16, 0, 32, 32), { 0.2, 0.2, 1., 1. });

        return makeBoxOver(map, RectI(10, 10, 22, 22), { 0.2, 1., 0.2, 1. });
    }

    // Clear glass with smudges of different density.
    NodePtr makeDirtFilter()
    {
        NodePtr dirt = makeConstant(RectI(0, 0, 48, 48), { 1., 1., 1., 1. });
        dirt = makeBoxOver(dirt, RectI(6, 8, 15, 17), { 0.3, 0.3, 0.3, 1. });
        dirt = makeBoxOver(dirt, RectI(30, 12, 37, 19), { 0.5, 0.5, 0.5, 1. });

        return makeBoxOver(dirt, RectI(18, 28, 28, 38), { 0.2, 0.2, 0.2, 1. });
    }

    // A kernel whose alpha is 0.2 with a solid middle.
    NodePtr makeKernelImage()
    {
        return makeBoxOver(makeConstant(RectI(0, 0, 11, 11), { 1., 1., 1., 0.2 }), RectI(3, 3, 8, 8), { 1., 1., 1., 1. });
    }

    // Renders zdefocus on the GPU and on the CPU over the window at mipmapLevel and expects the two
    // within the tolerance with ZDefocus run on the device. gpu, when given, receives the GPU
    // render, and stays empty when no GPU is available. False when nothing was compared.
    bool expectParity(const NodePtr& zdefocus,
                      const std::string& name,
                      std::vector<float>* gpu = NULL,
                      unsigned mipmapLevel = 0)
    {
        const RectI window(kWindow.x1 >> mipmapLevel, kWindow.y1 >> mipmapLevel, kWindow.x2 >> mipmapLevel, kWindow.y2 >> mipmapLevel);
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, window, kTime, GpuContextReady(), GpuFrameDone(), mipmapLevel);
        if (result.skipped) {
            return false;
        }
        EXPECT_TRUE(result.ok) << name << ": " << result.error;
        if (!result.ok) {
            return false;
        }
        if (rendersOnGpu(zdefocus)) {
            EXPECT_TRUE(result.ranInRegion(zdefocus)) << name;
            EXPECT_EQ(1u, result.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << name << ": the region fell back to the CPU";
            EXPECT_TRUE(result.cpuFallbackReasons.empty()) << name;
        } else {
            EXPECT_EQ(0u, result.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << name << ": the Result output ran on the GPU";
        }

        EXPECT_EQ(result.cpu.size(), result.gpu.size()) << name;
        if (result.cpu.size() != result.gpu.size()) {
            return false;
        }
        const ImageDiff diff = compareImages(result.cpu, result.gpu, kZDefocusTolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        EXPECT_EQ(0u, diff.mismatches) << name << ": first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
        if (gpu) {
            *gpu = result.gpu;
        }

        return true;
    }

    // A ZDefocus of the parity source whose depth is the colour plane's red, set to depths per cell,
    // with or without the source's extra layer, which the GPU defocuses in a recording of its own.
    NodePtr makeCellDepthZDefocus(const std::vector<float>& depths,
                                  bool extraLayer = true)
    {
        NodePtr source = makeParitySource();
        NodePtr zdefocus = makeZDefocus(source);

        if (!source || !zdefocus) {
            return NodePtr();
        }
        setParitySourceExtraLayer(source, extraLayer);
        setParitySourceCells(source, depths);
        EXPECT_TRUE(setDepthChannel(zdefocus, std::string(kNatronColorViewRGBA) + ".R"));

        return zdefocus;
    }

    // Expects parity under each edge split, with and without the fill, at full and half size.
    void expectEdgeSplitParity(const NodePtr& zdefocus,
                               const std::string& name)
    {
        for (const char* split : { kZDefocusParamEdgeSplitOff, kZDefocusParamEdgeSplitSnap, kZDefocusParamEdgeSplitUnmix }) {
            ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(split)));
            for (bool fill : { false, true }) {
                ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { fill ? 1. : 0. }));
                for (unsigned level : { 0u, 1u }) {
                    expectParity(zdefocus, name + ", " + split + (fill ? ", fill" : "") + ", level " + std::to_string(level), NULL, level);
                }
            }
        }
    }

    // With `on`, connects `mask` as zdefocus's mask, read from its alpha, and turns the mask on
    // with a mix of `mix`; otherwise turns the mask off with a mix of 1.
    bool setMaskMix(const NodePtr& zdefocus,
                    const NodePtr& mask,
                    bool on,
                    double mix)
    {
        if (on && !zdefocus->getInput(kZDefocusInputMask)) {
            connectNodes(mask, zdefocus, kZDefocusInputMask, true);
            KnobChannelSelectPtr channel = std::dynamic_pointer_cast<KnobChannelSelect>(zdefocus->getKnobByName(std::string(kMaskChannelKnobName) + "_Mask"));
            EXPECT_TRUE(bool(channel));
            if (!channel) {
                return false;
            }
            channel->set(std::string(kNatronColorViewRGBA) + ".A");
        }

        return setKnobValues(zdefocus, std::string(kEnableMaskKnobName) + "_Mask", { on ? 1. : 0. }) && setKnobValues(zdefocus, kOfxMixParamName, { on ? mix : 1. });
    }

    // The widest thin-lens halo of zdefocus's slices at full size, which a traced lens's kernels
    // are drawn at before their tails.
    static int thinLensHalo(const NodePtr& zdefocus)
    {
        const ZDefocus* effect = effectOf(zdefocus);
        if (!effect) {
            return 0;
        }
        PassContext context;
        context.scale = RenderScale::fromMipmapLevel(0);
        const ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
        ZDefocusParams thin = params;
        thin.traced.enabled = false;
        int haloX = 0;
        int haloY = 0;
        ZDefocus::halo(thin, context, ZDefocus::slices(params, context), nullptr, &haloX, &haloY);

        return std::max(haloX, haloY);
    }

    // A ZDefocus of a card at the near depth over the far one, its bokeh twice as wide as tall
    // and Max Size large enough that the widest is beyond 256 px, in a few layers and with no
    // extra layer so that the gathers stay short on a software device.
    NodePtr makeWideHaloZDefocus()
    {
        NodePtr zdefocus = makeCellDepthZDefocus(slantedCardDepths(), false);
        if (!zdefocus) {
            return zdefocus;
        }
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamSize, { kWideHaloSize }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { kWideHaloSize }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 2. }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 6. }));

        return zdefocus;
    }

    // A 4K ZDefocus through the Wide-angle 22 mm at f/2 on a 24 mm film back, Max Size 256, the
    // fill on. Depth is the red channel in metres, focused at 1 m: a card at 0.1 m whose circle of
    // confusion is past Max Size, small squares at other depths, and a background at 8 m.
    NodePtr makeFourKWide22ZDefocus()
    {
        const RectI frame(0, 0, kFourKWidth, kFourKHeight);
        NodePtr depth = makeConstant(frame, { 8., 8., 8., 1. });
        depth = makeBoxOver(depth, RectI(900, 500, 2400, 1500), { 0.1, 0.1, 0.1, 1. });
        depth = makeBoxOver(depth, RectI(300, 300, 324, 324), { 30., 30., 30., 1. });
        depth = makeBoxOver(depth, RectI(3200, 1700, 3224, 1724), { 0.3, 0.3, 0.3, 1. });
        depth = makeBoxOver(depth, RectI(2600, 200, 2624, 224), { 2., 2., 2., 1. });
        NodePtr zdefocus = makeZDefocus(depth);
        if (!zdefocus) {
            return zdefocus;
        }
        EXPECT_TRUE(setDepthChannel(zdefocus, std::string(kNatronColorViewRGBA) + ".R"));
        EXPECT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
        EXPECT_TRUE(setKnobValue(zdefocus, kZDefocusParamSceneUnit, std::string(kZDefocusParamSceneUnitMetres)));
        EXPECT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
        EXPECT_TRUE(setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(kZDefocusParamLensQualityDraft)));
        EXPECT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("database")));
        EXPECT_TRUE(setKnobValue(zdefocus, "lens", std::string("Classic Designs/wide22")));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 22. }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 2. }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 24. }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalPlane, { 1. }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { kFourKMaxSize }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 8. }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));

        return zdefocus;
    }
};

// The traced cases that take tens of seconds on a software device, each fixture a ctest suite of
// its own so that none adds up past the suite timeout.
class NativeZDefocusGpuTracedTest
    : public NativeZDefocusGpuTest {
};

class NativeZDefocusGpuWideHaloTest
    : public NativeZDefocusGpuTest {
};

class NativeZDefocusGpuWideFftTest
    : public NativeZDefocusGpuTest {
};

class NativeZDefocusGpuFftBatchTest
    : public NativeZDefocusGpuTest {
};

class NativeZDefocusGpuKernelBuildTest
    : public NativeZDefocusGpuTest {
};

// Every kernel and output runs on the GPU at any size.
TEST_F(NativeZDefocusGpuTest, Eligibility)
{
#ifdef NATRON_HAVE_GPU
    const bool supported = true;
#else
    const bool supported = false;
#endif
    const bool resultSupported = supported && kResultOnGpu;
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ZDefocus* effect = effectOf(zdefocus);
    ASSERT_TRUE(effect != NULL);

    for (int nComps : { 1, 2, 3, 4 }) {
        GpuQuery q = eligibleQuery();
        q.nComps = nComps;
        EXPECT_EQ(resultSupported, effect->canRenderOnGpu(q)) << nComps << " components";
    }
    {
        GpuQuery q = eligibleQuery();
        q.hasMask = true;
        EXPECT_EQ(resultSupported, effect->canRenderOnGpu(q)) << "mask";
    }
    for (ImageBitDepthEnum depth : { eImageBitDepthByte, eImageBitDepthShort, eImageBitDepthHalf }) {
        GpuQuery q = eligibleQuery();
        q.bitDepth = depth;
        EXPECT_FALSE(effect->canRenderOnGpu(q)) << "bit depth " << (int)depth;
    }

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeBlades)));
    EXPECT_EQ(resultSupported, effect->canRenderOnGpu(eligibleQuery())) << "blades";

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 500. }));
    EXPECT_EQ(resultSupported, effect->canRenderOnGpu(eligibleQuery())) << "the largest size";

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 2. }));
    EXPECT_GT(thinLensHalo(zdefocus), kWideHalo);
    EXPECT_EQ(resultSupported, effect->canRenderOnGpu(eligibleQuery())) << "a horizontal radius of 500";
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputFocalPlane)));
    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery())) << "the focal plane output";
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputBlurRadius)));
    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery())) << "the blur radius output";
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputSlices)));
    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery())) << "the slices output";

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputResult)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 1. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 16. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamCatEye, { 0.8 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamChromaticAberration, { 0.3 }));
    EXPECT_EQ(resultSupported, effect->canRenderOnGpu(eligibleQuery())) << "lens aberrations";
    NodePtr kernel = makeConstant(RectI(0, 0, 8, 8), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(kernel));
    connectNodes(kernel, zdefocus, kZDefocusInputKernel, true);
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeImage)));
    EXPECT_EQ(resultSupported, effect->canRenderOnGpu(eligibleQuery())) << "an Image kernel";
}

TEST_F(NativeZDefocusGpuTest, ManualDiscMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));

    expectParity(zdefocus, "manual disc");

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamDepthOfField, { 0.2 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 0.6 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 5. }));
    expectParity(zdefocus, "manual disc, depth of field 0.2, aspect ratio 0.6, 5 layers");
}

// An aliased slanted edge, whose averaged depths the edge split places at both ends.
TEST_F(NativeZDefocusGpuTest, AliasedEdgeMatchesTheCpu)
{
    NodePtr zdefocus = makeCellDepthZDefocus(slantedCardDepths());
    ASSERT_TRUE(bool(zdefocus));

    expectEdgeSplitParity(zdefocus, "aliased edge");
}

// A blurred foreground over a sharp background, the two in occlusion groups of their own.
TEST_F(NativeZDefocusGpuTest, BlurredForegroundMatchesTheCpu)
{
    NodePtr zdefocus = makeCellDepthZDefocus(blurredCardDepths());
    ASSERT_TRUE(bool(zdefocus));

    expectEdgeSplitParity(zdefocus, "blurred foreground");
}

// A depth step whose farther side the fill extends under the nearer one's blur, which changes the
// render.
TEST_F(NativeZDefocusGpuTest, FillBehindADepthStepMatchesTheCpu)
{
    NodePtr zdefocus = makeCellDepthZDefocus(depthStepDepths());
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitUnmix)));

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 0. }));
    std::vector<float> unfilled;
    expectParity(zdefocus, "depth step", &unfilled);
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));
    std::vector<float> filled;
    expectParity(zdefocus, "depth step, fill", &filled);
    if (unfilled.empty() || filled.empty()) {
        return;
    }
    ASSERT_EQ(unfilled.size(), filled.size());
    EXPECT_GT(compareImages(unfilled, filled, kZDefocusTolerance).mismatches, 0u) << "the fill changed nothing";

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamSize, { 30. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 30. }));
    expectParity(zdefocus, "depth step, fill, size 30");
}

// Auto layers under each step rule, and a fixed count, across an aliased edge.
TEST_F(NativeZDefocusGpuTest, AutoLayersMatchTheCpu)
{
    NodePtr zdefocus = makeCellDepthZDefocus(slantedCardDepths());
    ASSERT_TRUE(bool(zdefocus));

    for (const char* step : { kZDefocusParamAutoLayerStepHybrid, kZDefocusParamAutoLayerStepAbsolute, kZDefocusParamAutoLayerStepRelative }) {
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamAutoLayerStep, std::string(step)));
        expectParity(zdefocus, std::string("auto layers, ") + step);
    }
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 6. }));
    expectParity(zdefocus, "6 layers");
}

// A traced lens with a pupil phase front filter under the default edge split and fill.
TEST_F(NativeZDefocusGpuTest, TracedPupilPhaseAtADepthStepMatchesTheCpu)
{
    NodePtr zdefocus = makeCellDepthZDefocus(depthStepDepths());
    NodePtr dirt = makeDirtFilter();
    ASSERT_TRUE(bool(zdefocus) && bool(dirt));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterShape, std::string("image")));
    connectNodes(dirt, zdefocus, kZDefocusInputFrontFilter, true);
    ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterMode, std::string("pupilPhase")));
    ASSERT_TRUE(setKnobValues(zdefocus, kFrontFilterPhaseStrength, { 1. }));

    expectParity(zdefocus, "traced, pupil phase, depth step");
}

TEST_F(NativeZDefocusGpuTest, DistanceUnitsMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));

    expectParity(zdefocus, "distance");
}

TEST_F(NativeZDefocusGpuTest, DepthGainAndBiasMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamDepthGain, { 0.5 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamDepthBias, { 0.25 }));

    expectParity(zdefocus, "inverse distance, gain 0.5, bias 0.25");

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamDepthGain, { 2. }));
    expectParity(zdefocus, "distance, gain 2, bias 0.25");
}

TEST_F(NativeZDefocusGpuTest, LensBladesAndBoostMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 85. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 1.4 }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeBlades)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamBlades, { 5. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamRotation, { 30. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamRoundness, { 0.3 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightThreshold, { 0.5 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightGain, { 6. }));

    expectParity(zdefocus, "lens, five blades, boost");
}

TEST_F(NativeZDefocusGpuTest, HighlightGammaAndRolloffMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightThreshold, { 0.5 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightGain, { 6. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightGamma, { 2. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightRolloff, { 4. }));

    expectParity(zdefocus, "boost gamma and rolloff");
}

TEST_F(NativeZDefocusGpuTest, FocalPlaneOutputMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamDepthOfField, { 0.1 }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputFocalPlane)));

    expectParity(zdefocus, "focal plane");
}

TEST_F(NativeZDefocusGpuTest, BlurRadiusOutputMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputBlurRadius)));

    expectParity(zdefocus, "blur radius");

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamDepthOfField, { 0.2 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 4. }));
    expectParity(zdefocus, "blur radius, depth of field 0.2, max size 4");

    // Nearer than the focal length the lens has no finite circle of confusion.
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 85. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 1.4 }));
    expectParity(zdefocus, "blur radius, lens");
}

TEST_F(NativeZDefocusGpuTest, SlicesOutputMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputSlices)));

    expectParity(zdefocus, "slices");

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamDepthOfField, { 0.2 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 5. }));
    expectParity(zdefocus, "slices, depth of field 0.2, 5 layers");

    // The slices follow the most scaled channel's circle of confusion.
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamChromaticAberration, { 0.5 }));
    expectParity(zdefocus, "slices, chromatic aberration");
}

// The Edge Split output over an aliased slanted edge, whose split shares the GPU finds as the CPU
// does, under each split, at full and half size and under each edge mode.
TEST_F(NativeZDefocusGpuTest, EdgeSplitOutputMatchesTheCpu)
{
    NodePtr zdefocus = makeCellDepthZDefocus(slantedCardDepths());
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputEdgeSplit)));

    for (const char* split : { kZDefocusParamEdgeSplitOff, kZDefocusParamEdgeSplitSnap, kZDefocusParamEdgeSplitUnmix }) {
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(split)));
        for (unsigned level : { 0u, 1u }) {
            expectParity(zdefocus, std::string("edge split output, ") + split + ", level " + std::to_string(level), NULL, level);
        }
        for (const char* mode : { "black", "stretch" }) {
            ASSERT_TRUE(setKnobValue(zdefocus, kEdgeModeParam, std::string(mode)));
            expectParity(zdefocus, std::string("edge split output, ") + split + ", edge mode " + mode);
        }
    }

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitUnmix)));
    ASSERT_TRUE(setDepthChannel(zdefocus, std::string(kNatronColorViewRGBA) + ".A"));
    expectParity(zdefocus, "edge split output, unmix, depth from rgba.A");
}

// The Defocus Error output over a depth step, with the fill on and off, at full and half size, and
// with a Max Size below the blur on both sides of the focus, at its depth class steps too: the GPU
// looks up the Max Size flag the CPU tabulates.
TEST_F(NativeZDefocusGpuTest, DefocusErrorOutputMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(zdefocus));
    setParitySourceCells(source, depthStepDepths());
    ASSERT_TRUE(setDepthChannel(zdefocus, std::string(kNatronColorViewRGBA) + ".R"));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputDefocusError)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitUnmix)));

    for (bool fill : { false, true }) {
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { fill ? 1. : 0. }));
        for (unsigned level : { 0u, 1u }) {
            expectParity(zdefocus, std::string("defocus error, depth step") + (fill ? ", fill" : "") + ", level " + std::to_string(level), NULL, level);
        }
    }

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 6. }));
    std::vector<float> clamped;
    expectParity(zdefocus, "defocus error, depth step, fill, max size 6", &clamped);
    if (!clamped.empty()) {
        std::size_t flagged = 0;
        for (std::size_t i = 1; i < clamped.size(); i += 4) {
            flagged += (clamped[i] == 1.f) ? 1 : 0;
        }
        EXPECT_GT(flagged, 0u) << "nothing was beyond Max Size";
    }

    ZDefocus* effect = effectOf(zdefocus);
    ASSERT_TRUE(effect != NULL);
    const DepthOfField dof(effect->getParams(kTime, ViewIdx(0)).dof);
    const std::vector<float> depths = stepDepths(ZDefocus::maxSizeClasses(dof));
    ASSERT_FALSE(depths.empty());
    ASSERT_LE((int)depths.size(), kDepthCells);
    setParitySourceCells(source, depths);
    expectParity(zdefocus, "defocus error, max size class steps");
}

// On the GPU as on the CPU, a debug output with a mask and a mix of 0.5 is the output without
// them, and Result with them differs from Result without.
TEST_F(NativeZDefocusGpuTest, OnlyTheResultOutputHonoursMaskAndMix)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    NodePtr mask = makeConstant(RectI(0, 0, kWindow.width() / 2, kWindow.height()), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(source) && bool(zdefocus) && bool(mask));

    for (const char* output : { kZDefocusParamOutputFocalPlane, kZDefocusParamOutputBlurRadius, kZDefocusParamOutputSlices, kZDefocusParamOutputEdgeSplit, kZDefocusParamOutputDefocusError, kZDefocusParamOutputResult }) {
        const std::string name(output);
        const bool debug = (name != kZDefocusParamOutputResult);
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, name));
        ASSERT_TRUE(setMaskMix(zdefocus, mask, false, 1.));
        std::vector<float> plain;
        expectParity(zdefocus, name, &plain);
        ASSERT_TRUE(setMaskMix(zdefocus, mask, true, 0.5));
        std::vector<float> masked;
        expectParity(zdefocus, name + ", mask and mix 0.5", &masked);
        if (plain.empty() || masked.empty()) {
            continue;
        }
        ASSERT_EQ(plain.size(), masked.size()) << name;
        const ImageDiff diff = compareImages(plain, masked, kZDefocusTolerance);
        if (debug) {
            EXPECT_EQ(0u, diff.mismatches) << name << ": first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
        } else {
            EXPECT_GT(diff.mismatches, 0u) << name;
        }
    }
}

// The GPU takes a debug output's classes from the CPU, so at every step of them, where a float
// evaluation of the depth model would pick the neighbouring slice or a finite blur radius for an
// infinite one, the two agree; at full and half size, with square and anamorphic pixels.
TEST_F(NativeZDefocusGpuTest, DebugOutputsMatchTheCpuAtClassSteps)
{
    for (double par : { 1., 2. }) {
        getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeZDefocusGpuSteps", par));
        for (unsigned level : { 0u, 1u }) {
            const std::string at = ", level " + std::to_string(level) + ", aspect " + std::to_string(par);
            NodePtr source = makeParitySource();
            ASSERT_TRUE(bool(source));
            NodePtr zdefocus = makeZDefocus(source);
            ASSERT_TRUE(bool(zdefocus));
            ASSERT_TRUE(setDepthChannel(zdefocus, std::string(kNatronColorViewRGBA) + ".R"));
            ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 16. }));
            ZDefocus* effect = effectOf(zdefocus);
            ASSERT_TRUE(effect != NULL);
            PassContext context;
            context.scale = RenderScale::fromMipmapLevel(level);
            context.pixelAspectRatio = par;
            const ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
            const DepthOfField dof(params.dof);
            const std::vector<ZDefocusSlice> sliceList = ZDefocus::slices(params, context);
            std::vector<float> depths = stepDepths(ZDefocus::sliceClasses(params, context, dof, sliceList));
            ASSERT_FALSE(depths.empty());
            depths.push_back(0.98888886f);
            ASSERT_LE((int)depths.size(), kDepthCells);
            setParitySourceCells(source, depths);
            ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputSlices)));
            expectParity(zdefocus, "slices" + at, NULL, level);

            // Lens mode at 5 mm in metres, whose Blur Radius is infinite below a depth of 0.005.
            ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
            ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
            ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamSceneUnit, std::string(kZDefocusParamSceneUnitMetres)));
            ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 5. }));
            const DepthOfField lens(effect->getParams(kTime, ViewIdx(0)).dof);
            depths = stepDepths(ZDefocus::blurRadiusClasses(lens));
            ASSERT_FALSE(depths.empty());
            depths.push_back(0.005f);
            ASSERT_LE((int)depths.size(), kDepthCells);
            setParitySourceCells(source, depths);
            ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputBlurRadius)));
            expectParity(zdefocus, "blur radius, lens" + at, NULL, level);

            ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputSlices)));
            const ZDefocusParams lensParams = effect->getParams(kTime, ViewIdx(0));
            depths = stepDepths(ZDefocus::sliceClasses(lensParams, context, lens, ZDefocus::slices(lensParams, context)));
            if (!depths.empty()) {
                ASSERT_LE((int)depths.size(), kDepthCells);
                setParitySourceCells(source, depths);
                expectParity(zdefocus, "slices, lens" + at, NULL, level);
            }
        }
    }
}

// Depth on a channel of the processed layer itself.
TEST_F(NativeZDefocusGpuTest, DepthFromTheAlphaMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setDepthChannel(zdefocus, std::string(kNatronColorViewRGBA) + ".A"));

    expectParity(zdefocus, "depth from rgba.A");
}

// NaN, +Inf and -Inf in the source count as 0 in both gathers, and in the depth as infinitely far.
TEST_F(NativeZDefocusGpuTest, NonFiniteSourceMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    setParitySourceNonFinite(source, RectI(10, 8, 22, 18));
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(zdefocus));

    expectParity(zdefocus, "non-finite");
}

// Each lens case of the CPU tests across the parity source's depth slices, whose cells clip and
// scale every slice's kernels differently across the window.
TEST_F(NativeZDefocusGpuTest, CatEyeMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamCatEye, { 1. }));

    expectParity(zdefocus, "cat-eye");

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 0.5 }));
    expectParity(zdefocus, "cat-eye, aspect ratio 0.5");
}

TEST_F(NativeZDefocusGpuTest, SwirlMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamCatEye, { 0.6 }));
    ASSERT_TRUE(setKnobValue(zdefocus, kBokehParamCatEyeOrientation, std::string(kBokehParamCatEyeOrientationTangential)));

    expectParity(zdefocus, "swirl");
}

// With chromatic aberration each channel group composites over its own coverage; with blue's
// scale 0 its group stays sharp in every slice while the others blur.
TEST_F(NativeZDefocusGpuTest, ChromaticAberrationMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamChromaticAberration, { 0.5 }));

    expectParity(zdefocus, "chromatic aberration");

    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamChromaticOffset, { -1., 0., -2. }));
    expectParity(zdefocus, "chromatic aberration, a sharp blue");
}

TEST_F(NativeZDefocusGpuTest, CombinedLensAberrationsMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamCatEye, { 0.8 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamChromaticAberration, { 0.3 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamSphericalAberration, { 0.5 }));

    expectParity(zdefocus, "cat-eye, chromatic and spherical aberrations");
}

// The window is the source's image, so the bokeh at its border reads past the image under each mode.
TEST_F(NativeZDefocusGpuTest, EdgeModesMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));

    for (const char* mode : { "black", "stretch" }) {
        ASSERT_TRUE(setKnobValue(zdefocus, kEdgeModeParam, std::string(mode)));
        expectParity(zdefocus, std::string("edge mode ") + mode);
    }

    // Depth read past its edge in Black mode is zero, which the bias still shifts.
    ASSERT_TRUE(setKnobValue(zdefocus, kEdgeModeParam, std::string("black")));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamDepthBias, { 0.25 }));
    expectParity(zdefocus, "edge mode black, depth bias 0.25");
}

// A traced lens's kernels per slice, cell by cell and blended across the cells' edges, at either
// quality's cell size, with the lens's colour on so that each channel group has its own kernels;
// then distortion after the defocus. A case per render keeps each within the harness's frame
// watchdog on a software device.
TEST_F(NativeZDefocusGpuTracedTest, TracedDoubleGaussMatchesTheCpu)
{
    NodePtr zdefocus = makeTracedParityZDefocus(false);
    ASSERT_TRUE(bool(zdefocus));

    expectParity(zdefocus, "traced, draft");
}

TEST_F(NativeZDefocusGpuTracedTest, TracedDoubleGaussHighMatchesTheCpu)
{
    NodePtr zdefocus = makeTracedParityZDefocus(true);
    ASSERT_TRUE(bool(zdefocus));

    expectParity(zdefocus, "traced, high");
}

TEST_F(NativeZDefocusGpuTracedTest, TracedDoubleGaussDistortionMatchesTheCpu)
{
    NodePtr zdefocus = makeTracedParityZDefocus(true);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kTracedLensParamDistortion, { 1. }));

    expectParity(zdefocus, "traced, high, distortion");
}

// A Max Size that binds adds capped slices, kernels drawn at the true defocus and scaled to the
// cap, and the GPU places each pixel among them as the CPU does.
TEST_F(NativeZDefocusGpuTest, TracedCappedSlicesMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 2. }));

    expectParity(zdefocus, "traced, draft, Max Size 2");
}

// A negative Filmback Offset puts every depth in front of a virtual focus, whose radius at infinity
// and meshes are negative: the GPU draws the slices' kernels as the CPU does.
TEST_F(NativeZDefocusGpuTest, TracedNegativeFilmbackOffsetMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamFocusMethod, std::string(kZDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmbackOffset, { -5. }));

    expectParity(zdefocus, "traced, draft, Filmback Offset -5");
}

// A traced lens whose kernels reach past 256 px gathers on the GPU, with the fill, as on the CPU.
TEST_F(NativeZDefocusGpuWideHaloTest, TracedWideHaloRunsOnTheGpuAndMatchesTheCpu)
{
    // ZDefocus reads this once, at its first gathering render, which this suite's own process has
    // not had yet; its lines then show which command buffer a frame that never finishes holds.
    setenv("NATRON_ZDEFOCUS_STATS", "1", 0);
#ifdef NATRON_HAVE_GPU
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    std::atomic<unsigned> finished(0);
    gpu::GpuRecordContext::setBatchFinishedHookForTests([&]() {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        std::fprintf(stderr, "zdefocus gpu-batch-finished n=%u ms=%.3f\n", ++finished, ms);
        std::fflush(stderr);
    });
    struct HookReset {
        ~HookReset() { gpu::GpuRecordContext::setBatchFinishedHookForTests(std::function<void()>()); }
    } hookReset;
#endif
    // The run gather is what must reach past 256 px here; the FFT path's wide caps are covered by
    // TracedFlatWideKernelByAutoFftMatchesTheCpu.
    const FftModeGuard fft(ZDefocusFftMode::Never);
    // With no FFT both devices gather the same rounded runs; the exact weights, which rounding
    // would have merged into fewer runs, would add to a frame already near the watchdog.
    const ExactTracedRunsGuard rounded(false);
    NodePtr zdefocus = makeWideHaloZDefocus();
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    // A traced kernel's runs grow with its height, its build with its area and the gather's domain
    // with its vertical halo, while only its horizontal halo need pass 256 px. Ten times as wide as
    // tall at 60 px, the near card's bokeh is as wide as at four times and 150 px, and 12.5 mm of
    // film back scales every circle of confusion with Max Size, the circle at infinity still under
    // a quarter of it, so no slice is capped. Four times as wide at 150 px gathers 2.5 times the
    // runs over nearly twice the domain, past the frame watchdog's minute on a software device.
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { kWideHaloSize / 5. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 10. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 12.5 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));
    ASSERT_GT(thinLensHalo(zdefocus), kWideHalo);
#ifdef NATRON_HAVE_GPU
    ZDefocus::setGpuRoundProbes(true);
    struct ProbeReset {
        ~ProbeReset() { ZDefocus::setGpuRoundProbes(false); }
    } probeReset;
#endif

    [[maybe_unused]] const bool failedBefore = HasFailure();
    const bool compared = expectParity(zdefocus, "traced, draft, wide halo");
    if (compared) {
        EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
        EXPECT_GT(ZDefocus::lastGpuRoundedKernels(), 0u) << "the GPU rounded no kernel";
        expectOnlyProbesOnTheHost("wide halo");
    }
#ifdef NATRON_HAVE_GPU
    if (!compared || failedBefore || !HasFailure()) {
        return;
    }
    // A mismatch from the kernels or their rounding shows in the probes; one they do not explain
    // comes from the blend, which TracedRunsBlendInBandsGivesTheSamePixelsAsInOne isolates.
    const std::vector<ZDefocusRoundProbe> probes = ZDefocus::lastGpuRoundProbes();
    for (int slice0 = 1; slice0 >= 0; --slice0) {
        std::size_t rounded = 0;
        std::size_t differing = 0;
        double worstCentre = 0.;
        for (const ZDefocusRoundProbe& probe : probes) {
            if (!probe.gpuRounded || (slice0 && (probe.slice != 0))) {
                continue;
            }
            ++rounded;
            differing += ((probe.gpuSteps != probe.cpuSteps) || (probe.gpuOctaves != probe.cpuOctaves)) ? 1 : 0;
            worstCentre = std::max(worstCentre, std::hypot(probe.gpuCentreX - probe.cpuCentreX, probe.gpuCentreY - probe.cpuCentreY));
        }
        std::fprintf(stderr, "zdefocus wide-halo probes slices=%s rounded=%zu probed=%zu differing-choices=%zu worst-centre-delta=%.6g\n",
                     slice0 ? "0" : "all", rounded, probes.size(), differing, worstCentre);
    }
    std::fflush(stderr);
#endif
}

// The run gather's blend in bands of a few rows, and of columns within a row, adds each pixel's
// cells once, as the blend in one dispatch does: a band whose rows or columns end inside a
// workgroup would add the next band's pixels a second time.
TEST_F(NativeZDefocusGpuWideHaloTest, TracedRunsBlendInBandsGivesTheSamePixelsAsInOne)
{
    const FftModeGuard fft(ZDefocusFftMode::Never);
    const ExactTracedRunsGuard rounded(false);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));

    std::vector<float> banded;
    {
        const BatchWorkGuard work(1);
        if (!expectParity(zdefocus, "traced, draft, runs blended in bands", &banded)) {
            return;
        }
    }
    EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
    EXPECT_GT(ZDefocus::lastGpuRoundedKernels(), 0u) << "the GPU rounded no kernel";
    EXPECT_EQ(0u, ZDefocus::lastGpuFftCells());

    std::vector<float> whole;
    {
        const BatchWorkGuard work(UINT64_MAX);
        if (!expectParity(zdefocus, "traced, draft, runs blended in one dispatch", &whole)) {
            return;
        }
    }
    ASSERT_EQ(banded.size(), whole.size());
    std::size_t differ = 0;
    std::size_t first = whole.size();
    for (std::size_t i = 0; i < whole.size(); ++i) {
        if (std::bit_cast<std::uint32_t>(banded[i]) != std::bit_cast<std::uint32_t>(whole[i])) {
            first = std::min(first, i);
            ++differ;
        }
    }
    EXPECT_EQ(0u, differ) << "the banded blend differs from the one in one dispatch, first at float " << first;
}

// A traced kernel ten times as wide as tall, its horizontal cap past 256 px and its vertical one
// small, which Auto gathers by FFT: the GPU's transforms are sized per axis, so the frame stays
// within the watchdog on a software device, and match the CPU's. Three layers and no fill keep it
// to the slices that need the wide kernel.
TEST_F(NativeZDefocusGpuWideFftTest, TracedFlatWideKernelByAutoFftMatchesTheCpu)
{
    const FftModeGuard fft(ZDefocusFftMode::Auto);
    NodePtr zdefocus = makeWideHaloZDefocus();
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { kWideHaloSize / 5. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 10. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 12.5 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 3. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 0. }));
    ASSERT_GT(thinLensHalo(zdefocus), kWideHalo);

    if (expectParity(zdefocus, "traced, draft, flat wide kernel, Auto FFT")) {
        EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
        EXPECT_GT(ZDefocus::lastGpuFftCells(), 0u) << "the GPU gathered no cell by FFT";
    }
}

namespace {

// The last CPU render's gather for each blurred slice and group against the last GPU recording's.
// Without the probe's occupancy the GPU chooses for every slice, where the CPU chooses only for the
// slices a pixel uses; and the GPU only for the lens groups the rendered channels read, where the
// CPU chooses for all of them.
void
expectGpuChoosesAsTheCpu(const std::string& name)
{
    const std::vector<ZDefocusSliceChoice> cpu = ZDefocus::lastFftStats().choices;
    const std::vector<ZDefocusSliceChoice> gpu = ZDefocus::lastGpuSliceChoices();
    std::size_t compared = 0;
    std::size_t byFft = 0;
    for (const ZDefocusSliceChoice& c : cpu) {
        const std::vector<ZDefocusSliceChoice>::const_iterator found = std::find_if(gpu.begin(), gpu.end(), [&](const ZDefocusSliceChoice& g) { return (g.slice == c.slice) && (g.group == c.group); });
        if (found == gpu.end()) {
            continue;
        }
        EXPECT_EQ(c.byFft, found->byFft) << name << ": slice " << c.slice << " group " << c.group;
        ++compared;
        byFft += c.byFft ? 1 : 0;
    }
    EXPECT_GT(compared, 0u) << name << ": no blurred slice and group chosen by both";
    std::printf("%s: %zu of %zu blurred slices and groups gathered by FFT\n", name.c_str(), byFft, compared);
}

} // namespace

// In Auto the GPU chooses each traced slice's gather as the CPU does, from the cost of the kernel
// the host builds at the lens's first cell: dgauss50 with two layers, one slice in focus and one at
// the full defocus of Max Size 24, Wide22 on the same scene, and a Pupil Phase front filter over a
// depth step.
TEST_F(NativeZDefocusGpuTest, TracedSlicesByAutoChooseTheCpusGather)
{
    const FftModeGuard fft(ZDefocusFftMode::Auto);
    {
        NodePtr source = makeParitySource();
        NodePtr zdefocus = makeZDefocus(source);
        ASSERT_TRUE(bool(source) && bool(zdefocus));
        ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 24. }));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 2. }));
        ASSERT_GT(thinLensHalo(zdefocus), 4);
        if (expectParity(zdefocus, "traced, draft, two layers, Auto FFT")) {
            EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
            expectGpuChoosesAsTheCpu("dgauss50");
            expectOnlyProbesOnTheHost("dgauss50");
        }
    }
    {
        NodePtr source = makeParitySource();
        NodePtr zdefocus = makeZDefocus(source);
        ASSERT_TRUE(bool(source) && bool(zdefocus));
        ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
        ASSERT_TRUE(setKnobValue(zdefocus, "lens", std::string("Classic Designs/wide22")));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 24. }));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 2. }));
        if (expectParity(zdefocus, "traced, wide22, two layers, Auto FFT")) {
            EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
            expectGpuChoosesAsTheCpu("wide22");
            expectOnlyProbesOnTheHost("wide22");
        }
    }
    {
        NodePtr zdefocus = makeCellDepthZDefocus(depthStepDepths());
        NodePtr dirt = makeDirtFilter();
        ASSERT_TRUE(bool(zdefocus) && bool(dirt));
        ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
        ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterShape, std::string("image")));
        connectNodes(dirt, zdefocus, kZDefocusInputFrontFilter, true);
        ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterMode, std::string("pupilPhase")));
        ASSERT_TRUE(setKnobValues(zdefocus, kFrontFilterPhaseStrength, { 1. }));
        if (expectParity(zdefocus, "traced, pupil phase, depth step, Auto FFT")) {
            EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
            expectGpuChoosesAsTheCpu("pupil phase");
            expectOnlyProbesOnTheHost("pupil phase");
        }
    }
}

// With the traced lens the probe hands the GPU the cells the CPU's tile skip finds, so the GPU
// records the same slices and cells, and gathers the same of them by FFT, as the CPU.
TEST_F(NativeZDefocusGpuTest, TracedGpuRecordsTheCellsTheCpuGathers)
{
    const FftModeGuard fft(ZDefocusFftMode::Auto);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 24. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 2. }));
    const ZDefocus* effect = effectOf(zdefocus);
    ASSERT_TRUE(effect != NULL);
    // Only a GPU recording uses the occupancy, so without a GPU the probe reads no Source.
    const bool gpu = isGpuPlacementAvailable();
    EXPECT_EQ(gpu, effect->offersRenderContinuation());
    EXPECT_EQ(gpu, effect->supportsRenderContinuationOnGpu());
    EXPECT_EQ(gpu, effect->renderContinuationReadsInput(kZDefocusInputSource));
    if (!expectParity(zdefocus, "traced, draft, two layers, Auto FFT, probed occupancy")) {
        return;
    }
    EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
    EXPECT_GT(ZDefocus::lastOccupiedCells(), 0u) << "the CPU gathered no traced cell";
    EXPECT_EQ(ZDefocus::lastOccupiedSlices(), ZDefocus::lastGpuOccupiedSlices());
    EXPECT_EQ(ZDefocus::lastOccupiedCells(), ZDefocus::lastGpuOccupiedCells());
    // The CPU gathers a cell once per band its blend reaches; the GPU once.
    EXPECT_EQ((std::uint64_t)ZDefocus::lastFftStats().distinctCells, ZDefocus::lastGpuFftCells());
    EXPECT_GE(ZDefocus::lastFftStats().cells, ZDefocus::lastFftStats().distinctCells);
    expectGpuChoosesAsTheCpu("probed occupancy");
}

// A traced lens showing a debug output gathers nothing the occupancy narrows, so its probe reads
// no Source and, without a side input, it offers no continuation.
TEST_F(NativeZDefocusGpuTest, TracedDebugOutputProbeReadsNoSource)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    const ZDefocus* effect = effectOf(zdefocus);
    ASSERT_TRUE(effect != NULL);
    const char* const outputs[] = { kZDefocusParamOutputFocalPlane, kZDefocusParamOutputBlurRadius, kZDefocusParamOutputSlices, kZDefocusParamOutputEdgeSplit, kZDefocusParamOutputDefocusError };
    for (const char* output : outputs) {
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(output)));
        EXPECT_FALSE(effect->offersRenderContinuation()) << output;
        EXPECT_FALSE(effect->renderContinuationReadsInput(kZDefocusInputSource)) << output;
    }
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputResult)));
    EXPECT_EQ(isGpuPlacementAvailable(), effect->renderContinuationReadsInput(kZDefocusInputSource));
}

// The thin lens reads no input in its probe that GPU placement could otherwise fuse: without a
// side input it offers no continuation, and its Source is never one the probe reads.
TEST_F(NativeZDefocusGpuTest, ThinLensProbeReadsOnlyTheSideInputs)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    const ZDefocus* effect = effectOf(zdefocus);
    ASSERT_TRUE(effect != NULL);
    EXPECT_FALSE(effect->offersRenderContinuation());
    EXPECT_FALSE(effect->supportsRenderContinuationOnGpu());
    EXPECT_FALSE(effect->renderContinuationReadsInput(kZDefocusInputSource));
    EXPECT_FALSE(effect->renderContinuationReadsInput(kZDefocusInputMask));
    EXPECT_TRUE(effect->renderContinuationReadsInput(kZDefocusInputKernel));
    EXPECT_TRUE(effect->renderContinuationReadsInput(kZDefocusInputAperture));
    EXPECT_TRUE(effect->renderContinuationReadsInput(kZDefocusInputFrontFilter));
}

// With every traced kernel gathered by FFT, the GPU's transforms match the CPU's: the wide-halo
// scene at a sixth of its size, whose caps the smaller transforms hold, with the fill.
TEST_F(NativeZDefocusGpuFftBatchTest, TracedWideBokehByFftMatchesTheCpu)
{
    const FftModeGuard fft(ZDefocusFftMode::Always);
    NodePtr zdefocus = makeWideHaloZDefocus();
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamSize, { kWideHaloSize / 6. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { kWideHaloSize / 6. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 4. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 5. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));

    if (expectParity(zdefocus, "traced, draft, wide bokeh, by FFT")) {
        EXPECT_GT(ZDefocus::lastGpuFftCells(), 0u) << "the GPU gathered no cell by FFT";
    }
}

TEST_F(NativeZDefocusGpuTest, TracedPupilPhaseByFftMatchesTheCpu)
{
    const FftModeGuard fft(ZDefocusFftMode::Always);
    NodePtr zdefocus = makeCellDepthZDefocus(depthStepDepths());
    NodePtr dirt = makeDirtFilter();
    ASSERT_TRUE(bool(zdefocus) && bool(dirt));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterShape, std::string("image")));
    connectNodes(dirt, zdefocus, kZDefocusInputFrontFilter, true);
    ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterMode, std::string("pupilPhase")));
    ASSERT_TRUE(setKnobValues(zdefocus, kFrontFilterPhaseStrength, { 1. }));

    if (expectParity(zdefocus, "traced, pupil phase, depth step, by FFT")) {
        EXPECT_GT(ZDefocus::lastGpuFftCells(), 0u) << "the GPU gathered no cell by FFT";
    }
}

TEST_F(NativeZDefocusGpuTest, TracedCappedSlicesByFftMatchTheCpu)
{
    const FftModeGuard fft(ZDefocusFftMode::Always);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 2. }));

    if (expectParity(zdefocus, "traced, draft, Max Size 2, by FFT")) {
        EXPECT_GT(ZDefocus::lastGpuFftCells(), 0u) << "the GPU gathered no cell by FFT";
    }
}

// The GPU builds and rounds the run slices' kernels itself, so a run table budget that no host-built
// table fits leaves a frame of drawn traced kernels on the GPU.
TEST_F(NativeZDefocusGpuTest, TracedRunsPastTheRunTableBudgetStayOnTheGpu)
{
    const RunTableBudgetGuard budget(0);
    const FftModeGuard fft(ZDefocusFftMode::Never);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));

    if (expectParity(zdefocus, "traced, draft, run table budget 0")) {
        EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
        EXPECT_GT(ZDefocus::lastGpuRoundedKernels(), 0u) << "the GPU rounded no kernel";
        EXPECT_EQ(0u, ZDefocus::lastGpuFftCells());
        expectOnlyProbesOnTheHost("run table budget 0");
    }
}

// A device without shaderFloat64 rounds the traced kernels in single precision, whose runs gather
// to the CPU's within the parity tolerance at both kernel precisions.
TEST_F(NativeZDefocusGpuTest, TracedSinglePrecisionRoundingMatchesTheCpu)
{
    const GpuRoundSinglePrecisionGuard single;
    const FftModeGuard fft(ZDefocusFftMode::Never);
    const char* const precisions[2] = { kZDefocusParamKernelPrecisionFast, kZDefocusParamKernelPrecisionAccurate };
    for (const char* precision : precisions) {
        NodePtr source = makeParitySource();
        NodePtr zdefocus = makeZDefocus(source);
        ASSERT_TRUE(bool(source) && bool(zdefocus));
        ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelPrecision, std::string(precision)));
        const std::string name = std::string("traced, draft, single-precision rounding, ") + precision;
        if (expectParity(zdefocus, name)) {
            EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << name << ": the traced gather fell back to the CPU";
            EXPECT_GT(ZDefocus::lastGpuRoundedKernels(), 0u) << name << ": the GPU rounded no kernel";
            const std::string variant = ZDefocus::lastGpuRoundVariant();
            EXPECT_NE(std::string::npos, variant.find("_f32")) << name << ": " << variant;
            EXPECT_EQ(std::string::npos, variant.find("_f64")) << name << ": " << variant;
        }
    }
}

// The aperture's layers are rasterised per kernel on the host, whose run table, found too big only
// while built, leaves the frame to the CPU.
TEST_F(NativeZDefocusGpuTest, ApertureLayersRunTableFoundTooBigWhileBuiltFallsBackToTheCpu)
{
    const RunTableBudgetGuard budget(0);
    const NoRunTableEstimateGuard noEstimate;
    const FftModeGuard fft(ZDefocusFftMode::Never);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, "apertureDustStrength", { 0.5 }));

    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, GpuContextReady(), GpuFrameDone());
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(result.cpuFallbackReasons.empty()) << "the frame stayed on the GPU";
    EXPECT_EQ(std::string("run-table-over"), ZDefocus::lastGpuFallback());
}

// A kernel wider than one transform is convolved piece by piece, the pieces' blends adding up to
// the whole kernel's: with the pieces narrowed to a few taps, the small kernels here split as a
// kernel past the largest transform does, and still match the CPU.
TEST_F(NativeZDefocusGpuKernelBuildTest, TracedKernelsInPiecesByFftMatchTheCpu)
{
    const FftModeGuard fft(ZDefocusFftMode::Always);
    const FftKernelPieceGuard piece(5);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ZDefocus::setGpuPhaseTimes(true);
    struct PhaseTimesReset {
        ~PhaseTimesReset() { ZDefocus::setGpuPhaseTimes(false); }
    } phaseTimesReset;

    if (expectParity(zdefocus, "traced, draft, kernels in pieces, by FFT")) {
        EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
        EXPECT_GT(ZDefocus::lastGpuFftCells(), 0u) << "the GPU gathered no cell by FFT";
        EXPECT_GT(ZDefocus::lastGpuFftKernelPieces(), ZDefocus::lastGpuFftCells()) << "no kernel was cut into pieces";
        // The device's time by phase, read once the frame has run: every FFT and traced phase
        // took some, and the phases add up to the whole.
        const std::vector<std::pair<std::string, double>> times = ZDefocus::lastGpuPhaseTimes();
        ASSERT_FALSE(times.empty()) << "the GPU recording reported no phase times";
        EXPECT_EQ("total", times.back().first);
        double sum = 0.;
        for (const std::pair<std::string, double>& t : times) {
            if (t.first == "total") {
                continue;
            }
            sum += t.second;
            if ((t.first == "fft_spectrum") || (t.first == "fft_blocks") || (t.first == "fft_blend") || (t.first == "traced_build") || (t.first == "gather")) {
                EXPECT_GT(t.second, 0.) << t.first << " took no device time";
            }
        }
        EXPECT_NEAR(times.back().second, sum, 1e-6 * std::max(1., sum)) << "the phases do not add up to the total";
    }
}

// The spot mesh's sums and splat over the kernels the cell mask marks, listed on the device, give
// the pixels the dispatches over every kernel of the build do, bit for bit: a kernel's work writes
// its own slots alone, and the splat stages only the samples that reach its tile, in order.
TEST_F(NativeZDefocusGpuFftBatchTest, TracedMeshesOverListedKernelsGiveTheSamePixelsAsOverAll)
{
    const FftModeGuard fft(ZDefocusFftMode::Always);
    const FftKernelPieceGuard piece(5);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    struct MeshListsReset {
        ~MeshListsReset() { ZDefocus::setGpuMeshLists(true); }
    } meshListsReset;

    std::vector<float> listed;
    ZDefocus::setGpuMeshLists(true);
    if (!expectParity(zdefocus, "traced, mesh over listed kernels", &listed)) {
        return;
    }
    EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
    if (listed.empty()) {
        return;
    }
    std::vector<float> all;
    ZDefocus::setGpuMeshLists(false);
    if (!expectParity(zdefocus, "traced, mesh over every kernel", &all)) {
        return;
    }
    ASSERT_EQ(listed.size(), all.size());
    std::size_t differ = 0;
    std::size_t first = all.size();
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (std::bit_cast<std::uint32_t>(listed[i]) != std::bit_cast<std::uint32_t>(all[i])) {
            first = std::min(first, i);
            ++differ;
        }
    }
    EXPECT_EQ(0u, differ) << "the listed kernels' meshes differ from every kernel's, first at float " << first;
}

#ifdef NATRON_HAVE_GPU
// The FFT's blocks are transformed in batches, every pass once for all of a batch's blocks and the
// blend adding them in order: batches cut short by a small command buffer's work, and blocks one at
// a time, give the same pixels, and no command buffer holds much past its work.
TEST_F(NativeZDefocusGpuFftBatchTest, TracedFftInBatchesGivesTheSamePixelsAsBlockByBlock)
{
    // Above any one block's pass on this small source, yet a few blocks' worth, so that the work
    // and not the slab count cuts the batches.
    const std::uint64_t kBatchWork = (std::uint64_t)1 << 17;
    const FftModeGuard fft(ZDefocusFftMode::Always);
    const FftKernelPieceGuard piece(5);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));

    std::vector<float> batched;
    std::uint64_t largest = 0;
    {
        const BatchWorkGuard work(kBatchWork);
        if (!expectParity(zdefocus, "traced, kernels in pieces, by FFT in batches", &batched)) {
            return;
        }
        largest = gpu::GpuRecordContext::largestBatchWorkForTests();
    }
    EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "the traced gather fell back to the CPU";
    EXPECT_GT(ZDefocus::lastGpuFftKernelPieces(), ZDefocus::lastGpuFftCells()) << "no kernel was cut into pieces";
    EXPECT_GT(ZDefocus::lastGpuFftBatches(), 1u) << "the blocks took one batch, which no cap cut";
    EXPECT_LT(ZDefocus::lastGpuFftBatches(), ZDefocus::lastGpuFftBlocks()) << "no batch held two blocks";
    EXPECT_GT(largest, 0u) << "the render charged no work";
    EXPECT_LT(largest, 9 * kBatchWork) << "a command buffer held a batch past the work";

    std::vector<float> single;
    {
        const BatchWorkGuard work(1);
        if (!expectParity(zdefocus, "traced, kernels in pieces, by FFT block by block", &single)) {
            return;
        }
    }
    EXPECT_EQ(ZDefocus::lastGpuFftBlocks(), ZDefocus::lastGpuFftBatches()) << "a batch held two blocks at a work of 1";
    ASSERT_EQ(batched.size(), single.size());
    std::size_t differ = 0;
    for (std::size_t i = 0; i < batched.size(); ++i) {
        if (std::bit_cast<std::uint32_t>(batched[i]) != std::bit_cast<std::uint32_t>(single[i])) {
            ++differ;
        }
    }
    EXPECT_EQ(0u, differ) << "batching changed the pixels";
}

// An abort while the FFT's batches run stops the device within the command buffer it is in.
TEST_F(NativeZDefocusGpuFftBatchTest, AnAbortWhileTheFftBatchesRunStopsSoon)
{
    const std::uint64_t kBatchWork = (std::uint64_t)1 << 17;
    const int kBatchesBeforeAbort = 3;
    const FftModeGuard fft(ZDefocusFftMode::Always);
    const FftKernelPieceGuard piece(5);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));

    const AbortedFrameResult result = renderAbortedFrame(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, kBatchWork, kBatchesBeforeAbort);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.error.empty()) << result.error;
    EXPECT_TRUE(result.fired) << "the frame ended before the abort";
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, result.code);
    EXPECT_TRUE(result.fallbacks.empty()) << "the abort moved work to the CPU";
    EXPECT_EQ(0, result.batchesAfterAbort) << "work ran after the abort";
    EXPECT_LT(result.abortToEndMs, 2000.);
    EXPECT_GT(result.largestBatchWork, 0u) << "the render charged no work";
    EXPECT_LT(result.largestBatchWork, 9 * kBatchWork) << "a command buffer held a batch past the work";
}
#endif

// The aperture's layers are rasterised per kernel on the host, whose run table, estimated past what
// the device holds, leaves the frame to the CPU before it is built.
TEST_F(NativeZDefocusGpuTest, ApertureLayersRunTablePastTheBudgetFallsBackToTheCpu)
{
    const RunTableBudgetGuard budget(0);
    const FftModeGuard fft(ZDefocusFftMode::Never);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, "apertureDustStrength", { 0.5 }));

    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, GpuContextReady(), GpuFrameDone());
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(result.cpuFallbackReasons.empty()) << "the frame stayed on the GPU";
    EXPECT_EQ(std::string("run-table-estimate"), ZDefocus::lastGpuFallback());
}

// The aperture's layers are rasterised per kernel on the host, which the FFT gather on the device
// cannot take, so the frame renders on the CPU rather than through the run table.
TEST_F(NativeZDefocusGpuTest, ApertureLayersByFftFallBackToTheCpu)
{
    const FftModeGuard fft(ZDefocusFftMode::Always);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, "apertureDustStrength", { 0.5 }));

    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, GpuContextReady(), GpuFrameDone());
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(result.cpuFallbackReasons.empty()) << "the frame stayed on the GPU";
    EXPECT_EQ(std::string("fft-host-kernel"), ZDefocus::lastGpuFallback());
    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, kZDefocusTolerance);
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}

// A traced gather whose buffers leave its builds no room falls back before it queries a cell,
// and says so.
TEST_F(NativeZDefocusGpuTest, TracedBuffersPastTheScratchFallBackBeforeTheCells)
{
    const WorkEstimateBudgetGuard budget(1);
    const FftModeGuard fft(ZDefocusFftMode::Always);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));

    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, GpuContextReady(), GpuFrameDone());
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(result.cpuFallbackReasons.empty()) << "the frame stayed on the GPU";
    EXPECT_EQ(std::string("work-estimate"), ZDefocus::lastGpuFallback());
    EXPECT_EQ(0, result.gpuStripHalvings) << "not even the thinnest strip fits, so none is tried";
}

// A traced gather whose buffers are past the budget over the whole frame but not over its
// thinnest strip stays on the GPU as shorter strips, matching the CPU's render of the whole.
TEST_F(NativeZDefocusGpuTest, TracedBuffersPastTheBudgetRunAsShorterStrips)
{
    NodePtr zdefocus = makeCellDepthZDefocus(depthStepDepths(), false);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    const std::string name = zdefocus->getScriptName_mt_safe();

    const EndToEndResult whole = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, GpuContextReady(), GpuFrameDone());
    if (whole.skipped) {
        return;
    }
    ASSERT_TRUE(whole.ok) << whole.error;
    ASSERT_TRUE(whole.cpuFallbackReasons.empty()) << ZDefocus::lastGpuFallback();
    ASSERT_EQ(0, whole.gpuStripHalvings);
    const std::uint64_t wholeBytes = ZDefocus::lastGpuWorkEstimate();
    const std::uint64_t thinnestBytes = ZDefocus::lastGpuThinnestWorkEstimate();
    ASSERT_GT(wholeBytes, 0u);
    ASSERT_LT(thinnestBytes, wholeBytes);

    const WorkEstimateBudgetGuard budget((wholeBytes + thinnestBytes) / 2);
    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, GpuContextReady(), GpuFrameDone());
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.cpuFallbackReasons.empty()) << ZDefocus::lastGpuFallback();
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(name)) << "the region fell back to the CPU";
    EXPECT_GT(result.gpuStripHalvings, 0) << "the region was not run as shorter strips";
    EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback());
    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, kZDefocusTolerance);
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << describeGpuMismatch(result, std::vector<float>(), kZDefocusTolerance);
}

#ifdef NATRON_HAVE_GPU
// The scratch a traced gather tells the strip planner it needs covers what its recording then
// allocates, so the region is sized before recording and never retried for want of memory.
TEST_F(NativeZDefocusGpuTest, TracedScratchEstimateCoversWhatTheRecordingAllocates)
{
    NodePtr zdefocus = makeCellDepthZDefocus(depthStepDepths(), false);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));

    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, GpuContextReady(), GpuFrameDone());
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    ASSERT_TRUE(result.cpuFallbackReasons.empty()) << ZDefocus::lastGpuFallback();
    const std::uint64_t allocated = ZDefocus::lastGpuScratchBytes();
    const std::uint64_t estimate = ZDefocus::lastGpuScratchEstimate();
    EXPECT_GT(allocated, 0u);
    EXPECT_GE(estimate, allocated);
    EXPECT_EQ(0, result.gpuRegionRetries);
    EXPECT_EQ(0, result.gpuStripHalvings);
}

// Opt-in with NATRON_ZDEFOCUS_4K=1: the 4K traced frame under a pool budget below its whole
// working set is planned as strips that fit, so no strip runs out of memory and is retried.
TEST_F(NativeZDefocusGpuTest, FourKWide22TracedUnderAPoolBudgetNeedsNoRetry)
{
    if (!fourKRequested()) {
        std::cout << "skipped: set NATRON_ZDEFOCUS_4K=1 to run the 4K cases\n";

        return;
    }
    const unsigned long long kBudget = 6ull << 30;
    NodePtr zdefocus = makeFourKWide22ZDefocus();
    ASSERT_TRUE(bool(zdefocus));

    const RectI window(0, 0, kFourKWidth, kFourKHeight);
    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, window, kTime, [kBudget](std::string*) {
        appPTR->getGpuContext()->runtime()->pool().setUserBudget(kBudget);

        return true;
    });
    if (result.skipped) {
        std::cout << "skipped: no GPU device\n";

        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << "the region fell back to the CPU: " << ZDefocus::lastGpuFallback();
    EXPECT_TRUE(result.cpuFallbackReasons.empty());
    EXPECT_GT(ZDefocus::lastGpuScratchEstimate(), 0u);
    EXPECT_GE(ZDefocus::lastGpuScratchEstimate(), ZDefocus::lastGpuScratchBytes());
    EXPECT_EQ(0, result.gpuRegionRetries);
    EXPECT_EQ(0, result.gpuStripHalvings);
    EXPECT_LE(result.poolPeakBytes, kBudget);

    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, kZDefocusTolerance);
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}
#endif // NATRON_HAVE_GPU

#ifdef NATRON_HAVE_GPU
// An abort while the slices run stops the device within the command buffer it is in: a slice's
// passes and its gather's bands of rows each end one, so nothing of a later slice runs.
TEST_F(NativeZDefocusGpuTest, AnAbortMidRenderStopsBeforeTheNextSlice)
{
    // Above the largest single pass's charge, ten per pixel of the wide domain, so that a batch
    // holding more than twice it means a pass was not charged as it was recorded.
    const std::uint64_t kBatchWork = (std::uint64_t)1 << 23;
    const int kBatchesBeforeAbort = 3;
    NodePtr zdefocus = makeWideHaloZDefocus();
    ASSERT_TRUE(bool(zdefocus));
    // The fill's floods give every slice many batches of work.
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));
    ASSERT_GT(thinLensHalo(zdefocus), kWideHalo);

    const AbortedFrameResult result = renderAbortedFrame(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, kBatchWork, kBatchesBeforeAbort);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.error.empty()) << result.error;
    EXPECT_TRUE(result.fired) << "the frame ended before the abort";
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, result.code);
    EXPECT_FALSE(result.hasPlanes);
    EXPECT_TRUE(result.fallbacks.empty()) << "the abort moved work to the CPU";
    EXPECT_EQ(0, result.batchesAfterAbort) << "work ran after the abort";
    EXPECT_LT(result.abortToEndMs, 2000.);
    EXPECT_GT(result.largestBatchWork, 0u) << "the render charged no work";
    EXPECT_LT(result.largestBatchWork, 9 * kBatchWork) << "a command buffer held a whole gather";
    EXPECT_LE(result.liveAfter, result.liveBefore) << "the aborted render still holds pool buffers";
}

// The GPU builds every kernel of an aperture with layers on the host before its first dispatch,
// which at large sizes takes minutes: an abort once the first kernel is built stops the build,
// leaving kernels for the next frame to build.
TEST_F(NativeZDefocusGpuKernelBuildTest, AnAbortWhileTheTracedKernelsBuildStopsTheBuild)
{
    // The device draws other traced kernels itself, and has no FFT path for these.
    const FftModeGuard fft(ZDefocusFftMode::Never);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, true));
    ASSERT_TRUE(setKnobValues(zdefocus, "apertureDustStrength", { 0.5 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLensColour, { 1. }));
    // An aspect ratio no other case uses, so that none of its kernels is in the shared cache.
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 1.37 }));
    ASSERT_TRUE(rendersOnGpu(zdefocus));

    const std::shared_ptr<BokehRunCache>& cache = BokehRunCache::shared();
    const std::size_t before = cache->buildCount();
    const AbortedFrameResult result = renderFrameAbortedWhen(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime, [&cache, before]() {
        return cache->buildCount() > before;
    });
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.error.empty()) << result.error;
    ASSERT_TRUE(result.fired) << "the frame built no traced kernel";
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, result.code);
    EXPECT_FALSE(result.hasPlanes);
    EXPECT_TRUE(result.fallbacks.empty()) << "the abort moved work to the CPU";
    EXPECT_LT(result.abortToEndMs, 2000.);
    const std::size_t builtBeforeTheAbortEnded = cache->buildCount();

    const EndToEndResult clean = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime);
    ASSERT_TRUE(clean.ok) << clean.error;
    EXPECT_TRUE(clean.ranInRegion(zdefocus));
    EXPECT_GT(cache->buildCount(), builtBeforeTheAbortEnded) << "the aborted frame built every kernel";
    ASSERT_EQ(clean.cpu.size(), clean.gpu.size());
    const ImageDiff diff = compareImages(clean.cpu, clean.gpu, kZDefocusTolerance);
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}
#endif // NATRON_HAVE_GPU

// The traced kernels of an aperture with layers the GPU has the host build on as many threads as
// the scheduler leases it are the ones a single thread builds, so the frame is the same to the bit.
TEST_F(NativeZDefocusGpuKernelBuildTest, TracedKernelsBuiltOnOneThreadGiveTheSamePixelsAsOnMany)
{
    // The device draws other traced kernels itself, and has no FFT path for these.
    const FftModeGuard fft(ZDefocusFftMode::Never);
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    ASSERT_TRUE(bool(source) && bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, "apertureDustStrength", { 0.5 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLensColour, { 1. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 1.23 }));

    struct ThreadsPerEffectGuard {
        int saved = 0;
        ThreadsPerEffectGuard()
        {
            int toRender = 0;
            appPTR->getNThreadsSettings(&toRender, &saved);
        }
        ~ThreadsPerEffectGuard()
        {
            appPTR->setNThreadsPerEffect(saved);
        }
    } guard;

    const std::shared_ptr<BokehRunCache>& cache = BokehRunCache::shared();
    LensTrace::LensTableCache& tables = LensTrace::LensTableCache::global();
    std::vector<float> frames[2];
    for (int pass = 0; pass < 2; ++pass) {
        appPTR->setNThreadsPerEffect((pass == 0) ? 1 : guard.saved);
        // A table traced again has a new serial, so its kernels are built afresh rather than read
        // from the shared cache.
        tables.clear();
        const std::size_t before = cache->buildCount();
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, kTime);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << result.error;
        EXPECT_TRUE(result.ranInRegion(zdefocus)) << "pass " << pass;
        EXPECT_TRUE(result.cpuFallbackReasons.empty()) << "pass " << pass;
        EXPECT_GT(cache->buildCount(), before) << "pass " << pass << " built no kernel";
        frames[pass] = result.gpu;
    }
    ASSERT_EQ(frames[0].size(), frames[1].size());
    ASSERT_FALSE(frames[0].empty());
    std::size_t differing = 0;
    for (std::size_t i = 0; i < frames[0].size(); ++i) {
        differing += (std::bit_cast<std::uint32_t>(frames[0][i]) != std::bit_cast<std::uint32_t>(frames[1][i])) ? 1 : 0;
    }
    EXPECT_EQ(0u, differing);
}

// Opt-in with NATRON_ZDEFOCUS_4K=1: a 4K traced render at Max Size 256 runs wholly on the GPU,
// with no CPU fallback, and matches the CPU render within the parity bound.
TEST_F(NativeZDefocusGpuTest, FourKWide22AtMaxSize256RunsOnTheGpuAndMatchesTheCpu)
{
    if (!fourKRequested()) {
        std::cout << "skipped: set NATRON_ZDEFOCUS_4K=1 to run the 4K cases\n";

        return;
    }
    NodePtr zdefocus = makeFourKWide22ZDefocus();
    ASSERT_TRUE(bool(zdefocus));
    std::cout << "thin-lens halo " << thinLensHalo(zdefocus) << " px\n";

    const RectI window(0, 0, kFourKWidth, kFourKHeight);
    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, window, kTime);
    if (result.skipped) {
        std::cout << "skipped: no GPU device\n";

        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.ranInRegion(zdefocus));
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << "the region fell back to the CPU";
    EXPECT_TRUE(result.cpuFallbackReasons.empty());

    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, kZDefocusTolerance);
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}

// Opt-in with NATRON_ZDEFOCUS_4K=1: the 4K frame with every traced kernel gathered by FFT.
TEST_F(NativeZDefocusGpuTest, FourKWide22ByFftRunsOnTheGpuAndMatchesTheCpu)
{
    if (!fourKRequested()) {
        std::cout << "skipped: set NATRON_ZDEFOCUS_4K=1 to run the 4K cases\n";

        return;
    }
    const FftModeGuard fft(ZDefocusFftMode::Always);
    NodePtr zdefocus = makeFourKWide22ZDefocus();
    ASSERT_TRUE(bool(zdefocus));

    const RectI window(0, 0, kFourKWidth, kFourKHeight);
    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, window, kTime);
    if (result.skipped) {
        std::cout << "skipped: no GPU device\n";

        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.ranInRegion(zdefocus));
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << "the region fell back to the CPU: " << ZDefocus::lastGpuFallback();
    EXPECT_TRUE(result.cpuFallbackReasons.empty());

    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, kZDefocusTolerance);
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}

#ifdef NATRON_HAVE_GPU
// Opt-in with NATRON_ZDEFOCUS_4K=1: the same frame aborted after a few command buffers returns
// before the next slice's dispatch.
TEST_F(NativeZDefocusGpuTest, FourKWide22AbortStopsBeforeTheNextSlice)
{
    if (!fourKRequested()) {
        std::cout << "skipped: set NATRON_ZDEFOCUS_4K=1 to run the 4K cases\n";

        return;
    }
    // Above the largest single pass's charge, ten per pixel of the 4K domain.
    const std::uint64_t kBatchWork = (std::uint64_t)1 << 27;
    const int kBatchesBeforeAbort = 3;
    NodePtr zdefocus = makeFourKWide22ZDefocus();
    ASSERT_TRUE(bool(zdefocus));

    const AbortedFrameResult result = renderAbortedFrame(std::vector<NodePtr>({ zdefocus }), zdefocus, RectI(0, 0, kFourKWidth, kFourKHeight), kTime, kBatchWork, kBatchesBeforeAbort);
    if (result.skipped) {
        std::cout << "skipped: no GPU device\n";

        return;
    }
    ASSERT_TRUE(result.error.empty()) << result.error;
    EXPECT_TRUE(result.fired) << "the frame ended before the abort";
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, result.code);
    EXPECT_FALSE(result.hasPlanes);
    EXPECT_TRUE(result.fallbacks.empty()) << "the abort moved work to the CPU";
    EXPECT_EQ(0, result.batchesAfterAbort) << "work ran after the abort";
    EXPECT_LT(result.abortToEndMs, 2000.);
    EXPECT_GT(result.largestBatchWork, 0u) << "the render charged no work";
    EXPECT_LT(result.largestBatchWork, 9 * kBatchWork) << "a command buffer held a whole gather";
    EXPECT_LE(result.liveAfter, result.liveBefore) << "the aborted render still holds pool buffers";
}
#endif // NATRON_HAVE_GPU

// The side inputs are read by the probe before the frame, and the GPU renders with what it read.
TEST_F(NativeZDefocusGpuKernelBuildTest, ApertureMapMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    NodePtr map = makeApertureMap();
    ASSERT_TRUE(bool(source) && bool(zdefocus) && bool(map));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    connectNodes(map, zdefocus, kZDefocusInputAperture, true);
    ZDefocus* effect = effectOf(zdefocus);
    ASSERT_TRUE(effect != NULL);
    EXPECT_TRUE(effect->offersRenderContinuation());
    EXPECT_TRUE(effect->supportsRenderContinuationOnGpu());

    expectParity(zdefocus, "traced, RGB aperture map");
}

TEST_F(NativeZDefocusGpuTest, FrontFilterImageMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    NodePtr dirt = makeDirtFilter();
    ASSERT_TRUE(bool(source) && bool(zdefocus) && bool(dirt));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterShape, std::string("image")));
    connectNodes(dirt, zdefocus, kZDefocusInputFrontFilter, true);

    expectParity(zdefocus, "traced, image front filter, transmission");

    ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterMode, std::string("pupilPhase")));
    ASSERT_TRUE(setKnobValues(zdefocus, kFrontFilterPhaseStrength, { 1. }));
    expectParity(zdefocus, "traced, image front filter, pupil phase");
}

TEST_F(NativeZDefocusGpuTest, ImageKernelMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr zdefocus = makeZDefocus(source);
    NodePtr kernel = makeKernelImage();
    ASSERT_TRUE(bool(source) && bool(zdefocus) && bool(kernel));
    connectNodes(kernel, zdefocus, kZDefocusInputKernel, true);
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeImage)));

    expectParity(zdefocus, "image kernel");

    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamCatEye, { 0.8 }));
    expectParity(zdefocus, "image kernel, cat-eye");
}

// Whether the probe reads the Kernel input follows Kernel Type at the frame's time, not at the timeline's: animated
// between Disc and Image, a frame away from the current one renders on the GPU with the kernel of its own time.
TEST_F(NativeZDefocusGpuTest, AnimatedKernelTypeOffTheCurrentFrameStaysOnTheGpu)
{
    const double renderTime = 3.;
    getApp()->getTimeLine()->seekFrame(1, false, NULL, eTimelineChangeReasonOtherSeek);
    for (int imageAtCurrent = 0; imageAtCurrent < 2; ++imageAtCurrent) {
        const std::string name = imageAtCurrent ? "Image on the current frame, Disc on the rendered one" : "Disc on the current frame, Image on the rendered one";
        NodePtr source = makeParitySource();
        NodePtr zdefocus = makeZDefocus(source);
        NodePtr kernel = makeKernelImage();
        ASSERT_TRUE(bool(source) && bool(zdefocus) && bool(kernel)) << name;
        connectNodes(kernel, zdefocus, kZDefocusInputKernel, true);
        KnobChoice* type = dynamic_cast<KnobChoice*>(zdefocus->getKnobByName(kZDefocusParamKernelType).get());
        ASSERT_TRUE(type != NULL) << name;
        int disc = -1;
        int image = -1;
        const std::vector<ChoiceOption> entries = type->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == kZDefocusParamKernelTypeDisc) {
                disc = (int)i;
            } else if (entries[i].id == kZDefocusParamKernelTypeImage) {
                image = (int)i;
            }
        }
        ASSERT_TRUE((disc >= 0) && (image >= 0)) << name;
        type->setValueAtTime(kTime, imageAtCurrent ? image : disc, ViewSpec::all(), 0);
        type->setValueAtTime(renderTime, imageAtCurrent ? disc : image, ViewSpec::all(), 0);
        ZDefocus* effect = effectOf(zdefocus);
        ASSERT_TRUE(effect != NULL) << name;
        EXPECT_TRUE(effect->offersRenderContinuation()) << name;
        EXPECT_TRUE(effect->supportsRenderContinuationOnGpu()) << name;

        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, kWindow, renderTime);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << name << ": " << result.error;
        if (kResultOnGpu) {
            EXPECT_TRUE(result.ranInRegion(zdefocus)) << name;
            EXPECT_EQ(1u, result.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << name << ": the region fell back to the CPU";
            EXPECT_TRUE(result.cpuFallbackReasons.empty()) << name;
        } else {
            EXPECT_EQ(0u, result.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << name << ": the Result output ran on the GPU";
        }
        ASSERT_EQ(result.cpu.size(), result.gpu.size()) << name;
        const ImageDiff diff = compareImages(result.cpu, result.gpu, kZDefocusTolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        EXPECT_EQ(0u, diff.mismatches) << name << ": first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
    }
}

// Reading the side inputs on the CPU before the frame keeps ZDefocus in the region of the node
// that produces its Source.
TEST_F(NativeZDefocusGpuTest, SideInputsShareARegionWithTheSourceProducer)
{
    NodePtr source = makeParitySource();
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    NodePtr zdefocus = makeZDefocus(NodePtr());
    NodePtr map = makeApertureMap();
    NodePtr kernel = makeKernelImage();
    ASSERT_TRUE(bool(source) && bool(grade) && bool(zdefocus) && bool(map) && bool(kernel));
    connectNodes(source, grade, 0, true);
    connectNodes(grade, zdefocus, kZDefocusInputSource, true);
    ASSERT_TRUE(setKnobValues(grade, "multiply", std::vector<double>(4, 1.5)));
    ASSERT_TRUE(setDepthChannel(zdefocus, std::string(kNatronColorViewRGBA) + ".A"));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    connectNodes(map, zdefocus, kZDefocusInputAperture, true);
    connectNodes(kernel, zdefocus, kZDefocusInputKernel, true);
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeImage)));

    const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ grade, zdefocus }), zdefocus, kWindow, kTime);
    if (result.skipped) {
        return;
    }
    ASSERT_TRUE(result.ok) << result.error;
    if (!kResultOnGpu) {
        // No region holds a node that renders on the CPU, so only the render is checked.
        EXPECT_EQ(0u, result.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << "the Result output ran on the GPU";
        ASSERT_EQ(result.cpu.size(), result.gpu.size());
        EXPECT_EQ(0u, compareImages(result.cpu, result.gpu, kZDefocusTolerance).mismatches);

        return;
    }

    int holding = 0;
    bool together = true;
    for (const std::vector<NodePtr>& nodes : result.regionNodes) {
        const bool hasGrade = std::find(nodes.begin(), nodes.end(), grade) != nodes.end();
        const bool hasZDefocus = std::find(nodes.begin(), nodes.end(), zdefocus) != nodes.end();
        if (hasGrade || hasZDefocus) {
            ++holding;
            together = together && hasGrade && hasZDefocus;
        }
    }
    EXPECT_EQ(1, holding);
    EXPECT_TRUE(together);
    EXPECT_TRUE(result.ranInRegion(zdefocus));
    EXPECT_EQ(1u, result.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << "the region fell back to the CPU";
    EXPECT_TRUE(result.cpuFallbackReasons.empty());

    ASSERT_EQ(result.cpu.size(), result.gpu.size());
    const ImageDiff diff = compareImages(result.cpu, result.gpu, kZDefocusTolerance);
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}

// The run table the GPU gathers from: after whatever words come before it, one entry per held
// kernel in LensBandRuns order, the word of its first run and its run count, 0 for a null or empty
// kernel, with a margin its centre; then each distinct kernel's runs once, in the order first met.
TEST(NativeZDefocusRunTableTest, RunTableLaysEachKernelOnceAfterTheEntries)
{
    const BokehRunCache::Runs a = std::make_shared<const std::vector<BokehRun>>(std::vector<BokehRun> { BokehRun { 1, -2, 3, 0.25f }, BokehRun { -1, 0, 1, 0.5f } });
    const BokehRunCache::Runs b = std::make_shared<const std::vector<BokehRun>>(std::vector<BokehRun> { BokehRun { 0, -1, 2, 0.75f } });
    const BokehRunCache::Runs empty = std::make_shared<const std::vector<BokehRun>>();
    LensBand band;
    band.j1 = 0;
    band.j2 = 2;
    const std::vector<uint32_t> before = { 7u, 8u, 9u };

    for (int margin = 0; margin <= 1; ++margin) {
        LensBandRuns runs;
        runs.cells.columns = 2;
        runs.cells.rows = 2;
        runs.margin = margin;
        runs.reserve({ band });
        const std::size_t n = runs.size(band);
        ASSERT_GE(n, 4u);
        for (std::size_t k = 0; k < n; ++k) {
            const BokehRunCache::Runs pick[4] = { a, b, BokehRunCache::Runs(), empty };
            runs.runs[k] = pick[k % 4];
            if (margin > 0) {
                LensCellCentre& c = runs.centres[k];
                c.x = 0.5 * (double)k;
                c.y = -0.25 * (double)k;
                c.loX = -(int)k;
                c.hiX = (int)k;
                c.loY = -1;
                c.hiY = 2;
            }
        }

        std::vector<uint32_t> words = before;
        std::size_t table = 0;
        appendLensRunTable(runs, band, &words, &table);

        const std::size_t stride = (margin > 0) ? 8 : 2;
        std::vector<uint32_t> expected = before;
        expected.resize(before.size() + stride * n, 0u);
        std::vector<const std::vector<BokehRun>*> laid;
        std::vector<uint32_t> firstWord;
        for (std::size_t k = 0; k < n; ++k) {
            const BokehRunCache::Runs& kernel = runs.runs[k];
            if (!kernel || kernel->empty()) {
                continue;
            }
            const std::size_t at = (std::size_t)(std::find(laid.begin(), laid.end(), kernel.get()) - laid.begin());
            if (at == laid.size()) {
                laid.push_back(kernel.get());
                firstWord.push_back((uint32_t)expected.size());
                for (const BokehRun& run : *kernel) {
                    expected.push_back((uint32_t)run.dy);
                    expected.push_back((uint32_t)run.dx0);
                    expected.push_back((uint32_t)run.length);
                    expected.push_back(std::bit_cast<uint32_t>(run.weight));
                }
            }
            uint32_t* const entry = expected.data() + before.size() + stride * k;
            entry[0] = firstWord[at];
            entry[1] = (uint32_t)kernel->size();
            if (margin > 0) {
                const LensCellCentre& c = runs.centres[k];
                entry[2] = std::bit_cast<uint32_t>((float)c.x);
                entry[3] = std::bit_cast<uint32_t>((float)c.y);
                entry[4] = (uint32_t)c.loX;
                entry[5] = (uint32_t)c.hiX;
                entry[6] = (uint32_t)c.loY;
                entry[7] = (uint32_t)c.hiY;
            }
        }
        EXPECT_EQ(before.size(), table) << margin;
        EXPECT_EQ(2u, laid.size()) << margin;
        EXPECT_TRUE(expected == words) << margin;
    }
}

namespace {

// Turns ZDefocus's tile skipping off while it lives, and back on whatever the test does.
struct NoGpuTileSkipping {
    NoGpuTileSkipping()
    {
        ZDefocus::setTileSkipping(false);
    }

    ~NoGpuTileSkipping()
    {
        ZDefocus::setTileSkipping(true);
    }
};

// A far background with small boxes just behind, just in front of and far in front of the focus
// at 0.5, and a lone highlight, the depth in alpha: each slice holds only a few tiles.
const int kSparseWidth = 224;
const int kSparseHeight = 160;

} // anon namespace

class NativeZDefocusGpuTileSkipTest
    : public NativeZDefocusGpuTest {
protected:
    // The background's depth, then each box's, in the alpha channel. Over merges alpha as
    // a + b(1 - a), so a box's alpha is chosen for the composite to land on its depth.
    NodePtr makeSparseDepthSource(const std::vector<double>& depths)
    {
        const double background = depths[0];
        auto alphaFor = [background](double depth) { return (depth - background) / (1. - background); };
        const RectI format(0, 0, kSparseWidth, kSparseHeight);
        NodePtr source = makeConstant(format, { 0.2, 0.4, 0.6, background });
        source = makeBoxOver(source, RectI(20, 18, 52, 40), { 0.9, 0.7, 0.2, alphaFor(depths[1]) });
        source = makeBoxOver(source, RectI(150, 30, 176, 70), { 0.1, 0.8, 0.5, alphaFor(depths[2]) });
        source = makeBoxOver(source, RectI(90, 100, 120, 130), { 3., 2., 1., alphaFor(depths[3]) });

        return makeBoxOver(source, RectI(200, 140, 201, 141), { 8., 8., 8., alphaFor(depths[4]) });
    }

    NodePtr makeAlphaDepthZDefocus(const NodePtr& source)
    {
        NodePtr zdefocus = makeZDefocus(source);
        if (!zdefocus) {
            return zdefocus;
        }
        EXPECT_TRUE(setDepthChannel(zdefocus, std::string(kNatronColorViewRGBA) + ".A"));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamSize, { 14. }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 24. }));

        return zdefocus;
    }

    // Renders zdefocus on the GPU over window with tile skipping on and off, the pool poisoned so
    // that a tile read before it is written shows, and expects the same bits from both.
    void expectGpuTileSkippingIsExact(const NodePtr& zdefocus,
                                      const RectI& window,
                                      const std::string& label)
    {
        GpuPoolPoisonScope poison;
        const EndToEndResult skipped = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, window, kTime);
        if (skipped.skipped) {
            return;
        }
        ASSERT_TRUE(skipped.ok) << label << ": " << skipped.error;
        EXPECT_EQ(1u, skipped.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << label << ": the region fell back to the CPU";
        EndToEndResult everywhere;
        {
            NoGpuTileSkipping off;
            everywhere = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, window, kTime);
        }
        ASSERT_TRUE(everywhere.ok) << label << ": " << everywhere.error;
        EXPECT_EQ(1u, everywhere.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << label << ": the region fell back to the CPU";
        ASSERT_EQ(everywhere.gpu.size(), skipped.gpu.size()) << label;
        EXPECT_GT(skipped.gpu.size(), 0u) << label;
        std::size_t differing = 0;
        std::size_t first = 0;
        for (std::size_t i = 0; i < skipped.gpu.size(); ++i) {
            if (std::bit_cast<uint32_t>(skipped.gpu[i]) != std::bit_cast<uint32_t>(everywhere.gpu[i])) {
                first = differing ? first : i;
                ++differing;
            }
        }
        EXPECT_EQ(0u, differing) << label << ": first at float " << first;
        ASSERT_EQ(skipped.cpu.size(), skipped.gpu.size()) << label;
        const ImageDiff diff = compareImages(skipped.cpu, skipped.gpu, kZDefocusTolerance);
        EXPECT_EQ(0u, diff.mismatches) << label << ": against the CPU, first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
    }

    // Each case of the CPU's tile-skipping test on source: disc and blades at either edge mode,
    // Unmix with Fill Behind, the cat-eye with chromatic aberration, over the whole frame and a
    // window inside it.
    void expectThinLensCases(const NodePtr& source,
                             const std::string& label)
    {
        const RectI windows[] = { RectI(0, 0, kSparseWidth, kSparseHeight), RectI(60, 50, 170, 150) };
        NodePtr zdefocus = makeAlphaDepthZDefocus(source);
        ASSERT_TRUE(bool(zdefocus));
        for (const char* edge : { "black", "stretch" }) {
            for (const char* type : { kZDefocusParamKernelTypeDisc, kZDefocusParamKernelTypeBlades }) {
                ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(type)));
                ASSERT_TRUE(setKnobValue(zdefocus, kEdgeModeParam, std::string(edge)));
                for (const RectI& window : windows) {
                    expectGpuTileSkippingIsExact(zdefocus, window, label + ", " + edge + " " + type);
                }
            }
        }
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeDisc)));
        ASSERT_TRUE(setKnobValue(zdefocus, kEdgeModeParam, std::string("black")));

        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitUnmix)));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));
        for (const RectI& window : windows) {
            expectGpuTileSkippingIsExact(zdefocus, window, label + ", edge split and fill");
        }
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitOff)));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 0. }));

        ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamCatEye, { 1. }));
        ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamChromaticAberration, { 0.5 }));
        for (const RectI& window : windows) {
            expectGpuTileSkippingIsExact(zdefocus, window, label + ", cat-eye and chromatic aberration");
        }
    }
};

// The depth comes from nodes the GPU may render in ZDefocus's own region, so that it can be on
// the device only: skipping the gathers of the tiles a slice spreads nothing to leaves every bit
// of the GPU's render as gathering everywhere does.
TEST_F(NativeZDefocusGpuTileSkipTest, ThinLensSkippingIsBitIdentical)
{
    NodePtr source = makeSparseDepthSource({ 2., 0.52, 0.48, 0.3, 0.1 });
    ASSERT_TRUE(bool(source));

    expectThinLensCases(source, "rendered depth");
}

// The same boxes through a traced Double-Gauss, in metres, the background far behind the 10 m focus.
TEST_F(NativeZDefocusGpuTileSkipTest, TracedSkippingIsBitIdentical)
{
    // Only the run gather skips tiles. In Auto the GPU would gather every slice past cap 4 by FFT,
    // which skips none and takes over the frame watchdog's minute per frame on a software device.
    // With no FFT both devices gather the same rounded runs.
    const FftModeGuard fft(ZDefocusFftMode::Never);
    const ExactTracedRunsGuard rounded(false);
    // Against the 10 m focus the boxes blur about 0.1, 2, 8 and 5 pixels, under the Max Size of 12.
    NodePtr source = makeSparseDepthSource({ 40., 12., 3., 1., 1.5 });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeAlphaDepthZDefocus(source);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalPlane, { 10. }));
    // A software device gathers the whole frame's runs, every slice at every tile when skipping is
    // off, in over the frame watchdog's minute; a window inside the frame, which also offsets the
    // cells' tiles from the frame's, in few layers of small caps does not.
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 12. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 4. }));

    expectGpuTileSkippingIsExact(zdefocus, RectI(60, 50, 170, 150), "traced");
}

// With no room for more than three held rows of traced kernels at a time, the GPU's FFT gather
// builds each slice's kernels in several passes over the same scratch, and every bit of its
// render is as one build of the whole grid gives, which matches the CPU.
TEST_F(NativeZDefocusGpuTileSkipTest, TracedFftBuiltAFewRowsAtATimeIsBitIdentical)
{
    // A software device takes about the frame watchdog's minute on the sparse scene by FFT, so
    // this one is a narrow frame of two depths with small caps. The draft lens's 32-pixel cells cut
    // 128 rows into at least four, six or more held with the margin, which three-row builds cannot
    // cover in one.
    // Behind the 10 m focus no depth blurs a pixel of this narrow format by half a pixel, and the
    // GPU builds only the slices the frame's pixels read, so both depths sit in front of it. Over
    // merges the depth in alpha as a + b(1 - a): the box's 0.3 over the 0.5 m background is 0.65 m.
    const FftModeGuard fft(ZDefocusFftMode::Always);
    const RectI window(0, 0, 64, 128);
    NodePtr source = makeConstant(window, { 0.2, 0.4, 0.6, 0.5 });
    source = makeBoxOver(source, RectI(16, 40, 44, 90), { 3., 2., 1., 0.3 });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeAlphaDepthZDefocus(source);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalPlane, { 10. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 6. }));

    GpuPoolPoisonScope poison;
    const EndToEndResult whole = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, window, kTime);
    if (whole.skipped) {
        return;
    }
    ASSERT_TRUE(whole.ok) << whole.error;
    EXPECT_EQ(1u, whole.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << "one build: the region fell back to the CPU";
    EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "one build";
    EXPECT_GT(ZDefocus::lastGpuFftCells(), 0u) << "one build: the GPU gathered no cell by FFT";
    const std::uint64_t wholeBuilds = ZDefocus::lastGpuFftBuilds();

    EndToEndResult rows;
    std::uint64_t rowBuilds = 0;
    {
        const FftBuildBudgetGuard budget(0);
        rows = renderEndToEnd(std::vector<NodePtr>({ zdefocus }), zdefocus, window, kTime);
        rowBuilds = ZDefocus::lastGpuFftBuilds();
        EXPECT_EQ(std::string(), ZDefocus::lastGpuFallback()) << "a few rows a build";
    }
    ASSERT_TRUE(rows.ok) << rows.error;
    EXPECT_EQ(1u, rows.gpuTasksPerNode.count(zdefocus->getScriptName_mt_safe())) << "a few rows a build: the region fell back to the CPU";
    EXPECT_GT(rowBuilds, wholeBuilds) << "no slice's kernels were built in parts";

    ASSERT_EQ(whole.gpu.size(), rows.gpu.size());
    EXPECT_GT(rows.gpu.size(), 0u);
    std::size_t differing = 0;
    std::size_t first = 0;
    for (std::size_t i = 0; i < rows.gpu.size(); ++i) {
        if (std::bit_cast<uint32_t>(rows.gpu[i]) != std::bit_cast<uint32_t>(whole.gpu[i])) {
            first = differing ? first : i;
            ++differing;
        }
    }
    EXPECT_EQ(0u, differing) << "first at float " << first;
    ASSERT_EQ(rows.cpu.size(), rows.gpu.size());
    const ImageDiff diff = compareImages(rows.cpu, rows.gpu, kZDefocusTolerance);
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "against the CPU, first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}

// The parity source, which renders on the CPU, so that the region uploads the depth from RAM;
// one near cell among far ones leaves the near slices a few tiles.
TEST_F(NativeZDefocusGpuTileSkipTest, UploadedDepthSkippingIsBitIdentical)
{
    std::vector<float> depths((std::size_t)kDepthCells, kFarDepth);
    depths[0] = kNearDepth;
    NodePtr zdefocus = makeCellDepthZDefocus(depths, false);
    ASSERT_TRUE(bool(zdefocus));

    for (const char* edge : { "black", "stretch" }) {
        ASSERT_TRUE(setKnobValue(zdefocus, kEdgeModeParam, std::string(edge)));
        expectGpuTileSkippingIsExact(zdefocus, kWindow, std::string("uploaded depth, ") + edge);
    }
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitUnmix)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));
    expectGpuTileSkippingIsExact(zdefocus, kWindow, "uploaded depth, edge split and fill");
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    // Only the run gather skips tiles, which Auto would leave to the FFT past cap 4.
    const FftModeGuard fft(ZDefocusFftMode::Never);
    const ExactTracedRunsGuard rounded(false);
    expectGpuTileSkippingIsExact(zdefocus, kWindow, "uploaded depth, traced");
}
