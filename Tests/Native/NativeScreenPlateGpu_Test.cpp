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

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "Tests/BaseTest.h"
#include "Tests/Native/NativeGpuParity.h"
#include "Tests/Native/NativeShapeTestSupport.h"
#include "Tests/NativeParity.h"

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Keyer/ScreenPlate.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;
const int kWidth = 128;
const int kHeight = 64;

// The screen and disc of NativeScreenPlate_Test.cpp: a blue ramp along x with a disc whose screen
// channel never leads.
const double kScreenLeft[4] = { 0.10, 0.20, 0.60, 1. };
const double kScreenRight[4] = { 0.12, 0.24, 0.70, 1. };
const double kDiscColor[4] = { 0.8, 0.3, 0.1, 1. };
const int kDiscCentreX = 64;
const int kDiscCentreY = 32;
const int kDiscRadius = 8;

#ifdef NATRON_HAVE_GPU
// Small enough that every pass of the frame spans several command buffers.
constexpr std::uint64_t kAbortBatchWork = 1ull << 12;
#endif

} // namespace

class NativeScreenPlateGpuTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    // The plate of the disc over the screen, over a project of kWidth by kHeight.
    NodePtr makePlate()
    {
        NativeShapeTest::resetProject(getApp(), kWidth, kHeight);
        NodePtr ramp = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
        NodePtr disc = createNode(QString::fromUtf8(PLUGINID_NATRON_RADIAL), PLUGIN_MAJOR_NATRON_RADIAL);
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_NATIVE_MERGE), PLUGIN_MAJOR_NATRON_NATIVE_MERGE);
        NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_SCREENPLATE), PLUGIN_MAJOR_NATRON_SCREENPLATE);

        EXPECT_TRUE(bool(ramp) && bool(disc) && bool(merge) && bool(plate));
        if (!ramp || !disc || !merge || !plate) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValue(ramp, kRampParamFalloff, "linear"));
        EXPECT_TRUE(setKnobValues(ramp, kRampParamPoint0, { 0., kHeight / 2. }));
        EXPECT_TRUE(setKnobValues(ramp, kRampParamPoint1, { (double)kWidth, kHeight / 2. }));
        EXPECT_TRUE(setKnobValues(ramp, kRampParamColor0, std::vector<double>(kScreenLeft, kScreenLeft + 4)));
        EXPECT_TRUE(setKnobValues(ramp, kRampParamColor1, std::vector<double>(kScreenRight, kScreenRight + 4)));
        EXPECT_TRUE(setKnobValue(disc, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
        EXPECT_TRUE(setKnobValues(disc, kNativeGeneratorParamBottomLeft, { (double)(kDiscCentreX - kDiscRadius), (double)(kDiscCentreY - kDiscRadius) }));
        EXPECT_TRUE(setKnobValues(disc, kNativeGeneratorParamSize, { 2. * kDiscRadius, 2. * kDiscRadius }));
        EXPECT_TRUE(setKnobValues(disc, kRadialParamSoftness, { 0. }));
        EXPECT_TRUE(setKnobValues(disc, kRadialParamColor0, { 0., 0., 0., 0. }));
        EXPECT_TRUE(setKnobValues(disc, kRadialParamColor1, std::vector<double>(kDiscColor, kDiscColor + 4)));
        EXPECT_TRUE(setKnobValue(merge, kNativeMergeParamOperation, "over"));
        connectNodes(ramp, merge, 0, true);
        connectNodes(disc, merge, 1, true);
        connectNodes(merge, plate, kScreenPlateInputSource, true);

        return plate;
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

    // Renders the plate through the scheduler on the GPU and on the CPU over window and expects the
    // two within the IIR class, the plate having run on the device.
    void expectParity(const NodePtr& plate,
                      const RectI& window,
                      const std::string& name)
    {
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ plate }), plate, window, kTime);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << name << ": " << result.error;
        EXPECT_TRUE(result.ranInRegion(plate)) << name;
        EXPECT_EQ(1u, result.gpuTasksPerNode.count(plate->getScriptName_mt_safe())) << name << ": the plate fell back to the CPU";

        ASSERT_EQ(result.cpu.size(), result.gpu.size()) << name;
        const ParityTolerance tolerance = ParityTolerance::iir();
        const ImageDiff diff = compareImages(result.cpu, result.gpu, tolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        EXPECT_EQ(0u, diff.mismatches) << name << ": " << describeGpuMismatch(result, std::vector<float>(), tolerance);
    }
};

TEST_F(NativeScreenPlateGpuTest, DefaultsMatchTheCpu)
{
    NodePtr plate = makePlate();
    ASSERT_TRUE(bool(plate));
    expectParity(plate, RectI(0, 0, kWidth, kHeight), "defaults");
}

// Erode and Patch Black run every pass: the erode, the fill, the dilate, the Gaussian patch blur
// and the spread. A window inside the frame reads the source over its reach.
TEST_F(NativeScreenPlateGpuTest, ErodeAndPatchBlackMatchTheCpu)
{
    NodePtr plate = makePlate();
    ASSERT_TRUE(bool(plate));
    setPlate(plate, 10., 2., 1., true);
    expectParity(plate, RectI(0, 0, kWidth, kHeight), "erode and patch black");
    expectParity(plate, RectI(40, 16, 100, 48), "erode and patch black, inner window");
}

// Filter off dilates the patch matte by a fifth of the size and blurs it with a box.
TEST_F(NativeScreenPlateGpuTest, FilterOffMatchesTheCpu)
{
    NodePtr plate = makePlate();
    ASSERT_TRUE(bool(plate));
    setPlate(plate, 10., 0., 0., false);
    expectParity(plate, RectI(0, 0, kWidth, kHeight), "filter off");
}

// Size 0 skips the fill, the patch and the spread: the plate is the source under the eroded matte.
TEST_F(NativeScreenPlateGpuTest, SizeZeroMatchesTheCpu)
{
    NodePtr plate = makePlate();
    ASSERT_TRUE(bool(plate));
    setPlate(plate, 0., 1., 0., true);
    expectParity(plate, RectI(0, 0, kWidth, kHeight), "size 0");
}

// Darks below zero take the graded red and green of the screen negative, which the key reads as
// they are.
TEST_F(NativeScreenPlateGpuTest, NegativeGradeMatchesTheCpu)
{
    NodePtr plate = makePlate();
    ASSERT_TRUE(bool(plate));
    ASSERT_TRUE(setKnobValues(plate, kScreenPlateParamDarks, { -0.4, -0.7, -0.2 }));
    expectParity(plate, RectI(0, 0, kWidth, kHeight), "negative grade");
}

#ifdef NATRON_HAVE_GPU
// Every pass is charged on its own, so an abort after the first command buffer stops the frame
// within the next one and leaves no pool buffer held.
TEST_F(NativeScreenPlateGpuTest, AbortStopsBetweenPasses)
{
    NodePtr plate = makePlate();
    ASSERT_TRUE(bool(plate));
    setPlate(plate, 10., 2., 1., true);
    const AbortedFrameResult result = renderAbortedFrame(std::vector<NodePtr>({ plate }), plate, RectI(0, 0, kWidth, kHeight), kTime, kAbortBatchWork, 1);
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
