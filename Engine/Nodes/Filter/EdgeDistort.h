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

#ifndef Engine_Nodes_Filter_EdgeDistort_h
#define Engine_Nodes_Filter_EdgeDistort_h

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
#include "Engine/Nodes/Image/FilterKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"

#define PLUGINID_NATRON_EDGEDISTORT "EdgeDistort"
#define PLUGIN_MAJOR_NATRON_EDGEDISTORT 1

#define kEdgeDistortInputMatte 2
#define kEdgeDistortInputVector 3

#define kEdgeDistortParamAmount "amount"
#define kEdgeDistortParamBlur "blur"

#define kEdgeDistortInputVectorLabel "Vector"

NATRON_NAMESPACE_ENTER

class RenderCancellation;

/**
 * @brief The render-scaled sizes of an EdgeDistort render, in pixels.
 **/
struct EdgeDistortGeometry {
    // The displacement's largest length along each axis, and its ceiling: how far the region of
    // definition grows.
    double amountX = 0.;
    double amountY = 0.;
    int amountPixelsX = 0;
    int amountPixelsY = 0;
    // The pixels along x one pixel along y spans: one over the pixel aspect ratio.
    double aspect = 1.;
    // The Gaussian's standard deviation along each axis, and the radius its weights reach.
    double sigmaX = 0.;
    double sigmaY = 0.;
    int blurRadiusX = 0;
    int blurRadiusY = 0;
    double erodeX = 0.;
    double erodeY = 0.;
    // How far past a pixel the render reads, for every stage, from the matte's erosion to the
    // resampling footprint.
    int halo = 0;
};

namespace EdgeDistortWarp {
/**
 * @brief The Gaussian's weights for offsets 0 to its radius, BlurKernels::LineFilter's, and the
 * gain that turns the gradient of the blurred matte into a displacement: amount over the gradient
 * the blurred hard step peaks at, so that a hard edge moves by exactly amount.
 **/
void blurWeights(double sigma,
                 double amount,
                 std::vector<float>* weights,
                 float* gain);

/**
 * @brief One axis of the displacement: its Gaussian's weights and gain (blurWeights()), and its
 * largest length in pixels.
 **/
struct Axis {
    std::vector<float> weights;
    float gain = 0.f;
    float amount = 0.f;
};

/**
 * @brief The Axis of a Gaussian of standard deviation sigma and a largest length of amount.
 **/
Axis axis(double sigma,
          double amount) WARN_UNUSED_RETURN;

/**
 * @brief The displacement of every pixel of domain, two floats a pixel (x then y), rows of
 * domain.width() pixels from the bottom row.
 *
 * Without vector, the matte values over domain are blurred along the rows by x's weights then
 * the columns by y's, reads clamped to domain, and the displacement is each axis's gain times the
 * central difference of the blurred matte along it, reads clamped to domain: it points to where
 * the matte rises, towards the solid side. With vector, it is each axis's amount times the
 * vector's first two components at the pixel, 0 past vector's bounds and for a vector of fewer
 * than two components. Either way a displacement longer than x's amount, its y component
 * measured in x's pixels (times aspect), is shortened to it along its own direction, and one that
 * is not finite is 0. Each value is computed by one thread in a fixed order, so the result does
 * not depend on nThreads. Returns false if cancel was set, result unspecified.
 **/
bool displacement(const RectI& domain,
                  const float* matte,
                  const EdgeFillMatte* vector,
                  const Axis& x,
                  const Axis& y,
                  float aspect,
                  int nThreads,
                  RenderCancellation& cancel,
                  std::vector<float>* result) WARN_UNUSED_RETURN;

/**
 * @brief The warp over window, which lies within domain: three planes, red, green and blue, each
 * window.width() x window.height() floats from the bottom row. A pixel whose displacement is
 * (0, 0) copies plate; any other samples plate, the straight colour over domain, three floats a
 * pixel, at its centre plus the displacement with filter and clamp, on the Jacobian of the
 * displaced coordinates (central differences of the displacement, reads clamped to domain, each
 * entry held to [-kMaxJacobian, kMaxJacobian]), black past domain. Returns false if cancel was
 * set, result unspecified.
 **/
bool warp(const RectI& domain,
          const RectI& window,
          const float* plate,
          const std::vector<float>& displacement,
          const Resampler::FilterSpec& filter,
          bool clamp,
          int nThreads,
          RenderCancellation& cancel,
          std::vector<float>* result) WARN_UNUSED_RETURN;

/**
 * @brief The largest magnitude of a Jacobian entry the resampling reads, which bounds its
 * footprint and so the halo.
 **/
inline constexpr float kMaxJacobian = 4.f;
} // namespace EdgeDistortWarp

struct EdgeDistortParams {
    EdgeFillParams fill;
    double amount = 10.;
    double blur = 10.;
    Resampler::FilterSpec filter;
    bool clamp = false;
};

inline constexpr InputSpec kEdgeDistortInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    kEdgeFillMatteInputSpec,
    InputSpec { .label = kEdgeDistortInputVectorLabel, .role = InputRole::Aux, .optional = true },
};

struct EdgeDistortOp {
    using Params = EdgeDistortParams;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_EDGEDISTORT,
        .label = "EdgeDistort",
        .description = "Pull the colour of a matte's edge outwards by distorting the image along the matte's edge, so that the pixels just outside the matte take the colour and texture of the pixels just inside it.\n"
                       "\n"
                       "The stages are: the Matte picks each pixel's matte value; Erode shrinks or grows it; the matte is blurred by Blur, and the slope of the blurred matte, scaled so that a hard edge gives a length of Amount, is each pixel's displacement, pointing towards the solid side; each output pixel samples the source at its own position plus the displacement with the Filter; the edge mask is written to the Edge Mask Layer. Where the matte is flat, inside or outside it, the displacement is 0 and the source is unchanged.\n"
                       "\n"
                       "Amount (default 10) is the longest displacement, in pixels; 0 leaves the image unchanged. Blur (default 10) is the size of the Gaussian the matte is blurred with, in pixels: a larger Blur reaches further from the edge and moves the pixels less steeply. Both follow the render scale.\n"
                       "\n"
                       "The optional Vector input replaces the matte's slope: its red and green, as a displacement map gives them, times Amount, are each pixel's displacement, held to a length of Amount.\n"
                       "\n"
                       "Filter (default Cubic) is the filter the source is sampled with, and Clamp (default off) keeps the sharper filters from overshooting their neighbours; Lobes, Bicubic B and Bicubic C set the parameters of the filters that read them. A pixel that is not moved keeps its colour exactly, whatever the filter.\n"
                       "\n"
                       "The matte is chosen by the Matte (default Source Alpha): the source's alpha (or its inverse), the luminance or alpha (or the inverse) of the optional Matte input, or none, which moves nothing without the Vector input. Erode (default 0) shrinks (or, negative, grows) it first. Threshold and Softness only shape the edge mask.\n"
                       "\n"
                       "Source Premultiplied: check it when the input's colour is premultiplied by its alpha, as a keyer outputs it; the colour is then unpremultiplied before it is sampled. Leave it unchecked for a straight (unpremultiplied) input.\n"
                       "\n"
                       "Edge Mask Layer: the layer to write the edge mask to, edge.mask by default, the layer EdgeDetail reads its mask from by default, or None. The edge mask is the input's alpha times one minus the solid weight that Threshold and Softness give the matte; it is 0 outside the input's region. The colour and alpha output do not depend on it.\n"
                       "\n"
                       "The output alpha is always the input's. The output colour is the sampled colour, straight (unpremultiplied); with Premultiply Output it is multiplied by the input's alpha. The output region is the input's grown by Amount.\n"
                       "\n"
                       "The node needs the red, green, blue and alpha channels: with fewer of them processed, it passes the input through.\n"
                       "\n"
                       "Search tags: extend, edge extend, distort, edge distort.",
        .grouping = PLUGIN_GROUP_FILTER,
        .majorVersion = PLUGIN_MAJOR_NATRON_EDGEDISTORT,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/EdgeDistort.png",
        .inputs = kEdgeDistortInputs,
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
     * @brief Never: the region of definition grows by Amount, which an identity would drop.
     **/
    bool isIdentity(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief EdgeFillKit::compositePasses() with the warp in place of the colour fill, then a
     * gather of geometry().halo that grows the region of definition by the amount; renderOp()
     * computes the warp over the window. On the GPU the recorder computes the matte, its blur, the
     * displacement, the straight plate and the warp with the composite (Kernels/edgedistort.slang).
     * The GPU takes the colour planes only, no erosion beyond EdgeFillKit::kGpuMaxErodeRadius,
     * and no region of definition, grown by the halo, whose plate the device cannot bind.
     **/
    PassList passes(const Params& params,
                    const PassContext& context) const;

    std::optional<GpuWeight> gpuWeight(const Params& params,
                                       const PassContext& context) const;

    /**
     * @brief The sizes params give at context's scale and pixel aspect ratio: Amount, Blur and
     * Erode are each their size along y, and their size over the pixel aspect ratio along x.
     **/
    static EdgeDistortGeometry geometry(const Params& params,
                                        const PassContext& context) WARN_UNUSED_RETURN;

    EdgeFillKnobs fillKnobs;
    KnobDoubleWPtr amount;
    KnobDoubleWPtr blur;
    KnobChoiceWPtr filter;
    KnobBoolWPtr clamp;
    Resampler::FilterKnobs filterKnobs;

    // The node, whose app gives the GPU recorder the working luminance.
    const KnobHolder* holder = nullptr;
};

static_assert(PassesOp<EdgeDistortOp>);

class EdgeDistort
    : public ImageNode<EdgeDistortOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new EdgeDistort(node);
    }

    explicit EdgeDistort(NodePtr node);

    virtual ~EdgeDistort();

    virtual void initializeKnobs() OVERRIDE FINAL;

    /**
     * @brief The Edge Mask Layer's plane, when it names one.
     **/
    virtual void addProducedPlanes(double time,
                                   ViewIdx view,
                                   std::list<ImageLayerDesc>* planes) OVERRIDE FINAL;

    /**
     * @brief The Matte and the Vector are read over the source's region of interest: the window
     * grown by the halo.
     **/
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

protected:
    /**
     * @brief The Matte and the Vector in the layer renderOp() reads them in; every other input in
     * plane.
     **/
    virtual bool opPassesInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Matte and the Vector over outputRect grown by the halo; every other input over
     * outputRect.
     **/
    virtual RectI opPassesInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual void onKnobsLoaded() OVERRIDE FINAL;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_EdgeDistort_h
