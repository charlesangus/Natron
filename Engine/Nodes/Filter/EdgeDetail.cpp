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

#include "EdgeDetail.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <utility>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/BlurKernels.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kNPlanes = 4;
const int kColourPlanes = 3;
const int kAlphaPlane = 3;

// The size Blur's FIR Gaussian takes is 2.4 standard deviations.
const double kBlurSizePerSigma = 2.4;

// Sizes past any image, so that the conversions to int stay defined.
const double kMaxSizePixels = (double)(1 << 24);

using EdgePushFill::straightColour;

// The detail to add, a red, a green then a blue plane over extent, rows from the bottom.
using DetailPlanes = std::shared_ptr<const std::vector<float>>;

// Each colour channel straight plus its detail, premultiplied again with premultiplyOutput; the
// alpha is the source's. Without detail, or unless the four channels are processed, the source
// passes through.
std::function<PassRowFn(const PassScratch&)>
detailWorker(bool sourcePremultiplied,
             bool premultiplyOutput,
             const DetailPlanes& detail,
             const RectI& extent)
{
    return [sourcePremultiplied, premultiplyOutput, detail, extent](const PassScratch& scratch) -> PassRowFn {
        return [&scratch, sourcePremultiplied, premultiplyOutput, detail, extent](int row) {
            if ((scratch.nPlanes != kNPlanes) || !detail || detail->empty()) {
                return;
            }
            const int y = scratch.rect.y1 + row;
            const int x1 = std::max(scratch.rect.x1, extent.x1);
            const int x2 = std::min(scratch.rect.x2, extent.x2);
            if ((y < extent.y1) || (y >= extent.y2) || (x1 >= x2)) {
                return;
            }
            const std::size_t extentPixels = (std::size_t)extent.width() * (std::size_t)extent.height();
            const std::size_t offset = (std::size_t)row * scratch.width + (std::size_t)(x1 - scratch.rect.x1);
            const std::size_t at = (std::size_t)(y - extent.y1) * extent.width() + (std::size_t)(x1 - extent.x1);
            const int n = x2 - x1;
            const float* alpha = scratch.plane(0, kAlphaPlane) + offset;

            for (int p = 0; p < kColourPlanes; ++p) {
                float* colour = scratch.plane(0, p) + offset;
                const float* add = detail->data() + (std::size_t)p * extentPixels + at;
                for (int i = 0; i < n; ++i) {
                    const float v = straightColour(colour[i], alpha[i], sourcePremultiplied) + add[i];
                    colour[i] = premultiplyOutput ? (v * alpha[i]) : v;
                }
            }
        };
    };
}

PassList
detailPasses(const EdgeDetailParams& params,
             const DetailPlanes& detail = DetailPlanes(),
             const RectI& extent = RectI(0, 0, 0, 0))
{
    PassList list;
    // Past the source its colour and alpha are 0, and the scratch is the window within the region
    // of definition, the source's.
    list.edgeMode = EdgeMode::Black;
    list.clipToRegion = true;
    list.scratchSlots = 1;
    list.resultSlot = 0;
    list.passes.push_back(Pass::point(false /*perPlane*/, detailWorker(params.sourcePremultiplied, params.premultiplyOutput, detail, extent)));

    return list;
}

int
grownCoord(int v,
           int by)
{
    return (int)std::min<int64_t>(std::max<int64_t>((int64_t)v + (int64_t)by, INT_MIN), INT_MAX);
}

RectI
grownRect(const RectI& r,
          int byX,
          int byY)
{
    return RectI(grownCoord(r.x1, -byX), grownCoord(r.y1, -byY), grownCoord(r.x2, byX), grownCoord(r.y2, byY));
}

bool
readsMaskInput(EdgeDetailMaskSource source)
{
    return (source == EdgeDetailMaskSource::MaskAlpha) || (source == EdgeDetailMaskSource::MaskLuminance);
}

// The straight colour of the Original over domain minus its FIR Gaussian, which repeats the
// domain's edge past it: the domain is the window grown by the radius, cut to the Original's
// region, so only that region's own edge is ever repeated, whatever the tiling.
bool
highPass(const ImagePtr& original,
         const RectI& domain,
         bool originalPremultiplied,
         const EdgeDetailGeometry& g,
         int nThreads,
         RenderCancellation& cancel,
         std::vector<float>* detail)
{
    std::vector<float> planes;
    if (!EdgePushFill::readSourcePlanes(original, domain, nThreads, cancel, &planes)) {
        return false;
    }
    const int width = domain.width();
    const int height = domain.height();
    const std::size_t n = (std::size_t)width * (std::size_t)height;
    const float* alpha = planes.data() + (std::size_t)kAlphaPlane * n;

    if (!EdgeFillKit::forEachRow(height, (std::size_t)width, nThreads, cancel, [&](int row) {
            const std::size_t first = (std::size_t)row * width;
            for (int p = 0; p < kColourPlanes; ++p) {
                float* colour = planes.data() + (std::size_t)p * n + first;
                for (int i = 0; i < width; ++i) {
                    colour[i] = straightColour(colour[i], alpha[first + i], originalPremultiplied);
                }
            }
        })) {
        return false;
    }

    detail->assign(planes.begin(), planes.begin() + (std::ptrdiff_t)(n * kColourPlanes));
    std::vector<float> blurred(planes.begin(), planes.begin() + (std::ptrdiff_t)(n * kColourPlanes));
    if (g.radiusX > 0) {
        const BlurKernels::LineFilter filterX = BlurKernels::LineFilter::firGaussian(g.sigmaX, 0, EdgeMode::Stretch);
        if (!EdgeFillKit::forEachRow(height * kColourPlanes, (std::size_t)width, nThreads, cancel, [&](int line) {
                BlurKernels::LineScratch scratch;
                filterX.apply(blurred.data() + (std::size_t)line * width, width, 1, scratch);
            })) {
            return false;
        }
    }
    if (g.radiusY > 0) {
        const BlurKernels::LineFilter filterY = BlurKernels::LineFilter::firGaussian(g.sigmaY, 0, EdgeMode::Stretch);
        const int block = BlurKernels::LineFilter::kColumnBlock;
        const int nBlocks = (width + block - 1) / block;
        if (!EdgeFillKit::forEachRow(nBlocks * kColourPlanes, (std::size_t)height * block, nThreads, cancel, [&](int line) {
                const int p = line / nBlocks;
                const int c0 = (line % nBlocks) * block;
                BlurKernels::LineScratch scratch;
                filterY.applyColumns(blurred.data() + (std::size_t)p * n + c0, height, width, std::min(block, width - c0), scratch);
            })) {
            return false;
        }
    }

    for (std::size_t i = 0; i < detail->size(); ++i) {
        (*detail)[i] -= blurred[i];
    }

    return true;
} // highPass
} // anonymous namespace

void
EdgeDetailOp::createKnobs(KnobHolder* holder,
                          const KnobPagePtr& page)
{
    this->holder = holder;

    KnobDoublePtr amountKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Amount"));
    amountKnob->setName(kEdgeDetailParamAmount);
    amountKnob->setHintToolTip(EffectInstance::tr("How much of the Original's detail is added back: 1 restores it as it was, 0 leaves the Source unchanged."));
    amountKnob->setDisplayMinimum(0.);
    amountKnob->setDisplayMaximum(2.);
    amountKnob->setIncrement(0.01);
    amountKnob->setDecimals(2);
    amountKnob->setDefaultValue(1.);
    page->addKnob(amountKnob);
    amount = amountKnob;

    KnobDoublePtr sizeKnob = AppManager::createKnob<KnobDouble>(holder, EffectInstance::tr("Size"));
    sizeKnob->setName(kEdgeDetailParamSize);
    sizeKnob->setValueRole(eValueRoleSize);
    sizeKnob->setHintToolTip(EffectInstance::tr("The size, in pixels, of the Gaussian the Original is blurred with: the detail is what the blur removes. A larger Size restores coarser detail. The size follows the render scale."));
    sizeKnob->setSpatial(true);
    sizeKnob->setMinimum(0.);
    sizeKnob->setDisplayMinimum(0.);
    sizeKnob->setDisplayMaximum(20.);
    sizeKnob->setIncrement(0.1);
    sizeKnob->setDecimals(1);
    sizeKnob->setDefaultValue(2.);
    page->addKnob(sizeKnob);
    size = sizeKnob;

    KnobChoicePtr maskSourceKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Mask Source"));
    maskSourceKnob->setName(kEdgeDetailParamMaskSource);
    maskSourceKnob->setHintToolTip(EffectInstance::tr("Where the mask the detail is added under comes from."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kEdgeDetailMaskSourceSourceLayer, EffectInstance::tr("Source Layer").toStdString(),
                                       EffectInstance::tr("The Mask Layer channel of the Source. Without it, the Source passes through.").toStdString()));
        options.push_back(ChoiceOption(kEdgeDetailMaskSourceMaskAlpha, EffectInstance::tr("Mask Alpha").toStdString(),
                                       EffectInstance::tr("The alpha of the Mask input. Without it, the Source passes through.").toStdString()));
        options.push_back(ChoiceOption(kEdgeDetailMaskSourceMaskLuminance, EffectInstance::tr("Mask Luminance").toStdString(),
                                       EffectInstance::tr("The luminance of the Mask input. Without it, the Source passes through.").toStdString()));
        maskSourceKnob->populateChoices(options);
    }
    maskSourceKnob->setDefaultValue((int)EdgeDetailMaskSource::SourceLayer);
    page->addKnob(maskSourceKnob);
    maskSource = maskSourceKnob;

    KnobChannelSelectPtr maskLayerKnob = AppManager::createKnob<KnobChannelSelect>(holder, EffectInstance::tr("Mask Layer"));
    maskLayerKnob->setName(kEdgeDetailParamMaskLayer);
    maskLayerKnob->setAnimationEnabled(false);
    maskLayerKnob->setIsMetadataSlave(true);
    maskLayerKnob->setDefaultValue(maskLayerKnob->encode(kEdgeDetailDefaultMaskLayer));
    maskLayerKnob->setHintToolTip(EffectInstance::tr("The channel of the Source, in any of its layers, that holds the mask with Mask Source set to Source Layer: by default the edge mask an edge extension node writes. "
                                                     "A channel the Source does not have, or None, passes the Source through."));
    page->addKnob(maskLayerKnob);
    maskLayer = maskLayerKnob;

    KnobBoolPtr sourcePremultipliedKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Source Premultiplied"));
    sourcePremultipliedKnob->setName(kEdgeFillParamSourcePremultiplied);
    sourcePremultipliedKnob->setHintToolTip(EffectInstance::tr("Check it when the Source's colour is premultiplied by its alpha; it is then unpremultiplied before the detail is added."));
    sourcePremultipliedKnob->setDefaultValue(false);
    page->addKnob(sourcePremultipliedKnob);
    sourcePremultiplied = sourcePremultipliedKnob;

    KnobBoolPtr originalPremultipliedKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Original Premultiplied"));
    originalPremultipliedKnob->setName(kEdgeDetailParamOriginalPremultiplied);
    originalPremultipliedKnob->setHintToolTip(EffectInstance::tr("Check it when the Original's colour is premultiplied by its alpha; it is then unpremultiplied before its detail is measured."));
    originalPremultipliedKnob->setDefaultValue(false);
    page->addKnob(originalPremultipliedKnob);
    originalPremultiplied = originalPremultipliedKnob;

    KnobBoolPtr premultiplyOutputKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Premultiply Output"));
    premultiplyOutputKnob->setName(kEdgeFillParamPremultiplyOutput);
    premultiplyOutputKnob->setHintToolTip(EffectInstance::tr("Multiply the output colour, straight otherwise, by the Source's alpha."));
    premultiplyOutputKnob->setDefaultValue(false);
    page->addKnob(premultiplyOutputKnob);
    premultiplyOutput = premultiplyOutputKnob;
} // EdgeDetailOp::createKnobs

EdgeDetailOp::Params
EdgeDetailOp::bake(const KnobReader& reader) const
{
    Params params;

    params.amount = reader.value(amount);
    params.size = reader.value(size);
    const int source = reader.value(maskSource);
    params.maskSource = ((source >= (int)EdgeDetailMaskSource::SourceLayer) && (source <= (int)EdgeDetailMaskSource::MaskLuminance)) ? (EdgeDetailMaskSource)source : EdgeDetailMaskSource::SourceLayer;
    params.sourcePremultiplied = reader.value(sourcePremultiplied);
    params.originalPremultiplied = reader.value(originalPremultiplied);
    params.premultiplyOutput = reader.value(premultiplyOutput);
    params.time = reader.time();
    params.view = reader.view();

    return params;
}

bool
EdgeDetailOp::isIdentity(const Params& params,
                         const PassContext& /*context*/) const
{
    const EdgeDetail* node = dynamic_cast<const EdgeDetail*>(holder);

    return node ? node->restoresNothing(params) : (params.amount == 0.);
}

PassList
EdgeDetailOp::passes(const Params& params,
                     const PassContext& /*context*/) const
{
    return detailPasses(params);
}

EdgeDetailGeometry
EdgeDetailOp::geometry(const Params& params,
                       const PassContext& context)
{
    EdgeDetailGeometry g;
    const OfxPointD rs = context.scale.toOfxPointD();
    const double par = context.pixelAspectRatio;
    auto bounded = [](double v) {
        return (v > 0.) ? std::min(v, kMaxSizePixels) : 0.;
    };

    g.sigmaX = bounded(rs.x * (params.size / par)) / kBlurSizePerSigma;
    g.sigmaY = bounded(rs.y * params.size) / kBlurSizePerSigma;
    g.radiusX = BlurKernels::LineFilter::firGaussianRadius(g.sigmaX);
    g.radiusY = BlurKernels::LineFilter::firGaussianRadius(g.sigmaY);

    return g;
}

EdgeDetail::EdgeDetail(NodePtr node)
    : ImageNode<EdgeDetailOp>(node)
{
}

EdgeDetail::~EdgeDetail()
{
}

void
EdgeDetail::initializeKnobs()
{
    ImageNode<EdgeDetailOp>::initializeKnobs();
    NodePtr node = getNode();
    const KnobChannelSelectPtr maskLayer = op().maskLayer.lock();
    if (node && maskLayer) {
        node->declareLayerKnob(maskLayer, kEdgeDetailInputSource, LayerKnobSpec::eRoleInputBound);
    }
}

bool
EdgeDetail::resolveMaskLayer(double time,
                             ViewIdx view,
                             ImageLayerDesc* layer,
                             int* channel) const
{
    const KnobChannelSelectPtr knob = op().maskLayer.lock();
    if (!knob || knob->isNone() || !getInput(kEdgeDetailInputSource)) {
        return false;
    }
    std::list<ImageLayerDesc> present;
    // Listing the Source's layers does not change the node.
    const_cast<EdgeDetail*>(this)->getPresentLayers(time, view, kEdgeDetailInputSource, &present);

    return knob->resolve(present, layer, channel) && (*channel >= 0);
}

bool
EdgeDetail::restoresNothing(const EdgeDetailParams& params) const
{
    if ((params.amount == 0.) || !getInput(kEdgeDetailInputOriginal)) {
        return true;
    }
    if (readsMaskInput(params.maskSource)) {
        return !getInput(kEdgeDetailInputMask);
    }
    ImageLayerDesc layer;
    int channel = -1;

    return !resolveMaskLayer(params.time, params.view, &layer, &channel);
}

void
EdgeDetail::getRegionsOfInterest(double time,
                                 const RenderScale& scale,
                                 const RectD& outputRoD,
                                 const RectD& renderWindow,
                                 ViewIdx view,
                                 RoIMap* ret)
{
    ImageNode<EdgeDetailOp>::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    const EdgeDetailParams params = op().bake(KnobReader(time, view));
    if (restoresNothing(params)) {
        return;
    }
    const PassContext context = getPassContext(time, view, scale);
    const EdgeDetailGeometry g = EdgeDetailOp::geometry(params, context);
    const RectI window = PassExec::toPixelEnclosing(renderWindow, scale, context.pixelAspectRatio);

    std::vector<std::pair<EffectInstancePtr, RectD>> reads;
    reads.push_back(std::make_pair(getInput(kEdgeDetailInputOriginal), PassExec::toCanonical(grownRect(window, g.radiusX, g.radiusY), scale, context.pixelAspectRatio)));
    if (readsMaskInput(params.maskSource)) {
        reads.push_back(std::make_pair(getInput(kEdgeDetailInputMask), renderWindow));
    }
    for (const std::pair<EffectInstancePtr, RectD>& read : reads) {
        if (!read.first) {
            continue;
        }
        RoIMap::iterator found = ret->find(read.first);
        if (found != ret->end()) {
            found->second.merge(read.second);
        } else {
            (*ret)[read.first] = read.second;
        }
    }
}

void
EdgeDetail::addInputLayersNeeded(double time,
                                 ViewIdx view,
                                 const std::list<ImageLayerDesc>& producedPlanes,
                                 EffectInstance::ComponentsNeededMap* comps)
{
    ImageNode<EdgeDetailOp>::addInputLayersNeeded(time, view, producedPlanes, comps);

    const EdgeDetailParams params = op().bake(KnobReader(time, view));
    if (readsMaskInput(params.maskSource) || restoresNothing(params)) {
        return;
    }
    ImageLayerDesc layer;
    int channel = -1;
    if (!resolveMaskLayer(time, view, &layer, &channel)) {
        return;
    }
    std::list<ImageLayerDesc>& needed = (*comps)[kEdgeDetailInputSource];
    if (std::find(needed.begin(), needed.end(), layer) == needed.end()) {
        needed.push_back(layer);
    }
}

StatusEnum
EdgeDetail::renderOp(const RenderActionArgs& args,
                     const StagePlan& plan)
{
    const EdgeDetailParams params = op().bake(KnobReader(args.time, args.view));
    const PassList passThrough = detailPasses(params);
    RectI domain;
    if (!passScratchRect(*this, plan, passThrough, args.roi, args.time, args.mappedScale, args.view, &domain)) {
        return eStatusFailed;
    }

    bool fourChannels = false;
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        if (it->second && ((int)it->second->getComponentsCount() == kNPlanes) && ((int)PassExec::processedBitsForImage(it->first, kNPlanes, args.processChannels).count() == kNPlanes)) {
            fourChannels = true;
        }
    }
    RectI extent;
    const bool overlapsDomain = !PassExec::isEmptyRect(domain) && PassExec::intersectRects(args.roi, domain, &extent) && !PassExec::isEmptyRect(extent);
    if (!fourChannels || !overlapsDomain || restoresNothing(params)) {
        return runPassesCpu(*this, plan, args, passThrough);
    }

    RenderCancellation cancel(this);
    const int nThreads = appPTR->getNCPUsAvailableForEffect();
    const int width = extent.width();
    const std::size_t extentPixels = (std::size_t)width * (std::size_t)extent.height();

    // A mask with no pixels over the extent still composites, so that the premultiplication
    // options apply alike to every tile.
    std::vector<float> mask(extentPixels, 0.f);
    if (params.maskSource == EdgeDetailMaskSource::SourceLayer) {
        ImageLayerDesc layer;
        int channel = -1;
        if (resolveMaskLayer(args.time, args.view, &layer, &channel)) {
            RectI roi;
            const ImagePtr image = getImage(kEdgeDetailInputSource, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
            if (image && !PassExec::isFloatImage(image)) {
                return eStatusFailed;
            }
            if (image && (channel < (int)image->getComponentsCount())) {
                const Image::ReadAccess access(image.get());
                const RectI bounds = image->getBounds();
                const int nComps = (int)image->getComponentsCount();
                if (!EdgeFillKit::forEachRow(extent.height(), (std::size_t)width, nThreads, cancel, [&](int row) {
                        PassExec::readChannelRow(image.get(), &access, bounds, nComps, channel, extent.x1, extent.y1 + row, width, 0.f, mask.data() + (std::size_t)row * width);
                    })) {
                    return eStatusFailed;
                }
            }
        }
    } else {
        ImageLayerDesc layer;
        std::shared_ptr<const EdgeFillMatte> matte;
        if (resolveInputPlaneForRender(kEdgeDetailInputMask, args.time, args.view, &layer, NULL)) {
            RectI roi;
            const ImagePtr image = getImage(kEdgeDetailInputMask, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
            matte = EdgeFillMatte::fromImage(image, extent);
        }
        if (matte && !matte->empty()) {
            std::array<double, 3> luma;
            EdgeFillKit::workingLuma(getApp(), luma.data());
            const bool luminance = (params.maskSource == EdgeDetailMaskSource::MaskLuminance);
            if (!EdgeFillKit::forEachRow(extent.height(), (std::size_t)width, nThreads, cancel, [&](int row) {
                    float* out = mask.data() + (std::size_t)row * width;
                    for (int i = 0; i < width; ++i) {
                        out[i] = EdgeFillKit::matteValue(*matte, luminance, luma.data(), extent.x1 + i, extent.y1 + row);
                    }
                })) {
                return eStatusFailed;
            }
        }
    }

    std::shared_ptr<std::vector<float>> add = std::make_shared<std::vector<float>>(extentPixels * kColourPlanes, 0.f);
    const bool masked = std::any_of(mask.begin(), mask.end(), [](float m) { return m != 0.f; });
    const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
    const EdgeDetailGeometry g = EdgeDetailOp::geometry(params, context);
    const RectI originalRoD = passInputRoDPixels(*this, kEdgeDetailInputOriginal, args.time, args.mappedScale, args.view);
    RectI detailDomain;
    if (masked && !PassExec::isEmptyRect(originalRoD) && PassExec::intersectRects(grownRect(extent, g.radiusX, g.radiusY), originalRoD, &detailDomain) && !PassExec::isEmptyRect(detailDomain)) {
        ImageLayerDesc originalLayer;
        ImagePtr original;
        if (EdgeFillKit::sourceColourLayer(*this, kEdgeDetailInputOriginal, args.time, args.view, &originalLayer)) {
            RectI roi;
            // Mapped to the clip's components, as the source is read.
            original = getImage(kEdgeDetailInputOriginal, args.time, args.mappedScale, args.view, NULL, &originalLayer, true /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &roi);
        }
        if (original && !PassExec::isFloatImage(original)) {
            return eStatusFailed;
        }
        if (original) {
            std::vector<float> detail;
            if (!highPass(original, detailDomain, params.originalPremultiplied, g, nThreads, cancel, &detail)) {
                return eStatusFailed;
            }
            const std::size_t detailPixels = (std::size_t)detailDomain.width() * (std::size_t)detailDomain.height();
            const float amount = (float)params.amount;
            RectI covered;
            if (PassExec::intersectRects(extent, detailDomain, &covered) && !PassExec::isEmptyRect(covered)) {
                if (!EdgeFillKit::forEachRow(covered.height(), (std::size_t)covered.width(), nThreads, cancel, [&](int row) {
                        const int y = covered.y1 + row;
                        const std::size_t at = (std::size_t)(y - extent.y1) * width + (std::size_t)(covered.x1 - extent.x1);
                        const std::size_t from = (std::size_t)(y - detailDomain.y1) * detailDomain.width() + (std::size_t)(covered.x1 - detailDomain.x1);
                        const float* m = mask.data() + at;
                        for (int p = 0; p < kColourPlanes; ++p) {
                            float* out = add->data() + (std::size_t)p * extentPixels + at;
                            const float* d = detail.data() + (std::size_t)p * detailPixels + from;
                            for (int i = 0; i < covered.width(); ++i) {
                                out[i] = amount * d[i] * m[i];
                            }
                        }
                    })) {
                    return eStatusFailed;
                }
            }
        }
    }

    return runPassesCpu(*this, plan, args, detailPasses(params, add, extent));
} // EdgeDetail::renderOp

NATRON_NAMESPACE_EXIT
