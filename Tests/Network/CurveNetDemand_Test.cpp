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

#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetArea.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFilter.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLimit.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetMerge.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShift.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSlope.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSpring.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetStretch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetTrim.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// Project frames 1 to 100 at 24 frames per second.
const double kFirstFrame = 1.;
const double kLastFrame = 100.;

// What is asked of a node besides the project range, to see that it changes nothing there.
CurveNetDemand
wideDemand()
{
    return CurveNetDemand::frames(-37., 133.);
}
} // namespace

class CurveNetDemandTest
    : public BaseTest {
protected:
    typedef std::unique_ptr<CurveNetCookScheduler::Subscription> SubscriptionPtr;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobInt* const range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(range != nullptr);
        range->setValue((int)kFirstFrame, ViewSpec::all(), 0);
        range->setValue((int)kLastFrame, ViewSpec::all(), 1);
        KnobDouble* const frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(frameRate != nullptr);
        frameRate->setValue(24.);
    }

    virtual void TearDown() OVERRIDE
    {
        _subscriptions.clear();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    CurveNetCookScheduler& scheduler()
    {
        return *getApp()->getCurveNetCookScheduler();
    }

    NodePtr makeNode(const char* pluginId)
    {
        CreateNodeArgs args(pluginId, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr node = getApp()->createNode(args);
        EXPECT_TRUE(node != nullptr) << pluginId;

        return node;
    }

    static CurveNetNode* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetNode*>(node->getEffectInstance().get()) : nullptr;
    }

    // Sets a number, integer, choice or switch attribute.
    static void set(const NodePtr& node,
                    const std::string& name,
                    double value)
    {
        ASSERT_TRUE(effectOf(node) != nullptr);
        const KnobIPtr knob = effectOf(node)->getAttributeKnob(name);
        ASSERT_TRUE(knob != nullptr) << name;
        if (KnobDouble* const number = dynamic_cast<KnobDouble*>(knob.get())) {
            number->setValue(value);
        } else if (KnobChoice* const choice = dynamic_cast<KnobChoice*>(knob.get())) {
            choice->setValue((int)value);
        } else if (KnobInt* const integer = dynamic_cast<KnobInt*>(knob.get())) {
            integer->setValue((int)value);
        } else if (KnobBool* const toggle = dynamic_cast<KnobBool*>(knob.get())) {
            toggle->setValue(value != 0.);
        } else {
            ADD_FAILURE() << name << " is no number, choice or switch";
        }
    }

    static void setText(const NodePtr& node,
                        const std::string& name,
                        const std::string& value)
    {
        ASSERT_TRUE(effectOf(node) != nullptr);
        KnobString* const knob = dynamic_cast<KnobString*>(effectOf(node)->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    // A Wave with an Unbounded range, the default.
    NodePtr unboundedWave(const std::string& name = "wave")
    {
        const NodePtr wave = makeNode(PLUGINID_CURVE_WAVE);
        setText(wave, kCurveNetWaveParamCurveName, name);
        set(wave, kCurveNetWaveParamPeriod, 0.7);

        return wave;
    }

    // The same Wave over a Custom range.
    NodePtr customWave(double start,
                       double end,
                       const std::string& name = "wave")
    {
        const NodePtr wave = unboundedWave(name);
        set(wave, kCurveNetNodeParamRange, (double)CurveNetRangeMode::Custom);
        set(wave, kCurveNetNodeParamStart, start);
        set(wave, kCurveNetNodeParamEnd, end);

        return wave;
    }

    // op fed by source, with configure applied to op.
    NodePtr operatorOn(const char* pluginId,
                       const NodePtr& source,
                       const std::function<void(const NodePtr&)>& configure)
    {
        const NodePtr op = makeNode(pluginId);
        if (configure) {
            configure(op);
        }
        connectNodes(source, op, 0, true);

        return op;
    }

    CurveNetCookScheduler::Subscription* subscribe(const NodePtr& node)
    {
        _subscriptions.push_back(scheduler().subscribe(node, nullptr));

        return _subscriptions.back().get();
    }

    // Runs the event loop until done() holds. The limit only ends a test that would hang.
    static bool pumpUntil(const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
            }
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }

        return true;
    }

    // The published set of node once it is cooked, up to date and not other.
    CurveNetSampleSetConstPtr cooked(const NodePtr& node,
                                     const CurveNetSampleSetConstPtr& other = CurveNetSampleSetConstPtr())
    {
        const bool done = pumpUntil([&]() {
            const CurveNetCookScheduler::Published published = scheduler().published(node);

            return !published.cooking && published.set && (published.set != other);
        });
        EXPECT_TRUE(done) << node->getScriptName() << ": " << scheduler().published(node).error;

        return done ? scheduler().published(node).set : CurveNetSampleSetConstPtr();
    }

    // Every project frame of curve index of actual reads what expected reads offset frames earlier.
    static void expectProjectFramesMatch(const CurveNetSampleSetConstPtr& actual,
                                         const CurveNetSampleSetConstPtr& expected,
                                         double offset = 0.,
                                         std::size_t index = 0)
    {
        ASSERT_TRUE(actual != nullptr);
        ASSERT_TRUE(expected != nullptr);
        ASSERT_GT(actual->curveCount(), index);
        ASSERT_GT(expected->curveCount(), index);
        const CurveNetSampleSet::SampledCurve& a = actual->curve(index);
        const CurveNetSampleSet::SampledCurve& e = expected->curve(index);
        EXPECT_EQ(e.name(), a.name());
        for (double frame = kFirstFrame; frame <= kLastFrame; frame += 1.) {
            EXPECT_NEAR(e.sample(frame - offset), a.sample(frame), 1e-12) << a.name() << " at frame " << frame;
        }
    }

    // Two bounded curves alike sample for sample.
    static void expectSameCurve(const CurveNetSampleSetConstPtr& actual,
                                const CurveNetSampleSetConstPtr& expected)
    {
        ASSERT_TRUE(actual != nullptr);
        ASSERT_TRUE(expected != nullptr);
        ASSERT_EQ(1u, actual->curveCount());
        ASSERT_EQ(1u, expected->curveCount());
        const CurveNetSampleSet::SampledCurve& a = actual->curve(0);
        const CurveNetSampleSet::SampledCurve& e = expected->curve(0);
        EXPECT_FALSE(a.isUnbounded());
        EXPECT_EQ(e.startFrame(), a.startFrame());
        ASSERT_EQ(e.sampleCount(), a.sampleCount());
        for (std::size_t i = 0; i < a.sampleCount(); ++i) {
            EXPECT_NEAR(e.samples()[i], a.samples()[i], 1e-12) << a.name() << " sample " << i;
        }
    }

    /**
     * Cooks op on an unbounded Wave and on reference, the same op on a Custom Wave over
     * [referenceStart, referenceEnd], then cooks op again with more asked of it, and hands each
     * pair to check.
     **/
    void checkBothDemands(const char* pluginId,
                          const std::function<void(const NodePtr&)>& configure,
                          double referenceStart,
                          double referenceEnd,
                          const std::function<void(const CurveNetSampleSetConstPtr&, const CurveNetSampleSetConstPtr&)>& check)
    {
        const NodePtr op = operatorOn(pluginId, unboundedWave(), configure);
        const NodePtr reference = operatorOn(pluginId, customWave(referenceStart, referenceEnd), configure);
        CurveNetCookScheduler::Subscription* const subscription = subscribe(op);
        subscribe(reference);
        const CurveNetSampleSetConstPtr expected = cooked(reference);
        const CurveNetSampleSetConstPtr projectOnly = cooked(op);
        check(projectOnly, expected);

        subscription->setExtraDemand(wideDemand());
        check(cooked(op, projectOnly), expected);
    }

    std::vector<SubscriptionPtr> _subscriptions;
};

TEST_F(CurveNetDemandTest, UnboundedIsTheDefaultRange)
{
    const NodePtr wave = makeNode(PLUGINID_CURVE_WAVE);
    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effectOf(wave)->resolveCookSettings(&settings, &error)) << error;
    EXPECT_TRUE(settings.unbounded);
    EXPECT_FALSE(settings.ownRange);
    EXPECT_EQ(kFirstFrame, settings.startFrame);
    EXPECT_EQ(kLastFrame, settings.endFrame);

    subscribe(wave);
    const CurveNetSampleSetConstPtr waves = cooked(wave);
    ASSERT_TRUE(waves != nullptr);
    EXPECT_TRUE(waves->curve(0).isUnbounded());
    EXPECT_EQ(kFirstFrame, waves->curve(0).startFrame());
    EXPECT_EQ(kLastFrame, waves->curve(0).endFrame());
}

TEST_F(CurveNetDemandTest, ShiftedWaveIsTheWaveEarlier)
{
    const NodePtr shift = operatorOn(PLUGINID_CURVE_SHIFT, unboundedWave(), [](const NodePtr& node) {
        set(node, kCurveNetShiftParamUnitValues, (double)CurveNetUnitValues::RelativeToStartEnd);
        set(node, kCurveNetOperatorParamUnits, (double)CurveNetUnits::Frames);
        set(node, kCurveNetShiftParamStart, 50.);
    });
    const NodePtr reference = customWave(-200., 200.);
    subscribe(shift);
    subscribe(reference);
    const CurveNetSampleSetConstPtr expected = cooked(reference);
    const CurveNetSampleSetConstPtr shifted = cooked(shift);
    ASSERT_TRUE(shifted != nullptr);
    EXPECT_TRUE(shifted->curve(0).isUnbounded());
    expectProjectFramesMatch(shifted, expected, 50.);
    // Not held flat where the shifted project range starts.
    EXPECT_NE(shifted->curve(0).sample(10.), shifted->curve(0).sample(20.));
}

TEST_F(CurveNetDemandTest, ShiftAbsoluteMovesFromTheProjectStart)
{
    const std::function<void(const NodePtr&)> configure = [](const NodePtr& node) {
        set(node, kCurveNetShiftParamUnitValues, (double)CurveNetUnitValues::Absolute);
        set(node, kCurveNetOperatorParamUnits, (double)CurveNetUnits::Frames);
        set(node, kCurveNetShiftParamStart, 10.);
    };
    const NodePtr shift = operatorOn(PLUGINID_CURVE_SHIFT, unboundedWave(), configure);
    const NodePtr reference = customWave(-200., 200.);
    CurveNetCookScheduler::Subscription* const subscription = subscribe(shift);
    subscribe(reference);
    const CurveNetSampleSetConstPtr expected = cooked(reference);
    const CurveNetSampleSetConstPtr projectOnly = cooked(shift);
    // The project range starts at frame 1, so a Start of 10 moves by 9.
    expectProjectFramesMatch(projectOnly, expected, 9.);

    subscription->setExtraDemand(wideDemand());
    expectProjectFramesMatch(cooked(shift, projectOnly), expected, 9.);
}

TEST_F(CurveNetDemandTest, FiltersReadAroundWhatIsAsked)
{
    const auto check = [](const CurveNetSampleSetConstPtr& actual, const CurveNetSampleSetConstPtr& expected) {
        expectProjectFramesMatch(actual, expected);
    };
    checkBothDemands(PLUGINID_CURVE_FILTER, [](const NodePtr& node) {
        set(node, kCurveNetFilterParamFilterWidth, 0.5);
        set(node, kCurveNetFilterParamPasses, 2.); }, -200., 300., check);
    checkBothDemands(PLUGINID_CURVE_SLOPE, nullptr, -200., 300., check);
}

TEST_F(CurveNetDemandTest, HistoryStartsAtTheProjectStart)
{
    const auto check = [](const CurveNetSampleSetConstPtr& actual, const CurveNetSampleSetConstPtr& expected) {
        expectProjectFramesMatch(actual, expected);
    };
    checkBothDemands(PLUGINID_CURVE_LAG, [](const NodePtr& node) { set(node, kCurveNetLagParamLag, 0.3); }, kFirstFrame, 300., check);
    checkBothDemands(PLUGINID_CURVE_SPRING, nullptr, kFirstFrame, 300., check);
    checkBothDemands(PLUGINID_CURVE_AREA, nullptr, kFirstFrame, kLastFrame, check);
}

TEST_F(CurveNetDemandTest, WholeCurveOperatorsUseTheProjectRange)
{
    checkBothDemands(PLUGINID_CURVE_STRETCH, [](const NodePtr& node) { set(node, kCurveNetStretchParamLengthScale, 2.); }, kFirstFrame, kLastFrame, &expectSameCurve);
    checkBothDemands(PLUGINID_CURVE_LIMIT, [](const NodePtr& node) { set(node, kCurveNetLimitParamNormalize, 1.); }, kFirstFrame, kLastFrame, &expectSameCurve);
}

TEST_F(CurveNetDemandTest, TrimKeepsItsPieceWhateverIsAsked)
{
    checkBothDemands(PLUGINID_CURVE_TRIM, [](const NodePtr& node) {
        set(node, kCurveNetTrimParamUnitValues, (double)CurveNetUnitValues::Absolute);
        set(node, kCurveNetOperatorParamUnits, (double)CurveNetUnits::Frames);
        set(node, kCurveNetTrimParamStart, -20.);
        set(node, kCurveNetTrimParamEnd, 80.); }, -200., 300., [](const CurveNetSampleSetConstPtr& actual, const CurveNetSampleSetConstPtr& expected) {
        expectSameCurve(actual, expected);
        ASSERT_TRUE(actual != nullptr);
        EXPECT_EQ(-20., actual->curve(0).startFrame());
        EXPECT_EQ(80., actual->curve(0).endFrame()); });
}

TEST_F(CurveNetDemandTest, AlignedInputsReadTheSameFrames)
{
    const NodePtr merge = makeNode(PLUGINID_CURVE_MERGE);
    const NodePtr reference = makeNode(PLUGINID_CURVE_MERGE);
    connectNodes(unboundedWave("a"), merge, 0, true);
    connectNodes(unboundedWave("b"), merge, 1, true);
    connectNodes(customWave(-200., 300., "a"), reference, 0, true);
    connectNodes(customWave(-200., 300., "b"), reference, 1, true);
    CurveNetCookScheduler::Subscription* const subscription = subscribe(merge);
    subscribe(reference);
    const CurveNetSampleSetConstPtr expected = cooked(reference);
    const CurveNetSampleSetConstPtr projectOnly = cooked(merge);
    ASSERT_TRUE(projectOnly != nullptr);
    ASSERT_EQ(2u, projectOnly->curveCount());
    EXPECT_TRUE(projectOnly->curve(0).isUnbounded());
    expectProjectFramesMatch(projectOnly, expected, 0., 0);
    expectProjectFramesMatch(projectOnly, expected, 0., 1);

    subscription->setExtraDemand(wideDemand());
    const CurveNetSampleSetConstPtr wide = cooked(merge, projectOnly);
    expectProjectFramesMatch(wide, expected, 0., 0);
    expectProjectFramesMatch(wide, expected, 0., 1);
}

namespace {
// The view set of subscription once one holding frames ending at or past end, at step, has come.
CurveNetSampleSetConstPtr
viewSetOf(CurveNetCookScheduler::Subscription* subscription,
          double step,
          double end,
          const std::function<bool(const std::function<bool()>&)>& pump)
{
    const auto ready = [&]() {
        const CurveNetCookScheduler::Published published = subscription->published();
        if (!published.viewSet || published.cooking || (published.viewSet->curveCount() == 0)) {
            return false;
        }
        const CurveNetSampleSet::SampledCurve& curve = published.viewSet->curve(0);
        return (curve.fps() / curve.sampleRate() == step) && (curve.endFrame() >= end);
    };
    EXPECT_TRUE(pump(ready));

    return ready() ? subscription->published().viewSet : CurveNetSampleSetConstPtr();
}
} // namespace

TEST_F(CurveNetDemandTest, StridedViewsCookEverySoManyFramesApart)
{
    const NodePtr wave = unboundedWave();
    CurveNetCookScheduler::Subscription* const coarse = subscribe(wave);
    CurveNetCookScheduler::Subscription* const fine = subscribe(wave);
    const CurveNetSampleSetConstPtr exact = cooked(wave);
    ASSERT_TRUE(exact != nullptr);

    const double step = 16384.;
    coarse->setExtraDemand(CurveNetDemand::frames(0., 16777216.).strided(step));
    const CurveNetSampleSetConstPtr strided = viewSetOf(coarse, step, 16777216., &pumpUntil);
    ASSERT_TRUE(strided != nullptr);
    const CurveNetSampleSet::SampledCurve& curve = strided->curve(0);
    EXPECT_TRUE(curve.isUnbounded());
    EXPECT_LE(curve.startFrame(), 0.);
    EXPECT_LE(curve.sampleCount(), 2048u);
    // Samples on the project range's own grid, so that they fall on whole frames.
    EXPECT_EQ(0., std::fmod(curve.startFrame() - kFirstFrame, step));
    // The project range alone is still cooked at every frame.
    ASSERT_TRUE(scheduler().published(wave).set != nullptr);
    EXPECT_EQ(kLastFrame, scheduler().published(wave).set->curve(0).endFrame());
    expectProjectFramesMatch(scheduler().published(wave).set, exact);

    // Every frame around a few of the strided samples, cooked on their own, reads the same there.
    for (std::size_t i : { std::size_t(3), curve.sampleCount() / 2, curve.sampleCount() - 2 }) {
        const double frame = curve.frameAtIndex((double)i);
        fine->setExtraDemand(CurveNetDemand::frames(frame - 4., frame + 4.));
        const CurveNetSampleSetConstPtr around = viewSetOf(fine, 1., frame + 4., &pumpUntil);
        ASSERT_TRUE(around != nullptr) << frame;
        EXPECT_LE(around->curve(0).sampleCount(), 2048u);
        EXPECT_NEAR(around->curve(0).sample(frame), curve.samples()[i], 1e-9) << frame;
    }
}

TEST_F(CurveNetDemandTest, ShiftedStridedSamplesAreExactWhereTheyLand)
{
    const NodePtr source = unboundedWave();
    const NodePtr shift = operatorOn(PLUGINID_CURVE_SHIFT, source, [](const NodePtr& node) {
        set(node, kCurveNetShiftParamUnitValues, (double)CurveNetUnitValues::RelativeToStartEnd);
        set(node, kCurveNetOperatorParamUnits, (double)CurveNetUnits::Frames);
        set(node, kCurveNetShiftParamStart, 50.);
    });
    CurveNetCookScheduler::Subscription* const coarse = subscribe(shift);
    CurveNetCookScheduler::Subscription* const fine = subscribe(source);
    ASSERT_TRUE(cooked(shift) != nullptr);

    const double step = 4096.;
    coarse->setExtraDemand(CurveNetDemand::frames(-4194304., 0.).strided(step));
    const CurveNetSampleSetConstPtr strided = viewSetOf(coarse, step, 0., &pumpUntil);
    ASSERT_TRUE(strided != nullptr);
    const CurveNetSampleSet::SampledCurve& curve = strided->curve(0);
    EXPECT_LE(curve.startFrame(), -4194304.);
    EXPECT_LE(curve.sampleCount(), 2048u);

    const std::size_t i = curve.sampleCount() / 3;
    const double frame = curve.frameAtIndex((double)i);
    fine->setExtraDemand(CurveNetDemand::frames(frame - 54., frame - 46.));
    const CurveNetSampleSetConstPtr around = viewSetOf(fine, 1., frame - 46., &pumpUntil);
    ASSERT_TRUE(around != nullptr);
    EXPECT_NEAR(around->curve(0).sample(frame - 50.), curve.samples()[i], 1e-9) << frame;
}

TEST_F(CurveNetDemandTest, HistoryUnderAFarPerFrameViewIsExactAtEveryFrame)
{
    // Every frame of a short view far past the project range, which history operators read from
    // the project start; a coarser read there would show other values than the exact cook.
    const double viewStart = 20000.;
    const double viewEnd = 20064.;
    const auto check = [&](const char* pluginId, double referenceEnd, const std::function<void(const NodePtr&)>& configure) {
        const NodePtr op = operatorOn(pluginId, unboundedWave(), configure);
        const NodePtr reference = operatorOn(pluginId, customWave(kFirstFrame, referenceEnd), configure);
        CurveNetCookScheduler::Subscription* const subscription = subscribe(op);
        subscribe(reference);
        const CurveNetSampleSetConstPtr expected = cooked(reference);
        ASSERT_TRUE(expected != nullptr) << pluginId;
        ASSERT_TRUE(cooked(op) != nullptr) << pluginId;

        subscription->setExtraDemand(CurveNetDemand::frames(viewStart, viewEnd));
        ASSERT_TRUE(CurveNetCookScheduler::isCookedApart(subscription->extraDemand(), CurveNetDemand::frames(kFirstFrame, kLastFrame))) << pluginId;
        const CurveNetSampleSetConstPtr view = viewSetOf(subscription, 1., viewEnd, &pumpUntil);
        ASSERT_TRUE(view != nullptr) << pluginId;
        ASSERT_EQ(1u, view->curveCount()) << pluginId;
        for (double frame = viewStart; frame <= viewEnd; frame += 1.) {
            EXPECT_NEAR(expected->curve(0).sample(frame), view->curve(0).sample(frame), 1e-9) << pluginId << " at frame " << frame;
        }
    };
    check(PLUGINID_CURVE_LAG, viewEnd + 36., [](const NodePtr& node) { set(node, kCurveNetLagParamLag, 0.3); });
    check(PLUGINID_CURVE_SPRING, viewEnd + 36., nullptr);
    // A relative End stops an unbounded curve's area at the project's last frame, so the view
    // holds the value there.
    check(PLUGINID_CURVE_AREA, kLastFrame, nullptr);
    // An absolute End past the view keeps summing through it, every frame read from the start.
    check(PLUGINID_CURVE_AREA, viewEnd + 36., [&](const NodePtr& node) {
        set(node, kCurveNetAreaParamUnitValues, (double)CurveNetAreaUnitValues::Absolute);
        set(node, kCurveNetOperatorParamUnits, (double)CurveNetUnits::Frames);
        set(node, kCurveNetAreaParamStart, kFirstFrame);
        set(node, kCurveNetAreaParamEnd, viewEnd + 36.);
    });
}
