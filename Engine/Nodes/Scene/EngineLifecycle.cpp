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
#include <mutex>
#include <vector>

#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/LiveTextureSceneIndex.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/StormIdPass.h"
#include "Engine/Nodes/Scene/StormPtexBindingFilter.h"
#include "Engine/Nodes/Scene/StormTextureBudget.h"

NATRON_NAMESPACE_ENTER

namespace {
std::mutex gLifecycleMutex;
thread_local int tDepth = 0;
std::atomic<int> gThreadsInside(0);
std::atomic<int> gMaxThreadsInside(0);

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
    const Section section;

    if (!gEngineIndicesRegistered) {
        // Each goes at the start of its renderer's list for its phase, so of two in one phase the
        // later one here is applied to the scene first.
        SceneDrawFilter::registerForAllRenderers();
        CyclesAovs::registerSceneIndices();
        MoonRayAovs::registerSceneIndices();
        StormPtexBindingFilter::registerForStorm();
        StormTextureBudget::registerForStorm();
        LiveTextureSceneIndex::registerSceneIndices();
        StormIdTasks::registerSceneIndex();
        gEngineIndicesRegistered = true;
    }
    while (gAddedRegistered < gAddedRegistrations.size()) {
        gAddedRegistrations[gAddedRegistered++]();
    }
}

void
addSceneIndexRegistration(void (*registration)())
{
    const Section section;

    gAddedRegistrations.push_back(registration);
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
} // namespace EngineLifecycle

NATRON_NAMESPACE_EXIT
