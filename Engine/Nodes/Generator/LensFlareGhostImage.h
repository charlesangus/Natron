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

#ifndef Engine_Nodes_Generator_LensFlareGhostImage_h
#define Engine_Nodes_Generator_LensFlareGhostImage_h

/*
 * The LensFlare ghost aperture image: the ghost aperture mask diffracted over a distance by the
 * angular spectrum method. Ported from realflare (https://github.com/beatreichenbach/realflare,
 * GPL-3.0-or-later, v1.0.3 at 9ce30b0): flare/engine/tasks/ghost.py; this port is GPL-3.0-or-later.
 *
 * The image has the layout LensFlareRaster::GhostImage reads: one float channel, rows packed from
 * the bottom one, its [-1, 1] square spanning the opening of the stop. A ray crossing the stop at
 * (x, y) semi-diameters reads the image at (x, y) * stopScale(): the trace keeps a ray whose stop
 * position lies within 1 / fStop of the stop's semi-diameter (LensFlareGhosts::raysInsideGhost), so
 * the image's edge lies where the trace's own cut-off does and stopScale() is fStop.
 *
 * Distances and the window are in metres, like the wavelength; the window is the physical size the
 * mask's square is taken to span, so a larger resolution samples the same diffraction pattern
 * finer.
 */

#include "Global/Macros.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <vector>

#include "Engine/Nodes/Generator/LensFlareRaster.h"
#include "Engine/Optics/Aperture.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareGhostImage {

// The middle of the traced band, the wavelength every ghost is diffracted at.
constexpr double kWavelengthMetres = 560e-9;
constexpr double kWindowMetres = 0.1;

struct Settings {
    Optics::ApertureParams aperture;
    // The aperture's image layer; not owned, must stay valid for the call.
    Optics::ApertureImage image;
    // Identifies the image layer's content in cache keys, so that a cache hit needs no pixels;
    // 0 keys on a hash of image's pixels instead.
    uint64_t imageKey = 0;
    // The mask is resolution x resolution pixels.
    int resolution = 1024;
    // Metres.
    double distance = 2.;
    // The width, as a fraction of the radius, of the circular fade at the image's edge; 0 for none.
    double vignette = 0.1;
};

// The factor stop positions are multiplied by before sampling the image: fStop, so the image's
// [-1, 1] square spans 1 / fStop of the stop's semi-diameter. 1 for a non-positive f-stop.
double stopScale(double fStop);

// Sets settings.stopScale from the system's f-stop.
void applyStopScale(LensFlareRaster::RasterSettings& settings, double fStop);

// The near-field diffraction intensity of a width x height aperture of values 0..1 by the angular
// spectrum method: ifft2(fft2(aperture) * H) squared in magnitude, H = exp(i z sqrt(k^2 - kx^2 -
// ky^2)), 0 where the square root would be imaginary, normalised to its maximum (all zero for an
// all-zero aperture). window is the physical width and height of the aperture. A distance of 0
// gives the aperture's squared values over their maximum. aperture and out may not overlap. Returns
// false once aborted returns true, with out partly written. The spectrum's transfer is applied on up
// to maxThreads threads of the global pool.
bool fresnelIntensity(const float* aperture,
                      int width,
                      int height,
                      double wavelength,
                      double distance,
                      double window,
                      int maxThreads,
                      const std::function<bool()>& aborted,
                      float* out);

// Multiplies the image by a circular fade: 1 up to a radius of (1 - margin) times half the smaller
// side, falling linearly to 0 at that half side, measured from pixel (width / 2, height / 2).
void applyFade(float* image, int width, int height, double margin);

// The ghost image of settings: the aperture mask rasterised at resolution, diffracted and faded.
// resolution x resolution floats. False, with out untouched, when aborted returns true or the
// settings are invalid (a resolution below 1, an image layer the aperture rejects).
bool renderGhostImage(const Settings& settings,
                      int maxThreads,
                      const std::function<bool()>& aborted,
                      std::vector<float>* out);

// A hash of an image's size and pixels, for cache keys; 0 for an empty image.
uint64_t hashImage(const Optics::ApertureImage& image);

// What Cache keys an image on: every setting and the image layer's imageKey, or its hash without one.
std::vector<uint64_t> cacheKey(const Settings& settings);

// Fills the image layer of a ghost image about to be rendered, into storage the loader owns;
// false once the render is aborted.
typedef std::function<bool(Optics::ApertureImage*)> ImageLoader;

// The most recently used ghost images, up to a count, keyed by every setting and the image layer's
// imageKey (or content). Safe to call from several threads. An image being rendered is rendered
// once: other callers asking for it wait, each still answering its own abort, and render it
// themselves when the rendering caller was aborted.
class Cache {
public:
    explicit Cache(std::size_t capacity = 4);

    // The cached image, rendered on a miss; null once aborted returns true or the settings are
    // invalid. Aborted renders are not cached. On a miss, loadImage, when given, replaces
    // settings.image before the render, so the layer is only fetched when it is needed.
    std::shared_ptr<const std::vector<float>> get(const Settings& settings,
                                                  int maxThreads,
                                                  const std::function<bool()>& aborted,
                                                  const ImageLoader& loadImage = ImageLoader());

    std::size_t size() const;
    uint64_t hits() const;
    uint64_t misses() const;
    void clear();

private:
    struct Entry {
        std::vector<uint64_t> key;
        std::shared_ptr<const std::vector<float>> image;
    };

    void finish(const std::vector<uint64_t>& key,
                const std::shared_ptr<const std::vector<float>>& image,
                uint64_t epoch);

    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::size_t _capacity;
    std::list<Entry> _entries;
    std::vector<std::vector<uint64_t>> _rendering;
    uint64_t _hits = 0;
    uint64_t _misses = 0;
    uint64_t _epoch = 0;
};

// The cache the render action uses.
Cache& sharedCache();

} // namespace LensFlareGhostImage

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Generator_LensFlareGhostImage_h
