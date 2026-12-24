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

#ifndef NATRON_GUI_SCENEPRESENTPACER_H
#define NATRON_GUI_SCENEPRESENTPACER_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * @brief Which of three render targets a viewer renders into, which holds a finished frame waiting
 * to be shown and which is shown, with at most one frame on the GPU, so that showing a frame never
 * waits for the GPU to finish it.
 *
 * A frame is rendered into backTarget() and submitted with a fence; poll() asks whether the GPU
 * has finished it without waiting, and once it has, that frame waits to be shown until takeReady()
 * hands it out, its target then being the shown one. backTarget() is never the shown target nor the
 * waiting one, so a frame may be rendered while another waits: once finished it replaces the waiting
 * one, which is dropped, never shown. Frames are submitted and finish in order, so no frame is shown
 * after a newer one. A frame submitted while another is still on the GPU replaces it, the newest
 * winning; every fence is released exactly once, through release.
 *
 * Fences are opaque here: testFence says, without waiting, whether one has signalled, and release
 * lets go of one; what either needs current is up to the caller. One thread at a time.
 **/
template <typename Frame>
class ScenePresentPacer {
public:
    using Fence = void*;
    static constexpr int kTargets = 3;

    ScenePresentPacer(std::function<bool(Fence)> testFence,
                      std::function<void(Fence)> release)
        : _testFence(std::move(testFence))
        , _release(std::move(release))
    {
    }

    ScenePresentPacer(const ScenePresentPacer&) = delete;
    ScenePresentPacer& operator=(const ScenePresentPacer&) = delete;

    // The fence of a frame on the GPU is not released here: no GL context need be current.
    ~ScenePresentPacer() = default;

    // -1 when the shown, waiting and on-GPU frames hold every target.
    int backTarget() const
    {
        for (int target = 0; target < kTargets; ++target) {
            if ((target != _shown) && (!_ready || (target != _ready->target)) && (!_inFlight || (target != _inFlight->target))) {
                return target;
            }
        }

        return -1;
    }

    // The newest finished frame's target, waiting or shown; -1 before any frame finished.
    int frontTarget() const
    {
        return _ready ? _ready->target : _shown;
    }

    // The target of the frame takeReady() last handed out; -1 before any.
    int shownTarget() const
    {
        return _shown;
    }

    bool inFlight() const
    {
        return bool(_inFlight);
    }

    Fence inFlightFence() const
    {
        return _inFlight ? _inFlight->fence : nullptr;
    }

    // A frame is on the GPU or finished and not yet shown.
    bool pending() const
    {
        return bool(_inFlight) || bool(_ready);
    }

    /*
     * A finished frame waits, none is on the GPU, and the waiting one did not itself replace an
     * older waiting frame: each frame rendered ahead holds the paint that would show the waiting
     * one, so a chain of them could keep any frame from being shown.
     */
    bool mayRenderAhead() const
    {
        return !_inFlight && _ready && !_ready->replacing;
    }

    // The finished frame waiting to be shown, nullptr if none.
    Frame* waiting()
    {
        return _ready ? &_ready->frame : nullptr;
    }

    // frame was rendered into backTarget(); fence signals when the GPU has finished it.
    void submitted(Fence fence,
                   Frame frame)
    {
        submitted(fence, std::move(frame), backTarget());
    }

    // target is the backTarget() the frame was started into, which takeReady() may since have changed.
    void submitted(Fence fence,
                   Frame frame,
                   int target)
    {
        if (_inFlight && _inFlight->fence) {
            _release(_inFlight->fence);
        }
        _inFlight = Slot { fence, target, std::move(frame), bool(_ready) };
        _owed = false;
    }

    // True if a finished frame waits to be shown.
    bool poll()
    {
        if (_inFlight && (!_inFlight->fence || _testFence(_inFlight->fence))) {
            if (_inFlight->fence) {
                _release(_inFlight->fence);
            }
            _ready = std::move(_inFlight);
            _inFlight.reset();
        }

        return bool(_ready);
    }

    // The finished frame, in frontTarget(), once; its target is the shown one from then on.
    std::optional<Frame> takeReady()
    {
        if (!_ready) {
            return std::nullopt;
        }
        std::optional<Frame> ready = std::move(_ready->frame);
        _shown = _ready->target;
        _ready.reset();
        if (_inFlight) {
            _inFlight->replacing = false;
        }

        return ready;
    }

    // Something asked for a frame the one on the GPU may not show.
    void markOwed()
    {
        _owed = true;
    }

    bool takeOwed()
    {
        return std::exchange(_owed, false);
    }

    // Forgets every frame, as when the targets go.
    void clear()
    {
        if (_inFlight && _inFlight->fence) {
            _release(_inFlight->fence);
        }
        _inFlight.reset();
        _ready.reset();
        _shown = -1;
        _owed = false;
    }

private:
    struct Slot {
        Fence fence;
        int target;
        Frame frame;
        // Submitted while another finished frame waited, which it replaces once finished.
        bool replacing;
    };

    std::function<bool(Fence)> _testFence;
    std::function<void(Fence)> _release;
    std::optional<Slot> _inFlight;
    std::optional<Slot> _ready;
    int _shown = -1;
    bool _owed = false;
};

/**
 * @brief How long after a present a frame of live paint may wait for the paint before it starts,
 * so that it still makes the next vertical blank: the refresh period less what frames have lately
 * taken from their start to the GPU finishing them, at the 90th percentile, less a margin. Never
 * negative, and 0 until a frame has been timed, which starts it at once.
 **/
class SceneFrameLatch {
public:
    static constexpr std::size_t kSamples = 32;

    // ms from a frame's start to the GPU being found done with it.
    void note(double ms)
    {
        if (!(ms >= 0.)) {
            return;
        }
        if (_samples.size() < kSamples) {
            _samples.push_back(ms);
        } else {
            _samples[_next] = ms;
        }
        _next = (_next + 1) % kSamples;
    }

    bool empty() const
    {
        return _samples.empty();
    }

    // The 90th percentile, nearest rank, of the frames timed last; 0 when none.
    double costP90() const
    {
        if (_samples.empty()) {
            return 0.;
        }
        std::vector<double> sorted(_samples);
        const std::size_t rank = (std::size_t)std::ceil(0.9 * (double)sorted.size());
        const std::size_t index = std::min(sorted.size() - 1, (rank > 0) ? (rank - 1) : 0);
        std::nth_element(sorted.begin(), sorted.begin() + (std::ptrdiff_t)index, sorted.end());

        return sorted[index];
    }

    static double latchMs(double periodMs,
                          double costMs,
                          double marginMs)
    {
        return std::max(0., periodMs - costMs - marginMs);
    }

    double latchMs(double periodMs,
                   double marginMs) const
    {
        return _samples.empty() ? 0. : latchMs(periodMs, costP90(), marginMs);
    }

    // What is left of latchMs once sinceSwapMs have gone by since the swap it counts from: the
    // swap's news reaches the main thread late when the main thread is busy.
    static double remainingMs(double latchMs,
                              double sinceSwapMs)
    {
        return std::max(0., latchMs - std::max(0., sinceSwapMs));
    }

    void clear()
    {
        _samples.clear();
        _next = 0;
    }

private:
    std::vector<double> _samples;
    std::size_t _next = 0;
};

/**
 * @brief Whether an overlay change during live paint waits for the compose of the frame on its way
 * rather than being presented alone over the frame already shown.
 *
 * Presented alone, the overlay takes a swap of its own, which holds the window until a vertical
 * blank: the frame of live paint that finishes meanwhile is composed only after that blank and
 * shown a refresh period later than it could be. Every pointer move changes the brush outline, so
 * this happens at every move. Waiting, the overlay is shown with that frame instead. It is shown
 * alone once no frame is on its way, or after kLongestPeriods refresh periods, so that a slow frame
 * never holds it longer than that. Times are ms on one steady clock.
 **/
class SceneOverlayDeferral {
public:
    static constexpr double kLongestPeriods = 2.;

    // An overlay change at nowMs; true when it is to wait.
    bool defer(bool livePaint,
               double nowMs)
    {
        if (!livePaint || _due) {
            return false;
        }
        if (!_waiting) {
            _waiting = true;
            _sinceMs = nowMs;
        }

        return true;
    }

    // The wait checked at nowMs. True when the overlay is now to be presented alone, which defer()
    // then allows until shown(); false when it waits on, or nothing waits.
    bool expire(bool livePaint,
                bool frameComing,
                double nowMs,
                double periodMs)
    {
        if (!_waiting || _due) {
            return false;
        }
        if (livePaint && frameComing && ((nowMs - _sinceMs) < (kLongestPeriods * periodMs))) {
            return false;
        }
        _due = true;

        return true;
    }

    // The overlay was painted, with a frame or alone.
    void shown()
    {
        _waiting = false;
        _due = false;
    }

    bool waiting() const
    {
        return _waiting;
    }

private:
    bool _waiting = false;
    bool _due = false;
    double _sinceMs = 0.;
};

/**
 * @brief Hands a view's composed frames from the thread composing them to the thread presenting
 * them, both drawing in contexts of one share group: the composing thread draws each frame into one
 * target, and the presenting thread copies it to the window and swaps.
 *
 * A frame is handed over with a fence after its last draw, which the presenting thread waits on
 * before copying it; the copy is followed by a fence of its own, which the composing thread waits
 * on before drawing into the target again. Between taking a frame and publishing that fence the
 * target is being read with no fence yet to wait on, so beginCompose() refuses a compose then and
 * copied() says that one is owed. A frame not taken before the next compose begins is dropped, and
 * so is one whose size is not the window's, as copying it would stretch or crop it. Nothing is
 * taken while the window is not presentable (hidden or not exposed).
 *
 * presentAgain() hands over the frame taken last once more, with no fence and nothing drawn, for
 * the presenting thread to copy again with what it draws over it changed. The composing thread
 * draws into the target only between beginCompose() and composed(), so the target still holds
 * that frame whenever the composing thread calls it.
 *
 * Fences are opaque: each is handed back exactly once to the thread that is to release it, through
 * a return value or drain(). Any thread may call anything; waitTake() blocks.
 **/
class ScenePresentHandoff {
public:
    using Fence = void*;

    struct Frame {
        Fence fence = nullptr;
        unsigned int texture = 0;
        int width = 0;
        int height = 0;
        std::uint64_t serial = 0;
        // The newest overlay posted when the frame was handed over, which is the one blended over it.
        std::uint64_t overlaySequence = 0;
    };

    struct Begin {
        bool may = false;
        // The last copy's fence, to wait on before drawing; null when none is outstanding.
        Fence copied = nullptr;
        // The fence of a frame withdrawn untaken, to release.
        Fence dropped = nullptr;
    };

    struct Taken {
        bool stopped = false;
        bool taken = false;
        Frame frame;
        // Fences of frames dropped for their size, to release.
        std::vector<Fence> dropped;
        // A frame was dropped for its size: its serial is never swapped, so the composing thread
        // is to be asked for a frame at the window's size rather than left waiting on that swap.
        bool resized = false;
    };

    struct Copied {
        // The fence of the copy before, which the composing thread never waited on, to release.
        Fence replaced = nullptr;
        bool composeOwed = false;
    };

    Begin beginCompose()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        Begin begin;
        if (_presenting) {
            _composeOwed = true;

            return begin;
        }
        begin.may = true;
        begin.copied = _copied;
        _copied = nullptr;
        if (_pending) {
            begin.dropped = _pending->fence;
            _pending.reset();
        }

        return begin;
    }

    // The serial whose swap will show the frame again under overlaySequence: serial, or that of a
    // frame waiting to be taken, which stands in for it. Zero when no frame was taken since the last
    // drain(). A frame being copied is followed by another copy.
    std::uint64_t presentAgain(std::uint64_t serial,
                               std::uint64_t overlaySequence = 0)
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_last) {
                return 0;
            }
            if (_pending) {
                _pending->overlaySequence = std::max(_pending->overlaySequence, overlaySequence);

                return _pending->serial;
            }
            _againSerial = serial;
            _againOverlaySequence = overlaySequence;
            if (_presenting) {
                _againOwed = true;

                return serial;
            }
            queueAgainLocked();
        }
        _wake.notify_all();

        return serial;
    }

    void composed(const Frame& frame)
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _pending = frame;
        }
        _wake.notify_all();
    }

    void setPresentable(bool presentable)
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _presentable = presentable;
        }
        _wake.notify_all();
    }

    void setWindowSize(int width,
                       int height)
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _width = width;
            _height = height;
        }
        _wake.notify_all();
    }

    bool isPresentable() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _presentable;
    }

    Taken take()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return takeLocked();
    }

    // Blocks until a frame is taken or stop() is called.
    Taken waitTake()
    {
        std::unique_lock<std::mutex> lock(_mutex);
        for (;;) {
            Taken taken = takeLocked();
            if (taken.taken || taken.stopped || taken.resized) {
                return taken;
            }
            _wake.wait(lock);
        }
    }

    Copied copied(Fence copyFence)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        Copied result;
        result.replaced = _copied;
        _copied = copyFence;
        _presenting = false;
        result.composeOwed = _composeOwed;
        _composeOwed = false;
        if (_againOwed) {
            _againOwed = false;
            if (!_pending) {
                queueAgainLocked();
            }
        }

        return result;
    }

    // The frame taken last has been swapped to the window.
    void swapped(std::uint64_t serial)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _swappedSerial = serial;
    }

    std::uint64_t swappedSerial() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _swappedSerial;
    }

    bool presenting() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _presenting;
    }

    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _stopped = true;
        }
        _wake.notify_all();
    }

    // Undoes stop(), for a presenting thread started again.
    void restart()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _stopped = false;
    }

    // Every fence still held, once neither thread will touch the handoff again.
    std::vector<Fence> drain()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        std::vector<Fence> fences;
        if (_pending && _pending->fence) {
            fences.push_back(_pending->fence);
        }
        _pending.reset();
        if (_copied) {
            fences.push_back(_copied);
        }
        _copied = nullptr;
        _last.reset();
        _againOwed = false;

        return fences;
    }

private:
    void queueAgainLocked()
    {
        Frame frame = *_last;
        frame.fence = nullptr;
        frame.serial = _againSerial;
        frame.overlaySequence = std::max(frame.overlaySequence, _againOverlaySequence);
        _pending = frame;
    }

    Taken takeLocked()
    {
        Taken taken;
        if (_stopped) {
            taken.stopped = true;

            return taken;
        }
        if (!_pending || !_presentable) {
            return taken;
        }
        if ((_pending->width != _width) || (_pending->height != _height)) {
            if (_pending->fence) {
                taken.dropped.push_back(_pending->fence);
            }
            _pending.reset();
            taken.resized = true;

            return taken;
        }
        taken.taken = true;
        taken.frame = *_pending;
        _pending.reset();
        _presenting = true;
        _last = taken.frame;

        return taken;
    }

    mutable std::mutex _mutex;
    std::condition_variable _wake;
    std::optional<Frame> _pending;
    // The frame taken last, its fence long released, for presentAgain().
    std::optional<Frame> _last;
    bool _againOwed = false;
    std::uint64_t _againSerial = 0;
    std::uint64_t _againOverlaySequence = 0;
    Fence _copied = nullptr;
    bool _presenting = false;
    bool _composeOwed = false;
    bool _presentable = false;
    bool _stopped = false;
    int _width = 0;
    int _height = 0;
    std::uint64_t _swappedSerial = 0;
};

// A rectangle of pixels, top-left origin; empty when width or height is not positive.
struct SceneOverlayRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool empty() const
    {
        return (width <= 0) || (height <= 0);
    }

    SceneOverlayRect united(const SceneOverlayRect& other) const
    {
        if (empty()) {
            return other;
        }
        if (other.empty()) {
            return *this;
        }
        const int left = std::min(x, other.x);
        const int top = std::min(y, other.y);
        const int right = std::max(x + width, other.x + other.width);
        const int bottom = std::max(y + height, other.y + other.height);

        return SceneOverlayRect { left, top, right - left, bottom - top };
    }

    bool operator==(const SceneOverlayRect& other) const
    {
        return (x == other.x) && (y == other.y) && (width == other.width) && (height == other.height);
    }
};

/**
 * @brief The bounds of the pixels that differ between two images of width x height 32-bit pixels,
 * rows top first, each image's rows stride bytes apart; empty when they are the same.
 **/
inline SceneOverlayRect
sceneOverlayDamage(const unsigned char* before,
                   std::ptrdiff_t beforeStride,
                   const unsigned char* after,
                   std::ptrdiff_t afterStride,
                   int width,
                   int height)
{
    const std::size_t rowBytes = std::size_t(std::max(0, width)) * 4;
    const auto rowDiffers = [&](int row) {
        return std::memcmp(before + row * beforeStride, after + row * afterStride, rowBytes) != 0;
    };
    int top = 0;
    while ((top < height) && !rowDiffers(top)) {
        ++top;
    }
    if (top >= height) {
        return SceneOverlayRect();
    }
    int bottom = height - 1;
    while ((bottom > top) && !rowDiffers(bottom)) {
        --bottom;
    }
    int left = width;
    int right = -1;
    for (int row = top; row <= bottom; ++row) {
        const unsigned char* a = before + row * beforeStride;
        const unsigned char* b = after + row * afterStride;
        for (int column = 0; column < left; ++column) {
            if (std::memcmp(a + column * 4, b + column * 4, 4) != 0) {
                left = column;
                break;
            }
        }
        for (int column = width - 1; column > right; --column) {
            if (std::memcmp(a + column * 4, b + column * 4, 4) != 0) {
                right = column;
                break;
            }
        }
    }

    return SceneOverlayRect { left, top, right + 1 - left, bottom + 1 - top };
}

/**
 * @brief Overlay images handed from the thread drawing them to the thread uploading them. Each
 * image posted comes with the area in which it differs from the one before. take(upTo) returns the
 * newest image posted up to sequence upTo, with the union of the areas posted since the last take,
 * which is what an upload of it over the image taken last must cover; images posted after upTo wait
 * for a later take, so that a frame is never blended with an overlay drawn after it was handed
 * over. Without an image up to upTo it returns the image taken last and no damage. Any thread may
 * call any of them.
 **/
template <typename Image>
class SceneOverlayQueue {
public:
    // Posts kept apart at most, the oldest merged into the next beyond that. Posts pile up only
    // while nothing is taken, and a frame then handed over for a merged post shows the image taken
    // before it: an older overlay, never a newer one.
    static constexpr std::size_t kKept = 4;

    struct Taken {
        Image image;
        SceneOverlayRect damage;
        // The number of images posted up to and including image; 0 before any.
        std::uint64_t sequence = 0;
    };

    // Returns the image's sequence, which take() hands out with it.
    std::uint64_t post(const Image& image,
                       const SceneOverlayRect& damage)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_posted.size() >= kKept) {
            _posted[1].damage = _posted[1].damage.united(_posted[0].damage);
            _posted.erase(_posted.begin());
        }
        _posted.push_back(Taken { image, damage, ++_sequence });

        return _sequence;
    }

    // The sequence of the image posted last; 0 before any.
    std::uint64_t newest() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _sequence;
    }

    Taken take(std::uint64_t upTo)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        Taken taken = _taken;
        taken.damage = SceneOverlayRect();
        std::size_t used = 0;
        while ((used < _posted.size()) && (_posted[used].sequence <= upTo)) {
            taken.image = _posted[used].image;
            taken.sequence = _posted[used].sequence;
            taken.damage = taken.damage.united(_posted[used].damage);
            ++used;
        }
        _posted.erase(_posted.begin(), _posted.begin() + std::ptrdiff_t(used));
        _taken.image = taken.image;
        _taken.sequence = taken.sequence;

        return taken;
    }

    // Takes every image posted so far.
    Taken take()
    {
        return take(std::numeric_limits<std::uint64_t>::max());
    }

private:
    mutable std::mutex _mutex;
    std::vector<Taken> _posted;
    Taken _taken {};
    std::uint64_t _sequence = 0;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEPRESENTPACER_H
