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

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QThreadPool>

#include "Engine/Icc/IccBakeService.h"
#include "IccTestProfiles.h"

NATRON_NAMESPACE_USING

namespace {

typedef IccBakeService::Result Result;
typedef IccBakeService::ClientId ClientId;

const int kCoarse = IccBakeService::kCoarseGridSize;
const int kFine = IccBakeService::kFineGridSize;

// Only a hang reaches it.
const std::chrono::seconds kHang(60);

// Something that happens once, on another thread.
class Latch {
public:
    void open()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _open = true;
        _changed.notify_all();
    }

    bool wait()
    {
        std::unique_lock<std::mutex> lock(_mutex);
        return _changed.wait_for(lock, kHang, [this]() { return _open; });
    }

private:
    std::mutex _mutex;
    std::condition_variable _changed;
    bool _open = false;
};

// Gives the global pool a size for one test, whatever the machine has.
class PoolSize {
public:
    explicit PoolSize(int threads)
        : _previous(QThreadPool::globalInstance()->maxThreadCount())
    {
        QThreadPool::globalInstance()->waitForDone();
        QThreadPool::globalInstance()->setMaxThreadCount(threads);
    }

    ~PoolSize()
    {
        QThreadPool::globalInstance()->waitForDone();
        QThreadPool::globalInstance()->setMaxThreadCount(_previous);
    }

private:
    int _previous;
};

// Once it returns, the service has nothing queued or running, so a callback that has not come
// never will.
void
drainPool()
{
    QThreadPool::globalInstance()->waitForDone();
}

// Records the results delivered to one client.
class Recorder {
public:
    IccBakeService::Callback callback()
    {
        return [this](const Result& r) { add(r); };
    }

    void add(const Result& r)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _results.push_back(r);
        _threads.push_back(std::this_thread::get_id());
        _changed.notify_all();
    }

    bool waitFor(std::size_t count)
    {
        std::unique_lock<std::mutex> lock(_mutex);
        return _changed.wait_for(lock, kHang, [this, count]() { return _results.size() >= count; });
    }

    std::vector<Result> results() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _results;
    }

    std::vector<std::thread::id> threads() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _threads;
    }

    std::size_t count() const { return results().size(); }

private:
    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::vector<Result> _results;
    std::vector<std::thread::id> _threads;
};

// Distinct keys without a profile to parse; the content of the cube does not matter to the service.
IccCube::Description
descriptionOf(double scale)
{
    IccCube::Description d;
    d.content = IccCube::eContentDistance;
    d.input = IccProfile::builtin(IccProfile::eBuiltinDisplayP3);
    d.target.profile = IccProfile::builtin(IccProfile::eBuiltinSRGB);
    d.distanceScale = scale;
    return d;
}

QByteArray
keyOf(IccCube::Description d, int gridSize)
{
    d.gridSize = gridSize;
    return IccCube::key(d);
}

IccCube::Ptr
tinyCube()
{
    static const IccCube::Ptr cube = []() {
        IccCube::Description d = descriptionOf(100.);
        d.gridSize = 2;
        return IccCube::bake(d, nullptr, nullptr);
    }();
    return cube;
}

std::size_t
tinyCubeBytes()
{
    return tinyCube()->values().size() * sizeof(float);
}

// Bakes immediately except for keys passed to hold(), where the bake stays inside until release().
class FakeBaker {
public:
    FakeBaker() { tinyCube(); }

    IccBakeService::BakeFunction function()
    {
        return [this](const IccCube::Description& d, const std::atomic<bool>* cancel, QString* error) { return bake(d, cancel, error); };
    }

    // With heedsCancel the bake also ends when cancelled, without a cube, as the real one does.
    void hold(const QByteArray& key, bool heedsCancel = false)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _held[key] = heedsCancel;
    }

    void release(const QByteArray& key)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _held.erase(key);
        _changed.notify_all();
    }

    void failWith(const QByteArray& key, const QString& error)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _errors[key] = error;
    }

    void succeed(const QByteArray& key)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _errors.erase(key);
    }

    bool waitUntilBaking(const QByteArray& key, int count = 1)
    {
        std::unique_lock<std::mutex> lock(_mutex);
        return _changed.wait_for(lock, kHang, [&]() { return _started[key] >= count; });
    }

    int bakes(const QByteArray& key)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _started[key];
    }

    int cancelled()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _cancelled;
    }

    std::vector<std::thread::id> threads()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _threads;
    }

private:
    IccCube::Ptr bake(const IccCube::Description& d, const std::atomic<bool>* cancel, QString* error)
    {
        const QByteArray key = IccCube::key(d);
        std::unique_lock<std::mutex> lock(_mutex);
        ++_started[key];
        _threads.push_back(std::this_thread::get_id());
        _changed.notify_all();
        for (;;) {
            const auto held = _held.find(key);
            if (held == _held.end()) {
                break;
            }
            if (held->second && cancel->load()) {
                ++_cancelled;
                return IccCube::Ptr();
            }
            _changed.wait_for(lock, std::chrono::milliseconds(1));
        }
        if (cancel->load()) {
            ++_cancelled;
        }
        const auto failure = _errors.find(key);
        if (failure != _errors.end()) {
            if (failure->second == QLatin1String("throw")) {
                throw std::runtime_error("out of ink");
            }
            *error = failure->second;
            return IccCube::Ptr();
        }
        return tinyCube();
    }

    std::mutex _mutex;
    std::condition_variable _changed;
    std::map<QByteArray, bool> _held;
    std::map<QByteArray, QString> _errors;
    std::map<QByteArray, int> _started;
    std::vector<std::thread::id> _threads;
    int _cancelled = 0;
};

void
expectCube(const Result& r, const IccCube::Description& d, int gridSize)
{
    EXPECT_TRUE(r.cube != nullptr);
    EXPECT_TRUE(r.error.isEmpty()) << r.error.toStdString();
    EXPECT_EQ(gridSize, r.gridSize);
    EXPECT_TRUE(r.key == keyOf(d, gridSize));
    EXPECT_EQ(gridSize == kFine, r.isFinal);
}

void
expectCoarseThenFine(const Recorder& recorder, const IccCube::Description& d)
{
    const std::vector<Result> results = recorder.results();
    ASSERT_EQ(2u, results.size());
    expectCube(results[0], d, kCoarse);
    expectCube(results[1], d, kFine);
}

} // namespace

TEST(IccBakeService, RequestReturnsBeforeTheBakeEndsAndCoarseComesFirst)
{
    PoolSize pool(4);
    FakeBaker baker;
    Recorder recorder;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const IccCube::Description d = descriptionOf(1.);
    baker.hold(keyOf(d, kCoarse));
    baker.hold(keyOf(d, kFine));

    service.request(IccBakeService::newClient(), d, recorder.callback());
    ASSERT_TRUE(baker.waitUntilBaking(keyOf(d, kCoarse)));
    EXPECT_EQ(0u, recorder.count());

    baker.release(keyOf(d, kCoarse));
    ASSERT_TRUE(recorder.waitFor(1));
    ASSERT_TRUE(baker.waitUntilBaking(keyOf(d, kFine)));
    EXPECT_EQ(1u, recorder.count());

    baker.release(keyOf(d, kFine));
    ASSERT_TRUE(recorder.waitFor(2));
    drainPool();
    expectCoarseThenFine(recorder, d);
    for (const std::thread::id id : baker.threads()) {
        EXPECT_TRUE(id != std::this_thread::get_id());
    }
    for (const std::thread::id id : recorder.threads()) {
        EXPECT_TRUE(id != std::this_thread::get_id());
    }
}

TEST(IccBakeService, BakesRealCubesOnAOneThreadPool)
{
    PoolSize pool(1);
    QString error;
    IccCube::Description d;
    d.content = IccCube::eContentMonitor;
    d.input = IccProfile::builtin(IccProfile::eBuiltinDisplayP3);
    d.monitor.profile = IccProfile::fromBytes(IccTestProfiles::monitorRgb(), QStringLiteral("monitor.icc"), &error);
    ASSERT_TRUE(d.monitor.profile != nullptr) << error.toStdString();

    Recorder a;
    Recorder b;
    IccBakeService service;
    service.request(IccBakeService::newClient(), d, a.callback());
    service.request(IccBakeService::newClient(), descriptionOf(50.), b.callback());
    ASSERT_TRUE(a.waitFor(2));
    ASSERT_TRUE(b.waitFor(2));
    expectCoarseThenFine(a, d);
    expectCoarseThenFine(b, descriptionOf(50.));
    for (const Result& r : a.results()) {
        ASSERT_TRUE(r.cube != nullptr);
        EXPECT_TRUE(r.cube->key() == r.key);
        EXPECT_EQ(r.gridSize, r.cube->gridSize());
    }
}

TEST(IccBakeService, SupersededRequestNeverCallsBackThoughItsBakeEnds)
{
    PoolSize pool(4);
    FakeBaker baker;
    Recorder first;
    Recorder second;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const ClientId client = IccBakeService::newClient();
    const IccCube::Description a = descriptionOf(1.);
    const IccCube::Description b = descriptionOf(2.);
    baker.hold(keyOf(a, kCoarse));

    service.request(client, a, first.callback());
    ASSERT_TRUE(baker.waitUntilBaking(keyOf(a, kCoarse)));
    service.request(client, b, second.callback());
    baker.release(keyOf(a, kCoarse));

    ASSERT_TRUE(second.waitFor(2));
    drainPool();
    EXPECT_EQ(0u, first.count());
    EXPECT_EQ(1, baker.cancelled());
    EXPECT_EQ(0, baker.bakes(keyOf(a, kFine)));
    expectCoarseThenFine(second, b);
}

TEST(IccBakeService, SupersededRequestDropsAFinishedCubeWaitingForItsCallback)
{
    PoolSize pool(4);
    FakeBaker baker;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const IccCube::Description a = descriptionOf(1.);
    const IccCube::Description b = descriptionOf(2.);

    // The first callback stays inside, so the fine cube of the same request has to wait.
    Recorder first;
    Recorder second;
    Recorder witness;
    Latch inside;
    Latch leave;
    const ClientId client = IccBakeService::newClient();
    service.request(client, a, [&](const Result& r) {
        first.add(r);
        inside.open();
        leave.wait();
    });
    ASSERT_TRUE(inside.wait());
    service.request(IccBakeService::newClient(), a, witness.callback());
    // One call if the fine cube was cached by then, else two.
    ASSERT_TRUE(witness.waitFor(1));
    if (!witness.results()[0].isFinal) {
        ASSERT_TRUE(witness.waitFor(2));
    }

    service.request(client, b, second.callback());
    EXPECT_EQ(0u, second.count());
    leave.open();
    ASSERT_TRUE(second.waitFor(2));
    drainPool();
    EXPECT_EQ(1u, first.count());
    expectCoarseThenFine(second, b);
}

TEST(IccBakeService, QuickRequestsEndWithTheLastOne)
{
    PoolSize pool(4);
    FakeBaker baker;
    std::mutex mutex;
    std::vector<int> order;
    std::vector<QByteArray> keys;
    std::atomic<int> inside(0);
    std::atomic<bool> overlapped(false);
    IccBakeService service(8 * tinyCubeBytes(), baker.function());
    const ClientId client = IccBakeService::newClient();
    const int count = 100;
    for (int i = 0; i < count; ++i) {
        service.request(client, descriptionOf(1. + i % 7), [&, i](const Result& r) {
            if (inside.fetch_add(1) != 0) {
                overlapped.store(true);
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                order.push_back(i);
                keys.push_back(r.key);
            }
            inside.fetch_sub(1);
        });
        if (i % 3 == 0) {
            std::this_thread::yield();
        }
    }
    drainPool();
    EXPECT_FALSE(overlapped.load());
    ASSERT_FALSE(order.empty());
    for (std::size_t i = 1; i < order.size(); ++i) {
        EXPECT_LE(order[i - 1], order[i]);
    }
    EXPECT_EQ(count - 1, order.back());
    EXPECT_TRUE(keys.back() == keyOf(descriptionOf(1. + (count - 1) % 7), kFine));
}

TEST(IccBakeService, ClientsOfOneKeyShareABake)
{
    PoolSize pool(4);
    FakeBaker baker;
    Recorder first;
    Recorder second;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const IccCube::Description d = descriptionOf(1.);
    baker.hold(keyOf(d, kCoarse));
    service.request(IccBakeService::newClient(), d, first.callback());
    service.request(IccBakeService::newClient(), d, second.callback());
    baker.release(keyOf(d, kCoarse));
    ASSERT_TRUE(first.waitFor(2));
    ASSERT_TRUE(second.waitFor(2));
    drainPool();
    expectCoarseThenFine(first, d);
    expectCoarseThenFine(second, d);
    EXPECT_EQ(1, baker.bakes(keyOf(d, kCoarse)));
    EXPECT_EQ(1, baker.bakes(keyOf(d, kFine)));
}

TEST(IccBakeService, SupersedingKeepsABakeAnotherClientWaitsFor)
{
    PoolSize pool(4);
    FakeBaker baker;
    Recorder leaver;
    Recorder leaverNext;
    Recorder stayer;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const ClientId client = IccBakeService::newClient();
    const IccCube::Description a = descriptionOf(1.);
    const IccCube::Description b = descriptionOf(2.);
    baker.hold(keyOf(a, kCoarse), true);
    service.request(client, a, leaver.callback());
    service.request(IccBakeService::newClient(), a, stayer.callback());
    ASSERT_TRUE(baker.waitUntilBaking(keyOf(a, kCoarse)));
    service.request(client, b, leaverNext.callback());
    ASSERT_TRUE(leaverNext.waitFor(2));
    baker.release(keyOf(a, kCoarse));
    ASSERT_TRUE(stayer.waitFor(2));
    drainPool();
    EXPECT_EQ(0u, leaver.count());
    EXPECT_EQ(0, baker.cancelled());
    EXPECT_EQ(1, baker.bakes(keyOf(a, kCoarse)));
    expectCoarseThenFine(stayer, a);
    expectCoarseThenFine(leaverNext, b);
}

TEST(IccBakeService, AskingAgainForTheSameCubeKeepsItsBake)
{
    PoolSize pool(4);
    FakeBaker baker;
    Recorder first;
    Recorder second;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const ClientId client = IccBakeService::newClient();
    const IccCube::Description d = descriptionOf(1.);
    baker.hold(keyOf(d, kCoarse), true);
    service.request(client, d, first.callback());
    ASSERT_TRUE(baker.waitUntilBaking(keyOf(d, kCoarse)));
    service.request(client, d, second.callback());
    baker.release(keyOf(d, kCoarse));
    ASSERT_TRUE(second.waitFor(2));
    drainPool();
    EXPECT_EQ(0u, first.count());
    EXPECT_EQ(1, baker.bakes(keyOf(d, kCoarse)));
    EXPECT_EQ(0, baker.cancelled());
}

TEST(IccBakeService, CachedCubesAreNotBakedAgain)
{
    PoolSize pool(4);
    FakeBaker baker;
    Recorder first;
    Recorder second;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const IccCube::Description d = descriptionOf(1.);
    service.request(IccBakeService::newClient(), d, first.callback());
    ASSERT_TRUE(first.waitFor(2));

    service.request(IccBakeService::newClient(), d, second.callback());
    ASSERT_TRUE(second.waitFor(1));
    drainPool();
    ASSERT_EQ(1u, second.count());
    expectCube(second.results()[0], d, kFine);
    EXPECT_TRUE(second.threads()[0] != std::this_thread::get_id());
    EXPECT_EQ(1, baker.bakes(keyOf(d, kCoarse)));
    EXPECT_EQ(1, baker.bakes(keyOf(d, kFine)));
}

TEST(IccBakeService, CachedCoarseCubeLeavesOnlyTheFineBake)
{
    PoolSize pool(4);
    FakeBaker baker;
    Recorder first;
    Recorder second;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const ClientId client = IccBakeService::newClient();
    const IccCube::Description d = descriptionOf(1.);
    baker.hold(keyOf(d, kFine), true);
    service.request(client, d, first.callback());
    ASSERT_TRUE(first.waitFor(1));
    ASSERT_TRUE(baker.waitUntilBaking(keyOf(d, kFine)));
    service.withdraw(client);
    drainPool();
    EXPECT_EQ(1, baker.cancelled());

    baker.release(keyOf(d, kFine));
    service.request(client, d, second.callback());
    ASSERT_TRUE(second.waitFor(2));
    drainPool();
    expectCoarseThenFine(second, d);
    EXPECT_EQ(1u, first.count());
    EXPECT_EQ(1, baker.bakes(keyOf(d, kCoarse)));
    EXPECT_EQ(2, baker.bakes(keyOf(d, kFine)));
}

TEST(IccBakeService, CacheDropsTheLeastRecentlyUsedCubes)
{
    PoolSize pool(4);
    FakeBaker baker;
    IccBakeService service(4 * tinyCubeBytes(), baker.function());
    const ClientId client = IccBakeService::newClient();
    const auto ask = [&](double scale) {
        Recorder recorder;
        service.request(client, descriptionOf(scale), recorder.callback());
        drainPool();
        return recorder.count();
    };
    EXPECT_EQ(2u, ask(1.));
    EXPECT_EQ(2u, ask(2.));
    // Using the first again leaves its coarse cube as the oldest, then the second's pair.
    EXPECT_EQ(1u, ask(1.));
    EXPECT_EQ(2u, ask(3.));
    EXPECT_EQ(1u, ask(1.));
    EXPECT_EQ(1, baker.bakes(keyOf(descriptionOf(1.), kFine)));
    EXPECT_EQ(1u, ask(2.));
    EXPECT_EQ(2u, ask(4.));
    EXPECT_EQ(2u, ask(3.));
    EXPECT_EQ(2, baker.bakes(keyOf(descriptionOf(3.), kFine)));
}

TEST(IccBakeService, FailingDescriptionReportsItsErrorOnce)
{
    PoolSize pool(4);
    Recorder first;
    Recorder second;
    IccBakeService service;
    IccCube::Description d = descriptionOf(1.);
    d.input = IccProfile::Ptr();
    service.request(IccBakeService::newClient(), d, first.callback());
    service.request(IccBakeService::newClient(), d, second.callback());
    drainPool();
    for (const Recorder* recorder : { &first, &second }) {
        const std::vector<Result> results = recorder->results();
        ASSERT_EQ(1u, results.size());
        EXPECT_TRUE(results[0].cube == nullptr);
        EXPECT_FALSE(results[0].error.isEmpty());
        EXPECT_TRUE(results[0].isFinal);
        EXPECT_TRUE(results[0].key == keyOf(d, kCoarse));
    }
}

TEST(IccBakeService, FailuresAreNotRemembered)
{
    PoolSize pool(4);
    FakeBaker baker;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const ClientId client = IccBakeService::newClient();
    const IccCube::Description d = descriptionOf(1.);

    Recorder thrown;
    baker.failWith(keyOf(d, kCoarse), QStringLiteral("throw"));
    service.request(client, d, thrown.callback());
    drainPool();
    ASSERT_EQ(1u, thrown.count());
    EXPECT_TRUE(thrown.results()[0].error.contains(QLatin1String("out of ink")));

    Recorder fineFails;
    baker.succeed(keyOf(d, kCoarse));
    baker.failWith(keyOf(d, kFine), QStringLiteral("no fine cube"));
    service.request(client, d, fineFails.callback());
    drainPool();
    ASSERT_EQ(2u, fineFails.count());
    expectCube(fineFails.results()[0], d, kCoarse);
    EXPECT_TRUE(fineFails.results()[1].cube == nullptr);
    EXPECT_TRUE(fineFails.results()[1].error == QLatin1String("no fine cube"));
    EXPECT_TRUE(fineFails.results()[1].key == keyOf(d, kFine));
    EXPECT_TRUE(fineFails.results()[1].isFinal);

    Recorder works;
    baker.succeed(keyOf(d, kFine));
    service.request(client, d, works.callback());
    drainPool();
    expectCoarseThenFine(works, d);
}

TEST(IccBakeService, WithdrawnClientIsNotCalled)
{
    PoolSize pool(4);
    FakeBaker baker;
    Recorder recorder;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const ClientId client = IccBakeService::newClient();
    const IccCube::Description d = descriptionOf(1.);
    baker.hold(keyOf(d, kCoarse));
    service.request(client, d, recorder.callback());
    ASSERT_TRUE(baker.waitUntilBaking(keyOf(d, kCoarse)));
    service.withdraw(client);
    service.withdraw(client);
    service.withdraw(IccBakeService::newClient());
    baker.release(keyOf(d, kCoarse));
    drainPool();
    EXPECT_EQ(0u, recorder.count());
    EXPECT_EQ(1, baker.cancelled());
    EXPECT_EQ(0, baker.bakes(keyOf(d, kFine)));

    service.request(client, d, recorder.callback());
    drainPool();
    expectCoarseThenFine(recorder, d);
}

TEST(IccBakeService, WithdrawWaitsForARunningCallbackThatKeepsAsking)
{
    PoolSize pool(4);
    FakeBaker baker;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const ClientId client = IccBakeService::newClient();
    const IccCube::Description d = descriptionOf(1.);
    Latch inside;
    std::atomic<bool> finished(false);
    std::atomic<bool> refused(false);
    std::atomic<int> late(0);
    const std::shared_ptr<int> token = std::make_shared<int>(0);
    const std::weak_ptr<int> capture = token;
    service.request(client, d, [&, held = token](const Result&) {
        inside.open();
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        // A request is refused, and its callback destroyed at once, only while withdraw() waits.
        while (!refused.load() && std::chrono::steady_clock::now() - start < kHang) {
            std::shared_ptr<int> asked = std::make_shared<int>(0);
            const std::weak_ptr<int> alive = asked;
            service.request(client, d, [&late, asked = std::move(asked)](const Result&) { ++late; });
            refused.store(alive.expired());
            std::this_thread::yield();
        }
        finished.store(true);
    });
    ASSERT_TRUE(inside.wait());
    service.withdraw(client);
    EXPECT_TRUE(finished.load());
    EXPECT_TRUE(refused.load());
    EXPECT_EQ(1, token.use_count());
    drainPool();
    EXPECT_EQ(0, late.load());
}

TEST(IccBakeService, CallbackMayRequestAndWithdraw)
{
    for (const int threads : { 1, 4 }) {
        PoolSize pool(threads);
        FakeBaker baker;
        IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
        const ClientId client = IccBakeService::newClient();
        const IccCube::Description a = descriptionOf(1.);
        const IccCube::Description b = descriptionOf(2.);
        Recorder first;
        Recorder second;
        service.request(client, a, [&](const Result& r) {
            first.add(r);
            service.request(client, b, second.callback());
        });
        ASSERT_TRUE(second.waitFor(2));
        drainPool();
        EXPECT_EQ(1u, first.count());
        expectCoarseThenFine(second, b);

        Recorder leaving;
        service.request(client, descriptionOf(3.), [&](const Result& r) {
            leaving.add(r);
            service.withdraw(client);
        });
        drainPool();
        EXPECT_EQ(1u, leaving.count());
    }
}

TEST(IccBakeService, DestroyingACallbackMayCallTheService)
{
    PoolSize pool(4);
    FakeBaker baker;
    IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
    const ClientId client = IccBakeService::newClient();
    const ClientId other = IccBakeService::newClient();
    baker.hold(keyOf(descriptionOf(1.), kCoarse), true);
    std::atomic<int> destroyed(0);
    const auto withdrawing = [&]() {
        std::shared_ptr<int> guard(new int(0), [&](int* p) {
            delete p;
            service.withdraw(other);
            ++destroyed;
        });
        return [guard = std::move(guard)](const Result&) { };
    };
    service.request(client, descriptionOf(1.), withdrawing());
    service.request(client, descriptionOf(2.), withdrawing());
    drainPool();
    EXPECT_EQ(2, destroyed.load());
    service.request(client, descriptionOf(1.), withdrawing());
    service.withdraw(client);
    EXPECT_EQ(3, destroyed.load());
    service.request(client, descriptionOf(1.), withdrawing());
    service.shutdown();
    EXPECT_EQ(4, destroyed.load());
}

TEST(IccBakeService, DestroyingTheServiceCancelsARunningBake)
{
    PoolSize pool(4);
    FakeBaker baker;
    Recorder recorder;
    const IccCube::Description d = descriptionOf(1.);
    baker.hold(keyOf(d, kCoarse), true);
    {
        IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
        service.request(IccBakeService::newClient(), d, recorder.callback());
        ASSERT_TRUE(baker.waitUntilBaking(keyOf(d, kCoarse)));
    }
    EXPECT_EQ(1, baker.cancelled());
    drainPool();
    EXPECT_EQ(0u, recorder.count());
}

TEST(IccBakeService, ShutdownDoesNotWaitForABusyPool)
{
    PoolSize pool(1);
    FakeBaker baker;
    Recorder recorder;
    Latch leave;
    QThreadPool::globalInstance()->start([&leave]() { leave.wait(); });
    const IccCube::Description d = descriptionOf(1.);
    {
        IccBakeService service(IccBakeService::kDefaultCacheBytes, baker.function());
        service.request(IccBakeService::newClient(), d, recorder.callback());
        service.shutdown();
        service.request(IccBakeService::newClient(), d, recorder.callback());
    }
    leave.open();
    drainPool();
    EXPECT_EQ(0u, recorder.count());
    EXPECT_EQ(0, baker.bakes(keyOf(d, kCoarse)));
}

TEST(IccBakeService, ShutdownLetsGoOfTheCachedCubes)
{
    PoolSize pool(4);
    Latch finished;
    std::weak_ptr<const IccCube> fine;
    IccBakeService service;
    service.request(IccBakeService::newClient(), descriptionOf(1.), [&](const Result& r) {
        if (r.isFinal) {
            fine = r.cube;
            finished.open();
        }
    });
    ASSERT_TRUE(finished.wait());
    drainPool();
    EXPECT_FALSE(fine.expired());
    service.shutdown();
    EXPECT_TRUE(fine.expired());
}

TEST(IccBakeService, ShutdownDuringRealBakes)
{
    PoolSize pool(4);
    Recorder recorder;
    {
        IccBakeService service;
        for (int i = 0; i < 4; ++i) {
            service.request(IccBakeService::newClient(), descriptionOf(1. + i), recorder.callback());
        }
        ASSERT_TRUE(recorder.waitFor(1));
    }
    const std::size_t count = recorder.count();
    drainPool();
    EXPECT_EQ(count, recorder.count());
}
