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

#ifndef Engine_Nodes_Deep_DeepDepthBlur_h
#define Engine_Nodes_Deep_DeepDepthBlur_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPDEPTHBLUR "DeepDepthBlur"

#define kDeepDepthBlurParamSpread "spread"
#define kDeepDepthBlurParamNumSamples "numSamples"
#define kDeepDepthBlurParamFalloff "falloff"
#define kDeepDepthBlurParamSampleType "sampleType"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepDepthBlurInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
    InputSpec { .label = "Ref", .kind = eDataKindDeep, .optional = true },
};

/**
 * @brief Blurs deep samples along depth: every sample is split into Num Samples sub-samples
 * spaced evenly over Spread, centred on the sample's front depth, each taking a share of its
 * alpha by the Falloff weights. A sub-sample with weight w gets alpha 1 - (1 - a)^w, so the
 * sub-samples together cover exactly what the sample did, and its other channels are scaled
 * by the same ratio to its alpha. Sub-samples carrying almost no alpha are dropped.
 *
 * A sample with almost no alpha passes through, and with Ref connected only the samples whose
 * depth range, widened by half of Spread on either side, overlaps one of Ref's samples at that
 * pixel are blurred. The output is sorted by front depth, each sample's back depth clamped to
 * the next one's front.
 **/
class DeepDepthBlur
    : public NativeEffectBase {
public:
    enum FalloffEnum {
        eFalloffLinear = 0,
        eFalloffGaussian,
        eFalloffSmoothstep,
        eFalloffExponential
    };

    enum SampleTypeEnum {
        eSampleTypeVolumetric = 0,
        eSampleTypeFlat
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepDepthBlur(node);
    }

    explicit DeepDepthBlur(NodePtr node)
        : NativeEffectBase(node)
        , _spread()
        , _numSamples()
        , _falloff()
        , _sampleType()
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
     * @brief The share of a sample's alpha each of @p numSamples sub-samples takes, front to
     * back: the falloff curve sampled evenly from -1 to 1 and normalised to sum to 1. One
     * sub-sample takes it all.
     **/
    static std::vector<float> falloffWeights(int numSamples, FalloffEnum falloff) WARN_UNUSED_RETURN;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPDEPTHBLUR,
        .label = "DeepDepthBlur",
        .description = "Blur deep samples along depth: each sample is split into Num Samples "
                       "sub-samples spread over Spread around its depth, weighted by Falloff, "
                       "so that together they cover what the sample did. Sample Type makes the "
                       "sub-samples volumes filling their share of the range or points at its "
                       "centre. With Ref connected, only the samples near one of Ref's samples "
                       "are blurred.",
        .grouping = PLUGIN_GROUP_DEEP_FILTER,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-depth-blur.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepDepthBlurInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobDoubleWPtr _spread;
    KnobIntWPtr _numSamples;
    KnobChoiceWPtr _falloff;
    KnobChoiceWPtr _sampleType;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepDepthBlur_h
