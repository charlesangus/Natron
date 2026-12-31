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
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"

using namespace Natron::Optics;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;

namespace {

const char* const kArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";
const double kFocusDistanceMm = 5000.;

// Reconstructions known to fall short of their rated frame, by the fraction of its half-extent per axis they reach.
struct CoverageShortfall {
    const char* lensId;
    double x;
    double y;
};
const CoverageShortfall kCoverageShortfalls[] = {
    { "Cooke/anamorphic-i-ff-40mm-t2.3", 0.95, 1. },
};

// At the d line every medium's index is its nd, so the trace needs no catalogue glass.
const GlassCatalogue kNoCatalogue;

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

// Patent lenses without a stated focal length have nothing to check the trace against.
std::vector<std::string>
checkedPatentLensIds()
{
    std::vector<std::string> ids;
    for (const LensInfo& lens : database().lenses()) {
        if (lens.patent && lens.statedFocalLength > 0.) {
            ids.push_back(lens.id);
        }
    }

    return ids;
}

// Baking the tables takes minutes of every core over the whole archive, nearly all of it on the
// anamorphic lenses, whose tables span a 2D field. Each shard is a ctest entry of its own and gets
// an even share of them.
const int kBakeShards = 12;

std::vector<std::string>
bakeShardLensIds(int shard)
{
    std::vector<std::string> ids;
    int counts[2] = { 0, 0 };
    for (const std::string& id : checkedPatentLensIds()) {
        const bool anamorphic = database().find(id)->statedSqueeze > 0.;
        const int index = counts[anamorphic]++;
        if (index % kBakeShards == shard) {
            ids.push_back(id);
        }
    }

    return ids;
}

Vec3
normalised(double x, double y, double z)
{
    const double length = std::sqrt(x * x + y * y + z * z);

    return Vec3 { x / length, y / length, z / length };
}

// The trace flags a ray clipped by an element through rrel and by the stop only through where it
// crossed it, so neither makes it invalid. The stop is round, so one radius bounds both meridians.
bool
reachesImage(const TraceResult& r)
{
    return r.valid && r.rrel <= 1. && std::hypot(r.stopX, r.stopY) <= 1.;
}

struct FieldScan {
    int lit = 0;
    // Mean image position of the lit rays along the scanned axis, as a distance from the axis.
    double imageHeight = 0.;
};

// Rays from an object point at objectZ, offset by tan(angle) times the focus distance along x or y,
// aimed at a grid over the front element's clear aperture. Behind a front anamorphic the rays that
// get through can cross the stop far from either paraxial entrance pupil, so no single aimed ray
// would find them.
FieldScan
scanFieldOnGrid(const TraceSystem& system,
                double objectZ,
                double frontRadius,
                double tanAngle,
                bool alongX,
                int grid)
{
    const double offset = -tanAngle * kFocusDistanceMm;
    const Vec3 object { alongX ? offset : 0., alongX ? 0. : offset, objectZ };
    FieldScan scan;
    double sum = 0.;
    for (int i = 0; i < grid; ++i) {
        for (int j = 0; j < grid; ++j) {
            const double u = -1. + 2. * i / (grid - 1);
            const double v = -1. + 2. * j / (grid - 1);
            if (u * u + v * v > 1.) {
                continue;
            }
            const Ray ray { object, normalised(u * frontRadius - object.x, v * frontRadius - object.y, -object.z) };
            const TraceResult r = system.traceSequential(ray, 0);
            if (!reachesImage(r)) {
                continue;
            }
            ++scan.lit;
            sum += alongX ? r.ray.position.x : r.ray.position.y;
        }
    }
    if (scan.lit > 0) {
        scan.imageHeight = std::fabs(sum / scan.lit);
    }

    return scan;
}

// Near the image circle's edge the light that gets through can be a sliver of the front element
// narrower than the coarse grid's spacing.
FieldScan
scanField(const TraceSystem& system,
          double objectZ,
          double frontRadius,
          double tanAngle,
          bool alongX)
{
    const FieldScan coarse = scanFieldOnGrid(system, objectZ, frontRadius, tanAngle, alongX, 41);

    return coarse.lit > 0 ? coarse : scanFieldOnGrid(system, objectZ, frontRadius, tanAngle, alongX, 161);
}

// Whether light from some field angle along the axis lands at least at the target image height.
// The paraxial field angle lands off target by the lens's distortion, so the angle is rescaled by
// the miss. Near the edge of coverage that step can overshoot into an angle where nothing gets
// through, so the search then bisects back towards the last lit angle.
bool
reachesImageHeight(const TraceSystem& system,
                   double objectZ,
                   double frontRadius,
                   double focalLength,
                   double target,
                   bool alongX)
{
    double tanAngle = target / std::fabs(focalLength);
    double litTan = 0.;
    double darkTan = HUGE_VAL;
    for (int step = 0; step < 16; ++step) {
        const FieldScan scan = scanField(system, objectZ, frontRadius, tanAngle, alongX);
        if (scan.lit > 0 && scan.imageHeight >= 0.995 * target) {
            return true;
        } else if (scan.lit > 0) {
            litTan = tanAngle;
            tanAngle *= target / scan.imageHeight;
            if (tanAngle >= darkTan) {
                tanAngle = 0.5 * (litTan + darkTan);
            }
        } else {
            darkTan = tanAngle;
            tanAngle = 0.5 * (litTan + darkTan);
        }
    }

    return false;
}

class OpticsPatentLens : public ::testing::TestWithParam<std::string> {
protected:
    const LensInfo* info() { return database().find(GetParam()); }

    Prescription prescription()
    {
        Prescription lens;
        std::string error;
        EXPECT_TRUE(database().prescription(GetParam(), &lens, &error)) << error;

        return lens;
    }
};

class OpticsPatentLensBake : public OpticsPatentLens {
};

} // namespace

TEST(OpticsPatentLenses, TheArchiveHoldsCheckedPatentLenses)
{
    std::string error;
    ASSERT_TRUE(database().load(&error)) << error;
    EXPECT_TRUE(database().loadFailures().empty()) << database().loadFailures().front();
    EXPECT_GE(checkedPatentLensIds().size(), 96u);
}

TEST(OpticsPatentLenses, TheBakeShardsHoldEveryCheckedLensOnce)
{
    std::vector<std::string> sharded;
    for (int shard = 0; shard < kBakeShards; ++shard) {
        const std::vector<std::string> ids = bakeShardLensIds(shard);
        sharded.insert(sharded.end(), ids.begin(), ids.end());
    }
    std::sort(sharded.begin(), sharded.end());
    std::vector<std::string> checked = checkedPatentLensIds();
    std::sort(checked.begin(), checked.end());
    EXPECT_EQ(checked, sharded);
}

// At the edge of this lens's x axis the chief ray's pupil crossing lies far from both paraxial pupils,
// so a full step of the object-height search finds no ray until the point is walked out to it. The
// image ends less than 2 % past the edge, and no walk may report a ray beyond that.
TEST(OpticsPatentLenses, TheChiefRaySearchReachesTheImageCirclesEdgeAlongX)
{
    const LensInfo* lens = database().find("Kowa/prominar-40mm-t2.3");
    ASSERT_NE(nullptr, lens);
    Prescription rx;
    std::string error;
    ASSERT_TRUE(database().prescription(lens->id, &rx, &error)) << error;
    LensTableParams p;
    p.colour = false;
    p.quality = LensTableQuality::Draft;
    p.spotMeshes = false;
    p.focalLengthMm = lens->statedFocalLength;
    p.fNumber = lens->statedFNumber;
    p.focusDistanceMm = kFocusDistanceMm;
    p.fieldRadiusMm = 0.5 * lens->imageCircle;
    std::shared_ptr<const LensTable> table = LensTable::build(rx, catalogue(), p, &error);
    ASSERT_NE(nullptr, table) << error;
    for (double u : table->uAxis()) {
        std::vector<double> hx, hy;
        EXPECT_TRUE(table->tracePoint(u, 1., 1, 32, &hx, &hy)) << "u " << u;
        EXPECT_FALSE(hx.empty()) << "u " << u;
        EXPECT_FALSE(table->tracePoint(u, 1.05, 1, 32, &hx, &hy)) << "u " << u;
    }
}

TEST_P(OpticsPatentLens, Parses)
{
    const Prescription lens = prescription();
    EXPECT_EQ(GetParam(), lens.id);
    EXPECT_GE(lens.surfaces.size(), 3u);
    EXPECT_GE(lens.stopIndex(), 0);
}

TEST_P(OpticsPatentLens, FocalLengthAndFNumberMatchTheSource)
{
    const LensInfo* lens = info();
    ASSERT_NE(nullptr, lens);
    ParaxialFacts facts;
    std::string error;
    ASSERT_TRUE(paraxialFacts(prescription(), &facts, &error)) << error;
    EXPECT_NEAR(lens->statedFocalLength, facts.effectiveFocalLength, 0.02 * lens->statedFocalLength);
    ASSERT_GT(lens->statedFNumber, 0.);
    EXPECT_NEAR(lens->statedFNumber, facts.paraxialFNumber, 0.05 * lens->statedFNumber);
}

TEST_P(OpticsPatentLens, SqueezeMatchesTheSource)
{
    const LensInfo* lens = info();
    ASSERT_NE(nullptr, lens);
    const Prescription rx = prescription();
    EXPECT_EQ(rx.isAnamorphic(), lens->statedSqueeze > 0.);
    if (!rx.isAnamorphic()) {
        return;
    }
    double traced = 0.;
    std::string error;
    ASSERT_TRUE(squeeze(rx, &traced, &error)) << error;
    EXPECT_NEAR(lens->statedSqueeze, traced, 0.02 * lens->statedSqueeze);
}

TEST_P(OpticsPatentLens, FocusesAtFiveMetres)
{
    const Prescription lens = prescription();
    ParaxialFacts facts;
    std::string error;
    ASSERT_TRUE(paraxialFacts(lens, &facts, &error)) << error;
    double imagePlaneZ = 0.;
    ASSERT_TRUE(focusTo(lens, kFocusDistanceMm, &imagePlaneZ, &error)) << error;

    // Newton's equation: the image moves back from the back focus by f^2 / x, x being the object's
    // distance from the front focal point.
    const double f = facts.effectiveFocalLength;
    const double x = facts.frontFocusZ - (facts.entrancePupilZ - kFocusDistanceMm);
    ASSERT_GT(x, 0.);
    EXPECT_NEAR(f * f / x, imagePlaneZ - facts.backFocusZ, 1e-3 * f * f / x);
}

// On axis, the inner 0.9 of the paraxial entrance pupil gets through every element and the stop at
// infinity focus; focused at 5 m, light that no element or the stop blocks reaches 0.7 and 1.0 of
// the rated frame's half-width and half-height (of the image circle's radius without a frame).
TEST_P(OpticsPatentLens, TracesAcrossThePupilAndImageCircle)
{
    const LensInfo* lens = info();
    ASSERT_NE(nullptr, lens);
    ASSERT_GT(lens->imageCircle, 0.);
    const Prescription rx = prescription();
    ParaxialFacts y, x;
    std::string error;
    ASSERT_TRUE(paraxialFacts(rx, &y, &error, {}, Meridian::YZ)) << error;
    ASSERT_TRUE(paraxialFacts(rx, &x, &error, {}, Meridian::XZ)) << error;
    TraceSystem system(rx, kNoCatalogue, std::string(), 0., { kWavelengthDNm });

    // The paraxial pupil and the stated f-number are infinite-conjugate figures. Focusing by moving
    // the image plane alone changes the real pupil at 5 m (a long telephoto's shrinks well inside
    // the paraxial one), and the real stop-limited pupil differs from the paraxial one even at
    // infinity, so only its inner 0.9 is required. An anamorphic lens's pupil has a different size in
    // each meridian.
    const double pupilFraction = 0.9;
    const double objectZ = y.entrancePupilZ - kFocusDistanceMm;
    system.setImagePlaneZ(y.backFocusZ);
    for (int i = 0; i < 5; ++i) {
        for (int j = 0; j < 5; ++j) {
            const double u = -1. + 0.5 * i;
            const double v = -1. + 0.5 * j;
            if (u * u + v * v > 1.) {
                continue;
            }
            // Starting 5 m out keeps the ray ahead of even a deeply concave front surface.
            const Ray ray { Vec3 { pupilFraction * u * x.entrancePupilSemiDiameter, pupilFraction * v * y.entrancePupilSemiDiameter, objectZ },
                            Vec3 { 0., 0., 1. } };
            const TraceResult r = system.traceSequential(ray, 0);
            EXPECT_TRUE(reachesImage(r)) << "pupil (" << u << ", " << v << ") of " << pupilFraction << ": valid " << r.valid
                                         << ", rrel " << r.rrel << ", stop " << std::hypot(r.stopX, r.stopY);
        }
    }

    double imagePlaneZ = 0.;
    ASSERT_TRUE(focusTo(rx, kFocusDistanceMm, &imagePlaneZ, &error)) << error;
    system.setImagePlaneZ(imagePlaneZ);

    // A front surface with no semi-diameter clips nothing, so the scan covers the widest element.
    double frontRadius = rx.surfaces.front().semiDiameter;
    if (!(frontRadius > 0.)) {
        for (const Surface& s : rx.surfaces) {
            frontRadius = std::max(frontRadius, s.semiDiameter);
        }
    }
    ASSERT_GT(frontRadius, 0.);
    // Image-circle figures are rounded published values, so without a frame the edge is taken just
    // inside the stated circle.
    const bool hasFrame = lens->frameWidth > 0. && lens->frameHeight > 0.;
    const double circleRadius = 0.5 * lens->imageCircle;
    double coverageX = 1.;
    double coverageY = 1.;
    for (const CoverageShortfall& shortfall : kCoverageShortfalls) {
        if (GetParam() == shortfall.lensId) {
            coverageX = shortfall.x;
            coverageY = shortfall.y;
        }
    }
    for (const bool alongX : { true, false }) {
        const double focalLength = alongX ? x.effectiveFocalLength : y.effectiveFocalLength;
        const double edge = hasFrame ? std::min(0.5 * (alongX ? lens->frameWidth : lens->frameHeight), circleRadius) : 0.95 * circleRadius;
        for (const double fraction : { 0.7, 1.0 }) {
            const double coverage = fraction == 1. ? (alongX ? coverageX : coverageY) : 1.;
            EXPECT_TRUE(reachesImageHeight(system, objectZ, frontRadius, focalLength, fraction * coverage * edge, alongX))
                << (alongX ? "x" : "y") << " at " << fraction * coverage << " of " << edge << " mm"
                << (hasFrame ? " (the frame)" : " (inside the image circle)");
            if (coverage < 1.) {
                EXPECT_FALSE(reachesImageHeight(system, objectZ, frontRadius, focalLength, fraction * edge, alongX))
                    << (alongX ? "x" : "y") << " reaches the full " << edge << " mm; drop its kCoverageShortfalls entry";
            }
        }
    }
}

// Every field position within the image circle the lens is rated for traces and gets light; the
// field grid's corners past it may not.
TEST_P(OpticsPatentLensBake, BakesABokehTable)
{
    const LensInfo* lens = info();
    ASSERT_NE(nullptr, lens);
    ASSERT_GT(lens->imageCircle, 0.);
    LensTableParams p;
    p.colour = false;
    p.quality = LensTableQuality::Draft;
    p.focalLengthMm = lens->statedFocalLength;
    p.fNumber = lens->statedFNumber;
    p.focusDistanceMm = kFocusDistanceMm;
    p.fieldRadiusMm = 0.5 * lens->imageCircle;
    std::string error;
    std::shared_ptr<const LensTable> table = LensTable::build(prescription(), catalogue(), p, &error);
    ASSERT_NE(nullptr, table) << error;
    // The S6 asphere, kept as the patent prints it, turns chief rays away near the image circle's edge.
    if (GetParam() != std::string("Leica/summilux-c-18mm-t1.4")) {
        EXPECT_EQ(0, table->failedEntriesWithin(1.)) << "of " << table->failedEntries() << " failed entries";
    }
    const int dark = lens->frameWidth > 0. ? table->darkEntriesInFrame(0.5 * lens->frameWidth, 0.5 * lens->frameHeight) : table->darkEntriesWithin(1.);
    EXPECT_EQ(0, dark) << "of " << table->darkEntriesWithin(2.) << " dark entries";
    if (lens->statedSqueeze > 0.) {
        EXPECT_NEAR(lens->statedSqueeze, table->squeeze(), 0.02 * lens->statedSqueeze);
    }
}

TEST(OpticsPatentLenses, EveryCoverageShortfallNamesACheckedLens)
{
    const std::vector<std::string> ids = checkedPatentLensIds();
    for (const CoverageShortfall& shortfall : kCoverageShortfalls) {
        EXPECT_NE(ids.end(), std::find(ids.begin(), ids.end(), shortfall.lensId)) << shortfall.lensId;
    }
}

INSTANTIATE_TEST_CASE_P(Bundled, OpticsPatentLens, ::testing::ValuesIn(checkedPatentLensIds()));
INSTANTIATE_TEST_CASE_P(Bundled0, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(0)));
INSTANTIATE_TEST_CASE_P(Bundled1, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(1)));
INSTANTIATE_TEST_CASE_P(Bundled2, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(2)));
INSTANTIATE_TEST_CASE_P(Bundled3, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(3)));
INSTANTIATE_TEST_CASE_P(Bundled4, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(4)));
INSTANTIATE_TEST_CASE_P(Bundled5, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(5)));
INSTANTIATE_TEST_CASE_P(Bundled6, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(6)));
INSTANTIATE_TEST_CASE_P(Bundled7, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(7)));
INSTANTIATE_TEST_CASE_P(Bundled8, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(8)));
INSTANTIATE_TEST_CASE_P(Bundled9, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(9)));
INSTANTIATE_TEST_CASE_P(Bundled10, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(10)));
INSTANTIATE_TEST_CASE_P(Bundled11, OpticsPatentLensBake, ::testing::ValuesIn(bakeShardLensIds(11)));
