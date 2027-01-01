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

#ifndef Engine_Nodes_Scene_USDRender_h
#define Engine_Nodes_Scene_USDRender_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Loop/LoopEndCooks.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDRENDER "USDRender"

#define kUSDRenderParamSettingsPrim "settingsPrim"
#define kUSDRenderParamHeadlight "headlight"
#define kUSDRenderParamOutputKind "outputKind"
#define kUSDRenderParamDeepContent "deepContent"
#define kUSDRenderParamRenderer "renderer"
#define kUSDRenderParamRenderPurpose "renderPurpose"
#define kUSDRenderParamProxyPurpose "proxyPurpose"
#define kUSDRenderParamGuidePurpose "guidePurpose"
#define kUSDRenderParamProgressive "progressive"
#define kUSDRenderParamPauseRefinement "pauseRefinement"
#define kUSDRenderParamPlaybackSamples "playbackSamples"
#define kUSDRenderPlaybackFirstPassId "firstPass"
#define kUSDRenderPlaybackFinalSamplesId "finalSamples"

// The id of the Settings Prim entry that renders with the stage's active render settings prim
// (its renderSettingsPrimPath metadata).
#define kUSDRenderSettingsPrimStageDefault "stageDefault"

// The frame metadata key of the prim path behind a primId.id value: this prefix followed by the
// value's bits as eight lowercase hexadecimal digits.
#define kUSDRenderMetadataPrimIdPrefix "primId/"

// The frame metadata key of a value the renderer gives for an AOV: this prefix, the AOV's layer, a
// slash and the value's key in the delegate's "aovMetadata:<aov>" render stat.
#define kUSDRenderMetadataAovPrefix "aov/"

NATRON_NAMESPACE_ENTER

class MtlxColour;
class SceneLoadSet;
struct SceneRenderCamera;

namespace HydraRender {
struct Result;
}

class USDRender
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDRENDER,
        .label = "USDRender",
        .description = "Render the input scene with a Hydra render delegate as a render settings prim of the scene "
                       "says: its camera, resolution, aspect ratio conform policy, renderer and that renderer's "
                       "settings (see USDRenderSettings). The renderer is the one the node names, else the one the "
                       "prim names, else Storm (USD's OpenGL renderer); the others render on the CPU. The render "
                       "fills the rgba, depth.Z and primId.id layers: rgba is as the delegate shades it, in the project's working space "
                       "with no colour transform; depth.Z is the distance along the camera's view axis in scene "
                       "units, +inf where nothing was hit; primId.id identifies the prim seen at each pixel by a "
                       "hash of its path, bit-cast to float as Cryptomatte does, 0 where nothing was hit, and the "
                       "frame metadata maps each hash to its path. The renderers other than Storm and Natron Utility also fill the "
                       "normal layer: the shading normal in camera space, 0 where nothing was hit. Only the scene's lights light it, unless Headlight "
                       "adds one at the camera. Render Purpose, Proxy Purpose and Guide Purpose choose which prims of "
                       "those purposes are drawn. Without a render settings prim, the scene's first camera renders the "
                       "project's format.",
        .grouping = PLUGIN_GROUP_USD_RENDER,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDRender.png",
        .outputKind = eDataKindPolymorphic,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDRender(node);
    }

    explicit USDRender(NodePtr node);

    virtual ~USDRender();

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    // Storm renders whole frames: a tile would cost a whole render.
    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The output is deep when the Output knob says so, an image otherwise.
    virtual DataKindEnum resolveOutputDataKind(bool* isAmbiguous) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getDeepLayers(double time,
                               ViewIdx view,
                               std::list<ImageLayerDesc>* layers) OVERRIDE FINAL;

    virtual StatusEnum renderDeep(const DeepRenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL;

    // The scene input is evaluated by render() itself, not pulled as an image.
    virtual FramesNeededMap getFramesNeeded(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    // On the GPU, a plane is packed from Storm's AOVs on the GL side and handed to the device by the
    // rung HydraHandoff picks; when that rung is readback the node renders on the CPU.
    virtual std::optional<OpKind> opKind() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool canRenderOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    // Resident for Natron Utility, whose CPU render downloads the frame it renders on the device.
    virtual GpuWeight gpuWeight(double time,
                                ViewIdx view,
                                unsigned int mipmapLevel) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getSceneDisplaySource(double time,
                                       ViewIdx view,
                                       SceneDisplaySource* source) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Drops the stage and Storm engine the node keeps between renders.
    virtual void purgeCaches() OVERRIDE FINAL;

    /**
     * @brief Starts a refresh of the Settings Prim menu on a worker: Stage Default and every
     * RenderSettings prim under /Render of the input scene at the current frame, on the load set
     * of the viewer showing the node (SceneMenuRefresh::getContext()). The menu keeps its entries
     * until applySettingsPrimMenu() fills it with the job's result, which the worker queues to
     * the main thread. Main thread only; the node calls it itself, queued, whenever its input or
     * anything upstream changes. Null when a load change does not reach what the last one searched.
     **/
    std::shared_ptr<SceneMenuJob> refreshSettingsPrimMenu();

    /**
     * @brief Fills the menu with job's entries, keeping the chosen one even when the scene no
     * longer has it. False, leaving it alone, when job was superseded, cancelled or is not done.
     * Main thread only.
     **/
    bool applySettingsPrimMenu(const std::shared_ptr<SceneMenuJob>& job);

    /**
     * @brief The renderer a render at time and view uses: the Renderer knob's, else the one the
     * active render settings prim names, else Storm's. False with *error set when the prim names
     * a renderer no plug-in has, or the Settings Prim names no RenderSettings prim.
     **/
    bool activeRenderer(double time, ViewIdx view, std::string* rendererId, std::string* error) const;

    /**
     * @brief The camera a render of scene at time looks through, read on scene composed with the
     * payloads of loadSet: the active render settings prim's camera (the one at settingsPrim, else
     * the stage's), else, with no prim, the first camera; none for a UV Unwrap bake whose prim's
     * camera is no camera. renderer is the Renderer menu's id. Empty when the settings cannot be
     * read, a prim names no camera outside a bake, there is no camera, or an unloaded payload comes
     * before the first camera loadSet loads. fps is the project's frame rate. MT-safe.
     **/
    static std::string renderCameraOf(const ScenePayload& scene,
                                      const std::shared_ptr<const SceneLoadSet>& loadSet,
                                      double time,
                                      double fps,
                                      const std::string& settingsPrim,
                                      const std::string& renderer);

    /**
     * @brief The camera a render at time and view renders through, as an overlay maps onto the
     * output, and the scene it renders. False with *error set where the render would fail to
     * set up its camera. Evaluates the input, so never on the GUI thread.
     **/
    bool getOverlayCamera(double time, ViewIdx view, SceneRenderCamera* camera, std::string* error) const;

    // Of every render's setup, how many were read from the input's stage and how many reused one read
    // before for the same time, view, level, renderer, knobs and project format, and the same input
    // scene or one that differs only in the opinions on the setup's camera.
    static std::uint64_t renderSetupReadCount();
    static std::uint64_t renderSetupReuseCount();
    // Of those reuses, how many read the camera again because only its opinions moved.
    static std::uint64_t renderSetupCameraReadCount();
    // How many times a setup's camera structure digest walked the scene's layers.
    static std::uint64_t renderSetupStructureDigestCount();
    // How many times any USDRender read its active settings prim from a stage.
    static std::uint64_t settingsPrimReadCount();

    // Of every settings summary not already held under the node's hash, how many composed the
    // settings prim and how many reused one read before, from the same render settings scope
    // (HashNamespaces::settingsScope) or the same opinions on the prim.
    static std::uint64_t settingsSummaryReadCount();
    static std::uint64_t settingsSummaryReuseCount();
    // How many settings summaries evaluated the input scene: none is evaluated for a summary the
    // render settings scope finds.
    static std::uint64_t settingsSummaryEvaluationCount();
    // How many summaries were taken from a read of the same one running on another thread.
    static std::uint64_t settingsSummaryJoinCount();
    // How many times any USDRender queued the refresh of readers that hold a provisional summary
    // other than the one then read for their frame.
    static std::uint64_t settingsSummaryCorrectionCount();
    // How many AOV specs were made, not found under their key, and how many of those read the
    // input scene for the active prim rather than taking a render's.
    static std::uint64_t specAovsComputeCount();
    static std::uint64_t specAovsReadCount();
    // How many times any USDRender refreshed its readers' layers on the main thread because a spec
    // stored after a provisional answer declares other layers than that answer did.
    static std::uint64_t specLayersRefreshCount();
    // Waits up to timeoutMs for the settings worker's summary and spec reads to end. False on timeout.
    bool waitForSettingsReads(int timeoutMs) const;
    // For tests: called with the time on the thread of every summary read for a render settings
    // scope, once the scene is evaluated and before the summary is kept for the scope. An empty
    // hook removes it.
    static void setSettingsScopeStoreHookForTesting(const std::function<void(double time)>& hook);

    // The sample counts of the node's last render for a request that accepts refinement, -1 where
    // the renderer reported none.
    struct RefinementProgress {
        int samples = -1;
        int targetSamples = -1;
        bool partial = false;
    };
    RefinementProgress refinementProgress() const;

    // Where the node's render in flight is, as its delegate last reported (HydraRender::liveStatus()).
    struct LiveRenderStatus {
        // The delegate's progress annotation, empty if it gives none.
        std::string status;
        // The memory the delegate says it renders in, -1 where it reports none.
        std::int64_t memoryBytes = -1;
        // The samples of the frame so far and the target, -1 before it has shown one.
        int samples = -1;
        int targetSamples = -1;
    };
    // None while the node renders nothing. Any thread.
    std::optional<LiveRenderStatus> liveRenderStatus() const;
    // Whether any node has a render in flight, as liveRenderStatus() would give for it. Any thread.
    static bool anyLiveRenderStatus();

    // Whether Pause Refinement is on as last set, also on a render thread while the node renders.
    bool refinementPaused() const;

    /**
     * @brief Whether a viewer asking again may get a further pass of the current frame: Progressive is on, Pause
     * Refinement is off, and the renderer that resolves for the current frame is not Storm. Main thread only.
     **/
    bool mayRefine() const;

    // As mayRefine(), Pause Refinement aside: whether a viewer shows this node's renders refining. Main thread only.
    bool refinesInViewers() const;

    /**
     * @brief Ends the node's viewer renders under way, their delegate's session with them, and asks for no further
     * pass until the next render begins; the node's status says "Cancelled". Main thread only.
     **/
    void cancelViewerRenders();

    // True from a cancelViewerRenders() call until the next viewer render begins. Any thread.
    bool viewerRendersCancelled() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;
    // Of the render settings knobs upstream (HashNamespaces), the active prim's in the active
    // renderer's namespaces.
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual bool consumesHashNamespaces() const OVERRIDE FINAL
    {
        return true;
    }
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual ImageMetadata deriveOutputMetadata(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void scheduleSettingsPrimMenuRefresh();

    bool isDeepOutput() const;

    // Whether a deep output holds alpha and depth only.
    bool isOpacityOnlyOutput() const;

    // Shows the Deep Content knob when the output is deep.
    void refreshDeepContentVisibility();

    // Invalidates the node's data-kind cache when the Output knob has moved the kind.
    void refreshOutputDataKind();

    // Keeps a loaded renderer that is not installed as an entry of its own, so the project keeps it.
    void keepLoadedRenderer();

    // The Renderer knob's id: a delegate's, or kRenderDelegateSceneDefaultId.
    std::string rendererOverride() const;

    // The Settings Prim knob's path, empty for Stage Default.
    std::string settingsPrimOverride() const;

    // What a render at time, view and mipmap level asks the delegate for; defined where USD is included.
    struct RenderSetup;

    // The input scene at time and view and what its active render settings prim says; defined
    // where USD is included.
    struct ActiveSettings;

    struct SpecAovs;

    struct DeepChannel {
        // The channel's name in the output, and that of the delegate's deep channel that fills it.
        std::string name;
        std::string source;
        // Whether it holds light, which the camera's exposure scales.
        bool light;
    };

    // The channels of a deep output over spec's declared layers: R, G, B and A, then those layers'; A alone when opacityOnly.
    static void deepChannelPlan(const SpecAovs* spec,
                                bool opacityOnly,
                                std::vector<DeepChannel>* plan);

    typedef std::pair<double, int> FrameKey;

    // The frames whose entries a playback back and forth over a few frames reuses.
    static const std::size_t kRecentFrames = 8;

    // The latest kRecentFrames entries by key, the most recently used first.
    template <typename Key, typename Value>
    class RecentFrames {
    public:
        const Value* find(const Key& key)
        {
            for (typename std::list<std::pair<Key, Value>>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
                if (it->first == key) {
                    _entries.splice(_entries.begin(), _entries, it);

                    return &_entries.front().second;
                }
            }

            return nullptr;
        }

        // The entry of key, a default one when there is none, which drops the least recently used beyond kRecentFrames.
        Value& get(const Key& key)
        {
            if (!find(key)) {
                _entries.emplace_front(key, Value());
                if (_entries.size() > kRecentFrames) {
                    _entries.pop_back();
                }
            }

            return _entries.front().second;
        }

        void clear()
        {
            _entries.clear();
        }

    private:
        std::list<std::pair<Key, Value>> _entries;
    };

    // The node's hash with the frame: an image served from the cache under an earlier hash keeps that render's metadata.
    typedef std::pair<U64, FrameKey> HashedFrameKey;

    /**
     * The AOVs the active prim's RenderVars ask the active renderer for, of the frame, cached under
     * specKey() for the kRecentFrames last frames. Read from active when it is not null and the frame is not cached; null
     * when the scene cannot be read. The main thread outside a render never evaluates the input
     * for it: without active it is given, with *provisional set, the last one stored for any hash
     * and frame, or null, while the settings worker reads the frame's (readWantedSpecAovs()).
     **/
    std::shared_ptr<const SpecAovs> specAovs(double time, ViewIdx view, const ActiveSettings* active, bool* provisional = nullptr) const;

    // The frame keyed on the input's render settings scope, which holds every RenderVar and
    // product the active prim reads, so a camera edit finds the spec; on the render hash when the
    // scope is uncertain or the node moved since the render started.
    HashedFrameKey specKey(double time, ViewIdx view) const;

    // Takes no lock: it is reached from the node's hash refresh, which may run under _specMutex
    // on this thread. The specs are dropped by the next holder of _specMutex.
    void clearSpecAovs();

    // Under _specMutex: drops the specs stored before the last clearSpecAovs().
    void dropClearedSpecAovs() const;

    // On the settings worker: reads the spec of every frame the main thread was given a
    // provisional one for, under whatever hash the node has now.
    void readWantedSpecAovs() const;

    // What getComponentsNeededAndProduced() takes from a spec: its renderer and declared layers.
    static std::vector<std::string> specLayerIds(const std::shared_ptr<const SpecAovs>& spec);

    // Outside _specMutex: once the spec stored under key differs in its layers from the provisional
    // answer the main thread was given for frame, refreshes the readers of the node's layers, once.
    void settleGivenSpecLayers(const FrameKey& frame, const HashedFrameKey& key) const;

    // Queues the main-thread refresh of the node's metadata and of the layer menus downstream,
    // unless the node is stopping, its render is aborted or the application is quitting.
    void scheduleLayersRefresh() const;

    // Posts the settings worker's read of the summaries and specs the main thread was given
    // provisional ones for under hash, unless one is posted and not yet started.
    void postSettingsRead(U64 hash) const;

    // Keeps the layers and metadata to what the render gave, and returns the warning naming the RenderVars that render nothing.
    std::string followRenderedAovs(U64 hash,
                                   double time,
                                   ViewIdx view,
                                   const RenderSetup& setup,
                                   const HydraRender::Result& result);

    enum SettingsLoadEnum {
        // No payload open, for the main thread's provisional answer.
        eSettingsLoadNothing,
        // The payloads of the settings prim and of the camera it targets.
        eSettingsLoadSettingsPrim,
        // Every payload, for the render.
        eSettingsLoadEverything
    };

    // False with *error set to the message the node shows if the scene or its prim cannot be read.
    // The input is evaluated, and its stage composed, with load's payloads open.
    // sceneEvaluated: active->scene already holds the input evaluated with every payload, for load
    // eSettingsLoadEverything.
    bool readActiveSettings(double time, ViewIdx view, SettingsLoadEnum load, ActiveSettings* active, std::string* error, bool sceneEvaluated = false) const;

    // Sets active->scene to the input at time and view evaluated on loadSet under contextId,
    // everything without one.
    bool evaluateInput(double time, ViewIdx view, U64 contextId, const std::shared_ptr<const SceneLoadSet>& loadSet, ActiveSettings* active, std::string* error) const;

    // Sets active->scene to the input evaluated as eSettingsLoadSettingsPrim composes it, and
    // active->loadSet to the load set to compose it on.
    bool evaluateSettingsPrimScene(double time, ViewIdx view, ActiveSettings* active, std::string* error) const;

    // A digest of everything a summary of active's settings prim reads, 0 when it cannot tell.
    U64 settingsPrimDigest(const ActiveSettings& active) const;

    // What the output format and the renderer take from the active render settings prim.
    struct SettingsSummary {
        bool read = false;
        std::string error;
        bool hasPrim = false;
        int width = 0;
        int height = 0;
        double pixelAspectRatio = 1.;
        std::string renderer;
        // Natron Utility's overscan in pixels, 0 for another renderer, and its device setting.
        int overscan = 0;
        std::string utilityDevice;

        bool operator==(const SettingsSummary& other) const
        {
            return (read == other.read) && (error == other.error) && (hasPrim == other.hasPrim) && (width == other.width) && (height == other.height) && (pixelAspectRatio == other.pixelAspectRatio) && (renderer == other.renderer) && (overscan == other.overscan) && (utilityDevice == other.utilityDevice);
        }
    };

    SettingsSummary summarizeSettings(double time, ViewIdx view, SettingsLoadEnum load) const;
    // The key of the summary at time and view in the input's render settings scope. False when the
    // scope is uncertain or upstream reads context variables: the summary must evaluate the scene.
    bool settingsScopeKey(double time, ViewIdx view, U64* key) const;
    // RenderDelegates::availabilityGeneration() while the Renderer knob is Scene Default, 0 otherwise:
    // only Scene Default resolves through the delegates' availability.
    U64 settingsAvailabilityGeneration() const;
    // Drops the summaries kept under the node's hash once generation (settingsAvailabilityGeneration())
    // is not the one they were read under, and has the node's hash and metadata refreshed. A non-zero
    // generation older than RenderDelegates::availabilityGeneration() is ignored.
    void adoptSettingsGeneration(U64 generation) const;
    bool findScopedSettingsSummary(U64 key, SettingsSummary* summary) const;

    /**
     * @brief The summary at time and view under the node's hash, read with the settings prim's
     * payloads open. The main thread never evaluates the input: it is given the stored summary,
     * else, marked provisional (markOutputMetadataProvisional()), the last one stored for any
     * hash, time and view, or the project's format before any, while a worker reads the whole
     * one; when that differs, the output metadata is invalidated so that its readers ask again.
     **/
    SettingsSummary getSettingsSummary(double time, ViewIdx view) const;

    /**
     * @brief Stores summary, read under hash and generation (settingsAvailabilityGeneration()), and
     * tells the readers given another one for it to ask again. A summary the node moved away from
     * while it was read is not stored: what the main thread was given for its frame is kept, and
     * the frame is read again under the node's current hash.
     **/
    void storeSettingsSummary(U64 hash, U64 generation, double time, ViewIdx view, const SettingsSummary& summary) const;

    // Under _settingsSummariesMutex: records summary as what key's main-thread readers hold.
    void holdGivenSettingsSummary(const std::pair<double, int>& key, const SettingsSummary& summary) const;

    // On the worker: reads every summary the main thread was given a provisional one for under
    // the node's hash, and every one rereadSettingsSummary() asked for before the job started.
    void readGivenSettingsSummaries() const;

    // Has the worker read the summary at time and view again under the node's hash, for one read
    // for the scope that was not kept as the hash moved while it was read.
    void rereadSettingsSummary(double time, ViewIdx view) const;

    /**
     * @brief Reads and stores the summary at time and view under hash, off the main thread. A read
     * of the same summary already running on another thread is waited for and its summary taken,
     * rather than evaluating the input a second time.
     **/
    SettingsSummary readSettingsSummary(U64 hash, double time, ViewIdx view) const;

    // The render of time, view and level as the node's settings and input scene make it. False with
    // *error set to the message the node shows if it cannot render. primIdPlane: the render draws
    // the primId plane, whose table it then stores for the main thread.
    bool prepareRender(double time,
                       ViewIdx view,
                       unsigned int level,
                       bool primIdPlane,
                       RenderSetup* setup,
                       std::string* error);

    // What a render setup depends on besides what the stage says.
    struct RenderSetupKey {
        U64 sceneHash = 0;
        double time = 0.;
        int view = 0;
        unsigned int level = 0;
        std::string renderer;
        U64 knobs = 0;
        U64 project = 0;
        // sceneHash with the opinions on the setup's camera left out of the layers that author
        // nothing else; 0 when the setup has no camera.
        U64 structure = 0;

        bool operator==(const RenderSetupKey& other) const;
        // Equal but for the scene.
        bool sameSettings(const RenderSetupKey& other) const;
    };

    // False when the setup cannot be kept, because a knob has an expression.
    bool renderSetupKey(double time, ViewIdx view, unsigned int level, const ActiveSettings& active, RenderSetupKey* key) const;

    // setup's camera read again from active's stage, for a setup kept from a scene whose only
    // change is to the camera's own opinions.
    bool readSetupCamera(ActiveSettings* active, RenderSetup* setup, std::string* error) const;
    // Storm's sub-samples of setup's request from the settings prim's Samples and Motion Blur and
    // the camera's shutter as readSetupCamera() read them, and the closed-shutter warning.
    bool readSetupSubSamples(const ActiveSettings& active, RenderSetup* setup, std::string* error) const;

    // A stage of active's evaluated scene with everything loaded, and the frame's time code on it:
    // what readSetupCamera() reads, without the settings prim a kept setup already holds.
    bool borrowRenderStage(double time, ActiveSettings* active, std::string* error) const;

    // prepareRender() past the evaluation of the input, which active holds.
    bool readRenderSetup(double time, ViewIdx view, unsigned int level, bool primIdPlane, ActiveSettings* active, RenderSetup* setup, std::string* error);

    /**
     * Renders the live textures of active's scene at time, and the lens maps of the projections its
     * stage resolved, into their store, and lists them in setup. A valid lease in active is read
     * for the lens maps and released first, so no texture renders while the scene's layers are held
     * against a reload; without one, setup's lens maps are those of a kept setup of the same scene.
     **/
    void prepareLiveTextures(ActiveSettings* active, double time, RenderSetup* setup);

    // Whether the render under way is one a viewer waits for, rather than one for a file.
    bool rendersForViewer() const;

    /**
     * @brief Whether the render under way is held, for HydraRender::Request::holding: Pause Refinement is on, or
     * the viewer it renders for is paused. The function is safe to call from any thread.
     **/
    std::function<bool()> refinementHolding() const;

    // True from any thread once cancelViewerRenders() is called after this returned it. *cancels, if not null, gets
    // the count of cancels it is true after, for answerViewerCancels().
    std::function<bool()> cancelledByUser(U64* cancels = nullptr) const;

    // Ends viewerRendersCancelled() for the first cancels cancels, those a viewer render beginning now answers.
    void answerViewerCancels(U64 cancels);

    // Shows warning, or clears the node's message when it is empty.
    void showWarning(const std::string& warning);

    // Shows a viewer render's low-memory warning, or, when it is empty, clears the one shown if no
    // other message has replaced it since.
    void showMemoryWarning(const std::string& warning);

    bool progressive() const;

    /**
     * @brief Whether the render for refinement, the request's getRefinementInfo(), may return a partial pass:
     * Progressive is on, and for a playback frame, Playback Samples is First Pass.
     **/
    bool refines(const AbortableRenderInfoPtr& refinement) const;

    // Greys out the three refinement knobs while the renderer that resolves for the current frame
    // is Storm. Main thread only.
    void updateRefinementKnobs();

    // Whether the renderer that resolves for the current frame is Storm; false while it is not yet known.
    bool currentRendererIsStorm() const;

    void noteRefinement(const HydraRender::Result& result);

    // How many times in a row the engine refining the frame of refineKey was lost, this one counted
    // when lost is set.
    int engineLosses(std::uint64_t refineKey,
                     bool lost);

    // The warning a frame rendered to final after two engine losses left, until the render hash moves
    // from hash.
    std::string engineLossWarning(U64 hash);

    /**
     * @brief Shows what a render that stands left to say: the delegate's errors, else the setup's and
     * the delegate's warnings, else what it rendered only approximately (info), with the device it
     * rendered on when it named one.
     **/
    void showRenderMessages(const std::string& setupWarning,
                            const std::string& resultWarning,
                            const std::string& info,
                            const std::string& errors,
                            const std::string& device);

    // The colour the project's MaterialX constants are converted into: its OCIO config and working
    // space.
    std::shared_ptr<const MtlxColour> mtlxColour() const WARN_UNUSED_RETURN;

    // The Natron Utility device the active settings prim asks for at time and view, Auto without one.
    std::string utilityDevice(double time, ViewIdx view) const;

    // The output format in pixels and its pixel aspect ratio: the active prim's resolution and
    // pixel aspect ratio, the project's format without one. *overscan, when given, is the pixels a
    // Natron Utility render adds on every side of it. False when the render settings could not be
    // read, the project's format then standing in for theirs. *fromProject, when given, is whether
    // the format is the project's.
    bool outputFormat(double time, ViewIdx view, RectI* format, double* par, int* overscan = nullptr, bool* fromProject = nullptr) const;

    // The primId table of the output at time and view (every key under kUSDRenderMetadataPrimIdPrefix)
    // under primIdTableHash(), when a render or a reader off the main thread has stored it. Without
    // one, noteMiss records that a reader was given none, so that the store tells it to ask again.
    bool findPrimIdTable(U64 hash, double time, ViewIdx view, bool noteMiss, ImageMetadata* table);
    void storePrimIdTable(U64 hash, double time, ViewIdx view, const ImageMetadata& table);
    // The hash of the input, the only thing the table depends on: the node's own hash also moves
    // when a menu of its knobs is repopulated, which leaves the table it named unchanged.
    U64 primIdTableHash() const;

    KnobChoiceWPtr _settingsPrim;
    KnobBoolWPtr _headlight;
    KnobBoolWPtr _renderPurpose;
    KnobBoolWPtr _proxyPurpose;
    KnobBoolWPtr _guidePurpose;
    KnobChoiceWPtr _renderer;
    KnobChoiceWPtr _outputKind;
    KnobChoiceWPtr _deepContent;
    KnobBoolWPtr _progressive;
    KnobBoolWPtr _pauseRefinement;
    KnobChoiceWPtr _playbackSamples;
    // Pause Refinement as last set on the main thread, 1 or 0, or -1 before any edit.
    std::atomic<int> _pauseRefinementEdit { -1 };
    // Bumped by each cancelViewerRenders(). A count rather than a flag, so that a cancel made as a viewer render
    // begins is never lost to that render's clearing it.
    std::atomic<U64> _viewerCancels { 0 };
    std::atomic<U64> _viewerCancelsAnswered { 0 };
    std::atomic<bool> _settingsPrimMenuRefreshPending;
    enum AovRefreshEnum {
        eAovRefreshMetadata = 1,
        eAovRefreshLayers = 2
    };
    // The AovRefreshEnum changes the queued main-thread refresh is yet to take, 0 when none is queued.
    std::atomic<int> _aovRefreshPending { 0 };
    mutable std::mutex _specMutex;
    // Under _specMutex: the specs by specKey(), the last one stored, the frames the main
    // thread was given a provisional one for, and the value of _specGeneration the specs were
    // last dropped at. Every call that can refresh the node's hash (specKey() included) is made
    // outside it.
    mutable RecentFrames<HashedFrameKey, std::shared_ptr<const SpecAovs>> _specAovs;
    mutable std::shared_ptr<const SpecAovs> _lastSpecAovs;
    mutable std::set<FrameKey> _specAovsWanted;
    // Under _specMutex: the layers (specLayerIds()) of the provisional answer each frame's main-thread
    // readers hold. Kept when a posted read is dropped, so that a later store still corrects them.
    mutable std::map<FrameKey, std::vector<std::string>> _specLayersGiven;
    mutable U64 _specAovsDroppedAt = 0;
    // Incremented by clearSpecAovs(); a read begun before an increment is not stored.
    std::atomic<U64> _specGeneration { 0 };
    // The AOVs each renderer gave no buffer for in its last render, whose layers are left out.
    std::set<std::pair<std::string, std::string>> _refusedAovs;
    // The layer metadata of the last render of each frame under each hash, from the delegate's render stats.
    RecentFrames<HashedFrameKey, ImageMetadata> _aovMetadata;
    SceneMenuRefresh _settingsPrimMenuRefresh;
    // Each read of the settings evaluates the input on its own load set, under its own id.
    const U64 _settingsNothingContextId;
    const U64 _settingsPrimContextId;
    // A provisional summary the main thread was given, under the hash it was given for.
    struct GivenSettingsSummary {
        U64 hash = 0;
        SettingsSummary summary;
    };
    mutable std::mutex _settingsSummariesMutex;
    // Under _settingsSummariesMutex: the summaries of the node's hash _settingsSummariesHash, the
    // provisional ones the main thread was given while the worker reads them, the last one stored,
    // and whether a readGivenSettingsSummaries() is posted and not yet started.
    mutable U64 _settingsSummariesHash;
    mutable std::map<std::pair<double, int>, SettingsSummary> _settingsSummaries;
    mutable std::map<std::pair<double, int>, GivenSettingsSummary> _settingsSummariesGiven;
    // Under _settingsSummariesMutex: the provisional summary the main-thread readers of each frame
    // still hold after the hash it was given under was left before a read could correct it. The
    // next summary stored for the frame under the node's hash is compared with it.
    mutable std::map<std::pair<double, int>, SettingsSummary> _settingsSummariesHeld;
    // Under _settingsSummariesMutex: the settingsAvailabilityGeneration() that _settingsSummaries
    // and _settingsSummariesGiven were read under.
    mutable U64 _settingsSummariesGeneration;
    // The times and views rereadSettingsSummary() asked for, until the worker reads them.
    mutable std::set<std::pair<double, int>> _settingsSummariesRereads;
    // The summaries read, by time, view and settingsPrimDigest(), whatever the node's hash.
    mutable std::map<std::tuple<double, int, U64>, SettingsSummary> _settingsSummariesByContent;
    // The summaries read, by settingsScopeKey(), whatever the node's hash.
    mutable std::map<U64, SettingsSummary> _settingsSummariesByScope;
    mutable bool _hasLastSettingsSummary;
    mutable SettingsSummary _lastSettingsSummary;
    mutable bool _settingsSummariesPosted;
    // Under _settingsSummariesMutex: the summaries readSettingsSummary() is reading, by hash, time
    // and view, signalled by _settingsSummaryReadDone as each ends.
    mutable std::set<std::tuple<U64, double, int>> _settingsSummariesReading;
    mutable std::condition_variable _settingsSummaryReadDone;
    std::mutex _primIdTablesMutex;
    // Under _primIdTablesMutex: the tables of the node's hash _primIdTablesHash, and the frames
    // whose readers were given none.
    U64 _primIdTablesHash;
    std::map<std::pair<double, int>, ImageMetadata> _primIdTables;
    std::set<std::pair<double, int>> _primIdTablesMissed;
    mutable SceneWorker _settingsWorker;
    typedef std::pair<RenderSetupKey, std::shared_ptr<const RenderSetup>> KeptRenderSetup;
    std::mutex _renderSetupsMutex;
    // Under _renderSetupsMutex: the setups read last, most recently used first.
    std::list<KeptRenderSetup> _renderSetups;
    std::mutex _memoryWarningMutex;
    // Under _memoryWarningMutex: the low-memory warning last shown, empty if none is.
    std::string _memoryWarning;
    mutable std::mutex _refinementMutex;
    // Under _refinementMutex: the counts refinementProgress() gives, the refine key whose engine
    // losses are counted, and the engine-loss warning with the render hash it stands for.
    RefinementProgress _refinementProgress;
    std::uint64_t _lostRefineKey = 0;
    int _engineLosses = 0;
    U64 _engineLossHash = 0;
    std::string _engineLossWarning;
    // A frame of many sub-samples outlasts the edits made while the viewer waits for it, and an
    // edit keeps the oldest viewer render running. The hash also moves mid-render as the upstream
    // scene settles, which is no edit.
    LoopEndCooks _cooks { this, LoopEndCooks::eStaleWhenEdited };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDRender_h
