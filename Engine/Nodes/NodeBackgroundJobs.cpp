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

#include "NodeBackgroundJobs.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QMetaObject>
#include <QtCore/QString>
#include <QtCore/QThreadPool>

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

namespace {

void
cancelJob(const NodeBackgroundJobs::Job& job)
{
    if (job) {
        job->store(true);
    }
}

} // namespace

NodeBackgroundJobs::NodeBackgroundJobs(EffectInstance* owner)
    : _owner(owner)
    , _state(std::make_shared<State>())
{
}

NodeBackgroundJobs::~NodeBackgroundJobs()
{
    cancelAll();
}

void
NodeBackgroundJobs::cancel(const KnobI* key)
{
    const auto superseded = _state->jobs.find(key);
    if (superseded == _state->jobs.end()) {
        return;
    }
    cancelJob(superseded->second);
    _state->jobs.erase(superseded);
}

void
NodeBackgroundJobs::cancelAll()
{
    for (const auto& job : _state->jobs) {
        cancelJob(job.second);
    }
    _state->jobs.clear();
}

NodeBackgroundJobs::Job
NodeBackgroundJobs::start(const KnobI* key)
{
    cancel(key);
    const Job job = std::make_shared<std::atomic<bool>>(false);
    _state->jobs[key] = job;

    return job;
}

bool
NodeBackgroundJobs::end(const KnobI* key,
                        const Job& job)
{
    const auto it = _state->jobs.find(key);
    if ((it == _state->jobs.end()) || (it->second != job)) {
        return false;
    }
    _state->jobs.erase(it);

    return true;
}

void
NodeBackgroundJobs::startRangeJob(const KnobButtonPtr& button,
                                  const KnobDoubleWPtr& rangeKnob,
                                  const RangeCompute& compute,
                                  const std::string& computing,
                                  const std::string& missing,
                                  const MessagePost& post)
{
    ExplainedRangeCompute explained;
    if (compute) {
        explained = [compute](const std::atomic<bool>* cancelled, std::array<double, 2>& range, std::string* /*missing*/) {
            return compute(cancelled, range);
        };
    }
    startRangeJob(button, rangeKnob, explained, computing, missing, post);
}

void
NodeBackgroundJobs::startRangeJob(const KnobButtonPtr& button,
                                  const KnobDoubleWPtr& rangeKnob,
                                  const ExplainedRangeCompute& compute,
                                  const std::string& computing,
                                  const std::string& missing,
                                  const MessagePost& post)
{
    startJob(button, rangeKnob, 0, rangeKnob, 1, compute, computing, missing, post);
}

void
NodeBackgroundJobs::startRangeJob(const KnobButtonPtr& button,
                                  const KnobDoubleWPtr& minKnob,
                                  const KnobDoubleWPtr& maxKnob,
                                  const ExplainedRangeCompute& compute,
                                  const std::string& computing,
                                  const std::string& missing,
                                  const MessagePost& post)
{
    startJob(button, minKnob, 0, maxKnob, 0, compute, computing, missing, post);
}

void
NodeBackgroundJobs::startJob(const KnobButtonPtr& button,
                             const KnobDoubleWPtr& lowKnob,
                             int lowDimension,
                             const KnobDoubleWPtr& highKnob,
                             int highDimension,
                             const ExplainedRangeCompute& compute,
                             const std::string& computing,
                             const std::string& missing,
                             const MessagePost& post)
{
    if (!button || !lowKnob.lock() || !highKnob.lock()) {
        return;
    }
    cancel(button.get());
    if (!compute || !QCoreApplication::instance()) {
        post(eMessageTypeInfo, missing);

        return;
    }
    const Job job = start(button.get());
    // A warning or error showing outlasts the job rather than being replaced by its progress.
    QString shown;
    int shownType = (int)eMessageTypeInfo;
    if (const NodePtr node = _owner->getNode()) {
        node->getPersistentMessage(&shown, &shownType, false);
    }
    if (shown.isEmpty() || (shownType == (int)eMessageTypeInfo)) {
        post(eMessageTypeInfo, computing);
    }
    const EffectInstanceWPtr weakOwner = _owner->shared_from_this();
    const std::weak_ptr<State> weakState = _state;
    const KnobI* key = button.get();
    const std::string label = button->getLabel();
    QThreadPool::globalInstance()->start([weakOwner, weakState, key, label, job, compute, lowKnob, lowDimension, highKnob, highDimension, computing, missing, post]() {
        std::array<double, 2> range = { 0., 0. };
        std::string explained;
        const bool found = compute(job.get(), range, &explained);
        if (job->load() || !QCoreApplication::instance()) {
            return;
        }
        const std::string why = explained.empty() ? missing : explained;
        QMetaObject::invokeMethod(QCoreApplication::instance(), [weakOwner, weakState, key, label, job, lowKnob, lowDimension, highKnob, highDimension, found, range, computing, why, post]() {
            const EffectInstancePtr owner = weakOwner.lock();
            const std::shared_ptr<State> state = weakState.lock();
            if (owner && state && !job->load()) {
                finishRangeJob(owner, state.get(), key, label, job, lowKnob, lowDimension, highKnob, highDimension, found, range, computing, why, post);
            } }, Qt::QueuedConnection);
    });
}

void
NodeBackgroundJobs::finishRangeJob(const EffectInstancePtr& owner,
                                   State* state,
                                   const KnobI* button,
                                   const std::string& label,
                                   const Job& job,
                                   const KnobDoubleWPtr& lowKnob,
                                   int lowDimension,
                                   const KnobDoubleWPtr& highKnob,
                                   int highDimension,
                                   bool found,
                                   const std::array<double, 2>& range,
                                   const std::string& computing,
                                   const std::string& missing,
                                   const MessagePost& post)
{
    const auto it = state->jobs.find(button);
    if ((it == state->jobs.end()) || (it->second != job)) {
        return;
    }
    state->jobs.erase(it);
    const NodePtr node = owner->getNode();
    if (!node || node->isBeingDestroyed() || !node->isActivated()) {
        return;
    }
    if (!found) {
        post(eMessageTypeInfo, missing);

        return;
    }
    QString shown;
    int shownType = (int)eMessageTypeInfo;
    node->getPersistentMessage(&shown, &shownType, false);
    if (shown == QString::fromUtf8(computing.c_str())) {
        post(eMessageTypeInfo, std::string());
    }
    const KnobDoublePtr low = lowKnob.lock();
    const KnobDoublePtr high = highKnob.lock();
    if (!low || !high) {
        return;
    }
    // The button's own undo step closed when its click returned, before this result arrived, so
    // the range gets a step of its own; without it the range has no undo entry at all.
    UndoStepGuard step(owner->getApp(), label);
    recordKnobEdit(low);
    if (high != low) {
        recordKnobEdit(high);
    }
    low->setValue(range[0], ViewSpec::all(), lowDimension);
    high->setValue(range[1], ViewSpec::all(), highDimension);
}

NATRON_NAMESPACE_EXIT
