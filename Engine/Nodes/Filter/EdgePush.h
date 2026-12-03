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

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/EdgeFillKit.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"

#define PLUGINID_NATRON_EDGEPUSH "EdgePush"
#define PLUGIN_MAJOR_NATRON_EDGEPUSH 1

#define kEdgePushInputMatte 2

NATRON_NAMESPACE_ENTER

/**
 * @brief The knob values one EdgePush evaluation reads.
 **/
struct EdgePushParams {
    // The matte, premultiplication, threshold, softness, erosion and extent of the fill, and its
    // output.
    EdgeFillParams fill;
};

inline constexpr InputSpec kEdgePushInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    kEdgeFillMatteInputSpec,
};

/**
 * @brief EdgePush: fills where a matte is clear with the colour of its nearest solid pixels.
 *
 * The source's straight colour is its colour, divided by its alpha where that exceeds
 * kAlphaEpsilon with sourcePremultiplied. EdgeFillKit gives each pixel a solid weight w from the
 * matte. The fill is a push-pull over the whole fill extent: a pyramid of (straight colour * w, w)
 * halved by the [1 3 3 1] / 8 kernel until a level has no pixel of zero weight, or is one pixel.
 * Coming back up, each level is merged over the bicubic upsampling of the coarser one
 * (a + b * (1 - alpha a)) and the result normalised, so the colour reaches every pixel however
 * far it is from the matte.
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
struct EdgePushOp {
    using Params = EdgePushParams;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_EDGEPUSH,
        .label = "EdgePush",
        .description = "Fill the area a matte leaves clear with the colour of the nearest solid pixels. This fills the transparent areas of a keyed plate with the colour of the nearest edge, so that later filtering and despill do not pull in black.\n"
                       "\n"
                       "The solid pixels are chosen by the Matte: the source's alpha (or its inverse), the luminance or alpha (or the inverse) of the optional Matte input, or none, which makes every pixel solid. A pixel whose matte value is at least the Threshold is solid; Softness ramps from clear to solid across a range centred on the Threshold, and Erode shrinks (or, negative, grows) the solid region first. The colour of the solid pixels is kept; every other pixel is filled from the solid pixels nearby, however far they are, with a smooth blend between them. A Matte option with no Matte connected has no solid pixels, and with no solid pixels the fill is black.\n"
                       "\n"
                       "Fill Extent sets the region filled, which is the output's region: the source's region, or that together with the project format. The whole region is read and filled for every render.\n"
                       "\n"
                       "Source Premultiplied: check it when the input's colour is premultiplied by its alpha, as a keyer outputs it; the colour is then unpremultiplied before it is filled. Leave it unchecked for a straight (unpremultiplied) input.\n"
                       "\n"
                       "The output alpha is always the input's. The output colour is the filled colour, straight (unpremultiplied); with Premultiply Output it is multiplied by the input's alpha, which gives a premultiplied image whose soft edges carry the filled colour.\n"
                       "\n"
                       "The node needs the red, green, blue and alpha channels: with fewer of them processed, it passes the input through.\n"
                       "\n"
                       "Search tags: extend, edge extend, push-pull.",
        .grouping = PLUGIN_GROUP_FILTER,
        .majorVersion = PLUGIN_MAJOR_NATRON_EDGEPUSH,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/EdgePush.png",
        .inputs = kEdgePushInputs,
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
     * @brief One pass over a scratch that holds the whole fill extent: the weights and the fill,
     * computed once for it, then the output rows. CPU only.
     **/
    PassList passes(const Params& params,
                    const PassContext& context) const;

    /**
     * @brief Takes the knobs createKnobs() made from holder by name, for an op instance that
     * only bakes.
     **/
    void bindKnobs(const KnobHolder* holder);

    EdgeFillKnobs fillKnobs;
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

protected:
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
    EdgePushOp _baker;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_EdgePush_h
