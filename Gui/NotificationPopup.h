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

#ifndef Gui_NotificationPopup_h
#define Gui_NotificationPopup_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>

#include <QDateTime>
#include <QFrame>
#include <QPointer>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"

class QLabel;
class QScrollArea;
class QTimer;
class QVBoxLayout;
class QWidget;

NATRON_NAMESPACE_ENTER

struct Notification;

/**
 * @brief The notification history as a scrolling list of cards, newest first, in a tool window
 * anchored above the status bar button that opens it. Each card can be dismissed on its own and
 * shows a button per action its notification carries. It is never modal and never takes the keyboard focus, so whatever the user
 * is typing into keeps it. While it is shown, notifications are added live and count as read.
 **/
class NotificationPopup
    : public QFrame {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static const int kMaxWidth = 640;
    static const int kMaxHeight = 420;

    NotificationPopup(Gui* gui, QWidget* parent);

    virtual ~NotificationPopup() OVERRIDE;

    /**
     * @brief Shows the history above anchor, right edges aligned and kept on anchor's screen,
     * and marks every notification read.
     **/
    void showAbove(QWidget* anchor);

public Q_SLOTS:

    void rebuild();

private Q_SLOTS:

    void onCenterChanged();

    void onMarkAllReadClicked();

    void onClearClicked();

    void onShowErrorLogClicked();

private:
    struct Card {
        QWidget* widget;
        QLabel* countLabel;
        QLabel* timeLabel;
        int count;
        QDateTime time;
    };

    Card createCard(const Notification& entry);

    void fitAndAnchor();

    Gui* _gui;
    QPointer<QWidget> _anchor;
    QScrollArea* _scroll;
    QWidget* _content;
    QVBoxLayout* _contentLayout;
    std::map<quint64, Card> _cards;
    QWidget* _buttonRow;
    QLabel* _emptyLabel;
    QTimer* _rebuildTimer;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_NotificationPopup_h
