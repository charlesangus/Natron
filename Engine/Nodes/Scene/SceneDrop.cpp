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
#include <array>
#include <atomic>
#include <cmath>
#include <utility>
#include <vector>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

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
           const PXR_NS::GfVec3d& direction,
           std::size_t* rays)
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
            static const std::vector<PXR_NS::GfBBox3d> none;
            for (const PXR_NS::GfBBox3d& part : target.parts ? *target.parts : none) {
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

        // Samples one above another along the direction cast the same ray; the lowest travels
        // least, so only it is cast. A box aligned with the direction has its top corners right
        // above its bottom ones.
        struct Line {
            std::array<double, 3> key;
            PXR_NS::GfVec3d origin;
            double lift;
        };
        const double quantum = scale * 1e-9;
        std::vector<Line> lines;
        lines.reserve(samples.size());
        for (const PXR_NS::GfVec3d& sample : samples) {
            const double lift = PXR_NS::GfDot(sample, direction) - level;
            const PXR_NS::GfVec3d origin = sample - direction * lift;
            lines.push_back(Line { { std::round(origin[0] / quantum), std::round(origin[1] / quantum), std::round(origin[2] / quantum) }, origin, lift });
        }
        std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) {
            return (a.key != b.key) ? (a.key < b.key) : (a.lift > b.lift);
        });
        lines.erase(std::unique(lines.begin(), lines.end(), [](const Line& a, const Line& b) { return a.key == b.key; }), lines.end());

        Settle best;
        for (const Line& line : lines) {
            const double lift = line.lift;
            SceneRayCaster::Ray ray;
            ray.origin = line.origin;
            ray.direction = direction;
            ray.maxDistance = std::isinf(maxDistance) ? maxDistance : maxDistance + lift;
            ++*rays;
            const SceneRayCaster::Hit hit = target.filter ? caster.intersect(ray, *target.filter) : caster.intersect(ray);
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
    Settle found = settle(caster, target, options, world, direction, &result.rays);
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
            found = settle(caster, target, options, world, direction, &result.rays);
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

bool
dropEach(const SceneRayCaster& caster,
         std::size_t count,
         const Options& options,
         const std::function<bool(std::size_t index, Target* target)>& targetAt,
         const std::function<void(std::size_t index, const Result& result)>& take,
         const std::function<bool()>& aborted)
{
    // aborted() may only answer on the thread the render runs on, so it is asked between batches
    // small enough to stop soon. A target of many pieces casts many rays, so a batch holds about
    // as many rays as the targets so far cast per target, not a fixed count of targets.
    const std::size_t raysPerBatch = 1 << 16;
    std::size_t batch = 64;
    std::size_t raysCast = 0;
    for (std::size_t begin = 0; begin < count;) {
        if (aborted && aborted()) {
            return false;
        }
        const std::size_t end = std::min(count, begin + batch);
        std::atomic<std::size_t> rays { 0 };
        // Isolated, so that a thread waiting here runs only the drop's own work, never an outer
        // task (another node's evaluation) that would hold off the abort or take a lock held up
        // this thread's stack.
        tbb::this_task_arena::isolate([&]() {
            tbb::parallel_for(tbb::blocked_range<std::size_t>(begin, end, 16), [&](const tbb::blocked_range<std::size_t>& range) {
                std::size_t local = 0;
                for (std::size_t i = range.begin(); i != range.end(); ++i) {
                    Target target;
                    if (targetAt(i, &target)) {
                        const Result result = drop(caster, target, options);
                        local += result.rays;
                        take(i, result);
                    }
                }
                rays.fetch_add(local, std::memory_order_relaxed);
            });
        });
        raysCast += rays.load(std::memory_order_relaxed);
        begin = end;
        const std::size_t perTarget = std::max<std::size_t>(1, raysCast / begin);
        batch = std::max<std::size_t>(16, std::min<std::size_t>(raysPerBatch, raysPerBatch / perTarget));
    }

    return true;
}
} // namespace SceneDrop

NATRON_NAMESPACE_EXIT
