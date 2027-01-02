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

#ifndef Engine_Nodes_Filter_BokehKernel_h
#define Engine_Nodes_Filter_BokehKernel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

#include "Engine/Optics/Aperture.h"
#include "Global/EdgeMode.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The bokeh kernels of the defocus filters: a disc, an n-blade aperture or an image, sized
 * to a radius in pixels, and the highlight boost that makes bright out-of-focus pixels bloom into
 * the kernel's shape. Engine-free, so the GPU host side uploads the very weights the CPU uses.
 *
 * A kernel spans [-haloX, haloX] x [-haloY, haloY] pixel offsets, y up. A defocus gathers
 * out(p) = sum over d of weight(d) * in(p - d), so a single bright pixel spreads into the kernel's
 * own shape, not its mirror image.
 **/
enum class BokehShape {
    Disc,
    Blades,
    Image
};

/**
 * @brief A second aperture that clips the kernel, as a lens barrel does off axis: a disc centred at
 * (offsetX, offsetY) of radius radius, in units of the kernel's radii, so that it squeezes with the
 * kernel's aspect. The default, an infinite radius, clips nothing; so does any disc holding the
 * whole shape.
 **/
struct BokehClip {
    double offsetX = 0.;
    double offsetY = 0.;
    double radius = std::numeric_limits<double>::infinity();

    bool operator==(const BokehClip& o) const
    {
        return (offsetX == o.offsetX) && (offsetY == o.offsetY) && (radius == o.radius);
    }

    bool operator!=(const BokehClip& o) const
    {
        return !(*this == o);
    }
};

/**
 * @brief Whether a draws any grating, scratches, dust or iris over the circumscribed circle of a Disc
 * or Blades shape.
 **/
inline bool
bokehApertureHasLayers(const Optics::ApertureParams& a)
{
    return (a.gratingStrength > 0.) || (a.scratchesStrength > 0.) || (a.dustStrength > 0.) || (a.irisSize < 1.) || (a.irisSoftness > 0.);
}

/**
 * @brief The aperture model's grating, scratches, dust and iris, over the circumscribed circle of a
 * Disc or Blades shape: a and b match when both have none or every value of them matches. The model's
 * own size, shape, image and parallax play no part.
 **/
inline bool
bokehApertureExtrasEqual(const Optics::ApertureParams& a,
                         const Optics::ApertureParams& b)
{
    const bool aNone = !bokehApertureHasLayers(a);
    const bool bNone = !bokehApertureHasLayers(b);
    if (aNone || bNone) {
        return aNone == bNone;
    }

    return (a.irisSize == b.irisSize) && (a.irisSoftness == b.irisSoftness) && (a.gratingStrength == b.gratingStrength) && (a.gratingDensity == b.gratingDensity)
        && (a.gratingLength == b.gratingLength) && (a.gratingWidth == b.gratingWidth)
        && (a.gratingSoftness == b.gratingSoftness) && (a.scratchesStrength == b.scratchesStrength)
        && (a.scratchesDensity == b.scratchesDensity) && (a.scratchesLength == b.scratchesLength)
        && (a.scratchesWidth == b.scratchesWidth) && (a.scratchesRotation == b.scratchesRotation)
        && (a.scratchesRotationVariation == b.scratchesRotationVariation)
        && (a.scratchesSoftness == b.scratchesSoftness) && (a.dustStrength == b.dustStrength)
        && (a.dustDensity == b.dustDensity) && (a.dustRadius == b.dustRadius) && (a.dustSoftness == b.dustSoftness);
}

/**
 * @brief An aperture map's transmission, red, green and blue, over the circumscribed circle of a Disc
 * or Blades shape: kSize x kSize floats a channel over [-1, 1] on both axes, +y up, the first row at -1.
 * The map is fitted by its longer side and rotated as the aperture model's image layer does it, and
 * reads 0 past its edge.
 **/
struct BokehApertureMap {
    static constexpr int kSize = 256;

    // Red, green, blue, and their mean, which the channels that are not colour read.
    std::vector<float> planes[4];
    // Whether a channel passes no light anywhere inside the unit circle.
    bool blocked[4] = { false, false, false, false };
    // Whether a channel passes all the light wherever a shape's kernel reads it, so that it changes no kernel.
    bool open[4] = { false, false, false, false };
    // The mean transmission of a channel over the unit circle.
    double mean[4] = { 1., 1., 1., 1. };
    // Of the planes, which is what tells two maps apart: with the fit and rotation, they are all it holds.
    uint64_t hash = 0;

    /**
     * @brief The map of the width x height pixels of image, channels (1 or 3) floats each, rows from
     * the bottom, under p's imageFit and imageRotation. Its first channel is every channel's when it
     * has one. Null for an empty image.
     **/
    static std::shared_ptr<const BokehApertureMap> make(const Optics::ApertureParams& p,
                                                        const float* image,
                                                        int width,
                                                        int height,
                                                        int channels,
                                                        int maxThreads = 1) WARN_UNUSED_RETURN;

    bool blocksAll() const
    {
        return blocked[0] && blocked[1] && blocked[2];
    }
};

/**
 * @brief A filter in front of the lens, read as a transmission at a point of the front element (or of
 * the stop). Off leaves every kernel as it was.
 *
 * A stop point's ray crosses the front element at h, in the element's semi-diameters (the traced
 * lens's own first-surface footprint at that stop point). size is the filter's extent relative to
 * the element's clear diameter, and parallax its distance in front of the element in the element's
 * diameters, so a ray of transverse slope t (the chief ray's, in object space) crosses it
 * 2 parallax t / size away from where it crosses the element: the filter is read at
 * h / size - 2 parallax t / size, in a plane where [-1, 1] spans the filter's image and the Round
 * Filter's disc has radius 1. With atStop the filter sits at the stop, the stop point itself stands
 * in for h, and there is no parallax.
 **/
struct BokehFrontFilter {
    enum class Shape {
        Off,
        // image, read bilinearly: imageWidth x imageHeight transmissions in 0..1, row-major, y up,
        // fitted by its longer side to [-1, 1], its first and last texels' centres at the ends. It
        // is clear outside, so a smaller or narrower image leaves the rest of the lens uncovered.
        Image,
        // A clear disc of radius 1 with a soft ring over its outer softness, dark outside.
        Round,
        // A clear square of half-width 1 with the same soft edge.
        Square,
    };

    Shape shape = Shape::Off;
    double size = 1.;
    bool atStop = false;
    double parallax = 0.;
    // For a procedural kernel, the chief ray's slope at the frame's corner, the half-diagonal of the
    // film back over the focal length: a thin lens's slope is that times the field position.
    double cornerSlope = 0.;
    // The edge's width, as a fraction of the shape's radius.
    double softness = 0.;
    std::shared_ptr<const std::vector<float>> image;
    int imageWidth = 0;
    int imageHeight = 0;
    // BokehRunCache::imageHash() of the image, which with the size is what tells two images apart.
    uint64_t imageHash = 0;

    // What a cache key holds of the filter, all 0 when it is not active: the shape, its numbers and the image's hash.
    std::array<uint64_t, 6> keyBits() const
    {
        std::array<uint64_t, 6> bits = {};
        if (!active()) {
            return bits;
        }
        bits[0] = (uint64_t)shape + 1;
        bits[1] = std::bit_cast<uint64_t>(size);
        bits[2] = atStop ? 1u : 0u;
        bits[3] = std::bit_cast<uint64_t>(parallax);
        bits[4] = std::bit_cast<uint64_t>(softness);
        bits[5] = (shape == Shape::Image) ? (imageHash ^ ((uint64_t)imageWidth << 32) ^ (uint64_t)imageHeight) : 0;

        return bits;
    }

    bool active() const
    {
        return (shape == Shape::Round) || (shape == Shape::Square)
            || ((shape == Shape::Image) && image && (imageWidth > 0) && (imageHeight > 0)
                && (image->size() >= (std::size_t)imageWidth * (std::size_t)imageHeight));
    }

    // The transmission at filter-plane point (x, y), 0..1.
    double at(double x,
              double y) const
    {
        const auto edge = [this](double d) {
            if (!(softness > 0.)) {
                return d <= 1. ? 1. : 0.;
            }
            const double t = std::min(1., std::max(0., (1. - d) / softness));

            return t * t * (3. - 2. * t);
        };
        switch (shape) {
        case Shape::Round:
            return edge(std::hypot(x, y));
        case Shape::Square:
            return edge(std::max(std::abs(x), std::abs(y)));
        case Shape::Image: {
            const int longer = std::max(imageWidth, imageHeight);
            const double u = 0.5 * (x + 1.) * (longer - 1) - 0.5 * (longer - imageWidth);
            const double v = 0.5 * (y + 1.) * (longer - 1) - 0.5 * (longer - imageHeight);
            if (!(u > -1.) || !(v > -1.) || !(u < imageWidth) || !(v < imageHeight)) {
                return 1.;
            }
            const int i = (int)std::floor(u);
            const int j = (int)std::floor(v);
            const double fu = u - i;
            const double fv = v - j;
            const std::vector<float>& m = *image;
            const auto px = [&](int ix, int iy) {
                return (ix < 0 || iy < 0 || ix >= imageWidth || iy >= imageHeight) ? 1. : (double)m[(std::size_t)iy * imageWidth + ix];
            };

            return (1. - fv) * ((1. - fu) * px(i, j) + fu * px(i + 1, j)) + fv * ((1. - fu) * px(i, j + 1) + fu * px(i + 1, j + 1));
        }
        case Shape::Off:
            break;
        }

        return 1.;
    }
};

struct BokehShapeParams {
    BokehShape shape = BokehShape::Disc;
    // Blades only: the aperture's blade count (3 or more), its rotation in degrees counter-clockwise
    // (at 0 a corner points up), and its roundness, 0 for straight blades and 1 for the disc.
    int blades = 6;
    double rotation = 0.;
    double roundness = 0.;
    // Clips Disc, Blades and Image kernels alike; a clip that leaves nothing is ignored.
    BokehClip clip;
    // The textures of Disc and Blades kernels, as fractions of the shape's radius. The inner
    // polygon, the shape scaled by innerSize, has brightness innerBrightness against the rim's 1;
    // innerFeather blends the two outward above 0.5 (to the rim at 1) and inward below it (from
    // the centre at 0). A catadioptric lens has a round hole of catadioptricSize. Spherical
    // aberration in [-1, 1] brightens the centre when negative and the rim when positive.
    // filterShape dissolves from a Gaussian at 0 to the flat shape at 1. The defaults leave the
    // kernel flat.
    double innerSize = 0.8;
    double innerFeather = 1.;
    double innerBrightness = 1.;
    bool catadioptric = false;
    double catadioptricSize = 0.3;
    double sphericalAberration = 0.;
    double filterShape = 1.;
    // The grating, scratches and dust of Disc and Blades kernels, as bokehApertureExtrasEqual()
    // reads them; with none the kernel is exactly the shape's.
    Optics::ApertureParams aperture;
    // An aperture map, whose maskChannel (0 red, 1 green, 2 blue, 3 their mean) transmission multiplies Disc and
    // Blades kernels; null for none. Two maps are the same when their hashes are.
    std::shared_ptr<const BokehApertureMap> mask;
    int maskChannel = 1;
    // A procedural kernel's front filter, read at the stop point and shifted by its parallax against
    // the chief ray's slope (filterSlopeX, filterSlopeY) at the cell. A traced kernel takes it from
    // BokehTracedParams.
    BokehFrontFilter frontFilter;
    double filterSlopeX = 0.;
    double filterSlopeY = 0.;

    /// The map as maskChannel's kernel sees it: null when there is none or it passes all the light.
    const BokehApertureMap* activeMask() const
    {
        const int c = std::min(3, std::max(0, maskChannel));

        return (mask && !mask->open[c]) ? mask.get() : nullptr;
    }

    bool operator==(const BokehShapeParams& o) const
    {
        const BokehApertureMap* a = activeMask();
        const BokehApertureMap* b = o.activeMask();

        return (shape == o.shape) && ((a ? a->hash : 0) == (b ? b->hash : 0)) && (!a || (maskChannel == o.maskChannel)) && (blades == o.blades) && (rotation == o.rotation) && (roundness == o.roundness)
            && (clip == o.clip) && (innerSize == o.innerSize) && (innerFeather == o.innerFeather)
            && (innerBrightness == o.innerBrightness) && (catadioptric == o.catadioptric)
            && (catadioptricSize == o.catadioptricSize) && (sphericalAberration == o.sphericalAberration)
            && (filterShape == o.filterShape) && bokehApertureExtrasEqual(aperture, o.aperture) && (frontFilter.keyBits() == o.frontFilter.keyBits())
            && (!frontFilter.active() || ((filterSlopeX == o.filterSlopeX) && (filterSlopeY == o.filterSlopeY)));
    }

    bool operator!=(const BokehShapeParams& o) const
    {
        return !(*this == o);
    }
};

namespace LensTrace {
struct KernelLookup;
}

/**
 * @brief Where a traced lens's kernel sits and how strongly the lens shapes it.
 **/
struct BokehTracedParams {
    // Lens Character: 0 is an ideal lens, the procedural kernel of the same iris; 1 the traced lens.
    double character = 1.;
    // Feathers the edge of the rims' cut over this fraction of the kernel's radius; 0 cuts it
    // hard.
    double clipSoftness = 0.;
    // The kernel's position from the format's centre, x right and y up, 1 at the corners; only its
    // direction is used, and on axis the kernel's x is the image's.
    double fieldX = 0.;
    double fieldY = 0.;
    // Whether the point lies beyond the focal plane (a positive thin-lens radius), where the stop's
    // image is inverted: the rims then cut the opposite side of the iris.
    bool beyondFocus = true;
    // The thin-lens blur radius at infinity, in pixels on each axis, that a lookup's spot mesh is
    // scaled by; negative for a virtual focus, whose table's meshes are in units of its negative
    // radius. 0 draws the kernel from the lookup's outline even where it has a mesh.
    double radiusAtInfinityX = 0.;
    double radiusAtInfinityY = 0.;
    // The kernel is cut to offsets |dx| <= maxHaloX and |dy| <= maxHaloY before it is normalised,
    // so that a caller's halo holds it whatever the lens.
    int maxHaloX = std::numeric_limits<int>::max();
    int maxHaloY = std::numeric_limits<int>::max();
    // Turns the finished kernel half a turn about its centre, flipping swirl and cat-eye asymmetry.
    bool flipInternals = false;
    // The filter in front of the lens; weights each stop point of the kernel by its transmission.
    BokehFrontFilter frontFilter;
    // The chief ray's transverse slope in object space at the kernel's field position, x right and
    // y up, pointing the way the position does: the filter's parallax shifts the patch against it.
    double chiefSlopeX = 0.;
    double chiefSlopeY = 0.;
    // Rounds the weights by quantised(kTextureLevels) instead of tracedQuantised(): fewer gather
    // runs on a caustic kernel, at the cost of part of its faint tails' shift and spread.
    bool fastRounding = false;
};

// The candidates and bounds BokehKernel::tracedQuantised() chooses by; zdefocus_round.slang holds
// the same numbers.
namespace BokehTracedRounding {
// The centroid and spread tracedQuantised() keeps. The floor keeps a near-symmetric kernel, whose
// centroid barely moves, from demanding unrounded weights for a hundredth of a pixel.
constexpr double kTracedShiftKept = 0.02;
constexpr double kTracedShiftFloorPx = 0.02;
constexpr double kTracedSpreadKept = 0.015;
// The grid's square steps round a round spot's contours into a fourfold pattern, and an elliptical
// or lobed one's into others, that the centroid and spread cannot see: rounding is kept to 1% of
// the m-fold pattern of light all on m spokes at the spot's reach, for each m up to the sixth, so
// that the faint lobes of a pupil's terms keep their angle rather than turning to the grid's axes.
constexpr int kTracedHarmonics = 6;
constexpr double kTracedShapeKept = 0.01;

// Splat noise in a faint spread crosses a fine step on nearly every pixel, so fewer steps can mean
// fewer runs even where the floor must sit lower.
constexpr int kTracedStepsPerOctave[] = { 2, 3, 4 };
constexpr int kTracedOctaves[] = { 4, 6, 8, 10, 12, 16, 20 };
} // namespace BokehTracedRounding

/**
 * @brief The candidate tracedQuantised() rounds a kernel by: steps per octave and the octaves of the
 * floor, both 0 when it leaves the weights unrounded.
 **/
struct BokehTracedChoice {
    int stepsPerOctave = 0;
    int octaves = 0;
};

/**
 * @brief One run of equal, non-zero weights along a kernel row: offsets dx0 .. dx0 + length - 1 at
 * offset dy. A defocus sums each run's pixels once and weighs the sum, so a disc costs about one
 * run per row plus its anti-aliased edge.
 **/
struct BokehRun {
    int dy = 0;
    int dx0 = 0;
    int length = 0;
    float weight = 0.f;
};

class BokehKernel {
public:
    /// The single tap that leaves an image unchanged.
    BokehKernel();

    /// A kernel that passes no light: every weight 0, so that its channel gathers nothing.
    static BokehKernel lightless() WARN_UNUSED_RETURN;

    /**
     * @brief How far a kernel of radius radius, in pixels, reaches: the largest offset whose pixel
     * the shape can cover. 0 below half a pixel.
     **/
    static int extent(double radius) WARN_UNUSED_RETURN;

    /**
     * @brief Whether radii radiusX and radiusY give the single tap: both below half a pixel, or
     * either not a finite positive number.
     **/
    static bool isIdentityRadius(double radiusX, double radiusY) WARN_UNUSED_RETURN;

    /**
     * @brief The disc or n-blade kernel of shape (Image reads as the disc) filling an ellipse of
     * radii radiusX and radiusY, in pixels: each weight is the fraction of its pixel the shape and
     * its clip cover, supersampled along their edges and weighted by the shape's texture, and the
     * weights are normalised to sum to 1. The aperture's grating, scratches and dust, where it has
     * any, then scale each weight by their transmission at its pixel's centre. A clip that leaves
     * nothing gives the unclipped kernel, and a texture or aperture that leaves nothing the flat one.
     **/
    static BokehKernel shaped(const BokehShapeParams& shape,
                              double radiusX,
                              double radiusY) WARN_UNUSED_RETURN;

    /**
     * @brief The levels a textured kernel's weights are rounded to for the defocus gather. A
     * texture gives nearly every pixel its own weight, so that a row would be one run per pixel;
     * rounded, a row is about one run per level its profile crosses, at any radius. Rounding moves
     * each weight by at most half a level, 1/64 of the peak weight; the renormalisation after it
     * scales every weight by the rounding's net change in the sum, a fraction of a level more.
     **/
    static constexpr int kTextureLevels = 32;

    /// Whether shape's texture or aperture extras make the weights of shaped() vary inside the shape.
    static bool isTextured(const BokehShapeParams& shape) WARN_UNUSED_RETURN;

    /// Whether a Disc or Blades shape has any aperture grating, scratches, dust, iris or map.
    static bool hasApertureExtras(const BokehShapeParams& shape) WARN_UNUSED_RETURN;

    /**
     * @brief shaped() as the defocus filters gather it: a textured kernel quantised() to
     * kTextureLevels, any other exactly shaped().
     **/
    static BokehKernel gatherKernel(const BokehShapeParams& shape,
                                    double radiusX,
                                    double radiusY) WARN_UNUSED_RETURN;

    /**
     * @brief This kernel with each weight rounded to the nearest multiple of its peak weight over
     * levels, then normalised to sum to 1 again; equal weights stay equal. A weight below half a
     * level becomes 0.
     **/
    BokehKernel quantised(int levels) const WARN_UNUSED_RETURN;

    /**
     * @brief This kernel with its weights rounded for the gather as fromTraced() rounds them. A
     * traced spot is often a caustic, its peak a hundred times its mean weight, with much of its light
     * in a wide, faint spread that carries the centroid of coma, a pupil phase or a cat-eye cut; levels
     * of the peak drop that spread. Each weight is instead rounded to a few steps per octave below the
     * peak, down to a floor some octaves under it, never coarser than kTextureLevels levels of the
     * peak, and then the sum is normalised to 1 again: the rounding error is relative, so the faint
     * spread keeps its light, and the bright octaves keep the spot's shape. Of a few step counts and
     * floors, the one with the fewest runs that keeps the centroid within 2% of its shift (plus 0.02
     * px), the spread, the mean squared distance from the centroid, within 1.5%, and each angular
     * harmonic m = 2 .. 6 about the centroid within 1% of the spot's m-th radial moment is used, or
     * the weights unrounded when none does. Equal weights stay equal.
     **/
    BokehKernel tracedQuantised() const WARN_UNUSED_RETURN;

    /// For tests: the candidate tracedQuantised() picks.
    BokehTracedChoice tracedChoice() const WARN_UNUSED_RETURN;

    /**
     * @brief The nanoseconds the calling thread has spent in fromTraced() rounding traced kernels'
     * weights, so that a caller timing a build can tell the rounding from the tracing.
     **/
    static std::uint64_t tracedRoundingNs() WARN_UNUSED_RETURN;

    /**
     * @brief The kernel of a traced lens at thin-lens radii radiusX and radiusY, in pixels, as the
     * defocus filters gather it. iris's Disc or Blades shape is the stop: it is mapped through the
     * lens's 2x2 map, cut by its rim outline, shifted by its coma and weighted by its radial profile,
     * then by iris's texture (inner ring, catadioptric hole, filter shape; its spherical aberration
     * and clip are the lens's own here and are ignored) and aperture extras, normalised to sum to 1 and
     * tracedQuantised(). traced.character blends the map, shift, rims and profile towards the ideal
     * lens; at 0 the kernel is exactly gatherKernel() of iris without its spherical aberration or
     * clip. A map that leaves the kernel under half a pixel gives the single tap.
     * Where lens.useMesh and traced's radii at infinity are set, the lens's spot mesh draws the
     * kernel instead of the map, shift and profile: the stop is splatted through it, the iris,
     * rims, texture and extras weighting each stop point, and the character blends each point's
     * position towards the ideal lens's.
     * *clipped, when set, takes the fraction of the kernel's weight that traced's maxHaloX and
     * maxHaloY cut off before it is normalised.
     **/
    static BokehKernel fromTraced(const LensTrace::KernelLookup& lens,
                                  double radiusX,
                                  double radiusY,
                                  const BokehShapeParams& iris,
                                  const BokehTracedParams& traced,
                                  double* clipped = nullptr) WARN_UNUSED_RETURN;

    /**
     * @brief fromTraced() before its weights are rounded: normalised to sum to 1 but not tracedQuantised(),
     * and at character 0 exactly shaped() of iris without its spherical aberration or clip.
     **/
    static BokehKernel fromTracedExact(const LensTrace::KernelLookup& lens,
                                       double radiusX,
                                       double radiusY,
                                       const BokehShapeParams& iris,
                                       const BokehTracedParams& traced,
                                       double* clipped = nullptr) WARN_UNUSED_RETURN;

    /**
     * @brief The mean transmission of filter over the rays of the stop that a lookup at field
     * position (fieldX, fieldY), of chief-ray slope (slopeX, slopeY), passes: the stop's mesh
     * vertices inside the stop and the rims' cut, each read where its ray crosses the front element
     * (the lookup's footprint) or, with the filter at the stop, at the stop point, as fromTraced()
     * reads them. 1 when the filter is Off, or when the lookup holds no footprint and the filter is
     * not at the stop.
     **/
    static double frontFilterMean(const LensTrace::KernelLookup& lens,
                                  const BokehFrontFilter& filter,
                                  double fieldX,
                                  double fieldY,
                                  double slopeX,
                                  double slopeY) WARN_UNUSED_RETURN;

    /**
     * @brief The halo, on an axis of thin-lens radius radius in pixels, that holds fromTraced()'s
     * kernel at Lens Character character when the lookup's map and shift over the stop, and its
     * spot mesh scaled by the radius at infinity, put the light that counts within lensReach pixels
     * of the kernel's centre, the map and shift relative to radius.
     **/
    static int tracedExtent(double radius,
                            double lensReach,
                            double character) WARN_UNUSED_RETURN;

    /**
     * @brief The kernel of an image of width x height values, row 0 at the bottom, its longer side
     * stretched over the diameter and centred, each weight the area average of the values its
     * pixel covers, then normalised to sum to 1. Negative and non-finite values count as 0. An
     * image that sums to 0, or an identity radius, gives the single tap; *empty is then set to
     * whether the image was to blame. clip then scales each weight by the fraction of its pixel
     * the clip covers before the normalisation, unless that leaves nothing.
     **/
    static BokehKernel fromImage(const float* values,
                                 int width,
                                 int height,
                                 double radiusX,
                                 double radiusY,
                                 bool* empty = nullptr,
                                 const BokehClip& clip = BokehClip()) WARN_UNUSED_RETURN;

    int haloX() const
    {
        return _haloX;
    }

    int haloY() const
    {
        return _haloY;
    }

    int width() const
    {
        return 2 * _haloX + 1;
    }

    int height() const
    {
        return 2 * _haloY + 1;
    }

    bool isIdentity() const WARN_UNUSED_RETURN;

    /// The weight at offset (dx, dy); 0 outside the kernel.
    float at(int dx,
             int dy) const WARN_UNUSED_RETURN;

    /// The weights row by row from dy = -haloY, each row from dx = -haloX.
    const std::vector<float>& weights() const
    {
        return _weights;
    }

    /// The non-zero weights as runs, row by row from dy = -haloY, each row from left to right.
    std::vector<BokehRun> runs() const WARN_UNUSED_RETURN;

private:
    BokehKernel(int haloX, int haloY, std::vector<float> weights);

    // Divides by the sum; false, leaving the kernel as it is, when the sum is not positive.
    bool normalise();

    // fromTraced(), or fromTracedExact() when exact.
    static BokehKernel buildTraced(const LensTrace::KernelLookup& lens,
                                   double radiusX,
                                   double radiusY,
                                   const BokehShapeParams& iris,
                                   const BokehTracedParams& traced,
                                   double* clipped,
                                   bool exact) WARN_UNUSED_RETURN;

    // The weights as fromTraced() rounds them: quantised() when fast, else tracedQuantised(),
    // timed into tracedRoundingNs().
    BokehKernel roundedTraced(bool fast) const WARN_UNUSED_RETURN;

    // tracedQuantised(), setting *choice to the candidate it picks.
    BokehKernel tracedQuantised(BokehTracedChoice* choice) const WARN_UNUSED_RETURN;

    int _haloX = 0;
    int _haloY = 0;
    std::vector<float> _weights;
};

/**
 * @brief The defocus gather over a plane of width x height floats, row by row. bokehPrefixRow()
 * fills a row's table, width + 1 sums from 0, a NaN or an infinity counting as 0; bokehGatherRow()
 * then writes dst[0 .. x2 - x1) for columns x1 .. x2 - 1 of row y from tables, the planes' row
 * tables one after another, and runs. A pixel outside the plane reads 0 under EdgeMode::Black
 * and the plane's nearest pixel under EdgeMode::Stretch, a run's part past either end of a row
 * adding that end's pixel once per column. acc holds x2 - x1 doubles of scratch. With moveX,
 * column x1 + i gathers as column x1 + i - moveX[i] would, its kernel moved by moveX[i] pixels.
 **/
void bokehPrefixRow(const float* src,
                    int width,
                    double* table);

void bokehGatherRow(const double* tables,
                    int width,
                    int height,
                    const std::vector<BokehRun>& runs,
                    int y,
                    int x1,
                    int x2,
                    EdgeMode edgeMode,
                    double* acc,
                    float* dst,
                    const int* moveX = nullptr);

/**
 * @brief The highlight boost: values above threshold are pushed away from it by gain, so that the
 * gather spreads them as bright bokeh; unboost() undoes it after the gather. Values at or below
 * threshold are left as they are, and so is every value when gain and gamma are 1 and rolloff is 0.
 *
 * With gamma or rolloff the excess over threshold, normalised to threshold, is raised to gamma and
 * scaled back, then multiplied by gain; the amount added a is never negative. A rolloff R above 0
 * leaves values at or above R unchanged and below it adds a·c/(a + c) instead of a, where
 * c = (R - v)² / (4 (R - threshold)) is a cap that fades to 0 with zero slope at R.
 *
 * unboost() needs the boost strictly increasing. Where a > 0 its slope satisfies a' ≥ gamma - 1 > -1
 * (gain ≥ 1, gamma > 0), and c' ≥ -1/2. The added amount's slope is (c² a' + a² c') / (a + c)², and
 * (a + c)² ≥ a² + c², so the boost's slope is at least min(gamma, 1/2) / 2, which also bounds how much
 * the inverse amplifies the gather's rounding. The boost never exceeds R below it.
 * Mirror this in Kernels/defocus.slang and Kernels/zdefocus.slang.
 **/
struct BokehHighlight {
    float threshold = 1.f;
    float gain = 1.f;
    float gamma = 1.f;
    float rolloff = 0.f;

    bool isActive() const
    {
        return gain != 1.f || gamma != 1.f || rolloff > 0.f;
    }

    bool isShaped() const
    {
        return gamma != 1.f || rolloff > 0.f;
    }

    float boost(float v) const
    {
        if (!(v > threshold)) {
            return v;
        }
        if (!isShaped()) {
            return threshold + (v - threshold) * gain;
        }
        if (rolloff > 0.f && v >= rolloff) {
            return v;
        }
        const float excess = v - threshold;
        const float norm = (threshold > 0.f) ? threshold : 1.f;
        const float shaped = (gamma != 1.f) ? norm * std::pow(excess / norm, gamma) : excess;
        float added = shaped * gain - excess;
        added = (added > 0.f) ? added : 0.f;
        if (rolloff > 0.f && added > 0.f) {
            const float room = rolloff - v;
            const float cap = room * (0.25f * (room / (rolloff - threshold)));
            // The harmonic combination a·c/(a+c), divided by the larger term so neither overflows.
            added = (added <= cap) ? added / (1.f + added / cap) : cap / (1.f + cap / added);
        }

        return v + added;
    }

    float unboost(float v) const
    {
        if (!isShaped()) {
            return (v > threshold) ? threshold + (v - threshold) / gain : v;
        }
        if (!(v > threshold) || (rolloff > 0.f && v >= rolloff)) {
            return v;
        }
        if (!(rolloff > 0.f)) {
            // Without rolloff the boost is max(v, threshold + gain·shaped), so the source is the
            // smaller of v and the inverse of the second branch.
            const float norm = (threshold > 0.f) ? threshold : 1.f;
            const float src = threshold + norm * std::pow((v - threshold) / (gain * norm), 1.f / gamma);

            return std::min(v, src);
        }
        // The boost only adds and stays below rolloff, so the source lies between threshold and v.
        float lo = threshold;
        float hi = v;
        for (int i = 0; i < 32; ++i) {
            const float mid = 0.5f * (lo + hi);
            if (boost(mid) < v) {
                lo = mid;
            } else {
                hi = mid;
            }
        }

        return 0.5f * (lo + hi);
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_BokehKernel_h
