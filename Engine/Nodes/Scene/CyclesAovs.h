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

#ifndef Engine_Nodes_Scene_CyclesAovs_h
#define Engine_Nodes_Scene_CyclesAovs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "Engine/DeepCompaction.h"
#include "Engine/Nodes/Scene/AovLayers.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/HydraDeepHost.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/base/vt/dictionary.h>
#include <pxr/imaging/hd/sceneIndex.h>

PXR_NAMESPACE_OPEN_SCOPE
class UsdImagingGLEngine;
PXR_NAMESPACE_CLOSE_SCOPE

// Cycles' HdRendererPlugin type name.
#define kRenderDelegateCyclesId "HdCyclesPlugin"
// Cycles' HdRendererPlugin display name, which Hydra's scene index plug-in registry is keyed by.
#define kRenderDelegateCyclesDisplayName "Cycles"
// The setting Cycles' delegate subdivides meshes by, off by default.
#define kCyclesSubdivisionSurfacesKey "natron:subdivisionSurfaces"
// The merge distance the deep AOV is compacted by. Cycles merges paths within it as it renders; the
// host applies it, with HydraDeepHost.h's other three, to what it hands out.
#define kCyclesDeepMergeDistanceKey "cycles:film:deep_merge_threshold"

NATRON_NAMESPACE_ENTER

/**
 * @brief Where Cycles' Hydra delegate departs from the AOV conventions Storm's reading of them
 * assumes, and how an engine of it is set up.
 **/
namespace CyclesAovs {
bool isCycles(const std::string& renderer) WARN_UNUSED_RETURN;

/**
 * @brief Has Hydra tessellate the implicit surfaces (UsdGeom's Cube, Sphere, Cone, Cylinder,
 * Capsule and Plane) into meshes for every Cycles engine made after it. The engine hands a
 * delegate those prims as implicit-surface rprims, which Cycles does not take, and only Storm
 * registers the scene index that turns them into meshes, so Cycles would render none of them.
 * Polygonal meshes are then handed over as meshShadingSceneIndex() does, subdividing as the
 * withSubdivision() the engine is made in says, or not outside one. The points of points and meshes
 * with velocities move over the camera's shutter by them, at the stage's timeCodesPerSecond, as
 * Cycles blurs only sampled motion. Accelerations only act together with velocities. Point
 * instancer motion is not blurred, as the Cycles delegate has no motion path for instances. Must run before the engine is
 * made: its render index builds its scene index chain once. Safe to call any number of times from
 * any thread.
 **/
void registerSceneIndices();

// Whether settings, a Cycles engine's, have its delegate subdivide meshes.
bool subdivides(const std::map<std::string, PXR_NS::VtValue>& settings) WARN_UNUSED_RETURN;

/**
 * @brief Runs job, which makes a Cycles engine, so that its meshes are handed over as
 * meshShadingSceneIndex() does with subdivide. One job runs at a time.
 **/
void withSubdivision(bool subdivide, const std::function<void()>& job);

/**
 * @brief input, with every polygonal mesh shaded by Cycles as USD shades it. The delegate shades a
 * mesh smooth unless it is flagged flat-shaded, from its vertex normals or else from normals it
 * averages at shared points, and ignores uniform and faceVarying normals. A mesh without normals,
 * with uniform ones, or with faceVarying ones that are each face's own is flagged flat-shaded. One
 * whose faceVarying normals agree at every corner of each point gets them as vertex normals; one
 * with other faceVarying normals gets a point per face corner, its vertex and varying primvars
 * spread to the corners and its normals made vertex normals. With subdivides, the delegate's
 * subdivision setting on, a bilinear mesh is subdivided, ignoring its normals, and is left as
 * authored; otherwise it is shaded as a mesh of scheme none is.
 **/
PXR_NS::HdSceneIndexBaseRefPtr meshShadingSceneIndex(const PXR_NS::HdSceneIndexBaseRefPtr& input,
                                                     bool subdivides) WARN_UNUSED_RETURN;

/**
 * @brief What Cycles renders, for DelegateSupport::warningText(): its delegate's types and render
 * contexts, the implicit surfaces registerSceneIndices() has made meshes of, and the shader ids
 * hdCycles builds nodes of. Its prim types are empty when Cycles cannot be loaded.
 **/
const DelegateSupport::Support& support();

// The AOV whose render buffer hands out the frame's deep samples as a HydraDeepBuffer.
const PXR_NS::TfToken& deepAov();

// The compaction settings, a Cycles engine's, ask of its deep AOV; a missing one is its knob's default.
DeepCompaction::Settings deepCompaction(const std::map<std::string, PXR_NS::VtValue>& settings) WARN_UNUSED_RETURN;

/**
 * @brief What hdCycles could not take of the materials it renders (a shader type, a parameter, a
 * value, a connection or a setting), one line per material naming each, from its render stats.
 * Empty when it took everything.
 **/
std::string rejectionText(const PXR_NS::VtDictionary& renderStats) WARN_UNUSED_RETURN;

// The AOVs hdCycles renders, for a delegate that publishes no aovNames stat.
const std::vector<std::string>& catalogue();

/**
 * @brief The layout of a Cycles pass, "cycles:<pass>", or of a light group, "cycles:lightgroup:<group>",
 * which is the group's lighting in RGB. False for any other name.
 **/
bool passLayout(const std::string& aovName,
                AovLayers::Layout* layout) WARN_UNUSED_RETURN;

/**
 * @brief Sets up a Cycles engine just made, before its first render. Cycles scales the camera and
 * the geometry by its stageMetersPerUnit setting (0.01 unless set), which would put depth in
 * metres; it is set to 1 so that depth is in scene units, as Storm's.
 **/
void configureEngine(PXR_NS::UsdImagingGLEngine* engine);

/**
 * @brief The distance along the view axis of a value of Cycles' depth AOV. Cycles writes the
 * camera-space depth itself, not the window depth Storm does, and 1e10 where nothing was hit,
 * which becomes +inf.
 **/
float depthToDistance(float value) WARN_UNUSED_RETURN;

/**
 * @brief The instance index UsdImagingGLEngine::DecodeIntersection takes for a value of Cycles'
 * instanceId AOV. Cycles writes every ID AOV less one, so that the primId AOV holds Hydra's prim
 * index, but its instanceId attribute is already -1 on a prim that is not instanced and the
 * instance index on one that is; adding the one back gives those.
 **/
int instanceIndex(std::int32_t value) WARN_UNUSED_RETURN;

/**
 * @brief Runs job, which makes a Cycles engine, so that its CPU device renders on at most threads
 * threads; any count when threads <= 0. Cycles sizes its device from the TBB arena its session is
 * made in, once, and every session made while another lives takes the first one's count.
 **/
void withThreadBudget(int threads,
                      const std::function<void()>& job);
} // namespace CyclesAovs

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_CyclesAovs_h
