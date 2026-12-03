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

#ifndef Engine_Nodes_Deep_DeepBlur_h
#define Engine_Nodes_Deep_DeepBlur_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPBLUR "DeepBlur"

#define kDeepBlurParamChannels "channels"
#define kDeepBlurParamFilter "filter"
#define kDeepBlurParamFilterBox "box"
#define kDeepBlurParamFilterGaussian "gaussian"
#define kDeepBlurParamBlurWidth "blurWidth"
#define kDeepBlurParamBlurHeight "blurHeight"
#define kDeepBlurParamKernelQuality "kernelQuality"
#define kDeepBlurParamKernelQualityLow "low"
#define kDeepBlurParamKernelQualityMedium "medium"
#define kDeepBlurParamKernelQualityHigh "high"
#define kDeepBlurParamAlphaCorrection "alphaCorrection"
#define kDeepBlurParamEdgeHandling "edgeHandling"
#define kDeepBlurParamEdgeHandlingPad "pad"
#define kDeepBlurParamEdgeHandlingClamp "clamp"
#define kDeepBlurParamEdgeHandlingWrap "wrap"
#define kDeepBlurParamMaxSamples "maxSamples"
#define kDeepBlurParamMergeTolerance "mergeTolerance"
#define kDeepBlurParamColorTolerance "colorTolerance"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepBlurInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
};

/**
 * @brief Blurs a deep image while keeping every sample's depth, so that flattening the result
 * gives the flat blur of the flattened input.
 *
 * Each input pixel's samples are first turned into what each contributes to the pixel's
 * flattened value (its premultiplied channels times the transmittance of the samples in front
 * of it). An output pixel gathers the contributions of every input pixel under the kernel,
 * weighted by the kernel, as samples at their own depths: contributions are additive where
 * "over" is not, so the gathered samples flatten to the kernel-weighted sum of the neighbours'
 * flattened values whatever depths they come from. Samples at exactly the same depth range are
 * merged into one; volumetric samples are cut at every depth where another sample starts or
 * ends, so the merged result is tidy. The contributions are then turned back into samples whose
 * front-to-back "over" reproduces them, each alpha being its contribution over the
 * transmittance left in front of it.
 *
 * With Alpha Correction off, the gathered samples are instead the neighbours' own samples scaled
 * by the kernel, kept as they are: each is then composited under the others gathered in front
 * of it, so the result flattens darker and less covered than the flat blur wherever samples from
 * different depths meet.
 *
 * Merge Tolerance and Color Tolerance then merge runs of neighbouring samples close in depth and
 * colour, and Max Samples folds whatever lies behind the last sample it allows into that sample.
 * Both act on contributions, so neither changes the flattened result.
 *
 * The blur is separable: the horizontal pass's contributions are gathered vertically, which
 * gives the same flattened result as the two-dimensional kernel at a cost linear in each
 * radius. Alpha is always blurred, since it carries the coverage; a channel the Channels knob
 * leaves out keeps each pixel's own flattened value, being gathered from the centre pixel alone.
 **/
class DeepBlur
    : public NativeEffectBase {
public:
    enum FilterEnum {
        eFilterBox = 0,
        eFilterGaussian
    };

    enum KernelQualityEnum {
        eKernelQualityLow = 0,
        eKernelQualityMedium,
        eKernelQualityHigh
    };

    enum EdgeHandlingEnum {
        eEdgeHandlingPad = 0,
        eEdgeHandlingClamp,
        eEdgeHandlingWrap
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepBlur(node);
    }

    explicit DeepBlur(NodePtr node)
        : NativeEffectBase(node)
        , _channels()
        , _filter()
        , _blurWidth()
        , _blurHeight()
        , _kernelQuality()
        , _alphaCorrection()
        , _edgeHandling()
        , _maxSamples()
        , _mergeTolerance()
        , _colorTolerance()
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
     * @brief The number of pixels the kernel reads on each side for a blur radius in pixels:
     * ceil(radius), 0 for a radius of 0 or less.
     **/
    static int kernelRadius(double radiusInPixels) WARN_UNUSED_RETURN;

    /**
     * @brief The weights of one axis of the kernel for a blur radius in pixels, offsets
     * -kernelRadius() to kernelRadius(), {1} when the radius gives no blur.
     *
     * The Gaussian's standard deviation is radius / 3. Low quality samples it at the pixel
     * centres unnormalised, so the weights do not sum to exactly 1; Medium normalises those
     * samples to sum 1; High integrates the Gaussian over 2 kernelRadius() + 1 equal cells
     * spanning plus and minus 3.5 standard deviations, then normalises. The box spans radius
     * pixels on each side of the centre pixel, its end pixels weighted by the part of them it
     * covers, and sums to 1 whatever the quality.
     **/
    static std::vector<float> kernelWeights(FilterEnum filter,
                                            KernelQualityEnum quality,
                                            double radiusInPixels) WARN_UNUSED_RETURN;

private:
    struct Settings {
        FilterEnum filter;
        KernelQualityEnum quality;
        EdgeHandlingEnum edgeHandling;
        bool alphaCorrection;
        double blurWidth;
        double blurHeight;
        int maxSamples;
        double mergeTolerance;
        double colorTolerance;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPBLUR,
        .label = "DeepBlur",
        .description = "Blur a deep image, keeping every sample's depth: an output pixel gathers "
                       "the samples of the input pixels under the kernel at their own depths, "
                       "weighted so that the result flattens to the blur of the flattened input "
                       "and a fully covered region stays fully covered. Samples at the same depth "
                       "are merged into one; Merge Tolerance, Color Tolerance and Max Samples "
                       "merge further to keep the sample count manageable, without changing the "
                       "flattened result. Channels picks the channels blurred; the others keep "
                       "each pixel's own flattened value, and alpha is always blurred.",
        .grouping = PLUGIN_GROUP_DEEP_FILTER,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-blur.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepBlurInputs,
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

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    Settings readSettings(double time) const WARN_UNUSED_RETURN;

    /**
     * @brief The kernel's reach in canonical units along x and y at scale, for pixel aspect
     * ratio par.
     **/
    static void canonicalReach(const Settings& settings,
                               const RenderScale& scale,
                               double par,
                               double* dx,
                               double* dy);

    /**
     * @brief Whether each of channelNames is blurred at (time, view); "A" always is.
     **/
    std::vector<char> selectedChannels(double time,
                                       ViewIdx view,
                                       const std::vector<std::string>& channelNames);

    KnobChannelSetWPtr _channels;
    KnobChoiceWPtr _filter;
    KnobDoubleWPtr _blurWidth;
    KnobDoubleWPtr _blurHeight;
    KnobChoiceWPtr _kernelQuality;
    KnobBoolWPtr _alphaCorrection;
    KnobChoiceWPtr _edgeHandling;
    KnobIntWPtr _maxSamples;
    KnobDoubleWPtr _mergeTolerance;
    KnobDoubleWPtr _colorTolerance;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepBlur_h
