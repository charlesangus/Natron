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

#include "OverlayWarpBenchUV.h"

#include <cmath>

#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/NodeMetadata.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"

NATRON_NAMESPACE_ENTER

OverlayWarpBenchUV::OverlayWarpBenchUV(NodePtr n)
    : NativeEffectBase(n)
{
    setSupportsRenderScaleMaybe(eSupportsYes);
}

void
OverlayWarpBenchUV::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthFloat);
}

StatusEnum
OverlayWarpBenchUV::getRegionOfDefinition(U64 /*hash*/,
                                          double /*time*/,
                                          const RenderScale& /*scale*/,
                                          ViewIdx /*view*/,
                                          RectD* rod)
{
    *rod = RectD(0., 0., kWidth, kHeight);

    return eStatusOK;
}

StatusEnum
OverlayWarpBenchUV::getPreferredMetadataAt(double /*time*/,
                                           ViewIdx /*view*/,
                                           NodeMetadata& metadata)
{
    metadata.setNComps(-1, 4);
    metadata.setBitDepth(-1, eImageBitDepthFloat);

    return eStatusOK;
}

StatusEnum
OverlayWarpBenchUV::render(const RenderActionArgs& args)
{
    const int step = 1 << args.mappedScale.toMipmapLevel();

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& image = it->second;
        if (!image) {
            continue;
        }
        if (image->getBitDepth() != eImageBitDepthFloat) {
            return eStatusFailed;
        }
        const int nComps = (int)image->getComponentsCount();
        Image::WriteAccess access(image.get());
        for (int y = args.roi.y1; y < args.roi.y2; ++y) {
            const double cy = y * step + 0.5 * step;
            for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                const double cx = x * step + 0.5 * step;
                const float values[4] = {
                    (float)((cx + 12. * std::sin(2. * M_PI * cy / 540.)) / kWidth),
                    (float)((cy + 8. * std::sin(2. * M_PI * cx / 700.)) / kHeight),
                    0.f,
                    1.f,
                };
                float* pixel = reinterpret_cast<float*>(access.pixelAt(x, y));
                if (!pixel) {
                    return eStatusFailed;
                }
                for (int c = 0; c < nComps; ++c) {
                    pixel[c] = values[c];
                }
            }
        }
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
