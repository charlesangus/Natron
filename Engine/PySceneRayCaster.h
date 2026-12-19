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

#ifndef Engine_PySceneRayCaster_h
#define Engine_PySceneRayCaster_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER;
NATRON_PYTHON_NAMESPACE_ENTER;

/**
 * @brief What a SceneRayCaster query hit. hit is false for a miss, and the other members are
 * then unset. Vectors are lists of three doubles, uv of two.
 **/
class SceneRayHit {
public:
    bool hit = false;
    std::string primPath;
    std::string instancerPath;
    // -1 when no point instancer places the hit geometry.
    long long instanceIndex = -1;
    std::vector<double> point;
    double distance = 0.;
    std::vector<double> geometricNormal;
    std::vector<double> shadingNormal;
    int faceIndex = -1;
    std::vector<double> barycentrics;
    bool hasUV = false;
    std::vector<double> uv;
};

/**
 * @brief Casts rays at the meshes of a stage that Python has put in the USD stage cache
 * (pxr.UsdUtils.StageCache.Get().Insert(stage).ToLongInt() gives @p stageCacheId). purpose is
 * 0 for Default, 1 for Render and 2 for Proxy. The stage must stay in the cache, or otherwise
 * alive, while the caster is used; a caster made from an unknown id hits nothing.
 **/
class SceneRayCaster {
public:
    SceneRayCaster(long long stageCacheId,
                   double time,
                   int purpose);
    ~SceneRayCaster();

    bool isValid() const;

    SceneRayHit intersect(const std::vector<double>& origin,
                          const std::vector<double>& direction) const;
    SceneRayHit intersect(const std::vector<double>& origin,
                          const std::vector<double>& direction,
                          double maxDistance,
                          const std::vector<std::string>& include,
                          const std::vector<std::string>& exclude,
                          const std::vector<std::string>& skipInstancesOf) const;

    SceneRayHit closestPoint(const std::vector<double>& point) const;
    SceneRayHit closestPoint(const std::vector<double>& point,
                             double maxDistance,
                             const std::vector<std::string>& include,
                             const std::vector<std::string>& exclude,
                             const std::vector<std::string>& skipInstancesOf) const;

    /** @brief How many mesh BVHs every caster has built in this process so far. */
    static long long meshBuildCount();

private:
    struct Implementation;
    std::shared_ptr<Implementation> _imp;
};

NATRON_PYTHON_NAMESPACE_EXIT;
NATRON_NAMESPACE_EXIT;

#endif // Engine_PySceneRayCaster_h
