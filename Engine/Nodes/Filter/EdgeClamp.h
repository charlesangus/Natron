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

#ifndef Engine_Nodes_Filter_EdgeClamp_h
#define Engine_Nodes_Filter_EdgeClamp_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <list>
#include <optional>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Image/WholeFrame.h"

#define PLUGINID_NATRON_EDGECLAMP "EdgeClamp"
#define PLUGIN_MAJOR_NATRON_EDGECLAMP 1

#define kEdgeClampInputMatte 2

#define kEdgeClampParamSmoothing "smoothing"

// The name the fill's whole-extent results are counted under (RawNodeSupport::noteFrameComputed()).
#define kEdgeClampFillCache "EdgeClamp.fill"

NATRON_NAMESPACE_ENTER

class RenderCancellation;

namespace EdgeClampFill {
/**
 * @brief The floats a pixel of each GPU ping-pong buffer holds: a seed's position, or a colour and
 * its distance to its seed. Each buffer must fit the device's largest scratch buffer.
 **/
const int kGpuBufferFloats = 4;

/**
 * @brief The nearest seed of every pixel of a width x height extent, as the seed's index
 * y * width + x, or 0xFFFFFFFF with no seed anywhere. Every pixel of positive weight is a seed, its
 * own nearest. The nearest is exact by Euclidean distance, the lowest index when two are equally
 * near. Rows are split between nThreads threads; returns false if cancel was set, seeds
 * unspecified.
 **/
bool nearestSeeds(const std::vector<float>& weights,
                  int width,
                  int height,
                  std::vector<uint32_t>* seeds,
                  int nThreads,
                  RenderCancellation& cancel) WARN_UNUSED_RETURN;

/**
 * @brief The solid weights and the clamped fill of the extent, the work every window of a frame
 * shares. source holds the red, green, blue and alpha planes of the source over extent, one after
 * the other, each extent.width() x extent.height() floats from the bottom row. result gets the
 * weights, then the filled red, green and blue, in the same layout. smoothing is in pixels at the
 * render scale; 0 leaves the fill unblurred.
 *
 * The rows of every step are split between nThreads threads, each value computed by one thread in
 * a fixed order, so the result does not depend on nThreads. Stops between steps and every few rows
 * once cancel is set, and returns false then, with result unspecified. Must be called on the
 * thread that built cancel.
 **/
bool compute(const EdgeFillParams& params,
             const double luma[3],
             const EdgeFillMatte* matte,
             const RectI& extent,
             const float* source,
             double erodeX,
             double erodeY,
             double smoothing,
             int nThreads,
             RenderCancellation& cancel,
             std::vector<float>* result) WARN_UNUSED_RETURN;
} // namespace EdgeClampFill

/**
 * @brief The knob values one EdgeClamp evaluation reads: the kit's, and the smoothing in canonical
 * pixel units, which the caller scales to the render scale.
 **/
struct EdgeClampParams {
    EdgeFillParams fill;
    double smoothing = 0.;
};

inline constexpr InputSpec kEdgeClampInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    kEdgeFillMatteInputSpec,
};

/**
 * @brief EdgeClamp: fills where a matte is clear with the colour of the nearest solid pixel, a hard
 * clamp to the edge.
 *
 * The source's straight colour is its colour, divided by its alpha where that exceeds
 * kAlphaEpsilon with sourcePremultiplied. EdgeFillKit gives each pixel a solid weight w from the
 * matte. Every pixel of positive weight is a seed, and every pixel of the whole fill extent takes
 * the straight colour of its nearest seed, found exactly (EdgeFillKit::nearestSeeds()), the lowest
 * index when two are equally near; a seed is its own nearest. With smoothing, the fill is then
 * blurred along its rows and then its columns by a Gaussian whose radius at each pixel is
 * min(smoothing, d) / sqrt(2), d the pixel's distance to its seed, so that a seam where the nearest
 * edges of two colours meet softens with the distance from the matte while the solid pixels keep
 * their colour.
 * The output colour is w * straight + (1 - w) * fill, straight, or with premultiplyOutput
 * multiplied by the source's alpha; the output alpha is always the source's. With nothing solid
 * the fill is black.
 *
 * The region of definition is the fill extent: the source's, or with Source RoD And Format, the
 * union of it and the project format, where past the source the colour and alpha are 0. Every
 * render reads and fills the whole extent, so a tile matches the whole frame. The node works on the
 * four channels of a pixel at once; with fewer of them processed, the processed channels are
 * passed through. Nothing is clamped.
 **/
struct EdgeClampOp {
    using Params = EdgeClampParams;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_EDGECLAMP,
        .label = "EdgeClamp",
        .description = "Fill the area a matte leaves clear with the colour of the nearest solid pixel: a hard clamp to the edge. This extends the colour of a keyed plate's edge outwards, so that later filtering and despill do not pull in black.\n"
                       "\n"
                       "The stages are: the Matte picks each pixel's matte value; Erode shrinks or grows it; Threshold and Softness turn it into a solid weight; every pixel takes the colour of its nearest solid pixel; Smoothing blurs that fill more the further it lies from the matte; the result is composited over the source by the solid weight; the edge mask is written to the Edge Mask Layer.\n"
                       "\n"
                       "The solid pixels are chosen by the Matte (default Source Alpha): the source's alpha (or its inverse), the luminance or alpha (or the inverse) of the optional Matte input, or none, which makes every pixel solid. A pixel whose matte value is at least the Threshold (default 1, the opaque core) is solid; Softness (default 0, a hard step) ramps from clear to solid across a range centred on the Threshold, and Erode (default 0) shrinks (or, negative, grows) the solid region first. Every pixel with any solidity keeps its colour; every other pixel takes the colour of the nearest of them, however far it is, so that the colours of the edge run straight out and meet in hard seams. A Matte option with no Matte connected has no solid pixels, and with no solid pixels the fill is black.\n"
                       "\n"
                       "Smoothing (default 0, the hard clamp) blurs the fill to hide those seams: a pixel at distance d from its nearest solid pixel is blurred with a radius of the smaller of Smoothing and d, divided by the square root of 2, so that the fill stays sharp next to the matte and softens away from it. The size follows the render scale.\n"
                       "\n"
                       "Fill Extent sets the region filled, which is the output's region: Source RoD (default), or Source RoD And Format, which adds the project format; there the colour and alpha past the source are 0 before the fill. The whole region is read and filled once for each frame, whatever part of it is rendered.\n"
                       "\n"
                       "Source Premultiplied: check it when the input's colour is premultiplied by its alpha, as a keyer outputs it; the colour is then unpremultiplied before it is filled. Leave it unchecked for a straight (unpremultiplied) input.\n"
                       "\n"
                       "Edge Mask Layer: the layer to write the edge mask to, or None. The edge mask is the input's alpha times one minus the solid weight, the part of the alpha the fill replaces; it is 0 outside the input's region. The colour and alpha output do not depend on it.\n"
                       "\n"
                       "The output alpha is always the input's. The output colour is the filled colour, straight (unpremultiplied); with Premultiply Output it is multiplied by the input's alpha, which gives a premultiplied image whose soft edges carry the filled colour.\n"
                       "\n"
                       "The node needs the red, green, blue and alpha channels: with fewer of them processed, it passes the input through.\n"
                       "\n"
                       "Search tags: extend, edge extend, clamp, inpaint.",
        .grouping = PLUGIN_GROUP_FILTER,
        .majorVersion = PLUGIN_MAJOR_NATRON_EDGECLAMP,
        .minorVersion = 0,
        .inputs = kEdgeClampInputs,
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
     * @brief One point pass writing the output rows from the source and the whole extent's fill,
     * which renderOp() takes from the node's WholeFrameCache; without a fill the source passes
     * through. A gather whose halo exceeds any extent follows, so that the GPU reads the source over
     * the whole fill extent, where its recorder computes the weights, the nearest-seed fill, its
     * smoothing and the composite (Kernels/edgeclamp.slang). The GPU takes the colour planes only, no
     * erosion beyond EdgeFillKit::kGpuMaxErodeRadius, and no fill extent whose buffers,
     * EdgeClampFill::kGpuBufferFloats floats a pixel, exceed the device's largest scratch buffer or
     * 32-bit indices; those render on the CPU.
     **/
    PassList passes(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief The largest Filter weight: every render fills the whole extent, whatever its window.
     **/
    std::optional<GpuWeight> gpuWeight(const Params& params,
                                       const PassContext& context) const;

    /**
     * @brief Takes the knobs createKnobs() made from holder by name, for an op instance that
     * only bakes.
     **/
    void bindKnobs(const KnobHolder* holder);

    EdgeFillKnobs fillKnobs;
    KnobDoubleWPtr smoothing;

    // The node, whose app gives the GPU recorder the working luminance.
    const KnobHolder* holder = nullptr;
};

static_assert(PassesOp<EdgeClampOp>);

class EdgeClamp
    : public ImageNode<EdgeClampOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new EdgeClamp(node);
    }

    explicit EdgeClamp(NodePtr node);

    virtual ~EdgeClamp();

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void purgeCaches() OVERRIDE FINAL;

    /**
     * @brief The Edge Mask Layer's plane, when it names one.
     **/
    virtual void addProducedPlanes(double time,
                                   ViewIdx view,
                                   std::list<ImageLayerDesc>* planes) OVERRIDE FINAL;

    /**
     * @brief The source and the Matte are read over the whole output region, the fill extent.
     **/
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    /**
     * @brief The alpha at or below which unpremultiplying the source leaves its colour as it is.
     **/
    static constexpr float kAlphaEpsilon = 1e-6f;

    /**
     * @brief The smoothing radius in pixels at scale.
     **/
    static double smoothingPixels(const EdgeClampParams& params,
                                  const RenderScale& scale);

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
     * @brief The Matte over the whole fill extent, which the weights cover; every other input over
     * outputRect.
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

private:
    // Bakes the params for renderOp(), which the ImageNode's own bake() is private to.
    EdgeClampOp _baker;

    // The fill of the whole extent, so that the windows and tiles of one frame compute it once.
    WholeFrameCache _fill;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_EdgeClamp_h
