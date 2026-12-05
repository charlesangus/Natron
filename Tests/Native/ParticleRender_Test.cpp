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
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "NativePluginIdentity.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoImageSampler.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Particles/ParticleRender.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// RGBA pixels over bounds, rows bottom to top.
struct Canvas {
    RectI bounds;
    std::vector<float> pixels;

    float at(int x,
             int y,
             int c) const
    {
        return pixels[((std::size_t)(y - bounds.y1) * (std::size_t)bounds.width() + (std::size_t)(x - bounds.x1)) * 4 + (std::size_t)c];
    }

    double total(int c) const
    {
        double sum = 0.;
        for (std::size_t i = (std::size_t)c; i < pixels.size(); i += 4) {
            sum += pixels[i];
        }

        return sum;
    }
};

ParticleRenderParticle
particle(double x,
         double y,
         float radius,
         float r,
         float g,
         float b,
         float alpha,
         std::int64_t id = 0)
{
    ParticleRenderParticle p;
    p.x = x;
    p.y = y;
    p.radius = radius;
    p.colour[0] = r;
    p.colour[1] = g;
    p.colour[2] = b;
    p.alpha = alpha;
    p.id = id;

    return p;
}

// A camera at (0, 0, distance) looking down -Z onto a 100 x 100 frame: a world point at depth d
// lands at 50 + 100 x / d, 50 + 100 y / d.
ParticleRenderParams
cameraParams(double distance)
{
    const std::array<double, 16> cameraToWorld = {
        1., 0., 0., 0.,
        0., 1., 0., 0.,
        0., 0., 1., 0.,
        0., 0., distance, 1.
    };
    const std::array<double, 16> cameraToFrame = {
        1., 0., 0., 0.,
        0., 1., 0., 0.,
        -0.5, -0.5, 0., -1.,
        0., 0., 1., 0.
    };
    ParticleRenderParams params;

    EXPECT_TRUE(particleRenderCamera(cameraToWorld, cameraToFrame, 100., 100., &params.camera));
    params.useCamera = true;

    return params;
}

ParticleRenderParticle
worldParticle(double x,
              double y,
              double z,
              float radius,
              float r,
              float g,
              float b,
              std::int64_t id = 0)
{
    ParticleRenderParticle p = particle(x, y, radius, r, g, b, 1.f, id);
    p.z = z;

    return p;
}

// The alpha-weighted centre of the canvas.
void
alphaCentroid(const Canvas& canvas,
              double* x,
              double* y)
{
    double sum = 0.;
    double sx = 0.;
    double sy = 0.;
    for (int j = canvas.bounds.y1; j < canvas.bounds.y2; ++j) {
        for (int i = canvas.bounds.x1; i < canvas.bounds.x2; ++i) {
            const double a = canvas.at(i, j, 3);
            sum += a;
            sx += a * (i + 0.5);
            sy += a * (j + 0.5);
        }
    }
    *x = (sum > 0.) ? sx / sum : 0.;
    *y = (sum > 0.) ? sy / sum : 0.;
}
} // namespace

class ParticleRenderTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    // Splats particles over a width x height canvas filled with fill, drawing over window (the
    // whole canvas when null).
    static Canvas splat(const std::vector<ParticleRenderParticle>& particles,
                        const ParticleRenderParams& params,
                        int width,
                        int height,
                        const GeoImageSampler* sprite = nullptr,
                        RectI window = RectI(),
                        float fill = 0.f,
                        int threads = 4)
    {
        Canvas canvas;
        canvas.bounds = RectI(0, 0, width, height);
        canvas.pixels.assign((std::size_t)width * (std::size_t)height * 4, fill);
        if (window.isNull()) {
            window = canvas.bounds;
        }
        ParticleRenderTarget target;
        target.pixels = canvas.pixels.data();
        target.bounds = canvas.bounds;
        target.nComps = 4;
        RenderCancellation cancel([] { return false; });

        EXPECT_TRUE(particleRenderSplat(particles, sprite, params, window, target, cancel, threads));

        return canvas;
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    NodePtr wrangle(const NodePtr& input,
                    const std::string& snippet)
    {
        NodePtr node = add(PLUGINID_NATRON_GEOWRANGLE);

        if (!node) {
            return node;
        }
        connectNodes(input, node, 0, true);
        KnobStringPtr code = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kGeoWrangleParamSnippet));
        KnobChoicePtr runOver = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoWrangleParamRunOver));
        EXPECT_TRUE(code != NULL);
        EXPECT_TRUE(runOver != NULL);
        if (code && runOver) {
            code->setValue(snippet);
            runOver->setValue(0);
        }

        return node;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleRenderTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLERENDER, 1, "ParticleRender");
}

TEST_F(ParticleRenderTest, OneParticleIsADiscOfItsRadiusAndColour)
{
    ParticleRenderParams params;
    const std::vector<ParticleRenderParticle> particles = { particle(16.5, 16.5, 5.f, 1.f, 0.5f, 0.25f, 0.8f) };
    const Canvas canvas = splat(particles, params, 33, 33);

    // Premultiplied: Cd times Alpha.
    const float expected[4] = { 0.8f, 0.4f, 0.2f, 0.8f };
    for (int c = 0; c < 4; ++c) {
        EXPECT_FLOAT_EQ(expected[c], canvas.at(16, 16, c));
        // Pixel centres 4 pixels away along each axis and diagonally are inside.
        EXPECT_FLOAT_EQ(expected[c], canvas.at(20, 16, c));
        EXPECT_FLOAT_EQ(expected[c], canvas.at(16, 12, c));
        EXPECT_FLOAT_EQ(expected[c], canvas.at(19, 19, c));
    }
    // The edge, at the radius, is half covered; a pixel past it is empty.
    EXPECT_NEAR(0.4, canvas.at(21, 16, 3), 1e-5);
    EXPECT_EQ(0.f, canvas.at(22, 16, 3));
    EXPECT_EQ(0.f, canvas.at(16, 22, 3));
    EXPECT_EQ(0.f, canvas.at(20, 20, 3));
    // The area is that of a disc of radius 5.
    EXPECT_NEAR(M_PI * 25. * 0.8, canvas.total(3), M_PI * 25. * 0.8 * 0.05);
}

TEST_F(ParticleRenderTest, AGaussianFadesToNearlyNothingAtItsRadius)
{
    ParticleRenderParams params;
    params.shape = eParticleRenderShapeGaussian;
    const std::vector<ParticleRenderParticle> particles = { particle(16.5, 16.5, 9.f, 1.f, 1.f, 1.f, 1.f) };
    const Canvas canvas = splat(particles, params, 33, 33);

    const float centre = canvas.at(16, 16, 3);
    const float half = canvas.at(20, 16, 3);
    const float edge = canvas.at(25, 16, 3);
    EXPECT_GT(centre, 0.9f);
    EXPECT_LE(centre, 1.f);
    EXPECT_LT(half, centre);
    EXPECT_GT(half, edge);
    EXPECT_LT(edge, 0.02f);
    EXPECT_EQ(0.f, canvas.at(30, 16, 3));
}

TEST_F(ParticleRenderTest, OverlappingParticlesSumInAdditive)
{
    ParticleRenderParams params;
    params.blend = eParticleRenderBlendAdditive;
    const std::vector<ParticleRenderParticle> particles = {
        particle(8.5, 8.5, 3.f, 1.f, 0.f, 0.f, 0.5f, 1),
        particle(8.5, 8.5, 3.f, 0.f, 1.f, 0.f, 0.5f, 2),
    };
    const Canvas canvas = splat(particles, params, 17, 17);

    EXPECT_FLOAT_EQ(0.5f, canvas.at(8, 8, 0));
    EXPECT_FLOAT_EQ(0.5f, canvas.at(8, 8, 1));
    EXPECT_FLOAT_EQ(0.f, canvas.at(8, 8, 2));
    EXPECT_FLOAT_EQ(1.f, canvas.at(8, 8, 3));
}

TEST_F(ParticleRenderTest, OverlappingParticlesCompositeInOverByIdWhateverTheirOrder)
{
    ParticleRenderParams params;
    params.blend = eParticleRenderBlendOver;
    // The higher id is on top, though it comes first.
    const std::vector<ParticleRenderParticle> particles = {
        particle(8.5, 8.5, 3.f, 0.f, 1.f, 0.f, 0.5f, 7),
        particle(8.5, 8.5, 3.f, 1.f, 0.f, 0.f, 0.5f, 3),
    };
    const Canvas canvas = splat(particles, params, 17, 17);

    // Green at 0.5 over red at 0.5.
    EXPECT_FLOAT_EQ(0.25f, canvas.at(8, 8, 0));
    EXPECT_FLOAT_EQ(0.5f, canvas.at(8, 8, 1));
    EXPECT_FLOAT_EQ(0.f, canvas.at(8, 8, 2));
    EXPECT_FLOAT_EQ(0.75f, canvas.at(8, 8, 3));
}

TEST_F(ParticleRenderTest, MotionBlurSpreadsEnergyAlongVelocityKeepingTheTotal)
{
    ParticleRenderParams still;
    still.fps = 24.;
    ParticleRenderParticle p = particle(16.5, 16.5, 2.f, 1.f, 1.f, 1.f, 1.f);
    // 8 pixels a frame along x.
    p.vx = 8. * still.fps;
    const Canvas sharp = splat({ p }, still, 48, 33);

    ParticleRenderParams blurred = still;
    blurred.motionBlurSamples = 4;
    blurred.shutterOpen = 0.;
    blurred.shutterClose = 1.;
    // The samples land 1, 3, 5 and 7 pixels along, whole pixels, so each covers the same pixels.
    const Canvas blur = splat({ p }, blurred, 48, 33);

    EXPECT_GT(sharp.total(3), 0.);
    EXPECT_NEAR(sharp.total(3), blur.total(3), 1e-4 * sharp.total(3));
    EXPECT_NEAR(sharp.total(0), blur.total(0), 1e-4 * sharp.total(0));
    // Still, the particle covers up to x 18; blurred, its last sample covers x 24 at a quarter.
    EXPECT_EQ(0.f, sharp.at(24, 16, 3));
    EXPECT_NEAR(0.25f, blur.at(24, 16, 3), 1e-6);
    EXPECT_LT(blur.at(16, 16, 3), sharp.at(16, 16, 3));
    // The energy is centred 4 pixels along.
    double sum = 0.;
    double moment = 0.;
    for (int y = 0; y < 33; ++y) {
        for (int x = 0; x < 48; ++x) {
            sum += blur.at(x, y, 3);
            moment += blur.at(x, y, 3) * ((double)x + 0.5);
        }
    }
    EXPECT_NEAR(20.5, moment / sum, 1e-4);
}

TEST_F(ParticleRenderTest, OffScreenParticlesAreCulled)
{
    ParticleRenderParams params;
    const std::vector<ParticleRenderParticle> particles = {
        particle(-100., 16., 3.f, 1.f, 1.f, 1.f, 1.f, 1),
        particle(16., 1000., 3.f, 1.f, 1.f, 1.f, 1.f, 2),
        particle(1e9, -1e9, 3.f, 1.f, 1.f, 1.f, 1.f, 3),
    };
    ParticleRenderBins bins;
    RenderCancellation cancel([] { return false; });
    ASSERT_TRUE(particleRenderBin(particles, params, RectI(0, 0, 200, 100), &bins, cancel, 4));
    EXPECT_EQ(0u, bins.indices.size());
    const Canvas canvas = splat(particles, params, 200, 100);
    EXPECT_EQ(0., canvas.total(3));

    // One that only overlaps the edge is drawn there.
    const Canvas edge = splat({ particle(-1., 16.5, 3.f, 1.f, 1.f, 1.f, 1.f) }, params, 200, 100);
    EXPECT_FLOAT_EQ(1.f, edge.at(0, 16, 3));
}

TEST_F(ParticleRenderTest, OnlyTheWindowIsWritten)
{
    ParticleRenderParams params;
    const std::vector<ParticleRenderParticle> particles = { particle(16.5, 16.5, 6.f, 1.f, 1.f, 1.f, 1.f) };
    const Canvas canvas = splat(particles, params, 33, 33, nullptr, RectI(0, 0, 17, 33), 7.f);

    EXPECT_FLOAT_EQ(1.f, canvas.at(16, 16, 3));
    EXPECT_FLOAT_EQ(0.f, canvas.at(2, 2, 3));
    // Outside the window the canvas is untouched, particle or not.
    EXPECT_FLOAT_EQ(7.f, canvas.at(17, 16, 3));
    EXPECT_FLOAT_EQ(7.f, canvas.at(30, 30, 0));
}

TEST_F(ParticleRenderTest, HalfRenderScaleHalvesPositionsAndSizes)
{
    const std::vector<ParticleRenderParticle> particles = { particle(32., 32., 8.f, 1.f, 1.f, 1.f, 1.f) };
    ParticleRenderParams full;
    ParticleRenderParams half;
    half.scaleX = 0.5;
    half.scaleY = 0.5;
    const Canvas fullCanvas = splat(particles, full, 64, 64);
    const Canvas halfCanvas = splat(particles, half, 32, 32);

    // Covered pixels along the row through the centre: x 24 to 39 at full scale, 12 to 19 at half.
    for (int x = 0; x < 64; ++x) {
        EXPECT_EQ((x >= 24) && (x <= 39), fullCanvas.at(x, 31, 3) > 0.5f) << "full, x " << x;
    }
    for (int x = 0; x < 32; ++x) {
        EXPECT_EQ((x >= 12) && (x <= 19), halfCanvas.at(x, 15, 3) > 0.5f) << "half, x " << x;
    }
    EXPECT_NEAR(fullCanvas.total(3) / 4., halfCanvas.total(3), fullCanvas.total(3) * 0.02);
}

TEST_F(ParticleRenderTest, ASpriteIsTurnedByAngle)
{
    // A white sprite twice as wide as it is tall.
    GeoImageSampler sprite;
    sprite.width = 4;
    sprite.height = 2;
    sprite.channels = 4;
    sprite.values.assign(4 * 2 * 4, 1.f);
    ParticleRenderParams params;
    ParticleRenderParticle p = particle(32., 32., 8.f, 1.f, 1.f, 1.f, 1.f);

    const Canvas flat = splat({ p }, params, 64, 64, &sprite);
    // 16 pixels wide, 8 tall.
    EXPECT_FLOAT_EQ(1.f, flat.at(38, 32, 3));
    EXPECT_EQ(0.f, flat.at(32, 38, 3));

    p.angle = 90.f;
    const Canvas turned = splat({ p }, params, 64, 64, &sprite);
    EXPECT_EQ(0.f, turned.at(38, 32, 3));
    EXPECT_FLOAT_EQ(1.f, turned.at(32, 38, 3));
}

TEST_F(ParticleRenderTest, ASpritesAlphaHoldsOutInOverButNotInAdditive)
{
    // Half transparent and premultiplied: colour 0.25, alpha 0.5.
    GeoImageSampler sprite;
    sprite.width = 2;
    sprite.height = 2;
    sprite.channels = 4;
    for (int i = 0; i < 4; ++i) {
        sprite.values.insert(sprite.values.end(), { 0.25f, 0.25f, 0.25f, 0.5f });
    }
    const std::vector<ParticleRenderParticle> particles = {
        particle(16., 16., 4.f, 1.f, 1.f, 1.f, 1.f, 1),
        particle(16., 16., 4.f, 1.f, 1.f, 1.f, 1.f, 2),
    };
    ParticleRenderParams over;
    ParticleRenderParams additive;
    additive.blend = eParticleRenderBlendAdditive;

    const Canvas overCanvas = splat(particles, over, 32, 32, &sprite);
    const Canvas addCanvas = splat(particles, additive, 32, 32, &sprite);
    EXPECT_FLOAT_EQ(0.25f + 0.25f * 0.5f, overCanvas.at(15, 15, 0));
    EXPECT_FLOAT_EQ(0.5f + 0.5f * 0.5f, overCanvas.at(15, 15, 3));
    EXPECT_FLOAT_EQ(0.5f, addCanvas.at(15, 15, 0));
}

TEST_F(ParticleRenderTest, ManyParticlesRenderTheSameWhateverTheThreadsOrOrder)
{
    std::mt19937 random(7);
    std::uniform_real_distribution<double> position(-20., 300.);
    std::uniform_real_distribution<float> unit(0.f, 1.f);
    std::vector<ParticleRenderParticle> particles;
    for (int i = 0; i < 20000; ++i) {
        ParticleRenderParticle p = particle(position(random), position(random), 1.f + 6.f * unit(random), unit(random), unit(random), unit(random), unit(random), i);
        p.vx = 50. * (unit(random) - 0.5);
        p.vy = 50. * (unit(random) - 0.5);
        particles.push_back(p);
    }
    ParticleRenderParams params;
    params.motionBlurSamples = 3;

    const Canvas one = splat(particles, params, 280, 270, nullptr, RectI(), 0.f, 1);
    const Canvas many = splat(particles, params, 280, 270, nullptr, RectI(), 0.f, 8);
    std::vector<ParticleRenderParticle> shuffled = particles;
    std::shuffle(shuffled.begin(), shuffled.end(), random);
    const Canvas reordered = splat(shuffled, params, 280, 270, nullptr, RectI(), 0.f, 8);

    EXPECT_GT(one.total(3), 0.);
    EXPECT_TRUE(one.pixels == many.pixels);
    EXPECT_TRUE(one.pixels == reordered.pixels);
}

TEST_F(ParticleRenderTest, ACancelledSplatReportsIt)
{
    const std::vector<ParticleRenderParticle> particles = { particle(8., 8., 3.f, 1.f, 1.f, 1.f, 1.f) };
    std::vector<float> pixels(16 * 16 * 4, 0.f);
    ParticleRenderTarget target;
    target.pixels = pixels.data();
    target.bounds = RectI(0, 0, 16, 16);
    RenderCancellation cancel([] { return true; });

    EXPECT_FALSE(particleRenderSplat(particles, nullptr, ParticleRenderParams(), target.bounds, target, cancel, 4));
}

TEST_F(ParticleRenderTest, ACameraHasTheFrameItWasBuiltFrom)
{
    const ParticleRenderParams params = cameraParams(10.);

    EXPECT_NEAR(-1., params.camera.worldToDepth[2], 1e-12);
    EXPECT_NEAR(10., params.camera.worldToDepth[3], 1e-12);
    EXPECT_NEAR(1., params.camera.right[0], 1e-12);
    EXPECT_NEAR(0., params.camera.right[1], 1e-12);
    EXPECT_NEAR(0., params.camera.right[2], 1e-12);
}

TEST_F(ParticleRenderTest, AParticleAtTheLookAtPointRendersAtTheFrameCentre)
{
    const ParticleRenderParams params = cameraParams(10.);
    const Canvas canvas = splat({ worldParticle(0., 0., 0., 1.f, 1.f, 1.f, 1.f) }, params, 100, 100);
    double cx = 0.;
    double cy = 0.;

    alphaCentroid(canvas, &cx, &cy);
    EXPECT_GT(canvas.total(3), 0.);
    EXPECT_NEAR(50., cx, 1e-4);
    EXPECT_NEAR(50., cy, 1e-4);
    EXPECT_FLOAT_EQ(1.f, canvas.at(50, 50, 3));
    // Radius 1 at depth 10 is 10 pixels across the frame.
    EXPECT_FLOAT_EQ(1.f, canvas.at(58, 50, 3));
    EXPECT_EQ(0.f, canvas.at(62, 50, 3));
}

TEST_F(ParticleRenderTest, DoublingTheDistanceHalvesTheRadius)
{
    const ParticleRenderParams params = cameraParams(10.);
    const std::vector<ParticleRenderParticle> particles = {
        worldParticle(0., 0., 0., 2.f, 1.f, 1.f, 1.f, 0),
        worldParticle(0., 0., -10., 2.f, 1.f, 1.f, 1.f, 1),
    };
    std::vector<ParticleRenderParticle> projected = particles;
    RenderCancellation cancel([] { return false; });

    ASSERT_TRUE(particleRenderProject(&projected, params, cancel, 4));
    ASSERT_EQ(2u, projected.size());
    EXPECT_NEAR(10., projected[0].depth, 1e-9);
    EXPECT_NEAR(20., projected[1].depth, 1e-9);
    EXPECT_NEAR(20., projected[0].radius, 1e-4);
    EXPECT_NEAR(10., projected[1].radius, 1e-4);
    EXPECT_NEAR(0.5, projected[1].radius / projected[0].radius, 1e-6);

    const Canvas nearCanvas = splat({ particles[0] }, params, 100, 100);
    const Canvas farCanvas = splat({ particles[1] }, params, 100, 100);
    EXPECT_FLOAT_EQ(1.f, nearCanvas.at(65, 50, 3));
    EXPECT_EQ(0.f, farCanvas.at(65, 50, 3));
    EXPECT_FLOAT_EQ(1.f, farCanvas.at(57, 50, 3));
    // Half the radius is a quarter of the area.
    EXPECT_NEAR(0.25, farCanvas.total(3) / nearCanvas.total(3), 0.01);
}

TEST_F(ParticleRenderTest, ParticlesBehindTheCameraDoNotRender)
{
    const ParticleRenderParams params = cameraParams(10.);
    const std::vector<ParticleRenderParticle> particles = {
        worldParticle(0., 0., 12., 1.f, 1.f, 1.f, 1.f, 0),
        worldParticle(0., 0., 10., 1.f, 1.f, 1.f, 1.f, 1),
    };
    std::vector<ParticleRenderParticle> projected = particles;
    RenderCancellation cancel([] { return false; });

    ASSERT_TRUE(particleRenderProject(&projected, params, cancel, 4));
    EXPECT_TRUE(projected.empty());
    const Canvas canvas = splat(particles, params, 100, 100);
    EXPECT_EQ(0., canvas.total(3));
}

TEST_F(ParticleRenderTest, ThroughACameraOverPutsTheNearerOnTop)
{
    const ParticleRenderParams params = cameraParams(10.);
    // The far one has the higher id, which would put it on top without a camera.
    const Canvas canvas = splat({ worldParticle(0., 0., 0., 1.f, 0.f, 1.f, 0.f, 0),
                                  worldParticle(0., 0., -5., 2.f, 1.f, 0.f, 0.f, 1) },
                                params, 100, 100);

    EXPECT_FLOAT_EQ(0.f, canvas.at(50, 50, 0));
    EXPECT_FLOAT_EQ(1.f, canvas.at(50, 50, 1));
    // Outside the near one, the far one shows.
    EXPECT_FLOAT_EQ(1.f, canvas.at(50 + 12, 50, 0));
}

TEST_F(ParticleRenderTest, ThroughACameraEachMotionBlurSampleIsProjected)
{
    ParticleRenderParams params = cameraParams(10.);
    const ParticleRenderCamera camera = params.camera;
    // Depth 1 at the rendered frame, 0.5 at the first sample and -0.5, behind the camera, at the second.
    ParticleRenderParticle moving = worldParticle(0., 0., 9., 0.01f, 1.f, 1.f, 1.f);
    moving.vz = 48.;
    params.fps = 24.;
    params.motionBlurSamples = 2;
    params.shutterOpen = 0.;
    params.shutterClose = 1.;
    const Canvas blurred = splat({ moving }, params, 100, 100);

    ParticleRenderParams still;
    still.camera = camera;
    still.useCamera = true;
    ParticleRenderParticle resting = moving;
    resting.vz = 0.;
    const Canvas sharp = splat({ resting }, still, 100, 100);

    ASSERT_GT(sharp.total(3), 0.);
    EXPECT_NEAR(0.5, blurred.total(3) / sharp.total(3), 1e-5);

    // Sideways, the samples land where each projects: at depth 1 a world unit is 100 pixels, so
    // 0.08 either way a quarter frame from the rendered one is 8 pixels.
    ParticleRenderParticle sideways = worldParticle(0., 0., 9., 0.01f, 1.f, 1.f, 1.f);
    sideways.vx = 0.08 / (0.25 / 24.);
    ParticleRenderParams across = still;
    across.fps = 24.;
    across.motionBlurSamples = 2;
    across.shutterOpen = -0.5;
    across.shutterClose = 0.5;
    const Canvas spread = splat({ sideways }, across, 100, 100);
    EXPECT_GT(spread.at(41, 50, 3), 0.f);
    EXPECT_GT(spread.at(57, 50, 3), 0.f);
    EXPECT_EQ(0.f, spread.at(50, 50, 3));
}

TEST_F(ParticleRenderTest, ABehindTheCameraParticleWithASampleInFrontIsDrawn)
{
    ParticleRenderParams params = cameraParams(10.);
    const ParticleRenderCamera camera = params.camera;
    // Behind the camera at the rendered frame and at the first sample (z 10.5), in front at depth
    // 0.5 at the second (z 9.5).
    ParticleRenderParticle moving = worldParticle(0., 0., 11., 0.01f, 1.f, 1.f, 1.f);
    moving.vz = -48.;
    params.fps = 24.;
    params.motionBlurSamples = 2;
    params.shutterOpen = 0.;
    params.shutterClose = 1.;

    std::vector<ParticleRenderParticle> projected = { moving };
    RenderCancellation cancel([] { return false; });
    ASSERT_TRUE(particleRenderProject(&projected, params, cancel, 4));
    ASSERT_EQ(1u, projected.size());
    EXPECT_NEAR(0.5, projected[0].depth, 1e-9);
    // Its radius is the one the camera sees at that sample: 0.01 at depth 0.5 is 2 pixels.
    EXPECT_NEAR(2., projected[0].radius, 1e-4);

    const Canvas blurred = splat({ moving }, params, 100, 100);
    ParticleRenderParams still;
    still.camera = camera;
    still.useCamera = true;
    ParticleRenderParticle resting = moving;
    resting.z = 9.5;
    resting.vz = 0.;
    const Canvas sharp = splat({ resting }, still, 100, 100);

    ASSERT_GT(sharp.total(3), 0.);
    EXPECT_NEAR(0.5, blurred.total(3) / sharp.total(3), 1e-5);
}

TEST_F(ParticleRenderTest, ASpriteWithChannelsItCannotUseIsAWarning)
{
    const RectI bounds(0, 0, 4, 4);
    const RectD rod(0., 0., 4., 4.);
    const ImagePtr image = std::make_shared<Image>(ImageLayerDesc::getXYComponents(), rod, bounds, 0 /*mipmapLevel*/, 1. /*par*/, eImageBitDepthFloat, eImageFieldingOrderNone, false /*useBitmap*/);
    GeoImageSampler sprite;
    std::string warning;

    ASSERT_TRUE(particleRenderReadSprite(*image, &sprite, &warning));
    EXPECT_FALSE(warning.empty());
    EXPECT_FALSE(sprite.valid());
}

TEST_F(ParticleRenderTest, ASpritesPixelAspectIsHonoured)
{
    const RectI bounds(0, 0, 4, 8);
    const RectD rod(0., 0., 8., 8.);
    const ImagePtr image = std::make_shared<Image>(ImageLayerDesc::getAlphaComponents(), rod, bounds, 0 /*mipmapLevel*/, 2. /*par*/, eImageBitDepthFloat, eImageFieldingOrderNone, false /*useBitmap*/);
    {
        Image::WriteAccess access(image.get());
        for (int y = 0; y < 8; ++y) {
            float* row = (float*)access.pixelAt(0, y);
            std::fill(row, row + 4, 1.f);
        }
    }
    GeoImageSampler sprite;
    std::string warning;
    ASSERT_TRUE(particleRenderReadSprite(*image, &sprite, &warning));
    EXPECT_TRUE(warning.empty());
    ASSERT_TRUE(sprite.valid());
    EXPECT_EQ(2., sprite.pixelAspect);

    // Four pixels twice as wide as they are tall make a square sprite.
    const Canvas canvas = splat({ particle(50., 50., 10.f, 1.f, 1.f, 1.f, 1.f) }, ParticleRenderParams(), 100, 100, &sprite);
    EXPECT_GT(canvas.at(58, 50, 3), 0.f);
    EXPECT_GT(canvas.at(50, 58, 3), 0.f);
}

TEST_F(ParticleRenderTest, TheNodeDrawsItsParticlesInItsFormat)
{
    NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(cube != NULL);
    KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(cube->getKnobByName(kGeoPrimitiveParamType));
    ASSERT_TRUE(type != NULL);
    type->setValue((int)eGeoShapeCube);
    NodePtr one = wrangle(cube, "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
    ASSERT_TRUE(one != NULL);
    NodePtr styled = wrangle(one, "@P = set(20.5, 12.5, 0); f@pscale = 4; v@Cd = set(1, 0.5, 0.25); f@Alpha = 0.5;");
    ASSERT_TRUE(styled != NULL);
    NodePtr render = add(PLUGINID_NATRON_PARTICLERENDER);
    ASSERT_TRUE(render != NULL);
    connectNodes(styled, render, ParticleRender::kInputParticles, true);
    KnobIntPtr size = std::dynamic_pointer_cast<KnobInt>(render->getKnobByName(kNatronParamFormatSize));
    KnobDoublePtr par = std::dynamic_pointer_cast<KnobDouble>(render->getKnobByName(kNatronParamFormatPar));
    ASSERT_TRUE(size != NULL);
    ASSERT_TRUE(par != NULL);
    size->setValue(48, ViewSpec::all(), 0);
    size->setValue(32, ViewSpec::all(), 1);
    par->setValue(1.);

    GeoImageSampler image;
    std::string failure;
    const bool rendered = geoRunOnOwnThread([&](std::string* f) {
        return geoRenderImage(render, 1., ViewIdx(0), ImageLayerDesc::getRGBAComponents(), "draw", &image, f);
    },
                                            &failure);
    ASSERT_TRUE(rendered) << failure;
    ASSERT_EQ(48, image.width);
    ASSERT_EQ(32, image.height);
    ASSERT_EQ(4, image.channels);
    const int x = 20 - image.originX;
    const int y = 12 - image.originY;
    EXPECT_NEAR(0.5, image.at(x, y, 0), 1e-5);
    EXPECT_NEAR(0.25, image.at(x, y, 1), 1e-5);
    EXPECT_NEAR(0.125, image.at(x, y, 2), 1e-5);
    EXPECT_NEAR(0.5, image.at(x, y, 3), 1e-5);
    // Radius 4: 6 pixels along is outside.
    EXPECT_EQ(0.f, image.at(x + 6, y, 3));
    EXPECT_EQ(0.f, image.at(2, 28, 3));
}

TEST_F(ParticleRenderTest, TheNodeSeesItsParticlesThroughTheCameraIn3D)
{
    NodePtr cube = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(cube != NULL);
    KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(cube->getKnobByName(kGeoPrimitiveParamType));
    ASSERT_TRUE(type != NULL);
    type->setValue((int)eGeoShapeCube);
    NodePtr one = wrangle(cube, "if (@ptnum != 0) { int r = removepoint(0, @ptnum); }");
    ASSERT_TRUE(one != NULL);
    NodePtr styled = wrangle(one, "@P = set(0, 0, 0); f@pscale = 1;");
    ASSERT_TRUE(styled != NULL);
    NodePtr camera = add(PLUGINID_NATRON_USDCAMERA);
    ASSERT_TRUE(camera != NULL);
    KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kSceneParamTranslate));
    ASSERT_TRUE(translate != NULL);
    translate->setValue(10., ViewSpec::all(), 2);
    NodePtr render = add(PLUGINID_NATRON_PARTICLERENDER);
    ASSERT_TRUE(render != NULL);
    connectNodes(styled, render, ParticleRender::kInputParticles, true);
    connectNodes(camera, render, ParticleRender::kInputCamera, true);
    KnobIntPtr size = std::dynamic_pointer_cast<KnobInt>(render->getKnobByName(kNatronParamFormatSize));
    KnobDoublePtr par = std::dynamic_pointer_cast<KnobDouble>(render->getKnobByName(kNatronParamFormatPar));
    KnobChoicePtr space = std::dynamic_pointer_cast<KnobChoice>(render->getKnobByName(kParticleRenderParamSpace));
    KnobChoicePtr fitMode = std::dynamic_pointer_cast<KnobChoice>(render->getKnobByName(kParticleRenderParamFitMode));
    ASSERT_TRUE(size != NULL);
    ASSERT_TRUE(par != NULL);
    ASSERT_TRUE(space != NULL);
    ASSERT_TRUE(fitMode != NULL);
    size->setValue(64, ViewSpec::all(), 0);
    size->setValue(64, ViewSpec::all(), 1);
    par->setValue(1.);
    fitMode->setValue(1);

    // Space 2D draws the particle where its P is, in pixels, and says the camera is ignored.
    space->setValue(1);
    GeoImageSampler flat;
    std::string failure;
    ASSERT_TRUE(geoRunOnOwnThread([&](std::string* f) {
        return geoRenderImage(render, 1., ViewIdx(0), ImageLayerDesc::getRGBAComponents(), "draw", &flat, f);
    },
                                  &failure))
        << failure;
    EXPECT_TRUE(render->hasPersistentMessage());
    EXPECT_GT(flat.at(0 - flat.originX, 0 - flat.originY, 3), 0.5f);
    EXPECT_EQ(0.f, (float)flat.at(32 - flat.originX, 32 - flat.originY, 3));

    // A 50 mm lens behind a 36 mm wide aperture, fitted horizontally: at depth 10 the frame is 7.2
    // wide, so radius 1 is 64 / 7.2 pixels, about 8.9.
    space->setValue(0);
    GeoImageSampler seen;
    ASSERT_TRUE(geoRunOnOwnThread([&](std::string* f) {
        return geoRenderImage(render, 1., ViewIdx(0), ImageLayerDesc::getRGBAComponents(), "draw", &seen, f);
    },
                                  &failure))
        << failure;
    EXPECT_FALSE(render->hasPersistentMessage());
    ASSERT_EQ(64, seen.width);
    ASSERT_EQ(64, seen.height);
    const int x = 32 - seen.originX;
    const int y = 32 - seen.originY;
    EXPECT_NEAR(1., seen.at(x, y, 3), 1e-5);
    EXPECT_NEAR(1., seen.at(x - 1, y - 1, 3), 1e-5);
    EXPECT_NEAR(1., seen.at(x + 7, y, 3), 1e-5);
    EXPECT_EQ(0.f, (float)seen.at(x + 11, y, 3));
    EXPECT_EQ(0.f, (float)seen.at(x, y - 12, 3));
}
