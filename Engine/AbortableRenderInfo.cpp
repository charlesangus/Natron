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

#include "AbortableRenderInfo.h"

#include <atomic>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <QAtomicInt>
#include <QMutex>

#include "Engine/AbortWatchdog.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/ThreadPool.h"

NATRON_NAMESPACE_ENTER

typedef std::set<AbortableThread*> ThreadSet;

static std::atomic<U64> s_latestRenderSequence(0);
static std::atomic<U64> s_latestStartedRenderSequence(0);

struct AbortableRenderInfoPrivate {
    bool canAbort;
    QAtomicInt aborted;
    U64 age;
    U64 sequence;
    std::atomic<bool> superseded;
    std::atomic<bool> acceptsRefinement;
    std::atomic<bool> playbackFrame;
    std::atomic<bool> refining;
    // Under refiningSourcesMutex: each source's sample counts, and per effect whether its output was found refining
    // with the generation of refiningSources it was found under. A source only ever joins, so an answer of true holds
    // for good and one of false until the generation moves.
    mutable QMutex refiningSourcesMutex;
    std::map<const Node*, std::pair<int, int>> refiningSources;
    unsigned refiningGeneration;
    mutable std::map<const EffectInstance*, std::pair<bool, unsigned>> refiningOutputs;
    mutable QMutex threadsMutex;
    ThreadSet threadsForThisRender;
    QMutex keptAliveMutex;
    std::vector<std::shared_ptr<void>> keptAlive;

    AbortableRenderInfoPrivate(bool canAbort,
                               U64 age)
        : canAbort(canAbort)
        , aborted(0)
        , age(age)
        , sequence(++s_latestRenderSequence)
        , superseded(false)
        , acceptsRefinement(false)
        , playbackFrame(false)
        , refining(false)
        , refiningSourcesMutex()
        , refiningSources()
        , refiningGeneration(0)
        , refiningOutputs()
        , threadsMutex()
        , threadsForThisRender()
        , keptAliveMutex()
        , keptAlive()
    {
    }
};

AbortableRenderInfo::AbortableRenderInfo()
    : _imp(new AbortableRenderInfoPrivate(true, 0))
{
}

AbortableRenderInfo::AbortableRenderInfo(bool canAbort,
                                         U64 age)
    : _imp(new AbortableRenderInfoPrivate(canAbort, age))
{
}

AbortableRenderInfo::~AbortableRenderInfo()
{
}

void
AbortableRenderInfo::keepAliveWithRender(const std::shared_ptr<void>& object)
{
    QMutexLocker k(&_imp->keptAliveMutex);

    _imp->keptAlive.push_back(object);
}

U64
AbortableRenderInfo::getRenderAge() const
{
    return _imp->age;
}

U64
AbortableRenderInfo::getRenderSequence() const
{
    return _imp->sequence;
}

U64
AbortableRenderInfo::getLatestRenderSequence()
{
    return s_latestRenderSequence.load();
}

void
AbortableRenderInfo::markStarted()
{
    U64 seen = s_latestStartedRenderSequence.load();
    while ((seen < _imp->sequence) && !s_latestStartedRenderSequence.compare_exchange_weak(seen, _imp->sequence)) {
    }
}

U64
AbortableRenderInfo::getLatestStartedRenderSequence()
{
    return s_latestStartedRenderSequence.load();
}

void
AbortableRenderInfo::setSuperseded()
{
    _imp->superseded.store(true);
}

bool
AbortableRenderInfo::isSuperseded() const
{
    return _imp->superseded.load();
}

void
AbortableRenderInfo::setAcceptsRefinement()
{
    _imp->acceptsRefinement.store(true);
}

bool
AbortableRenderInfo::acceptsRefinement() const
{
    return _imp->acceptsRefinement.load();
}

void
AbortableRenderInfo::setPlaybackFrame()
{
    _imp->playbackFrame.store(true);
}

bool
AbortableRenderInfo::isPlaybackFrame() const
{
    return _imp->playbackFrame.load();
}

void
AbortableRenderInfo::markRefining(const Node* source,
                                  int samples,
                                  int targetSamples)
{
    if (source) {
        QMutexLocker k(&_imp->refiningSourcesMutex);
        const std::pair<std::map<const Node*, std::pair<int, int>>::iterator, bool> added = _imp->refiningSources.insert(std::make_pair(source, std::make_pair(samples, targetSamples)));
        if (added.second) {
            ++_imp->refiningGeneration;
        } else {
            added.first->second = std::make_pair(samples, targetSamples);
        }
    }
    _imp->refining.store(true);
}

bool
AbortableRenderInfo::isRefining() const
{
    return _imp->refining.load();
}

bool
AbortableRenderInfo::isRefiningSource(const Node* node) const
{
    if (!_imp->refining.load() || !node) {
        return false;
    }
    QMutexLocker k(&_imp->refiningSourcesMutex);

    return _imp->refiningSources.count(node) > 0;
}

bool
AbortableRenderInfo::refiningSamples(const Node* node,
                                     int* samples,
                                     int* targetSamples) const
{
    if (!_imp->refining.load() || !node) {
        return false;
    }
    QMutexLocker k(&_imp->refiningSourcesMutex);
    const std::map<const Node*, std::pair<int, int>>::const_iterator found = _imp->refiningSources.find(node);
    if (found == _imp->refiningSources.end()) {
        return false;
    }
    *samples = found->second.first;
    *targetSamples = found->second.second;

    return true;
}

bool
AbortableRenderInfo::isRefiningOutputOf(const EffectInstance* effect) const
{
    if (!_imp->refining.load() || !effect) {
        return false;
    }
    // Each effect's renderRoI() asks once its inputs have asked, so the walk mostly stops at an input already answered
    // rather than going over the whole graph upstream on every node of every pass. The mutex is not held across
    // getInput(), which takes the node's own locks.
    unsigned generation = 0;
    {
        QMutexLocker k(&_imp->refiningSourcesMutex);
        generation = _imp->refiningGeneration;
    }
    const auto known = [this, generation](const EffectInstance* current, bool* refining) {
        QMutexLocker k(&_imp->refiningSourcesMutex);
        if (_imp->refiningSources.count(current->getNode().get())) {
            *refining = true;

            return true;
        }
        const std::map<const EffectInstance*, std::pair<bool, unsigned>>::const_iterator found = _imp->refiningOutputs.find(current);
        if ((found == _imp->refiningOutputs.end()) || (!found->second.first && (found->second.second != generation))) {
            return false;
        }
        *refining = found->second.first;

        return true;
    };
    bool refining = false;
    std::set<const EffectInstance*> visited;
    std::vector<const EffectInstance*> pending(1, effect);
    while (!pending.empty() && !refining) {
        const EffectInstance* current = pending.back();
        pending.pop_back();
        if (!visited.insert(current).second) {
            continue;
        }
        bool answer = false;
        if (known(current, &answer)) {
            refining = answer;
            continue;
        }
        const int inputs = current->getNInputs();
        for (int i = 0; i < inputs; ++i) {
            const EffectInstancePtr input = current->getInput(i);
            if (input) {
                pending.push_back(input.get());
            }
        }
    }
    {
        QMutexLocker k(&_imp->refiningSourcesMutex);
        if (refining || (generation == _imp->refiningGeneration)) {
            _imp->refiningOutputs[effect] = std::make_pair(refining, generation);
        }
    }

    return refining;
}

bool
AbortableRenderInfo::canAbort() const
{
    return _imp->canAbort;
}

bool
AbortableRenderInfo::isAborted() const
{
    return (int)_imp->aborted > 0;
}

void
AbortableRenderInfo::setAborted()
{
    int abortedValue = _imp->aborted.fetchAndAddAcquire(1);

    if (abortedValue > 0) {
        return;
    }
    AbortWatchdog::watch(weak_from_this());
}

void
AbortableRenderInfo::registerThreadForRender(AbortableThread* thread)
{
    QMutexLocker k(&_imp->threadsMutex);

    _imp->threadsForThisRender.insert(thread);
}

bool
AbortableRenderInfo::unregisterThreadForRender(AbortableThread* thread)
{
    QMutexLocker k(&_imp->threadsMutex);
    ThreadSet::iterator found = _imp->threadsForThisRender.find(thread);

    if (found == _imp->threadsForThisRender.end()) {
        return false;
    }
    _imp->threadsForThisRender.erase(found);

    return true;
}

bool
AbortableRenderInfo::getStallReport(std::string* report) const
{
    struct ThreadAction {
        std::string threadName;
        std::string actionName;
        NodePtr node;
    };
    std::vector<ThreadAction> actions;
    {
        // A registered thread unregisters before it is destroyed, under this lock, so the pointers
        // are only valid while it is held. The nodes are inspected after it is released.
        QMutexLocker k(&_imp->threadsMutex);
        for (ThreadSet::const_iterator it = _imp->threadsForThisRender.begin(); it != _imp->threadsForThisRender.end(); ++it) {
            ThreadAction action;
            (*it)->getCurrentActionInfos(&action.actionName, &action.node);
            if (!action.node) {
                continue;
            }
            action.threadName = (*it)->getThreadName();
            actions.push_back(action);
        }
    }

    std::stringstream ss;
    for (std::size_t i = 0; i < actions.size(); ++i) {
        const NodePtr& node = actions[i].node;
        if (node->getEffectInstance()->isReader() || node->getEffectInstance()->isWriter()) {
            return false;
        }
        const std::string nodeName = node->getFullyQualifiedName();
        const std::string pluginId = node->getPluginID();

        ss << " - " << actions[i].threadName << tr(" stalled in:").toStdString() << std::endl
           << std::endl;
        if (!nodeName.empty()) {
            ss << "    Node: " << nodeName << std::endl;
        }
        if (!pluginId.empty()) {
            ss << "    Plugin: " << pluginId << std::endl;
        }
        if (!actions[i].actionName.empty()) {
            ss << "    Action: " << actions[i].actionName << std::endl;
        }
        ss << std::endl;
    }
    if (actions.empty()) {
        return false;
    }
    *report = ss.str();

    return true;
} // AbortableRenderInfo::getStallReport

void
AbortableRenderInfo::killRegisteredThreads()
{
    QMutexLocker k(&_imp->threadsMutex);

    for (ThreadSet::const_iterator it = _imp->threadsForThisRender.begin(); it != _imp->threadsForThisRender.end(); ++it) {
        (*it)->killThread();
    }
}

bool
RefinementFollowUp::note(int textureIndex,
                         const AbortableRenderInfoPtr& info)
{
    if ((textureIndex < 0) || (textureIndex > 1) || !info) {
        return false;
    }
    _pending[textureIndex] = info;
    if (_scheduled) {
        return false;
    }
    _scheduled = true;

    return true;
}

bool
RefinementFollowUp::take()
{
    _scheduled = false;
    bool wanted = false;
    for (int i = 0; i < 2; ++i) {
        wanted = wanted || (_pending[i] && !_pending[i]->isSuperseded());
        _pending[i].reset();
    }

    return wanted;
}

NATRON_NAMESPACE_EXIT
