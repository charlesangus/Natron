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

#ifndef Engine_Nodes_Deep_DeepColorOpBase_h
#define Engine_Nodes_Deep_DeepColorOpBase_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <memory>
#include <string>
#include <vector>

#include <QString>

#include "Engine/ColorWheelMath.h"
#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define kDeepColorOpParamChannels "channels"
#define kDeepColorOpParamUnpremult "unpremult"
#define kDeepColorOpParamDeepMask "deepMask"
#define kDeepColorOpParamInvertDeepMask "invertDeepMask"
#define kDeepColorOpParamUnpremultDeepMask "unpremultDeepMask"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kDeepColorOpInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindDeep },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
};

/**
 * @brief The colour operation of a DeepColorOpBase node over one render, its knobs read once
 * before the render starts. It is called concurrently from several threads, so it must not
 * change once built.
 **/
class DeepColorOp {
public:
    virtual ~DeepColorOp()
    {
    }

    /**
     * @brief Whether perSample() is to be called for every sample. On a node that names
     * auxiliary channels (DeepColorOpBase::getAuxiliaryChannels()), perSampleAuxiliary() gives
     * the per-sample value instead and perSample() is never called.
     **/
    virtual bool readsSampleColor() const
    {
        return false;
    }

    /**
     * @brief A value computed once per sample of each processed layer and handed to every
     * perChannel() call on that sample's channels of the layer. color holds the layer's first
     * three channels at the sample, unpremultiplied like the values perChannel() receives, a
     * channel the input lacks reading as zero.
     **/
    virtual double perSample(const double color[3]) const
    {
        Q_UNUSED(color);

        return 0.;
    }

    /**
     * @brief The per-sample value of a node that reads auxiliary channels, computed once per
     * sample and handed to every perChannel() call on it in place of perSample(). values holds
     * the count channels getAuxiliaryChannels() named, in its order and as stored, premultiplied;
     * alpha is the sample's alpha, 1 when the Source has none. Not called when mapsSampleColor()
     * is true.
     **/
    virtual double perSampleAuxiliary(const double* values,
                                      int count,
                                      double alpha) const
    {
        Q_UNUSED(values);
        Q_UNUSED(count);
        Q_UNUSED(alpha);

        return 0.;
    }

    /**
     * @brief The operation on one channel's value at one sample. colorIndex is the channel's
     * index within its layer, 0 to 2. Not called when mapsSampleColor() is true.
     **/
    virtual double perChannel(double value,
                              int colorIndex,
                              double perSampleData) const
        = 0;

    /**
     * @brief Whether the operation maps a sample's whole colour at once through
     * mapSampleColor(), each channel's result depending on every channel of its layer, instead
     * of going through perSample() and perChannel().
     **/
    virtual bool mapsSampleColor() const
    {
        return false;
    }

    /**
     * @brief The operation on the colour of one sample of a processed layer: color as
     * perSample() receives it, out the result for each of the layer's first three channels.
     * Only the selected channels of out are written.
     **/
    virtual void mapSampleColor(const double color[3],
                                double out[3]) const
    {
        for (int i = 0; i < 3; ++i) {
            out[i] = color[i];
        }
    }

    /**
     * @brief Whether the operation leaves every sample unchanged, so that the render can pass
     * the Source through untouched.
     **/
    virtual bool passesThrough() const
    {
        return false;
    }
};

typedef std::unique_ptr<const DeepColorOp> DeepColorOpPtr;

/**
 * @brief The base of the deep colour nodes: it rewrites the values of the selected channels of
 * every sample of its deep Source, keeping the samples' structure, depths and alpha, through
 * the DeepColorOp a subclass builds for each render.
 *
 * For each sample and each selected channel other than A, Z and ZBack, in this order: the value
 * is divided by the sample's alpha when Unpremult is on, the operation is applied, the result is
 * blended with the unpremultiplied value by mix times the side mask times the deep mask, and
 * the blend is multiplied by alpha again. A sample whose alpha is zero is left unchanged when
 * Unpremult is on, there being nothing to divide by.
 *
 * The deep mask is a channel of the Source's own samples, divided by the sample's alpha when
 * Unpremult Deep Mask is on (zero where alpha is zero), and inverted when Invert Deep Mask is
 * on. A channel the Source lacks masks everything out. The side mask is a flat image on the Mask
 * input, read at each sample's pixel and clamped to 0..1; it is ignored unless that input is
 * connected, enabled and has a channel selected.
 **/
class DeepColorOpBase
    : public NativeEffectBase {
public:
    explicit DeepColorOpBase(NodePtr node);

    virtual ~DeepColorOpBase();

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    /**
     * @brief Creates knobs on page above the channels knob.
     **/
    virtual void initializeLeadingKnobs(const KnobPagePtr& page);

    /**
     * @brief The script name, label and tooltip of the knob selecting the processed channels.
     **/
    virtual std::string channelsKnobName() const;
    virtual QString channelsKnobLabel() const;
    virtual QString channelsKnobHint() const;

    /**
     * @brief The layer the channels knob selects by default.
     **/
    virtual std::string channelsKnobDefaultLayer() const;

    /**
     * @brief Whether the channels knob may name project layers the Source lacks. When true, the
     * knob lists the project's layers and offers to create one, and each selected channel of a
     * non-colour layer the Source lacks is added to the output, its input value read as zero.
     **/
    virtual bool channelsKnobCreatesLayers() const;

    /**
     * @brief The Source channels the operation reads at every sample besides the processed ones,
     * at most three, handed to DeepColorOp::perSampleAuxiliary(), which then replaces
     * DeepColorOp::perSample(): naming any turns off the sample-colour reads perSample() needs.
     * Names past the third are ignored. False with *error set when they cannot be
     * named, in which case the render passes the Source through and shows the error. A named
     * channel the Source lacks does the same.
     **/
    virtual bool getAuxiliaryChannels(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& present,
                                      std::vector<std::string>* names,
                                      QString* error) const;

    /**
     * @brief Creates the operation's own knobs on page, between Unpremult and the mask knobs.
     **/
    virtual void initializeColorOpKnobs(const KnobPagePtr& page) = 0;

    /**
     * @brief The operation at time and view, its knobs read once.
     **/
    virtual DeepColorOpPtr makeColorOp(double time, ViewIdx view) const = 0;

    /**
     * @brief A three-channel colour knob on page, unbounded, every channel defaulting to
     * defaultValue and displayed over displayMin..displayMax.
     **/
    KnobColorPtr createDeepColorKnob(const KnobPagePtr& page,
                                     const std::string& name,
                                     const QString& label,
                                     const QString& hint,
                                     double defaultValue,
                                     double displayMin,
                                     double displayMax,
                                     ColorKnobRoleEnum role);

    /**
     * @brief The three channels of knob at time, or fallback for each when knob is gone.
     **/
    static void readDeepColorKnob(const KnobColorWPtr& knob,
                                  double time,
                                  double fallback,
                                  double values[3]);

    /**
     * @brief knob's value at time, or fallback when knob is gone.
     **/
    static bool readBoolKnob(const KnobBoolWPtr& knob,
                             double time,
                             bool fallback);

private:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getDeepLayers(double time, ViewIdx view, std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

    /**
     * @brief The channels knob's rows resolved over present, and in *created the names of the
     * selected channels it adds to the output because present lacks them.
     **/
    std::vector<ResolvedLayer> resolveChannels(double time,
                                               ViewIdx view,
                                               const std::list<ImageLayerDesc>& present,
                                               std::vector<std::string>* created) const;

    double mixAt(double time) const WARN_UNUSED_RETURN;

    ImagePtr renderSideMask(const ImageLayerDesc& layer,
                            const DeepRenderActionArgs& args,
                            bool* failed) WARN_UNUSED_RETURN;

    KnobChannelSetWPtr _channels;
    KnobBoolWPtr _unpremult;
    KnobChannelSelectWPtr _deepMask;
    KnobBoolWPtr _invertDeepMask;
    KnobBoolWPtr _unpremultDeepMask;
    KnobBoolWPtr _maskInvert;
    KnobDoubleWPtr _mix;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepColorOpBase_h
