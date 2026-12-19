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

#include "GPUContextPool.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <map>
#include <stdexcept>
#include <vector>

#include <QMutex>
#include <QThread>

#include "Engine/AppManager.h"
#include "Engine/OSGLContext.h"

NATRON_NAMESPACE_ENTER

namespace {
// Lets getContextForCurrentThread() skip the pool mutex on the threads that never asked for a context.
thread_local bool tThreadAskedForContext = false;
}

struct GPUContextPoolPrivate
{
    mutable QMutex contextPoolMutex;

    // protected by contextPoolMutex. A thread that exits leaves its context here unbound; a later thread created at
    // the same address takes it over, which is safe because an unbound context may be made current on any thread.
    std::map<QThread*, OSGLContextPtr> threadContexts;

    // protected by contextPoolMutex. Contexts handed back by releaseContextForCurrentThread(), unbound, for any thread
    // to take before a new one is created. They count against the limit with threadContexts.
    std::vector<OSGLContextPtr> idleContexts;

    // protected by contextPoolMutex
    int currentOpenGLRendererMaxTexSize;

    std::atomic<std::size_t> numContextsCreated;

    // Rendering state set at startup. Separate from contextPoolMutex so that reading it never waits on a context
    // creation in progress.
    mutable QMutex stateMutex;
    bool stateEnabled;
    GLRendererID stateRendererID;
    std::string stateStatus;

    // -1 when there is no test override, else 0 or 1
    std::atomic<int> enabledOverride;

    // kNoMaxOverride when there is no test override
    static constexpr int kNoMaxOverride = INT_MIN;
    std::atomic<int> maxContextsOverride;

    GPUContextPoolPrivate()
        : contextPoolMutex()
        , threadContexts()
        , idleContexts()
        , currentOpenGLRendererMaxTexSize(0)
        , numContextsCreated(0)
        , stateMutex()
        , stateEnabled(false)
        , stateRendererID()
        , stateStatus()
        , enabledOverride(-1)
        , maxContextsOverride(kNoMaxOverride)
    {
    }
};

namespace {
int
getMaxContexts(const GPUContextPoolPrivate& imp)
{
    const int override = imp.maxContextsOverride.load();
    return std::max(override == GPUContextPoolPrivate::kNoMaxOverride ? GPUContextPool::kMaxRenderGLContexts : override, 1);
}
}

GPUContextPool::GPUContextPool()
    : _imp( new GPUContextPoolPrivate() )
{
}

GPUContextPool::~GPUContextPool()
{
}

void
GPUContextPool::setRenderingState(bool enabled, const GLRendererID& rendererID, const std::string& status)
{
    QMutexLocker k(&_imp->stateMutex);

    _imp->stateEnabled = enabled;
    _imp->stateRendererID = rendererID;
    _imp->stateStatus = status;
}

bool
GPUContextPool::isRenderingEnabled() const
{
    const int override = _imp->enabledOverride.load();
    if (override >= 0) {
        return override != 0;
    }
    QMutexLocker k(&_imp->stateMutex);

    return _imp->stateEnabled;
}

GLRendererID
GPUContextPool::getRendererID() const
{
    QMutexLocker k(&_imp->stateMutex);

    return _imp->stateRendererID;
}

std::string
GPUContextPool::getRendererStatus() const
{
    QMutexLocker k(&_imp->stateMutex);

    return _imp->stateStatus;
}

void
GPUContextPool::setRenderingEnabledForTests(std::optional<bool> enabled)
{
    _imp->enabledOverride.store(enabled ? (*enabled ? 1 : 0) : -1);
}

void
GPUContextPool::setMaxContextsForTests(std::optional<int> maxContexts)
{
    _imp->maxContextsOverride.store(maxContexts ? *maxContexts : GPUContextPoolPrivate::kNoMaxOverride);
}

void
GPUContextPool::clear()
{
    QMutexLocker k(&_imp->contextPoolMutex);

    _imp->threadContexts.clear();
    _imp->idleContexts.clear();
}


int
GPUContextPool::getCurrentOpenGLRendererMaxTextureSize() const
{
    QMutexLocker k(&_imp->contextPoolMutex);
    return _imp->currentOpenGLRendererMaxTexSize;
}

OSGLContextPtr
GPUContextPool::getOrCreateContextForCurrentThread()
{
    if (!appPTR->isOpenGLLoaded() || !isRenderingEnabled()) {
        return OSGLContextPtr();
    }
    QThread* const thread = QThread::currentThread();
    QMutexLocker k(&_imp->contextPoolMutex);

    tThreadAskedForContext = true;
    OSGLContextPtr context;
    std::map<QThread*, OSGLContextPtr>::const_iterator found = _imp->threadContexts.find(thread);
    if (found != _imp->threadContexts.end()) {
        context = found->second;
    } else if (!_imp->idleContexts.empty()) {
        context = _imp->idleContexts.back();
        _imp->idleContexts.pop_back();
        _imp->threadContexts.insert(std::make_pair(thread, context));
    } else {
        const int maxContexts = getMaxContexts(*_imp);
        if ((int)_imp->threadContexts.size() >= maxContexts) {
            return OSGLContextPtr();
        }
        const GLRendererID rendererID = getRendererID();

        try {
            context = std::make_shared<OSGLContext>(FramebufferConfig(), nullptr, GLVersion.major, GLVersion.minor, rendererID, false /*coreProfile*/, true /*threadExclusive*/);
        } catch (const std::exception&) {
            return OSGLContextPtr();
        }
        ++_imp->numContextsCreated;
        _imp->threadContexts.insert(std::make_pair(thread, context));
    }

    // The thread may have another context bound, such as a viewer's on the GUI thread, which the read must not drop.
    if (!_imp->currentOpenGLRendererMaxTexSize) {
        const OSGLContextBindingRestore restoreOnExit;
        context->setContextCurrentNoRender();
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &_imp->currentOpenGLRendererMaxTexSize);
    }

    return context;
} // GPUContextPool::getOrCreateContextForCurrentThread

OSGLContextPtr
GPUContextPool::getContextForCurrentThread() const
{
    if (!tThreadAskedForContext) {
        return OSGLContextPtr();
    }
    QThread* const thread = QThread::currentThread();
    QMutexLocker k(&_imp->contextPoolMutex);

    std::map<QThread*, OSGLContextPtr>::const_iterator found = _imp->threadContexts.find(thread);

    return found == _imp->threadContexts.end() ? OSGLContextPtr() : found->second;
}

void
GPUContextPool::releaseContextForCurrentThread()
{
    if (!tThreadAskedForContext) {
        return;
    }
    QThread* const thread = QThread::currentThread();
    QMutexLocker k(&_imp->contextPoolMutex);

    std::map<QThread*, OSGLContextPtr>::iterator found = _imp->threadContexts.find(thread);
    if (found != _imp->threadContexts.end()) {
        // Another thread could take a context still bound here and make it current on two threads at once.
        if (found->second->getRenderBindCount() != 0) {
            return;
        }
        _imp->idleContexts.push_back(found->second);
        _imp->threadContexts.erase(found);
    }
    tThreadAskedForContext = false;
}

std::size_t
GPUContextPool::getNumThreadContextsUsedForRender() const
{
    QMutexLocker k(&_imp->contextPoolMutex);
    std::size_t n = 0;

    // The PBO is created the first time a render binds the context.
    for (std::map<QThread*, OSGLContextPtr>::const_iterator it = _imp->threadContexts.begin(); it != _imp->threadContexts.end(); ++it) {
        if (it->second->getPBOId() != 0) {
            ++n;
        }
    }
    for (std::vector<OSGLContextPtr>::const_iterator it = _imp->idleContexts.begin(); it != _imp->idleContexts.end(); ++it) {
        if ((*it)->getPBOId() != 0) {
            ++n;
        }
    }

    return n;
}

std::size_t
GPUContextPool::getNumContextsCreated() const
{
    return _imp->numContextsCreated.load();
}

NATRON_NAMESPACE_EXIT
