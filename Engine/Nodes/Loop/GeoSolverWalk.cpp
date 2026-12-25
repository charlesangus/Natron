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

#include "GeoSolverWalk.h"

#include <iterator>

#include <QtCore/QCoreApplication>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Cache.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"

NATRON_NAMESPACE_ENTER

GeoSolverWalks::GeoSolverWalks(EffectInstance* effect)
    : _effect(effect)
{
}

std::shared_ptr<std::timed_mutex>
GeoSolverWalks::walkMutex(const GeoSimSeries& series)
{
    std::lock_guard<std::mutex> lock(_walksMutex);

    for (std::map<GeoSimSeries, std::shared_ptr<std::timed_mutex>>::iterator it = _walks.begin(); it != _walks.end();) {
        // Nobody walks a series whose mutex only this map holds.
        it = ((it->second.use_count() == 1) && !(it->first == series)) ? _walks.erase(it) : std::next(it);
    }
    std::shared_ptr<std::timed_mutex>& walk = _walks[series];
    if (!walk) {
        walk = std::make_shared<std::timed_mutex>();
    }

    return walk;
}

StatusEnum
GeoSolverWalks::endCancelledRender(std::string* errorMessage)
{
    bool userInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;

    // Reported as a failure, the cancel would send a caller that pulls the frame twice in one
    // render, such as GeoToUSD's source preparation and then its render, into a walk again.
    if (_effect->getAbortState(&userInteraction, &abortInfo, &treeRoot) && abortInfo) {
        _cancelledRender = abortInfo->getRenderSequence();
        abortInfo->setAborted();
    }
    if (_effect->aborted()) {
        return eStatusFailed;
    }
    if (errorMessage) {
        *errorMessage = _effect->getScriptName_mt_safe() + ": " + QCoreApplication::translate("GeoSolverWalks", "the solve was cancelled.").toStdString();
    }

    return eStatusFailed;
}

bool
GeoSolverWalks::wasCancelledInThisRender() const
{
    bool userInteraction = false;
    AbortableRenderInfoPtr abortInfo;
    EffectInstancePtr treeRoot;

    return _effect->getAbortState(&userInteraction, &abortInfo, &treeRoot) && abortInfo && (abortInfo->getRenderSequence() == _cancelledRender);
}

void
GeoSolverWalks::notifyKeptFramesChanged(int frame)
{
    if (!appPTR || appPTR->isBackground()) {
        return;
    }
    const CacheSignalEmitterPtr emitter = appPTR->getOrActivateViewerCacheSignalEmitter();
    if (emitter) {
        // The timelines rebuild their whole cache line on any entry signal.
        emitter->emitAddedEntry(frame);
    }
}

GeoSolverWalks::Progress::Progress(GeoSolverWalks* walks,
                                   bool notifyKeptFrames)
    : _walks(walks)
    , _notifyKeptFrames(notifyKeptFrames)
    , _app(walks->_effect->getApp())
    , _node(walks->_effect->getNode())
    , _mainThread(!qApp || (QThread::currentThread() == qApp->thread()))
{
}

GeoSolverWalks::Progress::~Progress()
{
    if (_unreportedFrame) {
        GeoSolverWalks::notifyKeptFramesChanged(*_unreportedFrame);
    }
    if (!_held) {
        return;
    }
    const AppInstancePtr app = _app.lock();
    const NodePtr node = _node.lock();
    if (app && node) {
        app->progressEnd(node);
    }
    _walks->_progressShown = false;
}

void
GeoSolverWalks::Progress::start(const std::string& message)
{
    const AppInstancePtr app = _app.lock();
    const NodePtr node = _node.lock();
    bool expected = false;

    if (!app || !node || !_walks->_progressShown.compare_exchange_strong(expected, true)) {
        return;
    }
    _held = true;
    // From another thread the task is registered later, when the main thread gets to it: until
    // then an update finds none, which is no cancel.
    _registered = _mainThread;
    app->progressStart(node, message, std::string(), true);
}

bool
GeoSolverWalks::Progress::due()
{
    const Clock::time_point now = Clock::now();

    if (!_mainThread && ((now - _lastReport) < kReportInterval)) {
        return false;
    }
    _lastReport = now;

    return true;
}

bool
GeoSolverWalks::Progress::solved(int frame,
                                 double progress)
{
    if (_cancelled) {
        return false;
    }
    if (_notifyKeptFrames) {
        _unreportedFrame = frame;
    }
    if (!due()) {
        return true;
    }
    if (_unreportedFrame) {
        GeoSolverWalks::notifyKeptFramesChanged(*_unreportedFrame);
        _unreportedFrame.reset();
    }

    return update(progress);
}

bool
GeoSolverWalks::Progress::poll(double progress)
{
    if (_cancelled) {
        return false;
    }
    if (!_held || !due()) {
        return true;
    }

    return update(progress);
}

bool
GeoSolverWalks::Progress::update(double progress)
{
    const AppInstancePtr app = _app.lock();
    const NodePtr node = _node.lock();

    if (!_held || !app || !node) {
        return true;
    }
    if (app->progressUpdate(node, progress)) {
        _registered = true;

        return true;
    }
    _cancelled = _registered;

    return !_cancelled;
}

NATRON_NAMESPACE_EXIT
