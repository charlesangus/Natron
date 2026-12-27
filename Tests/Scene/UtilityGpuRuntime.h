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

#ifndef NATRON_TESTS_SCENE_UTILITYGPURUNTIME_H
#define NATRON_TESTS_SCENE_UTILITYGPURUNTIME_H

// For builds with NATRON_HAVE_GPU only. Include after Python.h and UsdIncludes.h.

#include "Global/Macros.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "Engine/AppManager.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#include "Gpu/GpuTestSelector.h"

NATRON_NAMESPACE_ENTER

// Puts a GPU context of the test's own in the application's place while it lives, created under the test's
// environment and able to pick a CPU-type device. Must outlive every engine of the test.
class UtilityGpuRuntime {
public:
    // A non-zero poolBudget caps the buffer pool, so that the frame runs out of device memory.
    explicit UtilityGpuRuntime(std::uint64_t poolBudget = 0)
    {
        GpuContextOptions options;
        std::shared_ptr<std::string> logged = std::make_shared<std::string>();

        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        options.infoLog = [logged](const std::string& line) {
            *logged = line;
        };

        std::unique_ptr<GpuContext> own(new GpuContext(options));

        if (!own->waitForInit(std::chrono::seconds(60)) || !own->isAvailable()) {
            unavailable = logged->empty() ? std::string("the GPU context did not come up") : *logged;

            return;
        }
        if (poolBudget) {
            own->runtime()->pool().setUserBudget(poolBudget);
        }
        _saved = appPTR->swapGpuContextForTests(std::move(own));
        _swapped = true;
    }

    ~UtilityGpuRuntime()
    {
        if (_swapped) {
            appPTR->swapGpuContextForTests(std::move(_saved));
        }
    }

    std::string missingSupport() const
    {
        return WavefrontGpu::missingSupport(*appPTR->getGpuContext()->runtime());
    }

    std::string missingRasterSupport() const
    {
        return WavefrontGpu::missingRasterSupport(appPTR->getGpuContext()->runtime()->device().info());
    }

    // Why there is no context; empty when there is one.
    std::string unavailable;

private:
    std::unique_ptr<GpuContext> _saved;
    bool _swapped = false;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_SCENE_UTILITYGPURUNTIME_H
