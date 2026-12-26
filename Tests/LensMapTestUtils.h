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

#ifndef Tests_LensMapTestUtils_h
#define Tests_LensMapTestUtils_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include <OpenImageIO/imageio.h>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <exception>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Engine/AbortPollHook.h"
#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace LensMapTest {
// Where writeScalingMap() sends a position, as a fraction of the format.
inline double
scaled(double position,
       double scale)
{
    return 0.5 + scale * (position - 0.5);
}

/*
 * Writes a float RGBA EXR whose display window is width x height and whose data window is window,
 * bottom-up from the display window's bottom left. rowAt gives the texels of row j of window, from
 * its bottom.
 */
inline bool
writeExr(const std::string& path,
         int width,
         int height,
         const RectI& window,
         const std::function<const float*(int j)>& rowAt,
         double par = 1.)
{
    const std::size_t rowFloats = (std::size_t)window.width() * 4;
    std::vector<float> pixels;
    pixels.reserve(rowFloats * window.height());
    for (int j = window.height() - 1; j >= 0; --j) {
        const float* row = rowAt(j);
        pixels.insert(pixels.end(), row, row + rowFloats);
    }
    OIIO::ImageSpec spec(window.width(), window.height(), 4, OIIO::TypeDesc::FLOAT);
    spec.x = window.x1;
    spec.y = height - window.y2;
    spec.full_x = 0;
    spec.full_y = 0;
    spec.full_width = width;
    spec.full_height = height;
    spec.attribute("PixelAspectRatio", (float)par);
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);

    return out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) && out->close();
}

// writeExr() of texels, the rows of window from its bottom.
inline bool
writeExr(const std::string& path,
         int width,
         int height,
         const RectI& window,
         const std::vector<float>& texels,
         double par = 1.)
{
    if (texels.size() != (std::size_t)window.width() * window.height() * 4) {
        return false;
    }

    return writeExr(path, width, height, window, [&](int j) { return texels.data() + (std::size_t)j * window.width() * 4; }, par);
}

inline bool
writeExr(const std::string& path,
         int width,
         int height,
         const RectI& window,
         const LiveTextureBuffer& texels)
{
    if ((texels.getWidth() != window.width()) || (texels.getHeight() != window.height())) {
        return false;
    }

    return writeExr(path, width, height, window, [&](int j) { return texels.getRow(j); });
}

/*
 * Writes the STMap of a lens that scales the plate by scale about its centre, as a float EXR whose
 * display window is width x height and whose data window is window, bottom-up from the display
 * window's bottom left. Being linear, it is read exactly between its texel centres.
 */
inline bool
writeScalingMap(const std::string& path,
                int width,
                int height,
                const RectI& window,
                double scale)
{
    std::vector<float> texels;
    texels.reserve((std::size_t)window.width() * window.height() * 4);
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            texels.push_back((float)scaled((x + 0.5) / width, scale));
            texels.push_back((float)scaled((y + 0.5) / height, scale));
            texels.push_back(0.f);
            texels.push_back(1.f);
        }
    }

    return writeExr(path, width, height, window, texels);
}

inline bool
writeScalingMap(const std::string& path,
                int width,
                int height,
                double scale)
{
    return writeScalingMap(path, width, height, RectI(0, 0, width, height), scale);
}

// The radial model with coefficient k1 alone, over a width x height format of pixel aspect ratio par.
inline LensModels::Model
radialModel(int width,
            int height,
            double par,
            double k1)
{
    const LensModels::Frame frame = { 0., 0., (double)width, (double)height, par };
    const LensModels::NukeParams params = { k1, 0., 0., 0., 1., 0., 0. };

    return LensModels::makeNuke(frame, params);
}

/*
 * Writes radialModel()'s undistort STMap, as a float EXR covering its display window alone. Unlike a
 * scaling, a radial lens looks different once its map is stretched along one axis.
 */
inline bool
writeRadialMap(const std::string& path,
               int width,
               int height,
               double par,
               double k1)
{
    const LensModels::Model model = radialModel(width, height, par, k1);
    std::vector<float> texels;
    texels.reserve((std::size_t)width * height * 4);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            LensModels::Sample s;
            if (!model.map(LensModels::eDirectionDistort, x + 0.5, y + 0.5, &s)) {
                return false;
            }
            texels.push_back((float)(s.x / width));
            texels.push_back((float)(s.y / height));
            texels.push_back(0.f);
            texels.push_back(1.f);
        }
    }

    return writeExr(path, width, height, RectI(0, 0, width, height), texels, par);
}

/*
 * While it lives, the first lens map file read aborts the render of abortInfo() as the read starts.
 */
class AbortInMapRead {
public:
    AbortInMapRead()
        : _abortInfo(AbortableRenderInfo::create(true, 0))
        , _reached(std::make_shared<std::atomic<bool>>(false))
    {
        const AbortableRenderInfoPtr abortInfo = _abortInfo;
        const std::shared_ptr<std::atomic<bool>> reached = _reached;
        AbortPollHook::setForTesting([abortInfo, reached](const char* loop) {
            if (std::strcmp(loop, "LensMapFileRows") == 0) {
                *reached = true;
                abortInfo->setAborted();
            }
        });
    }

    ~AbortInMapRead()
    {
        AbortPollHook::setForTesting(AbortPollHook::Callback());
    }

    AbortInMapRead(const AbortInMapRead&) = delete;
    AbortInMapRead& operator=(const AbortInMapRead&) = delete;

    const AbortableRenderInfoPtr& abortInfo() const
    {
        return _abortInfo;
    }

    // Whether a map file read was started, and so aborted.
    bool reached() const
    {
        return *_reached;
    }

private:
    AbortableRenderInfoPtr _abortInfo;
    std::shared_ptr<std::atomic<bool>> _reached;
};

// Renders node's RGBA over window as the viewer does, under abortInfo and bypassing the cache.
inline EffectInstance::RenderRoIRetCode
renderAbortable(const NodePtr& node,
                double time,
                const RectI& window,
                const AbortableRenderInfoPtr& abortInfo)
{
    ParallelRenderArgsSetter frameArgs(time,
                                       ViewIdx(0),
                                       true /*isRenderUserInteraction*/,
                                       false /*isSequential*/,
                                       abortInfo,
                                       node,
                                       0 /*textureIndex*/,
                                       node->getApp()->getTimeLine().get(),
                                       NodePtr(),
                                       false /*isAnalysis*/,
                                       false /*draftMode*/,
                                       RenderStatsPtr());
    const EffectInstancePtr effect = node->getEffectInstance();
    const RectD canonicalWindow = window.toCanonical_noClipping(0, effect->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
    FrameRequestMap request;

    if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0, canonicalWindow, node, request) == eStatusFailed) {
        return abortInfo->isAborted() ? EffectInstance::eRenderRoIRetCodeAborted : EffectInstance::eRenderRoIRetCodeFailed;
    }
    frameArgs.updateNodesRequest(request);
    EffectInstance::RenderRoIArgs args(time,
                                       RenderScale::identity,
                                       0 /*mipmapLevel*/,
                                       ViewIdx(0),
                                       true /*byPassCache*/,
                                       window,
                                       RectD(),
                                       std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()),
                                       eImageBitDepthFloat,
                                       false /*calledFromGetImage*/,
                                       0 /*caller*/,
                                       eStorageModeRAM,
                                       time);
    std::map<ImageLayerDesc, ImagePtr> planes;
    try {
        return effect->renderRoI(args, &planes);
    } catch (const std::exception&) {
        return EffectInstance::eRenderRoIRetCodeFailed;
    }
}
} // namespace LensMapTest

NATRON_NAMESPACE_EXIT

#endif // Tests_LensMapTestUtils_h
