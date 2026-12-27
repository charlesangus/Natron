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

#include <algorithm>
#include <chrono>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include "Global/GLIncludes.h" //!<must be included before QOpenGLContext because of gl.h

#include <QOpenGLContext>
#include <QtCore/QCoreApplication>
#include <QtCore/QDebug>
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

/*
 * The overlay image's texture in one context, and what blends it over that context's framebuffer.
 * The texture keeps the last image uploaded; an upload of a newer one sends only the area changed
 * since, unless the size differs or there is no texture yet.
 */
class OverlayLayer {
public:
    // Current context. damage: where image differs from the image uploaded last.
    void upload(const QImage& image,
                const SceneOverlayRect& damage)
    {
        if (image.isNull() || (image.format() != QImage::Format_ARGB32_Premultiplied)) {
            _width = 0;
            _height = 0;

            return;
        }
        const bool whole = !_texture || (image.width() != _width) || (image.height() != _height);
        if (!whole && damage.empty()) {
            return;
        }
        if (!_texture) {
            glGenTextures(1, &_texture);
        }
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, _texture);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, int(image.bytesPerLine() / 4));
        // ARGB32 is stored as one native-endian word per pixel: on little-endian x86, B, G, R, A.
        if (whole) {
            glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
            glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, image.width(), image.height(), 0, GL_BGRA, GL_UNSIGNED_BYTE, image.constBits());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            _width = image.width();
            _height = image.height();
        } else {
            const int x = std::max(0, damage.x);
            const int y = std::max(0, damage.y);
            const int w = std::min(_width, damage.x + damage.width) - x;
            const int h = std::min(_height, damage.y + damage.height) - y;
            if ((w > 0) && (h > 0)) {
                glPixelStorei(GL_UNPACK_SKIP_PIXELS, x);
                glPixelStorei(GL_UNPACK_SKIP_ROWS, y);
                // Texture rows are the image's rows top first; the blend reads them flipped.
                glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_BGRA, GL_UNSIGNED_BYTE, image.constBits());
            }
        }
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }

    // Current context: blends the overlay over fbo, width x height, if the overlay is of that size.
    // False when it is not drawn.
    bool draw(GLuint fbo,
              int width,
              int height)
    {
        if (!_texture || (_width != width) || (_height != height) || !ensureProgram()) {
            return false;
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        glViewport(0, 0, width, height);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_FRAMEBUFFER_SRGB);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        // The image is premultiplied, as QPainter draws it; over an opaque frame alpha stays one.
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glUseProgram(_program);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, _texture);
        glBindVertexArray(_vertexArray);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindVertexArray(0);
        glBindTexture(GL_TEXTURE_2D, 0);
        glUseProgram(0);
        glDisable(GL_BLEND);

        return true;
    }

    // Forgets its GL objects without deleting them, for a context that cannot be made current.
    void abandon()
    {
        _texture = 0;
        _program = 0;
        _vertexArray = 0;
        _programFailed = false;
        _width = 0;
        _height = 0;
    }

    // Current context, the one the layer was used in.
    void release()
    {
        if (_texture) {
            glDeleteTextures(1, &_texture);
        }
        if (_program) {
            glDeleteProgram(_program);
        }
        if (_vertexArray) {
            glDeleteVertexArrays(1, &_vertexArray);
        }
        _texture = 0;
        _program = 0;
        _vertexArray = 0;
        _programFailed = false;
        _width = 0;
        _height = 0;
    }

private:
    static GLuint compile(GLenum kind,
                          const char* source)
    {
        const GLuint shader = glCreateShader(kind);
        glShaderSource(shader, 1, &source, nullptr);
        glCompileShader(shader);
        GLint ok = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[512] = {};
            glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
            qWarning() << "ScenePresentWindow: the overlay shader did not compile:" << log;
            glDeleteShader(shader);

            return 0;
        }

        return shader;
    }

    bool ensureProgram()
    {
        if (_program) {
            return true;
        }
        if (_programFailed) {
            return false;
        }
        // One triangle over the viewport; each fragment takes its own texel, so the image lands
        // pixel for pixel, unfiltered.
        static const char* const kVertex = "#version 330 core\n"
                                           "void main()\n"
                                           "{\n"
                                           "    vec2 corner = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);\n"
                                           "    gl_Position = vec4(corner, 0.0, 1.0);\n"
                                           "}\n";
        static const char* const kFragment = "#version 330 core\n"
                                             "uniform sampler2D overlay;\n"
                                             "out vec4 colour;\n"
                                             "void main()\n"
                                             "{\n"
                                             "    ivec2 size = textureSize(overlay, 0);\n"
                                             "    ivec2 at = ivec2(gl_FragCoord.xy);\n"
                                             "    colour = texelFetch(overlay, ivec2(at.x, size.y - 1 - at.y), 0);\n"
                                             "}\n";
        const GLuint vertex = compile(GL_VERTEX_SHADER, kVertex);
        const GLuint fragment = compile(GL_FRAGMENT_SHADER, kFragment);
        GLuint program = 0;
        if (vertex && fragment) {
            program = glCreateProgram();
            glAttachShader(program, vertex);
            glAttachShader(program, fragment);
            glLinkProgram(program);
            GLint ok = GL_FALSE;
            glGetProgramiv(program, GL_LINK_STATUS, &ok);
            if (!ok) {
                qWarning() << "ScenePresentWindow: the overlay shader did not link";
                glDeleteProgram(program);
                program = 0;
            }
        }
        if (vertex) {
            glDeleteShader(vertex);
        }
        if (fragment) {
            glDeleteShader(fragment);
        }
        if (!program) {
            _programFailed = true;

            return false;
        }
        _program = program;
        glUseProgram(_program);
        glUniform1i(glGetUniformLocation(_program, "overlay"), 0);
        glUseProgram(0);
        // A core profile draws nothing without a vertex array bound, though this one feeds none.
        glGenVertexArrays(1, &_vertexArray);

        return true;
    }

    GLuint _texture = 0;
    GLuint _program = 0;
    GLuint _vertexArray = 0;
    bool _programFailed = false;
    int _width = 0;
    int _height = 0;
};

qint64
steadyNs()
{
    return qint64(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct LiveWindows {
    std::mutex mutex;
    std::set<ScenePresentWindow*> windows;
    bool stopped = false;
};

LiveWindows&
liveWindows()
{
    // Never destroyed: the process ends without static destructors, and a window may outlive them.
    static LiveWindows* const live = new LiveWindows;

    return *live;
}

bool
presentingStopped()
{
    LiveWindows& live = liveWindows();
    std::lock_guard<std::mutex> lock(live.mutex);

    return live.stopped;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

struct ScenePresentWindow::Implementation {
    QOpenGLContext* composer = nullptr;
    ScenePresentHandoff handoff;
    SceneOverlayQueue<QImage> overlay;
    std::thread thread;
    bool threadStarted = false;
    // Main thread only.
    bool inlinePresent = false;
    bool shutDown = false;
    // The composer's framebuffer to read frames through when presenting inline.
    GLuint inlineReadFbo = 0;
    // The overlay's texture in the composer, when presenting inline, and the sequence of the image
    // it holds.
    OverlayLayer inlineOverlay;
    std::uint64_t inlineOverlaySequence = 0;
    std::function<void(QEvent*)> inputSink;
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
    LiveWindows& live = liveWindows();
    std::lock_guard<std::mutex> lock(live.mutex);
    live.windows.insert(this);
}

ScenePresentWindow::~ScenePresentWindow()
{
    {
        LiveWindows& live = liveWindows();
        std::lock_guard<std::mutex> lock(live.mutex);
        live.windows.erase(this);
    }
    stopThread();
}

void
ScenePresentWindow::stopAll()
{
    // A window's thread is joined only from the main thread, which destroys the windows too.
    if (!QCoreApplication::instance() || (QThread::currentThread() != QCoreApplication::instance()->thread())) {
        return;
    }
    LiveWindows& live = liveWindows();
    // Held while joining, which is safe: the presenting thread waits only on its handoff and on
    // the GL driver, never on this lock or the main thread.
    std::lock_guard<std::mutex> lock(live.mutex);
    live.stopped = true;
    for (ScenePresentWindow* window : live.windows) {
        window->_imp->handoff.setPresentable(false);
        window->stopThread();
    }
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

std::uint64_t
ScenePresentWindow::presentAgain(std::uint64_t serial)
{
    if (_imp->shutDown || _imp->inlinePresent) {
        return 0;
    }

    return _imp->handoff.presentAgain(serial, _imp->overlay.newest());
}

void
ScenePresentWindow::setInputSink(std::function<void(QEvent*)> sink)
{
    _imp->inputSink = std::move(sink);
}

std::uint64_t
ScenePresentWindow::setOverlay(const QImage& overlay,
                               const SceneOverlayRect& damage)
{
    return _imp->overlay.post(overlay, damage);
}

QImage
ScenePresentWindow::readBack(unsigned int texture,
                             int width,
                             int height,
                             const QImage& overlay)
{
    if (!texture || (width <= 0) || (height <= 0)) {
        return QImage();
    }
    GLuint fbos[2] = {};
    GLuint target = 0;
    glGenFramebuffers(2, fbos);
    glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindTexture(GL_TEXTURE_2D, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbos[1]);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    ScenePresentHandoff::Frame frame;
    frame.texture = texture;
    frame.width = width;
    frame.height = height;
    // The same copy and blend as a present, so that the image is the one the window shows.
    copyFrame(frame, fbos[0], fbos[1]);
    OverlayLayer layer;
    if (!overlay.isNull()) {
        layer.upload(overlay, SceneOverlayRect());
        layer.draw(fbos[1], width, height);
    }
    layer.release();
    QImage image(width, height, QImage::Format_RGBA8888);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbos[1]);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, image.bits());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDeleteFramebuffers(2, fbos);
    glDeleteTextures(1, &target);

    return image.mirrored().convertToFormat(QImage::Format_RGB32);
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
    frame.overlaySequence = _imp->overlay.newest();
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
    if (taken.resized) {
        QMetaObject::invokeMethod(this, [this]() { Q_EMIT composeWanted(); }, Qt::QueuedConnection);
    }
    if (!taken.taken) {
        return;
    }
    QOpenGLContext* composer = _imp->composer;
    QSurface* composing = composer->surface();
    bool swapped = false;
    const qint64 takenAt = steadyNs();
    qint64 swapStart = 0;
    if (composer->makeCurrent(this)) {
        if (!_imp->inlineReadFbo) {
            glGenFramebuffers(1, &_imp->inlineReadFbo);
        }
        const GLuint windowFbo = composer->defaultFramebufferObject();
        copyFrame(taken.frame, _imp->inlineReadFbo, windowFbo);
        const SceneOverlayQueue<QImage>::Taken overlay = _imp->overlay.take(taken.frame.overlaySequence);
        _imp->inlineOverlay.upload(overlay.image, overlay.damage);
        _imp->inlineOverlaySequence = _imp->inlineOverlay.draw(windowFbo, taken.frame.width, taken.frame.height) ? overlay.sequence : 0;
        swapStart = steadyNs();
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
        const std::uint64_t overlaySequence = _imp->inlineOverlaySequence;
        QMetaObject::invokeMethod(this, [this, serial, at, overlaySequence, takenAt, swapStart]() { Q_EMIT frameSwapped(quint64(serial), at, quint64(overlaySequence), takenAt, swapStart); }, Qt::QueuedConnection);
    }
}

void
ScenePresentWindow::shutDown(bool composerCurrent)
{
    if (_imp->shutDown) {
        return;
    }
    _imp->shutDown = true;
    _imp->handoff.setPresentable(false);
    stopThread();
    const std::vector<ScenePresentHandoff::Fence> fences = _imp->handoff.drain();
    if (!composerCurrent) {
        // Names of a context that cannot be made current are left to die with it.
        _imp->inlineReadFbo = 0;
        _imp->inlineOverlay.abandon();

        return;
    }
    deleteFences(fences);
    if (_imp->inlineReadFbo) {
        glDeleteFramebuffers(1, &_imp->inlineReadFbo);
        _imp->inlineReadFbo = 0;
    }
    _imp->inlineOverlay.release();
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
        // A thread started again has a new context, whose texture takes the whole image.
        OverlayLayer overlayLayer;
        std::uint64_t overlayUploaded = 0;
        for (;;) {
            ScenePresentHandoff::Taken taken = imp->handoff.waitTake();
            deleteFences(taken.dropped);
            if (taken.stopped) {
                break;
            }
            if (taken.resized) {
                QMetaObject::invokeMethod(this, [this]() { Q_EMIT composeWanted(); }, Qt::QueuedConnection);
            }
            if (!taken.taken) {
                continue;
            }
            const qint64 takenAt = steadyNs();
            if (taken.frame.fence) {
                glWaitSync(syncOf(taken.frame.fence), 0, GL_TIMEOUT_IGNORED);
                glDeleteSync(syncOf(taken.frame.fence));
            }
            const GLuint windowFbo = context.defaultFramebufferObject();
            copyFrame(taken.frame, readFbo, windowFbo);
            {
                const SceneOverlayQueue<QImage>::Taken overlay = imp->overlay.take(taken.frame.overlaySequence);
                overlayLayer.upload(overlay.image, overlay.damage);
                overlayUploaded = overlay.sequence;
            }
            const std::uint64_t overlaySequence = overlayLayer.draw(windowFbo, taken.frame.width, taken.frame.height) ? overlayUploaded : 0;
            GLsync copiedFence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
            const ScenePresentHandoff::Copied copied = imp->handoff.copied(copiedFence);
            if (copied.replaced) {
                glDeleteSync(syncOf(copied.replaced));
            }
            const std::uint64_t serial = taken.frame.serial;
            if (copied.composeOwed) {
                QMetaObject::invokeMethod(this, [this]() { Q_EMIT composeWanted(); }, Qt::QueuedConnection);
            }
            QMetaObject::invokeMethod(this, [this, serial]() { Q_EMIT frameCopied(quint64(serial)); }, Qt::QueuedConnection);
            // Blocks until the display takes the frame, at its refresh when the swap interval
            // asks for that.
            const qint64 swapStart = steadyNs();
            context.swapBuffers(this);
            const qint64 at = steadyNs();
            imp->handoff.swapped(serial);
            QMetaObject::invokeMethod(this, [this, serial, at, overlaySequence, takenAt, swapStart]() { Q_EMIT frameSwapped(quint64(serial), at, quint64(overlaySequence), takenAt, swapStart); }, Qt::QueuedConnection);
        }
        // The composer may draw into the texture once the copy fence is gone, so the copy must
        // be done before it is.
        glFinish();
        deleteFences(imp->handoff.drain());
        glDeleteFramebuffers(1, &readFbo);
        overlayLayer.release();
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
    const bool exposed = isExposed() && !_imp->shutDown && !presentingStopped();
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
    switch (e->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseMove:
    case QEvent::Wheel:
    case QEvent::TabletPress:
    case QEvent::TabletMove:
    case QEvent::TabletRelease:
    case QEvent::Enter:
    case QEvent::Leave:
    case QEvent::ContextMenu:
        if (_imp->inputSink) {
            _imp->inputSink(e);

            return true;
        }
        break;
    default:
        break;
    }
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
