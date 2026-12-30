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

#ifndef Engine_Nodes_Transform_LensDistortion_h
#define Engine_Nodes_Transform_LensDistortion_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/FilterKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneLensSource.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

#define PLUGINID_NATRON_LENSDISTORTION "LensDistortion"
#define PLUGIN_MAJOR_NATRON_LENSDISTORTION 1

#define kLensDistortionParamModel "model"
#define kLensDistortionParamDirection "direction"
#define kLensDistortionParamOutputMode "outputMode"
#define kLensDistortionParamOverscan "overscan"
#define kLensDistortionParamCropToFormat "cropToFormat"
#define kLensDistortionParamUseRoD "useSourceROD"
#define kLensDistortionParamModelSource "modelSource"
#define kLensDistortionParamCamera "camera"
#define kLensDistortionParamCameraPath "cameraPath"
#define kLensDistortionParamLens "lens"

#define kLensDistortionModelSourceKnobs "knobs"
#define kLensDistortionModelSourceScene "scene"

#define kLensDistortionDirectionDistort "distort"
#define kLensDistortionDirectionUndistort "undistort"

#define kLensDistortionOutputImage "image"
#define kLensDistortionOutputSTMap "stmap"

#define kLensDistortionInputSource 0
#define kLensDistortionInputMask 1
#define kLensDistortionInputScene 2

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kLensDistortionInputs[] = {
    InputSpec { .label = "Source" },
    InputSpec { .label = "Mask", .role = InputRole::Mask, .optional = true },
    InputSpec { .label = "Scene", .kind = eDataKindScene, .role = InputRole::Aux, .optional = true },
};

inline constexpr NodeSpec kLensDistortionNodeSpec = {
    .id = PLUGINID_NATRON_LENSDISTORTION,
    .label = "LensDistortion",
    .description = "Add or remove lens distortion, or produce an STMap that applies that transform.\n"
                   "The lens model is defined over a reference format, by default the Source format. The output "
                   "format is the reference format, grown on every side by Overscan so that it can hold the parts of "
                   "the distorted or undistorted image that leave the reference format.\n"
                   "Each output pixel reads the Source where the model sends it: Distort runs the model's undistortion "
                   "and Undistort its distortion, solving the direction the model has no closed form for with Newton's "
                   "method. Filtering widens with the model's Jacobian, so strong distortion does not alias. A pixel "
                   "where the model has no solution, outside its domain or where Newton does not converge, is black.\n"
                   "In STMap output mode the output holds, in red and green, the normalized position in the Source "
                   "format each pixel reads, and in alpha 1 where the model has a solution and 0 where it has none. "
                   "Fed to the UV input of STMap with the footage on its Source input, it applies the same transform "
                   "without solving the model again for every frame, unless the parameters are animated.\n"
                   "With Model Source set to Scene, the model and its parameters come from a lens of a camera of the "
                   "Scene input, at each frame, over the reference format; the model parameters then show the "
                   "scene's values and cannot be edited. A lens with lens maps and no model warps the Source through "
                   "its maps, as STMap would. A pixel where the map's alpha is 0, or past the image the map file holds, "
                   "is black.\n"
                   "Strong Nuke distortion on an anamorphic format leaves black corners: the solve leaves the model's "
                   "domain there.",
    .grouping = PLUGIN_GROUP_TRANSFORM,
    .majorVersion = PLUGIN_MAJOR_NATRON_LENSDISTORTION,
    .minorVersion = 0,
    .icon = NATRON_IMAGES_PATH "NativeNodes/LensDistortion.png",
    .inputs = kLensDistortionInputs,
};

inline constexpr ImagePipelineSpec kLensDistortionPipeline = {
    .stages = { Stage::MaskMix, Stage::PassThroughUnprocessed, Stage::EdgeMode },
    .layers = LayerPolicy::all(),
    .op = OpKind::Custom,
};

class LensDistortion
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new LensDistortion(node);
    }

    explicit LensDistortion(NodePtr node);

    virtual ~LensDistortion();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// The model the knobs give at (time, view) over the reference format the node resolves.
    LensModels::Model modelAt(double time, ViewIdx view) WARN_UNUSED_RETURN;

    using ModelParam = LensModelParams::Param;

    /**
     * @brief Refreshes the Camera and Lens menus and, with Model Source set to Scene, the model
     * knobs' shown values, from the Scene input at the current time. The scene is searched on a
     * worker; applyScene() applies the job on the main thread when it ends. Main thread.
     **/
    std::shared_ptr<SceneMenuJob> refreshScene();

    /// Applies a job refreshScene() started; false when a later refresh superseded it. Main thread.
    bool applyScene(const std::shared_ptr<SceneMenuJob>& job);

    virtual bool getCanInverseWarp() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual unsigned getInverseWarpGpuStep() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return InverseWarpChain::eGpuStepLens;
    }

    /**
     * @brief Offers the lens model on the Source in Image output mode, unless the output is
     * masked, mixed or limited to some channels, which a consumer sampling through the model
     * alone would not render, or the Source's pixel aspect ratio is not the output's, which a
     * chain does not convert between.
     **/
    virtual bool canOfferInverseWarp(double time,
                                     ViewIdx view,
                                     bool draftRender,
                                     int* inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The model in the direction the render samples the Source in, over the whole plane
     * whatever the window, after the crop to this node's region of definition the consumer would
     * otherwise read the output with. A point without a solution has no source.
     **/
    virtual InverseWarpMapConstPtr getInverseWarpMap(double time,
                                                     ViewIdx view,
                                                     const RenderScale& scale,
                                                     bool draftRender,
                                                     const RectD& window) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief With Model Source set to Scene, builds its maps on the model the scene gives as the
     * chain is put together, and declines when the scene gives none; getInverseWarpMap() otherwise.
     **/
    virtual InverseWarpChain::MapFactory getInverseWarpMapFactory(double time,
                                                                  ViewIdx view,
                                                                  const RenderScale& scale,
                                                                  bool draftRender) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Source in Image output mode, on the conditions canOfferInverseWarp() has, since
     * the stages would blend the image upstream of the warps: each Source coordinate the model
     * gives is taken on through the warps concatenated upstream.
     **/
    virtual bool acceptsInverseWarpChain(int inputNb,
                                         double time,
                                         ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual double getInverseWarpChainFilterSupport(int inputNb,
                                                    double time,
                                                    ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::optional<EdgeMode> getConcatenationEdgeMode(double time,
                                                             ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // The knob values a render reads, at one time and view.
    struct Settings {
        LensModels::Direction direction = LensModels::eDirectionDistort;
        bool stmap = false;
        Resampler::FilterSpec filter;
        bool clamp = false;
        EdgeMode edgeMode = EdgeMode::Black;
    };

    // Where the lens model lives. Lens pixels are canonical coordinates with x divided by the
    // reference pixel aspect ratio, at render scale 1: the model's coordinates, and the output's
    // pixel coordinates at scale 1.
    struct Geometry {
        // The reference format in lens pixels, and its pixel aspect ratio.
        RectD reference;
        double par = 1.;
        // The output format: the reference format grown by overscan, rounded to whole pixels.
        RectI output;
        // The Source format in Source pixels at scale 1 (its region of definition with useRoD or
        // without a format), and its pixel aspect ratio. Empty without a Source.
        RectD sourceFormat;
        double sourcePar = 1.;
    };

    // The lens of a render: a model, or with mapped set the maps of a scene lens without one.
    struct RenderLens {
        LensModels::Model model;
        bool mapped = false;
        SceneLensMaps::Request maps;
        // What the maps' format spans, in lens pixels.
        LensModels::Frame frame {};
        // What to tell the user once the map is loaded.
        std::string message;
        // Set by loadLensMap().
        SceneLensMaps::MapConstPtr map;
    };

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;

    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

    virtual void refreshExtraStateAfterTimeChanged(bool isPlayback,
                                                   double time) OVERRIDE FINAL;

    // The Scene input gives no image: it is neither fetched nor planned.
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void addInputLayersNeeded(double time,
                                      ViewIdx view,
                                      const std::list<ImageLayerDesc>& producedPlanes,
                                      EffectInstance::ComponentsNeededMap* comps) OVERRIDE FINAL;

    // Transparent black while Source is disconnected; the Source, at time, when Model Source is
    // Scene and the scene gives no lens.
    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getPreferredMetadataAt(double time, ViewIdx view, NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Accepts what the stages accept in float; with a concatenated Source, only without a mask, a
    // mix or an unprocessed channel, outside STMap output, and when every step has a GPU form. The
    // STMap output of a scene lens's map is the CPU's.
    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Loads the map of a scene lens before the render, which renderOpGpu() then only looks
     * up: loading a live image there would render a node while a GPU region holds its device
     * buffers. The continuation holds the map until the render has read it.
     **/
    virtual bool getRenderContinuation(const RenderContinuationArgs& args,
                                       RenderContinuation* continuation) OVERRIDE FINAL;

    virtual bool offersRenderContinuation() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool supportsRenderContinuationOnGpu() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getOpGpuInputLayer(int inputNb,
                                    const ImageLayerDesc& plane,
                                    double time,
                                    ViewIdx view,
                                    ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual RectI getOpGpuInputRoI(int inputNb,
                                   double time,
                                   ViewIdx view,
                                   const RectI& outputRect,
                                   const RenderScale& scale) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Scene input is evaluated by the render itself, not handed over as an image.
     **/
    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    void readSettings(double time, ViewIdx view, Settings* settings) const;

    // Whether a warp chain can stand for the model on the Source, or the Source's chain be
    // applied after it: Image output, no mask, mix or partial channels, and one aspect ratio.
    bool canChainSource(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    // derivingMetadata: called from getPreferredMetadataAt(), so Source's metadata is the one that
    // derivation reads (getInputMetadataAt()) rather than the render's.
    void getGeometry(double time, ViewIdx view, bool derivingMetadata, Geometry* geometry);

    // The model the knobs give at (time, view) over the reference format.
    LensModels::Model buildModel(double time, ViewIdx view, const Geometry& geometry) const WARN_UNUSED_RETURN;

    bool modelFromScene(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    // The lens of the Scene input at (time, view) over the reference format, with its message
    // posted on the node, except that of a lens with maps, which loadLensMap() posts.
    SceneLensSource::Resolved sceneModel(double time, ViewIdx view, const Geometry& geometry) WARN_UNUSED_RETURN;

    // The lens a render uses: the knobs', or, with Model Source set to Scene, the scene's, whose
    // maps are not loaded. False when the scene's lens cannot be used.
    bool renderModel(double time, ViewIdx view, const Geometry& geometry, RenderLens* lens) WARN_UNUSED_RETURN;

    InverseWarpMapConstPtr inverseWarpMap(double time, ViewIdx view, const RenderScale& scale, const Geometry& geometry, const LensModels::Model& model, const RectD& rod) WARN_UNUSED_RETURN;

    // getRegionOfDefinition() through model when given, so that it does not read the scene again.
    void regionOfDefinition(double time, const RenderScale& scale, ViewIdx view, const LensModels::Model* model, RectD* rod);

    // Loads the map renders read under direction, and posts the outcome on the node. False when it
    // cannot be read, or when the render was aborted. Not for the main thread.
    bool loadLensMap(LensModels::Direction direction, RenderLens* lens) WARN_UNUSED_RETURN;

    // renderOpGpu() of a lens with maps in Image output mode.
    StatusEnum renderMapGpu(const GpuRenderArgs& args, const Settings& settings, const Geometry& geometry, const RenderLens& lens) WARN_UNUSED_RETURN;

    // Shows message as a warning or an error, or withdraws the one posted here when empty.
    void postSceneMessage(MessageTypeEnum type, const std::string& message);

    void scheduleSceneRefresh();

    // Writes the scene lens's values into the model knobs, for display only.
    void showSceneValues(const SceneLensSource::MenuFound& found);

    // The point under the lens model, in the direction the render moves pixels when forward. STMap
    // output moves no pixels, so it maps every point to itself.
    virtual OverlayPointMap::PreparedLegConstPtr prepareOverlayMap(double time,
                                                                   ViewIdx view,
                                                                   int inputNb) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual OverlayPointMap::Kind overlayMapKind(double time,
                                                 ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    double paramValue(ModelParam param, double time, ViewIdx view, int dimension = 0) const WARN_UNUSED_RETURN;

    // Shows the knobs of the selected model and hides the others; with Model Source set to Scene,
    // disables them.
    void updateModelVisibility();

    // Reads the PFBarrel file the File knob names into the PFBarrel knobs, keyframed when the
    // file has more than one key. False, with a message, when the file cannot be read or parsed.
    bool loadPFBarrelFile();

    ExtentKnobs _extentKnobs;
    KnobChoiceWPtr _model;
    KnobChoiceWPtr _direction;
    KnobChoiceWPtr _outputMode;
    KnobDoubleWPtr _overscan;
    KnobFileWPtr _pfFile;
    KnobDoubleWPtr _params[LensModelParams::eParamCount];
    KnobChoiceWPtr _filter;
    KnobBoolWPtr _clamp;
    Resampler::FilterKnobs _filterKnobs;
    KnobBoolWPtr _cropToFormat;
    KnobBoolWPtr _useRoD;
    KnobChoiceWPtr _modelSource;
    SceneCameraPathKnobs _camera;
    KnobChoiceWPtr _lens;
    std::atomic<bool> _sceneRefreshPending;
    SceneMenuRefresh _sceneRefresh;
    mutable SceneLensSource::Cache _sceneCache;
    std::mutex _sceneMessageLock;
    std::string _postedSceneMessage;
    // Whether the scene's lens resolved to maps since the node's hash last changed. A stale value
    // costs a probe that finds nothing, or a GPU render that finds no map and goes to the CPU.
    std::atomic<bool> _sceneMaps { false };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_LensDistortion_h
