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

#ifndef Engine_Nodes_Deep_DeepTransform_h
#define Engine_Nodes_Deep_DeepTransform_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"

#define PLUGINID_NATRON_DEEPTRANSFORM "DeepTransform"

#define kDeepTransformParamTranslate "translate"
#define kDeepTransformParamRotate "rotate"
#define kDeepTransformParamScale "scale"
#define kDeepTransformParamSkewX "skewX"
#define kDeepTransformParamSkewY "skewY"
#define kDeepTransformParamSkewOrder "skewOrder"
#define kDeepTransformParamAmount "transformAmount"
#define kDeepTransformParamCenter "center"
#define kDeepTransformParamResetCenter "resetCenter"
#define kDeepTransformParamCenterChanged "transformCenterChanged"
#define kDeepTransformParamInvert "invert"
#define kDeepTransformParamFilter "filter"
#define kDeepTransformParamFilterImpulse "impulse"
#define kDeepTransformParamFilterBox "box"
#define kDeepTransformParamFilterBilinear "bilinear"
#define kDeepTransformParamSupersampling "supersampling"
#define kDeepTransformParamMotionBlur "motionBlur"
#define kDeepTransformParamDirectionalBlur "directionalBlur"
#define kDeepTransformParamShutter "shutter"
#define kDeepTransformParamShutterOffset "shutterOffset"
#define kDeepTransformParamShutterCustomOffset "shutterCustomOffset"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepTransformInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
};

/**
 * @brief Translates, rotates, scales and skews a deep image about a centre, keeping every
 * sample's depth, so that flattening the result gives the same transform of the flattened input.
 *
 * Each output pixel is mapped back into the input through the inverse matrix, and the filter
 * turns that into a weight per input pixel: Impulse takes the pixel under the output pixel's
 * centre, Box the share of a grid of points spread over the output pixel that land in each input
 * pixel, Bilinear the four pixels around the centre's image. With motion blur, the weights are
 * averaged over matrices spread across the shutter (or along the transform, in directional
 * mode).
 *
 * An output pixel fed by one input pixel alone at full weight is that pixel's samples, copied
 * exactly: identity, whole-pixel translations and quarter turns about a pixel corner move samples
 * without touching them. Anywhere else, every contributing input pixel's samples are turned into
 * what each contributes to its pixel's flattened value (its premultiplied channels times the
 * transmittance of the samples in front of it), scaled by the pixel's weight and gathered at
 * their own depths. Contributions add where "over" does not, so the gathered samples flatten to
 * the weighted sum of the input pixels' flattened values. Volumetric samples are cut wherever
 * another sample starts or ends, samples covering the same depth range are summed, and the
 * contributions are turned back into samples whose front-to-back "over" reproduces them.
 **/
class DeepTransform
    : public NativeEffectBase {
public:
    enum FilterEnum {
        eFilterImpulse = 0,
        eFilterBox,
        eFilterBilinear
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepTransform(node);
    }

    explicit DeepTransform(NodePtr node)
        : NativeEffectBase(node)
        , _translate()
        , _rotate()
        , _scale()
        , _skewX()
        , _skewY()
        , _skewOrder()
        , _amount()
        , _center()
        , _resetCenter()
        , _centerChanged()
        , _invert()
        , _filter()
        , _supersampling()
        , _motionBlur()
        , _directionalBlur()
        , _shutter()
        , _shutterOffset()
        , _shutterCustomOffset()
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
     * @brief Moves the centre to the middle of the source's region of definition (the project
     * window when that is empty), changing translate so that the image does not move. Nothing
     * happens without a source or with an infinite source region.
     **/
    void resetCenter(double time);

private:
    struct Settings {
        TransformMath::TransformParams transform;
        bool invert = false;
        FilterEnum filter = eFilterBox;
        int supersampling = 1;
        Resampler::BlurSettings blur;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPTRANSFORM,
        .label = "DeepTransform",
        .description = "Translate, rotate, scale and skew a deep image about a centre, keeping "
                       "every sample's depth. Each output pixel gathers the samples of the input "
                       "pixels it maps back onto, weighted so that the result flattens to the "
                       "same transform of the flattened input. A pixel that maps onto a single "
                       "input pixel, as under whole-pixel translations and quarter turns, gets "
                       "that pixel's samples unchanged. Motion blur averages the transform over "
                       "the shutter.",
        .grouping = PLUGIN_GROUP_DEEP_TRANSFORM,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-transform.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepTransformInputs,
    };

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

    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;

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

    static bool isIdentity(const Settings& settings) WARN_UNUSED_RETURN;

    /**
     * @brief The canonical matrix at (time, amount) Resampler's region and sampling helpers
     * expect: the inverse (output to input) one with invert false, the forward one with it true.
     **/
    Resampler::CanonicalTransformFn canonicalTransform() const WARN_UNUSED_RETURN;

    RectD projectRect() const WARN_UNUSED_RETURN;

    void updateShutterEnabled();

    KnobDoubleWPtr _translate;
    KnobDoubleWPtr _rotate;
    KnobDoubleWPtr _scale;
    KnobDoubleWPtr _skewX;
    KnobDoubleWPtr _skewY;
    KnobChoiceWPtr _skewOrder;
    KnobDoubleWPtr _amount;
    KnobDoubleWPtr _center;
    KnobButtonWPtr _resetCenter;
    KnobBoolWPtr _centerChanged;
    KnobBoolWPtr _invert;
    KnobChoiceWPtr _filter;
    KnobIntWPtr _supersampling;
    KnobDoubleWPtr _motionBlur;
    KnobBoolWPtr _directionalBlur;
    KnobDoubleWPtr _shutter;
    KnobChoiceWPtr _shutterOffset;
    KnobDoubleWPtr _shutterCustomOffset;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepTransform_h
