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
 * A port of utilities/GamutConvert.dctl and utilities/GamutConvertFull.dctl from
 * open-display-transform by Jed Smith (https://github.com/jedypod/open-display-transform),
 * pinned at d6e81ea69be2bea68ad93fc08bf4b711d1460395, GPL-3.0.
 */

#ifndef Engine_Nodes_Color_ODTGamutConvert_h
#define Engine_Nodes_Color_ODTGamutConvert_h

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

#define PLUGINID_NATRON_ODTGAMUTCONVERT "ODTGamutConvert"
#define PLUGIN_MAJOR_NATRON_ODTGAMUTCONVERT 1

#define kODTGamutConvertParamInGamut "inGamut"
#define kODTGamutConvertParamOutGamut "outGamut"
#define kODTGamutConvertParamInvert "invert"
#define kODTGamutConvertParamChromaticAdaptation "chromaticAdaptation"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kODTGamutConvertInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

/**
 * @brief Converts RGB from one camera or display gamut to another with the 3x3 matrix of
 * CameraColour::gamutConvertMatrix(), applied in float. Alpha is left as it is, and so is the
 * project's working space, which the conversion does not read.
 **/
struct ODTGamutConvertOp {
    struct Params {
        CameraColour::Gamut in;
        CameraColour::Gamut out;
        CameraColour::Adaptation adaptation;
        bool invert;
        CameraColour::Mat3f matrix;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_ODTGAMUTCONVERT,
        .label = "ODT GamutConvert",
        .description = "Convert the RGB channels from one camera or display gamut to another with a 3x3 matrix.\n"
                       "The matrix is computed from each gamut's primaries and white point. Where the whites "
                       "differ, Chromatic Adaptation picks how the white of In Gamut is carried to the white of "
                       "Out Gamut: CAT02 or Bradford, or None, which goes through XYZ D65 with fixed matrices. "
                       "Invert applies the inverse matrix.\n"
                       "No transfer function is applied: the input must be linear. Use ODT LogConvert to "
                       "linearise camera log footage first.",
        .grouping = PLUGIN_GROUP_COLOR "/Transform",
        .majorVersion = PLUGIN_MAJOR_NATRON_ODTGAMUTCONVERT,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/ODTGamutConvert.png",
        .inputs = kODTGamutConvertInputs,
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

    KnobChoiceWPtr inGamut;
    KnobChoiceWPtr outGamut;
    KnobBoolWPtr invert;
    KnobChoiceWPtr chromaticAdaptation;
};

static_assert(PointOp<ODTGamutConvertOp>);

class ODTGamutConvert
    : public ImageNode<ODTGamutConvertOp> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ODTGamutConvert(node);
    }

    explicit ODTGamutConvert(NodePtr node);

    virtual ~ODTGamutConvert();

    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;

    /**
     * @brief The Params the op renders with at (time, view).
     **/
    ODTGamutConvertOp::Params bakeGamutConvert(double time,
                                               ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The op's CPU kernel over one row.
     **/
    void gamutConvertRow(const ODTGamutConvertOp::Params& params,
                         const RowIO& io) const;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Color_ODTGamutConvert_h
