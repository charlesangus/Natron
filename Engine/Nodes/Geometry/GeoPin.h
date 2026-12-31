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

#ifndef Engine_Nodes_Geometry_GeoPin_h
#define Engine_Nodes_Geometry_GeoPin_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoPinSolve.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/UndoCommand.h"

#define PLUGINID_NATRON_GEOPIN "GeoPin"

#define kGeoPinParamMode "mode"
#define kGeoPinParamPrimPath "primPath"
#define kGeoPinParamCameraPath "cameraPath"
#define kGeoPinParamSolveScale "solveScale"
#define kGeoPinParamPins "pins"
#define kGeoPinParamSolveFrame "solveFrame"
#define kGeoPinParamSolveKeyedFrames "solveKeyedFrames"
#define kGeoPinParamClearPins "clearPins"
#define kGeoPinParamRemoveKey "removeKey"
#define kGeoPinParamExportCamera "exportCamera"
#define kGeoPinParamExportTransform "exportTransform"
#define kGeoPinParamTranslate "translate"
#define kGeoPinParamRotate "rotate"
#define kGeoPinParamScale "scale"
#define kGeoPinParamUniformScale "uniformScale"
#define kGeoPinParamRotateOrder "rotateOrder"
#define kGeoPinParamPivot "pivot"
#define kGeoPinParamOutputCameraPath "outputCameraPath"
#define kGeoPinParamSolveFocalLength "solveFocalLength"
#define kGeoPinParamCameraTranslate "cameraTranslate"
#define kGeoPinParamCameraRotate "cameraRotate"
#define kGeoPinParamCameraRotateOrder "cameraRotateOrder"
#define kGeoPinParamFocalLength "focalLength"

#define kGeoPinInputSource 0
#define kGeoPinInputCamera 1
#define kGeoPinInputPlate 2

NATRON_NAMESPACE_ENTER

enum GeoPinModeEnum {
    eGeoPinModeGeometry = 0,
    eGeoPinModeCamera,
};

/**
 * @brief One pin: a point on the surface, named by a dense primitive number and the primitive's
 * parametric uv (see GeoBVH), so it follows the surface as it deforms, and the plate pixel it
 * should land on at each frame it is keyed at, in GeoPinCamera's pixel coordinates.
 **/
struct GeoPinEntry {
    int id = 0;
    GeoIndex primitive = 0;
    std::array<double, 2> uv { 0., 0. };
    std::map<double, std::array<double, 2>> keys;

    /** @brief The pixel keyed at frame, or nullptr when the pin has no key there. */
    const std::array<double, 2>* keyAt(double frame) const;
};

/**
 * @brief What placing, drawing and solving pins at one frame reads from the inputs, read once so
 * that an interactive session evaluates them again only when they change. The transform knobs are
 * left out: every solve moves them.
 **/
struct GeoPinSetup {
    double frame = 0.;
    GeoPinModeEnum mode = eGeoPinModeGeometry;
    // Projects the solve space onto the plate: in Camera mode, the camera the camera knobs make.
    GeoPinCamera camera;
    // The Camera input's camera in the solve space, onto the plate.
    GeoPinCamera inputCamera;
    // From the solve space to world space.
    GeoMatrix4 toWorld = geoMatrixIdentity();
    std::array<double, 2> clippingRange { 1., 1e6 };
    // The Source surface pins are anchored on, before the transform.
    GeoDetailConstPtr surface;
};

/**
 * @brief The pin table and the solved knobs at one frame, enough to put both back as they were:
 * a dimension that was not animated gets its value back and loses its animation, one that was
 * gets its key at the frame back, or loses the key it had not.
 **/
struct GeoPinEditState {
    struct Dimension {
        bool animated = false;
        bool keyed = false;
        double value = 0.;
    };

    std::string pins;
    // Translate, rotate, uniform scale, then camera translate, camera rotate and focal length.
    std::array<Dimension, 14> dimensions;

    bool operator==(const GeoPinEditState& other) const;
};

/**
 * @brief One undo step of a GeoPin edit: puts back the pin table and the solved knobs at each of
 * frames as they were before, or after, the edit. The edit is made before the step is recorded,
 * so the first redo does nothing.
 **/
class GeoPinEditCommand
    : public UndoCommand {
public:
    GeoPinEditCommand(const NodePtr& node,
                      const std::vector<double>& frames,
                      const std::vector<GeoPinEditState>& before,
                      const std::vector<GeoPinEditState>& after,
                      const std::string& text);

    virtual void undo() OVERRIDE FINAL;
    virtual void redo() OVERRIDE FINAL;

private:
    void apply(const std::vector<GeoPinEditState>& states);

    NodeWPtr _node;
    std::vector<double> _frames;
    std::vector<GeoPinEditState> _before;
    std::vector<GeoPinEditState> _after;
    bool _firstRedo = true;
};

// Line segments between points, as indices into points.
struct GeoPinWire {
    std::vector<std::array<double, 3>> points;
    std::vector<std::array<std::uint32_t, 2>> edges;
};

/**
 * @brief The camera knobs at one frame. Each part is empty while its knobs have no keys, so that
 * the Camera input's camera stands in for it: the transform while neither Camera Translate nor
 * Camera Rotate is keyed, the focal length while Focal Length is not.
 **/
struct GeoPinCameraParams {
    // From the camera's space to world space, rigid.
    std::optional<GeoMatrix4> cameraToWorld;
    // In camera units, as GeoPinCamera's.
    std::optional<double> focalLength;
};

/**
 * @brief Pins a piece of geometry to a plate: pins on its surface are given the plate pixels they
 * should land on through a camera, and a solve keys the translate, rotate and, with Solve Scale,
 * uniform scale that brings them there. The keyed transform applies as GeoTransform's does, about
 * the pivot, to native geometry, or as a transform op appended to the chosen prim of a USD scene.
 *
 * The solve works in the space the transform applies in: world space for native geometry, the
 * prim's space before the appended op for a scene. Scale and pivot are left as they are, with
 * scale applied to the surface before the solved pose.
 *
 * In Camera mode the surface stays where Source puts it and a solve keys the camera knobs
 * instead: Camera Translate, Camera Rotate and, with Solve Focal Length, Focal Length. The node
 * then outputs a scene holding only the solved camera, at Output Camera Path, whatever Source is.
 **/
class GeoPinNode
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindPolymorphic, .optional = false },
        InputSpec { .label = "Camera", .kind = eDataKindScene, .role = InputRole::Aux, .optional = true },
        InputSpec { .label = "Plate", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPIN,
        .label = "GeoPin",
        .description = "Align geometry, or a camera, to a plate with pins: pin points of the surface to where they sit "
                       "in the plate seen through the camera, and solve what brings them there, keyed per frame. "
                       "In Geometry mode the solve moves the geometry, native or a USD scene, where the transform is "
                       "appended to the chosen prim. In Camera mode it moves the camera about the geometry, and the "
                       "output is a USD scene holding the solved camera, which Export Camera can copy to a USDCamera.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPin.svg",
        .isWriter = false,
        .outputKind = eDataKindPolymorphic,
        .inputs = kInputs,
        .primPathKnob = kGeoPinParamPrimPath,
        .mainInput = kGeoPinInputSource,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPinNode(node);
    }

    explicit GeoPinNode(NodePtr node);
    virtual ~GeoPinNode();

    /** @brief The pin table as the pins knob stores it, and back; decode fails on malformed text. */
    static std::string encodePins(const std::vector<GeoPinEntry>& pins);
    static bool decodePins(const std::string& text,
                           std::vector<GeoPinEntry>* pins,
                           std::string* errorMessage);

    std::vector<GeoPinEntry> getPins() const;
    void setPins(const std::vector<GeoPinEntry>& pins);

    /** @brief The transform knobs at time, as GeoTransform reads its own. */
    GeoTransformParams getTransformParams(double time,
                                          ViewSpec view) const;

    GeoPinModeEnum getMode() const;

    /**
     * @brief What poses the surface in a solve: the transform knobs in Geometry mode, and in
     * Camera mode none, the surface staying where Source puts it.
     **/
    GeoTransformParams getSurfaceParams(double time,
                                        ViewSpec view) const;

    GeoPinCameraParams getCameraParams(double time,
                                       ViewSpec view) const;

    /** @brief setup's input camera with the parts params holds in place of its own. */
    static GeoPinCamera cameraOf(const GeoPinSetup& setup,
                                 const GeoPinCameraParams& params);

    /**
     * @brief The camera a solve at frame uses, through which the solve space (see the class
     * description) projects onto the plate; in Camera mode, the one the solve starts from. Fails with *errorMessage set when there is no camera
     * or no surface to pin.
     **/
    bool getSolveCamera(double frame,
                        ViewIdx view,
                        GeoPinCamera* camera,
                        std::string* errorMessage);

    /**
     * @brief The surface pins are anchored on at frame, before the transform, as the pose's local
     * space sees it: in Geometry mode, scaled by the scale knob about the pivot. A pin whose primitive is not a
     * polygon of it gets no anchor. Fails as getSolveCamera() does.
     **/
    bool getAnchors(double frame,
                    ViewIdx view,
                    const std::vector<GeoPinEntry>& pins,
                    std::vector<std::optional<std::array<double, 3>>>* anchors,
                    std::string* errorMessage);

    /**
     * @brief Solves frame from the pins keyed there and keys the transform, or in Camera mode the
     * camera, at it, as one undo step. Pins whose primitive is gone are dropped from the table;
     * pins behind the camera are left out. Both are reported in *report, as is a focal length held
     * for want of pins; *report is empty when every pin was used and everything asked for was
     * solved. Waits for the solve: the buttons run theirs with startSolve() instead.
     **/
    bool solveFrame(double frame,
                    std::string* report,
                    std::string* errorMessage);

    /** @brief solveFrame() at every frame a pin is keyed at, in order, each starting from the last. */
    bool solveKeyedFrames(std::string* report,
                          std::string* errorMessage);

    /**
     * @brief Starts solveFrame() at frame, or solveKeyedFrames() when allKeyedFrames, without
     * waiting: the inputs are read and each frame solved on a worker thread, and each solved frame
     * is keyed on the main thread when it ends, under a cancellable progress dialog. The whole run
     * is one undo step, of the frames solved before a cancel. False, with *errorMessage set, when
     * it cannot start. Main thread.
     **/
    bool startSolve(double frame,
                    bool allKeyedFrames,
                    std::string* errorMessage);

    // Stops the solve startSolve() started; the frames already keyed stay keyed.
    void cancelSolve();

    bool isSolving() const;

    // As one undo step.
    void clearPins();

    /**
     * @brief Removes the keys at frame of the knobs the mode solves, and the pins' keys, as one
     * undo step.
     **/
    void removeKey(double frame);

    /**
     * @brief Camera mode: makes a USDCamera beside the node whose translate, rotate and, once
     * keyed, focal length are keyed at every frame the camera knobs are keyed at. The Camera
     * input's aperture, clipping and, while Focal Length has no keys, focal length are keyed at
     * every whole frame of the project range, or set when they do not vary, so it carries what
     * the output camera does. Fails, making nothing, with *errorMessage set when the camera knobs
     * have no keys, or the Camera input's camera cannot be read. *created gets the new node.
     **/
    bool exportCamera(NodePtr* created,
                      std::string* errorMessage);

    /**
     * @brief Geometry mode: makes a node beside this one that transforms the Source as this node
     * outputs it, its input on the Source input's node. Native geometry gets a GeoTransform, a USD
     * scene a USDEditTransform in Append mode matching Prim Path. Translate, Rotate, Scale, Uniform
     * Scale and Pivot are copied with their animation, keys and interpolation as they are, and
     * set as constants where they have none; the rotate order is copied too. Fails, making
     * nothing, with *errorMessage set outside Geometry mode, without a Source, or with a scene and
     * no Prim Path. An expression or link is not carried: its value at the current frame is copied.
     * *created gets the new node.
     **/
    bool exportTransform(NodePtr* created,
                         std::string* errorMessage);

    /** @brief What the last solve reported, shown as the node's warning until the next one. */
    std::string getSolveReport() const;
    void setSolveReport(const std::string& report);

    /**
     * @brief Reads what a session placing pins at frame needs, for mode, with cameraParams in
     * place of the Camera input's camera in Camera mode. Fails with *errorMessage set when there
     * is no camera or no surface to pin. Evaluates the inputs and reads no knob that a solve
     * keys: off the main thread, with mode and cameraParams read on it.
     **/
    bool getSetup(double frame,
                  ViewIdx view,
                  GeoPinModeEnum mode,
                  const GeoPinCameraParams& cameraParams,
                  GeoPinSetup* setup,
                  std::string* errorMessage);

    // getSetup() with the mode and camera knobs as they are at frame.
    bool getSetup(double frame,
                  ViewIdx view,
                  GeoPinSetup* setup,
                  std::string* errorMessage);

    /**
     * @brief The edges of the polygons of surface that pins can sit on, each once, to draw it
     * as wireframe. Any thread.
     **/
    static GeoPinWire wireOf(const GeoDetail& surface);

    /**
     * @brief Millimetres per camera unit, a tenth of a scene unit: Focal Length is in millimetres,
     * as USDCamera's is, while solves and the output camera are in camera units.
     **/
    double getMillimetresPerCameraUnit() const;

    bool getSolveScale() const;
    bool getSolveFocalLength() const;

    /** @brief The pose the transform knobs hold in params, where a solve starts from. */
    static GeoPinPose poseOf(const GeoTransformParams& params);

    /** @brief Where pin is anchored in the pose's local space; nullopt when its primitive is gone. */
    static std::optional<std::array<double, 3>> anchorOf(const GeoDetail& surface,
                                                         const GeoTransformParams& params,
                                                         const GeoPinEntry& pin);

    /**
     * @brief The point of the surface, posed by params, that the ray through pixel of the plate
     * meets first, as a primitive and its uv. False when the ray misses every polygon.
     **/
    static bool pickSurface(const GeoPinSetup& setup,
                            const GeoTransformParams& params,
                            const std::array<double, 2>& pixel,
                            GeoIndex* primitive,
                            std::array<double, 2>* uv);

    /**
     * @brief Solves setup's frame from the pins keyed there, starting from params and setup's
     * camera: the pose in Geometry mode, the camera in Camera mode, where solveScale does not
     * apply and solveFocal asks for the focal length too. *solvedIds gets the id of each pin of
     * the result's pins, *goneIds those of pins whose primitive is gone. Reads no knob: safe off
     * the main thread.
     **/
    static GeoPinSolveResult solvePins(const GeoPinSetup& setup,
                                       const GeoTransformParams& params,
                                       bool solveScale,
                                       bool solveFocal,
                                       const std::vector<GeoPinEntry>& pins,
                                       const std::atomic<bool>* abort,
                                       std::vector<int>* solvedIds,
                                       std::vector<int>* goneIds);

    /** @brief Keys pose at frame on the transform knobs, as params decompose it. */
    bool applyPose(double frame,
                   const GeoTransformParams& params,
                   const GeoPinPose& pose,
                   bool solveScale);

    /**
     * @brief Keys the camera result solved at frame on the camera knobs, its focal length only when
     * it was solved. toWorld takes the solve space to world space, as GeoPinSetup's does.
     **/
    bool applyCamera(double frame,
                     const GeoMatrix4& toWorld,
                     const GeoPinSolveResult& result);

    GeoPinEditState getEditState(double frame) const;
    void setEditState(double frame,
                      const GeoPinEditState& state);

    /** @brief Records the edit since before, taken at frames, as one undo step; none if nothing changed. */
    void pushEdit(const std::vector<double>& frames,
                  const std::vector<GeoPinEditState>& before,
                  const std::string& text);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual DataKindEnum resolveOutputDataKind(bool* isAmbiguous) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool inputParticipatesInDataKindPropagation(int inputNb) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool canRefuseInputKinds() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool inputRefusesDataKind(int inputNb,
                                      DataKindEnum kind,
                                      std::string* reason) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    // Output is only ever geometry or a scene: an image render, reached when an image feeds
    // Source, fails rather than handing on pixels it never wrote.
    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    struct Surface;
    bool readSurface(double frame,
                     ViewIdx view,
                     Surface* surface,
                     std::string* errorMessage);
    bool readInputCamera(double frame,
                         ViewIdx view,
                         GeoPinCamera* camera,
                         std::string* errorMessage,
                         std::array<double, 2>* clippingRange);

    bool readCamera(double frame,
                    ViewIdx view,
                    const Surface& surface,
                    GeoPinCamera* camera,
                    std::string* errorMessage,
                    std::array<double, 2>* clippingRange = nullptr);
    struct FrameSolve;
    struct SolveJob;
    std::set<double> keyedFrames(const std::vector<GeoPinEntry>& pins) const;
    std::vector<GeoPinEditState> getEditStates(const std::vector<double>& frames) const;
    // Reads the inputs and solves: safe off the main thread.
    FrameSolve computeFrame(double frame,
                            GeoPinModeEnum mode,
                            const GeoTransformParams& params,
                            const GeoPinCameraParams& cameraParams,
                            bool solveScale,
                            bool solveFocal,
                            const std::vector<GeoPinEntry>& pins,
                            const std::atomic<bool>* abort);
    bool applyFrameSolve(const FrameSolve& solve,
                         std::vector<GeoPinEntry>* pins,
                         std::vector<std::string>* notes,
                         std::string* errorMessage);
    bool solveFrameNoReport(double frame,
                            std::vector<GeoPinEntry>* pins,
                            std::vector<std::string>* notes,
                            std::string* errorMessage);
    std::string finishSolve(const std::vector<double>& frames,
                            const std::vector<GeoPinEditState>& before,
                            const std::vector<GeoPinEntry>& pins,
                            std::size_t pinCount,
                            const std::vector<std::string>& notes,
                            const std::vector<std::string>& failures,
                            const std::string& undoText);
    void launchJobFrame();
    void onJobFrameSolved(const FrameSolve& solve);
    void endJob();
    void showMessages();
    std::string getOpName() const;
    void refreshModeKnobs();
    StatusEnum renderCameraScene(const SceneRenderActionArgs& args,
                                 ScenePayload* outputScene,
                                 std::string* errorMessage);

    KnobChoiceWPtr _mode;
    KnobStringWPtr _primPath;
    KnobStringWPtr _cameraPath;
    KnobBoolWPtr _solveScale;
    KnobStringWPtr _pins;
    KnobButtonWPtr _solveFrame;
    KnobButtonWPtr _solveKeyedFrames;
    KnobButtonWPtr _clearPins;
    KnobButtonWPtr _removeKey;
    KnobButtonWPtr _exportCamera;
    KnobButtonWPtr _exportTransform;
    KnobDoubleWPtr _translate;
    KnobDoubleWPtr _rotate;
    KnobDoubleWPtr _scale;
    KnobDoubleWPtr _uniformScale;
    KnobChoiceWPtr _rotateOrder;
    KnobDoubleWPtr _pivot;
    KnobStringWPtr _outputCameraPath;
    KnobBoolWPtr _solveFocalLength;
    KnobDoubleWPtr _cameraTranslate;
    KnobDoubleWPtr _cameraRotate;
    KnobChoiceWPtr _cameraRotateOrder;
    KnobDoubleWPtr _focalLength;

    mutable std::mutex _reportLock;
    std::string _solveReport;

    // Main thread only.
    std::unique_ptr<SolveJob> _job;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPin_h
