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

#ifndef Engine_Nodes_Deep_DeepShuffle_h
#define Engine_Nodes_Deep_DeepShuffle_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPSHUFFLE "DeepShuffle"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepShuffleInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
};

/**
 * @brief The Shuffle node on deep data: the same in1, in2, out1, out2 and mapping knobs, read
 * the same way, applied to every sample of the deep input.
 *
 * Every output channel outK.i takes the source its mapping row names (a slot channel, 0 or 1),
 * or its implicit source when it has no row (see getEffectiveSource()). Both slots read the one
 * Source input. The colour views (rgba, rgb, alpha, xy) name the bare deep channels R, G, B and
 * A by colour bit; any other layer's channels are named as DeepLayers::channelName() gives them.
 *
 * Only the output channels are written; every other channel, the sample table and the depths
 * stay the input's own storage. An output channel the input lacks is created. A colour channel a
 * slot reads that the input lacks reads 0; a non-colour slot channel the input lacks fails the
 * render naming that channel.
 **/
class DeepShuffle
    : public NativeEffectBase,
      public ShuffleMapHolder {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepShuffle(node);
    }

    explicit DeepShuffle(NodePtr node);

    virtual ~DeepShuffle();

    virtual void onChannelsSelectorRefreshed() OVERRIDE FINAL;

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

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

    /**
     * @brief The Source's channels plus every channel an output writes.
     **/
    virtual void getDeepLayers(double time, ViewIdx view, std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

    virtual std::string getSlotLayer(int slot) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief As Shuffle::getOutputLayer(): out2 resolves to None when it names out1's layer or
     * shares a colour bit with it.
     **/
    virtual std::string getOutputLayer(int slot) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief As Shuffle::getEffectiveSource(): a mapping row as stored; otherwise 0 for a None
     * slot, the slot's channel on the same colour bit between two colour views (0 when the slot's
     * view lacks that bit), and inK.i in every other case.
     **/
    virtual ShuffleSource getEffectiveSource(int outSlot, int outIndex, double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief One deep channel an output writes and what it reads: a constant, or the input
     * channel named source. A source the input lacks reads 0.
     **/
    struct ChannelWrite {
        enum Kind {
            eZero,
            eOne,
            eChannel
        };

        std::string name;
        Kind kind;
        std::string source;

        ChannelWrite()
            : name()
            , kind(eZero)
            , source()
        {
        }
    };

    /**
     * @brief Every deep channel the outputs write at (time, view), out1's first, each name once.
     * Returns false, with *message naming the channel, when a non-colour slot channel an output
     * reads is not in the connected Source.
     **/
    bool resolveWrites(double time, ViewIdx view, std::vector<ChannelWrite>* writes, std::string* message) WARN_UNUSED_RETURN;

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPSHUFFLE,
        .label = "DeepShuffle",
        .description = "Rearrange the channels of every deep sample between layers. Two input slots, each a "
                       "layer of the Source, feed two output layers; every output channel takes a slot "
                       "channel, 0 or 1, and by default the same channel of its own slot. Writing a channel "
                       "the Source lacks creates it. Every other channel, and the samples and their depths, "
                       "pass through unchanged.",
        .grouping = PLUGIN_GROUP_DEEP,
        .majorVersion = 1,
        .minorVersion = 0,
        .outputKind = eDataKindDeep,
        .inputs = kDeepShuffleInputs,
    };

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The layer layerID names on the deep stream: a colour view as is, otherwise the
     * Source's layer of that ID and then the project's. False when neither knows it.
     **/
    bool resolveLayer(const std::string& layerID,
                      const std::list<ImageLayerDesc>& present,
                      ImageLayerDesc* desc) const WARN_UNUSED_RETURN;

    std::string buildSubLabel();

    void refreshSubLabel();

    KnobLayerSelectWPtr _in1;
    KnobLayerSelectWPtr _in2;
    KnobLayerSelectWPtr _out1;
    KnobLayerSelectWPtr _out2;
    std::weak_ptr<KnobShuffleMap> _mapping;
    mutable std::mutex _registrySignatureMutex;
    std::string _registrySignature;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepShuffle_h
