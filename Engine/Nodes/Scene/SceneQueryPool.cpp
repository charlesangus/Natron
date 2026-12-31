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
#include <exception>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>

#include <pxr/usd/sdf/fileFormat.h>
#include <pxr/usd/sdf/layer.h>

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
    , _numBuildsStopped(0)
    , _generation(0)
    , _shuttingDown(false)
{
}

SceneQueryPool::~SceneQueryPool()
{
    stopBuilds(-1);
}

bool
SceneQueryPool::stopBuilds(int waitMs)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _shuttingDown = true;
    }
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, waitMs));
    std::lock_guard<std::mutex> lock(_workersMutex);
    for (std::list<Worker>::iterator it = _workers.begin(); it != _workers.end();) {
        while (!it->done->load() && ((waitMs < 0) || (std::chrono::steady_clock::now() < deadline))) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (it->done->load()) {
            it->thread.join();
            it = _workers.erase(it);
        } else {
            // Left running: the process pool is never destroyed, so the worker outlives no state of it.
            ++it;
        }
    }

    return _workers.empty();
}

namespace {
const std::chrono::milliseconds kAbortPollInterval(10);

// What a stage includes, with every-payload sets made null so that they compare equal.
SceneLoadSetPtr
getIncluded(const SceneLoadSetPtr& loadSet)
{
    return (loadSet && !loadSet->includesEverything()) ? loadSet : SceneLoadSetPtr();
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
makeStage(const ScenePayload& payload,
          const SceneLoadSetPtr& loadSet)
{
    // A stage for a set composes no payload until the set is applied to it, and no prim nor
    // muted layer its masks leave out; nor one the payload's stage configuration leaves out.
    const SceneLoadSetPtr config = SceneOps::getStageConfig(payload);
    const bool configLoadsSome = config && !config->getEntries().empty();
    const bool loadsSome = (loadSet && !loadSet->getEntries().empty()) || configLoadsSome;
    std::unique_ptr<SceneStage> stage(new SceneStage(loadsSome ? PXR_NS::UsdStage::LoadNone : PXR_NS::UsdStage::LoadAll));

    if (stage->isValid() && (loadSet || configLoadsSome)) {
        const std::vector<SceneLoadSet::Entry> rules = loadsSome ? SceneLoadSet::none().getEntries() : std::vector<SceneLoadSet::Entry>();
        stage->applyLoadSet(SceneLoadSetPtr(std::make_shared<const SceneLoadSet>(rules, loadSet ? loadSet->getMasks() : SceneLoadSet::Masks())));
    }

    return stage;
}

const char* const kStageError = "Could not open a USD stage.";
const char* const kBuildError = "Composing the scene failed.";
} // anonymous namespace

struct SceneQueryPool::Build {
    ScenePayload payload;
    SceneLoadSetPtr loadSet;
    // The idle stage the worker starts from until it is done, then the built one for the waiter.
    std::unique_ptr<SceneStage> stage;
    std::string errorMessage;
    // Borrowers waiting on the build that have not aborted.
    int waiters = 0;
    // The pool's generation when the build started.
    U64 generation = 0;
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
        const std::size_t changes = isSameLoadSet(included, loadSet) ? 0 : (1 + SceneLoadSet::getChangedPaths(included.get(), loadSet.get()).size() + SceneLoadSet::getMaskChangedPaths(included.get(), loadSet.get()).size());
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
    // Asked outside the pool's mutex: it can take a render's locks.
    const bool abortedOnEntry = aborted && aborted();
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
        // The same stack can differ in metadata or projections, whose sync would edit the stage here.
        const bool ready = exact && (*closest)->isSyncedTo(payload);
        if (!aborted || ready) {
            lease._stage = takeIdle(closest);
        } else if (abortedOnEntry) {
            lease._aborted = true;
        } else if (_shuttingDown) {
            lease._stage = takeIdle(closest);
        } else {
            for (const std::shared_ptr<Build>& candidate : _building) {
                if ((candidate->waiters == 0) && (candidate->generation == _generation) && candidate->payload.isSameStack(payload) && isSameLoadSet(candidate->loadSet, loadSet)) {
                    build = candidate;
                    break;
                }
            }
            if (!build) {
                build = std::make_shared<Build>();
                build->payload = payload;
                build->loadSet = loadSet;
                build->generation = _generation;
                build->stage = takeIdle(closest);
                _building.push_back(build);
                ++_numBuildsStarted;
                startBuild = true;
            }
            ++build->waiters;
        }
    }

    if (lease._aborted) {
        lease.release();

        return lease;
    }

    if (startBuild) {
        try {
            startWorker([this, build]() { runBuild(build); });
        } catch (const std::exception&) {
            // No thread to build on: no other borrower can have joined a build it waits on, so it
            // is taken back and synced here.
            std::lock_guard<std::mutex> lock(_mutex);
            _building.remove(build);
            --_numBuildsStarted;
            build->done = true;
            lease._stage = std::move(build->stage);
            build.reset();
        }
    }

    if (build) {
        {
            // The worker takes its own ReadScope, which a writer pending on this thread's scope
            // would otherwise hold off for good.
            SceneWriteBarrier::WaitScope waiting;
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
        lease._stage = makeStage(payload, loadSet);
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
    // Held until the stage is in a list: a writer that starts after it must see the stage.
    std::optional<SceneWriteBarrier::ReadScope> read;
    std::unique_ptr<SceneStage> stage = std::move(build->stage);
    bool stopped = false;
    bool valid = false;
    std::string failure;

    // An exception would otherwise leave the thread and end the process, and its waiters would wait for good.
    try {
        read.emplace();
        // An abandoned build otherwise finishes, so the stage is reused.
        const std::function<bool()> stop = [this, build]() {
            std::lock_guard<std::mutex> lock(_mutex);

            return _shuttingDown || ((build->generation != _generation) && (build->waiters == 0));
        };
        std::function<void()> hook;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            hook = _buildSyncHook;
        }
        // Opening a stage reads layers, which a build stopped already has no use for.
        if (stop()) {
            stopped = true;
        } else {
            if (!stage) {
                stage = makeStage(build->payload, build->loadSet);
            }
            valid = stage->isValid();
        }
        if (valid) {
            if (hook) {
                hook();
            }
            stage->sync(build->payload, stop, &stopped);
            if (!stopped && !isSameLoadSet(getIncluded(stage->getAppliedLoadSet()), build->loadSet)) {
                stage->applyLoadSet(build->loadSet, stop, &stopped);
            }
        }
    } catch (const std::exception& e) {
        failure = e.what();
        if (failure.empty()) {
            failure = kBuildError;
        }
    } catch (...) {
        failure = kBuildError;
    }

    std::unique_ptr<SceneStage> dropped;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        build->done = true;
        _building.remove(build);
        if (stopped && failure.empty()) {
            ++_numBuildsStopped;
        }
        if (!failure.empty() || !valid || stopped) {
            build->errorMessage = !failure.empty() ? failure : (stopped ? "The scene query pool is shutting down." : kStageError);
            dropped = std::move(stage);
        } else if (build->waiters > 0) {
            build->stage = std::move(stage);
        } else if (_shuttingDown || (build->generation != _generation)) {
            dropped = std::move(stage);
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

    {
        // Under _workersMutex: stopBuilds() holds it while it waits, so once it has returned no
        // worker can start that it did not wait for.
        std::lock_guard<std::mutex> poolLock(_mutex);
        if (_shuttingDown) {
            throw std::runtime_error("The scene query pool is shutting down.");
        }
    }
    for (std::list<Worker>::iterator it = _workers.begin(); it != _workers.end();) {
        if (it->done->load()) {
            it->thread.join();
            it = _workers.erase(it);
        } else {
            ++it;
        }
    }
    const std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false);
    // Listed before the thread starts, so that nothing can throw between its start and its listing.
    _workers.emplace_back();
    _workers.back().done = done;
    try {
        _workers.back().thread = std::thread([job, done]() {
            job();
            *done = true;
        });
    } catch (...) {
        _workers.pop_back();
        throw;
    }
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
        ++_generation;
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

U64
SceneQueryPool::getNumBuildsStopped() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _numBuildsStopped;
}

void
SceneQueryPool::setBuildSyncHookForTests(const std::function<void()>& hook)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _buildSyncHook = hook;
}

namespace {
bool
isOpenLayer(const std::string& path)
{
    // Find() promotes under the layer registry's lock and returns a weak handle. Promoting that
    // handle here would add a reference without the lock and revive a layer being destroyed, so
    // the handle is only tested, which reads its remnant. Layers opened with file format
    // arguments are not found by path alone.
    const PXR_NS::SdfLayerHandle layer = PXR_NS::SdfLayer::Find(path);

    return bool(layer);
}

bool
hasLayerFormat(const std::string& path)
{
    return bool(PXR_NS::SdfFileFormat::FindByExtension(path));
}
} // namespace

namespace SceneCaches {
void
releaseIdleQueryStages()
{
    SceneQueryPool::instance().releaseIdle();
}

bool
stopQueryBuilds(int waitMs)
{
    return SceneQueryPool::instance().stopBuilds(waitMs);
}

void
appendOpenFileLayerPaths(const std::vector<std::string>& files,
                         const std::vector<std::pair<std::string, std::vector<std::string>>>& sequences,
                         std::vector<std::string>* paths)
{
    std::set<std::string> checked;
    std::set<std::string> open;
    for (const std::string& file : files) {
        checked.insert(file);
        if (!file.empty() && hasLayerFormat(file) && isOpenLayer(file)) {
            paths->push_back(file);
            open.insert(file);
        }
    }
    for (const std::pair<std::string, std::vector<std::string>>& sequence : sequences) {
        if (sequence.first.empty() || !hasLayerFormat(sequence.first)) {
            continue;
        }
        for (const std::string& member : sequence.second) {
            // Members are normally stamped files of their own, already looked up above.
            const bool isOpen = (checked.count(member) != 0) ? (open.count(member) != 0)
                                                             : (!member.empty() && isOpenLayer(member));
            if (isOpen) {
                paths->push_back(sequence.first);
                break;
            }
        }
    }
}
} // namespace SceneCaches

NATRON_NAMESPACE_EXIT
