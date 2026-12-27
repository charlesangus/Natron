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
#include <chrono>
#include <cmath>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "BaseTest.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "NativeShapeTestSupport.h"
#include "RenderBothWays.h"

#include "Engine/AbortPollHook.h"
#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Keyer/ScreenPlate.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const int kWidth = 128;
const int kHeight = 64;

// The screen: a blue ramp along x, linear so that a symmetric blur of it is the local value.
const double kScreenLeft[4] = { 0.10, 0.20, 0.60, 1. };
const double kScreenRight[4] = { 0.12, 0.24, 0.70, 1. };

// The foreground disc, centred on (64, 32), whose screen channel never leads.
const double kDiscColor[4] = { 0.8, 0.3, 0.1, 1. };
const int kDiscCentreX = 64;
const int kDiscCentreY = 32;
const int kDiscRadius = 8;

double
distanceToCentre(int x,
                 int y)
{
    const double dx = x + 0.5 - kDiscCentreX;
    const double dy = y + 0.5 - kDiscCentreY;

    return std::sqrt(dx * dx + dy * dy);
}

std::list<ImageLayerDesc>
rgba()
{
    return std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents());
}

// node over window as the viewer asks for it, under abortInfo, bypassing every cache.
EffectInstance::RenderRoIRetCode
renderAbortable(const NodePtr& node,
                const RectI& window,
                const AbortableRenderInfoPtr& abortInfo)
{
    const double time = NativeShapeTest::kTime;
    ParallelRenderArgsSetter frameArgs(time,
                                       ViewIdx(0),
                                       true /*isRenderUserInteraction*/,
                                       false /*isSequential*/,
                                       abortInfo,
                                       node,
                                       0 /*textureIndex*/,
                                       node->getApp()->getTimeLine().get(),
                                       NodePtr(),
                                       false /*isAnalysis*/,
                                       false /*draftMode*/,
                                       RenderStatsPtr());
    const EffectInstancePtr effect = node->getEffectInstance();
    const RectD canonicalWindow = window.toCanonical_noClipping(0, 1.);
    FrameRequestMap request;

    if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0, canonicalWindow, node, request) == eStatusFailed) {
        return abortInfo->isAborted() ? EffectInstance::eRenderRoIRetCodeAborted : EffectInstance::eRenderRoIRetCodeFailed;
    }
    frameArgs.updateNodesRequest(request);
    EffectInstance::RenderRoIArgs args(time,
                                       RenderScale::identity,
                                       0 /*mipmapLevel*/,
                                       ViewIdx(0),
                                       true /*byPassCache*/,
                                       window,
                                       RectD(),
                                       rgba(),
                                       eImageBitDepthFloat,
                                       false /*calledFromGetImage*/,
                                       0 /*caller*/,
                                       eStorageModeRAM,
                                       time);
    std::map<ImageLayerDesc, ImagePtr> planes;

    return effect->renderRoI(args, &planes);
}

// Counts the units of the render's band loop and, from abortAtUnit on, aborts the render once.
struct BandProbe {
    std::mutex mutex;
    AbortableRenderInfoPtr abortInfo;
    int abortAtUnit = -1;
    int units = 0;
    bool fired = false;
    std::chrono::steady_clock::time_point abortedAt;
};

class BandProbeScope {
public:
    explicit BandProbeScope(const std::shared_ptr<BandProbe>& probe)
    {
        AbortPollHook::setForTesting([probe](const char* loop) {
            if (std::string(loop) != kScreenPlateAbortPollLoop) {
                return;
            }
            std::lock_guard<std::mutex> l(probe->mutex);
            ++probe->units;
            if (!probe->abortInfo || probe->fired || (probe->units < probe->abortAtUnit)) {
                return;
            }
            probe->fired = true;
            probe->abortedAt = std::chrono::steady_clock::now();
            probe->abortInfo->setAborted();
        });
    }

    ~BandProbeScope()
    {
        AbortPollHook::setForTesting(AbortPollHook::Callback());
    }

    BandProbeScope(const BandProbeScope&) = delete;
    BandProbeScope& operator=(const BandProbeScope&) = delete;
};

} // namespace

class NativeScreenPlateTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        AbortPollHook::setForTesting(AbortPollHook::Callback());
        BaseTest::TearDown();
    }

    NodePtr makePlate(const NodePtr& source)
    {
        NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_SCREENPLATE), PLUGIN_MAJOR_NATRON_SCREENPLATE);

        EXPECT_TRUE(NativeShapeTest::isNative(plate));
        if (plate && source) {
            connectNodes(source, plate, kScreenPlateInputSource, true);
        }

        return plate;
    }

    NodePtr makeScreen(int width)
    {
        NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);

        EXPECT_TRUE(bool(ramp));
        if (ramp) {
            EXPECT_TRUE(setKnobValue(ramp, kRampParamFalloff, "linear"));
            EXPECT_TRUE(setKnobValues(ramp, kRampParamPoint0, { 0., kHeight / 2. }));
            EXPECT_TRUE(setKnobValues(ramp, kRampParamPoint1, { (double)width, kHeight / 2. }));
            EXPECT_TRUE(setKnobValues(ramp, kRampParamColor0, std::vector<double>(kScreenLeft, kScreenLeft + 4)));
            EXPECT_TRUE(setKnobValues(ramp, kRampParamColor1, std::vector<double>(kScreenRight, kScreenRight + 4)));
        }

        return ramp;
    }

    // The disc over the screen.
    NodePtr makeShot(const NodePtr& screen)
    {
        NodePtr disc = createNode(QString::fromUtf8(PLUGINID_NATRON_RADIAL), PLUGIN_MAJOR_NATRON_RADIAL);
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);

        EXPECT_TRUE(bool(disc) && bool(merge));
        if (!disc || !merge) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValue(disc, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
        EXPECT_TRUE(setKnobValues(disc, kNativeGeneratorParamBottomLeft, { (double)(kDiscCentreX - kDiscRadius), (double)(kDiscCentreY - kDiscRadius) }));
        EXPECT_TRUE(setKnobValues(disc, kNativeGeneratorParamSize, { 2. * kDiscRadius, 2. * kDiscRadius }));
        EXPECT_TRUE(setKnobValues(disc, kRadialParamSoftness, { 0. }));
        EXPECT_TRUE(setKnobValues(disc, kRadialParamColor0, { 0., 0., 0., 0. }));
        EXPECT_TRUE(setKnobValues(disc, kRadialParamColor1, std::vector<double>(kDiscColor, kDiscColor + 4)));
        EXPECT_TRUE(setKnobValue(merge, kNativeMergeParamOperation, "over"));
        connectNodes(screen, merge, 0, true);
        connectNodes(disc, merge, 1, true);

        return merge;
    }

    void setPlate(const NodePtr& plate,
                  double size,
                  double erode,
                  double patchBlack,
                  bool filter)
    {
        ASSERT_TRUE(setKnobValues(plate, kScreenPlateParamSize, { size }));
        ASSERT_TRUE(setKnobValues(plate, kScreenPlateParamErode, { erode }));
        ASSERT_TRUE(setKnobValues(plate, kScreenPlateParamPatchBlack, { patchBlack }));
        ASSERT_TRUE(setKnobValues(plate, kScreenPlateParamFilter, { filter ? 1. : 0. }));
    }
};

TEST_F(NativeScreenPlateTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_SCREENPLATE, PLUGIN_MAJOR_NATRON_SCREENPLATE, "ScreenPlate");
}

TEST_F(NativeScreenPlateTest, ControlsInputsAndDefaults)
{
    NodePtr node = makePlate(NodePtr());
    ASSERT_TRUE(bool(node));

    EffectInstancePtr effect = node->getEffectInstance();
    ASSERT_EQ(3, effect->getNInputs());
    EXPECT_EQ("Source", effect->getInputLabel(kScreenPlateInputSource));
    EXPECT_EQ("Inside Mask", effect->getInputLabel(kScreenPlateInputInsideMask));
    EXPECT_EQ("Mask", effect->getInputLabel(kScreenPlateInputMask));
    EXPECT_FALSE(effect->isInputOptional(kScreenPlateInputSource));
    EXPECT_TRUE(effect->isInputOptional(kScreenPlateInputInsideMask));
    EXPECT_FALSE(effect->isInputMask(kScreenPlateInputInsideMask));
    EXPECT_TRUE(effect->isInputOptional(kScreenPlateInputMask));
    EXPECT_TRUE(effect->isInputMask(kScreenPlateInputMask));
    EXPECT_TRUE(bool(node->getKnobByName(kOfxMixParamName)));
    EXPECT_TRUE(bool(node->getKnobByName(kOfxMaskInvertParamName)));
    EXPECT_TRUE(bool(node->getKnobByName("enableMask_Mask")));

    KnobChoicePtr screenType = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kScreenPlateParamScreenType));
    ASSERT_TRUE(bool(screenType));
    EXPECT_EQ("blue", screenType->getEntry(screenType->getValue()).id);
    EXPECT_EQ("Screen Type", screenType->getLabel());

    KnobBoolPtr filter = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kScreenPlateParamFilter));
    ASSERT_TRUE(bool(filter));
    EXPECT_TRUE(filter->getValue());
    EXPECT_EQ("Filter", filter->getLabel());

    const struct {
        const char* name;
        const char* label;
        double value;
    } doubles[] = {
        { kScreenPlateParamSize, "Size", 10. },
        { kScreenPlateParamErode, "Erode", 0. },
        { kScreenPlateParamPatchBlack, "Patch Black", 0. },
        { kScreenPlateParamLevel, "Level", 1. },
    };
    for (const auto& d : doubles) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(d.name));
        ASSERT_TRUE(bool(knob)) << d.name;
        EXPECT_EQ(d.value, knob->getValue()) << d.name;
        EXPECT_EQ(d.label, knob->getLabel()) << d.name;
    }
    const struct {
        const char* name;
        const char* label;
        double value;
    } colors[] = {
        { kScreenPlateParamDarks, "Darks", 0. },
        { kScreenPlateParamLights, "Lights", 1. },
    };
    for (const auto& c : colors) {
        KnobColorPtr knob = std::dynamic_pointer_cast<KnobColor>(node->getKnobByName(c.name));
        ASSERT_TRUE(bool(knob)) << c.name;
        ASSERT_EQ(3, knob->getDimension()) << c.name;
        EXPECT_EQ(c.label, knob->getLabel()) << c.name;
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(c.value, knob->getValue(i)) << c.name << ", dimension " << i;
        }
    }
}

// The disc is filled with the screen around it, and the screen is left as it is.
TEST_F(NativeScreenPlateTest, FillsTheForegroundWithTheScreen)
{
    NativeShapeTest::resetProject(getApp(), kWidth, kHeight);
    NodePtr screen = makeScreen(kWidth);
    ASSERT_TRUE(bool(screen));
    NodePtr shot = makeShot(screen);
    ASSERT_TRUE(bool(shot));
    NodePtr plate = makePlate(shot);
    ASSERT_TRUE(bool(plate));
    // The disc's antialiased rim pixels with under a quarter of its colour still key as screen,
    // so at erode 0 they carry its red into the fill, up to 2.6% over inside it. An erode of one
    // pixel drops that rim, which is what erode is for.
    setPlate(plate, 10., 1., 0., true);

    const RectI window(0, 0, kWidth, kHeight);
    RenderedPlane reference;
    ASSERT_TRUE(NativeShapeTest::renderRgba(screen, window, &reference));
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(plate, window, &out));
    EXPECT_EQ(0, NativeShapeTest::countNonFinite(out));

    int inside = 0;
    int outside = 0;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const double r = distanceToCentre(x, y);
            if (r < kDiscRadius - 1) {
                ++inside;
                for (int c = 0; c < 3; ++c) {
                    const double expected = NativeShapeTest::at(reference, x, y, c);
                    EXPECT_NEAR(expected, NativeShapeTest::at(out, x, y, c), 0.02 * expected) << "inside the disc, pixel (" << x << ", " << y << ") channel " << c;
                }
                EXPECT_EQ(0.f, NativeShapeTest::at(out, x, y, 3)) << "inside the disc, pixel (" << x << ", " << y << ")";
            } else if ((r > kDiscRadius + 16) && (x >= 16) && (x < kWidth - 16) && (y >= 16) && (y < kHeight - 16)) {
                ++outside;
                for (int c = 0; c < 3; ++c) {
                    const double expected = NativeShapeTest::at(reference, x, y, c);
                    EXPECT_NEAR(expected, NativeShapeTest::at(out, x, y, c), 1e-3 * expected) << "on the screen, pixel (" << x << ", " << y << ") channel " << c;
                }
                EXPECT_FLOAT_EQ(1.f, NativeShapeTest::at(out, x, y, 3)) << "on the screen, pixel (" << x << ", " << y << ")";
            }
        }
    }
    EXPECT_GT(inside, 100);
    EXPECT_GT(outside, 500);
}

TEST_F(NativeScreenPlateTest, RenderWindowsAgree)
{
    NativeShapeTest::resetProject(getApp(), kWidth, kHeight);
    NodePtr screen = makeScreen(kWidth);
    ASSERT_TRUE(bool(screen));
    NodePtr shot = makeShot(screen);
    ASSERT_TRUE(bool(shot));
    NodePtr plate = makePlate(shot);
    ASSERT_TRUE(bool(plate));
    setPlate(plate, 10., 1., 1., true);

    RenderedPlane whole;
    ASSERT_TRUE(NativeShapeTest::renderRgba(plate, RectI(0, 0, kWidth, kHeight), &whole));
    RenderedPlane part;
    const RectI partWindow(40, 10, 100, 50);
    ASSERT_TRUE(NativeShapeTest::renderRgba(plate, partWindow, &part));

    const ParityTolerance tolerance = ParityTolerance::iir();
    int mismatches = 0;
    for (int y = partWindow.y1; y < partWindow.y2; ++y) {
        for (int x = partWindow.x1; x < partWindow.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
                const float a = NativeShapeTest::at(whole, x, y, c);
                const float b = NativeShapeTest::at(part, x, y, c);
                if (!tolerance.accepts(a, b) && (++mismatches <= 10)) {
                    ADD_FAILURE() << "pixel (" << x << ", " << y << ") channel " << c << ": whole " << a << ", window " << b;
                }
            }
        }
    }
    EXPECT_EQ(0, mismatches);
}

// With Size 0 only the erode reaches and the output is the source where the screen matte is.
TEST_F(NativeScreenPlateTest, SizeZeroSkipsTheExpansions)
{
    ScreenPlateSettings settings;
    settings.size = 0.;
    settings.patchBlack = 3.;
    EXPECT_EQ(0, ScreenPlate::reach(settings, 1.));
    settings.filter = false;
    EXPECT_EQ(0, ScreenPlate::reach(settings, 1.));
    settings.erode = 2.;
    // A triangle of width 4: two boxes of width 4, each reaching 2.
    EXPECT_EQ(4, ScreenPlate::reach(settings, 1.));
    settings.size = 10.;
    EXPECT_GT(ScreenPlate::reach(settings, 1.), 4);
    EXPECT_LE(ScreenPlate::reach(settings, 0.5), ScreenPlate::reach(settings, 1.));

    NativeShapeTest::resetProject(getApp(), kWidth, kHeight);
    NodePtr screen = makeScreen(kWidth);
    ASSERT_TRUE(bool(screen));
    NodePtr shot = makeShot(screen);
    ASSERT_TRUE(bool(shot));
    NodePtr plate = makePlate(shot);
    ASSERT_TRUE(bool(plate));
    setPlate(plate, 0., 0., 3., true);

    const RectI window(0, 0, kWidth, kHeight);
    RenderedPlane source;
    ASSERT_TRUE(NativeShapeTest::renderRgba(shot, window, &source));
    RenderedPlane out;
    ASSERT_TRUE(NativeShapeTest::renderRgba(plate, window, &out));
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const bool onScreen = distanceToCentre(x, y) > kDiscRadius + 1;
            const bool inDisc = distanceToCentre(x, y) < kDiscRadius - 1;
            if (!onScreen && !inDisc) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                const float expected = onScreen ? NativeShapeTest::at(source, x, y, c) : 0.f;
                EXPECT_NEAR(expected, NativeShapeTest::at(out, x, y, c), 1e-6) << "pixel (" << x << ", " << y << ") channel " << c;
            }
            EXPECT_EQ(onScreen ? 1.f : 0.f, NativeShapeTest::at(out, x, y, 3)) << "pixel (" << x << ", " << y << ")";
        }
    }
}

// Negative values reach the colour-difference key unfloored: a negative green adds to blue's lead,
// and a negative blue offset from Darks can take it away.
TEST_F(NativeScreenPlateTest, GradeKeepsNegativeValues)
{
    const struct {
        const char* name;
        double color[4];
        double darks[3];
        float alpha;
    } cases[] = {
        { "negative green", { 0.1, -0.3, 0.05, 1. }, { 0., 0., 0. }, 1.f },
        { "darks below zero", { 0.1, 0.05, 0.3, 1. }, { 0., 0., -0.5 }, 0.f },
    };
    for (const auto& k : cases) {
        NativeShapeTest::resetProject(getApp(), 16, 16);
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);
        ASSERT_TRUE(bool(constant)) << k.name;
        ASSERT_TRUE(setKnobValues(constant, kConstantParamColor, std::vector<double>(k.color, k.color + 4))) << k.name;
        NodePtr plate = makePlate(constant);
        ASSERT_TRUE(bool(plate)) << k.name;
        setPlate(plate, 0., 0., 0., true);
        ASSERT_TRUE(setKnobValues(plate, kScreenPlateParamDarks, std::vector<double>(k.darks, k.darks + 3))) << k.name;

        RenderedPlane out;
        ASSERT_TRUE(NativeShapeTest::renderRgba(plate, RectI(0, 0, 16, 16), &out)) << k.name;
        EXPECT_EQ(0, NativeShapeTest::countNonFinite(out)) << k.name;
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                EXPECT_EQ(k.alpha, NativeShapeTest::at(out, x, y, 3)) << k.name << ", pixel (" << x << ", " << y << ")";
                for (int c = 0; c < 3; ++c) {
                    const double expected = (k.alpha > 0.f) ? k.color[c] : 0.;
                    EXPECT_NEAR(expected, NativeShapeTest::at(out, x, y, c), 1e-6) << k.name << ", pixel (" << x << ", " << y << ") channel " << c;
                }
            }
        }
    }
}

TEST_F(NativeScreenPlateTest, AbortMidPassReturnsPromptly)
{
    const int width = 1024;
    const int height = 768;
    NativeShapeTest::resetProject(getApp(), width, height);
    NodePtr screen = makeScreen(width);
    ASSERT_TRUE(bool(screen));
    NodePtr plate = makePlate(screen);
    ASSERT_TRUE(bool(plate));
    setPlate(plate, 20., 1., 1., true);
    const RectI window(0, 0, width, height);

    int units = 0;
    {
        const std::shared_ptr<BandProbe> probe = std::make_shared<BandProbe>();
        BandProbeScope hook(probe);
        EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
        std::thread render([&]() {
            code = renderAbortable(plate, window, AbortableRenderInfo::create(true, 0));
        });
        render.join();
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, code);
        std::lock_guard<std::mutex> l(probe->mutex);
        units = probe->units;
    }
    ASSERT_GT(units, 20) << "the render runs too few band units for an abort in the middle to show";

    const std::shared_ptr<BandProbe> probe = std::make_shared<BandProbe>();
    probe->abortInfo = AbortableRenderInfo::create(true, 0);
    probe->abortAtUnit = units / 2;
    BandProbeScope hook(probe);
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeOk;
    std::chrono::steady_clock::time_point returnedAt;
    std::thread render([&]() {
        code = renderAbortable(plate, window, probe->abortInfo);
        returnedAt = std::chrono::steady_clock::now();
    });
    render.join();

    std::lock_guard<std::mutex> l(probe->mutex);
    ASSERT_TRUE(probe->fired) << "the render never reached unit " << probe->abortAtUnit;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, code);
    const double latencyMs = std::chrono::duration<double, std::milli>(returnedAt - probe->abortedAt).count();
    std::cout << "[latency] ScreenPlate " << latencyMs << " ms (abort at unit " << probe->abortAtUnit << " of " << units << ")" << std::endl;
    EXPECT_LT(latencyMs, 50.);
}
