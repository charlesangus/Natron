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

#ifndef Engine_Nodes_Deep_DeepSlice_h
#define Engine_Nodes_Deep_DeepSlice_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPSLICE "DeepSlice"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepSliceInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
};

/**
 * @brief Keeps the part of the deep input lying between Near and Far in depth, or the part lying
 * outside that range. Unlike DeepCrop, a volumetric sample crossing a cut is split there with
 * DeepPixelOps::splitVolumeSample() and only the piece on the kept side survives, so the cut
 * falls exactly at the plane rather than at whole samples.
 *
 * The range is half-open, [Near, Far): a point sample at Near is inside and one at Far is not, so
 * slicing at a depth with Keep Inside on one node and Keep Outside on another splits the input
 * into two parts that combine back into it. Near Fade and Far Fade ramp the kept part's weight
 * linearly from 0 at the cut to 1 that far inside it; every channel of a sample, alpha included,
 * is scaled by its weight, which a volumetric piece takes at its middle. Keep Outside uses one
 * minus that weight, so the two choices are complements of each other.
 **/
class DeepSlice
    : public NativeEffectBase {
public:
    enum KeepEnum {
        eKeepInside = 0,
        eKeepOutside
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepSlice(node);
    }

    explicit DeepSlice(NodePtr node)
        : NativeEffectBase(node)
        , _near()
        , _far()
        , _nearFade()
        , _farFade()
        , _keep()
    {
    }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPSLICE,
        .label = "DeepSlice",
        .description = "Keep the part of the deep input between Near and Far in depth, or the part "
                       "outside it. A volumetric sample crossing Near or Far is split at the plane "
                       "rather than kept or dropped whole. Near Fade and Far Fade ramp the kept "
                       "part in from each cut. A point at Near is inside, one at Far is outside.",
        .grouping = PLUGIN_GROUP_DEEP_MERGE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-slice.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepSliceInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobDoubleWPtr _near;
    KnobDoubleWPtr _far;
    KnobDoubleWPtr _nearFade;
    KnobDoubleWPtr _farFade;
    KnobChoiceWPtr _keep;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepSlice_h
