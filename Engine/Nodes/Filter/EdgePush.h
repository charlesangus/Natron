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

#ifndef Engine_Nodes_Filter_EdgePush_h
#define Engine_Nodes_Filter_EdgePush_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <optional>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"

#define PLUGINID_NATRON_EDGEPUSH "EdgePush"
#define PLUGIN_MAJOR_NATRON_EDGEPUSH 1

#define kEdgePushInputMatte 2

#define kEdgePushParamSize "size"
#define kEdgePushParamSlices "slices"

NATRON_NAMESPACE_ENTER

/**
 * @brief The knob values one EdgePush evaluation reads. sizeX and sizeY are the size knob's,
 * in canonical units, scaled to pixels at the render scale and divided by the pixel aspect ratio
 * as Blur's are.
 **/
struct EdgePushParams {
    // The matte, premultiplication, threshold and softness of the fill, and its output.
    EdgeFillParams fill;
    double sizeX;
    double sizeY;
    int slices;

    EdgePushParams()
        : sizeX(10.)
        , sizeY(10.)
        , slices(5)
    {
    }
};

inline constexpr InputSpec kEdgePushInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    kEdgeFillMatteInputSpec,
};

/**
 * @brief EdgePush: smears the colour of a matte's edge outwards, into where the matte is clear.
 *
 * The source's straight colour is its colour, divided by its alpha where that exceeds
 * kAlphaEpsilon with sourcePremultiplied. EdgeFillKit gives each pixel a solid weight w from the
 * matte: the running result starts as the straight colour times w with an alpha of w. Each of the `slices` slices then blurs the running result, colour and alpha alike, and
 * merges the result over its blur (a + b * (1 - alpha a)), the blur growing linearly from slice to
 * slice: slice i of n has i times the size size / sqrt(n (n + 1) (n + 0.5) / 3), so that the
 * slices' blurs add up to one of `size`. The colour of the solid pixels so spreads outwards over
 * the others, while the solid pixels keep theirs. The extended colour is the result's colour
 * divided by its grown alpha where that exceeds kAlphaEpsilon: the solid pixels' straight colour,
 * and elsewhere the solid colour nearby. The output is the extended colour, straight, or with
 * premultiplyOutput multiplied by the source's alpha; its alpha is always the source's.
 *
 * The blurs are FIR Gaussians (Blur's "Gaussian (FIR)") that read outside the image by the Edge
 * Mode; the region of definition is the source's, and nothing spreads past the reach of the
 * slices' kernels. The node works on the four channels of a pixel at once; with fewer of them
 * processed, there is no matte to extend from, and the processed channels are passed through, as
 * the OpenFX CImg EdgePush does. Nothing is clamped.
 **/
struct EdgePushOp {
    using Params = EdgePushParams;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_EDGEPUSH,
        .label = "EdgePush",
        .description = "Extend the colour at the edges of a matte outwards, into the area the matte leaves clear. This fills the transparent areas of a keyed plate with the colour of the nearest edge, so that later filtering and despill do not pull in black.\n"
                       "\n"
                       "The solid pixels are chosen by the Matte: the source's alpha (or its inverse), the luminance or alpha (or the inverse) of the optional Matte input, or none, which makes every pixel solid. A pixel whose matte value is at least the Threshold is solid; Softness ramps from clear to solid across a range centred on the Threshold. The colour of the solid pixels is kept, and spread outwards over the other pixels by a blur merged under it, several times (the slices) with a growing blur. Size is the total size of the extension, and more slices keep the colour sharper near the solid edge. The colour of the other pixels is replaced by the colour extended from the solid ones nearby. A Matte option with no Matte connected has no solid pixels.\n"
                       "\n"
                       "Source Premultiplied: check it when the input's colour is premultiplied by its alpha, as a keyer outputs it; the colour is then unpremultiplied before it is extended. Leave it unchecked for a straight (unpremultiplied) input.\n"
                       "\n"
                       "The output alpha is always the input's. The output colour is the extended colour, straight (unpremultiplied); with Premultiply Output it is multiplied by the input's alpha, which gives a premultiplied image whose soft edges carry the extended colour.\n"
                       "\n"
                       "Outside the image the blurs read by the edge mode: Stretch repeats the edge pixels, Black reads transparent black.\n"
                       "\n"
                       "The node needs the red, green, blue and alpha channels: with fewer of them processed, it passes the input through.\n"
                       "\n"
                       "Search tags: extend, edge extend.",
        .grouping = PLUGIN_GROUP_FILTER,
        .majorVersion = PLUGIN_MAJOR_NATRON_EDGEPUSH,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/EdgePush.png",
        .inputs = kEdgePushInputs,
    };

    static constexpr ImagePipelineSpec kPipeline = {
        .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed, Stage::EdgeMode },
        .layers = LayerPolicy::color(true, true, true, true),
        .op = OpKind::Passes,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);

    Params bake(const KnobReader& reader) const;

    /**
     * @brief When every slice's blur leaves every line unchanged at the context's scale: with
     * nothing to extend, the node is off.
     **/
    bool isIdentity(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief The solid pixels' straight colour, then per slice a copy, the horizontal and the
     * vertical blur and the merge, then the output colour and the source's alpha. The GPU recorder is left out where a slice's
     * radius exceeds the GPU blur's.
     **/
    PassList passes(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief The Filter weight of the larger axis's size at the context's scale: the slices' FIR
     * Gaussians run at full resolution, so their taps grow with it.
     **/
    std::optional<GpuWeight> gpuWeight(const Params& params,
                                       const PassContext& context) const;

    /**
     * @brief Takes the knobs createKnobs() made from holder by name, for an op instance that
     * only bakes.
     **/
    void bindKnobs(const KnobHolder* holder);

    EdgeFillKnobs fillKnobs;
    KnobDoubleWPtr size;
    KnobIntWPtr slices;
};

static_assert(PassesOp<EdgePushOp>);

class EdgePush
    : public ImageNode<EdgePushOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new EdgePush(node);
    }

    explicit EdgePush(NodePtr node);

    virtual ~EdgePush();

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

protected:
    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

public:
    /**
     * @brief The pixels needed to extend `rect` (pixel coordinates at `scale`) with params on a
     * square-pixel source, before clipping to the source's region of definition: rect grown by
     * the sum of the slices' radii.
     **/
    static RectI getSourceRoI(const RectI& rect, const RenderScale& scale, const EdgePushParams& params) WARN_UNUSED_RETURN;

    /**
     * @brief The standard deviation, in pixels, of each slice's blur along one axis whose total
     * size (diameter) is `size` pixels: slice i of n has i * size / (2.4 * sqrt(n (n + 1) (n +
     * 0.5) / 3)), so that their variances add up to that of size / 2.4.
     **/
    static std::vector<double> sliceSigmas(double size, int slices) WARN_UNUSED_RETURN;

    /**
     * @brief The alpha at or below which unpremultiplying, of the source or of the grown result,
     * leaves the colour as it is.
     **/
    static constexpr float kAlphaEpsilon = 1e-6f;

    static constexpr int kMaxSlices = 50;

private:
    // Bakes the params for renderOp(), which the ImageNode's own bake() is private to.
    EdgePushOp _baker;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_EdgePush_h
