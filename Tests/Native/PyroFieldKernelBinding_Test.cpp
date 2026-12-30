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
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Native/PyroMicrosolverTestSupport.h"

#include "Engine/Geo/Pyro/PyroFieldKernelBinding.h"
#include "Engine/Geo/Pyro/PyroFieldKernelGpu.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Kernel/KernelGpuCodegen.h"
#include "Engine/Kernel/KernelParser.h"

#ifdef NATRON_HAVE_GPU
#include "Native/NativeGpuParity.h"

#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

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
        const std::string& writable = "*",
        const GeoKernelParameters* parameters = nullptr)
{
    const PyroFieldKernelLayout layout = pyroFieldKernelLayout(field, group, writable);
    const PyroFieldKernelBinding binding(layout, parameters);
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

std::string
gpuPlanReason(const std::string& source, const SparseTileField& field)
{
    KernelProgram program;
    std::string message;
    if (!compile(source, field, program, &message)) {
        return "does not compile: " + message;
    }
    return kernelGpuPlan(program, pyroFieldKernelGpuTarget()).cpuOnlyReason;
}

#ifdef NATRON_HAVE_GPU
gpu::GpuStatus
gpuFailure(const std::string& message)
{
    gpu::GpuStatus s;
    s.result = VK_ERROR_INITIALIZATION_FAILED;
    s.message = message;
    return s;
}

gpu::GpuStatus
gpuRun(GpuParityRuntime& rt,
       const std::string& source,
       SparseTileField& field,
       const GeoKernelParameters* parameters = nullptr)
{
    KernelProgram program;
    std::string message;
    if (!compile(source, field, program, &message, "*", "*", parameters)) {
        return gpuFailure(message);
    }
    const KernelGpuPlan plan = kernelGpuPlan(program, pyroFieldKernelGpuTarget());
    if (!plan.cpuOnlyReason.empty()) {
        return gpuFailure(plan.cpuOnlyReason);
    }
    PyroFieldKernelRunOptions options;
    options.timeInc = kDt;
    options.parameters = parameters;

    gpu::GpuRuntime& vk = rt.runtime();
    SparseTileFieldGpu device;
    gpu::GpuStatus s = device.upload(vk, field);
    std::unique_ptr<gpu::GpuRecordContext> context;
    if (s) {
        s = vk.newRecordContext(context);
    }
    if (s) {
        PyroMicrosolverGpu recorder(vk, context, std::function<bool()>());
        s = pyroFieldKernelRecordGpu(recorder, program, plan, field, device, options);
    }
    if (s) {
        s = context->submitAndWait();
    }
    if (s) {
        s = device.download(vk, field);
    }
    device.release();
    return s;
}

KernelRunResult
cpuRun(const std::string& source, SparseTileField& field, const GeoKernelParameters* parameters = nullptr)
{
    KernelProgram program;
    std::string message;
    KernelRunResult failed;
    failed.status = KernelRunStatus::eFailed;
    if (!compile(source, field, program, &message, "*", "*", parameters)) {
        failed.error = message;
        return failed;
    }
    PyroFieldKernelRunOptions options;
    options.timeInc = kDt;
    options.parameters = parameters;
    return pyroFieldKernelRun(program, field, options);
}

void
expectSameDensity(const SparseTileField& cpu, const SparseTileField& gpu)
{
    const int density = cpu.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    ASSERT_EQ(gpu.scalarFieldIndex(kPyroDensityField), density);
    ASSERT_EQ(cpu.tileCount(), gpu.tileCount());
    const float* want = cpu.scalarData(density);
    const float* got = gpu.scalarData(density);
    for (std::size_t n = 0; n < cpu.tileCount() * kSparseTileVoxels; ++n) {
        ASSERT_NEAR(got[n], want[n], 1e-5) << "voxel " << n;
    }
}
#endif // NATRON_HAVE_GPU

} // namespace

TEST(PyroFieldKernelBinding, DensityTimesHalfHalvesTheDensity)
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

TEST(PyroFieldKernelBinding, VelocityAddMatchesAnAddVelocityStep)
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

TEST(PyroFieldKernelBinding, NeighbourReadAcrossATileSeamMatchesADenseReference)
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

TEST(PyroFieldKernelBinding, WriteToANonWritableFieldIsACompileError)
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

TEST(PyroFieldKernelBinding, WrittenFieldsAndVelocityAreReported)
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

TEST(PyroFieldKernelBinding, ReadingAFieldAsTheOtherKindIsACompileErrorWithItsLine)
{
    SparseTileField field = makeField(cube());
    (void)field.addVectorField("Cd", { 0.f, 0.f, 0.f });
    SparseTileField side = makeField(cube());
    (void)side.addVectorField("wind", { 0.f, 0.f, 0.f });
    (void)side.addScalarField("mask", 0.f);
    PyroFieldKernelLayout layout = pyroFieldKernelLayout(field, "*", "*");
    layout.sideFields = pyroFieldKernelSideFields(side);
    const PyroFieldKernelBinding binding(layout);

    const struct {
        const char* source;
        const char* says;
    } refused[] = {
        { "@density = 1;\n@density = volumesample(0, \"Cd\", @P);", "holds vectors" },
        { "@density = 1;\nv@Cd = volumesamplev(0, \"density\", @P);", "holds scalars" },
        { "@density = 1;\nv@Cd = volumegradient(0, \"vel\", @P);", "needs a scalar field" },
        { "@density = 1;\nv@Cd = volumegradient(0, \"Cd\", @P);", "needs a scalar field" },
        { "@density = 1;\n@density = volumesample(1, \"wind\", @P);", "holds vectors" },
        { "@density = 1;\nv@Cd = volumesamplev(1, \"mask\", @P);", "holds scalars" },
        { "@density = 1;\n@density = f@opinput1_wind;", "holds vectors" },
    };
    for (const auto& c : refused) {
        KernelProgram program;
        KernelCompileError error;
        EXPECT_FALSE(kernelCompile(c.source, binding, program, error)) << c.source;
        EXPECT_EQ(error.line, 2) << c.source << ": " << error.message;
        EXPECT_NE(error.message.find(c.says), std::string::npos) << c.source << ": " << error.message;
    }

    const char* const accepted[] = {
        "v@Cd = volumesamplev(0, \"Cd\", @P);",
        "v@Cd = volumegradient(0, \"density\", @P);",
        "v@Cd = volumesamplev(1, \"wind\", @P);",
        "@density = volumesample(1, \"mask\", @P);",
        "v@Cd = @opinput1_wind;",
        "@density = volumesample(1, \"absent\", @P);",
    };
    for (const char* source : accepted) {
        KernelProgram program;
        KernelCompileError error;
        EXPECT_TRUE(kernelCompile(source, binding, program, error)) << source << ": " << error.message;
    }
}

TEST(PyroFieldKernelBinding, AVolumeSampleSnippetSolvesOnTheCpu)
{
    const SparseTileField field = makeField(cube());
    const std::string reason = gpuPlanReason("@density = volumesample(0, \"density\", @P);", field);
    EXPECT_NE(reason.find("volumesample"), std::string::npos) << reason;
    EXPECT_EQ(gpuPlanReason("@density *= 0.5;", field), std::string());
}

TEST(PyroFieldKernelBinding, DensityRunsTheSameOnTheGpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    SparseTileField cpu = makeField(cube());
    const int density = cpu.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    fillPattern(cpu, density);
    SparseTileField gpu = cpu;

    const std::string source = "@density = @density * 0.001 + @ix * 0.01 + @P.y * 0.25 + @Time;";
    const KernelRunResult result = cpuRun(source, cpu);
    ASSERT_EQ(result.status, KernelRunStatus::eDone) << result.error;
    const gpu::GpuStatus s = gpuRun(*rt, source, gpu);
    ASSERT_TRUE(bool(s)) << s.message;
    expectSameDensity(cpu, gpu);
#endif
}

TEST(PyroFieldKernelBinding, ChannelReadsRunTheSameOnTheGpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    SparseTileField cpu = makeField(cube());
    const int density = cpu.scalarFieldIndex(kPyroDensityField);
    ASSERT_GE(density, 0);
    fillPattern(cpu, density);
    SparseTileField gpu = cpu;

    GeoKernelParameters parameters;
    GeoKernelParameter k;
    k.values = { 0.75, 0., 0. };
    parameters["k"] = k;
    GeoKernelParameter offset;
    offset.components = 3;
    offset.values = { 0.5, -2., 3. };
    parameters["offset"] = offset;

    const std::string source = "@density = @density * 0.001 * ch(\"k\") + chv(\"offset\").y;";
    const KernelRunResult result = cpuRun(source, cpu, &parameters);
    ASSERT_EQ(result.status, KernelRunStatus::eDone) << result.error;
    const gpu::GpuStatus s = gpuRun(*rt, source, gpu, &parameters);
    ASSERT_TRUE(bool(s)) << s.message;
    expectSameDensity(cpu, gpu);
#endif
}

TEST(PyroFieldKernelBinding, VelocityRunsTheSameOnTheGpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    SparseTileField cpu = makeField(cube());
    pyrotest::AddVelocityStep(0, 0.3f, 0.05f).applyCpu(cpu, PyroSubstep());
    pyrotest::AddVelocityStep(1, -0.2f, 0.1f).applyCpu(cpu, PyroSubstep());
    SparseTileField gpu = cpu;

    const std::string source = "@vel += set(0, 1, 0) * @TimeInc + @vel * 0.25;";
    const KernelRunResult result = cpuRun(source, cpu);
    ASSERT_EQ(result.status, KernelRunStatus::eDone) << result.error;
    const gpu::GpuStatus s = gpuRun(*rt, source, gpu);
    ASSERT_TRUE(bool(s)) << s.message;

    ASSERT_EQ(cpu.velocityTileCount(), gpu.velocityTileCount());
    for (int axis = 0; axis < 3; ++axis) {
        const float* want = cpu.velocityData(axis);
        const float* got = gpu.velocityData(axis);
        for (std::size_t n = 0; n < cpu.velocityTileCount() * kSparseTileVoxels; ++n) {
            ASSERT_NEAR(got[n], want[n], 1e-5) << "axis " << axis << ", face " << n;
        }
    }
#endif
}

TEST(PyroFieldKernelBinding, ARunawayLoopFailsTheGpuFrame)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    SparseTileField field = makeField(cube());
    const gpu::GpuStatus s = gpuRun(*rt, "while (1) { @density += 1; }", field);
    EXPECT_FALSE(bool(s));
    EXPECT_NE(s.message.find("budget"), std::string::npos) << s.message;
    EXPECT_NE(s.message.find(kPyroFieldKernelGpuRunawayMessage), std::string::npos) << s.message;
#endif
}
