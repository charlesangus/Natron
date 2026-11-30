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

#include "MaterialBakeMaps.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <thread>

#include <QThreadPool>

#include "Engine/AppManager.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/Utility/EmbreeTracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace MaterialBakeMaps {
namespace {
    bool
    fail(std::string* error,
         const std::string& message)
    {
        if (error) {
            *error = message;
        }

        return false;
    }

    bool
    isCancelled(const std::function<bool()>& cancelled)
    {
        return cancelled && cancelled();
    }

    int
    threadCount()
    {
        return appPTR ? appPTR->getNCPUsAvailableForEffect() : QThreadPool::globalInstance()->maxThreadCount();
    }

    float
    radicalInverse(std::uint32_t bits)
    {
        bits = (bits << 16u) | (bits >> 16u);
        bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
        bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
        bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
        bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);

        return (float)bits * 2.3283064365386963e-10f;
    }

    std::uint32_t
    hash(std::uint32_t x)
    {
        x ^= x >> 16u;
        x *= 0x7feb352du;
        x ^= x >> 15u;
        x *= 0x846ca68bu;
        x ^= x >> 16u;

        return x;
    }

    float
    fraction(float x)
    {
        return x - std::floor(x);
    }

    PXR_NS::GfVec3f
    normalized(const PXR_NS::GfVec3f& v,
               const PXR_NS::GfVec3f& fallback)
    {
        const float length = v.GetLength();

        return ((length > 1e-12f) && std::isfinite(length)) ? v / length : fallback;
    }

    PXR_NS::GfVec3f
    perpendicular(const PXR_NS::GfVec3f& n)
    {
        const PXR_NS::GfVec3f axis = (std::abs(n[0]) < 0.9f) ? PXR_NS::GfVec3f(1.f, 0.f, 0.f) : PXR_NS::GfVec3f(0.f, 1.f, 0.f);

        return normalized(PXR_NS::GfCross(axis, n), PXR_NS::GfVec3f(1.f, 0.f, 0.f));
    }

    /**
     * The world normal a renderer shades with where the material's normal input is mapped: the
     * input taken in the frame of the triangle's dP/du and dP/dv about the shading normal g, with
     * fallback standing in for a tangent where the layout gives none.
     **/
    PXR_NS::GfVec3f
    decodeNormal(const PXR_NS::GfVec3f& mapped,
                 const PXR_NS::GfVec3f& g,
                 const PXR_NS::GfVec3f& dpdu,
                 const PXR_NS::GfVec3f& dpdv,
                 const PXR_NS::GfVec3f& fallback)
    {
        PXR_NS::GfVec3f t = dpdu - g * PXR_NS::GfDot(g, dpdu);
        PXR_NS::GfVec3f b = dpdv;

        if (t.GetLength() < 1e-12f) {
            t = fallback - g * PXR_NS::GfDot(g, fallback);
            if (t.GetLength() < 1e-12f) {
                return g;
            }
            b = PXR_NS::GfCross(g, t);
        }
        t.Normalize();
        PXR_NS::GfVec3f bitangent = PXR_NS::GfCross(g, t);
        if (PXR_NS::GfDot(bitangent, b) < 0.f) {
            bitangent = -bitangent;
        }

        return normalized(t * mapped[0] + bitangent * mapped[1] + g * mapped[2], g);
    }

    // n's coordinates in the frame of tangent, bitangent and normal, which need not be orthogonal.
    PXR_NS::GfVec3f
    inFrame(const PXR_NS::GfVec3f& n,
            const PXR_NS::GfVec3f& tangent,
            const PXR_NS::GfVec3f& bitangent,
            const PXR_NS::GfVec3f& normal)
    {
        const PXR_NS::GfMatrix3d frame(tangent[0], tangent[1], tangent[2],
                                       bitangent[0], bitangent[1], bitangent[2],
                                       normal[0], normal[1], normal[2]);
        double det = 0.;
        const PXR_NS::GfMatrix3d inverse = frame.GetInverse(&det, 1e-12);

        if (std::abs(det) <= 1e-12) {
            return PXR_NS::GfVec3f(PXR_NS::GfDot(n, tangent), PXR_NS::GfDot(n, bitangent), PXR_NS::GfDot(n, normal));
        }

        return PXR_NS::GfVec3f(PXR_NS::GfVec3d(n) * inverse);
    }
} // anonymous namespace

struct OcclusionScene::Implementation {
    UtilityScene scene;
    EmbreeTracer tracer;
    std::map<PXR_NS::SdfPath, std::uint32_t> instances;
    std::size_t instanceCount = 0;
    // How far along its face normal a ray starts, so it does not hit the face it leaves.
    float offset = 1e-6f;
};

OcclusionScene::OcclusionScene()
    : _imp(new Implementation())
{
}

OcclusionScene::~OcclusionScene()
{
}

bool
OcclusionScene::build(const PXR_NS::UsdStageRefPtr& stage,
                      const std::vector<PXR_NS::SdfPath>& meshes,
                      PXR_NS::UsdTimeCode time,
                      MaterialBake::OcclusionScopeEnum scope,
                      const std::function<bool()>& cancelled,
                      std::string* error)
{
    std::vector<PXR_NS::SdfPath> paths;
    if (scope != MaterialBake::eOcclusionScopeSelf) {
        paths = SceneRaster::drawnMeshes(stage, std::vector<PXR_NS::SdfPath>(), time);
    }
    for (const PXR_NS::SdfPath& mesh : meshes) {
        if (std::find(paths.begin(), paths.end(), mesh) == paths.end()) {
            paths.push_back(mesh);
        }
    }
    std::vector<SceneRaster::TriangulatedMesh> triangulated;
    if (!SceneRaster::triangulateMeshes(stage, paths, PXR_NS::TfToken(), time, &triangulated, error)) {
        return false;
    }
    if (isCancelled(cancelled)) {
        error->clear();

        return false;
    }

    Implementation& imp = *_imp;
    std::map<UtilityScene::GeometryId, PXR_NS::SdfPath> geometries;
    PXR_NS::GfRange3d bounds;
    for (std::size_t m = 0; m < triangulated.size(); ++m) {
        const SceneRaster::TriangulatedMesh& mesh = triangulated[m];
        if (mesh.triangles.empty()) {
            continue;
        }
        PXR_NS::VtVec3fArray points(mesh.worldPoints.begin(), mesh.worldPoints.end());
        PXR_NS::VtVec3iArray triangles(mesh.triangles.begin(), mesh.triangles.end());
        for (const PXR_NS::GfVec3f& p : mesh.worldPoints) {
            bounds.UnionWith(PXR_NS::GfVec3d(p));
        }
        const UtilityScene::GeometryId id = imp.scene.addGeometry(mesh.path, (int)m + 1);
        imp.scene.setTopology(id, points, triangles);
        imp.scene.setInstances(id, std::vector<PXR_NS::GfMatrix4d>(1, PXR_NS::GfMatrix4d(1.)));
        geometries[id] = mesh.path;
    }
    if (!bounds.IsEmpty()) {
        imp.offset = std::max(1e-6f, (float)(bounds.GetSize().GetLength() * 1e-4));
    }

    const UtilityScene::Snapshot snapshot = imp.scene.snapshot();
    imp.instanceCount = snapshot.instances.size();
    for (std::size_t i = 0; i < snapshot.instances.size(); ++i) {
        const auto found = geometries.find(snapshot.instances[i].geometry);
        if (found != geometries.end()) {
            imp.instances[found->second] = (std::uint32_t)i;
        }
    }

    // The build polls a flag, not a callback, so a watcher carries cancelled() over to it.
    std::atomic<bool> stop(false);
    std::atomic<bool> done(false);
    std::thread watcher([&]() {
        while (!done) {
            if (isCancelled(cancelled)) {
                stop = true;

                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
    const bool built = imp.tracer.update(snapshot, threadCount(), &stop);
    done = true;
    watcher.join();
    if (!built) {
        if (stop || isCancelled(cancelled)) {
            error->clear();

            return false;
        }

        return fail(error, "The scene could not be readied to trace ambient occlusion: " + imp.tracer.status().message);
    }

    return true;
} // OcclusionScene::build

bool
bakeMeshMaps(const MeshMapsArgs& args,
             std::vector<float>* occlusion,
             std::vector<float>* normal,
             std::vector<std::uint8_t>* covered,
             std::string* error)
{
    const int size = args.size;
    const std::size_t count = (std::size_t)std::max(size, 0) * (std::size_t)std::max(size, 0);
    const bool wantOcclusion = (args.occlusion != nullptr);

    if (wantOcclusion && (!occlusion || (occlusion->size() != count * 4))) {
        return fail(error, "The ambient occlusion bake was given a plane of the wrong size.");
    }
    if (normal && (normal->size() != count * 4)) {
        return fail(error, "The normal map bake was given a plane of the wrong size.");
    }
    if (covered->size() != count) {
        return fail(error, "The bake was given a coverage mask of the wrong size.");
    }
    if (wantOcclusion && ((args.occlusionSamples <= 0) || !(args.occlusionDistance > 0.))) {
        return fail(error, "Ambient occlusion needs at least one sample and a distance above zero.");
    }
    if (isCancelled(args.cancelled)) {
        error->clear();

        return false;
    }

    SceneRaster::BakeArgs bake;
    bake.primPath = args.mesh;
    bake.stName = args.stName;
    bake.time = args.time;
    bake.width = size;
    bake.height = size;
    bake.udimTile = args.udimTile;
    bake.shadingFrame = (normal != nullptr);
    bake.cancelled = args.cancelled;
    SceneRaster::BakeBuffers buffers;
    if (!SceneRaster::bakeUV(args.stage, bake, &buffers, error)) {
        if (isCancelled(args.cancelled)) {
            error->clear();
        }

        return false;
    }
    if ((buffers.coverage.size() != count) || (buffers.worldPosition.size() != count) || (buffers.worldNormal.size() != count)) {
        return fail(error, args.mesh.GetString() + " was baked at the wrong size.");
    }
    if (normal && ((buffers.worldShadingNormal.size() != count) || (buffers.worldTangent.size() != count))) {
        return fail(error, args.mesh.GetString() + " was baked without its shading frame.");
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (buffers.coverage[i]) {
            (*covered)[i] = 1;
        }
    }

    if (normal) {
        PXR_NS::UsdGeomXformCache xformCache(args.time);
        const PXR_NS::UsdPrim prim = args.stage->GetPrimAtPath(args.mesh);
        const PXR_NS::GfMatrix4d toObject = xformCache.GetLocalToWorldTransform(prim).GetTranspose();
        parallelForOnGlobalPool(size, threadCount(), [&](int y) {
            for (int x = 0; x < size; ++x) {
                const std::size_t i = (std::size_t)x + (std::size_t)y * (std::size_t)size;
                if (!buffers.coverage[i]) {
                    continue;
                }
                float* out = normal->data() + i * 4;
                const PXR_NS::GfVec3f g = buffers.worldShadingNormal[i];
                const PXR_NS::GfVec4f t4 = buffers.worldTangent[i];
                const PXR_NS::GfVec3f tangent(t4[0], t4[1], t4[2]);
                const PXR_NS::GfVec3f world = decodeNormal(PXR_NS::GfVec3f(out[0], out[1], out[2]), g, buffers.worldDpDu[i], buffers.worldDpDv[i], tangent);
                PXR_NS::GfVec3f value;
                switch (args.normalSpace) {
                case MaterialBake::eNormalSpaceObject:
                    value = normalized(PXR_NS::GfVec3f(toObject.TransformDir(PXR_NS::GfVec3d(world))), world);
                    break;
                case MaterialBake::eNormalSpaceWorld:
                    value = world;
                    break;
                case MaterialBake::eNormalSpaceTangent:
                default: {
                    const PXR_NS::GfVec3f bitangent = PXR_NS::GfCross(g, tangent) * t4[3];
                    value = normalized(inFrame(world, tangent, bitangent, g), PXR_NS::GfVec3f(0.f, 0.f, 1.f)) * 0.5f + PXR_NS::GfVec3f(0.5f);
                    break;
                }
                }
                out[0] = value[0];
                out[1] = value[1];
                out[2] = value[2];
                out[3] = 1.f;
            }
        });
        if (isCancelled(args.cancelled)) {
            error->clear();

            return false;
        }
    }

    if (!wantOcclusion) {
        return true;
    }

    const OcclusionScene::Implementation& scene = args.occlusion->implementation();
    const auto self = scene.instances.find(args.mesh);
    const bool selfOnly = (args.occlusionScope == MaterialBake::eOcclusionScopeSelf);
    std::vector<std::uint32_t> casterMasks;
    if (selfOnly) {
        casterMasks.assign(std::max<std::size_t>(scene.instanceCount, 1), 0u);
        if (self != scene.instances.end()) {
            casterMasks[self->second] = 1u;
        }
    }
    const int samples = args.occlusionSamples;
    const float distance = (float)args.occlusionDistance;
    const float offset = scene.offset;
    std::atomic<bool> stopped(false);
    parallelForOnGlobalPool(size, threadCount(), [&](int y) {
        if (stopped || isCancelled(args.cancelled)) {
            stopped = true;

            return;
        }
        std::vector<int> texels;
        for (int x = 0; x < size; ++x) {
            const std::size_t i = (std::size_t)x + (std::size_t)y * (std::size_t)size;
            if (buffers.coverage[i]) {
                texels.push_back(x);
            }
        }
        if (texels.empty()) {
            return;
        }
        const std::size_t rays = texels.size() * (std::size_t)samples;
        std::vector<float> ox(rays), oy(rays), oz(rays), dx(rays), dy(rays), dz(rays);
        std::vector<float> tMin(rays, 0.f), tMax(rays, distance);
        std::vector<std::uint8_t> blocked(rays, 0);
        std::vector<std::uint8_t> open(texels.size(), 0);
        for (std::size_t k = 0; k < texels.size(); ++k) {
            const std::size_t i = (std::size_t)texels[k] + (std::size_t)y * (std::size_t)size;
            const PXR_NS::GfVec3f n = buffers.worldNormal[i];
            if (n.GetLength() < 0.5f) {
                open[k] = 1;
            }
            const PXR_NS::GfVec3f nUnit = normalized(n, PXR_NS::GfVec3f(0.f, 0.f, 1.f));
            const PXR_NS::GfVec3f t = perpendicular(nUnit);
            const PXR_NS::GfVec3f b = PXR_NS::GfCross(nUnit, t);
            const PXR_NS::GfVec3f origin = buffers.worldPosition[i] + nUnit * offset;
            const std::uint32_t seed = hash((std::uint32_t)i ^ hash((std::uint32_t)args.udimTile));
            const float shift1 = radicalInverse(seed);
            const float shift2 = (float)(hash(seed) >> 8) * (1.f / 16777216.f);
            for (int s = 0; s < samples; ++s) {
                const float u1 = fraction(((float)s + 0.5f) / (float)samples + shift1);
                const float u2 = fraction(radicalInverse((std::uint32_t)s) + shift2);
                const float r = std::sqrt(u1);
                const float phi = 2.f * (float)M_PI * u2;
                const PXR_NS::GfVec3f d = t * (r * std::cos(phi)) + b * (r * std::sin(phi)) + nUnit * std::sqrt(std::max(0.f, 1.f - u1));
                const std::size_t ray = k * (std::size_t)samples + (std::size_t)s;
                ox[ray] = origin[0];
                oy[ray] = origin[1];
                oz[ray] = origin[2];
                dx[ray] = d[0];
                dy[ray] = d[1];
                dz[ray] = d[2];
            }
        }
        Tracer::RayBatch batch;
        batch.originX = ox.data();
        batch.originY = oy.data();
        batch.originZ = oz.data();
        batch.directionX = dx.data();
        batch.directionY = dy.data();
        batch.directionZ = dz.data();
        batch.tMin = tMin.data();
        batch.tMax = tMax.data();
        batch.count = rays;
        if (selfOnly) {
            const std::vector<std::uint32_t> rayLights(rays, 0u);
            OcclusionFilter filter;
            filter.rayLights = rayLights.data();
            filter.casterMasks = casterMasks.data();
            filter.stride = 1;
            filter.casterCount = scene.instanceCount;
            scene.tracer.occluded(batch, blocked.data(), &filter);
        } else {
            scene.tracer.occluded(batch, blocked.data());
        }
        for (std::size_t k = 0; k < texels.size(); ++k) {
            int hits = 0;
            if (!open[k]) {
                for (int s = 0; s < samples; ++s) {
                    hits += blocked[k * (std::size_t)samples + (std::size_t)s] ? 1 : 0;
                }
            }
            const float value = 1.f - (float)hits / (float)samples;
            float* out = occlusion->data() + ((std::size_t)texels[k] + (std::size_t)y * (std::size_t)size) * 4;
            out[0] = value;
            out[1] = value;
            out[2] = value;
            out[3] = 1.f;
        }
    });
    if (stopped || isCancelled(args.cancelled)) {
        error->clear();

        return false;
    }

    return true;
} // bakeMeshMaps
} // namespace MaterialBakeMaps

NATRON_NAMESPACE_EXIT
