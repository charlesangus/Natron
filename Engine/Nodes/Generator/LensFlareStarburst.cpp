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
#include <numeric>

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

    float
    bilinear(const std::vector<float>& level,
             int n,
             float u,
             float v)
    {
        const float fu = std::floor(u);
        const float fv = std::floor(v);
        const float tu = u - fu;
        const float tv = v - fv;
        const int x0 = std::clamp((int)fu, 0, n - 1);
        const int y0 = std::clamp((int)fv, 0, n - 1);
        const int x1 = std::clamp((int)fu + 1, 0, n - 1);
        const int y1 = std::clamp((int)fv + 1, 0, n - 1);
        const float* p = level.data();
        const float a = p[(std::size_t)y0 * n + x0];
        const float b = p[(std::size_t)y0 * n + x1];
        const float c = p[(std::size_t)y1 * n + x0];
        const float d = p[(std::size_t)y1 * n + x1];
        const float top = a + (b - a) * tu;
        const float bottom = c + (d - c) * tu;

        return top + (bottom - top) * tv;
    }

    // The texture at level-0 index coordinates (u, v), texel centres at integers, with a mip level
    // between the two nearest integer ones.
    float
    trilinear(const Texture& texture,
              float u,
              float v,
              float lod)
    {
        const int top = (int)texture.levels.size() - 1;
        const float clamped = std::clamp(lod, 0.f, (float)top);
        const int l0 = std::min((int)clamped, top);
        const int l1 = std::min(l0 + 1, top);
        const float t = clamped - (float)l0;
        const auto fetch = [&](int l) {
            const float s = 1.f / (float)(1 << l);

            return bilinear(texture.levels[l], texture.size >> l, (u + 0.5f) * s - 0.5f, (v + 0.5f) * s - 0.5f);
        };
        const float a = fetch(l0);
        if (t <= 0.f || l1 == l0) {
            return a;
        }

        return a + (fetch(l1) - a) * t;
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
    Texture texture;
    texture.size = n;
    texture.levels.emplace_back(count);
    Fft::powerSpectrum(spectrum.data(), texture.levels[0].data(), n, n);
    spectrum = std::vector<Fft::Complex>();
    Fft::fftshift(texture.levels[0].data(), n, n);
    texture.peak = *std::max_element(texture.levels[0].begin(), texture.levels[0].end());
    texture.total = std::accumulate(texture.levels[0].begin(), texture.levels[0].end(), 0.);
    for (int size = n / 2; size >= 1; size /= 2) {
        if (isAborted()) {
            return false;
        }
        const std::vector<float>& fine = texture.levels.back();
        std::vector<float> coarse((std::size_t)size * size);
        const int fineSize = size * 2;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const float* p = fine.data() + (std::size_t)(2 * y) * fineSize + 2 * x;
                coarse[(std::size_t)y * size + x] = 0.25f * (p[0] + p[1] + p[fineSize] + p[fineSize + 1]);
            }
        }
        texture.levels.push_back(std::move(coarse));
    }
    *out = std::move(texture);

    return true;
}

Cache::Cache(std::size_t capacity)
    : _capacity(std::max<std::size_t>(capacity, 1))
{
}

std::shared_ptr<const Texture>
Cache::get(const Settings& settings,
           int maxThreads,
           const std::function<bool()>& aborted,
           const ImageLoader& loadImage)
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
        finish(key, nullptr, epoch);
        throw;
    }
    finish(key, shared, epoch);

    return shared;
}

void
Cache::finish(const std::vector<uint64_t>& key,
              const std::shared_ptr<const Texture>& texture,
              uint64_t epoch)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const auto rendering = std::find(_rendering.begin(), _rendering.end(), key);
        if (rendering != _rendering.end()) {
            _rendering.erase(rendering);
        }
        if (texture && (epoch == _epoch)) {
            _entries.push_front(Entry { key, texture });
            while (_entries.size() > _capacity) {
                _entries.pop_back();
            }
        }
    }
    _changed.notify_all();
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
    if (width <= 0 || height <= 0 || !rgb || texture.size < 2 || texture.levels.empty() || !(texture.total > 0.)
        || (int)table.size() != kSpectrumEntries || !(layout.mmPerPixelX > 0.) || !(layout.mmPerPixelY > 0.)
        || !(sampler.scale > 0.) || !(sampler.fNumber > 0.)) {
        return !(aborted && aborted());
    }

    const int sampleCount = 1 << std::clamp(sampler.sampleBits, 0, kMaxSampleBits);
    const float half = (float)texture.size * 0.5f;
    const float band = (float)(kVignetteBand * std::clamp(sampler.vignetting, 0., 1.));
    const float blurPixels = (float)(std::max(sampler.blur, 0.) * layout.renderScale);
    const float maxAngle = (float)(std::max(sampler.rotation, 0.) * sampler.rotationWeight * std::numbers::pi / 180.);
    // Millimetres of sensor in one texel of the pattern at the reference wavelength.
    const float texelMm = (float)(kReferenceWavelengthNm * 1e-6 * sampler.fNumber * sampler.scale);
    const float invTexelX = (float)layout.mmPerPixelX / texelMm;
    const float invTexelY = (float)layout.mmPerPixelY / texelMm;
    const float footprint = std::max(invTexelX, invTexelY);
    const float widest = (float)(Optics::kSpectralMaxNm / kReferenceWavelengthNm);
    // The farthest a pixel can be from the light, in texels at the reference wavelength, before
    // every sample misses the texture: the longest wavelength has the largest pattern.
    const float reach = half * widest + blurPixels * std::max(invTexelX, invTexelY);
    // A pixel collects the energy of the invTexelX x invTexelY texels it covers, so the pattern's
    // energy per pixel is the texture's mean over the pixel times that area over the total.
    const float energyScale = (float)((double)invTexelX * invTexelY / texture.total);
    const float twoPi = (float)(2. * std::numbers::pi);
    const float lightX = (float)layout.lightX;
    const float lightY = (float)layout.lightY;
    const float reference = (float)kReferenceWavelengthNm;
    const float bandStart = (float)Optics::kSpectralMinNm;
    const float bandWidth = (float)(Optics::kSpectralMaxNm - Optics::kSpectralMinNm);

    parallelForOnGlobalPool(height, maxThreads, [&](int row) {
        if (aborted && aborted()) {
            return;
        }
        const int py = layout.window.y1 + row;
        const float dy = (float)py + 0.5f - lightY;
        float* dst = rgb + (std::size_t)row * width * 3;
        for (int col = 0; col < width; ++col, dst += 3) {
            const int px = layout.window.x1 + col;
            const float dx = (float)px + 0.5f - lightX;
            if (std::fabs(dx) * invTexelX > reach || std::fabs(dy) * invTexelY > reach) {
                continue;
            }
            float sum[3] = { 0.f, 0.f, 0.f };
            for (int s = 0; s < sampleCount; ++s) {
                uint32_t h = pcgHash((uint32_t)s);
                h = pcgHash(h ^ (uint32_t)py);
                h = pcgHash(h ^ (uint32_t)px);
                const uint32_t h1 = pcgHash(h);
                const uint32_t h2 = pcgHash(h1);
                const uint32_t h3 = pcgHash(h2);
                const uint32_t h4 = pcgHash(h3);
                const float nm = bandStart + bandWidth * unitFloat(h1);
                const float angle = (2.f * unitFloat(h2) - 1.f) * maxAngle;
                float ox = dx;
                float oy = dy;
                if (blurPixels > 0.f) {
                    const float radius = blurPixels * std::sqrt(unitFloat(h3));
                    const float theta = twoPi * unitFloat(h4);
                    ox += radius * std::cos(theta);
                    oy += radius * std::sin(theta);
                }
                const float stretch = reference / nm;
                const float tx0 = ox * invTexelX * stretch;
                const float ty0 = oy * invTexelY * stretch;
                const float c = std::cos(angle);
                const float sn = std::sin(angle);
                const float tx = c * tx0 - sn * ty0;
                const float ty = sn * tx0 + c * ty0;
                const float d = std::sqrt(tx * tx + ty * ty) / half;
                const float fade = vignetteFade(d, band);
                if (fade <= 0.f) {
                    continue;
                }
                const float lod = std::log2(std::max(footprint * stretch, 1.f));
                const float value = trilinear(texture, tx + half, ty + half, lod) * energyScale * fade * stretch * stretch;
                for (int k = 0; k < 3; ++k) {
                    sum[k] += value * tableColour(table, nm, k);
                }
            }
            const float norm = 1.f / (float)sampleCount;
            for (int k = 0; k < 3; ++k) {
                dst[k] += sum[k] * norm;
            }
        }
    });

    return !(aborted && aborted());
}

} // namespace LensFlareStarburst

NATRON_NAMESPACE_EXIT
