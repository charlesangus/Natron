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

#include "Engine/PySceneRayCaster.h"

#include <cmath>
#include <limits>

#include <pxr/usd/usd/stageCache.h>
#include <pxr/usd/usdUtils/stageCache.h>

#include "Engine/Nodes/Scene/SceneRayCaster.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER;
NATRON_PYTHON_NAMESPACE_ENTER;

namespace {

GfVec3d
toVec3(const std::vector<double>& values)
{
    GfVec3d result(0., 0., 0.);
    for (std::size_t i = 0; i < 3 && i < values.size(); ++i) {
        result[i] = values[i];
    }
    return result;
}

std::vector<double>
fromVec3(const GfVec3d& v)
{
    return { v[0], v[1], v[2] };
}

// An invalid path string becomes the empty path, which matches nothing, so a mistyped include
// narrows the query to nothing rather than silently widening it to the whole stage.
std::vector<SdfPath>
toPaths(const std::vector<std::string>& strings)
{
    std::vector<SdfPath> paths;
    paths.reserve(strings.size());
    for (const std::string& s : strings) {
        paths.push_back(SdfPath::IsValidPathString(s) ? SdfPath(s) : SdfPath());
    }
    return paths;
}

NATRON_NAMESPACE::SceneRayCaster::Filter
toFilter(const std::vector<std::string>& include,
         const std::vector<std::string>& exclude,
         const std::vector<std::string>& skipInstancesOf)
{
    NATRON_NAMESPACE::SceneRayCaster::Filter filter;
    filter.include = toPaths(include);
    filter.exclude = toPaths(exclude);
    filter.skipInstancesOf = toPaths(skipInstancesOf);
    return filter;
}

SceneRayHit
toPython(const NATRON_NAMESPACE::SceneRayCaster::Hit& hit)
{
    SceneRayHit result;
    if (!hit.isHit()) {
        return result;
    }
    result.hit = true;
    result.primPath = hit.primPath.GetString();
    result.instancerPath = hit.instancerPath.GetString();
    result.instanceIndex = (long long)hit.instanceIndex;
    result.point = fromVec3(hit.point);
    result.distance = hit.distance;
    result.geometricNormal = fromVec3(hit.geometricNormal);
    result.shadingNormal = fromVec3(hit.shadingNormal);
    result.faceIndex = hit.faceIndex;
    result.barycentrics = fromVec3(hit.barycentrics);
    result.hasUV = hit.hasUV;
    if (hit.hasUV) {
        result.uv = { hit.uv[0], hit.uv[1] };
    }
    return result;
}

SceneCollisionPurposeEnum
toPurpose(int purpose)
{
    switch (purpose) {
    case 1:
        return eSceneCollisionPurposeRender;
    case 2:
        return eSceneCollisionPurposeProxy;
    default:
        return eSceneCollisionPurposeDefault;
    }
}

double
toMaxDistance(double maxDistance)
{
    return (std::isnan(maxDistance) || maxDistance < 0.) ? std::numeric_limits<double>::infinity() : maxDistance;
}

} // anonymous namespace

struct SceneRayCaster::Implementation {
    // The core caster holds its stage weakly; this keeps the stage alive for as long as Python
    // holds the caster, even if the stage leaves the cache.
    UsdStageRefPtr stage;
    std::shared_ptr<const NATRON_NAMESPACE::SceneRayCaster> caster;
};

SceneRayCaster::SceneRayCaster(long long stageCacheId,
                               double time,
                               int purpose)
    : _imp(std::make_shared<Implementation>())
{
    const UsdStageCache::Id id = UsdStageCache::Id::FromLongInt((long int)stageCacheId);
    if (id.IsValid()) {
        _imp->stage = UsdUtilsStageCache::Get().Find(id);
    }
    if (_imp->stage) {
        _imp->caster = NATRON_NAMESPACE::SceneRayCaster::get(_imp->stage, UsdTimeCode(time), toPurpose(purpose));
    }
}

SceneRayCaster::~SceneRayCaster() = default;

long long
SceneRayCaster::meshBuildCount()
{
    return (long long)NATRON_NAMESPACE::SceneRayCaster::meshBuildCount();
}

bool
SceneRayCaster::isValid() const
{
    return _imp->caster != nullptr;
}

SceneRayHit
SceneRayCaster::intersect(const std::vector<double>& origin,
                          const std::vector<double>& direction) const
{
    return intersect(origin, direction, std::numeric_limits<double>::infinity(), {}, {}, {});
}

SceneRayHit
SceneRayCaster::intersect(const std::vector<double>& origin,
                          const std::vector<double>& direction,
                          double maxDistance,
                          const std::vector<std::string>& include,
                          const std::vector<std::string>& exclude,
                          const std::vector<std::string>& skipInstancesOf) const
{
    if (!_imp->caster) {
        return SceneRayHit();
    }
    NATRON_NAMESPACE::SceneRayCaster::Ray ray;
    ray.origin = toVec3(origin);
    ray.direction = toVec3(direction);
    ray.maxDistance = toMaxDistance(maxDistance);
    return toPython(_imp->caster->intersect(ray, toFilter(include, exclude, skipInstancesOf)));
}

SceneRayHit
SceneRayCaster::closestPoint(const std::vector<double>& point) const
{
    return closestPoint(point, std::numeric_limits<double>::infinity(), {}, {}, {});
}

SceneRayHit
SceneRayCaster::closestPoint(const std::vector<double>& point,
                             double maxDistance,
                             const std::vector<std::string>& include,
                             const std::vector<std::string>& exclude,
                             const std::vector<std::string>& skipInstancesOf) const
{
    if (!_imp->caster) {
        return SceneRayHit();
    }
    return toPython(_imp->caster->closestPoint(toVec3(point), toMaxDistance(maxDistance), toFilter(include, exclude, skipInstancesOf)));
}

NATRON_PYTHON_NAMESPACE_EXIT;
NATRON_NAMESPACE_EXIT;
