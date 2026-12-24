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

#include "IccBakeService.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <exception>
#include <list>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <QThreadPool>

NATRON_NAMESPACE_ENTER

namespace {

// The priority of background renders. IccCube::bake() queues its helpers one above, which is still
// below an interactive render.
const int kBakePriority = 0;

// Ahead of every bake, so that a coarse cube reaches its client before the fine bake takes the
// threads.
const int kCallbackPriority = 2;

struct Request;
typedef std::shared_ptr<Request> RequestPtr;

struct Job {
    QByteArray key;
    IccCube::Description description;
    std::atomic<bool> cancelled { false };
    std::vector<RequestPtr> waiters;
};
typedef std::shared_ptr<Job> JobPtr;

struct Request {
    IccBakeService::ClientId client = 0;
    IccCube::Description coarse;
    IccCube::Description fine;
    QByteArray coarseKey;
    QByteArray fineKey;
    std::shared_ptr<const IccBakeService::Callback> callback;
    JobPtr job;
};

struct Delivery {
    RequestPtr request;
    IccBakeService::Result result;
};

struct Client {
    IccBakeService::ClientId id = 0;
    RequestPtr current;
    // Only of the current request, or of the one whose final result is among them.
    std::deque<Delivery> pending;
    bool deliveryQueued = false;
    bool calling = false;
    std::thread::id callingThread;
    int withdrawing = 0;
};
typedef std::shared_ptr<Client> ClientPtr;

// What a locked section leaves to do once the lock is released. Declare it before the lock.
struct Afterwards {
    std::vector<JobPtr> bakes;
    std::vector<ClientPtr> deliveries;
    // Destroying a callback runs its captures' destructors, which may call the service.
    std::vector<RequestPtr> droppedRequests;
    std::vector<std::shared_ptr<const IccBakeService::Callback>> droppedCallbacks;
    std::vector<IccCube::Ptr> droppedCubes;
};

} // namespace

// Methods named *Locked need the mutex held.
struct IccBakeService::State : std::enable_shared_from_this<IccBakeService::State> {
    const std::size_t cacheBytes;
    const BakeFunction bake;

    std::mutex mutex;
    std::condition_variable idle;
    bool closed = false;
    std::map<ClientId, ClientPtr> clients;
    // Queued or running, by key, each with a client waiting. A cancelled job leaves at once.
    std::map<QByteArray, JobPtr> jobs;
    // The threads inside a bake or a callback.
    std::vector<std::thread::id> busyThreads;
    // Most recently used first.
    std::list<std::pair<QByteArray, IccCube::Ptr>> cache;
    std::size_t cachedBytes = 0;

    State(std::size_t bytes, BakeFunction function)
        : cacheBytes(bytes)
        , bake(std::move(function))
    {
    }

    static std::size_t bytesOf(const IccCube::Ptr& cube) { return cube->values().size() * sizeof(float); }

    IccCube::Ptr findCachedLocked(const QByteArray& key)
    {
        for (auto it = cache.begin(); it != cache.end(); ++it) {
            if (it->first == key) {
                cache.splice(cache.begin(), cache, it);
                return cache.front().second;
            }
        }
        return IccCube::Ptr();
    }

    void addToCacheLocked(const QByteArray& key, const IccCube::Ptr& cube, Afterwards* after)
    {
        if (bytesOf(cube) > cacheBytes || findCachedLocked(key)) {
            return;
        }
        cache.emplace_front(key, cube);
        cachedBytes += bytesOf(cube);
        while (cachedBytes > cacheBytes) {
            cachedBytes -= bytesOf(cache.back().second);
            after->droppedCubes.push_back(std::move(cache.back().second));
            cache.pop_back();
        }
    }

    void joinJobLocked(const RequestPtr& request, bool fine, Afterwards* after)
    {
        const QByteArray& key = fine ? request->fineKey : request->coarseKey;
        JobPtr& job = jobs[key];
        if (!job) {
            job = std::make_shared<Job>();
            job->key = key;
            job->description = fine ? request->fine : request->coarse;
            after->bakes.push_back(job);
        }
        job->waiters.push_back(request);
        request->job = job;
    }

    void deliverLocked(const RequestPtr& request, const Result& result, Afterwards* after)
    {
        const ClientPtr& client = clients[request->client];
        client->pending.push_back(Delivery { request, result });
        if (!client->deliveryQueued) {
            client->deliveryQueued = true;
            after->deliveries.push_back(client);
        }
    }

    // Returns false if the cube is not cached.
    bool deliverCachedLocked(const RequestPtr& request, bool fine, Afterwards* after)
    {
        Result result;
        result.key = fine ? request->fineKey : request->coarseKey;
        result.cube = findCachedLocked(result.key);
        if (!result.cube) {
            return false;
        }
        result.gridSize = fine ? kFineGridSize : kCoarseGridSize;
        result.isFinal = fine;
        deliverLocked(request, result, after);
        return true;
    }

    void continueWithFineLocked(const RequestPtr& request, Afterwards* after)
    {
        if (!deliverCachedLocked(request, true, after)) {
            joinJobLocked(request, true, after);
        }
    }

    void detachLocked(const RequestPtr& request, Afterwards* after)
    {
        after->droppedCallbacks.push_back(std::move(request->callback));
        after->droppedRequests.push_back(request);
        const JobPtr job = std::move(request->job);
        request->job.reset();
        if (!job) {
            return;
        }
        job->waiters.erase(std::remove(job->waiters.begin(), job->waiters.end(), request), job->waiters.end());
        if (job->waiters.empty()) {
            job->cancelled.store(true);
            jobs.erase(job->key);
        }
    }

    static void dropPendingLocked(const ClientPtr& client, Afterwards* after)
    {
        for (Delivery& d : client->pending) {
            after->droppedRequests.push_back(std::move(d.request));
            after->droppedCubes.push_back(std::move(d.result.cube));
        }
        client->pending.clear();
    }

    // Drops whatever the client would still be called with.
    void dropRequestLocked(const ClientPtr& client, Afterwards* after)
    {
        dropPendingLocked(client, after);
        if (client->current) {
            const RequestPtr request = std::move(client->current);
            client->current.reset();
            detachLocked(request, after);
        }
    }

    void forgetIfIdleLocked(const ClientPtr& client)
    {
        if (client->current || client->deliveryQueued || client->withdrawing > 0) {
            return;
        }
        const auto it = clients.find(client->id);
        if (it != clients.end() && it->second == client) {
            clients.erase(it);
        }
    }

    void leaveLocked()
    {
        busyThreads.erase(std::find(busyThreads.begin(), busyThreads.end(), std::this_thread::get_id()));
        idle.notify_all();
    }

    void start(const Afterwards& after)
    {
        QThreadPool* const pool = QThreadPool::globalInstance();
        const std::shared_ptr<State> self = shared_from_this();
        for (const ClientPtr& client : after.deliveries) {
            pool->start([self, client]() { self->runDeliveries(client); }, kCallbackPriority);
        }
        for (const JobPtr& job : after.bakes) {
            pool->start([self, job]() { self->runBake(job); }, kBakePriority);
        }
    }

    void runBake(const JobPtr& job)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (closed || job->cancelled.load()) {
                return;
            }
            busyThreads.push_back(std::this_thread::get_id());
        }

        Result result;
        result.key = job->key;
        result.gridSize = job->description.gridSize;
        try {
            result.cube = bake(job->description, &job->cancelled, &result.error);
        } catch (const std::exception& e) {
            result.error = QStringLiteral("the cube could not be baked: %1").arg(QString::fromLocal8Bit(e.what()));
        } catch (...) {
            result.error = QStringLiteral("the cube could not be baked");
        }
        if (result.cube) {
            result.error.clear();
        } else if (result.error.isEmpty()) {
            result.error = QStringLiteral("the cube could not be baked");
        }
        const bool fine = job->description.gridSize == kFineGridSize;
        result.isFinal = fine || !result.cube;

        Afterwards after;
        {
            std::lock_guard<std::mutex> lock(mutex);
            leaveLocked();
            if (job->cancelled.load()) {
                return;
            }
            jobs.erase(job->key);
            if (result.cube) {
                addToCacheLocked(job->key, result.cube, &after);
            }
            std::vector<RequestPtr> waiters;
            waiters.swap(job->waiters);
            for (const RequestPtr& request : waiters) {
                request->job.reset();
                deliverLocked(request, result, &after);
                if (!result.isFinal) {
                    continueWithFineLocked(request, &after);
                }
            }
        }
        start(after);
    }

    void runDeliveries(const ClientPtr& client)
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (!client->pending.empty()) {
            Delivery delivery = std::move(client->pending.front());
            client->pending.pop_front();
            if (delivery.result.isFinal) {
                client->current.reset();
            }
            std::shared_ptr<const Callback> callback = delivery.request->callback;
            client->calling = true;
            client->callingThread = std::this_thread::get_id();
            busyThreads.push_back(client->callingThread);
            lock.unlock();

            (*callback)(delivery.result);
            // Whoever waits for the callback may count on its captures being gone too.
            callback.reset();
            delivery = Delivery();

            lock.lock();
            client->calling = false;
            leaveLocked();
        }
        client->deliveryQueued = false;
        forgetIfIdleLocked(client);
    }
};

IccBakeService::IccBakeService(std::size_t cacheBytes, BakeFunction bake)
    : _state(std::make_shared<State>(cacheBytes, bake ? std::move(bake) : BakeFunction(&IccCube::bake)))
{
}

IccBakeService::~IccBakeService()
{
    shutdown();
}

IccBakeService&
IccBakeService::global()
{
    // Leaked, so that no static destructor races the pool's threads at exit.
    static IccBakeService* const service = new IccBakeService;
    return *service;
}

IccBakeService::ClientId
IccBakeService::newClient()
{
    static std::atomic<ClientId> next(1);
    return next.fetch_add(1);
}

void
IccBakeService::request(ClientId id, const IccCube::Description& description, Callback callback)
{
    const RequestPtr request = std::make_shared<Request>();
    request->client = id;
    request->coarse = description;
    request->coarse.gridSize = kCoarseGridSize;
    request->fine = description;
    request->fine.gridSize = kFineGridSize;
    request->coarseKey = IccCube::key(request->coarse);
    request->fineKey = IccCube::key(request->fine);
    request->callback = std::make_shared<const Callback>(std::move(callback));

    // The callback may destroy the service.
    const std::shared_ptr<State> state = _state;
    Afterwards after;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->closed) {
            return;
        }
        ClientPtr& entry = state->clients[id];
        if (!entry) {
            entry = std::make_shared<Client>();
            entry->id = id;
        }
        const ClientPtr client = entry;
        if (client->withdrawing > 0) {
            return;
        }
        const RequestPtr previous = std::move(client->current);
        State::dropPendingLocked(client, &after);
        client->current = request;
        if (!state->deliverCachedLocked(request, true, &after)) {
            if (state->deliverCachedLocked(request, false, &after)) {
                state->joinJobLocked(request, true, &after);
            } else {
                state->joinJobLocked(request, false, &after);
            }
        }
        // Last, so that asking again for the same cube keeps its bake going.
        if (previous) {
            state->detachLocked(previous, &after);
        }
    }
    state->start(after);
}

void
IccBakeService::withdraw(ClientId id)
{
    const std::shared_ptr<State> state = _state;
    Afterwards after;
    std::unique_lock<std::mutex> lock(state->mutex);
    const auto it = state->clients.find(id);
    if (it == state->clients.end()) {
        return;
    }
    const ClientPtr client = it->second;
    state->dropRequestLocked(client, &after);
    if (client->calling && client->callingThread != std::this_thread::get_id()) {
        ++client->withdrawing;
        state->idle.wait(lock, [&client]() { return !client->calling; });
        --client->withdrawing;
    }
    state->forgetIfIdleLocked(client);
}

void
IccBakeService::shutdown()
{
    const std::shared_ptr<State> state = _state;
    Afterwards after;
    std::unique_lock<std::mutex> lock(state->mutex);
    state->closed = true;
    for (const auto& entry : state->clients) {
        state->dropRequestLocked(entry.second, &after);
    }
    // Every bake has lost its clients and is cancelled, so none adds a cube after this.
    for (auto& entry : state->cache) {
        after.droppedCubes.push_back(std::move(entry.second));
    }
    state->cache.clear();
    state->cachedBytes = 0;
    const std::thread::id self = std::this_thread::get_id();
    state->idle.wait(lock, [&state, self]() {
        return std::all_of(state->busyThreads.begin(), state->busyThreads.end(), [self](std::thread::id id) { return id == self; });
    });
}

NATRON_NAMESPACE_EXIT
