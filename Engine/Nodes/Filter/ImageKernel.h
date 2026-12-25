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

#ifndef Engine_Nodes_Filter_ImageKernel_h
#define Engine_Nodes_Filter_ImageKernel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/GpuWeight.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Filter/ImageKernelCook.h"
#include "Engine/Nodes/Filter/ImageKernelGpu.h"
#include "Engine/Nodes/Image/FilterKnobs.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

#define PLUGINID_NATRON_IMAGEKERNEL "ImageKernel"
#define PLUGIN_MAJOR_NATRON_IMAGEKERNEL 1

#define kImageKernelParamSnippet "snippet"
#define kImageKernelParamCreateParameters "createParameters"
#define kImageKernelParamSampleRadius "sampleRadius"

// The image inputs come first, so an input's index is its number in the kernel language.
#define kImageKernelInputSource 0
#define kImageKernelImageInputs 4
#define kImageKernelInputMask 4

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kImageKernelInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Input 1", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Input 2", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Input 3", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

inline constexpr std::string_view kImageKernelSearchAliases[] = { "imagewrangle", "wrangle" };

inline constexpr NodeSpec kImageKernelNodeSpec = {
    .id = PLUGINID_NATRON_IMAGEKERNEL,
    .label = "ImageKernel",
    .description = "Run a short program over every pixel of an image.\n"
                   "The snippet reads and writes the pixel's layers by name: @rgba, @rgb and @alpha are the colour, and "
                   "any other name is the layer of that name. Writing a layer the Source does not have creates it. "
                   "sample() reads any input at another position, up to Sample Radius pixels away.\n"
                   "Positions are in full-resolution pixels, so the result does not depend on the proxy scale.\n"
                   "The output has the format and the region of definition of the Source.",
    .grouping = PLUGIN_GROUP_FILTER,
    .majorVersion = PLUGIN_MAJOR_NATRON_IMAGEKERNEL,
    .minorVersion = 0,
    .icon = NATRON_IMAGES_PATH "NativeNodes/ImageKernel.png",
    .inputs = kImageKernelInputs,
    .searchAliases = kImageKernelSearchAliases,
};

inline constexpr ImagePipelineSpec kImageKernelPipeline = {
    .stages = { Stage::MaskMix, Stage::EdgeMode },
    .layers = LayerPolicy::none(),
    .op = OpKind::Custom,
};

class ImageKernel
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ImageKernel(node);
    }

    explicit ImageKernel(NodePtr node);

    virtual ~ImageKernel();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The layers the snippet writes beside the colour.
    virtual void addProducedPlanes(double time,
                                   ViewIdx view,
                                   std::list<ImageLayerDesc>* planes) OVERRIDE FINAL;

    /**
     * @brief Adds a user parameter for each name the snippet reads that the node lacks, as the
     * Create Parameters button does. Returns the added names.
     **/
    std::vector<std::string> createParameters();

    virtual GpuWeight gpuWeight(double time,
                                ViewIdx view,
                                unsigned int mipmapLevel) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // False for an input the snippet does not read for plane, of which the GPU then needs no layer.
    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The layers beyond the first the snippet reads from an input for plane.
    virtual bool getGpuExtraInputLayers(int inputNb,
                                        const ImageLayerDesc& plane,
                                        double time,
                                        ViewIdx view,
                                        std::vector<ImageLayerDesc>* layers) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // The messages this node posts. A message of any other origin is never cleared by it.
    enum class MessageKind {
        eNone,
        eCompileError,
        eRunError,
        eCpuReason
    };

    // The last message this node had to show, and the state it is about.
    struct StateMessage {
        MessageKind kind = MessageKind::eNone;
        std::string text;
        U64 hash = 0;
        double time = 0.;
        ViewIdx view = ViewIdx(0);
        // False when the node already showed the same message from elsewhere, which is then not this
        // node's to clear.
        bool posted = false;
    };

    // What the snippet runs with at one time and view.
    struct KernelSetup {
        // A blank snippet passes the Source through; nothing else is then set.
        bool blank = true;
        std::shared_ptr<const ImageKernelCook::Compiled> compiled;
        GeoKernelParameters parameters;
    };

    // The images one render reads, and the pixels it computes before the stages.
    struct RenderImages;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    // An added or removed parameter can fix or break the snippet.
    virtual void onUserKnobsChanged() OVERRIDE FINAL;

    // Takes back a message about a state the node has left; a compile error is checked again on the
    // main thread instead. Any thread.
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    // Shows the compile error of the snippet at time, or takes back a message that does not hold there.
    virtual void refreshStateMessage(double time) OVERRIDE FINAL;

    // Transparent black with no Source, the Source with a blank snippet.
    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getPreferredMetadataAt(double time, ViewIdx view, NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    // The layers the snippet reads from each input, and the Source's colour.
    virtual bool getInputLayersRead(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

    // Drops the written layers the host plans on every input: from the Source those it lacks, from
    // the others those the snippet does not read.
    virtual void addInputLayersNeeded(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& producedPlanes,
                                      EffectInstance::ComponentsNeededMap* comps) OVERRIDE FINAL;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getOpGpuInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual RectI getOpGpuInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Asks the driver's compiler for the shader of the plane, so that a rejection is known, and
    // shown on the node, before the region records anything.
    virtual StatusEnum prepareOpGpu(const GpuPrepareArgs& args,
                                    std::shared_ptr<const void>* prepared) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    std::string snippetText() const;

    double sampleRadiusAt(double time, ViewIdx view) const;

    void setupKernel(double time, ViewIdx view, KernelSetup* setup);

    // The setup of a snippet that has a program; false when it is blank or does not compile.
    bool compiledSetup(double time, ViewIdx view, KernelSetup* setup) const WARN_UNUSED_RETURN;

    // The layers the GPU render of plane reads from image input inputNb.
    std::vector<ImageLayerDesc> gpuInputLayers(int inputNb, const ImageLayerDesc& plane, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    // Fills the outputs of a render that needs none of what the snippet writes.
    StatusEnum copyLayers(const RenderActionArgs& args, const KernelSetup& setup, RenderImages* images) WARN_UNUSED_RETURN;

    // Fills the outputs with the snippet's result over args.roi.
    StatusEnum runKernel(const RenderActionArgs& args, const KernelSetup& setup, RenderImages* images) WARN_UNUSED_RETURN;

    // Why the snippet cannot run on the GPU for the frame at time and view, empty when it can or when no GPU is in
    // use. It depends on the snippet, its inputs and the frame only, never on the tile or the plane being rendered, so
    // that the message does not change between the tiles, planes and strips of one frame.
    //
    // A loop that ran past the GPU's iteration budget (ImageKernelCook::Compiled::noteLoopOverrun()) sends that frame,
    // as its node state hashes now, to the CPU for as long as it is rendered unchanged; any other frame still tries
    // the GPU, since its iteration counts may differ. An edit to the snippet, a knob or an input changes the hash, so
    // the next render tries the GPU afresh and the message goes.
    std::string cpuReason(const std::shared_ptr<const ImageKernelCook::Compiled>& compiled,
                          double time,
                          ViewIdx view) const WARN_UNUSED_RETURN;

    // Shows a message from a render, or with eNone takes back the one shown. Does nothing when the
    // render was aborted or replaced, or when the node has left the state it renders.
    void showRenderMessage(MessageKind kind, const std::string& text, double time, ViewIdx view);

    // Whether the calling render is about the node's present state. _messageLock must be held up to the post
    // that depends on it: an edit landing in between then refreshes the message after the post.
    bool isRenderOfCurrentState() const WARN_UNUSED_RETURN;

    static MessageTypeEnum messageType(MessageKind kind);

    // Both need _messageLock.
    void postMessage(const StateMessage& message);
    void takeBackMessage();

    // Shows "Ran on the CPU: " and cpuReason() on the node, or takes back the node's message when
    // there is none.
    void showCpuReason(const std::shared_ptr<const ImageKernelCook::Compiled>& compiled,
                       double time,
                       ViewIdx view);

    KnobStringWPtr _snippet;
    KnobButtonWPtr _createParameters;
    KnobDoubleWPtr _sampleRadius;
    KnobChoiceWPtr _filter;
    Resampler::FilterKnobs _filterKnobs;
    ImageKernelCook _cook;
    ImageKernelGpuPlans _gpuPlans;

    // Recursive: posting notifies the GUI, which on the main thread may read this node's hash and so
    // come back through onNodeHashChanged().
    std::recursive_mutex _messageLock;
    StateMessage _message;
    std::atomic<bool> _messageRefreshPending { false };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_ImageKernel_h
