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

#ifndef Engine_Nodes_Scene_MoonRayStall_h
#define Engine_Nodes_Scene_MoonRayStall_h

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/value.h>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

namespace HydraStall {

// How long a MoonRay session may hold its progress still, mid-render, before it is taken to have
// stopped answering: its engine is made once again, and a second such silence fails the render.
// Any change in what it reports, its progress, clock or status, starts the wait over, so a slow
// render that moves on never meets it. It applies once the session has sent a frame;
// NATRON_DELEGATE_STALL_S overrides it, in seconds.
const std::chrono::seconds kDelegateStall(30);

// The same, for a session that has sent no frame yet and is neither waiting for its engine nor
// loading its scene: one whose session is being made, or that holds still in its render prep.
// NATRON_DELEGATE_STARTUP_STALL_S overrides it, in seconds.
const std::chrono::seconds kDelegateStartupStall(60);

// The same, for a session hdMoonray still reports as waiting for its engine. Arras holds the scene
// back until every computation of the session is configured, which sets options and reads no
// scene, so the wait does not grow with the scene: a session waiting longer has a render process
// stuck before it could start. NATRON_DELEGATE_ENGINE_STALL_S overrides it, in seconds.
const std::chrono::seconds kDelegateEngineStall(60);

// hdMoonray's renderProgressAnnotation while its Arras session is connected but not ready.
const char* const kMoonRayWaitingForEngine = "Waiting for engine";

// hdMoonray's renderProgressAnnotation once it has sent the scene, until its render prep reports.
// The render process sends nothing while it decodes the scene, which takes as long as the scene is
// heavy, so no silence then is long enough to call it stuck: the wait is unbounded, and a render
// that must end sooner is cancelled. A render process that dies is still caught, as Arras reports
// the session stopped, which changes the annotation.
const char* const kMoonRayLoadingScene = "Loading scene";

inline std::chrono::milliseconds
stallBoundOf(const char* variable,
             std::chrono::milliseconds fallback)
{
    const char* env = std::getenv(variable);
    if (env && *env) {
        char* end = nullptr;
        const double seconds = std::strtod(env, &end);
        if ((end != env) && (seconds > 0.)) {
            return std::chrono::milliseconds((long long)std::ceil(seconds * 1000.));
        }
    }

    return fallback;
}

inline std::string
delegateStallError(std::chrono::milliseconds bound,
                   bool framed,
                   bool waitingForEngine,
                   const std::string& loggedErrors)
{
    char seconds[32];
    std::snprintf(seconds, sizeof(seconds), "%g", std::chrono::duration<double>(bound).count());
    std::string what;
    if (waitingForEngine) {
        what = std::string("MoonRay's render engine never came ready: its session was made again after it went silent, and the new render process sent nothing for ") + seconds + " s.";
    } else if (!framed) {
        what = std::string("MoonRay's render session was made again after it went silent, and the new session sent no frame within ") + seconds + " s.";
    } else {
        what = std::string("MoonRay's render session stopped answering: it was made again after it went silent, and the new session's progress held still for ") + seconds + " s.";
    }

    return loggedErrors.empty() ? what : what + "\nMoonRay logged:\n" + loggedErrors;
}

inline double
realStatOf(const PXR_NS::VtDictionary& stats,
           const char* key)
{
    const PXR_NS::VtDictionary::const_iterator value = stats.find(key);
    if (value == stats.end()) {
        return -1.;
    }
    if (value->second.IsHolding<float>()) {
        return value->second.UncheckedGet<float>();
    }
    if (value->second.IsHolding<double>()) {
        return value->second.UncheckedGet<double>();
    }

    return -1.;
}

// MoonRay's progress in percent, -1 when its stats carry none. hdMoonray moves it only when an image
// arrives from the render process, so a new value means a new image; but not every new image moves
// it. MoonRay counts camera samples as done once they are queued for shading, and its vectorized
// engine queues up to a thousand per thread ahead of the shading: on a small image the count can
// reach the whole frame's while most of it is still being shaded and sent.
inline double
moonRayPercentOf(const PXR_NS::VtDictionary& stats)
{
    return realStatOf(stats, "percentDone");
}

// Whether MoonRay's stats show a frame from its render process: hdMoonray's percentDone stays 0 until
// the first one arrives.
inline bool
moonRayProgressed(const PXR_NS::VtDictionary& stats)
{
    return moonRayPercentOf(stats) > 0.;
}

/**
 * Whether a MoonRay session's progress has held still for its bound: its render stats, read after
 * every pass, the same all along. The wait starts at the first read after a reset. Until a read
 * shows a frame its bound is the engine one while hdMoonray waits for its engine, none while it
 * loads the scene, and the startup one otherwise; the mid-render one from the first frame on.
 **/
class ProgressStall {
public:
    void reset()
    {
        _known = false;
        _framed = false;
        _waitingForEngine = false;
        _bounded = true;
    }

    bool stalled(const PXR_NS::VtDictionary& stats,
                 std::chrono::steady_clock::time_point now)
    {
        if (!_known || (stats != _stats)) {
            _known = true;
            _stats = stats;
            _since = now;
            _framed = _framed || moonRayProgressed(stats);
            _waitingForEngine = !_framed && annotated(stats, kMoonRayWaitingForEngine);
            _bounded = _framed || !annotated(stats, kMoonRayLoadingScene);
            if (_framed) {
                _bound = stallBoundOf("NATRON_DELEGATE_STALL_S", kDelegateStall);
            } else if (_waitingForEngine) {
                _bound = stallBoundOf("NATRON_DELEGATE_ENGINE_STALL_S", kDelegateEngineStall);
            } else {
                _bound = stallBoundOf("NATRON_DELEGATE_STARTUP_STALL_S", kDelegateStartupStall);
            }

            return false;
        }

        return _bounded && (now - _since >= _bound);
    }

    // Whether a read since the last reset showed a frame, so that the mid-render bound applies.
    bool framed() const
    {
        return _framed;
    }

    std::chrono::milliseconds bound() const
    {
        return _bound;
    }

    // Whether the stats held still are of a session still waiting for its engine.
    bool waitingForEngine() const
    {
        return _waitingForEngine;
    }

    static bool annotated(const PXR_NS::VtDictionary& stats,
                          const char* status)
    {
        const PXR_NS::VtDictionary::const_iterator annotation = stats.find("renderProgressAnnotation");

        return (annotation != stats.end()) && annotation->second.IsHolding<std::string>() && (annotation->second.UncheckedGet<std::string>() == status);
    }

private:
    bool _known = false;
    bool _framed = false;
    bool _waitingForEngine = false;
    bool _bounded = true;
    PXR_NS::VtDictionary _stats;
    std::chrono::steady_clock::time_point _since;
    std::chrono::milliseconds _bound = kDelegateStartupStall;
};

enum class StallVerdict {
    Waiting,
    Remake,
    Fail,
};

/**
 * A ProgressStall that allows one remake: the first stall asks for the engine to be made again,
 * the next one before clearRemake() fails the render. One remake tells a session that went silent
 * once from a render process that cannot start at all, and a second gains nothing but time.
 * The caller resets the wait when its new engine is made; a render that ends, or one for new
 * edits, clears the remake.
 **/
class RemakeOnceStall {
public:
    StallVerdict read(const PXR_NS::VtDictionary& stats,
                      std::chrono::steady_clock::time_point now)
    {
        if (!_stall.stalled(stats, now)) {
            return StallVerdict::Waiting;
        }
        if (_remade) {
            return StallVerdict::Fail;
        }
        _remade = true;

        return StallVerdict::Remake;
    }

    void reset()
    {
        _stall.reset();
    }

    void clearRemake()
    {
        _remade = false;
    }

    bool remade() const
    {
        return _remade;
    }

    bool framed() const
    {
        return _stall.framed();
    }

    std::chrono::milliseconds bound() const
    {
        return _stall.bound();
    }

    std::string failure(const std::string& loggedErrors) const
    {
        return delegateStallError(_stall.bound(), _stall.framed(), _stall.waitingForEngine(), loggedErrors);
    }

private:
    ProgressStall _stall;
    bool _remade = false;
};
} // namespace HydraStall

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_MoonRayStall_h
