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

#ifndef Engine_Nodes_Keyer_ScreenPlate_h
#define Engine_Nodes_Keyer_ScreenPlate_h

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

#define PLUGINID_NATRON_SCREENPLATE "ScreenPlate"
#define PLUGIN_MAJOR_NATRON_SCREENPLATE 1

#define kScreenPlateParamScreenType "screenType"
#define kScreenPlateParamSize "size"
#define kScreenPlateParamDarks "darks"
#define kScreenPlateParamLights "lights"
#define kScreenPlateParamErode "erode"
#define kScreenPlateParamPatchBlack "patchBlack"
#define kScreenPlateParamFilter "filter"
#define kScreenPlateParamLevel "level"

#define kScreenPlateInputSource 0
#define kScreenPlateInputInsideMask 1
#define kScreenPlateInputMask 2

// The AbortPollHook loop name of the render's row bands and column blocks, in every pass.
#define kScreenPlateAbortPollLoop "ScreenPlateBands"

NATRON_NAMESPACE_ENTER

/**
 * @brief The knob values one render reads. Sizes are in pixels at full resolution.
 **/
struct ScreenPlateSettings {
    // 0 for a blue screen, 1 for a green one.
    int screenType = 0;
    double size = 10.;
    double darks[3] = { 0., 0., 0. };
    double lights[3] = { 1., 1., 1. };
    double erode = 0.;
    double patchBlack = 0.;
    bool filter = true;
    double level = 1.;
};

/**
 * @brief A clean plate of a blue or green screen: the foreground is keyed out with the
 * colour-difference matte of the graded source against itself (ColorDifferenceMath.h), and the
 * holes it leaves are filled by expanding the surrounding screen colour into them. Several
 * passes over a buffer covering the render window grown by reach(): an erode of the screen
 * matte, a normalised blur of the screen colour by Size, then the patch passes that fill what the
 * first blur left black.
 *
 * The output is RGBA: the plate colour, unpremultiplied, and the eroded screen matte as alpha,
 * both scaled by Level. Nothing is clamped except the Inside Mask, read in [0, 1]. The host's
 * mask and mix stage limits the result.
 **/
class ScreenPlate
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new ScreenPlate(node);
    }

    explicit ScreenPlate(NodePtr node);

    virtual ~ScreenPlate();

    /**
     * @brief How far, in pixels at scale, an output pixel reads the source and the inside mask:
     * the sum of every pass's halo. 0 when Size is 0 and Erode is 0.
     **/
    static int reach(const ScreenPlateSettings& settings, double scale) WARN_UNUSED_RETURN;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual GpuWeight gpuWeight(double time,
                                ViewIdx view,
                                unsigned int mipmapLevel) const OVERRIDE FINAL WARN_UNUSED_RETURN;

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

    // The window grown by the reach for the Source and the Inside Mask, as getRegionsOfInterest().
    virtual RectI getOpGpuInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void readSettings(double time, ViewIdx view, ScreenPlateSettings* settings) const;

    // The layer renderOp() fetches inputNb in, false when it fetches nothing.
    bool resolveInputLayer(int inputNb, double time, ViewIdx view, ImageLayerDesc* layer) const WARN_UNUSED_RETURN;

    KnobChoiceWPtr _screenType;
    KnobDoubleWPtr _size;
    KnobColorWPtr _darks;
    KnobColorWPtr _lights;
    KnobDoubleWPtr _erode;
    KnobDoubleWPtr _patchBlack;
    KnobBoolWPtr _filter;
    KnobDoubleWPtr _level;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Keyer_ScreenPlate_h
