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

#include "LensFlareGhostImage.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <numbers>

#include "Engine/Fft/Fft.h"
#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareGhostImage {

namespace {

    // The frequency of index i of an n-sample axis spanning window, in cycles per unit length, as
    // numpy.fft.fftfreq.
    double
    signedFrequency(int i,
                    int n,
                    double window)
    {
        const int m = i < (n + 1) / 2 ? i : i - n;

        return (double)m / window;
    }

    void
    appendBits(std::vector<uint64_t>& key,
               double value)
    {
        key.push_back(std::bit_cast<uint64_t>(value));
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
            (double)s.resolution, s.distance, s.vignette
        };
        for (const double v : values) {
            appendBits(key, v);
        }
        key.push_back(s.imageKey ? s.imageKey : hashImage(s.image));

        return key;
    }

} // namespace

double
stopScale(double fStop)
{
    return fStop > 0. ? fStop : 1.;
}

void
applyStopScale(LensFlareRaster::RasterSettings& settings,
               double fStop)
{
    settings.stopScale = stopScale(fStop);
}

bool
fresnelIntensity(const float* aperture,
                 int width,
                 int height,
                 double wavelength,
                 double distance,
                 double window,
                 int maxThreads,
                 const std::function<bool()>& aborted,
                 float* out)
{
    if (!aperture || !out || width < 1 || height < 1 || !(wavelength > 0.) || !(window > 0.)) {
        return false;
    }
    const auto isAborted = [&]() { return aborted && aborted(); };
    const std::size_t count = (std::size_t)width * height;
    std::vector<Fft::Complex> spectrum(count);
    const Fft::Plan2D plan(width, height, Fft::Kind::realToComplex);
    if (isAborted() || !plan.forwardReal(aperture, spectrum.data(), aborted)) {
        return false;
    }

    const double k = 2. * std::numbers::pi / wavelength;
    const double kSquared = k * k;
    const double twoPi = 2. * std::numbers::pi;
    parallelForOnGlobalPool(height, maxThreads, [&](int y) {
        if (isAborted()) {
            return;
        }
        const double ky = twoPi * signedFrequency(y, height, window);
        Fft::Complex* row = spectrum.data() + (std::size_t)y * width;
        for (int x = 0; x < width; ++x) {
            const double kx = twoPi * signedFrequency(x, width, window);
            const double radial = kx * kx + ky * ky;
            if (radial > kSquared) {
                row[x] = Fft::Complex(0.f, 0.f);
                continue;
            }
            // The phase relative to the one of the axis's own wave: the constant z k drops out of the
            // intensity, and subtracting it keeps the difference exact in double.
            const double root = std::sqrt(kSquared - radial);
            const double phase = -distance * radial / (root + k);
            row[x] *= Fft::Complex((float)std::cos(phase), (float)std::sin(phase));
        }
    });
    if (isAborted() || !plan.inverse(spectrum.data(), spectrum.data(), aborted)) {
        return false;
    }

    float maximum = 0.f;
    for (std::size_t i = 0; i < count; ++i) {
        out[i] = std::norm(spectrum[i]);
        maximum = std::max(maximum, out[i]);
    }
    if (maximum > 0.f) {
        for (std::size_t i = 0; i < count; ++i) {
            out[i] /= maximum;
        }
    }

    return true;
}

void
applyFade(float* image,
          int width,
          int height,
          double margin)
{
    if (!image || width < 1 || height < 1 || !(margin > 0.)) {
        return;
    }
    const double centreX = width / 2.;
    const double centreY = height / 2.;
    const double radius = std::min(width, height) / 2.;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const double dist = std::hypot(x - centreX, y - centreY) / radius;
            const double fade = std::clamp(1. - (dist - (1. - margin)) / margin, 0., 1.);
            image[(std::size_t)y * width + x] *= (float)fade;
        }
    }
}

bool
renderGhostImage(const Settings& settings,
                 int maxThreads,
                 const std::function<bool()>& aborted,
                 std::vector<float>* out)
{
    const int n = settings.resolution;
    if (n < 1 || !out) {
        return false;
    }
    const std::size_t count = (std::size_t)n * n;
    std::vector<float> mask(count);
    Optics::ApertureFrame frame;
    frame.width = n;
    frame.height = n;
    if (!Optics::rasteriseAperture(settings.aperture, frame, settings.image, mask.data(), maxThreads, aborted)) {
        return false;
    }
    std::vector<float> image(count);
    if (!fresnelIntensity(mask.data(), n, n, kWavelengthMetres, settings.distance, kWindowMetres, maxThreads, aborted, image.data())) {
        return false;
    }
    applyFade(image.data(), n, n, settings.vignette);
    *out = std::move(image);

    return true;
}

uint64_t
hashImage(const Optics::ApertureImage& image)
{
    if (image.empty()) {
        return 0;
    }
    uint64_t h = 14695981039346656037ull;
    const auto mix = [&](uint64_t v) {
        h = (h ^ v) * 1099511628211ull;
    };
    mix((uint64_t)image.width);
    mix((uint64_t)image.height);
    const std::size_t count = (std::size_t)image.width * image.height;
    for (std::size_t i = 0; i < count; ++i) {
        mix(std::bit_cast<uint32_t>(image.pixels[i]));
    }

    return h | 1;
}

Cache::Cache(std::size_t capacity)
    : _capacity(std::max<std::size_t>(capacity, 1))
{
}

std::shared_ptr<const std::vector<float>>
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

                    return _entries.front().image;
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

    std::shared_ptr<const std::vector<float>> shared;
    try {
        Settings loaded = settings;
        std::vector<float> image;
        if ((!loadImage || loadImage(&loaded.image)) && renderGhostImage(loaded, maxThreads, aborted, &image)) {
            shared = std::make_shared<const std::vector<float>>(std::move(image));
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
              const std::shared_ptr<const std::vector<float>>& image,
              uint64_t epoch)
{
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const auto rendering = std::find(_rendering.begin(), _rendering.end(), key);
        if (rendering != _rendering.end()) {
            _rendering.erase(rendering);
        }
        if (image && (epoch == _epoch)) {
            _entries.push_front(Entry { key, image });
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

} // namespace LensFlareGhostImage

NATRON_NAMESPACE_EXIT
