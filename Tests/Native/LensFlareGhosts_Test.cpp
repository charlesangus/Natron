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
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Generator/LensFlareDiagram.h"
#include "Engine/Nodes/Generator/LensFlareGhostImage.h"
#include "Engine/Nodes/Generator/LensFlareGhosts.h"
#include "Engine/Optics/Aperture.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Spectral.h"
#include "Engine/Optics/Trace.h"

using namespace Natron::LensFlareGhosts;
using Natron::Optics::GlassCatalogue;
using Natron::Optics::Prescription;
using Natron::Optics::TraceResult;
using Natron::Optics::TraceSystem;
using Natron::Optics::Vec3;

namespace {

const GlassCatalogue kNoCatalogue;

Prescription
lens(const char* id)
{
    Prescription p;
    if (!Natron::Optics::builtinLens(id, &p)) {
        ADD_FAILURE() << "no built-in lens " << id;
    }

    return p;
}

// A light two thirds of the way from the centre to the top-right corner of a full-frame 3:2 film.
Vec3
offAxis(double focalLength)
{
    const FilmFormat format { 0., 0., 1920., 1280. };

    return lightDirection(1600., 1067., format, 36., focalLength);
}

std::vector<GhostGrid>
preprocess(const TraceSystem& system,
           const Vec3& direction,
           const PreprocessSettings& settings)
{
    std::vector<GhostGrid> grids;
    EXPECT_TRUE(preprocessGhosts(system, 0, direction, settings, 4, std::function<bool()>(), &grids));

    return grids;
}

} // namespace

TEST(LensFlareGhosts, DiscMeshCountsMatchTheFormulas)
{
    for (int d = 1; d <= 12; ++d) {
        EXPECT_EQ(DiscMesh::vertexCount(d), 1 + 3 * d * (d + 1));
        EXPECT_EQ(DiscMesh::triangleCount(d), 6 * d * d);
        const std::vector<Vec2> vertices = DiscMesh::vertices(2., d);
        const std::vector<std::array<int, 3>> triangles = DiscMesh::triangles(d);
        ASSERT_EQ((int)vertices.size(), DiscMesh::vertexCount(d));
        ASSERT_EQ((int)triangles.size(), DiscMesh::triangleCount(d));

        std::set<int> used;
        for (const std::array<int, 3>& t : triangles) {
            for (int v : t) {
                ASSERT_GE(v, 0);
                ASSERT_LT(v, DiscMesh::vertexCount(d));
                used.insert(v);
            }
            const Vec2& a = vertices[t[0]];
            const Vec2& b = vertices[t[1]];
            const Vec2& c = vertices[t[2]];
            const double cross = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
            EXPECT_LT(cross, 0.) << "every triangle winds the same way and none is degenerate";
        }
        EXPECT_EQ((int)used.size(), DiscMesh::vertexCount(d));

        const std::vector<std::array<int, 6>> neighbours = DiscMesh::neighbours(d);
        ASSERT_EQ((int)neighbours.size(), DiscMesh::vertexCount(d));
        int references = 0;
        for (const std::array<int, 6>& n : neighbours) {
            for (int face : n) {
                if (face >= 0) {
                    ++references;
                    EXPECT_LT(face, DiscMesh::triangleCount(d));
                }
            }
        }
        EXPECT_EQ(references, 3 * DiscMesh::triangleCount(d));
        EXPECT_EQ(std::count(neighbours[0].begin(), neighbours[0].end(), -1), 0);
        EXPECT_NEAR(DiscMesh::triangleArea(2., d), std::numbers::pi * 4. / (6. * d * d), 1e-12);
    }
}

TEST(LensFlareGhosts, DiscMeshCountsDoNotOverflowPastTheMaximumDivisions)
{
    const std::int64_t d = 20000;
    EXPECT_EQ(DiscMesh::vertexCount((int)d), 1 + 3 * d * (d + 1));
    EXPECT_EQ(DiscMesh::triangleCount((int)d), 6 * d * d);
    EXPECT_LE(3 * DiscMesh::triangleCount(Natron::LensFlareGhosts::kMaxDivisions), (std::int64_t)INT_MAX);
}

TEST(LensFlareGhosts, DiscMeshOuterRingSpansTheRadius)
{
    const std::vector<Vec2> vertices = DiscMesh::vertices(3., 4);
    EXPECT_EQ(vertices[0].x, 0.);
    EXPECT_EQ(vertices[0].y, 0.);
    for (int i = (int)DiscMesh::vertexCount(3); i < (int)DiscMesh::vertexCount(4); ++i) {
        EXPECT_NEAR(std::hypot(vertices[i].x, vertices[i].y), 3., 1e-12);
    }
    EXPECT_EQ(DiscMesh::vertexIndex(-1, 5), 0);
    EXPECT_EQ(DiscMesh::vertexIndex(1, 12), DiscMesh::vertexIndex(1, 0));
}

TEST(LensFlareGhosts, LightDirectionFollowsTheFilmAndFocalLength)
{
    const FilmFormat format { 0., 0., 1920., 1080. };
    const Vec3 centre = lightDirection(960., 540., format, 36., 50.);
    EXPECT_NEAR(centre.x, 0., 1e-12);
    EXPECT_NEAR(centre.y, 0., 1e-12);
    EXPECT_NEAR(centre.z, 1., 1e-12);

    const Vec3 right = lightDirection(1920., 540., format, 36., 50.);
    EXPECT_NEAR(std::atan2(right.x, right.z), std::atan(18. / 50.), 1e-12);
    EXPECT_NEAR(right.y, 0., 1e-12);

    // The film's height follows the format, not a fixed sensor height.
    const Vec3 top = lightDirection(960., 1080., format, 36., 50.);
    EXPECT_NEAR(std::atan2(top.y, top.z), std::atan(36. * 1080. / 1920. / 2. / 50.), 1e-12);

    const Vec3 outside = lightDirection(-1920., 540., format, 36., 50.);
    EXPECT_NEAR(std::atan2(outside.x, outside.z), -std::atan(3. * 18. / 50.), 1e-12);

    const Vec2 azimuth = lightAzimuth(lightDirection(1920., 1080., format, 36., 50.));
    EXPECT_NEAR(azimuth.x, 18. / std::hypot(18., 10.125), 1e-12);
    EXPECT_NEAR(azimuth.y, 10.125 / std::hypot(18., 10.125), 1e-12);
    EXPECT_EQ(lightAzimuth(centre).x, 1.);
    EXPECT_EQ(lightAzimuth(centre).y, 0.);
}

TEST(LensFlareGhosts, OnAxisLightCentresEveryGrid)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    PreprocessSettings settings;
    settings.cullPercentage = 0.;
    const std::vector<GhostGrid> grids = preprocess(system, Vec3 { 0., 0., 1. }, settings);
    ASSERT_FALSE(grids.empty());
    for (const GhostGrid& g : grids) {
        EXPECT_NEAR(g.centre.x, 0., 1e-6) << g.ghostIndex;
        EXPECT_NEAR(g.centre.y, 0., 1e-6) << g.ghostIndex;
        EXPECT_GT(g.radius, 0.);
        EXPECT_LE(g.radius, p.surfaces[0].semiDiameter);
    }
}

TEST(LensFlareGhosts, CullPercentageKeepsHalfOfTheLitGhosts)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    const Vec3 direction = offAxis(50.);
    PreprocessSettings settings;
    settings.cullPercentage = 0.;
    const std::vector<GhostGrid> all = preprocess(system, direction, settings);
    ASSERT_GE(all.size(), 4u);
    EXPECT_LE(all.size(), Natron::Optics::enumerateGhosts(p).size());
    for (const GhostGrid& g : all) {
        EXPECT_GT(g.meanIntensity, kBlackGhostIntensity);
    }

    settings.cullPercentage = 0.5;
    const std::vector<GhostGrid> half = preprocess(system, direction, settings);
    EXPECT_EQ(half.size(), (all.size() + 1) / 2);
    double dimmestKept = 1e300;
    for (const GhostGrid& g : half) {
        dimmestKept = std::min(dimmestKept, g.meanIntensity);
    }
    for (const GhostGrid& g : all) {
        const bool kept = std::any_of(half.begin(), half.end(), [&](const GhostGrid& h) { return h.ghostIndex == g.ghostIndex; });
        EXPECT_EQ(kept, g.meanIntensity >= dimmestKept) << g.ghostIndex;
    }

    settings.cullPercentage = 1.;
    EXPECT_TRUE(preprocess(system, direction, settings).empty());
}

TEST(LensFlareGhosts, MoreDistortedGhostsGetMoreDivisions)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    PreprocessSettings settings;
    settings.cullPercentage = 0.;
    settings.minDivisions = 8;
    settings.maxDivisions = 40;
    std::vector<GhostGrid> grids = preprocess(system, offAxis(50.), settings);
    ASSERT_GE(grids.size(), 2u);
    std::sort(grids.begin(), grids.end(), [](const GhostGrid& a, const GhostGrid& b) { return a.areaVariation < b.areaVariation; });
    ASSERT_LT(grids.front().areaVariation, grids.back().areaVariation);
    EXPECT_EQ(grids.front().divisions, 8);
    EXPECT_EQ(grids.back().divisions, 40);
    for (size_t i = 1; i < grids.size(); ++i) {
        EXPECT_GE(grids[i].divisions, grids[i - 1].divisions) << grids[i].ghostIndex;
    }
}

TEST(LensFlareGhosts, GridCoversEveryValidRay)
{
    for (const char* id : { "dgauss50", "tessar50", "planar50" }) {
        const Prescription p = lens(id);
        const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
        const Vec3 direction = offAxis(50.);
        PreprocessSettings settings;
        settings.cullPercentage = 0.;
        const std::vector<GhostGrid> grids = preprocess(system, direction, settings);
        ASSERT_FALSE(grids.empty()) << id;
        const std::vector<Natron::Optics::GhostPath> paths = Natron::Optics::enumerateGhosts(p);
        bool shrunk = false;
        for (const GhostGrid& g : grids) {
            ASSERT_LT(g.ghostIndex, (int)paths.size());
            EXPECT_TRUE(g.path == paths[g.ghostIndex]);
            const GhostGrid start = initialGrid(p, g.path, g.ghostIndex, direction);
            const std::vector<TraceResult> rays = traceGrid(system, start, direction, 0);
            const std::vector<char> inside = raysInsideGhost(rays, settings.fStop);
            const std::vector<Vec2> local = DiscMesh::vertices(start.radius, start.divisions);
            int covered = 0;
            for (size_t i = 0; i < local.size(); ++i) {
                if (!inside[i]) {
                    continue;
                }
                const Vec2 q = start.position(local[i]);
                EXPECT_LE(std::hypot(q.x - g.centre.x, q.y - g.centre.y), g.radius + 1e-9) << id << " ghost " << g.ghostIndex;
                ++covered;
            }
            EXPECT_GT(covered, 0) << id << " ghost " << g.ghostIndex;
            shrunk = shrunk || g.radius < start.radius;
        }
        EXPECT_TRUE(shrunk) << id;
    }
}

namespace {

const char* const kLensArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";

// The lens browser's preview light, on a full-frame 3:2 film through the lens's focal length.
Vec3
previewLight(const Prescription& p)
{
    Natron::Optics::ParaxialFacts facts;
    std::string error;
    EXPECT_TRUE(Natron::Optics::paraxialFacts(p, &facts, &error)) << error;
    const FilmFormat format { 0., 0., 1920., 1280. };

    return lightDirection(0.72 * 1920., 0.68 * 1280., format, 36., facts.effectiveFocalLength);
}

bool
sameGrid(const GhostGrid& a,
         const GhostGrid& b)
{
    return a.divisions == b.divisions && a.radius == b.radius && a.centre.x == b.centre.x && a.centre.y == b.centre.y
        && a.axis.x == b.axis.x && a.axis.y == b.axis.y;
}

bool
passesStop(const TraceResult& r,
           double fStop)
{
    return r.valid && std::isfinite(r.reflectance) && insideClearApertures(r.rrel)
        && std::max(std::fabs(r.stopX), std::fabs(r.stopY)) <= 1. / fStop;
}

// Expects grid, seeded over a beam, to have rays through the stop and none on its outermost ring,
// which then lies outside the beam.
void
expectSeededOverTheBeam(const TraceSystem& system,
                        const GhostGrid& grid,
                        const Vec3& direction,
                        double fStop,
                        const std::string& what)
{
    const std::vector<TraceResult> rays = traceGrid(system, grid, direction, 0);
    const size_t outerRing = (size_t)DiscMesh::vertexCount(grid.divisions - 1);
    int throughStop = 0;
    int onOuterRing = 0;
    for (size_t k = 0; k < rays.size(); ++k) {
        if (passesStop(rays[k], fStop)) {
            ++throughStop;
            onOuterRing += k >= outerRing;
        }
    }
    EXPECT_GT(throughStop, 0) << what;
    EXPECT_EQ(onOuterRing, 0) << what;
}

Prescription
databaseLens(const char* id)
{
    Natron::Optics::LensDatabase database(kLensArchive);
    Prescription p;
    std::string error;
    EXPECT_TRUE(database.prescription(id, &p, &error)) << error;

    return p;
}

const char* const kSigma8mm = "Sigma/Sigma 8mm F3.5 EX DG Circular Fisheye";

} // namespace

TEST(LensFlareGhosts, SmallPupilGhostsAreSeededInsideTheBeam)
{
    const Prescription p = databaseLens(kSigma8mm);
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    const Vec3 direction = previewLight(p);
    const PreprocessSettings settings;
    const std::vector<Natron::Optics::GhostPath> paths = Natron::Optics::enumerateGhosts(p);
    ASSERT_FALSE(paths.empty());
    const std::vector<int> reach = meridionalReach(system, direction, 0);

    int emptyByDefault = 0;
    int seeded = 0;
    for (size_t i = 0; i < paths.size(); ++i) {
        const std::string what = "ghost " + std::to_string(i);
        const GhostGrid whole = initialGrid(p, paths[i], (int)i, direction);
        GhostStats stats;
        const GhostGrid grid = initialGrid(system, paths[i], (int)i, direction, 0, settings.fStop, &stats);
        EXPECT_TRUE(sameGrid(grid, initialGrid(system, paths[i], (int)i, direction, 0, settings.fStop, nullptr, &reach))) << what;
        if (measureGhost(system, whole, direction, 0, settings.fStop).hasStopTriangles) {
            EXPECT_TRUE(sameGrid(grid, whole)) << what;
            continue;
        }
        ++emptyByDefault;
        if (sameGrid(grid, whole)) {
            EXPECT_FALSE(stats.hasStopTriangles) << what;
            continue;
        }
        ++seeded;
        EXPECT_EQ(grid.divisions, kPreprocessDivisions) << what;
        EXPECT_LT(grid.radius, whole.radius) << what;
        EXPECT_TRUE(stats.hasStopTriangles) << what;
        EXPECT_GT(stats.meanIntensity, 0.) << what;
        expectSeededOverTheBeam(system, grid, direction, settings.fStop, what);
    }
    EXPECT_GT(emptyByDefault, 0);
    EXPECT_GT(seeded, emptyByDefault / 2);

    const std::vector<GhostGrid> survivors = preprocess(system, direction, settings);
    EXPECT_FALSE(survivors.empty());
}

TEST(LensFlareGhosts, GhostsWithTrianglesButNoRayThroughTheStopAreSeeded)
{
    const Prescription p = databaseLens("Nikon/Nikon AF Zoom-Nikkor 28-85mm f3.5-4.5");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    const Vec3 direction = previewLight(p);
    const PreprocessSettings settings;
    const std::vector<Natron::Optics::GhostPath> paths = Natron::Optics::enumerateGhosts(p);
    int seeded = 0;
    for (size_t i = 0; i < paths.size(); ++i) {
        const GhostGrid whole = initialGrid(p, paths[i], (int)i, direction);
        const GhostStats wholeStats = measureGhost(system, whole, direction, 0, settings.fStop);
        if (!wholeStats.hasTriangles || wholeStats.hasStopTriangles) {
            continue;
        }
        const std::string what = "ghost " + std::to_string(i);
        GhostStats stats;
        const GhostGrid grid = initialGrid(system, paths[i], (int)i, direction, 0, settings.fStop, &stats);
        if (sameGrid(grid, whole)) {
            EXPECT_FALSE(stats.hasStopTriangles) << what;
            continue;
        }
        ++seeded;
        EXPECT_TRUE(stats.hasStopTriangles) << what;
        expectSeededOverTheBeam(system, grid, direction, settings.fStop, what);
    }
    EXPECT_GT(seeded, 0);
}

namespace {

const char* const kSirui = "Sirui/anamorphic-1.33x-24mm-f2.8";

// A light two thirds of the way from the centre to the top-right corner of a full-frame 3:2 film, through the lens's
// focal length.
Vec3
diagonalLight(const Prescription& p)
{
    Natron::Optics::ParaxialFacts facts;
    std::string error;
    EXPECT_TRUE(Natron::Optics::paraxialFacts(p, &facts, &error)) << error;

    return offAxis(facts.effectiveFocalLength);
}

} // namespace

TEST(LensFlareGhosts, AnamorphicGhostsAreSeededOffTheMeridionalLine)
{
    const Prescription p = databaseLens(kSirui);
    ASSERT_TRUE(p.isAnamorphic());
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    const Vec3 direction = diagonalLight(p);
    const PreprocessSettings settings;
    const std::vector<Natron::Optics::GhostPath> paths = Natron::Optics::enumerateGhosts(p);
    ASSERT_FALSE(paths.empty());
    const std::vector<int> reach = meridionalReach(system, direction, 0);

    // Coarser than initialGrid's lattice and offset from it by half a step, so the two never sample the same points.
    constexpr int kBruteSteps = 40;
    int lit = 0;
    for (size_t i = 0; i < paths.size(); ++i) {
        const std::string what = "ghost " + std::to_string(i);
        const GhostGrid whole = initialGrid(p, paths[i], (int)i, direction);
        const double step = 2. * whole.radius / kBruteSteps;
        bool anyThroughStop = false;
        for (int iy = 0; iy < kBruteSteps && !anyThroughStop; ++iy) {
            for (int ix = 0; ix < kBruteSteps && !anyThroughStop; ++ix) {
                const Natron::LensFlareGhosts::Vec2 local { -whole.radius + (ix + 0.5) * step,
                                                            -whole.radius + (iy + 0.5) * step };
                if (std::hypot(local.x, local.y) > whole.radius) {
                    continue;
                }
                const Natron::LensFlareGhosts::Vec2 q = whole.position(local);
                const TraceResult r = system.traceGhost(system.rayAtFrontSurface(q.x, q.y, direction), 0,
                                                        paths[i].bounce1, paths[i].bounce2);
                anyThroughStop = passesStop(r, settings.fStop);
            }
        }
        GhostStats stats;
        const GhostGrid grid = initialGrid(system, paths[i], (int)i, direction, 0, settings.fStop, &stats);
        EXPECT_TRUE(sameGrid(grid, initialGrid(system, paths[i], (int)i, direction, 0, settings.fStop, nullptr, &reach)))
            << what;
        if (!anyThroughStop) {
            continue;
        }
        ++lit;
        EXPECT_TRUE(stats.hasStopTriangles) << what << " has rays through the stop that its grid misses";
    }
    EXPECT_GT(lit, 0);
}

namespace {

// Where the chief ray along direction, the one through the stop's centre, meets the image plane: Newton's method on the
// front-surface point with a finite-difference Jacobian of the stop position.
bool
chiefRayImage(const TraceSystem& system,
              const Vec3& direction,
              double* x,
              double* y)
{
    constexpr double kStep = 1e-4;
    const auto stopAt = [&](double fx, double fy) {
        return system.traceSequential(system.rayAtFrontSurface(fx, fy, direction), 0);
    };
    double fx = 0.;
    double fy = 0.;
    for (int iteration = 0; iteration < 30; ++iteration) {
        const TraceResult r = stopAt(fx, fy);
        if (!r.valid) {
            return false;
        }
        if (std::hypot(r.stopX, r.stopY) < 1e-10) {
            *x = r.ray.position.x;
            *y = r.ray.position.y;

            return true;
        }
        const TraceResult rx = stopAt(fx + kStep, fy);
        const TraceResult ry = stopAt(fx, fy + kStep);
        const double a = (rx.stopX - r.stopX) / kStep;
        const double b = (ry.stopX - r.stopX) / kStep;
        const double c = (rx.stopY - r.stopY) / kStep;
        const double d = (ry.stopY - r.stopY) / kStep;
        const double det = a * d - b * c;
        if (!rx.valid || !ry.valid || det == 0.) {
            return false;
        }
        fx -= (d * r.stopX - b * r.stopY) / det;
        fy -= (a * r.stopY - c * r.stopX) / det;
    }

    return false;
}

} // namespace

TEST(LensFlareGhosts, ChiefRayOfTheLightLandsOnItsPixel)
{
    const FilmFormat format { 0., 0., 1920., 1280. };
    constexpr double kSensorWidth = 36.;
    // Near enough the axis that distortion moves the chief ray by a small fraction of a pixel, far enough that a 2x
    // squeeze traced through the y-z focal length alone misses by tens of pixels.
    const double lightX = 960. + 96.;
    const double lightY = 640. + 64.;
    for (const Prescription& p : { lens("dgauss50"), databaseLens("Panavision/c50-50mm-t2.3") }) {
        SCOPED_TRACE(p.name);
        Natron::Optics::ParaxialFacts facts;
        std::string error;
        ASSERT_TRUE(Natron::Optics::paraxialFacts(p, &facts, &error)) << error;
        const double focalX = focalLengthX(p, facts.effectiveFocalLength);
        if (p.isAnamorphic()) {
            EXPECT_GT(std::fabs(focalX - facts.effectiveFocalLength), 0.1 * facts.effectiveFocalLength);
        } else {
            EXPECT_EQ(focalX, facts.effectiveFocalLength);
            const Vec3 a = lightDirection(lightX, lightY, format, kSensorWidth, facts.effectiveFocalLength);
            const Vec3 b = lightDirection(lightX, lightY, format, kSensorWidth, facts.effectiveFocalLength, focalX);
            EXPECT_TRUE(a.x == b.x && a.y == b.y && a.z == b.z);
        }
        const Vec3 direction = lightDirection(lightX, lightY, format, kSensorWidth, facts.effectiveFocalLength, focalX);
        const TraceSystem system(p, kNoCatalogue, std::string(), 0., { Natron::Optics::kWavelengthDNm });
        double x = 0.;
        double y = 0.;
        ASSERT_TRUE(chiefRayImage(system, direction, &x, &y));
        const double sensorHeight = kSensorWidth * 1280. / 1920.;
        const double pixelX = (x / (kSensorWidth / 2.) + 1.) / 2. * 1920.;
        const double pixelY = (y / (sensorHeight / 2.) + 1.) / 2. * 1280.;
        EXPECT_NEAR(pixelX, lightX, 1.);
        EXPECT_NEAR(pixelY, lightY, 1.);
    }
}

TEST(LensFlareGhosts, WellSampledLensesKeepTheWholeSurfaceGrid)
{
    for (const char* id : { "dgauss50", "planar50" }) {
        const Prescription p = lens(id);
        const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
        const PreprocessSettings settings;
        const std::vector<Natron::Optics::GhostPath> paths = Natron::Optics::enumerateGhosts(p);
        ASSERT_FALSE(paths.empty()) << id;
        for (const Vec3& direction : { Vec3 { 0., 0., 1. }, offAxis(50.), previewLight(p) }) {
            for (size_t i = 0; i < paths.size(); ++i) {
                const GhostGrid whole = initialGrid(p, paths[i], (int)i, direction);
                GhostStats stats;
                const GhostGrid grid = initialGrid(system, paths[i], (int)i, direction, 0, settings.fStop, &stats);
                EXPECT_TRUE(sameGrid(grid, whole)) << id << " ghost " << i;
                const GhostStats expected = measureGhost(system, whole, direction, 0, settings.fStop);
                EXPECT_EQ(stats.hasTriangles, expected.hasTriangles) << id << " ghost " << i;
                EXPECT_EQ(stats.meanIntensity, expected.meanIntensity) << id << " ghost " << i;
            }
        }
    }
}

TEST(LensFlareGhosts, LightOutsideTheFieldOfViewHasNoGhosts)
{
    const FilmFormat format { 0., 0., 1920., 1280. };
    // The Sigma's circular fisheye sees past 90 degrees off axis and its ghosts reach about 108, so
    // 110 degrees is just outside the field of a lens whose beams the whole-surface grid misses.
    const double angle = 110. * std::numbers::pi / 180.;
    const struct {
        Prescription lens;
        Vec3 direction;
    } cases[] = {
        { lens("dgauss50"), lightDirection(20. * 1920., 640., format, 36., 50.) },
        { databaseLens(kSigma8mm), Vec3 { std::sin(angle), 0., std::cos(angle) } },
    };
    for (const auto& c : cases) {
        const TraceSystem system(c.lens, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
        PreprocessSettings settings;
        settings.cullPercentage = 0.;
        EXPECT_TRUE(preprocess(system, c.direction, settings).empty()) << c.lens.name;
        const std::vector<Natron::Optics::GhostPath> paths = Natron::Optics::enumerateGhosts(c.lens);
        for (size_t i = 0; i < paths.size(); ++i) {
            const GhostGrid grid = initialGrid(system, paths[i], (int)i, c.direction, 0, settings.fStop);
            EXPECT_TRUE(sameGrid(grid, initialGrid(c.lens, paths[i], (int)i, c.direction))) << c.lens.name << " ghost " << i;
        }
    }
}

TEST(LensFlareGhosts, IsolateKeepsOneGhost)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    PreprocessSettings settings;
    settings.cullPercentage = 0.;
    const std::vector<GhostGrid> all = preprocess(system, offAxis(50.), settings);
    ASSERT_FALSE(all.empty());
    settings.isolateGhost = all.back().ghostIndex;
    settings.cullPercentage = 1.;
    const std::vector<GhostGrid> one = preprocess(system, offAxis(50.), settings);
    ASSERT_EQ(one.size(), 1u);
    EXPECT_EQ(one[0].ghostIndex, settings.isolateGhost);
    EXPECT_EQ(one[0].divisions, settings.minDivisions);
}

TEST(LensFlareGhosts, AbortReturnsNoGhosts)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    std::vector<GhostGrid> grids(3);
    EXPECT_FALSE(preprocessGhosts(system, 0, offAxis(50.), PreprocessSettings(), 4, [] { return true; }, &grids));
    EXPECT_TRUE(grids.empty());
}

namespace {

GhostGrid
testGrid(int divisions)
{
    GhostGrid grid;
    grid.divisions = divisions;
    grid.radius = 1.;
    grid.ghostIndex = 7;

    return grid;
}

// The grid's own vertices scaled, as a trace of a perfect image.
std::vector<TraceResult>
scaledTrace(const GhostGrid& grid, double scale)
{
    const std::vector<Vec2> local = DiscMesh::vertices(grid.radius, grid.divisions);
    std::vector<TraceResult> rays(local.size());
    for (size_t i = 0; i < local.size(); ++i) {
        rays[i].valid = true;
        rays[i].ray.position = Vec3 { local[i].x * scale, local[i].y * scale, 0. };
        rays[i].rrel = 0.5;
    }

    return rays;
}

TriangleSettings
settingsWith(double minArea, double minSliver)
{
    TriangleSettings s;
    s.minArea = minArea;
    s.minSliver = minSliver;

    return s;
}

} // namespace

TEST(LensFlareGhosts, UndistortedTrianglesHaveIntensityAboutOne)
{
    const GhostGrid grid = testGrid(4);
    const GhostMesh mesh = buildGhostMesh(grid, { scaledTrace(grid, 1.) }, settingsWith(0.01, 0.5));
    EXPECT_EQ(mesh.ghostIndex, 7);
    EXPECT_EQ((std::int64_t)mesh.indices.size(), 3 * DiscMesh::triangleCount(4));
    ASSERT_EQ(mesh.wavelengths.size(), 1u);
    ASSERT_EQ((int)mesh.wavelengths[0].intensity.size(), DiscMesh::vertexCount(4));
    for (float i : mesh.wavelengths[0].intensity) {
        EXPECT_GT(i, 0.8f);
        EXPECT_LT(i, 1.3f);
    }

    const double original = DiscMesh::triangleArea(1., 4);
    const std::vector<Vec2> v = DiscMesh::vertices(1., 4);
    const std::vector<std::array<int, 3>> triangles = DiscMesh::triangles(4);
    const std::array<int, 3>& t = triangles[0];
    const double base = triangleIntensity(v[t[0]], v[t[1]], v[t[2]], original, settingsWith(1e-6, 0.));
    const Vec2 a { 2. * v[t[0]].x, 2. * v[t[0]].y };
    const Vec2 b { 2. * v[t[1]].x, 2. * v[t[1]].y };
    const Vec2 c { 2. * v[t[2]].x, 2. * v[t[2]].y };
    EXPECT_NEAR(triangleIntensity(a, b, c, original, settingsWith(1e-6, 0.)), base / 4., 1e-9);
}

TEST(LensFlareGhosts, CollapsingTriangleIsFlooredByMinArea)
{
    const Vec2 a { 0., 0. };
    const Vec2 b { 1., 0. };
    const Vec2 flat { 0.5, 0. };
    EXPECT_NEAR(triangleIntensity(a, b, flat, 2., settingsWith(0.01, 0.)), 100., 1e-9);
    EXPECT_NEAR(triangleIntensity(a, b, flat, 2., settingsWith(0.5, 0.)), 2., 1e-9);
    EXPECT_EQ(triangleIntensity(a, b, flat, 0., settingsWith(0.01, 0.)), 0.);
}

TEST(LensFlareGhosts, MinSliverOneRemovesSlivers)
{
    const Vec2 a { 0., 0. };
    const Vec2 b { 1., 0. };
    const Vec2 sliver { 0.5, 0.02 };
    const Vec2 equilateral { 0.5, std::sqrt(3.) / 2. };
    EXPECT_GT(triangleIntensity(a, b, sliver, 0.01, settingsWith(0.01, 0.)), 0.);
    EXPECT_EQ(triangleIntensity(a, b, sliver, 0.01, settingsWith(0.01, 1.)), 0.);
    EXPECT_NEAR(triangleIntensity(a, b, equilateral, 0.433, settingsWith(0.01, 1.)), 0.433 / (std::sqrt(3.) / 4.), 1e-9);
}

TEST(LensFlareGhosts, FullyVignettedGhostHasNoTriangles)
{
    const GhostGrid grid = testGrid(3);
    std::vector<TraceResult> rays = scaledTrace(grid, 1.);
    for (TraceResult& r : rays) {
        r.rrel = 2.;
    }
    const GhostMesh mesh = buildGhostMesh(grid, { rays, rays }, TriangleSettings());
    EXPECT_TRUE(mesh.indices.empty());
    EXPECT_TRUE(mesh.wavelengths.empty());
}

TEST(LensFlareGhosts, TriangleSurvivesWhileAnyWavelengthIsInsideTheHousing)
{
    const GhostGrid grid = testGrid(3);
    std::vector<TraceResult> inside = scaledTrace(grid, 1.);
    std::vector<TraceResult> outside = inside;
    for (TraceResult& r : outside) {
        r.rrel = 2.;
    }
    const GhostMesh mesh = buildGhostMesh(grid, { outside, inside }, TriangleSettings());
    EXPECT_EQ((std::int64_t)mesh.indices.size(), 3 * DiscMesh::triangleCount(3));
    EXPECT_EQ(mesh.wavelengths.size(), 2u);
}

TEST(LensFlareGhosts, InvalidRaysDropTheirTrianglesAndVertexIntensityAveragesTheRest)
{
    const GhostGrid grid = testGrid(3);
    std::vector<TraceResult> rays = scaledTrace(grid, 1.);
    const int broken = DiscMesh::vertexIndex(0, 0);
    rays[broken].valid = false;
    const GhostMesh mesh = buildGhostMesh(grid, { rays }, settingsWith(0.01, 0.));
    const std::vector<std::array<int, 6>> neighbours = DiscMesh::neighbours(3);
    const int dropped = (int)std::count_if(neighbours[broken].begin(), neighbours[broken].end(), [](int f) { return f >= 0; });
    ASSERT_GT(dropped, 0);
    EXPECT_EQ((std::int64_t)mesh.indices.size(), 3 * (DiscMesh::triangleCount(3) - dropped));
    for (size_t i = 0; i < mesh.indices.size(); ++i) {
        EXPECT_NE(mesh.indices[i], broken);
    }

    const std::vector<Vec2> v = DiscMesh::vertices(1., 3);
    const std::vector<std::array<int, 3>> triangles = DiscMesh::triangles(3);
    const double original = DiscMesh::triangleArea(1., 3);
    double sum = 0.;
    int n = 0;
    for (int face : neighbours[0]) {
        const std::array<int, 3>& t = triangles[face];
        if (t[0] == broken || t[1] == broken || t[2] == broken) {
            continue;
        }
        sum += triangleIntensity(v[t[0]], v[t[1]], v[t[2]], original, settingsWith(0.01, 0.));
        ++n;
    }
    ASSERT_GT(n, 0);
    EXPECT_NEAR(mesh.wavelengths[0].intensity[0], sum / n, 1e-5);
}

TEST(LensFlareGhosts, MeshCarriesPositionsReflectanceAndStop)
{
    const GhostGrid grid = testGrid(2);
    std::vector<TraceResult> rays = scaledTrace(grid, 3.);
    for (size_t i = 0; i < rays.size(); ++i) {
        rays[i].reflectance = 0.25;
        rays[i].stopX = 0.1 * (double)i;
        rays[i].stopY = -0.5;
    }
    const GhostMesh mesh = buildGhostMesh(grid, { rays }, settingsWith(0.01, 0.));
    ASSERT_EQ(mesh.wavelengths.size(), 1u);
    const GhostWavelengthMesh& w = mesh.wavelengths[0];
    const std::vector<Vec2> v = DiscMesh::vertices(1., 2);
    for (size_t i = 0; i < v.size(); ++i) {
        EXPECT_NEAR(w.position[i].x, 3. * v[i].x, 1e-12);
        EXPECT_NEAR(w.position[i].y, 3. * v[i].y, 1e-12);
        EXPECT_FLOAT_EQ(w.reflectance[i], 0.25f);
        EXPECT_NEAR(w.stop[i].x, 0.1 * (double)i, 1e-6);
        EXPECT_FLOAT_EQ(w.stop[i].y, -0.5f);
    }
}

TEST(LensFlareGhosts, TraceGhostMeshesTracesEveryWavelength)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., Natron::Optics::sampleWavelengths(3));
    const Vec3 direction = offAxis(50.);
    PreprocessSettings preprocessSettings;
    preprocessSettings.cullPercentage = 0.;
    const std::vector<GhostGrid> grids = preprocess(system, direction, preprocessSettings);
    ASSERT_FALSE(grids.empty());

    std::vector<GhostMesh> meshes;
    ASSERT_TRUE(traceGhostMeshes(system, grids, direction, TriangleSettings(), 4, std::function<bool()>(), &meshes));
    ASSERT_EQ(meshes.size(), grids.size());
    int lit = 0;
    for (size_t i = 0; i < grids.size(); ++i) {
        EXPECT_EQ(meshes[i].ghostIndex, grids[i].ghostIndex);
        if (!meshes[i].indices.empty()) {
            ++lit;
            EXPECT_EQ(meshes[i].wavelengths.size(), 3u);
        }
    }
    EXPECT_GT(lit, 0);

    EXPECT_FALSE(traceGhostMeshes(system, grids, direction, TriangleSettings(), 4, [] { return true; }, &meshes));
    EXPECT_TRUE(meshes.empty());
}

namespace {

std::vector<GhostMesh>
litMeshes(const Prescription& p,
          const Vec3& direction)
{
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    PreprocessSettings settings;
    settings.cullPercentage = 0.;
    const std::vector<GhostGrid> grids = preprocess(system, direction, settings);
    std::vector<GhostMesh> meshes;
    EXPECT_TRUE(traceGhostMeshes(system, grids, direction, TriangleSettings(), 4, std::function<bool()>(), &meshes));
    EXPECT_EQ(meshes.size(), grids.size());
    std::vector<GhostMesh> lit;
    for (size_t i = 0; i < meshes.size() && i < grids.size(); ++i) {
        EXPECT_EQ(meshes[i].sourceJacobian, grids[i].sourceJacobian);
        if (!meshes[i].indices.empty()) {
            lit.push_back(meshes[i]);
        }
    }

    return lit;
}

} // namespace

TEST(LensFlareGhosts, OnAxisSourceJacobianIsAnIsotropicScale)
{
    // A rotationally symmetric lens moves an on-axis light's ghosts alike along x and y, and never
    // across.
    const std::vector<GhostMesh> meshes = litMeshes(lens("dgauss50"), Vec3 { 0., 0., 1. });
    ASSERT_FALSE(meshes.empty());
    for (const GhostMesh& mesh : meshes) {
        SCOPED_TRACE("ghost " + std::to_string(mesh.ghostIndex));
        const std::array<double, 4>& j = mesh.sourceJacobian;
        const double scale = std::max(std::fabs(j[0]), std::fabs(j[3]));
        EXPECT_GT(scale, 0.);
        EXPECT_NEAR(j[0], j[3], 0.02 * scale);
        EXPECT_NEAR(j[1], 0., 1e-3 * scale);
        EXPECT_NEAR(j[2], 0., 1e-3 * scale);
        EXPECT_GT(mesh.triangleArea, 0.);
        ASSERT_EQ(mesh.orientations.size(), mesh.wavelengths[0].position.size());
        bool oriented = false;
        for (std::uint32_t bits : mesh.orientations) {
            oriented = oriented || bits != 0u;
            EXPECT_NE(bits & 3u, 3u);
        }
        EXPECT_TRUE(oriented);
    }
}

TEST(LensFlareGhosts, AnamorphicSourceJacobianIsStretched)
{
    const Prescription p = databaseLens("Panavision/c50-50mm-t2.3");
    const std::vector<GhostMesh> meshes = litMeshes(p, diagonalLight(p));
    ASSERT_FALSE(meshes.empty());
    double stretch = 0.;
    for (const GhostMesh& mesh : meshes) {
        const std::array<double, 4>& j = mesh.sourceJacobian;
        for (double x : j) {
            EXPECT_TRUE(std::isfinite(x));
        }
        const double a = std::fabs(j[0]);
        const double b = std::fabs(j[3]);
        if (a > 0. && b > 0.) {
            stretch = std::max(stretch, std::max(a / b, b / a));
        }
    }
    EXPECT_GT(stretch, 4.);
}

TEST(LensFlareGhosts, UnmeasuredSourceJacobianKeepsTheGrids)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
    PreprocessSettings settings;
    settings.cullPercentage = 0.;
    const std::vector<GhostGrid> measured = preprocess(system, offAxis(50.), settings);
    settings.measureSourceJacobian = false;
    const std::vector<GhostGrid> unmeasured = preprocess(system, offAxis(50.), settings);
    ASSERT_FALSE(measured.empty());
    ASSERT_EQ(unmeasured.size(), measured.size());
    bool anyMeasured = false;
    for (size_t i = 0; i < measured.size(); ++i) {
        SCOPED_TRACE("ghost " + std::to_string(measured[i].ghostIndex));
        EXPECT_EQ(unmeasured[i].ghostIndex, measured[i].ghostIndex);
        EXPECT_EQ(unmeasured[i].divisions, measured[i].divisions);
        EXPECT_EQ(unmeasured[i].radius, measured[i].radius);
        EXPECT_EQ(unmeasured[i].centre.x, measured[i].centre.x);
        EXPECT_EQ(unmeasured[i].centre.y, measured[i].centre.y);
        EXPECT_EQ(unmeasured[i].axis.x, measured[i].axis.x);
        EXPECT_EQ(unmeasured[i].axis.y, measured[i].axis.y);
        EXPECT_EQ(unmeasured[i].meanIntensity, measured[i].meanIntensity);
        EXPECT_EQ(unmeasured[i].areaVariation, measured[i].areaVariation);
        const std::array<double, 4> zero { 0., 0., 0., 0. };
        EXPECT_EQ(unmeasured[i].sourceJacobian, zero);
        anyMeasured = anyMeasured || measured[i].sourceJacobian != zero;
    }
    EXPECT_TRUE(anyMeasured);
}

namespace {

namespace GhostImage = Natron::LensFlareGhostImage;

GhostImage::Settings
ghostImageSettings(int resolution, double distance)
{
    GhostImage::Settings s;
    s.resolution = resolution;
    s.distance = distance;
    s.vignette = 0.;

    return s;
}

std::vector<float>
apertureMask(const GhostImage::Settings& s)
{
    std::vector<float> mask((size_t)s.resolution * s.resolution);
    Natron::Optics::ApertureFrame frame;
    frame.width = s.resolution;
    frame.height = s.resolution;
    EXPECT_TRUE(Natron::Optics::rasteriseAperture(s.aperture, frame, s.image, mask.data(), 2, std::function<bool()>()));

    return mask;
}

// The share of the image's energy where the aperture is closed.
double
energyOutside(const std::vector<float>& image, const std::vector<float>& mask)
{
    double outside = 0., total = 0.;
    for (size_t i = 0; i < image.size(); ++i) {
        total += image[i];
        if (mask[i] < 1e-3f) {
            outside += image[i];
        }
    }

    return total > 0. ? outside / total : 0.;
}

} // namespace

TEST(LensFlareGhostImage, ZeroDistanceReturnsTheAperture)
{
    const GhostImage::Settings s = ghostImageSettings(128, 0.);
    const std::vector<float> mask = apertureMask(s);
    std::vector<float> image;
    ASSERT_TRUE(GhostImage::renderGhostImage(s, 2, std::function<bool()>(), &image));
    ASSERT_EQ(image.size(), mask.size());

    float maximum = 0.f;
    for (const float v : mask) {
        maximum = std::max(maximum, v * v);
    }
    ASSERT_GT(maximum, 0.f);
    float worst = 0.f;
    for (size_t i = 0; i < mask.size(); ++i) {
        worst = std::max(worst, std::fabs(image[i] - mask[i] * mask[i] / maximum));
    }
    EXPECT_LT(worst, 1e-4f);
}

TEST(LensFlareGhostImage, DistanceAddsRingingOutsideTheAperture)
{
    const GhostImage::Settings near = ghostImageSettings(256, 0.);
    const std::vector<float> mask = apertureMask(near);
    std::vector<float> flat, far;
    ASSERT_TRUE(GhostImage::renderGhostImage(near, 2, std::function<bool()>(), &flat));
    ASSERT_TRUE(GhostImage::renderGhostImage(ghostImageSettings(256, 2.), 2, std::function<bool()>(), &far));

    const double before = energyOutside(flat, mask);
    const double after = energyOutside(far, mask);
    EXPECT_LT(before, 1e-4);
    EXPECT_GT(after, before + 1e-3);
    float maximum = 0.f;
    for (const float v : far) {
        maximum = std::max(maximum, v);
    }
    EXPECT_FLOAT_EQ(maximum, 1.f);
}

TEST(LensFlareGhostImage, VignetteFadesTheEdge)
{
    GhostImage::Settings s = ghostImageSettings(64, 0.);
    s.aperture.sizeX = 1.;
    s.aperture.sizeY = 1.;
    s.aperture.blades = 64;
    std::vector<float> plain, faded;
    ASSERT_TRUE(GhostImage::renderGhostImage(s, 2, std::function<bool()>(), &plain));
    s.vignette = 0.5;
    ASSERT_TRUE(GhostImage::renderGhostImage(s, 2, std::function<bool()>(), &faded));
    EXPECT_FLOAT_EQ(faded[32 * 64 + 32], plain[32 * 64 + 32]);
    EXPECT_FLOAT_EQ(faded[32 * 64], 0.f);
    EXPECT_FLOAT_EQ(faded[1], 0.f);
}

TEST(LensFlareGhostImage, IdenticalSettingsHitTheCache)
{
    GhostImage::Cache cache(2);
    const GhostImage::Settings s = ghostImageSettings(64, 1.);
    const auto first = cache.get(s, 2, std::function<bool()>());
    ASSERT_TRUE(first != nullptr);
    EXPECT_EQ(cache.misses(), 1u);
    EXPECT_EQ(cache.hits(), 0u);

    const auto second = cache.get(s, 2, std::function<bool()>());
    EXPECT_TRUE(second == first);
    EXPECT_EQ(cache.misses(), 1u);
    EXPECT_EQ(cache.hits(), 1u);

    GhostImage::Settings other = s;
    other.distance = 1.5;
    EXPECT_TRUE(cache.get(other, 2, std::function<bool()>()) != second);
    EXPECT_EQ(cache.misses(), 2u);
    other = s;
    other.aperture.blades = 5;
    ASSERT_TRUE(cache.get(other, 2, std::function<bool()>()) != nullptr);
    EXPECT_EQ(cache.misses(), 3u);
    EXPECT_EQ(cache.size(), 2u);

    // The least recently used entry, the first, was dropped.
    ASSERT_TRUE(cache.get(s, 2, std::function<bool()>()) != nullptr);
    EXPECT_EQ(cache.misses(), 4u);
}

TEST(LensFlareGhostImage, ImageLayerContentIsPartOfTheKey)
{
    GhostImage::Cache cache(4);
    std::vector<float> pixels(16, 1.f);
    GhostImage::Settings s = ghostImageSettings(64, 0.);
    s.aperture.imageStrength = 1.;
    s.image.pixels = pixels.data();
    s.image.width = 4;
    s.image.height = 4;
    ASSERT_TRUE(cache.get(s, 2, std::function<bool()>()) != nullptr);
    ASSERT_TRUE(cache.get(s, 2, std::function<bool()>()) != nullptr);
    EXPECT_EQ(cache.hits(), 1u);

    pixels[5] = 0.f;
    ASSERT_TRUE(cache.get(s, 2, std::function<bool()>()) != nullptr);
    EXPECT_EQ(cache.misses(), 2u);
}

TEST(LensFlareGhostImage, AbortedRendersAreNotCached)
{
    GhostImage::Cache cache(2);
    EXPECT_TRUE(cache.get(ghostImageSettings(64, 1.), 2, [] { return true; }) == nullptr);
    EXPECT_EQ(cache.size(), 0u);
}

TEST(LensFlareGhostImage, TheImageKeyLoadsTheLayerOnlyOnAMiss)
{
    GhostImage::Cache cache(4);
    std::vector<float> pixels(16, 1.f);
    GhostImage::Settings s = ghostImageSettings(64, 0.);
    s.aperture.imageStrength = 1.;
    s.imageKey = 7;
    int loads = 0;
    const GhostImage::ImageLoader load = [&](Natron::Optics::ApertureImage* image) {
        ++loads;
        image->pixels = pixels.data();
        image->width = 4;
        image->height = 4;

        return true;
    };
    ASSERT_TRUE(cache.get(s, 2, std::function<bool()>(), load) != nullptr);
    ASSERT_TRUE(cache.get(s, 2, std::function<bool()>(), load) != nullptr);
    EXPECT_EQ(loads, 1);
    EXPECT_EQ(cache.hits(), 1u);

    s.imageKey = 9;
    ASSERT_TRUE(cache.get(s, 2, std::function<bool()>(), load) != nullptr);
    EXPECT_EQ(loads, 2);
    EXPECT_EQ(cache.misses(), 2u);
}

TEST(LensFlareGhostImage, ConcurrentCallersRenderAnImageOnce)
{
    GhostImage::Cache cache(4);
    const GhostImage::Settings s = ghostImageSettings(256, 1.);
    std::vector<std::shared_ptr<const std::vector<float>>> results(4);
    std::vector<std::thread> threads;
    for (std::size_t i = 0; i < results.size(); ++i) {
        threads.emplace_back([&, i]() { results[i] = cache.get(s, 1, std::function<bool()>()); });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    EXPECT_EQ(cache.misses(), 1u);
    for (const auto& r : results) {
        ASSERT_TRUE(r != nullptr);
        EXPECT_TRUE(r == results[0]);
    }
}

TEST(LensFlareGhostImage, AWaitingCallerHonoursItsOwnAbort)
{
    GhostImage::Cache cache(4);
    const GhostImage::Settings s = ghostImageSettings(64, 1.);
    std::atomic<bool> loading(false);
    std::atomic<bool> release(false);
    const GhostImage::ImageLoader slowLoad = [&](Natron::Optics::ApertureImage*) {
        loading = true;
        while (!release) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        return true;
    };
    std::shared_ptr<const std::vector<float>> first;
    std::thread renderer([&]() { first = cache.get(s, 1, std::function<bool()>(), slowLoad); });
    while (!loading) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(cache.get(s, 1, [] { return true; }) == nullptr);
    release = true;
    renderer.join();
    ASSERT_TRUE(first != nullptr);
    EXPECT_TRUE(cache.get(s, 1, std::function<bool()>()) == first);
}

TEST(LensFlareGhostImage, StopScaleIsTheFStop)
{
    EXPECT_DOUBLE_EQ(GhostImage::stopScale(2.8), 2.8);
    EXPECT_DOUBLE_EQ(GhostImage::stopScale(0.), 1.);
    Natron::LensFlareRaster::RasterSettings settings;
    GhostImage::applyStopScale(settings, 4.);
    EXPECT_DOUBLE_EQ(settings.stopScale, 4.);
}

namespace {

const int kDiagramWidth = 512;
const int kDiagramHeight = 256;

std::vector<float>
drawDiagram(const TraceSystem& system,
            int ghost,
            const Natron::LensFlareRaster::PixelWindow& window)
{
    Natron::LensFlareDiagram::Settings settings;
    settings.width = kDiagramWidth;
    settings.height = kDiagramHeight;
    settings.ghost = ghost;
    std::vector<float> rgb((std::size_t)window.width() * window.height() * 3, -1.f);
    EXPECT_TRUE(Natron::LensFlareDiagram::drawDiagram(system, settings, window, 1., 4, std::function<bool()>(), rgb.data()));

    return rgb;
}

Natron::LensFlareRaster::PixelWindow
wholeDiagram()
{
    Natron::LensFlareRaster::PixelWindow window;
    window.x2 = kDiagramWidth;
    window.y2 = kDiagramHeight;

    return window;
}

} // namespace

TEST(LensFlareDiagram, DoubleGaussStopIsDarkInItsOpening)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., Natron::Optics::sampleWavelengths(3));
    const int stop = p.stopIndex();
    ASSERT_GE(stop, 0);
    const std::vector<Natron::Optics::SurfaceLayout> layout = p.layout();
    const double stopZ = layout[stop].vertexZ;
    const double semiDiameter = p.surfaces[stop].semiDiameter;
    const double scale = Natron::LensFlareDiagram::pixelsPerMm(system, kDiagramWidth);
    const int column = (int)std::floor(Natron::LensFlareDiagram::columnOfZ(system, kDiagramWidth, stopZ));
    ASSERT_GT(column, 0);
    ASSERT_LT(column, kDiagramWidth);

    // A ghost index past the last ghost draws the lens alone, so no ray crosses the opening.
    const std::vector<float> rgb = drawDiagram(system, INT_MAX, wholeDiagram());
    ASSERT_EQ((std::size_t)kDiagramWidth * kDiagramHeight * 3, rgb.size());
    int checked = 0;
    for (int y = 0; y < kDiagramHeight; ++y) {
        const double mm = (y + 0.5 - 0.5 * kDiagramHeight) / scale;
        if (std::abs(mm) >= semiDiameter - 1. / scale) {
            continue;
        }
        ++checked;
        for (int c = 0; c < 3; ++c) {
            ASSERT_EQ(0.f, rgb[((std::size_t)y * kDiagramWidth + column) * 3 + c]) << "row " << y << " channel " << c;
        }
    }
    EXPECT_GT(checked, 100);

    const int blade = (int)std::ceil(0.5 * kDiagramHeight + (semiDiameter + 1.) * scale);
    ASSERT_LT(blade, kDiagramHeight);
    EXPECT_GT(rgb[((std::size_t)blade * kDiagramWidth + column) * 3 + 1], 0.f) << "the stop's blade is drawn beyond its opening";

    const int glass = (int)Natron::LensFlareDiagram::columnOfZ(system, kDiagramWidth, 0.5 * (layout[0].vertexZ + layout[1].vertexZ));
    ASSERT_TRUE(p.surfaces[0].isGlass());
    EXPECT_GT(rgb[((std::size_t)(kDiagramHeight / 2) * kDiagramWidth + glass) * 3 + 2], 0.f) << "the first element's glass is drawn on the axis";
}

TEST(LensFlareDiagram, ChangingTheGhostChangesTheRays)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., Natron::Optics::sampleWavelengths(3));
    ASSERT_GT(Natron::Optics::enumerateGhosts(p).size(), 3u);

    Natron::LensFlareDiagram::Settings settings;
    settings.width = kDiagramWidth;
    settings.height = kDiagramHeight;
    settings.ghost = 0;
    EXPECT_FALSE(Natron::LensFlareDiagram::raySegments(system, settings).empty());

    const std::vector<float> lensOnly = drawDiagram(system, INT_MAX, wholeDiagram());
    const std::vector<float> first = drawDiagram(system, 0, wholeDiagram());
    const std::vector<float> fourth = drawDiagram(system, 3, wholeDiagram());
    ASSERT_EQ(first.size(), fourth.size());
    int changed = 0;
    int rays = 0;
    for (std::size_t i = 0; i < first.size(); ++i) {
        changed += (first[i] != fourth[i]) ? 1 : 0;
        rays += (first[i] != lensOnly[i]) ? 1 : 0;
    }
    EXPECT_GT(changed, 1000);
    EXPECT_GT(rays, 1000);
}

TEST(LensFlareDiagram, ToroidalProfileMatchesTheTracedSurface)
{
    const struct {
        int surface;
        double rotationRadius;
    } toroids[] = { { 0, 35. }, { 1, 0. } };
    for (const auto& toroid : toroids) {
        SCOPED_TRACE(toroid.surface);
        Prescription p = lens("dgauss50");
        Natron::Optics::Surface& s = p.surfaces[toroid.surface];
        s.type = Natron::Optics::SurfaceType::Toroidal;
        s.rotationRadius = toroid.rotationRadius;
        s.coefficients = { 2e-6 };
        const TraceSystem system(p, kNoCatalogue, std::string(), 0., { kPreprocessWavelengthNm });
        const double vertexZ = p.layout()[toroid.surface].vertexZ;
        for (const double y : { 0., 3., 6., 9., 12. }) {
            SCOPED_TRACE(y);
            const Natron::Optics::Ray ray { Vec3 { 0., y, vertexZ - 5. }, Vec3 { 0., 0., 1. } };
            Natron::Optics::SurfaceHit hit;
            ASSERT_TRUE(system.intersect(toroid.surface, ray, &hit));
            EXPECT_NEAR(hit.position.z - vertexZ, Natron::LensFlareDiagram::sag(s, y), 1e-9);
        }
        // The coefficient bends the profile away from the bare conic, so the check sees the term.
        Natron::Optics::Surface conic = s;
        conic.coefficients.clear();
        EXPECT_GT(std::fabs(Natron::LensFlareDiagram::sag(s, 12.) - Natron::LensFlareDiagram::sag(conic, 12.)), 1e-4);
    }
}

TEST(LensFlareDiagram, DrawingIsDeterministicAndTilesMatch)
{
    const Prescription p = lens("dgauss50");
    const TraceSystem system(p, kNoCatalogue, std::string(), 0., Natron::Optics::sampleWavelengths(3));

    const std::vector<float> once = drawDiagram(system, 3, wholeDiagram());
    const std::vector<float> twice = drawDiagram(system, 3, wholeDiagram());
    ASSERT_EQ(once.size(), twice.size());
    for (std::size_t i = 0; i < once.size(); ++i) {
        ASSERT_EQ(once[i], twice[i]) << "value " << i;
        ASSERT_GE(once[i], 0.f) << "value " << i << " was not written";
    }

    Natron::LensFlareRaster::PixelWindow tile;
    tile.x1 = 100;
    tile.y1 = 50;
    tile.x2 = 300;
    tile.y2 = 200;
    const std::vector<float> part = drawDiagram(system, 3, tile);
    for (int y = tile.y1; y < tile.y2; ++y) {
        for (int x = tile.x1; x < tile.x2; ++x) {
            for (int c = 0; c < 3; ++c) {
                ASSERT_EQ(once[((std::size_t)y * kDiagramWidth + x) * 3 + c], part[((std::size_t)(y - tile.y1) * tile.width() + (x - tile.x1)) * 3 + c]) << "pixel (" << x << ", " << y << ") channel " << c;
            }
        }
    }
}
