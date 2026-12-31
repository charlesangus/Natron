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

#include "StormBindless.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#include <pxr/imaging/garch/glApi.h>

#include "Engine/Nodes/Scene/HydraGLContext.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace StormBindless {
namespace {
    const char* const kRequestVariable = "NATRON_STORM_BINDLESS_TEXTURES";
    const char* const kHgiVariable = "HGIGL_ENABLE_BINDLESS_TEXTURE";
    const char* const kCullingRequestVariable = "NATRON_STORM_GPU_CULLING";
    const char* const kHdCullingVariable = "HD_ENABLE_GPU_FRUSTUM_CULLING";

    std::string
    lowered(const std::string& text)
    {
        std::string lower = text;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });

        return lower;
    }

    bool
    contains(const std::string& lowerText,
             const char* lowerWord)
    {
        return lowerText.find(lowerWord) != std::string::npos;
    }

    std::mutex gMutex;
    bool gDecided = false;
    Decision gDecision;
} // anonymous namespace

Request
parseRequest(const char* value)
{
    if (!value) {
        return Request::automatic;
    }
    const std::string lower = lowered(value);
    if ((lower == "on") || (lower == "1") || (lower == "true") || (lower == "yes")) {
        return Request::on;
    }
    if ((lower == "off") || (lower == "0") || (lower == "false") || (lower == "no")) {
        return Request::off;
    }

    return Request::automatic;
}

bool
isTestedDriver(const Driver& driver)
{
    const std::string vendor = lowered(driver.vendor);
    const std::string renderer = lowered(driver.renderer);
    // Mesa's layered and virtual drivers report the host GPU's name in GL_RENDERER, and their
    // bindless support is the layer's, not the GPU driver's.
    if (contains(renderer, "zink") || contains(renderer, "virgl") || contains(renderer, "svga3d") || contains(renderer, "d3d12")) {
        return false;
    }

    return vendor == "nvidia corporation";
}

Decision
decide(const Driver& driver,
       Request request,
       bool hgiVariableSet)
{
    Decision decision;
    if (hgiVariableSet) {
        decision.outcome = Outcome::setInEnvironment;

        return decision;
    }
    if (!driver.bindlessTextures) {
        decision.outcome = Outcome::noExtension;

        return decision;
    }
    if (request == Request::off) {
        decision.outcome = Outcome::turnedOff;

        return decision;
    }
    if (request == Request::on) {
        decision.enable = true;
        decision.outcome = Outcome::forcedOn;

        return decision;
    }
    // Without multi-draw-indirect Storm draws each item on its own anyway, so bindless would only
    // add driver risk.
    if (!driver.multiDrawIndirect) {
        decision.outcome = Outcome::noMultiDrawIndirect;

        return decision;
    }
    if (isSoftwareGLRendererName(driver.renderer)) {
        decision.outcome = Outcome::softwareRenderer;

        return decision;
    }
    if (!isTestedDriver(driver)) {
        decision.outcome = Outcome::untestedDriver;

        return decision;
    }
    decision.enable = true;
    decision.outcome = Outcome::enabled;

    return decision;
}

const char*
describe(Outcome outcome)
{
    switch (outcome) {
    case Outcome::enabled:
        return "enabled";
    case Outcome::forcedOn:
        return "enabled by NATRON_STORM_BINDLESS_TEXTURES";
    case Outcome::setInEnvironment:
        return "left to HGIGL_ENABLE_BINDLESS_TEXTURE";
    case Outcome::noExtension:
        return "off: no GL_ARB_bindless_texture";
    case Outcome::turnedOff:
        return "off: turned off by NATRON_STORM_BINDLESS_TEXTURES";
    case Outcome::noMultiDrawIndirect:
        return "off: no multi-draw-indirect";
    case Outcome::softwareRenderer:
        return "off: software renderer";
    case Outcome::untestedDriver:
        return "off: driver not tested with bindless textures";
    }

    return "unknown";
}

void
configureForCurrentContext()
{
    std::lock_guard<std::mutex> lock(gMutex);

    if (gDecided || !GarchGLApiLoad()) {
        return;
    }
    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    if (!version) {
        return;
    }
    const char* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    Driver driver;
    driver.vendor = vendor ? vendor : "";
    driver.renderer = renderer ? renderer : "";
    // The flags HgiGL itself reads, from the context garch first loaded in.
    driver.bindlessTextures = GARCH_GLAPI_HAS(ARB_bindless_texture);
    driver.multiDrawIndirect = GARCH_GLAPI_HAS(VERSION_4_5) || GARCH_GLAPI_HAS(ARB_multi_draw_indirect);

    gDecision = decide(driver, parseRequest(std::getenv(kRequestVariable)), std::getenv(kHgiVariable) != nullptr);
    gDecided = true;
    if (gDecision.enable) {
        // Other threads may be reading the environment, but this runs once per process and HgiGL
        // offers no other switch.
        ::setenv(kHgiVariable, "1", 0);
    }
    const char* culling = gpuCullingValue(parseRequest(std::getenv(kCullingRequestVariable)), std::getenv(kHdCullingVariable) != nullptr);
    if (culling) {
        ::setenv(kHdCullingVariable, culling, 0);
        std::fprintf(stderr, "Storm GPU frustum culling %s by %s\n", (culling[0] == '1') ? "on" : "off", kCullingRequestVariable);
    }
    std::fprintf(stderr, "Storm bindless textures %s (%s, %s)\n", describe(gDecision.outcome), driver.vendor.c_str(), driver.renderer.c_str());
}

const char*
gpuCullingValue(Request request,
                bool hdVariableSet)
{
    if (hdVariableSet || (request == Request::automatic)) {
        return nullptr;
    }

    return (request == Request::on) ? "1" : "0";
}

bool
getDecision(Decision* decision)
{
    std::lock_guard<std::mutex> lock(gMutex);

    if (decision) {
        *decision = gDecision;
    }

    return gDecided;
}
} // namespace StormBindless

namespace StormCullHook {
namespace {
    Callback gOnBegin = nullptr;
    Callback gOnEnd = nullptr;
    PFNGLENABLEPROC gEnable = nullptr;
    PFNGLDISABLEPROC gDisable = nullptr;
    std::atomic<bool> gInstalled { false };

    void
    hookedEnable(GLenum cap)
    {
        if (cap == GL_RASTERIZER_DISCARD) {
            gOnBegin();
        }
        gEnable(cap);
    }

    void
    hookedDisable(GLenum cap)
    {
        gDisable(cap);
        if (cap == GL_RASTERIZER_DISCARD) {
            gOnEnd();
        }
    }
} // anonymous namespace

void
install(Callback onCullBegin,
        Callback onCullEnd)
{
    static std::once_flag once;
    std::call_once(once, [onCullBegin, onCullEnd]() {
        namespace gl = PXR_NS::internal::GLApi;
        if (!gl::glEnable || !gl::glDisable || !onCullBegin || !onCullEnd) {
            return;
        }
        gOnBegin = onCullBegin;
        gOnEnd = onCullEnd;
        gEnable = gl::glEnable;
        gDisable = gl::glDisable;
        gl::glEnable = &hookedEnable;
        gl::glDisable = &hookedDisable;
        gInstalled.store(true, std::memory_order_release);
    });
}

bool
installed()
{
    return gInstalled.load(std::memory_order_acquire);
}
} // namespace StormCullHook

NATRON_NAMESPACE_EXIT
