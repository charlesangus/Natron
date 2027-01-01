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

#ifndef NATRON_ENGINE_VIEWERNODE_H
#define NATRON_ENGINE_VIEWERNODE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "Engine/BufferableObject.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Raw/RawDisplay.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/OverlayImage.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RenderScheduler.h"
#include "Engine/SceneDisplaySource.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/SchedulerEligibility.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInputLocks.h"
#include "Engine/ViewerMarkers.h"
#include "Engine/ViewerProcess.h"
#include "Engine/ViewerVisualisers.h"
#include "Serialization/SerializationFwd.h"

// Script names of the Viewer node's knobs.
#define kViewerParamEnableGain "enableGain"
#define kViewerParamGain "gain"
#define kViewerParamEnableGamma "enableGamma"
#define kViewerParamGamma "gamma"
#define kViewerParamCheckerboard "enableCheckerBoard"
#define kViewerParamDisplay "display"
#define kViewerParamView "view"
#define kViewerParamLook "look"
#define kViewerParamEnableViewerProcess "enableViewerProcess"
#define kViewerParamViewerProcess "viewerProcess"
#define kViewerParamNewViewerProcess "newViewerProcess"
#define kViewerParamProcessOutput "processOutput"
#define kViewerParamGainOrder "gainOrder"
#define kViewerParamDisplayChannels "displayChannels"
#define kViewerParamDisplayChannelsB "displayChannelsB"
#define kViewerParamLayer "layer"
#define kViewerParamAlphaChannel "alphaChannel"
#define kViewerParamAInput "aInput"
#define kViewerParamBInput "bInput"
// The id of the catalogue snapshot each side shows in place of its input, empty for none.
#define kViewerParamASnapshot "aSnapshot"
#define kViewerParamBSnapshot "bSnapshot"
// Followed by the input number, counted from 1.
#define kViewerParamLockedInputPrefix "lockedInput"
#define kViewerParamOperation "operation"
#define kViewerParamWipeCenter "wipeCenter"
#define kViewerParamWipeAmount "wipeAmount"
#define kViewerParamWipeAngle "wipeAngle"
#define kViewerParamActiveView "activeView"
#define kViewerParamEnableFps "enableFps"
#define kViewerParamFps "desiredFps"
// The playback timer divides by the frame rate; 0.1 is the fps box's smallest step.
#define kViewerMinimumFps 0.1
#define kViewerParamInPoint "inPoint"
#define kViewerParamOutPoint "outPoint"
#define kViewerParamEnableUserRoI "enableRegionOfInterest"
#define kViewerParamUserRoIBottomLeft "userRoIBottomLeft"
#define kViewerParamUserRoISize "userRoISize"
#define kViewerParamClipToFormat "clipToFormat"
#define kViewerParamFullFrame "fullFrame"
#define kViewerParamEnableDownscale "enableDownscale"
#define kViewerParamDownscaleLevel "downscaleLevel"
#define kViewerParamMaxSamples "maxSamples"
#define kViewerParamRenderEverything "renderEverything"
#define kViewerParamEnableRenderRegion "enableRenderRegion"
#define kViewerParamRefinementPaused "refinementPaused"
#define kViewerParamPolygonBudgetGroup "polygonBudgetGroup"
#define kViewerParamPolygonBudget "polygonBudget"
#define kViewerParamPolygonLimit "polygonLimit"
#define kViewerParamLoadBudget "loadBudget"
#define kViewerParamLoadLimit "loadLimit"
#define kViewerParamCountWholeScene "countWholeScene"
#define kViewerParamCullDistance "cullDistance"
#define kViewerParamFractionDistance "fractionDistance"
#define kViewerParamFractionPercent "fractionPercent"
#define kViewerParamBudgetBoxes "budgetBoxes"
#define kViewerParamApplyCameraExposure "applyCameraExposure"
#define kViewerParamMapSiblingOverlays "mapSiblingOverlays"
#define kViewerParamView3D "view3D"
#define kViewerParamPlateEnabled "plateEnabled"
#define kViewerParamPlateInput "plateInput"
#define kViewerParamPlateOpacity "plateOpacity"
#define kViewerParamSdfAdaptivity "sdfAdaptivity"
#define kViewerParamVisualisers "visualisers"
#define kViewerParamShowVisualisers "showVisualisers"
#define kViewerParamOwner "owner"
// The settings of the hidden ShaderViews a Viewer shows shader nodes through, named as the
// ShaderView's own knobs.
#define kViewerParamShaderShape "shape"
#define kViewerParamShaderRenderer "renderer"
#define kViewerParamShaderResolution "resolution"
#define kViewerParamShaderSamples "samples"
#define kViewerParamShaderUdimTile "udimTile"
#define kViewerParamShaderUdimAll "udimAll"
#define kViewerParamShaderSize "size"
#define kViewerParamShaderEnvironment "environment"
#define kViewerParamShaderLightRotation "lightRotation"
#define kViewerParamShaderLightTilt "lightTilt"

NATRON_NAMESPACE_ENTER

class UpdateViewerParams; // ViewerInstancePrivate
class ScenePayload;
class CleanHashSnapshot; // Node.h

typedef std::map<NodePtr, NodeRenderStats > RenderStatsMap;

struct ShadowPlacement;

/**
 * @brief The GPU regions of one viewer render, as the cache-ignoring shadow plan placed them, for the GUI thread to read
 * after the render is over. Nodes are held weakly because they may be gone by then, and a node with several tasks, or in
 * several merged graphs, appears once. No regions and no node runs means there is nothing to draw.
 **/
struct GpuPlacementSnapshot {
    // An input of a node, which is how the node graph finds a pipe.
    struct Pipe {
        NodeWPtr destNode;
        int inputNb = -1;
    };

    struct Member {
        NodeWPtr node;

        // Some task of the node stayed out of every region in the shadow plan.
        bool mixed = false;
    };

    // A pipe that ends a region. A region feeding the viewer has none for it: the viewer is not a task of the graph.
    struct Exit {
        Pipe pipe;
        FrameGraph::PlacementReason reason = FrameGraph::PlacementReason::None;
        std::string detail;

        // The tasks reading this pipe differ on the reason, or on whether the pipe ends a region at all.
        bool mixed = false;
    };

    struct Region {
        std::vector<Member> members;
        std::vector<Exit> exits;

        // Pipes bringing an image in from the CPU. A pipe from another region is one of that region's exits instead.
        std::vector<Pipe> entries;

        // The real plan's region on these members did not run on the GPU, which only a real render can know.
        bool fellBack = false;
        std::string fallbackReason;
        bool deviceLost = false;
        int retries = 0;

        // The merged graphs differ on whether or why this region fell back.
        bool fallbackMixed = false;
    };

    std::vector<Region> regions;

    // A node with a task in the real render, on the GPU or not.
    struct NodeRun {
        NodeWPtr node;

        // Some task of the node computed pixels rather than taking them all from the cache or passing its input
        // through.
        bool ran = false;
    };

    // Empty when the snapshot does not come from a render that recorded which nodes computed pixels.
    std::vector<NodeRun> nodeRuns;

    // Which devices the tasks of a node were planned on in the shadow plan, a node on both when its tasks differ, plus
    // for nodes the plan left out, such as cached ones, the devices the render ran them on.
    struct NodeDevice {
        NodeWPtr node;
        bool cpu = false;
        bool gpu = false;
    };

    // In the order the graphs first name each node.
    std::vector<NodeDevice> devices;
};

typedef std::shared_ptr<const GpuPlacementSnapshot> GpuPlacementSnapshotPtr;

// Whether a and b would draw the same, which is what decides if the GUI has anything new to show.
bool sameGpuPlacement(const GpuPlacementSnapshot& a, const GpuPlacementSnapshot& b);

/**
 * @brief Gathers the graphs one viewer render builds, one per split RoI rect and one per A/B input, on its render thread,
 * and merges them. Regions of different graphs that share a node become one region.
 **/
class GpuPlacementSnapshotBuilder {
public:
    // shadow must come from placing real.
    void addGraph(const FrameGraph& real, const ShadowPlacement& shadow);

    // For a graph placement left alone because there is no GPU, which contributes no region.
    void addUnplacedGraph();

    // As addUnplacedGraph(), keeping real's tasks so that finishGraph() can tell which of them ran.
    void addUnplacedGraph(const FrameGraph& real);

    /**
     * @brief Called once the most recently added graph has rendered. renderedNodes are the nodes that computed pixels
     * in it; null when the render did not record them.
     **/
    void finishGraph(EffectInstance::RenderRoIRetCode retCode,
                     const std::vector<RegionFallback>& fallbacks,
                     const std::unordered_set<const Node*>* renderedNodes = nullptr);

    /**
     * @brief The merged snapshot. Null when no graph was added, or one was aborted: a newer render has then been asked
     * for, which may already have published, so this one must not overwrite it.
     **/
    GpuPlacementSnapshotPtr build() const;

    // Whether some graph was added with a shadow plan, rather than left unplaced.
    bool hasPlacedGraph() const;

private:
    struct TaskPlan {
        NodeWPtr node;
        int region = -1;
        int realRegion = -1;
        bool ran = false;
        FrameGraph::PlacementReason reason = FrameGraph::PlacementReason::None;
        std::string detail;
    };

    struct EdgePlan {
        int source = -1;
        int dest = -1;
        int inputNb = -1;
    };

    struct GraphPlan {
        std::vector<TaskPlan> tasks;
        std::vector<EdgePlan> edges;
        int regionCount = 0;
        std::vector<RegionFallback> fallbacks;
        bool recordsRuns = false;
    };

    std::vector<GraphPlan> _graphs;
    bool _aborted = false;
    bool _placed = false;
};

/**
 * @brief Whether a viewer edit drafts. It keeps a rolling estimate of what an update would cost at the viewer's
 * own level, from the updates rendered so far scaled by their pixel ratio, and turns draft off once that fits the
 * frame budget, back on once it overruns it. The gap between the two thresholds keeps it from toggling per frame.
 **/
class AdaptiveDraft {
public:
    static constexpr double kBudgetMs = 1000. / 30.;
    static constexpr double kEnterFullRatio = 0.8;
    static constexpr double kLeaveFullRatio = 1.25;

    /**
     * @brief Notes an update rendered at renderedLevel in ms, for a viewer whose own level is fullLevel.
     **/
    void noteRender(double ms, unsigned int renderedLevel, unsigned int fullLevel);

    // Whether the next update drafts. True until a render has been noted.
    bool drafts() const
    {
        return !_full;
    }

    // The estimated cost of an update at the viewer's own level, negative before any render has been noted.
    double predictedFullMs() const
    {
        return _predictedFullMs;
    }

    void reset();

private:
    double _predictedFullMs = -1.;
    bool _full = false;
};

class ViewerArgs
{
public:
    EffectInstancePtr activeInputToRender;
    bool deepUpstream;
    bool rawUpstream = false;
    // The input is a scene: renderViewer_internal() evaluates it through the scene action and
    // renders no texture for it.
    bool sceneUpstream = false;
    // The input is geometry, which the 3D view shows through the viewer's own geometry layer;
    // sceneUpstream is set along with it.
    bool geometryUpstream = false;
    // Set when input A is an image node whose declared scene the 3D view shows instead of its
    // image. activeInputToRender is then the input it names, or this node itself when that input is
    // unconnected, which displaySceneConnected tells apart.
    EffectInstancePtr displaySource;
    int displaySceneInput = -1;
    bool displaySceneConnected = false;
    // For geometry input A shows from upstream of the geometry paint preview's geometry input:
    // that node, whose binding the 3D view shows on the geometry.
    EffectInstancePtr geometryPreview;
    std::optional<RawDisplay::Normalisation> rawNormalisation;
    bool forceRender;
    int activeInputIndex;
    // The hash of activeInputToRender under the context the viewer requests it under, whose key
    // is activeInputContextKey: 0 when that context is empty.
    U64 activeInputHash;
    U64 activeInputContextKey = 0;
    // Under a Viewer Process, activeInputToRender is the process root and processContext the context
    // it renders under, which names processInput, the input the viewer shows through it; both null
    // otherwise.
    EffectInstancePtr processInput;
    RenderContextPtr processContext;
    UpdateViewerParamsPtr params;
    RenderingFlagSetterPtr isRenderingFlag;
    bool draftModeEnabled;
    unsigned int mipmapLevelWithDraft, mipmapLevelWithoutDraft;
    DisplayChannelsEnum channels;
    bool userRoIEnabled;
    bool mustComputeRoDAndLookupCache;
    bool isDoingPartialUpdates;
    // Taken before the render reads anything.
    std::shared_ptr<const CleanHashSnapshot> cleanHash;
    // Nodes upstream whose overlay images this render has to bring up to date first.
    std::vector<EffectInstancePtr> staleOverlayImageEffects;
    // Keep those nodes' last images on screen for as long as this render is alive to replace them.
    std::vector<std::shared_ptr<void>> overlayImagePassesPending;
    OverlayImageRequest overlayImageRequest;
};

class ViewerInstance
    : public OutputEffectInstance,
      public ViewerInputLocksI {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

    friend class ViewerCurrentFrameRequestScheduler;
    friend class GpuPlacementPlanner;
    friend struct ViewerInstanceTestAccess;

public:
    static EffectInstance* BuildEffect(NodePtr n) WARN_UNUSED_RETURN;

    // The order of the budgetBoxes knob's entries.
    enum BudgetBoxesEnum {
        eBudgetBoxesBoxWire,
        eBudgetBoxesBoxShaded,
        eBudgetBoxesMarker,
        eBudgetBoxesOff
    };

    static std::vector<ChoiceOption> getBudgetBoxesChoices();

    /**
     * @brief The tooltip of a polygon budget knob, by its script name here; the Preferences knob of
     * the same setting shares it.
     **/
    static std::string getPolygonBudgetHint(const std::string& name);

    ViewerInstance(NodePtr node);

    virtual ~ViewerInstance();

    /**
     * @brief Whether any viewer of the process has an input connected, or one queued to connect.
     * When none has, no walk downstream of a node other than a viewer can reach a viewer.
     **/
    static bool isAnyViewerConnected() WARN_UNUSED_RETURN;

    /**
     * @brief Appends to viewers, once each, the viewers of the process with an input connected
     * to a node of the body of the loop block end ends, whose output those viewers show
     * (LoopBlockEnd::viewersOfTheBodyShowItsOutput()), though it is downstream of what they show.
     **/
    static void appendViewersShowingBodyOf(const Node* end,
                                           std::list<ViewerInstance*>* viewers);

    OpenGLViewerI* getUiContext() const WARN_UNUSED_RETURN;

    /**
     * @brief RawDisplay::label() of the raw input textureIndex last showed, or an empty string
     * when that input is not raw.
     **/
    std::string getRawDisplayLabel(int textureIndex) const WARN_UNUSED_RETURN;

    typedef std::function<void(Serialization::SceneViewSerialization*)> SceneViewSaver;

    /**
     * @brief The draw states and loads of the 3D view as the project was opened with them, or once
     * setSceneViewSaver() is called, as the saver saves them. Main thread.
     **/
    Serialization::SceneViewSerialization getLoadedSceneView() const;

    /**
     * @brief Hands saving the 3D view to saver, which any thread that saves the project runs, and
     * forgets the view the project was opened with. An empty saver saves nothing; this returns
     * once a saver running has.
     **/
    void setSceneViewSaver(const SceneViewSaver& saver);

    // What the project saves of the 3D view. Any thread.
    void sceneViewToSerialization(Serialization::SceneViewSerialization* serialization) const;

    // Which of the viewer's 3D bars show: as the project was opened with them, then as the tab sets them. Any thread.
    Serialization::ViewerBarsSerialization getViewerBars() const;

    void setViewerBars(const Serialization::ViewerBarsSerialization& bars);

    ///Called upon node creation and then never changed
    void setUiContext(OpenGLViewerI* viewer);

    virtual bool supportsMultipleClipDepths() const OVERRIDE FINAL
    {
        return true;
    }

    virtual bool supportsMultipleClipFPSs() const OVERRIDE FINAL
    {
        return true;
    }

    /**
     * @brief Set the uiContext pointer to NULL, preventing the gui to be deleted twice when
     * the node is deleted.
     **/
    void invalidateUiContext();
    // What the viewer shows of input A.
    enum ActiveDisplayEnum {
        // A's image, in the 2D view.
        eActiveDisplayImage = 0,
        // A's scene or geometry, in the 3D view.
        eActiveDisplayScene,
        // The scene an image node on A declares as its display source, in the 3D view.
        eActiveDisplayImageScene,
    };

    enum ViewerRenderRetCode
    {
        //The render failed and should clear to black the viewer and stop any ongoing playback
        eViewerRenderRetCodeFail = 0,

        //The render did nothing requiring updating the current texture
        //but just requires a redraw (something like aborted generally)
        eViewerRenderRetCodeRedraw,

        //The viewer needs to be cleared out to black but should not interrupt playback
        eViewerRenderRetCodeBlack,

        //The viewer did update or requires and update to the texture displayed
        eViewerRenderRetCodeRender,
    };


    ViewerRenderRetCode getRenderViewerArgsAndCheckCache_public(SequenceTime time,
                                                                bool isSequential,
                                                                ViewIdx view,
                                                                int textureIndex,
                                                                U64 viewerHash,
                                                                bool canAbort,
                                                                const NodePtr& rotoPaintNode,
                                                                const RenderStatsPtr& stats,
                                                                ViewerArgs* outArgs);

    typedef NATRON_NAMESPACE::SchedulerEligibility SchedulerEligibility;

    static void scanFrameArgsForScheduler(const std::map<NodePtr, ParallelRenderArgsPtr>& args, SchedulerEligibility* eligibility);

    /**
     * @brief Whether the viewer frame eligibility describes may be rendered by the RenderScheduler. When it may not
     * and reason is not null, *reason names the first cause.
     **/
    static bool isFrameEligibleForScheduler(const SchedulerEligibility& eligibility, const char** reason);

    /**
     * @brief The node nearest to input, input included, among input and the nodes upstream of it, that returned
     * a partial pass in the request of info. Null when none did.
     **/
    static EffectInstancePtr getRefinementSource(const EffectInstancePtr& input, const AbortableRenderInfoPtr& info);

    /**
     * @brief Whether the viewer asks for the pass after the one it shows from input: true when a node upstream of
     * input, input included, returned a partial pass in the request of info and does not hold it under Pause
     * Refinement. With info null, true when an upstream USDRender may give a further pass (USDRender::mayRefine()).
     * Main thread only when info is null.
     **/
    static bool wantsRefinementFollowUp(const EffectInstancePtr& input, const AbortableRenderInfoPtr& info);

    /**
     * @brief Sets the sample counts and paused state of params from source, the node getRefinementSource()
     * gave, when params is a refining pass of a USDRender: the counts source gave params->abortInfo, not those
     * of another request rendering it. Clears them otherwise.
     **/
    static void noteRefinementProgress(const EffectInstancePtr& source, UpdateViewerParams* params);

    /**
     * @brief Sets the paused mark of the counter on each viewer texture whose counter counts source, without
     * rendering. Does nothing off the main thread.
     **/
    static void noteRefinementPauseChanged(const EffectInstancePtr& source, bool paused);

    typedef std::function<void(const FrameRenderContextPtr& context, std::map<ImageLayerDesc, ImagePtr>* rootPlanes)>
        SchedulerResultHook;

    /**
     * @brief Runs hook on the render thread each time a frame the viewer submitted to the RenderScheduler has
     * finished, before the viewer reads what it rendered, so that a test can stand in for the scheduler's result. An
     * empty hook removes it.
     **/
    static void setSchedulerResultHookForTests(const SchedulerResultHook& hook);

    /**
     * @brief Whether viewer renders place a shadow plan and publish a snapshot. Off by default, for every viewer.
     * Turning it on discards every earlier snapshot and asks each viewer for a dry run.
     **/
    static void setGpuPlacementOverlayEnabled(bool enabled);
    static bool isGpuPlacementOverlayEnabled();

    /**
     * @brief Asks for a plan of the current frame and view, without rendering, on a thread of the viewer once the
     * requests have paused. A burst of requests gives one plan. It does nothing while the overlay is off and it is held
     * during playback, a paint stroke, tracking and a project load. May be called from any thread.
     **/
    void requestGpuPlacementDryRun();
    static void requestGpuPlacementDryRunForEveryViewer();

    /**
     * @brief How many dry runs viewers have carried out in this process.
     **/
    static int getGpuPlacementDryRunCountForTests();

    /**
     * @brief Makes every viewer behave as if it were playing back.
     **/
    static void setGpuPlacementFrozenForTests(bool frozen);

    void getRenderAgesForTests(int textureIndex, U64* renderAge, U64* displayAge) const;

    /**
     * @brief How many shadow plans viewer renders have placed in this process.
     **/
    static int getGpuShadowPlacementCountForTests();

    /**
     * @brief The placement of the last viewer render that reached the RenderScheduler or of the last dry run, null while
     * the overlay is off or before either since it was turned on. May be called from any thread.
     **/
    GpuPlacementSnapshotPtr getGpuPlacementSnapshot() const;

    /**
     * @brief The context this viewer requests its inputs under, restricted to what input's output
     * reads: null when input reads none of it, as for every node while no node reads
     * RenderContextName::viewerDisplay(). A colour picker or info bar reading input outside a
     * render opens an ActionContextScope with it to see what the viewer shows. Any thread.
     **/
    RenderContextPtr getInputDisplayContext(const EffectInstancePtr& input,
                                            U64* contextKey = 0) const;

    /**
     * @brief Moves this viewer's hash and refreshes what the GUI shows of its input's format, after
     * a node changed whether it reads RenderContextName::viewerDisplay(). Main thread.
     **/
    void onViewerDisplayReadersChanged();

    virtual bool getInputContexts(int inputNb,
                                  double time,
                                  ViewIdx view,
                                  const RenderContextPtr& context,
                                  std::vector<RenderContextPtr>* contexts) const OVERRIDE FINAL;

    virtual RenderContextReadSet getOverriddenContextVariables(int inputNb) const OVERRIDE FINAL;

    virtual void getContextNodeRequests(double time,
                                        ViewIdx view,
                                        const RenderContextPtr& context,
                                        const RectD& roi,
                                        std::vector<ContextNodeRequest>* requests) const OVERRIDE FINAL;

    virtual void appendExtraRenderTreeNodes(std::vector<NodePtr>* nodes) const OVERRIDE FINAL;

private:
    // Swaps args' active input for the Viewer Process root when one applies, and sets the key of
    // the context the viewer requests what it renders under.
    void resolveActiveInputContext(ViewerArgs* args) const;

    // Registers this viewer on the Viewer Process group's Output, so edits inside the group reach it.
    void refreshViewerProcessRegistration();

    /**
     * @brief Look-up the cache and try to find a matching texture for the portion to render.
     **/
    ViewerRenderRetCode getRenderViewerArgsAndCheckCache(SequenceTime time,
                                                         bool isSequential,
                                                         ViewIdx view,
                                                         int textureIndex,
                                                         U64 viewerHash,
                                                         const NodePtr& rotoPaintNode,
                                                         const AbortableRenderInfoPtr& abortInfo,
                                                         const RenderStatsPtr& stats,
                                                         ViewerArgs* outArgs);

    /**
     * @brief Setup the ViewerArgs struct with the info requested by the user from the Viewer UI.
     * Returns false once the UI context is cleared.
     **/
    bool setupMinimalUpdateViewerParams(const SequenceTime time,
                                        const ViewIdx view,
                                        const int textureIndex,
                                        const AbortableRenderInfoPtr& abortInfo,
                                        const bool isSequential,
                                        ViewerArgs* outArgs);

    /**
     * @brief Get the RoI from the Viewer and lookup the cache for a texture at the given mipmapLevel.
     * setupMinimalUpdateViewerParams(...) MUST have been called before.
     * When returning this function, the UpdateViewerParams will have been filled entirely
     * and if the texture was found in the cache, the shared pointer outArgs->params->cachedFrame will be valid.
     * This function may fail or ask to just redraw or ask to clear the viewer to black depending on it's return
     * code.
     **/
    ViewerRenderRetCode getViewerRoIAndTexture(const RectD& rod,
                                               const U64 viewerHash,
                                               const bool useCache,
                                               const bool isDraftMode,
                                               const unsigned int mipmapLevel,
                                               const RenderStatsPtr& stats,
                                               ViewerArgs* outArgs);


    /**
     * @brief Calls getViewerRoIAndTexture(). If called on the main-thread, the parameter
     * useOnlyRoDCache should be set to true. If it did not lookup the cache it will not
     * set the member mustComputeRoDAndLookupCache of the ViewerArgs struct. In that case
     * this function should be called again later on by the render thread with the parameter
     * useOnlyRoDCache to false.
     **/
    ViewerRenderRetCode getRoDAndLookupCache(const bool useOnlyRoDCache,
                                             const U64 viewerHash,
                                             const NodePtr& rotoPaintNode,
                                             const RenderStatsPtr& stats,
                                             ViewerArgs* outArgs);

public:


    /**
     * @brief This function renders the image at time 'time' on the viewer.
     * It first get the region of definition of the image at the given time
     * and then deduce what is the region of interest on the viewer, according
     * to the current render scale.
     * Then it looks-up the ViewerCache to find an already existing frame,
     * in which case it copies directly the cached frame over to the PBO.
     * Otherwise it just calls renderRoi(...) on the active input
     * and then render to the PBO.
     **/
    ViewerRenderRetCode renderViewer(ViewIdx view,
                                     bool singleThreaded,
                                     bool isSequentialRender,
                                     U64 viewerHash,
                                     bool canAbort,
                                     const NodePtr& rotoPaintNode,
                                     bool useTLS,
                                     ViewerArgsPtr args[2],
                                     const ViewerCurrentFrameRequestSchedulerStartArgsPtr& request,
                                     const RenderStatsPtr& stats) WARN_UNUSED_RETURN;

    struct PendingViewerRender;

    /**
     * @brief One playback frame of the A and B inputs, rendered without any thread waiting on the RenderScheduler:
     * preparePlaybackFrame() runs on the scheduler thread and submits the inputs, finishPlaybackFrame() converts what
     * they rendered once their futures finished.
     **/
    struct PlaybackFrame {
        int time = 0;
        ViewIdx view;
        RenderStatsPtr stats;
        U64 viewerHash = 0;
        ViewerArgsPtr args[2];
        bool inputRenders[2] = { false, false };
        bool hadRender[2] = { false, false };
        U64 renderAges[2] = { 0, 0 };
        std::shared_ptr<PendingViewerRender> pending[2];
        // An input that must render synchronously, which only finishPlaybackFrame() on the fallback worker may do.
        bool deferred[2] = { false, false };
        ViewerRenderRetCode ret[2] = { eViewerRenderRetCodeRedraw, eViewerRenderRetCodeRedraw };
        std::vector<FrameFuturePtr> futures;
        std::vector<AbortableRenderInfoPtr> futureAbortInfos;
        // Those of every input that renders.
        std::vector<AbortableRenderInfoPtr> abortInfos;
        int futuresOutstanding = 0;
        BufferableObjectPtrList toAppend;
        bool failed = false;
    };

    enum PlaybackFrameStageEnum {
        // Nothing is left to render: toAppend holds what to display.
        ePlaybackFrameStageDone,
        // finishPlaybackFrame() may run once every future finished.
        ePlaybackFrameStageAwaitFutures,
        // finishPlaybackFrame() must run on the fallback worker.
        ePlaybackFrameStageFallback
    };

    PlaybackFrameStageEnum preparePlaybackFrame(PlaybackFrame* frame) WARN_UNUSED_RETURN;

    void finishPlaybackFrame(PlaybackFrame& frame);

    ViewerRenderRetCode getViewerArgsAndRenderViewer(SequenceTime time,
                                                     bool canAbort,
                                                     ViewIdx view,
                                                     U64 viewerHash,
                                                     const NodePtr& rotoPaintNode,
                                                     const RotoStrokeItemPtr& strokeItem,
                                                     const RenderStatsPtr& stats,
                                                     ViewerArgsPtr* argsA,
                                                     ViewerArgsPtr* argsB);

    void aboutToUpdateTextures();

    void updateViewer(UpdateViewerParamsPtr & frame);

    /**
     *@brief Bypasses the cache so the next frame will be rendered fully
     **/
    void forceFullComputationOnNextFrame();
    virtual void clearLastRenderedImage() OVERRIDE FINAL;

    void disconnectViewer();

    void disconnectTexture(int index, bool clearRod);

    /**
     * @brief What a failed current-frame render does: clears the viewer, unless a render
     * requested after one of the failed ones (renderAges[i], for textures with failed[i] set)
     * has been shown or has failed since. Callable from any thread; the check runs on the main
     * thread, where frames are shown, so a newer frame shown before it is taken into account.
     **/
    void disconnectViewerAfterFailedRender(const U64 renderAges[2], const bool failed[2]);

    /**
     * @brief Same as disconnectTexture(), under the same condition for the render of the given age.
     **/
    void disconnectTextureAfterRender(int index, bool clearRod, U64 renderAge);

    /**
     * @brief A render request that will not produce an image because it failed outside the
     * render itself (an exception, a lost UI context): like renderEndedWithoutImage(), and the
     * render also leaves the viewer's list of ongoing renders.
     **/
    void renderFailed(int textureIndex, U64 renderAge);

    /**
     * @brief A render request that ended aborted or with no image to show. It counts as shown
     * unless a newer request exists, in which case that one decides what the viewer shows.
     **/
    void renderEndedWithoutImage(int textureIndex, U64 renderAge);

    double getGain() const WARN_UNUSED_RETURN;

    /**
     * @brief The gain the display applies to texture textureIndex after the render: getGain(), or 1
     * when the Viewer Process applies to that input with Gain Order Before Process, which puts the
     * gain in its context. Main thread.
     **/
    double getDisplayGain(int textureIndex) const WARN_UNUSED_RETURN;

    /**
     * @brief The id the Viewer Process knob holds: kViewerProcessChoiceProjectDefault,
     * kViewerProcessChoiceNone or a group's full name, listed or not. MT-safe.
     **/
    std::string getViewerProcessChoice() const WARN_UNUSED_RETURN;

    /**
     * @brief Selects the entry of the Viewer Process knob whose id is choice; a group the menu does
     * not list becomes its unlisted active entry. Main thread.
     **/
    void setViewerProcessChoice(const std::string& choice);

    // Whether Enable Viewer Process is on; off, no process applies and the choice is kept. MT-safe.
    bool isViewerProcessEnabled() const WARN_UNUSED_RETURN;

    void setViewerProcessEnabled(bool enabled);

    // Whether Process Output is Display Encoded.
    bool isViewerProcessDisplayEncoded() const WARN_UNUSED_RETURN;

    ViewerProcess::GainOrderEnum getViewerProcessGainOrder() const WARN_UNUSED_RETURN;

    void setViewerProcessDisplayEncoded(bool encoded);
    void setViewerProcessGainOrder(ViewerProcess::GainOrderEnum order);

    /**
     * @brief Lists the project's Viewer Process groups in the Viewer Process menu, after Project
     * Default and None, and follows a rename or deletion of the chosen one. Main thread.
     **/
    void refreshViewerProcessChoices();

    // Follows a change of the project's Viewer Process while this viewer is on Project Default.
    void onProjectViewerProcessChanged();

    /**
     * @brief Whether the Viewer Process applies to what input textureIndex shows now: one resolves,
     * the input is an image, neither deep nor raw nor shown in 3D, and it is not the process group
     * or inside it. Main thread.
     **/
    bool isViewerProcessApplied(int textureIndex) const WARN_UNUSED_RETURN;

    /**
     * @brief The process root this viewer renders for input, the nearest non-disabled node of one of
     * its inputs, and the context it renders it under, both null when no Viewer Process applies
     * to it. Any thread.
     **/
    bool getViewerProcessRender(const EffectInstancePtr& input,
                                EffectInstancePtr* root,
                                RenderContextPtr* context) const WARN_UNUSED_RETURN;

    /**
     * @brief The warning the viewer shows while its Viewer Process choice names a group that is
     * gone or cannot be one, empty otherwise. MT-safe.
     **/
    std::string getViewerProcessWarning() const WARN_UNUSED_RETURN;

    /**
     * @brief The image of the input the Viewer Process read for the frame texture textureIndex
     * shows, which the picker and pixel info read; null when no process applies to it or the
     * frame came without one. Main thread.
     **/
    ImagePtr getPreProcessImage(int textureIndex) const WARN_UNUSED_RETURN;

    void setPreProcessImage(int textureIndex, const ImagePtr& image);

    unsigned int getMipmapLevel() const WARN_UNUSED_RETURN;

    unsigned int getMipmapLevelFromZoomFactor() const WARN_UNUSED_RETURN;

    /**
     * @brief The mipmap level a render of this viewer uses before draft mode is applied: the
     * coarser of the user proxy level and the zoom factor's level, or 0 when full-frame
     * processing is on.
     **/
    unsigned int getMipmapLevelWithoutDraft() const WARN_UNUSED_RETURN;

    /**
     * @brief The mipmap level of a zoom factor: the nearest finer one (48% renders at 50%, 51% at 100%), or with
     * nearest, the nearest power of two (33% renders at 25%). Zooms of 100% and more are level 0.
     **/
    static unsigned int mipmapLevelForZoom(double zoomFactor, bool nearest) WARN_UNUSED_RETURN;

    /**
     * @brief The level a draft update renders at under auto-proxy: at least autoProxyLevel, less one per doubling
     * of a zoom above 100%, and never finer than withoutDraft.
     **/
    static unsigned int autoProxyMipmapLevel(unsigned int withoutDraft, double zoomFactor, unsigned int autoProxyLevel) WARN_UNUSED_RETURN;

    /**
     * @brief Whether an update drafts, and at which level: auto-proxy and draft are on, the edits call for it
     * (AppInstance::draftAppliesToEdits()) and adaptive draft does not predict that the viewer's own level keeps up.
     **/
    static void resolveDraft(bool draftOn,
                             bool editsDraft,
                             bool autoProxy,
                             const AdaptiveDraft& adaptive,
                             unsigned int withoutDraft,
                             double zoomFactor,
                             unsigned int autoProxyLevel,
                             bool* draftModeEnabled,
                             unsigned int* withDraft);

    /**
     * @brief Notes how long an interactive update took for adaptive draft. Ignored while draft is off.
     **/
    void noteInteractiveRender(double ms, unsigned int renderedLevel, unsigned int fullLevel);

    // A copy of the viewer's adaptive draft state, for tests.
    AdaptiveDraft getAdaptiveDraft() const WARN_UNUSED_RETURN;

    /**
     * @brief The display settings and tiles of the last full-quality texture-cache lookup of input
     * A. False before the first one.
     **/
    bool getLastFullQualityLookup(ViewerFrameFilter* filter) const WARN_UNUSED_RETURN;

    DisplayChannelsEnum getChannels(int texIndex) const WARN_UNUSED_RETURN;

    void setFullFrameProcessingEnabled(bool fullFrame);
    bool isFullFrameProcessingEnabled() const;


    virtual bool supportsMultipleClipPARs() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    bool isLatestRender(int textureIndex, U64 renderAge) const;

    /**
     * @brief True while the image shown is older than the newest render requested on either input.
     * A render that failed counts as shown, so a failure with nothing newer queued is not stale.
     **/
    bool isStale() const;

    void setDisplayChannels(DisplayChannelsEnum channels, bool bothInputs);

    void setActiveLayer(const ImageLayerDesc& layer, bool doRender);

    ImageLayerDesc getActiveLayer() const;

    void setAlphaChannel(const ImageLayerDesc& layer, const std::string& channelName, bool doRender);

    /**
     * @brief Returns the current view, MT-safe
     **/
    ViewIdx getViewerCurrentView() const;

    void onGainChanged(double exp);

    void onGammaChanged(double value);

    double getGamma() const WARN_UNUSED_RETURN;

    /**
     * @brief Sets the display, view and look the 8-bit texture path renders through. An empty
     * display or view uses the project's defaults; an empty look applies no look override.
     **/
    void setDisplayTransform(const std::string& display, const std::string& view, const std::string& look);

    /**
     * @brief The display, view and look the viewer renders with. An empty display or view, or a
     * name the project's config lacks, falls back to the project's defaults, then to the config's,
     * then to its first entry; a look the config lacks renders as none. The knobs keep the names
     * they hold. MT-safe.
     **/
    void getResolvedDisplayTransform(std::string* display, std::string* view, std::string* look) const;

    /**
     * @brief Lists the project config's displays, the chosen display's views and the config's
     * looks in the display, view and look menus, after Project default or None. Main thread.
     **/
    void refreshDisplayTransformChoices();

    /**
     * @brief Follows a change of the project's viewer display or view: refreshes the menus and
     * redraws, or renders the current frame when the display transform is baked into its texture.
     **/
    void onProjectDisplayTransformChanged();

    /**
     * @brief The display, view and look the knobs hold, empty for Project default or None. A name
     * the project's config lacks is returned as it is.
     **/
    void getDisplayTransform(std::string* display, std::string* view, std::string* look) const;

    /**
     * @brief Selects the entry of a display, view or look knob whose ID or label is \p name, the
     * first entry when \p name is empty. A name the menu lacks becomes the knob's unlisted active
     * entry, as a project load keeps it.
     **/
    static void selectDisplayTransformEntry(const KnobChoicePtr& knob, const std::string& name);

    // The geometry marker settings of every category, as the marker knobs hold them.
    ViewerMarkerOptions getMarkerOptions() const;

    // Sets the marker knobs that differ from @p options.
    void setMarkerOptions(const ViewerMarkerOptions& options);

    // The category the display bar and its options popup edit.
    ViewerMarkerCategoryEnum getMarkerCategory() const;

    // The visualisers the viewer's `visualisers` knob holds, in order.
    std::vector<GeoVisualiser> getVisualisers() const;

    // Whether the viewer draws its visualisers.
    bool getShowVisualisers() const;

    // The first active Colour visualiser, the only one that paints surfaces.
    std::optional<GeoVisualiser> surfaceColourVisualiser() const;

    /**
     * @brief The processor for getResolvedDisplayTransform(), from the project's working space.
     * Null when the config cannot build it. MT-safe.
     **/
    ProjectColorManagement::DisplayProcessorPtr getResolvedDisplayProcessor() const;

    /**
     * @brief The processor the viewer draws texture textureIndex with: getResolvedDisplayProcessor(),
     * or one that changes nothing while a Viewer Process with Process Output Display Encoded
     * applies to that input.
     **/
    ProjectColorManagement::DisplayProcessorPtr getDisplayProcessor(int textureIndex) const;

    virtual void onInputChanged(int inputNb) OVERRIDE FINAL;

    /**
     * @brief The inputs shown on A and B, -1 for none. A side showing a catalogue snapshot reports
     * snapshotInputIndex() of itself instead, and one whose snapshot cannot be read reports -1.
     **/
    void getActiveInputs(int & a, int &b) const;

    // Below -1, so that getInput() of it is null and it never names an input.
    static int snapshotInputIndex(int side)
    {
        return -2 - side;
    }

    /**
     * @brief The node an index of getActiveInputs() shows: the input, or the hidden reader of a
     * side's snapshot. MT-safe.
     **/
    NodePtr getActiveInputNode(int index) const;
    EffectInstancePtr getActiveInputEffect(int index) const;

    /**
     * @brief The catalogue snapshot id side 0 (A) or 1 (B) shows, empty for none.
     **/
    std::string getSideSnapshot(int side) const;

    /**
     * @brief Shows the catalogue snapshot on side 0 (A) or 1 (B) instead of its input, through the
     * side's snapshot parameter; empty shows the input again. Main thread only.
     **/
    void setSideSnapshot(int side, const std::string& entryId);

    virtual int getLockableInputCount() const OVERRIDE FINAL;

    virtual std::string getLockedInput(int inputNb) const OVERRIDE FINAL;

    /**
     * @brief The display name of the live-session user this viewer belongs to, empty for nobody.
     **/
    std::string getOwner() const;

    virtual void setLockedInput(int inputNb, const std::string& nodeName) OVERRIDE FINAL;

    virtual void refreshLockDecoration() OVERRIDE FINAL;

    virtual bool getColourToSave(bool* hasColour, double* rgb) const OVERRIDE FINAL;

    /**
     * @brief The node whose image the 3D view shows behind the scene while it looks through a
     * camera: the override's source while one is set, else, with Plate Enabled on, the node
     * connected to the Plate Input. Null when there is none. Main thread only.
     **/
    NodePtr getPlateSourceNode() const WARN_UNUSED_RETURN;

    double getPlateOpacity() const WARN_UNUSED_RETURN;

    /**
     * @brief Shows source as the plate in place of the Plate Input, whatever Plate Enabled says,
     * for owner, a node whose interact needs it while its settings panel is open. Both are held
     * weakly: the override goes once either is deleted or owner's panel closes. A later call
     * replaces it. Main thread only.
     **/
    void setPlateSourceOverride(const NodePtr& owner,
                                const NodePtr& source);

    // Ends owner's override; a null owner ends any. Main thread only.
    void clearPlateSourceOverride(const NodePtr& owner = NodePtr());

    // The node whose override is in force, null when none is. Main thread only.
    NodePtr getPlateOverrideOwner() const WARN_UNUSED_RETURN;

    /**
     * @brief The slot itself: every input of the image Viewer is shown.
     **/
    virtual int revealLockableInput(int slot) OVERRIDE FINAL;

    /**
     * @brief The data kind the A input delivers, as the graph resolves it, which decides whether
     * the viewer shows a 2D image or a scene. eDataKindImage when A has nothing connected, and
     * eDataKindPolymorphic when the input is ambiguous. MT-safe.
     **/
    DataKindEnum getActiveInputDataKind() const WARN_UNUSED_RETURN;

    /**
     * @brief The data kind the input of the given texture (0 = A, 1 = B) delivers, with the same
     * conventions as getActiveInputDataKind().
     **/
    DataKindEnum getInputDataKindForTexture(int textureIndex) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether wipe/compare is unavailable because of what A and B show: true as soon as A is
     * shown in the 3D view or B is a scene, since only A is shown then, in the 3D view.
     **/
    bool isWipeDisabledByDataKind() const WARN_UNUSED_RETURN;

    /**
     * @brief What the viewer shows of input A at the current frame: Scene for a scene or geometry
     * kind, ImageScene for an image node with a scene display source while View 3D is on, Image
     * otherwise. MT-safe.
     **/
    ActiveDisplayEnum getActiveInputDisplay() const WARN_UNUSED_RETURN;

    /**
     * @brief Whether View 3D decides what is shown: input A is an image node with a scene display
     * source. False for a scene or geometry kind, which is always shown in 3D. MT-safe.
     **/
    bool canSwitchTo3D() const WARN_UNUSED_RETURN;

    /**
     * @brief Whether input A is shown as its display source's scene at the current frame, as
     * getActiveInputDisplay() returns ImageScene. *sceneNode gets the node feeding that source's
     * scene input in the current graph, null when the input is unconnected. MT-safe.
     **/
    bool getActiveDisplaySceneNode(NodePtr* sceneNode) const;

    /**
     * @brief Requests the node, a texture paint node binding a primitive group, whose binding the
     * 3D view shows on geometry input A shows when that geometry feeds the node's geometry input,
     * as getSceneDisplaySource() declares it. Held weakly. Null clears it. Main thread only.
     *
     * The request applies only while input A is geometry that feeds the node; only then is the
     * node's hash part of this viewer's and are its edits re-rendering this viewer. Re-evaluated
     * here and whenever refreshActiveInputDataKind() runs.
     **/
    void setGeometryPaintPreview(const NodePtr& node);
    // The requested preview, applying or not. MT-safe.
    NodePtr getGeometryPaintPreview() const WARN_UNUSED_RETURN;
    // The requested preview while it applies, null otherwise. MT-safe.
    NodePtr getAppliedGeometryPaintPreview() const WARN_UNUSED_RETURN;

    /**
     * @brief The node a Viewer input fed by node shows through a hidden ShaderView in its place:
     * node, or what it passes on through Dots, when it is a node of a Cycles, MoonRay, MaterialX or
     * USD Preview builder's graph; null for any other node, a kernel graph's included. Any thread.
     **/
    static NodePtr getViewedShaderNode(const NodePtr& node) WARN_UNUSED_RETURN;

    /**
     * @brief The hidden ShaderView rendered in place of input inputNb while that input still feeds
     * the node it views; null otherwise. MT-safe.
     **/
    EffectInstancePtr getShaderViewOfInput(int inputNb) const WARN_UNUSED_RETURN;

    // The hidden ShaderView node of input inputNb, null when it has none. MT-safe.
    NodePtr getShaderViewNode(int inputNb) const WARN_UNUSED_RETURN;

    // What input A shows through its hidden ShaderView, for the controls that apply to it.
    struct ShaderViewInfo {
        // Input A is a shader node, shown through a hidden ShaderView.
        bool shown = false;
        // The viewed output is drawn through MaterialX, so Renderer applies to it.
        bool materialX = false;
        // The viewed output is a BSDF or surface, drawn under the lights.
        bool lit = false;
        // Shape is the Tile, the one shape UDIM All lays out.
        bool tile = true;
    };

    // Main thread.
    ShaderViewInfo getActiveShaderViewInfo() const WARN_UNUSED_RETURN;

    // The Resolution menu's entries, in pixels, in menu order.
    static const std::vector<int>& getShaderViewResolutions() WARN_UNUSED_RETURN;

    /**
     * @brief Whether the last scene evaluated for the given texture's input came from an image
     * node's display source. *cameraPath gets the camera that node renders through, empty for
     * none, and *sourceNode the node. Any pointer may be null. MT-safe.
     **/
    bool getLastEvaluatedSceneDisplay(int textureIndex,
                                      std::string* cameraPath,
                                      NodePtr* sourceNode) const;

    /**
     * @brief What the 3D view's HUD says about the scene last shown on the given texture's input:
     * why a display source's output is not bound, or what its binding leaves untextured. Empty
     * otherwise. MT-safe.
     **/
    std::vector<std::string> getLastEvaluatedSceneMessages(int textureIndex) const WARN_UNUSED_RETURN;

    /**
     * @brief What the last evaluation of a scene on the given texture's input produced. Returns
     * false when that input is not a scene or has not been evaluated yet, or when the evaluation
     * failed, in which case *error carries the message. *loadSet and *reach get the load set it
     * was evaluated with and the reach of the patterns it matched. Any pointer may be null.
     * MT-safe.
     **/
    bool getLastEvaluatedScene(int textureIndex,
                               ScenePayload* scene,
                               std::string* error,
                               SceneLoadSetPtr* loadSet = nullptr,
                               SceneLoadReachPtr* reach = nullptr) const;

    /**
     * @brief The payloads the viewer's scene evaluations include, which follow what its 3D view's
     * stage loads: pattern nodes match only those. None until set. A change queues the knob
     * menus filled from the scene to follow it (SceneMenuRefresh::followLoadChanges()). MT-safe.
     **/
    void setSceneLoadSet(const SceneLoadSetPtr& loadSet);

    SceneLoadSetPtr getSceneLoadSet() const WARN_UNUSED_RETURN;

    /**
     * @brief Who the viewer's scene evaluations are for: its id, which keeps the nodes' memoized
     * layers and matches for it apart from other evaluators', and its current load set. Without
     * a reach. MT-safe.
     **/
    SceneEvaluationContext getSceneEvaluationContext() const WARN_UNUSED_RETURN;

    /**
     * @brief Evaluates the scene the 3D view shows for the A input, the input itself or the scene
     * input of its display source, as the viewer would with loadSet in its place, for
     * what a load about to be committed shows, at the current frame. getLastEvaluatedScene() is
     * left as it is. *reach, when given, is set to the reach of the patterns the evaluation
     * matched. Returns false when that input is not a scene or its evaluation fails, with *error
     * set for a failure. For a thread other than the main one. MT-safe.
     **/
    bool evaluateSceneForLoadSet(const SceneLoadSetPtr& loadSet,
                                 ScenePayload* scene,
                                 SceneLoadReachPtr* reach,
                                 std::string* error);

    /**
     * @brief Shows in the 3D view the geometry the given texture's input evaluated at @p frame, as
     * evaluated. Playback evaluates frames ahead of the timeline, so each waits until the timeline
     * reaches it. True when the geometry shown changed; false when the input is not geometry or
     * nothing was evaluated at @p frame since it was last shown. MT-safe.
     **/
    bool showGeometryFrame(int textureIndex, int frame);

    /**
     * @brief The geometry the viewer's copy for the given texture's input is served from, so element
     * numbers match what the 3D view picks, in *frame the frame the 3D view last read it at, and in
     * *sourceNode and *sourceHash the node it was evaluated from and that node's hash before the
     * evaluation. False when that input shows no geometry or the 3D view has not read any yet. Any
     * pointer may be null. MT-safe.
     **/
    bool getShownGeometry(int textureIndex,
                          GeoDetailConstPtr* detail,
                          int* frame,
                          NodePtr* sourceNode = nullptr,
                          U64* sourceHash = nullptr) const;

    /**
     * @brief Every node upstream of the A and B inputs that has a persistent message, nearest
     * first (see Node::getNodesWithPersistentMessageUpstream()).
     **/
    void getUpstreamNodesWithPersistentMessage(NodesList* nodes) const;

    void setInputA(int inputNb);

    void setInputB(int inputNb);

    int getLastRenderedTime() const;

    virtual double getCurrentTime() const OVERRIDE WARN_UNUSED_RETURN;
    virtual ViewIdx getCurrentView() const OVERRIDE WARN_UNUSED_RETURN;
    TimeLinePtr getTimeline() const;

    void getTimelineBounds(int* first, int* last) const;

    virtual void onCurrentFrameMetadataChanged(const NodeMetadata& metadata) OVERRIDE FINAL;
    virtual void onChannelsSelectorRefreshed() OVERRIDE FINAL;

    bool isViewerUIVisible() const;

    void callRedrawOnMainThread() { Q_EMIT s_callRedrawOnMainThread(); }

    struct ViewerInstancePrivate;

    void markAllOnGoingRendersAsAborted(bool keepOldestRender);

    /**
     * @brief Used to re-render only selected portions of the texture.
     * This requires that the renderviewer_internal() function gets called on a single thread
     * because the texture will get resized (i.e copied and swapped) to fit new RoIs.
     * After this call, the function isDoingPartialUpdates() will return true until
     * clearPartialUpdateParams() gets called.
     **/
    void setPartialUpdateParams(const std::list<RectD>& rois, bool recenterViewer);
    void clearPartialUpdateParams();

    void setDoingPartialUpdates(bool doing);
    bool isDoingPartialUpdates() const;

    virtual void reportStats(int time, ViewIdx view, double wallTime, const RenderStatsMap& stats, const RenderStatsPtr& renderStats) OVERRIDE FINAL;

    void setViewerPaused(bool paused, bool allInputs);

    bool isViewerPaused(int texIndex) const;

    /**
     * @brief How many renders knob edits have asked for since the viewer was created, whether or
     * not a viewer UI was there to run them. Lets a test tell processing knobs, which re-render,
     * from display state that only redraws or is only stored. Main thread only.
     **/
    unsigned int getKnobRenderRequestCount() const WARN_UNUSED_RETURN;

    /**
     * @brief Knob edits made between these ask for one render at the outermost endKnobEdits()
     * instead of one per changed knob or dimension. Main thread only.
     **/
    void beginKnobEdits();
    void endKnobEdits();

public Q_SLOTS:


    void onMipmapLevelChanged(unsigned int level);


    /**
     * @brief Redraws the OpenGL viewer. Can only be called on the main-thread.
     **/
    void redrawViewer();

    void redrawViewerNow();


    void executeDisconnectTextureRequestOnMainThread(int index, bool clearRoD);

    /**
     * @brief Re-reads the active input's data kind, whether it is connected, whether wipe is
     * disabled, what is shown of it and whether View 3D applies to it, and emits activeInputDataKindChanged() when any of them changed. Callable from any thread; the work runs
     * on the main thread.
     **/
    void refreshActiveInputDataKind();

private Q_SLOTS:

    // Keeps the aInput/bInput knobs equal to the inspector's active inputs, which input
    // connections also move.
    void onInspectorActiveInputsChanged();

    // Applies the saved aInput/bInput knobs to the inspector once a load has restored every input.
    void onProjectLoaded();

    // Re-applies the requested geometry paint preview once the node's inputs changed, rendering
    // when whether it applies changed.
    void onGeometryPaintPreviewInputsChanged();

    // Emits shaderViewInfoChanged() when getActiveShaderViewInfo() reads differently than last told.
    void notifyShaderViewInfo();

Q_SIGNALS:

    void renderStatsAvailable(int time, ViewIdx view, double wallTime, const RenderStatsMap& stats);

    void s_callRedrawOnMainThread();

    void viewerDisconnected();

    void clipPreferencesChanged();

    void availableComponentsChanged();

    void disconnectTextureRequest(int index,bool clearRoD);

    // Emitted queued, so it is safe for it to originate on a render thread. The argument is
    // the state the viewer entered.
    void staleChanged(bool stale);

    // Emitted queued: a newer image went to the display while newer requests keep it stale.
    void staleProgressed();

    void viewerRenderingStarted();
    void viewerRenderingEnded();

    // Emitted on the main thread when getActiveInputDataKind(), whether input A is connected,
    // isWipeDisabledByDataKind(), getActiveInputDisplay() or canSwitchTo3D() now reads differently.
    void activeInputDataKindChanged();

    // Emitted on the main thread when getActiveShaderViewInfo() may read differently.
    void shaderViewInfoChanged();

    // A scene was evaluated for the input of textureIndex; getLastEvaluatedScene() has the
    // result. Emitted from the render thread.
    void sceneEvaluated(int textureIndex);

    /**
     * @brief Emitted on the main thread when the plate's source changed, Plate Enabled or Plate
     * Input among others, or a render of the current frame was asked for, as an edit upstream of
     * any input asks: the source's image may then be another. Emitted in bursts while a knob is
     * dragged.
     **/
    void plateChanged();

    // Emitted on the main thread when what the Viewer Process knobs resolve to may have changed:
    // the menu, the chosen group, or whether it is missing.
    void viewerProcessChanged();

    // Emitted on the main thread when Plate Opacity changed, which needs no new image.
    void plateOpacityChanged();

    // Emitted on the main thread when a plate source override started or ended.
    void plateOverrideChanged();

    // getGpuPlacementSnapshot() changed. Emitted from the thread that published it, a render thread or the viewer's
    // planner, and not during playback.
    void gpuPlacementSnapshotChanged();

private:
    bool isGpuPlacementFrozen() const;
    bool isGpuPlacementDryRunHeld() const;
    void runGpuPlacementDryRun(const AbortableRenderInfoPtr& abortInfo);

    struct GpuPlacementUiState;

    // What a dry run reads of the UI context, false once it is gone.
    bool readGpuPlacementUiState(GpuPlacementUiState* state) const;
    bool getGpuPlacementRoI(int textureIndex,
                            const RectD& rod,
                            double par,
                            unsigned int mipmapLevel,
                            bool exact,
                            RectI* roi) const;
    void planGpuPlacementOfInput(int textureIndex,
                                 SequenceTime time,
                                 const GpuPlacementUiState& ui,
                                 const AbortableRenderInfoPtr& abortInfo,
                                 GpuPlacementSnapshotBuilder* builder);
    void computeMipmapLevels(double zoomFactor, ViewerArgs* outArgs) const;
    void computeMipmapLevels(double zoomFactor, bool draftOn, ViewerArgs* outArgs) const;

    /*******************************************
     ******OVERRIDDEN FROM EFFECT INSTANCE******
     *******************************************/

    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE FINAL;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual bool isOutput() const OVERRIDE FINAL
    {
        return true;
    }

    virtual int getNInputs() const OVERRIDE FINAL;
    virtual bool isInputOptional(int /*n*/) const OVERRIDE FINAL;
    virtual int getMajorVersion() const OVERRIDE FINAL
    {
        return 1;
    }

    virtual int getMinorVersion() const OVERRIDE FINAL
    {
        return 0;
    }

    virtual std::string getPluginID() const OVERRIDE FINAL
    {
        return PLUGINID_NATRON_VIEWER;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL
    {
        return "Viewer";
    }

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;
    virtual std::string getPluginDescription() const OVERRIDE FINAL
    {
        return "The Viewer node can display the output of a node graph.";
    }

    virtual void getFrameRange(double *first, double *last) OVERRIDE FINAL;
    virtual std::string getInputLabel(int inputNb) const OVERRIDE FINAL
    {
        return QString::number(inputNb + 1).toStdString();
    }

    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL
    {
        return eRenderSafetyFullySafe;
    }

    virtual void addAcceptedComponents(int inputNb, std::list<ImageLayerDesc>* comps) OVERRIDE FINAL;
    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL;

    // The Viewer is the one place a deep, raw, scene, geometry or network edge may land on an image
    // input: it flattens deep, shows raw values as they are (RawDisplay), shows a scene or geometry
    // in its 3D view, and a shader node through a hidden ShaderView (getViewedShaderNode() says
    // which network nodes connect).
    // Listing the kinds rather than declaring eDataKindPolymorphic keeps a kind the Viewer cannot
    // show (a future one) an error instead of a silent connection.
    virtual bool inputAcceptsDataKindViaAdapter(int /*inputNb*/,
                                                DataKindEnum kind) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return (kind == eDataKindDeep) || (kind == eDataKindRaw) || (kind == eDataKindScene) || (kind == eDataKindGeometry) || (kind == eDataKindNetwork);
    }
    /*******************************************/

    ViewerRenderRetCode evaluateSceneInput(ViewerArgs& inArgs) WARN_UNUSED_RETURN;

    // What input A can show at time, whatever View 3D says, and for ImageScene the node declaring
    // the source and its declaration. Only the declaration's input is checked, never evaluated.
    ActiveDisplayEnum resolveActiveInputDisplay(double time,
                                                ViewIdx view,
                                                EffectInstancePtr* sourceEffect,
                                                SceneDisplaySource* source) const WARN_UNUSED_RETURN;

    // Completes the scene a display source's input evaluated for the 3D view: gives the camera the
    // source renders through, as found on the scene with context's load set, unless cameraPath is
    // null, and when the source binds its output, puts the binding layer of
    // textureIndex on *scene and gives what the HUD says about it in *messages. Both evaluation
    // paths finish their display source scene here. False when aborted returned true, leaving
    // *scene as it was.
    bool completeDisplaySourceScene(const EffectInstancePtr& sourceEffect,
                                    int textureIndex,
                                    double time,
                                    ViewIdx view,
                                    const SceneEvaluationContext& context,
                                    const std::function<bool()>& aborted,
                                    ScenePayload* scene,
                                    std::string* cameraPath,
                                    std::vector<std::string>* messages,
                                    const GeoDetailConstPtr& geometryDetail = GeoDetailConstPtr()) const;

    // Serves the geometry input A shows into the viewer's geometry layer, then puts the binding
    // of the display source or geometry paint preview on *scene, with what the HUD says about it in
    // *messages.
    bool evaluateGeometryInput(ViewerArgs& inArgs,
                               const SceneEvaluationContext& context,
                               ScenePayload* scene,
                               std::string* error,
                               bool* aborted,
                               std::unique_lock<std::mutex>& publish,
                               bool* superseded,
                               std::string* cameraPath,
                               std::vector<std::string>* messages);

    // preview's effect when its geometry input is viewed, or is upstream of viewed; null
    // otherwise. Never evaluates.
    static EffectInstancePtr findGeometryPreviewFor(const NodePtr& preview,
                                                    const EffectInstancePtr& viewed,
                                                    double time,
                                                    ViewIdx view) WARN_UNUSED_RETURN;

    // Applies the requested geometry paint preview, or stops applying it, as input A now warrants.
    void refreshGeometryPaintPreview();

    /**
     * @brief Gives each input fed by a shader node getViewedShaderNode() names a hidden ShaderView
     * of it, made on the first such input, pointed at a new node when the input changes and
     * destroyed when the input stops being one. Main thread.
     **/
    void refreshShaderViews();
    // Destroys every hidden ShaderView. Main thread.
    void releaseShaderViews();
    // Appends every hidden ShaderView node, in input order. MT-safe.
    void appendShaderViews(std::vector<NodePtr>* views) const;
    // Copies the viewer's shader view knobs into view's own. Main thread.
    void applyShaderViewSettings(const NodePtr& view);

    bool claimScenePublish(const ViewerArgs& inArgs,
                           std::unique_lock<std::mutex>& publish);

    ViewerRenderRetCode prepareViewerRender(ViewIdx view,
                                            bool singleThreaded,
                                            bool isSequentialRender,
                                            U64 viewerHash,
                                            const NodePtr& rotoPaintNode,
                                            bool useTLS,
                                            const ViewerCurrentFrameRequestSchedulerStartArgsPtr& request,
                                            const RenderStatsPtr& stats,
                                            GpuPlacementSnapshotBuilder* placementBuilder,
                                            ViewerArgs& inArgs,
                                            PendingViewerRender* pending) WARN_UNUSED_RETURN;

    ViewerRenderRetCode completeViewerRender(PendingViewerRender& pending) WARN_UNUSED_RETURN;

    void finishPlaybackInput(PlaybackFrame& frame, int i);

    ViewerRenderRetCode renderViewer_internal(ViewIdx view,
                                              bool singleThreaded,
                                              bool isSequentialRender,
                                              U64 viewerHash,
                                              bool canAbort,
                                              const NodePtr& rotoPaintNode,
                                              bool useTLS,
                                              const ViewerCurrentFrameRequestSchedulerStartArgsPtr& request,
                                              const RenderStatsPtr& stats,
                                              GpuPlacementSnapshotBuilder* placementBuilder,
                                              ViewerArgs& inArgs) WARN_UNUSED_RETURN;

    virtual void getRegionsOfInterest(double time,
                                     const RenderScale & scale,
                                     const RectD & outputRoD,   //!< the RoD of the effect, in canonical coordinates
                                     const RectD & renderWindow,   //!< the region to be rendered in the output image, in Canonical Coordinates
                                     ViewIdx view,
                                     RoIMap* ret) OVERRIDE FINAL;


    virtual RenderEngine* createRenderEngine() OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    // A new Viewer, not one loaded or pasted, starts from the Preferences' polygon budget.
    virtual void onEffectCreated(bool mayCreateFileDialog, const CreateNodeArgs& args) OVERRIDE FINAL;

    // Re-resolves the layer and alpha knobs against what the A input carries; a value that
    // resolves to nothing keeps the previous description. Returns whether a description changed.
    bool refreshResolvedLayers();

    void requestRenderFromKnob();
    void redrawOrRenderForColorChange();
    // Gives RoI knobs never set the centre half of the project format.
    void fillUnsetUserRoI();
    // Makes inputNb the inspector's active input on side 0 (A) or 1 (B), without touching the knob.
    void applyActiveInput(int side, int inputNb);
    // Points the side at the reader of the snapshot its knob names, without touching the knob.
    // Returns whether what the side shows changed.
    bool applySideSnapshot(int side);
    void refreshSideSnapshots();
    // The snapshot is gone: the side shows nothing.
    void clearRemovedSnapshot(const QString& entryId);

private:

    std::unique_ptr<ViewerInstancePrivate> _imp;
    mutable std::mutex _snapshotMutex;
    // Set when the side's knob names a snapshot; the reader is null when it cannot be read.
    bool _showsSnapshot[2] = { false, false };
    NodeWPtr _snapshotReaders[2];
    bool _watchingCatalogue = false;
    mutable std::mutex _rawDisplayLabelMutex;
    std::string _rawDisplayLabel[2];
    mutable std::mutex _sceneViewMutex;
    std::unique_ptr<Serialization::SceneViewSerialization> _loadedSceneView;
    SceneViewSaver _sceneViewSaver;
    // Null for the defaults.
    std::unique_ptr<Serialization::ViewerBarsSerialization> _viewerBars;
    struct ShaderViews;
    std::unique_ptr<ShaderViews> _shaderViews;
};

enum ViewerDisplayOutputEnum {
    eViewerDisplayOutputExact,
    eViewerDisplayOutputEightBit
};

/**
 * @brief Transforms one RGBA F32 scanline of \p width pixels in place: rgb * gain + offset in the
 * working space, then the processor (look + display/view), then gamma (a threshold at 1 when
 * gamma <= 0). Alpha is untouched.
 * With eViewerDisplayOutputEightBit and gamma 1, the processor may be approximated within a code
 * value of the 8-bit result (DisplayProcessor::applyForEightBitOutput).
 **/
void applyViewerDisplayTransform(const ProjectColorManagement::DisplayProcessor& processor,
                                 float* rgba,
                                 int width,
                                 double gain,
                                 double offset,
                                 double gamma,
                                 ViewerDisplayOutputEnum output = eViewerDisplayOutputExact);

/**
 * @brief The CPU viewer process of the texture rectangle \p rect of \p input, written to \p output
 * packed from its row rect.y1: one ARGB U32 per pixel when \p depth is not float, else four floats.
 * The matte overlay is drawn when \p matte is set and \p alphaChannelIndex >= 0. The pixels of
 * \p input must cover \p rect, unless the bottom-left corner of \p rect is outside them, which makes
 * the whole rect read as no pixel at all.
 **/
void viewerProcessRectOnCpu(const ImageConstPtr& input,
                            const ImageConstPtr& matte,
                            DisplayChannelsEnum channels,
                            ImageBitDepthEnum depth,
                            double gain,
                            double gamma,
                            double offset,
                            const ProjectColorManagement::DisplayProcessorPtr& displayProcessor,
                            int alphaChannelIndex,
                            const RectI& rect,
                            void* output);

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_VIEWERNODE_H
