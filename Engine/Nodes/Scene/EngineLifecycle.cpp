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

#include "EngineLifecycle.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/LiveTextureSceneIndex.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/MoonRayVolumeFields.h"
#include "Engine/Nodes/Scene/NoMaterialFallback.h"
#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/StormDomeLightFilter.h"
#include "Engine/Nodes/Scene/StormIdPass.h"
#include "Engine/Nodes/Scene/StormLightUnitsFilter.h"
#include "Engine/Nodes/Scene/StormPrimvarClassFilter.h"
#include "Engine/Nodes/Scene/StormPtexBindingFilter.h"
#include "Engine/Nodes/Scene/StormTextureBudget.h"
#include "Engine/Nodes/Scene/StormVolumeDefaultMaterial.h"
#include "Engine/Nodes/Scene/StormVolumeMaterialFilter.h"

NATRON_NAMESPACE_ENTER

namespace {
std::mutex gLifecycleMutex;
thread_local int tDepth = 0;
std::atomic<int> gThreadsInside(0);
std::atomic<int> gMaxThreadsInside(0);
std::atomic<std::uint64_t> gSectionCount(0);
// How many TryWaiters are waiting.
std::atomic<int> gTryWaiters(0);
// The longest a blocking entrant holds back for them: past a try-locker's retry interval, short
// enough that the entrant, which may be a render thread, hardly notices.
const std::chrono::milliseconds kTryWaiterYield(100);
// When a TryWaiter was last turned away, in steady_clock ticks. One that has not tried for longer
// than kTryWaiterYield, a hidden view say, has stopped retrying and is not held back for.
std::atomic<std::chrono::steady_clock::rep> gLastTurnedAway(0);
// Set, inside a section, once registerAllSceneIndices() has made every registration added so far.
std::atomic<bool> gAllRegistered(false);

// Guarded by gLifecycleMutex.
bool gEngineIndicesRegistered = false;
std::vector<void (*)()> gAddedRegistrations;
std::size_t gAddedRegistered = 0;
} // anon namespace

namespace {
void
yieldToTryWaiters()
{
    if (gTryWaiters.load() == 0) {
        return;
    }
    const std::chrono::steady_clock::time_point turnedAway { std::chrono::steady_clock::duration(gLastTurnedAway.load()) };
    if ((std::chrono::steady_clock::now() - turnedAway) > kTryWaiterYield) {
        return;
    }
    const std::chrono::steady_clock::time_point until = std::chrono::steady_clock::now() + kTryWaiterYield;
    while ((gTryWaiters.load() > 0) && (std::chrono::steady_clock::now() < until)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void
noteEntered()
{
    ++gSectionCount;
    const int inside = ++gThreadsInside;
    if (inside > gMaxThreadsInside.load()) {
        gMaxThreadsInside = inside;
    }
}
} // anon namespace

namespace EngineLifecycle {
Section::Section()
    : _owns(true)
{
    if (tDepth == 0) {
        yieldToTryWaiters();
        gLifecycleMutex.lock();
        noteEntered();
    }
    ++tDepth;
}

Section::Section(std::try_to_lock_t)
    : _owns(true)
{
    if (tDepth == 0) {
        if (!gLifecycleMutex.try_lock()) {
            _owns = false;

            return;
        }
        noteEntered();
    }
    ++tDepth;
}

Section::~Section()
{
    if (!_owns || (--tDepth > 0)) {
        return;
    }
    --gThreadsInside;
    gLifecycleMutex.unlock();
}

bool
isHeldOnThisThread()
{
    return tDepth > 0;
}

TryWaiter::~TryWaiter()
{
    setWaiting(false);
}

void
TryWaiter::setWaiting(bool waiting)
{
    if (waiting) {
        gLastTurnedAway = std::chrono::steady_clock::now().time_since_epoch().count();
    }
    if (_waiting.exchange(waiting) == waiting) {
        return;
    }
    if (waiting) {
        ++gTryWaiters;
    } else {
        --gTryWaiters;
    }
}

int
getTryWaiterCount()
{
    return gTryWaiters.load();
}

void
registerAllSceneIndices()
{
    if (gAllRegistered.load(std::memory_order_acquire)) {
        return;
    }
    const Section section;

    if (!gEngineIndicesRegistered) {
        // Each goes at the start of its renderer's list for its phase, so of two in one phase the
        // later one here is applied to the scene first.
        SceneDrawFilter::registerForAllRenderers();
        CyclesAovs::registerSceneIndices();
        MoonRayAovs::registerSceneIndices();
        MoonRayVolumeFields::registerForMoonRay();
        StormLightUnitsFilter::registerForStorm();
        StormDomeLightFilter::registerForStorm();
        NoMaterialFallback::registerForRenderers();
        StormPrimvarClassFilter::registerForStorm();
        StormPtexBindingFilter::registerForStorm();
        StormTextureBudget::registerForStorm();
        StormVolumeMaterialFilter::registerForStorm();
        StormVolumeDefaultMaterial::registerForStorm();
        LiveTextureSceneIndex::registerSceneIndices();
        StormIdTasks::registerSceneIndex();
        gEngineIndicesRegistered = true;
    }
    while (gAddedRegistered < gAddedRegistrations.size()) {
        gAddedRegistrations[gAddedRegistered++]();
    }
    gAllRegistered.store(true, std::memory_order_release);
}

void
addSceneIndexRegistration(void (*registration)())
{
    const Section section;

    gAddedRegistrations.push_back(registration);
    gAllRegistered.store(false, std::memory_order_release);
}

int
getThreadsInside()
{
    return gThreadsInside.load();
}

int
getMaxThreadsInside()
{
    return gMaxThreadsInside.load();
}

std::uint64_t
getSectionCount()
{
    return gSectionCount.load();
}

struct HoldForTesting::Implementation {
    std::mutex mutex;
    std::condition_variable changed;
    bool inside = false;
    bool released = false;
    std::thread thread;
};

HoldForTesting::HoldForTesting(int limitMs)
    : _imp(new Implementation)
{
    Implementation* imp = _imp.get();
    imp->thread = std::thread([imp, limitMs]() {
        const Section section;
        std::unique_lock<std::mutex> lock(imp->mutex);
        imp->inside = true;
        imp->changed.notify_all();
        (void)imp->changed.wait_for(lock, std::chrono::milliseconds(limitMs), [imp]() { return imp->released; });
    });
    std::unique_lock<std::mutex> lock(imp->mutex);
    imp->changed.wait(lock, [imp]() { return imp->inside; });
}

HoldForTesting::~HoldForTesting()
{
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        _imp->released = true;
    }
    _imp->changed.notify_all();
    _imp->thread.join();
}
} // namespace EngineLifecycle

NATRON_NAMESPACE_EXIT
