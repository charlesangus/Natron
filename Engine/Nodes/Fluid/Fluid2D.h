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

#ifndef Engine_Nodes_Fluid_Fluid2D_h
#define Engine_Nodes_Fluid_Fluid2D_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <list>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Fluid/Fluid2DSolver.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectI.h"

#define PLUGINID_NATRON_FLUID2D "Fluid2D"

#define kFluid2DParamResolutionScale "resolutionScale"
#define kFluid2DParamBoundary "boundary"
#define kFluid2DParamDensityChannel "densityChannel"
#define kFluid2DParamTemperatureChannel "temperatureChannel"
#define kFluid2DParamVelocityMode "velocityMode"
#define kFluid2DParamVelocityScale "velocityScale"
#define kFluid2DParamAdvection "advection"
#define kFluid2DParamTolerance "tolerance"
#define kFluid2DParamMaxVCycles "maxVCycles"
#define kFluid2DParamBuoyancy "buoyancy"
#define kFluid2DParamDensityWeight "densityWeight"
#define kFluid2DParamDissipation "dissipation"
#define kFluid2DParamCooling "cooling"
#define kFluid2DParamVorticity "vorticity"
#define kFluid2DParamTurbulence "turbulence"
#define kFluid2DParamTurbulenceScale "turbulenceScale"
#define kFluid2DParamTurbulenceSeed "turbulenceSeed"
#define kFluid2DParamStartFrame "startFrame"
#define kFluid2DParamSubsteps "substeps"
#define kFluid2DParamReset "reset"
#define kFluid2DParamInfo "info"

#define kFluid2DLayerDensity "density"
#define kFluid2DLayerTemperature "temperature"
#define kFluid2DLayerVelocity "vel"

NATRON_NAMESPACE_ENTER

/** @brief Which channel of a Source image feeds a field. Stable values: they are saved. */
enum Fluid2DChannelEnum {
    eFluid2DChannelRed = 0,
    eFluid2DChannelGreen = 1,
    eFluid2DChannelBlue = 2,
    eFluid2DChannelAlpha = 3,
    eFluid2DChannelLuminance = 4,
    eFluid2DChannelNone = 5,
};

/**
 * @brief Bytes the simulation holds for a width x height domain: the state grid plus the
 * pressure hierarchy and its solver vectors. An estimate within a few percent, not an
 * allocator's count.
 **/
std::size_t fluid2DEstimateMemoryBytes(int width,
                                       int height);

/**
 * @brief A 2D smoke solver: Source, Velocity and Collision images drive a simulated density,
 * temperature and velocity field, output as the density, temperature and vel layers.
 **/
class Fluid2D
    : public NativeEffectBase {
public:
    static constexpr int kInputSource = 0;
    static constexpr int kInputVelocity = 1;
    static constexpr int kInputCollision = 2;

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true },
        InputSpec { .label = "Velocity", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true },
        InputSpec { .label = "Collision", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_FLUID2D,
        .label = "Fluid2D",
        .description = "Simulates smoke on a 2D grid. Source adds density and temperature, Velocity pushes "
                       "the fluid, and Collision (an alpha mask) marks cells the fluid cannot enter. The "
                       "simulation runs frame by frame from Start Frame, at the size of the Format times "
                       "Resolution Scale, whatever the viewer's proxy scale or region of interest. It "
                       "outputs the density, temperature and vel layers; vel is in pixels per frame.",
        .grouping = PLUGIN_GROUP_IMAGE,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new Fluid2D(node);
    }

    explicit Fluid2D(NodePtr node);
    virtual ~Fluid2D();

    /** @brief The solver settings at time and view; the time-stepping fields stay at their defaults. */
    Fluid2DParams readParams(double time,
                             ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The simulation grid size, in cells: the format times Resolution Scale, rounded to
     * the nearest cell and at least one. False when the format knobs are missing.
     **/
    bool getDomainSize(double time,
                       ViewIdx view,
                       int* width,
                       int* height) const;

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    // The solver is the one that fills the cores, and the steps of a frame are ordered.
    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eRenderSafetyInstanceSafe;
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    virtual void addProducedPlanes(double time,
                                   ViewIdx view,
                                   std::list<ImageLayerDesc>* planes) OVERRIDE FINAL;

    virtual bool getInputLayersRead(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    std::list<ImageLayerDesc>* layers) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    bool getFormat(double time,
                   ViewIdx view,
                   int* width,
                   int* height,
                   double* par) const;

    void refreshInfo();

    KnobChoiceWPtr _format;
    KnobIntWPtr _formatSize;
    KnobDoubleWPtr _formatPar;
    KnobDoubleWPtr _resolutionScale;
    KnobChoiceWPtr _boundary;
    KnobChoiceWPtr _densityChannel;
    KnobChoiceWPtr _temperatureChannel;
    KnobChoiceWPtr _velocityMode;
    KnobDoubleWPtr _velocityScale;
    KnobChoiceWPtr _advection;
    KnobDoubleWPtr _tolerance;
    KnobIntWPtr _maxVCycles;
    KnobDoubleWPtr _buoyancy;
    KnobDoubleWPtr _densityWeight;
    KnobDoubleWPtr _dissipation;
    KnobDoubleWPtr _cooling;
    KnobDoubleWPtr _vorticity;
    KnobDoubleWPtr _turbulence;
    KnobDoubleWPtr _turbulenceScale;
    KnobIntWPtr _turbulenceSeed;
    KnobIntWPtr _startFrame;
    KnobIntWPtr _substeps;
    KnobButtonWPtr _reset;
    KnobStringWPtr _info;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Fluid_Fluid2D_h
