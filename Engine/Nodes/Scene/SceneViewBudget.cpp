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

#include "Engine/Nodes/Scene/SceneViewBudget.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>

#ifdef emit
#define NATRON_SCENEVIEWBUDGET_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/vec4d.h>
#include <tbb/blocked_range.h>
#include <tbb/enumerable_thread_specific.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>
#ifdef NATRON_SCENEVIEWBUDGET_RESTORE_EMIT
#undef NATRON_SCENEVIEWBUDGET_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const double kBand = 0.05;
const std::size_t kBuckets = 1 << 16;
// How far past the view's sides a unit still counts as in view, as a share of the view's width.
const double kFrustumMargin = 0.1;

enum FlagEnum : std::uint8_t {
    eFlagDrawn = 1,
    eFlagCounted = 2,
    eFlagCulled = 4,
    eFlagFractioned = 8,
    eFlagDemoted = 16,
    // Drawn but out of view, with Count Whole Scene off: it gets what the counted units leave.
    eFlagOutside = 32
};

struct Sphere {
    GfVec3d centre;
    double radius = 0.;
};

// The planes a sphere must not lie wholly behind, as (normal, offset) with the normal unit length.
struct Frustum {
    GfVec4d planes[6];

    explicit Frustum(const GfMatrix4d& viewProjection)
    {
        // With row vectors, clip = p * M, so each clip coordinate is p against a column of M.
        GfVec4d columns[4];
        for (int c = 0; c < 4; ++c) {
            columns[c] = GfVec4d(viewProjection[0][c], viewProjection[1][c], viewProjection[2][c], viewProjection[3][c]);
        }
        for (int axis = 0; axis < 3; ++axis) {
            // Only the sides widen: the near and far planes stay where the view has them.
            const double widen = (axis < 2) ? (1. + kFrustumMargin) : 1.;
            planes[2 * axis] = columns[3] * widen + columns[axis];
            planes[2 * axis + 1] = columns[3] * widen - columns[axis];
        }
        for (GfVec4d& plane : planes) {
            const double length = GfVec3d(plane[0], plane[1], plane[2]).GetLength();
            if (length > 0.) {
                plane /= length;
            }
        }
    }

    bool meets(const Sphere& sphere) const
    {
        for (const GfVec4d& plane : planes) {
            if (plane[0] * sphere.centre[0] + plane[1] * sphere.centre[1] + plane[2] * sphere.centre[2] + plane[3] < -sphere.radius) {
                return false;
            }
        }

        return true;
    }
};

Sphere
sphereOf(const GfVec3f& min,
         const GfVec3f& max,
         bool bounded)
{
    Sphere sphere;

    if (!bounded) {
        sphere.centre = GfVec3d(min);

        return sphere;
    }
    sphere.centre = (GfVec3d(min) + GfVec3d(max)) * 0.5;
    sphere.radius = (GfVec3d(max) - GfVec3d(min)).GetLength() * 0.5;

    return sphere;
}

double
distanceTo(const GfVec3d& eye,
           const Sphere& sphere)
{
    return (std::max)(0., (sphere.centre - eye).GetLength() - sphere.radius);
}

// The largest factor by which the matrix's upper 3x3 stretches a vector's length, bounded above by
// the largest row length times sqrt(3).
double
maxStretch(const GfMatrix4d& matrix)
{
    double longest = 0.;

    for (int row = 0; row < 3; ++row) {
        longest = (std::max)(longest, GfVec3d(matrix[row][0], matrix[row][1], matrix[row][2]).GetLength());
    }

    return longest * std::sqrt(3.);
}

// Whether a unit at distance is beyond limit, a previous decision holding within the band of it.
bool
beyond(double distance,
       double limit,
       bool hadPrevious,
       bool previous)
{
    if (limit <= 0.) {
        return false;
    }
    if (hadPrevious && (std::abs(distance - limit) <= kBand * limit)) {
        return previous;
    }

    return distance > limit;
}

bool
bitAt(const std::vector<bool>& bits,
      std::size_t index,
      bool otherwise)
{
    return (index < bits.size()) ? bits[index] : otherwise;
}

// What a gprim comes to before demotion.
struct Entry {
    float distance = 0.f;
    std::uint8_t flags = 0;
    U64 faces = 0;
};

// An instancer's instances, kept as narrow as they can be since an instancer may hold tens of
// millions. An instance's faces are its prototype's.
struct InstancerWork {
    const SceneViewBudget::Instances* instances = nullptr;
    std::vector<float> distance;
    std::vector<std::uint8_t> flags;
};

// What an instancer's instances add to the count, in index order.
struct Tally {
    U64 counted = 0;
    double farthest = 0.;
    // The counted faces nearer than underDistance.
    U64 underPrevious = 0;
    double underDistance = std::numeric_limits<double>::infinity();
    U64 outside = 0;
    double outsideFarthest = 0.;
    // The nearest counted instance over the limit alone, the first of equals.
    double alone = std::numeric_limits<double>::infinity();
    std::size_t aloneIndex = 0;

    void add(const Tally& later)
    {
        counted += later.counted;
        farthest = (std::max)(farthest, later.farthest);
        underPrevious += later.underPrevious;
        outside += later.outside;
        outsideFarthest = (std::max)(outsideFarthest, later.outsideFarthest);
        if (later.alone < alone) {
            alone = later.alone;
            aloneIndex = later.aloneIndex;
        }
    }
};

struct Slot {
    std::size_t unit = 0;
    InstancerWork at;
    // The previous result's decisions for the instancer, whether or not they may hold.
    const SceneViewBudget::InstancerResult* previous = nullptr;
};

struct Work {
    // One per unit; an instancer unit's stays undrawn.
    std::vector<Entry> gprims;
    std::vector<Slot> instancers;
};

// A multiple of 64, so that the chunks of a std::vector<bool> written at once share no word.
const std::size_t kChunk = std::size_t(1) << 16;

std::size_t
chunksOf(std::size_t size)
{
    return (size + kChunk - 1) / kChunk;
}

template <typename Body>
void
forEachChunk(std::size_t count,
             Body&& body)
{
    if (count == 0) {
        return;
    }
    if (count == 1) {
        body(std::size_t(0));

        return;
    }
    tbb::this_task_arena::isolate([&]() {
        tbb::parallel_for(tbb::blocked_range<std::size_t>(0, count, 1), [&](const tbb::blocked_range<std::size_t>& range) {
            for (std::size_t at = range.begin(); at != range.end(); ++at) {
                body(at);
            }
        });
    });
}

// A run of at most kChunk instances of one instancer.
struct Slice {
    std::size_t slot = 0;
    std::size_t begin = 0;
    std::size_t end = 0;
};

std::vector<Slice>
slicesOf(const Work& work)
{
    std::vector<Slice> slices;

    for (std::size_t slot = 0; slot < work.instancers.size(); ++slot) {
        const std::size_t size = work.instancers[slot].at.flags.size();
        for (std::size_t begin = 0; begin < size; begin += kChunk) {
            slices.push_back(Slice { slot, begin, (std::min)(size, begin + kChunk) });
        }
    }

    return slices;
}

std::uint8_t
withFlag(std::uint8_t flags,
         FlagEnum flag,
         bool on)
{
    return on ? std::uint8_t(flags | flag) : std::uint8_t(flags & ~std::uint8_t(flag));
}

// The distance and faces of every instance with the flag, the slices visited at once, each with
// the state local() gives its thread.
template <typename Local, typename Visit>
void
forFlaggedInstances(const Work& work,
                    const std::vector<Slice>& slices,
                    FlagEnum flag,
                    Local& local,
                    Visit&& visit)
{
    forEachChunk(slices.size(), [&](std::size_t at) {
        const Slice& slice = slices[at];
        const InstancerWork& run = work.instancers[slice.slot].at;
        auto& state = local.local();
        for (std::size_t index = slice.begin; index < slice.end; ++index) {
            if (run.flags[index] & flag) {
                visit(state, run.distance[index], run.instances->prototypes[run.instances->protoIndices[index]].faces);
            }
        }
    });
}

// The distance from which the units with the flag must go, farthest first, for the faces of the
// nearer ones to fit limit; infinite when all fit.
double
demoteDistance(const Work& work,
               const std::vector<Slice>& slices,
               FlagEnum flag,
               U64 counted,
               U64 limit,
               double farthest)
{
    if (counted <= limit) {
        return std::numeric_limits<double>::infinity();
    }
    // Faces by distance in buckets, then the bucket where the nearer faces pass the limit sorted.
    const double scale = (farthest > 0.) ? (double(kBuckets - 1) / farthest) : 0.;
    const auto bucketOf = [&](float distance) {
        return (std::min)(std::size_t(double(distance) * scale), kBuckets - 1);
    };
    std::vector<U64> buckets(kBuckets, 0);
    for (const Entry& entry : work.gprims) {
        if (entry.flags & flag) {
            buckets[bucketOf(entry.distance)] += entry.faces;
        }
    }
    {
        tbb::enumerable_thread_specific<std::vector<U64>> local([]() { return std::vector<U64>(kBuckets, 0); });
        forFlaggedInstances(work, slices, flag, local, [&](std::vector<U64>& counts, float distance, U64 faces) { counts[bucketOf(distance)] += faces; });
        for (const std::vector<U64>& counts : local) {
            for (std::size_t bucket = 0; bucket < kBuckets; ++bucket) {
                buckets[bucket] += counts[bucket];
            }
        }
    }
    U64 nearer = 0;
    std::size_t crossing = 0;
    for (; crossing < kBuckets; ++crossing) {
        if (nearer + buckets[crossing] > limit) {
            break;
        }
        nearer += buckets[crossing];
    }
    // Sorted, the crossing bucket's entries come out the same whatever order they were found in.
    std::vector<std::pair<float, U64>> inside;
    for (const Entry& entry : work.gprims) {
        if ((entry.flags & flag) && (bucketOf(entry.distance) == crossing)) {
            inside.emplace_back(entry.distance, entry.faces);
        }
    }
    {
        tbb::enumerable_thread_specific<std::vector<std::pair<float, U64>>> local;
        forFlaggedInstances(work, slices, flag, local, [&](std::vector<std::pair<float, U64>>& found, float distance, U64 faces) {
            if (bucketOf(distance) == crossing) {
                found.emplace_back(distance, faces);
            }
        });
        for (const std::vector<std::pair<float, U64>>& found : local) {
            inside.insert(inside.end(), found.begin(), found.end());
        }
    }
    std::sort(inside.begin(), inside.end());
    for (const std::pair<float, U64>& item : inside) {
        if (nearer + item.second > limit) {
            return item.first;
        }
        nearer += item.second;
    }

    return std::numeric_limits<double>::infinity();
}

// Marks the gprims and instances with the flag that the distance demotes, a previous decision
// holding within the band of it when banded, and returns the faces left.
template <typename PreviousGprim>
U64
demote(Work& work,
       const std::vector<Slice>& slices,
       FlagEnum flag,
       double distance,
       bool banded,
       PreviousGprim&& previousGprim)
{
    U64 drawn = 0;
    const bool finite = std::isfinite(distance);
    const auto decide = [&](float at, const auto& previous) {
        if (banded && finite && (std::abs(double(at) - distance) <= kBand * distance)) {
            return bool(previous());
        }

        return finite && (double(at) >= distance);
    };

    for (std::size_t unit = 0; unit < work.gprims.size(); ++unit) {
        Entry& entry = work.gprims[unit];
        if (!(entry.flags & flag)) {
            continue;
        }
        const bool demoted = decide(entry.distance, [&]() { return previousGprim(unit); });
        entry.flags = withFlag(entry.flags, eFlagDemoted, demoted);
        drawn += demoted ? 0 : entry.faces;
    }
    std::vector<U64> drawnOf(slices.size(), 0);
    forEachChunk(slices.size(), [&](std::size_t at) {
        const Slice& slice = slices[at];
        Slot& slot = work.instancers[slice.slot];
        InstancerWork& run = slot.at;
        U64 left = 0;
        for (std::size_t index = slice.begin; index < slice.end; ++index) {
            if (!(run.flags[index] & flag)) {
                continue;
            }
            const bool demoted = decide(run.distance[index], [&]() { return slot.previous && bitAt(slot.previous->demoted, index, false); });
            run.flags[index] = withFlag(run.flags[index], eFlagDemoted, demoted);
            left += demoted ? 0 : run.instances->prototypes[run.instances->protoIndices[index]].faces;
        }
        drawnOf[at] = left;
    });
    for (const U64 left : drawnOf) {
        drawn += left;
    }

    return drawn;
}

bool
sameSettings(const SceneViewBudget::Settings& a,
             const SceneViewBudget::Settings& b)
{
    return (a.limit == b.limit) && (a.countWholeScene == b.countWholeScene) && (a.cullDistance == b.cullDistance)
        && (a.fractionDistance == b.fractionDistance) && (a.fractionPercent == b.fractionPercent);
}

// A missing record decides as one with no bits.
bool
sameBits(const std::vector<bool>* a,
         const std::vector<bool>& b)
{
    return a ? (*a == b) : b.empty();
}

// An instancer's distances and decisions before demotion, as a solve works them out.
struct Evaluated {
    SceneViewBudget::InstancesPtr instances;
    bool hadPrevious = false;
    InstancerWork at;
    // Its culled and kept bits and counts; demoted ones are the solve's.
    SceneViewBudget::InstancerResult record;
    Tally tally;
};

// An instancer being evaluated: what its chunks share, and what each adds up.
struct Evaluation {
    const SceneViewBudget::Unit* unit = nullptr;
    bool hadPrevious = false;
    const SceneViewBudget::InstancerResult* was = nullptr;
    double underDistance = std::numeric_limits<double>::infinity();
    Evaluated* evaluated = nullptr;
    U64 seed = 0;
    SceneViewBudget::Instances::Spheres spheres;
    std::vector<Tally> tallies;
    std::vector<std::size_t> culledOf;
    std::vector<std::size_t> fractionedOf;
    bool finished = false;
};

void
startEvaluation(Evaluation* evaluation)
{
    const SceneViewBudget::Instances& instances = *evaluation->unit->instances;
    const std::size_t size = instances.size();
    Evaluated* evaluated = evaluation->evaluated;
    InstancerWork& at = evaluated->at;

    evaluated->instances = evaluation->unit->instances;
    evaluated->hadPrevious = evaluation->hadPrevious;
    at.instances = &instances;
    at.distance.assign(size, 0.f);
    at.flags.assign(size, 0);
    evaluation->seed = SceneViewBudget::pathSeed(evaluation->unit->path);
    evaluation->spheres = instances.prototypeSpheres();
    const std::size_t chunks = chunksOf(size);
    evaluation->tallies.assign(chunks, Tally());
    evaluation->culledOf.assign(chunks, 0);
    evaluation->fractionedOf.assign(chunks, 0);
}

// Works out the distances and decisions of one chunk of the instancer's instances.
void
evaluateChunk(Evaluation& evaluation,
              std::size_t chunk,
              const Frustum& frustum,
              const SceneViewBudget::Camera& camera,
              const SceneViewBudget::Settings& settings,
              double fraction)
{
    const SceneViewBudget::Instances& instances = *evaluation.unit->instances;
    const std::size_t size = instances.size();
    InstancerWork& at = evaluation.evaluated->at;
    const SceneViewBudget::InstancerResult* was = evaluation.was;
    const bool hadPrevious = evaluation.hadPrevious;
    const double underDistance = evaluation.underDistance;
    Tally& tally = evaluation.tallies[chunk];

    tally.underDistance = underDistance;
    const std::size_t end = (std::min)(size, (chunk + 1) * kChunk);
    for (std::size_t index = chunk * kChunk; index < end; ++index) {
        if (!instances.draws(index)) {
            continue;
        }
        Sphere sphere;
        instances.instanceSphere(evaluation.spheres, index, &sphere.centre, &sphere.radius);
        const double distance = distanceTo(camera.eye, sphere);
        at.distance[index] = float(distance);
        at.flags[index] = eFlagDrawn;
        if (beyond(distance, settings.cullDistance, hadPrevious, was && bitAt(was->culled, index, false))) {
            at.flags[index] = withFlag(at.flags[index], eFlagCulled, true);
            ++evaluation.culledOf[chunk];
            continue;
        }
        if (!SceneViewBudget::keeps(evaluation.seed, index, fraction) && beyond(distance, settings.fractionDistance, hadPrevious, was && !bitAt(was->kept, index, true))) {
            at.flags[index] = withFlag(at.flags[index], eFlagFractioned, true);
            ++evaluation.fractionedOf[chunk];
            continue;
        }
        const U64 faces = instances.prototypes[instances.protoIndices[index]].faces;
        const double counted = double(at.distance[index]);
        if (!frustum.meets(sphere) && !settings.countWholeScene) {
            tally.outside += faces;
            tally.outsideFarthest = (std::max)(tally.outsideFarthest, counted);
            at.flags[index] = withFlag(at.flags[index], eFlagOutside, true);
            continue;
        }
        tally.counted += faces;
        tally.farthest = (std::max)(tally.farthest, counted);
        if (!(at.distance[index] >= underDistance)) {
            tally.underPrevious += faces;
        }
        at.flags[index] = withFlag(at.flags[index], eFlagCounted, true);
        if ((faces > settings.limit) && (distance < tally.alone)) {
            tally.alone = distance;
            tally.aloneIndex = index;
        }
    }
}

// Adds the chunks up, in index order, and records the culled and kept bits.
void
finishEvaluation(Evaluation& evaluation)
{
    Evaluated* evaluated = evaluation.evaluated;
    const InstancerWork& at = evaluated->at;
    const std::size_t size = at.flags.size();
    const std::size_t chunks = evaluation.tallies.size();
    Tally& tally = evaluated->tally;

    tally = Tally();
    tally.underDistance = evaluation.underDistance;
    SceneViewBudget::InstancerResult& record = evaluated->record;
    record = SceneViewBudget::InstancerResult();
    for (std::size_t chunk = 0; chunk < chunks; ++chunk) {
        tally.add(evaluation.tallies[chunk]);
        record.culledCount += evaluation.culledOf[chunk];
        record.fractionedCount += evaluation.fractionedOf[chunk];
    }
    if (record.culledCount != 0) {
        record.culled.assign(size, false);
    }
    if (record.fractionedCount != 0) {
        record.kept.assign(size, true);
    }
    if ((record.culledCount != 0) || (record.fractionedCount != 0)) {
        forEachChunk(chunks, [&](std::size_t chunk) {
            const std::size_t end = (std::min)(size, (chunk + 1) * kChunk);
            for (std::size_t index = chunk * kChunk; index < end; ++index) {
                if (at.flags[index] & eFlagCulled) {
                    record.culled[index] = true;
                } else if (at.flags[index] & eFlagFractioned) {
                    record.kept[index] = false;
                }
            }
        });
    }
}

// Evaluates the instancers at once: one instancer alone rarely has the chunks to fill the
// threads, and a scene may hold hundreds of them. False once halted.
template <typename Halted>
bool
evaluateAll(std::vector<Evaluation>& evaluations,
            const Frustum& frustum,
            const SceneViewBudget::Camera& camera,
            const SceneViewBudget::Settings& settings,
            double fraction,
            Halted&& halted)
{
    forEachChunk(evaluations.size(), [&](std::size_t at) { startEvaluation(&evaluations[at]); });
    std::vector<std::pair<std::size_t, std::size_t>> chunks;
    for (std::size_t at = 0; at < evaluations.size(); ++at) {
        for (std::size_t chunk = 0; chunk < evaluations[at].tallies.size(); ++chunk) {
            chunks.emplace_back(at, chunk);
        }
    }
    // Per evaluation, its chunks not yet done: a halt still finishes those with none left.
    const std::unique_ptr<std::atomic<std::size_t>[]> left(new std::atomic<std::size_t>[evaluations.size()]);
    for (std::size_t at = 0; at < evaluations.size(); ++at) {
        left[at].store(evaluations[at].tallies.size(), std::memory_order_relaxed);
    }
    forEachChunk(chunks.size(), [&](std::size_t at) {
        if (halted()) {
            return;
        }
        evaluateChunk(evaluations[chunks[at].first], chunks[at].second, frustum, camera, settings, fraction);
        left[chunks[at].first].fetch_sub(1, std::memory_order_acq_rel);
    });
    forEachChunk(evaluations.size(), [&](std::size_t at) {
        if (left[at].load(std::memory_order_acquire) == 0) {
            finishEvaluation(evaluations[at]);
            evaluations[at].finished = true;
        }
    });

    return !halted();
}

// The counted faces nearer than distance, for an instancer evaluated against another.
U64
underOf(const InstancerWork& at,
        double distance)
{
    const std::size_t chunks = chunksOf(at.flags.size());
    std::vector<U64> under(chunks, 0);

    forEachChunk(chunks, [&](std::size_t chunk) {
        const std::size_t end = (std::min)(at.flags.size(), (chunk + 1) * kChunk);
        for (std::size_t index = chunk * kChunk; index < end; ++index) {
            if ((at.flags[index] & eFlagCounted) && !(at.distance[index] >= distance)) {
                under[chunk] += at.instances->prototypes[at.instances->protoIndices[index]].faces;
            }
        }
    });
    U64 total = 0;
    for (const U64 faces : under) {
        total += faces;
    }

    return total;
}
} // anon namespace

bool
SceneViewBudget::Instances::draws(std::size_t index) const
{
    if (index >= protoIndices.size()) {
        return false;
    }
    const int prototype = protoIndices[index];
    if ((prototype < 0) || (std::size_t(prototype) >= prototypes.size())) {
        return false;
    }

    return mask.empty() || ((index < mask.size()) && mask[index]);
}

GfMatrix4d
SceneViewBudget::Instances::instanceTransform(std::size_t index) const
{
    GfMatrix4d scale(1.);
    if (index < scales.size()) {
        scale.SetScale(GfVec3d(scales[index]));
    }
    GfMatrix4d rotate(1.);
    if (!orientationsf.empty()) {
        if (index < orientationsf.size()) {
            rotate.SetRotate(GfQuatd(orientationsf[index]));
        }
    } else if (index < orientations.size()) {
        rotate.SetRotate(GfQuatd(orientations[index]));
    }
    GfMatrix4d translate(1.);
    if (index < positions.size()) {
        translate.SetTranslate(GfVec3d(positions[index]));
    }

    return scale * rotate * translate * toWorld;
}

SceneViewBudget::Instances::Spheres
SceneViewBudget::Instances::prototypeSpheres() const
{
    Spheres spheres;

    spheres.stretch = maxStretch(toWorld);
    spheres.centres.reserve(prototypes.size());
    spheres.radii.reserve(prototypes.size());
    for (const Prototype& prototype : prototypes) {
        const Sphere sphere = sphereOf(prototype.min, prototype.max, prototype.bounded);
        spheres.centres.push_back(sphere.centre);
        spheres.radii.push_back(sphere.radius);
    }

    return spheres;
}

// For a drawn instance.
void
SceneViewBudget::Instances::instanceSphere(const Spheres& spheres,
                                           std::size_t index,
                                           GfVec3d* centre,
                                           double* radius) const
{
    const int prototype = protoIndices[index];
    const GfVec3d& local = spheres.centres[prototype];
    GfVec3d scale(1.);
    if (index < scales.size()) {
        scale = GfVec3d(scales[index]);
    }
    GfVec3d at(local[0] * scale[0], local[1] * scale[1], local[2] * scale[2]);
    if (!orientationsf.empty()) {
        if (index < orientationsf.size()) {
            at = GfQuatd(orientationsf[index]).GetNormalized().Transform(at);
        }
    } else if (index < orientations.size()) {
        at = GfQuatd(orientations[index]).GetNormalized().Transform(at);
    }
    if (index < positions.size()) {
        at += GfVec3d(positions[index]);
    }
    *centre = toWorld.Transform(at);
    *radius = spheres.radii[prototype] * (std::max)({ std::abs(scale[0]), std::abs(scale[1]), std::abs(scale[2]) }) * spheres.stretch;
}

bool
SceneViewBudget::Result::isDemoted(const SdfPath& path) const
{
    return demoted.count(path) > 0;
}

bool
SceneViewBudget::Result::isCulled(const SdfPath& path) const
{
    return culled.count(path) > 0;
}

bool
SceneViewBudget::Result::isInstanceDemoted(const SdfPath& instancer,
                                           std::size_t index) const
{
    const auto found = instancers.find(instancer);

    return (found != instancers.end()) && bitAt(found->second.demoted, index, false);
}

bool
SceneViewBudget::Result::isInstanceCulled(const SdfPath& instancer,
                                          std::size_t index) const
{
    const auto found = instancers.find(instancer);

    return (found != instancers.end()) && bitAt(found->second.culled, index, false);
}

bool
SceneViewBudget::Result::isInstanceKept(const SdfPath& instancer,
                                        std::size_t index) const
{
    const auto found = instancers.find(instancer);

    return (found == instancers.end()) || bitAt(found->second.kept, index, true);
}

U64
SceneViewBudget::pathSeed(const SdfPath& path)
{
    // FNV-1a over the path's text, which unlike SdfPath::Hash is the same in every session.
    U64 hash = 14695981039346656037ull;

    for (const char c : path.GetString()) {
        hash ^= U64(static_cast<unsigned char>(c));
        hash *= 1099511628211ull;
    }

    return hash;
}

bool
SceneViewBudget::keeps(U64 seed,
                       std::size_t index,
                       double fraction)
{
    // splitmix64's finaliser, so neighbouring indices fall far apart.
    U64 x = seed + 0x9E3779B97F4A7C15ull * (U64(index) + 1);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    x ^= x >> 31;

    return double(x >> 11) * (1. / 9007199254740992.) < fraction;
}

bool
SceneViewBudget::keepsInstance(const SdfPath& instancer,
                               std::size_t index,
                               double percent)
{
    return keeps(pathSeed(instancer), index, percent / 100.);
}

bool
SceneViewBudget::keepsFace(const SdfPath& mesh,
                           std::size_t face,
                           double fraction)
{
    return keeps(pathSeed(mesh), face, fraction);
}

struct SceneViewBudget::Cache::Data {
    Camera camera;
    Settings settings;
    std::unordered_map<SdfPath, Evaluated, SdfPath::Hash> instancers;
    std::size_t evaluated = 0;
    std::size_t reused = 0;
};

SceneViewBudget::Cache::Cache()
    : data(new Data())
{
}

SceneViewBudget::Cache::~Cache() = default;

void
SceneViewBudget::Cache::clear()
{
    data.reset(new Data());
}

std::size_t
SceneViewBudget::Cache::evaluated() const
{
    return data->evaluated;
}

std::size_t
SceneViewBudget::Cache::reused() const
{
    return data->reused;
}

SceneViewBudget::Result
SceneViewBudget::solve(const std::vector<Unit>& units,
                       const Camera& camera,
                       const Settings& settings,
                       const Result& previous,
                       Cache* cache,
                       const std::function<bool()>& cancelled)
{
    Result result;

    if (!camera.valid) {
        return result;
    }
    std::atomic<bool> stopped(false);
    // Called from the threads working the chunks at once.
    const auto halted = [&]() {
        if (stopped.load(std::memory_order_relaxed)) {
            return true;
        }
        if (cancelled && cancelled()) {
            stopped.store(true, std::memory_order_relaxed);

            return true;
        }

        return false;
    };
    Cache::Data* cached = cache ? cache->data.get() : nullptr;
    std::unordered_map<SdfPath, Evaluated, SdfPath::Hash> before;
    if (cached) {
        if ((cached->camera == camera) && sameSettings(cached->settings, settings)) {
            before.swap(cached->instancers);
        }
        cached->instancers.clear();
        cached->camera = camera;
        cached->settings = settings;
        cached->evaluated = 0;
        cached->reused = 0;
    }
    std::vector<Evaluated> evaluations;
    // Per slot: whether its instancer is evaluated by this solve rather than reused.
    std::vector<bool> fresh;
    // Per slot, once halted: whether its fresh evaluation finished all the same.
    std::vector<bool> finished;
    Work work;
    // Whatever stops the solve, what was evaluated stays for the next one.
    const auto keep = [&]() {
        if (!cached) {
            return;
        }
        for (std::size_t slot = 0; slot < work.instancers.size(); ++slot) {
            // A halted evaluation may have left its chunks half done.
            if (fresh[slot] && stopped.load() && !((slot < finished.size()) && finished[slot])) {
                continue;
            }
            Evaluated& evaluated = evaluations[slot];
            evaluated.at = std::move(work.instancers[slot].at);
            cached->instancers[units[work.instancers[slot].unit].path] = std::move(evaluated);
        }
        if (stopped.load()) {
            for (std::pair<const SdfPath, Evaluated>& left : before) {
                cached->instancers.insert(std::move(left));
            }
        }
    };

    result.valid = true;
    result.limit = settings.limit;
    const bool hadPrevious = previous.valid;
    const Frustum frustum(camera.viewProjection);
    const double fraction = (std::min)((std::max)(settings.fractionPercent, 0.), 100.) / 100.;
    work.gprims.resize(units.size());
    Tally total;
    total.underDistance = previous.demoteDistance;
    // Whether the unit counts; it then joins the count, and otherwise those out of view.
    const auto count = [&](double distance, U64 faces, bool inFrustum) {
        if (!inFrustum && !settings.countWholeScene) {
            total.outside += faces;
            total.outsideFarthest = (std::max)(total.outsideFarthest, distance);

            return false;
        }
        total.counted += faces;
        total.farthest = (std::max)(total.farthest, distance);
        if (!(float(distance) >= previous.demoteDistance)) {
            total.underPrevious += faces;
        }

        return true;
    };

    // A unit over the limit alone, the nearest of which the result names.
    struct Alone {
        std::size_t unit;
        double distance;
        std::size_t instance;
        bool isInstance;
    };
    std::vector<Alone> alones;
    std::vector<Evaluation> pending;
    std::vector<std::size_t> pendingSlots;
    std::unordered_set<SdfPath, SdfPath::Hash> exemptNativeInstances;
    for (const Unit& unit : units) {
        if (unit.exempt && !unit.nativeInstance.IsEmpty()) {
            exemptNativeInstances.insert(unit.nativeInstance);
        }
    }
    for (std::size_t unitIndex = 0; unitIndex < units.size(); ++unitIndex) {
        if (((unitIndex % kChunk) == 0) && halted()) {
            break;
        }
        const Unit& unit = units[unitIndex];
        if (unit.state != eStateDrawn) {
            continue;
        }
        if (unit.exempt || (!unit.nativeInstance.IsEmpty() && (exemptNativeInstances.count(unit.nativeInstance) != 0))) {
            if (!unit.instances) {
                ++result.exemptCount;
                result.exemptFaces += unit.faces;
                continue;
            }
            const Instances& instances = *unit.instances;
            for (std::size_t index = 0; index < instances.size(); ++index) {
                if (instances.draws(index)) {
                    ++result.exemptCount;
                    result.exemptFaces += instances.prototypes[instances.protoIndices[index]].faces;
                }
            }
            continue;
        }
        if (!unit.instances) {
            Entry& entry = work.gprims[unitIndex];
            const Sphere sphere = sphereOf(unit.min, unit.max, unit.bounded);
            const double distance = distanceTo(camera.eye, sphere);
            entry.distance = float(distance);
            entry.flags = eFlagDrawn;
            entry.faces = unit.faces;
            if (beyond(distance, settings.cullDistance, hadPrevious, previous.isCulled(unit.path))) {
                entry.flags = withFlag(entry.flags, eFlagCulled, true);
                result.culled.insert(unit.path);
                ++result.culledCount;
                continue;
            }
            if (unit.mesh && beyond(distance, settings.fractionDistance, hadPrevious, previous.keptFaceFraction.count(unit.path) > 0)) {
                result.keptFaceFraction[unit.path] = fraction;
                entry.faces = U64(std::ceil(double(unit.faces) * fraction));
            }
            if (count(entry.distance, entry.faces, frustum.meets(sphere))) {
                entry.flags = withFlag(entry.flags, eFlagCounted, true);
                if (entry.faces > settings.limit) {
                    alones.push_back(Alone { unitIndex, distance, 0, false });
                }
            } else {
                entry.flags = withFlag(entry.flags, eFlagOutside, true);
            }
            continue;
        }
        // Looked up once: a hash per instance costs seconds over tens of millions.
        const auto found = previous.instancers.find(unit.path);
        const InstancerResult* any = (found != previous.instancers.end()) ? &found->second : nullptr;
        const InstancerResult* was = hadPrevious ? any : nullptr;
        Evaluated evaluated;
        bool reuse = false;
        const auto last = before.find(unit.path);
        if (last != before.end()) {
            Evaluated& candidate = last->second;
            // A decision a previous one held within the band is the one it holds again, so the
            // last solve's decisions stand when they are what the previous result has.
            reuse = (candidate.instances == unit.instances)
                && (hadPrevious ? (sameBits(was ? &was->culled : nullptr, candidate.record.culled) && sameBits(was ? &was->kept : nullptr, candidate.record.kept))
                                : !candidate.hadPrevious);
            if (reuse) {
                evaluated = std::move(candidate);
                evaluated.at.instances = unit.instances.get();
                evaluated.hadPrevious = hadPrevious;
                if (!(evaluated.tally.underDistance == previous.demoteDistance)) {
                    evaluated.tally.underPrevious = underOf(evaluated.at, previous.demoteDistance);
                    evaluated.tally.underDistance = previous.demoteDistance;
                }
            }
            before.erase(last);
        }
        if (cached) {
            (reuse ? cached->reused : cached->evaluated) += unit.instances->size();
        }
        Slot slot;
        slot.unit = unitIndex;
        slot.previous = any;
        if (reuse) {
            slot.at = std::move(evaluated.at);
        } else {
            Evaluation evaluation;
            evaluation.unit = &unit;
            evaluation.hadPrevious = hadPrevious;
            evaluation.was = was;
            evaluation.underDistance = previous.demoteDistance;
            pending.push_back(std::move(evaluation));
            pendingSlots.push_back(work.instancers.size());
        }
        work.instancers.push_back(std::move(slot));
        evaluations.push_back(std::move(evaluated));
        fresh.push_back(!reuse);
    }
    for (std::size_t at = 0; at < pending.size(); ++at) {
        pending[at].evaluated = &evaluations[pendingSlots[at]];
    }
    if (!halted()) {
        (void)evaluateAll(pending, frustum, camera, settings, fraction, halted);
    }
    if (halted()) {
        finished.assign(work.instancers.size(), false);
        for (std::size_t at = 0; at < pending.size(); ++at) {
            if (pending[at].finished) {
                const std::size_t slot = pendingSlots[at];
                finished[slot] = true;
                work.instancers[slot].at = std::move(evaluations[slot].at);
            }
        }
        keep();

        return Result();
    }
    for (std::size_t slot = 0; slot < work.instancers.size(); ++slot) {
        Slot& at = work.instancers[slot];
        Evaluated& evaluated = evaluations[slot];
        if (fresh[slot]) {
            at.at = std::move(evaluated.at);
        }
        const Unit& unit = units[at.unit];
        const Tally& tally = evaluated.tally;
        total.counted += tally.counted;
        total.farthest = (std::max)(total.farthest, tally.farthest);
        total.underPrevious += tally.underPrevious;
        total.outside += tally.outside;
        total.outsideFarthest = (std::max)(total.outsideFarthest, tally.outsideFarthest);
        if (tally.alone < std::numeric_limits<double>::infinity()) {
            alones.push_back(Alone { at.unit, tally.alone, tally.aloneIndex, true });
        }
        const InstancerResult& record = evaluated.record;
        result.culledCount += record.culledCount;
        if (record.culledCount || record.fractionedCount) {
            result.instancers[unit.path] = record;
        }
    }
    // In unit order, the first of equals staying, whichever kind each is.
    std::stable_sort(alones.begin(), alones.end(), [](const Alone& a, const Alone& b) { return a.unit < b.unit; });
    for (const Alone& alone : alones) {
        if (alone.distance < total.alone) {
            total.alone = alone.distance;
            result.aloneOverLimit = units[alone.unit].path;
            result.aloneOverLimitInstance = alone.instance;
            result.aloneOverLimitIsInstance = alone.isInstance;
        }
    }

    result.counted = total.counted;
    const std::vector<Slice> slices = slicesOf(work);

    // The previous demotion distance holds while what it leaves is within the band of the limit.
    const double band = kBand * double(settings.limit);
    double distance = demoteDistance(work, slices, eFlagCounted, total.counted, settings.limit, total.farthest);
    // A unit over the limit alone always goes, however near the boundary, and nothing does when
    // everything fits.
    bool banded = hadPrevious && result.aloneOverLimit.IsEmpty() && (total.counted > settings.limit);
    if (banded) {
        const bool finite = std::isfinite(previous.demoteDistance);
        if ((double(total.underPrevious) <= double(settings.limit) + band) && (!finite || (double(total.underPrevious) >= double(settings.limit) - band))) {
            distance = previous.demoteDistance;
        }
    }
    const auto wasDemoted = [&](std::size_t unit) { return previous.isDemoted(units[unit].path); };
    U64 drawn = demote(work, slices, eFlagCounted, distance, banded, wasDemoted);
    if (double(drawn) > double(settings.limit) + band) {
        distance = demoteDistance(work, slices, eFlagCounted, total.counted, settings.limit, total.farthest);
        banded = false;
        drawn = demote(work, slices, eFlagCounted, distance, banded, wasDemoted);
    }
    // What is out of view draws as budget boxes, so a pan onto it never shows more than the limit
    // before the next budget, except the nearest of it that fits in the faces the view leaves.
    if (total.outside != 0) {
        const U64 left = (drawn < settings.limit) ? (settings.limit - drawn) : 0;
        const double outsideDistance = demoteDistance(work, slices, eFlagOutside, total.outside, left, total.outsideFarthest);
        drawn += demote(work, slices, eFlagOutside, outsideDistance, false, wasDemoted);
    }
    result.drawn = drawn;
    result.demoteDistance = distance;

    for (std::size_t unitIndex = 0; unitIndex < units.size(); ++unitIndex) {
        if (work.gprims[unitIndex].flags & eFlagDemoted) {
            result.demoted.insert(units[unitIndex].path);
            ++result.demotedCount;
        }
    }
    std::vector<std::size_t> demotedOf(slices.size(), 0);
    forEachChunk(slices.size(), [&](std::size_t at) {
        const Slice& slice = slices[at];
        const std::vector<std::uint8_t>& flags = work.instancers[slice.slot].at.flags;
        for (std::size_t index = slice.begin; index < slice.end; ++index) {
            demotedOf[at] += (flags[index] & eFlagDemoted) ? 1 : 0;
        }
    });
    std::vector<InstancerResult*> records(work.instancers.size(), nullptr);
    for (std::size_t at = 0; at < slices.size(); ++at) {
        if (demotedOf[at] == 0) {
            continue;
        }
        const std::size_t slot = slices[at].slot;
        if (!records[slot]) {
            records[slot] = &result.instancers[units[work.instancers[slot].unit].path];
            records[slot]->demoted.assign(work.instancers[slot].at.flags.size(), false);
        }
        records[slot]->demotedCount += demotedOf[at];
        result.demotedCount += demotedOf[at];
    }
    forEachChunk(slices.size(), [&](std::size_t at) {
        const Slice& slice = slices[at];
        if (demotedOf[at] == 0) {
            return;
        }
        const std::vector<std::uint8_t>& flags = work.instancers[slice.slot].at.flags;
        std::vector<bool>& demoted = records[slice.slot]->demoted;
        for (std::size_t index = slice.begin; index < slice.end; ++index) {
            if (flags[index] & eFlagDemoted) {
                demoted[index] = true;
            }
        }
    });
    keep();

    return result;
} // SceneViewBudget::solve

void
SceneViewBudget::forEachAtOnce(std::size_t count,
                               const std::function<void(std::size_t)>& body)
{
    forEachChunk(count, body);
}

bool
SceneViewBudget::loadChunkWaits(U64 followUp)
{
    return (followUp != 0) && ((followUp & (followUp - 1)) == 0);
}

NATRON_NAMESPACE_EXIT
