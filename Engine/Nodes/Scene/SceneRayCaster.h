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

#ifndef Engine_Nodes_Scene_SceneRayCaster_h
#define Engine_Nodes_Scene_SceneRayCaster_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Which purposes a ray cast hits. Default-purpose geometry is hit under all three.
 * Default adds render geometry. Render adds render geometry, and proxy geometry where the
 * proxy's parent holds no render mesh. Proxy is the reverse of Render. Guide geometry is never
 * hit.
 **/
enum SceneCollisionPurposeEnum {
    eSceneCollisionPurposeDefault = 0,
    eSceneCollisionPurposeRender,
    eSceneCollisionPurposeProxy,
};

/**
 * @brief Casts rays at the meshes of a composed stage, on the CPU.
 *
 * The meshes of the loaded, active, visible prims are hit, subdivision surfaces on their control
 * cage. Unloaded payloads are never opened. Point instancer and native instances share their
 * prototype's geometry. Each mesh's GeoBVH is built the first time a query reaches its bounds,
 * and is shared with every caster of the same stage whose read of the mesh gives the same data.
 *
 * Casters are memoised on (stage, time, purpose) and dropped when the stage changes or dies. A
 * caster holds its stage weakly: queries on a caster whose stage is gone return no hit. Queries
 * are const and may run on any number of threads at once.
 **/
class SceneRayCaster {
public:
    struct Ray {
        PXR_NS::GfVec3d origin { 0., 0., 0. };
        // Need not be normalized: distances are measured in world units along it.
        PXR_NS::GfVec3d direction { 0., 0., -1. };
        double maxDistance = std::numeric_limits<double>::infinity();
    };

    struct Filter {
        // When non-empty, only geometry at or under one of these paths is hit. A path matches
        // the hit prim, an instancer or a native instance the hit goes through.
        std::vector<PXR_NS::SdfPath> include;
        // Geometry at or under any of these paths, matched the same way, is never hit.
        std::vector<PXR_NS::SdfPath> exclude;
        // No instance of these point instancers is hit.
        std::vector<PXR_NS::SdfPath> skipInstancesOf;

        /**
         * @brief Hashes the three lists, so that each test walks the tested path's ancestors
         * instead of the lists: a filter of many paths costs the path's depth per tree item a
         * ray enters. Call it again after editing a list; a list edited since is not matched
         * as edited.
         **/
        void index();

        struct Index;
        std::shared_ptr<const Index> indexed;
    };

    struct Hit {
        // The hit mesh, as an instance proxy path when it is inside a native instance.
        PXR_NS::SdfPath primPath;
        // The outermost point instancer the hit goes through, and the instance of it hit; -1 and
        // an empty path for geometry no point instancer places.
        PXR_NS::SdfPath instancerPath;
        std::int64_t instanceIndex = -1;
        PXR_NS::GfVec3d point { 0., 0., 0. };
        // World distance from the ray origin, or from the query point for closestPoint().
        double distance = std::numeric_limits<double>::infinity();
        // Faces the side the mesh's orientation makes its front.
        PXR_NS::GfVec3d geometricNormal { 0., 0., 0. };
        // The mesh's authored normals interpolated, else the geometric normal.
        PXR_NS::GfVec3d shadingNormal { 0., 0., 0. };
        // The index into the mesh's faceVertexCounts; -1 for a miss.
        int faceIndex = -1;
        // Weights of the face's corners faceCorners (0 being the face's first corner), which
        // interpolate the hit point.
        PXR_NS::GfVec3d barycentrics { 0., 0., 0. };
        int faceCorners[3] = { 0, 0, 0 };
        bool hasUV = false;
        PXR_NS::GfVec2d uv { 0., 0. };

        bool isHit() const
        {
            return faceIndex >= 0;
        }
    };

    class Implementation;

    /**
     * @brief The memoised caster of @p stage at @p time under @p purpose, built when none is
     * cached. Never null; a null stage gives a caster that hits nothing.
     **/
    static std::shared_ptr<const SceneRayCaster> get(const PXR_NS::UsdStageRefPtr& stage,
                                                     PXR_NS::UsdTimeCode time,
                                                     SceneCollisionPurposeEnum purpose);

    /** @brief The nearest hit, or a hit whose isHit() is false. */
    Hit intersect(const Ray& ray,
                  const Filter& filter = Filter()) const;

    /** @brief Every hit along the ray, nearest first, at most one per face of each mesh instance. */
    std::vector<Hit> intersectAll(const Ray& ray,
                                  const Filter& filter = Filter()) const;

    /** @brief The surface point nearest @p point in world space within @p maxDistance. */
    Hit closestPoint(const PXR_NS::GfVec3d& point,
                     double maxDistance = std::numeric_limits<double>::infinity(),
                     const Filter& filter = Filter()) const;

    /** @brief The number of meshes in the caster's tree, counting shared prototypes once. */
    std::size_t meshCount() const;

    /** @brief How many mesh BVHs every caster has built in this process so far. */
    static U64 meshBuildCount();

    /** @brief Forgets every memoised caster and mesh BVH. */
    static void clearCaches();

    explicit SceneRayCaster(std::unique_ptr<Implementation> imp);
    ~SceneRayCaster();

    SceneRayCaster(const SceneRayCaster&) = delete;
    SceneRayCaster& operator=(const SceneRayCaster&) = delete;

private:
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneRayCaster_h
