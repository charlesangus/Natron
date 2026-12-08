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

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/gf/vec4h.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/usd/sdf/path.h>

#include "Engine/Nodes/Scene/LiveTextureImage.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilityTextures.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Nodes/Scene/Utility/GpuTracer.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#include "Gpu/GpuTestDevice.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
const int kFrameSize = 16;

// Odd, unequal sizes, so that every level of each chain clamps at some edge.
const int kSizes[3][2] = { { 37, 21 }, { 16, 16 }, { 9, 30 } };

bool
writeTexture(const std::string& path,
             int width,
             int height,
             int seed)
{
    std::vector<unsigned char> bytes;

    for (int i = 0; i < width * height; ++i) {
        for (int c = 0; c < 4; ++c) {
            bytes.push_back(static_cast<unsigned char>((i * 37 + c * 61 + seed * 101 + (i * i) % 23) & 0xff));
        }
    }

    HioImage::StorageSpec spec;

    spec.width = width;
    spec.height = height;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const HioImageSharedPtr image = HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

// Three triangles side by side, each emitting a texture of its own.
class ThreeTextures {
public:
    explicit ThreeTextures(const QTemporaryDir& dir)
        : _dir(dir)
    {
        for (int i = 0; i < 3; ++i) {
            const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/Triangle" + std::to_string(i)), 3);
            const float x = 2.5f * (i - 1);

            scene.setTopology(id,
                              VtVec3fArray { GfVec3f(x - 1.f, -1.f, 0.f), GfVec3f(x + 1.f, -1.f, 0.f), GfVec3f(x, 1.f, 0.f) },
                              VtVec3iArray { GfVec3i(0, 1, 2) });
            scene.setInstances(id, { GfMatrix4d(1.) });
            scene.setSt(id, true, UtilityScene::eColorBindingVertex, VtVec2fArray { GfVec2f(0.f, 0.f), GfVec2f(1.f, 0.f), GfVec2f(0.5f, 1.f) });
            scene.setMaterialId(id, SdfPath("/Material" + std::to_string(i)));
        }
    }

    // Points texture i at a new file of the given size.
    bool setTexture(int i,
                    int width,
                    int height,
                    int seed)
    {
        const std::string path = _dir.filePath(QString::fromUtf8("texture%1_%2.png").arg(i).arg(seed)).toStdString();

        if (!writeTexture(path, width, height, seed)) {
            return false;
        }
        setAsset(i, path);

        return true;
    }

    // Points texture i at asset.
    void setAsset(int i,
                  const std::string& asset)
    {
        UtilityTextureRef texture;

        texture.asset = asset;
        texture.colorSpace = UtilityTextureRef::eColorSpaceRaw;

        UtilityMaterialDesc material;

        material.diffuseColor = GfVec3f(0.f);
        material.textureRefs.push_back(texture);
        material.textures[UtilityMaterialDesc::eSlotEmissiveColor] = 0;
        scene.setMaterial(SdfPath("/Material" + std::to_string(i)), std::make_shared<const UtilityMaterialDesc>(material));
    }

    UtilityScene scene;

private:
    const QTemporaryDir& _dir;
};

// The bytes of a width by height full-size level an 8-bit file loads to, half-float RGBA.
std::size_t
baseBytes(int width,
          int height)
{
    return static_cast<std::size_t>(width) * height * sizeof(GfVec4h);
}

// Each image's levels are the same bit for bit: the full-size level is copied, and a mip of a half image rounds its
// float mean to half the same way on either side. A float image's mips are the same within float rounding.
void
expectSameTexels(const KernelShadeBuffers& expected,
                 const std::vector<unsigned char>& actual)
{
    ASSERT_EQ(expected.texelBytes, actual.size());

    for (std::size_t image = 0; image < expected.imageCount; ++image) {
        const std::uint32_t* record = expected.images + 4 * image;
        const bool storesFloat = (record[2] & kKernelImageFloatTexels) != 0;
        const std::size_t texelBytes = storesFloat ? sizeof(GfVec4f) : sizeof(GfVec4h);
        const std::size_t base = static_cast<std::size_t>(record[0]) * record[1];
        const std::size_t chain = utilityMipChainTexels(static_cast<int>(record[0]), static_cast<int>(record[1]));
        const std::size_t first = static_cast<std::size_t>(record[3]) * WavefrontShadeTables::kTexelUnitBytes;

        if (!base) {
            continue;
        }
        ASSERT_LE(first + chain * texelBytes, actual.size()) << "image " << image;

        const unsigned char* want = expected.texels + first;
        const unsigned char* got = actual.data() + first;

        if (!storesFloat) {
            EXPECT_EQ(0, std::memcmp(want, got, chain * texelBytes)) << "image " << image;
            continue;
        }
        EXPECT_EQ(0, std::memcmp(want, got, base * texelBytes)) << "image " << image;
        for (std::size_t i = base; i < chain; ++i) {
            const GfVec4f a = utilityTexelAt(want, true, i);
            const GfVec4f b = utilityTexelAt(got, true, i);

            for (int c = 0; c < 4; ++c) {
                ASSERT_NEAR(a[c], b[c], 1e-6f * std::max(1.f, std::fabs(a[c]))) << "image " << image << " texel " << i << " channel " << c;
            }
        }
    }
}

GfVec4f
widen(const GfVec4h& v)
{
    return GfVec4f(float(v[0]), float(v[1]), float(v[2]), float(v[3]));
}

GfVec4h
narrow(const GfVec4f& v)
{
    return GfVec4h(GfHalf(v[0]), GfHalf(v[1]), GfHalf(v[2]), GfHalf(v[3]));
}

// A width by height live plate holding a ramp whose top-right texel is past half's range, and its URI.
std::string
insertHdrPlate(int width,
               int height)
{
    std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(width, height);

    if (!buffer) {
        return std::string();
    }
    for (int y = 0; y < height; ++y) {
        float* row = buffer->getRow(y);

        for (int x = 0; x < width; ++x) {
            row[4 * x + 0] = 0.1f * x + 0.01f * y;
            row[4 * x + 1] = 1.f / (1.f + x + y);
            row[4 * x + 2] = (x == width - 1 && y == height - 1) ? 100000.f : 3.f;
            row[4 * x + 3] = 1.f;
        }
    }

    const std::string uri = LiveTextureSource::makeUri("Hdr1", "rgba", 0x71510ULL);

    LiveTextureStore::instance().insert(uri, buffer);

    return uri;
}
} // anon namespace

TEST(NatronUtilityTexelTable, ImageMipsAreBoxFilteredOnFirstUseAndKept)
{
    QTemporaryDir dir;
    const std::string path = dir.filePath(QString::fromUtf8("odd.png")).toStdString();

    ASSERT_TRUE(writeTexture(path, 7, 3, 1));

    UtilityTexturePool pool;
    std::string error;
    const UtilityTextureImageConstPtr image = pool.loadImage(path, UtilityTextureRef::eColorSpaceRaw, &error);

    ASSERT_TRUE(bool(image)) << error;
    EXPECT_EQ(3, image->levels);
    EXPECT_NE(0u, image->serial);
    // An 8-bit file stores half.
    EXPECT_FALSE(image->storesFloat);
    EXPECT_TRUE(image->texels.empty());
    ASSERT_EQ(21u, image->halfTexels.size());
    EXPECT_EQ(sizeof(GfVec4h), image->texelBytes());

    const unsigned char* bytes = image->mips();

    ASSERT_TRUE(bytes != nullptr);
    EXPECT_EQ(bytes, image->mips());

    // 7 by 3 halves to 3 by 1, then to 1 by 1; the last column and row clamp to the edge. Each mean is taken in
    // float and stored half.
    const GfVec4h* full = image->halfTexels.data();
    const GfVec4h* mips = reinterpret_cast<const GfVec4h*>(bytes);

    for (int x = 0; x < 3; ++x) {
        const GfVec4h expected = narrow(0.25f * (widen(full[2 * x]) + widen(full[2 * x + 1]) + widen(full[7 + 2 * x]) + widen(full[7 + 2 * x + 1])));

        EXPECT_EQ(0, std::memcmp(&expected, &mips[x], sizeof(GfVec4h))) << x;
    }

    const GfVec4h last = narrow(0.25f * (widen(mips[0]) + widen(mips[1]) + widen(mips[0]) + widen(mips[1])));

    EXPECT_EQ(0, std::memcmp(&last, &mips[3], sizeof(GfVec4h)));

    const UtilityTextureImage copy = *image;

    EXPECT_EQ(0, std::memcmp(copy.mips(), mips, 4 * sizeof(GfVec4h)));

    const std::atomic<bool> stop(true);
    UtilityTextureImage unbuilt;

    unbuilt.width = 4;
    unbuilt.height = 4;
    unbuilt.storesFloat = true;
    unbuilt.texels.assign(16, GfVec4f(1.f));
    EXPECT_TRUE(unbuilt.mips(&stop) == nullptr);
    EXPECT_TRUE(unbuilt.mips() != nullptr);
}

TEST(NatronUtilityTexelTable, ChangingOneTextureRepacksToWhatAFreshTableHolds)
{
    QTemporaryDir dir;
    ThreeTextures textures(dir);

    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(textures.setTexture(i, kSizes[i][0], kSizes[i][1], i));
    }

    WavefrontShadeTables kept;

    ASSERT_TRUE(kept.update(textures.scene.snapshot()));

    const std::uint64_t before = kept.texelVersion();

    ASSERT_TRUE(textures.setTexture(1, kSizes[1][0], kSizes[1][1], 7));
    ASSERT_TRUE(kept.update(textures.scene.snapshot()));
    EXPECT_NE(before, kept.texelVersion());

    WavefrontShadeTables fresh;

    ASSERT_TRUE(fresh.update(textures.scene.snapshot()));

    const KernelShadeBuffers a = kept.buffers();
    const KernelShadeBuffers b = fresh.buffers();

    ASSERT_EQ(3u, a.imageCount);
    ASSERT_EQ(b.imageCount, a.imageCount);
    EXPECT_EQ(0, std::memcmp(a.images, b.images, 4 * a.imageCount * sizeof(std::uint32_t)));
    ASSERT_EQ(b.texelBytes, a.texelBytes);
    EXPECT_EQ(0, std::memcmp(a.texels, b.texels, a.texelBytes));

    // Another size moves the textures after it, and the table is packed anew.
    ASSERT_TRUE(textures.setTexture(0, 11, 5, 9));
    ASSERT_TRUE(kept.update(textures.scene.snapshot()));

    WavefrontShadeTables resized;

    ASSERT_TRUE(resized.update(textures.scene.snapshot()));
    ASSERT_EQ(resized.buffers().texelBytes, kept.buffers().texelBytes);
    EXPECT_EQ(0, std::memcmp(kept.buffers().texels, resized.buffers().texels, kept.buffers().texelBytes));
}

// 8-bit files store half: the table holds 8 bytes a texel, every level included, and no record is flagged float.
TEST(NatronUtilityTexelTable, AnLdrSetTakesHalfTheBytesOfFloat)
{
    QTemporaryDir dir;
    ThreeTextures textures(dir);
    std::size_t chains = 0;

    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(textures.setTexture(i, kSizes[i][0], kSizes[i][1], i));
        chains += utilityMipChainTexels(kSizes[i][0], kSizes[i][1]);
    }

    WavefrontShadeTables tables;

    ASSERT_TRUE(tables.update(textures.scene.snapshot()));

    const KernelShadeBuffers buffers = tables.buffers();

    ASSERT_EQ(3u, buffers.imageCount);
    EXPECT_EQ(chains * sizeof(GfVec4h), buffers.texelBytes);
    EXPECT_EQ(chains * sizeof(GfVec4f), 2 * buffers.texelBytes);
    for (std::size_t i = 0; i < buffers.imageCount; ++i) {
        EXPECT_EQ(0u, buffers.images[4 * i + 2] & kKernelImageFloatTexels) << i;
    }
}

// A plate with a value past half's range stores float, flagged in its record, between two that store half, and
// each image's texels read back as stored.
TEST(NatronUtilityTexelTable, AnImagePastHalfRangeKeepsFloatBesideHalfOnes)
{
    std::string error;

    ASSERT_TRUE(SceneCaches::registerLiveTextures(&error)) << error;

    QTemporaryDir dir;
    ThreeTextures textures(dir);

    ASSERT_TRUE(textures.setTexture(0, kSizes[0][0], kSizes[0][1], 0));
    ASSERT_TRUE(textures.setTexture(2, kSizes[2][0], kSizes[2][1], 2));

    const std::string uri = insertHdrPlate(kSizes[1][0], kSizes[1][1]);

    ASSERT_FALSE(uri.empty());
    textures.setAsset(1, uri);

    WavefrontShadeTables tables;
    const bool updated = tables.update(textures.scene.snapshot());

    LiveTextureStore::instance().clear();
    ASSERT_TRUE(updated);

    const KernelShadeBuffers buffers = tables.buffers();

    ASSERT_EQ(3u, buffers.imageCount);

    std::size_t units = 0;

    for (std::size_t i = 0; i < 3; ++i) {
        const std::uint32_t* record = buffers.images + 4 * i;
        const bool storesFloat = (record[2] & kKernelImageFloatTexels) != 0;

        EXPECT_EQ(i == 1, storesFloat) << i;
        EXPECT_EQ(static_cast<std::uint32_t>(utilityMipLevels(kSizes[i][0], kSizes[i][1])), record[2] & kKernelImageLevels) << i;
        units += utilityMipChainTexels(kSizes[i][0], kSizes[i][1]) * (storesFloat ? 2 : 1);
    }
    EXPECT_EQ(units * WavefrontShadeTables::kTexelUnitBytes, buffers.texelBytes);

    const std::uint32_t* hdr = buffers.images + 4;
    const unsigned char* texels = buffers.texels + static_cast<std::size_t>(hdr[3]) * WavefrontShadeTables::kTexelUnitBytes;
    const std::size_t last = static_cast<std::size_t>(kSizes[1][0]) * kSizes[1][1] - 1;

    EXPECT_EQ(100000.f, utilityTexelAt(texels, true, last)[2]);
    EXPECT_EQ(0.1f * 3 + 0.01f * 2, utilityTexelAt(texels, true, 2 * kSizes[1][0] + 3)[0]);
}

#ifdef NATRON_HAVE_GPU

namespace {
class NatronUtilityTexelTableGpu : public gputest::SkippableTest {
protected:
    void SetUp() override
    {
        const gpu::GpuStatus s = gputest::createDevice(_device);

        GPUTEST_DEVICE_OR_SKIP_TEST(s.ok(), s.message);

        const std::string missing = GpuTracer::missingRayQuerySupport(*_device);

        if (!missing.empty()) {
            GPUTEST_SKIP_TEST() << missing;
        }
        _registry.reset(new gpu::GpuKernelRegistry(*_device));
        _pool.reset(new gpu::GpuBufferPool(*_device));
        _executor.reset(new WavefrontGpu(*_registry, *_pool, std::make_shared<int>(0)));
    }

    void TearDown() override
    {
        _executor.reset();
        if (_device) {
            EXPECT_TRUE(WavefrontGpu::waitForWarmUps(*_device, std::chrono::milliseconds(60000)));
            _device->waitIdle();
        }
        _pool.reset();
        _registry.reset();
        _device.reset();
        _check.expectClean("the test");
    }

    // Draws one frame of the scene, which uploads its texel table.
    bool draw(const UtilityScene& scene)
    {
        GfFrustum camera;

        camera.SetPerspective(30., 1., 1., 100.);
        camera.SetPosition(GfVec3d(0., 0., 12.));

        WavefrontFrame frame;

        frame.worldToView = camera.ComputeViewMatrix();
        frame.projection = camera.ComputeProjectionMatrix();
        frame.window.width = kFrameSize;
        frame.window.height = kFrameSize;

        ColourFilm film;
        const std::atomic<bool> stop(false);

        return _executor->render(scene.snapshot(), frame, film, stop, 2);
    }

    class ColourFilm : public WavefrontFilm {
    public:
        void writeTile(const WavefrontTile&) override { }
    };

    gputest::ValidationCheck _check;
    std::unique_ptr<gpu::GpuDevice> _device;
    std::unique_ptr<gpu::GpuKernelRegistry> _registry;
    std::unique_ptr<gpu::GpuBufferPool> _pool;
    std::unique_ptr<WavefrontGpu> _executor;
};
} // anon namespace

GPU_TEST_F(NatronUtilityTexelTableGpu, TheDeviceBuildsTheMipsTheHostWouldAndReuploadsOnlyWhatChanged)
{
    QTemporaryDir dir;
    ThreeTextures textures(dir);
    std::size_t allBase = 0;

    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(textures.setTexture(i, kSizes[i][0], kSizes[i][1], i));
        allBase += baseBytes(kSizes[i][0], kSizes[i][1]);
    }
    ASSERT_TRUE(draw(textures.scene)) << _executor->status().message;
    // Only the full-size levels cross from the host, half-float: half the bytes float RGBA would take.
    EXPECT_EQ(allBase, _executor->texelBytesUploaded());
    EXPECT_EQ(allBase * 2, (static_cast<std::size_t>(kSizes[0][0]) * kSizes[0][1] + static_cast<std::size_t>(kSizes[1][0]) * kSizes[1][1] + static_cast<std::size_t>(kSizes[2][0]) * kSizes[2][1]) * sizeof(GfVec4f));

    std::vector<unsigned char> device;

    ASSERT_TRUE(_executor->texelsForTesting(&device));
    {
        WavefrontShadeTables host;

        ASSERT_TRUE(host.update(textures.scene.snapshot()));
        expectSameTexels(host.buffers(), device);
    }

    // The same scene again uploads nothing.
    ASSERT_TRUE(draw(textures.scene)) << _executor->status().message;
    EXPECT_EQ(allBase, _executor->texelBytesUploaded());

    // One texture of the same size: its full-size level alone goes up.
    ASSERT_TRUE(textures.setTexture(1, kSizes[1][0], kSizes[1][1], 7));
    ASSERT_TRUE(draw(textures.scene)) << _executor->status().message;
    EXPECT_EQ(allBase + baseBytes(kSizes[1][0], kSizes[1][1]), _executor->texelBytesUploaded());
    ASSERT_TRUE(_executor->texelsForTesting(&device));
    {
        WavefrontShadeTables host;

        ASSERT_TRUE(host.update(textures.scene.snapshot()));
        expectSameTexels(host.buffers(), device);
    }

    // Another size repacks every texture.
    const std::uint64_t beforeResize = _executor->texelBytesUploaded();

    ASSERT_TRUE(textures.setTexture(2, 12, 5, 11));
    ASSERT_TRUE(draw(textures.scene)) << _executor->status().message;
    EXPECT_EQ(beforeResize + baseBytes(kSizes[0][0], kSizes[0][1]) + baseBytes(kSizes[1][0], kSizes[1][1]) + baseBytes(12, 5), _executor->texelBytesUploaded());
    ASSERT_TRUE(_executor->texelsForTesting(&device));
    {
        WavefrontShadeTables host;

        ASSERT_TRUE(host.update(textures.scene.snapshot()));
        expectSameTexels(host.buffers(), device);
    }
}

// A float image between half ones: the device builds each image's mips in its own format, and the samples the
// device shades from them are the host's.
GPU_TEST_F(NatronUtilityTexelTableGpu, ADeviceTableMixingFloatAndHalfImagesIsTheHosts)
{
    std::string error;

    ASSERT_TRUE(SceneCaches::registerLiveTextures(&error)) << error;

    QTemporaryDir dir;
    ThreeTextures textures(dir);

    ASSERT_TRUE(textures.setTexture(0, kSizes[0][0], kSizes[0][1], 0));
    ASSERT_TRUE(textures.setTexture(2, kSizes[2][0], kSizes[2][1], 2));

    const std::string uri = insertHdrPlate(kSizes[1][0], kSizes[1][1]);

    ASSERT_FALSE(uri.empty());
    textures.setAsset(1, uri);

    const bool drawn = draw(textures.scene);
    WavefrontShadeTables host;
    const bool updated = host.update(textures.scene.snapshot());

    LiveTextureStore::instance().clear();
    ASSERT_TRUE(drawn) << _executor->status().message;
    ASSERT_TRUE(updated);
    EXPECT_EQ(baseBytes(kSizes[0][0], kSizes[0][1]) + 2 * baseBytes(kSizes[1][0], kSizes[1][1]) + baseBytes(kSizes[2][0], kSizes[2][1]), _executor->texelBytesUploaded());

    std::vector<unsigned char> device;

    ASSERT_TRUE(_executor->texelsForTesting(&device));
    EXPECT_NE(0u, host.buffers().images[6] & kKernelImageFloatTexels);
    expectSameTexels(host.buffers(), device);
}

#endif // NATRON_HAVE_GPU
