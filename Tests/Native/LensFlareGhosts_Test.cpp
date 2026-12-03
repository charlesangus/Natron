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
#include <functional>
#include <numbers>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Generator/LensFlareGhosts.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Prescription.h"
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

TEST(LensFlareGhosts, DiscMeshOuterRingSpansTheRadius)
{
    const std::vector<Vec2> vertices = DiscMesh::vertices(3., 4);
    EXPECT_EQ(vertices[0].x, 0.);
    EXPECT_EQ(vertices[0].y, 0.);
    for (int i = DiscMesh::vertexCount(3); i < DiscMesh::vertexCount(4); ++i) {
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
