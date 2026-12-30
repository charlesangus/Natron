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

#ifndef Engine_Nodes_Loop_LoopEnd_h
#define Engine_Nodes_Loop_LoopEnd_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <QtCore/QMutex>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Filter/MapInput.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Loop/LoopFold.h"
#include "Engine/Nodes/Loop/LoopFrameCache.h"
#include "Engine/Nodes/Loop/LoopMapBlend.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RectD.h"
#include "Engine/RenderContext.h"

#define PLUGINID_NATRON_LOOPEND "LoopEnd"
#define PLUGIN_MAJOR_NATRON_LOOPEND 1

#define kLoopEndParamName "name"
#define kLoopEndParamIterations "iterations"
#define kLoopEndParamStart "start"
#define kLoopEndParamStep "step"
#define kLoopEndParamMode "mode"
#define kLoopEndParamModeAccumulate "accumulate"
#define kLoopEndParamModeFeedback "feedback"
#define kLoopEndParamModeMapBlend "mapBlend"
#define kLoopEndParamInterpolation "interpolation"
#define kLoopEndParamInterpolationLinear "linear"
#define kLoopEndParamInterpolationCubic "cubic"
#define kLoopEndParamInterpolationNearest "nearest"
#define kLoopEndParamLevelSpacing "levelSpacing"
#define kLoopEndParamSinglePass "singlePass"
#define kLoopEndParamSinglePassIteration "singlePassIteration"
#define kLoopEndParamIterateOver "iterateOver"
#define kLoopEndParamIterateOverCount "count"
#define kLoopEndParamIterateOverFrames "frames"
#define kLoopEndParamFramesBefore "framesBefore"
#define kLoopEndParamFramesAfter "framesAfter"
#define kLoopEndParamFrameStep "frameStep"
#define kLoopEndParamStopCondition "stopCondition"
#define kLoopEndParamOperation "operation"
#define kLoopEndParamOperationMean "mean"
#define kLoopEndParamOperationSum "sum"
#define kLoopEndParamOperationMin "min"
#define kLoopEndParamOperationMax "max"
#define kLoopEndParamOperationOver "over"
#define kLoopEndParamOperationUnder "under"
#define kLoopEndParamReverseOrder "reverseOrder"
#define kLoopEndParamMaxIterations "maxIterations"
#define kLoopEndParamDrivenKnobs kLoopBlockParamDrivenKnobs
#define kLoopEndParamCrossFrame "crossFrame"
#define kLoopEndParamStartFrame "startFrame"
#define kLoopEndParamSubframes "subframes"
#define kLoopEndParamCacheFile "cacheFile"
#define kLoopEndParamBakeEnd "bakeEnd"
#define kLoopEndParamBake "bake"
#define kLoopEndParamLoadFromCache "loadFromCache"
#define kLoopEndParamClearCache "clearCache"
#define kLoopEndParamPassThroughBegins "feedbackLoopBegins"

#define kLoopEndDefaultMaxIterations 1024
#define kLoopEndMinFrameStep 0.001
#define kLoopEndFrameSnap 1e-6

#define kLoopEndInputSource 0
#define kLoopEndInputMap 1

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kLoopEndInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindImage },
    kMapInputSpec,
};

/**
 * @brief Ends a loop body: renders its input once per iteration, each under a render context
 * holding that iteration's loop variables, and folds the iterations together. The body starts at
 * the LoopBegins found walking up from its input: one or several, each paired with this LoopEnd
 * alone. The loop's name is this node's. Nodes of the body that read no loop variable keep their
 * context key and render once.
 *
 * On the task-graph scheduler the fold is a chain of tasks of this node, one per iteration, each
 * under its own value of the fold step variable: step k folds iteration k into step k - 1's
 * output, so the iterations render ahead as far as the bytes budget allows while only the ones
 * not yet folded stay resident. The output under no fold step is the last step.
 **/
class LoopEnd
    : public NativeEffectBase,
      public LoopBlockEnd {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new LoopEnd(node);
    }

    explicit LoopEnd(NodePtr node);

    virtual ~LoopEnd();

    static bool isLoopEnd(const NodePtr& node) WARN_UNUSED_RETURN;

    /**
     * @brief Whether any LoopEnd exists in the process.
     **/
    static bool anyExists() WARN_UNUSED_RETURN;

    /**
     * @brief Whether any LoopEnd in the process is in Feedback mode or Cross Frame.
     **/
    static bool anyFeedbackExists() WARN_UNUSED_RETURN;

    /**
     * @brief Drops every pairing of LoopBegins and LoopEnds found so far. Call whenever a node's
     * inputs, outputs, group wiring, activation or script name change.
     **/
    static void onGraphChanged();

    /**
     * @brief Moves on every onGraphChanged(), so that a walk of the graph found under one value is
     * still current while the value has not moved.
     **/
    static U64 getGraphGeneration() WARN_UNUSED_RETURN;

    /**
     * @brief The LoopEnd that pairs with begin when it is in Feedback mode and begin feeds back,
     * else null.
     **/
    static std::shared_ptr<LoopEnd> feedbackEndOf(const NodePtr& begin) WARN_UNUSED_RETURN;

    /**
     * @brief The LoopEnd that pairs with begin when Cross Frame is on and begin feeds back, else
     * null.
     **/
    static std::shared_ptr<LoopEnd> crossFrameEndOf(const NodePtr& begin) WARN_UNUSED_RETURN;

    /**
     * @brief The LoopEnd that pairs with begin when it is in Feedback mode or Cross Frame is on
     * and begin feeds back: when begin may output something other than its input. Else null.
     **/
    static std::shared_ptr<LoopEnd> chainingEndOf(const NodePtr& begin) WARN_UNUSED_RETURN;

    /**
     * @brief The LoopEnd paired with begin, whatever its mode.
     **/
    static std::shared_ptr<LoopEnd> pairedEndOf(const NodePtr& begin) WARN_UNUSED_RETURN;

    /**
     * @brief Shows or hides, on the LoopEnds whose loops render node, the knobs that depend on
     * how many LoopBegins open the loop, once the main thread's event loop runs. Call on the main
     * thread after node's inputs change.
     **/
    static void refreshLoopsOf(const NodePtr& node);

    /**
     * @brief Keeps begin's choice on its LoopEnd's Feedback Loop Begins across a rename from
     * oldName to its current script name.
     **/
    static void onLoopBeginRenamed(const NodePtr& begin,
                                   const std::string& oldName);

    /**
     * @brief Finds the LoopBegins that feed back in the Feedback and Cross Frame loops whose
     * iterations render a node, for many nodes of a graph that does not change meanwhile: the
     * walks down to the LoopEnds are shared between the nodes asked about.
     **/
    class FeedbackBeginsLookup {
    public:
        /**
         * @brief Appends the LoopBegins that feed back in the Feedback and Cross Frame loops whose
         * iterations render node.
         **/
        void appendFeedbackBeginsOf(const NodePtr& node,
                                    std::vector<NodePtr>* begins);

    private:
        // A node, its depth and whether it is a LoopEnd reached aside, and for a node that
        // getInput() resolves through, the node that entered it.
        typedef std::tuple<const Node*, int, const Node*> Step;

        struct StepHash {
            std::size_t operator()(const Step& step) const;
        };

        // The LoopEnds the walk down from node, entering it at depth from the node from, pairs with.
        const std::vector<NodePtr>& pairedEndsAt(const NodePtr& node,
                                                 int depth,
                                                 const NodePtr& from);

        std::unordered_map<Step, std::vector<NodePtr>, StepHash> _pairedEnds;
        std::unordered_map<const Node*, std::vector<NodePtr>> _feedbackBegins;
    };

    /**
     * @brief What the LoopBegin outputs under a Feedback iteration after the first: tail, the
     * node feeding this LoopEnd, under context at time.
     **/
    struct FeedbackStep {
        NodePtr tail;
        RenderContextPtr context;
        double time = 0.;
        // The iteration context sets, of count.
        int iteration = 0;
        int count = 0;
    };

    /**
     * @brief The step before the Feedback iteration context sets, for the LoopBegin rendering
     * at time under it. False under the first iteration, outside the loop, or when the loop is
     * not in Feedback mode.
     **/
    bool feedbackStepBefore(const RenderContextPtr& context,
                            double time,
                            FeedbackStep* previous) const WARN_UNUSED_RETURN;

    /**
     * @brief Appends the knobs that decide which iterations the loop runs.
     **/
    void appendFeedbackKnobsHash(ContentHasher& h) const;

    /**
     * @brief What a Cross Frame LoopBegin outputs: this loop's output at frame, under base.
     **/
    struct CrossFrameStep {
        // The context the loop renders under, without its own variables or a fold step,
        // restricted to what this node reads.
        RenderContextPtr base;
        int frame = 0;
        // The loop renders a whole frame: inside it, only the frame before is ever available.
        bool driven = false;
    };

    /**
     * @brief The frame of this loop's output the LoopBegin rendering at time under context outputs
     * under Cross Frame: the frame before the one the loop renders, ceil(f) - 1 at a fractional
     * frame f. False when the loop renders at Start Frame or before it, when context is outside the
     * loop, under a Feedback iteration after the first, or when Cross Frame is off.
     **/
    bool crossFrameStepBefore(const RenderContextPtr& context,
                              double time,
                              CrossFrameStep* previous) const WARN_UNUSED_RETURN;

    /**
     * @brief Appends the knobs, besides those appendFeedbackKnobsHash() appends, that the output
     * at one frame folds into the next under Cross Frame.
     **/
    void appendCrossFrameKnobsHash(ContentHasher& h) const;

    /**
     * @brief The loop's output at frame under base, Cross Frame: from the frame cache, else the
     * frames after the latest one cached (Start Frame when none is) rendered in order up to it,
     * each over the whole of its region of definition and stored. One render drives a simulation
     * at a time; the others wait for it. Fails at a frame before Start Frame. With Load From
     * Cache on, a baked frame is read first, and the frames past the bake follow from the last
     * one baked. fromDrivenFrame is set by a LoopBegin inside a whole frame of the loop: asking
     * there for a frame other than the one before, which the render driving the simulation has
     * not stored, fails at once with an error on this node, as waiting for it would never end.
     **/
    EffectInstance::RenderRoIRetCode crossFrameImage(const EffectInstance* consumer,
                                                     const RenderContextPtr& base,
                                                     int frame,
                                                     ViewIdx view,
                                                     const RenderScale& scale,
                                                     bool byPassCache,
                                                     ImagePtr* image,
                                                     bool fromDrivenFrame = false) WARN_UNUSED_RETURN;

    /**
     * @brief The region of definition of the loop's output at frame under base, Cross Frame: the
     * window crossFrameImage() stores. The regions of the frames before it are asked from the
     * earliest not known yet up, so each ask goes one body deep.
     **/
    StatusEnum crossFrameRegion(const RenderContextPtr& base,
                                int frame,
                                const RenderScale& scale,
                                ViewIdx view,
                                RectD* rod) WARN_UNUSED_RETURN;

    /**
     * @brief The frames Cross Frame has rendered.
     **/
    LoopFrameCache* crossFrameCache() const WARN_UNUSED_RETURN;

    /**
     * @brief The hash of the simulation: the loop's input and its knobs, without Cache File, Bake
     * End, Load From Cache or the buttons. Baked frames carry it.
     **/
    U64 simulationHash() const WARN_UNUSED_RETURN;

    /**
     * @brief The file Cache File names for frame; empty when Cache File is.
     **/
    std::string bakedFramePath(int frame) const WARN_UNUSED_RETURN;

    /**
     * @brief Renders Start Frame to Bake End in order on the calling thread and writes each frame
     * to Cache File, with progress, which cancels it. progressStarted: the caller started the
     * progress; it is ended either way. False with error on failure, cancellation or a bake
     * running already; the frames written so far stay.
     **/
    bool bakeFrames(bool progressStarted,
                    std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief What Bake does: bakeFrames() on a thread of its own. False when a bake is running.
     **/
    bool startBake();

    void cancelBake();

    /**
     * @brief Waits for the bake startBake() started, if any.
     **/
    void waitForBake();

    /**
     * @brief Cancels a running bake and, blocking, waits for the thread startBake() started.
     **/
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

    bool isBaking() const WARN_UNUSED_RETURN;

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    /**
     * @brief Under Cross Frame, whether Load From Cache is on and, when it is, the generation of
     * the latest bake: what this node's hash and its LoopBegins' fold in, so images cached from
     * other files or the other source are not reused.
     **/
    void appendBakeHash(ContentHasher& h) const;

    /**
     * @brief True inside a task of the task-graph scheduler, whose frame store chains the
     * Feedback iterations; elsewhere feedbackImage() does.
     **/
    static bool feedbackUsesFrameStore() WARN_UNUSED_RETURN;

    /**
     * @brief The tail's output at step, the Feedback chain's store for a scheduler without a frame
     * store: the iterations up to step.iteration not rendered yet in the render consumer belongs
     * to are rendered in order, each at the region the request pass planned for it, each once per
     * render, and only the last one rendered is kept, until the render ends. image is null where
     * the tail is empty. With wholeRegion, each iteration is rendered over its whole region of
     * definition instead, and the chain is let go once driven.
     **/
    EffectInstance::RenderRoIRetCode feedbackImage(const EffectInstance* consumer,
                                                   const FeedbackStep& step,
                                                   ViewIdx view,
                                                   const RenderScale& scale,
                                                   bool byPassCache,
                                                   ImagePtr* image,
                                                   bool wholeRegion = false) WARN_UNUSED_RETURN;

    /**
     * @brief The loop variables of iteration k of count, as LoopEnd sets them under loop.* and
     * loops.<loopName>.*.
     **/
    static RenderContextPtr iterationContext(const RenderContextPtr& base,
                                             const std::string& loopName,
                                             int k,
                                             int count,
                                             int start,
                                             int step,
                                             double frame) WARN_UNUSED_RETURN;

    /**
     * @brief The LoopEnds whose iterations render node: the ones its outputs reach without
     * passing a nested loop, nearest first, then those enclosing them in turn. Empty outside any
     * loop.
     **/
    static std::vector<NodePtr> enclosingLoopEnds(const NodePtr& node) WARN_UNUSED_RETURN;

    /**
     * @brief The nodes of this node's group whose iterations this loop renders, nested loops'
     * included.
     **/
    std::vector<NodePtr> bodyNodes() const WARN_UNUSED_RETURN;

    /**
     * @brief The name of the loop, empty when it has no valid LoopBegin.
     **/
    std::string getLoopName() const WARN_UNUSED_RETURN;

    /**
     * @brief Why the Name knob cannot be used, or empty when it can: it must be an identifier,
     * and no other LoopEnd of the same group may have it.
     **/
    std::string getLoopNameError() const WARN_UNUSED_RETURN;

    /**
     * @brief The LoopBegins this node pairs with, by script name; empty when the loop is invalid.
     **/
    std::vector<NodePtr> getLoopBegins() const WARN_UNUSED_RETURN;

    /**
     * @brief The LoopBegins that output the iteration before under Feedback, by script name;
     * empty when the loop is invalid or not in Feedback mode.
     **/
    std::vector<NodePtr> getFeedbackBegins() const WARN_UNUSED_RETURN;

    /**
     * @brief The LoopBegins that output something other than their input, the iteration before
     * under Feedback or the frame before under Cross Frame, by script name; empty when the loop is
     * invalid or neither in Feedback mode nor Cross Frame.
     **/
    std::vector<NodePtr> getChainingBegins() const WARN_UNUSED_RETURN;

    /**
     * @brief Whether begin outputs the iteration before when this LoopEnd is in Feedback mode,
     * and the frame before under Cross Frame, whatever the mode. Every LoopBegin does unless it
     * is set to pass its input through.
     **/
    bool feedsBack(const NodePtr& begin) const WARN_UNUSED_RETURN;

    /**
     * @brief Sets whether begin feeds back, through the Feedback Loop Begins knob.
     **/
    void setFeedsBack(const NodePtr& begin,
                      bool feedsBack);

    /**
     * @brief The script names the Feedback Loop Begins knob lists as passing their input through.
     **/
    std::vector<std::string> getPassThroughBeginNames() const WARN_UNUSED_RETURN;

    /**
     * @brief Sets the script names the Feedback Loop Begins knob lists as passing their input
     * through, which may name LoopBegins not wired into the loop now.
     **/
    void setPassThroughBeginNames(const std::vector<std::string>& names);

    /**
     * @brief The Feedback Loop Begins knob's value listing names: sorted, one per line.
     **/
    static std::string encodePassThroughBeginNames(std::vector<std::string> names) WARN_UNUSED_RETURN;

    /**
     * @brief base with the loop variables of the iteration the loop previews at time: Single
     * Pass Iteration, clamped to the loop's iterations. base when the loop has no iteration.
     **/
    RenderContextPtr previewContext(const RenderContextPtr& base,
                                    double time) const WARN_UNUSED_RETURN;

    /**
     * @brief The context node's knobs are previewed under at time: the preview iteration of every
     * loop enclosing it, outermost first. Null outside any loop.
     **/
    static RenderContextPtr previewContextOf(const NodePtr& node,
                                             double time) WARN_UNUSED_RETURN;

    /** @brief The loop.* variables each iteration sets, and loops.<name>.* the same. */
    static const std::vector<std::string>& loopVariables() WARN_UNUSED_RETURN;

    virtual std::string getBlockLoopName() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<NodePtr> getBlockBegins() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual KnobStringPtr getBlockNameKnob() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<std::string>& getBlockVariables() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual RenderContextPtr getBlockPreviewContext(const RenderContextPtr& base,
                                                    double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    struct Resolved {
        std::vector<NodePtr> begins;
        std::string loopName;
        // The iterations the loop defines; loop.count and loop.t are relative to it.
        int count = 0;
        int start = 0;
        int step = 1;
        bool frames = false;
        // Iterate Over Frames: iteration k renders the body at the frame plus frameFirst + k *
        // frameStep, the last at the frame plus frameLast.
        double frameFirst = 0.;
        double frameLast = 0.;
        double frameStep = 1.;
        // Iterate Over Frames with a fractional distance or step: the iterations are apart by
        // fractions of a frame, which do not subtract exactly.
        bool fractionalFrames = false;
        // Iterate Over Count under Cross Frame with Subframes on: the iterations of frame f render
        // the body at f - 1 + (k + 1) / count, spread over the interval from the frame before.
        bool subframes = false;
        bool feedback = false;
        // Map Blend: every iteration is rendered where the Map reads it, Single Pass and the stop
        // condition set aside.
        bool mapBlend = false;
        // The iteration Single Pass outputs, or -1.
        int singlePass = -1;
        // How many iterations are folded: count, fewer when the stop condition ended the loop
        // early, or 1 for Single Pass. Under feedback, the last iteration rendered is folded - 1,
        // or singlePass.
        int folded = 0;
        MessageTypeEnum messageType = eMessageTypeError;
        // Empty when the loop can render.
        std::string message;
        // Why the stop condition failed; the iterations before it still render.
        std::string stopError;
        // Shown when there is neither message nor stop error: the loop renders regardless.
        std::string warning;

        /**
         * @brief How far from the frame the loop renders iteration k renders the body.
         **/
        double offset(int k) const WARN_UNUSED_RETURN;
        /**
         * @brief The frame the loop renders, from frameK, the frame iteration k renders the body at.
         **/
        double loopFrame(double frameK,
                         int k) const WARN_UNUSED_RETURN;
        /**
         * @brief The frame and time iteration j renders the body at, from frameI and timeI, those
         * of iteration i: timeI differs from frameI by any time offset in the body.
         **/
        void iterationFrom(int i,
                           double frameI,
                           double timeI,
                           int j,
                           double* frameJ,
                           double* timeJ) const;
    };

    struct Iteration {
        RenderContextPtr context;
        double time = 0.;
    };

    struct StopResult {
        AbortableRenderInfoWPtr render;
        double time = 0.;
        // The render context, restricted to what the stop condition reads and enclosing loops' variables.
        U64 contextKey = 0;
        std::string expression;
        int count = 0;
        int stopAt = 0;
        std::string error;
    };

    virtual LayerKnobSpec getLayerKnobSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return LayerKnobSpec();
    }

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_LOOPEND,
        .label = "LoopEnd",
        .description = "Ends a loop body started by one or more LoopBegins above it. The body is rendered once per "
                       "iteration, each time with the loop variables loop.iteration, loop.count, loop.t "
                       "(0 at the first iteration, 1 at the last) and loop.frame set; knob drivers in the "
                       "body read them. Iterate Over Count runs Iterations iterations, loop.iteration "
                       "being Start plus the iteration number times Step, all at the current frame, or, under "
                       "Cross Frame with Subframes, spread over the interval from the frame before. "
                       "Iterate Over Frames runs one iteration per sample from Frames Before the current "
                       "frame to Frames After it, both included, by Frame Step, rendering the body at "
                       "that time, fractional ones included; loop.iteration is then the iteration "
                       "number and loop.frame that time. Accumulate folds the iterations together in order with the "
                       "Operation: their mean, sum, minimum or maximum, each iteration over the ones "
                       "before it (Over), or under them (Under); Reverse Order folds from the last "
                       "iteration to the first. Feedback feeds each iteration's output to the LoopBegins "
                       "of the next, which start from their input, and outputs the last; with several "
                       "LoopBegins, Feedback Loop Begins chooses which do, the others passing their input "
                       "through at every iteration. "
                       "Map Blend outputs, at each pixel, the iterations its Map value falls between, "
                       "blended by Interpolation: the iterations sit evenly from Map 0, the first, to Map 1, "
                       "the last, and an iteration no pixel of a region reads is not rendered there. "
                       "Single Pass outputs the one iteration Single Pass Iteration names, unfolded; "
                       "under Feedback, that iteration after the ones before it. A Stop Condition, a Python expression, is evaluated "
                       "before each iteration with loop.iteration, loop.count, loop.t, loop.frame and "
                       "frame set: the first iteration it is true for, and those after it, are not run. "
                       "A loop nested in another sees the outer loop's variables as loops.<name>.*, "
                       "where name is the outer LoopEnd's Name, unique within the group. More iterations than Max Iterations "
                       "is an error rather than a truncated loop.",
        .grouping = PLUGIN_GROUP_LOOP,
        .majorVersion = PLUGIN_MAJOR_NATRON_LOOPEND,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/LoopEnd.png",
        .inputs = kLoopEndInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual Route route(double time,
                        ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onInputChanged(int inputNb) OVERRIDE FINAL;

    virtual void onSettingsPanelOpened() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;

    virtual void appendExtraHashDependents(std::vector<NodePtr>* dependents) const OVERRIDE FINAL;

    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL;

    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool supportsTiles() const OVERRIDE FINAL
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 hash,
                                             double time,
                                             const RenderScale& scale,
                                             ViewIdx view,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual RenderContextReadSet getExtraContextReads() const OVERRIDE FINAL;

    virtual RenderContextReadSet getOverriddenContextVariables(int inputNb) const OVERRIDE FINAL;

    virtual bool getInputContexts(int inputNb,
                                  double time,
                                  ViewIdx view,
                                  const RenderContextPtr& context,
                                  std::vector<RenderContextPtr>* contexts) const OVERRIDE FINAL;

    virtual void getContextNodeRequests(double time,
                                        ViewIdx view,
                                        const RenderContextPtr& context,
                                        const RectD& roi,
                                        std::vector<ContextNodeRequest>* requests) const OVERRIDE FINAL;

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::optional<OpKind> opKind() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return OpKind::Point;
    }

    // Under the task-graph scheduler only: a fold step task, which reads step k - 1 from the device,
    // or a Map Blend of the layer its render continuation requests.
    virtual bool canRenderOnGpu(const GpuQuery& query) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The iteration on input 0, step k - 1 under a context and the iterations a render continuation
    // requested, all in plane; the Map in the layer of its channel.
    virtual bool getGpuInputLayer(int inputNb,
                                  const ImageLayerDesc& plane,
                                  double time,
                                  ViewIdx view,
                                  ImageLayerDesc* layer) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Map Blend reads its iterations from its render continuation rather than from the Source, and
    // the Map only when its channel resolves.
    virtual bool readsGpuInput(int inputNb,
                               const ImageLayerDesc& plane,
                               double time,
                               ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // One loopfold dispatch folding the iteration into step k - 1, finishing a Mean at the last step;
    // for Map Blend one loopmapblend dispatch per iteration requested.
    virtual StatusEnum renderGpu(const GpuRenderArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Map Blend only: the iterations the Map reads over a region are requested there, no others.
    virtual bool offersRenderContinuation() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool supportsRenderContinuationOnGpu() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool getRenderContinuation(const RenderContinuationArgs& args,
                                       RenderContinuation* continuation) OVERRIDE FINAL;

    virtual bool getInputLayersRead(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    std::list<ImageLayerDesc>* layers) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The loop as its knobs and graph define it, every iteration folded.
    Resolved resolve() const WARN_UNUSED_RETURN;

    bool isFeedback() const WARN_UNUSED_RETURN;

    bool isCrossFrame() const WARN_UNUSED_RETURN;

    bool isMapBlend() const WARN_UNUSED_RETURN;

    LoopMapBlend::InterpolationEnum mapBlendInterpolation() const WARN_UNUSED_RETURN;

    /**
     * @brief The Map values over window, read with pullRenderContinuationRequest() under context:
     * 0 everywhere without a Map. False when the Map fails to render or is not float.
     **/
    bool readMapPlane(double time,
                      ViewIdx view,
                      unsigned int mipmapLevel,
                      const RectI& window,
                      const RenderContextPtr& context,
                      MapPlane* plane) WARN_UNUSED_RETURN;

    StatusEnum renderMapBlendGpu(const GpuRenderArgs& args,
                                 const Resolved& resolved) WARN_UNUSED_RETURN;

    // Iteration's output over region, in layer, as getRenderContinuation() requests it and the render pulls it.
    RenderContinuationRequest mapBlendRequest(const Iteration& iteration,
                                              ViewIdx view,
                                              unsigned int mipmapLevel,
                                              const RectI& region,
                                              const ImageLayerDesc& layer) const WARN_UNUSED_RETURN;

    // The layer the body is requested in under Map Blend: the one this node outputs.
    ImageLayerDesc mapBlendLayer(double time,
                                 ViewIdx view) const WARN_UNUSED_RETURN;

    StatusEnum renderMapBlend(const RenderActionArgs& args,
                              const Resolved& resolved,
                              const RenderContextPtr& context) WARN_UNUSED_RETURN;

    void refreshLevelSpacing();

    int crossFrameStart() const WARN_UNUSED_RETURN;

    // pairedEndOf(begin) when it feeds back, else null.
    static std::shared_ptr<LoopEnd> chainingPairedEndOf(const NodePtr& begin) WARN_UNUSED_RETURN;

    // The paired LoopBegins that feed back, whatever the mode.
    std::vector<NodePtr> feedsBackBegins() const WARN_UNUSED_RETURN;

    // Under Cross Frame at a whole frame from Start Frame on: the output is the frame
    // crossFrameImage() renders, and the body is not requested at time.
    bool crossFrameDriven(double time) const WARN_UNUSED_RETURN;

    // context without the loop's own variables or a fold step, restricted to what this node
    // reads, the empty context rather than null; its hash in contextKey.
    RenderContextPtr crossFrameBase(const RenderContextPtr& context,
                                    const std::string& loopName,
                                    U64* contextKey) const WARN_UNUSED_RETURN;

    // render() under Cross Frame: the frame crossFrameImage() renders, over the render window.
    StatusEnum renderCrossFrameOutput(const RenderActionArgs& args,
                                      const RenderContextPtr& context,
                                      const std::string& loopName) WARN_UNUSED_RETURN;

    struct CrossFrameOptions {
        bool loadBaked = false;
        bool showProgress = true;
        bool fromDrivenFrame = false;
    };

    EffectInstance::RenderRoIRetCode crossFrameImageWith(const EffectInstance* consumer,
                                                         const RenderContextPtr& base,
                                                         int frame,
                                                         ViewIdx view,
                                                         const RenderScale& scale,
                                                         bool byPassCache,
                                                         const CrossFrameOptions& options,
                                                         ImagePtr* image) WARN_UNUSED_RETURN;

    // Load From Cache is on with a Cache File, under Cross Frame.
    bool loadsBaked() const WARN_UNUSED_RETURN;

    // The generation of the frame cache's series: the simulation's, or its continuation from a bake.
    U64 seriesHash(bool loadBaked) const WARN_UNUSED_RETURN;

    // The layer and pixel aspect ratio the loop renders at frame under base.
    void crossFrameLayer(const RenderContextPtr& base,
                         double time,
                         ViewIdx view,
                         ImageLayerDesc* layer,
                         double* par);

    // The frame baked at frame, at mipmapLevel; null when there is none. Warns when it was baked
    // from another simulation than the current one.
    ImagePtr loadBakedFrame(const RenderContextPtr& base,
                            int frame,
                            ViewIdx view,
                            unsigned int mipmapLevel);

    // Baked frames stand for the loop under base and view: the root context's, view 0.
    bool isBakedContext(const RenderContextPtr& base,
                        ViewIdx view) const WARN_UNUSED_RETURN;

    // The region of definition of the frame baked at frame; false when there is none.
    bool bakedRegion(int frame,
                     RectD* rod) const WARN_UNUSED_RETURN;

    // Posts message on the node for the cross-frame frames, or clears the one posted when empty.
    void refreshCrossFrameMessage(MessageTypeEnum type,
                                  const std::string& message);

    void refreshBakeMessage(MessageTypeEnum type,
                            const std::string& message);

    struct BakeSettings {
        std::string cacheFile;
        int start;
        int end;
    };

    // Read where the bake was asked for. Bake pressed on the main thread just after an edit of Cache
    // File or Bake End, while a render holds this node, sees the edit there; the bake thread would
    // read the value from before it until the queued edit is applied.
    BakeSettings bakeSettings() const WARN_UNUSED_RETURN;

    std::string bakedFramePath(const std::string& cacheFile,
                               int frame) const WARN_UNUSED_RETURN;

    // This node's task in the progress panel, which keys tasks by node, so one user shows it at a
    // time: a bake takes it over from a catch-up render, which shows none while anyone holds it.
    class ProgressScope {
    public:
        ProgressScope(LoopEnd* effect,
                      bool bake);

        // Ends the task while this scope holds it.
        ~ProgressScope();

        ProgressScope(const ProgressScope&) = delete;
        ProgressScope& operator=(const ProgressScope&) = delete;

        // Starts the task; false when it is not shown.
        bool start(const std::string& message);

        // Holds a task the caller started, on the main thread.
        void adopt();

        bool started() const WARN_UNUSED_RETURN;

        // False only when the user cancelled the task.
        bool update(double progress);

        void end();

    private:
        bool holds() const WARN_UNUSED_RETURN;

        LoopEnd* const _effect;
        const AppInstanceWPtr _app;
        const NodeWPtr _node;
        const bool _bake;
        U64 _token;
        bool _registered;
    };

    // bakeFrames() with the bake marked running by the caller; starts progress unless it is.
    bool bakeSequence(ProgressScope& progress,
                      const BakeSettings& settings,
                      std::string* error) WARN_UNUSED_RETURN;

    // After a bake: the loaded frames' generation moves on, and the viewers render again.
    void onBakeFinished();

    // The fold of the loop at frame under base, over its whole region of definition.
    EffectInstance::RenderRoIRetCode renderCrossFrame(const EffectInstance* consumer,
                                                      const RenderContextPtr& base,
                                                      int frame,
                                                      ViewIdx view,
                                                      const RenderScale& scale,
                                                      bool byPassCache,
                                                      ImagePtr* image) WARN_UNUSED_RETURN;

    // resolve(), with the iterations the stop condition leaves at time. Under Feedback, the
    // output iteration alone, as singlePass.
    Resolved resolveAt(double time) const WARN_UNUSED_RETURN;

    // The iteration the stop condition first holds for at time, count when none; error is set
    // when it raised, at the iteration returned. Evaluated once per render and time.
    int evaluateStop(const Resolved& resolved,
                     const std::string& expression,
                     double time,
                     std::string* error) const WARN_UNUSED_RETURN;

    // The folded iterations, in iteration order, under context with no fold step.
    std::vector<Iteration> foldedIterations(const Resolved& resolved,
                                            const RenderContextPtr& context,
                                            double time) const WARN_UNUSED_RETURN;

    virtual bool pullsInputInRender(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const RenderContextPtr& context) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Feedback without a frame store: the chain feedbackImage() drives, not a host pre-render.
    bool drivesFeedbackChain(const Resolved& resolved) const WARN_UNUSED_RETURN;

    // The index in foldedIterations() fold step k folds in.
    int iterationOfStep(int k,
                        const Resolved& resolved) const WARN_UNUSED_RETURN;

    void refreshKnobVisibility();

    // The stop condition when it applies (not empty, not under Single Pass), else empty.
    std::string activeStopCondition() const WARN_UNUSED_RETURN;

    // Has the stop condition's knob depend on what the expression reads, so editing any of it
    // moves this node's hash.
    void refreshStopDependencies();

    // Folds step - 1's output out of the frame's store into acc; false when it is not there.
    bool takePreviousStep(const RenderActionArgs& args,
                          const RenderContextPtr& context,
                          int step,
                          const ImageLayerDesc& layer,
                          int nComps,
                          float* acc);

    // Aborts the viewer render this thread runs when the loop's hash moved since its frame was set
    // up, or when an edit of the loop or its body was held back by that render, and says whether
    // it did.
    bool abortIfEditedSinceFrameStart() const WARN_UNUSED_RETURN;

    // Lists the viewer render this thread runs among those abortCooksStaleAfterEdit() aborts, for
    // its lifetime.
    class RunningRenderScope;

    // The LoopBegins the walk up from input 0 pairs with, by script name, or why there are none.
    // Walked once per graph generation.
    std::vector<NodePtr> findLoopBegins(std::string* error) const WARN_UNUSED_RETURN;

    std::vector<NodePtr> walkLoopBegins(std::string* error) const WARN_UNUSED_RETURN;

    // The other LoopEnds of this node's group, listed once per graph generation.
    std::vector<NodePtr> cachedOtherLoopEnds() const WARN_UNUSED_RETURN;

    void refreshMessage(const Resolved& resolved);

    KnobStringWPtr _name;
    KnobIntWPtr _iterations;
    KnobIntWPtr _start;
    KnobIntWPtr _step;
    KnobChoiceWPtr _mode;
    KnobChoiceWPtr _operation;
    KnobBoolWPtr _reverseOrder;
    KnobIntWPtr _maxIterations;
    KnobBoolWPtr _singlePass;
    KnobIntWPtr _singlePassIteration;
    KnobChoiceWPtr _iterateOver;
    KnobDoubleWPtr _framesBefore;
    KnobDoubleWPtr _framesAfter;
    KnobDoubleWPtr _frameStep;
    KnobStringWPtr _stopCondition;
    KnobBoolWPtr _crossFrame;
    KnobIntWPtr _startFrame;
    KnobBoolWPtr _subframes;
    KnobOutputFileWPtr _cacheFile;
    KnobIntWPtr _bakeEnd;
    KnobButtonWPtr _bake;
    KnobBoolWPtr _loadFromCache;
    KnobButtonWPtr _clearCache;
    KnobStringWPtr _passThroughBegins;
    KnobChoiceWPtr _interpolation;
    KnobStringWPtr _levelSpacing;
    MapInput _map;

    mutable QMutex _messageMutex;
    std::string _postedMessage;
    std::string _crossFramePosted;
    std::string _bakePosted;

    // What findLoopBegins() and cachedOtherLoopEnds() found while the graph was at generation.
    struct Pairing {
        U64 generation = 0;
        std::vector<NodeWPtr> begins;
        std::string error;
        U64 othersGeneration = 0;
        std::vector<NodeWPtr> others;
    };

    mutable QMutex _pairingMutex;
    mutable Pairing _pairing;

    // A refreshKnobVisibility() queued by refreshLoopsOf() and not run yet.
    std::atomic<bool> _visibilityRefreshQueued;

    // The viewer renders in render() now, one entry per call.
    QMutex _runningRendersMutex;
    std::list<AbortableRenderInfoPtr> _runningRenders;
    // See noteEditAtLatestRenderSequence().
    std::atomic<U64> _editedAtRenderSequence { 0 };

    mutable QMutex _stopMutex;
    mutable std::vector<StopResult> _stopResults;

    struct FeedbackChain {
        AbortableRenderInfoWPtr render;
        // The tail's context key under iteration 0, and that iteration's time.
        U64 contextKey = 0;
        double time = 0.;
        ViewIdx view;
        unsigned int mipmapLevel = 0;
        // Held while iterations are rendered, so a render renders each once.
        QMutex driving;
        // The rest under _feedbackMutex.
        QThread* driver = 0;
        int iteration = -1;
        ImagePtr image;
    };

    mutable QMutex _feedbackMutex;
    // Owned by their renders, or by the threads driving a chain outside any render.
    std::vector<std::weak_ptr<FeedbackChain>> _feedbackChains;

    struct CrossFrameChain {
        LoopFrameSeries series;
        // Held while frames are rendered, so a simulation is rendered once.
        QMutex driving;
        // The rest under _crossFrameMutex.
        QThread* driver = 0;
        AbortableRenderInfoWPtr render;
        // The frame before the one being rendered, held for the LoopBegin until it is stored.
        int frame = 0;
        ImagePtr image;
    };

    const std::unique_ptr<LoopFrameCache> _frameCache;
    mutable QMutex _crossFrameMutex;
    std::vector<std::shared_ptr<CrossFrameChain>> _crossFrameChains;
    // The regions crossFrameRegion() found, of the generation _regionsHash.
    std::map<LoopFrameSeries, std::map<int, RectD>> _crossFrameRegions;
    U64 _regionsHash = 0;

    // Moves on with every bake, so frames continued from an earlier bake are not reused.
    std::atomic<U64> _bakeGeneration;
    std::atomic<bool> _baking;
    std::atomic<bool> _bakeCancelled;
    // The bake's render, aborted by cancelBake(); under _bakeMutex with the thread.
    QMutex _bakeMutex;
    AbortableRenderInfoPtr _bakeRender;
    // Joined or detached under _bakeThreadMutex, which nothing on the bake thread takes.
    std::mutex _bakeThreadMutex;
    std::thread _bakeThread;
    // The ProgressScope holding this node's task, 0 for none.
    QMutex _progressMutex;
    U64 _progressHolder = 0;
    U64 _progressSerial = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Loop_LoopEnd_h
