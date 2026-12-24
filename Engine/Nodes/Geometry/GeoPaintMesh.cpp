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

#include "GeoPaintMesh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <span>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

/**
 * @brief A uniform grid over the st bounds of a mesh's triangles: each cell lists, ascending,
 * the triangles whose st bounding box overlaps it.
 **/
struct GeoPaintUvGrid {
    std::once_flag once;
    double lo[2] = { 0., 0. };
    double hi[2] = { 0., 0. };
    int nx = 0;
    int ny = 0;
    std::vector<std::size_t> starts;
    std::vector<std::int64_t> triangles;
};

namespace {
constexpr std::size_t kAbortStride = 65536;

void
buildUvGrid(const GeoPaintMesh& mesh,
            GeoPaintUvGrid* grid)
{
    const SceneRaster::TriangulatedMesh& m = mesh.mesh;
    const std::size_t count = m.triangles.size();
    if (m.st.size() != 3 * count || m.hasSt.size() != count) {
        return;
    }
    double lo[2] = { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
    double hi[2] = { -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity() };
    std::size_t covered = 0;
    for (std::size_t t = 0; t < count; ++t) {
        if (!m.hasSt[t]) {
            continue;
        }
        ++covered;
        for (int k = 0; k < 3; ++k) {
            const GfVec2f& st = m.st[3 * t + k];
            for (int a = 0; a < 2; ++a) {
                lo[a] = std::min(lo[a], (double)st[a]);
                hi[a] = std::max(hi[a], (double)st[a]);
            }
        }
    }
    if (!covered || !std::isfinite(lo[0]) || !std::isfinite(lo[1]) || !std::isfinite(hi[0]) || !std::isfinite(hi[1])) {
        return;
    }
    const int cells = std::clamp((int)std::ceil(std::sqrt((double)covered)), 1, 1024);
    grid->lo[0] = lo[0];
    grid->lo[1] = lo[1];
    grid->hi[0] = hi[0];
    grid->hi[1] = hi[1];
    grid->nx = cells;
    grid->ny = cells;

    auto cellRange = [&](std::size_t t, int* x0, int* y0, int* x1, int* y1) {
        double tlo[2] = { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
        double thi[2] = { -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity() };
        for (int k = 0; k < 3; ++k) {
            const GfVec2f& st = m.st[3 * t + k];
            for (int a = 0; a < 2; ++a) {
                tlo[a] = std::min(tlo[a], (double)st[a]);
                thi[a] = std::max(thi[a], (double)st[a]);
            }
        }
        auto cellOf = [&](double value, int axis, int n) {
            const double extent = grid->hi[axis] - grid->lo[axis];
            if (!(extent > 0.)) {
                return 0;
            }

            return std::clamp((int)std::floor((value - grid->lo[axis]) / extent * n), 0, n - 1);
        };
        *x0 = cellOf(tlo[0], 0, grid->nx);
        *x1 = cellOf(thi[0], 0, grid->nx);
        *y0 = cellOf(tlo[1], 1, grid->ny);
        *y1 = cellOf(thi[1], 1, grid->ny);
    };

    const std::size_t cellCount = (std::size_t)grid->nx * (std::size_t)grid->ny;
    std::vector<std::size_t> counts(cellCount + 1, 0);
    for (std::size_t t = 0; t < count; ++t) {
        if (!m.hasSt[t]) {
            continue;
        }
        int x0, y0, x1, y1;
        cellRange(t, &x0, &y0, &x1, &y1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                ++counts[(std::size_t)y * grid->nx + x + 1];
            }
        }
    }
    for (std::size_t c = 1; c <= cellCount; ++c) {
        counts[c] += counts[c - 1];
    }
    grid->starts = counts;
    grid->triangles.assign(counts[cellCount], -1);
    std::vector<std::size_t> cursor(counts.begin(), counts.end() - 1);
    for (std::size_t t = 0; t < count; ++t) {
        if (!m.hasSt[t]) {
            continue;
        }
        int x0, y0, x1, y1;
        cellRange(t, &x0, &y0, &x1, &y1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                grid->triangles[cursor[(std::size_t)y * grid->nx + x]++] = (std::int64_t)t;
            }
        }
    }
} // buildUvGrid
} // anonymous namespace

std::int32_t
GeoPaintMesh::pieceOf(GeoIndex point) const
{
    if ((point < 0) || (point >= pointCount())) {
        return -1;
    }
    const GeoOffset offset = pointOffsets[(std::size_t)point];
    if ((offset < 0) || ((std::size_t)offset >= pieces.labels.size())) {
        return -1;
    }

    return pieces.labels[(std::size_t)offset];
}

std::int64_t
GeoPaintMesh::triangleOf(GeoIndex primitive,
                         std::int32_t fanIndex) const
{
    if ((primitive < 0) || ((std::size_t)primitive >= primitiveFirstTriangle.size())) {
        return -1;
    }
    const std::int64_t first = primitiveFirstTriangle[(std::size_t)primitive];
    if ((first < 0) || (fanIndex < 0) || (fanIndex > primitiveVertexCount[(std::size_t)primitive] - 3)) {
        return -1;
    }

    return first + fanIndex;
}

const GeoAttribute*
geoPaintFindExported(const GeoDetail& detail,
                     const char* name,
                     int minTuple,
                     int maxTuple,
                     GeoAttribClassEnum* cls)
{
    const GeoAttribClassEnum order[] = { eGeoAttribClassDetail, eGeoAttribClassPrimitive, eGeoAttribClassPoint, eGeoAttribClassVertex };
    for (GeoAttribClassEnum c : order) {
        const GeoAttribute* a = detail.findAttribute(c, name);
        if (a && geoIsNumeric(*a) && (a->tupleSize() >= minTuple) && (a->tupleSize() <= maxTuple)) {
            *cls = c;

            return a;
        }
    }

    return nullptr;
}

const GeoAttribute*
geoPaintFindUv(const GeoDetail& detail,
               GeoAttribClassEnum* cls)
{
    return geoPaintFindExported(detail, "uv", 2, 3, cls);
}

GfVec2f
geoPaintReadUv(const GeoAttribute& uv,
               std::size_t offset)
{
    double values[GeoAttribute::kMaxTupleSize];
    geoReadNumeric(uv, offset, std::span<double>(values, (std::size_t)uv.tupleSize()));

    return GfVec2f((float)values[0], (float)values[1]);
}

bool
buildGeoPaintMesh(const GeoDetail& detail,
                  const std::function<bool()>& aborted,
                  GeoPaintMesh* out,
                  std::string* error)
{
    auto isAborted = [&aborted]() {
        return aborted && aborted();
    };

    *out = GeoPaintMesh();
    error->clear();
    if (isAborted()) {
        return false;
    }

    // Points, in point-number order.
    const std::vector<std::size_t> pointOffsets = geoLiveOffsets(detail.pointMap());
    const std::size_t pointCount = pointOffsets.size();
    std::vector<GeoIndex> pointNumber((std::size_t)detail.pointMap().offsetSize(), -1);
    const std::vector<std::array<double, 3>> positions = geoPointPositions(detail);
    SceneRaster::TriangulatedMesh& mesh = out->mesh;
    out->pointOffsets.resize(pointCount);
    mesh.worldPoints.resize(pointCount);
    for (std::size_t i = 0; i < pointCount; ++i) {
        if (((i % kAbortStride) == 0) && isAborted()) {
            return false;
        }
        const std::size_t offset = pointOffsets[i];
        out->pointOffsets[i] = (GeoOffset)offset;
        pointNumber[offset] = (GeoIndex)i;
        const std::array<double, 3>& p = positions[offset];
        mesh.worldPoints[i] = GfVec3f((float)p[0], (float)p[1], (float)p[2]);
    }

    // Vertex numbers by offset.
    const std::vector<std::size_t> vertexOffsets = geoLiveOffsets(detail.vertexMap());
    std::vector<GeoIndex> vertexNumber((std::size_t)detail.vertexMap().offsetSize(), -1);
    for (std::size_t i = 0; i < vertexOffsets.size(); ++i) {
        vertexNumber[vertexOffsets[i]] = (GeoIndex)i;
    }
    if (isAborted()) {
        return false;
    }

    GeoAttribClassEnum uvClass = eGeoAttribClassVertex;
    const GeoAttribute* uv = geoPaintFindUv(detail, &uvClass);
    GfVec2f detailUv(0.f);
    if (uv && (uvClass == eGeoAttribClassDetail)) {
        detailUv = geoPaintReadUv(*uv, 0);
    }

    // Triangles, fan-triangulated per polygon.
    const std::vector<std::size_t> primitiveOffsets = geoLiveOffsets(detail.primitiveMap());
    const std::size_t primitiveCount = primitiveOffsets.size();
    out->primitiveFirstTriangle.assign(primitiveCount, -1);
    out->primitiveVertexCount.assign(primitiveCount, 0);
    std::vector<GfVec3d> normalSums(pointCount, GfVec3d(0.));
    out->pointNeighbours.resize(pointCount);
    for (std::size_t p = 0; p < primitiveCount; ++p) {
        if (((p % kAbortStride) == 0) && isAborted()) {
            return false;
        }
        const GeoOffset primOffset = (GeoOffset)primitiveOffsets[p];
        const GeoVertexRange range = detail.primitiveVertices(primOffset);
        out->primitiveVertexCount[p] = (std::int32_t)range.count;
        if ((detail.primitiveType(primOffset) != eGeoPrimitivePolygon) || (range.count < 3)) {
            continue;
        }
        // Polygon edges, closing edge included.
        for (GeoOffset k = 0; k < range.count; ++k) {
            const GeoIndex a = pointNumber[(std::size_t)detail.vertexPoint(range.start + k)];
            const GeoIndex b = pointNumber[(std::size_t)detail.vertexPoint(range.start + (k + 1) % range.count)];
            if ((a >= 0) && (b >= 0) && (a != b)) {
                out->pointNeighbours[(std::size_t)a].push_back(b);
                out->pointNeighbours[(std::size_t)b].push_back(a);
            }
        }
        out->primitiveFirstTriangle[p] = (std::int64_t)mesh.triangles.size();
        for (GeoOffset k = 0; k + 2 < range.count; ++k) {
            const GeoOffset vertices[3] = { range.start, range.start + k + 1, range.start + k + 2 };
            std::array<GeoIndex, 3> corners;
            std::array<GeoIndex, 3> cornerVertices;
            for (int c = 0; c < 3; ++c) {
                corners[c] = pointNumber[(std::size_t)detail.vertexPoint(vertices[c])];
                cornerVertices[c] = vertexNumber[(std::size_t)vertices[c]];
            }
            const GfVec3d w0(mesh.worldPoints[corners[0]]);
            const GfVec3d w1(mesh.worldPoints[corners[1]]);
            const GfVec3d w2(mesh.worldPoints[corners[2]]);
            const GfVec3d area = GfCross(w1 - w0, w2 - w0);
            const double length = area.GetLength();
            for (int c = 0; c < 3; ++c) {
                normalSums[(std::size_t)corners[c]] += area;
            }
            mesh.triangles.push_back(GfVec3i((int)corners[0], (int)corners[1], (int)corners[2]));
            mesh.faceIndices.push_back((int)p);
            mesh.normals.push_back((length > 0.) ? GfVec3f(area / length) : GfVec3f(0.f));
            out->trianglePrimitive.push_back((GeoIndex)p);
            out->triangleInPrimitive.push_back((std::int32_t)k);
            out->cornerPoints.push_back(corners);
            out->cornerVertices.push_back(cornerVertices);
            if (uv) {
                for (int c = 0; c < 3; ++c) {
                    switch (uvClass) {
                    case eGeoAttribClassVertex:
                        mesh.st.push_back(geoPaintReadUv(*uv, (std::size_t)vertices[c]));
                        break;
                    case eGeoAttribClassPoint:
                        mesh.st.push_back(geoPaintReadUv(*uv, (std::size_t)detail.vertexPoint(vertices[c])));
                        break;
                    case eGeoAttribClassPrimitive:
                        mesh.st.push_back(geoPaintReadUv(*uv, (std::size_t)primOffset));
                        break;
                    case eGeoAttribClassDetail:
                        mesh.st.push_back(detailUv);
                        break;
                    }
                }
                mesh.hasSt.push_back(1);
            }
        }
    }

    for (std::size_t i = 0; i < pointCount; ++i) {
        std::vector<GeoIndex>& neighbours = out->pointNeighbours[i];
        if (neighbours.empty()) {
            out->loosePoints.push_back((GeoIndex)i);
            continue;
        }
        std::sort(neighbours.begin(), neighbours.end());
        neighbours.erase(std::unique(neighbours.begin(), neighbours.end()), neighbours.end());
    }
    if (isAborted()) {
        return false;
    }

    // Point normals: N when present, else the triangles' area-weighted mean.
    out->pointNormals.assign(pointCount, GfVec3f(0.f));
    const GeoAttribute* n = detail.findAttribute(eGeoAttribClassPoint, "N");
    const bool hasN = n && geoIsNumeric(*n) && (n->tupleSize() >= 3);
    for (std::size_t i = 0; i < pointCount; ++i) {
        if (((i % kAbortStride) == 0) && isAborted()) {
            return false;
        }
        GfVec3d normal = normalSums[i];
        if (hasN) {
            double values[GeoAttribute::kMaxTupleSize];
            geoReadNumeric(*n, pointOffsets[i], std::span<double>(values, (std::size_t)n->tupleSize()));
            normal = GfVec3d(values[0], values[1], values[2]);
        }
        const double length = normal.GetLength();
        out->pointNormals[i] = (length > 0.) && std::isfinite(length) ? GfVec3f(normal / length) : GfVec3f(0.f);
    }

    out->pieces = geoPointConnectivity(detail);
    if (isAborted()) {
        return false;
    }
    out->points = detail.pointTree();
    if (isAborted()) {
        return false;
    }

    out->index = std::make_shared<PaintMeshIndex>();
    std::vector<SceneRaster::TriangulatedMesh> targets;
    targets.push_back(mesh);
    if (!out->index->build(std::move(targets), std::vector<SceneRaster::TriangulatedMesh>(), 0, error)) {
        return false;
    }
    out->uvGrid = std::make_shared<GeoPaintUvGrid>();

    return !isAborted();
} // buildGeoPaintMesh

bool
geoPaintMeshFindUv(const GeoPaintMesh& mesh,
                   double u,
                   double v,
                   std::int64_t* triangle,
                   std::array<double, 3>* barycentrics)
{
    if (!mesh.uvGrid) {
        return false;
    }
    GeoPaintUvGrid& grid = *mesh.uvGrid;
    std::call_once(grid.once, [&mesh, &grid]() {
        buildUvGrid(mesh, &grid);
    });
    if ((grid.nx <= 0) || (grid.ny <= 0)) {
        return false;
    }
    constexpr double kEpsilon = 1e-6;
    const double extentX = grid.hi[0] - grid.lo[0];
    const double extentY = grid.hi[1] - grid.lo[1];
    const double slackX = kEpsilon * std::max(1., extentX);
    const double slackY = kEpsilon * std::max(1., extentY);
    if ((u < grid.lo[0] - slackX) || (u > grid.hi[0] + slackX) || (v < grid.lo[1] - slackY) || (v > grid.hi[1] + slackY)) {
        return false;
    }
    const int x = (extentX > 0.) ? std::clamp((int)std::floor((u - grid.lo[0]) / extentX * grid.nx), 0, grid.nx - 1) : 0;
    const int y = (extentY > 0.) ? std::clamp((int)std::floor((v - grid.lo[1]) / extentY * grid.ny), 0, grid.ny - 1) : 0;
    const std::size_t cell = (std::size_t)y * grid.nx + x;
    const SceneRaster::TriangulatedMesh& m = mesh.mesh;
    for (std::size_t i = grid.starts[cell]; i < grid.starts[cell + 1]; ++i) {
        const std::int64_t t = grid.triangles[i];
        const GfVec2d a(m.st[3 * t]);
        const GfVec2d b(m.st[3 * t + 1]);
        const GfVec2d c(m.st[3 * t + 2]);
        const double det = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
        if (!(std::abs(det) > 0.)) {
            continue;
        }
        const double l1 = ((u - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (v - a[1])) / det;
        const double l2 = ((b[0] - a[0]) * (v - a[1]) - (u - a[0]) * (b[1] - a[1])) / det;
        const double l0 = 1. - l1 - l2;
        if ((l0 >= -kEpsilon) && (l1 >= -kEpsilon) && (l2 >= -kEpsilon)) {
            *triangle = t;
            *barycentrics = { l0, l1, l2 };

            return true;
        }
    }

    return false;
} // geoPaintMeshFindUv

bool
geoPaintFrustum(const SceneRaster::ExplicitCamera& camera,
                GfFrustum* frustum)
{
    SceneRaster::CameraArgs args;
    args.explicitCamera = camera;
    args.width = 1;
    args.height = 1;
    std::string error;

    return SceneRaster::cameraFrustum(UsdStageRefPtr(), args, frustum, &error);
}

GeoPaintProjector::GeoPaintProjector(const GfFrustum& frustum)
    : _view(frustum.ComputeViewMatrix())
    , _viewProjection(frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix())
    , _eye(frustum.GetPosition())
    , _back(-frustum.ComputeViewDirection())
    , _perspective(frustum.GetProjectionType() == GfFrustum::Perspective)
{
}

bool
GeoPaintProjector::project(const GfVec3d& world,
                           double* u,
                           double* v) const
{
    const GfVec4d p(world[0], world[1], world[2], 1.);
    const double depth = -(p * _view)[2];
    if (!(depth > 0.)) {
        return false;
    }
    const GfVec4d clip = p * _viewProjection;
    if (!(clip[3] > 0.)) {
        return false;
    }
    *u = 0.5 * (clip[0] / clip[3] + 1.);
    *v = 0.5 * (clip[1] / clip[3] + 1.);

    return true;
}

GfVec3d
GeoPaintProjector::towardCamera(const GfVec3d& world) const
{
    return _perspective ? (_eye - world) : _back;
}

NATRON_NAMESPACE_EXIT
