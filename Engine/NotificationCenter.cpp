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

#include "NotificationCenter.h"

#include <exception>
#include <utility>

#include <QMetaObject>
#include <QThread>

#include "Engine/AppManager.h"

NATRON_NAMESPACE_ENTER

namespace {

bool
sameActionLabels(const std::vector<NotificationAction>& a,
                 const std::vector<NotificationAction>& b)
{
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].label != b[i].label) {
            return false;
        }
    }

    return true;
}

} // anon namespace

NotificationCenter::NotificationCenter(QObject* parent)
    : QObject(parent)
    , _mutex()
    , _entries()
    , _nextId(1)
{
}

NotificationCenter::~NotificationCenter()
{
}

quint64
NotificationCenter::post(NotificationSeverityEnum severity,
                         const QString& title,
                         const QString& message,
                         bool isHtml,
                         bool writeToErrorLog)
{
    return post(severity, title, message, std::vector<NotificationAction>(), isHtml, writeToErrorLog);
}

quint64
NotificationCenter::post(NotificationSeverityEnum severity,
                         const QString& title,
                         const QString& message,
                         const std::vector<NotificationAction>& actions,
                         bool isHtml,
                         bool writeToErrorLog)
{
    const QDateTime now = QDateTime::currentDateTime();
    quint64 id = 0;
    // Dropped entries are destroyed after the lock is released: an action's callback may hold a Python
    // object whose release takes the GIL, which a Python thread posting right now holds while it waits for the lock.
    std::vector<Notification> dropped;
    std::vector<NotificationAction> replacedActions;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_entries.empty()) {
            Notification& newest = _entries.back();
            if ((newest.severity == severity) && (newest.title == title) && (newest.message == message) && sameActionLabels(newest.actions, actions)) {
                // Callbacks cannot be compared, so the newest post's are kept: the merged card must not run
                // state captured by an earlier post. The replaced ones are released after the lock, like dropped.
                replacedActions.swap(newest.actions);
                newest.actions = actions;
                ++newest.count;
                newest.read = false;
                newest.dismissed = false;
                newest.time = now;
                id = newest.id;
            }
        }
        if (id == 0) {
            Notification n;
            n.id = _nextId++;
            n.severity = severity;
            n.title = title;
            n.message = message;
            n.isHtml = isHtml;
            n.time = now;
            n.actions = actions;
            _entries.push_back(n);
            while (_entries.size() > (size_t)kMaxEntries) {
                dropped.push_back(std::move(_entries.front()));
                _entries.pop_front();
            }
            id = n.id;
        }
    }

    if (writeToErrorLog && appPTR) {
        appPTR->writeToErrorLog_mt_safe(title, now, message, isHtml);
    }

    Q_EMIT posted(id);
    Q_EMIT changed();

    return id;
}

std::deque<Notification>
NotificationCenter::entries() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _entries;
}

std::deque<Notification>
NotificationCenter::undismissedEntries() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::deque<Notification> ret;
    for (const Notification& e : _entries) {
        if (!e.dismissed) {
            ret.push_back(e);
        }
    }

    return ret;
}

int
NotificationCenter::unreadCount() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    int n = 0;
    for (const Notification& e : _entries) {
        if (!e.read) {
            ++n;
        }
    }

    return n;
}

bool
NotificationCenter::highestUnreadSeverity(NotificationSeverityEnum* severity) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    bool found = false;
    NotificationSeverityEnum highest = eNotificationSeverityInfo;
    for (const Notification& e : _entries) {
        if (!e.read && (!found || e.severity > highest)) {
            highest = e.severity;
            found = true;
        }
    }
    if (found) {
        *severity = highest;
    }

    return found;
}

void
NotificationCenter::markAllRead()
{
    bool modified = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        for (Notification& e : _entries) {
            if (!e.read) {
                e.read = true;
                modified = true;
            }
        }
    }
    if (modified) {
        Q_EMIT changed();
    }
}

bool
NotificationCenter::dismiss(quint64 id)
{
    bool found = false;
    bool modified = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        for (Notification& e : _entries) {
            if (e.id == id) {
                found = true;
                modified = !e.read || !e.dismissed;
                e.read = true;
                e.dismissed = true;
                break;
            }
        }
    }
    if (modified) {
        Q_EMIT changed();
    }

    return found;
}

void
NotificationCenter::dismissAll()
{
    bool modified = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        for (Notification& e : _entries) {
            if (!e.read || !e.dismissed) {
                e.read = true;
                e.dismissed = true;
                modified = true;
            }
        }
    }
    if (modified) {
        Q_EMIT changed();
    }
}

bool
NotificationCenter::runAction(quint64 id,
                              int index)
{
    NotificationAction action;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        bool found = false;
        for (const Notification& e : _entries) {
            if (e.id == id) {
                if ((index >= 0) && ((std::size_t)index < e.actions.size())) {
                    action = e.actions[(std::size_t)index];
                    found = true;
                }
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    if (!action.callback) {
        return true;
    }

    // The callback is copied out so that it runs without the lock: it may post, dismiss or clear.
    const std::function<void()> run = [action]() {
        try {
            action.callback();
        } catch (const std::exception& e) {
            Notifications::error(NotificationCenter::tr("Notification action").toStdString(),
                                 NotificationCenter::tr("\"%1\" failed: %2").arg(action.label, QString::fromUtf8(e.what())).toStdString());
        } catch (...) {
            Notifications::error(NotificationCenter::tr("Notification action").toStdString(),
                                 NotificationCenter::tr("\"%1\" failed.").arg(action.label).toStdString());
        }
    };
    if (QThread::currentThread() == thread()) {
        run();
    } else {
        QMetaObject::invokeMethod(this, [run]() { run(); }, Qt::QueuedConnection);
    }

    return true;
}

void
NotificationCenter::clear()
{
    bool modified = false;
    std::deque<Notification> dropped;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        modified = !_entries.empty();
        dropped.swap(_entries);
    }
    if (modified) {
        Q_EMIT changed();
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_NotificationCenter.cpp"
