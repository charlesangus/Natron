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

#include "SceneQueryPool.h"

#include <algorithm>
#include <chrono>
#include <thread>

#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneTeardown.h"

NATRON_NAMESPACE_ENTER

SceneQueryPool::Lease::Lease()
    : _pool(nullptr)
    , _aborted(false)
{
}

SceneQueryPool::Lease::Lease(Lease&& other)
    : _pool(other._pool)
    , _stage(std::move(other._stage))
    , _read(std::move(other._read))
    , _aborted(other._aborted)
{
    other._pool = nullptr;
    other._aborted = false;
}

SceneQueryPool::Lease&
SceneQueryPool::Lease::operator=(Lease&& other)
{
    if (this != &other) {
        release();
        _pool = other._pool;
        _stage = std::move(other._stage);
        _read = std::move(other._read);
        _aborted = other._aborted;
        other._pool = nullptr;
        other._aborted = false;
    }

    return *this;
}

SceneQueryPool::Lease::~Lease()
{
    release();
}

bool
SceneQueryPool::Lease::isValid() const
{
    return _stage && _stage->isValid();
}

bool
SceneQueryPool::Lease::wasAborted() const
{
    return _aborted;
}

PXR_NS::UsdStageRefPtr
SceneQueryPool::Lease::getStage() const
{
    return _stage ? _stage->getStage() : PXR_NS::UsdStageRefPtr();
}

std::vector<SceneProjectionCameras::Unresolved>
SceneQueryPool::Lease::getUnresolvedProjections() const
{
    return _stage ? _stage->getUnresolvedProjections() : std::vector<SceneProjectionCameras::Unresolved>();
}

LiveTextureSourceList
SceneQueryPool::Lease::getProjectionLensMaps() const
{
    return _stage ? _stage->getProjectionLensMaps() : LiveTextureSourceList();
}

std::vector<SceneLensMaps::Request>
SceneQueryPool::Lease::getPendingLensMaps() const
{
    return _stage ? _stage->getPendingLensMaps() : std::vector<SceneLensMaps::Request>();
}

U64
SceneQueryPool::Lease::getLoadEditCount() const
{
    return _stage ? _stage->getLoadEditCount() : 0;
}

void
SceneQueryPool::Lease::release()
{
    if (_pool && _stage) {
        _pool->giveBack(std::move(_stage));
    }
    _stage.reset();
    _pool = nullptr;
    // Last: the stage is back in the pool before a writer waiting on this reader may start.
    _read.reset();
}

SceneQueryPool&
SceneQueryPool::instance()
{
    // Leaked: the stages it holds must not be destroyed after OpenUSD's own statics.
    static SceneQueryPool* pool = new SceneQueryPool(std::max(2u, std::thread::hardware_concurrency()));

    return *pool;
}

SceneQueryPool::SceneQueryPool(std::size_t capacity)
    : _capacity(std::max<std::size_t>(1, capacity))
    , _numBuildsStarted(0)
    , _shuttingDown(false)
{
}

SceneQueryPool::~SceneQueryPool()
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _shuttingDown = true;
    }
    std::list<Worker> workers;
    {
        std::lock_guard<std::mutex> lock(_workersMutex);
        workers.swap(_workers);
    }
    for (Worker& worker : workers) {
        worker.thread.join();
    }
}

namespace {
const std::chrono::milliseconds kAbortPollInterval(10);

// What a stage includes, with every-payload sets made null so that they compare equal.
SceneLoadSetPtr
getIncluded(const SceneLoadSetPtr& loadSet)
{
    return (loadSet && !loadSet->getEntries().empty()) ? loadSet : SceneLoadSetPtr();
}

bool
isSameLoadSet(const SceneLoadSetPtr& a,
              const SceneLoadSetPtr& b)
{
    if (!a || !b) {
        return !a && !b;
    }

    return *a == *b;
}

std::unique_ptr<SceneStage>
makeStage(const SceneLoadSetPtr& loadSet)
{
    // A stage for a set composes no payload until the set is applied to it.
    std::unique_ptr<SceneStage> stage(new SceneStage(loadSet ? PXR_NS::UsdStage::LoadNone : PXR_NS::UsdStage::LoadAll));

    if (stage->isValid() && loadSet) {
        stage->applyLoadSet(SceneLoadSetPtr(std::make_shared<const SceneLoadSet>(SceneLoadSet::none())));
    }

    return stage;
}

const char* const kStageError = "Could not open a USD stage.";
} // anonymous namespace

struct SceneQueryPool::Build {
    ScenePayload payload;
    SceneLoadSetPtr loadSet;
    // The idle stage the worker starts from until it is done, then the built one for the waiter.
    std::unique_ptr<SceneStage> stage;
    std::string errorMessage;
    // Borrowers waiting on the build that have not aborted.
    int waiters = 0;
    bool done = false;
};

std::list<std::unique_ptr<SceneStage>>::iterator
SceneQueryPool::findClosestIdle(const ScenePayload& payload,
                                const SceneLoadSetPtr& loadSet,
                                bool* exact)
{
    std::list<std::unique_ptr<SceneStage>>::iterator best = _idle.end();
    std::size_t bestChanges = 0;
    std::size_t bestLength = 0;

    *exact = false;
    for (std::list<std::unique_ptr<SceneStage>>::iterator it = _idle.begin(); it != _idle.end(); ++it) {
        // A payload a set adds reads its files, so the load set counts before the stack.
        const SceneLoadSetPtr included = getIncluded((*it)->getAppliedLoadSet());
        const std::size_t changes = isSameLoadSet(included, loadSet) ? 0 : (1 + SceneLoadSet::getChangedPaths(included.get(), loadSet.get()).size());
        if ((changes == 0) && (*it)->getPayload().isSameStack(payload)) {
            best = it;
            *exact = true;
            break;
        }
        // Ties go to the most recently returned, which comes first.
        const std::size_t length = (*it)->getCommonBaseLength(payload);
        if ((best == _idle.end()) || (changes < bestChanges) || ((changes == bestChanges) && (length > bestLength))) {
            best = it;
            bestChanges = changes;
            bestLength = length;
        }
    }

    return best;
}

std::unique_ptr<SceneStage>
SceneQueryPool::takeIdle(std::list<std::unique_ptr<SceneStage>>::iterator it)
{
    std::unique_ptr<SceneStage> stage;

    if (it != _idle.end()) {
        stage = std::move(*it);
        _idle.erase(it);
    }

    return stage;
}

SceneQueryPool::Lease
SceneQueryPool::borrow(const ScenePayload& payload,
                       const SceneLoadSetPtr& requested,
                       std::string* errorMessage,
                       const std::function<bool()>& aborted)
{
    Lease lease;

    if (!SceneOps::checkUsdRuntime(errorMessage)) {
        return lease;
    }

    const SceneLoadSetPtr loadSet = getIncluded(requested);
    // Before the pool's mutex: a writer waiting for readers to drain blocks this, and must not
    // be waiting on a reader that waits on this mutex.
    lease._read.reset(new SceneWriteBarrier::ReadScope);
    lease._pool = this;
    std::shared_ptr<Build> build;
    bool startBuild = false;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        bool exact = false;
        const std::list<std::unique_ptr<SceneStage>>::iterator closest = findClosestIdle(payload, loadSet, &exact);
        if (!aborted || exact) {
            lease._stage = takeIdle(closest);
        } else {
            for (const std::shared_ptr<Build>& candidate : _building) {
                if ((candidate->waiters == 0) && candidate->payload.isSameStack(payload) && isSameLoadSet(candidate->loadSet, loadSet)) {
                    build = candidate;
                    break;
                }
            }
            if (!build) {
                build = std::make_shared<Build>();
                build->payload = payload;
                build->loadSet = loadSet;
                build->stage = takeIdle(closest);
                _building.push_back(build);
                ++_numBuildsStarted;
                startBuild = true;
            }
            ++build->waiters;
        }
    }

    if (build) {
        {
            // The worker takes its own ReadScope, which a writer pending on this thread's scope
            // would otherwise hold off for good.
            SceneWriteBarrier::WaitScope waiting;
            if (startBuild) {
                startWorker([this, build]() { runBuild(build); });
            }
            for (;;) {
                // Before the wait: a borrower aborted already must not sit out a poll interval.
                if (aborted()) {
                    std::lock_guard<std::mutex> lock(_mutex);
                    if (!build->done) {
                        --build->waiters;
                        lease._aborted = true;
                        break;
                    }
                }
                std::unique_lock<std::mutex> lock(_mutex);
                if (_buildDone.wait_for(lock, kAbortPollInterval, [&build]() { return build->done; })) {
                    lease._stage = std::move(build->stage);
                    if (!lease._stage && errorMessage) {
                        *errorMessage = build->errorMessage;
                    }
                    break;
                }
            }
        }
        if (!lease._stage) {
            lease.release();
        }

        return lease;
    }

    if (!lease._stage) {
        lease._stage = makeStage(loadSet);
    }
    if (!lease._stage->isValid()) {
        if (errorMessage) {
            *errorMessage = kStageError;
        }
        lease._stage.reset();
        lease.release();

        return lease;
    }
    // Outside the pool's mutex: a large resync must not hold up other borrowers.
    lease._stage->sync(payload);
    if (!isSameLoadSet(getIncluded(lease._stage->getAppliedLoadSet()), loadSet)) {
        // After the sync: the rules apply to the prims it composes.
        lease._stage->applyLoadSet(loadSet);
    }

    return lease;
}

void
SceneQueryPool::runBuild(const std::shared_ptr<Build>& build)
{
    SceneWriteBarrier::ReadScope read;
    // Only while the pool closes: an abandoned build otherwise finishes, so the stage is reused.
    const std::function<bool()> stop = [this, build]() {
        std::lock_guard<std::mutex> lock(_mutex);

        return _shuttingDown && (build->waiters == 0);
    };
    std::unique_ptr<SceneStage> stage = std::move(build->stage);
    bool stopped = false;

    if (!stage) {
        stage = makeStage(build->loadSet);
    }
    const bool valid = stage->isValid();
    if (valid) {
        stage->sync(build->payload, stop, &stopped);
        if (!stopped && !isSameLoadSet(getIncluded(stage->getAppliedLoadSet()), build->loadSet)) {
            stage->applyLoadSet(build->loadSet, stop, &stopped);
        }
    }

    std::unique_ptr<SceneStage> dropped;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        build->done = true;
        _building.remove(build);
        if (!valid || stopped) {
            build->errorMessage = valid ? "The scene query pool is shutting down." : kStageError;
            dropped = std::move(stage);
        } else if (build->waiters > 0) {
            build->stage = std::move(stage);
        } else {
            // Under the lock that takes it out of _building, so that it is always in one list or the other.
            dropped = pushIdle(std::move(stage));
        }
    }
    _buildDone.notify_all();
    // Destroyed outside the mutex: closing a stage can take a while.
    if (dropped) {
        SceneTeardown::release(std::move(dropped));
    }
}

void
SceneQueryPool::startWorker(const std::function<void()>& job)
{
    std::lock_guard<std::mutex> lock(_workersMutex);

    for (std::list<Worker>::iterator it = _workers.begin(); it != _workers.end();) {
        if (it->done->load()) {
            it->thread.join();
            it = _workers.erase(it);
        } else {
            ++it;
        }
    }
    const std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false);
    Worker worker;
    worker.done = done;
    worker.thread = std::thread([job, done]() {
        job();
        *done = true;
    });
    _workers.push_back(std::move(worker));
}

std::unique_ptr<SceneStage>
SceneQueryPool::pushIdle(std::unique_ptr<SceneStage> stage)
{
    std::unique_ptr<SceneStage> dropped;

    _idle.push_front(std::move(stage));
    if (_idle.size() > _capacity) {
        dropped = std::move(_idle.back());
        _idle.pop_back();
    }

    return dropped;
}

void
SceneQueryPool::giveBack(std::unique_ptr<SceneStage> stage)
{
    std::unique_ptr<SceneStage> dropped;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        dropped = pushIdle(std::move(stage));
    }
    // Destroyed outside the mutex: closing a stage can take a while.
    if (dropped) {
        SceneTeardown::release(std::move(dropped));
    }
}

void
SceneQueryPool::releaseIdle()
{
    std::list<std::unique_ptr<SceneStage>> dropped;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        dropped.swap(_idle);
    }
    if (!dropped.empty()) {
        SceneTeardown::release(std::move(dropped));
    }
}

std::size_t
SceneQueryPool::getNumIdle() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _idle.size();
}

std::size_t
SceneQueryPool::getCapacity() const
{
    return _capacity;
}

U64
SceneQueryPool::getNumBuildsStarted() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _numBuildsStarted;
}

std::size_t
SceneQueryPool::getNumBuilding() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _building.size();
}

namespace SceneCaches {
void
releaseIdleQueryStages()
{
    SceneQueryPool::instance().releaseIdle();
}
} // namespace SceneCaches

NATRON_NAMESPACE_EXIT
