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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetImageRender_h
#define Engine_Nodes_Network_CurveNet_CurveNetImageRender_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Image/ColorMath.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

class CurveNetCookContext;

/// The statistics of a window of an image, per channel of the layer it was rendered in.
struct CurveNetImageStatistics {
    /// The layer's channel names, in its order.
    std::vector<std::string> channels;

    /// One per channel.
    std::vector<double> mean;
    std::vector<double> minimum;
    std::vector<double> maximum;

    /// Of the luminance of each pixel.
    double luminanceMean = 0.;
    double luminanceMinimum = 0.;
    double luminanceMaximum = 0.;
};

/**
 * @brief Renders source at frame, view 0 and full scale, over window in pixel coordinates, in
 * layer, and reduces every pixel of window into statistics.
 *
 * A disabled source is looked through as a render would. Pixels of window outside the region of
 * definition read 0 in every channel. Inside it, a channel the image lacks reads 0, or 1 for
 * alpha. Luminance is computed with luminanceMath from the layer's R, G and B channels, from its
 * one channel when it has only one, and otherwise from its first three.
 *
 * The render runs on a thread of its own while the calling thread, which gives its slot back when
 * it is a thread of the global pool, waits for it and aborts it as soon as context is cancelled.
 *
 * Returns false with an empty error when context was cancelled, and false with an error naming
 * source when it has no image, could not be rendered, or has a pixel that is not a finite number
 * in window.
 **/
bool renderImageStatistics(const NodePtr& source,
                           double frame,
                           const ImageLayerDesc& layer,
                           const RectI& window,
                           ColorMath::LuminanceMathEnum luminanceMath,
                           const CurveNetCookContext& context,
                           CurveNetImageStatistics* statistics,
                           std::string* error);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetImageRender_h
