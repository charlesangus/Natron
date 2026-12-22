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

#ifndef NOTIFICATIONCENTER_H
#define NOTIFICATIONCENTER_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <deque>
#include <functional>
#include <mutex>
#include <vector>

#include <QDateTime>
#include <QObject>
#include <QString>
#include <QtGlobal>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

enum NotificationSeverityEnum {
    eNotificationSeverityInfo,
    eNotificationSeverityWarning,
    eNotificationSeverityError
};

/**
 * @brief A follow-up the user can start from a notification, shown as a button labelled label.
 * The callback always runs on the main thread.
 **/
struct NotificationAction {
    QString label;
    std::function<void()> callback;
};

struct Notification {
    quint64 id;
    NotificationSeverityEnum severity;
    QString title;
    QString message;
    bool isHtml;
    QDateTime time;
    int count;
    bool read;
    // Out of the bell's history and the toasts, but still listed by the Messages panel.
    bool dismissed;
    std::vector<NotificationAction> actions;

    Notification()
        : id(0)
        , severity(eNotificationSeverityInfo)
        , title()
        , message()
        , isHtml(false)
        , time()
        , count(1)
        , read(false)
        , dismissed(false)
        , actions()
    {
    }
};

/**
 * @brief Session-wide history of messages shown without blocking. Every method is safe from any thread and
 * none of them waits on an event loop or touches a widget.
 **/
class NotificationCenter
    : public QObject {
    Q_OBJECT

public:
    static const int kMaxEntries = 500;

    explicit NotificationCenter(QObject* parent = nullptr);

    virtual ~NotificationCenter();

    /**
     * @brief Appends a notification, or merges it into the newest one when severity, title and message are all
     * equal (count is incremented and the entry becomes unread and undismissed again, keeping the actions it was
     * first posted with). The oldest entry is dropped past kMaxEntries.
     * When writeToErrorLog is set the message is also written to the error log with the title as context.
     * @returns the id of the entry holding the notification.
     **/
    quint64 post(NotificationSeverityEnum severity,
                 const QString& title,
                 const QString& message,
                 bool isHtml = false,
                 bool writeToErrorLog = true);

    quint64 post(NotificationSeverityEnum severity,
                 const QString& title,
                 const QString& message,
                 const std::vector<NotificationAction>& actions,
                 bool isHtml = false,
                 bool writeToErrorLog = true);

    /**
     * @brief Marks one notification read and dismissed: it leaves the bell's history but stays in entries().
     * @returns false when no entry has that id.
     **/
    bool dismiss(quint64 id);

    // dismiss() for every entry.
    void dismissAll();

    /**
     * @brief Drops one notification altogether.
     * @returns false when no entry has that id.
     **/
    bool remove(quint64 id);

    /**
     * @brief Runs the callback of the action at index of the notification id: at once on the main thread, else
     * queued to it. An exception thrown by the callback is reported as an error notification.
     * @returns false when there is no such notification or action.
     **/
    bool runAction(quint64 id, int index);

    // Oldest first, dismissed ones included.
    std::deque<Notification> entries() const;

    // Oldest first, without the dismissed ones.
    std::deque<Notification> undismissedEntries() const;

    int unreadCount() const;

    /**
     * @brief Highest severity among the unread entries.
     * @returns false, leaving *severity untouched, when nothing is unread.
     **/
    bool highestUnreadSeverity(NotificationSeverityEnum* severity) const;

    void markAllRead();

    // Drops every entry, dismissed or not.
    void clear();

Q_SIGNALS:

    void posted(quint64 id);

    void changed();

private:
    mutable std::mutex _mutex;
    std::deque<Notification> _entries;
    quint64 _nextId;
};

NATRON_NAMESPACE_EXIT

#endif // NOTIFICATIONCENTER_H
