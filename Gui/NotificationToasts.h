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

#ifndef Gui_NotificationToasts_h
#define Gui_NotificationToasts_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <deque>
#include <map>

#include <QColor>
#include <QDateTime>
#include <QFrame>
#include <QObject>
#include <QPointer>
#include <QtGlobal>

#include "Engine/EngineFwd.h"
#include "Engine/NotificationCenter.h"
#include "Gui/GuiFwd.h"

class QEnterEvent;
class QGraphicsOpacityEffect;
class QLabel;
class QPropertyAnimation;
class QStatusBar;
class QTimer;
class QVariantAnimation;

NATRON_NAMESPACE_ENTER

class NotificationMessageLabel;
class NotificationShadow;

QColor notificationSeverityColor(NotificationSeverityEnum severity);

const char* notificationSeverityIconPath(NotificationSeverityEnum severity);

/**
 * @brief A rounded frame floating over a main window, with a soft shadow. It is a plain child of the
 * window, so it never activates or takes the keyboard focus, and it keeps the mouse events it gets
 * from reaching the window beneath. The shadow is a separate widget that lets the mouse through:
 * the pixels around the frame still belong to whatever is under them.
 **/
class NotificationFloat
    : public QFrame {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit NotificationFloat(QWidget* window);

    virtual ~NotificationFloat() OVERRIDE;

    /**
     * @brief Shows the frame at geometry. When animate is set it slides there, fading in if it was hidden.
     **/
    void placeAt(const QRect& geometry, bool animate);

    // Fades out, then deletes itself.
    void dismiss();

    // Hides at once and deletes itself from the event loop, so it is safe while it handles an event.
    void discard();

    QWidget* getShadow() const;

Q_SIGNALS:

    void scrolled(int angleDelta);

protected:
    virtual void contextMenuEvent(QContextMenuEvent* e) OVERRIDE;
    virtual void hideEvent(QHideEvent* e) OVERRIDE;
    virtual void mouseDoubleClickEvent(QMouseEvent* e) OVERRIDE;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE;
    virtual void moveEvent(QMoveEvent* e) OVERRIDE;
    virtual void resizeEvent(QResizeEvent* e) OVERRIDE;
    virtual void showEvent(QShowEvent* e) OVERRIDE;
    virtual void wheelEvent(QWheelEvent* e) OVERRIDE;

private:
    void setFade(double opacity);

    void fadeTo(double opacity);

    void onFadeFinished();

    void syncShadow();

    QPointer<NotificationShadow> _shadow;
    QGraphicsOpacityEffect* _effect;
    QVariantAnimation* _fade;
    QPropertyAnimation* _slide;
    double _opacity;
    bool _leaving;
};

/**
 * @brief One notification: severity icon, title, message, age, repeat count, close button and its
 * action buttons.
 **/
class NotificationToastCard
    : public NotificationFloat {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    NotificationToastCard(const Notification& entry, QWidget* window);

    virtual ~NotificationToastCard() OVERRIDE;

    void setOccurrences(int count, const QDateTime& time);

    void refreshTime();

    /**
     * @brief Emits expired() after timeoutMs without the mouse over the card, counting from now or
     * from when the mouse leaves. 0 keeps the card.
     **/
    void setTimeout(int timeoutMs);

    /**
     * @brief Lays the card out for width and returns the height it needs. An expanded message takes as
     * many lines as fit in maxHeight, a collapsed one a few lines whatever maxHeight is.
     **/
    int fit(int width, int maxHeight);

Q_SIGNALS:

    void expired();

    void expansionChanged();

protected:
    virtual void enterEvent(QEnterEvent* e) OVERRIDE;
    virtual void leaveEvent(QEvent* e) OVERRIDE;
    virtual void paintEvent(QPaintEvent* e) OVERRIDE;

private:
    int layoutHeight(int width) const;

    NotificationSeverityEnum _severity;
    QLabel* _icon;
    QLabel* _countLabel;
    QLabel* _timeLabel;
    NotificationMessageLabel* _message;
    QWidget* _bottomRow;
    QWidget* _moreButton;
    QTimer* _expiry;
    int _timeoutMs;
    QDateTime _time;
    bool _hasActions;
    bool _expanded;
    bool _hovered;
};

/**
 * @brief Shows the application's notifications as cards over the bottom right corner of a main window.
 *
 * New notifications appear by themselves as toasts, at most kMaxToasts at once; info and warning
 * toasts leave after a while but stay unread in the history. showHistory() shows the whole history in
 * the same place, newest at the bottom, scrolled with the mouse wheel.
 *
 * The cards are direct children of the window rather than of a container, so the window stays visible
 * and clickable between them.
 *
 * The toast durations can be overridden, in milliseconds, by the dynamic properties
 * "notificationInfoTimeoutMs" and "notificationWarningTimeoutMs" of the anchor widget.
 **/
class NotificationToasts
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static const int kMaxToasts = 4;

    NotificationToasts(Gui* gui, QWidget* anchor);

    virtual ~NotificationToasts() OVERRIDE;

    bool isHistoryShown() const;

    // Marks every notification read.
    void showHistory();

    void hideHistory();

    virtual bool eventFilter(QObject* watched, QEvent* event) OVERRIDE FINAL;

private:
    bool isGuiClosing() const;

    void scheduleRefresh();

    // As scheduleRefresh(), with the cards jumping to their places instead of sliding.
    void scheduleInstantRefresh();

    void refresh();

    void updateToasts(const std::deque<Notification>& entries);

    void addToast(const Notification& entry);

    void arrange(const std::deque<Notification>& entries, bool animate);

    void arrangeHistoryBar(int right, int* bottom, bool empty, bool animate);

    NotificationToastCard* cardFor(const Notification& entry);

    void trimLeaving(int shown);

    void keepOnTop();

    void discardAll();

    int timeoutFor(NotificationSeverityEnum severity) const;

    int historyBottomIndex(const std::deque<Notification>& entries) const;

    void onScrolled(int angleDelta);

    void onAgeTimeout();

    Gui* _gui;
    QWidget* _anchor;
    QStatusBar* _statusBar;
    QTimer* _refreshTimer;
    QTimer* _ageTimer;
    std::map<quint64, int> _seenCounts;
    std::map<quint64, NotificationSeverityEnum> _toasts;
    std::map<quint64, QPointer<NotificationToastCard>> _cards;
    std::deque<QPointer<NotificationFloat>> _leaving;
    QPointer<NotificationFloat> _historyBar;
    QPointer<NotificationFloat> _emptyCard;
    bool _historyShown;
    bool _oldestShown;
    // The notification at the bottom of the scrolled history, 0 to follow the newest.
    quint64 _historyBottomId;
    int _scrollRemainder;
    bool _instant;
    bool _arranging;
    bool _stackChanged;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_NotificationToasts_h
