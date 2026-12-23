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

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Native/PyroMicrosolverTestSupport.h"

#include "Engine/Geo/Pyro/PyroFieldKernel.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Kernel/KernelParser.h"

NATRON_NAMESPACE_USING

namespace {

constexpr double kVoxel = 0.1;
constexpr double kDt = 1. / 48.;

SparseTileField
makeField(std::vector<SparseTileCoord> tiles)
{
    SparseTileField field = pyroMakeField(kVoxel, 1.);
    field.setActiveTiles(std::move(tiles));
    return field;
}

std::vector<SparseTileCoord>
cube()
{
    std::vector<SparseTileCoord> coords;
    for (int x = 0; x < 2; ++x) {
        for (int y = 0; y < 2; ++y) {
            for (int z = 0; z < 2; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }
    return coords;
}

float
pattern(int i, int j, int k)
{
    return float(i) + 10.f * float(j) + 100.f * float(k);
}

void
fillPattern(SparseTileField& field, int scalar)
{
    for (std::size_t s = 0; s < field.tileCount(); ++s) {
        const SparseTileCoord& c = field.topology().coordOf(std::int32_t(s));
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const int i = c.x * kSparseTileDim + x;
                    const int j = c.y * kSparseTileDim + y;
                    const int k = c.z * kSparseTileDim + z;
                    ASSERT_TRUE(field.setScalarValue(scalar, i, j, k, pattern(i, j, k)));
                }
            }
        }
    }
}

bool
compile(const std::string& source,
        const SparseTileField& field,
        KernelProgram& program,
        std::string* message,
        const std::string& group = "*",
        const std::string& writable = "*")
{
    const PyroFieldKernelLayout layout = pyroFieldKernelLayout(field, group, writable);
    const PyroFieldKernelBinding binding(layout);
    KernelCompileError error;
    const bool ok = kernelCompile(source, binding, program, error);
    if (!ok && message) {
        *message = "line " + std::to_string(error.line) + ": " + error.message;
    }
    return ok;
}

KernelRunResult
run(const std::string& source, SparseTileField& field, int threads = 0)
{
    KernelProgram program;
    std::string message;
    if (!compile(source, field, program, &message)) {
        KernelRunResult failed;
        failed.status = KernelRunStatus::eFailed;
        failed.error = message;
        return failed;
    }
    PyroFieldKernelRunOptions options;
    options.timeInc = kDt;
    options.threads = threads;
    return pyroFieldKernelRun(program, field, options);
}

} // namespace

TEST(PyroFieldKernel, DensityTimesHalfHalvesTheDensity)
{
    SparseTileField field = makeField(cube());
    const int density = field.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    fillPattern(field, density);
    const std::vector<float> before(field.scalarData(density), field.scalarData(density) + field.tileCount() * kSparseTileVoxels);

    const KernelRunResult result = run("@density *= 0.5;", field);
    ASSERT_EQ(result.status, KernelRunStatus::eDone) << result.error;

    const float* after = field.scalarData(density);
    for (std::size_t n = 0; n < before.size(); ++n) {
        ASSERT_EQ(after[n], before[n] * 0.5f) << "voxel " << n;
    }
}

TEST(PyroFieldKernel, VelocityAddMatchesAnAddVelocityStep)
{
    SparseTileField wrangled = makeField(cube());
    pyrotest::AddVelocityStep(0, 0.3f, 0.05f).applyCpu(wrangled, PyroSubstep());
    pyrotest::AddVelocityStep(1, -0.2f, 0.1f).applyCpu(wrangled, PyroSubstep());
    SparseTileField reference = wrangled;

    const KernelRunResult result = run("@vel += set(0, 1, 0) * @TimeInc;", wrangled);
    ASSERT_EQ(result.status, KernelRunStatus::eDone) << result.error;
    pyrotest::AddVelocityStep(1, float(kDt), 0.f).applyCpu(reference, PyroSubstep());

    // The faces of tiles outside the smoke touch no voxel the snippet ran on.
    const std::vector<std::uint8_t>& core = wrangled.velocityCoreTiles();
    std::size_t compared = 0;
    for (std::size_t slot = 0; slot < wrangled.velocityTileCount(); ++slot) {
        if (!core[slot]) {
            continue;
        }
        for (int axis = 0; axis < 3; ++axis) {
            const float* got = wrangled.velocityData(axis) + slot * kSparseTileVoxels;
            const float* want = reference.velocityData(axis) + slot * kSparseTileVoxels;
            for (int e = 0; e < kSparseTileVoxels; ++e) {
                ASSERT_NEAR(got[e], want[e], 1e-5) << "axis " << axis << ", slot " << slot << ", voxel " << e;
                ++compared;
            }
        }
    }
    EXPECT_EQ(compared, std::size_t(3) * 8 * kSparseTileVoxels);
}

TEST(PyroFieldKernel, NeighbourReadAcrossATileSeamMatchesADenseReference)
{
    SparseTileField field = makeField({ { 0, 0, 0 }, { 1, 0, 0 } });
    const int density = field.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    fillPattern(field, density);
    SparseTileField threaded = field;

    const std::string source = "@out = volumesample(0, \"density\", @P + set(0.05, 0, 0));";
    KernelRunResult result = run(source, field, 1);
    ASSERT_EQ(result.status, KernelRunStatus::eDone) << result.error;
    result = run(source, threaded, 4);
    ASSERT_EQ(result.status, KernelRunStatus::eDone) << result.error;

    const int out = field.scalarFieldIndex("out");
    ASSERT_GE(out, 0);
    EXPECT_EQ(field.vectorFieldIndex("out"), -1);
    constexpr int kWidth = 2 * kSparseTileDim;
    std::vector<float> dense(std::size_t(kWidth) * kSparseTileDim * kSparseTileDim, 0.f);
    const auto at = [&](int i, int j, int k) -> float& {
        return dense[(std::size_t(i) * kSparseTileDim + std::size_t(j)) * kSparseTileDim + std::size_t(k)];
    };
    for (int i = 0; i < kWidth; ++i) {
        for (int j = 0; j < kSparseTileDim; ++j) {
            for (int k = 0; k < kSparseTileDim; ++k) {
                at(i, j, k) = pattern(i, j, k);
            }
        }
    }
    for (int i = 0; i < kWidth; ++i) {
        for (int j = 0; j < kSparseTileDim; ++j) {
            for (int k = 0; k < kSparseTileDim; ++k) {
                const float ahead = (i + 1 < kWidth) ? at(i + 1, j, k) : 0.f;
                const float want = 0.5f * (at(i, j, k) + ahead);
                EXPECT_NEAR(field.scalarValue(out, i, j, k), want, 2e-3) << i << " " << j << " " << k;
                EXPECT_EQ(field.scalarValue(out, i, j, k), threaded.scalarValue(threaded.scalarFieldIndex("out"), i, j, k));
                EXPECT_EQ(field.scalarValue(density, i, j, k), pattern(i, j, k));
            }
        }
    }
}

TEST(PyroFieldKernel, WriteToANonWritableFieldIsACompileError)
{
    const SparseTileField field = makeField(cube());
    KernelProgram program;
    std::string message;
    EXPECT_FALSE(compile("@temperature = 1;", field, program, &message, "*", "density"));
    EXPECT_NE(message.find("not one of the fields to write"), std::string::npos) << message;

    EXPECT_FALSE(compile("@newfield = 1;", field, program, &message, "*", "density"));
    EXPECT_NE(message.find("not one of the fields to write"), std::string::npos) << message;

    EXPECT_FALSE(compile("@temperature = 1;", field, program, &message, "density", "*"));
    EXPECT_NE(message.find("Group"), std::string::npos) << message;

    EXPECT_FALSE(compile("@vel = set(0, 1, 0);", field, program, &message, "*", "* ^vel"));
    EXPECT_NE(message.find("not one of the fields to write"), std::string::npos) << message;

    EXPECT_TRUE(compile("@density = 1;", field, program, &message, "*", "density")) << message;
}

TEST(PyroFieldKernel, WrittenFieldsAndVelocityAreReported)
{
    const SparseTileField field = makeField(cube());
    KernelProgram program;
    std::string message;
    ASSERT_TRUE(compile("@vel += set(0, 1, 0); v@swirl = @vel; @heat = @density;", field, program, &message)) << message;
    EXPECT_TRUE(pyroFieldKernelWritesVelocity(program));
    EXPECT_FALSE(pyroFieldKernelReadsNeighbours(program));
    const std::vector<PyroResidentField> written = pyroFieldKernelWrittenFields(program);
    ASSERT_EQ(written.size(), std::size_t(2));
    for (const PyroResidentField& f : written) {
        if (f.name == "swirl") {
            EXPECT_EQ(f.type, PyroResidentField::Type::eVector);
        } else {
            EXPECT_EQ(f.name, "heat");
            EXPECT_EQ(f.type, PyroResidentField::Type::eScalar);
        }
    }
}
