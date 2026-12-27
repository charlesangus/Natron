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
#include <memory>
#include <string>
#include <vector>

#include <QEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
#include <QList>
#include <QMouseEvent>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QScreen>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/Blur.h"

#include "Gui/ColorTrackballTarget.h"
#include "Gui/EditModeController.h"
#include "Gui/EditModeHoldTracker.h"
#include "Gui/EditModePieMenu.h"
#include "Gui/EditModePieModel.h"
#include "Gui/HotboxMenu.h"
#include "Gui/KnobGui.h"

#include "EditModeTestSupport.h"

NATRON_NAMESPACE_ENTER

class EditModePieTestAccess {
public:
    static std::unique_ptr<EditModeController> make()
    {
        return std::unique_ptr<EditModeController>(new EditModeController(nullptr));
    }

    static bool crosshairHeld(const EditModeController& mode)
    {
        return mode._cursors.isCrosshairHeld();
    }

    static void beginStroke(EditModeController& mode,
                            const QPoint& globalPos)
    {
        mode._lastPos = QPointF(globalPos);
        mode._pointerPos = globalPos;
        mode._strokeStartPos = globalPos;
        mode.beginStroke();
    }

    static void useKnobSelection(EditModeController& mode,
                                 EditModeKnobSelection* selection)
    {
        mode._knobSelection = selection;
    }
};

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

namespace {

QString
utf8(const char* text)
{
    return QString::fromUtf8(text);
}

class EditModePieMenuTest
    : public EditModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        EditModeNodeTest::SetUp();
        _blur = create(PLUGINID_NATRON_BLUR, PLUGIN_MAJOR_NATRON_BLUR);
        ASSERT_TRUE(bool(_blur));

        KnobHolder* holder = _blur->getEffectInstance().get();
        const char* const loose[] = { "pieA", "pieB", "pieC" };
        const char* const grouped[] = { "pieX", "pieY", "pieZ" };

        _group = AppManager::createKnob<KnobGroup>(holder, std::string("Extra"), 1, false);
        for (int i = 0; i < 3; ++i) {
            KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, std::string(loose[i]), 1, false);

            _knobs.push_back(container().guiFor(knob));
        }
        for (int i = 0; i < 3; ++i) {
            KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, std::string(grouped[i]), 1, false);

            _group->addKnob(knob);
            _knobs.push_back(container().guiFor(knob));
        }

        std::vector<KnobGui*> knobs;

        for (std::size_t i = 0; i < _knobs.size(); ++i) {
            ASSERT_TRUE(bool(_knobs[i]));
            knobs.push_back(_knobs[i].get());
        }
        _root = buildEditModePieTree(knobs);
        ASSERT_EQ(4u, _root.children.size());

        QScreen* screen = QGuiApplication::primaryScreen();

        _centre = screen ? screen->geometry().center() : QPoint(400, 300);
        _mode = EditModePieTestAccess::make();
    }

    virtual void TearDown() OVERRIDE
    {
        if (_mode) {
            _mode->cancelPie();
            _mode->exit();
        }
        _mode.reset();
        _root = EditModePieEntry();
        _knobs.clear();
        _group.reset();
        _blur.reset();
        EditModeNodeTest::TearDown();
    }

    KnobGui* knob(int i) const
    {
        return _knobs[i].get();
    }

    EditModePieMenu* menu() const
    {
        return _mode->getPieMenu();
    }

    // The middle of box index of the grid now showing.
    QPoint boxPoint(int index) const
    {
        const QVariantList rects = menu()->property("entryRects").toList();

        return rects.at(index).toRect().center();
    }

    bool moveTo(const QPoint& globalPos)
    {
        QMouseEvent e(QEvent::MouseMove, QPointF(globalPos), QPointF(globalPos), Qt::NoButton, Qt::NoButton, Qt::NoModifier);

        return _mode->eventFilter(nullptr, &e);
    }

    bool clickAt(const QPoint& globalPos)
    {
        QMouseEvent e(QEvent::MouseButtonPress, QPointF(globalPos), QPointF(globalPos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);

        return _mode->eventFilter(nullptr, &e);
    }

    bool pressKey(int key)
    {
        QKeyEvent e(QEvent::KeyPress, key, Qt::NoModifier);

        return _mode->eventFilter(nullptr, &e);
    }

    bool open(KnobGui* current = 0,
              QWidget* owner = 0)
    {
        return _mode->openPie(_root, owner, _centre, _centre, current);
    }

    KnobGui* targetKnob() const
    {
        EditModeTarget* target = _mode->getEditModeTarget();

        return target ? target->getKnobGui() : 0;
    }

    NodePtr _blur;
    KnobGroupPtr _group;
    std::vector<KnobGuiPtr> _knobs;
    EditModePieEntry _root;
    QPoint _centre;
    std::unique_ptr<EditModeController> _mode;
};

TEST_F(EditModePieMenuTest, HoldMoveReleaseFromOffEngages)
{
    ASSERT_TRUE(open());
    ASSERT_TRUE(_mode->isPieOpen());
    ASSERT_TRUE(menu() != nullptr);
    EXPECT_TRUE(menu()->isVisible());

    QStringList expected;

    expected << utf8("pieA") << utf8("pieB") << utf8("pieC") << utf8("Extra");
    EXPECT_EQ(expected, menu()->property("entries").toStringList());
    EXPECT_EQ(-1, menu()->property("litIndex").toInt());
    EXPECT_EQ(-1, menu()->property("currentIndex").toInt());

    EXPECT_TRUE(moveTo(boxPoint(1)));
    EXPECT_EQ(1, menu()->property("litIndex").toInt());
    EXPECT_EQ(utf8("pieB"), menu()->property("litLabel").toString());

    _mode->releasePie();
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_FALSE(menu()->isVisible());
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(knob(1), targetKnob());
}

TEST_F(EditModePieMenuTest, APickCarriesTheLabelSelection)
{
    EditModeKnobSelection selection;

    EditModePieTestAccess::useKnobSelection(*_mode, &selection);
    ASSERT_TRUE(selection.selectKnob(knob(0)));
    ASSERT_TRUE(open());
    EXPECT_TRUE(moveTo(boxPoint(1)));
    _mode->releasePie();
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(knob(1), targetKnob());
    EXPECT_EQ(knob(1), selection.selectedKnob());
    EXPECT_TRUE(knob(1)->isEditModeSelected());
    EXPECT_FALSE(knob(0)->isEditModeSelected());

    _mode->exit();
    EXPECT_EQ(knob(1), rankEditModeKnobs(selection.selectedKnob(), knob(2), knob(0)));
    EditModePieTestAccess::useKnobSelection(*_mode, 0);
}

TEST_F(EditModePieMenuTest, HoldMoveReleaseFromOnMovesTheMode)
{
    ASSERT_TRUE(_mode->engage(makeEditModeTarget(knob(0))));
    ASSERT_TRUE(open(knob(0)));
    EXPECT_EQ(0, menu()->property("currentIndex").toInt());
    EXPECT_FALSE(EditModePieTestAccess::crosshairHeld(*_mode));

    moveTo(boxPoint(2));
    _mode->releasePie();
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(knob(2), targetKnob());
}

TEST_F(EditModePieMenuTest, FlickHoldFromOffPicksWithoutAnotherMove)
{
    EditModeHoldTracker* tracker = _mode->getHoldTracker();

    ASSERT_TRUE(tracker != nullptr);
    tracker->setHoldDelay(60000);

    EditModeController* mode = _mode.get();
    const EditModePieEntry root = _root;
    const QMetaObject::Connection onHeld = QObject::connect(tracker, &EditModeHoldTracker::held, [mode, root](const QPoint& origin, const QPoint& pointer) {
        mode->openPie(root, 0, origin, pointer, 0);
    });
    const QMetaObject::Connection onReleased = QObject::connect(tracker, &EditModeHoldTracker::released, [mode]() {
        mode->releasePie();
    });
    QList<QKeySequence> bindings;

    bindings << QKeySequence(utf8("Ctrl+E"));

    QKeyEvent shortcut(QEvent::ShortcutOverride, Qt::Key_E, Qt::ControlModifier);
    QKeyEvent press(QEvent::KeyPress, Qt::Key_E, Qt::ControlModifier);

    tracker->handleEvent(nullptr, &shortcut);
    tracker->handleEvent(nullptr, &press);
    tracker->begin(bindings, _centre);
    ASSERT_TRUE(tracker->isTracking());

    // One coalesced move onto box 1 makes the hold, and only the tracker sees it.
    const std::vector<QRect> boxes = HotboxMenu::layoutBoxes(4, HotboxMenu::boxSize(), HotboxMenu::centreBoxSize(), HotboxMenu::boxGap());
    const QPoint flick = _centre + boxes[1].center();
    QMouseEvent move(QEvent::MouseMove, QPointF(flick), QPointF(flick), Qt::NoButton, Qt::NoButton, Qt::NoModifier);

    tracker->handleEvent(nullptr, &move);
    ASSERT_TRUE(tracker->isHeld());
    ASSERT_TRUE(_mode->isPieOpen());
    EXPECT_EQ(1, menu()->property("litIndex").toInt());

    QKeyEvent release(QEvent::KeyRelease, Qt::Key_E, Qt::ControlModifier);

    _mode->eventFilter(nullptr, &release);
    QObject::disconnect(onHeld);
    QObject::disconnect(onReleased);
    EXPECT_FALSE(tracker->isTracking());
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(knob(1), targetKnob());
}

TEST_F(EditModePieMenuTest, CentreReleaseWithTheModeOffClosesThePieAndAsksTheCallerToEngage)
{
    ASSERT_TRUE(open());
    EXPECT_EQ(EditModeController::ePieReleaseCentre, _mode->releasePie());
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_FALSE(_mode->isEngaged());
}

TEST_F(EditModePieMenuTest, CentreReleaseWithTheModeOnKeepsItOn)
{
    ASSERT_TRUE(_mode->engage(makeEditModeTarget(knob(0))));
    ASSERT_TRUE(open(knob(0)));
    moveTo(boxPoint(1));
    moveTo(menu()->getCentre());
    EXPECT_EQ(-1, menu()->property("litIndex").toInt());
    EXPECT_EQ(EditModeController::ePieReleaseCentre, _mode->releasePie());
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(knob(0), targetKnob());
}

TEST_F(EditModePieMenuTest, ReleaseOffEveryBoxChangesNothing)
{
    ASSERT_TRUE(_mode->engage(makeEditModeTarget(knob(0))));
    ASSERT_TRUE(open(knob(0)));
    moveTo(menu()->getCentre() + QPoint(2000, 2000));
    EXPECT_EQ(-1, menu()->property("litIndex").toInt());
    EXPECT_EQ(EditModeController::ePieReleaseHandled, _mode->releasePie());
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(knob(0), targetKnob());
}

TEST_F(EditModePieMenuTest, CentreReleaseInANestedGridWaitsForAClick)
{
    ASSERT_TRUE(open());
    EXPECT_TRUE(clickAt(boxPoint(3)));
    ASSERT_EQ(1, menu()->property("depth").toInt());
    moveTo(menu()->getCentre());
    EXPECT_EQ(EditModeController::ePieReleaseHandled, _mode->releasePie());
    EXPECT_TRUE(_mode->isPieOpen());
    EXPECT_EQ(1, menu()->property("depth").toInt());

    clickAt(boxPoint(1));
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_EQ(knob(4), targetKnob());
}

TEST_F(EditModePieMenuTest, EscapeCancels)
{
    ASSERT_TRUE(_mode->engage(makeEditModeTarget(knob(0))));
    ASSERT_TRUE(open(knob(0)));
    moveTo(boxPoint(1));

    // Keys other than Escape do nothing while the pie is up.
    EXPECT_TRUE(pressKey(Qt::Key_A));
    EXPECT_TRUE(_mode->isPieOpen());

    EXPECT_TRUE(pressKey(Qt::Key_Escape));
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(knob(0), targetKnob());

    // A release after the cancel picks nothing.
    _mode->releasePie();
    EXPECT_EQ(knob(0), targetKnob());
}

TEST_F(EditModePieMenuTest, PickInsideAGroupGrid)
{
    ASSERT_TRUE(open());

    const QPoint firstCentre = menu()->getCentre();

    EXPECT_TRUE(clickAt(boxPoint(3)));
    ASSERT_EQ(1, menu()->property("depth").toInt());
    EXPECT_EQ(firstCentre, menu()->getCentre());
    EXPECT_EQ(utf8("Extra"), menu()->property("title").toString());

    QStringList expected;

    expected << utf8("pieX") << utf8("pieY") << utf8("pieZ");
    EXPECT_EQ(expected, menu()->property("entries").toStringList());
    EXPECT_EQ(QStringList() << utf8("Extra"), menu()->property("path").toStringList());

    moveTo(boxPoint(1));
    EXPECT_EQ(utf8("pieY"), menu()->property("litLabel").toString());
    _mode->releasePie();
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_EQ(knob(4), targetKnob());
}

TEST_F(EditModePieMenuTest, HoverOnANestedCentreStaysInTheGrid)
{
    ASSERT_TRUE(open());
    EXPECT_TRUE(clickAt(boxPoint(3)));
    ASSERT_EQ(1, menu()->property("depth").toInt());

    moveTo(menu()->getCentre());
    moveTo(boxPoint(0));
    moveTo(menu()->getCentre());
    EXPECT_EQ(1, menu()->property("depth").toInt());
    moveTo(boxPoint(2));
    EXPECT_EQ(utf8("pieZ"), menu()->property("litLabel").toString());
}

TEST_F(EditModePieMenuTest, ClickOnANestedCentreReturnsToTheParent)
{
    ASSERT_TRUE(open());
    EXPECT_TRUE(clickAt(boxPoint(3)));
    ASSERT_EQ(1, menu()->property("depth").toInt());

    EXPECT_TRUE(clickAt(menu()->getCentre()));
    EXPECT_TRUE(_mode->isPieOpen());
    EXPECT_EQ(0, menu()->property("depth").toInt());
    EXPECT_EQ(4, menu()->getEntryLabels().size());
    EXPECT_EQ(-1, menu()->property("litIndex").toInt());
}

TEST_F(EditModePieMenuTest, ClickPicksAndOpensGroups)
{
    ASSERT_TRUE(open());
    EXPECT_TRUE(clickAt(boxPoint(3)));
    EXPECT_TRUE(_mode->isPieOpen());
    ASSERT_EQ(1, menu()->property("depth").toInt());

    EXPECT_TRUE(clickAt(boxPoint(2)));
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_TRUE(_mode->isEngaged());
    EXPECT_EQ(knob(5), targetKnob());
}

TEST_F(EditModePieMenuTest, ReleaseOnAGroupWaitsForAClick)
{
    ASSERT_TRUE(open());
    moveTo(boxPoint(3));
    _mode->releasePie();
    EXPECT_TRUE(_mode->isPieOpen());
    EXPECT_EQ(1, menu()->property("depth").toInt());

    _mode->releasePie();
    EXPECT_TRUE(_mode->isPieOpen());

    clickAt(boxPoint(0));
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_EQ(knob(3), targetKnob());
}

TEST_F(EditModePieMenuTest, OwnerGoingAwayCloses)
{
    QWidget* owner = new QWidget();

    ASSERT_TRUE(open(0, owner));
    delete owner;
    EXPECT_FALSE(_mode->isPieOpen());
    EXPECT_FALSE(_mode->isEngaged());
}

TEST_F(EditModePieMenuTest, HoldingDuringAStrokeEndsIt)
{
    ASSERT_TRUE(_mode->engage(makeEditModeTarget(knob(0))));
    EditModePieTestAccess::beginStroke(*_mode, _centre);
    ASSERT_TRUE(_mode->isStrokeActive());
    ASSERT_TRUE(open(knob(0)));
    EXPECT_FALSE(_mode->isStrokeActive());
    EXPECT_TRUE(_mode->isEngaged());
}

TEST_F(EditModePieMenuTest, EmptyPieDoesNotOpen)
{
    EXPECT_FALSE(_mode->openPie(EditModePieEntry(), 0, _centre, _centre, 0));
    EXPECT_FALSE(_mode->isPieOpen());
}
} // namespace
