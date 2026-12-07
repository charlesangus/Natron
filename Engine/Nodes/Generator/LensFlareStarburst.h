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

#ifndef Engine_Nodes_Generator_LensFlareStarburst_h
#define Engine_Nodes_Generator_LensFlareStarburst_h

/*
 * The LensFlare starburst: the Fraunhofer far field of the starburst aperture, sampled per pixel
 * with spectral Monte Carlo jitter. Ported from realflare (https://github.com/beatreichenbach/realflare,
 * GPL-3.0-or-later, v1.0.3 at 9ce30b0): flare/engine/tasks/starburst.py and
 * flare/engine/tasks/shaders/starburst.frag; this port is GPL-3.0-or-later. The method follows
 * Ritschel et al. 2009, Kakimoto et al. 2005 and Hullin et al. 2011.
 *
 * The far field is the aperture mask's power spectrum, fftshift(fft2(mask)) with |F|^2 / N^2, kept
 * as a summed-area table. The opening spans sizeX x sizeY of the mask's [-1, 1] square, and the
 * f-number is the focal length over one diameter of it, the area-equivalent sqrt(sizeX * sizeY) of the
 * mask's width. Bin k of the spectrum then lies at k * wavelength * fNumber * sqrt(sizeX * sizeY) on
 * the sensor along both axes: the sensor's bin spacing is wavelength * focal length over the mask's
 * width, the same along x and y, and an oval opening's anisotropy is already in the spectrum. For a
 * round opening the f-number alone, not the opening's size in the mask, sets the pattern's size. A
 * pattern at wavelength w is the reference wavelength's stretched by w / kReferenceWavelengthNm, its
 * brightness divided by the same factor squared.
 */

#include "Global/Macros.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/Nodes/Generator/LensFlareRaster.h"
#include "Engine/Optics/Aperture.h"
#include "Engine/Optics/Spectral.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareStarburst {
// The middle of the sampled band, where the far field's texel pitch is defined.
constexpr double kReferenceWavelengthNm = 560.;
// The f-number the pattern's size follows when it does not follow the lens's.
constexpr double kDefaultFNumber = 2.8;
constexpr int kMaxSampleBits = 12;
// The width, as a fraction of the texture's radius, of the fade at its edge at a vignetting of 1.
constexpr double kVignetteBand = 0.25;
// The sampled wavelengths' colour table has one entry per whole nanometre of the band.
constexpr int kSpectrumEntries = (int)(Optics::kSpectralMaxNm - Optics::kSpectralMinNm) + 1;

struct Settings {
    Optics::ApertureParams aperture;
    // The aperture's image layer; not owned, must stay valid for the call.
    Optics::ApertureImage image;
    // Identifies the image layer's content in cache keys, so that a cache hit needs no pixels;
    // 0 keys on a hash of image's pixels instead.
    uint64_t imageKey = 0;
    // The mask and the far field are resolution x resolution texels; a power of two.
    int resolution = 1024;
    // The light's position in [-1, 1] over the format, which shifts the aperture's scratches and
    // dust by their parallax. Ignored, and left out of cache keys, when no parallax applies.
    double lightX = 0.;
    double lightY = 0.;
};

// Whether the light's position changes the aperture: a scratches or dust layer that shows and has
// parallax.
bool parallaxApplies(const Optics::ApertureParams& aperture);

// The opening's area-equivalent diameter as a fraction of the mask's width: the geometric mean of the aperture's
// sizes, each clamped to (0, 1].
double apertureOpening(const Optics::ApertureParams& aperture);

// The far field, size x size texels with the zero frequency's centred on texel (size / 2, size / 2),
// held as its summed-area table so that the sampler integrates it exactly over any footprint.
struct Texture {
    int size = 0;
    // (size + 1) x (size + 1): entry (x, y) sums texels [0, x) x [0, y). Doubles, because the faint
    // outer pattern is a difference of sums close to the total.
    std::vector<double> integral;
    // The largest texel, the zero frequency's for any aperture that only transmits.
    float peak = 0.f;
    // The sum of all texels: the energy the pattern spreads over the sensor, which the sampler
    // divides by so that one light's starburst carries the light's whole intensity.
    double total = 0.;
    // The opening's area-equivalent diameter as a fraction of the mask's width: the geometric mean of
    // the aperture's sizes, each at most 1.
    double opening = 1.;

    double texel(int x,
                 int y) const
    {
        const std::size_t row = (std::size_t)size + 1;
        const std::size_t i = (std::size_t)y * row + x;

        return integral[i + row + 1] - integral[i + row] - integral[i + 1] + integral[i];
    }

    std::size_t bytes() const
    {
        return sizeof(Texture) + integral.capacity() * sizeof(double);
    }
};

// Fills out from settings. False, with out untouched, when aborted returns true or the settings are
// invalid (a resolution that is not a power of two between 2 and 8192, an image layer the aperture
// rejects).
bool renderTexture(const Settings& settings,
                   int maxThreads,
                   const std::function<bool()>& aborted,
                   Texture* out);

// A hash of settings' key fields, as the cache keys them.
std::vector<uint64_t> cacheKey(const Settings& settings);

// Fills the image layer of a texture about to be rendered, into storage the loader owns; false once
// the render is aborted.
typedef std::function<bool(Optics::ApertureImage*)> ImageLoader;

// The most recently used textures within a byte budget, keyed by every setting that shapes them.
// Safe to call from several threads; a texture being rendered is rendered once.
class Cache {
public:
    explicit Cache(std::size_t byteBudget = std::numeric_limits<std::size_t>::max());

    // The cached texture, rendered on a miss; null once aborted returns true or the settings are
    // invalid. loadImage, when given, replaces settings.image before a render. Eviction keeps at
    // least the keep most recently used textures whatever the budget, so a render drawing keep
    // lights never evicts one of its own.
    std::shared_ptr<const Texture> get(const Settings& settings,
                                       int maxThreads,
                                       const std::function<bool()>& aborted,
                                       const ImageLoader& loadImage = ImageLoader(),
                                       std::size_t keep = 1);

    void setByteBudget(std::size_t bytes);
    std::size_t bytes() const;
    std::size_t size() const;
    uint64_t hits() const;
    uint64_t misses() const;
    void clear();

private:
    struct Entry {
        std::vector<uint64_t> key;
        std::shared_ptr<const Texture> texture;
    };

    void finish(const std::vector<uint64_t>& key,
                const std::shared_ptr<const Texture>& texture,
                uint64_t epoch,
                std::size_t keep);

    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::size_t _byteBudget;
    std::size_t _bytes = 0;
    std::list<Entry> _entries;
    std::vector<std::vector<uint64_t>> _rendering;
    uint64_t _hits = 0;
    uint64_t _misses = 0;
    uint64_t _epoch = 0;
};

// The cache the render action uses.
Cache& sharedCache();

// The PCG hash the sampler draws its random numbers with.
uint32_t pcgHash(uint32_t v);

// A hash value as a float in [0, 1) of 24 bits.
float unitFloat(uint32_t hash);

struct Sampler {
    // 2^sampleBits samples per pixel.
    int sampleBits = 7;
    // Multiplies the pattern's size.
    double scale = 1.;
    // The radius in pixels at render scale 1 of the disc each sample's position is jittered in.
    double blur = 0.;
    // Degrees: each sample is turned by a random angle in +-rotation * rotationWeight.
    double rotation = 0.;
    double rotationWeight = 1.;
    // 0 cuts the pattern off at the texture's edge; 1 fades it over kVignetteBand of the radius.
    double vignetting = 1.;
    double fNumber = kDefaultFNumber;
};

struct Layout {
    // The pixels drawn; row y1 is the buffer's first.
    LensFlareRaster::PixelWindow window;
    // The light's position in the window's pixel space, pixel centres at half-integers.
    double lightX = 0.;
    double lightY = 0.;
    // The sensor's mm one pixel spans.
    double mmPerPixelX = 0.;
    double mmPerPixelY = 0.;
    double renderScale = 1.;
};

// The colour a sample at a whole nanometre of the band contributes, kSpectrumEntries of them from
// kSpectralMinNm: Optics::spectralColours() of the whole nanometres under illuminant, times tint
// and intensity. A uniformly random wavelength's mean colour is then the illuminant's mean colour
// per nanometre times tint and intensity, the level the ghosts are drawn at. False, with out
// untouched, when spectralColours fails.
bool spectrumTable(const std::string& illuminant,
                   const Optics::Matrix3& xyzToWorking,
                   Optics::SpectralWhite white,
                   const Optics::Rgb& tint,
                   double intensity,
                   std::vector<Optics::Rgb>* out,
                   std::string* error = nullptr);

// Adds the starburst of one light to rgb, window.width() x window.height() interleaved RGB floats,
// row y1 first. Every pixel averages 2^sampleBits samples, each drawn from the PCG hash of the
// pixel and the sample's index: a wavelength, a position jittered in a disc by blur, and a
// rotation. The wavelengths are stratified, sample s jittered within the s-th of 2^sampleBits equal
// parts of the band, and so are the rotations, over the parts in a per-pixel permutation of the
// samples; each is still uniform over its range and independent of the others. A sample adds the integral of the texture, bilinearly interpolated
// between texel centres, over the pixel's footprint in texture space at that wavelength, over
// total, x vignette x the wavelength's colour from table. The footprints of a whole window tile
// the texture, so the light's energy is conserved at any footprint and sub-pixel position. Rows run
// on up to maxThreads threads of the global pool; once aborted returns true the function returns
// false with rgb partly drawn. table must have kSpectrumEntries entries.
bool rasteriseStarburst(const Texture& texture,
                        const std::vector<Optics::Rgb>& table,
                        const Sampler& sampler,
                        const Layout& layout,
                        int maxThreads,
                        const std::function<bool()>& aborted,
                        float* rgb);

} // namespace LensFlareStarburst

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Generator_LensFlareStarburst_h
