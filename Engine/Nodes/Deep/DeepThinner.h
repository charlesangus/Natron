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

#ifndef Engine_Nodes_Deep_DeepThinner_h
#define Engine_Nodes_Deep_DeepThinner_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/DeepSampleOptimizer.h"
#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectI.h"

#define PLUGINID_NATRON_DEEPTHINNER "DeepThinner"

#define kDeepThinnerParamDepthClip "depthClip"
#define kDeepThinnerParamZNear "zNear"
#define kDeepThinnerParamZFar "zFar"
#define kDeepThinnerParamCullTransparent "cullTransparent"
#define kDeepThinnerParamAlphaThreshold "alphaThreshold"
#define kDeepThinnerParamOcclusionCutoff "occlusionCutoff"
#define kDeepThinnerParamOcclusionAlpha "occlusionAlpha"
#define kDeepThinnerParamContributionCull "contributionCull"
#define kDeepThinnerParamContributionMin "contributionMin"
#define kDeepThinnerParamVolumetricCollapse "volumetricCollapse"
#define kDeepThinnerParamVolumeAlphaMax "volumeAlphaMax"
#define kDeepThinnerParamVolumeGroupSize "volumeGroupSize"
#define kDeepThinnerParamMergeSamples "mergeSamples"
#define kDeepThinnerParamTolerance "tolerance"
#define kDeepThinnerParamColorTolerance "colorTolerance"
#define kDeepThinnerParamMaxSamples "maxSamples"
#define kDeepThinnerParamStatistics "statistics"
#define kDeepThinnerParamUpdateStatistics "updateStatistics"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepThinnerInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
};

/**
 * @brief Reduces the samples of every deep pixel with the passes of
 * DeepSampleOptimizer::thinSamples(). Merged samples composite their members front to back
 * with over, spanning the nearest front to the furthest back; a sample left alone keeps every
 * value. Colours are taken as premultiplied. A source without alpha passes through.
 *
 * Statistics reports the samples the last rendered frame read and wrote, summed over the windows
 * and tiles rendered for it; renders post it to the main thread rather than setting a knob from a
 * render thread.
 **/
class DeepThinner
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepThinner(node);
    }

    explicit DeepThinner(NodePtr node)
        : NativeEffectBase(node)
        , _depthClip()
        , _zNear()
        , _zFar()
        , _cullTransparent()
        , _alphaThreshold()
        , _occlusionCutoff()
        , _occlusionAlpha()
        , _contributionCull()
        , _contributionMin()
        , _volumetricCollapse()
        , _volumeAlphaMax()
        , _volumeGroupSize()
        , _mergeSamples()
        , _tolerance()
        , _colorTolerance()
        , _maxSamples()
        , _statistics()
        , _updateStatistics()
        , _statisticsMutex()
        , _frameStatistics()
        , _statisticsQueued(false)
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

    /**
     * @brief The controls at @p time, as thinSamples() takes them.
     **/
    DeepSampleOptimizer::ThinnerSettings settingsAt(double time) const WARN_UNUSED_RETURN;

    /**
     * @brief The samples the last rendered frame read and wrote, summed over every distinct
     * window rendered for it.
     **/
    long long lastSamplesIn() const WARN_UNUSED_RETURN
    {
        std::lock_guard<std::mutex> lock(_statisticsMutex);

        return _frameStatistics.samplesIn;
    }

    long long lastSamplesOut() const WARN_UNUSED_RETURN
    {
        std::lock_guard<std::mutex> lock(_statisticsMutex);

        return _frameStatistics.samplesOut;
    }

    /**
     * @brief Writes the last rendered frame's counts into the Statistics knob. Main thread only.
     **/
    void updateStatistics();

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPTHINNER,
        .label = "DeepThinner",
        .description = "Reduce the samples of every deep pixel. Up to seven passes run in order, "
                       "over the samples sorted near to far. Depth Clip drops samples outside Z "
                       "Near to Z Far. Cull Transparent drops samples at or below Alpha "
                       "Threshold. Occlusion Cutoff drops everything behind the depth where the "
                       "accumulated alpha reaches Occlusion Alpha. Contribution Cull drops "
                       "samples whose visible contribution is below Contribution Min. Volumetric "
                       "Collapse keeps one of every Volume Group Size consecutive samples below "
                       "Volume Alpha Max. Merge Samples merges runs within Tolerance in depth and "
                       "Color Tolerance in colour. Max Samples keeps only the nearest samples. "
                       "Colours are taken as premultiplied, and merged samples composite with "
                       "over. Statistics shows how many samples the last rendered frame removed.",
        .grouping = PLUGIN_GROUP_DEEP_UTILITY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-thinner.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepThinnerInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateEnabled();
    void postStatistics(const DeepRenderActionArgs& args,
                        const RectI& window,
                        long long samplesIn,
                        long long samplesOut);

    struct WindowStatistics {
        RectI window;
        long long samplesIn;
        long long samplesOut;
    };

    /**
     * @brief The counts of one frame: renders with the same hash, time, view and mipmap level add
     * into it, any other render starts a new one. A window inside one already counted adds
     * nothing, and a window covering counted ones replaces them.
     **/
    struct FrameStatistics {
        bool valid = false;
        U64 hash = 0;
        double time = 0.;
        int view = 0;
        unsigned int mipmapLevel = 0;
        long long samplesIn = 0;
        long long samplesOut = 0;
        std::vector<WindowStatistics> windows;
    };

    KnobBoolWPtr _depthClip;
    KnobDoubleWPtr _zNear;
    KnobDoubleWPtr _zFar;
    KnobBoolWPtr _cullTransparent;
    KnobDoubleWPtr _alphaThreshold;
    KnobBoolWPtr _occlusionCutoff;
    KnobDoubleWPtr _occlusionAlpha;
    KnobBoolWPtr _contributionCull;
    KnobDoubleWPtr _contributionMin;
    KnobBoolWPtr _volumetricCollapse;
    KnobDoubleWPtr _volumeAlphaMax;
    KnobIntWPtr _volumeGroupSize;
    KnobBoolWPtr _mergeSamples;
    KnobDoubleWPtr _tolerance;
    KnobDoubleWPtr _colorTolerance;
    KnobIntWPtr _maxSamples;
    KnobStringWPtr _statistics;
    KnobButtonWPtr _updateStatistics;
    mutable std::mutex _statisticsMutex;
    FrameStatistics _frameStatistics;
    std::atomic<bool> _statisticsQueued;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepThinner_h
