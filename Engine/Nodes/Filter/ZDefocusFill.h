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

#ifndef Engine_Nodes_Filter_ZDefocusFill_h
#define Engine_Nodes_Filter_ZDefocusFill_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cstdint>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief Fill Behind: what nearer content hides of an occlusion group, filled where the nearer
 * content's blur can reveal it with the group's own colour from the nearest pixel that shows the
 * group clearly. The nearest is found by a jump flood, a fixed number of passes that each read
 * eight neighbours, so that every pixel's result depends only on those within the flood's reach.
 * Every function reads grids of width x height values, row by row; a seed or a nearest pixel is
 * an index into them, -1 for none.
 **/
namespace ZDefocusFill {
/// How far past the two blurs' reach, in pixels, a hole is still filled, for the pixel the edge between them straddles.
constexpr double kSlackPixels = 2.;

/// The coverage a pixel of the group must have to seed the fill.
constexpr float kSeedWeight = 0.5f;

/// Below this nearer coverage a pixel is not hidden.
constexpr float kMinHole = 1e-3f;

/**
 * Below this difference in blur radius, in pixels, between a hidden pixel and its seed, the two
 * are one surface the occlusion grouping happened to cut: a seed is at least two pixels from what
 * hides the group, and a surface whose blur changes as fast as its distance there is steep past any
 * real one, so the cut hides nothing.
 **/
constexpr double kMinParallax = 2.;

/// The steps of a jump flood that finds every seed within reach pixels: L, L / 2, .. 1, which reach 2L - 1.
std::vector<int> floodSteps(double reach) WARN_UNUSED_RETURN;

/// How far a flood of steps reads from a pixel, the sum of its steps.
int floodReach(const std::vector<int>& steps) WARN_UNUSED_RETURN;

/**
 * @brief Row y of the seeds: each pixel the group covers by kSeedWeight or more, where no nearer
 * content of the 3x3 around it covers kMinHole, is its own seed.
 **/
void seedRow(const float* hole,
             const float* weight,
             int width,
             int height,
             int y,
             int32_t* seeds);

/// seedRow() over columns x1 .. x2 - 1 of row y alone.
void seedRow(const float* hole,
             const float* weight,
             int width,
             int height,
             int y,
             int x1,
             int x2,
             int32_t* seeds);

/**
 * @brief Row y of one jump-flood step: each pixel's nearest seed among its own and those of the
 * eight pixels step away, in from, a tie going to the seed first in row order.
 **/
void floodRow(const int32_t* from,
              int width,
              int height,
              int y,
              int step,
              int32_t* to);

/// floodRow() over columns x1 .. x2 - 1 of row y alone.
void floodRow(const int32_t* from,
              int width,
              int height,
              int y,
              int step,
              int x1,
              int x2,
              int32_t* to);

/**
 * @brief Row y of the fill: where nearer content covers a pixel more than the group leaves
 * uncovered, by hole less the group's weight, the seed nearest it fills the difference, scale times
 * the seed's own weight and colour. reach is the nearer content's signed blur radius at each pixel
 * and radius the group's own at each pixel, both in pixels and negative in front of the focus; the
 * seed is copied when it lies within the occlusion's reach of the pixel. Elsewhere seed is -1 and
 * scale 0.
 **/
void fillRow(const float* hole,
             const float* weight,
             const float* reach,
             const float* radius,
             const int32_t* nearest,
             int width,
             int y,
             int32_t* seed,
             float* scale);

/// fillRow() over columns x1 .. x2 - 1 of row y alone.
void fillRow(const float* hole,
             const float* weight,
             const float* reach,
             const float* radius,
             const int32_t* nearest,
             int width,
             int y,
             int x1,
             int x2,
             int32_t* seed,
             float* scale);

/// Whether fillRow() may fill a pixel whose nearer coverage is hole and whose group's weight is weight, as it tests it.
inline bool
isHole(float hole,
       float weight)
{
    return !(std::min(hole, 1.f - weight) <= kMinHole);
}

/**
 * @brief How far from a seed of signed blur radius seedRadius a pixel hidden by nearer content of
 * signed blur radius occluderRadius is filled, in pixels; negative where it is not filled at all.
 **/
double occlusionReach(double occluderRadius,
                      double seedRadius) WARN_UNUSED_RETURN;
} // namespace ZDefocusFill

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_ZDefocusFill_h
