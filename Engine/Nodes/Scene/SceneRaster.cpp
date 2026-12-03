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

#include "SceneRaster.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <limits>
#include <set>

#include <QThreadPool>

#ifdef emit
#define NATRON_SCENERASTER_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/meshTopology.h>
#include <pxr/imaging/hd/meshUtil.h>
#include <pxr/imaging/hd/types.h>
#ifdef NATRON_SCENERASTER_RESTORE_EMIT
#undef NATRON_SCENERASTER_RESTORE_EMIT
#define emit
#endif

#include "Engine/AppManager.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/RectI.h"

#include "mikktspace.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace SceneRaster {
std::int32_t
udimTileOf(float u,
           float v)
{
    const float tu = std::floor(u);
    const float tv = std::floor(v);

    if (!(tu >= 0.f) || !(tu < 10.f) || !(tv >= 0.f) || !(tv < 1000.f)) {
        return 0;
    }

    return 1001 + (std::int32_t)tu + 10 * (std::int32_t)tv;
}

namespace {
    // A triangle in raster space, x and y in pixels, with what its pixels interpolate.
    struct RasterTriangle {
        double x[3];
        double y[3];
        // 1 / clip w at each corner, for perspective-correct weights; 1 in texture space.
        float invW[3];
        GfVec3f world[3];
        float depth[3];
        GfVec3f normal;
        GfVec2f st[3];
        bool hasSt = false;
        std::int32_t prim;
        int firstRow;
        int lastRow;
    };

    int
    maxRasterThreads()
    {
        return appPTR ? appPTR->getNCPUsAvailableForEffect() : QThreadPool::globalInstance()->maxThreadCount();
    }

    // The pixel rows whose centres the triangle's vertical extent spans; false when there are none.
    bool
    setRows(RasterTriangle* tri,
            int height)
    {
        const double minY = std::min({ tri->y[0], tri->y[1], tri->y[2] });
        const double maxY = std::max({ tri->y[0], tri->y[1], tri->y[2] });

        if (!std::isfinite(minY) || !std::isfinite(maxY)) {
            return false;
        }
        tri->firstRow = (int)std::max(0., std::ceil(minY - 0.5));
        tri->lastRow = (int)std::min((double)height - 1., std::floor(maxY - 0.5));

        return tri->firstRow <= tri->lastRow;
    }

    /**
     * Calls emit(x, y, weights) for every pixel of [firstX, lastX] x [firstY, lastY] whose centre
     * lies inside the triangle, row after row, with the pixel's perspective-correct weights of the
     * triangle's three corners. An edge two triangles share is drawn once: of the two, only the
     * triangle it runs upward (or leftward, when horizontal) in, once wound counter-clockwise, owns
     * the centres on it.
     **/
    template <typename Emit>
    void
    drawTriangle(const double* tx,
                 const double* ty,
                 const float* invW,
                 int firstX,
                 int lastX,
                 int firstY,
                 int lastY,
                 const Emit& emit)
    {
        const double area = (tx[1] - tx[0]) * (ty[2] - ty[0]) - (ty[1] - ty[0]) * (tx[2] - tx[0]);
        if ((area == 0.) || !std::isfinite(area)) {
            return;
        }
        const double sign = (area > 0.) ? 1. : -1.;
        // Edge i runs between the corners other than i, from corner i + 1 to corner i + 2.
        bool owns[3];
        for (int i = 0; i < 3; ++i) {
            const int a = (i + 1) % 3;
            const int b = (i + 2) % 3;
            const double dx = sign * (tx[b] - tx[a]);
            const double dy = sign * (ty[b] - ty[a]);
            owns[i] = (dy > 0.) || ((dy == 0.) && (dx < 0.));
        }
        for (int y = firstY; y <= lastY; ++y) {
            const double py = y + 0.5;
            for (int x = firstX; x <= lastX; ++x) {
                const double px = x + 0.5;
                double e[3];
                bool inside = true;
                for (int i = 0; (i < 3) && inside; ++i) {
                    const int a = (i + 1) % 3;
                    const int b = (i + 2) % 3;
                    e[i] = sign * ((tx[b] - tx[a]) * (py - ty[a]) - (ty[b] - ty[a]) * (px - tx[a]));
                    inside = (e[i] > 0.) || ((e[i] == 0.) && owns[i]);
                }
                if (!inside) {
                    continue;
                }
                double w[3];
                double sum = 0.;
                for (int i = 0; i < 3; ++i) {
                    w[i] = e[i] * invW[i];
                    sum += w[i];
                }
                if (sum <= 0.) {
                    continue;
                }
                const float weights[3] = { (float)(w[0] / sum), (float)(w[1] / sum), (float)(w[2] / sum) };
                emit(x, y, weights);
            }
        }
    }

    /**
     * Calls shade(tri, index, weights) for every pixel whose centre lies inside each triangle, by
     * drawTriangle()'s rule. Within a row triangles are shaded in order; rows run in parallel, a
     * chunk of them per task. False when cancelled returned true, polled per triangle, which
     * leaves the buffers partly shaded.
     **/
    template <typename Shade>
    bool
    rasterize(int width,
              int height,
              const std::vector<RasterTriangle>& tris,
              const std::function<bool()>& cancelled,
              const Shade& shade)
    {
        if ((width <= 0) || (height <= 0) || tris.empty()) {
            return !(cancelled && cancelled());
        }
        // NativeEffectBase::makeDeepScanlineChunks()' partition: more chunks than threads, so that a
        // dense patch of the image does not leave most threads waiting on one chunk.
        const int maxChunks = std::max(1, QThreadPool::globalInstance()->maxThreadCount()) * 4;
        const int rowsPerChunk = (height + std::min(height, maxChunks) - 1) / std::min(height, maxChunks);
        std::vector<RectI> chunks;
        for (int y = 0; y < height; y += rowsPerChunk) {
            chunks.push_back(RectI(0, y, width, std::min(y + rowsPerChunk, height)));
        }
        std::vector<std::vector<std::size_t>> bins(chunks.size());
        for (std::size_t t = 0; t < tris.size(); ++t) {
            const int last = std::min((int)chunks.size() - 1, tris[t].lastRow / rowsPerChunk);
            for (int c = tris[t].firstRow / rowsPerChunk; c <= last; ++c) {
                bins[c].push_back(t);
            }
        }

        std::atomic<bool> stop(false);
        parallelForOnGlobalPool((int)chunks.size(), maxRasterThreads(), [&](int c) {
            const RectI& chunk = chunks[c];

            for (std::size_t t : bins[c]) {
                if (stop.load(std::memory_order_relaxed)) {
                    return;
                }
                if (cancelled && cancelled()) {
                    stop = true;

                    return;
                }
                const RasterTriangle& tri = tris[t];
                const double minX = std::min({ tri.x[0], tri.x[1], tri.x[2] });
                const double maxX = std::max({ tri.x[0], tri.x[1], tri.x[2] });
                const int firstX = (int)std::max(0., std::ceil(minX - 0.5));
                const int lastX = (int)std::min((double)width - 1., std::floor(maxX - 0.5));
                const int firstY = std::max(chunk.y1, tri.firstRow);
                const int lastY = std::min(chunk.y2 - 1, tri.lastRow);
                drawTriangle(tri.x, tri.y, tri.invW, firstX, lastX, firstY, lastY, [&](int x, int y, const float weights[3]) {
                    shade(tri, (std::size_t)x + (std::size_t)y * (std::size_t)width, weights);
                });
            }
        });

        return !stop.load() && !(cancelled && cancelled());
    }

    // A mesh's triangulation and world-space points at one time.
    struct MeshData {
        HdMeshTopology topology;
        VtVec3iArray triangles;
        VtIntArray primitiveParams;
        std::vector<GfVec3f> worldPoints;
        GfMatrix4d toWorld = GfMatrix4d(1.);
        // Whether the world transform mirrors, which turns the winding's normal inward.
        bool mirrored = false;
    };

    void
    readMesh(const UsdGeomMesh& mesh,
             UsdTimeCode time,
             UsdGeomXformCache* xformCache,
             MeshData* data)
    {
        VtIntArray counts;
        VtIntArray indices;
        VtIntArray holes;
        TfToken orientation = UsdGeomTokens->rightHanded;
        TfToken scheme = UsdGeomTokens->catmullClark;
        VtVec3fArray points;

        mesh.GetFaceVertexCountsAttr().Get(&counts, time);
        mesh.GetFaceVertexIndicesAttr().Get(&indices, time);
        mesh.GetHoleIndicesAttr().Get(&holes, time);
        mesh.GetOrientationAttr().Get(&orientation, time);
        mesh.GetSubdivisionSchemeAttr().Get(&scheme, time);
        mesh.GetPointsAttr().Get(&points, time);

        data->topology = HdMeshTopology(scheme, orientation, counts, indices, holes);
        HdMeshUtil util(&data->topology, mesh.GetPath());
        util.ComputeTriangleIndices(&data->triangles, &data->primitiveParams);

        const GfMatrix4d toWorld = xformCache->GetLocalToWorldTransform(mesh.GetPrim());
        data->toWorld = toWorld;
        data->mirrored = toWorld.GetDeterminant3() < 0.;
        data->worldPoints.resize(points.size());
        for (std::size_t i = 0; i < points.size(); ++i) {
            data->worldPoints[i] = GfVec3f(toWorld.Transform(GfVec3d(points[i])));
        }
    }

    bool
    validTriangle(const GfVec3i& tri,
                  std::size_t numPoints)
    {
        for (int i = 0; i < 3; ++i) {
            if ((tri[i] < 0) || ((std::size_t)tri[i] >= numPoints)) {
                return false;
            }
        }

        return true;
    }

    // A corner of a triangle being clipped in clip space.
    struct ClipVertex {
        GfVec4d clip;
        GfVec3d world;
        double depth;
        GfVec2d st;
    };

    ClipVertex
    lerp(const ClipVertex& a,
         const ClipVertex& b,
         double t)
    {
        ClipVertex v;

        v.clip = a.clip + (b.clip - a.clip) * t;
        v.world = a.world + (b.world - a.world) * t;
        v.depth = a.depth + (b.depth - a.depth) * t;
        v.st = a.st + (b.st - a.st) * t;

        return v;
    }

    // Keeps the part of polygon where distance(v) >= 0 (Sutherland-Hodgman).
    template <typename Distance>
    void
    clipPolygon(std::vector<ClipVertex>* polygon,
                const Distance& distance)
    {
        std::vector<ClipVertex> out;
        const std::size_t n = polygon->size();

        for (std::size_t i = 0; i < n; ++i) {
            const ClipVertex& a = (*polygon)[i];
            const ClipVertex& b = (*polygon)[(i + 1) % n];
            const double da = distance(a.clip);
            const double db = distance(b.clip);
            if (da >= 0.) {
                out.push_back(a);
            }
            if ((da >= 0.) != (db >= 0.)) {
                out.push_back(lerp(a, b, da / (da - db)));
            }
        }
        polygon->swap(out);
    }

    // Appends the visible part of a world-space triangle, clipped to the near and far planes.
    void
    addCameraTriangle(const GfVec3f world[3],
                      const GfMatrix4d& view,
                      const GfMatrix4d& viewProjection,
                      int width,
                      int height,
                      std::int32_t prim,
                      const GfVec2f* st,
                      std::vector<RasterTriangle>* tris)
    {
        std::vector<ClipVertex> polygon(3);

        for (int i = 0; i < 3; ++i) {
            const GfVec4d p(world[i][0], world[i][1], world[i][2], 1.);
            polygon[i].clip = p * viewProjection;
            polygon[i].world = GfVec3d(world[i]);
            polygon[i].depth = -(p * view)[2];
            polygon[i].st = st ? GfVec2d(st[i]) : GfVec2d(0.);
        }
        clipPolygon(&polygon, [](const GfVec4d& c) { return c[3] + c[2]; });
        clipPolygon(&polygon, [](const GfVec4d& c) { return c[3] - c[2]; });

        for (std::size_t i = 1; i + 1 < polygon.size(); ++i) {
            const ClipVertex* corners[3] = { &polygon[0], &polygon[i], &polygon[i + 1] };
            RasterTriangle tri;
            bool valid = true;
            for (int k = 0; k < 3; ++k) {
                const GfVec4d& c = corners[k]->clip;
                if (c[3] <= 0.) {
                    valid = false;
                    break;
                }
                tri.x[k] = (c[0] / c[3] * 0.5 + 0.5) * width;
                tri.y[k] = (c[1] / c[3] * 0.5 + 0.5) * height;
                tri.invW[k] = (float)(1. / c[3]);
                tri.world[k] = GfVec3f(corners[k]->world);
                tri.depth[k] = (float)corners[k]->depth;
                tri.st[k] = GfVec2f(corners[k]->st);
            }
            if (!valid || !setRows(&tri, height)) {
                continue;
            }
            if ((std::max({ tri.x[0], tri.x[1], tri.x[2] }) < 0.5) || (std::min({ tri.x[0], tri.x[1], tri.x[2] }) > width - 0.5)) {
                continue;
            }
            tri.hasSt = (st != nullptr);
            tri.prim = prim;
            tris->push_back(tri);
        }
    }

    bool
    isDrawn(const UsdGeomImageable& imageable,
            UsdTimeCode time)
    {
        return (imageable.ComputeVisibility(time) != UsdGeomTokens->invisible) && (imageable.ComputePurpose() != UsdGeomTokens->guide);
    }

    // The primvar's values as 2D floats, flattened through its indices; false when it is not 2D.
    bool
    readTexCoords(const UsdGeomPrimvar& primvar,
                  UsdTimeCode time,
                  VtVec2fArray* values)
    {
        VtValue value;

        if (!primvar.ComputeFlattened(&value, time)) {
            return false;
        }
        if (value.IsHolding<VtVec2fArray>()) {
            *values = value.UncheckedGet<VtVec2fArray>();

            return true;
        }
        if (value.IsHolding<VtVec2dArray>()) {
            const VtVec2dArray& d = value.UncheckedGet<VtVec2dArray>();
            values->resize(d.size());
            for (std::size_t i = 0; i < d.size(); ++i) {
                (*values)[i] = GfVec2f(d[i]);
            }

            return true;
        }
        if (value.IsHolding<VtVec2hArray>()) {
            const VtVec2hArray& h = value.UncheckedGet<VtVec2hArray>();
            values->resize(h.size());
            for (std::size_t i = 0; i < h.size(); ++i) {
                (*values)[i] = GfVec2f(h[i]);
            }

            return true;
        }

        return false;
    }
    // The mesh's texture coordinates at the three corners of each of its triangles, flattened
    // through the primvar's indices and interpolation (vertex, varying, faceVarying or uniform).
    // (*valid)[t] is 0 for a triangle whose corners the primvar does not cover. False, with *error
    // naming the problem, when the primvar is missing, not 2D, or has one value for the whole mesh.
    bool
    readTriangleTexCoords(const UsdGeomMesh& mesh,
                          const TfToken& stName,
                          UsdTimeCode time,
                          MeshData* data,
                          std::vector<GfVec2f>* corners,
                          std::vector<std::uint8_t>* valid,
                          std::string* error)
    {
        const std::string primName = mesh.GetPath().GetString();
        const UsdGeomPrimvar primvar = UsdGeomPrimvarsAPI(mesh.GetPrim()).GetPrimvar(stName);
        const std::string primvarName = stName.GetString();
        VtVec2fArray st;

        if (!primvar || !primvar.HasValue()) {
            *error = primName + " has no " + primvarName + " primvar.";

            return false;
        }
        if (!readTexCoords(primvar, time, &st)) {
            *error = "The " + primvarName + " primvar of " + primName + " is not a 2D texture coordinate.";

            return false;
        }
        const TfToken interpolation = primvar.GetInterpolation();
        if ((interpolation == UsdGeomTokens->constant) || (primvar.GetElementSize() != 1)) {
            *error = "The " + primvarName + " primvar of " + primName + " has one value for the whole mesh, which maps no area.";

            return false;
        }

        VtVec2fArray faceVaryingSt;
        if (interpolation == UsdGeomTokens->faceVarying) {
            HdMeshUtil util(&data->topology, mesh.GetPath());
            VtValue triangulated;
            const HdMeshComputationResult result = util.ComputeTriangulatedFaceVaryingPrimvar(st.cdata(), (int)st.size(), HdTypeFloatVec2, &triangulated);
            if (result == HdMeshComputationResult::Success) {
                faceVaryingSt = triangulated.Get<VtVec2fArray>();
            } else if (result == HdMeshComputationResult::Unchanged) {
                faceVaryingSt = st;
            }
            if (faceVaryingSt.size() != data->triangles.size() * 3) {
                *error = "The faceVarying " + primvarName + " primvar of " + primName + " does not match its faces.";

                return false;
            }
        }

        corners->assign(data->triangles.size() * 3, GfVec2f(0.f));
        valid->assign(data->triangles.size(), 0);
        for (std::size_t t = 0; t < data->triangles.size(); ++t) {
            const GfVec3i& tri = data->triangles[t];
            bool ok = validTriangle(tri, data->worldPoints.size());
            for (int k = 0; (k < 3) && ok; ++k) {
                if (interpolation == UsdGeomTokens->faceVarying) {
                    (*corners)[t * 3 + k] = faceVaryingSt[t * 3 + k];
                    continue;
                }
                const std::size_t index = (interpolation == UsdGeomTokens->uniform)
                    ? (std::size_t)HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(data->primitiveParams[t])
                    : (std::size_t)tri[k];
                ok = index < st.size();
                if (ok) {
                    (*corners)[t * 3 + k] = st[index];
                }
            }
            (*valid)[t] = ok ? 1 : 0;
        }

        return true;
    }

    /**
     * Fills *out from the mesh, keeping its MeshData in *data for further primvar reads; (*sources)[t]
     * is the HdMeshUtil triangle out->triangles[t] comes from. With stName empty no st is read;
     * otherwise readTriangleTexCoords' errors, unless stOptional, when a mesh whose st cannot be
     * read is filled with no st instead.
     **/
    bool
    triangulate(const UsdGeomMesh& mesh,
                const TfToken& stName,
                UsdTimeCode time,
                UsdGeomXformCache* xformCache,
                MeshData* data,
                TriangulatedMesh* out,
                std::vector<std::size_t>* sources,
                std::string* error,
                bool stOptional = false)
    {
        readMesh(mesh, time, xformCache, data);

        std::vector<GfVec2f> stCorners;
        std::vector<std::uint8_t> covered;
        bool wantSt = !stName.IsEmpty();
        if (wantSt) {
            std::string stError;
            if (!readTriangleTexCoords(mesh, stName, time, data, &stCorners, &covered, &stError)) {
                if (!stOptional) {
                    *error = stError;

                    return false;
                }
                wantSt = false;
            }
        }

        out->path = mesh.GetPath();
        out->worldPoints = data->worldPoints;
        out->triangles.clear();
        out->faceIndices.clear();
        out->normals.clear();
        out->st.clear();
        out->hasSt.clear();
        sources->clear();
        out->triangles.reserve(data->triangles.size());
        for (std::size_t t = 0; t < data->triangles.size(); ++t) {
            const GfVec3i& corners = data->triangles[t];
            if (!validTriangle(corners, data->worldPoints.size())) {
                continue;
            }
            const GfVec3f world[3] = { data->worldPoints[corners[0]], data->worldPoints[corners[1]], data->worldPoints[corners[2]] };
            const GfVec3f normal = GfCross(world[1] - world[0], world[2] - world[0]);
            const float length = normal.GetLength();
            out->triangles.push_back(corners);
            out->faceIndices.push_back(HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(data->primitiveParams[t]));
            out->normals.push_back((length > 0.f) ? normal / (data->mirrored ? -length : length) : GfVec3f(0.f));
            if (wantSt) {
                for (int k = 0; k < 3; ++k) {
                    out->st.push_back(stCorners[t * 3 + k]);
                }
                out->hasSt.push_back(covered[t]);
            }
            sources->push_back(t);
        }

        return true;
    }

    // The mesh's authored normals, primvars:normals before the normals attribute, in world space at
    // the three corners of each of its triangles; (*valid)[t] is 0 for a triangle they do not cover.
    // False when the mesh authors none.
    bool
    readCornerNormals(const UsdGeomMesh& mesh,
                      UsdTimeCode time,
                      const MeshData& data,
                      std::vector<GfVec3f>* corners,
                      std::vector<std::uint8_t>* valid)
    {
        VtVec3fArray normals;
        TfToken interpolation;
        const UsdGeomPrimvar primvar = UsdGeomPrimvarsAPI(mesh.GetPrim()).GetPrimvar(UsdGeomTokens->normals);
        VtValue value;

        if (primvar && primvar.HasValue() && primvar.ComputeFlattened(&value, time) && value.IsHolding<VtVec3fArray>()) {
            normals = value.UncheckedGet<VtVec3fArray>();
            interpolation = primvar.GetInterpolation();
        } else {
            mesh.GetNormalsAttr().Get(&normals, time);
            interpolation = mesh.GetNormalsInterpolation();
        }
        if (normals.empty()) {
            return false;
        }

        VtVec3fArray faceVarying;
        if (interpolation == UsdGeomTokens->faceVarying) {
            HdMeshUtil util(&data.topology, mesh.GetPath());
            VtValue triangulated;
            const HdMeshComputationResult result = util.ComputeTriangulatedFaceVaryingPrimvar(normals.cdata(), (int)normals.size(), HdTypeFloatVec3, &triangulated);
            if (result == HdMeshComputationResult::Success) {
                faceVarying = triangulated.Get<VtVec3fArray>();
            } else if (result == HdMeshComputationResult::Unchanged) {
                faceVarying = normals;
            }
            if (faceVarying.size() != data.triangles.size() * 3) {
                return false;
            }
        }

        const GfMatrix4d toWorld = data.toWorld.GetInverse().GetTranspose();
        corners->assign(data.triangles.size() * 3, GfVec3f(0.f));
        valid->assign(data.triangles.size(), 0);
        for (std::size_t t = 0; t < data.triangles.size(); ++t) {
            const GfVec3i& tri = data.triangles[t];
            bool ok = true;
            for (int k = 0; (k < 3) && ok; ++k) {
                std::size_t index = 0;
                if (interpolation == UsdGeomTokens->faceVarying) {
                    index = t * 3 + k;
                } else if (interpolation == UsdGeomTokens->constant) {
                    index = 0;
                } else if (interpolation == UsdGeomTokens->uniform) {
                    index = (std::size_t)HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(data.primitiveParams[t]);
                } else {
                    ok = tri[k] >= 0;
                    index = (std::size_t)tri[k];
                }
                const VtVec3fArray& source = (interpolation == UsdGeomTokens->faceVarying) ? faceVarying : normals;
                ok = ok && (index < source.size());
                if (!ok) {
                    break;
                }
                const GfVec3f world(toWorld.TransformDir(GfVec3d(source[index])));
                const float length = world.GetLength();
                ok = (length > 0.f) && std::isfinite(length);
                (*corners)[t * 3 + k] = ok ? world / length : GfVec3f(0.f);
            }
            (*valid)[t] = ok ? 1 : 0;
        }

        return true;
    } // readCornerNormals

    // What genTangSpaceDefault() reads a mesh's triangles from and writes their corners' tangents to.
    struct TangentMesh {
        const TriangulatedMesh* mesh = nullptr;
        const std::vector<GfVec3f>* normals = nullptr;
        std::vector<GfVec4f>* tangents = nullptr;
    };

    const TangentMesh&
    tangentMesh(const SMikkTSpaceContext* context)
    {
        return *static_cast<const TangentMesh*>(context->m_pUserData);
    }

    int
    mikkNumFaces(const SMikkTSpaceContext* context)
    {
        return (int)tangentMesh(context).mesh->triangles.size();
    }

    int
    mikkNumVerticesOfFace(const SMikkTSpaceContext* /*context*/,
                          const int /*face*/)
    {
        return 3;
    }

    void
    mikkPosition(const SMikkTSpaceContext* context,
                 float out[],
                 const int face,
                 const int vert)
    {
        const TriangulatedMesh& mesh = *tangentMesh(context).mesh;
        const GfVec3f& p = mesh.worldPoints[mesh.triangles[face][vert]];

        out[0] = p[0];
        out[1] = p[1];
        out[2] = p[2];
    }

    void
    mikkNormal(const SMikkTSpaceContext* context,
               float out[],
               const int face,
               const int vert)
    {
        const GfVec3f& n = (*tangentMesh(context).normals)[(std::size_t)face * 3 + vert];

        out[0] = n[0];
        out[1] = n[1];
        out[2] = n[2];
    }

    void
    mikkTexCoord(const SMikkTSpaceContext* context,
                 float out[],
                 const int face,
                 const int vert)
    {
        const GfVec2f& st = tangentMesh(context).mesh->st[(std::size_t)face * 3 + vert];

        out[0] = st[0];
        out[1] = st[1];
    }

    void
    mikkSetTangent(const SMikkTSpaceContext* context,
                   const float tangent[],
                   const float sign,
                   const int face,
                   const int vert)
    {
        (*tangentMesh(context).tangents)[(std::size_t)face * 3 + vert] = GfVec4f(tangent[0], tangent[1], tangent[2], (sign < 0.f) ? -1.f : 1.f);
    }

    /**
     * The MikkTSpace tangent at each corner of each of mesh's triangles, from the corner normals
     * normals (three per triangle) and mesh.st; false when MikkTSpace could not allocate its tables.
     **/
    bool
    cornerTangents(const TriangulatedMesh& mesh,
                   const std::vector<GfVec3f>& normals,
                   std::vector<GfVec4f>* tangents)
    {
        tangents->assign(mesh.triangles.size() * 3, GfVec4f(0.f, 0.f, 0.f, 1.f));
        if (mesh.triangles.empty()) {
            return true;
        }
        TangentMesh user;
        user.mesh = &mesh;
        user.normals = &normals;
        user.tangents = tangents;
        SMikkTSpaceInterface callbacks;
        callbacks.m_getNumFaces = mikkNumFaces;
        callbacks.m_getNumVerticesOfFace = mikkNumVerticesOfFace;
        callbacks.m_getPosition = mikkPosition;
        callbacks.m_getNormal = mikkNormal;
        callbacks.m_getTexCoord = mikkTexCoord;
        callbacks.m_setTSpaceBasic = mikkSetTangent;
        callbacks.m_setTSpace = nullptr;
        SMikkTSpaceContext context;
        context.m_pInterface = &callbacks;
        context.m_pUserData = &user;

        return genTangSpaceDefault(&context) != 0;
    }

    // A unit vector perpendicular to the unit vector n.
    GfVec3f
    perpendicular(const GfVec3f& n)
    {
        const GfVec3f axis = (std::abs(n[0]) < 0.9f) ? GfVec3f(1.f, 0.f, 0.f) : GfVec3f(0.f, 1.f, 0.f);
        const GfVec3f t = GfCross(axis, n);
        const float length = t.GetLength();

        return (length > 0.f) ? t / length : GfVec3f(1.f, 0.f, 0.f);
    }

    // What a texel interpolates its shading frame from: a UV layout triangle's corners and face.
    struct ShadingCorners {
        GfVec3f normal[3];
        GfVec4f tangent[3];
        GfVec3f dpdu;
        GfVec3f dpdv;
    };

    // Draws meshes through buffers->frustum, which the caller has set.
    bool
    drawMeshes(const std::vector<TriangulatedMesh>& meshes,
               const CameraArgs& args,
               CameraBuffers* buffers,
               std::string* errorMessage)
    {
        const GfMatrix4d view = buffers->frustum.ComputeViewMatrix();
        const GfMatrix4d viewProjection = view * buffers->frustum.ComputeProjectionMatrix();

        buffers->meshPaths.clear();
        std::vector<RasterTriangle> tris;
        const bool wantSt = !args.stName.IsEmpty();
        for (const TriangulatedMesh& mesh : meshes) {
            const std::int32_t index = (std::int32_t)buffers->meshPaths.size();
            buffers->meshPaths.push_back(mesh.path);
            const bool hasSt = wantSt && (mesh.hasSt.size() == mesh.triangles.size()) && (mesh.st.size() == mesh.triangles.size() * 3);
            for (std::size_t ti = 0; ti < mesh.triangles.size(); ++ti) {
                const GfVec3i& t = mesh.triangles[ti];
                if (!validTriangle(t, mesh.worldPoints.size())) {
                    continue;
                }
                const GfVec3f world[3] = { mesh.worldPoints[t[0]], mesh.worldPoints[t[1]], mesh.worldPoints[t[2]] };
                const bool triangleHasSt = hasSt && mesh.hasSt[ti];
                addCameraTriangle(world, view, viewProjection, args.width, args.height, index, triangleHasSt ? &mesh.st[ti * 3] : nullptr, &tris);
            }
        }

        const std::size_t numPixels = (std::size_t)args.width * (std::size_t)args.height;
        buffers->width = args.width;
        buffers->height = args.height;
        buffers->depth.assign(numPixels, std::numeric_limits<float>::infinity());
        buffers->primIndex.assign(numPixels, -1);
        buffers->worldPosition.assign(numPixels, GfVec3f(0.f));
        buffers->st.clear();
        buffers->udimTile.clear();
        if (wantSt) {
            buffers->st.assign(numPixels, GfVec2f(0.f));
            buffers->udimTile.assign(numPixels, 0);
        }

        const bool drawn = rasterize(args.width, args.height, tris, args.cancelled, [buffers, wantSt](const RasterTriangle& tri, std::size_t i, const float w[3]) {
            const float depth = w[0] * tri.depth[0] + w[1] * tri.depth[1] + w[2] * tri.depth[2];
            if (depth < buffers->depth[i]) {
                buffers->depth[i] = depth;
                buffers->primIndex[i] = tri.prim;
                buffers->worldPosition[i] = tri.world[0] * w[0] + tri.world[1] * w[1] + tri.world[2] * w[2];
                if (wantSt) {
                    if (tri.hasSt) {
                        const GfVec2f st = tri.st[0] * w[0] + tri.st[1] * w[1] + tri.st[2] * w[2];
                        buffers->st[i] = st;
                        buffers->udimTile[i] = udimTileOf(st[0], st[1]);
                    } else {
                        buffers->st[i] = GfVec2f(0.f);
                        buffers->udimTile[i] = 0;
                    }
                }
            }
        });
        if (!drawn) {
            errorMessage->clear();

            return false;
        }

        return true;
    } // drawMeshes

    // What a UV layout reads besides the mesh's own st: the reader st and the shading frame, each
    // indexed by the HdMeshUtil triangle sources[t] names; all null for neither.
    struct LayoutExtras {
        const std::vector<std::size_t>* sources = nullptr;
        const std::vector<GfVec2f>* readerCorners = nullptr;
        const std::vector<std::uint8_t>* readerCovered = nullptr;
        const std::vector<GfVec3f>* shadingNormals = nullptr;
        const std::vector<GfVec4f>* tangents = nullptr;
    };

    // Lays out mesh's triangles with st in the tile args.udimTile; a shading frame is kept per
    // triangle when extras has one.
    void
    layoutTriangles(const TriangulatedMesh& mesh,
                    const BakeArgs& args,
                    const LayoutExtras& extras,
                    std::vector<RasterTriangle>* tris,
                    std::vector<ShadingCorners>* frames)
    {
        const float tileU = (float)((args.udimTile - 1001) % 10);
        const float tileV = (float)((args.udimTile - 1001) / 10);
        const bool wantReader = extras.readerCorners != nullptr;
        const bool wantFrame = extras.shadingNormals != nullptr;

        tris->reserve(mesh.triangles.size());
        for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
            const GfVec3i& corners = mesh.triangles[t];
            if (!mesh.hasSt[t]) {
                continue;
            }
            const GfVec2f* uv = &mesh.st[t * 3];
            RasterTriangle tri;
            for (int k = 0; k < 3; ++k) {
                tri.x[k] = (uv[k][0] - tileU) * (double)args.width;
                tri.y[k] = (uv[k][1] - tileV) * (double)args.height;
                tri.invW[k] = 1.f;
                tri.world[k] = mesh.worldPoints[corners[k]];
                tri.depth[k] = 0.f;
                tri.st[k] = GfVec2f(0.f);
            }
            if (wantReader) {
                const std::size_t source = (*extras.sources)[t];
                if ((*extras.readerCovered)[source]) {
                    tri.hasSt = true;
                    for (int k = 0; k < 3; ++k) {
                        tri.st[k] = (*extras.readerCorners)[source * 3 + k];
                    }
                }
            }
            if (!setRows(&tri, args.height)) {
                continue;
            }
            tri.normal = mesh.normals[t];
            tri.prim = 0;
            if (wantFrame) {
                ShadingCorners frame;
                for (int k = 0; k < 3; ++k) {
                    frame.normal[k] = (*extras.shadingNormals)[t * 3 + k];
                    frame.tangent[k] = (*extras.tangents)[t * 3 + k];
                }
                const GfVec3f dp1 = tri.world[1] - tri.world[0];
                const GfVec3f dp2 = tri.world[2] - tri.world[0];
                const GfVec2f duv1 = uv[1] - uv[0];
                const GfVec2f duv2 = uv[2] - uv[0];
                const float det = duv1[0] * duv2[1] - duv1[1] * duv2[0];
                frame.dpdu = GfVec3f(0.f);
                frame.dpdv = GfVec3f(0.f);
                if (std::abs(det) >= 1e-12f) {
                    frame.dpdu = (dp1 * duv2[1] - dp2 * duv1[1]) / det;
                    frame.dpdv = (dp2 * duv1[0] - dp1 * duv2[0]) / det;
                }
                tri.prim = (std::int32_t)frames->size();
                frames->push_back(frame);
            }
            tris->push_back(tri);
        }
    } // layoutTriangles
} // anonymous namespace

bool
validBakeSize(const BakeArgs& args,
              std::string* errorMessage)
{
    if ((args.width <= 0) || (args.height <= 0)) {
        *errorMessage = "The texture size is empty.";

        return false;
    }
    if (args.udimTile < 1001) {
        *errorMessage = "UDIM tile " + std::to_string(args.udimTile) + " is not a tile: tiles start at 1001.";

        return false;
    }

    return true;
}

bool
cameraFrustum(const UsdStageRefPtr& stage,
              const CameraArgs& args,
              GfFrustum* frustum,
              std::string* errorMessage)
{
    if ((args.width <= 0) || (args.height <= 0)) {
        *errorMessage = "The camera raster size is empty.";

        return false;
    }
    if (args.frustum) {
        *frustum = *args.frustum;

        return true;
    }
    if (args.explicitCamera) {
        const ExplicitCamera& cam = *args.explicitCamera;
        if (!(cam.viewHeight > 0.) || !(cam.aspect > 0.) || !(cam.nearClip > 0.) || !(cam.farClip > cam.nearClip)) {
            *errorMessage = "The explicit camera has an empty view or an invalid clip range.";

            return false;
        }
        const double halfHeight = cam.viewHeight * 0.5;
        GfMatrix4d cameraToWorld;
        for (int r = 0; r < 4; ++r) {
            cameraToWorld.SetRow(r, GfVec4d(cam.cameraToWorld[r * 4], cam.cameraToWorld[r * 4 + 1], cam.cameraToWorld[r * 4 + 2], cam.cameraToWorld[r * 4 + 3]));
        }
        *frustum = GfFrustum();
        frustum->SetPositionAndRotationFromMatrix(cameraToWorld);
        frustum->SetProjectionType(cam.orthographic ? GfFrustum::Orthographic : GfFrustum::Perspective);
        frustum->SetWindow(GfRange2d(GfVec2d(-halfHeight * cam.aspect, -halfHeight), GfVec2d(halfHeight * cam.aspect, halfHeight)));
        frustum->SetNearFar(GfRange1d(cam.nearClip, cam.farClip));

        return true;
    }
    const double aspect = args.width * args.pixelAspect / args.height;

    return HydraRender::cameraFrustum(stage, args.cameraPath, args.time, aspect, args.fit, frustum, errorMessage);
} // cameraFrustum

std::vector<SdfPath>
drawnMeshes(const UsdStageRefPtr& stage,
            const std::vector<SdfPath>& prims,
            UsdTimeCode time)
{
    std::vector<SdfPath> meshes;
    if (!stage) {
        return meshes;
    }
    std::vector<SdfPath> roots = prims;
    if (roots.empty()) {
        roots.push_back(SdfPath::AbsoluteRootPath());
    }
    std::set<SdfPath> seen;
    for (const SdfPath& root : roots) {
        const UsdPrim start = stage->GetPrimAtPath(root);
        if (!start) {
            continue;
        }
        for (const UsdPrim& prim : UsdPrimRange(start, UsdTraverseInstanceProxies(UsdPrimDefaultPredicate))) {
            const UsdGeomMesh mesh(prim);
            if (!mesh || !seen.insert(prim.GetPath()).second || !isDrawn(mesh, time)) {
                continue;
            }
            meshes.push_back(prim.GetPath());
        }
    }

    return meshes;
} // drawnMeshes

bool
triangulateMesh(const UsdStageRefPtr& stage,
                const SdfPath& meshPath,
                const TfToken& stName,
                UsdTimeCode time,
                TriangulatedMesh* mesh,
                std::string* errorMessage)
{
    const UsdGeomMesh usdMesh(stage ? stage->GetPrimAtPath(meshPath) : UsdPrim());
    if (!usdMesh) {
        *errorMessage = meshPath.GetString() + " is not a mesh on the input scene.";

        return false;
    }
    UsdGeomXformCache xformCache(time);
    MeshData data;
    std::vector<std::size_t> sources;

    return triangulate(usdMesh, stName, time, &xformCache, &data, mesh, &sources, errorMessage);
}

bool
triangulateMeshes(const UsdStageRefPtr& stage,
                  const std::vector<SdfPath>& meshPaths,
                  const TfToken& stName,
                  UsdTimeCode time,
                  std::vector<TriangulatedMesh>* meshes,
                  std::string* errorMessage)
{
    meshes->clear();
    meshes->reserve(meshPaths.size());
    UsdGeomXformCache xformCache(time);
    for (const SdfPath& path : meshPaths) {
        const UsdGeomMesh usdMesh(stage ? stage->GetPrimAtPath(path) : UsdPrim());
        if (!usdMesh) {
            *errorMessage = path.GetString() + " is not a mesh on the input scene.";

            return false;
        }
        MeshData data;
        std::vector<std::size_t> sources;
        meshes->emplace_back();
        if (!triangulate(usdMesh, stName, time, &xformCache, &data, &meshes->back(), &sources, errorMessage)) {
            meshes->clear();

            return false;
        }
    }

    return true;
}

void
readDrawnMeshes(const UsdStageRefPtr& stage,
                const std::vector<SdfPath>& prims,
                const TfToken& stName,
                UsdTimeCode time,
                std::vector<TriangulatedMesh>* meshes)
{
    meshes->clear();
    UsdGeomXformCache xformCache(time);
    for (const SdfPath& path : drawnMeshes(stage, prims, time)) {
        const UsdGeomMesh mesh(stage->GetPrimAtPath(path));
        MeshData data;
        std::vector<std::size_t> sources;
        std::string ignored;
        meshes->emplace_back();
        triangulate(mesh, stName, time, &xformCache, &data, &meshes->back(), &sources, &ignored, true);
    }
}

bool
renderCamera(const UsdStageRefPtr& stage,
             const CameraArgs& args,
             CameraBuffers* buffers,
             std::string* errorMessage)
{
    if (!cameraFrustum(stage, args, &buffers->frustum, errorMessage)) {
        return false;
    }
    std::vector<TriangulatedMesh> meshes;
    readDrawnMeshes(stage, args.prims, args.stName, args.time, &meshes);

    return drawMeshes(meshes, args, buffers, errorMessage);
}

bool
renderCamera(const std::vector<TriangulatedMesh>& meshes,
             const CameraArgs& args,
             CameraBuffers* buffers,
             std::string* errorMessage)
{
    if (!args.frustum && !args.explicitCamera) {
        *errorMessage = "Drawing meshes given as data needs an explicit camera or a frustum.";

        return false;
    }
    if (!cameraFrustum(UsdStageRefPtr(), args, &buffers->frustum, errorMessage)) {
        return false;
    }

    return drawMeshes(meshes, args, buffers, errorMessage);
}

struct UVLayout::Data {
    BakeArgs args;
    bool wantReader = false;
    // In tile pixels, rows over the whole tile. With a shading frame each triangle's prim indexes
    // its corners in frames.
    std::vector<RasterTriangle> tris;
    std::vector<ShadingCorners> frames;
};

UVLayout::UVLayout()
    : _data(new Data)
{
}

UVLayout::~UVLayout()
{
}

bool
UVLayout::prepare(const UsdStageRefPtr& stage,
                  const BakeArgs& args,
                  std::string* errorMessage)
{
    const std::string primName = args.primPath.GetString();

    _data->tris.clear();
    _data->frames.clear();
    if (!validBakeSize(args, errorMessage)) {
        return false;
    }
    const UsdGeomMesh mesh(stage ? stage->GetPrimAtPath(args.primPath) : UsdPrim());
    if (!mesh) {
        *errorMessage = primName + " is not a mesh on the input scene.";

        return false;
    }
    UsdGeomXformCache xformCache(args.time);
    MeshData data;
    TriangulatedMesh triangulated;
    std::vector<std::size_t> sources;
    if (!triangulate(mesh, args.stName, args.time, &xformCache, &data, &triangulated, &sources, errorMessage)) {
        return false;
    }
    const bool wantReader = !args.readerStName.IsEmpty();
    std::vector<GfVec2f> readerCorners;
    std::vector<std::uint8_t> readerCovered;
    if (wantReader && !readTriangleTexCoords(mesh, args.readerStName, args.time, &data, &readerCorners, &readerCovered, errorMessage)) {
        return false;
    }

    std::vector<GfVec3f> shadingNormals;
    std::vector<GfVec4f> tangents;
    if (args.shadingFrame) {
        std::vector<GfVec3f> authored;
        std::vector<std::uint8_t> authoredValid;
        const bool hasNormals = readCornerNormals(mesh, args.time, data, &authored, &authoredValid);
        shadingNormals.resize(triangulated.triangles.size() * 3);
        for (std::size_t t = 0; t < triangulated.triangles.size(); ++t) {
            const std::size_t source = sources[t];
            for (int k = 0; k < 3; ++k) {
                shadingNormals[t * 3 + k] = (hasNormals && authoredValid[source]) ? authored[source * 3 + k] : triangulated.normals[t];
            }
        }
        if (!cornerTangents(triangulated, shadingNormals, &tangents)) {
            *errorMessage = "The tangents of " + primName + " could not be computed.";

            return false;
        }
    }

    LayoutExtras extras;
    extras.sources = &sources;
    if (wantReader) {
        extras.readerCorners = &readerCorners;
        extras.readerCovered = &readerCovered;
    }
    if (args.shadingFrame) {
        extras.shadingNormals = &shadingNormals;
        extras.tangents = &tangents;
    }
    layoutTriangles(triangulated, args, extras, &_data->tris, &_data->frames);
    _data->args = args;
    _data->wantReader = wantReader;

    return true;
} // UVLayout::prepare

bool
UVLayout::prepare(const TriangulatedMesh& mesh,
                  const BakeArgs& args,
                  std::string* errorMessage)
{
    _data->tris.clear();
    _data->frames.clear();
    if (!args.readerStName.IsEmpty() || args.shadingFrame) {
        *errorMessage = "A UV layout of a mesh given as data bakes no reader texture coordinate or shading frame.";

        return false;
    }
    if (!validBakeSize(args, errorMessage)) {
        return false;
    }
    if ((mesh.hasSt.size() != mesh.triangles.size()) || (mesh.st.size() != mesh.triangles.size() * 3) || (mesh.normals.size() != mesh.triangles.size())) {
        *errorMessage = mesh.path.GetString() + " has no texture coordinates to lay it out by.";

        return false;
    }
    layoutTriangles(mesh, args, LayoutExtras(), &_data->tris, &_data->frames);
    _data->args = args;
    _data->wantReader = false;

    return true;
}

bool
UVLayout::bakeRows(int firstRow,
                   int rowCount,
                   BakeBuffers* buffers,
                   std::string* errorMessage,
                   const TexelScore& score) const
{
    const BakeArgs& args = _data->args;
    const bool wantReader = _data->wantReader;
    const bool wantFrame = args.shadingFrame;
    const std::vector<ShadingCorners>& frames = _data->frames;

    firstRow = std::max(0, firstRow);
    rowCount = std::max(0, std::min(rowCount, args.height - firstRow));

    // Shifting by a whole number of rows moves every centre test by exactly that much, so a band
    // draws the texels the whole tile would.
    std::vector<RasterTriangle> band;
    for (const RasterTriangle& source : _data->tris) {
        if ((source.lastRow < firstRow) || (source.firstRow >= firstRow + rowCount)) {
            continue;
        }
        RasterTriangle tri = source;
        for (int k = 0; k < 3; ++k) {
            tri.y[k] -= (double)firstRow;
        }
        if (setRows(&tri, rowCount)) {
            band.push_back(tri);
        }
    }

    const std::size_t numTexels = (std::size_t)args.width * (std::size_t)rowCount;
    buffers->width = args.width;
    buffers->height = rowCount;
    buffers->coverage.assign(numTexels, 0);
    buffers->worldPosition.assign(numTexels, GfVec3f(0.f));
    buffers->worldNormal.assign(numTexels, GfVec3f(0.f));
    buffers->readerSt.clear();
    if (wantReader) {
        buffers->readerSt.assign(numTexels, GfVec2f(0.f));
    }
    buffers->worldShadingNormal.clear();
    buffers->worldTangent.clear();
    buffers->worldDpDu.clear();
    buffers->worldDpDv.clear();
    if (wantFrame) {
        buffers->worldShadingNormal.assign(numTexels, GfVec3f(0.f));
        buffers->worldTangent.assign(numTexels, GfVec4f(0.f));
        buffers->worldDpDu.assign(numTexels, GfVec3f(0.f));
        buffers->worldDpDv.assign(numTexels, GfVec3f(0.f));
    }

    // NaN until a second face reaches the texel, so that layouts without overlaps score nothing.
    std::vector<float> scores;
    if (score) {
        scores.assign(numTexels, std::numeric_limits<float>::quiet_NaN());
    }
    const bool drawn = rasterize(args.width, rowCount, band, args.cancelled, [buffers, wantReader, wantFrame, &frames, &score, &scores](const RasterTriangle& tri, std::size_t i, const float w[3]) {
        const GfVec3f position = tri.world[0] * w[0] + tri.world[1] * w[1] + tri.world[2] * w[2];
        if (score && buffers->coverage[i]) {
            if (std::isnan(scores[i])) {
                scores[i] = score(buffers->worldPosition[i], buffers->worldNormal[i]);
            }
            const float candidate = score(position, tri.normal);
            if (candidate < scores[i]) {
                return;
            }
            scores[i] = candidate;
        }
        buffers->coverage[i] = 1;
        buffers->worldPosition[i] = position;
        buffers->worldNormal[i] = tri.normal;
        if (wantReader) {
            buffers->readerSt[i] = tri.hasSt ? (tri.st[0] * w[0] + tri.st[1] * w[1] + tri.st[2] * w[2]) : GfVec2f(0.f);
        }
        if (wantFrame) {
            const ShadingCorners& frame = frames[(std::size_t)tri.prim];
            GfVec3f normal = frame.normal[0] * w[0] + frame.normal[1] * w[1] + frame.normal[2] * w[2];
            const float normalLength = normal.GetLength();
            normal = (normalLength > 1e-12f) ? normal / normalLength : tri.normal;
            const GfVec4f t4 = frame.tangent[0] * w[0] + frame.tangent[1] * w[1] + frame.tangent[2] * w[2];
            GfVec3f tangent(t4[0], t4[1], t4[2]);
            const float tangentLength = tangent.GetLength();
            tangent = (tangentLength > 1e-12f) ? tangent / tangentLength : perpendicular(normal);
            buffers->worldShadingNormal[i] = normal;
            buffers->worldTangent[i] = GfVec4f(tangent[0], tangent[1], tangent[2], (t4[3] < 0.f) ? -1.f : 1.f);
            buffers->worldDpDu[i] = frame.dpdu;
            buffers->worldDpDv[i] = frame.dpdv;
        }
    });
    if (!drawn) {
        errorMessage->clear();

        return false;
    }

    return true;
} // UVLayout::bakeRows

void
rasterizeTexels(const GfVec2f* st,
                int udimTile,
                int size,
                int x1,
                int y1,
                int x2,
                int y2,
                const std::function<void(int x, int y, const float* weights)>& texel)
{
    if ((size <= 0) || (udimTile < 1001)) {
        return;
    }
    const float tileU = (float)((udimTile - 1001) % 10);
    const float tileV = (float)((udimTile - 1001) / 10);
    double tx[3];
    double ty[3];
    const float invW[3] = { 1.f, 1.f, 1.f };
    for (int k = 0; k < 3; ++k) {
        tx[k] = (st[k][0] - tileU) * (double)size;
        ty[k] = (st[k][1] - tileV) * (double)size;
    }
    const double minX = std::min({ tx[0], tx[1], tx[2] });
    const double maxX = std::max({ tx[0], tx[1], tx[2] });
    const double minY = std::min({ ty[0], ty[1], ty[2] });
    const double maxY = std::max({ ty[0], ty[1], ty[2] });
    if (!std::isfinite(minX) || !std::isfinite(maxX) || !std::isfinite(minY) || !std::isfinite(maxY)) {
        return;
    }
    const int firstX = (int)std::max((double)std::max(0, x1), std::ceil(minX - 0.5));
    const int lastX = (int)std::min((double)std::min(size, x2) - 1., std::floor(maxX - 0.5));
    const int firstY = (int)std::max((double)std::max(0, y1), std::ceil(minY - 0.5));
    const int lastY = (int)std::min((double)std::min(size, y2) - 1., std::floor(maxY - 0.5));
    if ((firstX > lastX) || (firstY > lastY)) {
        return;
    }
    drawTriangle(tx, ty, invW, firstX, lastX, firstY, lastY, [&](int x, int y, const float weights[3]) {
        texel(x, y, weights);
    });
}

bool
bakeUV(const UsdStageRefPtr& stage,
       const BakeArgs& args,
       BakeBuffers* buffers,
       std::string* errorMessage)
{
    UVLayout layout;

    return layout.prepare(stage, args, errorMessage) && layout.bakeRows(0, args.height, buffers, errorMessage);
}

bool
udimTiles(const UsdStageRefPtr& stage,
          const SdfPath& primPath,
          const TfToken& stName,
          UsdTimeCode time,
          std::set<int>* tiles,
          std::string* errorMessage)
{
    const UsdGeomMesh mesh(stage ? stage->GetPrimAtPath(primPath) : UsdPrim());

    if (!mesh) {
        *errorMessage = primPath.GetString() + " is not a mesh on the input scene.";

        return false;
    }
    UsdGeomXformCache xformCache(time);
    MeshData data;
    TriangulatedMesh triangulated;
    std::vector<std::size_t> sources;
    if (!triangulate(mesh, stName, time, &xformCache, &data, &triangulated, &sources, errorMessage)) {
        return false;
    }
    udimTiles(triangulated, tiles);

    return true;
}

void
udimTiles(const TriangulatedMesh& mesh,
          std::set<int>* tiles)
{
    if ((mesh.hasSt.size() != mesh.triangles.size()) || (mesh.st.size() != mesh.triangles.size() * 3)) {
        return;
    }
    // A face whose edge lies on a tile boundary covers no area of the tile beyond it.
    const double edge = 1e-5;
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        if (!mesh.hasSt[t]) {
            continue;
        }
        const GfVec2f* uv = &mesh.st[t * 3];
        const double minU = std::min({ uv[0][0], uv[1][0], uv[2][0] });
        const double maxU = std::max({ uv[0][0], uv[1][0], uv[2][0] });
        const double minV = std::min({ uv[0][1], uv[1][1], uv[2][1] });
        const double maxV = std::max({ uv[0][1], uv[1][1], uv[2][1] });
        if (!std::isfinite(minU) || !std::isfinite(maxU) || !std::isfinite(minV) || !std::isfinite(maxV)) {
            continue;
        }
        const int firstU = std::max(0, (int)std::floor(minU + edge));
        const int lastU = std::min(9, (int)std::floor(maxU - edge));
        const int firstV = std::max(0, (int)std::floor(minV + edge));
        const int lastV = (int)std::floor(maxV - edge);
        for (int v = firstV; v <= lastV; ++v) {
            for (int u = firstU; u <= lastU; ++u) {
                tiles->insert(1001 + u + 10 * v);
            }
        }
    }
} // udimTiles
} // namespace SceneRaster

NATRON_NAMESPACE_EXIT
