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

#include "ScenePresentWindow.h"

#include <chrono>
#include <thread>
#include <vector>

#include "Global/GLIncludes.h" //!<must be included before QOpenGLContext because of gl.h

#include <QOpenGLContext>
#include <QtCore/QMetaObject>
#include <QtCore/QThread>
#include <QtGui/QExposeEvent>
#include <QtGui/QPlatformSurfaceEvent>

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

GLsync
syncOf(ScenePresentHandoff::Fence fence)
{
    return static_cast<GLsync>(fence);
}

void
deleteFences(const std::vector<ScenePresentHandoff::Fence>& fences)
{
    for (ScenePresentHandoff::Fence fence : fences) {
        if (fence) {
            glDeleteSync(syncOf(fence));
        }
    }
}

// Copies the frame's texture to the current context's window framebuffer through readFbo, which
// belongs to the current context: framebuffers are not shared between contexts.
void
copyFrame(const ScenePresentHandoff::Frame& frame,
          GLuint readFbo,
          GLuint windowFbo)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, frame.texture, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, windowFbo);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glViewport(0, 0, frame.width, frame.height);
    glBlitFramebuffer(0, 0, frame.width, frame.height, 0, 0, frame.width, frame.height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    // The composed alpha is what the overlays left, which a window with an alpha channel would
    // show the desktop through.
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    // Attached, the texture would outlive the composer's deletion of it at a resize.
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
}

qint64
steadyNs()
{
    return qint64(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

struct ScenePresentWindow::Implementation {
    QOpenGLContext* composer = nullptr;
    ScenePresentHandoff handoff;
    std::thread thread;
    bool threadStarted = false;
    // Main thread only.
    bool inlinePresent = false;
    bool shutDown = false;
    // The composer's framebuffer to read frames through when presenting inline.
    GLuint inlineReadFbo = 0;
};

ScenePresentWindow::ScenePresentWindow(QOpenGLContext* composer)
    : QWindow()
    , _imp(new Implementation)
{
    _imp->composer = composer;
    setSurfaceType(QSurface::OpenGLSurface);
    setFormat(composer->format());
    setFlags(flags() | Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput);
    // NATRON_SCENE_VIEWPORT_UNTHREADED, a test hook, takes the path of a GL without threaded
    // contexts on one that has them.
    _imp->inlinePresent = !QOpenGLContext::supportsThreadedOpenGL() || qEnvironmentVariableIsSet("NATRON_SCENE_VIEWPORT_UNTHREADED");
}

ScenePresentWindow::~ScenePresentWindow()
{
    stopThread();
}

bool
ScenePresentWindow::presentsOnItsThread() const
{
    return !_imp->inlinePresent;
}

bool
ScenePresentWindow::isPresentable() const
{
    return !_imp->shutDown && _imp->handoff.isPresentable();
}

void
ScenePresentWindow::setFrameSize(int width,
                                 int height)
{
    _imp->handoff.setWindowSize(width, height);
}

bool
ScenePresentWindow::beginCompose()
{
    const ScenePresentHandoff::Begin begin = _imp->handoff.beginCompose();
    if (!begin.may) {
        return false;
    }
    if (begin.dropped) {
        glDeleteSync(syncOf(begin.dropped));
    }
    if (begin.copied) {
        // Waits on the GPU, not here: the draws after it queue behind the copy.
        glWaitSync(syncOf(begin.copied), 0, GL_TIMEOUT_IGNORED);
        glDeleteSync(syncOf(begin.copied));
    }

    return true;
}

void
ScenePresentWindow::present(unsigned int texture,
                            int width,
                            int height,
                            std::uint64_t serial)
{
    if (_imp->shutDown) {
        return;
    }
    ScenePresentHandoff::Frame frame;
    frame.texture = texture;
    frame.width = width;
    frame.height = height;
    frame.serial = serial;
    if (!_imp->inlinePresent) {
        frame.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        // Another context waits on the fence, which it never sees signalled unflushed.
        glFlush();
        _imp->handoff.composed(frame);

        return;
    }
    _imp->handoff.composed(frame);
    const ScenePresentHandoff::Taken taken = _imp->handoff.take();
    deleteFences(taken.dropped);
    if (!taken.taken) {
        return;
    }
    QOpenGLContext* composer = _imp->composer;
    QSurface* composing = composer->surface();
    bool swapped = false;
    if (composer->makeCurrent(this)) {
        if (!_imp->inlineReadFbo) {
            glGenFramebuffers(1, &_imp->inlineReadFbo);
        }
        copyFrame(taken.frame, _imp->inlineReadFbo, composer->defaultFramebufferObject());
        composer->swapBuffers(this);
        swapped = true;
    }
    if (composing) {
        composer->makeCurrent(composing);
    }
    const ScenePresentHandoff::Copied copied = _imp->handoff.copied(nullptr);
    if (copied.replaced) {
        glDeleteSync(syncOf(copied.replaced));
    }
    if (swapped) {
        _imp->handoff.swapped(serial);
        const qint64 at = steadyNs();
        QMetaObject::invokeMethod(this, [this, serial, at]() { Q_EMIT frameSwapped(quint64(serial), at); }, Qt::QueuedConnection);
    }
}

void
ScenePresentWindow::shutDown()
{
    if (_imp->shutDown) {
        return;
    }
    _imp->shutDown = true;
    _imp->handoff.setPresentable(false);
    stopThread();
    deleteFences(_imp->handoff.drain());
    if (_imp->inlineReadFbo) {
        glDeleteFramebuffers(1, &_imp->inlineReadFbo);
        _imp->inlineReadFbo = 0;
    }
}

void
ScenePresentWindow::startThread()
{
    _imp->threadStarted = true;
    _imp->handoff.restart();
    QOpenGLContext* composer = _imp->composer;
    const QSurfaceFormat surfaceFormat = format();
    Implementation* imp = _imp.get();
    _imp->thread = std::thread([this, imp, composer, surfaceFormat]() {
        // Made here: a context is current only on the thread it belongs to.
        QOpenGLContext context;
        context.setFormat(surfaceFormat);
        context.setShareContext(composer);
        if (!context.create() || !QOpenGLContext::areSharing(&context, composer) || !context.makeCurrent(this)) {
            QMetaObject::invokeMethod(this, [this]() {
                _imp->inlinePresent = true;
                Q_EMIT composeWanted(); }, Qt::QueuedConnection);

            return;
        }
        GLuint readFbo = 0;
        glGenFramebuffers(1, &readFbo);
        for (;;) {
            ScenePresentHandoff::Taken taken = imp->handoff.waitTake();
            deleteFences(taken.dropped);
            if (taken.stopped) {
                break;
            }
            if (!taken.taken) {
                continue;
            }
            if (taken.frame.fence) {
                glWaitSync(syncOf(taken.frame.fence), 0, GL_TIMEOUT_IGNORED);
                glDeleteSync(syncOf(taken.frame.fence));
            }
            copyFrame(taken.frame, readFbo, context.defaultFramebufferObject());
            GLsync copiedFence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
            const ScenePresentHandoff::Copied copied = imp->handoff.copied(copiedFence);
            if (copied.replaced) {
                glDeleteSync(syncOf(copied.replaced));
            }
            if (copied.composeOwed) {
                QMetaObject::invokeMethod(this, [this]() { Q_EMIT composeWanted(); }, Qt::QueuedConnection);
            }
            // Blocks until the display takes the frame, at its refresh when the swap interval
            // asks for that.
            context.swapBuffers(this);
            const qint64 at = steadyNs();
            const std::uint64_t serial = taken.frame.serial;
            imp->handoff.swapped(serial);
            QMetaObject::invokeMethod(this, [this, serial, at]() { Q_EMIT frameSwapped(quint64(serial), at); }, Qt::QueuedConnection);
        }
        // The composer may draw into the texture once the copy fence is gone, so the copy must
        // be done before it is.
        glFinish();
        deleteFences(imp->handoff.drain());
        glDeleteFramebuffers(1, &readFbo);
        context.doneCurrent();
    });
}

void
ScenePresentWindow::stopThread()
{
    _imp->handoff.stop();
    if (_imp->thread.joinable()) {
        _imp->thread.join();
    }
    _imp->threadStarted = false;
}

void
ScenePresentWindow::exposeEvent(QExposeEvent* e)
{
    QWindow::exposeEvent(e);
    const bool exposed = isExposed() && !_imp->shutDown;
    _imp->handoff.setPresentable(exposed);
    if (!exposed) {
        return;
    }
    if (!_imp->inlinePresent && !_imp->threadStarted) {
        // The platform window exists from the first exposure on, which making a context current
        // on it needs.
        startThread();
    }
    Q_EMIT composeWanted();
}

bool
ScenePresentWindow::event(QEvent* e)
{
    if ((e->type() == QEvent::PlatformSurface) && (static_cast<QPlatformSurfaceEvent*>(e)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)) {
        // The presenting context is current on the surface; the next exposure starts it again.
        _imp->handoff.setPresentable(false);
        stopThread();
    }

    return QWindow::event(e);
}

void
ScenePresentWindow::hideEvent(QHideEvent* e)
{
    _imp->handoff.setPresentable(false);
    QWindow::hideEvent(e);
}

NATRON_NAMESPACE_EXIT
