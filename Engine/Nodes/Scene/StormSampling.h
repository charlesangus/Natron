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

#ifndef Engine_Nodes_Scene_StormSampling_h
#define Engine_Nodes_Scene_StormSampling_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief The passes a Storm frame is rendered in when USDRender asks for more than one sample: each
 * pass is drawn at a time offset from the frame and with the image shifted by a fraction of a pixel,
 * and the passes' colours are averaged. Free of GL and USD.
 **/
namespace StormSampling {

struct SubSample {
    // In frames, relative to the frame rendered.
    double timeOffset = 0.;
    // Where in its pixel the pass samples, in pixels from the pixel's centre, x to the right and y
    // down the image, each within [-0.5, 0.5].
    double jitterX = 0.;
    double jitterY = 0.;

    bool operator==(const SubSample& other) const
    {
        return (timeOffset == other.timeOffset) && (jitterX == other.jitterX) && (jitterY == other.jitterY);
    }
};

/**
 * @brief Whether a shutter from open to close lets no time through: open == close, as USD's
 * fallback 0/0 is, or close before open.
 **/
bool closedShutter(double shutterOpen, double shutterClose) WARN_UNUSED_RETURN;

/**
 * @brief The max(samples, 1) passes of a frame. Jitters follow the Halton (2, 3) sequence about the
 * pixel's centre. With motionBlur and an open shutter, the times stratify the shutter, one pass per
 * stratum, and are dealt out to the jitters by a stride coprime to their count so that time and
 * position do not move together; otherwise every offset is 0. The last pass has no jitter and the
 * time nearest the frame: it is the one whose depth and prim ids the render keeps, which are never
 * averaged. One sample is the frame itself, at offset 0 with no jitter.
 **/
std::vector<SubSample> schedule(int samples,
                                bool motionBlur,
                                double shutterOpen,
                                double shutterClose) WARN_UNUSED_RETURN;

} // namespace StormSampling

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_StormSampling_h
