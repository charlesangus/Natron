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

#ifndef Engine_Geo_GeoImageSampler_h
#define Engine_Geo_GeoImageSampler_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/EngineFwd.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief An image as geometry nodes sample it: width x height pixels of channels floats each,
 * interleaved, rows bottom to top, uv (0, 0) at the bottom-left corner of the first pixel and
 * (1, 1) at the top-right corner of the last. originX and originY are the pixel coordinates of
 * the first pixel and pixelAspect the pixel aspect ratio, which place the image in canonical
 * coordinates.
 **/
struct GeoImageSampler {
    int width = 0;
    int height = 0;
    int channels = 1;
    std::vector<float> values;
    int originX = 0;
    int originY = 0;
    double pixelAspect = 1.;

    /** @brief Whether values holds every pixel. */
    bool valid() const;

    /** @brief The value of channel at pixel (x, y), counted from the first pixel; no bounds check. */
    float at(int x,
             int y,
             int channel = 0) const
    {
        return values[((std::size_t)y * (std::size_t)width + (std::size_t)x) * (std::size_t)channels + (std::size_t)channel];
    }

    /**
     * @brief Bilinear in channel, the edge pixels extending past 0 and 1. Zero for an image that
     * is not valid() or a channel it does not have.
     **/
    double sample(double u,
                  double v,
                  int channel = 0) const;

    /** @brief The canonical x of u and the canonical y of v. */
    double canonicalX(double u) const
    {
        return ((double)originX + u * (double)width) * pixelAspect;
    }

    double canonicalY(double v) const
    {
        return (double)originY + v * (double)height;
    }
};

/**
 * @brief Turns a run of pixels of a layer, as geoRenderImage() reads them, into pixels of channels
 * floats each: reduce(in, count, out) reads count pixels of the layer's channels from in and writes
 * count pixels of channels to out.
 **/
struct GeoImageReducer {
    int channels = 1;
    std::function<void(const float* in, std::size_t count, float* out)> reduce;
};

/**
 * @brief Renders layer of node at time over its format at full scale, on the calling thread, into
 * out: one channel per channel of the layer. An image with one channel stands for every channel;
 * a channel the image lacks reads 0, but the alpha of the RGBA layer, which reads 1. Pixels the
 * render does not cover read 0. noImageUse ends the message for a node that has no image, as in
 * "has no image to <noImageUse>". With reducer, out holds reducer->channels per pixel instead,
 * each row of the layer reduced as it is read, so the layer's channels are never held for the
 * whole image; pixels the render does not cover still read 0.
 *
 * Returns false with *failure set when node has no image or the render fails, or is stopped
 * through abortInfo. A render resets the render state of the thread it runs on: call it through
 * geoRunOnOwnThread() from a render.
 **/
bool geoRenderImage(const NodePtr& node,
                    double time,
                    ViewIdx view,
                    const ImageLayerDesc& layer,
                    const std::string& noImageUse,
                    GeoImageSampler* out,
                    std::string* failure,
                    const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfoPtr(),
                    const GeoImageReducer* reducer = nullptr);

/**
 * @brief Runs f on a thread of its own and waits for it, so the renders it starts leave the
 * render state of the calling thread alone. An exception f throws becomes a failure.
 **/
bool geoRunOnOwnThread(const std::function<bool(std::string* failure)>& f,
                       std::string* failure);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoImageSampler_h
