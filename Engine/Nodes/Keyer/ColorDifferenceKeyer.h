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

#ifndef Engine_Nodes_Keyer_ColorDifferenceKeyer_h
#define Engine_Nodes_Keyer_ColorDifferenceKeyer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"

#define PLUGINID_NATRON_COLORDIFFERENCEKEYER "ColorDifferenceKeyer"
#define PLUGIN_MAJOR_NATRON_COLORDIFFERENCEKEYER 1

#define kColorDifferenceKeyerParamScreenType "screenType"
#define kColorDifferenceKeyerParamScreenColor "screenColor"
#define kColorDifferenceKeyerParamRedWeight "redWeight"
#define kColorDifferenceKeyerParamBlueGreenWeight "blueGreenWeight"
#define kColorDifferenceKeyerParamLuminanceMatch "luminanceMatch"
#define kColorDifferenceKeyerParamScreenRange "screenRange"
#define kColorDifferenceKeyerParamLuminanceLevel "luminanceLevel"
#define kColorDifferenceKeyerParamLuminanceLevelEnable "luminanceLevelEnable"
#define kColorDifferenceKeyerParamAutolevels "autolevels"
#define kColorDifferenceKeyerParamKeepYellow "keepYellow"
#define kColorDifferenceKeyerParamKeepCyan "keepCyan"
#define kColorDifferenceKeyerParamKeepMagenta "keepMagenta"
#define kColorDifferenceKeyerParamScreenSubtraction "screenSubtraction"
#define kColorDifferenceKeyerParamInsideComponent "insideComponent"
#define kColorDifferenceKeyerParamOutsideComponent "outsideComponent"
#define kColorDifferenceKeyerParamInsideReplace "insideReplace"
#define kColorDifferenceKeyerParamInsideReplaceColor "insideReplaceColor"

#define kColorDifferenceKeyerInputSource 0
#define kColorDifferenceKeyerInputScreen 1
#define kColorDifferenceKeyerInputInsideMask 2
#define kColorDifferenceKeyerInputOutsideMask 3
#define kColorDifferenceKeyerInputMask 4

NATRON_NAMESPACE_ENTER

struct ColorDifferenceKeyerSettings;

/**
 * @brief Colour-difference keyer in the scene-linear working space (ColorDifferenceMath.h): the
 * screen channel minus the weighted red and complementary channels, over the same for the screen
 * colour, gives the transparency. Autolevels, luminance match and luminance level refine the key,
 * the inside and outside masks shape it (KeyerFinish.h), and screen subtraction removes the screen
 * colour from the foreground. The screen colour is the Screen input per pixel when it is connected,
 * else the unit primary of the screen type, or the picked colour.
 *
 * The output is always RGBA with the matte as alpha and the colour premultiplied by it. Nothing is
 * clamped except the mask inputs, which are read in [0, 1]. The host's mask and mix stage limits
 * the result.
 **/
class ColorDifferenceKeyer
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ColorDifferenceKeyer(node);
    }

    explicit ColorDifferenceKeyer(NodePtr node);

    virtual ~ColorDifferenceKeyer();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // Never an identity: the output is always RGBA with the matte as alpha. Mix 0 is the stages'.
    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getOpGpuInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void readSettings(double time, ViewIdx view, ColorDifferenceKeyerSettings* settings) const;

    // The layer renderOp() fetches inputNb in, false when it fetches nothing.
    bool resolveInputLayer(int inputNb, double time, ViewIdx view, ImageLayerDesc* layer) const WARN_UNUSED_RETURN;

    void updateEnabledKnobs();

    KnobChoiceWPtr _screenType;
    KnobColorWPtr _screenColor;
    KnobDoubleWPtr _redWeight;
    KnobDoubleWPtr _blueGreenWeight;
    KnobBoolWPtr _luminanceMatch;
    KnobDoubleWPtr _screenRange;
    KnobDoubleWPtr _luminanceLevel;
    KnobBoolWPtr _luminanceLevelEnable;
    KnobBoolWPtr _autolevels;
    KnobBoolWPtr _keepYellow;
    KnobBoolWPtr _keepCyan;
    KnobBoolWPtr _keepMagenta;
    KnobBoolWPtr _screenSubtraction;
    KnobChoiceWPtr _insideComponent;
    KnobChoiceWPtr _outsideComponent;
    KnobChoiceWPtr _insideReplace;
    KnobColorWPtr _insideReplaceColor;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Keyer_ColorDifferenceKeyer_h
