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

#ifndef Engine_Nodes_Filter_ZDefocusEdgeSplit_h
#define Engine_Nodes_Filter_ZDefocusEdgeSplit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>

NATRON_NAMESPACE_ENTER

/// The Edge Split knob's options, in its order.
enum class ZDefocusEdgeSplitMode {
    Off,
    Snap,
    Unmix
};

/**
 * @brief A depth-edge pixel Unmix may split: the circles of confusion of the nearest and farthest
 * pixels around it, and which of its 5x5 neighbours show each, bit (dy + 2) * 5 + (dx + 2).
 **/
struct ZDefocusEdgeCandidate {
    float frontCoc = 0.f;
    float backCoc = 0.f;
    uint32_t frontMask = 0;
    uint32_t backMask = 0;
};

/**
 * @brief How Unmix shares an edge pixel between its two depths, from its colour and its clean
 * neighbours': the front sample takes frontWeight of the pixel's coverage at the front circle of
 * confusion, the back sample backWeight at the back one. Whole keeps the pixel at its own depth.
 **/
struct ZDefocusEdgeUnmix {
    bool whole = true;
    bool proportional = false;
    float frontWeight = 0.f;
    float backWeight = 0.f;
};

/**
 * @brief The per-pixel edge split: which pixels sit on a depth edge, and the two samples an
 * anti-aliased edge pixel stands for. Every function reads grids of width x height values, row
 * by row, and reads past a grid's edges by clamping to them.
 **/
namespace ZDefocusEdgeSplit {
/**
 * @brief A depth edge: circles of confusion differing by more than this diameter, in canonical
 * pixels, across a pixel's 3x3, so that the classification is the same at every render scale.
 **/
constexpr double kThreshold = 2.;

/// How far, in pixels, the split of a pixel reads the circles of confusion around it.
constexpr int kMargin = 3;

/// How far, in pixels, Snap reads them.
constexpr int kSnapMargin = 1;

/// The lowest and highest circle of confusion over the 3x3 around (x, y).
void range(const float* coc,
           int width,
           int height,
           int x,
           int y,
           float* lo,
           float* hi);

/// Whether a 3x3 range lo .. hi is a depth edge.
bool isEdge(float lo,
            float hi) WARN_UNUSED_RETURN;

/// Snap: an edge pixel's circle of confusion moved to the nearer end of its 3x3 range.
float snapped(float own,
              float lo,
              float hi) WARN_UNUSED_RETURN;

/**
 * @brief Whether edge pixel (x, y) has neighbours at both its front and back depths: those
 * within a quarter of the range of either end, among the 5x5 pixels that are not themselves on
 * an edge (edge, one byte per pixel), else among the whole 3x3. lo and hi are its range().
 **/
bool candidate(const float* coc,
               const unsigned char* edge,
               int width,
               int height,
               int x,
               int y,
               float lo,
               float hi,
               ZDefocusEdgeCandidate* out) WARN_UNUSED_RETURN;

/// The mean of plane over the neighbours of (x, y) that mask holds.
float neighbourMean(const float* plane,
                    int width,
                    int height,
                    int x,
                    int y,
                    uint32_t mask) WARN_UNUSED_RETURN;

/**
 * @brief The split of candidate pixel (x, y) of nPlanes planes, each width x height: the front
 * coverage is the projection of the pixel's colour onto the line from the back neighbours' mean
 * colour to the front ones'. A pixel whose two colours do not differ stays whole; one with
 * nothing behind it, or nearly all front or back, goes whole to that depth.
 **/
ZDefocusEdgeUnmix unmix(const ZDefocusEdgeCandidate& candidate,
                        const float* const* planes,
                        int nPlanes,
                        int width,
                        int height,
                        int x,
                        int y) WARN_UNUSED_RETURN;

/**
 * @brief The front sample's colour in each of nPlanes planes, each width x height, of a split
 * pixel (x, y): its front weight times the front neighbours' mean, or times its own colour when
 * that would leave the back sample negative or split is proportional. The back sample's colour is
 * the pixel's own less this. Whole pixels give their own colour.
 **/
void frontColour(const ZDefocusEdgeCandidate& candidate,
                 const ZDefocusEdgeUnmix& split,
                 const float* const* planes,
                 int nPlanes,
                 int width,
                 int height,
                 int x,
                 int y,
                 float* front);
} // namespace ZDefocusEdgeSplit

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_ZDefocusEdgeSplit_h
