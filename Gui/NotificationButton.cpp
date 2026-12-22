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

#include "NotificationButton.h"

#include <QColor>
#include <QIcon>
#include <QTimer>

#include "Engine/AppManager.h"
#include "Engine/NotificationCenter.h"

#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // appPTR
#include "Gui/GuiDefines.h"
#include "Gui/NotificationToasts.h"
#include "Gui/ThemedIcon.h"

NATRON_NAMESPACE_ENTER

namespace {

// The button is refreshed at most this often, so a burst of posts from a render or load thread does
// not flood the event loop with redraws.
const int kRefreshIntervalMs = 100;

const char* const kButtonIconPath = NATRON_ICONS_PATH "lucide/bell.svg";

QString
severityName(NotificationSeverityEnum severity)
{
    switch (severity) {
    case eNotificationSeverityInfo:
        break;
    case eNotificationSeverityWarning:
        return NotificationButton::tr("warning");
    case eNotificationSeverityError:
        return NotificationButton::tr("error");
    }

    return NotificationButton::tr("information");
}

} // anon namespace

NotificationButton::NotificationButton(Gui* gui,
                                       QWidget* parent)
    : QToolButton(parent)
    , _gui(gui)
    , _toasts(0)
    , _refreshTimer(0)
{
    setObjectName(QString::fromUtf8("notificationButton"));
    setAutoRaise(true);
    setFocusPolicy(Qt::NoFocus);
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    const int logicalSize = TO_DPIX(NATRON_SMALL_BUTTON_ICON_SIZE);
    setIconSize(QSize(logicalSize, logicalSize));

    _refreshTimer = new QTimer(this);
    _refreshTimer->setSingleShot(true);
    _refreshTimer->setInterval(kRefreshIntervalMs);
    QObject::connect(_refreshTimer, &QTimer::timeout, this, &NotificationButton::refresh);

    QObject::connect(this, &QToolButton::clicked, this, &NotificationButton::toggleHistory);

    NotificationCenter* center = &appPTR->getNotificationCenter();
    QObject::connect(center, &NotificationCenter::changed, this, &NotificationButton::onCenterChanged, Qt::QueuedConnection);

    _toasts = new NotificationToasts(_gui, this);

    ThemedIcon::connectThemeChanged(this, [this]() {
        refresh();
    });

    refresh();
}

NotificationButton::~NotificationButton()
{
}

bool
NotificationButton::isGuiClosing() const
{
    if (!_gui) {
        return true;
    }
    GuiAppInstancePtr app = _gui->getApp();

    return !app || app->isClosing();
}

void
NotificationButton::onCenterChanged()
{
    if (!_refreshTimer->isActive()) {
        _refreshTimer->start();
    }
}

void
NotificationButton::refresh()
{
    _refreshTimer->stop();
    if (isGuiClosing()) {
        return;
    }

    const NotificationCenter& center = appPTR->getNotificationCenter();
    const int unread = center.unreadCount();
    NotificationSeverityEnum highest = eNotificationSeverityInfo;
    const bool hasUnread = center.highestUnreadSeverity(&highest) && unread > 0;
    const QString iconPath = QString::fromUtf8(kButtonIconPath);

    if (hasUnread) {
        const QColor color = notificationSeverityColor(highest);
        setIcon(QIcon(ThemedIcon::cachedPixmap(iconPath, iconSize().width(), color, devicePixelRatioF())));
        setText(QString::number(unread));
        setStyleSheet(QString::fromUtf8("QToolButton#notificationButton { color: %1; }").arg(color.name()));
        setToolTip(tr("%1 unread notification(s), the most severe is %2. Click to show or hide the history.")
                       .arg(unread)
                       .arg(severityName(highest)));
    } else {
        setIcon(ThemedIcon::icon(iconPath, iconSize().width()));
        setText(QString());
        setStyleSheet(QString());
        setToolTip(tr("No unread notifications. Click to show or hide the history."));
    }
}

void
NotificationButton::toggleHistory()
{
    if (isGuiClosing()) {
        return;
    }
    if (_toasts->isHistoryShown()) {
        _toasts->hideHistory();
    } else {
        _toasts->showHistory();
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_NotificationButton.cpp"
