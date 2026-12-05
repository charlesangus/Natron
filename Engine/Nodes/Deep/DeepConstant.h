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

#ifndef Engine_Nodes_Deep_DeepConstant_h
#define Engine_Nodes_Deep_DeepConstant_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_DEEPCONSTANT "DeepConstant"

#define kDeepConstantParamChannels "channels"
#define kDeepConstantParamColorFront "colorFront"
#define kDeepConstantParamColorBack "colorBack"
#define kDeepConstantParamSplitAlphaMode "splitAlphaMode"
#define kDeepConstantParamFront "front"
#define kDeepConstantParamBack "back"
#define kDeepConstantParamSamples "samples"

NATRON_NAMESPACE_ENTER

/**
 * @brief Generates deep pixels of Samples volumetric samples evenly spanning Front to Back over
 * the Format, coloured from Color Front on the first sample to Color Back on the last.
 *
 * Split Alpha Mode says how a colour is shared among the samples. Uniform gives each sample the
 * colour as is. Additive divides it by the sample count, so the samples' values sum to it.
 * Multiplicative gives each sample the alpha that, composited Samples times over itself, covers
 * as much as the colour's alpha, the other channels scaled with it, so the flattened pixel is
 * the colour.
 **/
class DeepConstant
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPCONSTANT,
        .label = "DeepConstant",
        .description = "Generates deep pixels over a format: a number of samples evenly spanning a depth "
                       "range, coloured from a front colour to a back colour. The split alpha mode sets how "
                       "a colour is shared among the samples of a pixel.",
        .grouping = PLUGIN_GROUP_DEEP_UTILITY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-constant.svg",
        .isWriter = false,
        .outputKind = eDataKindDeep,
    };

    enum SplitAlphaModeEnum {
        eSplitAlphaModeUniform = 0,
        eSplitAlphaModeAdditive,
        eSplitAlphaModeMultiplicative
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepConstant(node);
    }

    explicit DeepConstant(NodePtr node);

    virtual ~DeepConstant();

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    /**
     * @brief The Format's window.
     **/
    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getDeepLayers(double time,
                               ViewIdx view,
                               std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

    /**
     * @brief The value one sample carries of a colour channel worth value in a pixel of samples
     * samples whose colour has alpha alpha, under mode.
     **/
    static float splitValue(float value,
                            float alpha,
                            int samples,
                            SplitAlphaModeEnum mode) WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onChannelsSelectorRefreshed() OVERRIDE FINAL;

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The deep channels Channels selects among the project's layers, A always among
     * them, each with the colour component (0 to 3) it is filled from, -1 for none.
     **/
    std::vector<std::pair<std::string, int>> outputChannels(double time,
                                                            ViewIdx view) const WARN_UNUSED_RETURN;

    bool getFormat(double time,
                   ViewIdx view,
                   int* width,
                   int* height,
                   double* par) const WARN_UNUSED_RETURN;

    KnobChannelSetWPtr _channels;
    KnobColorWPtr _colorFront;
    KnobColorWPtr _colorBack;
    KnobIntWPtr _formatSize;
    KnobDoubleWPtr _formatPar;
    KnobChoiceWPtr _splitAlphaMode;
    KnobDoubleWPtr _front;
    KnobDoubleWPtr _back;
    KnobIntWPtr _samples;
    mutable std::mutex _registrySignatureMutex;
    std::string _registrySignature;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepConstant_h
