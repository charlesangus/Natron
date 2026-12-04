/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include <cmath>
#include <numbers>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/PupilTerms.h"
#include "Engine/Optics/Trace.h"

using namespace Natron::Optics;

namespace {

Surface
surface(SurfaceType type,
        double radius,
        double spacing,
        double semiDiameter,
        double nd = 1.,
        double vd = 0.)
{
    Surface s;
    s.type = type;
    s.curvature = radius == 0. ? 0. : 1. / radius;
    s.spacing = spacing;
    s.semiDiameter = semiDiameter;
    s.nd = nd;
    s.vd = vd;

    return s;
}

// A stop 1 mm before an equiconvex lens of focal length near 100 mm, the stop at z = 0.
Prescription
biconvex()
{
    Prescription lens;
    lens.surfaces.push_back(surface(SurfaceType::Stop, 0., 1., 10.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, 100., 1., 12., 1.5, 60.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, -100., 100., 12.));

    return lens;
}

const GlassCatalogue kNoCatalogue;

struct Footprint {
    double meanX = 0.;
    double meanY = 0.;
    double variance = 0.;
};

// Where rays through the stop points (x, y in stop radii, direction along +z) land on an image plane at z.
Footprint
footprint(const TraceSystem& base,
          const std::vector<std::pair<double, double>>& points,
          double z,
          const PupilTerms* terms,
          double fieldX)
{
    TraceSystem system = base;
    system.setImagePlaneZ(z);
    std::vector<std::pair<double, double>> hits;
    Footprint f;
    for (const auto& p : points) {
        const TraceResult r = system.traceSequential(system.rayAtFrontSurface(10. * p.first, 10. * p.second, Vec3 { 0., 0., 1. }), 0, terms, fieldX, 0., 1);
        EXPECT_TRUE(r.valid);
        hits.push_back({ r.ray.position.x, r.ray.position.y });
        f.meanX += r.ray.position.x / points.size();
        f.meanY += r.ray.position.y / points.size();
    }
    for (const auto& h : hits) {
        f.variance += ((h.first - f.meanX) * (h.first - f.meanX) + (h.second - f.meanY) * (h.second - f.meanY)) / hits.size();
    }

    return f;
}

// The image plane z that minimises the footprint's variance: it is quadratic in z, so three samples
// give it exactly.
double
bestFocus(const TraceSystem& system,
          const std::vector<std::pair<double, double>>& points,
          const PupilTerms* terms,
          double fieldX)
{
    const double z0 = system.imagePlaneZ();
    const double a = footprint(system, points, z0 - 1., terms, fieldX).variance;
    const double b = footprint(system, points, z0, terms, fieldX).variance;
    const double c = footprint(system, points, z0 + 1., terms, fieldX).variance;
    const double curvature = 0.5 * (a + c) - b;
    const double slope = 0.5 * (c - a);

    return z0 - slope / (2. * curvature);
}

std::vector<std::pair<double, double>>
fan(bool tangential)
{
    std::vector<std::pair<double, double>> points;
    for (int i = -8; i <= 8; ++i) {
        const double t = 0.5 * i / 8.;
        points.push_back(tangential ? std::make_pair(t, 0.) : std::make_pair(0., t));
    }

    return points;
}

std::vector<std::pair<double, double>>
disc()
{
    std::vector<std::pair<double, double>> points;
    for (int iy = -6; iy <= 6; ++iy) {
        for (int ix = -6; ix <= 6; ++ix) {
            const double x = 0.5 * ix / 6., y = 0.5 * iy / 6.;
            if (x * x + y * y <= 0.25) {
                points.push_back({ x, y });
            }
        }
    }

    return points;
}

TraceSystem
makeSystem()
{
    return TraceSystem(biconvex(), kNoCatalogue, std::string(), 0., { kWavelengthDNm });
}

} // namespace

TEST(OpticsPupilTerms, ZeroTermsTraceBitIdentically)
{
    const TraceSystem system = makeSystem();
    PupilTerms zero;
    zero.impressionPower = 4.;
    zero.lobeCount = 5.;
    EXPECT_TRUE(zero.neutral());
    for (const auto& p : disc()) {
        const Ray ray = system.rayAtFrontSurface(10. * p.first, 10. * p.second, Vec3 { 0.01, 0., 1. });
        const TraceResult plain = system.traceSequential(ray, 0);
        const TraceResult termed = system.traceSequential(ray, 0, &zero, 0.7, 0.2, 0);
        ASSERT_EQ(plain.valid, termed.valid);
        EXPECT_EQ(plain.ray.position.x, termed.ray.position.x);
        EXPECT_EQ(plain.ray.position.y, termed.ray.position.y);
        EXPECT_EQ(plain.ray.position.z, termed.ray.position.z);
        EXPECT_EQ(plain.ray.direction.x, termed.ray.direction.x);
    }
}

TEST(OpticsPupilTerms, FieldCurvatureMovesBestFocusByItsAmount)
{
    const TraceSystem system = makeSystem();
    const auto points = disc();
    PupilTerms terms;
    terms.fieldCurvature = 0.05;
    const double plain = bestFocus(system, points, nullptr, 1.);
    const double bent = bestFocus(system, points, &terms, 1.);
    EXPECT_NEAR(plain - bent, 0.05, 0.05 * 0.01);
    EXPECT_NEAR(bestFocus(system, points, &terms, 0.), plain, 1e-9);
}

TEST(OpticsPupilTerms, AstigmatismSplitsTangentialAndSagittalFoci)
{
    const TraceSystem system = makeSystem();
    PupilTerms terms;
    terms.astigmatism = 0.05;
    const double tangential = bestFocus(system, fan(true), &terms, 1.) - bestFocus(system, fan(true), nullptr, 1.);
    const double sagittal = bestFocus(system, fan(false), &terms, 1.) - bestFocus(system, fan(false), nullptr, 1.);
    EXPECT_NEAR(tangential - sagittal, -0.05, 0.05 * 0.02);
}

TEST(OpticsPupilTerms, ComaShiftsTheCentroidLinearlyWithFieldAndFlipsWithSign)
{
    const TraceSystem system = makeSystem();
    const auto points = disc();
    const double z = system.imagePlaneZ();
    const double plain = footprint(system, points, z, nullptr, 0.).meanX;
    double shift[3];
    const double fields[3] = { 0.5, 1., 2. };
    for (int i = 0; i < 3; ++i) {
        PupilTerms terms;
        terms.coma = 0.05;
        shift[i] = footprint(system, points, z, &terms, fields[i]).meanX - plain;
    }
    EXPECT_GT(std::fabs(shift[1]), 1e-6);
    EXPECT_NEAR(shift[0] * 2., shift[1], std::fabs(shift[1]) * 1e-6);
    EXPECT_NEAR(shift[1] * 2., shift[2], std::fabs(shift[2]) * 1e-6);
    PupilTerms negative;
    negative.coma = -0.05;
    EXPECT_NEAR(footprint(system, points, z, &negative, 1.).meanX - plain, -shift[1], std::fabs(shift[1]) * 1e-6);
}

TEST(OpticsPupilTerms, ThreeLobesGiveThreeFoldSymmetry)
{
    const TraceSystem system = makeSystem();
    PupilTerms terms;
    terms.lobes = 0.05;
    terms.lobeCount = 3.;
    terms.lobePower = 3.;
    const double pi = std::numbers::pi;
    double largest = 0.;
    for (int k = 0; k < 9; ++k) {
        const double phi = 0.3 + k * 0.4;
        const double r = 0.6;
        double dx[3], dy[3];
        for (int turn = 0; turn < 3; ++turn) {
            const double a = phi + turn * 2. * pi / 3.;
            const Ray ray = system.rayAtFrontSurface(10. * r * std::cos(a), 10. * r * std::sin(a), Vec3 { 0., 0., 1. });
            const TraceResult plain = system.traceSequential(ray, 0);
            const TraceResult lobed = system.traceSequential(ray, 0, &terms, 0., 0., 1);
            ASSERT_TRUE(plain.valid && lobed.valid);
            const double ex = lobed.ray.position.x - plain.ray.position.x, ey = lobed.ray.position.y - plain.ray.position.y;
            const double c = std::cos(-turn * 2. * pi / 3.), s = std::sin(-turn * 2. * pi / 3.);
            dx[turn] = c * ex - s * ey;
            dy[turn] = s * ex + c * ey;
            largest = std::max(largest, std::hypot(ex, ey));
        }
        for (int turn = 1; turn < 3; ++turn) {
            EXPECT_NEAR(dx[turn], dx[0], 1e-9);
            EXPECT_NEAR(dy[turn], dy[0], 1e-9);
        }
    }
    EXPECT_GT(largest, 1e-6);
}

TEST(OpticsPupilTerms, LobePatternIsHalfATurnFromTheLobeAngle)
{
    const double pi = std::numbers::pi;
    PupilTerms odd;
    odd.lobes = 0.05;
    odd.lobeCount = 3.;
    odd.lobePower = 3.;
    odd.lobeAngle = 0.4;
    const double peak = 0.05 * std::pow(0.6, 3.);
    EXPECT_NEAR(odd.deltaZ(0.6, odd.lobeAngle + pi, 0., 0., 1), peak, 1e-12) << "an odd count peaks on the far side of Lobe Angle";
    EXPECT_NEAR(odd.deltaZ(0.6, odd.lobeAngle, 0., 0., 1), -peak, 1e-12);
    PupilTerms even = odd;
    even.lobeCount = 4.;
    EXPECT_NEAR(even.deltaZ(0.6, even.lobeAngle, 0., 0., 1), peak, 1e-12) << "an even count is unchanged by the half turn";
    EXPECT_NEAR(even.deltaZ(0.6, even.lobeAngle + pi, 0., 0., 1), peak, 1e-12);
}

TEST(OpticsPupilTerms, DeltaZEvaluatesEachTerm)
{
    PupilTerms t;
    t.impression = 0.02;
    t.impressionPower = 2.;
    EXPECT_NEAR(t.deltaZ(0.5, 1., 0., 0., 1), 0.02 * std::pow(0.5, 4.), 1e-15);
    PupilTerms ca;
    ca.caGreenMagenta = 0.04;
    ca.caRedBlue = 0.02;
    EXPECT_TRUE(ca.chromatic());
    EXPECT_NEAR(ca.deltaZ(0., 0., 0., 0., 0), 0.01, 1e-15);
    EXPECT_NEAR(ca.deltaZ(0., 0., 0., 0., 1), 0.04, 1e-15);
    EXPECT_NEAR(ca.deltaZ(0., 0., 0., 0., 2), -0.01, 1e-15);
    PupilTerms z;
    z.zonalRipple = 0.03;
    z.rippleRings = 2.;
    EXPECT_NEAR(z.deltaZ(0.5, 0., 0., 0., 1), 0.03 * std::sin(std::numbers::pi), 1e-15);
}
