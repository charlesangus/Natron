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

#ifndef Engine_Nodes_Scene_EngineLifecycle_h
#define Engine_Nodes_Scene_EngineLifecycle_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

#include <tbb/task_arena.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief The process's one section in which a UsdImagingGLEngine is built or destroyed.
 *
 * Every UsdImagingGLEngine registers itself, on construction, in a static tracker of
 * usdImagingGL's engine.cpp, which keys its instances by name, and leaves it on destruction; the
 * tracker has no lock. HdSceneIndexPluginRegistry's registrations are not locked either, and an
 * engine walks them while it builds its scene index chain. Natron builds and destroys engines on
 * several threads at once (the scene view on the main thread, USDRender's render threads, the
 * progressive render's worker), so each of those steps must be inside a section.
 *
 * Sections are serialized across threads and nest on one thread. Hold one only around the
 * engine's construction or deletion, through run(): never wait on another thread inside one, as
 * that thread may be waiting to enter.
 *
 * The section also covers the render delegate's own construction and destruction, which happen
 * inside the engine's, under HfPluginRegistry's plug-in reference counts, which are not locked
 * either. A delegate that starts or ends a session there (Cycles, MoonRay's Arras) holds the
 * section that long.
 *
 * Lock order, with StormGLSection: a thread that may wait for both enters this section first. A
 * thread inside a StormGLSection never waits to enter this one, only tries (tryRun()), or it
 * would hold every Storm draw of the process, the viewers' included, behind another thread's
 * session ending. A thread the main thread waits for only tries either section.
 **/
namespace EngineLifecycle {
class Section {
public:
    Section();

    /**
     * @brief Enters only if no other thread is inside, never waiting: owns() says whether it did.
     * Always enters when this thread is inside already.
     **/
    explicit Section(std::try_to_lock_t);

    ~Section();

    bool owns() const WARN_UNUSED_RETURN
    {
        return _owns;
    }

private:
    Section(const Section&) = delete;
    Section& operator=(const Section&) = delete;

    bool _owns;
};

/**
 * @brief Runs body in a section, isolated from the TBB work outside it: an engine waits for its
 * own TBB tasks while it is built or destroyed, and the section, nesting on one thread, would
 * otherwise let that thread take up another engine's construction or destruction meanwhile.
 **/
template <typename F>
auto
run(F&& body) -> decltype(body())
{
    const Section section;

    return tbb::this_task_arena::isolate(std::forward<F>(body));
}

/**
 * @brief Runs body as run() does if a section can be entered without waiting, for a thread that
 * must not wait behind another one's construction or destruction. False, body not run, otherwise.
 **/
template <typename F>
bool
tryRun(F&& body)
{
    const Section section(std::try_to_lock);

    if (!section.owns()) {
        return false;
    }
    tbb::this_task_arena::isolate(std::forward<F>(body));

    return true;
}

/**
 * @brief A try-locker that keeps trying, waiting while it was last turned away: a thread entering
 * a section by waiting, from outside any, holds back for up to a tenth of a second while one is
 * and one was turned away within that time, so that steady traffic of those cannot keep it out for
 * good. One per try-locker, set from one thread at a time.
 **/
class TryWaiter {
public:
    TryWaiter() = default;

    ~TryWaiter();

    void setWaiting(bool waiting);

private:
    TryWaiter(const TryWaiter&) = delete;
    TryWaiter& operator=(const TryWaiter&) = delete;

    std::atomic<bool> _waiting { false };
};

/**
 * @brief tryRun(), the waiter waiting from a turn-away until it gets in.
 **/
template <typename F>
bool
tryRun(F&& body,
       TryWaiter* waiter)
{
    const Section section(std::try_to_lock);

    waiter->setWaiting(!section.owns());
    if (!section.owns()) {
        return false;
    }
    tbb::this_task_arena::isolate(std::forward<F>(body));

    return true;
}

// Whether the calling thread is inside a section.
bool isHeldOnThisThread() WARN_UNUSED_RETURN;

// How many TryWaiters are waiting.
int getTryWaiterCount() WARN_UNUSED_RETURN;

/**
 * @brief Deletes an engine held by its own type, UsdImagingGLEngine's destructor not being virtual.
 *
 * The renderer is neither stopped nor paused first: hdMoonray pauses by sending SIGSTOP to its
 * render process, which then cannot answer the SIGTERM that ends the session, and lives on until
 * Arras's wait for it runs out and SIGKILL follows.
 **/
template <typename Engine>
struct Deleter {
    void operator()(Engine* engine) const
    {
        if (!engine) {
            return;
        }
        run([engine]() { delete engine; });
    }
};

/**
 * @brief Registers every Natron scene index with HdSceneIndexPluginRegistry, then each one
 * addSceneIndexRegistration() has added since. Only engines built afterwards get them, so it is
 * called before any engine is built and again inside each construction's section. Once everything
 * is registered it returns without entering a section. MT-safe; may be called inside a section.
 **/
void registerAllSceneIndices();

/**
 * @brief Adds a registration for registerAllSceneIndices() to make, for a library the engine
 * cannot depend on. Each is made once, in the order added, after Natron's engine ones.
 **/
void addSceneIndexRegistration(void (*registration)());

// How many threads are inside a section now, and the most there have ever been at once.
int getThreadsInside() WARN_UNUSED_RETURN;
int getMaxThreadsInside() WARN_UNUSED_RETURN;

// How many outermost sections have been entered in this process.
std::uint64_t getSectionCount() WARN_UNUSED_RETURN;

/**
 * @brief Holds a section on a thread of its own from construction, which returns once it is
 * inside, until destruction or limitMs, whichever comes first; destruction joins the thread.
 * Stands in for another thread's slow construction or destruction. The limit lets a caller that
 * waits for the section while holding this, which must not, fail rather than hang.
 **/
class HoldForTesting {
public:
    explicit HoldForTesting(int limitMs);

    ~HoldForTesting();

private:
    HoldForTesting(const HoldForTesting&) = delete;
    HoldForTesting& operator=(const HoldForTesting&) = delete;

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};
} // namespace EngineLifecycle

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_EngineLifecycle_h
