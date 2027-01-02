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

#ifndef NATRON_GUI_STORMFRAMECHECK_H
#define NATRON_GUI_STORMFRAMECHECK_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief Whether a Storm frame really drew, from what GL and Hydra report after it.
 *
 * A driver that resets a GPU channel it could not preempt leaves a context created without
 * robustness silently dead: GL calls do nothing, glGetError stays GL_NO_ERROR, timer queries read
 * back stale stamps or garbage, and Hydra's counters, kept on the CPU, look sane. So the reset
 * status of a robust context comes first, then the errors a lost context or an exhausted GPU
 * raise, then the fence, and last, when the GPU timers run, whether their spans are possible at
 * all. A frame that passes may still be a silent drop; only refusing oversized draws covers that.
 *
 * Pure: the GL enum values are spelled out here, so that this needs no GL header.
 **/
namespace StormFrameCheck {
const unsigned kGlNoError = 0;
const unsigned kGlOutOfMemory = 0x0505;
const unsigned kGlContextLost = 0x0507;
const unsigned kGlGuiltyContextReset = 0x8253;
const unsigned kGlInnocentContextReset = 0x8254;
const unsigned kGlUnknownContextReset = 0x8255;
const unsigned kGlAlreadySignaled = 0x911A;
const unsigned kGlTimeoutExpired = 0x911B;
const unsigned kGlConditionSatisfied = 0x911C;
const unsigned kGlWaitFailed = 0x911D;

// Longer than any frame: a span over it is a stamp that wrapped or was never written.
const double kMaxSpanMs = 1e6;
// Hydra's counters are 32-bit on the way: a count at or over this is garbage.
const double kMaxCount = 4294967296.;
// Some 60 times the 1.7 Gtri/s an RTX 3090 draws Storm's instanced meshes at; no GPU draws faster.
const double kMaxTrianglesPerGpuSecond = 1e11;
// Clock domains: the GPU's timestamps and the steady clock drift apart by this much at most.
const double kWallSlackMs = 1.;
const double kWallSlackRatio = 1.05;

struct TimerPair {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    // Steady-clock ms from the begin stamp's submission to its read back; negative when unknown.
    // The GPU cannot have spent longer than that on what the pair spans.
    double wallMs = -1.;
};

enum PairEnum {
    ePairValid,
    ePairZeroStamp,
    ePairEndBeforeBegin,
    ePairTooLong,
    ePairOverWall
};

PairEnum checkPair(const TimerPair& pair);

// Of a pair checkPair() found valid.
double pairMs(const TimerPair& pair);

const char* pairProblem(PairEnum verdict);

struct Frame {
    // Reset status read after the frame; kGlNoError from a context without robustness.
    unsigned resetStatus = kGlNoError;
    // Whatever glGetError returned after the frame, in order; codes other than out of memory and
    // context lost are Storm's own sloppiness and do not fail a frame.
    std::vector<unsigned> glErrors;
    // glClientWaitSync's result for the frame's fence, 0 when none was asked; fenceOverdue when it
    // had not signalled within the limit.
    unsigned fenceResult = 0;
    bool fenceOverdue = false;
    double fenceLimitMs = 0.;
    // With the GPU timers on: the frame's Storm render spans, and the steady-clock ms the frame's
    // render calls took up to its read back.
    std::vector<TimerPair> gpuSpans;
    // Hydra's items drawn counter and the most the frame could draw; negative when not read or
    // not known.
    double itemsDrawn = -1.;
    double itemsSubmitted = -1.;
    double trianglesSubmitted = -1.;
};

enum ReasonEnum {
    eReasonNone,
    eReasonContextReset,
    eReasonContextLost,
    eReasonOutOfMemory,
    eReasonFenceFailed,
    eReasonFenceOverdue,
    eReasonTimerInvalid,
    eReasonThroughputImplausible,
    eReasonCounterInvalid
};

struct Verdict {
    bool valid = true;
    ReasonEnum reason = eReasonNone;
    // The context went with the frame: the engine cannot be made again in it.
    bool contextLost = false;
    // Another context's work reset the GPU: this frame's draw state is not to blame.
    bool innocent = false;
    std::string message;
};

Verdict check(const Frame& frame);

/**
 * @brief The draw state a frame was drawn at, as far as whether it draws the same again goes:
 * the camera is not part of it, as an oversized draw stays oversized wherever it is seen from.
 **/
struct DrawStateKey {
    std::uint64_t stageEdits = 0;
    std::uint64_t loadEdits = 0;
    std::uint64_t drawChanges = 0;
    int drawMode = 0;
    std::string renderer;

    bool operator==(const DrawStateKey& other) const
    {
        return (stageEdits == other.stageEdits) && (loadEdits == other.loadEdits) && (drawChanges == other.drawChanges) && (drawMode == other.drawMode) && (renderer == other.renderer);
    }

    bool operator!=(const DrawStateKey& other) const { return !(*this == other); }
};

/**
 * @brief Keeps Storm from drawing again a draw state whose frame failed: a failure that resets the
 * GPU costs seconds and would repeat on every frame of the same state. A change of the draw state
 * lets the next frame draw at once after the first failure; after consecutive failures with no
 * frame drawn between them, a change lets it draw only once a delay, doubling with each failure,
 * is over, so that states that change by themselves cannot loop through failures and rebuilds.
 * An innocent failure holds nothing. Not thread-safe.
 **/
class FailureHold {
public:
    using Clock = std::chrono::steady_clock;

    void failed(const DrawStateKey& key,
                Clock::time_point at,
                bool innocent);

    // A frame drew valid.
    void drawn();

    bool holds(const DrawStateKey& key,
               Clock::time_point at) const;

    // A failure is held, whatever the key now.
    bool active() const { return _held; }

    int consecutiveFailures() const { return _failures; }

    // When a changed draw state may draw, once held.
    Clock::time_point retryAt() const { return _at + retryDelay(_failures); }

    // How long after the last of failures a changed draw state waits.
    static Clock::duration retryDelay(int failures);

private:
    bool _held = false;
    DrawStateKey _key;
    Clock::time_point _at;
    int _failures = 0;
};
} // namespace StormFrameCheck

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_STORMFRAMECHECK_H
