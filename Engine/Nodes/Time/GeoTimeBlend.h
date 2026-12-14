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
 **/
bool geoTimeBlendCompatible(const GeoDetail& a,
                            const GeoDetail& b);

/**
 * @brief The weighted mean of several frames of one geometry stream.
 *
 * Frames with a null detail or a weight of zero or less take no part. The base frame is the
 * largest-weight one, the earliest on a tie. When every other frame is geoTimeBlendCompatible()
 * with it, the result is the base frame with each non-array float32/float64 attribute of every
 * class (P included) replaced by the mean weighted by the normalised weights; normal and
 * quaternion attributes are renormalised, a quaternion first aligned to the base frame's
 * hemisphere. Integer, string and dict attributes, array attributes, groups and topology are the
 * base frame's. Pages identical across frames stay shared with the base frame, and when no page
 * changes the base frame's pointer is returned.
 *
 * Otherwise (topology, element counts or attribute layout differ, or a volume is present) the
 * base frame's detail pointer is returned unchanged.
 *
 * @p aborted is polled between frames and once per 64 pages (64k elements) of each attribute;
 * once it returns true the result is nullptr. Also nullptr when no frame takes part.
 **/
GeoDetailConstPtr geoTimeBlend(std::span<const GeoTimeBlendFrame> frames,
                               const std::function<bool()>& aborted = std::function<bool()>());

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Time_GeoTimeBlend_h
