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

#ifndef Engine_Nodes_Deep_DeepCompact_h
#define Engine_Nodes_Deep_DeepCompact_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/DeepCompaction.h"
#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPCOMPACT "DeepCompact"

#define kDeepCompactParamMergeDistance "mergeDistance"
#define kDeepCompactParamMaxSamples "maxSamples"
#define kDeepCompactParamAlphaCull "alphaCull"
#define kDeepCompactParamOcclusionCutoff "occlusionCutoff"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepCompactInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
};

/**
 * @brief Reduces the number of samples per pixel with DeepCompaction, which documents the four
 * controls and the exact merge rule. Every channel of the input passes through; samples that are
 * merged are combined channel by channel, and an input that is not tidy is tidied first. The
 * output is tidy. With every control at its off value the node is an identity of its input.
 **/
class DeepCompact
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepCompact(node);
    }

    explicit DeepCompact(NodePtr node)
        : NativeEffectBase(node)
        , _mergeDistance()
        , _maxSamples()
        , _alphaCull()
        , _occlusionCutoff()
        , _info()
    {
    }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPCOMPACT,
        .label = "DeepCompact",
        .description = "Reduce the number of samples per pixel of a deep image. Samples whose "
                       "alpha is below Alpha Cull, and samples behind an accumulated alpha of "
                       "Occlusion Cutoff, are dropped; point samples within Merge Distance of "
                       "one another are merged, while volume samples are kept apart so a "
                       "volume keeps its depth profile; and a pixel over Max Samples has its two closest "
                       "neighbouring samples merged until it fits. Merging composites the pair "
                       "front to back, so the flattened image is unchanged.",
        .grouping = PLUGIN_GROUP_DEEP_UTILITY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-compact.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepCompactInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool isIdentity(double time,
                            const RenderScale& scale,
                            const RectI& roi,
                            ViewIdx view,
                            double* inputTime,
                            ViewIdx* inputView,
                            int* inputNb) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    DeepCompaction::Settings readSettings(double time) const WARN_UNUSED_RETURN;

    KnobDoubleWPtr _mergeDistance;
    KnobIntWPtr _maxSamples;
    KnobDoubleWPtr _alphaCull;
    KnobDoubleWPtr _occlusionCutoff;
    KnobStringWPtr _info;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepCompact_h
