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
#include <map>
#include <numbers>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Generator/LensFlareStarburst.h"
#include "Engine/Optics/Aperture.h"
#include "Engine/Optics/Spectral.h"

namespace {

namespace Starburst = Natron::LensFlareStarburst;
namespace Optics = Natron::Optics;

const std::function<bool()> kNeverAborted;

// The mask's cost grows with its blade count; 64 blades differ from a disc by 0.1% of its radius.
Starburst::Settings
discSettings(int resolution,
             double size)
{
    Starburst::Settings s;
    s.resolution = resolution;
    s.aperture.sizeX = size;
    s.aperture.sizeY = size;
    s.aperture.blades = 64;

    return s;
}

// Textures are shared between the tests that build the same mask; the key holds every setting the
// tests vary.
const Starburst::Texture&
texture(const Starburst::Settings& settings)
{
    static std::map<std::tuple<int, double, double, int>, Starburst::Texture> built;
    const auto key = std::make_tuple(settings.resolution, settings.aperture.sizeX, settings.aperture.sizeY, settings.aperture.blades);
    auto it = built.find(key);
    if (it == built.end()) {
        Starburst::Texture t;
        EXPECT_TRUE(Starburst::renderTexture(settings, 2, kNeverAborted, &t));
        it = built.emplace(key, std::move(t)).first;
    }

    return it->second;
}

double
power(const Starburst::Texture& t,
      int x,
      int y)
{
    return t.texel(x, y);
}

TEST(LensFlareStarburstTexture, SixBladeSpectrumHasSixFoldSymmetry)
{
    Starburst::Settings s;
    s.resolution = 512;
    s.aperture.blades = 6;
    const Starburst::Texture& t = texture(s);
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
    const Starburst::Texture& t = texture(discSettings(512, size));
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

TEST(LensFlareStarburstTexture, SummedAreaTableHoldsTheSpectrum)
{
    const Starburst::Texture& t = texture(discSettings(256, 0.5));
    ASSERT_EQ(t.size, 256);
    ASSERT_EQ(t.integral.size(), (std::size_t)257 * 257);
    double sum = 0.;
    double peak = 0.;
    for (int y = 0; y < t.size; ++y) {
        for (int x = 0; x < t.size; ++x) {
            EXPECT_GT(power(t, x, y), -1e-9 * t.total);
            sum += power(t, x, y);
            peak = std::max(peak, power(t, x, y));
        }
    }
    EXPECT_NEAR(sum, t.total, t.total * 1e-9);
    EXPECT_NEAR(power(t, t.size / 2, t.size / 2), peak, peak * 1e-9);
    EXPECT_NEAR(t.peak, peak, peak * 1e-6);
    EXPECT_EQ(t.opening, 0.5);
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
    Starburst::Cache cache;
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
    Starburst::Cache cache;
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
    Starburst::Cache cache;
    const std::function<bool()> aborted = []() { return true; };
    EXPECT_TRUE(cache.get(discSettings(256, 0.5), 2, aborted) == nullptr);
    EXPECT_EQ(cache.size(), (std::size_t)0);
}

// Five lights with parallax each need their own texture; a budget too small for one texture still
// keeps every texture a render draws, so the next render of the same lights hits.
TEST(LensFlareStarburstCache, EveryLightOfARenderStaysCachedOverBudget)
{
    Starburst::Settings s = discSettings(64, 0.5);
    s.aperture.dustStrength = 1.;
    s.aperture.dustParallaxX = 1.;
    const int lights = 5;
    for (const std::size_t keep : { (std::size_t)lights, (std::size_t)1 }) {
        Starburst::Cache cache(1);
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < lights; ++i) {
                s.lightX = 0.1 * i;
                EXPECT_TRUE(cache.get(s, 2, kNeverAborted, Starburst::ImageLoader(), keep) != nullptr);
            }
        }
        if (keep == (std::size_t)lights) {
            EXPECT_EQ(cache.misses(), (uint64_t)lights);
            EXPECT_EQ(cache.hits(), (uint64_t)lights);
            EXPECT_EQ(cache.size(), (std::size_t)lights);
        } else {
            EXPECT_EQ(cache.misses(), (uint64_t)(2 * lights));
            EXPECT_EQ(cache.size(), (std::size_t)1);
        }
        EXPECT_GT(cache.bytes(), (std::size_t)0);
    }

    Starburst::Cache roomy;
    s.lightX = 0.;
    const auto first = roomy.get(s, 2, kNeverAborted);
    ASSERT_TRUE(first != nullptr);
    EXPECT_EQ(roomy.bytes(), first->bytes());
    roomy.clear();
    EXPECT_EQ(roomy.bytes(), (std::size_t)0);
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

// A square window centred on a light, with `texelsPerPixel` texels of the pattern of a texture whose
// opening is `opening` in each pixel at the reference wavelength and scale 1.
Starburst::Layout
layoutFor(int size,
          double texelsPerPixel,
          double opening)
{
    Starburst::Layout layout;
    layout.window.x1 = 0;
    layout.window.y1 = 0;
    layout.window.x2 = size;
    layout.window.y2 = size;
    layout.lightX = size / 2.;
    layout.lightY = size / 2.;
    const double texelMm = Starburst::kReferenceWavelengthNm * 1e-6 * Starburst::kDefaultFNumber * opening;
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
    const Starburst::Texture& t = texture(discSettings(128, 0.3));
    Starburst::Sampler sampler = exactSampler(4);
    sampler.blur = 1.5;
    sampler.rotation = 20.;
    const Starburst::Layout layout = layoutFor(32, 0.5, t.opening);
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
    const Starburst::Texture& t = texture(discSettings(256, size));
    const double ringTexels = 3.8317 / (2. * std::numbers::pi) * t.size / (size * t.size / 2.);
    double radius[2];
    for (int i = 0; i < 2; ++i) {
        Starburst::Sampler sampler = exactSampler(7);
        sampler.scale = 1. + i;
        const double texelsPerPixel = 0.25;
        const Starburst::Layout layout = layoutFor(112, texelsPerPixel, t.opening);
        const Rendered r = render(t, narrowTable(), sampler, layout);
        const double expected = ringTexels / (texelsPerPixel / sampler.scale);
        radius[i] = firstRingRadius(r, layout.lightX, layout.lightY, expected * 0.6, expected * 1.4);
        EXPECT_NEAR(radius[i], expected, 1.5) << "scale " << sampler.scale;
    }
    EXPECT_NEAR(radius[1], 2. * radius[0], 1.);
}

// A disc's first dark ring lies 1.22 wavelength x f-number from the light, whatever the disc's size
// in the mask.
TEST(LensFlareStarburstSampler, HalvingTheApertureSizeKeepsTheFirstRingAtAFixedFStop)
{
    const double mmPerPixel = 1e-4;
    const double expected = 3.8317 / std::numbers::pi * Starburst::kReferenceWavelengthNm * 1e-6 * Starburst::kDefaultFNumber / mmPerPixel;
    double radius[2];
    for (int i = 0; i < 2; ++i) {
        const double size = i == 0 ? 0.2 : 0.1;
        const Starburst::Texture& t = texture(discSettings(256, size));
        Starburst::Layout layout = layoutFor(64, 1., 1.);
        layout.mmPerPixelX = mmPerPixel;
        layout.mmPerPixelY = mmPerPixel;
        const Rendered r = render(t, narrowTable(), exactSampler(6), layout);
        radius[i] = firstRingRadius(r, layout.lightX, layout.lightY, expected * 0.6, expected * 1.4);
        EXPECT_NEAR(radius[i], expected, 1.) << "size " << size;
    }
    EXPECT_NEAR(radius[1], radius[0], 1.);
}

// The first minimum of the green channel along the axis through the light, x when alongX is true
// and y otherwise, between fromRadius and toRadius pixels, refined by a parabola through it and its
// neighbours. The light must sit on a pixel corner, (width / 2, height / 2).
double
firstAxisMinimum(const Rendered& r,
                 bool alongX,
                 double fromRadius,
                 double toRadius)
{
    const int cx = r.width / 2;
    const int cy = r.height / 2;
    const int length = alongX ? cx : cy;
    std::vector<double> profile(length, 0.);
    for (int i = 0; i < length; ++i) {
        for (int side = 0; side < 2; ++side) {
            const int along = side == 0 ? i : -1 - i;
            for (int across = -1; across <= 0; ++across) {
                profile[i] += alongX ? r.green(cx + along, cy + across) : r.green(cx + across, cy + along);
            }
        }
    }
    const int from = std::max(1, (int)std::floor(fromRadius - 0.5));
    const int to = std::min(length - 2, (int)std::ceil(toRadius - 0.5));
    int best = from;
    for (int i = from; i <= to; ++i) {
        if (profile[i] < profile[best]) {
            best = i;
        }
    }
    const double a = profile[best - 1];
    const double b = profile[best];
    const double c = profile[best + 1];
    const double curvature = a - 2. * b + c;
    const double offset = curvature > 0. ? std::clamp(0.5 * (a - c) / curvature, -0.5, 0.5) : 0.;

    return best + 0.5 + offset;
}

// The f-number is the focal length over the opening's area-equivalent diameter, and the sensor's
// bin spacing is the same along both axes, so an oval's rings scale by the inverse of its extent
// along each axis about the round opening's 1.22 wavelength x f-number.
TEST(LensFlareStarburstSampler, OvalApertureStretchesTheRingsByTheInverseRatio)
{
    const double mmPerPixel = 1e-4;
    const double roundRing = 3.8317 / std::numbers::pi * Starburst::kReferenceWavelengthNm * 1e-6 * Starburst::kDefaultFNumber / mmPerPixel;
    const double sizeX = 0.2;
    const double sizeY = 0.1;
    Starburst::Settings oval = discSettings(256, sizeX);
    oval.aperture.sizeY = sizeY;
    const Starburst::Texture& ovalTexture = texture(oval);
    const Starburst::Texture& roundTexture = texture(discSettings(256, sizeX));
    EXPECT_NEAR(ovalTexture.opening, std::sqrt(sizeX * sizeY), 1e-12);
    EXPECT_NEAR(roundTexture.opening, sizeX, 1e-15);
    Starburst::Layout layout = layoutFor(80, 1., 1.);
    layout.mmPerPixelX = mmPerPixel;
    layout.mmPerPixelY = mmPerPixel;
    const Rendered ovalImage = render(ovalTexture, narrowTable(), exactSampler(6), layout);
    const Rendered roundImage = render(roundTexture, narrowTable(), exactSampler(6), layout);

    const double expectedX = roundRing * std::sqrt(sizeY / sizeX);
    const double expectedY = roundRing * std::sqrt(sizeX / sizeY);
    const double ovalX = firstAxisMinimum(ovalImage, true, expectedX * 0.7, expectedX * 1.3);
    const double ovalY = firstAxisMinimum(ovalImage, false, expectedY * 0.7, expectedY * 1.3);
    EXPECT_NEAR(ovalX, expectedX, 1.);
    EXPECT_NEAR(ovalY, expectedY, 1.);
    EXPECT_NEAR(ovalY / ovalX, sizeX / sizeY, 0.1);

    const double roundX = firstAxisMinimum(roundImage, true, roundRing * 0.7, roundRing * 1.3);
    const double roundY = firstAxisMinimum(roundImage, false, roundRing * 0.7, roundRing * 1.3);
    EXPECT_NEAR(roundX, roundRing, 1.);
    EXPECT_NEAR(roundY, roundRing, 1.);
    EXPECT_NEAR(std::sqrt(ovalX * ovalY), roundRing, 1.);
}

double
mirroredDifference(const Rendered& r,
                   bool flipX,
                   bool flipY)
{
    double difference = 0.;
    for (int y = 0; y < r.height; ++y) {
        for (int x = 0; x < r.width; ++x) {
            const int mx = flipX ? r.width - 1 - x : x;
            const int my = flipY ? r.height - 1 - y : y;
            difference += std::fabs(r.green(x, y) - r.green(mx, my));
        }
    }

    return difference / total(r) * 3.;
}

TEST(LensFlareStarburstSampler, UnrotatedUnblurredPatternIsSymmetricAboutTheLight)
{
    Starburst::Settings s;
    s.resolution = 256;
    s.aperture.blades = 5;
    const Starburst::Texture& t = texture(s);
    const Starburst::Layout layout = layoutFor(128, 0.5, t.opening);
    const Rendered r = render(t, whiteTable(), exactSampler(8), layout);
    double all = 0.;
    double left = 0.;
    double bottom = 0.;
    for (int y = 0; y < r.height; ++y) {
        for (int x = 0; x < r.width; ++x) {
            const double v = r.green(x, y);
            all += v;
            if (x < r.width / 2) {
                left += v;
            }
            if (y < r.height / 2) {
                bottom += v;
            }
        }
    }
    ASSERT_GT(all, 0.);
    // The spectrum of a real mask is point-symmetric, so halves split the energy evenly.
    EXPECT_NEAR(left / all, 0.5, 0.01);
    EXPECT_NEAR(bottom / all, 0.5, 0.01);
    // The samples differ from pixel to pixel, so mirrored pixels agree to the Monte Carlo noise.
    EXPECT_LT(mirroredDifference(r, true, true), 0.25);
}

// A hexagon with a corner on the x axis is mirror-symmetric about both axes, and so is its far
// field. A rotation smear of up to the same angle either way keeps that symmetry, so it is checked
// by what it does to the spikes.
TEST(LensFlareStarburstSampler, SixBladePatternIsMirrorSymmetricAndRotationSmearsItsSpikes)
{
    Starburst::Settings s;
    s.resolution = 256;
    s.aperture.blades = 6;
    const Starburst::Texture& t = texture(s);
    const Starburst::Layout layout = layoutFor(128, 0.5, t.opening);
    const int bins = 72;
    double contrast[2];
    for (int i = 0; i < 2; ++i) {
        Starburst::Sampler sampler = exactSampler(8);
        sampler.rotation = i == 0 ? 0. : 30.;
        const Rendered r = render(t, whiteTable(), sampler, layout);
        EXPECT_LT(mirroredDifference(r, true, false), 0.25) << "rotation " << sampler.rotation;
        EXPECT_LT(mirroredDifference(r, false, true), 0.25) << "rotation " << sampler.rotation;
        std::vector<double> sector(bins, 0.);
        for (int y = 0; y < r.height; ++y) {
            for (int x = 0; x < r.width; ++x) {
                const double dx = x + 0.5 - layout.lightX;
                const double dy = y + 0.5 - layout.lightY;
                const double d = std::hypot(dx, dy);
                if (d < 8. || d > 40.) {
                    continue;
                }
                double angle = std::atan2(dy, dx);
                if (angle < 0.) {
                    angle += 2. * std::numbers::pi;
                }
                sector[std::min(bins - 1, (int)(angle / (2. * std::numbers::pi) * bins))] += r.green(x, y);
            }
        }
        contrast[i] = *std::max_element(sector.begin(), sector.end()) / *std::min_element(sector.begin(), sector.end());
    }
    // Turning every sample by up to 30 degrees either way spreads each spike over the 60 degrees
    // between spikes.
    EXPECT_GT(contrast[0], 3.);
    EXPECT_LT(contrast[1], 0.5 * contrast[0]);
}

TEST(LensFlareStarburstSampler, BlurSpreadsTheCore)
{
    const Starburst::Texture& t = texture(discSettings(128, 0.75));
    const Starburst::Layout layout = layoutFor(32, 4., t.opening);
    double core[2];
    for (int i = 0; i < 2; ++i) {
        Starburst::Sampler sampler = exactSampler(6);
        sampler.blur = i == 0 ? 0. : 3.;
        const Rendered r = render(t, whiteTable(), sampler, layout);
        core[i] = 0.;
        for (int y = 15; y <= 16; ++y) {
            for (int x = 15; x <= 16; ++x) {
                core[i] += r.green(x, y);
            }
        }
        core[i] /= total(r) / 3.;
    }
    EXPECT_GT(core[0], 0.9);
    EXPECT_LT(core[1], 0.5 * core[0]);
}

TEST(LensFlareStarburstSampler, EnergyScalesLinearlyWithIntensity)
{
    const Starburst::Texture& t = texture(discSettings(128, 0.3));
    const Starburst::Sampler sampler = exactSampler(4);
    const Starburst::Layout layout = layoutFor(32, 0.5, t.opening);
    std::vector<Optics::Rgb> one;
    std::vector<Optics::Rgb> three;
    ASSERT_TRUE(Starburst::spectrumTable("D65", Optics::kXyzD65ToRec709, Optics::SpectralWhite::Physical, { 1., 1., 1. }, 1., &one));
    ASSERT_TRUE(Starburst::spectrumTable("D65", Optics::kXyzD65ToRec709, Optics::SpectralWhite::Physical, { 1., 1., 1. }, 3., &three));
    const double energyOne = total(render(t, one, sampler, layout));
    const double energyThree = total(render(t, three, sampler, layout));
    ASSERT_GT(energyOne, 0.);
    EXPECT_NEAR(energyThree / energyOne, 3., 1e-4);
}

// A window holding a light's whole pattern at texelsPerPixel, the light offset by (offsetX,
// offsetY) from a pixel corner.
Rendered
wholePattern(const Starburst::Texture& t,
             double texelsPerPixel,
             double offsetX,
             double offsetY,
             Starburst::Layout* layout)
{
    const int radius = (int)std::ceil(t.size * 0.5 * Optics::kSpectralMaxNm / Starburst::kReferenceWavelengthNm / texelsPerPixel) + 2;
    *layout = layoutFor(2 * radius, texelsPerPixel, t.opening);
    layout->lightX += offsetX;
    layout->lightY += offsetY;

    return render(t, whiteTable(), exactSampler(6), *layout);
}

// The pixels' sum is the light's whole energy at any footprint and sub-pixel position, less the
// little that the texture's edge cuts off.
TEST(LensFlareStarburstSampler, EnergyIsConservedAtAnyFootprintAndSubPixelPosition)
{
    const Starburst::Texture& t = texture(discSettings(128, 1.));
    const double offsets[][2] = { { 0., 0. }, { 0.25, 0.6 }, { 0.5, 0.5 }, { 0.73, 0.11 } };
    for (const double texelsPerPixel : { 1., 4., 12., 40. }) {
        for (const auto& offset : offsets) {
            Starburst::Layout layout;
            const Rendered r = wholePattern(t, texelsPerPixel, offset[0], offset[1], &layout);
            EXPECT_NEAR(total(r) / 3., 1., 0.01) << texelsPerPixel << " texels a pixel, offset " << offset[0] << ", " << offset[1];
        }
    }
}

std::pair<double, double>
centroid(const Rendered& r)
{
    double sum = 0.;
    double x = 0.;
    double y = 0.;
    for (int py = 0; py < r.height; ++py) {
        for (int px = 0; px < r.width; ++px) {
            const double v = r.green(px, py);
            sum += v;
            x += v * (px + 0.5);
            y += v * (py + 0.5);
        }
    }

    return std::make_pair(x / sum, y / sum);
}

// A light on a pixel's centre, corner or edge splits evenly between the pixels around it, so the
// pixels' centroid is the light's position at any footprint. Elsewhere it is so while the pattern
// spans several pixels; a core inside one pixel puts the centroid on that pixel's centre.
TEST(LensFlareStarburstSampler, CentroidSitsOnTheLight)
{
    const Starburst::Texture& t = texture(discSettings(128, 1.));
    const double symmetric[][2] = { { 0., 0. }, { 0.5, 0.5 }, { 0.5, 0. } };
    for (const double texelsPerPixel : { 1., 4., 12., 40. }) {
        for (const auto& offset : symmetric) {
            Starburst::Layout layout;
            const std::pair<double, double> c = centroid(wholePattern(t, texelsPerPixel, offset[0], offset[1], &layout));
            EXPECT_NEAR(c.first, layout.lightX, 0.01) << texelsPerPixel << " texels a pixel, offset " << offset[0];
            EXPECT_NEAR(c.second, layout.lightY, 0.01) << texelsPerPixel << " texels a pixel, offset " << offset[1];
        }
    }
    const double anywhere[][2] = { { 0.25, 0.6 }, { 0.73, 0.11 } };
    for (const auto& offset : anywhere) {
        Starburst::Layout layout;
        const std::pair<double, double> c = centroid(wholePattern(t, 1., offset[0], offset[1], &layout));
        EXPECT_NEAR(c.first, layout.lightX, 0.02) << "offset " << offset[0];
        EXPECT_NEAR(c.second, layout.lightY, 0.02) << "offset " << offset[1];
    }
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
    const Starburst::Texture& t = texture(discSettings(256, size));
    const double ringTexels = 3.8317 / (2. * std::numbers::pi) * t.size / (size * t.size / 2.);
    const Starburst::Layout layout = layoutFor(112, 0.25, t.opening);
    const Starburst::Sampler sampler = exactSampler(7);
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
    const Starburst::Texture& t = texture(discSettings(128, 0.3));
    const Starburst::Sampler sampler = exactSampler(4);
    Starburst::Layout layout = layoutFor(32, 8., t.opening);
    const Rendered r = render(t, whiteTable(), sampler, layout);
    // At 8 texels a pixel the texture's radius of 64 texels (1.3x with the longest wavelength)
    // spans about 10.5 pixels around the light.
    for (int y = 0; y < r.height; ++y) {
        for (int x = 0; x < r.width; ++x) {
            if (std::hypot(x + 0.5 - 16., y + 0.5 - 16.) > 11.5) {
                EXPECT_EQ(r.green(x, y), 0.f);
            }
        }
    }
}

} // namespace
