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

#ifndef Engine_Nodes_Loop_GeoSolverEnd_h
#define Engine_Nodes_Loop_GeoSolverEnd_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <QtCore/QMutex>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Loop/GeoSimCache.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Loop/LoopEndCooks.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RenderContext.h"

#define PLUGINID_NATRON_GEOSOLVEREND "GeoSolverEnd"

// The hidden variable of hiddenVariable(): the content hash of the result the substep starts from.
#define kGeoSolverHiddenPrevious "prev"

#define kGeoSolverEndParamStartFrame "startFrame"
#define kGeoSolverEndParamSubsteps "substeps"
#define kGeoSolverEndParamResetSimulation "resetSimulation"
#define kGeoSolverEndParamCacheSimulation "cacheSimulation"
#define kGeoSolverEndParamCacheMemory "cacheMemory"
#define kGeoSolverEndParamSpillToDisk "spillToDisk"
#define kGeoSolverEndParamLoopName "loopName"

#define kGeoSolverEndDefaultCacheMemoryMB 2048

NATRON_NAMESPACE_ENTER

/**
 * @brief Closes a geometry solver opened by the GeoSolverBegin nodes found walking up from its
 * Source input. At a frame past Start Frame, Source cooks Substeps times, each under a context
 * whose hidden variable "oneUse.geoSolver.<loop name>.prev" holds the content hash of the result the
 * substep starts from (GeoForEachEnd::publishFeedback()), which GeoSolverBegins set to Prev
 * Frame output. The frame before starts it, and the first frame after Start Frame starts from
 * the Prev Frame GeoSolverBegin's input at Start Frame.
 *
 * Solved frames are kept in a GeoSimCache by (hash, context key, view, frame), so a frame
 * starts from the nearest earlier one kept and solves forward one frame at a time, never by
 * recursion. One solve walks a series at a time; a second request of it waits for the first,
 * but for a frame already kept, which it is given at once.
 **/
class GeoSolverEnd
    : public NativeEffectBase,
      public LoopBlockEnd {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOSOLVEREND,
        .label = "GeoSolverEnd",
        .description = "Closes a geometry solver. The nodes between the GeoSolverBegin nodes above it and "
                       "this node cook once per frame, or Substeps times per frame, each time starting from "
                       "the result before, which a GeoSolverBegin set to Prev Frame outputs: any chain of "
                       "geometry nodes becomes a simulation. Up to Start Frame the output is the Prev Frame "
                       "GeoSolverBegin's input. Each substep sets loop.iteration (the substeps solved before "
                       "it since Start Frame), loop.numiterations and loop.count (those up to the end of its "
                       "frame), loop.t (the part of its frame solved once it is), loop.value (the time it solves "
                       "to), loop.frame (the frame it belongs to), loop.substep, loop.numsubsteps and loop.dt "
                       "(the frames a substep covers), also as loops.<name>.*, and @TimeInc in a GeoWrangle "
                       "is that step in seconds. Solved frames are kept, in RAM and then on disk, so playing "
                       "back or scrubbing does not solve them again; an edit above this node or in the body "
                       "starts the simulation over.",
        .grouping = PLUGIN_GROUP_LOOP,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoSolverEnd(node);
    }

    explicit GeoSolverEnd(NodePtr node);
    virtual ~GeoSolverEnd();

    /** @brief Whether node is a GeoSolverEnd, a ParticleLoopEnd or any other subclass, which close the same kind of solver. */
    static bool isGeoSolverEnd(const NodePtr& node) WARN_UNUSED_RETURN;

    /** @brief The one GeoSolverEnd begin opens a solver of, or null for none or several. */
    static std::shared_ptr<GeoSolverEnd> pairedEndOf(const NodePtr& begin) WARN_UNUSED_RETURN;

    /** @brief The GeoSolverBegins found walking up from Source, by script name. */
    std::vector<NodePtr> getBegins() const WARN_UNUSED_RETURN;

    /** @brief The Loop Name, or the script name when it is empty. */
    std::string getLoopName() const WARN_UNUSED_RETURN;

    static RenderContextName hiddenVariable(const std::string& loopName) WARN_UNUSED_RETURN;

    /** @brief The loop.* variables each substep sets, and loops.<name>.* the same. */
    static const std::vector<std::string>& loopVariables() WARN_UNUSED_RETURN;

    struct Settings {
        int startFrame = 1;
        int substeps = 1;
        bool cacheSimulation = true;
        std::size_t cacheBytes = 0;
        bool spillToDisk = true;
    };

    Settings readSettings() const WARN_UNUSED_RETURN;

    /** @brief Forgets every solved frame and makes the next request solve from Start Frame. */
    void resetSimulation();

    /** @brief The frames solved since the node was made, each counted once it is whole. */
    std::uint64_t getSolvedFrameCount() const WARN_UNUSED_RETURN;

    const GeoSimCache& getSimCache() const WARN_UNUSED_RETURN;

    /**
     * @brief The frames kept of the series last rendered, true for those in RAM, false for those
     * spilled to disk.
     **/
    std::map<int, bool> getKeptFrames() const WARN_UNUSED_RETURN;

    /** @brief The GeoSolverEnds node reads, itself included, through every input. */
    static std::vector<std::shared_ptr<GeoSolverEnd>> upstreamOf(const NodePtr& node) WARN_UNUSED_RETURN;

    /**
     * @brief Whether frame, shown now, is one solved before rather than by the render that
     * output it: output from the frames kept, or kept and output again from elsewhere.
     **/
    bool outputKeptFrame(int frame) const WARN_UNUSED_RETURN;

    virtual std::string getBlockLoopName() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<NodePtr> getBlockBegins() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual KnobStringPtr getBlockNameKnob() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<std::string>& getBlockVariables() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief base with the variables of the last substep of the frame at time, or of the first frame solved. */
    virtual RenderContextPtr getBlockPreviewContext(const RenderContextPtr& base,
                                                    double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief When the series this node renders under base at view, with its current hash, kept
     * the frame before the frame at time: base with the variables of the first substep of that
     * frame, starting from the frame kept, so a Prev Frame begin outputs it and the body shows
     * what that substep cooks. The frame kept is appended to held. Otherwise base, as with no
     * solver around the body. Never solves anything.
     **/
    virtual RenderContextPtr getBlockStatePreviewContext(const RenderContextPtr& base,
                                                         double time,
                                                         ViewIdx view,
                                                         std::vector<std::shared_ptr<const void>>* held) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual bool viewersOfTheBodyShowItsOutput() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

protected:
    /** @brief A frame for solveFrameElsewhere() to solve. */
    struct FrameSolve {
        EffectInstancePtr body;
        ViewIdx view;
        bool byPassCache = false;
        int frame = 0;
        int substeps = 1;
        // The result of the frame before.
        GeoDetailConstPtr previous;
        // The render context of a substep, as the body cooks under it.
        std::function<RenderContextPtr(int substep)> context;
        // The render context of a substep of any frame, from the result of the frame before it.
        std::function<RenderContextPtr(int frame, int substep, const GeoDetailConstPtr& previous)> contextOf;
        // Whether the solve must stop: an edit, an abort or a newer render. Asked on the render
        // thread only.
        std::function<bool()> stopped;

        // The time a substep solves to.
        double substepTime(int substep) const
        {
            return (double)(frame - 1) + (double)(substep + 1) / (double)substeps;
        }

        /** @brief The solve of the frame after this one, from @p solved, this frame's result. */
        FrameSolve next(const GeoDetailConstPtr& solved) const;
    };

    enum FrameSolveEnum {
        // The frame is to be solved by cooking the body, substep by substep.
        eFrameSolveDeclined = 0,
        eFrameSolveDone,
        // The solve stopped; the frame is dropped and nothing is reported.
        eFrameSolveStopped,
    };

    /**
     * @brief Solves solve.frame some other way than by cooking the body, into *result, or
     * declines to. Declines by default.
     **/
    virtual FrameSolveEnum solveFrameElsewhere(const FrameSolve& solve,
                                               GeoDetailConstPtr* result) WARN_UNUSED_RETURN;

    /**
     * @brief Solves the frames first.frame to lastFrame, in order, some other way than by cooking
     * the body, handing each result to @p deliver as it is solved. Returns how the first frame
     * not delivered went: eFrameSolveDone once lastFrame is delivered, eFrameSolveDeclined for a
     * frame the body is to cook, after which the frames after it are asked for again, and
     * eFrameSolveStopped for a stopped solve or a deliver that returned false, the user having
     * cancelled the walk. The frames delivered are kept either way. By default asks
     * solveFrameElsewhere() for one frame at a time.
     **/
    virtual FrameSolveEnum solveFramesElsewhere(const FrameSolve& first,
                                                int lastFrame,
                                                const std::function<bool(int frame, const GeoDetailConstPtr& result)>& deliver) WARN_UNUSED_RETURN;

    /**
     * @brief The message shown, in place of none, once a request this node renders succeeds;
     * an empty message shows none.
     **/
    void setSolveNote(MessageTypeEnum type,
                      const std::string& note);

    virtual void appendExtraHashDependents(std::vector<NodePtr>* dependents) const OVERRIDE;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;

    /** @brief Adds a subclass's knobs to page, below Substeps. */
    virtual void initializeSolverKnobs(const KnobPagePtr& page);

    /** @brief Called once resetSimulation() has forgotten every solved frame. */
    virtual void onSimulationReset() { }

    /**
     * @brief The result of a substep from bodyOutput, the body's output for it, where frames is
     * the part of a frame the substep covers. Passes it through by default. On failure returns
     * eStatusFailed and fills *errorMessage.
     **/
    virtual StatusEnum finishSubstep(const GeoDetailConstPtr& bodyOutput,
                                     double frames,
                                     GeoDetailConstPtr* result,
                                     std::string* errorMessage) WARN_UNUSED_RETURN;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;
    virtual bool needsOrderedFrames() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual RenderContextReadSet getOverriddenContextVariables(int inputNb) const OVERRIDE FINAL;
    virtual bool pullsInputInRender(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const RenderContextPtr& context) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void postMessage(MessageTypeEnum type,
                     const std::string& message);
    // Posts the note setSolveNote() last set.
    void postSolveNote();
    StatusEnum fail(const std::string& message,
                    std::string* errorMessage);

    /**
     * @brief Ends the render that asked for the frame whose solve the user cancelled as aborted,
     * so that no caller asks for that frame again in the same render. A render that cannot be
     * aborted fails instead, and asks for no walk of its own again (wasCancelledInThisRender()).
     **/
    StatusEnum endCancelledRender(std::string* errorMessage);
    bool wasCancelledInThisRender() const WARN_UNUSED_RETURN;

    RenderContextPtr substepContext(const RenderContextPtr& base,
                                    const std::string& loopName,
                                    int startFrame,
                                    int frame,
                                    int substep,
                                    int substeps,
                                    const GeoDetailConstPtr& previous) const;

    // Tells the timelines the frames kept changed.
    void notifyKeptFramesChanged(int frame) const;

    // Re-renders, on the main thread, the viewers of the body's nodes, which show the frames kept.
    void refreshViewersOfTheBody() const;

    void recordOutput(const GeoSimSeries& series,
                      int frame,
                      bool kept);

    class SolveProgress;

    // Solves solve.frame from solve.previous by cooking the body substep by substep, into *result.
    StatusEnum cookFrame(const FrameSolve& solve,
                         GeoDetailConstPtr* result,
                         std::string* errorMessage);

    std::shared_ptr<std::timed_mutex> walkMutex(const GeoSimSeries& series);

    KnobIntWPtr _startFrame;
    KnobIntWPtr _substeps;
    KnobButtonWPtr _resetSimulation;
    KnobBoolWPtr _cacheSimulation;
    KnobIntWPtr _cacheMemory;
    KnobBoolWPtr _spillToDisk;
    KnobStringWPtr _loopName;

    LoopEndPairing _pairing;

    QMutex _messageMutex;
    std::string _posted;
    MessageTypeEnum _noteType = eMessageTypeInfo;
    std::string _note;

    std::unique_ptr<GeoSimCache> _simCache;
    std::atomic<U64> _resetGeneration { 0 };
    std::atomic<std::uint64_t> _solvedFrames { 0 };

    mutable QMutex _outputMutex;
    GeoSimSeries _outputSeries;
    int _outputFrame = 0;
    bool _outputKept = false;
    bool _hasOutput = false;

    // One walk at a time shows its progress.
    std::atomic<bool> _progressShown { false };
    // The render sequence of the last render whose walk the user cancelled, 0 if none.
    std::atomic<U64> _cancelledRender { 0 };

    std::mutex _walksMutex;
    std::map<GeoSimSeries, std::shared_ptr<std::timed_mutex>> _walks;

    LoopEndCooks _cooks { this };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Loop_GeoSolverEnd_h
