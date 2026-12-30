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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetCookScheduler_h
#define Engine_Nodes_Network_CurveNet_CurveNetCookScheduler_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCache.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_ENTER

class CurveNetCookable;

/**
 * @brief Cooks the curve nodes somebody subscribed to, on the global thread pool, and keeps their
 * sets up to date as the project is edited. An AppInstance owns one. The interface never waits for
 * a cook, except to tear nodes down, and a render thread never starts one.
 *
 * Who owns what
 *  - The main thread alone owns the subscriptions, the per-node records (last good set, failures,
 *    the message posted on the node) and the tasks. A task holds the NodePtr and EffectInstancePtr
 *    of the node it cooks.
 *  - A job is the part of a task a worker sees: a raw node pointer, the settings, the input sets,
 *    the phase and the result. Its phase, inputs, dependents and result are under one process-wide
 *    mutex, which is never held while cooking, waiting for a thread or calling out of this file.
 *    The cancel flag and the progress are atomics.
 *  - CurveNetCache has its own lock and is all a render thread touches, through lookup().
 *
 * Life of a job
 *  - The main thread notes the hash mark count, then the content hash, resolves the settings and
 *    submits. A node whose inputs also need cooking gets a job for each of them, once however many
 *    nodes read it, and waits as Waiting. A node already cooking for the same state is joined.
 *  - The cook dependencies of a node (CurveNetCookable::appendCookDependencies()) get jobs as its
 *    inputs do, and it waits for them the same way, but their sets are not passed to its cook. They
 *    are always cooked in the lane of the exact cooks, whose sets are the ones published, so that
 *    a render inside the cook finds them; they ask for the project range there.
 *  - Waiting becomes Queued when the last input and dependency is cooked. The worker finishing that
 *    one submits it, so a chain cooks without going through the main thread and independent
 *    branches run side by side. No worker ever waits for a job.
 *  - A node with cook dependencies is the exception: the main thread submits it once they are
 *    published and the subscribers told, since a render inside its cook reads their published
 *    sets, not the results their jobs hand over. Should the node's hash have moved meanwhile, as
 *    it does when a knob it folds takes one of those sets, the next refresh cooks it again
 *    instead. A dependency whose result was neither published nor shown sends the node back to
 *    that refresh. A dependency's cook left running through edits that keep coming (see
 *    Failures) is waited for like any other. Its set is only shown, never published, yet the node
 *    is cooked against it all the same; the node's result is only shown too, and its cook is left
 *    running through its own edits.
 *  - A worker takes Queued to Cooking and Cooking to Finished, and posts to the main thread.
 *  - The main thread publishes: it caches the set under the hash noted at the start, posts or clears
 *    the node's error, or else the warnings of the cook that made the set, and calls the
 *    subscribers.
 *
 * The nodes it cooks are those whose effect is a CurveNetCookable.
 *
 * Nodes that pass their first input through (CurveNetCookable::passesFirstInputThrough()), such as
 * disabled ones
 *  - They get no job. Their set is the input's, shared and cached under their own hash too, so that
 *    lookup() finds it; a node reading one waits for the input's job.
 *  - Their other inputs, their settings and an earlier failure of their own do not count, and an
 *    error upstream passes on. Enabled again, a node finds the set or failure of that state.
 *
 * Superseded results
 *  - On every batch of hash marks the wanted state is worked out again from the subscriptions, down
 *    through inputs and cook dependencies, and each job no longer part of it is cancelled: a
 *    Waiting or Queued one finishes on the spot, a Cooking one at its next poll of the flag.
 *  - A finished result counts only if the hash mark count still is the one noted at the start.
 *    Comparing hashes alone would accept a cook that read B during an edit from A to B and back.
 *  - The previous set stays published until a good one replaces it, through cooks and errors alike.
 *
 * Node references
 *  - A worker does not touch the node after the job is Finished, and only then does the main thread
 *    drop the task. A cancelled task is kept until that point, so no node dies on a worker.
 *
 * Waiting for cooks
 *  - Only quitCooksOf() and cancelAllAndWait() wait. A job not yet picked up by a thread has already
 *    finished by then, so they wait for running cooks only and never for a place in the pool.
 *  - They release the Python lock meanwhile, since a cook may need it for an expression, and hold
 *    no lock a cook takes.
 *
 * Small or busy pools
 *  - One thread is enough, as no job occupies a thread while it waits for another.
 *  - Cooks queue ahead of interactive renders, so in a pool full of renders the next thread to come
 *    free takes one. A render never waits for a cook.
 *
 * Failures
 *  - A failed cook stands for its content hash until the hash changes, if the node was not marked
 *    meanwhile. An expression failing at some frames only marks the node during every cook, by
 *    changing its validity, which looks like an edit. A marked failure is therefore cooked again,
 *    and stands the second time the same hash fails.
 *  - Such an expression also makes the hash alternate while the cook runs, and each change would
 *    cancel the cook before it could fail. After a few cancelled cooks of a node over hashes that
 *    keep coming back, the running one is left to finish.
 *  - An exception thrown by a cook, running out of memory included, is a failure.
 *  - A node downstream of a failed one, or depending on one to cook first, is not cooked, and
 *    reports that node's error.
 *
 * Cancelled by the user
 *  - cancelByUser() cancels every job of the node, in every lane, and the cancel stands for the
 *    node's content hash at that moment: the node is not cooked again while its hash stays the
 *    same, as a failure stands. It is no failure: the node posts no error, keeps the last good set
 *    published and cached under that set's own hash, and Published::cancelled says it stands.
 *  - A node downstream of it, or depending on it, is not cooked either and keeps its last set too,
 *    with Published::cancelled naming the cancelled node, and no error.
 *  - Any change of the node's hash drops the cancel, and so does the node leaving the wanted state,
 *    so a later subscription cooks it again.
 *  - The cancel ends a run of restarts: the cancelled hashes and the restart count are forgotten,
 *    so the cook after the next edit can be cancelled by edits again. A cook left running for
 *    hashes that kept coming back is cancelled all the same.
 *  - A job still cooking 500 ms after it started shows as a task in the Progress panel, one per
 *    node whatever its lanes, whose Cancel is cancelByUser(). The task ends with the job, however
 *    it ends; a job superseded by an edit ends it without cancelling, and the next one shows a new
 *    task once it too has cooked that long.
 *
 * Frames asked for
 *  - Each refresh first works out the frames asked of every node, from the subscribed nodes, which
 *    ask for the project range and their subscription's extra frames, up through each node's
 *    CurveNetCookable::inputDemand(). It visits each node once.
 *  - A generator whose curves are unbounded cooks those frames. It, and every node it feeds whose
 *    range is not its own, is cached under its content hash and the frames asked of it, so that
 *    asking for other frames cooks again and asking for the same ones does not.
 *  - Their newest set is also cached under the content hash alone, which is what lookup() finds.
 *
 * Views cooked apart
 *  - A subscription whose extra demand has a step above 1 (CurveNetDemand::step), or asks for
 *    every frame far from the project range, asks for the project range at every frame, as any
 *    other does, and for its extra frames in a cook of their own: one per step, and one for the
 *    far views of every frame, each shared by the subscriptions asking for it, with its own
 *    records and tasks. Cooking those with the project range would cook every frame between.
 *    The subscriber sees that cook's set as Published::viewSet.
 *  - The step passes up to the inputs unchanged, but in a strided cook a node reading more than a
 *    few times the samples its view shows reads its inputs at a coarser step, so that the cost of
 *    a strided cook stays near the width of the view whatever frames it shows. The cook of far
 *    views of every frame reads every frame its nodes ask for, from the project start for a
 *    history operator, so that each frame shown is exact.
 *  - The nodes whose cook does not depend on the frames asked share their sets with the exact
 *    cooks. The other strided sets are cached under a key holding the step, never under the content
 *    hash alone, and post no message on the nodes.
 **/
class CurveNetCookScheduler {
public:
    /**
     * @brief What a subscriber shows of a node.
     **/
    struct Published {
        /// The last good set, null before the first. Outdated while cooking or failed.
        CurveNetSampleSetConstPtr set;

        /// The content hash of the node that set was cooked for, 0 without a set or when a set
        /// shown through edits that kept coming may be older than any hash.
        U64 hash = 0;

        /// For a subscription whose extra demand is cooked apart, the last good set of that demand,
        /// null before the first: it holds the frames asked, every so many for a strided demand,
        /// while set holds every frame of the project range. Null otherwise.
        CurveNetSampleSetConstPtr viewSet;

        /// A newer set, or view set, is on its way.
        bool cooking = false;

        /// Of the node's own cook, from 0 to 1; 0 while its inputs cook.
        double progress = 0.;

        /// Why the last cook failed, empty when it did not. Stays until the next outcome.
        std::string error;

        /// The content hash of the node that error stands for, 0 without an error.
        U64 errorHash = 0;

        /// A cancel by the user stands for the node's state, its own or that of a node it reads or
        /// depends on: nothing cooks until that node changes. set stays the last good one.
        bool cancelled = false;

        /// The content hash of the node that cancel stands for, 0 when none stands.
        U64 cancelledHash = 0;

        /// The fully qualified name of the node the user cancelled, empty when none stands.
        std::string cancelledNode;
    };

    /**
     * @brief Where the Progress panel tasks of long cooks go, for tests: the headless application's
     * progress functions do nothing. update returns false for the user's Cancel.
     **/
    struct ProgressSink {
        std::function<void(const NodePtr& node, const std::string& message)> start;
        std::function<bool(const NodePtr& node, double progress)> update;
        std::function<void(const NodePtr& node)> end;
    };

    typedef std::function<void()> Callback;

private:
    struct Implementation;

public:
    /**
     * @brief Keeps a subscription alive. Destroy it on the main thread; it may outlive the node and
     * the scheduler, and may be destroyed inside a callback.
     **/
    class Subscription {
    public:
        ~Subscription();

        Subscription(const Subscription&) = delete;
        Subscription& operator=(const Subscription&) = delete;

        /**
         * @brief Asks for demand on top of the project range, such as the frames a view shows.
         * The node and everything upstream of it cook again when that changes the frames they are
         * asked for; an empty range asks for the project range alone. Round a view's frames with
         * CurveNetDemand::roundedToBlocks() so that scrolling does not cook at every step. Main
         * thread. A demand with a step above 1, or far from the project range, is cooked
         * apart from it, at that step, into Published::viewSet.
         **/
        void setExtraDemand(const CurveNetDemand& demand);

        CurveNetDemand extraDemand() const WARN_UNUSED_RETURN;

        /**
         * @brief What the subscriber is shown now: CurveNetCookScheduler::published() of the node,
         * with the view set of a strided extra demand. Main thread.
         **/
        Published published() const WARN_UNUSED_RETURN;

    private:
        friend class CurveNetCookScheduler;

        Subscription(const std::shared_ptr<Implementation>& scheduler,
                     std::uint64_t id);

        std::weak_ptr<Implementation> _scheduler;
        std::uint64_t _id;
    };

    /**
     * @brief app owns the scheduler and outlives it. Main thread.
     **/
    explicit CurveNetCookScheduler(AppInstance* app);

    /**
     * @brief Cancels every cook and waits for the running ones. Main thread.
     **/
    ~CurveNetCookScheduler();

    CurveNetCookScheduler(const CurveNetCookScheduler&) = delete;
    CurveNetCookScheduler& operator=(const CurveNetCookScheduler&) = delete;

    /**
     * @brief Keeps node cooked for as long as the result lives, starting now. callback runs on the
     * main thread, from the event loop, each time published() changes for node; it may subscribe,
     * unsubscribe, edit and delete nodes. A node that is not a CurveNetCookable publishes nothing. The
     * node is held weakly, and is cooked again when its deletion is undone. extraDemand is as
     * for Subscription::setExtraDemand(). Main thread.
     **/
    std::unique_ptr<Subscription> subscribe(const NodePtr& node,
                                            const Callback& callback,
                                            const CurveNetDemand& extraDemand = CurveNetDemand()) WARN_UNUSED_RETURN;

    /**
     * @brief What node has to show now. Without a subscription that involves it, only the set cached
     * for its current state, if any. Main thread.
     **/
    Published published(const NodePtr& node) const WARN_UNUSED_RETURN;

    /**
     * @brief The set cooked for the node's current state, null when there is none; for a node
     * whose cook depends on the frames asked of it, the newest set cooked for that state. It never cooks
     * and never waits for a cook. Any thread.
     **/
    CurveNetSampleSetConstPtr lookup(const NodePtr& node) const WARN_UNUSED_RETURN;

    CurveNetCache& cache() const WARN_UNUSED_RETURN;

    /**
     * @brief Cancels the cooks of node for the user, without waiting, and keeps it from cooking
     * again until its content hash changes; see the class comment. Main thread.
     **/
    void cancelByUser(const NodePtr& node);

    /**
     * @brief Sends the Progress panel tasks of long cooks to sink rather than to the application,
     * until it is called again with an empty sink. Main thread.
     **/
    void setProgressSinkForTesting(const ProgressSink& sink);

    /**
     * @brief Cancels every cook without waiting. Main thread.
     **/
    void cancelAll();

    /**
     * @brief Cancels every cook, waits for the running ones, then forgets every node and set.
     * Subscriptions stay. Main thread.
     **/
    void cancelAllAndWait();

    /**
     * @brief Cancels the cooks of node, in every project, and with wait returns once none runs. Any
     * thread but one that cooks.
     **/
    static void quitCooksOf(const CurveNetCookable* node,
                            bool wait);

    /**
     * @brief The jobs of node, in every project, that are not Finished: waiting for their inputs
     * or dependencies, queued or cooking. With submittedOnly, only those handed to the pool. A job
     * leaves the count once its cook has returned and its result is posted. Any thread. For tests.
     **/
    static int unfinishedCooksOf(const CurveNetCookable* node,
                                 bool submittedOnly) WARN_UNUSED_RETURN;

    /**
     * @brief Whether a subscription's extra demand is cooked apart from the project range, into
     * Published::viewSet: when it is strided, or when cooking it with the project range would
     * cook more than twice its frames in between.
     **/
    static bool isCookedApart(const CurveNetDemand& extraDemand,
                              const CurveNetDemand& projectRange) WARN_UNUSED_RETURN;

private:
    const std::unique_ptr<CurveNetCache> _cache;
    const std::shared_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetCookScheduler_h
