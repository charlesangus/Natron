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

/*
 * A port of utilities/LogConvert.dctl from
 * open-display-transform by Jed Smith (https://github.com/jedypod/open-display-transform),
 * pinned at d6e81ea69be2bea68ad93fc08bf4b711d1460395, GPL-3.0.
 */

#ifndef Engine_Nodes_Color_ODTLogConvert_h
#define Engine_Nodes_Color_ODTLogConvert_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Color/CameraColour.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"

#define PLUGINID_NATRON_ODTLOGCONVERT "ODTLogConvert"
#define PLUGIN_MAJOR_NATRON_ODTLOGCONVERT 1

#define kODTLogConvertParamCurve "curve"
#define kODTLogConvertParamInvert "invert"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kODTLogConvertInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

/**
 * @brief Encodes linear RGB with a camera log curve, or decodes it back to linear with Invert,
 * channel by channel through CameraColour::encode() and decode(). Alpha is left as it is. NaN and
 * infinite values go through the curve's arithmetic unchanged; inputs outside a curve's domain
 * give what its formula gives, NaN included.
 **/
struct ODTLogConvertOp {
    struct Params {
        CameraColour::Curve curve;
        bool decode;
        CameraColour::CurveFn fn;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_ODTLOGCONVERT,
        .label = "ODT LogConvert",
        .description = "Encode linear RGB with a camera log curve, or decode log footage to linear with Invert.\n"
                       "Each of R, G and B goes through the curve on its own; no gamut conversion is applied. "
                       "Use ODT GamutConvert for the camera's gamut.",
        .grouping = PLUGIN_GROUP_COLOR "/Transform",
        .majorVersion = PLUGIN_MAJOR_NATRON_ODTLOGCONVERT,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/ODTLogConvert.png",
        .inputs = kODTLogConvertInputs,
    };
    static constexpr ImagePipelineSpec kPipeline = {
        .stages = { Stage::Premult, Stage::MaskMix, Stage::PassThroughUnprocessed },
        .layers = LayerPolicy::color(true, true, true, false),
        .op = OpKind::Point,
    };

    void createKnobs(KnobHolder* holder,
                     const KnobPagePtr& page);
    Params bake(const KnobReader& reader) const;
    bool isIdentity(const Params& params) const;
    void row(const Params& params,
             const RowIO& io) const;
    GpuOpRef gpu(const Params& params) const;

    KnobChoiceWPtr curve;
    KnobBoolWPtr invert;
};

static_assert(PointOp<ODTLogConvertOp>);

class ODTLogConvert
    : public ImageNode<ODTLogConvertOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ODTLogConvert(node);
    }

    explicit ODTLogConvert(NodePtr node);

    virtual ~ODTLogConvert();

    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;

    /**
     * @brief The Params the op renders with at (time, view).
     **/
    ODTLogConvertOp::Params bakeLogConvert(double time,
                                           ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The op's CPU kernel over one row.
     **/
    void logConvertRow(const ODTLogConvertOp::Params& params,
                       const RowIO& io) const;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Color_ODTLogConvert_h
