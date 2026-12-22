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
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include <QMetaObject>
#include <QObject>
#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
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

// A cook over many curves may warn about each; the node shows the first ones.
const std::size_t kMaxWarningsKept = 16;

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
    std::vector<CurveNetSampleSetConstPtr> inputs;
    std::size_t missingInputs = 0;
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
            dependent->inputs[entry.second] = current->result;
            if (--dependent->missingInputs == 0) {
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
    U64 marks = 0;
    U64 pass = 0; //< the last refresh that wanted it
    bool retired = false;
    bool leftRunning = false; //< kept for a hash it no longer matches
};

typedef std::shared_ptr<Task> TaskPtr;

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
    // The warnings of the cook that made set, joined; empty for a set from elsewhere.
    std::string setWarning;
    std::map<U64, Failure> failures;

    // The hashes cooked for since the last good set, and the running cooks cancelled for one of
    // them coming back.
    std::vector<U64> recentKeys;
    int restarts = 0;

    std::string error;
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
    };

    Kind kind = eAbsent;
    bool launched = false; //< whether it was allowed to start cooks
    CurveNetSampleSetConstPtr set;
    TaskPtr task;
    std::string error;
    NodePtr failedNode;
};

bool
isSamePublished(const CurveNetCookScheduler::Published& a,
                const CurveNetCookScheduler::Published& b)
{
    return (a.set == b.set) && (a.cooking == b.cooking) && (a.progress == b.progress) && (a.error == b.error);
}

CurveNetCookable*
curveNetNodeOf(const EffectInstancePtr& effect)
{
    return dynamic_cast<CurveNetCookable*>(effect.get());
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
        bool active = true;
        std::vector<QMetaObject::Connection> connections;
    };

    typedef std::shared_ptr<Subscriber> SubscriberPtr;

    Implementation(AppInstance* app_,
                   CurveNetCache* cache_)
        : app(app_)
        , cache(cache_)
    {
        mailbox.deliver = [this]() { deliver(); };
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
    void collectFinished();
    void retireUnwanted();
    void updateMessages(const std::vector<Record>& dropped);
    void notify();

    Resolved resolve(const NodePtr& node, bool launch);
    Resolved resolveCurveNetNode(const NodePtr& node, const EffectInstancePtr& effect, Record* record, bool launch);
    Resolved passInputThrough(const NodePtr& node, Record* record, U64 marks, U64 key, bool launch);
    Resolved launchTask(const NodePtr& node, const EffectInstancePtr& effect, Record* record, U64 marks, U64 key, const std::vector<Resolved>& inputs);
    void noteFailure(Record* record, U64 key, const std::string& error, bool marked);
    Published published(const NodePtr& node) const;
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
    std::map<const Node*, Record> records;
    std::vector<TaskPtr> tasks;
    std::map<const Node*, Resolved> resolved; //< by the refresh in progress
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
    resolved.clear();
    for (const SubscriberPtr& subscriber : subscribers) {
        const NodePtr node = subscriber->node.lock();
        if (!node) {
            continue;
        }
        resolve(node, true);
        const std::map<const Node*, Record>::iterator found = records.find(node.get());
        if (found != records.end()) {
            found->second.subscribed = true;
        }
    }
    resolved.clear();

    std::vector<Record> dropped;
    for (std::map<const Node*, Record>::iterator it = records.begin(); it != records.end();) {
        if (it->second.pass != pass) {
            dropped.push_back(std::move(it->second));
            it = records.erase(it);
            continue;
        }
        if (!it->second.subscribed && (it->second.cooking || !it->second.error.empty())) {
            // Nobody shows this older set. A current one stays until it is no longer an input of
            // unfinished work: under a small budget, siblings evicting each other would recook for ever.
            it->second.set.reset();
        }
        ++it;
    }
    retireUnwanted();
    updateMessages(dropped);
    refreshing = false;
}

void
CurveNetCookScheduler::Implementation::collectFinished()
{
    // Released last, outside the loop: a node may go with its task.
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
        const std::map<const Node*, Record>::iterator found = records.find(task->node.get());
        Record* const record = ((found != records.end()) && (found->second.task == task)) ? &found->second : nullptr;
        if (record) {
            record->task.reset();
        }
        if (job.outcome == Outcome::Cooked) {
            if (!marked) {
                cache->insert(task->key, job.result);
                if (record) {
                    record->set = job.result;
                    record->setKey = task->key;
                    record->setWarning = joinedWarnings(job.warnings);
                    record->restarts = 0;
                }
            } else if (record && task->leftRunning) {
                // Edits that keep coming would otherwise show nothing at all. It may be older than
                // the hash, so it is shown but never found again by one, and the restarts still
                // count: the next cook is left running at once rather than cancelled.
                record->set = job.result;
                record->setKey = 0;
                record->setWarning = joinedWarnings(job.warnings);
            }
        } else if ((job.outcome == Outcome::Failed) && record) {
            noteFailure(record, task->key, job.error, marked);
        }
    }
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
    const std::map<const Node*, Resolved>::const_iterator known = resolved.find(node.get());
    if ((known != resolved.end()) && ((known->second.kind != Resolved::eBlocked) || known->second.launched || !launch)) {
        return known->second;
    }
    // Ends the walk should the inputs ever lead back here.
    resolved[node.get()] = Resolved();

    Record& record = records[node.get()];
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
        record.wantedMessage = record.setWarning;
        record.wantedMessageType = eMessageTypeWarning;
    } else if (result.kind == Resolved::eFailed) {
        const bool own = result.failedNode == node;
        record.error = own ? result.error : result.failedNode->getLabel_mt_safe() + ": " + result.error;
        record.wantedMessage = own ? result.error : std::string();
        record.wantedMessageType = eMessageTypeError;
    }
    resolved[node.get()] = result;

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
    const U64 key = node->getContentHash();

    result.set = (record->set && (record->setKey == key)) ? record->set : cache->lookup(key);
    if (result.set) {
        if (result.set != record->set) {
            record->setWarning.clear();
        }
        record->set = result.set;
        record->setKey = key;
        record->task.reset();
        record->failures.clear();
        record->recentKeys.clear();
        record->restarts = 0;
        result.kind = Resolved::eReady;

        return result;
    }
    if (curveNetNodeOf(effect)->passesFirstInputThrough()) {
        return passInputThrough(node, record, marks, key, launch);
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
        leaveRunning = !join && (record->restarts >= kMaxRepeatedRestarts) && (phaseOf(record->task->job) == Phase::Cooking);
    }

    // Walked even when nothing is to be started, so that the inputs' records and cooks are kept.
    const bool launchInputs = launch && !join && !leaveRunning;
    std::vector<Resolved> inputs;
    bool blocked = false;
    const Resolved* failed = nullptr;
    const int inputCount = node->getNInputs();
    inputs.reserve(inputCount);
    for (int i = 0; i < inputCount; ++i) {
        inputs.push_back(resolve(networkInputOf(*node, i), launchInputs));
        if (inputs.back().kind == Resolved::eBlocked) {
            blocked = true;
        } else if ((inputs.back().kind == Resolved::eFailed) && !failed) {
            failed = &inputs.back();
        }
    }
    if (join || leaveRunning) {
        record->task->pass = pass;
        record->task->leftRunning = record->task->leftRunning || leaveRunning;
        result.kind = join ? Resolved::eCooking : Resolved::eBlocked;
        result.task = join ? record->task : TaskPtr();

        return result;
    }
    if (failed) {
        return *failed;
    }
    if (blocked || !launch) {
        result.kind = Resolved::eBlocked;

        return result;
    }

    return launchTask(node, effect, record, marks, key, inputs);
}

Resolved
CurveNetCookScheduler::Implementation::passInputThrough(const NodePtr& node,
                                                        Record* record,
                                                        U64 marks,
                                                        U64 key,
                                                        bool launch)
{
    static const CurveNetSampleSetConstPtr emptySet = std::make_shared<const CurveNetSampleSet>();

    record->task.reset();
    record->recentKeys.clear();
    record->restarts = 0;

    Resolved result = (node->getNInputs() > 0) ? resolve(networkInputOf(*node, 0), launch) : Resolved();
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
        if (!marked) {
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
                                                  U64 key,
                                                  const std::vector<Resolved>& inputs)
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
            key = node->getContentHash();
        }
        error.clear();
        usable = curveNetNode->resolveCookSettings(&settings, &error);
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
    task->marks = marks;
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
        if (upstreamFailed) {
            finishLocked(task->job, Outcome::UpstreamFailed, &ready);
        } else if (job.missingInputs == 0) {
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
    std::vector<JobPtr> unwanted;

    for (const TaskPtr& task : tasks) {
        if (task->retired || (task->pass == pass)) {
            continue;
        }
        task->retired = true;
        unwanted.push_back(task->job);
        const std::map<const Node*, Record>::iterator found = records.find(task->node.get());
        if ((found != records.end()) && (found->second.task == task)) {
            found->second.task.reset();
        }
    }
    cancelJobs(unwanted);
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
    for (std::pair<const Node* const, Record>& entry : records) {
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
        Published now = published(subscriber->node.lock());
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
    const std::map<const Node*, Record>::const_iterator found = records.find(node.get());
    if ((found == records.end()) || (found->second.node.lock() != node)) {
        if (node->isActivated() && !node->isBeingDestroyed() && curveNetNodeOf(node->getEffectInstance())) {
            result.set = cache->lookup(node->getContentHash());
        }

        return result;
    }
    const Record& record = found->second;
    result.set = record.set;
    result.cooking = record.cooking;
    if (record.cooking && record.task) {
        result.progress = record.task->job->progress.load(std::memory_order_relaxed);
    }
    result.error = record.error;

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
    for (std::pair<const Node* const, Record>& entry : records) {
        droppedRecords.push_back(std::move(entry.second));
    }
    records.clear();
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
                                 const Callback& callback)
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
    if (node) {
        // Neither marks the node itself.
        subscriber->connections.push_back(QObject::connect(node.get(), &Node::activated, &imp->mailbox.context, [imp](bool) { imp->requestRefresh(); }));
        subscriber->connections.push_back(QObject::connect(node.get(), &Node::deactivated, &imp->mailbox.context, [imp](bool) { imp->requestRefresh(); }));
    }
    imp->subscribers.push_back(subscriber);
    imp->refresh();
    subscriber->last = imp->published(node);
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

NATRON_NAMESPACE_EXIT
