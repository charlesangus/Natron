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

#include <deque>

#include <QColor>
#include <QIcon>
#include <QStatusBar>
#include <QStringList>
#include <QTextDocumentFragment>
#include <QTimer>

#include "Engine/AppManager.h"
#include "Engine/NotificationCenter.h"

#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h" // appPTR
#include "Gui/GuiDefines.h"
#include "Gui/NotificationPopup.h"
#include "Gui/ThemedIcon.h"

NATRON_NAMESPACE_ENTER

namespace {

const int kStatusMessageTimeoutMs = 8000;

// The button and the status bar text are refreshed at most this often, so a burst of posts from a
// render or load thread does not flood the event loop with redraws.
const int kRefreshIntervalMs = 100;

const char* const kButtonIconPath = NATRON_ICONS_PATH "lucide/info.svg";

QColor
severityColor(NotificationSeverityEnum severity)
{
    switch (severity) {
    case eNotificationSeverityInfo:
        break;
    case eNotificationSeverityWarning:
        return QColor(245, 165, 20);
    case eNotificationSeverityError:
        return QColor(230, 60, 50);
    }

    return ThemedIcon::themeSelectionColor();
}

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

QString
firstLine(const Notification& entry)
{
    const QString plain = entry.isHtml ? QTextDocumentFragment::fromHtml(entry.message).toPlainText() : entry.message;
    const QStringList lines = plain.split(QLatin1Char('\n'));

    for (const QString& line : lines) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty()) {
            return trimmed;
        }
    }

    return QString();
}

} // anon namespace

NotificationButton::NotificationButton(Gui* gui,
                                       QWidget* parent)
    : QToolButton(parent)
    , _gui(gui)
    , _popup()
    , _refreshTimer(0)
    , _postedTimer(0)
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

    _postedTimer = new QTimer(this);
    _postedTimer->setSingleShot(true);
    _postedTimer->setInterval(kRefreshIntervalMs);
    QObject::connect(_postedTimer, &QTimer::timeout, this, &NotificationButton::showNewestInStatusBar);

    QObject::connect(this, &QToolButton::clicked, this, &NotificationButton::togglePopup);

    NotificationCenter* center = &appPTR->getNotificationCenter();
    QObject::connect(center, &NotificationCenter::changed, this, &NotificationButton::onCenterChanged, Qt::QueuedConnection);
    QObject::connect(center, &NotificationCenter::posted, this, &NotificationButton::onCenterPosted, Qt::QueuedConnection);

    ThemedIcon::connectThemeChanged(this, [this]() {
        refresh();
    });

    refresh();
}

NotificationButton::~NotificationButton()
{
}

NotificationPopup*
NotificationButton::getPopup() const
{
    return _popup.data();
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
NotificationButton::onCenterPosted(quint64 /*id*/)
{
    if (!_postedTimer->isActive()) {
        _postedTimer->start();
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
        const QColor color = severityColor(highest);
        setIcon(QIcon(ThemedIcon::cachedPixmap(iconPath, iconSize().width(), color, devicePixelRatioF())));
        setText(QString::number(unread));
        setStyleSheet(QString::fromUtf8("QToolButton#notificationButton { color: %1; }").arg(color.name()));
        setToolTip(tr("%1 unread notification(s), the most severe is %2. Click to show the history.")
                       .arg(unread)
                       .arg(severityName(highest)));
    } else {
        setIcon(ThemedIcon::icon(iconPath, iconSize().width()));
        setText(QString());
        setStyleSheet(QString());
        setToolTip(tr("No unread notifications. Click to show the history."));
    }
}

void
NotificationButton::showNewestInStatusBar()
{
    if (isGuiClosing()) {
        return;
    }
    const std::deque<Notification> entries = appPTR->getNotificationCenter().entries();
    if (entries.empty()) {
        return;
    }
    const Notification& newest = entries.back();
    const QString line = firstLine(newest);
    const QString text = line.isEmpty() ? newest.title : QString::fromUtf8("%1: %2").arg(newest.title, line);
    _gui->statusBar()->showMessage(text, kStatusMessageTimeoutMs);
}

void
NotificationButton::togglePopup()
{
    if (isGuiClosing()) {
        return;
    }
    if (_popup && _popup->isVisible()) {
        _popup->hide();

        return;
    }
    if (!_popup) {
        _popup = new NotificationPopup(_gui, _gui);
    }
    _popup->showAbove(this);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_NotificationButton.cpp"
