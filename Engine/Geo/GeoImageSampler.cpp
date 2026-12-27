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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoImageSampler.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <thread>

#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

namespace {
template <typename PIX>
void
readRow(const Image::ReadAccess& access,
        const RectI& rect,
        int y,
        int numComps,
        float scale,
        const std::vector<float>& missing,
        float* row)
{
    const int channels = (int)missing.size();

    for (int x = rect.x1; x < rect.x2; ++x, row += channels) {
        const PIX* pix = reinterpret_cast<const PIX*>(access.pixelAt(x, y));
        if (!pix) {
            std::fill(row, row + channels, 0.f);
            continue;
        }
        if (numComps == 1) {
            std::fill(row, row + channels, pix[0] * scale);
            continue;
        }
        for (int c = 0; c < channels; ++c) {
            row[c] = (c < numComps) ? pix[c] * scale : missing[(std::size_t)c];
        }
    }
}
} // anonymous namespace

bool
GeoImageSampler::valid() const
{
    return (width > 0) && (height > 0) && (channels > 0) && (values.size() >= (std::size_t)width * (std::size_t)height * (std::size_t)channels);
}

double
GeoImageSampler::sample(double u,
                        double v,
                        int channel) const
{
    if (!valid() || (channel < 0) || (channel >= channels)) {
        return 0.;
    }
    const double x = std::clamp(u * width - 0.5, 0., (double)(width - 1));
    const double y = std::clamp(v * height - 0.5, 0., (double)(height - 1));
    const int x0 = (int)std::floor(x);
    const int y0 = (int)std::floor(y);
    const int x1 = std::min(x0 + 1, width - 1);
    const int y1 = std::min(y0 + 1, height - 1);
    const double fx = x - x0;
    const double fy = y - y0;
    const double bottom = (double)at(x0, y0, channel) * (1. - fx) + (double)at(x1, y0, channel) * fx;
    const double top = (double)at(x0, y1, channel) * (1. - fx) + (double)at(x1, y1, channel) * fx;

    return bottom * (1. - fy) + top * fy;
}

bool
geoRenderImage(const NodePtr& node,
               double time,
               ViewIdx view,
               const ImageLayerDesc& layer,
               const std::string& noImageUse,
               GeoImageSampler* out,
               std::string* failure,
               const AbortableRenderInfoPtr& abortInfo,
               const GeoImageReducer* reducer)
{
    RectI format;
    RectI window;
    if (!getNodeImageWindow(node, time, view, &format, &window) || format.isNull()) {
        *failure = node->getFullyQualifiedName() + " has no image to " + noImageUse;

        return false;
    }
    RectI rect;
    ImagePtr image;
    if (!renderNodeImageOverWindow(node, time, view, layer, format, &image, &rect, RenderContextPtr(), abortInfo)
        || (image && rect.isNull())) {
        *failure = node->getFullyQualifiedName() + " could not be rendered";

        return false;
    }
    const int channels = std::max(1, layer.getNumComponents());
    const bool reduced = reducer && reducer->reduce && (reducer->channels > 0);
    const int outChannels = reduced ? reducer->channels : channels;
    out->width = format.width();
    out->height = format.height();
    out->channels = outChannels;
    out->originX = format.x1;
    out->originY = format.y1;
    out->pixelAspect = 1.;
    if (const EffectInstancePtr effect = node->getEffectInstance()) {
        if (const NodeMetadataConstPtr metadata = effect->getRenderMetadata(time, view)) {
            const double par = metadata->getPixelAspectRatio(-1);
            if (par > 0.) {
                out->pixelAspect = par;
            }
        }
    }
    out->values.assign((std::size_t)out->width * (std::size_t)out->height * (std::size_t)outChannels, 0.f);
    if (!image) {
        return true;
    }
    std::vector<float> missing((std::size_t)channels, 0.f);
    if ((channels == 4) && (layer == ImageLayerDesc::getRGBAComponents())) {
        missing[3] = 1.f;
    }
    rect = rect.intersect(format);
    const int numComps = (int)image->getComponentsCount();
    Image::ReadAccess access(image.get());
    std::vector<float> scratch(reduced ? (std::size_t)std::max(0, rect.width()) * (std::size_t)channels : 0);
    for (int y = rect.y1; y < rect.y2; ++y) {
        float* const target = out->values.data() + ((std::size_t)(y - format.y1) * (std::size_t)out->width + (std::size_t)(rect.x1 - format.x1)) * (std::size_t)outChannels;
        float* const row = reduced ? scratch.data() : target;
        switch (image->getBitDepth()) {
        case eImageBitDepthByte:
            readRow<unsigned char>(access, rect, y, numComps, 1.f / 255.f, missing, row);
            break;
        case eImageBitDepthShort:
            readRow<unsigned short>(access, rect, y, numComps, 1.f / 65535.f, missing, row);
            break;
        case eImageBitDepthFloat:
            readRow<float>(access, rect, y, numComps, 1.f, missing, row);
            break;
        default:
            *failure = "the image of " + node->getFullyQualifiedName() + " has a bit depth that cannot be read";

            return false;
        }
        if (reduced) {
            reducer->reduce(row, (std::size_t)rect.width(), target);
        }
    }

    return true;
} // geoRenderImage

bool
geoRunOnOwnThread(const std::function<bool(std::string* failure)>& f,
                  std::string* failure)
{
    bool done = false;
    std::string message;
    std::thread worker([&]() {
        try {
            done = f(&message);
        } catch (const std::exception& e) {
            done = false;
            message = e.what();
        } catch (...) {
            done = false;
            message = "an unknown error occurred";
        }
    });
    worker.join();
    if (!done && failure) {
        *failure = message;
    }

    return done;
}

NATRON_NAMESPACE_EXIT
