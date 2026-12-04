/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Generator/LensFlareStarburst.h"
#include "Engine/Optics/Aperture.h"
#include "Engine/Optics/Spectral.h"

namespace {

namespace Starburst = Natron::LensFlareStarburst;
namespace Optics = Natron::Optics;

const std::function<bool()> kNeverAborted;

Starburst::Settings
discSettings(int resolution,
             double size)
{
    Starburst::Settings s;
    s.resolution = resolution;
    s.aperture.sizeX = size;
    s.aperture.sizeY = size;
    s.aperture.blades = 360;

    return s;
}

Starburst::Texture
texture(const Starburst::Settings& settings)
{
    Starburst::Texture t;
    EXPECT_TRUE(Starburst::renderTexture(settings, 2, kNeverAborted, &t));

    return t;
}

float
power(const Starburst::Texture& t,
      int x,
      int y)
{
    return t.levels[0][(std::size_t)y * t.size + x];
}

TEST(LensFlareStarburstTexture, SixBladeSpectrumHasSixFoldSymmetry)
{
    Starburst::Settings s;
    s.resolution = 512;
    s.aperture.blades = 6;
    const Starburst::Texture t = texture(s);
    ASSERT_EQ(t.size, 512);
    const int n = t.size;
    const double centre = n / 2.;
    const double rMin = 8.;
    const double rMax = n / 4.;
    double sector[6] = { 0., 0., 0., 0., 0., 0. };
    double total = 0.;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const double dx = x - centre;
            const double dy = y - centre;
            const double r = std::hypot(dx, dy);
            if (r < rMin || r > rMax) {
                continue;
            }
            double angle = std::atan2(dy, dx);
            if (angle < 0.) {
                angle += 2. * std::numbers::pi;
            }
            const int index = std::min(5, (int)(angle / (std::numbers::pi / 3.)));
            sector[index] += power(t, x, y);
            total += power(t, x, y);
        }
    }
    ASSERT_GT(total, 0.);
    // Each 60 degree sector holds a sixth of the energy to within 1% of the total: the six spikes
    // of a hexagon lie on and between the texel lattice's rows, so they sample differently.
    for (int i = 0; i < 6; ++i) {
        EXPECT_NEAR(sector[i] / total, 1. / 6., 0.01) << "sector " << i;
    }
}

TEST(LensFlareStarburstTexture, DiscFirstDarkRingIsAtTheAiryRadius)
{
    const double size = 0.2;
    const Starburst::Texture t = texture(discSettings(512, size));
    const int n = t.size;
    // The mask's disc has radius size * n / 2 texels; the first zero of J1 is at 3.8317.
    const double expected = 3.8317 / (2. * std::numbers::pi) * n / (size * n / 2.);
    const int bins = 32;
    std::vector<double> sum(bins, 0.);
    std::vector<int> count(bins, 0);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const double r = std::hypot(x - n / 2., y - n / 2.);
            const int bin = (int)std::floor(r * 2.);
            if (bin < bins) {
                sum[bin] += power(t, x, y);
                ++count[bin];
            }
        }
    }
    int minimum = 4;
    for (int b = 4; b < bins; ++b) {
        if (sum[b] / count[b] < sum[minimum] / count[minimum]) {
            minimum = b;
        }
        if (b > 2 * (expected + 3.)) {
            break;
        }
    }
    const double found = (minimum + 0.5) / 2.;
    EXPECT_NEAR(found, expected, 1.);
}

TEST(LensFlareStarburstTexture, MipChainAveragesDownToOneTexel)
{
    const Starburst::Texture t = texture(discSettings(256, 0.5));
    ASSERT_EQ((int)t.levels.size(), 9);
    EXPECT_EQ((int)t.levels.back().size(), 1);
    EXPECT_EQ(t.peak, power(t, t.size / 2, t.size / 2));
    double mean0 = 0.;
    for (const float v : t.levels[0]) {
        mean0 += v;
    }
    mean0 /= (double)t.levels[0].size();
    for (std::size_t l = 1; l < t.levels.size(); ++l) {
        double mean = 0.;
        for (const float v : t.levels[l]) {
            mean += v;
        }
        mean /= (double)t.levels[l].size();
        EXPECT_NEAR(mean, mean0, mean0 * 1e-4) << "level " << l;
    }
}

TEST(LensFlareStarburstTexture, RejectsResolutionsThatAreNotPowersOfTwo)
{
    Starburst::Texture t;
    Starburst::Settings s;
    s.resolution = 300;
    EXPECT_FALSE(Starburst::renderTexture(s, 2, kNeverAborted, &t));
    s.resolution = 1;
    EXPECT_FALSE(Starburst::renderTexture(s, 2, kNeverAborted, &t));
}

TEST(LensFlareStarburstCache, IdenticalParametersHitTheCache)
{
    Starburst::Cache cache(4);
    Starburst::Settings s = discSettings(256, 0.5);
    const auto first = cache.get(s, 2, kNeverAborted);
    ASSERT_TRUE(first != nullptr);
    const auto second = cache.get(s, 2, kNeverAborted);
    EXPECT_TRUE(second == first);
    EXPECT_EQ(cache.misses(), (uint64_t)1);
    EXPECT_EQ(cache.hits(), (uint64_t)1);

    s.aperture.sizeX = 0.6;
    const auto third = cache.get(s, 2, kNeverAborted);
    EXPECT_TRUE(third != first);
    EXPECT_EQ(cache.misses(), (uint64_t)2);
}

TEST(LensFlareStarburstCache, LightPositionKeysTheCacheOnlyWithParallax)
{
    Starburst::Cache cache(4);
    Starburst::Settings s = discSettings(256, 0.5);
    s.lightX = 0.3;
    const auto first = cache.get(s, 2, kNeverAborted);
    s.lightX = -0.4;
    s.lightY = 0.2;
    EXPECT_TRUE(cache.get(s, 2, kNeverAborted) == first);

    s.aperture.dustStrength = 1.;
    s.aperture.dustParallaxX = 1.;
    s.aperture.dustParallaxY = 1.;
    s.lightX = 0.3;
    s.lightY = 0.;
    const auto dusty = cache.get(s, 2, kNeverAborted);
    s.lightX = 0.31;
    const auto moved = cache.get(s, 2, kNeverAborted);
    EXPECT_TRUE(dusty != moved);
    s.lightX = 0.3;
    EXPECT_TRUE(cache.get(s, 2, kNeverAborted) == dusty);

    s.aperture.dustParallaxX = 0.;
    s.aperture.dustParallaxY = 0.;
    s.lightX = 0.31;
    const auto still = cache.get(s, 2, kNeverAborted);
    s.lightX = 0.5;
    EXPECT_TRUE(cache.get(s, 2, kNeverAborted) == still);
}

TEST(LensFlareStarburstCache, AbortedRendersAreNotCached)
{
    Starburst::Cache cache(4);
    const std::function<bool()> aborted = []() { return true; };
    EXPECT_TRUE(cache.get(discSettings(256, 0.5), 2, aborted) == nullptr);
    EXPECT_EQ(cache.size(), (std::size_t)0);
}

struct Rendered {
    int width = 0;
    int height = 0;
    std::vector<float> rgb;

    float green(int x,
                int y) const
    {
        return rgb[((std::size_t)y * width + x) * 3 + 1];
    }
};

std::vector<Optics::Rgb>
whiteTable()
{
    return std::vector<Optics::Rgb>(Starburst::kSpectrumEntries, Optics::Rgb { 1., 1., 1. });
}

// Only the wavelengths within +-5 nm of the reference carry any colour, so that the wavelength
// stretch does not smear the rings.
std::vector<Optics::Rgb>
narrowTable()
{
    std::vector<Optics::Rgb> table(Starburst::kSpectrumEntries, Optics::Rgb { 0., 0., 0. });
    for (int i = 0; i < Starburst::kSpectrumEntries; ++i) {
        if (std::fabs(Optics::kSpectralMinNm + i - Starburst::kReferenceWavelengthNm) <= 5.) {
            table[i] = Optics::Rgb { 1., 1., 1. };
        }
    }

    return table;
}

// A square window centred on a light, with `texelsPerPixel` texels of the pattern in each pixel at
// the reference wavelength and scale 1.
Starburst::Layout
layoutFor(int size,
          double texelsPerPixel)
{
    Starburst::Layout layout;
    layout.window.x1 = 0;
    layout.window.y1 = 0;
    layout.window.x2 = size;
    layout.window.y2 = size;
    layout.lightX = size / 2.;
    layout.lightY = size / 2.;
    const double texelMm = Starburst::kReferenceWavelengthNm * 1e-6 * Starburst::kDefaultFNumber;
    layout.mmPerPixelX = texelsPerPixel * texelMm;
    layout.mmPerPixelY = layout.mmPerPixelX;
    layout.renderScale = 1.;

    return layout;
}

Rendered
render(const Starburst::Texture& t,
       const std::vector<Optics::Rgb>& table,
       const Starburst::Sampler& sampler,
       const Starburst::Layout& layout,
       int threads = 2)
{
    Rendered out;
    out.width = layout.window.width();
    out.height = layout.window.height();
    out.rgb.assign((std::size_t)out.width * out.height * 3, 0.f);
    EXPECT_TRUE(Starburst::rasteriseStarburst(t, table, sampler, layout, threads, kNeverAborted, out.rgb.data()));

    return out;
}

double
total(const Rendered& r)
{
    double sum = 0.;
    for (const float v : r.rgb) {
        sum += v;
    }

    return sum;
}

Starburst::Sampler
exactSampler(int bits)
{
    Starburst::Sampler s;
    s.sampleBits = bits;
    s.vignetting = 0.;
    s.blur = 0.;
    s.rotation = 0.;

    return s;
}

TEST(LensFlareStarburstSampler, ResultIsDeterministicAndThreadCountIndependent)
{
    const Starburst::Texture t = texture(discSettings(256, 0.3));
    Starburst::Sampler sampler = exactSampler(6);
    sampler.blur = 1.5;
    sampler.rotation = 20.;
    const Starburst::Layout layout = layoutFor(48, 0.5);
    const Rendered a = render(t, whiteTable(), sampler, layout, 1);
    const Rendered b = render(t, whiteTable(), sampler, layout, 1);
    const Rendered c = render(t, whiteTable(), sampler, layout, 4);
    EXPECT_TRUE(a.rgb == b.rgb);
    EXPECT_TRUE(a.rgb == c.rgb);
    EXPECT_GT(total(a), 0.);
}

TEST(LensFlareStarburstSampler, PcgHashIsAMixingFunction)
{
    EXPECT_TRUE(Starburst::pcgHash(0) != Starburst::pcgHash(1));
    EXPECT_EQ(Starburst::pcgHash(12345u), Starburst::pcgHash(12345u));
    for (uint32_t v = 0; v < 1000; ++v) {
        const float u = Starburst::unitFloat(Starburst::pcgHash(v));
        EXPECT_TRUE(u >= 0.f && u < 1.f);
    }
}

// The radius in pixels of the first minimum of the angle-averaged green channel past the core.
double
firstRingRadius(const Rendered& r,
                double lightX,
                double lightY,
                double fromRadius,
                double toRadius)
{
    const int bins = (int)std::ceil(toRadius * 2.) + 1;
    std::vector<double> sum(bins, 0.);
    std::vector<int> count(bins, 0);
    for (int y = 0; y < r.height; ++y) {
        for (int x = 0; x < r.width; ++x) {
            const double d = std::hypot(x + 0.5 - lightX, y + 0.5 - lightY);
            const int bin = (int)std::floor(d * 2.);
            if (bin < bins) {
                sum[bin] += r.green(x, y);
                ++count[bin];
            }
        }
    }
    int best = (int)std::floor(fromRadius * 2.);
    for (int b = best; b < bins; ++b) {
        if (count[b] > 0 && sum[b] / count[b] < sum[best] / std::max(count[best], 1)) {
            best = b;
        }
    }

    return (best + 0.5) / 2.;
}

TEST(LensFlareStarburstSampler, DoublingTheScaleDoublesTheFirstRingRadius)
{
    const double size = 0.2;
    const Starburst::Texture t = texture(discSettings(512, size));
    const double ringTexels = 3.8317 / (2. * std::numbers::pi) * t.size / (size * t.size / 2.);
    double radius[2];
    for (int i = 0; i < 2; ++i) {
        Starburst::Sampler sampler = exactSampler(10);
        sampler.scale = 1. + i;
        const double texelsPerPixel = 0.25;
        const Starburst::Layout layout = layoutFor(112, texelsPerPixel);
        const Rendered r = render(t, narrowTable(), sampler, layout);
        const double expected = ringTexels / (texelsPerPixel / sampler.scale);
        radius[i] = firstRingRadius(r, layout.lightX, layout.lightY, expected * 0.6, expected * 1.4);
        EXPECT_NEAR(radius[i], expected, 1.5) << "scale " << sampler.scale;
    }
    EXPECT_NEAR(radius[1], 2. * radius[0], 1.);
}

TEST(LensFlareStarburstSampler, UnrotatedUnblurredPatternIsSymmetricAboutTheLight)
{
    Starburst::Settings s;
    s.resolution = 512;
    s.aperture.blades = 5;
    const Starburst::Texture t = texture(s);
    const Starburst::Layout layout = layoutFor(128, 0.5);
    const Rendered r = render(t, whiteTable(), exactSampler(10), layout);
    double all = 0.;
    for (int y = 0; y < r.height; ++y) {
        for (int x = 0; x < r.width; ++x) {
            all += r.green(x, y);
        }
    }
    ASSERT_GT(all, 0.);
    double left = 0.;
    double bottom = 0.;
    double mirrored = 0.;
    for (int y = 0; y < r.height; ++y) {
        for (int x = 0; x < r.width; ++x) {
            const double v = r.green(x, y);
            if (x < r.width / 2) {
                left += v;
            }
            if (y < r.height / 2) {
                bottom += v;
            }
            mirrored += std::fabs(v - r.green(r.width - 1 - x, r.height - 1 - y));
        }
    }
    // The spectrum of a real mask is point-symmetric, so halves split the energy evenly.
    EXPECT_NEAR(left / all, 0.5, 0.01);
    EXPECT_NEAR(bottom / all, 0.5, 0.01);
    // The samples differ from pixel to pixel, so mirrored pixels agree to the Monte Carlo noise.
    EXPECT_LT(mirrored / all, 0.25);
}

TEST(LensFlareStarburstSampler, EnergyScalesLinearlyWithIntensity)
{
    const Starburst::Texture t = texture(discSettings(256, 0.3));
    const Starburst::Sampler sampler = exactSampler(5);
    const Starburst::Layout layout = layoutFor(64, 0.5);
    const double one = total(render(t, whiteTable(), sampler, layout));
    std::vector<Optics::Rgb> triple = whiteTable();
    for (Optics::Rgb& c : triple) {
        for (double& v : c) {
            v *= 3.;
        }
    }
    const double three = total(render(t, triple, sampler, layout));
    ASSERT_GT(one, 0.);
    EXPECT_NEAR(three / one, 3., 1e-4);
}

TEST(LensFlareStarburstSampler, StarburstCarriesTheLightsWholeIntensity)
{
    const Starburst::Texture t = texture(discSettings(256, 0.3));
    const Starburst::Sampler sampler = exactSampler(6);
    const Starburst::Layout layout = layoutFor(256, 1.);
    const Rendered r = render(t, whiteTable(), sampler, layout);
    double green = 0.;
    for (int y = 0; y < r.height; ++y) {
        for (int x = 0; x < r.width; ++x) {
            green += r.green(x, y);
        }
    }
    EXPECT_GT(green, 0.9);
    EXPECT_LT(green, 1.02);
}

TEST(LensFlareStarburstSampler, SpectrumTableScalesWithIntensityAndTint)
{
    std::vector<Optics::Rgb> one;
    std::vector<Optics::Rgb> scaled;
    std::string error;
    ASSERT_TRUE(Starburst::spectrumTable("D65", Optics::kXyzD65ToRec709, Optics::SpectralWhite::Physical, { 1., 1., 1. }, 1., &one, &error));
    ASSERT_TRUE(Starburst::spectrumTable("D65", Optics::kXyzD65ToRec709, Optics::SpectralWhite::Physical, { 1., 0.5, 0. }, 2., &scaled, &error));
    ASSERT_EQ((int)one.size(), Starburst::kSpectrumEntries);
    ASSERT_EQ((int)scaled.size(), Starburst::kSpectrumEntries);
    for (int i = 0; i < Starburst::kSpectrumEntries; ++i) {
        EXPECT_NEAR(scaled[i][0], 2. * one[i][0], 1e-9);
        EXPECT_NEAR(scaled[i][1], one[i][1], 1e-9);
        EXPECT_EQ(scaled[i][2], 0.);
    }
}

TEST(LensFlareStarburstSampler, LongerWavelengthsMakeLargerPatterns)
{
    const double size = 0.2;
    const Starburst::Texture t = texture(discSettings(512, size));
    const double ringTexels = 3.8317 / (2. * std::numbers::pi) * t.size / (size * t.size / 2.);
    const Starburst::Layout layout = layoutFor(112, 0.25);
    const Starburst::Sampler sampler = exactSampler(10);
    double radius[2];
    for (int i = 0; i < 2; ++i) {
        std::vector<Optics::Rgb> table(Starburst::kSpectrumEntries, Optics::Rgb { 0., 0., 0. });
        const double centre = i == 0 ? 450. : 650.;
        const double expected = ringTexels / 0.25 * centre / Starburst::kReferenceWavelengthNm;
        for (int k = 0; k < Starburst::kSpectrumEntries; ++k) {
            if (std::fabs(Optics::kSpectralMinNm + k - centre) <= 5.) {
                table[k] = Optics::Rgb { 1., 1., 1. };
            }
        }
        const Rendered r = render(t, table, sampler, layout);
        radius[i] = firstRingRadius(r, layout.lightX, layout.lightY, expected * 0.6, expected * 1.4);
    }
    EXPECT_NEAR(radius[1] / radius[0], 650. / 450., 0.1);
}

TEST(LensFlareStarburstSampler, NothingIsDrawnBeyondTheTexture)
{
    const Starburst::Texture t = texture(discSettings(256, 0.3));
    const Starburst::Sampler sampler = exactSampler(4);
    Starburst::Layout layout = layoutFor(64, 8.);
    const Rendered r = render(t, whiteTable(), sampler, layout);
    // At 8 texels a pixel the texture's radius of 128 texels (1.3x with the longest wavelength)
    // spans about 21 pixels around the light.
    for (int y = 0; y < r.height; ++y) {
        for (int x = 0; x < r.width; ++x) {
            if (std::hypot(x + 0.5 - 32., y + 0.5 - 32.) > 23.) {
                EXPECT_EQ(r.green(x, y), 0.f);
            }
        }
    }
}

} // namespace
