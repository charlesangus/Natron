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

#include "EmbreeTracer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

#include <embree4/rtcore.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>
#include <tbb/task_group.h>
#include <xmmintrin.h>

#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/diagnostic.h>

#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const std::size_t kPacketSize = 16;

// Without ROBUST, rays can slip through the edge two triangles share. FILTER_FUNCTION_IN_ARGUMENTS lets
// a shadow query skip the casters its light is not shadow-linked to.
const RTCSceneFlags kSceneFlags = static_cast<RTCSceneFlags>(RTC_SCENE_FLAG_DYNAMIC | RTC_SCENE_FLAG_ROBUST | RTC_SCENE_FLAG_FILTER_FUNCTION_IN_ARGUMENTS);

// Embree's progress callback, a build's only stop point, first fires once a subtree is down to about a
// thousand primitives; on one large geometry every level above that splits the whole mesh. Splitting a mesh
// into geometries of this many triangles keeps the time between stop checks to a chunk's top levels.
const std::size_t kTrianglesPerChunk = std::size_t(1) << 16;
const std::size_t kPointsPerCopy = std::size_t(1) << 18;
// Embree reads a float3 vertex with a 16-byte load, so the last one needs a float past it.
const std::size_t kVertexPadding = 16;

// The context of every query. Embree hands a user geometry's callbacks the context but not the query's own
// filter, so the disc callbacks find the filter here; Embree hands a filter the first member. A ray's id is its
// lane, and start + lane its index in rays.
struct QueryContext {
    RTCRayQueryContext context;
    RTCFilterFunctionN filter = nullptr;
    const Tracer::RayBatch* rays = nullptr;
    std::size_t start = 0;
};

// The context of a filtered occlusion query.
struct OcclusionContext {
    QueryContext query;
    const OcclusionFilter* filter;
};

void
filterOccluders(const RTCFilterFunctionNArguments* args)
{
    const OcclusionContext* context = reinterpret_cast<const OcclusionContext*>(args->context);

    for (unsigned int i = 0; i < args->N; ++i) {
        if (args->valid[i] == 0) {
            continue;
        }

        const std::size_t ray = context->query.start + RTCRayN_id(args->ray, args->N, i);
        const unsigned int instance = RTCHitN_instID(args->hit, args->N, i, 0);

        if (instance != RTC_INVALID_GEOMETRY_ID && !context->filter->blocks(ray, instance)) {
            args->valid[i] = 0;
        }
    }
}

void
reportEmbreeError(void* /*userData*/,
                  RTCError code,
                  const char* message)
{
    if (code == RTC_ERROR_CANCELLED) {
        return;
    }
    TF_WARN("Embree error %d: %s", static_cast<int>(code), message ? message : "");
}

// Refitting is only honoured on a two-level scene, which is what low build quality selects.
RTCScene
newRefittableScene(RTCDevice device)
{
    RTCScene scene = rtcNewScene(device);

    rtcSetSceneFlags(scene, kSceneFlags);
    rtcSetSceneBuildQuality(scene, RTC_BUILD_QUALITY_LOW);

    return scene;
}

// Traversal slows down badly on denormals. The flags go back afterwards because the calling thread
// belongs to the render pool and runs other nodes' work.
class ScopedFlushDenormals {
public:
    ScopedFlushDenormals()
        : _saved(_mm_getcsr())
    {
        const unsigned int flushToZero = 1u << 15;
        const unsigned int denormalsAreZero = 1u << 6;

        _mm_setcsr(_saved | flushToZero | denormalsAreZero);
    }

    ~ScopedFlushDenormals()
    {
        _mm_setcsr(_saved);
    }

private:
    const unsigned int _saved;
};

bool
wasStopped(const std::atomic<bool>* stop)
{
    return stop && stop->load(std::memory_order_relaxed);
}

// Also false when stop ended the check, which the caller tells apart by stop.
bool
trianglesAreInRange(const UtilityScene::Geometry& geometry,
                    const std::atomic<bool>* stop)
{
    const int pointCount = static_cast<int>(geometry.points.size());
    const GfVec3i* triangles = geometry.triangles.cdata();
    const std::size_t total = geometry.triangles.size();

    for (std::size_t first = 0; first < total; first += kTrianglesPerChunk) {
        if (wasStopped(stop)) {
            return false;
        }

        const std::size_t last = std::min(first + kTrianglesPerChunk, total);

        for (std::size_t t = first; t < last; ++t) {
            for (int corner = 0; corner < 3; ++corner) {
                if (triangles[t][corner] < 0 || triangles[t][corner] >= pointCount) {
                    return false;
                }
            }
        }
    }

    return true;
}

// Returns false when stop ended it.
bool
copyPoints(GfVec3f* to,
           const GfVec3f* from,
           std::size_t count,
           const std::atomic<bool>* stop)
{
    for (std::size_t first = 0; first < count; first += kPointsPerCopy) {
        if (wasStopped(stop)) {
            return false;
        }
        std::memcpy(to + first, from + first, std::min(kPointsPerCopy, count - first) * sizeof(GfVec3f));
    }

    return true;
}

bool
continueBuild(void* stop,
              double /*progress*/)
{
    return !static_cast<const std::atomic<bool>*>(stop)->load(std::memory_order_relaxed);
}

// A commit that stop can cut short. The scene then holds nothing usable: its caller rebuilds it.
void
commitCancellable(RTCDevice device,
                  RTCScene scene,
                  const std::atomic<bool>* stop)
{
    if (stop) {
        rtcSetSceneProgressMonitorFunction(scene, continueBuild, const_cast<std::atomic<bool>*>(stop));
    }
    rtcCommitScene(scene);
    if (stop) {
        rtcSetSceneProgressMonitorFunction(scene, nullptr, nullptr);
        // Embree keeps the last error per thread; a cancelled commit would otherwise leave it for the next caller.
        (void)rtcGetDeviceError(device);
    }
}

// A deforming geometry's points at each of its snapshot's time steps; one step for a still one.
std::size_t
timeStepsOf(const UtilityScene::Geometry& source)
{
    return std::max<std::size_t>(1, source.pointSteps.size());
}

const GfVec3f*
pointsAtStep(const UtilityScene::Geometry& source,
             std::size_t step)
{
    return source.pointSteps.empty() ? source.points.cdata() : source.pointSteps[step].cdata();
}

// The shape a geometry traces as: a mesh's triangles, or its points as discs or spheres; None draws nothing.
enum class TracedShape {
    Triangles,
    Discs,
    Spheres,
    None,
};

TracedShape
tracedShapeOf(const UtilityScene::Geometry& source,
              Tracer::PointShape pointShape)
{
    if (source.kind == UtilityScene::eGeometryTriangles) {
        return TracedShape::Triangles;
    }
    if (pointShape == Tracer::PointShape::Disc) {
        return TracedShape::Discs;
    }

    return pointShape == Tracer::PointShape::Sphere ? TracedShape::Spheres : TracedShape::None;
}

// Each point's centre and radius at a step, as Embree's point primitives read them. A point whose width is not
// positive and finite, or whose centre is not finite, is all NaN, which Embree's builders leave out, so the
// others keep their indices.
bool
fillPointStep(GfVec4f* to,
              const UtilityScene::Geometry& source,
              std::size_t step,
              const std::atomic<bool>* stop)
{
    const GfVec3f* points = pointsAtStep(source, step);
    const std::size_t count = source.points.size();
    const float nan = std::numeric_limits<float>::quiet_NaN();

    for (std::size_t first = 0; first < count; first += kPointsPerCopy) {
        if (wasStopped(stop)) {
            return false;
        }

        const std::size_t last = std::min(first + kPointsPerCopy, count);

        for (std::size_t i = first; i < last; ++i) {
            const GfVec3f& centre = points[i];

            to[i] = UtilityScene::pointDrawn(source, i) ? GfVec4f(centre[0], centre[1], centre[2], UtilityScene::radiusAt(source, step, i)) : GfVec4f(nan);
        }
    }

    return true;
}

// The points of one disc chunk at each time step, which its callbacks read.
struct DiscChunk {
    std::vector<const GfVec4f*> steps;
};

void
discBounds(const RTCBoundsFunctionArguments* args)
{
    const DiscChunk* chunk = static_cast<const DiscChunk*>(args->geometryUserPtr);
    const GfVec4f& point = chunk->steps[args->timeStep][args->primID];
    RTCBounds* bounds = args->bounds_o;

    bounds->lower_x = point[0] - point[3];
    bounds->lower_y = point[1] - point[3];
    bounds->lower_z = point[2] - point[3];
    bounds->upper_x = point[0] + point[3];
    bounds->upper_y = point[1] + point[3];
    bounds->upper_z = point[2] + point[3];
}

// The point at the ray's time, interpolated between the steps Embree spreads evenly over 0 to 1.
GfVec4f
discAt(const DiscChunk& chunk,
       unsigned int point,
       float time)
{
    const std::size_t steps = chunk.steps.size();

    if (steps < 2) {
        return chunk.steps[0][point];
    }

    const float scaled = std::min(std::max(time, 0.f), 1.f) * static_cast<float>(steps - 1);
    const std::size_t span = std::min(static_cast<std::size_t>(scaled), steps - 2);
    const float fraction = scaled - static_cast<float>(span);

    return chunk.steps[span][point] * (1.f - fraction) + chunk.steps[span + 1][point] * fraction;
}

// Whether the ray leaves this very disc, which, facing the ray's origin as every disc does, would stop it.
bool
leavesDisc(const QueryContext& query,
           unsigned int chunk,
           unsigned int point,
           RTCRayN* rays,
           unsigned int N,
           unsigned int lane)
{
    if (!query.rays) {
        return false;
    }

    const std::size_t ray = query.start + RTCRayN_id(rays, N, lane);
    const std::uint32_t primitive = static_cast<std::uint32_t>(chunk * kTrianglesPerChunk + point);

    return query.rays->from(query.rays->fromInstance, ray) == query.context.instID[0] && query.rays->from(query.rays->fromPrimitive, ray) == primitive;
}

// Embree's own ray-facing disc rejects every ray starting within the point's radius of its centre, so the near
// plane cut a camera-facing disc that the GPU draws. This matches hitPoint() in PointHits.slang instead.
bool
hitDisc(const DiscChunk& chunk,
        unsigned int point,
        RTCRayN* rays,
        unsigned int N,
        unsigned int lane,
        float* t)
{
    const GfVec4f disc = discAt(chunk, point, RTCRayN_time(rays, N, lane));
    const GfVec3f origin(RTCRayN_org_x(rays, N, lane), RTCRayN_org_y(rays, N, lane), RTCRayN_org_z(rays, N, lane));
    const GfVec3f direction(RTCRayN_dir_x(rays, N, lane), RTCRayN_dir_y(rays, N, lane), RTCRayN_dir_z(rays, N, lane));
    const GfVec3f towards = GfVec3f(disc[0], disc[1], disc[2]) - origin;
    const float middle = GfDot(towards, direction) / GfDot(direction, direction);
    const GfVec3f across = towards - middle * direction;
    const float room = disc[3] * disc[3] - GfDot(across, across);

    *t = middle;

    return disc[3] > 0.f && room >= 0.f && middle >= RTCRayN_tnear(rays, N, lane) && middle <= RTCRayN_tfar(rays, N, lane);
}

// A one-ray copy of a packet's lane, which the filters are handed as a packet of one.
struct LaneRay {
    RTCRay ray;
    RTCHit hit;
};

LaneRay
laneRay(RTCRayN* rays,
        unsigned int N,
        unsigned int lane,
        float t,
        const RTCIntersectFunctionNArguments* intersect,
        const RTCOccludedFunctionNArguments* occluded)
{
    LaneRay one;
    const RTCRayQueryContext* context = intersect ? intersect->context : occluded->context;

    one.ray.org_x = RTCRayN_org_x(rays, N, lane);
    one.ray.org_y = RTCRayN_org_y(rays, N, lane);
    one.ray.org_z = RTCRayN_org_z(rays, N, lane);
    one.ray.tnear = RTCRayN_tnear(rays, N, lane);
    one.ray.dir_x = RTCRayN_dir_x(rays, N, lane);
    one.ray.dir_y = RTCRayN_dir_y(rays, N, lane);
    one.ray.dir_z = RTCRayN_dir_z(rays, N, lane);
    one.ray.time = RTCRayN_time(rays, N, lane);
    one.ray.tfar = t;
    one.ray.mask = RTCRayN_mask(rays, N, lane);
    one.ray.id = RTCRayN_id(rays, N, lane);
    one.ray.flags = RTCRayN_flags(rays, N, lane);
    // Two-sided, facing the ray's origin.
    one.hit.Ng_x = -one.ray.dir_x;
    one.hit.Ng_y = -one.ray.dir_y;
    one.hit.Ng_z = -one.ray.dir_z;
    one.hit.u = 0.f;
    one.hit.v = 0.f;
    one.hit.primID = intersect ? intersect->primID : occluded->primID;
    one.hit.geomID = intersect ? intersect->geomID : occluded->geomID;
    for (unsigned int level = 0; level < RTC_MAX_INSTANCE_LEVEL_COUNT; ++level) {
        one.hit.instID[level] = context->instID[level];
#if defined(RTC_GEOMETRY_INSTANCE_ARRAY)
        one.hit.instPrimID[level] = context->instPrimID[level];
#endif
    }

    return one;
}

void
intersectDiscs(const RTCIntersectFunctionNArguments* args)
{
    const DiscChunk& chunk = *static_cast<const DiscChunk*>(args->geometryUserPtr);
    const QueryContext* query = reinterpret_cast<const QueryContext*>(args->context);
    const unsigned int N = args->N;
    RTCRayN* rays = RTCRayHitN_RayN(args->rayhit, N);
    RTCHitN* hits = RTCRayHitN_HitN(args->rayhit, N);

    for (unsigned int lane = 0; lane < N; ++lane) {
        float t;

        if (args->valid[lane] == 0 || !hitDisc(chunk, args->primID, rays, N, lane, &t) || leavesDisc(*query, args->geomID, args->primID, rays, N, lane)) {
            continue;
        }

        LaneRay one = laneRay(rays, N, lane, t, args, nullptr);
        int accepted = -1;
        RTCFilterFunctionNArguments filter;

        filter.valid = &accepted;
        filter.geometryUserPtr = args->geometryUserPtr;
        filter.context = args->context;
        filter.ray = reinterpret_cast<RTCRayN*>(&one.ray);
        filter.hit = reinterpret_cast<RTCHitN*>(&one.hit);
        filter.N = 1;
        rtcInvokeIntersectFilterFromGeometry(args, &filter);
        if (accepted != 0 && query->filter) {
            query->filter(&filter);
        }
        if (accepted == 0) {
            continue;
        }
        RTCRayN_tfar(rays, N, lane) = t;
        RTCHitN_Ng_x(hits, N, lane) = one.hit.Ng_x;
        RTCHitN_Ng_y(hits, N, lane) = one.hit.Ng_y;
        RTCHitN_Ng_z(hits, N, lane) = one.hit.Ng_z;
        RTCHitN_u(hits, N, lane) = one.hit.u;
        RTCHitN_v(hits, N, lane) = one.hit.v;
        RTCHitN_primID(hits, N, lane) = one.hit.primID;
        RTCHitN_geomID(hits, N, lane) = one.hit.geomID;
        for (unsigned int level = 0; level < RTC_MAX_INSTANCE_LEVEL_COUNT; ++level) {
            RTCHitN_instID(hits, N, lane, level) = one.hit.instID[level];
#if defined(RTC_GEOMETRY_INSTANCE_ARRAY)
            RTCHitN_instPrimID(hits, N, lane, level) = one.hit.instPrimID[level];
#endif
        }
    }
}

void
occludedByDiscs(const RTCOccludedFunctionNArguments* args)
{
    const DiscChunk& chunk = *static_cast<const DiscChunk*>(args->geometryUserPtr);
    const QueryContext* query = reinterpret_cast<const QueryContext*>(args->context);
    const unsigned int N = args->N;

    for (unsigned int lane = 0; lane < N; ++lane) {
        float t;

        if (args->valid[lane] == 0 || !hitDisc(chunk, args->primID, args->ray, N, lane, &t) || leavesDisc(*query, args->geomID, args->primID, args->ray, N, lane)) {
            continue;
        }

        LaneRay one = laneRay(args->ray, N, lane, t, nullptr, args);
        int accepted = -1;
        RTCFilterFunctionNArguments filter;

        filter.valid = &accepted;
        filter.geometryUserPtr = args->geometryUserPtr;
        filter.context = args->context;
        filter.ray = reinterpret_cast<RTCRayN*>(&one.ray);
        filter.hit = reinterpret_cast<RTCHitN*>(&one.hit);
        filter.N = 1;
        rtcInvokeOccludedFilterFromGeometry(args, &filter);
        if (accepted != 0 && query->filter) {
            query->filter(&filter);
        }
        if (accepted != 0) {
            RTCRayN_tfar(args->ray, N, lane) = -std::numeric_limits<float>::infinity();
        }
    }
}

// One geometry's structure. A geometry with nothing to trace has a null scene and no instances.
class GeometryScene {
public:
    // A stop leaves it unfinished, to be thrown away.
    GeometryScene(RTCDevice device,
                  const UtilityScene::Geometry& source,
                  TracedShape shape,
                  const std::atomic<bool>* stop)
        : _triangles(source.triangles)
        , _pointCount(source.points.size())
        , _steps(timeStepsOf(source))
        , _shape(shape)
        , _topologyVersion(source.topologyVersion)
        , _pointsVersion(source.pointsVersion)
        , _committed(false)
    {
        if (shape == TracedShape::Discs || shape == TracedShape::Spheres) {
            buildPoints(device, source, stop);

            return;
        }
        if (shape != TracedShape::Triangles || source.points.empty() || source.triangles.empty()) {
            return;
        }
        if (!trianglesAreInRange(source, stop)) {
            if (!wasStopped(stop)) {
                TF_WARN("%s has triangles outside its %zu points and will not draw", source.path.GetText(), source.points.size());
            }

            return;
        }
        // One buffer per step, which every chunk reads its corners from.
        _vertexBuffers.resize(_steps, nullptr);
        _vertices.resize(_steps, nullptr);
        for (std::size_t step = 0; step < _steps; ++step) {
            _vertexBuffers[step] = rtcNewBuffer(device, _pointCount * sizeof(GfVec3f) + kVertexPadding);
            _vertices[step] = static_cast<GfVec3f*>(rtcGetBufferData(_vertexBuffers[step]));
            if (!copyPoints(_vertices[step], pointsAtStep(source, step), _pointCount, stop)) {
                return;
            }
        }
        _scene = newRefittableScene(device);
        utilityProfile::markPhase("embree: make chunks");

        const std::size_t total = _triangles.size();

        for (std::size_t first = 0; first < total; first += kTrianglesPerChunk) {
            RTCGeometry chunk = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);

            // Embree spreads the steps evenly over its time range of 0 to 1, as the snapshot's lie over the
            // shutter, and interpolates the points linearly between them.
            rtcSetGeometryTimeStepCount(chunk, static_cast<unsigned int>(_steps));
            for (std::size_t step = 0; step < _steps; ++step) {
                rtcSetGeometryBuffer(chunk, RTC_BUFFER_TYPE_VERTEX, static_cast<unsigned int>(step), RTC_FORMAT_FLOAT3, _vertexBuffers[step], 0,
                                     sizeof(GfVec3f), _pointCount);
            }
            rtcSetSharedGeometryBuffer(chunk, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3, _triangles.cdata(), first * sizeof(GfVec3i),
                                       sizeof(GfVec3i), std::min(kTrianglesPerChunk, total - first));
            // A refit keeps a still mesh's tree; a deforming one's motion tree is built anew each time.
            rtcSetGeometryBuildQuality(chunk, _steps > 1 ? RTC_BUILD_QUALITY_MEDIUM : RTC_BUILD_QUALITY_REFIT);
            rtcCommitGeometry(chunk);
            // The id is the chunk's index, which a hit's triangle index is found from.
            rtcAttachGeometryByID(_scene, chunk, static_cast<unsigned int>(_chunks.size()));
            _chunks.push_back(chunk);
        }
    }

    ~GeometryScene()
    {
        utilityProfile::markPhase("embree: release geometry");
        for (RTCGeometry chunk : _chunks) {
            rtcReleaseGeometry(chunk);
        }
        for (RTCBuffer buffer : _vertexBuffers) {
            if (buffer) {
                rtcReleaseBuffer(buffer);
            }
        }
        if (_scene) {
            rtcReleaseScene(_scene);
        }
    }

    GeometryScene(const GeometryScene&) = delete;
    GeometryScene& operator=(const GeometryScene&) = delete;

    RTCScene scene() const
    {
        return _scene;
    }

    bool tracesPoints() const
    {
        return _shape == TracedShape::Discs || _shape == TracedShape::Spheres;
    }

    bool needsRebuild(const UtilityScene::Geometry& source,
                      TracedShape shape) const
    {
        return shape != _shape || source.topologyVersion != _topologyVersion || source.points.size() != _pointCount || timeStepsOf(source) != _steps || (_scene && !_committed);
    }

    void setCommitted()
    {
        _committed = true;
    }

    bool needsRefit(const UtilityScene::Geometry& source) const
    {
        return source.pointsVersion != _pointsVersion;
    }

    // Returns whether anything will need committing. A stop leaves it uncommitted, which needsRebuild() then says.
    bool refit(const UtilityScene::Geometry& source,
               const std::atomic<bool>* stop)
    {
        _pointsVersion = source.pointsVersion;
        if (!_scene) {
            return false;
        }
        _committed = false;
        if (tracesPoints()) {
            for (std::size_t step = 0; step < _steps; ++step) {
                if (!fillPointStep(static_cast<GfVec4f*>(rtcGetBufferData(_vertexBuffers[step])), source, step, stop)) {
                    return true;
                }
                // A disc chunk's callbacks read the buffer in place; committing it below has its bounds taken anew.
                for (std::size_t i = 0; _shape == TracedShape::Spheres && i < _chunks.size(); ++i) {
                    rtcUpdateGeometryBuffer(_chunks[i], RTC_BUFFER_TYPE_VERTEX, static_cast<unsigned int>(step));
                }
            }
            for (RTCGeometry chunk : _chunks) {
                rtcCommitGeometry(chunk);
            }

            return true;
        }
        for (std::size_t step = 0; step < _steps; ++step) {
            std::memcpy(_vertices[step], pointsAtStep(source, step), _pointCount * sizeof(GfVec3f));
            for (RTCGeometry chunk : _chunks) {
                rtcUpdateGeometryBuffer(chunk, RTC_BUFFER_TYPE_VERTEX, static_cast<unsigned int>(step));
            }
        }
        for (RTCGeometry chunk : _chunks) {
            rtcCommitGeometry(chunk);
        }

        return true;
    }

private:
    void buildPoints(RTCDevice device,
                     const UtilityScene::Geometry& source,
                     const std::atomic<bool>* stop)
    {
        if (source.kind != UtilityScene::eGeometryPoints || source.points.empty()) {
            return;
        }
        _vertexBuffers.resize(_steps, nullptr);
        for (std::size_t step = 0; step < _steps; ++step) {
            _vertexBuffers[step] = rtcNewBuffer(device, _pointCount * sizeof(GfVec4f));
            if (!fillPointStep(static_cast<GfVec4f*>(rtcGetBufferData(_vertexBuffers[step])), source, step, stop)) {
                return;
            }
        }
        _scene = newRefittableScene(device);
        for (std::size_t first = 0; first < _pointCount; first += kTrianglesPerChunk) {
            if (wasStopped(stop)) {
                return;
            }

            const std::size_t count = std::min(kTrianglesPerChunk, _pointCount - first);
            RTCGeometry chunk = rtcNewGeometry(device, _shape == TracedShape::Discs ? RTC_GEOMETRY_TYPE_USER : RTC_GEOMETRY_TYPE_SPHERE_POINT);

            rtcSetGeometryTimeStepCount(chunk, static_cast<unsigned int>(_steps));
            if (_shape == TracedShape::Discs) {
                _discChunks.push_back(std::unique_ptr<DiscChunk>(new DiscChunk));
                for (std::size_t step = 0; step < _steps; ++step) {
                    _discChunks.back()->steps.push_back(static_cast<const GfVec4f*>(rtcGetBufferData(_vertexBuffers[step])) + first);
                }
                rtcSetGeometryUserPrimitiveCount(chunk, static_cast<unsigned int>(count));
                rtcSetGeometryUserData(chunk, _discChunks.back().get());
                rtcSetGeometryBoundsFunction(chunk, discBounds, nullptr);
                rtcSetGeometryIntersectFunction(chunk, intersectDiscs);
                rtcSetGeometryOccludedFunction(chunk, occludedByDiscs);
            } else {
                for (std::size_t step = 0; step < _steps; ++step) {
                    rtcSetGeometryBuffer(chunk, RTC_BUFFER_TYPE_VERTEX, static_cast<unsigned int>(step), RTC_FORMAT_FLOAT4, _vertexBuffers[step], first * sizeof(GfVec4f),
                                         sizeof(GfVec4f), count);
                }
            }
            // Points that move have no tree to refit, and a refit would keep the bounds of points that have
            // since been left out.
            rtcSetGeometryBuildQuality(chunk, RTC_BUILD_QUALITY_MEDIUM);
            rtcCommitGeometry(chunk);
            rtcAttachGeometryByID(_scene, chunk, static_cast<unsigned int>(_chunks.size()));
            _chunks.push_back(chunk);
        }
    }

    // kTrianglesPerChunk consecutive triangles, or points, each, the last fewer.
    std::vector<RTCGeometry> _chunks;
    // What each disc chunk's callbacks are given, at addresses that stay put.
    std::vector<std::unique_ptr<DiscChunk>> _discChunks;
    RTCScene _scene = nullptr;
    std::vector<RTCBuffer> _vertexBuffers;
    std::vector<GfVec3f*> _vertices;
    // Embree reads the triangles from this array's storage, so it has to outlive the geometry.
    VtVec3iArray _triangles;
    std::size_t _pointCount;
    std::size_t _steps;
    TracedShape _shape;
    std::uint64_t _topologyVersion;
    std::uint64_t _pointsVersion;
    bool _committed;
};

struct Placement {
    UtilityScene::GeometryId geometry;
    GfMatrix4d transform;
    // A moving instance's transform at each of the snapshot's time steps; empty for a still one.
    std::vector<UtilityScene::Decomposition> steps;
};

// A point a lane of a packet passes through.
struct PointCrossing {
    unsigned int lane;
    std::uint32_t instance;
    std::uint32_t point;
    float t;
};

// The context of an accumulatePoints() query. Every hit is rejected so that traversal goes on to the next, and a
// sphere's far side is then offered too, so a point may be among the crossings more than once.
struct AccumulateContext {
    QueryContext query;
    std::vector<PointCrossing>* crossings;
};

void
accumulateHits(const RTCFilterFunctionNArguments* args)
{
    AccumulateContext* context = reinterpret_cast<AccumulateContext*>(args->context);

    for (unsigned int i = 0; i < args->N; ++i) {
        if (args->valid[i] == 0) {
            continue;
        }
        args->valid[i] = 0;

        const unsigned int lane = RTCRayN_id(args->ray, args->N, i);
        const unsigned int instance = RTCHitN_instID(args->hit, args->N, i, 0);
        const unsigned int chunk = RTCHitN_geomID(args->hit, args->N, i);
        const unsigned int point = RTCHitN_primID(args->hit, args->N, i);

        if (lane >= kPacketSize || instance == RTC_INVALID_GEOMETRY_ID) {
            continue;
        }
        context->crossings->push_back(PointCrossing { lane, instance, static_cast<std::uint32_t>(chunk * kTrianglesPerChunk + point), RTCRayN_tfar(args->ray, args->N, i) });
    }
}

bool
sameDecomposition(const UtilityScene::Decomposition& a,
                  const UtilityScene::Decomposition& b)
{
    return a.translation == b.translation && a.rotation == b.rotation && std::equal(a.stretch, a.stretch + 6, b.stretch);
}

bool
samePlace(const Placement& a,
          const Placement& b)
{
    return a.transform == b.transform && a.steps.size() == b.steps.size() && std::equal(a.steps.begin(), a.steps.end(), b.steps.begin(), sameDecomposition);
}

// The instances Embree has are kept only while each places the same geometry with as many time steps.
bool
sameGeometries(const std::vector<Placement>& a,
               const std::vector<Placement>& b)
{
    return a.size() == b.size()
        && std::equal(a.begin(), a.end(), b.begin(), [](const Placement& x, const Placement& y) { return x.geometry == y.geometry && x.steps.size() == y.steps.size(); });
}

void
setInstanceTransform(RTCGeometry instance,
                     const Placement& placement)
{
    if (placement.steps.size() > 1) {
        // Embree slerps the rotation and lerps the rest between steps, as the shading kernels do, so
        // that a hit lies on the surface they shade.
        for (std::size_t step = 0; step < placement.steps.size(); ++step) {
            const UtilityScene::Decomposition& d = placement.steps[step];
            RTCQuaternionDecomposition q;

            rtcInitQuaternionDecomposition(&q);
            rtcQuaternionDecompositionSetScale(&q, static_cast<float>(d.stretch[0]), static_cast<float>(d.stretch[3]), static_cast<float>(d.stretch[5]));
            rtcQuaternionDecompositionSetSkew(&q, static_cast<float>(d.stretch[1]), static_cast<float>(d.stretch[2]), static_cast<float>(d.stretch[4]));
            rtcQuaternionDecompositionSetQuaternion(&q, static_cast<float>(d.rotation[0]), static_cast<float>(d.rotation[1]), static_cast<float>(d.rotation[2]), static_cast<float>(d.rotation[3]));
            rtcQuaternionDecompositionSetTranslation(&q, static_cast<float>(d.translation[0]), static_cast<float>(d.translation[1]), static_cast<float>(d.translation[2]));
            rtcSetGeometryTransformQuaternion(instance, static_cast<unsigned int>(step), &q);
        }

        return;
    }
    float matrix[16];
    const double* source = placement.transform.data();

    // GfMatrix4d's row vectors lie in memory exactly as Embree's columns do.
    std::copy(source, source + 16, matrix);
    rtcSetGeometryTransform(instance, 0, RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR, matrix);
}

void
fillRays(const Tracer::RayBatch& rays,
         std::size_t start,
         std::size_t count,
         int* valid,
         RTCRay16& packet)
{
    for (std::size_t i = 0; i < kPacketSize; ++i) {
        valid[i] = 0;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t ray = start + i;

        valid[i] = -1;
        packet.org_x[i] = rays.originX[ray];
        packet.org_y[i] = rays.originY[ray];
        packet.org_z[i] = rays.originZ[ray];
        packet.dir_x[i] = rays.directionX[ray];
        packet.dir_y[i] = rays.directionY[ray];
        packet.dir_z[i] = rays.directionZ[ray];
        packet.tnear[i] = rays.tMin[ray];
        packet.tfar[i] = rays.tMax[ray];
        // Embree's time range is the snapshot's shutter, 0 to 1, the rays' own.
        packet.time[i] = rays.time ? rays.time[ray] : 0.5f;
        packet.mask[i] = 0xffffffffu;
        packet.id[i] = static_cast<unsigned int>(i);
        packet.flags[i] = 0;
    }
}
} // anon namespace

struct EmbreeTracer::Implementation {
    Implementation()
        // Threads stay unset here: on Embree's TBB build a thread count applies to the whole process,
        // USD's work included. update() caps each build with an arena instead.
        : device(rtcNewDevice(nullptr))
    {
        rtcSetDeviceErrorFunction(device, reportEmbreeError, nullptr);
    }

    ~Implementation()
    {
        releaseInstanceScene();
        geometries.clear();
        rtcReleaseDevice(device);
    }

    void releaseInstanceScene()
    {
        for (RTCGeometry instance : instances) {
            if (instance) {
                rtcReleaseGeometry(instance);
            }
        }
        instances.clear();
        if (instanceScene) {
            rtcReleaseScene(instanceScene);
            instanceScene = nullptr;
        }
        if (additiveScene) {
            rtcReleaseScene(additiveScene);
            additiveScene = nullptr;
        }
    }

    TracedShape shapeOf(const UtilityScene::Geometry& source) const
    {
        return tracedShapeOf(source, pointShape);
    }

    // Returns false when stop ended it early.
    bool buildInstanceScene(const std::vector<Placement>& newPlacements,
                            const std::atomic<bool>* stop)
    {
        releaseInstanceScene();
        instanceScene = newRefittableScene(device);
        additiveScene = newRefittableScene(device);
        instances.assign(newPlacements.size(), nullptr);
        for (std::size_t i = 0; i < newPlacements.size(); ++i) {
            if (wasStopped(stop)) {
                return false;
            }

            const auto found = geometries.find(newPlacements[i].geometry);

            if (found == geometries.end() || !found->second->scene()) {
                continue;
            }
            RTCGeometry instance = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_INSTANCE);

            rtcSetGeometryInstancedScene(instance, found->second->scene());
            if (newPlacements[i].steps.size() > 1) {
                rtcSetGeometryTimeStepCount(instance, static_cast<unsigned int>(newPlacements[i].steps.size()));
            }
            setInstanceTransform(instance, newPlacements[i]);
            rtcSetGeometryBuildQuality(instance, newPlacements[i].steps.size() > 1 ? RTC_BUILD_QUALITY_LOW : RTC_BUILD_QUALITY_REFIT);
            rtcCommitGeometry(instance);
            // The id Embree reports a hit under is the index into the snapshot's instances.
            rtcAttachGeometryByID(additivePoints && found->second->tracesPoints() ? additiveScene : instanceScene, instance, static_cast<unsigned int>(i));
            instances[i] = instance;
        }

        return true;
    }

    // After a stop, whose update may have left any of the instance scene's parts half done. Geometry
    // scenes left uncommitted say so themselves.
    bool abandonUpdate()
    {
        utilityProfile::markPhase("embree: abandon update");
        releaseInstanceScene();
        placements.clear();
        synced = false;
        stopped = true;

        return false;
    }

    // Embree binds a scene's build context once, to the context of the task its first commit runs in,
    // and keeps it for the scene's life. Committed from a stack-scoped parallel_for, a cached scene would
    // keep a dead parent that any later TBB cancellation walks. Declared first so that it outlives every
    // scene the destructor releases.
    tbb::task_group_context commitContext { tbb::task_group_context::isolated };
    RTCDevice device;
    RTCScene instanceScene = nullptr;
    // The instances of points geometries while points are additive, which only accumulatePoints() traces.
    RTCScene additiveScene = nullptr;
    Tracer::PointShape pointShape = Tracer::PointShape::Disc;
    bool additivePoints = false;
    // Indexed like placements; null where the geometry has nothing to trace.
    std::vector<RTCGeometry> instances;
    std::map<UtilityScene::GeometryId, std::unique_ptr<GeometryScene>> geometries;
    std::vector<Placement> placements;
    // The dense geometry index of each entry of the snapshot's instances.
    std::vector<std::uint32_t> instanceGeometry;
    // By dense geometry index, whether it is a points geometry.
    std::vector<std::uint8_t> pointGeometries;
    std::uint64_t version = 0;
    bool synced = false;
    // setPointMode() changed what goes into which instance scene since they were built.
    bool modeChanged = false;
    // Embree's errors go to reportEmbreeError, which warns and lets the update go on, so only a stop
    // ends one early.
    bool stopped = false;
    Stats counters;
};

EmbreeTracer::EmbreeTracer()
    : _imp(new Implementation())
{
}

EmbreeTracer::~EmbreeTracer()
{
}

bool
EmbreeTracer::update(const UtilityScene::Snapshot& snapshot,
                     int threads,
                     const std::atomic<bool>* stop)
{
    Implementation& imp = *_imp;

    imp.stopped = false;
    if (imp.synced && imp.version == snapshot.version) {
        return true;
    }
    imp.synced = false;

    bool geometryReplaced = false;

    for (auto it = imp.geometries.begin(); it != imp.geometries.end();) {
        if (snapshot.geometries.count(it->first)) {
            ++it;
        } else {
            it = imp.geometries.erase(it);
            geometryReplaced = true;
        }
    }

    std::vector<GeometryScene*> toCommit;
    bool geometryRefitted = false;
    std::map<UtilityScene::GeometryId, std::uint32_t> denseIndices;
    std::uint32_t nextIndex = 0;
    std::vector<std::uint8_t> pointGeometries;

    pointGeometries.reserve(snapshot.geometries.size());

    for (const auto& entry : snapshot.geometries) {
        if (wasStopped(stop)) {
            return imp.abandonUpdate();
        }
        denseIndices[entry.first] = nextIndex++;
        pointGeometries.push_back(entry.second.kind == UtilityScene::eGeometryPoints ? 1 : 0);

        std::unique_ptr<GeometryScene>& scene = imp.geometries[entry.first];

        if (!scene || scene->needsRebuild(entry.second, imp.shapeOf(entry.second))) {
            utilityProfile::markPhase("embree: build geometry");
            scene.reset(new GeometryScene(imp.device, entry.second, imp.shapeOf(entry.second), stop));
            utilityProfile::markPhase("embree: geometry built");
            if (wasStopped(stop)) {
                // It may be half made; with no entry, the next update builds it anew.
                imp.geometries.erase(entry.first);

                return imp.abandonUpdate();
            }
            if (scene->scene()) {
                toCommit.push_back(scene.get());
                ++imp.counters.geometryBuilds;
            }
            geometryReplaced = true;
        } else if (scene->needsRefit(entry.second) && (utilityProfile::markPhase("embree: refit geometry"), scene->refit(entry.second, stop))) {
            if (wasStopped(stop)) {
                return imp.abandonUpdate();
            }
            toCommit.push_back(scene.get());
            ++imp.counters.geometryRefits;
            geometryRefitted = true;
        }
    }

    imp.pointGeometries.swap(pointGeometries);

    std::vector<Placement> placements;

    placements.reserve(snapshot.instances.size());
    imp.instanceGeometry.resize(snapshot.instances.size());
    for (std::size_t i = 0; i < snapshot.instances.size(); ++i) {
        const UtilityScene::Instance& instance = snapshot.instances[i];
        const auto dense = denseIndices.find(instance.geometry);

        placements.push_back(Placement { instance.geometry, instance.transform, instance.transformSteps.size() > 1 ? instance.transformSteps : std::vector<UtilityScene::Decomposition>() });
        imp.instanceGeometry[i] = dense == denseIndices.end() ? kNoHit : dense->second;
    }

    const bool rebuildInstances = !imp.instanceScene || geometryReplaced || imp.modeChanged || !sameGeometries(placements, imp.placements);

    // Embree's TBB builds spawn into whichever arena commits them, which holds them to the budget.
    tbb::task_arena arena(std::max(1, threads));

    utilityProfile::markPhase("embree: commit geometries");
    // A cancelled context would skip every commit below without saying so.
    imp.commitContext.reset();
    arena.execute([&]() {
        tbb::parallel_for(std::size_t(0), toCommit.size(), [&](std::size_t i) {
            if (!wasStopped(stop)) {
                commitCancellable(imp.device, toCommit[i]->scene(), stop);
            } }, imp.commitContext);
    });
    // Embree does not say which commits a stop cut short, so none of them counts.
    if (wasStopped(stop)) {
        return imp.abandonUpdate();
    }
    for (GeometryScene* scene : toCommit) {
        scene->setCommitted();
    }

    utilityProfile::markPhase("embree: geometries committed");
    if (rebuildInstances) {
        utilityProfile::markPhase("embree: build instance scene");
        if (!imp.buildInstanceScene(placements, stop)) {
            return imp.abandonUpdate();
        }
        imp.placements.swap(placements);
        utilityProfile::markPhase("embree: commit instance scene");
        arena.execute([&]() {
            commitCancellable(imp.device, imp.instanceScene, stop);
            commitCancellable(imp.device, imp.additiveScene, stop);
        });
        utilityProfile::markPhase("embree: instance scene committed");
        imp.modeChanged = false;
        ++imp.counters.instanceSceneBuilds;
    } else {
        bool instancesChanged = false;

        for (std::size_t i = 0; i < placements.size(); ++i) {
            if (wasStopped(stop)) {
                return imp.abandonUpdate();
            }

            RTCGeometry instance = imp.instances[i];
            const bool moved = !samePlace(placements[i], imp.placements[i]);

            if (!instance || !(moved || geometryRefitted)) {
                continue;
            }
            if (moved) {
                setInstanceTransform(instance, placements[i]);
            }
            // Without moving, an instance still caches the bounds of what it places, which a refit moved.
            rtcCommitGeometry(instance);
            instancesChanged = true;
        }
        imp.placements.swap(placements);
        if (instancesChanged) {
            arena.execute([&]() {
                commitCancellable(imp.device, imp.instanceScene, stop);
                commitCancellable(imp.device, imp.additiveScene, stop);
            });
            ++imp.counters.instanceSceneUpdates;
        }
    }
    if (wasStopped(stop)) {
        return imp.abandonUpdate();
    }

    imp.version = snapshot.version;
    imp.synced = true;

    return true;
}

void
EmbreeTracer::intersect(const RayBatch& rays,
                        const HitBatch& hits) const
{
    const Implementation& imp = *_imp;
    const ScopedFlushDenormals flush;

    for (std::size_t start = 0; start < rays.count; start += kPacketSize) {
        const std::size_t count = std::min(kPacketSize, rays.count - start);
        alignas(64) int valid[kPacketSize];
        RTCRayHit16 packet;

        fillRays(rays, start, count, valid, packet.ray);
        for (std::size_t i = 0; i < count; ++i) {
            packet.hit.geomID[i] = RTC_INVALID_GEOMETRY_ID;
            packet.hit.primID[i] = RTC_INVALID_GEOMETRY_ID;
            packet.hit.instID[0][i] = RTC_INVALID_GEOMETRY_ID;
        }
        if (imp.instanceScene) {
            QueryContext context;
            RTCIntersectArguments arguments;

            rtcInitRayQueryContext(&context.context);
            context.rays = &rays;
            context.start = start;
            rtcInitIntersectArguments(&arguments);
            arguments.context = &context.context;
            rtcIntersect16(valid, imp.instanceScene, &packet, &arguments);
        }
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t ray = start + i;

            if (packet.hit.geomID[i] == RTC_INVALID_GEOMETRY_ID) {
                hits.t[ray] = std::numeric_limits<float>::infinity();
                hits.u[ray] = 0.f;
                hits.v[ray] = 0.f;
                hits.geometry[ray] = kNoHit;
                hits.instance[ray] = kNoHit;
                hits.primitive[ray] = kNoHit;
            } else {
                const unsigned int instance = packet.hit.instID[0][i];
                const std::uint32_t geometry = imp.instanceGeometry[instance];

                hits.t[ray] = packet.ray.tfar[i];
                hits.u[ray] = packet.hit.u[i];
                hits.v[ray] = packet.hit.v[i];
                if (geometry < imp.pointGeometries.size() && imp.pointGeometries[geometry]) {
                    // Embree gives a point's normal in the space of the geometry the instance places, unnormalized:
                    // from the centre to the hit on a sphere, against the ray on a disc.
                    const GfVec3f normal(packet.hit.Ng_x[i], packet.hit.Ng_y[i], packet.hit.Ng_z[i]);
                    const float length = normal.GetLength();
                    const GfVec2f packed = Tracer::encodePointNormal(length > 0.f && std::isfinite(length) ? normal / length : GfVec3f(0.f, 0.f, 1.f));

                    hits.u[ray] = packed[0];
                    hits.v[ray] = packed[1];
                }
                hits.geometry[ray] = geometry;
                hits.instance[ray] = instance;
                hits.primitive[ray] = static_cast<std::uint32_t>(packet.hit.geomID[i] * kTrianglesPerChunk + packet.hit.primID[i]);
            }
        }
    }
}

void
EmbreeTracer::occluded(const RayBatch& rays,
                       std::uint8_t* blocked,
                       const OcclusionFilter* filter) const
{
    const Implementation& imp = *_imp;
    const ScopedFlushDenormals flush;

    for (std::size_t start = 0; start < rays.count; start += kPacketSize) {
        const std::size_t count = std::min(kPacketSize, rays.count - start);
        alignas(64) int valid[kPacketSize];
        RTCRay16 packet;

        fillRays(rays, start, count, valid, packet);
        if (imp.instanceScene) {
            if (filter && filter->casterMasks) {
                OcclusionContext context;
                RTCOccludedArguments arguments;

                rtcInitRayQueryContext(&context.query.context);
                context.query.filter = filterOccluders;
                context.query.rays = &rays;
                context.query.start = start;
                context.filter = filter;
                rtcInitOccludedArguments(&arguments);
                arguments.flags = static_cast<RTCRayQueryFlags>(arguments.flags | RTC_RAY_QUERY_FLAG_INVOKE_ARGUMENT_FILTER);
                arguments.context = &context.query.context;
                arguments.filter = filterOccluders;
                rtcOccluded16(valid, imp.instanceScene, &packet, &arguments);
            } else {
                QueryContext context;
                RTCOccludedArguments arguments;

                rtcInitRayQueryContext(&context.context);
                context.rays = &rays;
                context.start = start;
                rtcInitOccludedArguments(&arguments);
                arguments.context = &context.context;
                rtcOccluded16(valid, imp.instanceScene, &packet, &arguments);
            }
        }
        // Embree marks an occluded ray by setting its tfar to negative infinity.
        for (std::size_t i = 0; i < count; ++i) {
            blocked[start + i] = packet.tfar[i] == -std::numeric_limits<float>::infinity() ? 1 : 0;
        }
    }
}

void
EmbreeTracer::setPointMode(PointShape shape,
                           bool additive)
{
    Implementation& imp = *_imp;

    if (shape == imp.pointShape && additive == imp.additivePoints) {
        return;
    }
    imp.pointShape = shape;
    imp.additivePoints = additive;
    imp.modeChanged = true;
    imp.synced = false;
}

void
EmbreeTracer::accumulatePoints(const RayBatch& rays,
                               const PointVisitor& visit) const
{
    const Implementation& imp = *_imp;

    if (!imp.additivePoints || !imp.additiveScene) {
        return;
    }

    const ScopedFlushDenormals flush;
    std::vector<PointCrossing> crossings;

    for (std::size_t start = 0; start < rays.count; start += kPacketSize) {
        const std::size_t count = std::min(kPacketSize, rays.count - start);
        alignas(64) int valid[kPacketSize];
        RTCRayHit16 packet;
        AccumulateContext context;
        RTCIntersectArguments arguments;

        fillRays(rays, start, count, valid, packet.ray);
        for (std::size_t i = 0; i < kPacketSize; ++i) {
            packet.hit.geomID[i] = RTC_INVALID_GEOMETRY_ID;
            packet.hit.primID[i] = RTC_INVALID_GEOMETRY_ID;
            packet.hit.instID[0][i] = RTC_INVALID_GEOMETRY_ID;
        }
        rtcInitRayQueryContext(&context.query.context);
        context.query.filter = accumulateHits;
        crossings.clear();
        context.crossings = &crossings;
        rtcInitIntersectArguments(&arguments);
        arguments.flags = static_cast<RTCRayQueryFlags>(arguments.flags | RTC_RAY_QUERY_FLAG_INVOKE_ARGUMENT_FILTER);
        arguments.context = &context.query.context;
        arguments.filter = accumulateHits;
        rtcIntersect16(valid, imp.additiveScene, &packet, &arguments);
        std::sort(crossings.begin(), crossings.end(), [](const PointCrossing& a, const PointCrossing& b) {
            return std::tie(a.lane, a.instance, a.point, a.t) < std::tie(b.lane, b.instance, b.point, b.t);
        });
        for (std::size_t i = 0; i < crossings.size(); ++i) {
            const PointCrossing& crossing = crossings[i];

            if (i > 0 && std::tie(crossing.lane, crossing.instance, crossing.point) == std::tie(crossings[i - 1].lane, crossings[i - 1].instance, crossings[i - 1].point)) {
                continue;
            }
            visit(start + crossing.lane, imp.instanceGeometry[crossing.instance], crossing.instance, crossing.point, crossing.t);
        }
    }
}

Tracer::Stats
EmbreeTracer::stats() const
{
    return _imp->counters;
}

Tracer::Outcome
EmbreeTracer::status() const
{
    if (_imp->stopped) {
        return Outcome { Status::Stopped, "EmbreeTracer: the update was stopped" };
    }

    return Outcome();
}

NATRON_NAMESPACE_EXIT
