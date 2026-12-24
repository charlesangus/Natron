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
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Kernel/KernelParser.h"
#include "Engine/Nodes/Image/ImageKernelBinding.h"

NATRON_NAMESPACE_USING

namespace {

struct Plane {
    RectI bounds;
    int components = 4;
    std::vector<float> data;

    Plane(const RectI& b, int n)
        : bounds(b)
        , components(n)
        , data(std::size_t(b.width()) * std::size_t(b.height()) * std::size_t(n), -1.f)
    {
    }

    float& at(int x, int y, int c)
    {
        return data[(std::size_t(y - bounds.y1) * std::size_t(bounds.width()) + std::size_t(x - bounds.x1)) * std::size_t(components) + std::size_t(c)];
    }

    Resampler::SourceImage image() const
    {
        return Resampler::SourceImage(data.data(), bounds, components);
    }

    ImageKernelTarget target(const ImageLayerDesc& layer)
    {
        ImageKernelTarget t;
        t.layer = layer;
        t.data = data.data();
        t.bounds = bounds;
        t.rowStride = std::size_t(bounds.width()) * std::size_t(components);
        return t;
    }
};

// Every channel of every pixel holds a value of its own.
Plane
makeRamp(const RectI& bounds, int components)
{
    Plane plane(bounds, components);
    for (int y = bounds.y1; y < bounds.y2; ++y) {
        for (int x = bounds.x1; x < bounds.x2; ++x) {
            for (int c = 0; c < components; ++c) {
                plane.at(x, y, c) = float(1 + c) + 0.0625f * float(x) + 8.f * float(y);
            }
        }
    }
    return plane;
}

ImageLayerDesc
makeLayer(const std::string& name, int components)
{
    std::vector<std::string> channels;
    for (int c = 0; c < components; ++c) {
        channels.push_back("c" + std::to_string(c));
    }
    return ImageLayerDesc(name, channels);
}

ImageKernelLayout
makeLayout(const std::vector<ImageLayerDesc>& layers)
{
    ImageKernelLayout layout;
    layout.layers = layers;
    return layout;
}

ImageKernelSource
makeSource(const std::vector<Resampler::SourceImage>& images, EdgeMode edgeMode = EdgeMode::Black)
{
    ImageKernelSource source;
    source.images = images;
    source.edgeMode = edgeMode;
    return source;
}

const ImageLayerDesc&
rgba()
{
    return ImageLayerDesc::getRGBAComponents();
}

// The error of compiling source, empty when it compiles.
std::string
compileError(const std::string& source, const std::vector<ImageKernelLayout>& layouts, KernelProgram* program = nullptr)
{
    const ImageKernelBinding binding { std::span<const ImageKernelLayout>(layouts) };
    KernelProgram compiled;
    KernelCompileError error;
    if (!kernelCompile(source, binding, compiled, error)) {
        return error.message.empty() ? "no message" : error.message;
    }
    if (program) {
        *program = compiled;
    }
    return std::string();
}

bool
contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

KernelBaseType
bindingType(const std::string& source, const std::vector<ImageKernelLayout>& layouts, const char* name, int input = 0)
{
    KernelProgram program;
    const std::string error = compileError(source, layouts, &program);
    EXPECT_EQ("", error) << source;
    const KernelProgramBinding* binding = error.empty() ? program.findBinding(name, input) : nullptr;
    EXPECT_TRUE(binding != nullptr) << source;
    return binding ? binding->type.base : KernelBaseType::eVoid;
}

void
run(const std::string& source,
    const std::vector<ImageKernelLayout>& layouts,
    const std::vector<ImageKernelSource>& sources,
    const std::vector<ImageKernelTarget>& targets,
    const ImageKernelRunOptions& options)
{
    KernelProgram program;
    ASSERT_EQ("", compileError(source, layouts, &program));
    const KernelRunResult result = imageKernelRun(program, std::span<const ImageKernelLayout>(layouts),
                                                  std::span<const ImageKernelSource>(sources),
                                                  std::span<const ImageKernelTarget>(targets), options);
    ASSERT_EQ(KernelRunStatus::eDone, result.status) << result.error;
}

} // namespace

TEST(ImageKernelBindingTest, RgbaIsVector4WithoutAPrefix)
{
    const std::vector<ImageKernelLayout> layouts { makeLayout({ rgba() }) };
    EXPECT_EQ(KernelBaseType::eVector4, bindingType("@rgba = @rgba * 2;", layouts, "rgba"));
    EXPECT_EQ(KernelBaseType::eVector, bindingType("@Cd = @Cd * 2;", layouts, "Cd"));
    EXPECT_EQ(KernelBaseType::eFloat, bindingType("@alpha = 1;", layouts, "alpha"));
    // An input with no color layer still has the names.
    EXPECT_EQ(KernelBaseType::eVector4, bindingType("@rgba = 1;", { makeLayout({}) }, "rgba"));
    EXPECT_TRUE(contains(compileError("f@rgba = 1;", layouts), "@rgba"));

    const RectI window(0, 0, 3, 2);
    Plane in = makeRamp(window, 4);
    Plane out(window, 4);
    ImageKernelRunOptions options;
    options.window = window;
    run("@rgba = @rgba * 2; @rgba.w = 9;", layouts, { makeSource({ in.image() }) }, { out.target(rgba()) }, options);
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 3; ++x) {
            for (int c = 0; c < 3; ++c) {
                EXPECT_EQ(2.f * in.at(x, y, c), out.at(x, y, c));
            }
            EXPECT_EQ(9.f, out.at(x, y, 3));
        }
    }
}

TEST(ImageKernelBindingTest, LayerTypeFollowsItsChannelCount)
{
    const std::vector<ImageKernelLayout> layouts {
        makeLayout({ rgba(), makeLayer("depth", 1), makeLayer("motion", 2), makeLayer("N", 3), makeLayer("mask", 4), makeLayer("wide", 5) }),
        makeLayout({ makeLayer("depth", 3) }),
    };
    EXPECT_EQ(KernelBaseType::eFloat, bindingType("@rgba = @depth;", layouts, "depth"));
    EXPECT_EQ(KernelBaseType::eVector2, bindingType("@Cd.x = @motion.x;", layouts, "motion"));
    EXPECT_EQ(KernelBaseType::eVector, bindingType("@Cd = @N;", layouts, "N"));
    EXPECT_EQ(KernelBaseType::eVector4, bindingType("@rgba = @mask;", layouts, "mask"));
    EXPECT_EQ(KernelBaseType::eVector, bindingType("@Cd = @opinput1_depth;", layouts, "depth", 1));
    EXPECT_EQ(KernelBaseType::eFloat, bindingType("@fresh = 1;", layouts, "fresh"));
    EXPECT_EQ(KernelBaseType::eVector2, bindingType("u@fresh = set(1, 2);", layouts, "fresh"));

    EXPECT_NE("", compileError("v@depth = 1;", layouts));
    EXPECT_NE("", compileError("i@fresh = 1;", layouts));
    EXPECT_TRUE(contains(compileError("@Cd.x = @wide;", layouts), "5 channels"));
}

TEST(ImageKernelBindingTest, ANameWithDotsMatchesWithUnderscores)
{
    const std::vector<ImageKernelLayout> layouts { makeLayout({ makeLayer("light.key", 3), makeLayer("light_key", 1) }) };
    // An exact match wins over one that needs a character replaced.
    EXPECT_EQ(KernelBaseType::eFloat, bindingType("@rgba = @light_key;", layouts, "light_key"));
    EXPECT_EQ(KernelBaseType::eVector, bindingType("@Cd = @light_key;", { makeLayout({ makeLayer("light.key", 3) }) }, "light_key"));

    const std::vector<ImageKernelLayout> ambiguous { makeLayout({ makeLayer("light.key", 3), makeLayer("light key", 3) }) };
    const std::string error = compileError("@Cd = @light_key;", ambiguous);
    EXPECT_TRUE(contains(error, "light.key")) << error;
    EXPECT_TRUE(contains(error, "light key")) << error;
    EXPECT_NE("", compileError("@rgba = sample(0, \"light_key\", @P);", ambiguous));
    EXPECT_EQ("", compileError("@rgba = sample(0, \"light.key\", @P);", ambiguous));

    // A write through the replaced name reaches the layer itself.
    const RectI window(0, 0, 2, 1);
    const ImageLayerDesc key = makeLayer("light.key", 3);
    Plane in = makeRamp(window, 3);
    Plane out(window, 3);
    ImageKernelRunOptions options;
    options.window = window;
    run("@light_key.y = 5;", { makeLayout({ key }) }, { makeSource({ in.image() }) }, { out.target(key) }, options);
    EXPECT_EQ(in.at(1, 0, 0), out.at(1, 0, 0));
    EXPECT_EQ(5.f, out.at(1, 0, 1));
    EXPECT_EQ(in.at(1, 0, 2), out.at(1, 0, 2));
}

TEST(ImageKernelBindingTest, MixingRgbaAndCdWritesIsAnError)
{
    const std::vector<ImageKernelLayout> layouts { makeLayout({ rgba() }), makeLayout({ rgba() }) };
    EXPECT_NE("", compileError("@rgba = 1; @Cd = 0;", layouts));
    EXPECT_NE("", compileError("@Cd = 0; @rgba = 1;", layouts));
    EXPECT_NE("", compileError("@Cd.x = @rgba.x;", layouts));
    EXPECT_NE("", compileError("vector c = @Cd; @rgba.w = 1;", layouts));
    EXPECT_NE("", compileError("@alpha = @rgba.x;", layouts));

    EXPECT_EQ("", compileError("vector c = @Cd; vector4 d = @rgba;", layouts));
    EXPECT_EQ("", compileError("vector4 a(const vector4 c) { return c; } vector b(const vector c) { return c; }"
                               " vector4 d = a(@rgba); vector e = b(@Cd);",
                               layouts));
    EXPECT_EQ("", compileError("float size(vector c) { return length(c); } float d = size(@Cd) + @rgba.w;", layouts));
    EXPECT_NE("", compileError("void clear(vector c) { c = 0; } clear(@Cd); float d = @rgba.w;", layouts));
    EXPECT_EQ("", compileError("@Cd = 0; @alpha = 1;", layouts));
    EXPECT_EQ("", compileError("@rgba.x = @opinput1_Cd.x;", layouts));
}

TEST(ImageKernelBindingTest, PixelCoordinatesAreFullResolutionCentres)
{
    const std::vector<ImageKernelLayout> layouts { makeLayout({ rgba() }) };
    const ImageLayerDesc whole = makeLayer("whole", 2);
    const ImageLayerDesc size = makeLayer("size", 2);
    const char* source = "@rgba = set(@P.x, @P.y, @P.z, @Frame + @Time);"
                         "u@whole = set(@ix, @iy); u@size = @res;";
    for (unsigned int level = 0; level < 2; ++level) {
        const RectI window(-3, -2, 300, 2);
        Plane out(window, 4);
        Plane outWhole(window, 2);
        Plane outSize(window, 2);
        ImageKernelRunOptions options;
        options.window = window;
        options.scale = RenderScale::fromMipmapLevel(level);
        options.resolution = { 640., 480. };
        options.frame = 7.;
        options.time = 0.25;
        run(source, layouts, { makeSource({ Resampler::SourceImage() }) },
            { out.target(rgba()), outWhole.target(whole), outSize.target(size) }, options);
        const float step = level == 0 ? 1.f : 2.f;
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                const float px = (float(x) + 0.5f) * step;
                const float py = (float(y) + 0.5f) * step;
                ASSERT_EQ(px, out.at(x, y, 0)) << x << ' ' << y << " level " << level;
                ASSERT_EQ(py, out.at(x, y, 1));
                ASSERT_EQ(0.f, out.at(x, y, 2));
                ASSERT_EQ(7.25f, out.at(x, y, 3));
                ASSERT_EQ(std::floor(px), outWhole.at(x, y, 0));
                ASSERT_EQ(std::floor(py), outWhole.at(x, y, 1));
                ASSERT_EQ(640.f, outSize.at(x, y, 0));
                ASSERT_EQ(480.f, outSize.at(x, y, 1));
            }
        }
    }
}

TEST(ImageKernelBindingTest, SampleAtPReturnsThePixel)
{
    const ImageLayerDesc depth = makeLayer("depth", 1);
    const std::vector<ImageKernelLayout> layouts { makeLayout({ rgba() }), makeLayout({ rgba(), depth }) };
    const RectI bounds(0, 0, 9, 7);
    Plane in = makeRamp(bounds, 4);
    Plane other = makeRamp(bounds, 4);
    for (float& v : other.data) {
        v *= -3.f;
    }
    Plane otherDepth = makeRamp(bounds, 1);
    const std::vector<ImageKernelSource> sources { makeSource({ in.image() }), makeSource({ other.image(), otherDepth.image() }) };

    for (unsigned int level = 0; level < 2; ++level) {
        ImageKernelRunOptions options;
        options.window = bounds;
        options.scale = RenderScale::fromMipmapLevel(level);

        // The radius is 0, so even a filter that blurs reads the pixel itself.
        options.filter = Resampler::FilterSpec(Resampler::eFilterGaussian);
        Plane out(bounds, 4);
        run("@rgba = sample(0, @P);", layouts, sources, { out.target(rgba()) }, options);
        EXPECT_EQ(in.data, out.data);
        run("@rgba = sample(1, @P, \"gaussian\");", layouts, sources, { out.target(rgba()) }, options);
        EXPECT_EQ(other.data, out.data);

        options.sampleRadius = 4.;
        run("@rgba = sample(0, @P, \"impulse\");", layouts, sources, { out.target(rgba()) }, options);
        EXPECT_EQ(in.data, out.data);

        run("@rgba = sample(1, \"depth\", @P, \"impulse\");", layouts, sources, { out.target(rgba()) }, options);
        EXPECT_EQ(otherDepth.at(4, 3, 0), out.at(4, 3, 0));
        EXPECT_EQ(0.f, out.at(4, 3, 1));
        EXPECT_EQ(0.f, out.at(4, 3, 3));
    }
}

TEST(ImageKernelBindingTest, ReadsPastTheRadiusFollowTheEdgeMode)
{
    const std::vector<ImageKernelLayout> layouts { makeLayout({ rgba() }) };
    const RectI bounds(0, 0, 32, 4);
    const RectI window(8, 0, 24, 4);
    Plane in = makeRamp(bounds, 4);
    const char* within = "@rgba = sample(0, @P + set(2, 0, 0), \"impulse\");";
    const char* past = "@rgba = sample(0, @P + set(5, 0, 0), \"impulse\");";

    for (const EdgeMode mode : { EdgeMode::Black, EdgeMode::Stretch }) {
        const std::vector<ImageKernelSource> sources { makeSource({ in.image() }, mode) };
        const bool stretch = mode == EdgeMode::Stretch;
        ImageKernelRunOptions options;
        options.window = window;
        options.sampleRadius = 2.;
        Plane out(window, 4);

        run(within, layouts, sources, { out.target(rgba()) }, options);
        for (int x = window.x1; x < window.x2; ++x) {
            EXPECT_EQ(in.at(x + 2, 1, 0), out.at(x, 1, 0)) << x;
        }

        // The pixels read lie inside the image, so only the radius decides.
        run(past, layouts, sources, { out.target(rgba()) }, options);
        for (int x = window.x1; x < window.x2; ++x) {
            EXPECT_EQ(stretch ? in.at(x + 2, 1, 0) : 0.f, out.at(x, 1, 0)) << x;
        }

        options.sampleRadius = 0.;
        run(past, layouts, sources, { out.target(rgba()) }, options);
        for (int x = window.x1; x < window.x2; ++x) {
            EXPECT_EQ(stretch ? in.at(x, 1, 0) : 0.f, out.at(x, 1, 0)) << x;
        }

        // The radius is in full-resolution pixels: 4 of them are 2 pixels at half resolution.
        options.scale = RenderScale::fromMipmapLevel(1);
        options.sampleRadius = 4.;
        run("@rgba = sample(0, @P + set(10, 0, 0), \"impulse\");", layouts, sources, { out.target(rgba()) }, options);
        for (int x = window.x1; x < window.x2; ++x) {
            EXPECT_EQ(stretch ? in.at(x + 2, 1, 0) : 0.f, out.at(x, 1, 0)) << x;
        }
    }

    double position = 7.;
    EXPECT_FALSE(imageKernelLimitPosition(1.5, 2., EdgeMode::Black, &position));
    EXPECT_TRUE(imageKernelLimitPosition(1.5, 2., EdgeMode::Stretch, &position));
    EXPECT_EQ(3.5, position);
    position = std::nan("");
    EXPECT_FALSE(imageKernelLimitPosition(1.5, 2., EdgeMode::Stretch, &position));
}

TEST(ImageKernelBindingTest, OneAndEightThreadsMatchBitForBit)
{
    const std::vector<ImageKernelLayout> layouts { makeLayout({ rgba() }) };
    const RectI bounds(-20, -10, 700, 200);
    Plane in = makeRamp(bounds, 4);
    const std::vector<ImageKernelSource> sources { makeSource({ in.image() }, EdgeMode::Stretch) };
    const char* source = "vector offset = set(sin(@P.y * 0.1), cos(@P.x * 0.07), 0) * 3;"
                         "@rgba = 0;"
                         "for (int i = 0; i < 4; ++i) @rgba += sample(0, @P + offset * i) * 0.25;"
                         "if (@ix % 3 == 0) @rgba.x = @P.x / (1 + abs(@P.y));";
    ImageKernelRunOptions options;
    options.window = bounds;
    options.sampleRadius = 6.;
    options.threads = 1;
    Plane one(bounds, 4);
    run(source, layouts, sources, { one.target(rgba()) }, options);
    options.threads = 8;
    Plane eight(bounds, 4);
    run(source, layouts, sources, { eight.target(rgba()) }, options);
    EXPECT_TRUE(one.data == eight.data);

    // A pixel does not depend on the window it is computed in.
    const RectI tile(301, 50, 420, 90);
    options.window = tile;
    Plane part(tile, 4);
    run(source, layouts, sources, { part.target(rgba()) }, options);
    std::size_t mismatches = 0;
    for (int y = tile.y1; y < tile.y2; ++y) {
        for (int x = tile.x1; x < tile.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
                mismatches += part.at(x, y, c) != one.at(x, y, c);
            }
        }
    }
    EXPECT_EQ(0u, mismatches);
}

TEST(ImageKernelBindingTest, MissingLayersReadZeroAndOtherInputsAreReadOnly)
{
    const std::vector<ImageKernelLayout> layouts { makeLayout({ rgba() }), makeLayout({}) };
    EXPECT_TRUE(contains(compileError("@opinput1_Cd = 1;", layouts), "read-only"));
    EXPECT_TRUE(contains(compileError("@Cd = @opinput2_Cd;", layouts), "input 2"));

    const RectI window(0, 0, 4, 1);
    Plane in = makeRamp(window, 4);
    Plane out(window, 4);
    ImageKernelRunOptions options;
    options.window = window;
    run("@rgba = set(@depth, @opinput1_rgba.x, sample(1, @P).x, 1);", layouts,
        { makeSource({ in.image() }), makeSource({}) }, { out.target(rgba()) }, options);
    EXPECT_EQ(0.f, out.at(2, 0, 0));
    EXPECT_EQ(0.f, out.at(2, 0, 1));
    EXPECT_EQ(0.f, out.at(2, 0, 2));
    EXPECT_EQ(1.f, out.at(2, 0, 3));
}

TEST(ImageKernelBindingTest, ChannelsNotWrittenCopyTheSource)
{
    const ImageLayerDesc depth = makeLayer("depth", 1);
    const ImageLayerDesc fresh = makeLayer("fresh", 3);
    const std::vector<ImageKernelLayout> layouts { makeLayout({ rgba(), depth }) };
    const RectI bounds(0, 0, 4, 2);
    const RectI window(-2, 0, 6, 2);
    Plane in = makeRamp(bounds, 4);
    Plane inDepth = makeRamp(bounds, 1);
    Plane out(window, 4);
    Plane outDepth(window, 1);
    Plane outFresh(window, 3);
    ImageKernelRunOptions options;
    options.window = window;
    run("@Cd = 5; v@fresh = set(1, 2, 3); f@dropped = 1;", layouts, { makeSource({ in.image(), inDepth.image() }) },
        { out.target(rgba()), outDepth.target(depth), outFresh.target(fresh) }, options);
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const bool inside = x >= bounds.x1 && x < bounds.x2;
            EXPECT_EQ(5.f, out.at(x, y, 0));
            EXPECT_EQ(5.f, out.at(x, y, 2));
            EXPECT_EQ(inside ? in.at(x, y, 3) : 0.f, out.at(x, y, 3)) << x;
            EXPECT_EQ(inside ? inDepth.at(x, y, 0) : 0.f, outDepth.at(x, y, 0)) << x;
            EXPECT_EQ(1.f, outFresh.at(x, y, 0));
            EXPECT_EQ(3.f, outFresh.at(x, y, 2));
        }
    }
}

TEST(ImageKernelBindingTest, SampleArgumentsAreCheckedAndDescribed)
{
    const std::vector<ImageKernelLayout> layouts { makeLayout({ rgba() }), makeLayout({ rgba() }) };
    EXPECT_TRUE(contains(compileError("@rgba = sample(2, @P);", layouts), "no input 2"));
    EXPECT_TRUE(contains(compileError("@rgba = sample(0, @P, \"soft\");", layouts), "unknown filter 'soft'"));
    EXPECT_NE("", compileError("@rgba = sample(0, \"\", @P);", layouts));
    EXPECT_NE("", compileError("@rgba = sample(@ix, @P);", layouts));
    EXPECT_NE("", compileError("@rgba = sample(1.5, @P);", layouts));
    EXPECT_NE("", compileError("@rgba = ch(\"gain\");", layouts));

    KernelProgram program;
    ASSERT_EQ("", compileError("@rgba = sample(1, \"depth\", @P, \"mitchell\") * @Frame;", layouts, &program));
    EXPECT_TRUE(imageKernelReadsTime(program));
    int samples = 0;
    for (const KernelInstruction& in : program.instructions) {
        const std::optional<ImageKernelSample> sample = imageKernelSample(program, in);
        if (!sample) {
            continue;
        }
        ++samples;
        EXPECT_EQ(1, sample->input);
        EXPECT_EQ("depth", sample->layer);
        EXPECT_TRUE(sample->filter == Resampler::eFilterMitchell);
        EXPECT_EQ(2u, sample->position);
    }
    EXPECT_EQ(1, samples);

    ASSERT_EQ("", compileError("@rgba = sample(0, @P);", layouts, &program));
    EXPECT_FALSE(imageKernelReadsTime(program));
}
