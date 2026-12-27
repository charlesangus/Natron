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

#ifndef Engine_Nodes_Time_GeoTimeBlend_h
#define Engine_Nodes_Time_GeoTimeBlend_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <span>

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/** @brief One input frame of a geometry time blend and its filter weight. */
struct GeoTimeBlendFrame {
    GeoDetailConstPtr detail;
    double weight = 0.;
};

/**
 * @brief Whether @p a and @p b have the same live elements, topology (exact, not by hash) and
 * attributes (name, class, storage, tuple size, type info, array flag), and neither holds a VDB
 * grid: the conditions under which their float attributes can be blended element for element.
 * False as soon as @p aborted returns true.
 **/
bool geoTimeBlendCompatible(const GeoDetail& a,
                            const GeoDetail& b,
                            const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief The weighted mean of frames of one geometry stream, taken one frame at a time: it holds
 * the base frame and, for each page some frame differs on, a running sum, never another frame.
 *
 * Start it from the base frame, the largest-weight one, add() the others in any order, then call
 * result() once. While
 * every frame added is geoTimeBlendCompatible() with the base, result() is the base frame with
 * each non-array float32/float64 attribute of every class (P included) replaced by the weighted
 * mean over all frames; normal and quaternion attributes are renormalised, a quaternion first
 * aligned to the base frame's hemisphere. Integer, string and dict attributes, array attributes,
 * groups and topology are the base frame's. Pages every frame shares with the base stay shared,
 * and when no page changes result() is the base frame's pointer. Once a frame is not compatible
 * (topology, element counts or attribute layout differ, or a volume is present) blending() turns
 * false, the sums are released, later frames are ignored and result() is the base frame's pointer.
 *
 * add() and result() poll @p aborted about once per million tuple components they touch. Once it
 * returns true they return false and nullptr, and so does every later call.
 **/
class GeoTimeBlendAccumulator {
public:
    GeoTimeBlendAccumulator(const GeoDetailConstPtr& base,
                            double baseWeight);
    ~GeoTimeBlendAccumulator();

    GeoTimeBlendAccumulator(const GeoTimeBlendAccumulator&) = delete;
    GeoTimeBlendAccumulator& operator=(const GeoTimeBlendAccumulator&) = delete;

    /** @brief Adds @p frame with @p weight; a weight of zero or less is ignored. */
    bool add(const GeoDetail& frame,
             double weight,
             const std::function<bool()>& aborted = std::function<bool()>()) WARN_UNUSED_RETURN;

    bool blending() const WARN_UNUSED_RETURN;

    GeoDetailConstPtr result(const std::function<bool()>& aborted = std::function<bool()>()) WARN_UNUSED_RETURN;

private:
    struct Imp;
    std::unique_ptr<Imp> _imp;
};

/**
 * @brief GeoTimeBlendAccumulator over @p frames: frames with a null detail or a weight of zero or
 * less take no part, the base is the largest-weight frame, the earliest on a tie. nullptr when no
 * frame takes part or once @p aborted returns true.
 **/
GeoDetailConstPtr geoTimeBlend(std::span<const GeoTimeBlendFrame> frames,
                               const std::function<bool()>& aborted = std::function<bool()>());

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Time_GeoTimeBlend_h
