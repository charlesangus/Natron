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
#include <QtCore/QStringList>
#include <QtGui/QAction>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QFrame>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPushButton>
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

TEST(OverflowBar, CheckableButtonWithMenuFoldsAsToggleAndOptions)
{
    OverflowBar bar(Qt::Horizontal);
    const QSize size = bar.overflowButton()->minimumSize();
    ASSERT_GT(size.width(), 0);

    QToolButton* first = makeSquareButton(bar);
    first->setText(QString::fromUtf8("first"));
    bar.addButton(first);

    QToolButton* checker = makeSquareButton(bar);
    checker->setText(QString::fromUtf8("Checker"));
    checker->setCheckable(true);
    QMenu* menu = new QMenu(checker);
    menu->addAction(QString::fromUtf8("Opacity"));
    checker->setMenu(menu);
    checker->setPopupMode(QToolButton::DelayedPopup);
    bar.addButton(checker);

    QToolButton* last = makeSquareButton(bar);
    last->setText(QString::fromUtf8("last"));
    bar.addButton(last);

    bar.show();
    bar.resize(2 * size.width(), size.height());
    EXPECT_TRUE(first->isVisible());
    EXPECT_FALSE(checker->isVisible());
    EXPECT_TRUE(bar.overflowButton()->isVisible());

    std::vector<QAction*> listed = listedActions(bar);
    ASSERT_EQ(3u, listed.size());
    EXPECT_EQ(QString::fromUtf8("Checker"), listed[0]->text());
    EXPECT_TRUE(listed[0]->isCheckable());
    EXPECT_FALSE(listed[0]->isChecked());
    EXPECT_TRUE(listed[0]->menu() == 0);
    EXPECT_EQ(QString::fromUtf8("Checker Options"), listed[1]->text());
    EXPECT_TRUE(listed[1]->menu() == menu);
    EXPECT_EQ(QString::fromUtf8("last"), listed[2]->text());

    listed[0]->trigger();
    EXPECT_TRUE(checker->isChecked());
    Q_EMIT bar.overflowMenu()->aboutToShow();
    listed = listedActions(bar);
    ASSERT_EQ(3u, listed.size());
    EXPECT_TRUE(listed[0]->isCheckable());
    EXPECT_TRUE(listed[0]->isChecked());
    EXPECT_TRUE(listed[1]->menu() == menu);

    listed[0]->trigger();
    EXPECT_FALSE(checker->isChecked());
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

namespace {
class HintedWidget : public QWidget {
public:
    HintedWidget(const QSize& hint,
                 const QSize& minimum,
                 QSizePolicy::Policy horizontal)
        : QWidget()
        , _hint(hint)
        , _minimum(minimum)
    {
        setSizePolicy(horizontal, QSizePolicy::Fixed);
    }

    virtual QSize sizeHint() const OVERRIDE FINAL
    {
        return _hint;
    }

    virtual QSize minimumSizeHint() const OVERRIDE FINAL
    {
        return _minimum;
    }

private:
    QSize _hint;
    QSize _minimum;
};

struct RowWidgets {
    QWidget* fixedStart;
    HintedWidget* preferred;
    HintedWidget* expanding;
    QFrame* line;
    QWidget* fixedEnd;
};

const int kRowSpacing = 4;
const int kRowGap = 10;
const int kRowHeight = 20;

RowWidgets
makeRowWidgets()
{
    RowWidgets row;
    row.fixedStart = new QWidget();
    row.fixedStart->setFixedSize(kRowHeight, kRowHeight);
    row.preferred = new HintedWidget(QSize(50, 16), QSize(30, 16), QSizePolicy::Preferred);
    row.expanding = new HintedWidget(QSize(40, kRowHeight), QSize(10, kRowHeight), QSizePolicy::Expanding);
    row.line = 0;
    row.fixedEnd = new QWidget();
    row.fixedEnd->setFixedSize(kRowHeight, kRowHeight);

    return row;
}

void
expectSameAlong(const QWidget* placed,
                const QWidget* reference,
                const char* what,
                int width)
{
    EXPECT_EQ(reference->geometry().x(), placed->geometry().x()) << what << " at " << width;
    EXPECT_EQ(reference->geometry().width(), placed->geometry().width()) << what << " at " << width;
}
} // namespace

TEST(OverflowBar, HorizontalBarLaysOutAsABoxLayout)
{
    OverflowBar bar(Qt::Horizontal);
    bar.setSpacing(kRowSpacing);
    bar.setCentresAcross(false);
    bar.setOverflowButtonSize(QSize(kRowHeight, kRowHeight));
    RowWidgets ours = makeRowWidgets();
    bar.addWidget(ours.fixedStart, new QAction(QString::fromUtf8("start"), &bar));
    bar.addSpacing(kRowGap);
    bar.addWidget(ours.preferred, new QAction(QString::fromUtf8("preferred"), &bar));
    ours.line = bar.addSeparator();
    bar.addStretch();
    bar.addWidget(ours.expanding, new QAction(QString::fromUtf8("expanding"), &bar));
    bar.addWidget(ours.fixedEnd, new QAction(QString::fromUtf8("end"), &bar));

    QWidget reference;
    QHBoxLayout* layout = new QHBoxLayout(&reference);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(kRowSpacing);
    RowWidgets theirs = makeRowWidgets();
    layout->addWidget(theirs.fixedStart);
    layout->addSpacing(kRowGap);
    layout->addWidget(theirs.preferred);
    theirs.line = new QFrame();
    theirs.line->setFrameShape(QFrame::VLine);
    layout->addWidget(theirs.line);
    layout->addStretch();
    layout->addWidget(theirs.expanding);
    layout->addWidget(theirs.fixedEnd);

    EXPECT_EQ(layout->sizeHint().width(), bar.sizeHint().width());
    EXPECT_EQ(kRowHeight, bar.sizeHint().height());

    bar.show();
    reference.show();
    const int widths[] = { bar.sizeHint().width() - 20, bar.sizeHint().width(), bar.sizeHint().width() + 81, bar.sizeHint().width() + 200 };
    for (int width : widths) {
        bar.resize(width, kRowHeight);
        layout->setGeometry(QRect(0, 0, width, kRowHeight));
        EXPECT_FALSE(bar.overflowButton()->isVisible()) << width;
        expectSameAlong(ours.fixedStart, theirs.fixedStart, "fixed start", width);
        expectSameAlong(ours.preferred, theirs.preferred, "preferred", width);
        expectSameAlong(ours.line, theirs.line, "separator", width);
        expectSameAlong(ours.expanding, theirs.expanding, "expanding", width);
        expectSameAlong(ours.fixedEnd, theirs.fixedEnd, "fixed end", width);
        // A fixed-height widget is centred across the row, as a box layout centres it.
        EXPECT_EQ(theirs.preferred->geometry().y(), ours.preferred->geometry().y()) << width;
        EXPECT_EQ(theirs.preferred->geometry().height(), ours.preferred->geometry().height()) << width;
    }
}

TEST(OverflowBar, EntriesShrinkToTheirMinimumsBeforeFolding)
{
    OverflowBar bar(Qt::Horizontal);
    bar.setOverflowButtonSize(QSize(kRowHeight, kRowHeight));
    HintedWidget* field = new HintedWidget(QSize(100, kRowHeight), QSize(40, kRowHeight), QSizePolicy::Expanding);
    bar.addWidget(field);
    QToolButton* after = new QToolButton();
    after->setText(QString::fromUtf8("After"));
    after->setFixedSize(kRowHeight, kRowHeight);
    bar.addButton(after);

    bar.show();
    // Squeezed toward its minimum, the field leaves the button room.
    bar.resize(80, kRowHeight);
    EXPECT_TRUE(after->isVisible());
    EXPECT_FALSE(bar.overflowButton()->isVisible());
    EXPECT_EQ(80 - kRowHeight, field->width());

    // Past its minimum the button folds, and the field keeps that minimum.
    bar.resize(50, kRowHeight);
    EXPECT_TRUE(field->isVisible());
    EXPECT_EQ(40, field->width());
    EXPECT_FALSE(after->isVisible());
    EXPECT_TRUE(bar.overflowButton()->isVisible());

    bar.resize(200, kRowHeight);
    EXPECT_TRUE(after->isVisible());
    EXPECT_FALSE(bar.overflowButton()->isVisible());
    EXPECT_EQ(200 - kRowHeight, field->width());
}

TEST(OverflowBar, SpacingSitsOnlyBetweenEntries)
{
    OverflowBar bar(Qt::Horizontal);
    bar.setSpacing(kRowSpacing);
    bar.setOverflowButtonSize(QSize(kRowHeight, kRowHeight));
    QToolButton* first = new QToolButton();
    first->setFixedSize(kRowHeight, kRowHeight);
    bar.addButton(first);
    bar.addSpacing(kRowGap);
    bar.addStretch();
    QToolButton* second = new QToolButton();
    second->setFixedSize(kRowHeight, kRowHeight);
    bar.addButton(second);
    bar.addSpacing(kRowGap);

    EXPECT_EQ(2 * kRowHeight + kRowSpacing + 2 * kRowGap, bar.sizeHint().width());

    // Folded, the gaps go with the button after them and the menu lists the button alone.
    bar.show();
    bar.resize(2 * kRowHeight + kRowSpacing, kRowHeight);
    EXPECT_TRUE(first->isVisible());
    EXPECT_FALSE(second->isVisible());
    EXPECT_EQ(1, bar.hiddenEntryCount());
}

TEST(OverflowBar, SectionHeadingDoesNotEndTheBar)
{
    OverflowBar bar(Qt::Horizontal);
    bar.setSpacing(0);
    bar.setOverflowButtonSize(QSize(kRowHeight, kRowHeight));
    QToolButton* first = new QToolButton();
    first->setFixedSize(kRowHeight, kRowHeight);
    bar.addButton(first);
    QFrame* heading = new QFrame();
    heading->setFixedSize(kRowHeight, kRowHeight);
    QAction* headingStandIn = new QAction(&bar);
    headingStandIn->setSeparator(true);
    bar.addWidget(heading, headingStandIn);
    QToolButton* second = new QToolButton();
    second->setFixedSize(kRowHeight, kRowHeight);
    second->setText(QString::fromUtf8("second"));
    bar.addButton(second);
    QToolButton* third = new QToolButton();
    third->setFixedSize(kRowHeight, kRowHeight);
    third->setText(QString::fromUtf8("third"));
    bar.addButton(third);

    // Room for the first button and the heading, but the heading's buttons all fold, so it goes too.
    bar.show();
    bar.resize(3 * kRowHeight, kRowHeight);
    EXPECT_TRUE(first->isVisible());
    EXPECT_FALSE(heading->isVisible());
    EXPECT_FALSE(second->isVisible());
    EXPECT_TRUE(bar.overflowButton()->isVisible());
    Q_EMIT bar.overflowMenu()->aboutToShow();
    const QList<QAction*> items = bar.overflowMenu()->actions();
    ASSERT_EQ(2, items.size());
    EXPECT_FALSE(items[0]->isSeparator());
    EXPECT_FALSE(items[1]->isSeparator());

    bar.resize(4 * kRowHeight, kRowHeight);
    EXPECT_TRUE(heading->isVisible());
    EXPECT_TRUE(third->isVisible());
    EXPECT_FALSE(bar.overflowButton()->isVisible());
}

TEST(OverflowBar, OverflowButtonTakesTheSizeSet)
{
    OverflowBar bar(Qt::Horizontal);
    const QSize small(15, 15);
    bar.setOverflowButtonSize(small);
    EXPECT_EQ(small, bar.overflowButton()->size());
    QWidget* low = new QWidget();
    low->setFixedSize(10, 10);
    bar.addWidget(low, new QAction(QString::fromUtf8("low"), &bar));
    EXPECT_EQ(small.height(), bar.sizeHint().height());
    EXPECT_EQ(10, bar.minimumSizeHint().width());
}

TEST(OverflowBar, PushButtonsAndCheckBoxesFoldWithTheirLabels)
{
    OverflowBar bar(Qt::Horizontal);
    const QSize size = bar.overflowButton()->minimumSize();

    QPushButton* first = new QPushButton(QString::fromUtf8("First"));
    first->setFixedSize(size);
    bar.addButton(first);

    QPushButton* withMenu = new QPushButton();
    withMenu->setFixedSize(size);
    QMenu* menu = new QMenu(withMenu);
    menu->addAction(QString::fromUtf8("inner"));
    withMenu->setMenu(menu);
    bar.addButton(withMenu, QString::fromUtf8("Choices"));

    QCheckBox* box = new QCheckBox(QString::fromUtf8("Queue Renders"));
    box->setFixedSize(size);
    bar.addButton(box, QString::fromUtf8("Queue"));

    QPushButton* icon = new QPushButton();
    icon->setFixedSize(size);
    icon->setCheckable(true);
    icon->setToolTip(QString::fromUtf8("<p><b>Proxy mode:</b></p><p>Renders at a lower resolution.</p>"));
    bar.addButton(icon);

    bar.show();
    bar.resize(2 * size.width(), size.height());
    EXPECT_TRUE(first->isVisible());
    EXPECT_FALSE(box->isVisible());

    std::vector<QAction*> listed = listedActions(bar);
    ASSERT_EQ(3u, listed.size());
    EXPECT_EQ(QString::fromUtf8("Choices"), listed[0]->text());
    EXPECT_TRUE(listed[0]->menu() == menu);
    EXPECT_EQ(QString::fromUtf8("Queue"), listed[1]->text());
    EXPECT_TRUE(listed[1]->isCheckable());
    EXPECT_EQ(QString::fromUtf8("Proxy mode"), listed[2]->text());

    EXPECT_FALSE(box->isChecked());
    listed[1]->trigger();
    EXPECT_TRUE(box->isChecked());
    Q_EMIT bar.overflowMenu()->aboutToShow();
    listed = listedActions(bar);
    ASSERT_EQ(3u, listed.size());
    EXPECT_TRUE(listed[1]->isChecked());
}

TEST(OverflowBar, ChoiceStandInListsAndChooses)
{
    OverflowBar bar(Qt::Horizontal);
    const QSize size = bar.overflowButton()->minimumSize();
    QStringList items;
    items << QString::fromUtf8("RGB") << QString::fromUtf8("Red") << QString::fromUtf8("Alpha");
    int current = 0;
    QAction* standIn = makeChoiceStandIn(QString::fromUtf8("Channels"), [&items]() { return items; }, [&current]() { return current; }, [&current](int index) { current = index; }, &bar);
    ASSERT_TRUE(standIn != 0);
    ASSERT_TRUE(standIn->menu() != 0);
    EXPECT_EQ(QString::fromUtf8("Channels"), standIn->text());

    QAction* first = new QAction(QString::fromUtf8("first"), &bar);
    bar.addActionButton(first);
    QWidget* combo = new QWidget();
    combo->setFixedSize(size);
    bar.addWidget(combo, standIn);
    QAction* last = new QAction(QString::fromUtf8("last"), &bar);
    bar.addActionButton(last);

    bar.show();
    bar.resize(2 * size.width(), size.height());
    EXPECT_FALSE(combo->isVisible());
    const std::vector<QAction*> listed = listedActions(bar);
    ASSERT_EQ(2u, listed.size());
    EXPECT_TRUE(listed[0] == standIn);

    QMenu* sub = standIn->menu();
    Q_EMIT sub->aboutToShow();
    QList<QAction*> entries = sub->actions();
    ASSERT_EQ(3, entries.size());
    EXPECT_EQ(QString::fromUtf8("Red"), entries[1]->text());
    EXPECT_TRUE(entries[0]->isChecked());
    EXPECT_FALSE(entries[1]->isChecked());
    entries[2]->trigger();
    EXPECT_EQ(2, current);

    // The next opening lists the widget's items as they are then.
    items << QString::fromUtf8("Matte");
    Q_EMIT sub->aboutToShow();
    entries = sub->actions();
    ASSERT_EQ(4, entries.size());
    EXPECT_TRUE(entries[2]->isChecked());
}
