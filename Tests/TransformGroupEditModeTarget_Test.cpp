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

#include <memory>

#include <gtest/gtest.h>

#include "Engine/AppManager.h"
#include "Engine/EditModeKind.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Settings.h"

#include "Gui/ColorTrackballHud.h"
#include "Gui/ColorTrackballReveal.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/EditModeRulerWidget.h"
#include "Gui/TransformGroupEditModeTarget.h"
#include "Gui/ValueModeDiscWidget.h"

#include "EditModeTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

class TransformGroupEditModeTargetTest
    : public EditModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        EditModeNodeTest::SetUp();
        _transform = create(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM);
        ASSERT_TRUE(bool(_transform));

        _translate = doubleKnob(_transform, kTransformNodeParamTranslate);
        _rotate = doubleKnob(_transform, kTransformNodeParamRotate);
        _scale = doubleKnob(_transform, kTransformNodeParamScale);
        _skewX = doubleKnob(_transform, kTransformNodeParamSkewX);
        _skewY = doubleKnob(_transform, kTransformNodeParamSkewY);
        _center = doubleKnob(_transform, kTransformNodeParamCenter);
        ASSERT_TRUE(_translate && _rotate && _scale && _skewX && _skewY && _center);

        // The group target finds its members' GUIs through the container, as a panel would.
        container().guiFor(_translate);
        container().guiFor(_scale);
        container().guiFor(_skewX);
        container().guiFor(_skewY);
        container().guiFor(_center);

        KnobGuiPtr rotateGui = container().guiFor(_rotate);

        _target = std::dynamic_pointer_cast<TransformGroupEditModeTarget>(makeEditModeTarget(rotateGui.get()));
        ASSERT_TRUE(bool(_target));
    }

    virtual void TearDown() OVERRIDE
    {
        _target.reset();
        _translate.reset();
        _rotate.reset();
        _scale.reset();
        _skewX.reset();
        _skewY.reset();
        _center.reset();
        _transform.reset();
        EditModeNodeTest::TearDown();
    }

    void stroke(double dx,
                double dy)
    {
        ASSERT_TRUE(_target->beginStroke());
        _target->moveStroke(dx, dy, 1.);
        _target->endStroke();
    }

    NodePtr _transform;
    KnobDoublePtr _translate;
    KnobDoublePtr _rotate;
    KnobDoublePtr _scale;
    KnobDoublePtr _skewX;
    KnobDoublePtr _skewY;
    KnobDoublePtr _center;
    std::shared_ptr<TransformGroupEditModeTarget> _target;
};

TEST_F(TransformGroupEditModeTargetTest, EngagingRotateStrokesRotateOnly)
{
    EXPECT_EQ(eEditModeGroupMemberRotate, _target->getMember());
    EXPECT_EQ(_rotate.get(), _target->getKnobGui()->getKnob().get());

    const double rotate = _rotate->getValue(0);
    const double tx = _translate->getValue(0);

    stroke(20., 0.);

    EXPECT_NE(rotate, _rotate->getValue(0));
    EXPECT_DOUBLE_EQ(tx, _translate->getValue(0));
}

TEST_F(TransformGroupEditModeTargetTest, QSwitchesToTranslate)
{
    const double rotate = _rotate->getValue(0);
    const double tx = _translate->getValue(0);
    const double ty = _translate->getValue(1);

    EXPECT_TRUE(_target->handleKey(Qt::Key_Q, Qt::NoModifier, false));
    EXPECT_EQ(eEditModeGroupMemberTranslate, _target->getMember());

    stroke(10., -5.);

    EXPECT_DOUBLE_EQ(tx + 10., _translate->getValue(0));
    EXPECT_DOUBLE_EQ(ty + 5., _translate->getValue(1));
    EXPECT_DOUBLE_EQ(rotate, _rotate->getValue(0));
}

TEST_F(TransformGroupEditModeTargetTest, RStrokesBothSkewsInOneUndoStep)
{
    const double skewX = _skewX->getValue(0);
    const double skewY = _skewY->getValue(0);

    EXPECT_TRUE(_target->handleKey(Qt::Key_R, Qt::NoModifier, false));
    EXPECT_EQ(eEditModeGroupMemberSkew, _target->getMember());

    const int before = container().undoStack.count();

    stroke(10., -10.);

    EXPECT_NE(skewX, _skewX->getValue(0));
    EXPECT_NE(skewY, _skewY->getValue(0));
    ASSERT_EQ(before + 1, container().undoStack.count());

    container().undoStack.undo();
    EXPECT_DOUBLE_EQ(skewX, _skewX->getValue(0));
    EXPECT_DOUBLE_EQ(skewY, _skewY->getValue(0));
}

TEST_F(TransformGroupEditModeTargetTest, SwitchingMemberMidStrokeIsStillOneUndoStep)
{
    const double rotate = _rotate->getValue(0);
    const double tx = _translate->getValue(0);
    const double ty = _translate->getValue(1);
    const int before = container().undoStack.count();

    ASSERT_TRUE(_target->beginStroke());
    _target->moveStroke(20., 0., 1.);
    EXPECT_TRUE(_target->handleKey(Qt::Key_Q, Qt::NoModifier, true));
    EXPECT_EQ(eEditModeGroupMemberTranslate, _target->getMember());
    EXPECT_TRUE(_target->isStroking());
    _target->moveStroke(10., -5., 1.);
    _target->endStroke();

    const double rotated = _rotate->getValue(0);

    EXPECT_NE(rotate, rotated);
    EXPECT_DOUBLE_EQ(tx + 10., _translate->getValue(0));
    EXPECT_DOUBLE_EQ(ty + 5., _translate->getValue(1));
    ASSERT_EQ(before + 1, container().undoStack.count());

    container().undoStack.undo();
    EXPECT_DOUBLE_EQ(rotate, _rotate->getValue(0));
    EXPECT_DOUBLE_EQ(tx, _translate->getValue(0));
    EXPECT_DOUBLE_EQ(ty, _translate->getValue(1));

    container().undoStack.redo();
    EXPECT_DOUBLE_EQ(rotated, _rotate->getValue(0));
    EXPECT_DOUBLE_EQ(tx + 10., _translate->getValue(0));
    EXPECT_DOUBLE_EQ(ty + 5., _translate->getValue(1));
}

TEST_F(TransformGroupEditModeTargetTest, AMemberWithEveryDimensionDisabledCannotBeSwitchedTo)
{
    _translate->setEnabled(0, false);
    _translate->setEnabled(1, false);

    EXPECT_FALSE(_target->hasMember(eEditModeGroupMemberTranslate));
    EXPECT_FALSE(_target->handleKey(Qt::Key_Q, Qt::NoModifier, false));
    EXPECT_EQ(eEditModeGroupMemberRotate, _target->getMember());

    _translate->setEnabled(1, true);
    EXPECT_TRUE(_target->hasMember(eEditModeGroupMemberTranslate));
}

TEST_F(TransformGroupEditModeTargetTest, TwoLocksTheStrokeToY)
{
    EXPECT_TRUE(_target->handleKey(Qt::Key_R, Qt::NoModifier, false));
    EXPECT_TRUE(_target->handleKey(Qt::Key_2, Qt::NoModifier, false));
    EXPECT_EQ(1, _target->getLockDimension());

    const double skewX = _skewX->getValue(0);
    const double skewY = _skewY->getValue(0);

    stroke(10., -10.);

    EXPECT_DOUBLE_EQ(skewX, _skewX->getValue(0));
    EXPECT_NE(skewY, _skewY->getValue(0));

    EXPECT_TRUE(_target->handleKey(Qt::Key_Q, Qt::NoModifier, false));
    EXPECT_EQ(1, _target->getLockDimension());

    const double tx = _translate->getValue(0);
    const double ty = _translate->getValue(1);

    stroke(10., -10.);

    EXPECT_DOUBLE_EQ(tx, _translate->getValue(0));
    EXPECT_DOUBLE_EQ(ty + 10., _translate->getValue(1));
}

TEST_F(TransformGroupEditModeTargetTest, SwitchingToTheActiveMemberIsIgnored)
{
    EXPECT_FALSE(_target->handleKey(Qt::Key_W, Qt::NoModifier, false));
    EXPECT_FALSE(_target->handleKey(Qt::Key_W, Qt::ControlModifier, false));
    EXPECT_EQ(eEditModeGroupMemberRotate, _target->getMember());
}

TEST_F(TransformGroupEditModeTargetTest, HudLightsTheActiveMember)
{
    ColorTrackballHudState state;

    _target->fillHudState(&state);

    ASSERT_EQ(2u, state.chipRows.size());
    ASSERT_EQ(5u, state.chipRows[0].size());
    EXPECT_FALSE(state.chipRows[0][0].lit);
    EXPECT_TRUE(state.chipRows[0][1].lit);
    EXPECT_TRUE(state.chipRows[1][0].dimmed);
    EXPECT_FALSE(state.rateLine.isEmpty());
}

TEST_F(TransformGroupEditModeTargetTest, DirectionLabelsFollowTheActiveMember)
{
    const ColorTrackballRevealLabels rotate = valueModeRevealDirectionLabels(eEditModeKindRotate);
    ColorTrackballRevealLabels labels = _target->directionLabels();

    EXPECT_FALSE(labels.right.isEmpty());
    EXPECT_EQ(rotate.right, labels.right);
    EXPECT_EQ(rotate.left, labels.left);
    EXPECT_EQ(rotate.top, labels.top);
    EXPECT_EQ(rotate.bottom, labels.bottom);

    ASSERT_TRUE(_target->handleKey(Qt::Key_Q, Qt::NoModifier, false));

    const ColorTrackballRevealLabels translate = valueModeRevealDirectionLabels(eEditModeKindTranslate);

    labels = _target->directionLabels();
    EXPECT_EQ(translate.right, labels.right);
    EXPECT_EQ(translate.left, labels.left);
    EXPECT_EQ(translate.top, labels.top);
    EXPECT_EQ(translate.bottom, labels.bottom);
}

TEST_F(TransformGroupEditModeTargetTest, HudValueFollowsTheActiveMember)
{
    ColorTrackballHudState rotate;

    _rotate->setValue(30., ViewSpec::all(), 0);
    _target->fillHudState(&rotate);
    ASSERT_EQ(1u, rotate.values.size());
    EXPECT_TRUE(rotate.values[0].name.isEmpty());
    EXPECT_EQ(colorTrackballHudFormatValue(30., colorTrackballHudValueDecimals(_rotate->getDecimals()[0], false, rotate.gear)),
              rotate.values[0].text);

    ASSERT_TRUE(_target->handleKey(Qt::Key_Q, Qt::NoModifier, false));

    ColorTrackballHudState translate;

    _target->fillHudState(&translate);
    ASSERT_EQ(2u, translate.values.size());
    EXPECT_EQ(QString::fromUtf8("X"), translate.values[0].name);
    EXPECT_EQ(QString::fromUtf8("Y"), translate.values[1].name);
}

TEST_F(TransformGroupEditModeTargetTest, HudValueNamesBothSkews)
{
    _skewX->setValue(0.25, ViewSpec::all(), 0);
    _skewY->setValue(-0.5, ViewSpec::all(), 0);
    ASSERT_TRUE(_target->handleKey(Qt::Key_R, Qt::NoModifier, false));
    ASSERT_EQ(eEditModeGroupMemberSkew, _target->getMember());

    ColorTrackballHudState state;

    _target->fillHudState(&state);
    ASSERT_EQ(2u, state.values.size());
    EXPECT_EQ(QString::fromUtf8("Skew X"), state.values[0].name);
    EXPECT_EQ(QString::fromUtf8("Skew Y"), state.values[1].name);
    EXPECT_EQ(colorTrackballHudFormatValue(0.25, colorTrackballHudValueDecimals(_skewX->getDecimals()[0], false, state.gear)),
              state.values[0].text);
    EXPECT_EQ(colorTrackballHudFormatValue(-0.5, colorTrackballHudValueDecimals(_skewY->getDecimals()[0], false, state.gear)),
              state.values[1].text);
    EXPECT_TRUE(state.values[1].text.startsWith(QChar(0x2212)));
}

TEST_F(TransformGroupEditModeTargetTest, RotateTurnsClockwiseByDefaultAndBackWhenThePreferenceIsOff)
{
    KnobBoolPtr clockwise = appPTR->getCurrentSettings()->getKnobByNameAndType<KnobBool>("editModeRotateClockwise");
    ASSERT_TRUE(bool(clockwise));
    ASSERT_TRUE(appPTR->getCurrentSettings()->getEditModeRotateClockwise());

    // Transform's angles grow counter-clockwise, so clockwise lowers them.
    _rotate->setValue(0., ViewSpec::all(), 0);
    stroke(20., 0.);
    EXPECT_DOUBLE_EQ(-5., _rotate->getValue(0));
    stroke(0., -20.);
    EXPECT_DOUBLE_EQ(-10., _rotate->getValue(0));

    ColorTrackballHudState state;

    _target->fillHudState(&state);
    EXPECT_TRUE(state.rateLine.contains(QString::fromUtf8("= clockwise"))) << state.rateLine.toStdString();
    EXPECT_EQ(valueModeRevealDirectionLabels(eEditModeKindRotate, true).right, _target->directionLabels().right);

    clockwise->setValue(false);
    _rotate->setValue(0., ViewSpec::all(), 0);
    stroke(20., 0.);
    EXPECT_DOUBLE_EQ(5., _rotate->getValue(0));

    ColorTrackballHudState off;

    _target->fillHudState(&off);
    EXPECT_TRUE(off.rateLine.contains(QString::fromUtf8("counter-clockwise"))) << off.rateLine.toStdString();
    EXPECT_EQ(valueModeRevealDirectionLabels(eEditModeKindRotate, false).right, _target->directionLabels().right);
    EXPECT_NE(valueModeRevealDirectionLabels(eEditModeKindRotate, true).right, _target->directionLabels().right);
    clockwise->setValue(true);
}

TEST_F(TransformGroupEditModeTargetTest, ARotateStrokeKeepsItsDirectionWhenThePreferenceFlipsMidStroke)
{
    KnobBoolPtr clockwise = appPTR->getCurrentSettings()->getKnobByNameAndType<KnobBool>("editModeRotateClockwise");
    ASSERT_TRUE(bool(clockwise));
    ASSERT_TRUE(appPTR->getCurrentSettings()->getEditModeRotateClockwise());

    _rotate->setValue(0., ViewSpec::all(), 0);
    ASSERT_TRUE(_target->beginStroke());
    _target->moveStroke(20., 0., 1.);
    EXPECT_DOUBLE_EQ(-5., _rotate->getValue(0));
    clockwise->setValue(false);
    _target->moveStroke(4., 0., 1.);
    EXPECT_DOUBLE_EQ(-6., _rotate->getValue(0));
    _target->endStroke();

    stroke(20., 0.);
    EXPECT_DOUBLE_EQ(-1., _rotate->getValue(0));
    clockwise->setValue(true);
}

TEST_F(TransformGroupEditModeTargetTest, RotateShowsTheRulerWithAnglesFallingToTheRight)
{
    ColorTrackballReveal reveal;

    _rotate->setValue(30., ViewSpec::all(), 0);
    _target->syncReveal(&reveal, false);
    ASSERT_TRUE(reveal.isShowingRuler());
    EXPECT_EQ(eEditModeKindRotate, reveal.getRuler()->getKind());
    EXPECT_DOUBLE_EQ(30., reveal.getRuler()->getInput().current);
    EXPECT_LT(reveal.getRuler()->getInput().valuePerPixel, 0.);

    // Translate is a two-axis pad, so it keeps the disc.
    EXPECT_TRUE(_target->handleKey(Qt::Key_Q, Qt::NoModifier, false));
    _target->syncReveal(&reveal, false);
    EXPECT_FALSE(reveal.isShowingRuler());
    EXPECT_TRUE(reveal.getModeWidget() == reveal.getValueDisc());
}

} // namespace
