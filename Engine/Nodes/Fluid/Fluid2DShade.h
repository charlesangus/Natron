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

#ifndef Engine_Nodes_Fluid_Fluid2DShade_h
#define Engine_Nodes_Fluid_Fluid2DShade_h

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

#define PLUGINID_NATRON_FLUID2DSHADE "Fluid2DShade"
#define PLUGIN_MAJOR_NATRON_FLUID2DSHADE 1

#define kFluid2DShadeParamAbsorption "absorption"
#define kFluid2DShadeParamScatterColor "scatterColor"
#define kFluid2DShadeParamEmissionMode "emissionMode"
#define kFluid2DShadeParamColorSource "colorSource"
#define kFluid2DShadeParamColorSourceLow "colorSourceLow"
#define kFluid2DShadeParamColorSourceHigh "colorSourceHigh"
#define kFluid2DShadeParamMinTemperature "minTemperature"
#define kFluid2DShadeParamMaxTemperature "maxTemperature"
#define kFluid2DShadeParamPhysical "physical"
#define kFluid2DShadeParamRamp "ramp"
#define kFluid2DShadeParamIntensity "intensity"

#define kFluid2DShadeEmissionBlackbody "blackbody"
#define kFluid2DShadeEmissionRamp "ramp"
#define kFluid2DShadeColorSourceFlame "flame"
#define kFluid2DShadeColorSourceTemperature "temperature"

#define kFluid2DShadeInputSource 0

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kFluid2DShadeInputs[] = {
    InputSpec { .label = "Source" },
};

inline constexpr NodeSpec kFluid2DShadeNodeSpec = {
    .id = PLUGINID_NATRON_FLUID2DSHADE,
    .label = "Fluid2DShade",
    .description = "Turns the layers of a Fluid2D into a picture of smoke and fire.\n"
                   "Smoke is the density layer: its alpha is 1 - exp(-density x Absorption), and its colour is Scatter "
                   "Color times that alpha. Fire is the flame layer, glowing with the colour of a black body or of a "
                   "ramp, times Intensity and the flame, added over the smoke. The output is premultiplied scene-linear "
                   "RGBA whose alpha is the smoke's; there is no lighting or self-shadowing.\n"
                   "Connect Source straight to a Fluid2D, or to anything carrying its density, flame and temperature "
                   "layers. A layer that is missing reads as 0.",
    .grouping = PLUGIN_GROUP_IMAGE,
    .majorVersion = PLUGIN_MAJOR_NATRON_FLUID2DSHADE,
    .minorVersion = 0,
    .inputs = kFluid2DShadeInputs,
};

inline constexpr ImagePipelineSpec kFluid2DShadePipeline = {
    .stages = {},
    .layers = LayerPolicy::none(),
    .op = OpKind::Custom,
};

class Fluid2DShade
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new Fluid2DShade(node);
    }

    explicit Fluid2DShade(NodePtr node);

    virtual ~Fluid2DShade();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The density, flame and, when Color Source reads it, temperature layers, read from the
     * Source beside the plane.
     **/
    virtual void addInputLayersNeeded(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& producedPlanes,
                                      EffectInstance::ComponentsNeededMap* comps) OVERRIDE FINAL;

    virtual bool getGpuExtraInputLayers(int inputNb,
                                        const ImageLayerDesc& plane,
                                        double time,
                                        ViewIdx view,
                                        std::vector<ImageLayerDesc>* layers) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief RGBA float colour, whatever the Source's colour plane is.
     **/
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL;

    /**
     * @brief The entries of the emission table, spread evenly over the colour source's 0 to 1.
     **/
    static const int kEmissionTableSize = 256;

    /**
     * @brief Everything a pixel's shading reads, at one time and view. emission holds
     * kEmissionTableSize RGB triples in the working space.
     **/
    struct Shading {
        float absorption = 1.f;
        float scatter[3] = { 0.8f, 0.8f, 0.8f };
        float intensity = 1.f;
        bool fromTemperature = false;
        float low = 0.f;
        float high = 1.f;
        std::vector<float> emission;
    };

    /**
     * @brief The shading at time and view, its emission table built from the knobs: the black
     * body converted to the project's working space, or the ramp's curves.
     **/
    Shading shading(double time, ViewIdx view) const;

    /**
     * @brief The premultiplied RGBA of one pixel from its density, flame and temperature, each
     * read as 0 where negative or not finite.
     **/
    static void shadePixel(const Shading& shading, float density, float flame, float temperature, float rgba[4]);

    /**
     * @brief The colour of a black body at tempK through xyzToRgb (row-major, rgb = m x XYZ),
     * scaled so its luminance Y is 1 and with negative components, which lie outside the RGB
     * gamut, raised to 0. Returns the unscaled Y, 0 when tempK is not positive.
     **/
    static double blackBodyRgb(double tempK, const double xyzToRgb[9], float rgb[3]);

private:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getOpGpuInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The layers of the Source to read, in the order density, flame, temperature, each
     * as the Source names it; false for one the Source does not carry or that is not read.
     **/
    void resolveLayers(double time, ViewIdx view, bool fromTemperature, ImageLayerDesc layers[3], bool valid[3]) const;

    bool readsTemperature(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    void updateEnabled(double time, ViewIdx view);

    KnobDoubleWPtr _absorption;
    KnobColorWPtr _scatterColor;
    KnobChoiceWPtr _emissionMode;
    KnobChoiceWPtr _colorSource;
    KnobDoubleWPtr _colorSourceLow;
    KnobDoubleWPtr _colorSourceHigh;
    KnobDoubleWPtr _minTemperature;
    KnobDoubleWPtr _maxTemperature;
    KnobBoolWPtr _physical;
    KnobParametricWPtr _ramp;
    KnobDoubleWPtr _intensity;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Fluid_Fluid2DShade_h
