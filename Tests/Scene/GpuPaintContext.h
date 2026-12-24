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

#ifndef Tests_Scene_GpuPaintContext_h
#define Tests_Scene_GpuPaintContext_h

#include <chrono>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "Engine/AppManager.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Gpu/GpuTexelPaint.h"
#include "Engine/GpuContext.h"
#include "Gpu/GpuTestDevice.h"
#endif

NATRON_NAMESPACE_ENTER

/**
 * @brief For the life of the object, the application's GPU context is one that can lay Solid
 * strokes, when a device exists. The test application's context refuses a software device, so the
 * context is swapped for one forced onto the CPU fallback device, made once per process. Without a
 * device, active() is false and the application's context is left alone: the strokes are laid on
 * the CPU. A missing device fails the test where NATRON_TEST_REQUIRE_GPU asks for one.
 **/
class GpuPaintContext {
public:
    GpuPaintContext()
    {
#ifdef NATRON_HAVE_GPU
        GpuContext* app = appPTR->getGpuContext();
        if (app) {
            app->waitForInit(std::chrono::seconds(60));
        }
        if (!app || !app->isAvailable()) {
            Forced& forced = forcedContext();
            if (!forced.tried) {
                forced.tried = true;
                forced.make();
            }
            if (!forced.context) {
                if (gputest::deviceRequired(forced.message)) {
                    ADD_FAILURE() << "no usable Vulkan device: " << forced.message;
                }
            } else {
                _held = appPTR->swapGpuContextForTests(std::move(forced.context));
                _swapped = true;
            }
        }
        GpuContext* now = appPTR->getGpuContext();
        _active = now && now->isAvailable() && now->runtime() && gpu::GpuTexelPaint::supported(now->runtime()->device());
#endif
    }

    ~GpuPaintContext()
    {
#ifdef NATRON_HAVE_GPU
        if (_swapped) {
            forcedContext().context = appPTR->swapGpuContextForTests(std::move(_held));
        }
#endif
    }

    GpuPaintContext(const GpuPaintContext&) = delete;
    GpuPaintContext& operator=(const GpuPaintContext&) = delete;

    // Whether a Solid stroke laid with Context::gpu set goes to the GPU.
    bool active() const { return _active; }

private:
#ifdef NATRON_HAVE_GPU
    struct Forced {
        bool tried = false;
        std::unique_ptr<GpuContext> context;
        std::string message;

        void make()
        {
            GpuContextOptions options;
            options.mode = GpuResolvedMode::Force;
            options.device = gputest::cpuFallbackSelector();
            std::shared_ptr<std::string> unavailable = std::make_shared<std::string>();
            options.infoLog = [unavailable](const std::string& line) {
                *unavailable = line;
            };
            std::unique_ptr<GpuContext> made(new GpuContext(options));
            if (made->waitForInit(std::chrono::seconds(60)) && made->isAvailable()) {
                context = std::move(made);
            } else {
                message = unavailable->empty() ? std::string("no Vulkan device") : *unavailable;
            }
        }
    };

    // Kept for the process: a device is costly to make, and the context is out of the application
    // only while a test holds it.
    static Forced& forcedContext()
    {
        static Forced forced;

        return forced;
    }

    std::unique_ptr<GpuContext> _held;
    bool _swapped = false;
#endif
    bool _active = false;
};

NATRON_NAMESPACE_EXIT

#endif // Tests_Scene_GpuPaintContext_h
