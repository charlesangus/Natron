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
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/LiveTextureSceneIndex.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/MoonRayVolumeFields.h"
#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/StormIdPass.h"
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
// Set, inside a section, once registerAllSceneIndices() has made every registration added so far.
std::atomic<bool> gAllRegistered(false);

// Guarded by gLifecycleMutex.
bool gEngineIndicesRegistered = false;
std::vector<void (*)()> gAddedRegistrations;
std::size_t gAddedRegistered = 0;
} // anon namespace

namespace EngineLifecycle {
Section::Section()
{
    if (tDepth == 0) {
        gLifecycleMutex.lock();
        ++gSectionCount;
        const int inside = ++gThreadsInside;
        if (inside > gMaxThreadsInside.load()) {
            gMaxThreadsInside = inside;
        }
    }
    ++tDepth;
}

Section::~Section()
{
    if (--tDepth > 0) {
        return;
    }
    --gThreadsInside;
    gLifecycleMutex.unlock();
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
} // namespace EngineLifecycle

NATRON_NAMESPACE_EXIT
