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

#ifndef Engine_Nodes_Filter_EdgeSmear_h
#define Engine_Nodes_Filter_EdgeSmear_h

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
#include "Engine/Nodes/Image/FilterKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Image/WholeFrame.h"

#define PLUGINID_NATRON_EDGESMEAR "EdgeSmear"
#define PLUGIN_MAJOR_NATRON_EDGESMEAR 1

#define kEdgeSmearInputMatte 2

// The name the smear's whole-extent results are counted under (RawNodeSupport::noteFrameComputed()).
#define kEdgeSmearFillCache "EdgeSmear.fill"

NATRON_NAMESPACE_ENTER

class RenderCancellation;

namespace EdgeSmearFill {
/**
 * @brief The smear of source over extent, laid out as EdgePushFill::compute() lays out its fill:
 * the solid weights (EdgeFillKit::computeWeights()), then a red, green and blue plane, each
 * extent.width() x extent.height() floats from the bottom row, straight (unpremultiplied).
 *
 * EdgePush's fill (EdgePushFill::fillFromSeeds()) runs over the coordinates of the pixels, so that
 * every pixel that is not solid gets the coordinates of its nearest solid edge pixel, blurred with
 * the distance as EdgePush blurs its colours. The clean plate, the source's straight colour where
 * it is solid, EdgePush's colour fill where it is clear and their blend by the weight in between,
 * is resampled at those coordinates with filter and clamp, as a coordinate map is resampled
 * (Resampler::resampleRowFromCoords(), the Jacobians of the coordinates, coordinates clamped to the
 * extent); a coordinate that lands on a pixel that is not solid reads the colour fill. A solid
 * pixel keeps its own colour; with no solid pixel the smear is black. Each value is computed by
 * one thread in a fixed order, so the result does not depend on nThreads. Returns false if cancel
 * was set, result unspecified.
 **/
bool compute(const EdgeFillParams& params,
             const double luma[3],
             const EdgeFillMatte* matte,
             const RectI& extent,
             const float* source,
             double erodeX,
             double erodeY,
             const Resampler::FilterSpec& filter,
             bool clamp,
             int nThreads,
             RenderCancellation& cancel,
             std::vector<float>* result,
             float seamSpread = EdgePushFill::kSeamSpread) WARN_UNUSED_RETURN;
} // namespace EdgeSmearFill

struct EdgeSmearParams {
    EdgeFillParams fill;
    Resampler::FilterSpec filter;
    bool clamp = false;
};

inline constexpr InputSpec kEdgeSmearInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    kEdgeFillMatteInputSpec,
};

struct EdgeSmearOp {
    using Params = EdgeSmearParams;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_EDGESMEAR,
        .label = "EdgeSmear",
        .description = "Fill the area a matte leaves clear with pixels moved out from the nearest solid edge. Unlike a colour fill, which averages the edge's colours, the smear copies the edge pixels themselves, so the grain and texture of the plate carry into the filled area.\n"
                       "\n"
                       "The stages are: the Matte picks each pixel's matte value; Erode shrinks or grows it; Threshold and Softness turn it into a solid weight; every pixel that is not solid finds the position of its nearest solid edge pixel, and the positions are blurred more the further a pixel is from the edge; the clean plate, the source where it is solid and a colour fill of the nearest edge colour elsewhere, is resampled at those positions with the Filter; the result is composited over the source by the solid weight; the edge mask is written to the Edge Mask Layer.\n"
                       "\n"
                       "The solid pixels are chosen by the Matte (default Source Alpha): the source's alpha (or its inverse), the luminance or alpha (or the inverse) of the optional Matte input, or none, which makes every pixel solid. A pixel whose matte value is at least the Threshold (default 1, the opaque core) is solid; Softness (default 0, a hard step) ramps from clear to solid across a range centred on the Threshold, and Erode (default 0) shrinks (or, negative, grows) the solid region first. The colour of the solid pixels is kept. A Matte option with no Matte connected has no solid pixels, and with no solid pixels the output colour is black.\n"
                       "\n"
                       "Filter (default Cubic) is the filter the clean plate is resampled with, and Clamp (default off) keeps the sharper filters from overshooting their neighbours; Lobes, Bicubic B and Bicubic C set the parameters of the filters that read them. A position that falls on a pixel that is not solid reads the colour fill there, so no clear pixel's colour is smeared.\n"
                       "\n"
                       "Fill Extent sets the region filled, which is the output's region: Source RoD (default), or Source RoD And Format, which adds the project format; there the colour and alpha past the source are 0 before the fill. The whole region is read and filled once for each frame, whatever part of it is rendered.\n"
                       "\n"
                       "Source Premultiplied: check it when the input's colour is premultiplied by its alpha, as a keyer outputs it; the colour is then unpremultiplied before it is filled. Leave it unchecked for a straight (unpremultiplied) input.\n"
                       "\n"
                       "Edge Mask Layer: the layer to write the edge mask to, edge.mask by default, the layer EdgeDetail reads its mask from by default, or None. The edge mask is the input's alpha times one minus the solid weight, the part of the alpha the fill replaces; it is 0 outside the input's region. The colour and alpha output do not depend on it.\n"
                       "\n"
                       "The output alpha is always the input's. The output colour is the smeared colour, straight (unpremultiplied); with Premultiply Output it is multiplied by the input's alpha, which gives a premultiplied image whose soft edges carry the smeared colour.\n"
                       "\n"
                       "The node needs the red, green, blue and alpha channels: with fewer of them processed, it passes the input through.\n"
                       "\n"
                       "Search tags: extend, edge extend, smear, nearest, fill.",
        .grouping = PLUGIN_GROUP_FILTER,
        .majorVersion = PLUGIN_MAJOR_NATRON_EDGESMEAR,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/EdgeSmear.png",
        .inputs = kEdgeSmearInputs,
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
     * @brief The kit's passes (EdgeFillKit::wholeExtentPasses()), with the smear in place of the
     * colour fill; renderOp() takes it from the node's WholeFrameCache. On the GPU the recorder
     * computes the weights, the coordinate and colour fills, the clean plate, its resampling, in
     * bands of rows, and the composite (Kernels/edgepush.slang, Kernels/edgesmear.slang). The GPU
     * takes the colour planes only, no erosion beyond EdgeFillKit::kGpuMaxErodeRadius, and no fill
     * extent whose buffers, EdgePushFill::kGpuBufferFloats floats a pixel, exceed the device's
     * largest scratch buffer or 32-bit indices; those render on the CPU.
     **/
    PassList passes(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief The largest Filter weight: every render fills the whole extent, whatever its window.
     **/
    std::optional<GpuWeight> gpuWeight(const Params& params,
                                       const PassContext& context) const;

    EdgeFillKnobs fillKnobs;
    KnobChoiceWPtr filter;
    KnobBoolWPtr clamp;
    Resampler::FilterKnobs filterKnobs;

    // The node, whose app gives the GPU recorder the working luminance.
    const KnobHolder* holder = nullptr;
};

static_assert(PassesOp<EdgeSmearOp>);

class EdgeSmear
    : public ImageNode<EdgeSmearOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new EdgeSmear(node);
    }

    explicit EdgeSmear(NodePtr node);

    virtual ~EdgeSmear();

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

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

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
    virtual void onKnobsLoaded() OVERRIDE FINAL;

    // The smear of the whole extent, so that the windows and tiles of one frame compute it once.
    WholeFrameCache _fill;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_EdgeSmear_h
