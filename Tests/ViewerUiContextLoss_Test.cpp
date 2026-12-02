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
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QThread>

#include "BaseTest.h"
#include "CountingTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Format.h"
#include "Engine/GenericSchedulerThread.h"
#include "Engine/Node.h"
#include "Engine/OpenGLViewerI.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_USING

namespace {

const int kSize = 64;
// A render that never sees the abort ends on its own after this, so a missed abort fails the test rather than hanging it.
const qint64 kSlowRenderMs = 15000;
const int kWatchdogMs = 60000;

// Aborts the whole test binary when a wait does not return in time: the main thread stuck in a blocking wait cannot fail
// an EXPECT itself.
class Watchdog {
public:
    explicit Watchdog(const char* what)
        : _mutex()
        , _cond()
        , _done(false)
        , _thread([this, what]() {
            std::unique_lock<std::mutex> lock(_mutex);
            if (!_cond.wait_for(lock, std::chrono::milliseconds(kWatchdogMs), [this]() { return _done; })) {
                std::fprintf(stderr, "ViewerUiContextLoss: %s did not return within %d ms\n", what, kWatchdogMs);
                std::fflush(stderr);
                std::abort();
            }
        })
    {
    }

    ~Watchdog()
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _done = true;
        }
        _cond.notify_all();
        _thread.join();
    }

    Watchdog(const Watchdog&) = delete;
    Watchdog& operator=(const Watchdog&) = delete;

private:
    std::mutex _mutex;
    std::condition_variable _cond;
    bool _done;
    std::thread _thread;
};

// The viewer widget as the viewer sees it: the whole frame at 100%, in tiles of the size the viewer cache was set up for.
// Once cleared is set, every call into it counts as a use of a context the viewer no longer has.
class ContextLossFakeViewerUi
    : public OpenGLViewerI {
public:
    bool isViewerUIVisible() const OVERRIDE
    {
        noteUse();
        return true;
    }
    double getZoomFactor() const OVERRIDE
    {
        noteUse();
        return 1.;
    }
    void fitImageToFormat() OVERRIDE { noteUse(); }
    bool isClippingImageToFormat() const OVERRIDE
    {
        noteUse();
        return true;
    }

    RectI getImageRectangleDisplayed(const RectI& pixelRod,
                                     const double /*par*/,
                                     unsigned int /*mipmapLevel*/) OVERRIDE
    {
        noteUse();

        return pixelRod;
    }

    RectI getImageRectangleDisplayedRoundedToTileSize(int /*texIndex*/,
                                                      const RectD& rod,
                                                      const double par,
                                                      unsigned int mipmapLevel,
                                                      std::vector<RectI>* tiles,
                                                      std::vector<RectI>* tilesRounded,
                                                      int* tileSize,
                                                      RectI* roiNotRounded) OVERRIDE
    {
        noteUse();
        const RectI frame(0, 0, kSize >> mipmapLevel, kSize >> mipmapLevel);
        RectI roi = rod.toPixelEnclosing(mipmapLevel, par);
        roi.clip(frame);
        // The viewer cache is tiled at the settings' tile size, so every texture tile must be too.
        const int tile = 1 << appPTR->getCurrentSettings()->getViewerTilesPowerOf2();
        if (tileSize) {
            *tileSize = tile;
        }
        if (roiNotRounded) {
            *roiNotRounded = roi;
        }
        if (roi.isNull()) {
            return roi;
        }
        const RectI rounded((roi.x1 / tile) * tile, (roi.y1 / tile) * tile,
                            ((roi.x2 + tile - 1) / tile) * tile, ((roi.y2 + tile - 1) / tile) * tile);
        for (int y = rounded.y1; y < rounded.y2; y += tile) {
            for (int x = rounded.x1; x < rounded.x2; x += tile) {
                const RectI t(x, y, x + tile, y + tile);
                if (tilesRounded) {
                    tilesRounded->push_back(t);
                }
                if (tiles) {
                    tiles->push_back(t.intersect(roi));
                }
            }
        }

        return rounded;
    }

    RectI getExactImageRectangleDisplayed(int /*texIndex*/,
                                          const RectD& rod,
                                          const double par,
                                          unsigned int mipmapLevel) OVERRIDE
    {
        noteUse();
        RectI roi = rod.toPixelEnclosing(mipmapLevel, par);
        roi.clip(RectI(0, 0, kSize >> mipmapLevel, kSize >> mipmapLevel));

        return roi;
    }

    ImageBitDepthEnum getBitDepth() const OVERRIDE
    {
        noteUse();
        return appPTR->getCurrentSettings()->getViewersBitDepth();
    }
    bool isUserRegionOfInterestEnabled() const OVERRIDE
    {
        noteUse();
        return false;
    }
    RectD getUserRegionOfInterest() const OVERRIDE
    {
        noteUse();
        return RectD();
    }
    void clearPartialUpdateTextures() OVERRIDE { noteUse(); }

    void transferBufferFromRAMtoGPU(const unsigned char* /*ramBuffer*/,
                                    size_t /*bytesCount*/,
                                    const RectI& /*roiRoundedToTileSize*/,
                                    const RectI& /*roi*/,
                                    const TextureRect& /*tileRect*/,
                                    int /*textureIndex*/,
                                    bool /*isPartialRect*/,
                                    bool /*isFirstTile*/,
                                    TexturePtr* /*texture*/) OVERRIDE
    {
        noteUse();
    }

    void setDisplayedEdgeMode(int /*textureIndex*/,
                              EdgeMode /*mode*/) OVERRIDE
    {
        noteUse();
    }

    void endTransferBufferFromRAMToGPU(int /*textureIndex*/,
                                       const TexturePtr& /*texture*/,
                                       const ImagePtr& /*image*/,
                                       int /*time*/,
                                       const RectD& /*rod*/,
                                       double /*par*/,
                                       ImageBitDepthEnum /*depth*/,
                                       unsigned int /*mipmapLevel*/,
                                       double /*gain*/,
                                       double /*gamma*/,
                                       double /*offset*/,
                                       bool /*recenterViewer*/,
                                       const Point& /*viewportCenter*/,
                                       bool /*isPartialRect*/) OVERRIDE
    {
        noteUse();
    }

    void setLastRenderedDeepImage(int /*textureIndex*/, unsigned int /*mipmapLevel*/, const DeepImagePtr& /*deepImage*/) OVERRIDE { noteUse(); }
    void disconnectInputTexture(int /*textureIndex*/, bool /*clearRoD*/) OVERRIDE { noteUse(); }
    void updateColorPicker(int /*textureIndex*/, int /*x*/, int /*y*/) OVERRIDE { noteUse(); }

    void getTextureColorAt(int /*x*/, int /*y*/, double* r, double* g, double* b, double* a) OVERRIDE
    {
        noteUse();
        *r = *g = *b = *a = 0.;
    }

    void makeOpenGLcontextCurrent() OVERRIDE { noteUse(); }
    void removeGUI() OVERRIDE { noteUse(); }
    ViewIdx getCurrentView() const OVERRIDE
    {
        noteUse();
        return ViewIdx(0);
    }

    int getCurrentlyDisplayedTime() const OVERRIDE
    {
        noteUse();

        return (int)timeline->currentFrame();
    }

    void getViewerFrameRange(int* first, int* last) const OVERRIDE
    {
        noteUse();
        *first = 1;
        *last = 1;
    }

    ViewerCompositingOperatorEnum getCompositingOperator() const OVERRIDE
    {
        noteUse();
        return eViewerCompositingOperatorNone;
    }
    void setCompositingOperator(ViewerCompositingOperatorEnum /*op*/) OVERRIDE { noteUse(); }

    TimeLinePtr getTimeline() const OVERRIDE
    {
        noteUse();

        return timeline;
    }

    void saveOpenGLContext() OVERRIDE { noteUse(); }
    void restoreOpenGLContext() OVERRIDE { noteUse(); }
    void clearLastRenderedImage() OVERRIDE { noteUse(); }
    void redrawNow() OVERRIDE { noteUse(); }
    void toWidgetCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE { noteUse(); }
    void toCanonicalCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE { noteUse(); }
    int getWidgetFontHeight() const OVERRIDE
    {
        noteUse();
        return 10;
    }
    int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE
    {
        noteUse();
        return (int)string.size() * 6;
    }
    void swapOpenGLBuffers() OVERRIDE { noteUse(); }
    void redraw() OVERRIDE { noteUse(); }

    void getViewportSize(double& width, double& height) const OVERRIDE
    {
        noteUse();
        width = kSize;
        height = kSize;
    }

    void getPixelScale(double& xScale, double& yScale) const OVERRIDE
    {
        noteUse();
        xScale = 1.;
        yScale = 1.;
    }

    double getScreenPixelRatio() const OVERRIDE
    {
        noteUse();
        return 1.;
    }

    void getBackgroundColour(double& r, double& g, double& b) const OVERRIDE
    {
        noteUse();
        r = g = b = 0.;
    }

    RectD getViewportRect() const OVERRIDE
    {
        noteUse();
        return RectD(0, 0, kSize, kSize);
    }

    void getCursorPosition(double& x, double& y) const OVERRIDE
    {
        noteUse();
        x = 0.;
        y = 0.;
    }

#ifdef NATRON_HAVE_GPU
    ViewerHandoffRung handoffRung() const OVERRIDE
    {
        noteUse();

        return ViewerHandoffRung::Cpu;
    }
#endif

    TimeLinePtr timeline;
    std::atomic<bool> cleared { false };
    mutable std::atomic<int> usesAfterClear { 0 };

private:
    void noteUse() const
    {
        if (cleared.load()) {
            ++usesAfterClear;
        }
    }
};

// Watches the current-frame scheduler of the viewer through the stop-window hook: whether it asked the main thread to
// publish a frame, and whether it went back to idle after a task it took while armed.
class SchedulerWatch {
public:
    SchedulerWatch()
        : _armed(false)
        , _taskTaken(false)
        , _publishRequested(false)
        , _settled(false)
    {
    }

    void arm()
    {
        std::lock_guard<std::mutex> k(_mutex);
        _armed = true;
    }

    void onTaskTaken(GenericSchedulerThread* thread)
    {
        std::lock_guard<std::mutex> k(_mutex);
        if (!_armed) {
            return;
        }
        _taskTaken = true;
        if (!_watched.insert(thread).second) {
            return;
        }
        // Direct connections run on the scheduler thread, so the request is seen while the main thread is not
        // processing events.
        _connections.push_back(QObject::connect(thread, &GenericSchedulerThread::executionOnMainThreadRequested, thread, [this]() {
            {
                std::lock_guard<std::mutex> l(_mutex);
                _publishRequested = true;
            }
            _cond.notify_all(); }, Qt::DirectConnection));
        _connections.push_back(QObject::connect(thread, &GenericSchedulerThread::stateChanged, thread, [this](int state) {
            if (state == (int)GenericSchedulerThread::eThreadStateActive) {
                return;
            }
            std::lock_guard<std::mutex> l(_mutex);
            if (_taskTaken) {
                _settled = true;
            } }, Qt::DirectConnection));
    }

    // Blocks without processing the main thread's events, so a publish requested stays queued until they are next
    // processed.
    void waitForPublishRequested()
    {
        PythonUnlockedWhileWaiting unlocked;
        std::unique_lock<std::mutex> k(_mutex);
        _cond.wait(k, [this]() { return _publishRequested; });
    }

    bool settled() const
    {
        std::lock_guard<std::mutex> k(_mutex);

        return _settled;
    }

    void disconnectAll()
    {
        std::vector<QMetaObject::Connection> connections;
        {
            std::lock_guard<std::mutex> k(_mutex);
            connections.swap(_connections);
            _armed = false;
        }
        for (std::size_t i = 0; i < connections.size(); ++i) {
            QObject::disconnect(connections[i]);
        }
    }

private:
    mutable std::mutex _mutex;
    std::condition_variable _cond;
    bool _armed;
    bool _taskTaken;
    bool _publishRequested;
    bool _settled;
    std::set<GenericSchedulerThread*> _watched;
    std::vector<QMetaObject::Connection> _connections;
};

std::atomic<SchedulerWatch*> gWatch(nullptr);

void
onStopWindowPoint(GenericSchedulerThread* thread,
                  GenericSchedulerThread::StopWindowPointEnum point)
{
    if (point != GenericSchedulerThread::eStopWindowTaskTaken) {
        return;
    }
    SchedulerWatch* const watch = gWatch.load();
    if (watch && dynamic_cast<ViewerCurrentFrameRequestScheduler*>(thread)) {
        watch->onTaskTaken(thread);
    }
}

} // anon namespace

class ViewerUiContextLoss
    : public BaseTest {
protected:
    ViewerUiContextLoss()
        : BaseTest()
        , _rendering(false)
        , _renderSawAbort(false)
        , _viewer(0)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        CountingTestRegistry::reset();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setOrAddProjectFormat(Format(0, 0, kSize, kSize, "viewerUiContextLoss", 1.));
        _slow = createNode(QString::fromUtf8(kTestPluginIDCounting));
        ASSERT_TRUE(bool(_slow));
    }

    virtual void TearDown() OVERRIDE
    {
        GenericSchedulerThread::setStopWindowHookForTesting(nullptr);
        gWatch.store(nullptr);
        _watch.disconnectAll();
        CountingTestRegistry::reset();
        if (_viewer) {
            _viewerNode->quitAnyProcessing_blocking(false);
            _viewer->invalidateUiContext();
        }
        _viewer = 0;
        _viewerNode.reset();
        _slow.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // Leaves the viewer idle with nothing cached, and the scheduler watched from its next task on.
    bool createViewer()
    {
        CreateNodeArgs viewerArgs(PLUGINID_NATRON_VIEWER, getApp()->getProject());
        viewerArgs.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        _viewerNode = getApp()->createNode(viewerArgs);
        if (!_viewerNode) {
            return false;
        }
        _viewer = _viewerNode->isEffectViewer();
        if (!_viewer) {
            return false;
        }
        _ui.timeline = getApp()->getTimeLine();
        _viewer->setUiContext(&_ui);
        connectNodes(_slow, _viewerNode, 0, true);
        RenderEnginePtr engine = _viewer->getRenderEngine();
        if (!engine || !pumpUntil([&engine]() { return !engine->hasThreadsWorking(); }, kWatchdogMs)) {
            return false;
        }
        appPTR->clearAllCaches();
        gWatch.store(&_watch);
        GenericSchedulerThread::setStopWindowHookForTesting(&onStopWindowPoint);
        _watch.arm();

        return true;
    }

    // Keeps the main thread's event loop running, as the schedulers' main-thread requests need.
    static bool pumpUntil(const std::function<bool()>& done,
                          qint64 timeoutMs)
    {
        QElapsedTimer clock;
        clock.start();
        while (!done()) {
            if (clock.elapsed() > timeoutMs) {
                return false;
            }
            QCoreApplication::processEvents();
            QThread::msleep(2);
        }

        return true;
    }

    std::atomic<bool> _rendering;
    std::atomic<bool> _renderSawAbort;
    NodePtr _slow;
    NodePtr _viewerNode;
    ViewerInstance* _viewer;
    ContextLossFakeViewerUi _ui;
    SchedulerWatch _watch;
};

// The viewer's widget goes away while its render is in progress: the render is aborted rather than left to finish, and
// nothing reads the context once it is cleared.
TEST_F(ViewerUiContextLoss, ClearingTheContextMidRenderAbortsTheRender)
{
    ASSERT_TRUE(createViewer());
    CountingTestRegistry::setRenderHook([this](const Node* node) {
        _rendering = true;
        QElapsedTimer clock;
        clock.start();
        while (!node->aborted() && (clock.elapsed() < kSlowRenderMs)) {
            QThread::msleep(2);
        }
        if (node->aborted()) {
            _renderSawAbort = true;
        }
    });

    _viewer->forceFullComputationOnNextFrame();
    _viewer->renderCurrentFrame(true);
    ASSERT_TRUE(pumpUntil([this]() { return _rendering.load(); }, kWatchdogMs)) << "the render never started";

    _viewer->invalidateUiContext();
    _ui.cleared = true;

    ASSERT_TRUE(pumpUntil([this]() { return _watch.settled(); }, kWatchdogMs)) << "the scheduler never went idle";
    EXPECT_TRUE(_renderSawAbort.load()) << "clearing the context did not abort the render in progress";
    EXPECT_EQ(0, _ui.usesAfterClear.load());
}

// The viewer's widget goes away after the scheduler asked the main thread to show a frame but before the main thread
// ran the request: the frame is dropped rather than drawn through a context that is gone.
TEST_F(ViewerUiContextLoss, ClearingTheContextBeforeAFramePublishesDropsTheFrame)
{
    ASSERT_TRUE(createViewer());

    _viewer->forceFullComputationOnNextFrame();
    _viewer->renderCurrentFrame(true);
    {
        Watchdog watchdog("the wait for the frame to be published");
        _watch.waitForPublishRequested();
    }

    _viewer->invalidateUiContext();
    _ui.cleared = true;

    ASSERT_TRUE(pumpUntil([this]() { return _watch.settled(); }, kWatchdogMs)) << "the scheduler never went idle";
    EXPECT_EQ(0, _ui.usesAfterClear.load());
}
