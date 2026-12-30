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

#include "ViewerProcessInput.h"

#include <algorithm>

#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/Format.h"
#include "Engine/Image.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Loop/LoopFold.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/ViewerProcess.h"

NATRON_NAMESPACE_ENTER

ViewerProcessInput::ViewerProcessInput(NodePtr node)
    : NativeEffectBase(node)
{
}

bool
ViewerProcessInput::isViewerProcessInput(const NodePtr& node)
{
    return node && bool(std::dynamic_pointer_cast<ViewerProcessInput>(node->getEffectInstance()));
}

NodePtr
ViewerProcessInput::resolveInput(const RenderContextPtr& context,
                                 double* gain) const
{
    *gain = 1.;
    NodePtr input = ViewerProcess::inputOf(getApp(), context, gain);
    // Its own group's output, or anything inside the group, would render this node again.
    if (input && ViewerProcess::isInsideGroupOf(input, getNode())) {
        return NodePtr();
    }
    if (input && !input->getEffectInstance()) {
        return NodePtr();
    }

    return input;
}

Route
ViewerProcessInput::route(double /*time*/,
                          ViewIdx /*view*/)
{
    return Route::none();
}

RenderContextReadSet
ViewerProcessInput::getExtraContextReads() const
{
    RenderContextReadSet reads;

    reads.setReadsAll();

    return reads;
}

StatusEnum
ViewerProcessInput::getPreferredMetadataAt(double time,
                                           ViewIdx view,
                                           NodeMetadata& metadata)
{
    double gain = 1.;
    const NodePtr input = resolveInput(getCurrentRenderContext(), &gain);

    metadata.setBitDepth(-1, eImageBitDepthFloat);
    if (!input) {
        metadata.setOutputFormatFromProject(true);
        metadata.setIsFrameVarying(false);

        return eStatusOK;
    }
    const NodeMetadataConstPtr upstream = input->getEffectInstance()->getMetadata(time, view);
    if (!upstream) {
        return eStatusOK;
    }
    metadata.setOutputFrameRate(upstream->getOutputFrameRate());
    metadata.setOutputFielding(upstream->getOutputFielding());
    metadata.setIsContinuous(upstream->getIsContinuous());
    metadata.setIsFrameVarying(upstream->getIsFrameVarying());
    metadata.setPixelAspectRatio(-1, upstream->getPixelAspectRatio(-1));
    metadata.setNComps(-1, upstream->getNComps(-1));
    metadata.setComponentsType(-1, upstream->getComponentsType(-1));
    metadata.setOutputFormat(upstream->getOutputFormat());
    metadata.setOutputFormatFromProject(upstream->isOutputFormatFromProject());

    return eStatusOK;
}

ImageMetadata
ViewerProcessInput::deriveOutputMetadata(double time,
                                         ViewIdx view)
{
    double gain = 1.;
    const NodePtr input = resolveInput(getCurrentRenderContext(), &gain);

    return input ? getInputEffectMetadata(input->getEffectInstance(), time, view) : ImageMetadata();
}

void
ViewerProcessInput::getContextNodeRequests(double time,
                                           ViewIdx view,
                                           const RenderContextPtr& context,
                                           const RectD& roi,
                                           std::vector<ContextNodeRequest>* requests) const
{
    double gain = 1.;
    const NodePtr input = resolveInput(context, &gain);

    if (!input) {
        return;
    }
    ContextNodeRequest request;
    request.node = input;
    request.context = context;
    request.time = time;
    request.view = view;
    request.roi = roi;
    request.afterConsumers = false;
    {
        ActionContextScope actions(true, context);
        NodeMetadataConstPtr metadata = input->getEffectInstance()->getRenderMetadata(time, view);
        if (metadata) {
            ImageLayerDesc layer, pairedLayer;
            getLayersFromMetadata(*metadata, -1, &layer, &pairedLayer);
            if (layer.getNumComponents() > 0) {
                request.comps.push_back(layer);
            }
        }
    }
    requests->push_back(request);
}

StatusEnum
ViewerProcessInput::getRegionOfDefinition(U64 /*hash*/,
                                          double time,
                                          const RenderScale& scale,
                                          ViewIdx view,
                                          RectD* rod)
{
    const RenderContextPtr context = getCurrentRenderContext();
    double gain = 1.;
    const NodePtr input = resolveInput(context, &gain);

    if (!input) {
        Format format;
        getApp()->getProject()->getProjectDefaultFormat(&format);
        *rod = format.toCanonicalFormat();

        return eStatusOK;
    }
    const EffectInstancePtr effect = input->getEffectInstance();
    ActionContextScope actions(true, context);
    bool isProjectFormat = false;

    return effect->getRegionOfDefinition_public(effect->getRenderHash(), time, scale, view, rod, &isProjectFormat);
}

StatusEnum
ViewerProcessInput::render(const RenderActionArgs& args)
{
    const RenderContextPtr context = getCurrentRenderContext();
    double gain = 1.;
    const NodePtr input = resolveInput(context, &gain);

    if (!input) {
        for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
            if (it->second) {
                it->second->fillZero(args.roi);
            }
        }
        refreshInputMessage(tr("No viewer names the image this node outputs: it outputs black. It outputs a viewer's input "
                               "only inside the group the viewer uses as its Viewer Process.")
                                .toStdString());

        return eStatusOK;
    }
    refreshInputMessage(std::string());

    const EffectInstancePtr effect = input->getEffectInstance();
    const unsigned int mipmapLevel = args.mappedScale.toMipmapLevel();
    ImageLayerDesc layer, pairedLayer;
    {
        ActionContextScope actions(true, context);
        NodeMetadataConstPtr metadata = effect->getRenderMetadata(args.time, args.view);
        if (metadata) {
            getLayersFromMetadata(*metadata, -1, &layer, &pairedLayer);
        }
    }
    if ((layer.getNumComponents() == 0) && !args.outputLayers.empty()) {
        layer = args.outputLayers.front().first;
    }
    ImagePtr src;
    {
        InputContextScope scope(this, context);
        InputContextArgs inputContext(this, effect, -1, args.time, args.view);
        RenderRoIArgs inputArgs(args.time,
                                args.mappedScale,
                                mipmapLevel,
                                args.view,
                                args.byPassCache,
                                args.roi,
                                RectD(),
                                std::list<ImageLayerDesc>(1, layer),
                                eImageBitDepthFloat,
                                false,
                                this,
                                eStorageModeRAM,
                                args.time);
        std::map<ImageLayerDesc, ImagePtr> images;
        const RenderRoIRetCode code = renderInputOrTakeFromStore(effect, -1, &inputArgs, &images, this, &inputContext);
        // The engine drops the tiles of a render that is itself aborted, but not those of one whose input alone
        // gave up, which would leave dst unwritten under this node's key.
        if (code == eRenderRoIRetCodeAborted) {
            return aborted() ? eStatusOK : eStatusFailed;
        }
        if (code == eRenderRoIRetCodeFailed) {
            return eStatusFailed;
        }
        if (!images.empty()) {
            src = images.begin()->second;
        }
    }

    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        const ImagePtr& dst = it->second;
        if (!dst) {
            return eStatusFailed;
        }
        const RectI covered = src ? args.roi.intersect(src->getBounds()) : RectI();
        if (covered != args.roi) {
            dst->fillZero(args.roi);
        }
        if (covered.isNull()) {
            continue;
        }
        if ((src->getComponents() == dst->getComponents()) && (src->getBitDepth() == dst->getBitDepth())) {
            dst->pasteFrom(*src, covered, false);
        } else {
            const int srcComps = (int)src->getComponentsCount();
            src->convertToFormat(covered, (srcComps == 4) ? 3 : ((srcComps == 1) ? 0 : -1), false, dst.get());
        }
        if ((gain == 1.) || (dst->getBitDepth() != eImageBitDepthFloat)) {
            continue;
        }
        // As the viewer applies its gain: to colour, never to alpha.
        const int nComps = (int)dst->getComponentsCount();
        const int scaled = (nComps == 4) ? 3 : nComps;
        const float fGain = (float)gain;
        Image::WriteAccess access = dst->getWriteRights();
        for (int y = covered.y1; y < covered.y2; ++y) {
            float* pix = reinterpret_cast<float*>(access.pixelAt(covered.x1, y));
            if (!pix) {
                continue;
            }
            for (int x = covered.x1; x < covered.x2; ++x, pix += nComps) {
                for (int c = 0; c < scaled; ++c) {
                    pix[c] *= fGain;
                }
            }
        }
    }

    return eStatusOK;
} // ViewerProcessInput::render

bool
ViewerProcessInput::canRenderOnGpu(const GpuQuery& query) const
{
    if ((query.bitDepth != eImageBitDepthFloat) || query.hasMask || (query.mix != 1.) || query.hasConcatenatedInput) {
        return false;
    }
    if ((query.nComps < 1) || (query.nComps > 4) || (query.plane.getNumComponents() != query.nComps)) {
        return false;
    }
    double gain = 1.;
    const NodePtr input = resolveInput(getCurrentRenderContext(), &gain);

    return input && (gain == 1.);
}

bool
ViewerProcessInput::getGpuInputLayer(int inputNb,
                                     const ImageLayerDesc& plane,
                                     double /*time*/,
                                     ViewIdx /*view*/,
                                     ImageLayerDesc* layer) const
{
    if (inputNb != FrameViewRequest::TaskEdge::kContextRequestInputNb) {
        return false;
    }
    *layer = plane;

    return true;
}

bool
ViewerProcessInput::readsGpuInput(int inputNb,
                                  const ImageLayerDesc& /*plane*/,
                                  double /*time*/,
                                  ViewIdx /*view*/) const
{
    return inputNb == FrameViewRequest::TaskEdge::kContextRequestInputNb;
}

StatusEnum
ViewerProcessInput::renderGpu(const GpuRenderArgs& args)
{
    if (!canRenderOnGpu(args.query)) {
        return eStatusFailed;
    }
    const GpuImageView* source = nullptr;
    for (const GpuContextInput& input : args.contextInputs) {
        if (input.view.buffer) {
            source = &input.view;
            break;
        }
    }
    if (!source || (source->nComps != args.query.nComps)) {
        return eStatusFailed;
    }
    if (!LoopFold::recordGpu(std::nullopt, args, nullptr, source, -1, 0)) {
        return eStatusFailed;
    }
    refreshInputMessage(std::string());

    return eStatusOK;
}

void
ViewerProcessInput::refreshInputMessage(const std::string& message)
{
    QMutexLocker locker(&_messageMutex);

    refreshLoopMessage(getNode(), eMessageTypeWarning, message, &_messagePosted);
}

NATRON_NAMESPACE_EXIT
