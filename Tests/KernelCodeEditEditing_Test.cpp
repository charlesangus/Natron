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

#include <QtCore/QString>
#include <QtGui/QTextCursor>
#include <QtTest/QTest>

#include <gtest/gtest.h>

#include "Gui/KernelCodeEdit.h"

NATRON_NAMESPACE_USING

namespace {

void
placeCursor(KernelCodeEdit& edit,
            int position)
{
    QTextCursor cursor = edit.textCursor();

    cursor.setPosition(position);
    edit.setTextCursor(cursor);
}

QString
text(const KernelCodeEdit& edit)
{
    return edit.toPlainText();
}

} // namespace

TEST(KernelCodeEditEditing, OpenersInsertTheirCloser)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    QTest::keyClicks(&edit, QString::fromUtf8("(["));
    EXPECT_EQ(QString::fromUtf8("([])"), text(edit));
    EXPECT_EQ(2, edit.textCursor().position());

    KernelCodeEdit quoted(KnobGuiPtr(), 0);
    QTest::keyClicks(&quoted, QString::fromUtf8("s = \"ab"));
    EXPECT_EQ(QString::fromUtf8("s = \"ab\""), text(quoted));
}

TEST(KernelCodeEditEditing, TypingTheCloserStepsOverIt)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    QTest::keyClicks(&edit, QString::fromUtf8("f(a)"));
    EXPECT_EQ(QString::fromUtf8("f(a)"), text(edit));
    EXPECT_EQ(4, edit.textCursor().position());

    KernelCodeEdit quoted(KnobGuiPtr(), 0);
    QTest::keyClicks(&quoted, QString::fromUtf8("\"a\""));
    EXPECT_EQ(QString::fromUtf8("\"a\""), text(quoted));
    EXPECT_EQ(3, quoted.textCursor().position());
}

TEST(KernelCodeEditEditing, BackspaceBetweenAnEmptyPairRemovesBoth)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    QTest::keyClicks(&edit, QString::fromUtf8("x{"));
    EXPECT_EQ(QString::fromUtf8("x{}"), text(edit));
    QTest::keyClick(&edit, Qt::Key_Backspace);
    EXPECT_EQ(QString::fromUtf8("x"), text(edit));

    edit.setPlainText(QString::fromUtf8("(a)"));
    placeCursor(edit, 1);
    QTest::keyClick(&edit, Qt::Key_Backspace);
    EXPECT_EQ(QString::fromUtf8("a)"), text(edit));
}

TEST(KernelCodeEditEditing, ReturnBetweenBracesStillIndents)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    QTest::keyClicks(&edit, QString::fromUtf8("{"));
    QTest::keyClick(&edit, Qt::Key_Return);
    EXPECT_EQ(QString::fromUtf8("{\n    \n}"), text(edit));
}

TEST(KernelCodeEditEditing, CommentToggleOnAMixedSelectionCommentsEveryLine)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    edit.setPlainText(QString::fromUtf8("a;\n// b;\n  c;"));
    QTextCursor cursor = edit.textCursor();
    cursor.setPosition(0);
    cursor.setPosition(edit.toPlainText().size(), QTextCursor::KeepAnchor);
    edit.setTextCursor(cursor);

    QTest::keyClick(&edit, Qt::Key_Slash, Qt::ControlModifier);
    EXPECT_EQ(QString::fromUtf8("// a;\n// // b;\n//   c;"), text(edit));

    QTest::keyClick(&edit, Qt::Key_Slash, Qt::ControlModifier);
    EXPECT_EQ(QString::fromUtf8("a;\n// b;\n  c;"), text(edit));
}

TEST(KernelCodeEditEditing, MatchedBracketIgnoresStringsAndComments)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    edit.setPlainText(QString::fromUtf8("f(\")\", a[1]) // )"));
    placeCursor(edit, 2);
    EXPECT_EQ(1, edit.matchedBrackets().first);
    EXPECT_EQ(11, edit.matchedBrackets().second);

    placeCursor(edit, 12);
    EXPECT_EQ(11, edit.matchedBrackets().first);
    EXPECT_EQ(1, edit.matchedBrackets().second);

    placeCursor(edit, 0);
    EXPECT_EQ(-1, edit.matchedBrackets().first);
    EXPECT_EQ(-1, edit.matchedBrackets().second);
}

TEST(KernelCodeEditEditing, FontSizeIsSharedByEveryEditor)
{
    const int stored = KernelCodeEdit::sharedFontSize();
    KernelCodeEdit::setSharedFontSize(12);
    KernelCodeEdit a(KnobGuiPtr(), 0);
    KernelCodeEdit b(KnobGuiPtr(), 0);
    EXPECT_EQ(12, a.font().pointSize());

    QTest::keyClick(&a, Qt::Key_Equal, Qt::ControlModifier);
    EXPECT_EQ(13, a.font().pointSize());
    EXPECT_EQ(13, b.font().pointSize());
    QTest::keyClick(&b, Qt::Key_Minus, Qt::ControlModifier);
    EXPECT_EQ(12, a.font().pointSize());
    KernelCodeEdit::setSharedFontSize(stored);
}

TEST(KernelCodeEditEditing, TabInsertsSpacesToTheNextStop)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    QTest::keyClick(&edit, Qt::Key_Tab);
    EXPECT_EQ(QString::fromUtf8("    "), text(edit));
    QTest::keyClicks(&edit, QString::fromUtf8("ab"));
    QTest::keyClick(&edit, Qt::Key_Tab);
    EXPECT_EQ(QString::fromUtf8("    ab  "), text(edit));
    EXPECT_FALSE(text(edit).contains(QLatin1Char('\t')));

    QTest::keyClick(&edit, Qt::Key_Backtab, Qt::ShiftModifier);
    EXPECT_EQ(QString::fromUtf8("ab  "), text(edit));
}

TEST(KernelCodeEditEditing, TabShiftsEverySelectedLine)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    edit.setPlainText(QString::fromUtf8("a;\n\n  b;"));
    QTextCursor cursor = edit.textCursor();
    cursor.setPosition(0);
    cursor.setPosition(edit.toPlainText().size(), QTextCursor::KeepAnchor);
    edit.setTextCursor(cursor);

    QTest::keyClick(&edit, Qt::Key_Tab);
    EXPECT_EQ(QString::fromUtf8("    a;\n\n      b;"), text(edit));
    EXPECT_EQ(text(edit).size(), edit.textCursor().selectionEnd() - edit.textCursor().selectionStart());

    QTest::keyClick(&edit, Qt::Key_Backtab, Qt::ShiftModifier);
    QTest::keyClick(&edit, Qt::Key_Backtab, Qt::ShiftModifier);
    EXPECT_EQ(QString::fromUtf8("a;\n\nb;"), text(edit));
}

namespace {

const char* const kThreePositions = "@P = a;\nb = @P;\nc = @P;";

int
selectionStart(const KernelCodeEdit& edit)
{
    return edit.textCursor().selectionStart();
}

} // namespace

TEST(KernelCodeEditEditing, FindCountsMatchesAndNextCyclesThemWithWrap)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    edit.setPlainText(QString::fromUtf8(kThreePositions));
    placeCursor(edit, 0);
    edit.setFindPattern(QString::fromUtf8("@P"), true);
    EXPECT_EQ(3, edit.findMatchCount());

    const QString plain = text(edit);
    const int first = plain.indexOf(QString::fromUtf8("@P"));
    const int second = plain.indexOf(QString::fromUtf8("@P"), first + 1);
    const int third = plain.indexOf(QString::fromUtf8("@P"), second + 1);

    EXPECT_TRUE(edit.findNext(true));
    EXPECT_EQ(first, selectionStart(edit));
    EXPECT_EQ(1, edit.findCurrentIndex());
    EXPECT_TRUE(edit.findNext(true));
    EXPECT_EQ(second, selectionStart(edit));
    EXPECT_TRUE(edit.findNext(true));
    EXPECT_EQ(third, selectionStart(edit));
    EXPECT_TRUE(edit.findNext(true));
    EXPECT_EQ(first, selectionStart(edit));
    EXPECT_TRUE(edit.findNext(false));
    EXPECT_EQ(third, selectionStart(edit));
    EXPECT_EQ(3, edit.findCurrentIndex());
}

TEST(KernelCodeEditEditing, FindHonoursTheCaseToggle)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    edit.setPlainText(QString::fromUtf8("@P @p"));
    edit.setFindPattern(QString::fromUtf8("@p"), false);
    EXPECT_EQ(2, edit.findMatchCount());
    edit.setFindPattern(QString::fromUtf8("@p"), true);
    EXPECT_EQ(1, edit.findMatchCount());
    edit.setFindPattern(QString(), true);
    EXPECT_EQ(0, edit.findMatchCount());
    EXPECT_FALSE(edit.findNext(true));
}

TEST(KernelCodeEditEditing, ReplaceAllIsOneUndoableEdit)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);
    const QString original = QString::fromUtf8(kThreePositions);

    edit.setPlainText(original);
    edit.document()->clearUndoRedoStacks();
    edit.setFindPattern(QString::fromUtf8("@P"), true);

    EXPECT_EQ(3, edit.replaceAll(QString::fromUtf8("@N")));
    EXPECT_EQ(QString::fromUtf8("@N = a;\nb = @N;\nc = @N;"), text(edit));
    EXPECT_EQ(0, edit.findMatchCount());

    edit.undo();
    EXPECT_EQ(original, text(edit));
    EXPECT_FALSE(edit.document()->isUndoAvailable());
}

TEST(KernelCodeEditEditing, ReplaceCurrentReplacesTheSelectedMatchAndAdvances)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);

    edit.setPlainText(QString::fromUtf8(kThreePositions));
    placeCursor(edit, 0);
    edit.setFindPattern(QString::fromUtf8("@P"), true);
    EXPECT_TRUE(edit.findNext(true));
    EXPECT_TRUE(edit.replaceCurrent(QString::fromUtf8("@N")));
    EXPECT_EQ(QString::fromUtf8("@N = a;\nb = @P;\nc = @P;"), text(edit));
    EXPECT_EQ(2, edit.findMatchCount());
    EXPECT_EQ(1, edit.findCurrentIndex());
}

TEST(KernelCodeEditEditing, FindShortcutsAskForTheBar)
{
    KernelCodeEdit edit(KnobGuiPtr(), 0);
    int plain = 0;
    int withReplace = 0;
    int closed = 0;

    QObject::connect(&edit, &KernelCodeEdit::findRequested, &edit, [&](bool replace) {
        (replace ? withReplace : plain)++;
    });
    QObject::connect(&edit, &KernelCodeEdit::findCloseRequested, &edit, [&]() { closed++; });

    QTest::keyClick(&edit, Qt::Key_F, Qt::ControlModifier);
    QTest::keyClick(&edit, Qt::Key_H, Qt::ControlModifier);
    QTest::keyClick(&edit, Qt::Key_Escape);
    EXPECT_EQ(1, plain);
    EXPECT_EQ(1, withReplace);
    EXPECT_EQ(0, closed);
    edit.setFindBarShown(true);
    QTest::keyClick(&edit, Qt::Key_Escape);
    EXPECT_EQ(1, closed);
    EXPECT_EQ(QString(), text(edit));
}
