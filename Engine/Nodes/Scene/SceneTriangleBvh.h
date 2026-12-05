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

#ifndef Engine_Nodes_Scene_SceneTriangleBvh_h
#define Engine_Nodes_Scene_SceneTriangleBvh_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

class SceneTriangleBvh;
typedef std::shared_ptr<const SceneTriangleBvh> SceneTriangleBvhConstPtr;

/**
 * @brief The triangles of a set of meshes at one time, in world space and in the space of a
 * texture coordinate primvar, each under a binned-SAH bounding volume hierarchy: what maps an
 * overlay onto the surfaces an image is projected or textured onto, and picks them. Immutable
 * once built, so any number of threads query it at once.
 **/
class SceneTriangleBvh {
public:
    enum CullEnum {
        eCullNone = 0,
        // Skips the triangles facing away from the ray.
        eCullBack,
        eCullFront
    };

    enum UvInterpolationEnum {
        eUvInterpolationNone = 0,
        eUvInterpolationConstant,
        eUvInterpolationUniform,
        eUvInterpolationVertex,
        eUvInterpolationFaceVarying
    };

    // One mesh: world-space points, faces as UsdGeomMesh authors them, and optional uvs.
    struct Mesh {
        PXR_NS::SdfPath path;
        PXR_NS::VtVec3fArray points;
        PXR_NS::VtIntArray faceVertexCounts;
        PXR_NS::VtIntArray faceVertexIndices;
        // Winding that faces the viewer clockwise (leftHanded, or a mirroring transform).
        bool flipped = false;
        PXR_NS::VtVec2fArray uvs;
        UvInterpolationEnum uvInterpolation = eUvInterpolationNone;
    };

    struct Hit {
        double t = 0.;
        // Index in getPrims(), the face as authored, and the triangle in this hierarchy.
        int prim = -1;
        int face = -1;
        int triangle = -1;
        // The weights of the triangle's second and third corners.
        PXR_NS::GfVec2d barycentrics;
        PXR_NS::GfVec3d position;
        bool frontFacing = true;
    };

    struct UvHit {
        int prim = -1;
        int face = -1;
        int triangle = -1;
        PXR_NS::GfVec2d barycentrics;
        PXR_NS::GfVec3d position;
    };

    /**
     * @brief Triangulates meshes (fans; faces with fewer than three corners or out-of-range indices
     * are skipped) and builds both hierarchies, the uv one over the meshes with uvs. Null when
     * stop turns true.
     **/
    static SceneTriangleBvhConstPtr build(const std::vector<Mesh>& meshes,
                                          const std::atomic<bool>* stop = nullptr);

    /**
     * @brief The same over the UsdGeomMesh prims of stage at time, placed by their world transform;
     * uvPrimvar names the float2 primvar of the uv hierarchy, none when empty. Prims that are no
     * mesh still take their index in getPrims().
     **/
    static SceneTriangleBvhConstPtr buildFromStage(const PXR_NS::UsdStageRefPtr& stage,
                                                   const std::vector<PXR_NS::SdfPath>& prims,
                                                   PXR_NS::UsdTimeCode time,
                                                   const std::string& uvPrimvar,
                                                   const std::atomic<bool>* stop = nullptr);

    // The meshes buildFromStage() builds over; incomplete when stop turns true.
    static std::vector<Mesh> meshesFromStage(const PXR_NS::UsdStageRefPtr& stage,
                                             const std::vector<PXR_NS::SdfPath>& prims,
                                             PXR_NS::UsdTimeCode time,
                                             const std::string& uvPrimvar,
                                             const std::atomic<bool>* stop = nullptr);

    // Equal for meshes that build the same hierarchies, whatever else differs in their stages.
    static U64 digest(const std::vector<Mesh>& meshes);

    const std::vector<PXR_NS::SdfPath>& getPrims() const;

    std::size_t getTriangleCount() const;

    bool hasUvs() const;

    /**
     * @brief Every hit of the ray origin + t dir with t in [0, tMax], nearest first.
     **/
    std::vector<Hit> intersect(const PXR_NS::GfVec3d& origin,
                               const PXR_NS::GfVec3d& dir,
                               double tMax,
                               CullEnum cull) const;

    /**
     * @brief Whether a triangle crosses the segment strictly between from and to, ignoring the
     * relative epsilon of its length at both ends, where the surfaces holding them sit.
     **/
    bool occluded(const PXR_NS::GfVec3d& from,
                  const PXR_NS::GfVec3d& to,
                  double epsilon = 1e-5) const;

    /**
     * @brief Every triangle whose uvs cover uv, with the world point there; several where the uv
     * layout overlaps itself, and on shared edges. Empty without uvs.
     **/
    std::vector<UvHit> pointInUv(const PXR_NS::GfVec2d& uv) const;

    PXR_NS::GfVec3d getPosition(int triangle,
                                const PXR_NS::GfVec2d& barycentrics) const;

    PXR_NS::GfVec2d getUv(int triangle,
                          const PXR_NS::GfVec2d& barycentrics) const;

    struct Tree;

    SceneTriangleBvh();

    ~SceneTriangleBvh();

private:
    std::vector<PXR_NS::SdfPath> _prims;
    // Three corners per triangle.
    std::vector<PXR_NS::GfVec3f> _points;
    std::vector<PXR_NS::GfVec2f> _uvs;
    std::vector<int> _trianglePrims;
    std::vector<int> _triangleFaces;
    std::unique_ptr<Tree> _world;
    std::unique_ptr<Tree> _uvTree;
};

namespace SceneTriangleBvhCache {
/**
 * @brief The hierarchy of prims of payload's stage composed with loadSet at time, built on a
 * worker thread. Null while it builds, or when it failed; onReady runs on the worker once a
 * build this call started or joined ends, so its owner asks again. Keyed by the payload's
 * content, the load set, time, prims and uvPrimvar; bounded, least recently used dropped first.
 * building, when given, tells a hierarchy still building from one that failed.
 *
 * A key differing only in what the meshes do not hold, such as the version of a texture on
 * them, reads the meshes again but reuses the hierarchy built over equal ones. A new key for the
 * same load set, prims and uvPrimvar stops the builds of earlier ones still under way, whose
 * onReady then runs once the new build ends.
 **/
SceneTriangleBvhConstPtr get(const ScenePayload& payload,
                             const SceneLoadSetPtr& loadSet,
                             PXR_NS::UsdTimeCode time,
                             const std::vector<PXR_NS::SdfPath>& prims,
                             const std::string& uvPrimvar,
                             const std::function<void()>& onReady,
                             bool* building = nullptr);

// Whether every build ended within timeoutMs.
bool waitForBuilds(int timeoutMs);

// Stops the running builds and drops every hierarchy.
void clear();
} // namespace SceneTriangleBvhCache

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneTriangleBvh_h
