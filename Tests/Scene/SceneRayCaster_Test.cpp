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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <cmath>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/payloads.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformable.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppManager.h"
#include "Engine/Nodes/Scene/SceneRayCaster.h"

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

namespace {

const double kTolerance = 1e-6;

typedef NATRON_NAMESPACE::SceneRayCaster Caster;

void
defineMesh(const UsdStageRefPtr& stage,
           const std::string& path,
           const VtVec3fArray& points,
           const VtIntArray& counts,
           const VtIntArray& indices)
{
    UsdGeomMesh mesh = UsdGeomMesh::Define(stage, SdfPath(path));
    mesh.CreatePointsAttr().Set(points);
    mesh.CreateFaceVertexCountsAttr().Set(counts);
    mesh.CreateFaceVertexIndicesAttr().Set(indices);
    VtVec3fArray extent;
    UsdGeomPointBased::ComputeExtent(points, &extent);
    mesh.CreateExtentAttr().Set(extent);
}

// A 20 by 20 quad in the y=0 plane, wound so that its front faces +Y.
void
defineGround(const UsdStageRefPtr& stage,
             const std::string& path)
{
    defineMesh(stage, path,
               VtVec3fArray { GfVec3f(-10.f, 0.f, -10.f), GfVec3f(-10.f, 0.f, 10.f), GfVec3f(10.f, 0.f, 10.f), GfVec3f(10.f, 0.f, -10.f) },
               VtIntArray { 4 },
               VtIntArray { 0, 1, 2, 3 });
}

VtVec3fArray
cubePoints(float half,
           const GfVec3f& center)
{
    VtVec3fArray points {
        GfVec3f(-half, -half, -half),
        GfVec3f(half, -half, -half),
        GfVec3f(half, half, -half),
        GfVec3f(-half, half, -half),
        GfVec3f(-half, -half, half),
        GfVec3f(half, -half, half),
        GfVec3f(half, half, half),
        GfVec3f(-half, half, half),
    };
    for (GfVec3f& p : points) {
        p += center;
    }

    return points;
}

// A cube whose faces all front outwards.
void
defineCube(const UsdStageRefPtr& stage,
           const std::string& path,
           float half,
           const GfVec3f& center = GfVec3f(0.f))
{
    defineMesh(stage, path, cubePoints(half, center),
               VtIntArray { 4, 4, 4, 4, 4, 4 },
               VtIntArray { 0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4, 3, 7, 6, 2, 0, 4, 7, 3, 1, 2, 6, 5 });
}

UsdGeomPointInstancer
defineCubeInstancer(const UsdStageRefPtr& stage,
                    const std::string& path,
                    const VtVec3fArray& positions)
{
    UsdGeomPointInstancer instancer = UsdGeomPointInstancer::Define(stage, SdfPath(path));
    const SdfPath prototype = SdfPath(path).AppendPath(SdfPath("Prototypes/Box"));
    defineCube(stage, prototype.GetString(), 0.5f);
    instancer.CreatePrototypesRel().SetTargets(SdfPathVector { prototype });
    instancer.CreateProtoIndicesAttr().Set(VtIntArray(positions.size(), 0));
    instancer.CreatePositionsAttr().Set(positions);

    return instancer;
}

Caster::Hit
castDown(const std::shared_ptr<const Caster>& caster,
         double x,
         double z,
         const Caster::Filter& filter = Caster::Filter())
{
    Caster::Ray ray;
    ray.origin = GfVec3d(x, 10., z);
    ray.direction = GfVec3d(0., -1., 0.);

    return caster->intersect(ray, filter);
}

std::shared_ptr<const Caster>
casterAt(const UsdStageRefPtr& stage,
         SceneCollisionPurposeEnum purpose = eSceneCollisionPurposeDefault,
         UsdTimeCode time = UsdTimeCode::Default())
{
    return Caster::get(stage, time, purpose);
}

} // anonymous namespace

TEST(SceneRayCaster, ARayDownOntoAGroundPlaneHitsItAtZeroFacingUp)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");

    const std::shared_ptr<const Caster> caster = casterAt(stage);
    ASSERT_TRUE(caster != nullptr);
    const Caster::Hit hit = castDown(caster, 1., 2.);
    ASSERT_TRUE(hit.isHit());
    EXPECT_EQ(SdfPath("/World/Ground"), hit.primPath);
    EXPECT_NEAR(1., hit.point[0], kTolerance);
    EXPECT_NEAR(0., hit.point[1], kTolerance);
    EXPECT_NEAR(2., hit.point[2], kTolerance);
    EXPECT_NEAR(10., hit.distance, kTolerance);
    EXPECT_NEAR(1., hit.geometricNormal[1], kTolerance);
    EXPECT_NEAR(1., hit.shadingNormal[1], kTolerance);
    EXPECT_EQ(0, hit.faceIndex);
    EXPECT_EQ(-1, hit.instanceIndex);
    EXPECT_TRUE(hit.instancerPath.IsEmpty());
    EXPECT_NEAR(1., hit.barycentrics[0] + hit.barycentrics[1] + hit.barycentrics[2], kTolerance);

    EXPECT_FALSE(castDown(caster, 11., 0.).isHit());

    Caster::Ray up;
    up.origin = GfVec3d(0., 1., 0.);
    up.direction = GfVec3d(0., 1., 0.);
    EXPECT_FALSE(caster->intersect(up).isHit());

    Caster::Ray tooShort;
    tooShort.origin = GfVec3d(0., 10., 0.);
    tooShort.direction = GfVec3d(0., -1., 0.);
    tooShort.maxDistance = 9.;
    EXPECT_FALSE(caster->intersect(tooShort).isHit());
}

TEST(SceneRayCaster, AThousandInstancePointInstancerReportsTheInstanceHit)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    VtVec3fArray positions;
    for (int i = 0; i < 1000; ++i) {
        positions.push_back(GfVec3f(3.f * (float)(i % 40), 0.f, 3.f * (float)(i / 40)));
    }
    defineCubeInstancer(stage, "/World/Scatter", positions);

    const std::shared_ptr<const Caster> caster = casterAt(stage);
    for (int index : { 0, 637, 999 }) {
        const Caster::Hit hit = castDown(caster, positions[index][0] + 0.1, positions[index][2] - 0.2);
        ASSERT_TRUE(hit.isHit()) << index;
        EXPECT_EQ(index, hit.instanceIndex);
        EXPECT_EQ(SdfPath("/World/Scatter"), hit.instancerPath);
        EXPECT_EQ(SdfPath("/World/Scatter/Prototypes/Box"), hit.primPath);
        EXPECT_NEAR(0.5, hit.point[1], kTolerance);
        EXPECT_NEAR(1., hit.geometricNormal[1], kTolerance);
    }
    EXPECT_FALSE(castDown(caster, 1.5, 1.5).isHit());
    EXPECT_EQ((std::size_t)1, caster->meshCount());
}

TEST(SceneRayCaster, InvisibleAndInactiveInstancesAreNotHit)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomPointInstancer instancer = defineCubeInstancer(stage, "/World/Scatter",
                                                          VtVec3fArray { GfVec3f(-4.f, 0.f, 0.f), GfVec3f(0.f, 0.f, 0.f), GfVec3f(4.f, 0.f, 0.f) });
    instancer.CreateInvisibleIdsAttr().Set(VtInt64Array { 1 });
    instancer.DeactivateId(0);

    const std::shared_ptr<const Caster> caster = casterAt(stage);
    EXPECT_FALSE(castDown(caster, -4., 0.).isHit());
    EXPECT_FALSE(castDown(caster, 0., 0.).isHit());
    const Caster::Hit hit = castDown(caster, 4., 0.);
    ASSERT_TRUE(hit.isHit());
    EXPECT_EQ(2, hit.instanceIndex);
}

TEST(SceneRayCaster, AnUnloadedPayloadIsNotHit)
{
    Caster::clearCaches();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string payloadPath = dir.filePath(QString::fromUtf8("payload.usda")).toStdString();
    const std::string rootPath = dir.filePath(QString::fromUtf8("root.usda")).toStdString();
    {
        const UsdStageRefPtr payload = UsdStage::CreateNew(payloadPath);
        ASSERT_TRUE(bool(payload));
        defineCube(payload, "/Box", 1.f);
        payload->SetDefaultPrim(payload->GetPrimAtPath(SdfPath("/Box")));
        ASSERT_TRUE(payload->GetRootLayer()->Save());
    }
    {
        const UsdStageRefPtr root = UsdStage::CreateNew(rootPath);
        ASSERT_TRUE(bool(root));
        UsdGeomXform::Define(root, SdfPath("/World"));
        UsdPrim heavy = root->DefinePrim(SdfPath("/World/Heavy"));
        heavy.GetPayloads().AddPayload(payloadPath, SdfPath("/Box"));
        ASSERT_TRUE(root->GetRootLayer()->Save());
    }

    const UsdStageRefPtr stage = UsdStage::Open(rootPath, UsdStage::LoadNone);
    ASSERT_TRUE(bool(stage));
    ASSERT_FALSE(stage->GetPrimAtPath(SdfPath("/World/Heavy")).IsLoaded());
    EXPECT_FALSE(castDown(casterAt(stage), 0., 0.).isHit());
    EXPECT_EQ((std::size_t)0, casterAt(stage)->meshCount());

    stage->Load(SdfPath("/World/Heavy"));
    const Caster::Hit hit = castDown(casterAt(stage), 0., 0.);
    ASSERT_TRUE(hit.isHit());
    EXPECT_EQ(SdfPath("/World/Heavy"), hit.primPath);
    EXPECT_NEAR(1., hit.point[1], kTolerance);
}

TEST(SceneRayCaster, AProxyOnlyPrimIsHitUnderRenderPurpose)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomXform::Define(stage, SdfPath("/World/ProxyOnly"));
    defineCube(stage, "/World/ProxyOnly/Proxy", 1.f);
    UsdGeomImageable(stage->GetPrimAtPath(SdfPath("/World/ProxyOnly/Proxy"))).CreatePurposeAttr().Set(UsdGeomTokens->proxy);
    UsdGeomXform::Define(stage, SdfPath("/World/Both"));
    defineCube(stage, "/World/Both/Render", 0.5f, GfVec3f(5.f, 0.f, 0.f));
    UsdGeomImageable(stage->GetPrimAtPath(SdfPath("/World/Both/Render"))).CreatePurposeAttr().Set(UsdGeomTokens->render);
    defineCube(stage, "/World/Both/Proxy", 2.f, GfVec3f(5.f, 0.f, 0.f));
    UsdGeomImageable(stage->GetPrimAtPath(SdfPath("/World/Both/Proxy"))).CreatePurposeAttr().Set(UsdGeomTokens->proxy);

    const std::shared_ptr<const Caster> render = casterAt(stage, eSceneCollisionPurposeRender);
    const Caster::Hit proxyOnly = castDown(render, 0., 0.);
    ASSERT_TRUE(proxyOnly.isHit());
    EXPECT_EQ(SdfPath("/World/ProxyOnly/Proxy"), proxyOnly.primPath);
    EXPECT_NEAR(1., proxyOnly.point[1], kTolerance);
    // Where a render mesh exists, its proxy stands in for it only under Proxy.
    const Caster::Hit both = castDown(render, 5., 0.);
    ASSERT_TRUE(both.isHit());
    EXPECT_EQ(SdfPath("/World/Both/Render"), both.primPath);

    const std::shared_ptr<const Caster> proxy = casterAt(stage, eSceneCollisionPurposeProxy);
    const Caster::Hit proxyHit = castDown(proxy, 5., 0.);
    ASSERT_TRUE(proxyHit.isHit());
    EXPECT_EQ(SdfPath("/World/Both/Proxy"), proxyHit.primPath);

    EXPECT_FALSE(castDown(casterAt(stage, eSceneCollisionPurposeDefault), 0., 0.).isHit());
}

TEST(SceneRayCaster, NativeInstancesShareTheirPrototypeAndReportProxyPaths)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    stage->CreateClassPrim(SdfPath("/Library"));
    defineCube(stage, "/Library/Box", 0.5f);
    for (const char* name : { "/World/A", "/World/B" }) {
        UsdPrim prim = UsdGeomXform::Define(stage, SdfPath(name)).GetPrim();
        prim.GetReferences().AddInternalReference(SdfPath("/Library"));
        prim.SetInstanceable(true);
    }
    UsdGeomXformable(stage->GetPrimAtPath(SdfPath("/World/B"))).AddTranslateOp().Set(GfVec3d(5., 0., 0.));

    const std::shared_ptr<const Caster> caster = casterAt(stage);
    const Caster::Hit hit = castDown(caster, 5., 0.);
    ASSERT_TRUE(hit.isHit());
    EXPECT_EQ(SdfPath("/World/B/Box"), hit.primPath);
    EXPECT_EQ(-1, hit.instanceIndex);
    EXPECT_NEAR(0.5, hit.point[1], kTolerance);
    EXPECT_EQ(SdfPath("/World/A/Box"), castDown(caster, 0., 0.).primPath);
    EXPECT_EQ((std::size_t)1, caster->meshCount());
}

TEST(SceneRayCaster, IntersectAllReturnsEveryHitNearestFirst)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");
    defineCube(stage, "/World/Box", 0.5f, GfVec3f(0.f, 1.f, 0.f));

    Caster::Ray ray;
    ray.origin = GfVec3d(0.1, 10., 0.2);
    ray.direction = GfVec3d(0., -2., 0.);
    const std::vector<Caster::Hit> hits = casterAt(stage)->intersectAll(ray);
    ASSERT_EQ((std::size_t)3, hits.size());
    EXPECT_NEAR(1.5, hits[0].point[1], kTolerance);
    EXPECT_NEAR(0.5, hits[1].point[1], kTolerance);
    EXPECT_NEAR(-1., hits[1].geometricNormal[1], kTolerance);
    EXPECT_EQ(SdfPath("/World/Ground"), hits[2].primPath);
    EXPECT_NEAR(10., hits[2].distance, kTolerance);
}

TEST(SceneRayCaster, ClosestPointFindsTheNearestSurface)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");
    UsdGeomXformable(stage->GetPrimAtPath(SdfPath("/World/Ground"))).AddTranslateOp().Set(GfVec3d(0., -2., 0.));
    defineCubeInstancer(stage, "/World/Scatter",
                        VtVec3fArray { GfVec3f(-4.f, 1.f, 0.f), GfVec3f(0.f, 1.f, 0.f), GfVec3f(4.f, 1.f, 0.f) });
    const std::shared_ptr<const Caster> caster = casterAt(stage);

    const Caster::Hit onGround = caster->closestPoint(GfVec3d(8., 1., 2.));
    ASSERT_TRUE(onGround.isHit());
    EXPECT_EQ(SdfPath("/World/Ground"), onGround.primPath);
    EXPECT_NEAR(8., onGround.point[0], kTolerance);
    EXPECT_NEAR(-2., onGround.point[1], kTolerance);
    EXPECT_NEAR(2., onGround.point[2], kTolerance);
    EXPECT_NEAR(3., onGround.distance, kTolerance);

    const Caster::Hit onCube = caster->closestPoint(GfVec3d(4., 3., 0.));
    ASSERT_TRUE(onCube.isHit());
    EXPECT_EQ(2, onCube.instanceIndex);
    EXPECT_EQ(SdfPath("/World/Scatter"), onCube.instancerPath);
    EXPECT_NEAR(1.5, onCube.point[1], kTolerance);
    EXPECT_NEAR(1.5, onCube.distance, kTolerance);

    EXPECT_FALSE(caster->closestPoint(GfVec3d(8., 1., 2.), 2.5).isHit());
}

TEST(SceneRayCaster, FiltersIncludeExcludeAndSkipInstances)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");
    defineCube(stage, "/World/Box", 0.5f, GfVec3f(0.f, 1.f, 0.f));
    defineCubeInstancer(stage, "/World/Scatter", VtVec3fArray { GfVec3f(5.f, 1.f, 0.f) });
    const std::shared_ptr<const Caster> caster = casterAt(stage);

    EXPECT_EQ(SdfPath("/World/Box"), castDown(caster, 0., 0.).primPath);

    Caster::Filter exclude;
    exclude.exclude = { SdfPath("/World/Box") };
    EXPECT_EQ(SdfPath("/World/Ground"), castDown(caster, 0., 0., exclude).primPath);

    Caster::Filter include;
    include.include = { SdfPath("/World/Ground") };
    EXPECT_EQ(SdfPath("/World/Ground"), castDown(caster, 0., 0., include).primPath);
    EXPECT_EQ(SdfPath("/World/Ground"), castDown(caster, 5., 0., include).primPath);

    Caster::Filter onlyBox;
    onlyBox.include = { SdfPath("/World/Box") };
    EXPECT_FALSE(castDown(caster, 3., 0., onlyBox).isHit());

    EXPECT_EQ(SdfPath("/World/Scatter"), castDown(caster, 5., 0.).instancerPath);
    Caster::Filter skip;
    skip.skipInstancesOf = { SdfPath("/World/Scatter") };
    EXPECT_EQ(SdfPath("/World/Ground"), castDown(caster, 5., 0., skip).primPath);
    Caster::Filter excludeInstancer;
    excludeInstancer.exclude = { SdfPath("/World/Scatter") };
    EXPECT_EQ(SdfPath("/World/Ground"), castDown(caster, 5., 0., excludeInstancer).primPath);
    Caster::Filter includeInstancer;
    includeInstancer.include = { SdfPath("/World/Scatter") };
    EXPECT_EQ(0, castDown(caster, 5., 0., includeInstancer).instanceIndex);
}

// Many unrelated entries make the filters large enough that an indexed lookup and a scan could
// part ways only through a lookup bug, such as missing an ancestor several levels up.
TEST(SceneRayCaster, AnIndexedFilterMatchesTheSameAsAnUnindexedOne)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");
    defineCube(stage, "/World/Props/Shelf/Box", 0.5f, GfVec3f(0.f, 1.f, 0.f));
    defineCube(stage, "/World/Props/Shelf/Box2", 0.5f, GfVec3f(2.f, 1.f, 0.f));
    defineCubeInstancer(stage, "/World/Scatter", VtVec3fArray { GfVec3f(5.f, 1.f, 0.f) });
    const std::shared_ptr<const Caster> caster = casterAt(stage);

    std::vector<SdfPath> unrelated;
    for (int i = 0; i < 200; ++i) {
        unrelated.push_back(SdfPath("/Elsewhere/Prop" + std::to_string(i)));
    }
    std::vector<Caster::Filter> filters(5);
    filters[0].exclude = unrelated;
    filters[0].exclude.push_back(SdfPath("/World/Props"));
    filters[1].exclude = unrelated;
    filters[1].exclude.push_back(SdfPath("/World/Props/Shelf/Box"));
    filters[2].include = unrelated;
    filters[2].include.push_back(SdfPath("/World/Props/Shelf/Box2"));
    filters[2].include.push_back(SdfPath("/World/Ground"));
    filters[3].skipInstancesOf = unrelated;
    filters[3].skipInstancesOf.push_back(SdfPath("/World/Scatter"));
    filters[4].include = unrelated;
    filters[4].include.push_back(SdfPath("/World"));
    filters[4].exclude = unrelated;
    filters[4].exclude.push_back(SdfPath("/World/Ground"));

    const double xs[4] = { 0., 2., 3., 5. };
    for (std::size_t f = 0; f < filters.size(); ++f) {
        Caster::Filter indexed = filters[f];
        indexed.index();
        for (double x : xs) {
            const Caster::Hit plain = castDown(caster, x, 0., filters[f]);
            const Caster::Hit hashed = castDown(caster, x, 0., indexed);
            EXPECT_EQ(plain.isHit(), hashed.isHit()) << "filter " << f << " at x " << x;
            EXPECT_EQ(plain.primPath, hashed.primPath) << "filter " << f << " at x " << x;
            EXPECT_EQ(plain.instancerPath, hashed.instancerPath) << "filter " << f << " at x " << x;
        }
    }

    EXPECT_EQ(SdfPath("/World/Ground"), castDown(caster, 0., 0., filters[0]).primPath);
    Caster::Filter props = filters[0];
    props.index();
    EXPECT_EQ(SdfPath("/World/Ground"), castDown(caster, 2., 0., props).primPath);
    Caster::Filter box = filters[1];
    box.index();
    EXPECT_EQ(SdfPath("/World/Props/Shelf/Box2"), castDown(caster, 2., 0., box).primPath);
    EXPECT_EQ(SdfPath("/World/Ground"), castDown(caster, 0., 0., box).primPath);
}

TEST(SceneRayCaster, CastsAtTheSameTimeReuseEveryBvh)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");
    defineCube(stage, "/World/Box", 0.5f, GfVec3f(0.f, 1.f, 0.f));

    const U64 before = Caster::meshBuildCount();
    const std::shared_ptr<const Caster> first = casterAt(stage, eSceneCollisionPurposeDefault, UsdTimeCode(1.));
    EXPECT_TRUE(castDown(first, 0., 0.).isHit());
    EXPECT_TRUE(castDown(first, 5., 0.).isHit());
    const U64 built = Caster::meshBuildCount();
    EXPECT_EQ((U64)2, built - before);

    EXPECT_TRUE(castDown(first, 0., 0.).isHit());
    const std::shared_ptr<const Caster> second = casterAt(stage, eSceneCollisionPurposeDefault, UsdTimeCode(1.));
    EXPECT_EQ(first.get(), second.get());
    EXPECT_TRUE(castDown(second, 0., 0.).isHit());
    EXPECT_TRUE(castDown(second, 5., 0.).isHit());
    EXPECT_EQ(built, Caster::meshBuildCount());
}

TEST(SceneRayCaster, AFrameChangeRebuildsOnlyTheAnimatedMesh)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");
    UsdGeomMesh moving = UsdGeomMesh::Define(stage, SdfPath("/World/Moving"));
    moving.CreateFaceVertexCountsAttr().Set(VtIntArray { 4, 4, 4, 4, 4, 4 });
    moving.CreateFaceVertexIndicesAttr().Set(VtIntArray { 0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4, 3, 7, 6, 2, 0, 4, 7, 3, 1, 2, 6, 5 });
    for (int frame = 1; frame <= 2; ++frame) {
        const VtVec3fArray points = cubePoints(0.5f, GfVec3f(0.f, (float)frame, 0.f));
        moving.CreatePointsAttr().Set(points, UsdTimeCode(frame));
        VtVec3fArray extent;
        UsdGeomPointBased::ComputeExtent(points, &extent);
        moving.CreateExtentAttr().Set(extent, UsdTimeCode(frame));
    }

    const std::shared_ptr<const Caster> frame1 = casterAt(stage, eSceneCollisionPurposeDefault, UsdTimeCode(1.));
    EXPECT_NEAR(1.5, castDown(frame1, 0., 0.).point[1], kTolerance);
    EXPECT_TRUE(castDown(frame1, 5., 0.).isHit());
    const U64 built = Caster::meshBuildCount();

    const std::shared_ptr<const Caster> frame2 = casterAt(stage, eSceneCollisionPurposeDefault, UsdTimeCode(2.));
    EXPECT_NEAR(2.5, castDown(frame2, 0., 0.).point[1], kTolerance);
    EXPECT_TRUE(castDown(frame2, 5., 0.).isHit());
    EXPECT_EQ(built + 1, Caster::meshBuildCount());
}

TEST(SceneRayCaster, ClosestPointIsNearestInWorldSpaceUnderNonUniformScale)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    // In the mesh's own space face 0 (x = 1) is nearer the origin than face 1 (y = 1.5); scaled
    // by 10 along x, face 1 is the nearer in the world.
    defineMesh(stage, "/World/Walls",
               VtVec3fArray { GfVec3f(1.f, -0.5f, -0.5f), GfVec3f(1.f, 0.5f, -0.5f), GfVec3f(1.f, 0.5f, 0.5f), GfVec3f(1.f, -0.5f, 0.5f),
                              GfVec3f(-0.5f, 1.5f, -0.5f), GfVec3f(0.5f, 1.5f, -0.5f), GfVec3f(0.5f, 1.5f, 0.5f), GfVec3f(-0.5f, 1.5f, 0.5f) },
               VtIntArray { 4, 4 },
               VtIntArray { 0, 1, 2, 3, 4, 5, 6, 7 });
    UsdGeomXformable(stage->GetPrimAtPath(SdfPath("/World/Walls"))).AddScaleOp().Set(GfVec3f(10.f, 1.f, 1.f));

    const Caster::Hit hit = casterAt(stage)->closestPoint(GfVec3d(0., 0., 0.));
    ASSERT_TRUE(hit.isHit());
    EXPECT_EQ(1, hit.faceIndex);
    EXPECT_NEAR(0., hit.point[0], kTolerance);
    EXPECT_NEAR(1.5, hit.point[1], kTolerance);
    EXPECT_NEAR(0., hit.point[2], kTolerance);
    EXPECT_NEAR(1.5, hit.distance, kTolerance);
}

TEST(SceneRayCaster, AMeshAuthoringItsPurposeUnderARejectedScopeIsHit)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomImageable(UsdGeomXform::Define(stage, SdfPath("/World/Guides")).GetPrim()).CreatePurposeAttr().Set(UsdGeomTokens->guide);
    defineCube(stage, "/World/Guides/Render", 0.5f);
    UsdGeomImageable(stage->GetPrimAtPath(SdfPath("/World/Guides/Render"))).CreatePurposeAttr().Set(UsdGeomTokens->render);
    defineCube(stage, "/World/Guides/Inherited", 0.5f, GfVec3f(5.f, 0.f, 0.f));

    const std::shared_ptr<const Caster> caster = casterAt(stage);
    const Caster::Hit hit = castDown(caster, 0., 0.);
    ASSERT_TRUE(hit.isHit());
    EXPECT_EQ(SdfPath("/World/Guides/Render"), hit.primPath);
    EXPECT_FALSE(castDown(caster, 5., 0.).isHit());

    // A proxy group that loses to a render sibling keeps its inheriting children out too.
    UsdGeomXform::Define(stage, SdfPath("/World/Both"));
    defineCube(stage, "/World/Both/Render", 0.5f, GfVec3f(10.f, 0.f, 0.f));
    UsdGeomImageable(stage->GetPrimAtPath(SdfPath("/World/Both/Render"))).CreatePurposeAttr().Set(UsdGeomTokens->render);
    UsdGeomImageable(UsdGeomXform::Define(stage, SdfPath("/World/Both/ProxyGroup")).GetPrim()).CreatePurposeAttr().Set(UsdGeomTokens->proxy);
    defineCube(stage, "/World/Both/ProxyGroup/Proxy", 2.f, GfVec3f(10.f, 0.f, 0.f));
    defineCube(stage, "/World/Both/ProxyGroup/Render", 0.5f, GfVec3f(15.f, 0.f, 0.f));
    UsdGeomImageable(stage->GetPrimAtPath(SdfPath("/World/Both/ProxyGroup/Render"))).CreatePurposeAttr().Set(UsdGeomTokens->render);

    const std::shared_ptr<const Caster> render = casterAt(stage, eSceneCollisionPurposeRender);
    EXPECT_EQ(SdfPath("/World/Both/Render"), castDown(render, 10., 0.).primPath);
    EXPECT_EQ(SdfPath("/World/Both/ProxyGroup/Render"), castDown(render, 15., 0.).primPath);
}

TEST(SceneRayCaster, ConstantNormalsAndUVsReachTheHit)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");
    UsdGeomMesh ground(stage->GetPrimAtPath(SdfPath("/World/Ground")));
    ground.CreateNormalsAttr().Set(VtVec3fArray { GfVec3f(0.f, 0.6f, 0.8f) });
    ground.SetNormalsInterpolation(UsdGeomTokens->constant);
    UsdGeomPrimvarsAPI(ground.GetPrim()).CreatePrimvar(TfToken("st"), SdfValueTypeNames->TexCoord2f, UsdGeomTokens->constant).Set(GfVec2f(0.25f, 0.75f));

    const Caster::Hit hit = castDown(casterAt(stage), 1., 2.);
    ASSERT_TRUE(hit.isHit());
    EXPECT_NEAR(1., hit.geometricNormal[1], kTolerance);
    EXPECT_NEAR(0., hit.shadingNormal[0], kTolerance);
    EXPECT_NEAR(0.6, hit.shadingNormal[1], kTolerance);
    EXPECT_NEAR(0.8, hit.shadingNormal[2], kTolerance);
    ASSERT_TRUE(hit.hasUV);
    EXPECT_NEAR(0.25, hit.uv[0], kTolerance);
    EXPECT_NEAR(0.75, hit.uv[1], kTolerance);
}

TEST(SceneRayCaster, ACasterWhoseStageIsGoneHitsNothing)
{
    Caster::clearCaches();
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");
    const std::shared_ptr<const Caster> caster = casterAt(stage);
    ASSERT_TRUE(castDown(caster, 0., 0.).isHit());
    ASSERT_TRUE(caster->closestPoint(GfVec3d(0., 1., 0.)).isHit());

    stage.Reset();
    EXPECT_FALSE(castDown(caster, 0., 0.).isHit());
    Caster::Ray ray;
    ray.origin = GfVec3d(0., 10., 0.);
    ray.direction = GfVec3d(0., -1., 0.);
    EXPECT_TRUE(caster->intersectAll(ray).empty());
    EXPECT_FALSE(caster->closestPoint(GfVec3d(0., 1., 0.)).isHit());
}

TEST(SceneRayCaster, AnEditGivesANewCasterThatSeesIt)
{
    Caster::clearCaches();
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    defineGround(stage, "/World/Ground");
    const std::shared_ptr<const Caster> before = casterAt(stage);
    EXPECT_EQ(before.get(), casterAt(stage).get());
    EXPECT_EQ(SdfPath("/World/Ground"), castDown(before, 0., 0.).primPath);

    defineCube(stage, "/World/Box", 0.5f, GfVec3f(0.f, 1.f, 0.f));
    const std::shared_ptr<const Caster> after = casterAt(stage);
    EXPECT_NE(before.get(), after.get());
    EXPECT_EQ(SdfPath("/World/Box"), castDown(after, 0., 0.).primPath);
    EXPECT_EQ(after.get(), casterAt(stage).get());
}

class SceneRayCasterPythonTest
    : public BaseTest {
};

TEST_F(SceneRayCasterPythonTest, APythonCastReadsThePrimPathAndInstanceIndex)
{
    const std::string path = std::string(NATRON_TESTS_PYTHON_DIR) + "/scene_ray_caster.py";
    std::ifstream file(path);
    ASSERT_TRUE(file.good()) << path;
    std::stringstream script;
    script << file.rdbuf();
    std::string error, output;

    EXPECT_TRUE(interpretPythonScript(script.str(), &error, &output)) << error << "\n"
                                                                      << output;
}
