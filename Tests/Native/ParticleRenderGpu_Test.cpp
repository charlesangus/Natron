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
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/BaseTest.h"
#include "Tests/Native/NativeGpuParity.h"

#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Particles/ParticleRender.h"
#include "Engine/RectI.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

// particlerender.slang against particleRenderSplat() on the same particles. The kernel draws in
// float where the CPU measures in double, so pixels differ in their last bits; the edges of discs
// move by far less than the bound. A gaussian is cut off at three sigmas, where it is still about
// 1% of its peak, so a pixel centre that lies on the cut by float rounding can take or drop that
// much: a few such pixels are allowed.

namespace {

const int kWidth = 150;
const int kHeight = 140;
// Floats that may differ by a gaussian's value at its cut, and by how much.
const std::size_t kCutPixels = 8;
const double kCutTolerance = 0.02;

struct ParityCase {
    std::string name;
    ParticleRenderParams params;
    std::vector<ParticleRenderParticle> particles;
};

std::vector<ParticleRenderParticle>
randomParticles(bool world,
                bool moving)
{
    std::mt19937 random(11);
    std::uniform_real_distribution<double> position(-20., 170.);
    std::uniform_real_distribution<double> spread(-4., 4.);
    std::uniform_real_distribution<float> unit(0.f, 1.f);
    std::vector<ParticleRenderParticle> particles;
    for (int i = 0; i < 400; ++i) {
        ParticleRenderParticle p;
        if (world) {
            p.x = spread(random);
            p.y = spread(random);
            p.z = spread(random);
            p.radius = 0.05f + 0.3f * unit(random);
        } else {
            p.x = position(random);
            p.y = position(random);
            p.radius = 0.5f + 8.f * unit(random);
        }
        p.colour[0] = unit(random);
        p.colour[1] = unit(random);
        p.colour[2] = unit(random);
        p.alpha = 0.2f + 0.8f * unit(random);
        p.id = (std::int64_t)(i * 7 % 400);
        if (moving) {
            const double scale = world ? 24. : 400.;
            p.vx = scale * (unit(random) - 0.5);
            p.vy = scale * (unit(random) - 0.5);
            p.vz = world ? scale * (unit(random) - 0.5) : 0.;
        }
        particles.push_back(p);
    }

    return particles;
}

// A camera at (0.5, -0.25, 10) plus offset looking down -Z, its frame 3 world units across at depth 10.
ParticleRenderCamera
testCamera(const std::array<double, 3>& offset = { 0., 0., 0. })
{
    const std::array<double, 16> cameraToWorld = {
        1., 0., 0., 0.,
        0., 1., 0., 0.,
        0., 0., 1., 0.,
        0.5 + offset[0], -0.25 + offset[1], 10. + offset[2], 1.
    };
    const std::array<double, 16> cameraToFrame = {
        10. / 3., 0., 0., 0.,
        0., 10. / 3. * (double)kWidth / (double)kHeight, 0., 0.,
        -0.5, -0.5, 0., -1.,
        0., 0., 1., 0.
    };
    ParticleRenderCamera camera;

    EXPECT_TRUE(particleRenderCamera(cameraToWorld, cameraToFrame, kWidth, kHeight, &camera));

    return camera;
}

// Over, each particle at its pscale.
ParticleRenderParams
overAtPscale()
{
    ParticleRenderParams params;
    params.blend = eParticleRenderBlendOver;
    params.sizeMode = eParticleRenderSizePscale;

    return params;
}

std::vector<ParityCase>
parityCases()
{
    std::vector<ParityCase> cases;
    {
        ParityCase c { "disc", overAtPscale(), randomParticles(false, false) };
        cases.push_back(c);
    }
    {
        ParityCase c { "gaussian additive", overAtPscale(), randomParticles(false, false) };
        c.params.shape = eParticleRenderShapeGaussian;
        c.params.blend = eParticleRenderBlendAdditive;
        cases.push_back(c);
    }
    {
        ParityCase c { "over", overAtPscale(), randomParticles(false, false) };
        c.params.shape = eParticleRenderShapeGaussian;
        c.params.pixelAspect = 2.;
        c.params.scaleX = c.params.scaleY = 0.5;
        cases.push_back(c);
    }
    {
        ParityCase c { "motion blur", overAtPscale(), randomParticles(false, true) };
        c.params.motionBlurSamples = 5;
        c.params.shutterOpen = -0.5;
        c.params.shutterClose = 0.5;
        cases.push_back(c);
    }
    {
        ParityCase c { "camera with motion blur", overAtPscale(), randomParticles(true, true) };
        c.params.useCamera = true;
        c.params.camera = testCamera();
        c.params.motionBlurSamples = 4;
        cases.push_back(c);
    }
    {
        // Positions this far out keep only a hundredth of a unit in float.
        const std::array<double, 3> offset = { 1e5, -1e5, 1e5 };
        ParityCase c { "camera far from the origin", overAtPscale(), randomParticles(true, true) };
        for (ParticleRenderParticle& p : c.particles) {
            p.x += offset[0];
            p.y += offset[1];
            p.z += offset[2];
        }
        c.params.useCamera = true;
        c.params.camera = testCamera(offset);
        c.params.motionBlurSamples = 4;
        cases.push_back(c);
    }
    {
        ParityCase c { "point size", ParticleRenderParams(), randomParticles(false, true) };
        c.params.pointSize = 6.;
        c.params.pixelAspect = 2.;
        c.params.scaleX = c.params.scaleY = 0.5;
        c.params.motionBlurSamples = 3;
        cases.push_back(c);
    }
    {
        ParityCase c { "point size through a camera", ParticleRenderParams(), randomParticles(true, true) };
        c.params.sizeMode = eParticleRenderSizePointSize;
        c.params.pointSize = 4.;
        c.params.shape = eParticleRenderShapeGaussian;
        c.params.useCamera = true;
        c.params.camera = testCamera();
        c.params.motionBlurSamples = 4;
        cases.push_back(c);
    }

    return cases;
}

std::vector<float>
drawCpu(const ParityCase& c)
{
    std::vector<float> pixels((std::size_t)kWidth * kHeight * 4, -1.f);
    ParticleRenderTarget target;
    target.pixels = pixels.data();
    target.bounds = RectI(0, 0, kWidth, kHeight);
    target.nComps = 4;
    RenderCancellation cancel([] { return false; });

    EXPECT_TRUE(particleRenderSplat(c.particles, nullptr, c.params, target.bounds, target, cancel, 4)) << c.name;

    return pixels;
}

#ifdef NATRON_HAVE_GPU

// The window drawn sits inside a larger view, offset in its buffer, so that the kernel's
// addressing is tested too.
const int kMarginLeft = 8;
const int kMarginBottom = 4;
const int kRowPadFloats = 12;
const int kOffsetFloats = 4;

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

// The window's pixels, and whether every float of the buffer outside it kept its sentinel.
bool
drawGpu(GpuParityRuntime& runtime,
        const ParityCase& c,
        std::vector<float>* out,
        bool* untouchedOutside)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    const int strideFloats = (kWidth + kMarginLeft) * 4 + kRowPadFloats;
    const int rows = kHeight + kMarginBottom;
    const std::size_t totalFloats = (std::size_t)kOffsetFloats + (std::size_t)strideFloats * (std::size_t)rows;
    std::vector<float> buffer(totalFloats, -1.f);
    gpu::GpuBuffer* dst = runtime.buffer(0, totalFloats);
    if (!dst || !transfer(vk, *dst, buffer.data(), totalFloats * sizeof(float), true)) {
        return false;
    }

    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    GpuImageView view;
    view.buffer = dst;
    view.byteOffset = kOffsetFloats * sizeof(float);
    view.bounds = RectI(-kMarginLeft, -kMarginBottom, kWidth, kHeight);
    view.rowStrideFloats = strideFloats;
    view.nComps = 4;
    RenderCancellation cancel([] { return false; });
    std::string error;
    const bool recorded = particleRenderRecordGpu(*context, c.particles, c.params, RectI(0, 0, kWidth, kHeight), view, cancel, 4, &error);
    EXPECT_TRUE(recorded) << c.name << ": " << error;
    if (!recorded) {
        return false;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    context.reset();
    if (!submitted || !transfer(vk, *dst, buffer.data(), totalFloats * sizeof(float), false)) {
        return false;
    }

    out->assign((std::size_t)kWidth * kHeight * 4, 0.f);
    *untouchedOutside = true;
    for (std::size_t i = 0; i < totalFloats; ++i) {
        bool inside = false;
        if (i >= (std::size_t)kOffsetFloats) {
            const std::size_t local = i - (std::size_t)kOffsetFloats;
            const int row = (int)(local / (std::size_t)strideFloats) - kMarginBottom;
            const int column = (int)(local % (std::size_t)strideFloats);
            const int x = column / 4 - kMarginLeft;
            if ((row >= 0) && (row < kHeight) && (x >= 0) && (x < kWidth) && (column < (kWidth + kMarginLeft) * 4)) {
                inside = true;
                (*out)[((std::size_t)row * kWidth + (std::size_t)x) * 4 + (std::size_t)(column % 4)] = buffer[i];
            }
        }
        if (!inside && (buffer[i] != -1.f)) {
            *untouchedOutside = false;
        }
    }

    return true;
}

#endif // NATRON_HAVE_GPU

} // namespace

class ParticleRenderGpuTest
    : public BaseTest {
};

TEST_F(ParticleRenderGpuTest, MatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (const ParityCase& c : parityCases()) {
        const std::vector<float> cpu = drawCpu(c);
        std::vector<float> gpu;
        bool untouchedOutside = false;
        ASSERT_TRUE(drawGpu(*runtime, c, &gpu, &untouchedOutside)) << c.name;
        EXPECT_TRUE(untouchedOutside) << c.name;
        ASSERT_EQ(cpu.size(), gpu.size());
        std::size_t mismatches = 0;
        std::size_t worstIndex = 0;
        double worst = 0.;
        for (std::size_t i = 0; i < cpu.size(); ++i) {
            const double d = std::fabs((double)cpu[i] - (double)gpu[i]);
            if (d > 1e-3 + 1e-4 * std::fabs((double)cpu[i])) {
                ++mismatches;
            }
            if (!(d <= worst)) {
                worst = d;
                worstIndex = i;
            }
        }
        EXPECT_LE(mismatches, kCutPixels) << c.name;
        EXPECT_LE(worst, kCutTolerance) << c.name << ": worst at float " << worstIndex << " (pixel "
                                        << worstIndex / 4 % kWidth << ", " << worstIndex / 4 / kWidth << ") cpu "
                                        << cpu[worstIndex] << " gpu " << gpu[worstIndex];
        // An empty image would match without drawing anything.
        double alpha = 0.;
        for (std::size_t i = 3; i < cpu.size(); i += 4) {
            alpha += cpu[i];
        }
        EXPECT_GT(alpha, 50.) << c.name;
    }
#endif
}

TEST_F(ParticleRenderGpuTest, OverIsTheSameOnEveryRun)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    ParityCase c { "over", overAtPscale(), randomParticles(false, true) };
    c.params.motionBlurSamples = 3;
    std::vector<float> first;
    std::vector<float> second;
    bool untouched = false;
    ASSERT_TRUE(drawGpu(*runtime, c, &first, &untouched));
    ASSERT_TRUE(drawGpu(*runtime, c, &second, &untouched));
    EXPECT_TRUE(first == second);
#endif
}
