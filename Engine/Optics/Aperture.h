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

// The aperture model is ported from realflare (https://github.com/beatreichenbach/realflare,
// GPL-3.0-or-later, v1.0.3 at 9ce30b0): flare/engine/tasks/shaders/aperture.frag and
// flare/engine/tasks/aperture.py.

#ifndef Engine_Optics_Aperture_h
#define Engine_Optics_Aperture_h

// Kept free of Engine, Qt and Python headers so the NatronGpu library can include it.

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

NATRON_NAMESPACE_ENTER

namespace Optics {

/**
 * @brief A procedural diaphragm: a polygon of blades, multiplied by grating, scratches, dust and an
 * image layer. Values are in knob units: rotations in degrees, and widths, radii and softnesses as
 * the knobs show them (the rasteriser scales widths and radii by 0.1 and divides softnesses by 10).
 * Sizes are fractions of the mask's half extent.
 **/
struct ApertureParams {
    double sizeX = 0.75;
    double sizeY = 0.75;
    int blades = 6;
    double roundness = 0.;
    double rotation = 0.;
    double softness = 0.;

    double gratingStrength = 0.;
    double gratingDensity = 0.5;
    double gratingLength = 0.5;
    double gratingWidth = 0.25;
    double gratingSoftness = 0.;

    double scratchesStrength = 0.;
    double scratchesDensity = 0.5;
    double scratchesLength = 0.5;
    double scratchesWidth = 0.25;
    double scratchesRotation = 0.;
    double scratchesRotationVariation = 0.;
    double scratchesSoftness = 0.;
    double scratchesParallaxX = 1.;
    double scratchesParallaxY = 1.;

    double dustStrength = 0.;
    double dustDensity = 0.5;
    double dustRadius = 0.5;
    double dustSoftness = 0.;
    double dustParallaxX = 1.;
    double dustParallaxY = 1.;

    double imageStrength = 0.;
    double imageSizeX = 0.75;
    double imageSizeY = 0.75;
    double imageBlack = 0.;
    double imageWhite = 1.;
    // Multiplies the image's size: with a size of 1, a fit of 1 makes the image's square just contain
    // the mask's unit circle.
    double imageFit = 1.;
    // The image's rotation about the mask's centre, counter-clockwise in degrees.
    double imageRotation = 0.;
    // Fits the image by its longer side, centred and undistorted, to imageSizeX scaled by imageFit;
    // imageSizeY is then unused. Off, the image fills imageSizeX x imageSizeY, stretched.
    bool imageFitLongerSide = false;

    // A disc of this radius, as a fraction of the mask's half extent, multiplied into the mask with a
    // one-pixel smoothstep edge. 1 and above draw no disc: the glass's rim is the edge.
    double irisSize = 1.;
    // Fades transmission to 0 inward from the iris's radius over this fraction of it, with a smoothstep.
    double irisSoftness = 0.;
};

/**
 * @brief The image layer's source: width x height pixels of channels floats (1, or 3 for red, green
 * and blue interleaved), rows packed from the bottom one. Sampled bilinearly, reading 0 outside.
 **/
struct ApertureImage {
    const float* pixels = nullptr;
    int width = 0;
    int height = 0;
    int channels = 1;

    bool empty() const { return !pixels || width <= 0 || height <= 0 || (channels != 1 && channels != 3); }
};

/**
 * @brief What a mask is rasterised over: width x height pixels spanning [-1, 1] on both axes, the
 * first row at -1. The light position, scaled per axis by the scratches' and dust's parallax, shifts
 * where they sit; a shift of 1 moves them by the mask's full extent, since their placement wraps.
 **/
struct ApertureFrame {
    int width = 0;
    int height = 0;
    double lightX = 0.;
    double lightY = 0.;
};

/**
 * @brief Words of the tables buildApertureTables() makes, which the CPU rasteriser and the GPU kernel
 * (Engine/Gpu/Kernels/aperture.slang) both read: a header of these indices, floats stored as their
 * bits, then the per-blade, per-bar, per-scratch and per-particle entries at the header's offsets.
 * Everything the two sides could round differently (trigonometry, divisions, hashes) is computed
 * here once, so they evaluate the same arithmetic.
 **/
enum ApertureWord : uint32_t {
    kApertureWidth = 0,
    kApertureHeight,
    kApertureNdcScaleX,
    kApertureNdcScaleY,
    kApertureInvSizeX,
    kApertureInvSizeY,
    kApertureBlades,
    kApertureRoundness,
    kApertureShapeCos,
    kApertureShapeSin,
    kApertureShapeEdge,
    kApertureShapeInvSpan,

    kApertureGratingStrength,
    kApertureGratingCount,
    kApertureGratingHalfW,
    kApertureGratingHalfL,
    kApertureGratingEdge,
    kApertureGratingInvSpan,
    // The *Bound words are squared distances: an entry whose centre is farther than its layer's bound
    // from a pixel's centre covers none of the pixel, so skipping it leaves the sum exactly as it was.
    kApertureGratingBound,

    kApertureScratchesStrength,
    kApertureScratchesCount,
    kApertureScratchesHalfW,
    kApertureScratchesHalfL,
    kApertureScratchesEdge,
    kApertureScratchesInvSpan,
    kApertureScratchesBound,
    kApertureScratchesCos,
    kApertureScratchesSin,

    kApertureDustStrength,
    kApertureDustCount,
    kApertureDustRadius,
    kApertureDustRadiusSquared,
    kApertureDustEdge,
    kApertureDustInvSpan,
    kApertureDustBound,

    kApertureImageStrength,
    kApertureImageWidth,
    kApertureImageHeight,
    kApertureImageScaleX,
    kApertureImageScaleY,
    kApertureImageBiasX,
    kApertureImageBiasY,
    kApertureImageBlack,
    kApertureImageWhite,
    kApertureImageChannels,
    kApertureImageRotationCos,
    kApertureImageRotationSin,

    // The iris is on when kApertureIrisOuter is 1 (a radius below 1) or kApertureIrisSoftInverse is
    // above 0; 1 / (softness * radius), and the disc's edge as the other layers keep one.
    kApertureIrisOuter,
    kApertureIrisRadius,
    kApertureIrisEdge,
    kApertureIrisInvSpan,
    kApertureIrisSoftInverse,

    kApertureBladeOffset,
    kApertureGratingOffset,
    kApertureScratchesOffset,
    kApertureDustOffset,

    kApertureHeaderWords
};

// Each blade: its axis (x, y).
inline constexpr uint32_t kApertureBladeWords = 2;
// Each grating bar: cos, sin of its angle, then the bar's centre in the shape's scaled space (x, y).
inline constexpr uint32_t kApertureGratingWords = 4;
// Each scratch: its centre (x, y), cos, sin of its own angle, then its centre in the scratches'
// rotated space (x, y).
inline constexpr uint32_t kApertureScratchWords = 6;
// Each dust particle: its centre (x, y).
inline constexpr uint32_t kApertureDustWords = 2;

inline constexpr int kApertureSamples = 8;
inline constexpr uint32_t kApertureMaxBlades = 360;
inline constexpr uint32_t kApertureMaxGratingBars = 360;
inline constexpr uint32_t kApertureMaxScratches = 1000;
inline constexpr uint32_t kApertureMaxDust = 1000;

/**
 * @brief Whether size words of tables hold a whole header and every section its offsets and counts
 * describe, with no count above its maximum; neither rasteriser reads tables that fail this.
 **/
inline bool
apertureTablesValid(const uint32_t* tables,
                    std::size_t size)
{
    if (!tables || size < kApertureHeaderWords) {
        return false;
    }
    const auto fits = [&](uint32_t offsetWord, uint32_t count, uint32_t words) {
        return (uint64_t)tables[offsetWord] + (uint64_t)count * words <= size && tables[offsetWord] >= kApertureHeaderWords;
    };
    const uint32_t blades = tables[kApertureBlades];
    const uint32_t gratingCount = tables[kApertureGratingCount];
    const uint32_t scratchesCount = tables[kApertureScratchesCount];
    const uint32_t dustCount = tables[kApertureDustCount];
    if (blades < 2 || blades > kApertureMaxBlades || gratingCount > kApertureMaxGratingBars) {
        return false;
    }
    if (scratchesCount > kApertureMaxScratches || dustCount > kApertureMaxDust) {
        return false;
    }

    return fits(kApertureBladeOffset, blades, kApertureBladeWords) && fits(kApertureGratingOffset, gratingCount, kApertureGratingWords) && fits(kApertureScratchesOffset, scratchesCount, kApertureScratchWords) && fits(kApertureDustOffset, dustCount, kApertureDustWords);
}

/**
 * @brief The tables of params over frame, the image layer reading an image of imageWidth x
 * imageHeight with imageChannels (1 or 3) channels; no image (a size of 0) turns the image layer off.
 * Empty when the frame is.
 **/
std::vector<uint32_t> buildApertureTables(const ApertureParams& params,
                                          const ApertureFrame& frame,
                                          int imageWidth,
                                          int imageHeight,
                                          int imageChannels = 1);

/**
 * @brief Rasterises rows [y1, y2) of the mask the tables describe, 8 x 8 supersampled, into out,
 * whose rows are outStride floats apart, the first row written being y1's. Empty tables, an empty
 * frame's, write nothing. Returns false, writing nothing, when the tables are invalid
 * (apertureTablesValid()) or have an image layer that image is not the size and channel count of,
 * or a three-channel one, which only rasteriseApertureRowsRgb() reads.
 **/
bool rasteriseApertureRows(const std::vector<uint32_t>& tables,
                           const ApertureImage& image,
                           int y1,
                           int y2,
                           float* out,
                           std::size_t outStride);

/**
 * @brief rasteriseApertureRows() into three masks: out holds red, green and blue interleaved, three
 * floats a pixel and outStride floats a row. Each layer multiplies every channel, and a three-channel
 * image layer multiplies each by its own channel. Tables with a single-channel image layer, or none,
 * give three equal channels.
 **/
bool rasteriseApertureRowsRgb(const std::vector<uint32_t>& tables,
                              const ApertureImage& image,
                              int y1,
                              int y2,
                              float* out,
                              std::size_t outStride);

/**
 * @brief The whole mask of params over frame into out (frame.width x frame.height floats, rows packed
 * from the bottom), on up to maxThreads threads of the global pool. Rows stop starting once aborted
 * returns true, and the function then returns false with the mask incomplete. aborted is called
 * from several pool threads at once, so it must be thread-safe.
 **/
bool rasteriseAperture(const ApertureParams& params,
                       const ApertureFrame& frame,
                       const ApertureImage& image,
                       float* out,
                       int maxThreads,
                       const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief rasteriseAperture() into three interleaved masks (frame.width x frame.height x 3 floats),
 * as rasteriseApertureRowsRgb() makes them. image may have one channel or three.
 **/
bool rasteriseApertureRgb(const ApertureParams& params,
                          const ApertureFrame& frame,
                          const ApertureImage& image,
                          float* out,
                          int maxThreads,
                          const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief The mask's transmission where a ray crossed the aperture stop, for stopX and stopY as
 * TraceResult gives them (divided by the stop's semi-diameter). The mask's [-1, 1] square spans the
 * stop's clear aperture, so a shape of size 1 reaches the stop's rim and the default 0.75 stops it
 * down; +y is up in both, the mask's first row lying at stopY -1, with no flip. Bilinear between pixel
 * centres, clamped to the edge pixels; 0 outside the square, where the stop itself blocks the ray, and
 * for an empty mask.
 **/
float sampleApertureAtStop(const float* mask,
                           const ApertureFrame& frame,
                           double stopX,
                           double stopY);

} // namespace Optics

NATRON_NAMESPACE_EXIT

#endif // Engine_Optics_Aperture_h
