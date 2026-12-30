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

#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QKeyEvent>
#include <QKeySequence>
#include <QList>
#include <QMouseEvent>
#include <QPoint>
#include <QPointF>
#include <QString>

#include <gtest/gtest.h>

#include "Gui/EditModeHoldTracker.h"

NATRON_NAMESPACE_USING

namespace {

QList<QKeySequence>
ctrlE()
{
    QList<QKeySequence> bindings;

    bindings << QKeySequence(QString::fromUtf8("Ctrl+E"));

    return bindings;
}

class EditModeHoldTrackerTest
    : public ::testing::Test {
protected:
    EditModeHoldTrackerTest()
        : _tracker()
        , _taps(0)
        , _holds(0)
        , _releases(0)
        , _cancels(0)
        , _origin(400, 300)
        , _tapOrigin()
        , _holdOrigin()
        , _holdPointer()
        , _releaseOrigin()
    {
    }

    virtual void SetUp() OVERRIDE
    {
        QObject::connect(&_tracker, &EditModeHoldTracker::tapped, [this](const QPoint& origin) {
            ++_taps;
            _tapOrigin = origin;
        });
        QObject::connect(&_tracker, &EditModeHoldTracker::held, [this](const QPoint& origin, const QPoint& pointer) {
            ++_holds;
            _holdOrigin = origin;
            _holdPointer = pointer;
        });
        QObject::connect(&_tracker, &EditModeHoldTracker::released, [this](const QPoint& origin) {
            ++_releases;
            _releaseOrigin = origin;
        });
        QObject::connect(&_tracker, &EditModeHoldTracker::cancelled, [this]() {
            ++_cancels;
        });
        // Long enough that no test but the timed one reaches it.
        _tracker.setHoldDelay(60000);
    }

    bool key(QEvent::Type type,
             int k,
             Qt::KeyboardModifiers modifiers,
             bool autoRepeat = false)
    {
        QKeyEvent e(type, k, modifiers, QString(), autoRepeat);

        return _tracker.handleEvent(nullptr, &e);
    }

    void pressCtrlE()
    {
        key(QEvent::ShortcutOverride, Qt::Key_E, Qt::ControlModifier);
        key(QEvent::KeyPress, Qt::Key_E, Qt::ControlModifier);
    }

    void moveTo(const QPoint& globalPos)
    {
        QMouseEvent e(QEvent::MouseMove, QPointF(globalPos), QPointF(globalPos), Qt::NoButton, Qt::NoButton, Qt::NoModifier);

        _tracker.handleEvent(nullptr, &e);
    }

    EditModeHoldTracker _tracker;
    int _taps;
    int _holds;
    int _releases;
    int _cancels;
    QPoint _origin;
    QPoint _tapOrigin;
    QPoint _holdOrigin;
    QPoint _holdPointer;
    QPoint _releaseOrigin;
};

TEST(EditModeHoldTrackerDelay, DefaultIsJustNoticeable)
{
    EXPECT_GE(EditModeHoldTracker::defaultHoldDelayMs(), 50);
    EXPECT_LE(EditModeHoldTracker::defaultHoldDelayMs(), 100);
}

TEST_F(EditModeHoldTrackerTest, QuickReleaseOfTheKeyIsATap)
{
    pressCtrlE();
    _tracker.begin(ctrlE(), _origin);
    EXPECT_TRUE(_tracker.isTracking());
    EXPECT_EQ(0, _taps);

    key(QEvent::KeyRelease, Qt::Key_E, Qt::ControlModifier);
    EXPECT_EQ(1, _taps);
    EXPECT_EQ(_origin, _tapOrigin);
    EXPECT_EQ(0, _holds);
    EXPECT_FALSE(_tracker.isTracking());
}

TEST_F(EditModeHoldTrackerTest, QuickReleaseOfTheModifierIsATap)
{
    pressCtrlE();
    _tracker.begin(ctrlE(), _origin);
    key(QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier);
    EXPECT_EQ(1, _taps);
    EXPECT_FALSE(_tracker.isTracking());

    // The E still down no longer makes a later trigger a hold.
    _tracker.begin(ctrlE(), _origin);
    EXPECT_EQ(2, _taps);
    EXPECT_FALSE(_tracker.isTracking());
}

TEST_F(EditModeHoldTrackerTest, OtherKeysDoNotEndIt)
{
    pressCtrlE();
    _tracker.begin(ctrlE(), _origin);
    key(QEvent::KeyRelease, Qt::Key_A, Qt::ControlModifier);
    key(QEvent::KeyRelease, Qt::Key_Shift, Qt::ControlModifier);
    EXPECT_TRUE(_tracker.isTracking());
    EXPECT_EQ(0, _taps);
}

TEST_F(EditModeHoldTrackerTest, WaitingOutTheDelayIsAHold)
{
    _tracker.setHoldDelay(10);
    pressCtrlE();
    _tracker.begin(ctrlE(), _origin);

    QElapsedTimer timer;

    timer.start();
    while ((_holds == 0) && (timer.elapsed() < 5000)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    EXPECT_EQ(1, _holds);
    EXPECT_EQ(_origin, _holdOrigin);
    EXPECT_EQ(_origin, _holdPointer);
    EXPECT_TRUE(_tracker.isHeld());

    key(QEvent::KeyRelease, Qt::Key_E, Qt::ControlModifier);
    EXPECT_EQ(1, _releases);
    EXPECT_EQ(_origin, _releaseOrigin);
    EXPECT_EQ(0, _taps);
    EXPECT_FALSE(_tracker.isTracking());
}

TEST_F(EditModeHoldTrackerTest, MovingFarEnoughIsAHold)
{
    const int threshold = 2 * QApplication::startDragDistance();

    pressCtrlE();
    _tracker.begin(ctrlE(), _origin);
    moveTo(_origin + QPoint(threshold, 0));
    EXPECT_EQ(0, _holds);
    EXPECT_FALSE(_tracker.isHeld());

    moveTo(_origin + QPoint(threshold + 2, 0));
    EXPECT_EQ(1, _holds);
    EXPECT_EQ(_origin, _holdOrigin);
    EXPECT_EQ(_origin + QPoint(threshold + 2, 0), _holdPointer);
    EXPECT_TRUE(_tracker.isHeld());

    key(QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier);
    EXPECT_EQ(1, _releases);
    EXPECT_EQ(_origin, _releaseOrigin);
    EXPECT_EQ(0, _taps);
}

TEST_F(EditModeHoldTrackerTest, AutoRepeatIsEatenAndNeverEndsIt)
{
    pressCtrlE();
    _tracker.begin(ctrlE(), _origin);
    EXPECT_TRUE(key(QEvent::KeyRelease, Qt::Key_E, Qt::ControlModifier, true));
    EXPECT_TRUE(key(QEvent::KeyPress, Qt::Key_E, Qt::ControlModifier, true));
    EXPECT_TRUE(_tracker.isTracking());
    EXPECT_EQ(0, _taps);

    key(QEvent::KeyRelease, Qt::Key_E, Qt::ControlModifier);
    EXPECT_EQ(1, _taps);

    // Once idle, repeats of the key belong to whoever has the focus.
    EXPECT_FALSE(key(QEvent::KeyPress, Qt::Key_E, Qt::ControlModifier, true));
}

TEST_F(EditModeHoldTrackerTest, LosingTheFocusCancels)
{
    pressCtrlE();
    _tracker.begin(ctrlE(), _origin);
    moveTo(_origin + QPoint(100, 0));
    ASSERT_TRUE(_tracker.isHeld());

    QEvent deactivate(QEvent::ApplicationDeactivate);

    _tracker.handleEvent(nullptr, &deactivate);
    EXPECT_EQ(1, _cancels);
    EXPECT_FALSE(_tracker.isTracking());

    key(QEvent::KeyRelease, Qt::Key_E, Qt::ControlModifier);
    EXPECT_EQ(0, _releases);
    EXPECT_EQ(0, _taps);
}

TEST_F(EditModeHoldTrackerTest, TwoStepBindingTapsAtOnce)
{
    QList<QKeySequence> bindings;

    bindings << QKeySequence(QString::fromUtf8("Ctrl+K, Ctrl+E"));
    pressCtrlE();
    _tracker.begin(bindings, _origin);
    EXPECT_EQ(1, _taps);
    EXPECT_FALSE(_tracker.isTracking());
}

TEST_F(EditModeHoldTrackerTest, TriggerWithoutTheKeyDownTapsAtOnce)
{
    _tracker.begin(ctrlE(), _origin);
    EXPECT_EQ(1, _taps);
    EXPECT_FALSE(_tracker.isTracking());

    // A key that went down and came back up before the trigger does not count either.
    pressCtrlE();
    key(QEvent::KeyRelease, Qt::Key_E, Qt::ControlModifier);
    _tracker.begin(ctrlE(), _origin);
    EXPECT_EQ(2, _taps);
}

TEST_F(EditModeHoldTrackerTest, AnotherBindingDoesNotMatch)
{
    key(QEvent::ShortcutOverride, Qt::Key_E, Qt::ControlModifier | Qt::ShiftModifier);
    _tracker.begin(ctrlE(), _origin);
    EXPECT_EQ(1, _taps);
    EXPECT_FALSE(_tracker.isTracking());
}

TEST_F(EditModeHoldTrackerTest, BeginWhileTrackingIsIgnored)
{
    pressCtrlE();
    _tracker.begin(ctrlE(), _origin);
    _tracker.begin(ctrlE(), _origin + QPoint(50, 50));
    EXPECT_EQ(0, _taps);
    key(QEvent::KeyRelease, Qt::Key_E, Qt::ControlModifier);
    EXPECT_EQ(1, _taps);
    EXPECT_EQ(_origin, _tapOrigin);
}

TEST_F(EditModeHoldTrackerTest, HandingAnEventOverTwiceIsHarmless)
{
    pressCtrlE();
    _tracker.begin(ctrlE(), _origin);

    QKeyEvent release(QEvent::KeyRelease, Qt::Key_E, Qt::ControlModifier);

    _tracker.handleEvent(nullptr, &release);
    _tracker.handleEvent(nullptr, &release);
    EXPECT_EQ(1, _taps);
    EXPECT_EQ(0, _releases);
}
} // namespace
