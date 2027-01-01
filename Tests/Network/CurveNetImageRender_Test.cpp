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

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QString>
#include <QThread>

#include "BaseTest.h"
#include "CountingTestEffect.h"
#include "NativeParity.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetImageRender.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_USING

namespace {
const double kFrame = 1.;
const int kSize = 64;
const double kTolerance = 1e-5;
// Far longer than the cancel may take, so that only the cancel ends the render in time.
const qint64 kSlowRenderMs = 20000;
const qint64 kPromptCancelMs = 100;
} // namespace

class CurveNetImageRender
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kSize, kSize, "curveNetImageRender64", 1.));
        appPTR->clearAllCaches();
    }

    virtual void TearDown() OVERRIDE
    {
        CountingTestRegistry::reset();
        appPTR->clearAllCaches();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr makeNode(const char* pluginID,
                     int major)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID), major);
        EXPECT_TRUE(bool(node)) << pluginID;

        return node;
    }

    // Black at x = 0 to white at x = 64: pixel x reads (x + 0.5) / 64 in every channel.
    NodePtr makeRamp()
    {
        NodePtr ramp = makeNode(PLUGINID_NATRON_RAMP, PLUGIN_MAJOR_NATRON_RAMP);
        if (!ramp) {
            return NodePtr();
        }
        const bool set = setKnobValues(ramp, kRampParamPoint0, { 0., 0. }) && setKnobValues(ramp, kRampParamPoint1, { (double)kSize, 0. }) && setKnobValues(ramp, kRampParamColor0, { 0., 0., 0., 0. }) && setKnobValues(ramp, kRampParamColor1, { 1., 1., 1., 1. });
        EXPECT_TRUE(set);

        return set ? ramp : NodePtr();
    }

    NodePtr makeConstant(const std::vector<double>& rgba)
    {
        NodePtr constant = makeNode(PLUGINID_NATRON_CONSTANT, PLUGIN_MAJOR_NATRON_CONSTANT);
        if (!constant || !setKnobValues(constant, kConstantParamColor, rgba)) {
            return NodePtr();
        }

        return constant;
    }

    // A Constant of colour rgba over box only, so the region of definition ends at box.
    NodePtr makeBoxConstant(const RectD& box,
                            const std::vector<double>& rgba)
    {
        NodePtr node = makeConstant(rgba);
        KnobChoice* extent = node ? dynamic_cast<KnobChoice*>(node->getKnobByName(kNativeGeneratorParamExtent).get()) : NULL;
        EXPECT_TRUE(extent != NULL);
        if (!extent) {
            return NodePtr();
        }
        const std::vector<ChoiceOption> entries = extent->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == kNativeGeneratorExtentSize) {
                extent->setValue((int)i, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
            }
        }
        if (!setKnobValues(node, kNativeGeneratorParamBottomLeft, { box.x1, box.y1 }) || !setKnobValues(node, kNativeGeneratorParamSize, { box.width(), box.height() })) {
            return NodePtr();
        }

        return node;
    }

    static bool statisticsOf(const NodePtr& node,
                             const RectI& window,
                             CurveNetImageStatistics* statistics,
                             std::string* error,
                             ColorMath::LuminanceMathEnum math = ColorMath::eLuminanceMathRec709,
                             const std::shared_ptr<const std::atomic<bool>>& cancelled = nullptr)
    {
        const CurveNetCookContext context { CurveNetCookSettings(), {}, cancelled };

        return renderImageStatistics(node, kFrame, ImageLayerDesc::getRGBAComponents(), window, math, context, statistics, error);
    }
};

TEST_F(CurveNetImageRender, MeanMinMaxOfRamp)
{
    const NodePtr ramp = makeRamp();
    ASSERT_TRUE(bool(ramp));

    CurveNetImageStatistics full;
    std::string error;
    ASSERT_TRUE(statisticsOf(ramp, RectI(0, 0, kSize, kSize), &full, &error)) << error;
    ASSERT_EQ(4u, full.channels.size());
    ASSERT_EQ(4u, full.mean.size());
    for (std::size_t c = 0; c < 4; ++c) {
        EXPECT_NEAR(0.5, full.mean[c], kTolerance) << full.channels[c];
        EXPECT_NEAR(0.5 / kSize, full.minimum[c], kTolerance) << full.channels[c];
        EXPECT_NEAR((kSize - 0.5) / kSize, full.maximum[c], kTolerance) << full.channels[c];
    }

    // Columns 0 to 15 average (8 / 64).
    CurveNetImageStatistics part;
    ASSERT_TRUE(statisticsOf(ramp, RectI(0, 0, 16, 8), &part, &error)) << error;
    for (std::size_t c = 0; c < 4; ++c) {
        EXPECT_NEAR(8. / kSize, part.mean[c], kTolerance) << part.channels[c];
        EXPECT_NEAR(0.5 / kSize, part.minimum[c], kTolerance) << part.channels[c];
        EXPECT_NEAR(15.5 / kSize, part.maximum[c], kTolerance) << part.channels[c];
    }
}

TEST_F(CurveNetImageRender, OutsideRodReadsZero)
{
    const NodePtr box = makeBoxConstant(RectD(8., 8., 24., 24.), { 1., 1., 1., 1. });
    ASSERT_TRUE(bool(box));

    // 16 x 16 of the 32 x 32 window are inside the box.
    CurveNetImageStatistics statistics;
    std::string error;
    ASSERT_TRUE(statisticsOf(box, RectI(0, 0, 32, 32), &statistics, &error)) << error;
    ASSERT_EQ(4u, statistics.mean.size());
    for (std::size_t c = 0; c < 4; ++c) {
        EXPECT_NEAR(0.25, statistics.mean[c], kTolerance) << statistics.channels[c];
        EXPECT_NEAR(0., statistics.minimum[c], kTolerance) << statistics.channels[c];
        EXPECT_NEAR(1., statistics.maximum[c], kTolerance) << statistics.channels[c];
    }

    CurveNetImageStatistics missed;
    ASSERT_TRUE(statisticsOf(box, RectI(40, 40, 48, 48), &missed, &error)) << error;
    for (std::size_t c = 0; c < 4; ++c) {
        EXPECT_EQ(0., missed.mean[c]) << missed.channels[c];
        EXPECT_EQ(0., missed.maximum[c]) << missed.channels[c];
    }
}

TEST_F(CurveNetImageRender, DisabledSourceLooksThrough)
{
    const NodePtr constant = makeConstant({ 0.25, 0.25, 0.25, 1. });
    const NodePtr grade = makeNode(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE);
    ASSERT_TRUE(bool(constant));
    ASSERT_TRUE(bool(grade));
    ASSERT_TRUE(setKnobValues(grade, kGradeParamMultiply, { 2. }));
    connectNodes(constant, grade, 0, true);

    const RectI window(0, 0, 8, 8);
    CurveNetImageStatistics graded;
    std::string error;
    ASSERT_TRUE(statisticsOf(grade, window, &graded, &error)) << error;
    EXPECT_NEAR(0.5, graded.mean[0], kTolerance);

    grade->setNodeDisabled(true);
    CurveNetImageStatistics through;
    ASSERT_TRUE(statisticsOf(grade, window, &through, &error)) << error;
    EXPECT_NEAR(0.25, through.mean[0], kTolerance);
    EXPECT_NEAR(1., through.mean[3], kTolerance);
}

TEST_F(CurveNetImageRender, CancelReturnsWithin100ms)
{
    CountingTestRegistry::reset();
    const NodePtr slow = makeNode(kTestPluginIDCounting, -1);
    ASSERT_TRUE(bool(slow));

    std::atomic<bool> rendering(false);
    CountingTestRegistry::setRenderHook([&rendering](const Node* node) {
        rendering = true;
        QElapsedTimer timer;
        timer.start();
        while (!node->aborted() && (timer.elapsed() < kSlowRenderMs)) {
            QThread::msleep(5);
        }
    });

    const std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    QElapsedTimer cancelling;
    std::atomic<bool> cancelSent(false);
    std::thread canceller([&rendering, &cancelled, &cancelling, &cancelSent]() {
        QElapsedTimer started;
        started.start();
        while (!rendering && (started.elapsed() < kSlowRenderMs)) {
            QThread::msleep(1);
        }
        cancelling.start();
        cancelSent = true;
        *cancelled = true;
    });

    CurveNetImageStatistics statistics;
    std::string error;
    const bool done = statisticsOf(slow, RectI(0, 0, kCountingTestSize, kCountingTestSize), &statistics, &error, ColorMath::eLuminanceMathRec709, cancelled);
    const qint64 elapsed = cancelSent ? cancelling.elapsed() : -1;
    canceller.join();

    EXPECT_TRUE(rendering.load()) << "the render never started";
    EXPECT_FALSE(done);
    EXPECT_EQ(std::string(), error) << "a cancel is not an error";
    EXPECT_GE(elapsed, 0);
    EXPECT_LT(elapsed, kPromptCancelMs);
}

TEST_F(CurveNetImageRender, LuminanceMatchesColorMath)
{
    const std::vector<double> rgba = { 0.2, 0.5, 0.8, 1. };
    const NodePtr constant = makeConstant(rgba);
    ASSERT_TRUE(bool(constant));

    const ColorMath::LuminanceMathEnum maths[] = { ColorMath::eLuminanceMathRec709, ColorMath::eLuminanceMathRec2020, ColorMath::eLuminanceMathAcesAP0, ColorMath::eLuminanceMathAcesAP1, ColorMath::eLuminanceMathCcir601, ColorMath::eLuminanceMathAverage, ColorMath::eLuminanceMathMax };
    for (ColorMath::LuminanceMathEnum math : maths) {
        CurveNetImageStatistics statistics;
        std::string error;
        ASSERT_TRUE(statisticsOf(constant, RectI(0, 0, 8, 8), &statistics, &error, math)) << error;
        const double expected = ColorMath::luminance(math, (float)rgba[0], (float)rgba[1], (float)rgba[2]);
        EXPECT_NEAR(expected, statistics.luminanceMean, kTolerance) << "math " << (int)math;
        EXPECT_NEAR(expected, statistics.luminanceMinimum, kTolerance) << "math " << (int)math;
        EXPECT_NEAR(expected, statistics.luminanceMaximum, kTolerance) << "math " << (int)math;
    }
}
