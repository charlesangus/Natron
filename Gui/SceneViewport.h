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

#ifndef NATRON_GUI_SCENEVIEWPORT_H
#define NATRON_GUI_SCENEVIEWPORT_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Global/GLIncludes.h" // must come before qopengl.h

#include <QtCore/QPoint>
#include <QtCore/QRect>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QVariant>
#include <QtWidgets/QWidget>

#include <OpenColorIO/OpenColorIO.h>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Scene/CameraExposure.h"
#include "Engine/Nodes/Scene/SceneDrawStates.h"
#include "Engine/RectI.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

#include "Gui/SceneHover.h"
#include "Gui/SceneUVView.h"
#include "Gui/StaleCueLook.h"

// Free of USD: the viewer tab includes it, and USD's headers need the full Python API. Everything
// that touches pxr lives in SceneViewport.cpp.

class QAction;
class QContextMenuEvent;
class QImage;
class QKeyEvent;
class QMenu;
class QMouseEvent;
class QOpenGLContext;
class QOpenGLContextGroup;
class QPaintDevice;
class QPainter;
class QResizeEvent;
class QWheelEvent;

NATRON_NAMESPACE_ENTER

class MtlxColour;
struct GeoUVSnapSettings;

namespace EngineLifecycle {
class TryWaiter;
}

class SceneStage;
class LiveTextureBuffer;
struct GeoNodeHandle;
struct GeoHandleKnobValue;
struct SceneDrawDelta;
struct SceneDrawChange;
class SceneDrawStates;
class SceneDrawTiming;
class SceneStageEditor;
struct SceneUVOverrides;
struct GeoDisplayOptions;
struct GeoVisualiserPaint;
struct GeoLabelPaint;
class UndoHistory;
class SceneTransformTarget;
struct SceneTransformDrag;
namespace SceneTransform {
struct Change;
}

/**
 * @brief The overlays of 2D nodes on the surfaces their images are projected or textured onto, in
 * world space, as the viewer draws them over the scene. Parts away from the surface nearest the
 * projector come with their alpha already faint.
 **/
struct SceneSurfaceOverlays {
    struct Line {
        // x, y and z of each vertex.
        std::vector<double> points;
        float color[4] = { 1.f, 1.f, 1.f, 1.f };
        float width = 1.f;
    };
    // A point, handle or text anchor, drawn screen-sized at its point.
    struct Mark {
        double point[3] = { 0., 0., 0. };
        float color[4] = { 1.f, 1.f, 1.f, 1.f };
        float size = 5.f;
        bool handle = false;
    };
    std::vector<Line> lines;
    std::vector<Mark> marks;
    // Whether some of the overlays are still being mapped, and not shown yet.
    bool pending = false;
};

/**
 * @brief A pen event for the overlays on surfaces, offered before the transform handles get it. x
 * and y are in device pixels of the width x height view drawn with viewProjection, row vectors.
 **/
struct SceneOverlayPenEvent {
    enum KindEnum {
        eKindPress = 0,
        eKindMove,
        eKindRelease
    };
    KindEnum kind = eKindPress;
    double x = 0.;
    double y = 0.;
    int width = 0;
    int height = 0;
    double viewProjection[16];
    double timestamp = 0.;
};

/**
 * @brief A pick of the scene viewer as it was asked for: the pixel or rectangle, and a snapshot of
 * what the pick reads of the view at that moment (the camera's frustum, the render settings, the
 * guides and the camera looked through). SceneViewportRenderer::preparePick() and
 * preparePickComponents() take it on the thread that owns the view, so that pickPrepared() and
 * pickComponentsPrepared() can run later on the thread that owns the engine and still pick what
 * was under the pointer then, whatever the view became meanwhile. Copies share the snapshot.
 **/
struct ScenePickRequest {
    // The pixel picked, or the first corner of the rectangle a component pick covers, counted
    // from the top left of a width x height view.
    int x = 0;
    int y = 0;
    // The rectangle's other corner.
    int x1 = 0;
    int y1 = 0;
    int width = 0;
    int height = 0;
    GeoComponentEnum componentType = eGeoComponentObjects;
    // Whether a component pick takes only the component nearest the rectangle's centre.
    bool nearest = true;

    struct View;
    // Null when there is nothing to pick, as for an empty view.
    std::shared_ptr<const View> view;
};

/**
 * @brief Draws a scene with Storm (UsdImagingGLEngine on HgiGL) into a framebuffer of the GL
 * context current when its methods run, with a ground grid and an op's transform handles over it,
 * and picks prims at pixels.
 *
 * Another delegate, such as a path tracer, renders progressively in the background
 * (HydraRender::ProgressiveRender): each edit of the stage, the view or Max Samples restarts it, it
 * refines until it converges, reaches Max Samples or is paused, and render() draws its latest
 * frame, uploaded to a half-float texture and graded by the display transform as Storm's colour
 * is, under the grid and handles. Its lights follow the lighting mode, and a change of the mode
 * restarts it, while a change of the display transform only redraws its last frame.
 *
 * Owns one long-lived stage (SceneStage) for its whole life and syncs each new scene into it, so
 * an edit upstream reaches the engine as the stage's change notices, which it applies to the
 * changed prims alone. The engine is made
 * once per GL context, at the first render() in it, and must be released with releaseGL() in
 * that context: when the context goes away, when GPU memory is freed, and before this renderer is
 * destroyed; never because the scene or the chosen delegate changed.
 *
 * The stage and the engine are guarded by one lock, the viewer lock: syncScene() and the commit of
 * a payload load hold it exclusively while they edit the stage, as do render() and pick(), which
 * touch the engine. What only reads the stage shares it, with renderBackgroundFrame() among them,
 * so that a first render taking seconds keeps out edits and no reader.
 *
 * syncScene() and serviceStageLoads() may run on any thread, and the stage load requests are safe
 * from any. renderBackgroundFrame() runs in the GL context of render(), with no thread waiting for
 * it; it reads only what prepareBackgroundFrame() copied. Everything else is for one thread at a
 * time, normally the main thread; render() and pick() may run on another while that thread waits.
 * pickPrepared() and pickComponentsPrepared() read only their request and what render() owns, so
 * they may run on render()'s thread with no thread waiting.
 **/
class SceneViewportRenderer {
public:
    enum DrawModeEnum {
        eDrawModeUnshaded = 0, // the prims' display colours, no lighting
        eDrawModeShaded, // lit by the lighting mode's lights
        eDrawModeWireframe
    };

    // What lights the shaded mode: the stage's own lights when it has any, else a light at the
    // camera (auto); always the stage's lights, dark when it has none (scene); or always the
    // light at the camera (headlight). Scene until set; the viewer sets it from the Viewer 3D
    // Lighting preference.
    enum LightingModeEnum {
        eLightingModeAuto = 0,
        eLightingModeScene,
        eLightingModeHeadlight
    };

    // How the free camera looks at its pivot: in perspective, or orthographic along an axis of
    // the stage. Front looks along -Z on a Y-up stage and along +Y on a Z-up one, Right along -X,
    // and Top down the up axis. Orthographic looks along the perspective view's angles, as an
    // orthographic camera looked through does, and stays orthographic when tumbled.
    enum ViewModeEnum {
        eViewModePerspective = 0,
        eViewModeFront,
        eViewModeBack,
        eViewModeRight,
        eViewModeLeft,
        eViewModeTop,
        eViewModeBottom,
        eViewModeOrthographic
    };

    // The camera that is not a prim of the stage: it orbits pivot at distance, azimuth and
    // elevation in degrees about the stage's up axis, with a vertical field of view of fovY degrees.
    // An orthographic view shows the height the perspective one shows at the pivot.
    struct FreeCamera {
        double pivot[3] = { 0., 0., 0. };
        double distance = 10.;
        double azimuth = 0.;
        double elevation = 0.;
        double fovY = 45.;
        ViewModeEnum viewMode = eViewModePerspective;
    };

    // The free camera's near and far clip distances, from its eye. Automatic ones follow the
    // camera's distance to its pivot.
    struct ClipPlanes {
        bool automatic = true;
        double nearClip = 0.1;
        double farClip = 10000.;
    };

    // Where a camera is and what it sees, as Gf (row-vector) matrices in row-major order: its
    // camera-to-world and its parent's local-to-world transforms, the height of its view at unit
    // depth (perspective) or in scene units (orthographic), its width over its height, its clip
    // distances, the depth ahead of it that navigation turns about, and the depth at which viewer
    // markers are sized in pixels. That last depth never comes from the scene's bounds, so
    // markers keep their size as geometry grows: it is the free camera's distance, or a stage
    // camera's focus distance (the free camera's distance when none is authored).
    struct CameraPose {
        double cameraToWorld[16];
        double parentToWorld[16];
        double viewHeight = 1.;
        double aspect = 1.;
        bool orthographic = false;
        double nearClip = 0.1;
        double farClip = 10000.;
        double pivotDepth = 1.;
        double markerDepth = 1.;
    };

    SceneViewportRenderer();

    ~SceneViewportRenderer();

    enum RenderStatusEnum {
        eRenderStatusDone = 0, // the image is final
        eRenderStatusRefining, // Storm has not converged; another render would refine the image
        eRenderStatusBusy, // a sync holds the viewer lock: nothing was drawn
        eRenderStatusWaiting // a background render refines the image and calls the refine listener when it has more
    };

    // The progressive render of a delegate other than Storm.
    struct RefineStatus {
        // A delegate other than Storm is chosen and its engine is rendering, or has rendered.
        bool active = false;
        bool stopped = false;
        bool converged = false;
        // The samples per pixel rendered, -1 if the delegate reports none, and the cap.
        int samples = -1;
        int maxSamples = 0;
        // The renders started and the frames published since the delegate was chosen.
        U64 restarts = 0;
        U64 frames = 0;
        // The samples per pixel of the frame drawn last, -1 if unknown or none was.
        int drawnSamples = -1;
        // Whether the lighting mode asked the delegate for the headlight, and whether it lights
        // with one: a delegate that cannot renders the stage's lights instead.
        bool headlightAsked = false;
        bool headlight = false;
        // What the delegate could not take of the scene as of its last pass, empty if nothing.
        QString warning;
    };

    /**
     * @brief Syncs the renderer's stage to payload, under the viewer lock, on the calling thread.
     * Shows nothing for an empty payload. Returns false with *error set if USD is unusable.
     * MT-safe; does not move the camera. serial, when not 0, is the request the payload answers:
     * a request later than clearTransformPreviewAfter()'s clears the drag preview in the same
     * step, so the preview gives way to the scene that has the drag written.
     **/
    bool syncScene(const ScenePayload& payload, std::string* error, U64 serial = 0);

    // syncScene(), and shows the stage at frame from then on: a paint never sees one without the
    // other.
    bool syncScene(const ScenePayload& payload, double frame, double framesPerSecond, std::string* error, U64 serial = 0);

    /**
     * @brief Runs the stage editor's pending edits on the stage as last synced, without a payload:
     * what a change of the editor's own state, as a component pick is, needs. False if nothing
     * changed or the edits threw; on a throw *failed (if given) is set and the next paint takes the
     * message as a render's error. MT-safe, as syncScene() is.
     **/
    bool refreshStageEdits(bool* failed = nullptr);

    /**
     * @brief Shows payload at the project frame (a project running at framesPerSecond). The free
     * camera is framed on the scene the first time a scene is shown, and kept for later scenes.
     * Returns false with *error set if USD is unusable, and then shows nothing. Syncs on the
     * calling thread.
     **/
    bool setScene(const ScenePayload& payload, double frame, double framesPerSecond, std::string* error);

    // True when the stage editor would author something else at the frame.
    bool setFrame(double frame, double framesPerSecond);

    // Shows nothing. Keeps the stage and the engine for the next scene.
    void clearScene();

    bool hasScene() const;

    /**
     * @brief Calls read under the lock that keeps syncs and paints out of the stage, with the
     * stage shown, or null when no scene is. read must not call back into the renderer.
     **/
    void readStage(const std::function<void(const SceneStage* stage)>& read) const;

    // readStage() unless an edit holds the stage: then false, without waiting or calling read.
    bool tryReadStage(const std::function<void(const SceneStage* stage)>& read) const;

    /**
     * @brief Called, on the reader's thread, when a readStage() that kept out a try for the lock
     * to edit has ended. Readers announce nothing else, unlike syncs, loads and frames.
     **/
    void setReadEndedCallback(const std::function<void()>& callback);

    /**
     * @brief For tests: true takes the viewer lock exclusively on a thread of its own, as an edit
     * does, and returns once it is held; false lets it go without calling the read-ended callback,
     * as a holder that announces no end does. Main thread.
     **/
    void holdStageForTests(bool hold);

    /**
     * @brief Main thread: calls the read-ended callback, from a thread of its own, once the viewer
     * lock has been free to take exclusively since this call. For input a busy stage deferred,
     * whatever holds the lock and whether or not that holder announces its end.
     **/
    void wakeWhenStageFree();

    /**
     * @brief Before what the read-ended callback reaches is destroyed: waits out a wake under way,
     * and wakeWhenStageFree() does nothing after it. Lets a test's hold go first. Any thread, once
     * the main thread no longer calls wakeWhenStageFree().
     **/
    void stopWakingWhenStageFree();

    /**
     * @brief For tests: how many times wakeWhenStageFree()'s thread has taken the free lock and
     * gone on to call the read-ended callback.
     **/
    U64 getStageFreeWakeCount() const;

    /**
     * @brief Called, on any thread, when stage loads held back for a scene being torn down can
     * run. Cleared by the owner before it is destroyed.
     **/
    void setLoadsWakeCallback(const std::function<void()>& callback);

    /**
     * @brief The number of frames that wrote live paint into a Storm engine so far.
     **/
    quint64 getLivePatchUploadCount() const;

    /**
     * @brief Subscribes to live paint composed on the GPU, which the next frame writes into the
     * textures its Storm engine holds; arrived is called, from the painting thread, when some is
     * delivered. A null arrived unsubscribes. Called on the main thread only, as are the two below.
     **/
    void watchLivePaint(const std::function<void()>& arrived);
    // How live paint reaches this context's textures, as NATRON_VIEWER_HANDOFF names it; empty until
    // some has.
    QString getLivePaintRung() const;
    // Texture levels read back to the host to rebuild mip levels under live paint.
    quint64 getLivePatchReadbacks() const;
    // The live-texture identifiers the materials of this context's Storm engine recorded, as of its last frame. Any thread.
    quint64 getLiveIdentifierCount() const;
    // The live paint deliveries written so far: composed on the device, and in host memory.
    quint64 getLiveDeviceDeliveryCount() const;
    quint64 getLiveHostDeliveryCount() const;
    // Of those, the ones that carried a stroke's paint as it was drawn, as LivePaintGl counts them.
    quint64 getLiveStrokeDeliveryCount() const;
    // steady_clock nanoseconds when a stroke's last publish was last written here, or 0.
    quint64 getLiveLastDeliveryWrittenAtNs() const;
    // The LivePaintFeed::Delivery::finalSequence last written here and when, or 0.
    quint64 getLiveFinalSequence() const;
    quint64 getLiveFinalWrittenAtNs() const;
    // The deliveries written here that brought texels laid since the publish before them.
    quint64 getLiveLaidDeliveryCount() const;
    // The live paint deliveries that have arrived to be written here, written or not. Any thread.
    quint64 getLiveArrivalCount() const;
    // The texels host deliveries changed while LivePaintGl counts them, and when one last did, or 0.
    quint64 getLiveHostTexelsChanged() const;
    quint64 getLiveHostTexelsChangedAtNs() const;

    // The counters above that a frame carries, as of its render.
    struct LiveStamp {
        quint64 uploads = 0;
        quint64 deviceDeliveries = 0;
        quint64 hostDeliveries = 0;
        quint64 strokeDeliveries = 0;
        quint64 hostTexelsChanged = 0;
        quint64 finalSequence = 0;
        quint64 laidDeliveries = 0;
        // The greatest LivePaintFeed::Delivery::laidFromNs written here, or 0: the frame shows every
        // input the paint read before that steady_clock moment.
        quint64 laidFromNs = 0;
        // Every delivery up to this getLiveArrivalCount() had been written when the frame rendered.
        quint64 arrivalsTaken = 0;
    };
    LiveStamp getLiveStamp() const;

    // What a frame's renders took, as steady_clock nanoseconds since its epoch for startNs and endNs.
    struct FrameTimes {
        quint64 startNs = 0;
        quint64 endNs = 0;
        int passes = 0;
        // The textures streamed in and what that took, live paint deliveries left out.
        quint64 streamBytes = 0;
        quint64 streamNs = 0;
        // Writing the live paint deliveries, split as LivePaintGl::ConsumeTimes splits it.
        quint64 consumeNs = 0;
        quint64 deliveries = 0;
        quint64 chooseNs = 0;
        quint64 importNs = 0;
        quint64 waitNs = 0;
        quint64 writeNs = 0;
        quint64 mipsNs = 0;
        // LivePaintGl::warm() at a requestLivePaintWarm().
        quint64 warmNs = 0;
        // The Storm renders.
        quint64 executeNs = 0;
    };
    // The frames of the last 128 rendered that overlap [fromNs, toNs], oldest first. Any thread.
    std::vector<FrameTimes> getFrameTimes(quint64 fromNs, quint64 toNs) const;
    // The start of the last frame rendered, 0 before any. Any thread.
    quint64 getLastFrameStartNs() const;

    /**
     * @brief Has the next frame do what the first live paint delivery would do first (LivePaintGl::warm()),
     * so that a stroke about to start does not. isLivePaintWarm() is false until a frame has.
     **/
    void requestLivePaintWarm();
    bool isLivePaintWarm() const;

    // The shown stage's edit count, without the lock: 0 before the first sync.
    U64 getStageEditCount() const;

    // The serial of the last sync the stage took, counts and summary included: 0 before the first.
    U64 getStageSyncSerial() const;

    // The payload the shown stage was last synced to, as given to syncScene(); empty when nothing is shown. MT-safe.
    ScenePayload getSyncedPayload() const;

    // Whether the free camera has been framed on a scene, or placed, yet.
    bool isFramed() const;

    // How many engines this renderer has made: one per GL context it rendered in and delegate.
    U64 getEngineCount() const;

    // How many engines every renderer of the process has made.
    static U64 getEngineConstructionCount();

    // Adds the selection pass's scene index to those EngineLifecycle::registerAllSceneIndices()
    // registers.
    static void addSceneIndexRegistration();

    // Whether the renderer holds an engine, which the next render() makes when it does not.
    bool hasEngine() const;

    /**
     * @brief Whether the last render or pick that needed the engine went without one because
     * another thread was building or destroying an engine of its own: those return at once rather
     * than wait for it, leaving the target with the last frame. renderIfIdle() then returns
     * eRenderStatusBusy, render() and renderBackgroundFrame() false, and a pick no hit, busy set.
     * Try again later.
     **/
    bool isEngineDeferred() const;

    // How many builds of the engine in a row were deferred so; 0 once one is built or none is owed.
    U64 getEngineDeferrals() const;

    /**
     * @brief Whether the last paint or pick went without the process's StormGLSection, another
     * thread holding it: renderIfIdle() returned eRenderStatusBusy, a pick no hit with busy set,
     * renderRefinementIfIdle() left the draw changes for the next paint. Try again later.
     **/
    bool isStormSectionBusy() const;

    // Whether an engine let go of waits to be destroyed: see tryDestroyRetiredEngines().
    bool hasRetiredEngines() const;

    /**
     * @brief Destroys the engines let go of while another thread was building or destroying one,
     * unless the viewer lock, the StormGLSection or the engine lifecycle section is held: true
     * if none is left. Needs the context of render() current.
     **/
    bool tryDestroyRetiredEngines();

    /**
     * @brief Whether the shown stage, or a setting that decides Storm's shaders (draw mode, lighting,
     * purposes, display transform), changed since the engine last rendered, or there is no engine:
     * the render that follows does the Hydra work, however long that takes, rather than only
     * drawing, or a selection change has yet to be drawn. Main thread.
     **/
    bool needsBackgroundFrame() const;

    /**
     * @brief needsBackgroundFrame() less a selection change yet to be drawn: what a pick resolves
     * against is the same either way. Main thread.
     **/
    bool needsStageFrame() const;
    // Whether drawOverlays() is still copying a budget's boxes over several frames, each owing the next.
    bool isUploadingBudgetBoxes() const;

    /**
     * @brief Queues a draw state change for this renderer's engine; needsBackgroundFrame() holds
     * until a frame has taken it in. revealBatch 0 shows everything in one go, and kRevealPaced in
     * batches sized from the frames' cost. startedAt is when the change was asked for, for
     * drawTiming(). Main thread; takes no lock a frame or a sync holds.
     **/
    void postDrawDelta(const SceneDrawDelta& delta,
                       std::size_t revealBatch,
                       std::chrono::steady_clock::time_point startedAt = std::chrono::steady_clock::time_point());

    /**
     * @brief How a render thread job that finds the viewer lock taken waits for it, so that the
     * thread goes on looking after what it owes the view meanwhile. begin is called once, pause
     * between tries without the lock, and claim once it is taken: false lets it go and pauses
     * again. Without pause and claim, the job blocks on the lock.
     **/
    struct StageLockWait {
        std::function<void()> begin;
        std::function<void()> pause;
        std::function<bool()> claim;
    };

    /** @brief Render thread. Sends what postDrawDelta() queued to the engine's filter. */
    void applyPendingDrawDeltas(const StageLockWait& wait = StageLockWait());

    /**
     * @brief Takes in one change of the viewer's draw states: posts its delta as postDrawDelta()
     * does, drops the stage's queued loads at the change's cancelled paths and asks the stage for
     * its loads, which serviceStageLoads() then takes. Never edits the stage. True if a delta was
     * posted, for applyPendingDrawDeltas() to send. Main thread.
     **/
    bool postDrawChange(const SceneDrawChange& change, std::size_t revealBatch);

    static constexpr std::size_t kRevealPaced = static_cast<std::size_t>(-1);

    bool isDrawRevealing() const;

    /**
     * @brief Whether Storm's geometry is still coming into Hydra: a batch a presented image, sized
     * to keep a frame within the fill budget, nearest first by the stand-in's rows, none while the
     * camera moves. noteDrawRevealPresented() lets the next batch go. Any thread.
     **/
    bool isDrawFilling() const;

    // Each fill batch admits this many prims; 0, the default, sizes it from the frames' cost. Any thread.
    void setDrawFillBatch(std::size_t prims);

    // The share of the prims Hydra has been given that have come in, 1 with none to come. Any thread.
    double getFillProgress() const;

    // No prim and no texture still to come in. Any thread.
    bool isFillComplete() const;

    // The passes the last Storm frame ran, and whether the fill was complete when it began. Any thread.
    int getLastFramePasses() const;
    bool wasFillCompleteAtLastFrameStart() const;
    // The frame the stage editor's geometry was evaluated at that the last renderBackgroundFrame()
    // drew, and when it was put on the stage (steady clock, ns); false when it drew none. Render
    // thread.
    bool getLastFrameStagedFrame(int* frame, quint64* stagedAtNs) const;

    /** @brief The image of the last reveal step is on screen, so the next step may go. */
    void noteDrawRevealPresented();

    /**
     * @brief Whether renders leave the stage out, drawing the background and overlays only, so that
     * no frame shows prims before the policy that applies to them. Main thread.
     **/
    void setStageHeld(bool held);
    bool isStageHeld() const;

    /**
     * @brief How long a reveal still waits for the camera, in milliseconds: none goes out while the
     * user moves it, so the frames it asks for come at the scene's own cost. Main thread.
     **/
    int getRevealYieldMs() const;

    struct DrawFilterStats {
        bool filterBound = false;
        bool revealing = false;
        // The batch the next paced reveal step shows, and the frame cost the pacer has fitted.
        unsigned long long revealBatch = 0;
        double revealFixedMs = 0.;
        double revealPerPrimUs = 0.;
        unsigned long long revealSteps = 0;
        double lastApplyMs = 0.;
        std::size_t ruleCount = 0;
        unsigned long long posted = 0;
        unsigned long long absorbed = 0;
        unsigned long long inputAdded = 0;
        unsigned long long inputRemoved = 0;
        unsigned long long inputDirtied = 0;
        unsigned long long hiddenSent = 0;
        unsigned long long shownSent = 0;
        // Of hiddenSent and shownSent, those sent as a visibility change.
        unsigned long long visibilitySent = 0;
        unsigned long long heldInvisible = 0;
        // Native instances turned off in their instancer's mask.
        unsigned long long maskedInstances = 0;
        // The display override notices the filter sent: prims gaining and losing one, and those
        // dirtied at displayColor and at materialBindings.
        unsigned long long overrideAdded = 0;
        unsigned long long overrideRemoved = 0;
        unsigned long long displayColorDirtied = 0;
        unsigned long long materialBindingsDirtied = 0;
        long long lastInputAddedEpochMs = 0;
        unsigned long long stageEdits = 0;
        unsigned long long stageLoadEdits = 0;
        unsigned long long absorbedLoadEdits = 0;
        unsigned long long stageNotices = 0;
        unsigned long long resyncedPaths = 0;
        unsigned long long infoOnlyPaths = 0;
    };
    DrawFilterStats getDrawFilterStats() const;

    /**
     * @brief Display overrides the stretch heat map colours meshes with, which win over the stage
     * editor's at the paths they share; null shows the editor's alone again. Never reaches a
     * layer or a render. Any thread.
     **/
    void setStretchOverrides(const std::shared_ptr<const SceneUVOverrides>& overrides);
    /**
     * @brief Display overrides the uv checker shades meshes with, which win over the stage
     * editor's and give way to the stretch heat map's at the paths they share; null takes them
     * away. Never reaches a layer or a render. Any thread.
     **/
    void setCheckerOverrides(const std::shared_ptr<const SceneUVOverrides>& overrides);

    // The gprims the display overrides colour in the draw that shows the view, by path.
    std::vector<std::string> getShownOverridePaths() const;
    std::size_t getShownOverrideCount() const;

    /**
     * @brief The displayColor that draw is given at @p element of the gprim at @p primPath, and
     * its interpolation; false when the gprim has no override or the element is past its end.
     **/
    bool getShownOverrideColour(const std::string& primPath,
                                std::size_t element,
                                std::array<float, 3>* colour,
                                std::string* interpolation) const;

    // The boxes and the markers of boxed rows the last frame drew.
    int getDrawnBoxCount() const;
    int getDrawnMarkerCount() const;

    // A box or marker the last render drew: its row, kind (box, unloaded, marker or pending),
    // whether it holds a selected prim, its projected centre and the screen rectangle of its
    // corners, in pixels counted from the top left, for scripts to aim at.
    struct DrawnBox {
        std::string path;
        std::string kind;
        bool highlighted = false;
        double x = 0.;
        double y = 0.;
        double left = 0.;
        double top = 0.;
        double right = 0.;
        double bottom = 0.;
    };

    // Off by default: building the records costs nine projections per box.
    void setRecordDrawnBoxes(bool record);

    const std::vector<DrawnBox>& getDrawnBoxes() const;

    // Null unless NATRON_DRAW_STATE_TIMING is 1.
    SceneDrawTiming* drawTiming() const;

    /**
     * @brief Copies what renderBackgroundFrame() needs for a width x height frame. False when no
     * such frame is needed, or a sync holds the viewer lock; the sync's end is the time to retry.
     * A frame is needed when needsBackgroundFrame() holds, or when the view (camera, size, render
     * params, background or display transform) is not that of the last frame prepared; *viewOnly
     * tells the latter alone. Not to be called while a background frame runs. Main thread.
     **/
    bool prepareBackgroundFrame(int width, int height, bool* viewOnly = nullptr);

    /**
     * @brief The last frame prepared did not leave a finished image, and the next
     * prepareBackgroundFrame() prepares another even for the same view. Main thread.
     **/
    void forgetBackgroundView();

    /**
     * @brief Whether the frame prepared last only grades the engine's last render again and draws
     * the selection over it, rendering no pass, as when only the selection changed since that
     * render. Main thread.
     **/
    bool isBackgroundFrameTintOnly() const;

    /**
     * @brief Makes the engine if needed and renders the prepared frame into fbo, without overlays.
     * If the next render() is of the same view into the same fbo with nothing changed, it keeps this
     * image and only draws the overlays. Needs the context of render() current. Renders up to a
     * few passes, and after the first ends early for stopBackgroundFrame() or a thread waiting to
     * edit the stage; then it keeps nothing for render() to reuse. True if it rendered a pass;
     * *finished, if given, tells whether the image converged. Waits for the viewer lock through wait.
     **/
    bool renderBackgroundFrame(unsigned int fbo, bool* finished = nullptr, const StageLockWait& wait = StageLockWait());

    /**
     * @brief The budget and the loads it held back as the engine last rendered: what the budget
     * boxes and held boxes over that render stand for, whatever is applied by the time it is shown.
     * Defined in the source. Null before the first render. The thread holding the engine, after
     * renderBackgroundFrame().
     **/
    struct BudgetBoxesStamp;
    std::shared_ptr<const BudgetBoxesStamp> getRenderedBudgetBoxes() const;

    /**
     * @brief Draws the overlays (grid, boxes, guides, transform handles) into fbo of the current
     * context, width x height, with the current camera, over an image already there and
     * depth-tested against the depth buffer fbo has. Main thread, in any context sharing the one of
     * render(), for frames rendered elsewhere: it never waits for the viewer lock, and when a sync
     * holds it draws what it last read of the stage. The GL objects it makes belong to that context
     * and go with releaseOverlayGL(). Leaves the GL state as it found it. frameBoxes, from
     * getRenderedBudgetBoxes() as the frame under the overlays rendered, gives the budget boxes and
     * held boxes drawn; without it they are those applied now.
     **/
    void drawOverlays(unsigned int fbo, int width, int height, bool standIn = false,
                      const std::shared_ptr<const BudgetBoxesStamp>& frameBoxes = std::shared_ptr<const BudgetBoxesStamp>());

    /**
     * @brief Whether drawOverlays() keeps a stand-in for the scene ready: one box per model prim
     * with byModel, see SceneDrawBoxes::standInRows(). The boxes are measured on a thread of their
     * own only while enabled. drawOverlays() with standIn draws them first, as wireframe, for a view
     * cleared beforehand. Main thread.
     **/
    void setStandIn(bool enabled, bool byModel);

    /**
     * @brief Whether drawOverlays() draws, over a frame of the fill, the stand-in's boxes of the rows
     * whose prims are still to come in, and what a fill frame is paced to. Main thread.
     **/
    void setFill(bool boxesShown, double budgetMs);

    // The stand-in boxes and markers the last drawOverlays() drew. Any thread.
    int getStandInBoxCount() const;

    // Whether the stand-in's boxes answer the stage, rules and time it was last given. Any thread.
    bool isStandInListComplete() const;

    // Frees what drawOverlays() made, in its context. Main thread.
    void releaseOverlayGL();

    /**
     * @brief Ends the background frame running, or the one prepared, after its current pass, and
     * never before its first: what it drew is taken in as for a full frame. Any thread.
     **/
    void stopBackgroundFrame();

    /**
     * @brief Ends the background frame running, or the one prepared, before its next pass, the
     * first included, and then it takes nothing in. Any thread.
     **/
    void cancelBackgroundFrame();

    /**
     * @brief Whether the prepared frame has been stopped or cancelled since it was prepared, or a
     * thread waits to edit the stage. The thread holding the engine; reads atomics only.
     **/
    bool isBackgroundFrameCalledOff() const;

    /**
     * @brief Passes load requests on to the stage, which takes them when serviceStageLoads() next
     * runs. Before the first sync has made the stage they wait, in order, for it to; the cancels
     * drop them alike. See SceneStage::requestLoad().
     **/
    void requestStageLoad(const std::vector<std::string>& paths,
                          bool withDescendants,
                          const std::vector<std::string>& excluded = std::vector<std::string>());

    void requestStageUnload(const std::vector<std::string>& paths);

    /**
     * @brief SceneStage::requestLoadToKind() or requestUnloadBelowKind() on the stage. False, asking
     * nothing, before the first sync has made the stage: a walk to a kind needs one to walk.
     **/
    bool requestStageLoadToKind(const std::vector<std::string>& roots, const std::string& kind);

    bool requestStageUnloadBelowKind(const std::vector<std::string>& roots, const std::string& kind);

    void cancelStageLoads();

    // Drops the load requests at paths that no batch has taken yet.
    void cancelStageLoads(const std::vector<std::string>& paths);

    bool hasPendingStageLoads() const;

    enum LoadHoldEnum {
        eLoadHoldNone,
        eLoadHoldBudget,
        eLoadHoldMemory
    };

    /**
     * @brief The faces loaded past which the stage holds the chunks a load with descendants still
     * asks for, 0 for no limit. A new limit makes the held chunks pending again. Returns whether
     * the limit is new. Any thread.
     **/
    bool setLoadFaceLimit(U64 faces);

    // Ends a load chunk's wait for the budget, for good, as the view closes. Any thread.
    void stopLoadPacing();

    // Why chunks are held, eLoadHoldNone while none is. Any thread.
    LoadHoldEnum getStageLoadHold() const;

    // The faces the committed loads brought in, as countCommittedStageLoads() last counted them.
    U64 getLoadedFaces() const;

    /**
     * @brief Counts the faces the loads committed since the last call brought in, one load at a
     * time under the lock shared, and forgets those of the unloaded. The load thread.
     **/
    void countCommittedStageLoads(const std::function<bool()>& cancelled);

    // Whether a load request waits, before the stage exists too, or a batch is being serviced.
    bool hasOutstandingStageLoads() const;

    /**
     * @brief Services the pending requests, opening their files with the viewer lock released.
     * Returns, committing nothing, once cancelled() turns true. See SceneStage::serviceLoads().
     **/
    bool serviceStageLoads(const std::function<bool()>& cancelled = std::function<bool()>());

    /**
     * @brief The scene as evaluated with a load set: evaluate sets *payload to the viewed node's
     * output with nodes' patterns matched on that set, and *reach to where those patterns reach,
     * returning false when it cannot. committed is told each load set the stage commits, under
     * the viewer lock in the same step, and whether the scene must be evaluated again for it.
     **/
    typedef std::function<bool(const SceneLoadSetPtr& loadSet, ScenePayload* payload, SceneLoadReachPtr* reach)> LoadSetEvaluator;
    typedef std::function<void(const SceneLoadSetPtr& loadSet, bool reevaluate)> LoadSetCommitted;

    /**
     * @brief Has serviceStageLoads() evaluate the scene for the load set a batch makes, once its
     * files are open, when the patterns of the scene on the stage reach what the batch loads or
     * unloads, and sync that scene in the same commit as the loads, so that a prim a node
     * deactivates by pattern never shows while its payload comes in. A batch no pattern reaches
     * evaluates nothing, as a load is no edit of the scene. committed is told to evaluate again
     * when the stage's scene still matched on another set once the batch commits: its evaluation
     * failed, it has live textures, which the worker renders first, or a sync came meanwhile. It
     * is also told when a sync is dropped as evaluated for a set its patterns no longer match.
     * Any thread.
     **/
    void setLoadSetEvaluator(const LoadSetEvaluator& evaluate,
                             const LoadSetCommitted& committed);

    // The hash of the load set the stage last committed (SceneLoadSet::getHash()).
    U64 getCommittedLoadSetHash() const;

    /**
     * @brief The load set the payload of the next syncScene() was evaluated for and the reach of
     * the patterns it matched, a null reach for none in particular. A payload whose patterns
     * reach what changed between that set and the stage's is stale, the committed callback is
     * told to evaluate it again, and that sync changes nothing.
     **/
    void setSyncEvaluatedFor(const SceneLoadSetPtr& loadSet,
                             const SceneLoadReachPtr& reach);

    // How many load commits edited the stage, and how long the last batch held the viewer lock.
    U64 getStageLoadEditCount() const;

    double getLastStageLoadHoldMs() const;

    /**
     * @brief How long the main thread has waited, in total and at most at once, in milliseconds:
     * for the viewer lock where it takes it without a try, and for the render thread, which the
     * viewport adds with addMainThreadWait(). Main thread.
     **/
    double getMainThreadWaitMs() const;

    double getMainThreadWaitMaxMs() const;

    void addMainThreadWait(double ms);

    // The prims whose last load failed, each with why.
    std::vector<std::pair<std::string, std::string>> getStageLoadFailures() const;

    /**
     * @brief The stage's payload load rules as its last load commit left them, kept while no scene
     * is shown, the root's left out when it loads nothing. False before the first sync has made
     * the stage. Any thread; never waits on the stage lock.
     **/
    bool getStageLoadRules(SceneLoadRules* rules) const;

    // The stage timecode shown, the project frame mapped by seconds.
    double getTimeCode() const;

    // Whether the shown stage's up axis is Z rather than Y.
    bool isUpAxisZ() const;

    void setDrawMode(DrawModeEnum mode);

    DrawModeEnum getDrawMode() const;

    // How what Storm draws reaches the screen: the display, view and look of config, from
    // colorSpace, as the 2D viewer shows images, with its gain multiplied in before them and its
    // gamma applied after. Gain and gamma act on what was rendered, not on the background.
    struct DisplayTransform {
        OCIO_NAMESPACE::ConstConfigRcPtr config;
        std::string colorSpace;
        std::string display;
        std::string view;
        // Empty for the view's own looks.
        std::string look;
        double gain = 1.;
        double gamma = 1.;
        // Multiplies the exposure of the camera looked through in with the gain.
        bool applyCameraExposure = true;
    };

    /**
     * @brief Applies transform from the next render() on. Without a config, or when the config
     * cannot build the transform, the sRGB encoding is applied instead, still with the gain and
     * gamma. A change of gain or gamma alone only redraws.
     **/
    void setDisplayTransform(const DisplayTransform& transform);

    // Whether render() goes through OpenColorIO rather than the sRGB encoding.
    bool isUsingOpenColorIO() const;

    // The processor render() applies, built once per change of config, colour space, display, view
    // or look; null when the sRGB encoding is applied instead.
    OCIO_NAMESPACE::ConstProcessorRcPtr getDisplayProcessor() const;

    /**
     * @brief An image drawn behind the scene while looking through a camera: format fills the
     * camera's film window across, its pixels pixelAspect wide, and buffer holds window, rows
     * bottom-up, unpremultiplied. Graded as rendered pixels are, with the viewer's gain but not the
     * camera's exposure, and put over the background by its alpha at opacity; with hasAlpha false,
     * for a source image without an alpha channel, every pixel covers fully at opacity.
     **/
    struct PlateImage {
        std::shared_ptr<const LiveTextureBuffer> buffer;
        RectI format;
        RectI window;
        double pixelAspect = 1.;
        double opacity = 1.;
        bool hasAlpha = true;
    };

    // From the next render() on; an empty buffer draws no plate.
    void setPlate(const PlateImage& plate);

    // The ground grid, drawn over the scene by default.
    void setShowGrid(bool show);

    bool getShowGrid() const;

    // The camera and light guides, drawn over the scene by default. The camera looked through
    // has none.
    void setShowGuides(bool show);

    bool getShowGuides() const;

    // How long camera frustums reach and how big light icons are, in scene units: 1 until set.
    void setGuideSize(double size);

    double getGuideSize() const;

    // Whether prims of the proxy, render and guide purposes are drawn: only proxy by default.
    void setShowProxy(bool show);

    bool getShowProxy() const;

    void setShowRender(bool show);

    bool getShowRender() const;

    void setShowGuidePurpose(bool show);

    bool getShowGuidePurpose() const;

    // Whether guide prims are drawn: the view's own setting, or the stage editor asking for them.
    bool drawsGuidePurpose() const;

    void setLightingMode(LightingModeEnum mode);

    LightingModeEnum getLightingMode() const;

    // Whether the last render lit the shaded mode with the stage's lights rather than the headlight.
    bool isSceneLit() const;

    // A guide the last render drew, its kind's script name and a pixel on it, counted from the top
    // left, for scripts to aim at.
    struct DrawnGuide {
        std::string path;
        std::string kind;
        double x = 0.;
        double y = 0.;
    };

    // Off by default: building the records costs a projection per guide segment.
    void setRecordDrawnGuides(bool record);

    const std::vector<DrawnGuide>& getDrawnGuides() const;

    void setFreeCamera(const FreeCamera& camera);

    const FreeCamera& getFreeCamera() const;

    // Looks through the free camera in mode. An orthographic mode faces its axis; perspective
    // keeps the current angles.
    void setViewMode(ViewModeEnum mode);

    ViewModeEnum getViewMode() const;

    void setClipPlanes(const ClipPlanes& planes);

    const ClipPlanes& getClipPlanes() const;

    // The near and far distances the free camera draws with.
    void getFreeCameraClipRange(double* nearClip, double* farClip) const;

    /**
     * @brief What a width x height view shows: through the camera looked through, or through the
     * free camera, whose pivotDepth is its distance. For a stage camera, cameraToWorld is the
     * prim's own transform (with any scale), parentToWorld its parent's, and pivotDepth the depth
     * ahead of it of the scene's centre, as computeFrameBounds() last found it. False only for a
     * stage camera that cannot be read.
     **/
    bool getViewPose(int width, int height, CameraPose* pose, bool* busy = nullptr) const;

    // The free camera's camera-to-world (a Gf row-major matrix), before an orthographic view
    // backs its eye off, on a stage whose up axis is Z when zUp is set, else Y.
    static void freeCameraToWorld(const FreeCamera& camera, bool zUp, double cameraToWorld[16]);

    /**
     * @brief The free camera that sees what pose sees, turning about the point pivotDepth ahead
     * of it. It has no roll or film-back offset, so a rolled pose loses its roll and an offset
     * one its offset. Its elevation is held within the free camera's limits; looking straight up
     * or down, its heading comes from the pose's up. An orthographic pose keeps orthographicFovY
     * as the field of view, which Perspective then uses, and sets the distance to match its
     * view height.
     **/
    static FreeCamera freeCameraFromPose(const CameraPose& pose, bool zUp, double orthographicFovY);

    /**
     * @brief Moves the free camera to the pose of the camera looked through, and stops looking
     * through that camera. Changes nothing and returns false when the stage is busy. A camera
     * that cannot be read leaves the free camera where it was.
     **/
    bool adoptLookThrough();

    // What a framing frames, worked out apart from moving the camera.
    struct FrameBounds {
        double min[3] = { 0., 0., 0. };
        double max[3] = { 0., 0., 0. };
        bool empty = true;
        bool selection = false;
    };

    /**
     * @brief The bounds of the prims at the paths in selection at timeCode, or of the scene when it
     * is empty. A stage walk, so any thread other than the one painting. Prims with no payload
     * loaded count by their extent hints, and no payload is read.
     **/
    FrameBounds computeFrameBounds(const std::vector<std::string>& selection, double timeCode) const;

    // Frames the free camera on bounds, and looks through it. Main thread.
    void applyFrameBounds(const FrameBounds& bounds);

    // The framing a view gets when its scene first has bounds: as applyFrameBounds, except that a
    // camera from outside the stage, picked before then, stays looked through. Main thread.
    void applyFirstFraming(const FrameBounds& bounds);

    // Frames the free camera on the bounds of the scene at the shown time, and looks through it.
    void frameScene();

    /**
     * @brief Frames the free camera on the union of the selected prims' bounds at the shown time,
     * and looks through it. A prim without extent counts as its world origin, and a selection
     * without extent is framed with a radius of one unit. Frames the scene if nothing is selected.
     **/
    void frameSelection();

    // Turns the free camera by degrees, in perspective unless the view is Orthographic. Looking
    // through a camera, this and pan() and dolly() start from its pose.
    void tumble(double azimuthDegrees, double elevationDegrees);

    // Slides the free camera's pivot in the view plane by a pixel delta of a view height pixels high.
    void pan(double dxPixels, double dyPixels, int viewHeight);

    // Moves the free camera towards (factor < 1) or away from (factor > 1) its pivot.
    void dolly(double factor);

    // The paths of the stage's UsdGeomCamera prims, in stage order, as of the last sync or load.
    std::vector<std::string> getStageCameraPaths() const;

    /**
     * @brief The uv layouts of the stage's meshes at the current time, instances included, read
     * from the texcoord primvar sceneUVSourceAttribute() picks of @p chosen among those the meshes
     * have, while other sources offer @p otherNames. Meshes at or under @p skipUnder are left out.
     * When no change notice that could touch what @p previous read has come since, nor a new time
     * for values that vary with time, the read is marked unchanged and walks nothing. Takes the
     * viewer lock shared only to copy the arrays, so a heavy stage holds up syncs no longer than
     * reading them takes. Not for the main thread.
     **/
    SceneUVStageRead readUVMeshes(const std::string& chosen,
                                  const std::vector<std::string>& otherNames,
                                  const std::string& skipUnder,
                                  const SceneUVStageRead& previous) const;

    /**
     * @brief Looks through the UsdGeomCamera prim at path, or through the free camera if path is
     * empty or not a camera of the stage. Moving the free camera looks through it again.
     **/
    void setLookThroughCamera(const std::string& path);

    const std::string& getLookThroughCamera() const;

    /**
     * @brief True once, when the camera looked through was in the stage and no longer is. Clears the
     * look-through then, so the view is the free camera again. A path never seen in the stage is
     * left alone: its payload may not have loaded yet.
     **/
    bool dropMissingLookThroughCamera();

    /**
     * @brief Draws the camera looked through from cameraToWorld (a Gf row-major matrix) in place of
     * its prim's transform, until clearLookThroughTransform() or another camera is looked through.
     * Lets a move of the camera show at once, before its edit reaches the stage.
     **/
    void setLookThroughTransform(const double cameraToWorld[16]);

    void clearLookThroughTransform();

    // Whether the camera looked through is drawn from setLookThroughTransform().
    bool hasLookThroughTransform() const;

    // A pinhole camera the stage need not hold, in the units UsdGeomCamera uses.
    struct ExternalCamera {
        // A Gf row-major matrix.
        double cameraToWorld[16] = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
        double focalLength = 50.;
        double horizontalAperture = 20.955;
        double verticalAperture = 15.2908;
        double horizontalApertureOffset = 0.;
        double verticalApertureOffset = 0.;
        double nearClip = 1.;
        double farClip = 1e6;
    };

    /**
     * @brief Looks through camera, named label, as through a camera prim of the stage. Looking
     * through anything else, or moving the free camera, ends it; calling it again with the same
     * label while it lasts only moves the camera.
     **/
    void setExternalLookThrough(const std::string& label,
                                const ExternalCamera& camera);

    // Whether the view looks through setExternalLookThrough()'s camera named label.
    bool looksThroughExternal(const std::string& label) const;

    // The exposure of the camera looked through at the shown time, as the last render read it.
    using CameraExposure = NATRON_NAMESPACE::CameraExposure;

    // The free camera has none.
    CameraExposure getCameraExposure() const;

    // The highlighted prims, in selection order: the last is the current one.
    void setSelectedPrims(const std::vector<std::string>& paths);

    const std::vector<std::string>& getSelectedPrims() const;

    /**
     * @brief getSelectedPrims() as paths of @p convert's own: mapped out of the namespace the
     * viewer serves it under when it serves this convert, as they are otherwise. A selected
     * ancestor of all of it maps to the absolute root.
     **/
    std::vector<std::string> getSelectedPrimsIn(const std::shared_ptr<const GeoUsdConvert>& convert) const;

    // The values of an op whose handles the viewer draws over the scene: a translate, rotate
    // (degrees, in rotateOrder, a SceneRotateOrderEnum), scale and pivot, authored as opName on
    // primPath and on each of the other targets, whose prims a drag previews too.
    struct TransformHandles {
        struct Target {
            std::string primPath;
            std::string opName;
        };

        std::string primPath;
        std::string opName;
        double translate[3] = { 0., 0., 0. };
        double rotate[3] = { 0., 0., 0. };
        double scale[3] = { 1., 1., 1. };
        double uniformScale = 1.;
        double pivot[3] = { 0., 0., 0. };
        int rotateOrder = 0;
        std::vector<Target> otherTargets;
    };

    /**
     * @brief Draws the handles of an op over the scene, at the shown time, until
     * clearTransformHandles(). Nothing is drawn while the shown stage has no such op on the prim.
     * The transform widget on the selection, when its tool shows handles, is drawn instead.
     **/
    void setTransformHandles(const TransformHandles& handles);

    void clearTransformHandles();

    /**
     * @brief Under the Translate, Rotate, Scale and Transform tools, draws the op's handles set
     * by setTransformHandles() filtered by the tool, in place of the selection's, as for the
     * USDEditTransform selected in the node graph. Off, only the Node Handle tool shows them.
     **/
    void setTransformHandlesUnderTools(bool underTools);

    /**
     * @brief The prims of the nodes selected in the node graph, which the selection's handles sit
     * on while there is no edit target, and the node whose knobs a drag of each writes, the last
     * selected last. Picked prims alone have no handles.
     **/
    void setNodeTransformTargets(const std::vector<std::string>& paths, const std::vector<NodeWPtr>& nodes);

    void clearNodeTransformTargets();

    /**
     * @brief The prims targeted for editing, the current one last, which the selection's handles
     * sit on in place of the selected nodes' prims, and the node whose knobs a drag of each
     * writes, null for one the viewport's SceneTransformTarget writes, through the edit node it
     * finds or makes.
     **/
    void setEditTarget(const std::vector<std::string>& paths, const std::vector<NodeWPtr>& nodes);

    void clearEditTarget();

    /**
     * @brief Draws the current tool's handles on the frame at @p origin with @p axes (three world
     * axes, X first), for dragging picked geometry components, until clearComponentHandles(); with
     * @p peak, also the handle that moves points along their normals. They take the place of the
     * selection's and the op's handles, and a drag of them previews nothing on the stage: the
     * caller edits the geometry instead.
     **/
    void setComponentHandles(const double origin[3], const double axes[9], bool peak);

    void clearComponentHandles();

    // Whether component handles are set.
    bool hasComponentHandles() const;

    // Whether the drag under way is of the component handles.
    bool isComponentTransformDrag() const;

    /**
     * @brief Draws a geometry node's handle until clearGeoHandles(): the parts it offers at its
     * frame, filtered by the tool and pivot-move mode, and its outline. Parts in @p readOnly
     * (indexed by handle) are drawn grey and can't be picked. They take the place of the
     * selection's and the op's handles, and a drag of them previews nothing on the stage: the
     * caller writes the node's knobs instead.
     **/
    void setGeoHandles(const GeoNodeHandle& handle, const std::array<bool, 13>& readOnly);

    void clearGeoHandles();

    bool hasGeoHandles() const;

    // Whether the drag under way is of a geometry node's handle.
    bool isGeoTransformDrag() const;

    /**
     * @brief Whether the view shows geometry, where the selection gets no transform widget: its
     * prims are a display of the geometry, which only the geometry's own handles edit.
     **/
    void setGeometryContext(bool geometry);

    /**
     * @brief The transform widget's tool, frame and origin (SceneTransform::ToolEnum, SpaceEnum
     * and PivotEnum): the handles of the tool on the selected prims.
     **/
    void setTransformTool(int tool);

    int getTransformTool() const;

    void setTransformSpace(int space);

    int getTransformSpace() const;

    void setTransformPivot(int pivot);

    int getTransformPivot() const;

    /**
     * @brief Pivot-move mode: the selection's handles show only their translate parts, and a drag
     * moves where the handles sit, not the prims; getPivotDrag() reads it at the release.
     **/
    void setTransformPivotMode(bool pivotMode);

    bool isTransformPivotMode() const;

    // How many times kHandleLengthPixels the handles are on screen.
    void setTransformHandleScale(double scale);

    double getTransformHandleScale() const;

    /**
     * @brief Persistent: the selection's handles stay on the prims they sit on now, the edit
     * target's or else the selected nodes', whatever is selected or targeted later, and clear when
     * none of them is left.
     **/
    void setTransformPersistent(bool persistent);

    bool isTransformPersistent() const;

    /**
     * @brief Detached: the selection's handles stay where they are as the selection changes or
     * moves by other means, and a drag of them moves the selection by the same delta and the
     * handles with it.
     **/
    void setTransformDetached(bool detached);

    bool isTransformDetached() const;

    /**
     * @brief The Edited pivot of the prim at path, a point in the prim's own space, so that it
     * follows the prim. Any other current prim's Edited pivot sits on its origin.
     **/
    void setEditedPivot(const std::string& path, const double local[3]);

    // No prim has an Edited pivot, so the Edited pivot sits on the current prim's origin.
    void clearEditedPivot();

    // Whether the drag under way moves the selection's pivot rather than its prims.
    bool isPivotTransformDrag() const;

    /**
     * @brief The pivot drag under way, for a change: drag->pivot is where it leaves the handles,
     * set as the current prim's edited pivot. False if no pivot drag is under way.
     **/
    bool getPivotDrag(const SceneTransform::Change& change, double frame, SceneTransformDrag* drag);

    // Whether handles are drawn: the transform widget's on the selection or the op's.
    bool hasTransformHandles() const;

    // Whether the handles drawn are the transform widget's on the selection.
    bool hasSelectionHandles(bool* busy = nullptr) const;

    /*
     * The calls below taking busy are for the main thread, which must not wait out a load. They do
     * not wait for the lock: when an edit holds it they set busy and return the empty result.
     */

    /**
     * @brief The handles drawn, as pixels to aim at in a width x height view, and the frame they
     * point along: origin then the three axes, 12 values. False when none are drawn.
     **/
    bool getDrawnTransformHandles(int width, int height, std::vector<int>* handles, std::vector<double>* pixels, std::vector<double>* frame, bool* busy = nullptr) const;

    // The handle (a SceneGizmo handle) under the pixel (x, y) of a width x height view, or -1.
    int hitTestTransformHandles(double x, double y, int width, int height, bool* busy = nullptr) const;

    // The handle drawn highlighted, -1 for none.
    void setHighlightedTransformHandle(int handle);

    int getHighlightedTransformHandle() const;

    // A pixel on handle, to aim at. False if the handle is not drawn.
    bool getTransformHandlePixel(int handle, int width, int height, double* x, double* y) const;

    /**
     * @brief Starts dragging handle from the pixel (x, y): later changes are measured against the
     * handles as they are now, and a drag of the selection's widget moves the prims it has now.
     * Clears any drag preview first. False if the handle is not drawn.
     **/
    bool beginTransformDrag(int handle, double x, double y, int width, int height, bool* busy = nullptr);

    // Whether the drag under way moves the selection, rather than an op's values.
    bool isSelectionTransformDrag() const;

    /**
     * @brief How a drag snaps: mode is a SceneGizmo::SnapModeEnum, the steps are as in
     * SceneGizmo::SnapSettings. Grid snapping uses getDragGridSpacing().
     **/
    struct TransformSnap {
        // A constructor rather than member initializers, so TransformSnap() can be a default
        // argument inside this class.
        TransformSnap()
            : mode(0)
            , translateStep(0.)
            , rotateStep(0.)
            , scaleStep(0.)
        {
        }

        int mode;
        double translateStep;
        double rotateStep;
        double scaleStep;
    };

    // The spacing of the grid as drawn when the drag under way began, in scene units; 0 with none.
    double getDragGridSpacing() const;

    /**
     * @brief The change a drag to the pixel (x, y) makes since beginTransformDrag(), as
     * SceneGizmo::computeDragChange() measures it: the amount added to the translate or rotate
     * value of the handle's axis, the factor its scale value is multiplied by, or a plane's two
     * amounts, rounded as snap says. False if the drag says nothing, as for a ring seen edge-on.
     **/
    bool getTransformDragChange(double x, double y, int width, int height, SceneTransform::Change* change, bool* busy = nullptr, const TransformSnap& snap = TransformSnap()) const;

    /**
     * @brief Draws the prims the drag under way moves as a change of change would leave them,
     * without editing any node: a transient transform on the renderer's own layer. Returns
     * whether any prim is drawn moved.
     **/
    bool previewTransformDrag(const SceneTransform::Change& change, bool* busy = nullptr);

    /**
     * @brief The selection drag under way, for a change, as a target writes it; detached handles
     * stay where it leaves them. False if the drag under way does not move the selection.
     **/
    bool getTransformDrag(const SceneTransform::Change& change, double frame, SceneTransformDrag* drag) const;

    /**
     * @brief For a drag of an op's handles that moves the op's result by a world change, in any
     * space or about any pivot but the op's own, that change for change (a Gf matrix stored row
     * by row), the space placing the op's result, and the part of it a centre-box drag scales by.
     * False for any other drag, and for the op's own handles, which write one value each.
     **/
    bool getOpHandleDrag(const SceneTransform::Change& change, double space[16], double delta[16], double* uniformScale) const;

    /**
     * @brief The prims the selection's handles move now, as a drag of them would start with, in
     * drag->prims, at frame and with an identity delta. False if no selection handles are drawn.
     **/
    bool getSelectionTransformPrims(double frame, SceneTransformDrag* drag, bool* busy = nullptr) const;

    void endTransformDrag();

    // Drops the drag preview now. False if an edit holds the stage: it is still there.
    bool clearTransformPreview();

    // Drops the drag preview when a scene requested after serial is synced.
    void clearTransformPreviewAfter(U64 serial);

    /** @brief Whether Storm draws and native geometry is served from the scene index now. */
    bool servesGeometryFromIndex() const;

    /**
     * @brief Moves the native geometry served from the scene index by the world-space @p delta
     * (row vectors, as GfMatrix4d applies it) until the drag preview is dropped, at draw rate and
     * without cooking anything. False, moving nothing, when an edit holds the stage, which sets
     * @p busy.
     **/
    bool previewGeoDrag(const std::array<double, 16>& delta, bool* busy = nullptr);

    /** @brief The delta previewGeoDrag() moves the served geometry by; false when none is set. */
    bool getGeoDragPreview(std::array<double, 16>* delta) const;

    /**
     * @brief Draws into the framebuffer fbo of the current context, width x height pixels, and
     * leaves the GL state as it found it. Clears to the background when there is no scene.
     * Returns false if Storm has not converged yet and another render would refine the image.
     * Draws all of the geometry, for a caller that waits for the final picture: background frames,
     * renderIfIdle() and an engine anything else makes fill in paced batches, before and after.
     **/
    bool render(unsigned int fbo, int width, int height);

    /**
     * @brief render(), unless a sync holds the viewer lock, in which case nothing is drawn and the
     * framebuffer keeps what it had. For paints, which must not wait for a sync. It keeps the
     * renderer it has: when Scene Default's prim names another, it draws with the old one and
     * hasPendingRendererSwitch() turns true until followSceneRenderer() makes the switch.
     **/
    RenderStatusEnum renderIfIdle(unsigned int fbo, int width, int height);

    /**
     * @brief renderIfIdle() while the delegate is not Storm, in any context sharing the one
     * render() runs in: the refinement makes its frames on its own thread, and drawing one needs
     * no engine. Draws nothing and returns eRenderStatusBusy while the delegate is Storm.
     **/
    RenderStatusEnum renderRefinementIfIdle(unsigned int fbo, int width, int height);

    /**
     * @brief Under Scene Default, renders with the renderer the stage's prim names from the next
     * render on; true if that changed the renderer. A change destroys the engine, so it needs the
     * context of render() current. Never waits for the viewer lock: while a sync or a load holds
     * it, nothing changes, busy (if given) is set, and the readEnded callback or the holder's own
     * signal tells the viewport when to try again.
     **/
    bool followSceneRenderer(bool* busy = nullptr);

    // Whether the last renderIfIdle() drew with a renderer Scene Default no longer names.
    bool hasPendingRendererSwitch() const;

    /**
     * @brief The path of the prim drawn nearest to the pixel (x, y), counted from the top left of
     * a width x height view, or empty if none is: a guide within a few pixels, or a boxed row's box
     * or marker, wins over a prim behind it. Needs the context of render() current.
     **/
    std::string pick(int x, int y, int width, int height, bool* busy = nullptr);

    /**
     * @brief Takes what pick() reads of the view into @p request, for pickPrepared() to pick the
     * pixel (x, y) of a width x height view later, on any thread. For the thread that owns the
     * view. Never waits for the viewer lock: false, with nothing to pick, while an edit or a frame
     * holds it, whose own signal tells the viewport when to try again.
     **/
    bool preparePick(int x, int y, int width, int height, ScenePickRequest* request);

    /**
     * @brief pick() of the view @p request was prepared with. Reads nothing the thread owning the
     * view writes, so it may run on the thread render() runs on while that one carries on. Needs
     * the context of render() current.
     **/
    std::string pickPrepared(const ScenePickRequest& request, bool* busy = nullptr);

    /**
     * @brief The paths of the prims and guides drawn in the rectangle with corners (x0, y0) and
     * (x1, y1), pixels of a width x height view counted from the top left, sorted. Needs the context of
     * render() current.
     **/
    std::vector<std::string> pickRect(int x0, int y0, int x1, int y1, int width, int height, bool* busy = nullptr);

    /**
     * @brief The points, edges or faces of @p type drawn in the rectangle with corners (x0, y0)
     * and (x1, y1), pixels of a width x height view counted from the top left: the one nearest its
     * centre if @p nearest, else all. Each hit is the prim drawing it and the component's index in
     * that prim; picking primitives also hits prims drawn whole, index -1, with the instancers
     * drawing them. Storm only. Needs the context of render() current.
     **/
    std::vector<GeoViewerLayer::ComponentHit> pickComponents(GeoComponentEnum type, int x0, int y0, int x1, int y1, int width, int height,
                                                             bool nearest, bool* busy = nullptr);

    /**
     * @brief Takes what pickComponents() reads of the view into @p request, as preparePick() does,
     * for pickComponentsPrepared() to run later on any thread.
     **/
    bool preparePickComponents(GeoComponentEnum type, int x0, int y0, int x1, int y1, int width, int height, bool nearest,
                               ScenePickRequest* request);

    // pickComponents() of the view @p request was prepared with, as pickPrepared() is of pick().
    std::vector<GeoViewerLayer::ComponentHit> pickComponentsPrepared(const ScenePickRequest& request, bool* busy = nullptr);

    /**
     * @brief While @p active, highlights the edges and faces given by prim path and index, as
     * GeoViewerLayer::componentHighlights() makes them, instead of the selected prims.
     **/
    void setComponentHighlight(bool active,
                               std::vector<std::pair<std::string, std::vector<int>>> edges,
                               std::vector<std::pair<std::string, std::vector<int>>> faces);

    /**
     * @brief Highlights the points and faces given by prim path and index, besides whatever else is
     * highlighted. Empty vectors clear it.
     **/
    void setDisplayHighlight(std::vector<std::pair<std::string, std::vector<GeoIndex>>> points,
                             std::vector<std::pair<std::string, std::vector<GeoIndex>>> faces);

    // Draws overlays after the scene, solid where they are in front and faint where it hides them; null for none.
    void setSurfaceOverlays(const std::shared_ptr<const SceneSurfaceOverlays>& overlays);

    /**
     * @brief Draws over the frame, at half strength, what a click would pick under the pointer:
     * @p shape for components, else the bounds of the prim @p primPath. Drawn only, never picked.
     * An empty shape and path clear it.
     **/
    void setHoverHighlight(const SceneHoverShape& shape,
                           const std::string& primPath);

    bool hasHoverHighlight() const;

    // Destroys the engine. Needs the context of render() current.
    void releaseGL();

    // Lets the GL hand-off go if its GPU was lost, so that it does not keep the GPU from being recreated.
    // Takes the viewer lock. Needs the context of render() current.
    void releaseLostDevice();

    /**
     * @brief Lets the GL hand-off go with the GPU memory it holds; the next frame the GPU renders builds
     * it again. The frame shown stays. Takes the viewer lock. Needs the context of render() current.
     **/
    void releaseDeviceUpload();

    /**
     * @brief releaseGL() but for the overlays' GL objects, which releaseOverlayGL() frees in the
     * context they are drawn in. Needs the context of render() current. Unless contextGoes, an
     * engine whose destruction would wait for another thread's engine build or destruction is kept
     * until a later render, release or tryDestroyRetiredEngines() can destroy it without waiting.
     * With contextGoes it waits for that, and must not be called inside a StormGLSection.
     **/
    void releaseEngineGL(bool contextGoes);

    // releaseGL(), unless the viewer lock or the StormGLSection is held: false then, doing nothing.
    // Whoever holds the viewer lock lets the viewport know when it lets go, as for
    // followSceneRenderer(). The engine goes as for releaseEngineGL(false).
    bool tryReleaseGL();

    /**
     * @brief releaseGL(), but the engine is handed back instead of destroyed: on a stage of a
     * million prims its destruction takes seconds. Whoever drops the last reference destroys it,
     * and must have that context current then; nothing else may still edit the stage it listens
     * to. Null if no engine was held. Needs the context of render() current.
     **/
    std::shared_ptr<void> releaseGLKeepingEngine();

    /**
     * @brief Engines let go of with the context they were built in, destroyed later in another
     * context of its share group. The renderer they came from must outlive them: its viewer lock
     * keeps the edits of the stage they listen to out while they go. Whatever is left when this
     * is destroyed is leaked, the context it needs being gone by then.
     **/
    class RetiredEngines {
    public:
        RetiredEngines();

        ~RetiredEngines();

        /**
         * @brief Destroys them unless another thread holds the viewer lock, the StormGLSection or
         * an engine lifecycle section: true if none is left. waiter is set waiting while the
         * section turns this away. Needs a context of their share group current.
         **/
        bool tryDestroy(EngineLifecycle::TryWaiter* waiter);

        // tryDestroy(), waiting for all three. Outside any StormGLSection.
        void destroy();

        std::size_t count() const;

    private:
        RetiredEngines(const RetiredEngines&) = delete;
        RetiredEngines& operator=(const RetiredEngines&) = delete;

        friend class SceneViewportRenderer;

        struct Implementation;
        std::unique_ptr<Implementation> _imp;
    };

    /**
     * @brief releaseGL() for a context about to go, never waiting for the viewer lock or another
     * thread's Storm work or engine build or destruction: an engine whose destruction would is
     * handed back instead, for its caller to destroy later in a context sharing with this one.
     * Null if none was. Needs the context of render() current, on the thread render() runs on.
     **/
    std::unique_ptr<RetiredEngines> releaseGLRetiringEngines();

    // Destroys the Storm engine alone, leaving what draws another delegate's frames, as
    // releaseEngineGL(false) does. Needs the context of render() current.
    void releaseStormEngine();

    // releaseStormEngine(), unless the viewer lock or the StormGLSection is held, as tryReleaseGL().
    bool tryReleaseStormEngine();

    /**
     * @brief Renders with the Hydra render delegate id from the next render() on, Storm's for an
     * empty id. kRenderDelegateSceneDefaultId renders with the renderer the stage's active render
     * settings prim names (natron:renderer), Storm's without one, following it as the stage
     * changes. The Storm engine is kept while another delegate renders, hearing the stage's edits, so
     * that switching back to Storm costs a frame, not a population of the whole stage; only
     * releaseGL() or releaseStormEngine() frees it.
     **/
    void setRendererId(const std::string& id);

    // setRendererId(), unless the viewer lock is held, as tryReleaseGL().
    bool trySetRendererId(const std::string& id);

    // The renderer chosen: a delegate's id, or kRenderDelegateSceneDefaultId.
    std::string getRendererId() const;

    // GeoSceneIndex::removedNoticeCount() and addedNoticeCount() of the Storm engine's native geometry.
    void getGeometryNoticeCounts(U64* removed,
                                 U64* added) const;

    // GeoSceneIndex::dirtyCounts() of the Storm engine's native geometry, as points only, points and
    // extent, xform only, topology and other.
    std::array<U64, 5> getGeometryDirtyCounts() const;

    // The segments of the hovered prim's bounds box as resolved for the hover now; empty when
    // there is none. For scripts, through natronSceneHoverBox.
    std::vector<std::array<double, 3>> getHoverBoxSegments() const;

    // The delegate rendering: the one chosen, or for Scene Default the one the prim names as of
    // the last render.
    std::string getActiveRendererId() const;

    // Why the chosen delegate could not render, empty if it can or has not been tried yet.
    std::string getRendererError() const;

    // Why the camera looked through is not the one drawn from, empty if it is or none is looked through.
    std::string getCameraWarning() const;

    // The error of a render that threw, which discarded the engine; cleared by reading it.
    std::string takeRenderError();

    // The delegate of the engine held, empty if none is.
    std::string getEngineRendererId() const;

    // The background colour as it shows: through the display transform, without the viewer's gain
    // and gamma, which act on rendered pixels only.
    void getBackgroundColor(float rgb[3]) const;

    /**
     * @brief The colour the progressive render converts MaterialX constants into; null leaves them
     * as authored. A change of its cacheKey() retranslates the materials and restarts the render.
     **/
    void setMtlxColour(const std::shared_ptr<const MtlxColour>& colour);

    /**
     * @brief The cap on the samples per pixel of a progressive render; <= 0 for the delegate's
     * default. A change restarts the render; it holds across a change of delegate.
     **/
    void setMaxSamples(int samples);

    // The cap in force: the one set, or the delegate's default once known, else 0.
    int getMaxSamples() const;

    /**
     * @brief Renders the whole scene past its draw states; turning it on also asks the stage to
     * load every payload. Off restores the draw states and unloads nothing.
     **/
    void setRenderEverything(bool on);

    // As SceneViewBudget::Settings has them.
    struct BudgetSettings {
        unsigned long long limit = 20000000;
        bool countWholeScene = false;
        double cullDistance = 0.;
        double fractionDistance = 0.;
        double fractionPercent = 25.;
    };

    // Of ViewerInstance::BudgetBoxesEnum.
    enum BudgetBoxesEnum {
        eBudgetBoxesBoxWire,
        eBudgetBoxesBoxShaded,
        eBudgetBoxesMarker,
        eBudgetBoxesOff
    };

    /**
     * @brief Asks the box worker for a polygon budget against the camera of the last frame rendered,
     * which Storm's filter then applies. False when no frame has rendered yet. The budget holds
     * while a frame's camera differs from the last one, until the next request.
     **/
    bool requestBudget(const BudgetSettings& settings);
    // Storm's filter has a request with no budget applied for it yet, or holds back prims a load
    // brought in until one is. Any thread.
    bool isBudgetOutstanding() const;
    // Everything the budget took out draws again.
    void stopBudget();
    // Changes whenever a frame renders from another camera than the frame before it.
    unsigned long long getFrameCameraSerial() const;
    void setBudgetBoxes(BudgetBoxesEnum budgetBoxes);

    struct BudgetStats {
        // Whether the engine's filter applies a budget: Storm's alone does.
        bool bound = false;
        // Of the request the applied budget answers, 0 for none.
        unsigned long long serial = 0;
        unsigned long long requested = 0;
        // Of the latest budget the worker solved, applied or not, 0 for none.
        unsigned long long solved = 0;
        // The unit counts the worker dropped as stale before they published.
        unsigned long long countsDiscarded = 0;
        unsigned long long counted = 0;
        unsigned long long drawn = 0;
        unsigned long long limit = 0;
        unsigned long long demoted = 0;
        unsigned long long culled = 0;
        // The units a forced draw state keeps from the budget, an instance being one, and their faces.
        unsigned long long exempt = 0;
        unsigned long long exemptFaces = 0;
        // The unit too heavy to draw within the limit on its own, empty for none.
        std::string aloneOverLimit;
        long long aloneOverLimitInstance = -1;
        // Of the filter.
        unsigned long long hidden = 0;
        unsigned long long masked = 0;
        // Gprims a load brought in, held until a budget knows them.
        unsigned long long held = 0;
        unsigned long long facedMeshes = 0;
        // What the last frame drew in place of what the budget took out.
        unsigned long long budgetBoxCount = 0;
        unsigned long long budgetBoxInstances = 0;
        unsigned long long budgetBoxMarkers = 0;
        // What the last frame drew for prims a load brought in while they are held.
        unsigned long long heldBoxCount = 0;
        // The budgets applied, the frames that drew budget boxes, and those that drew none right
        // after one that drew some.
        unsigned long long applies = 0;
        unsigned long long budgetBoxFrames = 0;
        unsigned long long budgetBoxDrops = 0;
        // The frames drawn while a load's prims were held: those that drew their boxes, and those
        // that drew none of them.
        unsigned long long heldBoxFrames = 0;
        unsigned long long heldBareFrames = 0;
        // The camera the budget was solved for, and the distance demotion starts from (infinite
        // for none).
        double eye[3] = { 0., 0., 0. };
        double demoteDistance = 0.;
        // Only while setRecordBudget() is on: the demoted, culled and fractioned units, an
        // instance as "instancer[index]".
        std::vector<std::string> demotedPaths;
        std::vector<std::string> culledPaths;
        std::vector<std::string> fractionedPaths;
        // Of the box worker's latest units: the time from the start of their pass to their
        // publication, and of that the time it read the stage; and the units it read rather than
        // kept from an earlier pass, since it started.
        double countMs = 0.;
        double countReadMs = 0.;
        unsigned long long unitsComputed = 0;
        // Of the latest units, those for the native geometry's partitions.
        unsigned long long nativeUnits = 0;
        // Of the latest budget the worker solved: its solve, and the building of its boxes.
        double solveMs = 0.;
        double boxesMs = 0.;
        // The solves the worker dropped once started, as the camera moved again, and the budgets it
        // published that the render thread would not apply, their units counted before a later draw
        // state, time or edit.
        unsigned long long solvesDiscarded = 0;
        unsigned long long solvesRefused = 0;
        // Of the latest budget applied, in ms, -1 for unknown: from the camera's last move to the
        // start of the solve, and from the request to it; from the start of the solve to the end of
        // the apply, and the apply alone; from the apply, and from the camera's last move, to the end
        // of the first frame rendered with it, and the frames rendered from the move to that one.
        double stopToSolveMs = -1.;
        double requestToSolveMs = -1.;
        double solveToApplyMs = -1.;
        double applyMs = -1.;
        double firstFrameMs = -1.;
        double stopToFrameMs = -1.;
        unsigned long long stopToFrameFrames = 0;
        // Only while NATRON_DRAW_STATE_TIMING is 1: by name, the render thread's work on draw
        // states and the budget, as SceneDrawTiming records it.
        struct Span {
            double lastMs = 0.;
            double maxMs = 0.;
            double totalMs = 0.;
            unsigned long long count = 0;
        };
        std::map<std::string, Span> spans;
    };
    BudgetStats getBudgetStats() const;
    void setRecordBudget(bool record);

    // Pausing keeps a progressive render's samples; unpausing continues from them.
    void setRefinementPaused(bool paused);

    RefineStatus getRefineStatus() const;

    /**
     * @brief Called on the background render's thread whenever it has a new frame for render() to
     * draw. Empty for none.
     **/
    void setRefineListener(const std::function<void()>& listener);

    /**
     * @brief Called, on the thread rendering with the stage lock held, once a render has sent Hydra
     * the stage edits a sync or refreshStageEdits() held the stage editor's edits back for, so that
     * refreshStageEdits() makes them. Empty for none.
     **/
    void setStageEditsHeldListener(const std::function<void()>& listener);

    // Ends a progressive render and frees its engine and threads; the next render() starts another.
    void releaseRefinement();

    /**
     * @brief Sets what every sync adds to the stage after composing the payload, null for nothing.
     * Takes effect from the next sync.
     **/
    void setStageEditor(const std::shared_ptr<SceneStageEditor>& editor);

    /**
     * @brief The view and projection of the last frame drawn, as one row-major matrix taking a
     * world-space row vector to clip space, and the size it was drawn at in pixels. False before
     * the first frame. Any thread.
     **/
    bool getDrawnView(double viewProjection[16],
                      int* width,
                      int* height) const;

    // How long the last upload of a progressive frame to its texture took, in milliseconds, and how
    // many pixels it had; -1 and 0 before the first.
    double getLastUploadMs() const;
    int getLastUploadPixels() const;

    // How the last progressive frame reached its texture: "interop:" and the GL hand-off's path
    // ("zerocopy", "hostsync" or "readback") for a GPU frame of the Natron Utility renderer
    // imported from the device, "upload" for one uploaded from host memory; empty before one.
    std::string getLastFramePath() const;

    // Whether the probe allows no GL hand-off path in the context of render(), or NATRON_VIEWER_HANDOFF refuses
    // them, so that GPU frames go through the host.
    bool isHandoffUnsupported() const;

    // "zerocopy", "hostsync" or "readback": the fastest GL hand-off path the probe found for the context of
    // render(); empty before a GPU frame reached it.
    std::string getHandoffBest() const;

    // Why the last GPU frame went through the host rather than the GL hand-off; empty when it did not.
    std::string getHandoffError() const;

private:
    // syncScene() and refreshStageEdits(), which catch what these throw.
    bool syncStage(const ScenePayload& payload, double frame, double framesPerSecond, std::string* error, U64 serial);

    bool refreshEditor();

    // Unless waitForSections, a StormGLSection another thread holds makes it return eRenderStatusBusy.
    RenderStatusEnum renderLocked(unsigned int fbo, int width, int height, bool followScene, bool waitForSections);

    RenderStatusEnum renderProgressive(unsigned int fbo, int width, int height, bool waitForSections);

    // Frames the free camera on bounds, leaving what is looked through as it is.
    void frameFreeCamera(const FrameBounds& bounds);

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

/**
 * @brief The viewer tab's view of a scene input: SceneViewportRenderer in a widget, with
 * the camera driven from the mouse, prim picking, and a context menu for the draw mode and the
 * camera to look through, and transform handles that drag a node's knobs. Shows an error message
 * in place of the scene when there is one.
 *
 * setScene() hands the payload to a worker thread, which syncs the renderer's stage; a paint that
 * finds the worker syncing keeps the last frame, and the widget repaints once the sync is done.
 *
 * The engine lives on the widget's render thread, in a context of its own sharing textures with the
 * view's, drawing into a texture that composes copy. An engine cannot change context. A frame that
 * takes in a stage change renders there with the main thread free, showing the old image or a
 * composing status meanwhile; any other frame is a compose waiting for the render thread to draw.
 * Where Qt or the driver cannot share a context across threads, the engine stays in the view's
 * context on the main thread.
 *
 * A compose draws the frame and the overlays into a target of the view's context on the main thread;
 * a ScenePresentWindow filling the widget copies it to the screen and swaps on a thread of its own,
 * so that the main thread never waits for the display. update() asks for a compose, at most one per
 * swap.
 *
 * The stage opens with payloads unloaded. requestLoad() and requestUnload() go through a thread of
 * their own, so that slow file opens hold up neither syncs nor the main thread.
 **/
class SceneViewport
    : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit SceneViewport(QWidget* parent = nullptr);

    ~SceneViewport() override;

    // Asks for a compose. Hides QWidget::update(): the widget itself paints only for grabs.
    void update();

    // Asks for the overlays drawn with QPainter to be painted again and shown over the frame the
    // window has, without a compose: for changes to them alone, such as the brush outline's.
    void updateOverlay();

    /**
     * @brief Shows payload once the worker has synced it; a newer call before that replaces it.
     * The free camera is framed on the first scene shown.
     **/
    void setScene(const ScenePayload& payload, double frame, double framesPerSecond);

    // Whether every setScene(), setError() and clearScene() so far has been synced and, in a
    // visible view, taken in by the engine, so that the next paint shows it.
    bool isSceneSynced() const;

    // Whether the stage tryReadStage() reads is the one the last setScene(), setError() or
    // clearScene() asked for. Unlike isSceneSynced(), this does not wait for the engine's frame, so
    // readers of the stage are not left waiting on a frame that announces nothing when it ends.
    bool isStageSynced() const;

    void setFrame(double frame, double framesPerSecond);

    /**
     * @brief What the payload of the next setScene() was evaluated for. See
     * SceneViewportRenderer::setSyncEvaluatedFor().
     **/
    void setSceneEvaluatedFor(const SceneLoadSetPtr& loadSet,
                              const SceneLoadReachPtr& reach);

    // See SceneViewportRenderer::setLoadSetEvaluator().
    void setLoadSetEvaluator(const SceneViewportRenderer::LoadSetEvaluator& evaluate,
                             const SceneViewportRenderer::LoadSetCommitted& committed);

    // Shows message instead of a scene.
    void setError(const QString& message);

    // Informational lines under the HUD, such as what a display source's binding leaves untextured. Replaces the previous lines.
    void setHudMessages(const QStringList& messages);

    // The camera the viewer's image-scene display renders through, offered first in the Look
    // Through menu while the stage has it. Never looked through unless picked. Empty for none.
    void setRenderCameraPath(const QString& path);

    // The 2D viewer's stale cue, drawn over the view the same way, with a line naming the work in
    // progress beside the corner dot. Scripts read natronStaleCueVisible, natronSceneStaleWork (the
    // work's name, empty once current) and natronSceneStaleCueText (the line shown);
    // natronSceneStaleCueShownRect is the corner part in what the window last swapped to the
    // screen, null when that shows none.
    void setStaleCue(StaleCueStyleEnum style, bool visible);

    bool isStaleCueVisible() const;

    // Whether what is drawn is behind the latest scene asked for: payload loads, a polygon budget
    // after the camera's rest, a draw state change, a sync, its take-in or the frame after an edit
    // is still to come. Navigation alone never makes the view out of date.
    bool isOutOfDate() const;

    void clearScene();

    const QString& getError() const;

    SceneViewportRenderer& getRenderer();

    void setDrawMode(SceneViewportRenderer::DrawModeEnum mode);

    void setDisplayTransform(const SceneViewportRenderer::DisplayTransform& transform);

    // Renders with the Hydra render delegate id, whatever any USDRender node renders with.
    void setRendererId(const QString& id);
    void setShowGrid(bool show);

    void setShowGuides(bool show);

    // Whether prims of the proxy, render and guide purposes are drawn.
    void setShowPurposes(bool proxy, bool render, bool guide);

    // Sets the Viewer 3D Lighting preference, which every 3D view follows.
    void setLightingMode(SceneViewportRenderer::LightingModeEnum mode);

    // The progressive render's cap on samples per pixel, <= 0 for the delegate's default. The
    // viewer's Max Samples and Refinement Paused knobs drive these.
    void setMaxSamples(int samples);

    void setRenderEverything(bool on);

    void setRefinementPaused(bool paused);

    // What the view draws over geometry it is shown. A change syncs the scene shown again.
    void setGeoDisplayOptions(const GeoDisplayOptions& options);

    void setLookThroughCamera(const QString& path);

    /**
     * @brief Looks through a camera that is no prim of the stage shown, under label, as
     * setLookThroughCamera() does a prim's. Called again with the same label, only the camera
     * moves. Looking through anything else, or nothing, ends it.
     **/
    void lookThroughExternal(const QString& label,
                             const SceneViewportRenderer::ExternalCamera& camera);

    void frameSelection();

    enum PickwalkEnum {
        ePickwalkParent,
        ePickwalkChild,
        ePickwalkPrevSibling,
        ePickwalkNextSibling
    };

    /**
     * @brief Moves every selected prim one step through the stage by the children the scene graph
     * lists, and merges prims that land on one: the current prim stays last. A prim with nowhere
     * to go stays; siblings wrap. Child takes the child last left by a Parent walk of the same
     * parent, else the first. Returns false, changing nothing, when the stage is busy, as reading
     * it must not wait on the stage's writers.
     **/
    bool pickwalk(PickwalkEnum direction);

    // The prim drawn at pos (widget coordinates), empty for none. If the scene can't be picked
    // without waiting, sets busy instead: an empty result then says nothing about pos.
    QString pickPrimAt(const QPoint& pos, bool* busy = nullptr);

    // The prims drawn in rect (widget coordinates).
    QStringList pickPrimsIn(const QRect& rect, bool* busy = nullptr);

    // How a click or marquee combines its prims with the selection.
    enum SelectionModeEnum {
        eSelectionModeReplace,
        eSelectionModeAdd,
        eSelectionModeToggle
    };

    void select(const QStringList& paths, SelectionModeEnum mode);

    // The selected prims, the current one last.
    void setSelection(const QStringList& paths);

    QStringList getSelection() const;

    /**
     * @brief What a click or marquee picks: whole prims, or the points, edges or primitives of
     * the geometry shown. Components are picked only while the view shows geometry; elsewhere the
     * mode is kept and prims are picked. The component selection is converted to the new mode: points to primitives keeps the primitives whose points are all selected, and points to edges the edges with both ends selected; primitives give all their points or edges, edges give their ends or the primitives using them. Objects clears it.
     **/
    void setGeoPickMode(GeoComponentEnum mode);

    GeoComponentEnum getGeoPickMode() const;

    /**
     * @brief In UV mode, picks single vertices (corners) rather than whole points. Turning it on
     * picks Points, which the 3D view picks meanwhile: GeoComponentEnum has no vertices since the
     * 3D view cannot tell the corners of a point apart. Choosing a pick mode turns it off.
     * natronSceneUVPickVertices holds the state.
     **/
    Q_INVOKABLE void setUVPickVertices(bool on);
    bool getUVPickVertices() const;
    // With Tear Off on, moving edges or faces leaves the corners of their neighbours behind
    // instead of stretching them along; a uv kept per point cannot tear.
    Q_INVOKABLE void setUVTearOff(bool on);
    Q_INVOKABLE bool getUVTearOff() const;
    Q_INVOKABLE bool canUVTearOff() const;
    static QString uvTearOffUnavailableReason();
    // The GeoUVEdit or GeoUVFlatten whose open panel UV editing goes to, preferring one feeding the viewed node.
    NodePtr uvToolNode() const;

    // Whether the view shows geometry, where components can be picked, rather than a scene.
    void setGeometryContext(bool geometry);

    bool isGeometryContext() const;

    /**
     * @brief Creates a node from the selection, through the selection actions: from the prims at
     * paths, or in the geometry context from the picked components, or with prims picked (Objects)
     * from the primitives the prims at paths are made of.
     **/
    void createFromSelection(const QStringList& paths);

    /**
     * @brief createFromSelection() from the prims at paths whatever is picked, as from a list of
     * prims: in the geometry context, the primitives they are made of.
     **/
    void createFromPrims(const QStringList& paths);

    bool componentsPickable() const;

    /**
     * @brief The picked points or primitives, by number, or edges, by point numbers, of the
     * geometry shown. It outlives the geometry it was picked on: each new geometry highlights the
     * same numbers.
     **/
    const GeoComponentSelection& getComponentSelection() const;

    // Takes @p selection as it is; componentSelectionChanged() if that changes the selection.
    void setComponentSelection(const GeoComponentSelection& selection);

    /**
     * @brief Display only, and only in the scene context: highlights the points (class Points) or
     * faces (class Primitives) of the prim at @p primPath, besides the selected prims, replacing
     * any earlier highlight. Nothing for another class or an empty list, which clears it, as does
     * entering the geometry context. natronSceneHighlightCount reads the number highlighted.
     **/
    void setSceneComponentHighlight(const std::string& primPath,
                                    GeoAttribClassEnum cls,
                                    std::vector<GeoIndex> indices);

    void clearSceneComponentHighlight();

    /**
     * @brief Draws overlays on the surfaces, null for none. natronSceneOverlayLines and
     * natronSceneOverlayMarks read how many lines and marks there are, and natronSceneOverlayHandles
     * the widget position of each handle as last drawn.
     **/
    void setSurfaceOverlays(const std::shared_ptr<const SceneSurfaceOverlays>& overlays);

    /**
     * @brief handler is offered each left press without modifiers before the transform handles; when
     * it takes one, by returning true, it gets the moves and the release of that drag, and nothing
     * else does.
     **/
    void setOverlayPenHandler(const std::function<bool(const SceneOverlayPenEvent&)>& handler);

    // Picks the mode of @p selection and takes it as it is, without carrying the previous selection over to that mode.
    void setPickedComponents(const GeoComponentSelection& selection);

    /**
     * @brief Grows the component selection by @p steps rings of neighbours, or shrinks it for a
     * negative count; nothing while no components are picked or selected.
     **/
    void expandComponentSelection(int steps);

    // Picks @p mode, carrying the component selection over to it as setGeoPickMode() does.
    void convertComponentSelection(GeoComponentEnum mode);

    // The component selection carried over to @p type as setGeoPickMode() carries it.
    static GeoComponentSelection convertedComponentSelection(const GeoDetail& detail, const GeoComponentSelection& selection, GeoComponentEnum type);

    // @p selection as the group pattern that selects it in @p detail; empty when it is empty.
    // @p collapseFull false writes a full point or primitive selection as explicit numbers, not "*".
    static std::string componentSelectionPattern(const GeoDetail& detail, const GeoComponentSelection& selection, bool collapseFull = true);

    /**
     * @brief The numbers of @p type (points, edges or primitives) that the group @p pattern selects
     * in @p detail, as selection; a blank pattern selects every element. False with @p error set
     * for a malformed pattern.
     **/
    static bool componentSelectionFromPattern(const GeoDetail& detail, GeoComponentEnum type, const std::string& pattern, GeoComponentSelection* selection, std::string* error);

    // The geometry the component selection is picked on, null when none is shown.
    GeoDetailConstPtr shownDetail() const;

    // What the last surface paint of the geometry's colour visualiser found.
    GeoVisualiserPaint visualiserPaint() const;

    /**
     * @brief Whether the view is reselecting, as beginReselect() starts it. While it is, Enter
     * hands the selection to the commitReselect selection action and Escape to cancelReselect.
     **/
    bool isReselecting() const;

    // Starts reselecting: shows @p selection, in its type's pick mode, remembering the pick mode and selection it replaces.
    void beginReselect(const GeoComponentSelection& selection);

    // Ends reselecting, putting back the pick mode and selection beginReselect() replaced.
    void endReselect();

    /**
     * @brief Sets whether the geometry reselecting selects in is still being evaluated. While it is,
     * selectByPattern() keeps the pattern for applyQueuedPattern() instead of selecting.
     **/
    void setReselectLoading(bool loading);

    /**
     * @brief Ends the loading setReselectLoading() started and selects the pattern kept meanwhile, if any,
     * in @p detail in place of the selection just loaded. False with @p error set when the pattern doesn't match.
     **/
    bool applyQueuedPattern(const GeoDetail& detail, std::string* error);

    // Combines @p picked with the component selection as select() combines prims.
    void selectComponents(const GeoComponentSelection& picked, SelectionModeEnum mode);

    /**
     * @brief Shows the pattern field over the view. Enter selects the components the pattern
     * typed there matches, as selectByPattern() does, and closes it; Escape closes it.
     **/
    void openPatternSelect();

    /**
     * @brief The parent for widgets shown over the view, such as the group list. It covers the
     * view and holds the present window, so that a native child of it stacks above the scene.
     **/
    QWidget* overlayParent() const;

    /**
     * @brief Replaces the component selection with what the group @p pattern selects in the
     * geometry shown, in the pick mode's type, or points while prims are picked. False with
     * @p error set for a malformed pattern or when no geometry is shown.
     **/
    bool selectByPattern(const std::string& pattern, std::string* error);

    // Selects what pattern matches in detail, as selectByPattern() does.
    bool applyPattern(const GeoDetail& detail, const std::string& pattern, std::string* error);

    // The component of the pick mode nearest pos (widget coordinates); busy as for pickPrimAt().
    GeoComponentSelection pickComponentsAt(const QPoint& pos, bool* busy = nullptr);

    // The components of the pick mode drawn in rect (widget coordinates).
    GeoComponentSelection pickComponentsIn(const QRect& rect, bool* busy = nullptr);

    /**
     * @brief Sets the function that names the node being edited: the node, with its settings
     * panel open, whose plug-in offers a handle tool (NodeViewerContext::registerHandleTool()),
     * or null for none. Only the node handle tool (SceneTransform::eToolNodeHandle) draws that
     * node's handle; it cannot be chosen while there is none, and gives way to Select when the
     * node's panel closes. Dragging a USDEditTransform's handle sets the node's Translate, Rotate
     * or Scale once, at the release, as one undoable edit.
     **/
    void setTransformNodeProvider(const std::function<NodePtr()>& provider);

    // The node the provider names now, null for none.
    NodePtr getHandleNode() const;

    /**
     * @brief Sets the function listing the nodes selected in the node graph, the last selected
     * last. Under the Translate, Rotate, Scale and Transform tools those with a transform of their
     * own own the handles, and natronSceneTransformNodes lists how each resolves against the viewed
     * scene: (script name, status, prim path, replacing node's script name), the status one of
     * "draggable", "notInScene", "noTransform", "locked" and "replaced".
     **/
    void setSelectedNodesProvider(const std::function<std::vector<NodePtr>()>& provider);

    // The nodes the provider lists now.
    std::vector<NodePtr> getSelectedNodes() const;

    // The evaluation context of the viewer showing the scene, which selected nodes resolve in.
    void setEvaluationContextProvider(const std::function<SceneEvaluationContext()>& provider);

    /**
     * @brief Called when a double click targets prims for editing, with the nodes that own their
     * transforms, to select in the node graph, and the clicked prim's owner, whose settings panel
     * to open (null for none). The edit target is kept while the node graph's selection is the
     * one the handler leaves.
     **/
    void setEditTargetHandler(const std::function<void(const std::vector<NodePtr>& owners, const NodePtr& opened)>& handler);

    /**
     * @brief Replaces what a click picks, for tests of a view that is never shown and so has no
     * pick buffer: the prim path at a widget pixel, empty for none, and the components there.
     * Null functions restore the real picks.
     **/
    void setPickOverrideForTests(const std::function<QString(const QPoint&)>& prim,
                                 const std::function<GeoComponentSelection(const QPoint&)>& components);

    /**
     * @brief Takes the job a hover pick would post to the render thread, for tests of a view that
     * is never shown: the job picks with the prim or components override, and posts its result
     * back to the view whenever the test runs it. A null function restores the render thread.
     **/
    void setHoverPickRunnerForTests(const std::function<void(std::function<void()>)>& runner);

    /**
     * @brief Called each time startBackgroundFrame() finds nothing holding the render thread, for
     * tests of a view that has none: there a frame could start. A null function stops the calls.
     **/
    void setFrameStartProbeForTests(const std::function<void()>& probe);

    /**
     * @brief Whether the view can draw and drag @p node's handle, which a provider checks before
     * naming it: a registered handle tool the view cannot draw would enable the node handle tool
     * with nothing to show, and hide a node it can draw. A USDEditTransform's handle is drawn
     * only on a stage, a geometry node's only on geometry and only while it has one to offer (a
     * camera projection GeoUVProject has none). A paint node's handle is its painting: a
     * USDTexturePaint's on a stage, a GeoAttribPaint's on geometry, and a GeoTexturePaint's in
     * either, as the view of it shows the geometry it binds to as a scene.
     **/
    bool drawsHandleOf(const NodePtr& node) const;

    /**
     * @brief Sets the function that names the texture paint node the view paints: one with its
     * settings panel open, or null for none. While it names one and the node handle tool shows
     * it, a left drag with no modifier paints that node through the view's camera, unless the
     * mouse bindings give it to navigation; the other bindings keep their actions. Under any other
     * tool nothing paints, and the brush and paint-through handles are not drawn. Opening the
     * panel switches to the node handle tool. Navigating, and the Bake Paint key, close the
     * session being painted and queue its bake.
     **/
    void setPaintNodeProvider(const std::function<NodePtr()>& provider);

    /**
     * @brief Sets the function that names the GeoAttribPaint node the view paints: one with its
     * settings panel open, or null for none. While it names one, the view shows its Attribute.
     * While the node handle tool shows it too, left or middle drags with no modifier, Shift or Ctrl
     * paint the operation its knobs bind there, unless the mouse bindings give the drag to
     * navigation, and Ctrl+Shift with a left drag or the wheel resizes the brush.
     **/
    void setAttribPaintNodeProvider(const std::function<NodePtr()>& provider);

    /**
     * @brief Reads the GeoAttribPaint node to paint again: one that stops being it ends its open
     * stroke and stops showing its Attribute. Called when a settings panel opens or closes.
     **/
    void refreshAttribPaintTarget();

    /**
     * @brief Sets the function that names the GeoPin node the view pins: one with its settings
     * panel open, or null for none. While it names one whose inputs read, the view looks through
     * its camera, over its Plate input, in wireframe; a left press with no modifier on the surface
     * adds a pin, on a pin drags it and solves the frame, and Delete removes the selected pin.
     **/
    void setGeoPinNodeProvider(const std::function<NodePtr()>& provider);

    // Reads the GeoPin node to pin again. Called when a settings panel opens or closes.
    void refreshGeoPinTarget();

    /**
     * @brief For scripts, in widget pixels: a left press, motion and release as the mouse would
     * give the GeoPin tool. geoPinPress() returns whether the tool took the press.
     **/
    Q_INVOKABLE bool geoPinPress(double x,
                                 double y);
    Q_INVOKABLE bool geoPinMove(double x,
                                double y);
    Q_INVOKABLE bool geoPinRelease();

    // For scripts: a press, motion and release at (x, y) in widget pixels. True when a pin was added.
    Q_INVOKABLE bool geoPinAddAt(double x,
                                 double y);

    /**
     * @brief For scripts: drags pin id from where it shows to (x, y) in widget pixels, in steps
     * motions, then releases. False when the pin does not show or the tool did not take the press.
     **/
    Q_INVOKABLE bool geoPinDragTo(int id,
                                  double x,
                                  double y,
                                  int steps = 4);

    // For scripts: selects pin id, or nothing with -1. False when no pin has that id.
    Q_INVOKABLE bool geoPinSelect(int id);

    Q_INVOKABLE bool geoPinDeleteSelected();

    // For scripts: reads the GeoPin node's inputs again and publishes the natronGeoPin* properties.
    Q_INVOKABLE void geoPinRefresh();

    // For scripts: [x, y] in widget pixels for a plate pixel, and back; empty while no camera is read.
    Q_INVOKABLE QVariantList geoPinPixelToWidget(double px,
                                                 double py) const;
    Q_INVOKABLE QVariantList geoPinWidgetToPixel(double x,
                                                 double y) const;

    /**
     * @brief Where drags of the transform widget on the selection are written. Without one, or
     * while the natronSceneTransformRecordOnly property is true, they are only recorded into the
     * natronSceneTransformDelta property.
     **/
    void setTransformTarget(const std::shared_ptr<SceneTransformTarget>& target);

    // The transform widget's tool, frame and origin (SceneTransform::ToolEnum, SpaceEnum, PivotEnum).
    void setTransformTool(int tool);

    int getTransformTool() const;

    // False for the node handle tool while no node offers a handle, so that its key passes on.
    bool offersTransformTool(int tool) const;

    // Translate, rotate, scale and back to translate; from the select tool, translate.
    void cycleTransformTool();

    void setTransformSpace(int space);

    void setTransformPivot(int pivot);

    /**
     * @brief The selection handles' options, as SceneViewportRenderer has them. The handle scale
     * is also saved as the Viewer 3D Handle Size preference. Refused while a handle is dragged.
     **/
    void setTransformPivotMode(bool pivotMode);

    void setTransformHandleScale(double scale);

    void setTransformPersistent(bool persistent);

    void setTransformDetached(bool detached);

    /**
     * @brief Keys every transform knob the selection's handles drive at the current frame, as one
     * undo step; with none to key, shows a message over the view instead. Returns whether any
     * knob was keyed.
     **/
    bool keyTransforms();

    /**
     * @brief The actions the view's bars and its context menu share, so both always show one state:
     * one per transform tool and per draw mode (named after their script names), the proxy, render
     * and guide purposes, one per lighting mode, and Show Grid. Their shortcuts only show in menus;
     * the keys themselves go through the view's own key handling.
     **/
    const QList<QAction*>& getTransformToolActions() const;
    // One per transform space and per pivot, named after their script names.
    const QList<QAction*>& getTransformSpaceActions() const;
    const QList<QAction*>& getTransformPivotActions() const;
    // Pivot Mode, Persistent Handle and Detached Handle.
    const QList<QAction*>& getTransformOptionActions() const;
    const QList<QAction*>& getDrawModeActions() const;
    const QList<QAction*>& getPurposeActions() const;
    const QList<QAction*>& getLightingActions() const;
    QAction* getShowGridAction() const;
    // Snapping, then its Grid and Increments modes, named snap, snapGrid and snapIncrements.
    const QList<QAction*>& getSnapActions() const;
    // The UV view's snap targets Grid, Pixel, Tile Edge and UV Point, named snapUVGrid, snapUVPixel, snapUVTileEdge and snapUVPoint.
    const QList<QAction*>& getUVSnapActions() const;
    // UV Align U Min, U Max, U Centre, V Min, V Max and V Centre, named after their shortcut ids.
    const QList<QAction*>& getUVAlignActions() const;
    // UV Straighten, keeping the spacing, and UV Straighten Evenly.
    const QList<QAction*>& getUVStraightenActions() const;

    /**
     * @brief Snapping, and its mode, as the Viewer 3D Snap preferences, shared by every scene
     * viewer. A drag snaps to increments while Ctrl is down, and the other way from the preference
     * while the snap hold key is down; isSnapping() says how a drag without Ctrl would snap now.
     **/
    Q_INVOKABLE void setSnap(bool snap);
    void setSnapMode(int mode);
    bool isSnapping() const;
    void setSnapHeld(bool held);

    /**
     * @brief What drags in UV mode snap to while snapping is on, as the Viewer UV Snap
     * preferences. A move snaps the handle's pivot; a turn or scale snaps the selected uv that
     * lies farthest from the pivot, and the whole selection follows it. @p target is "grid",
     * "pixel", "tileEdge" or "point"; setUVSnapTarget() is false, changing nothing, for any other.
     * A pixel resolution of 0 by 0 takes the UV view's texture. natronSceneUVSnapTargets,
     * natronSceneUVSnapGridSpacing and natronSceneUVSnapPixelResolution, the resolution pixel
     * snapping uses or empty when it falls back to the grid, hold the state; natronSceneUVSnapped
     * says what the latest drag move landed on.
     **/
    Q_INVOKABLE bool setUVSnapTarget(const QString& target, bool on);
    Q_INVOKABLE void setUVSnapGridSpacing(double spacing);
    Q_INVOKABLE void setUVSnapPixelResolution(int width, int height);

    // Gives the shared actions the keys bound to them now, for a menu about to show them.
    void refreshActionShortcuts();

    /**
     * @brief Empties menu and fills it with the context menu's Renderer, Look Through, View or
     * Clipping entries as the view stands now, for a bar to rebuild each time its menu opens.
     **/
    void populateRendererMenu(QMenu* menu);
    void populateLookThroughMenu(QMenu* menu);
    void populateViewMenu(QMenu* menu);

    /**
     * @brief Empties menu and fills it with the free view, each camera of the stage to look
     * through, the axis views and the UV view, one of them checked: what the view stands at now.
     **/
    void populateViewControlMenu(QMenu* menu);

    // Whether the view shows the uv layout of the geometry shown in place of the scene.
    bool isUVMode() const;

    // Whether the view is in UV mode editing a GeoUVEdit, whose selection the align and straighten
    // actions edit: its panel is open and the view shows its uvs, as of the last paint.
    bool isUVEditOpen() const;

    // The uv attribute or texcoord primvar asked for, empty for the default one. While a GeoUVEdit
    // or GeoUVFlatten is edited in UV mode the view draws that tool's attribute instead.
    QString getUVAttribute() const;

    bool getShowUVPoints() const;

    // The stretch metric the UV view colours faces by: "off", "area" or "angle".
    QString getUVStretchMode() const;

    // Whether the meshes in 3D show a checker over their texture coordinates.
    bool getUVChecker() const;
    double getUVCheckerOpacity() const;

    // How many inputs the viewer has to choose a UV texture from; 0 before the view has one.
    int getUVTextureInputCount() const;
    int getUVTextureInput() const;
    double getUVTextureOpacity() const;

    /**
     * @brief Empties menu and fills it with the uv attributes and texcoord primvars the geometry
     * shown offers, the one drawn checked, then Show Points.
     **/
    void populateUVAttributeMenu(QMenu* menu);

    /**
     * @brief The view in words: "Free", the path of the camera looked through, or the axis view's
     * name such as "Top".
     **/
    QString getViewDescription() const;
    void populateClippingMenu(QMenu* menu);

    // Called with the context menu before it opens, to add entries the view does not own.
    void setContextMenuExtender(const std::function<void(QMenu*)>& extend);

    // The node whose scene is shown: new cameras are placed near it, in its group.
    void setViewedNodeProvider(const std::function<NodePtr()>& provider);

    /**
     * @brief Sets the function listing the nodes whose settings panels are open. They and the
     * viewed node are asked for display-only guides (NativeEffectBase::getGeoNodeGuides()), drawn
     * over the scene and never part of it. For scripts, natronGeoNodeGuideLayer is the identifier
     * of the layer the guides are authored in, natronGeoNodeGuideNotes what the nodes said of
     * their guides, natronGeoNodeGuideFrame the frame they were built at, and
     * natronGeoNodeGuidePending whether newer guides are being built.
     **/
    void setOpenNodesProvider(const std::function<std::vector<NodePtr>()>& provider);

    /**
     * @brief The Viewer node whose polygon budget knobs the view reads, and what runs an edit of
     * them from the view's menu as one undoable entry. Without a node there is no budget.
     **/
    void setPolygonBudgetKnobs(const std::function<NodePtr()>& viewerNode,
                               const std::function<void(const QString& text, const std::function<void()>& apply)>& edit);

    // Reads the polygon budget knobs again after one changed.
    void refreshPolygonBudget();

    /**
     * @brief The Viewer node whose plate the view shows behind the scene while it looks through a
     * camera (ViewerInstance::getPlateSourceNode()). Its plateChanged() and plateOpacityChanged()
     * refresh the plate.
     **/
    void setPlateViewerNode(const NodePtr& viewerNode);

    /**
     * @brief Fetches the plate's image again when its source, the frame or its upstream changed.
     * Renders off the main thread. A change of the source, or of what it renders, aborts the fetch
     * running; one of the frame only lets it finish and fetches the newest frame after it.
     **/
    void refreshPlate();

    // Shows the viewer's Plate Opacity, without fetching the plate again.
    void refreshPlateOpacity();

    /**
     * @brief What the selection is used for. setOnNodeBlocker says why setOnNode can't take the
     * paths now, or nothing when it can. In the geometry context, creating from the selection
     * calls createFromComponents with the geometry shown, null for none, and the component
     * selection instead of createFromSelection.
     **/
    struct SelectionActions {
        std::function<QString(const QStringList& paths)> setOnNodeBlocker;
        std::function<void(const QStringList& paths)> setOnNode;
        std::function<void(const QStringList& paths)> createFromSelection;
        std::function<void(const GeoDetailConstPtr& detail, const GeoComponentSelection& selection)> createFromComponents;
        // Reselect for Current Node was asked for; commitReselect and cancelReselect answer Enter and Escape while reselecting.
        std::function<void()> reselect;
        std::function<void(const GeoComponentSelection& selection)> commitReselect;
        std::function<void()> cancelReselect;
    };

    void setSelectionActions(const SelectionActions& actions);

    // Shows, and publishes as natronSceneArmedPick, the knob an armed pick writes to, "node.knob";
    // empty when none is armed.
    void setArmedPick(const QString& label);

    // The Camera node that made the camera prim at a path of the shown scene, null for none.
    void setCameraNodeProvider(const std::function<NodePtr(const std::string&)>& provider);

    // Where moves of a locked camera's node are undone.
    void setUndoHistory(UndoHistory* history);

    void setViewMode(SceneViewportRenderer::ViewModeEnum mode);

    void setClipPlanes(const SceneViewportRenderer::ClipPlanes& planes);

    // While locked, navigating through a stage camera moves it, and the end of each move writes
    // its node's knobs.
    void setLockView(bool locked);

    bool isLockView() const;

    /**
     * @brief Locks the view to the camera looked through. From the free camera, it looks through
     * the stage's only camera and locks to it, or offers a menu of the stage's cameras to pick
     * from; with none, the HUD says so and the view stays unlocked.
     **/
    void lockViewToCamera();

    // Looks through the camera at path and locks the view to it.
    void lockViewToCamera(const QString& path);

    // Makes an unconnected Camera node, near the viewed node, that sees what the view shows.
    NodePtr createCameraFromView();

    // Reads the handles of the provided node's op from its knobs, at the shown frame.
    void refreshTransformHandles();

    /**
     * @brief Asks the viewed node and those with open panels for their guides at the shown frame
     * when one of them, the frame or the synced scene changed since last asked. The guides are
     * built off the main thread, a newer request cancelling an older one, and handed to the
     * geometry display once built; the previous guides stay drawn meanwhile.
     **/
    void refreshNodeGuides();

    /**
     * @brief Destroys the renderer's engine and the GPU memory it holds, in this widget's context,
     * and repaints, which makes another. The stage stays: it holds no GPU memory, and making it
     * again would mean syncing the whole scene again. While another delegate renders, only the
     * Storm engine kept behind it goes, and that render goes on. A scene showing live textures is
     * requested again, as the store they live in is emptied alongside, and the repaint waits for
     * that sync. Main thread; never waits for a sync under way, the engine going once it ends.
     **/
    void releaseEngine();

    // The renderer's releaseDeviceUpload(), in this widget's context. Main thread.
    void releaseDeviceUpload();

    /**
     * @brief Calls read with this viewer's draw states, unless an edit of many rows holds them,
     * which returns false at once. Main thread.
     **/
    bool tryReadDrawStates(const std::function<void(const SceneDrawStates&)>& read) const;

    /**
     * @brief This viewer's set draw states and its stage's load set, as a project saves them. A
     * payload whose load failed is kept, so that a file found again loads on reopening, and so are
     * the loads a restore still waits on. Saves the states as the last edit left them and the load
     * rules as the last load commit did, so it waits on neither. Any thread.
     **/
    void saveSceneView(Serialization::SceneViewSerialization* serialization) const;

    /**
     * @brief Puts the saved states in place of this viewer's as one draw state edit, and asks for
     * the saved load set, before the first sync if need be. Both go the way an edit's and a twirl's
     * go: cancelPendingLoads() stops the loads, a later state change cancels the ones it no longer
     * wants, and a load that fails shows on its row. Main thread.
     **/
    void restoreSceneView(const Serialization::SceneViewSerialization& serialization);

    /**
     * @brief Every draw state this viewer sets, effective or remembered, in path order, as the last
     * edit left them. Any thread; never waits on an edit.
     **/
    std::vector<std::pair<std::string, SceneDrawStates::Stored>> getSetDrawStates() const;

    // Puts states in place of every draw state this viewer sets, as one edit. Main thread.
    void replaceSetDrawStates(const std::vector<std::pair<std::string, SceneDrawStates::Stored>>& states);

    // Puts states in place of this viewer's at their paths, as one edit; the others stay. Main thread.
    void mergeSetDrawStates(const std::vector<std::pair<std::string, SceneDrawStates::Stored>>& states);

    // Clears this viewer's states at paths, as one edit; the others stay. Main thread.
    void clearSetDrawStates(const std::vector<std::string>& paths);

    // Whether this viewer sets any draw state, as the last edit left them. Any thread; never waits on an edit.
    bool hasSetDrawStates() const;

    /**
     * @brief Runs edit, an edit of this viewer's draw states, once the worker has matched the graph
     * policy of a sync requested from now on or of rules published from now on, or after a short
     * while at most, so that a graph edit made now and edit show in one frame. Drawing goes on
     * meanwhile with the states and policy the view has. Main thread.
     **/
    void editWithGraphPolicy(const std::function<void()>& edit);

    /**
     * @brief Whether the graph policy of the scene shown may still change the draw states, and so the
     * loads they ask for: a sync whose rules are new has not come back, a match or a load batch with
     * the match after it is under way, its policy has not reached the draw states, or the first
     * frames of a newly viewed node leave the stage out for it. Main thread.
     **/
    bool isDrawPolicyPending() const;

    /**
     * @brief Whether a press, click or drag the stage deferred still has to land: a click or a
     * replayed drag queued, a press under way that has yet to find its handle or prim, or a
     * handle drag's end still to be written. Main thread.
     **/
    bool hasDeferredInput() const;

    // unloadRows(), with *queued set to whether it asked for an unload.
    QString unloadRows(const QStringList& paths, const QString& scope, bool* queued);

    /**
     * @brief For paint benchmarks: publishes the counters publishPaintCounters() does, and what
     * the paint nodes, tile files, image cache and allocator hold. Scripts call it before reading
     * them, since syncs alone may never come. Main thread.
     **/
    Q_INVOKABLE void refreshPaintCounters();

    /**
     * @brief For paint benchmarks: whether the views compare the host texels live paint writes with
     * what their textures held, for natronPenUpHostTexelsChanged. Each comparison reads the texture
     * back and stalls the frame. Main thread.
     **/
    Q_INVOKABLE void countHostTexelsChanged(bool count);

    /**
     * @brief Returns the process' VmRSS in kB before and after malloc_trim(0) as rssBeforeKb and
     * rssAfterKb, and publishes them as natronRssBeforeTrimKb and natronRssAfterTrimKb. Main thread.
     * For paint benchmarks only: the trim stalls the main thread, which the measure needs, since
     * no frame may allocate between the two readings.
     **/
    Q_INVOKABLE QVariantMap measureMallocTrim();

    /**
     * @brief Writes malloc_info() XML, every arena's free chunks by size, to path, creating its
     * directory. Returns false, with nothing written, when it cannot. Main thread.
     **/
    Q_INVOKABLE bool dumpMallocInfo(const QString& path);

public Q_SLOTS:
    /**
     * @brief For scripts: the gprims the geometry's display overrides colour in this view, and the
     * colour one is given at an element, as red, green, blue and interpolation; empty when it has
     * none there.
     **/
    QStringList surfaceColourPrims() const;
    QVariantList surfaceColourAt(const QString& primPath, int element) const;

    // Replaces the selection. A slot, so that scripts reach it through the meta object.
    void selectPaths(const QStringList& paths);

    /**
     * @brief The prims the transform handles sit on, the current one last, as a double click
     * targets them; picked prims alone have no handles. Each prim's owner (see
     * findSceneTransformOwner()) is resolved now. The target is dropped when the node graph's
     * selection becomes another set of nodes than it is now, unless the handles are persistent,
     * and natronSceneEditTarget lists it. Slots, so that scripts reach them through the meta
     * object.
     **/
    void setEditTarget(const QStringList& paths);
    void clearEditTarget();
    QStringList getEditTarget() const;

    // A slot, so that scripts reach it through the meta object; natronSceneFramedBounds then
    // holds the bounds it framed.
    void frameScene();

    // Slots, so that scripts reach them through the meta object. natronSceneViewMode reads "uv"
    // in UV mode, and natronSceneUVAttribute the name drawn.
    void setUVMode(bool on);
    void setUVAttribute(const QString& name);
    void setShowUVPoints(bool show);
    Q_INVOKABLE void setUVStretchMode(const QString& mode);
    // natronSceneUVChecker holds the state.
    Q_INVOKABLE void setUVChecker(bool on);
    // From 0, hidden, to 1, over the UV view's background; natronSceneUVCheckerOpacity holds it.
    Q_INVOKABLE void setUVCheckerOpacity(double opacity);
    // Fits the occupied UDIM tiles, or the 0-1 tile when none is.
    void frameUVTiles();

    // The viewer input whose image the UV view lays on the 0-1 tile, 1 to getUVTextureInputCount(); 0 for none.
    Q_INVOKABLE void setUVTextureInput(int input);
    // From 0, hidden, to 1.
    Q_INVOKABLE void setUVTextureOpacity(double opacity);

    /**
     * @brief Selection of the GeoUVEdit whose settings panel is open, while in UV mode, in the
     * component type the pick mode maps to. @p mode is "replace", "add", "toggle" or "remove".
     * False, changing nothing, when no GeoUVEdit is edited. natronSceneUVSelection* and
     * natronSceneUVHandle* hold the result.
     **/
    Q_INVOKABLE bool uvSelectBox(double u0, double v0, double u1, double v1, const QString& mode);
    // A click at (u, v), with the click tolerance at the current zoom.
    Q_INVOKABLE bool uvSelectAt(double u, double v, const QString& mode);

    /**
     * @brief The Cut and Sew seam tools of the GeoUVFlatten whose settings panel is open: "cut",
     * "sew" or empty for neither. Cut adds the edges picked to its Seams and Sew takes them out,
     * each application one undoable edit. With Quick Selection on a click in either view applies
     * the tool at once; off, edges are picked first and applyUVSeamTool() (Enter) applies it.
     * natronSceneUVSeam* and natronSceneUVSeams hold the state, edges as point-number pairs.
     **/
    Q_INVOKABLE void setUVSeamTool(const QString& tool);
    Q_INVOKABLE QString getUVSeamTool() const;
    Q_INVOKABLE bool isUVSeamToolAvailable() const;
    Q_INVOKABLE void setUVSeamQuickSelection(bool on);
    Q_INVOKABLE bool getUVSeamQuickSelection() const;
    // A click or a box in the UV view with the seam tool; @p mode as for uvSelectAt().
    Q_INVOKABLE bool uvSeamPickAt(double u, double v, const QString& mode);
    Q_INVOKABLE bool uvSeamPickBox(double u0, double v0, double u1, double v1, const QString& mode);
    // Applies the tool to the edges picked in the UV view, else to the 3D view's selected edges.
    Q_INVOKABLE bool applyUVSeamTool();
    // Applies the tool to @p edges, [point, point] pairs of the geometry shown.
    Q_INVOKABLE bool applyUVSeamToEdges(const QVariantList& edges);
    Q_INVOKABLE bool uvSelectAll();
    Q_INVOKABLE bool uvInvertSelection();
    Q_INVOKABLE bool uvClearSelection();
    // Places the handle's pivot until the selection changes.
    Q_INVOKABLE bool setUVPivot(double u, double v);
    // The widget pixel [x, y] of a handle, named as natronSceneUVHandles lists them; empty when not shown.
    Q_INVOKABLE QVariantList uvHandlePixel(const QString& handle);
    // The widget pixel [x, y] where the UV view draws (u, v).
    Q_INVOKABLE QVariantList uvToPixel(double u, double v) const;
    /**
     * @brief The uvs the edited GeoUVEdit's handles work on, as [u, v] by element number of the
     * edited class; an element of no polygon read is an empty entry. Empty when nothing is edited.
     **/
    Q_INVOKABLE QVariantList uvEditUVs();

    /**
     * @brief Moves the selection of the edited GeoUVEdit, as one undoable edit stored in the node.
     * uvAlign() sets the selected uvs' coordinate to the smallest, largest or middle of their
     * range on one axis: @p mode is "uMin", "uMax", "uCentre", "vMin", "vMax" or "vCentre".
     * uvStraighten() moves the points of the selected chain of edges, or of the edges between
     * the selected points or vertices, onto the line fitted through them, spaced evenly with
     * @p even, else each at its place along the line. False, changing nothing and with
     * natronSceneTransformMessage saying why, when no GeoUVEdit is edited or the selection does
     * not suit: nothing selected, a chain that branches, falls apart or closes, or fewer than three points.
     **/
    Q_INVOKABLE bool uvAlign(const QString& mode);
    Q_INVOKABLE bool uvStraighten(bool even);

    /**
     * @brief Pins of the GeoUVFlatten whose settings panel is open, in UV mode. uvPinAt() pins
     * the vertex nearest (u, v), within the click tolerance, at its current uv, or picks the pin
     * already there; uvMovePin() moves row @p row's pin to (u, v) and uvDeletePinAt() removes the
     * pin at (u, v), or the picked one when none is there, each as one undoable edit. False, changing
     * nothing, when no GeoUVFlatten is edited or nothing is there. natronSceneUVPinNode,
     * natronSceneUVPins, natronSceneUVPinSelected and natronSceneUVPinDragging hold the state.
     **/
    Q_INVOKABLE bool uvPinAt(double u, double v);
    Q_INVOKABLE bool uvMovePin(int row, double u, double v);
    Q_INVOKABLE bool uvDeletePinAt(double u, double v);
    // The widget pixel [x, y] of row @p row's pin; empty when it is not drawn.
    Q_INVOKABLE QVariantList uvPinPixel(int row);
    // The uv of every vertex of the geometry the pins apply to, as u, v by vertex number; empty when no GeoUVFlatten is edited.
    Q_INVOKABLE QVariantList uvPinVertexUVs();
    // Whether a pin drag, a write it owes or a sync it asked for is still under way.
    Q_INVOKABLE bool uvPinsBusy();

    // Prim paths. A slot, so that scripts reach it through the meta object.
    void requestLoad(const QStringList& paths, bool withDescendants);

    void requestUnload(const QStringList& paths);

    // Drops the load requests no batch has taken yet; a batch under way finishes.
    void cancelPendingLoads();

    /**
     * @brief This viewer's draw state on a prim path, by script name: bbox, passThrough, geometry,
     * geometryLoad, geometryForced, geometryLoadForced or hide. False if the path or the name is not one. Never edits a stage or waits on Hydra.
     **/
    bool setDrawState(const QString& path, const QString& state);
    void clearDrawState(const QString& path);
    // Clears the rows below path; its own state stays.
    void clearDrawStatesBelow(const QString& path);
    // Clears path and the rows below it, which then follow the graph's policy or the default.
    void resetDrawStatesToGraph(const QString& path);
    /**
     * @brief The same edits on many rows, made as one edit with one change, so nothing is drawn or
     * loaded between rows. setDrawStateOnRows() is false, and edits nothing, if a path or the
     * name is not one.
     **/
    bool setDrawStateOnRows(const QStringList& paths, const QString& state);
    void clearDrawStatesBelowRows(const QStringList& paths);
    void resetDrawStatesToGraphOnRows(const QStringList& paths);
    /**
     * @brief Scoped load, unload and draw state edits on rows, for the scene graph's bulk commands.
     * scope is "selected", the rows themselves; "below", the rows and everything below them; or a
     * kind token (assembly, component, subcomponent or a registered custom kind), the prims of that
     * kind under the rows as walkToKind() finds them: a row of that kind stands for the nearest
     * prims of the kind strictly below it, except for unloadRows(). Each returns what it did as one line for a
     * status line, or an empty string, having done nothing, if a path, the scope or the state is
     * not one, or the scope does not apply.
     *
     * loadRows() with a kind loads down to and including that kind, level by level, and unloadRows()
     * with one unloads the payloads below each prim of that kind; "below" does not apply to
     * unloadRows(), which unloads everything below already. setDrawStateOnRowsScoped() takes a
     * draw state's script name, or "clearBelow" to clear the states below; "below" sets the state on
     * the rows and clears every state below them, in one edit, and does not apply to clearBelow. A
     * kind scope edits the loaded prims of that kind only, and the line counts the unloaded
     * payloads the walk could not look inside.
     *
     * With a kind scope, setDrawStateOnRowsScoped() walks the stage a slice at a time on the main
     * thread, each slice bounded by a time budget and letting go of the stage after it, and makes
     * its edits, as one, once the walk is done. The first slice runs at once: a walk it finishes
     * returns what it did, a longer one what it has found so far, and scopedDrawProgress() reports
     * it from then on. A new call, cancelScopedDraw(), another stage or an edit to the stage stops the
     * walk, which then has changed nothing. Loads between slices do not stop it.
     **/
    QString loadRows(const QStringList& paths, const QString& scope);
    QString unloadRows(const QStringList& paths, const QString& scope);
    QString setDrawStateOnRowsScoped(const QStringList& paths, const QString& state, const QString& scope);
    // Stops the walk of a kind-scoped draw state edit under way, if any; nothing is changed.
    void cancelScopedDraw();
    bool isScopedDrawRunning() const;
    // How long one slice of that walk may run for, in milliseconds; 0 walks one prim per slice.
    void setScopedDrawSliceMs(int ms);
    void clearDrawStates();
    // The state a path resolves to, effective or inherited. Waits for an edit under way.
    QString resolvedDrawState(const QString& path) const;
    /**
     * @brief What a change shows, and what its loads bring in, goes out this many prims per frame; 0
     * shows it at once. Below 0, the default, each frame's batch is sized from what the frames before
     * it cost, so the viewer keeps its frame rate.
     **/
    void setDrawRevealBatch(int prims);
    /**
     * @brief While Storm fills, each presented image admits this many prims into Hydra; 0 or below,
     * the default, sizes each batch from what the frames before it cost.
     **/
    void setDrawFillBatch(int prims);
    /**
     * @brief With NATRON_DRAW_STATE_TIMING=1, traces the frames of the changes that follow, until
     * called with false. Every presented change publishes its record to natronSceneDrawTimings.
     **/
    void setDrawTimingTrace(bool trace);

Q_SIGNALS:

    void selectionChanged(const QStringList& paths);

    void componentSelectionChanged();

    // A GeoComponentEnum.
    void geoPickModeChanged(int mode);

    // From the context menu's Renderer submenu.
    void rendererChanged(const QString& id);

    // Whenever the natronSceneSamples family of properties is published.
    void refineStateChanged();

    /**
     * @brief The draw mode, grid, purposes, lighting, transform tool, space or pivot, renderer,
     * camera looked through, view mode, view lock or automatic clipping changed, by key, menu or
     * bar, or the node being edited (getHandleNode()) changed.
     **/
    void displayStateChanged();

    // The exposure of the camera looked through changed (getRenderer().getCameraExposure()), or
    // the camera did. Queued after the paint that read it.
    void cameraExposureChanged();

    // The renderer's stage holds the latest requested scene, or none (main thread).
    void sceneSynced();

    // Emitted on the main thread after a batch of payload requests is serviced or the waiting ones
    // are cancelled.
    void stageLoadsChanged();

    // A draw state edit has reached the renderer (main thread).
    void drawStatesChanged();

    // Neither isDrawPolicyPending() nor the stage's outstanding loads hold any longer (main thread).
    // May come again while nothing changed.
    void drawPolicySettled();

    // First thing in the destructor, with the renderer still whole (main thread).
    void closing();

    // isOutOfDate() changed (main thread).
    void outOfDateChanged(bool outOfDate);

    // visualiserPaint() changed, after the paint that found it (main thread).
    void visualiserPaintChanged();

    // A sync landed, so the view has taken in newer scene content, possibly while still out of
    // date for later requests (main thread).
    void sceneProgressed();

    // What a kind-scoped draw state edit's walk has done, after each slice and when it ends or
    // stops (main thread).
    void scopedDrawProgress(const QString& text, bool running);

protected:
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    // Offers a pen event at pos, in widget pixels, to the overlay pen handler; whether it took it.
    bool offerOverlayPen(SceneOverlayPenEvent::KindEnum kind, const QPoint& pos, double timestamp);

    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void leaveEvent(QEvent* e) override;
    bool event(QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void focusOutEvent(QFocusEvent* e) override;
    void enterEvent(QEnterEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;

private:
    // The view's context and the present window, made at the first show.
    void ensureView();
    void initializeView();
    void releaseView();
    QOpenGLContext* context() const;
    // Makes the view's context current with the compose target bound.
    bool makeCurrent();
    void doneCurrent();
    GLuint defaultFramebufferObject() const;
    void postCompose();
    // A grab composes whatever the pacing; on screen the present window shows the view.
    void compose(bool forGrab);
    void paintGL();
    // Paints the overlays into an image and hands it to the present window if it differs from
    // the last one; returns whether it did.
    bool paintOverlayImage();
    // The overlays of overlayContent eOverlayContentFull: labels, HUD, paint previews and the rest.
    void paintOverlay(QPainter& painter);
    // What the view shows in UV mode, in place of the scene.
    void paintUV();
    // Reads the uv layouts again, off the main thread, when the geometry or the attribute changed;
    // in UV mode, and in 3D while a stretch heat map or the checker is shown.
    void refreshUVSource();
    // Colours the meshes in 3D from the uv layouts read, off the main thread, while a stretch heat map is shown.
    void refreshStretchOverrides();
    // Shades the meshes read in 3D with the checker over the attribute they were read with, while the checker is on.
    void refreshCheckerOverrides();
    void publishUVState();
    // Fetches the chosen input's image again, off the main thread, when its node, the frame, the display transform or its upstream changed.
    void refreshUVTexture();
    // The UV mode's pan, zoom and framing; true when the event was taken.
    bool uvMousePress(QMouseEvent* e);
    bool uvMouseMove(QMouseEvent* e);
    bool uvMouseRelease(QMouseEvent* e);
    bool uvWheel(QWheelEvent* e);
    bool uvKeyPress(QKeyEvent* e);
    bool uvSeamKeyPress(QKeyEvent* e);
    // Drops the seam tool once no GeoUVFlatten panel is open, and tells the bars when that changes.
    void syncUVSeamTool();
    bool refreshUVSeams();
    bool applyUVSeamEdges(const std::vector<GeoEdge>& numbers);
    // Quick Selection applies @p numbers at once; otherwise they join the picked edges by @p mode.
    bool takeUVSeamPick(const std::vector<GeoEdge>& numbers, int mode);
    void publishUVSeamState();
    void paintUVSeamOverlay(QPainter& painter);
    /**
     * @brief Paints the viewed geometry's labels at their uvs over the UV view, publishing how many
     * as natronSceneUVLabels, per kind as natronSceneUVLabelKinds and, while natronGeoPublishLabels
     * is set, each one's kind, text and uv as natronSceneUVLabelList.
     **/
    void paintUVLabelOverlay(QPainter& painter);
    void paintUVSeams3D(QPainter& painter, const double viewProjection[16]);
    // In UV mode, the attribute of the UV tool feeding the viewed node, which the view draws in
    // place of the one chosen; empty when there is none.
    std::string uvToolSourceAttribute() const;
    // Whether the uv layout drawn now was read from the native attribute @p attribute.
    bool uvDrawnFrom(const std::string& attribute) const;
    // Why a click in UV mode edits nothing while a UV tool's panel is open; empty when it would.
    QString uvToolRefusal() const;
    // Finds the GeoUVEdit edited in UV mode and the geometry it is edited on, refreshing what is
    // drawn as selected; false when none is edited.
    bool refreshUVEdit();
    GeoUVComponentEnum uvEditComponentType() const;
    void applyUVEditPick(const GeoUVSelection& picked, int mode);
    // After the selection changed: the pivot returns to its centre and the highlight is redrawn.
    void uvEditSelectionChanged();
    bool beginUVHandleDrag(const QPointF& pos, Qt::KeyboardModifiers modifiers);
    void dragUVHandle(const QPointF& pos);
    void endUVHandleDrag(bool cancel);
    bool writeUVDrag(bool commit);
    // Adds @p deltas to the edited GeoUVEdit's offsets of @p elements, numbers in the edited class, as one undo step named @p label.
    bool writeUVOperation(const std::vector<GeoIndex>& elements, const std::vector<std::array<double, 2>>& deltas, const QString& label);
    bool refuseUVOperation(const QString& message);
    void writeUVLiveDrag();
    void paintUVEditOverlay(QPainter& painter);
    void publishUVEditState();
    // Finds the GeoUVFlatten whose panel is open and the geometry its pins apply to, refreshing
    // the markers; false when none is edited. Also outside UV mode, for the 3D markers.
    bool refreshUVPins();
    // The row of the pin drawn under the widget pixel, or -1.
    int uvPinAtPixel(const QPointF& pos) const;
    /**
     * Pins the vertex picked at (u, v), or picks the pin already on it; the row, or -1. A new pin
     * is one undo step, unless @p added is given: then it is written as a live value, *added
     * gets the table as it was, and the drag begun on it commits both as one step.
     **/
    int pinUVVertexAt(double u, double v, std::optional<std::string>* added = nullptr);
    bool beginUVPinDrag(const QPointF& pos, int row, const std::string* before = nullptr);
    void dragUVPin(const QPointF& pos);
    void endUVPinDrag(bool cancel);
    bool writeUVPinDrag(bool commit);
    void writeUVPinLiveDrag();
    bool removeUVPin(int row);
    void paintUVPinOverlay(QPainter& painter);
    void paintUVPins3D(QPainter& painter, const double viewProjection[16]);
    void publishUVPinState();
    // What natronSceneViewMode reads.
    QString viewModeProperty() const;
    // The last compose with the overlays over it, as the window shows them, at the view's device
    // pixel ratio; null without one.
    QImage readComposed();
    void onFrameSwapped(quint64 serial, qint64 swappedAtNs, quint64 overlaySequence, qint64 takenAtNs, qint64 swapStartNs);
    void onFrameCopied(quint64 serial);
    // Whether the compose asked for now may run while the window still swaps the frame composed
    // last, rather than wait for that swap.
    bool composesDuringSwap();
    // Delivers to the view an input event that reached the present window, mapped to the view.
    void forwardPresentInput(QEvent* e);

    // Walks on with the kind-scoped draw state edit under way; returns its status line.
    QString stepScopedDraw();

    // Mirrors the error, whether a scene is shown, whether every request is synced, how many
    // engines the renderer made, whether it holds one, its delegate and that delegate's error into
    // the natronSceneError, natronSceneShown, natronSceneSynced, natronSceneEngineCount,
    // natronSceneEngineHeld, natronSceneRenderer and natronSceneRendererError
    // properties, the display settings into natronSceneDrawMode, natronSceneShowGrid,
    // natronSceneShowGuides, natronScenePurposes and natronSceneLighting, and the progressive
    // render's state into natronSceneSamples, natronSceneMaxSamples, natronSceneRefining,
    // natronSceneRefinementStopped, natronSceneRefineConverged, natronSceneRestartCount,
    // natronSceneUploadMs and natronSceneLightingEffective, and the main thread's blocking waits
    // (see SceneViewportRenderer::getMainThreadWaitMs()) into natronSceneMainWaitMs and
    // natronSceneMainWaitMaxMs.
    void publishState();

    // Each gate that keeps a new frame from starting now, into natronSceneFrameHolds.
    void publishFrameHolds();

    void publishRefineState();

    void createDisplayActions();

    /**
     * @brief Checks the shared actions from the view's state, and emits displayStateChanged() if
     * that state differs from the last one announced.
     **/
    void syncDisplayActions();

    /**
     * @brief Greys out the Space and Pivot entries meaningless for the handle shown: a geometry
     * node's has no parent space and no current prim, and without a pivot no pivot to choose.
     **/
    void syncTransformChoices();

    // Gives the node handle tool way to Select once no node offers a handle and no drag holds it.
    void leaveNodeHandleToolWithoutNode();

    /**
     * @brief Takes up a paint node's panel opened since the last paint, which turns the Node Handle
     * tool on, before a press, hover or tool pick is handled: the press paints without waiting for a
     * repaint, and the picked tool is not overridden by the next one.
     **/
    void followOpenedPaintNode();

    /**
     * @brief Hands the pick mode and component selection to the view's guides and highlight, and
     * mirrors them into natronGeoPickMode ("objects", "points", "edges" or "primitives"),
     * natronGeoComponents (whether components are picked), natronGeoSelection (the selection's
     * group pattern, empty for none) and natronGeoSelectionCount.
     **/
    void refreshComponentState();

    // Maps the component selection onto the geometry last synced, for the engine to highlight.
    void refreshComponentHighlight();

    // The faces of the islands selected in the UV view, by prim path, while the 3D view shows the
    // geometry they were selected on; none otherwise.
    std::vector<std::pair<std::string, std::vector<int>>> uvIslandHighlight();

    /**
     * @brief Starts dragging the transform handle at pos (widget coordinates). False if none is there, or with busy set if
     * an edit holds the stage and it can't tell.
     **/
    bool beginHandleDrag(const QPoint& pos, bool* busy = nullptr);

    void dragHandle(const QPoint& pos);

    void endHandleDrag();

    void highlightHandleAt(const QPoint& pos);

    // The pointer moved to pos with no button down: the hover highlight is picked again when due.
    void hoverMoved(const QPoint& pos);

    // Picks what a click at the pointer would, for the hover highlight, if a pick is due.
    void pickHover();

    // Clears the hover highlight; with suspend, none is picked until the next release.
    void clearHover(bool suspend);

    // Schedules the next hover pick in delayMs, none for a negative delay.
    void scheduleHover(int delayMs);

    /**
     * @brief Posts the hover pick at @p pos to the render thread, which hands its result to
     * onHoverPicked(). False when it picks on this thread instead, or, with @p busy set, when the
     * render thread can't take it now.
     **/
    bool postHoverPick(const QPoint& pos, bool* busy);

    /**
     * @brief postHoverPick() for a component pick of the faces or edges at @p pos: the render
     * thread runs its engine passes, and the main thread maps their hits once they are back.
     * Points are picked on this thread, as is everything with no render thread.
     **/
    bool postComponentHoverPick(const QPoint& pos, bool* busy);

    /**
     * @brief Sends @p pick to the render thread, or the test runner, as the one hover pick in
     * flight. It returns what shows its result, which runs on this thread if the result is still
     * current when it comes back.
     **/
    void sendHoverPick(const std::function<std::function<void()>(bool*)>& pick);

    // The hover pick sent with ticket came back from the render thread, having run for costMs.
    void onHoverPicked(const std::function<void()>& show, bool busy, unsigned long long ticket, int costMs);

    void showHover(const SceneHoverShape& shape, const std::string& prim, const QString& text);

    // Whether a hover pick in flight defers a pick asked for now, which then comes back busy.
    bool hoverPickDefers(bool* busy) const;

    /**
     * @brief Whether a hover pick has to wait before it is posted: pickMustWait(), or a finished
     * frame not yet shown, whose paint the pick would hold. Waiting, it is owed a turn before the
     * next frame starts.
     **/
    bool hoverPickMustWait();

    // Writes the change of the op handle drag under way to its node, as one undo step.
    bool commitOpHandleDrag(const SceneTransform::Change& drag);

    /**
     * @brief Draws handles on the frame of the picked components' first piece, as the GeoEdit's
     * transform space sets it, while the view shows a GeoEdit node whose edits apply to the
     * geometry shown, and none otherwise.
     **/
    void refreshComponentHandles();

    // Colours the points the component drag under way reaches by their weight, when it has a soft radius.
    void showComponentFalloff();

    /**
     * @brief Writes the component drag under way, by change, to its GeoEdit's edits: each piece
     * follows the handles in its own frame, or moves along its normals for the peak handle. With
     * @p commit, as one undo step (restoring the edits from before the drag when change moves
     * nothing), else without one, as a live preview. True if a commit wrote an edit.
     **/
    bool writeComponentDrag(const SceneTransform::Change& change, bool commit);

    /**
     * @brief The geometry node handle the tool picks: the open panel's node for the node handle
     * tool; otherwise a selected node with handles for the tool, else for the targeted components
     * the nearest GeoTransform whose group is exactly them, else a handle at their centre with
     * @p creates set, for a GeoTransform made on release.
     **/
    bool resolveGeoHandle(NodePtr* node, GeoNodeHandle* handle, bool* creates) const;

    // Draws the handle resolveGeoHandle() finds, and none otherwise. Picked GeoEdit components'
    // own handles take precedence. The resolution is kept until the view, the selection, the
    // tool, the frame or the nodes it read change.
    void refreshGeoHandles();

    // Remembers the handle and the knobs it binds as they are when its drag starts.
    void beginGeoDrag();

    // Writes the component or geometry handle drag's latest move as a live preview once the
    // scene has synced the last such write, else arms the write timer for when it may.
    void writeLiveDrag();

    /**
     * @brief Writes the geometry handle drag under way, moved by change, to the knobs it binds,
     * auto-keying animated ones: with @p commit as one undo step, creating the GeoTransform first
     * when the drag makes one, else without one, as a live preview. A change that moves nothing
     * restores what the drag wrote. True if a commit wrote an edit.
     **/
    bool writeGeoDrag(const SceneTransform::Change& change, bool commit);

    /**
     * @brief The knob values the geometry handle drag under way gives for change, with the
     * recentring values merged in. False, with none, when the change moves nothing.
     **/
    bool computeGeoDragValues(const SceneTransform::Change& change, std::vector<GeoHandleKnobValue>* values) const;

    // Moves the served geometry by the node's answer for change; false when the node can't answer,
    // and busy set when the stage was held, so the move is owed.
    bool previewGeoDragMove(const SceneTransform::Change& change, bool* busy);

    /**
     * @brief Mirrors the handles drawn into natronSceneTransformHandles (handle, x, y in widget
     * coordinates) and natronSceneTransformFrame (origin and axes). publishState() mirrors the
     * widget's tool, frame and origin into natronSceneTransformTool, natronSceneTransformSpace and
     * natronSceneTransformPivot.
     **/
    void publishTransformState();

    /**
     * @brief Resolves the selected nodes against the viewed scene into natronSceneTransformNodes,
     * gives the renderer the prims of those the handles move, and says why a selected node that
     * cannot be moved has none. Kept while a handle is dragged.
     **/
    void refreshSelectedNodeTargets();

    // The node that places each path in the viewed scene, null for one that no node places.
    std::vector<NodePtr> findEditTargetOwners(const std::vector<std::string>& paths) const;

    // Targets paths, whose owners are given, and keeps the target while the node graph's
    // selection is the set it is now.
    void applyEditTarget(const std::vector<std::string>& paths, const std::vector<NodePtr>& owners);

    // Drops the edit target without repainting, as a paint may.
    void resetEditTarget();

    // Keeps what a click is about to replace, for a double click to target.
    void rememberSelectionBeforeClick();

    /**
     * @brief What a double click's release does with the prim it hit, empty for none: the
     * selection before the first click if it held the prim, the prim last, else the prim alone,
     * becomes the selection and the edit target, and the edit target handler is told its owners.
     **/
    void targetPrimClicked(const QString& hit);

    // The same for components picked in the geometry context.
    void targetComponentsClicked(const GeoComponentSelection& hit);

    // Targets the shown geometry's selection, the whole geometry when empty, and tells the edit
    // target handler the GeoTransform that already transforms exactly it.
    void targetGeometry(const GeoComponentSelection& selection);

    // Mirrors snapping into natronSceneSnap, natronSceneSnapHeld and natronSceneSnapMode, and the natronSceneUVSnap* properties.
    void publishSnapState();
    // The UV snap preferences, with the pixel resolution in effect and the tolerance at the current zoom.
    GeoUVSnapSettings uvSnapSettings() const;
    // Rounds the UV handle drag's change so its reference point lands on a snap target.
    void snapUVHandleChange(double* change, double* second);

    // Forgets the mouse gesture under way.
    void clearGesture();

    /**
     * @brief Offers a Ctrl+left press at pos (widget coordinates) to the painted node as its clone
     * source. True when the node took it, the gesture then cleared; the caller accepts the event.
     **/
    bool pressSetsCloneSource(const QPointF& pos, Qt::MouseButton button, Qt::KeyboardModifiers modifiers);

    /**
     * @brief Begins a stroke on the painted node at pos (widget coordinates) with pressure. False
     * when no node is painted or its tool is not a brush.
     **/
    bool beginPaint(const QPointF& pos, double pressure, double timestamp);

    /**
     * @brief With a brush picked and the cursor over the view, asks the Direct painted node to ready
     * a pen-down through the view's camera; once the camera stops moving, to draw its depth map again.
     * Another painted node, or a tool that is no brush, cancels what was asked of the last one.
     **/
    void maybePreparePaint();
    // Tells the node maybePreparePaint() asked that this view drew what its preparation left. Polled.
    void checkPaintPrepareShown();

    void continuePaint(const QPointF& pos, double pressure, double timestamp);

    void endPaint();

    // Closes the painted node's session, queueing its bake: the camera moved, or Bake Paint.
    void closePaintSession();

    // Follows the painted node: connects to its baker's progress, drops the overlays of another node.
    void followPaintNode();

    // Asks for refreshPaintOverlays() at most every 100 ms.
    void schedulePaintRefresh();

    /**
     * @brief Renders the strokes of the session being painted, and of the closed ones whose bake
     * has not landed, into the images paintGL() draws over the view. A closed session's image is
     * kept as it was painted and dropped when its bake lands. The rendering runs on a worker, one
     * refresh at a time; the images are swapped in here when it ends.
     **/
    void refreshPaintOverlays();

    // Draws the unbaked buffers, brush ring and bake progress; paintGL(), inside its painter.
    void drawPaintOverlays(QPainter& painter, bool poseKnown, const SceneViewportRenderer::CameraPose& pose);

    /**
     * @brief Draws the preview of the painted node's active paint-through input and, in Screen
     * mode, its handles. Asks for a refresh when the preview shown or rendering is not of the
     * current state, and aborts a render whose camera the view has left.
     **/
    void drawPaintThroughPreview(QPainter& painter, bool poseKnown, const SceneViewportRenderer::CameraPose& pose);

    // Begins dragging the paint-through handle under pos (widget coordinates); false when none is there.
    bool beginPaintThroughDrag(const QPointF& pos);

    void dragPaintThrough(const QPointF& pos);

    // Ends the handle drag, writing the placement as one undo step when commit is set and it moved.
    void endPaintThroughDrag(bool commit);

    // Whether navigation moves the camera looked through, not the free camera.
    bool navigatesLockedCamera() const;

    // Unlocks the view once it no longer looks through a camera, writing a move of the camera under
    // way, so a later look-through starts unlocked.
    void endLockOutsideLookThrough();

    // Leaves the camera looked through for the free perspective view, whatever view the free camera
    // had before the look-through.
    void fallBackToFreeView();

    // Applies the framing bounds; a look-through the framing ends on a camera the stage no longer
    // has falls back to the free view.
    void applyFrameBounds(const SceneViewportRenderer::FrameBounds& bounds);

    // The framing the view gets when its scene first has bounds. A tool's own camera, looked
    // through before then, is no choice the framing may undo.
    void applyFirstFraming(const SceneViewportRenderer::FrameBounds& bounds);

    // Starts moving the locked camera's node. False, with the HUD saying why, when it has none.
    bool beginCameraLock();

    // Applies a tumble or pan drag of delta pixels, or a dolly by dollyFactor, to the locked camera.
    void moveLockedCamera(int navigation, const QPoint& delta, double dollyFactor);

    // Writes the move to the camera's node as one undo step.
    void endCameraLock();

    void showContextMenu(const QPoint& globalPos);

    // The menu of the transform handle's options, for a right click on the handle.
    void showHandleMenu(const QPoint& globalPos);

    // Shows message over the view for a few seconds.
    void showTransformMessage(const QString& message);

    /**
     * @brief Main thread: hands the guides and notes the request serial made at frame to the
     * geometry display, unless a later request was made since.
     **/
    void applyNodeGuides(U64 serial,
                         double frame,
                         std::vector<std::pair<std::string, GeoDetailConstPtr>> guides,
                         const QStringList& notes);

    // A menu of the cameras at paths, under the pointer: the one picked is looked through, locked.
    void showLockCameraMenu(const std::vector<std::string>& paths);

    // Queues payload for the worker; the error shown once it is synced. keepsFrame lets a frame
    // rendering the stage go on, for a payload that likely leaves the stage as it is.
    void requestSync(const ScenePayload& payload, const QString& error, bool keepsFrame = false);

    /**
     * @brief Main thread: the worker synced request serial, with error set on failure. Drawing
     * waits for the worker's match awaitedMatch, if not 0, before it shows the stage.
     **/
    void onSynced(U64 serial, bool ok, const QString& error, const SceneViewportRenderer::FrameBounds& bounds, U64 awaitedMatch);

    // Puts a framing on the worker. selection is empty for the scene.
    void requestFraming(const std::vector<std::string>& selection);

    void onFramingComputed(U64 id, const SceneViewportRenderer::FrameBounds& bounds);

    // Main thread: starts the frame that takes in a stage change, if one is due and can start.
    void startBackgroundFrame();
    // rows: how many rows the edit brings in, which sends a large one to the worker.
    void editDrawStates(const std::function<SceneDrawDelta(SceneDrawStates*)>& edit, std::size_t rows = 0);
    void editDrawStateRows(const std::vector<SceneDrawRowEdit>& edits);
    void deliverDrawChange(const SceneDrawChange& change);
    // Main thread: the graph policy the scene's draw rules, of the generation given, matched; matchId
    // numbers the worker's matches and serial is the sync matched for, both 0 for one after loads.
    void onDrawRulesMatched(U64 generation, U64 matchId, U64 serial, const SceneDrawStates::PolicyStates& policy);
    // Main thread: the worker's match matchId was cancelled and hands over no policy.
    void onDrawRulesMatchDropped(U64 matchId);
    void noteDrawPolicySettled();
    // Main thread: frames leave the stage out until the worker's match matchId lands and its policy
    // is in the draw states, for kPolicyHoldMs at most.
    void holdStageUntilMatch(U64 matchId);
    void runPolicyEdits();
    void releasePolicyHoldIfDone();
    void releasePolicyHold();
    void wakeLoadsAskedBeforeStage();
    // A restore's load set stops standing in for loads the stage has yet to take.
    void forgetRestoredLoads();
    void publishDrawStats();
    void publishBudget();
    void onCameraIdle();
    void editPolygonBudgetKnob(const char* name, const QString& text, double value);
    void addPolygonBudgetMenu(QMenu* menu);

    void onBackgroundFrameDone();

    // Main thread: turns the widget's updates off while the render thread has work, and back on,
    // asking for the paint held back and carrying out a resize held back, once it has none. A
    // frame running for a view the camera or size has left ends at its next pass.
    void refreshPaintHold();

    // Main thread: starts the frame a paint asked for, once the compose of that paint is swapped.
    void startOwedFrame();

    // Main thread, the widget's new context current: has the render thread make its context, or
    // make it again, sharing that one, any old engine going first, without waiting for it.
    void rebuildRenderContext();

    // Main thread: the render thread made its context for the widget context numbered
    // shareGeneration, of share group group, or could not if group is null.
    void onRenderContextRebuilt(U64 shareGeneration, QOpenGLContextGroup* group);

    // Main thread: the render thread released the engine for releaseEngine().
    void onEngineReleased();

    // Main thread, without a render thread: an engine release or a renderer switch that found the
    // viewer lock held, tried again.
    void serviceOwedEngineWork();

    // Main thread: the render thread took in draw changes posted to it.
    void onDrawChangesTakenIn();

    /**
     * @brief Main thread: something that kept a frame from starting has let go. Every such end comes
     * here, so that once the last one goes a frame starts, or the paint asked for owes one: nothing
     * else asks again, and the view would keep what it last showed, the background included.
     **/
    void onFrameHoldCleared();

    // Main thread: asks for the paint that shows the frame on the GPU once the render thread has
    // found it finished. Makes no context current.
    void pollPresent();

    // Main thread: the render thread has switched to the renderer id for the switch numbered serial.
    void onRendererSwitched(const QString& id, U64 serial);

    // Main thread: the load thread's round loadRound committed its batch, leaving the stage at
    // loadEditCount, and matched the rules after it.
    void onStageLoadsServiced(const SceneViewportRenderer::FrameBounds& bounds, U64 loadEditCount, U64 loadRound);
    // Whether a pick has to wait for a background frame, which this starts if it is due.
    bool pickMustWait();

    // Main thread: something that held the stage has let go; carries out the input that found it held.
    void serviceDeferredInput();
    // Main thread: a queued pick waits for the stage to be drawn; asks for the frame or retry that
    // brings it.
    void awaitFill();

    // Runs fn with the engine's context current, on whichever thread that context lives.
    void runWithEngineContext(const std::function<void()>& fn);

    // Main thread: SceneViewportRenderer::pickComponents() of a width x height view, prepared here
    // and run where the engine's context lives.
    std::vector<GeoViewerLayer::ComponentHit> pickComponentsOnEngine(GeoComponentEnum type, int x0, int y0, int x1, int y1, int width, int height,
                                                                     bool nearest, bool* busy);

    // Clears the framebuffer to the background if it has no scene, and has the overlays show the
    // composing status alone.
    void paintComposingStatus();
    void paintComposingStatusText(QPainter& painter);
    void noteBlankPaint();
    void notePresent(const char* branch);

    // What keeps the frame shown from being the frame of the view's state, eStaleWorkNone when it is.
    enum StaleWorkEnum {
        eStaleWorkNone,
        eStaleWorkLoading,
        eStaleWorkBudget,
        eStaleWorkDrawStates,
        eStaleWorkScene,
        eStaleWorkRendering
    };

    StaleWorkEnum staleWork() const;

    // The stale cue's line for work, empty for eStaleWorkNone.
    QString staleWorkText(StaleWorkEnum work) const;

    // Puts the stale cue's widgets over the view, and hands them the cue to draw.
    void placeStaleCue();

    void publishGeoBounds();

    /**
     * @brief For scripts: the guide prims of the geometry display as natronGeoGuides (name to
     * count, width and points version), the labels painted of each kind as natronGeoLabelKinds,
     * their line height as natronGeoLabelHeight and, while natronGeoPublishLabels is set, each
     * label's kind, text and position as natronGeoLabelList.
     **/
    void publishGeoMarkers(const GeoLabelPaint& paint);

    // Publishes natronGeoPick for the selected prims and the geometry synced last.
    void publishGeoPick();

    // Emits outOfDateChanged() when isOutOfDate() has changed since the last call.
    void publishOutOfDate();

    // The counters a paint benchmark reads: syncs, their last duration, and what the live textures and paint pages hold.
    void publishPaintCounters();

    // The plate as natronPlate* properties, for GUI tests.
    void publishPlate();

    // What refreshPaintCounters() adds to publishPaintCounters(), too costly for every sync.
    void publishPaintAttribution();

    // Where the last stroke's paint time went, and pen-up to its last frame carrying a patch.
    void publishStrokePhases();

    // Publishes the dab-to-display timings of the stroke that just ended, or clears them at pen-down.
    void publishStrokeTiming(bool finished);

    bool isComposing() const;

    // Main thread, outside a paint: Scene Default's switch to the renderer the prim now names. With
    // a render thread the switch is posted there and onSceneRendererFollowed() takes its outcome.
    void followSceneRenderer();

    // Main thread: the render thread has followed the scene's renderer for followSceneRenderer().
    void onSceneRendererFollowed(bool changed, bool busy);

    /**
     * @brief Publishes the delegate rendering and emits rendererChanged() if it changed. Never from
     * paintGL(): the render row it shows or hides resizes this widget.
     **/
    void publishActiveRenderer();

    // Syncs the payload again when the delegate rendering now draws native geometry another way.
    void restageGeometry();

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEVIEWPORT_H
