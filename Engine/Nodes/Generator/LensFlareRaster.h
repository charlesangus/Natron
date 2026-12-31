/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-3.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef Engine_Nodes_Generator_LensFlareRaster_h
#define Engine_Nodes_Generator_LensFlareRaster_h

/*
 * The LensFlare CPU ghost rasteriser: draws the traced ghost meshes additively into a float RGB
 * image. Ported from realflare (https://github.com/beatreichenbach/realflare, GPL-3.0-or-later,
 * v1.0.3 at 9ce30b0): flare/engine/tasks/flare.py and flare/engine/tasks/shaders/flare.{vert,frag};
 * this port is GPL-3.0-or-later.
 *
 * Coverage follows the hardware rasteriser's rules: vertices snap to 1/256 pixel, a pixel is covered
 * when its centre is inside the triangle, and a centre on an edge belongs only to a top or left edge,
 * with y counting rows from the buffer's first one. Two triangles sharing an edge never both cover a
 * pixel. The image is drawn in bands of rows on the global pool, every pixel summing its fragments in
 * the same order, so the result does not depend on the thread count.
 */

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Generator/LensFlareGhosts.h"
#include "Engine/Optics/Spectral.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareRaster {

constexpr int kSubpixelBits = 8;
constexpr int kBandRows = 16;

// Pixels [x1, x2) x [y1, y2) at the render scale; row y1 is the buffer's first.
struct PixelWindow {
    int x1 = 0;
    int y1 = 0;
    int x2 = 0;
    int y2 = 0;

    int width() const { return x2 > x1 ? x2 - x1 : 0; }
    int height() const { return y2 > y1 ? y2 - y1 : 0; }
};

// A single-channel ghost aperture image laid out as Optics::sampleApertureAtStop() reads it: its
// [-1, 1] square spans the stop, +y up, the first row at -1. No pixels transmits everywhere.
struct GhostImage {
    const float* pixels = nullptr;
    int width = 0;
    int height = 0;
};

struct RasterSettings {
    // The format in canonical coordinates; the film spans sensorWidthMm across its width and the
    // format's aspect vertically, centred, as in LensFlareGhosts::lightDirection().
    LensFlareGhosts::FilmFormat format;
    double sensorWidthMm = 36.;
    // The output's pixel aspect ratio: format's x values are in pixels multiplied by it, so a pixel
    // is this many film units wide.
    double pixelAspectRatio = 1.;
    double renderScale = 1.;
    // The pixels drawn, at renderScale.
    PixelWindow window;
    // Stop positions are multiplied by this before sampling the ghost image, so the image's [-1, 1]
    // square spans 1 / stopScale of the stop's semi-diameter.
    double stopScale = 1.;
    // Samples blended between each pair of neighbouring traced wavelengths; ignored for a single one.
    int subWavelengths = 1;
    // Draws at twice the resolution and averages each 2x2 block.
    bool supersample = false;
    // Draws one-pixel triangle edges instead of filled triangles.
    bool wireframe = false;
    // Draws only the mesh with this LensFlareGhosts::GhostMesh::ghostIndex; -1 draws every one.
    int isolateGhost = -1;
    // The light's angular radius, in radians: each ghost spreads over the image of the light's disc
    // through its GhostMesh::sourceJacobian.
    double lightSize = 0.;
};

// The samples drawn per ghost for wavelengthCount traced wavelengths: every traced one, and
// subWavelengths - 1 more between each neighbouring pair.
int sampleCount(int wavelengthCount, int subWavelengths);

// The wavelength of each sample, sample s lying (s % sub) / sub of the way from traced wavelength
// s / sub to the next.
std::vector<double> sampleWavelengths(const std::vector<double>& tracedNm, int subWavelengths);

// One RGB weight per sample: Optics::spectralColours() of the sample wavelengths under illuminant,
// times tint and intensity, over the whole nanometres in [kSpectralMinNm, kSpectralMaxNm]. The
// spectral colours sum to the dense integral whatever the sample count, so the weights sum to the
// illuminant's mean colour per nanometre: dividing every sample by the sample count with unbalanced
// colours gives the same level. False, with out untouched, when spectralColours fails.
bool sampleColours(const std::vector<double>& tracedNm,
                   int subWavelengths,
                   const std::string& illuminant,
                   const Optics::Matrix3& xyzToWorking,
                   Optics::SpectralWhite white,
                   const Optics::Rgb& tint,
                   double intensity,
                   std::vector<Optics::Rgb>* out,
                   std::string* error = nullptr);

// Adds every mesh's triangles at every sample to rgb, window.width() x window.height() interleaved
// RGB floats, row y1 first. A fragment adds smoothstep(1, 0.95, rrel) x ghost image(stop) x
// intensity x reflectance x colours[sample], the vertex values interpolated linearly across the
// triangle and, between traced wavelengths, blended by the sample's position. Sensor positions map
// to pixels through the film of settings.
//
// Thin filled triangles are widened. A triangle's footprint is one output pixel, or the light's disc
// (lightSize) mapped through the mesh's sourceJacobian and measured across the triangle's longest
// edge when that is larger. A triangle thinner than its footprint across that edge is widened when
// its mesh has a triangleArea, none of its corners lies on a fold of the image (GhostMesh::orientations)
// at the sample's traced wavelengths, and it either loses light to LensFlareGhosts::triangleHealthy
// under the mesh's triangleSettings or images a light disc wider than one output pixel. A widened
// triangle grows across that edge to the footprint, its centroid kept, and is drawn at the even
// intensity that keeps the light its grid triangle carries.
//
// A mesh whose wavelength count does not give colours.size() samples is skipped. Bands run on up to
// maxThreads threads of the global pool; once aborted returns true the function returns false with rgb
// partly drawn.
bool rasteriseGhosts(const std::vector<LensFlareGhosts::GhostMesh>& meshes,
                     const GhostImage& image,
                     const std::vector<Optics::Rgb>& colours,
                     const RasterSettings& settings,
                     int maxThreads,
                     const std::function<bool()>& aborted,
                     float* rgb);

} // namespace LensFlareRaster

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Generator_LensFlareRaster_h
