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

#ifndef Engine_Nodes_Generator_LensFlareDiagram_h
#define Engine_Nodes_Generator_LensFlareDiagram_h

/*
 * The LensFlare lens diagram: a cross-section of the lens in its y-z plane, its glass, stop and
 * sensor, with the paths of one ghost's rays drawn over it, one line per traced wavelength in that
 * wavelength's colour. The optical axis runs left to right through the middle row, the front
 * surface's vertex kPaddingMm from the left edge and the image plane kPaddingMm from the right.
 * Every part is antialiased and the parts combine by their per-channel maximum.
 */

#include "Global/Macros.h"

#include <functional>
#include <vector>

#include "Engine/Nodes/Generator/LensFlareRaster.h"
#include "Engine/Optics/Spectral.h"
#include "Engine/Optics/Trace.h"

NATRON_NAMESPACE_ENTER

namespace LensFlareDiagram {

constexpr double kPaddingMm = 1.;

struct Settings {
    // The diagram's size in pixels at render scale 1.
    int width = 2048;
    int height = 1024;
    // Index into Optics::enumerateGhosts() of the lens; out of range draws the lens alone.
    int ghost = 0;
    // The rays start at 2 * divisions + 1 evenly spaced heights across the front surface.
    int divisions = 8;
    // The light's direction; only its y and z count, so the rays stay in the drawn plane.
    Optics::Vec3 direction { 0., 0., 1. };
    Optics::Matrix3 xyzToWorking = Optics::kXyzD65ToRec709;
};

// The surface's sag at height r in its y-z section, r clamped to where the profile is real.
double sag(const Optics::Surface& s,
           double r);

// Pixels per millimetre: the diagram's width over the distance from the front vertex to the image
// plane plus a padding at each end.
double pixelsPerMm(const Optics::TraceSystem& system,
                   int width);

// The pixel column, at render scale 1, of the plane at z millimetres behind the front vertex.
double columnOfZ(const Optics::TraceSystem& system,
                 int width,
                 double z);

struct Segment {
    // Millimetres: z along the axis from the front vertex, y up from the axis.
    double z0 = 0.;
    double y0 = 0.;
    double z1 = 0.;
    double y1 = 0.;
    Optics::Rgb colour { 0., 0., 0. };
};

// The ghost's ray paths at every wavelength of system, each cut at the first surface whose clear
// aperture it misses. Empty when settings.ghost names no ghost.
std::vector<Segment> raySegments(const Optics::TraceSystem& system,
                                 const Settings& settings);

// Draws the diagram over window, pixels at renderScale of the settings' size, into rgb:
// window.width() x window.height() interleaved RGB floats, row y1 first, which it overwrites.
// Rows run on up to maxThreads threads of the global pool; once aborted returns true the function
// returns false with rgb partly drawn.
bool drawDiagram(const Optics::TraceSystem& system,
                 const Settings& settings,
                 const LensFlareRaster::PixelWindow& window,
                 double renderScale,
                 int maxThreads,
                 const std::function<bool()>& aborted,
                 float* rgb);

} // namespace LensFlareDiagram

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Generator_LensFlareDiagram_h
