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

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoOpenVDBTools.h"

#include <openvdb/tools/LevelSetSphere.h>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/Geo/GeoVDBDisplayMesh.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/VDBCombine.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.05;
constexpr double kRadius = 1.;

openvdb::FloatGrid::Ptr
sphere(double radius = kRadius)
{
    return openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(float(radius), openvdb::Vec3f(0.f, 0.f, 0.f), float(kVoxel));
}

openvdb::FloatGrid::Ptr
fogSphere()
{
    openvdb::FloatGrid::Ptr grid = sphere();
    openvdb::tools::sdfToFogVolume(*grid);

    return grid;
}

GeoVDBGridConstPtr
wrap(const openvdb::GridBase::Ptr& grid)
{
    return std::make_shared<const GeoVDBGrid>(grid);
}

// Waits for the mesher to land @p count meshes in all, up to ten seconds.
bool
waitLanded(GeoVDBDisplayMesher& mesher,
           U64 count)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < end) {
        if ((mesher.getLandedCount() >= count) && mesher.isIdle()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    return false;
}

// The grid VDB From Polygons builds for a closed sphere of radius kRadius centred on x = centreX.
GeoVDBGridBaseConstPtr
polygonSphereSdf(double centreX)
{
    geoInitializeOpenVDB();
    GeoShapeParams shapeParams;
    shapeParams.shape = eGeoShapeSphere;
    shapeParams.sphereRadius = kRadius;
    shapeParams.sphereRows = 64;
    shapeParams.sphereColumns = 64;
    GeoDetailBuilder shapeBuilder;
    buildGeoShape(shapeParams, shapeBuilder);
    const GeoDetail shape = shapeBuilder.finish();

    GeoDetailBuilder moved(shape);
    shape.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const std::array<double, 3> p = shape.pointPosition(point);
        moved.setPointPosition(point, p[0] + centreX, p[1], p[2]);
    });
    const GeoDetail source = moved.finish();

    GeoPolygonsToSdfParams params;
    params.voxelSize = kVoxel;
    params.fillInterior = true;
    GeoVDBConvertResult result;
    std::string error;
    EXPECT_TRUE(geoPolygonsToSdf(source, params, &result, &error)) << error;
    if (result.grids.empty()) {
        return GeoVDBGridBaseConstPtr();
    }

    return result.grids[0].grid;
}

GeoDetail
detailOf(const GeoVDBGridBaseConstPtr& grid)
{
    GeoDetailBuilder b;
    geoAppendVDB(b, grid, "surface");

    return b.finish();
}

// The grid VDB Combine leaves under the name "surface" after combining A with B.
GeoVDBGridBaseConstPtr
combined(VDBCombineOperationEnum operation)
{
    VDBCombineParams params;
    params.operation = operation;
    const GeoDetail bDetail = detailOf(polygonSphereSdf(0.8));
    GeoDetailBuilder builder(detailOf(polygonSphereSdf(0.)));
    std::string error;
    EXPECT_TRUE(VDBCombine::apply(builder, params, &bDetail, nullptr, &error)) << error;
    const GeoDetail out = builder.finish();
    GeoVDBGridBaseConstPtr found;
    out.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!found && (out.primitiveType(prim) == eGeoPrimitiveVDB) && (geoVDBName(out, prim) == "surface")) {
            found = geoVDBGrid(out, prim);
        }
    });

    return found;
}

// The viewer's mesh of @p grid against the mesh VDB Convert makes of it, the viewer at its default adaptivity.
void
expectViewerMatchesConvert(const openvdb::GridBase& grid)
{
    GeoVDBDisplayMesh viewer;
    ASSERT_TRUE(geoMeshVDBForDisplay(grid, kGeoVDBDisplayAdaptivity, &viewer));
    ASSERT_FALSE(viewer.faceVertexCounts.empty());

    GeoDetailBuilder out;
    std::string error;
    ASSERT_TRUE(geoSdfToPolygons(grid, GeoSdfToPolygonsParams(), nullptr, out, &error)) << error;
    const GeoDetail convert = out.finish();
    ASSERT_GT(convert.primitiveCount(), GeoIndex(0));

    EXPECT_EQ(viewer.points.size() / 3, std::size_t(convert.pointCount()));
    EXPECT_EQ(viewer.faceVertexCounts.size(), std::size_t(convert.primitiveCount()));

    const double voxel = grid.voxelSize()[0];
    std::array<double, 3> lo = { 1e30, 1e30, 1e30 };
    std::array<double, 3> hi = { -1e30, -1e30, -1e30 };
    convert.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const std::array<double, 3> p = convert.pointPosition(point);
        for (int axis = 0; axis < 3; ++axis) {
            lo[axis] = std::min(lo[axis], p[axis]);
            hi[axis] = std::max(hi[axis], p[axis]);
        }
    });
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_NEAR(viewer.bounds.min[axis], lo[axis], voxel);
        EXPECT_NEAR(viewer.bounds.max[axis], hi[axis], voxel);
    }
}

} // namespace

TEST(GeoVDBDisplayMesh, SphereSdfMeshesWithinItsRadius)
{
    openvdb::FloatGrid::Ptr grid = sphere();
    ASSERT_TRUE(geoVDBDisplaysAsSurface(*grid));
    GeoVDBDisplayMesh mesh;
    ASSERT_TRUE(geoMeshVDBForDisplay(*grid, kGeoVDBDisplayAdaptivity, &mesh));
    ASSERT_FALSE(mesh.faceVertexCounts.empty());
    ASSERT_EQ(mesh.points.size(), mesh.normals.size());
    ASSERT_EQ(mesh.points.size() % 3, std::size_t(0));
    int indexed = 0;
    for (int count : mesh.faceVertexCounts) {
        EXPECT_TRUE((count == 3) || (count == 4));
        indexed += count;
    }
    ASSERT_EQ(std::size_t(indexed), mesh.faceVertexIndices.size());
    const int pointCount = int(mesh.points.size() / 3);
    for (int index : mesh.faceVertexIndices) {
        ASSERT_GE(index, 0);
        ASSERT_LT(index, pointCount);
    }
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_NEAR(mesh.bounds.min[axis], -kRadius, 2 * kVoxel);
        EXPECT_NEAR(mesh.bounds.max[axis], kRadius, 2 * kVoxel);
    }
    // Every point lies near the sphere, its normal pointing out of it.
    int outward = 0;
    for (int i = 0; i < pointCount; ++i) {
        const double x = mesh.points[3 * i], y = mesh.points[3 * i + 1], z = mesh.points[3 * i + 2];
        const double r = std::sqrt(x * x + y * y + z * z);
        EXPECT_NEAR(r, kRadius, 2 * kVoxel);
        const double nx = mesh.normals[3 * i], ny = mesh.normals[3 * i + 1], nz = mesh.normals[3 * i + 2];
        EXPECT_NEAR(std::sqrt(nx * nx + ny * ny + nz * nz), 1., 1e-3);
        if ((x * nx + y * ny + z * nz) > 0.) {
            ++outward;
        }
    }
    EXPECT_EQ(outward, pointCount);
    EXPECT_GT(mesh.getSizeInBytes(), std::size_t(0));
}

TEST(GeoVDBDisplayMesh, CoarserAdaptivityMakesFewerPolygons)
{
    openvdb::FloatGrid::Ptr grid = sphere();
    GeoVDBDisplayMesh fine, coarse;
    ASSERT_TRUE(geoMeshVDBForDisplay(*grid, 0., &fine));
    ASSERT_TRUE(geoMeshVDBForDisplay(*grid, 1., &coarse));
    EXPECT_LT(coarse.faceVertexCounts.size(), fine.faceVertexCounts.size());
}

TEST(GeoVDBDisplayMesh, FogAndOtherGridsAreNotMeshed)
{
    openvdb::FloatGrid::Ptr fog = fogSphere();
    EXPECT_TRUE(geoVDBIsFogVolume(*fog));
    EXPECT_FALSE(geoVDBDisplaysAsSurface(*fog));
    GeoVDBDisplayMesh mesh;
    EXPECT_FALSE(geoMeshVDBForDisplay(*fog, kGeoVDBDisplayAdaptivity, &mesh));
    EXPECT_TRUE(mesh.faceVertexCounts.empty());
    EXPECT_TRUE(mesh.points.empty());

    openvdb::Vec3SGrid::Ptr vectors = openvdb::Vec3SGrid::create();
    vectors->setGridClass(openvdb::GRID_LEVEL_SET);
    EXPECT_FALSE(geoVDBDisplaysAsSurface(*vectors));

    openvdb::FloatGrid::Ptr unknown = sphere();
    unknown->setGridClass(openvdb::GRID_UNKNOWN);
    EXPECT_FALSE(geoVDBDisplaysAsSurface(*unknown));
    EXPECT_FALSE(geoVDBIsFogVolume(*unknown));

    // The mesher takes no request for a fog volume.
    GeoVDBDisplayMesher mesher;
    mesher.request({ GeoVDBDisplayMesher::Request { wrap(fog), kGeoVDBDisplayAdaptivity } });
    EXPECT_TRUE(mesher.isIdle());
    EXPECT_EQ(mesher.getLandedCount(), U64(0));
    EXPECT_EQ(mesher.cache().count(), std::size_t(0));
}

TEST(GeoVDBDisplayMesh, AdaptivityIsClamped)
{
    EXPECT_EQ(geoVDBDisplayAdaptivity(-1.), 0.);
    EXPECT_EQ(geoVDBDisplayAdaptivity(2.), 1.);
    EXPECT_EQ(geoVDBDisplayAdaptivity(0.25), 0.25);
    EXPECT_EQ(geoVDBDisplayAdaptivity(std::nan("")), kGeoVDBDisplayAdaptivity);
    EXPECT_EQ(kGeoVDBDisplayAdaptivity, 0.);
    EXPECT_EQ(geoVDBDisplayAdaptivity(kGeoVDBDisplayAdaptivity), 0.);
}

TEST(GeoVDBDisplayMesh, LargeLevelSetMeshesAtTheAdaptivityAsked)
{
    // Over ten million active voxels: a large grid meshes at the adaptivity asked, as a small one does.
    openvdb::FloatGrid::Ptr grid = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(400.f, openvdb::Vec3f(0.f, 0.f, 0.f), 1.f);
    ASSERT_GT(geoVDBActiveVoxelCount(*grid), 10000000LL);
    EXPECT_EQ(geoVDBDisplayAdaptivity(kGeoVDBDisplayAdaptivity), 0.);
    expectViewerMatchesConvert(*grid);
}

TEST(GeoVDBDisplayMesh, KeysFollowContentAndAdaptivity)
{
    openvdb::FloatGrid::Ptr grid = sphere();
    const GeoVDBGridConstPtr a = wrap(grid);
    const GeoVDBGridConstPtr same = wrap(grid->deepCopy());
    const GeoVDBGridConstPtr other = wrap(sphere(0.5));
    EXPECT_TRUE(GeoVDBDisplayMeshKey(*a, 0.1) == GeoVDBDisplayMeshKey(*same, 0.1));
    EXPECT_FALSE(GeoVDBDisplayMeshKey(*a, 0.1) == GeoVDBDisplayMeshKey(*a, 0.2));
    EXPECT_FALSE(GeoVDBDisplayMeshKey(*a, 0.1) == GeoVDBDisplayMeshKey(*other, 0.1));
    const GeoVDBDisplayMeshKey::Hash hash;
    EXPECT_EQ(hash(GeoVDBDisplayMeshKey(*a, 0.1)), hash(GeoVDBDisplayMeshKey(*same, 0.1)));
}

TEST(GeoVDBDisplayMesh, MesherCachesByContentHash)
{
    GeoVDBDisplayMesher mesher;
    std::mutex mutex;
    std::condition_variable called;
    int calls = 0;
    mesher.setListener([&]() {
        std::lock_guard<std::mutex> lock(mutex);
        ++calls;
        called.notify_all();
    });
    openvdb::FloatGrid::Ptr grid = sphere();
    const GeoVDBGridConstPtr a = wrap(grid);
    EXPECT_FALSE(mesher.find(*a, kGeoVDBDisplayAdaptivity) != nullptr);
    mesher.request({ GeoVDBDisplayMesher::Request { a, kGeoVDBDisplayAdaptivity } });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(called.wait_for(lock, std::chrono::seconds(10), [&]() { return calls > 0; }));
    }
    ASSERT_TRUE(waitLanded(mesher, 1));
    const GeoVDBDisplayMeshConstPtr mesh = mesher.find(*a, kGeoVDBDisplayAdaptivity);
    ASSERT_TRUE(mesh != nullptr);
    EXPECT_FALSE(mesh->faceVertexCounts.empty());

    // Another grid with the same content hits the same mesh, and is not meshed again.
    const GeoVDBGridConstPtr same = wrap(grid->deepCopy());
    EXPECT_TRUE(mesher.find(*same, kGeoVDBDisplayAdaptivity) == mesh);
    mesher.request({ GeoVDBDisplayMesher::Request { same, kGeoVDBDisplayAdaptivity } });
    EXPECT_TRUE(mesher.isIdle());
    EXPECT_EQ(mesher.getLandedCount(), U64(1));
    EXPECT_EQ(mesher.cache().count(), std::size_t(1));

    // Another adaptivity is another mesh.
    EXPECT_FALSE(mesher.find(*a, 0.5) != nullptr);
    mesher.request({ GeoVDBDisplayMesher::Request { a, 0.5 } });
    ASSERT_TRUE(waitLanded(mesher, 2));
    EXPECT_TRUE(mesher.find(*a, 0.5) != nullptr);
    EXPECT_EQ(mesher.cache().count(), std::size_t(2));
    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_EQ(calls, 2);
}

TEST(GeoVDBDisplayMesh, LaterRequestsReplaceEarlierOnes)
{
    GeoVDBDisplayMesher mesher;
    std::mutex mutex;
    std::condition_variable changed;
    bool started = false;
    bool released = false;
    // Holds the first mesh until the replacing request is posted, so no other mesh can start first.
    mesher.setStartHook([&]() {
        std::unique_lock<std::mutex> lock(mutex);
        if (started) {
            return;
        }
        started = true;
        changed.notify_all();
        changed.wait_for(lock, std::chrono::seconds(10), [&]() { return released; });
    });
    std::vector<GeoVDBDisplayMesher::Request> many;
    for (int i = 0; i < 8; ++i) {
        many.push_back(GeoVDBDisplayMesher::Request { wrap(sphere(0.5 + 0.1 * i)), 0. });
    }
    mesher.request(many);
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(10), [&]() { return started; }));
    }
    const GeoVDBGridConstPtr last = wrap(sphere(2.));
    mesher.request({ GeoVDBDisplayMesher::Request { last, 0. } });
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
    }
    changed.notify_all();
    ASSERT_TRUE(waitLanded(mesher, 1));
    EXPECT_TRUE(mesher.find(*last, 0.) != nullptr);
    // The mesh in progress is aborted by the replacing request, and the queued ones are dropped.
    for (const GeoVDBDisplayMesher::Request& r : many) {
        EXPECT_TRUE(mesher.find(*r.grid, 0.) == nullptr);
    }
    EXPECT_EQ(mesher.getLandedCount(), U64(1));
    EXPECT_EQ(mesher.cache().count(), std::size_t(1));

    // A mesher destroyed while meshing stops without waiting for the mesh.
    GeoVDBDisplayMesher busy;
    busy.request({ GeoVDBDisplayMesher::Request { wrap(sphere(3.)), 0. } });
}

TEST(GeoVDBDisplayMesh, RequestNamingTheMeshInProgressKeepsIt)
{
    GeoVDBDisplayMesher mesher;
    std::mutex mutex;
    std::condition_variable changed;
    bool started = false;
    bool released = false;
    mesher.setStartHook([&]() {
        std::unique_lock<std::mutex> lock(mutex);
        if (started) {
            return;
        }
        started = true;
        changed.notify_all();
        changed.wait_for(lock, std::chrono::seconds(10), [&]() { return released; });
    });
    const GeoVDBGridConstPtr first = wrap(sphere(0.5));
    const GeoVDBGridConstPtr second = wrap(sphere(1.));
    mesher.request({ GeoVDBDisplayMesher::Request { first, 0. } });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(10), [&]() { return started; }));
    }
    // The first request leaves the mesh in progress out, the second names it again before the worker looks.
    mesher.request({ GeoVDBDisplayMesher::Request { second, 0. } });
    mesher.request({ GeoVDBDisplayMesher::Request { first, 0. } });
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
    }
    changed.notify_all();
    ASSERT_TRUE(waitLanded(mesher, 1));
    EXPECT_TRUE(mesher.find(*first, 0.) != nullptr);
    EXPECT_TRUE(mesher.find(*second, 0.) == nullptr);
    EXPECT_EQ(mesher.getLandedCount(), U64(1));
}

TEST(GeoVDBDisplayMesh, RequestNamingTheMeshInProgressAfterItsAbortWasTakenMeshesItAgain)
{
    GeoVDBDisplayMesher mesher;
    std::mutex mutex;
    std::condition_variable changed;
    bool started = false;
    bool released = false;
    bool aborted = false;
    bool settled = false;
    mesher.setStartHook([&]() {
        std::unique_lock<std::mutex> lock(mutex);
        if (started) {
            return;
        }
        started = true;
        changed.notify_all();
        changed.wait_for(lock, std::chrono::seconds(10), [&]() { return released; });
    });
    // Holds the worker once the first mesh has taken its abort, before it looks at the queue again.
    mesher.setAbortHook([&]() {
        std::unique_lock<std::mutex> lock(mutex);
        if (aborted) {
            return;
        }
        aborted = true;
        changed.notify_all();
        changed.wait_for(lock, std::chrono::seconds(10), [&]() { return settled; });
    });
    const GeoVDBGridConstPtr first = wrap(sphere(0.5));
    const GeoVDBGridConstPtr second = wrap(sphere(1.));
    mesher.request({ GeoVDBDisplayMesher::Request { first, 0. } });
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(10), [&]() { return started; }));
    }
    mesher.request({ GeoVDBDisplayMesher::Request { second, 0. } });
    {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
    }
    changed.notify_all();
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(10), [&]() { return aborted; }));
    }
    // The first mesh is still the one in progress, its abort already taken.
    EXPECT_FALSE(mesher.isIdle());
    mesher.request({ GeoVDBDisplayMesher::Request { first, 0. } });
    {
        std::lock_guard<std::mutex> lock(mutex);
        settled = true;
    }
    changed.notify_all();
    ASSERT_TRUE(waitLanded(mesher, 1));
    EXPECT_TRUE(mesher.find(*first, 0.) != nullptr);
    EXPECT_TRUE(mesher.find(*second, 0.) == nullptr);
    EXPECT_EQ(mesher.getLandedCount(), U64(1));
    mesher.setAbortHook(std::function<void()>());
    mesher.setStartHook(std::function<void()>());
}

TEST(GeoVDBDisplayMesh, CachePeekLeavesTheOrderOfUse)
{
    GeoVDBDisplayMesh mesh;
    ASSERT_TRUE(geoMeshVDBForDisplay(*sphere(), 0., &mesh));
    const GeoVDBDisplayMeshConstPtr shared = std::make_shared<const GeoVDBDisplayMesh>(mesh);
    // Room for two meshes, not three.
    GeoVDBDisplayMeshCache cache(shared->getSizeInBytes() * 2 + shared->getSizeInBytes() / 2);
    GeoVDBDisplayMeshKey a, b, c;
    a.hash = 1;
    b.hash = 2;
    c.hash = 3;
    cache.insert(a, shared);
    cache.insert(b, shared);
    EXPECT_TRUE(cache.peek(a) == shared);
    EXPECT_TRUE(cache.peek(c) == nullptr);
    // a is still the least recently used, so it is the one dropped.
    cache.insert(c, shared);
    EXPECT_TRUE(cache.peek(a) == nullptr);
    EXPECT_TRUE(cache.peek(b) == shared);
    EXPECT_TRUE(cache.peek(c) == shared);
}

TEST(GeoVDBDisplayMesh, CacheDropsLeastRecentlyUsedPastItsBudget)
{
    openvdb::FloatGrid::Ptr grid = sphere();
    GeoVDBDisplayMesh made;
    ASSERT_TRUE(geoMeshVDBForDisplay(*grid, 0., &made));
    const GeoVDBDisplayMeshConstPtr mesh = std::make_shared<const GeoVDBDisplayMesh>(made);
    const std::size_t size = mesh->getSizeInBytes();
    ASSERT_GT(size, std::size_t(0));

    GeoVDBDisplayMeshCache cache(size * 2 + size / 2);
    const GeoVDBGridConstPtr g = wrap(grid);
    const GeoVDBDisplayMeshKey a(*g, 0.1), b(*g, 0.2), c(*g, 0.3);
    cache.insert(a, mesh);
    cache.insert(b, mesh);
    EXPECT_EQ(cache.count(), std::size_t(2));
    // Using a makes b the least recently used.
    EXPECT_TRUE(cache.find(a) == mesh);
    cache.insert(c, mesh);
    EXPECT_EQ(cache.count(), std::size_t(2));
    EXPECT_TRUE(cache.find(a) == mesh);
    EXPECT_FALSE(cache.find(b) != nullptr);
    EXPECT_TRUE(cache.find(c) == mesh);
    EXPECT_LE(cache.getSizeInBytes(), size * 2 + size / 2);

    // The newest stays however large.
    GeoVDBDisplayMeshCache tiny(1);
    tiny.insert(a, mesh);
    EXPECT_EQ(tiny.count(), std::size_t(1));
    tiny.insert(b, mesh);
    EXPECT_EQ(tiny.count(), std::size_t(1));
    EXPECT_TRUE(tiny.find(b) == mesh);
}

TEST(GeoVDBDisplayMesh, ViewerMatchesConvertForAPolygonSphere)
{
    const GeoVDBGridBaseConstPtr grid = polygonSphereSdf(0.);
    ASSERT_NE(grid, nullptr);
    expectViewerMatchesConvert(*grid);
}

TEST(GeoVDBDisplayMesh, ViewerMatchesConvertForSdfUnion)
{
    const GeoVDBGridBaseConstPtr grid = combined(eVDBCombineOperationSdfUnion);
    ASSERT_NE(grid, nullptr);
    expectViewerMatchesConvert(*grid);
}

TEST(GeoVDBDisplayMesh, ViewerMatchesConvertForSdfIntersection)
{
    const GeoVDBGridBaseConstPtr grid = combined(eVDBCombineOperationSdfIntersection);
    ASSERT_NE(grid, nullptr);
    expectViewerMatchesConvert(*grid);
}

TEST(GeoVDBDisplayMesh, ViewerMatchesConvertForSdfDifference)
{
    const GeoVDBGridBaseConstPtr grid = combined(eVDBCombineOperationSdfDifference);
    ASSERT_NE(grid, nullptr);
    expectViewerMatchesConvert(*grid);
}
