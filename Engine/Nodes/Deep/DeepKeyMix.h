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

#ifndef Engine_Nodes_Deep_DeepKeyMix_h
#define Engine_Nodes_Deep_DeepKeyMix_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <set>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPKEYMIX "DeepKeyMix"

#define kDeepKeyMixParamChannels "channels"
#define kDeepKeyMixParamMaskInvert "maskInvert"
#define kDeepKeyMixParamMix "mix"
#define kDeepKeyMixParamSetBBox "setBBox"

#define kDeepKeyMixInputB 0
#define kDeepKeyMixInputA 1
#define kDeepKeyMixInputMask 2

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepKeyMixInputs[] = {
    InputSpec { .label = "B", .kind = eDataKindDeep, .role = InputRole::Source, .optional = true },
    InputSpec { .label = "A", .kind = eDataKindDeep, .role = InputRole::Source, .optional = true },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

/**
 * @brief KeyMix on deep data: puts A's samples over B's where the flat mask is.
 *
 * Each pixel's mixing value m is the mask channel clamped to [0, 1], inverted when Invert Mask
 * is on, times Mix; an unconnected or disabled mask leaves B untouched. At m <= 0 the pixel is B's
 * samples, at m >= 1 A's. In between it holds B's samples with the selected channels scaled by
 * 1 - m followed by A's samples with them scaled by m; depths are never scaled, so flattening
 * the pixel blends B and A by m. A channel left out of Channels keeps B's value on B's samples
 * and reads zero on A's, and with any channel left out B's samples are kept at every m.
 **/
class DeepKeyMix
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPKEYMIX,
        .label = "DeepKeyMix",
        .description = "Copies the deep samples of A over those of B where the mask is, B's elsewhere. "
                       "A soft mask, or a Mix below 1, keeps both inputs' samples in the pixel, B's "
                       "scaled by one minus the mask and A's by the mask. Without a mask B passes "
                       "through unchanged.",
        .grouping = PLUGIN_GROUP_DEEP_MERGE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-keymix.svg",
        .isWriter = false,
        .outputKind = eDataKindDeep,
        .inputs = kDeepKeyMixInputs,
    };

    enum BBoxEnum {
        eBBoxUnion = 0,
        eBBoxB,
        eBBoxA
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepKeyMix(node);
    }

    explicit DeepKeyMix(NodePtr node);

    virtual ~DeepKeyMix();

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    /**
     * @brief The union of A's and B's regions, B's or A's as Set BBox chooses; B's when A is not
     * connected and A's when B is not.
     **/
    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getDeepLayers(double time,
                               ViewIdx view,
                               std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The deep channel names Channels selects among both inputs' layers at time and view.
    std::set<std::string> selectedChannels(double time,
                                           ViewIdx view) WARN_UNUSED_RETURN;

    // Whether the mask applies nothing, so B passes through: unconnected, disabled or set to no channel.
    bool isMaskOpen(double time,
                    ViewIdx view) WARN_UNUSED_RETURN;

    // The mask over bounds and the index of its channel in it; a null image when it is open.
    ImagePtr renderMask(const DeepRenderActionArgs& args,
                        const RectI& bounds,
                        int* channelIndex,
                        bool* failed) WARN_UNUSED_RETURN;

    KnobChannelSetWPtr _channels;
    KnobBoolWPtr _maskInvert;
    KnobDoubleWPtr _mix;
    KnobChoiceWPtr _setBBox;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepKeyMix_h
