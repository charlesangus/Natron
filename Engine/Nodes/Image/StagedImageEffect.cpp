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

#include "StagedImageEffect.h"

#include <bitset>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/RawMetadata.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

namespace {
bool
isAuxInput(const NodeSpec& spec,
           int inputNb)
{
    const NodeSpec::ResolvedInput input = spec.resolveInput(inputNb);

    return input.spec && (input.spec->role == InputRole::Aux);
}
} // namespace

StagedImageEffect::StagedImageEffect(NodePtr node)
    : NativeEffectBase(node)
    , _stageKnobs()
    , _stageErrorMutex()
    , _postedStageError()
{
}

StagedImageEffect::~StagedImageEffect()
{
}

void
StagedImageEffect::addAcceptedComponents(int inputNb,
                                         std::list<ImageLayerDesc>* comps)
{
    if (isInputMask(inputNb)) {
        comps->push_back(ImageLayerDesc::getAlphaComponents());

        return;
    }
    NativeEffectBase::addAcceptedComponents(inputNb, comps);
}

void
StagedImageEffect::addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const
{
    depths->push_back(eImageBitDepthFloat);
}

bool
StagedImageEffect::wantsHostUnPremultSelector() const
{
    const StageSet& stages = imagePipelineSpec().stages;

    return stages.has(Stage::Premult) || stages.has(Stage::Divisor);
}

bool
StagedImageEffect::rendersUnprocessedChannels() const
{
    return imagePipelineSpec().stages.has(Stage::PassThroughUnprocessed);
}

LayerKnobSpec
StagedImageEffect::getLayerKnobSpec() const
{
    switch (imagePipelineSpec().layers.kind) {
    case LayerPolicy::Kind::TargetSelect:

        return LayerKnobSpec(LayerKnobSpec::eKindLayerSelect, LayerKnobSpec::eRoleTarget, true);
    case LayerPolicy::Kind::None:

        return LayerKnobSpec();
    case LayerPolicy::Kind::Color:
    case LayerPolicy::Kind::All:
        break;
    }

    return EffectInstance::getLayerKnobSpec();
}

bool
StagedImageEffect::defaultProcessesAllLayers() const
{
    return imagePipelineSpec().layers.kind == LayerPolicy::Kind::All;
}

bool
StagedImageEffect::isHostChannelSelectorSupported(bool* defaultR,
                                                  bool* defaultG,
                                                  bool* defaultB,
                                                  bool* defaultA) const
{
    const LayerPolicy& layers = imagePipelineSpec().layers;

    *defaultR = layers.defaults[0];
    *defaultG = layers.defaults[1];
    *defaultB = layers.defaults[2];
    *defaultA = layers.defaults[3];

    return layers.kind != LayerPolicy::Kind::None;
}

std::optional<OpKind>
StagedImageEffect::opKind() const
{
    return imagePipelineSpec().op;
}

StagePlan
StagedImageEffect::resolveGpuPlan(const GpuQuery& query) const
{
    // Resolving only reads knobs, the node's selectors and its inputs' layers.
    StagedImageEffect* self = const_cast<StagedImageEffect*>(this);

    if (imagePipelineSpec().op != OpKind::Composite) {
        StagePlan plan = resolveGpuStagePlan(*self, imagePipelineSpec().stages, _stageKnobs, getSourceInput(), query);
        dropMaskMixIfOff(&plan);

        return plan;
    }
    const CompositeInputs inputs = opInputsForPlane(query.time, query.view, query.plane);
    StagePlan plan = resolveGpuStagePlan(*self, imagePipelineSpec().stages, _stageKnobs, inputs.blend(), query);
    dropMaskMixIfOff(&plan);
    resolveStageSources(*this, nodeSpec(), inputs, &plan);
    plan.plane = query.plane;
    resolveStageSourcesLayers(*self, &plan);

    return plan;
}

StagePlan
StagedImageEffect::resolveRenderPlan(double time,
                                     ViewIdx view,
                                     const std::bitset<4>& processChannels)
{
    StagePlan plan = resolveStagePlan(*this, imagePipelineSpec().stages, _stageKnobs, getSourceInput(), time, view, processChannels);
    dropMaskMixIfOff(&plan);

    return plan;
}

bool
StagedImageEffect::canRenderOnGpu(const GpuQuery& query) const
{
    if (rawStageError(query.time, query.view) || opError(query.time, query.view)) {
        return false;
    }
    const OpKind kind = imagePipelineSpec().op;

    if (kind == OpKind::Passes) {
        ImageLayerDesc sourceLayer;

        return opPassesOnGpu() && opPassesSourceLayer(query.plane, query.time, query.view, &sourceLayer) && canRecordPassesGpu(resolveGpuPlan(query), query, opPasses(query.time, query.view, query.mappedScale), sourceLayer);
    }
    if (kind == OpKind::Resample) {
        return opResamplesOnGpu() && canRecordResampleGpu(*this, resolveGpuPlan(query), query, opResample(query.time, query.view, query.mappedScale));
    }
    if (kind == OpKind::Custom) {
        return canRenderOpOnGpu(query);
    }
    if ((kind != OpKind::Point) && (kind != OpKind::Composite)) {
        return false;
    }
    const StagePlan plan = resolveGpuPlan(query);
    if (!canRunStagesGpu(plan, query) || ((kind == OpKind::Composite) && !canRunStageSourcesGpu(plan, query))) {
        return false;
    }

    const GpuOpRef op = gpuOp(query.time, query.view, query.mappedScale);
    if ((kind == OpKind::Composite) && (op.kind != GpuOpRef::Kind::Kernel)) {
        return false;
    }
    if (kind == OpKind::Point) {
        const bool custom = (op.kind == GpuOpRef::Kind::Custom);
        if (custom != isCustomPointOpGpu()) {
            return false;
        }
        if (custom) {
            return op.acceptsComponents(query.nComps) && canRenderOpOnGpu(query);
        }
    }

    return op.acceptsComponents(query.nComps) && canRecordGpuOp(op, _gpuShaderGate, getNode());
}

bool
StagedImageEffect::isCustomPointOpGpu() const
{
    return (imagePipelineSpec().op == OpKind::Point) && imagePipelineSpec().stages.empty() && opRendersCustomGpu();
}

RectI
StagedImageEffect::getGpuInputRoI(int inputNb,
                                  double time,
                                  ViewIdx view,
                                  const RectI& outputRect,
                                  const RenderScale& scale) const
{
    const OpKind kind = imagePipelineSpec().op;
    const int source = getSourceInput();

    if ((inputNb == source) && (kind == OpKind::Passes)) {
        return passListSourceRoI(outputRect, opPasses(time, view, scale));
    }
    if ((inputNb != source) && (kind == OpKind::Passes) && isAuxInput(*nodeSpec(), inputNb)) {
        return stretchGpuInputRoI(*this, inputNb, getInputReadTimes(inputNb, time, view), [&](double t) { return inputEdgeMode(inputNb, t, view); }, view, opPassesInputRoI(inputNb, time, view, outputRect, scale), scale);
    }
    if ((inputNb == getMaskInput()) && (kind == OpKind::Passes)) {
        const PassList list = opPasses(time, view, scale);
        if (list.opMask) {
            return stretchGpuInputRoI(*this, inputNb, getInputReadTimes(inputNb, time, view), [&](double t) { return inputEdgeMode(inputNb, t, view); }, view, passListSourceRoI(outputRect, list), scale);
        }
    }
    RectI roi;
    RenderScale roiScale = scale;
    if ((inputNb == source) && (kind == OpKind::Resample) && opResamplesOnGpu()) {
        roi = resampleGpuSourceRoI(*this, source, time, view, outputRect, scale);
    } else if ((kind == OpKind::Custom) || isCustomPointOpGpu()) {
        roi = getOpGpuInputRoI(inputNb, time, view, outputRect, scale);
        roiScale = getOpGpuInputScale(inputNb, time, view, scale);
    } else {
        roi = NativeEffectBase::getGpuInputRoI(inputNb, time, view, outputRect, scale);
    }

    return stretchGpuInputRoI(*this, inputNb, getInputReadTimes(inputNb, time, view), [&](double t) { return inputEdgeMode(inputNb, t, view); }, view, roi, roiScale);
}

NativeEffectBase::GpuScratchEstimate
StagedImageEffect::getGpuScratchEstimate(double time,
                                         ViewIdx view,
                                         const RenderScale& scale,
                                         std::uint64_t maxScratchBytes) const
{
    if (imagePipelineSpec().op != OpKind::Passes) {
        return GpuScratchEstimate();
    }
    std::shared_ptr<const PassList> list = std::make_shared<const PassList>(opPasses(time, view, scale));
    if (!list->gpuScratchBytes) {
        return GpuScratchEstimate();
    }

    return [list, maxScratchBytes](const RectI& outputRect) {
        return list->gpuScratchBytes(outputRect, passListSourceRoI(outputRect, *list), maxScratchBytes);
    };
}

bool
StagedImageEffect::getGpuInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const
{
    const OpKind kind = imagePipelineSpec().op;

    if ((kind == OpKind::Custom) || isCustomPointOpGpu()) {
        return getOpGpuInputLayer(inputNb, plane, time, view, layer);
    }
    if ((kind != OpKind::Point) && (kind != OpKind::Composite) && (kind != OpKind::Passes) && ((kind != OpKind::Resample) || !opResamplesOnGpu())) {
        return false;
    }
    if ((kind == OpKind::Passes) && (inputNb != getSourceInput()) && isAuxInput(*nodeSpec(), inputNb)) {
        return opPassesInputLayer(inputNb, plane, time, view, layer);
    }
    if ((kind == OpKind::Passes) && (inputNb == getSourceInput())) {
        return opPassesSourceLayer(plane, time, view, layer);
    }
    stageGpuInputLayer(*this, inputNb, plane, time, view, layer);
    if ((kind == OpKind::Composite) && !isInputMask(inputNb)) {
        // Resolving only reads knobs and the node's inputs' layers.
        StagedImageEffect* self = const_cast<StagedImageEffect*>(this);
        StagePlan plan = resolveSourcesPlan(time, view, plane);
        resolveStageSourcesLayers(*self, &plan);
        *layer = stageGpuSourceInputLayer(plan, inputNb, plane);
    }

    return true;
}

CompositeInputs
StagedImageEffect::opInputsForPlane(double time,
                                    ViewIdx view,
                                    const ImageLayerDesc& plane) const
{
    CompositeInputs inputs = opInputs(time, view);

    adjustInputsForPlane(plane, time, view, &inputs);

    return inputs;
}

StagePlan
StagedImageEffect::resolveSourcesPlan(double time,
                                      ViewIdx view,
                                      const ImageLayerDesc& plane) const
{
    StagePlan plan;
    const CompositeInputs inputs = opInputsForPlane(time, view, plane);

    plan.time = time;
    plan.view = view;
    plan.sourceInput = inputs.blend();
    plan.plane = plane;
    plan.edgeMode = resolveInputEdgeMode(*this, imagePipelineSpec().stages, _stageKnobs, plan.sourceInput, plan.sourceInput, time, view);
    resolveStageSources(*this, nodeSpec(), inputs, &plan);

    return plan;
}

bool
StagedImageEffect::getGpuExtraInputLayers(int inputNb,
                                          const ImageLayerDesc& plane,
                                          double time,
                                          ViewIdx view,
                                          std::vector<ImageLayerDesc>* layers) const
{
    if (imagePipelineSpec().op != OpKind::Composite) {
        return true;
    }
    // Resolving only reads knobs and the node's inputs' layers.
    StagedImageEffect* self = const_cast<StagedImageEffect*>(this);

    return stageSourcesGpuLayers(*self, resolveSourcesPlan(time, view, plane), inputNb, plane, time, view, layers);
}

void
StagedImageEffect::addInputLayersNeeded(double time,
                                        ViewIdx view,
                                        const std::list<ImageLayerDesc>& producedPlanes,
                                        EffectInstance::ComponentsNeededMap* comps)
{
    if (imagePipelineSpec().op != OpKind::Composite) {
        return;
    }
    std::vector<StagePlan> plans;
    plans.reserve(producedPlanes.size() + 1);
    plans.push_back(resolveSourcesPlan(time, view, ImageLayerDesc()));
    for (const ImageLayerDesc& plane : producedPlanes) {
        plans.push_back(resolveSourcesPlan(time, view, plane));
    }
    const int nInputs = getNInputs();
    for (const StagePlan& plan : plans) {
        for (int inputNb = 0; inputNb < nInputs; ++inputNb) {
            stageSourcesNeededLayers(*this, plan, inputNb, time, view, &(*comps)[inputNb]);
        }
    }
}

StatusEnum
StagedImageEffect::renderGpu(const GpuRenderArgs& args)
{
    const GpuQuery& query = args.query;
    const OpKind kind = imagePipelineSpec().op;

    // canRenderOnGpu() turns down every frame render() fails with an error, so one rendered here
    // has none and withdraws the error an earlier CPU frame posted.
    postStageError(std::nullopt);
    if (kind == OpKind::Passes) {
        ImageLayerDesc sourceLayer;
        if (!opPassesSourceLayer(query.plane, query.time, query.view, &sourceLayer)) {
            return eStatusFailed;
        }

        return recordPassesGpu(*this, resolveGpuPlan(query), args, opPassesAfterContinuation(query.time, query.view, query.mappedScale, args.continuationState), sourceLayer);
    }
    if (kind == OpKind::Resample) {
        if (!opResamplesOnGpu()) {
            return eStatusFailed;
        }

        return recordResampleGpu(*this, resolveGpuPlan(query), args, opResample(query.time, query.view, query.mappedScale));
    }
    if (kind == OpKind::Custom) {
        return renderOpGpu(args);
    }
    if ((kind != OpKind::Point) && (kind != OpKind::Composite)) {
        return eStatusFailed;
    }
    const StagePlan plan = resolveGpuPlan(query);
    const GpuOpRef op = gpuOp(query.time, query.view, query.mappedScale);
    if ((kind == OpKind::Point) && ((op.kind == GpuOpRef::Kind::Custom) || isCustomPointOpGpu())) {
        if ((op.kind != GpuOpRef::Kind::Custom) || !isCustomPointOpGpu() || !canRunStagesGpu(plan, query) || !op.acceptsComponents(query.nComps)) {
            return eStatusFailed;
        }

        return renderOpGpu(args);
    }
    if (!canRunStagesGpu(plan, query) || !op.acceptsComponents(query.nComps) || !canRecordGpuOp(op, _gpuShaderGate, getNode())) {
        return eStatusFailed;
    }
    if ((kind == OpKind::Composite) && (!canRunStageSourcesGpu(plan, query) || (op.kind != GpuOpRef::Kind::Kernel))) {
        return eStatusFailed;
    }

    return recordStagesGpu(plan, args, op);
}

bool
StagedImageEffect::gpuRecordsDraws(const GpuQuery& query) const
{
    const bool custom = (imagePipelineSpec().op == OpKind::Custom) || isCustomPointOpGpu();

    return custom && opGpuRecordsDraws(query);
}

StatusEnum
StagedImageEffect::prepareGpu(const GpuPrepareArgs& args,
                              std::shared_ptr<const void>* prepared)
{
    if ((imagePipelineSpec().op != OpKind::Custom) && !isCustomPointOpGpu()) {
        return eStatusOK;
    }

    return prepareOpGpu(args, prepared);
}

GpuStageSummary
StagedImageEffect::getGpuStageSummary(double time,
                                      ViewIdx view)
{
    StagePlan plan = resolveStagePlan(*this, imagePipelineSpec().stages, _stageKnobs, getBlendInput(time, view), time, view, std::bitset<4>());
    dropMaskMixIfOff(&plan);
    GpuStageSummary summary;

    summary.applyMask = plan.applyMask;
    summary.maskLayer = plan.maskLayer;
    summary.maskChannel = plan.maskChannel;
    summary.mix = plan.mix;
    summary.divisorLayer = plan.divisorLayer;
    summary.divisorChannel = plan.divisorChannel;

    return summary;
}

int
StagedImageEffect::getSourceInput() const
{
    const NodeSpec* spec = nodeSpec();

    return spec ? nodeSpecSourceInput(*spec) : 0;
}

int
StagedImageEffect::getBlendInput(double time,
                                 ViewIdx view) const
{
    if (imagePipelineSpec().op != OpKind::Composite) {
        return getSourceInput();
    }

    return opInputs(time, view).blend();
}

int
StagedImageEffect::getMaskInput() const
{
    return stageMaskInput(*this);
}

void
StagedImageEffect::addMaskMixKnobs(const KnobPagePtr& page)
{
    KnobBoolPtr maskInvert = createKnob<KnobBool>(std::string("Mask Invert"));

    maskInvert->setName(kOfxMaskInvertParamName);
    maskInvert->setHintToolTip(tr("When checked, the effect is fully applied where the mask is 0."));
    maskInvert->setDefaultValue(false);
    if (page) {
        page->addKnob(maskInvert);
    }
    _stageKnobs.maskInvert = maskInvert;

    KnobDoublePtr mix = createKnob<KnobDouble>(std::string("Mix"));
    mix->setName(kOfxMixParamName);
    mix->setHintToolTip(tr("Mix factor between the original and the transformed image."));
    mix->setDefaultValue(1.);
    mix->setIncrement(0.01);
    mix->setMinimum(0.);
    mix->setMaximum(1.);
    mix->setDisplayMinimum(0.);
    mix->setDisplayMaximum(1.);
    if (page) {
        page->addKnob(mix);
    }
    _stageKnobs.mix = mix;
}

KnobPagePtr
StagedImageEffect::createControlsPage()
{
    return createKnob<KnobPage>(tr("Controls"));
}

void
StagedImageEffect::addStageKnobs(const KnobPagePtr& page)
{
    if (imagePipelineSpec().stages.has(Stage::EdgeMode)) {
        _stageKnobs.edgeMode = createEdgeModeKnob(this, page, imagePipelineSpec().edgeModeDefaultsToBlack);
    }
    if (imagePipelineSpec().stages.has(Stage::MaskMix)) {
        addMaskMixKnobs(page);
    }
}

double
StagedImageEffect::getMixValue(double time,
                               ViewIdx view) const
{
    const KnobReader reader(time, view);

    return reader.valueOr(_stageKnobs.mix, 1.);
}

bool
StagedImageEffect::getMaskInvertValue(double time,
                                      ViewIdx view) const
{
    const KnobReader reader(time, view);

    return reader.valueOr(_stageKnobs.maskInvert, false);
}

ImageMetadata
StagedImageEffect::getSourceMetadata(double time,
                                     ViewIdx view) const
{
    const int source = getSourceInput();

    return (source >= 0) ? getInputMetadata(source, time, view) : ImageMetadata();
}

std::optional<std::string>
StagedImageEffect::rawStageError(double time,
                                 ViewIdx view) const
{
    const RawStageRequirement required = imagePipelineSpec().rawStage;

    if (required == RawStageRequirement::Any) {
        return std::nullopt;
    }
    const RawStageEnum expected = (required == RawStageRequirement::Prepared) ? eRawStagePrepared : eRawStageRaw;
    NodePtr node = getNode();

    return RawMetadata::requireStage(getSourceMetadata(time, view), expected, node ? node->getLabel_mt_safe() : getPluginLabel());
}

bool
StagedImageEffect::isMaskApplied() const
{
    return isStageMaskApplied(*this);
}

void
StagedImageEffect::dropMaskMixIfOff(StagePlan* plan) const
{
    if (!plan->stages.has(Stage::MaskMix) || appliesMaskMix(plan->time, plan->view)) {
        return;
    }
    plan->applyMask = false;
    plan->maskInput = -1;
    plan->maskChannel = -1;
    plan->maskLayer = ImageLayerDesc();
    plan->maskInvert = false;
    plan->mix = 1.;
}

void
StagedImageEffect::eraseUnreadMaskRoI(RoIMap* rois) const
{
    const int maskInput = getMaskInput();
    EffectInstancePtr mask = (maskInput >= 0) ? getInput(maskInput) : EffectInstancePtr();
    if (!mask) {
        return;
    }
    for (int i = 0; i < getNInputs(); ++i) {
        if ((i != maskInput) && (getInput(i) == mask)) {
            return;
        }
    }
    rois->erase(mask);
}

bool
StagedImageEffect::stageMaskApplied(double time,
                                    ViewIdx view) const
{
    return appliesMaskMix(time, view) && isMaskApplied();
}

double
StagedImageEffect::stageMixValue(double time,
                                 ViewIdx view) const
{
    return appliesMaskMix(time, view) ? getMixValue(time, view) : 1.;
}

PassContext
StagedImageEffect::getPassContext(double time,
                                  ViewIdx view,
                                  const RenderScale& scale) const
{
    PassContext context;
    const int source = getSourceInput();
    const double par = ((source >= 0) && getInput(source)) ? getRenderMetadata(time, view)->getPixelAspectRatio(source) : 0.;

    context.scale = scale;
    if (par != 0.) {
        context.pixelAspectRatio = par;
    }
    context.edgeMode = resolvedEdgeMode(time, view);

    return context;
}

StatusEnum
StagedImageEffect::getRegionOfDefinition(U64 hash,
                                         double time,
                                         const RenderScale& scale,
                                         ViewIdx view,
                                         RectD* rod)
{
    if (imagePipelineSpec().op == OpKind::Route) {
        const Route answer = route(time, view);
        EffectInstancePtr routed = (answer.kind == Route::Kind::Input) ? getInput(answer.inputNb) : EffectInstancePtr();

        if (answer.kind == Route::Kind::None) {
            return NativeEffectBase::getRegionOfDefinition(hash, time, scale, view, rod);
        }
        if (!routed) {
            *rod = RectD();

            return eStatusOK;
        }
        const RenderScale inputScale = routed->supportsRenderScale() ? scale : RenderScale::identity;
        bool isProjectFormat = false;
        const StatusEnum status = routed->getRegionOfDefinition_public(routed->getRenderHash(), answer.time, inputScale, view, rod, &isProjectFormat);
        // An input reports its empty region as a failure; it is still the region it routes to.
        if ((status == eStatusFailed) && rod->isNull()) {
            *rod = RectD();

            return eStatusOK;
        }

        return status;
    }

    const int source = getSourceInput();
    EffectInstancePtr input = (source >= 0) ? getInput(source) : EffectInstancePtr();

    if ((imagePipelineSpec().op == OpKind::Resample) && input) {
        return resampleRegionOfDefinition(*this, source, opResample(time, view, scale), getResampleRegionStages(time, view), time, scale, view, rod);
    }
    if ((imagePipelineSpec().op != OpKind::Passes) || !input) {
        return NativeEffectBase::getRegionOfDefinition(hash, time, scale, view, rod);
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    RectD srcRoD;
    bool isProjectFormat = false;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, &srcRoD, &isProjectFormat) == eStatusFailed) {
        return eStatusFailed;
    }
    const NodeMetadataConstPtr metadata = getRenderMetadata(time, view);
    const RectI srcRoDPixel = PassExec::toPixelEnclosing(srcRoD, scale, metadata->getPixelAspectRatio(source));

    RectI rodPixel = srcRoDPixel;
    bool changed = false;
    if (!PassExec::isEmptyRect(srcRoDPixel)) {
        // An identity op keeps the default region, whatever clipRegionOfDefinition() would do.
        if (isOpIdentity(time, scale, RectI(), view)) {
            return NativeEffectBase::getRegionOfDefinition(hash, time, scale, view, rod);
        }
        rodPixel = passListRoD(srcRoDPixel, opPasses(time, view, scale));
        changed = true;
    }
    if (clipRegionOfDefinition(time, scale, view, input, srcRoDPixel, &rodPixel)) {
        changed = true;
    }
    if (!changed) {
        return NativeEffectBase::getRegionOfDefinition(hash, time, scale, view, rod);
    }
    *rod = PassExec::toCanonical(rodPixel, scale, metadata->getPixelAspectRatio(-1));

    return eStatusOK;
} // StagedImageEffect::getRegionOfDefinition

void
StagedImageEffect::getRegionsOfInterest(double time,
                                        const RenderScale& scale,
                                        const RectD& outputRoD,
                                        const RectD& renderWindow,
                                        ViewIdx view,
                                        RoIMap* ret)
{
    NativeEffectBase::getRegionsOfInterest(time, scale, outputRoD, renderWindow, view, ret);
    if (imagePipelineSpec().stages.has(Stage::MaskMix) && !appliesMaskMix(time, view)) {
        eraseUnreadMaskRoI(ret);
    }

    const int source = getSourceInput();
    EffectInstancePtr input = (source >= 0) ? getInput(source) : EffectInstancePtr();
    if ((imagePipelineSpec().op == OpKind::Resample) && input) {
        resampleRegionsOfInterest(*this, source, opResample(time, view, scale), getResampleRegionStages(time, view), time, scale, renderWindow, view, ret);

        return;
    }
    if ((imagePipelineSpec().op != OpKind::Passes) || !input) {
        return;
    }
    const bool doMasking = stageMaskApplied(time, view);
    double mix = 1.;
    if (doMasking) {
        mix = stageMixValue(time, view);
        if (mix == 0.) {
            return;
        }
    }

    const double par = getRenderMetadata(time, view)->getPixelAspectRatio(source);
    const RectI rectPixel = PassExec::toPixelEnclosing(renderWindow, scale, par);
    const PassList list = opPasses(time, view, scale);
    RectD srcRoI = PassExec::toCanonical(passListSourceRoI(rectPixel, list), scale, par);
    if (doMasking && (mix != 1.)) {
        srcRoI.merge(renderWindow);
    }
    // An op that applies its mask itself reads it wherever it reads the source.
    EffectInstancePtr maskEffect = (doMasking && list.opMask) ? getInput(getMaskInput()) : EffectInstancePtr();
    if (maskEffect && (maskEffect != input)) {
        (*ret)[maskEffect] = srcRoI;
    }
    // The mask may be the same effect as the source, in which case both needs share one entry.
    RoIMap::iterator found = ret->find(input);
    if (found != ret->end()) {
        if (doMasking && (getInput(getMaskInput()) == input)) {
            srcRoI.merge(found->second);
        }
        found->second = srcRoI;
    } else {
        ret->insert(std::make_pair(input, srcRoI));
    }
} // StagedImageEffect::getRegionsOfInterest

void
StagedImageEffect::adjustInputRegionsOfInterest(double time,
                                                const RenderScale& scale,
                                                ViewIdx view,
                                                const InputMatrixMap* transforms,
                                                RoIMap* ret)
{
    clampStretchRegionsOfInterest(*this, scale, view, transforms, [&](int inputNb) { return getInputReadTimes(inputNb, time, view); }, [&](int inputNb, double t) { return inputEdgeMode(inputNb, t, view); }, ret);
}

std::vector<double>
StagedImageEffect::getInputReadTimes(int /*inputNb*/,
                                     double time,
                                     ViewIdx /*view*/) const
{
    return std::vector<double>(1, time);
}

EdgeMode
StagedImageEffect::inputEdgeMode(int inputNb,
                                 double time,
                                 ViewIdx view) const
{
    return resolveInputEdgeMode(*this, imagePipelineSpec().stages, _stageKnobs, getSourceInput(), inputNb, time, view);
}

EdgeMode
StagedImageEffect::resolvedEdgeMode(double time,
                                    ViewIdx view) const
{
    return inputEdgeMode(getSourceInput(), time, view);
}

std::optional<EdgeMode>
StagedImageEffect::getConcatenationEdgeMode(double time,
                                            ViewIdx view) const
{
    if (!opHasMatrix()) {
        return std::nullopt;
    }

    return opResample(time, view, RenderScale::identity).settings.edgeMode;
}

bool
StagedImageEffect::acceptsInverseWarpChain(int inputNb,
                                           double time,
                                           ViewIdx view) const
{
    if (!opHasMatrix() || (inputNb < 0) || (inputNb != getSourceInput())) {
        return false;
    }
    const Resampler::BlurSettings& blur = opResample(time, view, RenderScale::identity).settings.blur;

    return !blur.directionalBlur && ((blur.motionBlur == 0.) || (blur.shutter == 0.));
}

double
StagedImageEffect::getInverseWarpChainFilterSupport(int /*inputNb*/,
                                                    double time,
                                                    ViewIdx view) const
{
    if (!opHasMatrix()) {
        return 0.;
    }

    return Resampler::filterRoIExpansion(opResample(time, view, RenderScale::identity).settings.filter) + 0.5;
}

ResampleRegionStages
StagedImageEffect::getResampleRegionStages(double time,
                                           ViewIdx view) const
{
    ResampleRegionStages stages;

    stages.maskMix = imagePipelineSpec().stages.has(Stage::MaskMix);
    stages.passThrough = imagePipelineSpec().stages.has(Stage::PassThroughUnprocessed);
    if (stages.maskMix) {
        stages.doMasking = stageMaskApplied(time, view);
        stages.mix = stageMixValue(time, view);
    }
    stages.maskInput = getMaskInput();
    if (stages.passThrough) {
        // A node without a Channels knob processes every channel.
        KnobChannelSetPtr channels = std::dynamic_pointer_cast<KnobChannelSet>(getKnobByName(kNodeParamChannelSet));
        if (channels) {
            stages.readsUnprocessed = true;
            for (const ResolvedLayer& layer : channels->resolve(std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()))) {
                if (layer.desc.isColorLayer()) {
                    stages.readsUnprocessed = !layer.channels.all();
                    break;
                }
            }
        }
    }

    return stages;
}

bool
StagedImageEffect::getInputsHoldingTransform(std::list<int>* inputs) const
{
    const int source = getSourceInput();

    if (!inputs || !opHasMatrix() || (source < 0)) {
        return false;
    }
    inputs->push_back(source);

    return true;
}

bool
StagedImageEffect::getCanTransform() const
{
    // Mask and mix are no matrix, so a node with them only applies the transforms upstream.
    return opHasMatrix() && !imagePipelineSpec().stages.has(Stage::MaskMix) && opCanConcatenate();
}

StatusEnum
StagedImageEffect::getTransform(double time,
                                const RenderScale& renderScale,
                                bool draftRender,
                                ViewIdx view,
                                EffectInstancePtr* inputToTransform,
                                Transform::Matrix3x3* transform)
{
    if (imagePipelineSpec().op != OpKind::Resample) {
        return NativeEffectBase::getTransform(time, renderScale, draftRender, view, inputToTransform, transform);
    }

    const ResampleRequest request = opResample(time, view, renderScale);
    // Masked or mixed, the output is no single translation of the source.
    if ((request.form == ResampleRequest::Form::Offset) && (isMaskApplied() || (getMixValue(time, view) != 1.))) {
        return eStatusReplyDefault;
    }

    return resampleTransform(*this, getSourceInput(), request, time, view, renderScale, draftRender, inputToTransform, transform);
}

StatusEnum
StagedImageEffect::getOverlayTransform(double time,
                                       const RenderScale& renderScale,
                                       bool draftRender,
                                       ViewIdx view,
                                       EffectInstancePtr* inputToTransform,
                                       Transform::Matrix3x3* transform)
{
    if (imagePipelineSpec().op != OpKind::Resample) {
        return NativeEffectBase::getOverlayTransform(time, renderScale, draftRender, view, inputToTransform, transform);
    }
    if (isMaskApplied() || (getMixValue(time, view) == 0.)) {
        return eStatusReplyDefault;
    }

    return resampleTransform(*this, getSourceInput(), opResample(time, view, renderScale), time, view, renderScale, draftRender, inputToTransform, transform);
}

FramesNeededMap
StagedImageEffect::getFramesNeeded(double time,
                                   ViewIdx view)
{
    // Whatever the op kind, an answer other than None is the identity isIdentity() reports, at
    // the time route() chose, which is what the scheduler must plan.
    const Route answer = route(time, view);
    if (answer.kind == Route::Kind::None) {
        return NativeEffectBase::getFramesNeeded(time, view);
    }
    FramesNeededMap ret;
    if ((answer.kind == Route::Kind::Input) && getInput(answer.inputNb)) {
        RangeD range;
        range.min = range.max = answer.time;
        FrameRangesMap viewRanges;
        viewRanges.insert(std::make_pair(view, std::vector<RangeD>(1, range)));
        ret.insert(std::make_pair(answer.inputNb, viewRanges));
    }

    return ret;
}

ImageMetadata
StagedImageEffect::deriveOutputMetadata(double time,
                                        ViewIdx view)
{
    if (imagePipelineSpec().op != OpKind::Route) {
        return NativeEffectBase::deriveOutputMetadata(time, view);
    }
    const Route answer = route(time, view);
    switch (answer.kind) {
    case Route::Kind::Input:

        return getInputMetadata(answer.inputNb, answer.time, view);
    case Route::Kind::Black:

        return ImageMetadata();
    case Route::Kind::None:
        break;
    }

    return NativeEffectBase::deriveOutputMetadata(time, view);
}

StatusEnum
StagedImageEffect::getPreferredMetadataAt(double time,
                                          ViewIdx view,
                                          NodeMetadata& metadata)
{
    const EdgeModeChoice choice = imagePipelineSpec().stages.has(Stage::EdgeMode) ? readEdgeModeChoice(_stageKnobs.edgeMode, time, view) : EdgeModeChoice::Input;
    if (route(time, view).kind != Route::Kind::Black) {
        // Under Input the default derivation already carries the source's mode.
        if (choice != EdgeModeChoice::Input) {
            metadata.setEdgeMode(resolveEdgeMode(choice, EdgeMode::Stretch));
        }

        return eStatusOK;
    }
    // The defaults come from whichever inputs are connected, which a Black answer reads none of.
    Format projectFormat;
    getApp()->getProject()->getProjectDefaultFormat(&projectFormat);
    metadata.setNComps(-1, 4);
    metadata.setComponentsType(-1, eImageComponentsTypeColor);
    metadata.setBitDepth(-1, eImageBitDepthFloat);
    metadata.setPixelAspectRatio(-1, projectFormat.getPixelAspectRatio());
    metadata.setOutputFormat(projectFormat);
    metadata.setOutputFormatFromProject(true);
    // A constant black image reads no input, so like any source it carries no edge of an input's.
    metadata.setEdgeMode(resolveEdgeMode(choice, EdgeMode::Stretch));

    return eStatusOK;
}

bool
StagedImageEffect::presentsOnlyPassThroughLayers(double time,
                                                 ViewIdx view)
{
    return route(time, view).kind == Route::Kind::Input;
}

bool
StagedImageEffect::isIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view,
                              double* inputTime,
                              ViewIdx* inputView,
                              int* inputNb)
{
    // A source at the wrong raw stage must reach render() and fail there, not pass through.
    if (rawStageError(time, view)) {
        return false;
    }
    if (NativeEffectBase::isIdentity(time, scale, roi, view, inputTime, inputView, inputNb)) {
        return true;
    }

    *inputTime = time;
    *inputView = view;
    *inputNb = getBlendInput(time, view);

    const bool maskMix = imagePipelineSpec().stages.has(Stage::MaskMix);
    if (maskMix && (stageMixValue(time, view) == 0.)) {
        return true;
    }
    // A Divisor stage's op multiplies or divides by its divisor, which is 1 when none is picked.
    if (imagePipelineSpec().stages.has(Stage::Divisor)) {
        NodePtr node = getNode();
        KnobChannelSelectPtr divisor = node ? node->getUnPremultBySelector() : KnobChannelSelectPtr();
        if (!divisor || divisor->isNone()) {
            return true;
        }
    }
    if (isOpIdentity(time, scale, roi, view)) {
        return true;
    }

    // A mask that does not reach the window leaves the source unchanged there; an inverted
    // one applies the effect in full instead.
    if (maskMix && stageMaskApplied(time, view) && !getMaskInvertValue(time, view) && stageMaskMissesWindow(*this, getMaskInput(), time, scale, roi, view)) {
        return true;
    }

    return false;
} // StagedImageEffect::isIdentity

bool
StagedImageEffect::postStageError(const std::optional<std::string>& error)
{
    if (error) {
        {
            std::lock_guard<std::mutex> lock(_stageErrorMutex);
            _postedStageError = *error;
        }
        setPersistentMessage(eMessageTypeError, *error);

        return false;
    }
    std::string posted;
    {
        std::lock_guard<std::mutex> lock(_stageErrorMutex);
        posted.swap(_postedStageError);
    }
    NodePtr node = getNode();
    // Only the message this check posted is cleared; another one stays the user's to read.
    if (!posted.empty() && node) {
        QString current;
        int type = 0;
        node->getPersistentMessage(&current, &type, false);
        if (current == QString::fromUtf8(posted.c_str())) {
            node->clearPersistentMessage(false);
        }
    }

    return true;
}

StatusEnum
StagedImageEffect::render(const RenderActionArgs& args)
{
    const bool checksRawStage = (imagePipelineSpec().rawStage != RawStageRequirement::Any);
    const bool composite = (imagePipelineSpec().op == OpKind::Composite);

    if (!composite) {
        if (checksRawStage && !postStageError(rawStageError(args.time, args.view))) {
            return eStatusFailed;
        }

        return renderOp(args, resolveRenderPlan(args.time, args.view, args.processChannels));
    }
    const ImageLayerDesc plane = args.outputLayers.empty() ? ImageLayerDesc() : args.outputLayers.front().first;
    std::optional<std::string> error;
    const StagePlan plan = resolveCompositeRenderPlan(args.time, args.view, plane, args.processChannels, &error);
    if (!postStageError(error)) {
        return eStatusFailed;
    }

    return renderOp(args, plan);
}

StagePlan
StagedImageEffect::resolveCompositeRenderPlan(double time,
                                              ViewIdx view,
                                              const ImageLayerDesc& plane,
                                              const std::bitset<4>& processChannels,
                                              std::optional<std::string>* error)
{
    const CompositeInputs inputs = opInputsForPlane(time, view, plane);
    StagePlan plan = resolveStagePlan(*this, imagePipelineSpec().stages, _stageKnobs, inputs.blend(), time, view, processChannels);
    dropMaskMixIfOff(&plan);
    resolveStageSources(*this, nodeSpec(), inputs, &plan);
    plan.plane = plane;
    *error = (imagePipelineSpec().rawStage != RawStageRequirement::Any) ? rawStageError(time, view) : std::nullopt;
    if (!*error) {
        *error = opError(time, view);
    }
    if (!*error) {
        *error = stageSourcesError(*this, plan, time, view);
    }

    return plan;
}

NATRON_NAMESPACE_EXIT
