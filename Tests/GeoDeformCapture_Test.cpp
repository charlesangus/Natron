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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoCaptureCache.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoLattice.h"
#include "Engine/Nodes/Geometry/GeoPointDeform.h"

NATRON_NAMESPACE_USING

static_assert(GeoLattice::kNodeSpec.outputKind == eDataKindGeometry, "GeoLattice produces geometry");
static_assert(GeoPointDeform::kNodeSpec.outputKind == eDataKindGeometry, "GeoPointDeform produces geometry");

namespace {
constexpr double kPi = 3.14159265358979323846;
// P is stored as float32.
constexpr double kTolerance = 1e-5;

typedef std::array<double, 3> V3;

GeoDetail
pointsDetail(const std::vector<V3>& points,
             const std::vector<V3>* normals = nullptr)
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints((GeoIndex)points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        b.setPointPosition(first + (GeoOffset)i, points[i][0], points[i][1], points[i][2]);
    }
    if (normals) {
        GeoAttribute& n = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "N", eGeoStorageFloat32, 3, eGeoTypeInfoNormal, false });
        for (std::size_t i = 0; i < normals->size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                n.set<float>((std::size_t)(first + (GeoOffset)i), (float)(*normals)[i][(std::size_t)c], c);
            }
        }
    }

    return b.finish();
}

std::vector<V3>
positionsOf(const GeoDetail& detail)
{
    std::vector<V3> out;
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        out.push_back(detail.pointPosition(p));
    });

    return out;
}

std::vector<V3>
normalsOf(const GeoDetail& detail)
{
    std::vector<V3> out;
    const GeoAttribute* n = detail.findAttribute(eGeoAttribClassPoint, "N");
    if (!n) {
        return out;
    }
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        out.push_back({ (double)n->get<float>((std::size_t)p, 0), (double)n->get<float>((std::size_t)p, 1), (double)n->get<float>((std::size_t)p, 2) });
    });

    return out;
}

// Points spread unevenly through [-0.8, 0.8]^3.
std::vector<V3>
interiorPoints()
{
    std::vector<V3> out;
    for (int k = 0; k < 4; ++k) {
        for (int j = 0; j < 4; ++j) {
            for (int i = 0; i < 4; ++i) {
                out.push_back({ -0.8 + 0.5 * i + 0.013 * j, -0.75 + 0.48 * j + 0.021 * k, -0.7 + 0.45 * k + 0.017 * i });
            }
        }
    }

    return out;
}

// The grid points of [-1, 1]^3 cut into divisions cells, x fastest; without the interior ones when shellOnly.
std::vector<V3>
latticePoints(int divisions,
              bool shellOnly = false)
{
    std::vector<V3> out;
    for (int k = 0; k <= divisions; ++k) {
        for (int j = 0; j <= divisions; ++j) {
            for (int i = 0; i <= divisions; ++i) {
                const bool surface = i == 0 || j == 0 || k == 0 || i == divisions || j == divisions || k == divisions;
                if (shellOnly && !surface) {
                    continue;
                }
                out.push_back({ -1. + 2. * i / divisions, -1. + 2. * j / divisions, -1. + 2. * k / divisions });
            }
        }
    }

    return out;
}

std::vector<V3>
translated(std::vector<V3> points,
           const V3& by)
{
    for (V3& p : points) {
        for (std::size_t c = 0; c < 3; ++c) {
            p[c] += by[c];
        }
    }

    return points;
}

// Rotation by angle (radians) about a unit axis.
std::array<double, 9>
rotation(const V3& axis,
         double angle)
{
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const double t = 1. - c;
    const double x = axis[0], y = axis[1], z = axis[2];

    return { t * x * x + c, t * x * y - s * z, t * x * z + s * y,
             t * x * y + s * z, t * y * y + c, t * y * z - s * x,
             t * x * z - s * y, t * y * z + s * x, t * z * z + c };
}

V3
rotate(const std::array<double, 9>& m,
       const V3& v)
{
    return { m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2] };
}

std::vector<V3>
rotated(std::vector<V3> points,
        const std::array<double, 9>& m)
{
    for (V3& p : points) {
        p = rotate(m, p);
    }

    return points;
}

GeoDetail
latticed(const GeoDetail& source,
         const GeoDetail& rest,
         const GeoDetail& deformed,
         const GeoLatticeParams& params,
         GeoCaptureCache* cache = nullptr,
         bool* ok = nullptr,
         std::string* error = nullptr)
{
    GeoDetailBuilder b(source);
    const bool result = geoLattice(b, rest, deformed, params, cache, error);
    if (ok) {
        *ok = result;
    }

    return b.finish();
}

GeoDetail
pointDeformed(const GeoDetail& source,
              const GeoDetail& rest,
              const GeoDetail& deformed,
              const GeoPointDeformParams& params,
              GeoCaptureCache* cache = nullptr,
              bool* ok = nullptr,
              std::string* error = nullptr)
{
    GeoDetailBuilder b(source);
    const bool result = geoPointDeform(b, rest, deformed, params, cache, error);
    if (ok) {
        *ok = result;
    }

    return b.finish();
}

void
expectNear(const std::vector<V3>& actual,
           const std::vector<V3>& expected)
{
    ASSERT_EQ(actual.size(), expected.size());
    for (std::size_t i = 0; i < actual.size(); ++i) {
        for (std::size_t c = 0; c < 3; ++c) {
            EXPECT_NEAR(actual[i][c], expected[i][c], kTolerance) << "point " << i << " component " << c;
        }
    }
}

GeoLatticeParams
latticeParams(GeoLatticeInterpolationEnum interpolation)
{
    GeoLatticeParams p;
    p.divisions = { 2, 2, 2 };
    p.interpolation = interpolation;
    p.order = { 3, 3, 3 };

    return p;
}

const GeoLatticeInterpolationEnum kInterpolations[] = {
    eGeoLatticeInterpolationLinear,
    eGeoLatticeInterpolationBezier,
    eGeoLatticeInterpolationNurbs,
};

GeoPointDeformParams
pointDeformParams()
{
    GeoPointDeformParams p;
    p.radius = 10.;
    p.minPoints = 1;
    p.maxPoints = 16;

    return p;
}

// The corners and centre of [-1, 1]^3, plus two points that break its symmetry.
std::vector<V3>
cloudPoints()
{
    std::vector<V3> out = latticePoints(1);
    out.push_back({ 0., 0., 0. });
    out.push_back({ 0.3, -0.2, 0.5 });
    out.push_back({ -0.4, 0.6, -0.1 });

    return out;
}
// Points with an integer id point attribute, ids[i] on points[i].
GeoDetail
idPointsDetail(const std::vector<V3>& points,
               const std::vector<int>& ids)
{
    const GeoDetail base = pointsDetail(points);
    GeoDetailBuilder b(base);
    GeoAttribute& id = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "id", eGeoStorageInt32, 1, eGeoTypeInfoNone, false });
    std::size_t i = 0;
    b.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        id.set<std::int32_t>((std::size_t)p, (std::int32_t)ids[i++]);
    });

    return b.finish();
}

GeoDetail
int64IdPointsDetail(const std::vector<V3>& points,
                    const std::vector<std::int64_t>& ids)
{
    const GeoDetail base = pointsDetail(points);
    GeoDetailBuilder b(base);
    GeoAttribute& id = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "id", eGeoStorageInt64, 1, eGeoTypeInfoNone, false });
    std::size_t i = 0;
    b.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        id.set<std::int64_t>((std::size_t)p, ids[i++]);
    });

    return b.finish();
}

// A unit square polygon in z = 0 centred on (x, 0, 0), its corners in one piece.
void
appendSquare(GeoDetailBuilder& b,
             double x)
{
    const GeoOffset first = b.appendPoints(4);
    const V3 corners[4] = { { x - 0.5, -0.5, 0. }, { x + 0.5, -0.5, 0. }, { x + 0.5, 0.5, 0. }, { x - 0.5, 0.5, 0. } };
    std::vector<GeoOffset> square;
    for (GeoOffset i = 0; i < 4; ++i) {
        b.setPointPosition(first + i, corners[i][0], corners[i][1], corners[i][2]);
        square.push_back(first + i);
    }
    b.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(square));
}

// Five rest points around (x, 0, 0), spread in three dimensions so they fix a frame.
std::vector<V3>
driversAround(double x)
{
    return { { x, 0., 0. }, { x + 0.7, 0.1, 0.3 }, { x - 0.6, 0.5, -0.2 }, { x + 0.1, -0.7, 0.4 }, { x - 0.2, 0.2, -0.8 } };
}

GeoLatticeParams
pointsLatticeParams(GeoCaptureKernelEnum kernel)
{
    GeoLatticeParams p;
    p.mode = eGeoLatticeModePoints;
    p.kernel = kernel;
    p.radius = 10.;
    p.normalizeThreshold = 0.;

    return p;
}

const GeoCaptureKernelEnum kKernels[] = {
    eGeoCaptureKernelWyvill,
    eGeoCaptureKernelElendt,
    eGeoCaptureKernelBlinn,
    eGeoCaptureKernelLinks,
    eGeoCaptureKernelRenderMan,
    eGeoCaptureKernelHart,
};
} // anonymous namespace

TEST(GeoDeformCaptureTest, LatticeIdenticalInputsLeaveGeometryUnchanged)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const GeoDetail cage = pointsDetail(latticePoints(2));
    for (GeoLatticeInterpolationEnum interpolation : kInterpolations) {
        SCOPED_TRACE((int)interpolation);
        bool ok = false;
        std::string error;
        const GeoDetail out = latticed(source, cage, cage, latticeParams(interpolation), nullptr, &ok, &error);
        ASSERT_TRUE(ok) << error;
        expectNear(positionsOf(out), positionsOf(source));
    }
}

TEST(GeoDeformCaptureTest, LatticeTranslationTranslatesGeometry)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const V3 offset = { 0.5, -0.25, 1.25 };
    const GeoDetail rest = pointsDetail(latticePoints(2));
    const GeoDetail moved = pointsDetail(translated(latticePoints(2), offset));
    for (GeoLatticeInterpolationEnum interpolation : kInterpolations) {
        SCOPED_TRACE((int)interpolation);
        bool ok = false;
        std::string error;
        const GeoDetail out = latticed(source, rest, moved, latticeParams(interpolation), nullptr, &ok, &error);
        ASSERT_TRUE(ok) << error;
        expectNear(positionsOf(out), translated(positionsOf(source), offset));
    }
}

TEST(GeoDeformCaptureTest, LatticeShellWithoutInteriorPointsStillTranslates)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const V3 offset = { -0.3, 0.7, 0.2 };
    const GeoDetail rest = pointsDetail(latticePoints(3, true));
    const GeoDetail moved = pointsDetail(translated(latticePoints(3, true), offset));
    GeoLatticeParams p = latticeParams(eGeoLatticeInterpolationBezier);
    p.divisions = { 3, 3, 3 };
    bool ok = false;
    std::string error;
    expectNear(positionsOf(latticed(source, rest, rest, p, nullptr, &ok, &error)), positionsOf(source));
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(latticed(source, rest, moved, p, nullptr, &ok, &error)), translated(positionsOf(source), offset));
    ASSERT_TRUE(ok) << error;
}

TEST(GeoDeformCaptureTest, LatticeRecapturesOnlyWhenTheRestLatticeChanges)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const GeoDetail rest = pointsDetail(latticePoints(2));
    const GeoLatticeParams p = latticeParams(eGeoLatticeInterpolationBezier);
    GeoCaptureCache cache;
    for (int frame = 0; frame < 4; ++frame) {
        const V3 offset = { 0.1 * frame, -0.2 * frame, 0.05 * frame };
        bool ok = false;
        std::string error;
        const GeoDetail out = latticed(source, rest, pointsDetail(translated(latticePoints(2), offset)), p, &cache, &ok, &error);
        ASSERT_TRUE(ok) << error;
        expectNear(positionsOf(out), translated(positionsOf(source), offset));
    }
    EXPECT_EQ(cache.captureCount(), 1u);

    const GeoDetail newRest = pointsDetail(translated(latticePoints(2), { 0.1, 0., 0. }));
    bool ok = false;
    (void)latticed(source, newRest, newRest, p, &cache, &ok);
    ASSERT_TRUE(ok);
    EXPECT_EQ(cache.captureCount(), 2u);
}

TEST(GeoDeformCaptureTest, LatticeMismatchedCountsNameBoth)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    std::vector<V3> fewer = latticePoints(2);
    fewer.pop_back();
    bool ok = true;
    std::string error;
    (void)latticed(source, pointsDetail(latticePoints(2)), pointsDetail(fewer), latticeParams(eGeoLatticeInterpolationLinear), nullptr, &ok,
                   &error);
    EXPECT_FALSE(ok);
    EXPECT_NE(error.find("27"), std::string::npos) << error;
    EXPECT_NE(error.find("26"), std::string::npos) << error;
}

TEST(GeoDeformCaptureTest, PointDeformIdenticalInputsLeaveGeometryUnchanged)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const GeoDetail cloud = pointsDetail(cloudPoints());
    bool ok = false;
    std::string error;
    const GeoDetail out = pointDeformed(source, cloud, cloud, pointDeformParams(), nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(out), positionsOf(source));
}

TEST(GeoDeformCaptureTest, PointDeformTranslationTranslatesGeometry)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const V3 offset = { 1.5, 0.25, -0.75 };
    for (GeoPointDeformFalloffEnum falloff : { eGeoPointDeformFalloffInverseDistance, eGeoPointDeformFalloffElendt }) {
        SCOPED_TRACE((int)falloff);
        GeoPointDeformParams p = pointDeformParams();
        p.falloff = falloff;
        p.radius = 1.;
        p.maxPoints = 4;
        bool ok = false;
        std::string error;
        const GeoDetail out = pointDeformed(source, pointsDetail(cloudPoints()), pointsDetail(translated(cloudPoints(), offset)), p, nullptr,
                                            &ok, &error);
        ASSERT_TRUE(ok) << error;
        expectNear(positionsOf(out), translated(positionsOf(source), offset));
    }
}

TEST(GeoDeformCaptureTest, PointDeformRotationRotatesGeometryAndNormals)
{
    const std::vector<V3> points = interiorPoints();
    std::vector<V3> normals;
    for (std::size_t i = 0; i < points.size(); ++i) {
        normals.push_back(i % 2 ? V3 { 0., 0., 1. } : V3 { 0.6, 0.8, 0. });
    }
    const GeoDetail source = pointsDetail(points, &normals);
    const double l = std::sqrt(1. + 4. + 9.);
    const std::array<double, 9> m = rotation({ 1. / l, 2. / l, 3. / l }, 35. * kPi / 180.);
    bool ok = false;
    std::string error;
    const GeoDetail out = pointDeformed(source, pointsDetail(cloudPoints()), pointsDetail(rotated(cloudPoints(), m)), pointDeformParams(), nullptr,
                                        &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(out), rotated(positionsOf(source), m));
    expectNear(normalsOf(out), rotated(normalsOf(source), m));
}

TEST(GeoDeformCaptureTest, PointDeformRecapturesOnlyWhenTheRestPointsChange)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const GeoDetail rest = pointsDetail(cloudPoints());
    const GeoPointDeformParams p = pointDeformParams();
    GeoCaptureCache cache;
    for (int frame = 0; frame < 4; ++frame) {
        const std::array<double, 9> m = rotation({ 0., 0., 1. }, 0.2 * frame);
        bool ok = false;
        std::string error;
        const GeoDetail out = pointDeformed(source, rest, pointsDetail(rotated(cloudPoints(), m)), p, &cache, &ok, &error);
        ASSERT_TRUE(ok) << error;
        expectNear(positionsOf(out), rotated(positionsOf(source), m));
    }
    EXPECT_EQ(cache.captureCount(), 1u);

    const GeoDetail newRest = pointsDetail(translated(cloudPoints(), { 0., 0.2, 0. }));
    bool ok = false;
    (void)pointDeformed(source, newRest, newRest, p, &cache, &ok);
    ASSERT_TRUE(ok);
    EXPECT_EQ(cache.captureCount(), 2u);
}

TEST(GeoDeformCaptureTest, PointDeformMismatchedCountsNameBoth)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    std::vector<V3> more = cloudPoints();
    more.push_back({ 2., 2., 2. });
    bool ok = true;
    std::string error;
    (void)pointDeformed(source, pointsDetail(cloudPoints()), pointsDetail(more), pointDeformParams(), nullptr, &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_NE(error.find("11"), std::string::npos) << error;
    EXPECT_NE(error.find("12"), std::string::npos) << error;
}

TEST(GeoDeformCaptureTest, LatticePointsModeIdenticalInputsLeaveGeometryUnchanged)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const GeoDetail cloud = pointsDetail(cloudPoints());
    bool ok = false;
    std::string error;
    const GeoDetail out = latticed(source, cloud, cloud, pointsLatticeParams(eGeoCaptureKernelWyvill), nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(out), positionsOf(source));
}

TEST(GeoDeformCaptureTest, LatticePointsModeTranslationTranslatesGeometry)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const V3 offset = { 0.5, -0.25, 1.25 };
    for (GeoCaptureKernelEnum kernel : kKernels) {
        SCOPED_TRACE((int)kernel);
        bool ok = false;
        std::string error;
        const GeoDetail out = latticed(source, pointsDetail(cloudPoints()), pointsDetail(translated(cloudPoints(), offset)), pointsLatticeParams(kernel),
                                       nullptr, &ok, &error);
        ASSERT_TRUE(ok) << error;
        expectNear(positionsOf(out), translated(positionsOf(source), offset));
    }
}

TEST(GeoDeformCaptureTest, LatticePointsModeVisualizesRadii)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const GeoDetail cloud = pointsDetail(cloudPoints());
    GeoLatticeParams p = pointsLatticeParams(eGeoCaptureKernelWyvill);
    p.visualizeRadii = true;
    bool ok = false;
    std::string error;
    const GeoDetail out = latticed(source, cloud, cloud, p, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    EXPECT_EQ(out.primitiveCount(), (GeoIndex)(3 * cloudPoints().size()));
    EXPECT_GT(out.pointCount(), source.pointCount());
}

TEST(GeoDeformCaptureTest, PointDeformPreSeparatedPiecesDeformIndependently)
{
    GeoDetailBuilder b;
    appendSquare(b, -3.);
    appendSquare(b, 3.);
    const GeoDetail source = b.finish();
    std::vector<V3> rest = driversAround(-3.);
    const std::vector<V3> restB = driversAround(3.);
    rest.insert(rest.end(), restB.begin(), restB.end());
    const V3 offset = { 0., 0.5, 0.25 };
    std::vector<V3> deformed = translated(driversAround(-3.), offset);
    deformed.insert(deformed.end(), restB.begin(), restB.end());
    const std::vector<V3> before = positionsOf(source);
    std::vector<V3> expected = before;
    for (std::size_t i = 0; i < 4; ++i) {
        for (std::size_t c = 0; c < 3; ++c) {
            expected[i][c] += offset[c];
        }
    }

    GeoPointDeformParams p = pointDeformParams();
    p.preSeparatePieces = true;
    bool ok = false;
    std::string error;
    const GeoDetail out = pointDeformed(source, pointsDetail(rest), pointsDetail(deformed), p, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(out), expected);

    p.preSeparatePieces = false;
    const GeoDetail together = pointDeformed(source, pointsDetail(rest), pointsDetail(deformed), p, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    const std::vector<V3> moved = positionsOf(together);
    double farthest = 0.;
    for (std::size_t i = 4; i < 8; ++i) {
        for (std::size_t c = 0; c < 3; ++c) {
            farthest = std::max(farthest, std::abs(moved[i][c] - before[i][c]));
        }
    }
    EXPECT_GT(farthest, 1e-3);
}

TEST(GeoDeformCaptureTest, PointDeformTransformsTheNamedAttributes)
{
    const GeoDetail base = pointsDetail(interiorPoints());
    GeoDetailBuilder b(base);
    GeoAttribute& dir = b.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "dir", eGeoStorageFloat32, 3, eGeoTypeInfoVector, false });
    std::vector<V3> dirs;
    b.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
        dir.set<float>((std::size_t)p, 1.f, 0);
        dirs.push_back({ 1., 0., 0. });
    });
    const GeoDetail source = b.finish();
    auto dirsOf = [](const GeoDetail& detail) {
        std::vector<V3> out;
        const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, "dir");
        if (!a) {
            return out;
        }
        detail.pointMap().forEachLive([&](GeoIndex, GeoOffset p) {
            out.push_back({ (double)a->get<float>((std::size_t)p, 0), (double)a->get<float>((std::size_t)p, 1), (double)a->get<float>((std::size_t)p, 2) });
        });

        return out;
    };
    const std::array<double, 9> m = rotation({ 0., 0., 1. }, 40. * kPi / 180.);
    const GeoDetail rest = pointsDetail(cloudPoints());
    const GeoDetail deformed = pointsDetail(rotated(cloudPoints(), m));
    GeoPointDeformParams p = pointDeformParams();
    bool ok = false;
    std::string error;
    const GeoDetail out = pointDeformed(source, rest, deformed, p, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(dirsOf(out), rotated(dirs, m));

    p.attributesToTransform = "N";
    const GeoDetail onlyNormals = pointDeformed(source, rest, deformed, p, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(dirsOf(onlyNormals), dirs);
    expectNear(positionsOf(onlyNormals), rotated(positionsOf(source), m));
}

TEST(GeoDeformCaptureTest, PointDeformMatchesReorderedPointsById)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const std::vector<V3> cloud = cloudPoints();
    std::vector<int> ids;
    for (std::size_t i = 0; i < cloud.size(); ++i) {
        ids.push_back(100 + 7 * (int)i);
    }
    const std::array<double, 9> m = rotation({ 0., 1., 0. }, 30. * kPi / 180.);
    const V3 offset = { 0.25, -0.5, 0.75 };
    const std::vector<V3> moved = translated(rotated(cloud, m), offset);
    const std::vector<V3> reversed(moved.rbegin(), moved.rend());
    const std::vector<int> reversedIds(ids.rbegin(), ids.rend());

    bool ok = false;
    std::string error;
    const GeoDetail out = pointDeformed(source, idPointsDetail(cloud, ids), idPointsDetail(reversed, reversedIds), pointDeformParams(), nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(out), translated(rotated(positionsOf(source), m), offset));

    std::vector<int> missing = reversedIds;
    missing[0] = 1;
    (void)pointDeformed(source, idPointsDetail(cloud, ids), idPointsDetail(reversed, missing), pointDeformParams(), nullptr, &ok, &error);
    EXPECT_FALSE(ok);
}

TEST(GeoDeformCaptureTest, PointDeformCaptureOnlyFeedsALaterDeformOnly)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const GeoDetail rest = pointsDetail(cloudPoints());
    const V3 offset = { -0.5, 0.25, 0.5 };
    const GeoDetail deformed = pointsDetail(translated(cloudPoints(), offset));

    GeoPointDeformParams capture = pointDeformParams();
    capture.mode = eGeoPointDeformModeCapture;
    bool ok = false;
    std::string error;
    const GeoDetail captured = pointDeformed(source, rest, deformed, capture, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(captured), positionsOf(source));
    const GeoAttribute* points = captured.findAttribute(eGeoAttribClassPoint, kGeoPointDeformCapturePointsAttribute);
    const GeoAttribute* weights = captured.findAttribute(eGeoAttribClassPoint, kGeoPointDeformCaptureWeightsAttribute);
    ASSERT_TRUE(points != nullptr);
    ASSERT_TRUE(weights != nullptr);
    EXPECT_TRUE(points->isArray());
    EXPECT_TRUE(weights->isArray());

    // So small a Radius captures nothing afresh, so any motion comes from the capture attributes.
    GeoPointDeformParams deform = pointDeformParams();
    deform.mode = eGeoPointDeformModeDeform;
    deform.radius = 1e-3;
    deform.minPoints = 0;
    const GeoDetail out = pointDeformed(captured, rest, deformed, deform, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(out), translated(positionsOf(source), offset));
    EXPECT_TRUE(out.findAttribute(eGeoAttribClassPoint, kGeoPointDeformCapturePointsAttribute) == nullptr);
    EXPECT_TRUE(out.findAttribute(eGeoAttribClassPoint, kGeoPointDeformCaptureWeightsAttribute) == nullptr);

    deform.deleteCaptureAttributes = false;
    const GeoDetail kept = pointDeformed(captured, rest, deformed, deform, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    EXPECT_TRUE(kept.findAttribute(eGeoAttribClassPoint, kGeoPointDeformCapturePointsAttribute) != nullptr);

    const GeoDetail fresh = pointDeformed(source, rest, deformed, deform, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(fresh), positionsOf(source));
}

TEST(GeoDeformCaptureTest, ConcurrentRequestsForOneKeyCaptureOnce)
{
    GeoCaptureCache cache;
    const GeoCaptureKey key { 1, 2, 3 };
    std::atomic<int> runs(0);
    std::atomic<int> arrived(0);
    constexpr int kThreads = 8;
    const GeoCaptureCache::CaptureFunc capture = [&](std::string*) -> GeoCaptureConstPtr {
        ++runs;
        // Hold the capture open until every thread has asked for the key, so all of them overlap it.
        while (arrived.load() < kThreads) {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        auto result = std::make_shared<GeoCapture>();
        result->weights.push_back(0.5);

        return result;
    };
    std::vector<GeoCaptureConstPtr> results(static_cast<std::size_t>(kThreads));
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            ++arrived;
            std::string error;
            results[(std::size_t)t] = cache.findOrCapture(key, capture, &error);
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    EXPECT_EQ(runs.load(), 1);
    EXPECT_EQ(cache.captureCount(), 1u);
    EXPECT_EQ(cache.size(), 1u);
    for (const GeoCaptureConstPtr& r : results) {
        EXPECT_TRUE(r == results[0]);
        EXPECT_TRUE(r != nullptr);
    }
}

TEST(GeoDeformCaptureTest, ConcurrentWaitersShareACaptureFailure)
{
    GeoCaptureCache cache;
    const GeoCaptureKey key { 4, 5, 6 };
    std::atomic<int> arrived(0);
    constexpr int kThreads = 4;
    const GeoCaptureCache::CaptureFunc capture = [&](std::string* error) -> GeoCaptureConstPtr {
        while (arrived.load() < kThreads) {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        *error = "no capture";

        return GeoCaptureConstPtr();
    };
    std::vector<std::string> errors(static_cast<std::size_t>(kThreads));
    std::vector<char> failed(static_cast<std::size_t>(kThreads), 0);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            ++arrived;
            failed[(std::size_t)t] = cache.findOrCapture(key, capture, &errors[(std::size_t)t]) == nullptr;
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    EXPECT_EQ(cache.size(), 0u);
    for (int t = 0; t < kThreads; ++t) {
        EXPECT_TRUE(failed[(std::size_t)t]);
        EXPECT_EQ(errors[(std::size_t)t], "no capture");
    }
}

TEST(GeoDeformCaptureTest, PointDeformFromSeveralThreadsCapturesOnceWithOneResult)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const GeoDetail rest = pointsDetail(cloudPoints());
    const V3 offset = { 0.3, -0.6, 0.9 };
    const GeoDetail deformed = pointsDetail(translated(cloudPoints(), offset));
    const GeoPointDeformParams p = pointDeformParams();
    GeoCaptureCache cache;
    constexpr int kThreads = 6;
    std::vector<std::vector<V3>> outputs(static_cast<std::size_t>(kThreads));
    std::vector<char> oks(static_cast<std::size_t>(kThreads), 0);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            bool ok = false;
            outputs[(std::size_t)t] = positionsOf(pointDeformed(source, rest, deformed, p, &cache, &ok));
            oks[(std::size_t)t] = ok;
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    EXPECT_EQ(cache.captureCount(), 1u);
    for (int t = 0; t < kThreads; ++t) {
        EXPECT_TRUE(oks[(std::size_t)t]);
        EXPECT_EQ(outputs[(std::size_t)t], outputs[0]);
    }
    expectNear(outputs[0], translated(positionsOf(source), offset));
}

TEST(GeoDeformCaptureTest, PointDeformMatchesIdsBeyondDoublePrecision)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const std::vector<V3> cloud = cloudPoints();
    // Consecutive ids above 2^53 that double rounding would merge in pairs.
    const std::int64_t base = (std::int64_t)1 << 53;
    std::vector<std::int64_t> ids;
    for (std::size_t i = 0; i < cloud.size(); ++i) {
        ids.push_back(base + (std::int64_t)i);
    }
    const V3 offset = { 0.25, -0.5, 0.75 };
    const std::vector<V3> moved = translated(cloud, offset);
    const std::vector<V3> reversed(moved.rbegin(), moved.rend());
    const std::vector<std::int64_t> reversedIds(ids.rbegin(), ids.rend());
    const GeoDetail rest = int64IdPointsDetail(cloud, ids);
    const GeoDetail deformed = int64IdPointsDetail(reversed, reversedIds);

    bool ok = false;
    std::string error;
    const GeoDetail out = pointDeformed(source, rest, deformed, pointDeformParams(), nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(out), translated(positionsOf(source), offset));

    GeoPointDeformParams capture = pointDeformParams();
    capture.mode = eGeoPointDeformModeCapture;
    const GeoDetail captured = pointDeformed(source, rest, rest, capture, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    GeoPointDeformParams deform = pointDeformParams();
    deform.mode = eGeoPointDeformModeDeform;
    const GeoDetail fromAttributes = pointDeformed(captured, rest, deformed, deform, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(fromAttributes), translated(positionsOf(source), offset));
}

TEST(GeoDeformCaptureTest, PointDeformAcceptsTheLargestPointCounts)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const V3 offset = { -0.4, 0.2, 0.1 };
    GeoPointDeformParams p = pointDeformParams();
    p.minPoints = std::numeric_limits<int>::max();
    p.maxPoints = std::numeric_limits<int>::max();
    bool ok = false;
    std::string error;
    const GeoDetail out = pointDeformed(source, pointsDetail(cloudPoints()), pointsDetail(translated(cloudPoints(), offset)), p, nullptr, &ok, &error);
    ASSERT_TRUE(ok) << error;
    expectNear(positionsOf(out), translated(positionsOf(source), offset));
}

TEST(GeoDeformCaptureTest, LatticeUnrepresentableDivisionsFailCleanly)
{
    const GeoDetail source = pointsDetail(interiorPoints());
    const GeoDetail cage = pointsDetail(latticePoints(2));
    GeoLatticeParams p = latticeParams(eGeoLatticeInterpolationLinear);
    p.divisions = { std::numeric_limits<int>::max(), 2, 2 };
    bool ok = true;
    std::string error;
    (void)latticed(source, cage, cage, p, nullptr, &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_FALSE(error.empty());

    p.divisions = { 1 << 21, 1 << 21, 1 << 22 };
    ok = true;
    error.clear();
    (void)latticed(source, cage, cage, p, nullptr, &ok, &error);
    EXPECT_FALSE(ok);
    EXPECT_NE(error.find("grid points"), std::string::npos) << error;
}
