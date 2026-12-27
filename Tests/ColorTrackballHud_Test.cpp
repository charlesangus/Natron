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

#include <cstdlib>
#include <memory>
#include <vector>

#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/ColorWheelMath.h"

#include "Gui/ColorTrackballHud.h"
#include "Gui/ColorTrackballReveal.h"

NATRON_NAMESPACE_USING

namespace {
ColorTrackballHudValue
hudValue(const char* name,
         const char* text,
         bool dimmed = false)
{
    ColorTrackballHudValue value;

    value.name = QString::fromUtf8(name);
    value.text = QString::fromUtf8(text);
    value.dimmed = dimmed;

    return value;
}

// A Translate-like value target: one row of key chips and a rate line.
ColorTrackballHudState
valueStateFor(ColorTrackballHudLevelEnum level)
{
    ColorTrackballHudState state;
    std::vector<ColorTrackballHudChip> row;
    const char* keys[3] = { "Q", "W", "A" };
    const char* captions[3] = { "X", "Y", "All" };

    for (int i = 0; i < 3; ++i) {
        ColorTrackballHudChip chip;

        chip.key = QString::fromUtf8(keys[i]);
        chip.caption = QString::fromUtf8(captions[i]);
        chip.lit = (i == 2);
        row.push_back(chip);
    }
    state.knobLabel = QString::fromUtf8("Transform1: translate");
    state.chipRows.push_back(row);
    state.rateLine = QString::fromUtf8("Translate: 1 image px per px");
    state.level = level;
    state.values.push_back(hudValue("X", "640.00"));
    state.values.push_back(hudValue("Y", "361.50"));

    return state;
}

ColorTrackballHudState
stateFor(ColorEditModeEnum mode)
{
    ColorTrackballHudState state;

    state.knobLabel = QString::fromUtf8("Gain");
    state.mode = mode;
    state.gear = 1.0;

    return state;
}
} // namespace

TEST(ColorTrackballHud, ModeKeyNames)
{
    EXPECT_EQ(QString::fromUtf8("C"), colorEditModeKeyName(eColorEditModeC));
    EXPECT_EQ(QString::fromUtf8("S"), colorEditModeKeyName(eColorEditModeS));
    EXPECT_EQ(QString::fromUtf8("T"), colorEditModeKeyName(eColorEditModeT));
    EXPECT_EQ(QString::fromUtf8("V"), colorEditModeKeyName(eColorEditModeV));
}

TEST(ColorTrackballHud, BlockShowsTheKnobNameKeysAndHintsInOrder)
{
    ColorTrackballHudBlock block;

    block.setState(stateFor(eColorEditModeS));

    const QStringList lines = block.lines();

    ASSERT_EQ(4, lines.size());
    EXPECT_EQ(QString::fromUtf8("Gain"), lines[0]);
    EXPECT_EQ(QString::fromUtf8("C S T V"), lines[1]);
    EXPECT_EQ(QString::fromUtf8("Ctrl 10x slower   Shift 4x faster   Ctrl+Shift 100x slower"), lines[2]);
    EXPECT_EQ(QString::fromUtf8("Esc/Enter: accept   Ctrl+up/down: switch knob"), lines[3]);
    EXPECT_EQ(eColorEditModeS, block.litKey());
    EXPECT_EQ(-1, block.litGear());
    EXPECT_GT(block.width(), 0);
    EXPECT_GT(block.height(), 0);
}

TEST(ColorTrackballHud, BlockAddsTheChromaHintInCAndTheEndOfListMessage)
{
    ColorTrackballHudBlock block;
    ColorTrackballHudState state = stateFor(eColorEditModeC);

    block.setState(state);

    const int plainHeight = block.height();

    ASSERT_EQ(5, block.lines().size());
    EXPECT_EQ(QString::fromUtf8("Drag toward a hue to push the colour that way"), block.lines()[3]);
    EXPECT_EQ(QString::fromUtf8("Esc/Enter: accept   Ctrl+up/down: switch knob"), block.lines()[4]);

    state.endOfListMessage = QString::fromUtf8("Last colour knob.");
    block.setState(state);
    ASSERT_EQ(6, block.lines().size());
    EXPECT_EQ(state.endOfListMessage, block.lines()[5]);
    EXPECT_GT(block.height(), plainHeight);

    state.mode = eColorEditModeV;
    state.endOfListMessage.clear();
    block.setState(state);
    EXPECT_EQ(4, block.lines().size());
    EXPECT_EQ(eColorEditModeV, block.litKey());
}

TEST(ColorTrackballHud, BlockLightsTheHeldGear)
{
    EXPECT_EQ(-1, colorTrackballHudLitGear(gear(false, false)));
    EXPECT_EQ(0, colorTrackballHudLitGear(gear(true, false)));
    EXPECT_EQ(1, colorTrackballHudLitGear(gear(false, true)));
    EXPECT_EQ(2, colorTrackballHudLitGear(gear(true, true)));

    ColorTrackballHudBlock block;
    ColorTrackballHudState state = stateFor(eColorEditModeT);

    state.gear = gear(true, false);
    block.setState(state);
    EXPECT_EQ(0, block.litGear());
}

TEST(ColorTrackballHud, ValueDecimalsFollowTheKnobAndTheGear)
{
    EXPECT_EQ(2, colorTrackballHudValueDecimals(2, false, gear(false, false)));
    EXPECT_EQ(2, colorTrackballHudValueDecimals(2, false, gear(false, true)));
    EXPECT_EQ(3, colorTrackballHudValueDecimals(2, false, gear(true, false)));
    EXPECT_EQ(4, colorTrackballHudValueDecimals(2, false, gear(true, true)));
    EXPECT_EQ(0, colorTrackballHudValueDecimals(2, true, gear(true, true)));
    EXPECT_EQ(0, colorTrackballHudValueDecimals(-1, false, 1.0));
}

TEST(ColorTrackballHud, ValuesFormatWithATrueMinusAndNoNegativeZero)
{
    EXPECT_EQ(QString::fromUtf8("1.250"), colorTrackballHudFormatValue(1.25, 3));
    EXPECT_EQ(QString::fromUtf8("64"), colorTrackballHudFormatValue(64., 0));
    EXPECT_EQ(QString(QChar(0x2212)) + QString::fromUtf8("1.50"), colorTrackballHudFormatValue(-1.5, 2));
    EXPECT_EQ(QString::fromUtf8("0.00"), colorTrackballHudFormatValue(-0.001, 2));

    std::vector<ColorTrackballHudValue> values;

    values.push_back(hudValue("", "1.250"));
    EXPECT_EQ(QString::fromUtf8("1.250"), colorTrackballHudValueText(values));
    values.clear();
    values.push_back(hudValue("X", "640.00", true));
    values.push_back(hudValue("Y", "361.50"));
    EXPECT_EQ(QString::fromUtf8("X 640.00   Y 361.50"), colorTrackballHudValueText(values));
}

TEST(ColorTrackballHud, BlockShowsTheValueUnderTheTitleUnlessTheBoxDoes)
{
    ColorTrackballHudBlock block;
    ColorTrackballHudState state = stateFor(eColorEditModeS);

    state.values.push_back(hudValue("R", "1.000"));
    state.values.push_back(hudValue("G", "0.842"));
    state.values.push_back(hudValue("B", "0.660"));
    state.values.push_back(hudValue("A", "1.000"));
    block.setState(state);

    const QString text = QString::fromUtf8("R 1.000   G 0.842   B 0.660   A 1.000");
    const int withValue = block.height();

    ASSERT_EQ(5, block.lines().size());
    EXPECT_EQ(QString::fromUtf8("Gain"), block.lines()[0]);
    EXPECT_EQ(text, block.lines()[1]);
    EXPECT_EQ(QString::fromUtf8("C S T V"), block.lines()[2]);
    EXPECT_EQ(text, block.property("trackballHudValue").toString());

    block.setValueLineShown(false);
    EXPECT_EQ(4, block.lines().size());
    EXPECT_TRUE(block.property("trackballHudValue").toString().isEmpty());
    EXPECT_LT(block.height(), withValue);
}

TEST(ColorTrackballHud, BlockWidthOnlyGrowsDuringAStroke)
{
    ColorTrackballHudBlock block;
    ColorTrackballHudState state = stateFor(eColorEditModeS);

    state.knobLabel = QString::fromUtf8("G");
    state.level = eColorTrackballHudLevelExpert;
    state.strokeActive = true;
    state.values.push_back(hudValue("", "1.00"));
    block.setState(state);

    const int narrow = block.width();

    state.values[0].text = QString::fromUtf8("123456789.00");
    block.setState(state);

    const int wide = block.width();

    EXPECT_GT(wide, narrow);
    state.values[0].text = QString::fromUtf8("2.00");
    block.setState(state);
    EXPECT_EQ(wide, block.width());

    state.strokeActive = false;
    block.setState(state);
    EXPECT_EQ(narrow, block.width());
}

TEST(ColorTrackballHud, ReadoutBoxOnlyGrowsDuringAStrokeAndKeepsItsMinimum)
{
    ColorTrackballReadoutBox box;
    std::vector<ColorTrackballHudValue> values;

    values.push_back(hudValue("", "1.00"));
    box.setValues(values, true);

    const int narrow = box.width();

    EXPECT_EQ(QString::fromUtf8("1.00"), box.property("trackballHudValue").toString());
    values[0].text = QString::fromUtf8("123456789012345.00");
    box.setValues(values, true);

    const int wide = box.width();

    EXPECT_GT(wide, narrow);
    values[0].text = QString::fromUtf8("3.00");
    box.setValues(values, true);
    EXPECT_EQ(wide, box.width());
    box.setValues(values, false);
    EXPECT_EQ(narrow, box.width());

    box.setMinimumBoxWidth(4000.);
    EXPECT_GE(box.width(), 4000);
}

TEST(ColorTrackballHud, ReadoutBoxKeepsItsStrokeWidthWhenItsFontShrinksMidStroke)
{
    ColorTrackballReadoutBox box;
    std::vector<ColorTrackballHudValue> values;

    values.push_back(hudValue("", "123456789012345.00"));
    box.setValues(values, true);

    const int wide = box.width();

    box.setValueFontPx(0.5 * box.getValueFontPx());
    EXPECT_EQ(wide, box.width());
    box.setValues(values, false);
    EXPECT_LT(box.width(), wide);
}

TEST(ColorTrackballHud, HintLevelsDropLinesFromTheValueLayout)
{
    ColorTrackballHudBlock block;

    block.setState(valueStateFor(eColorTrackballHudLevelBasic));

    QStringList lines = block.lines();
    const int basicHeight = block.height();

    ASSERT_EQ(6, lines.size());
    EXPECT_EQ(QString::fromUtf8("Transform1: translate"), lines[0]);
    EXPECT_EQ(QString::fromUtf8("X 640.00   Y 361.50"), lines[1]);
    EXPECT_EQ(QString::fromUtf8("Q X   W Y   A All"), lines[2]);
    EXPECT_EQ(QString::fromUtf8("Translate: 1 image px per px"), lines[3]);
    EXPECT_EQ(QString::fromUtf8("Ctrl 10x slower   Shift 4x faster   Ctrl+Shift 100x slower"), lines[4]);
    EXPECT_EQ(QString::fromUtf8("Esc/Enter: accept   Ctrl+up/down: switch knob"), lines[5]);

    block.setState(valueStateFor(eColorTrackballHudLevelAdvanced));
    lines = block.lines();

    const int advancedHeight = block.height();

    ASSERT_EQ(4, lines.size());
    EXPECT_EQ(QString::fromUtf8("Transform1: translate"), lines[0]);
    EXPECT_EQ(QString::fromUtf8("X 640.00   Y 361.50"), lines[1]);
    EXPECT_EQ(QString::fromUtf8("Q X   W Y   A All"), lines[2]);
    EXPECT_EQ(QString::fromUtf8("Translate: 1 image px per px"), lines[3]);
    EXPECT_LT(advancedHeight, basicHeight);

    ColorTrackballHudState expert = valueStateFor(eColorTrackballHudLevelExpert);

    block.setState(expert);
    lines = block.lines();
    ASSERT_EQ(2, lines.size());
    EXPECT_EQ(QString::fromUtf8("Transform1: translate"), lines[0]);
    EXPECT_EQ(QString::fromUtf8("X 640.00   Y 361.50"), lines[1]);
    EXPECT_LT(block.height(), advancedHeight);

    expert.endOfListMessage = QString::fromUtf8("Last knob.");
    block.setState(expert);
    ASSERT_EQ(3, block.lines().size());
    EXPECT_EQ(expert.endOfListMessage, block.lines()[2]);
}

TEST(ColorTrackballHud, HintLevelsDropLinesFromTheColourLayout)
{
    ColorTrackballHudBlock block;
    ColorTrackballHudState state = stateFor(eColorEditModeC);

    state.level = eColorTrackballHudLevelAdvanced;
    block.setState(state);

    QStringList lines = block.lines();

    ASSERT_EQ(3, lines.size());
    EXPECT_EQ(QString::fromUtf8("Gain"), lines[0]);
    EXPECT_EQ(QString::fromUtf8("C S T V"), lines[1]);
    EXPECT_EQ(QString::fromUtf8("Drag toward a hue to push the colour that way"), lines[2]);

    state.mode = eColorEditModeV;
    block.setState(state);
    EXPECT_EQ(2, block.lines().size());

    state.level = eColorTrackballHudLevelExpert;
    state.mode = eColorEditModeC;
    block.setState(state);
    lines = block.lines();
    ASSERT_EQ(1, lines.size());
    EXPECT_EQ(QString::fromUtf8("Gain"), lines[0]);
}

TEST(ColorTrackballHud, PointerHudNamesTheModeAtEveryLevel)
{
    const ColorTrackballHudLevelEnum levels[3] = { eColorTrackballHudLevelBasic, eColorTrackballHudLevelAdvanced, eColorTrackballHudLevelExpert };

    for (ColorTrackballHudLevelEnum level : levels) {
        ColorTrackballPointerHud hud;
        ColorTrackballHudBlock block;
        ColorTrackballHudState state = stateFor(eColorEditModeC);

        state.level = level;
        hud.setContent(ColorTrackballRevealLabels(), state);
        block.setState(state);

        const QStringList lines = hud.getHudBlock()->lines();

        ASSERT_GE(lines.size(), 2) << (int)level;
        EXPECT_EQ(QString::fromUtf8("Gain"), lines[0]) << (int)level;
        EXPECT_EQ(QString::fromUtf8("C S T V"), lines[1]) << (int)level;
        if (level == eColorTrackballHudLevelExpert) {
            EXPECT_EQ(2, lines.size());
            EXPECT_EQ(1, block.lines().size());
        } else {
            EXPECT_EQ(block.lines(), lines) << (int)level;
        }
    }
}

TEST(ColorTrackballHud, ExpertPointerHudKeepsTheValueKeys)
{
    ColorTrackballPointerHud hud;

    hud.setContent(ColorTrackballRevealLabels(), valueStateFor(eColorTrackballHudLevelExpert));

    const QStringList lines = hud.getHudBlock()->lines();

    ASSERT_EQ(3, lines.size());
    EXPECT_EQ(QString::fromUtf8("Transform1: translate"), lines[0]);
    EXPECT_EQ(QString::fromUtf8("X 640.00   Y 361.50"), lines[1]);
    EXPECT_EQ(QString::fromUtf8("Q X   W Y   A All"), lines[2]);
}

TEST(ColorTrackballHud, ExpertHidesThePointerPills)
{
    ColorTrackballPointerHud hud;
    ColorTrackballRevealLabels labels;
    ColorTrackballHudState state = valueStateFor(eColorTrackballHudLevelBasic);

    labels.right = QString::fromUtf8("+X");
    labels.left = QString::fromUtf8("-X");
    labels.top = QString::fromUtf8("+Y");
    labels.bottom = QString::fromUtf8("-Y");
    hud.setContent(labels, state);
    for (int i = 0; i < 4; ++i) {
        EXPECT_FALSE(hud.getPill(i)->isHidden()) << i;
    }

    state.level = eColorTrackballHudLevelExpert;
    hud.setContent(labels, state);
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(hud.getPill(i)->isHidden()) << i;
    }
    EXPECT_TRUE(colorTrackballHudShowsPills(eColorTrackballHudLevelAdvanced));
    EXPECT_FALSE(colorTrackballHudShowsPills(eColorTrackballHudLevelExpert));
}

TEST(ColorTrackballHud, PillIsSizedToItsText)
{
    ColorTrackballPill shortPill;
    ColorTrackballPill longPill;

    shortPill.setText(QString::fromUtf8("+Hue"));
    longPill.setText(QString::fromUtf8("Less green"));
    EXPECT_EQ(QString::fromUtf8("+Hue"), shortPill.text());
    EXPECT_GT(shortPill.width(), 0);
    EXPECT_GT(longPill.width(), shortPill.width());
    EXPECT_EQ(shortPill.height(), longPill.height());
    EXPECT_TRUE(shortPill.testAttribute(Qt::WA_TransparentForMouseEvents));
}

TEST(ColorTrackballHud, FrameOverADummyWidgetTracksAResize)
{
    QWidget window;

    window.resize(100, 80);

    std::unique_ptr<WindowHighlightFrame> frame(new WindowHighlightFrame(&window));

    EXPECT_EQ(window.size(), frame->size());
    EXPECT_EQ(0, frame->x());
    EXPECT_EQ(0, frame->y());

    // A hidden widget's resize event stays pending until it is shown, and a top-level window's
    // resize comes back asynchronously from the window system, so the window is shown and the
    // event loop runs until the frame has caught up.
    window.show();
    window.resize(321, 233);

    QElapsedTimer timer;
    timer.start();
    while ((frame->size() != window.size()) && (timer.elapsed() < 2000)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    EXPECT_EQ(QSize(321, 233), window.size());
    EXPECT_EQ(window.size(), frame->size());
}

TEST(ColorTrackballHud, FollowPositionIsBelowRightAndFlipsAtTheScreenEdges)
{
    const QRect screen(0, 0, 800, 600);
    const QSize size(200, 100);
    const QPoint offset(16, 16);

    EXPECT_EQ(QPoint(116, 116), colorTrackballHudFollowPosition(QPoint(100, 100), size, screen, offset));
    // Within 10 px of the right and bottom edges: left of and above the cursor.
    EXPECT_EQ(QPoint(790 - 16 - 200, 590 - 16 - 100), colorTrackballHudFollowPosition(QPoint(790, 590), size, screen, offset));
    // Only the axis that runs out flips.
    EXPECT_EQ(QPoint(790 - 16 - 200, 116), colorTrackballHudFollowPosition(QPoint(790, 100), size, screen, offset));
    EXPECT_EQ(QPoint(116, 590 - 16 - 100), colorTrackballHudFollowPosition(QPoint(100, 590), size, screen, offset));
    // Exactly fitting against the edge does not flip.
    EXPECT_EQ(QPoint(600, 116), colorTrackballHudFollowPosition(QPoint(584, 100), size, screen, offset));
    // A screen that does not start at the origin.
    EXPECT_EQ(QPoint(1936, 21), colorTrackballHudFollowPosition(QPoint(1920, 5), size, QRect(1920, 0, 1920, 1080), offset));
    // Too big for either side: kept on screen.
    EXPECT_EQ(QPoint(0, 0), colorTrackballHudFollowPosition(QPoint(400, 300), QSize(900, 700), screen, offset));
    EXPECT_EQ(QPoint(116, 116), colorTrackballHudFollowPosition(QPoint(100, 100), size, QRect(), offset));
}

TEST(ColorTrackballHud, PointerBadgesClearTheCursorAndEachOther)
{
    const int reach = 20;
    const QSize pills[4] = { QSize(48, 22), QSize(52, 22), QSize(60, 22), QSize(44, 22) };
    const ColorTrackballPointerBadgeRects r = colorTrackballPointerBadgeLayout(reach, pills, QSize(220, 90), 8, QPoint(16, 16));
    const QRect cursor(-reach, -reach, 2 * reach, 2 * reach);

    for (int i = 0; i < 4; ++i) {
        EXPECT_EQ(pills[i], r.pills[i].size());
        EXPECT_FALSE(r.pills[i].intersects(cursor)) << i;
        for (int j = i + 1; j < 4; ++j) {
            EXPECT_FALSE(r.pills[i].intersects(r.pills[j])) << i << " " << j;
        }
        EXPECT_FALSE(r.pills[i].intersects(r.block)) << i;
        EXPECT_TRUE(r.bounds.contains(r.pills[i])) << i;
    }
    EXPECT_GT(r.pills[0].left(), 0);
    EXPECT_LT(r.pills[1].right(), 0);
    EXPECT_LT(r.pills[2].bottom(), 0);
    EXPECT_GT(r.pills[3].top(), 0);
    EXPECT_TRUE(r.bounds.contains(r.block));
}

TEST(ColorTrackballHud, PointerBadgesKeepClearOfTallSidePills)
{
    const QSize pills[4] = { QSize(80, 50), QSize(80, 50), QSize(120, 22), QSize(120, 22) };
    const ColorTrackballPointerBadgeRects r = colorTrackballPointerBadgeLayout(10, pills, QSize(100, 40), 8, QPoint(16, 16));

    for (int i = 0; i < 4; ++i) {
        for (int j = i + 1; j < 4; ++j) {
            EXPECT_FALSE(r.pills[i].intersects(r.pills[j])) << i << " " << j;
        }
    }
}

TEST(ColorTrackballHud, PointerBadgeBlockSitsCentredUnderTheBottomPill)
{
    const QSize pills[4] = { QSize(48, 22), QSize(52, 22), QSize(60, 22), QSize(44, 22) };
    const QSize blockSize(220, 90);
    const ColorTrackballPointerBadgeRects r = colorTrackballPointerBadgeLayout(20, pills, blockSize, 8, QPoint(16, 16));

    EXPECT_EQ(blockSize, r.block.size());
    EXPECT_EQ(r.pills[3].bottom() + 1 + 8, r.block.top());
    EXPECT_LE(std::abs(r.block.center().x() - r.pills[3].center().x()), 1);
    EXPECT_LE(std::abs(r.block.center().x()), 1);
}

TEST(ColorTrackballHud, PointerBadgeBlockAloneSitsWhereTheFollowingBlockDoes)
{
    const QSize pills[4];
    const QSize blockSize(220, 90);
    const QPoint offset(16, 16);
    const ColorTrackballPointerBadgeRects r = colorTrackballPointerBadgeLayout(20, pills, blockSize, 8, offset);

    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(r.pills[i].isNull()) << i;
    }
    EXPECT_EQ(QRect(colorTrackballHudFollowPosition(QPoint(0, 0), blockSize, QRect(), offset), blockSize), r.block);
    EXPECT_EQ(r.block, r.bounds);
}
