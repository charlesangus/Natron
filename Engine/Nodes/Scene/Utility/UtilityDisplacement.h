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

#ifndef Engine_Nodes_Scene_Utility_UtilityDisplacement_h
#define Engine_Nodes_Scene_Utility_UtilityDisplacement_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <cstddef>
#include <functional>
#include <memory>

#include <pxr/base/vt/types.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilityTextures.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What a surface is displaced by along its normal, in object units: a constant, or the first output channel
 * of a UsdUVTexture read through utilitySampleTexture(). The pointers are borrowed and must outlive every call
 * given the source.
 **/
struct UtilityDisplacementSource {
    float constant = 0.f;
    // Null for the constant.
    const UtilityTextureRef* texture = nullptr;
    // The asset UtilityTexturePool::acquire() returned for texture, null when it has none, which reads the fallback.
    const UtilityTextureAsset* asset = nullptr;

    // material's displacement: its displacementTexture when it has one, its constant otherwise; nothing for a
    // material of a kind other than eKindPreviewSurface.
    static UtilityDisplacementSource fromMaterial(const UtilityMaterialDesc& material,
                                                  const UtilityTextureAsset* asset);
};

/**
 * @brief The texture coordinates a displacement texture is read at, bound as UtilityScene's colours are: one value,
 * one per triangle, one per point or three per triangle in triangle order. Values that don't fit their binding, or
 * none, read the texture's fallback everywhere.
 **/
struct UtilityDisplacementSt {
    PXR_NS::VtVec2fArray values;
    UtilityScene::ColorBinding binding = UtilityScene::eColorBindingVertex;
};

// True to end the work; polled between batches of points or triangles, so a mesh smaller than one batch is
// never interrupted. The same type as UtilitySubdivSurfaces::StopCheck.
typedef std::function<bool()> UtilityDisplacementStopCheck;

// The points or triangles worked on between two polls of the stop check.
extern const std::size_t kUtilityDisplacementBatch;

// For tests: hook, when set, runs on the displacing thread at each poll, before the stop check is read, so a test
// can stop a render at a known point inside the displacement. An empty hook clears it.
void utilitySetDisplacementPollHookForTests(std::function<void()> hook);

/**
 * @brief The largest |amount| source can displace a point by: |constant|, or the first channel of
 * utilityTextureOutputBound(). A non-finite constant displaces by nothing and bounds at 0; a texture holding an
 * infinite texel bounds at infinity.
 **/
float utilityDisplacementBound(const UtilityDisplacementSource& source);

/**
 * @brief How far source displaces each of pointCount points along its normal. A point some triangle uses is read at
 * each of its corners' coordinates and gets the mean of those reads, so a point on a face-varying seam, read at
 * different coordinates either side, moves once and the surface stays closed. Each read is filtered by the longest
 * texture-space edge of the point's triangles, as a lookup that wide, through the ref's UsdTransform2d. A point no
 * triangle uses is read at its own coordinates when they are bound per point, and is not displaced by a texture
 * otherwise. A constant displaces every point. A non-finite read displaces by 0.
 *
 * Returns false, leaving amounts as it was, when stopped ended it.
 **/
bool utilityDisplacementAmounts(std::size_t pointCount,
                                const PXR_NS::VtVec3iArray& triangles,
                                const UtilityDisplacementSt& st,
                                const UtilityDisplacementSource& source,
                                const UtilityDisplacementStopCheck& stopped,
                                PXR_NS::VtFloatArray* amounts);

/**
 * @brief points moved by amounts along normals, P + d * N, and the unit normals of the moved surface, each the
 * area-weighted mean of its triangles' face normals. Those are oriented as normals are over the unmoved surface, so
 * the moved normals keep the limit normals' winding whatever the mesh's orientation; a point whose triangles have no
 * area keeps its normal. normals and amounts are one per point; a point without either is not moved.
 *
 * Returns false, leaving displacedPoints and displacedNormals as they were, when stopped ended it.
 **/
bool utilityDisplacePoints(const PXR_NS::VtVec3fArray& points,
                           const PXR_NS::VtVec3fArray& normals,
                           const PXR_NS::VtVec3iArray& triangles,
                           const PXR_NS::VtFloatArray& amounts,
                           const UtilityDisplacementStopCheck& stopped,
                           PXR_NS::VtVec3fArray* displacedPoints,
                           PXR_NS::VtVec3fArray* displacedNormals);

struct UtilityDisplaced {
    PXR_NS::VtVec3fArray points;
    PXR_NS::VtVec3fArray normals;
    // Null without motion; otherwise each step moved along its own normals, its normals those of its moved surface.
    std::shared_ptr<const UtilityScene::PointMotion> motion;
    // utilityDisplacementBound() of the source.
    float bound = 0.f;
};

/**
 * @brief A refined surface displaced by source: the amounts read once from st, as utilityDisplacementAmounts()
 * reads them, then the frame's points and every motion step's moved by them, as utilityDisplacePoints() moves them,
 * each along its own normals. A step without normals of its own moves along those of its unmoved surface. The
 * motion's times and radii are kept.
 *
 * Returns false, leaving displaced as it was, when stopped ended it, so that a caller keeps its previous surface
 * whole.
 **/
bool utilityDisplace(const PXR_NS::VtVec3fArray& points,
                     const PXR_NS::VtVec3fArray& normals,
                     const std::shared_ptr<const UtilityScene::PointMotion>& motion,
                     const PXR_NS::VtVec3iArray& triangles,
                     const UtilityDisplacementSt& st,
                     const UtilityDisplacementSource& source,
                     const UtilityDisplacementStopCheck& stopped,
                     UtilityDisplaced* displaced);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityDisplacement_h
