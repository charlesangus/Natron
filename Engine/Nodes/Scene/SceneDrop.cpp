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

#include "SceneDrop.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include <pxr/base/gf/quatd.h>
#include <pxr/usd/usdGeom/gprim.h>

NATRON_NAMESPACE_ENTER

namespace SceneDrop {
namespace {
    // Lines cast from a target, all from the same level along the direction.
    struct Settle {
        bool hit = false;
        // How far the target moves along the direction; negative when it rises.
        double travel = 0.;
        PXR_NS::GfVec3d point { 0., 0., 0. };
        PXR_NS::GfVec3d normal { 0., 0., 0. };
    };

    bool
    usesBounds(const Target& target,
               const Options& options)
    {
        return (options.contact == eContactBoundsBottom) && !target.bounds.IsEmpty();
    }

    Settle
    settle(const SceneRayCaster& caster,
           const Target& target,
           const Options& options,
           const PXR_NS::GfMatrix4d& world,
           const PXR_NS::GfVec3d& direction)
    {
        const PXR_NS::GfVec3d pivot = world.ExtractTranslation();
        std::vector<PXR_NS::GfVec3d> corners;
        if (!target.bounds.IsEmpty()) {
            for (std::size_t i = 0; i < 8; ++i) {
                corners.push_back(world.Transform(target.bounds.GetCorner(i)));
            }
        }
        double top = PXR_NS::GfDot(pivot, direction);
        double bottom = top;
        if (!corners.empty()) {
            top = std::numeric_limits<double>::infinity();
            bottom = -top;
            for (const PXR_NS::GfVec3d& corner : corners) {
                const double along = PXR_NS::GfDot(corner, direction);
                top = std::min(top, along);
                bottom = std::max(bottom, along);
            }
        }

        std::vector<PXR_NS::GfVec3d> samples;
        if (usesBounds(target, options)) {
            std::vector<std::pair<PXR_NS::GfRange3d, PXR_NS::GfMatrix4d>> boxes;
            for (const PXR_NS::GfBBox3d& part : target.parts) {
                if (!part.GetRange().IsEmpty()) {
                    boxes.emplace_back(part.GetRange(), part.GetMatrix() * world);
                }
            }
            if (boxes.empty()) {
                boxes.emplace_back(target.bounds, world);
            }
            for (const std::pair<PXR_NS::GfRange3d, PXR_NS::GfMatrix4d>& box : boxes) {
                for (std::size_t i = 0; i < 8; ++i) {
                    samples.push_back(box.second.Transform(box.first.GetCorner(i)));
                }
                // Where the line down through the middle leaves the box: it catches a spike under a
                // large target that every corner ray passes by.
                double determinant = 0.;
                const PXR_NS::GfMatrix4d inverse = box.second.GetInverse(&determinant);
                if (!(std::fabs(determinant) > 0.)) {
                    continue;
                }
                const PXR_NS::GfVec3d middle = box.first.GetMidpoint();
                const PXR_NS::GfVec3d half = box.first.GetSize() / 2.;
                const PXR_NS::GfVec3d local = inverse.TransformDir(direction);
                double exit = std::numeric_limits<double>::infinity();
                for (int axis = 0; axis < 3; ++axis) {
                    if (std::fabs(local[axis]) > 1e-12) {
                        exit = std::min(exit, half[axis] / std::fabs(local[axis]));
                    }
                }
                if (std::isfinite(exit)) {
                    samples.push_back(box.second.Transform(middle + local * exit));
                }
            }
        } else {
            samples.push_back(pivot);
        }
        if (options.contact == eContactPivot) {
            bottom = PXR_NS::GfDot(pivot, direction);
        }

        // Starting a hair before the level lets a target already resting on the surface find it.
        const double scale = std::max({ 1., std::fabs(top), std::fabs(bottom), bottom - top });
        const double level = (options.searchFromAbove ? std::min(top, bottom) : bottom) - scale * 1e-6;
        const double maxDistance = (options.maxDistance > 0.) ? options.maxDistance : std::numeric_limits<double>::infinity();

        Settle best;
        for (const PXR_NS::GfVec3d& sample : samples) {
            const double lift = PXR_NS::GfDot(sample, direction) - level;
            SceneRayCaster::Ray ray;
            ray.origin = sample - direction * lift;
            ray.direction = direction;
            ray.maxDistance = std::isinf(maxDistance) ? maxDistance : maxDistance + lift;
            const SceneRayCaster::Hit hit = caster.intersect(ray, target.filter);
            if (!hit.isHit()) {
                continue;
            }
            const double travel = hit.distance - lift;
            if (best.hit && (travel >= best.travel)) {
                continue;
            }
            best.hit = true;
            best.travel = travel;
            best.point = hit.point;
            best.normal = hit.geometricNormal;
        }
        if (best.hit) {
            const double length = best.normal.GetLength();
            best.normal = (length > 0.) ? best.normal / length : -direction;
            if (PXR_NS::GfDot(best.normal, direction) > 0.) {
                best.normal = -best.normal;
            }
        }

        return best;
    }

    PXR_NS::GfMatrix4d
    translation(const PXR_NS::GfVec3d& by)
    {
        PXR_NS::GfMatrix4d m(1.);
        m.SetTranslate(by);

        return m;
    }
} // anonymous namespace

Shape
measure(const PXR_NS::UsdPrim& prim,
        PXR_NS::UsdGeomBBoxCache& preferred,
        PXR_NS::UsdGeomBBoxCache& fallback,
        const PXR_NS::GfMatrix4d& placement)
{
    Shape shape;
    if (!prim) {
        return shape;
    }
    PXR_NS::UsdGeomBBoxCache* cache = &preferred;
    PXR_NS::GfBBox3d whole = preferred.ComputeUntransformedBound(prim);
    if (whole.GetRange().IsEmpty()) {
        cache = &fallback;
        whole = fallback.ComputeUntransformedBound(prim);
    }
    if (whole.GetRange().IsEmpty()) {
        return shape;
    }
    whole.Transform(placement);
    shape.bounds = whole.ComputeAlignedRange();

    PXR_NS::UsdPrimRange range(prim, PXR_NS::UsdTraverseInstanceProxies(PXR_NS::UsdPrimDefaultPredicate));
    for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
        const bool instancer = it->IsA<PXR_NS::UsdGeomPointInstancer>();
        if (!instancer && !it->IsA<PXR_NS::UsdGeomGprim>()) {
            continue;
        }
        // An instancer's bounds already hold its prototypes, which are not pieces of their own.
        if (instancer) {
            it.PruneChildren();
        }
        PXR_NS::GfBBox3d part = cache->ComputeRelativeBound(*it, prim);
        if (part.GetRange().IsEmpty()) {
            continue;
        }
        part.Transform(placement);
        shape.parts.push_back(part);
    }

    return shape;
}

PXR_NS::GfVec3d
getDirection(const Options& options,
             const PXR_NS::GfMatrix4d& world)
{
    PXR_NS::GfVec3d direction(0., -1., 0.);
    switch (options.direction) {
    case eDirectionNegativeYWorld:
        break;
    case eDirectionNegativeZWorld:
        direction = PXR_NS::GfVec3d(0., 0., -1.);
        break;
    case eDirectionNegativeXWorld:
        direction = PXR_NS::GfVec3d(-1., 0., 0.);
        break;
    case eDirectionDownLocalAxis:
        direction = -world.TransformDir(options.upAxis);
        break;
    case eDirectionCustom:
        direction = options.customDirection;
        break;
    }
    const double length = direction.GetLength();
    if (!(length > 1e-12) || !std::isfinite(length)) {
        return PXR_NS::GfVec3d(0.);
    }

    return direction / length;
}

Result
drop(const SceneRayCaster& caster,
     const Target& target,
     const Options& options)
{
    Result result;
    result.world = target.world;
    const PXR_NS::GfVec3d direction = getDirection(options, target.world);
    if (direction == PXR_NS::GfVec3d(0.)) {
        return result;
    }

    PXR_NS::GfMatrix4d world = target.world;
    Settle found = settle(caster, target, options, world, direction);
    if (!found.hit) {
        return result;
    }
    const double amount = std::max(0., std::min(1., options.alignAmount));
    if (options.alignToNormal && (amount > 0.)) {
        const PXR_NS::GfVec3d up = world.TransformDir(options.upAxis);
        if (up.GetLength() > 1e-12) {
            const PXR_NS::GfQuatd full = PXR_NS::GfRotation(up.GetNormalized(), found.normal).GetQuat();
            const PXR_NS::GfQuatd turn = PXR_NS::GfSlerp(amount, PXR_NS::GfQuatd::GetIdentity(), full);
            PXR_NS::GfMatrix4d rotation(1.);
            rotation.SetRotate(turn);
            const PXR_NS::GfVec3d about = usesBounds(target, options) ? world.Transform(target.bounds.GetMidpoint()) : world.ExtractTranslation();
            world = world * translation(-about) * rotation * translation(about);
            // Turned, the target's lowest point is another one: it settles again.
            found = settle(caster, target, options, world, direction);
            if (!found.hit) {
                return result;
            }
        }
    }

    result.hit = true;
    result.world = world * translation(direction * found.travel + found.normal * options.offset);
    result.point = found.point;
    result.normal = found.normal;

    return result;
}
} // namespace SceneDrop

NATRON_NAMESPACE_EXIT
