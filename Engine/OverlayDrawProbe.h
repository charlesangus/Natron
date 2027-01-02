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

#ifndef Engine_OverlayDrawProbe_h
#define Engine_OverlayDrawProbe_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <QString>

#include "Engine/OverlayPointMap.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Times each viewer overlay pass for the GUI bench. When NATRON_OVERLAY_DRAW_LOG names a
 * path, every pass appends one JSON line: start_ms and end_ms on std::chrono::steady_clock, and
 * duration_ms between them. A pass that mapped overlays through a chain also has map_ms and
 * map_incomplete (0 or 1). A pass also has paint_ms and image_ms (see notePass), lists, renderer_ms,
 * setup_ms, uploads, vertices and draw_calls (see noteDrawList), walk_ms (see noteWalk) with its parts walk_select_ms, walk_sig_ms, walk_dispatch_ms, walk_key_ms, walk_extras_ms, walk_order_ms, walk_state_ms, walk_restart_ms and walk_batch_end_ms (see noteWalkPart), ctx_wait_count, ctx_wait_ms and ctx_wait_max_ms (see noteContextMutexWait), bbox_ms, tools_ms and host_ms (see noteBBox, noteTools, noteHost), finish_ms (see notePass) and an overlays
 * array with one entry per overlay the viewer considered: node, relation, visible, path, legs,
 * legs_gone, mapper, pending and complete. Main thread only, except noteJob() and noteJobStarted().
 *
 * A pass also has jobs_started and jobs_landed, running totals of the Mapper's remap jobs, and a
 * jobs array with one entry per job that finished since the last pass: id, start_ms, end_ms,
 * prepare_ms, map_ms (wall time of the mapping, 0 when it did not run), prims, points (source
 * points handed to the job), evals (chain point evaluations the mapping made), outcome (landed, abandoned or dropped), settled, chain_cached and
 * legs, one {node, kind, fresh, settled, ms} per leg: fresh says the leg was prepared by this
 * job rather than taken from the cache, kind is map, field or per_point (a SplineWarp leg that
 * solves its few pixels per point), and ms is the leg's prepare time.
 **/
class OverlayDrawProbe {
public:
    static OverlayDrawProbe* instance()
    {
        return s_instance;
    }

    /**
     * @brief Starts the probe when NATRON_OVERLAY_DRAW_LOG names a path; returns whether it runs.
     **/
    static bool startFromEnvironment();

    /**
     * @brief Returns false when the probe already runs or logPath cannot be opened for appending.
     **/
    static bool start(const QString& logPath);

    static void stop();

    static double nowMs();

    // NATRON_OVERLAY_PROBE_GL, read when the probe starts: leaves out one part of what the renderer
    // draws, to time what it costs the GPU. Always eGlSwitchNone without the probe.
    enum GlSwitch {
        eGlSwitchNone,
        eGlSwitchNoShadow,
        eGlSwitchNoSmooth,
        eGlSwitchNoDash
    };

    static GlSwitch glSwitch()
    {
        return s_instance ? s_instance->_glSwitch : eGlSwitchNone;
    }

    // One Mapper job, from any thread.
    struct JobRecord {
        unsigned long long id = 0;
        double startMs = 0.;
        double endMs = 0.;
        double prepareMs = 0.;
        double mapMs = 0.;
        int prims = 0;
        unsigned long long points = 0;
        unsigned long long evals = 0;
        const char* outcome = "dropped";
        bool settled = true;
        OverlayPointMap::PrepareStats prepare;
    };

    // Whether the probe runs, for callers that would otherwise gather what noteJob() takes.
    static bool jobsEnabled()
    {
        return s_jobsEnabled.load(std::memory_order_relaxed);
    }

    static void noteJobStarted();

    static void noteJob(const JobRecord& record);

    // How one overlay was placed in the pass being timed.
    struct OverlayRecord {
        std::string node;
        // downstream, upstream, sibling or unrelated.
        const char* relation = "unrelated";
        bool visible = true;
        // matrix when every leg composes to a matrix, chain when a leg is non-linear, failed when the
        // overlay cannot be placed at this frame.
        const char* path = "matrix";
        int legs = 0;
        // Legs whose node no longer exists.
        int legsGone = 0;
        // none until a mapper ran for it, then draw_list or texture.
        const char* mapper = "none";
        bool pending = false;
        bool complete = true;
    };

    void noteOverlay(const OverlayRecord& record);

    // Updates the overlay noted last with the state of the mapper that drew it.
    void noteMapperState(const char* mapper, bool pending, bool complete);

    /**
     * @brief Counts one draw list drawn in the pass being timed: rendererMs is its wall time in the
     * renderer's draw, uploads included, uploads how many vertex uploads that draw made, and
     * vertices and drawCalls what its glDrawArrays calls submitted, shadow and colour passes both.
     **/
    void noteDrawList(double rendererMs, unsigned long long uploads, unsigned long long vertices, unsigned long long drawCalls);

    /**
     * @brief Adds setupMs to the part of renderer_ms a draw spent before its draw calls: state
     * saves, projection read, upload and buffer binds.
     **/
    void noteDrawSetup(double setupMs);

    /**
     * @brief Adds one curve interact's draw to walk_ms: its signatures and list rebuilds, without
     * the time in the renderers' draws, which is renderer_ms. rendererMs() is read before and after.
     **/
    void noteWalk(double walkMs);

    // The parts of walk_ms that are timed on their own; what is left is the list rebuilds and the loops.
    enum WalkPart {
        eWalkPartSelect,
        eWalkPartSignature,
        eWalkPartDispatch,
        eWalkPartKey,
        eWalkPartExtras,
        eWalkPartOrder,
        eWalkPartState,
        eWalkPartRestart,
        eWalkPartBatchEnd,
        eWalkPartCount
    };

    /**
     * @brief Adds ms to one part of walk_ms: the selection read, the signature loops, the draw
     * list dispatch outside the renderer, the selected-points box key, the extras list, the render
     * order read, the host's overlay draw state, the run caches' restart and trim, and the batch's end.
     **/
    void noteWalkPart(WalkPart part, double ms);

    /**
     * @brief Counts one wait of the main thread on a roto context's mutex inside a viewer paint
     * (see PaintScope) or, outside a paint, inside a pen motion (see PenScope). The pass record's
     * ctx_wait_count, ctx_wait_ms and ctx_wait_max_ms cover the paint waits since the previous pass
     * record, and the pen record's the pen waits since the previous pen record.
     **/
    void noteContextMutexWait(double ms);

    // Whether the main thread is inside a viewer paint. Main thread only.
    bool inPaint() const
    {
        return _paintDepth > 0;
    }

    // Whether the main thread is inside a pen motion. Main thread only.
    bool inPen() const
    {
        return _penDepth > 0;
    }

    /**
     * @brief Marks a pen motion for inPen() while it lives. Does nothing without the probe.
     **/
    class PenScope {
    public:
        PenScope()
            : _probe(OverlayDrawProbe::instance())
        {
            if (_probe) {
                ++_probe->_penDepth;
            }
        }

        ~PenScope()
        {
            if (_probe && (OverlayDrawProbe::instance() == _probe)) {
                --_probe->_penDepth;
            }
        }

        PenScope(const PenScope&) = delete;
        PenScope& operator=(const PenScope&) = delete;

    private:
        OverlayDrawProbe* _probe;
    };

    /**
     * @brief Marks a viewer paint for inPaint() while it lives. Does nothing without the probe.
     **/
    class PaintScope {
    public:
        PaintScope()
            : _probe(OverlayDrawProbe::instance())
        {
            if (_probe) {
                ++_probe->_paintDepth;
            }
        }

        ~PaintScope()
        {
            if (_probe && (OverlayDrawProbe::instance() == _probe)) {
                --_probe->_paintDepth;
            }
        }

        PaintScope(const PaintScope&) = delete;
        PaintScope& operator=(const PaintScope&) = delete;

    private:
        OverlayDrawProbe* _probe;
    };

    /**
     * @brief Adds one pass's time in RotoCurveInteract::computeSelectedCpsBBOX() to bbox_ms.
     **/
    void noteBBox(double bboxMs);

    /**
     * @brief Adds the roto tools overlay's draw to tools_ms: the rest of RotoCurveInteract::drawOverlay
     * without the selected-points box and the renderers' draws.
     **/
    void noteTools(double toolsMs);

    /**
     * @brief Adds an effect's host overlay draw to host_ms, without the renderers' draws.
     **/
    void noteHost(double hostMs);

    /**
     * @brief Logs one pen motion on its own line, with pen_ms (all of ViewerTab::notifyOverlaysPenMotion),
     * roto_hover_ms (the part spent in Roto nodes' pen motion handlers) and box_lookups (how many
     * shape overlay lookups its hit tests made, Bezier::getOverlayHitLookupCount()), plus
     * ctx_wait_count, ctx_wait_ms and ctx_wait_max_ms (see noteContextMutexWait). A record has
     * pen: 1 and no duration_ms, so it is not a pass.
     **/
    void notePen(double startMs, double endMs, double rotoHoverMs, unsigned long long boxLookups);

    /**
     * @brief GPU timestamps and a samples-passed count around the Roto draw lists, read by notePass.
     * Needs GL 3.3 query entry points; without them nothing is issued and the gpu fields are absent.
     * beginGpuPass() and endGpuPass() frame the overlay pass with the viewer's context current, and
     * the pass must be followed by a glFinish before notePass(). contextKey tells contexts apart,
     * each keeping its own query objects.
     **/
    void beginGpuPass(const void* contextKey);

    void noteGpuListsBegin();

    void noteGpuListsEnd();

    void endGpuPass();

    double rendererMs() const
    {
        return _rendererMs;
    }

    /**
     * @brief mapMs, when not negative, is the part of the pass spent in the overlay mappers' update()
     * on the calling thread; mapIncomplete says a mapped copy still lacked a mapping at the end of it.
     * paintStartMs, when not negative, is when the viewer's paint began: image_ms is the time from
     * then to startMs (the texture draw and the GL queue's drain), paint_ms the time to endMs.
     * finishMs, when not negative, is the part of the pass spent in the glFinish that ends it, the wait for the GPU.
     * Writes and clears the overlays and draw lists noted since the last pass.
     **/
    void notePass(double startMs, double endMs, double mapMs = -1., bool mapIncomplete = false, double paintStartMs = -1., double finishMs = -1.);

private:
    explicit OverlayDrawProbe(std::FILE* log);

    ~OverlayDrawProbe();

    static OverlayDrawProbe* s_instance;
    static std::atomic<bool> s_jobsEnabled;
    static std::atomic<unsigned long long> s_jobsStarted;
    static std::atomic<unsigned long long> s_jobsLanded;
    static std::mutex s_jobsMutex;
    static std::vector<JobRecord> s_jobs;

    struct GpuMark {
        int kind;
        unsigned int timestamp;
        unsigned int samples;
    };

    unsigned int nextGpuQuery();

    void addGpuTimestamp(int kind, unsigned int samples);

    std::FILE* _log;
    std::vector<OverlayRecord> _overlays;
    int _lists;
    double _rendererMs;
    double _setupMs;
    double _walkMs;
    double _bboxMs;
    double _toolsMs;
    double _hostMs;
    unsigned long long _uploads;
    unsigned long long _vertices;
    unsigned long long _drawCalls;
    double _walkParts[eWalkPartCount];
    int _paintDepth;
    unsigned long long _ctxWaitCount;
    double _ctxWaitMs;
    double _ctxWaitMaxMs;
    int _penDepth;
    unsigned long long _penCtxWaitCount;
    double _penCtxWaitMs;
    double _penCtxWaitMaxMs;
    GlSwitch _glSwitch;
    bool _gpuActive;
    int _gpuListsDepth;
    std::size_t _gpuNext;
    const void* _gpuContext;
    std::vector<GpuMark> _gpuMarks;
    std::map<const void*, std::vector<unsigned int>> _gpuPools;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_OverlayDrawProbe_h
