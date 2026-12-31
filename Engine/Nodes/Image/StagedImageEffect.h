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

#ifndef Engine_Nodes_Image_StagedImageEffect_h
#define Engine_Nodes_Image_StagedImageEffect_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <concepts>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Image/ImagePipelineSpec.h"
#include "Engine/Nodes/Image/Op.h"
#include "Engine/Nodes/Image/PassExecutor.h"
#include "Engine/Nodes/Image/ResampleExecutor.h"
#include "Engine/Nodes/Image/StagePlan.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/Transform.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Base for flat 2D native image nodes described by a NodeSpec and an ImagePipelineSpec:
 * float-only, tile-capable, multi-resolution, render scale supported, and FullySafe.
 *
 * The host's side of the node is fixed here and follows the pipeline spec: the layer knob, the
 * channel checkboxes, the "(Un)premult by" selector, and how render() and isIdentity() wrap the
 * op. A node supplies only its op, through renderOp() and isOpIdentity(), which ImageNode
 * implements from an Op type.
 *
 * Identity is composed: a route() other than None, then, with the MaskMix stage, a mix of 0,
 * then the op's own identity, then, with the MaskMix stage, a non-inverted mask whose region
 * misses the window. Every stage identity is one of the blend input (getBlendInput()) at the same
 * time.
 *
 * A Composite op folds the inputs its inputs() names for each evaluation, and names the input
 * the stages blend against, its base input unless it says otherwise.
 *
 * A Passes op also gives the node its regions: the source's region of interest is the window
 * grown by the halo of the op's passes, and the region of definition the source's grown by their
 * spread, which clipRegionOfDefinition() may then narrow.
 *
 * A Route op renders nothing: route() makes the node an identity everywhere, and its region of
 * definition, frames needed and metadata are those of the input it routes to, or empty for
 * Black. Its render() fails, as the engine never calls it for an identity.
 *
 * A Resample op gives the node its regions through ResampleExecutor, and, for the matrix form,
 * the transform concatenation answers: the node applies the transforms the host concatenates into
 * its source, and offers its own matrix unless it has the MaskMix stage. It renders on the CPU,
 * and on the GPU too when the op opts in (GpuResampleOp).
 **/
class StagedImageEffect
    : public NativeEffectBase {
public:
    explicit StagedImageEffect(NodePtr node);

    virtual ~StagedImageEffect();

    /**
     * @brief How the host runs this node. Must outlive the node and never change.
     **/
    virtual const ImagePipelineSpec& imagePipelineSpec() const WARN_UNUSED_RETURN = 0;

    virtual bool supportsTiles() const OVERRIDE WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool supportsMultiResolution() const OVERRIDE WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE WARN_UNUSED_RETURN
    {
        return eRenderSafetyFullySafe;
    }

    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE;
    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE;

    virtual bool wantsHostUnPremultSelector() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool rendersUnprocessedChannels() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual LayerKnobSpec getLayerKnobSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool defaultProcessesAllLayers() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isHostChannelSelectorSupported(bool* defaultR,
                                                bool* defaultG,
                                                bool* defaultB,
                                                bool* defaultA) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::optional<OpKind> opKind() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The StagePlan render() runs for a Composite op rendering plane at time and view with
     * processChannels, and in error the error render() would post and fail with instead, or
     * nullopt.
     **/
    StagePlan resolveCompositeRenderPlan(double time,
                                         ViewIdx view,
                                         const ImageLayerDesc& plane,
                                         const std::bitset<4>& processChannels,
                                         std::optional<std::string>* error) WARN_UNUSED_RETURN;

    /**
     * @brief For a Point op, whether the GPU executor can run the StagePlan of query
     * (canRunStagesGpu()) and the op's gpu() description at the query's time, view and scale names work
     * the device runs for pixels of the query's component count. A runtime shader that does not build is reported once and never built
     * again for this node. For a Composite op with gpu() (GpuCompositeOp), the same with its
     * inputs (canRunStageSourcesGpu()) and a registry kernel. For a Passes op, canRecordPassesGpu() with the op's passes at the
     * query's time, view and scale and the source layer opPassesSourceLayer() gives. For a Resample op that opts into the GPU, canRecordResampleGpu()
     * with the op's request at the query's time, view and scale. For a Custom op,
     * canRenderOpOnGpu(). For a Point op with no stages whose node opts into opRendersCustomGpu()
     * (a custom Point op), the same as a Custom op once gpu() is Custom and accepts the query's
     * component count. A Point op whose gpu() is Custom without that opt-in, or that opts in and
     * whose gpu() is anything else, stays on the CPU, as does every other op.
     **/
    virtual bool canRenderOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief When inputNb is the source, at time and view: for a Passes op, outputRect
     * grown by the halo of the op's passes; for a Resample op that opts into the GPU,
     * resampleGpuSourceRoI(). For an Aux input of a Passes op, opPassesInputRoI(). For a Custom
     * op or a custom Point op, getOpGpuInputRoI() for any input. outputRect otherwise. A region
     * that misses a Stretch input then moves into it, as stretchGpuInputRoI() does at the region's
     * scale: getOpGpuInputScale() for a Custom op or a custom Point op, scale otherwise.
     **/
    virtual RectI getGpuInputRoI(int inputNb,
                                 double time,
                                 ViewIdx view,
                                 const RectI& outputRect,
                                 const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// For a Passes op whose list sets gpuScratchBytes, that list's over each output rect and the source window it reads for it.
    virtual GpuScratchEstimate getGpuScratchEstimate(double time,
                                                     ViewIdx view,
                                                     const RenderScale& scale,
                                                     std::uint64_t maxScratchBytes) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief For a Route op, the region of the input route() chooses, at the time it chooses,
     * and an empty region for Black or an unconnected input.
     * For a Resample op with a connected source, resampleRegionOfDefinition() with the mask and
     * mix the MaskMix stage applies.
     * For a Passes op with a connected source whose region is not empty: the default
     * region when the op is an identity, else the source's region grown by the spread of the op's
     * passes (passListRoD()). Then clipRegionOfDefinition() may change it; the default region when
     * neither did, and for every other op kind.
     **/
    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief For a Point, Composite or Passes op, or a Resample op that opts into the GPU, the layer
     * its plane is read in, except for the mask input, which is read in the layer its mask channel
     * resolves in, a Composite input read in a selected colour layer of another colour layout, which
     * is read in that layer (stageGpuSourceInputLayer()), a Passes op's source, which
     * opPassesSourceLayer() chooses, and an Aux input of a Passes op, which opPassesInputLayer()
     * chooses. For a Custom op or a custom Point op, getOpGpuInputLayer(). False for every other
     * op.
     **/
    virtual bool getGpuInputLayer(int inputNb,
                                  const ImageLayerDesc& plane,
                                  double time,
                                  ViewIdx view,
                                  ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief For a Composite op, the layers beyond plane its inputs read input inputNb in on the
     * GPU (stageSourcesGpuLayers()): selected layers and alpha layers. None for every other op.
     **/
    virtual bool getGpuExtraInputLayers(int inputNb,
                                        const ImageLayerDesc& plane,
                                        double time,
                                        ViewIdx view,
                                        std::vector<ImageLayerDesc>* layers) const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief For a Composite op, the selected layers and alpha layers its inputs read
     * (stageSourcesNeededLayers()) for its selected plane and for each of producedPlanes, so that
     * the request pass plans them upstream.
     **/
    virtual void addInputLayersNeeded(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& producedPlanes,
                                      EffectInstance::ComponentsNeededMap* comps) OVERRIDE;

    /**
     * @brief Records a Point or Composite op's gpu() description through the StagePlan of
     * args.query with recordStagesGpu(), a Passes op's passes with recordPassesGpu(), or a Resample op's request
     * with recordResampleGpu(), or a Custom op's or a custom Point op's work with renderOpGpu().
     * Only called when canRenderOnGpu() accepted args.query.
     **/
    virtual StatusEnum renderGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief For a Custom op or a custom Point op, opGpuRecordsDraws(). False for every other op.
     **/
    virtual bool gpuRecordsDraws(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief For a Custom op or a custom Point op, prepareOpGpu(). OK with nothing for every other
     * op.
     **/
    virtual StatusEnum prepareGpu(const GpuPrepareArgs& args,
                                  std::shared_ptr<const void>* prepared) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual GpuStageSummary getGpuStageSummary(double time,
                                               ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief For a matrix-form Resample op, the source input; false for every other op.
     **/
    virtual bool getInputsHoldingTransform(std::list<int>* inputs) const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief For a matrix-form Resample op without the MaskMix stage, whether the op lets the node
     * offer its matrix (true unless the op's canConcatenate() says otherwise); false for every
     * other op.
     **/
    virtual bool getCanTransform() const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief For a Resample op, resampleTransform() at time, view and renderScale; the default
     * reply for every other op, and for the offset form while a mask is applied or mix is not 1.
     **/
    virtual StatusEnum getTransform(double time,
                                    const RenderScale& renderScale,
                                    bool draftRender,
                                    ViewIdx view,
                                    EffectInstancePtr* inputToTransform,
                                    Transform::Matrix3x3* transform) OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief For a Resample op, resampleTransform() at time, view and renderScale unless a mask
     * applies or the mix is 0, whatever the mix otherwise; getTransform() for every other op.
     **/
    virtual StatusEnum getOverlayTransform(double time,
                                           const RenderScale& renderScale,
                                           bool draftRender,
                                           ViewIdx view,
                                           EffectInstancePtr* inputToTransform,
                                           Transform::Matrix3x3* transform) OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief The input a Point, Passes or Resample op reads and the stages blend against: the
     * first Source input of nodeSpec(), -1 when it has none, and input 0 for a node without a
     * spec.
     **/
    int getSourceInput() const WARN_UNUSED_RETURN;

    /**
     * @brief The input the stages blend against and every composed identity answers at time and
     * view: the blend input a Composite op's inputs() name, else getSourceInput().
     **/
    int getBlendInput(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The input the MaskMix stage reads as its mask: the first input described as a mask,
     * or -1.
     **/
    int getMaskInput() const WARN_UNUSED_RETURN;

protected:
    /**
     * @brief Declares maskInvert (false) and mix (1, range 0..1) with the OpenFX names, labels
     * and hints, and adds them to page. The host moves both to the end of the page.
     **/
    void addMaskMixKnobs(const KnobPagePtr& page);

    /**
     * @brief The page the op's knobs go on, which ImageNode creates before its op's knobs.
     **/
    KnobPagePtr createControlsPage();

    /**
     * @brief Adds the stage knobs the pipeline spec asks for to page, after the op's knobs.
     **/
    void addStageKnobs(const KnobPagePtr& page);

    double getMixValue(double time, ViewIdx view) const WARN_UNUSED_RETURN;
    bool getMaskInvertValue(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The metadata of getSourceInput() at time and view, empty when nothing is connected
     * to it. What an op's bake(reader, source) receives; a Custom op reads it here.
     **/
    ImageMetadata getSourceMetadata(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether the MaskMix stage reads a mask: the mask input is connected and enabled.
     **/
    bool isMaskApplied() const WARN_UNUSED_RETURN;

    /**
     * @brief What a Passes op's passes, or a scaled Point op's members, are built for at scale: the
     * scale, and the pixel aspect ratio of the source input when it is connected and has one.
     **/
    PassContext getPassContext(double time, ViewIdx view, const RenderScale& scale) const WARN_UNUSED_RETURN;

    /**
     * @brief For a Passes op, the default regions of interest, with the source's replaced by the
     * window grown by the halo of the op's passes, merged with the window under a mask with a mix
     * other than 1. A mask with a mix of 0 keeps the defaults, as does every other op kind except
     * Resample, whose source entry resampleRegionsOfInterest() replaces.
     **/
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE;

    /**
     * @brief Moves the regions of interest of Stretch inputs that miss their input into it, as
     * clampStretchRegionsOfInterest() does, so a read past the edge has the edge to repeat.
     * Under concatenation the regions are already in the space of the effect the input fetches
     * from, and that effect's region bounds them.
     **/
    virtual void adjustInputRegionsOfInterest(double time,
                                              const RenderScale& scale,
                                              ViewIdx view,
                                              const InputMatrixMap* transforms,
                                              RoIMap* ret) OVERRIDE;

    /**
     * @brief The times a render at time and view reads input inputNb at, each read past its image
     * by inputEdgeMode() at that time; the regions of interest of a Stretch input hold the edge
     * band of its region at every one of them. time alone by default.
     **/
    virtual std::vector<double> getInputReadTimes(int inputNb, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The edge mode the node reads inputNb under at time and view: for the source with the
     * EdgeMode stage, the Edge Mode knob resolved against the source's mode; the input's own
     * mode otherwise, Stretch with nothing connected.
     **/
    EdgeMode inputEdgeMode(int inputNb, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief inputEdgeMode() of the source: the mode the op samples under, and with the EdgeMode
     * stage the one the output carries.
     **/
    EdgeMode resolvedEdgeMode(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief For an op with a matrix, the edge mode opResample() samples under; none otherwise.
     **/
    virtual std::optional<EdgeMode> getConcatenationEdgeMode(double time,
                                                             ViewIdx view) const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief For an op with a matrix, its source unless the op blurs over several matrices: the
     * CPU resample maps each pixel centre through one matrix and then the chain.
     **/
    virtual bool acceptsInverseWarpChain(int inputNb,
                                         double time,
                                         ViewIdx view) const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief The radius of opResample()'s filter.
     **/
    virtual double getInverseWarpChainFilterSupport(int inputNb,
                                                    double time,
                                                    ViewIdx view) const OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief Where route() chooses an input, whatever the op kind, only that input at the time
     * it chooses, and no input where it answers Black; the default where it answers None.
     **/
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief For a Route op, the metadata of the input route() chooses, at the time it chooses,
     * and none for Black; the upstream metadata for every other op kind.
     **/
    virtual ImageMetadata deriveOutputMetadata(double time,
                                               ViewIdx view) OVERRIDE WARN_UNUSED_RETURN;

    /**
     * @brief Whether route() chooses an input at time and view, whatever the op kind.
     **/
    virtual bool presentsOnlyPassThroughLayers(double time,
                                               ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Where route() answers Black, RGBA float at the project format and PAR, as a node
     * with no input answers; the identity rule covers an Input answer, and None keeps the
     * default derivation. With the EdgeMode stage, a forced Edge Mode is the output's edge mode.
     * A node with that stage that overrides this calls it first.
     **/
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE;

    virtual bool isIdentity(double time,
                            const RenderScale& scale,
                            const RectI& roi,
                            ViewIdx view,
                            double* inputTime,
                            ViewIdx* inputView,
                            int* inputNb) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Resolves the StagePlan once, with a Composite op's inputs, and hands it to
     * renderOp().
     **/
    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view)
        = 0;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan)
        = 0;

    /**
     * @brief Whether the MaskMix stage blends the op's result with the source at time and view.
     * When false, every plan the CPU and GPU executors run, and the stage's identity and region
     * logic, see no mask and a mix of 1, whatever the Mask input and the Mix knob; the processed
     * channels and the unprocessed pass-through are unchanged. The default is true.
     **/
    virtual bool appliesMaskMix(double /*time*/,
                                ViewIdx /*view*/) const WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual GpuOpRef gpuOp(double /*time*/,
                           ViewIdx /*view*/,
                           const RenderScale& /*scale*/) const WARN_UNUSED_RETURN
    {
        return GpuOpRef::none();
    }

    virtual PassList opPasses(double /*time*/,
                              ViewIdx /*view*/,
                              const RenderScale& /*scale*/) const WARN_UNUSED_RETURN
    {
        return PassList();
    }

    /**
     * @brief The passes renderGpu() records for a Passes op whose render continuation probe returned
     * continuationState: what the probe read may leave less to do than opPasses() plans, down to an empty
     * list, which records the source through. The default is opPasses().
     **/
    virtual PassList opPassesAfterContinuation(double time,
                                               ViewIdx view,
                                               const RenderScale& scale,
                                               const std::shared_ptr<const void>& /*continuationState*/) const WARN_UNUSED_RETURN
    {
        return opPasses(time, view, scale);
    }

    virtual ResampleRequest opResample(double /*time*/,
                                       ViewIdx /*view*/,
                                       const RenderScale& /*scale*/) const WARN_UNUSED_RETURN
    {
        return ResampleRequest();
    }

    virtual CompositeInputs opInputs(double /*time*/,
                                     ViewIdx /*view*/) const WARN_UNUSED_RETURN
    {
        return CompositeInputs();
    }

    /**
     * @brief Rewrites a Composite op's inputs for rendering plane, one of the planes
     * addProducedPlanes() declares; called with an empty plane when none is known. Leaves them
     * by default.
     **/
    virtual void adjustInputsForPlane(const ImageLayerDesc& /*plane*/,
                                      double /*time*/,
                                      ViewIdx /*view*/,
                                      CompositeInputs* /*inputs*/) const
    {
    }

    /**
     * @brief A Composite op's error(params) at time and view, which fails the render with that
     * message; nullopt for an op without it or of another kind.
     **/
    virtual std::optional<std::string> opError(double /*time*/,
                                               ViewIdx /*view*/) const WARN_UNUSED_RETURN
    {
        return std::nullopt;
    }

    virtual bool opHasMatrix() const WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool opResamplesOnGpu() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief False for a Passes op that has no GPU path, which then stays on the CPU even when its
     * pass list is empty.
     **/
    virtual bool opPassesOnGpu() const WARN_UNUSED_RETURN
    {
        return true;
    }

    /**
     * @brief For a Passes op, the layer its GPU recorder reads Aux input inputNb in, which
     * PassGpuIO::inputs then holds. False when the recorder cannot read it, which keeps the node on
     * the CPU; plane by default.
     **/
    virtual bool opPassesInputLayer(int /*inputNb*/,
                                    const ImageLayerDesc& plane,
                                    double /*time*/,
                                    ViewIdx /*view*/,
                                    ImageLayerDesc* layer) const WARN_UNUSED_RETURN
    {
        *layer = plane;

        return true;
    }

    /**
     * @brief For a Passes op, the layer its GPU recorder reads the source input in to render
     * plane, which PassGpuIO::source then holds with PassGpuIO::sourceNComps components; plane by
     * default. For a layer other than plane the recorder must write the whole plane itself: the
     * Premult, MaskMix and PassThroughUnprocessed stages would read the source in another layer, so
     * none applies, and an empty pass list stays on the CPU. False keeps the plane on the CPU.
     **/
    virtual bool opPassesSourceLayer(const ImageLayerDesc& plane,
                                     double /*time*/,
                                     ViewIdx /*view*/,
                                     ImageLayerDesc* layer) const WARN_UNUSED_RETURN
    {
        *layer = plane;

        return true;
    }

    /**
     * @brief For a Passes op, the pixels of Aux input inputNb its GPU recorder reads to fill
     * outputRect, at time and view. outputRect by default.
     **/
    virtual RectI opPassesInputRoI(int /*inputNb*/,
                                   double /*time*/,
                                   ViewIdx /*view*/,
                                   const RectI& outputRect,
                                   const RenderScale& /*scale*/) const WARN_UNUSED_RETURN
    {
        return outputRect;
    }

    virtual bool opCanConcatenate() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief The answer must depend only on the query, the node's settings and its source
     * metadata.
     **/
    virtual bool canRenderOpOnGpu(const GpuQuery& /*query*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether the node built on a Point op with no stages renders it on the GPU through the
     * Custom hooks (canRenderOpOnGpu(), renderOpGpu() and those beside them) whenever its gpu() is
     * custom(); gpu() then returns custom() or none(). It must not change over the node's life: the
     * host routes the input RoI, layer, draw and prepare calls on it alone, without baking the op's
     * params, and renderGpu() falls back to the CPU when gpu() no longer returns custom(). False by
     * default.
     **/
    virtual bool opRendersCustomGpu() const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief Whether renderOpGpu() records draws for query, so that its region records on the
     * graphics queue. Answers as canRenderOpOnGpu() does, from the query and the node's settings
     * only; a node that draws also refuses in canRenderOpOnGpu() a device without
     * GpuDevice::rasterFloatBlend().
     **/
    virtual bool opGpuRecordsDraws(const GpuQuery& /*query*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief As NativeEffectBase::prepareGpu(), for a Custom op: what it puts in *prepared reaches every
     * renderOpGpu() call of the region run as GpuRenderArgs::prepared. OK with nothing by default.
     **/
    virtual StatusEnum prepareOpGpu(const GpuPrepareArgs& /*args*/,
                                    std::shared_ptr<const void>* /*prepared*/) WARN_UNUSED_RETURN
    {
        return eStatusOK;
    }

    /**
     * @brief Must fill args.output over the whole of args.outputRect. Only called when
     * canRenderOpOnGpu() accepted args.query.
     **/
    virtual StatusEnum renderOpGpu(const GpuRenderArgs& /*args*/) WARN_UNUSED_RETURN
    {
        return eStatusFailed;
    }

    virtual bool getOpGpuInputLayer(int /*inputNb*/,
                                    const ImageLayerDesc& /*plane*/,
                                    double /*time*/,
                                    ViewIdx /*view*/,
                                    ImageLayerDesc* /*layer*/) const WARN_UNUSED_RETURN
    {
        return false;
    }

    /**
     * @brief For a Custom op, the pixels of input inputNb that renderOpGpu() reads to fill
     * outputRect, at time and view. A region hands each strip of the node at least this much of
     * the input. outputRect by default.
     **/
    virtual RectI getOpGpuInputRoI(int /*inputNb*/,
                                   double /*time*/,
                                   ViewIdx /*view*/,
                                   const RectI& outputRect,
                                   const RenderScale& /*scale*/) const WARN_UNUSED_RETURN
    {
        return outputRect;
    }

    /**
     * @brief For a Custom op rendering at scale, the scale of the pixels getOpGpuInputRoI()
     * names for input inputNb, at which getGpuInputRoI() finds a Stretch input's edge. scale by
     * default.
     **/
    virtual RenderScale getOpGpuInputScale(int /*inputNb*/,
                                           double /*time*/,
                                           ViewIdx /*view*/,
                                           const RenderScale& scale) const WARN_UNUSED_RETURN
    {
        return scale;
    }

    /**
     * @brief The StagePlan the GPU executor runs for query.
     **/
    StagePlan resolveGpuPlan(const GpuQuery& query) const WARN_UNUSED_RETURN;

    /**
     * @brief The StagePlan render() hands a non-Composite op's renderOp() at time and view.
     **/
    StagePlan resolveRenderPlan(double time,
                                ViewIdx view,
                                const std::bitset<4>& processChannels) WARN_UNUSED_RETURN;

    /**
     * @brief Lets a node narrow the region of definition its passes give, in pixels at scale:
     * rod, which is srcRoD, the source's region, grown unless that is empty. Returns whether it
     * changed rod; the default changes nothing.
     **/
    virtual bool clipRegionOfDefinition(double /*time*/,
                                        const RenderScale& /*scale*/,
                                        ViewIdx /*view*/,
                                        const EffectInstancePtr& /*source*/,
                                        const RectI& /*srcRoD*/,
                                        RectI* /*rod*/)
    {
        return false;
    }

protected:
    /**
     * @brief The MaskMix and PassThroughUnprocessed stages as they stand at time and view.
     **/
    ResampleRegionStages getResampleRegionStages(double time,
                                                 ViewIdx view) const WARN_UNUSED_RETURN;

private:
    /**
     * @brief Clears plan's mask and sets its mix to 1 when appliesMaskMix() is false at the plan's
     * time and view.
     **/
    void dropMaskMixIfOff(StagePlan* plan) const;

    /**
     * @brief Removes from rois the entry every connected input gets, for the mask input, unless
     * its effect is also connected to another input, which may read it.
     **/
    void eraseUnreadMaskRoI(RoIMap* rois) const;

    /**
     * @brief isMaskApplied() and getMixValue() as the MaskMix stage applies them at time and view:
     * no mask and a mix of 1 when appliesMaskMix() is false there.
     **/
    bool stageMaskApplied(double time, ViewIdx view) const WARN_UNUSED_RETURN;
    double stageMixValue(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The persistent error for a source at the wrong raw stage at time and view, or
     * nullopt when the pipeline needs none or the source is at the one it needs.
     **/
    std::optional<std::string> rawStageError(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether the op is a Point op with no stages whose node opts into opRendersCustomGpu().
     **/
    bool isCustomPointOpGpu() const WARN_UNUSED_RETURN;

    /**
     * @brief Posts error as the node's persistent error and returns false, or with no error
     * withdraws the one this last posted, if the node still shows it, and returns true.
     **/
    bool postStageError(const std::optional<std::string>& error);

    /**
     * @brief opInputs() at time and view as adjustInputsForPlane() rewrites them for plane.
     **/
    CompositeInputs opInputsForPlane(double time, ViewIdx view, const ImageLayerDesc& plane) const WARN_UNUSED_RETURN;

    /**
     * @brief A Composite op's inputs at time and view for plane, as resolveStageSources() pairs
     * them, in an otherwise empty plan.
     **/
    StagePlan resolveSourcesPlan(double time, ViewIdx view, const ImageLayerDesc& plane) const WARN_UNUSED_RETURN;

    StageKnobs _stageKnobs;
    mutable StageGpuShaderGate _gpuShaderGate;
    std::mutex _stageErrorMutex;
    std::string _postedStageError;
};

/**
 * @brief An image node made of an Op, its NodeSpec and its ImagePipelineSpec, the last two
 * defaulting to OP::kNodeSpec and OP::kPipeline. The op is a member, so its bake() can read
 * knob handles it holds. When OP has createKnobs(KnobHolder*, const KnobPagePtr&), the
 * node's knobs are the op's on a "Controls" page, followed by the stage knobs; a subclass that
 * needs more overrides initializeKnobs() and calls addStageKnobs() itself.
 **/
template <typename OP, const NodeSpec& SPEC = OP::kNodeSpec, const ImagePipelineSpec& PIPELINE = OP::kPipeline>
    requires OpOfKind<OP, PIPELINE.op>
class ImageNode
    : public StagedImageEffect {
    static_assert((PIPELINE.op != OpKind::Resample) || !PIPELINE.stages.has(Stage::Premult), "a Resample op resamples the source as stored, so it has no Premult stage");
    static_assert((PIPELINE.op != OpKind::Composite) || !PIPELINE.stages.has(Stage::Premult), "a Composite op reads several inputs, so no one divisor applies, and it has no Premult stage");

public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ImageNode(node);
    }

    explicit ImageNode(NodePtr node)
        : StagedImageEffect(node)
        , _op()
    {
    }

    virtual ~ImageNode()
    {
    }

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<SPEC>();
    }

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticImagePipelineSpec<PIPELINE, SPEC>();
    }

    /**
     * @brief The op's route() at time and view when it has one, whatever its kind; None
     * otherwise.
     **/
    virtual Route route(double time,
                        ViewIdx view) OVERRIDE WARN_UNUSED_RETURN
    {
        if constexpr (RoutesOp<OP>) {
            return _op.route(bake(time, view), RouteContext(*this, time, view));
        } else {
            return StagedImageEffect::route(time, view);
        }
    }

    /**
     * @brief The op's gpuWeight(params, context) when it has one and it returns a weight, else
     * the default weight of the op's kind.
     **/
    virtual GpuWeight gpuWeight(double time,
                                ViewIdx view,
                                unsigned int mipmapLevel) const OVERRIDE WARN_UNUSED_RETURN
    {
        if constexpr (requires(const OP& o, const typename OP::Params& p, const PassContext& c) {
                          { o.gpuWeight(p, c) } -> std::same_as<std::optional<GpuWeight>>;
                      }) {
            if (const std::optional<GpuWeight> weight = _op.gpuWeight(bake(time, view), getPassContext(time, view, RenderScale::fromMipmapLevel(mipmapLevel)))) {
                return *weight;
            }
        }

        return defaultGpuWeight(PIPELINE.op);
    }

protected:
    OP& op()
    {
        return _op;
    }

    const OP& op() const
    {
        return _op;
    }

    virtual void initializeKnobs() OVERRIDE
    {
        const KnobPagePtr page = createControlsPage();

        if constexpr (requires(OP& o, KnobHolder* holder, const KnobPagePtr& p) { o.createKnobs(holder, p); }) {
            _op.createKnobs(static_cast<KnobHolder*>(this), page);
        }
        addStageKnobs(page);
    }

private:
    /**
     * @brief The op's Params at time and view. The source metadata is fetched only for an op
     * whose bake() takes it, since bake() runs several times per frame.
     **/
    typename OP::Params bake(double time,
                             ViewIdx view) const
    {
        if constexpr (BakesParamsFromSource<OP>) {
            return bakeParams(_op, time, view, getSourceMetadata(time, view));
        } else {
            return bakeParams(_op, time, view);
        }
    }

    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& /*roi*/,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if constexpr ((PIPELINE.op == OpKind::Passes) || (PIPELINE.op == OpKind::Resample)) {
            return _op.isIdentity(bake(time, view), getPassContext(time, view, scale));
        } else if constexpr (PIPELINE.op == OpKind::Route) {
            return false;
        } else if constexpr (ScaledPointOp<OP>) {
            return _op.isIdentity(bake(time, view), getPassContext(time, view, scale));
        } else {
            return _op.isIdentity(bake(time, view));
        }
    }

protected:
    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE WARN_UNUSED_RETURN
    {
        if constexpr (PIPELINE.op == OpKind::Route) {
            Q_UNUSED(args);
            Q_UNUSED(plan);

            return eStatusFailed;
        } else if constexpr (PIPELINE.op == OpKind::Passes) {
            return runPassesCpu(*this, plan, args, opPasses(args.time, args.view, args.mappedScale));
        } else if constexpr (PIPELINE.op == OpKind::Resample) {
            return runResampleCpu(*this, plan, args, opResample(args.time, args.view, args.mappedScale));
        } else if constexpr (PIPELINE.op == OpKind::Composite) {
            const typename OP::Params params = bake(args.time, args.view);
            const OP& stepOp = _op;
            const auto step = [&stepOp, &params](const RowIO& io) {
                stepOp.step(params, io);
            };

            return runStagesCpu(*this, plan, args, StageRowFn(step));
        } else if constexpr (ScaledPointOp<OP>) {
            const typename OP::Params params = bake(args.time, args.view);
            const PassContext context = getPassContext(args.time, args.view, args.mappedScale);
            const OP& rowOp = _op;
            const auto row = [&rowOp, &params, &context](const RowIO& io) {
                rowOp.row(params, context, io);
            };

            return runStagesCpu(*this, plan, args, StageRowFn(row));
        } else {
            const typename OP::Params params = bake(args.time, args.view);
            const OP& rowOp = _op;
            const auto row = [&rowOp, &params](const RowIO& io) {
                rowOp.row(params, io);
            };

            return runStagesCpu(*this, plan, args, StageRowFn(row));
        }
    }

private:
    virtual GpuOpRef gpuOp(double time,
                           ViewIdx view,
                           const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if constexpr (GpuCompositeOp<OP> && (PIPELINE.op == OpKind::Composite)) {
            return _op.gpu(bake(time, view));
        } else if constexpr (PIPELINE.op != OpKind::Point) {
            return GpuOpRef::none();
        } else if constexpr (ScaledPointOp<OP>) {
            return _op.gpu(bake(time, view), getPassContext(time, view, scale));
        } else {
            return _op.gpu(bake(time, view));
        }
    }

    virtual PassList opPasses(double time,
                              ViewIdx view,
                              const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if constexpr (PIPELINE.op == OpKind::Passes) {
            const PassContext context = getPassContext(time, view, scale);
            PassList list = _op.passes(bake(time, view), context);
            if constexpr (PIPELINE.stages.has(Stage::EdgeMode)) {
                list.edgeMode = context.edgeMode;
            }

            return list;
        } else {
            Q_UNUSED(time);
            Q_UNUSED(view);
            Q_UNUSED(scale);

            return PassList();
        }
    }

    virtual ResampleRequest opResample(double time,
                                       ViewIdx view,
                                       const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if constexpr (PIPELINE.op != OpKind::Resample) {
            Q_UNUSED(time);
            Q_UNUSED(view);
            Q_UNUSED(scale);

            return ResampleRequest();
        } else {
            const PassContext context = getPassContext(time, view, scale);
            const typename OP::Params params = bake(time, view);
            ResampleRequest request;

            if constexpr (MatrixResampleOp<OP>) {
                request.form = ResampleRequest::Form::Matrix;
                request.settings = _op.settings(params, context);
                const ImageNode* node = this;
                request.transform = [node, params, context, time, view](double t, double amount, bool invert, TransformMath::Mat3* matrix) -> bool {
                    if (t == time) {
                        return node->_op.transform(params, context, amount, invert, matrix);
                    }

                    return node->_op.transform(node->bake(t, view), context, amount, invert, matrix);
                };
            } else {
                request.form = ResampleRequest::Form::Offset;
                request.offset = _op.offset(params, context);
                if constexpr (requires(const OP& o, const typename OP::Params& p, const PassContext& c) {
                                  { o.matte(p, c) } -> std::same_as<ResampleMatte>;
                              }) {
                    request.matte = _op.matte(params, context);
                }
                if constexpr (requires { requires OP::kClipsSourceToRoI; }) {
                    request.clipSourceToRoI = true;
                }
            }
            if constexpr (PIPELINE.stages.has(Stage::EdgeMode)) {
                request.settings.edgeMode = resolvedEdgeMode(time, view);
            }

            return request;
        }
    }

    virtual CompositeInputs opInputs(double time,
                                     ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if constexpr (PIPELINE.op == OpKind::Composite) {
            return _op.inputs(bake(time, view), RouteContext(*this, time, view));
        } else {
            Q_UNUSED(time);
            Q_UNUSED(view);

            return CompositeInputs();
        }
    }

    virtual std::optional<std::string> opError(double time,
                                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if constexpr ((PIPELINE.op == OpKind::Composite) && FailingCompositeOp<OP>) {
            return _op.error(bake(time, view));
        } else {
            Q_UNUSED(time);
            Q_UNUSED(view);

            return std::nullopt;
        }
    }

    virtual bool opHasMatrix() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if constexpr (PIPELINE.op == OpKind::Resample) {
            return MatrixResampleOp<OP>;
        } else {
            return false;
        }
    }

    virtual bool opResamplesOnGpu() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if constexpr (PIPELINE.op == OpKind::Resample) {
            return GpuResampleOp<OP>;
        } else {
            return false;
        }
    }

    virtual bool opCanConcatenate() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        if constexpr ((PIPELINE.op == OpKind::Resample) && MatrixResampleOp<OP>) {
            if constexpr (requires(const OP& o) {
                              { o.canConcatenate() } -> std::convertible_to<bool>;
                          }) {
                return _op.canConcatenate();
            } else {
                return true;
            }
        } else {
            return false;
        }
    }

    OP _op;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Image_StagedImageEffect_h
