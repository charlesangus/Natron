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
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include "Tests/BaseTest.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Optics/Aperture.h"
#include "Engine/Optics/ApertureKnobs.h"

NATRON_NAMESPACE_USING
using namespace Optics;

namespace {

const double kPi = 3.14159265358979323846;
const int kThreads = 8;

std::vector<float>
rasterise(const ApertureParams& params,
          int width,
          int height,
          const ApertureImage& image = ApertureImage(),
          int threads = kThreads,
          double lightX = 0.,
          double lightY = 0.)
{
    ApertureFrame frame;
    frame.width = width;
    frame.height = height;
    frame.lightX = lightX;
    frame.lightY = lightY;
    std::vector<float> out((std::size_t)width * height, -1.f);
    EXPECT_TRUE(rasteriseAperture(params, frame, image, out.data(), threads));

    return out;
}

double
mean(const std::vector<float>& mask)
{
    double sum = 0.;
    for (float v : mask) {
        sum += v;
    }

    return sum / mask.size();
}

// The mask spans [-1, 1] on both axes, an area of 4.
double
area(const std::vector<float>& mask)
{
    return mean(mask) * 4.;
}

// A regular polygon of the given inradius.
double
polygonArea(int sides,
            double inradius)
{
    return sides * std::tan(kPi / sides) * inradius * inradius;
}

// Contact sheets for review, written when NATRON_TEST_APERTURE_PNG_DIR names a directory.
void
writeContact(const std::string& name,
             const std::vector<float>& mask,
             int width,
             int height)
{
    const char* dir = std::getenv("NATRON_TEST_APERTURE_PNG_DIR");
    if (!dir || !*dir) {
        return;
    }
    std::vector<float> topDown(mask.size());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            topDown[(std::size_t)y * width + x] = mask[(std::size_t)(height - 1 - y) * width + x];
        }
    }
    const std::string path = std::string(dir) + "/aperture_" + name + ".png";
    OIIO::ImageSpec spec(width, height, 1, OIIO::TypeDesc::UINT8);
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
    const bool written = out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, topDown.data()) && out->close();
    EXPECT_TRUE(written) << path;
}

std::vector<float>
rasteriseRgb(const ApertureParams& params,
             int width,
             int height,
             const ApertureImage& image = ApertureImage())
{
    ApertureFrame frame;
    frame.width = width;
    frame.height = height;
    std::vector<float> out((std::size_t)width * height * 3, -1.f);
    EXPECT_TRUE(rasteriseApertureRgb(params, frame, image, out.data(), kThreads));

    return out;
}

std::vector<float>
channelOf(const std::vector<float>& rgb,
          int channel)
{
    std::vector<float> out(rgb.size() / 3);
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = rgb[i * 3 + channel];
    }

    return out;
}

uint64_t
fingerprint(const std::vector<float>& mask)
{
    uint64_t hash = 1469598103934665603ull;
    for (float v : mask) {
        uint32_t bits;
        std::memcpy(&bits, &v, sizeof(bits));
        for (int i = 0; i < 4; ++i) {
            hash ^= (bits >> (8 * i)) & 0xffu;
            hash *= 1099511628211ull;
        }
    }

    return hash;
}

// A 16 x 16 image whose left half is 0 and right half 1.
std::vector<float>
leftBlackImage()
{
    const int size = 16;
    std::vector<float> pixels((std::size_t)size * size, 1.f);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size / 2; ++x) {
            pixels[(std::size_t)y * size + x] = 0.f;
        }
    }

    return pixels;
}

ApertureParams
plainDisc()
{
    ApertureParams params;
    params.blades = 128;
    params.sizeX = 1.;
    params.sizeY = 1.;

    return params;
}

ApertureParams
fullImageDisc()
{
    ApertureParams params;
    params.blades = 128;
    params.sizeX = 1.;
    params.sizeY = 1.;
    params.imageStrength = 1.;
    params.imageSizeX = 1.;
    params.imageSizeY = 1.;

    return params;
}

// The pixel at (x, y) of a mask of size x size, as fractions of its extent from the bottom left.
float
at(const std::vector<float>& mask,
   int size,
   double fx,
   double fy)
{
    return mask[(std::size_t)(fy * size) * size + (std::size_t)(fx * size)];
}

} // namespace

TEST(OpticsAperture, HexagonHasTheAnalyticArea)
{
    const ApertureParams params;
    const std::vector<float> mask = rasterise(params, 512, 512);
    const double expected = polygonArea(6, 0.75);
    EXPECT_NEAR(area(mask), expected, expected * 0.005);
    writeContact("default", mask, 512, 512);
}

// Rows are packed from the bottom: row 0 is { 0, 1 }, row 1 { 2, 3 }.
TEST(OpticsAperture, StopSampleMapsTheStopOntoTheMask)
{
    const float mask[4] = { 0.f, 1.f, 2.f, 3.f };
    ApertureFrame frame;
    frame.width = 2;
    frame.height = 2;
    EXPECT_FLOAT_EQ(0.f, sampleApertureAtStop(mask, frame, -1., -1.));
    EXPECT_FLOAT_EQ(1.f, sampleApertureAtStop(mask, frame, 1., -1.));
    EXPECT_FLOAT_EQ(2.f, sampleApertureAtStop(mask, frame, -1., 1.));
    EXPECT_FLOAT_EQ(3.f, sampleApertureAtStop(mask, frame, 1., 1.));
    EXPECT_FLOAT_EQ(1.5f, sampleApertureAtStop(mask, frame, 0., 0.));
    EXPECT_FLOAT_EQ(0.5f, sampleApertureAtStop(mask, frame, 0., -1.));
    EXPECT_FLOAT_EQ(0.f, sampleApertureAtStop(mask, frame, 1.01, 0.));
    EXPECT_FLOAT_EQ(0.f, sampleApertureAtStop(mask, frame, 0., -1.01));
    EXPECT_FLOAT_EQ(0.f, sampleApertureAtStop(nullptr, frame, 0., 0.));
}

// The default hexagon has inradius 0.75 of the stop's semi-diameter and circumradius 0.866.
TEST(OpticsAperture, StopSampleOfTheDefaultHexagon)
{
    const std::vector<float> mask = rasterise(ApertureParams(), 128, 128);
    ApertureFrame frame;
    frame.width = 128;
    frame.height = 128;
    EXPECT_NEAR(1., sampleApertureAtStop(mask.data(), frame, 0., 0.), 1e-6);
    EXPECT_NEAR(1., sampleApertureAtStop(mask.data(), frame, 0.5, 0.), 1e-6);
    EXPECT_NEAR(1., sampleApertureAtStop(mask.data(), frame, 0., -0.5), 1e-6);
    EXPECT_NEAR(0., sampleApertureAtStop(mask.data(), frame, 0.95, 0.), 1e-6);
    EXPECT_NEAR(0., sampleApertureAtStop(mask.data(), frame, 0., 0.95), 1e-6);
}

TEST(OpticsAperture, RotationKeepsTheArea)
{
    ApertureParams params;
    params.rotation = 17.;
    const double expected = polygonArea(6, 0.75);
    EXPECT_NEAR(area(rasterise(params, 512, 512)), expected, expected * 0.005);
}

TEST(OpticsAperture, ManyBladesApproachADisc)
{
    ApertureParams params;
    params.blades = 128;
    const double disc = kPi * 0.75 * 0.75;
    EXPECT_NEAR(area(rasterise(params, 512, 512)), disc, disc * 0.005);

    params.blades = 5;
    const double pentagon = area(rasterise(params, 512, 512));
    EXPECT_GT(std::fabs(pentagon - disc), disc * 0.05);
}

TEST(OpticsAperture, SizeScalesPerAxis)
{
    ApertureParams params;
    params.blades = 128;
    params.sizeX = 0.5;
    params.sizeY = 0.25;
    const double ellipse = kPi * 0.5 * 0.25;
    EXPECT_NEAR(area(rasterise(params, 512, 512)), ellipse, ellipse * 0.005);
}

TEST(OpticsAperture, SoftnessKeepsTheMaskInRange)
{
    ApertureParams params;
    params.softness = 1.;
    const std::vector<float> mask = rasterise(params, 128, 128);
    bool partial = false;
    for (float v : mask) {
        EXPECT_GE(v, 0.f);
        EXPECT_LE(v, 1.f);
        partial = partial || (v > 0.05f && v < 0.95f);
    }
    EXPECT_TRUE(partial);
}

TEST(OpticsAperture, RoundnessChangesTheShape)
{
    ApertureParams params;
    const double sharp = area(rasterise(params, 256, 256));
    params.roundness = 0.5;
    const double round = area(rasterise(params, 256, 256));
    EXPECT_GT(std::fabs(round - sharp), sharp * 0.01);
}

TEST(OpticsAperture, EachLayerLowersTheMean)
{
    const ApertureParams plain;
    const double base = mean(rasterise(plain, 256, 256));

    ApertureParams dust;
    dust.dustStrength = 1.;
    const std::vector<float> dustMask = rasterise(dust, 512, 512);
    EXPECT_LT(mean(dustMask), base - 0.005);
    writeContact("dust", dustMask, 512, 512);

    ApertureParams scratches;
    scratches.scratchesStrength = 1.;
    scratches.scratchesRotationVariation = 0.3;
    const std::vector<float> scratchesMask = rasterise(scratches, 512, 512);
    EXPECT_LT(mean(scratchesMask), base - 0.005);
    writeContact("scratches", scratchesMask, 512, 512);

    ApertureParams grating;
    grating.gratingStrength = 1.;
    grating.gratingLength = 1.;
    const std::vector<float> gratingMask = rasterise(grating, 512, 512);
    EXPECT_LT(mean(gratingMask), base - 0.005);
    writeContact("grating", gratingMask, 512, 512);
}

TEST(OpticsAperture, ZeroStrengthsLeaveThePolygon)
{
    ApertureParams params;
    params.dustDensity = 1.;
    params.scratchesDensity = 1.;
    params.gratingDensity = 1.;
    EXPECT_EQ(rasterise(ApertureParams(), 128, 128), rasterise(params, 128, 128));
}

TEST(OpticsAperture, ParallaxMovesTheDust)
{
    ApertureParams params;
    params.dustStrength = 1.;
    const std::vector<float> still = rasterise(params, 128, 128);
    EXPECT_NE(still, rasterise(params, 128, 128, ApertureImage(), kThreads, 0.3, -0.2));

    params.dustParallaxX = 0.;
    params.dustParallaxY = 0.;
    EXPECT_EQ(still, rasterise(params, 128, 128, ApertureImage(), kThreads, 0.3, -0.2));
}

TEST(OpticsAperture, ImageLayerMultipliesTheMask)
{
    const int size = 16;
    std::vector<float> pixels((std::size_t)size * size, 1.f);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size / 2; ++x) {
            pixels[(std::size_t)y * size + x] = 0.f;
        }
    }
    ApertureImage image;
    image.pixels = pixels.data();
    image.width = size;
    image.height = size;

    ApertureParams params;
    params.blades = 128;
    params.imageStrength = 1.;
    params.imageSizeX = 1.;
    params.imageSizeY = 1.;
    const std::vector<float> mask = rasterise(params, 128, 128, image);
    const std::vector<float> plain = rasterise(ApertureParams(), 128, 128);
    const double half = mean(mask);
    EXPECT_GT(half, 0.);
    EXPECT_LT(half, mean(rasterise([] {
                        ApertureParams disc;
                        disc.blades = 128;
                        return disc;
                    }(),
                                   128, 128))
                  * 0.6);
    // Left of centre the image is black, so the mask is.
    EXPECT_EQ(0.f, mask[(std::size_t)64 * 128 + 40]);
    EXPECT_GT(mask[(std::size_t)64 * 128 + 90], 0.99f);
    EXPECT_GT(plain[(std::size_t)64 * 128 + 40], 0.99f);
}

TEST(OpticsAperture, SameParametersGiveTheSameMask)
{
    ApertureParams params;
    params.softness = 0.3;
    params.dustStrength = 0.7;
    params.scratchesStrength = 0.5;
    params.scratchesRotationVariation = 1.;
    params.gratingStrength = 0.4;
    const std::vector<float> first = rasterise(params, 256, 192, ApertureImage(), kThreads, 0.1, 0.2);
    EXPECT_EQ(first, rasterise(params, 256, 192, ApertureImage(), kThreads, 0.1, 0.2));
    EXPECT_EQ(first, rasterise(params, 256, 192, ApertureImage(), 1, 0.1, 0.2));
}

TEST(OpticsAperture, AbortStopsTheMask)
{
    ApertureFrame frame;
    frame.width = 64;
    frame.height = 64;
    std::vector<float> out((std::size_t)64 * 64, 0.f);
    EXPECT_FALSE(rasteriseAperture(ApertureParams(), frame, ApertureImage(), out.data(), kThreads, [] { return true; }));
}

TEST(OpticsAperture, DegenerateParametersGiveAFiniteMask)
{
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    // A tenth of this is a float denormal, so the edge ramp's reciprocal span overflows a float.
    const double tiny = 1e-39;
    std::vector<ApertureParams> cases;
    const auto add = [&](const std::function<void(ApertureParams&)>& edit) {
        ApertureParams p;
        p.gratingStrength = 0.5;
        p.scratchesStrength = 0.5;
        p.scratchesDensity = 0.05;
        p.dustStrength = 0.5;
        p.dustDensity = 0.05;
        edit(p);
        cases.push_back(p);
    };
    add([](ApertureParams& p) { p.blades = 1; });
    add([](ApertureParams& p) { p.blades = -5; });
    add([](ApertureParams& p) { p.blades = std::numeric_limits<int>::max(); });
    add([](ApertureParams& p) { p.sizeX = 0.; p.sizeY = -1.; });
    add([&](ApertureParams& p) { p.sizeX = inf; p.sizeY = nan; });
    add([&](ApertureParams& p) { p.roundness = nan; p.rotation = inf; });
    add([](ApertureParams& p) { p.softness = -1.; p.gratingSoftness = -1.; p.scratchesSoftness = -1.; p.dustSoftness = -1.; });
    add([&](ApertureParams& p) { p.softness = tiny; p.gratingSoftness = tiny; p.scratchesSoftness = tiny; p.dustSoftness = tiny; });
    add([&](ApertureParams& p) { p.softness = 1e300; p.dustSoftness = inf; p.scratchesSoftness = nan; });
    add([&](ApertureParams& p) { p.gratingStrength = 1e30; p.dustRadius = nan; p.scratchesWidth = -inf; p.gratingDensity = inf; });
    add([&](ApertureParams& p) { p.scratchesParallaxX = nan; p.dustParallaxY = inf; p.scratchesRotationVariation = 1e30; });
    for (std::size_t i = 0; i < cases.size(); ++i) {
        const std::vector<float> mask = rasterise(cases[i], 48, 40, ApertureImage(), kThreads, 0.3, -0.2);
        for (float v : mask) {
            ASSERT_TRUE(std::isfinite(v) && v >= 0.f && v <= 1.f) << "case " << i << ": " << v;
        }
    }
}

TEST(OpticsAperture, BladesAreCappedInTheTables)
{
    ApertureFrame frame;
    frame.width = 16;
    frame.height = 16;
    ApertureParams params;
    params.blades = 100000;
    const std::vector<uint32_t> tables = buildApertureTables(params, frame, 0, 0);
    ASSERT_GE(tables.size(), (std::size_t)kApertureHeaderWords);
    EXPECT_EQ(kApertureMaxBlades, tables[kApertureBlades]);
    EXPECT_TRUE(apertureTablesValid(tables.data(), tables.size()));
}

TEST(OpticsAperture, InvalidTablesAreRefused)
{
    ApertureFrame frame;
    frame.width = 16;
    frame.height = 16;
    ApertureParams params;
    params.dustStrength = 0.5;
    const std::vector<uint32_t> good = buildApertureTables(params, frame, 0, 0);
    ASSERT_TRUE(apertureTablesValid(good.data(), good.size()));
    std::vector<float> out((std::size_t)16 * 16, -1.f);

    std::vector<uint32_t> truncated(good.begin(), good.end() - 1);
    EXPECT_FALSE(apertureTablesValid(truncated.data(), truncated.size()));
    EXPECT_FALSE(rasteriseApertureRows(truncated, ApertureImage(), 0, 16, out.data(), 16));

    std::vector<uint32_t> tooManyDust = good;
    tooManyDust[kApertureDustCount] = kApertureMaxDust + 1;
    EXPECT_FALSE(apertureTablesValid(tooManyDust.data(), tooManyDust.size()));

    std::vector<uint32_t> badOffset = good;
    badOffset[kApertureGratingOffset] = 0xFFFFFFF0u;
    EXPECT_FALSE(apertureTablesValid(badOffset.data(), badOffset.size()));
    EXPECT_FALSE(rasteriseApertureRows(badOffset, ApertureImage(), 0, 16, out.data(), 16));

    std::vector<uint32_t> oneBlade = good;
    oneBlade[kApertureBlades] = 1;
    EXPECT_FALSE(apertureTablesValid(oneBlade.data(), oneBlade.size()));

    for (float v : out) {
        EXPECT_EQ(-1.f, v);
    }
}

TEST(OpticsAperture, AMismatchedImageIsRefused)
{
    ApertureFrame frame;
    frame.width = 16;
    frame.height = 16;
    ApertureParams params;
    params.imageStrength = 0.5;
    const std::vector<float> pixels((std::size_t)8 * 8, 0.5f);
    const std::vector<uint32_t> tables = buildApertureTables(params, frame, 8, 8);
    std::vector<float> out((std::size_t)16 * 16, -1.f);

    ApertureImage wrong;
    wrong.pixels = pixels.data();
    wrong.width = 4;
    wrong.height = 16;
    EXPECT_FALSE(rasteriseApertureRows(tables, wrong, 0, 16, out.data(), 16));
    EXPECT_FALSE(rasteriseApertureRows(tables, ApertureImage(), 0, 16, out.data(), 16));
    EXPECT_EQ(-1.f, out[0]);

    ApertureImage right;
    right.pixels = pixels.data();
    right.width = 8;
    right.height = 8;
    EXPECT_TRUE(rasteriseApertureRows(tables, right, 0, 16, out.data(), 16));
    EXPECT_NE(-1.f, out[0]);
}

// Masks recorded from the aperture model before the RGB image layer, iris and map fit existed; the
// defaults of every new control must reproduce them to the bit.
TEST(OpticsAperture, DefaultsReproduceTheRecordedMasks)
{
    EXPECT_EQ(0xa84ccd0d7a513001ull, fingerprint(rasterise(ApertureParams(), 64, 64)));

    {
        ApertureParams p;
        p.blades = 7;
        p.rotation = 23.;
        p.roundness = 0.3;
        p.softness = 0.4;
        p.sizeX = 0.8;
        p.sizeY = 0.6;
        p.gratingStrength = 0.8;
        p.gratingLength = 1.;
        p.scratchesStrength = 0.7;
        p.scratchesRotation = 35.;
        p.dustStrength = 0.9;
        p.dustSoftness = 0.3;
        EXPECT_EQ(0xc65b7af51405ee7eull, fingerprint(rasterise(p, 96, 80, ApertureImage(), kThreads, 0.37, -0.21)));
    }

    {
        std::vector<float> pixels(24 * 24);
        for (int y = 0; y < 24; ++y) {
            for (int x = 0; x < 24; ++x) {
                pixels[(std::size_t)y * 24 + x] = (float)((x * 7 + y * 3) % 11) / 10.f;
            }
        }
        ApertureImage image;
        image.pixels = pixels.data();
        image.width = 24;
        image.height = 24;
        ApertureParams p;
        p.softness = 0.3;
        p.imageStrength = 0.9;
        p.imageSizeX = 0.9;
        p.imageSizeY = 0.7;
        p.imageBlack = 0.1;
        p.imageWhite = 0.8;
        EXPECT_EQ(0x63b899170f07ec1aull, fingerprint(rasterise(p, 96, 80, image)));

        const std::vector<float> rgb = rasteriseRgb(p, 96, 80, image);
        const std::vector<float> single = rasterise(p, 96, 80, image);
        for (int c = 0; c < 3; ++c) {
            EXPECT_EQ(single, channelOf(rgb, c)) << c;
        }
    }
}

TEST(OpticsAperture, RedOnlyImageGivesNoGreenOrBlue)
{
    const int size = 16;
    std::vector<float> pixels((std::size_t)size * size * 3, 0.f);
    for (std::size_t i = 0; i < (std::size_t)size * size; ++i) {
        pixels[i * 3] = 1.f;
    }
    ApertureImage image;
    image.pixels = pixels.data();
    image.width = size;
    image.height = size;
    image.channels = 3;

    ApertureParams params = fullImageDisc();
    params.irisSize = 0.9;
    const std::vector<float> rgb = rasteriseRgb(params, 64, 64, image);
    const std::vector<float> red = channelOf(rgb, 0);
    for (float v : channelOf(rgb, 1)) {
        EXPECT_EQ(0.f, v);
    }
    for (float v : channelOf(rgb, 2)) {
        EXPECT_EQ(0.f, v);
    }
    ApertureParams plainParams = params;
    plainParams.imageStrength = 0.;
    const std::vector<float> plain = rasterise(plainParams, 64, 64);
    ASSERT_EQ(plain.size(), red.size());
    for (std::size_t i = 0; i < red.size(); ++i) {
        EXPECT_NEAR(plain[i], red[i], 1e-6) << i;
    }
    EXPECT_GT(mean(red), 0.5);

    // The single-channel entry point does not read a three-channel layer.
    ApertureFrame frame;
    frame.width = 64;
    frame.height = 64;
    std::vector<float> one((std::size_t)64 * 64, -1.f);
    EXPECT_FALSE(rasteriseAperture(params, frame, image, one.data(), kThreads));
}

TEST(OpticsAperture, EachChannelReadsItsOwnImageChannel)
{
    const int size = 16;
    std::vector<float> pixels((std::size_t)size * size * 3, 1.f);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const std::size_t i = ((std::size_t)y * size + x) * 3;
            if (x < size / 2) {
                pixels[i + 1] = 0.f;
            }
            if (y < size / 2) {
                pixels[i + 2] = 0.f;
            }
        }
    }
    ApertureImage image;
    image.pixels = pixels.data();
    image.width = size;
    image.height = size;
    image.channels = 3;
    const std::vector<float> rgb = rasteriseRgb(fullImageDisc(), 128, 128, image);
    const std::vector<float> r = channelOf(rgb, 0);
    const std::vector<float> g = channelOf(rgb, 1);
    const std::vector<float> b = channelOf(rgb, 2);
    EXPECT_GT(at(r, 128, 0.3, 0.3), 0.99f);
    EXPECT_EQ(0.f, at(g, 128, 0.3, 0.7));
    EXPECT_GT(at(g, 128, 0.7, 0.3), 0.99f);
    EXPECT_EQ(0.f, at(b, 128, 0.7, 0.3));
    EXPECT_GT(at(b, 128, 0.3, 0.7), 0.99f);
}

TEST(OpticsAperture, ASingleChannelImageGivesEqualChannels)
{
    const std::vector<float> pixels = leftBlackImage();
    ApertureImage image;
    image.pixels = pixels.data();
    image.width = 16;
    image.height = 16;
    const ApertureParams params = fullImageDisc();
    const std::vector<float> rgb = rasteriseRgb(params, 64, 64, image);
    const std::vector<float> single = rasterise(params, 64, 64, image);
    for (int c = 0; c < 3; ++c) {
        EXPECT_EQ(single, channelOf(rgb, c)) << c;
    }
    const std::vector<float> noImage = rasteriseRgb(ApertureParams(), 64, 64);
    EXPECT_EQ(rasterise(ApertureParams(), 64, 64), channelOf(noImage, 2));
}

TEST(OpticsAperture, IrisSizeScalesTheDiscRadius)
{
    const ApertureParams disc = plainDisc();
    const int size = 512;
    const double pixel = 2. / size;
    const double full = std::sqrt(area(rasterise(disc, size, size)) / kPi);
    EXPECT_NEAR(1., full, pixel);
    for (double iris : { 0.5, 0.25, 0.8 }) {
        ApertureParams p = disc;
        p.irisSize = iris;
        const std::vector<float> mask = rasterise(p, size, size);
        EXPECT_NEAR(iris, std::sqrt(area(mask) / kPi), pixel) << iris;
        for (float v : mask) {
            EXPECT_GE(v, 0.f);
            EXPECT_LE(v, 1.f);
        }
    }

    // Beyond 1 the glass keeps the rim.
    ApertureParams wide = disc;
    wide.irisSize = 3.;
    EXPECT_EQ(rasterise(disc, 64, 64), rasterise(wide, 64, 64));
    ApertureParams closed = disc;
    closed.irisSize = 0.;
    EXPECT_EQ(0., mean(rasterise(closed, 64, 64)));
}

TEST(OpticsAperture, IrisSoftnessFadesInwardFromTheEdge)
{
    ApertureParams p = plainDisc();
    p.irisSize = 0.8;
    p.irisSoftness = 0.5;
    const int size = 512;
    const std::vector<float> mask = rasterise(p, size, size);
    // Along the centre row from the middle outwards: 1 inside 0.4 (half of the iris's radius), then
    // falling, 0.5 midway, and 0 at the iris's edge.
    const auto radial = [&](double r) { return at(mask, size, 0.5 + r / 2., 0.5); };
    EXPECT_NEAR(1., radial(0.2), 1e-5);
    EXPECT_NEAR(1., radial(0.39), 1e-3);
    EXPECT_NEAR(0.5, radial(0.6), 0.02);
    EXPECT_LT(radial(0.78), 0.03);
    EXPECT_EQ(0.f, radial(0.9));
    float previous = 1.f;
    for (double r = 0.4; r < 0.8; r += 0.02) {
        const float v = radial(r);
        EXPECT_LE(v, previous + 1e-6f) << r;
        previous = v;
    }

    // With the iris at the rim, softness still fades inward from it.
    ApertureParams rim = p;
    rim.irisSize = 1.;
    rim.irisSoftness = 0.25;
    const std::vector<float> rimMask = rasterise(rim, size, size);
    EXPECT_NEAR(1., at(rimMask, size, 0.5 + 0.7 / 2., 0.5), 1e-3);
    EXPECT_NEAR(0.5, at(rimMask, size, 0.5 + 0.875 / 2., 0.5), 0.02);
    EXPECT_LT(mean(rimMask), mean(rasterise(plainDisc(), size, size)));
}

TEST(OpticsAperture, ImageRotationRotatesTheMap)
{
    const std::vector<float> pixels = leftBlackImage();
    ApertureImage image;
    image.pixels = pixels.data();
    image.width = 16;
    image.height = 16;
    const int size = 128;
    const double plainMean = mean(rasterise(plainDisc(), size, size));

    ApertureParams p = fullImageDisc();
    const std::vector<float> unrotated = rasterise(p, size, size, image);
    EXPECT_EQ(0.f, at(unrotated, size, 0.3, 0.5));
    EXPECT_GT(at(unrotated, size, 0.7, 0.5), 0.99f);

    // Counter-clockwise by 90 degrees: the black left half becomes the bottom half.
    p.imageRotation = 90.;
    const std::vector<float> rotated = rasterise(p, size, size, image);
    EXPECT_EQ(0.f, at(rotated, size, 0.5, 0.3));
    EXPECT_GT(at(rotated, size, 0.5, 0.7), 0.99f);
    EXPECT_EQ(0.f, at(rotated, size, 0.3, 0.3));
    EXPECT_EQ(0.f, at(rotated, size, 0.7, 0.3));
    EXPECT_GT(at(rotated, size, 0.3, 0.7), 0.99f);
    EXPECT_GT(at(rotated, size, 0.7, 0.7), 0.99f);
    EXPECT_NEAR(mean(unrotated), mean(rotated), plainMean * 0.01);

    p.imageRotation = 180.;
    const std::vector<float> flipped = rasterise(p, size, size, image);
    EXPECT_GT(at(flipped, size, 0.3, 0.5), 0.99f);
    EXPECT_EQ(0.f, at(flipped, size, 0.7, 0.5));

    p.imageRotation = 360.;
    const std::vector<float> turned = rasterise(p, size, size, image);
    for (std::size_t i = 0; i < turned.size(); ++i) {
        EXPECT_NEAR(unrotated[i], turned[i], 1e-4) << i;
    }
}

TEST(OpticsAperture, ANonSquareMapIsFittedByItsLongerSide)
{
    // 16 x 8, all ones: fitted by its width it spans x in [-1, 1] and y in [-0.5, 0.5].
    std::vector<float> pixels((std::size_t)16 * 8, 1.f);
    ApertureImage image;
    image.pixels = pixels.data();
    image.width = 16;
    image.height = 8;
    const int size = 128;

    ApertureParams p = fullImageDisc();
    p.imageFitLongerSide = true;
    const std::vector<float> fitted = rasterise(p, size, size, image);
    EXPECT_GT(at(fitted, size, 0.5, 0.5), 0.99f);
    EXPECT_GT(at(fitted, size, 0.5, 0.6), 0.99f);
    EXPECT_GT(at(fitted, size, 0.85, 0.5), 0.99f);
    EXPECT_EQ(0.f, at(fitted, size, 0.5, 0.85));
    EXPECT_EQ(0.f, at(fitted, size, 0.5, 0.15));

    // Not fitted, the map is stretched to the full square.
    p.imageFitLongerSide = false;
    const std::vector<float> stretched = rasterise(p, size, size, image);
    EXPECT_GT(at(stretched, size, 0.5, 0.85), 0.99f);

    // A tall map is fitted by its height, and rotating it by 90 degrees lays it flat.
    std::vector<float> tall((std::size_t)8 * 16, 1.f);
    ApertureImage tallImage;
    tallImage.pixels = tall.data();
    tallImage.width = 8;
    tallImage.height = 16;
    p.imageFitLongerSide = true;
    const std::vector<float> upright = rasterise(p, size, size, tallImage);
    EXPECT_GT(at(upright, size, 0.5, 0.85), 0.99f);
    EXPECT_EQ(0.f, at(upright, size, 0.85, 0.5));
    p.imageRotation = 90.;
    const std::vector<float> flat = rasterise(p, size, size, tallImage);
    EXPECT_GT(at(flat, size, 0.85, 0.5), 0.99f);
    EXPECT_EQ(0.f, at(flat, size, 0.5, 0.85));
}

TEST(OpticsAperture, ImageFitScalesTheMap)
{
    std::vector<float> pixels((std::size_t)16 * 16, 1.f);
    ApertureImage image;
    image.pixels = pixels.data();
    image.width = 16;
    image.height = 16;
    const int size = 128;

    ApertureParams p = fullImageDisc();
    p.imageFit = 0.5;
    const std::vector<float> small = rasterise(p, size, size, image);
    EXPECT_GT(at(small, size, 0.6, 0.5), 0.99f);
    EXPECT_EQ(0.f, at(small, size, 0.85, 0.5));
    p.imageFit = 2.;
    const std::vector<float> large = rasterise(p, size, size, image);
    EXPECT_GT(at(large, size, 0.85, 0.5), 0.99f);
}

namespace {

struct DoubleDefault {
    const char* name;
    const char* label;
    double value;
    int dimensions;
};

const DoubleDefault kDoubleDefaults[] = {
    { "Size", "Size", 0.75, 2 },
    { "Roundness", "Roundness", 0., 1 },
    { "Rotation", "Rotation", 0., 1 },
    { "Softness", "Softness", 0., 1 },
    { "GratingStrength", "Grating Strength", 0., 1 },
    { "GratingDensity", "Grating Density", 0.5, 1 },
    { "GratingLength", "Grating Length", 0.5, 1 },
    { "GratingWidth", "Grating Width", 0.25, 1 },
    { "GratingSoftness", "Grating Softness", 0., 1 },
    { "ScratchesStrength", "Scratches Strength", 0., 1 },
    { "ScratchesDensity", "Scratches Density", 0.5, 1 },
    { "ScratchesLength", "Scratches Length", 0.5, 1 },
    { "ScratchesWidth", "Scratches Width", 0.25, 1 },
    { "ScratchesRotation", "Scratches Rotation", 0., 1 },
    { "ScratchesRotationVariation", "Scratches Rotation Variation", 0., 1 },
    { "ScratchesSoftness", "Scratches Softness", 0., 1 },
    { "ScratchesParallax", "Scratches Parallax", 1., 2 },
    { "DustStrength", "Dust Strength", 0., 1 },
    { "DustDensity", "Dust Density", 0.5, 1 },
    { "DustRadius", "Dust Radius", 0.5, 1 },
    { "DustSoftness", "Dust Softness", 0., 1 },
    { "DustParallax", "Dust Parallax", 1., 2 },
    { "ImageStrength", "Image Strength", 0., 1 },
    { "ImageSize", "Image Size", 0.75, 2 },
    { "ImageBlack", "Image Black", 0., 1 },
    { "ImageWhite", "Image White", 1., 1 },
};

const char* const kGroups[] = { "Shape", "Grating", "Scratches", "Dust", "Image" };

KnobPagePtr
addPage(EffectInstance* effect)
{
    return AppManager::createKnob<KnobPage>(effect, std::string("Aperture"));
}

} // namespace

class OpticsApertureKnobsTest
    : public BaseTest {
};

TEST_F(OpticsApertureKnobsTest, EveryKnobHasItsDefault)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    EffectInstance* effect = node->getEffectInstance().get();
    ApertureKnobs::create(effect, addPage(effect), "aperture", "Aperture");

    for (const char* group : kGroups) {
        KnobIPtr knob = effect->getKnobByName(std::string("aperture") + group);
        ASSERT_TRUE(bool(std::dynamic_pointer_cast<KnobGroup>(knob))) << group;
        EXPECT_EQ(std::string("Aperture ") + group, knob->getLabel());
    }
    EXPECT_TRUE(std::dynamic_pointer_cast<KnobGroup>(effect->getKnobByName("apertureShape"))->getDefaultValue(0));
    EXPECT_FALSE(std::dynamic_pointer_cast<KnobGroup>(effect->getKnobByName("apertureDust"))->getDefaultValue(0));

    for (const DoubleDefault& d : kDoubleDefaults) {
        const std::string name = std::string("aperture") + d.name;
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(effect->getKnobByName(name));
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_EQ(std::string("Aperture ") + d.label, knob->getLabel()) << name;
        ASSERT_EQ(d.dimensions, knob->getDimension()) << name;
        for (int dim = 0; dim < d.dimensions; ++dim) {
            EXPECT_EQ(d.value, knob->getDefaultValue(dim)) << name << " " << dim;
        }
        EXPECT_TRUE(bool(std::dynamic_pointer_cast<KnobGroup>(knob->getParentKnob()))) << name;
    }

    KnobIntPtr blades = std::dynamic_pointer_cast<KnobInt>(effect->getKnobByName("apertureBlades"));
    ASSERT_TRUE(bool(blades));
    EXPECT_EQ(6, blades->getDefaultValue(0));
    EXPECT_EQ(2, blades->getMinimum(0));
    EXPECT_EQ(std::string("Aperture Blades"), blades->getLabel());
    EXPECT_EQ(effect->getKnobByName("apertureShape"), blades->getParentKnob());
}

TEST_F(OpticsApertureKnobsTest, ParamsReflectEdits)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    EffectInstance* effect = node->getEffectInstance().get();
    const ApertureKnobs knobs = ApertureKnobs::create(effect, addPage(effect), "aperture", "Aperture");

    const ApertureParams defaults = knobs.params(KnobReader(0., ViewIdx(0)));
    const ApertureParams expected;
    EXPECT_EQ(expected.sizeX, defaults.sizeX);
    EXPECT_EQ(expected.blades, defaults.blades);
    EXPECT_EQ(expected.dustParallaxY, defaults.dustParallaxY);
    EXPECT_EQ(expected.imageWhite, defaults.imageWhite);

    auto setDouble = [&](const char* name, double value, int dim) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(effect->getKnobByName(std::string("aperture") + name));
        ASSERT_TRUE(bool(knob)) << name;
        knob->setValue(value, ViewSpec::all(), dim);
    };
    setDouble("Size", 0.5, 0);
    setDouble("Size", 0.25, 1);
    setDouble("Roundness", 0.2, 0);
    setDouble("Rotation", 30., 0);
    setDouble("Softness", 0.1, 0);
    setDouble("GratingStrength", 0.3, 0);
    setDouble("GratingDensity", 0.4, 0);
    setDouble("GratingLength", 0.6, 0);
    setDouble("GratingWidth", 0.7, 0);
    setDouble("GratingSoftness", 0.8, 0);
    setDouble("ScratchesStrength", 0.15, 0);
    setDouble("ScratchesDensity", 0.25, 0);
    setDouble("ScratchesLength", 0.35, 0);
    setDouble("ScratchesWidth", 0.45, 0);
    setDouble("ScratchesRotation", 45., 0);
    setDouble("ScratchesRotationVariation", 0.55, 0);
    setDouble("ScratchesSoftness", 0.65, 0);
    setDouble("ScratchesParallax", 0.2, 0);
    setDouble("ScratchesParallax", 0.3, 1);
    setDouble("DustStrength", 0.9, 0);
    setDouble("DustDensity", 0.11, 0);
    setDouble("DustRadius", 0.22, 0);
    setDouble("DustSoftness", 0.33, 0);
    setDouble("DustParallax", 0.4, 0);
    setDouble("DustParallax", 0.6, 1);
    setDouble("ImageStrength", 0.5, 0);
    setDouble("ImageSize", 0.9, 0);
    setDouble("ImageSize", 0.8, 1);
    setDouble("ImageBlack", 0.1, 0);
    setDouble("ImageWhite", 0.9, 0);
    KnobIntPtr blades = std::dynamic_pointer_cast<KnobInt>(effect->getKnobByName("apertureBlades"));
    ASSERT_TRUE(bool(blades));
    blades->setValue(9, ViewSpec::all(), 0);

    const ApertureParams p = knobs.params(KnobReader(0., ViewIdx(0)));
    EXPECT_EQ(0.5, p.sizeX);
    EXPECT_EQ(0.25, p.sizeY);
    EXPECT_EQ(9, p.blades);
    EXPECT_EQ(0.2, p.roundness);
    EXPECT_EQ(30., p.rotation);
    EXPECT_EQ(0.1, p.softness);
    EXPECT_EQ(0.3, p.gratingStrength);
    EXPECT_EQ(0.4, p.gratingDensity);
    EXPECT_EQ(0.6, p.gratingLength);
    EXPECT_EQ(0.7, p.gratingWidth);
    EXPECT_EQ(0.8, p.gratingSoftness);
    EXPECT_EQ(0.15, p.scratchesStrength);
    EXPECT_EQ(0.25, p.scratchesDensity);
    EXPECT_EQ(0.35, p.scratchesLength);
    EXPECT_EQ(0.45, p.scratchesWidth);
    EXPECT_EQ(45., p.scratchesRotation);
    EXPECT_EQ(0.55, p.scratchesRotationVariation);
    EXPECT_EQ(0.65, p.scratchesSoftness);
    EXPECT_EQ(0.2, p.scratchesParallaxX);
    EXPECT_EQ(0.3, p.scratchesParallaxY);
    EXPECT_EQ(0.9, p.dustStrength);
    EXPECT_EQ(0.11, p.dustDensity);
    EXPECT_EQ(0.22, p.dustRadius);
    EXPECT_EQ(0.33, p.dustSoftness);
    EXPECT_EQ(0.4, p.dustParallaxX);
    EXPECT_EQ(0.6, p.dustParallaxY);
    EXPECT_EQ(0.5, p.imageStrength);
    EXPECT_EQ(0.9, p.imageSizeX);
    EXPECT_EQ(0.8, p.imageSizeY);
    EXPECT_EQ(0.1, p.imageBlack);
    EXPECT_EQ(0.9, p.imageWhite);
}

TEST_F(OpticsApertureKnobsTest, OmittedKnobsAreLeftToTheCaller)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    EffectInstance* effect = node->getEffectInstance().get();
    ApertureKnobOptions options;
    options.blades = false;
    options.rotation = false;
    const ApertureKnobs knobs = ApertureKnobs::create(effect, addPage(effect), "iris", "Iris", options);

    EXPECT_FALSE(bool(effect->getKnobByName("irisBlades")));
    EXPECT_FALSE(bool(effect->getKnobByName("irisRotation")));
    EXPECT_TRUE(bool(effect->getKnobByName("irisSize")));
    EXPECT_TRUE(bool(effect->getKnobByName("irisRoundness")));

    const KnobReader reader(0., ViewIdx(0));
    const ApertureParams p = knobs.params(reader);
    // The caller's reader counts every value read: 31 controls less the two omitted.
    EXPECT_EQ(29, reader.readCount());
    EXPECT_EQ(ApertureParams().blades, p.blades);
    EXPECT_EQ(ApertureParams().rotation, p.rotation);
}

TEST_F(OpticsApertureKnobsTest, IrisAndMapKnobsAreOptIn)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    EffectInstance* effect = node->getEffectInstance().get();
    ApertureKnobs::create(effect, addPage(effect), "aperture", "Aperture");
    EXPECT_FALSE(bool(effect->getKnobByName("irisSize")));
    EXPECT_FALSE(bool(effect->getKnobByName("irisSoftness")));
    EXPECT_FALSE(bool(effect->getKnobByName("apertureMapFit")));
}

TEST_F(OpticsApertureKnobsTest, IrisAndMapParamsReflectEdits)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    EffectInstance* effect = node->getEffectInstance().get();
    ApertureKnobOptions options;
    options.blades = false;
    options.rotation = false;
    options.shape = false;
    options.iris = true;
    options.map = true;
    const ApertureKnobs knobs = ApertureKnobs::create(effect, addPage(effect), "aperture", "Aperture", options);

    const char* const names[] = { "irisSize", "irisSoftness", "apertureMapFit", "apertureRotation" };
    const char* const labels[] = { "Iris Size", "Iris Softness", "Aperture Map Fit", "Aperture Rotation" };
    const double defaults[] = { 1., 0., 1., 0. };
    for (int i = 0; i < 4; ++i) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(effect->getKnobByName(names[i]));
        ASSERT_TRUE(bool(knob)) << names[i];
        EXPECT_EQ(std::string(labels[i]), knob->getLabel()) << names[i];
        EXPECT_EQ(defaults[i], knob->getDefaultValue(0)) << names[i];
    }

    const ApertureParams d = knobs.params(KnobReader(0., ViewIdx(0)));
    EXPECT_EQ(1., d.irisSize);
    EXPECT_EQ(0., d.irisSoftness);
    EXPECT_EQ(1., d.imageFit);
    EXPECT_EQ(0., d.imageRotation);
    EXPECT_TRUE(d.imageFitLongerSide);

    const double edits[] = { 0.6, 0.3, 1.5, 90. };
    for (int i = 0; i < 4; ++i) {
        std::dynamic_pointer_cast<KnobDouble>(effect->getKnobByName(names[i]))->setValue(edits[i], ViewSpec::all(), 0);
    }
    const ApertureParams p = knobs.params(KnobReader(0., ViewIdx(0)));
    EXPECT_EQ(0.6, p.irisSize);
    EXPECT_EQ(0.3, p.irisSoftness);
    EXPECT_EQ(1.5, p.imageFit);
    EXPECT_EQ(90., p.imageRotation);
}
