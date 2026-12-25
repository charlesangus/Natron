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

#include <atomic>
#include <cstddef>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <QtCore/QMutex>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Fluid/Fluid2DLayers.h"
#include "Engine/Nodes/Fluid/Fluid2DSolver.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectI.h"

#define PLUGINID_NATRON_FLUID2D "Fluid2D"

#define kFluid2DParamResolutionScale "resolutionScale"
#define kFluid2DParamBoundary "boundary"
#define kFluid2DParamDensityChannel "densityChannel"
#define kFluid2DParamDensitySourceMode "densitySourceMode"
#define kFluid2DParamDensitySourceScale "densitySourceScale"
#define kFluid2DParamTemperatureChannel "temperatureChannel"
#define kFluid2DParamTemperatureSourceMode "temperatureSourceMode"
#define kFluid2DParamTemperatureSourceScale "temperatureSourceScale"
#define kFluid2DParamFuelChannel "fuelChannel"
#define kFluid2DParamFuelSourceMode "fuelSourceMode"
#define kFluid2DParamFuelSourceScale "fuelSourceScale"
#define kFluid2DParamSourceVelocityLayer "sourceVelocityLayer"
#define kFluid2DParamSourceVelocityScale "sourceVelocityScale"
#define kFluid2DParamForceLayer "forceLayer"
#define kFluid2DParamForceScale "forceScale"
#define kFluid2DParamIgnitionTemperature "ignitionTemperature"
#define kFluid2DParamBurnRate "burnRate"
#define kFluid2DParamFlameLifetime "flameLifetime"
#define kFluid2DParamHeatOutput "heatOutput"
#define kFluid2DParamSmokeOutput "smokeOutput"
#define kFluid2DParamExpansion "expansion"
#define kFluid2DParamVectorUnits "vectorUnits"
#define kFluid2DParamColliderVelocityLayer "colliderVelocityLayer"
#define kFluid2DParamWindDirection "windDirection"
#define kFluid2DParamWindSpeed "windSpeed"
#define kFluid2DParamWindStrength "windStrength"
#define kFluid2DParamTurbulenceMedium "turbulenceMedium"
#define kFluid2DParamTurbulenceMediumScale "turbulenceMediumScale"
#define kFluid2DParamTurbulenceSmall "turbulenceSmall"
#define kFluid2DParamTurbulenceSmallScale "turbulenceSmallScale"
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
#define kFluid2DParamCacheFile "cacheFile"
#define kFluid2DParamBakeEnd "bakeEnd"
#define kFluid2DParamBake "bake"
#define kFluid2DParamLoadFromCache "loadFromCache"
#define kFluid2DParamClearCache "clearCache"

NATRON_NAMESPACE_ENTER

class LoopFrameCache;
struct LoopFrameSeries;

/** @brief Which channel of a Source image feeds a field. Stable values: they are saved. */
enum Fluid2DChannelEnum {
    eFluid2DChannelRed = 0,
    eFluid2DChannelGreen = 1,
    eFluid2DChannelBlue = 2,
    eFluid2DChannelAlpha = 3,
    eFluid2DChannelLuminance = 4,
    eFluid2DChannelNone = 5,
};

/** @brief The unit of the vector images: the Velocity input and the vector layers. Stable values: they are saved. */
enum Fluid2DVectorUnitsEnum {
    eFluid2DVectorUnitsPixelsPerFrame = 0,
    eFluid2DVectorUnitsPixelsPerSecond = 1,
};

/**
 * @brief Bytes the simulation holds for a width x height domain: the state grid, the step's
 * working copy and divergence, and the pressure hierarchy with its solver vectors. It leaves
 * out the resampled input planes and the GPU solver's own copies, so a sim fed by many input
 * layers, or run on the GPU, holds more; not an allocator's count.
 **/
std::size_t fluid2DEstimateMemoryBytes(int width,
                                       int height);

/**
 * @brief A 2D smoke and fire solver: Source, Velocity and Collision images drive simulated
 * density, temperature, fuel, flame and velocity fields, output as the density, temperature,
 * fuel, flame and vel layers.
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
        .description = "Simulates smoke and fire on a 2D grid. Source adds density, temperature and fuel, "
                       "and its vector layers can impose a velocity or a force; fuel burns into flame, heat "
                       "and smoke where it is hot enough. Velocity pushes the fluid, and Collision (an alpha "
                       "mask, optionally with a velocity layer) marks cells the fluid cannot enter. The "
                       "simulation runs frame by frame from Start Frame, at the size of the Format times "
                       "Resolution Scale, whatever the viewer's proxy scale or region of interest. It "
                       "outputs the density, temperature, fuel, flame and vel layers; vel is in pixels per "
                       "frame. Connect Fluid2DShade after it to turn the layers into a picture.",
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

    /**
     * @brief The generation of the simulation: this node's render-affecting knobs, its inputs'
     * hashes, the project frame rate when Vector Units is Pixels Per Second, and the count of
     * Reset presses. Any edit that changes what is simulated moves it.
     **/
    U64 simulationHash() const WARN_UNUSED_RETURN;

    /** @brief The simulated frames, as packed grids, keyed by frameSeries(). */
    LoopFrameCache* frameCache() const WARN_UNUSED_RETURN;

    /**
     * @brief The frame-cache series a render of view on the calling thread steps and reads:
     * simulationHash() and the key of the render context this node and its inputs read.
     **/
    LoopFrameSeries frameSeries(ViewIdx view) const WARN_UNUSED_RETURN;

    /** @brief How many frames this node has stepped since it was created. */
    int stepCount() const WARN_UNUSED_RETURN
    {
        return _stepCount.load();
    }

    /** @brief How many of stepCount()'s frames were stepped on the GPU. */
    int gpuStepCount() const WARN_UNUSED_RETURN
    {
        return _gpuStepCount.load();
    }

    /** @brief The file Cache File names for frame; empty when Cache File is. */
    std::string bakedFramePath(int frame) const WARN_UNUSED_RETURN;

    /**
     * @brief Steps Start Frame to Bake End in order on the calling thread and writes each frame to
     * Cache File, stamped with simulationHash(). False with error on failure, cancellation or a
     * bake running already; the frames written so far stay.
     **/
    bool bakeFrames(std::string* error) WARN_UNUSED_RETURN;

    /** @brief What Bake does: bakeFrames() on a thread of its own. False when a bake is running. */
    bool startBake();

    bool isBaking() const WARN_UNUSED_RETURN
    {
        return _baking.load();
    }

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

    /** @brief Puts every simulation on the GPU, whatever its size, while true. */
    static void forceGpuPlacementForTests(bool force);

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    // Each input is read over the format's canonical extent through its own pixel aspect ratio.
    virtual bool supportsMultipleClipPARs() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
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

    // The simulation pulls its inputs itself, at every frame it steps through.
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

private:
    struct Series;
    struct InputPlanes;
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;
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

    void onReset();

    void noteEdit();

    /**
     * @brief Start Frame, read at a fixed time so that an expression cannot move it between the
     * frames of one series.
     **/
    int simulationStart() const WARN_UNUSED_RETURN;

    /**
     * @brief The simulated state at frame: read from the frame cache, or stepped there from the
     * latest stored frame before it (from the empty state at Start Frame when none is). Empty
     * before Start Frame.
     **/
    RenderRoIRetCode simulatedFrame(int frame,
                                    ViewIdx view,
                                    bool byPassCache,
                                    Fluid2DGrid* grid);

    /** @brief Renders the inputs at frame and resamples them into a width x height grid. */
    RenderRoIRetCode pullInputs(int frame,
                                ViewIdx view,
                                bool byPassCache,
                                int width,
                                int height,
                                InputPlanes* planes);

    void refreshSolverWarning(U64 hash,
                              const std::string& message);

    void refreshBakeMessage(const std::string& message);

    /** @brief Appends the project frame rate when the vector images are in pixels per second. */
    void appendVectorRate(ContentHasher& h) const;

    /** @brief Posts, or with an empty message takes back, the message about the inputs' layers. */
    void refreshInputMessage(MessageTypeEnum type,
                             const std::string& message);

    /**
     * @brief The vector layer named name of input inputNb, of two channels or more. False, with
     * error naming it, when the input has no such layer.
     **/
    bool resolveVectorLayer(double time,
                            ViewIdx view,
                            int inputNb,
                            const std::string& name,
                            ImageLayerDesc* layer,
                            std::string* error);

    /** @brief The layer a layer knob names; empty for none. */
    static std::string chosenLayer(const KnobLayerSelectWPtr& knob);

    struct BakeSettings {
        std::string cacheFile;
        int start = 1;
        int end = 1;
    };

    BakeSettings bakeSettings() const WARN_UNUSED_RETURN;

    std::string bakedFramePath(const std::string& cacheFile,
                               int frame) const WARN_UNUSED_RETURN;

    /** @brief Whether renders read the baked frames: Load From Cache on with a file named, and no bake running. */
    bool loadsBaked() const WARN_UNUSED_RETURN;

    /**
     * @brief The frame baked under the current simulationHash(), unpacked into grid. False, with a
     * warning posted when the file is there but unusable or baked under other settings, when it
     * is not used.
     **/
    bool loadBakedFrame(int frame,
                        int width,
                        int height,
                        ImagePtr* image,
                        Fluid2DGrid* grid);

    bool bakeSequence(const BakeSettings& settings,
                      std::string* error);

    void cancelBake();
    void waitForBake();
    void onBakeFinished();

    StatusEnum writeOutput(const RenderActionArgs& args,
                           const Fluid2DGrid& grid);

    KnobChoiceWPtr _format;
    KnobIntWPtr _formatSize;
    KnobDoubleWPtr _formatPar;
    KnobDoubleWPtr _resolutionScale;
    KnobChoiceWPtr _boundary;
    KnobChoiceWPtr _densityChannel;
    KnobChoiceWPtr _densitySourceMode;
    KnobDoubleWPtr _densitySourceScale;
    KnobChoiceWPtr _temperatureChannel;
    KnobChoiceWPtr _temperatureSourceMode;
    KnobDoubleWPtr _temperatureSourceScale;
    KnobChoiceWPtr _fuelChannel;
    KnobChoiceWPtr _fuelSourceMode;
    KnobDoubleWPtr _fuelSourceScale;
    KnobLayerSelectWPtr _sourceVelocityLayer;
    KnobDoubleWPtr _sourceVelocityScale;
    KnobLayerSelectWPtr _forceLayer;
    KnobDoubleWPtr _forceScale;
    KnobDoubleWPtr _ignitionTemperature;
    KnobDoubleWPtr _burnRate;
    KnobDoubleWPtr _flameLifetime;
    KnobDoubleWPtr _heatOutput;
    KnobDoubleWPtr _smokeOutput;
    KnobDoubleWPtr _expansion;
    KnobChoiceWPtr _vectorUnits;
    KnobLayerSelectWPtr _colliderVelocityLayer;
    KnobDoubleWPtr _windDirection;
    KnobDoubleWPtr _windSpeed;
    KnobDoubleWPtr _windStrength;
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
    KnobDoubleWPtr _turbulenceMedium;
    KnobDoubleWPtr _turbulenceMediumScale;
    KnobDoubleWPtr _turbulenceSmall;
    KnobDoubleWPtr _turbulenceSmallScale;
    KnobIntWPtr _turbulenceSeed;
    KnobIntWPtr _startFrame;
    KnobIntWPtr _substeps;
    KnobButtonWPtr _reset;
    KnobStringWPtr _info;
    KnobOutputFileWPtr _cacheFile;
    KnobIntWPtr _bakeEnd;
    KnobButtonWPtr _bake;
    KnobBoolWPtr _loadFromCache;
    KnobButtonWPtr _clearCache;

    const std::unique_ptr<LoopFrameCache> _frameCache;
    QMutex _seriesMutex;
    std::vector<std::shared_ptr<Series>> _series;
    std::atomic<int> _stepCount;
    std::atomic<int> _gpuStepCount;
    std::atomic<U64> _resetGeneration;
    // Counts the edits that could change what is simulated. simulationHash() returns to its old
    // value when an edit is undone; this count never does. A frame is stored under _editMutex only
    // if the count is the one its steps began with.
    QMutex _editMutex;
    U64 _editGeneration;
    std::atomic<bool> _progressShown;
    QMutex _messageMutex;
    std::string _posted;
    U64 _warnedHash;
    std::string _bakePosted;
    std::string _inputPosted;

    std::atomic<bool> _baking;
    std::atomic<bool> _bakeCancelled;
    std::atomic<U64> _bakeGeneration;
    // The bake's render, aborted by cancelBake(); under _bakeMutex.
    QMutex _bakeMutex;
    AbortableRenderInfoPtr _bakeRender;
    // Joined or detached under _bakeThreadMutex, which nothing on the bake thread takes.
    std::mutex _bakeThreadMutex;
    std::thread _bakeThread;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Fluid_Fluid2D_h
