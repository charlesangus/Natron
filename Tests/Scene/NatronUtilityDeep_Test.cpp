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
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderPassState.h>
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
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/DeepCompaction.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/Nodes/Scene/HydraDeepBuffer.h"
#include "Engine/Nodes/Scene/HydraDeepHost.h"
#include "Engine/Nodes/Scene/Utility/UtilityAovs.h"
#include "Engine/Nodes/Scene/Utility/UtilityDeepBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityLight.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"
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

// One world unit is one pixel; the camera looks down -z from z = 30, so a card at z has the view depth 30 - z.
const int kSize = 4;
const double kHalfSize = 2.;
const double kCameraZ = 30.;
const double kTolerance = 1e-3;

WavefrontAovs
defaultAovs()
{
    WavefrontAovs aovs = wavefrontBaseAovs();

    aovs.set(UtilityAov::Deep, true);

    return aovs;
}

// A film that keeps no colour and only the deep bins.
class DeepFilm : public WavefrontFilm {
public:
    DeepFilm(std::uint32_t slotCount,
             const WavefrontAovs& aovs = defaultAovs())
        : _aovs(aovs)
    {
        _bins.width = kSize;
        _bins.height = kSize;
        _bins.slotCount = slotCount;
        _bins.aovFloats = wavefrontDeepAovFloats(_aovs);
        _storage.assign(std::size_t(kSize) * kSize * _bins.pixelFloats(), 0.f);
        _bins.data = _storage.data();
    }

    virtual void writeTile(const WavefrontTile&) OVERRIDE { }

    virtual WavefrontAovs aovs() const OVERRIDE
    {
        return _aovs;
    }

    const WavefrontDeepBins& bins() const
    {
        return _bins;
    }

    void setMergeDistance(float distance)
    {
        _bins.mergeDistance = distance;
    }

    virtual const WavefrontDeepBins* deepBins() const OVERRIDE
    {
        return &_bins;
    }

    std::uint32_t used(std::uint32_t x,
                       std::uint32_t y) const
    {
        return static_cast<std::uint32_t>(_bins.pixel(x, y)[kKernelDeepBinsUsed]);
    }

    // The alpha of the bin as its deep sample holds it: the share of the pixel it covers over what the bins in front
    // leave uncovered.
    float alpha(std::uint32_t x,
                std::uint32_t y,
                std::uint32_t bin) const
    {
        return _bins.bin(x, y, bin)[kKernelDeepAlpha] / (_bins.pixel(x, y)[kKernelDeepPixelWeight] * uncovered(x, y, bin));
    }

    float depth(std::uint32_t x,
                std::uint32_t y,
                std::uint32_t bin) const
    {
        const float* at = _bins.bin(x, y, bin);

        return at[kKernelDeepZSum] / at[kKernelDeepWeightSum];
    }

    float red(std::uint32_t x,
              std::uint32_t y,
              std::uint32_t bin) const
    {
        return _bins.bin(x, y, bin)[kKernelDeepColor] / (_bins.pixel(x, y)[kKernelDeepPixelWeight] * uncovered(x, y, bin));
    }

    // component of aov in the bin as a deep sample holds it: summed over the fragments premultiplied by their alpha,
    // as the colour is, and scaled as the sample's colour is.
    float aovSum(std::uint32_t x,
                 std::uint32_t y,
                 std::uint32_t bin,
                 UtilityAov aov,
                 std::uint32_t component) const
    {
        return _bins.bin(x, y, bin)[_bins.baseFloats() + aovOffset(aov) + component] / (_bins.pixel(x, y)[kKernelDeepPixelWeight] * uncovered(x, y, bin));
    }

    // An id AOV of the bin, which the bin keeps as the bits of an int.
    std::int32_t id(std::uint32_t x,
                    std::uint32_t y,
                    std::uint32_t bin,
                    UtilityAov aov) const
    {
        std::int32_t value = 0;

        std::memcpy(&value, _bins.bin(x, y, bin) + _bins.baseFloats() + aovOffset(aov), sizeof(value));

        return value;
    }

private:
    // What the bins in front of bin leave uncovered of the pixel, their shares taken away.
    float uncovered(std::uint32_t x,
                    std::uint32_t y,
                    std::uint32_t bin) const
    {
        float left = 1.f;

        for (std::uint32_t front = 0; front < bin; ++front) {
            left -= _bins.bin(x, y, front)[kKernelDeepAlpha] / _bins.pixel(x, y)[kKernelDeepPixelWeight];
        }

        return left;
    }

    std::size_t aovOffset(UtilityAov aov) const
    {
        return kernelDataAovStart(wavefrontDeepAovs(_aovs), static_cast<std::uint32_t>(utilityAovIndex(aov)));
    }

    WavefrontAovs _aovs;
    WavefrontDeepBins _bins;
    std::vector<float> _storage;
};

enum class Backend {
    Cpu,
    Gpu,
};

void
PrintTo(Backend backend,
        std::ostream* os)
{
    *os << (backend == Backend::Cpu ? "Cpu" : "Gpu");
}

class NatronUtilityDeep : public ::testing::TestWithParam<Backend> {
protected:
    void SetUp() OVERRIDE
    {
        _nextPrimId = 1;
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

    // A card of side 2 * half facing the camera at z, with a material that emits red at the given opacity.
    void addCard(const std::string& name,
                 double z,
                 float opacity,
                 bool mirror = false)
    {
        UtilityMaterialDesc desc;

        desc.diffuseColor = GfVec3f(mirror ? 1.f : 0.f);
        desc.emissiveColor = mirror ? GfVec3f(0.f) : GfVec3f(1.f, 0.f, 0.f);
        desc.metallic = 1.f;
        desc.roughness = 0.f;
        desc.opacity = opacity;
        desc.ior = 1.f;

        const std::string material = "/Materials/" + name;
        const UtilityScene::GeometryId id = _scene.addGeometry(SdfPath("/" + name), _nextPrimId++);
        const GfVec3f c(0.f, 0.f, static_cast<float>(z));
        const float half = 100.f;

        _scene.setMaterial(SdfPath(material), std::make_shared<const UtilityMaterialDesc>(desc));
        _scene.setTopology(id,
                           VtVec3fArray { c + GfVec3f(-half, -half, 0.f), c + GfVec3f(half, -half, 0.f), c + GfVec3f(half, half, 0.f), c + GfVec3f(-half, half, 0.f) },
                           VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
        _scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
        _scene.setInstances(id, { GfMatrix4d(1.) });
        _scene.setMaterialId(id, SdfPath(material));
    }

    // A red emitting card at the given opacity, through the camera's whole view, turned about the y axis so that its
    // depth grows by slope with every unit to the right.
    void addSlantedCard(const std::string& name,
                        float opacity,
                        float slope)
    {
        UtilityMaterialDesc desc;

        desc.diffuseColor = GfVec3f(0.f);
        desc.emissiveColor = GfVec3f(1.f, 0.f, 0.f);
        desc.metallic = 1.f;
        desc.roughness = 0.f;
        desc.opacity = opacity;
        desc.ior = 1.f;

        const std::string material = "/Materials/" + name;
        const UtilityScene::GeometryId id = _scene.addGeometry(SdfPath("/" + name), _nextPrimId++);
        const float halfWidth = 3.f;
        const float halfHeight = 100.f;
        const float edge = slope * halfWidth;

        _scene.setMaterial(SdfPath(material), std::make_shared<const UtilityMaterialDesc>(desc));
        _scene.setTopology(id,
                           VtVec3fArray { GfVec3f(-halfWidth, -halfHeight, edge), GfVec3f(halfWidth, -halfHeight, -edge), GfVec3f(halfWidth, halfHeight, -edge), GfVec3f(-halfWidth, halfHeight, edge) },
                           VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) });
        _scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
        _scene.setInstances(id, { GfMatrix4d(1.) });
        _scene.setMaterialId(id, SdfPath(material));
    }

    WavefrontFrame makeFrame(int sampleIndex = 0) const
    {
        GfFrustum camera;

        camera.SetOrthographic(-kHalfSize, kHalfSize, -kHalfSize, kHalfSize, 1., 100.);
        camera.SetPosition(GfVec3d(0., 0., kCameraZ));

        WavefrontFrame frame;

        frame.worldToView = camera.ComputeViewMatrix();
        frame.projection = camera.ComputeProjectionMatrix();
        frame.window.width = kSize;
        frame.window.height = kSize;
        frame.sampling.samplesPerSide = _samplesPerSide;
        frame.sampling.filter = eKernelPixelFilterBox;
        frame.sampling.filterWidth = 1.f;
        frame.sampling.seed = 11;
        frame.reflectionDepth = 2;
        frame.maxRayDepth = 8;
        frame.sampling.sampleIndex = sampleIndex;

        return frame;
    }

    void renderWith(WavefrontExecutor& executor,
                    DeepFilm& film,
                    int sampleIndex = 0)
    {
        const UtilityScene::Snapshot snapshot = _scene.snapshot();
        const std::atomic<bool> stop(false);

        ASSERT_TRUE(executor.render(snapshot, makeFrame(sampleIndex), film, stop, 2));
    }

    void render(DeepFilm& film,
                int sampleIndex = 0)
    {
        if (GetParam() == Backend::Cpu) {
            WavefrontCpu executor;

            renderWith(executor, film, sampleIndex);

            return;
        }
#ifdef NATRON_HAVE_GPU
        renderWith(*_gpu, film, sampleIndex);
#endif
    }

    void drawFilm(WavefrontFilm& film)
    {
        const std::atomic<bool> stop(false);
        WavefrontCpu cpu;
        WavefrontExecutor* executor = &cpu;

#ifdef NATRON_HAVE_GPU
        if (GetParam() == Backend::Gpu) {
            executor = _gpu.get();
        }
#endif
        EXPECT_TRUE(wavefrontDrawSamples(*executor, _scene.snapshot(), makeFrame(), WavefrontMotion(), film, stop, 2, std::function<void(std::size_t)>()));
    }

    // Draws the film as drawFilm() does, and gives the deepest bounce and the shadow rays its last render() traced.
    void drawFilmTracing(WavefrontFilm& film,
                         std::uint32_t* bounces,
                         std::uint64_t* shadowRays)
    {
        const std::atomic<bool> stop(false);
        WavefrontCpu cpu;
        WavefrontExecutor* executor = &cpu;

#ifdef NATRON_HAVE_GPU
        if (GetParam() == Backend::Gpu) {
            executor = _gpu.get();
        }
#endif
        EXPECT_TRUE(wavefrontDrawSamples(*executor, _scene.snapshot(), makeFrame(), WavefrontMotion(), film, stop, 2, std::function<void(std::size_t)>()));
        *bounces = executor->bouncesTraced();
        *shadowRays = executor->shadowRaysTraced();
    }

    struct Rendered {
        std::vector<GfVec4f> color;
        HydraDeepBuffer deep;
    };

    // The flat colour of the scene, and with withDeep the deep AOV bound beside it and drawn after it as a frame does.
    Rendered renderColorAndDeep(bool withDeep,
                                const UtilityDeepSettings& settings)
    {
        Rendered out;
        const TfToken colorName("color");
        const HdAovDescriptor descriptor = utilityAovDescriptor(colorName);
        UtilityRenderBuffer colorBuffer(SdfPath("/color"));
        UtilityDeepBuffer deepBuffer(SdfPath("/aov_deep"));
        HdRenderPassAovBindingVector bindings;
        HdRenderPassAovBinding colorBinding;

        EXPECT_TRUE(colorBuffer.Allocate(GfVec3i(kSize, kSize, 1), descriptor.format, false));
        colorBuffer.clear(descriptor.clearValue, true);
        colorBinding.aovName = colorName;
        colorBinding.renderBuffer = &colorBuffer;
        colorBinding.clearValue = descriptor.clearValue;
        bindings.push_back(colorBinding);
        if (withDeep) {
            HdRenderPassAovBinding deepBinding;

            EXPECT_TRUE(deepBuffer.Allocate(GfVec3i(kSize, kSize, 1), HdFormatFloat32Vec4, false));
            deepBinding.aovName = TfToken("deep");
            deepBinding.renderBuffer = &deepBuffer;
            bindings.push_back(deepBinding);
        }

        UtilityAovFilm flat(bindings, false);

        drawFilm(flat);
        if (withDeep) {
            UtilityDeepFilm deepFilm(deepBuffer, flat.aovs(), std::string(), settings);

            drawFilm(deepFilm);
            const VtValue resource = deepBuffer.GetResource(false);

            EXPECT_TRUE(resource.IsHolding<HydraDeepBuffer>());
            if (resource.IsHolding<HydraDeepBuffer>()) {
                out.deep = resource.UncheckedGet<HydraDeepBuffer>();
            }
        }

        const GfVec4f* mapped = static_cast<const GfVec4f*>(colorBuffer.Map());

        if (mapped) {
            out.color.assign(mapped, mapped + kSize * kSize);
        }
        colorBuffer.Unmap();

        return out;
    }

    // Renders a slanted card at the opacity with sixteen samples a pixel, at a merge distance smaller than the depths
    // between its samples and at one larger than its depth across a pixel, and checks that both flatten alike and to
    // the flat colour.
    void expectSlantedCardFlattensAlike(float opacity);

    UtilityScene _scene;
    int _nextPrimId = 1;
    // The samples on each side of a pixel that drawFilm() draws.
    int _samplesPerSide = 1;

private:
    bool _available = false;
#ifdef NATRON_HAVE_GPU
    gputest::ValidationCheck _check;
    std::unique_ptr<gpu::GpuDevice> _device;
    std::unique_ptr<gpu::GpuKernelRegistry> _registry;
    std::unique_ptr<gpu::GpuBufferPool> _pool;
    std::unique_ptr<WavefrontGpu> _gpu;
#endif

protected:
#ifdef NATRON_HAVE_GPU
    WavefrontGpu* gpuExecutor() const
    {
        return _gpu.get();
    }
#endif
};

} // anon namespace

TEST_P(NatronUtilityDeep, TwoHalfOpaqueCardsGiveTwoSamplesAtTheirDepths)
{
    if (!available()) {
        return;
    }
    addCard("Near", 0., 0.5f);
    addCard("Far", -5., 0.5f);

    DeepFilm film(32);

    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(2u, film.used(x, y)) << x << ", " << y;
            EXPECT_NEAR(kCameraZ, film.depth(x, y, 0), kTolerance);
            EXPECT_NEAR(kCameraZ + 5., film.depth(x, y, 1), kTolerance);
            EXPECT_NEAR(0.5, film.alpha(x, y, 0), kTolerance);
            EXPECT_NEAR(0.5, film.alpha(x, y, 1), kTolerance);
            EXPECT_NEAR(0.5, film.red(x, y, 0), kTolerance);
            EXPECT_NEAR(0.5, film.red(x, y, 1), kTolerance);
        }
    }
}

TEST_P(NatronUtilityDeep, AnOpaqueCardBehindAddsOneSampleAndEndsTheRay)
{
    if (!available()) {
        return;
    }
    addCard("Near", 0., 0.5f);
    addCard("Far", -5., 0.5f);
    addCard("Back", -10., 1.f, true);
    addCard("Behind", -20., 1.f);

    DeepFilm film(32);

    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(3u, film.used(x, y)) << x << ", " << y;
            EXPECT_NEAR(kCameraZ + 10., film.depth(x, y, 2), kTolerance);
            EXPECT_NEAR(1.0, film.alpha(x, y, 2), kTolerance);
            // What the opaque mirror reflects of the two cards in front of it adds to its own sample.
            EXPECT_GT(film.red(x, y, 2), 0.f);
        }
    }
}

TEST_P(NatronUtilityDeep, OverflowMergesTheClosestPair)
{
    if (!available()) {
        return;
    }
    addCard("A", 0., 0.5f);
    addCard("B", -0.5, 0.5f);
    addCard("C", -10., 0.5f);
    addCard("D", -20., 0.5f);

    DeepFilm film(3);

    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(3u, film.used(x, y)) << x << ", " << y;
            EXPECT_NEAR(kCameraZ + 0.25, film.depth(x, y, 0), kTolerance);
            EXPECT_NEAR(kCameraZ + 10., film.depth(x, y, 1), kTolerance);
            EXPECT_NEAR(kCameraZ + 20., film.depth(x, y, 2), kTolerance);
            // The two merged fragments of one ray cover the pixel as one 50% card behind another does.
            EXPECT_NEAR(0.75, film.alpha(x, y, 0), kTolerance);
            EXPECT_NEAR(0.5, film.alpha(x, y, 1), kTolerance);
            // Their red composites the same way: 0.5 plus 0.5 behind a half-covered pixel, not 1.
            EXPECT_NEAR(0.75, film.red(x, y, 0), kTolerance);
            EXPECT_NEAR(0.5, film.red(x, y, 1), kTolerance);
        }
    }
}

TEST_P(NatronUtilityDeep, TwoFragmentsOfOneSampleInOneBinCompositeTheirColour)
{
    if (!available()) {
        return;
    }
    addCard("A", 0., 0.5f);
    addCard("B", -0.5, 0.5f);

    DeepFilm film(32);

    film.setMergeDistance(1.f);
    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(1u, film.used(x, y)) << x << ", " << y;
            EXPECT_NEAR(0.75, film.alpha(x, y, 0), kTolerance);
            EXPECT_NEAR(0.75, film.red(x, y, 0), kTolerance);
        }
    }
}

TEST_P(NatronUtilityDeep, ADataAovOfAMergedPairIsPremultipliedByTheirAlphas)
{
    if (!available()) {
        return;
    }
    addCard("A", 0., 0.5f);
    addCard("B", -0.5, 0.5f);
    addCard("C", -10., 0.5f);
    addCard("D", -20., 0.5f);

    WavefrontAovs aovs = defaultAovs();

    aovs.set(UtilityAov::N, true);

    DeepFilm film(3, aovs);

    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(3u, film.used(x, y)) << x << ", " << y;
            EXPECT_NEAR(0.75, std::fabs(film.aovSum(x, y, 0, UtilityAov::N, 2)), kTolerance);
            EXPECT_NEAR(0.5, std::fabs(film.aovSum(x, y, 1, UtilityAov::N, 2)), kTolerance);
        }
    }
}

TEST_P(NatronUtilityDeep, TheFilmTakesTheMergeDistanceAndColourLayoutOfItsSettings)
{
    if (!available()) {
        return;
    }

    UtilityDeepSettings settings;

    settings.compaction.mergeDistance = 0.37f;

    UtilityDeepSettings opacity = settings;

    opacity.opacityOnly = true;

    UtilityDeepBuffer fullBuffer(SdfPath("/aov_deep_full"));
    UtilityDeepBuffer opacityBuffer(SdfPath("/aov_deep_opacity"));

    ASSERT_TRUE(fullBuffer.Allocate(GfVec3i(kSize, kSize, 1), HdFormatFloat32Vec4, false));
    ASSERT_TRUE(opacityBuffer.Allocate(GfVec3i(kSize, kSize, 1), HdFormatFloat32Vec4, false));

    UtilityDeepFilm full(fullBuffer, defaultAovs(), std::string(), settings);
    UtilityDeepFilm opacityFilm(opacityBuffer, defaultAovs(), std::string(), opacity);
    const WavefrontDeepBins* fullBins = full.deepBins();
    const WavefrontDeepBins* opacityBins = opacityFilm.deepBins();

    ASSERT_TRUE(fullBins != NULL && opacityBins != NULL);
    EXPECT_NEAR(0.37, fullBins->mergeDistance, 1e-6);
    EXPECT_NEAR(0.37, opacityBins->mergeDistance, 1e-6);
    EXPECT_EQ(kKernelDeepColorFloats, fullBins->colorFloats);
    EXPECT_EQ(0u, opacityBins->colorFloats);
    EXPECT_EQ(std::size_t(kKernelDeepBaseFloats), opacityBins->baseFloats());
}

TEST_P(NatronUtilityDeep, AnOpacityOnlyFrameResolvesToAlphaAndDepthAlone)
{
    if (!available()) {
        return;
    }
    addCard("A", 0., 0.5f);
    addCard("B", -5., 0.5f);

    UtilityDeepSettings settings;

    settings.compaction.mergeDistance = 0.f;
    settings.opacityOnly = true;

    UtilityDeepBuffer buffer(SdfPath("/aov_deep"));

    ASSERT_TRUE(buffer.Allocate(GfVec3i(kSize, kSize, 1), HdFormatFloat32Vec4, false));

    UtilityDeepFilm film(buffer, wavefrontBaseAovs(), std::string(), settings);

    drawFilm(film);

    const VtValue resource = buffer.GetResource(false);

    ASSERT_TRUE(resource.IsHolding<HydraDeepBuffer>());

    const HydraDeepBuffer deep = resource.UncheckedGet<HydraDeepBuffer>();

    ASSERT_TRUE(deep.valid());
    EXPECT_TRUE(deep.opacityOnly());
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(2u, deep.sampleCount(x, y)) << x << ", " << y;
            EXPECT_NEAR(0.5, deep.channel(deep.channelIndex("A"), x, y)[0], kTolerance);
            EXPECT_NEAR(0.5, deep.channel(deep.channelIndex("A"), x, y)[1], kTolerance);
        }
    }
}

// Opacity only needs nothing past where the camera rays stop: no light is sampled and nothing bounces off the mirror,
// while the samples keep the alpha and depth a full frame gives them.
TEST_P(NatronUtilityDeep, AnOpacityOnlyFrameTracesCameraRaysAlone)
{
    if (!available()) {
        return;
    }
    UtilityLightDesc sun;

    sun.type = UtilityLightDesc::eTypeDistant;
    sun.angleDegrees = 0.f;
    _scene.setLight(SdfPath("/Sun"), std::make_shared<const UtilityLightDesc>(sun));
    addCard("Near", 0., 0.5f);
    addCard("Mirror", -5., 1.f, true);

    UtilityDeepSettings full;

    full.compaction.mergeDistance = 0.f;

    UtilityDeepSettings opacity = full;

    opacity.opacityOnly = true;

    UtilityDeepBuffer fullBuffer(SdfPath("/aov_deep_full"));
    UtilityDeepBuffer opacityBuffer(SdfPath("/aov_deep_opacity"));

    ASSERT_TRUE(fullBuffer.Allocate(GfVec3i(kSize, kSize, 1), HdFormatFloat32Vec4, false));
    ASSERT_TRUE(opacityBuffer.Allocate(GfVec3i(kSize, kSize, 1), HdFormatFloat32Vec4, false));

    UtilityDeepFilm fullFilm(fullBuffer, wavefrontBaseAovs(), std::string(), full);
    UtilityDeepFilm opacityFilm(opacityBuffer, wavefrontBaseAovs(), std::string(), opacity);
    std::uint32_t fullBounces = 0;
    std::uint64_t fullShadowRays = 0;
    std::uint32_t opacityBounces = 0;
    std::uint64_t opacityShadowRays = 0;

    drawFilmTracing(fullFilm, &fullBounces, &fullShadowRays);
    drawFilmTracing(opacityFilm, &opacityBounces, &opacityShadowRays);

    // The full frame lights both cards and follows the mirror's reflection past the chain through the near card.
    EXPECT_GT(fullShadowRays, 0u);
    EXPECT_GE(fullBounces, 2u);
    // The opacity frame only goes on through the near card to the mirror, which ends it.
    EXPECT_EQ(0u, opacityShadowRays);
    EXPECT_EQ(1u, opacityBounces);

    const VtValue fullResource = fullBuffer.GetResource(false);
    const VtValue opacityResource = opacityBuffer.GetResource(false);

    ASSERT_TRUE(fullResource.IsHolding<HydraDeepBuffer>());
    ASSERT_TRUE(opacityResource.IsHolding<HydraDeepBuffer>());

    const HydraDeepBuffer fullDeep = fullResource.UncheckedGet<HydraDeepBuffer>();
    const HydraDeepBuffer opacityDeep = opacityResource.UncheckedGet<HydraDeepBuffer>();

    ASSERT_TRUE(fullDeep.valid());
    ASSERT_TRUE(opacityDeep.valid());
    EXPECT_TRUE(opacityDeep.opacityOnly());
    for (const char* name : { "Z", "ZBack", "A" }) {
        const int fullIndex = fullDeep.channelIndex(name);
        const int opacityIndex = opacityDeep.channelIndex(name);

        ASSERT_GE(fullIndex, 0) << name;
        ASSERT_GE(opacityIndex, 0) << name;
        for (std::uint32_t y = 0; y < kSize; ++y) {
            for (std::uint32_t x = 0; x < kSize; ++x) {
                ASSERT_EQ(2u, fullDeep.sampleCount(x, y)) << x << ", " << y;
                ASSERT_EQ(fullDeep.sampleCount(x, y), opacityDeep.sampleCount(x, y)) << x << ", " << y;
                for (std::uint32_t sample = 0; sample < 2; ++sample) {
                    EXPECT_NEAR(fullDeep.channel(fullIndex, x, y)[sample], opacityDeep.channel(opacityIndex, x, y)[sample], kTolerance)
                        << name << " of sample " << sample << " at " << x << ", " << y;
                }
            }
        }
    }
}

TEST_P(NatronUtilityDeep, EverySampleCarriesTheBoundNormalAndPrimId)
{
    if (!available()) {
        return;
    }
    addCard("Near", 0., 0.5f);
    addCard("Far", -5., 0.5f);

    WavefrontAovs aovs = defaultAovs();

    aovs.set(UtilityAov::N, true);

    DeepFilm film(32, aovs);

    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(2u, film.used(x, y)) << x << ", " << y;
            for (std::uint32_t bin = 0; bin < 2; ++bin) {
                EXPECT_NEAR(0., film.aovSum(x, y, bin, UtilityAov::N, 0), kTolerance);
                EXPECT_NEAR(0., film.aovSum(x, y, bin, UtilityAov::N, 1), kTolerance);
                // Premultiplied by the card's alpha, as the colour is.
                EXPECT_NEAR(0.5, std::fabs(film.aovSum(x, y, bin, UtilityAov::N, 2)), kTolerance);
                EXPECT_EQ(static_cast<std::int32_t>(bin) + 1, film.id(x, y, bin, UtilityAov::PrimId));
            }
        }
    }
}

TEST_P(NatronUtilityDeep, AMergedSampleKeepsTheIdOfTheHigherCoverage)
{
    if (!available()) {
        return;
    }
    addCard("A", 0., 0.3f);
    addCard("B", -0.5, 0.7f);
    addCard("C", -10., 0.5f);
    addCard("D", -20., 0.5f);

    DeepFilm film(3);

    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(3u, film.used(x, y)) << x << ", " << y;
            EXPECT_EQ(2, film.id(x, y, 0, UtilityAov::PrimId));
            EXPECT_EQ(3, film.id(x, y, 1, UtilityAov::PrimId));
            EXPECT_EQ(4, film.id(x, y, 2, UtilityAov::PrimId));
        }
    }
}

// The cards show 0.1, 0.18 and 0.216 of the pixel through one another: the third shows most, though less than the 0.28
// of the first two together. DeepCompaction and the host's folding of points at one depth keep the same id for the same
// three contributors.
TEST_P(NatronUtilityDeep, ThreeFragmentsInOneBinKeepTheIdOfTheOneThatShowsMost)
{
    if (!available()) {
        return;
    }
    const float alphas[3] = { 0.1f, 0.2f, 0.3f };

    addCard("A", 0., alphas[0]);
    addCard("B", -0.3, alphas[1]);
    addCard("C", -0.6, alphas[2]);

    DeepFilm film(32);

    film.setMergeDistance(1.f);
    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(1u, film.used(x, y)) << x << ", " << y;
            EXPECT_NEAR(0.496, film.alpha(x, y, 0), kTolerance);
            EXPECT_NEAR(0.216, film.bins().bin(x, y, 0)[kKernelDeepIdShare] / film.bins().pixel(x, y)[kKernelDeepPixelWeight], kTolerance);
            EXPECT_EQ(3, film.id(x, y, 0, UtilityAov::PrimId));
        }
    }

    DeepPixelScratch pixel;

    pixel.reset(2, 0);
    pixel.setSampleCount(3);
    for (int s = 0; s < 3; ++s) {
        const std::int32_t index = s + 1;

        pixel.z()[s] = static_cast<float>(kCameraZ);
        pixel.zback()[s] = static_cast<float>(kCameraZ);
        pixel.channel(0)[s] = alphas[s];
        std::memcpy(pixel.channel(1) + s, &index, sizeof(float));
    }

    const bool isId[2] = { false, true };
    DeepCompaction::Settings merging;
    DeepTidyWorkspace work;

    merging.mergeDistance = 1.f;
    ASSERT_EQ(1, DeepCompaction::compactSamples(merging, pixel.view(), isId, &work));

    std::int32_t compacted = 0;

    std::memcpy(&compacted, pixel.channel(1), sizeof(compacted));
    EXPECT_EQ(3, compacted);

    HydraDeepBuffer deep;
    std::shared_ptr<HydraDeepSamples> held = std::make_shared<HydraDeepSamples>();

    deep.width = 1;
    deep.height = 1;
    deep.channelNames = { "Z", "ZBack", "A", "primId.id" };
    held->sampleCounts.push_back(3);
    held->offsets.push_back(0);
    held->channels.resize(4);
    for (int s = 0; s < 3; ++s) {
        const std::int32_t index = s + 1;
        float bits = 0.f;

        std::memcpy(&bits, &index, sizeof(bits));
        held->channels[0].push_back(static_cast<float>(kCameraZ));
        held->channels[1].push_back(static_cast<float>(kCameraZ));
        held->channels[2].push_back(alphas[s]);
        held->channels[3].push_back(bits);
    }
    deep.samples = held;

    DeepCompaction::Settings none;

    none.mergeDistance = 0.f;
    ASSERT_TRUE(HydraDeepHost::tidyAndCompact(none, nullptr, &deep));
    ASSERT_EQ(1u, deep.sampleCount(0, 0));

    std::int32_t folded = 0;

    std::memcpy(&folded, deep.samples->channels[3].data(), sizeof(folded));
    EXPECT_EQ(3, folded);
}

// With two bins for four cards, A and B merge when C comes, then A and B's bin with C's when D does: C, showing 0.216
// of the pixel, takes over from B, which shows 0.18, though A and B show 0.28 together.
TEST_P(NatronUtilityDeep, OverflowKeepsTheIdOfTheBinThatShowsMost)
{
    if (!available()) {
        return;
    }
    addCard("A", 0., 0.1f);
    addCard("B", -0.5, 0.2f);
    addCard("C", -1.2, 0.3f);
    addCard("D", -20., 0.5f);

    DeepFilm film(2);

    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(2u, film.used(x, y)) << x << ", " << y;
            EXPECT_NEAR(0.496, film.alpha(x, y, 0), kTolerance);
            EXPECT_NEAR(0.5, film.alpha(x, y, 1), kTolerance);
            EXPECT_EQ(3, film.id(x, y, 0, UtilityAov::PrimId));
            EXPECT_EQ(4, film.id(x, y, 1, UtilityAov::PrimId));
        }
    }
}

TEST_P(NatronUtilityDeep, WithNoAovsBoundABinIsItsBaseFloats)
{
    if (!available()) {
        return;
    }
    addCard("Near", 0., 0.5f);
    addCard("Far", -5., 0.5f);

    WavefrontAovs aovs;

    aovs.set(UtilityAov::Deep, true);

    DeepFilm film(32, aovs);

    EXPECT_EQ(0u, wavefrontDeepAovFloats(aovs));
    EXPECT_EQ(static_cast<std::size_t>(kKernelDeepBaseFloats + kKernelDeepColorFloats), film.bins().binFloats());
    EXPECT_EQ(kKernelDeepHeaderFloats + 32 * static_cast<std::size_t>(kKernelDeepBaseFloats + kKernelDeepColorFloats), film.bins().pixelFloats());
    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            EXPECT_EQ(2u, film.used(x, y)) << x << ", " << y;
        }
    }
}

#ifdef NATRON_HAVE_GPU
TEST_P(NatronUtilityDeep, GpuBinsMatchTheCpusOnTheTwoCardScene)
{
    if (!available() || GetParam() != Backend::Gpu) {
        return;
    }
    addCard("Near", 0., 0.5f);
    addCard("Far", -5., 0.5f);

    WavefrontAovs aovs = defaultAovs();

    aovs.set(UtilityAov::N, true);

    DeepFilm cpuFilm(32, aovs);
    DeepFilm gpuFilm(32, aovs);
    WavefrontCpu cpu;

    // Two passes, so that the second starts from the bins the first left in the film.
    for (int pass = 0; pass < 2; ++pass) {
        renderWith(cpu, cpuFilm, pass);
        renderWith(*gpuExecutor(), gpuFilm, pass);
    }
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            ASSERT_EQ(cpuFilm.used(x, y), gpuFilm.used(x, y)) << x << ", " << y;
            EXPECT_NEAR(cpuFilm.bins().pixel(x, y)[kKernelDeepPixelWeight], gpuFilm.bins().pixel(x, y)[kKernelDeepPixelWeight], kTolerance);
            for (std::uint32_t bin = 0; bin < cpuFilm.used(x, y); ++bin) {
                EXPECT_NEAR(cpuFilm.depth(x, y, bin), gpuFilm.depth(x, y, bin), kTolerance);
                EXPECT_NEAR(cpuFilm.alpha(x, y, bin), gpuFilm.alpha(x, y, bin), kTolerance);
                EXPECT_NEAR(cpuFilm.red(x, y, bin), gpuFilm.red(x, y, bin), kTolerance);
                for (std::uint32_t component = 0; component < 3; ++component) {
                    EXPECT_NEAR(cpuFilm.aovSum(x, y, bin, UtilityAov::N, component), gpuFilm.aovSum(x, y, bin, UtilityAov::N, component), kTolerance);
                }
                EXPECT_EQ(cpuFilm.id(x, y, bin, UtilityAov::PrimId), gpuFilm.id(x, y, bin, UtilityAov::PrimId));
            }
        }
    }
}

TEST_P(NatronUtilityDeep, DeepBinsTakeTheirBytesOutOfTheGpusBatches)
{
    if (!available() || GetParam() != Backend::Gpu) {
        return;
    }

    WavefrontAovs flat = defaultAovs();

    flat.set(UtilityAov::Deep, false);

    DeepFilm deepFilm(32);
    DeepFilm flatFilm(32, flat);
    const WavefrontFrame frame = makeFrame();
    const std::uint64_t withBins = gpuExecutor()->batchBytesPerRay(frame, deepFilm);
    const std::uint64_t without = gpuExecutor()->batchBytesPerRay(frame, flatFilm);

    // The device buffer and the upload and download staging each hold a copy of the bins.
    EXPECT_GE(withBins, without + 3 * deepFilm.bins().pixelFloats() * sizeof(float));

    DeepFilm fewer(4);

    EXPECT_LT(gpuExecutor()->batchBytesPerRay(frame, fewer), withBins);
}
#endif

namespace {
UtilityDeepSettings
compactionOff()
{
    UtilityDeepSettings settings;

    settings.compaction.mergeDistance = 0.f;
    settings.compaction.maxSamples = 0;
    settings.compaction.alphaCull = 0.f;
    settings.compaction.occlusionCutoff = 1.f;

    return settings;
}

// Composites the samples of a pixel front to back over nothing: alpha, then the colour channels.
GfVec4f
flatten(const HydraDeepBuffer& deep,
        std::uint32_t x,
        std::uint32_t y)
{
    const int a = deep.channelIndex("A");
    const int r = deep.channelIndex("R");
    const int g = deep.channelIndex("G");
    const int b = deep.channelIndex("B");
    float alpha = 0.f;
    float color[3] = { 0.f, 0.f, 0.f };

    EXPECT_TRUE(a >= 0 && r >= 0 && g >= 0 && b >= 0);
    if (a < 0 || r < 0 || g < 0 || b < 0) {
        return GfVec4f(0.f);
    }
    for (std::uint32_t s = 0; s < deep.sampleCount(x, y); ++s) {
        const float remaining = 1.f - alpha;

        color[0] += deep.channel(r, x, y)[s] * remaining;
        color[1] += deep.channel(g, x, y)[s] * remaining;
        color[2] += deep.channel(b, x, y)[s] * remaining;
        alpha += deep.channel(a, x, y)[s] * remaining;
    }

    return GfVec4f(color[0], color[1], color[2], alpha);
}
} // anon namespace

TEST_P(NatronUtilityDeep, TheResolvedBufferFlattensToTheFlatColourWithCompactionOff)
{
    if (!available()) {
        return;
    }
    addCard("Near", 0., 0.5f);
    addCard("Mid", -3., 0.25f);
    addCard("Far", -6., 0.6f);

    const Rendered rendered = renderColorAndDeep(true, compactionOff());

    ASSERT_TRUE(rendered.deep.valid());
    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), rendered.color.size());
    EXPECT_EQ(0, rendered.deep.channelIndex("Z"));
    EXPECT_EQ(1, rendered.deep.channelIndex("ZBack"));
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            const GfVec4f flat = flatten(rendered.deep, x, y);
            const GfVec4f expected = rendered.color[std::size_t(y) * kSize + x];

            ASSERT_EQ(3u, rendered.deep.sampleCount(x, y)) << x << ", " << y;
            for (int c = 0; c < 4; ++c) {
                EXPECT_NEAR(expected[c], flat[c], 1e-4f) << "channel " << c << " of pixel " << x << ", " << y;
            }
        }
    }
}

namespace {
// The variance of the flattened channel over every pixel of the film.
double
flattenedVariance(const HydraDeepBuffer& deep,
                  int channel)
{
    double sum = 0.;
    double squares = 0.;

    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            const double value = flatten(deep, x, y)[channel];

            sum += value;
            squares += value * value;
        }
    }

    const double count = double(kSize) * kSize;
    const double mean = sum / count;

    return std::max(0., squares / count - mean * mean);
}

void
NatronUtilityDeep::expectSlantedCardFlattensAlike(float opacity)
{
    _samplesPerSide = 4;
    addSlantedCard("Card", opacity, 1.f);

    UtilityDeepSettings close = compactionOff();
    UtilityDeepSettings far = compactionOff();

    close.compaction.mergeDistance = 0.0005f;
    far.compaction.mergeDistance = 10.f;

    const Rendered split = renderColorAndDeep(true, close);
    const Rendered merged = renderColorAndDeep(true, far);

    ASSERT_TRUE(split.deep.valid());
    ASSERT_TRUE(merged.deep.valid());
    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), split.color.size());
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            const GfVec4f flatSplit = flatten(split.deep, x, y);
            const GfVec4f flatMerged = flatten(merged.deep, x, y);
            const GfVec4f expected = split.color[std::size_t(y) * kSize + x];

            // The pixel's samples lie further apart in depth than the small distance, so they stay apart.
            EXPECT_GT(split.deep.sampleCount(x, y), 1u) << x << ", " << y;
            EXPECT_EQ(1u, merged.deep.sampleCount(x, y)) << x << ", " << y;
            EXPECT_NEAR(opacity, expected[3], 1e-3f) << x << ", " << y;
            for (int c = 0; c < 4; ++c) {
                EXPECT_NEAR(flatMerged[c], flatSplit[c], 1e-3f) << "channel " << c << " of pixel " << x << ", " << y;
                EXPECT_NEAR(expected[c], flatSplit[c], 1e-3f) << "channel " << c << " of pixel " << x << ", " << y;
            }
        }
    }
    for (int c : { 0, 3 }) {
        EXPECT_LE(flattenedVariance(split.deep, c), flattenedVariance(merged.deep, c) + 1e-6) << "channel " << c;
    }
}
} // anon namespace

TEST_P(NatronUtilityDeep, AnOpaqueSlantedCardFlattensTheSameAtAnyMergeDistance)
{
    if (!available()) {
        return;
    }
    expectSlantedCardFlattensAlike(1.f);
}

TEST_P(NatronUtilityDeep, AHalfOpaqueSlantedCardFlattensTheSameAtAnyMergeDistance)
{
    if (!available()) {
        return;
    }
    expectSlantedCardFlattensAlike(0.5f);
}

TEST_P(NatronUtilityDeep, MaxSamplesTwoCapsEveryPixel)
{
    if (!available()) {
        return;
    }
    addCard("Near", 0., 0.5f);
    addCard("Mid", -3., 0.25f);
    addCard("Far", -6., 0.6f);

    UtilityDeepSettings capped = compactionOff();

    capped.compaction.maxSamples = 2;

    const Rendered whole = renderColorAndDeep(true, compactionOff());
    const Rendered rendered = renderColorAndDeep(true, capped);

    ASSERT_TRUE(whole.deep.valid());
    ASSERT_TRUE(rendered.deep.valid());
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            EXPECT_EQ(3u, whole.deep.sampleCount(x, y)) << x << ", " << y;
            EXPECT_GE(rendered.deep.sampleCount(x, y), 1u) << x << ", " << y;
            EXPECT_LE(rendered.deep.sampleCount(x, y), 2u) << x << ", " << y;
        }
    }
}

TEST_P(NatronUtilityDeep, BindingDeepBesideColourLeavesTheColourUnchanged)
{
    if (!available()) {
        return;
    }
    addCard("Near", 0., 0.5f);
    addCard("Far", -5., 0.5f);

    const Rendered colorOnly = renderColorAndDeep(false, compactionOff());
    const Rendered both = renderColorAndDeep(true, compactionOff());

    ASSERT_EQ(static_cast<std::size_t>(kSize * kSize), colorOnly.color.size());
    ASSERT_EQ(colorOnly.color.size(), both.color.size());
    for (std::size_t i = 0; i < colorOnly.color.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(colorOnly.color[i][c], both.color[i][c], 1e-4f) << "channel " << c << " of pixel " << i;
        }
    }
}

// Until a frame is drawn the buffer hands out why it has no samples, which the host shows as the deep output's error.
TEST_P(NatronUtilityDeep, AnUndrawnBufferHandsOutWhyItHasNoSamples)
{
    if (!available()) {
        return;
    }
    UtilityDeepBuffer buffer(SdfPath("/aov_deep"));

    ASSERT_TRUE(buffer.Allocate(GfVec3i(kSize, kSize, 1), HdFormatFloat32Vec4, false));

    UtilityDeepFilm film(buffer, wavefrontBaseAovs(), std::string(), UtilityDeepSettings());

    buffer.Resolve();

    const VtValue resource = buffer.GetResource(false);

    ASSERT_TRUE(resource.IsHolding<std::string>());
    EXPECT_FALSE(resource.UncheckedGet<std::string>().empty());
    EXPECT_EQ(resource.UncheckedGet<std::string>(), buffer.describeState());
}

// The samples are built when the frame is drawn, on the frame's thread, and a cancel set by then leaves none: the
// host's read after a cancel never waits on a whole frame's build.
TEST_P(NatronUtilityDeep, ACancelledFrameBuildsNoSamples)
{
    if (!available()) {
        return;
    }
    addCard("A", 0., 0.5f);

    UtilityDeepBuffer buffer(SdfPath("/aov_deep"));

    ASSERT_TRUE(buffer.Allocate(GfVec3i(kSize, kSize, 1), HdFormatFloat32Vec4, false));

    const std::atomic<bool> cancelled(true);
    UtilityDeepFilm film(buffer, wavefrontBaseAovs(), std::string(), UtilityDeepSettings(), &cancelled);

    film.frameDrawn();

    const VtValue resource = buffer.GetResource(false);

    ASSERT_TRUE(resource.IsHolding<std::string>());
    EXPECT_NE(std::string::npos, resource.UncheckedGet<std::string>().find("cancelled")) << resource.UncheckedGet<std::string>();

    const std::atomic<bool> running(false);
    UtilityDeepFilm next(buffer, wavefrontBaseAovs(), std::string(), UtilityDeepSettings(), &running);

    drawFilm(next);
    EXPECT_TRUE(buffer.GetResource(false).IsHolding<HydraDeepBuffer>());
}

// Without the Vulkan backend there is no GPU executor to run the Gpu cases on, and the bundled gtest cannot record a
// skip, so they are not registered rather than passing with nothing run.
#ifdef NATRON_HAVE_GPU
INSTANTIATE_TEST_CASE_P(Backends, NatronUtilityDeep, ::testing::Values(Backend::Cpu, Backend::Gpu));
#else
INSTANTIATE_TEST_CASE_P(Backends, NatronUtilityDeep, ::testing::Values(Backend::Cpu));
#endif

TEST(HydraDeepBufferValidity, RejectsOffsetsAndChannelsThatDoNotCoverTheSamples)
{
    const auto make = [](std::uint32_t countA, std::uint32_t countB, std::size_t samplesPerChannel) {
        HydraDeepBuffer deep;
        std::shared_ptr<HydraDeepSamples> samples(new HydraDeepSamples);

        deep.width = 2;
        deep.height = 1;
        deep.channelNames = { "Z", "ZBack", "A" };
        samples->sampleCounts = { countA, countB };
        samples->offsets = { 0, countA };
        samples->channels.assign(3, std::vector<float>(samplesPerChannel, 0.f));
        deep.samples = samples;

        return deep;
    };

    EXPECT_TRUE(make(2, 1, 3).valid());
    EXPECT_EQ(std::string(), make(2, 1, 3).invalidReason());
    EXPECT_FALSE(make(2, 1, 2).valid());
    EXPECT_FALSE(make(2, 1, 2).invalidReason().empty());

    HydraDeepBuffer noOffsets = make(2, 1, 3);
    std::shared_ptr<HydraDeepSamples> trimmed(new HydraDeepSamples(*noOffsets.samples));

    trimmed->offsets.clear();
    noOffsets.samples = trimmed;
    EXPECT_FALSE(noOffsets.valid());

    HydraDeepBuffer pastEnd = make(2, 1, 3);
    std::shared_ptr<HydraDeepSamples> moved(new HydraDeepSamples(*pastEnd.samples));

    moved->offsets[1] = 100;
    pastEnd.samples = moved;
    EXPECT_FALSE(pastEnd.valid());

    HydraDeepBuffer overflow = make(2, 1, 3);
    std::shared_ptr<HydraDeepSamples> wrapped(new HydraDeepSamples(*overflow.samples));

    wrapped->offsets[1] = UINT64_MAX;
    overflow.samples = wrapped;
    EXPECT_FALSE(overflow.valid());
}

// The deep AOV's binding says which channels the delegate gives and whether the flat AOVs beside it are read.
TEST(UtilityDeepBindingSettings, ReadsTheContentAndFlatUnreadKeys)
{
    UtilityDeepSettings settings;
    HdAovSettingsMap aovSettings;

    settings.opacityOnly = true;
    settings.flatUnread = true;
    utilityDeepBindingSettings(aovSettings, &settings);
    EXPECT_FALSE(settings.opacityOnly);
    EXPECT_FALSE(settings.flatUnread);

    aovSettings[TfToken(kHydraDeepAovSettingContent)] = VtValue(std::string(kHydraDeepAovContentOpacity));
    aovSettings[TfToken(kHydraDeepAovSettingFlatUnread)] = VtValue(true);
    utilityDeepBindingSettings(aovSettings, &settings);
    EXPECT_TRUE(settings.opacityOnly);
    EXPECT_TRUE(settings.flatUnread);

    aovSettings[TfToken(kHydraDeepAovSettingContent)] = VtValue(TfToken(kHydraDeepAovContentOpacity));
    aovSettings[TfToken(kHydraDeepAovSettingFlatUnread)] = VtValue(std::string("true"));
    utilityDeepBindingSettings(aovSettings, &settings);
    EXPECT_TRUE(settings.opacityOnly);
    EXPECT_FALSE(settings.flatUnread);

    aovSettings[TfToken(kHydraDeepAovSettingContent)] = VtValue(std::string("full"));
    utilityDeepBindingSettings(aovSettings, &settings);
    EXPECT_FALSE(settings.opacityOnly);

    UtilityDeepSettings unread;
    unread.flatUnread = true;
    EXPECT_FALSE(unread == UtilityDeepSettings());
}
