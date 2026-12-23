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

#include "ImageWrangle.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include <QCoreApplication>
#include <QMetaObject>
#include <QString>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/GpuContext.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderContext.h"
#include "Engine/TimeLine.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

bool
isBlank(const std::string& s)
{
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c); });
}

std::string
cpuMessage(const std::string& reason)
{
    return "Ran on the CPU: " + reason;
}

bool
contains(const std::list<ImageLayerDesc>& layers,
         const ImageLayerDesc& layer)
{
    return std::find(layers.begin(), layers.end(), layer) != layers.end();
}

bool
isSameLayer(const ImageLayerDesc& a,
            const ImageLayerDesc& b)
{
    return (a.isColorLayer() && b.isColorLayer()) || (a.getLayerID() == b.getLayerID());
}

// The instructions of a snippet that weigh as much as one Point node's work on a pixel: a colour
// op's handful of operations on each of four channels.
const double kInstructionsPerPointWeight = 16.;

// The layer a render of query computes: the colour plane in the channels asked for.
ImageLayerDesc
gpuTargetLayer(const GpuQuery& query)
{
    return query.plane.isColorLayer() ? ImageLayerDesc::mapNCompsToColorLayer(query.nComps) : query.plane;
}

} // namespace

struct ImageWrangle::RenderImages {
    // One of the planes asked for, in the layout the kernel fills it in.
    struct Output {
        std::pair<ImageLayerDesc, ImagePtr> plane;
        ImageLayerDesc layer;
        std::vector<float> pixels;
    };

    std::vector<Output> outputs;
    // Per image input, one per layer of its layout, null for a layer not fetched.
    std::array<std::vector<ImagePtr>, kImageWrangleImageInputs> inputs;
};

ImageWrangle::ImageWrangle(NodePtr node)
    : StagedImageEffect(node)
{
}

ImageWrangle::~ImageWrangle()
{
}

const NodeSpec*
ImageWrangle::nodeSpec() const
{
    return staticNodeSpec<kImageWrangleNodeSpec>();
}

const ImagePipelineSpec&
ImageWrangle::imagePipelineSpec() const
{
    return staticImagePipelineSpec<kImageWranglePipeline, kImageWrangleNodeSpec>();
}

std::string
ImageWrangle::getInputHint(int inputNb) const
{
    switch (inputNb) {
    case kImageWrangleInputSource:
        return tr("The image the snippet reads and changes. In the snippet, input 0.").toStdString();
    case kImageWrangleInputMask:
        return tr("The mask limiting where the snippet's result applies.").toStdString();
    default:
        break;
    }
    if ((inputNb > kImageWrangleInputSource) && (inputNb < kImageWrangleImageInputs)) {
        return tr("Another image the snippet can read but not change, with @opinput%1_name or sample(%1, ...).")
            .arg(inputNb)
            .toStdString();
    }

    return std::string();
}

void
ImageWrangle::initializeKnobs()
{
    KnobPagePtr page = createControlsPage();

    KnobStringPtr snippet = createKnob<KnobString>(tr("Snippet").toStdString());
    snippet->setName(kImageWrangleParamSnippet);
    snippet->setAsMultiLine();
    snippet->setHintToolTip(tr("The kernel language code to run once per pixel, such as @rgba *= ch(\"gain\"); to scale "
                               "every channel by a parameter. An empty snippet passes the Source through.")
                                .toStdString());
    snippet->setAnimationEnabled(false);
    // The snippet decides the output's colour channels and whether it changes every frame.
    snippet->setIsMetadataSlave(true);
    page->addKnob(snippet);
    _snippet = snippet;

    KnobButtonPtr createParameters = createKnob<KnobButton>(tr("Create Parameters").toStdString());
    createParameters->setName(kImageWrangleParamCreateParameters);
    createParameters->setHintToolTip(tr("Add a user parameter for each name the snippet reads with ch, chf, chi, chv, chs "
                                        "or chramp that the node does not have yet: a float for ch and chf, an integer "
                                        "for chi, a 3D float for chv, a string for chs and a curve for chramp.")
                                         .toStdString());
    page->addKnob(createParameters);
    _createParameters = createParameters;

    KnobDoublePtr sampleRadius = createKnob<KnobDouble>(tr("Sample Radius").toStdString(), 1);
    sampleRadius->setName(kImageWrangleParamSampleRadius);
    sampleRadius->setDefaultValue(0.);
    sampleRadius->setMinimum(0.);
    sampleRadius->setDisplayMinimum(0.);
    sampleRadius->setDisplayMaximum(100.);
    sampleRadius->setHintToolTip(tr("How far from the pixel sample() may read, along each axis, in full-resolution pixels. "
                                    "Set it to the largest offset the snippet uses. A position further away reads as if "
                                    "it were outside the image: black when the input is black outside, or the nearest "
                                    "position in reach when it stretches its edges. A larger radius renders more of the "
                                    "inputs, so keep it as small as the snippet allows.\n"
                                    "At 0, sample() only reaches the pixel itself, unfiltered. Raise it before sampling "
                                    "at an offset.")
                                     .toStdString());
    page->addKnob(sampleRadius);
    _sampleRadius = sampleRadius;

    KnobChoicePtr filter = createKnob<KnobChoice>(tr(kResamplerParamFilterTypeLabel));
    filter->setName(kResamplerParamFilterType);
    filter->setHintToolTip(tr(kResamplerParamFilterTypeHint));
    {
        const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
        std::vector<ChoiceOption> options;
        for (std::size_t i = 0; i < filters.size(); ++i) {
            options.push_back(ChoiceOption(filters[i].id, filters[i].label, filters[i].hint));
        }
        filter->populateChoices(options);
    }
    filter->setDefaultValue((int)Resampler::eFilterCubic);
    filter->setAddNewLine(false);
    filter->setSpacingBetweenItems(1);
    page->addKnob(filter);
    _filter = filter;

    _filterKnobs.create(this, page, filter, KnobBoolPtr());

    addStageKnobs(page);

    _filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
} // ImageWrangle::initializeKnobs

void
ImageWrangle::onKnobsLoaded()
{
    _filterKnobs.updateVisibility(getApp()->getTimeLine()->currentFrame(), ViewIdx(0));
}

bool
ImageWrangle::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec view,
                          double time,
                          bool /*originatedFromMainThread*/)
{
    if (k && (k == _createParameters.lock().get())) {
        createParameters();

        return true;
    }
    if (k && (k == _filter.lock().get())) {
        _filterKnobs.updateVisibility(time, (view.isAll() || view.isCurrent()) ? ViewIdx(0) : ViewIdx(view));

        return true;
    }

    return false;
}

std::vector<std::string>
ImageWrangle::createParameters()
{
    return geoWrangleCreateParameters(*this, snippetText());
}

std::string
ImageWrangle::snippetText() const
{
    KnobStringPtr snippet = _snippet.lock();

    return snippet ? snippet->getValue() : std::string();
}

double
ImageWrangle::sampleRadiusAt(double time,
                             ViewIdx view) const
{
    KnobDoublePtr radius = _sampleRadius.lock();

    return radius ? std::max(0., radius->getValueAtTime(time, 0, view)) : 0.;
}

void
ImageWrangle::setupKernel(double time,
                          ViewIdx view,
                          KernelSetup* setup)
{
    const std::string snippet = snippetText();
    setup->blank = isBlank(snippet);
    if (setup->blank) {
        return;
    }
    setup->parameters = geoWrangleReadParameters(*this, time, view);
    std::vector<ImageKernelLayout> layouts(kImageWrangleImageInputs);
    for (int i = 0; i < kImageWrangleImageInputs; ++i) {
        if (!getInput(i)) {
            continue;
        }
        std::list<ImageLayerDesc> present;
        getPresentLayers(time, view, i, &present);
        layouts[(std::size_t)i].layers.assign(present.begin(), present.end());
    }
    setup->compiled = _cook.compile(this, snippet, layouts, setup->parameters);
}

Route
ImageWrangle::route(double time,
                    ViewIdx /*view*/)
{
    if (!getInput(kImageWrangleInputSource)) {
        return Route::black();
    }
    if (!isBlank(snippetText())) {
        return Route::none();
    }

    return Route::input(kImageWrangleInputSource, time);
}

bool
ImageWrangle::isOpIdentity(double /*time*/,
                           const RenderScale& /*scale*/,
                           const RectI& /*roi*/,
                           ViewIdx /*view*/)
{
    return false;
}

StatusEnum
ImageWrangle::getPreferredMetadataAt(double time,
                                     ViewIdx view,
                                     NodeMetadata& metadata)
{
    const StatusEnum status = StagedImageEffect::getPreferredMetadataAt(time, view, metadata);
    if ((status != eStatusOK) || !getInput(kImageWrangleInputSource)) {
        return status;
    }
    // The default takes the widest colour of every input; only the Source's is passed on.
    int nComps = metadata.getNComps(kImageWrangleInputSource);
    KernelSetup setup;
    setupKernel(time, view, &setup);
    if (!setup.blank && setup.compiled->program) {
        std::bitset<4> bits = setup.compiled->writtenColor;
        for (const ImageLayerDesc& layer : setup.compiled->layouts[kImageWrangleInputSource].layers) {
            if (layer.isColorLayer()) {
                nComps = layer.getNumComponents();
                bits |= ImageLayerDesc::colorStorageBits(layer);
            }
        }
        if (setup.compiled->writtenColor.any()) {
            nComps = ImageLayerDesc::narrowestColorStorageCovering(bits).getNumComponents();
        }
        // @Frame and @Time change the output every frame with nothing animated.
        if (setup.compiled->readsTime) {
            metadata.setIsFrameVarying(true);
        }
    }
    if (nComps > 0) {
        metadata.setNComps(-1, nComps);
    }

    return eStatusOK;
}

StatusEnum
ImageWrangle::getRegionOfDefinition(U64 /*hash*/,
                                    double time,
                                    const RenderScale& scale,
                                    ViewIdx view,
                                    RectD* rod)
{
    EffectInstancePtr source = getInput(kImageWrangleInputSource);
    if (!source) {
        rod->clear();

        return eStatusOK;
    }
    const RenderScale sourceScale = source->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;

    return source->getRegionOfDefinition_public(source->getRenderHash(), time, sourceScale, view, rod, &isProjectFormat) == eStatusFailed ? eStatusFailed : eStatusOK;
}

void
ImageWrangle::getRegionsOfInterest(double time,
                                   const RenderScale& scale,
                                   const RectD& outputRoD,
                                   const RectD& renderWindow,
                                   ViewIdx view,
                                   RoIMap* ret)
{
    StagedImageEffect::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);

    const double radius = sampleRadiusAt(time, view);
    if (!(radius > 0.)) {
        return;
    }
    KernelSetup setup;
    setupKernel(time, view, &setup);
    if (setup.blank || !setup.compiled->program) {
        return;
    }
    const Resampler::FilterSpec filter = _filterKnobs.read(time, view);
    const double par = getRenderMetadata(time, view)->getPixelAspectRatio(-1);
    const OfxPointD s = scale.toOfxPointD();
    for (int i = 0; i < kImageWrangleImageInputs; ++i) {
        EffectInstancePtr input = getInput(i);
        const double dx = input ? ImageKernelCook::windowGrowth(*setup.compiled, i, radius, filter, s.x) * par / s.x : 0.;
        const double dy = input ? ImageKernelCook::windowGrowth(*setup.compiled, i, radius, filter, s.y) / s.y : 0.;
        if (!(dy > 0.)) {
            continue;
        }
        const RectD grown(renderWindow.x1 - dx, renderWindow.y1 - dy, renderWindow.x2 + dx, renderWindow.y2 + dy);
        // One effect may feed several inputs, which then share one entry.
        const std::pair<RoIMap::iterator, bool> added = ret->insert(std::make_pair(input, grown));
        if (!added.second) {
            added.first->second.merge(grown);
        }
    }
} // ImageWrangle::getRegionsOfInterest

void
ImageWrangle::addProducedPlanes(double time,
                                ViewIdx view,
                                std::list<ImageLayerDesc>* planes)
{
    if (!getInput(kImageWrangleInputSource)) {
        return;
    }
    KernelSetup setup;
    setupKernel(time, view, &setup);
    if (setup.blank || !setup.compiled->program) {
        return;
    }
    planes->insert(planes->end(), setup.compiled->writtenLayers.begin(), setup.compiled->writtenLayers.end());
}

bool
ImageWrangle::getInputLayersRead(int inputNb,
                                 double time,
                                 ViewIdx view,
                                 std::list<ImageLayerDesc>* layers)
{
    if ((inputNb < 0) || (inputNb >= kImageWrangleImageInputs)) {
        return false;
    }
    KernelSetup setup;
    setupKernel(time, view, &setup);
    const bool runs = !setup.blank && setup.compiled->program;
    if (inputNb != kImageWrangleInputSource) {
        if (runs) {
            *layers = setup.compiled->inputs[(std::size_t)inputNb].layers;
        }

        // Even with none: an input the snippet does not read is not rendered.
        return true;
    }
    if (!runs) {
        return false;
    }
    *layers = setup.compiled->inputs[kImageWrangleInputSource].layers;
    // The colour is always an output plane, which starts as the Source's.
    for (const ImageLayerDesc& layer : setup.compiled->layouts[kImageWrangleInputSource].layers) {
        if (layer.isColorLayer() && !contains(*layers, layer)) {
            layers->push_front(layer);
        }
    }

    return !layers->empty();
}

void
ImageWrangle::addInputLayersNeeded(double time,
                                   ViewIdx view,
                                   const std::list<ImageLayerDesc>& producedPlanes,
                                   EffectInstance::ComponentsNeededMap* comps)
{
    if (producedPlanes.empty()) {
        return;
    }
    for (int i = kImageWrangleInputSource + 1; i < kImageWrangleImageInputs; ++i) {
        std::list<ImageLayerDesc> layers;
        if (getInputLayersRead(i, time, view, &layers)) {
            (*comps)[i] = layers;
        }
    }

    // The frame store serves a pull only when it holds every layer asked for, so one the Source
    // lacks would send the whole pull upstream again.
    KernelSetup setup;
    setupKernel(time, view, &setup);
    if (setup.blank) {
        return;
    }
    const std::vector<ImageLayerDesc>& sourceLayers = setup.compiled->layouts[kImageWrangleInputSource].layers;
    std::list<ImageLayerDesc>& planned = (*comps)[kImageWrangleInputSource];
    for (const ImageLayerDesc& plane : producedPlanes) {
        if (std::find(sourceLayers.begin(), sourceLayers.end(), plane) == sourceLayers.end()) {
            planned.remove(plane);
        }
    }
}

StatusEnum
ImageWrangle::copyLayers(const RenderActionArgs& args,
                         const KernelSetup& setup,
                         RenderImages* images)
{
    const RectI& window = args.roi;
    const EdgeMode edgeMode = resolvedEdgeMode(args.time, args.view);
    const std::vector<ImageLayerDesc>& layers = setup.compiled->layouts[kImageWrangleInputSource].layers;
    for (RenderImages::Output& output : images->outputs) {
        const int nComps = output.layer.getNumComponents();
        const std::size_t rowSize = (std::size_t)window.width() * nComps;
        for (std::size_t k = 0; k < layers.size(); ++k) {
            const Image* image = images->inputs[kImageWrangleInputSource][k].get();
            if (!image || !isSameLayer(layers[k], output.layer)) {
                continue;
            }
            const RectI bounds = image->getBounds();
            const Image::ReadAccess access(image);
            for (int y = window.y1; y < window.y2; ++y) {
                if ((((y - window.y1) % PassExec::kAbortCheckLines) == 0) && aborted()) {
                    return eStatusOK;
                }
                PassExec::readSourceRow(image, &access, bounds, (int)image->getComponentsCount(), window.x1, y, window.width(), nComps, edgeMode, &output.pixels[(std::size_t)(y - window.y1) * rowSize]);
            }
        }
    }

    return eStatusOK;
}

StatusEnum
ImageWrangle::runKernel(const RenderActionArgs& args,
                        const KernelSetup& setup,
                        RenderImages* images)
{
    const ImageKernelCook::Compiled& compiled = *setup.compiled;
    std::vector<std::shared_ptr<Image::ReadAccess>> accesses;
    // Copies of the images stored in another channel layout than their layer's.
    std::list<std::vector<float>> converted;
    std::vector<ImageKernelSource> sources(kImageWrangleImageInputs);
    for (int i = 0; i < kImageWrangleImageInputs; ++i) {
        const std::vector<ImageLayerDesc>& layers = compiled.layouts[(std::size_t)i].layers;
        ImageKernelSource& source = sources[(std::size_t)i];
        source.edgeMode = (i == kImageWrangleInputSource) ? resolvedEdgeMode(args.time, args.view) : stageInputEdgeMode(*this, i, args.time, args.view);
        source.images.resize(layers.size());
        for (std::size_t k = 0; k < layers.size(); ++k) {
            const Image* image = images->inputs[(std::size_t)i][k].get();
            const RectI bounds = image ? image->getBounds() : RectI();
            if (!image || bounds.isNull()) {
                continue;
            }
            accesses.push_back(std::make_shared<Image::ReadAccess>(image));
            const Image::ReadAccess* access = accesses.back().get();
            const int nComps = layers[k].getNumComponents();
            const int imageNComps = (int)image->getComponentsCount();
            if (imageNComps == nComps) {
                source.images[k] = Resampler::SourceImage((const float*)access->pixelAt(bounds.x1, bounds.y1), bounds, nComps);
                continue;
            }
            const std::size_t rowSize = (std::size_t)bounds.width() * nComps;
            converted.push_back(std::vector<float>(rowSize * bounds.height()));
            std::vector<float>& pixels = converted.back();
            for (int y = bounds.y1; y < bounds.y2; ++y) {
                if ((((y - bounds.y1) % PassExec::kAbortCheckLines) == 0) && aborted()) {
                    return eStatusOK;
                }
                PassExec::readSourceRow(image, access, bounds, imageNComps, bounds.x1, y, bounds.width(), nComps, &pixels[(std::size_t)(y - bounds.y1) * rowSize]);
            }
            source.images[k] = Resampler::SourceImage(pixels.data(), bounds, nComps);
        }
    }

    std::vector<ImageKernelTarget> targets;
    for (RenderImages::Output& output : images->outputs) {
        ImageKernelTarget target;
        target.layer = output.layer;
        target.data = output.pixels.data();
        target.bounds = args.roi;
        target.rowStride = (std::size_t)args.roi.width() * output.layer.getNumComponents();
        targets.push_back(target);
    }

    ImageKernelRunOptions options;
    ImageKernelCook::fillRunOptions(*this, args.time, args.view, setup.parameters, &options);
    options.window = args.roi;
    options.scale = args.mappedScale;
    options.sampleRadius = sampleRadiusAt(args.time, args.view);
    options.filter = args.draftMode ? Resampler::FilterSpec(Resampler::eFilterImpulse) : _filterKnobs.read(args.time, args.view);

    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    ImageKernelCook::RunContext context;
    context.render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    context.nodeAborted = [this]() { return aborted(); };
    const ImageKernelCook::Outcome outcome = _cook.run(compiled, sources, targets, options, context);
    if (outcome.status == ImageKernelCook::Status::eFailed) {
        showRenderMessage(MessageKind::eRunError, outcome.error, args.time, args.view);

        return eStatusFailed;
    }

    return eStatusOK;
} // ImageWrangle::runKernel

StatusEnum
ImageWrangle::renderOp(const RenderActionArgs& args,
                       const StagePlan& plan)
{
    KernelSetup setup;
    setupKernel(args.time, args.view, &setup);
    if (setup.blank) {
        return eStatusFailed;
    }
    const ImageKernelCook::Compiled& compiled = *setup.compiled;
    if (!compiled.program) {
        showRenderMessage(MessageKind::eCompileError, ImageKernelCook::compileErrorText(compiled.error), args.time, args.view);

        return eStatusFailed;
    }

    const RectI& window = args.roi;
    if ((window.width() <= 0) || (window.height() <= 0)) {
        return eStatusOK;
    }
    RenderImages images;
    bool kernelNeeded = false;
    for (const std::pair<ImageLayerDesc, ImagePtr>& plane : args.outputLayers) {
        if (!plane.second) {
            continue;
        }
        RenderImages::Output output;
        output.plane = plane;
        output.layer = plane.first.isColorLayer() ? ImageLayerDesc::mapNCompsToColorLayer((int)plane.second->getComponentsCount()) : plane.first;
        output.pixels.resize((std::size_t)window.width() * window.height() * output.layer.getNumComponents());
        images.outputs.push_back(std::move(output));
        kernelNeeded = kernelNeeded || compiled.writes(plane.first);
    }

    // Every image is fetched before any is locked: fetching renders upstream, which may write
    // into a cached image this render would otherwise already hold a read lock on.
    for (int i = 0; i < kImageWrangleImageInputs; ++i) {
        const std::vector<ImageLayerDesc>& layers = compiled.layouts[(std::size_t)i].layers;
        std::vector<ImagePtr>& input = images.inputs[(std::size_t)i];
        input.resize(layers.size());
        for (std::size_t k = 0; k < layers.size(); ++k) {
            const ImageLayerDesc& layer = layers[k];
            // A channel the snippet leaves alone copies the Source's.
            const bool copied = (i == kImageWrangleInputSource) && std::any_of(images.outputs.begin(), images.outputs.end(), [&layer](const RenderImages::Output& output) {
                                    return isSameLayer(layer, output.layer);
                                });
            if (!copied && (!kernelNeeded || !contains(compiled.inputs[(std::size_t)i].layers, layer))) {
                continue;
            }
            RectI imageRoI;
            input[k] = getImage(i, args.time, args.mappedScale, args.view, NULL, &layer, false /*mapToClipPrefs*/, false /*dontUpscale*/, eStorageModeRAM, NULL, &imageRoI);
            if (!PassExec::isFloatImage(input[k])) {
                return eStatusFailed;
            }
        }
    }

    const StatusEnum computed = kernelNeeded ? runKernel(args, setup, &images) : copyLayers(args, setup, &images);
    if ((computed != eStatusOK) || aborted()) {
        return computed;
    }
    showCpuReason(setup.compiled, args.time, args.view);

    for (const RenderImages::Output& output : images.outputs) {
        const int layerNComps = output.layer.getNumComponents();
        const std::size_t rowSize = (std::size_t)window.width() * layerNComps;
        const auto row = [&](const RowIO& io) {
            const float* src = &output.pixels[(std::size_t)(io.y - window.y1) * rowSize + (std::size_t)(io.x0 - window.x1) * layerNComps];
            for (int c = 0; c < io.nComps; ++c) {
                if (!io.channels[pixelKernelChannelBit(io.nComps, c)]) {
                    continue;
                }
                for (int x = 0; x < io.width; ++x) {
                    io.dst[(std::size_t)x * io.nComps + c] = (c < layerNComps) ? src[(std::size_t)x * layerNComps + c] : 0.f;
                }
            }
        };
        RenderActionArgs planeArgs = args;
        planeArgs.outputLayers.clear();
        planeArgs.outputLayers.push_back(output.plane);
        const StatusEnum status = runStagesCpu(*this, plan, planeArgs, StageRowFn(row));
        if (status != eStatusOK) {
            return status;
        }
    }

    return eStatusOK;
} // ImageWrangle::renderOp

bool
ImageWrangle::compiledSetup(double time,
                            ViewIdx view,
                            KernelSetup* setup) const
{
    // Setting up only reads knobs and the layers of the inputs.
    const_cast<ImageWrangle*>(this)->setupKernel(time, view, setup);

    return !setup->blank && setup->compiled->program;
}

std::vector<ImageLayerDesc>
ImageWrangle::gpuInputLayers(int inputNb,
                             const ImageLayerDesc& plane,
                             double time,
                             ViewIdx view) const
{
    KernelSetup setup;
    if (!compiledSetup(time, view, &setup)) {
        return std::vector<ImageLayerDesc>();
    }

    return imageKernelGpuLayers(*setup.compiled, inputNb, plane);
}

GpuWeight
ImageWrangle::gpuWeight(double time,
                        ViewIdx view,
                        unsigned int /*mipmapLevel*/) const
{
    KernelSetup setup;
    if (!compiledSetup(time, view, &setup)) {
        return GpuWeight::point();
    }
    const KernelProgram& program = *setup.compiled->program;
    if (imageKernelLoops(program)) {
        return GpuWeight::heavy();
    }

    return GpuWeight::filter(kGpuPointWeight * (double)program.instructions.size() / kInstructionsPerPointWeight);
}

bool
ImageWrangle::canRenderOpOnGpu(const GpuQuery& query) const
{
#ifdef NATRON_HAVE_GPU
    const StagePlan stages = resolveGpuPlan(query);
    if ((query.bitDepth != eImageBitDepthFloat) || (query.nComps < 1) || (query.nComps > 4) || !canRunStagesGpu(stages, query)) {
        return false;
    }
    KernelSetup setup;
    if (!compiledSetup(query.time, query.view, &setup)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(setup.compiled->gpuRejectionLock);
        if (!setup.compiled->gpuRejection.empty()) {
            return false;
        }
    }
    if (setup.compiled->loopOverran(getRenderHash(), query.time, query.view)) {
        return false;
    }
    const ImageLayerDesc target = gpuTargetLayer(query);
    if ((target.getNumComponents() != query.nComps) || !_gpuPlans.plan(setup.compiled, target)->runsOnGpu()) {
        return false;
    }
    if (stageFinishIsCopy(stages.applyMask, (float)stages.mix, false, query.nComps, stages.processChannels)) {
        return true;
    }
    // The finish blends with the Source as it is handed over, in the channels of its own layer.
    const std::vector<ImageLayerDesc>& present = setup.compiled->layouts[kImageWrangleInputSource].layers;

    return std::none_of(present.begin(), present.end(), [&](const ImageLayerDesc& layer) {
        return isSameLayer(layer, target) && (layer.getNumComponents() != query.nComps);
    });
#else
    Q_UNUSED(query);

    return false;
#endif
}

bool
ImageWrangle::readsGpuInput(int inputNb,
                            const ImageLayerDesc& plane,
                            double time,
                            ViewIdx view) const
{
    if ((inputNb < 0) || (inputNb >= kImageWrangleImageInputs)) {
        return StagedImageEffect::readsGpuInput(inputNb, plane, time, view);
    }

    return !gpuInputLayers(inputNb, plane, time, view).empty();
}

bool
ImageWrangle::getOpGpuInputLayer(int inputNb,
                                 const ImageLayerDesc& plane,
                                 double time,
                                 ViewIdx view,
                                 ImageLayerDesc* layer) const
{
    stageGpuInputLayer(*this, inputNb, plane, time, view, layer);
    const std::vector<ImageLayerDesc> layers = gpuInputLayers(inputNb, plane, time, view);
    if (!layers.empty()) {
        *layer = layers.front();
    }

    return true;
}

bool
ImageWrangle::getGpuExtraInputLayers(int inputNb,
                                     const ImageLayerDesc& plane,
                                     double time,
                                     ViewIdx view,
                                     std::vector<ImageLayerDesc>* layers) const
{
    const std::vector<ImageLayerDesc> read = gpuInputLayers(inputNb, plane, time, view);
    if (read.size() > 1) {
        layers->insert(layers->end(), read.begin() + 1, read.end());
    }

    return true;
}

RectI
ImageWrangle::getOpGpuInputRoI(int inputNb,
                               double time,
                               ViewIdx view,
                               const RectI& outputRect,
                               const RenderScale& scale) const
{
    const RectI window = StagedImageEffect::getOpGpuInputRoI(inputNb, time, view, outputRect, scale);
    const double radius = sampleRadiusAt(time, view);
    KernelSetup setup;
    if ((inputNb < 0) || (inputNb >= kImageWrangleImageInputs) || !(radius > 0.) || !compiledSetup(time, view, &setup)) {
        return window;
    }
    const OfxPointD s = scale.toOfxPointD();
    const Resampler::FilterSpec filter = _filterKnobs.read(time, view);
    // No image reaches further, and the sums below must not overflow.
    const double reach = 1 << 28;
    const int dx = (int)std::min(reach, std::ceil(ImageKernelCook::windowGrowth(*setup.compiled, inputNb, radius, filter, s.x)));
    const int dy = (int)std::min(reach, std::ceil(ImageKernelCook::windowGrowth(*setup.compiled, inputNb, radius, filter, s.y)));

    return RectI(window.x1 - dx, window.y1 - dy, window.x2 + dx, window.y2 + dy);
}

std::string
ImageWrangle::cpuReason(const std::shared_ptr<const ImageKernelCook::Compiled>& compiled,
                        double time,
                        ViewIdx view) const
{
#ifdef NATRON_HAVE_GPU
    GpuContext* const gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    if (!compiled || !compiled->program || !gpu || !gpu->isAvailable()) {
        return std::string();
    }
    {
        std::lock_guard<std::mutex> lock(compiled->gpuRejectionLock);
        if (!compiled->gpuRejection.empty()) {
            return compiled->gpuRejection;
        }
    }
    // The frame decides it, never the tile or the plane: one overrun makes every tile and plane of the frame say so.
    if (compiled->loopOverran(getRenderHash(), time, view)) {
        return "the snippet loops too many times per pixel for the GPU";
    }
    // The colour plane in four channels stands for every colour render: the plane being rendered
    // must not decide the message.
    std::vector<ImageLayerDesc> targets;
    const ImageLayerDesc color = ImageLayerDesc::mapNCompsToColorLayer(4);
    if (compiled->writes(color)) {
        targets.push_back(color);
    }
    targets.insert(targets.end(), compiled->writtenLayers.begin(), compiled->writtenLayers.end());
    for (const ImageLayerDesc& target : targets) {
        const std::shared_ptr<const ImageKernelGpuPlan> plan = _gpuPlans.plan(compiled, target);
        if (!plan->runsOnGpu()) {
            return plan->cpuOnlyReason;
        }
    }
#else
    Q_UNUSED(compiled);
    Q_UNUSED(time);
    Q_UNUSED(view);
#endif

    return std::string();
}

void
ImageWrangle::showCpuReason(const std::shared_ptr<const ImageKernelCook::Compiled>& compiled,
                            double time,
                            ViewIdx view)
{
    const std::string reason = cpuReason(compiled, time, view);
    if (reason.empty()) {
        showRenderMessage(MessageKind::eNone, std::string(), time, view);
    } else {
        showRenderMessage(MessageKind::eCpuReason, cpuMessage(reason), time, view);
    }
}

bool
ImageWrangle::isRenderOfCurrentState() const
{
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    if (!frameArgs) {
        return true;
    }
    const AbortableRenderInfoPtr render = frameArgs->abortInfo.lock();
    if (render && (render->isAborted() || render->isSuperseded())) {
        return false;
    }
    U64 current = 0;
    const NodePtr node = getNode();

    return node && node->getHashValueIfUpToDate(&current) && (mixRenderContextKey(current, frameArgs->contextKey) == getRenderHash());
}

void
ImageWrangle::showRenderMessage(MessageKind kind,
                                const std::string& text,
                                double time,
                                ViewIdx view)
{
    std::lock_guard<std::recursive_mutex> lock(_messageLock);

    U64 hash = 0;
    const NodePtr node = getNode();
    if (!node || !isRenderOfCurrentState() || !node->getHashValueIfUpToDate(&hash)) {
        return;
    }
    if (kind == MessageKind::eNone) {
        takeBackMessage();
    } else {
        postMessage(StateMessage { kind, text, hash, time, view });
    }
}

MessageTypeEnum
ImageWrangle::messageType(MessageKind kind)
{
    return (kind == MessageKind::eCpuReason) ? eMessageTypeInfo : eMessageTypeError;
}

void
ImageWrangle::postMessage(const StateMessage& message)
{
    const NodePtr node = getNode();
    if (!node) {
        return;
    }
    const bool repeated = _message.posted && (messageType(_message.kind) == messageType(message.kind)) && (_message.text == message.text);
    _message = message;
    const MessageTypeEnum type = messageType(message.kind);
    QString shown;
    int shownType = 0;
    node->getPersistentMessage(&shown, &shownType, false);
    if ((shownType == (int)type) && (shown == QString::fromUtf8(message.text.c_str()))) {
        _message.posted = repeated;

        return;
    }
    _message.posted = true;
    if (type == eMessageTypeInfo) {
        // setPersistentMessage() would open a dialog for an information message, and keep nothing.
        node->setQuietInfoMessage(message.text);
    } else {
        node->setPersistentMessage(type, message.text);
    }
}

void
ImageWrangle::takeBackMessage()
{
    if (_message.kind == MessageKind::eNone) {
        return;
    }
    const StateMessage message = _message;
    _message = StateMessage();
    const NodePtr node = getNode();
    if (!node || !message.posted) {
        return;
    }
    QString shown;
    int type = 0;
    node->getPersistentMessage(&shown, &type, false);
    if ((type == (int)messageType(message.kind)) && (shown == QString::fromUtf8(message.text.c_str()))) {
        node->clearPersistentMessage(false);
    }
}

void
ImageWrangle::onNodeHashChanged(U64 hash)
{
    StagedImageEffect::onNodeHashChanged(hash);

    std::lock_guard<std::recursive_mutex> lock(_messageLock);
    if (_message.kind == MessageKind::eNone) {
        return;
    }
    // Not the hash given: another thread may have recomputed it since. While it is dirty, the
    // recompute to come calls this again.
    U64 current = 0;
    const NodePtr node = getNode();
    if (!node || !node->getHashValueIfUpToDate(&current) || (current == _message.hash)) {
        return;
    }
    if (_message.kind != MessageKind::eCompileError) {
        takeBackMessage();

        return;
    }
    // Most edits leave a broken snippet broken, and compiling here would read the inputs' layers in
    // the middle of a hash recompute.
    if (!QCoreApplication::instance() || _messageRefreshPending.exchange(true)) {
        return;
    }
    const NodeWPtr weakNode = node;
    QMetaObject::invokeMethod(QCoreApplication::instance(), [weakNode]() {
        const NodePtr owner = weakNode.lock();
        ImageWrangle* const wrangle = owner ? dynamic_cast<ImageWrangle*>(owner->getEffectInstance().get()) : NULL;
        if (!wrangle) {
            return;
        }
        wrangle->_messageRefreshPending.store(false);
        const AppInstancePtr app = wrangle->getApp();
        if (owner->isActivated() && !owner->isBeingDestroyed() && app && !app->isQuitRequested()) {
            wrangle->refreshStateMessage(app->getTimeLine()->currentFrame());
        } }, Qt::QueuedConnection);
}

void
ImageWrangle::onUserKnobsChanged()
{
    const NodePtr node = getNode();
    if (node && node->isNodeCreated() && getApp()) {
        refreshStateMessage(getApp()->getTimeLine()->currentFrame());
    }
}

void
ImageWrangle::refreshStateMessage(double time)
{
    const NodePtr node = getNode();
    if (!node) {
        return;
    }
    const ViewIdx view(0);
    // Without a Source the snippet never runs, and none of its layers can be resolved.
    KernelSetup setup;
    if (getInput(kImageWrangleInputSource)) {
        setupKernel(time, view, &setup);
    }
    // Before the lock: a recompute takes the hash locks of the whole tree upstream.
    const U64 hash = node->getHashValue();

    std::lock_guard<std::recursive_mutex> lock(_messageLock);
    if (!setup.blank && !setup.compiled->program) {
        postMessage(StateMessage { MessageKind::eCompileError, ImageKernelCook::compileErrorText(setup.compiled->error), hash, time, view });

        return;
    }
    if (_message.kind == MessageKind::eNone) {
        return;
    }
    if (!setup.blank && (_message.hash == hash)) {
        if ((_message.time == time) && ((_message.kind != MessageKind::eCompileError) || (_message.view != view))) {
            return;
        }
        // Most reasons hold for every frame: keeping the message spares a flicker at each frame
        // step of a snippet that always runs on the CPU.
        if ((_message.kind == MessageKind::eCpuReason) && (_message.text == cpuMessage(cpuReason(setup.compiled, time, view)))) {
            _message.time = time;
            _message.view = view;

            return;
        }
    }
    takeBackMessage();
}

StatusEnum
ImageWrangle::prepareOpGpu(const GpuPrepareArgs& args,
                           std::shared_ptr<const void>* /*prepared*/)
{
#ifdef NATRON_HAVE_GPU
    KernelSetup setup;
    if (!compiledSetup(args.query.time, args.query.view, &setup) || !args.newComputeContext) {
        return eStatusOK;
    }
    const std::shared_ptr<const ImageKernelGpuPlan> plan = _gpuPlans.plan(setup.compiled, gpuTargetLayer(args.query));
    if (!plan->runsOnGpu()) {
        return eStatusOK;
    }
    const std::unique_ptr<gpu::GpuRecordContext> context = args.newComputeContext();
    if (!context) {
        return eStatusOK;
    }
    std::shared_ptr<gpu::GpuKernel> kernel;
    const gpu::GpuStatus status = context->runtimeKernel(imageKernelGpuSource(*plan), gpu::ShaderStage::Compute, "main", kernel);
    if (status && kernel) {
        return eStatusOK;
    }
    // Only the compiler's refusal of the source says something about the snippet: a lost device
    // or a full one fails this render and leaves the next to try again.
    GpuContext* const gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
    if ((status.result == VK_ERROR_INITIALIZATION_FAILED) && gpuContext && gpuContext->isAvailable()) {
        {
            std::lock_guard<std::mutex> lock(setup.compiled->gpuRejectionLock);
            setup.compiled->gpuRejection = "the GPU compiler rejected the snippet";
        }
        showCpuReason(setup.compiled, args.query.time, args.query.view);
    }

    return ((status.result == VK_ERROR_OUT_OF_DEVICE_MEMORY) || (status.result == VK_ERROR_OUT_OF_HOST_MEMORY)) ? eStatusOutOfMemory : eStatusFailed;
#else
    Q_UNUSED(args);

    return eStatusOK;
#endif
}

StatusEnum
ImageWrangle::renderOpGpu(const GpuRenderArgs& args)
{
#ifdef NATRON_HAVE_GPU
    const GpuQuery& query = args.query;
    KernelSetup setup;
    if (!canRenderOpOnGpu(query) || !compiledSetup(query.time, query.view, &setup)) {
        return eStatusFailed;
    }
    const std::shared_ptr<const ImageKernelGpuPlan> plan = _gpuPlans.plan(setup.compiled, gpuTargetLayer(query));

    ImageKernelRunOptions options;
    ImageKernelCook::fillRunOptions(*this, query.time, query.view, setup.parameters, &options);
    options.window = args.outputRect;
    options.scale = query.mappedScale;
    options.sampleRadius = sampleRadiusAt(query.time, query.view);
    options.filter = query.draftMode ? Resampler::FilterSpec(Resampler::eFilterImpulse) : _filterKnobs.read(query.time, query.view);

    ImageKernelGpuInputs inputs;
    for (int i = 0; i < kImageWrangleImageInputs; ++i) {
        inputs.edgeModes.push_back((i == kImageWrangleInputSource) ? resolvedEdgeMode(query.time, query.view) : stageInputEdgeMode(*this, i, query.time, query.view));
    }
    GpuRenderArgs finishArgs = args;
    // Unset, the blend reads the Source as zero, as for a layer it does not have.
    if (kImageWrangleInputSource < (int)finishArgs.inputs.size()) {
        finishArgs.inputs[kImageWrangleInputSource] = GpuImageView();
    }
    for (std::size_t k = 0; k < plan->views.size(); ++k) {
        const ImageKernelGpuPlan::View& read = plan->views[k];
        const bool handedOver = (k == 0) || (plan->views[k - 1].input != read.input);
        GpuRenderArgs one = args;
        if (!handedOver) {
            const auto handed = std::find_if(args.layerInputs.begin(), args.layerInputs.end(), [&read](const GpuLayerInput& input) {
                return (input.inputNb == read.input) && (input.layer == read.layer);
            });
            if ((handed == args.layerInputs.end()) || (read.input >= (int)one.inputs.size())) {
                return eStatusFailed;
            }
            one.inputs[(std::size_t)read.input] = handed->view;
        }
        GpuImageView view;
        if (!stageGpuInputView(*this, one, read.input, &view)) {
            return eStatusFailed;
        }
        if (handedOver && (read.input == kImageWrangleInputSource) && isSameLayer(read.layer, plan->target)) {
            finishArgs.inputs[kImageWrangleInputSource] = view;
        }
        inputs.views.push_back(view);
    }

    // The region calls it when the result is rejected; it owns the compiled program it notes the frame in.
    const std::function<void()> onOverrun = [compiled = setup.compiled, hash = getRenderHash(), time = query.time, view = query.view]() {
        compiled->noteLoopOverrun(hash, time, view);
    };
    const StagePlan stages = resolveGpuPlan(query);
    if (stageFinishIsCopy(stages.applyMask, (float)stages.mix, false, query.nComps, stages.processChannels)) {
        const StatusEnum status = recordImageKernelGpu(*plan, args, options, inputs, args.output, onOverrun);
        if (status == eStatusOK) {
            showCpuReason(setup.compiled, query.time, query.view);
        }

        return status;
    }

    GpuImageView computed;
    computed.bounds = args.outputRect;
    computed.nComps = query.nComps;
    computed.rowStrideFloats = args.outputRect.width() * query.nComps;
    if (!args.context.scratch((std::uint64_t)computed.rowStrideFloats * args.outputRect.height() * sizeof(float), computed.buffer) || !computed.buffer) {
        return eStatusFailed;
    }
    if (recordImageKernelGpu(*plan, args, options, inputs, computed, onOverrun) != eStatusOK) {
        return eStatusFailed;
    }
    showCpuReason(setup.compiled, query.time, query.view);

    return recordStagesGpuFinish(stages, finishArgs, computed);
#else
    Q_UNUSED(args);

    return eStatusFailed;
#endif
} // ImageWrangle::renderOpGpu

NATRON_NAMESPACE_EXIT
