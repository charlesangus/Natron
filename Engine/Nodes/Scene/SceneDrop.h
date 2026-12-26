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

#ifndef Engine_Nodes_Scene_SceneDrop_h
#define Engine_Nodes_Scene_SceneDrop_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <limits>
#include <vector>

#include "Engine/Nodes/Scene/SceneRayCaster.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Settles prims or instances onto the surfaces below them, without physics: each target
 * moves along a direction until it first touches the meshes a SceneRayCaster hits, then optionally
 * turns so that its up axis follows the surface normal. Targets never collide with one another.
 *
 * Matrices are row-vector Gf matrices, a point being placed by p * world.
 **/
namespace SceneDrop {
enum DirectionEnum {
    eDirectionNegativeYWorld = 0,
    eDirectionNegativeZWorld,
    eDirectionNegativeXWorld,
    // Opposite the target's Up Axis, as its world matrix turns it.
    eDirectionDownLocalAxis,
    eDirectionCustom
};

enum ContactEnum {
    // The target's bounds touch the surface; a target with empty bounds falls back to its pivot.
    eContactBoundsBottom = 0,
    // The origin of the target's local space lands on the surface.
    eContactPivot
};

struct Options {
    DirectionEnum direction = eDirectionNegativeYWorld;
    // In world space; need not be normalized.
    PXR_NS::GfVec3d customDirection { 0., -1., 0. };
    ContactEnum contact = eContactBoundsBottom;
    bool alignToNormal = false;
    // In the target's local space.
    PXR_NS::GfVec3d upAxis { 0., 1., 0. };
    // 0 keeps the target's orientation, 1 turns its up axis onto the surface normal.
    double alignAmount = 1.;
    // Along the surface normal, after the target touches it.
    double offset = 0.;
    // Rays start above the top of the target's bounds, so that a target already sunk into the
    // surface rises back onto it.
    bool searchFromAbove = true;
    // How far a target may travel to the surface; one that would travel further misses. Zero or
    // less sets no limit.
    double maxDistance = std::numeric_limits<double>::infinity();
};

struct Target {
    PXR_NS::GfMatrix4d world { 1. };
    // In the target's local space.
    PXR_NS::GfRange3d bounds;
    // The boxes of the target's own pieces in its local space, which Bounds Bottom touches the
    // surface with when there are any: a group's bounds also cover the gaps between its pieces,
    // where ground rising under one piece slips between the rays cast from the group's corners.
    // Borrowed, as every instance of a prototype shares its pieces; null for none.
    const std::vector<PXR_NS::GfBBox3d>* parts = nullptr;
    // Should leave out the target itself, so that it never lands on its own geometry. Borrowed,
    // as every target of a drop shares it; null hits everything.
    const SceneRayCaster::Filter* filter = nullptr;
};

struct Result {
    bool hit = false;
    // The target's world matrix after the drop; unchanged on a miss.
    PXR_NS::GfMatrix4d world { 1. };
    PXR_NS::GfVec3d point { 0., 0., 0. };
    // Facing against the direction of travel.
    PXR_NS::GfVec3d normal { 0., 0., 0. };
    // How many rays the drop cast.
    std::size_t rays = 0;
};

struct Shape {
    PXR_NS::GfRange3d bounds;
    std::vector<PXR_NS::GfBBox3d> parts;
};

/**
 * @brief The bounds and parts of a target for prim: its geometry in its own space, then placed by
 * placement, measured at the preferred purposes or, when those find none, at the fallback ones.
 * Each gprim and point instancer at or under prim is one part.
 **/
Shape measure(const PXR_NS::UsdPrim& prim,
              PXR_NS::UsdGeomBBoxCache& preferred,
              PXR_NS::UsdGeomBBoxCache& fallback,
              const PXR_NS::GfMatrix4d& placement = PXR_NS::GfMatrix4d(1.));

// The normalized world direction target travels in; zero when the options give none.
PXR_NS::GfVec3d getDirection(const Options& options,
                             const PXR_NS::GfMatrix4d& world);

Result drop(const SceneRayCaster& caster,
            const Target& target,
            const Options& options);

/**
 * @brief Drops targets 0 to count - 1 on the machine's threads. targetAt(i, &target) fills target
 * i, or returns false to skip it; take(i, result) receives each dropped one. Both are called on
 * any thread, at most once per index and concurrently for different indices, so each writes only
 * what index i owns. aborted is called on the calling thread only, between batches of about the
 * same number of rays; returns false when it stopped the drop, some targets left undropped.
 **/
bool dropEach(const SceneRayCaster& caster,
              std::size_t count,
              const Options& options,
              const std::function<bool(std::size_t index, Target* target)>& targetAt,
              const std::function<void(std::size_t index, const Result& result)>& take,
              const std::function<bool()>& aborted);
} // namespace SceneDrop

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneDrop_h
