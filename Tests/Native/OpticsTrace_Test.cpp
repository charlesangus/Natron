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

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <numbers>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Optics/Coating.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Optics/TraceDelta.h"
#include "Engine/Optics/ZemaxParser.h"

using namespace Natron::Optics;

namespace {

const char* const kTriplet = NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx";
const char* const kArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kZoom = NATRON_TESTS_FIXTURES_DIR "/optics/aspheric-zoom-position2.zmx";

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

// A stop 1 mm before an equiconvex lens: R 100, 1 mm thick, n 1.5, so a thin-lens focal length
// of 1 / ((n - 1) (1 / R1 - 1 / R2)) = 100 mm.
Prescription
biconvex()
{
    Prescription lens;
    lens.surfaces.push_back(surface(SurfaceType::Stop, 0., 1., 10.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, 100., 1., 12., 1.5, 60.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, -100., 100., 12.));

    return lens;
}

Prescription
load(const char* path)
{
    Prescription lens;
    LensFileError error;
    if (!loadLensFile(path, &lens, &error)) {
        ADD_FAILURE() << error.text();
    }

    return lens;
}

// Where a meridional ray in x-z crosses the axis.
double
axisCrossingZ(const Ray& ray)
{
    return ray.position.z - ray.position.x * ray.direction.z / ray.direction.x;
}

const GlassCatalogue kNoCatalogue;

} // namespace

TEST(OpticsTrace, ParaxialRayMeetsTheThinLensFocus)
{
    const TraceSystem system(biconvex(), kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    const TraceResult r = system.traceSequential(Ray { Vec3 { 0.05, 0., -1. }, Vec3 { 0., 0., 1. } }, 0);
    ASSERT_TRUE(r.valid);
    // From the lens's mid-plane, z = 1.5.
    EXPECT_NEAR(axisCrossingZ(r.ray) - 1.5, 100., 0.5);
}

TEST(OpticsTrace, OnAxisRaysPassEveryBuiltinUndeviated)
{
    for (const std::string& id : builtinLensIds()) {
        Prescription lens;
        ASSERT_TRUE(builtinLens(id, &lens));
        const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { 450., 550., 650. });
        for (int w = 0; w < 3; ++w) {
            const TraceResult r = system.traceSequential(system.rayAtFrontSurface(0., 0., Vec3 { 0., 0., 1. }), w);
            ASSERT_TRUE(r.valid) << id;
            EXPECT_NEAR(r.ray.position.x, 0., 1e-12) << id;
            EXPECT_NEAR(r.ray.position.y, 0., 1e-12) << id;
            EXPECT_NEAR(r.ray.direction.z, 1., 1e-12) << id;
            EXPECT_LT(r.rrel, 1e-12) << id;
        }
    }
}

TEST(OpticsTrace, AsphereNewtonSolveConverges)
{
    const Prescription lens = load(kZoom);
    const Surface& s = lens.surfaces[0];
    ASSERT_EQ(s.type, SurfaceType::EvenAsphere);
    const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    for (double h = 0.; h <= 11.; h += 1.) {
        const Ray ray { Vec3 { h, 0.5 * h, -2. }, Vec3 { 0.05, -0.02, 1. } };
        SurfaceHit hit;
        ASSERT_TRUE(system.intersect(0, ray, &hit)) << h;
        const double r = std::hypot(hit.position.x, hit.position.y);
        const double c = s.curvature;
        double sag = c * r * r / (1. + std::sqrt(1. - (1. + s.conic) * c * c * r * r));
        for (size_t i = 0; i < s.coefficients.size(); ++i) {
            sag += s.coefficients[i] * std::pow(r, 2. * i + 2.);
        }
        EXPECT_NEAR(hit.position.z, sag, 1e-6) << h;
    }
    const TraceResult r = system.traceSequential(system.rayAtFrontSurface(1., 0.5, Vec3 { 0., 0., 1. }), 0);
    EXPECT_TRUE(r.valid);
}

TEST(OpticsTrace, HighOrderAsphereTermsShapeTheSurface)
{
    for (const char* type : { "XASPHERE", "XOSPHERE" }) {
        std::string text = std::string("SURF 0\n  DISZ INFINITY\nSURF 1\n  TYPE ") + type + "\n  CURV 0.02\n  XDAT 1 20\n  XDAT 2 6\n";
        for (int term = 1; term <= 20; ++term) {
            text += "  XDAT " + std::to_string(term + 2) + " " + (term % 2 ? "0.002" : "-0.001") + "\n";
        }
        text += "  DISZ 2\n  GLAS ___BLANK 1 0 1.5 60\n  DIAM 6\nSURF 2\n  STOP\n  DISZ 10\n  DIAM 4\nSURF 3\n  DISZ 0\n";
        Prescription lens;
        LensFileError error;
        ASSERT_TRUE(parseZemax(text, &lens, &error)) << error.text();
        const Surface& s = lens.surfaces[0];
        ASSERT_EQ(s.coefficients.size(), 20u) << type;
        const bool odd = s.type == SurfaceType::ExtendedOddAsphere;
        const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
        for (double h = 0.; h <= 5.5; h += 0.5) {
            const Ray ray { Vec3 { h, 0.25 * h, -2. }, Vec3 { 0.01, -0.02, 1. } };
            SurfaceHit hit;
            ASSERT_TRUE(system.intersect(0, ray, &hit)) << type << " " << h;
            const double r = std::hypot(hit.position.x, hit.position.y);
            const double c = s.curvature;
            double sag = c * r * r / (1. + std::sqrt(1. - (1. + s.conic) * c * c * r * r));
            for (int term = 1; term <= 20; ++term) {
                sag += (term % 2 ? 0.002 : -0.001) * std::pow(r / 6., odd ? term : 2 * term);
            }
            EXPECT_NEAR(hit.position.z, sag, 1e-6) << type << " " << h;
        }
    }
}

TEST(OpticsTrace, UseAsphericOffTracesTheVertexSphere)
{
    const Prescription lens = load(kZoom);
    TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    const Ray ray { Vec3 { 10., 0., -2. }, Vec3 { 0., 0., 1. } };
    SurfaceHit aspheric, spherical;
    ASSERT_TRUE(system.intersect(0, ray, &aspheric));
    system.setUseAspheric(false);
    ASSERT_TRUE(system.intersect(0, ray, &spherical));
    const double radius = 1. / lens.surfaces[0].curvature;
    EXPECT_NEAR(spherical.position.z, radius - std::sqrt(radius * radius - 100.), 1e-9);
    EXPECT_GT(std::fabs(aspheric.position.z - spherical.position.z), 1e-3);
}

// A CylinderX surface curves in y only, so a ray offset in x meets it at its vertex plane.
TEST(OpticsTrace, UseAsphericOffKeepsCylinders)
{
    Prescription lens;
    lens.surfaces.push_back(surface(SurfaceType::CylinderX, 50., 2., 20., 1.5, 60.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 50., 20.));
    TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    system.setUseAspheric(false);
    const Ray ray { Vec3 { 10., 0., -2. }, Vec3 { 0., 0., 1. } };
    SurfaceHit hit;
    ASSERT_TRUE(system.intersect(0, ray, &hit));
    EXPECT_NEAR(hit.position.z, 0., 1e-9);
}

TEST(OpticsTrace, TenSurfaceLensGhostPairs)
{
    // Glass after surfaces 0, 2, 5, 7 and 8 (a different glass), so every surface but the stop
    // separates two media.
    const double nd[10] = { 1.5, 1., 1.6, 1., 1., 1.5, 1., 1.5, 1.7, 1. };
    Prescription lens;
    for (int i = 0; i < 10; ++i) {
        lens.surfaces.push_back(surface(i == 4 ? SurfaceType::Stop : SurfaceType::Standard, 50., 2., 10., nd[i], nd[i] > 1. ? 50. : 0.));
    }
    const std::vector<GhostPath> ghosts = enumerateGhosts(lens);
    // 4 surfaces before the stop and 5 after: C(4, 2) + C(5, 2).
    EXPECT_EQ(ghosts.size(), 16u);
    for (const GhostPath& g : ghosts) {
        EXPECT_LT(g.bounce2, g.bounce1);
        EXPECT_NE(g.bounce1, 4);
        EXPECT_NE(g.bounce2, 4);
        EXPECT_EQ(g.bounce1 < 4, g.bounce2 < 4);
    }
}

TEST(OpticsTrace, GhostsSkipSurfacesWithTheSameMediumOnBothSides)
{
    // Surfaces 1 and 2 are air to air, 5 cements two pieces of the same glass.
    const double nd[7] = { 1.5, 1., 1., 1., 1.5, 1.5, 1. };
    Prescription lens;
    for (int i = 0; i < 7; ++i) {
        lens.surfaces.push_back(surface(i == 3 ? SurfaceType::Stop : SurfaceType::Standard, 50., 2., 10., nd[i], nd[i] > 1. ? 50. : 0.));
    }
    const std::vector<GhostPath> ghosts = enumerateGhosts(lens);
    // Before the stop only 0 and 1 reflect; after it 4 and 6.
    const std::vector<GhostPath> expected = { { 1, 0 }, { 6, 4 } };
    EXPECT_EQ(ghosts, expected);

    // Equal nd with a different Vd is a different medium.
    lens.surfaces[5].vd = 30.;
    EXPECT_EQ(enumerateGhosts(lens).size(), 4u);
}

// The glass matched for nd 1.52 is P-BK7 (nd 1.5164); traced with its own index the lens would
// focus 0.82 mm away from the plane focusTo computes from nd. Spherical aberration moves a ray at
// 0.1 mm from the axis by under 2e-4 mm.
TEST(OpticsTrace, FocusToThenTraceLandsInFocusWithACatalogueGlass)
{
    GlassCatalogue catalogue;
    std::string error;
    ASSERT_TRUE(catalogue.load(NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json", &error)) << error;
    Prescription lens = biconvex();
    lens.surfaces[1].nd = 1.52;
    lens.surfaces[1].vd = 64.;
    TraceSystem system(lens, catalogue, "Schott", 0., { kWavelengthDNm });
    ASSERT_TRUE(system.media()[1].glass.has_value());
    EXPECT_EQ(system.media()[1].glass->name, "P-BK7");

    // The stop is the first surface, so the entrance pupil is at z = 0.
    const double distance = 1000.;
    double imagePlaneZ = 0.;
    ASSERT_TRUE(focusTo(lens, distance, &imagePlaneZ, &error)) << error;
    system.setImagePlaneZ(imagePlaneZ);
    const double h = 0.1;
    const double length = std::hypot(h, distance);
    const TraceResult r = system.traceSequential(Ray { Vec3 { 0., 0., -distance }, Vec3 { h / length, 0., distance / length } }, 0);
    ASSERT_TRUE(r.valid);
    EXPECT_NEAR(r.ray.position.z, imagePlaneZ, 1e-9);
    EXPECT_NEAR(axisCrossingZ(r.ray), imagePlaneZ, 1e-3);
}

TEST(OpticsTrace, RayPastTheClearApertureHasRrelAboveOne)
{
    const Prescription lens = load(kTriplet);
    const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    const double semi = lens.surfaces[0].semiDiameter;
    const TraceResult outside = system.traceSequential(system.rayAtFrontSurface(1.05 * semi, 0., Vec3 { 0., 0., 1. }), 0);
    EXPECT_GT(outside.rrel, 1.);
    const TraceResult inside = system.traceSequential(system.rayAtFrontSurface(0.1 * semi, 0., Vec3 { 0., 0., 1. }), 0);
    ASSERT_TRUE(inside.valid);
    EXPECT_LT(inside.rrel, 1.);
    EXPECT_LT(std::hypot(inside.stopX, inside.stopY), 1.);
}

TEST(OpticsTrace, ImagePlaneIsTheFilesImageDistance)
{
    const Prescription lens = load(kTriplet);
    const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    EXPECT_DOUBLE_EQ(system.imagePlaneZ(), lens.layout().back().vertexZ + 41.2372);
}

TEST(OpticsTrace, TotalInternalReflectionInvalidates)
{
    // A ray parallel to the axis at height 10 meets the R -12 exit surface at asin(10 / 12) = 56
    // degrees, past the 41.8 degree critical angle of n 1.5.
    Prescription lens;
    lens.surfaces.push_back(surface(SurfaceType::Stop, 0., 1., 12.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 5., 12., 1.5, 60.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, -12., 10., 12.));
    const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    EXPECT_FALSE(system.traceSequential(Ray { Vec3 { 10., 0., -1. }, Vec3 { 0., 0., 1. } }, 0).valid);
    EXPECT_TRUE(system.traceSequential(Ray { Vec3 { 2., 0., -1. }, Vec3 { 0., 0., 1. } }, 0).valid);
}

TEST(OpticsCoating, UncoatedNormalIncidenceIsFresnel)
{
    const double n1 = 1., n2 = 1.62;
    const double expected = std::pow((n1 - n2) / (n1 + n2), 2.);
    EXPECT_NEAR(surfaceReflectance(Coating(), 0., 550., n1, n2), expected, 1e-6);
    EXPECT_NEAR(surfaceReflectance(Coating(), 0., 550., n2, n1), expected, 1e-6);
}

TEST(OpticsCoating, QuarterWaveCoatingReflectsLessThanUncoated)
{
    const Coating mgf2 { 550., 1.38 };
    const double coated = surfaceReflectance(mgf2, 0., 550., 1., 1.52);
    const double uncoated = surfaceReflectance(Coating(), 0., 550., 1., 1.52);
    EXPECT_LT(coated, uncoated);
    EXPECT_GT(coated, 0.);
    // Away from its design wavelength the film cancels less.
    EXPECT_LT(coated, surfaceReflectance(mgf2, 0., 400., 1., 1.52));
}

// A 100 nm film of n 1.38 on n 1.52 at 45 degrees. Inside the film sin(theta1) = sin(45) / 1.38, so
// the round trip 2 n1 d cos(theta1) is half a wave at 4 * 1.38 * 100 * 0.85875 = 474.03 nm, where the
// exact Airy reflectance (s and p averaged) has its minimum, 0.018959. The two-beam film keeps
// only the first reflection off the substrate, and realflare's p transmission, so it reads higher.
TEST(OpticsCoating, ObliqueFilmMinimumIsAtTheHalfWaveRoundTrip)
{
    const double theta = std::numbers::pi / 4., d = 100., n1 = 1.38;
    const double cosTheta1 = std::sqrt(1. - 0.5 / (n1 * n1));
    const double minimum = 4. * n1 * d * cosTheta1;
    EXPECT_NEAR(minimum, 474.03, 0.01);
    const double atMinimum = fresnelAntiReflection(theta, minimum, d, 1., n1, 1.52);
    EXPECT_LT(atMinimum, fresnelAntiReflection(theta, minimum - 5., d, 1., n1, 1.52));
    EXPECT_LT(atMinimum, fresnelAntiReflection(theta, minimum + 5., d, 1., n1, 1.52));
    EXPECT_NEAR(atMinimum, 0.018959, 0.006);
}

TEST(OpticsCoating, PastTheCriticalAngleEverythingReflects)
{
    const Coating film { 550., 1.38 };
    // The critical angle from n 1.5 into air is asin(1 / 1.5), 41.8 degrees.
    const double theta = 45. * std::numbers::pi / 180.;
    EXPECT_EQ(surfaceReflectance(Coating(), theta, 550., 1.5, 1.), 1.);
    EXPECT_EQ(surfaceReflectance(film, theta, 550., 1.5, 1.), 1.);
    const double below = 40. * std::numbers::pi / 180.;
    EXPECT_LT(surfaceReflectance(Coating(), below, 550., 1.5, 1.), 1.);
    EXPECT_LT(surfaceReflectance(film, below, 550., 1.5, 1.), 1.);
}

TEST(OpticsCoating, SameMediumReflectsNothing)
{
    EXPECT_EQ(surfaceReflectance(Coating(), 0.3, 550., 1.5, 1.5), 0.);
    EXPECT_EQ(surfaceReflectance(Coating { 550., 1.38 }, 0.3, 550., 1.5, 1.5), 0.);
    EXPECT_EQ(surfaceReflectance(Coating(), 0.3, 550., 1., 1.), 0.);
}

TEST(OpticsCoating, GenerationIsSeededAndSkipsTheStop)
{
    const Prescription lens = load(kTriplet);
    const Range wavelengths { 400., 700. };
    const Range iors { 1.38, 1.9 };
    const std::vector<Coating> a = generateCoatings(lens, 7, wavelengths, iors);
    const std::vector<Coating> b = generateCoatings(lens, 7, wavelengths, iors);
    const std::vector<Coating> c = generateCoatings(lens, 8, wavelengths, iors);
    ASSERT_EQ(a.size(), lens.surfaces.size());
    bool differs = false;
    for (size_t i = 0; i < a.size(); ++i) {
        EXPECT_EQ(a[i].wavelengthNm, b[i].wavelengthNm);
        EXPECT_EQ(a[i].ior, b[i].ior);
        differs = differs || a[i].ior != c[i].ior;
        if (lens.surfaces[i].type == SurfaceType::Stop) {
            EXPECT_FALSE(a[i].present());
            continue;
        }
        // Every other triplet surface separates air and glass.
        ASSERT_TRUE(a[i].present()) << i;
        EXPECT_GE(a[i].wavelengthNm, 400.);
        EXPECT_LE(a[i].wavelengthNm, 700.);
        EXPECT_EQ(a[i].wavelengthNm, std::round(a[i].wavelengthNm));
        EXPECT_GE(a[i].ior, 1.38);
        EXPECT_LT(a[i].ior, 1.9);
    }
    EXPECT_TRUE(differs);
}

TEST(OpticsCoating, SameMediumSurfacesGetNone)
{
    Prescription lens;
    lens.surfaces.push_back(surface(SurfaceType::Standard, 50., 2., 10., 1.6, 40.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, -50., 2., 10., 1.5, 60.));
    lens.surfaces.push_back(surface(SurfaceType::Stop, 0., 2., 10.));
    lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 2., 10.));
    const std::vector<Coating> c = generateCoatings(lens, 1, Range { 500., 600. }, Range { 1.38, 1.6 });
    EXPECT_TRUE(c[0].present());
    EXPECT_FALSE(c[1].present());
    EXPECT_FALSE(c[3].present());
}

TEST(OpticsCoating, GhostCarriesTheProductOfItsReflectances)
{
    const TraceSystem system(biconvex(), kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    const std::vector<GhostPath> ghosts = enumerateGhosts(system.prescription());
    ASSERT_EQ(ghosts.size(), 1u);
    EXPECT_EQ(ghosts[0], (GhostPath { 2, 1 }));
    const TraceResult r = system.traceGhost(Ray { Vec3 { 0., 0., -1. }, Vec3 { 0., 0., 1. } }, 0, 2, 1);
    ASSERT_TRUE(r.valid);
    const double n = system.ior(1, 0);
    const double single = std::pow((n - 1.) / (n + 1.), 2.);
    EXPECT_NEAR(r.reflectance, single * single, 1e-9);
    EXPECT_NEAR(r.ray.direction.z, 1., 1e-12);
    EXPECT_DOUBLE_EQ(system.traceSequential(Ray { Vec3 { 0., 0., -1. }, Vec3 { 0., 0., 1. } }, 0).reflectance, 1.);
}

TEST(OpticsParaxial, DoubleGaussFocalLengthMatchesItsCitation)
{
    Prescription lens;
    ASSERT_TRUE(builtinLens("dgauss50", &lens));
    ParaxialFacts f;
    std::string error;
    ASSERT_TRUE(paraxialFacts(lens, &f, &error)) << error;
    EXPECT_NEAR(f.effectiveFocalLength, 50., 0.5);
    EXPECT_GT(f.backFocalDistance, 0.);
}

TEST(OpticsParaxial, FNumberMatchesTheFileWithinFivePercent)
{
    const Prescription lens = load(kTriplet);
    ASSERT_DOUBLE_EQ(lens.fNumber, 4.);
    ParaxialFacts f;
    std::string error;
    ASSERT_TRUE(paraxialFacts(lens, &f, &error)) << error;
    EXPECT_NEAR(f.paraxialFNumber, lens.fNumber, 0.05 * lens.fNumber);
    EXPECT_DOUBLE_EQ(f.fNumber, 4.);
    EXPECT_NEAR(f.effectiveFocalLength, 50., 0.5);
}

TEST(OpticsParaxial, FocusingFollowsNewton)
{
    const Prescription lens = load(kTriplet);
    ParaxialFacts f;
    std::string error;
    ASSERT_TRUE(paraxialFacts(lens, &f, &error)) << error;
    double imageZ = 0.;
    ASSERT_TRUE(focusTo(lens, 5000., &imageZ, &error)) << error;
    // x x' = -f^2, x from the front focal point to the object, x' from the back focal point.
    const double x = (f.entrancePupilZ - 5000.) - f.frontFocusZ;
    const double expected = -f.effectiveFocalLength * f.effectiveFocalLength / x;
    const double shift = imageZ - f.backFocusZ;
    EXPECT_GT(shift, 0.);
    EXPECT_NEAR(shift, expected, 0.01 * expected);
}

TEST(OpticsParaxial, ThinLensFacts)
{
    ParaxialFacts f;
    std::string error;
    ASSERT_TRUE(paraxialFacts(biconvex(), &f, &error)) << error;
    // The thick-lens formula: 1 / f = (n - 1) (2 / R - (n - 1) t / (n R^2)).
    const double n = 1.5, R = 100., t = 1.;
    EXPECT_NEAR(f.effectiveFocalLength, 1. / ((n - 1.) * (2. / R - (n - 1.) * t / (n * R * R))), 1e-9);
    // The stop is the first surface, so it is its own entrance pupil.
    EXPECT_NEAR(f.entrancePupilZ, 0., 1e-12);
    EXPECT_NEAR(f.entrancePupilSemiDiameter, 10., 1e-12);
}

// Inside the front focal point the image is virtual, in front of the last vertex, and still where
// Newton's equation puts it.
TEST(OpticsParaxial, FocusingInsideTheFocalLengthGivesAVirtualImage)
{
    const Prescription lens = biconvex();
    ParaxialFacts f;
    std::string error;
    ASSERT_TRUE(paraxialFacts(lens, &f, &error)) << error;
    double imageZ = 0.;
    ASSERT_TRUE(focusTo(lens, 50., &imageZ, &error)) << error;
    const double x = (f.entrancePupilZ - 50.) - f.frontFocusZ;
    ASSERT_GT(x, 0.);
    const double expected = -f.effectiveFocalLength * f.effectiveFocalLength / x;
    EXPECT_LT(imageZ, lens.layout().back().vertexZ);
    EXPECT_NEAR(imageZ - f.backFocusZ, expected, 1e-7 * std::fabs(expected));
}

// A negative distance is a virtual object past infinity: its image is real, in front of the back
// focal point by Newton's equation.
TEST(OpticsParaxial, FocusingPastInfinityFollowsNewton)
{
    const Prescription lens = biconvex();
    ParaxialFacts f;
    std::string error;
    ASSERT_TRUE(paraxialFacts(lens, &f, &error)) << error;
    double imageZ = 0.;
    ASSERT_TRUE(focusTo(lens, -2000., &imageZ, &error)) << error;
    const double x = (f.entrancePupilZ + 2000.) - f.frontFocusZ;
    const double expected = -f.effectiveFocalLength * f.effectiveFocalLength / x;
    const double shift = imageZ - f.backFocusZ;
    EXPECT_LT(shift, 0.);
    EXPECT_GT(imageZ, lens.layout().back().vertexZ);
    EXPECT_NEAR(shift, expected, 1e-7 * std::fabs(expected));
}

// Only a lens without focusing power has no image: a flat plate.
TEST(OpticsParaxial, FocusingWithoutPowerFails)
{
    Prescription plate;
    plate.surfaces.push_back(surface(SurfaceType::Stop, 0., 1., 10.));
    plate.surfaces.push_back(surface(SurfaceType::Standard, 0., 5., 12., 1.5, 60.));
    plate.surfaces.push_back(surface(SurfaceType::Standard, 0., 10., 12.));
    double z = 0.;
    std::string error;
    EXPECT_FALSE(focusTo(plate, 50., &z, &error));
    EXPECT_FALSE(error.empty());
}

namespace {

Surface
biconic(double radiusY,
        double radiusX,
        double conicY = 0.,
        double conicX = 0.)
{
    Surface s = surface(SurfaceType::Biconic, radiusY, 2., 20., 1.5, 60.);
    s.curvatureX = radiusX == 0. ? 0. : 1. / radiusX;
    s.conic = conicY;
    s.conicX = conicX;

    return s;
}

Surface
toroidal(double radiusY,
         double rotationRadius,
         std::vector<double> coefficients = {})
{
    Surface s = surface(SurfaceType::Toroidal, radiusY, 2., 20., 1.5, 60.);
    s.rotationRadius = rotationRadius;
    s.coefficients = std::move(coefficients);

    return s;
}

// The surface followed by a plane, so that it is surface 0 of a traceable lens.
TraceSystem
single(const Surface& s)
{
    Prescription lens;
    lens.surfaces.push_back(s);
    lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 50., 20.));

    return TraceSystem(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
}

// Rays from in front of and behind the vertex, straight and tilted both ways, over most of a
// 20 mm semi-diameter.
std::vector<Ray>
probeRays()
{
    std::vector<Ray> rays;
    const Vec3 directions[] = { { 0., 0., 1. }, { 0.1, -0.05, 1. }, { -0.2, 0.15, 1. }, { 0.05, 0.1, -1. } };
    for (const Vec3& d : directions) {
        const double l = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        const Vec3 unit { d.x / l, d.y / l, d.z / l };
        const double z = d.z > 0. ? -5. : 15.;
        for (double y = -15.; y <= 15.; y += 5.) {
            for (double x = -15.; x <= 15.; x += 5.) {
                rays.push_back(Ray { Vec3 { x, y, z }, unit });
            }
        }
    }

    return rays;
}

void
expectSameHits(const TraceSystem& a,
               const TraceSystem& b,
               double tolerance,
               const std::string& what)
{
    int hits = 0;
    for (const Ray& ray : probeRays()) {
        SurfaceHit ha, hb;
        const bool hitA = a.intersect(0, ray, &ha);
        const bool hitB = b.intersect(0, ray, &hb);
        const std::string where = what + " from (" + std::to_string(ray.position.x) + ", " + std::to_string(ray.position.y) + ", "
            + std::to_string(ray.position.z) + ") along (" + std::to_string(ray.direction.x) + ", "
            + std::to_string(ray.direction.y) + ", " + std::to_string(ray.direction.z) + ")";
        ASSERT_EQ(hitA, hitB) << where;
        if (!hitA) {
            continue;
        }
        ++hits;
        EXPECT_NEAR(ha.position.x, hb.position.x, tolerance) << where;
        EXPECT_NEAR(ha.position.y, hb.position.y, tolerance) << where;
        EXPECT_NEAR(ha.position.z, hb.position.z, tolerance) << where;
        EXPECT_NEAR(ha.normal.x, hb.normal.x, tolerance) << where;
        EXPECT_NEAR(ha.normal.y, hb.normal.y, tolerance) << where;
        EXPECT_NEAR(ha.normal.z, hb.normal.z, tolerance) << where;
    }
    EXPECT_GT(hits, 100) << what;
}

} // namespace

TEST(OpticsTrace, BiconicWithEqualCurvaturesIsASphere)
{
    for (double radius : { 40., -40. }) {
        const std::string what = "radius " + std::to_string(radius);
        expectSameHits(single(biconic(radius, radius)), single(surface(SurfaceType::Standard, radius, 2., 20., 1.5, 60.)), 1e-9, what);
    }
}

// CylinderX curves in y only (power in y-z) and CylinderY in x only.
TEST(OpticsTrace, BiconicFlatInOneSectionIsACylinder)
{
    expectSameHits(single(biconic(40., 0.)), single(surface(SurfaceType::CylinderX, 40., 2., 20., 1.5, 60.)), 1e-9, "flat in x");
    expectSameHits(single(biconic(0., 40.)), single(surface(SurfaceType::CylinderY, 40., 2., 20., 1.5, 60.)), 1e-9, "flat in y");
}

namespace {

// In the plane across a cylinder's axis: u across the axis, z from the vertex, with the
// direction's u and z parts. False when Newton's method on the sag finds no crossing.
bool
newtonOnCylinder(double radius,
                 double u,
                 double z,
                 double du,
                 double dz,
                 double* distance)
{
    double t = std::max(1e-6, -z / dz);
    for (int i = 0; i < 12; ++i) {
        const double at = (u + t * du) / radius;
        if (std::fabs(at) >= 1.) {
            return false;
        }
        const double cosine = std::sqrt(1. - at * at);
        const double residual = z + t * dz - radius * at * at / (1. + cosine);
        const double step = residual / (dz - du * at / cosine);
        if (std::fabs(residual) < 1e-7) {
            *distance = t - step;

            return true;
        }
        t -= std::clamp(step, -10., 10.);
        if (!(t >= 1e-6)) {
            return false;
        }
    }

    return false;
}

} // namespace

TEST(OpticsTrace, BundledCylindersKeepEveryNewtonHit)
{
    LensDatabase database(kArchive);
    std::mt19937 random(1);
    const auto uniform = [&](double low, double high) { return low + (high - low) * (random() / 4294967296.); };
    int cylinders = 0, curvedInX = 0, hits = 0;
    double worst = 0.;
    for (const LensInfo& info : database.lenses()) {
        if (!info.anamorphic) {
            continue;
        }
        Prescription lens;
        std::string error;
        ASSERT_TRUE(database.prescription(info.id, &lens, &error)) << error;
        const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
        const std::vector<SurfaceLayout> layout = lens.layout();
        for (size_t i = 0; i < lens.surfaces.size(); ++i) {
            const Surface& s = lens.surfaces[i];
            if (s.type != SurfaceType::Biconic || s.conic != 0. || s.conicX != 0. || (s.curvature == 0.) == (s.curvatureX == 0.)) {
                continue;
            }
            const bool inX = s.curvature == 0.;
            const double radius = 1. / (inX ? s.curvatureX : s.curvature);
            const double semi = s.semiDiameter > 0. ? s.semiDiameter : 20.;
            ++cylinders;
            curvedInX += inX;
            for (int k = 0; k < 400; ++k) {
                const double tiltX = uniform(-1., 1.), tiltY = uniform(-1., 1.), side = k % 4 == 0 ? -1. : 1.;
                const double scale = 1. / std::sqrt(tiltX * tiltX + tiltY * tiltY + 1.);
                const Vec3 d { tiltX * scale, tiltY * scale, side * scale };
                const double back = uniform(0., 40.);
                const double x = uniform(-semi, semi) - back * d.x, y = uniform(-semi, semi) - back * d.y, z = -back * d.z;
                double t = 0.;
                if (!newtonOnCylinder(radius, inX ? x : y, z, inX ? d.x : d.y, d.z, &t)) {
                    continue;
                }
                ++hits;
                const double vertexZ = layout[i].vertexZ;
                SurfaceHit hit;
                ASSERT_TRUE(system.intersect((int)i, Ray { Vec3 { x, y, vertexZ + z }, d }, &hit))
                    << info.id << " surface " << i << " ray " << k << " at " << t;
                worst = std::max({ worst, std::fabs(hit.position.x - (x + t * d.x)), std::fabs(hit.position.y - (y + t * d.y)),
                                   std::fabs(hit.position.z - (vertexZ + z + t * d.z)) });
            }
        }
    }
    EXPECT_LT(worst, 1e-5);
    EXPECT_GT(cylinders, 200);
    EXPECT_GT(curvedInX, 0);
    EXPECT_LT(curvedInX, cylinders);
    EXPECT_GT(hits, 200 * cylinders);
}

// The ray enters the cylinder through the vertex's half, 30 mm off the axis, before it reaches the
// wall near the vertex.
TEST(OpticsTrace, SteepRayMeetsTheNearWallOfAConcaveCylinder)
{
    const double radius = -40., u = 8., z = radius + std::sqrt(radius * radius - u * u);
    const double scale = 1. / std::sqrt(0.95 * 0.95 + 0.1 * 0.1 + 0.3 * 0.3), back = 60.;
    const double du = 0.95 * scale, dv = 0.1 * scale, dz = 0.3 * scale;
    for (const bool inX : { true, false }) {
        const TraceSystem system = single(inX ? biconic(0., radius) : biconic(radius, 0.));
        const double u0 = u - back * du, v0 = -back * dv;
        const Ray ray { Vec3 { inX ? u0 : v0, inX ? v0 : u0, z - back * dz }, Vec3 { inX ? du : dv, inX ? dv : du, dz } };
        SurfaceHit hit;
        ASSERT_TRUE(system.intersect(0, ray, &hit)) << inX;
        EXPECT_NEAR(hit.position.x, inX ? u : 0., 1e-9) << inX;
        EXPECT_NEAR(hit.position.y, inX ? 0. : u, 1e-9) << inX;
        EXPECT_NEAR(hit.position.z, z, 1e-9) << inX;
        EXPECT_NEAR(inX ? hit.normal.x : hit.normal.y, u / radius, 1e-9) << inX;
        EXPECT_NEAR(inX ? hit.normal.y : hit.normal.x, 0., 1e-12) << inX;
        EXPECT_NEAR(hit.normal.z, (z - radius) / radius, 1e-9) << inX;
    }
}

TEST(OpticsTrace, CylinderEdgeCases)
{
    for (const bool inX : { true, false }) {
        const TraceSystem system = single(inX ? biconic(0., 40.) : biconic(40., 0.));
        const auto cast = [&](double u, double z, double du, double dv, double dz, SurfaceHit* hit) {
            const Vec3 d { inX ? du : dv, inX ? dv : du, dz };

            return system.intersect(0, Ray { Vec3 { inX ? u : 0., inX ? 0. : u, z }, d }, hit);
        };
        SurfaceHit hit;
        ASSERT_TRUE(cast(-3., -4., 0.6, 0., 0.8, &hit)) << inX;
        EXPECT_NEAR(hit.position.x, 0., 1e-12) << inX;
        EXPECT_NEAR(hit.position.y, 0., 1e-12) << inX;
        EXPECT_NEAR(hit.position.z, 0., 1e-12) << inX;
        EXPECT_NEAR(hit.normal.z, -1., 1e-12) << inX;
        EXPECT_FALSE(cast(0., 5., 0., 1., 0., &hit)) << "along the axis " << inX;
        EXPECT_FALSE(cast(-50., 5., 1., 0., 0., &hit)) << "parallel to the vertex plane " << inX;
        EXPECT_FALSE(cast(41., -5., 0., 0., 1., &hit)) << "past the edge " << inX;
        EXPECT_FALSE(cast(5., 10., 0., 0., 1., &hit)) << "behind the ray " << inX;
        EXPECT_FALSE(cast(0., 0., 0., 0., 1., &hit)) << "starting on the surface " << inX;
    }
}

TEST(OpticsTrace, ToroidRotatedAboutItsCentreIsASphere)
{
    for (double radius : { 40., -40. }) {
        const std::string what = "radius " + std::to_string(radius);
        expectSameHits(single(toroidal(radius, radius)), single(surface(SurfaceType::Standard, radius, 2., 20., 1.5, 60.)), 1e-9, what);
    }
}

TEST(OpticsTrace, ToroidWithoutRotationIsACylinder)
{
    expectSameHits(single(toroidal(40., 0.)), single(surface(SurfaceType::CylinderX, 40., 2., 20., 1.5, 60.)), 1e-9, "toroid");
}

// Off the axis in both x and y, the hit lies on the surface each sag formula defines.
TEST(OpticsTrace, BiconicAndToroidHitsLieOnTheirSurfaces)
{
    const Surface b = biconic(30., -60., -0.5, 1.2);
    const Surface t = toroidal(30., -60., { 1e-4, -2e-7 });
    const TraceSystem bs = single(b), ts = single(t);
    for (const Ray& ray : probeRays()) {
        SurfaceHit hit;
        if (bs.intersect(0, ray, &hit)) {
            const double x = hit.position.x, y = hit.position.y, cx = b.curvatureX, cy = b.curvature;
            const double sag = (cx * x * x + cy * y * y)
                / (1. + std::sqrt(1. - (1. + b.conicX) * cx * cx * x * x - (1. + b.conic) * cy * cy * y * y));
            EXPECT_NEAR(hit.position.z, sag, 1e-9) << "biconic at " << x << ", " << y;
        }
        if (ts.intersect(0, ray, &hit)) {
            const double x = hit.position.x, y = hit.position.y, c = t.curvature, R = t.rotationRadius;
            const double curve = c * y * y / (1. + std::sqrt(1. - c * c * y * y)) + t.coefficients[0] * std::pow(y, 2.) + t.coefficients[1] * std::pow(y, 4.);
            // (z - R)^2 + x^2 = (R - curve)^2, on the vertex's side of the axis.
            const double sag = R + std::sqrt((R - curve) * (R - curve) - x * x);
            EXPECT_NEAR(hit.position.z, sag, 1e-9) << "toroid at " << x << ", " << y;
        }
    }
}

namespace {

double
asphereSagAt(const Surface& s,
             double r)
{
    const double c = s.curvature;
    double sag = c * r * r / (1. + std::sqrt(1. - (1. + s.conic) * c * c * r * r));
    for (size_t i = 0; i < s.coefficients.size(); ++i) {
        sag += s.coefficients[i] * std::pow(r, s.type == SurfaceType::ExtendedOddAsphere ? i + 1. : 2. * i + 2.);
    }

    return sag;
}

// A ray through a random point near the surface, tilted by up to 45 degrees, from up to 20 mm away.
Ray
randomRayAt(std::mt19937& random,
            double vertexZ,
            double semi,
            bool backwards)
{
    const auto uniform = [&](double low, double high) { return low + (high - low) * (random() / 4294967296.); };
    const double tilt = uniform(0., 1.), azimuth = uniform(0., 2. * std::numbers::pi), scale = 1. / std::sqrt(1. + tilt * tilt);
    const Vec3 d { tilt * std::cos(azimuth) * scale, tilt * std::sin(azimuth) * scale, backwards ? -scale : scale };
    const double back = uniform(0., 20.);
    const double x = uniform(-semi, semi), y = uniform(-semi, semi), z = vertexZ + uniform(-3., 3.);

    return Ray { Vec3 { x - back * d.x, y - back * d.y, z - back * d.z }, d };
}

Vec3
pointAlong(const Ray& ray,
           double t)
{
    const Vec3 &p = ray.position, &d = ray.direction;

    return Vec3 { p.x + t * d.x, p.y + t * d.y, p.z + t * d.z };
}

// The stretch of the ray inside the rim's cylinder.
bool
insideRim(const Ray& ray,
          double semi,
          double* from,
          double* to)
{
    const Vec3 &p = ray.position, &d = ray.direction;
    const double a = d.x * d.x + d.y * d.y, b = p.x * d.x + p.y * d.y, disc = b * b - a * (p.x * p.x + p.y * p.y - semi * semi);
    if (a < 1e-9 || disc <= 0.) {
        return false;
    }
    *from = (-b - std::sqrt(disc)) / a;
    *to = (-b + std::sqrt(disc)) / a;

    return true;
}

// Bisects the stretch inside the rim. False unless the ray goes from the vertex's side of the
// surface there to the other.
template <typename Sag>
bool
bisectToSurface(const Ray& ray,
                double vertexZ,
                double semi,
                const Sag& sag,
                double* distance)
{
    const double side = ray.direction.z > 0. ? 1. : -1.;
    const auto beyond = [&](double t) {
        const Vec3 p = pointAlong(ray, t);

        return side * (p.z - vertexZ - sag(p.x, p.y)) > 0.;
    };
    double low = 0., high = 0.;
    if (!insideRim(ray, semi, &low, &high)) {
        return false;
    }
    low = std::max(low, 1e-3);
    if (low >= high || beyond(low) || !beyond(high)) {
        return false;
    }
    for (int i = 0; i < 60; ++i) {
        const double middle = 0.5 * (low + high);
        (beyond(middle) ? high : low) = middle;
    }
    *distance = 0.5 * (low + high);

    return true;
}

// Every ray that bisection finds a crossing for has a hit there, on the surface.
template <typename Sag>
void
expectEveryCrossingFound(const TraceSystem& system,
                         int index,
                         double vertexZ,
                         double semi,
                         const Sag& sag,
                         const std::string& what)
{
    std::mt19937 random(1);
    int crossings = 0, missed = 0;
    double offSurface = 0., apart = 0.;
    for (int k = 0; k < 6000; ++k) {
        const Ray ray = randomRayAt(random, vertexZ, semi, k % 4 == 0);
        double t = 0.;
        if (!bisectToSurface(ray, vertexZ, semi, sag, &t)) {
            continue;
        }
        ++crossings;
        SurfaceHit hit;
        if (!system.intersect(index, ray, &hit)) {
            ++missed;
            continue;
        }
        const Vec3 p = pointAlong(ray, t);
        offSurface = std::max(offSurface, std::fabs(hit.position.z - vertexZ - sag(hit.position.x, hit.position.y)));
        apart = std::max(apart, std::hypot(hit.position.x - p.x, hit.position.y - p.y, hit.position.z - p.z));
    }
    EXPECT_EQ(missed, 0) << what;
    EXPECT_LT(offSurface, 1e-9) << what;
    EXPECT_LT(apart, 1e-7) << what;
    EXPECT_GT(crossings, 2000) << what;
}

// Newton's method on an asphere's sag from the vertex plane, giving up at the first step behind the
// ray's start.
bool
newtonOnAsphere(const Surface& s,
                double vertexZ,
                const Ray& ray,
                double* distance)
{
    const double c = s.curvature;
    double t = std::max(1e-6, (vertexZ - ray.position.z) / ray.direction.z);
    for (int i = 0; i < 12; ++i) {
        const Vec3 p = pointAlong(ray, t);
        const double r = std::hypot(p.x, p.y), radicand = 1. - (1. + s.conic) * c * c * r * r;
        if (radicand <= 0.) {
            return false;
        }
        const double residual = p.z - vertexZ - asphereSagAt(s, r);
        if (std::fabs(residual) < 1e-7) {
            *distance = t;

            return true;
        }
        double slope = c * r / std::sqrt(radicand);
        for (size_t k = 0; k < s.coefficients.size(); ++k) {
            const double power = s.type == SurfaceType::ExtendedOddAsphere ? k + 1. : 2. * k + 2.;
            slope += s.coefficients[k] * power * std::pow(r, power - 1.);
        }
        const double rate = ray.direction.z - slope * (p.x * ray.direction.x + p.y * ray.direction.y) / std::max(r, 1e-12);
        t -= std::clamp(residual / rate, -10., 10.);
        if (!(t >= 1e-6)) {
            return false;
        }
    }

    return false;
}

} // namespace

// The second surface is deep enough for a tilted ray's vertex plane crossing to lie past the edge
// of its conic.
TEST(OpticsTrace, WideAngleAspheresFindEveryCrossing)
{
    LensDatabase database(kArchive);
    Prescription lens;
    std::string error;
    ASSERT_TRUE(database.prescription("Canon/Canon EF-M11-22mm f4-5.6 IS STM", &lens, &error)) << error;
    const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    const std::vector<SurfaceLayout> layout = lens.layout();
    int aspheres = 0;
    for (size_t i = 0; i < lens.surfaces.size(); ++i) {
        const Surface& s = lens.surfaces[i];
        if (!s.isAspheric()) {
            continue;
        }
        ++aspheres;
        const auto sag = [&](double x, double y) { return asphereSagAt(s, std::hypot(x, y)); };
        expectEveryCrossingFound(system, (int)i, layout[i].vertexZ, s.semiDiameter, sag, "surface " + std::to_string(i));
    }
    EXPECT_EQ(aspheres, 3);
}

TEST(OpticsTrace, DeepBiconicAndToroidFindEveryCrossing)
{
    const Surface b = biconic(8.9, 9.5, -0.45, -0.4);
    const auto biconicSagAt = [&](double x, double y) {
        const double cx = b.curvatureX, cy = b.curvature;

        return (cx * x * x + cy * y * y)
            / (1. + std::sqrt(1. - (1. + b.conicX) * cx * cx * x * x - (1. + b.conic) * cy * cy * y * y));
    };
    expectEveryCrossingFound(single(b), 0, 0., 10., biconicSagAt, "biconic");

    const Surface t = toroidal(10., 12., { 0., 1e-6 });
    const auto toroidSagAt = [&](double x, double y) {
        const double c = t.curvature, R = t.rotationRadius;
        const double curve = c * y * y / (1. + std::sqrt(1. - c * c * y * y)) + t.coefficients[1] * std::pow(y, 4.);

        return R - std::sqrt((R - curve) * (R - curve) - x * x);
    };
    expectEveryCrossingFound(single(t), 0, 0., 8., toroidSagAt, "toroid");
}

TEST(OpticsTrace, BundledAspheresKeepEveryNewtonHit)
{
    LensDatabase database(kArchive);
    std::mt19937 random(1);
    int aspheres = 0, hits = 0, lost = 0;
    double apart = 0.;
    for (const LensInfo& info : database.lenses()) {
        Prescription lens;
        std::string error;
        ASSERT_TRUE(database.prescription(info.id, &lens, &error)) << error;
        if (std::none_of(lens.surfaces.begin(), lens.surfaces.end(), [](const Surface& s) { return s.isAspheric(); })) {
            continue;
        }
        const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
        const std::vector<SurfaceLayout> layout = lens.layout();
        for (size_t i = 0; i < lens.surfaces.size(); ++i) {
            const Surface& s = lens.surfaces[i];
            if (!s.isAspheric()) {
                continue;
            }
            ++aspheres;
            const double semi = s.semiDiameter > 0. ? s.semiDiameter : 20.;
            for (int k = 0; k < 60; ++k) {
                const Ray ray = randomRayAt(random, layout[i].vertexZ, semi, k % 4 == 0);
                double t = 0.;
                if (!newtonOnAsphere(s, layout[i].vertexZ, ray, &t)) {
                    continue;
                }
                ++hits;
                SurfaceHit hit;
                if (!system.intersect((int)i, ray, &hit)) {
                    ++lost;
                    ADD_FAILURE() << info.id << " surface " << i << " ray " << k << " at " << t;
                    continue;
                }
                const Vec3 p = pointAlong(ray, t);
                apart = std::max(apart, std::hypot(hit.position.x - p.x, hit.position.y - p.y, hit.position.z - p.z));
            }
        }
    }
    EXPECT_EQ(lost, 0);
    EXPECT_LT(apart, 1e-5);
    EXPECT_GT(aspheres, 500);
    EXPECT_GT(hits, 40 * aspheres);
}

// Past its conic's edge at 12.3 mm the surface has no points, so a ray that stays outside that
// radius meets nothing; nor does one that starts beyond the surface.
TEST(OpticsTrace, RaysThatMissADeepAsphereStayMisses)
{
    Surface s = surface(SurfaceType::EvenAsphere, 8.89, 9.13, 10.26);
    s.conic = -0.47832;
    s.coefficients = { 0., 9.5239e-06, -6.2835e-08, 2.4304e-09, -4.1669e-11 };
    const double edge = 8.89 / std::sqrt(1. - 0.47832);
    const TraceSystem system = single(s);
    std::mt19937 random(1);
    int outside = 0, beyond = 0;
    for (int k = 0; k < 20000; ++k) {
        Ray ray = randomRayAt(random, 0., 25., k % 2 == 0);
        double from = 0., to = 0.;
        SurfaceHit hit;
        if (!insideRim(ray, edge, &from, &to)) {
            ++outside;
            EXPECT_FALSE(system.intersect(0, ray, &hit)) << "outside the edge, ray " << k;
        } else if (ray.direction.z < 0.) {
            // Everything of the surface is at z >= 0.
            ray.position.z = -1e-3;
            ++beyond;
            EXPECT_FALSE(system.intersect(0, ray, &hit)) << "beyond the surface, ray " << k;
        }
    }
    EXPECT_GT(outside, 2000);
    EXPECT_GT(beyond, 2000);
}

namespace {

double
uniform(std::mt19937& random,
        double low,
        double high)
{
    return low + (high - low) * (random() / 4294967296.);
}

// The ray from origin through (x, y) on the front vertex plane.
TraceResult
traceThrough(const TraceSystem& system,
             const Vec3& origin,
             double x,
             double y)
{
    const Vec3 d { x - origin.x, y - origin.y, -origin.z };
    const double length = std::hypot(d.x, d.y, d.z);

    return system.traceSequential(Ray { origin, Vec3 { d.x / length, d.y / length, d.z / length } }, 0);
}

// Narrows on the front-plane point (*x, *y) whose ray from origin passes nearest the middle of the
// stop; false when none gets into its inner half.
bool
aimAtStopCentre(const TraceSystem& system,
                std::mt19937& random,
                const Vec3& origin,
                double reach,
                double* x,
                double* y)
{
    double nearest = 1e30, centreX = 0., centreY = 0.;
    for (int pass = 0; pass < 4; ++pass) {
        for (int k = 0; k < 40; ++k) {
            const double fx = centreX + uniform(random, -reach, reach), fy = centreY + uniform(random, -reach, reach);
            const TraceResult r = traceThrough(system, origin, fx, fy);
            const double off = std::hypot(r.stopX, r.stopY);
            if (r.valid && off < nearest) {
                nearest = off;
                *x = fx;
                *y = fy;
            }
        }
        centreX = *x;
        centreY = *y;
        reach *= 0.3;
    }

    return nearest < 0.5;
}

struct DeltaComparison {
    // Rays inside the stop that both precisions trace, and those of them no rim cuts.
    int compared = 0, lit = 0;
    // Rays inside the stop that only the double-precision trace, or only the other, gets through.
    int lost = 0, extra = 0;
    int rimsDiffer = 0, bitsDiffer = 0;
    // Of the lit rays: mm at the sensor, and of the stop's semi-diameter.
    double worstLanding = 0., worstStop = 0.;
    std::string worstLens;
};

bool
sameBits(float a,
         float b)
{
    return std::memcmp(&a, &b, sizeof a) == 0;
}

// count rays through random points within reach of the chief ray's on the front vertex plane.
void
compareDeltas(const TraceSystem& system,
              std::mt19937& random,
              const std::string& name,
              const Vec3& origin,
              double chiefX,
              double chiefY,
              double reach,
              int count,
              DeltaComparison* out)
{
    DeltaChief chief;
    ASSERT_TRUE(recordChiefRay(system, 0, origin, chiefX, chiefY, system.imagePlaneZ(), &chief)) << name;
    for (int k = 0; k < count; k += kDeltaLanes) {
        float x[kDeltaLanes], y[kDeltaLanes];
        for (int l = 0; l < kDeltaLanes; ++l) {
            x[l] = (float)uniform(random, -reach, reach);
            y[l] = (float)uniform(random, -reach, reach);
        }
        DeltaHits hits, wide;
        traceDeltas(chief, x, y, &hits, DeltaCode::Baseline);
        const bool avx2 = deltaCodeSupported(DeltaCode::Avx2);
        if (avx2) {
            traceDeltas(chief, x, y, &wide, DeltaCode::Avx2);
        }
        for (int l = 0; l < kDeltaLanes; ++l) {
            if (avx2) {
                bool same = hits.valid[l] == wide.valid[l];
                if (hits.valid[l]) {
                    same = same && hits.blocked[l] == wide.blocked[l] && sameBits(hits.landingX[l], wide.landingX[l])
                        && sameBits(hits.landingY[l], wide.landingY[l]) && sameBits(hits.slopeX[l], wide.slopeX[l])
                        && sameBits(hits.slopeY[l], wide.slopeY[l]) && sameBits(hits.stopX[l], wide.stopX[l])
                        && sameBits(hits.stopY[l], wide.stopY[l]) && sameBits(hits.firstSurfaceX[l], wide.firstSurfaceX[l])
                        && sameBits(hits.firstSurfaceY[l], wide.firstSurfaceY[l]);
                }
                out->bitsDiffer += !same;
            }
            const TraceResult r = traceThrough(system, origin, chiefX + x[l], chiefY + y[l]);
            const double stopX = chief.stop[0] + hits.stopX[l], stopY = chief.stop[1] + hits.stopY[l];
            const bool traced = hits.valid[l] != 0;
            if (r.valid != traced) {
                out->lost += r.valid && std::hypot(r.stopX, r.stopY) <= 1.;
                // Far past a rim an odd polynomial may fold, and only one trace may find a hit there.
                out->extra += traced && hits.blocked[l] == 0 && std::hypot(stopX, stopY) <= 1.;
                continue;
            }
            if (!r.valid || std::hypot(r.stopX, r.stopY) > 1.) {
                continue;
            }
            ++out->compared;
            out->rimsDiffer += (r.rrel > 1.) != (hits.blocked[l] != 0);
            if (r.rrel > 1.) {
                continue;
            }
            ++out->lit;
            const double apart = std::hypot(chief.landing[0] + hits.landingX[l] - r.ray.position.x, chief.landing[1] + hits.landingY[l] - r.ray.position.y);
            if (apart > out->worstLanding) {
                out->worstLanding = apart;
                out->worstLens = name;
            }
            out->worstStop = std::max(out->worstStop, std::hypot(stopX - r.stopX, stopY - r.stopY));
            EXPECT_NEAR(chief.slope[0] + hits.slopeX[l], r.ray.direction.x / r.ray.direction.z, 1e-4) << name;
            EXPECT_NEAR(chief.slope[1] + hits.slopeY[l], r.ray.direction.y / r.ray.direction.z, 1e-4) << name;
            EXPECT_NEAR(chief.firstSurface[0] + hits.firstSurfaceX[l], r.frontX, 1e-5) << name;
            EXPECT_NEAR(chief.firstSurface[1] + hits.firstSurfaceY[l], r.frontY, 1e-5) << name;
        }
    }
}

double
frontSemiDiameter(const Prescription& lens)
{
    return lens.surfaces[0].semiDiameter > 0. ? lens.surfaces[0].semiDiameter : 20.;
}

struct SpotRay {
    double weight = 0.;
    double x = 0., y = 0.;
    // Change of x and y per mm along z.
    double slopeX = 0., slopeY = 0.;
};

bool
passesLens(const TraceResult& r)
{
    return r.valid && r.rrel <= 1. && std::hypot(r.stopX, r.stopY) <= 1.;
}

SpotRay
spotRay(const TraceResult& r,
        double weight)
{
    return SpotRay { weight, r.ray.position.x, r.ray.position.y, r.ray.direction.x / r.ray.direction.z, r.ray.direction.y / r.ray.direction.z };
}

// The RMS distance from the rays' centroid, in mm, on the plane where that is least.
double
refocusedSpot(const std::vector<SpotRay>& rays)
{
    SpotRay mean;
    for (const SpotRay& r : rays) {
        mean.weight += r.weight;
        mean.x += r.weight * r.x;
        mean.y += r.weight * r.y;
        mean.slopeX += r.weight * r.slopeX;
        mean.slopeY += r.weight * r.slopeY;
    }
    double positions = 0., products = 0., slopes = 0.;
    for (const SpotRay& r : rays) {
        const double x = r.x - mean.x / mean.weight, y = r.y - mean.y / mean.weight;
        const double u = r.slopeX - mean.slopeX / mean.weight, v = r.slopeY - mean.slopeY / mean.weight;
        positions += r.weight * (x * x + y * y);
        products += r.weight * (x * u + y * v);
        slopes += r.weight * (u * u + v * v);
    }

    return std::sqrt(std::max(0., positions - products * products / slopes) / mean.weight);
}

struct CorrectedLens {
    std::string id;
    // Of the oblique beam.
    double degrees = 0.;
    // The widest oblique spot, in mm.
    double spotLimit = 0.;
    // Surface numbers from 1, and the number of terms each has, counting from r^1.
    std::vector<std::pair<int, size_t>> termCounts;
};

} // namespace

// Terms filed under the wrong powers still parse and trace, but the lens no longer focuses.
TEST(OpticsTrace, BundledExtendedAspheresFocus)
{
    // On the axis a zoom's beam is too narrow to show wrong powers on the large front asphere, and at
    // 10 degrees they still give only 0.01 mm. The Touit passes no light at 20 degrees.
    const std::vector<CorrectedLens> corrected = {
        { "Sigma/Sigma 12-24mm F4 DG HSM A", 20., 0.01, { { 5, 12 }, { 6, 12 }, { 27, 10 }, { 28, 10 } } },
        { "Sigma/Sigma 14-24mm F2.8 DG DN A", 20., 0.01, { { 5, 20 }, { 6, 20 }, { 31, 20 }, { 32, 20 } } },
        { "Sigma/Sigma 14-24mm F2.8 DG HSM Art", 20., 0.01, { { 5, 16 }, { 6, 16 }, { 28, 16 }, { 29, 16 } } },
        { "Zeiss/Zeiss Touit 2.8 50M", 10., 0.035, { { 7, 15 } } },
    };
    LensDatabase database(kArchive);
    std::mt19937 random(1);
    int lenses = 0, correctedLenses = 0;
    double worst = 0.;
    std::string worstLens;
    for (const LensInfo& info : database.lenses()) {
        Prescription lens;
        std::string error;
        ASSERT_TRUE(database.prescription(info.id, &lens, &error)) << error;
        if (std::none_of(lens.surfaces.begin(), lens.surfaces.end(), [](const Surface& s) { return s.type == SurfaceType::ExtendedAsphere || s.type == SurfaceType::ExtendedOddAsphere; })) {
            continue;
        }
        ++lenses;
        const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
        const double semi = frontSemiDiameter(lens);
        std::vector<SpotRay> rays;
        int lit = 0;
        double beam = 0.;
        for (int k = 0; k < 1000; ++k) {
            const double height = semi * (k + 0.5) / 1000.;
            const TraceResult r = system.traceSequential(system.rayAtFrontSurface(height, 0., Vec3 { 0., 0., 1. }), 0);
            if (!passesLens(r)) {
                continue;
            }
            ++lit;
            beam = height;
            const SpotRay ray = spotRay(r, height);
            // The ray at -height, so that the centroid is on the axis.
            rays.push_back(ray);
            rays.push_back(SpotRay { ray.weight, -ray.x, -ray.y, -ray.slopeX, -ray.slopeY });
        }
        EXPECT_GE(lit, 20) << info.id;
        if (lit < 20) {
            continue;
        }
        const double spot = refocusedSpot(rays);
        EXPECT_LT(spot, 0.05) << info.id << " on axis";
        if (spot > worst) {
            worst = spot;
            worstLens = info.id;
        }

        const auto expected = std::find_if(corrected.begin(), corrected.end(), [&info](const CorrectedLens& c) { return c.id == info.id; });
        if (expected == corrected.end()) {
            continue;
        }
        ++correctedLenses;
        // A lost last term can be too small to widen the spot.
        for (const auto& [number, terms] : expected->termCounts) {
            ASSERT_LE((size_t)number, lens.surfaces.size()) << info.id;
            const Surface& s = lens.surfaces[number - 1];
            EXPECT_EQ(s.type, SurfaceType::ExtendedOddAsphere) << info.id << " surface " << number;
            EXPECT_EQ(s.coefficients.size(), terms) << info.id << " surface " << number;
            EXPECT_NE(s.coefficient(terms - 1), 0.) << info.id << " surface " << number;
        }
        // Far enough for the rays through the lens to be parallel.
        const double distance = 1e6, angle = expected->degrees * std::numbers::pi / 180.;
        const Vec3 origin { distance * std::tan(angle), 0., -distance };
        double x = 0., y = 0.;
        EXPECT_TRUE(aimAtStopCentre(system, random, origin, 1.5 * semi, &x, &y)) << info.id;
        // A wide zoom's beam covers a small part of its front element, so the grid is sized by the beam.
        const double reach = 1.5 * beam;
        std::vector<SpotRay> oblique;
        for (int i = 0; i < 80; ++i) {
            for (int j = 0; j < 80; ++j) {
                const TraceResult r = traceThrough(system, origin, x + reach * ((i + 0.5) / 40. - 1.), y + reach * ((j + 0.5) / 40. - 1.));
                if (passesLens(r)) {
                    oblique.push_back(spotRay(r, 1.));
                }
            }
        }
        EXPECT_GE(oblique.size(), 500u) << info.id;
        if (oblique.size() < 500) {
            continue;
        }
        const double obliqueSpot = refocusedSpot(oblique);
        EXPECT_LT(obliqueSpot, expected->spotLimit) << info.id << " at " << expected->degrees << " degrees";
        std::cout << info.id << ": " << spot << " mm on axis (" << lit << " rays), " << obliqueSpot << " mm at " << expected->degrees << " degrees (" << oblique.size() << " rays)" << std::endl;
    }
    EXPECT_GE(lenses, 60);
    EXPECT_EQ(correctedLenses, (int)corrected.size());
    std::cout << lenses << " lenses, widest spot " << worst << " mm (" << worstLens << ")" << std::endl;
}

TEST(OpticsTraceDelta, EveryBundledLensTracesAsInDoublePrecision)
{
    LensDatabase database(kArchive);
    std::mt19937 random(1);
    DeltaComparison all;
    int traced = 0, refused = 0, unaimed = 0;
    for (const LensInfo& info : database.lenses()) {
        Prescription lens;
        std::string error;
        ASSERT_TRUE(database.prescription(info.id, &lens, &error)) << error;
        const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
        const double semi = frontSemiDiameter(lens), focal = info.focalLength > 1. ? info.focalLength : 50.;
        // Odd terms are the worst conditioned, and one field may miss where on the surface they are.
        const bool odd = std::any_of(lens.surfaces.begin(), lens.surfaces.end(), [](const Surface& s) { return s.type == SurfaceType::ExtendedOddAsphere && s.isAspheric(); });
        const int fields = odd ? 6 : 1;
        bool aimed = false, recorded = false;
        for (int field = 0; field < fields; ++field) {
            const double distance = std::pow(10., uniform(random, 2., 5.)), angle = uniform(random, 0., 6.28318);
            const double height = distance * std::min(0.6, 20. / focal) * uniform(random, 0., 1.);
            const Vec3 origin { height * std::cos(angle), height * std::sin(angle), -distance };
            double x = 0., y = 0.;
            if (!aimAtStopCentre(system, random, origin, 1.5 * semi, &x, &y)) {
                continue;
            }
            aimed = true;
            DeltaChief chief;
            if (!recordChiefRay(system, 0, origin, x, y, system.imagePlaneZ(), &chief)) {
                continue;
            }
            recorded = true;
            compareDeltas(system, random, info.id, origin, x, y, semi * uniform(random, 0.2, 1.4), odd ? 240 : 400, &all);
        }
        traced += recorded;
        refused += aimed && !recorded;
        unaimed += !aimed;
    }
    EXPECT_GT(traced, 1000);
    EXPECT_EQ(refused, 0);
    EXPECT_LT(unaimed, 60);
    EXPECT_GT(all.compared, 120000);
    EXPECT_LT(all.worstLanding, 1e-4) << all.worstLens;
    EXPECT_LT(all.worstStop, 1e-4);
    EXPECT_LT(all.rimsDiffer * 10000., all.compared);
    EXPECT_LT((all.lost + all.extra) * 10000., all.compared);
    EXPECT_EQ(all.bitsDiffer, 0);
    std::cout << traced << " lenses, " << refused << " refused, " << unaimed << " unaimed, " << all.compared << " rays, " << all.lit << " lit, worst "
              << all.worstLanding << " mm (" << all.worstLens << "), stop " << all.worstStop << ", rims " << all.rimsDiffer << ", lost " << all.lost
              << ", extra " << all.extra << std::endl;
}

// Taken about the chief ray's hit, this lens's terms lose up to a tenth of a mm at some fields.
TEST(OpticsTraceDelta, CancellingTermsLandAsInDoublePrecision)
{
    LensDatabase database(kArchive);
    const std::string id = "Fujifilm/Fujifilm Fujinon XF18-135mm F3.5-5.6 R LM OIS WR";
    Prescription lens;
    std::string error;
    ASSERT_TRUE(database.prescription(id, &lens, &error)) << error;
    const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    std::mt19937 random(5);
    DeltaComparison all;
    const double semi = frontSemiDiameter(lens), distance = 5000.;
    int fields = 0;
    for (int k = 0; k <= 24; ++k) {
        const Vec3 origin { 0., distance * 0.6 * k / 24., -distance };
        double x = 0., y = 0.;
        if (aimAtStopCentre(system, random, origin, 1.5 * semi, &x, &y)) {
            ++fields;
            compareDeltas(system, random, id, origin, x, y, 0.3 * semi, 640, &all);
        }
    }
    EXPECT_GE(fields, 12);
    EXPECT_GT(all.lit, 1000);
    EXPECT_LT(all.worstLanding, 1e-4);
    EXPECT_EQ(all.lost + all.extra, 0);
    std::cout << fields << " fields, " << all.lit << " lit, worst " << all.worstLanding << " mm" << std::endl;
}

// Newton's method from the chief ray's path length loses rays on this lens's deep aspheres that it
// finds from the base conic.
TEST(OpticsTraceDelta, RaysFoundFromTheBaseConicAreFound)
{
    LensDatabase database(kArchive);
    Prescription lens;
    std::string error;
    ASSERT_TRUE(database.prescription("Leica/summilux-c-100mm-t1.4", &lens, &error)) << error;
    const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    std::mt19937 random(1);
    DeltaComparison all;
    const double semi = frontSemiDiameter(lens);
    for (int k = 0; k < 24; ++k) {
        const double distance = std::pow(10., uniform(random, 2.5, 5.));
        const Vec3 origin { distance * uniform(random, -0.2, 0.2), distance * uniform(random, -0.1, 0.1), -distance };
        double x = 0., y = 0.;
        if (aimAtStopCentre(system, random, origin, 1.5 * semi, &x, &y)) {
            compareDeltas(system, random, "field " + std::to_string(k), origin, x, y, semi, 1600, &all);
        }
    }
    EXPECT_GT(all.compared, 1000);
    EXPECT_EQ(all.lost, 0);
    EXPECT_EQ(all.rimsDiffer, 0);
    EXPECT_LT(all.worstLanding, 1e-4) << all.worstLens;
}

// A concave first surface lies behind the front vertex plane at its edge, and a stop behind the
// surface before it is reached by going back.
TEST(OpticsTraceDelta, ConcaveFrontAndVirtualStopTraceAsInDoublePrecision)
{
    Prescription lens;
    lens.surfaces.push_back(surface(SurfaceType::Standard, -40., 4., 12., 1.6));
    lens.surfaces.push_back(surface(SurfaceType::Standard, -60., -6., 12.));
    lens.surfaces.push_back(surface(SurfaceType::Stop, 0., 9., 8.));
    lens.surfaces.push_back(biconic(50., 0.));
    lens.surfaces.back().nd = 1.5;
    lens.surfaces.back().spacing = 5.;
    lens.surfaces.push_back(biconic(-70., 90.));
    lens.surfaces.back().conic = -0.4;
    lens.surfaces.back().spacing = 60.;
    lens.imageDistance = 60.;
    const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    std::mt19937 random(1);
    DeltaComparison all;
    compareDeltas(system, random, "synthetic", Vec3 { 30., 12., -400. }, 0.4, 0.2, 12., 4000, &all);
    EXPECT_GT(all.lit, 500);
    EXPECT_EQ(all.lost + all.extra, 0);
    EXPECT_EQ(all.rimsDiffer, 0);
    EXPECT_LT(all.worstLanding, 1e-5);
}

TEST(OpticsTraceDelta, TheLastRimOfALongLensBlocks)
{
    Prescription lens;
    lens.surfaces.push_back(surface(SurfaceType::Stop, 0., 1., 20.));
    for (int i = 0; i < 69; ++i) {
        lens.surfaces.push_back(surface(SurfaceType::Standard, i % 2 == 0 ? 400. : -400., 1., 30., i % 2 == 0 ? 1.5 : 1.));
    }
    lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 10., 5.));
    const TraceSystem system(lens, kNoCatalogue, std::string(), 0., { kWavelengthDNm });
    DeltaChief chief;
    ASSERT_TRUE(recordChiefRay(system, 0, Vec3 { 0., 0., -1000. }, 0., 0., system.imagePlaneZ(), &chief));
    for (const DeltaCode code : { DeltaCode::Baseline, DeltaCode::Avx2 }) {
        if (!deltaCodeSupported(code)) {
            continue;
        }
        const float x[kDeltaLanes] = { 0.f, 1.f, 2.f, 3.f, 15.f, 16.f, 17.f, 18.f }, y[kDeltaLanes] = {};
        DeltaHits hits;
        traceDeltas(chief, x, y, &hits, code);
        for (int l = 0; l < kDeltaLanes; ++l) {
            ASSERT_NE(0, hits.valid[l]) << l;
            const TraceResult r = traceThrough(system, Vec3 { 0., 0., -1000. }, x[l], y[l]);
            EXPECT_EQ(l >= 4, r.rrel > 1.) << l;
            EXPECT_EQ(l >= 4, hits.blocked[l] != 0) << l;
        }
    }
}

TEST(OpticsTraceDelta, SurfacesWithoutEquationsAreRefused)
{
    const auto records = [](const Surface& s) {
        DeltaChief chief;

        return recordChiefRay(single(s), 0, Vec3 { 0., 0., -100. }, 1., 0.5, 20., &chief);
    };
    EXPECT_TRUE(records(surface(SurfaceType::Standard, 50., 1., 10., 1.5)));
    EXPECT_FALSE(records(toroidal(50., 100.)));

    Surface odd = surface(SurfaceType::ExtendedOddAsphere, 50., 1., 10., 1.5);
    odd.coefficients = { 0., 0., 1e-5 };
    EXPECT_TRUE(records(odd));
    odd.coefficients[0] = 1e-3;
    EXPECT_FALSE(records(odd));

    Surface even = surface(SurfaceType::EvenAsphere, 50., 1., 10., 1.5);
    even.coefficients = { 0., 1e-6 };
    EXPECT_TRUE(records(even));
    even.coefficients = { 0., 1., -0.01 };
    EXPECT_FALSE(records(even));
}

// A plano-convex element focuses at R / (n - 1) whatever its thickness, in each section.
TEST(OpticsParaxial, BiconicAndToroidHavePowerPerMeridian)
{
    const double n = 1.5;
    const struct {
        Surface front;
        double radiusY;
        double radiusX;
    } cases[] = {
        { biconic(50., 100.), 50., 100. },
        { toroidal(50., 100.), 50., 100. },
        // A y^2 term a adds 2 a to the y-z curvature.
        { toroidal(50., 100., { 0.5 / 100. }), 1. / (1. / 50. + 1. / 100.), 100. },
    };
    for (const auto& c : cases) {
        Prescription lens;
        lens.surfaces.push_back(surface(SurfaceType::Stop, 0., 1., 10.));
        lens.surfaces.push_back(c.front);
        lens.surfaces.push_back(surface(SurfaceType::Standard, 0., 100., 20.));
        ParaxialFacts y, x;
        std::string error;
        ASSERT_TRUE(paraxialFacts(lens, &y, &error, {}, Meridian::YZ)) << error;
        ASSERT_TRUE(paraxialFacts(lens, &x, &error, {}, Meridian::XZ)) << error;
        EXPECT_NEAR(y.effectiveFocalLength, c.radiusY / (n - 1.), 1e-9);
        EXPECT_NEAR(x.effectiveFocalLength, c.radiusX / (n - 1.), 1e-9);
    }
    Prescription lens;
    lens.surfaces.push_back(biconic(50., 100.));
    EXPECT_TRUE(lens.isAnamorphic());
}

namespace {

const char* const kAnamorphicFixture = NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx";
// The front cylinder group's air gap in anamorphic_2x.zmx: its 36.238854 mm spacing.
const int kFixtureGap = 2;

// Each surface's index at 550 nm with Schott glass, as the lens table focuses.
std::vector<double>
greenIndex(const Prescription& lens)
{
    static GlassCatalogue catalogue;
    static const bool loaded = [] {
        std::string error;

        return catalogue.load(NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json", &error);
    }();
    EXPECT_TRUE(loaded);
    const TraceSystem media(lens, catalogue, "Schott", 0., { 550. });
    std::vector<double> out;
    for (size_t i = 0; i < lens.surfaces.size(); ++i) {
        out.push_back(media.ior((int)i, 0));
    }

    return out;
}

// The x-z image less the y-z image of the object distanceMm in front of the y-z entrance pupil.
double
splitAt(const Prescription& lens,
        double distanceMm,
        const std::vector<double>& ior)
{
    ParaxialFacts y, x;
    std::string error;
    EXPECT_TRUE(paraxialFacts(lens, &y, &error, ior, Meridian::YZ)) << error;
    EXPECT_TRUE(paraxialFacts(lens, &x, &error, ior, Meridian::XZ)) << error;
    double zY = 0., zX = 0.;
    EXPECT_TRUE(focusTo(lens, distanceMm, &zY, &error, ior, Meridian::YZ)) << error;
    EXPECT_TRUE(focusTo(lens, distanceMm + x.entrancePupilZ - y.entrancePupilZ, &zX, &error, ior, Meridian::XZ)) << error;

    return zX - zY;
}

} // namespace

TEST(OpticsFrontFocus, FixtureAtItsDesignDistanceKeepsItsGap)
{
    const Prescription lens = load(kAnamorphicFixture);
    ASSERT_NEAR(lens.surfaces[kFixtureGap].spacing, 36.238854, 1e-9);
    const std::vector<double> ior = greenIndex(lens);
    double spacing = 0.;
    bool limited = true;
    std::string error;
    ASSERT_TRUE(focusFrontGroup(lens, 5000., kFixtureGap, ior, &spacing, &limited, &error)) << error;
    EXPECT_NEAR(spacing, 36.238854, 1e-3);
    EXPECT_FALSE(limited);
}

TEST(OpticsFrontFocus, ASolvedGapIsKeptExactly)
{
    Prescription lens = load(kAnamorphicFixture);
    const std::vector<double> ior = greenIndex(lens);
    double spacing = 0.;
    bool limited = true;
    std::string error;
    ASSERT_TRUE(focusFrontGroup(lens, 3000., kFixtureGap, ior, &spacing, &limited, &error)) << error;
    lens.surfaces[kFixtureGap].spacing = spacing;
    double again = 0.;
    ASSERT_TRUE(focusFrontGroup(lens, 3000., kFixtureGap, ior, &again, &limited, &error)) << error;
    EXPECT_EQ(again, spacing);
    EXPECT_FALSE(limited);
}

TEST(OpticsFrontFocus, SolvedGapBringsXAndYTogether)
{
    const Prescription lens = load(kAnamorphicFixture);
    const std::vector<double> ior = greenIndex(lens);
    for (const double S : { 2000., 12000., -5000. }) {
        double spacing = 0.;
        bool limited = true;
        std::string error;
        ASSERT_TRUE(focusFrontGroup(lens, S, kFixtureGap, ior, &spacing, &limited, &error)) << error;
        EXPECT_FALSE(limited) << S;
        EXPECT_GT(std::fabs(splitAt(lens, S, ior)), 0.1) << S;
        Prescription moved = lens;
        moved.surfaces[kFixtureGap].spacing = spacing;
        EXPECT_LT(std::fabs(splitAt(moved, S, ior)), 1e-4) << S;
    }
}

// Nearer focus closes the gap, as a Galilean front group focuses.
TEST(OpticsFrontFocus, GapIsMonotoneInDistance)
{
    const Prescription lens = load(kAnamorphicFixture);
    const std::vector<double> ior = greenIndex(lens);
    double previous = 0.;
    for (const double S : { 500., 1000., 2000., 5000., 12000., 1e5, 1e7 }) {
        double spacing = 0.;
        bool limited = true;
        std::string error;
        ASSERT_TRUE(focusFrontGroup(lens, S, kFixtureGap, ior, &spacing, &limited, &error)) << error;
        EXPECT_FALSE(limited) << S;
        EXPECT_GT(spacing, previous) << S;
        previous = spacing;
    }
}

TEST(OpticsFrontFocus, TravelRunsFromTheSurfacesMeetingToOneFocalLengthOpen)
{
    const Prescription lens = load(kAnamorphicFixture);
    const std::vector<double> ior = greenIndex(lens);
    double lo = 0., hi = 0.;
    ASSERT_TRUE(frontGroupTravel(lens, kFixtureGap, 50., ior, &lo, &hi));
    EXPECT_NEAR(lo, 0.05, 1e-12);
    EXPECT_NEAR(hi, 36.238854 + 50., 1e-9);
    EXPECT_FALSE(frontGroupTravel(lens, (int)lens.surfaces.size() - 1, 50., ior, &lo, &hi));
    EXPECT_FALSE(frontGroupTravel(lens, -1, 50., ior, &lo, &hi));
}

namespace {

// The fixture with both surfaces of its focus gap 1 mm across, narrower than the beam there, so the
// travel compares them out to their rims. Each sag is a polynomial term with no paraxial power,
// reaching rimSag behind its vertex at the rim: an r^4 term, or a y^4 one on a toroid flat in x.
Prescription
fixtureWithGapSags(double frontSag,
                   bool frontInYOnly,
                   double backSag,
                   bool backInYOnly)
{
    Prescription lens = load(kAnamorphicFixture);
    const auto shape = [](Surface& s, double rimSag, bool inYOnly) {
        s.semiDiameter = 1.;
        s.type = inYOnly ? SurfaceType::Toroidal : SurfaceType::EvenAsphere;
        s.rotationRadius = 0.;
        s.coefficients = { 0., rimSag };
    };
    shape(lens.surfaces[kFixtureGap], frontSag, frontInYOnly);
    shape(lens.surfaces[kFixtureGap + 1], backSag, backInYOnly);

    return lens;
}

double
closedSpacing(const Prescription& lens)
{
    double lo = 0., hi = 0.;
    EXPECT_TRUE(frontGroupTravel(lens, kFixtureGap, 50., greenIndex(lens), &lo, &hi));

    return lo;
}

} // namespace

TEST(OpticsFrontFocus, TravelStopsWhereTheSurfacesMeetInEitherMeridian)
{
    // The front surface reaching back 2 mm at its rim closes the gap to 2.05 mm.
    EXPECT_NEAR(closedSpacing(fixtureWithGapSags(2., false, 0., false)), 2.05, 1e-9);
    // A back surface curving away just as far leaves the full travel: heights are compared one by
    // one, not the two rims' worst sags summed.
    EXPECT_NEAR(closedSpacing(fixtureWithGapSags(2., false, 2., false)), 0.05, 1e-9);
    // The back surface curving away in y only still meets the front one in x.
    EXPECT_NEAR(closedSpacing(fixtureWithGapSags(2., false, 2., true)), 2.05, 1e-9);
    // The front surface reaching back in y only clears a back surface curving away in both.
    EXPECT_NEAR(closedSpacing(fixtureWithGapSags(2., true, 2., false)), 0.05, 1e-9);
}

// Past the beam's footprint the surfaces may meet: the travel looks only as far out as light goes.
TEST(OpticsFrontFocus, TravelIgnoresTheRimOutsideTheBeam)
{
    Prescription lens = load(kAnamorphicFixture);
    Surface& front = lens.surfaces[kFixtureGap];
    const double beam = front.semiDiameter;
    front.semiDiameter = 10. * beam;
    front.type = SurfaceType::EvenAsphere;
    front.coefficients = { 0., 2. / std::pow(front.semiDiameter, 4.) };
    const double lo = closedSpacing(lens);
    EXPECT_GT(lo, 0.05);
    EXPECT_LT(lo, 0.05 + 2. * std::pow(0.1, 4.) + 1e-12);
}

// The travel is a physical limit: past it the gap stops there and the solve says so.
TEST(OpticsFrontFocus, ShortTravelStopsAtItsLimit)
{
    const Prescription lens = fixtureWithGapSags(35.5 - 0.05, false, 0., false);
    const std::vector<double> ior = greenIndex(lens);
    double spacing = 0.;
    bool limited = false;
    std::string error;
    ASSERT_TRUE(focusFrontGroup(lens, 2000., kFixtureGap, ior, &spacing, &limited, &error)) << error;
    EXPECT_TRUE(limited);
    EXPECT_NEAR(spacing, 35.5, 1e-9);
    ASSERT_TRUE(focusFrontGroup(lens, 12000., kFixtureGap, ior, &spacing, &limited, &error)) << error;
    EXPECT_FALSE(limited);
}

TEST(OpticsFrontFocus, FixtureFocusesByItsCylinderGroupsAirGap)
{
    const Prescription lens = load(kAnamorphicFixture);
    EXPECT_EQ(frontFocusGap(lens, greenIndex(lens)), kFixtureGap);
    EXPECT_EQ(frontFocusGap(lens), kFixtureGap);
}

TEST(OpticsFrontFocus, SphericalLensHasNoFocusGap)
{
    Prescription lens;
    ASSERT_TRUE(builtinLens("dgauss50", &lens));
    EXPECT_EQ(frontFocusGap(lens), -1);
}

// A cylinder pair behind a powered spherical group is a rear anamorphic: the sensor focuses it.
TEST(OpticsFrontFocus, RearCylinderGroupHasNoFocusGap)
{
    Prescription lens;
    ASSERT_TRUE(builtinLens("dgauss50", &lens));
    const double back = lens.surfaces.back().spacing;
    lens.surfaces.back().spacing = 2.;
    const auto cylinder = [](double curvature, double spacing, double nd) {
        Surface s;
        s.type = SurfaceType::CylinderX;
        s.curvature = curvature;
        s.spacing = spacing;
        s.semiDiameter = 8.;
        s.nd = nd;

        return s;
    };
    lens.surfaces.push_back(cylinder(-1. / 60., 2., 1.5168));
    lens.surfaces.push_back(cylinder(0., 4., 1.));
    lens.surfaces.push_back(cylinder(1. / 40., 2., 1.5168));
    lens.surfaces.push_back(cylinder(0., back, 1.));
    ASSERT_TRUE(lens.isAnamorphic());
    EXPECT_EQ(frontFocusGap(lens), -1);
}

TEST(OpticsFrontFocus, AGapWithNoSurfaceBehindItFails)
{
    const Prescription lens = load(kAnamorphicFixture);
    double spacing = 0.;
    bool limited = false;
    std::string error;
    EXPECT_FALSE(focusFrontGroup(lens, 2000., (int)lens.surfaces.size() - 1, {}, &spacing, &limited, &error));
    EXPECT_FALSE(error.empty());
}
