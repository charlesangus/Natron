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
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/Native/NativeGpuParity.h"

#include "Engine/Nodes/Image/ImageKernelBinding.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/RectI.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuKernel.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"

#include "kernelimage_glsl.h"
#endif

NATRON_NAMESPACE_USING

// kernelimage.slang's kImageSample() and kImageLimit(), pasted into a compute shader as a kernel's
// generated source pastes them, against Resampler::interpolate and imageKernelLimitPosition.

#ifdef NATRON_HAVE_GPU

namespace {

const float kNaN = std::numeric_limits<float>::quiet_NaN();
const float kInf = std::numeric_limits<float>::infinity();

const char* const kSampleHead = R"GLSL(#version 460
layout(local_size_x = 1) in;
layout(std430, set = 0, binding = 0) buffer Destination { float v[]; } dst;
layout(std430, set = 0, binding = 1) readonly buffer Reads { float v[]; } reads;
layout(std430, set = 0, binding = 2) readonly buffer First { float v[]; } first;
layout(std430, set = 0, binding = 3) readonly buffer Second { float v[]; } second;
layout(push_constant) uniform Push {
    ivec4 bounds[2];
    uvec4 view[2];
    uint filterIndex;
    int lobes;
    float B;
    float C;
} push;
)GLSL";

const char* const kSampleMain = R"GLSL(
float kImageWord(uint index)
{
    float v = 0.0;
    switch (kImageSlot) {
    case 0u:
        v = first.v[index];
        break;
    case 1u:
        v = second.v[index];
        break;
    }
    return v;
}

void main()
{
    uint i = gl_GlobalInvocationID.x;
    uint k = i & 1u;
    uvec4 view = push.view[k];
    vec4 s = kImageSample(k, push.bounds[k], view.x, view.y, view.z, reads.v[2u * i], reads.v[2u * i + 1u], push.filterIndex, push.lobes, push.B, push.C, view.w);
    dst.v[4u * i] = s.x;
    dst.v[4u * i + 1u] = s.y;
    dst.v[4u * i + 2u] = s.z;
    dst.v[4u * i + 3u] = s.w;
}
)GLSL";

// Mirrors Push in kSampleHead.
struct SamplePush {
    std::int32_t bounds[2][4];
    // The view's offset and stride in floats, its component count and its edge mode.
    std::uint32_t view[2][4];
    std::uint32_t filterIndex;
    std::int32_t lobes;
    float B;
    float C;
};
static_assert(sizeof(SamplePush) == 80);

const char* const kLimitHead = R"GLSL(#version 460
layout(local_size_x = 1) in;
layout(std430, set = 0, binding = 0) buffer Destination { float v[]; } dst;
layout(std430, set = 0, binding = 1) readonly buffer Reads { float v[]; } reads;
layout(push_constant) uniform Push { uint edgeMode; } push;
)GLSL";

const char* const kLimitMain = R"GLSL(
float kImageWord(uint index)
{
    return 0.0;
}

void main()
{
    uint i = gl_GlobalInvocationID.x;
    dst.v[i] = kImageLimit(reads.v[3u * i], reads.v[3u * i + 1u], push.edgeMode, reads.v[3u * i + 2u]);
}
)GLSL";

// kEdgeStretch and kEdgeBlack in Kernels/edgesample.slang.
std::uint32_t
kernelMode(EdgeMode mode)
{
    return mode == EdgeMode::Black ? 1u : 0u;
}

const char*
modeName(EdgeMode mode)
{
    return mode == EdgeMode::Black ? "Black" : "Stretch";
}

// An image in a buffer that holds more than it, NaN outside its pixels so that a stray read shows.
struct TestImage {
    RectI bounds;
    int nComps = 4;
    EdgeMode mode = EdgeMode::Stretch;
    std::vector<float> packed;
    std::vector<float> words;
    std::uint32_t offset = 0;
    std::uint32_t stride = 0;
};

TestImage
makeImage(const RectI& bounds,
          int nComps,
          EdgeMode mode,
          std::uint32_t seed,
          std::uint32_t offset,
          std::uint32_t rowPad)
{
    TestImage image;
    image.bounds = bounds;
    image.nComps = nComps;
    image.mode = mode;
    image.offset = offset;
    const std::size_t row = (std::size_t)bounds.width() * nComps;
    image.stride = (std::uint32_t)row + rowPad;
    image.words.assign(offset + (std::size_t)image.stride * bounds.height() + 1, kNaN);
    std::uint32_t state = seed;
    for (int y = 0; y < bounds.height(); ++y) {
        for (std::size_t c = 0; c < row; ++c) {
            state = state * 1664525u + 1013904223u;
            // Neither zero nor symmetric, so that a read of nothing or of the wrong pixel shows.
            const float v = 0.125f + float(state >> 16) / 65536.f;
            image.packed.push_back(v);
            image.words[offset + (std::size_t)y * image.stride + c] = v;
        }
    }

    return image;
}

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

// Runs `source` over `count` invocations with a buffer of `outFloats` floats at binding 0 and
// `inputs` at the bindings after it.
bool
runShader(GpuParityRuntime& runtime,
          const std::string& source,
          std::vector<std::vector<float>> inputs,
          std::span<const std::byte> push,
          std::size_t count,
          std::size_t outFloats,
          std::vector<float>* out)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    out->assign(outFloats, kNaN);
    inputs.insert(inputs.begin(), *out);
    std::vector<gpu::GpuBinding> bindings;
    gpu::GpuBuffer* result = nullptr;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        gpu::GpuBuffer* buffer = runtime.buffer((int)i, inputs[i].size());
        if (!buffer || !transfer(vk, *buffer, inputs[i].data(), inputs[i].size() * sizeof(float), true)) {
            return false;
        }
        bindings.push_back(gpu::GpuBinding::storage((std::uint32_t)i, *buffer));
        if (i == 0) {
            result = buffer;
        }
    }

    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus s = vk.newRecordContext(context);
    std::shared_ptr<gpu::GpuKernel> kernel;
    if (s) {
        s = context->runtimeKernel(source, gpu::ShaderStage::Compute, "main", kernel);
    }
    if (s) {
        s = context->dispatchBindings(kernel, bindings, push, { (std::uint32_t)count, 1, 1 });
    }
    if (s) {
        s = context->submitAndWait();
    }
    EXPECT_TRUE(bool(s)) << s.message;
    kernel.reset();
    context.reset();

    return bool(s) && transfer(vk, *result, out->data(), out->size() * sizeof(float), false);
}

struct Position {
    float x;
    float y;
};

// Reads every position from both images, positions.size() * 2 results of four floats, the two
// images' alternating.
bool
sampleBoth(GpuParityRuntime& runtime,
           const TestImage (&images)[2],
           const Resampler::FilterSpec& spec,
           const std::vector<Position>& positions,
           std::vector<float>* out)
{
    SamplePush push {};
    for (int k = 0; k < 2; ++k) {
        const TestImage& image = images[k];
        push.bounds[k][0] = image.bounds.x1;
        push.bounds[k][1] = image.bounds.y1;
        push.bounds[k][2] = image.bounds.x2;
        push.bounds[k][3] = image.bounds.y2;
        push.view[k][0] = image.offset;
        push.view[k][1] = image.stride;
        push.view[k][2] = (std::uint32_t)image.nComps;
        push.view[k][3] = kernelMode(image.mode);
    }
    push.filterIndex = (std::uint32_t)spec.filter;
    push.lobes = spec.lobes;
    push.B = (float)spec.B;
    push.C = (float)spec.C;
    std::vector<float> reads;
    for (const Position& p : positions) {
        for (int k = 0; k < 2; ++k) {
            reads.push_back(p.x);
            reads.push_back(p.y);
        }
    }
    const std::size_t count = positions.size() * 2;

    return runShader(runtime, std::string(kSampleHead) + kernelimage_glsl + kSampleMain, { reads, images[0].words, images[1].words },
                     std::as_bytes(std::span(&push, 1)), count, count * 4, out);
}

// Resampler::interpolate at `p`, zero in the components the image does not have.
std::vector<float>
interpolated(const TestImage& image,
             const Resampler::FilterSpec& spec,
             const Position& p)
{
    std::vector<float> pixel(4, 0.f);
    const Resampler::SourceImage source(image.packed.data(), image.bounds, image.nComps);
    Resampler::interpolate(spec, false, p.x, p.y, source, image.mode, pixel.data());

    return pixel;
}

// Pixel centres, pixel edges and positions between them: inside `b`, within any filter's reach of
// each of its edges, and past the widest filter's reach.
std::vector<Position>
makePositions(const RectI& b)
{
    const auto along = [](int lo, int hi) {
        std::vector<float> at;
        for (const float d : { -20.25f, -8.5f, -3.f, -1.625f, -0.5f, -0.1f, 0.f, 0.3f, 0.5f, 1.7f }) {
            at.push_back((float)lo + d);
            at.push_back((float)hi - d);
        }
        at.push_back(0.5f * (float)(lo + hi) + 0.21f);

        return at;
    };
    std::vector<Position> positions;
    for (const float y : along(b.y1, b.y2)) {
        for (const float x : along(b.x1, b.x2)) {
            positions.push_back({ x, y });
        }
    }

    return positions;
}

std::string
describe(const TestImage& image,
         const Resampler::FilterSpec& spec,
         const Position& p,
         int c)
{
    std::ostringstream s;
    s << Resampler::filterOptions()[spec.filter].id << " lobes " << spec.lobes << " B " << spec.B << " C " << spec.C << ", " << modeName(image.mode)
      << ", " << image.nComps << " components, at (" << p.x << ", " << p.y << ") component " << c;

    return s.str();
}

// How many returns each function of `glsl` holds, by name, for functions holding more than one.
std::string
functionsWithEarlyReturns(const std::string& glsl,
                          int* functions)
{
    std::istringstream lines(glsl);
    std::string line;
    std::string previous;
    std::string name;
    std::string found;
    int returns = 0;
    while (std::getline(lines, line)) {
        if (line == "{") {
            name = previous;
            returns = 0;
        } else if (line == "}") {
            ++*functions;
            if (returns > 1) {
                found += name + "\n";
            }
        } else if (line.find("return ") != std::string::npos || line.find("return;") != std::string::npos) {
            ++returns;
        }
        previous = line;
    }

    return found;
}

} // namespace

#endif // NATRON_HAVE_GPU

// Every filter, and the ends of Sinc's and Bicubic's own controls, gives interpolate()'s pixel under
// both edge modes at positions inside, across and outside an image off the origin.
TEST(KernelImageSampleGpuTest, EveryFilterMatchesInterpolate)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const RectI bounds(10, -4, 21, 3);
    const std::vector<Position> positions = makePositions(bounds);
    std::vector<Resampler::FilterSpec> specs;
    for (std::size_t f = 0; f < Resampler::filterOptions().size(); ++f) {
        specs.push_back(Resampler::FilterSpec((Resampler::FilterEnum)f));
    }
    specs.push_back(Resampler::FilterSpec(Resampler::eFilterSinc, 2));
    specs.push_back(Resampler::FilterSpec(Resampler::eFilterSinc, 8));
    specs.push_back(Resampler::FilterSpec(Resampler::eFilterBicubic, 4, 0., 0.));
    specs.push_back(Resampler::FilterSpec(Resampler::eFilterBicubic, 4, 1., 0.5));
    const double tolerance = ParityTolerance::resampling().absolute;
    for (const int nComps : { 4, 1, 2 }) {
        const TestImage images[2] = {
            makeImage(bounds, nComps, EdgeMode::Stretch, 1u, 5u, 3u),
            makeImage(bounds, nComps, EdgeMode::Black, 1u, 0u, 0u),
        };
        for (const Resampler::FilterSpec& spec : specs) {
            std::vector<float> gpu;
            ASSERT_TRUE(sampleBoth(*runtime, images, spec, positions, &gpu));
            for (std::size_t i = 0; i < positions.size(); ++i) {
                for (int k = 0; k < 2; ++k) {
                    const std::vector<float> cpu = interpolated(images[k], spec, positions[i]);
                    for (int c = 0; c < 4; ++c) {
                        ASSERT_NEAR(cpu[c], gpu[(i * 2 + k) * 4 + c], tolerance) << describe(images[k], spec, positions[i], c);
                    }
                }
            }
        }
    }
#endif
}

// Two images of different bounds, layouts and values, bound as slots 0 and 1 of one shader, each
// give their own pixels.
TEST(KernelImageSampleGpuTest, TwoSlotsReadTheirOwnBuffers)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const TestImage images[2] = {
        makeImage(RectI(0, 0, 6, 5), 4, EdgeMode::Stretch, 7u, 2u, 1u),
        makeImage(RectI(-3, 2, 5, 9), 3, EdgeMode::Black, 99u, 9u, 4u),
    };
    const std::vector<Position> positions = { { 2.5f, 3.5f }, { 0.75f, 4.25f }, { -2.f, 6.f }, { 5.9f, 2.1f } };
    const double tolerance = ParityTolerance::resampling().absolute;
    for (const Resampler::FilterEnum filter : { Resampler::eFilterImpulse, Resampler::eFilterCubic }) {
        std::vector<float> gpu;
        ASSERT_TRUE(sampleBoth(*runtime, images, filter, positions, &gpu));
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const std::vector<float> first = interpolated(images[0], filter, positions[i]);
            const std::vector<float> second = interpolated(images[1], filter, positions[i]);
            EXPECT_GT(std::fabs(first[0] - second[0]), 100. * tolerance);
            for (int c = 0; c < 4; ++c) {
                EXPECT_NEAR(first[c], gpu[i * 8 + c], tolerance) << describe(images[0], filter, positions[i], c);
                EXPECT_NEAR(second[c], gpu[i * 8 + 4 + c], tolerance) << describe(images[1], filter, positions[i], c);
            }
        }
    }
#endif
}

// A position that is not finite, and an image with no pixels, read zero under Stretch too.
TEST(KernelImageSampleGpuTest, NonFinitePositionsAndEmptyImagesReadNothing)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const TestImage images[2] = {
        makeImage(RectI(0, 0, 6, 5), 4, EdgeMode::Stretch, 7u, 0u, 0u),
        makeImage(RectI(3, 3, 3, 3), 4, EdgeMode::Stretch, 7u, 0u, 0u),
    };
    const std::vector<Position> positions = { { kNaN, 2.5f }, { 2.5f, kNaN }, { kInf, 2.5f }, { 2.5f, -kInf }, { 2.5f, 2.5f } };
    for (const Resampler::FilterEnum filter : { Resampler::eFilterImpulse, Resampler::eFilterBox, Resampler::eFilterCubic, Resampler::eFilterLanczos4 }) {
        std::vector<float> gpu;
        ASSERT_TRUE(sampleBoth(*runtime, images, filter, positions, &gpu));
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const bool finite = i + 1 == positions.size();
            for (int c = 0; c < 4; ++c) {
                EXPECT_EQ(finite, gpu[i * 8 + c] != 0.f) << describe(images[0], filter, positions[i], c);
                EXPECT_EQ(0.f, gpu[i * 8 + 4 + c]) << "no pixels, " << describe(images[1], filter, positions[i], c);
            }
        }
    }
#endif
}

// kImageLimit() moves a read past the declared radius back to it under Stretch, and gives infinity
// for one imageKernelLimitPosition calls black. Every value is exact in a float.
TEST(KernelImageSampleGpuTest, LimitMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const float slack = 1.f / 256.f;
    std::vector<float> reads;
    for (const float centre : { 0.5f, -7.5f, 4096.5f }) {
        for (const float radius : { 0.f, 2.f, 10.25f }) {
            std::vector<float> positions = { centre, kNaN, kInf, -kInf };
            for (const float side : { -1.f, 1.f }) {
                const float edge = centre + side * (radius + slack);
                for (const float p : { centre + side * radius * 0.5f, centre + side * radius, edge, std::nextafter(edge, side * kInf), centre + side * 1000.f }) {
                    positions.push_back(p);
                }
            }
            for (const float p : positions) {
                reads.push_back(centre);
                reads.push_back(radius);
                reads.push_back(p);
            }
        }
    }
    const std::size_t count = reads.size() / 3;
    for (const EdgeMode mode : { EdgeMode::Stretch, EdgeMode::Black }) {
        const std::uint32_t push = kernelMode(mode);
        std::vector<float> gpu;
        ASSERT_TRUE(runShader(*runtime, std::string(kLimitHead) + kernelimage_glsl + kLimitMain, { reads }, std::as_bytes(std::span(&push, 1)), count, count, &gpu));
        for (std::size_t i = 0; i < count; ++i) {
            double position = reads[i * 3 + 2];
            const bool kept = imageKernelLimitPosition(reads[i * 3], reads[i * 3 + 1], mode, &position);
            EXPECT_EQ(kept ? (float)position : kInf, gpu[i])
                << modeName(mode) << " centre " << reads[i * 3] << " radius " << reads[i * 3 + 1] << " position " << reads[i * 3 + 2];
        }
    }
#endif
}

// lavapipe crashes on an early return inside an inlined function.
TEST(KernelImageSampleGpuTest, EveryHelperReturnsOnce)
{
#ifdef NATRON_HAVE_GPU
    int functions = 0;
    EXPECT_EQ(std::string(), functionsWithEarlyReturns(kernelimage_glsl, &functions));
    EXPECT_LT(20, functions);
#endif
}
