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

#ifndef NATRON_GUI_SCENEPRESENTWINDOW_H
#define NATRON_GUI_SCENEPRESENTWINDOW_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

#include <QtGui/QImage>
#include <QtGui/QWindow>

#include "Gui/ScenePresentPacer.h"

class QOpenGLContext;

NATRON_NAMESPACE_ENTER

/**
 * @brief The native window a scene view's frames are shown in, swapped on a thread of its own so
 * that the swap, which blocks until the display takes the frame, never holds the main thread.
 *
 * The main thread composes each frame into a texture of the composing context's share group and
 * hands it over with present(); the presenting thread, in a context of that share group made
 * current on this window, waits on the frame's fence, copies the texture to the window and swaps.
 * ScenePresentHandoff keeps the two from touching the texture at once. Over each frame the window
 * blends the overlay image the main thread had painted last when it handed the frame over, uploaded
 * to a texture of the presenting context as far as it changed.
 *
 * Where Qt cannot make a context current on a window from another thread, the composing context
 * itself is made current on the window to copy and swap, on the main thread.
 **/
class ScenePresentWindow
    : public QWindow {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    // composer: the main thread's context frames are composed in, whose format the window takes.
    explicit ScenePresentWindow(QOpenGLContext* composer);

    ~ScenePresentWindow() override;

    // Main thread, composer current. False while the presenting thread reads the texture: the
    // compose is to wait for composeWanted().
    bool beginCompose();

    // Main thread, composer current, after the frame's last draw into texture.
    void present(unsigned int texture, int width, int height, std::uint64_t serial);

    // Main thread: has the frame presented last copied to the window again, with the overlay set
    // since over it. Returns the serial whose frameSwapped() shows it; zero when presenting
    // inline or with no frame to show again. Needs no context current.
    std::uint64_t presentAgain(std::uint64_t serial);

    // Main thread: the premultiplied ARGB32 image blended over every frame handed over from now on,
    // and the pixels in which it differs from the one set before. Shown at the next present() or
    // presentAgain(), never over a frame handed over before it. Returns the image's sequence, which
    // frameSwapped() reports once a swap shows it.
    std::uint64_t setOverlay(const QImage& overlay, const SceneOverlayRect& damage);

    // Main thread, composer current: the frame in texture with overlay blended over it as the
    // window shows them, alpha one; null when GL fails. The caller restores the GL state.
    static QImage readBack(unsigned int texture, int width, int height, const QImage& overlay);

    // Main thread: the size in pixels frames are composed at, which the window is laid out to.
    void setFrameSize(int width, int height);

    // Whether a frame handed over now would be shown.
    bool isPresentable() const;

    bool presentsOnItsThread() const;

    // Main thread: takes the pointer, wheel, tablet, crossing and context menu events that reach
    // the window. The window is transparent to input, so none should; sink sets the event's
    // acceptance.
    void setInputSink(std::function<void(QEvent*)> sink);

    // Main thread: joins the presenting thread and, when composerCurrent, releases every fence and
    // GL object of the composer; without it they are left to the composer's context. Nothing is
    // presented after.
    void shutDown(bool composerCurrent);

    // Main thread, before the process ends without destructors: joins the presenting thread of
    // every window alive, each releasing its context, and starts none again. A swap cut off by the
    // process ending can leave the display without GLX for the next client.
    static void stopAll();

Q_SIGNALS:
    // The frame serial was swapped to the window at swappedAtNs on the steady clock, under the
    // overlay setOverlay() returned overlaySequence for (0: none). The window took the frame to
    // copy it at takenAtNs and began the swap at swapStartNs.
    void frameSwapped(quint64 serial, qint64 swappedAtNs, quint64 overlaySequence, qint64 takenAtNs, qint64 swapStartNs);

    // The window's thread has copied the frame serial to the back buffer and is swapping it: the
    // next frame may be composed, and is taken once that swap is done.
    void frameCopied(quint64 serial);

    // The window needs a new frame: it was exposed, or a compose was refused meanwhile.
    void composeWanted();

protected:
    void exposeEvent(QExposeEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    bool event(QEvent* e) override;

private:
    void startThread();
    void stopThread();

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEPRESENTWINDOW_H
