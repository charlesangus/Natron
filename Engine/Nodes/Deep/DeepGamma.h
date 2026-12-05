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

#ifndef Engine_Nodes_Deep_DeepGamma_h
#define Engine_Nodes_Deep_DeepGamma_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Deep/DeepScalarOps.h"

#define PLUGINID_NATRON_DEEPGAMMA "DeepGamma"

NATRON_NAMESPACE_ENTER

/**
 * @brief Apply a gamma curve to the colour channels of every deep sample, raising them to the power of one over Value, one value per channel. Values that are not positive are left unchanged.
 **/
class DeepGamma
    : public DeepScalarOpNode<DeepScalarOpKind::Gamma> {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepGamma(node);
    }

    explicit DeepGamma(NodePtr node);

    virtual ~DeepGamma();

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPGAMMA,
        .label = "DeepGamma",
        .description = "Apply a gamma curve to the colour channels of every deep sample, raising them to the power of one over Value, one value per channel. Values that are not positive are left unchanged.",
        .grouping = PLUGIN_GROUP_DEEP_COLOR,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-gamma.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepGamma_h
