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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "StormFrameCheck.h"

#include <algorithm>
#include <cstdio>

NATRON_NAMESPACE_ENTER

namespace StormFrameCheck {
namespace {
    std::string
    number(double value,
           const char* format)
    {
        char text[64];
        std::snprintf(text, sizeof(text), format, value);

        return text;
    }

    Verdict
    failure(ReasonEnum reason,
            const std::string& message)
    {
        Verdict verdict;
        verdict.valid = false;
        verdict.reason = reason;
        verdict.message = message;

        return verdict;
    }
} // anon namespace

PairEnum
checkPair(const TimerPair& pair)
{
    if ((pair.begin == 0) || (pair.end == 0)) {
        return ePairZeroStamp;
    }
    if (pair.end < pair.begin) {
        return ePairEndBeforeBegin;
    }
    const double ms = double(pair.end - pair.begin) * 1e-6;
    if (ms > kMaxSpanMs) {
        return ePairTooLong;
    }
    if ((pair.wallMs >= 0.) && (ms > pair.wallMs * kWallSlackRatio + kWallSlackMs)) {
        return ePairOverWall;
    }

    return ePairValid;
}

double
pairMs(const TimerPair& pair)
{
    return double(pair.end - pair.begin) * 1e-6;
}

const char*
pairProblem(PairEnum verdict)
{
    switch (verdict) {
    case ePairValid:
        break;
    case ePairZeroStamp:
        return "a GPU timestamp was never written";
    case ePairEndBeforeBegin:
        return "a GPU timer span ends before it begins";
    case ePairTooLong:
        return "a GPU timer span is longer than any frame";
    case ePairOverWall:
        return "a GPU timer span is longer than the time the frame took";
    }

    return "";
}

Verdict
check(const Frame& frame)
{
    if (frame.resetStatus != kGlNoError) {
        Verdict verdict;
        switch (frame.resetStatus) {
        case kGlGuiltyContextReset:
            verdict = failure(eReasonContextReset, "the graphics driver reset the GPU context this view draws in, as its draws did not finish in time or faulted");
            break;
        case kGlInnocentContextReset:
            verdict = failure(eReasonContextReset, "the graphics driver reset the GPU context this view draws in, for another context's work");
            verdict.innocent = true;
            break;
        default:
            verdict = failure(eReasonContextReset, "the graphics driver reset the GPU context this view draws in");
            break;
        }
        verdict.contextLost = true;

        return verdict;
    }
    bool outOfMemory = false;
    for (unsigned code : frame.glErrors) {
        if (code == kGlContextLost) {
            Verdict verdict = failure(eReasonContextLost, "the GPU context this view draws in was lost (GL_CONTEXT_LOST)");
            verdict.contextLost = true;

            return verdict;
        }
        outOfMemory = outOfMemory || (code == kGlOutOfMemory);
    }
    if (outOfMemory) {
        return failure(eReasonOutOfMemory, "the GPU ran out of memory (GL_OUT_OF_MEMORY)");
    }
    if (frame.fenceResult == kGlWaitFailed) {
        return failure(eReasonFenceFailed, "waiting for the GPU to finish the frame failed (GL_WAIT_FAILED)");
    }
    if (frame.fenceOverdue) {
        return failure(eReasonFenceOverdue, "the GPU did not finish the frame within " + number(frame.fenceLimitMs / 1000., "%.0f") + " s");
    }
    double gpuMs = 0.;
    for (const TimerPair& pair : frame.gpuSpans) {
        const PairEnum verdict = checkPair(pair);
        if (verdict != ePairValid) {
            return failure(eReasonTimerInvalid, pairProblem(verdict));
        }
        gpuMs += pairMs(pair);
    }
    if (!frame.gpuSpans.empty() && (frame.trianglesSubmitted > 0.)) {
        // A millisecond of slack, so that a span the timer's resolution rounds to nothing passes.
        if (frame.trianglesSubmitted > kMaxTrianglesPerGpuSecond * (gpuMs + 1.) * 1e-3) {
            return failure(eReasonThroughputImplausible, "the GPU reported drawing " + number(frame.trianglesSubmitted, "%.3g") + " triangles in " + number(gpuMs, "%.3g") + " ms, faster than any GPU can");
        }
    }
    if (frame.itemsDrawn >= 0.) {
        if ((frame.itemsDrawn >= kMaxCount) || ((frame.itemsSubmitted >= 0.) && (frame.itemsDrawn > frame.itemsSubmitted))) {
            return failure(eReasonCounterInvalid, "Hydra's count of items drawn (" + number(frame.itemsDrawn, "%.0f") + ") is invalid");
        }
    }

    return Verdict();
}

void
FailureHold::failed(const DrawStateKey& key,
                    Clock::time_point at,
                    bool innocent)
{
    if (innocent) {
        return;
    }
    _held = true;
    _key = key;
    _at = at;
    ++_failures;
}

void
FailureHold::drawn()
{
    _held = false;
    _failures = 0;
}

bool
FailureHold::holds(const DrawStateKey& key,
                   Clock::time_point at) const
{
    if (!_held) {
        return false;
    }
    if (key == _key) {
        return true;
    }

    return at < retryAt();
}

FailureHold::Clock::duration
FailureHold::retryDelay(int failures)
{
    if (failures <= 1) {
        return Clock::duration::zero();
    }
    const int doublings = (std::min)(failures - 2, 5);

    return (std::min)(Clock::duration(std::chrono::seconds(1 << doublings)), Clock::duration(std::chrono::seconds(30)));
}
} // namespace StormFrameCheck

NATRON_NAMESPACE_EXIT
