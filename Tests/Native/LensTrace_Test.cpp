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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/LensTableCache.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"

using namespace Natron::Optics;
using Natron::BokehKernel;
using Natron::BokehShapeParams;
using Natron::BokehTracedParams;
using Natron::LensTrace::KernelLookup;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableCache;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;
using Natron::LensTrace::TracedKernel;

namespace {

const char* const kArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";
const char* const kAsphericId = "Nikon/Nikon 1 Nikkor 10mm f2.8";

LensDatabase&
database()
{
    static LensDatabase db(kArchive);

    return db;
}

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
classic(const std::string& id)
{
    Prescription lens;
    std::string error;
    EXPECT_TRUE(database().prescription(std::string(kClassicDesignsVendor) + "/" + id, &lens, &error)) << error;

    return lens;
}

std::shared_ptr<const LensTable>
build(const Prescription& lens,
      LensTableParams p)
{
    std::string error;
    std::shared_ptr<const LensTable> table = LensTable::build(lens, catalogue(), p, &error);
    EXPECT_NE(table, nullptr) << lens.id << ": " << error;

    return table;
}

using Point = std::pair<double, double>;

double
cross(const Point& o,
      const Point& a,
      const Point& b)
{
    return (a.first - o.first) * (b.second - o.second) - (a.second - o.second) * (b.first - o.first);
}

// Counter-clockwise, by Andrew's monotone chain.
std::vector<Point>
convexHull(std::vector<Point> pts)
{
    std::sort(pts.begin(), pts.end());
    if (pts.size() < 3) {
        return pts;
    }
    std::vector<Point> hull(2 * pts.size());
    size_t k = 0;
    for (const Point& p : pts) {
        while (k >= 2 && cross(hull[k - 2], hull[k - 1], p) <= 0.) {
            --k;
        }
        hull[k++] = p;
    }
    for (size_t i = pts.size() - 1, t = k + 1; i > 0; --i) {
        while (k >= t && cross(hull[k - 2], hull[k - 1], pts[i - 1]) <= 0.) {
            --k;
        }
        hull[k++] = pts[i - 1];
    }
    hull.resize(k - 1);

    return hull;
}

bool
insideHull(const std::vector<Point>& hull,
           const Point& p)
{
    for (size_t i = 0; i < hull.size(); ++i) {
        if (cross(hull[i], hull[(i + 1) % hull.size()], p) < 0.) {
            return false;
        }
    }

    return hull.size() >= 3;
}

// Whether a sensor point (mm, relative to the chief ray) is inside the kernel's outline: the unit
// stop disc cut by the rim outline, through the map and shift, at thin-lens radius rThin.
bool
insideOutline(const TracedKernel& k,
              double rThin,
              const Point& p)
{
    const double ex = p.first / rThin - k.shiftX, ey = p.second / rThin - k.shiftY;
    const double det = k.a[0] * k.a[3] - k.a[1] * k.a[2];
    const double x = (k.a[3] * ex - k.a[1] * ey) / det, y = (-k.a[2] * ex + k.a[0] * ey) / det;
    if (x * x + y * y > 1.) {
        return false;
    }

    return !k.rim.cuts || k.rim.edge(x, y) >= 0.;
}

// Where the stop inside a lookup's rim outline lands, in mm relative to the chief ray, sampled n x n
// over the stop: through its spot mesh, or without one through its outline, weighted by its ring
// profile.
void
lookupSpot(const LensTable& table,
           double u,
           const KernelLookup& k,
           int n,
           std::vector<Point>* pts,
           std::vector<double>* weights)
{
    const int m = k.meshSize;
    const double step = 2. / (m - 1);
    const double scale = table.thinLensRadiusAtInfinityMm();
    pts->clear();
    weights->clear();
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const double x = -1. + 2. * (i + 0.5) / n, y = -1. + 2. * (j + 0.5) / n;
            const double r = std::sqrt(x * x + y * y);
            if ((r > 1.) || (k.rim.cuts && k.rim.edge(x, y) < 0.)) {
                continue;
            }
            if (!k.useMesh) {
                const double rThin = scale * u;
                double w = 0.;
                for (int q = 0; q < k.nRings; ++q) {
                    w += r <= k.ringScale[q] ? k.ringWeight[q] : 0.;
                }
                pts->emplace_back(rThin * (k.a[0] * x + k.a[1] * y + k.shiftX), rThin * (k.a[2] * x + k.a[3] * y + k.shiftY));
                weights->push_back(std::max(0., w));
                continue;
            }
            const double fx = (x + 1.) / step, fy = (y + 1.) / step;
            const int ci = std::min(m - 2, (int)fx), cj = std::min(m - 2, (int)fy);
            const double a = fx - ci, b = fy - cj;
            const float* v00 = k.mesh + 2 * (cj * m + ci);
            const float* v10 = v00 + 2;
            const float* v01 = v00 + 2 * m;
            const float* v11 = v01 + 2;
            if (std::isnan(v00[0]) || std::isnan(v10[0]) || std::isnan(v01[0]) || std::isnan(v11[0])) {
                continue;
            }
            pts->emplace_back(scale * ((1. - b) * ((1. - a) * v00[0] + a * v10[0]) + b * ((1. - a) * v01[0] + a * v11[0])),
                              scale * ((1. - b) * ((1. - a) * v00[1] + a * v10[1]) + b * ((1. - a) * v01[1] + a * v11[1])));
            weights->push_back(1.);
        }
    }
}

struct SpotMatch {
    // Of the bins either set reaches.
    double iou = 0.;
    // Sum over the bins of the difference of the two normalised densities, 0 to 2.
    double l1 = 2.;
};

// Two spots binned on a g x g grid over the reference's bounds padded by an eighth on each side; the
// reference's points all weigh 1. Each axis is binned over its own extent: square bins leave a long
// thin spot a handful of columns across, where an edge a few percent off flips a whole column.
SpotMatch
matchSpots(const std::vector<Point>& pts,
           const std::vector<double>& weights,
           const std::vector<Point>& reference,
           int g)
{
    double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
    for (const Point& p : reference) {
        x0 = std::min(x0, p.first);
        x1 = std::max(x1, p.first);
        y0 = std::min(y0, p.second);
        y1 = std::max(y1, p.second);
    }
    const double wx = 1.25 * std::max(1e-9, x1 - x0), wy = 1.25 * std::max(1e-9, y1 - y0);
    const double cx = 0.5 * (x0 + x1) - 0.5 * wx, cy = 0.5 * (y0 + y1) - 0.5 * wy;
    std::vector<double> a((size_t)g * g, 0.), b((size_t)g * g, 0.);
    double sa = 0., sb = 0.;
    const auto bin = [&](const Point& p) {
        const int i = (int)std::floor((p.first - cx) / wx * g), j = (int)std::floor((p.second - cy) / wy * g);

        return (i >= 0) && (j >= 0) && (i < g) && (j < g) ? j * g + i : -1;
    };
    for (size_t i = 0; i < pts.size(); ++i) {
        sa += weights[i];
        const int k = bin(pts[i]);
        if ((k >= 0) && (weights[i] > 0.)) {
            a[k] += weights[i];
        }
    }
    for (const Point& p : reference) {
        sb += 1.;
        const int k = bin(p);
        if (k >= 0) {
            b[k] += 1.;
        }
    }
    SpotMatch r;
    if (!(sa > 0.) || !(sb > 0.)) {
        return r;
    }
    int both = 0, either = 0;
    r.l1 = 0.;
    for (size_t i = 0; i < a.size(); ++i) {
        both += (a[i] > 0.) && (b[i] > 0.);
        either += (a[i] > 0.) || (b[i] > 0.);
        r.l1 += std::fabs(a[i] / sa - b[i] / sb);
    }
    r.iou = either > 0 ? (double)both / either : 0.;

    return r;
}

// The lookup at (u, rho) against the reference PSF of a 400 x 400 bundle; false when the bundle
// misses the sensor. Against an 800 x 800 one, that bundle's own support IoU is at least 0.92 over
// the sweep's points, so it leaves the 0.9 bound its margin. A 283 x 283 one falls to 0.86 on the
// fisheye's thin folded spots, which fill few bins.
bool
matchLookup(const LensTable& table,
            double u,
            double rho,
            int channel,
            SpotMatch* out)
{
    std::vector<double> hx, hy;
    if (!table.tracePoint(u, rho, channel, 400, &hx, &hy) || hx.empty()) {
        return false;
    }
    std::vector<Point> fan;
    for (size_t i = 0; i < hx.size(); ++i) {
        fan.emplace_back(hx[i], hy[i]);
    }
    KernelLookup k = {};
    table.lookup(u, rho, channel, &k);
    // Denser than the bundle, so that the spot's sparse edges are reached as often.
    std::vector<Point> pts;
    std::vector<double> weights;
    lookupSpot(table, u, k, 600, &pts, &weights);
    *out = matchSpots(pts, weights, fan, 32);

    return true;
}

} // namespace

TEST(LensTraceFocus, EveryClassicDesignFocusesAtFiveMetresAndBuildsATable)
{
    int classics = 0;
    for (const LensInfo& info : database().lenses()) {
        if (info.vendor != kClassicDesignsVendor) {
            continue;
        }
        ++classics;
        Prescription lens;
        std::string error;
        ASSERT_TRUE(database().prescription(info.id, &lens, &error)) << error;
        LensTableParams p;
        p.focalLengthMm = info.focalLength;
        p.fNumber = 4.;
        p.focusDistanceMm = 5000.;
        p.colour = false;
        const std::shared_ptr<const LensTable> table = build(lens, p);
        ASSERT_NE(table, nullptr) << info.id;
        EXPECT_GT(table->backFocusMm(), 0.) << info.id;
        EXPECT_GE(table->effectiveFNumber(), 4. - 1e-9) << info.id;
        TracedKernel k;
        table->kernel(0.5, 0., 1, &k);
        EXPECT_TRUE(k.valid) << info.id;
        EXPECT_LT(table->failedEntries(), (int)(table->uAxis().size() * table->rhoAxis().size())) << info.id;
    }
    EXPECT_EQ(9, classics);
}

// At f/16 the double-Gauss is close to aberration-free on axis, so its blur is the thin-lens circle
// of confusion. A uniform disc of radius R has an RMS radius of R / sqrt(2).
TEST(LensTrace, OnAxisAtSmallApertureTheBlurIsTheThinLensCircleOfConfusion)
{
    LensTableParams p;
    p.focalLengthMm = 50.;
    p.fNumber = 16.;
    p.focusDistanceMm = 5000.;
    p.colour = false;
    const std::shared_ptr<const LensTable> table = build(classic("dgauss50"), p);
    ASSERT_NE(table, nullptr);
    EXPECT_NEAR(16., table->effectiveFNumber(), 1e-9);
    const double rInf = 0.5 * 50. * 50. / (16. * (5000. - 50.));
    EXPECT_NEAR(rInf, table->thinLensRadiusAtInfinityMm(), 1e-12);
    for (const double u : { -1., 0.5 }) {
        TracedKernel k;
        table->kernel(u, 0., 1, &k);
        ASSERT_TRUE(k.valid) << u;
        EXPECT_NEAR(1., std::sqrt(std::fabs(k.a[0] * k.a[3] - k.a[1] * k.a[2])), 0.05) << u;

        std::vector<double> hx, hy;
        ASSERT_TRUE(table->tracePoint(u, 0., 1, 96, &hx, &hy)) << u;
        ASSERT_GT(hx.size(), 1000u) << u;
        double mx = 0., my = 0.;
        for (size_t i = 0; i < hx.size(); ++i) {
            mx += hx[i];
            my += hy[i];
        }
        mx /= hx.size();
        my /= hy.size();
        double ms = 0.;
        for (size_t i = 0; i < hx.size(); ++i) {
            ms += (hx[i] - mx) * (hx[i] - mx) + (hy[i] - my) * (hy[i] - my);
        }
        const double traced = std::sqrt(2. * ms / hx.size());
        EXPECT_NEAR(1., traced / (rInf * std::fabs(u)), 0.05) << u;
    }
}

// The outline is nearly convex (a disc cut by the rims' outline, through an affine map), and so is
// the footprint of the rays that pass every rim; a fine grid makes its hull's area loss small. The
// affine outline models a defocus-dominated blur: off axis close to focus and wide open, field
// curvature and astigmatism dominate and the footprint is no longer an affine image of the stop, so
// the comparison is made where the defocus dominates.
TEST(LensTrace, KernelOutlinesAgreeWithTracedRayFootprints)
{
    LensTableParams p;
    p.focalLengthMm = 100.;
    p.fNumber = 8.;
    p.focusDistanceMm = 5000.;
    p.colour = false;
    const std::shared_ptr<const LensTable> table = build(classic("petzval100"), p);
    ASSERT_NE(table, nullptr);
    const double u = 0.8;
    const double rThin = table->thinLensRadiusAtInfinityMm() * u;
    for (const double rho : { 0., 0.8 }) {
        TracedKernel k;
        table->kernel(u, rho, 1, &k);
        ASSERT_TRUE(k.valid) << rho;
        std::vector<double> hx, hy;
        ASSERT_TRUE(table->tracePoint(u, rho, 1, 200, &hx, &hy)) << rho;
        std::vector<Point> pts;
        double x0 = 1e30, x1 = -1e30, y0 = 1e30, y1 = -1e30;
        for (size_t i = 0; i < hx.size(); ++i) {
            pts.emplace_back(hx[i], hy[i]);
            x0 = std::min(x0, hx[i]);
            x1 = std::max(x1, hx[i]);
            y0 = std::min(y0, hy[i]);
            y1 = std::max(y1, hy[i]);
        }
        const std::vector<Point> hull = convexHull(pts);
        ASSERT_GE(hull.size(), 3u) << rho;
        const double pad = 0.5 * std::max(x1 - x0, y1 - y0);
        x0 -= pad;
        x1 += pad;
        y0 -= pad;
        y1 += pad;
        const int n = 400;
        int both = 0, either = 0;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < n; ++i) {
                const Point q { x0 + (x1 - x0) * (i + 0.5) / n, y0 + (y1 - y0) * (j + 0.5) / n };
                const bool a = insideOutline(k, rThin, q), b = insideHull(hull, q);
                both += a && b;
                either += a || b;
            }
        }
        ASSERT_GT(either, 0) << rho;
        EXPECT_GT((double)both / either, 0.9) << rho;
    }
}

TEST(LensTrace, ADatabaseAsphericLensBuildsATable)
{
    const LensInfo* info = database().find(kAsphericId);
    ASSERT_NE(info, nullptr);
    ASSERT_TRUE(info->aspheric);
    Prescription lens;
    std::string error;
    ASSERT_TRUE(database().prescription(kAsphericId, &lens, &error)) << error;
    LensTableParams p;
    p.focalLengthMm = info->focalLength;
    p.fNumber = 4.;
    p.focusDistanceMm = 2000.;
    // The Nikon 1 format's half diagonal.
    p.fieldRadiusMm = 7.95;
    p.colour = true;
    const std::shared_ptr<const LensTable> aspheric = build(lens, p);
    ASSERT_NE(aspheric, nullptr);
    EXPECT_TRUE(aspheric->chromatic());
    TracedKernel k;
    aspheric->kernel(0.5, 0., 1, &k);
    EXPECT_TRUE(k.valid);
    EXPECT_GT(aspheric->mapSize(), 0);

    p.useAspheric = false;
    const std::shared_ptr<const LensTable> spherical = build(lens, p);
    ASSERT_NE(spherical, nullptr);
    EXPECT_NE(aspheric->backFocusMm(), spherical->backFocusMm());
}

TEST(LensTrace, AStoplessLensIsRefused)
{
    Prescription lens = classic("dgauss50");
    lens.surfaces[lens.stopIndex()].type = SurfaceType::Standard;
    std::string error;
    EXPECT_EQ(LensTable::build(lens, catalogue(), LensTableParams(), &error), nullptr);
    EXPECT_FALSE(error.empty());
}

TEST(LensTrace, ColourTracesEachChannelAtItsOwnWavelength)
{
    LensTableParams p;
    p.fNumber = 2.;
    const std::shared_ptr<const LensTable> table = build(classic("dgauss50"), p);
    ASSERT_NE(table, nullptr);
    TracedKernel red, blue;
    table->kernel(0.5, 0., 0, &red);
    table->kernel(0.5, 0., 2, &blue);
    EXPECT_NE(red.a[0], blue.a[0]);

    p.colour = false;
    const std::shared_ptr<const LensTable> mono = build(classic("dgauss50"), p);
    ASSERT_NE(mono, nullptr);
    EXPECT_FALSE(mono->chromatic());
    mono->kernel(0.5, 0., 0, &red);
    mono->kernel(0.5, 0., 2, &blue);
    EXPECT_EQ(red.a[0], blue.a[0]);
}

TEST(LensTrace, ACancelledBuildReturnsNoTable)
{
    std::string error;
    EXPECT_EQ(LensTable::build(classic("dgauss50"), catalogue(), LensTableParams(), &error, [] { return true; }), nullptr);
    EXPECT_EQ(std::string("cancelled"), error);
}

TEST(LensTrace, SpotMeshesFollowTheTracedSpotWhereTheOutlineCannot)
{
    LensTableParams p;
    p.fNumber = 2.;
    const std::shared_ptr<const LensTable> table = build(classic("dgauss50"), p);
    ASSERT_NE(table, nullptr);
    const int n = table->meshSize();
    EXPECT_EQ(n, TracedKernel::kMeshHigh);
    EXPECT_GT(table->meshEntries(), 0);
    EXPECT_EQ(table->meshBytes(), (size_t)table->meshEntries() * 2 * n * n * sizeof(float));
    // Off the table's field axis, and between the entries either side of focus.
    const double at[3][2] = { { 0.5, 1. }, { 0.3, 0.95 }, { 0.02, 0.9 } };
    for (const auto& q : at) {
        KernelLookup k = {};
        table->lookup(q[0], q[1], 1, &k);
        ASSERT_TRUE(k.useMesh) << q[0] << " " << q[1];
        EXPECT_EQ(k.meshSize, n);
        SpotMatch m;
        ASSERT_TRUE(matchLookup(*table, q[0], q[1], 1, &m)) << q[0] << " " << q[1];
        EXPECT_GE(m.iou, 0.9) << q[0] << " " << q[1];
    }
    for (size_t iu = 0; iu < table->uAxis().size(); ++iu) {
        for (size_t ir = 0; ir < table->rhoAxis().size(); ++ir) {
            TracedKernel k;
            table->kernel(table->uAxis()[iu], table->rhoAxis()[ir], 1, &k);
            if (!k.mesh.empty()) {
                EXPECT_EQ(k.mesh.size(), (size_t)(2 * n * n));
            }
        }
    }

    p.quality = LensTableQuality::Draft;
    const std::shared_ptr<const LensTable> draft = build(classic("dgauss50"), p);
    ASSERT_NE(draft, nullptr);
    EXPECT_EQ(draft->meshSize(), TracedKernel::kMeshDraft);
    EXPECT_LT(draft->rhoAxis().size(), table->rhoAxis().size());
    EXPECT_EQ(draft->meshBytes(), (size_t)draft->meshEntries() * 2 * TracedKernel::kMeshDraft * TracedKernel::kMeshDraft * sizeof(float));

    p.quality = LensTableQuality::High;
    p.spotMeshes = false;
    const std::shared_ptr<const LensTable> plain = build(classic("dgauss50"), p);
    ASSERT_NE(plain, nullptr);
    EXPECT_EQ(plain->meshBytes(), 0u);
    KernelLookup k = {};
    plain->lookup(0.5, 1., 1, &k);
    EXPECT_FALSE(k.useMesh);
}

namespace {

// The sweep's two stops; the cost is taken at the first, wide open: a table traces as many rays at
// any stop.
const double kSweepStops[2] = { 2., 8. };

LensTableParams
sweepParams(const LensInfo& info,
            double stop)
{
    LensTableParams p;
    p.focalLengthMm = info.focalLength;
    p.fNumber = stop;
    p.focusDistanceMm = 5000.;
    p.colour = true;

    return p;
}

template <typename F>
void
forEachInParallel(size_t n,
                  const F& f)
{
    std::atomic<size_t> next(0);
    std::vector<std::thread> pool;
    const int nT = std::clamp((int)std::thread::hardware_concurrency(), 1, 16);
    for (int t = 0; t < nT; ++t) {
        pool.emplace_back([&] {
            for (size_t i = next++; i < n; i = next++) {
                f(i);
            }
        });
    }
    for (std::thread& t : pool) {
        t.join();
    }
}

struct SweepTable {
    std::string name;
    std::shared_ptr<const LensTable> table;
};

// Every classic design's table at kSweepStops[stop], built once per process for the sweep and
// reach checks at that stop.
const std::vector<SweepTable>&
sweepTables(int stop)
{
    static std::vector<SweepTable> tables[2];
    static bool built[2] = { false, false };
    if (!built[stop]) {
        built[stop] = true;
        for (const LensInfo& info : database().lenses()) {
            if (info.vendor != kClassicDesignsVendor) {
                continue;
            }
            Prescription lens;
            std::string error;
            EXPECT_TRUE(database().prescription(info.id, &lens, &error)) << error;
            tables[stop].push_back({ info.id.substr(info.id.rfind('/') + 1), build(lens, sweepParams(info, kSweepStops[stop])) });
        }
    }

    return tables[stop];
}

// Prints one LensTraceSweep line per lens, rho, u and channel, for the record of the table's
// accuracy.
void
expectLookupsMatchTheirTracedSpots(int stop)
{
    const std::vector<SweepTable>& tables = sweepTables(stop);
    ASSERT_EQ(9u, tables.size());
    const double rhos[4] = { 0., 0.5, 0.9, 1. };
    const double us[5] = { -1., -0.1, 0.02, 0.1, 0.5 };
    struct Job {
        size_t table;
        double rho, u;
        int channel;
        bool traced;
        SpotMatch match;
    };
    std::vector<Job> jobs;
    for (size_t t = 0; t < tables.size(); ++t) {
        ASSERT_NE(tables[t].table, nullptr) << tables[t].name;
        for (double rho : rhos) {
            for (double u : us) {
                for (int c = 0; c < 3; ++c) {
                    jobs.push_back({ t, rho, u, c, false, SpotMatch() });
                }
            }
        }
    }
    forEachInParallel(jobs.size(), [&](size_t i) {
        Job& j = jobs[i];
        j.traced = matchLookup(*tables[j.table].table, j.u, j.rho, j.channel, &j.match);
    });

    double worstIoU = 1., worstL1 = 0.;
    for (const Job& j : jobs) {
        const LensTable& table = *tables[j.table].table;
        const std::string& name = tables[j.table].name;
        if (!j.traced) {
            std::printf("LensTraceSweep lens=%s f=%.2f rho=%.2f u=%+.2f ch=%d empty\n",
                        name.c_str(), table.effectiveFNumber(), j.rho, j.u, j.channel);
            continue;
        }
        std::printf("LensTraceSweep lens=%s f=%.2f rho=%.2f u=%+.2f ch=%d iou=%.3f l1=%.3f\n",
                    name.c_str(), table.effectiveFNumber(), j.rho, j.u, j.channel, j.match.iou, j.match.l1);
        worstIoU = std::min(worstIoU, j.match.iou);
        worstL1 = std::max(worstL1, j.match.l1);
        EXPECT_GE(j.match.iou, 0.9) << name << " f/" << kSweepStops[stop] << " rho " << j.rho << " u " << j.u << " channel " << j.channel;
        EXPECT_LE(j.match.l1, 0.15) << name << " f/" << kSweepStops[stop] << " rho " << j.rho << " u " << j.u << " channel " << j.channel;
    }
    std::printf("LensTraceSweepWorst f/%g iou=%.3f l1=%.3f\n", kSweepStops[stop], worstIoU, worstL1);
    std::fflush(stdout);
}

/**
 * @brief Checks that the halo ZDefocus gives each table's lookups from its reach cuts off no more
 * than LensTable::kReachTail of their kernels' weight, across the field, past both ends of the
 * table, at two lens characters, at a stop scaled up as without Clamp To Lens, and with the
 * thin-lens radius held down as Max Size does; and without a radius at infinity, as when the circle
 * of confusion there is unknown. Prints, per lens, the reach, the largest halo over the larger of
 * the thin-lens radii and the most weight cut off.
 **/
void
expectKernelsWithinTheirBound(int stop)
{
    const std::vector<SweepTable>& tables = sweepTables(stop);
    ASSERT_EQ(9u, tables.size());
    const double rhos[3] = { 0., 0.9, 1. };
    const double us[9] = { -6., -4., -1., -0.1, 0.02, 0.1, 0.5, 1.5, 4. };
    const double inf = 6.;
    struct Sample {
        size_t table;
        double rho, u;
        int channel;
        std::unique_ptr<KernelLookup> lookup;
    };
    std::vector<Sample> points;
    for (size_t t = 0; t < tables.size(); ++t) {
        ASSERT_NE(tables[t].table, nullptr) << tables[t].name;
        for (double rho : rhos) {
            for (double u : us) {
                for (int c = 0; c < 3; ++c) {
                    points.push_back({ t, rho, u, c, nullptr });
                }
            }
        }
    }
    forEachInParallel(points.size(), [&](size_t i) {
        Sample& pt = points[i];
        pt.lookup.reset(new KernelLookup());
        tables[pt.table].table->lookup(pt.u, pt.rho, pt.channel, pt.lookup.get());
    });

    struct Job {
        size_t point;
        double radius, radiusAtInfinity, character, stopScale;
        int halo, bound;
        double clipped;
    };
    std::vector<Job> jobs;
    for (size_t i = 0; i < points.size(); ++i) {
        const double u = points[i].u;
        for (double character : { 1., 0.5 }) {
            for (double stopScale : { 1., 1.5 }) {
                const double thin = std::abs(u) * inf;
                jobs.push_back({ i, thin, inf, character, stopScale, 0, 0, 0. });
                jobs.push_back({ i, 0.5 * thin, inf, character, stopScale, 0, 0, 0. });
                if (std::abs(u) == 4.) {
                    jobs.push_back({ i, inf, 0., character, stopScale, 0, 0, 0. });
                }
            }
        }
    }
    // At full character a spot mesh draws the kernel from the radius at infinity alone, so there
    // the thin-lens radius held down by Max Size gives the same kernel whenever it gives the same
    // bound, and that kernel is drawn once.
    std::map<std::tuple<size_t, double, double, double, int, double>, size_t> firstOf;
    std::vector<size_t> drawn(jobs.size());
    std::vector<size_t> distinct;
    for (size_t i = 0; i < jobs.size(); ++i) {
        Job& j = jobs[i];
        const Sample& pt = points[j.point];
        const double reach = tables[pt.table].table->reach(pt.u, j.radius, j.radiusAtInfinity);
        j.bound = BokehKernel::tracedExtent(j.radius, j.stopScale * reach, j.character);
        const bool meshAlone = pt.lookup->useMesh && (j.radiusAtInfinity > 0.) && (j.character >= 1.);
        const auto key = std::make_tuple(j.point, j.character, j.stopScale, j.radiusAtInfinity, j.bound, meshAlone ? -1. : j.radius);
        const auto found = firstOf.emplace(key, i);
        drawn[i] = found.first->second;
        if (found.second) {
            distinct.push_back(i);
        }
    }
    // The widest kernels take far the longest to splat; started first, they don't leave the
    // pool waiting on one of them at the end.
    std::stable_sort(distinct.begin(), distinct.end(), [&jobs](size_t a, size_t b) {
        return jobs[a].bound * jobs[a].stopScale > jobs[b].bound * jobs[b].stopScale;
    });
    forEachInParallel(distinct.size(), [&](size_t d) {
        Job& j = jobs[distinct[d]];
        const Sample& pt = points[j.point];
        KernelLookup* lookup = pt.lookup.get();
        std::unique_ptr<KernelLookup> scaled;
        if (j.stopScale != 1.) {
            scaled.reset(new KernelLookup(*lookup));
            for (double& a : scaled->a) {
                a *= j.stopScale;
            }
            scaled->shiftX *= j.stopScale;
            scaled->shiftY *= j.stopScale;
            lookup = scaled.get();
        }
        BokehTracedParams traced;
        traced.character = j.character;
        traced.fieldX = 0.6 * pt.rho;
        traced.fieldY = 0.8 * pt.rho;
        traced.beyondFocus = pt.u > 0.;
        traced.radiusAtInfinityX = j.stopScale * j.radiusAtInfinity;
        traced.radiusAtInfinityY = j.stopScale * j.radiusAtInfinity;
        traced.maxHaloX = j.bound;
        traced.maxHaloY = j.bound;
        const BokehKernel kernel = BokehKernel::fromTraced(*lookup, j.radius, j.radius, BokehShapeParams(), traced, &j.clipped);
        j.halo = std::max(kernel.haloX(), kernel.haloY());
    });
    for (size_t i = 0; i < jobs.size(); ++i) {
        jobs[i].halo = jobs[drawn[i]].halo;
        jobs[i].clipped = jobs[drawn[i]].clipped;
    }

    std::vector<double> widest(tables.size(), 0.), mostClipped(tables.size(), 0.);
    for (const Job& j : jobs) {
        const Sample& pt = points[j.point];
        const std::string& name = tables[pt.table].name;
        mostClipped[pt.table] = std::max(mostClipped[pt.table], j.clipped);
        EXPECT_LE(j.clipped, LensTable::kReachTail) << name << " f/" << kSweepStops[stop] << " rho " << pt.rho << " u " << pt.u << " channel " << pt.channel
                                                    << " radius " << j.radius << " at infinity " << j.radiusAtInfinity << " character " << j.character
                                                    << " stop scale " << j.stopScale;
        if (j.stopScale == 1.) {
            widest[pt.table] = std::max(widest[pt.table], j.halo / std::max({ j.radius, j.radiusAtInfinity, 1. }));
        }
    }
    for (size_t t = 0; t < tables.size(); ++t) {
        const LensTable& table = *tables[t].table;
        std::printf("LensTraceReach lens=%s f=%.2f abs_max=%.3f rel_end=%.3f widest_over_radius=%.3f most_clipped=%.2e\n",
                    tables[t].name.c_str(), table.effectiveFNumber(), table.absMax(), table.relEnd(), widest[t], mostClipped[t]);
    }
    std::fflush(stdout);
} // expectKernelsWithinTheirBound

double
msSince(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

} // namespace

// Prints one LensTraceCost line per lens, for the record of the table's cost: built with and without
// spot meshes, and at Draft quality. Each build is timed alone, as each already uses every core.
TEST(LensTraceCost, EveryClassicDesignsBuildCostIsRecorded)
{
    int classics = 0;
    for (const LensInfo& info : database().lenses()) {
        if (info.vendor != kClassicDesignsVendor) {
            continue;
        }
        ++classics;
        Prescription lens;
        std::string error;
        ASSERT_TRUE(database().prescription(info.id, &lens, &error)) << error;
        const std::string name = info.id.substr(info.id.rfind('/') + 1);
        LensTableParams p = sweepParams(info, kSweepStops[0]);

        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        const std::shared_ptr<const LensTable> table = build(lens, p);
        const double buildMs = msSince(t0);
        ASSERT_NE(table, nullptr) << info.id;

        p.spotMeshes = false;
        t0 = std::chrono::steady_clock::now();
        const std::shared_ptr<const LensTable> plain = build(lens, p);
        const double plainMs = msSince(t0);
        ASSERT_NE(plain, nullptr) << info.id;

        p.spotMeshes = true;
        p.quality = LensTableQuality::Draft;
        t0 = std::chrono::steady_clock::now();
        const std::shared_ptr<const LensTable> draft = build(lens, p);
        const double draftMs = msSince(t0);
        ASSERT_NE(draft, nullptr) << info.id;

        const size_t entries = 3 * table->uAxis().size() * table->rhoAxis().size();
        const size_t draftEntries = 3 * draft->uAxis().size() * draft->rhoAxis().size();
        std::printf("LensTraceCost lens=%s f=%.2f build_ms=%.1f build_nomesh_ms=%.1f mesh_bytes=%zu mesh_entries=%d entries=%zu "
                    "draft_build_ms=%.1f draft_mesh_bytes=%zu draft_mesh_entries=%d draft_entries=%zu\n",
                    name.c_str(), table->effectiveFNumber(), buildMs, plainMs, table->meshBytes(), table->meshEntries(), entries,
                    draftMs, draft->meshBytes(), draft->meshEntries(), draftEntries);
        std::fflush(stdout);
    }
    EXPECT_EQ(9, classics);
}

// Each suite is a ctest entry with its own timeout, so the sweep and reach checks are split by stop:
// the wide-open reach check alone takes most of one. Tables built for a stop serve both checks when
// they run in one process.
TEST(LensTraceSweepWideOpen, EveryClassicDesignsLookupMatchesItsTracedSpot)
{
    expectLookupsMatchTheirTracedSpots(0);
}

TEST(LensTraceSweepStoppedDown, EveryClassicDesignsLookupMatchesItsTracedSpot)
{
    expectLookupsMatchTheirTracedSpots(1);
}

TEST(LensTraceReachWideOpen, EveryClassicDesignsKernelsAreWithinTheirReach)
{
    expectKernelsWithinTheirBound(0);
}

TEST(LensTraceReachStoppedDown, EveryClassicDesignsKernelsAreWithinTheirReach)
{
    expectKernelsWithinTheirBound(1);
}

TEST(LensTrace, ABuildCancelledPartWayReturnsNoTable)
{
    std::atomic<int> polls { 0 };
    std::string error;
    EXPECT_EQ(LensTable::build(classic("dgauss50"), catalogue(), LensTableParams(), &error, [&polls] { return ++polls > 20; }), nullptr);
    EXPECT_EQ(std::string("cancelled"), error);
}

TEST(LensTrace, WideOpenAtTheCornerADoubleGaussIsCutByARim)
{
    LensTableParams p;
    p.fNumber = 2.;
    p.colour = false;
    const std::shared_ptr<const LensTable> table = build(classic("dgauss50"), p);
    ASSERT_NE(table, nullptr);
    for (const double u : { -1., 1. }) {
        KernelLookup k;
        table->lookup(u, 0.85, 1, &k);
        ASSERT_TRUE(k.rim.cuts) << u;
        // The share of the stop the rims cut away.
        const int n = 200;
        int inStop = 0, kept = 0;
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < n; ++i) {
                const double x = -1. + 2. * (i + 0.5) / n, y = -1. + 2. * (j + 0.5) / n;
                if (x * x + y * y > 1.) {
                    continue;
                }
                ++inStop;
                kept += k.rim.edge(x, y) >= 0.;
            }
        }
        EXPECT_LT((double)kept / inStop, 0.9) << u;
        EXPECT_LT(k.energy, 0.9) << u;
    }
}

TEST(LensTrace, TheCacheTracesEachTableOnce)
{
    LensTableCache cache(4);
    const Prescription lens = classic("dgauss50");
    LensTableParams p;
    p.colour = false;
    std::string error;
    const std::shared_ptr<const LensTable> a = cache.get(lens, catalogue(), p, &error);
    ASSERT_NE(a, nullptr) << error;
    EXPECT_EQ(cache.get(lens, catalogue(), p, &error), a);
    EXPECT_EQ(cache.buildCount(), 1);

    LensTableParams stopped = p;
    stopped.fNumber = 5.6;
    const std::shared_ptr<const LensTable> b = cache.get(lens, catalogue(), stopped, &error);
    ASSERT_NE(b, nullptr) << error;
    EXPECT_NE(b, a);
    EXPECT_EQ(cache.buildCount(), 2);
    EXPECT_EQ(cache.get(lens, catalogue(), p, &error), a);
    EXPECT_EQ(cache.buildCount(), 2);
}

// The bench reads the log's lines as key=value pairs.
TEST(LensTrace, TheBuildLogsLineHasEveryField)
{
    const std::string path = (std::filesystem::temp_directory_path() / ("lens-table-" + std::to_string(::getpid()) + ".log")).string();
    std::remove(path.c_str());
    const Prescription lens = classic("triplet50");
    LensTableParams p;
    p.quality = LensTableQuality::Draft;
    p.colour = false;
    p.defocusStride = 4;
    std::string error;
    // A device that leaves every entry to the build.
    LensTableCache cache(4);
    cache.setBuildLogForTests(path);
    size_t left = 0;
    cache.setGridTracerForTests([&](const Natron::LensTrace::LensGridJob& job, std::vector<Natron::LensTrace::LensGridPoint>* points, const std::function<bool()>&) {
        points->assign(job.tasks.size(), {});
        for (size_t t = 0; t < job.tasks.size(); ++t) {
            (*points)[t].status = t % 2 ? 4 : 2;
        }
        left = job.tasks.size();

        return true;
    });
    ASSERT_NE(cache.get(lens, catalogue(), p, &error), nullptr) << error;

    std::ifstream file(path);
    std::string line, more;
    ASSERT_TRUE(bool(std::getline(file, line)));
    EXPECT_FALSE(bool(std::getline(file, more)));
    file.close();
    std::remove(path.c_str());
    std::istringstream words(line);
    std::string word;
    words >> word;
    EXPECT_EQ("lens-table", word);
    std::map<std::string, double> fields;
    while (words >> word) {
        const size_t equals = word.find('=');
        ASSERT_NE(std::string::npos, equals) << word;
        char* end = nullptr;
        const double value = std::strtod(word.c_str() + equals + 1, &end);
        EXPECT_TRUE(end && *end == 0 && end != word.c_str() + equals + 1) << word;
        EXPECT_TRUE(fields.emplace(word.substr(0, equals), value).second) << word;
    }
    for (const char* name : { "build_ms", "device", "ok", "cancelled", "focus_mm", "f_number", "colour", "quality",
                              "focus_ms", "search_ms", "tracer_ms", "fit_ms", "mesh_ms", "extend_ms", "reach_ms", "other_ms",
                              "submits", "batch_work", "new_allocs", "acquire_ms", "pack_ms", "upload_ms", "record_ms", "wait_ms", "download_ms", "unpack_ms",
                              "gpu_trace_ms", "gpu_outline_ms", "gpu_aim_ms", "gpu_sweep_ms", "gpu_finish_ms",
                              "remade_norays", "remade_nobase", "remade_sliver" }) {
        EXPECT_EQ(1u, fields.count(name)) << name;
    }
    EXPECT_EQ(34u, fields.size()) << line;
    const double stages = fields["focus_ms"] + fields["search_ms"] + fields["tracer_ms"] + fields["fit_ms"] + fields["mesh_ms"] + fields["extend_ms"] + fields["reach_ms"] + fields["other_ms"];
    EXPECT_NEAR(fields["build_ms"], stages, 0.01 + 0.01 * fields["build_ms"]);
    EXPECT_GT(fields["remade_norays"], 0.);
    EXPECT_GT(fields["remade_nobase"], 0.);
    EXPECT_LE(fields["remade_norays"] + fields["remade_nobase"], (double)left);
}

// Each option that changes a bake has its own place in the key: a table made with one of them is never
// served for another.
TEST(LensTrace, TheCacheKeepsEachOptionsTableApart)
{
    LensTableCache cache(4);
    const Prescription lens = classic("triplet50");
    LensTableParams plain;
    plain.quality = LensTableQuality::Draft;
    plain.colour = false;
    plain.defocusStride = 4;
    plain.spotMeshes = true;
    LensTableParams slopes = plain, footprint = plain, doubles = plain, both = plain, terms = plain;
    slopes.phaseSlopes = true;
    footprint.frontFootprint = true;
    doubles.doubleGrids = true;
    both.phaseSlopes = both.doubleGrids = true;
    terms.terms.coma = 0.1;
    std::string error;
    const std::shared_ptr<const LensTable> made = cache.get(lens, catalogue(), slopes, &error);
    ASSERT_NE(made, nullptr) << error;
    EXPECT_EQ(cache.peek(lens, catalogue(), slopes), made);
    EXPECT_EQ(cache.peek(lens, catalogue(), plain), nullptr);
    EXPECT_EQ(cache.peek(lens, catalogue(), footprint), nullptr);
    EXPECT_EQ(cache.peek(lens, catalogue(), doubles), nullptr);
    EXPECT_EQ(cache.peek(lens, catalogue(), both), nullptr);
    EXPECT_EQ(cache.peek(lens, catalogue(), terms), nullptr);
}

// The lobes' angle and their facing the centre only weigh the baked lobe tables at lookup.
TEST(LensTrace, TheCacheTracesLobesOnceForEveryAngle)
{
    LensTableCache cache(4);
    const Natron::LensTrace::LensGridTracer declines = [](const Natron::LensTrace::LensGridJob&, std::vector<Natron::LensTrace::LensGridPoint>*, const std::function<bool()>&) { return false; };
    cache.setGridTracerForTests(declines);
    const Prescription lens = classic("dgauss50");
    LensTableParams p;
    p.colour = false;
    p.quality = LensTableQuality::Draft;
    p.terms.lobes = 0.05;
    p.terms.lobeCount = 3.;
    p.terms.lobePower = 3.;
    std::string error;
    const std::shared_ptr<const LensTable> a = cache.get(lens, catalogue(), p, &error);
    ASSERT_NE(a, nullptr) << error;

    LensTableParams turned = p;
    turned.terms.lobeAngle = 1.1;
    turned.terms.lobesFaceCenter = true;
    const std::shared_ptr<const LensTable> b = cache.get(lens, catalogue(), turned, &error);
    ASSERT_NE(b, nullptr) << error;
    EXPECT_EQ(cache.buildCount(), 1);
    EXPECT_EQ(b->serial(), a->serial());
    EXPECT_EQ(b->params().terms.lobeAngle, 1.1);
    EXPECT_TRUE(b->params().terms.lobesFaceCenter);
    EXPECT_EQ(a->params().terms.lobeAngle, 0.);
    const std::shared_ptr<const LensTable> peeked = cache.peek(lens, catalogue(), turned);
    ASSERT_NE(peeked, nullptr);
    EXPECT_EQ(peeked->params().terms.lobeAngle, 1.1);

    // The shared bake looks up exactly as a table traced for the turned lobes. Without a tracer the
    // sine lobes, which are not mirror symmetric, have each chief ray followed from the axis instead of
    // from the last object plane's. The two searches stop at slightly different points inside the same
    // tolerance, so those landings agree only to a share of the mesh's extent.
    constexpr double kSearchShare = 1e-5;
    const std::shared_ptr<const LensTable> direct = LensTable::build(lens, catalogue(), turned, &error, {}, declines);
    ASSERT_NE(direct, nullptr) << error;
    const std::shared_ptr<const LensTable> untraced = LensTable::build(lens, catalogue(), turned, &error);
    ASSERT_NE(untraced, nullptr) << error;
    std::unique_ptr<KernelLookup> x(new KernelLookup()), y(new KernelLookup()), z(new KernelLookup()), plain(new KernelLookup());
    double turnedApart = 0.;
    for (double angle : { 0.3, 1.9, 4. }) {
        b->lookupAtAngle(-0.5, 0.7, 1, angle, x.get());
        direct->lookupAtAngle(-0.5, 0.7, 1, angle, y.get());
        untraced->lookupAtAngle(-0.5, 0.7, 1, angle, z.get());
        a->lookupAtAngle(-0.5, 0.7, 1, angle, plain.get());
        ASSERT_TRUE(x->useMesh && y->useMesh && z->useMesh && plain->useMesh);
        ASSERT_EQ(x->meshSize, y->meshSize);
        ASSERT_EQ(x->meshSize, z->meshSize);
        double extent = 0., apart = 0.;
        for (int i = 0; i < 2 * x->meshSize * x->meshSize; ++i) {
            EXPECT_EQ(std::isnan(x->mesh[i]), std::isnan(z->mesh[i])) << "angle " << angle << " value " << i;
            if (std::isnan(y->mesh[i])) {
                EXPECT_TRUE(std::isnan(x->mesh[i]));
                continue;
            }
            EXPECT_EQ(x->mesh[i], y->mesh[i]) << "angle " << angle << " value " << i;
            if (!std::isnan(z->mesh[i])) {
                extent = std::max(extent, (double)std::fabs(z->mesh[i]));
                apart = std::max(apart, (double)std::fabs(x->mesh[i] - z->mesh[i]));
            }
            if (!std::isnan(plain->mesh[i])) {
                turnedApart = std::max(turnedApart, (double)std::fabs(x->mesh[i] - plain->mesh[i]));
            }
        }
        EXPECT_GT(extent, 0.);
        EXPECT_LE(apart, kSearchShare * extent) << "angle " << angle;
    }
    EXPECT_GT(turnedApart, 1e-3) << "the turned lobes are not the unturned ones";
}

TEST(LensTrace, ConcurrentRequestsForOneTableTraceItOnce)
{
    LensTableCache cache;
    const Prescription lens = classic("dgauss50");
    LensTableParams p;
    p.fNumber = 4.;
    p.colour = false;
    const int threads = 8;
    std::vector<std::shared_ptr<const LensTable>> tables(threads);
    std::atomic<int> ready { 0 };
    std::vector<std::thread> workers;
    for (int i = 0; i < threads; ++i) {
        workers.emplace_back([&, i] {
            ++ready;
            while (ready.load() < threads) {
                std::this_thread::yield();
            }
            std::string error;
            tables[(size_t)i] = cache.get(lens, catalogue(), p, &error);
        });
    }
    for (std::thread& w : workers) {
        w.join();
    }
    EXPECT_EQ(cache.buildCount(), 1);
    ASSERT_NE(tables[0], nullptr);
    for (const std::shared_ptr<const LensTable>& t : tables) {
        EXPECT_EQ(t, tables[0]);
    }
}

TEST(LensTrace, TheCacheKeepsFailuresButNotCancelledBuilds)
{
    LensTableCache cache;
    const Prescription lens = classic("dgauss50");
    LensTableParams p;
    p.colour = false;
    std::string error;
    EXPECT_EQ(cache.get(lens, catalogue(), p, &error, [] { return true; }), nullptr);
    EXPECT_EQ(std::string("cancelled"), error);
    EXPECT_NE(cache.get(lens, catalogue(), p, &error), nullptr) << error;
    EXPECT_EQ(cache.buildCount(), 2);

    Prescription stopless = lens;
    for (Surface& s : stopless.surfaces) {
        s.type = (s.type == SurfaceType::Stop) ? SurfaceType::Standard : s.type;
    }
    error.clear();
    EXPECT_EQ(cache.get(stopless, catalogue(), p, &error), nullptr);
    const std::string first = error;
    EXPECT_FALSE(first.empty());
    error.clear();
    EXPECT_EQ(cache.get(stopless, catalogue(), p, &error), nullptr);
    EXPECT_EQ(error, first);
    EXPECT_EQ(cache.buildCount(), 3);
}

// A trace that throws wakes the requests waiting on it with its error, and a later request traces again.
TEST(LensTrace, TheCacheRecoversFromATraceThatThrows)
{
    struct Shared {
        LensTableCache cache;
        std::atomic<bool> throwing { true };
        std::atomic<bool> release { false };
        std::atomic<int> traces { 0 };
        std::atomic<bool> waiting { false };
        std::atomic<int> finished { 0 };
        std::shared_ptr<const LensTable> builderTable, waiterTable;
        std::string builderError, waiterError;
    };
    const std::shared_ptr<Shared> sh = std::make_shared<Shared>();
    const Prescription lens = classic("dgauss50");
    LensTableParams p;
    p.colour = false;
    Shared* const raw = sh.get();
    sh->cache.setGridTracerForTests([raw](const Natron::LensTrace::LensGridJob&, std::vector<Natron::LensTrace::LensGridPoint>*, const std::function<bool()>&) -> bool {
        ++raw->traces;
        if (!raw->throwing.load()) {
            return false;
        }
        while (!raw->release.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw std::bad_alloc();
    });

    // Detached, holding the shared state, so that a hang fails the test instead of blocking it.
    std::thread([sh, lens, p] {
        sh->builderTable = sh->cache.get(lens, catalogue(), p, &sh->builderError);
        ++sh->finished;
    }).detach();
    const auto until = [](const std::function<bool()>& done) {
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!done() && (std::chrono::steady_clock::now() < deadline)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        return done();
    };
    const bool traced = until([raw] { return raw->traces.load() > 0; });
    if (traced) {
        std::thread([sh, lens, p] {
            sh->waiterTable = sh->cache.get(lens, catalogue(), p, &sh->waiterError, [sh] {
                sh->waiting = true;

                return false;
            });
            ++sh->finished;
        }).detach();
    }
    const bool waited = traced && until([raw] { return raw->waiting.load(); });
    sh->release = true;
    ASSERT_TRUE(traced);
    ASSERT_TRUE(waited);
    ASSERT_TRUE(until([raw] { return raw->finished.load() == 2; })) << "a request still waits on the trace that threw";

    EXPECT_EQ(sh->builderTable, nullptr);
    EXPECT_EQ(sh->waiterTable, nullptr);
    EXPECT_NE(sh->builderError.find("bad_alloc"), std::string::npos) << sh->builderError;
    EXPECT_EQ(sh->waiterError, sh->builderError);
    EXPECT_EQ(sh->cache.buildCount(), 1);

    sh->throwing = false;
    std::string error;
    EXPECT_NE(sh->cache.get(lens, catalogue(), p, &error), nullptr) << error;
    EXPECT_EQ(sh->cache.buildCount(), 2);
}

TEST(LensTrace, TheCacheReadsALensFileOnce)
{
    LensTableCache cache;
    LensTableParams p;
    p.colour = false;
    std::string error;
    const std::string triplet = NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx";
    const std::shared_ptr<const LensTable> a = cache.getFile(triplet, catalogue(), p, &error);
    ASSERT_NE(a, nullptr) << error;
    EXPECT_EQ(cache.getFile(triplet, catalogue(), p, &error), a);
    EXPECT_EQ(cache.buildCount(), 1);

    error.clear();
    EXPECT_EQ(cache.getFile(NATRON_TESTS_FIXTURES_DIR "/optics/bad-curvature.zmx", catalogue(), p, &error), nullptr);
    EXPECT_NE(error.find("bad-curvature.zmx"), std::string::npos) << error;
    error.clear();
    EXPECT_EQ(cache.getFile(NATRON_TESTS_FIXTURES_DIR "/optics/no-such-lens.zmx", catalogue(), p, &error), nullptr);
    EXPECT_FALSE(error.empty());
}
