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

#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.1;
constexpr double kFrameStep = 1. / 24.;

std::vector<SparseTileCoord>
tileBox(int tiles)
{
    std::vector<SparseTileCoord> coords;
    for (int x = 0; x < tiles; ++x) {
        for (int y = 0; y < tiles; ++y) {
            for (int z = 0; z < tiles; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }

    return coords;
}

void
fill(float* data,
     std::size_t tiles,
     float value)
{
    for (std::size_t i = 0; i < tiles * kSparseTileVoxels; ++i) {
        data[i] = value;
    }
}

// A simulation whose density is `density` in a 2x2x2 tile box.
SparseTileField
simulation(float density)
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(tileBox(2));
    fill(field.scalarData(field.scalarFieldIndex(kPyroDensityField)), field.tileCount(), density);

    return field;
}

// A scalar volume of `value` over `tiles`, on the simulation's lattice.
PyroSourceVolume
scalarVolume(const std::string& name,
             float value,
             const std::vector<SparseTileCoord>& tiles)
{
    SparseTileField field(kVoxel, { 0., 0., 0. }, 1.);
    const int index = field.addScalarField(name, 0.f);
    field.setActiveTiles(tiles);
    fill(field.scalarData(index), field.tileCount(), value);

    return { name, sparseTileExportScalar(field, index) };
}

PyroSourceVolume
vectorVolume(const std::string& name,
             const SparseTileVec3f& value,
             const std::vector<SparseTileCoord>& tiles)
{
    SparseTileField field(kVoxel, { 0., 0., 0. }, 1.);
    const int index = field.addVectorField(name, { 0.f, 0.f, 0.f });
    field.setActiveTiles(tiles);
    float* data = field.vectorData(index);
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        for (std::size_t c = 0; c < 3; ++c) {
            data[i * 3 + c] = value[c];
        }
    }

    return { name, sparseTileExportVector(field, index) };
}

PyroSourceEntry
scalarEntry(PyroSourceOperation op)
{
    PyroSourceEntry e;
    e.operation = op;
    e.sourceVolume = "src";
    e.targetField = kPyroDensityField;

    return e;
}

// Prepares `entry` against `field` and merges it once over kFrameStep.
void
applyOnce(SparseTileField& field,
          const PyroSourceEntry& entry,
          const std::vector<PyroSourceVolume>& volumes)
{
    PyroPreparedSource prepared;
    std::vector<std::string> missing;
    std::string error;
    ASSERT_TRUE(pyroPrepareSource(field, entry, volumes, &prepared, &missing, &error)) << error;
    ASSERT_TRUE(missing.empty());
    ASSERT_TRUE(pyroApplySource(field, prepared, kFrameStep, true, &error)) << error;
}

PyroSourceEntry
velocityEntry(PyroSourceOperation op)
{
    PyroSourceEntry e;
    e.operation = op;
    e.rank = PyroSourceRank::eVector;
    e.sourceVolume = "push";
    e.targetField = kSparseTileVelocityGridName;

    return e;
}

void
fillVelocity(SparseTileField& field,
             const SparseTileVec3f& value)
{
    for (int a = 0; a < 3; ++a) {
        float* data = field.velocityData(a);
        for (std::size_t i = 0; i < field.velocityTileCount() * kSparseTileVoxels; ++i) {
            data[i] = value[static_cast<std::size_t>(a)];
        }
    }
}

// Merges once without activating, so the velocity filled in beforehand is what the merge reads.
void
applyVelocity(SparseTileField& field,
              const PyroSourceEntry& entry,
              const std::vector<PyroSourceVolume>& volumes)
{
    PyroPreparedSource prepared;
    std::string error;
    ASSERT_TRUE(pyroPrepareSource(field, entry, volumes, &prepared, NULL, &error)) << error;
    ASSERT_TRUE(prepared.ready);
    ASSERT_TRUE(pyroApplySource(field, prepared, kFrameStep, false, &error)) << error;
}

float
densityAt(const SparseTileField& field,
          int i,
          int j,
          int k)
{
    return field.scalarValue(field.scalarFieldIndex(kPyroDensityField), i, j, k);
}

} // namespace

TEST(PyroSourcing, EachOperationOnAConstantField)
{
    const float f = 2.f;
    const float s = 4.f;
    const double pull = f + (s - f) * (1. - std::exp(-1.));
    struct Case {
        PyroSourceOperation op;
        bool avoidNegatives;
        double expected;
    };
    const Case cases[] = {
        { PyroSourceOperation::eCopy, false, s },
        { PyroSourceOperation::eAdd, false, f + s },
        { PyroSourceOperation::eSubtract, false, f - s },
        { PyroSourceOperation::eSubtract, true, 0. },
        { PyroSourceOperation::eMultiply, false, f * s },
        { PyroSourceOperation::eDivide, false, f / s },
        { PyroSourceOperation::eMaximum, false, s },
        { PyroSourceOperation::eMinimum, false, f },
        { PyroSourceOperation::eAverage, false, 0.5 * (f + s) },
        { PyroSourceOperation::ePull, false, pull },
        { PyroSourceOperation::eNone, false, f },
    };
    const std::vector<PyroSourceVolume> volumes = { scalarVolume("src", s, tileBox(2)) };
    for (const Case& c : cases) {
        SCOPED_TRACE("operation " + std::to_string((int)c.op) + (c.avoidNegatives ? " avoiding negatives" : ""));
        SparseTileField field = simulation(f);
        PyroSourceEntry entry = scalarEntry(c.op);
        entry.avoidNegatives = c.avoidNegatives;
        applyOnce(field, entry, volumes);
        EXPECT_NEAR(c.expected, densityAt(field, 3, 4, 5), 1e-5);
        EXPECT_NEAR(c.expected, densityAt(field, 12, 9, 15), 1e-5);
    }
}

TEST(PyroSourcing, BlendWeighsSourceAndTargetAndAccumulates)
{
    const std::vector<PyroSourceVolume> volumes = { scalarVolume("src", 4.f, tileBox(2)), scalarVolume("w", 1.f, tileBox(2)) };
    SparseTileField field = simulation(2.f);
    PyroSourceEntry entry = scalarEntry(PyroSourceOperation::eBlend);
    entry.sourceWeight = "w";
    entry.targetWeight = "accumulated";
    applyOnce(field, entry, volumes);
    EXPECT_NEAR(4., densityAt(field, 3, 3, 3), 1e-5);
    const int weight = field.scalarFieldIndex("accumulated");
    ASSERT_GE(weight, 0);
    EXPECT_NEAR(1., field.scalarValue(weight, 3, 3, 3), 1e-6);

    fill(field.scalarData(field.scalarFieldIndex(kPyroDensityField)), field.tileCount(), 1.f);
    applyOnce(field, entry, volumes);
    EXPECT_NEAR((4. * 1. + 1. * 1.) / 2., densityAt(field, 3, 3, 3), 1e-5);
    EXPECT_NEAR(2., field.scalarValue(weight, 3, 3, 3), 1e-6);
}

TEST(PyroSourcing, SourceScaleAndTimestepScaleTheSource)
{
    const std::vector<PyroSourceVolume> volumes = { scalarVolume("src", 4.f, tileBox(2)) };
    SparseTileField field = simulation(0.f);
    PyroSourceEntry entry = scalarEntry(PyroSourceOperation::eAdd);
    entry.sourceScale = 0.5;
    applyOnce(field, entry, volumes);
    EXPECT_NEAR(2., densityAt(field, 3, 3, 3), 1e-5);

    entry.useTimestep = true;
    PyroPreparedSource prepared;
    std::string error;
    ASSERT_TRUE(pyroPrepareSource(field, entry, volumes, &prepared, NULL, &error)) << error;
    ASSERT_TRUE(pyroApplySource(field, prepared, kFrameStep / 4., true, &error)) << error;
    EXPECT_NEAR(2. + 2. / 4., densityAt(field, 3, 3, 3), 1e-5);
}

TEST(PyroSourcing, PullConvergesTheVelocityTowardTheSource)
{
    const SparseTileVec3f target = { 1.f, -0.5f, 0.f };
    const std::vector<PyroSourceVolume> volumes = { vectorVolume("push", target, tileBox(2)) };
    SparseTileField field = simulation(0.f);
    PyroSourceEntry entry = velocityEntry(PyroSourceOperation::ePull);
    // At strength 1 a float velocity reaches the source exactly after 18 substeps; a quarter of it
    // keeps the gap well above float resolution for all 24.
    entry.accelerationStrength = 0.25;
    PyroPreparedSource prepared;
    std::string error;
    ASSERT_TRUE(pyroPrepareSource(field, entry, volumes, &prepared, NULL, &error)) << error;
    ASSERT_TRUE(prepared.ready);

    double previous[2] = { std::abs(target[0]), std::abs(target[1]) };
    for (int n = 1; n <= 24; ++n) {
        ASSERT_TRUE(pyroApplySource(field, prepared, kFrameStep, true, &error)) << error;
        for (int a = 0; a < 2; ++a) {
            const double gap = std::abs(target[a] - field.velocityValue(a, 6, 6, 6));
            EXPECT_LT(gap, previous[a]) << "substep " << n << " axis " << a;
            EXPECT_NEAR(std::abs(target[a]) * std::exp(-0.25 * n), gap, 1e-5) << "substep " << n << " axis " << a;
            previous[a] = gap;
        }
    }
    EXPECT_GT(previous[0], 0.);
    EXPECT_NEAR(target[2], field.velocityValue(2, 6, 6, 6), 1e-6);
}

TEST(PyroSourcing, PullDecelerationOnlySlowsAFasterTarget)
{
    const SparseTileVec3f source = { 1.f, 1.f, 0.f };
    const std::vector<PyroSourceVolume> volumes = { vectorVolume("push", source, tileBox(2)) };
    SparseTileField field = simulation(0.f);
    fillVelocity(field, { 2.f, 0.25f, 0.f });
    PyroSourceEntry entry = velocityEntry(PyroSourceOperation::ePull);
    entry.accelerationStrength = 0.;
    entry.decelerationStrength = 1.;
    applyVelocity(field, entry, volumes);
    const double w = 1. - std::exp(-1.);
    EXPECT_NEAR(2. + (1. - 2.) * w, field.velocityValue(0, 6, 6, 6), 1e-5);
    EXPECT_NEAR(0.25, field.velocityValue(1, 6, 6, 6), 1e-6);
    EXPECT_NEAR(0., field.velocityValue(2, 6, 6, 6), 1e-6);
}

TEST(PyroSourcing, PullDirectionStrengthTurnsTheWholeVector)
{
    const SparseTileVec3f source = { 0.f, 2.f, 0.f };
    const std::vector<PyroSourceVolume> volumes = { vectorVolume("push", source, tileBox(2)) };
    SparseTileField field = simulation(0.f);
    fillVelocity(field, { 1.f, 0.f, 0.f });
    PyroSourceEntry entry = velocityEntry(PyroSourceOperation::ePull);
    entry.accelerationStrength = 1.;
    entry.directionStrength = 1.;
    applyVelocity(field, entry, volumes);
    const double w = 1. - std::exp(-1.);
    const double length = 1. + (2. - 1.) * w;
    const double norm = std::sqrt((1. - w) * (1. - w) + w * w);
    EXPECT_NEAR(length * (1. - w) / norm, field.velocityValue(0, 6, 6, 6), 1e-4);
    EXPECT_NEAR(length * w / norm, field.velocityValue(1, 6, 6, 6), 1e-4);
    EXPECT_NEAR(0., field.velocityValue(2, 6, 6, 6), 1e-6);
}

TEST(PyroSourcing, UseVectorLengthKeepsTheLongerWholeVector)
{
    const std::vector<PyroSourceVolume> shorter = { vectorVolume("push", { 0.f, 1.5f, 0.f }, tileBox(2)) };
    const std::vector<PyroSourceVolume> longer = { vectorVolume("push", { 0.f, 3.f, 0.f }, tileBox(2)) };
    PyroSourceEntry entry = velocityEntry(PyroSourceOperation::eMaximum);

    SparseTileField perComponent = simulation(0.f);
    fillVelocity(perComponent, { 2.f, 0.f, 0.f });
    applyVelocity(perComponent, entry, shorter);
    EXPECT_NEAR(2., perComponent.velocityValue(0, 6, 6, 6), 1e-5);
    EXPECT_NEAR(1.5, perComponent.velocityValue(1, 6, 6, 6), 1e-5);

    entry.useVectorLength = true;
    SparseTileField kept = simulation(0.f);
    fillVelocity(kept, { 2.f, 0.f, 0.f });
    applyVelocity(kept, entry, shorter);
    EXPECT_NEAR(2., kept.velocityValue(0, 6, 6, 6), 1e-5);
    EXPECT_NEAR(0., kept.velocityValue(1, 6, 6, 6), 1e-5);

    SparseTileField replaced = simulation(0.f);
    fillVelocity(replaced, { 2.f, 0.f, 0.f });
    applyVelocity(replaced, entry, longer);
    EXPECT_NEAR(0., replaced.velocityValue(0, 6, 6, 6), 1e-5);
    EXPECT_NEAR(3., replaced.velocityValue(1, 6, 6, 6), 1e-5);
}

TEST(PyroSourcing, AMissingVolumeIsSkippedAndNamed)
{
    const std::vector<PyroSourceVolume> volumes = { scalarVolume("src", 4.f, tileBox(2)) };
    SparseTileField field = simulation(2.f);
    PyroSourceEntry entry = scalarEntry(PyroSourceOperation::eCopy);
    entry.sourceVolume = "smoke";
    PyroPreparedSource prepared;
    std::vector<std::string> missing;
    std::string error;
    ASSERT_TRUE(pyroPrepareSource(field, entry, volumes, &prepared, &missing, &error)) << error;
    EXPECT_FALSE(prepared.ready);
    ASSERT_EQ(1u, missing.size());
    EXPECT_EQ("smoke", missing.front());
    ASSERT_TRUE(pyroApplySource(field, prepared, kFrameStep, true, &error)) << error;
    EXPECT_NEAR(2., densityAt(field, 3, 3, 3), 1e-6);

    ASSERT_TRUE(pyroPrepareSource(field, entry, volumes, &prepared, &missing, &error)) << error;
    EXPECT_EQ(1u, missing.size());
}

// A source of fuel fills the flame field alone: the smoke comes from the combustion reading it.
TEST(PyroSourcing, AFuelSourceFillsFlameAndLeavesTheRestToCombustion)
{
    const std::vector<PyroSourceVolume> volumes = { scalarVolume("fuel", 0.8f, tileBox(2)) };
    SparseTileField field = simulation(0.f);
    const int flame = field.addScalarField(kPyroFlameField, 0.f);
    PyroSourceEntry entry = scalarEntry(PyroSourceOperation::eMaximum);
    entry.sourceVolume = "fuel";
    entry.targetField = kPyroFlameField;
    applyOnce(field, entry, volumes);
    EXPECT_NEAR(0.8, field.scalarValue(flame, 3, 3, 3), 1e-6);
    EXPECT_EQ(0.f, densityAt(field, 3, 3, 3));
    for (int axis = 0; axis < 3; ++axis) {
        EXPECT_EQ(0.f, field.velocityValue(axis, 3, 3, 3));
    }

    (void)pyroApplyCombustion(field, kFrameStep, PyroCombustionPassSettings());
    EXPECT_NEAR(0.4, densityAt(field, 3, 3, 3), 1e-6);
}

TEST(PyroSourcing, AFrameRangeSourcesNothingPastItsLastFrame)
{
    PyroSourceRange range;
    range.limit = true;
    range.type = PyroSourceRangeType::eFrameRange;
    range.first = 1;
    range.last = 5;
    range.cycleLength = 24;
    for (int frame = 1; frame <= 5; ++frame) {
        int source = 0;
        EXPECT_TRUE(pyroSourceFrame(range, frame, &source)) << "frame " << frame;
        EXPECT_EQ(frame, source);
    }
    int source = 0;
    EXPECT_FALSE(pyroSourceFrame(range, 6, &source));
    EXPECT_FALSE(pyroSourceFrame(range, 24, &source));

    range.limit = false;
    EXPECT_TRUE(pyroSourceFrame(range, 6, &source));
    EXPECT_EQ(6, source);

    range.limit = true;
    range.type = PyroSourceRangeType::eStaticFrame;
    range.frame = 3;
    EXPECT_TRUE(pyroSourceFrame(range, 40, &source));
    EXPECT_EQ(3, source);
}

TEST(PyroSourcing, CycleLengthRepeatsTheRange)
{
    PyroSourceRange range;
    range.limit = true;
    range.first = 1;
    range.last = 5;
    range.cycleLength = 10;
    for (int frame = 1; frame <= 40; ++frame) {
        int source = 0;
        const int into = (frame - 1) % 10;
        EXPECT_EQ(into < 5, pyroSourceFrame(range, frame, &source)) << "frame " << frame;
        if (into < 5) {
            EXPECT_EQ(1 + into, source) << "frame " << frame;
        }
    }
    int source = 0;
    EXPECT_TRUE(pyroSourceFrame(range, -8, &source));
    EXPECT_EQ(2, source);
}

TEST(PyroSourcing, AnInstanceMovesTheVolumeToItsPoint)
{
    const PyroSourceVolume volume = scalarVolume("src", 4.f, { { 0, 0, 0 } });
    const std::vector<PyroSourceVolume> volumes = {
        { "src", pyroInstanceGrid(volume.grid, { 1.6, 0., 0. }, { 0., 0., 0., 1. }, { 0., 0., 0. }) },
    };
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    std::vector<SparseTileCoord> tiles;
    for (int x = 0; x < 4; ++x) {
        tiles.push_back({ x, 0, 0 });
    }
    field.setActiveTiles(tiles);
    applyOnce(field, scalarEntry(PyroSourceOperation::eCopy), volumes);
    EXPECT_NEAR(4., densityAt(field, 16 + 3, 3, 3), 1e-5);
    EXPECT_NEAR(0., densityAt(field, 3, 3, 3), 1e-6);
}
