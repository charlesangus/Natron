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

#ifndef Engine_Nodes_Transform_CardProject25D_h
#define Engine_Nodes_Transform_CardProject25D_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Image/FilterKnobs.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneLensSource.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Transform/CardProjectMath.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// the limited Python API.

#define PLUGINID_NATRON_CARDPROJECT25D "CardProject25D"
#define PLUGIN_MAJOR_NATRON_CARDPROJECT25D 1

#define kCardProject25DParamRenderCamera "renderCamera"
#define kCardProject25DParamRenderCameraPath "renderCameraPath"
#define kCardProject25DParamRenderLens "renderLens"
#define kCardProject25DParamProjectionCamera "projectionCamera"
#define kCardProject25DParamProjectionCameraPath "projectionCameraPath"
#define kCardProject25DParamProjectionLens "projectionLens"
#define kCardProject25DParamFitMode "fitMode"
#define kCardProject25DParamTranslate "translate"
#define kCardProject25DParamRotate "rotate"
#define kCardProject25DParamScale "scale"
#define kCardProject25DParamUniformScale "uniformScale"
#define kCardProject25DParamTransformOrder "transformOrder"
#define kCardProject25DParamRotateOrder "rotateOrder"
#define kCardProject25DParamCardWidth "cardWidth"
#define kCardProject25DParamCardHeight "cardHeight"
#define kCardProject25DParamDistance "distance"
#define kCardProject25DParamPlaceInFrontOfCamera "placeInFrontOfCamera"
#define kCardProject25DParamFrameHold "frameHold"
#define kCardProject25DParamProjectionFrame "projectionFrame"
#define kCardProject25DParamHoldSource "holdSource"
#define kCardProject25DParamUndistortMode "undistortMode"
#define kCardProject25DParamUndistortChannelU "undistortChannelU"
#define kCardProject25DParamUndistortChannelV "undistortChannelV"
#define kCardProject25DParamUndistortUVOffset "undistortUVOffset"
#define kCardProject25DParamUndistortUVScale "undistortUVScale"
#define kCardProject25DParamRedistortMode "redistortMode"
#define kCardProject25DParamRedistortChannelU "redistortChannelU"
#define kCardProject25DParamRedistortChannelV "redistortChannelV"
#define kCardProject25DParamRedistortUVOffset "redistortUVOffset"
#define kCardProject25DParamRedistortUVScale "redistortUVScale"
#define kCardProject25DParamFormatFrom "formatFrom"
#define kCardProject25DParamOutside "outside"
#define kCardProject25DParamBackFaceCull "backFaceCull"
#define kCardProject25DParamMotionBlur "motionBlur"
#define kCardProject25DParamShutter "shutter"
#define kCardProject25DParamShutterOffset "shutterOffset"
#define kCardProject25DParamShutterCustomOffset "shutterCustomOffset"

#define kCardProject25DMapModeSTMap "stmap"
#define kCardProject25DMapModeIDistort "idistort"
#define kCardProject25DFormatFromSource "source"
#define kCardProject25DFormatFromFormat "format"
#define kCardProject25DOutsideBlack "black"
#define kCardProject25DOutsideTransparent "transparent"

#define kCardProject25DInputSource 0
#define kCardProject25DInputRender 1
#define kCardProject25DInputProjection 2
#define kCardProject25DInputUndistort 3
#define kCardProject25DInputRedistort 4

NATRON_NAMESPACE_ENTER

// A lens map as a function of normalized position, and the scenes a render reads; in the source.
struct CardProject25DMapField;
struct CardProject25DScenes;

inline constexpr InputSpec kCardProject25DInputs[] = {
    InputSpec { .label = "Source", .time = InputTime::Any },
    InputSpec { .label = "Render", .kind = eDataKindScene, .role = InputRole::Aux },
    InputSpec { .label = "Projection", .kind = eDataKindScene, .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Undistort", .role = InputRole::Aux, .optional = true },
    InputSpec { .label = "Redistort", .role = InputRole::Aux, .optional = true },
};

inline constexpr NodeSpec kCardProject25DNodeSpec = {
    .id = PLUGINID_NATRON_CARDPROJECT25D,
    .label = "CardProject25D",
    .description = "Projects the Source image from a camera onto a card and renders the card through the Render camera.\n"
                   "The plate projects from the camera of the Projection input's scene. Without a Projection input it "
                   "projects from a camera of the Render input's scene, by default the Render camera itself held at "
                   "Projection Frame: freeze a frame, then see it through the moving camera.\n"
                   "Without lens distortion, plate to card to render camera is an exact homography, which concatenates with "
                   "the transforms around it while the card covers the whole output. The optional Undistort map takes the lens distortion out of the Source "
                   "before projection and the optional Redistort map puts it back into the result. With only one of "
                   "them connected, the other direction is its numerical inverse, which assumes both cameras share "
                   "one lens.\n"
                   "Without an Undistort map, the Projection Lens of the Projection camera takes the distortion out of "
                   "the Source; without a Redistort map, the Render Lens of the Render camera puts it into the result. "
                   "Each lens spans its camera's aperture as Fit Mode places it over the format. A lens with lens "
                   "maps and no model applies its maps the same way.\n"
                   "Where the card does not cover a pixel, or the card is behind either camera, the output is Outside.",
    .grouping = PLUGIN_GROUP_TRANSFORM,
    .majorVersion = PLUGIN_MAJOR_NATRON_CARDPROJECT25D,
    .minorVersion = 0,
    .icon = NATRON_IMAGES_PATH "NativeNodes/CardProject25D.svg",
    .inputs = kCardProject25DInputs,
};

inline constexpr ImagePipelineSpec kCardProject25DPipeline = {
    .stages = { Stage::EdgeMode },
    .layers = LayerPolicy::all(),
    .op = OpKind::Custom,
};

class CardProject25D
    : public StagedImageEffect {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new CardProject25D(node);
    }

    explicit CardProject25D(NodePtr node);

    virtual ~CardProject25D();

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual const ImagePipelineSpec& imagePipelineSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getInputHint(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Sets the card knobs so the card fills the projecting camera's frame at Distance,
     * facing it, at Projection Frame. Returns false, with the reason, when that camera does not
     * resolve. Main thread.
     **/
    bool placeInFrontOfCamera(std::string* error);

    /**
     * @brief Starts listing the cameras of the scenes for both camera menus. Main thread; the node
     * calls it itself, queued, whenever an input or anything upstream changes.
     **/
    void refreshCameraMenus();

    /**
     * @brief The scenes are evaluated by the node itself; a lens map is read while it is
     * connected and a channel of it resolves.
     **/
    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool hasOverlayDrawList() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // The camera arrives from a worker, which invalidates the list.
    virtual bool isOverlayDrawListCached() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

private:
    enum CardHandleEnum {
        eCardHandleAxisX = 0,
        eCardHandleAxisY,
        eCardHandleAxisZ,
        eCardHandleCorner0,
        eCardHandleCorner1,
        eCardHandleCorner2,
        eCardHandleCorner3
    };

    // The card as the render camera shows it, in output canonical coordinates.
    struct CardGizmo {
        Point centre;
        Point corners[4];
        // Each world axis's end at worldLength from the card's origin.
        Point axisEnds[3];
        // Whether each axis points away from the render camera.
        bool axisAway[3] = { false, false, false };
        double worldLength = 1.;
    };

    // The render camera the gizmo projects through, evaluated off the GUI thread.
    struct GizmoCamera {
        CardProjectMath::FrameMatrix worldToFrame;
        RectD output;
    };

    typedef std::shared_ptr<const GizmoCamera> GizmoCameraConstPtr;

    struct CardDrag {
        // The cameras do not move while the card is dragged.
        GizmoCameraConstPtr camera;
        int id = -1;
        bool rotate = false;
        double startScale = 1.;
        double startDistance = 0.;
        double lastAngle = 0.;
    };

    struct Settings {
        std::string renderPath;
        std::string projectionPath;
        // SceneLens menu ids.
        std::string renderLens;
        std::string projectionLens;
        int fitMode = 0;
        bool frameHold = true;
        double projectionFrame = 1.;
        bool holdSource = true;
        bool transparentOutside = false;
        bool backFaceCull = false;
        Resampler::FilterSpec filter;
        bool clamp = false;
        EdgeMode edgeMode = EdgeMode::Black;
        double motionBlur = 0.;
        double shutter = 0.5;
        Resampler::ShutterOffsetEnum shutterOffset = Resampler::eShutterOffsetStart;
        double shutterCustomOffset = 0.;
    };

    // The output and Source frames the cameras' 0..1 ranges span, in canonical coordinates.
    struct Frames {
        RectD output;
        double outputPar = 1.;
        RectD source;
        double sourcePar = 1.;
    };

    typedef CardProject25DScenes Scenes;
    typedef std::shared_ptr<const CardProject25DMapField> MapFieldConstPtr;

    struct MapKnobs {
        KnobChoiceWPtr mode;
        KnobChannelSelectWPtr channelU;
        KnobChannelSelectWPtr channelV;
        KnobDoubleWPtr uvOffset;
        KnobDoubleWPtr uvScale;
    };

    // A lens map's pixel grid at a render scale, with how its values read.
    struct MapGrid {
        RectI format;
        RectI window;
        bool offsets = false;
        double offset[2] = { 0., 0. };
        double gain[2] = { 1., 1. };
    };

    // The maps of a scene lens without a model, whose format spans span, in lens pixels.
    struct LensMap {
        bool active = false;
        SceneLensMaps::Request request;
        LensModels::Frame span {};
        // Set by loadLensMaps(): the map, and the region its pixels cover in canonical coordinates.
        MapFieldConstPtr field;
        RectD frame;
    };

    // The scene lenses of one shutter sample, over the lens pixels of the output and Source
    // formats. Where a side's map is active, it stands for the side's model.
    struct SampleLenses {
        bool projection = false;
        bool render = false;
        LensMap projectionMap;
        LensMap renderMap;
        LensModels::Model projectionModel {};
        LensModels::Model renderModel {};
    };

    struct CameraMenu {
        SceneCameraPathKnobs knobs;
        KnobChoiceWPtr lens;
        std::atomic<bool> pending { false };
        SceneMenuRefresh refresh;
    };

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;

    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    // Black while Source or Render is disconnected.
    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getPreferredMetadataAt(double time, ViewIdx view, NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::vector<double> getInputReadTimes(int inputNb,
                                                  double time,
                                                  ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    virtual bool getInputLayersRead(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

    virtual bool isOpIdentity(double time,
                              const RenderScale& scale,
                              const RectI& roi,
                              ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The homography, when no lens map is connected and no scene lens distorts, motion blur is off, the Source is read
     * at the render time and every output pixel lies on the card in front of both cameras. A
     * matrix carries neither the card's edges, the Outside mode nor the cameras' w, so with any
     * part of the output off the card the node renders itself rather than concatenate.
     **/
    virtual bool getCanTransform() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getTransform(double time,
                                    const RenderScale& renderScale,
                                    bool draftRender,
                                    ViewIdx view,
                                    EffectInstancePtr* inputToTransform,
                                    Transform::Matrix3x3* transform) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The homography under getTransform()'s conditions, however much of the output the
     * card covers: an overlay point off the card still has a place under the matrix.
     **/
    virtual StatusEnum getOverlayTransform(double time,
                                           const RenderScale& renderScale,
                                           bool draftRender,
                                           ViewIdx view,
                                           EffectInstancePtr* inputToTransform,
                                           Transform::Matrix3x3* transform) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The Source leg follows the render: undistort, the card's homography, then redistort,
     * at the shutter's centre. Lens maps are read through OverlayMapFetch, so a map still being
     * fetched answers ePending.
     **/
    virtual OverlayPointMap::PreparedLegConstPtr prepareOverlayMap(double time,
                                                                   ViewIdx view,
                                                                   int inputNb) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual OverlayPointMap::Kind overlayMapKind(double time,
                                                 ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void buildOverlay(double time,
                              const RenderScale& renderScale,
                              ViewIdx view,
                              OverlayDrawList* list) OVERRIDE FINAL;

    virtual void appendOverlayDrawListSignature(double time,
                                                ViewIdx view,
                                                ContentHasher* hasher) OVERRIDE FINAL;

    virtual void onOverlayPenDownModifiers(KeyboardModifiers modifiers) OVERRIDE FINAL;

    virtual bool onOverlayHandlePressed(int id,
                                        double time,
                                        ViewIdx view,
                                        const QPointF& pos) OVERRIDE FINAL;

    virtual void onOverlayHandleDragged(int id,
                                        double time,
                                        ViewIdx view,
                                        const QPointF& pos,
                                        const QPointF& delta) OVERRIDE FINAL;

    virtual void onOverlayHandleReleased(int id,
                                         double time,
                                         ViewIdx view,
                                         const QPointF& pos) OVERRIDE FINAL;

    /**
     * @brief The gizmo's camera at time and view. Never evaluates a scene: when the cached camera is
     * not for the current inputs, a worker evaluates it and the last one evaluated is given
     * meanwhile. Null when there is none. Main thread only.
     **/
    GizmoCameraConstPtr gizmoCamera(double time, ViewIdx view);

    // Evaluates the Render scene; a worker calls it.
    bool evaluateGizmoCamera(double time, ViewIdx view, const std::string& renderPath, int fitMode, double frameRate, GizmoCamera* camera) WARN_UNUSED_RETURN;

    bool cardGizmo(const GizmoCamera& camera, double time, ViewIdx view, CardGizmo* gizmo) const;

    virtual StatusEnum renderOp(const RenderActionArgs& args,
                                const StagePlan& plan) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Accepts what the stages accept in float with no lens map, with both, or with one whose
     * inverse fits in GPU scratch memory, each read
     * from one layer. A held Source is taken only where nothing passes through from the render
     * time: no mask, full mix, every channel processed and nothing unpremultiplied.
     **/
    virtual bool canRenderOpOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum renderOpGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief With a single lens map, solves its inverse before the render, which renderOpGpu()
     * then only looks up: reading the map there would render upstream while a GPU region holds
     * its device buffers. The maps of scene lenses are loaded here for the same reason: one may be
     * a live image a node renders. The continuation holds the inverse and the maps until the render
     * has read them and ends the render with their status.
     **/
    virtual bool getRenderContinuation(const RenderContinuationArgs& args,
                                       RenderContinuation* continuation) OVERRIDE FINAL;

    virtual bool offersRenderContinuation() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool supportsRenderContinuationOnGpu() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The connected map when exactly one is, else -1.
    int singleMapInput() const WARN_UNUSED_RETURN;

    // singleMapInput() when its inverse stands in for the other side, -1 when that side has a lens.
    static int inverseMapInput(int singleMap, bool projectionLens, bool renderLens) WARN_UNUSED_RETURN;

    // inverseMapInput() with the lenses buildSamples() resolves at time; -1 when they do not resolve,
    // as the render then fails before it needs the inverse.
    int inverseMapInputAt(double time, ViewIdx view) WARN_UNUSED_RETURN;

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

    // The one layer a map's U and V are read from on the GPU; false when they resolve to different layers.
    bool resolveGpuMapLayer(int inputNb, double time, ViewIdx view, ImageLayerDesc* layer, int* channelU, int* channelV) const WARN_UNUSED_RETURN;

    void readSettings(double time, ViewIdx view, Settings* settings) const;

    // The time the Source is read at for a render at time.
    double sourceTime(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    // The output format in full-resolution pixels, with its pixel aspect ratio.
    bool outputFormat(double time, ViewIdx view, RectI* format, double* par) WARN_UNUSED_RETURN;

    bool getFrames(double time, ViewIdx view, Frames* frames) WARN_UNUSED_RETURN;

    // False with the reason when a scene does not evaluate; an aborted evaluation leaves it empty.
    bool evaluateScenes(double time, ViewIdx view, Scenes* scenes, std::string* error) WARN_UNUSED_RETURN;

    CardProjectMath::Card readCard(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    // The projection of a shutter sample at sampleTime; false, with the reason, when a camera does not resolve.
    bool buildProjection(const Scenes& scenes,
                         const Settings& settings,
                         const Frames& frames,
                         double sampleTime,
                         ViewIdx view,
                         CardProjectMath::Projection* projection,
                         std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief The projections of every shutter sample, one without motion blur, and, when lenses is
     * not null, the scene lenses of each. A lens that passes through leaves its side undistorted;
     * when the user named it, *warning (when not null) says why. False, with the reason, when a
     * camera or a lens cannot be used; an empty reason means the render was aborted.
     **/
    bool buildSamples(double time,
                      ViewIdx view,
                      const Settings& settings,
                      const Frames& frames,
                      std::vector<CardProjectMath::Projection>* samples,
                      std::string* error,
                      std::vector<SampleLenses>* lenses = nullptr,
                      std::string* warning = nullptr) WARN_UNUSED_RETURN;

    // The scene lenses of the shutter sample at sampleTime; as buildSamples().
    bool resolveLenses(const Scenes& scenes,
                       const Settings& settings,
                       const Frames& frames,
                       double sampleTime,
                       SampleLenses* lenses,
                       std::string* error,
                       std::string* warning) WARN_UNUSED_RETURN;

    // The lenses buildSamples() gives at time; false when they do not resolve.
    bool lensesAt(double time, ViewIdx view, std::vector<SampleLenses>* lenses) WARN_UNUSED_RETURN;

    /**
     * @brief Loads the map of every active LensMap of lenses, or with load false only looks for the
     * ones loaded already, and in held first when given: the projection's, then the render's, of the
     * active ones of a single lens. False when one is missing, with the reason; an empty reason means the
     * render was aborted, or load was false. With load true, not for the main thread.
     **/
    bool loadLensMaps(bool load, std::vector<SampleLenses>* lenses, std::string* error, const std::vector<SceneLensMaps::MapConstPtr>* held = nullptr) WARN_UNUSED_RETURN;

    // map as the render samples it, over the region its pixels cover. Any thread.
    MapFieldConstPtr lensMapField(const SceneLensMaps::MapConstPtr& map) WARN_UNUSED_RETURN;

    // Whether one shutter sample's map serves another's.
    static bool sameLensMap(const LensMap& a, const LensMap& b) WARN_UNUSED_RETURN;

    // Whether the GPU can take the lenses of every sample: it binds one map per side.
    bool gpuTakesLensMaps(const std::vector<SampleLenses>& lenses, std::uint64_t maxScratchBytes) WARN_UNUSED_RETURN;

    /**
     * @brief Shows message as the render's own, replacing the one it showed last; empty shows
     * none. Another message, such as a Place In Front Of Camera warning, is left alone.
     **/
    void postRenderMessage(MessageTypeEnum type, const std::string& message);

    bool anyMapConnected() const WARN_UNUSED_RETURN;

    // The Source-to-output pixel matrix, eStatusReplyDefault when none applies; with
    // wholeOutputOnCard, also when an output pixel falls off the card or behind a camera.
    StatusEnum cardHomography(double time,
                              const RenderScale& renderScale,
                              ViewIdx view,
                              bool wholeOutputOnCard,
                              EffectInstancePtr* inputToTransform,
                              Transform::Matrix3x3* transform) WARN_UNUSED_RETURN;

    bool resolveMapChannels(int inputNb, double time, ViewIdx view, ImageLayerDesc* layerU, int* channelU, ImageLayerDesc* layerV, int* channelV) WARN_UNUSED_RETURN;

    // False when inputNb is not connected or has no grid.
    bool mapGrid(int inputNb, double time, ViewIdx view, const RenderScale& scale, MapGrid* grid) const WARN_UNUSED_RETURN;

    // The map of inputNb as given, null when it is not connected or cannot be read. Read with
    // getImage() in a render action, or under probe's context with pullRenderContinuationRequest()
    // in getRenderContinuation(), whose thread has no render action for getImage().
    MapFieldConstPtr readMap(int inputNb, double time, ViewIdx view, const RenderScale& scale,
                             const RenderContinuationArgs* probe, StatusEnum* status);

    // The key readMap() gives the map of inputNb, without reading its pixels; false when readMap()
    // would give no map.
    bool mapFieldKey(int inputNb, double time, ViewIdx view, const RenderScale& scale, U64* key) WARN_UNUSED_RETURN;

    U64 hashMapField(int inputNb, double time, ViewIdx view, const RenderScale& scale, const MapGrid& grid,
                     const ImageLayerDesc layers[2], const int channels[2]) const WARN_UNUSED_RETURN;

    // The cached inverse of the map whose key is key, null when none is cached.
    MapFieldConstPtr cachedInverse(U64 key);

    // The numerical inverse of field into *inverted, cached by field's key; eStatusFailed, with
    // nothing cached, when the render is aborted while it is solved.
    StatusEnum invertedMap(const MapFieldConstPtr& field, MapFieldConstPtr* inverted) WARN_UNUSED_RETURN;

    // The region of the Source a render of window reads, as getRegionsOfInterest() asks for it.
    enum SourceRegionEnum {
        eSourceRegionNone,
        eSourceRegionWhole,
        eSourceRegionPart,
    };

    SourceRegionEnum sourceRegion(double time, ViewIdx view, const RenderScale& scale, const RectD& window, RectD* region) WARN_UNUSED_RETURN;

    void updateFrameHoldEnabled();

    double sourceAspect(double time, ViewIdx view) WARN_UNUSED_RETURN;

    void scheduleCameraMenuRefresh();

    std::shared_ptr<SceneMenuJob> refreshCameraMenu(CameraMenu* menu, bool projection);

    void placeIfUntouched();

    CameraMenu _renderMenu;
    CameraMenu _projectionMenu;
    KnobChoiceWPtr _fitMode;
    KnobDoubleWPtr _translate;
    KnobDoubleWPtr _rotate;
    KnobDoubleWPtr _scale;
    KnobDoubleWPtr _uniformScale;
    KnobChoiceWPtr _transformOrder;
    KnobChoiceWPtr _rotateOrder;
    KnobDoubleWPtr _cardWidth;
    KnobDoubleWPtr _cardHeight;
    KnobDoubleWPtr _distance;
    KnobButtonWPtr _placeInFront;
    KnobBoolWPtr _frameHold;
    KnobDoubleWPtr _projectionFrame;
    KnobBoolWPtr _holdSource;
    MapKnobs _undistort;
    MapKnobs _redistort;
    KnobChoiceWPtr _formatFrom;
    KnobChoiceWPtr _format;
    KnobIntWPtr _formatSize;
    KnobDoubleWPtr _formatPar;
    KnobChoiceWPtr _outside;
    KnobChoiceWPtr _filter;
    KnobBoolWPtr _clamp;
    Resampler::FilterKnobs _filterKnobs;
    KnobBoolWPtr _backFaceCull;
    KnobDoubleWPtr _motionBlur;
    KnobDoubleWPtr _shutter;
    KnobChoiceWPtr _shutterOffset;
    KnobDoubleWPtr _shutterCustomOffset;
    std::atomic<bool> _placementPending { false };

    mutable SceneLensSource::Cache _lensCache;
    std::mutex _renderMessageLock;
    std::string _postedRenderMessage;

    mutable std::mutex _inverseMutex;
    // The pen state of a gizmo drag; main thread only.
    bool _overlayControl = false;
    CardDrag _drag;
    // Most recently used first.
    std::list<MapFieldConstPtr> _inverses;
    // The keys a render is solving now, and the signal each solve ends with.
    std::vector<U64> _inverseSolving;
    std::condition_variable _inverseReady;
    std::mutex _lensMapMutex;
    // Most recently used first.
    std::list<std::pair<SceneLensMaps::MapConstPtr, MapFieldConstPtr>> _lensMapFields;
    // Whether a lens resolved to maps since the node's hash last changed. A stale value costs a
    // probe that finds nothing, or a GPU render that finds no loaded map and goes to the CPU.
    std::atomic<bool> _sceneMaps { false };
    mutable std::mutex _gizmoMutex;
    // The key of the camera last evaluated, and that camera, null when it did not resolve.
    U64 _gizmoKey = 0;
    GizmoCameraConstPtr _gizmoCamera;
    // The key a job is posted for.
    U64 _gizmoPostedKey = 0;
    SceneWorker _gizmoWorker;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_CardProject25D_h
