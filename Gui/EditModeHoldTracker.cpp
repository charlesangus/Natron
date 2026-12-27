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

#include "EditModeHoldTracker.h"

#include <cmath>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointF>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

NATRON_NAMESPACE_ENTER

namespace {
const Qt::KeyboardModifiers kShortcutModifiers = Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier;
} // namespace

QPointF
editModeEventGlobalPosition(QObject* watched,
                            QMouseEvent* e)
{
    if (watched && watched->isWidgetType()) {
        return static_cast<QWidget*>(watched)->mapToGlobal(e->position());
    }

    return e->globalPosition();
}

Qt::KeyboardModifiers
editModeModifierOfKey(int key)
{
    switch (key) {
    case Qt::Key_Control:
        return Qt::ControlModifier;
    case Qt::Key_Shift:
        return Qt::ShiftModifier;
    case Qt::Key_Alt:
    case Qt::Key_AltGr:
        return Qt::AltModifier;
    case Qt::Key_Meta:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
        return Qt::MetaModifier;
    default:
        break;
    }

    return Qt::NoModifier;
}

int
EditModeHoldTracker::defaultHoldDelayMs()
{
    return 80;
}

EditModeHoldTracker::EditModeHoldTracker(QObject* parent)
    : QObject(parent)
    , _holdDelayMs(defaultHoldDelayMs())
    , _state(eStateIdle)
    , _origin()
    , _pointer()
    , _key(0)
    , _modifiers(Qt::NoModifier)
    , _downKey(0)
    , _downModifiers(Qt::NoModifier)
    , _timer()
{
    _timer.setSingleShot(true);
    QObject::connect(&_timer, &QTimer::timeout, this, [this]() {
        onTimeout();
    });
    if (QCoreApplication* app = QCoreApplication::instance()) {
        app->installEventFilter(this);
    }
}

EditModeHoldTracker::~EditModeHoldTracker()
{
    if (QCoreApplication* app = QCoreApplication::instance()) {
        app->removeEventFilter(this);
    }
}

void
EditModeHoldTracker::setHoldDelay(int ms)
{
    _holdDelayMs = (ms < 0) ? 0 : ms;
}

void
EditModeHoldTracker::begin(const QList<QKeySequence>& bindings,
                           const QPoint& origin)
{
    if (_state != eStateIdle) {
        return;
    }

    bool matched = false;

    if (_downKey != 0) {
        for (QList<QKeySequence>::const_iterator it = bindings.begin(); it != bindings.end(); ++it) {
            if (it->count() != 1) {
                continue;
            }

            const QKeyCombination combination = (*it)[0];

            if ((int(combination.key()) == _downKey) && ((combination.keyboardModifiers() & kShortcutModifiers) == _downModifiers)) {
                matched = true;
                break;
            }
        }
    }
    if (!matched) {
        Q_EMIT tapped(origin);

        return;
    }
    _key = _downKey;
    _modifiers = _downModifiers;
    _origin = origin;
    _pointer = origin;
    _state = eStatePending;
    _timer.start(_holdDelayMs);
}

void
EditModeHoldTracker::stop()
{
    _state = eStateIdle;
    _timer.stop();
}

void
EditModeHoldTracker::cancel()
{
    if (_state == eStateIdle) {
        return;
    }
    stop();
    Q_EMIT cancelled();
}

void
EditModeHoldTracker::becomeHeld()
{
    if (_state != eStatePending) {
        return;
    }
    _timer.stop();
    _state = eStateHeld;
    Q_EMIT held(_origin, _pointer);
}

void
EditModeHoldTracker::onTimeout()
{
    if (QApplication::activeModalWidget()) {
        cancel();

        return;
    }
    becomeHeld();
}

bool
EditModeHoldTracker::handleEvent(QObject* watched,
                                 QEvent* event)
{
    if (!event) {
        return false;
    }

    switch (event->type()) {
    case QEvent::ShortcutOverride: {
        QKeyEvent* e = static_cast<QKeyEvent*>(event);

        if (!e->isAutoRepeat()) {
            _downKey = e->key();
            _downModifiers = e->modifiers() & kShortcutModifiers;
        }
        break;
    }
    case QEvent::KeyPress: {
        QKeyEvent* e = static_cast<QKeyEvent*>(event);

        if (e->isAutoRepeat()) {
            return (_state != eStateIdle) && (e->key() == _key);
        }
        _downKey = e->key();
        _downModifiers = e->modifiers() & kShortcutModifiers;
        break;
    }
    case QEvent::KeyRelease: {
        QKeyEvent* e = static_cast<QKeyEvent*>(event);
        const int key = e->key();

        if (e->isAutoRepeat()) {
            return (_state != eStateIdle) && (key == _key);
        }
        if ((key == _downKey) || (editModeModifierOfKey(key) & _downModifiers)) {
            _downKey = 0;
            _downModifiers = Qt::NoModifier;
        }
        if ((_state == eStateIdle) || !((key == _key) || (editModeModifierOfKey(key) & _modifiers))) {
            break;
        }

        const bool wasHeld = (_state == eStateHeld);

        stop();
        if (wasHeld) {
            Q_EMIT released(_origin);
        } else {
            Q_EMIT tapped(_origin);
        }
        break;
    }
    case QEvent::MouseMove: {
        if (_state != eStatePending) {
            break;
        }

        _pointer = editModeEventGlobalPosition(watched, static_cast<QMouseEvent*>(event)).toPoint();

        const QPoint delta = _pointer - _origin;
        const double distance = std::sqrt(double(delta.x()) * delta.x() + double(delta.y()) * delta.y());

        if (distance > 2.0 * QApplication::startDragDistance()) {
            becomeHeld();
        }
        break;
    }
    case QEvent::ApplicationDeactivate:
        cancel();
        break;
    case QEvent::ApplicationStateChange:
        if (static_cast<QApplicationStateChangeEvent*>(event)->applicationState() != Qt::ApplicationActive) {
            cancel();
        }
        break;
    case QEvent::WindowBlocked:
    case QEvent::WindowActivate:
        if ((_state != eStateIdle) && QApplication::activeModalWidget()) {
            cancel();
        }
        break;
    default:
        break;
    }

    return false;
} // EditModeHoldTracker::handleEvent

bool
EditModeHoldTracker::eventFilter(QObject* watched,
                                 QEvent* event)
{
    if (handleEvent(watched, event)) {
        return true;
    }

    return QObject::eventFilter(watched, event);
}

NATRON_NAMESPACE_EXIT
