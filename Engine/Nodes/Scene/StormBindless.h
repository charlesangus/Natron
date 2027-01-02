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

#ifndef Engine_Nodes_Scene_StormBindless_h
#define Engine_Nodes_Scene_StormBindless_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

// Free of USD and of any GL header, so the decision can be tested without a context.

NATRON_NAMESPACE_ENTER

/**
 * @brief Whether Storm uses bindless textures (ARB_bindless_texture) in this process.
 *
 * Without them every textured material is its own texture binding, so Storm batches textured
 * draw items apart and draws the small batches it merges one item at a time, rebinding textures in
 * between, instead of with one multi-draw-indirect call. Heavy textured scenes then spend their
 * frame on the CPU. Bindless textures put those items back on multi-draw-indirect.
 *
 * HgiGL reads HGIGL_ENABLE_BINDLESS_TEXTURE, default off, once per process, when the first HgiGL
 * is made, and has no other switch; so the only way to turn it on is to set that environment
 * variable before any engine exists. HgiGL still turns bindless off on a context without the
 * extension, whatever the variable says.
 *
 * NATRON_STORM_BINDLESS_TEXTURES overrides the automatic choice: "on" uses bindless on any driver
 * with the extension, "off" never does, "auto" (or unset) uses it only on drivers it has been
 * tested on. A HGIGL_ENABLE_BINDLESS_TEXTURE set in the environment is left to HgiGL as it is.
 **/
namespace StormBindless {
enum class Request {
    automatic,
    on,
    off,
};

// NATRON_STORM_BINDLESS_TEXTURES's value: null, empty or anything unrecognised is automatic.
Request parseRequest(const char* value) WARN_UNUSED_RETURN;

struct Driver {
    std::string vendor; // GL_VENDOR
    std::string renderer; // GL_RENDERER
    bool bindlessTextures = false; // GL_ARB_bindless_texture
    bool multiDrawIndirect = false; // GL 4.5 or GL_ARB_multi_draw_indirect
};

enum class Outcome {
    enabled,
    forcedOn,
    setInEnvironment,
    noExtension,
    turnedOff,
    noMultiDrawIndirect,
    softwareRenderer,
    untestedDriver,
};

struct Decision {
    bool enable = false;
    Outcome outcome = Outcome::noExtension;
};

// Drivers bindless textures are used on automatically: NVIDIA's own alone, the only one Storm's bindless path has been seen to work on.
bool isTestedDriver(const Driver& driver) WARN_UNUSED_RETURN;

/**
 * @brief The choice for a driver. @p hgiVariableSet is whether HGIGL_ENABLE_BINDLESS_TEXTURE is in the
 * environment already.
 **/
Decision decide(const Driver& driver,
                Request request,
                bool hgiVariableSet) WARN_UNUSED_RETURN;

const char* describe(Outcome outcome) WARN_UNUSED_RETURN;

/**
 * @brief Decides from the current GL context and sets HGIGL_ENABLE_BINDLESS_TEXTURE when it
 * enables. Call it with the context current, inside an EngineLifecycle section, right before an
 * engine is built. Decides once per process; does nothing while no context is current, in which
 * case HgiGL does not read the variable either.
 **/
void configureForCurrentContext();

// The decision configureForCurrentContext() made, and whether it has made one.
bool getDecision(Decision* decision) WARN_UNUSED_RETURN;

/**
 * @brief What HD_ENABLE_GPU_FRUSTUM_CULLING is set to for NATRON_STORM_GPU_CULLING's request, or
 * null to leave it. Storm reads that variable once per process, at its first draw batch: "0" makes
 * it cull draw items on the CPU and draw every instance of an instanced one, "1" is its default of
 * culling on the GPU, instances one by one. Automatic, or the variable set in the environment
 * already (@p hdVariableSet), leaves it. configureForCurrentContext() applies it.
 **/
const char* gpuCullingValue(Request request,
                            bool hdVariableSet) WARN_UNUSED_RETURN;
} // namespace StormBindless

/**
 * @brief Wraps garch's glEnable and glDisable to report when Storm's cull pass begins and ends.
 *
 * HgiGL binds the cull's pipeline, which draws with the rasterizer off, by enabling
 * GL_RASTERIZER_DISCARD, and the next drawing pipeline by disabling it. The callbacks run on the
 * thread that made the GL call, the begin one before the real glEnable and the end one after the
 * real glDisable, and must be cheap.
 **/
namespace StormCullHook {
using Callback = void (*)();

// Once garch has loaded GL, which building an engine does first. Later calls do nothing.
void install(Callback onCullBegin, Callback onCullEnd);

bool installed() WARN_UNUSED_RETURN;
} // namespace StormCullHook

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_StormBindless_h
