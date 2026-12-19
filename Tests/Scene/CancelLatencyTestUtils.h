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

#ifndef NATRON_TESTS_SCENE_CANCELLATENCYTESTUTILS_H
#define NATRON_TESTS_SCENE_CANCELLATENCYTESTUTILS_H

// Include after Python.h and UsdIncludes.h, as the tests that use it do.

#include <atomic>
#include <chrono>
#include <memory>
#include <string>

#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"

namespace CancelLatencyTestUtils {
// What an aborted render did.
struct Aborted {
    bool rendered = false;
    // Whether the abort was asked for, and how long after that render() returned.
    bool abortSeen = false;
    double seconds = 0.;
    std::string error;
};

/**
 * Renders request, aborted abortAfterMs into its first pass: after the first Hydra render call, which
 * the render fault hook sees, so that the time a fresh engine takes to be made is not counted.
 **/
inline Aborted
renderAbortedIntoFirstPass(NATRON_NAMESPACE::HydraRender::Request request,
                           int abortAfterMs)
{
    typedef std::chrono::steady_clock Clock;
    // Shared with the hook, which a render thread may still be running when this returns.
    const std::shared_ptr<std::atomic<bool>> passStarted = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<std::atomic<Clock::rep>> passStartedAt = std::make_shared<std::atomic<Clock::rep>>(0);
    NATRON_NAMESPACE::RenderDelegates::setRenderFaultHook([passStarted, passStartedAt]() {
        if (!passStarted->load()) {
            passStartedAt->store(Clock::now().time_since_epoch().count());
            passStarted->store(true);
        }
    });
    Aborted aborted;
    Clock::time_point abortedAt;
    request.aborted = [&]() {
        if (!aborted.abortSeen && passStarted->load()) {
            const Clock::time_point started { Clock::duration(passStartedAt->load()) };
            if (Clock::now() - started > std::chrono::milliseconds(abortAfterMs)) {
                aborted.abortSeen = true;
                abortedAt = Clock::now();
            }
        }

        return aborted.abortSeen;
    };
    NATRON_NAMESPACE::HydraRender::Result result;
    aborted.rendered = NATRON_NAMESPACE::HydraRender::render(request, &result, &aborted.error);
    const Clock::time_point returnedAt = Clock::now();
    NATRON_NAMESPACE::RenderDelegates::setRenderFaultHook(nullptr);
    if (aborted.abortSeen) {
        aborted.seconds = std::chrono::duration<double>(returnedAt - abortedAt).count();
    }

    return aborted;
}
} // namespace CancelLatencyTestUtils

#endif // NATRON_TESTS_SCENE_CANCELLATENCYTESTUTILS_H
