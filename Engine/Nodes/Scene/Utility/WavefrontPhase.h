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

#ifndef Engine_Nodes_Scene_Utility_WavefrontPhase_h
#define Engine_Nodes_Scene_Utility_WavefrontPhase_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

// The phases of a GPU frame, as the render stats' renderProgressAnnotation names them.
#define kWavefrontPhaseCompile "compiling the GPU kernels"
#define kWavefrontPhaseShading "preparing the materials and textures"
#define kWavefrontPhaseScene "building the scene on the GPU"
#define kWavefrontPhaseTables "uploading the scene to the GPU"
#define kWavefrontPhaseTextures "uploading the textures to the GPU"
#define kWavefrontPhaseDraw "drawing on the GPU"

NATRON_NAMESPACE_ENTER

/**
 * @brief What a GPU frame says it is doing: the phase it is in and how many of its steps, such as submissions
 * waited for or kernels compiled, have completed. The render stats report it, so that a frame whose steps keep
 * completing reads as progress however long it takes, while one stuck in a step does not. Recording is two
 * atomic stores; text() is the only part that allocates. MT-safe.
 **/
class WavefrontPhase {
public:
    // name must outlive the frame, as it is kept rather than copied: one of the kWavefrontPhase names.
    void enter(const char* name)
    {
        _name.store(name, std::memory_order_relaxed);
        step();
        delayForTests();
    }

    void step()
    {
        _steps.fetch_add(1, std::memory_order_relaxed);
    }

    // Says nothing until the next enter().
    void clear()
    {
        _name.store(nullptr, std::memory_order_relaxed);
    }

    // Empty after clear(). The step count never goes back, so text() differs after every step.
    std::string text() const
    {
        const char* name = _name.load(std::memory_order_relaxed);

        if (!name) {
            return std::string();
        }

        return std::string(name) + ", GPU step " + std::to_string(_steps.load(std::memory_order_relaxed));
    }

    // For tests: each of the next phases calls to enter(), in any frame of the process, holds its frame for delay
    // once the phase is named.
    static void delayPhasesForTests(std::chrono::milliseconds delay,
                                    int phases)
    {
        testDelayMs().store(delay.count(), std::memory_order_relaxed);
        testDelaysLeft().store(phases, std::memory_order_relaxed);
    }

private:
    static std::atomic<int>& testDelaysLeft()
    {
        static std::atomic<int> left { 0 };

        return left;
    }

    static std::atomic<std::int64_t>& testDelayMs()
    {
        static std::atomic<std::int64_t> ms { 0 };

        return ms;
    }

    static void delayForTests()
    {
        std::atomic<int>& left = testDelaysLeft();
        int now = left.load(std::memory_order_relaxed);

        while (now > 0 && !left.compare_exchange_weak(now, now - 1, std::memory_order_relaxed)) {
        }
        if (now > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(testDelayMs().load(std::memory_order_relaxed)));
        }
    }

    std::atomic<const char*> _name { nullptr };
    std::atomic<std::uint64_t> _steps { 0 };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_WavefrontPhase_h
