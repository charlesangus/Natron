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

using namespace Natron::Optics;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;

namespace {

const char* const kArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";
const double kFocusDistanceMm = 5000.;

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
    EXPECT_GE(checkedPatentLensIds().size(), 95u);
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
