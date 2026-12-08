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

#ifndef Engine_Nodes_Deep_DeepClamp_h
#define Engine_Nodes_Deep_DeepClamp_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Deep/DeepColorOpBase.h"

#define PLUGINID_NATRON_DEEPCLAMP "DeepClamp"

#define kDeepClampParamMinimum "minimum"
#define kDeepClampParamMinimumEnable "minimumEnable"
#define kDeepClampParamMaximum "maximum"
#define kDeepClampParamMaximumEnable "maximumEnable"
#define kDeepClampParamMinClampTo "minClampTo"
#define kDeepClampParamMinClampToEnable "minClampToEnable"
#define kDeepClampParamMaxClampTo "maxClampTo"
#define kDeepClampParamMaxClampToEnable "maxClampToEnable"

NATRON_NAMESPACE_ENTER

/**
 * @brief Clamps the colour channels of every deep sample. A value below Minimum, when Minimum Enable is on, becomes Minimum, or Min Clamp To when Min Clamp To Enable is on; a value above Maximum, when Maximum Enable is on, becomes Maximum, or Max Clamp To when Max Clamp To Enable is on.
 **/
class DeepClamp
    : public DeepColorOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepClamp(node);
    }

    explicit DeepClamp(NodePtr node);

    virtual ~DeepClamp();

protected:
    virtual void initializeColorOpKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual DeepColorOpPtr makeColorOp(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPCLAMP,
        .label = "DeepClamp",
        .description = "Clamp the colour channels of every deep sample between Minimum and Maximum, unpremultiplied by its alpha when Unpremult is on. A value past either bound can be set to a constant of its own instead of the bound.",
        .grouping = PLUGIN_GROUP_DEEP_COLOR,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-clamp.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    KnobColorWPtr _minimum;
    KnobBoolWPtr _minimumEnable;
    KnobColorWPtr _maximum;
    KnobBoolWPtr _maximumEnable;
    KnobColorWPtr _minClampTo;
    KnobBoolWPtr _minClampToEnable;
    KnobColorWPtr _maxClampTo;
    KnobBoolWPtr _maxClampToEnable;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepClamp_h
