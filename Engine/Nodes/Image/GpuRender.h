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

#ifndef Engine_Nodes_Image_GpuRender_h
#define Engine_Nodes_Image_GpuRender_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/InverseWarpChain.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"
#include "Global/Enums.h"

// Declared rather than included so engine code can name the GPU types in a build without NatronGpu.
namespace gpu {
class GpuBuffer;
class GpuRecordContext;
}

NATRON_NAMESPACE_ENTER

/**
 * @brief Most (input, time) views a GPU render can read beyond one per input at the rendered time,
 * which bounds what a region keeps resident for a node reading its inputs at several times.
 **/
inline constexpr int kGpuMaxInputTimes = 8;

// The times one input is read at.
struct GpuInputTimes {
    int inputNb;
    std::vector<double> times;

    GpuInputTimes()
        : inputNb(-1)
        , times()
    {
    }
};

/**
 * @brief What a node is asked to render, enough for it to say whether the GPU path can take it.
 **/
struct GpuQuery {
    double time;
    ViewIdx view;
    RenderScale mappedScale;
    // The plane the task renders; nComps is its component count.
    ImageLayerDesc plane;
    int nComps;
    ImageBitDepthEnum bitDepth;
    bool hasMask;

    // Whether the channel the mask reads is a channel of the rendered plane, or the mask resolves
    // to no channel and reads zero. The mask itself is handed over in the layer of its channel.
    bool maskInPlane;

    double mix;
    bool processChannels[4];

    // Channel of the input that "(Un)premult by" divides by, or -1 when none is selected.
    int unPremultChannel;

    // Whether that channel is a channel of the rendered plane, so that it can be read from the
    // source pixel being divided.
    bool unPremultInPlane;

    // Whether an input is fetched through transforms concatenated from upstream nodes, which
    // render() folds into its own sampling; renderGpu() then finds them in inputChains.
    bool hasConcatenatedInput;

    // Indexed by input number: the InverseWarpChain::GpuStep bits of the nodes concatenated into
    // that input, 0 for an input fetched directly.
    std::vector<unsigned> concatenatedSteps;

    // Whether the frame renders in draft quality.
    bool draftMode;

    // The largest scratch buffer the device binds, as GpuRecordContext::maxScratchBytes() reports it;
    // unbounded when placement has no device.
    uint64_t maxScratchBytes;

    // The times getFramesNeeded() declares for each input that it reads at a time other than
    // time, or at several; an input read only at time has no entry.
    std::vector<GpuInputTimes> inputTimes;

    GpuQuery()
        : time(0.)
        , view(0)
        , mappedScale()
        , plane()
        , nComps(4)
        , bitDepth(eImageBitDepthFloat)
        , hasMask(false)
        , maskInPlane(false)
        , mix(1.)
        , unPremultChannel(-1)
        , unPremultInPlane(false)
        , hasConcatenatedInput(false)
        , concatenatedSteps()
        , draftMode(false)
        , maxScratchBytes(UINT64_MAX)
        , inputTimes()
    {
        for (int i = 0; i < 4; ++i) {
            processChannels[i] = true;
        }
    }

    unsigned concatenatedStepsOf(int inputNb) const
    {
        return ((inputNb >= 0) && (inputNb < (int)concatenatedSteps.size())) ? concatenatedSteps[inputNb] : 0u;
    }

    // Whether every input's concatenated nodes have only the GpuStep bits in allowed.
    bool concatenatedStepsWithin(unsigned allowed) const
    {
        for (unsigned steps : concatenatedSteps) {
            if (steps & ~allowed) {
                return false;
            }
        }

        return true;
    }
};

/**
 * @brief A window of interleaved float pixels in a device buffer. The view does not own the
 * buffer.
 **/
struct GpuImageView {
    gpu::GpuBuffer* buffer;
    uint64_t byteOffset;
    RectI bounds;
    int rowStrideFloats;
    int nComps;

    GpuImageView()
        : buffer(nullptr)
        , byteOffset(0)
        , bounds()
        , rowStrideFloats(0)
        , nComps(0)
    {
    }
};

/**
 * @brief A GLSL compute shader that renders a point operator in place of a registered kernel,
 * compiled when it is first asked for.
 *
 * The base runs it between the same divide and finish passes as a spatial node, so the mask, mix,
 * unprocessed channels and "(Un)premult by" are the base's. Its storage buffers are found by
 * name, at whatever bindings of set 0 the shader declares them: the block named
 * kGpuShaderSourceBuffer holds the divided source and the one named kGpuShaderDestinationBuffer
 * is the one the shader writes, both nComps floats per pixel of the output rect, packed row by row
 * from its bottom row. A block's name is its variable name, or its type name when it has none, as
 * for the uniforms. It declares no other storage buffer. Its push constants, if it declares any,
 * are GpuShaderRegion. Every other binding of set 0 is a uniform block or a texture named in
 * GpuShaderInputs, so that generated code which puts its own blocks first, as OpenColorIO's does,
 * needs no renumbering.
 **/
struct GpuRuntimeShader {
    std::string source;
    std::string entry;

    GpuRuntimeShader()
        : source()
        , entry("main")
    {
    }
};

// The names of a runtime shader's source and destination storage buffers.
inline constexpr const char* kGpuShaderSourceBuffer = "Src";
inline constexpr const char* kGpuShaderDestinationBuffer = "Dst";

// Mirrors the push-constant block of a runtime shader.
struct GpuShaderRegion {
    int32_t x1;
    int32_t y1;
    uint32_t width;
    uint32_t height;
    uint32_t nComps;
    // In the bit space of pixelKernelChannelBit: a one-channel pixel is alpha, bit 3.
    uint32_t channelMask;
};

struct GpuShaderUniform {
    // The block's variable name, or its type name when the block has none.
    std::string binding;
    std::vector<std::byte> data;
};

/**
 * @brief A float texture with a clamp-to-edge sampler, texels x fastest, then y, then z.
 *
 * With a cacheKey the texture is kept by the GPU context under that key, shared with every node
 * and the viewer asking for it, and uploaded only when the context does not hold it already. The
 * key must then identify the dimensions, extents, channels, filter and texels, since a texture the
 * context holds under it is used whatever this one carries. Without one it is uploaded for each
 * render.
 **/
struct GpuShaderTexture {
    std::string binding;
    std::string cacheKey;
    // 1, 2 or 3; the unused extents stay 1.
    int dimensions;
    int width;
    int height;
    int depth;
    // 1 to 4 floats per texel.
    int channels;
    bool linear;
    // Shared, so that inputs baked for every render do not copy a large table each time.
    std::shared_ptr<const std::vector<float>> texels;

    GpuShaderTexture()
        : binding()
        , cacheKey()
        , dimensions(2)
        , width(1)
        , height(1)
        , depth(1)
        , channels(4)
        , linear(true)
        , texels()
    {
    }
};

struct GpuShaderInputs {
    std::vector<GpuShaderUniform> uniforms;
    std::vector<GpuShaderTexture> textures;

    template <typename P>
    void addUniform(const std::string& binding,
                    const P& block)
    {
        static_assert(std::is_trivially_copyable<P>::value, "uniform blocks are copied byte for byte");
        GpuShaderUniform u;
        u.binding = binding;
        u.data.resize(sizeof(P));
        std::memcpy(u.data.data(), &block, sizeof(P));
        uniforms.push_back(u);
    }
};

// An input read in a layer beyond the one getGpuInputLayer() names for it.
struct GpuLayerInput {
    int inputNb;
    ImageLayerDesc layer;
    GpuImageView view;

    GpuLayerInput()
        : inputNb(-1)
        , layer()
        , view()
    {
    }
};

/**
 * @brief An output the node requests under a context (EffectInstance::getContextNodeRequests()) rather than reads as an
 * input, in the layer getGpuInputLayer() names for FrameViewRequest::TaskEdge::kContextRequestInputNb. The view's
 * buffer is null when readsGpuInput() says the node does not read it.
 **/
struct GpuContextInput {
    ImageLayerDesc layer;
    GpuImageView view;

    GpuContextInput()
        : layer()
        , view()
    {
    }
};

/**
 * @brief The input number getGpuInputRoI() is asked about for the outputs a render continuation
 * requested, which renderGpu() reads from GpuRenderArgs::continuationInputs.
 **/
inline constexpr int kGpuContinuationInputNb = -4;

/**
 * @brief An output the render continuation of a node supportsRenderContinuationOnGpu() requested:
 * the request's context and time, and its image in the layer getGpuInputLayer() names for
 * kGpuContinuationInputNb, which must be one of the request's layers. The view's buffer is null
 * when the output renders nothing.
 **/
struct GpuContinuationInput {
    RenderContextPtr context;
    double time;
    ImageLayerDesc layer;
    GpuImageView view;

    GpuContinuationInput()
        : context()
        , time(0.)
        , layer()
        , view()
    {
    }
};

// An input read at another time than the rendered one.
struct GpuTimedInput {
    int inputNb;
    double time;
    GpuImageView view;

    GpuTimedInput()
        : inputNb(-1)
        , time(0.)
        , view()
    {
    }
};

// The nodes concatenated into one input, as EffectInstance::tryConcatenateTransforms() gave them.
struct GpuInputChain {
    // The node upstream of them whose output the input's view holds.
    EffectInstancePtr source;

    // When every one offered a matrix: their product, forward, in pixels at query.mappedScale.
    Transform::Matrix3x3Ptr cat;

    // Otherwise the chain, prepared over the output rect, and its InverseWarpChain::packGpu() words.
    InverseWarpChainConstPtr warpChain;
    std::shared_ptr<const std::vector<uint32_t>> gpuWords;

    // What the node reads of source over an output rect, in source's pixels, as the CPU's
    // request pass pulls the node's region of interest back through the concatenated nodes.
    std::function<RectI(const RectI& rect)> sourceRoI;

    bool empty() const
    {
        return !cat && !warpChain;
    }

    // Appends the chain as InverseWarpChain::packGpu() writes it, cat as a one-matrix chain;
    // false when a map chain was not packed.
    bool appendGpuWords(std::vector<uint32_t>* words) const
    {
        if (cat) {
            InverseWarpChain::packGpuMatrix(*cat, words);

            return true;
        }
        if (!gpuWords) {
            return false;
        }
        words->insert(words->end(), gpuWords->begin(), gpuWords->end());

        return true;
    }
};

/**
 * @brief What NativeEffectBase::prepareGpu() is handed, once per region run before the region records anything.
 **/
struct GpuPrepareArgs {
    GpuQuery query;

    // What the member renders over the whole run; a run as strips renders it one strip at a time.
    RectI outputRect;

    // True once the frame is aborted. A prepare that waits on anything asks it, and gives up once it is true.
    std::function<bool()> aborted;

    // A new record context on the compute queue, null when the device cannot make one. Its work is the prepare's
    // own: it runs before the region's and orders nothing the region records, so its results reach the region only
    // through the host, read back with submitAndWait(timeout, aborted) through a staging buffer.
    std::function<std::unique_ptr<gpu::GpuRecordContext>()> newComputeContext;

    GpuPrepareArgs()
        : query()
        , outputRect()
        , aborted()
        , newComputeContext()
    {
    }
};

// A member's own check of what its device work did: any non-zero one of the first `words` 32-bit words of status, once
// the member's work is done, rejects the region's result.
struct GpuResultCheck {
    const gpu::GpuBuffer* status;
    unsigned int words;
    std::string reason;
    // Null when the member wants no word of the rejection; see GpuRenderArgs::rejectResultIfSet().
    std::function<void()> onReject;
};

struct GpuRenderArgs {
    GpuQuery query;
    RectI outputRect;

    // Indexed by input number, at query.time; an input that is not connected, or that is read
    // only at other times, has a null buffer.
    std::vector<GpuImageView> inputs;

    // The layers of getGpuExtraInputLayers(), one entry per input and layer, at query.time.
    std::vector<GpuLayerInput> layerInputs;

    // One per output the task requests under a context, in the order of the request's dependencies.
    std::vector<GpuContextInput> contextInputs;

    // The inputs at the other times query.inputTimes lists, one entry per input and time, in the
    // layer getGpuInputLayer() names.
    std::vector<GpuTimedInput> timedInputs;

    // Indexed by input number, one per input query.concatenatedSteps marks; empty otherwise.
    std::vector<GpuInputChain> inputChains;

    // One per output the render continuation requested, in the order of its requests.
    std::vector<GpuContinuationInput> continuationInputs;

    // The host state the render continuation's probe returned (EffectInstance::RenderContinuation::state); null for
    // none.
    std::shared_ptr<const void> continuationState;

    GpuImageView output;
    gpu::GpuRecordContext& context;

    // Contexts recorded under one scope run in order and all live until the last has finished, so what one records
    // may be read by what a later one records, without a barrier. Each is its own scope unless the engine says otherwise.
    const void* recordScope;

    // The request, for every member with an output slot, when that request takes a frame still refining
    // (AbortableRenderInfo::acceptsRefinement()); null otherwise. Such a member may hand over an unfinished frame,
    // saying so with markRefining().
    AbortableRenderInfoPtr refinement;

    // What the member's prepareGpu() returned for this run, the same for every strip; null when it returned nothing.
    std::shared_ptr<const void> prepared;

    // Where rejectResultIfSet() adds to; the caller's, so that copies of the args share it. Null when the caller reads
    // no check back.
    std::vector<GpuResultCheck>* resultChecks;

    explicit GpuRenderArgs(gpu::GpuRecordContext& ctx)
        : query()
        , outputRect()
        , inputs()
        , layerInputs()
        , contextInputs()
        , timedInputs()
        , inputChains()
        , continuationInputs()
        , continuationState()
        , output()
        , context(ctx)
        , recordScope(&ctx)
        , refinement()
        , prepared()
        , resultChecks(nullptr)
    {
    }

    /**
     * @brief Has the engine read the first `words` 32-bit words of status back once the work recorded by this
     * renderGpu() is done. When any is not zero, nothing the region rendered is used: the whole region renders on the
     * CPU, counted in RenderStats under reason. The words must be written on every path, so clear them first, and
     * status must last as long as the context, as its scratch() buffers do. An aborted frame and a lost device take
     * precedence. False when nobody would read them back: the caller must then fail rather than show an unchecked
     * result.
     *
     * onReject, when given, is called once when this member's own check rejects the result, and not when another
     * member's check does, nor when the frame is aborted or the device is lost. It is called on the thread that runs
     * the region, after every submission of the run has been waited for and before the region's CPU fallback starts,
     * so it must return at once: it must not block, take a lock another render holds while it waits, or render. It is
     * copied into the run and may be called after renderGpu() has returned, so what it captures must be owned by the
     * callback itself (a shared_ptr, a value), never a reference to the args, the effect or the stack. If a member's
     * several strips or segments all reject, it is called for the first of them only; it is never called twice for
     * one member of one run. A member that passes none pays nothing for it.
     **/
    bool rejectResultIfSet(const gpu::GpuBuffer& status,
                           unsigned int words,
                           const std::string& reason,
                           std::function<void()> onReject = std::function<void()>()) const WARN_UNUSED_RETURN
    {
        if (!resultChecks) {
            return false;
        }
        resultChecks->push_back(GpuResultCheck { &status, words, reason, std::move(onReject) });

        return true;
    }

    /**
     * @brief The view of input inputNb at time, which is inputs[inputNb] at query.time; null
     * when the region holds none.
     **/
    const GpuImageView* inputAt(int inputNb,
                                double time) const
    {
        for (const GpuTimedInput& timed : timedInputs) {
            if ((timed.inputNb == inputNb) && (timed.time == time)) {
                return &timed.view;
            }
        }
        if ((time == query.time) && (inputNb >= 0) && (inputNb < (int)inputs.size()) && inputs[inputNb].buffer) {
            return &inputs[inputNb];
        }

        return nullptr;
    }

    // Null for an input fetched directly.
    const GpuInputChain* chainOf(int inputNb) const
    {
        if ((inputNb < 0) || (inputNb >= (int)inputChains.size()) || inputChains[inputNb].empty()) {
            return nullptr;
        }

        return &inputChains[inputNb];
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Image_GpuRender_h
