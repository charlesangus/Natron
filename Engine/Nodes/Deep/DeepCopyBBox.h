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

#ifndef Engine_Nodes_Deep_DeepCopyBBox_h
#define Engine_Nodes_Deep_DeepCopyBBox_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPCOPYBBOX "DeepCopyBBox"

#define kDeepCopyBBoxInputSource 0
#define kDeepCopyBBoxInputBBox 1

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepCopyBBoxInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
    InputSpec { .label = "BBox", .kind = eDataKindDeep, .optional = true },
};

/**
 * @brief The Source's deep samples within the region of definition of the BBox input; the
 * Source as is while BBox is not connected.
 **/
class DeepCopyBBox
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPCOPYBBOX,
        .label = "DeepCopyBBox",
        .description = "Gives the deep Source the region of definition of the BBox input, leaving the "
                       "samples as they are.",
        .grouping = PLUGIN_GROUP_DEEP_TRANSFORM,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-copy-bbox.svg",
        .isWriter = false,
        .outputKind = eDataKindDeep,
        .inputs = kDeepCopyBBoxInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepCopyBBox(node);
    }

    explicit DeepCopyBBox(NodePtr node)
        : NativeEffectBase(node)
    {
    }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL
    {
    }

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepCopyBBox_h
