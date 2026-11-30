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
#include <cmath>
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

using namespace Natron::Optics;
using Natron::LensTrace::KernelLookup;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableCache;
using Natron::LensTrace::LensTableParams;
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
// stop disc cut by the clip discs, through the map and shift, at thin-lens radius rThin.
bool
insideOutline(const TracedKernel& k,
              double rThin,
              const Point& p)
{
    const double ex = p.first / rThin - k.shift, ey = p.second / rThin;
    const double det = k.a[0] * k.a[3] - k.a[1] * k.a[2];
    const double x = (k.a[3] * ex - k.a[1] * ey) / det, y = (-k.a[2] * ex + k.a[0] * ey) / det;
    if (x * x + y * y > 1.) {
        return false;
    }
    for (int i = 0; i < k.nClip; ++i) {
        if ((x - k.clipX[i]) * (x - k.clipX[i]) + y * y > k.clipR[i] * k.clipR[i]) {
            return false;
        }
    }

    return true;
}

} // namespace

TEST(LensTrace, EveryClassicDesignFocusesAtFiveMetresAndBuildsATable)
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

// The outline is convex (a disc cut by discs, through an affine map), and so, nearly, is the
// footprint of the rays that pass every rim; a fine grid makes its hull's area loss small. The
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

TEST(LensTrace, AnAnamorphicOrStoplessLensIsRefused)
{
    Prescription lens = classic("dgauss50");
    lens.surfaces[0].type = SurfaceType::CylinderX;
    std::string error;
    EXPECT_EQ(LensTable::build(lens, catalogue(), LensTableParams(), &error), nullptr);
    EXPECT_NE(std::string::npos, error.find("anamorphic")) << error;

    lens = classic("dgauss50");
    lens.surfaces[lens.stopIndex()].type = SurfaceType::Standard;
    error.clear();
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
        ASSERT_GT(k.nClip, 0) << u;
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
                bool inside = true;
                for (int c = 0; c < k.nClip; ++c) {
                    inside = inside && ((x - k.clipX[c]) * (x - k.clipX[c]) + y * y <= k.clipR[c] * k.clipR[c]);
                }
                kept += inside;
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
