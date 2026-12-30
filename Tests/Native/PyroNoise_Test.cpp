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
#include <cstring>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include "Native/NativeGpuParity.h"

#include "Engine/Geo/Pyro/PyroNoise.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

namespace {

constexpr float kVoxel = 0.1f;

PyroNoiseSettings
settingsFor(float scale)
{
    PyroNoiseSettings s;
    s.octaves = 2;
    s.roughness = 0.5f;
    s.lacunarity = 2.f;
    s.pulseLength = 1.5f;
    s.seed = 7;
    s.scale = scale;
    s.blockSize = 0.4f;
    s.voxelSize = kVoxel;

    return s;
}

} // namespace

namespace {

struct CurlStats {
    double rms = 0.;
    double worstDivergence = 0.;
};

CurlStats
curlStats(const PyroNoiseSettings& s)
{
    // The curl differences the potential over kPyroNoiseCurlStep, so differencing the curl over the
    // same step commutes with it and leaves only rounding.
    const float h = kPyroNoiseCurlStep * s.scale;
    CurlStats stats;
    int count = 0;
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) {
            for (int k = 0; k < 6; ++k) {
                const float x = 0.37f + 0.61f * (float)i;
                const float y = -1.21f + 0.53f * (float)j;
                const float z = 0.83f + 0.47f * (float)k;
                const float t = 0.9f;
                const PyroNoiseVec3 xp = pyroNoiseCurl(s, x + h, y, z, t);
                const PyroNoiseVec3 xm = pyroNoiseCurl(s, x - h, y, z, t);
                const PyroNoiseVec3 yp = pyroNoiseCurl(s, x, y + h, z, t);
                const PyroNoiseVec3 ym = pyroNoiseCurl(s, x, y - h, z, t);
                const PyroNoiseVec3 zp = pyroNoiseCurl(s, x, y, z + h, t);
                const PyroNoiseVec3 zm = pyroNoiseCurl(s, x, y, z - h, t);
                const double div = ((double)(xp.x - xm.x) + (double)(yp.y - ym.y) + (double)(zp.z - zm.z)) / (2. * h);
                stats.worstDivergence = std::max(stats.worstDivergence, std::abs(div));
                const PyroNoiseVec3 c = pyroNoiseCurl(s, x, y, z, t);
                stats.rms += (double)c.x * c.x + (double)c.y * c.y + (double)c.z * c.z;
                ++count;
            }
        }
    }
    stats.rms = std::sqrt(stats.rms / (double)count);

    return stats;
}

} // namespace

TEST(PyroNoise, CurlIsDivergenceFree)
{
    const CurlStats stats = curlStats(settingsFor(1.f));
    EXPECT_GT(stats.rms, 0.1);
    EXPECT_LT(stats.worstDivergence, 0.05 * stats.rms);
}

TEST(PyroNoise, AnAttenuatedCurlStaysDivergenceFreeAndQuieter)
{
    PyroNoiseSettings s = settingsFor(1.f);
    const CurlStats plain = curlStats(s);
    s.attenuation = 2.f;
    const CurlStats attenuated = curlStats(s);
    EXPECT_GT(attenuated.rms, 0.);
    EXPECT_LT(attenuated.rms, plain.rms);
    EXPECT_LT(attenuated.worstDivergence, 0.05 * attenuated.rms);
}

TEST(PyroNoise, AttenuationOneIsTheIdentity)
{
    PyroNoiseSettings s = settingsFor(1.f);
    s.attenuation = 1.f;
    const float q[3] = { 0.7f, 1.3f, -0.4f };
    const float time = 0.5f;
    // At scale 1 the potential's components are pyroNoiseVector() at the same noise-space points,
    // so the plain central differences rebuild the unattenuated curl bit for bit.
    float d[3][3];
    for (int axis = 0; axis < 3; ++axis) {
        float hi[3] = { q[0], q[1], q[2] };
        float lo[3] = { q[0], q[1], q[2] };
        hi[axis] = hi[axis] + kPyroNoiseCurlStep;
        lo[axis] = lo[axis] - kPyroNoiseCurlStep;
        const PyroNoiseVec3 up = pyroNoiseVector(s, hi[0], hi[1], hi[2], time);
        const PyroNoiseVec3 down = pyroNoiseVector(s, lo[0], lo[1], lo[2], time);
        d[0][axis] = (up.x - down.x) / (2.f * kPyroNoiseCurlStep);
        d[1][axis] = (up.y - down.y) / (2.f * kPyroNoiseCurlStep);
        d[2][axis] = (up.z - down.z) / (2.f * kPyroNoiseCurlStep);
    }
    const PyroNoiseVec3 a = pyroNoiseCurl(s, q[0], q[1], q[2], time);
    EXPECT_EQ(d[2][1] - d[1][2], a.x);
    EXPECT_EQ(d[0][2] - d[2][0], a.y);
    EXPECT_EQ(d[1][0] - d[0][1], a.z);
    s.attenuation = 0.5f;
    const PyroNoiseVec3 c = pyroNoiseCurl(s, 0.7f, 1.3f, -0.4f, 0.5f);
    EXPECT_TRUE((a.x != c.x) || (a.y != c.y) || (a.z != c.z));
}

TEST(PyroNoise, CurlIsInNoiseUnitsSoTheScaleOnlyMovesThePoint)
{
    // The curl at a world point is the curl at the matching noise-space point.
    const PyroNoiseVec3 a = pyroNoiseCurl(settingsFor(1.f), 0.7f, 1.3f, -0.4f, 0.5f);
    const PyroNoiseVec3 b = pyroNoiseCurl(settingsFor(2.f), 1.4f, 2.6f, -0.8f, 0.5f);
    EXPECT_NEAR(a.x, b.x, 1e-4);
    EXPECT_NEAR(a.y, b.y, 1e-4);
    EXPECT_NEAR(a.z, b.z, 1e-4);
}

TEST(PyroNoise, ValuesDependOnlyOnWorldPositionSeedAndTime)
{
    const PyroNoiseSettings s = settingsFor(0.8f);
    const int n = 32;
    const int tile = 8;
    auto position = [](int i) { return (float)i * kVoxel; };

    // One layout walks the points in order; the other splits them into tiles visited in reverse.
    std::vector<float> whole((std::size_t)n * 12);
    for (int i = 0; i < n; ++i) {
        const PyroNoiseVec3 v = pyroNoiseVector(s, position(i), 0.3f, -0.2f, 2.f);
        const PyroNoiseVec3 c = pyroNoiseCurl(s, position(i), 0.3f, -0.2f, 2.f);
        const PyroNoiseVec3 b = pyroNoiseBlock(s, position(i), 0.3f, -0.2f, 2.f);
        const float values[12] = { v.x, v.y, v.z, c.x, c.y, c.z, b.x, b.y, b.z, pyroNoiseScalar(s, position(i), 0.3f, -0.2f, 2.f), 0.f, 0.f };
        std::copy(values, values + 12, whole.begin() + (std::ptrdiff_t)i * 12);
    }
    for (int t = n / tile - 1; t >= 0; --t) {
        for (int local = 0; local < tile; ++local) {
            const int i = t * tile + local;
            const PyroNoiseVec3 v = pyroNoiseVector(s, position(i), 0.3f, -0.2f, 2.f);
            const PyroNoiseVec3 c = pyroNoiseCurl(s, position(i), 0.3f, -0.2f, 2.f);
            const PyroNoiseVec3 b = pyroNoiseBlock(s, position(i), 0.3f, -0.2f, 2.f);
            const float values[10] = { v.x, v.y, v.z, c.x, c.y, c.z, b.x, b.y, b.z, pyroNoiseScalar(s, position(i), 0.3f, -0.2f, 2.f) };
            for (int c2 = 0; c2 < 10; ++c2) {
                EXPECT_EQ(whole[(std::size_t)i * 12 + (std::size_t)c2], values[c2]) << "point " << i << " component " << c2;
            }
        }
    }

    PyroNoiseSettings other = s;
    other.seed = 8;
    EXPECT_NE(pyroNoiseScalar(s, 0.3f, 0.3f, 0.3f, 1.f), pyroNoiseScalar(other, 0.3f, 0.3f, 0.3f, 1.f));
    EXPECT_NE(pyroNoiseScalar(s, 0.3f, 0.3f, 0.3f, 1.f), pyroNoiseScalar(s, 0.3f, 0.3f, 0.3f, 1.4f));
}

TEST(PyroNoise, ScalarStaysInRange)
{
    const PyroNoiseSettings s = settingsFor(0.5f);
    for (int i = 0; i < 200; ++i) {
        const float v = pyroNoiseScalar(s, 0.13f * (float)i, 0.07f * (float)i, -0.11f * (float)i, 0.2f);
        EXPECT_GE(v, -1.f);
        EXPECT_LE(v, 1.f);
    }
}

TEST(PyroNoise, BlockModeIsConstantInsideABlockAndDiffersAcrossBlocks)
{
    PyroNoiseSettings s = settingsFor(1.f);
    s.blockSize = 0.5f;
    const PyroNoiseVec3 a = pyroNoiseBlock(s, 0.55f, 1.05f, -0.45f, 0.2f);
    const PyroNoiseVec3 inside = pyroNoiseBlock(s, 0.95f, 1.45f, -0.05f, 0.2f);
    EXPECT_EQ(a.x, inside.x);
    EXPECT_EQ(a.y, inside.y);
    EXPECT_EQ(a.z, inside.z);

    const PyroNoiseVec3 nextX = pyroNoiseBlock(s, 1.05f, 1.05f, -0.45f, 0.2f);
    const PyroNoiseVec3 nextY = pyroNoiseBlock(s, 0.55f, 1.55f, -0.45f, 0.2f);
    const PyroNoiseVec3 nextZ = pyroNoiseBlock(s, 0.55f, 1.05f, 0.05f, 0.2f);
    const PyroNoiseVec3 nextT = pyroNoiseBlock(s, 0.55f, 1.05f, -0.45f, 1.9f);
    for (const PyroNoiseVec3& other : { nextX, nextY, nextZ, nextT }) {
        EXPECT_TRUE(a.x != other.x || a.y != other.y || a.z != other.z);
    }

    int distinct = 0;
    for (int i = 0; i < 50; ++i) {
        const PyroNoiseVec3 v = pyroNoiseBlock(s, 0.5f * (float)i + 0.25f, 0.25f, 0.25f, 0.f);
        EXPECT_GE(v.x, -1.f);
        EXPECT_LE(v.x, 1.f);
        distinct += v.x != a.x;
    }
    EXPECT_GT(distinct, 45);
}

TEST(PyroNoise, BlockSizeBelowTheVoxelIsClamped)
{
    PyroNoiseSettings s = settingsFor(1.f);
    s.blockSize = kVoxel * 0.25f;
    EXPECT_TRUE(pyroNoiseBlockSizeClamped(s));
    EXPECT_EQ(kVoxel, pyroNoiseBlockSize(s));

    PyroNoiseSettings voxelBlock = s;
    voxelBlock.blockSize = kVoxel;
    EXPECT_FALSE(pyroNoiseBlockSizeClamped(voxelBlock));
    const PyroNoiseVec3 a = pyroNoiseBlock(s, 0.55f * kVoxel, 0.5f * kVoxel, 0.5f * kVoxel, 0.f);
    const PyroNoiseVec3 b = pyroNoiseBlock(voxelBlock, 0.55f * kVoxel, 0.5f * kVoxel, 0.5f * kVoxel, 0.f);
    EXPECT_EQ(a.x, b.x);
    EXPECT_EQ(a.y, b.y);
    EXPECT_EQ(a.z, b.z);

    PyroNoiseSettings large = s;
    large.blockSize = 3.f;
    EXPECT_FALSE(pyroNoiseBlockSizeClamped(large));
    EXPECT_EQ(3.f, pyroNoiseBlockSize(large));
}

#ifdef NATRON_HAVE_GPU

namespace {

// pyro_noise_test.slang's PyroNoiseSampleParams.
struct PyroNoiseSampleParams {
    PyroNoiseSettings noise;
    std::uint32_t count;
    std::uint32_t kind;
};
static_assert(sizeof(PyroNoiseSampleParams) == 48, "must match pyro_noise_test.slang");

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

bool
deviceRun(GpuParityRuntime& runtime,
          gpu::GpuBuffer& points,
          const PyroNoiseSettings& settings,
          std::uint32_t kind,
          std::uint32_t count,
          std::vector<float>& output)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    gpu::GpuBuffer* dst = runtime.buffer(1, (std::size_t)count * 3);
    if (!dst) {
        return false;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    PyroNoiseSampleParams push;
    std::memset(&push, 0, sizeof(push));
    push.noise = settings;
    push.count = count;
    push.kind = kind;
    const gpu::GpuStatus dispatched = context->dispatch(gpu::GpuKernelId::pyro_noise_sample, { &points, dst }, push, { count, 1u, 1u });
    EXPECT_TRUE(bool(dispatched)) << dispatched.message;
    if (!dispatched) {
        return false;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    if (!submitted) {
        return false;
    }
    output.assign((std::size_t)count * 3, 0.f);

    return transfer(vk, *dst, output.data(), output.size() * sizeof(float), false);
}

} // namespace

TEST(PyroNoise, GpuMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    gpu::GpuRuntime& vk = runtime->runtime();

    const std::uint32_t count = 2048;
    std::vector<float> points((std::size_t)count * 4);
    std::uint32_t state = 12345u;
    auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return (float)(state >> 8) / 16777216.f;
    };
    for (std::uint32_t i = 0; i < count; ++i) {
        points[i * 4 + 0] = next() * 12.f - 6.f;
        points[i * 4 + 1] = next() * 12.f - 6.f;
        points[i * 4 + 2] = next() * 12.f - 6.f;
        points[i * 4 + 3] = next() * 4.f;
    }
    gpu::GpuBuffer* pointBuffer = runtime->buffer(0, points.size());
    ASSERT_TRUE(pointBuffer != nullptr);
    ASSERT_TRUE(transfer(vk, *pointBuffer, points.data(), points.size() * sizeof(float), true));

    PyroNoiseSettings s = settingsFor(0.9f);
    s.octaves = 3;
    s.lacunarity = 2.1f;
    s.blockSize = 0.37f;
    // The fifth run is the curl again, of an attenuated potential.
    for (std::uint32_t run = 0; run < 5; ++run) {
        const std::uint32_t kind = (run == 4) ? 2u : run;
        s.attenuation = (run == 4) ? 2.5f : 1.f;
        std::vector<float> got;
        ASSERT_TRUE(deviceRun(*runtime, *pointBuffer, s, kind, count, got)) << "kind " << run;
        double worst = 0.;
        for (std::uint32_t i = 0; i < count; ++i) {
            const float x = points[i * 4 + 0];
            const float y = points[i * 4 + 1];
            const float z = points[i * 4 + 2];
            const float t = points[i * 4 + 3];
            PyroNoiseVec3 v;
            if (kind == 0) {
                v.x = pyroNoiseScalar(s, x, y, z, t);
            } else if (kind == 1) {
                v = pyroNoiseVector(s, x, y, z, t);
            } else if (kind == 2) {
                v = pyroNoiseCurl(s, x, y, z, t);
            } else {
                v = pyroNoiseBlock(s, x, y, z, t);
            }
            const float expected[3] = { v.x, v.y, v.z };
            for (int c = 0; c < 3; ++c) {
                const double a = expected[c];
                const double b = got[(std::size_t)i * 3 + (std::size_t)c];
                const double scale = std::max({ std::abs(a), std::abs(b), 1e-3 });
                worst = std::max(worst, std::abs(a - b) / scale);
            }
        }
        // The attenuated potential goes through the device pow(), which lavapipe evaluates as an
        // approximate exp2(log2) a few ulp off; the curl's central difference over 2 *
        // kPyroNoiseCurlStep amplifies that by 50, to about 1e-3 relative at the 1e-3 floor.
        EXPECT_LT(worst, (run == 4) ? 5e-3 : 1e-4) << "kind " << run;
    }
}

#else // NATRON_HAVE_GPU

TEST(PyroNoise, GpuMatchesCpu)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
