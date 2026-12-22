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

#ifndef Gui_MessagesPanel_h
#define Gui_MessagesPanel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include <QWidget>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"
#include "Gui/PanelWidget.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Lists every notification of the session, newest first: severity icon, time, title, message
 * and repeat count. Unlike the bell's history it keeps the notifications dismissed there; only its own
 * Clear button drops them. The rows follow the application's NotificationCenter as notifications are
 * posted from any thread, and are narrowed by a severity filter and a text filter.
 *
 * Scripts find its widgets by object name: messagesPanel, messagesSeverityFilter (All, Warnings and
 * Errors, Errors), messagesTextFilter, messagesStatus, messagesClear, messagesShowErrorLog,
 * messagesList (whose layout holds the rows in display order), messagesEmpty, and one messagesRow per
 * notification with the labels messagesRowTitle, messagesRowTime, messagesRowCount and
 * messagesRowMessage. A row carries the notificationId and severity ("info", "warning" or "error")
 * properties; the panel mirrors the rows it shows and holds into natronMessagesShown and
 * natronMessagesTotal.
 **/
class MessagesPanel
    : public QWidget,
      public PanelWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit MessagesPanel(Gui* gui);

    ~MessagesPanel() override;

protected:
    void enterEvent(QEnterEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void showEvent(QShowEvent* e) override;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_MessagesPanel_h
