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

#include "NodeColorSampler.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <exception>
#include <list>
#include <map>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RenderContext.h"
#include "Engine/RenderScale.h"
#include "Engine/TLSHolder.h"
#include "Engine/ThreadPool.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

namespace {

template <typename PIX, int maxValue>
void
accumulate(const Image& image,
           const RectI& rect,
           const std::vector<int>& sourceIndex,
           const int slot[4],
           double sums[4])
{
    Image::ReadAccess access(&image);

    for (int y = rect.y1; y < rect.y2; ++y) {
        for (int x = rect.x1; x < rect.x2; ++x) {
            const PIX* pix = reinterpret_cast<const PIX*>(access.pixelAt(x, y));
            if (!pix) {
                continue;
            }
            for (std::size_t c = 0; c < sourceIndex.size(); ++c) {
                if (sourceIndex[c] >= 0) {
                    sums[slot[c]] += pix[sourceIndex[c]] * (1. / maxValue);
                }
            }
        }
    }
}

bool
isMainThread()
{
    QCoreApplication* app = QCoreApplication::instance();

    return app && (QThread::currentThread() == app->thread());
}

bool
renderLayer(const NodePtr& node,
            const AbortableRenderInfoPtr& abortInfo,
            double time,
            ViewIdx view,
            unsigned int mipmapLevel,
            const RectI& pixelRect,
            const ImageLayerDesc& layer,
            const RectI* window,
            bool emptyIsResult,
            const RenderContextPtr& context,
            RectI* roi,
            ImagePtr* image)
{
    EffectInstancePtr effect = node->getEffectInstance();
    ParallelRenderArgsSetter frameRenderArgs(time,
                                             view,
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

    // The node answers its actions, and renders, under its own part of context: none when it reads
    // nothing context sets, which keeps the render and its cache entries those of the empty context.
    const U64 rootKey = restrictContextToNode(context, node, nullptr);
    ActionContextScope rootActions(rootKey != 0, context);

    const RenderScale scale = RenderScale::fromMipmapLevel(mipmapLevel);
    RectD rod;
    bool isProjectFormat = false;
    // The hash and layout the args snapshotted, so an edit made while sampling cannot pair one
    // state's region with another's layout.
    if (effect->getRegionOfDefinition_public(effect->getRenderHash(), time, scale, view, &rod, &isProjectFormat) == eStatusFailed) {
        return false;
    }
    const NodeMetadataConstPtr renderMetadata = effect->getRenderMetadata(time, view);
    const double par = renderMetadata->getPixelAspectRatio(-1);
    if (window) {
        // Clipped in canonical coordinates first, so an infinite side never reaches pixel ints.
        const RectD clipped = rod.intersect(Format(*window, par).toCanonicalFormat());
        *roi = clipped.isNull() ? RectI() : clipped.toPixelEnclosing(mipmapLevel, par).intersect(*window);
        if (roi->isNull()) {
            // Nothing of the image inside the window: a valid, empty result.
            image->reset();

            return true;
        }
    } else {
        *roi = pixelRect.intersect(rod.toPixelEnclosing(mipmapLevel, par));
    }
    if (roi->isNull()) {
        image->reset();

        return emptyIsResult;
    }

    FrameRequestMap request;
    if (EffectInstance::computeRequestPass(time, view, mipmapLevel, roi->toCanonical(mipmapLevel, par, rod), node, request, (rootKey != 0) ? context : RenderContextPtr()) == eStatusFailed) {
        return false;
    }
    frameRenderArgs.updateNodesRequest(request);
    ContextFrameArgsScope rootArgs;
    if (rootKey != 0) {
        const ParallelRenderArgsPtr planned = request.getContextArgs(NodeCtxKey(node, rootKey));
        if (!planned) {
            return false;
        }
        rootArgs.install(effect, planned);
    }

    // The viewer renders at the effect's own depth, so asking for the same depth finds its image.
    ImageBitDepthEnum depth = renderMetadata->getBitDepth(-1);
    if ((depth != eImageBitDepthByte) && (depth != eImageBitDepthShort)) {
        depth = eImageBitDepthFloat;
    }

    std::list<ImageLayerDesc> components;
    components.push_back(layer);
    EffectInstance::RenderRoIArgs args(time,
                                       scale,
                                       mipmapLevel,
                                       view,
                                       false /*byPassCache*/,
                                       *roi,
                                       rod,
                                       components,
                                       depth,
                                       false /*calledFromGetImage*/,
                                       0 /*caller*/,
                                       eStorageModeRAM,
                                       time);
    std::map<ImageLayerDesc, ImagePtr> layers;
    try {
        if (effect->renderRoI(args, &layers) != EffectInstance::eRenderRoIRetCodeOk) {
            return false;
        }
        if (layers.empty()) {
            // renderRoI succeeds with no image when there is nothing to draw, a plane the node
            // neither produces nor passes through among them: transparent black, not a failure.
            image->reset();

            return emptyIsResult && !abortInfo->isAborted();
        }
    } catch (const std::exception&) {
        // A top-level render that fails throws rather than returning a code.
        return false;
    }
    *image = layers.begin()->second;

    return bool(*image);
} // renderLayer

} // namespace

namespace {
ImagePtr
renderNodeImageImpl(const NodePtr& node,
                    double time,
                    ViewIdx view,
                    unsigned int mipmapLevel,
                    const RectI& pixelRect,
                    const ImageLayerDesc& layer,
                    const RectI* window,
                    const RenderContextPtr& context,
                    RectI* renderedRect,
                    const AbortableRenderInfoPtr& abortInfoArg,
                    bool emptyIsResult,
                    bool* rendered)
{
    *rendered = false;
    if (!node || !node->getEffectInstance() || !node->isActivated() || node->isNodeDisabled(time) || (!window && pixelRect.isNull())) {
        return ImagePtr();
    }
    if (node->hasMandatoryInputDisconnected()) {
        return ImagePtr();
    }
    switch (node->getEffectiveOutputDataKind()) {
    case eDataKindDeep:
    // Raw values are camera-native, per-photosite on a mosaic: no RGBA reading of them means anything.
    case eDataKindRaw:
    case eDataKindGeometry:
    case eDataKindNetwork:
        return ImagePtr();
    case eDataKindImage:
    case eDataKindScene:
    case eDataKindPolymorphic:
        break;
    }

    AbortableRenderInfoPtr abortInfo = abortInfoArg ? abortInfoArg : AbortableRenderInfo::create(false, 0);
    AbortableThread* isAbortable = dynamic_cast<AbortableThread*>(QThread::currentThread());
    if (isAbortable) {
        isAbortable->setAbortInfo(true /*isRenderUserInteraction*/, abortInfo, node->getEffectInstance());
    }

    RectI roi;
    ImagePtr image;
    *rendered = renderLayer(node, abortInfo, time, view, mipmapLevel, pixelRect, layer, window, emptyIsResult, context, &roi, &image);

    // The main thread's TLS also holds the state of whatever action is running on it, so only a
    // worker thread, which owns nothing else, is cleaned up as the tracker does.
    if (!isMainThread()) {
        appPTR->getAppTLS()->cleanupTLSForThread();
    }

    if (!*rendered) {
        return ImagePtr();
    }
    if (renderedRect) {
        *renderedRect = roi;
    }

    return image;
} // renderNodeImageImpl
} // namespace

ImagePtr
renderNodeImage(const NodePtr& node,
                double time,
                ViewIdx view,
                unsigned int mipmapLevel,
                const RectI& pixelRect,
                const ImageLayerDesc& layer,
                RectI* renderedRect,
                const AbortableRenderInfoPtr& abortInfo)
{
    bool rendered;

    return renderNodeImageImpl(node, time, view, mipmapLevel, pixelRect, layer, nullptr, RenderContextPtr(), renderedRect, abortInfo, false, &rendered);
}

bool
renderNodeImageIfAny(const NodePtr& node,
                     double time,
                     ViewIdx view,
                     unsigned int mipmapLevel,
                     const RectI& pixelRect,
                     const ImageLayerDesc& layer,
                     ImagePtr* image,
                     RectI* renderedRect,
                     const AbortableRenderInfoPtr& abortInfo)
{
    bool rendered;

    *image = renderNodeImageImpl(node, time, view, mipmapLevel, pixelRect, layer, nullptr, RenderContextPtr(), renderedRect, abortInfo, true, &rendered);
    if (rendered && !*image && renderedRect) {
        *renderedRect = RectI();
    }

    return rendered;
}

NodePtr
resolveDisabledNode(const NodePtr& node,
                    double time)
{
    NodePtr resolved = node;

    while (resolved && resolved->isNodeDisabled(time)) {
        resolved = resolved->getDisabledInputNode();
    }

    return resolved;
}

bool
getNodeImageWindow(const NodePtr& node,
                   double time,
                   ViewIdx view,
                   RectI* format,
                   RectI* window,
                   double* pixelAspectRatio)
{
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

    if (!effect || !node->isActivated()) {
        return false;
    }
    const NodeMetadataConstPtr metadata = effect->getRenderMetadata(time, view);
    if (!metadata) {
        return false;
    }
    RectI outputFormat = metadata->getOutputFormat();
    if (outputFormat.isNull()) {
        Format projectFormat;
        node->getApp()->getProject()->getProjectDefaultFormat(&projectFormat);
        outputFormat = projectFormat;
    }
    if (outputFormat.isNull()) {
        return false;
    }
    *format = outputFormat;
    *window = outputFormat;
    if (pixelAspectRatio) {
        *pixelAspectRatio = metadata->getPixelAspectRatio(-1);
    }

    RectD rod;
    if (effect->getRegionOfDefinition_public(effect->getRenderHash(), time, RenderScale::identity, view, &rod, nullptr) == eStatusFailed) {
        // An empty region of definition: the format alone, all transparent black.
        return true;
    }
    if (rod.isInfinite() || rod.isNull()) {
        // The region of definition normally comes back with an infinite side already clipped; one
        // that is not has no pixels to allocate, so the texture is the format, as in the viewer.
        return true;
    }
    window->merge(rod.toPixelEnclosing(0, metadata->getPixelAspectRatio(-1)));

    return true;
} // getNodeImageWindow

bool
renderNodeImageOverWindow(const NodePtr& node,
                          double time,
                          ViewIdx view,
                          const ImageLayerDesc& layer,
                          const RectI& window,
                          ImagePtr* image,
                          RectI* renderedRect,
                          const RenderContextPtr& context,
                          const AbortableRenderInfoPtr& abortInfo)
{
    bool rendered;

    *image = renderNodeImageImpl(node, time, view, 0, RectI(), layer, &window, context, renderedRect, abortInfo, false, &rendered);

    return rendered;
}

bool
sampleNodeColor(const NodePtr& node,
                double time,
                ViewIdx view,
                unsigned int mipmapLevel,
                const RectI& pixelRect,
                const ImageLayerDesc& layer,
                float rgba[4],
                const AbortableRenderInfoPtr& abortInfo,
                const RenderContextPtr& context)
{
    RectI roi;
    bool rendered;
    const ImagePtr image = renderNodeImageImpl(node, time, view, mipmapLevel, pixelRect, layer, nullptr, context, &roi, abortInfo, false, &rendered);
    if (!image) {
        return false;
    }
    const RectI rect = roi.intersect(image->getBounds());
    if (rect.isNull()) {
        return false;
    }

    const std::vector<std::string>& wanted = layer.getChannels();
    const std::vector<std::string>& present = image->getComponents().getChannels();
    const std::size_t nComps = std::min<std::size_t>(present.size(), image->getComponentsCount());
    std::vector<int> sourceIndex(std::min<std::size_t>(wanted.size(), 4), -1);
    int slot[4] = { 0, 1, 2, 3 };
    bool hasAlpha = false;
    for (std::size_t c = 0; c < sourceIndex.size(); ++c) {
        if (wanted[c] == "A") {
            slot[c] = 3;
        }
        for (std::size_t i = 0; i < nComps; ++i) {
            if (present[i] == wanted[c]) {
                sourceIndex[c] = (int)i;
                break;
            }
        }
        if ((slot[c] == 3) && (sourceIndex[c] >= 0)) {
            hasAlpha = true;
        }
    }

    double sums[4] = { 0., 0., 0., 0. };
    switch (image->getBitDepth()) {
    case eImageBitDepthByte:
        accumulate<unsigned char, 255>(*image, rect, sourceIndex, slot, sums);
        break;
    case eImageBitDepthShort:
        accumulate<unsigned short, 65535>(*image, rect, sourceIndex, slot, sums);
        break;
    case eImageBitDepthFloat:
        accumulate<float, 1>(*image, rect, sourceIndex, slot, sums);
        break;
    default:
        return false;
    }

    const double area = (double)rect.width() * rect.height();
    for (int i = 0; i < 4; ++i) {
        rgba[i] = (float)(sums[i] / area);
    }
    if (!hasAlpha) {
        rgba[3] = 1.f;
    }

    return true;
} // sampleNodeColor

std::optional<std::array<float, 4>>
sampleNodeInputAt(const NodePtr& node,
                  int inputNb,
                  double time,
                  ViewIdx view,
                  double x,
                  double y,
                  const ImageLayerDesc& layer,
                  const AbortableRenderInfoPtr& abortInfo)
{
    if (!node || !std::isfinite(x) || !std::isfinite(y)) {
        return std::nullopt;
    }
    const NodePtr input = node->getInput(inputNb);
    if (!input || !input->getEffectInstance()) {
        return std::nullopt;
    }
    const EffectInstancePtr effective = input->getEffectInstance()->getNearestNonDisabled(time);
    if (!effective) {
        return std::nullopt;
    }
    const NodeMetadataConstPtr metadata = effective->getRenderMetadata(time, view);
    double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    if (!(par > 0.)) {
        par = 1.;
    }
    const double px = std::floor(x / par);
    const double py = std::floor(y);
    if ((px < INT_MIN + 1.) || (px > INT_MAX - 1.) || (py < INT_MIN + 1.) || (py > INT_MAX - 1.)) {
        return std::nullopt;
    }
    const RectI pixel((int)px, (int)py, (int)px + 1, (int)py + 1);
    std::array<float, 4> rgba;
    if (!sampleNodeColor(effective->getNode(), time, view, 0, pixel, layer, rgba.data(), abortInfo)) {
        return std::nullopt;
    }

    return rgba;
}

bool
sampleNodeDeepInputAt(const NodePtr& node,
                      int inputNb,
                      double time,
                      ViewIdx view,
                      double x,
                      double y,
                      std::vector<std::string>* channelNames,
                      std::vector<DeepSample>* samples,
                      const AbortableRenderInfoPtr& abortInfoArg)
{
    assert(channelNames && samples);
    if (!node || !std::isfinite(x) || !std::isfinite(y)) {
        return false;
    }
    const NodePtr input = node->getInput(inputNb);
    if (!input || !input->getEffectInstance()) {
        return false;
    }
    const EffectInstancePtr effect = input->getEffectInstance()->getNearestNonDisabled(time);
    if (!effect) {
        return false;
    }
    const NodePtr effectNode = effect->getNode();
    if (!effectNode || !effectNode->isActivated() || effectNode->hasMandatoryInputDisconnected() || (effectNode->getEffectiveOutputDataKind() != eDataKindDeep)) {
        return false;
    }
    const NodeMetadataConstPtr metadata = effect->getRenderMetadata(time, view);
    double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    if (!(par > 0.)) {
        par = 1.;
    }
    const double px = std::floor(x / par);
    const double py = std::floor(y);
    if ((px < INT_MIN + 1.) || (px > INT_MAX - 1.) || (py < INT_MIN + 1.) || (py > INT_MAX - 1.)) {
        return false;
    }
    const RectI pixel((int)px, (int)py, (int)px + 1, (int)py + 1);

    AbortableRenderInfoPtr abortInfo = abortInfoArg ? abortInfoArg : AbortableRenderInfo::create(false, 0);
    AbortableThread* isAbortable = dynamic_cast<AbortableThread*>(QThread::currentThread());
    if (isAbortable) {
        isAbortable->setAbortInfo(true /*isRenderUserInteraction*/, abortInfo, effect);
    }

    bool found = false;
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 view,
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 effectNode,
                                                 0 /*textureIndex*/,
                                                 effectNode->getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        EffectInstance::RenderDeepRoIArgs args(time,
                                               RenderScale::identity,
                                               0 /*mipmapLevel*/,
                                               view,
                                               false /*byPassCache*/,
                                               pixel,
                                               RectD(),
                                               0 /*caller*/,
                                               time);
        DeepImagePtr image;
        if ((effect->renderDeepRoI(args, &image) == EffectInstance::eRenderRoIRetCodeOk) && image) {
            channelNames->clear();
            samples->clear();
            found = DeepFlatten::getSamplesAtPixel(*image, pixel.x1, pixel.y1, channelNames, samples);
        }
    }

    // As renderNodeImageImpl(): only a worker thread's TLS is cleaned up.
    if (!isMainThread()) {
        appPTR->getAppTLS()->cleanupTLSForThread();
    }

    return found;
} // sampleNodeDeepInputAt

NATRON_NAMESPACE_EXIT
