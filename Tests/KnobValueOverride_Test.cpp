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

#include <list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobDriver.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderContext.h"
#include "Engine/TimeLine.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// Gives value at every frame, or base + time * slope when slope is set; gives nothing when empty.
// An additive one adds what it gives to the knob's own value.
class TestOverride
    : public KnobValueOverride {
public:
    TestOverride(double value,
                 double slope = 0.,
                 bool empty = false,
                 bool additive = false)
        : _value(value)
        , _slope(slope)
        , _empty(empty)
        , _additive(additive)
    {
    }

    virtual bool valueAt(double time,
                         double* out) const OVERRIDE FINAL
    {
        if (_empty) {
            return false;
        }
        *out = _value + time * _slope;

        return true;
    }

    virtual void appendContentHash(ContentHasher& h) const OVERRIDE FINAL
    {
        h.appendBool(_empty);
        h.appendDouble(_value);
        h.appendDouble(_slope);
    }

    virtual bool variesOverTime() const OVERRIDE FINAL
    {
        return _empty || (_slope != 0.);
    }

    virtual bool isAdditive() const OVERRIDE FINAL
    {
        return _additive;
    }

private:
    double _value;
    double _slope;
    bool _empty;
    bool _additive;
};

KnobValueOverridePtr
makeOverride(double value,
             double slope = 0.,
             bool empty = false,
             bool additive = false)
{
    return std::make_shared<const TestOverride>(value, slope, empty, additive);
}

class KnobValueOverrideTest
    : public BaseTest {
protected:
    KnobColorPtr gradeMultiply(NodePtr* gradeOut = NULL)
    {
        NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
        if (gradeOut) {
            *gradeOut = grade;
        }
        if (!grade) {
            return KnobColorPtr();
        }

        return std::dynamic_pointer_cast<KnobColor>(grade->getKnobByName(kGradeParamMultiply));
    }
};

// The parameter is whether the override is additive.
class KnobValueOverrideModeTest
    : public KnobValueOverrideTest,
      public ::testing::WithParamInterface<bool> {
};
} // anonymous namespace

TEST_F(KnobValueOverrideTest, WinsOverKeysExpressionDriverAndLink)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);

    // Keys.
    multiply->setValueAtTime(1., 0.25, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    multiply->setValueAtTime(10., 0.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(7.)));
    EXPECT_DOUBLE_EQ(7., multiply->getValueAtTime(1., 0));
    EXPECT_DOUBLE_EQ(7., multiply->getValueAtTime(5., 0));
    EXPECT_DOUBLE_EQ(7., multiply->getValue(0));
    // Only the overridden dimension changes.
    EXPECT_DOUBLE_EQ(1., multiply->getValueAtTime(1., 1));
    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_DOUBLE_EQ(0.25, multiply->getValueAtTime(1., 0));

    // A per-frame override follows the asked time.
    ASSERT_TRUE(multiply->setValueOverride(1, makeOverride(1., 2.)));
    EXPECT_DOUBLE_EQ(3., multiply->getValueAtTime(1., 1));
    EXPECT_DOUBLE_EQ(9., multiply->getValueAtTime(4., 1));
    ASSERT_TRUE(multiply->setValueOverride(1, KnobValueOverridePtr()));

    // Expression.
    multiply->setExpression(2, "0.125", false, true);
    EXPECT_DOUBLE_EQ(0.125, multiply->getValueAtTime(1., 2));
    ASSERT_TRUE(multiply->setValueOverride(2, makeOverride(4.)));
    EXPECT_DOUBLE_EQ(4., multiply->getValueAtTime(1., 2));
    ASSERT_TRUE(multiply->setValueOverride(2, KnobValueOverridePtr()));
    EXPECT_DOUBLE_EQ(0.125, multiply->getValueAtTime(1., 2));

    // Context-variable driver.
    ASSERT_TRUE(multiply->setDriver(1, std::make_shared<const KnobDriver>(kKnobDriverDefaultVariable, 1., 2., KnobDriver::eEasingLinear)));
    ASSERT_TRUE(multiply->setValueOverride(1, makeOverride(6.)));
    {
        ActionContextScope scope(true, RenderContext::Builder().set(RenderContextName::loop("t"), 1.).build());
        EXPECT_DOUBLE_EQ(6., multiply->getValueAtTime(1., 1));
    }

    // Link: the slave's override wins over its master.
    KnobColorPtr other = gradeMultiply();
    ASSERT_TRUE(other != nullptr);
    other->setValue(0.75, ViewSpec::all(), 0);
    KnobColorPtr slave = gradeMultiply();
    ASSERT_TRUE(slave != nullptr);
    ASSERT_TRUE(slave->slaveTo(0, other, 0));
    EXPECT_DOUBLE_EQ(0.75, slave->getValue(0));
    ASSERT_TRUE(slave->setValueOverride(0, makeOverride(5.)));
    EXPECT_DOUBLE_EQ(5., slave->getValue(0));
    EXPECT_DOUBLE_EQ(5., slave->getValueAtTime(3., 0));
    EXPECT_DOUBLE_EQ(0.75, other->getValue(0));

    // An override with nothing to give yields the knob's own value.
    ASSERT_TRUE(slave->setValueOverride(0, makeOverride(5., 0., true)));
    EXPECT_DOUBLE_EQ(0.75, slave->getValue(0));
}

TEST_F(KnobValueOverrideTest, ClearRestoresKeysBitwise)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    multiply->setValueAtTime(1., 0.3, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    multiply->setValueAtTime(7., 1.7, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    const double before1 = multiply->getValueAtTime(1., 0);
    const double before4 = multiply->getValueAtTime(4.5, 0);
    const int keys = multiply->getKeyFramesCount(ViewIdx(0), 0);

    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(9., 0.5)));
    EXPECT_DOUBLE_EQ(9.5, multiply->getValueAtTime(1., 0));
    EXPECT_EQ(keys, multiply->getKeyFramesCount(ViewIdx(0), 0));
    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));

    EXPECT_EQ(keys, multiply->getKeyFramesCount(ViewIdx(0), 0));
    EXPECT_EQ(before1, multiply->getValueAtTime(1., 0));
    EXPECT_EQ(before4, multiply->getValueAtTime(4.5, 0));
    EXPECT_FALSE(multiply->hasValueOverrides());
}

TEST_F(KnobValueOverrideTest, HashMovesAndReturns)
{
    NodePtr grade;
    KnobColorPtr multiply = gradeMultiply(&grade);
    ASSERT_TRUE(multiply != nullptr);
    const U64 knobBefore = multiply->getContentHash();
    const U64 nodeBefore = grade->getContentHash();

    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(2.)));
    const U64 knobFirst = multiply->getContentHash();
    EXPECT_NE(knobBefore, knobFirst);
    EXPECT_NE(nodeBefore, grade->getContentHash());

    // A new override object giving other values moves the hash again; an equal one does not.
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(3.)));
    EXPECT_NE(knobFirst, multiply->getContentHash());
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(2.)));
    EXPECT_EQ(knobFirst, multiply->getContentHash());

    // The stored value still counts below the override, since an empty one falls back to it.
    multiply->setValue(0.5, ViewSpec::all(), 0);
    EXPECT_NE(knobFirst, multiply->getContentHash());
    multiply->setValue(1., ViewSpec::all(), 0);
    EXPECT_EQ(knobFirst, multiply->getContentHash());

    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_EQ(knobBefore, multiply->getContentHash());
    EXPECT_EQ(nodeBefore, grade->getContentHash());
}

TEST_F(KnobValueOverrideTest, IntAndBoolRound)
{
    NodePtr loopEnd = createNode(QString::fromUtf8(PLUGINID_NATRON_LOOPEND));
    ASSERT_TRUE(loopEnd != nullptr);
    KnobIntPtr iterations = std::dynamic_pointer_cast<KnobInt>(loopEnd->getKnobByName(kLoopEndParamIterations));
    ASSERT_TRUE(iterations != nullptr);
    ASSERT_TRUE(iterations->canHaveValueOverride());
    ASSERT_TRUE(iterations->setValueOverride(0, makeOverride(3.6)));
    EXPECT_EQ(4, iterations->getValue(0));
    ASSERT_TRUE(iterations->setValueOverride(0, makeOverride(2.4)));
    EXPECT_EQ(2, iterations->getValueAtTime(1., 0));

    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(grade != nullptr);
    KnobBoolPtr clampBlack = std::dynamic_pointer_cast<KnobBool>(grade->getKnobByName(kGradeParamClampBlack));
    ASSERT_TRUE(clampBlack != nullptr);
    clampBlack->setValue(false, ViewSpec::all(), 0);
    ASSERT_TRUE(clampBlack->setValueOverride(0, makeOverride(0.7)));
    EXPECT_TRUE(clampBlack->getValue(0));
    ASSERT_TRUE(clampBlack->setValueOverride(0, makeOverride(0.2)));
    EXPECT_FALSE(clampBlack->getValueAtTime(1., 0));
    clampBlack->setValue(true, ViewSpec::all(), 0);
    EXPECT_FALSE(clampBlack->getValue(0));
}

TEST_F(KnobValueOverrideTest, StringKnobIgnores)
{
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
    ASSERT_TRUE(grade != nullptr);
    KnobStringPtr text = AppManager::createKnob<KnobString>(grade->getEffectInstance().get(), std::string("overrideText"), 1, false);
    ASSERT_TRUE(text != nullptr);
    text->setValue(std::string("kept"), ViewSpec::all(), 0);
    EXPECT_FALSE(text->canHaveValueOverride());
    EXPECT_FALSE(text->setValueOverride(0, makeOverride(1.)));
    EXPECT_FALSE(text->hasValueOverrides());
    EXPECT_EQ(std::string("kept"), text->getValue(0));

    KnobColorPtr multiply = std::dynamic_pointer_cast<KnobColor>(grade->getKnobByName(kGradeParamMultiply));
    ASSERT_TRUE(multiply != nullptr);
    EXPECT_FALSE(multiply->setValueOverride(multiply->getDimension(), makeOverride(1.)));
    EXPECT_FALSE(multiply->setValueOverride(-1, makeOverride(1.)));
}

TEST_F(KnobValueOverrideTest, NotTimeIndependent)
{
    NodePtr grade;
    KnobColorPtr multiply = gradeMultiply(&grade);
    ASSERT_TRUE(multiply != nullptr);
    EffectInstancePtr effect = grade->getEffectInstance();
    ASSERT_TRUE(effect != nullptr);
    const bool animatedBefore = effect->getHasAnimation();

    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(1., 1.)));
    EXPECT_TRUE(effect->getHasAnimation());
    EXPECT_NE(multiply->getValueAtTime(1., 0), multiply->getValueAtTime(2., 0));

    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_EQ(animatedBefore, effect->getHasAnimation());
}

TEST_F(KnobValueOverrideTest, UserEditRefusedKeysUntouched)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    multiply->setValueAtTime(1., 0.25, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    multiply->setValueAtTime(5., 0.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(3.)));
    const U64 hash = multiply->getContentHash();

    EXPECT_EQ(KnobHelper::eValueChangedReturnCodeNothingChanged,
              multiply->setValueAtTime(3., 0.9, ViewSpec::all(), 0, eValueChangedReasonUserEdited));
    EXPECT_EQ(KnobHelper::eValueChangedReturnCodeNothingChanged,
              multiply->setValue(0.9, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL));
    const KnobIPtr asKnob = multiply;
    asKnob->deleteValueAtTime(eCurveChangeReasonCurveEditor, 1., ViewSpec::all(), 0, false);
    EXPECT_FALSE(multiply->moveValueAtTime(eCurveChangeReasonDopeSheet, 5., ViewSpec::all(), 0, 1., 0., NULL));
    EXPECT_FALSE(multiply->setInterpolationAtTime(eCurveChangeReasonCurveEditor, ViewSpec::all(), 0, 1., eKeyframeTypeConstant, NULL));
    asKnob->deleteAnimationAfterTime(0., ViewSpec::all(), 0, eValueChangedReasonUserEdited);

    EXPECT_EQ(2, multiply->getKeyFramesCount(ViewIdx(0), 0));
    EXPECT_EQ(hash, multiply->getContentHash());
    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_DOUBLE_EQ(0.25, multiply->getValueAtTime(1., 0));
    EXPECT_DOUBLE_EQ(0.5, multiply->getValueAtTime(5., 0));

    // Undriven dimensions still take user edits.
    EXPECT_NE(KnobHelper::eValueChangedReturnCodeNothingChanged,
              multiply->setValue(0.9, ViewSpec::all(), 1, eValueChangedReasonUserEdited, NULL));
}

TEST_F(KnobValueOverrideTest, GuiEditRefused)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    multiply->setValue(0.5, ViewSpec::all(), 0);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(3.)));
    EXPECT_TRUE(multiply->refusesDrivenEdit(0, eValueChangedReasonNatronGuiEdited));
    EXPECT_FALSE(multiply->refusesDrivenEdit(1, eValueChangedReasonNatronGuiEdited));
    EXPECT_TRUE(multiply->refusesDrivenEdit(-1, eValueChangedReasonUserEdited));
    EXPECT_FALSE(multiply->refusesDrivenEdit(0, eValueChangedReasonNatronInternalEdited));
    EXPECT_FALSE(multiply->refusesDrivenEdit(0, eValueChangedReasonPluginEdited));

    EXPECT_EQ(KnobHelper::eValueChangedReturnCodeNothingChanged,
              multiply->setValue(0.9, ViewSpec::all(), 0, eValueChangedReasonNatronGuiEdited, NULL));
    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_DOUBLE_EQ(0.5, multiply->getValue(0));

    // The message names the knob and where to edit it.
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(3.)));
    const std::string message = multiply->getDrivenEditMessage(0);
    EXPECT_NE(std::string::npos, message.find(kGradeParamMultiply));
    EXPECT_NE(std::string::npos, message.find("turn the export off"));
}

TEST_F(KnobValueOverrideTest, InternalWriteStillStored)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    multiply->setValue(0.5, ViewSpec::all(), 0);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(3.)));

    multiply->setValue(0.8, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, NULL);
    multiply->setValue(0.6, ViewSpec::all(), 0, eValueChangedReasonPluginEdited, NULL);
    EXPECT_DOUBLE_EQ(3., multiply->getValue(0));
    multiply->setValueAtTime(2., 0.4, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    EXPECT_EQ(1, multiply->getKeyFramesCount(ViewIdx(0), 0));

    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_DOUBLE_EQ(0.4, multiply->getValueAtTime(2., 0));
}

TEST_F(KnobValueOverrideTest, SetExpressionRefusedForUser)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(3.)));

    multiply->setExpression(0, "0.25", false, true, eValueChangedReasonUserEdited);
    EXPECT_TRUE(multiply->getExpression(0).empty());
    multiply->setExpression(0, "0.25", false, true, eValueChangedReasonNatronGuiEdited);
    EXPECT_TRUE(multiply->getExpression(0).empty());

    multiply->setExpression(0, "0.25", false, true);
    EXPECT_FALSE(multiply->getExpression(0).empty());
    EXPECT_DOUBLE_EQ(3., multiply->getValue(0));
    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_DOUBLE_EQ(0.25, multiply->getValueAtTime(1., 0));
}

TEST_F(KnobValueOverrideTest, RefreshesOnTimeChangeOnlyWhenTheOverrideVaries)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    EXPECT_FALSE(multiply->refreshesOnTimeChange());

    // Keys under a constant override do not reach the value.
    multiply->setValueAtTime(1., 0.25, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    multiply->setValueAtTime(10., 0.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    EXPECT_TRUE(multiply->refreshesOnTimeChange(0));
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(7.)));
    EXPECT_FALSE(multiply->refreshesOnTimeChange(0));
    EXPECT_FALSE(multiply->refreshesOnTimeChange());

    ASSERT_TRUE(multiply->setValueOverride(1, makeOverride(1., 2.)));
    EXPECT_FALSE(multiply->refreshesOnTimeChange(0));
    EXPECT_TRUE(multiply->refreshesOnTimeChange(1));
    EXPECT_TRUE(multiply->refreshesOnTimeChange());

    // An override with no value leaves the knob's own, which may vary.
    ASSERT_TRUE(multiply->setValueOverride(1, makeOverride(0., 0., true)));
    EXPECT_TRUE(multiply->refreshesOnTimeChange(1));

    ASSERT_TRUE(multiply->setValueOverride(1, KnobValueOverridePtr()));
    EXPECT_FALSE(multiply->refreshesOnTimeChange());
    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_TRUE(multiply->refreshesOnTimeChange());
}

TEST_F(KnobValueOverrideTest, TimeChangeNotifiesOnlyAVaryingOverride)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    ASSERT_TRUE(bool(multiply->getSignalSlotHandler()));

    int timeChanges = 0;
    QMetaObject::Connection observer = QObject::connect(multiply->getSignalSlotHandler().get(), &KnobSignalSlotHandler::valueChanged,
                                                        [&timeChanges](ViewSpec, int, int reason) {
                                                            if (reason == eValueChangedReasonTimeChanged) {
                                                                ++timeChanges;
                                                            }
                                                        });
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(7.)));
    multiply->onTimeChanged(false, 10.);
    const int constantChanges = timeChanges;
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(1., 2.)));
    multiply->onTimeChanged(false, 10.);
    QObject::disconnect(observer);

    EXPECT_EQ(0, constantChanges);
    EXPECT_EQ(1, timeChanges);
}

// The tracker's table shows a track's centre through the context's centerKnobValueChanged, which a
// frame change has to send for a centre an override drives.
TEST_F(KnobValueOverrideTest, DrivenTrackCentreNotifiesTheTableOnTimeChange)
{
    NodePtr tracker = createNode(QString::fromUtf8(PLUGINID_NATRON_TRACKER));
    ASSERT_TRUE(bool(tracker));
    TrackerContextPtr context = tracker->getTrackerContext();
    ASSERT_TRUE(bool(context));
    TrackMarkerPtr marker = context->createMarker();
    ASSERT_TRUE(bool(marker));
    KnobDoublePtr centre = marker->getCenterKnob();
    ASSERT_TRUE(bool(centre));
    ASSERT_TRUE(centre->setValueOverride(0, makeOverride(5., 2.)));
    ASSERT_TRUE(centre->setValueOverride(1, makeOverride(3.)));

    std::vector<int> notified;
    QObject receiver;
    QObject::connect(context.get(), &TrackerContext::centerKnobValueChanged, &receiver,
                     [&notified, marker](TrackMarkerPtr changed, int dimension, int reason) {
                         if ((changed == marker) && (reason == eValueChangedReasonTimeChanged)) {
                             notified.push_back(dimension);
                         }
                     });
    marker->refreshAfterTimeChange(false, 10.);

    ASSERT_EQ(1u, notified.size());
    EXPECT_EQ(-1, notified[0]);
    EXPECT_DOUBLE_EQ(25., centre->getValueAtTime(10., 0));
}

TEST_P(KnobValueOverrideModeTest, ComposesWithKeys)
{
    const bool additive = GetParam();
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    multiply->setValueAtTime(1., 0.25, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    multiply->setValueAtTime(10., 0.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    const double times[] = { 1., 4., 10. };
    double own[3];
    for (int i = 0; i < 3; ++i) {
        own[i] = multiply->getValueAtTime(times[i], 0);
    }
    const double ownNow = multiply->getValue(0);

    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(2., 0.125, false, additive)));
    for (int i = 0; i < 3; ++i) {
        const double layer = 2. + times[i] * 0.125;
        EXPECT_EQ(additive ? own[i] + layer : layer, multiply->getValueAtTime(times[i], 0));
    }
    const double layerNow = 2. + multiply->getCurrentTime() * 0.125;
    EXPECT_EQ(additive ? ownNow + layerNow : layerNow, multiply->getValue(0));
    EXPECT_DOUBLE_EQ(1., multiply->getValueAtTime(4., 1));

    // An override with no value leaves the own value in either mode.
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(2., 0., true, additive)));
    EXPECT_EQ(own[1], multiply->getValueAtTime(4., 0));

    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(own[i], multiply->getValueAtTime(times[i], 0));
    }
}

TEST_P(KnobValueOverrideModeTest, ComposesWithStaticValueAndRounds)
{
    const bool additive = GetParam();
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    multiply->setValue(0.75, ViewSpec::all(), 0);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(0.5, 0., false, additive)));
    EXPECT_EQ(additive ? 1.25 : 0.5, multiply->getValue(0));
    EXPECT_EQ(additive ? 1.25 : 0.5, multiply->getValueAtTime(3., 0));

    NodePtr loopEnd = createNode(QString::fromUtf8(PLUGINID_NATRON_LOOPEND));
    ASSERT_TRUE(loopEnd != nullptr);
    KnobIntPtr iterations = std::dynamic_pointer_cast<KnobInt>(loopEnd->getKnobByName(kLoopEndParamIterations));
    ASSERT_TRUE(iterations != nullptr);
    iterations->setValue(3, ViewSpec::all(), 0);
    ASSERT_TRUE(iterations->setValueOverride(0, makeOverride(1.6, 0., false, additive)));
    EXPECT_EQ(additive ? 5 : 2, iterations->getValue(0));
    EXPECT_EQ(additive ? 5 : 2, iterations->getValueAtTime(1., 0));
}

TEST_P(KnobValueOverrideModeTest, RefreshesWhenOwnKeysShowThrough)
{
    const bool additive = GetParam();
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    multiply->setValueAtTime(1., 0.25, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    multiply->setValueAtTime(10., 0.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(7., 0., false, additive)));
    EXPECT_EQ(additive, multiply->refreshesOnTimeChange(0));

    // A constant additive override over a constant knob needs no refresh either.
    EXPECT_FALSE(multiply->refreshesOnTimeChange(1));
    ASSERT_TRUE(multiply->setValueOverride(1, makeOverride(7., 0., false, additive)));
    EXPECT_FALSE(multiply->refreshesOnTimeChange(1));
    ASSERT_TRUE(multiply->setValueOverride(1, makeOverride(7., 1., false, additive)));
    EXPECT_TRUE(multiply->refreshesOnTimeChange(1));
}

INSTANTIATE_TEST_CASE_P(Modes, KnobValueOverrideModeTest, ::testing::Values(false, true));

TEST_F(KnobValueOverrideTest, ModeMovesHash)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(2.)));
    const U64 replaced = multiply->getContentHash();
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(2., 0., false, true)));
    const U64 added = multiply->getContentHash();
    EXPECT_NE(replaced, added);

    // Below an additive override the own value always counts.
    multiply->setValue(0.5, ViewSpec::all(), 0);
    EXPECT_NE(added, multiply->getContentHash());
    multiply->setValue(1., ViewSpec::all(), 0);
    EXPECT_EQ(added, multiply->getContentHash());

    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(2.)));
    EXPECT_EQ(replaced, multiply->getContentHash());
}

TEST_F(KnobValueOverrideTest, AdditiveUserEditStoresOwnValue)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    multiply->setValueAtTime(1., 0.25, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    multiply->setValueAtTime(5., 0.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(1., 0.1, false, true)));
    EXPECT_FALSE(multiply->refusesDrivenEdit(0, eValueChangedReasonUserEdited));
    EXPECT_FALSE(multiply->refusesDrivenEdit(-1, eValueChangedReasonNatronGuiEdited));

    // A user's value is what the knob shows; the key holds it less the layer.
    EXPECT_NE(KnobHelper::eValueChangedReturnCodeNothingChanged,
              multiply->setValueAtTime(3., 2., ViewSpec::all(), 0, eValueChangedReasonUserEdited));
    EXPECT_DOUBLE_EQ(2., multiply->getValueAtTime(3., 0));
    EXPECT_DOUBLE_EQ(1.35, multiply->getValueAtTime(1., 0));
    EXPECT_EQ(3, multiply->getKeyFramesCount(ViewIdx(0), 0));

    // An internal write is stored as given.
    multiply->setValueAtTime(5., 0.75, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);

    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_NEAR(0.7, multiply->getValueAtTime(3., 0), 1e-12);
    EXPECT_DOUBLE_EQ(0.25, multiply->getValueAtTime(1., 0));
    EXPECT_DOUBLE_EQ(0.75, multiply->getValueAtTime(5., 0));

    // A replacing override still refuses the same edit.
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(1.)));
    EXPECT_TRUE(multiply->refusesDrivenEdit(0, eValueChangedReasonUserEdited));
    EXPECT_EQ(KnobHelper::eValueChangedReturnCodeNothingChanged,
              multiply->setValueAtTime(3., 2., ViewSpec::all(), 0, eValueChangedReasonUserEdited));
}

TEST_F(KnobValueOverrideTest, AdditiveEditReplayedAtAnotherFrameStoresTheSameOwnValue)
{
    KnobColorPtr multiply = gradeMultiply();
    ASSERT_TRUE(multiply != nullptr);
    ASSERT_TRUE(multiply->setValueOverride(0, makeOverride(1., 0.1, false, true)));
    multiply->setValue(0.5, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, NULL);

    getApp()->getTimeLine()->seekFrame(10, false, NULL, eTimelineChangeReasonOtherSeek);
    ASSERT_DOUBLE_EQ(10., multiply->getCurrentTime());
    const double before = multiply->getValue(0);
    EXPECT_DOUBLE_EQ(2.5, before);
    multiply->setValue(3., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_DOUBLE_EQ(1., multiply->getValueBelowOverride(0, ViewSpec::current(), true));

    // At the edit's own frame the replay is the value itself, so the store is unchanged bit for bit.
    EXPECT_EQ(before, multiply->replayedEditValue(before, 10., 0, eValueChangedReasonUserEdited));

    getApp()->getTimeLine()->seekFrame(20, false, NULL, eTimelineChangeReasonOtherSeek);
    multiply->setValue(multiply->replayedEditValue(before, 10., 0, eValueChangedReasonUserEdited), ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_NEAR(0.5, multiply->getValueBelowOverride(0, ViewSpec::current(), true), 1e-12);
    EXPECT_NEAR(3.5, multiply->getValue(0), 1e-12);

    multiply->setValue(multiply->replayedEditValue(3., 10., 0, eValueChangedReasonUserEdited), ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_NEAR(1., multiply->getValueBelowOverride(0, ViewSpec::current(), true), 1e-12);

    // Without an additive override, or for an internal write, nothing is offset.
    EXPECT_EQ(3., multiply->replayedEditValue(3., 10., 0, eValueChangedReasonNatronInternalEdited));
    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_EQ(3., multiply->replayedEditValue(3., 10., 0, eValueChangedReasonUserEdited));
}
