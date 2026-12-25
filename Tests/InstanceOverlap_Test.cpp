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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/InstanceOverlap.h"

NATRON_NAMESPACE_USING

namespace {

typedef InstanceOverlap::Vec3 Vec3;
typedef InstanceOverlap::Mat3 Mat3;
typedef InstanceOverlap::Instance Instance;
typedef InstanceOverlap::Prototype Prototype;

class Random {
public:
    explicit Random(std::uint32_t seed)
        : _state(seed)
    {
    }

    double next()
    {
        _state = _state * 6364136223846793005ull + 1442695040888963407ull;

        return double(_state >> 11) * (1. / 9007199254740992.);
    }

    double range(double lo,
                 double hi)
    {
        return lo + (hi - lo) * next();
    }

    std::array<double, 4> orientation()
    {
        std::array<double, 4> q;
        double l = 0.;
        do {
            q = { range(-1., 1.), range(-1., 1.), range(-1., 1.), range(-1., 1.) };
            l = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
        } while (l < 1e-3 || l > 1.);

        return q;
    }

private:
    std::uint64_t _state;
};

Prototype
unitBox()
{
    Prototype p;
    p.boundsMin = { -0.5, -0.5, -0.5 };
    p.boundsMax = { 0.5, 0.5, 0.5 };

    return p;
}

// Points whose farthest one from the bounds centre is 0.5 away, so the bounding sphere is 0.5.
Prototype
unitBall()
{
    return Prototype::fromPoints({ { 0.5, 0., 0. }, { -0.5, 0., 0. }, { 0., 0.5, 0. }, { 0., -0.5, 0. }, { 0., 0., 0.5 }, { 0., 0., -0.5 } });
}

Instance
at(double x,
   double y,
   double z)
{
    Instance in;
    in.position = { x, y, z };

    return in;
}

Mat3
inverse(const Mat3& m)
{
    const double c00 = m[4] * m[8] - m[5] * m[7];
    const double c01 = m[5] * m[6] - m[3] * m[8];
    const double c02 = m[3] * m[7] - m[4] * m[6];
    const double det = m[0] * c00 + m[1] * c01 + m[2] * c02;
    const double s = 1. / det;

    return { c00 * s, (m[2] * m[7] - m[1] * m[8]) * s, (m[1] * m[5] - m[2] * m[4]) * s,
             c01 * s, (m[0] * m[8] - m[2] * m[6]) * s, (m[2] * m[3] - m[0] * m[5]) * s,
             c02 * s, (m[1] * m[6] - m[0] * m[7]) * s, (m[0] * m[4] - m[1] * m[3]) * s };
}

Vec3
transformed(const Mat3& m,
            const Vec3& v)
{
    return { m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
             m[6] * v[0] + m[7] * v[1] + m[8] * v[2] };
}

double
distance(const Vec3& a,
         const Vec3& b)
{
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

// Whether a lattice of points filling box a has one inside box b; both use the unit box prototype.
bool
latticeHit(const Instance& a,
           const Instance& b,
           int steps)
{
    const Mat3 toB = inverse(b.linear);

    for (int x = 0; x < steps; ++x) {
        for (int y = 0; y < steps; ++y) {
            for (int z = 0; z < steps; ++z) {
                const Vec3 local { (x + 0.5) / steps - 0.5, (y + 0.5) / steps - 0.5, (z + 0.5) / steps - 0.5 };
                const Vec3 offset = transformed(a.linear, local);
                const Vec3 world { a.position[0] + offset[0], a.position[1] + offset[1], a.position[2] + offset[2] };
                const Vec3 inB = transformed(toB, { world[0] - b.position[0], world[1] - b.position[1], world[2] - b.position[2] });
                if ((std::abs(inB[0]) < 0.5) && (std::abs(inB[1]) < 0.5) && (std::abs(inB[2]) < 0.5)) {
                    return true;
                }
            }
        }
    }

    return false;
}

// An upper bound on the distance from a unit-box instance's centre to its corners.
double
boxReach(const Instance& in)
{
    double r2 = 0.;
    for (double v : in.linear) {
        r2 += v * v;
    }

    return 0.5 * std::sqrt(3. * r2);
}

} // anonymous namespace

TEST(InstanceOverlap, UnitBoxesOverlapCloserThanTheirSize)
{
    const std::vector<Prototype> prototypes { unitBox() };
    const InstanceOverlap overlap(prototypes);

    EXPECT_TRUE(overlap.overlaps(at(0., 0., 0.), at(0.9, 0., 0.)));
    EXPECT_FALSE(overlap.overlaps(at(0., 0., 0.), at(1.1, 0., 0.)));
    EXPECT_TRUE(overlap.overlaps(at(0., 0., 0.), at(0., 0., -0.9)));
    EXPECT_FALSE(overlap.overlaps(at(0., 0., 0.), at(0., 1.1, 0.)));

    EXPECT_TRUE(overlap.overlaps(at(0., 0., 0.), at(1.1, 0., 0.), 0.2));
    EXPECT_FALSE(overlap.overlaps(at(0., 0., 0.), at(1.1, 0., 0.), 0.05));

    Vec3 normal;
    double depth = 0.;
    ASSERT_TRUE(overlap.contact(at(0., 0., 0.), at(0.9, 0.05, 0.), 0., normal, depth));
    EXPECT_NEAR(depth, 0.1, 1e-12);
    EXPECT_NEAR(normal[0], 1., 1e-12);

    const std::vector<Instance> close { at(0., 0., 0.), at(0.9, 0., 0.) };
    InstanceOverlap::Options options;
    const InstanceOverlap::Result kept = overlap.run(close, options);
    ASSERT_EQ(kept.removed.size(), 2u);
    EXPECT_EQ(kept.removed[0] + kept.removed[1], 1);

    const std::vector<Instance> apart { at(0., 0., 0.), at(1.1, 0., 0.) };
    const InstanceOverlap::Result both = overlap.run(apart, options);
    EXPECT_EQ(both.removed[0] + both.removed[1], 0);
}

TEST(InstanceOverlap, RotatedBoxesAgreeWithSampledReference)
{
    const std::vector<Prototype> prototypes { unitBox() };
    const InstanceOverlap overlap(prototypes);
    Random random(7);
    int overlapping = 0;
    int separate = 0;
    const int steps = 40;

    for (int trial = 0; trial < 300; ++trial) {
        const Instance a = Instance::fromOrientScale({ 0., 0., 0. }, random.orientation(),
                                                     { random.range(0.5, 1.5), random.range(0.5, 1.5), random.range(0.5, 1.5) }, 1., 0);
        const Instance b = Instance::fromOrientScale({ random.range(-1.4, 1.4), random.range(-1.4, 1.4), random.range(-1.4, 1.4) },
                                                     random.orientation(),
                                                     { random.range(0.5, 1.5), random.range(0.5, 1.5), random.range(0.5, 1.5) }, 1., 0);
        const bool sampled = latticeHit(a, b, steps) || latticeHit(b, a, steps);
        const bool tested = overlap.overlaps(a, b);
        Vec3 normal;
        double depth = 0.;
        const bool touching = overlap.contact(a, b, 0., normal, depth);

        EXPECT_EQ(tested, touching) << "trial " << trial;
        if (sampled) {
            EXPECT_TRUE(tested) << "trial " << trial;
        }
        if (tested && (depth > 0.2)) {
            EXPECT_TRUE(sampled) << "trial " << trial << " depth " << depth;
        }
        if (tested) {
            ++overlapping;
            Instance moved = b;
            for (int k = 0; k < 3; ++k) {
                moved.position[k] += normal[k] * (depth + 1e-9);
            }
            EXPECT_FALSE(overlap.overlaps(a, moved)) << "trial " << trial;
        } else {
            ++separate;
        }
    }
    EXPECT_GT(overlapping, 50);
    EXPECT_GT(separate, 50);
}

TEST(InstanceOverlap, RemoveLeavesNoOverlappingPair)
{
    const std::vector<Prototype> prototypes { unitBox() };
    const InstanceOverlap overlap(prototypes);
    Random random(11);
    std::vector<Instance> instances;
    for (int i = 0; i < 10000; ++i) {
        instances.push_back(Instance::fromOrientScale({ random.range(0., 25.), random.range(0., 25.), random.range(0., 25.) },
                                                      random.orientation(),
                                                      { random.range(0.5, 1.5), random.range(0.5, 1.5), random.range(0.5, 1.5) }, 1., 0));
    }
    InstanceOverlap::Options options;
    options.seed = 3;
    const InstanceOverlap::Result result = overlap.run(instances, options);
    ASSERT_EQ(result.removed.size(), instances.size());

    std::vector<std::size_t> kept;
    std::vector<std::size_t> removed;
    for (std::size_t i = 0; i < instances.size(); ++i) {
        (result.removed[i] ? removed : kept).push_back(i);
    }
    EXPECT_GT(removed.size(), 100u);
    EXPECT_GT(kept.size(), 1000u);

    int keptPairs = 0;
    for (std::size_t a = 0; a < kept.size(); ++a) {
        for (std::size_t b = a + 1; b < kept.size(); ++b) {
            const Instance& ia = instances[kept[a]];
            const Instance& ib = instances[kept[b]];
            if (distance(ia.position, ib.position) >= boxReach(ia) + boxReach(ib)) {
                continue;
            }
            if (overlap.overlaps(ia, ib)) {
                ++keptPairs;
            }
        }
    }
    EXPECT_EQ(keptPairs, 0);

    int unexplained = 0;
    for (std::size_t r : removed) {
        bool blocked = false;
        for (std::size_t k : kept) {
            if (distance(instances[r].position, instances[k].position) < boxReach(instances[r]) + boxReach(instances[k]) && overlap.overlaps(instances[r], instances[k])) {
                blocked = true;
                break;
            }
        }
        unexplained += blocked ? 0 : 1;
    }
    EXPECT_EQ(unexplained, 0);

    options.maxThreads = 1;
    const InstanceOverlap::Result serial = overlap.run(instances, options);
    EXPECT_EQ(serial.removed, result.removed);
}

TEST(InstanceOverlap, PriorityByPscale)
{
    const std::vector<Prototype> prototypes { unitBox() };
    const InstanceOverlap overlap(prototypes);
    const std::vector<double> pscale { 1., 4., 2., 3., 0.5 };
    std::vector<Instance> instances;
    for (std::size_t i = 0; i < pscale.size(); ++i) {
        instances.push_back(Instance::fromOrientScale({ 0.1 * double(i), 0., 0. }, { 0., 0., 0., 1. }, { 1., 1., 1. }, pscale[i], 0));
    }
    InstanceOverlap::Options options;
    options.priority = InstanceOverlap::Priority::Descending;
    options.priorityValues = pscale;
    const InstanceOverlap::Result largest = overlap.run(instances, options);
    EXPECT_EQ(largest.removed, (std::vector<std::uint8_t> { 1, 0, 1, 1, 1 }));

    options.priority = InstanceOverlap::Priority::Ascending;
    const InstanceOverlap::Result smallest = overlap.run(instances, options);
    EXPECT_EQ(smallest.removed, (std::vector<std::uint8_t> { 1, 1, 1, 1, 0 }));

    // The small box survives because the only box it touches loses to a larger one.
    const std::vector<double> sizes { 3., 1., 4. };
    const std::vector<Instance> chain { Instance::fromOrientScale({ 0., 0., 0. }, { 0., 0., 0., 1. }, { 1., 1., 1. }, 3., 0),
                                        Instance::fromOrientScale({ 1.9, 0., 0. }, { 0., 0., 0., 1. }, { 1., 1., 1. }, 1., 0),
                                        Instance::fromOrientScale({ -3., 0., 0. }, { 0., 0., 0., 1. }, { 1., 1., 1. }, 4., 0) };
    options.priority = InstanceOverlap::Priority::Descending;
    options.priorityValues = sizes;
    const InstanceOverlap::Result chained = overlap.run(chain, options);
    EXPECT_EQ(chained.removed, (std::vector<std::uint8_t> { 1, 0, 0 }));

    std::vector<double> wrongSize { 1. };
    options.priorityValues = wrongSize;
    EXPECT_THROW(overlap.run(chain, options), std::invalid_argument);
}

TEST(InstanceOverlap, EmptyBoundsAndZeroScaleNeverCollide)
{
    const std::vector<Prototype> prototypes { unitBox(), Prototype() };
    for (InstanceOverlap::Shape shape : { InstanceOverlap::Shape::OrientedBox, InstanceOverlap::Shape::Sphere,
                                          InstanceOverlap::Shape::Footprint, InstanceOverlap::Shape::ConvexHull }) {
        const InstanceOverlap overlap(prototypes, shape);
        Instance empty = at(0., 0., 0.);
        empty.prototype = 1;
        Instance missing = at(0., 0., 0.);
        missing.prototype = 7;
        const Instance zero = Instance::fromOrientScale({ 0., 0., 0. }, { 0., 0., 0., 1. }, { 1., 1., 1. }, 0., 0);
        EXPECT_TRUE(overlap.overlaps(at(0., 0., 0.), at(0.2, 0., 0.)));
        EXPECT_FALSE(overlap.overlaps(at(0., 0., 0.), empty));
        EXPECT_FALSE(overlap.overlaps(at(0., 0., 0.), missing));
        EXPECT_FALSE(overlap.overlaps(at(0., 0., 0.), zero));
        EXPECT_FALSE(overlap.overlaps(zero, zero));

        const std::vector<Instance> instances { at(0., 0., 0.), empty, zero, missing, zero };
        InstanceOverlap::Options options;
        const InstanceOverlap::Result removeResult = overlap.run(instances, options);
        EXPECT_EQ(removeResult.removed, (std::vector<std::uint8_t> { 0, 0, 0, 0, 0 }));
        options.mode = InstanceOverlap::Mode::Push;
        const InstanceOverlap::Result pushResult = overlap.run(instances, options);
        EXPECT_EQ(pushResult.removed, (std::vector<std::uint8_t> { 0, 0, 0, 0, 0 }));
        EXPECT_EQ(pushResult.moved, (std::vector<std::uint8_t> { 0, 0, 0, 0, 0 }));
    }
}

TEST(InstanceOverlap, SphereFootprintAndHullShapes)
{
    const std::vector<Prototype> balls { unitBall() };
    const InstanceOverlap spheres(balls, InstanceOverlap::Shape::Sphere);
    EXPECT_TRUE(spheres.overlaps(at(0., 0., 0.), at(0.99, 0., 0.)));
    EXPECT_FALSE(spheres.overlaps(at(0., 0., 0.), at(1.01, 0., 0.)));
    EXPECT_FALSE(spheres.overlaps(at(0., 0., 0.), at(0.71, 0.71, 0.)));
    EXPECT_TRUE(spheres.overlaps(at(0., 0., 0.), Instance::fromOrientScale({ 1.4, 0., 0. }, { 0., 0., 0., 1. }, { 1., 2., 1. }, 1., 0)));

    // A tall, thin prototype: footprints ignore height, so stacked instances overlap.
    const std::vector<Prototype> trees { Prototype::fromPoints({ { -0.5, 0., -0.5 }, { 0.5, 0., 0.5 }, { -0.5, 0., 0.5 }, { 0.5, 0., -0.5 }, { 0., 10., 0. } }) };
    const InstanceOverlap footprints(trees, InstanceOverlap::Shape::Footprint, InstanceOverlap::UpAxis::Y);
    EXPECT_TRUE(footprints.overlaps(at(0., 0., 0.), at(1., 50., 0.)));
    EXPECT_FALSE(footprints.overlaps(at(0., 0., 0.), at(1.5, 0., 0.)));
    const InstanceOverlap footprintsZ(trees, InstanceOverlap::Shape::Footprint, InstanceOverlap::UpAxis::Z);
    EXPECT_FALSE(footprintsZ.overlaps(at(0., 0., 0.), at(0., 50., 0.)));

    // A tetrahedron's hull: slid along the long diagonal they pass the corner; boxes would not.
    const std::vector<Prototype> tetra { Prototype::fromPoints({ { 0., 0., 0. }, { 1., 0., 0. }, { 0., 1., 0. }, { 0., 0., 1. } }) };
    const InstanceOverlap hulls(tetra, InstanceOverlap::Shape::ConvexHull);
    const InstanceOverlap boxes(tetra, InstanceOverlap::Shape::OrientedBox);
    EXPECT_TRUE(hulls.overlaps(at(0., 0., 0.), at(0.3, 0.3, 0.3)));
    EXPECT_FALSE(hulls.overlaps(at(0., 0., 0.), at(0.6, 0.6, 0.6)));
    EXPECT_TRUE(boxes.overlaps(at(0., 0., 0.), at(0.6, 0.6, 0.6)));
    EXPECT_TRUE(hulls.overlaps(at(0., 0., 0.), at(0.6, 0.6, 0.6), 0.5));
    EXPECT_FALSE(hulls.overlaps(at(0., 0., 0.), at(2., 0., 0.), 0.9));
    EXPECT_TRUE(hulls.overlaps(at(0., 0., 0.), at(2., 0., 0.), 1.1));

    Vec3 normal;
    double depth = 0.;
    ASSERT_TRUE(hulls.contact(at(0., 0., 0.), at(0.3, 0.3, 0.3), 0., normal, depth));
    Instance moved = at(0.3, 0.3, 0.3);
    for (int k = 0; k < 3; ++k) {
        moved.position[k] += normal[k] * (depth + 1e-9);
    }
    EXPECT_FALSE(hulls.overlaps(at(0., 0., 0.), moved));

    // A dense point cloud keeps its answers away from contact, within the hull reduction margin.
    Random random(5);
    std::vector<Vec3> cloud;
    for (int i = 0; i < 2000; ++i) {
        const double x = random.range(-1., 1.), y = random.range(-1., 1.), z = random.range(-1., 1.);
        if (x * x + y * y + z * z <= 1.) {
            cloud.push_back({ x, y, z });
        }
    }
    const std::vector<Prototype> rocks { Prototype::fromPoints(cloud) };
    const InstanceOverlap rockHulls(rocks, InstanceOverlap::Shape::ConvexHull);
    EXPECT_TRUE(rockHulls.overlaps(at(0., 0., 0.), at(1.6, 0., 0.)));
    EXPECT_FALSE(rockHulls.overlaps(at(0., 0., 0.), at(2.1, 0., 0.)));
    EXPECT_FALSE(rockHulls.overlaps(at(0., 0., 0.), at(1.5, 1.5, 0.)));
}

TEST(InstanceOverlap, SkewedSizesMatchBruteForce)
{
    const std::vector<Prototype> prototypes { unitBox() };
    const InstanceOverlap overlap(prototypes);
    Random random(23);
    std::vector<Instance> instances;
    std::vector<double> pscales;
    for (int i = 0; i < 6000; ++i) {
        const bool boulder = (i % 1200) == 7;
        const double pscale = boulder ? random.range(3., 5.) : random.range(0.05, 0.15);
        pscales.push_back(pscale);
        instances.push_back(Instance::fromOrientScale({ random.range(0., 10.), random.range(0., 10.), random.range(0., 10.) },
                                                      random.orientation(), { 1., 1., 1. }, pscale, 0));
    }
    InstanceOverlap::Options options;
    options.priority = InstanceOverlap::Priority::Descending;
    options.priorityValues = pscales;
    const InstanceOverlap::Result result = overlap.run(instances, options);
    ASSERT_EQ(result.removed.size(), instances.size());

    std::vector<std::size_t> order(instances.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return (pscales[a] != pscales[b]) ? (pscales[a] > pscales[b]) : (a < b);
    });
    std::vector<std::uint8_t> expected(instances.size(), 0);
    std::vector<std::size_t> kept;
    for (std::size_t i : order) {
        bool hit = false;
        for (std::size_t k : kept) {
            if ((distance(instances[i].position, instances[k].position) < boxReach(instances[i]) + boxReach(instances[k])) && overlap.overlaps(instances[i], instances[k])) {
                hit = true;
                break;
            }
        }
        if (hit) {
            expected[i] = 1;
        } else {
            kept.push_back(i);
        }
    }
    EXPECT_EQ(result.removed, expected);
    int removed = 0;
    for (std::uint8_t r : expected) {
        removed += r;
    }
    EXPECT_GT(removed, 500);
    // One grid sized for the boulders would put most pebbles in each other's neighbourhood,
    // millions of tests.
    EXPECT_LT(result.pairsTested, std::uint64_t(20 * instances.size()));

    options.maxThreads = 1;
    const InstanceOverlap::Result serial = overlap.run(instances, options);
    EXPECT_EQ(serial.removed, result.removed);

    InstanceOverlap::Options push;
    push.mode = InstanceOverlap::Mode::Push;
    push.iterations = 3;
    push.seed = 4;
    const InstanceOverlap::Result pushed = overlap.run(instances, push);
    EXPECT_EQ(pushed.iterationsRun, 3);
    EXPECT_LT(pushed.pairsTested, std::uint64_t(4 * 20 * instances.size()));
    push.maxThreads = 1;
    const InstanceOverlap::Result pushedSerial = overlap.run(instances, push);
    EXPECT_EQ(pushedSerial.positions, pushed.positions);
    EXPECT_EQ(pushedSerial.leftovers, pushed.leftovers);
}

TEST(InstanceOverlap, DenseHullsAreReducedConservatively)
{
    // Points spread evenly over the unit sphere, so the true hull is the unit ball to within 1e-3.
    std::vector<Vec3> sphere;
    const int count = 4000;
    const double golden = 3.14159265358979323846 * (3. - std::sqrt(5.));
    for (int k = 0; k < count; ++k) {
        const double z = 1. - (2. * k + 1.) / count;
        const double r = std::sqrt(1. - z * z);
        sphere.push_back({ r * std::cos(golden * k), r * std::sin(golden * k), z });
    }
    const std::vector<Prototype> prototypes { Prototype::fromPoints(sphere) };
    const InstanceOverlap hulls(prototypes, InstanceOverlap::Shape::ConvexHull);

    Random random(31);
    int reported = 0;
    for (int pair = 0; pair < 2000; ++pair) {
        const double sa = random.range(0.5, 1.5), sb = random.range(0.5, 1.5);
        const Instance a = Instance::fromOrientScale({ 0., 0., 0. }, random.orientation(), { 1., 1., 1. }, sa, 0);
        const double z = random.range(-1., 1.), phi = random.range(0., 6.283185307179586);
        const double d = (sa + sb) * random.range(0.9, 1.12);
        const double rxy = std::sqrt(1. - z * z);
        const Instance b = Instance::fromOrientScale({ d * rxy * std::cos(phi), d * rxy * std::sin(phi), d * z }, random.orientation(), { 1., 1., 1. }, sb, 0);
        const bool hit = hulls.overlaps(a, b);
        if (d < 0.998 * (sa + sb)) {
            EXPECT_TRUE(hit) << "pair " << pair << " at " << d / (sa + sb);
        }
        if (d > 1.07 * (sa + sb)) {
            EXPECT_FALSE(hit) << "pair " << pair << " at " << d / (sa + sb);
        }
        if (!hit) {
            continue;
        }
        ++reported;
        Vec3 normal;
        double depth = 0.;
        ASSERT_TRUE(hulls.contact(a, b, 0., normal, depth));
        Instance moved = b;
        for (int k = 0; k < 3; ++k) {
            moved.position[k] += normal[k] * (depth + 1e-9);
        }
        EXPECT_FALSE(hulls.overlaps(a, moved)) << "pair " << pair;
    }
    EXPECT_GT(reported, 500);
}

TEST(InstanceOverlap, ContactWithinASurfaceStaysInItsPlane)
{
    // Flattened shapes overlap least across the surface, which an in-plane step must not take.
    Random random(43);
    std::vector<Vec3> pebble;
    for (int k = 0; k < 60; ++k) {
        pebble.push_back({ random.range(-0.5, 0.5), random.range(-0.5, 0.5), random.range(-0.5, 0.5) });
    }
    const std::vector<Prototype> prototypes { unitBox(), unitBall(), Prototype::fromPoints(pebble) };
    const auto dot = [](const Vec3& a, const Vec3& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    for (InstanceOverlap::Shape shape : { InstanceOverlap::Shape::OrientedBox, InstanceOverlap::Shape::Sphere, InstanceOverlap::Shape::ConvexHull, InstanceOverlap::Shape::Footprint }) {
        const InstanceOverlap overlap(prototypes, shape);
        int reported = 0;
        for (int pair = 0; pair < 600; ++pair) {
            Vec3 s { random.range(-1., 1.), random.range(0.6, 1.), random.range(-1., 1.) };
            const double sl = std::sqrt(dot(s, s));
            s = { s[0] / sl, s[1] / sl, s[2] / sl };
            Vec3 e1 { s[1], -s[0], 0. };
            const double el = std::sqrt(dot(e1, e1));
            e1 = { e1[0] / el, e1[1] / el, 0. };
            const Vec3 e2 { s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0] };
            const double x = random.range(-1., 1.), y = random.range(-1., 1.), z = random.range(-0.2, 0.2);
            const Vec3 offset { x * e1[0] + y * e2[0] + z * s[0], x * e1[1] + y * e2[1] + z * s[1], x * e1[2] + y * e2[2] + z * s[2] };
            const std::uint32_t prototype = std::uint32_t(pair % 3);
            const Instance a = Instance::fromOrientScale({ 0., 0., 0. }, random.orientation(), { 1., 1., 0.3 }, random.range(0.5, 1.5), prototype);
            const Instance b = Instance::fromOrientScale(offset, random.orientation(), { 1., 1., 0.3 }, random.range(0.5, 1.5), prototype);
            Vec3 normal;
            double depth = 0.;
            if (!overlap.contact(a, b, 0., normal, depth, std::uint32_t(pair), s)) {
                continue;
            }
            ++reported;
            EXPECT_NEAR(0., dot(normal, s), 1e-9) << "shape " << int(shape) << " pair " << pair;
            EXPECT_NEAR(1., std::sqrt(dot(normal, normal)), 1e-9) << "shape " << int(shape) << " pair " << pair;
            Instance moved = b;
            for (int k = 0; k < 3; ++k) {
                moved.position[k] += normal[k] * (depth + 1e-6);
            }
            EXPECT_FALSE(overlap.overlaps(a, moved)) << "shape " << int(shape) << " pair " << pair;
        }
        EXPECT_GT(reported, 100) << "shape " << int(shape);
    }
}

TEST(InstanceOverlap, PushSeparatesSpheresOnAPlane)
{
    const std::vector<Prototype> balls { unitBall() };
    const InstanceOverlap overlap(balls, InstanceOverlap::Shape::Sphere);
    Random random(17);
    std::vector<Instance> instances;
    for (int i = 0; i < 200; ++i) {
        instances.push_back(at(random.range(0., 10.), random.range(0., 10.), 0.));
    }
    instances[1].position = instances[0].position;

    InstanceOverlap::Options options;
    options.mode = InstanceOverlap::Mode::Push;
    options.iterations = 50;
    options.seed = 2;
    options.reproject = [](std::size_t, const Vec3& p) {
        return InstanceOverlap::SurfacePoint { { p[0], p[1], 0. }, { 0., 0., 1. } };
    };

    for (InstanceOverlap::LeftoverAction action : { InstanceOverlap::LeftoverAction::Remove, InstanceOverlap::LeftoverAction::Keep }) {
        options.leftoverAction = action;
        const InstanceOverlap::Result result = overlap.run(instances, options);
        ASSERT_EQ(result.positions.size(), instances.size());
        EXPECT_GT(result.iterationsRun, 0);
        EXPECT_TRUE(std::is_sorted(result.leftovers.begin(), result.leftovers.end()));

        std::vector<std::uint8_t> stillOverlapping(instances.size(), 0);
        int movedCount = 0;
        for (std::size_t i = 0; i < instances.size(); ++i) {
            EXPECT_EQ(result.positions[i][2], 0.);
            movedCount += result.moved[i];
            for (std::size_t j = i + 1; j < instances.size(); ++j) {
                if (distance(result.positions[i], result.positions[j]) < 1. - 1e-6) {
                    stillOverlapping[i] = stillOverlapping[j] = 1;
                }
                if (!result.removed[i] && !result.removed[j]) {
                    if (action == InstanceOverlap::LeftoverAction::Remove) {
                        EXPECT_GE(distance(result.positions[i], result.positions[j]), 1. - 1e-4) << i << " " << j;
                    }
                }
            }
        }
        EXPECT_GT(movedCount, 100);
        std::vector<std::uint32_t> expected;
        for (std::size_t i = 0; i < instances.size(); ++i) {
            if (stillOverlapping[i]) {
                expected.push_back(std::uint32_t(i));
            }
            if (result.removed[i]) {
                EXPECT_TRUE(std::binary_search(result.leftovers.begin(), result.leftovers.end(), std::uint32_t(i)));
            }
        }
        EXPECT_EQ(result.leftovers, expected);
        if (action == InstanceOverlap::LeftoverAction::Keep) {
            EXPECT_EQ(std::count(result.removed.begin(), result.removed.end(), 1), 0);
        }
        EXPECT_GT(distance(result.positions[0], result.positions[1]), 0.5);
    }

    // Confined to a disc too small for them all, some must be left over.
    options.leftoverAction = InstanceOverlap::LeftoverAction::Remove;
    options.reproject = [](std::size_t, const Vec3& p) {
        const double r = std::sqrt(p[0] * p[0] + p[1] * p[1]);
        const double s = r > 3. ? 3. / r : 1.;
        return InstanceOverlap::SurfacePoint { { p[0] * s, p[1] * s, 0. }, { 0., 0., 1. } };
    };
    std::vector<Instance> crowded;
    for (int i = 0; i < 200; ++i) {
        crowded.push_back(at(random.range(-2., 2.), random.range(-2., 2.), 0.));
    }
    const InstanceOverlap::Result confined = overlap.run(crowded, options);
    EXPECT_FALSE(confined.leftovers.empty());
    EXPECT_EQ(confined.iterationsRun, 50);
    std::size_t removedCount = 0;
    for (std::size_t i = 0; i < crowded.size(); ++i) {
        removedCount += confined.removed[i];
        EXPECT_LE(std::sqrt(confined.positions[i][0] * confined.positions[i][0] + confined.positions[i][1] * confined.positions[i][1]), 3. + 1e-9);
        for (std::size_t j = i + 1; j < crowded.size(); ++j) {
            if (!confined.removed[i] && !confined.removed[j]) {
                EXPECT_GE(distance(confined.positions[i], confined.positions[j]), 1. - 1e-4);
            }
        }
    }
    EXPECT_GT(removedCount, 0u);
}

TEST(InstanceOverlap, PushSeparatesCoincidentBoxesBySeed)
{
    const std::vector<Prototype> prototypes { unitBox() };
    const InstanceOverlap overlap(prototypes);
    const std::vector<Instance> instances { at(1., 2., 3.), at(1., 2., 3.), at(1., 2., 3.) };
    InstanceOverlap::Options options;
    options.mode = InstanceOverlap::Mode::Push;
    options.iterations = 30;
    options.seed = 9;
    const InstanceOverlap::Result first = overlap.run(instances, options);
    const InstanceOverlap::Result again = overlap.run(instances, options);
    options.seed = 10;
    const InstanceOverlap::Result other = overlap.run(instances, options);

    EXPECT_EQ(first.positions, again.positions);
    EXPECT_NE(first.positions, other.positions);
    EXPECT_TRUE(first.leftovers.empty());
    for (std::size_t i = 0; i < instances.size(); ++i) {
        EXPECT_EQ(first.moved[i], 1);
        EXPECT_EQ(first.removed[i], 0);
        for (std::size_t j = i + 1; j < instances.size(); ++j) {
            Instance a = instances[i], b = instances[j];
            a.position = first.positions[i];
            b.position = first.positions[j];
            EXPECT_FALSE(overlap.overlaps(a, b));
        }
    }
}
