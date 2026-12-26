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

#ifndef Engine_Nodes_Scene_RenderDelegates_h
#define Engine_Nodes_Scene_RenderDelegates_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Free of USD, so that node headers and test mains compiled under Py_LIMITED_API can include it.

// Storm's HdRendererPlugin type name, the renderer every consumer starts with.
#define kRenderDelegateStormId "HdStormRendererPlugin"
// The built-in utility renderer's HdRendererPlugin type name, which plugInfo.json declares.
#define kRenderDelegateUtilityId "HdNatronUtilityRendererPlugin"
// The utility renderer's setting naming the render tags it draws, a VtTokenArray. When the host sets
// it, Hydra is asked to sync every purpose, so the utility renderer holds every purpose's geometry and
// showing or hiding one only changes what it draws.
#define kRenderDelegateUtilityShownTagsSetting "natron:shownRenderTags"
// The utility renderer's shutter, a GfVec2d of frames relative to the frame rendered, as the host
// resolved it from the camera and the renderer's settings; closed (both equal) for no motion blur.
#define kRenderDelegateUtilityShutterSetting "natron:shutterInterval"
// The camera within that shutter, and at the frame: a VtDoubleArray of times relative to the frame,
// increasing, and VtMatrix4dArrays of the view and projection matrices at each. Empty for a camera
// that does not blur.
#define kRenderDelegateUtilityCameraTimesSetting "natron:cameraMotionTimes"
#define kRenderDelegateUtilityCameraViewsSetting "natron:cameraMotionViews"
#define kRenderDelegateUtilityCameraProjectionsSetting "natron:cameraMotionProjections"
// Whether the utility renderer's frames are watched while they render, a bool, false when unset: a watched
// frame shows its samples so far every so often, while any other is read only once it is whole, which spares
// it reading the device back each sample.
#define kRenderDelegateUtilityProgressiveSetting "natron:progressive"
// Whether someone waits to see the utility renderer's frame, a bool set on each render, false when unset: its
// submissions to the GPU are kept short, so that its first sample shows and a stop takes hold soon.
#define kRenderDelegateUtilityInteractiveSetting "natron:interactive"

// The id of a Renderer menu entry that renders with the renderer the active render settings prim
// names (natron:renderer), Natron Utility when it names none (Storm if Natron Utility cannot load).
// No Hydra plug-in has it.
#define kRenderDelegateSceneDefaultId "sceneDefault"

NATRON_NAMESPACE_ENTER

/**
 * @brief The Hydra render delegates the process can render with, as HdRendererPluginRegistry
 * discovers them from the plug-in paths.
 *
 * Storm draws through the GL render thread's context; every other delegate renders without GL
 * (UsdImagingGLEngine with gpuEnabled off) and its AOVs are read back from CPU buffers.
 **/
namespace RenderDelegates {
struct Delegate {
    // The plug-in's type name, which projects store.
    std::string id;
    // The name a menu shows: "Storm" for Storm, the plugInfo displayName otherwise.
    std::string displayName;
    bool available = false;
    // Why it is unavailable: the loader's error, or the delegate's own reason.
    std::string error;
};

bool isStorm(const std::string& id);

/**
 * @brief Every delegate the registry knows, Storm first and the others in the registry's
 * order. Each is loaded once, on the first call, to learn whether it can render here; later
 * calls return what that found, as the registry never discovers plug-ins again. MT-safe.
 **/
std::vector<Delegate> list();

// The delegate of id, false if the registry has none of that id.
bool find(const std::string& id,
          Delegate* delegate);

/**
 * @brief The delegate Scene Default resolves to when the render settings prim names none: Natron Utility,
 * or Storm when Natron Utility cannot load here.
 **/
std::string sceneDefaultFallback();

/**
 * @brief Whether the delegate of id renders UsdLux light links and shadow links. False for an unknown id.
 * Scene Default answers for sceneDefaultFallback(): a caller with a stage resolves the renderer its
 * render settings prim names first.
 **/
bool honoursLightLinks(const std::string& id);
bool honoursShadowLinks(const std::string& id);

/**
 * @brief Whether the delegate of id renders UsdLux light filters on the lights' `light:filters`, and
 * limits each to its `filterLink` collection. A plain UsdLuxLightFilter has no parameters, so a delegate
 * that honours filters reads a renderer-specific filter type from it. False for an unknown id; Scene
 * Default answers as for honoursLightLinks.
 **/
bool honoursLightFilters(const std::string& id);
bool honoursFilterLinks(const std::string& id);

/**
 * @brief Whether the delegate of id renders a mesh with MeshLightAPI, or a volume with VolumeLightAPI, as
 * a light its LightAPI inputs (colour, intensity, exposure, materialSyncMode) drive. A delegate that
 * answers false may still light the scene with the bound material's emission. False for an unknown id;
 * Scene Default answers as for honoursLightLinks.
 **/
bool honoursMeshLights(const std::string& id);
bool honoursVolumeLights(const std::string& id);

/**
 * @brief The display names of the bundled renderers (Storm, Natron Utility, Cycles, MoonRay) for which
 * honours is false, in that order. Reads no plug-in, unlike list(): a node cannot tell which renderer
 * will render its scene, so it names them all.
 **/
std::vector<std::string> bundledWithout(bool (*honours)(const std::string& id));

/**
 * @brief The warning naming the bundled renderers for which honours (honoursMeshLights or
 * honoursVolumeLights) is false, which leave out the light inputs of what, such as "mesh lights";
 * empty when every one honours them.
 **/
std::string describeIgnoring(bool (*honours)(const std::string& id),
                             const std::string& what);

// The error a consumer shows when id cannot render: not installed, or unavailable and why.
std::string unavailableMessage(const std::string& id);

/**
 * @brief Adds the plug-ins of the plugInfo.json at path (a file, or a directory holding one) to
 * USD's plug-in registry. Only plug-ins registered before the first list() are seen.
 **/
void registerPluginDirectory(const std::string& path);

/**
 * @brief Tests only. The hook runs just before every Hydra render call of the viewport and of
 * USDRender, on the calling thread, so that a test can make the engine throw. Pass an empty
 * function to remove it.
 **/
void setRenderFaultHook(std::function<void()> hook);

/**
 * @brief Tests only. The hook runs on the calling thread right before the engine's Render() call
 * that follows the fault hook and a last check for a cancel, so it never runs for a render
 * cancelled while the fault hook ran. Pass an empty function to remove it.
 **/
void setRenderStartHook(std::function<void()> hook);

/**
 * @brief Tests only. While set, sceneDefaultFallback() treats Natron Utility as unavailable.
 **/
void setUtilityUnavailableForFallback(bool unavailable);

/**
 * @brief Moves each time the availability sceneDefaultFallback() reads changes, so that a cache of
 * what Scene Default resolved to can hold the generation it was resolved under. MT-safe.
 **/
std::uint64_t availabilityGeneration();

// Runs the hook if one is set.
void runRenderFaultHook();

// Runs the start hook if one is set.
void runRenderStartHook();
} // namespace RenderDelegates

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_RenderDelegates_h
