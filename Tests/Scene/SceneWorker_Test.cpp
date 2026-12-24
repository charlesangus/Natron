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
#include <condition_variable>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

NATRON_NAMESPACE_USING

namespace {
const int kWaitMs = 60000;

// A gate jobs block on until the test opens it.
struct Gate {
    std::mutex lock;
    std::condition_variable changed;
    bool open = false;
    int waiting = 0;

    void pass()
    {
        std::unique_lock<std::mutex> l(lock);
        ++waiting;
        changed.notify_all();
        changed.wait_for(l, std::chrono::milliseconds(kWaitMs), [this]() { return open; });
        --waiting;
    }

    void release()
    {
        std::lock_guard<std::mutex> l(lock);
        open = true;
        changed.notify_all();
    }

    bool waitForWaiting(int count)
    {
        std::unique_lock<std::mutex> l(lock);

        return changed.wait_for(l, std::chrono::milliseconds(kWaitMs), [this, count]() { return waiting >= count; });
    }
};

// What one worker's jobs did, as they ran.
struct Record {
    std::mutex lock;
    std::vector<int> ran;
    int dropped = 0;
    int inFlight = 0;
    bool overlapped = false;
};
} // namespace

class SceneWorkerTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        // Earlier cases may have left threads made with another factory.
        EXPECT_TRUE(SceneWorker::waitAllIdle(kWaitMs));
        EXPECT_TRUE(SceneWorker::resetPoolForTests(kWaitMs));
    }

    virtual void TearDown() OVERRIDE
    {
        EXPECT_TRUE(SceneWorker::waitAllIdle(kWaitMs));
        SceneWorker::setThreadFactoryForTests(SceneWorker::ThreadFactory());
        EXPECT_TRUE(SceneWorker::resetPoolForTests(kWaitMs));
        BaseTest::TearDown();
    }
};

TEST_F(SceneWorkerTest, AJobRunsOnThePosterWhenNoThreadCanBeMade)
{
    std::atomic<int> attempts(0);
    SceneWorker::setThreadFactoryForTests([&attempts](const std::function<void()>&) {
        ++attempts;
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    });
    const AppInstancePtr app = getApp();
    ASSERT_TRUE(bool(app));

    for (int round = 0; round < 3; ++round) {
        SceneWorker worker;
        std::thread::id ranOn;
        int result = 0;
        bool dropped = false;
        worker.post(app, [&ranOn, &result, round]() {
            ranOn = std::this_thread::get_id();
            result = 6 * 7 + round; }, [&dropped]() { dropped = true; });

        EXPECT_EQ(std::this_thread::get_id(), ranOn);
        EXPECT_EQ(42 + round, result);
        EXPECT_FALSE(dropped);
        EXPECT_TRUE(worker.waitIdle(kWaitMs));
    }
    EXPECT_GE(attempts.load(), 1);
    EXPECT_EQ(0u, SceneWorker::poolThreadCount());
}

TEST_F(SceneWorkerTest, ConcurrentFailedThreadStartsLeaveNoJobQueued)
{
    const int kPosters = 3;
    std::mutex lock;
    std::condition_variable arrived;
    int inFactory = 0;
    // Every poster's reservation is taken before any fails, so that only the last failure leaves
    // the pool without a thread.
    SceneWorker::setThreadFactoryForTests([&](const std::function<void()>&) {
        {
            std::unique_lock<std::mutex> l(lock);
            ++inFactory;
            arrived.notify_all();
            arrived.wait_for(l, std::chrono::milliseconds(kWaitMs), [&]() { return inFactory >= kPosters; });
        }
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    });
    const AppInstancePtr app = getApp();
    ASSERT_TRUE(bool(app));

    std::vector<std::unique_ptr<SceneWorker>> workers;
    std::vector<std::shared_ptr<std::atomic<bool>>> ran;
    for (int i = 0; i < kPosters; ++i) {
        workers.emplace_back(new SceneWorker);
        ran.push_back(std::make_shared<std::atomic<bool>>(false));
    }
    std::vector<std::thread> posters;
    for (int i = 0; i < kPosters; ++i) {
        SceneWorker* const worker = workers[i].get();
        const std::shared_ptr<std::atomic<bool>> flag = ran[i];
        posters.emplace_back([worker, flag, app]() {
            worker->post(app, [flag]() { *flag = true; }, SceneWorker::Task());
        });
    }
    for (std::thread& poster : posters) {
        poster.join();
    }

    {
        std::lock_guard<std::mutex> l(lock);
        EXPECT_EQ(kPosters, inFactory);
    }
    for (int i = 0; i < kPosters; ++i) {
        EXPECT_TRUE(workers[i]->waitIdle(5000)) << "worker " << i;
        EXPECT_TRUE(ran[i]->load()) << "worker " << i;
    }
    EXPECT_EQ(0u, SceneWorker::poolThreadCount());
    workers.clear();
}

TEST_F(SceneWorkerTest, ManyWorkersShareTheBoundedPool)
{
    std::atomic<int> made(0);
    SceneWorker::setThreadFactoryForTests([&made](const std::function<void()>& run) {
        std::thread(run).detach();
        ++made;
    });
    const AppInstancePtr app = getApp();
    ASSERT_TRUE(bool(app));

    const int kWorkers = 500;
    const std::shared_ptr<Gate> gate = std::make_shared<Gate>();
    const std::shared_ptr<std::atomic<int>> done = std::make_shared<std::atomic<int>>(0);
    std::vector<std::unique_ptr<SceneWorker>> workers;
    for (int i = 0; i < kWorkers; ++i) {
        workers.emplace_back(new SceneWorker);
        workers.back()->post(app, [gate, done]() {
            gate->pass();
            ++*done; }, SceneWorker::Task());
    }
    // Every thread the pool may make is held by a job, so a pool that made one per worker shows here.
    EXPECT_TRUE(gate->waitForWaiting(static_cast<int>(SceneWorker::poolCapacity())));
    EXPECT_LE(SceneWorker::poolThreadCount(), SceneWorker::poolCapacity());
    EXPECT_LE(static_cast<std::size_t>(made.load()), SceneWorker::poolCapacity());

    gate->release();
    EXPECT_TRUE(SceneWorker::waitAllIdle(kWaitMs));
    EXPECT_EQ(kWorkers, done->load());
    EXPECT_LE(static_cast<std::size_t>(made.load()), SceneWorker::poolCapacity());
    workers.clear();
}

TEST_F(SceneWorkerTest, EachWorkersJobsRunOneAtATimeInPostOrder)
{
    const AppInstancePtr app = getApp();
    ASSERT_TRUE(bool(app));

    const int kWorkers = 40;
    const int kPosts = 100;
    std::vector<std::shared_ptr<Record>> records;
    std::vector<std::unique_ptr<SceneWorker>> workers;
    for (int w = 0; w < kWorkers; ++w) {
        records.push_back(std::make_shared<Record>());
        workers.emplace_back(new SceneWorker);
    }
    for (int i = 0; i < kPosts; ++i) {
        for (int w = 0; w < kWorkers; ++w) {
            const std::shared_ptr<Record> record = records[w];
            workers[w]->post(app, [record, i, w]() {
                {
                    std::lock_guard<std::mutex> l(record->lock);
                    if (++record->inFlight > 1) {
                        record->overlapped = true;
                    }
                }
                std::this_thread::sleep_for(std::chrono::microseconds(100 * ((i + w) % 7)));
                std::lock_guard<std::mutex> l(record->lock);
                record->ran.push_back(i);
                --record->inFlight; }, [record]() {
                std::lock_guard<std::mutex> l(record->lock);
                ++record->dropped; });
        }
    }
    EXPECT_TRUE(SceneWorker::waitAllIdle(kWaitMs));

    for (int w = 0; w < kWorkers; ++w) {
        Record& record = *records[w];
        std::lock_guard<std::mutex> l(record.lock);
        EXPECT_FALSE(record.overlapped) << "worker " << w;
        for (std::size_t j = 1; j < record.ran.size(); ++j) {
            EXPECT_LT(record.ran[j - 1], record.ran[j]) << "worker " << w;
        }
        // A replaced job is dropped, never lost: each post either ran or was dropped, and the last always runs.
        EXPECT_EQ(kPosts, static_cast<int>(record.ran.size()) + record.dropped) << "worker " << w;
        EXPECT_FALSE(record.ran.empty());
        if (!record.ran.empty()) {
            EXPECT_EQ(kPosts - 1, record.ran.back()) << "worker " << w;
        }
    }
    workers.clear();
}

TEST_F(SceneWorkerTest, ADestroyedWorkerDropsItsWaitingJob)
{
    const AppInstancePtr app = getApp();
    ASSERT_TRUE(bool(app));

    const std::shared_ptr<Gate> gate = std::make_shared<Gate>();
    const std::shared_ptr<std::atomic<bool>> firstEnded = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<std::atomic<bool>> secondRan = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<std::atomic<bool>> secondDropped = std::make_shared<std::atomic<bool>>(false);
    {
        SceneWorker worker;
        worker.post(app, [gate, firstEnded]() {
            gate->pass();
            *firstEnded = true; }, SceneWorker::Task());
        EXPECT_TRUE(gate->waitForWaiting(1));
        worker.post(app, [secondRan]() { *secondRan = true; }, [secondDropped]() { *secondDropped = true; });
    }
    EXPECT_TRUE(secondDropped->load());

    gate->release();
    EXPECT_TRUE(SceneWorker::waitAllIdle(kWaitMs));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kWaitMs);
    while (!firstEnded->load() && (std::chrono::steady_clock::now() < deadline)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(firstEnded->load());
    EXPECT_FALSE(secondRan->load());

    // The pool still serves the workers made after.
    SceneWorker next;
    const std::shared_ptr<std::atomic<bool>> nextRan = std::make_shared<std::atomic<bool>>(false);
    next.post(app, [nextRan]() { *nextRan = true; }, SceneWorker::Task());
    EXPECT_TRUE(next.waitIdle(kWaitMs));
    EXPECT_TRUE(nextRan->load());
}
