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
#include <cfloat>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeGolden.h"
#include "NativeParity.h"
#include "RenderBothWays.h"
#include "ofxNatron.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/Defocus.h"
#include "Engine/Nodes/Filter/FrontFilterKnobs.h"
#include "Engine/Nodes/Filter/LensCreativeKnobs.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/LensTableCache.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Nodes/Filter/ZDefocus.h"
#include "Engine/Nodes/Filter/ZDefocusEdgeSplit.h"
#include "Engine/Nodes/Filter/ZDefocusFill.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Noise.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Optics/FilmFormats.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Optics/ZemaxParser.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// The window every case renders: the project format, which is the parity source's.
const RectI kWindow(0, 0, kParitySourceWidth, kParitySourceHeight);

bool
renderRGBA(const NodePtr& node,
           const RectI& window,
           RenderedPlane* plane,
           double time = kTime)
{
    std::list<ImageLayerDesc> layers;
    std::vector<RenderedPlane> planes;
    std::string error;

    layers.push_back(ImageLayerDesc::getRGBAComponents());
    const bool ok = renderNodePlanesDirect(node, time, ViewIdx(0), 0, window, layers, &planes, &error);
    EXPECT_TRUE(ok) << error;
    if (!ok || (planes.size() != 1) || (planes[0].channels.size() != 4)) {
        return false;
    }
    *plane = planes[0];

    return true;
}

// Channel c of pixel (x, y) of an RGBA plane.
float
pixelAt(const RenderedPlane& plane,
        int x,
        int y,
        int c)
{
    const RectI& w = plane.window;

    return plane.pixels[((std::size_t)(y - w.y1) * w.width() + (x - w.x1)) * 4 + c];
}

std::size_t
countDiffering(const std::vector<float>& a,
               const std::vector<float>& b)
{
    std::size_t n = 0;

    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        if (!((a[i] == b[i]) || (std::isnan(a[i]) && std::isnan(b[i])))) {
            ++n;
        }
    }

    return n + (std::max(a.size(), b.size()) - std::min(a.size(), b.size()));
}

QString
persistentMessage(const NodePtr& node)
{
    QString message;
    int type = 0;

    // getPersistentMessage appends to its out parameter.
    node->getPersistentMessage(&message, &type, false);

    return message;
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

// Pixels whose red exceeds threshold.
std::size_t
countRedAbove(const RenderedPlane& plane,
              float threshold)
{
    std::size_t n = 0;

    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            if (pixelAt(plane, x, y, 0) > threshold) {
                ++n;
            }
        }
    }

    return n;
}

GoldenVariant
goldenVariant(const std::string& name,
              bool mask,
              const std::function<bool(const GoldenGraph&)>& apply)
{
    GoldenVariant v;

    v.name = name;
    v.mask = mask;
    v.apply = apply;

    return v;
}

// Sets the FFT gather's mode and whether traced kernels gather over their exact weights, and puts
// both back on leaving the scope.
class FftModeGuard {
public:
    explicit FftModeGuard(ZDefocusFftMode mode,
                          bool exactRuns = false)
        : _mode(ZDefocus::fftMode())
        , _exact(ZDefocus::exactTracedRuns())
    {
        ZDefocus::setFftMode(mode);
        ZDefocus::setExactTracedRuns(exactRuns);
    }

    ~FftModeGuard()
    {
        ZDefocus::setFftMode(_mode);
        ZDefocus::setExactTracedRuns(_exact);
    }

    FftModeGuard(const FftModeGuard&) = delete;
    FftModeGuard& operator=(const FftModeGuard&) = delete;

private:
    ZDefocusFftMode _mode;
    bool _exact;
};

bool
fourKRequested()
{
    const char* v = std::getenv("NATRON_ZDEFOCUS_4K");

    return v && (std::string(v) == "1");
}

struct AbortedCpuRender {
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
    bool fired = false;
    double abortToEndMs = 0.;
    std::string error;
};

/**
 * @brief Renders the RGBA plane of `node` over `window` through renderRoI on this thread, with the
 * cache bypassed, and aborts the render from another thread once `trigger` first answers true.
 * abortToEndMs is the time from the abort to renderRoI's return.
 **/
AbortedCpuRender
renderAbortedWhen(const NodePtr& node,
                  const RectI& window,
                  const std::function<bool()>& trigger)
{
    AbortedCpuRender result;
    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    ParallelRenderArgsSetter frameArgs(kTime,
                                       ViewIdx(0),
                                       false /*isRenderUserInteraction*/,
                                       false /*isSequential*/,
                                       abortInfo,
                                       node,
                                       0 /*textureIndex*/,
                                       node->getApp()->getTimeLine().get(),
                                       NodePtr(),
                                       false /*isAnalysis*/,
                                       false /*draftMode*/,
                                       RenderStatsPtr());
    EffectInstancePtr effect = node->getEffectInstance();
    const RectD canonicalWindow = window.toCanonical_noClipping(0, effect->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
    FrameRequestMap request;
    if (EffectInstance::computeRequestPass(kTime, ViewIdx(0), 0 /*mipmapLevel*/, canonicalWindow, node, request) == eStatusFailed) {
        result.error = "request pass failed";

        return result;
    }
    frameArgs.updateNodesRequest(request);

    std::list<ImageLayerDesc> components;
    components.push_back(ImageLayerDesc::getRGBAComponents());
    EffectInstance::RenderRoIArgs args(kTime,
                                       RenderScale::fromMipmapLevel(0),
                                       0 /*mipmapLevel*/,
                                       ViewIdx(0),
                                       true /*byPassCache*/,
                                       window,
                                       RectD(),
                                       components,
                                       eImageBitDepthFloat,
                                       false /*calledFromGetImage*/,
                                       0 /*caller*/,
                                       eStorageModeRAM,
                                       kTime);

    std::atomic<bool> finished { false };
    std::atomic<bool> fired { false };
    std::chrono::steady_clock::time_point firedAt;
    std::thread watcher([&]() {
        while (!finished.load()) {
            if (trigger()) {
                firedAt = std::chrono::steady_clock::now();
                fired.store(true);
                abortInfo->setAborted();

                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    std::map<ImageLayerDesc, ImagePtr> planes;
    try {
        result.code = effect->renderRoI(args, &planes);
    } catch (const std::exception& e) {
        result.code = EffectInstance::eRenderRoIRetCodeFailed;
        result.error = std::string("renderRoI threw: ") + e.what();
    }
    const std::chrono::steady_clock::time_point endedAt = std::chrono::steady_clock::now();
    finished.store(true);
    watcher.join();
    result.fired = fired.load();
    if (result.fired) {
        result.abortToEndMs = std::chrono::duration<double, std::milli>(endedAt - firedAt).count();
    }

    return result;
}
} // namespace

class NativeZDefocusTest
    : public BaseTest {
protected:
    void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeZDefocus64x48", 1.));
        // Fails harmlessly when another test opened the database first, from the same archive.
        Optics::LensDatabase::setSharedArchivePath(NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz");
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

    /**
     * A ZDefocus of `source` reading its depth from `depthChannel`, in Manual mode at `size`. Unless
     * shipping, at 16 fixed layers with Edge Split and Fill Behind off, which the tests here measure
     * the gather's own properties against; shipping keeps the node's defaults.
     **/
    NodePtr makeZDefocus(const NodePtr& source,
                         const std::string& depthChannel,
                         double focalPlane,
                         double size,
                         bool shipping = false)
    {
        NodePtr zdefocus = createNode(QString::fromUtf8(PLUGINID_NATRON_ZDEFOCUS), PLUGIN_MAJOR_NATRON_ZDEFOCUS);

        EXPECT_TRUE(bool(zdefocus));
        if (!zdefocus) {
            return zdefocus;
        }
        if (source) {
            connectNodes(source, zdefocus, kZDefocusInputSource, true);
        }
        EXPECT_TRUE(setDepthChannel(zdefocus, depthChannel));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalPlane, { focalPlane }));
        EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamSize, { size }));
        if (!shipping) {
            EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 16. }));
            EXPECT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitOff)));
            EXPECT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 0. }));
        }

        return zdefocus;
    }

    void checkCellsBlendWithoutDoubling(bool high);
    void checkNoCellSeams(bool high, const char* lensFile = nullptr);

    // Makes the project format width by height, so that a traced lens spans several cells.
    void setFormat(int width,
                   int height)
    {
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(false);
        project->setOrAddProjectFormat(Format(0, 0, width, height, "nativeZDefocusCells", 1.));
    }

    // Puts zdefocus in Lens mode with depth as distance, through the 50 mm Double-Gauss at f/2
    // focused at 10 m, on a 32 mm film back, at Draft or High quality.
    bool setTracedDoubleGauss(const NodePtr& zdefocus,
                              bool high = false)
    {
        return setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)) && setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)) && setKnobValues(zdefocus, kZDefocusParamFocalLength, { 50. }) && setKnobValues(zdefocus, kZDefocusParamFStop, { 2. }) && setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 32. }) && setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(high ? kZDefocusParamLensQualityHigh : kZDefocusParamLensQualityDraft)) && setKnobValue(zdefocus, "lensModel", std::string("database")) && setKnobValue(zdefocus, "lens", std::string("Classic Designs/dgauss50"));
    }

    // Two points in metres, far and near, over a traced Double-Gauss whose knob name animates from
    // before at kTime to after a frame later: rendering the later frame changes the value with no knob
    // change in between.
    NodePtr makeAnimatedTracedZDefocus(const char* name,
                                       double before,
                                       double after)
    {
        NodePtr background = makeConstant(kWindow, { 0., 0., 0., 100. });
        NodePtr farPoint = makeBoxOver(background, RectI(16, 24, 17, 25), { 1., 1., 1., 100. });
        NodePtr source = makeBoxOver(farPoint, RectI(46, 24, 47, 25), { 1., 1., 1., 1. });
        NodePtr zdefocus = source ? makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.) : NodePtr();
        if (!zdefocus || !setTracedDoubleGauss(zdefocus) || !setKnobValue(zdefocus, kZDefocusParamSceneUnit, std::string(kZDefocusParamSceneUnitMetres))
            || !setKnobValues(zdefocus, kZDefocusParamMaxSize, { 30. })) {
            return NodePtr();
        }
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(zdefocus->getKnobByName(name));
        if (!knob) {
            return NodePtr();
        }
        knob->setValueAtTime(kTime, before, ViewSpec::all(), 0);
        knob->setValueAtTime(kTime + 1., after, ViewSpec::all(), 0);

        return zdefocus;
    }

    // A lens-model node over points 0.3 m away, about 8 pixels across, with the front filter knobs untouched.
    NodePtr makeFrontFilterNode(const NodePtr& source)
    {
        NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
        if (!zdefocus) {
            return zdefocus;
        }
        setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance));
        setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens));
        setKnobValues(zdefocus, kZDefocusParamFocalLength, { 50. });
        setKnobValues(zdefocus, kZDefocusParamFStop, { 2. });
        setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 32. });
        setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(kZDefocusParamLensQualityDraft));

        return zdefocus;
    }
};

// Each suite is a ctest entry of its own. The cases that bake their own lens tables, which take
// seconds to a minute each in a debug build, sit in these, so that no one entry nears its timeout
// beside the others under `ctest -j`. Cases that share a bake stay in one suite: the bakes are
// shared within a process only.
class NativeZDefocusFieldGridTest
    : public NativeZDefocusTest {
};

class NativeZDefocusCreativeTest
    : public NativeZDefocusTest {
};

class NativeZDefocusPupilPhaseTest
    : public NativeZDefocusTest {
};

class NativeZDefocusSmallFilmBackTest
    : public NativeZDefocusTest {
protected:
    // The traced Double-Gauss on half a millimetre of film back: its circle at infinity is hundreds
    // of pixels across, far past a Max Size of 40 two to one, so most slices are capped.
    bool setSmallFilmBack(const NodePtr& zdefocus)
    {
        return setTracedDoubleGauss(zdefocus) && setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 0.5 }) && setKnobValues(zdefocus, kZDefocusParamMaxSize, { 40. }) && setKnobValues(zdefocus, kZDefocusParamAspectRatio, { 2. }) && setKnobValues(zdefocus, kZDefocusParamLayers, { 8. });
    }

    /**
     * Depth in alpha: far behind the focus, then boxes just behind, just in front of and far in
     * front of it, through the small film back. Sets source, when given, to the image defocused.
     **/
    NodePtr makeSmallFilmBackScene(NodePtr* source = nullptr)
    {
        NodePtr image = makeConstant(kWindow, { 0.2, 0.4, 0.6, 2. });
        image = makeBoxOver(image, RectI(8, 6, 30, 20), { 0.9, 0.7, 0.2, 0.52 });
        image = makeBoxOver(image, RectI(36, 10, 58, 30), { 0.1, 0.8, 0.5, 0.48 });
        image = makeBoxOver(image, RectI(20, 26, 40, 42), { 3., 2., 1., 0.3 });
        image = makeBoxOver(image, RectI(50, 40, 51, 41), { 8., 8., 8., 2. });
        if (source) {
            *source = image;
        }
        EXPECT_TRUE(bool(image));
        if (!image) {
            return image;
        }
        NodePtr zdefocus = makeZDefocus(image, std::string(kNatronColorViewRGBA) + ".A", 0.5, 0.);
        EXPECT_TRUE(bool(zdefocus));
        if (zdefocus) {
            EXPECT_TRUE(setSmallFilmBack(zdefocus));
        }

        return zdefocus;
    }
};

// Every pixel at the focal plane leaves the image unchanged bit for bit, through the layered
// passes; moving the focus away does change it.
TEST_F(NativeZDefocusTest, AllAtTheFocalPlaneIsBitIdentical)
{
    // Opaque everywhere, so the alpha depth is 1 throughout while the colour varies.
    NodePtr background = makeConstant(kWindow, { 0., 0.2, 0.7, 1. });
    NodePtr source = makeBoxOver(background, RectI(20, 14, 44, 34), { 1., 0.5, 0.25, 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 1., 20.);
    ASSERT_TRUE(bool(zdefocus));

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(source, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalPlane, { 0.5 }));
    RenderedPlane blurred;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &blurred));
    EXPECT_LT(0u, countDiffering(expected.pixels, blurred.pixels));
}

// A non-finite source pixel contributes nothing to any slice, in focus or not, so no NaN or
// infinity reaches the output.
TEST_F(NativeZDefocusTest, NonFiniteSourceLeavesTheOutputFinite)
{
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    setParitySourceNonFinite(source, RectI(10, 8, 22, 18));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 0.5, 9.);
    ASSERT_TRUE(bool(zdefocus));

    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane));
    for (float v : plane.pixels) {
        ASSERT_TRUE(std::isfinite(v));
    }
}

// With lens aberrations too: a slice that leaves a channel group sharp weighs a non-finite pixel
// it gives no weight to as 0, not as 0 times the pixel.
TEST_F(NativeZDefocusTest, LensNonFiniteSourceLeavesTheOutputFinite)
{
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    setParitySourceNonFinite(source, RectI(10, 8, 22, 18));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 0.5, 9.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamCatEye, { 1. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamChromaticAberration, { 0.5 }));

    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane));
    for (float v : plane.pixels) {
        ASSERT_TRUE(std::isfinite(v));
    }
}

// A constant depth defocuses the whole image with one kernel: Defocus's at the same size, away
// from the borders where ZDefocus normalises by the coverage the image leaves.
TEST_F(NativeZDefocusTest, ConstantDepthMatchesDefocus)
{
    NodePtr background = makeConstant(kWindow, { 0., 0.2, 0.7, 1. });
    NodePtr box = makeBoxOver(background, RectI(20, 14, 44, 34), { 1., 0.5, 0.25, 1. });
    NodePtr source = makeBoxOver(box, RectI(30, 20, 33, 23), { 4., 3., 0.1, 1. });
    ASSERT_TRUE(bool(source));
    // Focused at infinity, every pixel at distance 1 is in front, at Max Size.
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 0., 20.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 12. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeBlades)));

    NodePtr defocus = createNode(QString::fromUtf8(PLUGINID_NATRON_DEFOCUS), PLUGIN_MAJOR_NATRON_DEFOCUS);
    ASSERT_TRUE(bool(defocus));
    connectNodes(source, defocus, kDefocusInputSource, true);
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSize, { 12. }));
    ASSERT_TRUE(setKnobValue(defocus, kDefocusParamKernelType, std::string(kDefocusParamKernelTypeBlades)));

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    // The kernel's radius is 6: from 7 pixels in, it stays inside the image.
    double worst = 0.;
    for (int y = kWindow.y1 + 7; y < kWindow.y2 - 7; ++y) {
        for (int x = kWindow.x1 + 7; x < kWindow.x2 - 7; ++x) {
            for (int c = 0; c < 4; ++c) {
                const double e = pixelAt(expected, x, y, c);
                worst = std::max(worst, std::fabs((double)pixelAt(actual, x, y, c) - e) / std::max(1., std::fabs(e)));
            }
        }
    }
    // Dividing by a coverage of 1 up to float rounding.
    EXPECT_LE(worst, 1e-5);
}

// The Aperture input: a white map leaves the defocus as it is, a black one blocks all the light.
TEST_F(NativeZDefocusTest, ApertureMapShapesTheKernelAndBlackBlocksAll)
{
    NodePtr background = makeConstant(kWindow, { 0., 0.2, 0.7, 1. });
    NodePtr source = makeBoxOver(background, RectI(30, 20, 33, 23), { 4., 3., 0.1, 1. });
    ASSERT_TRUE(bool(source));
    const std::string depth = std::string(kNatronColorViewRGBA) + ".A";
    NodePtr plain = makeZDefocus(source, depth, 0., 20.);
    NodePtr white = makeZDefocus(source, depth, 0., 20.);
    NodePtr blocked = makeZDefocus(source, depth, 0., 20.);
    NodePtr whiteMap = makeConstant(RectI(0, 0, 16, 16), { 1., 1., 1., 1. });
    NodePtr blackMap = makeConstant(RectI(0, 0, 16, 16), { 0., 0., 0., 1. });
    ASSERT_TRUE(bool(plain) && bool(white) && bool(blocked) && bool(whiteMap) && bool(blackMap));
    for (const NodePtr& node : { plain, white, blocked }) {
        ASSERT_TRUE(setKnobValues(node, kZDefocusParamMaxSize, { 12. }));
    }
    connectNodes(whiteMap, white, kZDefocusInputAperture, true);
    connectNodes(blackMap, blocked, kZDefocusInputAperture, true);

    RenderedPlane expected, actual, identity, passed;
    ASSERT_TRUE(renderRGBA(plain, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(white, kWindow, &actual));
    double worst = 0.;
    for (std::size_t i = 0; i < expected.pixels.size(); ++i) {
        worst = std::max(worst, std::fabs((double)actual.pixels[i] - expected.pixels[i]) / std::max(1., (double)std::fabs(expected.pixels[i])));
    }
    EXPECT_LE(worst, 1e-5);

    ASSERT_TRUE(renderRGBA(source, kWindow, &identity));
    ASSERT_TRUE(renderRGBA(blocked, kWindow, &passed));
    EXPECT_EQ(0u, countDiffering(identity.pixels, passed.pixels));
    EXPECT_EQ(QString::fromUtf8(Defocus::apertureBlocksAllMessage().c_str()), persistentMessage(blocked));
}

TEST_F(NativeZDefocusTest, FrontFilterOffIsBitIdenticalAndImageWithoutInputBehavesAsOff)
{
    NodePtr black = makeConstant(kWindow, { 0., 0., 0., 0.3 });
    NodePtr points = makeBoxOver(black, RectI(52, 24, 53, 25), { 1., 1., 1., 0.3 });
    NodePtr plain = makeFrontFilterNode(points);
    NodePtr imageNoInput = makeFrontFilterNode(points);
    ASSERT_TRUE(bool(plain) && bool(imageNoInput));
    ASSERT_TRUE(setKnobValue(imageNoInput, kFrontFilterShape, std::string("image")));

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(plain, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(imageNoInput, kWindow, &actual));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));

    // Off ignores a connected input.
    NodePtr filter = makeConstant(kWindow, { 0.3, 0.3, 0.3, 1. });
    NodePtr offConnected = makeFrontFilterNode(points);
    ASSERT_TRUE(bool(filter) && bool(offConnected));
    connectNodes(filter, offConnected, kZDefocusInputFrontFilter, true);
    RenderedPlane off;
    ASSERT_TRUE(renderRGBA(offConnected, kWindow, &off));
    EXPECT_EQ(0u, countDiffering(expected.pixels, off.pixels));
}

// A right-side cell's patch of the filter moves towards the filter's left as the parallax grows, so
// the dark end of a filter that brightens to the right covers more of its kernel and the left of the
// kernel's light shrinks. A filter with a hard dark half would not show it: that half is already as
// dark as the filter gets, and the kernel's shares can only move towards even. The filter is larger
// than the element so that the moved patch stays on the image: past its edge the filter is clear,
// which would brighten the side the patch moves towards.
// The point shares the plane's depth, so every pixel lands in the same slices with the same
// weights and the measure is a fixed blend of those slices' kernels, whatever the compositing. A
// point of alpha 0.3 laid over the plane would be 0.51 deep, behind the plane, and its share would
// also depend on how the plane's nearer slices hide or add to its light.
TEST_F(NativeZDefocusTest, FrontFilterParallaxDarkensTheFarSideOfProceduralKernels)
{
    const int px = 52;
    const int py = 24;
    NodePtr black = makeConstant(kWindow, { 0., 0., 0., 0.3 });
    NodePtr points = makeBoxOver(black, RectI(px, py, px + 1, py + 1), { 1., 1., 1., 0. });
    NodePtr filter = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    ASSERT_TRUE(bool(points) && bool(filter));
    ASSERT_TRUE(setKnobValues(filter, kRampParamPoint0, { (double)kWindow.x1, 0. }));
    ASSERT_TRUE(setKnobValues(filter, kRampParamPoint1, { (double)kWindow.x2, 0. }));
    ASSERT_TRUE(setKnobValues(filter, kRampParamColor0, { 0.05, 0.05, 0.05, 1. }));
    ASSERT_TRUE(setKnobValues(filter, kRampParamColor1, { 1., 1., 1., 1. }));

    // The share of the kernel's light that lands left of the point.
    const auto leftShare = [&](double parallax) {
        NodePtr zdefocus = makeFrontFilterNode(points);
        EXPECT_TRUE(bool(zdefocus));
        EXPECT_TRUE(setKnobValue(zdefocus, kFrontFilterShape, std::string("image")));
        EXPECT_TRUE(setKnobValues(zdefocus, kFrontFilterSize, { 1.5 }));
        EXPECT_TRUE(setKnobValues(zdefocus, kFrontFilterParallax, { parallax }));
        connectNodes(filter, zdefocus, kZDefocusInputFrontFilter, true);
        RenderedPlane plane;
        EXPECT_TRUE(renderRGBA(zdefocus, kWindow, &plane));
        double left = 0.;
        double total = 0.;
        for (int y = py - 8; y <= py + 8; ++y) {
            for (int x = px - 8; x <= px + 8; ++x) {
                const double v = pixelAt(plane, x, y, 0);
                total += v;
                if (x < px) {
                    left += v;
                }
            }
        }
        EXPECT_GT(total, 0.);

        return (total > 0.) ? left / total : 0.;
    };

    const double none = leftShare(0.);
    const double some = leftShare(0.25);
    const double lots = leftShare(0.5);
    EXPECT_LT(some, none);
    EXPECT_LT(lots, some);
}

// A round filter clips the kernels at the corner into cat-eyes and leaves the centre alone.
TEST_F(NativeZDefocusTest, FrontFilterRoundClipsCornerKernelsOfATracedLens)
{
    const int centreX = 32;
    const int centreY = 24;
    const int cornerX = 52;
    const int cornerY = 38;
    NodePtr black = makeConstant(kWindow, { 0., 0., 0., 0.3 });
    NodePtr centre = makeBoxOver(black, RectI(centreX, centreY, centreX + 1, centreY + 1), { 1., 1., 1., 0.3 });
    NodePtr points = makeBoxOver(centre, RectI(cornerX, cornerY, cornerX + 1, cornerY + 1), { 1., 1., 1., 0.3 });
    NodePtr off = makeFrontFilterNode(points);
    ASSERT_TRUE(bool(off));
    ASSERT_TRUE(setTracedDoubleGauss(off));
    RenderedPlane a;
    ASSERT_TRUE(renderRGBA(off, kWindow, &a));

    // The filter is a little larger than the element, so the centre kernel, whose rays cross the whole
    // element, sits inside it. The parallax moves the patch a corner cell sees off the element's centre,
    // towards its field or away from it; the side that moves it outwards clips the kernel.
    const auto sum = [](const RenderedPlane& plane, int cx, int cy) {
        double total = 0.;
        for (int dy = -8; dy <= 8; ++dy) {
            for (int dx = -8; dx <= 8; ++dx) {
                const double v = pixelAt(plane, cx + dx, cy + dy, 0);
                EXPECT_TRUE(std::isfinite(v));
                total += v;
            }
        }

        return total;
    };
    const auto difference = [&a](const RenderedPlane& plane, int cx, int cy) {
        double total = 0.;
        for (int dy = -8; dy <= 8; ++dy) {
            for (int dx = -8; dx <= 8; ++dx) {
                total += std::fabs((double)pixelAt(plane, cx + dx, cy + dy, 0) - pixelAt(a, cx + dx, cy + dy, 0));
            }
        }

        return total;
    };
    double centreDifference = 0.;
    double cornerDifference = 0.;
    for (double parallax : { -1., 1. }) {
        NodePtr round = makeFrontFilterNode(points);
        ASSERT_TRUE(bool(round));
        ASSERT_TRUE(setTracedDoubleGauss(round));
        ASSERT_TRUE(setKnobValue(round, kFrontFilterShape, std::string("round")));
        ASSERT_TRUE(setKnobValues(round, kFrontFilterSize, { 1.3 }));
        ASSERT_TRUE(setKnobValues(round, kFrontFilterParallax, { parallax }));
        RenderedPlane b;
        ASSERT_TRUE(renderRGBA(round, kWindow, &b));
        for (int dy = -8; dy <= 8; ++dy) {
            for (int dx = -8; dx <= 8; ++dx) {
                centreDifference = std::max(centreDifference, std::fabs((double)pixelAt(a, centreX + dx, centreY + dy, 0) - pixelAt(b, centreX + dx, centreY + dy, 0)));
            }
        }
        cornerDifference = std::max(cornerDifference, difference(b, cornerX, cornerY));
    }
    EXPECT_LT(centreDifference, 1e-4) << "the centre kernel is inside the filter";
    EXPECT_GT(sum(a, cornerX, cornerY), 0.);
    EXPECT_GT(cornerDifference, 0.1 * sum(a, cornerX, cornerY)) << "the corner kernel is clipped";
}

TEST_F(NativeZDefocusTest, FrontFilterIsPartOfTheCacheKey)
{
    BokehRunCache cache;
    BokehShapeParams shape;
    const BokehRunCache::Runs plain = cache.runs(shape, 7.5, 7.5);
    shape.frontFilter.shape = BokehFrontFilter::Shape::Round;
    shape.frontFilter.size = 0.8;
    const BokehRunCache::Runs round = cache.runs(shape, 7.5, 7.5);
    const BokehRunCache::Runs roundAgain = cache.runs(shape, 7.5, 7.5);
    shape.frontFilter.size = 0.6;
    const BokehRunCache::Runs smaller = cache.runs(shape, 7.5, 7.5);
    shape.filterSlopeX = 0.5;
    const BokehRunCache::Runs moved = cache.runs(shape, 7.5, 7.5);
    EXPECT_NE(plain.get(), round.get());
    EXPECT_EQ(round.get(), roundAgain.get());
    EXPECT_NE(round.get(), smaller.get());
    EXPECT_NE(smaller.get(), moved.get());
}

TEST_F(NativeZDefocusTest, BlackFrontFilterImageLeavesTheInputAndSaysItBlocksAll)
{
    NodePtr black = makeConstant(kWindow, { 0., 0., 0., 0.3 });
    NodePtr points = makeBoxOver(black, RectI(52, 24, 53, 25), { 1., 1., 1., 0.3 });
    NodePtr blocked = makeFrontFilterNode(points);
    NodePtr dark = makeConstant(kWindow, { 0., 0., 0., 1. });
    ASSERT_TRUE(bool(blocked) && bool(dark));
    ASSERT_TRUE(setKnobValue(blocked, kFrontFilterShape, std::string("image")));
    connectNodes(dark, blocked, kZDefocusInputFrontFilter, true);
    RenderedPlane identity, passed;
    ASSERT_TRUE(renderRGBA(points, kWindow, &identity));
    ASSERT_TRUE(renderRGBA(blocked, kWindow, &passed));
    EXPECT_EQ(0u, countDiffering(identity.pixels, passed.pixels));
    EXPECT_EQ(QString::fromUtf8(Defocus::frontFilterBlocksAllMessage().c_str()), persistentMessage(blocked));
}

// A sharp red foreground over a far, blurred background: no red spreads outside the foreground,
// which stays sharp, while a far green feature does spread.
TEST_F(NativeZDefocusTest, SharpForegroundDoesNotHalo)
{
    const RectI fg(20, 14, 44, 34);
    // The alpha is the inverse distance: the background at 10 or more, the foreground at 1.
    NodePtr background = makeConstant(kWindow, { 0., 0., 0.05, 0.1 });
    NodePtr feature = makeBoxOver(background, RectI(4, 4, 8, 8), { 0., 1., 0., 0.1 });
    NodePtr source = makeBoxOver(feature, fg, { 1., 0., 0., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 1., 20.);
    ASSERT_TRUE(bool(zdefocus));

    RenderedPlane actual;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    std::size_t haloed = 0;
    std::size_t blurredInside = 0;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            const bool inside = fg.contains(x, y);
            const bool nearEdge = (x >= fg.x1 - 1) && (x < fg.x2 + 1) && (y >= fg.y1 - 1) && (y < fg.y2 + 1);
            if (!nearEdge && (pixelAt(actual, x, y, 0) > 1e-6f)) {
                ++haloed;
            }
            if (inside && ((pixelAt(actual, x, y, 0) != 1.f) || (pixelAt(actual, x, y, 3) != 1.f))) {
                ++blurredInside;
            }
        }
    }
    EXPECT_EQ(0u, haloed);
    EXPECT_EQ(0u, blurredInside);
    // The far feature spreads beyond its own pixels.
    EXPECT_GT(pixelAt(actual, 10, 6, 1), 0.f);
    EXPECT_LT(pixelAt(actual, 5, 5, 1), 1.f);
}

// At a constant depth the lens aberrations match Defocus's: the same cells, cat-eye clips and
// per-channel kernels, while no channel's circle of confusion exceeds Max Size.
TEST_F(NativeZDefocusTest, LensConstantDepthMatchesDefocus)
{
    NodePtr background = makeConstant(kWindow, { 0., 0.2, 0.7, 1. });
    NodePtr box = makeBoxOver(background, RectI(20, 14, 44, 34), { 1., 0.5, 0.25, 1. });
    NodePtr source = makeBoxOver(box, RectI(30, 20, 33, 23), { 4., 3., 0.1, 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 0., 20.);
    NodePtr defocus = createNode(QString::fromUtf8(PLUGINID_NATRON_DEFOCUS), PLUGIN_MAJOR_NATRON_DEFOCUS);
    ASSERT_TRUE(bool(zdefocus) && bool(defocus));
    connectNodes(source, defocus, kDefocusInputSource, true);
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 12. }));
    ASSERT_TRUE(setKnobValues(defocus, kDefocusParamSize, { 12. }));
    // Green at full size, red and blue smaller, so that Max Size clamps none of them.
    for (const NodePtr& node : { zdefocus, defocus }) {
        ASSERT_TRUE(setKnobValues(node, kBokehParamCatEye, { 0.7 }));
        ASSERT_TRUE(setKnobValues(node, kBokehParamChromaticAberration, { 0.25 }));
        ASSERT_TRUE(setKnobValues(node, kBokehParamChromaticOffset, { -1., 0., -2. }));
    }

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(defocus, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    double worst = 0.;
    for (int y = kWindow.y1 + 7; y < kWindow.y2 - 7; ++y) {
        for (int x = kWindow.x1 + 7; x < kWindow.x2 - 7; ++x) {
            for (int c = 0; c < 4; ++c) {
                const double e = pixelAt(expected, x, y, c);
                worst = std::max(worst, std::fabs((double)pixelAt(actual, x, y, c) - e) / std::max(1., std::fabs(e)));
            }
        }
    }
    EXPECT_LE(worst, 1e-5);
}

// Across two depth slices with cat-eye and chromatic aberration, the sharp foreground still does
// not halo or blur, while the far feature spreads.
TEST_F(NativeZDefocusTest, LensSharpForegroundDoesNotHalo)
{
    const RectI fg(20, 14, 44, 34);
    NodePtr background = makeConstant(kWindow, { 0., 0., 0.05, 0.1 });
    NodePtr feature = makeBoxOver(background, RectI(4, 4, 8, 8), { 0., 1., 0., 0.1 });
    NodePtr source = makeBoxOver(feature, fg, { 1., 0., 0., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 1., 20.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamCatEye, { 1. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kBokehParamChromaticAberration, { 0.5 }));

    RenderedPlane actual;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    std::size_t haloed = 0;
    std::size_t blurredInside = 0;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            const bool inside = fg.contains(x, y);
            const bool nearEdge = (x >= fg.x1 - 1) && (x < fg.x2 + 1) && (y >= fg.y1 - 1) && (y < fg.y2 + 1);
            if (!nearEdge && (pixelAt(actual, x, y, 0) > 1e-6f)) {
                ++haloed;
            }
            if (inside && ((pixelAt(actual, x, y, 0) != 1.f) || (pixelAt(actual, x, y, 3) != 1.f))) {
                ++blurredInside;
            }
        }
    }
    EXPECT_EQ(0u, haloed);
    EXPECT_EQ(0u, blurredInside);
    EXPECT_GT(pixelAt(actual, 10, 6, 1), 0.f);
    EXPECT_LT(pixelAt(actual, 5, 5, 1), 1.f);
}

// The focal plane output halves the source and lights red in front of the focus, green in it and
// blue behind it, keeping the alpha.
TEST_F(NativeZDefocusTest, FocalPlaneOutputMarksRegions)
{
    // Red is the inverse distance: 1 on the left, 0.5 in the middle, 0.25 on the right.
    NodePtr background = makeConstant(kWindow, { 0.25, 0., 0., 1. });
    NodePtr middle = makeBoxOver(background, RectI(21, 0, 42, 48), { 0.5, 0., 0., 1. });
    NodePtr source = makeBoxOver(middle, RectI(0, 0, 21, 48), { 1., 0., 0., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 0.5, 20.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputFocalPlane)));

    RenderedPlane actual;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    std::size_t wrong = 0;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            float expected[4] = { 0.125f, 0.f, 0.5f, 1.f };
            if (x < 21) {
                expected[0] = 1.f;
                expected[2] = 0.f;
            } else if (x < 42) {
                expected[0] = 0.25f;
                expected[1] = 0.5f;
                expected[2] = 0.f;
            }
            for (int c = 0; c < 4; ++c) {
                if (pixelAt(actual, x, y, c) != expected[c]) {
                    ++wrong;
                }
            }
        }
    }
    EXPECT_EQ(0u, wrong);
}

// The Blur Radius output is DepthOfField's circle of confusion: red signed, negative nearer than
// the focus, and green its size, both before Max Size, blue the size after it, alpha 1; at half
// size the values stay in full-size pixels.
TEST_F(NativeZDefocusTest, BlurRadiusOutputIsTheCircleOfConfusion)
{
    // Red is the inverse distance: 1 on the left, 0.5 in the middle, 0.25 on the right.
    NodePtr background = makeConstant(kWindow, { 0.25, 0., 0., 1. });
    NodePtr middle = makeBoxOver(background, RectI(21, 0, 42, 48), { 0.5, 0., 0., 1. });
    NodePtr source = makeBoxOver(middle, RectI(0, 0, 21, 48), { 1., 0., 0., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 0.5, 20.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputBlurRadius)));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    const float depths[3] = { 1.f, 0.5f, 0.25f };
    const int columns[3] = { 10, 31, 52 };
    {
        const DepthOfField dof(effect->getParams(kTime, ViewIdx(0)).dof);
        RenderedPlane actual;
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
        // Focused at distance 2 with Size 20: distance 1 is 20 pixels in front, distance 4 10 behind.
        EXPECT_FLOAT_EQ(-20.f, pixelAt(actual, columns[0], 24, 0));
        EXPECT_FLOAT_EQ(0.f, pixelAt(actual, columns[1], 24, 0));
        EXPECT_FLOAT_EQ(10.f, pixelAt(actual, columns[2], 24, 0));
        for (int i = 0; i < 3; ++i) {
            const float coc = (float)dof.coc(depths[i]);
            EXPECT_FLOAT_EQ(coc, pixelAt(actual, columns[i], 24, 0)) << "depth " << depths[i];
            EXPECT_FLOAT_EQ(std::abs(coc), pixelAt(actual, columns[i], 24, 1)) << "depth " << depths[i];
            EXPECT_FLOAT_EQ(std::abs(coc), pixelAt(actual, columns[i], 24, 2)) << "depth " << depths[i];
            EXPECT_EQ(1.f, pixelAt(actual, columns[i], 24, 3)) << "depth " << depths[i];
        }
    }

    // Max Size 15 caps the front's 20 in blue only.
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 15. }));
    {
        const DepthOfField dof(effect->getParams(kTime, ViewIdx(0)).dof);
        RenderedPlane actual;
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
        EXPECT_FLOAT_EQ(-20.f, pixelAt(actual, columns[0], 24, 0));
        EXPECT_FLOAT_EQ(20.f, pixelAt(actual, columns[0], 24, 1));
        EXPECT_FLOAT_EQ(15.f, pixelAt(actual, columns[0], 24, 2));
        EXPECT_FLOAT_EQ((float)-dof.coc(depths[0]), pixelAt(actual, columns[0], 24, 2));
        EXPECT_FLOAT_EQ(10.f, pixelAt(actual, columns[2], 24, 2));
    }

    // At half size the same pixels of the image read the same values.
    std::list<ImageLayerDesc> layers(1, ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    const RectI half(0, 0, kWindow.width() / 2, kWindow.height() / 2);
    ASSERT_TRUE(renderNodePlanesDirect(zdefocus, kTime, ViewIdx(0), 1, half, layers, &planes, &error)) << error;
    ASSERT_EQ(1u, planes.size());
    ASSERT_EQ(4u, planes[0].channels.size());
    EXPECT_FLOAT_EQ(-20.f, pixelAt(planes[0], columns[0] / 2, 12, 0));
    EXPECT_FLOAT_EQ(15.f, pixelAt(planes[0], columns[0] / 2, 12, 2));
    EXPECT_FLOAT_EQ(10.f, pixelAt(planes[0], columns[2] / 2, 12, 0));
}

// Near Gain multiplies the blur in front of the focal plane only, before Max Size caps it, and Far Gain the one
// behind it; both default to 1, which the goldens and the other tests here run at and which changes nothing.
TEST_F(NativeZDefocusTest, NearAndFarGainScaleTheirSideOfTheFocalPlane)
{
    NodePtr background = makeConstant(kWindow, { 0.25, 0., 0., 1. });
    NodePtr middle = makeBoxOver(background, RectI(21, 0, 42, 48), { 0.5, 0., 0., 1. });
    NodePtr source = makeBoxOver(middle, RectI(0, 0, 21, 48), { 1., 0., 0., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 0.5, 20.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputBlurRadius)));
    const int front = 10;
    const int focus = 31;
    const int behind = 52;

    RenderedPlane base;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &base));
    EXPECT_FLOAT_EQ(-20.f, pixelAt(base, front, 24, 0));
    EXPECT_FLOAT_EQ(10.f, pixelAt(base, behind, 24, 0));

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamNearGain, { 2. }));
    RenderedPlane near;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &near));
    EXPECT_FLOAT_EQ(-40.f, pixelAt(near, front, 24, 0));
    EXPECT_FLOAT_EQ(0.f, pixelAt(near, focus, 24, 0));
    EXPECT_FLOAT_EQ(pixelAt(base, behind, 24, 0), pixelAt(near, behind, 24, 0));

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamNearGain, { 1. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFarGain, { 0.5 }));
    RenderedPlane far;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &far));
    EXPECT_FLOAT_EQ(pixelAt(base, front, 24, 0), pixelAt(far, front, 24, 0));
    EXPECT_FLOAT_EQ(5.f, pixelAt(far, behind, 24, 0));

    // The gain comes before the cap: Max Size 30 holds the doubled front's 40 at 30.
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFarGain, { 1. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamNearGain, { 2. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 30. }));
    RenderedPlane capped;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &capped));
    EXPECT_FLOAT_EQ(-40.f, pixelAt(capped, front, 24, 0));
    EXPECT_FLOAT_EQ(30.f, pixelAt(capped, front, 24, 2));
}

// The Slices output colours each pixel by the slice the gather weighs it most in: depths at every
// slice's centre, left to right from the nearest, each read as its own slice, white in focus and
// every slice unlike its neighbours.
TEST_F(NativeZDefocusTest, SlicesOutputFollowsTheGatherLayers)
{
    const double focalPlane = 0.5;
    const double size = 20.;
    NodePtr placeholder = makeZDefocus(NodePtr(), std::string(kNatronColorViewRGBA) + ".R", focalPlane, size);
    ASSERT_TRUE(bool(placeholder));
    ZDefocus* placeholderEffect = dynamic_cast<ZDefocus*>(placeholder->getEffectInstance().get());
    ASSERT_TRUE(placeholderEffect != NULL);
    PassContext context;
    context.scale = RenderScale::fromMipmapLevel(0);
    context.pixelAspectRatio = 1.;
    const ZDefocusParams params = placeholderEffect->getParams(kTime, ViewIdx(0));
    const std::vector<ZDefocusSlice> sliceList = ZDefocus::slices(params, context);
    ASSERT_EQ((std::size_t)params.layers, sliceList.size());
    const int stripe = kWindow.width() / (int)sliceList.size();
    ASSERT_GT(stripe, 0);

    // In inverse distance with no depth of field, coc = Size (focalPlane - depth) / focalPlane.
    NodePtr source = makeConstant(kWindow, { 0., 0., 0., 1. });
    const DepthOfField dof(params.dof);
    std::vector<float> depths;
    for (std::size_t k = 0; k < sliceList.size(); ++k) {
        const float depth = (float)(focalPlane - sliceList[k].coc * focalPlane / size);
        EXPECT_NEAR(sliceList[k].coc, dof.coc(depth), 1e-3) << "slice " << k;
        depths.push_back(depth);
        source = makeBoxOver(source, RectI((int)k * stripe, 0, ((int)k + 1) * stripe, kWindow.height()), { depth, 0., 0., 1. });
        ASSERT_TRUE(bool(source));
    }
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", focalPlane, size);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputSlices)));

    RenderedPlane actual;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    std::size_t focusSlices = 0;
    for (std::size_t k = 0; k < sliceList.size(); ++k) {
        const int x = (int)k * stripe + stripe / 2;
        EXPECT_EQ((int)k, ZDefocus::sliceOf(sliceList, ZDefocus::pixelCoc(params, context, dof, depths[k]))) << "slice " << k;
        float expected[3];
        ZDefocus::sliceColour(sliceList, (int)k, expected);
        for (int c = 0; c < 3; ++c) {
            EXPECT_EQ(expected[c], pixelAt(actual, x, 24, c)) << "slice " << k << " channel " << c;
        }
        EXPECT_EQ(1.f, pixelAt(actual, x, 24, 3)) << "slice " << k;
        if ((expected[0] == 1.f) && (expected[1] == 1.f) && (expected[2] == 1.f)) {
            ++focusSlices;
            EXPECT_EQ(0., sliceList[k].coc) << "slice " << k;
        }
        if (k > 0) {
            const int previous = x - stripe;
            bool differs = false;
            for (int c = 0; c < 3; ++c) {
                differs = differs || (pixelAt(actual, previous, 24, c) != pixelAt(actual, x, 24, c));
            }
            EXPECT_TRUE(differs) << "slices " << k - 1 << " and " << k;
        }
    }
    EXPECT_EQ(1u, focusSlices);
}

// The debug outputs show their full value whatever the Mask and Mix; Result is blended with the
// source by the mask times the mix.
TEST_F(NativeZDefocusTest, OnlyTheResultOutputHonoursMaskAndMix)
{
    // Red is the inverse distance: 1 on the left, 0.5 in the middle, 0.25 on the right.
    NodePtr background = makeConstant(kWindow, { 0.25, 0., 0., 1. });
    NodePtr middle = makeBoxOver(background, RectI(21, 0, 42, 48), { 0.5, 0., 0., 1. });
    NodePtr source = makeBoxOver(middle, RectI(0, 0, 21, 48), { 1., 0., 0., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 0.5, 20.);
    ASSERT_TRUE(bool(zdefocus));
    const int maskWidth = kWindow.width() / 2;
    NodePtr mask = makeConstant(RectI(0, 0, maskWidth, kWindow.height()), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(mask));

    for (const char* output : { kZDefocusParamOutputFocalPlane, kZDefocusParamOutputBlurRadius, kZDefocusParamOutputSlices, kZDefocusParamOutputEdgeSplit, kZDefocusParamOutputDefocusError }) {
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(output)));
        ASSERT_TRUE(setMaskMix(zdefocus, mask, false, 1.));
        RenderedPlane plain;
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plain));
        ASSERT_TRUE(setMaskMix(zdefocus, mask, true, 0.5));
        RenderedPlane masked;
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &masked));
        EXPECT_EQ(0u, countDiffering(plain.pixels, masked.pixels)) << output;
        // A mix of 0 would otherwise pass the source through.
        ASSERT_TRUE(setMaskMix(zdefocus, mask, true, 0.));
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &masked));
        EXPECT_EQ(0u, countDiffering(plain.pixels, masked.pixels)) << output << ", mix 0";
    }

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputResult)));
    ASSERT_TRUE(setMaskMix(zdefocus, mask, false, 1.));
    RenderedPlane plain;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plain));
    RenderedPlane original;
    ASSERT_TRUE(renderRGBA(source, kWindow, &original));
    ASSERT_TRUE(setMaskMix(zdefocus, mask, true, 0.5));
    RenderedPlane masked;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &masked));
    std::size_t defocused = 0;
    std::size_t wrong = 0;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
                const float src = pixelAt(original, x, y, c);
                const float full = pixelAt(plain, x, y, c);
                const float expected = (x < maskWidth) ? (full * 0.5f + 0.5f * src) : src;
                if ((x < maskWidth) && (full != src)) {
                    ++defocused;
                }
                if (std::abs(pixelAt(masked, x, y, c) - expected) > 1e-6f) {
                    ++wrong;
                }
            }
        }
    }
    EXPECT_GT(defocused, 0u);
    EXPECT_EQ(0u, wrong);
}

// The Edge Split output over an aliased edge between a near card and a far background, depth in
// the red: the one-pixel column between them is half of each, colour and depth. Off splits
// nothing; Unmix finds half of that column in front and the card's pixel beside it all in front;
// Snap moves the card's edge pixel wholly to the front and the background's to the back.
TEST_F(NativeZDefocusTest, EdgeSplitOutputIsTheFrontShareOfEachPixel)
{
    NodePtr background = makeConstant(kWindow, { 0.25, 0., 1., 1. });
    NodePtr column = makeBoxOver(background, RectI(20, 0, 21, 48), { 0.625, 0.5, 0.5, 1. });
    NodePtr source = makeBoxOver(column, RectI(0, 0, 20, 48), { 1., 1., 0., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 0.5, 20.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputEdgeSplit)));
    const int row = 24;

    const auto expectInRange = [&](const RenderedPlane& plane, const char* split) {
        std::size_t outside = 0;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int x = kWindow.x1; x < kWindow.x2; ++x) {
                for (int c = 0; c < 3; ++c) {
                    const float v = pixelAt(plane, x, y, c);
                    if (!(v >= 0.f) || !(v <= 1.f)) {
                        ++outside;
                    }
                }
                EXPECT_EQ(1.f, pixelAt(plane, x, y, 3)) << split << " alpha at " << x << "," << y;
            }
        }
        EXPECT_EQ(0u, outside) << split;
    };

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitOff)));
    {
        RenderedPlane off;
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &off));
        expectInRange(off, "off");
        std::size_t nonZero = 0;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int x = kWindow.x1; x < kWindow.x2; ++x) {
                for (int c = 0; c < 3; ++c) {
                    nonZero += (pixelAt(off, x, y, c) != 0.f) ? 1 : 0;
                }
            }
        }
        EXPECT_EQ(0u, nonZero);
    }

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitUnmix)));
    {
        RenderedPlane unmix;
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &unmix));
        expectInRange(unmix, "unmix");
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(0.5f, pixelAt(unmix, 20, row, c), 1e-4f) << "the mixed column, channel " << c;
            EXPECT_EQ(1.f, pixelAt(unmix, 19, row, c)) << "the card's edge, channel " << c;
            EXPECT_EQ(0.f, pixelAt(unmix, 10, row, c)) << "inside the card, channel " << c;
            EXPECT_EQ(0.f, pixelAt(unmix, 40, row, c)) << "inside the background, channel " << c;
        }

        // Mask and Mix leave it as it is.
        NodePtr mask = makeConstant(RectI(0, 0, kWindow.width() / 2, kWindow.height()), { 1., 1., 1., 1. });
        ASSERT_TRUE(bool(mask));
        ASSERT_TRUE(setMaskMix(zdefocus, mask, true, 0.5));
        RenderedPlane masked;
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &masked));
        EXPECT_EQ(0u, countDiffering(unmix.pixels, masked.pixels));
        ASSERT_TRUE(setMaskMix(zdefocus, mask, false, 1.));
    }

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitSnap)));
    {
        RenderedPlane snap;
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &snap));
        expectInRange(snap, "snap");
        for (int c = 0; c < 3; ++c) {
            EXPECT_EQ(1.f, pixelAt(snap, 19, row, c)) << "the card's edge, channel " << c;
            EXPECT_EQ(0.f, pixelAt(snap, 21, row, c)) << "the background's edge, channel " << c;
            EXPECT_EQ(0.f, pixelAt(snap, 10, row, c)) << "inside the card, channel " << c;
            const float v = pixelAt(snap, 20, row, c);
            EXPECT_TRUE((v == 0.f) || (v == 1.f)) << "the mixed column moves whole, channel " << c << ": " << v;
        }
    }

    // A window of the image reads the depths and colours past it, as the whole image does.
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(kZDefocusParamEdgeSplitUnmix)));
    RenderedPlane full;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &full));
    const RectI part(19, 20, 22, 23);
    RenderedPlane window;
    ASSERT_TRUE(renderRGBA(zdefocus, part, &window));
    for (int y = part.y1; y < part.y2; ++y) {
        for (int x = part.x1; x < part.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
                EXPECT_EQ(pixelAt(full, x, y, c), pixelAt(window, x, y, c)) << x << "," << y << " channel " << c;
            }
        }
    }
}

// The Defocus Error output over a sharp middle distance, a nearer card blurred over it and a far
// background, depth in the red. Its red is the share of each pixel's coverage that Fill Behind
// made up: 0 everywhere with the fill off, and above 0 where the card's blur reveals the middle
// distance it hides with the fill on, never past 1. Its green flags exactly the pixels whose
// depth's bokeh is larger than Max Size; its blue is 0 and its alpha 1.
TEST_F(NativeZDefocusTest, DefocusErrorOutputIsTheFilledShareAndTheMaxSizeFlag)
{
    NodePtr background = makeConstant(kWindow, { 0.25, 0., 0., 1. });
    NodePtr middle = makeBoxOver(background, RectI(21, 0, 42, 48), { 0.5, 0., 0., 1. });
    NodePtr source = makeBoxOver(middle, RectI(0, 0, 21, 48), { 1., 0., 0., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 0.5, 20.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputDefocusError)));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const auto depthAt = [](int x) {
        return (x < 21) ? 1.f : ((x < 42) ? 0.5f : 0.25f);
    };

    const auto expectFlags = [&](const RenderedPlane& plane, const std::string& what) {
        const DepthOfField dof(effect->getParams(kTime, ViewIdx(0)).dof);
        std::size_t wrong = 0;
        std::size_t flagged = 0;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int x = kWindow.x1; x < kWindow.x2; ++x) {
                const bool beyond = std::abs(dof.uncappedCoc(depthAt(x))) > dof.maxSize();
                const float green = pixelAt(plane, x, y, 1);
                wrong += (green != (beyond ? 1.f : 0.f)) ? 1 : 0;
                flagged += beyond ? 1 : 0;
                wrong += (pixelAt(plane, x, y, 2) != 0.f) ? 1 : 0;
                wrong += (pixelAt(plane, x, y, 3) != 1.f) ? 1 : 0;
            }
        }
        EXPECT_EQ(0u, wrong) << what;

        return flagged;
    };

    RenderedPlane off;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &off));
    EXPECT_EQ(0u, expectFlags(off, "max size 50")) << "nothing is beyond Max Size 50";
    std::size_t filled = 0;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            filled += (pixelAt(off, x, y, 0) != 0.f) ? 1 : 0;
        }
    }
    EXPECT_EQ(0u, filled) << "fill off";

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));
    RenderedPlane on;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &on));
    expectFlags(on, "fill on");
    float largest = 0.f;
    std::size_t outside = 0;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            const float red = pixelAt(on, x, y, 0);
            outside += (!(red >= 0.f) || !(red <= 1.f)) ? 1 : 0;
            if (x < 21) {
                largest = std::max(largest, red);
            }
        }
    }
    EXPECT_EQ(0u, outside);
    EXPECT_GT(largest, 0.f) << "nothing was filled behind the card";

    // Max Size 15 limits the card's 20 and leaves the background's 10.
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 15. }));
    RenderedPlane capped;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &capped));
    EXPECT_EQ((std::size_t)21 * kWindow.height(), expectFlags(capped, "max size 15"));
    EXPECT_EQ(1.f, pixelAt(capped, 10, 24, 1));
    EXPECT_EQ(0.f, pixelAt(capped, 31, 24, 1));
    EXPECT_EQ(0.f, pixelAt(capped, 52, 24, 1));

    // Mask and Mix leave it as it is.
    NodePtr mask = makeConstant(RectI(0, 0, kWindow.width() / 2, kWindow.height()), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(mask));
    ASSERT_TRUE(setMaskMix(zdefocus, mask, true, 0.));
    RenderedPlane masked;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &masked));
    EXPECT_EQ(0u, countDiffering(capped.pixels, masked.pixels));
}

// A debug output's depth classes, which the GPU looks up rather than re-deriving them in float,
// are the double model's at the first depth of every step and the depth just below it, and at
// depths where that model and a float one split: below the focal length in Lens mode, and
// between two slices.
TEST_F(NativeZDefocusTest, DebugDepthClassesAreTheModelsAtEveryStep)
{
    const auto expectSteps = [](const ZDefocusDepthClasses& classes,
                                const std::function<uint32_t(float)>& model,
                                const std::string& name) {
        const float invalid[] = { 0.f, -0.f, -1.f, std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() };
        for (float depth : invalid) {
            EXPECT_EQ(model(0.f), classes.classOf(depth)) << name << ", depth " << depth;
        }
        EXPECT_EQ(model(std::numeric_limits<float>::denorm_min()), classes.classOf(std::numeric_limits<float>::denorm_min())) << name;
        EXPECT_EQ(model(FLT_MAX), classes.classOf(FLT_MAX)) << name;
        ASSERT_EQ(classes.starts.size(), classes.values.size()) << name;
        for (std::size_t i = 0; i < classes.starts.size(); ++i) {
            const float at = std::bit_cast<float>(classes.starts[i]);
            const float below = std::bit_cast<float>(classes.starts[i] - 1u);
            EXPECT_EQ(model(at), classes.classOf(at)) << name << ", step " << i << " at " << at;
            EXPECT_EQ(model(below), classes.classOf(below)) << name << ", step " << i << " below " << at;
            EXPECT_EQ(classes.values[i], classes.classOf(at)) << name << ", step " << i;
            EXPECT_NE(classes.classOf(below), classes.classOf(at)) << name << ", step " << i;
        }
    };

    NodePtr source = makeConstant(kWindow, { 0.5, 0., 0., 1. });
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 0.5, 9.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 16. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 16. }));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    // The slices at full and half size, square and anamorphic pixels.
    const ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
    const DepthOfField dof(params.dof);
    for (unsigned level : { 0u, 1u }) {
        for (double par : { 1., 2. }) {
            PassContext context;
            context.scale = RenderScale::fromMipmapLevel(level);
            context.pixelAspectRatio = par;
            const std::vector<ZDefocusSlice> sliceList = ZDefocus::slices(params, context);
            ASSERT_GT(sliceList.size(), 2u);
            const auto model = [&](float depth) -> uint32_t {
                return (uint32_t)ZDefocus::sliceOf(sliceList, ZDefocus::pixelCoc(params, context, dof, depth));
            };
            const ZDefocusDepthClasses classes = ZDefocus::sliceClasses(params, context, dof, sliceList);
            const std::string name = "slices, level " + std::to_string(level) + ", aspect " + std::to_string(par);
            EXPECT_FALSE(classes.starts.empty()) << name;
            expectSteps(classes, model, name);
            EXPECT_EQ(model(0.98888886f), classes.classOf(0.98888886f)) << name;
        }
    }

    // Lens mode at 5 mm in metres: 0.005f is just below the focal length in double, so infinitely in
    // front, and the next float is finite.
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamSceneUnit, std::string(kZDefocusParamSceneUnitMetres)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 5. }));
    const DepthOfField lens(effect->getParams(kTime, ViewIdx(0)).dof);
    const float minDepth = 0.005f;
    const float aboveMin = std::nextafter(minDepth, 1.f);
    ASSERT_TRUE(std::isinf(lens.uncappedCoc(minDepth)));
    ASSERT_FALSE(std::isinf(lens.uncappedCoc(aboveMin)));
    const auto lensModel = [&lens](float depth) -> uint32_t {
        const double coc = lens.uncappedCoc(depth);
        if (!std::isinf(coc)) {
            return (uint32_t)ZDefocusCocClass::Finite;
        }

        return (uint32_t)((coc < 0.) ? ZDefocusCocClass::InfiniteFront : ZDefocusCocClass::InfiniteBehind);
    };
    const ZDefocusDepthClasses classes = ZDefocus::blurRadiusClasses(lens);
    expectSteps(classes, lensModel, "blur radius, lens");
    EXPECT_EQ((uint32_t)ZDefocusCocClass::InfiniteFront, classes.classOf(minDepth));
    EXPECT_EQ((uint32_t)ZDefocusCocClass::Finite, classes.classOf(aboveMin));

    // The render agrees: the left half at the focal length, the right half just beyond it.
    NodePtr stripes = makeBoxOver(makeConstant(kWindow, { aboveMin, 0., 0., 1. }), RectI(0, 0, kWindow.width() / 2, kWindow.height()), { minDepth, 0., 0., 1. });
    ASSERT_TRUE(bool(stripes));
    disconnectNodes(source, zdefocus, true);
    connectNodes(stripes, zdefocus, kZDefocusInputSource, true);
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputBlurRadius)));
    RenderedPlane actual;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    EXPECT_EQ(-FLT_MAX, pixelAt(actual, 4, 24, 0));
    EXPECT_EQ(FLT_MAX, pixelAt(actual, 4, 24, 1));
    EXPECT_EQ((float)lens.maxSize(), pixelAt(actual, 4, 24, 2));
    EXPECT_FLOAT_EQ((float)lens.uncappedCoc(aboveMin), pixelAt(actual, kWindow.width() - 4, 24, 0));
}

// Depth Gain and Depth Bias act on the depth the Source holds, before the Depth Units.
TEST_F(NativeZDefocusTest, DepthGainAndBiasAdjustTheDepthBeforeTheUnits)
{
    const auto depthImage = [&](double background, double box) {
        return makeBoxOver(makeConstant(kWindow, { background, 0.2, 0.6, 1. }), RectI(20, 14, 44, 34), { box, 1., 0.25, 1. });
    };
    const auto defocusOf = [&](const NodePtr& source) {
        NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 2., 9.);
        EXPECT_TRUE(bool(zdefocus));
        if (zdefocus) {
            EXPECT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
        }

        return zdefocus;
    };
    // Green, blue and alpha. Red is the depth and is defocused too, so it differs wherever the source depths do.
    const auto others = [](const RenderedPlane& plane) {
        std::vector<float> values;
        for (std::size_t i = 0; i + 3 < plane.pixels.size(); i += 4) {
            values.push_back(plane.pixels[i + 1]);
            values.push_back(plane.pixels[i + 2]);
            values.push_back(plane.pixels[i + 3]);
        }

        return values;
    };

    NodePtr stepped = depthImage(8., 2.);
    ASSERT_TRUE(bool(stepped));
    NodePtr plain = defocusOf(stepped);
    ASSERT_TRUE(bool(plain));
    RenderedPlane untouched;
    ASSERT_TRUE(renderRGBA(plain, kWindow, &untouched));

    // Setting the knobs away and back leaves the render bit-identical.
    ASSERT_TRUE(setKnobValues(plain, kZDefocusParamDepthGain, { 2. }));
    ASSERT_TRUE(setKnobValues(plain, kZDefocusParamDepthBias, { 3. }));
    RenderedPlane adjusted;
    ASSERT_TRUE(renderRGBA(plain, kWindow, &adjusted));
    EXPECT_GT(countDiffering(others(untouched), others(adjusted)), 0u);
    ASSERT_TRUE(setKnobValues(plain, kZDefocusParamDepthGain, { 1. }));
    ASSERT_TRUE(setKnobValues(plain, kZDefocusParamDepthBias, { 0. }));
    RenderedPlane restored;
    ASSERT_TRUE(renderRGBA(plain, kWindow, &restored));
    EXPECT_EQ(0u, countDiffering(untouched.pixels, restored.pixels));

    // A gain of 2 is exactly a doubled depth.
    NodePtr halved = depthImage(4., 1.);
    NodePtr doubledByGain = defocusOf(halved);
    ASSERT_TRUE(bool(doubledByGain));
    ASSERT_TRUE(setKnobValues(doubledByGain, kZDefocusParamDepthGain, { 2. }));
    RenderedPlane byGain;
    ASSERT_TRUE(renderRGBA(doubledByGain, kWindow, &byGain));
    NodePtr doubled = defocusOf(depthImage(8., 2.));
    ASSERT_TRUE(bool(doubled));
    RenderedPlane byImage;
    ASSERT_TRUE(renderRGBA(doubled, kWindow, &byImage));
    EXPECT_EQ(0u, countDiffering(others(byImage), others(byGain)));

    // A gain of -1 and a bias of 10 swap a depth of 2 and a depth of 8.
    NodePtr swapped = defocusOf(depthImage(2., 8.));
    ASSERT_TRUE(bool(swapped));
    RenderedPlane swappedByImage;
    ASSERT_TRUE(renderRGBA(swapped, kWindow, &swappedByImage));
    ASSERT_TRUE(setKnobValues(plain, kZDefocusParamDepthGain, { -1. }));
    ASSERT_TRUE(setKnobValues(plain, kZDefocusParamDepthBias, { 10. }));
    RenderedPlane flipped;
    ASSERT_TRUE(renderRGBA(plain, kWindow, &flipped));
    EXPECT_EQ(0u, countDiffering(others(swappedByImage), others(flipped)));
    EXPECT_GT(countDiffering(others(untouched), others(flipped)), 0u);
}

// Only the Result output reads the Mask and the Kernel, so only it requests their regions; an
// input that is also the Source stays requested.
TEST_F(NativeZDefocusTest, DebugOutputsRequestNeitherMaskNorKernel)
{
    NodePtr source = makeConstant(kWindow, { 0.5, 0., 0., 1. });
    NodePtr mask = makeConstant(RectI(0, 0, kWindow.width() / 2, kWindow.height()), { 1., 1., 1., 1. });
    NodePtr kernel = makeConstant(RectI(0, 0, 9, 9), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(source) && bool(mask) && bool(kernel));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 0.5, 9.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setMaskMix(zdefocus, mask, true, 0.5));
    connectNodes(kernel, zdefocus, kZDefocusInputKernel, true);
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeImage)));

    const RectD window(8., 8., 24., 24.);
    const auto regions = [&](const NodePtr& node) {
        RoIMap rois;
        node->getEffectInstance()->getRegionsOfInterest_public(kTime, RenderScale::identity, RectD(kWindow.x1, kWindow.y1, kWindow.x2, kWindow.y2), window, ViewIdx(0), &rois);

        return rois;
    };

    RoIMap rois = regions(zdefocus);
    EXPECT_TRUE(rois.count(source->getEffectInstance()) == 1) << "result";
    EXPECT_TRUE(rois.count(mask->getEffectInstance()) == 1) << "result";
    ASSERT_TRUE(rois.count(kernel->getEffectInstance()) == 1) << "result";
    EXPECT_LE(rois[kernel->getEffectInstance()].x1, 0.) << "result reads the whole Kernel";

    for (const char* output : { kZDefocusParamOutputFocalPlane, kZDefocusParamOutputBlurRadius, kZDefocusParamOutputSlices, kZDefocusParamOutputEdgeSplit }) {
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(output)));
        rois = regions(zdefocus);
        EXPECT_TRUE(rois.count(source->getEffectInstance()) == 1) << output;
        EXPECT_TRUE(rois.count(mask->getEffectInstance()) == 0) << output;
        EXPECT_TRUE(rois.count(kernel->getEffectInstance()) == 0) << output;
    }

    // Defocus Error gathers as Result does, through the Kernel, but leaves the Mask out.
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputDefocusError)));
    rois = regions(zdefocus);
    EXPECT_TRUE(rois.count(source->getEffectInstance()) == 1) << "defocus error";
    EXPECT_TRUE(rois.count(mask->getEffectInstance()) == 0) << "defocus error";
    EXPECT_TRUE(rois.count(kernel->getEffectInstance()) == 1) << "defocus error";

    // The Source as the Mask and the Kernel too.
    NodePtr shared = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".R", 0.5, 9.);
    ASSERT_TRUE(bool(shared));
    ASSERT_TRUE(setMaskMix(shared, source, true, 0.5));
    connectNodes(source, shared, kZDefocusInputKernel, true);
    ASSERT_TRUE(setKnobValue(shared, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeImage)));
    ASSERT_TRUE(setKnobValue(shared, kZDefocusParamOutput, std::string(kZDefocusParamOutputBlurRadius)));
    rois = regions(shared);
    ASSERT_TRUE(rois.count(source->getEffectInstance()) == 1) << "shared";
    EXPECT_TRUE(rois[source->getEffectInstance()].contains(window)) << "shared";
}

// In Lens mode stopping down from f/2 to f/16 shrinks the bokeh of a point in front of the focus.
TEST_F(NativeZDefocusTest, LensStoppedDownIsSharper)
{
    const int cx = 32;
    const int cy = 24;
    NodePtr black = makeConstant(kWindow, { 0., 0., 0., 1. });
    NodePtr point = makeBoxOver(black, RectI(cx, cy, cx + 1, cy + 1), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(point));
    // The point is 1 m away and the 200 mm lens is focused at 10 m.
    NodePtr zdefocus = makeZDefocus(point, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 200. }));

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 2. }));
    RenderedPlane wide;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &wide));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 16. }));
    RenderedPlane narrow;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &narrow));

    const std::size_t wideSpread = countRedAbove(wide, 1e-6f);
    const std::size_t narrowSpread = countRedAbove(narrow, 1e-6f);
    EXPECT_LT(narrowSpread, wideSpread);
    // About 32 and 4 pixels across.
    EXPECT_GT(wideSpread, 400u);
    EXPECT_GT(narrowSpread, 1u);
    EXPECT_GT(pixelAt(narrow, cx, cy, 0), pixelAt(wide, cx, cy, 0));
    EXPECT_LT(pixelAt(narrow, cx, cy, 0), 1.f);
}

TEST_F(NativeZDefocusTest, FilmFormatSetsTheFilmBackWidth)
{
    NodePtr source = makeConstant(kWindow, { 0., 0., 0., 1. });
    NodePtr node = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr width = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kZDefocusParamFilmBackWidth));
    ASSERT_TRUE(width != nullptr);
    EXPECT_DOUBLE_EQ(36., width->getValue());
    EXPECT_FALSE(width->isEnabled(0));

    const std::vector<Optics::FilmFormat>& formats = Optics::filmFormats();
    ASSERT_EQ(16u, formats.size());
    for (std::size_t i = 1; i < formats.size(); ++i) {
        ASSERT_TRUE(setKnobValue(node, kZDefocusParamFilmFormat, formats[i].id));
        EXPECT_DOUBLE_EQ(formats[i].widthMm, width->getValue()) << formats[i].label;
        EXPECT_FALSE(width->isEnabled(0)) << formats[i].label;
    }

    ASSERT_TRUE(setKnobValue(node, kZDefocusParamFilmFormat, formats[0].id));
    EXPECT_TRUE(width->isEnabled(0));
    ASSERT_TRUE(setKnobValues(node, kZDefocusParamFilmBackWidth, { 30. }));
    EXPECT_DOUBLE_EQ(30., width->getValue());
}

// Filmback Offset 0 racks the lens to infinity: the farthest depth is in focus, and every nearer
// one is in front of the focus.
TEST_F(NativeZDefocusTest, FilmbackOffsetZeroFocusesAtInfinity)
{
    NodePtr background = makeConstant(kWindow, { 0.2, 0.3, 0.4, 0. });
    NodePtr source = makeBoxOver(background, RectI(20, 14, 44, 34), { 0.2, 0.3, 0.4, 5. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamFocusMethod, std::string(kZDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmbackOffset, { 0. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamOutput, std::string(kZDefocusParamOutputBlurRadius)));
    const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    const DepthOfField dof(effect->getParams(kTime, ViewIdx(0)).dof);
    EXPECT_EQ(0., dof.coc(0.));
    EXPECT_LT(dof.coc(5.), 0.);

    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane));
    EXPECT_EQ(0.f, pixelAt(plane, 5, 5, 0));
    EXPECT_LT(pixelAt(plane, 30, 24, 0), 0.f);
}

// A negative offset racks past infinity: no depth is in focus and every depth is in front of the
// virtual focus, by the paraxial image equation's circle.
TEST_F(NativeZDefocusTest, NegativeFilmbackOffsetPutsEveryDepthInFront)
{
    NodePtr source = makeConstant(kWindow, { 0.2, 0.3, 0.4, 5. });
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 2.8 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 500. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamFocusMethod, std::string(kZDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmbackOffset, { -1. }));
    const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    const DepthOfFieldParams params = effect->getParams(kTime, ViewIdx(0)).dof;
    const DepthOfField dof(params);
    // The virtual focus is 50 * 49 / -1 = -2450 mm away, and the sensor 49 mm behind the lens.
    const double pixelsPerMm = params.imageWidth / params.filmBackWidth;
    const double depths[] = { 0.5, 1., 5., 100. };
    for (const double depth : depths) {
        const double expected = -(50. * 49. / 2.8) * pixelsPerMm * (1. / (depth * 1000.) + 1. / 2450.);
        EXPECT_NEAR(expected, dof.coc(depth), 1e-6 * std::fabs(expected)) << depth;
    }
    EXPECT_LT(dof.coc(0.), 0.);
}

// The thin-lens offset that focuses 50 mm at 5 m renders the same as a Focal Plane of 5 m.
TEST_F(NativeZDefocusTest, ThinLensFilmbackOffsetMatchesFocalPlane)
{
    NodePtr background = makeConstant(kWindow, { 0., 0.2, 0.7, 3. });
    NodePtr box = makeBoxOver(background, RectI(20, 14, 44, 34), { 1., 0.5, 0.25, 8. });
    NodePtr source = makeBoxOver(box, RectI(30, 20, 33, 23), { 4., 3., 0.1, 5. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 1.4 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 32. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 20. }));

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &expected));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamFocusMethod, std::string(kZDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmbackOffset, { 50. * 50. / (5000. - 50.) }));
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    double worst = 0.;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
                const double e = pixelAt(expected, x, y, c);
                worst = std::max(worst, std::fabs((double)pixelAt(actual, x, y, c) - e) / std::max(1., std::fabs(e)));
            }
        }
    }
    EXPECT_LE(worst, 1e-5);
}

// The Focal Plane and the Focal Point follow the Focus Method; the Filmback Offset only applies by offset.
TEST_F(NativeZDefocusTest, FocusMethodEnablesItsKnobs)
{
    NodePtr source = makeConstant(kWindow, { 0., 0., 0., 1. });
    NodePtr node = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 1., 0.);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr focalPlane = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kZDefocusParamFocalPlane));
    KnobDoublePtr focalPoint = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kZDefocusParamFocalPoint));
    KnobDoublePtr offset = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kZDefocusParamFilmbackOffset));
    ASSERT_TRUE(focalPlane != nullptr);
    ASSERT_TRUE(focalPoint != nullptr);
    ASSERT_TRUE(offset != nullptr);
    EXPECT_TRUE(focalPlane->isEnabled(0));
    EXPECT_FALSE(focalPoint->getIsSecret());
    EXPECT_FALSE(offset->isEnabled(0));

    ASSERT_TRUE(setKnobValue(node, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValue(node, kZDefocusParamFocusMethod, std::string(kZDefocusParamFocusMethodFilmbackOffset)));
    EXPECT_FALSE(focalPlane->isEnabled(0));
    EXPECT_TRUE(focalPoint->getIsSecret());
    EXPECT_TRUE(offset->isEnabled(0));

    ASSERT_TRUE(setKnobValue(node, kZDefocusParamFocusMethod, std::string(kZDefocusParamFocusMethodFocalPlane)));
    EXPECT_TRUE(focalPlane->isEnabled(0));
    EXPECT_FALSE(focalPoint->getIsSecret());
    EXPECT_FALSE(offset->isEnabled(0));
}

// With the traced Double-Gauss, the offset the lens's paraxial focusing gives for 5 m focuses at 5 m.
TEST_F(NativeZDefocusTest, TracedFilmbackOffsetFocusesAtTheParaxialDistance)
{
    NodePtr source = makeConstant(kWindow, { 0., 0., 0., 5. });
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus));

    Optics::Prescription lens;
    std::string error;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    ASSERT_FALSE(catalogue.glasses().empty()) << catalogueError;
    std::vector<double> greenIor;
    {
        const Optics::TraceSystem media(lens, catalogue, "Schott", 0., { 550. });
        for (std::size_t i = 0; i < lens.surfaces.size(); ++i) {
            greenIor.push_back(media.ior((int)i, 0));
        }
    }
    Optics::ParaxialFacts facts;
    ASSERT_TRUE(Optics::paraxialFacts(lens, &facts, &error, greenIor)) << error;
    // The prescription's own scale; the offset and the distance scale with the focal length.
    const double scale = 50. / facts.effectiveFocalLength;
    double imageZ = 0.;
    ASSERT_TRUE(Optics::focusTo(lens, 5000. / scale, &imageZ, &error, greenIor)) << error;
    const double offset = (imageZ - facts.backFocusZ) * scale;
    EXPECT_GT(offset, 0.);

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamFocusMethod, std::string(kZDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmbackOffset, { offset }));
    const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    const ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
    EXPECT_NEAR(5000., params.traced.table.focusDistanceMm, 50.);
}

// Through the traced Double-Gauss a negative offset racks past infinity as the thin lens does: the
// table is built at the virtual focus, every depth, infinity included, is in front of it, and a
// point nearer the camera spreads wider than a far one.
TEST_F(NativeZDefocusTest, TracedNegativeFilmbackOffsetPutsEveryDepthInFront)
{
    NodePtr background = makeConstant(kWindow, { 0., 0., 0., 100. });
    NodePtr farPoint = makeBoxOver(background, RectI(16, 24, 17, 25), { 1., 1., 1., 100. });
    NodePtr source = makeBoxOver(farPoint, RectI(46, 24, 47, 25), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 30. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamFocusMethod, std::string(kZDefocusParamFocusMethodFilmbackOffset)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmbackOffset, { -5. }));
    const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    const ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
    EXPECT_EQ(-5., params.traced.table.filmbackOffsetMm);
    ASSERT_TRUE(params.dof.useFocusDistanceMm);
    EXPECT_LT(params.dof.focusDistanceMm, 0.);
    const DepthOfField dof(params.dof);
    double previous = 0.;
    for (const double depth : { 1000., 100., 10., 1. }) {
        const double coc = dof.coc(depth);
        EXPECT_LT(coc, previous) << depth;
        previous = coc;
    }
    EXPECT_LT(dof.coc(0.), 0.);

    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    const float farPeak = pixelAt(plane, 16, 24, 1);
    const float nearPeak = pixelAt(plane, 46, 24, 1);
    EXPECT_LT(farPeak, 0.5f) << "infinity is blurred";
    EXPECT_GT(farPeak, 0.f);
    EXPECT_LT(nearPeak, farPeak) << "the nearer point is blurrier";
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            ASSERT_TRUE(std::isfinite(pixelAt(plane, x, y, 1))) << x << ", " << y;
        }
    }

    // A Max Size of twice infinity's circle binds in front of the virtual focus: the capped slices
    // draw the true defocus from u = 2 to where the table ends, at the cap's size.
    const double cocAtInfinity = dof.uncappedCoc(0.);
    ASSERT_LT(cocAtInfinity, 0.);
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 2. * std::abs(cocAtInfinity) }));
    const ZDefocusParams cappedParams = effect->getParams(kTime, ViewIdx(0));
    const DepthOfField cappedDof(cappedParams.dof);
    const double cap = cappedDof.maxSize();
    ASSERT_GT(cap, 0.);
    EXPECT_EQ(cocAtInfinity, cappedDof.uncappedCoc(0.));
    PassContext context;
    context.scale = RenderScale::fromMipmapLevel(0);
    context.pixelAspectRatio = 1.;
    int capped = 0;
    for (const ZDefocusSlice& slice : ZDefocus::slices(cappedParams, context)) {
        if (!slice.capped) {
            continue;
        }
        ++capped;
        const double u = slice.trueCoc / cocAtInfinity;
        EXPECT_GT(u, 1.) << "slice of circle " << slice.trueCoc;
        EXPECT_LE(u, LensTrace::kVirtualFocusReach + 1e-9) << "slice of circle " << slice.trueCoc;
        EXPECT_EQ(-cap, slice.coc) << "slice of circle " << slice.trueCoc;
    }
    EXPECT_GT(capped, 0);
}

// A Focal Plane nearer than the traced Double-Gauss focuses renders at its closest focus, in the
// scene's unit, with a warning the next render takes back once the plane is in reach.
TEST_F(NativeZDefocusTest, TracedFocalPlaneNearerThanTheLensFocusesWarns)
{
    NodePtr zdefocus = makeAnimatedTracedZDefocus(kZDefocusParamFocalPlane, 0.03, 10.);
    ASSERT_TRUE(bool(zdefocus));

    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane));
    const QString warning = persistentMessage(zdefocus);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("cannot focus closer than"))) << warning.toStdString();
    EXPECT_TRUE(warning.contains(QString::fromUtf8(" m;"))) << warning.toStdString();
    EXPECT_GT(pixelAt(plane, 46, 24, 1), 0.f);

    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane, kTime + 1.));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
}

// A Focal Plane nearer than an anamorphic lens's front group can travel to renders with the group at
// the end of its travel, the x-z and y-z foci apart, with a warning the next render takes back once
// the plane is in the group's reach. The fixture's air gap is 1 mm, which stops it short of 2 m.
TEST_F(NativeZDefocusTest, TracedFrontGroupAtItsTravelLimitWarns)
{
    NodePtr zdefocus = makeAnimatedTracedZDefocus(kZDefocusParamFocalPlane, 1., 10.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("fromFile")));
    ASSERT_TRUE(setKnobValue(zdefocus, "lensFile", std::string(NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x_short_travel.zmx")));

    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane));
    const QString warning = persistentMessage(zdefocus);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("front anamorphic group cannot travel far enough to focus at 1 m;"))) << warning.toStdString();
    EXPECT_FALSE(warning.contains(QString::fromUtf8("cannot focus closer than"))) << warning.toStdString();
    EXPECT_GT(pixelAt(plane, 46, 24, 1), 0.f);

    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane, kTime + 1.));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
}

// A Filmback Offset that puts the sensor inside the traced Double-Gauss renders at the nearest offset
// where the table traces, warning until a render with a valid offset takes the warning back.
TEST_F(NativeZDefocusTest, TracedFilmbackOffsetInsideTheLensWarns)
{
    NodePtr zdefocus = makeAnimatedTracedZDefocus(kZDefocusParamFilmbackOffset, -200., -1.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamFocusMethod, std::string(kZDefocusParamFocusMethodFilmbackOffset)));

    RenderedPlane plane;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane));
    const QString warning = persistentMessage(zdefocus);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("sensor inside the lens"))) << warning.toStdString();
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            ASSERT_TRUE(std::isfinite(pixelAt(plane, x, y, 1))) << x << ", " << y;
        }
    }

    // The render traced the limit, which the node's own depth of field now holds the offset at.
    const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    const ZDefocusParams held = effect->getParams(kTime, ViewIdx(0));
    ASSERT_TRUE(held.dof.useFocusDistanceMm);
    EXPECT_LT(held.dof.focusDistanceMm, 0.);

    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &plane, kTime + 1.));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
}

// Anamorphic Plate's Auto takes a pixel aspect of 1 for a desqueezed plate and any other for a
// squeezed one; the other choices ignore it.
TEST_F(NativeZDefocusTest, AnamorphicPlateAutoFollowsThePixelAspect)
{
    ProjectPtr project = getApp()->getProject();
    project->setAutoSetProjectFormatEnabled(false);

    const auto desqueezed = [&](double par, const char* plate) {
        project->setOrAddProjectFormat(Format(0, 0, 64, 48, "nativeZDefocusPlate", par));
        NodePtr source = makeConstant(kWindow, { 0., 0., 0., 5. });
        // A Size extent leaves the source at a pixel aspect of 1; only a Format extent carries its own.
        EXPECT_TRUE(setKnobValue(source, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentFormat)));
        EXPECT_TRUE(setKnobValues(source, kNatronParamFormatPar, { par }));
        NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
        EXPECT_TRUE(bool(zdefocus));
        EXPECT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("fromFile")));
        EXPECT_TRUE(setKnobValue(zdefocus, "lensFile", std::string(NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx")));
        EXPECT_TRUE(setKnobValue(zdefocus, kTracedLensParamAnamorphicPlate, std::string(plate)));
        const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
        EXPECT_TRUE(effect != nullptr);

        return effect->getParams(kTime, ViewIdx(0)).traced.desqueezed;
    };
    EXPECT_FALSE(desqueezed(2., kTracedLensParamAnamorphicPlateAuto));
    EXPECT_FALSE(desqueezed(1.33, kTracedLensParamAnamorphicPlateAuto));
    EXPECT_TRUE(desqueezed(1., kTracedLensParamAnamorphicPlateAuto));
    EXPECT_FALSE(desqueezed(1., kTracedLensParamAnamorphicPlateSqueezed));
    EXPECT_TRUE(desqueezed(2., kTracedLensParamAnamorphicPlateDesqueezed));
}

namespace {

// The Draft table at f/32 over 4 mm of field, green only, of the lens file at path.
std::shared_ptr<const LensTrace::LensTable>
slowDraftTable(const char* path)
{
    std::string error;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&error);
    EXPECT_FALSE(catalogue.glasses().empty()) << error;
    Optics::Prescription lens;
    Optics::LensFileError fileError;
    EXPECT_TRUE(Optics::loadLensFile(path, &lens, &fileError)) << fileError.text();
    LensTrace::LensTableParams p;
    p.colour = false;
    p.fNumber = 32.;
    p.fieldRadiusMm = 4.;
    p.quality = LensTrace::LensTableQuality::Draft;
    std::string buildError;
    std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTable::build(lens, catalogue, p, &buildError);
    EXPECT_TRUE(table != nullptr) << buildError;

    return table;
}

// slowDraftTable() of the 2x anamorphic fixture. Its 2D table takes over ten seconds to bake in a
// debug build, so the cases that read it share one.
std::shared_ptr<const LensTrace::LensTable>
anamorphicDraftTable()
{
    static const std::shared_ptr<const LensTrace::LensTable> table = slowDraftTable(NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx");

    return table;
}

} // namespace

// A desqueezed plate's kernels reach no further than a squeezed plate's, along either axis: the
// squeeze shortens field positions only.
TEST_F(NativeZDefocusFieldGridTest, DesqueezedKernelsReachAsFarAsSqueezedOnes)
{
    const auto caps = [](const LensTrace::LensTable& table, bool desqueezed, int* capX, int* capY) {
        TracedLensSettings settings;
        settings.enabled = true;
        settings.desqueezed = desqueezed;
        tracedKernelCaps(&table, settings, -1., 10., 10., 10., 10., 1000., capX, capY);
    };

    const std::shared_ptr<const LensTrace::LensTable> anamorphic = anamorphicDraftTable();
    ASSERT_TRUE(anamorphic != nullptr);
    ASSERT_NEAR(2., anamorphic->squeeze(), 0.02);
    int squeezedX = 0, squeezedY = 0, desqueezedX = 0, desqueezedY = 0;
    caps(*anamorphic, false, &squeezedX, &squeezedY);
    caps(*anamorphic, true, &desqueezedX, &desqueezedY);
    EXPECT_EQ(squeezedY, desqueezedY);
    EXPECT_GT(squeezedX, 0);
    EXPECT_EQ(squeezedX, desqueezedX);

    const std::shared_ptr<const LensTrace::LensTable> symmetric = slowDraftTable(NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx");
    ASSERT_TRUE(symmetric != nullptr);
    caps(*symmetric, false, &squeezedX, &squeezedY);
    caps(*symmetric, true, &desqueezedX, &desqueezedY);
    EXPECT_EQ(squeezedX, desqueezedX);
    EXPECT_EQ(squeezedY, desqueezedY);
}

// The 2x anamorphic fixture's kernels are taller than wide on the sensor, and a desqueezed plate
// keeps that shape: the squeeze only shortens the field position, which on the axis is nothing.
TEST_F(NativeZDefocusFieldGridTest, DesqueezedAnamorphicKernelsStayTallerThanWide)
{
    const std::shared_ptr<const LensTrace::LensTable> table = anamorphicDraftTable();
    ASSERT_TRUE(table != nullptr);
    ASSERT_NEAR(2., table->squeeze(), 0.02);

    LensAberrationParams aberration;
    aberration.perCell = true;
    aberration.cellSize = kLensCellSize;
    aberration.coverage = 0.;
    const LensAberration cells(aberration, RectI(0, 0, 400, 300), 1., 1., 1.);
    const BokehShapeParams shape {};
    struct Case {
        double u;
        double radius;
        double infinity;
        int cap;
    };
    // Beyond focus, and a capped slice: its true relative defocus 0.9 with the radii scaled down to
    // a Max Size of 32, the radius at infinity scaled with them.
    const Case cases[] = { { -0.5, 10., 10., 60 }, { 0.875, 30., 34., 160 }, { 0.9, 32., 32. / 0.9, 200 } };
    for (const Case& c : cases) {
        const auto extents = [&](bool desqueezed, int* width, int* height) {
            TracedLensSettings settings;
            settings.enabled = true;
            settings.desqueezed = desqueezed;
            BokehRunCache cache;
            const BokehRunCache::Runs runs = tracedKernelRuns(*table, settings, cells, shape, cache, c.u, c.radius, c.radius, c.infinity, c.infinity, c.cap, c.cap, 1, 0, 0);
            ASSERT_TRUE(bool(runs));
            int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
            for (const BokehRun& run : *runs) {
                if (run.weight <= 0.f) {
                    continue;
                }
                x0 = std::min(x0, (int)run.dx0);
                x1 = std::max(x1, (int)run.dx0 + (int)run.length - 1);
                y0 = std::min(y0, (int)run.dy);
                y1 = std::max(y1, (int)run.dy);
            }
            *width = x1 - x0 + 1;
            *height = y1 - y0 + 1;
        };
        int squeezedWidth = 0, squeezedHeight = 0, desqueezedWidth = 0, desqueezedHeight = 0;
        extents(false, &squeezedWidth, &squeezedHeight);
        extents(true, &desqueezedWidth, &desqueezedHeight);
        ASSERT_GT(squeezedWidth, 0) << "u " << c.u;
        ASSERT_GT(desqueezedWidth, 0) << "u " << c.u;
        EXPECT_GE(desqueezedHeight, 1.5 * desqueezedWidth) << "u " << c.u;
        EXPECT_EQ(squeezedWidth, desqueezedWidth) << "u " << c.u;
        EXPECT_EQ(squeezedHeight, desqueezedHeight) << "u " << c.u;
    }
}

namespace {

// The table a render builds of lens at focalLengthMm, focused focusMm from its entrance pupil: a
// 36 mm film back over a 4:3 frame, f/2.8, Draft, green only. Only every fourth defocus row is
// baked; a lookup at one of those rows reads exactly what the full table holds there.
std::shared_ptr<const LensTrace::LensTable>
renderDraftTable(const Optics::Prescription& lens,
                 double focalLengthMm,
                 double focusMm)
{
    std::string error;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&error);
    EXPECT_FALSE(catalogue.glasses().empty()) << error;
    LensTrace::LensTableParams p;
    p.colour = false;
    p.focalLengthMm = focalLengthMm;
    p.fNumber = 2.8;
    p.focusDistanceMm = focusMm;
    p.fieldRadiusMm = 18. * std::hypot(1., 0.75);
    p.quality = LensTrace::LensTableQuality::Draft;
    p.defocusStride = 4;
    std::string buildError;
    std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTable::build(lens, catalogue, p, &buildError);
    EXPECT_TRUE(table != nullptr) << buildError;

    return table;
}

// Height over width of the desqueezed axial kernel of lens focused at 2 m, 5 m and 12 m, each at
// least bar: a front anamorphic keeps its tall bokeh on both sides of focus and away from the
// distance its cylinders are designed for.
// Each highlight sits where the defocus blur, not the lens's in-focus spot, sets the kernel's shape:
// in thin-lens radii at infinity that spot grows with the focus distance, from about 0.2 at 2 m to
// 1 at 12 m for the 2x fixture, while the paraxial disc is 2 |u| across. A highlight beyond focus
// cannot pass u = 1, too little at 12 m, so the far focuses take a near highlight. The 2 m focus
// takes one 5.7 m away (u = 0.65), the 5 m and 12 m focuses one at a fifth of the focus distance
// (u = -4, the table's nearest row): a disc at least 6x the spot. The kernel's radius is held at
// 32 px by the radius at infinity.
void
expectFrontAnamorphicBokehTallerThanWide(const Optics::Prescription& lens,
                                         double focalLengthMm,
                                         double bar)
{
    const double radius = 32.;
    LensAberrationParams aberration;
    aberration.perCell = true;
    aberration.cellSize = kLensCellSize;
    aberration.coverage = 0.;
    const LensAberration cells(aberration, RectI(0, 0, 400, 300), 1., 1., 1.);
    const BokehShapeParams shape {};
    TracedLensSettings settings;
    settings.enabled = true;
    settings.desqueezed = true;
    struct Case {
        double focusMm;
        double u;
    };
    const Case cases[] = { { 2000., 0.65 }, { 5000., -4. }, { 12000., -4. } };
    for (const Case& c : cases) {
        const std::shared_ptr<const LensTrace::LensTable> table = renderDraftTable(lens, focalLengthMm, c.focusMm);
        ASSERT_TRUE(table != nullptr) << c.focusMm;
        ASSERT_GT(table->squeeze(), 1.5) << c.focusMm;
        const double infinity = radius / std::fabs(c.u);
        int capX = 0, capY = 0;
        tracedKernelCaps(table.get(), settings, c.u, radius, radius, infinity, infinity, 1000., &capX, &capY);
        BokehRunCache cache;
        const BokehRunCache::Runs runs = tracedKernelRuns(*table, settings, cells, shape, cache, c.u, radius, radius, infinity, infinity, capX, capY, 1, 0, 0);
        ASSERT_TRUE(bool(runs)) << c.focusMm;
        int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        for (const BokehRun& run : *runs) {
            if (run.weight <= 0.f) {
                continue;
            }
            x0 = std::min(x0, (int)run.dx0);
            x1 = std::max(x1, (int)run.dx0 + (int)run.length - 1);
            y0 = std::min(y0, (int)run.dy);
            y1 = std::max(y1, (int)run.dy);
        }
        const int width = x1 - x0 + 1, height = y1 - y0 + 1;
        ASSERT_GT(width, 1) << c.focusMm;
        const double ratio = (double)height / width;
        std::cout << "focus " << c.focusMm / 1000. << " m, highlight " << c.focusMm / (1. - c.u) / 1000. << " m: " << width << " x " << height << " px, height/width " << ratio << "\n";
        EXPECT_GE(ratio, bar) << "focus " << c.focusMm << " mm";
    }
}

} // namespace

// The 2x fixture's desqueezed bokeh at render settings stays taller than wide focused nearer and
// farther than the 5 m its front cylinders are designed for, as its front group focuses by its air
// gap. 1.5 sits halfway between round and the squeeze.
TEST_F(NativeZDefocusFieldGridTest, FrontAnamorphicFixtureBokehIsTallAtEveryFocus)
{
    Optics::Prescription lens;
    Optics::LensFileError fileError;
    ASSERT_TRUE(Optics::loadLensFile(NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx", &lens, &fileError)) << fileError.text();
    expectFrontAnamorphicBokehTallerThanWide(lens, 50., 1.5);
}

// The same for a bundled front anamorphic designed for infinity. Its reconstruction mixes spherical
// elements into the cylinder group, which rounds its bokeh, hence the lower bar.
TEST_F(NativeZDefocusFieldGridTest, FrontAnamorphicBundledBokehIsTallAtEveryFocus)
{
    Optics::Prescription lens;
    std::string error;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Atlas/orion-40mm-t2", &lens, &error)) << error;
    expectFrontAnamorphicBokehTallerThanWide(lens, 40., 1.3);
}

// A capped slice's kernel is the true defocus's kernel scaled to the cap: built the way the passes
// build it, from the slice ZDefocus::slices() makes, its shape normalised by its radii is the
// uncapped kernel's at the same relative defocus, and not that of the smaller defocus the capped
// radii would sit at on their own.
TEST_F(NativeZDefocusTest, CappedSliceKernelIsTheTrueShapeScaledToTheCap)
{
    std::string error;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&error);
    ASSERT_FALSE(catalogue.glasses().empty()) << error;
    Optics::Prescription lens;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    // Coma and impression make the shape depend strongly on the defocus, and flip it across focus.
    LensTrace::LensTableParams p;
    p.focalLengthMm = 50.;
    p.fNumber = 1.4;
    p.focusDistanceMm = 400.;
    p.fieldRadiusMm = 21.6;
    p.colour = false;
    p.quality = LensTrace::LensTableQuality::Draft;
    p.terms.coma = -0.8;
    p.terms.impression = 0.8;
    std::string buildError;
    std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTable::build(lens, catalogue, p, &buildError);
    ASSERT_TRUE(table != nullptr) << buildError;

    NodePtr placeholder = makeZDefocus(NodePtr(), std::string(kNatronColorViewRGBA) + ".R", 0.5, 20.);
    ASSERT_TRUE(bool(placeholder));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(placeholder->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    PassContext context;
    context.scale = RenderScale::fromMipmapLevel(0);
    context.pixelAspectRatio = 1.;
    ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
    const double cocAtInfinity = DepthOfField(params.dof).uncappedCoc(0.);
    ASSERT_TRUE(std::isfinite(cocAtInfinity));
    ASSERT_GT(cocAtInfinity, 0.);
    params.dof.maxSize = cocAtInfinity / 4.;
    params.traced.enabled = true;
    const std::vector<ZDefocusSlice> sliceList = ZDefocus::slices(params, context);
    const ZDefocusSlice* capped = nullptr;
    for (const ZDefocusSlice& slice : sliceList) {
        if (slice.capped && (slice.coc < 0.) && (!capped || (slice.trueCoc < capped->trueCoc))) {
            capped = &slice;
        }
    }
    ASSERT_TRUE(capped != nullptr);
    ASSERT_LT(capped->trueCoc, 3. * capped->coc);

    LensAberrationParams aberration;
    aberration.perCell = true;
    aberration.cellSize = kLensCellSize;
    aberration.coverage = 1.;
    const LensAberration cells(aberration, RectI(0, 0, 400, 300), 1., 1., 1.);
    const double scale = cells.groupScale(0);
    // A cell about halfway to the frame's corner, along x.
    const int cellI = 4;

    // The shape of a kernel as the distribution of its light along each axis, over the radii it
    // was drawn at; each pixel's light is spread over the pixel's width, so that a kernel drawn at
    // a small radius is not told apart from a large one by its coarser pixels alone.
    constexpr int bins = 80;
    constexpr double binWidth = 0.05;
    struct Shape {
        std::vector<double> x = std::vector<double>(bins, 0.);
        std::vector<double> y = std::vector<double>(bins, 0.);
    };
    const auto spread = [&](std::vector<double>& histogram, double lo, double hi, double weight) {
        for (int b = 0; b < bins; ++b) {
            const double binLo = (b - bins / 2) * binWidth;
            const double binHi = binLo + binWidth;
            const double overlap = std::min(hi, (b == bins - 1) ? hi : binHi) - std::max(lo, (b == 0) ? lo : binLo);
            if (overlap > 0.) {
                histogram[b] += weight * overlap / (hi - lo);
            }
        }
    };
    const auto build = [&](const ZDefocusSlice& slice, const ZDefocusParams& at) {
        double rx = 0.;
        double ry = 0.;
        ZDefocus::radii(at, context, slice.coc, scale, &rx, &ry);
        BokehRunCache cache;
        const BokehRunCache::Runs runs = ZDefocus::tracedSliceRuns(at, context, *table, cells, cache, slice, std::make_pair(rx, ry), 0, cellI, 0);
        Shape shape;
        EXPECT_TRUE(bool(runs));
        if (!runs) {
            return shape;
        }
        double total = 0.;
        for (const BokehRun& run : *runs) {
            for (int k = 0; k < run.length; ++k) {
                const double x = run.dx0 + k;
                total += run.weight;
                spread(shape.x, (x - 0.5) / rx, (x + 0.5) / rx, run.weight);
                spread(shape.y, (run.dy - 0.5) / ry, (run.dy + 0.5) / ry, run.weight);
            }
        }
        EXPECT_GT(total, 0.);
        for (double& v : shape.x) {
            v /= total;
        }
        for (double& v : shape.y) {
            v /= total;
        }

        return shape;
    };

    // The slice as the passes draw it, then the uncapped slice of the true defocus, and the slice
    // as it would be were the capped circle its own defocus.
    ZDefocusParams uncapped = params;
    uncapped.dof.maxSize = 1000.;
    ZDefocusSlice truth;
    truth.coc = capped->trueCoc;
    ZDefocusSlice ownDefocus = *capped;
    ownDefocus.capped = false;
    ownDefocus.shapeScale = 1.;
    const Shape got = build(*capped, params);
    const Shape want = build(truth, uncapped);
    const Shape wrong = build(ownDefocus, params);
    // The distance between two shapes: the area between their cumulative distributions along each
    // axis, in radii.
    const auto distance = [&](const Shape& s) {
        double sum = 0.;
        double cumulativeS = 0., cumulativeWant = 0.;
        double cumulativeSY = 0., cumulativeWantY = 0.;
        for (int b = 0; b < bins; ++b) {
            cumulativeS += s.x[b];
            cumulativeWant += want.x[b];
            cumulativeSY += s.y[b];
            cumulativeWantY += want.y[b];
            sum += (std::fabs(cumulativeS - cumulativeWant) + std::fabs(cumulativeSY - cumulativeWantY)) * binWidth;
        }

        return sum;
    };
    EXPECT_GT(distance(wrong), 0.2) << "got " << distance(got) << " wrong " << distance(wrong);
    EXPECT_LT(distance(got), 0.25 * distance(wrong)) << "got " << distance(got) << " wrong " << distance(wrong);
}

// Where Max Size binds, a traced lens gets capped slices past the outermost slice of each side,
// all at the cap's radii but at true circles of confusion spread to the table's end; without a
// traced lens, or on a side whose circles never reach the cap, the slice list is the plain one,
// and a pixel within the cap maps to the same slice as before.
TEST_F(NativeZDefocusTest, CappedSlicesCarryTheTrueDefocusPastMaxSize)
{
    const double focalPlane = 0.5;
    const double size = 20.;
    NodePtr placeholder = makeZDefocus(NodePtr(), std::string(kNatronColorViewRGBA) + ".R", focalPlane, size);
    ASSERT_TRUE(bool(placeholder));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(placeholder->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    PassContext context;
    context.scale = RenderScale::fromMipmapLevel(0);
    context.pixelAspectRatio = 1.;
    const auto coc = [&](const DepthOfField& dof, double target) {
        // In inverse distance with no depth of field, coc = Size (focalPlane - depth) / focalPlane.
        const float depth = (float)(focalPlane - target * focalPlane / size);
        EXPECT_NEAR(target, dof.uncappedCoc(depth), 1e-3);

        return depth;
    };

    // Max Size 10 under the 20 at infinity: the cap binds behind, and in front at any distance.
    ZDefocusParams plain = effect->getParams(kTime, ViewIdx(0));
    plain.dof.maxSize = 10.;
    ZDefocusParams traced = plain;
    traced.traced.enabled = true;
    const std::vector<ZDefocusSlice> plainList = ZDefocus::slices(plain, context);
    const std::vector<ZDefocusSlice> tracedList = ZDefocus::slices(traced, context);
    for (const ZDefocusSlice& slice : plainList) {
        EXPECT_FALSE(slice.capped);
    }

    std::vector<ZDefocusSlice> ordinary;
    int front = 0, behind = 0;
    for (const ZDefocusSlice& slice : tracedList) {
        if (!slice.capped) {
            ordinary.push_back(slice);
            continue;
        }
        EXPECT_DOUBLE_EQ(10., std::abs(slice.coc));
        EXPECT_GT(std::abs(slice.trueCoc), 10.);
        EXPECT_EQ(slice.trueCoc < 0., slice.coc < 0.);
        EXPECT_NEAR(10., slice.shapeScale * std::abs(slice.trueCoc), 1e-9);
        if (slice.coc < 0.) {
            ++front;
        } else {
            ++behind;
        }
    }
    EXPECT_EQ(ZDefocus::kCappedSlicesFront, front);
    EXPECT_EQ(ZDefocus::kCappedSlicesBehind, behind);
    ASSERT_EQ(plainList.size(), ordinary.size());
    for (std::size_t k = 0; k < plainList.size(); ++k) {
        EXPECT_EQ(plainList[k].coc, ordinary[k].coc);
        EXPECT_EQ(plainList[k].radiusX, ordinary[k].radiusX);
        EXPECT_EQ(plainList[k].radiusY, ordinary[k].radiusY);
    }
    ASSERT_EQ(plainList.size() + (std::size_t)(front + behind), tracedList.size());
    // Spread in true defocus up to the point at infinity behind and the table's end in front.
    EXPECT_NEAR(20., tracedList.back().trueCoc, 1e-9);
    EXPECT_NEAR(-80., tracedList.front().trueCoc, 1e-9);
    for (std::size_t k = 1; k < tracedList.size(); ++k) {
        EXPECT_LT(tracedList[k - 1].shapeCoc(), tracedList[k].shapeCoc()) << "slice " << k;
    }

    // A pixel within the cap lands where it did, and one past it on the capped slice of its true defocus.
    const DepthOfField dof(traced.dof);
    const int offset = front;
    for (double target : { -9., -4., -0.5, 0., 0.5, 4., 9.9 }) {
        const float depth = coc(dof, target);
        const float cocValue = ZDefocus::pixelCoc(traced, context, dof, depth);
        EXPECT_EQ(ZDefocus::pixelCoc(plain, context, dof, depth), cocValue) << target;
        EXPECT_EQ(ZDefocus::sliceOf(plainList, ZDefocus::pixelCoc(plain, context, dof, depth)) + offset, ZDefocus::sliceOf(tracedList, cocValue)) << target;
    }
    const std::size_t lastOrdinary = (std::size_t)offset + plainList.size() - 1;
    const int past = ZDefocus::sliceOf(tracedList, ZDefocus::pixelCoc(traced, context, dof, coc(dof, 14.)));
    EXPECT_TRUE(tracedList[(std::size_t)past].capped);
    EXPECT_GT((std::size_t)past, lastOrdinary);
    EXPECT_NEAR(14., tracedList[(std::size_t)past].trueCoc, 20. / 3.);
    EXPECT_EQ((int)tracedList.size() - 1, ZDefocus::sliceOf(tracedList, ZDefocus::pixelCoc(traced, context, dof, coc(dof, 20.))));

    // A cap above the circle at infinity leaves the behind side plain.
    traced.dof.maxSize = 30.;
    for (const ZDefocusSlice& slice : ZDefocus::slices(traced, context)) {
        EXPECT_FALSE(slice.capped && (slice.coc > 0.));
    }
}

// An Image kernel with no Kernel input leaves the image unchanged and warns.
TEST_F(NativeZDefocusTest, DisconnectedKernelIsIdentityWithWarning)
{
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    setParitySourceExtraLayer(source, true);
    NodePtr zdefocus = makeZDefocus(source, std::string(kParitySourceExtraLayerID) + ".R", 0.5, 12.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeImage)));

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(source, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));
    EXPECT_EQ(QString::fromUtf8(Defocus::kernelNotConnectedMessage().c_str()), persistentMessage(zdefocus));
}

// A pixel does not depend on the window it is rendered in: sub-windows match the full render.
TEST_F(NativeZDefocusTest, RegionIndependence)
{
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    setParitySourceExtraLayer(source, true);
    // Depths in front of, at and behind the focus, and some infinitely far.
    NodePtr zdefocus = makeZDefocus(source, std::string(kParitySourceExtraLayerID) + ".R", 0.5, 12.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 20. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 8. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeBlades)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightGain, { 3. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightThreshold, { 0.4 }));

    RenderedPlane full;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &full));
    const RectI windows[] = { RectI(10, 7, 37, 29), RectI(0, 0, 9, 48), RectI(50, 40, 64, 48), RectI(31, 23, 32, 24) };
    for (const RectI& window : windows) {
        RenderedPlane part;
        ASSERT_TRUE(renderRGBA(zdefocus, window, &part));
        std::size_t differing = 0;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    if (pixelAt(part, x, y, c) != pixelAt(full, x, y, c)) {
                        ++differing;
                    }
                }
            }
        }
        EXPECT_EQ(0u, differing) << window.x1 << "," << window.y1 << " " << window.x2 << "," << window.y2;
    }
}

// The passes' halo of a traced lens follows the kernels its slices draw: it holds every slice's
// kernel in every cell and channel group, and is not much wider than the widest of them, where the
// lens's farthest reach at any defocus, scaled by the circle at infinity, is several times wider.
TEST_F(NativeZDefocusSmallFilmBackTest, TracedHaloHoldsEveryKernelAndIsNotMuchWider)
{
    NodePtr placeholder = makeZDefocus(NodePtr(), std::string(kNatronColorViewRGBA) + ".R", 0.5, 20.);
    ASSERT_TRUE(bool(placeholder));
    ASSERT_TRUE(setSmallFilmBack(placeholder));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(placeholder->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    PassContext context;
    context.scale = RenderScale::fromMipmapLevel(0);
    context.pixelAspectRatio = 1.;
    const ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
    ASSERT_TRUE(params.traced.enabled);
    const double cocAtInfinity = DepthOfField(params.dof).uncappedCoc(0.);
    ASSERT_TRUE(std::isfinite(cocAtInfinity));
    ASSERT_GT(cocAtInfinity, 4. * params.dof.maxSize);

    std::string error;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&error);
    ASSERT_FALSE(catalogue.glasses().empty()) << error;
    Optics::Prescription lens;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    std::string buildError;
    const std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTableCache::global().get(lens, catalogue, params.traced.table, &buildError);
    ASSERT_TRUE(table != nullptr) << buildError;

    const std::vector<ZDefocusSlice> sliceList = ZDefocus::slices(params, context);
    bool anyCapped = false;
    for (const ZDefocusSlice& slice : sliceList) {
        anyCapped = anyCapped || slice.capped;
    }
    EXPECT_TRUE(anyCapped);
    int haloX = 0;
    int haloY = 0;
    ZDefocus::halo(params, context, sliceList, table.get(), &haloX, &haloY);

    // Cells out to the corners of a frame, where the field moves the kernels most.
    LensAberrationParams aberration = params.lens;
    aberration.perCell = true;
    aberration.cellSize = kLensCellSize;
    aberration.coverage = 1.;
    const RectI frame(0, 0, 400, 300);
    const LensAberration cells(aberration, frame, 1., 1., 1.);
    BokehRunCache cache;
    int widestX = 0;
    int widestY = 0;
    int kernels = 0;
    for (const ZDefocusSlice& slice : sliceList) {
        for (int group = 0; group < cells.groupCount(); ++group) {
            double rx = 0.;
            double ry = 0.;
            ZDefocus::radii(params, context, slice.coc, cells.groupScale(group), &rx, &ry);
            if (BokehKernel::isIdentityRadius(rx, ry)) {
                continue;
            }
            int capX = 0;
            int capY = 0;
            ZDefocus::tracedCaps(params, context, table.get(), slice.shapeCoc(), rx, ry, slice.shapeScale, &capX, &capY);
            EXPECT_LE(capX, haloX) << "slice of circle " << slice.coc << " group " << group;
            EXPECT_LE(capY, haloY) << "slice of circle " << slice.coc << " group " << group;
            for (int j = cells.cellRow(frame.y1); j <= cells.cellRow(frame.y2 - 1); ++j) {
                for (int i = cells.cellColumn(frame.x1); i <= cells.cellColumn(frame.x2 - 1); ++i) {
                    const BokehRunCache::Runs runs = ZDefocus::tracedSliceRuns(params, context, *table, cells, cache, slice, std::make_pair(rx, ry), group, i, j);
                    ASSERT_TRUE(bool(runs));
                    int kernelX = 0;
                    int kernelY = 0;
                    for (const BokehRun& run : *runs) {
                        kernelX = std::max({ kernelX, std::abs(run.dx0), std::abs(run.dx0 + run.length - 1) });
                        kernelY = std::max(kernelY, std::abs(run.dy));
                    }
                    EXPECT_LE(kernelX, haloX) << "slice of circle " << slice.coc << " group " << group << " cell " << i << "," << j;
                    EXPECT_LE(kernelY, haloY) << "slice of circle " << slice.coc << " group " << group << " cell " << i << "," << j;
                    widestX = std::max(widestX, kernelX);
                    widestY = std::max(widestY, kernelY);
                    ++kernels;
                }
            }
        }
    }
    ASSERT_GT(kernels, 0);
    ASSERT_GT(widestX, 0);
    ASSERT_GT(widestY, 0);
    std::printf("ZDefocusTracedHalo halo=%dx%d widest=%dx%d kernels=%d\n", haloX, haloY, widestX, widestY, kernels);
    std::fflush(stdout);
    EXPECT_LE(haloX, 1.35 * widestX);
    EXPECT_LE(haloY, 1.35 * widestY);
}

// With the lens's table a traced slice's cells follow the larger of its thin-lens radius and its
// traced cap, so that a kernel reaching far past its radius is not drawn once per small cell.
TEST_F(NativeZDefocusSmallFilmBackTest, TracedSliceCellsFollowTheTracedCap)
{
    NodePtr placeholder = makeZDefocus(NodePtr(), std::string(kNatronColorViewRGBA) + ".R", 0.5, 20.);
    ASSERT_TRUE(bool(placeholder));
    ASSERT_TRUE(setSmallFilmBack(placeholder));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(placeholder->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    PassContext context;
    context.scale = RenderScale::fromMipmapLevel(0);
    context.pixelAspectRatio = 1.;
    const ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
    ASSERT_TRUE(params.traced.enabled);

    std::string error;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&error);
    ASSERT_FALSE(catalogue.glasses().empty()) << error;
    Optics::Prescription lens;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    std::string buildError;
    const std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTableCache::global().get(lens, catalogue, params.traced.table, &buildError);
    ASSERT_TRUE(table != nullptr) << buildError;

    std::size_t grown = 0;
    for (const ZDefocusSlice& slice : ZDefocus::slices(params, context)) {
        int capX = 0;
        int capY = 0;
        ZDefocus::tracedCaps(params, context, table.get(), slice.shapeCoc(), slice.radiusX, slice.radiusY, slice.shapeScale, &capX, &capY);
        const double reach = std::max({ slice.radiusX, slice.radiusY, (double)capX, (double)capY });
        const double side = ZDefocus::sliceCellSize(params, context, slice, table.get());
        EXPECT_EQ(lensCellSizeFor(params.lens.cellSize, reach), side) << "slice of circle " << slice.coc;
        EXPECT_LE(ZDefocus::sliceCellSize(params, context, slice), side) << "slice of circle " << slice.coc;
        grown += (side > ZDefocus::sliceCellSize(params, context, slice)) ? 1 : 0;
    }
    std::printf("ZDefocusTracedCells grown=%zu\n", grown);
    std::fflush(stdout);
}

// A render of part of the image matches the same part of a whole render bit for bit through a
// traced lens whose halo follows its slices' kernels, with capped slices on both sides of focus.
TEST_F(NativeZDefocusSmallFilmBackTest, TracedLensRegionIndependence)
{
    NodePtr source;
    NodePtr zdefocus = makeSmallFilmBackScene(&source);
    ASSERT_TRUE(bool(zdefocus));

    RenderedPlane full;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &full));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    // The FFT gather's blocks follow the window, so its rounding does too: there a window only
    // matches the whole frame to within float rounding.
    const bool byFft = ZDefocus::lastFftStats().cells > 0;
    RenderedPlane input;
    ASSERT_TRUE(renderRGBA(source, kWindow, &input));
    EXPECT_GT(countDiffering(input.pixels, full.pixels), 0u) << "the lens defocuses the image";
    const RectI windows[] = { RectI(10, 7, 37, 29), RectI(0, 0, 9, 48), RectI(50, 40, 64, 48), RectI(31, 23, 32, 24) };
    for (const RectI& window : windows) {
        RenderedPlane part;
        ASSERT_TRUE(renderRGBA(zdefocus, window, &part));
        std::size_t differing = 0;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    const float got = pixelAt(part, x, y, c);
                    const float want = pixelAt(full, x, y, c);
                    const bool same = byFft ? (std::fabs(got - want) <= 1e-6 * std::max(1.f, std::fabs(want))) : (got == want);
                    if (!same) {
                        ++differing;
                    }
                }
            }
        }
        EXPECT_EQ(0u, differing) << window.x1 << "," << window.y1 << " " << window.x2 << "," << window.y2;
    }
}

// Gathered by FFT, the traced kernels give what their exact weights give gathered over runs.
TEST_F(NativeZDefocusSmallFilmBackTest, TracedFftGatherMatchesTheExactRuns)
{
    NodePtr zdefocus = makeSmallFilmBackScene();
    ASSERT_TRUE(bool(zdefocus));

    RenderedPlane runs;
    {
        FftModeGuard overRuns(ZDefocusFftMode::Never, true);
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &runs));
        EXPECT_EQ(0u, ZDefocus::lastFftStats().cells);
    }
    RenderedPlane fft;
    ZDefocusFftStats stats;
    {
        FftModeGuard byFft(ZDefocusFftMode::Always);
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &fft));
        stats = ZDefocus::lastFftStats();
    }
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    EXPECT_GT(stats.slices, 0u);
    EXPECT_GT(stats.cells, 0u);
    EXPECT_GT(stats.scratches, 0u);
    EXPECT_LE(stats.scratches, (std::size_t)std::max(1, appPTR->getStableNCPUsForEffect()));
    EXPECT_GT(stats.blockBytes, 0u);
    EXPECT_LE(stats.bytes, stats.scratches * stats.blockBytes);

    ASSERT_EQ(runs.pixels.size(), fft.pixels.size());
    std::size_t differing = 0;
    double worst = 0.;
    for (std::size_t i = 0; i < runs.pixels.size(); ++i) {
        const double want = runs.pixels[i];
        const double error = std::fabs((double)fft.pixels[i] - want) / std::max(1., std::fabs(want));
        worst = std::max(worst, error);
        differing += (error <= 1e-6) ? 0 : 1;
    }
    EXPECT_EQ(0u, differing) << "worst relative error " << worst;
}

TEST(NativeZDefocusFftChoiceTest, FollowsTheModeAndTheCost)
{
    {
        FftModeGuard automatic(ZDefocusFftMode::Auto);
        EXPECT_TRUE(ZDefocus::useFftGather(100., 50.));
        EXPECT_FALSE(ZDefocus::useFftGather(100., 100.));
        EXPECT_FALSE(ZDefocus::useFftGather(100., 150.));
        EXPECT_FALSE(ZDefocus::useFftGather(100., std::numeric_limits<double>::infinity()));
        EXPECT_FALSE(ZDefocus::useFftGather(100., std::numeric_limits<double>::quiet_NaN()));
    }
    {
        FftModeGuard always(ZDefocusFftMode::Always);
        EXPECT_TRUE(ZDefocus::useFftGather(1., 1e9));
    }
    {
        FftModeGuard never(ZDefocusFftMode::Never);
        EXPECT_FALSE(ZDefocus::useFftGather(1e9, 1.));
    }
}

// A disc of 191 px read over 800 runs: on 32 px cells, whose blends the CPU's bands cut into
// pieces each padded by the whole kernel, its runs and their rounding cost less than its FFT,
// which a cost of one transform over the whole blend would not find; on 256 px cells the FFT
// costs far less. A small kernel keeps its runs on either.
TEST(NativeZDefocusFftChoiceTest, ChargesBandPiecesAndRounding)
{
    FftModeGuard automatic(ZDefocusFftMode::Auto);
    const RectI format(0, 0, 1920, 1080);
    const auto lensOf = [&format](double cellSize) {
        LensAberrationParams params;
        params.perCell = true;
        params.cellSize = cellSize;

        return LensAberration(params, format, 1., 1., 1.);
    };
    const auto disc = [](int halo) {
        auto kernel = std::make_shared<BokehDenseKernel>();
        kernel->haloX = halo;
        kernel->haloY = halo;
        kernel->weights.assign((std::size_t)kernel->width() * (std::size_t)kernel->height(), 0.f);
        for (int y = -halo; y <= halo; ++y) {
            for (int x = -halo; x <= halo; ++x) {
                if (x * x + y * y <= halo * halo) {
                    kernel->weights[(std::size_t)(y + halo) * (std::size_t)kernel->width() + (std::size_t)(x + halo)] = 1.f;
                }
            }
        }

        return BokehRunCache::Dense(kernel);
    };
    const auto runsOf = [](std::size_t count) {
        return BokehRunCache::Runs(std::make_shared<std::vector<BokehRun>>(count));
    };
    const LensAberration small = lensOf(32.);
    const LensAberration large = lensOf(256.);
    ASSERT_TRUE(small.hasCatEye());
    ASSERT_EQ(32, small.columnStart(1) - small.columnStart(0));
    ASSERT_EQ(256, large.columnStart(1) - large.columnStart(0));
    const BokehRunCache::Dense big = disc(95);
    const BokehRunCache::Runs bigRuns = runsOf(800);
    EXPECT_FALSE(ZDefocus::tracedGathersByFft(small, format.width(), format.height(), 95, 95, [&]() { return big; }, [&]() { return bigRuns; }));
    EXPECT_TRUE(ZDefocus::tracedGathersByFft(large, format.width(), format.height(), 95, 95, [&]() { return big; }, [&]() { return bigRuns; }));

    const BokehRunCache::Dense little = disc(8);
    const BokehRunCache::Runs littleRuns = runsOf(17);
    EXPECT_FALSE(ZDefocus::tracedGathersByFft(small, format.width(), format.height(), 8, 8, [&]() { return little; }, [&]() { return littleRuns; }));
    EXPECT_FALSE(ZDefocus::tracedGathersByFft(large, format.width(), format.height(), 8, 8, [&]() { return little; }, [&]() { return littleRuns; }));
}

// A traced Double-Gauss gives the bokeh of a point at the format's centre and of one towards its
// corner different shapes, where the procedural lens draws both alike.
TEST_F(NativeZDefocusTest, TracedLensVariesAcrossTheField)
{
    const int centreX = 32;
    const int centreY = 24;
    const int cornerX = 52;
    const int cornerY = 38;
    // Everything is 0.3 m away, the 50 mm lens at f/2 focused at 10 m: about 8 pixels across.
    NodePtr black = makeConstant(kWindow, { 0., 0., 0., 0.3 });
    NodePtr centre = makeBoxOver(black, RectI(centreX, centreY, centreX + 1, centreY + 1), { 1., 1., 1., 0.3 });
    NodePtr points = makeBoxOver(centre, RectI(cornerX, cornerY, cornerX + 1, cornerY + 1), { 1., 1., 1., 0.3 });
    ASSERT_TRUE(bool(points));
    NodePtr zdefocus = makeZDefocus(points, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 2. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 32. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(kZDefocusParamLensQualityDraft)));

    // The largest difference between the two points' neighbourhoods, in red.
    const auto difference = [&](const RenderedPlane& plane) {
        double most = 0.;
        for (int dy = -5; dy <= 5; ++dy) {
            for (int dx = -5; dx <= 5; ++dx) {
                const float a = pixelAt(plane, centreX + dx, centreY + dy, 0);
                const float b = pixelAt(plane, cornerX + dx, cornerY + dy, 0);
                EXPECT_TRUE(std::isfinite(a) && std::isfinite(b));
                most = std::max(most, std::fabs((double)a - (double)b));
            }
        }

        return most;
    };

    RenderedPlane procedural;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &procedural));
    EXPECT_LT(pixelAt(procedural, centreX, centreY, 0), 0.5f) << "the points are defocused";
    EXPECT_LT(difference(procedural), 1e-4);

    ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("database")));
    ASSERT_TRUE(setKnobValue(zdefocus, "lens", std::string("Classic Designs/dgauss50")));
    RenderedPlane traced;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &traced));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    EXPECT_GT(difference(traced), 1e-3);
    EXPECT_LT(pixelAt(traced, centreX, centreY, 0), 0.5f) << "the traced lens defocuses too";
}

// A traced lens's kernels are kept across renders, and its output is the same whether its table
// was already traced when the render was planned or not. Regions asked for outside a render, as the
// user interface's thread asks for them, never trace the lens.
TEST_F(NativeZDefocusTest, TracedKernelsAreKeptAndTheOutputDoesNotDependOnTheTableCache)
{
    NodePtr black = makeConstant(kWindow, { 0., 0., 0., 0.3 });
    NodePtr centre = makeBoxOver(black, RectI(32, 24, 33, 25), { 1., 1., 1., 0.3 });
    NodePtr points = makeBoxOver(centre, RectI(52, 38, 53, 39), { 1., 1., 1., 0.3 });
    ASSERT_TRUE(bool(points));
    NodePtr zdefocus = makeZDefocus(points, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 2. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 32. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(kZDefocusParamLensQualityDraft)));
    ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("database")));
    ASSERT_TRUE(setKnobValue(zdefocus, "lens", std::string("Classic Designs/dgauss50")));
    const std::shared_ptr<BokehRunCache>& cache = BokehRunCache::shared();

    LensTrace::LensTableCache& tables = LensTrace::LensTableCache::global();
    tables.clear();
    const int tablesBefore = tables.buildCount();
    const EffectInstancePtr effect = zdefocus->getEffectInstance();
    RectD rod;
    bool isProjectFormat = false;
    EXPECT_NE(eStatusFailed, effect->getRegionOfDefinition_public(effect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat));
    double inputTime = 0.;
    ViewIdx inputView(0);
    int inputNb = -1;
    EXPECT_FALSE(effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, kWindow, ViewIdx(0), &inputTime, &inputView, &inputNb));
    EXPECT_EQ(tablesBefore, tables.buildCount()) << "no table is traced outside a render";

    const std::size_t before = cache->buildCount();
    RenderedPlane cold;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &cold));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    EXPECT_EQ(tablesBefore + 1, tables.buildCount()) << "the render traces the table once, for its plan and its kernels";
    const std::size_t built = cache->buildCount();
    EXPECT_GT(built, before);

    RenderedPlane warm;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &warm));
    EXPECT_EQ(cache->buildCount(), built) << "the second render builds no kernel";
    EXPECT_EQ(0u, countDiffering(cold.pixels, warm.pixels));

    // A table traced again is a new table, whose kernels are built afresh.
    tables.clear();
    RenderedPlane retraced;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &retraced));
    EXPECT_EQ(cache->buildCount(), 2 * built - before);
    EXPECT_EQ(0u, countDiffering(cold.pixels, retraced.pixels));
}

// A traced lens's kernel changes from one cell to the next. A point where four cells meet takes a
// blend of their kernels, each moved onto the same centre first: it spreads no wider than the
// widest of the four cells' own, which a blend of kernels each about its own centre would.
void
NativeZDefocusTest::checkCellsBlendWithoutDoubling(bool high)
{
    // 128 by 96 pixels, cells centred on (64, 48): 32 pixels wide they meet at (48, 32), 16
    // pixels wide at (56, 40). The point at the meeting, and four cell centres away from it at
    // either size.
    setFormat(128, 96);
    const RectI window(0, 0, 128, 96);
    const int h = high ? 8 : 16;
    const int pointsXY[5][2] = { { 64 - h, 48 - h }, { 32, 16 }, { 96, 16 }, { 32, 80 }, { 96, 80 } };
    // Points of no alpha add their colour and leave the depth 0.5 m throughout: about 10 pixels across.
    NodePtr points = makeConstant(window, { 0., 0., 0., 0.5 });
    for (const auto& p : pointsXY) {
        points = makeBoxOver(points, RectI(p[0], p[1], p[0] + 1, p[1] + 1), { 1., 1., 1., 0. });
    }
    ASSERT_TRUE(bool(points));
    NodePtr zdefocus = makeZDefocus(points, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, high));

    RenderedPlane traced;
    ASSERT_TRUE(renderRGBA(zdefocus, window, &traced));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();

    // The radius of gyration of the green light within 9 pixels of (x, y).
    const auto spread = [&](int x, int y) {
        double sum = 0., sx = 0., sy = 0., sxx = 0.;
        for (int dy = -9; dy <= 9; ++dy) {
            for (int dx = -9; dx <= 9; ++dx) {
                const double v = pixelAt(traced, x + dx, y + dy, 1);
                EXPECT_TRUE(std::isfinite(v));
                sum += v;
                sx += v * dx;
                sy += v * dy;
                sxx += v * (dx * dx + dy * dy);
            }
        }
        EXPECT_GT(sum, 0.5) << "the point at " << x << ", " << y << " keeps its light";
        if (sum <= 0.) {
            return 0.;
        }
        sx /= sum;
        sy /= sum;

        return std::sqrt(std::max(0., sxx / sum - sx * sx - sy * sy));
    };

    double widest = 0.;
    for (int k = 1; k < 5; ++k) {
        widest = std::max(widest, spread(pointsXY[k][0], pointsXY[k][1]));
    }
    EXPECT_GT(widest, 1.5) << "the points are defocused";
    EXPECT_LE(spread(pointsXY[0][0], pointsXY[0][1]), widest + 0.3);
}

TEST_F(NativeZDefocusTest, TracedLensBlendsCellsWithoutDoubling)
{
    checkCellsBlendWithoutDoubling(false);
}

TEST_F(NativeZDefocusTest, TracedLensBlendsFineCellsWithoutDoubling)
{
    checkCellsBlendWithoutDoubling(true);
}

// Dense random light at one depth, through a traced lens, shows no seam along the lines where
// cells meet: the step in luminance across them is no larger than across the lines through cells'
// centres, give or take half.
void
NativeZDefocusTest::checkNoCellSeams(bool high,
                                     const char* lensFile)
{
    setFormat(128, 96);
    const RectI window(0, 0, 128, 96);
    NodePtr noise = createNode(QString::fromUtf8(PLUGINID_NATRON_NOISE), PLUGIN_MAJOR_NATRON_NOISE);
    ASSERT_TRUE(bool(noise));
    ASSERT_TRUE(setKnobValues(noise, kNoiseParamType, { (double)NoiseCore::kNoiseTypeWhite }));
    ASSERT_TRUE(setKnobValues(noise, kNoiseParamSize, { 1., 1. }));
    // Light from 0 to 4 at 0.3 m throughout: about 16 pixels across.
    ASSERT_TRUE(setKnobValues(noise, kNoiseParamColor0, { 0., 0., 0., 0.3 }));
    ASSERT_TRUE(setKnobValues(noise, kNoiseParamColor1, { 4., 4., 4., 0.3 }));
    NodePtr zdefocus = makeZDefocus(noise, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, high));
    if (lensFile) {
        ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("fromFile")));
        ASSERT_TRUE(setKnobValue(zdefocus, "lensFile", std::string(lensFile)));
        ASSERT_TRUE(setKnobValue(zdefocus, kTracedLensParamAnamorphicPlate, std::string(kTracedLensParamAnamorphicPlateSqueezed)));
    }

    RenderedPlane traced;
    ASSERT_TRUE(renderRGBA(zdefocus, window, &traced));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    const auto luminance = [&](int x, int y) {
        return 0.2126 * pixelAt(traced, x, y, 0) + 0.7152 * pixelAt(traced, x, y, 1) + 0.0722 * pixelAt(traced, x, y, 2);
    };
    // The mean step in luminance from column x - 1 to x, or from row y - 1 to y, away from the
    // format's edges.
    const int margin = 12;
    const auto columnStep = [&](int x) {
        double sum = 0.;
        for (int y = margin; y < 96 - margin; ++y) {
            sum += std::fabs(luminance(x, y) - luminance(x - 1, y));
        }

        return sum / (96 - 2 * margin);
    };
    const auto rowStep = [&](int y) {
        double sum = 0.;
        for (int x = margin; x < 128 - margin; ++x) {
            sum += std::fabs(luminance(x, y) - luminance(x, y - 1));
        }

        return sum / (128 - 2 * margin);
    };

    // Cells start at the columns and rows that are half a cell from the format's centre, (64, 48),
    // by whole cells; their centres are at the centre, by whole cells.
    const int cell = high ? 16 : 32;
    double seams = 0.;
    double centres = 0.;
    int nSeams = 0;
    int nCentres = 0;
    for (int x = 64 % cell; x < 128; x += cell) {
        if ((x >= margin) && (x < 128 - margin)) {
            centres += columnStep(x);
            ++nCentres;
        }
    }
    for (int x = (64 - cell / 2) % cell; x < 128; x += cell) {
        if ((x >= margin) && (x < 128 - margin)) {
            seams += columnStep(x);
            ++nSeams;
        }
    }
    for (int y = 48 % cell; y < 96; y += cell) {
        if ((y >= margin) && (y < 96 - margin)) {
            centres += rowStep(y);
            ++nCentres;
        }
    }
    for (int y = (48 - cell / 2) % cell; y < 96; y += cell) {
        if ((y >= margin) && (y < 96 - margin)) {
            seams += rowStep(y);
            ++nSeams;
        }
    }
    ASSERT_GT(nSeams, 0);
    ASSERT_GT(nCentres, 0);
    seams /= nSeams;
    centres /= nCentres;
    ASSERT_GT(centres, 0.);
    EXPECT_LE(seams / centres, 1.5) << "seams " << seams << ", centres " << centres;
}

TEST_F(NativeZDefocusTest, TracedLensShowsNoCellSeams)
{
    checkNoCellSeams(false);
}

TEST_F(NativeZDefocusTest, TracedLensShowsNoFineCellSeams)
{
    checkNoCellSeams(true);
}

TEST_F(NativeZDefocusTest, AnamorphicLensShowsNoCellSeams)
{
    checkNoCellSeams(false, NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx");
}

// Lens Quality sets the traced lens's cell: 32 pixels at Draft, 16 at High, and the procedural
// lens's stays 32.
TEST_F(NativeZDefocusTest, TracedLensCellFollowsLensQuality)
{
    NodePtr source = makeConstant(RectI(0, 0, 64, 64), { 0., 0., 0., 1. });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ(kLensCellSize, effect->getParams(kTime, ViewIdx(0)).lens.cellSize);

    ASSERT_TRUE(setTracedDoubleGauss(zdefocus, false));
    EXPECT_TRUE(effect->getParams(kTime, ViewIdx(0)).lens.perCell);
    EXPECT_EQ(kLensCellSize, effect->getParams(kTime, ViewIdx(0)).lens.cellSize);
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(kZDefocusParamLensQualityHigh)));
    EXPECT_EQ(kLensFineCellSize, effect->getParams(kTime, ViewIdx(0)).lens.cellSize);
    EXPECT_EQ(16., kLensFineCellSize);
}

// A traced slice's cells grow with its blur: a narrow slice keeps the lens's cell, a wide one gets
// a coarser grid, the same at any render scale; no other lens's cells grow.
TEST(NativeZDefocusCells, TracedSliceCellsGrowOnlyForWideBlur)
{
    ZDefocusParams params;
    params.lens.perCell = true;
    params.lens.cellSize = kLensCellSize;
    PassContext context;
    context.scale = RenderScale::fromMipmapLevel(0);
    context.pixelAspectRatio = 1.;
    ZDefocusSlice narrow;
    narrow.radiusX = 8.;
    narrow.radiusY = 8.;
    ZDefocusSlice wide;
    wide.radiusX = 128.;
    wide.radiusY = 128.;

    EXPECT_EQ(kLensCellSize, ZDefocus::sliceCellSize(params, context, wide)) << "a lens that is not traced keeps its cell";

    params.traced.enabled = true;
    EXPECT_EQ(kLensCellSize, ZDefocus::sliceCellSize(params, context, narrow));
    EXPECT_EQ(lensCellSizeFor(kLensCellSize, 128.), ZDefocus::sliceCellSize(params, context, wide));
    EXPECT_LT(kLensCellSize, ZDefocus::sliceCellSize(params, context, wide));

    // An anamorphic slice's cells follow its wider radius.
    ZDefocusSlice tall;
    tall.radiusX = 8.;
    tall.radiusY = 128.;
    EXPECT_EQ(ZDefocus::sliceCellSize(params, context, wide), ZDefocus::sliceCellSize(params, context, tall));

    // At half scale the same blur has half the radii, and the cells, in full-resolution pixels, stay.
    PassContext half = context;
    half.scale = RenderScale::fromMipmapLevel(1);
    ZDefocusSlice halfWide;
    halfWide.radiusX = 64.;
    halfWide.radiusY = 64.;
    EXPECT_EQ(ZDefocus::sliceCellSize(params, context, wide), ZDefocus::sliceCellSize(params, half, halfWide));

    params.lens.cellSize = kLensFineCellSize;
    EXPECT_EQ(kLensFineCellSize, ZDefocus::sliceCellSize(params, context, narrow));
    EXPECT_EQ(lensCellSizeFor(kLensFineCellSize, 128.), ZDefocus::sliceCellSize(params, context, wide));
}

// Tiles asking for one traced kernel at once build it once, and all get that build.
TEST(BokehRunCacheTraced, ConcurrentRequestsBuildEachKernelOnce)
{
    BokehRunCache cache;
    BokehRunCache::TracedKey key;
    key.table = 1;
    key.u = -0.5;
    key.rho = 0.9;
    key.traced.radiusAtInfinityX = 6.;
    key.traced.radiusAtInfinityY = 6.;
    std::atomic<int> calls(0);
    const auto build = [&calls]() {
        ++calls;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        BokehRun run;
        run.length = 1;
        run.weight = 1.f;

        return std::vector<BokehRun>(1, run);
    };

    const int count = 8;
    std::vector<BokehRunCache::Runs> got(count);
    std::vector<std::thread> tiles;
    for (int t = 0; t < count; ++t) {
        tiles.emplace_back([&, t] {
            got[t] = cache.tracedRuns(BokehShapeParams(), 3., 3., key, build);
        });
    }
    for (std::thread& t : tiles) {
        t.join();
    }
    EXPECT_EQ(1, calls.load());
    EXPECT_EQ(1u, cache.buildCount());
    for (const BokehRunCache::Runs& runs : got) {
        EXPECT_TRUE(bool(runs));
        EXPECT_EQ(got[0], runs);
    }

    // Any field of the key tells kernels apart, the table's serial among them.
    BokehRunCache::TracedKey other = key;
    other.table = 2;
    EXPECT_NE(cache.tracedRuns(BokehShapeParams(), 3., 3., other, build), got[0]);
    other = key;
    other.traced.maxHaloX = 4;
    EXPECT_NE(cache.tracedRuns(BokehShapeParams(), 3., 3., other, build), got[0]);
    EXPECT_NE(cache.runs(BokehShapeParams(), 3., 3.), got[0]);
    EXPECT_EQ(cache.tracedRuns(BokehShapeParams(), 3., 3., key, build), got[0]);
    EXPECT_EQ(3, calls.load());
}

// A build that throws leaves nothing behind, so that the next request builds again.
TEST(BokehRunCacheTraced, AFailedBuildIsNotKept)
{
    BokehRunCache cache;
    BokehRunCache::TracedKey key;
    bool threw = false;
    try {
        (void)cache.tracedRuns(BokehShapeParams(), 3., 3., key, []() -> std::vector<BokehRun> {
            throw std::bad_alloc();
        });
    } catch (const std::bad_alloc&) {
        threw = true;
    }
    EXPECT_TRUE(threw);
    const BokehRunCache::Runs runs = cache.tracedRuns(BokehShapeParams(), 3., 3., key, []() {
        return std::vector<BokehRun>();
    });
    EXPECT_TRUE(bool(runs));
    EXPECT_EQ(1u, cache.buildCount());
}

// A request waiting on another's build of its kernel returns null once cancelled, while the build
// goes on and still lands in the cache for the next request.
TEST(BokehRunCacheTraced, AWaitingRequestReturnsWhenCancelled)
{
    struct Shared {
        BokehRunCache cache;
        BokehRunCache::TracedKey key;
        std::atomic<bool> building { false };
        std::atomic<bool> release { false };
        std::atomic<bool> builderDone { false };
        std::atomic<bool> waiterDone { false };
        BokehRunCache::Runs built, waited;
    };
    const std::shared_ptr<Shared> sh = std::make_shared<Shared>();
    sh->key.table = 3;

    // Detached, holding the shared state, so that a hang fails the test instead of blocking it.
    std::thread([sh] {
        sh->built = sh->cache.tracedRuns(BokehShapeParams(), 3., 3., sh->key, [sh]() {
            sh->building = true;
            while (!sh->release.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }

            return std::vector<BokehRun>(1, BokehRun());
        });
        sh->builderDone = true;
    }).detach();
    const auto until = [](const std::function<bool()>& done) {
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!done() && (std::chrono::steady_clock::now() < deadline)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        return done();
    };
    Shared* const raw = sh.get();
    const bool building = until([raw] { return raw->building.load(); });
    if (building) {
        std::thread([sh] {
            const auto rebuild = []() -> std::vector<BokehRun> {
                ADD_FAILURE() << "a second build of a kernel already building";

                return std::vector<BokehRun>();
            };
            sh->waited = sh->cache.tracedRuns(BokehShapeParams(), 3., 3., sh->key, rebuild, [] { return true; });
            sh->waiterDone = true;
        }).detach();
    }
    const bool returned = building && until([raw] { return raw->waiterDone.load(); });
    sh->release = true;
    ASSERT_TRUE(building);
    EXPECT_TRUE(returned) << "the cancelled request still waits on the build";
    ASSERT_TRUE(until([raw] { return raw->builderDone.load(); }));
    EXPECT_FALSE(bool(sh->waited));
    ASSERT_TRUE(bool(sh->built));
    EXPECT_EQ(sh->cache.tracedRuns(BokehShapeParams(), 3., 3., sh->key, []() { return std::vector<BokehRun>(); }), sh->built);
    EXPECT_EQ(1u, sh->cache.buildCount());
}

// A lens file that does not parse is a node error, and the image passes through unchanged.
TEST_F(NativeZDefocusTest, BadLensFileIsIdentityWithError)
{
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    setParitySourceExtraLayer(source, true);
    NodePtr zdefocus = makeZDefocus(source, std::string(kParitySourceExtraLayerID) + ".R", 0.5, 12.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("fromFile")));
    ASSERT_TRUE(setKnobValue(zdefocus, "lensFile", std::string(NATRON_TESTS_FIXTURES_DIR "/optics/bad-curvature.zmx")));

    RenderedPlane expected, actual;
    ASSERT_TRUE(renderRGBA(source, kWindow, &expected));
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &actual));
    EXPECT_EQ(0u, countDiffering(expected.pixels, actual.pixels));
    const QString message = persistentMessage(zdefocus);
    EXPECT_TRUE(message.contains(QString::fromUtf8("bad-curvature.zmx"))) << message.toStdString();

    // The procedural lens takes the error back and defocuses again.
    ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string(kZDefocusParamLensModelProcedural)));
    RenderedPlane procedural;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &procedural));
    EXPECT_LT(0u, countDiffering(expected.pixels, procedural.pixels));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
}

// Regression fixtures: the parity source defocused by its extra layer's red as inverse distance,
// in each mode, output and lens aberration, the Image kernel being another parity source.
TEST_F(NativeZDefocusTest, Golden)
{
    GoldenNodeSpec spec;
    spec.name = "ZDefocus";
    spec.pluginID = PLUGINID_NATRON_ZDEFOCUS;
    spec.major = PLUGIN_MAJOR_NATRON_ZDEFOCUS;
    spec.maskInput = "Mask";
    spec.extraInputs.push_back("Kernel");

    const std::function<bool(const GoldenGraph&)> depth = [](const GoldenGraph& g) {
        setParitySourceExtraLayer(g.source, true);

        return setDepthChannel(g.node, std::string(kParitySourceExtraLayerID) + ".R") && setKnobValues(g.node, kZDefocusParamFocalPlane, { 0.5 })
            && setKnobValues(g.node, kZDefocusParamSize, { 9. }) && setKnobValues(g.node, kZDefocusParamMaxSize, { 16. });
    };
    std::vector<GoldenVariant> v;
    v.push_back(goldenVariant("manual", false, depth));
    v.push_back(goldenVariant("lens", false, [depth](const GoldenGraph& g) {
        // 200 mm at f/4 focused at 2 m.
        return depth(g) && setKnobValue(g.node, kZDefocusParamMode, std::string(kZDefocusParamModeLens))
            && setKnobValues(g.node, kZDefocusParamFocalLength, { 200. }) && setKnobValues(g.node, kZDefocusParamFStop, { 4. });
    }));
    v.push_back(goldenVariant("bladesBoost", false, [depth](const GoldenGraph& g) {
        return depth(g) && setKnobValue(g.node, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeBlades))
            && setKnobValues(g.node, kZDefocusParamBlades, { 5. }) && setKnobValues(g.node, kZDefocusParamRotation, { 30. })
            && setKnobValues(g.node, kZDefocusParamAspectRatio, { 1.4 }) && setKnobValues(g.node, kZDefocusParamLayers, { 6. })
            && setKnobValues(g.node, kZDefocusParamHighlightThreshold, { 0.5 }) && setKnobValues(g.node, kZDefocusParamHighlightGain, { 6. });
    }));
    v.push_back(goldenVariant("image", false, [depth](const GoldenGraph& g) {
        return depth(g) && setKnobValue(g.node, kZDefocusParamKernelType, std::string(kZDefocusParamKernelTypeImage));
    }));
    v.push_back(goldenVariant("focalPlane", false, [depth](const GoldenGraph& g) {
        return depth(g) && setKnobValues(g.node, kZDefocusParamDepthOfField, { 0.2 })
            && setKnobValue(g.node, kZDefocusParamOutput, std::string(kZDefocusParamOutputFocalPlane));
    }));
    v.push_back(goldenVariant("catEye", false, [depth](const GoldenGraph& g) {
        return depth(g) && setKnobValues(g.node, kBokehParamCatEye, { 1. });
    }));
    v.push_back(goldenVariant("swirl", false, [depth](const GoldenGraph& g) {
        return depth(g) && setKnobValues(g.node, kBokehParamCatEye, { 0.6 })
            && setKnobValue(g.node, kBokehParamCatEyeOrientation, std::string(kBokehParamCatEyeOrientationTangential));
    }));
    v.push_back(goldenVariant("chromaticAnamorphic", false, [depth](const GoldenGraph& g) {
        return depth(g) && setKnobValues(g.node, kBokehParamChromaticAberration, { 0.5 }) && setKnobValues(g.node, kZDefocusParamAspectRatio, { 0.5 });
    }));
    v.push_back(goldenVariant("lensTextured", false, [depth](const GoldenGraph& g) {
        return depth(g) && setKnobValues(g.node, kBokehParamCatEye, { 0.8 }) && setKnobValues(g.node, kBokehParamChromaticAberration, { 0.3 })
            && setKnobValues(g.node, kBokehParamSphericalAberration, { 0.5 }) && setKnobValues(g.node, kZDefocusParamHighlightThreshold, { 1. })
            && setKnobValues(g.node, kZDefocusParamHighlightGain, { 4. });
    }));
    v.push_back(goldenVariant("maskmix", true, [depth](const GoldenGraph& g) {
        return depth(g) && setKnobValues(g.node, kOfxMixParamName, { 0.5 }) && setKnobValues(g.node, kOfxMaskInvertParamName, { 1. });
    }));
    runGoldenCases(getApp(), spec, v);
}

// Regression fixtures for traced lenses, on the parity source with its extra layer's red as
// inverse distance, through the 50 mm Double-Gauss, the 100 mm Petzval traced per channel and the
// Double-Gauss with every image stage at 1. Only the colour output at render scale 1 is kept, plus
// the Double-Gauss at 0.5, since each case's planes go to the fixtures as they are.
TEST_F(NativeZDefocusTest, GoldenTracedLens)
{
    GpuPlacementOffGuard cpuOnly;

    struct TracedCase {
        std::string name;
        std::string lens;
        // Inverse distance, so 2 is 0.5 m away and every depth of the source lies behind it.
        double focalPlane;
        bool colour;
        bool stages;
        bool halfScale;
    };
    const TracedCase cases[] = {
        { "dgauss50", "Classic Designs/dgauss50", 2., false, false, true },
        // At 1.4 m the source's depths lie on both sides of the focus, many of them near it, where
        // the corner's wide-open bokeh needs the traced spot meshes.
        { "dgauss50NearFocus", "Classic Designs/dgauss50", 0.7, false, false, false },
        { "petzval100Colour", "Classic Designs/petzval100", 2., true, false, false },
        { "dgauss50Stages", "Classic Designs/dgauss50", 2., false, true, false },
    };

    for (const TracedCase& c : cases) {
        SCOPED_TRACE(c.name);
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kGoldenWidth, kGoldenHeight, "nativeGolden64x48", 1.));

        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
        ASSERT_TRUE(bool(source));
        setParitySourceNoise(source, true);
        setParitySourceOrigin(source, 0, 0);
        setParitySourceExtraLayer(source, true);
        NodePtr zdefocus = makeZDefocus(source, std::string(kParitySourceExtraLayerID) + ".R", c.focalPlane, 0., true);
        ASSERT_TRUE(bool(zdefocus));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 16. }));
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { c.lens.find("petzval100") != std::string::npos ? 100. : 50. }));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 2. }));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 32. }));
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(kZDefocusParamLensQualityDraft)));
        ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("database")));
        ASSERT_TRUE(setKnobValue(zdefocus, "lens", c.lens));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLensColour, { c.colour ? 1. : 0. }));
        if (c.stages) {
            ASSERT_TRUE(setKnobValues(zdefocus, kTracedLensParamDistortion, { 1. }));
            ASSERT_TRUE(setKnobValues(zdefocus, kTracedLensParamBreathing, { 1., 1. }));
            ASSERT_TRUE(setKnobValues(zdefocus, kTracedLensParamLateralCA, { 1. }));
            ASSERT_TRUE(setKnobValues(zdefocus, kTracedLensParamVignetting, { 1. }));
            ASSERT_TRUE(setKnobValues(zdefocus, kTracedLensParamVignettingSpread, { 1. }));
        }

        checkGolden(zdefocus, "ZDefocus", "ZDefocus_traced_" + c.name + "_rgba_s1", 0);
        EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
        if (c.halfScale) {
            checkGolden(zdefocus, "ZDefocus", "ZDefocus_traced_" + c.name + "_rgba_s05", 1);
        }
    }
}

// The Double-Gauss case of GoldenTracedLens with every traced kernel gathered by FFT.
TEST_F(NativeZDefocusTest, GoldenTracedLensFft)
{
    GpuPlacementOffGuard cpuOnly;
    FftModeGuard byFft(ZDefocusFftMode::Always);

    ProjectPtr project = getApp()->getProject();
    project->reset(false, true);
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(Format(0, 0, kGoldenWidth, kGoldenHeight, "nativeGolden64x48", 1.));

    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceNoise(source, true);
    setParitySourceOrigin(source, 0, 0);
    setParitySourceExtraLayer(source, true);
    NodePtr zdefocus = makeZDefocus(source, std::string(kParitySourceExtraLayerID) + ".R", 2., 0., true);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 16. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 2. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 32. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(kZDefocusParamLensQualityDraft)));
    ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("database")));
    ASSERT_TRUE(setKnobValue(zdefocus, "lens", std::string("Classic Designs/dgauss50")));

    checkGolden(zdefocus, "ZDefocus", "ZDefocus_traced_dgauss50Fft_rgba_s1", 0);
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    EXPECT_GT(ZDefocus::lastFftStats().cells, 0u) << "the render gathered nothing by FFT";
}

/**
 * Opt-in with NATRON_ZDEFOCUS_4K=1: a 4K CPU render through the Wide-angle 22 mm at f/2 on a 24 mm
 * film back, Max Size 256, whose largest kernels gather by FFT, stops soon after an abort that
 * comes once it has gathered a cell; and a clean render of part of it holds no more FFT scratch
 * than one block set per thread.
 **/
TEST_F(NativeZDefocusTest, FourKWide22FftAbortsFastWithBoundedScratch)
{
    if (!fourKRequested()) {
        std::cout << "skipped: set NATRON_ZDEFOCUS_4K=1 to run the 4K cases\n";

        return;
    }
    GpuPlacementOffGuard cpuOnly;
    FftModeGuard automatic(ZDefocusFftMode::Auto);
    const int kWidth = 3840;
    const int kHeight = 2160;
    setFormat(kWidth, kHeight);
    const RectI frame(0, 0, kWidth, kHeight);
    // Depth in metres in red, focused at 1 m: a card at 0.1 m whose circle is past Max Size,
    // small squares at other depths, and a background at 8 m.
    NodePtr depth = makeConstant(frame, { 8., 8., 8., 1. });
    depth = makeBoxOver(depth, RectI(900, 500, 2400, 1500), { 0.1, 0.1, 0.1, 1. });
    depth = makeBoxOver(depth, RectI(300, 300, 324, 324), { 30., 30., 30., 1. });
    depth = makeBoxOver(depth, RectI(3200, 1700, 3224, 1724), { 0.3, 0.3, 0.3, 1. });
    depth = makeBoxOver(depth, RectI(2600, 200, 2624, 224), { 2., 2., 2., 1. });
    ASSERT_TRUE(bool(depth));
    NodePtr zdefocus = makeZDefocus(depth, std::string(kNatronColorViewRGBA) + ".R", 1., 0., true);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamSceneUnit, std::string(kZDefocusParamSceneUnitMetres)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamLensQuality, std::string(kZDefocusParamLensQualityDraft)));
    ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("database")));
    ASSERT_TRUE(setKnobValue(zdefocus, "lens", std::string("Classic Designs/wide22")));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 22. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 2. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFilmBackWidth, { 24. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 256. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 8. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));

    const std::uint64_t before = ZDefocus::fftCellsGathered();
    const AbortedCpuRender aborted = renderAbortedWhen(zdefocus, frame, [before]() {
        return ZDefocus::fftCellsGathered() > before;
    });
    ASSERT_TRUE(aborted.error.empty()) << aborted.error;
    ASSERT_TRUE(aborted.fired) << "the render gathered no cell by FFT before it ended";
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, aborted.code);
    EXPECT_LT(aborted.abortToEndMs, 2000.);

    // The card's corner, where its widest kernels meet the background's.
    RenderedPlane part;
    ASSERT_TRUE(renderRGBA(zdefocus, RectI(2272, 1372, 2528, 1628), &part));
    const ZDefocusFftStats stats = ZDefocus::lastFftStats();
    EXPECT_GT(stats.cells, 0u);
    EXPECT_GT(stats.scratches, 0u);
    EXPECT_LE(stats.scratches, (std::size_t)std::max(1, appPTR->getStableNCPUsForEffect()));
    EXPECT_GT(stats.blockBytes, 0u);
    EXPECT_LE(stats.bytes, stats.scratches * stats.blockBytes);
    std::cout << "FFT scratch " << stats.bytes << " bytes in " << stats.scratches << " scratches, one block set " << stats.blockBytes << " bytes, abort to end " << aborted.abortToEndMs << " ms\n";
}

// Each creative term through the 50 mm Double-Gauss at Draft quality, on a 3 x 3 grid of point
// highlights over a depth ramp from 5 m at the bottom to 40 m at the top, focused at 10 m, so the
// rows run from in front of the focus to behind it and each term shows its flip across it.
TEST_F(NativeZDefocusCreativeTest, GoldenCreativeTerms)
{
    GpuPlacementOffGuard cpuOnly;

    struct CreativeCase {
        std::string name;
        std::vector<std::pair<std::string, std::vector<double>>> knobs;
    };
    const CreativeCase cases[] = {
        { "impressionPositive", { { kLensCreativeImpression, { 0.04 } } } },
        { "impressionNegative", { { kLensCreativeImpression, { -0.04 } }, { kLensCreativeImpressionPower, { 3. } } } },
        { "coma", { { kLensCreativeComa, { 0.04 } } } },
        { "astigmatism", { { kLensCreativeAstigmatism, { 0.05 } } } },
        { "zonalRipple", { { kLensCreativeZonalRipple, { 0.02 } }, { kLensCreativeRippleRings, { 4. } } } },
        { "lobes", { { kLensCreativeLobes, { 0.05 } }, { kLensCreativeLobeCount, { 3. } }, { kLensCreativeLobePower, { 3. } } } },
    };

    for (const CreativeCase& c : cases) {
        SCOPED_TRACE(c.name);
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kGoldenWidth, kGoldenHeight, "nativeGolden64x48", 1.));

        NodePtr grid = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
        ASSERT_TRUE(bool(grid));
        ASSERT_TRUE(setKnobValues(grid, kRampParamPoint0, { 0., 0. }));
        ASSERT_TRUE(setKnobValues(grid, kRampParamPoint1, { 0., (double)kGoldenHeight }));
        ASSERT_TRUE(setKnobValues(grid, kRampParamColor0, { 0., 0., 0., 5. }));
        ASSERT_TRUE(setKnobValues(grid, kRampParamColor1, { 0., 0., 0., 40. }));
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                const int x = 8 + column * 24;
                const int y = 6 + row * 18;
                NodePtr point = makeConstant(RectI(x, y, x + 2, y + 2), { 4., 4., 4., 0. });
                setBlackOutside(point, true);
                NodePtr plus = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
                ASSERT_TRUE(bool(point) && bool(plus));
                ASSERT_TRUE(setKnobValue(plus, kNativeMergeParamOperation, std::string("plus")));
                connectNodes(grid, plus, 0, true);
                connectNodes(point, plus, 1, true);
                grid = plus;
            }
        }

        NodePtr zdefocus = makeZDefocus(grid, std::string(kNatronColorViewRGBA) + ".A", 10., 0., true);
        ASSERT_TRUE(bool(zdefocus));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 16. }));
        ASSERT_TRUE(setTracedDoubleGauss(zdefocus));
        for (const std::pair<std::string, std::vector<double>>& knob : c.knobs) {
            ASSERT_TRUE(setKnobValues(zdefocus, knob.first, knob.second)) << knob.first;
        }

        checkGolden(zdefocus, "ZDefocus", "ZDefocus_creative_" + c.name + "_rgba_s1", 0);
        EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    }
}

// The aperture map and the front filter through the 50 mm Double-Gauss at Draft quality, on the grid
// of point highlights of GoldenCreativeTerms: an RGB map, a dirt image on the front element, the
// built-in Round Filter and Square Mattebox, and Pupil Phase with a ramp.
TEST_F(NativeZDefocusTest, GoldenApertureAndFrontFilter)
{
    GpuPlacementOffGuard cpuOnly;

    enum class Setup { ApertureMap,
                       DirtFilter,
                       Round,
                       Square,
                       PupilPhaseRamp };
    struct Case {
        std::string name;
        Setup setup;
    };
    const Case cases[] = {
        { "rgbApertureMap", Setup::ApertureMap },
        { "dirtFilter", Setup::DirtFilter },
        { "roundFilter", Setup::Round },
        { "squareMattebox", Setup::Square },
        { "pupilPhaseRamp", Setup::PupilPhaseRamp },
    };

    for (const Case& c : cases) {
        SCOPED_TRACE(c.name);
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kGoldenWidth, kGoldenHeight, "nativeGolden64x48", 1.));

        NodePtr grid = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
        ASSERT_TRUE(bool(grid));
        ASSERT_TRUE(setKnobValues(grid, kRampParamPoint0, { 0., 0. }));
        ASSERT_TRUE(setKnobValues(grid, kRampParamPoint1, { 0., (double)kGoldenHeight }));
        ASSERT_TRUE(setKnobValues(grid, kRampParamColor0, { 0., 0., 0., 5. }));
        ASSERT_TRUE(setKnobValues(grid, kRampParamColor1, { 0., 0., 0., 40. }));
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                const int x = 8 + column * 24;
                const int y = 6 + row * 18;
                NodePtr point = makeConstant(RectI(x, y, x + 2, y + 2), { 4., 4., 4., 0. });
                setBlackOutside(point, true);
                NodePtr plus = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
                ASSERT_TRUE(bool(point) && bool(plus));
                ASSERT_TRUE(setKnobValue(plus, kNativeMergeParamOperation, std::string("plus")));
                connectNodes(grid, plus, 0, true);
                connectNodes(point, plus, 1, true);
                grid = plus;
            }
        }

        NodePtr zdefocus = makeZDefocus(grid, std::string(kNatronColorViewRGBA) + ".A", 10., 0., true);
        ASSERT_TRUE(bool(zdefocus));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 16. }));
        ASSERT_TRUE(setTracedDoubleGauss(zdefocus));

        switch (c.setup) {
        case Setup::ApertureMap: {
            // Red on the left, blue on the right and a green square in the middle.
            NodePtr map = makeConstant(RectI(0, 0, 32, 32), { 1., 0.2, 0.2, 1. });
            map = makeBoxOver(map, RectI(16, 0, 32, 32), { 0.2, 0.2, 1., 1. });
            map = makeBoxOver(map, RectI(10, 10, 22, 22), { 0.2, 1., 0.2, 1. });
            ASSERT_TRUE(bool(map));
            connectNodes(map, zdefocus, kZDefocusInputAperture, true);
            break;
        }
        case Setup::DirtFilter: {
            // Clear glass with a few smudges of different density and size.
            NodePtr dirt = makeConstant(RectI(0, 0, 48, 48), { 1., 1., 1., 1. });
            const struct {
                int x, y, size;
                double value;
            } blobs[] = { { 6, 8, 9, 0.3 }, { 30, 12, 7, 0.5 }, { 18, 28, 10, 0.2 }, { 36, 34, 6, 0.6 }, { 8, 38, 5, 0.4 } };
            for (const auto& blob : blobs) {
                dirt = makeBoxOver(dirt, RectI(blob.x, blob.y, blob.x + blob.size, blob.y + blob.size), { blob.value, blob.value, blob.value, 1. });
            }
            ASSERT_TRUE(bool(dirt));
            ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterShape, std::string("image")));
            connectNodes(dirt, zdefocus, kZDefocusInputFrontFilter, true);
            break;
        }
        case Setup::Round:
            ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterShape, std::string("round")));
            ASSERT_TRUE(setKnobValues(zdefocus, kFrontFilterSize, { 0.5 }));
            ASSERT_TRUE(setKnobValues(zdefocus, kFrontFilterParallax, { 1. }));
            break;
        case Setup::Square:
            ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterShape, std::string("square")));
            ASSERT_TRUE(setKnobValues(zdefocus, kFrontFilterSize, { 0.5 }));
            ASSERT_TRUE(setKnobValues(zdefocus, kFrontFilterParallax, { 1. }));
            break;
        case Setup::PupilPhaseRamp: {
            NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
            ASSERT_TRUE(bool(ramp));
            ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint0, { 0., 0. }));
            ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint1, { (double)kGoldenWidth, 0. }));
            ASSERT_TRUE(setKnobValues(ramp, kRampParamColor0, { 0., 0., 0., 1. }));
            ASSERT_TRUE(setKnobValues(ramp, kRampParamColor1, { 1., 1., 1., 1. }));
            ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterShape, std::string("image")));
            ASSERT_TRUE(setKnobValue(zdefocus, kFrontFilterMode, std::string("pupilPhase")));
            ASSERT_TRUE(setKnobValues(zdefocus, kFrontFilterPhaseStrength, { 1. }));
            connectNodes(ramp, zdefocus, kZDefocusInputFrontFilter, true);
            break;
        }
        }

        checkGolden(zdefocus, "ZDefocus", "ZDefocus_apertureFilter_" + c.name + "_rgba_s1", 0);
        EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    }
}

// The 2x anamorphic fixture lens on a 3 x 3 grid of points at one depth, on a desqueezed plate,
// so each point's bokeh shows the 2D field table.
TEST_F(NativeZDefocusTest, GoldenAnamorphicLens)
{
    GpuPlacementOffGuard cpuOnly;

    ProjectPtr project = getApp()->getProject();
    project->reset(false, true);
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(Format(0, 0, kGoldenWidth, kGoldenHeight, "nativeGolden64x48", 1.));

    NodePtr grid = makeConstant(RectI(0, 0, kGoldenWidth, kGoldenHeight), { 0., 0., 0., 0.3 });
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            const int x = 8 + column * 24;
            const int y = 6 + row * 18;
            NodePtr point = makeConstant(RectI(x, y, x + 2, y + 2), { 4., 4., 4., 0. });
            setBlackOutside(point, true);
            NodePtr plus = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
            ASSERT_TRUE(bool(point) && bool(plus));
            ASSERT_TRUE(setKnobValue(plus, kNativeMergeParamOperation, std::string("plus")));
            connectNodes(grid, plus, 0, true);
            connectNodes(point, plus, 1, true);
            grid = plus;
        }
    }

    NodePtr zdefocus = makeZDefocus(grid, std::string(kNatronColorViewRGBA) + ".A", 10., 0., true);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 16. }));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, "lensModel", std::string("fromFile")));
    ASSERT_TRUE(setKnobValue(zdefocus, "lensFile", std::string(NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx")));
    ASSERT_TRUE(setKnobValue(zdefocus, kTracedLensParamAnamorphicPlate, std::string(kTracedLensParamAnamorphicPlateDesqueezed)));

    checkGolden(zdefocus, "ZDefocus", "ZDefocus_anamorphic_desqueezed_rgba_s1", 0);
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
}

// Under Stretch bokeh far larger than the image read only the source and the window, the slice
// planes covering that much, and match the same bokeh under Black over a source whose edge is
// laid out explicitly past every pixel they reach.
TEST_F(NativeZDefocusTest, StretchFarPastTheImageMatchesTheLaidOutEdge)
{
    const int pad = 300;
    const RectI padded(kWindow.x1 - pad, kWindow.y1 - pad, kWindow.x2 + pad, kWindow.y2 + pad);
    // Half opaque and in focus at the left, opaque and in front of the focus at the right and
    // in the box, whose bokeh, of radius 250, stays inside the laid-out pad.
    const auto makeSource = [&](const RectI& left, const RectI& right) -> NodePtr {
        return makeBoxOver(makeBoxOver(makeConstant(left, { 0.2, 0.4, 0.6, 0.5 }), right, { 0.9, 0.1, 0.3, 1. }), RectI(20, 14, 44, 34), { 4., 2., 1., 1. });
    };
    NodePtr source = makeSource(kWindow, RectI(32, kWindow.y1, kWindow.x2, kWindow.y2));
    NodePtr laidOut = makeSource(padded, RectI(32, padded.y1, padded.x2, padded.y2));
    ASSERT_TRUE(bool(source) && bool(laidOut));
    RenderedPlane input;
    ASSERT_TRUE(renderRGBA(source, kWindow, &input));

    for (const char* type : { kZDefocusParamKernelTypeDisc, kZDefocusParamKernelTypeBlades }) {
        NodePtr stretched = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 0.5, 500.);
        NodePtr reference = makeZDefocus(laidOut, std::string(kNatronColorViewRGBA) + ".A", 0.5, 500.);
        ASSERT_TRUE(bool(stretched) && bool(reference));
        for (const NodePtr& node : { stretched, reference }) {
            ASSERT_TRUE(setKnobValues(node, kZDefocusParamMaxSize, { 1000. }));
            ASSERT_TRUE(setKnobValues(node, kZDefocusParamLayers, { 6. }));
            ASSERT_TRUE(setKnobValue(node, kZDefocusParamKernelType, std::string(type)));
        }
        ASSERT_TRUE(setKnobValue(stretched, kEdgeModeParam, std::string("stretch")));
        ASSERT_TRUE(setKnobValue(reference, kEdgeModeParam, std::string("black")));

        RenderedPlane whole, part, expected;
        const RectI tile(5, 30, 27, 48);
        ASSERT_TRUE(renderRGBA(stretched, kWindow, &whole)) << type;
        ASSERT_TRUE(renderRGBA(stretched, tile, &part)) << type;
        ASSERT_TRUE(renderRGBA(reference, kWindow, &expected)) << type;
        double change = 0.;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int x = kWindow.x1; x < kWindow.x2; ++x) {
                for (int c = 0; c < 4; ++c) {
                    const float v = pixelAt(whole, x, y, c);
                    ASSERT_TRUE(std::isfinite(v)) << type;
                    change = std::max(change, std::fabs((double)v - pixelAt(input, x, y, c)));
                    ASSERT_NEAR(pixelAt(expected, x, y, c), v, 1e-5 * std::max(1.f, std::fabs(v))) << type << " at (" << x << "," << y << "," << c << ")";
                    if (tile.contains(x, y)) {
                        ASSERT_NEAR(v, pixelAt(part, x, y, c), 1e-5 * std::max(1.f, std::fabs(v))) << type << " tile at (" << x << "," << y << "," << c << ")";
                    }
                }
            }
        }
        EXPECT_GT(change, 1e-2) << type << ": the bokeh changes the image";
    }
}

// Size Scale multiplies the lens's circle of confusion before Max Size caps it, so every depth's diameter,
// the slices' among them, is the scale times the unscaled one.
TEST_F(NativeZDefocusTest, SizeScaleMultipliesTheLensCircleOfConfusion)
{
    NodePtr source = makeConstant(kWindow, { 0., 0., 0., 1. });
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamDepthUnits, std::string(kZDefocusParamDepthUnitsDistance)));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeLens)));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFocalLength, { 50. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFStop, { 4. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 1000. }));
    const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    const double depths[5] = { 0.5, 2., 8., 20., 400. };
    const DepthOfField unscaled(effect->getParams(kTime, ViewIdx(0)).dof);
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamSizeScale, { 2. }));
    const DepthOfField doubled(effect->getParams(kTime, ViewIdx(0)).dof);
    for (double depth : depths) {
        EXPECT_NE(0., unscaled.coc(depth)) << "depth " << depth;
        EXPECT_DOUBLE_EQ(2. * unscaled.coc(depth), doubled.coc(depth)) << "depth " << depth;
    }

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamSizeScale, { 0. }));
    const DepthOfField none(effect->getParams(kTime, ViewIdx(0)).dof);
    for (double depth : depths) {
        EXPECT_EQ(0., none.coc(depth)) << "depth " << depth;
    }

    // Manual mode ignores it, and the knob is disabled there.
    KnobDoublePtr sizeScale = std::dynamic_pointer_cast<KnobDouble>(zdefocus->getKnobByName(kZDefocusParamSizeScale));
    ASSERT_TRUE(sizeScale != nullptr);
    EXPECT_TRUE(sizeScale->isEnabled(0));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamMode, std::string(kZDefocusParamModeManual)));
    EXPECT_FALSE(sizeScale->isEnabled(0));
}

// Lens Coverage multiplies the field radius a traced lens's kernels are read at, and the table bakes field
// radii up to the larger of 1 and the coverage.
TEST_F(NativeZDefocusTest, LensCoverageScalesTheFieldRadiusOfTheTracedKernels)
{
    Optics::Prescription lens;
    std::string error;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    ASSERT_FALSE(catalogue.glasses().empty()) << catalogueError;

    const auto buildTable = [&](double coverage) {
        LensTrace::LensTableParams p;
        p.focalLengthMm = 50.;
        p.fNumber = 2.;
        p.focusDistanceMm = 5000.;
        p.fieldRadiusMm = 20.;
        p.colour = false;
        p.quality = LensTrace::LensTableQuality::Draft;
        p.fieldCoverage = coverage;
        std::string buildError;
        std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTable::build(lens, catalogue, p, &buildError);
        EXPECT_TRUE(table != nullptr) << buildError;

        return table;
    };
    const std::shared_ptr<const LensTrace::LensTable> plain = buildTable(1.);
    const std::shared_ptr<const LensTrace::LensTable> narrow = buildTable(0.5);
    const std::shared_ptr<const LensTrace::LensTable> wide = buildTable(2.);
    ASSERT_TRUE(plain != nullptr);
    ASSERT_TRUE(narrow != nullptr);
    ASSERT_TRUE(wide != nullptr);
    EXPECT_DOUBLE_EQ(1., plain->rhoAxis().back());
    EXPECT_DOUBLE_EQ(1., narrow->rhoAxis().back());
    EXPECT_DOUBLE_EQ(2., wide->rhoAxis().back());

    const RectI format(0, 0, 400, 300);
    const TracedLensSettings settings {};
    const BokehShapeParams shape {};
    const auto aberration = [&](double coverage) {
        LensAberrationParams params;
        params.perCell = true;
        params.cellSize = kLensCellSize;
        params.coverage = coverage;

        return LensAberration(params, format, 1., 1., 1.);
    };
    const auto runsAt = [&](const std::shared_ptr<const LensTrace::LensTable>& table,
                            const LensAberration& cells,
                            int i,
                            int j) {
        BokehRunCache cache;
        const BokehRunCache::Runs runs = tracedKernelRuns(*table, settings, cells, shape, cache, -0.5, 8., 8., 16., 16., 40, 40, 1, i, j);
        EXPECT_TRUE(bool(runs));

        return runs ? *runs : std::vector<BokehRun>();
    };
    const auto same = [](const std::vector<BokehRun>& a,
                         const std::vector<BokehRun>& b,
                         double tolerance) {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t k = 0; k < a.size(); ++k) {
            if ((a[k].dy != b[k].dy) || (a[k].dx0 != b[k].dx0) || (a[k].length != b[k].length) || (std::fabs((double)a[k].weight - (double)b[k].weight) > tolerance)) {
                return false;
            }
        }

        return true;
    };

    // Coverage 0 reads the on-axis kernel everywhere.
    const std::vector<BokehRun> axis = runsAt(plain, aberration(0.), 0, 0);
    EXPECT_FALSE(axis.empty());
    EXPECT_TRUE(same(axis, runsAt(plain, aberration(0.), 6, 0), 0.));
    EXPECT_FALSE(same(axis, runsAt(plain, aberration(1.), 6, 0), 0.)) << "the corner's kernel differs from the axis's at coverage 1";

    // At coverage 1 the table's baked range is the same however low the coverage it was asked for.
    const std::vector<BokehRun> corner = runsAt(plain, aberration(1.), 6, 0);
    EXPECT_TRUE(same(corner, runsAt(narrow, aberration(1.), 6, 0), 0.));

    // Coverage 2 at half the field radius reads what coverage 1 does at the full one.
    EXPECT_TRUE(same(corner, runsAt(wide, aberration(2.), 3, 0), 1e-6));
}

TEST_F(NativeZDefocusTest, KernelPrecisionDefaultsToAccurateAndFastSetsTheTracedRounding)
{
    NodePtr source = makeConstant(kWindow, { 0., 0., 0., 1. });
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus));
    const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    EXPECT_FALSE(effect->getParams(kTime, ViewIdx(0)).traced.fastKernels);
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelPrecision, std::string(kZDefocusParamKernelPrecisionFast)));
    EXPECT_TRUE(effect->getParams(kTime, ViewIdx(0)).traced.fastKernels);
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelPrecision, std::string(kZDefocusParamKernelPrecisionAccurate)));
    EXPECT_FALSE(effect->getParams(kTime, ViewIdx(0)).traced.fastKernels);
}

// Kernel Precision is part of a traced kernel's cache key: switching it builds the kernels afresh,
// the two renders differ on an aberrated lens, and each is the same as it was when rendered again.
TEST_F(NativeZDefocusTest, KernelPrecisionChangesTheTracedKernelsAndTheirCacheKey)
{
    setFormat(128, 96);
    const RectI window(0, 0, 128, 96);
    NodePtr points = makeConstant(window, { 0., 0., 0., 0.5 });
    points = makeBoxOver(points, RectI(40, 30, 41, 31), { 1., 1., 1., 0. });
    points = makeBoxOver(points, RectI(100, 70, 101, 71), { 1., 1., 1., 0. });
    ASSERT_TRUE(bool(points));
    NodePtr zdefocus = makeZDefocus(points, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kLensCreativeComa, { 0.04 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kLensCreativeAstigmatism, { 0.05 }));
    const std::shared_ptr<BokehRunCache>& cache = BokehRunCache::shared();

    RenderedPlane accurate;
    ASSERT_TRUE(renderRGBA(zdefocus, window, &accurate));
    EXPECT_TRUE(persistentMessage(zdefocus).isEmpty()) << persistentMessage(zdefocus).toStdString();
    const std::size_t afterAccurate = cache->buildCount();

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelPrecision, std::string(kZDefocusParamKernelPrecisionFast)));
    RenderedPlane fast;
    ASSERT_TRUE(renderRGBA(zdefocus, window, &fast));
    EXPECT_GT(cache->buildCount(), afterAccurate) << "the kernels are rebuilt, not read from the other precision's";
    EXPECT_GT(countDiffering(accurate.pixels, fast.pixels), 0u);

    RenderedPlane fastAgain;
    ASSERT_TRUE(renderRGBA(zdefocus, window, &fastAgain));
    EXPECT_EQ(0u, countDiffering(fast.pixels, fastAgain.pixels));

    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelPrecision, std::string(kZDefocusParamKernelPrecisionAccurate)));
    RenderedPlane accurateAgain;
    ASSERT_TRUE(renderRGBA(zdefocus, window, &accurateAgain));
    EXPECT_EQ(0u, countDiffering(accurate.pixels, accurateAgain.pixels));
}

TEST_F(NativeZDefocusTest, CreativeKnobsDefaultToNeutralTerms)
{
    NodePtr source = makeConstant(kWindow, { 0., 0., 0., 1. });
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus));
    const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);

    ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
    EXPECT_TRUE(params.traced.table.terms.neutral());
    EXPECT_FALSE(params.traced.flipInternals);
    EXPECT_FALSE(params.traced.table.colour);

    ASSERT_TRUE(setKnobValues(zdefocus, kLensCreativeCaGreenMagenta, { 0.05 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kLensCreativeLobes, { 0.02 }));
    ASSERT_TRUE(setKnobValues(zdefocus, kLensCreativeLobeAngle, { 90. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kLensCreativeFlipInternals, { 1. }));
    params = effect->getParams(kTime, ViewIdx(0));
    EXPECT_EQ(0.05, params.traced.table.terms.caGreenMagenta);
    EXPECT_EQ(0.02, params.traced.table.terms.lobes);
    EXPECT_NEAR(1.5707963267948966, params.traced.table.terms.lobeAngle, 1e-12);
    EXPECT_TRUE(params.traced.flipInternals);
    EXPECT_TRUE(params.traced.table.colour) << "a colour offset traces each channel";
}

TEST_F(NativeZDefocusTest, CreativeLooksSetTheirValuesAndEditingSetsCustom)
{
    NodePtr source = makeConstant(kWindow, { 0., 0., 0., 1. });
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 5., 0.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setTracedDoubleGauss(zdefocus));
    const ZDefocus* effect = dynamic_cast<const ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    KnobChoicePtr look = std::dynamic_pointer_cast<KnobChoice>(zdefocus->getKnobByName(kLensCreativeLook));
    ASSERT_TRUE(look != nullptr);
    ASSERT_EQ(LensCreativeKnobs::lookCount(), (int)look->getEntries_mt_safe().size());

    for (int index = 1; index < LensCreativeKnobs::lookCount(); ++index) {
        ASSERT_TRUE(setKnobValue(zdefocus, kLensCreativeLook, std::string(LensCreativeKnobs::lookId(index))));
        const Optics::PupilTerms expected = LensCreativeKnobs::lookValues(index).terms;
        const Optics::PupilTerms got = effect->getParams(kTime, ViewIdx(0)).traced.table.terms;
        EXPECT_EQ(expected.impression, got.impression) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(expected.impressionPower, got.impressionPower) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(expected.coma, got.coma) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(expected.astigmatism, got.astigmatism) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(expected.zonalRipple, got.zonalRipple) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(expected.rippleRings, got.rippleRings) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(expected.lobes, got.lobes) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(expected.lobeCount, got.lobeCount) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(expected.caGreenMagenta, got.caGreenMagenta) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(expected.caRedBlue, got.caRedBlue) << LensCreativeKnobs::lookId(index);
        EXPECT_EQ(index, look->getValue()) << "choosing a look leaves the menu on it";
    }

    ASSERT_TRUE(setKnobValue(zdefocus, kLensCreativeLook, std::string("swirlEdges")));
    const Optics::PupilTerms swirl = LensCreativeKnobs::lookValues(1).terms;
    KnobDoublePtr coma = std::dynamic_pointer_cast<KnobDouble>(zdefocus->getKnobByName(kLensCreativeComa));
    ASSERT_TRUE(coma != nullptr);
    coma->setValue(0.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, NULL);
    EXPECT_EQ(1, look->getValue()) << "an undo, redo or project load writes the value without leaving the look";
    coma->setValue(0.01, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_EQ(LensCreativeKnobs::kLookCustom, look->getValue());
    const Optics::PupilTerms edited = effect->getParams(kTime, ViewIdx(0)).traced.table.terms;
    EXPECT_EQ(0.01, edited.coma);
    EXPECT_EQ(swirl.astigmatism, edited.astigmatism) << "the other values stay";

    ASSERT_TRUE(setKnobValue(zdefocus, kLensCreativeLook, std::string("swirlEdges")));
    ASSERT_EQ(1, look->getValue());
    ASSERT_NE(0., coma->getValue());
    coma->setValueFromPlugin(0.3, ViewSpec::all(), 0);
    EXPECT_EQ(1, look->getValue()) << "a plug-in write is not an edit by a person";

    coma->resetToDefaultValue(0);
    EXPECT_EQ(LensCreativeKnobs::kLookCustom, look->getValue()) << "restoring a knob to its default edits it";
    EXPECT_EQ(coma->getDefaultValue(0), coma->getValue());
}

namespace {

// A kernel as pixel weights, keyed by offset from its centre.
typedef std::map<std::pair<int, int>, double> DenseKernel;

DenseKernel
denseKernel(const std::vector<BokehRun>& runs)
{
    DenseKernel dense;

    for (const BokehRun& run : runs) {
        for (int k = 0; k < run.length; ++k) {
            dense[std::make_pair(run.dx0 + k, run.dy)] += run.weight;
        }
    }

    return dense;
}

double
kernelDistance(const DenseKernel& a,
               const DenseKernel& b)
{
    double sum = 0.;

    for (const auto& entry : a) {
        const auto found = b.find(entry.first);
        sum += std::fabs(entry.second - (found != b.end() ? found->second : 0.));
    }
    for (const auto& entry : b) {
        if (a.find(entry.first) == a.end()) {
            sum += entry.second;
        }
    }

    return sum;
}

DenseKernel
pointReflected(const DenseKernel& kernel)
{
    DenseKernel out;

    for (const auto& entry : kernel) {
        out[std::make_pair(-entry.first.first, -entry.first.second)] = entry.second;
    }

    return out;
}

// The Double-Gauss's Draft table baked with terms, built once per process for each distinct
// terms and colour: the tests below share a handful of tables, and a build is the cost. The lobes'
// angle and facing act at lookup, so one bake serves all of them, as the table cache does.
std::shared_ptr<const LensTrace::LensTable>
creativeTable(const Optics::PupilTerms& requested,
              bool colour)
{
    typedef std::pair<Optics::PupilTerms, bool> Key;
    static std::vector<std::pair<Key, std::shared_ptr<const LensTrace::LensTable>>> built;

    Optics::PupilTerms terms = requested;
    terms.lobeAngle = 0.;
    terms.lobesFaceCenter = false;
    for (const auto& entry : built) {
        if (entry.first.first == terms && entry.first.second == colour) {
            return LensTrace::LensTable::withLookupTerms(entry.second, requested);
        }
    }

    Optics::Prescription lens;
    std::string error;
    EXPECT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    EXPECT_FALSE(catalogue.glasses().empty()) << catalogueError;

    LensTrace::LensTableParams p;
    p.focalLengthMm = 50.;
    p.fNumber = 2.;
    p.focusDistanceMm = 5000.;
    p.fieldRadiusMm = 20.;
    p.colour = colour;
    p.quality = LensTrace::LensTableQuality::Draft;
    p.terms = terms;
    std::string buildError;
    const std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTable::build(lens, catalogue, p, &buildError);
    EXPECT_TRUE(table != nullptr) << buildError;
    if (table) {
        built.push_back(std::make_pair(Key(terms, colour), table));
    }

    return LensTrace::LensTable::withLookupTerms(table, requested);
}

// The lobes the lobe tests share: three lobes at angle, so tests on one angle share a table.
Optics::PupilTerms
lobedTerms(double angle)
{
    Optics::PupilTerms terms;
    terms.lobes = 0.05;
    terms.lobeCount = 3.;
    terms.lobePower = 3.;
    terms.lobeAngle = angle;

    return terms;
}

// The Double-Gauss's kernel at cell (i, j) of a 400 x 300 format, at relative defocus u (in front
// of the focus by default), for a Draft table baked with terms; group is the colour channel when the
// table traces colour, and the table traces only green, as 0, when colour is false (its kernel is
// the colour table's green), rounded as Kernel Precision Fast when fastKernels. Cell (8, 0) lies
// past the frame's edge, at the corner's field radius.
DenseKernel
creativeKernel(const Optics::PupilTerms& terms,
               bool colour,
               bool flipInternals,
               int group,
               int i,
               int j,
               double u = -0.5,
               bool fastKernels = false)
{
    const std::shared_ptr<const LensTrace::LensTable> table = creativeTable(terms, colour);
    if (!table) {
        return DenseKernel();
    }

    LensAberrationParams params;
    params.perCell = true;
    params.cellSize = kLensCellSize;
    params.coverage = 1.;
    const RectI format(0, 0, 400, 300);
    const LensAberration cells(params, format, 1., 1., 1.);
    TracedLensSettings settings {};
    settings.flipInternals = flipInternals;
    settings.fastKernels = fastKernels;
    const BokehShapeParams shape {};
    BokehRunCache cache;
    const BokehRunCache::Runs runs = tracedKernelRuns(*table, settings, cells, shape, cache, u, 8., 8., 16., 16., 40, 40, group, i, j);
    EXPECT_TRUE(bool(runs));

    return runs ? denseKernel(*runs) : DenseKernel();
}

// The direction (radians from +x, counterclockwise) a corner of kernel's m lobes points, from the
// m-th angular harmonic of its weights less plain's, the same kernel without lobes; *strength takes
// that harmonic's size relative to the kernel's mean radius to the m. Only the spot's body counts,
// the cells at least a 64th of its peak: the harmonic weighs a cell by its radius to the m, so the
// faint far halo of a spot in front of the focus would otherwise steer the angle with light that
// is no part of the spot's visible shape.
double
lobeCorner(const DenseKernel& kernel,
           const DenseKernel& plain,
           int m,
           double* strength = nullptr)
{
    const auto bodyFloor = [](const DenseKernel& k) {
        double peak = 0.;
        for (const auto& entry : k) {
            peak = std::max(peak, entry.second);
        }

        return peak / 64.;
    };
    const double kernelFloor = bodyFloor(kernel);
    const double plainFloor = bodyFloor(plain);
    std::complex<double> harmonic(0., 0.);
    double reach = 0., total = 0.;
    for (const auto& entry : kernel) {
        if (entry.second < kernelFloor) {
            continue;
        }
        const std::complex<double> z((double)entry.first.first, -(double)entry.first.second);
        harmonic += entry.second * std::pow(z, m);
        reach += entry.second * std::pow(std::abs(z), m);
        total += entry.second;
    }
    for (const auto& entry : plain) {
        if (entry.second < plainFloor) {
            continue;
        }
        const std::complex<double> z((double)entry.first.first, -(double)entry.first.second);
        harmonic -= entry.second * std::pow(z, m);
    }
    if (strength) {
        *strength = reach > 0. ? std::abs(harmonic) / reach : 0.;
    }

    return -std::arg(harmonic) / m;
}

// How far apart two directions of an m-fold pattern are, within half its period.
double
lobeGap(double a,
        double b,
        int m)
{
    return std::fabs(std::remainder(a - b, 2. * 3.14159265358979323846 / m));
}

// The terms of a pupil phase image of 256 x 256 pixels rising left to right from 0 to 1, or flat at level.
Optics::PupilTerms
phaseTerms(double strength,
           bool ramp,
           float level)
{
    const int n = 256;
    std::shared_ptr<std::vector<float>> image = std::make_shared<std::vector<float>>((std::size_t)n * n, level);
    if (ramp) {
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                (*image)[(std::size_t)y * n + x] = (float)x / (float)(n - 1);
            }
        }
    }
    Optics::PupilTerms terms;
    terms.phase.strength = strength;
    terms.phase.setImage(image, n, n, ramp ? 11 : 12);

    return terms;
}

double
kernelWeight(const DenseKernel& kernel)
{
    double total = 0.;
    for (const auto& entry : kernel) {
        total += entry.second;
    }

    return total;
}

// The kernel's centroid in pixels.
std::pair<double, double>
kernelCentroid(const DenseKernel& kernel)
{
    double w = 0., x = 0., y = 0.;
    for (const auto& entry : kernel) {
        w += entry.second;
        x += entry.second * entry.first.first;
        y += entry.second * entry.first.second;
    }

    return w > 0. ? std::make_pair(x / w, y / w) : std::make_pair(0., 0.);
}

// How far, in mm, a pupil phase image moves the mean landing of the rays of a point 5000 / 1.5 mm
// from the lens that cross the stop, found by tracing each ray twice through the table's own lens
// and sensor: once on the sensor plane and once with the plane moved by the image's travel at the
// ray's stop crossing. Nothing of the table's slope meshes is used.
bool
tracedPhaseShiftMm(const LensTrace::LensTable& table,
                   const Optics::PupilTerms& terms,
                   double* shiftX,
                   double* shiftY)
{
    const LensTrace::LensTableParams& p = table.params();
    Optics::Prescription design;
    std::string error;
    if (!Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &design, &error)) {
        return false;
    }
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    std::vector<double> green;
    {
        const Optics::TraceSystem media(design, catalogue, p.glassVendor, p.abbeOffset, { p.wavelengthNm[1] });
        for (std::size_t i = 0; i < design.surfaces.size(); ++i) {
            green.push_back(media.ior((int)i, 0));
        }
    }
    Optics::ParaxialFacts facts;
    const int stop = design.stopIndex();
    if ((stop < 0) || !Optics::paraxialFacts(design, &facts, &error, green)) {
        return false;
    }
    const double stopRadius = std::min(p.focalLengthMm / (2. * p.fNumber) * design.surfaces[stop].semiDiameter / facts.entrancePupilSemiDiameter, design.surfaces[stop].semiDiameter);
    design.surfaces[stop].semiDiameter = stopRadius;
    const double lastZ = design.layout().back().vertexZ;
    Optics::TraceSystem system(design, catalogue, p.glassVendor, p.abbeOffset, { p.wavelengthNm[1] });
    system.setImagePlaneZ(lastZ + table.backFocusMm());

    const double objectZ = facts.entrancePupilZ - p.focusDistanceMm / 1.5;
    const double reach = 1.25 * p.focalLengthMm / (2. * p.fNumber);
    const double toPupil = facts.entrancePupilZ - objectZ;
    const int grid = 120;
    double sx = 0., sy = 0.;
    int count = 0;
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const double fx = reach * (2. * (gx + 0.5) / grid - 1.);
            const double fy = reach * (2. * (gy + 0.5) / grid - 1.);
            const double length = std::sqrt(fx * fx + fy * fy + toPupil * toPupil);
            Optics::Ray ray;
            ray.position = Optics::Vec3 { 0., 0., objectZ };
            ray.direction = Optics::Vec3 { fx / length, fy / length, toPupil / length };
            const Optics::TraceResult plain = system.traceSequential(ray, 0);
            const Optics::TraceResult moved = system.traceSequential(ray, 0, &terms, 0., 0., 1);
            if (!plain.valid || !moved.valid || (plain.vignettedBy != 0) || (plain.stopX * plain.stopX + plain.stopY * plain.stopY > 1.)) {
                continue;
            }
            sx += moved.ray.position.x - plain.ray.position.x;
            sy += moved.ray.position.y - plain.ray.position.y;
            ++count;
        }
    }
    if (count == 0) {
        return false;
    }
    *shiftX = sx / count;
    *shiftY = sy / count;

    return true;
}

} // namespace

TEST_F(NativeZDefocusCreativeTest, CreativeChromaticOffsetsChangeTheRimsOfTheirChannels)
{
    const int cornerI = 8;
    const Optics::PupilTerms neutral;
    const DenseKernel red0 = creativeKernel(neutral, true, false, 0, cornerI, 0);
    const DenseKernel green0 = creativeKernel(neutral, true, false, 1, cornerI, 0);
    const DenseKernel blue0 = creativeKernel(neutral, true, false, 2, cornerI, 0);
    ASSERT_FALSE(red0.empty());
    ASSERT_FALSE(green0.empty());
    ASSERT_FALSE(blue0.empty());

    Optics::PupilTerms redBlue;
    redBlue.caRedBlue = 0.05;
    const DenseKernel red = creativeKernel(redBlue, true, false, 0, cornerI, 0);
    const DenseKernel green = creativeKernel(redBlue, true, false, 1, cornerI, 0);
    const DenseKernel blue = creativeKernel(redBlue, true, false, 2, cornerI, 0);
    const double redShift = kernelDistance(red, red0);
    const double blueShift = kernelDistance(blue, blue0);
    EXPECT_GT(redShift, 1e-2) << "red's rim moves with CA Red Blue";
    EXPECT_GT(blueShift, 1e-2) << "blue's rim moves the other way";
    EXPECT_GT(kernelDistance(red, blue), kernelDistance(red0, blue0) + 1e-2) << "the red and blue outlines differ more than the lens's own colour makes them";
    EXPECT_LT(kernelDistance(green, green0), 0.25 * std::min(redShift, blueShift)) << "green keeps its rim";

    Optics::PupilTerms greenMagenta;
    greenMagenta.caGreenMagenta = 0.05;
    const DenseKernel greenShifted = creativeKernel(greenMagenta, true, false, 1, cornerI, 0);
    const DenseKernel redKept = creativeKernel(greenMagenta, true, false, 0, cornerI, 0);
    const double greenShift = kernelDistance(greenShifted, green0);
    EXPECT_GT(greenShift, 1e-2) << "green's rim moves with CA Green Magenta";
    EXPECT_LT(kernelDistance(redKept, red0), 0.25 * greenShift) << "red and blue keep theirs";
}

TEST_F(NativeZDefocusCreativeTest, CreativeLobeAngleRotatesTheLobePattern)
{
    const double pi = 3.14159265358979323846;
    const double angle = 0.7;
    const Optics::PupilTerms base = lobedTerms(angle);
    const Optics::PupilTerms sixty = lobedTerms(angle + pi / 3.);
    const Optics::PupilTerms oneTwenty = lobedTerms(angle + 2. * pi / 3.);

    // The lobes' wavefront term is the same at 120 degrees on, the pattern's period for 3 lobes, and
    // its negative at 60 degrees on.
    const Optics::PupilTerms none;
    for (const double r : { 0.5, 1. }) {
        for (int step = 0; step < 12; ++step) {
            const double phi = step * pi / 6.;
            const double dz = base.deltaZ(r, phi, 0.3, 0.1, 1);
            const double flat = none.deltaZ(r, phi, 0.3, 0.1, 1);
            EXPECT_NEAR(dz, oneTwenty.deltaZ(r, phi, 0.3, 0.1, 1), 1e-12) << "120 degrees is the pattern's period for 3 lobes";
            EXPECT_NEAR(dz - flat, -(sixty.deltaZ(r, phi, 0.3, 0.1, 1) - flat), 1e-12) << "60 degrees puts a lobe where there was a gap";
        }
    }

    // Behind the focus the centre cell's corner points at Lobe Angle, turned counterclockwise.
    const DenseKernel plain = creativeKernel(none, false, false, 0, 0, 0, 0.5);
    const DenseKernel baseKernel = creativeKernel(base, false, false, 0, 0, 0, 0.5);
    const DenseKernel sixtyKernel = creativeKernel(sixty, false, false, 0, 0, 0, 0.5);
    ASSERT_FALSE(baseKernel.empty());
    double strength = 0.;
    EXPECT_LT(lobeGap(lobeCorner(baseKernel, plain, 3, &strength), angle, 3), 0.03);
    EXPECT_GT(strength, 0.02);
    EXPECT_LT(lobeGap(lobeCorner(sixtyKernel, plain, 3), angle + pi / 3., 3), 0.03);
    EXPECT_LT(kernelDistance(baseKernel, creativeKernel(oneTwenty, false, false, 0, 0, 0, 0.5)), 1e-5) << "a period on is the same kernel";
}

TEST_F(NativeZDefocusCreativeTest, CreativeLobeCornerPointsRightBehindTheFocus)
{
    // At Lobe Angle 0 a highlight behind the focus plane has a corner at +x and a flat side at -x.
    const DenseKernel plain = creativeKernel(Optics::PupilTerms(), false, false, 0, 0, 0, 0.5);
    const DenseKernel lobed = creativeKernel(lobedTerms(0.), false, false, 0, 0, 0, 0.5);
    ASSERT_FALSE(lobed.empty());
    double strength = 0.;
    EXPECT_LT(lobeGap(lobeCorner(lobed, plain, 3, &strength), 0., 3), 0.03);
    EXPECT_GT(strength, 0.02);
    int right = 0, left = 0;
    for (const auto& entry : lobed) {
        if (entry.first.second == 0 && entry.second > 0.) {
            right = std::max(right, entry.first.first);
            left = std::max(left, -entry.first.first);
        }
    }
    EXPECT_GT(right, left) << "the corner reaches further than the flat side";
}

TEST_F(NativeZDefocusCreativeTest, CreativeEvenLobesTurnAndSwapThroughTheFocus)
{
    const double pi = 3.14159265358979323846;
    Optics::PupilTerms four = lobedTerms(0.3);
    four.lobeCount = 4.;
    const Optics::PupilTerms none;
    // Behind the focus a corner points at Lobe Angle; in front of it a flat side does.
    const DenseKernel behind = creativeKernel(four, false, false, 0, 0, 0, 0.5);
    const DenseKernel front = creativeKernel(four, false, false, 0, 0, 0, -0.5);
    ASSERT_FALSE(behind.empty());
    EXPECT_LT(lobeGap(lobeCorner(behind, creativeKernel(none, false, false, 0, 0, 0, 0.5), 4), 0.3, 4), 0.03);
    EXPECT_LT(lobeGap(lobeCorner(front, creativeKernel(none, false, false, 0, 0, 0, -0.5), 4), 0.3 + pi / 4., 4), 0.03);
    const DenseKernel frontFast = creativeKernel(four, false, false, 0, 0, 0, -0.5, true);
    EXPECT_LT(lobeGap(lobeCorner(frontFast, creativeKernel(none, false, false, 0, 0, 0, -0.5, true), 4), 0.3 + pi / 4., 4), 0.03);
    // A half turn is a whole number of periods, so Flip Internals leaves the lobes where they were.
    EXPECT_LT(lobeGap(lobeCorner(creativeKernel(four, false, true, 0, 0, 0, 0.5), creativeKernel(none, false, false, 0, 0, 0, 0.5), 4), 0.3, 4), 0.03);
    Optics::PupilTerms turned = four;
    turned.lobeAngle += pi / 2.;
    EXPECT_LT(kernelDistance(behind, creativeKernel(turned, false, false, 0, 0, 0, 0.5)), 1e-5) << "90 degrees is the period for 4 lobes";
}

TEST_F(NativeZDefocusCreativeTest, CreativeLobesFaceTheCentreAtTheCorner)
{
    const double pi = 3.14159265358979323846;
    Optics::PupilTerms facing = lobedTerms(0.7);
    facing.lobesFaceCenter = true;
    Optics::PupilTerms fixed = facing;
    fixed.lobesFaceCenter = false;

    const double period = 2. * pi / 3.;
    for (const double field : { 0., 1., 2.5, -2., pi }) {
        EXPECT_NEAR(std::remainder(facing.lobeAngleAt(field, 0.) - facing.lobeAngle, period), 0., 1e-12) << "Lobe Angle holds at the centre";
        EXPECT_EQ(fixed.lobeAngleAt(field, 1.), fixed.lobeAngle) << "with Lobes Face Center off the angle never turns";
        // At the corner a lobe points back at the centre, whatever Lobe Angle is, up to a period.
        EXPECT_NEAR(std::remainder(facing.lobeAngleAt(field, 1.) - (field + pi), period), 0., 1e-9) << "at the corner a lobe points at the centre";
        // The weights in a frame turned by frameAngle are the sensor's turned back by m frameAngle.
        double c0, s0, c1, s1;
        facing.lobeWeights(field, 0.4, 0., &c0, &s0);
        facing.lobeWeights(field, 0.4, 0.9, &c1, &s1);
        EXPECT_NEAR(c1, c0 * std::cos(2.7) + s0 * std::sin(2.7), 1e-12);
        EXPECT_NEAR(s1, s0 * std::cos(2.7) - c0 * std::sin(2.7), 1e-12);
    }

    // The blend has no seam: the old shortest turn wrapped where the turn to the centre was half a
    // period, and jumped there by a whole lobe.
    for (const double h : { 0.25, 0.5, 0.75, 1. }) {
        double lastC = 0., lastS = 0.;
        facing.lobeWeights(-pi, h, 0., &lastC, &lastS);
        double worst = 0.;
        for (int step = 1; step <= 20000; ++step) {
            const double field = -pi + step * (2. * pi / 20000.);
            double c, s;
            facing.lobeWeights(field, h, 0., &c, &s);
            EXPECT_LE(std::hypot(c, s), 1. + 1e-12);
            worst = std::max(worst, std::hypot(c - lastC, s - lastS));
            lastC = c;
            lastS = s;
        }
        EXPECT_LT(worst, 3. * h * (2. * pi / 20000.) + 1e-9) << "field radius " << h;
    }

    // Kernels. Cells (8, 0) and (-8, 0) are at the corner's field radius, 1; cell (4, 0) about half.
    // Facing the centre from (8, 0) is a corner at pi, which Lobe Angle pi / 3 already has (a period
    // on), and from (-8, 0) a corner at 0, which Lobe Angle pi / 3 has a flat side at.
    Optics::PupilTerms facingThird = lobedTerms(pi / 3.);
    facingThird.lobesFaceCenter = true;
    const Optics::PupilTerms third = lobedTerms(pi / 3.);
    const Optics::PupilTerms zero = lobedTerms(0.);
    EXPECT_LT(kernelDistance(creativeKernel(facingThird, false, false, 0, 8, 0), creativeKernel(third, false, false, 0, 8, 0)), 1e-5)
        << "a corner cell whose lobes already face the centre keeps them";
    EXPECT_LT(kernelDistance(creativeKernel(facingThird, false, false, 0, -8, 0), creativeKernel(zero, false, false, 0, -8, 0)), 1e-5)
        << "the opposite corner cell's lobes are the ones facing it";
    EXPECT_GT(kernelDistance(creativeKernel(facingThird, false, false, 0, -8, 0), creativeKernel(third, false, false, 0, -8, 0)), 5e-2)
        << "and not Lobe Angle's";
    // Midway out from (-8, 0)'s side the two patterns are opposite, so the lobes all but vanish.
    const DenseKernel plainMid = creativeKernel(Optics::PupilTerms(), false, false, 0, -4, 0);
    EXPECT_LT(kernelDistance(creativeKernel(facingThird, false, false, 0, -4, 0), plainMid),
              0.2 * kernelDistance(creativeKernel(third, false, false, 0, -4, 0), plainMid))
        << "lobes half way between two opposite patterns fade";
}

// The image of a light at the frame's centre, through the cells around it, has three-fold lobes:
// each cell's kernel holds them at the same angle on the sensor. fieldGrid bakes the 2D field grid,
// which turns its entries into each lookup's frame.
void
expectThreeFoldCentredLight(bool fieldGrid)
{
    const double pi = 3.14159265358979323846;
    Optics::Prescription lens;
    std::string error;
    ASSERT_TRUE(Optics::LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;
    std::string catalogueError;
    const Optics::GlassCatalogue& catalogue = Optics::GlassCatalogue::shared(&catalogueError);
    ASSERT_FALSE(catalogue.glasses().empty()) << catalogueError;

    LensTrace::LensTableParams p;
    p.focalLengthMm = 50.;
    p.fNumber = 1.4;
    p.focusDistanceMm = 400.;
    p.fieldRadiusMm = 21.6;
    p.colour = false;
    p.quality = LensTrace::LensTableQuality::Draft;
    p.terms.lobes = 0.8;
    p.terms.lobeCount = 3.;
    p.terms.lobePower = 3.;
    p.fieldGrid = fieldGrid;
    std::string buildError;
    const std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTable::build(lens, catalogue, p, &buildError);
    ASSERT_TRUE(table != nullptr) << buildError;
    ASSERT_EQ(fieldGrid, table->fieldGrid());

    LensAberrationParams params;
    params.perCell = true;
    params.cellSize = kLensCellSize;
    params.coverage = 1.;
    const RectI format(0, 0, 641, 361);
    const LensAberration cells(params, format, 1., 1., 1.);
    TracedLensSettings settings {};
    const BokehShapeParams shape {};
    BokehRunCache cache;

    // The light is the pixel at the centre of the frame: the format is odd-sized so that the centre
    // cell's own centre is that pixel's. A pixel (x, y) from the light is gathered through the kernel
    // of the cell the renderer puts that pixel in, and reads the kernel at the offset (x, y).
    const int half = 70, side = 2 * half + 1;
    const int lightX = 320, lightY = 180;
    ASSERT_EQ(0, cells.cellColumn(lightX));
    ASSERT_EQ(0, cells.cellRow(lightY));
    std::vector<double> image(side * side, 0.);
    double peak = 0.;
    const double cell = kLensCellSize;
    std::map<std::pair<int, int>, DenseKernel> kernels;
    for (int y = -half; y <= half; ++y) {
        for (int x = -half; x <= half; ++x) {
            const std::pair<int, int> cellIndex(cells.cellColumn(lightX + x), cells.cellRow(lightY + y));
            auto found = kernels.find(cellIndex);
            if (found == kernels.end()) {
                const BokehRunCache::Runs runs = tracedKernelRuns(*table, settings, cells, shape, cache, 0.95, 40.85, 40.85, 43., 43., 60, 60, 0, cellIndex.first, cellIndex.second);
                ASSERT_TRUE(bool(runs));
                found = kernels.insert(std::make_pair(cellIndex, denseKernel(*runs))).first;
            }
            const auto weight = found->second.find(std::make_pair(x, y));
            const double v = weight != found->second.end() ? weight->second : 0.;
            image[(y + half) * side + x + half] = v;
            peak = std::max(peak, v);
        }
    }
    ASSERT_GT(peak, 0.);

    const auto at = [&](double x, double y) {
        const int ix = (int)std::floor(x), iy = (int)std::floor(y);
        const double fx = x - ix, fy = y - iy;
        const auto g = [&](int a, int b) {
            a += half;
            b += half;
            return (a < 0 || b < 0 || a >= side || b >= side) ? 0. : image[b * side + a];
        };
        return (1. - fy) * ((1. - fx) * g(ix, iy) + fx * g(ix + 1, iy)) + fy * ((1. - fx) * g(ix, iy + 1) + fx * g(ix + 1, iy + 1));
    };
    const auto rim = [&](double degrees) {
        const double a = degrees * pi / 180.;
        double last = 0.;
        for (double r = 0.; r < half - 1; r += 0.1) {
            if (at(r * std::cos(a), r * std::sin(a)) > 0.1 * peak) {
                last = r;
            }
        }
        return last;
    };
    double threeFold = 0., sixty = 0.;
    for (int d = 0; d < 360; d += 5) {
        threeFold = std::max(threeFold, std::fabs(rim(d) - rim(d + 120)));
        sixty = std::max(sixty, std::fabs(rim(d) - rim(d + 60)));
    }
    EXPECT_GT(rim(0.), 1.25 * cell) << "the disc reaches across the neighbouring cells";
    EXPECT_LT(threeFold, 2.5) << "the rim repeats every 120 degrees";
    EXPECT_GT(sixty, 2. * threeFold + 1.) << "and is not the same 60 degrees on";
}

TEST_F(NativeZDefocusCreativeTest, CreativeLobesOfACentredLightAreThreeFoldAcrossCells)
{
    expectThreeFoldCentredLight(false);
}

TEST_F(NativeZDefocusFieldGridTest, CreativeLobesOfACentredLightAreThreeFoldAcrossGridCells)
{
    expectThreeFoldCentredLight(true);
}

TEST_F(NativeZDefocusCreativeTest, CreativeFlipInternalsIsTheKernelTurnedHalfAround)
{
    const Optics::PupilTerms neutral;
    const DenseKernel plain = creativeKernel(neutral, true, false, 1, 8, 0);
    const DenseKernel flipped = creativeKernel(neutral, true, true, 1, 8, 0);
    ASSERT_FALSE(plain.empty());
    EXPECT_GT(kernelDistance(plain, flipped), 1e-2) << "an off-axis kernel is not symmetric about its centre";
    EXPECT_LT(kernelDistance(pointReflected(plain), flipped), 1e-5);

    // The lobes keep their angle on the sensor: three lobes turned half around would put a corner
    // where a flat side was.
    const Optics::PupilTerms lobed = lobedTerms(0.7);
    const DenseKernel centrePlain = creativeKernel(neutral, false, false, 0, 0, 0, 0.5);
    const DenseKernel unflippedLobes = creativeKernel(lobed, false, false, 0, 0, 0, 0.5);
    const DenseKernel flippedLobes = creativeKernel(lobed, false, true, 0, 0, 0, 0.5);
    ASSERT_FALSE(flippedLobes.empty());
    EXPECT_LT(lobeGap(lobeCorner(flippedLobes, centrePlain, 3), 0.7, 3), 0.03);
    EXPECT_LT(kernelDistance(unflippedLobes, flippedLobes), 0.2 * kernelDistance(unflippedLobes, pointReflected(unflippedLobes)));
    // Off the axis the rest of the kernel still turns.
    const DenseKernel offAxis = creativeKernel(lobed, false, false, 0, 8, 0, 0.5);
    const DenseKernel offAxisFlipped = creativeKernel(lobed, false, true, 0, 8, 0, 0.5);
    EXPECT_GT(kernelDistance(offAxis, offAxisFlipped), 1e-2);
}

TEST_F(NativeZDefocusPupilPhaseTest, PupilPhaseKernelsKeepAllTheirLight)
{
    const Optics::PupilTerms terms = phaseTerms(0.5, true, 0.f);
    for (const std::pair<int, int>& cell : { std::make_pair(0, 0), std::make_pair(4, 3), std::make_pair(8, 0), std::make_pair(8, 6) }) {
        const DenseKernel kernel = creativeKernel(terms, false, false, 0, cell.first, cell.second);
        ASSERT_FALSE(kernel.empty());
        EXPECT_NEAR(1., kernelWeight(kernel), 1e-6) << "cell " << cell.first << ", " << cell.second;
    }
}

TEST_F(NativeZDefocusPupilPhaseTest, FlatPupilPhaseKernelIsTheKernelOfNoPhase)
{
    const DenseKernel none = creativeKernel(Optics::PupilTerms(), false, false, 0, 4, 3);
    ASSERT_FALSE(none.empty());
    for (const float level : { 0.2f, 0.9f }) {
        const DenseKernel flat = creativeKernel(phaseTerms(1., false, level), false, false, 0, 4, 3);
        EXPECT_EQ(0., kernelDistance(none, flat)) << "level " << level;
    }
}

// The kernel's mesh is shifted by the table's recorded ray slopes; the prediction here traces the
// rays again with the sensor plane moved by the same image (LensTable's
// PupilPhaseMovesTheMeshAsATraceToTheMovedSensorDoes holds the mesh to the trace itself). The drawn
// kernel's rounding keeps the faint tail the phase stretches the light into, and with it the shift.
TEST_F(NativeZDefocusPupilPhaseTest, PupilPhaseRampShiftsTheKernelByTheTracedLandings)
{
    const Optics::PupilTerms terms = phaseTerms(1., true, 0.f);
    const std::shared_ptr<const LensTrace::LensTable> phased = creativeTable(terms, false);
    ASSERT_TRUE(phased != nullptr);
    double shiftX = 0., shiftY = 0.;
    ASSERT_TRUE(tracedPhaseShiftMm(*phased, terms, &shiftX, &shiftY));
    const double pixelsPerMm = 16. / phased->thinLensRadiusAtInfinityMm();
    const double expectedX = shiftX * pixelsPerMm;
    const double expectedY = shiftY * pixelsPerMm;
    EXPECT_LT(expectedX, -1.) << "a rising ramp moves the light towards -x";

    // Cell (0, 0) is the frame's centre, whose field direction is 0: the traced rays are on the axis.
    // A cell off the centre has its ramp turned by the field direction and its light cut by vignetting.
    const std::pair<double, double> none = kernelCentroid(creativeKernel(Optics::PupilTerms(), false, false, 0, 0, 0));
    const std::pair<double, double> ramp = kernelCentroid(creativeKernel(terms, false, false, 0, 0, 0));
    const double movedX = ramp.first - none.first;
    EXPECT_LT(movedX, 0.95 * expectedX) << "the kernel moves towards -x by nearly the full traced shift";
    EXPECT_GT(movedX, 1.05 * expectedX) << "and by no more than it";
    EXPECT_NEAR(expectedY, ramp.second - none.second, 0.05);
}

TEST_F(NativeZDefocusPupilPhaseTest, PupilPhaseRampShiftsTheRenderedHighlight)
{
    const int px = 32;
    const int py = 24;
    NodePtr black = makeConstant(kWindow, { 0., 0., 0., 0.3 });
    NodePtr points = makeBoxOver(black, RectI(px, py, px + 1, py + 1), { 1., 1., 1., 0.3 });
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    ASSERT_TRUE(bool(points) && bool(ramp));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint0, { (double)kWindow.x1, 0. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint1, { (double)kWindow.x2, 0. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamColor0, { 0., 0., 0., 1. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamColor1, { 1., 1., 1., 1. }));
    NodePtr off = makeFrontFilterNode(points);
    NodePtr phase = makeFrontFilterNode(points);
    ASSERT_TRUE(bool(off) && bool(phase));
    ASSERT_TRUE(setTracedDoubleGauss(off));
    ASSERT_TRUE(setTracedDoubleGauss(phase));
    ASSERT_TRUE(setKnobValue(phase, kFrontFilterShape, std::string("image")));
    ASSERT_TRUE(setKnobValue(phase, kFrontFilterMode, std::string("pupilPhase")));
    // The sensor travel is in mm: a ramp at strength 1 moves a landing by about 0.06 mm, 0.12 px
    // on this 2 px/mm frame, so the strength is raised to move the highlight by a pixel or two.
    ASSERT_TRUE(setKnobValues(phase, kFrontFilterPhaseStrength, { 15. }));
    connectNodes(ramp, phase, kZDefocusInputFrontFilter, true);

    RenderedPlane a, b;
    ASSERT_TRUE(renderRGBA(off, kWindow, &a));
    ASSERT_TRUE(renderRGBA(phase, kWindow, &b));
    EXPECT_TRUE(persistentMessage(phase).isEmpty()) << persistentMessage(phase).toStdString();
    // Render totals are not an invariant of the normalised gather; the kernel weight is.
    const auto centroidOf = [&](const RenderedPlane& plane) {
        double w = 0., x = 0.;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int xx = kWindow.x1; xx < kWindow.x2; ++xx) {
                const double v = pixelAt(plane, xx, y, 0);
                EXPECT_TRUE(std::isfinite(v));
                w += v;
                x += v * (xx - px);
            }
        }

        return w > 0. ? x / w : 0.;
    };
    const double centroidOff = centroidOf(a);
    const double centroidPhase = centroidOf(b);
    EXPECT_LT(centroidPhase, centroidOff - 0.2) << "the rising ramp moves the light towards -x";

    // The centre cell is 32 px about the format centre, x 16..48 and y 8..40; a ring of 1 px each
    // side of its boundary must hold no light, or the spread straddles two cells' kernels.
    const auto ringEnergy = [&](const RenderedPlane& plane, int c) {
        double sum = 0.;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int xx = kWindow.x1; xx < kWindow.x2; ++xx) {
                const bool outer = (xx >= 15) && (xx < 49) && (y >= 7) && (y < 41);
                const bool inner = (xx >= 17) && (xx < 47) && (y >= 9) && (y < 39);
                if (outer && !inner) {
                    sum += pixelAt(plane, xx, y, c);
                }
            }
        }

        return sum;
    };
    const auto frameTotal = [&](const RenderedPlane& plane, int c) {
        double sum = 0.;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int xx = kWindow.x1; xx < kWindow.x2; ++xx) {
                sum += pixelAt(plane, xx, y, c);
            }
        }

        return sum;
    };
    for (int c = 0; c < 3; ++c) {
        const double reference = frameTotal(a, c);
        EXPECT_GT(reference, 0.) << "channel " << c;
        EXPECT_LT(ringEnergy(a, c), 1e-4 * reference) << "off, cell boundary ring, channel " << c;
        EXPECT_LT(ringEnergy(b, c), 1e-4 * reference) << "phase, cell boundary ring, channel " << c;
    }

    const double weightOff = kernelWeight(creativeKernel(Optics::PupilTerms(), false, false, 0, 0, 0));
    const double weightPhase = kernelWeight(creativeKernel(phaseTerms(30., true, 0.f), false, false, 0, 0, 0));
    std::cout << "centre-cell kernel weight: off " << weightOff << ", phase " << weightPhase << std::endl;
    EXPECT_NEAR(weightOff, weightPhase, 1e-6) << "kernel weight off " << weightOff << ", phase " << weightPhase;
}

// The same highlight with nothing else in the frame: alpha 0 and black outside one pixel.
TEST_F(NativeZDefocusPupilPhaseTest, PupilPhaseRampShiftsALoneHighlight)
{
    NodePtr black = makeConstant(kWindow, { 0., 0., 0., 0. });
    NodePtr points = makeBoxOver(black, RectI(32, 24, 33, 25), { 1., 1., 1., 0.3 });
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    ASSERT_TRUE(bool(points) && bool(ramp));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint0, { (double)kWindow.x1, 0. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint1, { (double)kWindow.x2, 0. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamColor0, { 0., 0., 0., 1. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamColor1, { 1., 1., 1., 1. }));
    NodePtr off = makeFrontFilterNode(points);
    NodePtr phase = makeFrontFilterNode(points);
    ASSERT_TRUE(bool(off) && bool(phase));
    ASSERT_TRUE(setTracedDoubleGauss(off));
    ASSERT_TRUE(setTracedDoubleGauss(phase));
    ASSERT_TRUE(setKnobValue(phase, kFrontFilterShape, std::string("image")));
    ASSERT_TRUE(setKnobValue(phase, kFrontFilterMode, std::string("pupilPhase")));
    ASSERT_TRUE(setKnobValues(phase, kFrontFilterPhaseStrength, { 15. }));
    connectNodes(ramp, phase, kZDefocusInputFrontFilter, true);

    RenderedPlane a, b;
    ASSERT_TRUE(renderRGBA(off, kWindow, &a));
    ASSERT_TRUE(renderRGBA(phase, kWindow, &b));
    const auto centroidOf = [&](const RenderedPlane& plane) {
        double w = 0., x = 0.;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int xx = kWindow.x1; xx < kWindow.x2; ++xx) {
                const double v = pixelAt(plane, xx, y, 0);
                w += v;
                x += v * (xx - 32);
            }
        }

        return w > 0. ? x / w : 0.;
    };
    EXPECT_LT(centroidOf(b), centroidOf(a) - 0.2) << "the rising ramp moves the lone highlight towards -x";
}

// A side input's read, the probe's longest step before the GPU frame, stops at the next row once
// the render is cancelled, however large the image.
TEST_F(NativeZDefocusTest, SideInputReadStopsWithinARowOfACancel)
{
    const RectI frame(0, 0, 2048, 2048);
    ImagePtr image = std::make_shared<Image>(ImageLayerDesc::getRGBAComponents(), RectD(frame.x1, frame.y1, frame.x2, frame.y2), frame, 0, 1., eImageBitDepthFloat, eImageFieldingOrderNone, false);
    image->fillZero(frame);

    int calls = 0;
    const std::function<bool()> cancelled = [&calls]() {
        return ++calls > 1;
    };
    std::vector<float> values;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    EXPECT_FALSE(readImageChannel(image, 3, frame, &values, cancelled));
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(2, calls) << "the read went on past the cancel";
    EXPECT_TRUE(values.empty());
    EXPECT_LT(ms, 250.) << "a cancelled read took " << ms << " ms";

    EXPECT_TRUE(readImageChannel(image, 3, RectI(0, 0, 16, 8), &values, std::function<bool()>()));
    EXPECT_EQ((std::size_t)16 * 8, values.size());
}

// A two-depth edge whose depth is aliased: column 4 holds 30% of the front colour over the back
// one, yet carries the front's circle of confusion, as a renderer that writes the nearest depth
// leaves it.
TEST(NativeZDefocusEdgeSplitTest, UnmixRecoversFrontCoverageOfAnAliasedEdge)
{
    const int width = 9;
    const int height = 9;
    const int edgeX = 4;
    const float coverage = 0.3f;
    const float front[3] = { 1.f, 0.2f, 0.1f };
    const float back[3] = { 0.1f, 0.3f, 0.9f };
    std::vector<float> coc((std::size_t)width * height);
    std::vector<std::vector<float>> planes(3, std::vector<float>((std::size_t)width * height));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = (std::size_t)y * width + x;
            coc[i] = (x <= edgeX) ? -20.f : 10.f;
            for (int p = 0; p < 3; ++p) {
                planes[p][i] = (x < edgeX) ? front[p] : ((x == edgeX) ? coverage * front[p] + (1.f - coverage) * back[p] : back[p]);
            }
        }
    }
    std::vector<unsigned char> edge((std::size_t)width * height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            float lo = 0.f;
            float hi = 0.f;
            ZDefocusEdgeSplit::range(coc.data(), width, height, x, y, &lo, &hi);
            edge[(std::size_t)y * width + x] = ZDefocusEdgeSplit::isEdge(lo, hi) ? 1 : 0;
        }
    }
    const float* const data[3] = { planes[0].data(), planes[1].data(), planes[2].data() };

    float lo = 0.f;
    float hi = 0.f;
    ZDefocusEdgeSplit::range(coc.data(), width, height, edgeX, 4, &lo, &hi);
    ZDefocusEdgeCandidate candidate;
    ASSERT_TRUE(ZDefocusEdgeSplit::candidate(coc.data(), edge.data(), width, height, edgeX, 4, lo, hi, &candidate));
    EXPECT_EQ(-20.f, candidate.frontCoc);
    EXPECT_EQ(10.f, candidate.backCoc);
    const ZDefocusEdgeUnmix split = ZDefocusEdgeSplit::unmix(candidate, data, 3, width, height, edgeX, 4);
    EXPECT_FALSE(split.whole);
    EXPECT_FALSE(split.proportional);
    EXPECT_NEAR(coverage, split.frontWeight, 0.02);
    EXPECT_NEAR(1.f - coverage, split.backWeight, 0.02);
    float frontColour[3] = {};
    ZDefocusEdgeSplit::frontColour(candidate, split, data, 3, width, height, edgeX, 4, frontColour);
    for (int p = 0; p < 3; ++p) {
        EXPECT_NEAR(coverage * front[p], frontColour[p], 1e-4) << p;
    }

    // The first column behind is pure background: it goes whole to the back.
    ZDefocusEdgeSplit::range(coc.data(), width, height, edgeX + 1, 4, &lo, &hi);
    ASSERT_TRUE(ZDefocusEdgeSplit::candidate(coc.data(), edge.data(), width, height, edgeX + 1, 4, lo, hi, &candidate));
    const ZDefocusEdgeUnmix behind = ZDefocusEdgeSplit::unmix(candidate, data, 3, width, height, edgeX + 1, 4);
    EXPECT_FALSE(behind.whole);
    EXPECT_EQ(0.f, behind.frontWeight);
    EXPECT_EQ(1.f, behind.backWeight);

    // Away from the edge nothing is split.
    ZDefocusEdgeSplit::range(coc.data(), width, height, 1, 4, &lo, &hi);
    EXPECT_FALSE(ZDefocusEdgeSplit::isEdge(lo, hi));
    EXPECT_EQ(-20.f, ZDefocusEdgeSplit::snapped(-20.f, lo, hi));
}

TEST(NativeZDefocusEdgeSplitTest, SnapMovesToTheNearerEnd)
{
    EXPECT_EQ(-20.f, ZDefocusEdgeSplit::snapped(-12.f, -20.f, 10.f));
    EXPECT_EQ(10.f, ZDefocusEdgeSplit::snapped(0.f, -20.f, 10.f));
    // Within the threshold, no edge: the pixel keeps its own.
    EXPECT_EQ(0.5f, ZDefocusEdgeSplit::snapped(0.5f, 0.f, 1.5f));
}

TEST(NativeZDefocusFillTest, FloodFindsTheNearestSeedWithinReach)
{
    const int width = 40;
    const int height = 30;
    // The group covers columns 0 .. 9, nearer content columns 10 .. 24.
    std::vector<float> hole((std::size_t)width * height, 0.f);
    std::vector<float> weight((std::size_t)width * height, 0.f);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            weight[(std::size_t)y * width + x] = (x < 10) ? 1.f : 0.f;
            hole[(std::size_t)y * width + x] = ((x >= 10) && (x < 25)) ? 1.f : 0.f;
        }
    }
    std::vector<int32_t> a((std::size_t)width * height);
    std::vector<int32_t> b((std::size_t)width * height);
    for (int y = 0; y < height; ++y) {
        ZDefocusFill::seedRow(hole.data(), weight.data(), width, height, y, a.data());
    }
    const std::vector<int> steps = ZDefocusFill::floodSteps(20.);
    EXPECT_GE(ZDefocusFill::floodReach(steps), 20);
    int32_t* from = a.data();
    int32_t* to = b.data();
    for (int step : steps) {
        for (int y = 0; y < height; ++y) {
            ZDefocusFill::floodRow(from, width, height, y, step, to);
        }
        std::swap(from, to);
    }
    // Column 9 touches the hole, so the last seed is column 8.
    for (int x = 9; x < 30; ++x) {
        ASSERT_TRUE(from[(std::size_t)15 * width + x] >= 0) << x;
        EXPECT_EQ(15 * width + 8, from[(std::size_t)15 * width + x]) << x;
    }

    // Nearer content 5 pixels of blur in front of the focus over a group 3 behind it.
    std::vector<float> reach((std::size_t)width * height, -5.f);
    std::vector<float> radius((std::size_t)width * height, 3.f);
    std::vector<int32_t> seed((std::size_t)width * height);
    std::vector<float> scale((std::size_t)width * height);
    for (int y = 0; y < height; ++y) {
        ZDefocusFill::fillRow(hole.data(), weight.data(), reach.data(), radius.data(), from, width, y, seed.data(), scale.data());
    }
    // Filled out to 5 + 3 + the slack from the seed, inside the hole only.
    EXPECT_EQ(5. + 3. + ZDefocusFill::kSlackPixels, ZDefocusFill::occlusionReach(-5., 3.));
    for (int x = 0; x < width; ++x) {
        const bool filled = (x >= 10) && (x <= 8 + 5 + 3 + (int)ZDefocusFill::kSlackPixels);
        EXPECT_EQ(filled, seed[(std::size_t)15 * width + x] >= 0) << x;
        if (filled) {
            EXPECT_EQ(1.f, scale[(std::size_t)15 * width + x]) << x;
        }
    }
}

TEST(NativeZDefocusFillTest, NothingNearerFillsNothing)
{
    const int width = 16;
    const int height = 8;
    std::vector<float> hole((std::size_t)width * height, 0.f);
    std::vector<float> weight((std::size_t)width * height, 0.f);
    for (int x = 0; x < 6; ++x) {
        weight[(std::size_t)3 * width + x] = 1.f;
    }
    std::vector<float> reach((std::size_t)width * height, 0.f);
    std::vector<float> radius((std::size_t)width * height, 4.f);
    std::vector<int32_t> nearest((std::size_t)width * height);
    for (int y = 0; y < height; ++y) {
        ZDefocusFill::seedRow(hole.data(), weight.data(), width, height, y, nearest.data());
    }
    std::vector<int32_t> seed((std::size_t)width * height);
    std::vector<float> scale((std::size_t)width * height);
    for (int y = 0; y < height; ++y) {
        ZDefocusFill::fillRow(hole.data(), weight.data(), reach.data(), radius.data(), nearest.data(), width, y, seed.data(), scale.data());
    }
    for (std::size_t i = 0; i < seed.size(); ++i) {
        EXPECT_EQ(-1, seed[i]) << i;
        EXPECT_EQ(0.f, scale[i]) << i;
    }
}

TEST(NativeZDefocusFillTest, OcclusionReachFollowsTheDepthStep)
{
    // A blurred occluder over an in-focus group reveals as far as its own blur, plus the slack.
    EXPECT_EQ(8. + ZDefocusFill::kSlackPixels, ZDefocusFill::occlusionReach(-8., 0.));
    // Across the focus the two blurs add.
    EXPECT_NEAR(6.8 + 3.8 + ZDefocusFill::kSlackPixels, ZDefocusFill::occlusionReach(-6.8, 3.8), 1e-9);
    // On one side of the focus only their difference shows.
    EXPECT_NEAR(6. + ZDefocusFill::kSlackPixels, ZDefocusFill::occlusionReach(4., 10.), 1e-9);
    // An in-focus occluder lets nothing through its edge.
    EXPECT_EQ(0., ZDefocusFill::occlusionReach(0., 5.));
    // Below the parallax that tells an occluder from one surface, nothing is filled.
    EXPECT_LT(ZDefocusFill::occlusionReach(-3.1, -2.8), 0.);
    EXPECT_LT(ZDefocusFill::occlusionReach(1.3, 1.6), 0.);
}

// A floor receding from the bottom row, its blur growing by a quarter pixel a row, cut into a near
// group below row 20 and a far one from row 20 up: nothing hides the far group, so nothing fills it.
TEST(NativeZDefocusFillTest, RecedingPlaneFillsNothing)
{
    const int width = 24;
    const int height = 40;
    const int seam = 20;
    std::vector<float> hole((std::size_t)width * height, 0.f);
    std::vector<float> weight((std::size_t)width * height, 0.f);
    std::vector<float> reach((std::size_t)width * height, 0.f);
    std::vector<float> radius((std::size_t)width * height, 0.f);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = (std::size_t)y * width + x;
            const float r = -6.f + 0.25f * y;
            hole[i] = (y < seam) ? 1.f : 0.f;
            weight[i] = (y < seam) ? 0.f : 1.f;
            reach[i] = (y < seam) ? r : 0.f;
            radius[i] = r;
        }
    }
    std::vector<int32_t> a((std::size_t)width * height);
    std::vector<int32_t> b((std::size_t)width * height);
    for (int y = 0; y < height; ++y) {
        ZDefocusFill::seedRow(hole.data(), weight.data(), width, height, y, a.data());
    }
    int32_t* from = a.data();
    int32_t* to = b.data();
    for (int step : ZDefocusFill::floodSteps(20.)) {
        for (int y = 0; y < height; ++y) {
            ZDefocusFill::floodRow(from, width, height, y, step, to);
        }
        std::swap(from, to);
    }
    ASSERT_TRUE(from[(std::size_t)(seam - 1) * width + 5] >= 0);
    std::vector<int32_t> seed((std::size_t)width * height);
    std::vector<float> scale((std::size_t)width * height);
    for (int y = 0; y < height; ++y) {
        ZDefocusFill::fillRow(hole.data(), weight.data(), reach.data(), radius.data(), from, width, y, seed.data(), scale.data());
    }
    for (std::size_t i = 0; i < seed.size(); ++i) {
        EXPECT_EQ(-1, seed[i]) << i;
    }
}

// One depth behind the focus: every pixel is in the one occlusion group, so nothing is hidden.
TEST_F(NativeZDefocusTest, FillBehindIsANoOpWithNothingNearer)
{
    NodePtr background = makeConstant(kWindow, { 0.2, 0.4, 0.1, 0.1 });
    NodePtr source = makeBoxOver(background, RectI(20, 14, 44, 34), { 1., 0.5, 0.25, 0.1 });
    ASSERT_TRUE(bool(source));
    NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 1., 20.);
    ASSERT_TRUE(bool(zdefocus));

    RenderedPlane off;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &off));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));
    RenderedPlane on;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &on));
    std::size_t differing = 0;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
                if (pixelAt(on, x, y, c) != pixelAt(off, x, y, c)) {
                    ++differing;
                }
            }
        }
    }
    EXPECT_EQ(0u, differing);
}

// A plane receding from the focus at the bottom row to far behind it at the top, its colour
// changing with its depth: the occlusion groups cut it into bands, but nothing hides any of it.
TEST_F(NativeZDefocusTest, FillBehindLeavesARecedingPlaneAlone)
{
    NodePtr plane = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    ASSERT_TRUE(bool(plane));
    ASSERT_TRUE(setKnobValues(plane, kRampParamPoint0, { 0., (double)kWindow.y1 }));
    ASSERT_TRUE(setKnobValues(plane, kRampParamPoint1, { 0., (double)kWindow.y2 }));
    ASSERT_TRUE(setKnobValues(plane, kRampParamColor0, { 0.9, 0.2, 0.1, 1. }));
    ASSERT_TRUE(setKnobValues(plane, kRampParamColor1, { 0.1, 0.4, 0.9, 0.4 }));
    NodePtr zdefocus = makeZDefocus(plane, std::string(kNatronColorViewRGBA) + ".A", 1., 30.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 30. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 8. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kEdgeModeParam, std::string("stretch")));

    RenderedPlane off;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &off));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { 1. }));
    RenderedPlane on;
    ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &on));
    float largest = 0.f;
    for (int y = kWindow.y1; y < kWindow.y2; ++y) {
        for (int x = kWindow.x1; x < kWindow.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
                largest = std::max(largest, std::abs(pixelAt(on, x, y, c) - pixelAt(off, x, y, c)));
            }
        }
    }
    EXPECT_LT(largest, 1e-5f);
}

// The edge split and the fill read past each pixel, so a part of the image renders as the whole does.
TEST_F(NativeZDefocusTest, EdgeSplitAndFillAreRegionIndependent)
{
    NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    setParitySourceExtraLayer(source, true);
    NodePtr zdefocus = makeZDefocus(source, std::string(kParitySourceExtraLayerID) + ".R", 0.5, 12.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 20. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 8. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightGain, { 3. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamHighlightThreshold, { 0.4 }));

    const char* const modes[] = { kZDefocusParamEdgeSplitSnap, kZDefocusParamEdgeSplitUnmix, kZDefocusParamEdgeSplitOff, kZDefocusParamEdgeSplitUnmix };
    const double fills[] = { 0., 0., 1., 1. };
    const RectI windows[] = { RectI(10, 7, 37, 29), RectI(0, 0, 9, 48), RectI(50, 40, 64, 48), RectI(31, 23, 32, 24) };
    for (int config = 0; config < 4; ++config) {
        ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamEdgeSplit, std::string(modes[config])));
        ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamFillBehind, { fills[config] }));
        RenderedPlane full;
        ASSERT_TRUE(renderRGBA(zdefocus, kWindow, &full));
        for (const RectI& window : windows) {
            RenderedPlane part;
            ASSERT_TRUE(renderRGBA(zdefocus, window, &part));
            std::size_t differing = 0;
            for (int y = window.y1; y < window.y2; ++y) {
                for (int x = window.x1; x < window.x2; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        if (pixelAt(part, x, y, c) != pixelAt(full, x, y, c)) {
                            ++differing;
                        }
                    }
                }
            }
            EXPECT_EQ(0u, differing) << modes[config] << " fill " << fills[config] << " " << window.x1 << "," << window.y1 << " " << window.x2 << "," << window.y2;
        }
    }
}

// A new node cuts its slices by Auto at the Hybrid step, with Edge Split on Unmix and Fill Behind on.
TEST_F(NativeZDefocusTest, DefaultsAreAutoLayersWithUnmixAndFill)
{
    NodePtr zdefocus = makeZDefocus(NodePtr(), std::string(kNatronColorViewRGBA) + ".A", 1., 10., true);
    ASSERT_TRUE(bool(zdefocus));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
    EXPECT_EQ(0, params.layers);
    EXPECT_TRUE(params.autoLayerStep == ZDefocusAutoLayerStep::Hybrid);
    EXPECT_TRUE(params.edgeSplit == ZDefocusEdgeSplitMode::Unmix);
    EXPECT_TRUE(params.fillBehind);

    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 1. }));
    EXPECT_EQ(2, effect->getParams(kTime, ViewIdx(0)).layers);
}

// Each Auto Layer Step's slices per side of focus, by the side's largest blur radius in pixels.
TEST(NativeZDefocusAutoLayersTest, SliceCountsFollowTheStepRule)
{
    const ZDefocusAutoLayerStep hybrid = ZDefocusAutoLayerStep::Hybrid;
    const ZDefocusAutoLayerStep absolute = ZDefocusAutoLayerStep::Absolute;
    const ZDefocusAutoLayerStep relative = ZDefocusAutoLayerStep::Relative;

    EXPECT_EQ(0, ZDefocus::autoSliceCount(hybrid, 0.));
    EXPECT_EQ(1, ZDefocus::autoSliceCount(absolute, 0.4));
    EXPECT_EQ(1, ZDefocus::autoSliceCount(relative, 1.));
    EXPECT_EQ(16, ZDefocus::autoSliceCount(hybrid, 16.));
    EXPECT_EQ(16, ZDefocus::autoSliceCount(absolute, 16.));
    // 16 + ln(8) / ln(1.05) = 58.6 and 16 + ln(16) / ln(1.05) = 72.8.
    EXPECT_EQ(59, ZDefocus::autoSliceCount(hybrid, 128.));
    EXPECT_EQ(73, ZDefocus::autoSliceCount(hybrid, 256.));
    EXPECT_EQ(128, ZDefocus::autoSliceCount(absolute, 128.));
    // 1 + ln(128) / ln(1.05) = 100.4.
    EXPECT_EQ(101, ZDefocus::autoSliceCount(relative, 128.));
    EXPECT_EQ(ZDefocus::kMaxAutoSlicesPerSide, ZDefocus::autoSliceCount(absolute, 1000.));
}

// Auto's slices on a side rise to the side's largest circle of confusion, each at most a pixel of
// radius or 5% of the radius past the one before, whichever is more, and only Hybrid's and
// Relative's ever more than a pixel.
TEST(NativeZDefocusAutoLayersTest, SlicesAreNoFartherApartThanTheStep)
{
    const double radiusPerCoc = 0.5;
    for (ZDefocusAutoLayerStep step : { ZDefocusAutoLayerStep::Hybrid, ZDefocusAutoLayerStep::Absolute, ZDefocusAutoLayerStep::Relative }) {
        for (double radius : { 0.7, 3., 16., 40., 128., 250. }) {
            SCOPED_TRACE(std::to_string((int)step) + " at " + std::to_string(radius));
            const double side = radius / radiusPerCoc;
            const std::vector<double> cocs = ZDefocus::autoSideCocs(step, side, radiusPerCoc);
            ASSERT_EQ((std::size_t)ZDefocus::autoSliceCount(step, radius), cocs.size());
            EXPECT_DOUBLE_EQ(side, cocs.back());
            double previous = 0.;
            for (double coc : cocs) {
                const double r = coc * radiusPerCoc;
                ASSERT_GT(r, previous);
                const double allowed = (step == ZDefocusAutoLayerStep::Absolute) ? previous + 1. : std::max(previous + 1., previous * (1. + ZDefocus::kAutoRelativeStep));
                EXPECT_LE(r, allowed + 1e-9) << "after " << previous;
                previous = r;
            }
        }
    }
}

// Auto places its slices at the same circles of confusion at every render scale, only their
// kernels shrinking with it, and one side's count follows that side's largest blur radius.
TEST_F(NativeZDefocusTest, AutoSlicesAreTheSameAtEveryRenderScale)
{
    NodePtr zdefocus = makeZDefocus(NodePtr(), std::string(kNatronColorViewRGBA) + ".A", 0.5, 60., true);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 60. }));
    ZDefocus* effect = dynamic_cast<ZDefocus*>(zdefocus->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const ZDefocusParams params = effect->getParams(kTime, ViewIdx(0));
    ASSERT_EQ(0, params.layers);
    const DepthOfField dof(params.dof);

    PassContext full;
    full.scale = RenderScale::fromMipmapLevel(0);
    full.pixelAspectRatio = 1.;
    PassContext half = full;
    half.scale = RenderScale::fromMipmapLevel(1);
    const std::vector<ZDefocusSlice> atFull = ZDefocus::slices(params, full);
    const std::vector<ZDefocusSlice> atHalf = ZDefocus::slices(params, half);
    // A kernel's radius in canonical pixels per unit of circle of confusion, its diameter.
    const double radiusOfCoc = 0.5;
    const int nFront = ZDefocus::autoSliceCount(params.autoLayerStep, dof.frontMax() * radiusOfCoc);
    const int nBack = ZDefocus::autoSliceCount(params.autoLayerStep, dof.backMax() * radiusOfCoc);
    ASSERT_GT(nFront + nBack, 0);
    ASSERT_EQ((std::size_t)(nFront + 1 + nBack), atFull.size());
    ASSERT_EQ(atFull.size(), atHalf.size());
    EXPECT_EQ(0., atFull[(std::size_t)nFront].coc);
    for (std::size_t k = 0; k < atFull.size(); ++k) {
        EXPECT_DOUBLE_EQ(atFull[k].coc, atHalf[k].coc) << k;
        EXPECT_NEAR(atFull[k].radiusX / 2., atHalf[k].radiusX, 1e-9) << k;
        EXPECT_NEAR(atFull[k].radiusY / 2., atHalf[k].radiusY, 1e-9) << k;
        if (k > 0) {
            EXPECT_LT(atFull[k - 1].coc, atFull[k].coc) << k;
        }
    }
}

/**
 * A bright line across a depth ramp from in front of the focus at the left to behind it at the
 * right, each column's blur radius its distance in pixels from the middle: Auto at the Hybrid step
 * renders every row within 1% L1 of Auto at the Absolute step, whose 129 slices sit a pixel of
 * radius apart as 128 layers' would, and the red along the line keeps the dense render's slope,
 * with no step where Hybrid's slices are 5% apart.
 **/
TEST_F(NativeZDefocusTest, AutoLayersMatchADenseRenderOnAHighlightRamp)
{
    const int width = 128;
    const int height = 40;
    const int line = 20;
    setFormat(width, height);
    const RectI window(0, 0, width, height);

    // Inverse distance from 2 to 0, focused at 1 with a Size of 128: coc = 128 (1 - depth).
    NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    ASSERT_TRUE(bool(ramp));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint0, { 0., 0. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamPoint1, { (double)width, 0. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamColor0, { 0., 0., 0., 2. }));
    ASSERT_TRUE(setKnobValues(ramp, kRampParamColor1, { 0., 0., 0., 0. }));
    NodePtr highlight = makeConstant(RectI(0, line, width, line + 1), { 4., 4., 4., 0. });
    ASSERT_TRUE(bool(highlight));
    setBlackOutside(highlight, true);
    NodePtr plus = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
    ASSERT_TRUE(bool(plus));
    ASSERT_TRUE(setKnobValue(plus, kNativeMergeParamOperation, std::string("plus")));
    connectNodes(ramp, plus, 0, true);
    connectNodes(highlight, plus, 1, true);

    NodePtr zdefocus = makeZDefocus(plus, std::string(kNatronColorViewRGBA) + ".A", 1., 128.);
    ASSERT_TRUE(bool(zdefocus));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 128. }));
    ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamLayers, { 0. }));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamAutoLayerStep, std::string(kZDefocusParamAutoLayerStepAbsolute)));
    RenderedPlane dense;
    ASSERT_TRUE(renderRGBA(zdefocus, window, &dense));
    ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamAutoLayerStep, std::string(kZDefocusParamAutoLayerStepHybrid)));
    RenderedPlane hybrid;
    ASSERT_TRUE(renderRGBA(zdefocus, window, &hybrid));

    std::vector<double> rowSums((std::size_t)height, 0.);
    std::vector<double> rowDiffs((std::size_t)height, 0.);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            for (int c = 0; c < 3; ++c) {
                rowSums[(std::size_t)y] += std::abs((double)pixelAt(dense, x, y, c));
                rowDiffs[(std::size_t)y] += std::abs((double)pixelAt(hybrid, x, y, c) - (double)pixelAt(dense, x, y, c));
            }
        }
    }
    const double brightest = *std::max_element(rowSums.begin(), rowSums.end());
    ASSERT_GT(brightest, 0.);
    for (int y = 0; y < height; ++y) {
        if (rowSums[(std::size_t)y] < 0.01 * brightest) {
            continue;
        }
        EXPECT_LE(rowDiffs[(std::size_t)y], 0.01 * rowSums[(std::size_t)y]) << "row " << y;
    }

    // Past Hybrid's 16 pixel knee, where its slices thin out. Slices off whole pixels of radius cut
    // their discs' edges at other fractions of a pixel than Absolute's do, which alternates the
    // line's slope from pixel to pixel around the dense one even where Hybrid slices more densely;
    // a 1 2 1 filter cancels that alternation and keeps a step a slice spacing of 2 px or more
    // leaves.
    const auto radiusAt = [width](int x) {
        return std::abs(x + 0.5 - width / 2.);
    };
    const auto smoothed = [line](const RenderedPlane& plane,
                                 int x) {
        return 0.25 * (double)pixelAt(plane, x - 1, line, 0) + 0.5 * (double)pixelAt(plane, x, line, 0) + 0.25 * (double)pixelAt(plane, x + 1, line, 0);
    };
    double denseSlope = 0.;
    double slopeError = 0.;
    int worst = -1;
    int compared = 0;
    for (int x = 1; x + 2 < width; ++x) {
        if ((radiusAt(x - 1) < 17.) || (radiusAt(x + 2) < 17.)) {
            continue;
        }
        const double d = smoothed(dense, x + 1) - smoothed(dense, x);
        const double h = smoothed(hybrid, x + 1) - smoothed(hybrid, x);
        denseSlope = std::max(denseSlope, std::abs(d));
        if (std::abs(h - d) > slopeError) {
            slopeError = std::abs(h - d);
            worst = x;
        }
        ++compared;
    }
    ASSERT_GT(compared, 0);
    ASSERT_GT(denseSlope, 0.);
    std::printf("Hybrid slope error %.6f at x %d (radius %.1f), dense slope up to %.6f\n", slopeError, worst, worst >= 0 ? radiusAt(worst) : 0., denseSlope);
    EXPECT_LE(slopeError, 0.1 * denseSlope);
}

namespace {

// Turns ZDefocus's tile skipping off while it lives, and back on whatever the test does.
struct NoTileSkipping {
    NoTileSkipping()
    {
        ZDefocus::setTileSkipping(false);
    }

    ~NoTileSkipping()
    {
        ZDefocus::setTileSkipping(true);
    }
};

// What neededTiles() should give: each tile whose pixels read, at any offset of reach, a pixel of
// an occupied tile, clamped into the image under Stretch and skipped past it under Black.
ZDefocusTileMask
neededByEveryPixel(const ZDefocusTileMask& occupied,
                   const ZDefocusReach& reach,
                   EdgeMode edgeMode)
{
    ZDefocusTileMask needed;
    needed.reset(occupied.tile, occupied.width, occupied.height, 0);
    for (int y = 0; y < occupied.height; ++y) {
        for (int x = 0; x < occupied.width; ++x) {
            bool reads = false;
            for (int dy = reach.y0; !reads && (dy <= reach.y1); ++dy) {
                for (int dx = reach.x0; !reads && (dx <= reach.x1); ++dx) {
                    int sx = x + dx;
                    int sy = y + dy;
                    if (edgeMode == EdgeMode::Stretch) {
                        sx = std::clamp(sx, 0, occupied.width - 1);
                        sy = std::clamp(sy, 0, occupied.height - 1);
                    } else if ((sx < 0) || (sy < 0) || (sx >= occupied.width) || (sy >= occupied.height)) {
                        continue;
                    }
                    reads = occupied.at(sx / occupied.tile, sy / occupied.tile);
                }
            }
            if (reads) {
                needed.bits[(std::size_t)(y / occupied.tile) * (std::size_t)occupied.columns + (std::size_t)(x / occupied.tile)] = 1;
            }
        }
    }

    return needed;
}

} // anon namespace

// The tiles a gather needs are those whose pixels read an occupied tile, at the edges as each
// edge mode reads, for reaches that stay inside the image and ones that lie wholly past it.
TEST(NativeZDefocusTilesTest, NeededTilesAreThoseThatReadAnOccupiedTile)
{
    uint32_t state = 12345u;
    const auto next = [&state](int n) {
        state = state * 1664525u + 1013904223u;

        return (int)((state >> 8) % (uint32_t)n);
    };
    for (int trial = 0; trial < 80; ++trial) {
        ZDefocusTileMask occupied;
        occupied.reset(8, 17 + next(20), 9 + next(20), 0);
        for (unsigned char& bit : occupied.bits) {
            bit = (next(5) == 0) ? 1 : 0;
        }
        ZDefocusReach reach;
        reach.x0 = next(50) - 35;
        reach.x1 = reach.x0 + next(10);
        reach.y0 = next(50) - 15;
        reach.y1 = reach.y0 + next(10);
        for (EdgeMode mode : { EdgeMode::Black, EdgeMode::Stretch }) {
            ZDefocusTileMask needed;
            ZDefocus::neededTiles(occupied, reach, mode, &needed);
            const ZDefocusTileMask expected = neededByEveryPixel(occupied, reach, mode);
            ASSERT_EQ(expected.bits.size(), needed.bits.size());
            EXPECT_TRUE(expected.bits == needed.bits) << "trial " << trial << " stretch " << (mode == EdgeMode::Stretch);
        }
    }

    // A reach wholly past the top reads nothing under Black, and the top row under Stretch.
    ZDefocusTileMask occupied;
    occupied.reset(8, 32, 24, 0);
    occupied.bits[2 * 4 + 1] = 1;
    ZDefocusReach above;
    above.x0 = above.x1 = 0;
    above.y0 = above.y1 = 30;
    ZDefocusTileMask needed;
    ZDefocus::neededTiles(occupied, above, EdgeMode::Black, &needed);
    EXPECT_EQ(0, std::count(needed.bits.begin(), needed.bits.end(), 1));
    ZDefocus::neededTiles(occupied, above, EdgeMode::Stretch, &needed);
    EXPECT_EQ(3, std::count(needed.bits.begin(), needed.bits.end(), 1));
    EXPECT_TRUE(needed.at(1, 0) && needed.at(1, 1) && needed.at(1, 2));

    // A gather of no runs reads nothing.
    ZDefocus::neededTiles(occupied, ZDefocus::runsReach(std::vector<BokehRun>()), EdgeMode::Stretch, &needed);
    EXPECT_EQ(0, std::count(needed.bits.begin(), needed.bits.end(), 1));
}

// runsReach() is what bokehGatherRow() reads: a lone source pixel reaches exactly the output
// pixels the reach's offsets put it under.
TEST(NativeZDefocusTilesTest, RunsReachIsWhatTheGatherReads)
{
    const std::vector<BokehRun> runs = { BokehRun { 2, -3, 4, 0.5f }, BokehRun { -1, 1, 2, 0.25f } };
    const ZDefocusReach reach = ZDefocus::runsReach(runs);
    const int width = 24;
    const int height = 16;
    const int sx = 11;
    const int sy = 7;
    std::vector<float> source((std::size_t)width * height, 0.f);
    source[(std::size_t)sy * width + sx] = 1.f;
    std::vector<double> tables((std::size_t)(width + 1) * height);
    for (int y = 0; y < height; ++y) {
        bokehPrefixRow(source.data() + (std::size_t)y * width, width, tables.data() + (std::size_t)y * (width + 1));
    }
    std::vector<double> acc(width);
    std::vector<float> row(width);
    for (int y = 0; y < height; ++y) {
        bokehGatherRow(tables.data(), width, height, runs, y, 0, width, EdgeMode::Black, acc.data(), row.data());
        for (int x = 0; x < width; ++x) {
            const bool within = (sx - x >= reach.x0) && (sx - x <= reach.x1) && (sy - y >= reach.y0) && (sy - y <= reach.y1);
            if (!within) {
                EXPECT_EQ(0.f, row[x]) << x << "," << y;
            }
        }
    }
    EXPECT_EQ(-2, reach.x0);
    EXPECT_EQ(3, reach.x1);
    EXPECT_EQ(-2, reach.y0);
    EXPECT_EQ(1, reach.y1);
}

// The seeds, the flood and the fill kept within the flood's reach of the holes' bounds give the
// fill of the whole window, whatever the buffers held before.
TEST(NativeZDefocusFillTest, FillBoundedToTheHolesMatchesTheWholeWindow)
{
    const int width = 72;
    const int height = 54;
    const std::size_t pixels = (std::size_t)width * height;
    std::vector<float> hole(pixels, 0.f);
    std::vector<float> weight(pixels, 0.f);
    std::vector<float> reach(pixels, 0.f);
    std::vector<float> radius(pixels, 3.f);
    uint32_t state = 777u;
    const auto unit = [&state]() {
        state = state * 1664525u + 1013904223u;

        return (float)(state >> 8) / (float)(1u << 24);
    };
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = (std::size_t)y * width + x;
            weight[i] = (x < 40) ? 0.4f + 0.6f * unit() : 0.f;
            hole[i] = ((x >= 30) && (x < 44) && (y >= 20) && (y < 31)) ? unit() : 0.f;
            reach[i] = -2.f - 6.f * unit();
            radius[i] = 1.f + 4.f * unit();
        }
    }
    const std::vector<int> steps = ZDefocusFill::floodSteps(12.);

    // The whole window.
    std::vector<int32_t> flood[2] = { std::vector<int32_t>(pixels), std::vector<int32_t>(pixels) };
    for (int y = 0; y < height; ++y) {
        ZDefocusFill::seedRow(hole.data(), weight.data(), width, height, y, flood[0].data());
    }
    for (std::size_t i = 0; i < steps.size(); ++i) {
        for (int y = 0; y < height; ++y) {
            ZDefocusFill::floodRow(flood[i % 2].data(), width, height, y, steps[i], flood[(i + 1) % 2].data());
        }
    }
    std::vector<int32_t> seed(pixels);
    std::vector<float> scale(pixels);
    for (int y = 0; y < height; ++y) {
        ZDefocusFill::fillRow(hole.data(), weight.data(), reach.data(), radius.data(), flood[steps.size() % 2].data(), width, y, seed.data(), scale.data());
    }

    // Within reach of the holes alone, over buffers holding a seed that is not the nearest.
    int box[4] = { width, height, 0, 0 };
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = (std::size_t)y * width + x;
            if (ZDefocusFill::isHole(hole[i], weight[i])) {
                box[0] = std::min(box[0], x);
                box[1] = std::min(box[1], y);
                box[2] = std::max(box[2], x + 1);
                box[3] = std::max(box[3], y + 1);
            }
        }
    }
    ASSERT_LT(box[0], box[2]);
    const auto span = [&](int y, int margin, int* x1, int* x2) {
        if ((y < box[1] - margin) || (y >= box[3] + margin)) {
            return false;
        }
        *x1 = std::max(0, box[0] - margin);
        *x2 = std::min(width, box[2] + margin);

        return *x1 < *x2;
    };
    std::vector<int32_t> bounded[2] = { std::vector<int32_t>(pixels, 5), std::vector<int32_t>(pixels, 5) };
    for (int y = 0; y < height; ++y) {
        int x1 = 0;
        int x2 = 0;
        if (span(y, ZDefocusFill::floodReach(steps), &x1, &x2)) {
            ZDefocusFill::seedRow(hole.data(), weight.data(), width, height, y, x1, x2, bounded[0].data());
        }
    }
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const int margin = ZDefocusFill::floodReach(std::vector<int>(steps.begin() + i + 1, steps.end()));
        for (int y = 0; y < height; ++y) {
            int x1 = 0;
            int x2 = 0;
            if (span(y, margin, &x1, &x2)) {
                ZDefocusFill::floodRow(bounded[i % 2].data(), width, height, y, steps[i], x1, x2, bounded[(i + 1) % 2].data());
            }
        }
    }
    std::vector<int32_t> boundedSeed(pixels, -1);
    std::vector<float> boundedScale(pixels, 0.f);
    for (int y = 0; y < height; ++y) {
        int x1 = 0;
        int x2 = 0;
        if (span(y, 0, &x1, &x2)) {
            ZDefocusFill::fillRow(hole.data(), weight.data(), reach.data(), radius.data(), bounded[steps.size() % 2].data(), width, y, x1, x2, boundedSeed.data(), boundedScale.data());
        }
    }
    std::size_t filled = 0;
    for (std::size_t i = 0; i < pixels; ++i) {
        EXPECT_EQ(seed[i], boundedSeed[i]) << i;
        EXPECT_EQ(std::bit_cast<uint32_t>(scale[i]), std::bit_cast<uint32_t>(boundedScale[i])) << i;
        filled += (seed[i] >= 0) ? 1 : 0;
    }
    EXPECT_GT(filled, 0u) << "the case fills something";
}

namespace {

/**
 * Renders zdefocus over the window with tile skipping on and off, and expects the same bits;
 * label names the case.
 **/
void
expectTileSkippingIsExact(const NodePtr& zdefocus,
                          const RectI& window,
                          const std::string& label)
{
    RenderedPlane skipped;
    ASSERT_TRUE(renderRGBA(zdefocus, window, &skipped)) << label;
    RenderedPlane everywhere;
    {
        NoTileSkipping off;
        ASSERT_TRUE(renderRGBA(zdefocus, window, &everywhere)) << label;
    }
    ASSERT_EQ(everywhere.pixels.size(), skipped.pixels.size()) << label;
    std::size_t differing = 0;
    for (std::size_t i = 0; i < skipped.pixels.size(); ++i) {
        differing += (std::bit_cast<uint32_t>(skipped.pixels[i]) != std::bit_cast<uint32_t>(everywhere.pixels[i])) ? 1 : 0;
    }
    EXPECT_EQ(0u, differing) << label;
}

} // anon namespace

// Skipping the kernels and gathers of tiles a slice spreads nothing to leaves every bit of the
// output as gathering everywhere does: for the thin lens's kernels at either edge mode, with
// Edge Split and Fill Behind, with the cat-eye and chromatic aberration, and through a traced lens.
TEST_F(NativeZDefocusTest, TileSkippingIsBitIdentical)
{
    const int width = 224;
    const int height = 160;
    setFormat(width, height);
    const RectI format(0, 0, width, height);
    // Depth in alpha: a far background, then small boxes just behind, just in front of and far in
    // front of the focus, and a lone highlight, each slice holding only a few tiles.
    NodePtr source = makeConstant(format, { 0.2, 0.4, 0.6, 2. });
    source = makeBoxOver(source, RectI(20, 18, 52, 40), { 0.9, 0.7, 0.2, 0.52 });
    source = makeBoxOver(source, RectI(150, 30, 176, 70), { 0.1, 0.8, 0.5, 0.48 });
    source = makeBoxOver(source, RectI(90, 100, 120, 130), { 3., 2., 1., 0.3 });
    source = makeBoxOver(source, RectI(200, 140, 201, 141), { 8., 8., 8., 0.1 });
    ASSERT_TRUE(bool(source));
    const RectI windows[] = { format, RectI(60, 50, 170, 150) };

    for (const char* edge : { "black", "stretch" }) {
        for (const char* type : { kZDefocusParamKernelTypeDisc, kZDefocusParamKernelTypeBlades }) {
            NodePtr zdefocus = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 0.5, 14.);
            ASSERT_TRUE(bool(zdefocus));
            ASSERT_TRUE(setKnobValues(zdefocus, kZDefocusParamMaxSize, { 24. }));
            ASSERT_TRUE(setKnobValue(zdefocus, kZDefocusParamKernelType, std::string(type)));
            ASSERT_TRUE(setKnobValue(zdefocus, kEdgeModeParam, std::string(edge)));
            for (const RectI& window : windows) {
                expectTileSkippingIsExact(zdefocus, window, std::string(edge) + " " + type);
            }
        }
    }

    NodePtr shipping = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 0.5, 14., true);
    ASSERT_TRUE(bool(shipping));
    ASSERT_TRUE(setKnobValues(shipping, kZDefocusParamMaxSize, { 24. }));
    for (const RectI& window : windows) {
        expectTileSkippingIsExact(shipping, window, "edge split and fill");
    }

    NodePtr catEye = makeZDefocus(source, std::string(kNatronColorViewRGBA) + ".A", 0.5, 14.);
    ASSERT_TRUE(bool(catEye));
    ASSERT_TRUE(setKnobValues(catEye, kBokehParamCatEye, { 1. }));
    ASSERT_TRUE(setKnobValues(catEye, kBokehParamChromaticAberration, { 0.5 }));
    for (const RectI& window : windows) {
        expectTileSkippingIsExact(catEye, window, "cat-eye");
    }

    // The same boxes in metres, the background far behind the 10 m focus.
    NodePtr metres = makeConstant(format, { 0.2, 0.4, 0.6, 40. });
    metres = makeBoxOver(metres, RectI(20, 18, 52, 40), { 0.9, 0.7, 0.2, 12. });
    metres = makeBoxOver(metres, RectI(150, 30, 176, 70), { 0.1, 0.8, 0.5, 3. });
    metres = makeBoxOver(metres, RectI(90, 100, 120, 130), { 3., 2., 1., 0.5 });
    metres = makeBoxOver(metres, RectI(200, 140, 201, 141), { 8., 8., 8., 0.3 });
    ASSERT_TRUE(bool(metres));
    NodePtr traced = makeZDefocus(metres, std::string(kNatronColorViewRGBA) + ".A", 10., 0.);
    ASSERT_TRUE(bool(traced));
    ASSERT_TRUE(setTracedDoubleGauss(traced));
    for (const RectI& window : windows) {
        expectTileSkippingIsExact(traced, window, "traced");
    }
    EXPECT_TRUE(persistentMessage(traced).isEmpty()) << persistentMessage(traced).toStdString();
}
