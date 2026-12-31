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

#ifndef Engine_Nodes_Scene_Utility_UtilityDicing_h
#define Engine_Nodes_Scene_Utility_UtilityDicing_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <cstddef>
#include <vector>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

enum class UtilityDicingSpace {
    // The rate is an edge's length in pixels on the dicing camera's image.
    Pixel,
    // The rate is an edge's length in the mesh's own units.
    Object,
};

struct UtilityDicingSettings {
    // The length a diced edge aims for, in the space's units.
    float rate = 1.f;
    // The finest an edge is diced is 2^maxLevel segments.
    int maxLevel = 12;
    UtilityDicingSpace space = UtilityDicingSpace::Pixel;
    // Edges outside the camera's view are diced this many times coarser than at their distance.
    float offscreenScale = 4.f;
    // The mesh's own scale on the rate: 2 dices it twice as coarse.
    float multiplier = 1.f;
    // The most displacement moves a point, in the mesh's own units. What it can move into view is diced
    // at the on-screen rate; infinite counts everything as in view. Each mesh sets its own on its copy, so the
    // render pass's settings always hold 0.
    float displacementBound = 0.f;
};

// The dicing camera through the shutter.
struct UtilityDicingCamera {
    // World to clip space, in Gf's row-vector order, one per shutter sample.
    std::vector<PXR_NS::GfMatrix4d> viewProjections;
    int width = 0;
    int height = 0;
    bool orthographic = false;
};

// One of a camera's shutter samples, with what measuring pixels on it needs.
struct UtilityDicingView {
    PXR_NS::GfMatrix4d viewProjection = PXR_NS::GfMatrix4d(1.);
    // The pixels a unit across the view covers at a depth of 1.
    double pixelsPerUnit = 0.;
    // A perspective camera's position, which every point clip space puts at x = y = w = 0 shares.
    PXR_NS::GfVec3d eye = PXR_NS::GfVec3d(0.);
    bool hasEye = false;

    static UtilityDicingView make(const PXR_NS::GfMatrix4d& viewProjection,
                                  const UtilityDicingCamera& camera);
};

// One shutter sample of a mesh: its cage points, and its object to world transform.
struct UtilityDicingMeshSample {
    PXR_NS::VtVec3fArray points;
    PXR_NS::GfMatrix4d transform = PXR_NS::GfMatrix4d(1.);
};

// A cage's faces and edges, as dicing sees them.
struct UtilityDicingTopology {
    // Per face, its vertex count.
    PXR_NS::VtIntArray faceSizes;
    // Per face-vertex, the cage edge from that vertex to the face's next one.
    PXR_NS::VtIntArray faceEdges;
    // Per face, whether it has a surface to dice; holes do not.
    std::vector<unsigned char> diced;
    // Per edge, its two cage vertices.
    PXR_NS::VtVec2iArray edgeVertices;
    // Loop subdivision, whose triangles are diced as triangles rather than as three quads.
    bool loop = false;
};

class UtilityDicing {
public:
    /**
     * @brief Per edge of edgeVertices, the number of segments it is diced into: a power of two from 1
     * to 2^maxLevel, the largest over every pairing of a mesh sample with a camera sample so that
     * every shutter sample shares one tessellation. Without a camera, or one with no samples or no
     * image size, the rate is measured in Object space whatever the settings ask. In Pixel space an
     * edge is measured at its nearest point in view; given the topology, an edge is offscreen only
     * when neither it nor any diced face beside it is in view, and is measured no farther than the
     * nearest of those faces.
     **/
    static std::vector<int> edgeRates(const PXR_NS::VtVec2iArray& edgeVertices,
                                      const std::vector<UtilityDicingMeshSample>& samples,
                                      const UtilityDicingCamera* camera,
                                      const UtilityDicingSettings& settings,
                                      const UtilityDicingTopology* topology = nullptr);

    /**
     * @brief No less than the pixels a unit of the mesh's own length covers, as edgeRates measures it,
     * anywhere within bounds placed by transform, the most over the camera's samples. A box wholly out
     * of view counts offscreenScale times less. A box reaching behind the eye is measured at the
     * nearest of it left in view, floored at the depth edgeRates floors an edge at. A box that
     * displacementBound, in the mesh's own units, can bring into view counts as in view.
     **/
    static double pixelsPerUnitBound(const PXR_NS::GfRange3d& bounds,
                                     const PXR_NS::GfMatrix4d& transform,
                                     const UtilityDicingCamera& camera,
                                     float offscreenScale,
                                     float displacementBound = 0.f);

    // Rounds segments up to a power of two within 1 and 2^maxLevel.
    static int quantize(double segments,
                        int maxLevel);

    // About the triangles dicing topology at edgeRates gives, without dicing it.
    static std::size_t estimateTriangles(const UtilityDicingTopology& topology,
                                         const std::vector<int>& edgeRates);
};

// UtilityDicing::pixelsPerUnitBound for many boxes seen by one camera, its share of the work done once.
class UtilityDicingBound {
public:
    UtilityDicingBound(const UtilityDicingCamera& camera,
                       float offscreenScale,
                       float displacementBound = 0.f);

    double operator()(const PXR_NS::GfRange3d& bounds,
                      const PXR_NS::GfMatrix4d& transform) const;

private:
    std::vector<UtilityDicingView> _views;
    bool _orthographic = false;
    double _offscreen = 1.;
    double _displacement = 0.;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityDicing_h
