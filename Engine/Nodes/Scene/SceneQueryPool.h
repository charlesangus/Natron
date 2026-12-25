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

#ifndef Engine_Nodes_Scene_SceneQueryPool_h
#define Engine_Nodes_Scene_SceneQueryPool_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Long-lived stages for code that queries a scene it does not display: a node reading its
 * upstream, a test checking a payload. A caller borrows a stage synced to the payload it needs,
 * reads it, and gives it back; nobody else touches the stage meanwhile. The pool hands out the
 * idle stage closest to the payload (the same stack, else the one sharing the longest base), so
 * consecutive queries along a chain, or of a stack one edit away, move a few sublayers instead
 * of composing a new stage.
 *
 * Every borrower names its load set; whose it is depends on what the borrower serves:
 *   - a node's authoring, menus and knob refreshes during an evaluation: that evaluation's set
 *     (the viewer's, a Scene Graph panel's own), as the node's input context gives it
 *   - outside an evaluation: the set of the most recently active viewer whose scene input
 *     reaches the node, mapped down to the node's input, else none
 *   - a reader of known paths: the owner's set widened by SceneLoadSet::withPaths for just
 *     those paths and the prims on the way to them
 *   - renders, USDWrite, scripts, and metadata built off the main thread: SceneLoadSet::everything()
 *     with the reason at the call site
 *
 * Bounded: past the capacity, the least recently returned idle stages are dropped. Idle stages
 * are dropped too on a cache purge and when a project closes (SceneCaches). MT-safe.
 **/
class SceneQueryPool {
public:
    /**
     * @brief Exclusive use of one stage, given back to the pool when the lease is destroyed or
     * released. A lease holds a SceneWriteBarrier::ReadScope, so it is used and ended on the
     * thread that borrowed it, and a layer reload waits for it to end.
     **/
    class Lease {
    public:
        Lease();

        Lease(Lease&& other);

        Lease& operator=(Lease&& other);

        ~Lease();

        bool isValid() const;

        // Whether borrow() gave up on the stage because its caller aborted; such a lease is invalid.
        bool wasAborted() const;

        // The stage, composing the borrowed payload. Null for an invalid lease.
        PXR_NS::UsdStageRefPtr getStage() const;

        // The borrowed payload's projections whose camera the stage lacks.
        std::vector<SceneProjectionCameras::Unresolved> getUnresolvedProjections() const;

        // The lens maps of the borrowed payload's projections the stage resolved.
        LiveTextureSourceList getProjectionLensMaps() const;

        // SceneStage::getPendingLensMaps() of the stage: load them with the lease released, then borrow again.
        std::vector<SceneLensMaps::Request> getPendingLensMaps() const;

        // How many times the stage's payload inclusion has changed in its life.
        U64 getLoadEditCount() const;

        // Gives the stage back now.
        void release();

    private:
        friend class SceneQueryPool;

        SceneQueryPool* _pool;
        std::unique_ptr<SceneStage> _stage;
        std::unique_ptr<SceneWriteBarrier::ReadScope> _read;
        bool _aborted;
    };

    // The process-wide pool, sized to the machine's hardware threads.
    static SceneQueryPool& instance();

    explicit SceneQueryPool(std::size_t capacity);

    ~SceneQueryPool();

    /**
     * @brief A stage composing payload with the payloads of loadSet included, every one for a
     * null or empty set (SceneLoadSet::everything()). Returns an invalid lease with *errorMessage
     * set when OpenUSD is unusable. Prefers an idle stage that already includes the same
     * payloads, then the one whose load set differs least, and loads and unloads only the
     * difference. A stage borrowed again with the set it was given back with loads nothing.
     *
     * With an empty aborted, the stage is synced on the calling thread. Otherwise an idle stage
     * that is synced to payload with the same set already is taken at once, and any other is
     * built on a worker thread while the caller waits, asking aborted every few milliseconds. Once
     * it answers true, borrow() returns an invalid lease whose wasAborted() is true, with
     * *errorMessage untouched, and the build goes on: its stage joins the idle ones when done. A
     * borrower takes over a build of the same stack and set only when every borrower waiting on
     * it has aborted, so live borrowers of one key still build in parallel. A borrower aborted
     * already when it calls starts no build. After stopBuilds(), stages are synced on the calling
     * thread again.
     **/
    Lease borrow(const ScenePayload& payload,
                 const SceneLoadSetPtr& loadSet,
                 std::string* errorMessage,
                 const std::function<bool()>& aborted = std::function<bool()>());

    /**
     * @brief Drops every idle stage, and the layers only they kept open. A build started before
     * that no borrower waits on any more stops at its next checkpoint, and its stage is dropped
     * rather than made idle, as is the stage of one that finishes anyway.
     **/
    void releaseIdle();

    /**
     * @brief Stops every build at its next checkpoint, a borrower still waiting on one getting an
     * error, and waits up to waitMs (for good when negative) for the worker threads to end.
     * Whether they all did. borrow() builds on the calling thread from then on. For the end of the
     * process, before OpenUSD and SceneTeardown go away; the destructor does it too.
     **/
    bool stopBuilds(int waitMs);

    std::size_t getNumIdle() const;

    std::size_t getCapacity() const;

    // How many stages borrow() has started building on a worker thread.
    U64 getNumBuildsStarted() const;

    // How many of those are not done yet.
    std::size_t getNumBuilding() const;

    // How many of those a stop ended before they were done.
    U64 getNumBuildsStopped() const;

    // Called, if set, on a build's worker thread once its stage is made and just before it syncs
    // it. Lets a test hold a build ahead of a stop checkpoint. Set it before the first borrow.
    void setBuildSyncHookForTests(const std::function<void()>& hook);

private:
    struct Build;

    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    void giveBack(std::unique_ptr<SceneStage> stage);

    // The idle stage closest to payload, or _idle.end(); sets *exact when it composes payload
    // with loadSet. With _mutex held, as takeIdle().
    std::list<std::unique_ptr<SceneStage>>::iterator findClosestIdle(const ScenePayload& payload,
                                                                     const SceneLoadSetPtr& loadSet,
                                                                     bool* exact);

    std::unique_ptr<SceneStage> takeIdle(std::list<std::unique_ptr<SceneStage>>::iterator it);

    // Adds stage to the idle ones and returns the one dropped past the capacity, if any. With _mutex held.
    std::unique_ptr<SceneStage> pushIdle(std::unique_ptr<SceneStage> stage);

    void startWorker(const std::function<void()>& job);

    void runBuild(const std::shared_ptr<Build>& build);

    const std::size_t _capacity;
    mutable std::mutex _mutex;
    std::condition_variable _buildDone;
    // Most recently returned first.
    std::list<std::unique_ptr<SceneStage>> _idle;
    std::list<std::shared_ptr<Build>> _building;
    U64 _numBuildsStarted;
    U64 _numBuildsStopped;
    std::function<void()> _buildSyncHook;
    // Advanced by releaseIdle(): a build started under an older generation composes layers that were let go of.
    U64 _generation;
    bool _shuttingDown;
    // Never taken with _mutex held.
    std::mutex _workersMutex;
    std::list<Worker> _workers;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneQueryPool_h
