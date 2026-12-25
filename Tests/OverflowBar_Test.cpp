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

#include <vector>

#include <QtCore/QList>
#include <QtCore/QRect>
#include <QtCore/QSize>
#include <QtCore/QString>
#include <QtGui/QAction>
#include <QtWidgets/QFrame>
#include <QtWidgets/QMenu>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QWidgetAction>

#include <gtest/gtest.h>

#include "Gui/OverflowBar.h"

NATRON_NAMESPACE_USING

namespace {

const int kActionCount = 12;
// The separator follows this many buttons.
const int kSeparatorAfter = 6;

int
alongOf(Qt::Orientation orientation,
        const QSize& size)
{
    return orientation == Qt::Horizontal ? size.width() : size.height();
}

int
acrossOf(Qt::Orientation orientation,
         const QSize& size)
{
    return orientation == Qt::Horizontal ? size.height() : size.width();
}

void
resizeAlong(OverflowBar& bar,
            int along,
            int across)
{
    if (bar.orientation() == Qt::Horizontal) {
        bar.resize(along, across);
    } else {
        bar.resize(across, along);
    }
}

int
visibleButtonCount(const OverflowBar& bar,
                   const std::vector<QAction*>& actions)
{
    int count = 0;
    for (std::size_t i = 0; i < actions.size(); ++i) {
        const QToolButton* button = bar.buttonForAction(actions[i]);
        if (button && button->isVisible()) {
            ++count;
        }
    }

    return count;
}

std::vector<QAction*>
listedActions(const OverflowBar& bar)
{
    std::vector<QAction*> listed;
    const QList<QAction*> items = bar.overflowMenu()->actions();
    for (int i = 0; i < items.size(); ++i) {
        if (!items[i]->isSeparator()) {
            listed.push_back(items[i]);
        }
    }

    return listed;
}

void
checkFolding(Qt::Orientation orientation)
{
    OverflowBar bar(orientation);
    std::vector<QAction*> actions;
    QFrame* separator = 0;
    for (int i = 0; i < kActionCount; ++i) {
        if (i == kSeparatorAfter) {
            separator = bar.addSeparator();
        }
        QAction* action = new QAction(QString::fromUtf8("action %1").arg(i), &bar);
        action->setCheckable(true);
        bar.addActionButton(action);
        actions.push_back(action);
    }
    ASSERT_TRUE(separator != 0);
    for (int i = 0; i < kActionCount; ++i) {
        ASSERT_TRUE(bar.buttonForAction(actions[i]) != 0) << "action " << i;
    }

    const QToolButton* first = bar.buttonForAction(actions[0]);
    const int button = alongOf(orientation, first->minimumSize());
    const int thickness = acrossOf(orientation, first->minimumSize());
    ASSERT_GT(button, 0);
    const int separatorLength = alongOf(orientation, separator->sizeHint());
    const int full = kActionCount * button + separatorLength;

    EXPECT_EQ(full, alongOf(orientation, bar.sizeHint()));
    EXPECT_EQ(2 * button, alongOf(orientation, bar.minimumSizeHint()));
    EXPECT_EQ(thickness, acrossOf(orientation, bar.minimumSizeHint()));

    bar.show();
    resizeAlong(bar, full, thickness);
    EXPECT_EQ(kActionCount, visibleButtonCount(bar, actions));
    EXPECT_FALSE(bar.overflowButton()->isVisible());
    EXPECT_EQ(0, bar.hiddenEntryCount());
    EXPECT_TRUE(listedActions(bar).empty());

    // Five buttons' room: four buttons and the overflow button.
    resizeAlong(bar, 5 * button, thickness);
    const int shown = 4;
    EXPECT_EQ(shown, visibleButtonCount(bar, actions));
    EXPECT_TRUE(bar.overflowButton()->isVisible());
    EXPECT_FALSE(separator->isVisible());
    for (int i = 0; i < kActionCount; ++i) {
        EXPECT_EQ(i < shown, bar.buttonForAction(actions[i])->isVisible()) << "action " << i;
    }
    const std::vector<QAction*> expectedHidden(actions.begin() + shown, actions.end());
    EXPECT_EQ(expectedHidden, listedActions(bar));
    EXPECT_EQ(kActionCount - shown, bar.hiddenEntryCount());
    // The overflow button sits at the far end of the bar.
    const QRect overflow = bar.overflowButton()->geometry();
    EXPECT_EQ(5 * button, orientation == Qt::Horizontal ? overflow.right() + 1 : overflow.bottom() + 1);

    const int toggled = 8;
    const std::vector<QAction*> listed = listedActions(bar);
    ASSERT_EQ(expectedHidden.size(), listed.size());
    QAction* fromMenu = listed[toggled - shown];
    ASSERT_TRUE(fromMenu == actions[toggled]);
    EXPECT_FALSE(actions[toggled]->isChecked());
    fromMenu->trigger();
    EXPECT_TRUE(actions[toggled]->isChecked());

    resizeAlong(bar, full, thickness);
    EXPECT_EQ(kActionCount, visibleButtonCount(bar, actions));
    EXPECT_FALSE(bar.overflowButton()->isVisible());
    EXPECT_TRUE(bar.buttonForAction(actions[toggled])->isVisible());
    EXPECT_TRUE(bar.buttonForAction(actions[toggled])->isChecked());

    // The button and the menu entry drive the same action.
    bar.buttonForAction(actions[toggled])->click();
    EXPECT_FALSE(actions[toggled]->isChecked());
}
} // namespace

TEST(OverflowBar, VerticalFoldsTrailingButtonsIntoMenu)
{
    checkFolding(Qt::Vertical);
}

TEST(OverflowBar, HorizontalFoldsTrailingButtonsIntoMenu)
{
    checkFolding(Qt::Horizontal);
}

TEST(OverflowBar, ButtonWithMenuFoldsAsSubmenu)
{
    OverflowBar bar(Qt::Horizontal);
    QAction* plain = new QAction(QString::fromUtf8("plain"), &bar);
    bar.addActionButton(plain);
    QMenu* menu = new QMenu(&bar);
    menu->addAction(QString::fromUtf8("inner"));
    QAction* withMenu = new QAction(QString::fromUtf8("with menu"), &bar);
    withMenu->setMenu(menu);
    bar.addActionButton(withMenu);
    QAction* last = new QAction(QString::fromUtf8("last"), &bar);
    bar.addActionButton(last);

    const int button = bar.buttonForAction(plain)->minimumSize().width();
    const int thickness = bar.buttonForAction(plain)->minimumSize().height();
    bar.show();
    bar.resize(2 * button, thickness);

    const std::vector<QAction*> listed = listedActions(bar);
    ASSERT_EQ(2u, listed.size());
    EXPECT_TRUE(listed[0] == withMenu);
    EXPECT_TRUE(listed[0]->menu() == menu);
    EXPECT_TRUE(listed[1] == last);
}

namespace {
QToolButton*
makeSquareButton(OverflowBar& bar)
{
    QToolButton* button = new QToolButton(&bar);
    const QSize size = bar.overflowButton()->minimumSize();
    button->setFixedSize(size);

    return button;
}
} // namespace

TEST(OverflowBar, AddedButtonsFoldByKind)
{
    OverflowBar bar(Qt::Horizontal);
    const QSize size = bar.overflowButton()->minimumSize();
    ASSERT_GT(size.width(), 0);

    QToolButton* first = makeSquareButton(bar);
    first->setText(QString::fromUtf8("first"));
    bar.addButton(first);

    QToolButton* withAction = makeSquareButton(bar);
    QAction* action = new QAction(QString::fromUtf8("toggle"), &bar);
    action->setCheckable(true);
    withAction->setDefaultAction(action);
    bar.addButton(withAction);

    QToolButton* withMenu = makeSquareButton(bar);
    QMenu* menu = new QMenu(withMenu);
    menu->addAction(QString::fromUtf8("inner"));
    withMenu->setMenu(menu);
    withMenu->setToolTip(QString::fromUtf8("<p>Pivot: where the handles sit.</p><p><b>Keyboard shortcut: P</b></p>"));
    withMenu->setEnabled(false);
    bar.addButton(withMenu);

    QToolButton* mirrored = makeSquareButton(bar);
    mirrored->setCheckable(true);
    mirrored->setToolTip(QString::fromUtf8("Grid: shows the grid."));
    bar.addButton(mirrored);

    EXPECT_TRUE(bar.buttonForAction(action) == withAction);

    bar.show();
    const int full = bar.sizeHint().width();
    EXPECT_EQ(4 * size.width(), full);
    bar.resize(2 * size.width(), size.height());
    EXPECT_TRUE(first->isVisible());
    EXPECT_FALSE(withAction->isVisible());
    EXPECT_TRUE(bar.overflowButton()->isVisible());

    std::vector<QAction*> listed = listedActions(bar);
    ASSERT_EQ(3u, listed.size());
    EXPECT_TRUE(listed[0] == action);
    EXPECT_TRUE(listed[1]->menu() == menu);
    EXPECT_EQ(QString::fromUtf8("Pivot"), listed[1]->text());
    EXPECT_FALSE(listed[1]->isEnabled());
    EXPECT_EQ(QString::fromUtf8("Grid"), listed[2]->text());
    EXPECT_TRUE(listed[2]->isCheckable());
    EXPECT_FALSE(listed[2]->isChecked());

    listed[2]->trigger();
    EXPECT_TRUE(mirrored->isChecked());
    Q_EMIT bar.overflowMenu()->aboutToShow();
    listed = listedActions(bar);
    ASSERT_EQ(3u, listed.size());
    EXPECT_TRUE(listed[2]->isChecked());

    // Hiding a button's default action takes the button off the bar.
    bar.resize(full, size.height());
    EXPECT_TRUE(withAction->isVisible());
    action->setVisible(false);
    EXPECT_FALSE(withAction->isVisible());
    EXPECT_EQ(3 * size.width(), bar.sizeHint().width());
    action->setVisible(true);
    EXPECT_TRUE(withAction->isVisible());
    EXPECT_EQ(full, bar.sizeHint().width());
}

TEST(OverflowBar, WidgetWithoutStandInKeepsItsPlace)
{
    OverflowBar bar(Qt::Horizontal);
    const QSize size = bar.overflowButton()->minimumSize();

    QAction* before = new QAction(QString::fromUtf8("before"), &bar);
    bar.addActionButton(before);
    QWidget* fixed = new QWidget(&bar);
    fixed->setFixedSize(size);
    bar.addWidget(fixed);
    QWidget* movable = new QWidget(&bar);
    movable->setFixedSize(size);
    QWidgetAction* standIn = new QWidgetAction(&bar);
    standIn->setText(QString::fromUtf8("movable"));
    bar.addWidget(movable, standIn);
    QAction* after = new QAction(QString::fromUtf8("after"), &bar);
    bar.addActionButton(after);

    bar.show();
    // Room for one entry and the overflow button: the fixed widget keeps its place anyway.
    bar.resize(2 * size.width(), size.height());
    EXPECT_TRUE(bar.buttonForAction(before)->isVisible());
    EXPECT_TRUE(fixed->isVisible());
    EXPECT_FALSE(movable->isVisible());
    EXPECT_FALSE(bar.buttonForAction(after)->isVisible());

    const std::vector<QAction*> listed = listedActions(bar);
    ASSERT_EQ(2u, listed.size());
    EXPECT_TRUE(listed[0] == standIn);
    EXPECT_TRUE(listed[1] == after);
    EXPECT_EQ(2, bar.hiddenEntryCount());
}
