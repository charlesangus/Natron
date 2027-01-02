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
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QThreadPool>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/Image.h"
#include "Engine/ImageKey.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#define kTestPluginIDConcurrentPlanes "test.natron.built-in.ConcurrentPlanes"
#define kTestPluginIDLatchedRgba "test.natron.built-in.LatchedRgbaSource"

NATRON_NAMESPACE_USING

namespace {

const int kSize = 256;

// Every value the effect writes is >= 0, so this marks a pixel a render left before writing it.
const float kUnwritten = -1.f;

// How long a latch or hold waits before giving up, and so how long a test waits for one: far beyond any render here,
// so it only ends a test that would otherwise hang.
const qint64 kLatchTimeoutMs = 60000;

const int kPoolSize = 4;

ImageLayerDesc
makeUVLayer(const std::string& layerID)
{
    std::vector<std::string> channels;
    channels.push_back("U");
    channels.push_back("V");

    return ImageLayerDesc(layerID, channels);
}

const ImageLayerDesc&
firstPlane()
{
    static const ImageLayerDesc layer = makeUVLayer("zConcurrentFirst");

    return layer;
}

const ImageLayerDesc&
secondPlane()
{
    static const ImageLayerDesc layer = makeUVLayer("aConcurrentSecond");

    return layer;
}

int
planeIndex(const ImageLayerDesc& layer)
{
    if (layer.getLayerID() == firstPlane().getLayerID()) {
        return 0;
    }
    if (layer.getLayerID() == secondPlane().getLayerID()) {
        return 1;
    }

    return -1;
}

// Distinct per pixel, plane and channel, and exact in float over the whole image, so a pixel copied from the wrong
// place, plane or render shows up as a mismatch.
float
expectedValue(int x,
              int y,
              int plane,
              int channel)
{
    return (float)(x + kSize * y) + 0.25f * (float)plane + 0.5f * (float)channel;
}

constexpr double kNoWatchTime = -1e300;

struct RenderControl {
    // Render calls wait in render() until this many are in it at once; 0 lets them run straight away.
    std::atomic<int> latchTarget { 0 };
    std::atomic<int> inFlight { 0 };
    std::atomic<int> maxInFlight { 0 };
    // Frame times to watch; render() calls at them are counted in inFlightAt, and bothTimesInFlight is set once a call at each is in render() together.
    std::atomic<double> watchTime[2] { { kNoWatchTime }, { kNoWatchTime } };
    std::atomic<int> inFlightAt[2] { { 0 }, { 0 } };
    std::atomic<bool> bothTimesInFlight { false };
    std::atomic<int> entered { 0 };
    std::atomic<bool> released { false };
    std::atomic<bool> latchTimedOut { false };
    std::atomic<int> rowDelayUs { 0 };
    std::atomic<int> rowsWritten { 0 };
    // The first render call to start after holdFirst is set waits in render() until holdReleased, and sets held.
    std::atomic<bool> holdFirst { false };
    std::atomic<bool> held { false };
    std::atomic<bool> holdReleased { false };
    std::atomic<bool> holdTimedOut { false };

    void reset()
    {
        latchTarget = 0;
        maxInFlight = 0;
        watchTime[0] = kNoWatchTime;
        watchTime[1] = kNoWatchTime;
        bothTimesInFlight = false;
        entered = 0;
        released = false;
        latchTimedOut = false;
        rowDelayUs = 0;
        rowsWritten = 0;
        holdFirst = false;
        held = false;
        holdReleased = false;
        holdTimedOut = false;
    }
};

RenderControl&
control()
{
    static RenderControl c;

    return c;
}

bool
waitUntil(const std::function<bool()>& condition,
          qint64 timeoutMs)
{
    QElapsedTimer timer;

    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QThread::usleep(200);
    }

    return true;
}

// Returns once latchTarget renders are in render() at once, or after kLatchTimeoutMs.
void
waitAtLatch(const std::function<bool()>& isAborted)
{
    RenderControl& ctl = control();
    const int target = ctl.latchTarget.load();

    if ((target <= 0) || ctl.released.load()) {
        return;
    }
    QElapsedTimer timer;
    timer.start();
    while (!ctl.released.load() && !isAborted()) {
        if (ctl.inFlight.load() >= target) {
            ctl.released = true;
            break;
        }
        if (timer.elapsed() > kLatchTimeoutMs) {
            ctl.latchTimedOut = true;
            ctl.released = true;
            break;
        }
        QThread::usleep(100);
    }
}

/**
 * @brief A tiled two-plane source. Each render call first fills its tile with kUnwritten, then writes it row by row,
 * stopping as soon as its render is aborted, so an aborted render leaves a tile only partly written.
 **/
class ConcurrentPlanesTestEffect
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new ConcurrentPlanesTestEffect(n);
    }

    explicit ConcurrentPlanesTestEffect(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool isMultiPlanar() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool producesMetadataLayerImplicitly() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool supportsTiles() const OVERRIDE FINAL
    {
        return true;
    }

    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        // Not eRenderSafetyFullySafeFrame: host frame threading would run one request's rectangles at once, and the
        // latch would count them as two requests.
        return eRenderSafetyFullySafe;
    }

    virtual bool shouldCacheOutput(bool /*isFrameVaryingOrAnimated*/,
                                   double /*time*/,
                                   ViewIdx /*view*/,
                                   int /*visitsCount*/) const OVERRIDE FINAL
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 /*hash*/,
                                             double /*time*/,
                                             const RenderScale& /*scale*/,
                                             ViewIdx /*view*/,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        rod->x1 = 0.;
        rod->y1 = 0.;
        rod->x2 = kSize;
        rod->y2 = kSize;

        return eStatusOK;
    }

    virtual void addAcceptedComponents(int /*inputNb*/,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL
    {
        comps->push_back(ImageLayerDesc::getRGBAComponents());
        // A two-channel plane maps to the closest accepted layout; without this one it becomes a four-channel image.
        comps->push_back(ImageLayerDesc::getXYComponents());
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL
    {
        depths->push_back(eImageBitDepthFloat);
    }

private:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindImage, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDConcurrentPlanes,
        .label = "Test Concurrent Planes",
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL
    {
        std::list<ImageLayerDesc>& produced = (*comps)[-1];
        produced.push_back(firstPlane());
        produced.push_back(secondPlane());
        (*comps)[0];

        *passThroughTime = time;
        *passThroughView = view;
        *passThroughInputNb = -1;
    }

    void waitForLatch()
    {
        waitAtLatch([this]() { return aborted(); });
    }

    void waitIfHeld()
    {
        RenderControl& ctl = control();
        bool first = true;

        if (!ctl.holdFirst.compare_exchange_strong(first, false)) {
            return;
        }
        ctl.held = true;
        QElapsedTimer timer;
        timer.start();
        while (!ctl.holdReleased.load() && !aborted()) {
            if (timer.elapsed() > kLatchTimeoutMs) {
                ctl.holdTimedOut = true;
                break;
            }
            QThread::usleep(100);
        }
    }

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        struct InFlight {
            InFlight()
            {
                ++control().inFlight;
                ++control().entered;
            }

            ~InFlight() { --control().inFlight; }
        } inFlight;

        waitIfHeld();
        waitForLatch();

        std::vector<std::pair<int, ImagePtr>> planes;
        for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
            const int plane = planeIndex(it->first);
            if ((plane < 0) || !it->second || (it->second->getBitDepth() != eImageBitDepthFloat) || (it->second->getComponentsCount() != 2)) {
                return eStatusFailed;
            }
            planes.push_back(std::make_pair(plane, it->second));
        }

        for (std::size_t i = 0; i < planes.size(); ++i) {
            Image::WriteAccess access(planes[i].second.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float* pixel = (float*)access.pixelAt(x, y);
                    if (!pixel) {
                        return eStatusFailed;
                    }
                    pixel[0] = kUnwritten;
                    pixel[1] = kUnwritten;
                }
            }
        }

        for (int y = args.roi.y1; y < args.roi.y2; ++y) {
            if (aborted()) {
                return eStatusOK;
            }
            for (std::size_t i = 0; i < planes.size(); ++i) {
                Image::WriteAccess access(planes[i].second.get());
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float* pixel = (float*)access.pixelAt(x, y);
                    pixel[0] = expectedValue(x, y, planes[i].first, 0);
                    pixel[1] = expectedValue(x, y, planes[i].first, 1);
                }
            }
            ++control().rowsWritten;
            const int delayUs = control().rowDelayUs.load();
            if (delayUs > 0) {
                QThread::usleep(delayUs);
            }
        }

        return eStatusOK;
    }
};

const int kLatchedWidth = 1024;
const int kLatchedHeight = 512;
const float kLatchedColor[4] = { 0.25f, 0.5f, 0.75f, 1.f };

/**
 * @brief A tiled RGBA source that holds each render call at the latch before it writes, and records the most render
 * calls it had in flight at once.
 **/
class LatchedRgbaTestEffect
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new LatchedRgbaTestEffect(n);
    }

    explicit LatchedRgbaTestEffect(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual bool getMakeSettingsPanel() const OVERRIDE FINAL
    {
        return false;
    }

    virtual bool supportsTiles() const OVERRIDE FINAL
    {
        return true;
    }

    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        // Not eRenderSafetyFullySafeFrame: host frame threading would run one request's rectangles at once, and the
        // latch would count them as two requests.
        return eRenderSafetyFullySafe;
    }

    virtual bool shouldCacheOutput(bool /*isFrameVaryingOrAnimated*/,
                                   double /*time*/,
                                   ViewIdx /*view*/,
                                   int /*visitsCount*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual StatusEnum getRegionOfDefinition(U64 /*hash*/,
                                             double /*time*/,
                                             const RenderScale& /*scale*/,
                                             ViewIdx /*view*/,
                                             RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        rod->x1 = 0.;
        rod->y1 = 0.;
        rod->x2 = kLatchedWidth;
        rod->y2 = kLatchedHeight;

        return eStatusOK;
    }

    virtual void addAcceptedComponents(int /*inputNb*/,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL
    {
        comps->push_back(ImageLayerDesc::getRGBAComponents());
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL
    {
        depths->push_back(eImageBitDepthFloat);
    }

private:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindImage, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDLatchedRgba,
        .label = "Test Latched RGBA Source",
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void getComponentsNeededAndProduced(double time,
                                                ViewIdx view,
                                                EffectInstance::ComponentsNeededMap* comps,
                                                double* passThroughTime,
                                                int* passThroughView,
                                                int* passThroughInputNb) OVERRIDE FINAL
    {
        (*comps)[-1].push_back(ImageLayerDesc::getRGBAComponents());
        (*comps)[0];

        *passThroughTime = time;
        *passThroughView = view;
        *passThroughInputNb = -1;
    }

    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        struct InFlight {
            explicit InFlight(double t)
                : time(t)
            {
                const int now = ++control().inFlight;
                ++control().entered;
                int seen = control().maxInFlight.load();
                while ((now > seen) && !control().maxInFlight.compare_exchange_weak(seen, now)) {
                }
                for (int i = 0; i < 2; ++i) {
                    if (time == control().watchTime[i].load()) {
                        ++control().inFlightAt[i];
                    }
                }
                if ((control().inFlightAt[0].load() > 0) && (control().inFlightAt[1].load() > 0)) {
                    control().bothTimesInFlight = true;
                }
            }

            ~InFlight()
            {
                for (int i = 0; i < 2; ++i) {
                    if (time == control().watchTime[i].load()) {
                        --control().inFlightAt[i];
                    }
                }
                --control().inFlight;
            }

            double time;
        } inFlight(args.time);

        waitAtLatch([this]() { return aborted(); });

        for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
            if (!it->second || (it->second->getBitDepth() != eImageBitDepthFloat) || (it->second->getComponentsCount() != 4)) {
                return eStatusFailed;
            }
            Image::WriteAccess access(it->second.get());
            for (int y = args.roi.y1; y < args.roi.y2; ++y) {
                if (aborted()) {
                    return eStatusOK;
                }
                for (int x = args.roi.x1; x < args.roi.x2; ++x) {
                    float* pixel = (float*)access.pixelAt(x, y);
                    if (!pixel) {
                        return eStatusFailed;
                    }
                    for (int c = 0; c < 4; ++c) {
                        pixel[c] = kLatchedColor[c];
                    }
                }
            }
        }

        return eStatusOK;
    }
};

template <typename Effect>
void
registerTestEffect()
{
    EffectInstancePtr node(Effect::BuildEffect(NodePtr()));
    std::map<std::string, void (*)()> functions;

    functions.insert(std::make_pair("BuildEffect", (void (*)())&Effect::BuildEffect));
    LibraryBinary* binary = new LibraryBinary(functions);

    std::list<std::string> grouping;
    node->getPluginGrouping(&grouping);
    QStringList qgrouping;
    for (std::list<std::string>::iterator it = grouping.begin(); it != grouping.end(); ++it) {
        qgrouping.push_back(QString::fromUtf8(it->c_str()));
    }

    Plugin* p = appPTR->registerPlugin(QString(), qgrouping, QString::fromUtf8(node->getPluginID().c_str()), QString::fromUtf8(node->getPluginLabel().c_str()),
                                       QString::fromUtf8(""), QStringList(), node->isReader(), node->isWriter(), binary, node->renderThreadSafety() == eRenderSafetyUnsafe, node->getMajorVersion(), node->getMinorVersion(), false);
    p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(p->getPluginLabel()));
    p->setOpenGLRenderSupport(node->supportsOpenGLRender());
}

void
registerLatchedRgbaOnce()
{
    static std::once_flag once;

    std::call_once(once, []() { registerTestEffect<LatchedRgbaTestEffect>(); });
}

void
registerConcurrentPlanesOnce()
{
    static std::once_flag once;

    std::call_once(once, []() { registerTestEffect<ConcurrentPlanesTestEffect>(); });
}

class PoolSizeGuard {
public:
    explicit PoolSizeGuard(int maxThreads)
        : _saved(QThreadPool::globalInstance()->maxThreadCount())
    {
        QThreadPool::globalInstance()->setMaxThreadCount(maxThreads);
    }

    ~PoolSizeGuard()
    {
        QThreadPool::globalInstance()->setMaxThreadCount(_saved);
    }

    PoolSizeGuard(const PoolSizeGuard&) = delete;
    PoolSizeGuard& operator=(const PoolSizeGuard&) = delete;

private:
    int _saved;
};

struct FrameRun {
    AbortableRenderInfoPtr abortInfo;
    RenderStatsPtr stats;
    FrameRenderContextPtr context;
    FrameGraph graph;
    FrameFuturePtr future;
    NodePtr root;
    double time = 0.;
    RectI roi;
    U64 nodeHash = 0;
    bool cacheKeyHasTime = false;
};

std::string
rectText(const RectI& r)
{
    std::ostringstream s;

    s << "(" << r.x1 << "," << r.y1 << ")-(" << r.x2 << "," << r.y2 << ")";

    return s.str();
}

} // namespace

class RenderSchedulerConcurrentTest
    : public BaseTest {
protected:
    RenderSchedulerConcurrentTest()
        : BaseTest()
        , _scheduler(0)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        registerConcurrentPlanesOnce();
        registerLatchedRgbaOnce();
        getApp()->getProject()->reset(false, true);
        control().reset();
        appPTR->clearAllCaches();
        _scheduler = appPTR->getRenderScheduler();
    }

    virtual void TearDown() OVERRIDE
    {
        control().reset();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
        BaseTest::TearDown();
    }

    NodePtr createPlanesSource()
    {
        return createNode(QString::fromUtf8(kTestPluginIDConcurrentPlanes));
    }

    /**
     * @brief Plans one frame of root over roi with the frame args installed on this thread, as a renderer would, and
     * records the key root's output is cached under.
     **/
    bool prepareFrame(const NodePtr& root,
                      double time,
                      const RectI& roi,
                      bool isRenderUserInteraction,
                      bool canAbort,
                      FrameRun* run,
                      std::string* error)
    {
        run->root = root;
        run->time = time;
        run->roi = roi;
        run->abortInfo = AbortableRenderInfo::create(canAbort, 0);
        run->stats = std::make_shared<RenderStats>(false);

        ParallelRenderArgsSetter frameArgs(time,
                                           ViewIdx(0),
                                           isRenderUserInteraction,
                                           false /*isSequential*/,
                                           run->abortInfo,
                                           root,
                                           0 /*textureIndex*/,
                                           getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           false /*draftMode*/,
                                           run->stats);
        const RectD window = roi.toCanonical_noClipping(0, root->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
        std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
        if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0 /*mipmapLevel*/, window, root, *request) == eStatusFailed) {
            *error = "request pass failed";

            return false;
        }
        frameArgs.updateNodesRequest(*request);

        run->context = FrameRenderContext::createFromSetter(frameArgs, run->abortInfo, run->stats, time, ViewIdx(0));
        run->context->setRequest(request);
        run->graph = RenderScheduler::buildGraph(run->context, root, time, ViewIdx(0), 0 /*mipmapLevel*/);
        if (run->graph.tasks.empty()) {
            *error = "empty graph";

            return false;
        }

        const FrameRequestMap::const_iterator found = request->find(NodeCtxKey(root, 0));
        if (found == request->end()) {
            *error = "the request pass does not reach the root";

            return false;
        }
        run->nodeHash = found->second->nodeHash;
        bool hasRootTask = false;
        for (const FrameGraph::Task& task : run->graph.tasks) {
            if (task.key.node == root) {
                run->cacheKeyHasTime = task.cacheKeyHasTime;
                hasRootTask = true;
            }
        }
        if (!hasRootTask) {
            *error = "the graph has no task for the root";

            return false;
        }

        return true;
    }

    // The scheduler holds back a task whose cached output another task is rendering until that one finished, so two
    // requests for one image never reach renderRoI() together through it. These cases are about renderRoI()'s own
    // publishing, which every other caller still relies on, so the hold-back is turned off for their tasks.
    void submit(FrameRun* run,
                RenderScheduler::Priority priority = RenderScheduler::Priority::Interactive)
    {
        for (FrameGraph::Task& task : run->graph.tasks) {
            task.sharesCachedOutput = false;
        }
        run->future = _scheduler->submit(run->context, std::move(run->graph), priority);
    }

    ImageKey outputKey(const FrameRun& run)
    {
        return run.root->getEffectInstance()->outputCacheKey(run.nodeHash, run.cacheKeyHasTime, run.time, ViewIdx(0), false /*draft*/, 0);
    }

    // Every entry the node cache holds for the root's output plane, from the first key that has any.
    std::list<ImagePtr> cachedEntries(const FrameRun& run,
                                      const ImageLayerDesc& layer)
    {
        std::list<ImagePtr> found;

        outputKey(run).forEachServingKey(0, 0, layer, eImageBitDepthFloat, [&found](const ImageKey& candidate) {
            std::list<ImagePtr> images;
            if (!appPTR->peekImage(candidate, &images) || images.empty()) {
                return false;
            }
            found = images;

            return true;
        });

        return found;
    }

    ImagePtr cachedEntry(const FrameRun& run,
                         const ImageLayerDesc& layer)
    {
        const std::list<ImagePtr> entries = cachedEntries(run, layer);

        if (entries.empty()) {
            ADD_FAILURE() << "no cache entry for " << layer.getLayerID();

            return ImagePtr();
        }
        EXPECT_EQ(1u, entries.size()) << layer.getLayerID();

        return entries.front();
    }

    // Counts the pixels of image over rect that differ from what the effect writes for plane.
    void expectPlanePixels(const ImagePtr& image,
                           int plane,
                           const RectI& rect,
                           const std::string& what)
    {
        ASSERT_TRUE(bool(image)) << what;
        ASSERT_TRUE(image->getBounds().contains(rect)) << what << ": bounds " << rectText(image->getBounds()) << " miss " << rectText(rect);
        Image::ReadAccess access = image->getReadRights();
        int mismatches = 0;
        std::string first;
        for (int y = rect.y1; y < rect.y2; ++y) {
            for (int x = rect.x1; x < rect.x2; ++x) {
                const float* pixel = (const float*)access.pixelAt(x, y);
                for (int c = 0; c < 2; ++c) {
                    if (!pixel || (pixel[c] != expectedValue(x, y, plane, c))) {
                        if (mismatches == 0) {
                            std::ostringstream s;
                            s << "(" << x << "," << y << ") channel " << c << ": " << (pixel ? pixel[c] : kUnwritten)
                              << " instead of " << expectedValue(x, y, plane, c);
                            first = s.str();
                        }
                        ++mismatches;
                    }
                }
            }
        }
        EXPECT_EQ(0, mismatches) << what << ", first at " << first;
    }

    void expectRootPlanes(const FrameRun& run,
                          const std::string& what)
    {
        const std::map<ImageLayerDesc, ImagePtr> planes = run.future->takeRootPlanes();

        ASSERT_EQ(2u, planes.size()) << what;
        for (std::map<ImageLayerDesc, ImagePtr>::const_iterator it = planes.begin(); it != planes.end(); ++it) {
            const int plane = planeIndex(it->first);
            ASSERT_GE(plane, 0) << what << ": unexpected plane " << it->first.getLayerID();
            expectPlanePixels(it->second, plane, run.roi, what + ", returned " + it->first.getLayerID());
        }
    }

    void expectRendered(const ImagePtr& entry,
                        const RectI& rect,
                        const std::string& what)
    {
        ASSERT_TRUE(bool(entry)) << what;
        ASSERT_TRUE(entry->usesBitMap()) << what;
        EXPECT_TRUE(entry->getBounds().contains(rect)) << what << ": bounds " << rectText(entry->getBounds()) << " miss " << rectText(rect);
        std::list<RectI> rest;
        entry->getRestToRender(rect, rest);
        EXPECT_TRUE(rest.empty()) << what << ": " << rectText(rest.empty() ? RectI() : rest.front()) << " of " << rectText(rect)
                                  << " is not marked rendered";
    }

    // Each pixel the entry marks rendered holds what the effect writes there. With outside, also that no pixel of
    // that rectangle is marked.
    void expectMarksHoldRenderedPixels(const ImagePtr& entry,
                                       int plane,
                                       const RectI* unmarked,
                                       const std::string& what)
    {
        ASSERT_TRUE(bool(entry)) << what;
        ASSERT_TRUE(entry->usesBitMap()) << what;
        const RectI bounds = entry->getBounds();
        Image::ReadAccess access = entry->getReadRights();
        int wrong = 0;
        int markedOutside = 0;
        std::string firstWrong;
        std::string firstMarked;
        for (int y = bounds.y1; y < bounds.y2; ++y) {
            for (int x = bounds.x1; x < bounds.x2; ++x) {
                const char* mark = access.bitmapAt(x, y);
                if (!mark || !*mark) {
                    continue;
                }
                if (unmarked && unmarked->contains(x, y)) {
                    if (markedOutside == 0) {
                        firstMarked = "(" + std::to_string(x) + "," + std::to_string(y) + ")";
                    }
                    ++markedOutside;
                }
                const float* pixel = (const float*)access.pixelAt(x, y);
                for (int c = 0; c < 2; ++c) {
                    if (!pixel || (pixel[c] != expectedValue(x, y, plane, c))) {
                        if (wrong == 0) {
                            std::ostringstream s;
                            s << "(" << x << "," << y << ") channel " << c << ": " << (pixel ? pixel[c] : kUnwritten);
                            firstWrong = s.str();
                        }
                        ++wrong;
                    }
                }
            }
        }
        EXPECT_EQ(0, wrong) << what << ": marked rendered with wrong pixels, first at " << firstWrong;
        EXPECT_EQ(0, markedOutside) << what << ": marked rendered where no render finished, first at " << firstMarked;
    }

    void renderAlone(const NodePtr& root,
                     const RectI& roi,
                     FrameRun* run)
    {
        std::string error;

        ASSERT_TRUE(prepareFrame(root, 1., roi, true, false, run, &error)) << error;
        submit(run);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, run->future->wait());
    }

    void expectEntriesRendered(const FrameRun& anyRun,
                               const std::vector<RectI>& rects,
                               const std::string& what)
    {
        const ImageLayerDesc* const layers[2] = { &firstPlane(), &secondPlane() };

        for (int plane = 0; plane < 2; ++plane) {
            const std::string label = what + ", entry " + layers[plane]->getLayerID();
            const ImagePtr entry = cachedEntry(anyRun, *layers[plane]);
            if (!entry) {
                continue;
            }
            for (const RectI& rect : rects) {
                expectRendered(entry, rect, label);
            }
            expectMarksHoldRenderedPixels(entry, plane, NULL, label);
        }
    }

    std::string renderState() const
    {
        int running = 0;
        int ready = 0;

        _scheduler->getLoad(&running, &ready);
        std::ostringstream s;
        s << "render() entered " << control().entered.load() << " times, " << control().inFlight.load() << " in it now, "
          << control().rowsWritten.load() << " rows written, latch " << (control().latchTimedOut.load() ? "timed out" : "did not time out")
          << "; scheduler: " << running << " running, " << ready << " ready, " << _scheduler->getOutstandingRunnables()
          << " runnables; pool: " << QThreadPool::globalInstance()->activeThreadCount() << " of "
          << QThreadPool::globalInstance()->maxThreadCount() << " threads active";

        return s.str();
    }

    // A task or runnable the scheduler still counts from an earlier render would take a thread or an admission slot
    // from the next pair, and let one of them start only once the other finished.
    void expectSchedulerIdle()
    {
        const std::function<bool()> isIdle = [this]() {
            int running = 0;
            int ready = 0;
            _scheduler->getLoad(&running, &ready);

            return (running == 0) && (ready == 0) && (_scheduler->getOutstandingRunnables() == 0);
        };
        const bool idle = waitUntil(isIdle, kLatchTimeoutMs);

        ASSERT_TRUE(idle) << "the scheduler never went idle: " << renderState();
    }

    // A cache clear keeps every entry something still holds, and the pool thread that finished a frame holds its root
    // planes for a moment after wait() returned, so the entry a previous render completed could survive the clear and
    // answer the next renders without a render call. Removing the nodes' images takes them out whoever holds them.
    void clearCaches(const std::vector<NodePtr>& nodes)
    {
        appPTR->clearAllCaches();
        for (const NodePtr& node : nodes) {
            node->removeAllImagesFromCache(true);
        }
    }

    void expectNothingCached(const FrameRun& run,
                             const ImageLayerDesc& layer)
    {
        const std::list<ImagePtr> entries = cachedEntries(run, layer);

        ASSERT_TRUE(entries.empty()) << layer.getLayerID() << " is still cached after the clear, so the render would be a cache hit";
    }

    void expectPlanesNotCached(const FrameRun& run)
    {
        ASSERT_NO_FATAL_FAILURE(expectNothingCached(run, firstPlane()));
        ASSERT_NO_FATAL_FAILURE(expectNothingCached(run, secondPlane()));
    }

    static std::string futureText(const FrameRun& run)
    {
        if (!run.future) {
            return "not submitted";
        }
        if (!run.future->isFinished()) {
            return "running";
        }

        return "finished with code " + std::to_string((int)run.future->result());
    }

    RenderScheduler* _scheduler;
};

// Two requests render overlapping parts of one two-plane image at once, both missing the cache when they start.
TEST_F(RenderSchedulerConcurrentTest, OverlappingRendersBothSucceedAndFillTheEntry)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;
    PoolSizeGuard pool(kPoolSize);

    const NodePtr source = createPlanesSource();
    ASSERT_TRUE(bool(source));
    const RectI roiA(0, 0, 160, 200);
    const RectI roiB(96, 48, kSize, kSize);

    for (int iteration = 0; iteration < 6; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        ASSERT_NO_FATAL_FAILURE(expectSchedulerIdle());
        clearCaches({ source });
        control().reset();
        control().latchTarget = 2;

        FrameRun a;
        FrameRun b;
        std::string error;
        ASSERT_TRUE(prepareFrame(source, 1., roiA, true, false, &a, &error)) << error;
        ASSERT_TRUE(prepareFrame(source, 1., roiB, true, false, &b, &error)) << error;
        ASSERT_FALSE(a.cacheKeyHasTime);
        ASSERT_NO_FATAL_FAILURE(expectPlanesNotCached(a));
        submit(&a);
        submit(&b);
        const EffectInstance::RenderRoIRetCode codeA = a.future->wait();
        const EffectInstance::RenderRoIRetCode codeB = b.future->wait();
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeA);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeB);
        EXPECT_FALSE(control().latchTimedOut.load()) << "the two requests never rendered at once: " << renderState();
        EXPECT_TRUE(control().released.load()) << "the two requests never rendered at once: " << renderState();

        expectRootPlanes(a, "request A");
        expectRootPlanes(b, "request B");
        expectEntriesRendered(a, { roiA, roiB }, "after both");
    }
}

// The request aborted partway publishes nothing: the other still gets its pixels, and the part of the image only the
// aborted one was rendering stays unmarked.
TEST_F(RenderSchedulerConcurrentTest, AnAbortedRenderPublishesNothing)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;
    PoolSizeGuard pool(kPoolSize);

    const NodePtr source = createPlanesSource();
    ASSERT_TRUE(bool(source));
    const RectI roiA(0, 0, 160, kSize);
    const RectI roiB(96, 0, kSize, kSize);
    const RectI onlyB(roiA.x2, 0, kSize, kSize);
    const int rowsBoth = roiA.height() + roiB.height();

    for (int iteration = 0; iteration < 4; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        ASSERT_NO_FATAL_FAILURE(expectSchedulerIdle());
        clearCaches({ source });
        control().reset();
        control().latchTarget = 2;
        control().rowDelayUs = 500;

        FrameRun a;
        FrameRun b;
        std::string error;
        ASSERT_TRUE(prepareFrame(source, 1., roiA, true, true, &a, &error)) << error;
        ASSERT_TRUE(prepareFrame(source, 1., roiB, true, true, &b, &error)) << error;
        ASSERT_NO_FATAL_FAILURE(expectPlanesNotCached(a));
        submit(&a);
        submit(&b);

        // The latch opens once both renders are in render(), or when it gives up; only then do rows get written. Neither
        // frame can end before it opens unless one ended without a render call, after which it never would.
        const auto eitherEnded = [&a, &b]() {
            return a.future->isFinished() || b.future->isFinished();
        };
        waitUntil([&eitherEnded]() { return control().released.load() || eitherEnded(); }, 2 * kLatchTimeoutMs);
        const bool latchOpened = control().released.load();
        const bool together = latchOpened && !control().latchTimedOut.load();
        const bool writing = together && waitUntil([]() { return control().rowsWritten.load() >= 16; }, kLatchTimeoutMs);
        const std::string state = renderState() + "; A " + futureText(a) + ", B " + futureText(b);
        // Lets a render still waiting for the other one go, so that a failure here doesn't wait for the latch to time out.
        control().released = true;
        b.abortInfo->setAborted();
        _scheduler->abort(b.context);
        const EffectInstance::RenderRoIRetCode codeA = a.future->wait();
        const EffectInstance::RenderRoIRetCode codeB = b.future->wait();
        ASSERT_TRUE(together) << "the two requests never rendered at once: " << state;
        ASSERT_TRUE(writing) << "the renders never got going: " << state;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeA);
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, codeB);
        EXPECT_LT(control().rowsWritten.load(), rowsBoth) << "the aborted render finished its tile";

        expectRootPlanes(a, "request A");
        const ImageLayerDesc* const layers[2] = { &firstPlane(), &secondPlane() };
        for (int plane = 0; plane < 2; ++plane) {
            const std::string label = std::string("entry ") + layers[plane]->getLayerID();
            const ImagePtr entry = cachedEntry(a, *layers[plane]);
            if (!entry) {
                continue;
            }
            expectRendered(entry, roiA, label);
            expectMarksHoldRenderedPixels(entry, plane, &onlyB, label);
        }

        control().reset();
        FrameRun again;
        renderAlone(source, roiB, &again);
        expectRootPlanes(again, "B rendered again");
    }
}

// An image that doesn't change over time is cached without its time, so a viewer and a writer at different frames
// render the same entry at once.
TEST_F(RenderSchedulerConcurrentTest, ViewerAndWriterAtDifferentFramesShareOneEntry)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;
    PoolSizeGuard pool(kPoolSize);

    const double viewerTime = 2.;
    const double writerTime = 7.;
    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDLatchedRgba));
    NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);
    ASSERT_TRUE(source && grade);
    ASSERT_TRUE(setKnobValues(grade, kGradeParamGamma, { 1.2, 1.2, 1.2, 1.2 }));
    connectNodes(source, grade, 0, true);
    const RectI roi(0, 0, kLatchedWidth, kLatchedHeight);

    const auto readPixels = [&roi](const FrameRun& run, std::vector<float>* pixels) {
        const std::map<ImageLayerDesc, ImagePtr> planes = run.future->takeRootPlanes();
        ASSERT_EQ(1u, planes.size());
        const ImagePtr& image = planes.begin()->second;
        ASSERT_TRUE(bool(image));
        ASSERT_TRUE(image->getBounds().contains(roi));
        const int numChannels = (int)image->getComponentsCount();
        Image::ReadAccess access = image->getReadRights();
        pixels->clear();
        pixels->reserve((std::size_t)roi.area() * numChannels);
        for (int y = roi.y1; y < roi.y2; ++y) {
            for (int x = roi.x1; x < roi.x2; ++x) {
                const float* pixel = (const float*)access.pixelAt(x, y);
                ASSERT_TRUE(pixel != NULL);
                pixels->insert(pixels->end(), pixel, pixel + numChannels);
            }
        }
    };

    std::vector<float> reference;
    {
        FrameRun alone;
        std::string error;
        ASSERT_TRUE(prepareFrame(grade, viewerTime, roi, true, false, &alone, &error)) << error;
        submit(&alone);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, alone.future->wait());
        readPixels(alone, &reference);
        ASSERT_FALSE(reference.empty());
    }

    for (int iteration = 0; iteration < 8; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        ASSERT_NO_FATAL_FAILURE(expectSchedulerIdle());
        clearCaches({ source, grade });
        control().reset();
        control().latchTarget = 2;
        control().watchTime[0] = viewerTime;
        control().watchTime[1] = writerTime;

        FrameRun viewer;
        FrameRun writer;
        std::string error;
        ASSERT_TRUE(prepareFrame(grade, viewerTime, roi, true, false, &viewer, &error)) << error;
        ASSERT_TRUE(prepareFrame(grade, writerTime, roi, false, false, &writer, &error)) << error;
        ASSERT_FALSE(viewer.cacheKeyHasTime) << "the branch is not taken as unchanging over time";
        ASSERT_FALSE(writer.cacheKeyHasTime) << "the branch is not taken as unchanging over time";
        ASSERT_TRUE(outputKey(viewer) == outputKey(writer));
        ASSERT_NO_FATAL_FAILURE(expectNothingCached(viewer, ImageLayerDesc::getRGBAComponents()));
        submit(&viewer, RenderScheduler::Priority::Interactive);
        submit(&writer, RenderScheduler::Priority::Background);
        const EffectInstance::RenderRoIRetCode viewerCode = viewer.future->wait();
        const EffectInstance::RenderRoIRetCode writerCode = writer.future->wait();
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, viewerCode);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, writerCode);
        ASSERT_FALSE(control().latchTimedOut.load()) << "the viewer and writer renders never overlapped: " << renderState();
        ASSERT_TRUE(control().bothTimesInFlight.load()) << "the viewer's and the writer's frames were never in render() at once: " << renderState();

        std::vector<float> viewerPixels;
        std::vector<float> writerPixels;
        readPixels(viewer, &viewerPixels);
        readPixels(writer, &writerPixels);
        EXPECT_TRUE(viewerPixels == reference) << "the viewer's pixels differ from a render alone";
        EXPECT_TRUE(writerPixels == reference) << "the writer's pixels differ from a render alone";

        const std::list<ImagePtr> entries = cachedEntries(viewer, ImageLayerDesc::getRGBAComponents());
        ASSERT_EQ(1u, entries.size());
        std::list<RectI> rest;
        entries.front()->getRestToRender(roi, rest);
        EXPECT_TRUE(rest.empty()) << rectText(rest.empty() ? RectI() : rest.front()) << " is not marked rendered";
    }
}

// Half the image is cached when two requests for the whole of it start together, so both complete the same entry.
TEST_F(RenderSchedulerConcurrentTest, TwoRendersCompletingAPartialHitAtOnce)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;
    PoolSizeGuard pool(kPoolSize);

    const NodePtr source = createPlanesSource();
    ASSERT_TRUE(bool(source));
    const RectI half(0, 0, kSize / 2, kSize);
    const RectI full(0, 0, kSize, kSize);

    for (int iteration = 0; iteration < 4; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        ASSERT_NO_FATAL_FAILURE(expectSchedulerIdle());
        clearCaches({ source });
        control().reset();
        FrameRun first;
        renderAlone(source, half, &first);

        control().latchTarget = 2;
        FrameRun a;
        FrameRun b;
        std::string error;
        ASSERT_TRUE(prepareFrame(source, 1., full, true, false, &a, &error)) << error;
        ASSERT_TRUE(prepareFrame(source, 1., full, true, false, &b, &error)) << error;
        submit(&a);
        submit(&b);
        const EffectInstance::RenderRoIRetCode codeA = a.future->wait();
        const EffectInstance::RenderRoIRetCode codeB = b.future->wait();
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeA);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeB);
        EXPECT_FALSE(control().latchTimedOut.load()) << "the two requests never rendered at once: " << renderState();

        expectRootPlanes(a, "request A");
        expectRootPlanes(b, "request B");
        expectEntriesRendered(a, { full }, "after both");
    }
}

// A completes a partly cached image and is held rendering while B, needing a region the cached image lacks, renders
// and publishes a grown copy of it. A then finds a different entry in the cache than the one it looked up, and what it
// rendered must still reach that one.
TEST_F(RenderSchedulerConcurrentTest, ARenderOutlivingTheGrowthOfItsEntryStillPublishes)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;
    PoolSizeGuard pool(kPoolSize);

    const NodePtr source = createPlanesSource();
    ASSERT_TRUE(bool(source));
    const RectI cornerCached(0, 0, kSize / 2, kSize / 2);
    const RectI roiA(0, 0, (kSize * 3) / 4, kSize / 2);
    const RectI roiB(0, kSize / 2, kSize, kSize);

    for (int iteration = 0; iteration < 3; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        ASSERT_NO_FATAL_FAILURE(expectSchedulerIdle());
        clearCaches({ source });
        control().reset();
        FrameRun first;
        renderAlone(source, cornerCached, &first);

        control().holdFirst = true;
        FrameRun a;
        FrameRun b;
        std::string error;
        ASSERT_TRUE(prepareFrame(source, 1., roiA, true, false, &a, &error)) << error;
        ASSERT_TRUE(prepareFrame(source, 1., roiB, true, false, &b, &error)) << error;
        submit(&a);
        const bool aHeld = waitUntil([]() { return control().held.load(); }, kLatchTimeoutMs);
        submit(&b);
        const EffectInstance::RenderRoIRetCode codeB = b.future->wait();
        control().holdReleased = true;
        const EffectInstance::RenderRoIRetCode codeA = a.future->wait();
        ASSERT_TRUE(aHeld) << "A never started rendering";
        EXPECT_FALSE(control().holdTimedOut.load()) << "B did not finish while A was held";
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeA);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeB);

        expectRootPlanes(a, "request A");
        expectRootPlanes(b, "request B");
        expectEntriesRendered(a, { cornerCached, roiA, roiB }, "after both");
    }
}

// The entry A completes leaves the cache while A renders, and B caches a new one lacking the part A found cached: A
// pastes its rectangles into the new entry and returns the whole of its region from a private image.
TEST_F(RenderSchedulerConcurrentTest, ARenderWhoseEntryLeftTheCacheCompletesTheNewOne)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;
    PoolSizeGuard pool(kPoolSize);

    const NodePtr source = createPlanesSource();
    ASSERT_TRUE(bool(source));
    const RectI cornerCached(0, 0, kSize / 2, kSize / 2);
    const RectI roiA(0, 0, kSize, kSize / 2);
    const RectI renderedByA(kSize / 2, 0, kSize, kSize / 2);
    const RectI roiB(0, kSize / 2, kSize, kSize);
    const ImageLayerDesc* const layers[2] = { &firstPlane(), &secondPlane() };

    for (int iteration = 0; iteration < 3; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        ASSERT_NO_FATAL_FAILURE(expectSchedulerIdle());
        clearCaches({ source });
        control().reset();
        FrameRun first;
        renderAlone(source, cornerCached, &first);
        std::list<ImagePtr> lookedUp;
        for (int plane = 0; plane < 2; ++plane) {
            const ImagePtr entry = cachedEntry(first, *layers[plane]);
            ASSERT_TRUE(bool(entry));
            lookedUp.push_back(entry);
        }

        control().holdFirst = true;
        FrameRun a;
        std::string error;
        ASSERT_TRUE(prepareFrame(source, 1., roiA, true, false, &a, &error)) << error;
        submit(&a);
        const bool aHeld = waitUntil([]() { return control().held.load(); }, kLatchTimeoutMs);
        for (const ImagePtr& entry : lookedUp) {
            appPTR->removeFromNodeCache(entry);
        }
        lookedUp.clear();
        FrameRun b;
        ASSERT_TRUE(prepareFrame(source, 1., roiB, true, false, &b, &error)) << error;
        submit(&b);
        const EffectInstance::RenderRoIRetCode codeB = b.future->wait();
        control().holdReleased = true;
        const EffectInstance::RenderRoIRetCode codeA = a.future->wait();
        ASSERT_TRUE(aHeld) << "A never started rendering";
        EXPECT_FALSE(control().holdTimedOut.load()) << "B did not finish while A was held";
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeA);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeB);

        expectRootPlanes(a, "request A");
        expectRootPlanes(b, "request B");
        for (int plane = 0; plane < 2; ++plane) {
            const std::string label = std::string("entry ") + layers[plane]->getLayerID();
            const ImagePtr entry = cachedEntry(b, *layers[plane]);
            EXPECT_TRUE(bool(entry)) << label << " was not cached";
            if (!entry) {
                continue;
            }
            expectRendered(entry, roiB, label);
            expectRendered(entry, renderedByA, label);
            expectMarksHoldRenderedPixels(entry, plane, &cornerCached, label);
        }
    }
}

// The entry A completes leaves the cache while A renders, as eviction takes it, and nothing replaces it. No purge came
// in between, so A caches what it completed, the corner it found cached included, and the next request is a hit.
TEST_F(RenderSchedulerConcurrentTest, ARenderWhoseEntryWasEvictedCachesWhatItCompleted)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;
    PoolSizeGuard pool(kPoolSize);

    const NodePtr source = createPlanesSource();
    ASSERT_TRUE(bool(source));
    const RectI cornerCached(0, 0, kSize / 2, kSize / 2);
    const RectI roiA(0, 0, kSize, kSize / 2);
    const ImageLayerDesc* const layers[2] = { &firstPlane(), &secondPlane() };

    for (int iteration = 0; iteration < 3; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        ASSERT_NO_FATAL_FAILURE(expectSchedulerIdle());
        clearCaches({ source });
        control().reset();
        FrameRun first;
        renderAlone(source, cornerCached, &first);
        std::list<ImagePtr> lookedUp;
        for (int plane = 0; plane < 2; ++plane) {
            const ImagePtr entry = cachedEntry(first, *layers[plane]);
            ASSERT_TRUE(bool(entry));
            lookedUp.push_back(entry);
        }

        control().holdFirst = true;
        FrameRun a;
        std::string error;
        ASSERT_TRUE(prepareFrame(source, 1., roiA, true, false, &a, &error)) << error;
        submit(&a);
        const bool aHeld = waitUntil([]() { return control().held.load(); }, kLatchTimeoutMs);
        for (const ImagePtr& entry : lookedUp) {
            appPTR->removeFromNodeCache(entry);
        }
        lookedUp.clear();
        for (int plane = 0; plane < 2; ++plane) {
            EXPECT_TRUE(cachedEntries(a, *layers[plane]).empty()) << layers[plane]->getLayerID() << " is still cached while A is held";
        }
        control().holdReleased = true;
        const EffectInstance::RenderRoIRetCode codeA = a.future->wait();
        ASSERT_TRUE(aHeld) << "A never started rendering: " << renderState();
        EXPECT_FALSE(control().holdTimedOut.load()) << "A was never released";
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeA);

        expectRootPlanes(a, "request A");
        expectEntriesRendered(a, { cornerCached, roiA }, "after A");

        const int entered = control().entered.load();
        FrameRun again;
        renderAlone(source, roiA, &again);
        expectRootPlanes(again, "request again");
        EXPECT_EQ(entered, control().entered.load()) << "the request after A rendered again instead of hitting what A cached";
    }
}

// A node purges its images under an unchanged hash after rewriting the files it reads. A render that began before the
// purge may hold the old files' pixels: it still returns them, but caches nothing, neither as a new entry nor in the
// one a render begun after the purge cached.
TEST_F(RenderSchedulerConcurrentTest, ARenderBegunBeforeAPurgeCachesNothing)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;
    PoolSizeGuard pool(kPoolSize);

    const NodePtr source = createPlanesSource();
    ASSERT_TRUE(bool(source));
    const RectI cornerCached(0, 0, kSize / 2, kSize / 2);
    const RectI roiA(0, 0, kSize, kSize / 2);
    const RectI roiB(0, kSize / 2, kSize, kSize);
    const ImageLayerDesc* const layers[2] = { &firstPlane(), &secondPlane() };

    // A misses the cache, or completes an entry that held the corner.
    for (int partialHit = 0; partialHit < 2; ++partialHit) {
        for (int iteration = 0; iteration < 2; ++iteration) {
            SCOPED_TRACE(std::string(partialHit ? "partial hit" : "miss") + ", iteration " + std::to_string(iteration));
            ASSERT_NO_FATAL_FAILURE(expectSchedulerIdle());
            clearCaches({ source });
            control().reset();
            if (partialHit) {
                FrameRun first;
                renderAlone(source, cornerCached, &first);
            }

            control().holdFirst = true;
            FrameRun a;
            std::string error;
            ASSERT_TRUE(prepareFrame(source, 1., roiA, true, false, &a, &error)) << error;
            submit(&a);
            const bool aHeld = waitUntil([]() { return control().held.load(); }, kLatchTimeoutMs);
            source->removeAllImagesFromCache(true);

            if (iteration == 0) {
                control().holdReleased = true;
                ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, a.future->wait());
                ASSERT_TRUE(aHeld) << "A never started rendering";
                expectRootPlanes(a, "request A");
                for (int plane = 0; plane < 2; ++plane) {
                    EXPECT_TRUE(cachedEntries(a, *layers[plane]).empty()) << layers[plane]->getLayerID() << " was cached";
                }
                continue;
            }

            FrameRun b;
            ASSERT_TRUE(prepareFrame(source, 1., roiB, true, false, &b, &error)) << error;
            submit(&b);
            const EffectInstance::RenderRoIRetCode codeB = b.future->wait();
            control().holdReleased = true;
            const EffectInstance::RenderRoIRetCode codeA = a.future->wait();
            ASSERT_TRUE(aHeld) << "A never started rendering";
            EXPECT_FALSE(control().holdTimedOut.load()) << "B did not finish while A was held";
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeA);
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, codeB);

            expectRootPlanes(a, "request A");
            expectRootPlanes(b, "request B");
            for (int plane = 0; plane < 2; ++plane) {
                const std::string label = std::string("entry ") + layers[plane]->getLayerID();
                const ImagePtr entry = cachedEntry(b, *layers[plane]);
                EXPECT_TRUE(bool(entry)) << label << " was not cached";
                if (!entry) {
                    continue;
                }
                expectRendered(entry, roiB, label);
                expectMarksHoldRenderedPixels(entry, plane, &roiA, label);
            }
        }
    }
}

// The latched source is cached without its time, so requests at two frames, a viewer's and a writer's, are both in
// render() for the one entry at once.
TEST_F(RenderSchedulerConcurrentTest, ViewerAndWriterAtDifferentFramesRenderOneEntryAtOnce)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;
    PoolSizeGuard pool(kPoolSize);

    const NodePtr source = createPlanesSource();
    ASSERT_TRUE(bool(source));
    const RectI full(0, 0, kSize, kSize);

    for (int iteration = 0; iteration < 4; ++iteration) {
        SCOPED_TRACE("iteration " + std::to_string(iteration));
        ASSERT_NO_FATAL_FAILURE(expectSchedulerIdle());
        clearCaches({ source });
        control().reset();
        control().latchTarget = 2;

        FrameRun viewer;
        FrameRun writer;
        std::string error;
        ASSERT_TRUE(prepareFrame(source, 2., full, true, false, &viewer, &error)) << error;
        ASSERT_TRUE(prepareFrame(source, 7., full, false, false, &writer, &error)) << error;
        ASSERT_FALSE(viewer.cacheKeyHasTime);
        ASSERT_TRUE(outputKey(viewer) == outputKey(writer));
        ASSERT_NO_FATAL_FAILURE(expectPlanesNotCached(viewer));
        submit(&viewer, RenderScheduler::Priority::Interactive);
        submit(&writer, RenderScheduler::Priority::Background);
        const EffectInstance::RenderRoIRetCode viewerCode = viewer.future->wait();
        const EffectInstance::RenderRoIRetCode writerCode = writer.future->wait();
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, viewerCode);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, writerCode);
        EXPECT_FALSE(control().latchTimedOut.load()) << "the two requests never rendered at once: " << renderState();
        EXPECT_TRUE(control().released.load()) << "the two requests never rendered at once: " << renderState();

        expectRootPlanes(viewer, "viewer");
        expectRootPlanes(writer, "writer");
        expectEntriesRendered(viewer, { full }, "after both");
    }
}
