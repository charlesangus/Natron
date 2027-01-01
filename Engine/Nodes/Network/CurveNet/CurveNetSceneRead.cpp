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

#include "CurveNetSceneRead.h"

#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <sstream>
#include <thread>

#include <QThread>
#include <QThreadPool>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
const std::chrono::milliseconds kCancelPoll(5);

class PoolSlotRelease {
public:
    PoolSlotRelease()
        : _released(QThreadPool::globalInstance()->contains(QThread::currentThread()))
    {
        if (_released) {
            QThreadPool::globalInstance()->releaseThread();
        }
    }

    ~PoolSlotRelease()
    {
        if (_released) {
            QThreadPool::globalInstance()->reserveThread();
        }
    }

    PoolSlotRelease(const PoolSlotRelease&) = delete;
    PoolSlotRelease& operator=(const PoolSlotRelease&) = delete;

private:
    const bool _released;
};

std::string
frameText(double frame)
{
    std::ostringstream text;
    text << frame;

    return text.str();
}

struct Handoff {
    std::mutex mutex;
    std::condition_variable finished;
    bool done = false;
    bool succeeded = false;
    std::string error;
};

// The source's effect, or false with an error naming it.
bool
sourceEffect(const NodePtr& source,
             EffectInstancePtr* effect,
             std::string* error)
{
    *effect = source ? source->getEffectInstance() : EffectInstancePtr();
    if (!*effect) {
        *error = "There is no node to read";

        return false;
    }

    return true;
}

bool
finishEvaluation(EffectInstance::RenderRoIRetCode code,
                 const NodePtr& source,
                 double frame,
                 const AbortableRenderInfoPtr& abortInfo,
                 const std::string& what,
                 const std::string& message,
                 std::string* error)
{
    if (code == EffectInstance::eRenderRoIRetCodeOk) {
        return true;
    }
    if (abortInfo && abortInfo->isAborted()) {
        error->clear();

        return false;
    }
    *error = "The " + what + " of " + source->getFullyQualifiedName() + " does not evaluate at frame " + frameText(frame) + (message.empty() ? std::string() : ": " + message);

    return false;
}
} // namespace

bool
runCurveNetCookWork(const CurveNetCookContext& context,
                    const std::function<bool(const AbortableRenderInfoPtr& abortInfo, std::string* error)>& work,
                    std::string* error)
{
    if (context.isCancelled()) {
        error->clear();

        return false;
    }

    Handoff handoff;
    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::thread worker([&handoff, &work, abortInfo]() {
        bool succeeded = false;
        std::string message;
        try {
            const EffectInstance::InheritedAbortScope lent(true, abortInfo, EffectInstancePtr());
            succeeded = work(abortInfo, &message);
        } catch (const std::exception& e) {
            succeeded = false;
            message = e.what();
        } catch (...) {
            succeeded = false;
            message = "an unknown error occurred";
        }
        std::lock_guard<std::mutex> lock(handoff.mutex);
        handoff.succeeded = succeeded;
        handoff.error = message;
        handoff.done = true;
        handoff.finished.notify_all();
    });

    bool cancelled = false;
    {
        PoolSlotRelease release;
        std::unique_lock<std::mutex> lock(handoff.mutex);
        while (!handoff.done) {
            if (!cancelled && context.isCancelled()) {
                cancelled = true;
                abortInfo->setAborted();
            }
            handoff.finished.wait_for(lock, kCancelPoll);
        }
    }
    worker.join();

    if (cancelled || context.isCancelled()) {
        error->clear();

        return false;
    }
    if (!handoff.succeeded) {
        *error = handoff.error;

        return false;
    }

    return true;
} // runCurveNetCookWork

bool
evaluateCurveNetScene(const NodePtr& source,
                      double frame,
                      const AbortableRenderInfoPtr& abortInfo,
                      ScenePayload* scene,
                      std::string* error)
{
    EffectInstancePtr effect;
    if (!sourceEffect(source, &effect, error)) {
        return false;
    }
    if (!effect->producesSceneData()) {
        *error = source->getFullyQualifiedName() + " has no scene";

        return false;
    }
    std::string message;
    const EffectInstance::RenderRoIRetCode code = effect->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0), SceneEvaluationContext(), abortInfo), scene, &message);

    return finishEvaluation(code, source, frame, abortInfo, "scene", message, error);
}

bool
evaluateCurveNetGeometry(const NodePtr& source,
                         double frame,
                         const AbortableRenderInfoPtr& abortInfo,
                         GeoDetailConstPtr* detail,
                         std::string* error)
{
    EffectInstancePtr effect;
    if (!sourceEffect(source, &effect, error)) {
        return false;
    }
    if (!effect->producesGeometryData()) {
        *error = source->getFullyQualifiedName() + " has no geometry";

        return false;
    }
    std::string message;
    const EffectInstance::RenderRoIRetCode code = effect->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(frame, ViewIdx(0)), detail, &message);
    if (!finishEvaluation(code, source, frame, abortInfo, "geometry", message, error)) {
        return false;
    }
    if (!*detail) {
        *error = "The geometry of " + source->getFullyQualifiedName() + " does not evaluate at frame " + frameText(frame);

        return false;
    }

    return true;
}

bool
readCurveNetScene(const NodePtr& source,
                  double frame,
                  const CurveNetCookContext& context,
                  ScenePayload* scene,
                  std::string* error)
{
    return runCurveNetCookWork(context, [&](const AbortableRenderInfoPtr& abortInfo, std::string* failure) { return evaluateCurveNetScene(source, frame, abortInfo, scene, failure); }, error);
}

bool
readCurveNetGeometry(const NodePtr& source,
                     double frame,
                     const CurveNetCookContext& context,
                     GeoDetailConstPtr* detail,
                     std::string* error)
{
    return runCurveNetCookWork(context, [&](const AbortableRenderInfoPtr& abortInfo, std::string* failure) { return evaluateCurveNetGeometry(source, frame, abortInfo, detail, failure); }, error);
}

NATRON_NAMESPACE_EXIT
