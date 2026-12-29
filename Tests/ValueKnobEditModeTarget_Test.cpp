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
#include <memory>
#include <vector>

#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/EditModeKind.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Filter/Blur.h"

#include "Gui/ColorTrackballHud.h"
#include "Gui/ColorTrackballReveal.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/EditModeRulerWidget.h"
#include "Gui/KnobGuiValue.h"
#include "Gui/ValueKnobEditModeTarget.h"
#include "Gui/ValueModeDiscWidget.h"

#include "EditModeTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

class ValueKnobEditModeTargetTest
    : public EditModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        EditModeNodeTest::SetUp();
        _blur = create(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR);
        ASSERT_TRUE(bool(_blur));
        _size = doubleKnob(_blur, kBlurParamSize);
        ASSERT_TRUE(bool(_size));
        ASSERT_EQ(2, _size->getDimension());
        _size->setValue(10., ViewSpec::all(), 0);
        _size->setValue(10., ViewSpec::all(), 1);
        _sizeGui = container().guiFor(_size);
        ASSERT_TRUE(bool(_sizeGui));

        _target = std::dynamic_pointer_cast<ValueKnobEditModeTarget>(makeEditModeTarget(_sizeGui.get()));
        ASSERT_TRUE(bool(_target));
    }

    virtual void TearDown() OVERRIDE
    {
        _target.reset();
        _sizeGui.reset();
        _size.reset();
        _blur.reset();
        EditModeNodeTest::TearDown();
    }

    void stroke(double dx,
                double dy)
    {
        ASSERT_TRUE(_target->beginStroke());
        _target->moveStroke(dx, dy, 1.);
        _target->endStroke();
    }

    QString sizeText(double value,
                     double gear = 1.) const
    {
        return colorTrackballHudFormatValue(value, colorTrackballHudValueDecimals(_size->getDecimals()[0], false, gear));
    }

    NodePtr _blur;
    KnobDoublePtr _size;
    KnobGuiPtr _sizeGui;
    std::shared_ptr<ValueKnobEditModeTarget> _target;
};

TEST_F(ValueKnobEditModeTargetTest, BlurSizeIsALoneValueTarget)
{
    EXPECT_EQ(_sizeGui.get(), _target->getKnobGui());
    EXPECT_NE(eEditModeKindIneligible, _target->getKind());
    EXPECT_NE(eEditModeKindColor, _target->getKind());
    EXPECT_EQ(kEditModeLockAll, _target->getLockDimension());
}

TEST_F(ValueKnobEditModeTargetTest, StrokeMovesBothDimensionsUniformly)
{
    stroke(40., 0.);

    const double x = _size->getValue(0);
    const double y = _size->getValue(1);

    EXPECT_NE(10., x);
    EXPECT_DOUBLE_EQ(x, y);
    EXPECT_EQ(1, container().undoStack.count());

    container().undoStack.undo();
    EXPECT_DOUBLE_EQ(10., _size->getValue(0));
    EXPECT_DOUBLE_EQ(10., _size->getValue(1));
}

TEST_F(ValueKnobEditModeTargetTest, QLocksTheStrokeToX)
{
    EXPECT_TRUE(_target->handleKey(Qt::Key_Q, Qt::NoModifier, false));
    EXPECT_EQ(0, _target->getLockDimension());

    stroke(40., 0.);

    EXPECT_NE(10., _size->getValue(0));
    EXPECT_DOUBLE_EQ(10., _size->getValue(1));

    EXPECT_TRUE(_target->handleKey(Qt::Key_A, Qt::NoModifier, false));
    EXPECT_EQ(kEditModeLockAll, _target->getLockDimension());
}

TEST_F(ValueKnobEditModeTargetTest, LockKeysPastTheDimensionCountAndModifiedKeysAreIgnored)
{
    EXPECT_FALSE(_target->handleKey(Qt::Key_E, Qt::NoModifier, false));
    EXPECT_FALSE(_target->handleKey(Qt::Key_R, Qt::NoModifier, false));
    EXPECT_FALSE(_target->handleKey(Qt::Key_Q, Qt::ControlModifier, false));
    EXPECT_EQ(kEditModeLockAll, _target->getLockDimension());
}

TEST_F(ValueKnobEditModeTargetTest, HudShowsTheLockChipsAndARateLine)
{
    ColorTrackballHudState state;

    _target->fillHudState(&state);

    ASSERT_FALSE(state.chipRows.empty());
    EXPECT_FALSE(state.rateLine.isEmpty());
    EXPECT_TRUE(state.knobLabel.contains(QString::fromUtf8(kBlurParamSize)));
}

TEST_F(ValueKnobEditModeTargetTest, DirectionLabelsAreTheKindsRevealLabels)
{
    ASSERT_EQ(eEditModeKindSize, _target->getKind());

    const ColorTrackballRevealLabels expected = valueModeRevealDirectionLabels(eEditModeKindSize);
    const ColorTrackballRevealLabels labels = _target->directionLabels();

    EXPECT_FALSE(labels.right.isEmpty());
    EXPECT_EQ(expected.right, labels.right);
    EXPECT_EQ(expected.left, labels.left);
    EXPECT_EQ(expected.top, labels.top);
    EXPECT_EQ(expected.bottom, labels.bottom);
}

TEST_F(ValueKnobEditModeTargetTest, HudValueNamesEachDimensionOfAnUnfoldedRow)
{
    _size->setValue(12., ViewSpec::all(), 1);

    ColorTrackballHudState state;

    _target->fillHudState(&state);
    ASSERT_EQ(2u, state.values.size());
    EXPECT_EQ(QString::fromUtf8("X"), state.values[0].name);
    EXPECT_EQ(QString::fromUtf8("Y"), state.values[1].name);
    EXPECT_EQ(sizeText(10.), state.values[0].text);
    EXPECT_EQ(sizeText(12.), state.values[1].text);
    EXPECT_FALSE(state.values[0].dimmed);
    EXPECT_FALSE(state.values[1].dimmed);
}

TEST_F(ValueKnobEditModeTargetTest, HudValueDimsTheDimensionsTheLockLeavesAlone)
{
    ASSERT_TRUE(_target->handleKey(Qt::Key_W, Qt::NoModifier, false));
    ASSERT_EQ(1, _target->getLockDimension());

    ColorTrackballHudState state;

    _target->fillHudState(&state);
    ASSERT_EQ(2u, state.values.size());
    EXPECT_TRUE(state.values[0].dimmed);
    EXPECT_FALSE(state.values[1].dimmed);
}

TEST_F(ValueKnobEditModeTargetTest, HudValueShowsOneDecimalMoreAtASlowGear)
{
    ColorTrackballHudState state;

    state.gear = 0.1;
    _target->fillHudState(&state);
    ASSERT_EQ(2u, state.values.size());
    EXPECT_EQ(sizeText(10., 0.1), state.values[0].text);
    EXPECT_NE(sizeText(10.), state.values[0].text);
}

TEST_F(ValueKnobEditModeTargetTest, HudValueFollowsTheStrokeAndTheUndo)
{
    ASSERT_TRUE(_target->beginStroke());
    _target->moveStroke(40., 0., 1.);

    ColorTrackballHudState during;

    during.strokeActive = true;
    _target->fillHudState(&during);
    ASSERT_EQ(2u, during.values.size());
    EXPECT_NE(sizeText(10.), during.values[0].text);
    EXPECT_EQ(sizeText(_size->getValue(0)), during.values[0].text);
    _target->endStroke();

    ColorTrackballHudState after;

    _target->fillHudState(&after);
    ASSERT_EQ(2u, after.values.size());
    EXPECT_EQ(during.values[0].text, after.values[0].text);

    container().undoStack.undo();

    ColorTrackballHudState undone;

    _target->fillHudState(&undone);
    ASSERT_EQ(2u, undone.values.size());
    EXPECT_EQ(sizeText(10.), undone.values[0].text);
}

TEST_F(ValueKnobEditModeTargetTest, HudValueOfAnIntIsAWholeNumber)
{
    KnobIntPtr iterations = _blur->getEffectInstance()->createIntKnob("iterations", "Iterations", 1);

    ASSERT_TRUE(bool(iterations));
    iterations->setValue(7, ViewSpec::all(), 0);

    KnobGuiPtr gui = container().guiFor(iterations);

    ASSERT_TRUE(bool(gui));

    std::shared_ptr<EditModeTarget> target = makeEditModeTarget(gui.get());

    ASSERT_TRUE(bool(target));

    ColorTrackballHudState state;

    state.gear = 0.1;
    target->fillHudState(&state);
    ASSERT_EQ(1u, state.values.size());
    EXPECT_TRUE(state.values[0].name.isEmpty());
    EXPECT_EQ(QString::fromUtf8("7"), state.values[0].text);
}

TEST_F(ValueKnobEditModeTargetTest, HudValueOfAFoldedRowIsOneNumber)
{
    // Only a row with real widgets can fold.
    QWidget page;

    new QVBoxLayout(&page);

    EditModeTestContainer panel(&page);
    KnobGuiPtr gui = std::make_shared<KnobGuiDouble>(_size, &panel);

    gui->initialize();

    QWidget* label = new QWidget(&page);
    QWidget* field = new QWidget(&page);
    QHBoxLayout* fieldLayout = new QHBoxLayout(field);

    fieldLayout->setContentsMargins(0, 0, 0, 0);
    gui->createGUI(field, label, 0, 0, fieldLayout, true, 0, std::vector<KnobIPtr>());
    page.layout()->addWidget(field);
    panel.guis[_size.get()] = gui;

    KnobGuiValue* valueGui = dynamic_cast<KnobGuiValue*>(gui.get());

    ASSERT_TRUE(valueGui != 0);
    ASSERT_FALSE(valueGui->getAllDimensionsVisible());

    std::shared_ptr<EditModeTarget> target = makeEditModeTarget(gui.get());

    ASSERT_TRUE(bool(target));

    ColorTrackballHudState folded;

    target->fillHudState(&folded);
    ASSERT_EQ(1u, folded.values.size());
    EXPECT_TRUE(folded.values[0].name.isEmpty());
    EXPECT_EQ(sizeText(10.), folded.values[0].text);
    EXPECT_FALSE(folded.values[0].dimmed);

    ASSERT_TRUE(target->handleKey(Qt::Key_W, Qt::NoModifier, false));

    ColorTrackballHudState locked;

    target->fillHudState(&locked);
    ASSERT_FALSE(valueGui->getAllDimensionsVisible());
    ASSERT_EQ(1u, locked.values.size());
    EXPECT_EQ(sizeText(10.), locked.values[0].text);
    EXPECT_FALSE(locked.values[0].dimmed);

    valueGui->setDimensionsFolded(false);

    ColorTrackballHudState unfolded;

    target->fillHudState(&unfolded);
    ASSERT_EQ(2u, unfolded.values.size());
    EXPECT_EQ(QString::fromUtf8("X"), unfolded.values[0].name);
    EXPECT_EQ(QString::fromUtf8("Y"), unfolded.values[1].name);
    EXPECT_TRUE(unfolded.values[0].dimmed);
    EXPECT_FALSE(unfolded.values[1].dimmed);
}

TEST_F(ValueKnobEditModeTargetTest, RevealRulerFollowsTheLockedOrFirstDimension)
{
    ColorTrackballReveal reveal;

    _size->setValue(12., ViewSpec::all(), 0);
    _size->setValue(30., ViewSpec::all(), 1);
    _target->syncReveal(&reveal, false);
    ASSERT_TRUE(reveal.isShowingRuler());
    EXPECT_TRUE(reveal.getModeWidget() == reveal.getRuler());
    EXPECT_EQ(eEditModeKindSize, reveal.getRuler()->getKind());
    EXPECT_EQ(0, reveal.getRuler()->getDimension());
    EXPECT_DOUBLE_EQ(12., reveal.getRuler()->getInput().current);
    EXPECT_FALSE(reveal.getRuler()->isStrokeActive());

    EXPECT_TRUE(_target->handleKey(Qt::Key_W, Qt::NoModifier, false));
    _target->syncReveal(&reveal, false);
    EXPECT_EQ(1, reveal.getRuler()->getDimension());
    EXPECT_DOUBLE_EQ(30., reveal.getRuler()->getInput().current);

    EXPECT_TRUE(_target->handleKey(Qt::Key_A, Qt::NoModifier, false));
    ASSERT_TRUE(_target->beginStroke());
    _target->moveStroke(10., -4., 1.);
    _target->syncReveal(&reveal, true);
    EXPECT_TRUE(reveal.getRuler()->isStrokeActive());
    EXPECT_DOUBLE_EQ(12., reveal.getRuler()->getInput().start);
    EXPECT_NEAR(_size->getValue(0), reveal.getRuler()->getInput().current, 1e-9);

    // A finer gear rescales the tape about the needle: the value under it stays put.
    _target->moveStroke(0., 0., 0.1);
    reveal.setGear(0.1);
    _target->syncReveal(&reveal, true);
    EXPECT_NEAR(_size->getValue(0), reveal.getRuler()->getInput().current, 1e-9);
    EXPECT_EQ(1, reveal.getRuler()->getLitGearSegment());
    _target->abandonStroke();
}

TEST_F(ValueKnobEditModeTargetTest, RulerStartMarkStaysOnTheStrokesStartAcrossALockSwitch)
{
    ColorTrackballReveal reveal;

    ASSERT_TRUE(_target->beginStroke());
    _target->moveStroke(30., 0., 1.);
    ASSERT_NE(10., _size->getValue(0));

    const double moved = _size->getValue(0);

    EXPECT_TRUE(_target->handleKey(Qt::Key_Q, Qt::NoModifier, false));
    _target->moveStroke(5., 0., 1.);
    _target->syncReveal(&reveal, true);
    ASSERT_TRUE(reveal.isShowingRuler());
    EXPECT_DOUBLE_EQ(10., reveal.getRuler()->getInput().start);
    EXPECT_NEAR(_size->getValue(0), reveal.getRuler()->getInput().current, 1e-9);
    EXPECT_GT(_size->getValue(0), moved);
    EXPECT_GT(std::abs(reveal.getRuler()->getLayout().startX), 0.);
    _target->abandonStroke();
}

} // namespace
