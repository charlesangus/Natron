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
#include <cstddef>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>
#include <QThread>
#include <QThreadPool>

#include "BaseTest.h"
#include "ContextTestEffects.h"
#include "ContinuationTestEffects.h"
#include "CountingTestEffect.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/FrameArgsOverlay.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GpuPlacement.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const int kPoolSizes[] = { 1, 2, 4 };
const qint64 kFrameTimeoutMs = 30000;
const qint64 kDrainDeadlineMs = 2000;
const int kSourceDelayMs = 40;
const int kRecursiveSum = 36;

const unsigned int kSubsetMask = (1u << 1) | (1u << 3) | (1u << 4) | (1u << 7) | (1u << 10) | (1u << 15);
const int kSubsetSize = 6;
const float kSubsetSum = 1.f + 3.f + 4.f + 7.f + 10.f + 15.f;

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
};

// Shared with the render hook, which outlives a failed assertion of the test body until the hook is reset.
struct AbortState {
    const Node* source = 0;
    RenderScheduler* scheduler = 0;
    FrameRenderContextPtr context;
    AbortableRenderInfoPtr abortInfo;
    std::atomic<bool> abortClaimed { false };
};

const FrameViewRequest*
frameViewOf(const FrameRequestMap& request,
            const NodePtr& node)
{
    FrameRequestMap::const_iterator found = request.find(NodeCtxKey(node, 0));
    if ((found == request.end()) || !found->second) {
        return 0;
    }
    FrameViewPair frameView;
    frameView.time = 1.;
    frameView.view = ViewIdx(0);
    NodeFrameViewRequestData::const_iterator fv = found->second->frames.find(frameView);

    return (fv == found->second->frames.end()) ? 0 : &fv->second;
}

// The level-0 pixels of a canonical region on the square-pixel grid these graphs render on.
RectI
pixelsOf(const RectD& canonical)
{
    return canonical.toPixelEnclosing(0, 1.);
}

int
countNewWork(const std::vector<RequestPassNewWork>& newWork,
             const NodePtr& node,
             const RectD& roi)
{
    const RectI pixels = pixelsOf(roi);
    int count = 0;
    for (const RequestPassNewWork& added : newWork) {
        if ((added.key.node == node) && (added.key.ctxKey == 0) && (added.roi == pixels)) {
            ++count;
        }
    }

    return count;
}

std::vector<float>
readFrame(const ImagePtr& image)
{
    std::vector<float> values;
    const RectI window(0, 0, kCountingTestSize, kCountingTestSize);
    if (!image || (image->getBitDepth() != eImageBitDepthFloat) || !image->getBounds().contains(window)) {
        return values;
    }
    Image::ReadAccess access = image->getReadRights();
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const float* pixel = (const float*)access.pixelAt(x, y);
            if (!pixel) {
                return std::vector<float>();
            }
            values.push_back(pixel[0]);
        }
    }

    return values;
}

} // namespace

class RenderContinuation
    : public BaseTest {
protected:
    RenderContinuation()
        : BaseTest()
        , _scheduler(0)
        , _savedBudget(0)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        CountingTestRegistry::reset();
        ContinuationTestRegistry::reset();
        _scheduler = appPTR->getRenderScheduler();
        _savedBudget = _scheduler->getBytesBudget();
    }

    virtual void TearDown() OVERRIDE
    {
        _scheduler->setBytesBudgetForTests(_savedBudget);
        CountingTestRegistry::reset();
        ContinuationTestRegistry::reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void resetCounters()
    {
        CountingTestRegistry::reset();
        ContinuationTestRegistry::reset();
    }

    void setBool(const NodePtr& node,
                 const char* name,
                 bool value)
    {
        KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    void setInt(const NodePtr& node,
                const char* name,
                int value)
    {
        KnobInt* knob = dynamic_cast<KnobInt*>(node->getKnobByName(name).get());
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    void setDouble(const NodePtr& node,
                   const char* name,
                   double value)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    void buildProbe(unsigned int mask,
                    int delayMs,
                    NodePtr* source,
                    NodePtr* control,
                    NodePtr* probe)
    {
        *source = createNode(QString::fromUtf8(kTestPluginIDContinuationSource));
        *control = createNode(QString::fromUtf8(kTestPluginIDCounting));
        *probe = createNode(QString::fromUtf8(kTestPluginIDProbe));
        ASSERT_TRUE(*source && *control && *probe);
        ASSERT_NO_FATAL_FAILURE(setInt(*source, "delayMs", delayMs));
        ASSERT_NO_FATAL_FAILURE(setDouble(*control, "value", (double)mask));
        connectNodes(*source, *probe, 0, true);
        connectNodes(*control, *probe, 1, true);
    }

    bool prepareFrame(const NodePtr& root,
                      bool canAbort,
                      FrameRun* run,
                      std::string* error)
    {
        const double time = 1.;

        run->abortInfo = AbortableRenderInfo::create(canAbort, 0);
        run->stats = std::make_shared<RenderStats>(false);

        ParallelRenderArgsSetter frameArgs(time,
                                           ViewIdx(0),
                                           false /*isRenderUserInteraction*/,
                                           false /*isSequential*/,
                                           run->abortInfo,
                                           root,
                                           0 /*textureIndex*/,
                                           getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           false /*draftMode*/,
                                           run->stats);
        std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
        const RectD window(0., 0., kCountingTestSize, kCountingTestSize);
        if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0 /*mipmapLevel*/, window, root, *request) == eStatusFailed) {
            *error = "request pass failed";

            return false;
        }
        frameArgs.updateNodesRequest(*request);

        run->context = FrameRenderContext::create(time,
                                                  ViewIdx(0),
                                                  false /*isRenderUserInteraction*/,
                                                  false /*isSequential*/,
                                                  run->abortInfo,
                                                  root,
                                                  0 /*textureIndex*/,
                                                  getApp()->getTimeLine().get(),
                                                  NodePtr(),
                                                  false /*isAnalysis*/,
                                                  false /*draftMode*/,
                                                  run->stats);
        run->context->setRequest(request);
        run->graph = RenderScheduler::buildGraph(run->context, root, time, ViewIdx(0), 0 /*mipmapLevel*/);
        if (run->graph.tasks.empty()) {
            *error = "empty graph";

            return false;
        }

        return true;
    }

    bool waitOrAbort(FrameRun* run)
    {
        QElapsedTimer timer;

        timer.start();
        while (!run->future->isFinished()) {
            if (timer.elapsed() > kFrameTimeoutMs) {
                _scheduler->abort(run->context);
                run->future->wait();

                return false;
            }
            QThread::msleep(1);
        }

        return true;
    }

    EffectInstance::RenderRoIRetCode renderScheduled(const NodePtr& root,
                                                     std::vector<float>* values,
                                                     FrameRun* run = 0)
    {
        FrameRun local;
        FrameRun* frame = run ? run : &local;
        std::string error;
        if (!prepareFrame(root, true, frame, &error)) {
            ADD_FAILURE() << error;

            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        frame->future = _scheduler->submit(frame->context, std::move(frame->graph), RenderScheduler::Priority::Interactive);
        if (!waitOrAbort(frame)) {
            ADD_FAILURE() << "the frame did not finish within " << kFrameTimeoutMs << " ms";

            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        const EffectInstance::RenderRoIRetCode code = frame->future->wait();
        if ((code == EffectInstance::eRenderRoIRetCodeOk) && values) {
            const std::map<ImageLayerDesc, ImagePtr> planes = frame->future->getRootPlanes();
            *values = planes.empty() ? std::vector<float>() : readFrame(planes.begin()->second);
        }

        return code;
    }

    float renderDirectFirstPixel(const NodePtr& root,
                                 bool byPassCache = true)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        const RectI roi(0, 0, kCountingTestSize, kCountingTestSize);
        if (!renderNodePlanesDirect(root, 1., ViewIdx(0), 0 /*mipmapLevel*/, roi, std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error, byPassCache)) {
            return -1.f;
        }
        if (planes.empty() || planes.front().pixels.empty()) {
            return -1.f;
        }

        return planes.front().pixels.front();
    }

    // Polls, since a runnable leaves the pool only after it finished the future its frame waits on.
    void expectPoolDrained()
    {
        QElapsedTimer timer;

        timer.start();
        while (((QThreadPool::globalInstance()->activeThreadCount() > 0) || (_scheduler->getOutstandingRunnables() > 0) || (_scheduler->getReservedBytesForTests() > 0)) && (timer.elapsed() < kDrainDeadlineMs)) {
            QThread::msleep(5);
        }
        EXPECT_EQ(0, _scheduler->getOutstandingRunnables());
        EXPECT_EQ(0u, _scheduler->getReservedBytesForTests());
        EXPECT_EQ(0, QThreadPool::globalInstance()->activeThreadCount());
    }

    // Persistent messages set on a render thread reach the node through the main thread's event loop.
    bool waitForPersistentMessage(const NodePtr& node)
    {
        QElapsedTimer timer;

        timer.start();
        while (!node->hasPersistentMessage() && (timer.elapsed() < kDrainDeadlineMs)) {
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }

        return node->hasPersistentMessage();
    }

    void planThenExtend(const NodePtr& root,
                        const RectD& planned,
                        const RectD& extended,
                        FrameRequestMap* request,
                        std::vector<RequestPassNewWork>* newWork)
    {
        const double time = 1.;
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(false, 0);
        ParallelRenderArgsSetter frameArgs(time,
                                           ViewIdx(0),
                                           false /*isRenderUserInteraction*/,
                                           false /*isSequential*/,
                                           abortInfo,
                                           root,
                                           0 /*textureIndex*/,
                                           getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           false /*draftMode*/,
                                           RenderStatsPtr());
        ASSERT_NE(eStatusFailed, EffectInstance::computeRequestPass(time, ViewIdx(0), 0 /*mipmapLevel*/, planned, root, *request));
        frameArgs.updateNodesRequest(*request);

        RequestPassRoot extension;
        extension.node = root;
        extension.time = time;
        extension.view = ViewIdx(0);
        extension.mipmapLevel = 0;
        extension.roi = extended;
        ASSERT_NE(eStatusFailed, EffectInstance::extendRequestPass(std::vector<RequestPassRoot>(1, extension), *request, newWork));
    }

    RenderScheduler* _scheduler;
    std::size_t _savedBudget;
};

TEST_F(RenderContinuation, IncrementalRequestPassUnionsAndReportsOnlyNewWork)
{
    NodePtr leaf = createNode(QString::fromUtf8(kTestPluginIDCounting));
    NodePtr root = createNode(QString::fromUtf8(kTestPluginIDCounting));
    ASSERT_TRUE(leaf && root);
    connectNodes(leaf, root, 0, true);

    const double time = 1.;
    const RectD left(0., 0., kCountingTestSize / 2, kCountingTestSize);
    const RectD right(kCountingTestSize / 2, 0., kCountingTestSize, kCountingTestSize);
    const RectD whole(0., 0., kCountingTestSize, kCountingTestSize);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(false, 0);
    ParallelRenderArgsSetter frameArgs(time,
                                       ViewIdx(0),
                                       false /*isRenderUserInteraction*/,
                                       false /*isSequential*/,
                                       abortInfo,
                                       root,
                                       0 /*textureIndex*/,
                                       getApp()->getTimeLine().get(),
                                       NodePtr(),
                                       false /*isAnalysis*/,
                                       false /*draftMode*/,
                                       RenderStatsPtr());
    FrameRequestMap request;
    ASSERT_NE(eStatusFailed, EffectInstance::computeRequestPass(time, ViewIdx(0), 0 /*mipmapLevel*/, left, root, request));
    frameArgs.updateNodesRequest(request);
    const std::size_t plannedEntries = request.size();
    for (const NodePtr& node : { root, leaf }) {
        const FrameViewRequest* fv = frameViewOf(request, node);
        ASSERT_TRUE(fv != NULL);
        EXPECT_EQ(pixelsOf(left), fv->finalData.finalPixelRoI);
    }

    RequestPassRoot extension;
    extension.node = root;
    extension.time = time;
    extension.view = ViewIdx(0);
    extension.mipmapLevel = 0;
    extension.roi = right;
    std::vector<RequestPassNewWork> newWork;
    ASSERT_NE(eStatusFailed, EffectInstance::extendRequestPass(std::vector<RequestPassRoot>(1, extension), request, &newWork));

    EXPECT_EQ(plannedEntries, request.size());
    for (const NodePtr& node : { root, leaf }) {
        const FrameViewRequest* fv = frameViewOf(request, node);
        ASSERT_TRUE(fv != NULL);
        EXPECT_EQ(pixelsOf(whole), fv->finalData.finalPixelRoI);
        EXPECT_EQ(1, countNewWork(newWork, node, right));
    }
    EXPECT_EQ(2u, newWork.size());

    newWork.clear();
    extension.roi = RectD(4., 4., 12., 12.);
    ASSERT_NE(eStatusFailed, EffectInstance::extendRequestPass(std::vector<RequestPassRoot>(1, extension), request, &newWork));
    EXPECT_TRUE(newWork.empty());
    for (const NodePtr& node : { root, leaf }) {
        const FrameViewRequest* fv = frameViewOf(request, node);
        ASSERT_TRUE(fv != NULL);
        EXPECT_EQ(pixelsOf(whole), fv->finalData.finalPixelRoI);
    }
}

TEST_F(RenderContinuation, ProbeRendersOnlyTheDataDependentSubset)
{
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, kSourceDelayMs, &source, &control, &probe));

    FrameArgsOverlay::resetStats();
    for (std::size_t p = 0; p < sizeof(kPoolSizes) / sizeof(kPoolSizes[0]); ++p) {
        const int poolSize = kPoolSizes[p];
        SCOPED_TRACE("pool size " + std::to_string(poolSize));
        PoolSizeGuard pool(poolSize);

        ASSERT_NO_FATAL_FAILURE(setBool(probe, "full", false));
        resetCounters();
        std::vector<float> subset;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(probe, &subset));
        ASSERT_FALSE(subset.empty());
        EXPECT_EQ(kSubsetSum, subset.front());
        EXPECT_EQ(kSubsetSize, CountingTestRegistry::renders(source));
        EXPECT_EQ(1, CountingTestRegistry::renders(control));
        EXPECT_EQ(1, ContinuationTestRegistry::continuationCount());
        if (poolSize > 1) {
            EXPECT_GE(CountingTestRegistry::maxConcurrentRenders(), 2);
        }
        expectPoolDrained();

        ASSERT_NO_FATAL_FAILURE(setBool(probe, "full", true));
        resetCounters();
        std::vector<float> full;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(probe, &full));
        EXPECT_EQ(kProbeTestContexts, CountingTestRegistry::renders(source));
        EXPECT_EQ(subset, full);
        expectPoolDrained();
    }
    EXPECT_EQ(0u, FrameArgsOverlay::stats().outOfOrderPops) << "every frame-args scope of a task must end inside the task";
}

TEST_F(RenderContinuation, DirectPullRunsTheContinuationInlineAndMatchesTheTaskGraph)
{
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, 0, &source, &control, &probe));

    resetCounters();
    EXPECT_EQ(kSubsetSum, renderDirectFirstPixel(probe));
    EXPECT_EQ(kSubsetSize, CountingTestRegistry::renders(source));
    EXPECT_EQ(1, ContinuationTestRegistry::continuationCount());

    const std::vector<int> poolSizes(kPoolSizes, kPoolSizes + sizeof(kPoolSizes) / sizeof(kPoolSizes[0]));
    const RectI roi(0, 0, kCountingTestSize, kCountingTestSize);
    for (int requestControl = 0; requestControl < 2; ++requestControl) {
        SCOPED_TRACE(requestControl ? "with control requested" : "subset only");
        ASSERT_NO_FATAL_FAILURE(setBool(probe, "requestControl", requestControl != 0));
        const RenderMismatch mismatch = renderBothWaysDirect(probe, 1., ViewIdx(0), 0 /*mipmapLevel*/, roi, poolSizes);
        EXPECT_FALSE(mismatch.any) << describe(mismatch);
    }

    NodePtr recursive = createNode(QString::fromUtf8(kTestPluginIDRecursiveProbe));
    ASSERT_TRUE(bool(recursive));
    const RenderMismatch mismatch = renderBothWaysDirect(recursive, 1., ViewIdx(0), 0 /*mipmapLevel*/, roi, poolSizes);
    EXPECT_FALSE(mismatch.any) << describe(mismatch);
}

TEST_F(RenderContinuation, AbortDuringTheExtensionSkipsTheContinuation)
{
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, 0, &source, &control, &probe));

    for (std::size_t p = 0; p < sizeof(kPoolSizes) / sizeof(kPoolSizes[0]); ++p) {
        const int poolSize = kPoolSizes[p];
        SCOPED_TRACE("pool size " + std::to_string(poolSize));
        PoolSizeGuard pool(poolSize);
        resetCounters();

        FrameRun run;
        std::string error;
        ASSERT_TRUE(prepareFrame(probe, true, &run, &error)) << error;

        std::shared_ptr<AbortState> state = std::make_shared<AbortState>();
        state->source = source.get();
        state->scheduler = _scheduler;
        state->context = run.context;
        state->abortInfo = run.abortInfo;
        CountingTestRegistry::setRenderHook([state](const Node* node) {
            if (node != state->source) {
                return;
            }
            bool expected = false;
            if (state->abortClaimed.compare_exchange_strong(expected, true)) {
                state->abortInfo->setAborted();
                state->scheduler->abort(state->context);
            }
        });

        run.future = _scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);
        ASSERT_TRUE(waitOrAbort(&run)) << "the frame did not finish within " << kFrameTimeoutMs << " ms";
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, run.future->wait());
        CountingTestRegistry::setRenderHook(CountingTestRegistry::RenderHook());

        EXPECT_TRUE(state->abortClaimed.load()) << "no extension task rendered";
        EXPECT_TRUE(run.future->getRootPlanes().empty());
        EXPECT_EQ(0, ContinuationTestRegistry::continuationCount());
        EXPECT_LE(CountingTestRegistry::renders(source), poolSize);
        expectPoolDrained();
        EXPECT_EQ(0, _scheduler->getFramesInFlight(run.abortInfo));
    }
}

// The probe stands for a slow read of an input that polls aborted(): an abort while it reads reaches it from the probe's
// thread, so the frame ends well before the read would have.
TEST_F(RenderContinuation, AbortDuringASlowProbeReadEndsTheFrameQuickly)
{
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, 0, &source, &control, &probe));
    const qint64 abortedWithinMs = 2000;

    for (std::size_t p = 0; p < sizeof(kPoolSizes) / sizeof(kPoolSizes[0]); ++p) {
        const int poolSize = kPoolSizes[p];
        SCOPED_TRACE("pool size " + std::to_string(poolSize));
        PoolSizeGuard pool(poolSize);
        resetCounters();
        ContinuationTestRegistry::setProbeWaitsForAbort(true);

        FrameRun run;
        std::string error;
        ASSERT_TRUE(prepareFrame(probe, true, &run, &error)) << error;
        run.future = _scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);

        QElapsedTimer timer;
        timer.start();
        while (!ContinuationTestRegistry::probeWaitingForAbort() && !run.future->isFinished() && (timer.elapsed() < kFrameTimeoutMs)) {
            QThread::msleep(1);
        }
        ASSERT_TRUE(ContinuationTestRegistry::probeWaitingForAbort()) << "the probe did not run";
        QElapsedTimer sinceAbort;
        sinceAbort.start();
        run.abortInfo->setAborted();
        _scheduler->abort(run.context);
        ASSERT_TRUE(waitOrAbort(&run)) << "the frame did not finish within " << kFrameTimeoutMs << " ms";
        const qint64 elapsed = sinceAbort.elapsed();
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, run.future->wait());

        EXPECT_TRUE(ContinuationTestRegistry::probeSawAbort()) << "aborted() stayed false in the probe";
        EXPECT_LT(elapsed, abortedWithinMs);
        EXPECT_TRUE(run.future->getRootPlanes().empty());
        EXPECT_EQ(0, ContinuationTestRegistry::continuationCount());
        expectPoolDrained();
        EXPECT_EQ(0, _scheduler->getFramesInFlight(run.abortInfo));
    }
}

TEST_F(RenderContinuation, RecursionReachesTheDepthLimitAndFailsPastIt)
{
    ASSERT_EQ(8, EffectInstance::kMaxRenderContinuationDepth);
    NodePtr recursive = createNode(QString::fromUtf8(kTestPluginIDRecursiveProbe));
    ASSERT_TRUE(bool(recursive));

    for (std::size_t p = 0; p < sizeof(kPoolSizes) / sizeof(kPoolSizes[0]); ++p) {
        SCOPED_TRACE("pool size " + std::to_string(kPoolSizes[p]));
        PoolSizeGuard pool(kPoolSizes[p]);

        ASSERT_NO_FATAL_FAILURE(setInt(recursive, "depth", EffectInstance::kMaxRenderContinuationDepth));
        recursive->clearPersistentMessage(false);
        resetCounters();
        std::vector<float> values;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(recursive, &values));
        ASSERT_FALSE(values.empty());
        EXPECT_EQ((float)kRecursiveSum, values.front());
        EXPECT_EQ(EffectInstance::kMaxRenderContinuationDepth + 1, CountingTestRegistry::renders(recursive));
        EXPECT_EQ(EffectInstance::kMaxRenderContinuationDepth, ContinuationTestRegistry::continuationCount());
        expectPoolDrained();

        ASSERT_NO_FATAL_FAILURE(setInt(recursive, "depth", EffectInstance::kMaxRenderContinuationDepth + 1));
        resetCounters();
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, renderScheduled(recursive, 0));
        EXPECT_EQ(0, ContinuationTestRegistry::continuationCount());
        EXPECT_TRUE(waitForPersistentMessage(recursive));
        expectPoolDrained();
    }

    ASSERT_NO_FATAL_FAILURE(setInt(recursive, "depth", EffectInstance::kMaxRenderContinuationDepth));
    recursive->clearPersistentMessage(false);
    EXPECT_EQ((float)kRecursiveSum, renderDirectFirstPixel(recursive));

    ASSERT_NO_FATAL_FAILURE(setInt(recursive, "depth", EffectInstance::kMaxRenderContinuationDepth + 1));
    resetCounters();
    EXPECT_EQ(-1.f, renderDirectFirstPixel(recursive));
    EXPECT_EQ(0, ContinuationTestRegistry::continuationCount());
    EXPECT_TRUE(waitForPersistentMessage(recursive));
}

TEST_F(RenderContinuation, ExtensionOfPlannedWorkOnlyReusesIt)
{
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(0u, 0, &source, &control, &probe));
    ASSERT_NO_FATAL_FAILURE(setBool(probe, "requestControl", true));

    for (std::size_t p = 0; p < sizeof(kPoolSizes) / sizeof(kPoolSizes[0]); ++p) {
        SCOPED_TRACE("pool size " + std::to_string(kPoolSizes[p]));
        PoolSizeGuard pool(kPoolSizes[p]);
        resetCounters();

        FrameRun run;
        std::vector<float> values;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(probe, &values, &run));
        ASSERT_FALSE(values.empty());
        EXPECT_EQ(0.f, values.front());
        EXPECT_EQ(1, CountingTestRegistry::renders(control));
        EXPECT_EQ(0, CountingTestRegistry::renders(source));
        EXPECT_EQ(1, ContinuationTestRegistry::continuationCount());
        EXPECT_EQ(0, run.stats->getUnplannedPulls());
        expectPoolDrained();
    }
}

TEST_F(RenderContinuation, BudgetLimitedFrameWithAnExtensionCompletes)
{
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, 0, &source, &control, &probe));

    FrameRun measure;
    std::vector<float> values;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(probe, &values, &measure));
    const std::map<ImageLayerDesc, ImagePtr> planes = measure.future->getRootPlanes();
    ASSERT_FALSE(planes.empty());
    ASSERT_TRUE(bool(planes.begin()->second));
    const std::size_t oneOutput = planes.begin()->second->size();
    ASSERT_GT(oneOutput, 0u);

    for (std::size_t p = 0; p < sizeof(kPoolSizes) / sizeof(kPoolSizes[0]); ++p) {
        SCOPED_TRACE("pool size " + std::to_string(kPoolSizes[p]));
        PoolSizeGuard pool(kPoolSizes[p]);
        _scheduler->setBytesBudgetForTests(oneOutput);
        resetCounters();

        values.clear();
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(probe, &values));
        ASSERT_FALSE(values.empty());
        EXPECT_EQ(kSubsetSum, values.front());
        EXPECT_EQ(kSubsetSize, CountingTestRegistry::renders(source));
        EXPECT_EQ(1, ContinuationTestRegistry::continuationCount());
        expectPoolDrained();
    }
}

TEST_F(RenderContinuation, ContinuationNodeStaysOnTheCpuAndProbes)
{
    ContinuationTestRegistry::setProbeClaimsGpu(true);
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, 0, &source, &control, &probe));

    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(probe->getEffectInstance().get());
    ASSERT_TRUE(native != nullptr);
    ASSERT_TRUE(bool(native->opKind()));
    ASSERT_TRUE(native->canRenderOnGpu(GpuQuery()));

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(probe, true, &run, &error)) << error;
    const PlacementInputs inputs = makeRenderPlacementInputs(run.context);
    ASSERT_TRUE(bool(inputs.canRenderOnGpu));
    bool found = false;
    for (const FrameGraph::Task& task : run.graph.tasks) {
        if (task.key.node != probe) {
            continue;
        }
        found = true;
        GpuRefusal refusal;
        refusal.reason = FrameGraph::PlacementReason::None;
        EXPECT_FALSE(inputs.canRenderOnGpu(task, &refusal));
        EXPECT_EQ(FrameGraph::PlacementReason::NoGpuPath, refusal.reason);
        EXPECT_FALSE(refusal.detail.empty());
    }
    EXPECT_TRUE(found);

    resetCounters();
    ContinuationTestRegistry::setProbeClaimsGpu(true);
    std::vector<float> values;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(probe, &values));
    EXPECT_GT(ContinuationTestRegistry::probeCount(), 0);
    EXPECT_EQ(1, ContinuationTestRegistry::continuationCount());
    expectPoolDrained();
}

// A node whose GPU path renders after its continuation is a GPU candidate, and placement keeps every task it
// depends on out of its region, so they are rendered before the scheduler probes it.
TEST_F(RenderContinuation, ContinuationNodeWithAGpuContinuationIsAGpuCandidate)
{
    ContinuationTestRegistry::setProbeClaimsGpu(true);
    ContinuationTestRegistry::setProbeSupportsGpuContinuation(true);
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, 0, &source, &control, &probe));

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(probe, true, &run, &error)) << error;
    const PlacementInputs inputs = makeRenderPlacementInputs(run.context);
    ASSERT_TRUE(bool(inputs.canRenderOnGpu));
    int probeTask = -1;
    for (std::size_t t = 0; t < run.graph.tasks.size(); ++t) {
        const FrameGraph::Task& task = run.graph.tasks[t];
        if (task.key.node != probe) {
            continue;
        }
        probeTask = (int)t;
        GpuRefusal refusal;
        refusal.reason = FrameGraph::PlacementReason::None;
        EXPECT_TRUE(inputs.canRenderOnGpu(task, &refusal)) << refusal.detail;
    }
    ASSERT_GE(probeTask, 0);

    placeGraph(run.graph, inputs);
    const FrameGraph::Task& placed = run.graph.tasks[probeTask];
    if (placed.regionId >= 0) {
        for (int dependency : placed.dependencies) {
            EXPECT_NE(placed.regionId, run.graph.tasks[dependency].regionId) << "dependency " << dependency;
        }
    }
}

namespace {

// What a stand-in region body saw, shared with it since the scheduler may hold it past a failed assertion.
struct RegionBodySeen {
    std::mutex mutex;
    int runs = 0;
    int continuationMember = -1;
    std::shared_ptr<const void> continuationState;
};

// Renders the members of a region on the CPU in order, standing in for the device.
EffectInstance::RenderRoIRetCode
renderRegionMembersOnCpu(const FrameRenderContextPtr& context,
                         const FrameGraph& graph,
                         int regionIndex,
                         std::map<ImageLayerDesc, ImagePtr>* rootPlanes)
{
    const FrameGraph::Region& region = graph.regions[regionIndex];
    FrameStore& store = context->getStore();

    for (std::size_t i = 0; i < region.members.size(); ++i) {
        const FrameGraph::Task& task = graph.tasks[region.members[i]];
        EffectInstancePtr effect = task.key.node->getEffectInstance();
        const FrameGraph::Task& caller = task.consumerTasks.empty() ? task : graph.tasks[task.consumerTasks.front()];
        EffectInstancePtr callerEffect = caller.key.node->getEffectInstance();
        EffectInstance::RenderRoIArgs args(task.key.time,
                                           RenderScale::fromMipmapLevel(task.key.mipmapLevel),
                                           task.key.mipmapLevel,
                                           task.key.view,
                                           false /*byPassCache*/,
                                           task.roi,
                                           RectD(),
                                           task.components,
                                           task.bitdepth,
                                           false /*calledFromGetImage*/,
                                           callerEffect.get(),
                                           eStorageModeRAM,
                                           caller.key.time);
        std::map<ImageLayerDesc, ImagePtr> planes;
        const EffectInstance::RenderRoIRetCode code = effect->renderRoI(args, &planes);
        if (code != EffectInstance::eRenderRoIRetCodeOk) {
            return code;
        }
        for (int dependency : task.dependencies) {
            if (graph.tasks[dependency].regionId == regionIndex) {
                store.release(graph.tasks[dependency].key);
            }
        }
        if (task.consumerTasks.empty()) {
            *rootPlanes = planes;
        } else {
            store.put(task.key, planes, task.renderedRoI, task.consumers);
        }
    }

    return EffectInstance::eRenderRoIRetCodeOk;
}

// Restores the scheduler's region body on scope exit.
class RegionBodyGuard {
public:
    explicit RegionBodyGuard(RenderScheduler* scheduler)
        : _scheduler(scheduler)
        , _saved(scheduler->getRegionBody())
    {
    }

    ~RegionBodyGuard()
    {
        _scheduler->setRegionBody(_saved);
    }

    RegionBodyGuard(const RegionBodyGuard&) = delete;
    RegionBodyGuard& operator=(const RegionBodyGuard&) = delete;

private:
    RenderScheduler* _scheduler;
    RenderScheduler::RegionBody _saved;
};

void
installSeeingRegionBody(RenderScheduler* scheduler,
                        const std::shared_ptr<RegionBodySeen>& seen)
{
    scheduler->setRegionBody([seen](const FrameRenderContextPtr& context,
                                    const FrameGraph& graph,
                                    int region,
                                    const RenderScheduler::CpuFallbackLease& /*leaseCpu*/,
                                    std::map<ImageLayerDesc, ImagePtr>* rootPlanes,
                                    RenderScheduler::RegionReport* report) {
        {
            std::lock_guard<std::mutex> lock(seen->mutex);
            ++seen->runs;
            seen->continuationMember = report->continuationMember;
            seen->continuationState = report->continuationState;
        }

        return renderRegionMembersOnCpu(context, graph, region, rootPlanes);
    });
}

} // namespace

// The host state the probe returns reaches the region that renders the probed node.
TEST_F(RenderContinuation, ProbeStateReachesTheRegion)
{
    ContinuationTestRegistry::setProbeClaimsGpu(true);
    ContinuationTestRegistry::setProbeSupportsGpuContinuation(true);
    const std::shared_ptr<const int> state = std::make_shared<const int>(42);
    ContinuationTestRegistry::setProbeState(state);
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, 0, &source, &control, &probe));

    RegionBodyGuard bodyGuard(_scheduler);
    std::shared_ptr<RegionBodySeen> seen = std::make_shared<RegionBodySeen>();
    installSeeingRegionBody(_scheduler, seen);

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(probe, true, &run, &error)) << error;
    PlacementInputs inputs;
    const Node* probeNode = probe.get();
    inputs.canRenderOnGpu = [probeNode](const FrameGraph::Task& task, GpuRefusal*) {
        return task.key.node.get() == probeNode;
    };
    placeGraph(run.graph, inputs);
    ASSERT_EQ(1u, run.graph.regions.size());

    run.future = _scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);
    ASSERT_TRUE(waitOrAbort(&run));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, run.future->wait());
    const std::map<ImageLayerDesc, ImagePtr> planes = run.future->getRootPlanes();
    ASSERT_FALSE(planes.empty());
    const std::vector<float> values = readFrame(planes.begin()->second);
    ASSERT_FALSE(values.empty());
    EXPECT_EQ(kSubsetSum, values.front());
    {
        std::lock_guard<std::mutex> lock(seen->mutex);
        EXPECT_EQ(1, seen->runs);
        EXPECT_EQ(0, seen->continuationMember);
        EXPECT_EQ(state.get(), seen->continuationState.get());
    }
    EXPECT_EQ(1, ContinuationTestRegistry::continuationCount());
    expectPoolDrained();
}

// Declared unread, Control joins the probe's region; the probe still reading it fails the frame with a message, and
// neither Control nor the region renders.
TEST_F(RenderContinuation, ProbeReadingAnUndeclaredRegionMemberFailsTheFrame)
{
    ContinuationTestRegistry::setProbeClaimsGpu(true);
    ContinuationTestRegistry::setProbeSupportsGpuContinuation(true);
    ContinuationTestRegistry::setProbeDeclaresControlUnread(true);
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, 0, &source, &control, &probe));

    RegionBodyGuard bodyGuard(_scheduler);
    std::shared_ptr<RegionBodySeen> seen = std::make_shared<RegionBodySeen>();
    installSeeingRegionBody(_scheduler, seen);

    FrameRun run;
    std::string error;
    ASSERT_TRUE(prepareFrame(probe, true, &run, &error)) << error;
    PlacementInputs inputs;
    const Node* probeNode = probe.get();
    const Node* controlNode = control.get();
    inputs.canRenderOnGpu = [probeNode, controlNode](const FrameGraph::Task& task, GpuRefusal*) {
        return (task.key.node.get() == probeNode) || (task.key.node.get() == controlNode);
    };
    placeGraph(run.graph, inputs);
    int probeRegion = -2;
    int controlRegion = -3;
    for (const FrameGraph::Task& task : run.graph.tasks) {
        if (task.key.node == probe) {
            probeRegion = task.regionId;
        } else if (task.key.node == control) {
            controlRegion = task.regionId;
        }
    }
    ASSERT_GE(probeRegion, 0);
    ASSERT_EQ(probeRegion, controlRegion);

    run.future = _scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);
    ASSERT_TRUE(waitOrAbort(&run));
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, run.future->wait());
    EXPECT_TRUE(waitForPersistentMessage(probe));
    EXPECT_EQ(0, CountingTestRegistry::renders(control));
    {
        std::lock_guard<std::mutex> lock(seen->mutex);
        EXPECT_EQ(0, seen->runs);
    }
    EXPECT_EQ(0, ContinuationTestRegistry::continuationCount());
    expectPoolDrained();
}

TEST_F(RenderContinuation, IncrementalRequestPassReportsOnlyTheUncoveredPartOfAnOverlap)
{
    NodePtr leaf = createNode(QString::fromUtf8(kTestPluginIDCounting));
    NodePtr root = createNode(QString::fromUtf8(kTestPluginIDCounting));
    ASSERT_TRUE(leaf && root);
    connectNodes(leaf, root, 0, true);

    const double size = kCountingTestSize;
    {
        SCOPED_TRACE("overlapping on one side");
        FrameRequestMap request;
        std::vector<RequestPassNewWork> newWork;
        ASSERT_NO_FATAL_FAILURE(planThenExtend(root, RectD(0., 0., size / 2, size), RectD(size / 4, 0., 3 * size / 4, size), &request, &newWork));
        for (const NodePtr& node : { root, leaf }) {
            const FrameViewRequest* fv = frameViewOf(request, node);
            ASSERT_TRUE(fv != NULL);
            EXPECT_EQ(pixelsOf(RectD(0., 0., 3 * size / 4, size)), fv->finalData.finalPixelRoI);
            EXPECT_EQ(1, countNewWork(newWork, node, RectD(size / 2, 0., 3 * size / 4, size)));
        }
        EXPECT_EQ(2u, newWork.size());
    }
    {
        SCOPED_TRACE("enclosing the planned region");
        const RectD centre(size / 4, size / 4, 3 * size / 4, 3 * size / 4);
        FrameRequestMap request;
        std::vector<RequestPassNewWork> newWork;
        ASSERT_NO_FATAL_FAILURE(planThenExtend(root, centre, RectD(0., 0., size, size), &request, &newWork));
        for (const NodePtr& node : { root, leaf }) {
            const FrameViewRequest* fv = frameViewOf(request, node);
            ASSERT_TRUE(fv != NULL);
            EXPECT_EQ(pixelsOf(RectD(0., 0., size, size)), fv->finalData.finalPixelRoI);
            EXPECT_EQ(1, countNewWork(newWork, node, RectD(0., 0., size, centre.y1)));
            EXPECT_EQ(1, countNewWork(newWork, node, RectD(0., centre.y2, size, size)));
            EXPECT_EQ(1, countNewWork(newWork, node, RectD(0., centre.y1, centre.x1, centre.y2)));
            EXPECT_EQ(1, countNewWork(newWork, node, RectD(centre.x2, centre.y1, size, centre.y2)));
        }
        EXPECT_EQ(8u, newWork.size());
    }
}

// Each render of a varying control yields another mask, so the outputs match only when the probe and the render read
// the control from one render, as the task graph does.
TEST_F(RenderContinuation, DirectProbeAndRenderReadTheOneRenderOfAVaryingControl)
{
    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDContinuationSource));
    NodePtr control = createNode(QString::fromUtf8(kTestPluginIDContinuationSource));
    NodePtr probe = createNode(QString::fromUtf8(kTestPluginIDProbe));
    ASSERT_TRUE(source && control && probe);
    ASSERT_NO_FATAL_FAILURE(setDouble(control, "value", 2.));
    ASSERT_NO_FATAL_FAILURE(setBool(control, "varying", true));
    connectNodes(source, probe, 0, true);
    connectNodes(control, probe, 1, true);

    resetCounters();
    const float direct = renderDirectFirstPixel(probe);
    EXPECT_EQ(1.f, direct);
    EXPECT_EQ(1, CountingTestRegistry::renders(control));
    EXPECT_EQ(1, ContinuationTestRegistry::continuationCount());

    for (std::size_t p = 0; p < sizeof(kPoolSizes) / sizeof(kPoolSizes[0]); ++p) {
        SCOPED_TRACE("pool size " + std::to_string(kPoolSizes[p]));
        PoolSizeGuard pool(kPoolSizes[p]);
        resetCounters();

        std::vector<float> values;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(probe, &values));
        ASSERT_FALSE(values.empty());
        EXPECT_EQ(direct, values.front());
        EXPECT_EQ(1, CountingTestRegistry::renders(control));
        expectPoolDrained();
    }
}

TEST_F(RenderContinuation, CachedContinuationNodeIsNotProbedInAnExtension)
{
    NodePtr recursive = createNode(QString::fromUtf8(kTestPluginIDRecursiveProbe));
    NodePtr control = createNode(QString::fromUtf8(kTestPluginIDCounting));
    NodePtr probe = createNode(QString::fromUtf8(kTestPluginIDProbe));
    ASSERT_TRUE(recursive && control && probe);
    ASSERT_NO_FATAL_FAILURE(setInt(recursive, "depth", 1));
    ASSERT_NO_FATAL_FAILURE(setBool(recursive, "cacheOutput", true));
    ASSERT_NO_FATAL_FAILURE(setDouble(control, "value", 1.));
    connectNodes(recursive, probe, 0, true);
    connectNodes(control, probe, 1, true);

    std::vector<float> uncached;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(probe, &uncached));
    ASSERT_FALSE(uncached.empty());
    EXPECT_EQ(1.f, uncached.front());
    expectPoolDrained();

    for (std::size_t p = 0; p < sizeof(kPoolSizes) / sizeof(kPoolSizes[0]); ++p) {
        SCOPED_TRACE("pool size " + std::to_string(kPoolSizes[p]));
        PoolSizeGuard pool(kPoolSizes[p]);
        resetCounters();

        std::vector<float> values;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderScheduled(probe, &values));
        EXPECT_EQ(uncached, values);
        EXPECT_EQ(0, CountingTestRegistry::renders(recursive));
        EXPECT_EQ(1, ContinuationTestRegistry::probeCount());
        EXPECT_EQ(1, ContinuationTestRegistry::continuationCount());
        expectPoolDrained();
    }

    resetCounters();
    EXPECT_EQ(uncached.front(), renderDirectFirstPixel(probe, false /*byPassCache*/));
    EXPECT_EQ(0, CountingTestRegistry::renders(recursive));
    EXPECT_EQ(1, ContinuationTestRegistry::probeCount());
}

TEST_F(RenderContinuation, ContinuationCaptureCallingTheSchedulerOnDestructionSurvivesAnAbort)
{
    NodePtr source, control, probe;
    ASSERT_NO_FATAL_FAILURE(buildProbe(kSubsetMask, 0, &source, &control, &probe));

    for (std::size_t p = 0; p < sizeof(kPoolSizes) / sizeof(kPoolSizes[0]); ++p) {
        const int poolSize = kPoolSizes[p];
        SCOPED_TRACE("pool size " + std::to_string(poolSize));
        PoolSizeGuard pool(poolSize);
        resetCounters();

        FrameRun run;
        std::string error;
        ASSERT_TRUE(prepareFrame(probe, true, &run, &error)) << error;

        std::shared_ptr<AbortState> state = std::make_shared<AbortState>();
        state->source = source.get();
        state->scheduler = _scheduler;
        state->context = run.context;
        state->abortInfo = run.abortInfo;
        CountingTestRegistry::setRenderHook([state](const Node* node) {
            if (node != state->source) {
                return;
            }
            bool expected = false;
            if (state->abortClaimed.compare_exchange_strong(expected, true)) {
                state->abortInfo->setAborted();
                state->scheduler->abort(state->context);
            }
        });

        // The call runs on a thread of its own, so that a destructor run under the scheduler's mutex fails the test
        // after the deadline instead of deadlocking it.
        std::shared_ptr<std::atomic<int>> destroyed = std::make_shared<std::atomic<int>>(0);
        std::shared_ptr<std::atomic<int>> calledBack = std::make_shared<std::atomic<int>>(0);
        RenderScheduler* scheduler = _scheduler;
        AbortableRenderInfoPtr abortInfo = run.abortInfo;
        ContinuationTestRegistry::setContinuationCapture([scheduler, abortInfo, destroyed, calledBack]() {
            return std::shared_ptr<void>(new int(0), [scheduler, abortInfo, destroyed, calledBack](void* p) {
                delete static_cast<int*>(p);
                std::shared_ptr<std::atomic<bool>> returned = std::make_shared<std::atomic<bool>>(false);
                std::thread([scheduler, abortInfo, returned]() {
                    (void)scheduler->getFramesInFlight(abortInfo);
                    returned->store(true);
                }).detach();
                QElapsedTimer timer;
                timer.start();
                while (!returned->load() && (timer.elapsed() < kDrainDeadlineMs)) {
                    QThread::msleep(1);
                }
                if (returned->load()) {
                    ++*calledBack;
                }
                ++*destroyed;
            });
        });

        run.future = _scheduler->submit(run.context, std::move(run.graph), RenderScheduler::Priority::Interactive);
        ASSERT_TRUE(waitOrAbort(&run)) << "the frame did not finish within " << kFrameTimeoutMs << " ms";
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, run.future->wait());
        CountingTestRegistry::setRenderHook(CountingTestRegistry::RenderHook());
        ContinuationTestRegistry::setContinuationCapture(ContinuationTestRegistry::CaptureFactory());

        EXPECT_TRUE(state->abortClaimed.load()) << "no extension task rendered";
        expectPoolDrained();
        EXPECT_EQ(1, destroyed->load());
        EXPECT_EQ(1, calledBack->load());
        EXPECT_EQ(0, ContinuationTestRegistry::continuationCount());
        EXPECT_EQ(0, _scheduler->getFramesInFlight(run.abortInfo));
    }
}
