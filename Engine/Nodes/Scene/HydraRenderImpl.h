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

#ifndef Engine_Nodes_Scene_HydraRenderImpl_h
#define Engine_Nodes_Scene_HydraRenderImpl_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/HydraDeepBuffer.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderTimeline.h"
#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/framing.h>

PXR_NAMESPACE_OPEN_SCOPE
class UsdImagingGLEngine;
class UsdImagingGLRenderParams;
PXR_NAMESPACE_CLOSE_SCOPE

#ifdef NATRON_HAVE_GPU
namespace gpu {
class GpuRecordContext;
}
#endif

PXR_NAMESPACE_OPEN_SCOPE
class UsdImagingGLEngine;
PXR_NAMESPACE_CLOSE_SCOPE

NATRON_NAMESPACE_ENTER

#ifdef NATRON_HAVE_GPU
struct GpuImageView;
class RectI;
class UtilityDeviceResource;
class MtlxColour;
class Project;
#endif

class MtlxColour;
class Project;

struct SceneStageSnapshot;

/**
 * @brief USDRender's Storm render: a composed stage seen through a camera, read back from GL into
 * CPU buffers per AOV.
 *
 * Every render runs on one dedicated thread that owns the one GL context (HydraGLContext) all
 * of them use, and callers wait for theirs. Storm's GL objects (HgiGL, its buffers, textures and
 * programs) belong to the context that created them and an engine must render where it was
 * made, a GL context is current on at most one thread at a time, and Storm makes no promise that
 * two engines can render at once in one process; serializing on one context is what it supports.
 * The GPU, not the calling threads, bounds the throughput anyway. The thread's Storm work runs
 * in StormGLSections, as the scene view's on the main thread does, since every HgiGL of the
 * process shares one garbage collector.
 *
 * Each owner (a USDRender node) keeps one SceneStage and one UsdImagingGLEngine there between
 * renders, all engines sharing the thread's one HgiGL. A render syncs the owner's stage to the
 * request's scene, so that a frame whose stack is unchanged only moves the time and an edit
 * upstream reaches Storm as the change notices of the layers it swapped, and the engine keeps its
 * buffers, shaders and textures. Stage and engine go when the owner is released, when every one is
 * (releaseAll), and, least recently used first, while the engines' GPU memory is over the budget.
 *
 * Those stages read the scene's layers outside any SceneWriteBarrier::ReadScope, so the thread is
 * a participant of the barrier: a write waits for the job it is running and holds back the next.
 *
 * Every other Hydra render delegate (RenderDelegates) renders on a second thread with no GL at
 * all: its engines are made by plug-in id with the GPU off, their AOVs are CPU buffers read back
 * as they are, and they count against no GPU budget. A slow CPU render so never holds up Storm,
 * and between its passes it lets barrier writes through. An owner's engine lives on the thread of
 * the delegate it last rendered with; a render with another delegate drops it there.
 **/
namespace HydraRender {
// How the camera's aperture is conformed to the output format (CameraUtilConformWindow).
enum FitModeEnum {
    // The aperture fills the format: it is cropped to the format's aspect (CameraUtilCrop).
    eFitModeFill = 0,
    // The aperture's width is kept and its height follows the format (CameraUtilMatchHorizontally).
    eFitModeHorizontal,
    // The aperture's height is kept and its width follows the format (CameraUtilMatchVertically).
    eFitModeVertical,
    // The aperture grows to the format's aspect, so all of it is seen (CameraUtilFit).
    eFitModeExpand
};

/**
 * @brief The frustum of the UsdGeomCamera at cameraPath on stage at time, its aperture conformed
 * to aspect (the format's width over height, pixel aspect included) per fit. False, with *error
 * naming the path, if no camera is there.
 **/
bool cameraFrustum(const PXR_NS::UsdStageRefPtr& stage,
                   const PXR_NS::SdfPath& cameraPath,
                   PXR_NS::UsdTimeCode time,
                   double aspect,
                   FitModeEnum fit,
                   PXR_NS::GfFrustum* frustum,
                   std::string* error) WARN_UNUSED_RETURN;

// Every UsdGeomCamera prim on stage, in traversal order.
std::vector<PXR_NS::SdfPath> cameraPaths(const PXR_NS::UsdStageRefPtr& stage) WARN_UNUSED_RETURN;

/**
 * @brief Whether a delegate can render through the prim at cameraPath on stage: a UsdGeomCamera
 * that is active, loaded and defined, and not an instance proxy. False, with *error naming the
 * path and what it lacks, otherwise.
 **/
bool renderableCamera(const PXR_NS::UsdStageRefPtr& stage,
                      const PXR_NS::SdfPath& cameraPath,
                      std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief What an engine renders through. With a camera, the delegate reads that UsdGeomCamera of
 * the stage it renders, shutter, lens and clipping range included, and conforms its aperture to
 * the width x height image of pixels pixelAspect wide per fit; frustum must then be the frustum
 * cameraFrustum() gives for it, the one depth is read back through. Without one, the delegate
 * renders through frustum alone, as a free camera with a closed shutter.
 **/
struct EngineCamera {
    PXR_NS::SdfPath camera;
    FitModeEnum fit = eFitModeExpand;
    // The width of a pixel over its height, the format's. The framing the delegate is given
    // conforms to the frustum's aspect instead, which a proxy's rounded size can differ from.
    double pixelAspect = 1.;
    PXR_NS::GfFrustum frustum;
    int width = 0;
    int height = 0;
    // The width x height image's framing, as framing() gives, the frustum framing its display
    // window; the whole image when not valid. Its pixel aspect is setEngineCamera()'s to set.
    PXR_NS::CameraUtilFraming framing;
};

/**
 * @brief Points engine's next render at view. *throughCamera holds whether the engine renders
 * through a scene camera, false for a new engine: going from one to a free camera takes the
 * camera path and the window policy off the engine.
 **/
void setEngineCamera(PXR_NS::UsdImagingGLEngine* engine,
                     const EngineCamera& view,
                     bool* throughCamera);

/**
 * @brief The primId value of a prim path, as Cryptomatte makes its IDs: MurmurHash3_x86_32 of the
 * path's text with seed 0, whose bits, when they would make an infinity, NaN or denormal float,
 * have the lowest exponent bit flipped. Never 0, the value of pixels that hit nothing.
 **/
std::uint32_t primPathHash(const std::string& path) WARN_UNUSED_RETURN;

// The hash's bits as a float, the value primId.id holds.
float hashToFloat(std::uint32_t hash) WARN_UNUSED_RETURN;

// An AOV asked of the delegate on top of the ones every render has.
struct Aov {
    PXR_NS::TfToken name;
    // The descriptor's aovSettings the delegate gets for it (HdAovDescriptor::aovSettings).
    PXR_NS::VtDictionary settings;

    bool operator==(const Aov& other) const
    {
        return (name == other.name) && (settings == other.settings);
    }
};

// An AOV's pixels, as many floats per pixel as its HdFormat has components.
struct AovPlane {
    PXR_NS::TfToken name;
    int channels = 0;
    // Empty when the request's aovPixels leaves the AOV out.
    std::vector<float> pixels;
};

// One of the passes a Storm frame is averaged from.
struct SubSample {
    PXR_NS::UsdTimeCode time;
    // The camera at time, as cameraFrustum() gives a scene camera's. A free camera renders
    // through it; a scene camera is read at time by Storm itself, so for one only the last pass's
    // is read, converting its depth back to distances.
    PXR_NS::GfFrustum frustum;
    // Where in its pixel the pass samples, in pixels of the request's width and height from the
    // pixel's centre, x to the right and y down the image.
    PXR_NS::GfVec2d jitter;

    bool operator==(const SubSample& other) const
    {
        return (time == other.time) && (frustum == other.frustum) && (jitter == other.jitter);
    }
};

struct Request {
    // Whose stage and engine render it. A request of the owner's last render with the same stack,
    // time, camera, size, headlight and purposes, and no barrier write since, reuses that render, so the
    // planes of a frame asked for one by one cost one Storm render.
    const void* owner = nullptr;
    // The project view the frame is for. Each view of an owner keeps its own frame on the device, so
    // views rendered in turn, as a stereo pair is, do not render each other's frame again.
    int view = 0;
    ScenePayload scene;
    PXR_NS::UsdTimeCode time;
    PXR_NS::GfFrustum frustum;
    int width = 0;
    int height = 0;
    // The scene camera rendered through, as EngineCamera: frustum is then its frustum at time per
    // fit and pixelAspect. A path renderableCamera() rejects fails the render. Empty for a free
    // camera.
    PXR_NS::SdfPath camera;
    FitModeEnum fit = eFitModeExpand;
    double pixelAspect = 1.;
    // The camera's linear exposure scale: the light read back, in rgba, the colour plane and the AOVs
    // AovLayers::isLight() names, is multiplied by it. The deep data is not, as its samples are shared with
    // the delegate. Storm's own compensation is on by default, so a request that sets this turns off its
    // enableExposureCompensation setting too.
    double exposureScale = 1.;
    // Whether a light at the camera lights the scene too. Without it, only the scene's own lights
    // do, and a scene with none renders its lit surfaces black.
    bool headlight = false;
    // Which prims of a purpose other than default are drawn. Default-purpose prims always are.
    bool showRender = true;
    bool showProxy = false;
    bool showGuides = false;
    // The render delegate's plug-in id. One that is not installed or cannot render here fails the
    // render with an error naming it, before any engine is made: there is no fallback.
    std::string renderer = kRenderDelegateStormId;
    // Polled on the calling thread while any delegate renders; true cancels the render: Storm's
    // between its passes, a path tracer's at once where its delegate can stop its threads, the stop
    // waiting for what cannot be interrupted, and otherwise once the Render() call under way
    // returns, when its engine is dropped. A request without one renders until its delegate
    // converges, however long that takes.
    std::function<bool()> aborted;
    // The part of aborted that is safe to call from any thread, such as an atomic flag. render()
    // reads it on the render thread before each pass, so a cancel stops the next pass at once
    // instead of when aborted is next polled. Empty for none.
    std::function<bool()> abortedAnyThread;
    // Called from any thread once the render is cancelled: true when the one watching ended it, so the owner's
    // engine goes with its session, a delegate's render process included, where an ordinary cancel keeps a refining
    // engine to continue from. Empty for never.
    std::function<bool()> endsSession;
    // The threads a CPU delegate's engine may render on; any count when 0. Cycles and MoonRay take it
    // when an engine is made, so a count following the pool's load would remake them on each change:
    // callers pass one from the thread preferences (AppManager::getStableNCPUsForEffect()). Every
    // Cycles session of the process shares one count, the one asked for last (getCyclesThreads()):
    // a change of this asks for it, and the Cycles engines made under another, the viewers'
    // included, are made again.
    int threads = 0;
    // The planes render() returns from a delegate that renders on the CPU, as bits 1 << PlaneEnum; the others'
    // vectors are left empty, unconverted. Every plane by default; the windows ignore it.
    unsigned int planes = ~0u;
    // The delegate's settings (UsdImagingGLEngine::SetRendererSetting) that differ from its
    // defaults. The owner's engine is made again when they change: Cycles restarts a converged
    // render only for some of its settings.
    std::map<std::string, PXR_NS::VtValue> settings;
    // The AOVs to render besides color, depth, primId, instanceId and the normal. A change of them
    // makes the owner's engine again.
    std::vector<Aov> aovs;
    // The AOVs every render has that RenderVars name, by the delegate's name of each, with the
    // settings those give them, if any. A change of them makes the owner's engine again.
    std::vector<Aov> builtInAovs;
    // The aovs whose pixels the result carries, every one's when unset. The others come back with
    // their channel count and no pixels: converting each pass of a large frame costs time and memory
    // a render asked for a few of its layers does not need.
    std::optional<std::set<PXR_NS::TfToken>> aovPixels;
    // Whether the result carries deepFlat, which costs a copy of the deep AOV's pixels. No node asks for it: it is how
    // a test holds Cycles' samples to the pixels Cycles composited from them, as the engine's buffers are not
    // reachable past HydraRender.
    bool deepFlat = false;
    // The camera's shutter:open and shutter:close, in frames relative to time.
    double shutterOpen = 0.;
    double shutterClose = 0.;
    // The camera's frustum at times within shutterInterval(*this), relative to time and increasing.
    // Empty for a camera that does not blur: its frustum is frustum throughout.
    std::vector<std::pair<double, PXR_NS::GfFrustum>> cameraMotion;
    // Storm only, ignored by the other delegates: the passes whose colours are averaged into the
    // frame, rendered in order. Depth, primId and the other AOVs are the last pass's, never
    // averaged, so the last should have no jitter. Empty renders the frame once, at time through
    // frustum.
    std::vector<SubSample> subSamples;
    // Pixels of width and height beyond the frustum's frame on each side. The frustum frames the
    // image within them and the delegate carries its projection on into them, as a framing whose
    // data window is larger than its display window asks.
    int overscanLeft = 0;
    int overscanBottom = 0;
    int overscanRight = 0;
    int overscanTop = 0;
    // Whether someone waits to see the render, as a viewer does: Natron Utility then keeps its GPU submissions
    // short rather than sized for throughput, and no bound on a silent or stalled delegate ends the render, which
    // the one watching cancels.
    bool interactive = false;
    // For an interactive request, called on the caller's thread while the render runs: with a warning once the
    // machine is low on memory, with an empty one once it is not, and at the render's first check either way. A
    // request that is not interactive fails instead, on any delegate.
    std::function<void(const std::string& warning)> memoryWarning;
    // Whether the caller takes a frame the delegate has not finished and asks again for the rest, as the viewer
    // does for the frame on screen: Natron Utility then returns after the next pass it shows, Cycles once its sample
    // count passes the count last returned, and MoonRay once its count does or a new image arrives, rather than at
    // convergence. Only with interactive.
    bool refine = false;
    // With refine, whether a frame left refining is returned as it stands, at the samples or passes it was last
    // returned at, rather than taken to its next pass, whatever the sequence. A frame not refining renders as without.
    // A delegate that can pause, as Cycles and MoonRay do, is paused on the frame held until a request renders again;
    // Natron Utility cannot, and its frame goes on drawing to convergence on its own thread.
    bool hold = false;
    // With refine, called from any thread while the frame renders: true holds it where it is, before the
    // delegate has shown a frame too, pausing a delegate that can pause and asking for no pass until it is false
    // again, when the render goes on in the same session. A render cancelled while held keeps its engine paused,
    // and the owner's next request continues it. Empty for never.
    std::function<bool()> holding;
    // The render request the caller renders for (AbortableRenderInfo::getRenderSequence()), 0 for none. Every window
    // of one request copies the same pass of a refining frame, and only a later request advances it.
    std::uint64_t sequence = 0;
    // What the caller refines, as its render hash, frame and render scale: a refining Cycles or MoonRay render of the
    // key its last partial result was for, whose engine had to be made again, reports Result::engineLost. An
    // interactive Cycles or MoonRay request that sets it reports its sample counts in Result even without refine.
    std::uint64_t refineKey = 0;
    // The project's OCIO config and working space, which MaterialX colour constants are converted
    // into for a delegate that takes MaterialX through a translation; null leaves them as authored.
    // A change of its cacheKey() retranslates the owner's materials, the engine kept.
    std::shared_ptr<const MtlxColour> mtlxColour;
};

// How a path tracer's render ended: what its delegate reported when the render stopped waiting on
// it. A count is -1 where the delegate reports none, as every delegate but Cycles. Diagnostics
// only: tests read it to tell how a render converged, and no node or viewer acts on it.
struct RenderTrace {
    bool freshEngine = false;
    bool watched = false; // the render waited on the delegate's reset counts
    int passes = 0;
    int remakes = 0; // engines made again after no restart showed
    int mismatches = 0; // engines made again after Cycles converged on less than was asked
    int samples = -1;
    std::int64_t resetsRequested = -1;
    std::int64_t resetsWritten = -1;
    std::int64_t resetsConverged = -1;
    // The bytes Cycles' deep buffers hold while it renders, which only its delegate's stats report. Only tests read it,
    // to hold those buffers to the Deep Working Samples bound, as nothing else past HydraRender reaches them.
    std::int64_t deepBytes = -1;
    bool converged = false;
    // The delegate's own figures at the last pass: Cycles' device memory in use, which holds a
    // volume's grids, and its seconds spent loading the scene and in all.
    std::int64_t memory = -1;
    double loadSeconds = -1.;
    double totalSeconds = -1.;
    std::string status; // the delegate's progress annotation
    // One entry per pass that changed what the delegate reported, in milliseconds since the render
    // began, so a failing test can tell a frame converged before its scene synced from one that
    // rendered an incomplete scene.
    RenderTimeline timeline;
};

/**
 * @brief The shutter request's delegate samples motion over, in frames relative to request.time: the
 * camera's, request.shutterOpen to request.shutterClose. Closed, both equal, for a delegate other
 * than Natron Utility, the one that blurs, for a shutter of no length, and when its settings blur
 * nothing.
 **/
PXR_NS::GfVec2d shutterInterval(const Request& request) WARN_UNUSED_RETURN;

// The Request::mtlxColour of project: its OCIO config and working space. Null without a project; a project
// with no usable config gives an invalid colour that fails every tagged colour.
std::shared_ptr<const MtlxColour> mtlxColourOf(const Project* project) WARN_UNUSED_RETURN;

// Whether request's delegate blurs the camera's motion within shutterInterval(request).
bool cameraMotionBlur(const Request& request) WARN_UNUSED_RETURN;

// What a frame Cycles says converged is worth, and what to do about it.
struct CyclesFrameCheck {
    enum Verdict {
        eAccept,
        // A reset or a field's retry came after the one that converged: the frame is not done.
        eWait,
        // A new engine syncs and resets the whole scene, as no edit to the old one would be sure to.
        eRemake,
        eFail,
    };
    Verdict verdict = eAccept;
    // What the frame left out of what was asked of it.
    std::string mismatch;
};

/**
 * @brief Judges a converged Cycles frame by its stats, read once it converged, against what stage and
 * the camera at cameraPath at time ask of it.
 * filter, if any, is the engine's draw filter. A frame that left out what was asked is made again,
 * then fails once remade.
 **/
CyclesFrameCheck checkCyclesFrame(const PXR_NS::VtDictionary& stats,
                                  const PXR_NS::UsdStageRefPtr& stage,
                                  const PXR_NS::SdfPath& cameraPath,
                                  const PXR_NS::UsdTimeCode& time,
                                  const SceneDrawFilter* filter,
                                  bool remade) WARN_UNUSED_RETURN;

// The framing request's engine renders under: its width by height pixels, the frustum framing the
// part within its overscan.
PXR_NS::CameraUtilFraming framing(const Request& request) WARN_UNUSED_RETURN;

// The AOVs, width x height pixels each, the bottom row first as Natron's images.
struct Result {
    std::vector<float> rgba; // 4 per pixel, as the delegate shades it times Request::exposureScale, with no colour transform
    std::vector<float> depth; // the distance along the camera's view axis, +inf where nothing was hit
    std::vector<float> primId; // hashToFloat(primPathHash(path)), 0 where nothing was hit
    std::map<std::uint32_t, std::string> primPaths; // the paths of the hashes primId holds
    // 3 per pixel: the shading normal in camera space, 0 where nothing was hit. Empty when the
    // delegate renders no normal AOV, as Storm.
    std::vector<float> normal;
    // What the delegate cannot render of the scene, one line per kind of prim, material, light or
    // volume field, for the node's warning; empty if it renders everything it is checked for.
    std::string warning;
    // What the delegate renders only approximately, one line per kind, for the node's information;
    // empty if it approximates nothing it is checked for.
    std::string info;
    // The errors the delegate logged that name no prim of the scene, one per line; empty if none.
    std::string errors;
    // Diagnostics for tests, as RenderTrace; default for Storm, which renders on the render thread.
    RenderTrace trace;
    // The request's aovs the delegate rendered, in the request's order.
    std::vector<AovPlane> aovs;
    // The request's aovs it gave no buffer for.
    std::vector<PXR_NS::TfToken> rejectedAovs;
    // The per-sample buffer the resource of the delegate's deep AOV ("deep", Cycles' "cycles:deep")
    // holds; invalid when the request did not ask for that AOV or the delegate gave none. That AOV is
    // not in `aovs`. Cycles' and MoonRay's are tidied and compacted by their deep settings here;
    // Natron Utility's arrive compacted. Utility's and Cycles' primId.id hold the hash the flat primId
    // holds, as MoonRay's do.
    HydraDeepBuffer deep;
    // Why `deep` is invalid when the request asked for the deep AOV; empty otherwise.
    std::string deepFailure;
    // The layout version of the deep buffer the delegate handed out when it is not
    // HydraDeepBuffer::kLayoutVersion, which leaves `deep` invalid; unset otherwise.
    std::optional<std::uint32_t> deepLayoutVersion;
    // 4 per pixel: Cycles' front-to-back composite of `deep`'s samples before their compaction, the
    // pixels of its deep AOV; empty for another delegate or a request whose deepFlat is false. Only
    // tests read it (see Request::deepFlat).
    std::vector<float> deepFlat;
    // The dictionary the delegate's render stats hold for an AOV under "aovMetadata:<aov>", by AOV.
    std::map<PXR_NS::TfToken, PXR_NS::VtDictionary> aovMetadata;
    // The device the delegate says it rendered on; empty for a delegate that does not say.
    std::string device;
    // Set for a request that refines when the frame copied has not converged yet.
    bool partial = false;
    // The samples per pixel the frame copied holds and the delegate's settings ask for, -1 where unknown: set for a
    // Cycles or MoonRay request that refines or has a refineKey, and for a partial Natron Utility frame, in passes.
    int samples = -1;
    int targetSamples = -1;
    // Whether a Cycles or MoonRay request that refines found the engine its last partial result came from gone, so
    // that the frame began again. Reported once per loss: other windows copying the same pass report none.
    bool engineLost = false;
};

/**
 * @brief Renders request on the render thread, waiting for it. Callable from any thread but that
 * one. False with *error set if the context could not be made (the same message every time) or
 * the render failed.
 **/
bool render(const Request& request,
            Result* result,
            std::string* error) WARN_UNUSED_RETURN;

// Where a render in flight is, as its delegate last reported at a poll.
struct LiveStatus {
    // The delegate's progress annotation, such as "Connected" or "Render Prep 42%"; empty if it gives none.
    std::string status;
    // The memory the delegate says it renders in, -1 where it reports none: Cycles' totalMemory and
    // Storm's resource allocation are counted, and MoonRay reports no such figure.
    std::int64_t memoryBytes = -1;
    // The samples of the frame shown so far and the target, -1 before the delegate has shown a frame,
    // for a request that counts none, or for a delegate that reports none.
    int samples = -1;
    int targetSamples = -1;
};

// The status of a render from its start until its delegate gives one, engine creation included.
inline constexpr char kLiveStatusStarting[] = "Starting";

/**
 * @brief What owner's render in flight last reported, from any thread; none once every render of
 * owner's has returned, and before the first has begun.
 **/
std::optional<LiveStatus> liveStatus(const void* owner) WARN_UNUSED_RETURN;

// Whether any owner has a render in flight, as liveStatus() would give for it.
bool anyLiveStatus() WARN_UNUSED_RETURN;

enum PlaneEnum {
    ePlaneColor = 0,
    ePlaneDepth,
    ePlanePrimId,
    ePlaneNormal
};

/**
 * @brief A window of one plane of a render, in the render's pixels ((0, 0) its bottom-left pixel),
 * which may reach past the render: nComps floats per pixel, row by row from the bottom row. A
 * colour window of one component holds alpha, of more the components of rgba in order (0 past the
 * fourth); a pixel past the render holds what one that hit nothing holds.
 **/
struct PlaneWindow {
    PlaneEnum plane = ePlaneColor;
    int nComps = 4;
    int x1 = 0;
    int y1 = 0;
    int x2 = 0;
    int y2 = 0;

    std::size_t floatCount() const
    {
        return (std::size_t)(x2 - x1) * (std::size_t)(y2 - y1) * (std::size_t)nComps;
    }
};

// What a withRender() job can do on the render thread, with the context current.
class RenderAccess {
public:
    virtual ~RenderAccess() { }

    /**
     * @brief Writes window into the GL buffer glBuffer from its first byte, on the GPU: the GL
     * commands are issued, not finished. The same pixels give the same bits whatever the window.
     * False with *error set when the context cannot pack, in which case it never can.
     **/
    virtual bool pack(const PlaneWindow& window,
                      unsigned int glBuffer,
                      std::string* error)
        = 0;

    // The paths of the hashes the render's primId plane holds.
    virtual bool primPaths(std::map<std::uint32_t, std::string>* paths,
                           std::string* error)
        = 0;

    // The address of a GL entry point of the context.
    virtual void* getProcAddress(const char* name) const = 0;
};

/**
 * @brief Renders request on the render thread, unless the owner's last render can be reused (its
 * stage unedited, and the time, view and size unchanged), then runs job there and waits for it. Returns what job returns; false with
 * *error set if the render failed. Storm only: other delegates' pixels are read back.
 **/
bool withRender(const Request& request,
                const std::function<bool(RenderAccess& access, std::string* error)>& job,
                std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief Runs job on the render thread with the context current and waits for it, passing the
 * context's GL entry point lookup. False with *error set if there is no context or job threw.
 **/
bool withContext(const std::function<void(const std::function<void*(const char*)>& getProcAddress)>& job,
                 std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief Queues job on the render thread without waiting. getProcAddress is null when the context
 * could not be made current. Dropped if the thread never started.
 **/
void postToContext(std::function<void(const std::function<void*(const char*)>* getProcAddress)> job);

/**
 * @brief The pixels of window, as RenderAccess::pack() writes them, read back into *pixels, and
 * the paths of the primId hashes into *primPaths when window is of that plane and primPaths is
 * not null.
 **/
bool renderWindow(const Request& request,
                  const PlaneWindow& window,
                  std::vector<float>* pixels,
                  std::map<std::uint32_t, std::string>* primPaths,
                  std::string* error) WARN_UNUSED_RETURN;

// Whether the render thread's context packs windows on the GPU, making it if need be.
bool packsOnGpu();

#ifdef NATRON_HAVE_GPU
/**
 * @brief Renders request as render() does, then records into context the copy of window, a colour,
 * depth or prim id window, into output's outputRect, on the device and from the frame the delegate left
 * there: Natron Utility's, when it rendered on the GPU. *info gets the render's warning, errors and
 * device, and for a prim id window the paths of the hashes it holds, as render() fills primPaths.
 * False with *error set when the frame is not on context's device, so the caller renders on the CPU,
 * where the frame is read back.
 **/
bool recordDeviceWindow(const Request& request,
                        const PlaneWindow& window,
                        gpu::GpuRecordContext& context,
                        const GpuImageView& output,
                        const RectI& outputRect,
                        Result* info,
                        std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief Whether a render of owner's found the delegate had rendered on the CPU instead (recordDeviceWindow()
 * got no frame on the device, or Natron Utility reported falling back from the GPU), under the same device generation, pool budget and Device setting (kUtilitySettingDevice, "auto" when
 * unset), and no render of owner's has been on the GPU since. A caller asking whether to take the GPU
 * path then knows it would fall back. Never waits. MT-safe.
 **/
bool deviceFrameFellBack(const void* owner,
                         std::uint64_t generation,
                         std::uint64_t budget,
                         const std::string& device);
#endif

/**
 * @brief Render settings every engine of renderer gets on top of its request's; for tests, to fix
 * a path tracer's sample count and seed whatever the node's knobs say.
 **/
void setRendererSettings(const std::string& renderer,
                         const std::map<std::string, PXR_NS::VtValue>& settings);

/**
 * @brief Has engine, a renderer engine, draw the purposes asked for in params. Natron Utility is made
 * to sync every purpose and told which to draw, so a purpose toggle builds no geometry there.
 **/
void setPurposes(PXR_NS::UsdImagingGLEngine* engine,
                 const std::string& renderer,
                 bool showRender,
                 bool showProxy,
                 bool showGuides,
                 PXR_NS::UsdImagingGLRenderParams* params);

/**
 * @brief The setting key of owner's engine as its delegate reports it
 * (UsdImagingGLEngine::GetRendererSetting), waiting for the engine's thread. False if owner has
 * no engine.
 **/
bool engineSetting(const void* owner,
                   const std::string& key,
                   PXR_NS::VtValue* value) WARN_UNUSED_RETURN;

/**
 * @brief For tests: sets key on owner's engine (UsdImagingGLEngine::SetRendererSetting), waiting
 * for the engine's thread, and counts it among the settings the engine was made with: a render
 * under the changed settings then renders again on that engine, where otherwise it would make
 * another. False if owner has no engine.
 **/
bool setEngineSetting(const void* owner,
                      const std::string& key,
                      const PXR_NS::VtValue& value) WARN_UNUSED_RETURN;

/**
 * @brief The aovSettings of owner's engine's descriptor for aov, as its task controller holds
 * them, waiting for the engine's thread. False if owner has no engine.
 **/
bool engineAovSettings(const void* owner,
                       const std::string& aov,
                       PXR_NS::VtDictionary* settings) WARN_UNUSED_RETURN;

// Render stats laid over those of every engine of renderer when a render reads them; for tests. Empty clears them.
void setRenderStatsForTests(const std::string& renderer,
                            const PXR_NS::VtDictionary& stats);

// For tests: every render through hdMoonray reads its session as one whose engine never comes
// ready, whatever the session does. One of this and the two below holds at a time.
void setMoonRayEngineNeverReadyForTests(bool neverReady);

// For tests: every render through hdMoonray reads its session as connected and never sending a
// frame, past its engine and not loading its scene.
void setMoonRaySessionSilentForTests(bool silent);

// For tests: every render through hdMoonray reads its session as one whose engine came ready and
// whose render process never ends loading the scene sent to it.
void setMoonRaySceneLoadingForTests(bool loading);

/**
 * @brief How long a render on a delegate's thread may go without progress before it is stopped
 * and fails with an error naming the delegate and the stall, and the delegate's log paths are
 * logged. Progress is anything new the delegate reports: its stats, its convergence, a pass drawn
 * or a buffer converging, so a slow render that keeps moving is never failed for taking long.
 * Interactive renders, and MoonRay sessions loading their scene, are not watched.
 * Zero turns the watch off. 120 s unless NATRON_RENDER_NO_PROGRESS_S says otherwise.
 **/
void setNoProgressLimit(std::chrono::milliseconds limit);
std::chrono::milliseconds getNoProgressLimit();

/**
 * @brief For tests: runs task on the thread renderer's renders run on (not Storm's), watched as a
 * render of renderer is; task calls progressed() for each sign of progress and returns, false for
 * a failure, once stopped() says the render was stopped. aborted, when set, is polled as
 * Request::aborted is. False with *error set if task failed or went without progress too long.
 **/
bool runWatchedForTests(const std::string& renderer,
                        const std::function<bool(const std::function<void()>& progressed, const std::function<bool()>& stopped)>& task,
                        const std::function<bool()>& aborted,
                        std::string* error);

// Drops owner's stage and engine, whichever delegate it is of, without waiting.
void release(const void* owner);

/**
 * @brief release(owner) for an owner that is going away: also drops what its render threads remember
 * of it, so that a later owner at the same address is not told its engine was lost. Does not wait.
 **/
void forget(const void* owner);

/**
 * @brief Pauses the delegate of owner's Cycles or MoonRay frame left refining, as a request that holds it would,
 * without waiting: the frame keeps its samples and draws no further until a request renders it again. A pass in
 * flight returns first. Nothing for a frame that converged, a delegate that cannot pause, or Storm.
 **/
void pauseRefining(const void* owner);

// Whether owner's engine is paused, waiting for its thread's queue to drain. For tests.
bool enginePaused(const void* owner) WARN_UNUSED_RETURN;

// Drops every owner's stage and Storm engine, and has every Natron Utility engine give back what it
// keeps on the GPU, on the render threads, without waiting.
void releaseAll();

// releaseAll() and ProgressiveRender::releaseAllGpu(), then, on the thread the Natron Utility engines
// render on, once they gave their GPU memory back, empties the GPU pool of its free buffers. Does not wait.
void releaseAllGpuMemory();

// Drops every owner's stage and engine of a delegate other than Storm, without waiting.
void releaseAllCpuEngines();

/**
 * @brief Drops every owner's stage and engine of a delegate other than Storm, waiting up to
 * timeoutMs for their thread to have done so and for the reaper to have destroyed those it holds
 * (waitForReapedEngines()). False if they had not by then.
 **/
bool releaseAllCpuEnginesAndWait(int timeoutMs);

/**
 * @brief Waits up to timeoutMs for the engines released, or left by cancelled or failed renders, on the
 * reaper to be destroyed, and for its thread to end. False if one was still alive by then. Never from a render thread.
 **/
bool waitForReapedEngines(int timeoutMs) WARN_UNUSED_RETURN;

/**
 * @brief The GPU memory, in bytes, the engines may hold together before the least recently used
 * ones other than the one rendering are dropped. Checked after each render.
 **/
void setMemoryBudget(std::size_t bytes);
std::size_t getMemoryBudget();

// How many Storm engines are alive, waiting for the render thread's queue to drain.
std::size_t getEngineCount();

// How many engines of other delegates are alive, waiting for their thread's queue to drain.
std::size_t getCpuEngineCount();

// How many engines, of every delegate, have been made in this process.
std::uint64_t getEngineBuildCount();

// How many renders stopped for lack of memory left their cancel unanswered, so that their MoonRay
// render processes had to be terminated.
std::uint64_t getMemoryTerminationCount();

// Seconds the latest render spent in each startup step, -1 for a step that did not run, and whether a
// cancel was already requested when the step ended.
struct StartupTiming {
    double reaperSeconds;
    double engineSeconds;
    double firstPassSeconds;
    bool cancelRequestedByReaperEnd;
    bool cancelRequestedByEngineEnd;
    bool cancelRequestedByFirstPassEnd;
};

StartupTiming getStartupTiming();

// How many threads wait, before making an engine, for the reaper to destroy those it holds.
int getReaperWaiterCount();

/**
 * @brief Makes an engine of renderer with the CPU only, as the render threads make theirs, then
 * destroys it, both on the calling thread; a Cycles one under a session of its own, opened under
 * the thread count in force. False with *error set if the delegate did not start, or a Cycles
 * session lives under another count. For tests.
 **/
bool buildCpuEngineForTests(const std::string& renderer,
                            std::string* error);

// How many frames engines of every delegate have rendered in this process, not counting a request
// served by the owner's last render.
std::uint64_t getEngineRenderCount();

/**
 * @brief For tests: hook is called on the Storm render thread after each of a request's subSamples
 * is rendered and added to the frame, with its index; an empty hook removes it. The render waits
 * for the hook, so a test can hold it between two passes.
 **/
void setStormSubSampleHook(const std::function<void(std::size_t)>& hook);

// How many times, in this process, the stall check of a non-interactive MoonRay render read its
// session's progress once it had shown a frame: the session is connected,
// its render process is rendering, and a silence from then on is held to the mid-render bound.
std::uint64_t getMoonRayProgressReads();

/**
 * @brief Converts count floats to halves. A finite value past the largest half saturates to it, so
 * a later scale such as the viewer's exposure can still bring it down; NaN stays NaN.
 **/
void toSaturatedHalves(const float* from, PXR_NS::GfHalf* to, std::size_t count);

/**
 * @brief Whether Storm renders write the ids of translucent prims into their primId plane, as
 * they do unless turned off; for tests, to compare against Storm's own ids. Read when a render's
 * ids are first decoded.
 **/
void setStormTranslucentIds(bool enabled);

/**
 * @brief The thread count every Cycles session is made under, 0 for any: Cycles' task scheduler is
 * process-wide, and the first live session fixes it for all. It is the count asked for last, by a
 * USDRender render whose Request::threads changed or by a ProgressiveRender whose setThreads()
 * budget changed; on a change every Cycles engine made under another is dropped at its holder's
 * next render or pass and made again, and none is made while one of another count lives.
 **/
int getCyclesThreads();

// The description of the render thread's context, making it if need be; empty if it cannot be.
std::string contextDescription(std::string* error);

/**
 * @brief A render of a delegate other than Storm refined in the background, as a viewport shows a
 * path tracer: each edit of the stage, view or sample cap restarts it, and it refines until the
 * delegate converges or reaches the cap, or until stop().
 *
 * A worker thread owns the engine (made without the GPU, as the CPU delegates' render thread
 * makes its own) and polls it: a path tracer renders on threads of its own between Render() calls,
 * each of which syncs the stage's changes into it. After each poll whose sample count moved it
 * publishes the colour, scene-linear and premultiplied as the delegate rendered it, and the depth,
 * as the window depth of the frame's projection, and calls the listener on the worker. Natron
 * Utility, which has no samples to refine, publishes only its finished frames.
 *
 * Edits coalesce: a restart waits until no edit has come for a short quiet time, or until the first
 * waiting one is a bounded time old, so that a burst of edits restarts once and a camera dragged
 * without pause still restarts several times a second. A pass that was under way when an edit came
 * is never published, and neither are the delegate's pixels from before a restart. A delegate that
 * can stop is stopped as soon as an edit comes, ahead of the quiet time, and by stop() when it cannot
 * pause.
 *
 * The worker, and the threads the delegate starts from it, run at a lowered priority, which is what
 * keeps the interface responsive: a Cycles engine renders on the process' one Cycles thread count
 * (getCyclesThreads()), which the setThreads() budget asks for but another render may have
 * asked for since.
 *
 * A delegate that cannot start, that throws, whose AOVs cannot be read or whose render session broke
 * fails: Status::error says why, the engine goes, and the listener is called. It stays failed until
 * the next invalidate(), setSettings() or setMaxSamples() that changes something, which try it
 * again with a new engine, or until another renderer is set; setView() does not.
 *
 * The worker renders a stage of its own, kept for its whole life, that composes the same layers as
 * the caller's: before each pass it takes a snapshot of the caller's stage (its payload and drag
 * preview) and the edit count under the lock given at construction, the one that guards the
 * stage's edits, and then syncs its stage to the snapshot and renders it without that lock. A
 * sync of a large scene or a long Render() so never holds up the caller, and the engine,
 * subscribed to the worker's stage alone, can be dropped without it. The worker takes the
 * caller's lock only to snapshot, by polling rather than blocking on it, and holds none of the
 * class's locks meanwhile except the one the destructor takes to detach it; under the caller's
 * lock it takes the lock guarding its requests, never the other way round.
 *
 * The worker's stage shares the caller's layers read from files, which a layer reload edits in
 * place: the worker is a SceneWriteBarrier participant whose quiesce waits for the delegate call
 * under way, the sync of the worker's stage or a Render(), as both read those layers.
 *
 * An edit interrupts the delegate's render at once where the delegate can stop its threads
 * (IsStopRendererSupported()); one that cannot, such as Cycles or MoonRay, is reset by the sync
 * that brings the edit. A change of renderer or of settings drops the engine on the worker as soon
 * as the delegate call under way returns. No setter waits for the worker, and neither does the
 * destructor.
 **/
class ProgressiveRender {
public:
    struct View {
        PXR_NS::GfFrustum frustum;
        int width = 0;
        int height = 0;
        PXR_NS::UsdTimeCode time;
        // The scene camera rendered through, as Request's.
        PXR_NS::SdfPath camera;
        FitModeEnum fit = eFitModeExpand;
        double pixelAspect = 1.;
        bool showRender = false;
        bool showProxy = true;
        bool showGuides = false;
        // Lit by a light at the camera instead of the stage's lights. A delegate with no distant
        // light renders the stage's lights, with a warning once.
        bool headlight = false;

        bool operator==(const View& other) const;
        bool operator!=(const View& other) const
        {
            return !(*this == other);
        }
    };

    struct Frame {
        int width = 0;
        int height = 0;
        // 4 per pixel, the bottom row first: the colour AOV, scene-linear and premultiplied, with
        // its alpha, 0 where nothing was hit. Nothing is composited under it and nothing clamped.
        std::vector<PXR_NS::GfHalf> rgba;
        // 1 per pixel: the window depth in the view's projection, 1 where nothing was hit.
        std::vector<float> depth;
        // The delegate's sample count when the frame was read, -1 if it reports none.
        int samples = -1;
        int maxSamples = 0;
        // How many images MoonRay's session had sent when the frame was read, -1 if its stats
        // carry no count, as for its final frame or another delegate's.
        int imageCount = -1;
        // The frame is the restart's last: the refinement is done.
        bool converged = false;
        // Which restart the frame belongs to (getRestartCount() then), and its rank among the
        // frames published.
        std::uint64_t restart = 0;
        std::uint64_t serial = 0;
        // The edits made before its pass, for pick().
        std::uint64_t generation = 0;
#ifdef NATRON_HAVE_GPU
        // Set instead of rgba when setDeviceColor() asked for the colour of a GPU frame to stay
        // on the device: its linear premultiplied RGBA floats, the bottom row first.
        std::shared_ptr<const UtilityDeviceResource> deviceColor;
#endif
    };

    struct Status {
        // A delegate other than Storm is set and has a stage to render.
        bool active = false;
        // stop() was asked for, and the delegate is paused where it is since.
        bool stopped = false;
        bool paused = false;
        // cancel() ended the render, and no edit has started another since.
        bool cancelled = false;
        // The refinement of the last restart is done, and its last frame published: the delegate
        // converged at the cap, or held still converged short of it.
        bool converged = false;
        // The engine's sample count at the last poll, -1 if unknown.
        int samples = -1;
        int maxSamples = 0;
        std::uint64_t restarts = 0;
        // The engines made for the renderer. Each one restarts the render without an edit, and one
        // is made again when the delegate does not show it restarted within a bound, as a loaded
        // machine may not.
        std::uint64_t engines = 0;
        // Of those, the ones made again for that bound alone, which no edit asked for.
        std::uint64_t unseenRemakes = 0;
        // Of those, the ones made again because a Cycles frame converged on less than was asked.
        std::uint64_t mismatchRemakes = 0;
        std::uint64_t frames = 0;
        // Whether the view of the last pass asked for a light at the camera (View::headlight), and
        // whether the engine has one: MoonRay without a distant light renders the stage's lights instead.
        bool headlightAsked = false;
        bool headlight = false;
        // Why the delegate cannot render, empty if it can.
        std::string error;
        // What the delegate could not take of the stage as of the last pass, empty if nothing.
        std::string warning;
        // The delegate's progress annotation and the memory it renders in as of the last pass, as
        // LiveStatus's.
        std::string delegateStatus;
        std::int64_t memoryBytes = -1;
    };

    // The lock that guards the stage's edits, as a pair of functions, so that its owner may hand
    // out a shared hold of a reader-writer lock, or learn when the hold ends. The worker only
    // tries it, polling, so tryAcquire must not block.
    struct StageLock {
        std::function<bool()> tryAcquire;
        std::function<void()> release;

        bool try_lock()
        {
            return tryAcquire();
        }

        void unlock()
        {
            release();
        }
    };

    /**
     * @brief snapshot, called on the worker with *stageLock held, sets what the stage to render
     * composes (SceneStage::getSnapshot()) and returns true, or returns false when there is none.
     * The caller calls invalidate() for an edit of its stage before it lets go of *stageLock, so
     * that a snapshot and the edit count read with it agree; the other setters need no lock.
     * They may be called with *stageLock held. listener is called on the
     * worker after each frame is published and when the delegate fails. None of snapshot,
     * listener, setThreads()' function or *stageLock is used once the destructor returns.
     **/
    ProgressiveRender(std::mutex* stageLock,
                      const std::function<bool(SceneStageSnapshot*)>& snapshot,
                      const std::function<void()>& listener);

    ProgressiveRender(const StageLock& stageLock,
                      const std::function<bool(SceneStageSnapshot*)>& snapshot,
                      const std::function<void()>& listener);

    /**
     * @brief Tells the worker to end and returns without waiting for it: the worker finishes the
     * delegate call under way, drops the engine and its stage and ends on its own, keeping alive
     * what it uses. Waits only for a call of the snapshot, the listener or the threads function
     * under way, so it must not run while the caller holds *stageLock or inside the listener.
     * waitForDetachedWorkers() waits for the workers so ended.
     **/
    ~ProgressiveRender();

    /**
     * @brief Renders with the delegate id from now on; the engine of another is dropped first.
     * Storm's id, or an empty one, makes it idle and frees the engine and its threads.
     **/
    void setRenderer(const std::string& id);

    /**
     * @brief The threads a Cycles engine of this should render on, any count for 0: called on the
     * worker before its passes, which ask getCyclesThreads() for it when it changes.
     **/
    void setThreads(const std::function<int()>& threads);

    // Restarts when view differs from the last one set.
    void setView(const View& view);

    // Restarts: the stage was edited in a way its change notices do not show.
    void invalidate();

    /**
     * @brief The renderer settings of the stage's active render settings prim for the renderer
     * (RenderSettingsPrim::settings()), set on its engine before it renders. A change makes
     * the engine again, keeping the frame shown until the next one; the same settings change
     * nothing. The sample cap of setMaxSamples() applies over the prim's samples.
     **/
    void setSettings(const std::map<std::string, PXR_NS::VtValue>& settings);

    /**
     * @brief The colour MaterialX constants are converted into, as Request::mtlxColour. A change of
     * its cacheKey() retranslates the materials and restarts.
     **/
    void setMtlxColour(const std::shared_ptr<const MtlxColour>& colour);

    // The sample cap in samples per pixel on every delegate; <= 0 for the delegate's default, the
    // prim's samples if it sets them. MoonRay takes it as the pixel samples whose square reaches it
    // (MoonRaySettings::pixelSamplesFor), so it may render more than the cap while counting up to it.
    // A change restarts.
    void setMaxSamples(int samples);

    // The cap in force: the one set, or the delegate's default once its engine is made, else 0.
    int getMaxSamples() const;

    /**
     * @brief The viewer's draw rules, which the engine draws by from its next restart: what they
     * hide leaves the frame. An engine made later starts from them. Different rules restart, the
     * same ones change nothing.
     **/
    void setDrawRules(const SceneDrawFilter::Rules& rules);

    void applyDrawDeltas(const std::vector<SceneDrawDelta>& deltas);

    /**
     * @brief The viewer's display overrides, which the engine's filter shows from the next restart
     * and an engine made later starts from; null for none. Another pointer restarts, the same one
     * changes nothing.
     **/
    void setDisplayOverrides(const std::shared_ptr<const SceneDisplayOverrides>& overrides);

    /**
     * @brief Draws everything regardless of the draw rules while on, keeping them for when it is
     * off again. Neither way makes the engine again.
     **/
    void setRenderEverything(bool on);

    // Pauses the delegate where it is, keeping its samples; resume() continues from them.
    void stop();
    void resume();

    /**
     * @brief Ends the render and lets its delegate go, keeping the last frame published, until the
     * next edit starts another. Unlike stop(), a delegate with a process of its own sees it exit.
     **/
    void cancel();

    Status getStatus() const;

    // Where the render is as its delegate last reported, as HydraRender::liveStatus() gives for a
    // request: none while no delegate other than Storm renders.
    std::optional<LiveStatus> liveStatus() const;

    // The last frame published, null before the first.
    std::shared_ptr<const Frame> getFrame() const;

    // How many renders have been started, the first included.
    std::uint64_t getRestartCount() const;

#ifdef NATRON_HAVE_GPU
    /**
     * @brief Whether frames the Natron Utility renderer leaves on the GPU are published with
     * deviceColor and no rgba, for a viewer that imports them; off at first. Frames published
     * before a change keep the form they had.
     **/
    void setDeviceColor(bool onDevice);

    /**
     * @brief The rgba frame would have had without deviceColor, read back from the device. False
     * with *error set when frame has no deviceColor or the device cannot read it back.
     **/
    bool hostColor(const Frame& frame,
                   std::vector<PXR_NS::GfHalf>* rgba,
                   std::string* error) const;

    /**
     * @brief Has a Natron Utility engine give back, on the worker, the GPU memory it keeps between
     * frames, then empties the GPU pool of its free buffers. A frame published with deviceColor is
     * published again with its colour read back into rgba, and its film is let go for every holder.
     * Does not wait.
     **/
    void releaseGpu();

    // Has a Natron Utility engine let go of its GPU, on the worker, if that was lost. Does not wait.
    void releaseLostGpu();

    // releaseGpu() on every ProgressiveRender alive. MT-safe.
    static void releaseAllGpu();

    // releaseLostGpu() on every ProgressiveRender alive; a GPU loss releaser calls it. MT-safe.
    static void releaseAllLostGpu();
#endif

    /**
     * @brief The path of the prim drawn at the pixel (x, y) of frame, one getFrame() gave, counted
     * from its bottom-left pixel, or empty. Empty too once the render was edited since frame's pass:
     * the engine's IDs are then of another render than the pixels frame shows, and while the
     * worker is in a pass: it never waits for one. Does not take the stage lock.
     **/
    std::string pick(const Frame& frame,
                     int x,
                     int y);

    // How many workers are alive in the process, those still ending after their render went
    // included, for leak checks.
    static int getLiveCount();

    /**
     * @brief Waits up to timeoutMs for every worker whose render was destroyed to end; false, with
     * a warning, if some still run then. For process exit, ahead of the teardown of what the
     * delegates use, and for tests. MT-safe.
     **/
    static bool waitForDetachedWorkers(int timeoutMs);

    /**
     * @brief For tests: hook is called on every worker in each pass, after it synced its stage to
     * the snapshot and before the delegate renders, under the lock the sync and the render hold
     * (never the stage lock). Empty for none.
     **/
    static void setPassHook(const std::function<void()>& hook);

    /**
     * @brief For tests: hook is called on every worker in each pass, after the checks that make
     * its engine again and before it takes the pass's snapshot, without any of its locks. Empty
     * for none.
     **/
    static void setSnapshotHook(const std::function<void()>& hook);

    struct Implementation;

private:
    std::shared_ptr<Implementation> _imp;
};
} // namespace HydraRender

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_HydraRenderImpl_h
