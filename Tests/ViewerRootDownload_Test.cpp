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

#include "Global/Macros.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QThreadPool>

#include "Engine/DeviceImage.h"

#include "Gui/ViewerRootDownload.h"

NATRON_NAMESPACE_USING

namespace {

// Counts downloads by the thread that ran them, and holds each one until released so that a test
// can look at a download while it runs.
class GatedDeviceImage
    : public DeviceImage {
public:
    GatedDeviceImage()
        : mainThreadDownloads(0)
        , otherThreadDownloads(0)
        , _open(false)
    {
    }

    virtual std::size_t bytes() const OVERRIDE FINAL { return 4 * 4 * 64 * 64; }

    virtual RectI bounds() const OVERRIDE FINAL { return RectI(0, 0, 64, 64); }

    virtual int nComps() const OVERRIDE FINAL { return 4; }

    virtual ImagePtr downloadToRam() OVERRIDE FINAL
    {
        if (QThread::currentThread() == qApp->thread()) {
            ++mainThreadDownloads;
        } else {
            ++otherThreadDownloads;
        }
        std::unique_lock<std::mutex> k(_mutex);
        _cond.wait(k, [this] { return _open; });

        return ImagePtr();
    }

    virtual ImagePtr evictToRam() OVERRIDE FINAL { return downloadToRam(); }

    void open()
    {
        {
            std::lock_guard<std::mutex> k(_mutex);
            _open = true;
        }
        _cond.notify_all();
    }

    std::atomic<int> mainThreadDownloads;
    std::atomic<int> otherThreadDownloads;

private:
    std::mutex _mutex;
    std::condition_variable _cond;
    bool _open;
};

// Delivery is queued to the main thread, so it only arrives while events are processed.
void
processUntil(const std::function<bool()>& done)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && (timer.elapsed() < 30000)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::yield();
    }
}

} // namespace

TEST(ViewerRootDownload, DownloadsOffTheMainThreadAndDeliversOnIt)
{
    const std::shared_ptr<GatedDeviceImage> root = std::make_shared<GatedDeviceImage>();
    ViewerRootDownload download;
    int delivered = 0;
    bool deliveredOnMainThread = false;
    const bool started = download.start(root, [&](const DeviceImagePtr& doneRoot, const ImagePtr& image) {
        ++delivered;
        deliveredOnMainThread = QThread::currentThread() == qApp->thread();
        EXPECT_EQ(root.get(), doneRoot.get());
        EXPECT_FALSE(image);
    });

    EXPECT_TRUE(started);
    EXPECT_EQ(0, root->mainThreadDownloads.load());
    EXPECT_TRUE(download.isRunning(root.get()));
    EXPECT_EQ(1, download.runningCount());

    // Asking again while it runs starts nothing: a pointer move per event must not queue a
    // download per event.
    int extraDelivered = 0;
    for (int i = 0; i < 20; ++i) {
        EXPECT_FALSE(download.start(root, [&](const DeviceImagePtr&, const ImagePtr&) { ++extraDelivered; }));
    }

    root->open();
    processUntil([&] { return delivered > 0; });

    EXPECT_EQ(1, delivered);
    EXPECT_TRUE(deliveredOnMainThread);
    EXPECT_EQ(0, extraDelivered);
    EXPECT_EQ(0, root->mainThreadDownloads.load());
    EXPECT_EQ(1, root->otherThreadDownloads.load());
    EXPECT_FALSE(download.isRunning(root.get()));
    EXPECT_EQ(0, download.runningCount());
}

TEST(ViewerRootDownload, DropsTheDeliveryOnceDestroyed)
{
    const std::shared_ptr<GatedDeviceImage> root = std::make_shared<GatedDeviceImage>();
    int delivered = 0;
    {
        ViewerRootDownload download;
        EXPECT_TRUE(download.start(root, [&](const DeviceImagePtr&, const ImagePtr&) { ++delivered; }));
    }
    root->open();
    processUntil([&] { return root->otherThreadDownloads.load() > 0; });
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();

    EXPECT_EQ(0, delivered);
    EXPECT_EQ(0, root->mainThreadDownloads.load());
}
