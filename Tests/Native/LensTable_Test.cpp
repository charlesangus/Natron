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
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/ZemaxParser.h"

using namespace Natron::Optics;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;
using Natron::LensTrace::TracedKernel;

namespace {

const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";
const char* const kTriplet = NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx";
const char* const kAnamorphic = NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx";

const GlassCatalogue&
catalogue()
{
    static GlassCatalogue c;
    static const bool loaded = [] {
        std::string error;

        return c.load(kGlassJson, &error);
    }();
    EXPECT_TRUE(loaded);

    return c;
}

Prescription
load(const char* path)
{
    Prescription lens;
    LensFileError error;
    EXPECT_TRUE(loadLensFile(path, &lens, &error)) << path << ": " << error.text();

    return lens;
}

std::shared_ptr<const LensTable>
build(const Prescription& lens,
      const LensTableParams& p)
{
    std::string error;
    std::shared_ptr<const LensTable> table = LensTable::build(lens, catalogue(), p, &error);
    EXPECT_NE(table, nullptr) << error;

    return table;
}

LensTableParams
draft()
{
    LensTableParams p;
    p.colour = false;
    p.quality = LensTableQuality::Draft;

    return p;
}

} // namespace

TEST(LensTable, RotationallySymmetricLensKeepsTheRadialTable)
{
    const Prescription lens = load(kTriplet);
    EXPECT_FALSE(LensTable::anamorphic(lens));
    LensTableParams p = draft();
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;
    std::shared_ptr<const LensTable> table = build(lens, p);
    ASSERT_TRUE(table != nullptr);
    EXPECT_FALSE(table->fieldGrid());
    EXPECT_EQ(table->squeeze(), 1.);
}

// The 2D grid has nodes at these radii in its own frames, so it must reproduce the radial table
// there, including off the x axis, where the entry is traced along a turned field direction.
TEST(LensTable, FieldGridMatchesTheRadialTableAtMatchingRadii)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = draft();
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;
    p.fieldCoverage = 1.25;
    std::shared_ptr<const LensTable> radial = build(lens, p);
    p.fieldGrid = true;
    std::shared_ptr<const LensTable> grid = build(lens, p);
    ASSERT_TRUE(radial != nullptr);
    ASSERT_TRUE(grid != nullptr);
    ASSERT_TRUE(grid->fieldGrid());

    struct Node {
        double x, y, rho;
    };
    const Node nodes[] = { { 0., 0., 0. }, { 1., 0., 1. }, { 0., 1., 1. }, { 0.75, 1., 1.25 } };
    for (double u : { -3., -1., -0.3, 0.5, 0.9 }) {
        for (const Node& n : nodes) {
            TracedKernel a, b;
            radial->kernel(u, n.rho, 1, &a);
            grid->kernel(u, n.x, n.y, 1, &b);
            ASSERT_TRUE(a.valid && b.valid) << "u " << u << " at (" << n.x << ", " << n.y << ")";
            for (int i = 0; i < 4; ++i) {
                EXPECT_NEAR(a.a[i], b.a[i], 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ") a[" << i << "]";
            }
            EXPECT_NEAR(a.shift, b.shift, 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ")";
            EXPECT_NEAR(a.centroid, b.centroid, 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ")";
            EXPECT_NEAR(a.energy, b.energy, 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ")";
            for (int r = 0; r < TracedKernel::kRings; ++r) {
                EXPECT_NEAR(a.density[r], b.density[r], 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ") ring " << r;
            }
        }
    }
}

TEST(LensTable, AnamorphicFixtureSqueezesTwice)
{
    const Prescription lens = load(kAnamorphic);
    EXPECT_TRUE(LensTable::anamorphic(lens));
    double sq = 0.;
    std::string error;
    ASSERT_TRUE(squeeze(lens, &sq, &error)) << error;
    EXPECT_NEAR(sq, 2., 0.02);

    // A slow stop and a far near-side defocus keep spherical aberration from swamping the
    // paraxial blur ratio, which is the squeeze.
    LensTableParams p = draft();
    p.fNumber = 32.;
    p.fieldRadiusMm = 4.;
    std::shared_ptr<const LensTable> table = build(lens, p);
    ASSERT_TRUE(table != nullptr);
    EXPECT_TRUE(table->fieldGrid());
    EXPECT_NEAR(table->squeeze(), 2., 0.02);

    TracedKernel k;
    table->kernel(-4., 0., 0., 1, &k);
    ASSERT_TRUE(k.valid);
    const double xExtent = std::hypot(k.a[0], k.a[1]);
    const double yExtent = std::hypot(k.a[2], k.a[3]);
    ASSERT_GT(xExtent, 0.);
    EXPECT_NEAR(yExtent / xExtent, 2., 0.06);
}

TEST(LensTable, MirroredLookupsMirrorTheKernel)
{
    const Prescription lens = load(kAnamorphic);
    LensTableParams p = draft();
    p.fNumber = 8.;
    p.fieldRadiusMm = 4.;
    p.frontFootprint = true;
    std::shared_ptr<const LensTable> table = build(lens, p);
    ASSERT_TRUE(table != nullptr);

    const double points[][2] = { { 0.5, 0.375 }, { 0.75, 0.25 }, { 0.3, 0.8 } };
    for (double u : { -1., 0.5 }) {
        for (const auto& pt : points) {
            TracedKernel k, m, r;
            table->kernel(u, pt[0], pt[1], 1, &k);
            table->kernel(u, -pt[0], pt[1], 1, &m);
            table->kernel(u, -pt[0], -pt[1], 1, &r);
            ASSERT_TRUE(k.valid && m.valid && r.valid);
            EXPECT_GT(std::fabs(k.a[1]) + std::fabs(k.a[2]), 1e-3) << "an anamorphic lens shears off its axes";
            EXPECT_DOUBLE_EQ(m.a[0], k.a[0]);
            EXPECT_DOUBLE_EQ(m.a[1], -k.a[1]);
            EXPECT_DOUBLE_EQ(m.a[2], -k.a[2]);
            EXPECT_DOUBLE_EQ(m.a[3], k.a[3]);
            EXPECT_DOUBLE_EQ(m.shift, k.shift);
            EXPECT_DOUBLE_EQ(m.energy, k.energy);
            ASSERT_EQ(m.footprint.size(), k.footprint.size());
            ASSERT_FALSE(k.footprint.empty());
            const int n = table->meshSize();
            for (int j = 0; j < n; ++j) {
                for (int i = 0; i < n; ++i) {
                    const size_t from = 2 * ((size_t)j * n + i);
                    const size_t to = 2 * ((size_t)(n - 1 - j) * n + i);
                    if (std::isfinite(k.footprint[from])) {
                        EXPECT_FLOAT_EQ(m.footprint[to], k.footprint[from]);
                        EXPECT_FLOAT_EQ(m.footprint[to + 1], -k.footprint[from + 1]);
                    } else {
                        EXPECT_FALSE(std::isfinite(m.footprint[to]));
                    }
                }
            }
            for (int i = 0; i < 4; ++i) {
                EXPECT_DOUBLE_EQ(r.a[i], k.a[i]);
            }
            EXPECT_DOUBLE_EQ(r.shift, k.shift);
        }
    }
}

namespace {

LensTableParams
tripletParams()
{
    LensTableParams p = draft();
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;

    return p;
}

} // namespace

TEST(LensTable, NeutralPupilTermsBakeTheSameTable)
{
    const Prescription lens = load(kTriplet);
    const LensTableParams p = tripletParams();
    LensTableParams q = p;
    q.terms.impressionPower = 5.;
    q.terms.rippleRings = 9.;
    q.terms.lobeCount = 6.;
    q.terms.lobePower = 2.;
    q.terms.lobeAngle = 1.;
    std::shared_ptr<const LensTable> a = build(lens, p);
    std::shared_ptr<const LensTable> b = build(lens, q);
    ASSERT_TRUE(a != nullptr);
    ASSERT_TRUE(b != nullptr);
    EXPECT_EQ(a->profileRings(), (int)TracedKernel::kRings);
    EXPECT_EQ(b->profileRings(), a->profileRings());
    for (double u : { -3., -0.5, 0.5, 0.9 }) {
        for (double rho : { 0., 0.6, 1. }) {
            TracedKernel x, y;
            a->kernel(u, rho, 1, &x);
            b->kernel(u, rho, 1, &y);
            ASSERT_TRUE(x.valid && y.valid);
            for (int i = 0; i < 4; ++i) {
                EXPECT_EQ(x.a[i], y.a[i]);
            }
            EXPECT_EQ(x.shift, y.shift);
            EXPECT_EQ(x.energy, y.energy);
            EXPECT_EQ(x.centroid, y.centroid);
            for (int r = 0; r < TracedKernel::kMaxRings; ++r) {
                EXPECT_EQ(x.density[r], y.density[r]);
            }
            ASSERT_EQ(x.mesh.size(), y.mesh.size());
            EXPECT_TRUE(x.mesh.empty() || std::memcmp(x.mesh.data(), y.mesh.data(), x.mesh.size() * sizeof(float)) == 0);
        }
    }
}

TEST(LensTable, FieldCurvatureShiftsTheOffAxisSpotOnly)
{
    const Prescription lens = load(kTriplet);
    const LensTableParams p = tripletParams();
    LensTableParams q = p;
    q.terms.fieldCurvature = 0.05;
    std::shared_ptr<const LensTable> a = build(lens, p);
    std::shared_ptr<const LensTable> b = build(lens, q);
    ASSERT_TRUE(a != nullptr);
    ASSERT_TRUE(b != nullptr);
    std::vector<double> ax, ay, bx, by;
    ASSERT_TRUE(a->tracePoint(0.5, 0., 1, 16, &ax, &ay));
    ASSERT_TRUE(b->tracePoint(0.5, 0., 1, 16, &bx, &by));
    EXPECT_TRUE(ax == bx && ay == by);
    ASSERT_TRUE(a->tracePoint(0.5, 1., 1, 16, &ax, &ay));
    ASSERT_TRUE(b->tracePoint(0.5, 1., 1, 16, &bx, &by));
    ASSERT_EQ(ax.size(), bx.size());
    double moved = 0.;
    for (size_t i = 0; i < ax.size(); ++i) {
        moved = std::max(moved, std::fabs(ax[i] - bx[i]) + std::fabs(ay[i] - by[i]));
    }
    EXPECT_GT(moved, 1e-6);
}

TEST(LensTable, ColourOffsetsBuildPerChannelTables)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = tripletParams();
    std::shared_ptr<const LensTable> plain = build(lens, p);
    ASSERT_TRUE(plain != nullptr);
    EXPECT_FALSE(plain->chromatic());
    p.terms.caGreenMagenta = 0.05;
    std::shared_ptr<const LensTable> coloured = build(lens, p);
    ASSERT_TRUE(coloured != nullptr);
    EXPECT_TRUE(coloured->chromatic());
}

// A ripple of amplitude z and one of -z differ by twice the part of the profile the ripple makes,
// which cancels the lens's own aberration. Each ray's path is moved by the same amount on both
// sides of focus, but the rays cross over there, so the rings it makes are in opposite phase.
TEST(LensTable, ZonalRippleRingProfileFlipsAcrossFocus)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = tripletParams();
    p.fNumber = 16.;
    p.terms.rippleRings = 3.;
    std::vector<double> made[2];
    for (int side = 0; side < 2; ++side) {
        const double u = side == 0 ? -0.5 : 0.5;
        std::vector<double> profile[2];
        for (int sign = 0; sign < 2; ++sign) {
            p.terms.zonalRipple = sign == 0 ? -0.03 : 0.03;
            std::shared_ptr<const LensTable> table = build(lens, p);
            ASSERT_TRUE(table != nullptr);
            const int n = table->profileRings();
            EXPECT_GT(n, (int)TracedKernel::kRings);
            EXPECT_TRUE(n <= (int)TracedKernel::kMaxRings);
            TracedKernel k;
            table->kernel(u, 0., 1, &k);
            ASSERT_TRUE(k.valid);
            profile[sign].assign(k.density, k.density + n);
        }
        ASSERT_EQ(profile[0].size(), profile[1].size());
        for (size_t b = 0; b < profile[0].size(); ++b) {
            made[side].push_back(profile[1][b] - profile[0][b]);
        }
    }
    ASSERT_EQ(made[0].size(), made[1].size());
    double dot = 0., fn = 0., bn = 0.;
    for (size_t b = 0; b < made[0].size(); ++b) {
        dot += made[0][b] * made[1][b];
        fn += made[0][b] * made[0][b];
        bn += made[1][b] * made[1][b];
    }
    ASSERT_GT(fn, 0.);
    ASSERT_GT(bn, 0.);
    EXPECT_TRUE(dot / std::sqrt(fn * bn) < -0.3) << dot / std::sqrt(fn * bn);
}

// A stop point's ray crosses the front element inside it, the footprint of an off-axis bundle
// moves off the element's centre, and a table built without it keeps none.
TEST(LensTable, FrontFootprintStaysOnTheElementAndMovesOffAxis)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = draft();
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;
    std::shared_ptr<const LensTable> plain = build(lens, p);
    ASSERT_TRUE(plain != nullptr);
    TracedKernel none;
    plain->kernel(1., 1., 1, &none);
    EXPECT_TRUE(none.footprint.empty());

    p.frontFootprint = true;
    std::shared_ptr<const LensTable> table = build(lens, p);
    ASSERT_TRUE(table != nullptr);

    TracedKernel onAxis, corner;
    table->kernel(1., 0., 1, &onAxis);
    table->kernel(1., 1., 1, &corner);
    ASSERT_TRUE(onAxis.valid && corner.valid);
    const int n = table->meshSize();
    ASSERT_EQ(onAxis.footprint.size(), (size_t)2 * n * n);
    ASSERT_EQ(corner.footprint.size(), (size_t)2 * n * n);

    const auto centre = [n](const TracedKernel& k, double* cx, double* cy) {
        double sx = 0., sy = 0.;
        int count = 0;
        for (int v = 0; v < n * n; ++v) {
            const double x = -1. + 2. * (v % n) / (n - 1);
            const double y = -1. + 2. * (v / n) / (n - 1);
            if (x * x + y * y <= 0.25 && std::isfinite(k.footprint[2 * v])) {
                sx += k.footprint[2 * v];
                sy += k.footprint[2 * v + 1];
                ++count;
            }
        }
        *cx = sx / std::max(count, 1);
        *cy = sy / std::max(count, 1);
    };
    double ox, oy, cx, cy;
    centre(onAxis, &ox, &oy);
    centre(corner, &cx, &cy);
    EXPECT_NEAR(ox, 0., 0.05);
    EXPECT_NEAR(oy, 0., 0.05);
    EXPECT_GT(std::hypot(cx, cy), std::hypot(ox, oy));

    // The footprint varies across the stop (the stop's rim is wider than its centre on the element),
    // and a stop point's ray crosses the element no farther out than its semi-diameter unless another
    // element cuts it.
    for (const TracedKernel* k : { &onAxis, &corner }) {
        int inside = 0;
        double widest = 0.;
        for (int v = 0; v < n * n; ++v) {
            const double x = -1. + 2. * (v % n) / (n - 1);
            const double y = -1. + 2. * (v / n) / (n - 1);
            if (x * x + y * y > 1. || !std::isfinite(k->footprint[2 * v])) {
                continue;
            }
            ++inside;
            widest = std::max(widest, std::hypot((double)k->footprint[2 * v], (double)k->footprint[2 * v + 1]));
        }
        EXPECT_GT(inside, n);
        EXPECT_GT(widest, 0.05);
        EXPECT_LT(widest, 4.);
    }
}
