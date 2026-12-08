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
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>

#include "BaseTest.h"
#include "CountingTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/GenericSchedulerThread.h"
#include "Engine/Node.h"
#include "Engine/OpenGLViewerI.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScheduler.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/UpdateViewerParams.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_USING

namespace {

const int kSize = 64;
const int kPlaybackFrames = 1000;
const qint64 kAbortBudgetMs = 500;
// A render that never sees the abort ends on its own after this, so a missed abort shows as a latency over the budget.
const qint64 kSlowRenderMs = 15000;
const qint64 kStartGuardMs = 20000;
const int kWatchdogMs = 60000;

// Aborts the whole test binary when a wait does not return in time: the thread stuck in a blocking wait cannot fail an
// EXPECT itself.
class Watchdog {
public:
    explicit Watchdog(const char* what)
        : _mutex()
        , _cond()
        , _done(false)
        , _thread([this, what]() {
            std::unique_lock<std::mutex> lock(_mutex);
            if (!_cond.wait_for(lock, std::chrono::milliseconds(kWatchdogMs), [this]() { return _done; })) {
                std::fprintf(stderr, "SchedulerAbortLatency: %s did not return within %d ms\n", what, kWatchdogMs);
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

// Aborts the engine and waits for the abort on a thread of its own, timing the two together.
class AbortProbe {
public:
    AbortProbe()
        : _latencyMs(-1)
        , _done(false)
    {
    }

    ~AbortProbe()
    {
        join();
    }

    void start(const RenderEnginePtr& engine,
               bool keepOldestRender = true)
    {
        _thread = std::thread([this, engine, keepOldestRender]() {
            QElapsedTimer clock;
            clock.start();
            engine->abortRenderingNoRestart(keepOldestRender);
            engine->waitForAbortToComplete_not_main_thread();
            _latencyMs = clock.elapsed();
            _done = true;
        });
    }

    bool done() const { return _done.load(); }
    qint64 latencyMs() const { return _latencyMs.load(); }

    void join()
    {
        if (_thread.joinable()) {
            _thread.join();
        }
    }

    AbortProbe(const AbortProbe&) = delete;
    AbortProbe& operator=(const AbortProbe&) = delete;

private:
    std::atomic<qint64> _latencyMs;
    std::atomic<bool> _done;
    std::thread _thread;
};

// The viewer widget as the render thread sees it: the whole frame at 100%, in tiles of the size the viewer cache was set
// up for. It holds no textures.
class AbortFakeViewerUi
    : public OpenGLViewerI {
public:
    bool isViewerUIVisible() const OVERRIDE
    {
        noteCall();
        return true;
    }
    double getZoomFactor() const OVERRIDE
    {
        noteCall();
        return 1.;
    }
    void fitImageToFormat() OVERRIDE { noteCall(); }
    bool isClippingImageToFormat() const OVERRIDE
    {
        noteCall();
        return true;
    }

    RectI getImageRectangleDisplayed(const RectI& pixelRod,
                                     const double /*par*/,
                                     unsigned int /*mipmapLevel*/) OVERRIDE
    {
        noteCall();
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
        noteCall();
        const RectI frame(0, 0, kSize >> mipmapLevel, kSize >> mipmapLevel);
        RectI roi = rod.toPixelEnclosing(mipmapLevel, par);
        roi.clip(frame);
        // The viewer cache is tiled at the settings' tile size and bit depth, so every texture tile must be too.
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
        noteCall();
        RectI roi = rod.toPixelEnclosing(mipmapLevel, par);
        roi.clip(RectI(0, 0, kSize >> mipmapLevel, kSize >> mipmapLevel));

        return roi;
    }

    ImageBitDepthEnum getBitDepth() const OVERRIDE
    {
        noteCall();
        return appPTR->getCurrentSettings()->getViewersBitDepth();
    }
    bool isUserRegionOfInterestEnabled() const OVERRIDE
    {
        noteCall();
        return false;
    }
    RectD getUserRegionOfInterest() const OVERRIDE
    {
        noteCall();
        return RectD();
    }
    void clearPartialUpdateTextures() OVERRIDE { noteCall(); }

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
        noteCall();
    }

    void endTransferBufferFromRAMToGPU(int /*textureIndex*/,
                                       const TexturePtr& /*texture*/,
                                       const ImagePtr& /*image*/,
                                       int time,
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
        noteCall();
        std::lock_guard<std::mutex> k(shownMutex);
        shownTimes.push_back(time);
    }

    std::vector<int> takeShownTimes()
    {
        std::lock_guard<std::mutex> k(shownMutex);
        std::vector<int> ret;
        ret.swap(shownTimes);

        return ret;
    }

    void disconnectInputTexture(int /*textureIndex*/, bool /*clearRoD*/) OVERRIDE { noteCall(); }
    void updateColorPicker(int /*textureIndex*/, int /*x*/, int /*y*/) OVERRIDE { noteCall(); }

    void getTextureColorAt(int /*x*/, int /*y*/, double* r, double* g, double* b, double* a) OVERRIDE
    {
        noteCall();
        *r = *g = *b = *a = 0.;
    }

    void makeOpenGLcontextCurrent() OVERRIDE { noteCall(); }
    void removeGUI() OVERRIDE { noteCall(); }
    ViewIdx getCurrentView() const OVERRIDE
    {
        noteCall();
        return ViewIdx(0);
    }

    int getCurrentlyDisplayedTime() const OVERRIDE
    {
        noteCall();
        return (int)getTimeline()->currentFrame();
    }

    void getViewerFrameRange(int* first, int* last) const OVERRIDE
    {
        noteCall();
        std::function<void()> hook;
        if (QThread::currentThread() == QCoreApplication::instance()->thread()) {
            std::lock_guard<std::mutex> k(frameRangeHookMutex);
            hook.swap(frameRangeHook);
        }
        if (hook) {
            hook();
        }
        *first = rangeFirst.load();
        *last = rangeLast.load();
    }

    // Runs once, the next time the main thread reads the frame range: a playback restart reads it before it queues its
    // task.
    void setFrameRangeHook(const std::function<void()>& hook)
    {
        std::lock_guard<std::mutex> k(frameRangeHookMutex);
        frameRangeHook = hook;
    }

    ViewerCompositingOperatorEnum getCompositingOperator() const OVERRIDE
    {
        noteCall();
        return eViewerCompositingOperatorNone;
    }
    void setCompositingOperator(ViewerCompositingOperatorEnum /*op*/) OVERRIDE { noteCall(); }

    TimeLinePtr getTimeline() const OVERRIDE
    {
        noteCall();
        return timeline;
    }

    void saveOpenGLContext() OVERRIDE { noteCall(); }
    void restoreOpenGLContext() OVERRIDE { noteCall(); }
    void clearLastRenderedImage() OVERRIDE { noteCall(); }
    void redrawNow() OVERRIDE { noteCall(); }
    void toWidgetCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE { noteCall(); }
    void toCanonicalCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE { noteCall(); }
    int getWidgetFontHeight() const OVERRIDE
    {
        noteCall();
        return 10;
    }
    int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE
    {
        noteCall();
        return (int)string.size() * 6;
    }
    void swapOpenGLBuffers() OVERRIDE { noteCall(); }
    void redraw() OVERRIDE { noteCall(); }

    void getViewportSize(double& width, double& height) const OVERRIDE
    {
        noteCall();
        width = kSize;
        height = kSize;
    }

    void getPixelScale(double& xScale, double& yScale) const OVERRIDE
    {
        noteCall();
        xScale = 1.;
        yScale = 1.;
    }

    double getScreenPixelRatio() const OVERRIDE
    {
        noteCall();
        return 1.;
    }

    void getBackgroundColour(double& r, double& g, double& b) const OVERRIDE
    {
        noteCall();
        r = g = b = 0.;
    }

    RectD getViewportRect() const OVERRIDE
    {
        noteCall();
        return RectD(0, 0, kSize, kSize);
    }

    void getCursorPosition(double& x, double& y) const OVERRIDE
    {
        noteCall();
        x = 0.;
        y = 0.;
    }

    // Set while the viewer holds no context, so that a call through a pointer kept past its clear is counted.
    void setDetached(bool isDetached)
    {
        detached = isDetached;
    }

    int takeCallsWhileDetached()
    {
        return callsWhileDetached.exchange(0);
    }

    TimeLinePtr timeline;
    std::atomic<int> rangeFirst { 1 };
    std::atomic<int> rangeLast { kPlaybackFrames };
    std::mutex shownMutex;
    // The time of every image the viewer was handed for display.
    std::vector<int> shownTimes;

private:
    void noteCall() const
    {
        if (detached.load()) {
            ++callsWhileDetached;
        }
    }

    std::atomic<bool> detached { false };
    mutable std::atomic<int> callsWhileDetached { 0 };
    mutable std::mutex frameRangeHookMutex;
    mutable std::function<void()> frameRangeHook;
};

// The frames the display scheduler displayed, in order, each with when it did.
class DisplayedFrames {
public:
    explicit DisplayedFrames(const RenderEnginePtr& engine)
        : _mutex()
        , _frames()
        , _clock()
        , _connection()
    {
        _clock.start();
        _connection = QObject::connect(engine.get(), &RenderEngine::frameRendered, engine.get(), [this](int time, double /*progress*/) {
            std::lock_guard<std::mutex> k(_mutex);
            _frames.push_back(std::make_pair(time, _clock.elapsed())); }, Qt::DirectConnection);
    }

    ~DisplayedFrames()
    {
        QObject::disconnect(_connection);
    }

    std::size_t count() const
    {
        std::lock_guard<std::mutex> k(_mutex);

        return _frames.size();
    }

    std::vector<std::pair<int, qint64>> frames() const
    {
        std::lock_guard<std::mutex> k(_mutex);

        return _frames;
    }

    DisplayedFrames(const DisplayedFrames&) = delete;
    DisplayedFrames& operator=(const DisplayedFrames&) = delete;

private:
    mutable std::mutex _mutex;
    std::vector<std::pair<int, qint64>> _frames;
    QElapsedTimer _clock;
    QMetaObject::Connection _connection;
};

// Enough pool threads and parallel renders for the frames in flight a playback needs to keep up, whatever the runner's
// core count: the renders below sleep rather than compute.
class PlaybackConcurrencyScope {
public:
    PlaybackConcurrencyScope()
        : _savedPoolThreads(QThreadPool::globalInstance()->maxThreadCount())
        , _savedParallelRenders(appPTR->getCurrentSettings()->getNumberOfParallelRenders())
    {
        QThreadPool::globalInstance()->setMaxThreadCount(std::max(8, _savedPoolThreads));
        appPTR->getCurrentSettings()->setNumberOfParallelRenders(8);
    }

    ~PlaybackConcurrencyScope()
    {
        appPTR->getCurrentSettings()->setNumberOfParallelRenders(_savedParallelRenders);
        QThreadPool::globalInstance()->setMaxThreadCount(_savedPoolThreads);
    }

    PlaybackConcurrencyScope(const PlaybackConcurrencyScope&) = delete;
    PlaybackConcurrencyScope& operator=(const PlaybackConcurrencyScope&) = delete;

private:
    int _savedPoolThreads;
    int _savedParallelRenders;
};

} // namespace

class SchedulerAbortLatency
    : public BaseTest {
protected:
    SchedulerAbortLatency()
        : BaseTest()
        , _rendering(false)
        , _probeStarted(false)
        , _probeInHook(false)
        , _viewer(0)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        CountingTestRegistry::reset();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setOrAddProjectFormat(Format(0, 0, kSize, kSize, "schedulerAbortLatency", 1.));
        _slow = createNode(QString::fromUtf8(kTestPluginIDCounting));
        ASSERT_TRUE(bool(_slow));
    }

    virtual void TearDown() OVERRIDE
    {
        CountingTestRegistry::reset();
        if (_viewer) {
            // A test that failed with a playback still running would otherwise leave its render threads reading the UI
            // context after it is gone.
            _viewerNode->quitAnyProcessing_blocking(false);
            _viewer->invalidateUiContext();
        }
        _viewer = 0;
        _viewerNode.reset();
        _slow.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // Every render of the slow effect holds its thread until the render is aborted. With probeEngine set, the first one
    // also starts the abort from a thread of its own, so the abort lands while the render is in progress.
    void installSlowRender(const RenderEnginePtr& probeEngine = RenderEnginePtr())
    {
        _probeEngine = probeEngine;
        _probeInHook = bool(probeEngine);
        CountingTestRegistry::setRenderHook([this](const Node* node) {
            _rendering = true;
            if (_probeInHook && !_probeStarted.exchange(true)) {
                _probe.start(_probeEngine);
            }
            QElapsedTimer clock;
            clock.start();
            while (!node->aborted() && (clock.elapsed() < kSlowRenderMs)) {
                QThread::msleep(2);
            }
        });
    }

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

        return true;
    }

    void setSlowKnobs(int delayMs)
    {
        KnobInt* delay = dynamic_cast<KnobInt*>(_slow->getKnobByName("delayMs").get());
        KnobBool* frameVarying = dynamic_cast<KnobBool*>(_slow->getKnobByName("frameVarying").get());
        ASSERT_TRUE(delay != NULL);
        ASSERT_TRUE(frameVarying != NULL);
        delay->setValue(delayMs);
        // Every frame then renders, rather than reusing the first frame's image.
        frameVarying->setValue(true);
    }

    static void stopPlayback(const RenderEnginePtr& engine)
    {
        engine->abortRenderingNoRestart();
        if (!pumpUntil([&engine]() { return !engine->isDoingSequentialRender(); }, kWatchdogMs)) {
            // Frame listeners are direct-connection lambdas on locals; unwinding past a live playback would call them after they are destroyed.
            std::fprintf(stderr, "the playback did not stop once aborted\n");
            std::abort();
        }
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

    // The render is in progress: aborts it and waits for the abort while the main thread keeps its event loop going.
    void expectAbortWithinBudget(const RenderEnginePtr& engine,
                                 bool keepOldestRender = true)
    {
        ASSERT_TRUE(pumpUntil([this]() { return _rendering.load(); }, kStartGuardMs)) << "the slow render never started";
        {
            Watchdog watchdog("the abort wait");
            _probe.start(engine, keepOldestRender);
            pumpUntil([this]() { return _probe.done(); }, 2 * kWatchdogMs);
            _probe.join();
        }
        EXPECT_LT(_probe.latencyMs(), kAbortBudgetMs);
        pumpUntil([]() { return false; }, 50);
    }

    NodePtr _slow;
    NodePtr _viewerNode;
    std::atomic<bool> _rendering;
    std::atomic<bool> _probeStarted;
    bool _probeInHook;
    RenderEnginePtr _probeEngine;
    AbortProbe _probe;
    ViewerInstance* _viewer;
    AbortFakeViewerUi _ui;
};

// A blocking render of the writer's DefaultScheduler, aborted from inside the render of its first frame.
TEST_F(SchedulerAbortLatency, WriterAbortReturnsWithinBudget)
{
    NodePtr writer = createNativeWriter();
    ASSERT_TRUE(bool(writer));
    connectNodes(_slow, writer, 0, true);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writer->setOutputFilesForWriter((tmp.path() + QString::fromUtf8("/abort.####.exr")).toStdString());
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);

    installSlowRender(writerEffect->getRenderEngine());

    std::list<AppInstance::RenderWork> works;
    works.push_back(AppInstance::RenderWork(writerEffect, 1, 50, 1, false));
    {
        Watchdog watchdog("the blocking writer render");
        getApp()->startWritersRendering(eRenderModeBlocking, works);
    }
    _probe.join();

    ASSERT_TRUE(_probe.done());
    EXPECT_LT(_probe.latencyMs(), kAbortBudgetMs);
}

// A frame of this graph queues more source renders than the pool runs at once, which fails the load test straight after
// every admission: the frame that replaces an ended one must still be admitted, with the next frames rendering alongside.
TEST_F(SchedulerAbortLatency, WriterRangeOfAWideGraphRendersFramesInParallel)
{
    const int kLeaves = 16;
    const int kLeafRenderMs = 20;
    const int kPoolThreads = 4;
    const int kFrames = 6;

    std::vector<NodePtr> level;
    level.push_back(_slow);
    for (int i = 1; i < kLeaves; ++i) {
        NodePtr leaf = createNode(QString::fromUtf8(kTestPluginIDCounting));
        ASSERT_TRUE(bool(leaf));
        level.push_back(leaf);
    }
    for (std::size_t i = 0; i < level.size(); ++i) {
        KnobInt* delay = dynamic_cast<KnobInt*>(level[i]->getKnobByName("delayMs").get());
        KnobBool* frameVarying = dynamic_cast<KnobBool*>(level[i]->getKnobByName("frameVarying").get());
        ASSERT_TRUE(delay != NULL);
        ASSERT_TRUE(frameVarying != NULL);
        delay->setValue(kLeafRenderMs);
        frameVarying->setValue(true);
    }
    while (level.size() > 1) {
        std::vector<NodePtr> next;
        for (std::size_t i = 0; i + 1 < level.size(); i += 2) {
            NodePtr merge = createNode(QString::fromUtf8(kTestPluginIDCountingMerge));
            ASSERT_TRUE(bool(merge));
            connectNodes(level[i], merge, 0, true);
            connectNodes(level[i + 1], merge, 1, true);
            next.push_back(merge);
        }
        level.swap(next);
    }

    NodePtr writer = createNativeWriter();
    ASSERT_TRUE(bool(writer));
    connectNodes(level.front(), writer, 0, true);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writer->setOutputFilesForWriter((tmp.path() + QString::fromUtf8("/wide.####.exr")).toStdString());
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);
    RenderEnginePtr engine = writerEffect->getRenderEngine();
    ASSERT_TRUE(bool(engine));

    const int savedPoolThreads = QThreadPool::globalInstance()->maxThreadCount();
    const int savedParallelRenders = appPTR->getCurrentSettings()->getNumberOfParallelRenders();
    QThreadPool::globalInstance()->setMaxThreadCount(kPoolThreads);
    appPTR->getCurrentSettings()->setNumberOfParallelRenders(kPoolThreads);

    std::list<AppInstance::RenderWork> works;
    works.push_back(AppInstance::RenderWork(writerEffect, 1, kFrames, 1, false));
    {
        Watchdog watchdog("the blocking writer render");
        getApp()->startWritersRendering(eRenderModeBlocking, works);
    }

    appPTR->getCurrentSettings()->setNumberOfParallelRenders(savedParallelRenders);
    QThreadPool::globalInstance()->setMaxThreadCount(savedPoolThreads);

    EXPECT_EQ(kFrames, (int)QDir(tmp.path()).entryList(QStringList(QString::fromUtf8("wide.*.exr")), QDir::Files).size());
    EXPECT_GT(engine->getMaxFramesInFlight(), 1) << "the frames rendered one at a time";
}

// Playback of the viewer's display scheduler, aborted while its frame renders are in progress.
TEST_F(SchedulerAbortLatency, ViewerPlaybackAbortReturnsWithinBudget)
{
    ASSERT_TRUE(createViewer());
    installSlowRender();
    RenderEnginePtr engine = _viewer->getRenderEngine();
    ASSERT_TRUE(bool(engine));

    engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
    expectAbortWithinBudget(engine);
}

// Playback renders its frames on the global pool: neither a thread per frame nor the fallback worker is started for a
// graph the RenderScheduler can render.
TEST_F(SchedulerAbortLatency, ViewerPlaybackStartsNoFrameThreads)
{
    ASSERT_TRUE(createViewer());
    RenderEnginePtr engine = _viewer->getRenderEngine();
    ASSERT_TRUE(bool(engine));

    std::atomic<int> framesShown { 0 };
    QMetaObject::Connection onFrame = QObject::connect(engine.get(), &RenderEngine::frameRendered, engine.get(), [&framesShown](int /*time*/, double /*progress*/) { ++framesShown; }, Qt::DirectConnection);
    const int threadsBefore = OutputSchedulerThread::getFrameThreadsStartedForTests();
    const int poolWaitsBefore = FrameFuture::getPoolThreadWaitsForTests();
    engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
    const bool played = pumpUntil([&framesShown]() { return framesShown.load() >= 5; }, kWatchdogMs);
    engine->abortRenderingNoRestart();
    const bool stopped = pumpUntil([&engine]() { return !engine->isDoingSequentialRender(); }, kWatchdogMs);
    QObject::disconnect(onFrame);

    EXPECT_TRUE(played) << "only " << framesShown.load() << " frame(s) were displayed";
    EXPECT_TRUE(stopped) << "the playback did not stop once aborted";
    EXPECT_EQ(0, OutputSchedulerThread::getFrameThreadsStartedForTests() - threadsBefore);
    // The pool threads that finish the frames read what the frames rendered without waiting for them.
    EXPECT_EQ(0, FrameFuture::getPoolThreadWaitsForTests() - poolWaitsBefore);
}

// The current-frame scheduler, whose render runs on its backup thread in Task graph mode, aborted mid-render. The abort
// must not keep the oldest render: that one is the render in progress, which a keep-oldest abort deliberately lets finish.
TEST_F(SchedulerAbortLatency, ViewerCurrentFrameAbortReturnsWithinBudget)
{
    ASSERT_TRUE(createViewer());
    installSlowRender();
    RenderEnginePtr engine = _viewer->getRenderEngine();
    ASSERT_TRUE(bool(engine));

    _viewer->renderCurrentFrame(true);
    expectAbortWithinBudget(engine, false);
}

// The display drains the frames buffered ahead at the playback rate while admission keeps the next ones rendering, so
// the playback shows no gap of a render's length each time the buffer runs dry.
TEST_F(SchedulerAbortLatency, ViewerPlaybackAdmitsWhileTheBufferDrains)
{
    const int kRenderMs = 400;
    const double kFps = 10.;
    const qint64 kPeriodMs = 100;
    const std::size_t kWarmUpFrames = 5;
    const std::size_t kFramesToCheck = 30;

    // The renders in flight are capped at three per hardware thread, which must cover a render's length of frames.
    const int idealThreads = appPTR->getHardwareIdealThreadCount();
    if (3 * idealThreads < kRenderMs / kPeriodMs + 2) {
        std::printf("skipped: %d hardware thread(s) cap the buffer below the frames a %d ms render needs at %g fps\n", idealThreads, kRenderMs, kFps);
        return;
    }

    ASSERT_TRUE(createViewer());
    setSlowKnobs(kRenderMs);
    PlaybackConcurrencyScope concurrency;
    RenderEnginePtr engine = _viewer->getRenderEngine();
    ASSERT_TRUE(bool(engine));
    engine->setPlaybackMode(ePlaybackModeOnce);
    engine->setDesiredFPS(kFps);

    DisplayedFrames shown(engine);
    engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
    const bool played = pumpUntil([&shown]() { return shown.count() >= kWarmUpFrames + kFramesToCheck; }, kWatchdogMs);
    stopPlayback(engine);

    ASSERT_TRUE(played) << "only " << shown.count() << " frame(s) were displayed";
    const std::vector<std::pair<int, qint64>> frames = shown.frames();
    qint64 maxGapMs = 0;
    int gapAfterFrame = -1;
    for (std::size_t i = kWarmUpFrames + 1; i < frames.size(); ++i) {
        const qint64 gap = frames[i].second - frames[i - 1].second;
        if (gap > maxGapMs) {
            maxGapMs = gap;
            gapAfterFrame = frames[i - 1].first;
        }
    }
    // A frame admitted only once the buffer ran dry shows as a gap of a whole render, four periods here.
    EXPECT_LT(maxGapMs, (kPeriodMs * 5) / 2) << "the display waited " << maxGapMs << " ms after frame " << gapAfterFrame;
}

// Moving the in and out points while the buffer holds frames past them: the playback goes on, inside the new range only.
TEST_F(SchedulerAbortLatency, ViewerPlaybackFollowsAFrameRangeChange)
{
    const int kNewFirst = 200;
    const int kNewLast = 220;
    const std::size_t kFramesBeforeChange = 20;
    const std::size_t kFramesAfterChange = 40;
    // The frame the display had taken when the range changed may still show.
    const std::size_t kGraceFrames = 2;

    ASSERT_TRUE(createViewer());
    setSlowKnobs(5);
    PlaybackConcurrencyScope concurrency;
    RenderEnginePtr engine = _viewer->getRenderEngine();
    ASSERT_TRUE(bool(engine));
    engine->setPlaybackMode(ePlaybackModeLoop);
    // Slower than the renders, so that the buffer is full when the range changes.
    engine->setDesiredFPS(30.);

    DisplayedFrames shown(engine);
    engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
    const bool started = pumpUntil([&shown, kFramesBeforeChange]() { return shown.count() >= kFramesBeforeChange; }, kWatchdogMs);
    const std::size_t shownAtChange = shown.count();
    _ui.rangeFirst = kNewFirst;
    _ui.rangeLast = kNewLast;
    const bool resumed = started && pumpUntil([&shown, shownAtChange, kFramesAfterChange]() { return shown.count() >= shownAtChange + kFramesAfterChange; }, kWatchdogMs);
    stopPlayback(engine);

    ASSERT_TRUE(started) << "only " << shown.count() << " frame(s) were displayed before the range changed";
    EXPECT_TRUE(resumed) << "the playback stalled after the range changed: " << (shown.count() - shownAtChange) << " frame(s) since";
    const std::vector<std::pair<int, qint64>> frames = shown.frames();
    for (std::size_t i = shownAtChange + kGraceFrames; i < frames.size(); ++i) {
        EXPECT_TRUE((frames[i].first >= kNewFirst) && (frames[i].first <= kNewLast)) << "frame " << frames[i].first << " is outside the new range";
    }
}

// A playback aborted while its scheduler thread prepares a frame stops at once, and the next playback on that thread
// still renders and displays its frames rather than reading itself as aborted.
TEST_F(SchedulerAbortLatency, ViewerPlaybackAfterAnAbortInPrepareRendersFrames)
{
    const int kSecondStart = 500;

    ASSERT_TRUE(createViewer());
    setSlowKnobs(0);
    RenderEnginePtr engine = _viewer->getRenderEngine();
    ASSERT_TRUE(bool(engine));
    engine->setPlaybackMode(ePlaybackModeOnce);

    std::shared_ptr<std::atomic<bool>> holdPrepare = std::make_shared<std::atomic<bool>>(true);
    std::shared_ptr<std::atomic<bool>> inPrepare = std::make_shared<std::atomic<bool>>(false);
    // A frame's region of definition is computed on the scheduler thread while it prepares the frame.
    CountingTestRegistry::setRegionOfDefinitionHook([holdPrepare, inPrepare](const Node* node) {
        if (!holdPrepare->load() || !dynamic_cast<OutputSchedulerThread*>(QThread::currentThread())) {
            return;
        }
        *inPrepare = true;
        QElapsedTimer clock;
        clock.start();
        while (!node->aborted() && (clock.elapsed() < kSlowRenderMs)) {
            QThread::msleep(2);
        }
    });

    engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
    ASSERT_TRUE(pumpUntil([inPrepare]() { return inPrepare->load(); }, kStartGuardMs)) << "the scheduler thread never prepared a frame";
    {
        Watchdog watchdog("the abort wait");
        _probe.start(engine);
        pumpUntil([this]() { return _probe.done(); }, 2 * kWatchdogMs);
        _probe.join();
    }
    EXPECT_LT(_probe.latencyMs(), kAbortBudgetMs);
    ASSERT_TRUE(pumpUntil([&engine]() { return !engine->isDoingSequentialRender(); }, kWatchdogMs)) << "the aborted playback did not stop";

    *holdPrepare = false;
    _ui.takeShownTimes();
    getApp()->getTimeLine()->seekFrame(kSecondStart, false, NULL, eTimelineChangeReasonOtherSeek);
    pumpUntil([]() { return false; }, 50);
    _ui.takeShownTimes();

    std::vector<int> shownTimes;
    engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
    const bool displayed = pumpUntil([this, &shownTimes, kSecondStart]() {
        const std::vector<int> more = _ui.takeShownTimes();
        shownTimes.insert(shownTimes.end(), more.begin(), more.end());
        int n = 0;
        for (std::size_t i = 0; i < shownTimes.size(); ++i) {
            n += (shownTimes[i] > kSecondStart) ? 1 : 0;
        }

        return n >= 3;
    },
                                     kWatchdogMs);
    stopPlayback(engine);
    CountingTestRegistry::setRegionOfDefinitionHook(CountingTestRegistry::RenderHook());

    EXPECT_TRUE(displayed) << "the second playback displayed " << shownTimes.size() << " image(s)";
    const std::vector<double> renderTimes = CountingTestRegistry::renderTimes(_slow);
    int rendersPastStart = 0;
    for (std::size_t i = 0; i < renderTimes.size(); ++i) {
        rendersPastStart += (renderTimes[i] > kSecondStart) ? 1 : 0;
    }
    EXPECT_GE(rendersPastStart, 3);
}

namespace {

// Counts the frames the playback scheduler thread prepares, through the region of definition it computes for each, and
// can hold that thread inside the next one until released.
struct PlaybackPrepareGate {
    std::atomic<int> prepares { 0 };
    std::atomic<bool> holdNext { false };
    std::atomic<bool> held { false };
    std::atomic<bool> release { false };

    static CountingTestRegistry::RenderHook hookFor(const std::shared_ptr<PlaybackPrepareGate>& gate)
    {
        return [gate](const Node* /*node*/) {
            if (!dynamic_cast<OutputSchedulerThread*>(QThread::currentThread())) {
                return;
            }
            ++gate->prepares;
            if (!gate->holdNext.exchange(false)) {
                return;
            }
            gate->held = true;
            // Deaf to the abort, so the playback still reads as working while the main thread takes its events.
            QElapsedTimer clock;
            clock.start();
            while (!gate->release.load() && (clock.elapsed() < kSlowRenderMs)) {
                QThread::msleep(2);
            }
        };
    }
};

} // namespace

// A current-frame request the event loop takes while a stopped playback is still winding down renders the current
// frame. Restarting the playback instead would queue a task its thread takes once the stop reads as complete.
TEST_F(SchedulerAbortLatency, ViewerPlaybackPreparesNoFrameOnceStopped)
{
    ASSERT_TRUE(createViewer());
    setSlowKnobs(5);
    RenderEnginePtr engine = _viewer->getRenderEngine();
    ASSERT_TRUE(bool(engine));
    engine->setPlaybackMode(ePlaybackModeLoop);

    std::shared_ptr<PlaybackPrepareGate> gate = std::make_shared<PlaybackPrepareGate>();
    CountingTestRegistry::setRegionOfDefinitionHook(PlaybackPrepareGate::hookFor(gate));

    engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
    const bool played = pumpUntil([gate]() { return gate->prepares.load() >= 3; }, kStartGuardMs);
    gate->holdNext = true;
    const bool held = played && pumpUntil([gate]() { return gate->held.load(); }, kStartGuardMs);
    if (!held) {
        gate->holdNext = false;
        gate->release = true;
    }

    engine->abortRenderingNoRestart();
    _viewer->renderCurrentFrame(true);
    // The request reaches the engine through a queued signal.
    pumpUntil([]() { return false; }, 50);
    const bool workingWhenRequested = engine->isDoingSequentialRender();
    gate->release = true;
    const bool stopped = pumpUntil([&engine]() { return !engine->isDoingSequentialRender(); }, kWatchdogMs);
    const int preparesAtStop = gate->prepares.load();
    pumpUntil([]() { return false; }, 500);
    const int preparesAfterStop = gate->prepares.load() - preparesAtStop;
    stopPlayback(engine);
    CountingTestRegistry::setRegionOfDefinitionHook(CountingTestRegistry::RenderHook());

    EXPECT_TRUE(played) << "the playback prepared " << preparesAtStop << " frame(s)";
    EXPECT_TRUE(held) << "the scheduler thread was never held in a prepare";
    EXPECT_TRUE(workingWhenRequested) << "the playback had stopped before the request was taken";
    EXPECT_TRUE(stopped) << "the playback did not stop";
    EXPECT_EQ(0, preparesAfterStop);
    EXPECT_FALSE(engine->isDoingSequentialRender());
}

namespace {

// A stop made off the main thread, as a render failure makes it, run from inside a current-frame request's restart of
// the playback, between its read of auto-restart and the task it queues.
struct OffMainThreadStop {
    std::thread thread;
    std::atomic<bool> started { false };
    std::atomic<bool> finished { false };
    std::atomic<bool> autoRestartWhenStarted { false };
    // Read before the hook returns, while the restart still holds whatever keeps the stop out. Read after the restart
    // returns, it races the stop the restart's unlock wakes, and a loaded machine loses that race.
    std::atomic<bool> finishedBeforeHookReturned { false };

    void startAndWait(const RenderEnginePtr& engine,
                      qint64 waitMs)
    {
        autoRestartWhenStarted = engine->isPlaybackAutoRestartEnabled();
        started = true;
        thread = std::thread([this, engine]() {
            engine->abortRenderingNoRestart();
            finished = true;
        });
        QElapsedTimer clock;
        clock.start();
        while (!finished.load() && (clock.elapsed() < waitMs)) {
            QThread::msleep(2);
        }
        finishedBeforeHookReturned = finished.load();
    }

    ~OffMainThreadStop()
    {
        if (thread.joinable()) {
            thread.join();
        }
    }
};

} // namespace

// A stop made off the main thread while a current-frame request restarts the playback either lands before the request
// reads auto-restart, or waits until its restart is queued and drops it. Either way no frame is prepared once the
// playback has stopped.
TEST_F(SchedulerAbortLatency, ViewerPlaybackStopOffTheMainThreadDropsARacingRestart)
{
    const qint64 kStopWaitMs = 300;

    ASSERT_TRUE(createViewer());
    setSlowKnobs(5);
    RenderEnginePtr engine = _viewer->getRenderEngine();
    ASSERT_TRUE(bool(engine));
    engine->setPlaybackMode(ePlaybackModeLoop);

    std::shared_ptr<PlaybackPrepareGate> gate = std::make_shared<PlaybackPrepareGate>();
    CountingTestRegistry::setRegionOfDefinitionHook(PlaybackPrepareGate::hookFor(gate));

    engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
    const bool played = pumpUntil([gate]() { return gate->prepares.load() >= 3; }, kStartGuardMs);

    // Held in a prepare, the playback thread cannot act on the request's abort, so the restart is queued behind it
    // whichever way the race goes.
    gate->holdNext = true;
    const bool held = played && pumpUntil([gate]() { return gate->held.load(); }, kStartGuardMs);
    if (!held) {
        gate->holdNext = false;
        gate->release = true;
    }

    bool finishedInsideRestart = false;
    bool stopped = false;
    int preparesAtStop = 0;
    int preparesAfterStop = 0;
    std::shared_ptr<OffMainThreadStop> stop = std::make_shared<OffMainThreadStop>();
    if (held) {
        _ui.setFrameRangeHook([stop, engine]() { stop->startAndWait(engine, kStopWaitMs); });
        engine->renderCurrentFrame(false, true);
        // Called here rather than from the event loop, so that no other event reads the frame range first.
        engine->onCurrentFrameRenderRequestPosted();
        _ui.setFrameRangeHook(std::function<void()>());
        finishedInsideRestart = stop->finishedBeforeHookReturned.load();
        if (stop->thread.joinable()) {
            stop->thread.join();
        }
        gate->release = true;
        stopped = pumpUntil([&engine]() { return !engine->isDoingSequentialRender(); }, kWatchdogMs);
        preparesAtStop = gate->prepares.load();
        pumpUntil([]() { return false; }, 500);
        preparesAfterStop = gate->prepares.load() - preparesAtStop;
    }
    if (stop->thread.joinable()) {
        stop->thread.join();
    }
    stopPlayback(engine);
    CountingTestRegistry::setRegionOfDefinitionHook(CountingTestRegistry::RenderHook());

    ASSERT_TRUE(played) << "the playback prepared " << gate->prepares.load() << " frame(s)";
    ASSERT_TRUE(held) << "the scheduler thread was never held in a prepare";
    ASSERT_TRUE(stop->started.load()) << "the request did not restart the playback";
    EXPECT_TRUE(stop->autoRestartWhenStarted.load()) << "the request restarted a playback with auto-restart off";
    EXPECT_FALSE(finishedInsideRestart) << "the stop ran between the restart's read of auto-restart and its queued task";
    EXPECT_TRUE(stopped) << "the playback played on after the stop";
    EXPECT_EQ(0, preparesAfterStop);
    EXPECT_FALSE(engine->isPlaybackAutoRestartEnabled());
}

// The viewer's widget goes away again and again while its playback prepares and renders frames, at a spread of points
// in the playback. Nothing is handed to the widget once its context is cleared, and the viewer plays again once it has
// one back.
TEST_F(SchedulerAbortLatency, ViewerPlaybackSurvivesItsUiContextClearedInALoop)
{
    const int kRounds = 20;

    ASSERT_TRUE(createViewer());
    setSlowKnobs(5);
    PlaybackConcurrencyScope concurrency;
    RenderEnginePtr engine = _viewer->getRenderEngine();
    ASSERT_TRUE(bool(engine));
    engine->setPlaybackMode(ePlaybackModeLoop);

    std::shared_ptr<PlaybackPrepareGate> gate = std::make_shared<PlaybackPrepareGate>();
    CountingTestRegistry::setRegionOfDefinitionHook(PlaybackPrepareGate::hookFor(gate));

    int roundsPrepared = 0;
    int roundsLeftToTheClear = 0;
    int roundsEndedByTheClear = 0;
    std::size_t shownAfterClear = 0;
    int callsAfterClear = 0;
    for (int i = 0; i < kRounds; ++i) {
        // Every round prepares its frames afresh rather than taking them from the cache.
        appPTR->clearAllCaches();
        _ui.setDetached(false);
        _viewer->setUiContext(&_ui);
        const int preparesBefore = gate->prepares.load();
        const int preparesWanted = 1 + (i % 4);
        engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
        if (pumpUntil([gate, preparesBefore, preparesWanted]() { return gate->prepares.load() - preparesBefore >= preparesWanted; }, kStartGuardMs)) {
            ++roundsPrepared;
        }
        _viewer->invalidateUiContext();
        _ui.setDetached(true);
        _ui.takeShownTimes();
        // Every other round leaves the stop to the clear alone, as closing a viewer in the GUI does.
        if (i % 2) {
            ++roundsLeftToTheClear;
            if (pumpUntil([&engine]() { return !engine->isDoingSequentialRender(); }, kWatchdogMs)) {
                ++roundsEndedByTheClear;
            } else {
                stopPlayback(engine);
            }
        } else {
            stopPlayback(engine);
        }
        // Frames handed to the main thread before the stop are presented, or dropped, from its event loop.
        pumpUntil([]() { return false; }, 20);
        shownAfterClear += _ui.takeShownTimes().size();
        callsAfterClear += _ui.takeCallsWhileDetached();
    }

    _ui.setDetached(false);
    _viewer->setUiContext(&_ui);
    std::vector<int> shownTimes;
    engine->renderFromCurrentFrame(false, std::vector<ViewIdx>(1, ViewIdx(0)), eRenderDirectionForward);
    const bool played = pumpUntil([this, &shownTimes]() {
        const std::vector<int> more = _ui.takeShownTimes();
        shownTimes.insert(shownTimes.end(), more.begin(), more.end());

        return shownTimes.size() >= 3;
    },
                                  kWatchdogMs);
    stopPlayback(engine);
    CountingTestRegistry::setRegionOfDefinitionHook(CountingTestRegistry::RenderHook());

    EXPECT_EQ(kRounds, roundsPrepared);
    EXPECT_EQ(roundsLeftToTheClear, roundsEndedByTheClear) << "the clear alone did not end the playback";
    EXPECT_EQ(0u, shownAfterClear);
    EXPECT_EQ(0, callsAfterClear) << "the viewer called into its widget once its context was cleared";
    EXPECT_TRUE(played) << "the viewer displayed " << shownTimes.size() << " image(s) once its context was back";
}

namespace {

// A scheduler that a stop meets just as its thread takes a task: the thread is held before it looks for the task
// until the stopper is about to drop the queued tasks, and the stopper then waits for the task to be taken before
// it drops them, while the thread waits for the drop before it runs the task. The task notes how it saw the stop.
class StopWindowScheduler
    : public GenericSchedulerThread {
public:
    enum StopEnum {
        eStopAbort,
        eStopQuit
    };

    explicit StopWindowScheduler(StopEnum stop)
        : GenericSchedulerThread()
        , _stop(stop)
    {
        setThreadName("SchedulerAbortLatencyStopWindow");
    }

    virtual ~StopWindowScheduler()
    {
        setStopWindowHookForTesting(nullptr);
        armed().store(nullptr);
        quitThread(false);
        waitForThreadToQuit_enforce_blocking();
    }

    // The next task the thread takes is met by the stop, and runs once releaseTask() is called.
    void arm()
    {
        {
            std::lock_guard<std::mutex> l(_mutex);
            _window = eWindowArmed;
            _taskHeld = true;
        }
        armed().store(this);
        setStopWindowHookForTesting(&StopWindowScheduler::onStopWindowPoint);
    }

    void waitForThreadHeld()
    {
        std::unique_lock<std::mutex> l(_mutex);
        _cond.wait(l, [this]() { return _window == eWindowThreadHeld; });
    }

    // Stops the way the engine does: a quit, or an abort of what is running once the queue is dropped.
    void stop()
    {
        if (_stop == eStopQuit) {
            quitThread(false);
        } else {
            bool working = false;
            dropPendingTasks(&working);
            if (working) {
                abortThreadedTask(false);
            }
        }
    }

    void releaseTask()
    {
        {
            std::lock_guard<std::mutex> l(_mutex);
            _taskHeld = false;
        }
        _cond.notify_all();
    }

    // Waits for the count of tasks run to reach n, and returns how the last one saw the stop.
    void waitForTasks(int n,
                      ThreadStateEnum* state,
                      bool* aborting)
    {
        std::unique_lock<std::mutex> l(_mutex);
        _cond.wait(l, [this, n]() { return _tasksRun >= n; });
        *state = _stateSeen;
        *aborting = _abortingSeen;
    }

    int abortsRequested() const
    {
        std::lock_guard<std::mutex> l(_mutex);

        return _abortsRequested;
    }

    bool stopWindowPassed() const
    {
        std::lock_guard<std::mutex> l(_mutex);

        return _window == eWindowTasksDropped;
    }

private:
    enum WindowEnum {
        eWindowOff,
        eWindowArmed,
        eWindowThreadHeld,
        eWindowStopping,
        eWindowTaskTaken,
        eWindowTasksDropped
    };

    static std::atomic<StopWindowScheduler*>& armed()
    {
        static std::atomic<StopWindowScheduler*> scheduler(nullptr);

        return scheduler;
    }

    // Other schedulers of the binary reach the points too.
    static void onStopWindowPoint(GenericSchedulerThread* thread,
                                  StopWindowPointEnum point)
    {
        StopWindowScheduler* self = armed().load();

        if ((self != nullptr) && (thread == self)) {
            self->reachPoint(point);
        }
    }

    // Moves the window on from `from` to `to`, then waits while it stays at `to`, or until it reaches `until`.
    void advance(std::unique_lock<std::mutex>& l,
                 WindowEnum from,
                 WindowEnum to,
                 WindowEnum until)
    {
        if (_window != from) {
            return;
        }
        _window = to;
        _cond.notify_all();
        _cond.wait(l, [this, until]() { return _window == until; });
    }

    void reachPoint(StopWindowPointEnum point)
    {
        std::unique_lock<std::mutex> l(_mutex);

        switch (point) {
        case eStopWindowBeforeTakingTask:
            advance(l, eWindowArmed, eWindowThreadHeld, eWindowStopping);
            break;
        case eStopWindowBeforeDroppingTasks:
            advance(l, eWindowThreadHeld, eWindowStopping, eWindowTaskTaken);
            break;
        case eStopWindowTaskTaken:
            advance(l, eWindowStopping, eWindowTaskTaken, eWindowTasksDropped);
            break;
        case eStopWindowTasksDropped:
            if (_window == eWindowTaskTaken) {
                _window = eWindowTasksDropped;
                _cond.notify_all();
            }
            break;
        case eStopWindowBeforeReadingWork:
        case eStopWindowWorkRead:
        case eStopWindowStateDecided:
            break;
        }
    }

    virtual TaskQueueBehaviorEnum tasksQueueBehaviour() const OVERRIDE FINAL
    {
        return eTaskQueueBehaviorProcessInOrder;
    }

    virtual void onAbortRequested(bool /*keepOldestRender*/) OVERRIDE FINAL
    {
        std::lock_guard<std::mutex> l(_mutex);
        ++_abortsRequested;
    }

    virtual ThreadStateEnum threadLoopOnce(const GenericThreadStartArgsPtr& /*inArgs*/) OVERRIDE FINAL
    {
        {
            std::unique_lock<std::mutex> l(_mutex);
            _cond.wait(l, [this]() { return !_taskHeld; });
        }

        const ThreadStateEnum state = resolveState();
        const bool aborting = isBeingAborted();
        {
            std::lock_guard<std::mutex> l(_mutex);
            _stateSeen = state;
            _abortingSeen = aborting;
            ++_tasksRun;
        }
        _cond.notify_all();

        return state;
    }

    const StopEnum _stop;
    mutable std::mutex _mutex;
    std::condition_variable _cond;
    WindowEnum _window = eWindowOff;
    // The task waits until the stop has returned, so that it sees whatever the stop requested.
    bool _taskHeld = false;
    int _tasksRun = 0;
    int _abortsRequested = 0;
    ThreadStateEnum _stateSeen = eThreadStateActive;
    bool _abortingSeen = false;
};

// Runs a first task so that the thread is idle, with nothing queued, when the stop meets the second.
void
stopAsTheThreadTakesATask(StopWindowScheduler& scheduler,
                          GenericSchedulerThread::ThreadStateEnum* state,
                          bool* aborting)
{
    Watchdog watchdog("a stop met as the thread takes a task");

    ASSERT_TRUE(scheduler.startTask(std::make_shared<GenericThreadStartArgs>()));
    scheduler.waitForTasks(1, state, aborting);
    scheduler.waitUntilNotActive([]() { return false; });
    ASSERT_NE(scheduler.getThreadState(), GenericSchedulerThread::eThreadStateActive);

    scheduler.arm();
    ASSERT_TRUE(scheduler.startTask(std::make_shared<GenericThreadStartArgs>()));
    scheduler.waitForThreadHeld();
    EXPECT_NE(scheduler.getThreadState(), GenericSchedulerThread::eThreadStateActive);

    scheduler.stop();
    EXPECT_TRUE(scheduler.stopWindowPassed());
    scheduler.releaseTask();
    scheduler.waitForTasks(2, state, aborting);
}

} // namespace

TEST(SchedulerAbortLatencyStopWindow, AnAbortAsTheThreadTakesATaskAbortsIt)
{
    StopWindowScheduler scheduler(StopWindowScheduler::eStopAbort);
    GenericSchedulerThread::ThreadStateEnum state = GenericSchedulerThread::eThreadStateActive;
    bool aborting = false;

    stopAsTheThreadTakesATask(scheduler, &state, &aborting);
    EXPECT_EQ(state, GenericSchedulerThread::eThreadStateAborted);
    EXPECT_TRUE(aborting);
    EXPECT_EQ(scheduler.abortsRequested(), 1);
}

TEST(SchedulerAbortLatencyStopWindow, AQuitAsTheThreadTakesATaskAbortsIt)
{
    StopWindowScheduler scheduler(StopWindowScheduler::eStopQuit);
    GenericSchedulerThread::ThreadStateEnum state = GenericSchedulerThread::eThreadStateActive;
    bool aborting = false;

    stopAsTheThreadTakesATask(scheduler, &state, &aborting);
    EXPECT_EQ(state, GenericSchedulerThread::eThreadStateStopped);
    EXPECT_TRUE(aborting);
    EXPECT_EQ(scheduler.abortsRequested(), 1);
}

namespace {

// Meets a writer's abort with its scheduler thread taking the render: the thread is held before it looks for the task
// until the abort is about to read whether a task runs, and the abort then waits for the task to be taken before it
// reads that, while the thread waits for the read before it runs the task. The abort is then held before it acts on
// the scheduler until the render queued behind starts a frame, whose render is held until the window is disarmed: the
// abort's late work meets that render's frame in flight. Static, as the hooks may still be returning on other threads
// when a test ends.
class WriterAbortWindow {
public:
    static WriterAbortWindow& instance()
    {
        static WriterAbortWindow window;

        return window;
    }

    // The next task a writer's scheduler takes is met by the next abort of that scheduler.
    void arm()
    {
        {
            std::lock_guard<std::mutex> l(_mutex);
            _window = eWindowArmed;
            _target = nullptr;
        }
        GenericSchedulerThread::setStopWindowHookForTesting(&WriterAbortWindow::onStopWindowPoint);
    }

    // Lets a thread still held go on, whether or not the abort came through the window.
    void disarm()
    {
        GenericSchedulerThread::setStopWindowHookForTesting(nullptr);
        {
            std::lock_guard<std::mutex> l(_mutex);
            _window = eWindowReleased;
        }
        _cond.notify_all();
    }

    void waitForThreadHeld()
    {
        std::unique_lock<std::mutex> l(_mutex);
        _cond.wait(l, [this]() { return _window == eWindowThreadHeld; });
    }

    bool windowPassed() const
    {
        std::lock_guard<std::mutex> l(_mutex);

        return _window == eWindowNextRenderStarted;
    }

    // From the render of the slow effect, which only the render queued behind the aborted one reaches in the window.
    void holdNextRender()
    {
        std::unique_lock<std::mutex> l(_mutex);
        if (_window == eWindowWorkRead) {
            _window = eWindowNextRenderStarted;
            _cond.notify_all();
        }
        if (_window == eWindowNextRenderStarted) {
            _cond.wait(l, [this]() { return _window == eWindowReleased; });
        }
    }

private:
    enum WindowEnum {
        eWindowOff,
        eWindowArmed,
        eWindowThreadHeld,
        eWindowAborting,
        eWindowTaskTaken,
        eWindowWorkRead,
        eWindowNextRenderStarted,
        eWindowReleased
    };

    WriterAbortWindow() = default;

    static void onStopWindowPoint(GenericSchedulerThread* thread,
                                  GenericSchedulerThread::StopWindowPointEnum point)
    {
        instance().reachPoint(thread, point);
    }

    void moveOn(std::unique_lock<std::mutex>& l,
                WindowEnum to,
                WindowEnum until)
    {
        _window = to;
        _cond.notify_all();
        _cond.wait(l, [this, until]() { return (_window == until) || (_window == eWindowReleased); });
    }

    void reachPoint(GenericSchedulerThread* thread,
                    GenericSchedulerThread::StopWindowPointEnum point)
    {
        std::unique_lock<std::mutex> l(_mutex);

        switch (point) {
        case GenericSchedulerThread::eStopWindowBeforeTakingTask:
            // Other schedulers of the binary reach the points too; only a writer's has a DefaultScheduler.
            if ((_window == eWindowArmed) && dynamic_cast<DefaultScheduler*>(thread)) {
                _target = thread;
                moveOn(l, eWindowThreadHeld, eWindowAborting);
            }
            break;
        case GenericSchedulerThread::eStopWindowBeforeReadingWork:
            if ((_window == eWindowThreadHeld) && (thread == _target)) {
                moveOn(l, eWindowAborting, eWindowTaskTaken);
            }
            break;
        case GenericSchedulerThread::eStopWindowTaskTaken:
            if ((_window == eWindowAborting) && (thread == _target)) {
                moveOn(l, eWindowTaskTaken, eWindowWorkRead);
            }
            break;
        case GenericSchedulerThread::eStopWindowWorkRead:
            if ((_window == eWindowTaskTaken) && (thread == _target)) {
                moveOn(l, eWindowWorkRead, eWindowNextRenderStarted);
            }
            break;
        case GenericSchedulerThread::eStopWindowBeforeDroppingTasks:
        case GenericSchedulerThread::eStopWindowTasksDropped:
        case GenericSchedulerThread::eStopWindowStateDecided:
            break;
        }
    }

    mutable std::mutex _mutex;
    std::condition_variable _cond;
    WindowEnum _window = eWindowOff;
    GenericSchedulerThread* _target = nullptr;
};

// Shared with the connection, which a test that fails early leaves behind on the engine.
struct FinishedRenders {
    std::mutex mutex;
    std::vector<int> retCodes;

    std::size_t count()
    {
        std::lock_guard<std::mutex> l(mutex);

        return retCodes.size();
    }
};

} // namespace

// An abort of a writer as its scheduler thread takes the render aborts that render, and the render queued on the
// writer behind it still runs in full once it has stopped, even with the abort's work on the scheduler still to come
// while that render has a frame in flight.
TEST_F(SchedulerAbortLatency, AWriterAbortAsTheThreadTakesTheRenderAbortsItAndKeepsTheNextRender)
{
    // The render queued behind must render the slow effect itself, not reuse the first render's image.
    setSlowKnobs(0);
    NodePtr writer = createNativeWriter();
    ASSERT_TRUE(bool(writer));
    connectNodes(_slow, writer, 0, true);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writer->setOutputFilesForWriter((tmp.path() + QString::fromUtf8("/window.####.exr")).toStdString());
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);
    RenderEnginePtr engine = writerEffect->getRenderEngine();
    ASSERT_TRUE(bool(engine));

    std::shared_ptr<FinishedRenders> finished = std::make_shared<FinishedRenders>();
    QMetaObject::Connection connection = QObject::connect(engine.get(), &RenderEngine::renderFinished, engine.get(), [finished](int retCode) {
        std::lock_guard<std::mutex> l(finished->mutex);
        finished->retCodes.push_back(retCode); }, Qt::DirectConnection);

    // A first render leaves the scheduler thread idle: one started for the first time counts as working before it
    // takes its task.
    writerEffect->renderFullSequence(false, false, NULL, 1, 1, 1);
    ASSERT_TRUE(pumpUntil([&]() { return (finished->count() >= 1) && !engine->isDoingSequentialRender(); }, kWatchdogMs));

    WriterAbortWindow& window = WriterAbortWindow::instance();
    CountingTestRegistry::setRenderHook([](const Node* /*node*/) { WriterAbortWindow::instance().holdNextRender(); });
    window.arm();
    writerEffect->renderFullSequence(false, false, NULL, 1, 10, 1);
    writerEffect->renderFullSequence(false, false, NULL, 11, 12, 1);
    bool abortRequested = false;
    bool windowPassed = false;
    {
        Watchdog watchdog("a writer abort met as the thread takes the render");
        window.waitForThreadHeld();
        EXPECT_FALSE(engine->isDoingSequentialRender());
        abortRequested = engine->abortRenderingNoRestart();
        windowPassed = window.windowPassed();
        window.disarm();
    }
    EXPECT_TRUE(windowPassed) << "the abort did not read whether the thread works as it took the render, or the next render started no frame before the abort acted on the scheduler";
    EXPECT_TRUE(abortRequested);

    const bool bothEnded = pumpUntil([&]() { return finished->count() >= 3; }, kWatchdogMs);
    QObject::disconnect(connection);
    ASSERT_TRUE(bothEnded) << "the aborted render or the one queued behind it never ended";
    std::vector<int> retCodes;
    {
        std::lock_guard<std::mutex> l(finished->mutex);
        retCodes = finished->retCodes;
    }
    ASSERT_EQ(3u, retCodes.size());
    EXPECT_EQ(1, retCodes[1]) << "the render taken as the abort came was not aborted";
    EXPECT_EQ(0, retCodes[2]) << "the render queued behind the aborted one did not run in full";
    EXPECT_TRUE(QFile::exists(tmp.path() + QString::fromUtf8("/window.0011.exr")));
    EXPECT_TRUE(QFile::exists(tmp.path() + QString::fromUtf8("/window.0012.exr")));

    ASSERT_TRUE(pumpUntil([&]() { return !engine->isDoingSequentialRender(); }, kWatchdogMs));
    EXPECT_FALSE(engine->abortRenderingNoRestart()) << "an abort of an idle writer with nothing queued requested one";
}

namespace {

class NumberedTask
    : public GenericThreadStartArgs {
public:
    explicit NumberedTask(int n)
        : GenericThreadStartArgs()
        , number(n)
    {
    }

    const int number;
};

// Holds its thread at one stop-window point, before it looks for a task unless told otherwise, once armed, until
// released, and holds one chosen task in its run until that is released; every task notes whether it ran aborted once it
// is let through.
class QueuedAbortScheduler
    : public GenericSchedulerThread {
public:
    struct Run {
        int number;
        ThreadStateEnum state;
        bool aborting;
    };

    explicit QueuedAbortScheduler(TaskQueueBehaviorEnum behavior = eTaskQueueBehaviorProcessInOrder)
        : GenericSchedulerThread()
        , _behavior(behavior)
    {
        setThreadName("SchedulerAbortLatencyQueuedAbort");
    }

    virtual ~QueuedAbortScheduler()
    {
        setStopWindowHookForTesting(nullptr);
        armed().store(nullptr);
        release();
        releaseHeldTask();
        quitThread(false);
        waitForThreadToQuit_enforce_blocking();
    }

    void arm(StopWindowPointEnum point = eStopWindowBeforeTakingTask)
    {
        {
            std::lock_guard<std::mutex> l(_mutex);
            _holdPoint = point;
            _holding = true;
            _held = false;
        }
        armed().store(this);
        setStopWindowHookForTesting(&QueuedAbortScheduler::onStopWindowPoint);
    }

    void waitForThreadHeld()
    {
        std::unique_lock<std::mutex> l(_mutex);
        _cond.wait(l, [this]() { return _held; });
    }

    void release()
    {
        {
            std::lock_guard<std::mutex> l(_mutex);
            _holding = false;
        }
        _cond.notify_all();
    }

    void holdTask(int number)
    {
        std::lock_guard<std::mutex> l(_mutex);
        _heldTaskNumber = number;
        _taskHeld = false;
        _taskReleased = false;
    }

    void waitForTaskHeld()
    {
        std::unique_lock<std::mutex> l(_mutex);
        _cond.wait(l, [this]() { return _taskHeld; });
    }

    void releaseHeldTask()
    {
        {
            std::lock_guard<std::mutex> l(_mutex);
            _taskReleased = true;
        }
        _cond.notify_all();
    }

    std::vector<Run> waitForRuns(std::size_t n)
    {
        std::unique_lock<std::mutex> l(_mutex);
        _cond.wait(l, [this, n]() { return _runs.size() >= n; });

        return _runs;
    }

    // Returns the runs so far once there are n of them or the time is up, so that a task that never runs fails the test
    // rather than hanging it.
    std::vector<Run> waitForRunsFor(std::size_t n,
                                    int milliseconds)
    {
        std::unique_lock<std::mutex> l(_mutex);
        _cond.wait_for(l, std::chrono::milliseconds(milliseconds), [this, n]() { return _runs.size() >= n; });

        return _runs;
    }

    int abortsRequested() const
    {
        std::lock_guard<std::mutex> l(_mutex);

        return _abortsRequested;
    }

    std::vector<int> droppedTasks() const
    {
        std::lock_guard<std::mutex> l(_mutex);

        return _dropped;
    }

private:
    static std::atomic<QueuedAbortScheduler*>& armed()
    {
        static std::atomic<QueuedAbortScheduler*> scheduler(nullptr);

        return scheduler;
    }

    static void onStopWindowPoint(GenericSchedulerThread* thread,
                                  StopWindowPointEnum point)
    {
        QueuedAbortScheduler* self = armed().load();

        if ((self != nullptr) && (thread == self)) {
            self->holdIfArmed(point);
        }
    }

    void holdIfArmed(StopWindowPointEnum point)
    {
        std::unique_lock<std::mutex> l(_mutex);
        if (!_holding || (point != _holdPoint)) {
            return;
        }
        _held = true;
        _cond.notify_all();
        _cond.wait(l, [this]() { return !_holding; });
    }

    virtual TaskQueueBehaviorEnum tasksQueueBehaviour() const OVERRIDE FINAL
    {
        return _behavior;
    }

    virtual void onAbortRequested(bool /*keepOldestRender*/) OVERRIDE FINAL
    {
        std::lock_guard<std::mutex> l(_mutex);
        ++_abortsRequested;
    }

    virtual void onQueuedTasksDropped(const std::list<GenericThreadStartArgsPtr>& tasks) OVERRIDE FINAL
    {
        std::lock_guard<std::mutex> l(_mutex);
        for (const GenericThreadStartArgsPtr& task : tasks) {
            if (const NumberedTask* numbered = dynamic_cast<const NumberedTask*>(task.get())) {
                _dropped.push_back(numbered->number);
            }
        }
    }

    virtual ThreadStateEnum threadLoopOnce(const GenericThreadStartArgsPtr& inArgs) OVERRIDE FINAL
    {
        const NumberedTask* task = dynamic_cast<const NumberedTask*>(inArgs.get());
        Run run;
        run.number = task ? task->number : -1;
        {
            std::unique_lock<std::mutex> l(_mutex);
            if (run.number == _heldTaskNumber) {
                _taskHeld = true;
                _cond.notify_all();
                _cond.wait(l, [this]() { return _taskReleased; });
            }
        }
        run.state = resolveState();
        run.aborting = isBeingAborted();
        {
            std::lock_guard<std::mutex> l(_mutex);
            _runs.push_back(run);
        }
        _cond.notify_all();

        return run.state;
    }

    mutable std::mutex _mutex;
    std::condition_variable _cond;
    StopWindowPointEnum _holdPoint = eStopWindowBeforeTakingTask;
    bool _holding = false;
    bool _held = false;
    int _heldTaskNumber = -1;
    bool _taskHeld = false;
    bool _taskReleased = true;
    std::vector<Run> _runs;
    std::vector<int> _dropped;
    int _abortsRequested = 0;
    const TaskQueueBehaviorEnum _behavior;
};

} // namespace

// An abort that finds the thread idle with a task queued and not taken runs that task as aborted, while the task queued
// behind it and a task queued later run unaborted.
TEST(SchedulerAbortLatencyStopWindow, AnAbortBeforeTheThreadTakesAQueuedTaskAbortsOnlyThatTask)
{
    QueuedAbortScheduler scheduler;
    Watchdog watchdog("an abort met before the thread takes a queued task");

    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(0)));
    scheduler.waitForRuns(1);
    scheduler.waitUntilNotActive([]() { return false; });

    scheduler.arm();
    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(1)));
    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(2)));
    scheduler.waitForThreadHeld();
    EXPECT_NE(scheduler.getThreadState(), GenericSchedulerThread::eThreadStateActive);
    EXPECT_FALSE(scheduler.abortThreadedTaskIfWorking(true, false)) << "an abort that leaves queued tasks alone reported one";
    EXPECT_TRUE(scheduler.abortThreadedTaskIfWorking(true, true));
    scheduler.release();

    std::vector<QueuedAbortScheduler::Run> runs = scheduler.waitForRuns(3);
    scheduler.waitUntilNotActive([]() { return false; });
    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(3)));
    runs = scheduler.waitForRuns(4);

    ASSERT_EQ(4u, runs.size());
    EXPECT_EQ(1, runs[1].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[1].state) << "the task queued as the abort came ran unaborted";
    EXPECT_TRUE(runs[1].aborting);
    EXPECT_EQ(2, runs[2].number) << "the task queued behind the aborted one did not run next";
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[2].state);
    EXPECT_FALSE(runs[2].aborting) << "the abort reached the task queued behind";
    EXPECT_EQ(3, runs[3].number);
    EXPECT_FALSE(runs[3].aborting) << "the abort reached a task queued after it";
    EXPECT_EQ(0, scheduler.abortsRequested());
}

namespace {

// Holds the thread once it has run its first task and decided to go idle, while it still reads active, until released.
void
holdAsTheThreadGoesIdle(QueuedAbortScheduler& scheduler)
{
    scheduler.arm(GenericSchedulerThread::eStopWindowStateDecided);
    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(0)));
    scheduler.waitForThreadHeld();
    ASSERT_EQ(1u, scheduler.waitForRuns(1).size());
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, scheduler.getThreadState());
}

// An abort that lands once the thread has decided to go idle, and before it reads idle, still counts: a task queued in
// that window waits for the abort to be through and must then run, unaborted, with no later abort to hand it on.
void
expectTheTaskQueuedAfterAnAbortAsTheThreadGoesIdleToRun(GenericSchedulerThread::TaskQueueBehaviorEnum behavior)
{
    QueuedAbortScheduler scheduler(behavior);
    Watchdog watchdog("an abort met as the thread goes idle");

    holdAsTheThreadGoesIdle(scheduler);
    EXPECT_TRUE(scheduler.abortThreadedTaskIfWorking(true, true));
    EXPECT_TRUE(scheduler.isBeingAborted());
    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(1)));
    scheduler.release();

    const std::vector<QueuedAbortScheduler::Run> runs = scheduler.waitForRunsFor(2, 10000);

    ASSERT_EQ(2u, runs.size()) << "the task queued as the thread went idle never ran";
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[0].state);
    EXPECT_EQ(1, runs[1].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[1].state) << "the abort reached a task queued after it";
    EXPECT_FALSE(runs[1].aborting);
    EXPECT_EQ(1, scheduler.abortsRequested());
}

// A quit that lands in that window drops and reports the task queued after the abort, which neither runs before the
// thread stops nor once it restarts.
void
expectAQuitAsTheThreadGoesIdleToDropTheTaskQueuedAfterAnAbort(GenericSchedulerThread::TaskQueueBehaviorEnum behavior)
{
    QueuedAbortScheduler scheduler(behavior);
    Watchdog watchdog("a quit met as the thread goes idle");

    holdAsTheThreadGoesIdle(scheduler);
    EXPECT_TRUE(scheduler.abortThreadedTaskIfWorking(true, true));
    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(1)));
    EXPECT_TRUE(scheduler.quitThread(true));
    EXPECT_EQ(std::vector<int>(1, 1), scheduler.droppedTasks()) << "the quit did not report the task queued after the abort";
    scheduler.release();
    scheduler.waitForThreadToQuit_enforce_blocking();

    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(2)));
    const std::vector<QueuedAbortScheduler::Run> runs = scheduler.waitForRuns(2);

    ASSERT_EQ(2u, runs.size());
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(2, runs[1].number) << "the task dropped by the quit ran";
    EXPECT_FALSE(runs[1].aborting);
    EXPECT_EQ(std::vector<int>(1, 1), scheduler.droppedTasks());
}

// An abort of everything that lands in that window runs the task queued before it aborted, and one queued after it
// unaborted. A thread that skips to the most recent task takes only the later one when there is one.
void
expectAnAbortOfEverythingAsTheThreadGoesIdleToAbortTheTaskQueuedBefore(GenericSchedulerThread::TaskQueueBehaviorEnum behavior,
                                                                       bool queueTaskAfterTheAbort)
{
    QueuedAbortScheduler scheduler(behavior);
    Watchdog watchdog("an abort of everything met as the thread goes idle");

    holdAsTheThreadGoesIdle(scheduler);
    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(1)));
    EXPECT_TRUE(scheduler.abortThreadedTaskIfWorking(false, true));
    EXPECT_TRUE(scheduler.isBeingAborted());
    if (queueTaskAfterTheAbort) {
        ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(2)));
    }
    scheduler.release();

    const bool inOrder = behavior == GenericSchedulerThread::eTaskQueueBehaviorProcessInOrder;
    std::vector<int> expected;
    expected.push_back(0);
    if (inOrder) {
        expected.push_back(1);
        if (queueTaskAfterTheAbort) {
            expected.push_back(2);
        }
    } else {
        expected.push_back(queueTaskAfterTheAbort ? 2 : 1);
    }
    scheduler.waitForRuns(expected.size());
    scheduler.waitUntilNotActive([]() { return false; });
    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(3)));
    expected.push_back(3);
    const std::vector<QueuedAbortScheduler::Run> runs = scheduler.waitForRuns(expected.size());

    std::vector<int> numbers;
    for (const QueuedAbortScheduler::Run& run : runs) {
        numbers.push_back(run.number);
        if (run.number == 1) {
            EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, run.state) << "the task queued before the abort ran unaborted";
            EXPECT_TRUE(run.aborting);
        } else if (run.number != 0) {
            EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, run.state) << "the abort reached task " << run.number;
            EXPECT_FALSE(run.aborting);
        }
    }
    EXPECT_EQ(expected, numbers);
    EXPECT_EQ(1, scheduler.abortsRequested());
}

// A cancel that keeps the oldest render, landing in that window, leaves the task queued before it to run unaborted.
void
expectACancelAsTheThreadGoesIdleToLeaveTheTaskQueuedBefore(GenericSchedulerThread::TaskQueueBehaviorEnum behavior)
{
    QueuedAbortScheduler scheduler(behavior);
    Watchdog watchdog("a cancel met as the thread goes idle");

    holdAsTheThreadGoesIdle(scheduler);
    ASSERT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(1)));
    EXPECT_TRUE(scheduler.abortThreadedTaskIfWorking(true, true));
    scheduler.release();

    const std::vector<QueuedAbortScheduler::Run> runs = scheduler.waitForRuns(2);

    ASSERT_EQ(2u, runs.size());
    EXPECT_EQ(1, runs[1].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[1].state) << "a cancel reached the render queued after the cancelled one";
    EXPECT_FALSE(runs[1].aborting);
    EXPECT_EQ(1, scheduler.abortsRequested());
}

} // namespace

TEST(SchedulerAbortLatencyStopWindow, ACancelAsTheThreadGoesIdleLeavesTheTaskQueuedBeforeItToRun)
{
    expectACancelAsTheThreadGoesIdleToLeaveTheTaskQueuedBefore(GenericSchedulerThread::eTaskQueueBehaviorProcessInOrder);
}

TEST(SchedulerAbortLatencyStopWindow, ACancelAsASkippingThreadGoesIdleLeavesTheTaskQueuedBeforeItToRun)
{
    expectACancelAsTheThreadGoesIdleToLeaveTheTaskQueuedBefore(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent);
}

TEST(SchedulerAbortLatencyStopWindow, AnAbortAsTheThreadGoesIdleLeavesTheTaskQueuedMeanwhileToRun)
{
    expectTheTaskQueuedAfterAnAbortAsTheThreadGoesIdleToRun(GenericSchedulerThread::eTaskQueueBehaviorProcessInOrder);
}

TEST(SchedulerAbortLatencyStopWindow, AnAbortAsASkippingThreadGoesIdleLeavesTheTaskQueuedMeanwhileToRun)
{
    expectTheTaskQueuedAfterAnAbortAsTheThreadGoesIdleToRun(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent);
}

TEST(SchedulerAbortLatencyStopWindow, AQuitAsTheThreadGoesIdleDropsTheTaskQueuedAfterAnAbort)
{
    expectAQuitAsTheThreadGoesIdleToDropTheTaskQueuedAfterAnAbort(GenericSchedulerThread::eTaskQueueBehaviorProcessInOrder);
}

TEST(SchedulerAbortLatencyStopWindow, AQuitAsASkippingThreadGoesIdleDropsTheTaskQueuedAfterAnAbort)
{
    expectAQuitAsTheThreadGoesIdleToDropTheTaskQueuedAfterAnAbort(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent);
}

TEST(SchedulerAbortLatencyStopWindow, AnAbortOfEverythingAsTheThreadGoesIdleAbortsTheTaskQueuedBeforeIt)
{
    expectAnAbortOfEverythingAsTheThreadGoesIdleToAbortTheTaskQueuedBefore(GenericSchedulerThread::eTaskQueueBehaviorProcessInOrder, true);
}

TEST(SchedulerAbortLatencyStopWindow, AnAbortOfEverythingAsASkippingThreadGoesIdleAbortsTheTaskQueuedBeforeIt)
{
    expectAnAbortOfEverythingAsTheThreadGoesIdleToAbortTheTaskQueuedBefore(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent, false);
}

TEST(SchedulerAbortLatencyStopWindow, AnAbortOfEverythingAsASkippingThreadGoesIdleRunsOnlyTheTaskQueuedAfterIt)
{
    expectAnAbortOfEverythingAsTheThreadGoesIdleToAbortTheTaskQueuedBefore(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent, true);
}

namespace {

// The first numbered task runs held while a second is queued behind it, then a cancel is sent, optionally followed by
// a third, and the held one is let go. Returns the runs once the thread is idle and a later task has run.
std::vector<QueuedAbortScheduler::Run>
runsAfterACancelOfTheRunningTaskWithOneQueued(QueuedAbortScheduler& scheduler,
                                              bool keepOldestRender,
                                              bool abortQueuedTask,
                                              bool queueTaskAfterTheCancel,
                                              std::size_t runsBeforeTheLastTask,
                                              bool queueTaskBeforeTheCancel = true,
                                              bool cancelTwice = false)
{
    scheduler.holdTask(0);
    EXPECT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(0)));
    scheduler.waitForTaskHeld();
    if (queueTaskBeforeTheCancel) {
        EXPECT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(1)));
    }
    scheduler.abortThreadedTaskIfWorking(keepOldestRender, abortQueuedTask);
    if (cancelTwice) {
        scheduler.abortThreadedTaskIfWorking(keepOldestRender, abortQueuedTask);
    }
    if (queueTaskAfterTheCancel) {
        EXPECT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(2)));
    }
    scheduler.releaseHeldTask();

    EXPECT_EQ(runsBeforeTheLastTask, scheduler.waitForRunsFor(runsBeforeTheLastTask, 10000).size());
    scheduler.waitUntilNotActive([]() { return false; });
    EXPECT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(3)));

    return scheduler.waitForRunsFor(runsBeforeTheLastTask + 1, 10000);
}

} // namespace

// An abort of everything while a task runs reaches the task queued before it on a skipping thread, which has nothing
// newer to run, so that the work the caller cancelled does not run whole.
TEST(SchedulerAbortLatencyStopWindow, AnAbortOfEverythingAsASkippingThreadRunsAbortsTheTaskQueuedBeforeIt)
{
    QueuedAbortScheduler scheduler(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent);
    Watchdog watchdog("an abort of everything while a skipping thread runs");

    const std::vector<QueuedAbortScheduler::Run> runs = runsAfterACancelOfTheRunningTaskWithOneQueued(scheduler, false, true, false, 2);

    ASSERT_EQ(3u, runs.size());
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[0].state);
    EXPECT_EQ(1, runs[1].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[1].state) << "the task queued before the abort ran unaborted";
    EXPECT_TRUE(runs[1].aborting);
    EXPECT_EQ(3, runs[2].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[2].state) << "the abort reached a task queued after it";
    EXPECT_FALSE(runs[2].aborting);
}

TEST(SchedulerAbortLatencyStopWindow, AnAbortOfEverythingAsASkippingThreadRunsLeavesTheTaskQueuedAfterItToRun)
{
    QueuedAbortScheduler scheduler(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent);
    Watchdog watchdog("an abort of everything with a task queued after it");

    const std::vector<QueuedAbortScheduler::Run> runs = runsAfterACancelOfTheRunningTaskWithOneQueued(scheduler, false, true, true, 2);

    ASSERT_EQ(3u, runs.size());
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[0].state);
    EXPECT_EQ(2, runs[1].number) << "the task queued before the abort ran, or the later one did not";
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[1].state) << "the abort reached the task queued after it";
    EXPECT_FALSE(runs[1].aborting);
    EXPECT_EQ(3, runs[2].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[2].state);
    EXPECT_FALSE(runs[2].aborting);
}

TEST(SchedulerAbortLatencyStopWindow, AnAbortOfEverythingTwiceAsASkippingThreadRunsAbortsTheTaskQueuedBeforeItOnce)
{
    QueuedAbortScheduler scheduler(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent);
    Watchdog watchdog("two aborts of everything while a skipping thread runs");

    const std::vector<QueuedAbortScheduler::Run> runs = runsAfterACancelOfTheRunningTaskWithOneQueued(scheduler, false, true, false, 2, true, true);

    ASSERT_EQ(3u, runs.size());
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[0].state);
    EXPECT_EQ(1, runs[1].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[1].state) << "the task queued before the aborts ran unaborted";
    EXPECT_TRUE(runs[1].aborting);
    EXPECT_EQ(3, runs[2].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[2].state) << "the mark carried to the next task";
    EXPECT_FALSE(runs[2].aborting);
}

TEST(SchedulerAbortLatencyStopWindow, AnAbortOfEverythingAsASkippingThreadRunsWithNothingQueuedLeavesTheNextTaskToRun)
{
    QueuedAbortScheduler scheduler(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent);
    Watchdog watchdog("an abort of everything with nothing queued");

    const std::vector<QueuedAbortScheduler::Run> runs = runsAfterACancelOfTheRunningTaskWithOneQueued(scheduler, false, true, false, 1, false);

    ASSERT_EQ(2u, runs.size());
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[0].state);
    EXPECT_EQ(3, runs[1].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[1].state) << "the abort reached a task queued after it";
    EXPECT_FALSE(runs[1].aborting);
}

TEST(SchedulerAbortLatencyStopWindow, ACancelAsASkippingThreadRunsLeavesTheTaskQueuedBeforeItToRun)
{
    QueuedAbortScheduler scheduler(GenericSchedulerThread::eTaskQueueBehaviorSkipToMostRecent);
    Watchdog watchdog("a cancel while a skipping thread runs");

    const std::vector<QueuedAbortScheduler::Run> runs = runsAfterACancelOfTheRunningTaskWithOneQueued(scheduler, true, false, false, 2);

    ASSERT_EQ(3u, runs.size());
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(1, runs[1].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[1].state) << "a cancel that leaves queued tasks alone aborted one";
    EXPECT_FALSE(runs[1].aborting);
    EXPECT_EQ(3, runs[2].number);
    EXPECT_FALSE(runs[2].aborting);
}

TEST(SchedulerAbortLatencyStopWindow, AnAbortOfEverythingAsAnInOrderThreadRunsDropsTheTaskQueuedBeforeIt)
{
    QueuedAbortScheduler scheduler(GenericSchedulerThread::eTaskQueueBehaviorProcessInOrder);
    Watchdog watchdog("an abort of everything while an in-order thread runs");

    const std::vector<QueuedAbortScheduler::Run> runs = runsAfterACancelOfTheRunningTaskWithOneQueued(scheduler, false, true, false, 1);

    ASSERT_EQ(2u, runs.size());
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[0].state);
    EXPECT_EQ(3, runs[1].number) << "the task queued before the abort ran";
    EXPECT_FALSE(runs[1].aborting);
}

namespace {

// A task queued while the abort of the running task is being processed goes to the thread once that abort is through.
// A second abort of everything in that window runs it aborted; a second abort that keeps the oldest render leaves it to
// run, as a repeated cancel must not reach the render queued after the cancelled one.
std::vector<QueuedAbortScheduler::Run>
runsAfterASecondAbortWhileTheFirstIsProcessed(QueuedAbortScheduler& scheduler,
                                              bool keepOldestRender,
                                              bool* secondAbortReported)
{
    scheduler.holdTask(0);
    EXPECT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(0)));
    scheduler.waitForTaskHeld();
    EXPECT_TRUE(scheduler.abortThreadedTaskIfWorking(true, true));
    EXPECT_TRUE(scheduler.isBeingAborted());
    EXPECT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(1)));
    *secondAbortReported = scheduler.abortThreadedTaskIfWorking(keepOldestRender, true);
    scheduler.releaseHeldTask();

    scheduler.waitForRuns(2);
    scheduler.waitUntilNotActive([]() { return false; });
    EXPECT_TRUE(scheduler.startTask(std::make_shared<NumberedTask>(2)));

    return scheduler.waitForRuns(3);
}

} // namespace

TEST(SchedulerAbortLatencyStopWindow, AnAbortOfEverythingDuringAnAbortRunsTheTaskQueuedMeanwhileAborted)
{
    QueuedAbortScheduler scheduler;
    Watchdog watchdog("an abort of everything while an abort is processed");

    bool secondAbortReported = false;
    const std::vector<QueuedAbortScheduler::Run> runs = runsAfterASecondAbortWhileTheFirstIsProcessed(scheduler, false, &secondAbortReported);

    EXPECT_TRUE(secondAbortReported);
    ASSERT_EQ(3u, runs.size());
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[0].state);
    EXPECT_EQ(1, runs[1].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[1].state) << "the task queued during the abort ran unaborted";
    EXPECT_TRUE(runs[1].aborting);
    EXPECT_EQ(2, runs[2].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[2].state) << "the abort reached a task queued after it";
    EXPECT_FALSE(runs[2].aborting);
    EXPECT_EQ(2, scheduler.abortsRequested());
}

TEST(SchedulerAbortLatencyStopWindow, ARepeatedAbortKeepingTheOldestRenderDuringAnAbortLeavesTheTaskQueuedMeanwhile)
{
    QueuedAbortScheduler scheduler;
    Watchdog watchdog("a repeated abort while an abort is processed");

    bool secondAbortReported = true;
    const std::vector<QueuedAbortScheduler::Run> runs = runsAfterASecondAbortWhileTheFirstIsProcessed(scheduler, true, &secondAbortReported);

    EXPECT_FALSE(secondAbortReported);
    ASSERT_EQ(3u, runs.size());
    EXPECT_EQ(0, runs[0].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateAborted, runs[0].state);
    EXPECT_EQ(1, runs[1].number);
    EXPECT_EQ(GenericSchedulerThread::eThreadStateActive, runs[1].state) << "a repeated cancel aborted the task queued after the cancelled one";
    EXPECT_FALSE(runs[1].aborting);
    EXPECT_EQ(2, runs[2].number);
    EXPECT_FALSE(runs[2].aborting);
    EXPECT_EQ(1, scheduler.abortsRequested());
}

namespace {

// Holds a writer's scheduler thread before it takes its next task, until released.
class WriterCancelBeforeStartWindow {
public:
    static WriterCancelBeforeStartWindow& instance()
    {
        static WriterCancelBeforeStartWindow window;

        return window;
    }

    void arm()
    {
        {
            std::lock_guard<std::mutex> l(_mutex);
            _window = eWindowArmed;
        }
        GenericSchedulerThread::setStopWindowHookForTesting(&WriterCancelBeforeStartWindow::onStopWindowPoint);
    }

    void disarm()
    {
        GenericSchedulerThread::setStopWindowHookForTesting(nullptr);
        {
            std::lock_guard<std::mutex> l(_mutex);
            _window = eWindowReleased;
        }
        _cond.notify_all();
    }

    void waitForThreadHeld()
    {
        std::unique_lock<std::mutex> l(_mutex);
        _cond.wait(l, [this]() { return _window == eWindowThreadHeld; });
    }

private:
    enum WindowEnum {
        eWindowOff,
        eWindowArmed,
        eWindowThreadHeld,
        eWindowReleased
    };

    WriterCancelBeforeStartWindow() = default;

    static void onStopWindowPoint(GenericSchedulerThread* thread,
                                  GenericSchedulerThread::StopWindowPointEnum point)
    {
        if ((point == GenericSchedulerThread::eStopWindowBeforeTakingTask) && dynamic_cast<DefaultScheduler*>(thread)) {
            instance().hold();
        }
    }

    void hold()
    {
        std::unique_lock<std::mutex> l(_mutex);
        if (_window != eWindowArmed) {
            return;
        }
        _window = eWindowThreadHeld;
        _cond.notify_all();
        _cond.wait(l, [this]() { return _window == eWindowReleased; });
    }

    mutable std::mutex _mutex;
    std::condition_variable _cond;
    WindowEnum _window = eWindowOff;
};

} // namespace

// A writer cancel that lands once its render is queued on the scheduler but before the scheduler thread takes it: the
// render renders no frame and still stops, aborted, which starts the render queued on the writer behind it in full.
TEST_F(SchedulerAbortLatency, AWriterAbortBeforeTheThreadTakesTheRenderStopsItAndKeepsTheNextRender)
{
    setSlowKnobs(0);
    NodePtr writer = createNativeWriter();
    ASSERT_TRUE(bool(writer));
    connectNodes(_slow, writer, 0, true);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    writer->setOutputFilesForWriter((tmp.path() + QString::fromUtf8("/queued.####.exr")).toStdString());
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);
    RenderEnginePtr engine = writerEffect->getRenderEngine();
    ASSERT_TRUE(bool(engine));

    std::shared_ptr<FinishedRenders> finished = std::make_shared<FinishedRenders>();
    QMetaObject::Connection connection = QObject::connect(engine.get(), &RenderEngine::renderFinished, engine.get(), [finished](int retCode) {
        std::lock_guard<std::mutex> l(finished->mutex);
        finished->retCodes.push_back(retCode); }, Qt::DirectConnection);

    // A first render leaves the scheduler thread idle: one started for the first time counts as working before it
    // takes its task.
    writerEffect->renderFullSequence(false, false, NULL, 1, 1, 1);
    ASSERT_TRUE(pumpUntil([&]() { return (finished->count() >= 1) && !engine->isDoingSequentialRender(); }, kWatchdogMs));
    const std::size_t rendersBefore = CountingTestRegistry::renderTimes(_slow).size();

    WriterCancelBeforeStartWindow& window = WriterCancelBeforeStartWindow::instance();
    window.arm();
    writerEffect->renderFullSequence(false, false, NULL, 2, 10, 1);
    writerEffect->renderFullSequence(false, false, NULL, 11, 12, 1);
    bool abortRequested = false;
    {
        Watchdog watchdog("a writer abort met before the thread takes the render");
        window.waitForThreadHeld();
        EXPECT_FALSE(engine->isDoingSequentialRender());
        abortRequested = engine->abortRenderingNoRestart();
        window.disarm();
    }
    EXPECT_TRUE(abortRequested) << "the abort did not act on the render queued on the idle scheduler";

    const bool bothEnded = pumpUntil([&]() { return finished->count() >= 3; }, kWatchdogMs);
    QObject::disconnect(connection);
    ASSERT_TRUE(bothEnded) << "the aborted render or the one queued behind it never ended";
    std::vector<int> retCodes;
    {
        std::lock_guard<std::mutex> l(finished->mutex);
        retCodes = finished->retCodes;
    }
    ASSERT_EQ(3u, retCodes.size());
    EXPECT_EQ(1, retCodes[1]) << "the render queued as the abort came did not stop aborted";
    EXPECT_EQ(0, retCodes[2]) << "the render queued behind the aborted one did not run in full";

    const std::vector<double> renderTimes = CountingTestRegistry::renderTimes(_slow);
    for (std::size_t i = rendersBefore; i < renderTimes.size(); ++i) {
        EXPECT_GE(renderTimes[i], 11.) << "the aborted render rendered frame " << renderTimes[i];
    }
    for (int frame = 2; frame <= 10; ++frame) {
        EXPECT_FALSE(QFile::exists(tmp.path() + QString::fromUtf8("/queued.%1.exr").arg(frame, 4, 10, QLatin1Char('0'))));
    }
    EXPECT_TRUE(QFile::exists(tmp.path() + QString::fromUtf8("/queued.0011.exr")));
    EXPECT_TRUE(QFile::exists(tmp.path() + QString::fromUtf8("/queued.0012.exr")));

    ASSERT_TRUE(pumpUntil([&]() { return !engine->isDoingSequentialRender(); }, kWatchdogMs));
    EXPECT_FALSE(engine->abortRenderingNoRestart()) << "an abort of an idle writer with nothing queued requested one";
}
