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

#ifndef Engine_Nodes_Scene_TexturePaintBase_h
#define Engine_Nodes_Scene_TexturePaintBase_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PaintThrough.h"
#include "Engine/RectI.h"

// Free of USD: NativeRegistryAll.inc includes every node header, and so this one, into translation
// units that keep Py_LIMITED_API, which USD's headers cannot be compiled under.

#define kTexturePaintParamTileResolution "tileResolution"
#define kTexturePaintParamBufferResolution "bufferResolution"
#define kTexturePaintParamTextureMode "textureMode"
#define kTexturePaintParamFootprint "footprint"
#define kTexturePaintParamPaintModel "paintModel"
#define kTexturePaintParamBakeOutputPath "bakeOutputPath"
#define kTexturePaintParamBakeOutput "bakeOutput"
#define kTexturePaintParamBakedOutput "bakedOutput"
#define kTexturePaintParamBakeGeneration "bakeGeneration"
#define kTexturePaintParamPaintIdle "paintIdle"
#define kTexturePaintParamPaintSynced "paintSynced"
#define kTexturePaintParamPaintPrepared "paintPrepared"
#define kTexturePaintParamOutputTile "outputTile"
#define kTexturePaintParamOutputMode "outputMode"

/**
 * The output metadata names the material input each plane of the texture set feeds, under this
 * prefix followed by the plane: <prefix>rgba is "diffuseColor", and the plane of any other paint
 * layer, such as <prefix>specular, holds that layer's name.
 **/
#define kTexturePaintMetadataPurposePrefix "natron/usdTexturePaint/purpose/"
#define kTexturePaintPurposeDiffuseColor "diffuseColor"

// The knobs every session layer carries (RotoLayer::getHostKnobs()).
#define kTexturePaintSessionParamCameraToWorld "cameraToWorld"
#define kTexturePaintSessionParamViewHeight "viewHeight"
#define kTexturePaintSessionParamAspect "aspect"
#define kTexturePaintSessionParamOrthographic "orthographic"
#define kTexturePaintSessionParamNearClip "nearClip"
#define kTexturePaintSessionParamFarClip "farClip"
#define kTexturePaintSessionParamFrozen "frozen"
#define kTexturePaintSessionParamFootprint "footprint"
#define kTexturePaintSessionParamPaintModel "paintModel"

NATRON_NAMESPACE_ENTER

namespace USDTexturePaintCache {
class TileDirectoryClaim;
}

class USDTexturePaintBaker;
struct USDTexturePaintFileStep;
class USDTexturePaintInteract;
struct USDTexturePaintDirect;
struct TexturePaintPenUpSyncs;
struct TexturePaintDirectStrokeCounts;
struct TexturePaintPrepare;
struct TexturePaintPrepareRequest;
class PaintMeshSource;
class TexelPages;

namespace SceneRaster {
struct ExplicitCamera;
}

namespace TexelSplat {
struct Stroke;
}

/**
 * @brief What every texture paint node shares: painting on meshes through the Viewer's 3D view,
 * into one UDIM texture set the meshes share. The node hosts a paint RotoContext: its strokes are
 * RotoPaint's, stored in normalized view coordinates. A session, the strokes painted through one
 * view camera, is a layer under the base layer carrying that camera and whether the session is
 * frozen (baked into the Bake Output files) as layer knobs, saved with the project.
 *
 * The output is the UDIM tile Output Tile names, at Tile Resolution: the colour plane, and the
 * Layer knob's plane when it is another one and a session has strokes. Tiles are baked from the
 * sessions on first use and cached on disk (USDTexturePaintCache), keyed by a hash of the strokes,
 * the sessions and their cameras, the meshes' input, the knobs that shape the texture and the base
 * files the sessions are painted over (getViewBasePath()).
 *
 * Bake Output writes the output, every plane of every tile the meshes cover, to the Bake Output
 * files and freezes the sessions with strokes: from then on the tiles start from those files and
 * only the sessions not frozen are laid over them, so a frozen session is never rendered or
 * projected again. The strokes stay the truth: undoing the bake unfreezes its sessions, puts back
 * the output files it overwrote, and the tiles are rebuilt from the strokes.
 *
 * Output Mode Paint Only lays the strokes over transparent black instead of the base: the session
 * views render transparent black, so the output's alpha is the strokes' coverage and its colour is
 * premultiplied by it. Bake Output in Paint Only writes that paint-only set beside the Bake Output
 * files (paintOnlyPattern()), which the tiles then start from, and the Bake Output files
 * themselves as the paint-only set laid over the base. The mode is locked while a Bake Output is
 * in effect, since the frozen sessions are only in the files of the mode they were baked in.
 *
 * A derived node names the meshes and the base: it creates the knobs that pick them, opens its
 * input and matches the meshes in it, and gives the base files.
 **/
class TexturePaintBase
    : public NativeEffectBase {
public:
    enum TextureModeEnum {
        eTextureModeStatic = 0,
        eTextureModeAnimated
    };

    enum OutputModeEnum {
        eOutputModeOverBase = 0,
        eOutputModePaintOnly
    };

    // Where a dab painted straight into the texels lands: within its radius of the surface point under
    // its centre, or on what the screen disc covers.
    enum FootprintEnum {
        eFootprintSurface = 0,
        eFootprintView
    };

    // Whether a session's strokes land in a paint buffer projected onto the meshes, or straight into
    // the texels of the meshes under them.
    enum PaintModelEnum {
        ePaintModelBuffer = 0,
        ePaintModelDirect
    };

    // The most paint-through inputs a node has, which sizes their knobs.
    static constexpr int kMaxPaintThroughInputs = 9;

    explicit TexturePaintBase(NodePtr node);

    virtual ~TexturePaintBase();

    // The paint-through inputs, as numbers of getInput(): the first and how many, at most kMaxPaintThroughInputs.
    virtual std::pair<int, int> paintThroughInputs() const WARN_UNUSED_RETURN = 0;

    // The input whose scene holds the meshes paint lands on.
    virtual int meshInput() const WARN_UNUSED_RETURN = 0;

    // The plugins of the internal views that render a session's base, and a paint-through input through it.
    virtual std::string sessionViewPluginId() const WARN_UNUSED_RETURN = 0;
    virtual std::string throughViewPluginId() const WARN_UNUSED_RETURN = 0;

    virtual CurveContextKindEnum getCurveContextKind() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return eCurveContextKindPaint;
    }

    // The internal paint nodes take their mask from the strokes, not from a render of this node.
    virtual bool isRotoPaintNode() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual LayerKnobSpec getLayerKnobSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return LayerKnobSpec(LayerKnobSpec::eKindLayerSelect, LayerKnobSpec::eRoleTarget, true);
    }

    // The scene input is not an image the strokes could merge over: each session's own view is.
    virtual NodePtr getPaintTreeSource() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return NodePtr();
    }

    virtual NodePtr getPaintTreeSourceFor(const RotoDrawableItem& item) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual NodePtr getPaintTreeRevealSource(const RotoDrawableItem& item, int sourceEntry) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool isPaintTreeRoot(const RotoLayer& layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onCurveLayerCreated(const RotoLayerPtr& layer) OVERRIDE FINAL;

    /**
     * @brief Freezes the node as a pen stroke does before an undo step changes the strokes of a
     * Direct session, so that the paint that follows is written into the live textures and they
     * keep their address.
     **/
    virtual void onCurveItemsAboutToChange(const std::list<RotoItemPtr>& items) OVERRIDE FINAL;

    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;

    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;

    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;

    /**
     * @brief Cancels the bake in progress and drops the queued ones, as the node is deleted or the
     * project closes. Never waits, blocking or not: the running bake stops at its next poll.
     **/
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE;

    virtual void refreshExtraStateAfterTimeChanged(bool isPlayback, double time) OVERRIDE FINAL;

    /**
     * @brief The paint toolbar and brush settings this node shares with RotoPaint, and the
     * stroke builder that paints with them into a session's layer.
     **/
    RotoPaintInteractPtr getPaintInteract() const;

    // What paints this node from a 3D view, created on first use. Main thread.
    USDTexturePaintInteract* getViewInteract();

    /**
     * @brief Records the session the view paints into, null once it is closed. A Buffer one is
     * drawn by the view's overlay while it is open, so the tiles leave it out until it closes and
     * its bake composes it. Main thread.
     **/
    void setOpenSession(const RotoLayerPtr& session);

    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onEffectCreated(bool mayCreateFileDialog, const CreateNodeArgs& args) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual Route route(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // render() outputs the tile udim.tile names, so a material can read every tile of one node.
    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // A Static texture is built at the project's first frame (getTextureTime()).
    virtual bool dependsOnProjectFrameRange() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The UDIM tile render() outputs: udim.tile under the current render context, else Output Tile.
    int getRenderTile() const WARN_UNUSED_RETURN;

    /**
     * @brief The UDIM tiles the matched meshes cover at time, none when there is no input scene.
     * False, with the reason in error, when the scene cannot be read.
     **/
    bool getCoveredTiles(double time, ViewIdx view, std::set<int>* tiles, std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief Has the baker lay the strokes of session, a Direct session being painted, into its
     * texels, without waiting. The output refreshes when that lands, at most every 100 ms, and at
     * once with final. A request made while one is queued or running is taken by the next one.
     * Main thread.
     **/
    void requestDirectPaint(const RotoLayerPtr& session, double time, ViewIdx view, bool final);

    /**
     * @brief Has the baker settle the strokes of session, a Direct session that closed, then drop
     * the paint-through inputs every one of its texel sets read, which a later stroke or replay
     * reads again. Main thread.
     **/
    void releaseDirectPaintThrough(const RotoLayerPtr& session, double time, ViewIdx view);

    /**
     * @brief Keeps the live textures renderers read of this node at the address they have now
     * until commitStroke(), so that a pen stroke reloads no whole texture: what Direct paint lays
     * meanwhile is written into them where it changed. Called before the stroke begins; a node
     * already frozen stays as it is, and false is returned. Main thread.
     **/
    bool freezeStroke();

    /**
     * @brief Ends freezeStroke(): the node's hash moves on from every one it had while frozen and,
     * with land, the paint lands and the node is evaluated. inPlace is for a Direct stroke whose
     * last paint was written into the textures: when every rewrite was in full and nothing
     * but the strokes changed since the freeze, the textures keep their address, now showing what
     * the node renders, so no renderer reloads them (getLiveTextureAddress()). Main thread.
     **/
    void commitStroke(bool land, bool inPlace = false);

    // Ends freezeStroke() for a stroke that began nothing, leaving the hash as it is. Main thread.
    void abandonStroke();

    bool isStrokeFrozen() const WARN_UNUSED_RETURN
    {
        return _strokeFrozen.load();
    }

    /**
     * @brief The address, a hash the node had, that its live textures keep after strokes
     * committed in place; false when they take the node's hash. It holds until anything else
     * changes: a knob, an input, the project, or strokes changed other than by a pen or an undo
     * step. MT-safe.
     **/
    bool getLiveTextureAddress(U64* contentHash) const WARN_UNUSED_RETURN;

    /**
     * @brief In Animated mode, the version of the live texture at each frame from firstFrame to
     * lastFrame, as LiveTextureSource::frameVersions holds them: frames that draw the same strokes
     * share one, and a stroke changes only the versions of the frames it is drawn at. A stroke
     * committed in place leaves its frame's version, and that of every frame it covers that showed
     * the same image, on the texture it was written into. False when the frames differ by more
     * than which strokes they draw (an animated knob, stroke or layer, a frame-varying input, a
     * baked file per frame), or outside Animated mode. While a stroke is frozen, the versions it
     * was frozen with. MT-safe.
     **/
    bool getLiveTextureFrameVersions(double firstFrame,
                                     double lastFrame,
                                     std::shared_ptr<const std::vector<U64>>* versions) const WARN_UNUSED_RETURN;

    // Drops the page journal of every Direct session, so that what an undo takes off is replayed.
    void clearDirectJournalsForTesting();

    // The paint-through inputs the texel sets of session hold, read for its strokes.
    std::size_t getDirectPaintThroughPlateCountForTesting(const RotoLayerPtr& session) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether an edit of the strokes has the baker bring the Direct sessions' texels up to
     * date on its own, as it does by default; off, the renders find them stale until a request.
     **/
    void setDirectCatchUpForTesting(bool enabled);

    /**
     * @brief Brings the texels of the Direct session at time and view up to date with its strokes
     * on this thread, as the baker does, polling cancelled. Whether that finished, and in
     * *pagesWritten whether its texels then hold any painted page. Not the main thread.
     **/
    bool paintDirectForTesting(const RotoLayerPtr& session,
                               double time,
                               ViewIdx view,
                               const std::function<bool()>& cancelled,
                               bool* pagesWritten,
                               std::string* error) WARN_UNUSED_RETURN;

    // How many times a Direct session's texels were painted again from its strokes, journal lost.
    quint64 getDirectReplayCount() const WARN_UNUSED_RETURN;

    // How many times strokes taken off a Direct session were handed to its frozen textures from the GPU.
    quint64 getDirectDeviceUndoCount() const WARN_UNUSED_RETURN;

    /**
     * @brief Whether the texels the baker last published for the Direct session at time and view
     * hold its strokes as they are. Main thread.
     **/
    bool isDirectSessionPublished(const RotoLayerPtr& session, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    // How many times the Direct session's texels were published at time and view, 0 before its first paint.
    quint64 getDirectPublishCountForTesting(const RotoLayerPtr& session, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Whether the textures renderers hold show the Direct session's paint as it is laid:
     * between freezeStroke() and its commit, what the baker lays of a colour plane is written
     * into them, so an overlay of the session would only hide that and flicker as the
     * baker catches up. Main thread.
     **/
    bool isDirectSessionPatchedLive(const RotoLayerPtr& session, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    // How many times a render found a Direct session's published texels stale and painted its own.
    quint64 getDirectPrivateReplayCount() const WARN_UNUSED_RETURN;

    // How many times a stroke being painted was laid again from its start.
    quint64 getDirectLiveRestartCount() const WARN_UNUSED_RETURN;

    // How many dabs the Direct paints laid, a stroke laid again from its start counting all of its dabs again.
    quint64 getDirectDabsLaidCount() const WARN_UNUSED_RETURN;

    // Whether a held pen's paint has served every request and waits on the baker for the next move.
    bool isDirectPaintAwaitingPen() const WARN_UNUSED_RETURN;

    /**
     * @brief What every paint node of the process holds and has done, for attributing memory and
     * time while painting. Bytes are those resident in memory; counts are since each node was made.
     **/
    struct PaintMemoryStats {
        quint64 nodes = 0;
        quint64 renders = 0;
        quint64 tileBuilds = 0;
        quint64 strokeCommits = 0;
        quint64 directReplays = 0;
        quint64 directPrivateReplays = 0;
        quint64 directLiveRestarts = 0;
        quint64 directDabsLaid = 0;
        // The Direct sessions' texel sets kept, and the publishes of their texels.
        quint64 directPaints = 0;
        quint64 directPublishes = 0;
        // Texel sets the baker was writing, whose pages and coverage are left out.
        quint64 directBusy = 0;
        // The undo journals of every Direct paint, a page counted whether resident or spilled.
        quint64 journalBytes = 0;
        quint64 journalBudgetBytes = 0;
        // Resident pages of the Direct texel sets by role: the base, the sessions below, the paint.
        quint64 baseResidentBytes = 0;
        quint64 belowResidentBytes = 0;
        quint64 pagesResidentBytes = 0;
        quint64 pagesSpilledBytes = 0;
        quint64 coverageBytes = 0;
        // The base tiles preparations laid resident on the GPU, getResidentBaseBytes() over the nodes.
        quint64 preparedResidentBytes = 0;
    };

    // Main thread or any; never waits on the baker.
    static PaintMemoryStats getPaintMemoryStats() WARN_UNUSED_RETURN;

    /**
     * @brief Over the process: the Direct strokes whose commit kept their textures' address, each
     * one that did not by the first condition it failed, and the kept addresses later dropped as
     * the digest or the strokes they were held to moved.
     **/
    struct LiveAdoptStats {
        quint64 adopted = 0;
        // Committed by the idle poll, as the stroke's last paint landed nothing.
        quint64 refusedNoFinalPaint = 0;
        quint64 refusedNotFrozen = 0;
        quint64 refusedUnpatched = 0;
        quint64 refusedNonPaintInvalid = 0;
        quint64 refusedVaryingAtFreeze = 0;
        quint64 refusedVaryingNow = 0;
        quint64 refusedNonPaintChanged = 0;
        quint64 refusedIncompletePatch = 0;
        // Frozen by frame version, but its frames now differ by more than their strokes.
        quint64 refusedNotFrameKeyed = 0;
        // Frame versions given up because their texture was painted: the frozen frame's at each
        // commit that changed its image, and an adopted one whose pen-up sync was lost or incomplete.
        quint64 frameVersionsRetired = 0;
        quint64 guardBrokenNonPaint = 0;
        quint64 guardBrokenStrokes = 0;
        // Adopted, then given up by the pen-up sync: a sync that failed, or a rewrite it left incomplete.
        quint64 syncLost = 0;
        quint64 syncIncomplete = 0;
        // Pen-up syncs running now in every node, a pen-up's paint counting as one until its sync starts.
        quint64 penUpSyncsRunning = 0;
    };

    static LiveAdoptStats getLiveAdoptStats() WARN_UNUSED_RETURN;

    /**
     * @brief Over the process, nanoseconds summed since start: inside paintDirect() (including any
     * wait for its texel set), inside the pen-up sync that brings a frozen stroke's textures up to
     * date before it lands, and inside the commitStroke() that ends a frozen stroke. Any thread.
     *
     * Of the direct strokes: those laid on the GPU, those laid on the CPU by TexelSplat's kFallback
     * reason (a GPU stroke that fails counts in both), and nanoseconds their paint()s spent on the GPU:
     * gpuDabDeviceNs waiting on submits, gpuDabHostNs the rest. bandDecodes counts the file bands
     * decoded while they read pages, others' decodes meanwhile included.
     **/
    struct PaintPhaseStats {
        quint64 paintDirectNs = 0;
        quint64 penUpSyncNs = 0;
        quint64 commitStrokeNs = 0;
        quint64 gpuDabStrokes = 0;
        std::map<std::string, quint64> gpuDabFallbacks;
        quint64 gpuDabNs = 0;
        quint64 gpuDabDeviceNs = 0;
        quint64 gpuDabHostNs = 0;
        quint64 gpuDabSubmits = 0;
        // The paints that laid on the GPU, over which gpuDabSubmits are spread.
        quint64 gpuDabLays = 0;
        // The dabs worked out from strokes' points, laid or not.
        quint64 dabsWalked = 0;
        quint64 bandDecodes = 0;
        quint64 pagesRead = 0;
        quint64 pagesUploaded = 0;
        quint64 pagesReadBack = 0;
        // The pages around the paint read to compose the texels handed to the viewports.
        quint64 composeAroundPagesRead = 0;
        // The pages laid on or read around the paint that the GPU expanded from resident base tiles.
        quint64 pagesFromResident = 0;
        // Clone's source pages read ahead on the stroke's prefetch worker, those of them its paints
        // took, and those its paints still read themselves.
        quint64 sourcePagesPrefetched = 0;
        quint64 sourcePrefetchHits = 0;
        quint64 sourcePagesRead = 0;
        quint64 surfaceChunks = 0;
        /*
         * The ...AtNs are the latest such moment, in steady-clock nanoseconds since its epoch, 0
         * before the first. A first paint is the first after a pen-down: queued, started on the
         * baker, and submitted, with how its hand-off reached the viewports as a HandOffReason. A
         * final paint is a pen-up's, with the latest one's parts: evaluating and hashing the
         * strokes, the dabs' host and device time, taking the stroke's pages off the GPU and
         * composing for the viewports, its last hand-off, and when that one's delivery was published.
         */
        quint64 firstPaintQueuedAtNs = 0;
        quint64 firstPaintStartedAtNs = 0;
        quint64 firstPaintSubmittedAtNs = 0;
        int firstHandOff = 0;
        // What the first paint planned on the device: its dabs, those that found no triangle, those
        // that reached no page, and its batches that reached none.
        quint64 firstPaintDabs = 0;
        quint64 firstPaintDabMisses = 0;
        quint64 firstPaintDabsWithoutPages = 0;
        quint64 firstPaintEmptyBatches = 0;
        // The GPU submits the first paint made, its compose's included.
        quint64 firstPaintSubmits = 0;
        // The first paint's parts, as the final paint's below.
        quint64 firstEvaluateNs = 0;
        quint64 firstLayHostNs = 0;
        quint64 firstLayDeviceNs = 0;
        quint64 firstSyncHeldNs = 0;
        quint64 firstComposeNs = 0;
        quint64 finalPaintQueuedAtNs = 0;
        quint64 finalPaintStartedAtNs = 0;
        quint64 finalPaintEndedAtNs = 0;
        // When the bake work that painted a stroke's last paint returned, and when its completion
        // began and ended on the main thread.
        quint64 finalWorkEndedAtNs = 0;
        quint64 finalCompletionAtNs = 0;
        quint64 finalCompletionEndedAtNs = 0;
        quint64 finalEvaluateNs = 0;
        quint64 finalLayHostNs = 0;
        quint64 finalLayDeviceNs = 0;
        quint64 finalSyncHeldNs = 0;
        quint64 finalComposeNs = 0;
        int finalHandOff = 0;
        quint64 finalDeliveryPublishedAtNs = 0;
        // The LivePaintFeed::Delivery::finalSequence of the last stroke's last delivery, or 0.
        quint64 finalDeliverySequence = 0;
        // When a hand-off other than a stroke's last last composed.
        quint64 nonFinalHandOffAtNs = 0;
        // The catch-up paints requested, and when one last was.
        quint64 catchUpPaints = 0;
        quint64 catchUpPaintAtNs = 0;
        // A pen-up sync: started, its download landed, the textures rewritten, and, in total, the
        // time handing the rewrites to the viewports.
        quint64 syncStartedAtNs = 0;
        quint64 syncLandedAtNs = 0;
        quint64 syncRewrittenAtNs = 0;
        quint64 syncPublishHostNs = 0;
        // How long the last pen-up sync waited for a viewport to show the stroke's last hand-off.
        quint64 syncShownHoldNs = 0;
        // PaintMemory::balance() in total.
        quint64 balanceNs = 0;
        quint64 balancePagesEvicted = 0;
        quint64 trimStartedAtNs = 0;
        quint64 trimEndedAtNs = 0;
        // When the Paint Idle knob was last set.
        quint64 paintIdleAtNs = 0;
        /*
         * Each preparation that ran to its end by outcome: "resident" when every tile under the
         * camera went resident on the GPU, otherwise the first reason one did not. Each pen-down
         * with a preparation waiting by whether its paint took the preparation's tiles.
         */
        std::map<std::string, quint64> prepareOutcomes;
        std::map<std::string, quint64> prepareAdoptions;
    };

    // How a paint's device texels reached the viewports, or why they did not.
    enum HandOffReason {
        // No hand-off ran: nothing was laid on the device for a frozen colour plane.
        eHandOffNotRun = 0,
        eHandOffComposed,
        // Every viewport composed for had yet to take its last delivery.
        eHandOffDeferred,
        // Every viewport that wants them is lagging.
        eHandOffLagging,
        eHandOffNoSubscriber,
        // Nothing laid since the last hand-off, and nothing owed.
        eHandOffNoDirtyPages,
        // No frozen colour texture of the stroke's tiles to compose for.
        eHandOffNoTargets,
        eHandOffFailed,
    };
    // HandOffReason's names, in order, as the viewport publishes them.
    static const char* handOffReasonName(int reason) WARN_UNUSED_RETURN;

    static PaintPhaseStats getPaintPhaseStats() WARN_UNUSED_RETURN;
    // The digest parts that differed at the last nonPaint refusal or guard break, comma-separated.
    static std::string getLiveAdoptLastChange() WARN_UNUSED_RETURN;

    // The scene input is read by the node itself, not pulled as an image.
    virtual FramesNeededMap getFramesNeeded(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void getRegionsOfInterest(double time,
                                      const RenderScale& scale,
                                      const RectD& outputRoD,
                                      const RectD& renderWindow,
                                      ViewIdx view,
                                      RoIMap* ret) OVERRIDE FINAL;

    // The width and height of a UDIM tile, from Tile Resolution.
    int getTileResolution() const WARN_UNUSED_RETURN;

    // The paint buffer's longer side, from Buffer Resolution.
    int getBufferResolution() const WARN_UNUSED_RETURN;

    TextureModeEnum getTextureMode() const WARN_UNUSED_RETURN;

    OutputModeEnum getOutputMode() const WARN_UNUSED_RETURN;

    FootprintEnum getFootprint() const WARN_UNUSED_RETURN;

    PaintModelEnum getPaintModel() const WARN_UNUSED_RETURN;

    /**
     * @brief The pattern of the paint-only files beside the Bake Output files of pattern: "paint"
     * before the separator that precedes its <UDIM> token, as in tex.paint.<UDIM>.exr, or ".paint."
     * right before the token when no '.' or '_' precedes it. pattern itself when it holds no token.
     **/
    static std::string paintOnlyPattern(const std::string& pattern) WARN_UNUSED_RETURN;
    /**
     * @brief The frame the texture is built at for a render at time: time itself when Animated,
     * else the first frame of the project range, so that a Static texture does not depend on
     * the frame that happened to be rendered first.
     **/
    double getTextureTime(double time) const WARN_UNUSED_RETURN;

    /**
     * @brief Starts a session painting through camera: a new layer at the top of the base layer,
     * selected, which strokes painted next go into. Main thread.
     **/
    RotoLayerPtr addSession(const SceneRaster::ExplicitCamera& camera);

    // The sessions, the layers directly under the base layer, oldest first.
    std::list<RotoLayerPtr> getSessions() const WARN_UNUSED_RETURN;

    // False when layer does not carry the session knobs, as the base layer does not.
    static bool getSessionCamera(const RotoLayerPtr& layer, SceneRaster::ExplicitCamera* camera) WARN_UNUSED_RETURN;
    static void setSessionCamera(const RotoLayerPtr& layer, const SceneRaster::ExplicitCamera& camera);

    static bool isSessionFrozen(const RotoLayerPtr& layer) WARN_UNUSED_RETURN;
    static void setSessionFrozen(const RotoLayerPtr& layer, bool frozen);

    // The Footprint the session was started under; Surface when layer is not a session.
    static FootprintEnum getSessionFootprint(const RotoLayerPtr& layer) WARN_UNUSED_RETURN;
    static void setSessionFootprint(const RotoLayerPtr& layer, FootprintEnum footprint);

    // The Paint Model the session was started under; Buffer when layer is not a session.
    static PaintModelEnum getSessionPaintModel(const RotoLayerPtr& layer) WARN_UNUSED_RETURN;
    static void setSessionPaintModel(const RotoLayerPtr& layer, PaintModelEnum model);

    // The session item is painted in: the layer under the base layer it is in. Null outside one.
    static RotoLayerPtr getSessionOf(const RotoItem& item) WARN_UNUSED_RETURN;

    /**
     * @brief A session's paint buffer: Buffer Resolution on the view's longer side, the other
     * following the session camera's aspect, as 4 floats per pixel (the plane's channels in
     * order, zero past them), row-major and bottom-up.
     **/
    struct SessionBuffer {
        int width = 0;
        int height = 0;
        std::vector<float> rgba;
        // 1 where the strokes changed the view; paint of exactly the view's value reads as 0.
        std::vector<std::uint8_t> touched;
        /**
         * Set when the strokes read nothing of the view (see sessionPaintsAlone()): paint then
         * holds them by themselves, premultiplied, their alpha the coverage, which lays over any
         * texture as rgba * (1 - alpha) + paint on the selected channels. rgba is still that over
         * the view. Unset, paint is empty and only rgba where touched says what the strokes did.
         **/
        bool alone = false;
        std::vector<float> paint;
        bool channels[4] = { true, true, true, true };
        /**
         * One float per pixel, empty when the session has no Eraser stroke: how far its Eraser
         * strokes take the texture back to its unpainted base there, from 0 to 1. The view is
         * that base, but rgba and paint cannot say so: rgba only lands where touched, and paint
         * only lays over what the texture holds. The base is put back by this first, so the
         * strokes after an Eraser stroke lay over it from rgba or paint.
         **/
        std::vector<float> erase;
    };

    /**
     * @brief Whether session's strokes paint the colour plane and none reads the view under them
     * (a blur, smear, sharpen, dodge or burn does), so that its paint tree starts from transparent
     * black rather than from the view and its buffer holds the paint by itself.
     **/
    bool sessionPaintsAlone(const RotoLayer& session) const WARN_UNUSED_RETURN;

    // The size renderSessionBuffer() gives session's buffer at the current Buffer Resolution.
    void getSessionBufferSize(const RotoLayerPtr& session, int* width, int* height) const;

    /**
     * @brief Renders session's strokes over its view into *buffer, for plane, and for a session
     * that paints alone the strokes by themselves as well. The strokes paint
     * the Layer knob's plane, and of it only the channels the knob selects; any other plane, or
     * channel, is the view's, untouched. Independent of the node's own output. Main thread: the
     * session's view is created on first use. False with *error set when it cannot be rendered.
     **/
    bool renderSessionBuffer(const RotoLayerPtr& session,
                             const ImageLayerDesc& plane,
                             double time,
                             ViewIdx view,
                             SessionBuffer* buffer,
                             std::string* error);

    // The view session's strokes are painted over, created on first use. Main thread.
    NodePtr getSessionView(const RotoLayerPtr& session);

    /**
     * @brief renderSessionBuffer() over viewNode, which must be session's view. Any thread. With
     * abortInfo, its setAborted() stops the render, which then returns false with *error empty.
     * A view that renders nothing is transparent black; strokes that render nothing paint nothing.
     **/
    bool renderSessionBufferFrom(const NodePtr& viewNode,
                                 const RotoLayerPtr& session,
                                 const ImageLayerDesc& plane,
                                 double time,
                                 ViewIdx view,
                                 SessionBuffer* buffer,
                                 std::string* error,
                                 const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfoPtr());

    // The strokes a SessionBufferCache was last brought up to; defined where it is used.
    struct SessionBufferStrokes;

    /**
     * @brief A session's buffer kept from one updateSessionBufferFrom() to the next, with what
     * it was rendered from. Only one thread may use it at a time.
     **/
    struct SessionBufferCache {
        SessionBuffer buffer;
        /**
         * The pixels of buffer the last update rewrote, from its bottom-left corner: the whole
         * buffer when full is set, null when it changed nothing.
         **/
        RectI dirty;
        bool full = false;
        // Set once buffer holds a render; reset() makes the next update render it all again.
        bool valid = false;
        U64 key = 0;
        std::shared_ptr<SessionBufferStrokes> strokes;

        void reset()
        {
            valid = false;
            strokes.reset();
        }
    };

    /**
     * @brief Brings cache->buffer up to what renderSessionBufferFrom() gives now. While the
     * view, buffer size, plane, frame, Layer knob, session wiring and the knobs of the strokes
     * already rendered are unchanged, only the pixels new strokes and the new points of strokes
     * reach are rendered again, through the same trees, and laid into the buffer; otherwise it
     * renders all of it. cache->dirty and cache->full say what changed. On failure or abort the
     * cache is left as it was. Any thread.
     **/
    bool updateSessionBufferFrom(const NodePtr& viewNode,
                                 const RotoLayerPtr& session,
                                 const ImageLayerDesc& plane,
                                 double time,
                                 ViewIdx view,
                                 SessionBufferCache* cache,
                                 std::string* error,
                                 const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfoPtr());

    /**
     * @brief Puts strokes, a render of a session's strokes over base, in *buffer: the channels
     * not selected stay base's, and a texel is touched where a selected channel differs. Null
     * strokes, a render with nothing in it, leave base in *buffer with nothing touched. Takes
     * base's contents. The caller renders strokes and base over the same pixels; should their
     * sizes differ anyway, returns false with *error set before reading either or writing
     * *buffer.
     **/
    static bool layStrokesOverBase(std::vector<float>& base,
                                   const std::vector<float>* strokes,
                                   const bool selected[4],
                                   SessionBuffer* buffer,
                                   std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief The planes the node outputs at time and view: the colour plane, then the Layer
     * knob's plane when it is not the colour plane and a session has strokes.
     **/
    std::list<ImageLayerDesc> getOutputPlanes(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The material input each output plane feeds, as (plane, input) pairs: what
     * deriveOutputMetadata() publishes under kTexturePaintMetadataPurposePrefix, with the colour
     * plane named "rgba".
     **/
    std::vector<std::pair<std::string, std::string>> getPlanePurposes(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief Bake Output: writes the output at time and view, each output plane of each UDIM tile
     * the matched meshes cover, to the Bake Output Path files, one half-float OpenEXR file per
     * tile and plane named by its purpose (MaterialBake::purposePath()), and freezes the sessions
     * that have strokes. *files receives the files written. Returns the undo step of the bake,
     * already done, or null with *error set on failure. Main thread; waits for the bake.
     **/
    UndoCommandPtr bakeOutput(double time,
                              ViewIdx view,
                              std::vector<std::string>* files,
                              std::string* error);

    /**
     * @brief The files the last Bake Output wrote, in the order it wrote them: after a Paint Only
     * bake, each paint-only file followed by its Bake Output file. Empty before any bake.
     **/
    std::vector<std::string> getBakedOutputFiles() const WARN_UNUSED_RETURN;

    // How many session buffers have been rendered over the node's lifetime.
    int getSessionRenderCount() const WARN_UNUSED_RETURN
    {
        return _sessionRenders.load();
    }

    /**
     * @brief What a Bake Output changes, so that its undo step can put it back: the saved record
     * of the bake, and the sessions it froze.
     **/
    struct BakeOutputState {
        std::string record;
        // The record the bake set, for redoing it.
        std::string bakedRecord;
        std::list<RotoLayerWPtr> frozen;
    };

    /**
     * @brief The files one Bake Output wrote and what its undo step swaps them with. Backups and
     * stashes sit in a hidden directory beside each target, so that every swap is a rename. Only
     * steps of the USDTexturePaintFileQueue touch one once its bake has begun.
     **/
    struct BakeOutputFiles {
        /**
         * @brief A file's device, inode, size and modification time. A rename or a hard link
         * changes none of them; a file rewritten in place keeps its inode but not its
         * modification time. Where the file system makes the node copy instead, the copy has an
         * identity of its own, so a swap that moved files records their identity again.
         **/
        struct FileIdentity {
            std::uint64_t device = 0;
            std::uint64_t inode = 0;
            std::int64_t size = -1;
            std::int64_t mtimeSeconds = 0;
            std::int64_t mtimeNanoseconds = 0;
            bool known = false;

            bool operator==(const FileIdentity& other) const
            {
                return (known == other.known) && (device == other.device) && (inode == other.inode) && (size == other.size) && (mtimeSeconds == other.mtimeSeconds) && (mtimeNanoseconds == other.mtimeNanoseconds);
            }

            bool operator!=(const FileIdentity& other) const
            {
                return !(*this == other);
            }

            // The identity of the file at path, or an unknown one when it cannot be read.
            static FileIdentity of(const std::string& path);
        };

        struct Entry {
            std::string target;
            // target's USDTexturePaintFileQueue::claimKey().
            std::string key;
            // What target held before the bake, while it is not at target.
            std::string backup;
            // What the bake wrote, while the bake is undone.
            std::string stash;
            bool hasBackup = false;
            // Whether the bake's file reached target; a target it never reached is not the bake's
            // to put back.
            bool wrote = false;
            // The file the bake wrote, recorded right after it reached target and moved by rename
            // in every swap: a target that no longer matches it was written by something else since.
            FileIdentity written;
        };
        std::vector<Entry> entries;
        // The claim keys of the entries.
        std::unordered_set<std::string> targets;
        // Where the backups and stashes are, deleted with them.
        std::set<std::string> directories;
        std::string token;
        // The bake's identity in the USDTexturePaintFileQueue claims, given when the bake is queued or
        // with its first claim; 0 before.
        std::uint64_t bake = 0;
        // The node that bakes, by USDTexturePaintFileQueue::newId(), which names it; 0 for none.
        std::uint64_t owner = 0;
        bool undone = false;
        // Whether the backups and stashes are deleted, after which nothing can be swapped.
        bool discarded = false;
    };

    /**
     * @brief Before target is written, on the USDTexturePaintFileQueue: claims it, adds it to *files
     * and, when it exists, keeps what it holds as its backup, by a hard link so that the write's
     * rename leaves the link holding it. False with *error set when another bake holds target or
     * it cannot be kept; *heldBySameOwner tells whether the holder is an earlier bake of the same
     * node, which will land or be put back.
     **/
    static bool backUpBakeTarget(BakeOutputFiles* files,
                                 const std::string& target,
                                 std::string* error,
                                 bool* heldBySameOwner = 0) WARN_UNUSED_RETURN;

    /**
     * @brief Puts every target the bake of *files wrote back as it was before the bake, and
     * deletes the backups; a target the bake never wrote is left as it is. A written target that
     * is no longer the file the bake wrote is left as it is too, and its backup, what it held
     * before the bake, is moved beside it as <name>.pre-bake rather than deleted. A backup that cannot be moved stays where it is, with its directory. *kept
     * receives where each such backup is. With evict, drops the targets' cached headers. Leaves
     * the claims of *files to the caller.
     **/
    static void rollBackBakeOutputFiles(BakeOutputFiles* files,
                                        bool evict = true,
                                        std::vector<std::string>* kept = 0);

    /**
     * @brief Submits rollBackBakeOutputFiles() to the USDTexturePaintFileQueue, for a Bake Output that
     * failed or whose completion was dropped, then settles the claims of files; returns at once
     * with the step to wait for. Bumps *epoch before and after the files go back. A backup kept
     * is reported in the error log and as node's warning.
     **/
    static std::shared_ptr<USDTexturePaintFileStep> enqueueBakeOutputRollback(const std::shared_ptr<BakeOutputFiles>& files,
                                                                              const std::shared_ptr<std::atomic<std::uint64_t>>& epoch,
                                                                              const std::weak_ptr<TexturePaintBase>& node = std::weak_ptr<TexturePaintBase>());

    // Drops the USDTexturePaintFileQueue claims of files, once an undo step owns them.
    static void settleBakeOutputFiles(const BakeOutputFiles& files);

    // Marks target, backed up in *files, as written by the bake and records its identity, right after the bake's file reached it.
    static void markBakeTargetWritten(BakeOutputFiles* files,
                                      const std::string& target);

    // Records again the identity of each file the bake wrote, after a swap put them back.
    static void sealBakeOutputFiles(BakeOutputFiles* files);

    /**
     * @brief Undoing, moves each target to its stash and its backup, if any, to the target;
     * redoing, the reverse, backing up whatever is at the target by then. Asking for the state
     * the files are already in moves nothing and succeeds. Refuses, moving nothing, when another
     * bake holds a target, and, undoing, when a target is no longer the file the bake wrote. A
     * failure puts back what it moved and returns false with *error set. Refuses once files are
     * discarded. With evict, drops the targets' cached headers.
     **/
    static bool swapBakeOutputFiles(BakeOutputFiles* files,
                                    bool undo,
                                    std::string* error,
                                    bool evict = true) WARN_UNUSED_RETURN;

    /**
     * @brief The hidden file beside path that the bake of process pid, started at the given
     * clock tick in the pid namespace space names, writes before renaming it over path; serial
     * tells its writes apart.
     **/
    static std::string bakeTempPath(const std::string& path,
                                    const std::string& space,
                                    long pid,
                                    unsigned long long started,
                                    unsigned int serial) WARN_UNUSED_RETURN;

    /**
     * @brief A short hex token naming this boot's pid namespace of this process, or an empty
     * string when it cannot be read.
     **/
    static const std::string& bakeProcessSpace() WARN_UNUSED_RETURN;

    /**
     * @brief The start time of process pid in clock ticks since boot, as seen from this pid
     * namespace; false when it could not be read, which does not mean the process is gone.
     **/
    static bool processStartTime(long pid, unsigned long long* ticks) WARN_UNUSED_RETURN;

    /**
     * @brief Deletes the bakeTempPath() files in directory written in this process's pid
     * namespace by processes that are no longer running, the pid now naming another process
     * included.
     **/
    static void removeStaleBakeTemps(const std::string& directory);

    // Deletes the backups and stashes of files.
    static void discardBakeOutputFiles(const BakeOutputFiles& files);

    // Submits discardBakeOutputFiles() to the USDTexturePaintFileQueue, behind every swap of files.
    static void enqueueBakeOutputDiscard(const std::shared_ptr<BakeOutputFiles>& files);

    /**
     * @brief Bake Output without its undo step: writes the files, sets the record and freezes the
     * sessions with strokes, which *state receives along with the record as it was. *undoFiles
     * receives what the undo step swaps, the targets that existed before backed up. False with
     * *error set on failure, the files put back as they were and nothing changed, or while a
     * queued Bake Output of the node, or an undo or redo of one, has not landed.
     **/
    bool writeBakeOutput(double time,
                         ViewIdx view,
                         std::vector<std::string>* files,
                         std::shared_ptr<BakeOutputFiles>* undoFiles,
                         BakeOutputState* state,
                         std::string* error);

    // Undoes writeBakeOutput(): unfreezes state's sessions and sets the record back to state's.
    void restoreBakeOutputState(const BakeOutputState& state);
    // Puts back what restoreBakeOutputState() removed, without baking: the record and the frozen sessions of state.
    void reapplyBakeOutputState(const BakeOutputState& state);

    /**
     * @brief Queues an undo (or redo) of the Bake Output of files and state on the node's baker,
     * behind every bake queued before it. When the baker reaches it, the main thread checks that
     * the record is still the one the bake set (undo) or found (redo); if so the files swap on
     * the USDTexturePaintFileQueue and, once that lands, the state is restored (undo) or reapplied.
     * Otherwise, or when the files cannot be swapped, nothing changes and the persistent message
     * says why. *applied, which the undo step shares with every swap it queues, tells whether its
     * bake is applied as the swaps landed so far left it: a swap asking for the state it is in
     * already does nothing, so that the swap after a refused one leaves the files as they are. A
     * swap the baker drops never moves the files, or puts back what it moved; when they cannot
     * be put back, the node takes the state the files are in and the persistent message says so.
     * Main thread.
     **/
    bool enqueueBakeOutputSwap(const std::shared_ptr<BakeOutputFiles>& files,
                               const BakeOutputState& state,
                               bool undo,
                               const std::shared_ptr<bool>& applied);

    // Makes putting back the files of a dropped undo or redo fail, as a full disk would.
    static void setFailReverseSwapsForTesting(bool fail);

    // Bake Outputs that land hand their undo step to sink rather than pushing it, when set.
    void setUndoCommandSinkForTesting(const std::function<void(const UndoCommandPtr&)>& sink);

    /**
     * @brief The bakes below queue on the node's USDTexturePaintBaker, in order, and return at once;
     * main thread. Each lands later on the main thread, where it changes the node as the
     * synchronous bake of the same name does and bumps the bake generation, which refreshes the
     * output. A bake that fails shows its error as the node's persistent message. False, with the
     * message set, when it cannot be queued.
     *
     * A Bake Output pushes its undo step when it lands: the step names files and sessions that
     * the bake changes, so it cannot exist, and cannot be undone, before then.
     **/
    bool enqueueBakeOutput(double time, ViewIdx view);

    /**
     * @brief Projects session, a closed one, into the tile cache at time and view: every tile the
     * meshes cover is baked, so rendering finds them cached. The session's strokes stay what is
     * drawn until this lands.
     **/
    bool enqueueSessionBake(const RotoLayerPtr& session, double time, ViewIdx view);

    // Whether a bake is queued, running, or landing.
    bool isBaking() const WARN_UNUSED_RETURN;

    // isBaking() for the bakes a view shows the progress of: live Direct painting is not one.
    bool isShowingBakeProgress() const WARN_UNUSED_RETURN;

    // Whether a session bake queued for session has not landed yet. Main thread.
    bool isSessionBakePending(const RotoLayerPtr& session) const WARN_UNUSED_RETURN;

    // How many bakes have landed successfully, since the node was created.
    quint64 getBakeGeneration() const WARN_UNUSED_RETURN;

    /**
     * @brief Whether the node has no paint work left: no pen stroke open or waiting its turn, no
     * bake queued, running or landing, and no Direct paint, catch-up or landing pending. The
     * hidden paintIdle knob follows it, within a poll interval, for scripts. Main thread.
     **/
    bool isPaintIdle() const WARN_UNUSED_RETURN;

    /**
     * @brief isPaintIdle(), and the pages and stored textures hold every landed stroke: a stroke
     * lands while its paint is still on the GPU, and a job then brings them up to date. The hidden
     * paintSynced knob follows it, within a poll interval, for scripts. Main thread.
     **/
    bool isPaintSynced() const WARN_UNUSED_RETURN;

    /**
     * @brief Readies, on the node's prepare thread, the Direct paint a pen-down through camera at
     * time would start: the meshes' index, the bases and the tiles under the session (phase A,
     * which a pen-down waits for), then the meshes and depth map on the GPU and the tiles under the
     * session resident there as far as the GPU texture budget lets them (phase B, which a stroke
     * never waits for). With depthOnly, only the depth map is drawn again for a moved camera. A
     * request replaces the one before. The hidden paintPrepared knob turns on once both phases are
     * done and, with shownInView, once the view asking has shown the prepared scene
     * (notePaintPrepareShown()). Main thread.
     **/
    void requestPaintPrepare(const SceneRaster::ExplicitCamera& camera, double time, ViewIdx view, bool depthOnly = false,
                             bool shownInView = false);

    /**
     * @brief Stops the preparation running, if any; its resident tiles leave the GPU a few seconds
     * later unless a request comes first. Main thread.
     **/
    void cancelPaintPrepare();

    // Whether the last request's preparation is done and, when it waits for one, a view showed it. Any thread.
    bool isPaintPrepared() const WARN_UNUSED_RETURN;
    // Whether the last request's preparation is done, shown or not. Any thread.
    bool isPaintPrepareWorkDone() const WARN_UNUSED_RETURN;
    // Whether a preparation is asked for or running. Any thread.
    bool isPaintPrepareActive() const WARN_UNUSED_RETURN;
    // Bumped by every request, cancel and stop. Any thread.
    quint64 getPaintPrepareGeneration() const WARN_UNUSED_RETURN;
    /**
     * @brief Tells a request made with shownInView that the view drew the prepared scene, once its
     * work is done; ignored when generation is not the request's. Main thread.
     **/
    void notePaintPrepareShown(quint64 generation);

    // The device bytes of the tiles the node's preparations hold resident. Any thread.
    std::uint64_t getResidentBaseBytes() const WARN_UNUSED_RETURN;

    // Holds each resident upload slice back for ms milliseconds or until its preparation stops; 0 for none. Any thread.
    static void setResidentSliceDelayForTesting(int ms);

    // How long a cancelled preparation's resident tiles stay; for tests. Any thread.
    static void setResidentGraceForTesting(int ms);

    // Stops the prepare thread and waits for it, as quitBackgroundWork() does, but keeps taking requests. Any thread.
    void stopPaintPrepareForTesting();

    // Holds each pen-up sync back for ms milliseconds before it starts; 0 for none. Any thread.
    static void setPenUpSyncDelayForTesting(int ms);
    // The longest a pen-up sync waits for a viewport to show the stroke's last hand-off: 0 for no
    // wait, negative for the default. Any thread.
    static void setPenUpSyncShownHoldForTesting(int ms);
    // The pen-up sync threads, of every node, started and not yet joined: one per node with a sync
    // since its last stop. Any thread.
    static int getPenUpSyncJobCountForTesting() WARN_UNUSED_RETURN;

    /**
     * @brief Runs hook on the baker at the start of every Direct paint's work, before it paints; a
     * false return fails the paint, with the error hook sets, if any. Null removes it.
     **/
    void setDirectPaintHookForTesting(const std::function<bool(std::string*)>& hook);

    // The node's baker, created on first use. Main thread.
    USDTexturePaintBaker* getBaker();

    // Whether inputNb is one of paintThroughInputs().
    bool isPaintThroughInput(int inputNb) const WARN_UNUSED_RETURN;

    /**
     * @brief The paint-through input that entry of a Reveal or Clone stroke's Source menu (foreground,
     * background, background2 ... background10) reads: "backgroundN" reads BgN, the first of
     * paintThroughInputs() for N = 2. -1 for foreground, for background (the base texture) and for
     * an entry past the last Bg input.
     **/
    int sourceEntryToInput(int entry) const WARN_UNUSED_RETURN;

    // The paint-through knobs of input inputNb, one of paintThroughInputs(); empty knobs for any other.
    PaintThrough::Knobs getPaintThroughKnobs(int inputNb) const WARN_UNUSED_RETURN;

    // The opacity the paint-through inputs are previewed with over the surface, 0 to 1.
    double getPreviewOpacity() const WARN_UNUSED_RETURN;

    /**
     * @brief The inputs, as numbers of getInput(), that a stroke of a session not frozen reads
     * as its Source, in increasing order. With stopAt, only the strokes of the sessions under it,
     * as getTileCacheKey() lays them.
     **/
    std::vector<int> getPaintThroughInputsInUse(const RotoLayer* stopAt = nullptr) const WARN_UNUSED_RETURN;

    /**
     * @brief The Bg input, one of paintThroughInputs(), that the selected Reveal or Clone tool's Source names; -1 for
     * any other tool and for a Source that is not a Bg input (Solid, foreground, background).
     **/
    int getActivePaintThroughInput() const WARN_UNUSED_RETURN;

    // The expression that picks the meshes paint lands on, as the viewport matches it.
    virtual std::string getPrimPatternExpression() const WARN_UNUSED_RETURN = 0;

    // The knobs that pick the meshes and their UVs, which the viewport's preview follows.
    virtual std::vector<KnobIPtr> getSourceKnobs() const WARN_UNUSED_RETURN = 0;

    // The Screen placement of input inputNb at time; the default placement for an input out of range.
    PaintThrough::Placement getPaintThroughPlacement(int inputNb, double time) const WARN_UNUSED_RETURN;

    /**
     * @brief Sets the Screen placement of input inputNb at time, as one undo step. A knob that is
     * animated gets a key at time. Main thread.
     **/
    void setPaintThroughPlacement(int inputNb, const PaintThrough::Placement& placement, double time);

    /**
     * @brief Sets up the view renderPaintThroughPreview() renders input inputNb with for owner:
     * creates it unless it exists, gives it camera, the mesh pattern and input inputNb's
     * paint-through knobs at time, and connects it to the Scene and to that input. Each owner, a
     * viewport, has views of its own, so one never renders with another's camera. Main thread.
     * False when inputNb is not a Bg input or the view could not be created.
     **/
    bool configurePaintThroughPreview(const void* owner,
                                      int inputNb,
                                      const SceneRaster::ExplicitCamera& camera,
                                      double time);

    /**
     * @brief Renders the view configurePaintThroughPreview() last set up for owner and input inputNb at
     * time, over the paint space of camera's aspect, resampled to w by h pixels: 4 floats per
     * pixel, row-major and bottom-up. Changes no knob or connection, so it runs on any thread.
     * False when the view was never set up, it has no image input, w or h is not positive, the
     * render failed or abortInfo aborted it.
     **/
    bool renderPaintThroughPreview(const void* owner,
                                   int inputNb,
                                   const SceneRaster::ExplicitCamera& camera,
                                   int w,
                                   int h,
                                   double time,
                                   const AbortableRenderInfoPtr& abortInfo,
                                   std::vector<float>* rgba) WARN_UNUSED_RETURN;

    U64 getTileCacheKeyForTesting(double time) const WARN_UNUSED_RETURN;

    // Starts the refresh of the camera menu of input inputNb's paint-through group. Main thread.
    std::shared_ptr<SceneMenuJob> refreshPaintThroughCameraMenu(int inputNb);

protected:
    /*
     * Stops the prepare thread for good and waits for it. The derived destructor calls it, so that
     * no preparation reaches the derived node's overrides once it is gone.
     */
    void closePaintPrepare();

    // Clears the paintIdle knob, then polls isPaintIdle() until it sets it again. Called before
    // every bake is queued. Main thread.
    void notePaintBusy();

    virtual ImageMetadata deriveOutputMetadata(double time, ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Also has the baker catch the Direct sessions up with an edit of their strokes.
    virtual void evaluate(bool isSignificant, bool refreshMetadatas) OVERRIDE FINAL;

    // The strokes committed since the node was created: see commitStroke().
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE;

    // Creates the knobs that pick the meshes, first on page.
    virtual void initializeSourceKnobs(const KnobPagePtr& page) = 0;

    // Creates the knobs that make the base, on page between Output Mode and Bake Output Path.
    virtual void initializeBaseKnobs(const KnobPagePtr& page) = 0;

    // Gives the base path knobs their defaults on a node just created, named name.
    virtual void initializeBasePaths(const std::string& name) = 0;

    /**
     * Opens the meshes of input at time into *source: the targets are those pattern picks that
     * carry the UV primvar stName, none when stName is empty. *source is left null when input has
     * no scene; false with *error set when it cannot be opened. The source is read on the calling
     * thread only.
     **/
    virtual bool openMeshSource(const EffectInstancePtr& input,
                                double time,
                                ViewIdx view,
                                double fps,
                                const std::string& pattern,
                                const std::string& stName,
                                std::shared_ptr<const PaintMeshSource>* source,
                                std::string* error) const WARN_UNUSED_RETURN
        = 0;

    // The UV primvar the meshes are painted through.
    virtual std::string getUvPrimvar() const WARN_UNUSED_RETURN = 0;

    // The base file of purpose at tile the strokes are painted over; empty for none.
    virtual std::string getBasePath(const std::string& purpose, int tile, double time) const WARN_UNUSED_RETURN = 0;

    // The colour plane's base files as USDTexturePaintView::setBase() takes them.
    virtual std::string getViewBaseFiles(double time) const WARN_UNUSED_RETURN = 0;

    // Every base file the last bake of the base wrote.
    virtual std::vector<std::string> getBaseFiles() const WARN_UNUSED_RETURN = 0;

    // The saved records of the base bakes, which the tiles are keyed by.
    virtual std::vector<KnobStringPtr> getBaseRecordKnobs() const WARN_UNUSED_RETURN = 0;

    // The base bakes' path knobs.
    virtual std::vector<KnobOutputFilePtr> getBasePathKnobs() const WARN_UNUSED_RETURN = 0;

    // The input the paint-through Camera mode lists and resolves its cameras on.
    virtual int cameraInput() const WARN_UNUSED_RETURN
    {
        return meshInput();
    }

    /**
     * @brief Makes the base of tile at time ready before getBasePath() is asked for it, on the
     * thread that builds or bakes the tile; cancelled tells when to give up. *warning receives
     * what the user should know about the base, kept with the tile. False with *error set when it
     * cannot be made; false with *error empty when cancelled.
     **/
    virtual bool prepareBase(int /*tile*/,
                             double /*time*/,
                             ViewIdx /*view*/,
                             const std::function<bool()>& /*cancelled*/,
                             std::string* /*warning*/,
                             std::string* /*error*/)
    {
        return true;
    }

    /**
     * @brief As prepareBase() and getBasePath(), but for the base as it is at frame whatever the
     * texture mode, which a Clone from the base reads at its Time Offset's frame.
     **/
    virtual bool prepareFrameBase(int tile,
                                  double frame,
                                  ViewIdx view,
                                  const std::function<bool()>& cancelled,
                                  std::string* warning,
                                  std::string* error)
    {
        return prepareBase(tile, frame, view, cancelled, warning, error);
    }

    virtual std::string getFrameBasePath(const std::string& purpose,
                                         int tile,
                                         double frame) const WARN_UNUSED_RETURN
    {
        return getBasePath(purpose, tile, frame);
    }

    // Whether a tile with no base file starts from the meshes' constant colour, else from transparent black.
    virtual bool hasConstantBase() const WARN_UNUSED_RETURN
    {
        return true;
    }

    // What else the base depends on, which the tile cache key holds; 0 for nothing.
    virtual U64 getBaseHash() const WARN_UNUSED_RETURN
    {
        return 0;
    }

    /**
     * @brief The directory the tiles of this node are cached in, named by its cache ID, in
     * *directory. False with *error set when it cannot be claimed: no tile is written to a
     * directory nothing holds, and the claim is tried again after a while.
     **/
    bool getTileDirectory(std::string* directory, std::string* error) const WARN_UNUSED_RETURN;

    // What the baker's closures hold instead of this, so that a bake never outlives the node unseen.
    std::weak_ptr<TexturePaintBase> weakSelf();

    struct BakeControl {
        std::function<bool()> cancelled;
        std::function<void(double, const QString&)> progress;
    };

    // The frames a bake covers: the project range when Animated, else the pinned frame alone.
    void getBakeFrames(int* first, int* last) const;
    // pattern with its frame token expanded to frame, then purposePath().
    bool bakedFilePath(const std::string& pattern, const std::string& purpose, int tile, int frame, std::string* path, std::string* error) const WARN_UNUSED_RETURN;
    // Whether pattern names a different file at each frame.
    static bool hasFrameToken(const std::string& pattern) WARN_UNUSED_RETURN;
    // The frame of a baked file the texture at time is built over, within the frames record names.
    int recordFrame(double time, int firstFrame, int lastFrame) const WARN_UNUSED_RETURN;
    void landBake(bool ok);

    // Brings every view in step after a change to the scene input or a knob they copy.
    void syncSessionViews();

    /**
     * @brief The file of purpose at tile the tiles start from after the last Bake Output: its
     * paint-only file after a Paint Only bake, else its Bake Output file. With overBase, the Bake
     * Output file whichever the mode. Empty when the last bake wrote none.
     **/
    std::string getBakedOutputPath(const std::string& purpose, int tile, double time, bool overBase = false) const WARN_UNUSED_RETURN;

    // The UDIM tiles the last Bake Output wrote.
    std::vector<int> getBakedOutputTiles() const WARN_UNUSED_RETURN;

    // The file the session views show for purpose at tile: the Bake Output file, else getBasePath().
    std::string getViewBasePath(const std::string& purpose, int tile, double time) const WARN_UNUSED_RETURN;

private:
    struct BakeOutputRun;

    bool prepareBakeOutput(double time, ViewIdx view, BakeOutputRun* run, std::string* error);
    /**
     * @brief Main thread, as the bake begins: takes the planes and the sessions run renders and
     * freezes, leaving out one a stroke is going into. With closeOpenSession the open session,
     * when it is taken, is closed, so that the next stroke starts another.
     **/
    void snapshotBakeOutput(BakeOutputRun* run, bool closeOpenSession);
    // Whether every session of run's snapshot is unchanged, live and still a session. Main thread.
    bool isBakeOutputSnapshotCurrent(const BakeOutputRun& run) const WARN_UNUSED_RETURN;
    /**
     * @brief On the baker: has the main thread take run's snapshot, and waits for it. False when
     * the node is gone or the bake is cancelled first.
     **/
    static bool awaitBakeOutputSnapshot(const std::weak_ptr<TexturePaintBase>& weak,
                                        const std::shared_ptr<BakeOutputRun>& run,
                                        const std::function<bool()>& cancelled) WARN_UNUSED_RETURN;
    bool runBakeOutput(BakeOutputRun& run, const BakeControl& control, std::string* error);
    /**
     * @brief Writes rgba to a temporary file beside path on the calling thread, then backs path up
     * and renames the temporary file over it on the USDTexturePaintFileQueue, waiting for that. The
     * temporary file is gone once the step ran, whether or not the write landed.
     **/
    static bool writeBakeTarget(const BakeOutputRun& run,
                                const std::string& path,
                                const std::shared_ptr<std::vector<float>>& rgba,
                                const BakeControl& control,
                                std::string* error);
    void applyBakeOutput(BakeOutputRun& run, BakeOutputState* state);

    bool runSessionBake(double time, ViewIdx view, const BakeControl& control, std::string* error);

    // Makes the strokes' lifetime knobs count when Animated and not otherwise, in the stroke tree.
    void syncStrokeLifetimes();
    struct SessionView {
        RotoLayerWPtr session;
        NodePtr node;
    };

    virtual void initializeKnobs() OVERRIDE FINAL;

    NodePtr findSessionView(const RotoLayer* session) const WARN_UNUSED_RETURN;

    // Creates session's view if it has none and brings it in step; *created tells which.
    NodePtr ensureSessionView(const RotoLayerPtr& session, bool* created);

    void syncSessionView(const RotoLayerPtr& session, const NodePtr& viewNode);

    NodePtr findThroughView(const RotoLayer* session, int inputNb) const WARN_UNUSED_RETURN;

    // How a paint-through input that reveals transparent black is named on the node, for Direct and Buffer sessions alike.
    static std::string throughWarningText(const NodePtr& input, const std::string& reason) WARN_UNUSED_RETURN;

    // Each session not frozen and the Bg input one of its Reveal or Clone strokes reads as its Source.
    std::set<std::pair<const RotoLayer*, int>> getPaintThroughReads() const WARN_UNUSED_RETURN;

    // Appends the warning each Buffer session's through view posted for its input, named by throughWarningText,
    // for the views a stroke still reads: a view nothing pulls never renders again to clear its message.
    void collectBufferThroughWarnings(std::vector<std::string>* warnings) const;

    void syncThroughView(const RotoLayerPtr& session, int inputNb, const NodePtr& viewNode);

    // Gives every session a paint-through view for each connected Bg input and drops the views
    // of inputs that are no longer connected or sessions that are gone. Returns whether any view
    // was created or removed. Main thread.
    bool reconcileThroughViews();

    // The plane strokes paint: the Layer knob's, or the colour plane when it selects none.
    ImageLayerDesc getPaintedPlane(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    bool sessionHasStrokes(const RotoLayerPtr& session) const WARN_UNUSED_RETURN;

    // Bake Output Path with [Project] expanded; false with *error set unless it is absolute.
    bool getBakeOutputPattern(std::string* pattern, std::string* error) const WARN_UNUSED_RETURN;

    // Whether a Bake Output is in effect, so the tiles start from its files.
    bool hasBakedOutput() const WARN_UNUSED_RETURN;

    // Whether the Bake Output in effect was baked in Paint Only.
    bool isBakedOutputPaintOnly() const WARN_UNUSED_RETURN;

    // False with *error set when a Bake Output is in effect that was baked in the other Output Mode.
    bool checkOutputModeMatchesBake(std::string* error) const WARN_UNUSED_RETURN;

    // Locks Output Mode while a Bake Output is in effect.
    void refreshOutputModeLock();

    // Connects the input cameraInput() names, when it is not the mesh input, to a through view's Camera input.
    void connectThroughViewCamera(const NodePtr& viewNode) const;

    /**
     * @brief The sessions a tile lays over its base, in order. With only, the sessions that are
     * not frozen are those of only alone. With stopAt, only the sessions before it in order, so
     * that a Direct session is painted over what lies under it. *narrowed tells whether that left
     * any out. getUncomposedSession(only) is never laid, nor counted as left out.
     **/
    std::vector<RotoLayerPtr> getLaidSessions(const std::vector<RotoLayerPtr>* only,
                                              bool* narrowed,
                                              const RotoLayer* stopAt = nullptr) const WARN_UNUSED_RETURN;

    // The open Buffer session the tiles leave out, unless only names it; null when there is none.
    RotoLayerPtr getUncomposedSession(const std::vector<RotoLayerPtr>* only) const WARN_UNUSED_RETURN;

    /**
     * @brief What the tiles of view are cached under; changes with anything they depend on. In
     * Animated mode the frame is in the tile's file name instead, so the key is that of every frame.
     * With only or stopAt, the key of tiles laying getLaidSessions(only, stopAt) alone, *narrowed
     * as it tells. The Bg inputs any session reads are in it, unless readsUnderStopAtOnly, which
     * keeps those the sessions under stopAt read alone, as a preparation saw them before the
     * session at stopAt was made.
     **/
    U64 getTileCacheKey(double time,
                        ViewIdx view,
                        const std::vector<RotoLayerPtr>* only = nullptr,
                        bool* narrowed = nullptr,
                        const RotoLayer* stopAt = nullptr,
                        bool readsUnderStopAtOnly = false) const WARN_UNUSED_RETURN;

    void scheduleCameraMenuRefresh();

    // Calls syncSessionViews() on the main thread, once for any number of calls before it runs.
    void scheduleSessionViewsSync();

    void applyPaintThroughCameraMenu(int inputNb,
                                     const std::shared_ptr<SceneMenuJob>& job);

    // The base bakes' records and paths, then Bake Output's, in the order the tiles are keyed by them.
    std::vector<KnobIPtr> getBakeKnobs() const WARN_UNUSED_RETURN;

    // Hashes the baked files' paths and modification stamps, read once per bake record and epoch.
    U64 getBakedFilesDigest() const WARN_UNUSED_RETURN;

    // Composes and writes planes of tile into paths, which are not cached. As ensureTiles().
    bool buildTiles(double time,
                    ViewIdx view,
                    int tile,
                    const std::list<ImageLayerDesc>& planes,
                    const std::vector<std::string>& paths,
                    std::string* note,
                    std::string* error,
                    const std::function<bool()>& cancelled,
                    const std::vector<RotoLayerPtr>* only,
                    const RotoLayer* stopAt);

    // Deletes the cached tiles no view, reader or build still uses. Without _tilesMutex held.
    void removeUnusedTiles(const std::string& directory);

    /**
     * @brief Bakes and caches planes of tile at time and view unless they are cached already;
     * *paths receives the file of each plane, in order, and *note the overlap warning of the
     * tile, empty when its meshes' UV layouts do not overlap. False with *error set on failure,
     * and with *error empty when the render was aborted.
     *
     * One tile is built once however many threads ask for it, the others waiting for it, while
     * different tiles build at once. When lease is set it receives what keeps *paths from being
     * deleted as stale; the files may be read until it is released. With only, the tiles lay
     * getLaidSessions(only, stopAt).
     **/
    bool ensureTiles(double time,
                     ViewIdx view,
                     int tile,
                     const std::list<ImageLayerDesc>& planes,
                     std::vector<std::string>* paths,
                     std::string* note,
                     std::string* error,
                     const std::function<bool()>& cancel = std::function<bool()>(),
                     std::shared_ptr<void>* lease = nullptr,
                     const std::vector<RotoLayerPtr>* only = nullptr,
                     const RotoLayer* stopAt = nullptr);

    /**
     * @brief Writes the texels the Direct session paints over the tiles under it
     * (getLaidSessions(only, nullptr, session)) in window of tile over rgba, unless rgba is null:
     * premultiplied RGBA, row-major and bottom-up with a stride of window.width(). On the baker,
     * the one writer of the session's texels, they are first brought up to date with its strokes
     * and published. Elsewhere the published texels are read: as they are while the session is
     * painted or while the baker catches up with an edit in an interactive render; other renders
     * wait a little for the baker, then paint the strokes apart, one render for all those waiting.
     * Any thread but the main one. *warnings, unless null, gets the paint-through warnings of the
     * texels read. False with *error set when they cannot be painted, false with *error empty
     * once cancelled.
     **/
    bool layDirectPaint(const RotoLayerPtr& session,
                        const std::vector<RotoLayerPtr>* only,
                        double time,
                        ViewIdx view,
                        int tile,
                        const RectI& window,
                        std::vector<float>* rgba,
                        const std::function<bool()>& cancelled,
                        std::string* error,
                        std::vector<std::string>* warnings = nullptr) WARN_UNUSED_RETURN;

    // The session's strokes in render order with their content hashes, and the hash of them all.
    U64 getDirectStrokes(const RotoLayerPtr& session,
                         std::vector<RotoDrawableItemPtr>* items,
                         std::vector<U64>* hashes) const;

    // What the texels of session at the texture time and view are kept under.
    U64 getDirectPaintKey(const RotoLayerPtr& session,
                          const std::vector<RotoLayerPtr>* only,
                          double textureTime,
                          ViewIdx view) const WARN_UNUSED_RETURN;

    // The texels kept for session at the texture time and view, made when there are none yet.
    std::shared_ptr<USDTexturePaintDirect> findDirectPaint(const RotoLayerPtr& session,
                                                           const std::vector<RotoLayerPtr>* only,
                                                           double time,
                                                           ViewIdx view);

    /**
     * @brief Brings direct up to date with the session's strokes and publishes its painted pages,
     * under direct's mutex, unless direct was published past unlessPast. With keepLive the last
     * stroke stays open, to be carried on from what it laid.
     **/
    bool paintDirect(USDTexturePaintDirect& direct,
                     const RotoLayerPtr& session,
                     const std::vector<RotoLayerPtr>* only,
                     bool keepLive,
                     const std::function<bool()>& cancelled,
                     const U64* unlessPast,
                     std::string* error,
                     bool holdPenUp = false);

    /**
     * @brief Opens what direct paints with: the meshes' index, the bases, the pages, then binds
     * session's camera and footprint to it. A null session opens it alone, for a session that has
     * none yet. False with *error empty when cancelled, leaving direct unprepared.
     **/
    bool prepareDirectPaint(USDTexturePaintDirect& direct,
                            const RotoLayerPtr& session,
                            const std::function<bool()>& cancelled,
                            std::string* error);

    /**
     * @brief Lays the strokes of direct's session not laid yet, under direct's mutex. With
     * holdPenUp, a frozen colour stroke's last paint stays on the GPU, and a download of it is
     * left on direct's syncs for the pen-up sync to land.
     **/
    bool reconcileDirectPaint(USDTexturePaintDirect& direct,
                              const RotoLayerPtr& session,
                              const std::vector<RotoLayerPtr>* only,
                              const std::vector<RotoDrawableItemPtr>& items,
                              const std::vector<U64>& hashes,
                              bool keepLive,
                              const std::function<bool()>& cancelled,
                              std::string* error,
                              bool holdPenUp = false);

    /**
     * @brief For a Reveal or Clone stroke of item whose Source is a paint-through input, the
     * sampler it reads, built at the frame its Time Offset gives and kept on direct, and the
     * transform it reads it through. Under direct's mutex. *warning names the camera path when the
     * input projects through a camera that does not resolve, which leaves the stroke reading
     * nothing, and is emptied otherwise. False with *error set when the input cannot be read,
     * false with *error empty once cancelled.
     **/
    bool setDirectPaintThrough(USDTexturePaintDirect& direct,
                               const RotoDrawableItem& item,
                               const std::function<bool()>& cancelled,
                               TexelSplat::Stroke* stroke,
                               std::string* warning,
                               std::string* error);

    /**
     * @brief The base a Clone stroke whose Source is the base reads when its Time Offset gives
     * frame: direct's own base at direct's time, else pages over the base built at frame, made on
     * first use and kept on direct under the shared texel budget. Under direct's mutex. Null with
     * *error set when the base cannot be made, null with *error empty once cancelled.
     **/
    TexelPages* getDirectFrameBase(USDTexturePaintDirect& direct,
                                   double frame,
                                   const std::function<bool()>& cancelled,
                                   std::string* error);

    // Has catchUpDirectPaint() run on the main thread, once for any number of calls before it. Any thread.
    void scheduleDirectCatchUp();

    // The first Direct session whose texels at the current frame are stale, or null. Main thread.
    RotoLayerPtr staleDirectSession(double* time) const WARN_UNUSED_RETURN;

    /**
     * @brief Requests a paint, as the pen does, of the first Direct session whose texels at the
     * current frame are stale, unless the pen or a request is painting; each landing schedules
     * the next. Main thread.
     **/
    void catchUpDirectPaint();

    // Queues the request requestDirectPaint() recorded on the baker. Main thread.
    void enqueueDirectPaint();

    /**
     * @brief Waits, at most a short poll, until a request made since asked, a final ask, a request
     * that closes the running paint, or a pen-up. The baker, in the in-stroke paint queued at stops.
     **/
    void waitForDirectAsk(quint64 asked, quint64 stops);

    // Wakes the in-stroke paint waiting in waitForDirectAsk() to look at the requests again, and
    // counts it as a bake again until it waits once more.
    void wakeDirectPaint();
    void pollPaintIdle();
    // Sets paintSynced once isPaintSynced(), polling until then. Main thread.
    void pollPaintSynced();
    // USDTexturePaintDirect::belowKey for a session at stopAt, or above every session with
    // aboveAllSessions(). Any thread.
    U64 getPreparedBelowKey(const RotoLayer* stopAt, double textureTime, ViewIdx view) const WARN_UNUSED_RETURN;
    // Sets paintPrepared once isPaintPrepared(), polling until then. Main thread.
    void pollPaintPrepared();
    // The prepare thread's loop, until a stop. The prepare thread.
    void runPaintPrepare();
    // Phase A, then B, of one request, as requestPaintPrepare() tells. The prepare thread.
    void preparePaint(const TexturePaintPrepareRequest& request, quint64 generation);
    /*
     * Lays the tiles under direct resident on its device, first come first, within the budget. The
     * prepare thread. Returns "resident" when every tile is, otherwise why the first one is not.
     */
    const char* prepareResidentTiles(const std::shared_ptr<USDTexturePaintDirect>& direct,
                                     const SceneRaster::ExplicitCamera& camera,
                                     const std::function<bool()>& stopped);
    /*
     * Stops the prepare thread and waits for it, dropping what it prepared. With close, requests
     * are refused until the node is activated again. Any thread.
     */
    void stopPaintPrepare(bool close);
    // Takes requests again after a closing stop. Main thread.
    void reopenPaintPrepare();
    /**
     * @brief Waits, polling aborted, until the pen-up syncs owed or running have landed, so that
     * what reads the pages or the stored textures finds every landed stroke there. False when
     * aborted. Returns at once on the main thread, which never waits on the GPU.
     **/
    bool awaitPaintSync(const std::function<bool()>& aborted) const WARN_UNUSED_RETURN;
    /**
     * @brief Queues a job that lands direct's pen-up syncs, publishes the pages they complete and
     * rewrites the stored textures from them, frozen or, once commitStroke() thaws them, pinned.
     * The node's one sync thread runs its jobs in order, and ends at the next stop. None is queued
     * when a stop came after stops was read from _penUpSyncs. The node joins its sync thread once a
     * stop ended it, at a blocking quitBackgroundWork() and when it is destroyed. The baker.
     **/
    void startPenUpSync(const std::shared_ptr<USDTexturePaintDirect>& direct, quint64 stops);
    // After a pen-up sync landed: whether the pages lost the paint, and whether every rewrite of the
    // stored textures was whole. Main thread.
    void landedPenUpSync(bool lost, bool whole);
    // Sets paintIdle now when nothing is left, without waiting for the poll. Main thread.
    void settlePaintIdle();
    // The catch-up scheduleDirectCatchUp() posted, now rather than when it is delivered. Main thread.
    void runPostedDirectCatchUp();
    // isPaintIdle() but for a frozen stroke. Main thread.
    bool isPaintWorkIdle() const WARN_UNUSED_RETURN;
    /**
     * @brief Rewrites the textures freezeStroke() holds where direct's publishes changed since the
     * last rewrite, or since the freeze, handing the texels to the viewports showing them. With
     * final, the stroke's paint is in the pages: it also rewrites every page the GPU handed the
     * viewports since the freeze, so that the textures hold what the node renders. The baker.
     **/
    void rewriteFrozenTextures(USDTexturePaintDirect& direct, bool final);
    /**
     * @brief A digest of what the node's hash folds but its strokes and the counters their
     * landing bumps: its other knobs, its inputs and the project. False when a knob has an
     * expression, which can read what this does not see.
     **/
    typedef std::vector<std::pair<std::string, U64>> NonPaintParts;
    bool getNonPaintDigest(U64* digest, NonPaintParts* parts = nullptr) const WARN_UNUSED_RETURN;
    // nonPaint with the strokes, which getLiveTextureAddress() holds to.
    U64 getLiveTextureGuard(U64 nonPaint) const WARN_UNUSED_RETURN;
    void forgetLiveTextureAddress();
    /**
     * @brief What each frame from firstFrame to lastFrame draws, given nonPaint, as frames are
     * floored and clamped into the range: equal keys render the same image. Null when the frames
     * differ by more than which strokes they draw. MT-safe.
     **/
    std::shared_ptr<const std::vector<U64>> getFrameKeys(double firstFrame, double lastFrame, U64 nonPaint) const WARN_UNUSED_RETURN;
    std::shared_ptr<const std::vector<U64>> computeFrameKeys(double firstFrame, double lastFrame, U64 nonPaint) const WARN_UNUSED_RETURN;
    // Freezes the node by the version of the current frame. False when it has no frame versions.
    bool freezeFrameVersion(const Node* node);
    /**
     * @brief Ends a freezeFrameVersion(). With newKeys, the keys after a stroke written in full,
     * the frozen frame's new key takes the texture; else the old key gives it up. False when no
     * freeze was by frame version. *version is the texture's.
     **/
    bool settleFrameFreeze(const std::shared_ptr<const std::vector<U64>>& newKeys, U64* version);
    // Gives up version for every frame key showing it: its texture lacks what they draw.
    void retireFrameVersionLocked(U64 version);
    // Gives up every version a stroke committed in place left to new frame keys.
    void forgetFrameAdoptions();
    // Drops the paint-through inputs and samplers of every texel set of session. The baker.
    void dropDirectPaintThrough(const RotoLayerPtr& session);
    // Lands the paint now when final, else once 100 ms passed since the last landing. Main thread.
    void landDirectPaint(bool final);

    // The preview view of input inputNb, created when it has none, which only the main thread may do.
    NodePtr paintThroughPreviewNode(const void* owner, int inputNb);

    // Views are looked up from render threads while the main thread creates them.
    mutable std::mutex _viewsMutex;
    std::map<const RotoLayer*, SessionView> _views;
    std::map<std::pair<const RotoLayer*, int>, SessionView> _throughViews;
    // The preview-only views of renderPaintThroughPreview(), by owner and input.
    std::map<std::pair<const void*, int>, NodePtr> _previewViews;

    struct TileBuild {
        U64 key = 0;
        bool done = false;
        bool ok = false;
        std::string error;
    };

    // Guards the tile builds, readers and live keys below, never held across a build.
    std::mutex _tilesMutex;
    std::condition_variable _tileBuilt;
    // The tile builds running, by the key, frame and tile they write.
    std::map<std::string, std::shared_ptr<TileBuild>> _tileBuilds;
    // How many ensureTiles() leases hold the files of each key.
    std::map<U64, int> _tileReaders;
    // The keys whose files removeUnusedTiles() is deleting.
    std::set<U64> _pruningKeys;
    // The key each view last asked for, so that one view's tiles do not evict another's.
    std::map<int, U64> _liveTileKeys;
    // Bumped by undo, redo and a Bake Output that is rolled back, so that no tile composed before
    // over the files they changed is used again. Shared with the rollback of a Bake Output whose
    // completion was dropped, which must not keep the node alive.
    const std::shared_ptr<std::atomic<std::uint64_t>> _tileEpoch;
    mutable std::mutex _tileDirectoryMutex;
    // The directory getTileDirectory() names, held until the node's cache id or the project's
    // saved state changes, and deleted with the node unless others can reuse it.
    mutable std::shared_ptr<USDTexturePaintCache::TileDirectoryClaim> _tileClaim;
    mutable std::string _tileClaimId;
    mutable bool _tileClaimSaved = false;
    // The cache id and saved state no directory could be claimed for, and when to try again, so
    // that every tile read does not.
    mutable bool _tileClaimFailed = false;
    mutable std::string _tileClaimFailedId;
    mutable bool _tileClaimFailedSaved = false;
    mutable std::chrono::steady_clock::time_point _tileClaimRetry;
    mutable std::mutex _stampsMutex;
    mutable bool _stampsValid = false;
    mutable U64 _stampsSignature = 0;
    mutable U64 _stampsDigest = 0;
    // getCoveredTiles() by what decides them, most recent last.
    mutable std::mutex _coveredTilesMutex;
    std::list<std::pair<U64, std::set<int>>> _coveredTiles;

    KnobChoiceWPtr _tileResolution;
    KnobChoiceWPtr _bufferResolution;
    KnobChoiceWPtr _textureMode;
    KnobChoiceWPtr _footprint;
    KnobChoiceWPtr _paintModel;
    KnobOutputFileWPtr _bakeOutputPath;
    KnobButtonWPtr _bakeOutput;
    // What the last Bake Output wrote, saved with the project, so the tiles keep starting from
    // those files and their cache key changes with each bake.
    KnobStringWPtr _bakedOutput;
    // Set to the baker's generation as each bake lands, so that the node's hash changes and the output refreshes.
    KnobIntWPtr _bakeGeneration;
    KnobBoolWPtr _paintIdle;
    bool _paintIdlePollQueued = false;
    // The baker's completions of this node's bakes running now, which the baker still counts as baking.
    std::atomic<int> _bakeCompletions { 0 };
    KnobBoolWPtr _paintSynced;
    bool _paintSyncedPollQueued = false;
    KnobBoolWPtr _paintPrepared;
    bool _paintPreparedPollQueued = false;
    const std::unique_ptr<TexturePaintPrepare> _prepare;
    // Shared with the pen-up sync jobs and the bakes painting a pen-up.
    const std::shared_ptr<TexturePaintPenUpSyncs> _penUpSyncs;
    // The stroke commits when memory was last trimmed. Main thread.
    quint64 _trimmedCommits = 0;
    // A trim waits on a timer for the paint to stay idle. Main thread.
    bool _trimQueued = false;
    KnobIntWPtr _outputTile;
    KnobChoiceWPtr _outputMode;
    PaintThrough::Knobs _paintThrough[kMaxPaintThroughInputs];
    KnobDoubleWPtr _previewOpacity;
    SceneMenuRefresh _cameraMenuRefresh[kMaxPaintThroughInputs];
    std::atomic<bool> _cameraMenuRefreshPending;
    std::atomic<bool> _viewsSyncPending;
    RotoPaintInteractPtr _paintInteract;
    std::unique_ptr<USDTexturePaintInteract> _viewInteract;
    std::atomic<int> _sessionRenders;
    std::unique_ptr<USDTexturePaintBaker> _baker;
    // This node's identity as the owner of USDTexturePaintFileQueue claims.
    const std::uint64_t _bakeOwnerId;
    // Bake Outputs, and their undos and redos, queued, running or landing, whose files are not
    // yet owned by an undo step or put back.
    const std::shared_ptr<std::atomic<int>> _pendingBakeOutputs;
    std::function<void(const UndoCommandPtr&)> _undoSinkForTesting;
    mutable std::mutex _directPaintHookMutex;
    std::function<bool(std::string*)> _directPaintHookForTesting;
    // quitBackgroundWork clears this from a destroyNode watcher thread, and a queued
    // clear could outlive the node, so the map is guarded rather than main-thread only.
    // Render threads read it while the main thread sets it.
    mutable std::mutex _openSessionMutex;
    RotoLayerWPtr _openSession;
    mutable std::mutex _pendingSessionBakesMutex;
    // Session bakes queued and not landed, by session.
    std::map<const RotoLayer*, int> _pendingSessionBakes;
    // Last, so that the tile leases the Direct paints hold are released before the maps above go.
    mutable std::mutex _directMutex;
    // The Direct sessions' painted texels, most recently used first.
    std::list<std::shared_ptr<USDTexturePaintDirect>> _directPaints;
    // What a preparation opened for a session not made yet, which the next one on top takes when the
    // tiles under it are the same.
    std::shared_ptr<USDTexturePaintDirect> _preparedDirect;
    // The pen strokes of each item counted in the paint phase stats, by every Direct paint of the node.
    std::shared_ptr<TexturePaintDirectStrokeCounts> _directStrokeCounts;
    std::atomic<quint64> _directReplays { 0 };
    std::atomic<quint64> _directDeviceUndos { 0 };
    std::atomic<quint64> _directPrivateReplays { 0 };
    std::atomic<quint64> _directLiveRestarts { 0 };
    std::atomic<quint64> _directDabsLaid { 0 };
    std::atomic<quint64> _renderCalls { 0 };
    std::atomic<quint64> _tileBuildCalls { 0 };
    // The baker's thread, the one writer of the Direct sessions' texels; set before its first bake.
    std::atomic<const QThread*> _bakerThread { nullptr };
    // The Direct session requestDirectPaint() is painting, whose published texels renders take as they are.
    std::atomic<const RotoLayer*> _directPainting { nullptr };
    std::atomic<bool> _directCatchUpPosted { false };
    std::atomic<bool> _directCatchUpEnabled { true };
    // Bumped by every edit or frame change that schedules a catch-up.
    std::atomic<quint64> _directEdits { 0 };
    // _directEdits when the queued paint, or the first of the paints that followed it, was requested.
    quint64 _directEditsAtQueue = 0;
    // Bumped by quitBackgroundWork(), which drops a queued paint and its completion.
    std::atomic<quint64> _directStops { 0 };
    // What requestDirectPaint() recorded for the baker to take, and the hand-off's state. Main thread.
    quint64 _directQueuedStops = 0;
    RotoLayerWPtr _directSession;
    double _directTime = 0.;
    int _directView = 0;
    bool _directDirty = false;
    bool _directFinal = false;
    // The closed session whose paint-through inputs the next paint drops once it settles.
    RotoLayerWPtr _directRelease;
    bool _directQueued = false;
    // The session, texture time and view the queued paint paints. Main thread.
    const RotoLayer* _directQueuedSession = nullptr;
    double _directQueuedTime = 0.;
    int _directQueuedView = 0;
    /*
     * A frozen stroke's in-stroke requests, DirectPaintWake::asks, the running paint may take up
     * itself, painting again on the baker's thread rather than waiting for its completion to reach
     * the main thread; any other request closes that until the next paint is queued, and is left to
     * the completion.
     */
    std::atomic<bool> _directRepaintClosed { false };
    // The stroke's final request, which the running in-stroke paint takes up as it would a repaint.
    std::atomic<bool> _directFinalAsk { false };
    /*
     * While the pen is down, the in-stroke paint waits here for the next request rather than
     * returning: its completion runs on the main thread, which can be held up to a frame in its
     * present, and only that completion would queue the next paint.
     */
    struct DirectPaintWake {
        std::mutex mutex;
        std::condition_variable changed;
        std::atomic<quint64> asks { 0 };
        /*
         * One more than the stops the in-stroke paint waiting for the pen was queued at, zero when
         * none waits: a held pen is not a bake, while a move it has not painted yet is. Set by the
         * paint and cleared by a wake, both under mutex, so that a move's request is never hidden.
         */
        std::atomic<quint64> awaitingPen { 0 };
        // Between the pen's first request of a stroke and its final one.
        std::atomic<bool> penDown { false };
        // _frozenNode while _strokeFrozen, else null.
        std::atomic<const Node*> frozenNode { nullptr };

        void wake();
    };
    /*
     * Owned apart from the node because the live feed's drain wakes the paint from the feed's
     * thread, and holding the node there could make that thread the one that destroys it.
     */
    const std::shared_ptr<DirectPaintWake> _directWake = std::make_shared<DirectPaintWake>();
    // Whether the queued paint is a final one; the final requests made, and how many were made when
    // the last was asked of the running paint. Main thread.
    bool _directQueuedFinal = false;
    quint64 _directFinalRequests = 0;
    quint64 _directFinalAskedAt = 0;
    // A pen-down that the next queued paint is the first paint of. Main thread.
    bool _directFirstPending = false;
    bool _directLandQueued = false;
    std::chrono::steady_clock::time_point _directLanded;
    // Between freezeStroke() and its commit, the node the store holds frozen, which the
    // destructor thaws when quitBackgroundWork() did not.
    std::atomic<bool> _strokeFrozen { false };
    std::atomic<const Node*> _frozenNode { nullptr };
    // The store's generation of that freeze, which the rewrites of its stroke name.
    std::atomic<U64> _frozenGeneration { 0 };
    // Bumped by each freezeStroke(), so that a Direct paint knows where its rewrites start.
    std::atomic<quint64> _strokeFreezes { 0 };
    // Bumped by each commit, in the node's hash.
    std::atomic<quint64> _strokeCommits { 0 };
    // A frozen stroke painted what the viewports' textures were not rewritten with: a plane other
    // than colour.
    std::atomic<bool> _strokeUnpatched { false };
    // The freeze is onCurveItemsAboutToChange()'s, not a pen's. Main thread.
    bool _strokeFrozenByEdit = false;
    // getNonPaintDigest() when the stroke was frozen; main thread.
    bool _frozenNonPaintValid = false;
    U64 _frozenNonPaint = 0;
    NonPaintParts _frozenNonPaintParts;
    // The address a stroke committed in place left, 0 for none, and getLiveTextureGuard() then.
    mutable std::mutex _liveAddressMutex;
    mutable U64 _liveAddress = 0;
    mutable U64 _liveAddressGuard = 0;
    // What the guard was made of, to tell which half of it a drop of the address follows.
    mutable U64 _liveAddressNonPaint = 0;
    mutable NonPaintParts _liveAddressParts;
    // The frame keys of the last getFrameKeys() and what they were computed for.
    struct FrameKeyMemo {
        U64 nonPaint = 0;
        U64 strokes = 0;
        double firstFrame = 0.;
        double lastFrame = 0.;
        std::shared_ptr<const std::vector<U64>> keys;
        bool valid = false;
    };
    struct FrameFreeze {
        bool active = false;
        double firstFrame = 0.;
        double lastFrame = 0.;
        std::size_t index = 0;
        double frame = 0.;
        U64 key = 0;
        U64 version = 0;
        std::shared_ptr<const std::vector<U64>> versions;
    };
    mutable std::mutex _frameKeysMutex;
    mutable FrameKeyMemo _frameKeyMemo;
    // Under _frameKeysMutex. A key not in _frameAliases is its own version. A key's texture that a
    // frozen stroke painted moves to the frame's new key, and the old key takes a version never
    // stored, so that a texture is always the image of at most one key.
    std::map<U64, U64> _frameAliases;
    std::set<U64> _adoptedFrameVersions;
    FrameFreeze _frameFreeze;
    // The versions resolved from _frameAliases for memoKeys; dropped when an alias changes.
    mutable std::shared_ptr<const std::vector<U64>> _frameVersionsMemoKeys;
    mutable std::shared_ptr<const std::vector<U64>> _frameVersionsMemo;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_TexturePaintBase_h
