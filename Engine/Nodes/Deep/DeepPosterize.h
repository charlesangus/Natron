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

#ifndef Engine_Nodes_Deep_DeepPosterize_h
#define Engine_Nodes_Deep_DeepPosterize_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Deep/DeepColorOpBase.h"

#define PLUGINID_NATRON_DEEPPOSTERIZE "DeepPosterize"

#define kDeepPosterizeParamLevels "levels"

NATRON_NAMESPACE_ENTER

/**
 * @brief Posterizes the colour channels of every deep sample to Levels steps per unit: each value is truncated toward zero to a multiple of 1 / Levels. A Levels below 1 is taken as 1.
 **/
class DeepPosterize
    : public DeepColorOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepPosterize(node);
    }

    explicit DeepPosterize(NodePtr node);

    virtual ~DeepPosterize();

protected:
    virtual void initializeColorOpKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual DeepColorOpPtr makeColorOp(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPPOSTERIZE,
        .label = "DeepPosterize",
        .description = "Reduce the colour channels of every deep sample to Levels steps per unit, truncating each value toward zero, unpremultiplied by its alpha when Unpremult is on.",
        .grouping = PLUGIN_GROUP_DEEP_COLOR,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-posterize.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    KnobDoubleWPtr _levels;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepPosterize_h
