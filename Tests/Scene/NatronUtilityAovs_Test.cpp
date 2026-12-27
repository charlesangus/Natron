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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/Utility/Tracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityAovs.h"
#include "Engine/Nodes/Scene/Utility/UtilityCryptomatte.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityLight.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderPass.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"
#include "Engine/Nodes/Scene/Utility/WavefrontCpu.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Nodes/Scene/Utility/GpuTracer.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#include "Gpu/GpuTestDevice.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE
NATRON_NAMESPACE_USING

namespace {

// One world unit is one pixel: pixel p spans x from p - 8 to p - 7.
const int kSize = 16;
const double kHalfSize = 8.;
const double kCameraZ = 30.;
// The column the stripe at [0, 1) covers.
const int kStripeColumn = 8;

// A name each registry entry binds: the name itself, or one of its family for a pattern.
std::string
sampleName(const UtilityAovInfo& info)
{
    switch (info.pattern) {
    case UtilityAovPattern::Exact:
        return info.name;
    case UtilityAovPattern::AnySuffix:
        return info.name + "key";
    case UtilityAovPattern::TwoDigits:
        return info.name + "00";
    }

    return info.name;
}

TEST(NatronUtilityAovs, EveryRegisteredNameHasAValidDescriptor)
{
    const UtilityRenderDelegate delegate;
    const std::vector<UtilityAovInfo>& table = utilityAovTable();

    ASSERT_EQ(kUtilityAovCount, table.size());
    for (std::size_t index = 0; index < table.size(); ++index) {
        const UtilityAovInfo& info = table[index];
        const TfToken name(sampleName(info));
        const HdAovDescriptor descriptor = delegate.GetDefaultAovDescriptor(name);
        UtilityAov found = UtilityAov::Count;

        EXPECT_EQ(index, utilityAovIndex(info.aov)) << info.name;
        EXPECT_NE(HdFormatInvalid, descriptor.format) << name;
        EXPECT_FALSE(descriptor.clearValue.IsEmpty()) << name;
        EXPECT_EQ(info.descriptor.format, descriptor.format) << name;
        EXPECT_EQ(info.descriptor.clearValue, descriptor.clearValue) << name;
        EXPECT_TRUE(utilityAovFind(name, &found)) << name;
        EXPECT_EQ(info.aov, found) << name;
        EXPECT_GT(utilityAovPixelBytes(info.aov), 0u) << name;
    }
}

TEST(NatronUtilityAovs, PatternsMatchTheirWholeFamily)
{
    const UtilityRenderDelegate delegate;
    const char* names[] = { "lightgroup:key", "lightgroup:rim", "primvars:displayColor", "CryptoObject00", "CryptoMaterial01", "CryptoAsset12" };

    for (const char* name : names) {
        EXPECT_NE(HdFormatInvalid, delegate.GetDefaultAovDescriptor(TfToken(name)).format) << name;
    }
}

TEST(NatronUtilityAovs, AnUnknownNameHasAnInvalidDescriptor)
{
    const UtilityRenderDelegate delegate;
    const char* names[] = { "normal", "bogus", "", "lightgroup:", "primvars:", "CryptoObject", "CryptoObject0", "CryptoObjectAB", "CryptoObject000", "Color", "colour" };

    for (const char* name : names) {
        const HdAovDescriptor descriptor = delegate.GetDefaultAovDescriptor(TfToken(name));

        EXPECT_EQ(HdFormatInvalid, descriptor.format) << "'" << name << "'";
        EXPECT_FALSE(utilityAovFind(TfToken(name), nullptr)) << "'" << name << "'";
    }
}

TEST(NatronUtilityAovs, TheProducedAovsKeepTheirDescriptors)
{
    const UtilityRenderDelegate delegate;

    const HdAovDescriptor color = delegate.GetDefaultAovDescriptor(HdAovTokens->color);
    EXPECT_EQ(HdFormatFloat32Vec4, color.format);
    EXPECT_EQ(VtValue(GfVec4f(0.f)), color.clearValue);

    const HdAovDescriptor depth = delegate.GetDefaultAovDescriptor(HdAovTokens->depth);
    EXPECT_EQ(HdFormatFloat32, depth.format);
    EXPECT_EQ(VtValue(1.f), depth.clearValue);

    for (const TfToken& name : { HdAovTokens->primId, HdAovTokens->instanceId }) {
        const HdAovDescriptor ids = delegate.GetDefaultAovDescriptor(name);

        EXPECT_EQ(HdFormatInt32, ids.format) << name;
        EXPECT_EQ(VtValue(-1), ids.clearValue) << name;
    }
}

TEST(NatronUtilityAovs, OnlyThePickAovsTakePickPlanes)
{
    const UtilityPickLayout colorOnly = UtilityPickLayout::of(utilityAovBit(UtilityAov::Color));

    EXPECT_TRUE(colorOnly.empty());
    EXPECT_EQ(0u, colorOnly.planes);
    EXPECT_FALSE(colorOnly.has(UtilityPickAov::Depth));
    EXPECT_FALSE(colorOnly.has(UtilityPickAov::PrimId));
    EXPECT_FALSE(colorOnly.has(UtilityPickAov::InstanceId));
    EXPECT_TRUE(UtilityPickLayout::of(utilityAovBit(UtilityAov::P) | utilityAovBit(UtilityAov::N)).empty());

    const UtilityPickLayout depth = UtilityPickLayout::of(utilityAovBit(UtilityAov::Color) | utilityAovBit(UtilityAov::Depth));

    EXPECT_EQ(3u, depth.planes);
    EXPECT_EQ(2u, depth.plane[static_cast<std::size_t>(UtilityPickAov::Depth)]);
    EXPECT_FALSE(depth.has(UtilityPickAov::PrimId));

    // A prim id is resolved with its instance, so it brings the instance ids along.
    const UtilityPickLayout primIds = UtilityPickLayout::of(utilityAovBit(UtilityAov::PrimId));

    EXPECT_EQ(4u, primIds.planes);
    EXPECT_TRUE(primIds.has(UtilityPickAov::PrimId));
    EXPECT_TRUE(primIds.has(UtilityPickAov::InstanceId));
    EXPECT_FALSE(primIds.has(UtilityPickAov::Depth));

    const UtilityPickLayout all = UtilityPickLayout::of(~UtilityAovMask(0));

    EXPECT_EQ(5u, all.planes);
}

GfFrustum
orthographicCamera()
{
    GfFrustum camera;

    camera.SetOrthographic(-kHalfSize, kHalfSize, -kHalfSize, kHalfSize, 1., 100.);
    camera.SetPosition(GfVec3d(0., 0., kCameraZ));

    return camera;
}

// A stripe one pixel wide, covering [0, 1) along x and the frame along y.
void
addStripe(UtilityScene& scene)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/stripe"), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(0.f, -50.f, 0.f), GfVec3f(1.f, -50.f, 0.f), GfVec3f(1.f, 50.f, 0.f), GfVec3f(0.f, 50.f, 0.f) }, VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 0.5f, 0.25f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });
}

// A stripe one pixel wide like addStripe()'s, covering [x, x + 1) along x.
UtilityScene::GeometryId
addStripeAt(UtilityScene& scene,
            const std::string& path,
            int primId,
            float x)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath(path), primId);

    scene.setTopology(id, VtVec3fArray { GfVec3f(x, -50.f, 0.f), GfVec3f(x + 1.f, -50.f, 0.f), GfVec3f(x + 1.f, 50.f, 0.f), GfVec3f(x, 50.f, 0.f) }, VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 0.5f, 0.25f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });

    return id;
}

// A rectangle covering [x0, x1) along x and the frame along y.
void
addSpan(UtilityScene& scene,
        const std::string& path,
        float x0,
        float x1)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath(path), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(x0, -50.f, 0.f), GfVec3f(x1, -50.f, 0.f), GfVec3f(x1, 50.f, 0.f), GfVec3f(x0, 50.f, 0.f) }, VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 0.5f, 0.25f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });
}

// The bits of a Cryptomatte id, which a layer stores as a float.
std::uint32_t
idBits(float id)
{
    std::uint32_t bits;

    std::memcpy(&bits, &id, sizeof(bits));

    return bits;
}

// A block eight pixels wide, covering [-4, 4) along x and the frame along y, that moves 10 pixels a frame
// to the right by its transform.
void
addMovingBlock(UtilityScene& scene)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/block"), 1);
    std::shared_ptr<UtilityScene::TransformMotion> motion = std::make_shared<UtilityScene::TransformMotion>();

    scene.setTopology(id, VtVec3fArray { GfVec3f(-4.f, -50.f, 0.f), GfVec3f(4.f, -50.f, 0.f), GfVec3f(4.f, 50.f, 0.f), GfVec3f(-4.f, 50.f, 0.f) }, VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 0.5f, 0.25f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    motion->times = { -1., 1. };
    motion->transforms = { { GfMatrix4d(1.).SetTranslate(GfVec3d(-10., 0., 0.)) }, { GfMatrix4d(1.).SetTranslate(GfVec3d(10., 0., 0.)) } };
    scene.setTransformMotion(id, motion);
}

// A unit sphere wound outward with its own normals at its points, drawn scaled to radius.
void
addSphere(UtilityScene& scene,
          double radius)
{
    const int rows = 48;
    const int columns = 96;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/sphere"), 1);
    VtVec3fArray points;
    VtVec3iArray triangles;

    for (int row = 0; row <= rows; ++row) {
        const double theta = M_PI * row / rows;

        for (int column = 0; column <= columns; ++column) {
            const double phi = 2. * M_PI * column / columns;

            points.push_back(GfVec3f(static_cast<float>(std::sin(theta) * std::sin(phi)), static_cast<float>(std::cos(theta)), static_cast<float>(std::sin(theta) * std::cos(phi))));
        }
    }
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            const int a = row * (columns + 1) + column;
            const int b = a + columns + 1;
            const int c = b + 1;
            const int d = a + 1;

            // The triangles that would meet at a pole have no area.
            if (row < rows - 1) {
                triangles.push_back(GfVec3i(a, b, c));
            }
            if (row > 0) {
                triangles.push_back(GfVec3i(a, c, d));
            }
        }
    }
    scene.setTopology(id, points, triangles);
    scene.setNormals(id, UtilityScene::eColorBindingVertex, points);
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(0.5f, 0.5f, 0.5f, 1.f) });
    scene.setInstances(id, { GfMatrix4d().SetScale(radius) });
}

// A rectangle facing the camera at depth z, spanning [x0, x1) along x and the frame along y.
void
addCard(UtilityScene& scene,
        const std::string& name,
        int primId,
        float x0,
        float x1,
        float z,
        const UtilityMaterialDesc& material)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/" + name), primId);
    const std::string materialPath = "/Materials/" + name;

    scene.setMaterial(SdfPath(materialPath), std::make_shared<const UtilityMaterialDesc>(material));
    scene.setTopology(id, VtVec3fArray { GfVec3f(x0, -50.f, z), GfVec3f(x1, -50.f, z), GfVec3f(x1, 50.f, z), GfVec3f(x0, 50.f, z) }, VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    scene.setMaterialId(id, SdfPath(materialPath));
}

// A sun turned by degrees about axis from shining straight down -z.
void
addSun(UtilityScene& scene,
       const std::string& name,
       const GfVec3d& axis,
       double degrees,
       const GfVec3f& emission,
       const std::string& group)
{
    UtilityLightDesc sun;

    sun.type = UtilityLightDesc::eTypeDistant;
    sun.transform.SetRotate(GfRotation(axis, degrees));
    sun.angleDegrees = 0.f;
    sun.emission = emission;
    sun.lightGroup = TfToken(group);
    scene.setLight(SdfPath("/" + name), std::make_shared<const UtilityLightDesc>(sun));
}

// Expects the planes, filtered sums of the same samples, to add up to the colour at every pixel.
void
expectSumsToColor(const std::vector<GfVec4f>& color,
                  const std::vector<std::vector<GfVec3f>>& parts)
{
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * kSize + x;

            for (int c = 0; c < 3; ++c) {
                float sum = 0.f;

                for (const std::vector<GfVec3f>& part : parts) {
                    sum += part[at][c];
                }
                EXPECT_NEAR(color[at][c], sum, 1e-4f * std::max(1.f, std::abs(color[at][c]))) << "pixel " << x << ", " << y << ", channel " << c;
            }
        }
    }
}

float
total(const std::vector<GfVec3f>& plane)
{
    float sum = 0.f;

    for (const GfVec3f& pixel : plane) {
        sum += pixel[0] + pixel[1] + pixel[2];
    }

    return sum;
}

WavefrontFrame
makeFrame()
{
    const GfFrustum camera = orthographicCamera();
    WavefrontFrame frame;

    frame.worldToView = camera.ComputeViewMatrix();
    frame.projection = camera.ComputeProjectionMatrix();
    frame.window.width = kSize;
    frame.window.height = kSize;
    frame.sampling.samplesPerSide = 2;
    frame.sampling.filter = eKernelPixelFilterBox;
    frame.sampling.filterWidth = 1.f;
    frame.sampling.seed = 7;
    frame.maxRayDepth = 0;

    return frame;
}

// The buffers of one frame, bound as a render pass binds them, each cleared to its registry clear value.
class Bound {
public:
    void bind(const std::string& name)
    {
        const TfToken token(name);
        const HdAovDescriptor descriptor = utilityAovDescriptor(token);
        std::unique_ptr<UtilityRenderBuffer> buffer(new UtilityRenderBuffer(SdfPath("/aov" + std::to_string(_buffers.size()))));
        HdRenderPassAovBinding binding;

        EXPECT_TRUE(buffer->Allocate(GfVec3i(kSize, kSize, 1), descriptor.format, false)) << name;
        buffer->clear(descriptor.clearValue, true);
        binding.aovName = token;
        binding.renderBuffer = buffer.get();
        binding.clearValue = descriptor.clearValue;
        _bindings.push_back(binding);
        _buffers.push_back(std::move(buffer));
    }

    const HdRenderPassAovBindingVector& bindings() const
    {
        return _bindings;
    }

    // The pixels of the index-th buffer bound, as the last publish left them.
    template <typename T>
    std::vector<T> pixels(std::size_t index) const
    {
        UtilityRenderBuffer& buffer = *_buffers[index];
        const T* mapped = static_cast<const T*>(buffer.Map());
        std::vector<T> out;

        if (mapped) {
            out.assign(mapped, mapped + kSize * kSize);
        }
        buffer.Unmap();
        EXPECT_EQ(static_cast<std::size_t>(kSize * kSize), out.size());

        return out;
    }

private:
    HdRenderPassAovBindingVector _bindings;
    std::vector<std::unique_ptr<UtilityRenderBuffer>> _buffers;
};

enum class Backend {
    Cpu,
    // The colour comes back to the host in tiles: two buffers bound under it keep it off the device.
    GpuTiles,
    GpuFilm,
};

void
PrintTo(Backend backend,
        std::ostream* os)
{
    *os << (backend == Backend::Cpu ? "Cpu" : (backend == Backend::GpuTiles ? "GpuTiles" : "GpuFilm"));
}

class NatronUtilityAovFilm : public ::testing::TestWithParam<Backend> {
protected:
    void SetUp() OVERRIDE
    {
        _cpu.reset(new WavefrontCpu());
        if (GetParam() == Backend::Cpu) {
            _available = true;

            return;
        }
#ifdef NATRON_HAVE_GPU
        const gpu::GpuStatus s = gputest::createDevice(_device);

        GPUTEST_DEVICE_OR_SKIP(s.ok(), s.message);

        const std::string missing = GpuTracer::missingRayQuerySupport(*_device);

        if (!missing.empty()) {
            GPUTEST_SKIP() << missing;
        }
        _registry.reset(new gpu::GpuKernelRegistry(*_device));
        _pool.reset(new gpu::GpuBufferPool(*_device));
        // A device film without a runtime hold counts as released, so nothing could stay on the GPU.
        _gpu.reset(new WavefrontGpu(*_registry, *_pool, std::make_shared<int>(0)));
        _available = true;
#else
        std::printf("[  SKIPPED ] Natron was built without the Vulkan backend, so there is no GPU executor\n");
#endif
    }

    void TearDown() OVERRIDE
    {
#ifdef NATRON_HAVE_GPU
        _gpu.reset();
        if (_device) {
            EXPECT_TRUE(WavefrontGpu::waitForWarmUps(*_device, std::chrono::milliseconds(60000)));
            _device->waitIdle();
        }
        _pool.reset();
        _registry.reset();
        _device.reset();
        _check.expectClean("the test");
#endif
    }

    bool available() const
    {
        return _available;
    }

    // Binds the colour, twice for GpuTiles.
    void bindColor(Bound& bound) const
    {
        bound.bind("color");
        if (GetParam() == Backend::GpuTiles) {
            bound.bind("color");
        }
    }

    std::size_t colorBuffers() const
    {
        return (GetParam() == Backend::GpuTiles) ? 2 : 1;
    }

    void draw(const UtilityScene& scene,
              UtilityAovFilm& film,
              const WavefrontMotion& motion = WavefrontMotion(),
              const WavefrontFrame& frame = makeFrame())
    {
        const std::atomic<bool> stop(false);
        WavefrontExecutor* executor = executorFor();

        if (!executor) {
            ADD_FAILURE() << "no executor";

            return;
        }
        EXPECT_TRUE(wavefrontDrawSamples(*executor, scene.snapshot(), frame, motion, film, stop, 2, std::function<void(std::size_t)>()));
    }

private:
    WavefrontExecutor* executorFor()
    {
        if (!_available) {
            return nullptr;
        }
        if (GetParam() == Backend::Cpu) {
            return _cpu.get();
        }
#ifdef NATRON_HAVE_GPU
        return _gpu.get();
#else
        return nullptr;
#endif
    }

    bool _available = false;
    std::unique_ptr<WavefrontCpu> _cpu;
#ifdef NATRON_HAVE_GPU
    gputest::ValidationCheck _check;
    std::unique_ptr<gpu::GpuDevice> _device;
    std::unique_ptr<gpu::GpuKernelRegistry> _registry;
    std::unique_ptr<gpu::GpuBufferPool> _pool;
    std::unique_ptr<WavefrontGpu> _gpu;
#endif
};

class NatronUtilityAovFilmPart1 : public NatronUtilityAovFilm { };
class NatronUtilityAovFilmPart2 : public NatronUtilityAovFilm { };
class NatronUtilityAovFilmPart3 : public NatronUtilityAovFilm { };

TEST_P(NatronUtilityAovFilmPart1, AColourOnlyFrameAsksForNoDataAovsAndKeepsNoPicks)
{
    if (!available()) {
        return;
    }
    UtilityScene scene;
    Bound bound;

    addStripe(scene);
    bindColor(bound);

    UtilityAovFilm film(bound.bindings(), false);

    EXPECT_EQ(utilityAovBit(UtilityAov::Color), film.aovs().mask);
    EXPECT_TRUE(film.deviceAovs() == nullptr);

    draw(scene, film);
    for (std::size_t buffer = 0; buffer < colorBuffers(); ++buffer) {
        const std::vector<GfVec4f> color = bound.pixels<GfVec4f>(buffer);

        ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), color.size());
        for (int y = 0; y < kSize; ++y) {
            for (int x = 0; x < kSize; ++x) {
                const GfVec4f& pixel = color[static_cast<std::size_t>(y) * kSize + x];

                EXPECT_NEAR((x == kStripeColumn) ? 1.f : 0.f, pixel[3], 1e-5f) << "pixel " << x << ", " << y;
            }
        }
    }
}

TEST_P(NatronUtilityAovFilmPart2, UnboundAovsCostNothingAndACryptomatteLevelAddsOneFloatARay)
{
    if (!available()) {
        return;
    }
    UtilityScene scene;

    addStripe(scene);

    Bound four;

    bindColor(four);
    four.bind("depth");
    four.bind("primId");
    four.bind("instanceId");

    Bound more;

    bindColor(more);
    more.bind("depth");
    more.bind("primId");
    more.bind("instanceId");
    more.bind("CryptoObject00");

    UtilityAovFilm fourFilm(four.bindings(), false);
    UtilityAovFilm moreFilm(more.bindings(), false);

    EXPECT_EQ(0u, wavefrontDataAovs(fourFilm.aovs()));
    EXPECT_EQ(0u, wavefrontAovFloats(fourFilm.aovs()));
    EXPECT_TRUE(moreFilm.aovs().has(UtilityAov::CryptoObject));
    EXPECT_FALSE(moreFilm.aovs().has(UtilityAov::N));
    EXPECT_EQ(1u, wavefrontAovFloats(moreFilm.aovs()));
    draw(scene, fourFilm);
    draw(scene, moreFilm);

    const std::size_t depth = colorBuffers();
    const std::size_t primId = depth + 1;
    const std::size_t instanceId = depth + 2;
    const std::vector<GfVec4f> colorFour = four.pixels<GfVec4f>(0);
    const std::vector<GfVec4f> colorMore = more.pixels<GfVec4f>(0);
    const std::vector<float> depthFour = four.pixels<float>(depth);
    const std::vector<float> depthMore = more.pixels<float>(depth);
    const std::vector<std::int32_t> primFour = four.pixels<std::int32_t>(primId);
    const std::vector<std::int32_t> primMore = more.pixels<std::int32_t>(primId);
    const std::vector<std::int32_t> instanceFour = four.pixels<std::int32_t>(instanceId);
    const std::vector<std::int32_t> instanceMore = more.pixels<std::int32_t>(instanceId);
    const std::vector<GfVec4f> crypto = more.pixels<GfVec4f>(instanceId + 1);
    const std::uint32_t stripe = utilityCryptomatteHash("/stripe");

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), colorMore.size());
    ASSERT_EQ(colorFour.size(), colorMore.size());
    ASSERT_EQ(depthFour.size(), depthMore.size());
    ASSERT_EQ(primFour.size(), primMore.size());
    ASSERT_EQ(instanceFour.size(), instanceMore.size());
    ASSERT_EQ(colorMore.size(), crypto.size());
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * kSize + x;
            const bool hit = x == kStripeColumn;

            for (int c = 0; c < 4; ++c) {
                EXPECT_EQ(colorFour[at][c], colorMore[at][c]) << "pixel " << x << ", " << y;
            }
            EXPECT_EQ(depthFour[at], depthMore[at]) << "pixel " << x << ", " << y;
            EXPECT_EQ(primFour[at], primMore[at]) << "pixel " << x << ", " << y;
            EXPECT_EQ(instanceFour[at], instanceMore[at]) << "pixel " << x << ", " << y;
            if (hit) {
                EXPECT_LT(depthMore[at], 1.f) << "pixel " << x << ", " << y;
                EXPECT_GE(primMore[at], 0) << "pixel " << x << ", " << y;
                EXPECT_GE(instanceMore[at], 0) << "pixel " << x << ", " << y;
                EXPECT_EQ(stripe, idBits(crypto[at][0])) << "pixel " << x << ", " << y;
                EXPECT_NEAR(1.f, crypto[at][1], 1e-6f) << "pixel " << x << ", " << y;
                EXPECT_EQ(0.f, crypto[at][2]) << "pixel " << x << ", " << y;
                EXPECT_EQ(0.f, crypto[at][3]) << "pixel " << x << ", " << y;
            } else {
                EXPECT_EQ(1.f, depthMore[at]) << "pixel " << x << ", " << y;
                EXPECT_EQ(-1, primMore[at]) << "pixel " << x << ", " << y;
                EXPECT_EQ(-1, instanceMore[at]) << "pixel " << x << ", " << y;
                EXPECT_EQ(GfVec4f(0.f), crypto[at]) << "pixel " << x << ", " << y;
            }
        }
    }
}

TEST_P(NatronUtilityAovFilmPart1, TwoPrimsHalfCoveringAPixelTakeTwoRanksOfHalfItsCoverage)
{
    if (!available()) {
        return;
    }
    UtilityScene scene;
    Bound bound;

    addSpan(scene, "/left", 0.f, 0.5f);
    addSpan(scene, "/right", 0.5f, 1.f);
    bindColor(bound);
    bound.bind("CryptoObject00");
    bound.bind("CryptoObject01");

    UtilityAovFilm film(bound.bindings(), false);
    WavefrontFrame frame = makeFrame();

    frame.sampling.samplesPerSide = 8;
    draw(scene, film, WavefrontMotion(), frame);

    const std::vector<GfVec4f> ranks = bound.pixels<GfVec4f>(colorBuffers());
    const std::vector<GfVec4f> deeper = bound.pixels<GfVec4f>(colorBuffers() + 1);
    const std::uint32_t left = utilityCryptomatteHash("/left");
    const std::uint32_t right = utilityCryptomatteHash("/right");

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), ranks.size());
    ASSERT_EQ(ranks.size(), deeper.size());
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * kSize + x;
            const GfVec4f& pixel = ranks[at];

            EXPECT_EQ(GfVec4f(0.f), deeper[at]) << "pixel " << x << ", " << y;
            if (x != kStripeColumn) {
                EXPECT_EQ(GfVec4f(0.f), pixel) << "pixel " << x << ", " << y;
                continue;
            }

            const std::uint32_t first = idBits(pixel[0]);
            const std::uint32_t second = idBits(pixel[2]);

            EXPECT_TRUE((first == left && second == right) || (first == right && second == left)) << "pixel " << x << ", " << y;
            EXPECT_NEAR(0.5f, pixel[1], 0.07f) << "pixel " << x << ", " << y;
            EXPECT_NEAR(0.5f, pixel[3], 0.07f) << "pixel " << x << ", " << y;
            EXPECT_GE(pixel[1], pixel[3]) << "pixel " << x << ", " << y;
            EXPECT_NEAR(1.f, pixel[1] + pixel[3], 1e-5f) << "pixel " << x << ", " << y;
        }
    }
}

TEST_P(NatronUtilityAovFilmPart2, MoreIdsThanTheDepthKeepTheSixCoveringTheMost)
{
    if (!available()) {
        return;
    }
    UtilityScene scene;
    Bound bound;
    // Widths in 32nds of the pixel, which the samples' 32 columns cover exactly; the last two fall past the depth.
    const int widths[] = { 9, 7, 5, 4, 3, 2, 1, 1 };
    const std::size_t count = sizeof(widths) / sizeof(widths[0]);
    std::vector<std::uint32_t> ids;
    int start = 0;

    for (std::size_t i = 0; i < count; ++i) {
        const std::string path = "/span" + std::to_string(i);

        addSpan(scene, path, start / 32.f, (start + widths[i]) / 32.f);
        ids.push_back(utilityCryptomatteHash(path));
        start += widths[i];
    }
    ASSERT_EQ(32, start);
    bindColor(bound);
    for (const char* name : { "CryptoObject00", "CryptoObject01", "CryptoObject02", "CryptoObject03" }) {
        bound.bind(name);
    }

    UtilityAovFilm film(bound.bindings(), false);
    WavefrontFrame frame = makeFrame();

    frame.sampling.samplesPerSide = 32;
    draw(scene, film, WavefrontMotion(), frame);

    std::vector<std::vector<GfVec4f>> layers;

    for (std::size_t layer = 0; layer < 4; ++layer) {
        layers.push_back(bound.pixels<GfVec4f>(colorBuffers() + layer));
        ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), layers.back().size());
    }
    for (int y = 0; y < kSize; ++y) {
        const std::size_t at = static_cast<std::size_t>(y) * kSize + kStripeColumn;

        for (std::size_t layer = 0; layer < layers.size(); ++layer) {
            const GfVec4f& pixel = layers[layer][at];

            for (std::size_t pair = 0; pair < 2; ++pair) {
                const std::size_t rank = 2 * layer + pair;

                if (rank < kWavefrontDefaultCryptomatteDepth) {
                    EXPECT_EQ(ids[rank], idBits(pixel[2 * pair])) << "rank " << rank << " row " << y;
                    EXPECT_NEAR(widths[rank] / 32.f, pixel[2 * pair + 1], 0.02f) << "rank " << rank << " row " << y;
                } else {
                    EXPECT_EQ(0.f, pixel[2 * pair]) << "rank " << rank << " row " << y;
                    EXPECT_EQ(0.f, pixel[2 * pair + 1]) << "rank " << rank << " row " << y;
                }
            }
        }
    }
}

TEST_P(NatronUtilityAovFilmPart1, PositionsAndNormalsOnASphereMatchTheSphere)
{
    if (!available()) {
        return;
    }
    const double radius = 6.;
    UtilityScene scene;
    Bound bound;

    addSphere(scene, radius);
    bindColor(bound);

    const std::size_t first = colorBuffers();

    bound.bind("P");
    bound.bind("N");
    bound.bind("Ng");
    bound.bind("Peye");
    bound.bind("Neye");
    bound.bind("Zlinear");
    bound.bind("Zdistance");
    bound.bind("coverage");

    UtilityAovFilm film(bound.bindings(), false);

    draw(scene, film);

    const std::vector<GfVec3f> p = bound.pixels<GfVec3f>(first);
    const std::vector<GfVec3f> n = bound.pixels<GfVec3f>(first + 1);
    const std::vector<GfVec3f> ng = bound.pixels<GfVec3f>(first + 2);
    const std::vector<GfVec3f> peye = bound.pixels<GfVec3f>(first + 3);
    const std::vector<GfVec3f> neye = bound.pixels<GfVec3f>(first + 4);
    const std::vector<float> zlinear = bound.pixels<float>(first + 5);
    const std::vector<float> zdistance = bound.pixels<float>(first + 6);
    const std::vector<float> coverage = bound.pixels<float>(first + 7);
    int covered = 0;

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), coverage.size());
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * kSize + x;

            if (coverage[at] == 0.f) {
                EXPECT_EQ(GfVec3f(0.f), p[at]) << "pixel " << x << ", " << y;
                EXPECT_EQ(std::numeric_limits<float>::infinity(), zlinear[at]) << "pixel " << x << ", " << y;
                continue;
            }
            // The closest-sample AOVs take the pixel's heaviest sample, the first of the box filter's equal ones,
            // which can miss where the sphere covers only part of the pixel.
            if (zlinear[at] == std::numeric_limits<float>::infinity()) {
                EXPECT_LT(coverage[at], 1.f) << "pixel " << x << ", " << y;
                EXPECT_EQ(GfVec3f(0.f), p[at]) << "pixel " << x << ", " << y;
                EXPECT_EQ(GfVec3f(0.f), peye[at]) << "pixel " << x << ", " << y;
                EXPECT_EQ(std::numeric_limits<float>::infinity(), zdistance[at]) << "pixel " << x << ", " << y;
                continue;
            }
            // The closest-sample AOVs all take the same sample.
            const GfVec3f& position = p[at];
            const float length = position.GetLength();

            EXPECT_NEAR(radius, length, 0.02) << "pixel " << x << ", " << y;
            EXPECT_GT(position[2], 0.f) << "pixel " << x << ", " << y;
            EXPECT_NEAR(x - kHalfSize + 0.5, position[0], 0.5 + 1e-3) << "pixel " << x << ", " << y;
            EXPECT_NEAR(kCameraZ - position[2], zlinear[at], 1e-3) << "pixel " << x << ", " << y;
            EXPECT_NEAR((position - GfVec3f(0.f, 0.f, static_cast<float>(kCameraZ))).GetLength(), zdistance[at], 1e-3) << "pixel " << x << ", " << y;
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(position[c] - (c == 2 ? kCameraZ : 0.), peye[at][c], 1e-3) << "pixel " << x << ", " << y;
            }
            if (coverage[at] < 1.f - 1e-5f) {
                continue;
            }
            ++covered;

            // The filtered normals average the pixel's samples, which are within a pixel of the closest. A pixel's
            // step across the sphere turns its normal by about 1 / (radius * nz), which grows toward the silhouette.
            const GfVec3f analytic = position / length;
            const float spread = static_cast<float>(std::cos(std::min(M_PI / 2., 1. / (radius * analytic[2]))));

            EXPECT_GT(GfDot(n[at].GetNormalized(), analytic), spread) << "pixel " << x << ", " << y;
            EXPECT_GT(GfDot(ng[at].GetNormalized(), analytic), spread) << "pixel " << x << ", " << y;
            EXPECT_NEAR(1.f, n[at].GetLength(), 0.02f) << "pixel " << x << ", " << y;
            // The camera only moves back along z, so the view keeps the world's directions.
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(n[at].GetNormalized()[c], neye[at][c], 0.02f) << "pixel " << x << ", " << y;
            }
        }
    }
    EXPECT_GT(covered, 60);
}

TEST_P(NatronUtilityAovFilmPart3, APrimvarAovShowsTheAuthoredValueAndZeroWhereAPrimHasNone)
{
    if (!available()) {
        return;
    }
    const int withColumn = kStripeColumn;
    const int withoutColumn = kStripeColumn + 3;
    const GfVec3f authored(0.25f, 0.5f, 0.75f);
    UtilityScene scene;
    Bound bound;

    const UtilityScene::GeometryId with = addStripeAt(scene, "/with", 1, static_cast<float>(withColumn - kHalfSize));

    addStripeAt(scene, "/without", 2, static_cast<float>(withoutColumn - kHalfSize));
    scene.setAovPrimvar(with, true, UtilityScene::eColorBindingConstant, VtVec3fArray { authored });
    bindColor(bound);

    const std::size_t first = colorBuffers();

    bound.bind("primvars:mask");
    bound.bind("coverage");

    UtilityAovFilm film(bound.bindings(), false);

    EXPECT_TRUE(film.aovs().has(UtilityAov::Primvar));
    draw(scene, film);

    const std::vector<GfVec3f> primvar = bound.pixels<GfVec3f>(first);
    const std::vector<float> coverage = bound.pixels<float>(first + 1);

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), primvar.size());
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * kSize + x;
            const bool hit = x == withColumn || x == withoutColumn;

            EXPECT_NEAR(hit ? 1.f : 0.f, coverage[at], 1e-5f) << "pixel " << x << ", " << y;
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(x == withColumn ? authored[c] : 0.f, primvar[at][c], 1e-5f) << "pixel " << x << ", " << y;
            }
        }
    }
}

TEST_P(NatronUtilityAovFilmPart3, AMissLeavesTheDataAovsTheirClearValues)
{
    if (!available()) {
        return;
    }
    UtilityScene scene;
    Bound bound;

    addStripe(scene);
    bindColor(bound);

    const std::size_t first = colorBuffers();
    const char* const vectors[] = { "P", "Peye", "N", "Ng", "Neye", "albedo", "primvars:mask" };
    const char* const depths[] = { "Zlinear", "Zdistance" };
    const char* const pairs[] = { "uv", "st", "motionFwd", "motionBwd" };

    for (const char* name : vectors) {
        bound.bind(name);
    }
    for (const char* name : depths) {
        bound.bind(name);
    }
    for (const char* name : pairs) {
        bound.bind(name);
    }
    bound.bind("coverage");

    UtilityAovFilm film(bound.bindings(), false);

    draw(scene, film);

    std::size_t index = first;
    std::vector<std::vector<GfVec3f>> vectorPixels;
    std::vector<std::vector<float>> depthPixels;
    std::vector<std::vector<GfVec2f>> pairPixels;

    for (std::size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); ++i) {
        vectorPixels.push_back(bound.pixels<GfVec3f>(index++));
    }
    for (std::size_t i = 0; i < sizeof(depths) / sizeof(depths[0]); ++i) {
        depthPixels.push_back(bound.pixels<float>(index++));
    }
    for (std::size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); ++i) {
        pairPixels.push_back(bound.pixels<GfVec2f>(index++));
    }

    const std::vector<float> coverage = bound.pixels<float>(index);

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), coverage.size());
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * kSize + x;

            if (x == kStripeColumn) {
                EXPECT_NEAR(1.f, coverage[at], 1e-5f) << "pixel " << x << ", " << y;
                EXPECT_NEAR(kCameraZ, depthPixels[0][at], 1e-3) << "pixel " << x << ", " << y;
                continue;
            }
            EXPECT_EQ(0.f, coverage[at]) << "pixel " << x << ", " << y;
            for (std::size_t i = 0; i < vectorPixels.size(); ++i) {
                EXPECT_EQ(GfVec3f(0.f), vectorPixels[i][at]) << vectors[i] << " at pixel " << x << ", " << y;
            }
            for (std::size_t i = 0; i < depthPixels.size(); ++i) {
                EXPECT_EQ(std::numeric_limits<float>::infinity(), depthPixels[i][at]) << depths[i] << " at pixel " << x << ", " << y;
            }
            for (std::size_t i = 0; i < pairPixels.size(); ++i) {
                EXPECT_EQ(GfVec2f(0.f), pairPixels[i][at]) << pairs[i] << " at pixel " << x << ", " << y;
            }
        }
    }
}

// Over a shutter of 0.2 frames the block moves 2 pixels, so columns 5 to 10 see it all the time and
// columns 0 to 2 and 13 to 15 never do.
bool
blockAlwaysCovers(int x)
{
    return x >= 5 && x <= 10;
}

bool
blockNeverCovers(int x)
{
    return x <= 2 || x >= 13;
}

TEST_P(NatronUtilityAovFilmPart1, ABlockMovingTenPixelsAFrameHasMotionVectorsOfTenPixels)
{
    if (!available()) {
        return;
    }
    UtilityScene scene;
    Bound bound;
    WavefrontMotion motion;

    addMovingBlock(scene);
    bindColor(bound);
    bound.bind("motionFwd");
    bound.bind("motionBwd");
    motion.open = -0.1;
    motion.close = 0.1;

    UtilityAovFilm film(bound.bindings(), false);

    draw(scene, film, motion);

    const std::vector<GfVec2f> forward = bound.pixels<GfVec2f>(colorBuffers());
    const std::vector<GfVec2f> backward = bound.pixels<GfVec2f>(colorBuffers() + 1);

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), forward.size());
    ASSERT_EQ(forward.size(), backward.size());
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * kSize + x;

            if (blockAlwaysCovers(x)) {
                EXPECT_NEAR(10.f, forward[at][0], 1e-2f) << "pixel " << x << ", " << y;
                EXPECT_NEAR(0.f, forward[at][1], 1e-2f) << "pixel " << x << ", " << y;
                EXPECT_NEAR(-10.f, backward[at][0], 1e-2f) << "pixel " << x << ", " << y;
                EXPECT_NEAR(0.f, backward[at][1], 1e-2f) << "pixel " << x << ", " << y;
            } else if (blockNeverCovers(x)) {
                EXPECT_EQ(GfVec2f(0.f), forward[at]) << "pixel " << x << ", " << y;
                EXPECT_EQ(GfVec2f(0.f), backward[at]) << "pixel " << x << ", " << y;
            }
        }
    }
}

TEST_P(NatronUtilityAovFilmPart2, AClosedShutterGivesZeroMotionVectors)
{
    if (!available()) {
        return;
    }
    UtilityScene scene;
    Bound bound;

    addMovingBlock(scene);
    bindColor(bound);
    bound.bind("motionFwd");
    bound.bind("motionBwd");
    bound.bind("coverage");

    UtilityAovFilm film(bound.bindings(), false);

    draw(scene, film, WavefrontMotion());

    const std::vector<GfVec2f> forward = bound.pixels<GfVec2f>(colorBuffers());
    const std::vector<GfVec2f> backward = bound.pixels<GfVec2f>(colorBuffers() + 1);
    const std::vector<float> coverage = bound.pixels<float>(colorBuffers() + 2);

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), forward.size());
    ASSERT_EQ(forward.size(), backward.size());
    ASSERT_EQ(forward.size(), coverage.size());
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * kSize + x;

            // The block is hit, and its vectors are zero rather than missing.
            EXPECT_NEAR((x >= 4 && x < 12) ? 1.f : 0.f, coverage[at], 1e-5f) << "pixel " << x << ", " << y;
            EXPECT_EQ(GfVec2f(0.f), forward[at]) << "pixel " << x << ", " << y;
            EXPECT_EQ(GfVec2f(0.f), backward[at]) << "pixel " << x << ", " << y;
        }
    }
}

TEST_P(NatronUtilityAovFilmPart2, TheLightingLobesSumToTheColour)
{
    if (!available()) {
        return;
    }
    UtilityScene scene;
    UtilityMaterialDesc floor;
    UtilityMaterialDesc glow;
    UtilityMaterialDesc glass;
    UtilityLightDesc dome;

    floor.diffuseColor = GfVec3f(0.6f, 0.5f, 0.4f);
    floor.metallic = 0.4f;
    floor.roughness = 0.3f;
    glow.diffuseColor = GfVec3f(0.f);
    glow.emissiveColor = GfVec3f(0.5f, 1.f, 0.25f);
    glass.diffuseColor = GfVec3f(1.f);
    glass.opacity = 0.f;
    glass.roughness = 0.f;
    glass.ior = 1.5f;
    // The floor leaves the right of the frame to the dome, which the floor's reflections see too.
    addCard(scene, "Floor", 1, -8.f, 4.f, 0.f, floor);
    addCard(scene, "Glow", 2, -6.f, -5.f, 0.5f, glow);
    addCard(scene, "Glass", 3, -3.f, -1.f, 5.f, glass);
    addSun(scene, "Sun", GfVec3d(0., 1., 0.), 30., GfVec3f(2.f), "");
    dome.type = UtilityLightDesc::eTypeDome;
    dome.emission = GfVec3f(0.25f, 0.5f, 0.75f);
    scene.setLight(SdfPath("/Dome"), std::make_shared<const UtilityLightDesc>(dome));

    Bound bound;

    bindColor(bound);

    const std::size_t first = colorBuffers();

    bound.bind("diffuse");
    bound.bind("specular");
    bound.bind("reflection");
    bound.bind("refraction");
    bound.bind("emission");
    bound.bind("shadow");

    UtilityAovFilm film(bound.bindings(), false);
    WavefrontFrame frame = makeFrame();

    frame.maxRayDepth = 4;
    frame.reflectionDepth = 1;
    frame.refractionDepth = 2;
    draw(scene, film, WavefrontMotion(), frame);

    const std::vector<GfVec4f> color = bound.pixels<GfVec4f>(0);
    std::vector<std::vector<GfVec3f>> lobes;

    for (std::size_t lobe = 0; lobe < 5; ++lobe) {
        lobes.push_back(bound.pixels<GfVec3f>(first + lobe));
        ASSERT_EQ(color.size(), lobes.back().size());
    }

    const std::vector<GfVec3f> shadow = bound.pixels<GfVec3f>(first + 5);

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), color.size());
    ASSERT_EQ(color.size(), shadow.size());
    expectSumsToColor(color, lobes);
    EXPECT_GT(total(lobes[0]), 0.f) << "diffuse";
    EXPECT_GT(total(lobes[1]), 0.f) << "specular";
    EXPECT_GT(total(lobes[2]), 0.f) << "reflection";
    EXPECT_GT(total(lobes[3]), 0.f) << "refraction";
    EXPECT_GT(total(lobes[4]), 0.f) << "emission";
    for (const GfVec3f& pixel : shadow) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_GE(pixel[c], -1e-4f);
        }
    }
}

TEST_P(NatronUtilityAovFilmPart3, TheLightGroupsSumToTheColour)
{
    if (!available()) {
        return;
    }
    UtilityScene scene;
    UtilityMaterialDesc floor;

    floor.diffuseColor = GfVec3f(0.8f);
    addCard(scene, "Floor", 1, -8.f, 8.f, 0.f, floor);
    addSun(scene, "Key", GfVec3d(0., 1., 0.), 30., GfVec3f(2.f, 1.5f, 1.f), "key");
    addSun(scene, "Fill", GfVec3d(1., 0., 0.), -50., GfVec3f(0.25f, 0.5f, 1.f), "fill");

    Bound bound;

    bindColor(bound);

    const std::size_t first = colorBuffers();

    bound.bind("lightgroup:key");
    bound.bind("lightgroup:fill");

    UtilityAovFilm film(bound.bindings(), false);

    EXPECT_TRUE(film.aovs().has(UtilityAov::LightGroup));
    ASSERT_EQ(2u, film.aovs().lightGroups.size());
    draw(scene, film);

    const std::vector<GfVec4f> color = bound.pixels<GfVec4f>(0);
    const std::vector<std::vector<GfVec3f>> groups = { bound.pixels<GfVec3f>(first), bound.pixels<GfVec3f>(first + 1) };

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), color.size());
    ASSERT_EQ(color.size(), groups[0].size());
    ASSERT_EQ(color.size(), groups[1].size());
    expectSumsToColor(color, groups);
    EXPECT_GT(total(groups[0]), 0.f) << "key";
    EXPECT_GT(total(groups[1]), 0.f) << "fill";
    // The fill is blue, the key warm.
    EXPECT_GT(groups[0][0][0], groups[0][0][2]);
    EXPECT_LT(groups[1][0][0], groups[1][0][2]);
}

INSTANTIATE_TEST_CASE_P(Backends, NatronUtilityAovFilmPart1, ::testing::Values(Backend::Cpu, Backend::GpuTiles, Backend::GpuFilm));
INSTANTIATE_TEST_CASE_P(Backends, NatronUtilityAovFilmPart2, ::testing::Values(Backend::Cpu, Backend::GpuTiles, Backend::GpuFilm));
INSTANTIATE_TEST_CASE_P(Backends, NatronUtilityAovFilmPart3, ::testing::Values(Backend::Cpu, Backend::GpuTiles, Backend::GpuFilm));

TEST(NatronUtilityAovs, TheRenderStatsMapEachBoundLayersNamesToTheirHashes)
{
    UtilityRenderDelegate delegate;
    UtilityRenderParam* const param = static_cast<UtilityRenderParam*>(delegate.GetRenderParam());
    UtilityScene* const scene = param->scene();
    const UtilityScene::GeometryId left = scene->addGeometry(SdfPath("/World/Left"), 1);
    const UtilityScene::GeometryId right = scene->addGeometry(SdfPath("/World/Right"), 2);

    scene->setMaterialId(left, SdfPath("/Materials/Red"));
    scene->setAssetPath(left, SdfPath("/World"));
    scene->setAssetPath(right, SdfPath("/World"));
    param->setCryptomatteAovs({ TfToken("CryptoObject00"), TfToken("CryptoObject01"), TfToken("CryptoMaterial00") });

    const VtDictionary stats = delegate.GetRenderStats();
    char objects[128];
    char materials[64];

    std::snprintf(objects, sizeof(objects), "{\"/World/Left\":\"%08x\",\"/World/Right\":\"%08x\"}", utilityCryptomatteHash("/World/Left"), utilityCryptomatteHash("/World/Right"));
    std::snprintf(materials, sizeof(materials), "{\"/Materials/Red\":\"%08x\"}", utilityCryptomatteHash("/Materials/Red"));

    const struct {
        const char* aov;
        const char* name;
        const char* manifest;
    } expected[] = {
        { "CryptoObject00", "CryptoObject", objects },
        { "CryptoObject01", "CryptoObject", objects },
        { "CryptoMaterial00", "CryptoMaterial", materials },
    };

    for (const auto& layer : expected) {
        const std::string key = std::string("aovMetadata:") + layer.aov;

        ASSERT_EQ(1u, stats.count(key)) << key;

        const VtDictionary metadata = VtDictionaryGet<VtDictionary>(stats, key, VtDefault = VtDictionary());

        EXPECT_EQ(std::string(layer.name), VtDictionaryGet<std::string>(metadata, "name", VtDefault = std::string())) << key;
        EXPECT_EQ(std::string("MurmurHash3_32"), VtDictionaryGet<std::string>(metadata, "hash", VtDefault = std::string())) << key;
        EXPECT_EQ(std::string("uint32_to_float32"), VtDictionaryGet<std::string>(metadata, "conversion", VtDefault = std::string())) << key;
        EXPECT_EQ(std::string(layer.manifest), VtDictionaryGet<std::string>(metadata, "manifest", VtDefault = std::string())) << key;
    }
    EXPECT_EQ(0u, stats.count("aovMetadata:CryptoAsset00"));

    char assets[64];

    std::snprintf(assets, sizeof(assets), "{\"/World\":\"%08x\"}", utilityCryptomatteHash("/World"));
    EXPECT_EQ(std::string(assets), utilityCryptomatteManifest(scene->cryptomatteNames()[2]));
}

TEST(NatronUtilityAovs, AManifestEscapesWhatJsonCannotHoldBare)
{
    char expected[64];

    std::snprintf(expected, sizeof(expected), "{\"/a\\\"b\":\"%08x\"}", utilityCryptomatteHash("/a\"b"));
    EXPECT_EQ(std::string(expected), utilityCryptomatteManifest({ "/a\"b" }));
    EXPECT_EQ(std::string("{}"), utilityCryptomatteManifest({}));
}

// Feeds one sample of weight 1 that hit id to the single pixel of cryptomatte's object level.
void
gatherOneSample(UtilityCryptomatte& cryptomatte,
                std::uint32_t id)
{
    const std::uint32_t hit = 0;
    const float weight = 1.f;
    WavefrontTile tile;

    tile.rect.width = 1;
    tile.rect.height = 1;
    tile.hitGeometry = &hit;
    tile.weight = &weight;
    tile.setPlane(UtilityAov::CryptoObject, &id);
    cryptomatte.gather(tile);
}

TEST(NatronUtilityAovs, AnIdArrivingAfterTheSlotsFillRanksByAllItGathers)
{
    UtilityCryptomatte cryptomatte(kWavefrontDefaultCryptomatteDepth);
    UtilityRenderBuffer buffer(SdfPath("/crypto"));

    ASSERT_TRUE(buffer.Allocate(GfVec3i(1, 1, 1), HdFormatFloat32Vec4, false));
    cryptomatte.bind(0, &buffer, 0);

    // Each early id fills one of the twice depth slots with a single sample.
    for (std::uint32_t i = 0; i < 2 * kWavefrontDefaultCryptomatteDepth; ++i) {
        gatherOneSample(cryptomatte, utilityCryptomatteHash("/early" + std::to_string(i)));
    }

    // The late id's samples, each only as heavy as any early id, alternate with new ids that also want a slot.
    const std::uint32_t late = utilityCryptomatteHash("/late");
    const int lateSamples = 4;

    for (int i = 0; i < lateSamples; ++i) {
        gatherOneSample(cryptomatte, late);
        gatherOneSample(cryptomatte, utilityCryptomatteHash("/new" + std::to_string(i)));
    }

    const float total = 2.f * kWavefrontDefaultCryptomatteDepth + 2.f * lateSamples;
    const std::vector<std::pair<std::uint32_t, float>> ranks = cryptomatte.ranks(0, 0, 0);

    ASSERT_EQ(static_cast<std::size_t>(kWavefrontDefaultCryptomatteDepth), ranks.size());
    EXPECT_EQ(late, ranks[0].first);
    EXPECT_FLOAT_EQ(lateSamples / total, ranks[0].second);
    for (std::size_t rank = 1; rank < ranks.size(); ++rank) {
        EXPECT_NE(late, ranks[rank].first) << "rank " << rank;
        EXPECT_FLOAT_EQ(1.f / total, ranks[rank].second) << "rank " << rank;
    }
}

} // namespace
