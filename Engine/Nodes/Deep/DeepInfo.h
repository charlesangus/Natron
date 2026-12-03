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

#ifndef Engine_Nodes_Deep_DeepInfo_h
#define Engine_Nodes_Deep_DeepInfo_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <utility>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPINFO "DeepInfo"

#define kDeepInfoParamMinZ "minZ"
#define kDeepInfoParamMaxZBack "maxZBack"
#define kDeepInfoParamTotalSamples "totalSamples"
#define kDeepInfoParamMaxSamplesPerPixel "maxSamplesPerPixel"
#define kDeepInfoParamLayers "layers"
#define kDeepInfoParamChannels "channels"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepInfoInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
};

/**
 * @brief Passes a deep image through unchanged and reports statistics of the whole image at the
 * current frame in read-only knobs.
 *
 * The output aliases the input, so the node costs one scan of the depth channels and the sample
 * counts. Its region of interest is the whole of the input's region of definition, so the
 * statistics never describe just the tile being rendered. Nothing is reported per pixel.
 *
 * Each render records its statistics against the node's hash and its time; the knobs show the
 * entry for the current hash and frame, so they follow the timeline, and an upstream edit that is
 * undone shows the earlier entry again even when the render comes from the cache. A frame without
 * an entry shows zeros. Of the renders at one hash and time, the one at the finest render scale
 * wins, so a reduced viewer render never replaces a full-resolution count.
 **/
class DeepInfo
    : public NativeEffectBase {
public:
    struct Stats {
        float minZ;
        float maxZBack;
        U64 totalSamples;
        U32 maxSamplesPerPixel;
        std::string channels;

        Stats()
            : minZ(0.f)
            , maxZBack(0.f)
            , totalSamples(0)
            , maxSamplesPerPixel(0)
            , channels()
        {
        }
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepInfo(node);
    }

    explicit DeepInfo(NodePtr node)
        : NativeEffectBase(node)
        , _minZ()
        , _maxZBack()
        , _totalSamples()
        , _maxSamplesPerPixel()
        , _layers()
        , _channels()
        , _statsMutex()
        , _recorded()
        , _recordSequence(0)
        , _refreshPending(false)
    {
    }

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The statistics of every sample in image. Samples whose depths are not finite are
     * left out of the depth range; an image without samples reports 0 for both ends.
     **/
    static Stats computeStats(const DeepImage& image) WARN_UNUSED_RETURN;

    /**
     * @brief Shows the statistics recorded for the node's current hash and time in the knobs, or
     * zeros when no render has recorded any. Main thread only.
     **/
    void refreshStatsDisplay(double time);

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPINFO,
        .label = "DeepInfo",
        .description = "Reports whole-image statistics of a deep image at the current frame: the "
                       "nearest Z and the furthest ZBack of any sample, the total number of samples, "
                       "the most samples any one pixel holds, and the layers and channels present. "
                       "The image is passed through unchanged. The values follow the timeline and "
                       "upstream changes, and are filled once the node has rendered. A render at a "
                       "reduced scale, such as in a zoomed-out viewer, counts the reduced image until "
                       "the node renders at full resolution. They do not describe individual pixels.",
        .grouping = PLUGIN_GROUP_DEEP_UTILITY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-info.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepInfoInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void refreshExtraStateAfterTimeChanged(bool isPlayback, double time) OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    struct Recorded {
        Stats stats;
        unsigned int mipmapLevel = 0;
        int view = 0;
        U64 sequence = 0;
    };

    typedef std::pair<U64, double> StatsKey;

    void recordStats(U64 hash, double time, unsigned int mipmapLevel, int view, const Stats& stats);

    void scheduleRefresh();

    KnobDoubleWPtr _minZ;
    KnobDoubleWPtr _maxZBack;
    KnobStringWPtr _totalSamples;
    KnobIntWPtr _maxSamplesPerPixel;
    KnobStringWPtr _layers;
    KnobStringWPtr _channels;

    std::mutex _statsMutex;
    std::map<StatsKey, Recorded> _recorded;
    U64 _recordSequence;
    std::atomic<bool> _refreshPending;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepInfo_h
