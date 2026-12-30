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

#include "CurveNetCookScheduler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QTimer>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/PoolQueueWait.h"
#include "Engine/Project.h"
#include "Engine/RenderScheduler.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// How many running cooks of a node may be cancelled for a hash that was cooked for before.
const int kMaxRepeatedRestarts = 4;

// Times a hash has to fail, with the node marked during the cook, before the failure stands.
const int kFailuresToStand = 2;

const std::size_t kMaxFailuresKept = 256;

const double kProgressStep = 0.01;

const std::chrono::milliseconds kProgressTaskDelay(500);
const int kProgressPollMs = 100;

// Where a dependent waits for a job that is not one of its inputs, so gets no set from it.
const std::size_t kNotAnInput = std::numeric_limits<std::size_t>::max();

// A cook over many curves may warn about each; the node shows the first ones.
const std::size_t kMaxWarningsKept = 16;

// A node of a strided view's own cook holds at most this many times the samples its view shows,
// and never fewer than kMinStridedSamples, whatever frames the nodes below it read.
const double kStridedSamplesPerShown = 2.;
const double kMinStridedSamples = 1024.;

// Brings the main thread back, once for any number of posts since the last time.
struct Mailbox {
    QObject context;
    std::atomic<bool> posted { false };
    std::function<void()> deliver;

    void post()
    {
        if (posted.exchange(true)) {
            return;
        }
        QMetaObject::invokeMethod(&context, [this]() {
            posted.store(false);
            // The delivery may destroy this mailbox.
            const std::function<void()> call = deliver;
            call(); }, Qt::QueuedConnection);
    }
};

enum class Phase {
    Waiting,
    Queued,
    Cooking,
    Finished,
};

enum class Outcome {
    Cooked,
    Failed,
    Cancelled,
    UpstreamFailed,
};

struct Job {
    // Set before the job is shared.
    CurveNetCookable* node = nullptr;
    CurveNetCookSettings settings;
    Mailbox* mailbox = nullptr; //< valid until the job is Finished

    const std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    std::atomic<double> progress { 0. };

    // The distinct warnings of the cook, in the order they came. Under warningsLock until the job
    // is Finished.
    std::mutex warningsLock;
    std::vector<std::string> warnings;

    // Under JobTable::mutex.
    Phase phase = Phase::Waiting;
    std::chrono::steady_clock::time_point cookingSince;
    std::vector<CurveNetSampleSetConstPtr> inputs;
    std::size_t missingInputs = 0;
    // Has cook dependencies: the main thread submits it, never the worker finishing the last one.
    bool awaitsPublish = false;
    std::vector<std::pair<std::weak_ptr<Job>, std::size_t>> dependents;
    Outcome outcome = Outcome::Cancelled;
    CurveNetSampleSetConstPtr result;
    std::string error;
};

typedef std::shared_ptr<Job> JobPtr;

struct JobTable {
    std::mutex mutex;
    std::condition_variable finished;
    std::vector<JobPtr> unfinished;
};

JobTable&
jobTable()
{
    // Never destroyed: pool threads may outlive the statics.
    static JobTable* table = new JobTable;

    return *table;
}

// Under the table's mutex. Posting under it too means that whoever saw the job Finished knows its
// mailbox is not used from then on. Jobs that became ready are added to *ready, to submit unlocked.
void
finishLocked(const JobPtr& job,
             Outcome outcome,
             std::vector<JobPtr>* ready)
{
    JobTable& table = jobTable();
    std::vector<std::pair<JobPtr, Outcome>> finishing = { { job, outcome } };

    while (!finishing.empty()) {
        const JobPtr current = finishing.back().first;
        current->outcome = finishing.back().second;
        finishing.pop_back();
        if (current->phase == Phase::Finished) {
            continue;
        }
        current->phase = Phase::Finished;
        table.unfinished.erase(std::remove(table.unfinished.begin(), table.unfinished.end(), current), table.unfinished.end());
        for (const std::pair<std::weak_ptr<Job>, std::size_t>& entry : current->dependents) {
            const JobPtr dependent = entry.first.lock();
            if (!dependent || (dependent->phase != Phase::Waiting)) {
                continue;
            }
            if (current->outcome != Outcome::Cooked) {
                finishing.push_back({ dependent, Outcome::UpstreamFailed });
                continue;
            }
            if (entry.second != kNotAnInput) {
                dependent->inputs[entry.second] = current->result;
            }
            if ((--dependent->missingInputs == 0) && !dependent->awaitsPublish) {
                dependent->phase = Phase::Queued;
                ready->push_back(dependent);
            }
        }
        current->dependents.clear();
        current->mailbox->post();
    }
    table.finished.notify_all();
}

void runJob(const JobPtr& job);

void
submit(const std::vector<JobPtr>& jobs)
{
    const int priority = RenderScheduler::runnablePriority(RenderScheduler::Priority::Interactive) + 1;

    for (const JobPtr& job : jobs) {
        PoolQueueWait::startOnGlobalPool(PoolQueueWait::eClassCurveNetCook, [job]() { runJob(job); }, priority);
    }
}

void
runJob(const JobPtr& job)
{
    JobTable& table = jobTable();
    std::vector<CurveNetSampleSetConstPtr> inputs;
    {
        std::lock_guard<std::mutex> lock(table.mutex);
        if (job->phase != Phase::Queued) {
            return;
        }
        job->phase = Phase::Cooking;
        job->cookingSince = std::chrono::steady_clock::now();
        inputs.swap(job->inputs);
    }

    CurveNetSampleSetConstPtr result;
    std::string error;
    try {
        Job* const raw = job.get();
        const auto progress = [raw](double fraction) {
            if (fraction >= raw->progress.load(std::memory_order_relaxed) + kProgressStep) {
                raw->progress.store(fraction, std::memory_order_relaxed);
                raw->mailbox->post();
            }
        };
        const auto warning = [raw](const std::string& text) {
            std::lock_guard<std::mutex> lock(raw->warningsLock);
            if ((raw->warnings.size() < kMaxWarningsKept) && (std::find(raw->warnings.begin(), raw->warnings.end(), text) == raw->warnings.end())) {
                raw->warnings.push_back(text);
            }
        };
        const CurveNetCookContext context(job->settings, std::move(inputs), job->cancelled, progress, warning);
        const std::shared_ptr<CurveNetSampleSet> set = std::make_shared<CurveNetSampleSet>();
        if (job->node->cook(context, set.get(), &error)) {
            result = set;
        } else if (error.empty()) {
            error = "The curves could not be computed";
        }
    } catch (const std::bad_alloc&) {
        error = "Not enough memory to compute the curves";
    } catch (const std::exception& e) {
        error = std::string("The curves could not be computed: ") + e.what();
    } catch (...) {
        error = "The curves could not be computed";
    }
    // Before the job is Finished: what the thread keeps of the node must go while the node is held.
    appPTR->getAppTLS()->cleanupTLSForThread();

    std::vector<JobPtr> ready;
    {
        std::lock_guard<std::mutex> lock(table.mutex);
        Outcome outcome = result ? Outcome::Cooked : Outcome::Failed;
        if (job->cancelled->load()) {
            outcome = Outcome::Cancelled;
        }
        job->result = result;
        job->error = error;
        finishLocked(job, outcome, &ready);
    }
    submit(ready);
}

void
cancelJobs(const std::vector<JobPtr>& jobs)
{
    if (jobs.empty()) {
        return;
    }
    for (const JobPtr& job : jobs) {
        job->cancelled->store(true);
    }
    std::vector<JobPtr> ready;
    std::lock_guard<std::mutex> lock(jobTable().mutex);
    for (const JobPtr& job : jobs) {
        if ((job->phase == Phase::Waiting) || (job->phase == Phase::Queued)) {
            finishLocked(job, Outcome::Cancelled, &ready);
        }
    }
}

void
waitForJobs(const std::vector<JobPtr>& jobs)
{
    if (jobs.empty()) {
        return;
    }
    JobTable& table = jobTable();
    const PythonUnlockedWhileWaiting pythonUnlocked;
    std::unique_lock<std::mutex> lock(table.mutex);
    table.finished.wait(lock, [&jobs]() {
        return std::all_of(jobs.begin(), jobs.end(), [](const JobPtr& job) { return job->phase == Phase::Finished; });
    });
}

Phase
phaseOf(const JobPtr& job)
{
    std::lock_guard<std::mutex> lock(jobTable().mutex);

    return job->phase;
}

struct Task {
    NodePtr node;
    EffectInstancePtr effect;
    JobPtr job;
    U64 key = 0;
    U64 hash = 0; //< the content hash, which key extends when the frames asked of the node count
    U64 marks = 0;
    double laneKey = 1.; //< of the lane it cooks for
    U64 pass = 0; //< the last refresh that wanted it
    bool retired = false;
    bool leftRunning = false; //< kept for a hash it no longer matches
    bool collected = false; //< finished, and its outcome taken by the main thread
    bool published = false; //< collected, and its set cached under the hash it was cooked for
    bool shown = false; //< collected unpublished, its set shown through edits that kept coming
    bool againstShown = false; //< submitted against a dependency's shown set, so its own is only shown
    std::vector<std::shared_ptr<Task>> awaited; //< of the cook dependencies, until it is submitted
};

typedef std::shared_ptr<Task> TaskPtr;

// A dependency may hold the last reference to a deleted node, so its tasks go to a list the
// caller keeps until it has left its loop over the tasks.
static void
releaseAwaited(Task& task,
               std::vector<TaskPtr>& released)
{
    released.insert(released.end(), task.awaited.begin(), task.awaited.end());
    task.awaited.clear();
}

struct Failure {
    std::string error;
    int count = 0;
    bool stands = false;
};

struct Record {
    NodeWPtr node;
    TaskPtr task;
    CurveNetSampleSetConstPtr set;
    U64 setKey = 0;
    U64 setHash = 0; //< the content hash set was cooked for, 0 when that is not known
    // The warnings of the cook that made set, joined; empty for a set from elsewhere.
    std::string setWarning;
    std::map<U64, Failure> failures;

    // The hashes cooked for since the last good set, and the running cooks cancelled for one of
    // them coming back.
    std::vector<U64> recentKeys;
    int restarts = 0;

    std::string error;
    U64 errorHash = 0; //< the content hash error stands for
    bool cancelled = false; //< a user cancel stands for it, or for a node it reads or depends on
    U64 cancelledHash = 0;
    std::string cancelledNode;
    std::string message; //< the one posted on the node
    MessageTypeEnum messageType = eMessageTypeError;
    std::string wantedMessage;
    MessageTypeEnum wantedMessageType = eMessageTypeError;
    bool cooking = false;
    bool subscribed = false;
    U64 pass = 0;
};

struct Resolved {
    enum Kind {
        eAbsent, //< no curve node there: reads as an unconnected input
        eReady,
        eCooking,
        eBlocked, //< nothing to join yet; a later refresh finds more
        eFailed,
        eCancelled, //< a user cancel stands for failedNode
    };

    Kind kind = eAbsent;
    bool launched = false; //< whether it was allowed to start cooks
    CurveNetSampleSetConstPtr set;
    TaskPtr task;
    TaskPtr leftRunning; //< blocking it: a cook left running for a hash it no longer matches
    std::string error;
    NodePtr failedNode; //< or the node whose user cancel stands
};

bool
isSamePublished(const CurveNetCookScheduler::Published& a,
                const CurveNetCookScheduler::Published& b)
{
    return (a.set == b.set) && (a.hash == b.hash) && (a.viewSet == b.viewSet) && (a.cooking == b.cooking) && (a.progress == b.progress) && (a.error == b.error) && (a.errorHash == b.errorHash) && (a.cancelled == b.cancelled) && (a.cancelledHash == b.cancelledHash) && (a.cancelledNode == b.cancelledNode);
}

CurveNetCookable*
curveNetNodeOf(const EffectInstancePtr& effect)
{
    return dynamic_cast<CurveNetCookable*>(effect.get());
}

U64
mixedKey(U64 key,
         double value)
{
    U64 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    U64 x = key ^ (bits + 0x9e3779b97f4a7c15ULL + (key << 6) + (key >> 2));
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;

    return x ^ (x >> 31);
}

U64
demandKey(U64 hash,
          const CurveNetDemand& demand)
{
    const U64 key = mixedKey(mixedKey(hash, demand.startFrame), demand.endFrame);

    return demand.isStrided() ? mixedKey(key, demand.step) : key;
}

// The step raised by powers of two until the demand holds at most budget samples.
CurveNetDemand
withinSamples(const CurveNetDemand& demand,
              double budget)
{
    if (demand.isEmpty() || !(budget > 0.)) {
        return demand;
    }
    const double samples = (demand.endFrame - demand.startFrame) / demand.step;
    if (!(samples > budget)) {
        return demand;
    }
    const double factor = std::exp2(std::ceil(std::log2(samples / budget)));

    return std::isfinite(factor) ? demand.strided(demand.step * factor) : demand;
}

std::string
joinedWarnings(const std::vector<std::string>& warnings)
{
    std::string joined;

    for (const std::string& warning : warnings) {
        joined += (joined.empty() ? std::string() : std::string("\n")) + warning;
    }

    return joined;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

struct CurveNetCookScheduler::Implementation
    : public std::enable_shared_from_this<CurveNetCookScheduler::Implementation> {
    struct Subscriber {
        U64 id = 0;
        NodeWPtr node;
        Callback callback;
        Published last;
        CurveNetDemand extraDemand;
        double laneKey = 1.; //< of the lane that cooks extraDemand, as the last refresh found
        bool active = true;
        std::vector<QMetaObject::Connection> connections;
    };

    typedef std::shared_ptr<Subscriber> SubscriberPtr;

    // What the demand pass of a refresh found for a node.
    struct Demand {
        CurveNetDemand frames;
        // The cook depends on the frames asked of the node.
        bool sensitive = false;
        // The lowest and highest sample rates the node's curves may have.
        double minimumRate = 24.;
        double maximumRate = 24.;
        // In a view's own lane, what the nodes whose cooks are shared with the exact lane ask of
        // this one; it then reads only that, at every frame.
        bool pinned = false;
        CurveNetDemand pinnedFrames;
    };

    // The cooks of one kind of demand, by key: 1 for the exact lane, which cooks every frame of the
    // project range and of the views next to it and is what nodes show and lookup() finds; the step
    // for the views of each step above 1; kApartLaneKey for the views that ask for every frame far
    // from the project range, which the exact lane would otherwise cook every frame between for.
    // Only the subscriptions whose views a lane cooks see its sets.
    struct Lane {
        double key = 1.;
        double step = 1.;
        double sampleBudget = 0.; //< of each node, for a strided lane
        std::map<const Node*, Record> records;
        std::map<const Node*, Resolved> resolved; //< by the refresh in progress
        std::map<const Node*, Demand> demands; //< by the refresh in progress
    };

    static constexpr double kApartLaneKey = 0.;

    static bool isInLane(const Subscriber& subscriber,
                         double key)
    {
        return (key == 1.) || (subscriber.laneKey == key);
    }

    static double laneKeyOf(const CurveNetDemand& view,
                            const CurveNetDemand& projectRange)
    {
        if (!isCookedApart(view, projectRange)) {
            return 1.;
        }

        return view.isStrided() ? view.step : kApartLaneKey;
    }

    Implementation(AppInstance* app_,
                   CurveNetCache* cache_)
        : app(app_)
        , cache(cache_)
    {
        mailbox.deliver = [this]() { deliver(); };
        lanes[1.].step = 1.;
        progressTimer.setInterval(kProgressPollMs);
        QObject::connect(&progressTimer, &QTimer::timeout, &mailbox.context, [this]() { onProgressTimer(); });
    }

    Lane& exactLane() { return lanes[1.]; }

    const Lane& exactLane() const { return lanes.find(1.)->second; }

    const Record* recordIn(double step,
                           const Node* node) const
    {
        const std::map<double, Lane>::const_iterator found = lanes.find(step);
        if (found == lanes.end()) {
            return nullptr;
        }
        const std::map<const Node*, Record>::const_iterator record = found->second.records.find(node);

        return (record == found->second.records.end()) ? nullptr : &record->second;
    }

    Record* taskRecord(const TaskPtr& task)
    {
        const std::map<double, Lane>::iterator found = lanes.find(task->laneKey);
        if (found == lanes.end()) {
            return nullptr;
        }
        const std::map<const Node*, Record>::iterator record = found->second.records.find(task->node.get());

        return ((record != found->second.records.end()) && (record->second.task == task)) ? &record->second : nullptr;
    }

    bool isClosing() const
    {
        const ProjectPtr project = app->getProject();

        return !project || project->isProjectClosing();
    }

    void requestRefresh()
    {
        dirty = true;
        mailbox.post();
    }

    void deliver();
    void refresh();
    void computeDemands();
    U64 keyOf(const Node* node, U64 hash) const;
    CurveNetDemand demandOf(const Node* node) const;
    SubscriberPtr subscriberOf(U64 id) const;
    void collectFinished();
    void submitPublishedDependents();
    void retireUnwanted();
    void updateMessages(const std::vector<Record>& dropped);
    void notify();

    Resolved resolve(const NodePtr& node, bool launch);
    Resolved resolveDependency(const NodePtr& node, bool launch);
    Resolved resolveCurveNetNode(const NodePtr& node, const EffectInstancePtr& effect, Record* record, bool launch);
    Resolved passInputThrough(const NodePtr& node, Record* record, U64 marks, U64 hash, U64 key, bool launch);
    Resolved launchTask(const NodePtr& node, const EffectInstancePtr& effect, Record* record, U64 marks, U64 hash, U64 key, const std::vector<Resolved>& inputs, const std::vector<Resolved>& dependencies);
    void cancelByUser(const NodePtr& node);
    void dropUnwantedCancels();
    void onProgressTimer();
    void updateProgressTasks();
    void armProgressTimer();
    void endProgressTasks();
    void progressStart(const NodePtr& node, const std::string& message);
    bool progressUpdate(const NodePtr& node, double progress);
    void progressEnd(const NodePtr& node);
    void noteFailure(Record* record, U64 key, const std::string& error, bool marked);
    Published published(const NodePtr& node) const;
    Published publishedFor(const Subscriber& subscriber) const;
    std::vector<JobPtr> allJobs() const;
    void cancelAllAndWait();
    void shutdown();
    void unsubscribe(U64 id);

    AppInstance* const app;
    CurveNetCache* cache;
    Mailbox mailbox;
    std::unique_ptr<Node::HashMarkObserver> observer;
    std::vector<SubscriberPtr> subscribers;
    U64 lastId = 0;
    std::map<double, Lane> lanes; //< by key, the exact one always there
    Lane* lane = nullptr; //< the one the refresh in progress resolves
    std::vector<TaskPtr> tasks;

    // The content hash a user cancel of each node stands for.
    struct UserCancel {
        NodeWPtr node;
        U64 hash = 0;
    };
    std::map<const Node*, UserCancel> userCancels;

    std::map<const Node*, NodeWPtr> progressShown;
    ProgressSink progressSink;
    QTimer progressTimer;
    bool updatingProgress = false;

    U64 pass = 0;
    bool dirty = false;
    bool refreshing = false;
    bool stopped = false;
};

void
CurveNetCookScheduler::Implementation::deliver()
{
    // A callback may destroy the scheduler.
    const std::shared_ptr<Implementation> self = shared_from_this();

    if (stopped) {
        return;
    }
    if (refreshing) {
        requestRefresh();

        return;
    }
    const bool anyFinished = std::any_of(tasks.begin(), tasks.end(), [](const TaskPtr& task) { return phaseOf(task->job) == Phase::Finished; });
    if (dirty || anyFinished) {
        refresh();
    }
    notify();
    submitPublishedDependents();
    updateProgressTasks();
}

void
CurveNetCookScheduler::Implementation::refresh()
{
    if (refreshing || stopped) {
        dirty = true;

        return;
    }
    dirty = false;
    refreshing = true;
    collectFinished();
    if (isClosing()) {
        // The nodes are about to go, and closing marks every hash once it is over.
        refreshing = false;

        return;
    }
    ++pass;
    const ProjectPtr project = app->getProject();
    double projectStart = 1., projectEnd = 1.;
    if (project) {
        project->getFrameRange(&projectStart, &projectEnd);
    }
    std::set<double> keys = { 1. };
    for (const SubscriberPtr& subscriber : subscribers) {
        subscriber->laneKey = laneKeyOf(subscriber->extraDemand, CurveNetDemand::frames(projectStart, projectEnd));
        keys.insert(subscriber->laneKey);
    }
    // The exact lane first, and its resolutions kept until the others are done: every lane cooks
    // the dependencies of its nodes there.
    std::vector<double> order = { 1. };
    for (const double key : keys) {
        if (key != 1.) {
            order.push_back(key);
        }
    }
    for (const double key : order) {
        lane = &lanes[key];
        lane->key = key;
        lane->step = (key > 1.) ? key : 1.;
        lane->resolved.clear();
        computeDemands();
        for (const SubscriberPtr& subscriber : subscribers) {
            const NodePtr node = subscriber->node.lock();
            if (!node || !isInLane(*subscriber, key)) {
                continue;
            }
            resolve(node, true);
            const std::map<const Node*, Record>::iterator found = lane->records.find(node.get());
            if (found != lane->records.end()) {
                found->second.subscribed = true;
            }
        }
        if (key != 1.) {
            lane->resolved.clear();
        }
    }
    exactLane().resolved.clear();
    lane = nullptr;

    std::vector<Record> dropped;
    for (std::map<double, Lane>::iterator laneIt = lanes.begin(); laneIt != lanes.end();) {
        std::map<const Node*, Record>& records = laneIt->second.records;
        for (std::map<const Node*, Record>::iterator it = records.begin(); it != records.end();) {
            if (it->second.pass != pass) {
                // Only the exact lane posts messages on the nodes.
                if (laneIt->first == 1.) {
                    dropped.push_back(std::move(it->second));
                }
                it = records.erase(it);
                continue;
            }
            if (!it->second.subscribed && (it->second.cooking || !it->second.error.empty())) {
                // Nobody shows this older set. A current one stays until it is no longer an input of
                // unfinished work: under a small budget, siblings evicting each other would recook for ever.
                it->second.set.reset();
                it->second.setHash = 0;
            }
            ++it;
        }
        if ((laneIt->first != 1.) && records.empty() && !keys.count(laneIt->first)) {
            laneIt = lanes.erase(laneIt);
        } else {
            ++laneIt;
        }
    }
    dropUnwantedCancels();
    retireUnwanted();
    updateMessages(dropped);
    armProgressTimer();
    refreshing = false;
}

void
CurveNetCookScheduler::Implementation::computeDemands()
{
    std::map<const Node*, Demand>& demands = lane->demands;
    demands.clear();
    const ProjectPtr project = app->getProject();
    if (!project) {
        return;
    }
    double projectStart = 1., projectEnd = 1.;
    project->getFrameRange(&projectStart, &projectEnd);
    const double fps = project->getProjectFrameRate();

    struct Visit {
        const Node* node = nullptr;
        CurveNetCookable* cookable = nullptr;
        bool passThrough = false;
        bool hasSettings = false;
        CurveNetCookSettings settings;
        std::vector<std::pair<int, const Node*>> inputs;
    };
    // Inputs before the nodes that read them, so that walking it backwards visits a node only
    // once everything it feeds has added to what is asked of it.
    std::vector<Visit> order;
    const bool apart = lane->key != 1.;
    // Only the exact lane cooks them, for the project range.
    std::vector<const Node*> dependencies;

    std::function<void(const NodePtr&)> visit = [&](const NodePtr& node) {
        if (!node || !node->isActivated() || node->isBeingDestroyed() || demands.count(node.get())) {
            return;
        }
        CurveNetCookable* const cookable = curveNetNodeOf(node->getEffectInstance());
        if (!cookable) {
            return;
        }
        // Ends the walk should the inputs ever lead back here.
        demands[node.get()] = Demand();

        Visit current;
        current.node = node.get();
        current.cookable = cookable;
        current.passThrough = cookable->passesFirstInputThrough();
        if (!current.passThrough) {
            current.hasSettings = cookable->resolveCookSettings(&current.settings, nullptr);
        }
        const int inputCount = current.passThrough ? std::min(1, node->getNInputs()) : node->getNInputs();
        for (int i = 0; i < inputCount; ++i) {
            const NodePtr input = networkInputOf(*node, i);
            visit(input);
            if (input && demands.count(input.get())) {
                current.inputs.push_back(std::make_pair(i, input.get()));
            }
        }
        if (!apart && !current.passThrough) {
            std::vector<NodePtr> needed;
            cookable->appendCookDependencies(&needed);
            for (const NodePtr& dependency : needed) {
                visit(dependency);
                if (dependency && demands.count(dependency.get())) {
                    dependencies.push_back(dependency.get());
                }
            }
        }

        Demand demand;
        bool anyInput = false, inputSensitive = false;
        double lowestRate = fps, highestRate = fps;
        for (const std::pair<int, const Node*>& input : current.inputs) {
            const Demand& upstream = demands[input.second];
            lowestRate = anyInput ? std::min(lowestRate, upstream.minimumRate) : upstream.minimumRate;
            highestRate = anyInput ? std::max(highestRate, upstream.maximumRate) : upstream.maximumRate;
            anyInput = true;
            inputSensitive = inputSensitive || upstream.sensitive;
        }
        // A generator reads its input's curves at its own sample frames too.
        const bool ownCurves = current.hasSettings && (current.settings.unbounded || current.settings.ownRange);
        demand.minimumRate = ownCurves ? current.settings.sampleRate : lowestRate;
        demand.maximumRate = ownCurves ? current.settings.sampleRate : highestRate;
        if (current.passThrough) {
            demand.sensitive = inputSensitive;
        } else if (current.hasSettings) {
            demand.sensitive = current.settings.unbounded || (!current.settings.ownRange && inputSensitive);
        } else {
            // Settings that resolve by the time it cooks may make it unbounded, so its key tells
            // apart the frames asked of it rather than share one set between them.
            demand.sensitive = true;
        }
        demands[node.get()] = demand;
        order.push_back(std::move(current));
    };
    for (const SubscriberPtr& subscriber : subscribers) {
        if (isInLane(*subscriber, lane->key)) {
            visit(subscriber->node.lock());
        }
    }

    const CurveNetDemand projectRange = CurveNetDemand::frames(projectStart, projectEnd);
    lane->sampleBudget = 0.;
    for (const SubscriberPtr& subscriber : subscribers) {
        const NodePtr node = subscriber->node.lock();
        const std::map<const Node*, Demand>::iterator found = node ? demands.find(node.get()) : demands.end();
        if ((found == demands.end()) || !isInLane(*subscriber, lane->key)) {
            continue;
        }
        if (apart) {
            const CurveNetDemand& view = subscriber->extraDemand;
            found->second.frames = found->second.frames.united(view);
            lane->sampleBudget = std::max(lane->sampleBudget, std::max(kMinStridedSamples, kStridedSamplesPerShown * (view.endFrame - view.startFrame) / view.step));
        } else {
            found->second.frames = found->second.frames.united(projectRange);
            if (subscriber->laneKey == 1.) {
                found->second.frames = found->second.frames.united(subscriber->extraDemand);
            }
        }
    }
    for (const Node* dependency : dependencies) {
        Demand& demand = demands[dependency];
        demand.frames = demand.frames.united(projectRange);
    }
    for (std::vector<Visit>::const_reverse_iterator it = order.rbegin(); it != order.rend(); ++it) {
        // In a strided lane, a node reading far more frames than it is asked for, as one that
        // integrates from the project start does, reads them at a coarser step, so that a wide
        // view's cook stays as cheap at any zoom. A lane whose views show every frame reads every
        // frame, however far from the project range, since a history read at a coarser step would
        // change the values shown at each frame.
        Demand& own = demands[it->node];
        if (apart && own.pinned) {
            // Its set, or that of a node shared with the exact lane above it, would not hold every
            // frame the shared cook needs, under a key that does not tell the two apart.
            own.frames = own.pinnedFrames;
        } else if (apart && own.sensitive && (lane->step > 1.)) {
            own.frames = withinSamples(own.frames, lane->sampleBudget);
        }
        const CurveNetDemand output = own.frames;
        if (output.isEmpty()) {
            continue;
        }
        const bool exactInputs = apart && (own.pinned || !own.sensitive);
        for (const std::pair<int, const Node*>& input : it->inputs) {
            Demand& upstream = demands[input.second];
            CurveNetDemandContext context;
            context.settings = it->hasSettings ? &it->settings : nullptr;
            context.fps = fps;
            context.projectStartFrame = projectStart;
            context.projectEndFrame = projectEnd;
            context.inputMinimumRate = upstream.minimumRate;
            context.inputMaximumRate = upstream.maximumRate;
            const CurveNetDemand asked = it->passThrough ? output : it->cookable->inputDemand(output, input.first, context).strided(output.step);
            if (exactInputs) {
                upstream.pinned = true;
                upstream.pinnedFrames = upstream.pinnedFrames.united(asked.strided(1.));
            } else {
                upstream.frames = upstream.frames.united(asked);
            }
        }
    }
} // CurveNetCookScheduler::Implementation::computeDemands

U64
CurveNetCookScheduler::Implementation::keyOf(const Node* node,
                                             U64 hash) const
{
    const std::map<const Node*, Demand>::const_iterator found = lane->demands.find(node);
    if ((found == lane->demands.end()) || !found->second.sensitive || found->second.frames.isEmpty()) {
        return hash;
    }

    return demandKey(hash, found->second.frames);
}

CurveNetDemand
CurveNetCookScheduler::Implementation::demandOf(const Node* node) const
{
    const std::map<const Node*, Demand>::const_iterator found = lane->demands.find(node);

    return (found == lane->demands.end()) ? CurveNetDemand() : found->second.frames;
}

CurveNetCookScheduler::Implementation::SubscriberPtr
CurveNetCookScheduler::Implementation::subscriberOf(U64 id) const
{
    const std::vector<SubscriberPtr>::const_iterator found = std::find_if(subscribers.begin(), subscribers.end(), [id](const SubscriberPtr& subscriber) { return subscriber->id == id; });

    return (found == subscribers.end()) ? SubscriberPtr() : *found;
}

void
CurveNetCookScheduler::Implementation::collectFinished()
{
    // Released last, outside the loop: a node may go with its task.
    std::vector<TaskPtr> released;
    std::vector<TaskPtr> finished;

    for (std::vector<TaskPtr>::iterator it = tasks.begin(); it != tasks.end();) {
        if (phaseOf((*it)->job) != Phase::Finished) {
            ++it;
            continue;
        }
        finished.push_back(*it);
        it = tasks.erase(it);
    }
    for (const TaskPtr& task : finished) {
        // Nothing writes to a Finished job, so it is read without the lock.
        const Job& job = *task->job;
        const bool marked = task->node->getHashMarkCount() != task->marks;
        Record* const record = taskRecord(task);
        task->collected = true;
        releaseAwaited(*task, released);
        if (record) {
            record->task.reset();
        }
        if (job.outcome == Outcome::Cooked) {
            if (!marked && !task->againstShown) {
                task->published = true;
                // What lookup() finds under the content hash alone holds every frame it was cooked for.
                if ((task->hash != task->key) && (task->laneKey == 1.)) {
                    cache->insert(task->hash, job.result);
                }
                cache->insert(task->key, job.result);
                if (record) {
                    record->set = job.result;
                    record->setKey = task->key;
                    record->setHash = task->hash;
                    record->setWarning = joinedWarnings(job.warnings);
                    record->restarts = 0;
                }
            } else if (record && task->leftRunning) {
                // Edits that keep coming would otherwise show nothing at all. It may be older than
                // the hash, so it is shown but never found again by one, and the restarts still
                // count: the next cook is left running at once rather than cancelled.
                task->shown = true;
                record->set = job.result;
                record->setKey = 0;
                record->setHash = 0;
                record->setWarning = joinedWarnings(job.warnings);
            }
        } else if ((job.outcome == Outcome::Failed) && record) {
            noteFailure(record, task->key, job.error, marked || task->againstShown);
        }
    }
}

void
CurveNetCookScheduler::Implementation::submitPublishedDependents()
{
    std::vector<TaskPtr> waiting;
    {
        std::lock_guard<std::mutex> lock(jobTable().mutex);
        for (const TaskPtr& task : tasks) {
            if (!task->awaited.empty() && !task->retired && (task->job->phase == Phase::Waiting) && (task->job->missingInputs == 0)) {
                waiting.push_back(task);
            }
        }
    }

    std::vector<TaskPtr> released;
    std::vector<JobPtr> superseded;
    std::vector<JobPtr> ready;
    for (const TaskPtr& task : waiting) {
        bool collected = true;
        bool unpublished = false;
        bool shownOnly = false;
        for (const TaskPtr& awaited : task->awaited) {
            collected = collected && awaited->collected;
            if (awaited->collected && !awaited->published) {
                shownOnly = shownOnly || awaited->shown;
                unpublished = unpublished || !awaited->shown;
            }
        }
        if (!collected) {
            continue;
        }
        // Outside the table's mutex, which is never held while calling out of this file. A node
        // whose hash moved, as it does when a knob takes a dependency's new set, is cooked again
        // by the next refresh, which finds that set published. A set shown through edits that keep
        // coming is never published while they go on, so the node cooks against it now and its
        // result is shown the same way.
        if (unpublished || (!shownOnly && (task->node->getContentHash() != task->hash))) {
            task->retired = true;
            releaseAwaited(*task, released);
            superseded.push_back(task->job);
            if (Record* const record = taskRecord(task)) {
                record->task.reset();
            }
            continue;
        }
        releaseAwaited(*task, released);
        task->againstShown = shownOnly;
        task->leftRunning = task->leftRunning || shownOnly;
        ready.push_back(task->job);
    }
    cancelJobs(superseded);
    if (!superseded.empty()) {
        requestRefresh();
    }
    {
        std::lock_guard<std::mutex> lock(jobTable().mutex);
        for (std::vector<JobPtr>::iterator it = ready.begin(); it != ready.end();) {
            if ((*it)->phase == Phase::Waiting) {
                (*it)->phase = Phase::Queued;
                ++it;
            } else {
                it = ready.erase(it);
            }
        }
    }
    submit(ready);
}

void
CurveNetCookScheduler::Implementation::noteFailure(Record* record,
                                                   U64 key,
                                                   const std::string& error,
                                                   bool marked)
{
    if (record->failures.size() >= kMaxFailuresKept) {
        record->failures.clear();
    }
    Failure& failure = record->failures[key];
    failure.error = error;
    ++failure.count;
    failure.stands = !marked || (failure.count >= kFailuresToStand);
}

Resolved
CurveNetCookScheduler::Implementation::resolve(const NodePtr& node,
                                               bool launch)
{
    if (!node || !node->isActivated() || node->isBeingDestroyed()) {
        return Resolved();
    }
    const EffectInstancePtr effect = node->getEffectInstance();
    if (!curveNetNodeOf(effect)) {
        return Resolved();
    }
    std::map<const Node*, Resolved>& resolved = lane->resolved;
    const std::map<const Node*, Resolved>::const_iterator known = resolved.find(node.get());
    if ((known != resolved.end()) && ((known->second.kind != Resolved::eBlocked) || known->second.launched || !launch)) {
        return known->second;
    }
    // Ends the walk should the inputs ever lead back here.
    resolved[node.get()] = Resolved();

    Record& record = lane->records[node.get()];
    if (record.node.lock() != node) {
        record = Record();
        record.node = node;
    }
    if (record.pass != pass) {
        record.pass = pass;
        record.subscribed = false;
    }
    Resolved result = resolveCurveNetNode(node, effect, &record, launch);
    result.launched = launch;
    record.cooking = (result.kind == Resolved::eCooking) || (result.kind == Resolved::eBlocked);
    if (result.kind == Resolved::eReady) {
        record.error.clear();
        record.errorHash = 0;
        record.wantedMessage = record.setWarning;
        record.wantedMessageType = eMessageTypeWarning;
    } else if (result.kind == Resolved::eFailed) {
        const bool own = result.failedNode == node;
        record.error = own ? result.error : result.failedNode->getLabel_mt_safe() + ": " + result.error;
        record.errorHash = node->getContentHash();
        record.wantedMessage = own ? result.error : std::string();
        record.wantedMessageType = eMessageTypeError;
    } else if (result.kind == Resolved::eCancelled) {
        // No failure: whatever message stood for an older state goes.
        record.error.clear();
        record.errorHash = 0;
        record.wantedMessage.clear();
    }
    record.cancelled = result.kind == Resolved::eCancelled;
    record.cancelledHash = record.cancelled ? node->getContentHash() : 0;
    record.cancelledNode = record.cancelled ? result.failedNode->getFullyQualifiedName() : std::string();
    lane->resolved[node.get()] = result;

    return result;
}

Resolved
CurveNetCookScheduler::Implementation::resolveDependency(const NodePtr& node,
                                                         bool launch)
{
    Lane* const own = lane;

    lane = &exactLane();
    const Resolved result = resolve(node, launch);
    lane = own;

    return result;
}

Resolved
CurveNetCookScheduler::Implementation::resolveCurveNetNode(const NodePtr& node,
                                                           const EffectInstancePtr& effect,
                                                           Record* record,
                                                           bool launch)
{
    Resolved result;
    // In this order, so that an edit in between shows as a mark.
    const U64 marks = node->getHashMarkCount();
    const U64 hash = node->getContentHash();
    const U64 key = keyOf(node.get(), hash);

    result.set = (record->set && (record->setKey == key)) ? record->set : cache->lookup(key);
    if (result.set) {
        if (result.set != record->set) {
            record->setWarning.clear();
        }
        record->set = result.set;
        record->setKey = key;
        record->setHash = hash;
        record->task.reset();
        record->failures.clear();
        record->recentKeys.clear();
        record->restarts = 0;
        result.kind = Resolved::eReady;

        return result;
    }
    if (curveNetNodeOf(effect)->passesFirstInputThrough()) {
        return passInputThrough(node, record, marks, hash, key, launch);
    }
    const std::map<const Node*, UserCancel>::iterator cancel = userCancels.find(node.get());
    if (cancel != userCancels.end()) {
        if ((cancel->second.node.lock() == node) && (cancel->second.hash == hash)) {
            record->task.reset();
            result.kind = Resolved::eCancelled;
            result.failedNode = node;

            return result;
        }
        userCancels.erase(cancel);
    }
    const std::map<U64, Failure>::const_iterator failure = record->failures.find(key);
    if ((failure != record->failures.end()) && failure->second.stands) {
        record->task.reset();
        record->restarts = 0;
        result.kind = Resolved::eFailed;
        result.error = failure->second.error;
        result.failedNode = node;

        return result;
    }

    bool join = false;
    bool leaveRunning = false;
    if (record->task && !record->task->job->cancelled->load()) {
        join = (record->task->key == key) && (record->task->marks == marks);
        const Phase phase = phaseOf(record->task->job);
        // A cook started against a dependency's shown set is kept from the moment it is submitted,
        // and once it has finished too, until the next refresh collects it and shows its set.
        const bool leftRunningStarted = record->task->leftRunning && (phase != Phase::Waiting);
        leaveRunning = !join && (((record->restarts >= kMaxRepeatedRestarts) && (phase == Phase::Cooking)) || leftRunningStarted);
    }

    // Walked even when nothing is to be started, so that the inputs' records and cooks are kept.
    const bool launchInputs = launch && !join && !leaveRunning;
    std::vector<Resolved> inputs;
    std::vector<Resolved> dependencies;
    bool blocked = false;
    const Resolved* failed = nullptr;
    const Resolved* cancelled = nullptr;
    const auto note = [&](const Resolved& resolved) {
        if (resolved.kind == Resolved::eBlocked) {
            blocked = true;
        } else if ((resolved.kind == Resolved::eFailed) && !failed) {
            failed = &resolved;
        } else if ((resolved.kind == Resolved::eCancelled) && !cancelled) {
            cancelled = &resolved;
        }
    };
    const int inputCount = node->getNInputs();
    inputs.reserve(inputCount);
    for (int i = 0; i < inputCount; ++i) {
        inputs.push_back(resolve(networkInputOf(*node, i), launchInputs));
        note(inputs.back());
    }
    std::vector<NodePtr> dependencyNodes;
    curveNetNodeOf(effect)->appendCookDependencies(&dependencyNodes);
    dependencies.reserve(dependencyNodes.size());
    for (const NodePtr& dependency : dependencyNodes) {
        dependencies.push_back(resolveDependency(dependency, launchInputs));
        Resolved& resolved = dependencies.back();
        // Its set is shown once it finishes, while the edits that left it running go on and publish
        // nothing, so the node waits for that cook instead of for one that does not exist yet.
        if ((resolved.kind == Resolved::eBlocked) && resolved.leftRunning) {
            resolved.kind = Resolved::eCooking;
            resolved.task = resolved.leftRunning;
        }
        note(resolved);
    }
    if (join || leaveRunning) {
        record->task->pass = pass;
        record->task->leftRunning = record->task->leftRunning || leaveRunning;
        result.kind = join ? Resolved::eCooking : Resolved::eBlocked;
        result.task = join ? record->task : TaskPtr();
        result.leftRunning = join ? TaskPtr() : record->task;

        return result;
    }
    if (failed) {
        return *failed;
    }
    if (cancelled) {
        return *cancelled;
    }
    if (blocked || !launch) {
        result.kind = Resolved::eBlocked;

        return result;
    }

    return launchTask(node, effect, record, marks, hash, key, inputs, dependencies);
}

Resolved
CurveNetCookScheduler::Implementation::passInputThrough(const NodePtr& node,
                                                        Record* record,
                                                        U64 marks,
                                                        U64 hash,
                                                        U64 key,
                                                        bool launch)
{
    static const CurveNetSampleSetConstPtr emptySet = std::make_shared<const CurveNetSampleSet>();

    record->task.reset();
    record->recentKeys.clear();
    record->restarts = 0;

    Resolved result = (node->getNInputs() > 0) ? resolve(networkInputOf(*node, 0), launch) : Resolved();
    // Its own record shows nothing of that cook's set, which a render inside a dependent reads.
    result.leftRunning.reset();
    if (result.kind == Resolved::eAbsent) {
        result.kind = Resolved::eReady;
        result.set = emptySet;
    }
    if (result.kind == Resolved::eReady) {
        const bool marked = node->getHashMarkCount() != marks;
        record->set = result.set;
        record->setWarning.clear();
        // A set that may be newer than key is shown but never found again by it.
        record->setKey = marked ? 0 : key;
        record->setHash = marked ? 0 : hash;
        if (!marked) {
            if ((hash != key) && (lane->key == 1.)) {
                cache->insert(hash, result.set);
            }
            cache->insert(key, result.set);
        }
    }

    return result;
}

Resolved
CurveNetCookScheduler::Implementation::launchTask(const NodePtr& node,
                                                  const EffectInstancePtr& effect,
                                                  Record* record,
                                                  U64 marks,
                                                  U64 hash,
                                                  U64 key,
                                                  const std::vector<Resolved>& inputs,
                                                  const std::vector<Resolved>& dependencies)
{
    Resolved result;
    CurveNetCookable* const curveNetNode = curveNetNodeOf(effect);
    CurveNetCookSettings settings;
    std::string error;
    bool settled = false;
    bool usable = false;

    // An expression coming back to life while it is read marks the node, so the state is noted again.
    for (int attempt = 0; !settled && (attempt < 3); ++attempt) {
        if (attempt > 0) {
            marks = node->getHashMarkCount();
            hash = node->getContentHash();
            key = keyOf(node.get(), hash);
        }
        error.clear();
        usable = curveNetNode->resolveCookSettings(&settings, &error) && CurveNetNode::applyDemand(&settings, demandOf(node.get()), &error);
        settled = node->getHashMarkCount() == marks;
    }
    if (!usable) {
        noteFailure(record, key, error, !settled);
        if (record->failures[key].stands) {
            result.kind = Resolved::eFailed;
            result.error = error;
            result.failedNode = node;
        } else {
            result.kind = Resolved::eBlocked;
            requestRefresh();
        }

        return result;
    }

    if (std::find(record->recentKeys.begin(), record->recentKeys.end(), key) == record->recentKeys.end()) {
        if (record->recentKeys.size() >= kMaxFailuresKept) {
            record->recentKeys.clear();
        }
        record->recentKeys.push_back(key);
    } else if (record->task) {
        ++record->restarts;
    }

    const TaskPtr task = std::make_shared<Task>();
    task->node = node;
    task->effect = effect;
    task->key = key;
    task->hash = hash;
    task->marks = marks;
    task->laneKey = lane->key;
    task->pass = pass;
    task->job = std::make_shared<Job>();
    Job& job = *task->job;
    job.node = curveNetNode;
    job.settings = settings;
    job.mailbox = &mailbox;
    job.inputs.resize(inputs.size());
    tasks.push_back(task);
    record->task = task;

    std::vector<JobPtr> ready;
    {
        JobTable& table = jobTable();
        std::lock_guard<std::mutex> lock(table.mutex);
        table.unfinished.push_back(task->job);
        bool upstreamFailed = false;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            if (!inputs[i].task) {
                job.inputs[i] = inputs[i].set;
                continue;
            }
            Job& input = *inputs[i].task->job;
            if (input.phase != Phase::Finished) {
                input.dependents.push_back({ task->job, i });
                ++job.missingInputs;
            } else if (input.outcome == Outcome::Cooked) {
                job.inputs[i] = input.result;
            } else {
                upstreamFailed = true;
            }
        }
        for (const Resolved& dependency : dependencies) {
            if (!dependency.task) {
                continue;
            }
            job.awaitsPublish = true;
            task->awaited.push_back(dependency.task);
            Job& needed = *dependency.task->job;
            if (needed.phase != Phase::Finished) {
                needed.dependents.push_back({ task->job, kNotAnInput });
                ++job.missingInputs;
            } else if (needed.outcome != Outcome::Cooked) {
                upstreamFailed = true;
            }
        }
        if (upstreamFailed) {
            finishLocked(task->job, Outcome::UpstreamFailed, &ready);
        } else if ((job.missingInputs == 0) && !job.awaitsPublish) {
            job.phase = Phase::Queued;
            ready.push_back(task->job);
        }
    }
    submit(ready);
    result.kind = Resolved::eCooking;
    result.task = task;

    return result;
}

void
CurveNetCookScheduler::Implementation::retireUnwanted()
{
    std::vector<TaskPtr> released;
    std::vector<JobPtr> unwanted;

    for (const TaskPtr& task : tasks) {
        if (task->retired || (task->pass == pass)) {
            continue;
        }
        task->retired = true;
        releaseAwaited(*task, released);
        unwanted.push_back(task->job);
        if (Record* const record = taskRecord(task)) {
            record->task.reset();
        }
    }
    cancelJobs(unwanted);
}

void
CurveNetCookScheduler::Implementation::cancelByUser(const NodePtr& node)
{
    if (!node || stopped) {
        return;
    }
    std::vector<TaskPtr> released;
    std::vector<JobPtr> jobs;
    for (const TaskPtr& task : tasks) {
        if ((task->node != node) || task->retired) {
            continue;
        }
        task->retired = true;
        releaseAwaited(*task, released);
        jobs.push_back(task->job);
        if (Record* const record = taskRecord(task)) {
            record->task.reset();
        }
    }
    for (std::pair<const double, Lane>& entry : lanes) {
        const std::map<const Node*, Record>::iterator found = entry.second.records.find(node.get());
        if ((found != entry.second.records.end()) && (found->second.node.lock() == node)) {
            found->second.recentKeys.clear();
            found->second.restarts = 0;
        }
    }
    UserCancel& cancel = userCancels[node.get()];
    cancel.node = node;
    cancel.hash = node->getContentHash();
    cancelJobs(jobs);
    requestRefresh();
}

void
CurveNetCookScheduler::Implementation::dropUnwantedCancels()
{
    for (std::map<const Node*, UserCancel>::iterator it = userCancels.begin(); it != userCancels.end();) {
        const NodePtr node = it->second.node.lock();
        bool wanted = false;
        for (const std::pair<const double, Lane>& entry : lanes) {
            wanted = wanted || (node && (node.get() == it->first) && entry.second.records.count(it->first));
        }
        if (wanted) {
            ++it;
        } else {
            it = userCancels.erase(it);
        }
    }
}

void
CurveNetCookScheduler::Implementation::progressStart(const NodePtr& node,
                                                     const std::string& message)
{
    if (progressSink.start || progressSink.update || progressSink.end) {
        if (progressSink.start) {
            progressSink.start(node, message);
        }
    } else {
        app->progressStart(node, message, std::string(), true);
    }
}

bool
CurveNetCookScheduler::Implementation::progressUpdate(const NodePtr& node,
                                                      double progress)
{
    if (progressSink.start || progressSink.update || progressSink.end) {
        return progressSink.update ? progressSink.update(node, progress) : true;
    }

    return app->progressUpdate(node, progress);
}

void
CurveNetCookScheduler::Implementation::progressEnd(const NodePtr& node)
{
    if (progressSink.start || progressSink.update || progressSink.end) {
        if (progressSink.end) {
            progressSink.end(node);
        }
    } else {
        app->progressEnd(node);
    }
}

void
CurveNetCookScheduler::Implementation::armProgressTimer()
{
    if (stopped || (tasks.empty() && progressShown.empty())) {
        progressTimer.stop();
    } else if (!progressTimer.isActive()) {
        progressTimer.start();
    }
}

void
CurveNetCookScheduler::Implementation::onProgressTimer()
{
    // The Progress panel runs the event loop, where a callback may destroy the scheduler.
    const std::shared_ptr<Implementation> self = shared_from_this();

    if (!stopped && !refreshing) {
        updateProgressTasks();
    }
}

void
CurveNetCookScheduler::Implementation::updateProgressTasks()
{
    // Updating a task in the Progress panel runs the event loop, which may deliver again.
    if (updatingProgress || stopped) {
        return;
    }
    updatingProgress = true;

    struct LongCook {
        NodePtr node;
        double progress = 0.;
        bool exact = false;
    };
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    std::map<const Node*, LongCook> longCooks;
    for (const TaskPtr& task : tasks) {
        // A retired task was superseded or cancelled, and one its record dropped is no longer
        // what the node cooks for.
        if (task->retired || !taskRecord(task)) {
            continue;
        }
        Phase phase;
        std::chrono::steady_clock::time_point since;
        {
            std::lock_guard<std::mutex> lock(jobTable().mutex);
            phase = task->job->phase;
            since = task->job->cookingSince;
        }
        if ((phase != Phase::Cooking) || (now - since < kProgressTaskDelay)) {
            continue;
        }
        LongCook& cook = longCooks[task->node.get()];
        if (!cook.node || (!cook.exact && (task->laneKey == 1.))) {
            cook.node = task->node;
            cook.progress = task->job->progress.load(std::memory_order_relaxed);
            cook.exact = task->laneKey == 1.;
        }
    }

    std::vector<NodePtr> ending;
    for (std::map<const Node*, NodeWPtr>::iterator it = progressShown.begin(); it != progressShown.end();) {
        if (longCooks.count(it->first)) {
            ++it;
            continue;
        }
        if (const NodePtr node = it->second.lock()) {
            ending.push_back(node);
        }
        it = progressShown.erase(it);
    }
    std::vector<NodePtr> starting;
    std::vector<std::pair<NodePtr, double>> updating;
    for (const std::pair<const Node* const, LongCook>& entry : longCooks) {
        if (!progressShown.count(entry.first)) {
            progressShown[entry.first] = entry.second.node;
            starting.push_back(entry.second.node);
        }
        updating.push_back(std::make_pair(entry.second.node, entry.second.progress));
    }

    // Each call may run the event loop, where everything shown can be ended meanwhile.
    const auto stillShown = [this](const NodePtr& node) { return !stopped && progressShown.count(node.get()); };
    std::vector<NodePtr> cancelled;
    for (const NodePtr& node : ending) {
        if (!stopped) {
            progressEnd(node);
        }
    }
    for (const NodePtr& node : starting) {
        if (stillShown(node)) {
            progressStart(node, "Cooking " + node->getLabel());
        }
    }
    for (const std::pair<NodePtr, double>& entry : updating) {
        if (stillShown(entry.first) && !progressUpdate(entry.first, entry.second)) {
            cancelled.push_back(entry.first);
        }
    }
    for (const NodePtr& node : cancelled) {
        if (stillShown(node)) {
            progressShown.erase(node.get());
            cancelByUser(node);
            progressEnd(node);
        }
    }
    armProgressTimer();
    updatingProgress = false;
}

void
CurveNetCookScheduler::Implementation::endProgressTasks()
{
    std::map<const Node*, NodeWPtr> shown;

    shown.swap(progressShown);
    progressTimer.stop();
    for (const std::pair<const Node* const, NodeWPtr>& entry : shown) {
        if (const NodePtr node = entry.second.lock()) {
            progressEnd(node);
        }
    }
}

void
CurveNetCookScheduler::Implementation::updateMessages(const std::vector<Record>& dropped)
{
    const auto clearMessage = [](const Record& record) {
        const NodePtr node = record.node.lock();
        if (!node || record.message.empty()) {
            return;
        }
        QString current;
        int type = 0;
        node->getPersistentMessage(&current, &type, false);
        // Another message may have replaced it since.
        if (current == QString::fromStdString(record.message)) {
            node->clearPersistentMessage(false);
        }
    };

    for (const Record& record : dropped) {
        clearMessage(record);
    }
    for (std::pair<const Node* const, Record>& entry : exactLane().records) {
        Record& record = entry.second;
        if ((record.message == record.wantedMessage) && (record.message.empty() || (record.messageType == record.wantedMessageType))) {
            continue;
        }
        if (record.wantedMessage.empty()) {
            clearMessage(record);
        } else if (const NodePtr node = record.node.lock()) {
            node->setPersistentMessage(record.wantedMessageType, record.wantedMessage);
        }
        record.message = record.wantedMessage;
        record.messageType = record.wantedMessageType;
    }
}

void
CurveNetCookScheduler::Implementation::notify()
{
    const std::vector<SubscriberPtr> current = subscribers;

    for (const SubscriberPtr& subscriber : current) {
        if (!subscriber->active) {
            continue;
        }
        Published now = publishedFor(*subscriber);
        if (isSamePublished(now, subscriber->last)) {
            continue;
        }
        subscriber->last = std::move(now);
        if (subscriber->callback) {
            subscriber->callback();
        }
    }
}

CurveNetCookScheduler::Published
CurveNetCookScheduler::Implementation::published(const NodePtr& node) const
{
    Published result;

    if (!node) {
        return result;
    }
    const Record* const record = recordIn(1., node.get());
    if (!record || (record->node.lock() != node)) {
        if (node->isActivated() && !node->isBeingDestroyed() && curveNetNodeOf(node->getEffectInstance())) {
            const U64 hash = node->getContentHash();
            result.set = cache->lookup(hash);
            result.hash = result.set ? hash : 0;
        }

        return result;
    }
    result.set = record->set;
    result.hash = record->setHash;
    result.cooking = record->cooking;
    if (record->cooking && record->task) {
        result.progress = record->task->job->progress.load(std::memory_order_relaxed);
    }
    result.error = record->error;
    result.errorHash = record->errorHash;
    result.cancelled = record->cancelled;
    result.cancelledHash = record->cancelledHash;
    result.cancelledNode = record->cancelledNode;

    return result;
}

CurveNetCookScheduler::Published
CurveNetCookScheduler::Implementation::publishedFor(const Subscriber& subscriber) const
{
    const NodePtr node = subscriber.node.lock();
    Published result = published(node);
    const CurveNetDemand& view = subscriber.extraDemand;

    if (!node || view.isEmpty() || (subscriber.laneKey == 1.)) {
        return result;
    }
    const Record* const record = recordIn(subscriber.laneKey, node.get());
    if (record && (record->node.lock() == node)) {
        result.viewSet = record->set;
        result.cooking = result.cooking || record->cooking;
    }

    return result;
}

std::vector<JobPtr>
CurveNetCookScheduler::Implementation::allJobs() const
{
    std::vector<JobPtr> jobs;

    for (const TaskPtr& task : tasks) {
        jobs.push_back(task->job);
    }

    return jobs;
}

void
CurveNetCookScheduler::Implementation::cancelAllAndWait()
{
    const std::vector<JobPtr> jobs = allJobs();

    cancelJobs(jobs);
    waitForJobs(jobs);

    std::vector<TaskPtr> droppedTasks;
    std::vector<Record> droppedRecords;
    droppedTasks.swap(tasks);
    for (std::pair<const Node* const, Record>& entry : exactLane().records) {
        droppedRecords.push_back(std::move(entry.second));
    }
    userCancels.clear();
    endProgressTasks();
    lanes.clear();
    lanes[1.].step = 1.;
    updateMessages(droppedRecords);
    cache->clear();
    requestRefresh();
}

void
CurveNetCookScheduler::Implementation::shutdown()
{
    cancelAllAndWait();
    stopped = true;
    observer.reset();
    for (const SubscriberPtr& subscriber : subscribers) {
        subscriber->active = false;
        for (const QMetaObject::Connection& connection : subscriber->connections) {
            QObject::disconnect(connection);
        }
    }
    subscribers.clear();
}

void
CurveNetCookScheduler::Implementation::unsubscribe(U64 id)
{
    const std::vector<SubscriberPtr>::iterator found = std::find_if(subscribers.begin(), subscribers.end(), [id](const SubscriberPtr& subscriber) { return subscriber->id == id; });

    if (found == subscribers.end()) {
        return;
    }
    const SubscriberPtr subscriber = *found;
    subscriber->active = false;
    for (const QMetaObject::Connection& connection : subscriber->connections) {
        QObject::disconnect(connection);
    }
    subscribers.erase(found);
    if (subscribers.empty()) {
        observer.reset();
    }
    // Later, so that replacing a subscription does not cancel the cook it is waiting for.
    requestRefresh();
}

CurveNetCookScheduler::Subscription::Subscription(const std::shared_ptr<Implementation>& scheduler,
                                                  std::uint64_t id)
    : _scheduler(scheduler)
    , _id(id)
{
}

CurveNetCookScheduler::Subscription::~Subscription()
{
    if (const std::shared_ptr<Implementation> scheduler = _scheduler.lock()) {
        scheduler->unsubscribe(_id);
    }
}

void
CurveNetCookScheduler::Subscription::setExtraDemand(const CurveNetDemand& demand)
{
    const std::shared_ptr<Implementation> scheduler = _scheduler.lock();
    const Implementation::SubscriberPtr subscriber = scheduler ? scheduler->subscriberOf(_id) : Implementation::SubscriberPtr();
    if (!subscriber || (subscriber->extraDemand == demand)) {
        return;
    }
    subscriber->extraDemand = demand;
    scheduler->requestRefresh();
}

bool
CurveNetCookScheduler::isCookedApart(const CurveNetDemand& extraDemand,
                                     const CurveNetDemand& projectRange)
{
    if (extraDemand.isEmpty()) {
        return false;
    }
    if (extraDemand.isStrided()) {
        return true;
    }
    const double span = extraDemand.endFrame - extraDemand.startFrame;
    const CurveNetDemand both = extraDemand.united(projectRange);
    const double projectSpan = projectRange.isEmpty() ? 0. : projectRange.endFrame - projectRange.startFrame;

    return (both.endFrame - both.startFrame) > projectSpan + 3. * span;
}

CurveNetCookScheduler::Published
CurveNetCookScheduler::Subscription::published() const
{
    const std::shared_ptr<Implementation> scheduler = _scheduler.lock();
    const Implementation::SubscriberPtr subscriber = scheduler ? scheduler->subscriberOf(_id) : Implementation::SubscriberPtr();

    return subscriber ? scheduler->publishedFor(*subscriber) : Published();
}

CurveNetDemand
CurveNetCookScheduler::Subscription::extraDemand() const
{
    const std::shared_ptr<Implementation> scheduler = _scheduler.lock();
    const Implementation::SubscriberPtr subscriber = scheduler ? scheduler->subscriberOf(_id) : Implementation::SubscriberPtr();

    return subscriber ? subscriber->extraDemand : CurveNetDemand();
}

CurveNetCookScheduler::CurveNetCookScheduler(AppInstance* app)
    : _cache(new CurveNetCache(CurveNetCache::defaultBudget()))
    , _imp(std::make_shared<Implementation>(app, _cache.get()))
{
}

CurveNetCookScheduler::~CurveNetCookScheduler()
{
    _imp->shutdown();
}

std::unique_ptr<CurveNetCookScheduler::Subscription>
CurveNetCookScheduler::subscribe(const NodePtr& node,
                                 const Callback& callback,
                                 const CurveNetDemand& extraDemand)
{
    Implementation* const imp = _imp.get();

    if (!imp->observer) {
        imp->observer = Node::observeHashMarks([imp]() {
            imp->dirty = true;
            imp->deliver();
        });
    }
    const Implementation::SubscriberPtr subscriber = std::make_shared<Implementation::Subscriber>();
    subscriber->id = ++imp->lastId;
    subscriber->node = node;
    subscriber->callback = callback;
    subscriber->extraDemand = extraDemand;
    if (node) {
        // Neither marks the node itself.
        subscriber->connections.push_back(QObject::connect(node.get(), &Node::activated, &imp->mailbox.context, [imp](bool) { imp->requestRefresh(); }));
        subscriber->connections.push_back(QObject::connect(node.get(), &Node::deactivated, &imp->mailbox.context, [imp](bool) { imp->requestRefresh(); }));
    }
    imp->subscribers.push_back(subscriber);
    imp->refresh();
    subscriber->last = imp->publishedFor(*subscriber);
    // The refresh may have changed what the other subscribers show.
    imp->mailbox.post();

    return std::unique_ptr<Subscription>(new Subscription(_imp, subscriber->id));
}

CurveNetCookScheduler::Published
CurveNetCookScheduler::published(const NodePtr& node) const
{
    return _imp->published(node);
}

CurveNetSampleSetConstPtr
CurveNetCookScheduler::lookup(const NodePtr& node) const
{
    return node ? _cache->lookup(node->getContentHash()) : CurveNetSampleSetConstPtr();
}

CurveNetCache&
CurveNetCookScheduler::cache() const
{
    return *_cache;
}

void
CurveNetCookScheduler::cancelByUser(const NodePtr& node)
{
    _imp->cancelByUser(node);
}

void
CurveNetCookScheduler::setProgressSinkForTesting(const ProgressSink& sink)
{
    _imp->progressSink = sink;
}

void
CurveNetCookScheduler::cancelAll()
{
    cancelJobs(_imp->allJobs());
}

void
CurveNetCookScheduler::cancelAllAndWait()
{
    _imp->cancelAllAndWait();
}

void
CurveNetCookScheduler::quitCooksOf(const CurveNetCookable* node,
                                   bool wait)
{
    std::vector<JobPtr> jobs;
    {
        JobTable& table = jobTable();
        std::lock_guard<std::mutex> lock(table.mutex);
        for (const JobPtr& job : table.unfinished) {
            if (job->node == node) {
                jobs.push_back(job);
            }
        }
    }
    cancelJobs(jobs);
    if (wait) {
        waitForJobs(jobs);
    }
}

int
CurveNetCookScheduler::unfinishedCooksOf(const CurveNetCookable* node,
                                         bool submittedOnly)
{
    JobTable& table = jobTable();
    std::lock_guard<std::mutex> lock(table.mutex);
    int count = 0;

    for (const JobPtr& job : table.unfinished) {
        if ((job->node == node) && (!submittedOnly || (job->phase != Phase::Waiting))) {
            ++count;
        }
    }

    return count;
}

NATRON_NAMESPACE_EXIT
