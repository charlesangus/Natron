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

#include "Engine/AppManager.h"

NATRON_NAMESPACE_ENTER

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
    const QDateTime now = QDateTime::currentDateTime();
    quint64 id = 0;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_entries.empty()) {
            Notification& newest = _entries.back();
            if ((newest.severity == severity) && (newest.title == title) && (newest.message == message)) {
                ++newest.count;
                newest.read = false;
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
            _entries.push_back(n);
            while (_entries.size() > (size_t)kMaxEntries) {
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

void
NotificationCenter::clear()
{
    bool modified = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        modified = !_entries.empty();
        _entries.clear();
    }
    if (modified) {
        Q_EMIT changed();
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_NotificationCenter.cpp"
