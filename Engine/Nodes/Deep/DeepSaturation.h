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

#ifndef Engine_Nodes_Deep_DeepSaturation_h
#define Engine_Nodes_Deep_DeepSaturation_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Deep/DeepColorOpBase.h"

#define PLUGINID_NATRON_DEEPSATURATION "DeepSaturation"

#define kDeepSaturationParamSaturation "saturation"
#define kDeepSaturationParamLuminanceMath "luminanceMath"

NATRON_NAMESPACE_ENTER

/**
 * @brief Changes the saturation of every deep sample: each processed channel becomes value * saturation + luma * (1 - saturation), luma being computed from the first three channels of the channel's layer by Luminance Math.
 **/
class DeepSaturation
    : public DeepColorOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepSaturation(node);
    }

    explicit DeepSaturation(NodePtr node);

    virtual ~DeepSaturation();

    enum LuminanceMathEnum {
        eLuminanceMathRec709 = 0,
        eLuminanceMathCcir601,
        eLuminanceMathAverage,
        eLuminanceMathMaximum
    };

    /**
     * @brief The grey of color, its first three channels, by math.
     **/
    static double luma(LuminanceMathEnum math, const double color[3]) WARN_UNUSED_RETURN;

protected:
    virtual void initializeColorOpKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual DeepColorOpPtr makeColorOp(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPSATURATION,
        .label = "DeepSaturation",
        .description = "Change the saturation of every deep sample, unpremultiplied by its alpha when Unpremult is on. Luminance Math sets how the grey each sample moves toward is computed from its colour.",
        .grouping = PLUGIN_GROUP_DEEP_COLOR,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-saturation.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    KnobDoubleWPtr _saturation;
    KnobChoiceWPtr _luminanceMath;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepSaturation_h
