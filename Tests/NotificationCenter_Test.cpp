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

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <list>
#include <stdexcept>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QEventLoop>
#include <QString>
#include <QStringList>

#include "BaseTest.h"

#include "Engine/AppManager.h"
#include "Engine/NotificationCenter.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
int
errorLogEntriesWith(const QString& text)
{
    std::list<LogEntry> entries;
    appPTR->getErrorLog_mt_safe(&entries);
    int count = 0;
    for (const LogEntry& entry : entries) {
        if (entry.message.contains(text)) {
            ++count;
        }
    }

    return count;
}
} // namespace

class NotificationCenterTest
    : public BaseTest {
};

TEST_F(NotificationCenterTest, ConcurrentPostsStayBounded)
{
    NotificationCenter center;
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&center, t]() {
            for (int i = 0; i < 1000; ++i) {
                center.post(eNotificationSeverityInfo, QString::fromUtf8("t"), QString::fromUtf8("m%1_%2").arg(t).arg(i), false, false);
            }
        });
    }
    for (std::thread& th : threads) {
        th.join();
    }
    EXPECT_LE(center.entries().size(), (size_t)NotificationCenter::kMaxEntries);
    EXPECT_EQ(center.entries().size(), (size_t)NotificationCenter::kMaxEntries);
}

TEST_F(NotificationCenterTest, IdenticalConsecutivePostsMerge)
{
    NotificationCenter center;
    const QString title = QString::fromUtf8("title");
    const QString message = QString::fromUtf8("same");
    for (int i = 0; i < 3; ++i) {
        center.post(eNotificationSeverityWarning, title, message, false, false);
    }
    ASSERT_EQ(center.entries().size(), (size_t)1);
    EXPECT_EQ(center.entries().back().count, 3);

    center.post(eNotificationSeverityError, title, message, false, false);
    center.post(eNotificationSeverityWarning, title, message, false, false);
    EXPECT_EQ(center.entries().size(), (size_t)3);
    EXPECT_EQ(center.entries().back().count, 1);
}

TEST_F(NotificationCenterTest, MergeMakesTheEntryUnreadAgain)
{
    NotificationCenter center;
    center.post(eNotificationSeverityInfo, QString::fromUtf8("a"), QString::fromUtf8("b"), false, false);
    center.markAllRead();
    EXPECT_EQ(center.unreadCount(), 0);
    center.post(eNotificationSeverityInfo, QString::fromUtf8("a"), QString::fromUtf8("b"), false, false);
    EXPECT_EQ(center.entries().size(), (size_t)1);
    EXPECT_EQ(center.unreadCount(), 1);
}

TEST_F(NotificationCenterTest, MarkAllReadZeroesTheUnreadCount)
{
    NotificationCenter center;
    center.post(eNotificationSeverityInfo, QString::fromUtf8("a"), QString::fromUtf8("1"), false, false);
    center.post(eNotificationSeverityError, QString::fromUtf8("a"), QString::fromUtf8("2"), false, false);
    EXPECT_EQ(center.unreadCount(), 2);
    center.markAllRead();
    EXPECT_EQ(center.unreadCount(), 0);
    EXPECT_EQ(center.entries().size(), (size_t)2);
    center.clear();
    EXPECT_EQ(center.entries().size(), (size_t)0);
}

TEST_F(NotificationCenterTest, HighestUnreadSeverityFollowsPosts)
{
    NotificationCenter center;
    NotificationSeverityEnum severity = eNotificationSeverityInfo;
    EXPECT_FALSE(center.highestUnreadSeverity(&severity));

    center.post(eNotificationSeverityWarning, QString::fromUtf8("a"), QString::fromUtf8("1"), false, false);
    ASSERT_TRUE(center.highestUnreadSeverity(&severity));
    EXPECT_EQ(severity, eNotificationSeverityWarning);

    center.post(eNotificationSeverityInfo, QString::fromUtf8("a"), QString::fromUtf8("2"), false, false);
    ASSERT_TRUE(center.highestUnreadSeverity(&severity));
    EXPECT_EQ(severity, eNotificationSeverityWarning);

    center.post(eNotificationSeverityError, QString::fromUtf8("a"), QString::fromUtf8("3"), false, false);
    ASSERT_TRUE(center.highestUnreadSeverity(&severity));
    EXPECT_EQ(severity, eNotificationSeverityError);

    center.markAllRead();
    EXPECT_FALSE(center.highestUnreadSeverity(&severity));
}

TEST_F(NotificationCenterTest, ErrorLogIsWrittenOnlyWhenAsked)
{
    NotificationCenter center;
    const QString withLog = QString::fromUtf8("notification-center-logged");
    const QString withoutLog = QString::fromUtf8("notification-center-unlogged");
    center.post(eNotificationSeverityError, QString::fromUtf8("ctx"), withLog, false, true);
    center.post(eNotificationSeverityError, QString::fromUtf8("ctx"), withoutLog, false, false);
    EXPECT_EQ(errorLogEntriesWith(withLog), 1);
    EXPECT_EQ(errorLogEntriesWith(withoutLog), 0);
}

TEST_F(NotificationCenterTest, PostReturnsWithoutAnEventLoop)
{
    NotificationCenter center;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    center.post(eNotificationSeverityInfo, QString::fromUtf8("a"), QString::fromUtf8("fast"), false, false);
    const std::chrono::steady_clock::duration elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), 50);
}

TEST_F(NotificationCenterTest, NotificationsApiPostsToTheApplicationCenter)
{
    NotificationCenter& center = appPTR->getNotificationCenter();
    center.clear();
    Notifications::warning("api-title", "api-message", false, false);
    ASSERT_EQ(center.entries().size(), (size_t)1);
    EXPECT_EQ(center.entries().back().severity, eNotificationSeverityWarning);
    EXPECT_EQ(center.entries().back().title, QString::fromUtf8("api-title"));
    center.clear();
}

TEST_F(NotificationCenterTest, WorkerThreadErrorReturnsWithoutAnEventLoop)
{
    NotificationCenter& center = appPTR->getNotificationCenter();
    center.clear();
    const std::string message("render-thread-error");
    const int loggedBefore = errorLogEntriesWith(QString::fromStdString(message));
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    std::thread worker([&message]() {
        Notifications::error("Render", message);
    });
    worker.join();
    const std::chrono::steady_clock::duration elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), 100);
    ASSERT_EQ(center.entries().size(), (size_t)1);
    EXPECT_EQ(center.entries().back().severity, eNotificationSeverityError);
    EXPECT_EQ(center.entries().back().title, QString::fromUtf8("Render"));
    EXPECT_EQ(center.entries().back().message, QString::fromStdString(message));
    EXPECT_EQ(errorLogEntriesWith(QString::fromStdString(message)), loggedBefore + 1);
    center.clear();
}

namespace {
NotificationAction
makeAction(const char* label,
           const std::function<void()>& callback)
{
    NotificationAction action;
    action.label = QString::fromUtf8(label);
    action.callback = callback;

    return action;
}
} // namespace

TEST_F(NotificationCenterTest, ActionsAreKeptWithTheirLabels)
{
    NotificationCenter center;
    std::vector<NotificationAction> actions;
    actions.push_back(makeAction("First", []() { }));
    actions.push_back(makeAction("Second", []() { }));
    center.post(eNotificationSeverityWarning, QString::fromUtf8("a"), QString::fromUtf8("with"), actions, false, false);
    center.post(eNotificationSeverityInfo, QString::fromUtf8("a"), QString::fromUtf8("without"), false, false);
    const std::deque<Notification> entries = center.entries();
    ASSERT_EQ(entries.size(), (size_t)2);
    ASSERT_EQ(entries.front().actions.size(), (size_t)2);
    EXPECT_EQ(entries.front().actions[0].label, QString::fromUtf8("First"));
    EXPECT_EQ(entries.front().actions[1].label, QString::fromUtf8("Second"));
    EXPECT_TRUE(entries.back().actions.empty());
}

TEST_F(NotificationCenterTest, RunActionCallsTheRightCallbackOnTheMainThread)
{
    NotificationCenter center;
    int first = 0;
    int second = 0;
    std::vector<NotificationAction> actions;
    actions.push_back(makeAction("First", [&first]() { ++first; }));
    actions.push_back(makeAction("Second", [&second]() { ++second; }));
    const quint64 id = center.post(eNotificationSeverityInfo, QString::fromUtf8("a"), QString::fromUtf8("b"), actions, false, false);

    EXPECT_TRUE(center.runAction(id, 1));
    EXPECT_EQ(first, 0);
    EXPECT_EQ(second, 1);
    EXPECT_FALSE(center.runAction(id, 2));
    EXPECT_FALSE(center.runAction(id, -1));
    EXPECT_FALSE(center.runAction(id + 1, 0));
    EXPECT_EQ(first, 0);
    EXPECT_EQ(second, 1);
}

TEST_F(NotificationCenterTest, RunActionFromAWorkerThreadIsQueuedToTheMainThread)
{
    NotificationCenter center;
    std::atomic<int> runs(0);
    std::atomic<bool> ranOnWorker(false);
    std::thread::id mainThread = std::this_thread::get_id();
    std::vector<NotificationAction> actions;
    actions.push_back(makeAction("Run", [&runs, &ranOnWorker, mainThread]() {
        if (std::this_thread::get_id() != mainThread) {
            ranOnWorker = true;
        }
        ++runs;
    }));
    const quint64 id = center.post(eNotificationSeverityInfo, QString::fromUtf8("a"), QString::fromUtf8("b"), actions, false, false);

    bool accepted = false;
    std::thread worker([&center, &accepted, id]() {
        accepted = center.runAction(id, 0);
    });
    worker.join();
    EXPECT_TRUE(accepted);
    EXPECT_EQ(runs.load(), 0);
    for (int i = 0; i < 100 && runs.load() == 0; ++i) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    EXPECT_EQ(runs.load(), 1);
    EXPECT_FALSE(ranOnWorker.load());
}

TEST_F(NotificationCenterTest, MergedRepeatRunsTheNewestActions)
{
    NotificationCenter center;
    int first = 0;
    int second = 0;
    const QString title = QString::fromUtf8("a");
    const QString message = QString::fromUtf8("same");
    center.post(eNotificationSeverityInfo, title, message, std::vector<NotificationAction>(1, makeAction("Retry", [&first]() { ++first; })), false, false);
    const quint64 id = center.post(eNotificationSeverityInfo, title, message, std::vector<NotificationAction>(1, makeAction("Retry", [&second]() { ++second; })), false, false);
    const std::deque<Notification> entries = center.entries();
    ASSERT_EQ(entries.size(), (size_t)1);
    EXPECT_EQ(entries.back().count, 2);
    ASSERT_EQ(entries.back().actions.size(), (size_t)1);
    EXPECT_EQ(entries.back().actions[0].label, QString::fromUtf8("Retry"));
    EXPECT_TRUE(center.runAction(id, 0));
    EXPECT_EQ(first, 0);
    EXPECT_EQ(second, 1);
}

TEST_F(NotificationCenterTest, PostsWithDifferentActionsDoNotMerge)
{
    NotificationCenter center;
    const QString title = QString::fromUtf8("a");
    const QString message = QString::fromUtf8("same");
    center.post(eNotificationSeverityInfo, title, message, std::vector<NotificationAction>(1, makeAction("First", []() { })), false, false);
    center.post(eNotificationSeverityInfo, title, message, std::vector<NotificationAction>(1, makeAction("Second", []() { })), false, false);
    center.post(eNotificationSeverityInfo, title, message, false, false);
    const std::deque<Notification> entries = center.entries();
    ASSERT_EQ(entries.size(), (size_t)3);
    EXPECT_EQ(entries[0].actions[0].label, QString::fromUtf8("First"));
    EXPECT_EQ(entries[1].actions[0].label, QString::fromUtf8("Second"));
    EXPECT_TRUE(entries[2].actions.empty());
    for (const Notification& e : entries) {
        EXPECT_EQ(e.count, 1);
    }
}

TEST_F(NotificationCenterTest, DismissedNotificationsStayInTheEntries)
{
    NotificationCenter center;
    const quint64 a = center.post(eNotificationSeverityInfo, QString::fromUtf8("a"), QString::fromUtf8("1"), false, false);
    const quint64 b = center.post(eNotificationSeverityError, QString::fromUtf8("b"), QString::fromUtf8("2"), false, false);
    EXPECT_TRUE(center.dismiss(a));
    EXPECT_FALSE(center.dismiss(b + 1));
    EXPECT_EQ(center.entries().size(), (size_t)2);
    ASSERT_EQ(center.undismissedEntries().size(), (size_t)1);
    EXPECT_EQ(center.undismissedEntries().back().id, b);
    EXPECT_EQ(center.unreadCount(), 1);

    center.dismissAll();
    EXPECT_EQ(center.entries().size(), (size_t)2);
    EXPECT_EQ(center.undismissedEntries().size(), (size_t)0);
    EXPECT_EQ(center.unreadCount(), 0);
    NotificationSeverityEnum severity = eNotificationSeverityInfo;
    EXPECT_FALSE(center.highestUnreadSeverity(&severity));

    // A repeat of the newest brings it back, unread, with its count kept.
    EXPECT_EQ(center.post(eNotificationSeverityError, QString::fromUtf8("b"), QString::fromUtf8("2"), false, false), b);
    ASSERT_EQ(center.undismissedEntries().size(), (size_t)1);
    EXPECT_EQ(center.undismissedEntries().back().count, 2);
    EXPECT_EQ(center.unreadCount(), 1);

    center.clear();
    EXPECT_EQ(center.entries().size(), (size_t)0);
}

TEST_F(NotificationCenterTest, ThrowingActionPostsAnError)
{
    NotificationCenter& center = appPTR->getNotificationCenter();
    center.clear();
    std::vector<NotificationAction> actions;
    actions.push_back(makeAction("Retry", []() { throw std::runtime_error("action-failure-text"); }));
    Notifications::info("api-title", "with an action", actions, false, false);
    ASSERT_EQ(center.entries().size(), (size_t)1);
    const quint64 id = center.entries().back().id;
    EXPECT_TRUE(center.runAction(id, 0));
    const std::deque<Notification> entries = center.entries();
    ASSERT_EQ(entries.size(), (size_t)2);
    EXPECT_EQ(entries.back().severity, eNotificationSeverityError);
    EXPECT_TRUE(entries.back().message.contains(QString::fromUtf8("Retry")));
    EXPECT_TRUE(entries.back().message.contains(QString::fromUtf8("action-failure-text")));
    center.clear();
}

namespace {
QStringList
makeWarnings(int count)
{
    QStringList warnings;
    for (int i = 1; i <= count; ++i) {
        warnings.push_back(QString::fromUtf8("warning-line-%1;").arg(i));
    }

    return warnings;
}
} // namespace

TEST_F(NotificationCenterTest, LoadWarningSummarySingular)
{
    const QString text = Project::describeLoadWarnings(makeWarnings(1));
    EXPECT_TRUE(text.contains(QString::fromUtf8("1 problem was found:")));
    EXPECT_TRUE(text.contains(QString::fromUtf8("warning-line-1;")));
    EXPECT_FALSE(text.contains(QString::fromUtf8(" more")));
}

TEST_F(NotificationCenterTest, LoadWarningSummaryListsAllUnderTheLimit)
{
    const QString text = Project::describeLoadWarnings(makeWarnings(3));
    EXPECT_TRUE(text.contains(QString::fromUtf8("3 problems were found:")));
    for (int i = 1; i <= 3; ++i) {
        EXPECT_TRUE(text.contains(QString::fromUtf8("warning-line-%1;").arg(i)));
    }
    EXPECT_FALSE(text.contains(QString::fromUtf8(" more")));
}

TEST_F(NotificationCenterTest, LoadWarningSummaryCutsAfterFive)
{
    const QString text = Project::describeLoadWarnings(makeWarnings(7));
    EXPECT_TRUE(text.contains(QString::fromUtf8("7 problems were found:")));
    for (int i = 1; i <= 5; ++i) {
        EXPECT_TRUE(text.contains(QString::fromUtf8("warning-line-%1;").arg(i)));
    }
    EXPECT_FALSE(text.contains(QString::fromUtf8("warning-line-6;")));
    EXPECT_FALSE(text.contains(QString::fromUtf8("warning-line-7;")));
    EXPECT_TRUE(text.contains(QString::fromUtf8("... and 2 more")));
}

TEST_F(NotificationCenterTest, LoadWarningSummaryPostsOneWarningAndNoLogEntry)
{
    NotificationCenter& center = appPTR->getNotificationCenter();
    center.clear();
    const QString text = Project::describeLoadWarnings(makeWarnings(2));
    Notifications::warning("Project loader", text.toStdString(), false, false);
    ASSERT_EQ(center.entries().size(), (size_t)1);
    EXPECT_EQ(center.entries().back().severity, eNotificationSeverityWarning);
    EXPECT_EQ(center.entries().back().message, text);
    EXPECT_EQ(errorLogEntriesWith(QString::fromUtf8("warning-line-1;")), 0);
    center.clear();
}
