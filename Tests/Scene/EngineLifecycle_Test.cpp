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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"

NATRON_NAMESPACE_USING

TEST(EngineLifecycleTest, EnginesMadeAndDestroyedOnManyThreadsAreMadeAndDestroyedOneAtATime)
{
    if (!RenderDelegates::unavailableMessage(kRenderDelegateUtilityId).empty()) {
        return;
    }
    const int threadCount = 6;
    const int enginesPerThread = 20;
    std::atomic<bool> start(false);
    std::atomic<int> built(0);
    std::vector<std::string> errors(threadCount);
    std::vector<std::thread> threads;
    for (int i = 0; i < threadCount; ++i) {
        threads.emplace_back([&, i]() {
            while (!start.load()) {
                std::this_thread::yield();
            }
            for (int n = 0; n < enginesPerThread; ++n) {
                if (!HydraRender::buildCpuEngineForTests(kRenderDelegateUtilityId, &errors[i])) {
                    return;
                }
                ++built;
            }
        });
    }
    start = true;
    for (std::thread& thread : threads) {
        thread.join();
    }

    for (const std::string& error : errors) {
        EXPECT_TRUE(error.empty()) << error;
    }
    EXPECT_EQ(threadCount * enginesPerThread, built.load());
    EXPECT_EQ(1, EngineLifecycle::getMaxThreadsInside());
    EXPECT_EQ(0, EngineLifecycle::getThreadsInside());
}
