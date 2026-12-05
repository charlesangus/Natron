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

#include "SceneTriangleBvh.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <tuple>

#include <QtConcurrentRun> // QtCore on Qt4, QtConcurrent on Qt5

#include "Engine/ContentHasher.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"

NATRON_NAMESPACE_ENTER

struct SceneTriangleBvh::Tree {
    // A leaf when count > 0; an inner node's children are first and first + 1.
    struct Node {
        float lo[3];
        float hi[3];
        int first = 0;
        int count = 0;
    };

    std::vector<Node> nodes;
    std::vector<int> items;
};

namespace {
const int kBinCount = 16;
const int kMinLeafSize = 2;
const int kMaxLeafSize = 8;

struct BuildBox {
    float lo[3];
    float hi[3];
    float centroid[3];
};

BuildBox
makeBox(const PXR_NS::GfVec3f& a,
        const PXR_NS::GfVec3f& b,
        const PXR_NS::GfVec3f& c)
{
    BuildBox box;

    for (int i = 0; i < 3; ++i) {
        box.lo[i] = std::min(a[i], std::min(b[i], c[i]));
        box.hi[i] = std::max(a[i], std::max(b[i], c[i]));
        box.centroid[i] = 0.5f * (box.lo[i] + box.hi[i]);
    }

    return box;
}

struct Bounds {
    float lo[3] = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
    float hi[3] = { -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max() };

    void grow(const float* l,
              const float* h)
    {
        for (int i = 0; i < 3; ++i) {
            lo[i] = std::min(lo[i], l[i]);
            hi[i] = std::max(hi[i], h[i]);
        }
    }

    // Half the surface area; zero for an empty box.
    double area() const
    {
        if (lo[0] > hi[0]) {
            return 0.;
        }
        const double dx = (double)hi[0] - lo[0];
        const double dy = (double)hi[1] - lo[1];
        const double dz = (double)hi[2] - lo[2];

        return dx * dy + dy * dz + dz * dx;
    }
};

int
getBin(float centroid,
       float lo,
       double scale)
{
    return std::min(kBinCount - 1, std::max(0, (int)((centroid - lo) * scale)));
}

bool
buildTree(const std::vector<BuildBox>& boxes,
          const std::atomic<bool>* stop,
          SceneTriangleBvh::Tree* tree)
{
    typedef SceneTriangleBvh::Tree::Node Node;
    const int n = (int)boxes.size();

    tree->items.resize(n);
    std::iota(tree->items.begin(), tree->items.end(), 0);
    tree->nodes.clear();
    tree->nodes.reserve(std::max(1, 2 * n / kMinLeafSize));
    tree->nodes.push_back(Node());
    if (n == 0) {
        for (int i = 0; i < 3; ++i) {
            tree->nodes[0].lo[i] = 1.f;
            tree->nodes[0].hi[i] = -1.f;
        }

        return true;
    }

    struct Task {
        int node;
        int first;
        int count;
    };
    // Explicit, since unbalanced splits could nest deeper than the thread's stack allows.
    std::vector<Task> tasks;
    tasks.push_back(Task { 0, 0, n });
    int* items = tree->items.data();
    while (!tasks.empty()) {
        if (stop && stop->load(std::memory_order_relaxed)) {
            return false;
        }
        const Task task = tasks.back();
        tasks.pop_back();

        Bounds bounds;
        Bounds centroids;
        for (int i = task.first; i < task.first + task.count; ++i) {
            const BuildBox& box = boxes[items[i]];
            bounds.grow(box.lo, box.hi);
            centroids.grow(box.centroid, box.centroid);
        }
        for (int i = 0; i < 3; ++i) {
            tree->nodes[task.node].lo[i] = bounds.lo[i];
            tree->nodes[task.node].hi[i] = bounds.hi[i];
        }
        if (task.count <= kMinLeafSize) {
            tree->nodes[task.node].first = task.first;
            tree->nodes[task.node].count = task.count;
            continue;
        }

        double bestCost = std::numeric_limits<double>::max();
        int bestAxis = -1;
        int bestSplit = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const double extent = (double)centroids.hi[axis] - centroids.lo[axis];
            if (!(extent > 0.)) {
                continue;
            }
            const double scale = kBinCount / extent;
            Bounds bins[kBinCount];
            int counts[kBinCount] = {};
            for (int i = task.first; i < task.first + task.count; ++i) {
                const BuildBox& box = boxes[items[i]];
                const int b = getBin(box.centroid[axis], centroids.lo[axis], scale);
                bins[b].grow(box.lo, box.hi);
                ++counts[b];
            }
            double rightAreas[kBinCount];
            int rightCounts[kBinCount];
            Bounds right;
            int rightCount = 0;
            for (int b = kBinCount - 1; b > 0; --b) {
                right.grow(bins[b].lo, bins[b].hi);
                rightCount += counts[b];
                rightAreas[b] = right.area();
                rightCounts[b] = rightCount;
            }
            Bounds left;
            int leftCount = 0;
            for (int split = 1; split < kBinCount; ++split) {
                left.grow(bins[split - 1].lo, bins[split - 1].hi);
                leftCount += counts[split - 1];
                if ((leftCount == 0) || (rightCounts[split] == 0)) {
                    continue;
                }
                const double cost = left.area() * leftCount + rightAreas[split] * rightCounts[split];
                if (cost < bestCost) {
                    bestCost = cost;
                    bestAxis = axis;
                    bestSplit = split;
                }
            }
        }

        const double leafCost = bounds.area() * task.count;
        if ((task.count <= kMaxLeafSize) && ((bestAxis < 0) || !(bestCost < leafCost))) {
            tree->nodes[task.node].first = task.first;
            tree->nodes[task.node].count = task.count;
            continue;
        }
        int middle = task.first;
        if (bestAxis >= 0) {
            const double scale = kBinCount / ((double)centroids.hi[bestAxis] - centroids.lo[bestAxis]);
            const float lo = centroids.lo[bestAxis];
            middle = (int)(std::partition(items + task.first, items + task.first + task.count, [&](int item) {
                               return getBin(boxes[item].centroid[bestAxis], lo, scale) < bestSplit;
                           })
                           - items);
        }
        if ((middle == task.first) || (middle == task.first + task.count)) {
            // Coincident centroids: halve by index so that leaves stay small.
            middle = task.first + task.count / 2;
        }
        const int left = (int)tree->nodes.size();
        tree->nodes.push_back(Node());
        tree->nodes.push_back(Node());
        tree->nodes[task.node].first = left;
        tree->nodes[task.node].count = 0;
        tasks.push_back(Task { left, task.first, middle - task.first });
        tasks.push_back(Task { left + 1, middle, task.first + task.count - middle });
    }

    return true;
} // buildTree

// Whether the ray enters node within [tMin, tMax]; NaN from a ray on a slab plane passes.
bool
hitNode(const SceneTriangleBvh::Tree::Node& node,
        const PXR_NS::GfVec3d& origin,
        const PXR_NS::GfVec3d& inverse,
        double tMin,
        double tMax)
{
    double t0 = tMin;
    double t1 = tMax;

    for (int a = 0; a < 3; ++a) {
        double tl = ((double)node.lo[a] - origin[a]) * inverse[a];
        double th = ((double)node.hi[a] - origin[a]) * inverse[a];
        if (tl > th) {
            std::swap(tl, th);
        }
        if (tl > t0) {
            t0 = tl;
        }
        if (th < t1) {
            t1 = th;
        }
    }

    // Widened by a few ulps so that a box as flat as its triangle is not missed.
    return t0 <= t1 * (1. + 1e-12) + 1e-300;
}

bool
containsUv(const SceneTriangleBvh::Tree::Node& node,
           const PXR_NS::GfVec2d& uv,
           double tolerance)
{
    return (uv[0] >= (double)node.lo[0] - tolerance) && (uv[0] <= (double)node.hi[0] + tolerance)
        && (uv[1] >= (double)node.lo[1] - tolerance) && (uv[1] <= (double)node.hi[1] + tolerance);
}

PXR_NS::GfVec3d
toVec3d(const PXR_NS::GfVec3f& p)
{
    return PXR_NS::GfVec3d(p[0], p[1], p[2]);
}

double
cross2(const PXR_NS::GfVec2d& a,
       const PXR_NS::GfVec2d& b)
{
    return a[0] * b[1] - a[1] * b[0];
}
} // anonymous namespace

SceneTriangleBvh::SceneTriangleBvh()
    : _world(new Tree)
    , _uvTree(new Tree)
{
}

SceneTriangleBvh::~SceneTriangleBvh()
{
}

SceneTriangleBvhConstPtr
SceneTriangleBvh::build(const std::vector<Mesh>& meshes,
                        const std::atomic<bool>* stop)
{
    std::shared_ptr<SceneTriangleBvh> bvh = std::make_shared<SceneTriangleBvh>();
    std::vector<char> triangleHasUv;
    bool anyUv = false;

    std::size_t triangleCount = 0;
    for (const Mesh& mesh : meshes) {
        for (int count : mesh.faceVertexCounts) {
            triangleCount += (count >= 3) ? (std::size_t)(count - 2) : 0;
        }
    }
    bvh->_points.reserve(3 * triangleCount);
    bvh->_uvs.reserve(3 * triangleCount);
    bvh->_trianglePrims.reserve(triangleCount);
    bvh->_triangleFaces.reserve(triangleCount);
    triangleHasUv.reserve(triangleCount);

    for (std::size_t m = 0; m < meshes.size(); ++m) {
        if (stop && stop->load(std::memory_order_relaxed)) {
            return SceneTriangleBvhConstPtr();
        }
        const Mesh& mesh = meshes[m];
        bvh->_prims.push_back(mesh.path);
        const int pointCount = (int)mesh.points.size();
        const std::size_t indexCount = mesh.faceVertexIndices.size();
        const std::size_t faceCount = mesh.faceVertexCounts.size();
        std::size_t uvsNeeded = 0;
        switch (mesh.uvInterpolation) {
        case eUvInterpolationConstant:
            uvsNeeded = 1;
            break;
        case eUvInterpolationUniform:
            uvsNeeded = faceCount;
            break;
        case eUvInterpolationVertex:
            uvsNeeded = (std::size_t)pointCount;
            break;
        case eUvInterpolationFaceVarying:
            uvsNeeded = indexCount;
            break;
        case eUvInterpolationNone:
            break;
        }
        const bool hasUv = (mesh.uvInterpolation != eUvInterpolationNone) && (mesh.uvs.size() >= uvsNeeded);
        anyUv = anyUv || hasUv;

        std::size_t offset = 0;
        for (std::size_t face = 0; face < faceCount; ++face) {
            const int count = mesh.faceVertexCounts[face];
            if ((count < 0) || (offset + (std::size_t)count > indexCount)) {
                break;
            }
            const std::size_t start = offset;
            offset += (std::size_t)count;
            if (count < 3) {
                continue;
            }
            bool valid = true;
            for (std::size_t k = start; k < offset; ++k) {
                const int index = mesh.faceVertexIndices[k];
                valid = valid && (index >= 0) && (index < pointCount);
            }
            if (!valid) {
                continue;
            }
            const auto uvAt = [&](std::size_t corner) {
                switch (mesh.uvInterpolation) {
                case eUvInterpolationConstant:
                    return mesh.uvs[0];
                case eUvInterpolationUniform:
                    return mesh.uvs[face];
                case eUvInterpolationVertex:
                    return mesh.uvs[mesh.faceVertexIndices[corner]];
                case eUvInterpolationFaceVarying:
                    return mesh.uvs[corner];
                case eUvInterpolationNone:
                    break;
                }

                return PXR_NS::GfVec2f(0.f);
            };
            for (int k = 1; k + 1 < count; ++k) {
                const std::size_t a = start;
                std::size_t b = start + (std::size_t)k;
                std::size_t c = b + 1;
                if (mesh.flipped) {
                    std::swap(b, c);
                }
                for (std::size_t corner : { a, b, c }) {
                    bvh->_points.push_back(mesh.points[mesh.faceVertexIndices[corner]]);
                    bvh->_uvs.push_back(hasUv ? uvAt(corner) : PXR_NS::GfVec2f(0.f));
                }
                bvh->_trianglePrims.push_back((int)m);
                bvh->_triangleFaces.push_back((int)face);
                triangleHasUv.push_back(hasUv ? 1 : 0);
            }
        }
    }

    const std::size_t triangles = bvh->_trianglePrims.size();
    std::vector<BuildBox> boxes(triangles);
    for (std::size_t t = 0; t < triangles; ++t) {
        boxes[t] = makeBox(bvh->_points[3 * t], bvh->_points[3 * t + 1], bvh->_points[3 * t + 2]);
    }
    if (!buildTree(boxes, stop, bvh->_world.get())) {
        return SceneTriangleBvhConstPtr();
    }

    boxes.clear();
    std::vector<int> uvTriangles;
    if (anyUv) {
        for (std::size_t t = 0; t < triangles; ++t) {
            if (triangleHasUv[t]) {
                const PXR_NS::GfVec2f* uv = &bvh->_uvs[3 * t];
                boxes.push_back(makeBox(PXR_NS::GfVec3f(uv[0][0], uv[0][1], 0.f), PXR_NS::GfVec3f(uv[1][0], uv[1][1], 0.f), PXR_NS::GfVec3f(uv[2][0], uv[2][1], 0.f)));
                uvTriangles.push_back((int)t);
            }
        }
    } else {
        bvh->_uvs.clear();
    }
    if (!buildTree(boxes, stop, bvh->_uvTree.get())) {
        return SceneTriangleBvhConstPtr();
    }
    for (int& item : bvh->_uvTree->items) {
        item = uvTriangles[item];
    }

    return bvh;
} // SceneTriangleBvh::build

SceneTriangleBvhConstPtr
SceneTriangleBvh::buildFromStage(const PXR_NS::UsdStageRefPtr& stage,
                                 const std::vector<PXR_NS::SdfPath>& prims,
                                 PXR_NS::UsdTimeCode time,
                                 const std::string& uvPrimvar,
                                 const std::atomic<bool>* stop)
{
    if (!stage) {
        return SceneTriangleBvhConstPtr();
    }
    const std::vector<Mesh> meshes = meshesFromStage(stage, prims, time, uvPrimvar, stop);
    if (stop && stop->load(std::memory_order_relaxed)) {
        return SceneTriangleBvhConstPtr();
    }

    return build(meshes, stop);
}

std::vector<SceneTriangleBvh::Mesh>
SceneTriangleBvh::meshesFromStage(const PXR_NS::UsdStageRefPtr& stage,
                                  const std::vector<PXR_NS::SdfPath>& prims,
                                  PXR_NS::UsdTimeCode time,
                                  const std::string& uvPrimvar,
                                  const std::atomic<bool>* stop)
{
    if (!stage) {
        return std::vector<Mesh>();
    }
    PXR_NS::UsdGeomXformCache xforms(time);
    const PXR_NS::TfToken uvName = uvPrimvar.empty() ? PXR_NS::TfToken() : PXR_NS::TfToken(uvPrimvar);
    std::vector<Mesh> meshes(prims.size());

    for (std::size_t i = 0; i < prims.size(); ++i) {
        if (stop && stop->load(std::memory_order_relaxed)) {
            return meshes;
        }
        Mesh& mesh = meshes[i];
        mesh.path = prims[i];
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(prims[i]);
        const PXR_NS::UsdGeomMesh geometry(prim);
        if (!geometry) {
            continue;
        }
        PXR_NS::VtVec3fArray points;
        if (!geometry.GetPointsAttr().Get(&points, time) || !geometry.GetFaceVertexCountsAttr().Get(&mesh.faceVertexCounts, time)
            || !geometry.GetFaceVertexIndicesAttr().Get(&mesh.faceVertexIndices, time)) {
            continue;
        }
        const PXR_NS::GfMatrix4d world = xforms.GetLocalToWorldTransform(prim);
        mesh.points.resize(points.size());
        PXR_NS::GfVec3f* placed = mesh.points.data();
        for (std::size_t p = 0; p < points.size(); ++p) {
            placed[p] = PXR_NS::GfVec3f(world.Transform(toVec3d(points[p])));
        }
        PXR_NS::TfToken orientation;
        geometry.GetOrientationAttr().Get(&orientation, time);
        mesh.flipped = (orientation == PXR_NS::UsdGeomTokens->leftHanded) != (world.GetDeterminant3() < 0.);

        if (uvName.IsEmpty()) {
            continue;
        }
        const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(uvName);
        if (!primvar || !primvar.HasValue()) {
            continue;
        }
        if (!primvar.ComputeFlattened(&mesh.uvs, time)) {
            PXR_NS::VtVec2dArray doubles;
            if (!primvar.ComputeFlattened(&doubles, time)) {
                continue;
            }
            mesh.uvs.resize(doubles.size());
            PXR_NS::GfVec2f* uvs = mesh.uvs.data();
            for (std::size_t k = 0; k < doubles.size(); ++k) {
                uvs[k] = PXR_NS::GfVec2f(doubles[k]);
            }
        }
        const PXR_NS::TfToken interpolation = primvar.GetInterpolation();
        if (interpolation == PXR_NS::UsdGeomTokens->faceVarying) {
            mesh.uvInterpolation = eUvInterpolationFaceVarying;
        } else if ((interpolation == PXR_NS::UsdGeomTokens->vertex) || (interpolation == PXR_NS::UsdGeomTokens->varying)) {
            mesh.uvInterpolation = eUvInterpolationVertex;
        } else if (interpolation == PXR_NS::UsdGeomTokens->uniform) {
            mesh.uvInterpolation = eUvInterpolationUniform;
        } else if (interpolation == PXR_NS::UsdGeomTokens->constant) {
            mesh.uvInterpolation = eUvInterpolationConstant;
        }
    }

    return meshes;
} // SceneTriangleBvh::meshesFromStage

U64
SceneTriangleBvh::digest(const std::vector<Mesh>& meshes)
{
    ContentHasher h;

    h.appendU64(meshes.size());
    for (const Mesh& mesh : meshes) {
        h.appendString(mesh.path.GetString());
        h.appendU64(mesh.points.size());
        h.appendBytes(mesh.points.cdata(), mesh.points.size() * sizeof(PXR_NS::GfVec3f));
        h.appendU64(mesh.faceVertexCounts.size());
        h.appendBytes(mesh.faceVertexCounts.cdata(), mesh.faceVertexCounts.size() * sizeof(int));
        h.appendU64(mesh.faceVertexIndices.size());
        h.appendBytes(mesh.faceVertexIndices.cdata(), mesh.faceVertexIndices.size() * sizeof(int));
        h.appendBool(mesh.flipped);
        h.appendU64(mesh.uvs.size());
        h.appendBytes(mesh.uvs.cdata(), mesh.uvs.size() * sizeof(PXR_NS::GfVec2f));
        h.appendU64((U64)mesh.uvInterpolation);
    }

    return h.finalize();
}

const std::vector<PXR_NS::SdfPath>&
SceneTriangleBvh::getPrims() const
{
    return _prims;
}

std::size_t
SceneTriangleBvh::getTriangleCount() const
{
    return _trianglePrims.size();
}

bool
SceneTriangleBvh::hasUvs() const
{
    return !_uvTree->items.empty();
}

std::vector<SceneTriangleBvh::Hit>
SceneTriangleBvh::intersect(const PXR_NS::GfVec3d& origin,
                            const PXR_NS::GfVec3d& dir,
                            double tMax,
                            CullEnum cull) const
{
    std::vector<Hit> hits;
    if (_world->items.empty()) {
        return hits;
    }
    const PXR_NS::GfVec3d inverse(1. / dir[0], 1. / dir[1], 1. / dir[2]);
    std::vector<int> stack;
    stack.reserve(64);
    stack.push_back(0);
    while (!stack.empty()) {
        const Tree::Node& node = _world->nodes[stack.back()];
        stack.pop_back();
        if (!hitNode(node, origin, inverse, 0., tMax)) {
            continue;
        }
        if (node.count == 0) {
            stack.push_back(node.first);
            stack.push_back(node.first + 1);
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i) {
            const int triangle = _world->items[i];
            const PXR_NS::GfVec3d p0 = toVec3d(_points[3 * triangle]);
            const PXR_NS::GfVec3d e1 = toVec3d(_points[3 * triangle + 1]) - p0;
            const PXR_NS::GfVec3d e2 = toVec3d(_points[3 * triangle + 2]) - p0;
            const PXR_NS::GfVec3d p = PXR_NS::GfCross(dir, e2);
            const double det = PXR_NS::GfDot(e1, p);
            const bool front = det > 0.;
            if ((det == 0.) || ((cull == eCullBack) && !front) || ((cull == eCullFront) && front)) {
                continue;
            }
            const double inverseDet = 1. / det;
            const PXR_NS::GfVec3d s = origin - p0;
            const double u = PXR_NS::GfDot(s, p) * inverseDet;
            if ((u < 0.) || (u > 1.)) {
                continue;
            }
            const PXR_NS::GfVec3d q = PXR_NS::GfCross(s, e1);
            const double v = PXR_NS::GfDot(dir, q) * inverseDet;
            if ((v < 0.) || (u + v > 1.)) {
                continue;
            }
            const double t = PXR_NS::GfDot(e2, q) * inverseDet;
            if ((t < 0.) || (t > tMax)) {
                continue;
            }
            Hit hit;
            hit.t = t;
            hit.prim = _trianglePrims[triangle];
            hit.face = _triangleFaces[triangle];
            hit.triangle = triangle;
            hit.barycentrics = PXR_NS::GfVec2d(u, v);
            hit.position = origin + t * dir;
            hit.frontFacing = front;
            hits.push_back(hit);
        }
    }
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.t < b.t; });

    return hits;
} // SceneTriangleBvh::intersect

bool
SceneTriangleBvh::occluded(const PXR_NS::GfVec3d& from,
                           const PXR_NS::GfVec3d& to,
                           double epsilon) const
{
    const PXR_NS::GfVec3d dir = to - from;
    const std::vector<Hit> hits = intersect(from, dir, 1. - epsilon, eCullNone);

    for (const Hit& hit : hits) {
        if (hit.t > epsilon) {
            return true;
        }
    }

    return false;
}

std::vector<SceneTriangleBvh::UvHit>
SceneTriangleBvh::pointInUv(const PXR_NS::GfVec2d& uv) const
{
    const double tolerance = 1e-9;
    std::vector<UvHit> hits;

    if (_uvTree->items.empty()) {
        return hits;
    }
    std::vector<int> stack;
    stack.reserve(64);
    stack.push_back(0);
    while (!stack.empty()) {
        const Tree::Node& node = _uvTree->nodes[stack.back()];
        stack.pop_back();
        if (!containsUv(node, uv, tolerance)) {
            continue;
        }
        if (node.count == 0) {
            stack.push_back(node.first);
            stack.push_back(node.first + 1);
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i) {
            const int triangle = _uvTree->items[i];
            const PXR_NS::GfVec2d a(_uvs[3 * triangle]);
            const PXR_NS::GfVec2d e1 = PXR_NS::GfVec2d(_uvs[3 * triangle + 1]) - a;
            const PXR_NS::GfVec2d e2 = PXR_NS::GfVec2d(_uvs[3 * triangle + 2]) - a;
            const double area = cross2(e1, e2);
            if (area == 0.) {
                continue;
            }
            const PXR_NS::GfVec2d d = uv - a;
            const double s = cross2(d, e2) / area;
            const double t = cross2(e1, d) / area;
            if ((s < -tolerance) || (t < -tolerance) || (s + t > 1. + tolerance)) {
                continue;
            }
            UvHit hit;
            hit.prim = _trianglePrims[triangle];
            hit.face = _triangleFaces[triangle];
            hit.triangle = triangle;
            hit.barycentrics = PXR_NS::GfVec2d(s, t);
            hit.position = getPosition(triangle, hit.barycentrics);
            hits.push_back(hit);
        }
    }

    return hits;
} // SceneTriangleBvh::pointInUv

PXR_NS::GfVec3d
SceneTriangleBvh::getPosition(int triangle,
                              const PXR_NS::GfVec2d& barycentrics) const
{
    const PXR_NS::GfVec3d a = toVec3d(_points[3 * triangle]);

    return a + barycentrics[0] * (toVec3d(_points[3 * triangle + 1]) - a) + barycentrics[1] * (toVec3d(_points[3 * triangle + 2]) - a);
}

PXR_NS::GfVec2d
SceneTriangleBvh::getUv(int triangle,
                        const PXR_NS::GfVec2d& barycentrics) const
{
    if (_uvs.empty()) {
        return PXR_NS::GfVec2d(0.);
    }
    const PXR_NS::GfVec2d a(_uvs[3 * triangle]);

    return a + barycentrics[0] * (PXR_NS::GfVec2d(_uvs[3 * triangle + 1]) - a) + barycentrics[1] * (PXR_NS::GfVec2d(_uvs[3 * triangle + 2]) - a);
}

namespace SceneTriangleBvhCache {
namespace {
    const std::size_t kCacheCapacity = 16;

    typedef std::tuple<U64, U64, double, std::string, std::vector<PXR_NS::SdfPath>> Key;

    struct Entry {
        SceneTriangleBvhConstPtr bvh;
        // Of the meshes bvh was built over, 0 until it is.
        U64 digest = 0;
        bool building = true;
        std::shared_ptr<std::atomic<bool>> stop;
        std::vector<std::function<void()>> waiting;
        U64 lastUse = 0;
    };

    struct Cache {
        std::mutex mutex;
        std::condition_variable idle;
        std::map<Key, Entry> entries;
        int running = 0;
        U64 clock = 0;
    };

    Cache&
    cache()
    {
        static Cache instance;

        return instance;
    }

    // Drops the least recently used finished entries past the capacity. Called with the mutex held.
    void
    evict(Cache& c)
    {
        while (c.entries.size() > kCacheCapacity) {
            std::map<Key, Entry>::iterator oldest = c.entries.end();
            for (std::map<Key, Entry>::iterator it = c.entries.begin(); it != c.entries.end(); ++it) {
                if (!it->second.building && ((oldest == c.entries.end()) || (it->second.lastUse < oldest->second.lastUse))) {
                    oldest = it;
                }
            }
            if (oldest == c.entries.end()) {
                return;
            }
            c.entries.erase(oldest);
        }
    }

    bool
    sameLineage(const Key& a,
                const Key& b)
    {
        return (std::get<1>(a) == std::get<1>(b)) && (std::get<3>(a) == std::get<3>(b)) && (std::get<4>(a) == std::get<4>(b));
    }

    // A finished hierarchy built over meshes of digest. Called with the mutex held.
    SceneTriangleBvhConstPtr
    findBuilt(const Cache& c,
              U64 digest)
    {
        for (const std::pair<const Key, Entry>& entry : c.entries) {
            if (!entry.second.building && entry.second.bvh && (entry.second.digest == digest)) {
                return entry.second.bvh;
            }
        }

        return SceneTriangleBvhConstPtr();
    }

    void
    runBuild(const Key& key,
             const ScenePayload& payload,
             const SceneLoadSetPtr& loadSet,
             PXR_NS::UsdTimeCode time,
             const std::shared_ptr<std::atomic<bool>>& stop)
    {
        Cache& c = cache();
        SceneTriangleBvhConstPtr bvh;
        U64 digest = 0;
        if (!stop->load()) {
            std::vector<SceneTriangleBvh::Mesh> meshes;
            {
                std::string error;
                SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, loadSet, &error);
                const PXR_NS::UsdStageRefPtr stage = lease.getStage();
                if (stage) {
                    meshes = SceneTriangleBvh::meshesFromStage(stage, std::get<4>(key), time, std::get<3>(key), stop.get());
                }
            }
            if (!stop->load()) {
                digest = SceneTriangleBvh::digest(meshes);
                {
                    std::lock_guard<std::mutex> lock(c.mutex);
                    bvh = findBuilt(c, digest);
                }
                if (!bvh) {
                    bvh = SceneTriangleBvh::build(meshes, stop.get());
                }
            }
        }

        std::vector<std::function<void()>> waiting;
        {
            std::lock_guard<std::mutex> lock(c.mutex);
            std::map<Key, Entry>::iterator found = c.entries.find(key);
            if ((found != c.entries.end()) && (found->second.stop == stop)) {
                found->second.bvh = bvh;
                found->second.digest = bvh ? digest : 0;
                found->second.building = false;
                waiting.swap(found->second.waiting);
                evict(c);
            }
            --c.running;
        }
        c.idle.notify_all();
        for (const std::function<void()>& ready : waiting) {
            if (ready) {
                ready();
            }
        }
    }
} // anonymous namespace

SceneTriangleBvhConstPtr
get(const ScenePayload& payload,
    const SceneLoadSetPtr& loadSet,
    PXR_NS::UsdTimeCode time,
    const std::vector<PXR_NS::SdfPath>& prims,
    const std::string& uvPrimvar,
    const std::function<void()>& onReady,
    bool* building)
{
    if (building) {
        *building = true;
    }
    const Key key(payload.getContentHash(), loadSet ? loadSet->getHash() : 0, time.GetValue(), uvPrimvar, prims);
    Cache& c = cache();
    std::shared_ptr<std::atomic<bool>> stop;
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        std::map<Key, Entry>::iterator found = c.entries.find(key);
        if (found != c.entries.end()) {
            found->second.lastUse = ++c.clock;
            if (!found->second.building) {
                if (building) {
                    *building = false;
                }

                return found->second.bvh;
            }
            if (onReady) {
                found->second.waiting.push_back(onReady);
            }

            return SceneTriangleBvhConstPtr();
        }
        // Scrubbing or editing asks for a new key at every step: only the latest one is built.
        std::vector<std::function<void()>> superseded;
        for (std::map<Key, Entry>::iterator it = c.entries.begin(); it != c.entries.end();) {
            if (it->second.building && sameLineage(it->first, key)) {
                it->second.stop->store(true);
                superseded.insert(superseded.end(), it->second.waiting.begin(), it->second.waiting.end());
                it = c.entries.erase(it);
            } else {
                ++it;
            }
        }
        Entry& entry = c.entries[key];
        entry.lastUse = ++c.clock;
        entry.stop = std::make_shared<std::atomic<bool>>(false);
        entry.waiting.swap(superseded);
        if (onReady) {
            entry.waiting.push_back(onReady);
        }
        stop = entry.stop;
        ++c.running;
        evict(c);
    }
    (void)QtConcurrent::run([key, payload, loadSet, time, stop]() { runBuild(key, payload, loadSet, time, stop); });

    return SceneTriangleBvhConstPtr();
}

bool
waitForBuilds(int timeoutMs)
{
    Cache& c = cache();
    std::unique_lock<std::mutex> lock(c.mutex);

    return c.idle.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&c]() { return c.running == 0; });
}

void
clear()
{
    Cache& c = cache();
    std::lock_guard<std::mutex> lock(c.mutex);

    for (std::pair<const Key, Entry>& entry : c.entries) {
        if (entry.second.stop) {
            entry.second.stop->store(true);
        }
    }
    c.entries.clear();
}
} // namespace SceneTriangleBvhCache

NATRON_NAMESPACE_EXIT
