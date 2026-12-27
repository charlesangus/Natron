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

#include <cstddef>
#include <vector>

#include <QGuiApplication>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QScreen>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <gtest/gtest.h>

#include "Gui/HotboxMenu.h"

NATRON_NAMESPACE_USING

namespace {

const QSize kBox(100, 30);
const QSize kCentre(140, 44);
const int kGap = 4;

QString
utf8(const char* text)
{
    return QString::fromUtf8(text);
}

TEST(HotboxMenuLayout, NearRowsFillAlternatelyThenTheSides)
{
    const std::vector<QRect> rects = HotboxMenu::layoutBoxes(8, kBox, kCentre, kGap);

    ASSERT_EQ(8u, rects.size());
    // Entries alternate above and below, left to right, three to the nearest row of each.
    EXPECT_EQ(QRect(-154, -56, 100, 30), rects[0]);
    EXPECT_EQ(QRect(-154, 26, 100, 30), rects[1]);
    EXPECT_EQ(QRect(-50, -56, 100, 30), rects[2]);
    EXPECT_EQ(QRect(54, 26, 100, 30), rects[5]);
    EXPECT_EQ(QRect(-174, -15, 100, 30), rects[6]);
    EXPECT_EQ(QRect(74, -15, 100, 30), rects[7]);

    EXPECT_TRUE(HotboxMenu::layoutBoxes(0, kBox, kCentre, kGap).empty());
}

TEST(HotboxMenuLayout, OuterRowsSitHalfABoxAcross)
{
    const std::vector<QRect> full = HotboxMenu::layoutBoxes(16, kBox, kCentre, kGap);

    ASSERT_EQ(16u, full.size());
    EXPECT_EQ(QRect(-206, -90, 100, 30), full[8]);
    EXPECT_EQ(QRect(-206, 60, 100, 30), full[9]);
    EXPECT_EQ(QRect(106, -90, 100, 30), full[14]);

    // Three boxes over a row of three would stack straight up, so the outer row shifts.
    const std::vector<QRect> partial = HotboxMenu::layoutBoxes(14, kBox, kCentre, kGap);

    ASSERT_EQ(14u, partial.size());
    EXPECT_EQ(QRect(-102, -90, 100, 30), partial[8]);
    EXPECT_EQ(QRect(2, -90, 100, 30), partial[10]);
}

TEST(HotboxMenuLayout, BoxesNeverOverlap)
{
    const QRect centre(-70, -22, 140, 44);

    for (int count = 1; count <= 24; ++count) {
        const std::vector<QRect> rects = HotboxMenu::layoutBoxes(count, kBox, kCentre, kGap);

        ASSERT_EQ((std::size_t)count, rects.size());
        for (std::size_t i = 0; i < rects.size(); ++i) {
            EXPECT_EQ(kBox, rects[i].size());
            EXPECT_FALSE(rects[i].intersects(centre)) << count << " boxes, box " << i;
            for (std::size_t j = i + 1; j < rects.size(); ++j) {
                EXPECT_FALSE(rects[i].intersects(rects[j])) << count << " boxes, " << i << " and " << j;
            }
        }
    }
}

TEST(HotboxMenuLayout, SameListSameBoxes)
{
    EXPECT_EQ(HotboxMenu::layoutBoxes(11, kBox, kCentre, kGap), HotboxMenu::layoutBoxes(11, kBox, kCentre, kGap));
}

TEST(HotboxMenuLayout, BoxHits)
{
    const std::vector<QRect> rects = HotboxMenu::layoutBoxes(6, kBox, kCentre, kGap);

    EXPECT_EQ(0, HotboxMenu::boxAt(rects, rects[0].center(), kGap));
    EXPECT_EQ(5, HotboxMenu::boxAt(rects, rects[5].center(), kGap));
    // The gap between two neighbours belongs to one of them.
    EXPECT_EQ(0, HotboxMenu::boxAt(rects, QPoint(rects[0].right() + 2, rects[0].center().y()), kGap));
    EXPECT_EQ(2, HotboxMenu::boxAt(rects, QPoint(rects[0].right() + 3, rects[0].center().y()), kGap));
    EXPECT_EQ(-1, HotboxMenu::boxAt(rects, QPoint(0, 0), kGap));
    EXPECT_EQ(-1, HotboxMenu::boxAt(rects, QPoint(1000, 0), kGap));
    EXPECT_EQ(-1, HotboxMenu::boxAt(std::vector<QRect>(), QPoint(0, 0), kGap));
}

TEST(HotboxMenuLayout, MenuStaysOnScreen)
{
    const QRect screen(0, 0, 800, 600);
    const QRect bounds(-100, -50, 201, 101);

    EXPECT_EQ(QPoint(400, 300), HotboxMenu::centreOnScreen(QPoint(400, 300), bounds, screen));
    EXPECT_EQ(QPoint(100, 300), HotboxMenu::centreOnScreen(QPoint(50, 300), bounds, screen));
    EXPECT_EQ(QPoint(699, 549), HotboxMenu::centreOnScreen(QPoint(790, 590), bounds, screen));
    EXPECT_EQ(QPoint(100, 50), HotboxMenu::centreOnScreen(QPoint(10, 10), bounds, screen));
    EXPECT_EQ(QPoint(10, 10), HotboxMenu::centreOnScreen(QPoint(10, 10), bounds, QRect()));
}

HotboxMenu::Entry
leaf(const char* label,
     int id)
{
    HotboxMenu::Entry entry;

    entry.label = utf8(label);
    entry.id = id;

    return entry;
}

class HotboxMenuTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        _root.children.push_back(leaf("Alpha", 10));
        _root.children.push_back(leaf("Beta", 11));
        _root.children.back().enabled = false;

        HotboxMenu::Entry group = leaf("Group", 12);

        group.children.push_back(leaf("X", 20));
        group.children.push_back(leaf("Y", 21));
        group.marked = true;
        _root.children.push_back(group);

        QScreen* screen = QGuiApplication::primaryScreen();

        _centre = screen ? screen->geometry().center() : QPoint(400, 300);
        _picked = -1;
        _cancels = 0;
        QObject::connect(&_menu, &HotboxMenu::picked, [this](int id) {
            _picked = id;
        });
        QObject::connect(&_menu, &HotboxMenu::cancelled, [this]() {
            ++_cancels;
        });
    }

    QPoint boxPoint(int index) const
    {
        const QVariantList rects = _menu.property("entryRects").toList();

        return rects.at(index).toRect().center();
    }

    HotboxMenu _menu;
    HotboxMenu::Entry _root;
    QPoint _centre;
    int _picked;
    int _cancels;
};

TEST_F(HotboxMenuTest, HoverAndPickReportTheId)
{
    _menu.openMenu(_root, utf8("Title"), _centre);
    EXPECT_TRUE(_menu.isVisible());
    EXPECT_EQ(QStringList() << utf8("Alpha") << utf8("Beta") << utf8("Group"), _menu.property("entries").toStringList());
    EXPECT_EQ(utf8("Title"), _menu.property("title").toString());
    EXPECT_EQ(2, _menu.property("currentIndex").toInt());
    EXPECT_EQ(3, _menu.property("entryRects").toList().size());

    _menu.trackPointer(boxPoint(0));
    EXPECT_EQ(0, _menu.property("litIndex").toInt());
    EXPECT_EQ(utf8("Alpha"), _menu.property("litLabel").toString());

    EXPECT_EQ(HotboxMenu::eActivatePicked, _menu.activateLit());
    EXPECT_EQ(10, _picked);
    EXPECT_EQ(0, _cancels);
    EXPECT_FALSE(_menu.isVisible());
}

TEST_F(HotboxMenuTest, DisabledEntriesDoNotLight)
{
    _menu.openMenu(_root, QString(), _centre);
    _menu.trackPointer(boxPoint(1));
    EXPECT_EQ(-1, _menu.property("litIndex").toInt());
}

TEST_F(HotboxMenuTest, ChildGridKeepsTheCentre)
{
    _menu.openMenu(_root, utf8("Title"), _centre);

    const QPoint centre = _menu.getCentre();

    _menu.trackPointer(boxPoint(2));
    EXPECT_EQ(HotboxMenu::eActivateDescended, _menu.activateLit());
    EXPECT_EQ(-1, _picked);
    EXPECT_TRUE(_menu.isVisible());
    EXPECT_EQ(1, _menu.property("depth").toInt());
    EXPECT_EQ(centre, _menu.getCentre());
    EXPECT_EQ(utf8("Group"), _menu.property("title").toString());
    EXPECT_EQ(QStringList() << utf8("Group"), _menu.property("path").toStringList());
    EXPECT_EQ(QStringList() << utf8("X") << utf8("Y"), _menu.property("entries").toStringList());

    _menu.trackPointer(boxPoint(1));
    EXPECT_EQ(HotboxMenu::eActivatePicked, _menu.activateLit());
    EXPECT_EQ(21, _picked);
}

TEST_F(HotboxMenuTest, CrossingANestedCentreStaysInTheGrid)
{
    _menu.openMenu(_root, utf8("Title"), _centre);
    _menu.trackPointer(boxPoint(2));
    ASSERT_TRUE(_menu.descendLit());

    _menu.trackPointer(_menu.getCentre());
    EXPECT_TRUE(_menu.isPointerOnCentre());
    _menu.trackPointer(boxPoint(0));
    EXPECT_FALSE(_menu.isPointerOnCentre());
    _menu.trackPointer(_menu.getCentre());
    EXPECT_EQ(1, _menu.property("depth").toInt());
    EXPECT_EQ(-1, _menu.property("litIndex").toInt());
    _menu.trackPointer(boxPoint(1));
    EXPECT_EQ(utf8("Y"), _menu.property("litLabel").toString());
}

TEST_F(HotboxMenuTest, ClickOnANestedCentreReturnsToTheParent)
{
    _menu.openMenu(_root, utf8("Title"), _centre);
    _menu.trackPointer(boxPoint(2));
    ASSERT_TRUE(_menu.descendLit());

    _menu.trackPointer(boxPoint(0));
    _menu.trackPointer(_menu.getCentre());
    EXPECT_EQ(HotboxMenu::eActivateAscended, _menu.activateLit());
    EXPECT_EQ(0, _menu.property("depth").toInt());
    EXPECT_EQ(utf8("Title"), _menu.property("title").toString());
    EXPECT_TRUE(_menu.isVisible());
    EXPECT_EQ(0, _cancels);
    EXPECT_EQ(-1, _picked);
}

TEST_F(HotboxMenuTest, PointerStartsOnTheCentre)
{
    _menu.openMenu(_root, QString(), _centre);
    EXPECT_TRUE(_menu.isPointerOnCentre());
    _menu.trackPointer(boxPoint(0));
    EXPECT_FALSE(_menu.isPointerOnCentre());

    _menu.openMenu(_root, QString(), _centre);
    EXPECT_TRUE(_menu.isPointerOnCentre());
}

TEST_F(HotboxMenuTest, NothingLitCancels)
{
    _menu.openMenu(_root, QString(), _centre);
    _menu.trackPointer(_menu.getCentre());
    EXPECT_EQ(HotboxMenu::eActivateCancelled, _menu.activateLit());
    EXPECT_EQ(1, _cancels);
    EXPECT_EQ(-1, _picked);
    EXPECT_FALSE(_menu.isVisible());
}
} // namespace
