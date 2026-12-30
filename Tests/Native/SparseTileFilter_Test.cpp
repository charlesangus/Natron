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
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/Geo/Sparse/SparseTileFilter.h"

#ifdef NATRON_HAVE_GPU
#include "Native/NativeGpuParity.h"

#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

namespace {

// The lattice of the seam tests: tiles x in [-2, 1], y in [-1, 0], z in [0, 1], less one, so
// taps cross tile seams, negative coordinates, a hole and tiles two hops away.
constexpr int kLoX = -2;
constexpr int kLoY = -1;
constexpr int kLoZ = 0;
constexpr int kNx = 4 * kSparseTileDim;
constexpr int kNy = 2 * kSparseTileDim;
constexpr int kNz = 2 * kSparseTileDim;
const SparseTileCoord kHole = { 0, -1, 1 };

std::vector<SparseTileCoord>
seamTiles()
{
    std::vector<SparseTileCoord> coords;
    for (int x = kLoX; x < kLoX + 4; ++x) {
        for (int y = kLoY; y < kLoY + 2; ++y) {
            for (int z = kLoZ; z < kLoZ + 2; ++z) {
                const SparseTileCoord c = { x, y, z };
                if (!(c == kHole)) {
                    coords.push_back(c);
                }
            }
        }
    }

    return coords;
}

float
wave(int i,
     int j,
     int k)
{
    return 0.5f + 0.4f * (float)std::sin(0.7 * i + 1.3 * j - 0.4 * k) * (float)std::cos(0.3 * i - 0.9 * k);
}

int
denseIndex(int i,
           int j,
           int k)
{
    return ((i - kLoX * kSparseTileDim) * kNy + (j - kLoY * kSparseTileDim)) * kNz + (k - kLoZ * kSparseTileDim);
}

bool
denseActive(int i,
            int j,
            int k)
{
    const SparseTileCoord c = { i >> kSparseTileLog2, j >> kSparseTileLog2, k >> kSparseTileLog2 };

    return !(c == kHole);
}

// The blur in double on a dense array over the seam lattice: inactive voxels and voxels outside
// it read the background, and only active voxels are written.
std::vector<double>
denseBlur(std::vector<double> v,
          double background,
          const SparseTileBlurSettings& s)
{
    const int lo[3] = { kLoX * kSparseTileDim, kLoY * kSparseTileDim, kLoZ * kSparseTileDim };
    const int n[3] = { kNx, kNy, kNz };
    for (int it = 0; it < s.iterations; ++it) {
        for (int axis = 0; axis < 3; ++axis) {
            const std::vector<float> w = sparseTileFilterWeights(s.kernel, s.radius[static_cast<std::size_t>(axis)]);
            const int taps = (static_cast<int>(w.size()) - 1) / 2;
            std::vector<double> out(v.size(), background);
            for (int i = lo[0]; i < lo[0] + n[0]; ++i) {
                for (int j = lo[1]; j < lo[1] + n[1]; ++j) {
                    for (int k = lo[2]; k < lo[2] + n[2]; ++k) {
                        if (!denseActive(i, j, k)) {
                            continue;
                        }
                        double sum = 0.;
                        for (int d = -taps; d <= taps; ++d) {
                            int q[3] = { i, j, k };
                            q[axis] += d;
                            double x = background;
                            if ((q[axis] >= lo[axis]) && (q[axis] < lo[axis] + n[axis]) && denseActive(q[0], q[1], q[2])) {
                                x = v[static_cast<std::size_t>(denseIndex(q[0], q[1], q[2]))];
                            }
                            sum += (double)w[static_cast<std::size_t>(d + taps)] * x;
                        }
                        out[static_cast<std::size_t>(denseIndex(i, j, k))] = sum;
                    }
                }
            }
            v = out;
        }
    }

    return v;
}

SparseTileField
seamField(float background)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int f = field.addScalarField("density", background);
    field.setActiveTiles(seamTiles());
    for (int i = kLoX * kSparseTileDim; i < kLoX * kSparseTileDim + kNx; ++i) {
        for (int j = kLoY * kSparseTileDim; j < kLoY * kSparseTileDim + kNy; ++j) {
            for (int k = kLoZ * kSparseTileDim; k < kLoZ * kSparseTileDim + kNz; ++k) {
                (void)field.setScalarValue(f, i, j, k, wave(i, j, k));
            }
        }
    }

    return field;
}

std::vector<double>
denseOf(const SparseTileField& field,
        int f)
{
    std::vector<double> v(static_cast<std::size_t>(kNx * kNy * kNz));
    for (int i = kLoX * kSparseTileDim; i < kLoX * kSparseTileDim + kNx; ++i) {
        for (int j = kLoY * kSparseTileDim; j < kLoY * kSparseTileDim + kNy; ++j) {
            for (int k = kLoZ * kSparseTileDim; k < kLoZ * kSparseTileDim + kNz; ++k) {
                v[static_cast<std::size_t>(denseIndex(i, j, k))] = field.scalarValue(f, i, j, k);
            }
        }
    }

    return v;
}

double
worstAbsolute(const std::vector<double>& x,
              const std::vector<double>& y)
{
    double worst = 0.;
    for (std::size_t at = 0; at < x.size(); ++at) {
        worst = std::max(worst, std::abs(x[at] - y[at]));
    }

    return worst;
}

// A 3x3x3 block of tiles with a single 1 at its centre voxel (12, 12, 12).
SparseTileField
deltaField()
{
    SparseTileField field(1., { 0., 0., 0. });
    const int f = field.addScalarField("density", 0.f);
    std::vector<SparseTileCoord> coords;
    for (int x = 0; x < 3; ++x) {
        for (int y = 0; y < 3; ++y) {
            for (int z = 0; z < 3; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }
    field.setActiveTiles(coords);
    (void)field.setScalarValue(f, 12, 12, 12, 1.f);

    return field;
}

#ifdef NATRON_HAVE_GPU
double
worstRelative(const float* x,
              const float* y,
              std::size_t count)
{
    double worst = 0.;
    for (std::size_t at = 0; at < count; ++at) {
        const double scale = std::max({ std::abs((double)x[at]), std::abs((double)y[at]), 1e-3 });
        worst = std::max(worst, std::abs((double)x[at] - (double)y[at]) / scale);
    }

    return worst;
}
#endif

} // anonymous namespace

TEST(SparseTileFilter, WeightsMatchTheKernels)
{
    const std::vector<float> box1 = sparseTileFilterWeights(SparseTileFilterKernel::eBox, 1.);
    ASSERT_EQ(box1.size(), 3u);
    for (float w : box1) {
        EXPECT_NEAR(w, 1. / 3., 1e-7);
    }

    const std::vector<float> box15 = sparseTileFilterWeights(SparseTileFilterKernel::eBox, 1.5);
    ASSERT_EQ(box15.size(), 5u);
    const double expected[5] = { 0.125, 0.25, 0.25, 0.25, 0.125 };
    for (std::size_t i = 0; i < 5; ++i) {
        EXPECT_NEAR(box15[i], expected[i], 1e-7);
    }

    const std::vector<float> gauss = sparseTileFilterWeights(SparseTileFilterKernel::eGaussian, 3.);
    ASSERT_EQ(gauss.size(), 7u);
    double total = 0.;
    for (std::size_t i = 0; i < gauss.size(); ++i) {
        total += gauss[i];
        EXPECT_FLOAT_EQ(gauss[i], gauss[gauss.size() - 1 - i]);
    }
    EXPECT_NEAR(total, 1., 1e-6);
    EXPECT_NEAR(gauss[4] / gauss[3], std::exp(-0.5), 1e-6);

    EXPECT_EQ(sparseTileFilterWeights(SparseTileFilterKernel::eGaussian, 0.), std::vector<float> { 1.f });
}

TEST(SparseTileFilter, DeltaBlursToTheKernelWeights)
{
    for (SparseTileFilterKernel kernel : { SparseTileFilterKernel::eBox, SparseTileFilterKernel::eGaussian }) {
        SparseTileField field = deltaField();
        SparseTileBlurSettings s;
        s.kernel = kernel;
        s.radius = { 2., 1.5, 3. };
        sparseTileBlurScalar(field, 0, s);
        const std::vector<float> wx = sparseTileFilterWeights(kernel, 2.);
        const std::vector<float> wy = sparseTileFilterWeights(kernel, 1.5);
        const std::vector<float> wz = sparseTileFilterWeights(kernel, 3.);
        double total = 0.;
        for (int a = -4; a <= 4; ++a) {
            for (int b = -4; b <= 4; ++b) {
                for (int c = -4; c <= 4; ++c) {
                    const bool inside = (std::abs(a) <= 2) && (std::abs(b) <= 2) && (std::abs(c) <= 3);
                    const double expected = inside ? (double)wx[static_cast<std::size_t>(a + 2)] * wy[static_cast<std::size_t>(b + 2)] * wz[static_cast<std::size_t>(c + 3)] : 0.;
                    const float got = field.scalarValue(0, 12 + a, 12 + b, 12 + c);
                    EXPECT_NEAR(got, expected, 1e-7) << a << " " << b << " " << c;
                    total += got;
                }
            }
        }
        EXPECT_NEAR(total, 1., 1e-5);
    }
}

TEST(SparseTileFilter, BlurAcrossTileSeamsMatchesADenseReference)
{
    const float background = 0.25f;
    SparseTileBlurSettings s;
    s.kernel = SparseTileFilterKernel::eBox;
    s.radius = { 10.5, 2., 0. };
    s.iterations = 2;
    SparseTileField field = seamField(background);
    const std::vector<double> expected = denseBlur(denseOf(field, 0), background, s);
    sparseTileBlurScalar(field, 0, s);
    EXPECT_LT(worstAbsolute(denseOf(field, 0), expected), 1e-5);

    s.kernel = SparseTileFilterKernel::eGaussian;
    s.radius = { 3., 2.5, 9. };
    s.iterations = 1;
    SparseTileField gaussian = seamField(background);
    const std::vector<double> gaussianExpected = denseBlur(denseOf(gaussian, 0), background, s);
    sparseTileBlurScalar(gaussian, 0, s);
    EXPECT_LT(worstAbsolute(denseOf(gaussian, 0), gaussianExpected), 1e-5);
    EXPECT_EQ(gaussian.scalarValue(0, kHole.x * kSparseTileDim, kHole.y * kSparseTileDim, kHole.z * kSparseTileDim), background);
}

TEST(SparseTileFilter, VectorFieldsBlurPerComponent)
{
    SparseTileField field = seamField(0.25f);
    const int v = field.addVectorField("vel", { 0.25f, -1.f, 2.f });
    const int a = field.addScalarField("a", -1.f);
    const int b = field.addScalarField("b", 2.f);
    for (int i = kLoX * kSparseTileDim; i < kLoX * kSparseTileDim + kNx; ++i) {
        for (int j = kLoY * kSparseTileDim; j < kLoY * kSparseTileDim + kNy; ++j) {
            for (int k = kLoZ * kSparseTileDim; k < kLoZ * kSparseTileDim + kNz; ++k) {
                const float x = field.scalarValue(0, i, j, k);
                const float y = wave(j, k, i);
                const float z = wave(k, i, j) * 3.f;
                (void)field.setVectorValue(v, i, j, k, { x, y, z });
                (void)field.setScalarValue(a, i, j, k, y);
                (void)field.setScalarValue(b, i, j, k, z);
            }
        }
    }
    SparseTileSharpenSettings s;
    s.blur.radius = { 2., 3., 1. };
    s.amount = 0.7;
    SparseTileBlurSettings blur = s.blur;
    blur.iterations = 2;

    SparseTileField blurred = field;
    sparseTileBlurVector(blurred, v, blur);
    sparseTileBlurScalar(blurred, 0, blur);
    sparseTileBlurScalar(blurred, a, blur);
    sparseTileBlurScalar(blurred, b, blur);
    const std::size_t voxels = blurred.tileCount() * kSparseTileVoxels;
    for (std::size_t at = 0; at < voxels; ++at) {
        ASSERT_EQ(blurred.vectorData(v)[at * 3], blurred.scalarData(0)[at]);
        ASSERT_EQ(blurred.vectorData(v)[at * 3 + 1], blurred.scalarData(a)[at]);
        ASSERT_EQ(blurred.vectorData(v)[at * 3 + 2], blurred.scalarData(b)[at]);
    }

    SparseTileField sharpened = field;
    sparseTileSharpenVector(sharpened, v, s);
    sparseTileSharpenScalar(sharpened, a, s);
    for (std::size_t at = 0; at < voxels; ++at) {
        ASSERT_EQ(sharpened.vectorData(v)[at * 3 + 1], sharpened.scalarData(a)[at]);
    }
}

TEST(SparseTileFilter, SharpenLeavesAConstantUnchanged)
{
    SparseTileField field(1., { 0., 0., 0. });
    const int f = field.addScalarField("density", 0.7f);
    field.setActiveTiles(seamTiles());
    float* data = field.scalarData(f);
    std::fill(data, data + field.tileCount() * kSparseTileVoxels, 0.7f);
    SparseTileSharpenSettings s;
    s.blur.kernel = SparseTileFilterKernel::eGaussian;
    s.blur.radius = { 4., 4., 4. };
    s.blur.iterations = 3;
    s.amount = 2.;
    sparseTileSharpenScalar(field, f, s);
    for (std::size_t at = 0; at < field.tileCount() * kSparseTileVoxels; ++at) {
        ASSERT_NEAR(data[at], 0.7f, 1e-5);
    }
}

TEST(SparseTileFilter, SharpenRaisesContrastOnlyAboveTheThreshold)
{
    const auto step = []() {
        SparseTileField field = deltaField();
        for (int i = 0; i < 24; ++i) {
            for (int j = 0; j < 24; ++j) {
                for (int k = 0; k < 24; ++k) {
                    (void)field.setScalarValue(0, i, j, k, (i < 12) ? 0.f : 1.f);
                }
            }
        }

        return field;
    };
    SparseTileSharpenSettings s;
    s.blur.kernel = SparseTileFilterKernel::eBox;
    s.blur.radius = { 1., 0., 0. };
    s.amount = 1.;

    SparseTileField sharp = step();
    sparseTileSharpenScalar(sharp, 0, s);
    EXPECT_NEAR(sharp.scalarValue(0, 11, 5, 5), -1. / 3., 1e-6);
    EXPECT_NEAR(sharp.scalarValue(0, 12, 5, 5), 4. / 3., 1e-6);
    EXPECT_EQ(sharp.scalarValue(0, 5, 5, 5), 0.f);

    s.threshold = 0.5;
    SparseTileField gated = step();
    sparseTileSharpenScalar(gated, 0, s);
    EXPECT_EQ(gated.scalarValue(0, 11, 5, 5), 0.f);
    EXPECT_EQ(gated.scalarValue(0, 12, 5, 5), 1.f);
}

TEST(SparseTileFilter, NoOpSettingsAndEmptyFieldsChangeNothing)
{
    SparseTileField field = seamField(0.25f);
    const std::vector<double> before = denseOf(field, 0);
    SparseTileBlurSettings zero;
    zero.radius = { 0., 0., 0. };
    sparseTileBlurScalar(field, 0, zero);
    SparseTileBlurSettings none;
    none.iterations = 0;
    sparseTileBlurScalar(field, 0, none);
    EXPECT_EQ(worstAbsolute(denseOf(field, 0), before), 0.);

    SparseTileField empty(1., { 0., 0., 0. });
    (void)empty.addScalarField("density", 0.f);
    sparseTileBlurScalar(empty, 0, SparseTileBlurSettings());
    sparseTileSharpenScalar(empty, 0, SparseTileSharpenSettings());
    EXPECT_EQ(empty.tileCount(), 0u);
}

TEST(SparseTileFilter, BadSettingsAreRefused)
{
    SparseTileField field = deltaField();
    SparseTileBlurSettings negative;
    negative.radius = { 1., -1., 1. };
    EXPECT_THROW(sparseTileBlurScalar(field, 0, negative), std::invalid_argument);
    SparseTileBlurSettings huge;
    huge.radius = { 1., 1., kSparseTileFilterMaxRadius * 2. };
    EXPECT_THROW(sparseTileBlurScalar(field, 0, huge), std::invalid_argument);
    SparseTileBlurSettings iterations;
    iterations.iterations = -1;
    EXPECT_THROW(sparseTileBlurScalar(field, 0, iterations), std::invalid_argument);
    SparseTileSharpenSettings threshold;
    threshold.threshold = -0.1;
    EXPECT_THROW(sparseTileSharpenScalar(field, 0, threshold), std::invalid_argument);
    SparseTileSharpenSettings amount;
    amount.amount = std::nan("");
    EXPECT_THROW(sparseTileSharpenScalar(field, 0, amount), std::invalid_argument);
    const float background = 0.f;
    EXPECT_THROW(sparseTileBlur(field, false, field.scalarData(0), 2, &background, SparseTileBlurSettings()), std::invalid_argument);
}

TEST(SparseTileFilter, ReachCoversEveryIteration)
{
    SparseTileBlurSettings s;
    s.radius = { 2.5, 0., 1. };
    s.iterations = 3;
    const std::array<int, 3> reach = sparseTileFilterReach(s);
    EXPECT_EQ(reach[0], 9);
    EXPECT_EQ(reach[1], 0);
    EXPECT_EQ(reach[2], 3);
}

TEST(SparseTileFilter, CpuBlurStopsWhenAborted)
{
    const float background = 0.25f;
    SparseTileBlurSettings s;
    s.kernel = SparseTileFilterKernel::eGaussian;
    s.radius = { 3., 2.5, 2. };
    s.iterations = 2;

    SparseTileField reference = seamField(background);
    ASSERT_TRUE(sparseTileBlur(reference, false, reference.scalarData(0), 1, &background, s));

    int calls = 0;
    SparseTileField polled = seamField(background);
    ASSERT_TRUE(sparseTileBlur(polled, false, polled.scalarData(0), 1, &background, s, [&] {
        ++calls;

        return false;
    }));
    EXPECT_GT(calls, 1);
    EXPECT_EQ(worstAbsolute(denseOf(polled, 0), denseOf(reference, 0)), 0.);

    SparseTileField upFront = seamField(background);
    EXPECT_FALSE(sparseTileBlur(upFront, false, upFront.scalarData(0), 1, &background, s, [] { return true; }));

    int later = 0;
    SparseTileField midway = seamField(background);
    EXPECT_FALSE(sparseTileBlur(midway, false, midway.scalarData(0), 1, &background, s, [&] { return ++later > 1; }));

    SparseTileSharpenSettings sharpen;
    sharpen.blur = s;
    SparseTileField sharpened = seamField(background);
    EXPECT_FALSE(sparseTileSharpen(sharpened, false, sharpened.scalarData(0), 1, &background, sharpen, [] { return true; }));
    int sharpenLater = 0;
    SparseTileField sharpenedMidway = seamField(background);
    EXPECT_FALSE(sparseTileSharpen(sharpenedMidway, false, sharpenedMidway.scalarData(0), 1, &background, sharpen, [&] { return ++sharpenLater > 1; }));
}

TEST(SparseTileFilter, GpuMatchesCpu)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const auto make = []() {
        SparseTileField field = seamField(0.25f);
        const int v = field.addVectorField("vel", { 0.25f, -1.f, 2.f });
        for (int i = kLoX * kSparseTileDim; i < kLoX * kSparseTileDim + kNx; ++i) {
            for (int j = kLoY * kSparseTileDim; j < kLoY * kSparseTileDim + kNy; ++j) {
                for (int k = kLoZ * kSparseTileDim; k < kLoZ * kSparseTileDim + kNz; ++k) {
                    (void)field.setVectorValue(v, i, j, k, { wave(i, j, k), wave(j, k, i), wave(k, i, j) });
                }
            }
        }
        for (int axis = 0; axis < 3; ++axis) {
            float* data = field.velocityData(axis);
            for (std::size_t at = 0; at < field.velocityTileCount() * kSparseTileVoxels; ++at) {
                data[at] = std::sin(0.01f * (float)at + (float)axis);
            }
        }

        return field;
    };
    SparseTileBlurSettings blur;
    blur.kernel = SparseTileFilterKernel::eBox;
    blur.radius = { 10.5, 2., 1. };
    blur.iterations = 2;
    SparseTileSharpenSettings sharpen;
    sharpen.blur.radius = { 3., 2.5, 9. };
    sharpen.amount = 0.8;
    sharpen.threshold = 0.01;

    SparseTileField cpu = make();
    SparseTileField gpu = make();
    sparseTileBlurScalar(cpu, 0, blur);
    sparseTileSharpenVector(cpu, 0, sharpen);
    sparseTileBlurVelocity(cpu, 1, blur);
    sparseTileSharpenVelocity(cpu, 2, sharpen);

    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    const float scalarBackground = gpu.scalarBackground(0);
    const SparseTileVec3f vectorBackground = gpu.vectorBackground(0);
    const SparseTileVec3f velocityBackground = gpu.velocityBackground();
    gpu::GpuStatus recorded = sparseTileBlurGpu(*context, device, false, device.scalarData(0), 1, &scalarBackground, blur);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    recorded = sparseTileSharpenGpu(*context, device, false, device.vectorData(0), 3, vectorBackground.data(), sharpen);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    recorded = sparseTileBlurGpu(*context, device, true, device.velocityData(1), 1, &velocityBackground[1], blur);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    recorded = sparseTileSharpenGpu(*context, device, true, device.velocityData(2), 1, &velocityBackground[2], sharpen);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;

    const std::size_t voxels = cpu.tileCount() * kSparseTileVoxels;
    const std::size_t velocityVoxels = cpu.velocityTileCount() * kSparseTileVoxels;
    EXPECT_LT(worstRelative(cpu.scalarData(0), gpu.scalarData(0), voxels), 1e-5);
    EXPECT_LT(worstRelative(cpu.vectorData(0), gpu.vectorData(0), voxels * 3), 1e-5);
    EXPECT_LT(worstRelative(cpu.velocityData(1), gpu.velocityData(1), velocityVoxels), 1e-5);
    EXPECT_LT(worstRelative(cpu.velocityData(2), gpu.velocityData(2), velocityVoxels), 1e-5);
    EXPECT_NE(make().scalarValue(0, 3, -3, 4), cpu.scalarValue(0, 3, -3, 4));

    SparseTileBlurSettings bad;
    bad.radius = { -1., 0., 0. };
    EXPECT_FALSE(bool(sparseTileBlurGpu(*context, device, false, device.scalarData(0), 1, &scalarBackground, bad)));
#endif
}

TEST(SparseTileFilter, GpuUploadsWeightsPastOneBufferUpdate)
{
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> rt;
    if (!createRuntime(rt)) {
        return;
    }
    const auto make = []() {
        SparseTileField field(1., { 0., 0., 0. });
        const int f = field.addScalarField("density", 0.f);
        field.setActiveTiles(std::vector<SparseTileCoord> { SparseTileCoord { 0, 0, 0 } });
        (void)field.setScalarValue(f, 3, 4, 5, 1.f);

        return field;
    };
    SparseTileBlurSettings blur;
    blur.kernel = SparseTileFilterKernel::eBox;
    blur.radius = { 9000., 0., 0. };
    ASSERT_GT(sparseTileFilterWeights(blur.kernel, blur.radius[0]).size() * sizeof(float), 65536u);

    SparseTileField cpu = make();
    SparseTileField gpu = make();
    sparseTileBlurScalar(cpu, 0, blur);

    gpu::GpuRuntime& vk = rt->runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << uploaded.message;
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << created.message;
    const float background = gpu.scalarBackground(0);
    const gpu::GpuStatus recorded = sparseTileBlurGpu(*context, device, false, device.scalarData(0), 1, &background, blur);
    ASSERT_TRUE(bool(recorded)) << recorded.message;
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << downloaded.message;

    EXPECT_LT(worstRelative(cpu.scalarData(0), gpu.scalarData(0), cpu.tileCount() * kSparseTileVoxels), 1e-5);
    EXPECT_NEAR(gpu.scalarValue(0, 0, 4, 5), 1. / 18001., 1e-9);
    EXPECT_EQ(gpu.scalarValue(0, 0, 3, 5), 0.f);
#endif
}
