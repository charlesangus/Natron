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

#include <cmath>
#include <memory>
#include <string>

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
            for (int i = 0; i < 4; ++i) {
                EXPECT_DOUBLE_EQ(r.a[i], k.a[i]);
            }
            EXPECT_DOUBLE_EQ(r.shift, k.shift);
        }
    }
}
