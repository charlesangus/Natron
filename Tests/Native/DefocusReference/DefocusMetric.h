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

#ifndef NATRON_TESTS_DEFOCUSREFERENCE_DEFOCUSMETRIC_H
#define NATRON_TESTS_DEFOCUSREFERENCE_DEFOCUSMETRIC_H

#include <string>
#include <vector>

#include "AnalyticScene.h"

namespace DefocusReference {

/**
 * The pixels near a depth discontinuity of a pinhole depth pass: 1 within the circle of
 * confusion's radius (the larger of the two sides') of any pair of 4-neighbours whose diameters
 * differ by more than a pixel, 0 elsewhere. A depth of 0 or below counts as infinitely far.
 **/
std::vector<unsigned char> edgeBand(const Camera& camera, const std::vector<float>& depth);

/**
 * A candidate's error against the truth, both premultiplied RGBA of the same size. The RMSEs are
 * over every channel. Halo is the colour a candidate adds where the truth is uncovered, the sum of
 * (1 - truth alpha) times its positive RGB error; hole is the colour it loses where the truth is
 * covered, the sum of truth alpha times its negative RGB error. Both are per pixel of the image.
 * Both are RGB-only: alpha is the weight, so an alpha error is not a halo or a hole, and the RMSEs
 * still count it.
 **/
struct DefocusScore {
    double rmse = 0.;
    double edgeRmse = 0.;
    double halo = 0.;
    double hole = 0.;
    int edgePixels = 0;
};

DefocusScore scoreDefocus(int width,
                          int height,
                          const std::vector<float>& truth,
                          const std::vector<float>& candidate,
                          const std::vector<unsigned char>& band);

/**
 * Writes the window of at most size x size pixels centred on (centreX, centreY) of an RGBA image,
 * clamped to the image, as a zip-compressed half-float EXR. Returns false with `error` set when
 * OpenImageIO cannot write it.
 **/
bool writeCrop(const std::string& path,
               int width,
               int height,
               const std::vector<float>& rgba,
               int centreX,
               int centreY,
               int size,
               std::string* error);

/**
 * The pixels of the discs that out-of-focus emissive points cast where the foreground could eclipse
 * them: points the pinhole image sees, within one foreground blur radius of the foreground's edge,
 * each marked with its circle of confusion plus its own radius. The foreground is every surface
 * within 1% of nearDepth and its blur radius is half the circle of confusion there. Built from
 * the scene, not the renders, so no candidate shapes it.
 **/
std::vector<unsigned char> eclipsedDiscMask(const AnalyticScene& scene,
                                            const std::vector<float>& depth,
                                            double nearDepth);

/**
 * A candidate's error over a mask. Its halo is not DefocusScore's: the eclipsed discs lie over an
 * opaque backdrop, where the truth's alpha is 1 and an alpha-weighted halo is always 0. It is the
 * positive RGB error where the truth is dark, below a quarter of the 90th percentile of the
 * mask's brightest truth channel, which is where an eclipsed disc's light must not reach: the
 * discs are several times brighter than the foreground that eclipses them. Hole is the colour
 * lost where the truth is covered, as DefocusScore's.
 **/
struct MaskedScore {
    double rmse = 0.;
    // Per mask pixel, as DefocusScore's are per frame pixel.
    double halo = 0.;
    double hole = 0.;
    int pixels = 0;
};

MaskedScore scoreMasked(int width,
                        int height,
                        const std::vector<float>& truth,
                        const std::vector<float>& candidate,
                        const std::vector<unsigned char>& mask);

// The candidate minus the truth, with alpha the absolute alpha error.
std::vector<float> differenceImage(const std::vector<float>& truth, const std::vector<float>& candidate);

// The centre of the edge band's pixels, or of the image when the band is empty.
void edgeBandCentre(int width, int height, const std::vector<unsigned char>& band, int* x, int* y);

} // namespace DefocusReference

#endif // NATRON_TESTS_DEFOCUSREFERENCE_DEFOCUSMETRIC_H
