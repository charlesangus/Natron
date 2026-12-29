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
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

#include "Native/NativeGpuParity.h"

#include "Engine/Geo/Sparse/SparseTileField.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

// sparse_tiles_test.slang's SparseTileSampleParams.
struct SparseTileSampleParams {
    uint32_t mode;
    uint32_t tileCount;
    uint32_t stride;
    uint32_t cubic;
    uint32_t count;
    float backgroundX;
    float backgroundY;
    float backgroundZ;
    float originX;
    float originY;
    float originZ;
    float voxelSize;
    float velocityVoxelSize;
};

static_assert(std::is_trivially_copyable<SparseTileSampleParams>::value, "pushed to the GPU");
static_assert(sizeof(SparseTileSampleParams) == 52, "must match sparse_tiles_test.slang");

constexpr uint32_t kModeIndex = 0;
constexpr uint32_t kModeWorld = 1;
constexpr uint32_t kModeVelocity = 2;

constexpr double kVoxelSize = 0.5;
constexpr double kVelocityScale = 2.;
const SparseTileVec3d kOrigin { 0.25, -0.5, 1. };

bool
transfer(gpu::GpuRuntime& runtime,
         gpu::GpuBuffer& buffer,
         void* data,
         std::size_t bytes,
         bool toDevice)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { data, bytes };
    gpu::GpuStatus s = toDevice ? runtime.upload(range, buffer, 0, done) : runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

// A field with random tiles in [-2, 4)^3 and random values in [0.5, 1.5]; backgrounds near 1 keep
// the relative tolerance meaningful everywhere. The origin and voxel sizes are dyadic, so points on
// a 1/1024 index grid map between world and index space exactly in float and in double.
void
makeField(SparseTileField& field,
          std::mt19937& rng)
{
    field.addScalarField("density", 1.f);
    field.addVectorField("colour", SparseTileVec3f { 0.75f, 1.25f, 1.f });
    field.setVelocityBackground(SparseTileVec3f { 1.1f, 0.9f, 1.3f });

    std::bernoulli_distribution active(0.6);
    std::vector<SparseTileCoord> tiles;
    for (int x = -2; x < 4; ++x) {
        for (int y = -2; y < 4; ++y) {
            for (int z = -2; z < 4; ++z) {
                if (active(rng)) {
                    SparseTileCoord c;
                    c.x = x;
                    c.y = y;
                    c.z = z;
                    tiles.push_back(c);
                }
            }
        }
    }
    field.setActiveTiles(tiles);

    std::uniform_real_distribution<float> value(0.5f, 1.5f);
    const std::size_t voxels = field.tileCount() * kSparseTileVoxels;
    for (std::size_t i = 0; i < voxels; ++i) {
        field.scalarData(0)[i] = value(rng);
    }
    for (std::size_t i = 0; i < voxels * 3; ++i) {
        field.vectorData(0)[i] = value(rng);
    }
    for (int a = 0; a < 3; ++a) {
        for (std::size_t i = 0; i < field.velocityTileCount() * kSparseTileVoxels; ++i) {
            field.velocityData(a)[i] = value(rng);
        }
    }
}

// Index-space points on a 1/1024 grid over the tiles and two voxels of background around them,
// plus positions past the sampler's range, which read the background.
std::vector<float>
makeIndexPoints(std::mt19937& rng,
                std::size_t count)
{
    std::uniform_int_distribution<int> grid(-20 * 1024, 36 * 1024);
    std::vector<float> points;
    for (std::size_t i = 0; i < count * 3; ++i) {
        points.push_back(static_cast<float>(grid(rng)) / 1024.f);
    }
    const float far[][3] = { { 3.e9f, 0.f, 0.f }, { 0.f, -2.e9f, 4.f }, { 1.f, 2.f, 1.e10f } };
    for (const auto& p : far) {
        points.insert(points.end(), p, p + 3);
    }

    return points;
}

std::vector<float>
toWorld(const std::vector<float>& indexPoints)
{
    std::vector<float> world(indexPoints.size());
    for (std::size_t i = 0; i < indexPoints.size(); ++i) {
        world[i] = static_cast<float>(kOrigin[i % 3] + kVoxelSize * indexPoints[i]);
    }

    return world;
}

SparseTileSampleParams
baseParams(const SparseTileFieldGpu& gpuField,
           uint32_t mode,
           bool cubic,
           std::size_t count)
{
    SparseTileSampleParams p;
    std::memset(&p, 0, sizeof(p));
    p.mode = mode;
    p.tileCount = (mode == kModeVelocity) ? gpuField.velocityTileCount() : gpuField.tileCount();
    p.stride = 1;
    p.cubic = cubic ? 1u : 0u;
    p.count = static_cast<uint32_t>(count);
    p.originX = gpuField.geometry().originX;
    p.originY = gpuField.geometry().originY;
    p.originZ = gpuField.geometry().originZ;
    p.voxelSize = gpuField.geometry().voxelSize;
    p.velocityVoxelSize = gpuField.geometry().velocityVoxelSize;

    return p;
}

// Dispatches sparse_tiles_sample over `points` and downloads three floats per point.
bool
deviceSample(GpuParityRuntime& runtime,
             const SparseTileSampleParams& params,
             const gpu::GpuBuffer& coords,
             const gpu::GpuBuffer& neighbours,
             const gpu::GpuBuffer& data0,
             const gpu::GpuBuffer& data1,
             const gpu::GpuBuffer& data2,
             std::vector<float> points,
             std::vector<float>& output)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    gpu::GpuBuffer* pointBuffer = runtime.buffer(0, points.size());
    gpu::GpuBuffer* outBuffer = runtime.buffer(1, points.size());
    if (!pointBuffer || !outBuffer) {
        return false;
    }
    if (!transfer(vk, *pointBuffer, points.data(), points.size() * sizeof(float), true)) {
        return false;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    const gpu::GpuStatus dispatched = context->dispatch(gpu::GpuKernelId::sparse_tiles_sample,
                                                        { &coords, &neighbours, &data0, &data1, &data2, pointBuffer, outBuffer },
                                                        params, { params.count, 1u, 1u });
    EXPECT_TRUE(bool(dispatched)) << dispatched.message;
    if (!dispatched) {
        return false;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    if (!submitted) {
        return false;
    }
    output.assign(points.size(), 0.f);

    return transfer(vk, *outBuffer, output.data(), output.size() * sizeof(float), false);
}

void
expectClose(const std::vector<float>& cpu,
            const std::vector<float>& gpu,
            int stride,
            const std::string& what)
{
    ASSERT_EQ(cpu.size(), gpu.size()) << what;
    std::size_t mismatches = 0;
    std::size_t worst = 0;
    double worstRelative = 0.;
    for (std::size_t i = 0; i < cpu.size(); ++i) {
        if (static_cast<int>(i % 3) >= stride) {
            continue;
        }
        const double reference = cpu[i];
        const double error = std::abs(static_cast<double>(gpu[i]) - reference);
        const double relative = error / std::max(std::abs(reference), 1e-30);
        if (!(relative <= 1e-5)) {
            ++mismatches;
        }
        if (!(relative <= worstRelative)) {
            worstRelative = relative;
            worst = i;
        }
    }
    EXPECT_EQ(mismatches, 0u) << what << ": worst relative error " << worstRelative << " at point " << worst / 3
                              << " component " << worst % 3 << ", CPU " << cpu[worst] << " GPU " << gpu[worst];
}

SparseTileInterpolation
interpolation(bool cubic)
{
    return cubic ? SparseTileInterpolation::eMonotoneCubic : SparseTileInterpolation::eTrilinear;
}

std::string
interpolationName(bool cubic)
{
    return cubic ? "monotone cubic" : "trilinear";
}

// Compacts `flags` on the device and compares the indices and the count with the CPU.
void
expectCompaction(GpuParityRuntime& runtime,
                 std::vector<uint32_t> flags,
                 const std::string& what)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    const std::size_t count = flags.size();
    const std::size_t words = std::max<std::size_t>(count, 1);
    gpu::GpuBuffer* flagBuffer = runtime.buffer(0, words);
    gpu::GpuBuffer* indexBuffer = runtime.buffer(1, words);
    gpu::GpuBuffer* countBuffer = runtime.buffer(2, 1);
    ASSERT_TRUE(flagBuffer && indexBuffer && countBuffer) << what;
    if (count > 0) {
        ASSERT_TRUE(transfer(vk, *flagBuffer, flags.data(), count * sizeof(uint32_t), true)) << what;
    }
    uint32_t stale = 0xDEADBEEFu;
    ASSERT_TRUE(transfer(vk, *countBuffer, &stale, sizeof(stale), true)) << what;

    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << what << ": " << created.message;
    const gpu::GpuStatus compacted = sparseTileCompact(*context, *flagBuffer, static_cast<uint32_t>(count), *indexBuffer, *countBuffer);
    ASSERT_TRUE(bool(compacted)) << what << ": " << compacted.message;
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << what << ": " << submitted.message;

    std::vector<uint32_t> expected;
    for (std::size_t i = 0; i < count; ++i) {
        if (flags[i] != 0) {
            expected.push_back(static_cast<uint32_t>(i));
        }
    }
    uint32_t activeCount = 0;
    ASSERT_TRUE(transfer(vk, *countBuffer, &activeCount, sizeof(activeCount), false)) << what;
    ASSERT_EQ(activeCount, expected.size()) << what;
    if (expected.empty()) {
        return;
    }
    std::vector<uint32_t> indices(expected.size(), 0xFFFFFFFFu);
    ASSERT_TRUE(transfer(vk, *indexBuffer, indices.data(), indices.size() * sizeof(uint32_t), false)) << what;
    std::size_t firstDifference = 0;
    while (firstDifference < expected.size() && indices[firstDifference] == expected[firstDifference]) {
        ++firstDifference;
    }
    EXPECT_EQ(firstDifference, expected.size()) << what << ": first wrong index at " << firstDifference;
}

} // namespace

// The module's samplers against SparseTileField's, at random points inside, across and around a
// random field: scalar in index and world space, a vector field and the MAC velocity, trilinear
// and monotone cubic.
TEST(SparseTileFieldGpu, SamplersMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::mt19937 rng(540);
    SparseTileField field(kVoxelSize, kOrigin, kVelocityScale);
    makeField(field, rng);
    ASSERT_GT(field.tileCount(), 0u);
    ASSERT_GT(field.velocityTileCount(), 0u);

    SparseTileFieldGpu gpuField;
    const gpu::GpuStatus uploaded = gpuField.upload(runtime->runtime(), field);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    EXPECT_EQ(gpuField.tileCount(), field.tileCount());
    EXPECT_EQ(gpuField.velocityTileCount(), field.velocityTileCount());

    const std::vector<float> indexPoints = makeIndexPoints(rng, 4000);
    const std::vector<float> worldPoints = toWorld(indexPoints);
    const std::size_t count = indexPoints.size() / 3;

    for (bool cubic : { false, true }) {
        const SparseTileInterpolation interp = interpolation(cubic);
        const std::string name = interpolationName(cubic);
        std::vector<float> cpu(indexPoints.size(), 0.f);
        std::vector<float> gpu;

        SparseTileSampleParams p = baseParams(gpuField, kModeIndex, cubic, count);
        p.backgroundX = field.scalarBackground(0);
        ASSERT_TRUE(deviceSample(*runtime, p, gpuField.coords(), gpuField.neighbours(), gpuField.scalarData(0), gpuField.scalarData(0),
                                 gpuField.scalarData(0), indexPoints, gpu));
        for (std::size_t i = 0; i < count; ++i) {
            const SparseTileVec3d at { indexPoints[i * 3], indexPoints[i * 3 + 1], indexPoints[i * 3 + 2] };
            cpu[i * 3] = field.sampleScalarIndex(0, at, interp);
        }
        expectClose(cpu, gpu, 1, "scalar, index space, " + name);

        p.mode = kModeWorld;
        ASSERT_TRUE(deviceSample(*runtime, p, gpuField.coords(), gpuField.neighbours(), gpuField.scalarData(0), gpuField.scalarData(0),
                                 gpuField.scalarData(0), worldPoints, gpu));
        for (std::size_t i = 0; i < count; ++i) {
            const SparseTileVec3d at { worldPoints[i * 3], worldPoints[i * 3 + 1], worldPoints[i * 3 + 2] };
            cpu[i * 3] = field.sampleScalar(0, at, interp);
        }
        expectClose(cpu, gpu, 1, "scalar, world space, " + name);

        const SparseTileVec3f vectorBackground = field.vectorBackground(0);
        p.stride = 3;
        p.backgroundX = vectorBackground[0];
        p.backgroundY = vectorBackground[1];
        p.backgroundZ = vectorBackground[2];
        ASSERT_TRUE(deviceSample(*runtime, p, gpuField.coords(), gpuField.neighbours(), gpuField.vectorData(0), gpuField.vectorData(0),
                                 gpuField.vectorData(0), worldPoints, gpu));
        for (std::size_t i = 0; i < count; ++i) {
            const SparseTileVec3d at { worldPoints[i * 3], worldPoints[i * 3 + 1], worldPoints[i * 3 + 2] };
            const SparseTileVec3f v = field.sampleVector(0, at, interp);
            std::copy(v.begin(), v.end(), cpu.begin() + static_cast<std::ptrdiff_t>(i * 3));
        }
        expectClose(cpu, gpu, 3, "vector, world space, " + name);

        const SparseTileVec3f velocityBackground = field.velocityBackground();
        SparseTileSampleParams v = baseParams(gpuField, kModeVelocity, cubic, count);
        v.backgroundX = velocityBackground[0];
        v.backgroundY = velocityBackground[1];
        v.backgroundZ = velocityBackground[2];
        ASSERT_TRUE(deviceSample(*runtime, v, gpuField.velocityCoords(), gpuField.velocityNeighbours(), gpuField.velocityData(0),
                                 gpuField.velocityData(1), gpuField.velocityData(2), worldPoints, gpu));
        for (std::size_t i = 0; i < count; ++i) {
            const SparseTileVec3d at { worldPoints[i * 3], worldPoints[i * 3 + 1], worldPoints[i * 3 + 2] };
            const SparseTileVec3f s = field.sampleVelocity(at, interp);
            std::copy(s.begin(), s.end(), cpu.begin() + static_cast<std::ptrdiff_t>(i * 3));
        }
        expectClose(cpu, gpu, 3, "velocity, world space, " + name);
    }
}

// A field without tiles still uploads bindable buffers, and its samplers read the background.
TEST(SparseTileFieldGpu, EmptyFieldSamplesBackground)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    SparseTileField field(kVoxelSize, kOrigin, kVelocityScale);
    field.addScalarField("density", 0.25f);

    SparseTileFieldGpu gpuField;
    const gpu::GpuStatus uploaded = gpuField.upload(runtime->runtime(), field);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    EXPECT_TRUE(gpuField.isUploaded());
    EXPECT_EQ(gpuField.tileCount(), 0u);

    std::mt19937 rng(7);
    const std::vector<float> points = makeIndexPoints(rng, 64);
    const std::size_t count = points.size() / 3;
    for (bool cubic : { false, true }) {
        SparseTileSampleParams p = baseParams(gpuField, kModeIndex, cubic, count);
        p.backgroundX = 0.25f;
        std::vector<float> gpu;
        ASSERT_TRUE(deviceSample(*runtime, p, gpuField.coords(), gpuField.neighbours(), gpuField.scalarData(0), gpuField.scalarData(0),
                                 gpuField.scalarData(0), points, gpu));
        for (std::size_t i = 0; i < count; ++i) {
            EXPECT_EQ(gpu[i * 3], 0.25f) << interpolationName(cubic) << " at point " << i;
        }
    }
}

// The monotone cubic limiter on step data, where unlimited slopes overshoot: the device matches the
// CPU, and both stay within the eight voxels around each point.
TEST(SparseTileFieldGpu, MonotoneCubicMatchesCpuOnStepData)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::mt19937 rng(541);
    SparseTileField field(kVoxelSize, kOrigin, kVelocityScale);
    makeField(field, rng);
    std::bernoulli_distribution high(0.3);
    float* density = field.scalarData(0);
    for (std::size_t i = 0; i < field.tileCount() * kSparseTileVoxels; ++i) {
        density[i] = high(rng) ? 4.f : 0.5f;
    }

    SparseTileFieldGpu gpuField;
    const gpu::GpuStatus uploaded = gpuField.upload(runtime->runtime(), field);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;

    std::uniform_int_distribution<int> grid(-20 * 1024, 36 * 1024);
    std::vector<float> points;
    for (std::size_t i = 0; i < 4000 * 3; ++i) {
        points.push_back(static_cast<float>(grid(rng)) / 1024.f);
    }
    const std::size_t count = points.size() / 3;

    SparseTileSampleParams p = baseParams(gpuField, kModeIndex, true, count);
    p.backgroundX = field.scalarBackground(0);
    std::vector<float> gpu;
    ASSERT_TRUE(deviceSample(*runtime, p, gpuField.coords(), gpuField.neighbours(), gpuField.scalarData(0), gpuField.scalarData(0),
                             gpuField.scalarData(0), points, gpu));
    std::vector<float> cpu(points.size(), 0.f);
    std::size_t outside = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const SparseTileVec3d at { points[i * 3], points[i * 3 + 1], points[i * 3 + 2] };
        cpu[i * 3] = field.sampleScalarIndex(0, at, SparseTileInterpolation::eMonotoneCubic);
        float lo = 1e30f;
        float hi = -1e30f;
        for (int c = 0; c < 8; ++c) {
            const float v = field.scalarValue(0, static_cast<int>(std::floor(at[0])) + (c & 1), static_cast<int>(std::floor(at[1])) + ((c >> 1) & 1),
                                              static_cast<int>(std::floor(at[2])) + (c >> 2));
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        const float tolerance = 1e-4f * std::max(1.f, hi - lo);
        if (!(gpu[i * 3] >= lo - tolerance && gpu[i * 3] <= hi + tolerance && cpu[i * 3] >= lo - tolerance && cpu[i * 3] <= hi + tolerance)) {
            ++outside;
        }
    }
    EXPECT_EQ(outside, 0u);
    expectClose(cpu, gpu, 1, "scalar, index space, monotone cubic, step data");
}

// download() returns exactly what upload() sent, for every field and velocity component.
TEST(SparseTileFieldGpu, DownloadRoundTrips)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::mt19937 rng(11);
    SparseTileField field(kVoxelSize, kOrigin, kVelocityScale);
    makeField(field, rng);

    SparseTileFieldGpu gpuField;
    const gpu::GpuStatus uploaded = gpuField.upload(runtime->runtime(), field);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;

    const std::size_t voxels = field.tileCount() * kSparseTileVoxels;
    const std::size_t velocityVoxels = field.velocityTileCount() * kSparseTileVoxels;
    const std::vector<float> scalar(field.scalarData(0), field.scalarData(0) + voxels);
    const std::vector<float> vectorValues(field.vectorData(0), field.vectorData(0) + voxels * 3);
    std::vector<std::vector<float>> velocity;
    for (int a = 0; a < 3; ++a) {
        velocity.emplace_back(field.velocityData(a), field.velocityData(a) + velocityVoxels);
    }
    std::fill(field.scalarData(0), field.scalarData(0) + voxels, 0.f);
    std::fill(field.vectorData(0), field.vectorData(0) + voxels * 3, 0.f);
    for (int a = 0; a < 3; ++a) {
        std::fill(field.velocityData(a), field.velocityData(a) + velocityVoxels, 0.f);
    }

    const gpu::GpuStatus downloaded = gpuField.download(runtime->runtime(), field);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;
    EXPECT_TRUE(std::equal(scalar.begin(), scalar.end(), field.scalarData(0)));
    EXPECT_TRUE(std::equal(vectorValues.begin(), vectorValues.end(), field.vectorData(0)));
    for (int a = 0; a < 3; ++a) {
        EXPECT_TRUE(std::equal(velocity[a].begin(), velocity[a].end(), field.velocityData(a))) << "velocity axis " << a;
    }
    // The same number of tiles elsewhere is a different topology.
    std::vector<SparseTileCoord> moved = field.topology().coords();
    for (SparseTileCoord& c : moved) {
        c.x += 100;
    }
    field.setActiveTiles(moved);
    ASSERT_EQ(field.tileCount(), gpuField.tileCount());
    ASSERT_EQ(field.velocityTileCount(), gpuField.velocityTileCount());
    EXPECT_FALSE(bool(gpuField.download(runtime->runtime(), field)));
}

// Compaction against the CPU, exactly, for sizes around one block of 512, several blocks, and three
// levels of block sums, at sparse, dense, empty and full activity.
TEST(SparseTileFieldGpu, CompactionMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::mt19937 rng(2024);
    const std::size_t sizes[] = { 0, 1, 2, 255, 256, 511, 512, 513, 1023, 1024, 1031, 5 * 512 + 300, 262144, 262145, 300000 };
    const double densities[] = { 0., 0.03, 0.5, 1. };
    std::uniform_int_distribution<uint32_t> nonZero(1u, 0xFFFFFFFFu);
    for (std::size_t size : sizes) {
        for (double density : densities) {
            std::bernoulli_distribution flagged(density);
            std::vector<uint32_t> flags(size, 0u);
            for (uint32_t& f : flags) {
                if (flagged(rng)) {
                    f = nonZero(rng);
                }
            }
            expectCompaction(*runtime, std::move(flags), "size " + std::to_string(size) + ", density " + std::to_string(density));
        }
    }
}

#else // NATRON_HAVE_GPU

TEST(SparseTileFieldGpu, SamplersMatchCpu)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
