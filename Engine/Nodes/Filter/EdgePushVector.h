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

#ifndef Engine_Nodes_Filter_EdgePushVector_h
#define Engine_Nodes_Filter_EdgePushVector_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <optional>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Filter/EdgePush.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"

#define PLUGINID_NATRON_EDGEPUSHVECTOR "EdgePushVector"
#define PLUGIN_MAJOR_NATRON_EDGEPUSHVECTOR 1

#define kEdgePushVectorInputMatte 2

#define kEdgePushVectorParamLength "length"
#define kEdgePushVectorParamIterations "iterations"
#define kEdgePushVectorParamMatteBlur "matteBlur"
#define kEdgePushVectorParamVectorBlur "vectorBlur"

NATRON_NAMESPACE_ENTER

class RenderCancellation;

namespace EdgePushVectorFill {
/**
 * @brief The push, in pixels at the rendered scale.
 **/
struct Settings {
    float length = 3.f;
    int iterations = 5;
    float matteSigma = 1.f;
    float vectorSigma = 1.f;
};

/**
 * @brief The radius of a Gaussian of standard deviation sigma, cut at three deviations; 0 for no
 * blur.
 **/
int gaussianRadius(float sigma) WARN_UNUSED_RETURN;

/**
 * @brief The taps of a Gaussian of standard deviation sigma from its centre outwards,
 * gaussianRadius(sigma) + 1 of them, normalised so that the whole kernel sums to 1.
 **/
std::vector<float> gaussianTaps(float sigma) WARN_UNUSED_RETURN;

/**
 * @brief How far, in pixels, the fill of a pixel reads: the erosion, then for each iteration the
 * matte blur, the gradient, the vector blur and the push with its bilinear taps; only the erosion
 * when length is not positive, as no iteration runs then.
 **/
int reach(const Settings& settings,
          double erodeX,
          double erodeY) WARN_UNUSED_RETURN;

/**
 * @brief The fill of window, laid out as EdgePushFill::compute() lays out its fill: the solid
 * weights w (EdgeFillKit::computeWeights()), then a red, green and blue plane, each window.width() x
 * window.height() floats from the bottom row, straight (unpremultiplied).
 *
 * A coverage A starts as w and a colour P as w times the source's straight colour. Each iteration
 * blurs A by a Gaussian of matteSigma, takes its central-difference gradient, blurs the gradient by
 * a Gaussian of vectorSigma and normalises it into n, the direction towards the solid side. Every
 * pixel whose A is below 1 averages P and A over LineSampler's steps along the segment from its
 * centre c to c + length * n, ceil(length) of them, each a bilinear tap that is 0 outside window
 * and skips the pixels whose centres lie further than length from c, so that no push moves the
 * colour further than length (and one shorter than a pixel moves none), and puts the averages Pp and Ap under its own: P += (1 - A) * Pp, A += (1 - A) * Ap. A gradient of
 * zero, or not finite, pushes nothing. The blurs and the gradient clamp their reads to window. The
 * fill is P / A where A exceeds EdgeFillKit::kAlphaEpsilon, 0 elsewhere.
 *
 * source holds the red, green, blue and alpha planes of the source over window
 * (EdgeFillKit::readSourcePlanes()). The fill of a pixel depends only on what lies within
 * reach() of it, so a pixel that far inside window gets the same fill from any window. Each value
 * is computed by one thread in a fixed order, so the result does not depend on nThreads. Returns
 * false if cancel was set, result unspecified.
 **/
bool compute(const EdgeFillParams& params,
             const double luma[3],
             const EdgeFillMatte* matte,
             const RectI& window,
             const float* source,
             double erodeX,
             double erodeY,
             const Settings& settings,
             int nThreads,
             RenderCancellation& cancel,
             std::vector<float>* result) WARN_UNUSED_RETURN;
} // namespace EdgePushVectorFill

struct EdgePushVectorParams {
    EdgeFillParams fill;
    double length = 3.;
    int iterations = 5;
    double matteBlur = 1.;
    double vectorBlur = 1.;
};

inline constexpr InputSpec kEdgePushVectorInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    kEdgeFillMatteInputSpec,
};

struct EdgePushVectorOp {
    using Params = EdgePushVectorParams;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_EDGEPUSHVECTOR,
        .label = "EdgePushVector",
        .description = "Fill the area a matte leaves clear by pushing the colour of the solid edge outwards in short steps along the matte's normal. Each step follows the edge's own direction, so the colour follows curved edges and carries strands, hair and motion-blur streaks out along their length rather than averaging them away.\n"
                       "\n"
                       "The stages are: the Matte picks each pixel's matte value; Erode shrinks or grows it; Threshold and Softness turn it into a solid weight; then, Iterations times, the weight is blurred by Matte Blur, its slope gives each pixel the direction towards the solid side, smoothed by Vector Blur, and every pixel that is not solid averages the colour along that direction over Length pixels and puts it under its own, which grows the weight for the next step; the result is composited over the source by the solid weight; the edge mask is written to the Edge Mask Layer.\n"
                       "\n"
                       "The solid pixels are chosen by the Matte (default Source Alpha): the source's alpha (or its inverse), the luminance or alpha (or the inverse) of the optional Matte input, or none, which makes every pixel solid. A pixel whose matte value is at least the Threshold (default 1, the opaque core) is solid; Softness (default 0, a hard step) ramps from clear to solid across a range centred on the Threshold, and Erode (default 0) shrinks (or, negative, grows) the solid region first. The colour of the solid pixels is kept. A Matte option with no Matte connected has no solid pixels, and with no solid pixels the output colour is black.\n"
                       "\n"
                       "Length (default 3) is how far, at most, in pixels, each step pushes the colour, and Iterations (default 5) how many steps are taken. A step reads no pixel further than Length away, so the colour reaches at most Length times Iterations pixels out from the edge, and past that the output colour is black; a Length below 1 moves no colour. Matte Blur (default 1) softens the weight before its slope is taken, which smooths the direction of the push and lets it reach pixels further from the edge; Vector Blur (default 1) smooths the directions themselves. A step only reaches pixels where the slope is not flat, which with both blurs 0 is about one pixel past the colour, so the colour then moves about one pixel a step whatever the Length. A pixel where the slope is flat, as in a thin gap or a concave corner, is not pushed in that step. The sizes follow the render scale.\n"
                       "\n"
                       "Fill Extent sets the output's region: Source RoD (default), or Source RoD And Format, which adds the project format; there the colour and alpha past the source are 0 before the fill. Only the pixels within reach of the rendered window are read.\n"
                       "\n"
                       "Source Premultiplied: check it when the input's colour is premultiplied by its alpha, as a keyer outputs it; the colour is then unpremultiplied before it is filled. Leave it unchecked for a straight (unpremultiplied) input.\n"
                       "\n"
                       "Edge Mask Layer: the layer to write the edge mask to, edge.mask by default, the layer EdgeDetail reads its mask from by default, or None. The edge mask is the input's alpha times one minus the solid weight, the part of the alpha the fill replaces; it is 0 outside the input's region. The colour and alpha output do not depend on it.\n"
                       "\n"
                       "The output alpha is always the input's. The output colour is the pushed colour, straight (unpremultiplied); with Premultiply Output it is multiplied by the input's alpha, which gives a premultiplied image whose soft edges carry the pushed colour.\n"
                       "\n"
                       "The node needs the red, green, blue and alpha channels: with fewer of them processed, it passes the input through.\n"
                       "\n"
                       "Search tags: extend, edge extend, push, vector, directional fill.",
        .grouping = PLUGIN_GROUP_FILTER,
        .majorVersion = PLUGIN_MAJOR_NATRON_EDGEPUSHVECTOR,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/EdgePushVector.png",
        .inputs = kEdgePushVectorInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed },
        .layers = LayerPolicy::color(true, true, true, true),
        .op = OpKind::Passes,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);

    Params bake(const KnobReader& reader) const;

    /**
     * @brief Never: the fill extent sets the region of definition, which an identity would drop.
     **/
    bool isIdentity(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief The push's sizes in pixels at the scale of context.
     **/
    static EdgePushVectorFill::Settings settings(const Params& params,
                                                 const PassContext& context) WARN_UNUSED_RETURN;

    /**
     * @brief How far the fill of a pixel reads at the scale of context: EdgePushVectorFill::reach()
     * with the erosion at that scale.
     **/
    static int halo(const Params& params,
                    const PassContext& context) WARN_UNUSED_RETURN;

    /**
     * @brief The kit's composite (EdgeFillKit::compositePasses()) followed by a gather of halo
     * pixels, which makes the scratch, and the GPU's domain, the window grown by the halo within
     * the region of definition.
     **/
    static PassList haloPasses(int halo) WARN_UNUSED_RETURN;

    /**
     * @brief haloPasses() of halo(); renderOp() computes the fill over the scratch rect. On the GPU
     * the recorder computes the weights, every iteration's blurs, gradient and push as dispatches
     * of their own, the fill and the composite (Kernels/edgepushvector.slang,
     * Kernels/edgepush.slang), all on the device. The GPU takes the colour planes only, no erosion
     * beyond EdgeFillKit::kGpuMaxErodeRadius, and no fill extent whose buffers, four floats a pixel,
     * exceed the device's largest scratch buffer or 32-bit indices; those render on the CPU.
     **/
    PassList passes(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief A Filter weight growing with the halo.
     **/
    std::optional<GpuWeight> gpuWeight(const Params& params,
                                       const PassContext& context) const;

    EdgeFillKnobs fillKnobs;
    KnobDoubleWPtr length;
    KnobIntWPtr iterations;
    KnobDoubleWPtr matteBlur;
    KnobDoubleWPtr vectorBlur;

    // The node, whose app gives the GPU recorder the working luminance.
    const KnobHolder* holder = nullptr;
};

static_assert(PassesOp<EdgePushVectorOp>);

class EdgePushVector
    : public ImageNode<EdgePushVectorOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new EdgePushVector(node);
    }

    explicit EdgePushVector(NodePtr node);

    virtual ~EdgePushVector();

    virtual void initializeKnobs() OVERRIDE FINAL;

    /**
     * @brief The Edge Mask Layer's plane, when it names one.
     **/
    virtual void addProducedPlanes(double time,
                                   ViewIdx view,
                                   std::list<ImageLayerDesc>* planes) OVERRIDE FINAL;

    /**
     * @brief The Matte, when the Matte option reads it, over the window grown by the halo, as the
     * source is read.
     **/
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

protected:
    /**
     * @brief The Matte in the layer renderOp() reads it in; every other input in plane.
     **/
    virtual bool opPassesInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Matte over outputRect grown by the halo, which the weights cover; every other
     * input over outputRect.
     **/
    virtual RectI opPassesInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief With Source RoD And Format, rod joined by the project format.
     **/
    virtual bool clipRegionOfDefinition(double time,
                                        const RenderScale& scale,
                                        ViewIdx view,
                                        const EffectInstancePtr& source,
                                        const RectI& srcRoD,
                                        RectI* rod) OVERRIDE FINAL;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_EdgePushVector_h
