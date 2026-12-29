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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroFields.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.1;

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

// A dense box from the first voxel centre to the last, so the bounds keep exactly the field's tiles.
PyroStepSettings
boxSettings(int tiles)
{
    const double extent = (tiles * kSparseTileDim - 1) * kVoxel;
    PyroStepSettings s;
    s.bounds.limitMaximumSize = true;
    s.bounds.dense = true;
    s.bounds.size = { extent, extent, extent };
    s.bounds.center = { 0.5 * extent, 0.5 * extent, 0.5 * extent };
    s.staticBounds = true;
    s.fixedSubsteps = true;

    return s;
}

// A field over tiles^3 tiles with a flame field of @p flame inside the ball of @p radius voxels
// around the centre, 0 elsewhere.
SparseTileField
flameBall(int tiles,
          int radius,
          float flame)
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(tileBox(tiles));
    const int index = field.addScalarField(kPyroFlameField, 0.f);
    const int n = tiles * kSparseTileDim;
    const int c = n / 2;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            for (int k = 0; k < n; ++k) {
                const int di = i - c, dj = j - c, dk = k - c;
                if (di * di + dj * dj + dk * dk <= radius * radius) {
                    (void)field.setScalarValue(index, i, j, k, flame);
                }
            }
        }
    }

    return field;
}

float
maxScalar(const SparseTileField& field,
          const char* name)
{
    const int index = field.scalarFieldIndex(name);
    const float* data = field.scalarData(index);
    float worst = 0.f;
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        worst = std::max(worst, data[i]);
    }

    return worst;
}

} // namespace

TEST(PyroCombustion, FlameBurnsOutOverItsLifespan)
{
    PyroStepSettings s = boxSettings(2);
    s.combustion.flame.createFlame = true;
    s.combustion.flame.flameLifespan = 0.5;
    PyroStepper stepper(flameBall(2, 5, 1.f));
    std::string error;
    // At 24 frames per second, 0.5 seconds is 12 solved frames.
    for (int frame = 1; frame <= 11; ++frame) {
        ASSERT_EQ(PyroStepResult::eOk, stepper.step(frame, s, PyroStepHooks(), NULL, &error)) << error;
    }
    ASSERT_TRUE(stepper.syncHost(&error)) << error;
    const float before = maxScalar(stepper.field(), kPyroFlameField);
    EXPECT_NEAR(before, 1. / 12., 1e-3);

    ASSERT_EQ(PyroStepResult::eOk, stepper.step(12, s, PyroStepHooks(), NULL, &error)) << error;
    ASSERT_TRUE(stepper.syncHost(&error)) << error;
    EXPECT_LT(maxScalar(stepper.field(), kPyroFlameField), 1e-5f);
}

TEST(PyroCombustion, BurnIsZeroWithoutTheFlameField)
{
    PyroCombustionSettings c;
    c.flameLifespan = 0.25;
    EXPECT_EQ(0., pyroFlameBurn(0.1, c));
    c.createFlame = true;
    EXPECT_NEAR(0.4, pyroFlameBurn(0.1, c), 1e-12);
    c.flameLifespan = 0.;
    EXPECT_THROW(pyroValidateCombustionSettings(c), std::invalid_argument);
}

TEST(PyroCombustion, ExpansionWritesTheRemappedFlame)
{
    SparseTileField field = flameBall(2, 4, 0.5f);
    PyroCombustionPassSettings pass;
    pass.flame.addExpansion = true;
    pass.flame.expansionRate = 3.;
    pass.flame.expansionFlame.range = { 0., 0.25 };
    (void)pyroApplyCombustion(field, 0.1, pass);
    const int divergence = field.scalarFieldIndex(kPyroDivergenceField);
    ASSERT_GE(divergence, 0);
    EXPECT_FLOAT_EQ(3.f, field.scalarValue(divergence, 8, 8, 8));
    EXPECT_FLOAT_EQ(0.f, field.scalarValue(divergence, 1, 1, 1));

    pass.flame.addExpansion = false;
    SparseTileField still = flameBall(2, 4, 0.5f);
    (void)pyroApplyCombustion(still, 0.1, pass);
    EXPECT_LT(still.scalarFieldIndex(kPyroDivergenceField), 0);
}

TEST(PyroCombustion, TheExpansionControlScalesTheGoalDivergenceAtDtZero)
{
    SparseTileField field = flameBall(2, 4, 0.5f);
    const int control = field.addScalarField("control", 0.f);
    for (int i = 0; i < 2 * kSparseTileDim; ++i) {
        for (int j = 0; j < 2 * kSparseTileDim; ++j) {
            for (int k = 0; k < 2 * kSparseTileDim; ++k) {
                (void)field.setScalarValue(control, i, j, k, (i < kSparseTileDim) ? 0.25f : 0.75f);
            }
        }
    }
    PyroCombustionPassSettings pass;
    pass.emitDensity = false;
    pass.flame.addExpansion = true;
    pass.flame.expansionRate = 4.;
    pass.flame.expansionFlame.range = { 0., 0.5 };
    pass.flame.expansionControl.use = true;
    pass.flame.expansionControl.field = "control";
    const std::string note = pyroApplyCombustion(field, 0., pass);
    EXPECT_EQ(note.find("not scaled"), std::string::npos) << note;
    const int divergence = field.scalarFieldIndex(kPyroDivergenceField);
    ASSERT_GE(divergence, 0);
    EXPECT_FLOAT_EQ(1.f, field.scalarValue(divergence, 7, 8, 8));
    EXPECT_FLOAT_EQ(3.f, field.scalarValue(divergence, 8, 8, 8));
    EXPECT_FLOAT_EQ(0.f, field.scalarValue(divergence, 1, 1, 1));

    pass.flame.expansionControl.remap.range = { 0.5, 0.5 };
    (void)pyroApplyCombustion(field, 0., pass);
    EXPECT_FLOAT_EQ(0.f, field.scalarValue(divergence, 7, 8, 8));
    EXPECT_FLOAT_EQ(4.f, field.scalarValue(divergence, 8, 8, 8));
}

TEST(PyroCombustion, ANonFiniteExpansionControlIsRefused)
{
    PyroCombustionSettings c;
    c.expansionControl.remap.range = { 0., std::nan("") };
    EXPECT_THROW(pyroValidateCombustionSettings(c), std::invalid_argument);
    c.expansionControl.remap.range = { 0., 1. };
    c.expansionControl.remap.ramp = { 0.f, std::nanf("") };
    EXPECT_THROW(pyroValidateCombustionSettings(c), std::invalid_argument);
}

// A ball of fuel, sourced once into a field that has no flame, with only Create Flame and Add
// Expansion turned on.
TEST(PyroCombustion, AFuelBallBurnsIntoSmokeAndExpands)
{
    const int tiles = 3;
    const int n = tiles * kSparseTileDim;
    PyroStepSettings s = boxSettings(tiles);
    s.combustion.flame.createFlame = true;
    s.combustion.flame.addExpansion = true;
    const SparseTileField fuel = flameBall(tiles, 5, 1.f);
    PyroStepHooks hooks;
    hooks.source = [&fuel, n](SparseTileField& field, const PyroSubstep& sub) {
        if ((sub.frame != 1) || (sub.index != 0)) {
            return;
        }
        const int from = fuel.scalarFieldIndex(kPyroFlameField);
        int to = field.scalarFieldIndex(kPyroFlameField);
        if (to < 0) {
            to = field.addScalarField(kPyroFlameField, 0.f);
        }
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) {
                for (int k = 0; k < n; ++k) {
                    (void)field.setScalarValue(to, i, j, k, fuel.scalarValue(from, i, j, k));
                }
            }
        }
    };
    SparseTileField start = pyroMakeField(kVoxel, 1.);
    start.setActiveTiles(tileBox(tiles));
    PyroStepper stepper(std::move(start));
    std::string error;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, s, hooks, NULL, &error)) << error;
    ASSERT_TRUE(stepper.syncHost(&error)) << error;
    const float burning = maxScalar(stepper.field(), kPyroFlameField);
    EXPECT_GT(burning, 0.f);
    EXPECT_LT(burning, 1.f);
    // Emission keeps the larger of the smoke and half the flame it reads, 1 before it burns.
    const float smoke = maxScalar(stepper.field(), kPyroDensityField);
    EXPECT_GT(smoke, 0.4f);
    EXPECT_LE(smoke, 0.5f + 1e-5f);

    const int divergence = stepper.field().scalarFieldIndex(kPyroDivergenceField);
    ASSERT_GE(divergence, 0);
    const float* goal = stepper.field().scalarData(divergence);
    double integral = 0.;
    for (std::size_t i = 0; i < stepper.field().tileCount() * kSparseTileVoxels; ++i) {
        integral += goal[i] * kVoxel * kVoxel * kVoxel;
    }
    EXPECT_GT(integral, 0.);

    for (int frame = 2; frame <= 14; ++frame) {
        ASSERT_EQ(PyroStepResult::eOk, stepper.step(frame, s, hooks, NULL, &error)) << error;
    }
    ASSERT_TRUE(stepper.syncHost(&error)) << error;
    EXPECT_LT(maxScalar(stepper.field(), kPyroFlameField), 1e-5f);
    EXPECT_GT(maxScalar(stepper.field(), kPyroDensityField), 0.05f) << "the smoke outlives its flame";
}

// The pressure solve makes each cell's divergence its goal, so the flux out of the whole box
// sums to the integrated goal divergence when the region is open.
TEST(PyroCombustion, ExpansionPushesTheGoalDivergenceOutward)
{
    const int tiles = 3;
    const int n = tiles * kSparseTileDim;
    PyroStepSettings s = boxSettings(tiles);
    s.combustion.flame.addExpansion = true;
    s.combustion.flame.expansionRate = 2.;
    s.project.pressure.tolerance = 1e-6;
    s.project.pressure.maxIterations = 400;
    PyroStepper stepper(flameBall(tiles, 5, 1.f));
    std::string error;
    PyroStepStats stats;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, s, PyroStepHooks(), &stats, &error)) << error;
    EXPECT_FALSE(stats.removedNetDivergence);
    ASSERT_TRUE(stepper.syncHost(&error)) << error;
    const SparseTileField& field = stepper.field();
    const int divergence = field.scalarFieldIndex(kPyroDivergenceField);
    ASSERT_GE(divergence, 0);

    double goal = 0.;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            for (int k = 0; k < n; ++k) {
                goal += field.scalarValue(divergence, i, j, k);
            }
        }
    }
    double outward = 0.;
    for (int a = 0; a < n; ++a) {
        for (int b = 0; b < n; ++b) {
            outward += field.velocityValue(0, n, a, b) - field.velocityValue(0, 0, a, b);
            outward += field.velocityValue(1, a, n, b) - field.velocityValue(1, a, 0, b);
            outward += field.velocityValue(2, a, b, n) - field.velocityValue(2, a, b, 0);
        }
    }
    const double h = field.voxelSize();
    const double volume = goal * h * h * h;
    const double flux = outward * h * h;
    EXPECT_GT(volume, 0.);
    EXPECT_NEAR(flux, volume, 1e-3 * volume);
}

// With every side closed the flame's expansion has nowhere to go, so the projection takes the
// net goal divergence out of the region and says so.
TEST(PyroCombustion, ExpansionInASealedDomainRemovesTheNetDivergence)
{
    const int tiles = 3;
    const int n = tiles * kSparseTileDim;
    PyroStepSettings s = boxSettings(tiles);
    s.combustion.flame.addExpansion = true;
    s.combustion.flame.expansionRate = 2.;
    s.project.pressure.tolerance = 1e-6;
    s.project.pressure.maxIterations = 400;
    s.project.pressure.walls.enabled = true;
    s.project.pressure.walls.min = { 0, 0, 0 };
    s.project.pressure.walls.max = { n, n, n };
    s.project.pressure.walls.closed = { true, true, true, true, true, true };
    PyroStepper stepper(flameBall(tiles, 5, 1.f));
    std::string error;
    PyroStepStats stats;
    ASSERT_EQ(PyroStepResult::eOk, stepper.step(1, s, PyroStepHooks(), &stats, &error)) << error;
    EXPECT_TRUE(stats.removedNetDivergence);
}

TEST(PyroCombustion, AnAbortInsideASubstepStopsTheFrame)
{
    PyroStepSettings s = boxSettings(2);
    s.combustion.flame.createFlame = true;
    s.combustion.flame.flameLifespan = 0.5;
    s.project.pressure.tolerance = 0.;
    s.project.pressure.maxIterations = 400;
    std::string error;

    PyroStepper untouched(flameBall(2, 5, 1.f));
    PyroStepHooks before;
    before.aborted = []() {
        return true;
    };
    PyroStepStats stopped;
    EXPECT_EQ(PyroStepResult::eAborted, untouched.step(1, s, before, &stopped, &error)) << error;
    EXPECT_EQ(0, stopped.substeps);

    PyroStepper stepper(flameBall(2, 5, 1.f));
    int polls = 0;
    PyroStepHooks inside;
    inside.aborted = [&polls]() {
        ++polls;

        return polls > 1;
    };
    PyroStepStats stats;
    EXPECT_EQ(PyroStepResult::eAborted, stepper.step(1, s, inside, &stats, &error)) << error;
    EXPECT_EQ(1, stats.substeps) << "a substep stopped part way may have touched the field";
    EXPECT_LE(polls, 4) << "the frame ran on after the abort";
}
