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

#ifndef Engine_Nodes_Loop_GeoForEachEnd_h
#define Engine_Nodes_Loop_GeoForEachEnd_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <QtCore/QMutex>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Loop/GeoForEachPieces.h"
#include "Engine/Nodes/Loop/LoopBlock.h"
#include "Engine/Nodes/Loop/LoopEndCooks.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RenderContext.h"
#include "Engine/ViewIdx.h"

#define PLUGINID_NATRON_GEOFOREACHEND "GeoForEachEnd"

// The hidden variables a loop's iterations set: the piece an iteration is about (see
// GeoForEachEnd::PieceVariables), and the content hash of the result of the iteration before under
// Feedback.
#define kGeoForEachHiddenPiece "piece"
#define kGeoForEachHiddenFeedback "feedback"

#define kGeoForEachEndParamLoopName "loopName"
#define kGeoForEachEndParamIterationMethod "iterationMethod"
#define kGeoForEachEndParamGatherMethod "gatherMethod"
#define kGeoForEachEndParamIterations "iterations"
#define kGeoForEachEndParamStartValue "startValue"
#define kGeoForEachEndParamIncrement "increment"
#define kGeoForEachEndParamPieceElements "pieceElements"
#define kGeoForEachEndParamPieceMethod "pieceMethod"
#define kGeoForEachEndParamPieceAttribute "pieceAttribute"
#define kGeoForEachEndParamMaxIterations "maxIterations"
#define kGeoForEachEndParamSinglePass "singlePass"
#define kGeoForEachEndParamSinglePassIteration "singlePassIteration"
#define kGeoForEachEndParamStopCondition "stopCondition"
#define kGeoForEachEndParamStopAttribute "stopAttribute"

#define kGeoForEachEndDefaultMaxIterations 100000

NATRON_NAMESPACE_ENTER

class GeoForEachBegin;

enum GeoForEachIterationEnum {
    eGeoForEachIteratePieces = 0,
    eGeoForEachIterateCount,
};

enum GeoForEachGatherEnum {
    eGeoForEachGatherMerge = 0,
    eGeoForEachGatherFeedback,
};

/**
 * @brief Closes a geometry loop opened by the GeoForEachBegin nodes found walking up from its
 * Source input. It cooks Source once per iteration, under a context that sets the loop
 * variables and the hidden variables its GeoForEachBegins read, and gathers the results: merged
 * in iteration order, or each iteration starting from the one before and the last kept.
 *
 * The hidden variables live in the namespace "geoForEach.<loop name>": "piece" names the piece of
 * the iteration (by value, see GeoPiecePartition), so each GeoForEachBegin extracts it from its own
 * input; "feedback" is the content hash of the iteration before, published while the loop cooks
 * (findFeedback()). The iterations Merge cooks in parallel name their piece by a one-use variable
 * instead (see PieceVariables).
 **/
class GeoForEachEnd
    : public NativeEffectBase,
      public LoopBlockEnd {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "Piece", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOFOREACHEND,
        .label = "GeoForEachEnd",
        .description = "Closes a geometry loop. The nodes between the GeoForEachBegin nodes above it and "
                       "this node cook once per iteration: once per piece of the geometry, or a number of "
                       "times. Each iteration sets the loop variables loop.iteration, loop.numiterations, "
                       "loop.value, loop.ivalue, loop.svalue and loop.frame (the frame being rendered; also as "
                       "loops.<name>.*), which knob "
                       "drivers in the body read. The iterations are merged together, or, under Feedback, "
                       "each starts from the result of the one before and the last is output. The Piece "
                       "input, when connected, gives the geometry whose pieces are iterated over; "
                       "otherwise it is the input of a GeoForEachBegin set to Extract Piece or Point.",
        .grouping = PLUGIN_GROUP_LOOP,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoForEachEnd.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoForEachEnd(node);
    }

    explicit GeoForEachEnd(NodePtr node);
    virtual ~GeoForEachEnd();

    static bool isGeoForEachEnd(const NodePtr& node) WARN_UNUSED_RETURN;

    /** @brief The one GeoForEachEnd begin opens a loop of, or null for none or several. */
    static std::shared_ptr<GeoForEachEnd> pairedEndOf(const NodePtr& begin) WARN_UNUSED_RETURN;

    /** @brief The GeoForEachBegins found walking up from Source, by script name. */
    std::vector<NodePtr> getBegins() const WARN_UNUSED_RETURN;

    /** @brief The Loop Name, or the script name when it is empty. */
    std::string getLoopName() const WARN_UNUSED_RETURN;

    static RenderContextName hiddenVariable(const std::string& loopName,
                                            const std::string& name) WARN_UNUSED_RETURN;

    /**
     * @brief The two names of a loop's piece variable; an iteration sets one and unsets the other.
     *
     * The iterations gathered by Merge are many, and cook at once: they set the one-use name, which
     * keeps their body outputs out of the caches every thread would wait on, and
     * GeoForEachIteration holds those outputs instead. Iterations cooked one after the other set the
     * kept name, and later cooks find their body outputs in the geometry cache. Whoever reads the
     * piece accepts both, so it need not know which gathers.
     **/
    struct PieceVariables {
        RenderContextName oneUse;
        RenderContextName kept;

        /** @brief The piece context names, or null. */
        const RenderContextValue* find(const RenderContextPtr& context) const WARN_UNUSED_RETURN;
    };

    static PieceVariables pieceVariables(const std::string& loopName) WARN_UNUSED_RETURN;

    struct Settings {
        GeoForEachIterationEnum iteration = eGeoForEachIteratePieces;
        GeoForEachGatherEnum gather = eGeoForEachGatherMerge;
        GeoPieceSettings pieces;
        int iterations = 0;
        double startValue = 0.;
        double increment = 1.;
        int maxIterations = kGeoForEachEndDefaultMaxIterations;
        bool singlePass = false;
        int singlePassIteration = 0;
        std::string stopCondition;
        std::string stopAttribute;
    };

    Settings readSettings() const WARN_UNUSED_RETURN;

    /** @brief readSettings().iteration, reading only its knob. */
    GeoForEachIterationEnum getIterationMethod() const WARN_UNUSED_RETURN;

    /** @brief What a GeoForEachBegin's output reads of this node's settings. */
    void appendBeginKnobsHash(ContentHasher& h) const;

    /** @brief Keeps detail findable by its content hash while something holds it; returns the hash. */
    static U64 publishFeedback(const GeoDetailConstPtr& detail) WARN_UNUSED_RETURN;
    static GeoDetailConstPtr findFeedback(U64 contentHash) WARN_UNUSED_RETURN;

    /** @brief The loop.* variables each iteration sets, and loops.<name>.* the same. */
    static const std::vector<std::string>& loopVariables() WARN_UNUSED_RETURN;

    virtual std::string getBlockLoopName() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::vector<NodePtr> getBlockBegins() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual KnobStringPtr getBlockNameKnob() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual const std::vector<std::string>& getBlockVariables() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief base with the variables of iteration Single Pass Iteration. Pieces are those of the
     * last cook; before any, the iteration's index stands for its value.
     **/
    virtual RenderContextPtr getBlockPreviewContext(const RenderContextPtr& base,
                                                    double time) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    struct Iteration {
        std::int64_t index = 0;
        double value = 0.;
        std::int64_t ivalue = 0;
        std::string svalue;
        RenderContextValue piece;
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual RenderContextReadSet getOverriddenContextVariables(int inputNb) const OVERRIDE FINAL;
    virtual bool pullsInputInRender(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const RenderContextPtr& context) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void appendExtraHashDependents(std::vector<NodePtr>* dependents) const OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void refreshKnobVisibility();
    void refreshStopDependencies();
    // Shows, or clears when empty, this node's message.
    void postMessage(MessageTypeEnum type,
                     const std::string& message);
    StatusEnum fail(const std::string& message,
                    std::string* errorMessage);

    static constexpr int kStopFailed = -1;
    static constexpr int kStopAborted = -2;

    // The iterations before the first the stop condition is true for, kStopFailed with error
    // set, or kStopAborted when the render is aborted while evaluating.
    int evaluateStop(const std::vector<Iteration>& iterations,
                     const std::string& loopName,
                     double time,
                     std::string* error) const;

    // The variable names an iteration sets, built once per cook rather than once per iteration.
    struct IterationNames {
        // In the order of loopVariables().
        std::vector<RenderContextName> loop;
        std::vector<RenderContextName> loops;
        PieceVariables piece;
        RenderContextName feedback;
    };
    enum PieceNamingEnum {
        ePieceNamingNone,
        ePieceNamingKept,
        ePieceNamingOneUse,
    };
    static IterationNames iterationNames(const std::string& loopName);

    RenderContextPtr iterationContext(const RenderContextPtr& base,
                                      const std::string& loopName,
                                      const Iteration& iteration,
                                      std::int64_t count,
                                      double frame,
                                      PieceNamingEnum pieceNaming,
                                      const GeoDetailConstPtr& feedback) const;
    RenderContextPtr iterationContext(const RenderContextPtr& base,
                                      const IterationNames& names,
                                      const Iteration& iteration,
                                      std::int64_t count,
                                      double frame,
                                      PieceNamingEnum pieceNaming,
                                      const GeoDetailConstPtr& feedback) const;

    KnobStringWPtr _loopName;
    KnobChoiceWPtr _iterationMethod;
    KnobChoiceWPtr _gatherMethod;
    KnobIntWPtr _iterations;
    KnobDoubleWPtr _startValue;
    KnobDoubleWPtr _increment;
    KnobChoiceWPtr _pieceElements;
    KnobChoiceWPtr _pieceMethod;
    KnobStringWPtr _pieceAttribute;
    KnobIntWPtr _maxIterations;
    KnobBoolWPtr _singlePass;
    KnobIntWPtr _singlePassIteration;
    KnobStringWPtr _stopCondition;
    KnobStringWPtr _stopAttribute;

    LoopEndPairing _pairing;

    mutable QMutex _cookedMutex;
    std::vector<Iteration> _cookedPieces;

    QMutex _messageMutex;
    std::string _posted;

    LoopEndCooks _cooks { this };
};

class GeoForEachIteration;

/**
 * @brief What the iterations of one merge cook of a GeoForEachEnd share: its settings, and the
 * geometry the body reads that no iteration changes. It lives on the stack of that cook's
 * renderGeometry() and is current, through a Scope, on each thread while it cooks one of the
 * iterations, so cooks of other frames, or of the same loop for another iteration of an enclosing
 * one, each have their own.
 *
 * The first iteration cooks alone and fills it. After seal() it never changes, so the threads
 * cooking the others read it without a lock.
 **/
class GeoForEachCook {
public:
    GeoForEachCook(const GeoForEachEnd* end,
                   const GeoForEachEnd::Settings& settings,
                   const std::string& loopName,
                   const RenderContextPtr& base);

    GeoForEachCook(const GeoForEachCook&) = delete;
    GeoForEachCook& operator=(const GeoForEachCook&) = delete;

    class Scope {
    public:
        explicit Scope(GeoForEachCook* cook);
        ~Scope();

        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        GeoForEachCook* _previous;
    };

    /** @brief The innermost loop cooking an iteration on this thread, or null. */
    static GeoForEachCook* current() WARN_UNUSED_RETURN;

    /**
     * @brief The innermost cook on this thread of the loop begin opens. Null outside one, and once
     * the graph changed since it started, when begin may open another loop.
     **/
    static GeoForEachCook* of(const GeoForEachBegin* begin) WARN_UNUSED_RETURN;

    const GeoForEachEnd::Settings& settings() const
    {
        return _settings;
    }

    const GeoForEachEnd::PieceVariables& pieceVariables() const
    {
        return _pieceVariables;
    }

    /** @brief The iteration that was open on the thread that made this cook, or null. */
    GeoForEachIteration* enclosingIteration() const
    {
        return _enclosingIteration;
    }

    /** @brief Whether context holds anything the context of the loop itself does not. */
    bool variesPerIteration(const RenderContextPtr& context) const WARN_UNUSED_RETURN;

    /** @brief What keepInput() kept for the same arguments, or null. */
    GeoDetailConstPtr findInput(const EffectInstancePtr& input,
                                const RenderContextPtr& context,
                                double time,
                                ViewIdx view,
                                bool byPassCache) const WARN_UNUSED_RETURN;

    /** @brief Keeps detail for the other iterations; ignored if context varies per iteration, or once sealed. */
    void keepInput(const EffectInstancePtr& input,
                   const RenderContextPtr& context,
                   double time,
                   ViewIdx view,
                   bool byPassCache,
                   const GeoDetailConstPtr& detail);

    /**
     * @brief As findInput() and keepInput(), but also after seal(), when they take a lock. Only for
     * an output of an enclosing loop's iteration that not every iteration of this loop pulls, so
     * the first one may not have kept it.
     **/
    GeoDetailConstPtr findEnclosingOutput(const EffectInstancePtr& effect,
                                          const RenderContextPtr& context,
                                          double time,
                                          ViewIdx view,
                                          bool byPassCache) const WARN_UNUSED_RETURN;
    void keepEnclosingOutput(const EffectInstancePtr& effect,
                             const RenderContextPtr& context,
                             double time,
                             ViewIdx view,
                             bool byPassCache,
                             const GeoDetailConstPtr& detail);

    /** @brief As findInput(), for the partition of detail by the loop's settings. */
    const GeoPiecePartition* findPartition(const GeoDetailConstPtr& detail) const WARN_UNUSED_RETURN;

    /** @brief As keepInput(); also ignored on a thread cooking a loop nested in this one. */
    void keepPartition(const GeoDetailConstPtr& detail,
                       const GeoPiecePartitionConstPtr& partition);

    void seal()
    {
        _sealed = true;
    }

private:
    struct KeptInput {
        EffectInstancePtr input;
        U64 contextKey;
        double time;
        ViewIdx view;
        bool byPassCache;
        GeoDetailConstPtr detail;
    };

    typedef std::unordered_multimap<const EffectInstance*, KeptInput> KeptInputs;

    static GeoDetailConstPtr findIn(const KeptInputs& kept,
                                    const EffectInstancePtr& input,
                                    const RenderContextPtr& context,
                                    double time,
                                    ViewIdx view,
                                    bool byPassCache);

    struct KeptPartition {
        GeoDetailConstPtr detail;
        GeoPiecePartitionConstPtr partition;
    };

    GeoForEachEnd::Settings _settings;
    GeoForEachEnd::PieceVariables _pieceVariables;
    RenderContextPtr _base;
    U64 _graphGeneration;
    // The loops this one is nested in on the thread that made it, which outlive it.
    GeoForEachCook* _enclosing;
    GeoForEachIteration* _enclosingIteration;
    std::vector<EffectInstancePtr> _begins;
    bool _sealed = false;
    KeptInputs _inputs;
    std::vector<KeptPartition> _partitions;
    mutable std::mutex _lateMutex;
    KeptInputs _late;
};

/**
 * @brief One iteration of a GeoForEachEnd, open on the thread cooking it, and the body outputs it
 * made that the geometry cache does not keep, those under a one-use variable: a node feeding
 * several others then cooks once per iteration. They go when the iteration ends, and only its
 * thread reads or writes them, so no lock is taken.
 *
 * Iterations of nested loops chain on a thread. An output belongs to the outermost iteration whose
 * variables it reads, so one an inner loop's body takes from the outer loop's lasts for the outer
 * iteration.
 **/
class GeoForEachIteration {
public:
    /**
     * @brief Opens the iteration cooking under context, the loop itself cooking under base. cook is
     * null for a loop whose iterations share nothing. enclosing is the iteration the loop cooks in;
     * on a thread where it is not the open one its outputs belong to another thread and are left
     * alone.
     **/
    GeoForEachIteration(GeoForEachCook* cook,
                        GeoForEachIteration* enclosing,
                        const RenderContextPtr& base,
                        const RenderContextPtr& context);
    ~GeoForEachIteration();

    GeoForEachIteration(const GeoForEachIteration&) = delete;
    GeoForEachIteration& operator=(const GeoForEachIteration&) = delete;

    /** @brief The innermost iteration open on this thread, or null. */
    static GeoForEachIteration* current() WARN_UNUSED_RETURN;

    struct Output {
        EffectInstancePtr effect;
        U64 nodeHash;
        RenderContextPtr context;
        double time;
        ViewIdx view;
        bool byPassCache;
    };

    /**
     * @brief Whether find() and keep() handle outputs under context, which has one-use variables.
     * False when one of them is not this iteration's, such as the step of a solver in the body: each
     * step would add outputs nothing asks for again.
     **/
    bool handles(const RenderContextPtr& context) const WARN_UNUSED_RETURN;

    /** @brief What keep() kept for the same output, or null. Only if handles(output.context). */
    GeoDetailConstPtr find(const Output& output) const WARN_UNUSED_RETURN;
    void keep(const Output& output,
              const GeoDetailConstPtr& detail);

private:
    struct Kept {
        const EffectInstance* effect;
        U64 nodeHash;
        double time;
        ViewIdx view;
        bool byPassCache;
        GeoDetailConstPtr detail;
    };

    // Whether context's one-use variables all have the values they have in this iteration.
    bool agreesWith(const RenderContextPtr& context) const;

    GeoForEachCook* _cook;
    GeoForEachIteration* _previous;
    GeoForEachIteration* _enclosing;
    RenderContextPtr _base;
    RenderContextPtr _context;
    std::vector<Kept> _kept;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Loop_GeoForEachEnd_h
