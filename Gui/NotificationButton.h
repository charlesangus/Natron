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

#ifndef Gui_NotificationButton_h
#define Gui_NotificationButton_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QPointer>
#include <QToolButton>
#include <QtGlobal>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"

class QTimer;

NATRON_NAMESPACE_ENTER

class NotificationPopup;

/**
 * @brief The status bar button of a main window that shows how many notifications are unread,
 * tinted by the most severe of them, and opens the notification history. Every window has one;
 * they all follow the application's single NotificationCenter, so reading in one window clears
 * the count in all of them.
 **/
class NotificationButton
    : public QToolButton {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    NotificationButton(Gui* gui, QWidget* parent);

    virtual ~NotificationButton() OVERRIDE;

    NotificationPopup* getPopup() const;

public Q_SLOTS:

    void refresh();

    void togglePopup();

private Q_SLOTS:

    void onCenterChanged();

    void onCenterPosted(quint64 id);

    void showNewestInStatusBar();

private:
    bool isGuiClosing() const;

    Gui* _gui;
    QPointer<NotificationPopup> _popup;
    QTimer* _refreshTimer;
    QTimer* _postedTimer;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_NotificationButton_h
