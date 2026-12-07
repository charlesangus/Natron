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

#include "LensFlareStarburst.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <numbers>

#include "Engine/Fft/Fft.h"
#include "Engine/Nodes/Generator/LensFlareGhostImage.h"
#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareStarburst {

namespace {

    constexpr int kMaxResolution = 8192;

    void
    appendBits(std::vector<uint64_t>& key,
               double value)
    {
        key.push_back(std::bit_cast<uint64_t>(value));
    }

    bool
    isPowerOfTwo(int n)
    {
        return n > 0 && (n & (n - 1)) == 0;
    }

    // The taps and weights, along one axis, of the mean over [u - 0.5, u + 0.5] of a summed-area
    // table's entries 0..n, linear between whole coordinates and constant past either end: the
    // quadratic B-spline of the entries around the nearest whole coordinate.
    struct Taps {
        int index[3];
        double weight[3];
    };

    Taps
    boxTaps(double u,
            int n)
    {
        const double m = std::floor(u + 0.5);
        const double d = u - m;
        const double a = 0.5 - d;
        const double b = 0.5 + d;
        Taps t;
        const int mi = (int)std::clamp(m, -1., (double)n + 1.);
        for (int k = 0; k < 3; ++k) {
            t.index[k] = std::clamp(mi - 1 + k, 0, n);
        }
        t.weight[0] = 0.5 * a * a;
        t.weight[2] = 0.5 * b * b;
        t.weight[1] = 1. - t.weight[0] - t.weight[2];

        return t;
    }

    double
    boxMean(const Texture& texture,
            const Taps& x,
            const Taps& y)
    {
        const std::size_t row = (std::size_t)texture.size + 1;
        const double* p = texture.integral.data();
        double sum = 0.;
        for (int j = 0; j < 3; ++j) {
            const double* r = p + (std::size_t)y.index[j] * row;
            sum += y.weight[j] * (x.weight[0] * r[x.index[0]] + x.weight[1] * r[x.index[1]] + x.weight[2] * r[x.index[2]]);
        }

        return sum;
    }

    // The integral over [x0, x1] x [y0, y1] of the texture interpolated bilinearly between its
    // texel centres, in coordinates where texel i spans [i, i + 1). That interpolation is the
    // texture convolved with a one-texel box, so the integral is the difference of the table's
    // means over a texel around each corner; it is 0 outside the texture plus half a texel.
    double
    footprintIntegral(const Texture& texture,
                      double x0,
                      double y0,
                      double x1,
                      double y1)
    {
        const int n = texture.size;
        const Taps tx0 = boxTaps(x0, n);
        const Taps tx1 = boxTaps(x1, n);
        const Taps ty0 = boxTaps(y0, n);
        const Taps ty1 = boxTaps(y1, n);

        return boxMean(texture, tx1, ty1) - boxMean(texture, tx0, ty1) - boxMean(texture, tx1, ty0) + boxMean(texture, tx0, ty0);
    }

    float
    vignetteFade(float d,
                 float band)
    {
        if (d >= 1.f) {
            return 0.f;
        }
        if (band <= 0.f) {
            return 1.f;
        }
        const float t = std::clamp((1.f - d) / band, 0.f, 1.f);

        return t * t * (3.f - 2.f * t);
    }

    float
    tableColour(const std::vector<Optics::Rgb>& table,
                float nm,
                int channel)
    {
        const float pos = std::clamp(nm - (float)Optics::kSpectralMinNm, 0.f, (float)(kSpectrumEntries - 1));
        const int i0 = std::min((int)pos, kSpectrumEntries - 2);
        const float t = pos - (float)i0;

        return (float)table[i0][channel] * (1.f - t) + (float)table[i0 + 1][channel] * t;
    }

} // namespace

bool
parallaxApplies(const Optics::ApertureParams& a)
{
    const bool scratches = a.scratchesStrength > 0. && (a.scratchesParallaxX != 0. || a.scratchesParallaxY != 0.);
    const bool dust = a.dustStrength > 0. && (a.dustParallaxX != 0. || a.dustParallaxY != 0.);

    return scratches || dust;
}

double
apertureOpening(const Optics::ApertureParams& aperture)
{
    const auto opening = [](double size) {
        return std::clamp(std::isfinite(size) ? size : 0., 1e-8, 1.);
    };

    return std::sqrt(opening(aperture.sizeX) * opening(aperture.sizeY));
}

std::vector<uint64_t>
cacheKey(const Settings& s)
{
    const Optics::ApertureParams& a = s.aperture;
    std::vector<uint64_t> key;
    key.reserve(40);
    const double values[] = {
        a.sizeX, a.sizeY, (double)a.blades, a.roundness, a.rotation, a.softness,
        a.gratingStrength, a.gratingDensity, a.gratingLength, a.gratingWidth, a.gratingSoftness,
        a.scratchesStrength, a.scratchesDensity, a.scratchesLength, a.scratchesWidth,
        a.scratchesRotation, a.scratchesRotationVariation, a.scratchesSoftness,
        a.scratchesParallaxX, a.scratchesParallaxY,
        a.dustStrength, a.dustDensity, a.dustRadius, a.dustSoftness, a.dustParallaxX, a.dustParallaxY,
        a.imageStrength, a.imageSizeX, a.imageSizeY, a.imageBlack, a.imageWhite,
        (double)s.resolution
    };
    for (const double v : values) {
        appendBits(key, v);
    }
    key.push_back(s.imageKey ? s.imageKey : LensFlareGhostImage::hashImage(s.image));
    if (parallaxApplies(a)) {
        appendBits(key, s.lightX);
        appendBits(key, s.lightY);
    }

    return key;
}

bool
renderTexture(const Settings& settings,
              int maxThreads,
              const std::function<bool()>& aborted,
              Texture* out)
{
    const int n = settings.resolution;
    if (!out || n < 2 || n > kMaxResolution || !isPowerOfTwo(n)) {
        return false;
    }
    const auto isAborted = [&]() { return aborted && aborted(); };
    const std::size_t count = (std::size_t)n * n;
    std::vector<float> mask(count);
    Optics::ApertureFrame frame;
    frame.width = n;
    frame.height = n;
    if (parallaxApplies(settings.aperture)) {
        frame.lightX = settings.lightX;
        frame.lightY = settings.lightY;
    }
    if (!Optics::rasteriseAperture(settings.aperture, frame, settings.image, mask.data(), maxThreads, aborted)) {
        return false;
    }
    std::vector<Fft::Complex> spectrum(count);
    const Fft::Plan2D plan(n, n, Fft::Kind::realToComplex);
    if (isAborted() || !plan.forwardReal(mask.data(), spectrum.data(), aborted)) {
        return false;
    }
    mask = std::vector<float>();
    std::vector<float> power(count);
    Fft::powerSpectrum(spectrum.data(), power.data(), n, n);
    spectrum = std::vector<Fft::Complex>();
    Fft::fftshift(power.data(), n, n);
    Texture texture;
    texture.size = n;
    texture.peak = *std::max_element(power.begin(), power.end());
    texture.opening = apertureOpening(settings.aperture);
    const std::size_t row = (std::size_t)n + 1;
    texture.integral.assign(row * row, 0.);
    for (int y = 0; y < n; ++y) {
        if (((y & 63) == 0) && isAborted()) {
            return false;
        }
        const float* src = power.data() + (std::size_t)y * n;
        const double* above = texture.integral.data() + (std::size_t)y * row;
        double* dst = texture.integral.data() + (std::size_t)(y + 1) * row;
        double running = 0.;
        for (int x = 0; x < n; ++x) {
            running += src[x];
            dst[x + 1] = above[x + 1] + running;
        }
    }
    texture.total = texture.integral.back();
    *out = std::move(texture);

    return true;
}

Cache::Cache(std::size_t byteBudget)
    : _byteBudget(byteBudget)
{
}

std::shared_ptr<const Texture>
Cache::get(const Settings& settings,
           int maxThreads,
           const std::function<bool()>& aborted,
           const ImageLoader& loadImage,
           std::size_t keep)
{
    const std::vector<uint64_t> key = cacheKey(settings);
    uint64_t epoch = 0;
    {
        std::unique_lock<std::mutex> lock(_mutex);
        epoch = _epoch;
        for (;;) {
            for (auto it = _entries.begin(); it != _entries.end(); ++it) {
                if (it->key == key) {
                    _entries.splice(_entries.begin(), _entries, it);
                    ++_hits;

                    return _entries.front().texture;
                }
            }
            if (std::find(_rendering.begin(), _rendering.end(), key) == _rendering.end()) {
                _rendering.push_back(key);
                ++_misses;
                break;
            }
            if (aborted && aborted()) {
                return nullptr;
            }
            // A timed wait, so that an abort of this caller is seen while another renders.
            _changed.wait_for(lock, std::chrono::milliseconds(10));
        }
    }

    std::shared_ptr<const Texture> shared;
    try {
        Settings loaded = settings;
        Texture texture;
        if ((!loadImage || loadImage(&loaded.image)) && renderTexture(loaded, maxThreads, aborted, &texture)) {
            shared = std::make_shared<const Texture>(std::move(texture));
        }
    } catch (...) {
        finish(key, nullptr, epoch, keep);
        throw;
    }
    finish(key, shared, epoch, keep);

    return shared;
}

void
Cache::finish(const std::vector<uint64_t>& key,
              const std::shared_ptr<const Texture>& texture,
              uint64_t epoch,
              std::size_t keep)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const auto rendering = std::find(_rendering.begin(), _rendering.end(), key);
        if (rendering != _rendering.end()) {
            _rendering.erase(rendering);
        }
        if (texture && (epoch == _epoch)) {
            _entries.push_front(Entry { key, texture });
            _bytes += texture->bytes();
            const std::size_t minimum = std::max<std::size_t>(keep, 1);
            while ((_bytes > _byteBudget) && (_entries.size() > minimum)) {
                _bytes -= _entries.back().texture->bytes();
                _entries.pop_back();
            }
        }
    }
    _changed.notify_all();
}

void
Cache::setByteBudget(std::size_t bytes)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _byteBudget = bytes;
}

std::size_t
Cache::bytes() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _bytes;
}

std::size_t
Cache::size() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _entries.size();
}

uint64_t
Cache::hits() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _hits;
}

uint64_t
Cache::misses() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _misses;
}

void
Cache::clear()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _entries.clear();
    _bytes = 0;
    ++_epoch;
}

Cache&
sharedCache()
{
    static Cache cache;

    return cache;
}

uint32_t
pcgHash(uint32_t v)
{
    const uint32_t state = v * 747796405u + 2891336453u;
    const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;

    return (word >> 22u) ^ word;
}

float
unitFloat(uint32_t hash)
{
    return (float)(hash >> 8) * (1.f / 16777216.f);
}

bool
spectrumTable(const std::string& illuminant,
              const Optics::Matrix3& xyzToWorking,
              Optics::SpectralWhite white,
              const Optics::Rgb& tint,
              double intensity,
              std::vector<Optics::Rgb>* out,
              std::string* error)
{
    std::vector<double> nm(kSpectrumEntries);
    for (int i = 0; i < kSpectrumEntries; ++i) {
        nm[i] = Optics::kSpectralMinNm + i;
    }
    std::vector<Optics::Rgb> colours;
    if (!Optics::spectralColours(illuminant, nm, xyzToWorking, white, &colours, error)) {
        return false;
    }
    for (Optics::Rgb& c : colours) {
        for (int k = 0; k < 3; ++k) {
            c[k] *= tint[k] * intensity;
        }
    }
    *out = std::move(colours);

    return true;
}

bool
rasteriseStarburst(const Texture& texture,
                   const std::vector<Optics::Rgb>& table,
                   const Sampler& sampler,
                   const Layout& layout,
                   int maxThreads,
                   const std::function<bool()>& aborted,
                   float* rgb)
{
    const int width = layout.window.width();
    const int height = layout.window.height();
    const int n = texture.size;
    if (width <= 0 || height <= 0 || !rgb || n < 2 || texture.integral.size() != ((std::size_t)n + 1) * ((std::size_t)n + 1) || !(texture.total > 0.)
        || (int)table.size() != kSpectrumEntries || !(layout.mmPerPixelX > 0.) || !(layout.mmPerPixelY > 0.)
        || !(sampler.scale > 0.) || !(sampler.fNumber > 0.) || !(texture.opening > 0.)) {
        return !(aborted && aborted());
    }

    const int sampleCount = 1 << std::clamp(sampler.sampleBits, 0, kMaxSampleBits);
    const double half = n * 0.5;
    const float band = (float)(kVignetteBand * std::clamp(sampler.vignetting, 0., 1.));
    const double blurPixels = std::max(sampler.blur, 0.) * layout.renderScale;
    const double maxAngle = std::max(sampler.rotation, 0.) * sampler.rotationWeight * std::numbers::pi / 180.;
    // Millimetres of sensor in one texel of the pattern at the reference wavelength, along both axes.
    const double texelMm = kReferenceWavelengthNm * 1e-6 * sampler.fNumber * sampler.scale * texture.opening;
    const double mmX = layout.mmPerPixelX;
    const double mmY = layout.mmPerPixelY;
    // Texels a pixel spans at the reference wavelength.
    const double pixelTexelsX = mmX / texelMm;
    const double pixelTexelsY = mmY / texelMm;
    // A pixel whose centre is this many millimetres from the light gets no sample on the texture:
    // the longest wavelength draws the largest pattern, and blur moves samples towards the light.
    const double reachMm = half * texelMm * (Optics::kSpectralMaxNm / kReferenceWavelengthNm) + blurPixels * std::max(mmX, mmY);
    const double invTotal = 1. / texture.total;
    const double twoPi = 2. * std::numbers::pi;
    const double lightX = layout.lightX;
    const double lightY = layout.lightY;
    const double bandStart = Optics::kSpectralMinNm;
    const double bandWidth = Optics::kSpectralMaxNm - Optics::kSpectralMinNm;
    const uint32_t strataMask = (uint32_t)sampleCount - 1;
    const double strataWidth = 1. / (double)sampleCount;

    parallelForOnGlobalPool(height, maxThreads, [&](int row) {
        if (aborted && aborted()) {
            return;
        }
        const int py = layout.window.y1 + row;
        const double dy = (double)py + 0.5 - lightY;
        float* dst = rgb + (std::size_t)row * width * 3;
        for (int col = 0; col < width; ++col, dst += 3) {
            const int px = layout.window.x1 + col;
            const double dx = (double)px + 0.5 - lightX;
            if (std::hypot(dx * mmX, dy * mmY) > reachMm) {
                continue;
            }
            // Multiplying by an odd number and adding modulo 2^sampleBits permutes the strata; the
            // random offset alone makes each sample's rotation stratum uniform and independent of
            // its wavelength stratum.
            const uint32_t pixelHash = pcgHash(pcgHash((uint32_t)py ^ 0x9e3779b9u) ^ (uint32_t)px);
            const uint32_t permuteMul = pcgHash(pixelHash) | 1u;
            const uint32_t permuteAdd = pcgHash(permuteMul);
            double sum[3] = { 0., 0., 0. };
            for (int s = 0; s < sampleCount; ++s) {
                uint32_t h = pcgHash((uint32_t)s);
                h = pcgHash(h ^ (uint32_t)py);
                h = pcgHash(h ^ (uint32_t)px);
                const uint32_t h1 = pcgHash(h);
                const uint32_t h2 = pcgHash(h1);
                const uint32_t h3 = pcgHash(h2);
                const uint32_t h4 = pcgHash(h3);
                const double nmStratum = ((double)s + unitFloat(h1)) * strataWidth;
                const uint32_t angleIndex = ((uint32_t)s * permuteMul + permuteAdd) & strataMask;
                const double angleStratum = ((double)angleIndex + unitFloat(h2)) * strataWidth;
                const float nm = (float)(bandStart + bandWidth * nmStratum);
                const double angle = (2. * angleStratum - 1.) * maxAngle;
                double ox = dx;
                double oy = dy;
                if (blurPixels > 0.) {
                    const double radius = blurPixels * std::sqrt((double)unitFloat(h3));
                    const double theta = twoPi * unitFloat(h4);
                    ox += radius * std::cos(theta);
                    oy += radius * std::sin(theta);
                }
                // The pattern turns on the sensor, so the turn is in millimetres, not pixels, which
                // differ along x and y for non-square pixels.
                const double c = std::cos(angle);
                const double sn = std::sin(angle);
                const double mx = ox * mmX;
                const double my = oy * mmY;
                const double stretch = kReferenceWavelengthNm / nm;
                const double tx = (c * mx - sn * my) / texelMm * stretch;
                const double ty = (sn * mx + c * my) / texelMm * stretch;
                const float fade = vignetteFade((float)(std::sqrt(tx * tx + ty * ty) / half), band);
                if (fade <= 0.f) {
                    continue;
                }
                // Texel i spans [i, i + 1) and the zero frequency is texel n / 2's centre.
                const double cx = tx + half + 0.5;
                const double cy = ty + half + 0.5;
                const double hx = 0.5 * pixelTexelsX * stretch;
                const double hy = 0.5 * pixelTexelsY * stretch;
                const double value = footprintIntegral(texture, cx - hx, cy - hy, cx + hx, cy + hy) * invTotal * fade;
                for (int k = 0; k < 3; ++k) {
                    sum[k] += value * tableColour(table, nm, k);
                }
            }
            const double norm = 1. / (double)sampleCount;
            for (int k = 0; k < 3; ++k) {
                dst[k] += (float)(sum[k] * norm);
            }
        }
    });

    return !(aborted && aborted());
}

} // namespace LensFlareStarburst

NATRON_NAMESPACE_EXIT
