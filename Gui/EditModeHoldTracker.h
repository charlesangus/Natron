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

#ifndef Gui_EditModeHoldTracker_h
#define Gui_EditModeHoldTracker_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QKeySequence>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QTimer>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

class QEvent;
class QMouseEvent;

NATRON_NAMESPACE_ENTER

/**
 * @brief The modifier a modifier key's own press or release changes (Control for Key_Control),
 * or none for any other key.
 **/
Qt::KeyboardModifiers editModeModifierOfKey(int key);

/**
 * @brief The global position of e, as delivered to watched. A synthetic event built with only a
 * local position gets QCursor::pos() as its global one, which never moves; mapping the local
 * position through watched is right for both kinds.
 **/
QPointF editModeEventGlobalPosition(QObject* watched, QMouseEvent* e);

/**
 * @brief Tells a tap of the Edit Mode shortcut from a hold. The action fires on the key press;
 * begin() then watches the application's events. Releasing the shortcut's key or any of its
 * modifiers before the hold delay emits tapped(). Reaching the delay, or moving the pointer
 * further than twice the drag distance while held, emits held() with the pointer's position
 * as last seen, and the later release released() with the origin. The delay is only just
 * noticeable, so the pie shows almost at once while a quick tap still reads as a tap. Focus leaving the application or a modal
 * dialog coming up emits cancelled(). Auto-repeated key events never count as a release, and
 * while tracking they are eaten.
 *
 * Which key fired the action is not passed with QAction::triggered, so the tracker keeps an
 * app-wide filter for its whole life that remembers the last key going down (from its
 * ShortcutOverride, which every key press sends before the shortcut map acts on it). A binding
 * of more than one step has no hold: begin() emits tapped() at once, as does a trigger with no
 * matching key down, such as one from a script.
 **/
class EditModeHoldTracker
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static int defaultHoldDelayMs();

    explicit EditModeHoldTracker(QObject* parent = nullptr);
    virtual ~EditModeHoldTracker() OVERRIDE;

    void setHoldDelay(int ms);

    /**
     * @brief Starts telling a tap from a hold of whichever single-step binding in bindings is
     * the key last seen going down, with origin as the pointer's position. Ignored while
     * already tracking.
     **/
    void begin(const QList<QKeySequence>& bindings, const QPoint& origin);

    /**
     * @brief Stops tracking and emits cancelled(), unless idle.
     **/
    void cancel();

    bool isTracking() const
    {
        return _state != eStateIdle;
    }

    bool isHeld() const
    {
        return _state == eStateHeld;
    }

    /**
     * @brief Feeds one event to the tracker; true when it must be eaten. Handing the same event
     * over twice is harmless, which lets the Edit Mode's own filter, which eats most key and
     * pointer events while engaged, hand them over before acting on them.
     **/
    bool handleEvent(QObject* watched, QEvent* event);

    virtual bool eventFilter(QObject* watched, QEvent* event) OVERRIDE;

Q_SIGNALS:

    void tapped(const QPoint& origin);
    void held(const QPoint& origin, const QPoint& pointer);
    void released(const QPoint& origin);
    void cancelled();

private:
    enum StateEnum {
        eStateIdle,
        eStatePending,
        eStateHeld
    };

    void stop();
    void becomeHeld();
    void onTimeout();

    int _holdDelayMs;
    StateEnum _state;
    QPoint _origin;
    QPoint _pointer;
    int _key;
    Qt::KeyboardModifiers _modifiers;
    int _downKey;
    Qt::KeyboardModifiers _downModifiers;
    QTimer _timer;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_EditModeHoldTracker_h
