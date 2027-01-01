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
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/LensTableCache.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"
#include "Engine/Optics/ZemaxParser.h"

using namespace Natron::Optics;
using Natron::LensTrace::AxialSpot;
using Natron::LensTrace::KernelLookup;
using Natron::LensTrace::LensFocusClamp;
using Natron::LensTrace::LensFocusReach;
using Natron::LensTrace::LensGridJob;
using Natron::LensTrace::LensGridPoint;
using Natron::LensTrace::LensSensorLimit;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableCache;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;
using Natron::LensTrace::RimOutline;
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

LensTableParams
tripletParams()
{
    LensTableParams p = draft();
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;

    return p;
}

// A bake takes seconds in a debug build, so the cases that read the plain triplet share one.
std::shared_ptr<const LensTable>
tripletTable()
{
    static const std::shared_ptr<const LensTable> table = build(load(kTriplet), tripletParams());

    return table;
}

std::shared_ptr<const LensTable>
tripletColourTable()
{
    static const std::shared_ptr<const LensTable> table = [] {
        LensTableParams p = tripletParams();
        p.colour = true;

        return build(load(kTriplet), p);
    }();

    return table;
}

} // namespace

TEST(LensTable, RotationallySymmetricLensKeepsTheRadialTable)
{
    const Prescription lens = load(kTriplet);
    EXPECT_FALSE(LensTable::anamorphic(lens));
    std::shared_ptr<const LensTable> table = tripletTable();
    ASSERT_TRUE(table != nullptr);
    EXPECT_FALSE(table->fieldGrid());
    EXPECT_EQ(table->squeeze(), 1.);
}

// The 2D grid has nodes at these radii in its own frames, so it must reproduce the radial table
// there, including off the x axis, where the entry is traced along a turned field direction.
TEST(LensTableFieldGrid, FieldGridMatchesTheRadialTableAtMatchingRadii)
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
            EXPECT_NEAR(a.shiftX, b.shiftX, 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ")";
            EXPECT_NEAR(a.shiftY, b.shiftY, 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ")";
            EXPECT_NEAR(a.centroidX, b.centroidX, 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ")";
            EXPECT_NEAR(a.centroidY, b.centroidY, 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ")";
            EXPECT_NEAR(a.energy, b.energy, 1e-4) << "u " << u << " at (" << n.x << ", " << n.y << ")";
            for (int r = 0; r < TracedKernel::kRings; ++r) {
                EXPECT_NEAR(a.density[r], b.density[r], 0.01) << "u " << u << " at (" << n.x << ", " << n.y << ") ring " << r;
            }
        }
    }
}

// The build searches for every chief ray before it calls the tracer. Past the image circle that search
// fails and would only fail again, while a point only the tracer gave up on may still be found.
TEST(LensTable, ATracersFailuresAreRetriedUnlessTheBuildsOwnSearchFailed)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = tripletParams();
    p.fieldRadiusMm = 60.;
    p.terms.lobes = 0.04;
    p.terms.lobeCount = 3.;
    std::shared_ptr<const LensTable> plain = build(lens, p);
    int tasks = 0, notFound = 0;
    std::string error;
    std::shared_ptr<const LensTable> retried = LensTable::build(
        lens, catalogue(), p, &error, {}, [&](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>&) {
            for (const LensGridJob::Task& t : job.tasks) {
                ++tasks;
                notFound += !t.chiefFound;
            }
            points->assign(job.tasks.size(), LensGridPoint());

            return true;
        });
    ASSERT_TRUE(plain != nullptr);
    ASSERT_TRUE(retried != nullptr) << error;
    ASSERT_GT(notFound, 0);
    ASSERT_GT(tasks, notFound);

    const LensTable* const a[] = { plain.get(), plain->lobePattern(0), plain->lobePattern(1) };
    const LensTable* const b[] = { retried.get(), retried->lobePattern(0), retried->lobePattern(1) };
    int retries = 0;
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(a[i] != nullptr);
        ASSERT_TRUE(b[i] != nullptr);
        EXPECT_EQ(0, a[i]->pointsRetried());
        EXPECT_EQ(0, b[i]->pointsFromTracer());
        EXPECT_EQ(a[i]->failedChief(), b[i]->failedChief());
        EXPECT_EQ(a[i]->failedEntries(), b[i]->failedEntries());
        EXPECT_GT(b[i]->pointsMissed(), 0);
        retries += b[i]->pointsRetried();
        for (double u : a[i]->uAxis()) {
            for (double rho : a[i]->rhoAxis()) {
                TracedKernel x, y;
                a[i]->kernel(u, rho, 1, &x);
                b[i]->kernel(u, rho, 1, &y);
                EXPECT_EQ(x.valid, y.valid) << "table " << i << " u " << u << " rho " << rho;
                EXPECT_EQ(x.dark, y.dark) << "table " << i << " u " << u << " rho " << rho;
                EXPECT_EQ(x.energy, y.energy) << "table " << i << " u " << u << " rho " << rho;
                // Chief rays followed through defocus stop within 1e-6 mm of the ones walked to from the axis.
                EXPECT_NEAR(x.shiftX, y.shiftX, 1e-6) << "table " << i << " u " << u << " rho " << rho;
            }
        }
    }
    EXPECT_EQ(tasks - notFound, retries);
}

TEST(LensTableFieldGrid, AnamorphicFixtureSqueezesTwice)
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

// A mesh vertex just outside the rim holds its edge's crossing extrapolated over the whole mesh step.
// Where the rim passes very close to the inside vertex, a crossing ray aimed no better than that gap
// is the inside vertex's own, and the outside vertex lands on top of it, denting the spot's edge.
TEST(LensTableRimCrossing, VerticesPastTheRimStayApartFromTheirInsideNeighbours)
{
    LensTableParams p = draft();
    p.focalLengthMm = 50.;
    p.fNumber = 2.;
    p.focusDistanceMm = 10000.;
    p.fieldRadiusMm = 20.;
    std::shared_ptr<const LensTable> table = build(load(kAnamorphic), p);
    ASSERT_TRUE(table != nullptr);
    ASSERT_TRUE(table->fieldGrid());
    const double u = -4.;
    ASSERT_EQ(std::count(table->uAxis().begin(), table->uAxis().end(), u), 1);

    const int n = table->meshSize();
    const double step = 2. / (n - 1);
    const int around[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    for (double y : table->fieldAxis()) {
        for (double x : table->fieldAxis()) {
            TracedKernel k;
            table->kernel(u, x, y, 1, &k);
            ASSERT_EQ(k.mesh.size(), (size_t)2 * n * n) << "field " << x << ", " << y;
            const auto inside = [&](int i, int j) {
                if ((i < 0) || (j < 0) || (i >= n) || (j >= n)) {
                    return false;
                }
                const double sx = -1. + i * step, sy = -1. + j * step;

                return (sx * sx + sy * sy <= 1.) && (k.rim.edge(sx, sy) >= 0.);
            };
            int pairs = 0;
            for (int j = 0; j < n; ++j) {
                for (int i = 0; i < n; ++i) {
                    if (inside(i, j)) {
                        continue;
                    }
                    for (const auto& d : around) {
                        const int a = i + d[0], b = j + d[1];
                        if (!inside(a, b)) {
                            continue;
                        }
                        const float* out = &k.mesh[2 * ((size_t)j * n + i)];
                        const float* in = &k.mesh[2 * ((size_t)b * n + a)];
                        // The closest true pair in this row is 0.0009 mm apart, at a fold of the spot.
                        EXPECT_GT(std::hypot(out[0] - in[0], out[1] - in[1]), 3e-4)
                            << "vertex (" << i << ", " << j << ") on (" << a << ", " << b << ") at field " << x << ", " << y;
                        ++pairs;
                    }
                }
            }
            EXPECT_GT(pairs, 0) << "field " << x << ", " << y;
        }
    }

    // Traced independently from the moved front gap's lens. No neighbour of this vertex is inside the
    // rim, so it is the mean of the linear continuations of the rim vertices left of it and below it,
    // each taken as its own crossings' extrapolation. The crossing below is 0.004 of the way along its
    // edge, where the bake aims a tenth inwards instead: over that far the landings curve by 0.006 mm
    // in x, half of which reaches this vertex.
    ASSERT_EQ(n, 25);
    TracedKernel k;
    table->kernel(u, 0.125, 0.125, 1, &k);
    const float* v = &k.mesh[2 * (16 * n + 15)];
    EXPECT_NEAR(v[0], 0.2002, 0.006);
    EXPECT_NEAR(v[1], 0.1048, 0.002);
}

TEST(LensTableFieldGrid, MirroredLookupsMirrorTheKernel)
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
            EXPECT_DOUBLE_EQ(m.shiftX, k.shiftX);
            EXPECT_DOUBLE_EQ(m.shiftY, -k.shiftY);
            EXPECT_DOUBLE_EQ(m.centroidY, -k.centroidY);
            EXPECT_DOUBLE_EQ(m.rim.cy, -k.rim.cy);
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
            EXPECT_DOUBLE_EQ(r.shiftX, k.shiftX);
            EXPECT_DOUBLE_EQ(r.shiftY, k.shiftY);
        }
    }
}

// Between grid nodes a lookup blends entries traced along other field directions, turned into the
// lookup's own. A second table on a film back 1.1 times as wide puts a grid node where the first
// has none, so its entry is the spot traced at that point with nothing blended. The centre is the
// map applied to the stop centroid plus the shift, a fraction of the spot's radius (the root of the
// map's determinant): blending neighbours bends it by under 2.5%, while an off-axis spot of this lens
// leans sagittally by up to an eighth of its radius, which a blend left in the neighbours' frames
// or a bake that drops the lean misses. The film back stays inside the fixture's image circle.
TEST(LensTableFieldGrid, OffAxisBlendMatchesACoincidentGridNode)
{
    LensTableParams p = draft();
    p.focalLengthMm = 50.;
    p.fNumber = 2.;
    p.focusDistanceMm = 10000.;
    p.fieldRadiusMm = 4.;
    const Prescription lens = load(kAnamorphic);
    std::shared_ptr<const LensTable> blended = build(lens, p);
    const double wider = 1.1;
    p.fieldRadiusMm *= wider;
    std::shared_ptr<const LensTable> node = build(lens, p);
    ASSERT_TRUE(blended != nullptr);
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(blended->fieldGrid());
    ASSERT_TRUE(node->fieldGrid());

    const auto centre = [](const KernelLookup& k, double rThin, double* x, double* y) {
        *x = rThin * (k.a[0] * k.centroidX + k.a[1] * k.centroidY + k.shiftX);
        *y = rThin * (k.a[2] * k.centroidX + k.a[3] * k.centroidY + k.shiftY);
    };
    const double nodes[][2] = { { 0.5, 0.375 }, { 0.375, 0.5 }, { 0.5, 0.25 }, { 0.25, 0.5 } };
    double lean = 0.;
    for (double u : { -4., -1.5, -0.5, 0.5 }) {
        const double rThin = blended->thinLensRadiusAtInfinityMm() * u;
        for (const auto& n : nodes) {
            KernelLookup b = {}, k = {};
            blended->lookup(u, n[0] * wider, n[1] * wider, 1, &b);
            node->lookup(u, n[0], n[1], 1, &k);
            ASSERT_FALSE(b.dark);
            ASSERT_FALSE(k.dark);
            double bx, by, kx, ky;
            centre(b, rThin, &bx, &by);
            centre(k, rThin, &kx, &ky);
            const double size = std::fabs(rThin) * std::sqrt(std::fabs(k.a[0] * k.a[3] - k.a[1] * k.a[2]));
            ASSERT_GT(size, 0.);
            EXPECT_LT(std::hypot(bx - kx, by - ky), 0.03 * size) << "u " << u << " at (" << n[0] << ", " << n[1] << ")";
            EXPECT_LT(std::hypot(b.rim.cx - k.rim.cx, b.rim.cy - k.rim.cy), 0.02) << "u " << u << " at (" << n[0] << ", " << n[1] << ")";
            const double sx = k.shiftX + k.a[0] * k.centroidX, sy = k.a[2] * k.centroidX;
            lean = std::max(lean, std::hypot(kx - rThin * sx, ky - rThin * sy) / size);
        }
    }
    EXPECT_GT(lean, 0.05);
}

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
    std::shared_ptr<const LensTable> a = tripletTable();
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
            EXPECT_EQ(x.shiftX, y.shiftX);
            EXPECT_EQ(x.shiftY, y.shiftY);
            EXPECT_EQ(x.energy, y.energy);
            EXPECT_EQ(x.centroidX, y.centroidX);
            EXPECT_EQ(x.centroidY, y.centroidY);
            for (int r = 0; r < TracedKernel::kMaxRings; ++r) {
                EXPECT_EQ(x.density[r], y.density[r]);
            }
            ASSERT_EQ(x.mesh.size(), y.mesh.size());
            EXPECT_TRUE(x.mesh.empty() || std::memcmp(x.mesh.data(), y.mesh.data(), x.mesh.size() * sizeof(float)) == 0);
        }
    }
}

TEST(LensTable, NegativeFilmbackOffsetBuildsAVirtualFocus)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = tripletParams();
    p.filmbackOffsetMm = -1.;
    const std::shared_ptr<const LensTable> table = build(lens, p);
    ASSERT_TRUE(table != nullptr);
    EXPECT_LT(table->thinLensRadiusAtInfinityMm(), 0.);
    ASSERT_FALSE(table->uAxis().empty());
    for (double u : table->uAxis()) {
        EXPECT_GT(u, 1.);
        for (double rho : { 0., 0.6, 1. }) {
            TracedKernel k;
            table->kernel(u, rho, 1, &k);
            EXPECT_TRUE(k.valid) << "u " << u << " rho " << rho;
            EXPECT_FALSE(k.mesh.empty()) << "u " << u << " rho " << rho;
            EXPECT_TRUE(std::isfinite(k.shiftX) && std::isfinite(k.shiftY)) << "u " << u << " rho " << rho;
        }
    }

    // The sensor sits the offset past the best focus for infinity. Focus by distance stops at
    // kFarthestFocusMm, whose image is about f^2 / kFarthestFocusMm behind infinity's.
    std::string error;
    LensTableParams farthest = tripletParams();
    farthest.focusDistanceMm = Natron::LensTrace::kFarthestFocusMm;
    LensTable::LensFocus atFarthest, byOffset;
    ASSERT_TRUE(LensTable::focus(lens, catalogue(), farthest, &atFarthest, &error)) << error;
    const double gap = p.focalLengthMm * p.focalLengthMm / Natron::LensTrace::kFarthestFocusMm;
    EXPECT_NEAR(table->sensorZ(), atFarthest.sensorZ + p.filmbackOffsetMm, 2. * gap);
    for (double offset : { -0.25, 0.5 }) {
        LensTableParams q = p;
        q.filmbackOffsetMm = offset;
        ASSERT_TRUE(LensTable::focus(lens, catalogue(), q, &byOffset, &error)) << error;
        EXPECT_NEAR(byOffset.sensorZ, atFarthest.sensorZ + offset, 2. * gap) << "offset " << offset;
        EXPECT_LT(byOffset.sensorZ - offset, atFarthest.sensorZ) << "infinity images in front of the farthest focus";
    }
}

TEST(LensTable, FilmbackOffsetZeroMatchesTheInfinityTable)
{
    const Prescription lens = load(kTriplet);
    LensTableParams byOffset = tripletParams();
    byOffset.filmbackOffsetMm = 0.;
    byOffset.focusDistanceMm = 1200.;
    LensTableParams byDistance = tripletParams();
    byDistance.focusDistanceMm = Natron::LensTrace::kFarthestFocusMm;
    LensTableCache cache(4);
    std::string error;
    const std::shared_ptr<const LensTable> cached = cache.get(lens, catalogue(), byDistance, &error);
    ASSERT_NE(cached, nullptr) << error;
    EXPECT_EQ(cache.peek(lens, catalogue(), byOffset), cached);

    const std::shared_ptr<const LensTable> a = build(lens, byDistance);
    const std::shared_ptr<const LensTable> b = build(lens, byOffset);
    ASSERT_TRUE(a != nullptr && b != nullptr);
    EXPECT_EQ(a->uAxis(), b->uAxis());
    EXPECT_EQ(a->sensorZ(), b->sensorZ());
    EXPECT_EQ(a->thinLensRadiusAtInfinityMm(), b->thinLensRadiusAtInfinityMm());
    for (double u : a->uAxis()) {
        for (double rho : { 0., 0.6, 1. }) {
            TracedKernel x, y;
            a->kernel(u, rho, 1, &x);
            b->kernel(u, rho, 1, &y);
            ASSERT_EQ(x.valid, y.valid);
            for (int i = 0; i < 4; ++i) {
                EXPECT_EQ(x.a[i], y.a[i]);
            }
            EXPECT_EQ(x.shiftX, y.shiftX);
            EXPECT_EQ(x.shiftY, y.shiftY);
            EXPECT_EQ(x.energy, y.energy);
            ASSERT_EQ(x.mesh.size(), y.mesh.size());
            EXPECT_TRUE(x.mesh.empty() || std::memcmp(x.mesh.data(), y.mesh.data(), x.mesh.size() * sizeof(float)) == 0);
        }
    }
}

namespace {

// Every kernel of table is traced, with a finite centroid.
void
expectValidKernels(const LensTable& table)
{
    ASSERT_FALSE(table.uAxis().empty());
    for (double u : table.uAxis()) {
        EXPECT_TRUE(std::isfinite(u));
        for (double rho : { 0., 0.6, 1. }) {
            TracedKernel k;
            table.kernel(u, rho, 1, &k);
            EXPECT_TRUE(k.valid) << "u " << u << " rho " << rho;
            EXPECT_FALSE(k.mesh.empty()) << "u " << u << " rho " << rho;
            EXPECT_TRUE(std::isfinite(k.shiftX) && std::isfinite(k.shiftY)) << "u " << u << " rho " << rho;
        }
    }
}

LensFocusReach
tripletReach(const Prescription& lens,
             const LensTableParams& p)
{
    LensFocusReach reach;
    std::string error;
    EXPECT_TRUE(LensTable::focusReach(lens, catalogue(), p, &reach, &error)) << error;

    return reach;
}

} // namespace

TEST(LensTable, FocusNearerThanTheLensReachesBuildsAtTheClosestFocus)
{
    const Prescription lens = load(kTriplet);
    const LensTableParams unclamped = tripletParams();
    EXPECT_FALSE(tripletTable()->focusClamp().clamped());

    LensTableParams p = tripletParams();
    p.focusDistanceMm = 0.5 * p.focalLengthMm;
    const LensFocusReach reach = tripletReach(lens, p);
    ASSERT_TRUE(std::isfinite(reach.closestFocusMm));
    EXPECT_GE(reach.closestFocusMm, 2. * p.focalLengthMm);
    EXPECT_LT(reach.closestFocusMm, unclamped.focusDistanceMm);

    LensTableCache cache(4);
    std::string error;
    const std::shared_ptr<const LensTable> table = cache.get(lens, catalogue(), p, &error);
    ASSERT_NE(table, nullptr) << error;
    EXPECT_TRUE(table->focusClamp().nearFocus);
    EXPECT_FALSE(table->focusClamp().sensorInside);
    EXPECT_NEAR(reach.closestFocusMm, table->focusClamp().focusDistanceMm, 1e-9 * reach.closestFocusMm);
    EXPECT_TRUE(std::isnan(table->focusClamp().filmbackOffsetMm));
    EXPECT_TRUE(std::isfinite(table->thinLensRadiusAtInfinityMm()));
    EXPECT_GT(table->thinLensRadiusAtInfinityMm(), 0.);
    expectValidKernels(*table);
    EXPECT_EQ(cache.get(lens, catalogue(), p, &error), table);

    LensTable::LensFocus focus;
    ASSERT_TRUE(LensTable::focus(lens, catalogue(), p, &focus, &error)) << error;
    EXPECT_TRUE(focus.clamp.nearFocus);
    EXPECT_EQ(table->sensorZ(), focus.sensorZ);

    // The clamp moves only the focus: the table is the one built at the closest focus itself.
    LensTableParams atClosest = tripletParams();
    atClosest.focusDistanceMm = table->focusClamp().focusDistanceMm;
    const std::shared_ptr<const LensTable> reached = build(lens, atClosest);
    ASSERT_TRUE(reached != nullptr);
    EXPECT_FALSE(reached->focusClamp().clamped());
    EXPECT_EQ(reached->sensorZ(), table->sensorZ());
    EXPECT_EQ(reached->uAxis(), table->uAxis());
    EXPECT_EQ(reached->thinLensRadiusAtInfinityMm(), table->thinLensRadiusAtInfinityMm());
}

TEST(LensTable, FilmbackOffsetTooLargeBuildsAtTheClosestFocus)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = tripletParams();
    p.filmbackOffsetMm = 4. * p.focalLengthMm;
    const LensFocusReach reach = tripletReach(lens, p);
    ASSERT_LT(reach.largestOffsetMm, p.filmbackOffsetMm);

    const std::shared_ptr<const LensTable> table = build(lens, p);
    ASSERT_TRUE(table != nullptr);
    const LensFocusClamp& clamp = table->focusClamp();
    EXPECT_TRUE(clamp.nearFocus);
    EXPECT_FALSE(clamp.sensorInside);
    EXPECT_EQ(reach.largestOffsetMm, clamp.filmbackOffsetMm);
    EXPECT_NEAR(reach.closestFocusMm, clamp.focusDistanceMm, 1e-6 * reach.closestFocusMm);
    EXPECT_GT(table->thinLensRadiusAtInfinityMm(), 0.);
    expectValidKernels(*table);
}

TEST(LensTable, FilmbackOffsetInsideTheLensBuildsWithTheSensorClearOfIt)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = tripletParams();
    p.filmbackOffsetMm = -2. * p.focalLengthMm;
    const LensFocusReach reach = tripletReach(lens, p);
    ASSERT_GT(reach.smallestOffsetMm, p.filmbackOffsetMm);
    EXPECT_LT(reach.smallestOffsetMm, 0.);

    LensTableCache cache(4);
    std::string error;
    const std::shared_ptr<const LensTable> table = cache.get(lens, catalogue(), p, &error);
    ASSERT_NE(table, nullptr) << error;
    const LensFocusClamp& clamp = table->focusClamp();
    EXPECT_TRUE(clamp.sensorInside);
    EXPECT_FALSE(clamp.nearFocus);
    EXPECT_GE(clamp.filmbackOffsetMm, reach.smallestOffsetMm);
    EXPECT_LT(clamp.filmbackOffsetMm, 0.);
    EXPECT_TRUE(std::isfinite(clamp.focusDistanceMm));
    EXPECT_LT(clamp.focusDistanceMm, 0.) << "an offset past infinity is a virtual focus";
    EXPECT_GE(table->sensorZ(), reach.clearZ);
    EXPECT_TRUE(std::isfinite(table->thinLensRadiusAtInfinityMm()));
    EXPECT_LT(table->thinLensRadiusAtInfinityMm(), 0.);
    expectValidKernels(*table);

    LensTable::LensFocus focus;
    ASSERT_TRUE(LensTable::focus(lens, catalogue(), p, &focus, &error)) << error;
    EXPECT_TRUE(focus.clamp.sensorInside);
    EXPECT_EQ(table->sensorZ(), focus.sensorZ);
}

TEST(LensTable, SensorInsideTheLensHoldsAtTheNearestOffsetThatTraces)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = tripletParams();
    p.filmbackOffsetMm = -2. * p.focalLengthMm;
    const LensFocusReach reach = tripletReach(lens, p);
    std::string error;
    LensSensorLimit limit;
    ASSERT_TRUE(LensTable::sensorLimit(lens, catalogue(), p, &limit, &error)) << error;
    ASSERT_TRUE(std::isfinite(limit.insideBelowMm) && std::isfinite(limit.limitMm));
    EXPECT_GE(limit.insideBelowMm, reach.smallestOffsetMm);
    EXPECT_GT(limit.limitMm, limit.insideBelowMm) << "just clear of the last surface the extreme entries do not trace";
    EXPECT_LT(limit.limitMm, 0.);
    EXPECT_GT(limit.traces, 0);

    LensTableParams at = p;
    at.filmbackOffsetMm = limit.limitMm;
    EXPECT_TRUE(LensTable::holdProbesTraceForTests(lens, catalogue(), at, &error)) << error;
    // The bisection ends within 2^-12 of the inside bound of the last offset that failed, and the
    // bound itself failed, or nothing would have been bisected.
    at.filmbackOffsetMm = std::max(limit.insideBelowMm, limit.limitMm - std::ldexp(std::fabs(limit.insideBelowMm), -11));
    EXPECT_FALSE(LensTable::holdProbesTraceForTests(lens, catalogue(), at, &error)) << "offset " << at.filmbackOffsetMm;

    LensTable::LensFocus focus;
    ASSERT_TRUE(LensTable::focus(lens, catalogue(), p, &focus, &error)) << error;
    EXPECT_TRUE(focus.clamp.sensorInside);
    EXPECT_EQ(limit.limitMm, focus.clamp.filmbackOffsetMm);

    // Between the inside bound and the limit the sensor is outside the lens but the table does not
    // trace: held at the limit all the same.
    LensTableParams justPast = p;
    justPast.filmbackOffsetMm = 0.5 * (limit.insideBelowMm + limit.limitMm);
    ASSERT_GT(justPast.filmbackOffsetMm, limit.insideBelowMm);
    ASSERT_TRUE(LensTable::focus(lens, catalogue(), justPast, &focus, &error)) << error;
    EXPECT_TRUE(focus.clamp.sensorInside);
    EXPECT_TRUE(focus.clamp.clamped());
    EXPECT_EQ(limit.limitMm, focus.clamp.filmbackOffsetMm);

    // A known limit is taken as given, not traced again.
    LensTableParams given = p;
    given.sensorLimitMm = justPast.filmbackOffsetMm;
    ASSERT_TRUE(LensTable::focus(lens, catalogue(), given, &focus, &error)) << error;
    EXPECT_TRUE(focus.clamp.sensorInside);
    EXPECT_EQ(justPast.filmbackOffsetMm, focus.clamp.filmbackOffsetMm);
}

// Racking the sensor towards the lens, the focus a build reaches moves one way only and stops at the
// limit: no offset past it focuses anywhere else.
TEST(LensTable, HeldFocusIsMonotoneInTheFilmbackOffset)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = tripletParams();
    p.filmbackOffsetMm = -2. * p.focalLengthMm;
    std::string error;
    LensSensorLimit limit;
    ASSERT_TRUE(LensTable::sensorLimit(lens, catalogue(), p, &limit, &error)) << error;
    ASSERT_GT(limit.limitMm, limit.insideBelowMm);

    LensTableParams q = p;
    q.sensorLimitMm = limit.limitMm;
    q.filmbackOffsetMm = limit.limitMm;
    LensTable::LensFocus atLimit;
    ASSERT_TRUE(LensTable::focus(lens, catalogue(), q, &atLimit, &error)) << error;
    EXPECT_FALSE(atLimit.clamp.sensorInside);

    double previousOffset = std::numeric_limits<double>::infinity();
    double previousFocus = -std::numeric_limits<double>::infinity();
    for (const double offset : { 0.5 * limit.limitMm, 0.99 * limit.limitMm, 1.01 * limit.limitMm, 0.5 * (limit.insideBelowMm + limit.limitMm), limit.insideBelowMm,
                                 2. * limit.insideBelowMm, 4. * p.filmbackOffsetMm }) {
        q.filmbackOffsetMm = offset;
        LensTable::LensFocus focus;
        ASSERT_TRUE(LensTable::focus(lens, catalogue(), q, &focus, &error)) << offset << ": " << error;
        const LensFocusClamp& clamp = focus.clamp;
        EXPECT_EQ(offset < limit.limitMm, clamp.sensorInside) << offset;
        EXPECT_EQ(std::max(offset, limit.limitMm), clamp.filmbackOffsetMm) << offset;
        EXPECT_LE(clamp.filmbackOffsetMm, previousOffset) << offset;
        // A more negative offset focuses a virtual object further behind the lens, nearer the pupil.
        EXPECT_GE(clamp.focusDistanceMm, previousFocus) << offset;
        if (clamp.sensorInside) {
            EXPECT_EQ(atLimit.clamp.focusDistanceMm, clamp.focusDistanceMm) << offset;
            EXPECT_EQ(atLimit.sensorZ, focus.sensorZ) << offset;
        }
        previousOffset = clamp.filmbackOffsetMm;
        previousFocus = clamp.focusDistanceMm;
    }
}

// One limit a lens configuration, whatever the offset or pupil terms, and one bake for every offset
// past it.
TEST(LensTableCache, SensorLimitIsTracedOnceAndSharesOneBake)
{
    const Prescription lens = load(kTriplet);
    LensTableParams p = tripletParams();
    p.filmbackOffsetMm = -2. * p.focalLengthMm;
    LensTableCache cache(4);
    std::string error;
    LensSensorLimit limit;
    LensTableParams outside = p;
    outside.filmbackOffsetMm = -1.;
    ASSERT_TRUE(cache.sensorLimit(lens, catalogue(), outside, &limit, &error)) << error;
    EXPECT_EQ(1, cache.sensorLimitTraceCount());
    LensSensorLimit again;
    ASSERT_TRUE(cache.sensorLimit(lens, catalogue(), p, &again, &error)) << error;
    EXPECT_EQ(limit.limitMm, again.limitMm);
    LensTableParams coma = p;
    coma.terms.coma = 0.5;
    ASSERT_TRUE(cache.sensorLimit(lens, catalogue(), coma, &again, &error)) << error;
    EXPECT_TRUE(cache.knownSensorLimit(lens, catalogue(), coma, &again));
    EXPECT_EQ(1, cache.sensorLimitTraceCount());
    ASSERT_GT(limit.limitMm, limit.insideBelowMm);

    LensTableParams justPast = p;
    justPast.filmbackOffsetMm = 0.5 * (limit.insideBelowMm + limit.limitMm);
    EXPECT_FALSE(bool(cache.peek(lens, catalogue(), justPast)));
    const std::shared_ptr<const LensTable> held = cache.get(lens, catalogue(), justPast, &error);
    ASSERT_NE(held, nullptr) << error;
    EXPECT_EQ(1, cache.buildCount());
    EXPECT_TRUE(held->focusClamp().sensorInside);
    EXPECT_EQ(limit.limitMm, held->focusClamp().filmbackOffsetMm);

    const std::shared_ptr<const LensTable> deeper = cache.get(lens, catalogue(), p, &error);
    ASSERT_NE(deeper, nullptr) << error;
    EXPECT_TRUE(deeper->focusClamp().sensorInside);
    EXPECT_EQ(held->sensorZ(), deeper->sensorZ());
    const std::shared_ptr<const LensTable> peeked = cache.peek(lens, catalogue(), p);
    ASSERT_NE(peeked, nullptr);
    EXPECT_TRUE(peeked->focusClamp().sensorInside);
    LensTableParams atLimit = p;
    atLimit.filmbackOffsetMm = limit.limitMm;
    const std::shared_ptr<const LensTable> unheld = cache.get(lens, catalogue(), atLimit, &error);
    ASSERT_NE(unheld, nullptr) << error;
    EXPECT_FALSE(unheld->focusClamp().sensorInside);
    EXPECT_EQ(1, cache.buildCount()) << "every offset past the limit shares the bake at the limit";
    EXPECT_EQ(1, cache.sensorLimitTraceCount());

    LensTableParams slower = p;
    slower.fNumber = 2. * p.fNumber;
    EXPECT_FALSE(cache.knownSensorLimit(lens, catalogue(), slower, &again));
    ASSERT_TRUE(cache.sensorLimit(lens, catalogue(), slower, &again, &error)) << error;
    EXPECT_EQ(2, cache.sensorLimitTraceCount()) << "the limit is kept by the aperture it probes";
}

TEST(LensTable, FieldCurvatureShiftsTheOffAxisSpotOnly)
{
    const Prescription lens = load(kTriplet);
    const LensTableParams p = tripletParams();
    LensTableParams q = p;
    q.terms.fieldCurvature = 0.05;
    std::shared_ptr<const LensTable> a = tripletTable();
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
    std::shared_ptr<const LensTable> plain = tripletTable();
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
    std::shared_ptr<const LensTable> plain = tripletTable();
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

namespace {

std::shared_ptr<const std::vector<float>>
rampImage(int n)
{
    std::shared_ptr<std::vector<float>> v = std::make_shared<std::vector<float>>((size_t)n * n);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            (*v)[(size_t)y * n + x] = (float)x / (float)(n - 1);
        }
    }

    return v;
}

std::shared_ptr<const std::vector<float>>
constantImage(int n,
              float value)
{
    return std::make_shared<std::vector<float>>((size_t)n * n, value);
}

LensTableParams
phaseParams(const std::shared_ptr<const std::vector<float>>& image,
            double strength)
{
    LensTableParams p = draft();
    p.fNumber = 4.;
    p.fieldRadiusMm = 12.;
    p.terms.phase.strength = strength;
    p.terms.phase.setImage(image, 256, 256, 77);

    return p;
}

std::unique_ptr<Natron::LensTrace::KernelLookup>
lookupAt(const LensTable& table,
         double u,
         double rho,
         double angle)
{
    std::unique_ptr<Natron::LensTrace::KernelLookup> out(new Natron::LensTrace::KernelLookup());
    table.lookupAtAngle(u, rho, 1, angle, out.get());

    return out;
}

} // namespace

TEST(LensTable, FlatPupilPhaseMapBakesTheTableOfNoPhase)
{
    const Prescription lens = load(kTriplet);
    std::shared_ptr<const LensTable> a = tripletTable();
    ASSERT_TRUE(a != nullptr);
    for (float level : { 0.2f, 0.5f, 0.9f }) {
        std::shared_ptr<const LensTable> b = build(lens, phaseParams(constantImage(256, level), 0.4));
        ASSERT_TRUE(b != nullptr);
        EXPECT_FALSE(b->params().terms.phase.active());
        for (double u : { -3., -0.5, 0.5 }) {
            for (double rho : { 0., 0.6, 1. }) {
                const auto x = lookupAt(*a, u, rho, 0.3);
                const auto y = lookupAt(*b, u, rho, 0.3);
                ASSERT_EQ(x->useMesh, y->useMesh);
                EXPECT_FALSE(y->useSlope);
                ASSERT_EQ(x->meshSize, y->meshSize);
                EXPECT_TRUE(std::memcmp(x->mesh, y->mesh, sizeof(float) * 2 * x->meshSize * x->meshSize) == 0);
            }
        }
    }
}

TEST(LensTable, PupilPhaseMeanIsTakenOverTheStopDisc)
{
    const int n = 101;
    std::shared_ptr<std::vector<float>> image = std::make_shared<std::vector<float>>((size_t)n * n, 0.9f);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const double px = 2. * x / (n - 1) - 1., py = 2. * y / (n - 1) - 1.;
            if (px * px + py * py > 1.05 * 1.05) {
                (*image)[(size_t)y * n + x] = 0.f;
            }
        }
    }
    Natron::Optics::PupilPhase phase;
    phase.strength = 0.3;
    phase.setImage(image, n, n, 3);
    EXPECT_NEAR(phase.mean, 0.9, 1e-6);
    EXPECT_NEAR(phase.deltaZ(0., 0.), 0., 1e-6);

    // At twice the size the stop reads only the middle of the image.
    std::shared_ptr<std::vector<float>> framed = std::make_shared<std::vector<float>>((size_t)n * n, 1.f);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const double px = 2. * x / (n - 1) - 1., py = 2. * y / (n - 1) - 1.;
            if (std::max(std::fabs(px), std::fabs(py)) < 0.6) {
                (*framed)[(size_t)y * n + x] = 0.2f;
            }
        }
    }
    Natron::Optics::PupilPhase half;
    half.strength = 0.3;
    half.size = 2.;
    half.setImage(framed, n, n, 4);
    EXPECT_NEAR(half.mean, 0.2, 1e-6);

    // A wide image fits by its width and holds its top and bottom rows past them: the stop's disc
    // reads a left half of 0 and a right half of 1.
    const int w = 64, h = 16;
    std::shared_ptr<std::vector<float>> wide = std::make_shared<std::vector<float>>((size_t)w * h, 0.f);
    for (int y = 0; y < h; ++y) {
        for (int x = w / 2; x < w; ++x) {
            (*wide)[(size_t)y * w + x] = 1.f;
        }
    }
    Natron::Optics::PupilPhase held;
    held.strength = 0.3;
    held.setImage(wide, w, h, 5);
    EXPECT_NEAR(held.mean, 0.5, 1e-3);
    EXPECT_NEAR(held.sample(-0.9, 0.9), 0., 1e-9);
    EXPECT_NEAR(held.sample(0.9, -0.9), 1., 1e-9);
}

// The landing is linear in the sensor travel, so a left-to-right ramp moves the vertices of the left
// and right of the stop opposite ways, by an amount that scales with the strength, and leaves the
// chief ray's vertex where the chief ray lands.
TEST(LensTable, PupilPhaseRampMovesTheMeshLinearlyWithStrength)
{
    const Prescription lens = load(kTriplet);
    std::shared_ptr<const LensTable> base = tripletTable();
    std::shared_ptr<const LensTable> one = build(lens, phaseParams(rampImage(256), 0.2));
    std::shared_ptr<const LensTable> two = build(lens, phaseParams(rampImage(256), 0.4));
    ASSERT_TRUE(base != nullptr);
    ASSERT_TRUE(one != nullptr);
    ASSERT_TRUE(two != nullptr);
    for (double angle : { 0., 0.7 }) {
        const auto b = lookupAt(*base, 0.5, 0.5, angle);
        const auto p1 = lookupAt(*one, 0.5, 0.5, angle);
        const auto p2 = lookupAt(*two, 0.5, 0.5, angle);
        ASSERT_TRUE(b->useMesh && p1->useMesh && p2->useMesh);
        const int n = b->meshSize;
        const int mid = n / 2;
        double centre = 0., left = 0., right = 0., biggest = 0.;
        for (int k = 0; k < 2; ++k) {
            const size_t i = 2 * ((size_t)mid * n + mid) + k;
            centre += std::fabs(p1->mesh[i] - b->mesh[i]);
        }
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < n; ++i) {
                const size_t v = 2 * ((size_t)j * n + i);
                if (!std::isfinite(b->mesh[v]) || !std::isfinite(p1->mesh[v]) || !std::isfinite(p2->mesh[v])) {
                    continue;
                }
                const double d1 = std::hypot(p1->mesh[v] - b->mesh[v], p1->mesh[v + 1] - b->mesh[v + 1]);
                const double d2 = std::hypot(p2->mesh[v] - b->mesh[v], p2->mesh[v + 1] - b->mesh[v + 1]);
                EXPECT_NEAR(d2, 2. * d1, 1e-4 * std::max(1., d2));
                biggest = std::max(biggest, d1);
                if ((j == mid) && (i == 0)) {
                    left = d1;
                }
                if ((j == mid) && (i == n - 1)) {
                    right = d1;
                }
            }
        }
        EXPECT_LT(centre, 1e-5);
        EXPECT_GT(biggest, 1e-6);
        EXPECT_GT(left + right, 1e-6);
    }
}

namespace {

// The Double-Gauss's Draft table, lobes of count m at angle on the sensor, mm at the iris edge.
LensTableParams
lobedParams(double lobes,
            int m,
            double angle)
{
    LensTableParams p = draft();
    p.focalLengthMm = 50.;
    p.fNumber = 2.;
    p.focusDistanceMm = 5000.;
    p.fieldRadiusMm = 20.;
    p.terms.lobes = lobes;
    p.terms.lobeCount = m;
    p.terms.lobePower = 3.;
    p.terms.lobeAngle = angle;

    return p;
}

Prescription
doubleGauss()
{
    Prescription lens;
    std::string error;
    EXPECT_TRUE(LensDatabase::shared().prescription("Classic Designs/dgauss50", &lens, &error)) << error;

    return lens;
}

// The root mean square of a's mesh less b's over the vertices both have.
double
meshRms(const KernelLookup& a,
        const KernelLookup& b)
{
    double sum = 0.;
    int n = 0;
    for (int i = 0; i < 2 * a.meshSize * a.meshSize; ++i) {
        if (std::isnan(a.mesh[i]) || std::isnan(b.mesh[i])) {
            continue;
        }
        sum += (a.mesh[i] - b.mesh[i]) * (a.mesh[i] - b.mesh[i]);
        ++n;
    }

    return n > 0 ? std::sqrt(sum / n) : 0.;
}

// The Double-Gauss's radial table of lobedParams(lobes, m, 0), baked once for the cases that share
// it: lobeAngle and lobesFaceCenter act at lookup only, so withLookupTerms() gives every other
// angle without another bake of seconds.
std::shared_ptr<const LensTable>
doubleGaussTable(double lobes,
                 int m)
{
    static std::vector<std::pair<std::pair<double, int>, std::shared_ptr<const LensTable>>> baked;
    const std::pair<double, int> key(lobes, m);
    for (const auto& entry : baked) {
        if (entry.first == key) {
            return entry.second;
        }
    }
    const std::shared_ptr<const LensTable> table = build(doubleGauss(), lobedParams(lobes, m, 0.));
    baked.push_back(std::make_pair(key, table));

    return table;
}

// Lobes of 0 bake the same table whatever their count.
std::shared_ptr<const LensTable>
doubleGaussPlain()
{
    return doubleGaussTable(0., 3);
}

} // namespace

// A lookup mixes the lobes from tables baked at two angles; it has to give the spot a table traced
// with the lobes at the lookup's own angle has, up to the lobes' small second-order part.
TEST(LensTable, CompositeLobesMatchATableTracedAtTheirAngle)
{
    const Prescription lens = doubleGauss();
    const double rho = 0.6;
    for (int m : { 3, 4 }) {
        const double angle = 0.4, field = 1.;
        std::string error;
        const std::shared_ptr<const LensTable> mixed = LensTable::withLookupTerms(doubleGaussTable(0.05, m), lobedParams(0.05, m, angle).terms);
        const std::shared_ptr<const LensTable> plain = doubleGaussPlain();
        // The radial lookups place the lobes in the field direction's frame.
        const std::shared_ptr<const LensTable> lone = LensTable::buildTraced(lens, catalogue(), lobedParams(0.05, m, angle - field), &error);
        const std::shared_ptr<const LensTable> atZero = LensTable::buildTraced(lens, catalogue(), lobedParams(0.05, m, 0.), &error);
        ASSERT_TRUE(mixed != nullptr && plain != nullptr && lone != nullptr && atZero != nullptr) << error;
        ASSERT_TRUE(mixed->lobePattern(0) != nullptr && mixed->lobePattern(1) != nullptr);
        EXPECT_TRUE(lone->lobePattern(0) == nullptr);

        std::unique_ptr<KernelLookup> a(new KernelLookup()), b(new KernelLookup()), c(new KernelLookup());
        for (double u : { -0.5, 0.5 }) {
            mixed->lookupAtAngle(u, rho, 1, field, a.get());
            lone->lookupAtAngle(u, rho, 1, field, b.get());
            plain->lookupAtAngle(u, rho, 1, field, c.get());
            ASSERT_TRUE(a->useMesh && b->useMesh && c->useMesh);
            const double lobed = meshRms(*b, *c);
            EXPECT_GT(lobed, 1e-3) << m << " lobes, u " << u << ": the lobes move the spot";
            EXPECT_LT(meshRms(*a, *b), 0.05 * lobed) << m << " lobes, u " << u;

            // Where the lobes sit at the baked angle 0 in the field direction's frame the mix is that
            // table.
            mixed->lookupAtAngle(u, rho, 1, angle, a.get());
            atZero->lookupAtAngle(u, rho, 1, angle, b.get());
            EXPECT_LT(meshRms(*a, *b), 1e-6) << m << " lobes, u " << u;
        }
    }
}

// The 2D grid's entries each hold the lobes in their own frame, so a lookup between them adds each
// entry's lobes before turning it into the lookup's frame; the lobes then agree with the radial
// table's, which needs no turn, in every quadrant, mirrored or not.
TEST(LensTableGridLobes, GridLobesMatchTheRadialTablesInEveryQuadrant)
{
    const Prescription lens = doubleGauss();
    const double pi = 3.14159265358979323846;
    LensTableParams gridParams = lobedParams(0.05, 3, 0.3);
    gridParams.fieldGrid = true;
    LensTableParams plainGridParams = lobedParams(0., 3, 0.);
    plainGridParams.fieldGrid = true;
    const std::shared_ptr<const LensTable> radial = LensTable::withLookupTerms(doubleGaussTable(0.05, 3), lobedParams(0.05, 3, 0.3).terms);
    const std::shared_ptr<const LensTable> radialPlain = doubleGaussPlain();
    const std::shared_ptr<const LensTable> grid = build(lens, gridParams);
    const std::shared_ptr<const LensTable> gridPlain = build(lens, plainGridParams);
    ASSERT_TRUE(radial != nullptr && radialPlain != nullptr && grid != nullptr && gridPlain != nullptr);
    ASSERT_TRUE(grid->fieldGrid());

    std::unique_ptr<KernelLookup> g(new KernelLookup()), g0(new KernelLookup()), r(new KernelLookup()), r0(new KernelLookup());
    for (double u : { -0.5, 0.5 }) {
        for (double degrees : { 10., 25., 40., 70., 130., 200., 250., 300. }) {
            const double angle = degrees * pi / 180., rho = 0.63;
            grid->lookup(u, rho * std::cos(angle), rho * std::sin(angle), 1, g.get());
            gridPlain->lookup(u, rho * std::cos(angle), rho * std::sin(angle), 1, g0.get());
            radial->lookupAtAngle(u, rho, 1, angle, r.get());
            radialPlain->lookupAtAngle(u, rho, 1, angle, r0.get());
            ASSERT_TRUE(g->useMesh && g0->useMesh && r->useMesh && r0->useMesh);
            double apart = 0., lobed = 0.;
            int n = 0;
            for (int i = 0; i < 2 * g->meshSize * g->meshSize; ++i) {
                if (std::isnan(g->mesh[i]) || std::isnan(g0->mesh[i]) || std::isnan(r->mesh[i]) || std::isnan(r0->mesh[i])) {
                    continue;
                }
                const double gridLobes = g->mesh[i] - g0->mesh[i], radialLobes = r->mesh[i] - r0->mesh[i];
                apart += (gridLobes - radialLobes) * (gridLobes - radialLobes);
                lobed += radialLobes * radialLobes;
                ++n;
            }
            ASSERT_GT(n, 0);
            EXPECT_GT(std::sqrt(lobed / n), 1e-3);
            EXPECT_LT(std::sqrt(apart / lobed), 0.08) << "u " << u << " at " << degrees << " degrees";
        }
    }
}

// Lobes Face Center blends the patterns in their m-fold phase, so a lookup's lobes do not jump at any
// field angle; the earlier shortest turn did, where it wrapped.
TEST(LensTable, FacingLobesAreContinuousAcrossTheFieldAngle)
{
    LensTableParams p = lobedParams(0.05, 3, 0.);
    p.terms.lobesFaceCenter = true;
    const std::shared_ptr<const LensTable> table = LensTable::withLookupTerms(doubleGaussTable(0.05, 3), p.terms);
    ASSERT_TRUE(table != nullptr);
    std::unique_ptr<KernelLookup> a(new KernelLookup()), b(new KernelLookup());
    const double rho = 0.5, eps = 1e-4;
    const double pi = 3.14159265358979323846;
    for (double seam : { 0., 2. * pi / 3., -2. * pi / 3. }) {
        table->lookupAtAngle(-0.5, rho, 1, seam - eps, a.get());
        table->lookupAtAngle(-0.5, rho, 1, seam + eps, b.get());
        const double jump = meshRms(*a, *b);
        table->lookupAtAngle(-0.5, rho, 1, seam + 0.2, b.get());
        const double scale = meshRms(*a, *b);
        EXPECT_GT(scale, 1e-3);
        EXPECT_LT(jump, 0.05 * scale) << "field angle " << seam;
    }
}

// Lobes at an odd angle make a radial table's bundles lopsided in y, but its kernels keep the spot's
// shift and centroid along the field direction only, as a lens without lobes does.
TEST(LensTable, OddLobesLeaveARadialTableWithoutASagittalShift)
{
    std::string error;
    const std::shared_ptr<const LensTable> table = LensTable::buildTraced(doubleGauss(), catalogue(), lobedParams(0.05, 3, 0.4), &error);
    ASSERT_TRUE(table != nullptr) << error;
    ASSERT_FALSE(table->fieldGrid());
    TracedKernel k;
    int valid = 0;
    for (double u : { -0.5, 0.5 }) {
        for (double rho : { 0.3, 0.6, 0.9 }) {
            table->kernel(u, rho, 1, &k);
            if (!k.valid) {
                continue;
            }
            ++valid;
            EXPECT_EQ(0., k.shiftY) << "u " << u << ", rho " << rho;
            EXPECT_EQ(0., k.centroidY) << "u " << u << ", rho " << rho;
        }
    }
    EXPECT_GT(valid, 0);
}

// A lookup moves each vertex by the image's sensor travel at its stop point times its ray's slope;
// tracing every ray to the moved sensor plane has to land them in the same places, over the stop's
// disc, where the kernel's light is. The ramp is smooth, so nothing but the bake's interpolation sets
// them apart.
TEST(LensTable, PupilPhaseMovesTheMeshAsATraceToTheMovedSensorDoes)
{
    const Prescription lens = doubleGauss();
    LensTableParams plain = lobedParams(0., 3, 0.);
    LensTableParams phased = plain;
    phased.terms.phase.strength = 0.2;
    phased.terms.phase.setImage(rampImage(256), 256, 256, 9);
    std::string error;
    const std::shared_ptr<const LensTable> base = doubleGaussPlain();
    const std::shared_ptr<const LensTable> moved = build(lens, phased);
    const std::shared_ptr<const LensTable> traced = LensTable::buildTraced(lens, catalogue(), phased, &error, true);
    ASSERT_TRUE(base != nullptr && moved != nullptr && traced != nullptr) << error;

    std::unique_ptr<KernelLookup> b(new KernelLookup()), m(new KernelLookup()), t(new KernelLookup());
    for (double u : { -0.5, 0.5 }) {
        for (double rho : { 0., 0.3, 0.6, 0.95 }) {
            base->lookupAtAngle(u, rho, 1, 0., b.get());
            moved->lookupAtAngle(u, rho, 1, 0., m.get());
            traced->lookupAtAngle(u, rho, 1, 0., t.get());
            ASSERT_TRUE(b->useMesh && m->useMesh && t->useMesh);
            ASSERT_TRUE(m->useSlope);
            EXPECT_FALSE(t->useSlope);
            ASSERT_EQ(b->meshSize, t->meshSize);
            const int n = b->meshSize;
            double largest = 0., worst = 0., apart = 0., travel = 0.;
            int count = 0;
            for (int j = 0; j < n; ++j) {
                for (int i = 0; i < n; ++i) {
                    const double x = -1. + 2. * i / (n - 1), y = -1. + 2. * j / (n - 1);
                    const size_t v = 2 * ((size_t)j * n + i);
                    if ((x * x + y * y > 1.) || std::isnan(b->mesh[v]) || std::isnan(m->mesh[v]) || std::isnan(t->mesh[v])) {
                        continue;
                    }
                    ++count;
                    for (int k = 0; k < 2; ++k) {
                        const double byTrace = t->mesh[v + k] - b->mesh[v + k];
                        const double d = (m->mesh[v + k] - b->mesh[v + k]) - byTrace;
                        largest = std::max(largest, std::fabs(byTrace));
                        worst = std::max(worst, std::fabs(d));
                        apart += d * d;
                        travel += byTrace * byTrace;
                    }
                }
            }
            ASSERT_GT(count, 100);
            EXPECT_GT(largest, 0.1) << "u " << u << ", rho " << rho;
            EXPECT_LT(std::sqrt(apart / travel), 0.01) << "u " << u << ", rho " << rho;
            EXPECT_LT(worst, 0.025 * largest) << "u " << u << ", rho " << rho;
        }
    }
}

// Two bakes whose field radii differ by rounding only: every lookup has to agree, or the aimed
// search's stopping test is deciding on the rounding.
TEST(LensTableFieldGrid, RoundingOnlyDifferenceInFieldRadiusBakesTheSameAnamorphicTable)
{
    const Prescription lens = load(kAnamorphic);
    LensTableParams p = draft();
    p.fNumber = 8.;
    p.frontFootprint = true;
    p.fieldRadiusMm = 4.;
    const std::shared_ptr<const LensTable> a = build(lens, p);
    p.fieldRadiusMm = 4. * (1. + 1e-12);
    const std::shared_ptr<const LensTable> b = build(lens, p);
    ASSERT_TRUE(a != nullptr);
    ASSERT_TRUE(b != nullptr);

    const double field[] = { 0., 0.3, 0.5, 0.75, 1., -0.5, -1. };
    long compared = 0, validDiffers = 0, nanDiffers = 0, meshApart = 0, footprintApart = 0;
    double worstMesh = 0., worstFootprint = 0.;
    for (double u : a->uAxis()) {
        for (double x : field) {
            for (double y : field) {
                TracedKernel ka, kb;
                a->kernel(u, x, y, 1, &ka);
                b->kernel(u, x, y, 1, &kb);
                if (ka.valid != kb.valid) {
                    ++validDiffers;
                    continue;
                }
                if (!ka.valid) {
                    continue;
                }
                double extent = 0.;
                for (float m : ka.mesh) {
                    if (std::isfinite(m)) {
                        extent = std::max(extent, (double)std::fabs(m));
                    }
                }
                if (ka.mesh.size() != kb.mesh.size() || ka.footprint.size() != kb.footprint.size()) {
                    ++nanDiffers;
                    continue;
                }
                for (size_t i = 0; i < ka.mesh.size(); ++i) {
                    if (std::isnan(ka.mesh[i]) != std::isnan(kb.mesh[i])) {
                        ++nanDiffers;
                    } else if (std::isfinite(ka.mesh[i]) && std::isfinite(kb.mesh[i])) {
                        const double d = std::fabs(ka.mesh[i] - kb.mesh[i]) / extent;
                        worstMesh = std::max(worstMesh, d);
                        meshApart += d > 1e-3;
                        ++compared;
                    }
                }
                for (size_t i = 0; i < ka.footprint.size(); ++i) {
                    if (std::isnan(ka.footprint[i]) != std::isnan(kb.footprint[i])) {
                        ++nanDiffers;
                    } else if (std::isfinite(ka.footprint[i]) && std::isfinite(kb.footprint[i])) {
                        const double d = std::fabs(ka.footprint[i] - kb.footprint[i]);
                        worstFootprint = std::max(worstFootprint, d);
                        footprintApart += d > 0.02;
                        ++compared;
                    }
                }
            }
        }
    }
    EXPECT_GT(compared, 10000);
    EXPECT_EQ(validDiffers, 0) << "kernels valid in one bake only";
    EXPECT_EQ(nanDiffers, 0) << "vertices missing in one bake only";
    EXPECT_EQ(meshApart, 0) << "worst mesh difference " << worstMesh << " of the extent";
    EXPECT_EQ(footprintApart, 0) << "worst footprint difference " << worstFootprint;
}

namespace {

struct AnamorphicCase {
    Prescription lens;
    LensTableParams p;
    // The field radius every point must be found within.
    double circleMm = 0.;
};

AnamorphicCase
anamorphicFixture()
{
    AnamorphicCase c;
    c.lens = load(kAnamorphic);
    c.p = draft();
    c.p.spotMeshes = false;
    c.p.fNumber = 8.;
    c.p.fieldRadiusMm = 4.;
    c.circleMm = 4.;

    return c;
}

// On a film back wider than the lens's image circle.
AnamorphicCase
wideFilmBack()
{
    AnamorphicCase c;
    LensDatabase& database = LensDatabase::shared();
    const char* const id = "Venus Laowa/nanomorph-35mm-t2.4";
    std::string error;
    EXPECT_TRUE(database.prescription(id, &c.lens, &error)) << error;
    const LensInfo* info = database.find(id);
    EXPECT_TRUE(info != nullptr);
    c.p = draft();
    c.p.spotMeshes = false;
    c.p.fieldRadiusMm = 20.65;
    if (info) {
        c.p.focalLengthMm = info->statedFocalLength;
        c.p.fNumber = info->statedFNumber;
        c.circleMm = 0.5 * info->imageCircle;
    }

    return c;
}

// The build's tasks once it has searched for the chief rays off the axes. Nothing is baked: a whole
// table of these lenses takes minutes in a debug build.
std::vector<LensGridJob::Task>
searchedPoints(const Prescription& lens,
               const LensTableParams& p,
               LensGridJob* job)
{
    std::atomic<bool> stop(false);
    std::string error;
    const auto keepJob = [&](const LensGridJob& searched, std::vector<LensGridPoint>*, const std::function<bool()>&) {
        *job = searched;
        stop = true;

        return false;
    };
    EXPECT_TRUE(LensTable::build(lens, catalogue(), p, &error, [&]() { return stop.load(); }, keepJob) == nullptr);
    std::vector<LensGridJob::Task> points;
    for (const LensGridJob::Task& t : job->tasks) {
        if (!t.symmetric) {
            points.push_back(t);
        }
    }

    return points;
}

std::string
nameOf(const LensGridJob::Task& t)
{
    return "u " + std::to_string(t.u) + ", " + std::to_string(t.heightMm * t.cosine) + ", " + std::to_string(t.heightMm * t.sine) + " mm";
}

// Every point inside the image circle is found, each found ray crosses the stop's centre and lands on
// its field position, and no point costs more than 2,000 rays, found or not.
void
expectChiefRays(const AnamorphicCase& c)
{
    LensGridJob job;
    const std::vector<LensGridJob::Task> points = searchedPoints(c.lens, c.p, &job);
    ASSERT_GT(points.size(), 500u);

    LensTable::LensFocus focus;
    std::string error;
    ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), c.p, &focus, &error)) << error;
    TraceSystem system(focus.lens, catalogue(), c.p.glassVendor, c.p.abbeOffset, { c.p.wavelengthNm[1] });
    system.setImagePlaneZ(focus.sensorZ);

    int inside = 0, notFound = 0, mostRays = 0;
    double worstStop = 0., worstLanding = 0.;
    for (const LensGridJob::Task& t : points) {
        EXPECT_TRUE(t.chiefRays > 0 || !t.chiefFound) << nameOf(t);
        mostRays = std::max(mostRays, t.chiefRays);
        const bool within = t.heightMm <= c.circleMm * (1. + 1e-9);
        inside += within;
        if (!t.chiefFound) {
            ++notFound;
            EXPECT_FALSE(within) << nameOf(t);
            continue;
        }
        const double objectZ = job.entrancePupilZ - job.focusDistanceMm / (1. - t.u);
        Ray ray;
        ray.position = Vec3 { t.cosine * t.objectX - t.sine * t.objectY, t.sine * t.objectX + t.cosine * t.objectY, objectZ };
        const double frontX = t.cosine * t.frontX - t.sine * t.frontY, frontY = t.sine * t.frontX + t.cosine * t.frontY;
        ray.direction = Vec3 { frontX - ray.position.x, frontY - ray.position.y, -objectZ };
        const TraceResult r = system.traceSequential(ray, 0);
        ASSERT_TRUE(r.valid) << nameOf(t);
        worstStop = std::max(worstStop, job.stopRadius * std::hypot(r.stopX, r.stopY));
        worstLanding = std::max(worstLanding, std::hypot(r.ray.position.x - t.cosine * t.heightMm, r.ray.position.y - t.sine * t.heightMm));
    }
    EXPECT_GT(inside, 100);
    EXPECT_GT(notFound, 0);
    EXPECT_LE(worstStop, 2e-6);
    EXPECT_LE(worstLanding, 2e-6);
    EXPECT_LE(mostRays, 2000);
}

// The points inside the image circle found under one set of parameters and not under the other.
int
foundOnce(const AnamorphicCase& c,
          const LensTableParams& other)
{
    LensGridJob jobA, jobB;
    const std::vector<LensGridJob::Task> a = searchedPoints(c.lens, c.p, &jobA), b = searchedPoints(c.lens, other, &jobB);
    EXPECT_GT(a.size(), 500u);
    EXPECT_EQ(a.size(), b.size());
    int differ = 0;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        differ += a[i].heightMm <= c.circleMm * (1. + 1e-9) && a[i].chiefFound != b[i].chiefFound;
    }

    return differ;
}

// The mean squared distance from the axis at sensorZ of the rays AxialSpot keeps, each traced to it.
double
tracedMeanSquare(const TraceSystem& system,
                 int wavelength,
                 double objectZ,
                 double pupilZ,
                 double halfWidth,
                 double sensorZ)
{
    double sum = 0.;
    int n = 0;
    for (int gy = 0; gy < 24; ++gy) {
        for (int gx = 0; gx < 24; ++gx) {
            const Vec3 to { halfWidth * (2. * (gx + 0.5) / 24 - 1.), halfWidth * (2. * (gy + 0.5) / 24 - 1.), pupilZ - objectZ };
            const double length = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
            const TraceResult r = system.traceSequential(Ray { Vec3 { 0., 0., objectZ }, Vec3 { to.x / length, to.y / length, to.z / length } }, wavelength);
            if (!r.valid || r.ray.direction.z <= 1e-12 || r.vignettedBy || r.stopX * r.stopX + r.stopY * r.stopY > 1.) {
                continue;
            }
            const double t = (sensorZ - r.ray.position.z) / r.ray.direction.z;
            const double x = r.ray.position.x + t * r.ray.direction.x, y = r.ray.position.y + t * r.ray.direction.y;
            sum += x * x + y * y;
            ++n;
        }
    }

    return n > 4 ? sum / n : std::numeric_limits<double>::infinity();
}

} // namespace

TEST(LensTable, TheFocusSpotIsTheTracedOneAtEverySensorPlane)
{
    AnamorphicCase triplet;
    triplet.lens = load(kTriplet);
    triplet.p = tripletParams();
    for (const AnamorphicCase& c : { triplet, anamorphicFixture(), wideFilmBack() }) {
        LensTable::LensFocus focus;
        std::string error;
        ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), c.p, &focus, &error)) << error;
        TraceSystem system(focus.lens, catalogue(), c.p.glassVendor, c.p.abbeOffset, { c.p.wavelengthNm[0], c.p.wavelengthNm[1] });
        system.setImagePlaneZ(focus.sensorZ);
        LensGridJob job;
        searchedPoints(c.lens, c.p, &job);
        const double objectZ = job.entrancePupilZ - job.focusDistanceMm, halfWidth = 1.25 * c.p.focalLengthMm / (2. * c.p.fNumber);
        const AxialSpot spot(system, 1, objectZ, job.entrancePupilZ, halfWidth);
        EXPECT_GT(spot.rays.size(), 100u);
        for (int i = -20; i <= 20; ++i) {
            const double z = focus.sensorZ + 0.01 * i * i * i;
            EXPECT_EQ(tracedMeanSquare(system, 1, objectZ, job.entrancePupilZ, halfWidth, z), spot.meanSquare(z)) << "at " << z;
        }
        EXPECT_LE(spot.meanSquare(focus.sensorZ), spot.meanSquare(focus.sensorZ + 0.01));
        EXPECT_LE(spot.meanSquare(focus.sensorZ), spot.meanSquare(focus.sensorZ - 0.01));
        EXPECT_TRUE(std::isinf(AxialSpot(system, 1, objectZ, job.entrancePupilZ, 1e3 * halfWidth).meanSquare(focus.sensorZ)));
    }
}

namespace {

// z of the best foci in x and in y alone of the axial object distanceMm in front of lens's entrance
// pupil, in green over the stop: where the rays' mean squared x, or y, is least. A negative distance
// is a virtual object, which the rays converge towards.
void
meridianFoci(const Prescription& lens,
             const LensTableParams& p,
             double distanceMm,
             double* xZ,
             double* yZ)
{
    const TraceSystem system(lens, catalogue(), p.glassVendor, p.abbeOffset, { p.wavelengthNm[1] });
    std::vector<double> ior;
    for (size_t i = 0; i < lens.surfaces.size(); ++i) {
        ior.push_back(system.ior((int)i, 0));
    }
    ParaxialFacts facts;
    std::string error;
    ASSERT_TRUE(paraxialFacts(lens, &facts, &error, ior)) << error;
    const double pupilZ = facts.entrancePupilZ, objectZ = pupilZ - distanceMm;
    const double halfWidth = 1.25 * p.focalLengthMm / (2. * p.fNumber);
    const double startZ = std::min(0., pupilZ) - 2. * halfWidth - 1.;
    double axX = 0., bbX = 0., axY = 0., bbY = 0.;
    int n = 0;
    for (int gy = 0; gy < 24; ++gy) {
        for (int gx = 0; gx < 24; ++gx) {
            const Vec3 pupil { halfWidth * (2. * (gx + 0.5) / 24 - 1.), halfWidth * (2. * (gy + 0.5) / 24 - 1.), pupilZ };
            Vec3 d = (distanceMm > 0.) ? Vec3 { pupil.x, pupil.y, pupilZ - objectZ } : Vec3 { -pupil.x, -pupil.y, objectZ - pupilZ };
            const double length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            d = Vec3 { d.x / length, d.y / length, d.z / length };
            const double back = (pupilZ - startZ) / d.z;
            const Vec3 from = (distanceMm > 0.) ? Vec3 { 0., 0., objectZ } : Vec3 { pupil.x - back * d.x, pupil.y - back * d.y, startZ };
            const TraceResult r = system.traceSequential(Ray { from, d }, 0);
            if (!r.valid || r.ray.direction.z <= 1e-12 || r.vignettedBy || r.stopX * r.stopX + r.stopY * r.stopY > 1.) {
                continue;
            }
            // Along the exit ray x = a + b z: the mean of x^2 is least at z = -sum(a b) / sum(b^2).
            const double bX = r.ray.direction.x / r.ray.direction.z, bY = r.ray.direction.y / r.ray.direction.z;
            axX += (r.ray.position.x - r.ray.position.z * bX) * bX;
            bbX += bX * bX;
            axY += (r.ray.position.y - r.ray.position.z * bY) * bY;
            bbY += bY * bY;
            ++n;
        }
    }
    ASSERT_GT(n, 100);
    *xZ = -axX / bbX;
    *yZ = -axY / bbY;
}

// The anamorphic fixture's front group's air gap, scaled with the lens.
const int kFixtureFrontGap = 2;

} // namespace

// The fixture's front group focuses by its air gap, closing it to focus nearer, so its x-z and y-z
// best foci meet away from the 5 m it is designed for, with the sensor at them; a repeat solve is
// exact. Stopped down, as the fixture's x-z and y-z aberrations part its foci by about 0.09 mm at
// f/8 even at 5 m; at f/8 the front group keeps that split as it is.
TEST(LensTable, AnamorphicFrontGroupFocusMeetsXAndY)
{
    const AnamorphicCase c = anamorphicFixture();
    double designSplit = 0.;
    {
        LensTableParams p = c.p;
        p.focusDistanceMm = 5000.;
        LensTable::LensFocus focus;
        std::string error;
        ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), p, &focus, &error)) << error;
        double xZ = 0., yZ = 0.;
        meridianFoci(focus.lens, p, 5000., &xZ, &yZ);
        designSplit = yZ - xZ;
    }
    double previousSpacing = 0.;
    for (const double S : { 2000., 12000. }) {
        LensTableParams wide = c.p;
        wide.focusDistanceMm = S;
        LensTable::LensFocus wideFocus;
        std::string error;
        ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), wide, &wideFocus, &error)) << error;
        double wideX = 0., wideY = 0.;
        meridianFoci(wideFocus.lens, wide, S, &wideX, &wideY);
        EXPECT_NEAR(designSplit, wideY - wideX, 0.01) << S;

        LensTableParams p = c.p;
        p.fNumber = 32.;
        p.focusDistanceMm = S;
        LensTable::LensFocus focus, again;
        ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), p, &focus, &error)) << error;
        EXPECT_FALSE(focus.clamp.clamped()) << S;
        double xZ = 0., yZ = 0.;
        meridianFoci(focus.lens, p, S, &xZ, &yZ);
        EXPECT_LT(std::fabs(xZ - yZ), 0.02) << S;
        EXPECT_NEAR(0.5 * (xZ + yZ), focus.sensorZ, 0.02) << S;
        const double spacing = focus.lens.surfaces[kFixtureFrontGap].spacing;
        EXPECT_GT(spacing, previousSpacing + 1.) << S;
        previousSpacing = spacing;

        ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), p, &again, &error)) << error;
        EXPECT_EQ(focus.sensorZ, again.sensorZ) << S;
        EXPECT_EQ(spacing, again.lens.surfaces[kFixtureFrontGap].spacing) << S;
    }
}

// By a Filmback Offset the sensor stays behind the back group while the front group's gap moves, so
// the x-z and y-z foci meet at the distance each offset reaches, near, far or past infinity, and
// that distance moves one way as the offset grows. Stopped down, as above.
TEST(LensTable, AnamorphicFilmbackOffsetMeetsXAndY)
{
    AnamorphicCase c = anamorphicFixture();
    c.p.fNumber = 32.;
    LensFocusReach reach;
    std::string error;
    ASSERT_TRUE(LensTable::focusReach(c.lens, catalogue(), c.p, &reach, &error)) << error;
    const double f2 = c.p.focalLengthMm * c.p.focalLengthMm;
    double previousVergence = -std::numeric_limits<double>::infinity();
    for (const double offset : { -0.5, f2 / (12000. - reach.pupilToFrontFocusMm), f2 / (2000. - reach.pupilToFrontFocusMm) }) {
        LensTableParams p = c.p;
        p.filmbackOffsetMm = offset;
        p.sensorLimitMm = -std::numeric_limits<double>::infinity();
        LensTable::LensFocus focus;
        ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), p, &focus, &error)) << offset << ": " << error;
        EXPECT_FALSE(focus.clamp.clamped()) << offset;
        EXPECT_EQ(offset, focus.clamp.filmbackOffsetMm);
        const double S = focus.clamp.focusDistanceMm;
        ASSERT_TRUE(std::isfinite(S)) << offset;
        EXPECT_EQ(offset < 0., S < 0.) << offset;
        double xZ = 0., yZ = 0.;
        meridianFoci(focus.lens, p, S, &xZ, &yZ);
        EXPECT_LT(std::fabs(xZ - yZ), 0.02) << offset;
        EXPECT_NEAR(0.5 * (xZ + yZ), focus.sensorZ, 0.02) << offset;
        EXPECT_GT(1. / S, previousVergence) << offset;
        previousVergence = 1. / S;
    }
}

// Near the smallest Filmback Offset that moves the front group off its focus for infinity, the split
// at the infinity spacing crosses the one focusFrontGroup() keeps the spacing under. Solving the gap
// and the held object in turn could alternate there between the kept spacing and the moved one and
// never settle; every offset around that edge must solve with x and y together.
TEST(LensTable, AnamorphicFilmbackOffsetSolvesWhereTheGroupFirstMoves)
{
    AnamorphicCase c = anamorphicFixture();
    c.p.fNumber = 32.;
    c.p.sensorLimitMm = -std::numeric_limits<double>::infinity();
    LensFocusReach reach;
    std::string error;
    ASSERT_TRUE(LensTable::focusReach(c.lens, catalogue(), c.p, &reach, &error)) << error;
    const double f = c.p.focalLengthMm;
    const auto focusAt = [&](double offset, LensTable::LensFocus* out) {
        LensTableParams p = c.p;
        p.filmbackOffsetMm = offset;
        std::string why;
        const bool ok = LensTable::focus(c.lens, catalogue(), p, out, &why);
        EXPECT_TRUE(ok) << offset << ": " << why;

        return ok;
    };
    LensTable::LensFocus focus;
    double kept = 1e-9 * f;
    ASSERT_TRUE(focusAt(kept, &focus));
    const double infinitySpacing = focus.lens.surfaces[kFixtureFrontGap].spacing;
    double moved = f * f / (12000. - reach.pupilToFrontFocusMm);
    ASSERT_TRUE(focusAt(moved, &focus));
    ASSERT_NE(infinitySpacing, focus.lens.surfaces[kFixtureFrontGap].spacing);
    for (int it = 0; it < 64; ++it) {
        const double mid = std::sqrt(kept * moved);
        if ((mid <= kept) || (mid >= moved) || !focusAt(mid, &focus)) {
            break;
        }
        (focus.lens.surfaces[kFixtureFrontGap].spacing == infinitySpacing ? kept : moved) = mid;
    }
    int failures = 0;
    for (int k = -40; k <= 40; ++k) {
        const double offset = moved * (1. + 2.5e-4 * k);
        if (!focusAt(offset, &focus)) {
            ++failures;
            continue;
        }
        const double S = focus.clamp.focusDistanceMm;
        double xZ = 0., yZ = 0.;
        meridianFoci(focus.lens, c.p, S, &xZ, &yZ);
        EXPECT_LT(std::fabs(xZ - yZ), 0.02) << offset;
    }
    EXPECT_EQ(failures, 0);
}

// The sensor's limit holds an anamorphic lens's Filmback Offset as it does any lens's: every offset
// past it builds at the limit, its front group where the limit puts it.
TEST(LensTable, AnamorphicHeldFocusIsMonotoneInTheFilmbackOffset)
{
    const AnamorphicCase c = anamorphicFixture();
    LensTableParams p = c.p;
    p.filmbackOffsetMm = -2. * p.focalLengthMm;
    std::string error;
    LensSensorLimit limit;
    ASSERT_TRUE(LensTable::sensorLimit(c.lens, catalogue(), p, &limit, &error)) << error;
    ASSERT_TRUE(std::isfinite(limit.limitMm));
    ASSERT_LT(limit.limitMm, 0.);

    LensTableParams q = p;
    q.sensorLimitMm = limit.limitMm;
    q.filmbackOffsetMm = limit.limitMm;
    LensTable::LensFocus atLimit;
    ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), q, &atLimit, &error)) << error;
    EXPECT_FALSE(atLimit.clamp.sensorInside);
    double previousOffset = std::numeric_limits<double>::infinity();
    double previousFocus = -std::numeric_limits<double>::infinity();
    for (const double offset : { 0.5 * limit.limitMm, limit.limitMm, 2. * limit.limitMm, p.filmbackOffsetMm }) {
        q.filmbackOffsetMm = offset;
        LensTable::LensFocus focus;
        ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), q, &focus, &error)) << offset << ": " << error;
        EXPECT_EQ(offset < limit.limitMm, focus.clamp.sensorInside) << offset;
        EXPECT_EQ(std::max(offset, limit.limitMm), focus.clamp.filmbackOffsetMm) << offset;
        EXPECT_LE(focus.clamp.filmbackOffsetMm, previousOffset) << offset;
        EXPECT_GE(focus.clamp.focusDistanceMm, previousFocus) << offset;
        if (focus.clamp.sensorInside) {
            EXPECT_EQ(atLimit.clamp.focusDistanceMm, focus.clamp.focusDistanceMm) << offset;
            EXPECT_EQ(atLimit.sensorZ, focus.sensorZ) << offset;
            EXPECT_EQ(atLimit.lens.surfaces[kFixtureFrontGap].spacing, focus.lens.surfaces[kFixtureFrontGap].spacing) << offset;
        }
        previousOffset = focus.clamp.filmbackOffsetMm;
        previousFocus = focus.clamp.focusDistanceMm;
    }
}

// A Focus Distance nearer than the closest focus of a lens whose front group already stops short of
// 2 m clamps twice: the focus moves out to the closest focus and the group still cannot reach it,
// and the build reports both.
TEST(LensTable, AnamorphicFrontGroupLimitIsReportedBesideTheClosestFocus)
{
    const AnamorphicCase c = wideFilmBack();
    LensTableParams p = c.p;
    p.focusDistanceMm = 1.;
    LensTable::LensFocus focus;
    std::string error;
    ASSERT_TRUE(LensTable::focus(c.lens, catalogue(), p, &focus, &error)) << error;
    EXPECT_TRUE(focus.clamp.nearFocus);
    EXPECT_TRUE(focus.clamp.frontGroupLimit);
    bool limited = false;
    ASSERT_TRUE(LensTable::frontGroupLimited(c.lens, catalogue(), p, &limited, &error)) << error;
    EXPECT_TRUE(limited);
}

TEST(LensTable, AnamorphicChiefRaysAreFoundAcrossTheFixturesField)
{
    expectChiefRays(anamorphicFixture());
}

TEST(LensTable, AnamorphicChiefRaysAreFoundToTheImageCircleAndGivenUpCheaplyPastIt)
{
    expectChiefRays(wideFilmBack());
}

// A search that starts from another defocus's chief ray finds what the walk from the axis finds, on every bundled
// anamorphic lens, out past its image circle. At the edge of the glass, where rounding decides whether the walk
// gets through, it may find a few more.
TEST(LensTable, ChiefRaysFollowedThroughDefocusAreTheOnesWalkedToFromTheAxis)
{
    LensDatabase& database = LensDatabase::shared();
    int lenses = 0, found = 0, failed = 0, gained = 0, walked = 0, followed = 0;
    double worstFront = 0., worstLanding = 0.;
    std::string error;
    for (const LensInfo& info : database.lenses()) {
        Prescription lens;
        if (!info.anamorphic || !database.prescription(info.id, &lens, &error)) {
            continue;
        }
        ++lenses;
        LensTableParams p = draft();
        p.focalLengthMm = info.statedFocalLength > 0. ? info.statedFocalLength : p.focalLengthMm;
        p.fNumber = info.statedFNumber > 0. ? info.statedFNumber : p.fNumber;
        p.fieldRadiusMm = 1.3 * (info.imageCircle > 0. ? 0.5 * info.imageCircle : 15.);
        // Planes at three defocuses, two in front of the focus and one behind it.
        p.defocusStride = 7;
        LensGridJob job;
        searchedPoints(lens, p, &job);
        LensTable::LensFocus focus;
        ASSERT_TRUE(LensTable::focus(lens, catalogue(), p, &focus, &error)) << error;
        TraceSystem system(focus.lens, catalogue(), p.glassVendor, p.abbeOffset, { p.wavelengthNm[1] });
        system.setImagePlaneZ(job.imagePlaneZ);
        for (size_t i = 0; i < job.tasks.size(); i += 5) {
            const LensGridJob::Task& t = job.tasks[i];
            LensGridJob::Task plain = t;
            Natron::LensTrace::chiefRayFromAxis(system, job, &plain);
            walked += plain.chiefRays;
            followed += t.chiefRays;
            ASSERT_TRUE(t.chiefFound || !plain.chiefFound) << info.id << " " << nameOf(t);
            gained += t.chiefFound && !plain.chiefFound;
            found += t.chiefFound;
            failed += !t.chiefFound;
            if (plain.chiefFound) {
                worstFront = std::max(worstFront, std::hypot(plain.frontX - t.frontX, plain.frontY - t.frontY));
                worstLanding = std::max(worstLanding, std::hypot(plain.chiefX - t.chiefX, plain.chiefY - t.chiefY));
            }
        }
    }
    EXPECT_GT(lenses, 30);
    EXPECT_GT(found, 1000);
    EXPECT_GT(failed, 50);
    EXPECT_LE(gained, found / 100);
    // Each lands within a millionth of a millimetre of the position asked for, so two may be twice that apart.
    EXPECT_LE(worstLanding, 2e-6);
    EXPECT_LE(worstFront, 4e-6);
    EXPECT_LT(followed, 0.6 * walked);
    std::cout << lenses << " lenses, " << found << " chief rays found, " << failed << " given up, " << followed << " rays for " << walked << ", worst apart " << worstFront
              << " mm at the front, " << worstLanding << " mm on the sensor" << std::endl;
}

// Where a field position's rays graze the edge of the glass, the walk from the axis gets through at some defocuses
// and not at others, so a failure at a few of them does not speak for the rest.
TEST(LensTable, ChiefRaysAtTheEdgeOfTheGlassAreFoundWhereverTheWalkFromTheAxisFindsThem)
{
    LensDatabase& database = LensDatabase::shared();
    const std::string id = "Cooke/anamorphic-i-32mm-t2.3";
    Prescription lens;
    std::string error;
    ASSERT_TRUE(database.prescription(id, &lens, &error)) << error;
    LensTableParams p = draft();
    for (const LensInfo& info : database.lenses()) {
        if (info.id == id) {
            p.focalLengthMm = info.statedFocalLength;
            p.fNumber = info.statedFNumber;
            p.fieldRadiusMm = 1.3325 * 0.5 * info.imageCircle;
        }
    }
    p.colour = false;
    p.defocusStride = 1;
    LensGridJob job;
    searchedPoints(lens, p, &job);
    LensTable::LensFocus focus;
    ASSERT_TRUE(LensTable::focus(lens, catalogue(), p, &focus, &error)) << error;
    TraceSystem system(focus.lens, catalogue(), p.glassVendor, p.abbeOffset, { p.wavelengthNm[1] });
    system.setImagePlaneZ(job.imagePlaneZ);
    ASSERT_GT(job.fieldPositions, 0);
    const size_t positions = (size_t)job.fieldPositions;
    int walks = 0, fails = 0;
    for (size_t i = 0; i < job.tasks.size(); ++i) {
        if (job.tasks[i].symmetric || (i % positions != 44 && i % positions != 53)) {
            continue;
        }
        LensGridJob::Task plain = job.tasks[i];
        Natron::LensTrace::chiefRayFromAxis(system, job, &plain);
        walks += plain.chiefFound;
        fails += !plain.chiefFound;
        EXPECT_TRUE(job.tasks[i].chiefFound || !plain.chiefFound) << nameOf(plain);
    }
    // Without both, the positions no longer graze the glass and the test says nothing.
    EXPECT_GT(walks, 0);
    EXPECT_GT(fails, 0);
}

TEST(LensTable, RoundingOnlyDifferenceInFieldRadiusFindsTheSameChiefRays)
{
    for (const AnamorphicCase& c : { anamorphicFixture(), wideFilmBack() }) {
        LensTableParams p = c.p;
        p.fieldRadiusMm *= 1. + 1e-12;
        EXPECT_EQ(0, foundOnce(c, p));
    }
}

// Focused at a kilometre the far object points are over 30 km away, where the coordinates of a ray's
// start round by more than the search's tolerances.
TEST(LensTable, AnamorphicChiefRaysAreFoundFromVeryFarObjectPoints)
{
    const AnamorphicCase c = wideFilmBack();
    LensTableParams p = c.p;
    p.focusDistanceMm = 1e6;
    EXPECT_EQ(0, foundOnce(c, p));
}

TEST(LensTable, AnAbortStopsTheChiefRaySearch)
{
    const AnamorphicCase c = wideFilmBack();
    const int allowed = 50;
    std::atomic<int> polls(0);
    bool traced = false;
    std::string error;
    const auto tracer = [&](const LensGridJob&, std::vector<LensGridPoint>*, const std::function<bool()>&) {
        traced = true;

        return false;
    };
    EXPECT_TRUE(LensTable::build(c.lens, catalogue(), c.p, &error, [&]() { return ++polls > allowed; }, tracer) == nullptr);
    EXPECT_FALSE(traced);
    EXPECT_EQ("cancelled", error);
    // The search and the bake after it each have at most 16 threads, which ask once more each.
    EXPECT_LE(polls.load(), allowed + 40);
}

namespace {

bool
inOutline(const RimOutline& rim,
          double x,
          double y)
{
    return x * x + y * y <= 1. && (!rim.cuts || rim.edge(x, y) >= 0.);
}

// extendMesh() without its shortcuts: every vertex asks every outline about each of its neighbours.
void
plainExtendMesh(std::vector<float>* mesh,
                int n,
                const RimOutline& own,
                const std::vector<const RimOutline*>& lit)
{
    const double step = 2. / (n - 1);
    std::vector<int> open;
    for (int v = 0; v < n * n; ++v) {
        const int i = v % n, j = v / n;
        const double x = -1. + i * step, y = -1. + j * step;
        if (!std::isnan((*mesh)[2 * v]) || std::hypot(x, y) > 1. + std::sqrt(2.) * step || inOutline(own, x, y)) {
            continue;
        }
        bool near = false;
        for (int b = std::max(0, j - 2); b <= std::min(n - 1, j + 2); ++b) {
            for (int a = std::max(0, i - 2); a <= std::min(n - 1, i + 2); ++a) {
                for (const RimOutline* r : lit) {
                    near = near || inOutline(*r, -1. + a * step, -1. + b * step);
                }
            }
        }
        if (near) {
            open.push_back(v);
        }
    }
    const int dir[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    for (bool grew = true; grew;) {
        grew = false;
        const std::vector<float> from(*mesh);
        const auto missing = [&](int i, int j) {
            return i < 0 || i >= n || j < 0 || j >= n || std::isnan(from[2 * (j * n + i)]);
        };
        for (int v : open) {
            if (!std::isnan(from[2 * v])) {
                continue;
            }
            double sum[2] = { 0., 0. };
            int count = 0;
            for (const auto& d : dir) {
                const int i = v % n + d[0], j = v / n + d[1];
                if (missing(i, j)) {
                    continue;
                }
                ++count;
                for (int c = 0; c < 2; ++c) {
                    const float near = from[2 * (j * n + i) + c];
                    sum[c] += missing(i + d[0], j + d[1]) ? near : 2. * near - from[2 * ((j + d[1]) * n + i + d[0]) + c];
                }
            }
            if (count > 0) {
                (*mesh)[2 * v] = (float)(sum[0] / count);
                (*mesh)[2 * v + 1] = (float)(sum[1] / count);
                grew = true;
            }
        }
    }
}

// meshEnergyReach() without its shortcuts: every landing of every cell, sorted.
double
plainEnergyReach(const TracedKernel& k,
                 int n,
                 double tail)
{
    const int m = 8;
    const double step = 2. / (n - 1);

    struct Landing {
        double x, y, r;
    };
    std::vector<Landing> landings;
    size_t lit = 0;
    for (int cj = 0; cj + 1 < n; ++cj) {
        for (int ci = 0; ci + 1 < n; ++ci) {
            const float* v[4];
            bool valid = true;
            for (int q = 0; q < 4; ++q) {
                v[q] = &k.mesh[2 * ((size_t)(cj + q / 2) * n + ci + q % 2)];
                valid = valid && !std::isnan(v[q][0]) && !std::isnan(v[q][1]);
            }
            for (int s = 0; valid && s < m * m; ++s) {
                const double al = (s % m + 0.5) / m, be = (s / m + 0.5) / m;
                const double x = -1. + ci * step + al * step, y = -1. + cj * step + be * step;
                if (x * x + y * y > 1.) {
                    continue;
                }
                const double w[4] = { (1. - al) * (1. - be), al * (1. - be), (1. - al) * be, al * be };
                double px = 0., py = 0.;
                for (int q = 0; q < 4; ++q) {
                    px += w[q] * v[q][0];
                    py += w[q] * v[q][1];
                }
                landings.push_back({ x, y, std::hypot(px, py) });
                lit += k.rim.cuts && (s % m) % 2 == 0 && (s / m) % 2 == 0 && inOutline(k.rim, x, y);
            }
        }
    }
    const bool cuts = k.rim.cuts && lit > 0;
    const size_t left = (size_t)std::floor(tail * (cuts ? 4 * lit : landings.size()));
    double reach = 0.;
    for (const double ch : { 1., 0.9, 0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.2, 0.1 }) {
        std::vector<double> kept;
        for (const Landing& l : landings) {
            if (!cuts || inOutline(k.rim, ch * l.x, ch * l.y)) {
                kept.push_back(l.r);
            }
        }
        std::sort(kept.begin(), kept.end(), std::greater<double>());
        if (!kept.empty()) {
            reach = std::max(reach, kept[std::min(left, kept.size() - 1)] * ch / (1. - (1. - ch) / std::sqrt(2.)));
        }
    }

    return reach;
}

// meshAgreement() without its shortcuts: every sample asks the outline itself and finds its own mesh cell.
double
plainAgreement(const TracedKernel& k,
               double rThin,
               int n,
               bool* draws)
{
    const int S = 160, G = 64;
    // Where each lit sample lands: through the outline's map, then through the mesh.
    std::vector<std::array<double, 4>> landings;
    for (int s = 0; s < S * S; ++s) {
        const double x = -1. + 2. * (s % S + 0.5) / S, y = -1. + 2. * (s / S + 0.5) / S;
        if (!inOutline(k.rim, x, y)) {
            continue;
        }
        const double step = 2. / (n - 1);
        const double fx = std::clamp((x + 1.) / step, 0., n - 1.), fy = std::clamp((y + 1.) / step, 0., n - 1.);
        const int i = std::min(n - 2, (int)fx), j = std::min(n - 2, (int)fy);
        const double a = fx - i, b = fy - j;
        const float* v[4];
        bool valid = true;
        for (int q = 0; q < 4; ++q) {
            v[q] = &k.mesh[2 * ((size_t)(j + q / 2) * n + i + q % 2)];
            valid = valid && !std::isnan(v[q][0]);
        }
        if (!valid) {
            continue;
        }
        const auto blend = [&](int c) {
            return (1. - b) * ((1. - a) * v[0][c] + a * v[1][c]) + b * ((1. - a) * v[2][c] + a * v[3][c]);
        };
        landings.push_back({ rThin * (k.a[0] * x + k.a[1] * y + k.shiftX), rThin * (k.a[2] * x + k.a[3] * y + k.shiftY), blend(0), blend(1) });
    }
    *draws = !landings.empty();
    if (landings.empty()) {
        return 1.;
    }
    double lo[2] = { 1e30, 1e30 }, hi[2] = { -1e30, -1e30 };
    for (const std::array<double, 4>& l : landings) {
        for (int c = 0; c < 4; ++c) {
            lo[c % 2] = std::min(lo[c % 2], l[c]);
            hi[c % 2] = std::max(hi[c % 2], l[c]);
        }
    }
    std::vector<int> cover(G * G, 0);
    for (const std::array<double, 4>& l : landings) {
        for (int m = 0; m < 2; ++m) {
            int cell[2];
            for (int c = 0; c < 2; ++c) {
                const double perCell = G / std::max(1e-12, hi[c] - lo[c]) * (1. - 1e-9);
                cell[c] = std::clamp((int)((l[2 * m + c] - lo[c]) * perCell), 0, G - 1);
            }
            cover[cell[1] * G + cell[0]] |= 1 << m;
        }
    }

    return (double)std::count(cover.begin(), cover.end(), 3) / (G * G - std::count(cover.begin(), cover.end(), 0));
}

void
expectMeasuredAsPlainly(const TracedKernel& k,
                        int n,
                        double rThin,
                        std::initializer_list<double> tails)
{
    for (const double tail : tails) {
        EXPECT_EQ(plainEnergyReach(k, n, tail), Natron::LensTrace::meshEnergyReach(k, n, tail)) << "tail " << tail;
    }
    bool plainDraws = false, draws = false;
    EXPECT_EQ(plainAgreement(k, rThin, n, &plainDraws), Natron::LensTrace::meshAgreement(k, rThin, k.mesh, n, &draws));
    EXPECT_EQ(plainDraws, draws);
}

bool
sameBits(const std::vector<float>& a,
         const std::vector<float>& b)
{
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
}

void
expectSameKernel(const TracedKernel& a,
                 const TracedKernel& b)
{
    EXPECT_EQ(a.valid, b.valid);
    EXPECT_EQ(a.dark, b.dark);
    EXPECT_EQ(0, std::memcmp(a.a, b.a, sizeof(a.a)));
    EXPECT_EQ(a.shiftX, b.shiftX);
    EXPECT_EQ(a.shiftY, b.shiftY);
    EXPECT_EQ(a.centroidX, b.centroidX);
    EXPECT_EQ(a.centroidY, b.centroidY);
    EXPECT_EQ(a.energy, b.energy);
    EXPECT_EQ(a.rim.cuts, b.rim.cuts);
    EXPECT_EQ(a.rim.cx, b.rim.cx);
    EXPECT_EQ(a.rim.cy, b.rim.cy);
    EXPECT_EQ(0, std::memcmp(a.rim.r, b.rim.r, sizeof(a.rim.r)));
    EXPECT_EQ(0, std::memcmp(a.density, b.density, sizeof(a.density)));
    EXPECT_TRUE(sameBits(a.mesh, b.mesh));
}

// The polls each thread of a build's pools makes on its own once the work has run out.
int
buildThreads()
{
    return std::clamp((int)std::thread::hardware_concurrency(), 1, 16);
}

// Builds until the poll numbered cancelAt, 0 for never, and returns how often the build polled.
// *afterTasks is how many of them came after the last baked table's tasks, which poll once each and
// once more on every thread.
int
pollsOf(const LensTableParams& p,
        int cancelAt,
        std::shared_ptr<const LensTable>* table,
        int* afterTasks = nullptr)
{
    std::atomic<int> polls(0);
    int tasksDone = 0;
    // The pool also polls for each height of the centroid map, which the job leaves out.
    const int mapHeights = 33;
    const auto declines = [&](const LensGridJob& job, std::vector<LensGridPoint>*, const std::function<bool()>&) {
        tasksDone = polls + mapHeights + (int)job.tasks.size() + buildThreads();

        return false;
    };
    const auto cancels = [&]() {
        const int poll = ++polls;

        return cancelAt > 0 && poll >= cancelAt;
    };
    std::string error;
    *table = LensTable::build(load(kTriplet), catalogue(), p, &error, cancels, declines);
    EXPECT_EQ(cancelAt > 0 ? "cancelled" : "", error);
    if (afterTasks) {
        *afterTasks = polls - tasksDone;
    }

    return polls.load();
}

} // namespace

TEST(LensTable, MeshesGrowAndReachAsTheStraightforwardLoopsHaveThem)
{
    std::shared_ptr<const LensTable> table = tripletTable();
    ASSERT_TRUE(table != nullptr);
    const int n = table->meshSize();
    const double step = 2. / (n - 1);
    const std::vector<double>& rhos = table->rhoAxis();
    int cut = 0, grown = 0;
    for (double u : { -3., 0.5 }) {
        std::vector<TracedKernel> row(rhos.size());
        for (size_t i = 0; i < rhos.size(); ++i) {
            table->kernel(u, rhos[i], 1, &row[i]);
        }
        for (size_t i = 0; i < row.size(); ++i) {
            TracedKernel k = row[i];
            if (k.mesh.empty()) {
                continue;
            }
            cut += k.rim.cuts;
            {
                SCOPED_TRACE("u " + std::to_string(u) + " rho " + std::to_string(rhos[i]));
                expectMeasuredAsPlainly(k, n, 2. * u, { 1e-5, 1e-2 });
            }
            for (int v = 0; v < n * n; ++v) {
                if (!inOutline(k.rim, -1. + (v % n) * step, -1. + (v / n) * step)) {
                    k.mesh[2 * v] = k.mesh[2 * v + 1] = NAN;
                }
            }
            std::vector<const RimOutline*> lit;
            for (size_t j = i > 0 ? i - 1 : 0; j < std::min(row.size(), i + 2); ++j) {
                lit.push_back(&row[j].rim);
            }
            std::vector<float> feet(k.mesh);
            for (float& f : feet) {
                f *= 0.3f;
            }
            std::vector<float> mesh(k.mesh), grownFeet(feet), plainMesh(k.mesh), plainFeet(feet);
            Natron::LensTrace::extendMesh(&mesh, n, k.rim, lit, &grownFeet);
            plainExtendMesh(&plainMesh, n, k.rim, lit);
            plainExtendMesh(&plainFeet, n, k.rim, lit);
            EXPECT_TRUE(sameBits(plainMesh, mesh)) << "u " << u << " rho " << rhos[i];
            EXPECT_TRUE(sameBits(plainFeet, grownFeet)) << "u " << u << " rho " << rhos[i];
            grown += !sameBits(k.mesh, mesh);
        }
    }
    EXPECT_GT(cut, 0);
    EXPECT_GT(grown, 0);
}

TEST(LensTable, ColourAndLobedMeshesAreMeasuredAsTheStraightforwardLoopsDo)
{
    const std::shared_ptr<const LensTable> lobed = doubleGaussTable(0.05, 3);
    ASSERT_TRUE(lobed != nullptr);
    ASSERT_TRUE(lobed->lobePattern(1) != nullptr);
    const std::shared_ptr<const LensTable> colour = tripletColourTable();
    ASSERT_TRUE(colour != nullptr);
    int cut = 0;
    for (const auto& [table, channel] : { std::make_pair(colour.get(), 0), std::make_pair(colour.get(), 2), std::make_pair(lobed.get(), 1), std::make_pair(lobed->lobePattern(1), 1) }) {
        const std::vector<double>& rhos = table->rhoAxis();
        for (const double rho : { rhos.front(), rhos[rhos.size() / 2], rhos.back() }) {
            TracedKernel k;
            table->kernel(0.5, rho, channel, &k);
            if (k.mesh.empty()) {
                continue;
            }
            SCOPED_TRACE("channel " + std::to_string(channel) + " rho " + std::to_string(rho));
            cut += k.rim.cuts;
            expectMeasuredAsPlainly(k, table->meshSize(), 1.5, { 1e-4 });
            k.rim = RimOutline();
            expectMeasuredAsPlainly(k, table->meshSize(), 1.5, { 1e-4 });
        }
    }
    EXPECT_GT(cut, 0);
}

// Outlines far more ragged than a lens's, off centre and touching it, over meshes with gaps, and
// tails that leave out anything from nothing to more than all the light.
TEST(LensTable, RaggedOutlinesAreMeasuredAsTheStraightforwardLoopsDo)
{
    std::uint32_t state = 1;
    const auto random = [&state]() {
        state = state * 1664525u + 1013904223u;

        return (state >> 8) / 16777216.;
    };
    const int n = 13;
    for (int t = 0; t < 24; ++t) {
        SCOPED_TRACE("outline " + std::to_string(t));
        TracedKernel k;
        k.rim.cuts = true;
        k.rim.cx = t % 4 == 0 ? 0. : 1.6 * random() - 0.8;
        const double least = t % 3 == 0 ? 0. : 1.2 * random();
        for (int i = 0; i < RimOutline::kSamples; ++i) {
            k.rim.r[i] = (float)(least + (RimOutline::kReach - least) * random());
            k.rim.rLow[i] = t % 5 == 0 ? 0.f : (float)(least + 0.2 * random());
        }
        k.shiftX = random();
        k.mesh.resize(2 * n * n);
        for (int v = 0; v < n * n; ++v) {
            const double x = -1. + (v % n) / 6., y = -1. + (v / n) / 6.;
            const bool gap = random() < 0.03;
            k.mesh[2 * v] = gap ? NAN : (float)(2. * x + 0.7 * x * y + 0.3 * random());
            k.mesh[2 * v + 1] = gap ? NAN : (float)(1.4 * y - 0.5 * x * x + 0.3 * random());
        }
        expectMeasuredAsPlainly(k, n, 2., { 0., 1e-3, 0.1, 0.9, 1.5 });
    }
}

TEST(LensTable, WithoutColourEveryChannelIsTheColourTablesGreen)
{
    std::shared_ptr<const LensTable> grey = tripletTable();
    std::shared_ptr<const LensTable> colour = tripletColourTable();
    ASSERT_TRUE(grey != nullptr);
    ASSERT_TRUE(colour != nullptr);
    EXPECT_EQ(colour->meshEntries(), grey->meshEntries());
    for (double u : { -3., 0.5 }) {
        for (double rho : grey->rhoAxis()) {
            TracedKernel green, red;
            colour->kernel(u, rho, 1, &green);
            colour->kernel(u, rho, 0, &red);
            EXPECT_FALSE(sameBits(green.mesh, red.mesh));
            for (int c = 0; c < 3; ++c) {
                SCOPED_TRACE("u " + std::to_string(u) + " rho " + std::to_string(rho) + " channel " + std::to_string(c));
                TracedKernel k;
                grey->kernel(u, rho, c, &k);
                expectSameKernel(green, k);
            }
        }
    }
}

// A build ends with one pool, which extends each entry's meshes and then measures their reach, and polls
// once for every entry and once more on every thread.
TEST(LensTable, AnAbortStopsThePoolAfterTheEntries)
{
    LensTableParams p = tripletParams();
    std::shared_ptr<const LensTable> table;
    int afterTasks = 0;
    const int all = pollsOf(p, 0, &table, &afterTasks);
    ASSERT_TRUE(table != nullptr);
    const int entries = (int)(table->uAxis().size() * table->rhoAxis().size());
    const int pool = entries + buildThreads();
    ASSERT_GT(entries, 4 * buildThreads());
    ASSERT_EQ(pool, afterTasks);
    for (const int firstPoll : { all - pool + 1, all - pool / 2 }) {
        const int polls = pollsOf(p, firstPoll, &table);
        EXPECT_TRUE(table == nullptr);
        EXPECT_GE(polls, firstPoll);
        EXPECT_LT(polls, firstPoll + buildThreads());
    }
}

TEST(LensTable, AnAbortStopsTheLobeTablesReach)
{
    LensTableParams p = tripletParams();
    p.spotMeshes = false;
    p.terms.lobes = 0.04;
    p.terms.lobeCount = 3.;
    std::shared_ptr<const LensTable> table;
    int afterTasks = 0;
    const int all = pollsOf(p, 0, &table, &afterTasks);
    ASSERT_TRUE(table != nullptr);
    const int pool = (int)(table->uAxis().size() * table->rhoAxis().size()) + buildThreads();
    ASSERT_EQ(2 * pool, afterTasks);
    const int firstPoll = all - pool + 1;
    const int polls = pollsOf(p, firstPoll, &table);
    EXPECT_TRUE(table == nullptr);
    EXPECT_GE(polls, firstPoll);
    EXPECT_LT(polls, firstPoll + buildThreads());
}

namespace {

// How far a table's kernels lie from those of the same table with its rays traced in double precision,
// counted in entries.
struct GridPrecision {
    int entries = 0, validDiffer = 0;
    // Entries with a spot mesh; of those, the ones whose lit landings differ by more than both 5e-4 mm
    // and 1% of the spot, and the largest difference in each of these.
    int meshes = 0, landingsDiffer = 0;
    double worstMm = 0., worstShare = 0.;
    // Points of the light only one of the two meshes covers.
    int holes = 0;
    double worstAgreement = 0.;
    // By more than one bracket of the outline's search, and by more than 1% of the entry's densest ring.
    int outlinesDiffer = 0, ringsDiffer = 0;
    double worstOutline = 0., worstEnergy = 0.;
    // Of the map from the stop, of its largest term, and of the centre's offset like it.
    double worstMap = 0.;
    // Of the footprints in the first surface's semi-diameters, and of the slopes.
    double worstFoot = 0., worstSlope = 0.;
};

// The stop radii between two tries of the outline's search.
constexpr double kOutlineBracket = 0.0025;

// Points of the stop in a's light whose mesh cell a solved and b did not. The light can be narrower
// than a cell, so its cells are looked at rather than its vertices.
int
lightLost(const TracedKernel& a,
          const TracedKernel& b,
          int meshSize)
{
    const int kPoints = 160;
    const auto solved = [meshSize](const TracedKernel& k, double x, double y) {
        if (k.mesh.empty()) {
            return false;
        }
        const int i = std::min(meshSize - 2, (int)((x + 1.) / 2. * (meshSize - 1)));
        const int j = std::min(meshSize - 2, (int)((y + 1.) / 2. * (meshSize - 1)));
        for (const int v : { j * meshSize + i, j * meshSize + i + 1, (j + 1) * meshSize + i, (j + 1) * meshSize + i + 1 }) {
            if (std::isnan(k.mesh[2 * v])) {
                return false;
            }
        }

        return true;
    };
    int lost = 0;
    for (int p = 0; p < kPoints * kPoints; ++p) {
        const double x = 2. * (p % kPoints + 0.5) / kPoints - 1., y = 2. * (p / kPoints + 0.5) / kPoints - 1.;
        lost += x * x + y * y <= 1. && a.rim.edge(x, y) >= 0. && solved(a, x, y) && !solved(b, x, y);
    }

    return lost;
}

int
lightLost(const LensTable& a,
          const LensTable& b)
{
    int lost = 0;
    for (double u : a.uAxis()) {
        for (double fy : a.fieldGrid() ? a.fieldAxis() : std::vector<double>(1, 0.)) {
            for (double fx : a.fieldGrid() ? a.fieldAxis() : a.rhoAxis()) {
                TracedKernel x, y;
                a.kernel(u, fx, fy, 1, &x);
                b.kernel(u, fx, fy, 1, &y);
                lost += lightLost(x, y, a.meshSize());
            }
        }
    }

    return lost;
}

void
compareEntries(const TracedKernel& a,
               const TracedKernel& b,
               int meshSize,
               GridPrecision* out)
{
    ++out->entries;
    if (a.valid != b.valid || a.dark != b.dark) {
        ++out->validDiffer;
        return;
    }
    if (!a.valid) {
        return;
    }
    double outline = 0., ring = 0., densest = 0.;
    for (int i = 0; i < RimOutline::kSamples; ++i) {
        outline = std::max({ outline, (double)std::fabs(a.rim.r[i] - b.rim.r[i]), (double)std::fabs(a.rim.rLow[i] - b.rim.rLow[i]) });
    }
    for (int i = 0; i < TracedKernel::kMaxRings; ++i) {
        ring = std::max(ring, std::fabs(a.density[i] - b.density[i]));
        densest = std::max(densest, a.density[i]);
    }
    out->outlinesDiffer += outline > 1.01 * kOutlineBracket;
    out->ringsDiffer += ring > 0.01 * densest;
    out->worstOutline = std::max(out->worstOutline, outline);
    out->worstEnergy = std::max(out->worstEnergy, std::fabs(a.energy - b.energy) / std::max(1e-9, a.energy));

    double map = std::hypot(a.shiftX - b.shiftX, a.shiftY - b.shiftY), largest = 1e-3;
    for (int i = 0; i < 4; ++i) {
        map = std::max(map, std::fabs(a.a[i] - b.a[i]));
        largest = std::max(largest, std::fabs(a.a[i]));
    }
    out->worstMap = std::max(out->worstMap, map / largest);

    ASSERT_EQ(a.mesh.size(), b.mesh.size());
    if (a.mesh.empty()) {
        return;
    }
    out->holes += lightLost(a, b, meshSize) + lightLost(b, a, meshSize);
    out->worstAgreement = std::max(out->worstAgreement, std::fabs(a.agreement - b.agreement));
    double apart = 0., extent = 0.;
    for (int j = 0; j < meshSize; ++j) {
        for (int i = 0; i < meshSize; ++i) {
            const double x = 2. * i / (meshSize - 1) - 1., y = 2. * j / (meshSize - 1) - 1.;
            const size_t v = 2 * ((size_t)j * meshSize + i);
            if (x * x + y * y > 1. || a.rim.edge(x, y) < 0. || std::isnan(a.mesh[v]) || std::isnan(b.mesh[v])) {
                continue;
            }
            apart = std::max(apart, (double)std::hypot(a.mesh[v] - b.mesh[v], a.mesh[v + 1] - b.mesh[v + 1]));
            extent = std::max(extent, (double)std::hypot(a.mesh[v], a.mesh[v + 1]));
            if (!a.footprint.empty() && !b.footprint.empty()) {
                out->worstFoot = std::max(out->worstFoot, (double)std::hypot(a.footprint[v] - b.footprint[v], a.footprint[v + 1] - b.footprint[v + 1]));
            }
            if (!a.slope.empty() && !b.slope.empty()) {
                out->worstSlope = std::max(out->worstSlope, (double)std::hypot(a.slope[v] - b.slope[v], a.slope[v + 1] - b.slope[v + 1]));
            }
        }
    }
    ++out->meshes;
    out->landingsDiffer += apart > std::max(5e-4, 0.01 * extent);
    out->worstMm = std::max(out->worstMm, apart);
    out->worstShare = std::max(out->worstShare, apart / std::max(1e-3, extent));
}

void
compareTables(const LensTable& a,
              const LensTable& b,
              int channels,
              GridPrecision* out)
{
    ASSERT_EQ(a.uAxis(), b.uAxis());
    ASSERT_EQ(a.meshSize(), b.meshSize());
    for (int c = 0; c < channels; ++c) {
        // Every channel holds the green's kernels in a table without colour.
        const int channel = channels == 1 ? 1 : c;
        for (double u : a.uAxis()) {
            TracedKernel x, y;
            if (!a.fieldGrid()) {
                for (double rho : a.rhoAxis()) {
                    a.kernel(u, rho, channel, &x);
                    b.kernel(u, rho, channel, &y);
                    compareEntries(x, y, a.meshSize(), out);
                }
                continue;
            }
            for (double fy : a.fieldAxis()) {
                for (double fx : a.fieldAxis()) {
                    a.kernel(u, fx, fy, channel, &x);
                    b.kernel(u, fx, fy, channel, &y);
                    compareEntries(x, y, a.meshSize(), out);
                }
            }
        }
    }
    for (int i = 0; i < 2; ++i) {
        ASSERT_EQ(a.lobePattern(i) == nullptr, b.lobePattern(i) == nullptr);
        if (a.lobePattern(i)) {
            compareTables(*a.lobePattern(i), *b.lobePattern(i), channels, out);
        }
    }
}

// A few entries may miss the outline's and the rings' limits: one ray that lands across an edge moves
// them by its whole weight, whatever the precision.
void
expectGridPrecision(const Prescription& lens,
                    LensTableParams p,
                    std::shared_ptr<const LensTable>* out = nullptr)
{
    p.doubleGrids = true;
    const std::shared_ptr<const LensTable> doubles = build(lens, p);
    p.doubleGrids = false;
    const std::shared_ptr<const LensTable> table = build(lens, p);
    ASSERT_TRUE(doubles != nullptr && table != nullptr);
    if (out) {
        *out = table;
    }
    GridPrecision g;
    compareTables(*doubles, *table, p.colour ? 3 : 1, &g);
    ASSERT_GT(g.entries, 0);
    EXPECT_EQ(g.meshes > 0, p.spotMeshes);
    EXPECT_EQ(g.validDiffer, 0);
    EXPECT_LE(g.landingsDiffer, g.meshes / 100);
    EXPECT_LT(g.worstShare, 0.03);
    EXPECT_EQ(g.holes, 0);
    EXPECT_LT(g.worstAgreement, 0.03);
    EXPECT_LE(g.outlinesDiffer, g.entries / 50);
    EXPECT_LT(g.worstOutline, 2.01 * kOutlineBracket);
    EXPECT_LE(g.ringsDiffer, g.entries * 3 / 100);
    EXPECT_LT(g.worstEnergy, 0.01);
    EXPECT_LT(g.worstMap, 0.01);
    EXPECT_LT(g.worstFoot, 1e-3);
    EXPECT_LT(g.worstSlope, 1e-3);
    std::cout << g.entries << " entries, " << g.meshes << " meshes, landings " << g.landingsDiffer << " out, " << g.worstMm << " mm, " << g.worstShare << "; holes " << g.holes << "; agreement " << g.worstAgreement << "; reach " << doubles->absMax() << ", " << table->absMax()
              << "; outlines " << g.outlinesDiffer << ", " << g.worstOutline << "; rings " << g.ringsDiffer << "; energy " << g.worstEnergy << "; map " << g.worstMap << "; foot "
              << g.worstFoot << "; slope " << g.worstSlope << std::endl;
}

Prescription
bundled(const char* id)
{
    Prescription lens;
    std::string error;
    EXPECT_TRUE(LensDatabase::shared().prescription(id, &lens, &error)) << error;

    return lens;
}

} // namespace

TEST(LensTableGridPrecision, AnamorphicFixture)
{
    LensTableParams p = draft();
    p.fieldRadiusMm = 12.;
    p.focusDistanceMm = 3000.;
    expectGridPrecision(load(kAnamorphic), p);
}

TEST(LensTableGridPrecision, Colour)
{
    LensTableParams p = tripletParams();
    p.colour = true;
    expectGridPrecision(load(kTriplet), p);
}

TEST(LensTableGridPrecision, RoundLens)
{
    LensTableParams p = draft();
    p.focalLengthMm = 25.;
    p.fNumber = 2.;
    p.fieldRadiusMm = 20.65;
    expectGridPrecision(bundled("Cooke/s4i-25mm-t2"), p);
}

// Without spot meshes, whose aimed rays take most of the doubles' bake.
TEST(LensTableGridPrecision, AnamorphicLens)
{
    LensTableParams p = draft();
    p.spotMeshes = false;
    p.fNumber = 1.82;
    p.fieldRadiusMm = 20.65;
    expectGridPrecision(bundled("Atlas/orion-50mm-t2"), p);
}

// Some of this lens's meshes take over twenty passes to settle, the last of them outside the light.
TEST(LensTableGridPrecision, AnamorphicLensMeshes)
{
    LensTableParams p = draft();
    p.defocusStride = 7;
    p.fNumber = 1.82;
    p.fieldRadiusMm = 20.65;
    const Prescription lens = bundled("Atlas/orion-50mm-t2");
    std::shared_ptr<const LensTable> table;
    expectGridPrecision(lens, p, &table);
    p.meshPasses = 3;
    const std::shared_ptr<const LensTable> stopped = build(lens, p);
    ASSERT_TRUE(table != nullptr && stopped != nullptr);
    EXPECT_EQ(0, lightLost(*table, *stopped));
}

TEST(LensTableGridPrecision, FastAnamorphicLensMeshes)
{
    LensTableParams p = draft();
    p.defocusStride = 7;
    p.fNumber = 1.8;
    p.fieldRadiusMm = 20.65;
    expectGridPrecision(bundled("Zeiss/master-anamorphic-50mm-t1.9"), p);
}

// Heavily cut entries, whose rim edges end so near the inside vertex that no ray reaches a tenth of the way
// along: at High for their finer meshes, and compared within the cells the outline crosses, where a rim
// vertex set from too short an aim shows.
TEST(LensTableGridPrecision, MeshesAgreeUpToAHeavilyCutRim)
{
    LensTableParams p = draft();
    p.quality = LensTableQuality::High;
    p.focalLengthMm = 50.;
    p.fNumber = 1.73;
    p.fieldRadiusMm = 20.65;
    const Prescription lens = bundled("Zeiss/master-anamorphic-50mm-t1.9");
    const double u = 0.8, fields[] = { 0.375, 0.5 };
    const auto buildSome = [&](bool doubles) {
        p.doubleGrids = doubles;
        std::string error;
        int chosen = 0;
        const std::shared_ptr<const LensTable> table = LensTable::build(
            lens, catalogue(), p, &error, {}, [&](const LensGridJob& job, std::vector<LensGridPoint>* points, const std::function<bool()>&) {
                for (const LensGridJob::Task& t : job.tasks) {
                    const auto isField = [&](double mm) {
                        return std::any_of(std::begin(fields), std::end(fields), [&](double f) { return std::fabs(mm - f * p.fieldRadiusMm) < 1e-6; });
                    };
                    LensGridPoint pt;
                    pt.status = 0;
                    pt.fitted = true;
                    if (std::fabs(t.u - u) < 1e-9 && isField(t.heightMm * t.cosine) && isField(t.heightMm * t.sine)) {
                        pt.status = 4;
                        pt.fitted = false;
                        ++chosen;
                    }
                    points->push_back(pt);
                }

                return true;
            });
        EXPECT_TRUE(table != nullptr) << error;
        EXPECT_EQ(4, chosen);

        return table;
    };
    const std::shared_ptr<const LensTable> doubles = buildSome(true), singles = buildSome(false);
    ASSERT_TRUE(doubles != nullptr && singles != nullptr);
    const int n = doubles->meshSize();
    const double step = 2. / (n - 1);
    const auto landing = [&](const std::vector<float>& mesh, double x, double y, int c) {
        const int i = std::min(n - 2, (int)((x + 1.) / step)), j = std::min(n - 2, (int)((y + 1.) / step));
        const double a = (x + 1.) / step - i, b = (y + 1.) / step - j;
        const float* const v = &mesh[2 * (j * n + i) + c];

        return (1. - b) * ((1. - a) * v[0] + a * v[2]) + b * ((1. - a) * v[2 * n] + a * v[2 * n + 2]);
    };
    int shortEdges = 0;
    for (const double fy : fields) {
        for (const double fx : fields) {
            TracedKernel a, b;
            doubles->kernel(u, fx, fy, 1, &a);
            singles->kernel(u, fx, fy, 1, &b);
            ASSERT_TRUE(a.valid && b.valid && a.rim.cuts);
            ASSERT_EQ((size_t)2 * n * n, a.mesh.size());
            ASSERT_EQ(a.mesh.size(), b.mesh.size());
            const auto lit = [&](double x, double y) { return x * x + y * y <= 1. && a.rim.edge(x, y) >= 0.; };
            for (int v = 0; v < n * n; ++v) {
                const double x = -1. + v % n * step, y = -1. + v / n * step, tenth = 0.1 * step;
                shortEdges += lit(x, y) && !(lit(x - tenth, y) && lit(x + tenth, y) && lit(x, y - tenth) && lit(x, y + tenth));
            }
            const int kSamples = 192;
            double apart = 0., extent = 0.;
            for (int s = 0; s < kSamples * kSamples; ++s) {
                const double x = 2. * (s % kSamples + 0.5) / kSamples - 1., y = 2. * (s / kSamples + 0.5) / kSamples - 1.;
                if (!lit(x, y)) {
                    continue;
                }
                const double ax = landing(a.mesh, x, y, 0), ay = landing(a.mesh, x, y, 1);
                const double bx = landing(b.mesh, x, y, 0), by = landing(b.mesh, x, y, 1);
                ASSERT_EQ(std::isnan(ax), std::isnan(bx)) << x << ", " << y;
                if (!std::isnan(ax)) {
                    apart = std::max(apart, std::hypot(ax - bx, ay - by));
                    extent = std::max(extent, std::hypot(ax, ay));
                }
            }
            EXPECT_GT(extent, 0.);
            EXPECT_LE(apart, std::max(5e-4, 0.01 * extent)) << fx << ", " << fy;
        }
    }
    EXPECT_GT(shortEdges, 0);
}

// The lobes shift each ray's landing and leave the bundle no mirror plane.
TEST(LensTableGridPrecision, Lobes)
{
    LensTableParams p = tripletParams();
    p.defocusStride = 3;
    p.terms.lobes = 0.04;
    p.terms.lobeCount = 3;
    p.terms.lobePower = 3.;
    expectGridPrecision(load(kTriplet), p);
}

TEST(LensTableGridPrecision, PhaseAndFrontFootprint)
{
    LensTableParams p = phaseParams(rampImage(256), 0.3);
    p.frontFootprint = true;
    expectGridPrecision(load(kTriplet), p);
}

// Heavy vignetting leaves slivers of light that only a pass from a neighbour reaches.
TEST(LensTableMesh, PassesReachLightTheGridMisses)
{
    LensTableParams p = draft();
    p.focalLengthMm = 25.;
    p.fNumber = 2.;
    p.fieldRadiusMm = 20.65;
    const Prescription lens = bundled("Cooke/s4i-25mm-t2");
    const std::shared_ptr<const LensTable> full = build(lens, p);
    p.meshPasses = 3;
    const std::shared_ptr<const LensTable> stopped = build(lens, p);
    p.meshPasses = 0;
    const std::shared_ptr<const LensTable> none = build(lens, p);
    ASSERT_TRUE(full != nullptr && stopped != nullptr && none != nullptr);
    EXPECT_EQ(0, lightLost(*full, *stopped));
    EXPECT_GT(lightLost(*full, *none), 0);
}
