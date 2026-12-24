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

#ifndef Engine_Nodes_Keyer_ScreenKeyer_h
#define Engine_Nodes_Keyer_ScreenKeyer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"

#define PLUGINID_NATRON_SCREENKEYER "ScreenKeyer"
#define PLUGIN_MAJOR_NATRON_SCREENKEYER 1

#define kScreenKeyerParamView "view"
#define kScreenKeyerParamUnpremultiplyResult "unpremultiplyResult"
#define kScreenKeyerParamScreenColor "screenColor"
#define kScreenKeyerParamScreenGain "screenGain"
#define kScreenKeyerParamScreenBalance "screenBalance"
#define kScreenKeyerParamAlphaBias "alphaBias"
#define kScreenKeyerParamDespillBias "despillBias"
#define kScreenKeyerParamUseAlphaBiasForDespill "useAlphaBiasForDespill"
#define kScreenKeyerParamScreenPreblur "screenPreblur"
#define kScreenKeyerParamScreenMatteGroup "screenMatte"
#define kScreenKeyerParamClipBlack "clipBlack"
#define kScreenKeyerParamClipWhite "clipWhite"
#define kScreenKeyerParamClipRollback "clipRollback"
#define kScreenKeyerParamScreenDilate "screenDilate"
#define kScreenKeyerParamScreenSoftness "screenSoftness"
#define kScreenKeyerParamScreenDespotBlack "screenDespotBlack"
#define kScreenKeyerParamScreenDespotWhite "screenDespotWhite"
#define kScreenKeyerParamScreenReplace "screenReplace"
#define kScreenKeyerParamScreenReplaceColor "screenReplaceColor"
#define kScreenKeyerParamTuningGroup "tuning"
#define kScreenKeyerParamMidtonesAt "midtonesAt"
#define kScreenKeyerParamShadowGain "shadowGain"
#define kScreenKeyerParamMidtonesGain "midtonesGain"
#define kScreenKeyerParamHighlightsGain "highlightsGain"
#define kScreenKeyerParamInsideMaskGroup "insideMask"
#define kScreenKeyerParamInsideComponent "insideComponent"
#define kScreenKeyerParamSourceAlpha "sourceAlpha"
#define kScreenKeyerParamInsideReplace "insideReplace"
#define kScreenKeyerParamInsideReplaceColor "insideReplaceColor"
#define kScreenKeyerParamOutsideComponent "outsideComponent"

#define kScreenKeyerInputSource 0
#define kScreenKeyerInputScreen 1
#define kScreenKeyerInputInsideMask 2
#define kScreenKeyerInputOutsideMask 3
#define kScreenKeyerInputMask 4

// The AbortPollHook loop name of the render's row bands and column blocks, in every spatial step.
#define kScreenKeyerAbortPollLoop "ScreenKeyerBands"

NATRON_NAMESPACE_ENTER

struct ScreenKeyerSettings;

/**
 * @brief Screen-colour keyer in the scene-linear working space (ScreenKeyerMath.h): the amount of
 * screen colour in each pixel, from the balanced saturation on the screen's primary channel, gives
 * the screen matte and the despill. The clip points bound the matte, the screen replace fills in
 * colour where they raised it, and the inside and outside masks and the Source's alpha shape it
 * (KeyerFinish.h). The screen colour is the Screen input per pixel when it is connected, else
 * Screen Color.
 *
 * The output is always RGBA. Final Result has the combined matte as alpha, and its colour is
 * unpremultiplied by the matte while Unpremultiply Result is on and premultiplied otherwise. The
 * other views output the Source, the Source with the screen matte as alpha, or one matte in all
 * four channels. Nothing is clamped except the matte by the clip points and the mask inputs and
 * the Source's alpha, which are read in [0, 1]. The host's mask and mix stage limits every view.
 **/
class ScreenKeyer
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ScreenKeyer(node);
    }

    explicit ScreenKeyer(NodePtr node);

    virtual ~ScreenKeyer();

    /**
     * @brief How far, in pixels at scale, an output pixel reads the Source and the Screen input:
     * the sum of the spatial steps' reaches. 0 when every spatial step is an identity at scale,
     * or when the view does not read the screen matte, in which case the node works on each pixel
     * on its own.
     **/
    static int reach(const ScreenKeyerSettings& settings, double scale) WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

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

    // The window grown by the reach for the Source and the Screen, as getRegionsOfInterest().
    virtual RectI getOpGpuInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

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

    void readSettings(double time, ViewIdx view, ScreenKeyerSettings* settings) const;

    // The layer renderOp() fetches inputNb in, false when it fetches nothing.
    bool resolveInputLayer(int inputNb, double time, ViewIdx view, ImageLayerDesc* layer) const WARN_UNUSED_RETURN;

    bool sourceHasAlpha(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Pulls the screen matte over buffer, the render window grown by reachPixels, and runs the
     * clip and the spatial steps on it in place, row-major. False when the render must stop, with
     * status eStatusFailed for an input that is not float and eStatusOK once aborted.
     **/
    bool computeSpatialMatte(const RenderActionArgs& args,
                             const ScreenKeyerSettings& settings,
                             int reachPixels,
                             RectI* buffer,
                             std::vector<float>* matte,
                             StatusEnum* status) WARN_UNUSED_RETURN;

    void updateEnabledKnobs();

    KnobChoiceWPtr _view;
    KnobBoolWPtr _unpremultiplyResult;
    KnobColorWPtr _screenColor;
    KnobDoubleWPtr _screenGain;
    KnobDoubleWPtr _screenBalance;
    KnobColorWPtr _alphaBias;
    KnobColorWPtr _despillBias;
    KnobBoolWPtr _useAlphaBiasForDespill;
    KnobDoubleWPtr _screenPreblur;
    KnobDoubleWPtr _clipBlack;
    KnobDoubleWPtr _clipWhite;
    KnobDoubleWPtr _clipRollback;
    KnobDoubleWPtr _screenDilate;
    KnobDoubleWPtr _screenSoftness;
    KnobDoubleWPtr _screenDespotBlack;
    KnobDoubleWPtr _screenDespotWhite;
    KnobChoiceWPtr _screenReplace;
    KnobColorWPtr _screenReplaceColor;
    KnobDoubleWPtr _midtonesAt;
    KnobDoubleWPtr _shadowGain;
    KnobDoubleWPtr _midtonesGain;
    KnobDoubleWPtr _highlightsGain;
    KnobChoiceWPtr _insideComponent;
    KnobChoiceWPtr _sourceAlpha;
    KnobChoiceWPtr _insideReplace;
    KnobColorWPtr _insideReplaceColor;
    KnobChoiceWPtr _outsideComponent;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Keyer_ScreenKeyer_h
