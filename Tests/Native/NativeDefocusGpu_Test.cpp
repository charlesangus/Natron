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
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BokehKnobs.h"
#include "Engine/Nodes/Filter/Defocus.h"
#include "Engine/Nodes/Filter/FrontFilterKnobs.h"
#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// The window every case renders: the project format, which is the parity source's.
const RectI kWindow(0, 0, kParitySourceWidth, kParitySourceHeight);

// The CPU/GPU parity bound. The CPU sums each row in double, the GPU in float within blocks of 256
// pixels, so the gathers differ by a few float roundings of the row sums.
const ParityTolerance kDefocusTolerance = ParityTolerance::make(1e-5, 1e-4);

// The bound with lens aberrations: the cells' clipped and textured kernels have more runs of
// smaller weights, and so more roundings, than the plain disc.
const ParityTolerance kLensTolerance = ParityTolerance::make(1e-4, 1e-3);

GpuQuery
eligibleQuery()
{
    GpuQuery q;
    q.time = kTime;
    q.nComps = 4;
    q.bitDepth = eImageBitDepthFloat;

    return q;
}

} // namespace

class NativeDefocusGpuTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeDefocusGpu64x48", 1.));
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

    // A Defocus of `source` at `size`.
    NodePtr makeDefocus(const NodePtr& source,
                        double size)
    {
        NodePtr defocus = createNode(QString::fromUtf8(PLUGINID_NATRON_DEFOCUS), PLUGIN_MAJOR_NATRON_DEFOCUS);

        EXPECT_TRUE(bool(defocus));
        if (!defocus) {
            return defocus;
        }
        if (source) {
            connectNodes(source, defocus, kDefocusInputSource, true);
        }
        EXPECT_TRUE(setKnobValues(defocus, kDefocusParamSize, { size }));

        return defocus;
    }

    // Traces defocus through the database's Double-Gauss 50 mm at High quality or Draft.
    bool setTracedLens(const NodePtr& defocus,
                       bool high)
    {
        return setKnobValue(defocus, "lensModel", std::string("database")) && setKnobValue(defocus, "lens", std::string("Classic Designs/dgauss50")) && setKnobValue(defocus, kDefocusParamLensQuality, std::string(high ? kTracedLensParamQualityHigh : kDefocusParamLensQualityDraft));
    }

    // Traces defocus through the lens file at path at Draft quality, with the lens's colour on.
    bool setTracedLensFile(const NodePtr& defocus,
                           const char* path)
    {
        return setKnobValue(defocus, "lensModel", std::string("fromFile")) && setKnobValue(defocus, "lensFile", std::string(path)) && setKnobValue(defocus, kDefocusParamLensQuality, std::string(kDefocusParamLensQualityDraft)) && setKnobValues(defocus, kTracedLensParamColour, { 1. });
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

    static Defocus* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<Defocus*>(node->getEffectInstance().get()) : NULL;
    }

    // Renders defocus on the GPU and on the CPU over the window and expects the two within the
    // tolerance with Defocus run on the device.
    void expectParity(const NodePtr& defocus,
                      const std::string& name,
                      const ParityTolerance& tolerance = kDefocusTolerance)
    {
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ defocus }), defocus, kWindow, kTime);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << name << ": " << result.error;
        EXPECT_TRUE(result.ranInRegion(defocus)) << name;
        EXPECT_EQ(1u, result.gpuTasksPerNode.count(defocus->getScriptName_mt_safe())) << name << ": the region fell back to the CPU";

        ASSERT_EQ(result.cpu.size(), result.gpu.size()) << name;
        const ImageDiff diff = compareImages(result.cpu, result.gpu, tolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        EXPECT_EQ(0u, diff.mismatches) << name << ": first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
    }
};

// Every kernel runs on the GPU up to the halo cap; a halo beyond the cap stays on the CPU.
TEST_F(NativeDefocusGpuTest, Eligibility)
{
#ifdef NATRON_HAVE_GPU
    const bool supported = true;
#else
    const bool supported = false;
#endif
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 20.);
    Defocus* effect = effectOf(defocus);
    ASSERT_TRUE(effect != NULL);

    for (int nComps : { 1, 2, 3, 4 }) {
        GpuQuery q = eligibleQuery();
        q.nComps = nComps;
        EXPECT_EQ(supported, effect->canRenderOnGpu(q)) << nComps << " components";
    }
    {
        GpuQuery q = eligibleQuery();
        q.hasMask = true;
        EXPECT_EQ(supported, effect->canRenderOnGpu(q)) << "mask";
    }
    for (ImageBitDepthEnum depth : { eImageBitDepthByte, eImageBitDepthShort, eImageBitDepthHalf }) {
        GpuQuery q = eligibleQuery();
        q.bitDepth = depth;
        EXPECT_FALSE(effect->canRenderOnGpu(q)) << "bit depth " << (int)depth;
    }

    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeBlades)));
    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery())) << "blades";

    // The largest Size, a radius of 250, is within the cap of 256.
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSize, { 500. }));
    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery())) << "the largest size";

    // Twice as wide, a horizontal radius of 500 passes the cap.
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamAspectRatio, { 2. }));
    EXPECT_FALSE(effect->canRenderOnGpu(eligibleQuery())) << "beyond the halo cap";

    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamAspectRatio, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSize, { 20. }));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEye, { 0.8 }));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamChromaticAberration, { 0.3 }));
    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery())) << "lens aberrations";

    // Each channel's size clamps on its own to the largest, so red's kernel stays within the cap.
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSize, { 500. }));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamChromaticAberration, { 0.5 }));
    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery())) << "chromatic aberration at the largest size";
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSize, { 20. }));
    NodePtr kernel = makeConstant(RectI(0, 0, 8, 8), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(kernel));
    connectNodes(kernel, defocus, kDefocusInputKernel, true);
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeImage)));
    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery())) << "an Image kernel";
}

// The Kernel input is never read on the GPU.
TEST_F(NativeDefocusGpuTest, KernelInputIsNotReadOnTheGpu)
{
    NodePtr source = makeParitySource();
    NodePtr kernel = makeConstant(RectI(0, 0, 8, 8), { 1., 1., 1., 1. });
    NodePtr defocus = makeDefocus(source, 10.);
    Defocus* effect = effectOf(defocus);
    ASSERT_TRUE(bool(kernel) && (effect != NULL));
    connectNodes(kernel, defocus, kDefocusInputKernel, true);

    const ImageLayerDesc rgba = ImageLayerDesc::getRGBAComponents();
    EXPECT_TRUE(effect->readsGpuInput(kDefocusInputSource, rgba, kTime, ViewIdx(0)));
    EXPECT_FALSE(effect->readsGpuInput(kDefocusInputKernel, rgba, kTime, ViewIdx(0)));
}

TEST_F(NativeDefocusGpuTest, DiscMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 9.);
    ASSERT_TRUE(bool(source) && bool(defocus));

    expectParity(defocus, "disc");

    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamAspectRatio, { 0.6 }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSize, { 23. }));
    expectParity(defocus, "disc, aspect ratio 0.6");
}

TEST_F(NativeDefocusGpuTest, BladesMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 15.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeBlades)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamBlades, { 5. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamRotation, { 30. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamRoundness, { 0.3 }));

    expectParity(defocus, "five blades");
}

TEST_F(NativeDefocusGpuTest, HighlightBoostMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 11.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightThreshold, { 0.5 }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightGain, { 6. }));

    expectParity(defocus, "boost");
}

TEST_F(NativeDefocusGpuTest, HighlightGammaAndRolloffMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 11.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightThreshold, { 0.5 }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightGain, { 6. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightGamma, { 2. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamHighlightRolloff, { 4. }));

    expectParity(defocus, "boost gamma and rolloff");
}

// NaN, +Inf and -Inf in the source count as 0 in both gathers, so the CPU and the GPU agree.
TEST_F(NativeDefocusGpuTest, NonFiniteSourceMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    ASSERT_TRUE(bool(source));
    setParitySourceNonFinite(source, RectI(10, 8, 22, 18));
    NodePtr defocus = makeDefocus(source, 7.);
    ASSERT_TRUE(bool(defocus));

    expectParity(defocus, "non-finite");
}

// Each lens case of the CPU tests, over the parity source, whose cells clip and scale the kernels
// differently across the window.
TEST_F(NativeDefocusGpuTest, CatEyeMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 7.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEye, { 1. }));

    expectParity(defocus, "cat-eye", kLensTolerance);

    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamAspectRatio, { 0.5 }));
    expectParity(defocus, "cat-eye, aspect ratio 0.5", kLensTolerance);
}

TEST_F(NativeDefocusGpuTest, SwirlMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 7.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEye, { 0.6 }));
    ASSERT_TRUE(setKnobValue(defocus, kBokehParamCatEyeOrientation, std::string(kBokehParamCatEyeOrientationTangential)));

    expectParity(defocus, "swirl", kLensTolerance);
}

TEST_F(NativeDefocusGpuTest, ChromaticAberrationMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 8.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamChromaticAberration, { 0.5 }));

    expectParity(defocus, "chromatic aberration", kLensTolerance);
}

TEST_F(NativeDefocusGpuTest, CombinedLensAberrationsMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 13.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEye, { 0.8 }));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamChromaticAberration, { 0.3 }));
    ASSERT_TRUE(setKnobValues(defocus, kBokehParamSphericalAberration, { 0.5 }));

    expectParity(defocus, "cat-eye, chromatic and spherical aberrations", kLensTolerance);
}

// The window is the source's image, so the bokeh at its border reads past the image under each mode.
TEST_F(NativeDefocusGpuTest, EdgeModesMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 9.);
    ASSERT_TRUE(bool(source) && bool(defocus));

    for (const char* mode : { "black", "stretch" }) {
        ASSERT_TRUE(setKnobValue(defocus, kEdgeModeParam, std::string(mode)));
        expectParity(defocus, std::string("edge mode ") + mode);
    }
}

// A traced lens's kernels, cell by cell and blended across the cells' edges, at either quality's
// cell size, with the lens's colour on so that each channel group has its own kernels.
TEST_F(NativeDefocusGpuTest, TracedDoubleGaussMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 8.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setTracedLens(defocus, false));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamColour, { 1. }));

    expectParity(defocus, "traced, draft", kLensTolerance);

    ASSERT_TRUE(setTracedLens(defocus, true));
    expectParity(defocus, "traced, high", kLensTolerance);
}

#ifdef NATRON_HAVE_GPU
// The GPU builds every traced kernel on the host before its first dispatch: an abort once the
// first kernel is built stops the build, leaving kernels for the next frame to build.
TEST_F(NativeDefocusGpuTest, AnAbortWhileTheTracedKernelsBuildStopsTheBuild)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 8.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setTracedLens(defocus, true));
    ASSERT_TRUE(setKnobValues(defocus, "apertureDustStrength", { 0.5 }));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamColour, { 1. }));
    // An aspect ratio no other case uses, so that none of its kernels is in the shared cache.
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamAspectRatio, { 1.43 }));

    const std::shared_ptr<BokehRunCache>& cache = BokehRunCache::shared();
    const std::size_t before = cache->buildCount();
    const AbortedFrameResult result = renderFrameAbortedWhen(std::vector<NodePtr>({ defocus }), defocus, kWindow, kTime, [&cache, before]() {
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

    const EndToEndResult clean = renderEndToEnd(std::vector<NodePtr>({ defocus }), defocus, kWindow, kTime);
    ASSERT_TRUE(clean.ok) << clean.error;
    EXPECT_TRUE(clean.ranInRegion(defocus));
    EXPECT_GT(cache->buildCount(), builtBeforeTheAbortEnded) << "the aborted frame built every kernel";
    ASSERT_EQ(clean.cpu.size(), clean.gpu.size());
    const ImageDiff diff = compareImages(clean.cpu, clean.gpu, kLensTolerance);
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "first at float " << diff.firstMismatchIndex << ", worst " << diff.worstAbsolute;
}
#endif // NATRON_HAVE_GPU

// A negative Filmback Offset builds the table at a virtual focus, whose radius at infinity and
// meshes are negative: the GPU draws the kernels and the breathing as the CPU does.
TEST_F(NativeDefocusGpuTest, TracedNegativeFilmbackOffsetMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 8.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setTracedLens(defocus, false));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamColour, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSizeFromLens, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFStop, { 2. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmBackWidth, { 32. }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamFocusMethod, std::string(kDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamFilmbackOffset, { -5. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamObjectDistance, { 10. }));

    expectParity(defocus, "traced, Filmback Offset -5", kLensTolerance);

    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 1., 1. }));
    expectParity(defocus, "traced, Filmback Offset -5, breathing", kLensTolerance);
}

// Each image stage at 1 on its own, without a defocus, then distortion after one: the GPU's
// resampling positions are float throughout, the CPU's double until the filter.
TEST_F(NativeDefocusGpuTest, TracedImageStagesMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 0.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setTracedLens(defocus, false));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamColour, { 1. }));

    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 1. }));
    expectParity(defocus, "distortion", kLensTolerance);
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 0. }));

    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 1., 1. }));
    expectParity(defocus, "breathing", kLensTolerance);
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 0., 0. }));

    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamLateralCA, { 1. }));
    expectParity(defocus, "lateral chromatic aberration", kLensTolerance);
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamLateralCA, { 0. }));

    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignetting, { 1. }));
    ASSERT_TRUE(setKnobValue(defocus, kTracedLensParamVignettingMode, std::string(kTracedLensParamVignettingModeRelative)));
    expectParity(defocus, "vignetting, relative", kLensTolerance);
    ASSERT_TRUE(setKnobValue(defocus, kTracedLensParamVignettingMode, std::string(kTracedLensParamVignettingModeAbsolute)));
    expectParity(defocus, "vignetting, absolute", kLensTolerance);
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignetting, { 0. }));

    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSize, { 6. }));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 1. }));
    expectParity(defocus, "distortion after the defocus", kLensTolerance);
}

// An anamorphic lens's per-axis maps: x and y of the source position come from their own axis's
// traced maps, with the plate squeezed or desqueezed, the amounts separately and together.
TEST_F(NativeDefocusGpuTest, AnamorphicPerAxisStagesMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 0.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setTracedLensFile(defocus, NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx"));

    for (const char* plate : { kTracedLensParamAnamorphicPlateSqueezed, kTracedLensParamAnamorphicPlateDesqueezed }) {
        SCOPED_TRACE(plate);
        const std::string label = std::string(plate) + ", ";
        ASSERT_TRUE(setKnobValue(defocus, kTracedLensParamAnamorphicPlate, std::string(plate)));

        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 1. }));
        expectParity(defocus, label + "distortion", kLensTolerance);
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 0. }));

        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 1., 1. }));
        expectParity(defocus, label + "breathing", kLensTolerance);
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 2., 0.5 }));
        expectParity(defocus, label + "breathing, unequal axes", kLensTolerance);
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 0., 0. }));

        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamLateralCA, { 1. }));
        expectParity(defocus, label + "lateral chromatic aberration", kLensTolerance);
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamLateralCA, { 0. }));

        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignetting, { 1. }));
        expectParity(defocus, label + "vignetting", kLensTolerance);
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignetting, { 0. }));

        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 1. }));
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 1., 1. }));
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamLateralCA, { 1. }));
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignetting, { 1. }));
        expectParity(defocus, label + "all stages", kLensTolerance);
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 0. }));
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 0., 0. }));
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamLateralCA, { 0. }));
        ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignetting, { 0. }));
    }
}

// A rotationally symmetric lens keeps the radial maps, so the plate choice changes nothing for it
// and the stages match the CPU as for the database lens.
TEST_F(NativeDefocusGpuTest, SymmetricLensFileStagesMatchTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 0.);
    ASSERT_TRUE(bool(source) && bool(defocus));
    ASSERT_TRUE(setTracedLensFile(defocus, NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx"));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamDistortion, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamBreathing, { 1., 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamLateralCA, { 1. }));
    ASSERT_TRUE(setKnobValues(defocus, kTracedLensParamVignetting, { 1. }));

    for (const char* plate : { kTracedLensParamAnamorphicPlateSqueezed, kTracedLensParamAnamorphicPlateDesqueezed }) {
        ASSERT_TRUE(setKnobValue(defocus, kTracedLensParamAnamorphicPlate, std::string(plate)));
        expectParity(defocus, std::string("symmetric lens, ") + plate, kLensTolerance);
    }
}

// The side inputs are read by the probe before the frame, and the GPU renders with what it read.
TEST_F(NativeDefocusGpuTest, ApertureMapMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 8.);
    NodePtr map = makeConstant(RectI(0, 0, 32, 32), { 1., 0.2, 0.2, 1. });
    map = makeBoxOver(map, RectI(16, 0, 32, 32), { 0.2, 0.2, 1., 1. });
    map = makeBoxOver(map, RectI(10, 10, 22, 22), { 0.2, 1., 0.2, 1. });
    ASSERT_TRUE(bool(source) && bool(defocus) && bool(map));
    ASSERT_TRUE(setTracedLens(defocus, false));
    connectNodes(map, defocus, kDefocusInputAperture, true);
    Defocus* effect = effectOf(defocus);
    ASSERT_TRUE(effect != NULL);
    EXPECT_TRUE(effect->offersRenderContinuation());
    EXPECT_TRUE(effect->supportsRenderContinuationOnGpu());

    expectParity(defocus, "traced, RGB aperture map", kLensTolerance);
}

TEST_F(NativeDefocusGpuTest, FrontFilterImageMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 8.);
    NodePtr dirt = makeConstant(RectI(0, 0, 48, 48), { 1., 1., 1., 1. });
    dirt = makeBoxOver(dirt, RectI(6, 8, 15, 17), { 0.3, 0.3, 0.3, 1. });
    dirt = makeBoxOver(dirt, RectI(18, 28, 28, 38), { 0.2, 0.2, 0.2, 1. });
    ASSERT_TRUE(bool(source) && bool(defocus) && bool(dirt));
    ASSERT_TRUE(setTracedLens(defocus, false));
    ASSERT_TRUE(setKnobValue(defocus, kFrontFilterShape, std::string("image")));
    connectNodes(dirt, defocus, kDefocusInputFrontFilter, true);

    expectParity(defocus, "traced, image front filter, transmission", kLensTolerance);

    ASSERT_TRUE(setKnobValue(defocus, kFrontFilterMode, std::string("pupilPhase")));
    ASSERT_TRUE(setKnobValues(defocus, kFrontFilterPhaseStrength, { 1. }));
    expectParity(defocus, "traced, image front filter, pupil phase", kLensTolerance);
}

TEST_F(NativeDefocusGpuTest, ImageKernelMatchesTheCpu)
{
    NodePtr source = makeParitySource();
    NodePtr defocus = makeDefocus(source, 9.);
    NodePtr kernel = makeBoxOver(makeConstant(RectI(0, 0, 11, 11), { 1., 1., 1., 0.2 }), RectI(3, 3, 8, 8), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(source) && bool(defocus) && bool(kernel));
    connectNodes(kernel, defocus, kDefocusInputKernel, true);
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeImage)));

    expectParity(defocus, "image kernel");

    ASSERT_TRUE(setKnobValues(defocus, kBokehParamCatEye, { 0.8 }));
    expectParity(defocus, "image kernel, cat-eye", kLensTolerance);
}
