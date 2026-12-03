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
#include <pxr/usd/sdf/path.h>

#include "Global/Macros.h"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"
#include "Engine/Nodes/Scene/Utility/WavefrontCpu.h"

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

    virtual const WavefrontDeepBins* deepBins() const OVERRIDE
    {
        return &_bins;
    }

    std::uint32_t used(std::uint32_t x,
                       std::uint32_t y) const
    {
        return static_cast<std::uint32_t>(_bins.pixel(x, y)[kKernelDeepBinsUsed]);
    }

    // The share of the pixel's samples the bin covers.
    float alpha(std::uint32_t x,
                std::uint32_t y,
                std::uint32_t bin) const
    {
        return _bins.bin(x, y, bin)[kKernelDeepAlpha] / _bins.pixel(x, y)[kKernelDeepPixelWeight];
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
        return _bins.bin(x, y, bin)[kKernelDeepColor] / _bins.pixel(x, y)[kKernelDeepPixelWeight];
    }

    // The weighted mean of component of aov over the fragments of the bin, for an AOV that adds weighted.
    float aovMean(std::uint32_t x,
                  std::uint32_t y,
                  std::uint32_t bin,
                  UtilityAov aov,
                  std::uint32_t component) const
    {
        const float* at = _bins.bin(x, y, bin);

        return at[kKernelDeepBinFloats + aovOffset(aov) + component] / at[kKernelDeepWeightSum];
    }

    // An id AOV of the bin, which the bin keeps as the bits of an int.
    std::int32_t id(std::uint32_t x,
                    std::uint32_t y,
                    std::uint32_t bin,
                    UtilityAov aov) const
    {
        std::int32_t value = 0;

        std::memcpy(&value, _bins.bin(x, y, bin) + kKernelDeepBinFloats + aovOffset(aov), sizeof(value));

        return value;
    }

private:
    std::size_t aovOffset(UtilityAov aov) const
    {
        return kernelDataAovStart(wavefrontDeepAovs(_aovs), static_cast<std::uint32_t>(utilityAovIndex(aov)));
    }

    WavefrontAovs _aovs;
    WavefrontDeepBins _bins;
    std::vector<float> _storage;
};

class NatronUtilityDeep : public ::testing::Test {
protected:
    void SetUp() OVERRIDE
    {
        _nextPrimId = 1;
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

    void render(DeepFilm& film)
    {
        GfFrustum camera;

        camera.SetOrthographic(-kHalfSize, kHalfSize, -kHalfSize, kHalfSize, 1., 100.);
        camera.SetPosition(GfVec3d(0., 0., kCameraZ));

        WavefrontFrame frame;

        frame.worldToView = camera.ComputeViewMatrix();
        frame.projection = camera.ComputeProjectionMatrix();
        frame.window.width = kSize;
        frame.window.height = kSize;
        frame.sampling.samplesPerSide = 1;
        frame.sampling.filter = eKernelPixelFilterBox;
        frame.sampling.filterWidth = 1.f;
        frame.sampling.seed = 11;
        frame.reflectionDepth = 2;
        frame.maxRayDepth = 8;

        WavefrontCpu executor;
        const UtilityScene::Snapshot snapshot = _scene.snapshot();
        const std::atomic<bool> stop(false);

        ASSERT_TRUE(executor.render(snapshot, frame, film, stop, 2));
    }

    UtilityScene _scene;
    int _nextPrimId = 1;
};

} // anon namespace

TEST_F(NatronUtilityDeep, TwoHalfOpaqueCardsGiveTwoSamplesAtTheirDepths)
{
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

TEST_F(NatronUtilityDeep, AnOpaqueCardBehindAddsOneSampleAndEndsTheRay)
{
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

TEST_F(NatronUtilityDeep, OverflowMergesTheClosestPair)
{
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
        }
    }
}

TEST_F(NatronUtilityDeep, EverySampleCarriesTheBoundNormalAndPrimId)
{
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
                EXPECT_NEAR(0., film.aovMean(x, y, bin, UtilityAov::N, 0), kTolerance);
                EXPECT_NEAR(0., film.aovMean(x, y, bin, UtilityAov::N, 1), kTolerance);
                EXPECT_NEAR(1., std::fabs(film.aovMean(x, y, bin, UtilityAov::N, 2)), kTolerance);
                EXPECT_EQ(static_cast<std::int32_t>(bin) + 1, film.id(x, y, bin, UtilityAov::PrimId));
            }
        }
    }
}

TEST_F(NatronUtilityDeep, AMergedSampleKeepsTheIdOfTheHigherCoverage)
{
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

TEST_F(NatronUtilityDeep, WithNoAovsBoundABinIsItsBaseFloats)
{
    addCard("Near", 0., 0.5f);
    addCard("Far", -5., 0.5f);

    WavefrontAovs aovs;

    aovs.set(UtilityAov::Deep, true);

    DeepFilm film(32, aovs);

    EXPECT_EQ(0u, wavefrontDeepAovFloats(aovs));
    EXPECT_EQ(static_cast<std::size_t>(kKernelDeepBinFloats), film.bins().binFloats());
    EXPECT_EQ(kKernelDeepHeaderFloats + 32 * static_cast<std::size_t>(kKernelDeepBinFloats), film.bins().pixelFloats());
    render(film);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            EXPECT_EQ(2u, film.used(x, y)) << x << ", " << y;
        }
    }
}
