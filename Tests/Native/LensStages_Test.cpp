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
#include <map>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/LensStages.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/ZemaxParser.h"

using namespace Natron::Optics;
using Natron::LensTrace::LensStageAmounts;
using Natron::LensTrace::LensStages;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;
using Natron::LensTrace::LensVignettingMode;

namespace {

const char* const kArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";

// Draft tables without spot meshes: the stages read only the field maps, so the kernels needn't be fine.
std::shared_ptr<const LensTable>
doubleGauss(double fNumber)
{
    static std::map<double, std::shared_ptr<const LensTable>> tables;
    const auto it = tables.find(fNumber);
    if (it != tables.end()) {
        return it->second;
    }
    static LensDatabase db(kArchive);
    static GlassCatalogue catalogue;
    static const bool loaded = [] {
        std::string error;

        return catalogue.load(kGlassJson, &error);
    }();
    EXPECT_TRUE(loaded);
    Prescription lens;
    std::string error;
    EXPECT_TRUE(db.prescription(std::string(kClassicDesignsVendor) + "/dgauss50", &lens, &error)) << error;
    LensTableParams p;
    p.fNumber = fNumber;
    p.quality = LensTableQuality::Draft;
    p.spotMeshes = false;
    std::shared_ptr<const LensTable> table = LensTable::build(lens, catalogue, p, &error);
    EXPECT_NE(table, nullptr) << error;
    tables[fNumber] = table;

    return table;
}

// The same lens with its spot meshes and the front-element footprint of each, which a front filter's
// shading reads.
std::shared_ptr<const LensTable>
doubleGaussWithFootprint()
{
    static std::shared_ptr<const LensTable> table;
    if (table) {
        return table;
    }
    static LensDatabase db(kArchive);
    static GlassCatalogue catalogue;
    std::string error;
    EXPECT_TRUE(catalogue.load(kGlassJson, &error)) << error;
    Prescription lens;
    EXPECT_TRUE(db.prescription(std::string(kClassicDesignsVendor) + "/dgauss50", &lens, &error)) << error;
    LensTableParams p;
    p.fNumber = 2.;
    p.quality = LensTableQuality::Draft;
    p.frontFootprint = true;
    table = LensTable::build(lens, catalogue, p, &error);
    EXPECT_NE(table, nullptr) << error;

    return table;
}

const char* const kTriplet = NATRON_TESTS_FIXTURES_DIR "/optics/cooke-triplet-50mm-f4.zmx";
const char* const kAnamorphic = NATRON_TESTS_FIXTURES_DIR "/optics/anamorphic_2x.zmx";

std::shared_ptr<const LensTable>
fixtureTable(const char* path,
             double fNumber,
             double fieldRadiusMm,
             bool fieldGrid)
{
    static GlassCatalogue catalogue;
    static const bool loaded = [] {
        std::string error;

        return catalogue.load(kGlassJson, &error);
    }();
    EXPECT_TRUE(loaded);
    Prescription lens;
    LensFileError fileError;
    EXPECT_TRUE(loadLensFile(path, &lens, &fileError)) << path << ": " << fileError.text();
    LensTableParams p;
    p.colour = true;
    p.fNumber = fNumber;
    p.fieldRadiusMm = fieldRadiusMm;
    p.quality = LensTableQuality::Draft;
    p.spotMeshes = false;
    p.fieldGrid = fieldGrid;
    std::string error;
    std::shared_ptr<const LensTable> table = LensTable::build(lens, catalogue, p, &error);
    EXPECT_NE(table, nullptr) << error;

    return table;
}

} // namespace

TEST(LensStages, AllAmountsAtZeroAreIdentity)
{
    const std::shared_ptr<const LensTable> table = doubleGauss(2.);
    ASSERT_NE(table, nullptr);
    ASSERT_GT(table->mapSize(), 0);
    LensStageAmounts a;
    a.vignettingSpread = 2.;
    a.vignettingMode = LensVignettingMode::Absolute;
    const LensStages s(*table, a);
    EXPECT_TRUE(s.isIdentity());
    EXPECT_EQ(0., s.maxDisplacement());
    double sx, sy;
    s.sourceOffset(0, 0.3, -0.6, &sx, &sy);
    EXPECT_EQ(0.3, sx);
    EXPECT_EQ(-0.6, sy);
    EXPECT_EQ(1., s.illumination(0.9));

    a.distortion = 1.;
    EXPECT_FALSE(LensStages(*table, a).isIdentity());
    a.distortion = 0.;
    a.vignetting = 0.5;
    EXPECT_FALSE(LensStages(*table, a).isIdentity());
}

TEST(LensStages, DistortionFollowsTheTracedChiefRayHeights)
{
    const std::shared_ptr<const LensTable> table = doubleGauss(4.);
    ASSERT_NE(table, nullptr);
    LensStageAmounts a;
    a.distortion = 1.;
    const LensStages s(*table, a);
    // The table's map is the pinhole image's radius over the sensor's, from the traced chief ray's
    // object angle and image height, so the corner against the centre has the sign of the stage.
    const std::vector<double>& m = table->mapScale(1);
    const double pos = (m.size() - 1) / table->mapRhoMax();
    const size_t corner = (size_t)pos;
    const double expected = (m[corner] + (pos - corner) * (m[corner + 1] - m[corner])) / m[0];
    ASSERT_NE(expected, 1.);
    EXPECT_NEAR(expected, s.radialScale(1, 1.), 1e-9);
    EXPECT_EQ(expected > 1., s.radialScale(1, 1.) > s.radialScale(1, 0.));
    // The stage is a pure radial map: the centre stays put, and breathing is untouched.
    EXPECT_NEAR(1., s.radialScale(1, 0.), 1e-3);
    EXPECT_EQ(1., s.breathingScaleX());
    // The corner moves by the map.
    double sx, sy;
    s.sourceOffset(1, 0.6, 0.8, &sx, &sy);
    EXPECT_NEAR(std::hypot(sx, sy), s.radialScale(1, 1.), 1e-9);
    EXPECT_GT(s.maxDisplacement(), 0.);
}

TEST(LensStages, LateralColourSeparatesTheChannelsAtTheEdgeOnly)
{
    const std::shared_ptr<const LensTable> table = doubleGauss(4.);
    ASSERT_NE(table, nullptr);
    LensStageAmounts a;
    a.lateralCA = 1.;
    const LensStages s(*table, a);
    EXPECT_NE(s.radialScale(0, 1.), s.radialScale(2, 1.));
    // The green channel is the reference, so lateral colour alone leaves it where it is.
    EXPECT_NEAR(1., s.radialScale(1, 1.), 1e-9);
    LensStageAmounts off;
    off.distortion = 1.;
    const LensStages d(*table, off);
    EXPECT_EQ(d.radialScale(0, 1.), d.radialScale(2, 1.));
}

TEST(LensStages, VignettingSpreadKeepsTheCornerAndDarkensTheMidField)
{
    const std::shared_ptr<const LensTable> table = doubleGauss(2.);
    ASSERT_NE(table, nullptr);
    LensStageAmounts a;
    a.vignetting = 1.;
    const LensStages plain(*table, a);
    a.vignettingSpread = 2.;
    const LensStages spread(*table, a);
    EXPECT_NEAR(plain.illumination(1.), spread.illumination(1.), 1e-12);
    EXPECT_LT(plain.illumination(1.), 1.);
    EXPECT_LT(spread.illumination(0.5), plain.illumination(0.5) - 1e-3);
    EXPECT_GE(spread.illumination(0.5), spread.illumination(1.));
}

TEST(LensStages, CoverageScalesTheFieldRadiusTheVignettingReads)
{
    const std::shared_ptr<const LensTable> table = doubleGauss(2.);
    ASSERT_NE(table, nullptr);
    for (LensVignettingMode mode : { LensVignettingMode::Relative, LensVignettingMode::Absolute }) {
        LensStageAmounts a;
        a.vignetting = 1.;
        a.vignettingSpread = 1.;
        a.vignettingMode = mode;
        const LensStages plain(*table, a);
        a.coverage = 0.;
        const LensStages none(*table, a);
        a.coverage = 2.;
        const LensStages wide(*table, a);
        ASSERT_LT(plain.illumination(1.), plain.illumination(0.) - 1e-3);

        for (double rho : { 0., 0.2, 0.5, 0.9, 1., 1.4, 3. }) {
            EXPECT_EQ(plain.illumination(0.), none.illumination(rho)) << "rho " << rho;
        }
        for (double rho : { 0., 0.1, 0.25, 0.4, 0.5 }) {
            EXPECT_NEAR(plain.illumination(2. * rho), wide.illumination(rho), 1e-6) << "rho " << rho;
        }
        EXPECT_NEAR(plain.illumination(1.), wide.illumination(0.5), 1e-6);
        EXPECT_EQ(wide.illumination(1.), wide.illumination(5.));
    }

    LensStageAmounts a;
    a.vignetting = 1.;
    const LensStages plain(*table, a);
    a.coverage = 1.;
    const LensStages explicitOne(*table, a);
    for (double rho : { 0., 0.3, 0.7, 1., 2. }) {
        EXPECT_EQ(plain.illumination(rho), explicitOne.illumination(rho)) << "rho " << rho;
    }
}

TEST(LensStages, RelativeIsOneAtTheCentre)
{
    const std::shared_ptr<const LensTable> table = doubleGauss(8.);
    ASSERT_NE(table, nullptr);
    LensStageAmounts a;
    a.vignetting = 1.;
    a.vignettingSpread = 1.;
    const LensStages s(*table, a);
    EXPECT_NEAR(1., s.illumination(0.), 1e-9);
    // The amount scales it: halfway is halfway to the full curve.
    a.vignetting = 0.5;
    const LensStages half(*table, a);
    EXPECT_NEAR(0.5 * (1. + s.illumination(1.)), half.illumination(1.), 1e-12);
}

TEST(LensStages, AbsoluteDarkensTheCentreWhenStoppedDown)
{
    const std::shared_ptr<const LensTable> wide = doubleGauss(2.), narrow = doubleGauss(8.);
    ASSERT_NE(wide, nullptr);
    ASSERT_NE(narrow, nullptr);
    LensStageAmounts a;
    a.vignetting = 1.;
    a.vignettingMode = LensVignettingMode::Absolute;
    const double centreWide = LensStages(*wide, a).illumination(0.);
    const double centreNarrow = LensStages(*narrow, a).illumination(0.);
    EXPECT_LT(centreNarrow, 0.5 * centreWide);
    EXPECT_LE(centreWide, 1.05);
    // Relative holds both at the source exposure.
    a.vignettingMode = LensVignettingMode::Relative;
    EXPECT_NEAR(1., LensStages(*narrow, a).illumination(0.), 1e-9);
}

TEST(LensStages, BreathingScalesEachAxisOnItsOwn)
{
    const std::shared_ptr<const LensTable> table = doubleGauss(4.);
    ASSERT_NE(table, nullptr);
    const double real = table->mapScale(1)[0];
    ASSERT_NE(real, 1.);
    LensStageAmounts a;
    a.breathingX = 1.;
    const LensStages s(*table, a);
    EXPECT_NEAR(real, s.breathingScaleX(), 1e-12);
    EXPECT_EQ(1., s.breathingScaleY());
    double sx, sy;
    s.sourceOffset(1, 0.2, 0.3, &sx, &sy);
    EXPECT_NEAR(0.2 * real, sx, 1e-12);
    EXPECT_EQ(0.3, sy);
    // Negative inverts it.
    a.breathingX = -1.;
    EXPECT_NEAR(1. / real, LensStages(*table, a).breathingScaleX(), 1e-12);
}

// A rotationally symmetric lens baked on the 2D grid warps the same through the per-axis maps as
// through the radial one.
TEST(LensStages, PerAxisMapsOfASymmetricLensMatchTheRadialWarp)
{
    const std::shared_ptr<const LensTable> radial = fixtureTable(kTriplet, 4., 12., false);
    const std::shared_ptr<const LensTable> grid = fixtureTable(kTriplet, 4., 12., true);
    ASSERT_NE(radial, nullptr);
    ASSERT_NE(grid, nullptr);
    ASSERT_GT(radial->mapSize(), 0);
    ASSERT_TRUE(grid->fieldGrid());
    EXPECT_FALSE(radial->perAxisMaps());
    ASSERT_TRUE(grid->perAxisMaps());
    LensStageAmounts a;
    a.distortion = 1.;
    a.breathingX = 1.;
    a.breathingY = 1.;
    a.lateralCA = 1.;
    const LensStages sr(*radial, a);
    const LensStages sg(*grid, a);
    EXPECT_FALSE(sr.perAxis());
    EXPECT_TRUE(sg.perAxis());
    const double positions[][2] = { { 0., 0. }, { 0.9, 0. }, { 0., 0.5 }, { 0.6, 0.4 }, { -0.3, -0.8 } };
    for (int c = 0; c < 3; ++c) {
        for (const auto& pos : positions) {
            double rx, ry, gx, gy;
            sr.sourceOffset(c, pos[0], pos[1], &rx, &ry);
            sg.sourceOffset(c, pos[0], pos[1], &gx, &gy);
            EXPECT_NEAR(rx, gx, 1e-4) << "channel " << c << " at (" << pos[0] << ", " << pos[1] << ")";
            EXPECT_NEAR(ry, gy, 1e-4) << "channel " << c << " at (" << pos[0] << ", " << pos[1] << ")";
        }
    }
}

TEST(LensStages, AnamorphicBreathingScalesEachAxisByItsOwnTracedAmount)
{
    const std::shared_ptr<const LensTable> table = fixtureTable(kAnamorphic, 32., 4., true);
    ASSERT_NE(table, nullptr);
    ASSERT_GT(table->mapSize(), 0);
    ASSERT_TRUE(table->perAxisMaps());
    const double realX = table->mapScale(1)[0];
    const double realY = table->mapScaleY(1)[0];
    EXPECT_GT(std::fabs(realX - realY), 1e-6);
    LensStageAmounts a;
    a.breathingX = 1.;
    a.breathingY = 1.;
    const LensStages s(*table, a);
    EXPECT_NEAR(realX, s.breathingScaleX(), 1e-12);
    EXPECT_NEAR(realY, s.breathingScaleY(), 1e-12);
    double sx, sy;
    s.sourceOffset(1, 0.001, 0.001, &sx, &sy);
    EXPECT_NEAR(0.001 * realX, sx, 1e-6);
    EXPECT_NEAR(0.001 * realY, sy, 1e-6);
    EXPECT_TRUE(std::isfinite(s.maxDisplacement()));
}

TEST(LensStages, ADesqueezedPlateReadsFieldPositionsShortenedAlongX)
{
    const std::shared_ptr<const LensTable> table = fixtureTable(kAnamorphic, 32., 4., true);
    ASSERT_NE(table, nullptr);
    ASSERT_GT(table->mapSize(), 0);
    LensStageAmounts a;
    a.distortion = 1.;
    const LensStages squeezed(*table, a);
    a.desqueezed = true;
    const LensStages desqueezed(*table, a);
    EXPECT_EQ(1., squeezed.desqueeze());
    EXPECT_NEAR(table->squeeze(), desqueezed.desqueeze(), 1e-12);
    EXPECT_NEAR(std::hypot(0.8 / table->squeeze(), 0.3), desqueezed.fieldRadius(0.8, 0.3), 1e-12);
    EXPECT_NEAR(std::hypot(0.8, 0.3), squeezed.fieldRadius(0.8, 0.3), 1e-12);
}

namespace {

LensStageAmounts
filtered(LensVignettingMode mode,
         double shading)
{
    LensStageAmounts a;
    a.vignetting = 1.;
    a.vignettingMode = mode;
    a.frontFilter.shape = Natron::BokehFrontFilter::Shape::Round;
    a.frontFilter.size = 0.6;
    a.frontFilter.softness = 0.1;
    a.frontFilterShading = shading;

    return a;
}

} // namespace

TEST(LensStages, FrontFilterShadingOfZeroOrNoFilterChangesNothing)
{
    const std::shared_ptr<const LensTable> table = doubleGaussWithFootprint();
    ASSERT_NE(table, nullptr);
    for (LensVignettingMode mode : { LensVignettingMode::Relative, LensVignettingMode::Absolute }) {
        LensStageAmounts none = filtered(mode, 1.);
        none.frontFilter.shape = Natron::BokehFrontFilter::Shape::Off;
        const LensStages off(*table, none);
        const LensStages unshaded(*table, filtered(mode, 0.));
        LensStageAmounts bare = filtered(mode, 1.);
        bare.frontFilter = Natron::BokehFrontFilter();
        const LensStages plain(*table, bare);
        EXPECT_TRUE(off.shadingKnots().empty());
        EXPECT_TRUE(unshaded.shadingKnots().empty());
        for (double rho : { 0., 0.4, 0.8, 1. }) {
            EXPECT_EQ(plain.illumination(rho, 1), off.illumination(rho, 1));
            EXPECT_EQ(plain.illumination(rho, 1), unshaded.illumination(rho, 1));
            EXPECT_EQ(plain.illumination(rho, 1), unshaded.illuminationAt(0.6 * rho, -0.8 * rho, 1));
        }
    }
}

TEST(LensStages, FrontFilterShadingFollowsTheFilterAcrossTheField)
{
    const std::shared_ptr<const LensTable> table = doubleGaussWithFootprint();
    ASSERT_NE(table, nullptr);
    const LensStages shape(*table, filtered(LensVignettingMode::Relative, 0.));
    const LensStages full(*table, filtered(LensVignettingMode::Relative, 1.));
    const LensStages half(*table, filtered(LensVignettingMode::Relative, 0.5));
    // Relative holds the centre at the source exposure however dark the filter is there.
    EXPECT_NEAR(1., full.illuminationAt(0., 0., 1), 1e-9);
    // Off axis the filter takes more of the bundle, so its mean transmission falls below the centre's.
    EXPECT_LT(full.illuminationAt(1., 0., 1), shape.illuminationAt(1., 0., 1) - 1e-3);
    const double mid = 0.5 * (full.illuminationAt(1., 0., 1) + shape.illuminationAt(1., 0., 1));
    EXPECT_NEAR(mid, half.illuminationAt(1., 0., 1), 1e-9);
    // A round filter shades every direction alike.
    EXPECT_NEAR(full.illuminationAt(0.8, 0., 1), full.illuminationAt(0., 0.8, 1), 1e-6);
    EXPECT_NEAR(full.illuminationAt(0.8, 0., 1), full.illuminationAt(-0.8, 0., 1), 1e-6);

    // Absolute keeps the filter's own darkening at the centre.
    const LensStages absShape(*table, filtered(LensVignettingMode::Absolute, 0.));
    const LensStages absFull(*table, filtered(LensVignettingMode::Absolute, 1.));
    EXPECT_LT(absFull.illuminationAt(0., 0., 1), absShape.illuminationAt(0., 0., 1) - 1e-3);
}

// A filter that darkens to one side shades the two sides of the frame differently, and its mirror
// image shades the mirrored frame the same.
TEST(LensStages, FrontFilterShadingDependsOnTheSideOfTheFrame)
{
    const std::shared_ptr<const LensTable> table = doubleGaussWithFootprint();
    ASSERT_NE(table, nullptr);
    const int w = 16;
    std::vector<float> ramp((std::size_t)w * w);
    std::vector<float> mirrored(ramp.size());
    for (int y = 0; y < w; ++y) {
        for (int x = 0; x < w; ++x) {
            ramp[(std::size_t)y * w + x] = 0.1f + 0.9f * (float)x / (w - 1);
            mirrored[(std::size_t)y * w + (w - 1 - x)] = ramp[(std::size_t)y * w + x];
        }
    }
    LensStageAmounts a = filtered(LensVignettingMode::Absolute, 1.);
    a.frontFilter.shape = Natron::BokehFrontFilter::Shape::Image;
    a.frontFilter.size = 1.;
    a.frontFilter.parallax = 1.;
    a.frontFilter.imageWidth = w;
    a.frontFilter.imageHeight = w;
    a.frontFilter.image = std::make_shared<const std::vector<float>>(ramp);
    const LensStages rampStages(*table, a);
    a.frontFilter.image = std::make_shared<const std::vector<float>>(mirrored);
    const LensStages mirroredStages(*table, a);
    ASSERT_FALSE(rampStages.shadingKnots().empty());

    const double left = rampStages.illuminationAt(-0.8, 0., 1);
    const double right = rampStages.illuminationAt(0.8, 0., 1);
    EXPECT_GT(std::fabs(left - right), 1e-3);
    EXPECT_NEAR(left, mirroredStages.illuminationAt(0.8, 0., 1), 1e-6);
    EXPECT_NEAR(right, mirroredStages.illuminationAt(-0.8, 0., 1), 1e-6);
    // Along y the ramp is even, so the two sides agree.
    EXPECT_NEAR(rampStages.illuminationAt(0., 0.8, 1), rampStages.illuminationAt(0., -0.8, 1), 1e-6);
}
