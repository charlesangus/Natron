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

#ifndef Engine_Nodes_Loop_GeoSolverWalk_h
#define Engine_Nodes_Loop_GeoSolverWalk_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Loop/GeoSimCache.h"
#include "Global/Enums.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What the frame walks of one solver node share: one walk of a series at a time, one walk
 * showing its progress in the progress panel, and the render whose walk the user cancelled there.
 **/
class GeoSolverWalks {
public:
    explicit GeoSolverWalks(EffectInstance* effect);

    GeoSolverWalks(const GeoSolverWalks&) = delete;
    GeoSolverWalks& operator=(const GeoSolverWalks&) = delete;

    /** @brief The mutex a walk of series holds while it solves. */
    std::shared_ptr<std::timed_mutex> walkMutex(const GeoSimSeries& series);

    /**
     * @brief Ends the render that asked for the frame whose solve the user cancelled as aborted,
     * so that no caller asks for that frame again in the same render. A render that cannot be
     * aborted fails instead, and asks for no walk of its own again (wasCancelledInThisRender()).
     **/
    StatusEnum endCancelledRender(std::string* errorMessage);

    /** @brief Whether the user cancelled a walk of the render running on this thread. */
    bool wasCancelledInThisRender() const WARN_UNUSED_RETURN;

    /** @brief Tells the timelines the frames a solver keeps changed. */
    static void notifyKeptFramesChanged(int frame);

    /**
     * @brief Shows a walk's progress in the progress panel, cancellable, while no other walk of
     * the node shows its own, and with notifyKeptFrames tells the timelines of the frames it
     * keeps. Off the main thread both are reported at most once per kReportInterval, so a walk of
     * many quick frames does not flood the GUI thread with progress-bar repaints and cache-line
     * rebuilds. On it, each report is also where the GUI gets to process its events, so every
     * report goes through.
     **/
    class Progress {
    public:
        Progress(GeoSolverWalks* walks,
                 bool notifyKeptFrames);
        ~Progress();

        Progress(const Progress&) = delete;
        Progress& operator=(const Progress&) = delete;

        void start(const std::string& message);

        /** @brief After each solved frame. False once the user cancelled, which is seen at the next report. */
        bool solved(int frame,
                    double progress) WARN_UNUSED_RETURN;

        /** @brief Within a frame. False once the user cancelled, which is seen at the next report. */
        bool poll(double progress) WARN_UNUSED_RETURN;

        bool cancelled() const WARN_UNUSED_RETURN
        {
            return _cancelled;
        }

    private:
        using Clock = std::chrono::steady_clock;
        static constexpr std::chrono::milliseconds kReportInterval { 100 };

        bool due();
        bool update(double progress);

        GeoSolverWalks* _walks;
        const bool _notifyKeptFrames;
        AppInstanceWPtr _app;
        NodeWPtr _node;
        const bool _mainThread;
        bool _held = false;
        bool _registered = false;
        bool _cancelled = false;
        Clock::time_point _lastReport = Clock::now();
        std::optional<int> _unreportedFrame;
    };

private:
    EffectInstance* _effect;
    std::atomic<bool> _progressShown { false };
    // The render sequence of the last render whose walk the user cancelled, 0 if none.
    std::atomic<U64> _cancelledRender { 0 };
    std::mutex _walksMutex;
    std::map<GeoSimSeries, std::shared_ptr<std::timed_mutex>> _walks;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Loop_GeoSolverWalk_h
