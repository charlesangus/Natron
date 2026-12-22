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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/usd/usdGeom/basisCurves.h>

#include "Engine/Nodes/Scene/SceneCurvePath.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
const double kTol = 1e-9;

UsdGeomBasisCurves
defineCurve(const UsdStageRefPtr& stage,
            const char* path,
            const TfToken& type,
            const TfToken& basis,
            const TfToken& wrap,
            const std::vector<GfVec3f>& points)
{
    UsdGeomBasisCurves curves = UsdGeomBasisCurves::Define(stage, SdfPath(path));
    curves.GetTypeAttr().Set(type);
    curves.GetBasisAttr().Set(basis);
    curves.GetWrapAttr().Set(wrap);
    VtVec3fArray array;
    for (const GfVec3f& p : points) {
        array.push_back(p);
    }
    curves.GetPointsAttr().Set(array);
    VtIntArray counts;
    counts.push_back(int(points.size()));
    curves.GetCurveVertexCountsAttr().Set(counts);

    return curves;
}

UsdGeomBasisCurves
defineLinear(const UsdStageRefPtr& stage,
             const std::vector<GfVec3f>& points,
             const TfToken& wrap = UsdGeomTokens->nonperiodic)
{
    return defineCurve(stage, "/curve", UsdGeomTokens->linear, UsdGeomTokens->bezier, wrap, points);
}

bool
build(const UsdGeomBasisCurves& curves,
      SceneCurvePath* path,
      std::string* error)
{
    UsdGeomXformCache xforms(UsdTimeCode::Default());

    return SceneCurvePath::build(curves.GetPrim(), UsdTimeCode::Default(), xforms, path, error);
}

void
expectNear(const GfVec3d& actual,
           const GfVec3d& expected)
{
    EXPECT_NEAR(actual[0], expected[0], kTol);
    EXPECT_NEAR(actual[1], expected[1], kTol);
    EXPECT_NEAR(actual[2], expected[2], kTol);
}

std::vector<GfVec3f>
fivePoints()
{
    std::vector<GfVec3f> p;
    p.push_back(GfVec3f(0.f, 0.f, 0.f));
    p.push_back(GfVec3f(1.f, 0.f, 0.f));
    p.push_back(GfVec3f(1.f, 1.f, 0.f));
    p.push_back(GfVec3f(3.f, 1.f, 0.f));
    p.push_back(GfVec3f(3.f, 4.f, 0.f));

    return p;
}
} // namespace

TEST(SceneCurvePathTest, ANormalizedDistanceOfHalfIsTheMidpointOfAStraightCurve)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    std::vector<GfVec3f> p;
    p.push_back(GfVec3f(0.f, 0.f, 0.f));
    p.push_back(GfVec3f(10.f, 0.f, 0.f));
    p.push_back(GfVec3f(10.f, 10.f, 0.f));
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(defineLinear(stage, p), &path, &error)) << error;
    EXPECT_NEAR(path.length(), 20., kTol);
    expectNear(path.sample(SceneCurvePath::eNormalizedDistance, 0.5).position, GfVec3d(10., 0., 0.));
    expectNear(path.sample(SceneCurvePath::eNormalizedDistance, 0.25).position, GfVec3d(5., 0., 0.));
    expectNear(path.sample(SceneCurvePath::eNormalizedDistance, 0.25).tangent, GfVec3d(1., 0., 0.));
}

TEST(SceneCurvePathTest, TheCurvePointsAreTakenInWorldSpace)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    UsdGeomXform parent = UsdGeomXform::Define(stage, SdfPath("/parent"));
    parent.AddTranslateOp().Set(GfVec3d(0., 5., 0.));
    UsdGeomBasisCurves curves = UsdGeomBasisCurves::Define(stage, SdfPath("/parent/curve"));
    curves.GetTypeAttr().Set(UsdGeomTokens->linear);
    VtVec3fArray points;
    points.push_back(GfVec3f(0.f, 0.f, 0.f));
    points.push_back(GfVec3f(4.f, 0.f, 0.f));
    curves.GetPointsAttr().Set(points);
    VtIntArray counts;
    counts.push_back(2);
    curves.GetCurveVertexCountsAttr().Set(counts);
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(curves, &path, &error)) << error;
    expectNear(path.sample(SceneCurvePath::eNormalizedDistance, 0.5).position, GfVec3d(2., 5., 0.));
}

TEST(SceneCurvePathTest, NormalizedKnotsHitEachVertexOfAPolyline)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const std::vector<GfVec3f> p = fivePoints();
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(defineLinear(stage, p), &path, &error)) << error;
    for (int i = 0; i < 5; ++i) {
        expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 0.25 * i).position, GfVec3d(p[i]));
    }
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 2.).position, GfVec3d(p[4]));
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, -1.).position, GfVec3d(p[0]));
}

TEST(SceneCurvePathTest, ABezierTangentAtTheStartFollowsTheFirstControlLeg)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    std::vector<GfVec3f> p;
    p.push_back(GfVec3f(0.f, 0.f, 0.f));
    p.push_back(GfVec3f(0.f, 2.f, 0.f));
    p.push_back(GfVec3f(2.f, 4.f, 0.f));
    p.push_back(GfVec3f(4.f, 4.f, 0.f));
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(defineCurve(stage, "/curve", UsdGeomTokens->cubic, UsdGeomTokens->bezier, UsdGeomTokens->nonperiodic, p), &path, &error)) << error;
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 0.).tangent, GfVec3d(0., 1., 0.));
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 0.).position, GfVec3d(0., 0., 0.));
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 1.).position, GfVec3d(4., 4., 0.));
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 1.).tangent, GfVec3d(1., 0., 0.));
    EXPECT_GT(path.length(), 4.);
}

TEST(SceneCurvePathTest, APeriodicCurveWrapsItsParameter)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    std::vector<GfVec3f> p;
    p.push_back(GfVec3f(0.f, 0.f, 0.f));
    p.push_back(GfVec3f(4.f, 0.f, 0.f));
    p.push_back(GfVec3f(4.f, 4.f, 0.f));
    p.push_back(GfVec3f(0.f, 4.f, 0.f));
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(defineLinear(stage, p, UsdGeomTokens->periodic), &path, &error)) << error;
    EXPECT_NEAR(path.length(), 16., kTol);
    expectNear(path.sample(SceneCurvePath::eNormalizedDistance, 1.25).position, path.sample(SceneCurvePath::eNormalizedDistance, 0.25).position);
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 1.25).position, path.sample(SceneCurvePath::eNormalizedKnots, 0.25).position);
    expectNear(path.sample(SceneCurvePath::eDistanceFromStart, 18.).position, GfVec3d(2., 0., 0.));
    expectNear(path.sample(SceneCurvePath::eNormalizedDistance, 0.875).position, GfVec3d(0., 2., 0.));
}

TEST(SceneCurvePathTest, DistanceFromEndMeasuresFromTheLastPoint)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    std::vector<GfVec3f> p;
    p.push_back(GfVec3f(0.f, 0.f, 0.f));
    p.push_back(GfVec3f(10.f, 0.f, 0.f));
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(defineLinear(stage, p), &path, &error)) << error;
    expectNear(path.sample(SceneCurvePath::eDistanceFromEnd, 3.).position, GfVec3d(7., 0., 0.));
    expectNear(path.sample(SceneCurvePath::eDistanceFromStart, 3.).position, GfVec3d(3., 0., 0.));
    expectNear(path.sample(SceneCurvePath::eDistanceFromStart, 30.).position, GfVec3d(10., 0., 0.));
}

TEST(SceneCurvePathTest, PinnedCubicCurvesStartAndEndOnTheirEndVertices)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const std::vector<GfVec3f> p = fivePoints();
    const TfToken bases[2] = { UsdGeomTokens->bspline, UsdGeomTokens->catmullRom };
    for (int b = 0; b < 2; ++b) {
        SceneCurvePath path;
        std::string error;
        ASSERT_TRUE(build(defineCurve(stage, b == 0 ? "/a" : "/b", UsdGeomTokens->cubic, bases[b], UsdGeomTokens->pinned, p), &path, &error)) << error;
        EXPECT_EQ(path.segmentCount(), 4);
        expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 0.).position, GfVec3d(p[0]));
        expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 1.).position, GfVec3d(p[4]));
    }
}

TEST(SceneCurvePathTest, ACatmullRomCurvePassesThroughItsInnerVertices)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const std::vector<GfVec3f> p = fivePoints();
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(defineCurve(stage, "/curve", UsdGeomTokens->cubic, UsdGeomTokens->catmullRom, UsdGeomTokens->nonperiodic, p), &path, &error)) << error;
    EXPECT_EQ(path.segmentCount(), 2);
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 0.).position, GfVec3d(p[1]));
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 0.5).position, GfVec3d(p[2]));
    expectNear(path.sample(SceneCurvePath::eNormalizedKnots, 1.).position, GfVec3d(p[3]));
}

TEST(SceneCurvePathTest, ADistanceAttributeMapsValuesToTheCurve)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    std::vector<GfVec3f> p;
    p.push_back(GfVec3f(0.f, 0.f, 0.f));
    p.push_back(GfVec3f(10.f, 0.f, 0.f));
    p.push_back(GfVec3f(10.f, 10.f, 0.f));
    UsdGeomBasisCurves curves = defineLinear(stage, p);
    VtFloatArray values;
    values.push_back(0.f);
    values.push_back(100.f);
    values.push_back(200.f);
    UsdGeomPrimvarsAPI(curves.GetPrim()).CreatePrimvar(TfToken("dist"), SdfValueTypeNames->FloatArray, UsdGeomTokens->vertex).Set(values);
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(curves, &path, &error)) << error;
    ASSERT_TRUE(path.loadDistanceAttribute(curves.GetPrim(), "dist", UsdTimeCode::Default(), &error)) << error;
    EXPECT_FALSE(path.distanceAttributeNotIncreasing());
    SceneCurvePath::Sample s;
    bool inRange = false;
    ASSERT_TRUE(path.sampleDistanceAttribute(150., &s, &inRange));
    EXPECT_TRUE(inRange);
    expectNear(s.position, GfVec3d(10., 5., 0.));
    ASSERT_TRUE(path.sampleDistanceAttribute(500., &s, &inRange));
    EXPECT_FALSE(inRange);
    expectNear(s.position, GfVec3d(10., 10., 0.));
}

TEST(SceneCurvePathTest, ANonMonotonicDistanceAttributeSetsTheWarningFlagAndTheFirstMatchWins)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    std::vector<GfVec3f> p;
    p.push_back(GfVec3f(0.f, 0.f, 0.f));
    p.push_back(GfVec3f(10.f, 0.f, 0.f));
    p.push_back(GfVec3f(20.f, 0.f, 0.f));
    p.push_back(GfVec3f(30.f, 0.f, 0.f));
    UsdGeomBasisCurves curves = defineLinear(stage, p);
    VtVec3fArray values;
    values.push_back(GfVec3f(0.f, 9.f, 9.f));
    values.push_back(GfVec3f(10.f, 9.f, 9.f));
    values.push_back(GfVec3f(5.f, 9.f, 9.f));
    values.push_back(GfVec3f(20.f, 9.f, 9.f));
    UsdGeomPrimvarsAPI(curves.GetPrim()).CreatePrimvar(TfToken("dist"), SdfValueTypeNames->Float3Array, UsdGeomTokens->vertex).Set(values);
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(curves, &path, &error)) << error;
    ASSERT_TRUE(path.loadDistanceAttribute(curves.GetPrim(), "dist", UsdTimeCode::Default(), &error)) << error;
    EXPECT_TRUE(path.distanceAttributeNotIncreasing());
    SceneCurvePath::Sample s;
    ASSERT_TRUE(path.sampleDistanceAttribute(7., &s));
    expectNear(s.position, GfVec3d(7., 0., 0.));
    EXPECT_FALSE(path.loadDistanceAttribute(curves.GetPrim(), "missing", UsdTimeCode::Default(), &error));
}

TEST(SceneCurvePathTest, DirectionPrimvarsInterpolateAlongTheCurve)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    std::vector<GfVec3f> p;
    p.push_back(GfVec3f(0.f, 0.f, 0.f));
    p.push_back(GfVec3f(10.f, 0.f, 0.f));
    p.push_back(GfVec3f(20.f, 0.f, 0.f));
    UsdGeomBasisCurves curves = defineLinear(stage, p);
    VtVec3fArray values;
    values.push_back(GfVec3f(1.f, 0.f, 0.f));
    values.push_back(GfVec3f(0.f, 1.f, 0.f));
    values.push_back(GfVec3f(0.f, 1.f, 0.f));
    UsdGeomPrimvarsAPI(curves.GetPrim()).CreatePrimvar(TfToken("direction"), SdfValueTypeNames->Vector3fArray, UsdGeomTokens->vertex).Set(values);
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(curves, &path, &error)) << error;
    ASSERT_TRUE(path.loadDirectionPrimvar(curves.GetPrim(), "direction", UsdTimeCode::Default(), &error)) << error;
    GfVec3d d;
    ASSERT_TRUE(path.direction("direction", 0.5, &d));
    expectNear(d, GfVec3d(0.5, 0.5, 0.));
    ASSERT_TRUE(path.direction("direction", 2., &d));
    expectNear(d, GfVec3d(0., 1., 0.));
    EXPECT_FALSE(path.direction("other", 0.5, &d));
}

TEST(SceneCurvePathTest, CatmullRomPrimvarsFollowTheCurvesOwnStart)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    const std::vector<GfVec3f> p = fivePoints();
    UsdGeomBasisCurves curves = defineCurve(stage, "/curve", UsdGeomTokens->cubic, UsdGeomTokens->catmullRom, UsdGeomTokens->nonperiodic, p);
    VtVec3fArray directions;
    VtFloatArray distances;
    for (int i = 0; i < 5; ++i) {
        directions.push_back(GfVec3f(float(i), 1.f, 0.f));
        distances.push_back(10.f * float(i));
    }
    UsdGeomPrimvarsAPI primvars(curves.GetPrim());
    primvars.CreatePrimvar(TfToken("direction"), SdfValueTypeNames->Vector3fArray, UsdGeomTokens->vertex).Set(directions);
    primvars.CreatePrimvar(TfToken("dist"), SdfValueTypeNames->FloatArray, UsdGeomTokens->vertex).Set(distances);
    SceneCurvePath path;
    std::string error;
    ASSERT_TRUE(build(curves, &path, &error)) << error;
    ASSERT_TRUE(path.loadDirectionPrimvar(curves.GetPrim(), "direction", UsdTimeCode::Default(), &error)) << error;
    ASSERT_TRUE(path.loadDistanceAttribute(curves.GetPrim(), "dist", UsdTimeCode::Default(), &error)) << error;
    // The curve starts on vertex 1 and ends on vertex 3, and so do its vertex primvars.
    GfVec3d d;
    ASSERT_TRUE(path.direction("direction", 0., &d));
    expectNear(d, GfVec3d(1., 1., 0.));
    ASSERT_TRUE(path.direction("direction", 2., &d));
    expectNear(d, GfVec3d(3., 1., 0.));
    SceneCurvePath::Sample s;
    ASSERT_TRUE(path.sampleDistanceAttribute(10., &s));
    expectNear(s.position, GfVec3d(p[1]));
    ASSERT_TRUE(path.sampleDistanceAttribute(20., &s));
    expectNear(s.position, GfVec3d(p[2]));
}

TEST(SceneCurvePathTest, UnsupportedAndDegenerateCurvesReturnErrors)
{
    const UsdStageRefPtr stage = UsdStage::CreateInMemory();
    SceneCurvePath path;
    std::string error;
    UsdGeomXformCache xforms(UsdTimeCode::Default());

    const UsdPrim nurbs = stage->DefinePrim(SdfPath("/nurbs"), TfToken("NurbsCurves"));
    EXPECT_FALSE(SceneCurvePath::build(nurbs, UsdTimeCode::Default(), xforms, &path, &error));
    EXPECT_NE(error.find("NurbsCurves"), std::string::npos);

    const UsdPrim hermite = stage->DefinePrim(SdfPath("/hermite"), TfToken("HermiteCurves"));
    EXPECT_FALSE(SceneCurvePath::build(hermite, UsdTimeCode::Default(), xforms, &path, &error));
    EXPECT_NE(error.find("HermiteCurves"), std::string::npos);

    const UsdPrim mesh = stage->DefinePrim(SdfPath("/mesh"), TfToken("Mesh"));
    EXPECT_FALSE(SceneCurvePath::build(mesh, UsdTimeCode::Default(), xforms, &path, &error));

    std::vector<GfVec3f> one;
    one.push_back(GfVec3f(1.f, 2.f, 3.f));
    EXPECT_FALSE(build(defineCurve(stage, "/one", UsdGeomTokens->linear, UsdGeomTokens->bezier, UsdGeomTokens->nonperiodic, one), &path, &error));
    EXPECT_NE(error.find("one point"), std::string::npos);

    EXPECT_FALSE(build(defineCurve(stage, "/empty", UsdGeomTokens->linear, UsdGeomTokens->bezier, UsdGeomTokens->nonperiodic, std::vector<GfVec3f>()), &path, &error));
    EXPECT_NE(error.find("empty"), std::string::npos);
}
