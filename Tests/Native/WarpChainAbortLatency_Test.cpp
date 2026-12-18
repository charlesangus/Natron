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

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheStress.h"
#include "NativeParity.h"
#include "RenderBothWays.h"
#include "SplineWarpTestCurves.h"
#include "TestWatchdog.h"

#include "Engine/AbortPollHook.h"
#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/Nodes/Transform/STMap.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpCache.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/RotoContext.h"
#include "Engine/TLSHolder.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// Between the shapes' two keys, so the masks are interpolated.
const double kRenderTime = 4.;
constexpr int kWidth = 2048;
constexpr int kHeight = 1080;
// RotoFeatherRaster's rows of a cell between two abort checks.
constexpr int kFeatherRowsPerAbortCheck = 16;
// The whole-frame cases time and abort their renders on this many threads on every machine, as the
// share of a render each thread runs between two polls grows with the thread count.
constexpr int kWholeFrameThreads = 2;
constexpr double kWholeFrameScale = 0.5;
const int kWholeFrameShapeCount = 12;
// A whole-frame render is aborted this far into its unaborted time, and has to return within
// kMaxLatencyShare of that time. A render that ignored the abort would run on for the rest of it,
// so the bound stays a clear margin short of that.
constexpr double kAbortAtFraction = 0.2;
constexpr double kMaxLatencyShare = 0.25;
constexpr double kIgnoredAbortMargin = 3.;
static_assert(kMaxLatencyShare * kIgnoredAbortMargin <= 1. - kAbortAtFraction,
              "a render that ignores the abort must run on for several times the latency bound");
// An abort that lands before target's own loop is sent again later, up to this far into the
// unaborted time: setup ahead of the loop takes a larger share of a render on a loaded machine.
constexpr double kLatestAbortFraction = 0.5;
constexpr double kAbortDelayGrowth = 1.5;
constexpr int kAbortAttempts = 5;
static_assert(2. * kMaxLatencyShare <= 1. - kLatestAbortFraction,
              "a render that ignores the latest abort must still run on for twice the latency bound");
// The unaborted time is the shortest of this many renders, as load only ever slows a render down.
constexpr int kTimedRuns = 2;
// How long an aborted render may take to return before the test gives up on it.
const std::chrono::seconds kGuard(30);
// How long an unaborted whole-frame render of a debug build on a loaded machine may take.
const std::chrono::seconds kUnabortedGuard(300);
// The SplineWarp field steps: the warm-up, each timed render and the aborted one need a field the
// node has not built yet, so each uses its own.
const double kWarmFieldResolution = 9.;
const double kTimedFieldResolutions[kTimedRuns] = { 8.5, 8.25 };
const double kAbortedFieldResolution = 8.;

std::list<ImageLayerDesc>
rgba()
{
    return std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents());
}

struct Chain {
    NodePtr plate;
    NodePtr roto;
    NodePtr lens;
    NodePtr warp;
    NodePtr uvPlate;
    NodePtr uv;
    NodePtr stmap;
};

struct AbortOutcome {
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
    double latencyMs = 0.;
    std::chrono::steady_clock::time_point abortedAt;
    // The render returned before the abort was sent, so the abort landed nowhere.
    bool finishedFirst = false;
    // How long the render took, when it finished first.
    double renderMs = 0.;
    bool timedOut = false;
};

// node over window as the viewer asks for it, under abortInfo. byPassCache is not node's alone:
// every node upstream drops its cache entry and renders again too.
EffectInstance::RenderRoIRetCode
renderAbortable(const NodePtr& node,
                const RectI& window,
                const AbortableRenderInfoPtr& abortInfo,
                bool byPassCache)
{
    ParallelRenderArgsSetter frameArgs(kRenderTime,
                                       ViewIdx(0),
                                       true /*isRenderUserInteraction*/,
                                       false /*isSequential*/,
                                       abortInfo,
                                       node,
                                       0 /*textureIndex*/,
                                       node->getApp()->getTimeLine().get(),
                                       NodePtr(),
                                       false /*isAnalysis*/,
                                       false /*draftMode*/,
                                       RenderStatsPtr());
    const EffectInstancePtr effect = node->getEffectInstance();
    const RectD canonicalWindow = window.toCanonical_noClipping(0, effect->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
    FrameRequestMap request;

    if (EffectInstance::computeRequestPass(kRenderTime, ViewIdx(0), 0, canonicalWindow, node, request) == eStatusFailed) {
        return abortInfo->isAborted() ? EffectInstance::eRenderRoIRetCodeAborted : EffectInstance::eRenderRoIRetCodeFailed;
    }
    frameArgs.updateNodesRequest(request);
    EffectInstance::RenderRoIArgs args(kRenderTime,
                                       RenderScale::identity,
                                       0 /*mipmapLevel*/,
                                       ViewIdx(0),
                                       byPassCache,
                                       window,
                                       RectD(),
                                       rgba(),
                                       eImageBitDepthFloat,
                                       false /*calledFromGetImage*/,
                                       0 /*caller*/,
                                       eStorageModeRAM,
                                       kRenderTime);
    std::map<ImageLayerDesc, ImagePtr> planes;

    return effect->renderRoI(args, &planes);
}

// renderAbortable() on a thread of its own, whose thread budget is set to threadBudget when that is
// positive.
class RenderThread {
public:
    RenderThread(const NodePtr& node,
                 const RectI& window,
                 const AbortableRenderInfoPtr& abortInfo,
                 int threadBudget,
                 bool byPassCache)
        : _shared(std::make_shared<Shared>())
    {
        const std::shared_ptr<Shared> shared = _shared;
        _thread = std::thread([shared, node, window, abortInfo, threadBudget, byPassCache]() {
            std::unique_ptr<AppTLS::ThreadBudgetScope> budget;
            if (threadBudget > 0) {
                budget.reset(new AppTLS::ThreadBudgetScope(threadBudget));
            }
            EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
            try {
                code = renderAbortable(node, window, abortInfo, byPassCache);
            } catch (...) {
                code = EffectInstance::eRenderRoIRetCodeFailed;
            }
            std::lock_guard<std::mutex> l(shared->mutex);
            shared->code = code;
            shared->returnedAt = std::chrono::steady_clock::now();
            shared->done = true;
            shared->changed.notify_all();
        });
    }

    RenderThread(const RenderThread&) = delete;
    RenderThread& operator=(const RenderThread&) = delete;

    // A render that never returns still uses the project, which the next test resets, so it is
    // joined rather than left running; the watchdog turns a render that never returns into a
    // process abort with every thread's stack.
    ~RenderThread()
    {
        if (!waitFor(std::chrono::milliseconds(0))) {
            TestWatchdog watchdog;
            watchdog.start((int)kGuard.count());
            TestWatchdog::setPhase("joining a render that did not return after its abort");
            _thread.join();
            TestWatchdog::setPhase("start");

            return;
        }
        _thread.join();
    }

    // Whether the render returned within timeout.
    template <typename Duration>
    bool waitFor(const Duration& timeout)
    {
        std::unique_lock<std::mutex> l(_shared->mutex);

        return _shared->changed.wait_for(l, timeout, [this]() { return _shared->done; });
    }

    EffectInstance::RenderRoIRetCode code()
    {
        std::lock_guard<std::mutex> l(_shared->mutex);

        return _shared->code;
    }

    std::chrono::steady_clock::time_point returnedAt()
    {
        std::lock_guard<std::mutex> l(_shared->mutex);

        return _shared->returnedAt;
    }

private:
    struct Shared {
        std::mutex mutex;
        std::condition_variable changed;
        bool done = false;
        EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
        std::chrono::steady_clock::time_point returnedAt;
    };

    std::shared_ptr<Shared> _shared;
    std::thread _thread;
};

// Renders node through the cache and aborts it delayMs after the render started, the way the GUI
// aborts a viewer render; the latency runs from the abort to the render's return.
AbortOutcome
renderAndAbort(const NodePtr& node,
               const RectI& window,
               int threadBudget,
               double delayMs)
{
    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    AbortOutcome outcome;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    RenderThread render(node, window, abortInfo, threadBudget, false);

    if (render.waitFor(std::chrono::duration<double, std::milli>(delayMs))) {
        outcome.finishedFirst = true;
        outcome.code = render.code();
        outcome.renderMs = std::chrono::duration<double, std::milli>(render.returnedAt() - start).count();

        return outcome;
    }
    const std::chrono::steady_clock::time_point abortedAt = std::chrono::steady_clock::now();
    outcome.abortedAt = abortedAt;
    abortInfo->setAborted();
    if (!render.waitFor(kGuard)) {
        ADD_FAILURE() << node->getScriptName_mt_safe() << " did not return within " << kGuard.count() << " s of the abort";
        outcome.timedOut = true;

        return outcome;
    }
    outcome.code = render.code();
    outcome.latencyMs = std::chrono::duration<double, std::milli>(render.returnedAt() - abortedAt).count();

    return outcome;
} // renderAndAbort

// The CPU renders of node's inputs since the last call; an input the cache served counts none.
int
takeInputExecutions(const NodePtr& node)
{
    int executions = 0;

    for (int i = 0; i < node->getNInputs(); ++i) {
        const NodePtr input = node->getInput(i);
        if (input) {
            executions += input->takeExecutionCount(Node::eExecutionDeviceCpu);
        }
    }

    return executions;
}

/*
 * The units one polling loop runs, seen through AbortPollHook. With abortInfo, the loop's first
 * unit aborts the render and the units after it are counted apart.
 */
struct LoopProbe {
    std::mutex mutex;
    std::string loop;
    AbortableRenderInfoPtr abortInfo;
    int units = 0;
    int unitsAfterAbort = 0;
    // Units run on a thread other than the first unit's, whose count after the abort would
    // depend on when that thread sees it.
    int unitsOffThread = 0;
    std::thread::id firstThread;
    std::chrono::steady_clock::time_point firstAt;
    bool fired = false;
    std::chrono::steady_clock::time_point abortedAt;
};

// Sets the hook to feed probe for the lifetime of the scope, which has to outlast the renders.
class LoopProbeScope {
public:
    explicit LoopProbeScope(const std::shared_ptr<LoopProbe>& probe)
    {
        AbortPollHook::setForTesting([probe](const char* loop) {
            if (probe->loop != loop) {
                return;
            }
            std::lock_guard<std::mutex> l(probe->mutex);
            const std::thread::id self = std::this_thread::get_id();
            if (probe->units == 0) {
                probe->firstThread = self;
                probe->firstAt = std::chrono::steady_clock::now();
            } else if (self != probe->firstThread) {
                ++probe->unitsOffThread;
            }
            ++probe->units;
            if (!probe->abortInfo) {
                return;
            }
            if (probe->fired) {
                ++probe->unitsAfterAbort;

                return;
            }
            probe->fired = true;
            probe->abortedAt = std::chrono::steady_clock::now();
            probe->abortInfo->setAborted();
        });
    }

    ~LoopProbeScope()
    {
        AbortPollHook::setForTesting(AbortPollHook::Callback());
    }

    LoopProbeScope(const LoopProbeScope&) = delete;
    LoopProbeScope& operator=(const LoopProbeScope&) = delete;
};

class WarpChainAbortLatencyTest
    : public BaseTest {
protected:
    // The in-loop tests use fewer shapes: a debug build spends its time building and rendering the
    // chain, not in the loop whose polling they check.
    double _frameScale = kWholeFrameScale;
    int _shapeCount = kWholeFrameShapeCount;

    RectI chainWindow() const
    {
        return RectI(0, 0, (int)(kWidth * _frameScale), (int)(kHeight * _frameScale));
    }

    void SetUp() override
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
    }

    void TearDown() override
    {
        AbortPollHook::setForTesting(AbortPollHook::Callback());
        appPTR->clearAllCaches();
        BaseTest::TearDown();
    }

    NodePtr makeNode(const char* id,
                     int major)
    {
        CreateNodeArgs args(id, getApp()->getProject());

        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<int>(kCreateNodeArgsPropPluginVersion, major, 0);
        args.setProperty<int>(kCreateNodeArgsPropPluginVersion, -1, 1);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        NodePtr node = getApp()->createNode(args);
        EXPECT_NE(node, nullptr) << id;

        return node;
    }

    // Roto (feathered shapes keyed at two times) -> LensDistortion -> SplineWarp (two moved
    // quads and two pins) -> STMap, whose UV is a LensDistortion STMap.
    void buildChain(Chain* chain,
                    bool meshSolver = false)
    {
        const AppInstancePtr app = getApp();
        chain->plate = CacheStress::createConstantIn(app, app->getProject(), chainWindow(), { 0.2, 0.3, 0.4, 1. });
        ASSERT_NE(chain->plate, nullptr);

        chain->roto = makeNode(PLUGINID_NATRON_ROTO, -1);
        ASSERT_NE(chain->roto, nullptr);
        ASSERT_TRUE(chain->roto->connectInput(chain->plate, 0));
        const RotoContextPtr context = chain->roto->getRotoContext();
        ASSERT_NE(context, nullptr);
        context->setAutoKeyingEnabled(false);
        for (int i = 0; i < _shapeCount; ++i) {
            const double size = (260. + (i * 37) % 240) * _frameScale;
            const double x = (40. + (i * 211) % (kWidth - 560)) * _frameScale;
            const double y = (30. + (i * 127) % (kHeight - 540)) * _frameScale;
            const BezierPtr shape = context->makeSquare(x, y, size, 1.);
            ASSERT_NE(shape, nullptr);
            shape->setFeatherDistance(20. + (i % 5) * 12., 1.);
            shape->setColor(1., ((i * 29) % 100) / 100., ((i * 61) % 100) / 100., ((i * 17) % 100) / 100.);
            shape->setOpacity(0.4 + ((i * 13) % 60) / 100., 1.);
            shape->setKeyframe(11.);
            shape->movePointByIndex(i % 4, 11., 30. + (i % 7) * 5., -20. - (i % 3) * 10.);
        }
        context->refreshRotoPaintTree();

        chain->lens = makeNode(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION);
        ASSERT_NE(chain->lens, nullptr);
        ASSERT_TRUE(chain->lens->connectInput(chain->roto, 0));
        ASSERT_TRUE(setKnobValues(chain->lens, kLensDistortionParamK1, { 0.3 }));

        chain->warp = makeNode(PLUGINID_NATRON_SPLINEWARP, PLUGIN_MAJOR_NATRON_SPLINEWARP);
        ASSERT_NE(chain->warp, nullptr);
        ASSERT_TRUE(chain->warp->connectInput(chain->lens, kSplineWarpInputSource));
        ASSERT_TRUE(setKnobValues(chain->warp, kSplineWarpParamFieldResolution, { kAbortedFieldResolution }));
        const SplineWarpContextPtr warpContext = SplineWarpTestCurves::contextOf(chain->warp);
        ASSERT_NE(warpContext, nullptr);
        ASSERT_NE(SplineWarpTestCurves::linkQuad(warpContext, 300. * _frameScale, 200. * _frameScale, 400. * _frameScale, 60., -45.), nullptr);
        ASSERT_NE(SplineWarpTestCurves::linkQuad(warpContext, 1200. * _frameScale, 500. * _frameScale, 350. * _frameScale, -50., 30., 1.1), nullptr);
        ASSERT_NE(SplineWarpTestCurves::linkQuad(warpContext, 900. * _frameScale, 100. * _frameScale, 40., 0., 0.), nullptr);
        ASSERT_NE(SplineWarpTestCurves::linkQuad(warpContext, 1700. * _frameScale, 850. * _frameScale, 40., 0., 0.), nullptr);
        if (meshSolver) {
            ASSERT_TRUE(setKnobValues(chain->warp, kSplineWarpParamSolver, { 1. }));
        }

        chain->uvPlate = CacheStress::createConstantIn(app, app->getProject(), chainWindow(), { 0., 0., 0., 1. });
        ASSERT_NE(chain->uvPlate, nullptr);
        chain->uv = makeNode(PLUGINID_NATRON_LENSDISTORTION, PLUGIN_MAJOR_NATRON_LENSDISTORTION);
        ASSERT_NE(chain->uv, nullptr);
        ASSERT_TRUE(chain->uv->connectInput(chain->uvPlate, 0));
        ASSERT_TRUE(setKnobValues(chain->uv, kLensDistortionParamK1, { 0.3 }));
        ASSERT_TRUE(setKnobValues(chain->uv, kLensDistortionParamOutputMode, { 1. }));

        chain->stmap = makeNode(PLUGINID_NATRON_STMAP, PLUGIN_MAJOR_NATRON_STMAP);
        ASSERT_NE(chain->stmap, nullptr);
        ASSERT_TRUE(chain->stmap->connectInput(chain->uv, kSTMapInputUV));
        ASSERT_TRUE(chain->stmap->connectInput(chain->warp, kSTMapInputSource));
    } // buildChain

    bool render(const NodePtr& node,
                bool byPassCache,
                RenderedPlane* out,
                double* ms = 0)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        const bool ok = renderNodePlanesDirect(node, kRenderTime, ViewIdx(0), 0, chainWindow(), rgba(), &planes, &error, byPassCache);
        if (ms) {
            *ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        }
        EXPECT_TRUE(ok) << node->getScriptName_mt_safe() << ": " << error;
        if (!ok || planes.empty()) {
            return false;
        }
        *out = planes[0];

        return true;
    }

    void regionOfDefinitionPixels(const NodePtr& node,
                                  RectI* pixels)
    {
        const EffectInstancePtr effect = node->getEffectInstance();
        RectD rod;
        bool isProjectFormat = false;
        ASSERT_EQ(eStatusOK, effect->getRegionOfDefinition_public(effect->getRenderHash(), kRenderTime, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat))
            << node->getScriptName_mt_safe();
        ASSERT_FALSE(rod.isNull() || rod.isInfinite()) << node->getScriptName_mt_safe();
        *pixels = rod.toPixelEnclosing(0, effect->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
    }

    void renderUnaborted(const NodePtr& node,
                         const RectI& window,
                         int threadBudget,
                         double* ms)
    {
        const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        RenderThread run(node, window, abortInfo, threadBudget, false);

        if (!run.waitFor(kUnabortedGuard)) {
            // ~RenderThread joins the render, and only an abort ends it within the join's guard.
            abortInfo->setAborted();
            FAIL() << node->getScriptName_mt_safe() << ": the unaborted render did not return within " << kUnabortedGuard.count() << " s";
        }
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, run.code()) << node->getScriptName_mt_safe();
        if (ms) {
            *ms = std::chrono::duration<double, std::milli>(run.returnedAt() - start).count();
        }
    }

    /*
     * Times target's unaborted render, aborts the same render kAbortAtFraction of the way through
     * that time and expects it to return within kMaxLatencyShare of it. A bound measured in the
     * same run scales with the build's speed and the machine's load as the abort's latency does.
     * The render that follows, through the cache, has to match a chain that was never aborted.
     *
     * With warmUpstream, only target's own images leave the cache before each render, so its
     * inputs are served warm and the time and the abort both fall in target's own work; otherwise
     * every cache is emptied before each render and the abort falls wherever the whole chain is.
     */
    void measure(const char* stage,
                 NodePtr Chain::* target,
                 bool warmUpstream)
    {
        Chain chain;
        buildChain(&chain);
        if (HasFatalFailure()) {
            return;
        }
        const NodePtr node = chain.*target;
        const bool targetIsWarp = (target == &Chain::warp);
        const bool targetIsRoto = (target == &Chain::roto);
        // Roto's only input is a constant, which leaves nothing upstream worth caching.
        const bool emptyCaches = !warmUpstream || targetIsRoto;
        const bool rendersWarpField = !warmUpstream || targetIsWarp;
        // A polling loop in target's own work: reached before the abort, it shows that the abort
        // landed in that work. LensDistortion and STMap have none, and rely on their inputs coming
        // from the cache.
        const char* ownLoop = nullptr;
        if (warmUpstream && targetIsRoto) {
            ownLoop = "RotoFeatherRows";
        } else if (warmUpstream && targetIsWarp) {
            ownLoop = "SplineWarpFieldRows";
        }
        const auto dropCaches = [&]() {
            if (emptyCaches) {
                CacheStress::clearEverything(getApp());
            } else {
                node->removeAllImagesFromCache(true);
            }
        };

        // The first render pays the one-time costs, and leaves target's inputs in the cache.
        if (rendersWarpField) {
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kWarmFieldResolution }));
        }
        ASSERT_NO_FATAL_FAILURE(renderUnaborted(node, chainWindow(), 0, nullptr));
        // SplineWarp's grid reaches up to two field steps past the window, so each step reads its
        // input over a different region; the input's region of definition bounds all of them.
        if (targetIsWarp && !emptyCaches) {
            const NodePtr source = node->getInput(kSplineWarpInputSource);
            ASSERT_NE(source, nullptr);
            RectI sourceWindow;
            ASSERT_NO_FATAL_FAILURE(regionOfDefinitionPixels(source, &sourceWindow));
            ASSERT_NO_FATAL_FAILURE(renderUnaborted(source, sourceWindow, 0, nullptr));
        }

        double unabortedMs = std::numeric_limits<double>::max();
        for (int run = 0; run < kTimedRuns; ++run) {
            if (rendersWarpField) {
                ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kTimedFieldResolutions[run] }));
            }
            dropCaches();
            takeInputExecutions(node);
            double ms = 0.;
            ASSERT_NO_FATAL_FAILURE(renderUnaborted(node, chainWindow(), kWholeFrameThreads, &ms));
            unabortedMs = std::min(unabortedMs, ms);
            // An aborted input render records no execution, so the timed renders, whose caches
            // the aborted one shares, are where the inputs are seen to be served warm.
            if (!emptyCaches) {
                EXPECT_EQ(0, takeInputExecutions(node)) << stage << ": an input rendered rather than coming from the cache";
            }
        }

        if (rendersWarpField) {
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kAbortedFieldResolution }));
        }
        // A render that finished first proved the render shorter than the timed ones, so it sets
        // the bound from then on and the next abort comes sooner. An abort after which target's
        // own loop never ran landed in setup, so the next one comes later; that render still had
        // to stop, and within the same bound. A loop first reached after the abort is not retried:
        // the render ignored the abort, which the checks below report.
        AbortOutcome outcome;
        std::shared_ptr<LoopProbe> probe;
        double delayMs = kAbortAtFraction * unabortedMs;
        int finishedFirst = 0;
        std::vector<AbortOutcome> abortedInSetup;
        bool reachedLoop = !ownLoop;
        for (int attempt = 0; attempt < kAbortAttempts; ++attempt) {
            dropCaches();
            probe = std::make_shared<LoopProbe>();
            std::unique_ptr<LoopProbeScope> hook;
            if (ownLoop) {
                probe->loop = ownLoop;
                hook.reset(new LoopProbeScope(probe));
            }
            outcome = renderAndAbort(node, chainWindow(), kWholeFrameThreads, delayMs);
            if (outcome.timedOut) {
                break;
            }
            if (outcome.finishedFirst) {
                ++finishedFirst;
                unabortedMs = std::min(unabortedMs, outcome.renderMs);
                delayMs = kAbortAtFraction * unabortedMs;
                continue;
            }
            if (ownLoop) {
                std::lock_guard<std::mutex> l(probe->mutex);
                reachedLoop = probe->units > 0;
            }
            if (reachedLoop) {
                break;
            }
            abortedInSetup.push_back(outcome);
            delayMs = std::min(delayMs * kAbortDelayGrowth, kLatestAbortFraction * unabortedMs);
        }
        ASSERT_FALSE(outcome.timedOut);
        ASSERT_FALSE(outcome.finishedFirst || !reachedLoop)
            << stage << " was never aborted inside " << (ownLoop ? ownLoop : "its render") << " in " << kAbortAttempts << " attempts: "
            << finishedFirst << " finished before the abort, " << abortedInSetup.size() << " were aborted before reaching the loop";
        if (ownLoop) {
            std::lock_guard<std::mutex> l(probe->mutex);
            ASSERT_GT(probe->units, 0) << stage << " never reached " << ownLoop;
            EXPECT_TRUE(probe->firstAt < outcome.abortedAt) << stage << " was aborted before it reached " << ownLoop;
        }
        const double maxLatencyMs = kMaxLatencyShare * unabortedMs;
        std::cout << "[unaborted] " << stage << ' ' << unabortedMs << std::endl;
        std::cout << "[latency] " << stage << ' ' << outcome.latencyMs << " (" << outcome.latencyMs / unabortedMs << " of the unaborted render)"
                  << std::endl;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, outcome.code) << stage;
        EXPECT_LT(outcome.latencyMs, maxLatencyMs) << stage << " took " << outcome.latencyMs << " ms to return after the abort, over "
                                                   << kMaxLatencyShare << " of its " << unabortedMs << " ms unaborted render";
        for (const AbortOutcome& early : abortedInSetup) {
            std::cout << "[latency before " << ownLoop << "] " << stage << ' ' << early.latencyMs << std::endl;
            EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, early.code) << stage << ", aborted before reaching " << ownLoop;
            EXPECT_LT(early.latencyMs, maxLatencyMs) << stage << " took " << early.latencyMs << " ms to return after an abort before "
                                                     << ownLoop << ", over " << kMaxLatencyShare << " of its " << unabortedMs
                                                     << " ms unaborted render";
        }

        expectNextRenderMatchesUnaborted(stage, target, node, false);
    } // measure

    // The render of node that follows an aborted one, through the cache, has to match a chain that
    // was never aborted.
    void expectNextRenderMatchesUnaborted(const char* stage,
                                          NodePtr Chain::* target,
                                          const NodePtr& node,
                                          bool meshSolver)
    {
        RenderedPlane afterAbort;
        ASSERT_TRUE(render(node, false, &afterAbort));

        Chain reference;
        buildChain(&reference, meshSolver);
        if (HasFatalFailure()) {
            return;
        }
        CacheStress::clearEverything(getApp());
        RenderedPlane expected;
        ASSERT_TRUE(render(reference.*target, true, &expected));
        EXPECT_EQ(std::string(), CacheStress::compareExact(expected, afterAbort)) << stage;
    }

    /*
     * Aborts target's render from inside loop, at its first unit, and expects at most
     * maxUnitsAfterAbort more of its units to run: a loop that stops polling runs on to its end.
     * The renders run on one thread, so the count does not depend on when other threads see the
     * abort.
     */
    void abortInsideLoop(const char* loop,
                         NodePtr Chain::* target,
                         int maxUnitsAfterAbort,
                         bool meshSolver = false)
    {
        _frameScale = 0.5;
        _shapeCount = 8;
        Chain chain;
        buildChain(&chain, meshSolver);
        if (HasFatalFailure()) {
            return;
        }
        const NodePtr node = chain.*target;
        const bool targetIsWarp = (target == &Chain::warp);
        const bool targetIsRoto = (target == &Chain::roto);
        RenderedPlane scratch;

        if (targetIsWarp) {
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kWarmFieldResolution }));
            ASSERT_TRUE(render(node, false, &scratch));
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kTimedFieldResolutions[0] }));
        }
        int unabortedUnits = 0;
        {
            const std::shared_ptr<LoopProbe> probe = std::make_shared<LoopProbe>();
            probe->loop = loop;
            LoopProbeScope hook(probe);
            RenderThread run(node, chainWindow(), AbortableRenderInfo::create(true, 0), 1, true);
            ASSERT_TRUE(run.waitFor(kGuard)) << loop << ": the unaborted render did not return within " << kGuard.count() << " s";
            EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, run.code()) << loop;
            std::lock_guard<std::mutex> l(probe->mutex);
            unabortedUnits = probe->units;
        }
        ASSERT_GT(unabortedUnits, 4 * maxUnitsAfterAbort + 4) << loop << " runs too few units for a missing abort poll to show";

        if (targetIsRoto) {
            CacheStress::clearEverything(getApp());
        }
        if (targetIsWarp) {
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kAbortedFieldResolution }));
        }
        {
            const std::shared_ptr<LoopProbe> probe = std::make_shared<LoopProbe>();
            probe->loop = loop;
            probe->abortInfo = AbortableRenderInfo::create(true, 0);
            LoopProbeScope hook(probe);
            RenderThread run(node, chainWindow(), probe->abortInfo, 1, true);
            ASSERT_TRUE(run.waitFor(kGuard)) << loop << " did not return within " << kGuard.count() << " s of the abort";
            std::lock_guard<std::mutex> l(probe->mutex);
            ASSERT_TRUE(probe->fired) << "the render never reached " << loop;
            const double latencyMs = std::chrono::duration<double, std::milli>(run.returnedAt() - probe->abortedAt).count();
            std::cout << "[latency] " << loop << ' ' << latencyMs << " (" << probe->unitsAfterAbort << " of " << unabortedUnits << " units after the abort)" << std::endl;
            EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, run.code()) << loop;
            EXPECT_EQ(0, probe->unitsOffThread) << loop << " ran on more than one thread";
            EXPECT_LE(probe->unitsAfterAbort, maxUnitsAfterAbort) << loop << " ran " << probe->unitsAfterAbort << " of its " << unabortedUnits
                                                                  << " units after the abort, so it no longer polls for it";
        }

        expectNextRenderMatchesUnaborted(loop, target, node, meshSolver);
    } // abortInsideLoop
};

TEST_F(WarpChainAbortLatencyTest, RotoReturnsPromptlyAfterAnAbort)
{
    measure("Roto", &Chain::roto, true);
}

TEST_F(WarpChainAbortLatencyTest, LensDistortionReturnsPromptlyAfterAnAbort)
{
    measure("LensDistortion", &Chain::lens, true);
}

TEST_F(WarpChainAbortLatencyTest, SplineWarpReturnsPromptlyAfterAnAbort)
{
    measure("SplineWarp", &Chain::warp, true);
}

TEST_F(WarpChainAbortLatencyTest, STMapReturnsPromptlyAfterAnAbort)
{
    measure("STMap", &Chain::stmap, true);
}

TEST_F(WarpChainAbortLatencyTest, WholeChainReturnsPromptlyAfterAnAbort)
{
    measure("WholeChain", &Chain::stmap, false);
}

TEST_F(WarpChainAbortLatencyTest, RotoFeatherStopsWithinAnAbortCheckOfTheAbort)
{
    abortInsideLoop("RotoFeatherRows", &Chain::roto, kFeatherRowsPerAbortCheck);
}

TEST_F(WarpChainAbortLatencyTest, SplineWarpFieldBuildStopsAtTheRowOfTheAbort)
{
    abortInsideLoop("SplineWarpFieldRows", &Chain::warp, 0);
}

TEST_F(WarpChainAbortLatencyTest, SplineWarpMeshRowsStopAtTheRowOfTheAbort)
{
    abortInsideLoop("SplineWarpMeshRows", &Chain::warp, 0, true);
}

TEST_F(WarpChainAbortLatencyTest, SplineWarpMeshTrianglesStopAtTheTriangleOfTheAbort)
{
    abortInsideLoop("SplineWarpMeshTriangles", &Chain::warp, 0, true);
}

typedef SplineWarpLruCache<int, int> IntCache;

TEST(SplineWarpLruCacheAbortTest, AnAbortedBuildLeavesNoEntry)
{
    IntCache cache;
    bool threw = false;

    try {
        cache.get(1, []() -> int { throw SplineWarpBuildAborted(); });
    } catch (const SplineWarpBuildAborted&) {
        threw = true;
    }
    EXPECT_TRUE(threw);
    EXPECT_TRUE(cache.getKeys().empty());
    IntCache::ValuePtr value = cache.get(1, []() { return 7; });
    ASSERT_TRUE(bool(value));
    EXPECT_EQ(7, *value);
}

// Holds a build until a second caller waits for it. The build reports that it has started, so
// that the second caller asks for the key only once it is being built, and that caller's probe
// reports that it waits.
struct HeldBuild {
    std::promise<void> started;
    std::shared_future<void> startedSeen = started.get_future().share();
    std::promise<void> waiting;
    std::shared_future<void> waitingSeen = waiting.get_future().share();
    std::once_flag once;

    bool waitForStart()
    {
        return startedSeen.wait_for(kGuard) == std::future_status::ready;
    }

    void markWaiting()
    {
        std::call_once(once, [this]() { waiting.set_value(); });
    }

    bool waitForWaiter()
    {
        started.set_value();

        return waitingSeen.wait_for(kGuard) == std::future_status::ready;
    }
};

TEST(SplineWarpLruCacheAbortTest, AWaiterStopsWaitingOnItsOwnAbort)
{
    IntCache cache;
    HeldBuild held;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::thread owner([&]() {
        cache.get(1, [&]() {
            held.waitForWaiter();
            released.wait_for(kGuard);

            return 3;
        });
    });
    if (!held.waitForStart()) {
        release.set_value();
        owner.join();
        FAIL() << "the build did not start";
    }

    bool threw = false;
    try {
        cache.get(1, []() { return 0; }, [&held]() {
            held.markWaiting();

            return true; });
    } catch (const SplineWarpBuildAborted&) {
        threw = true;
    }
    release.set_value();
    owner.join();
    EXPECT_TRUE(threw);
    IntCache::ValuePtr value = cache.get(1, []() { return 0; });
    ASSERT_TRUE(bool(value));
    EXPECT_EQ(3, *value);
}

TEST(SplineWarpLruCacheAbortTest, AWaiterSeesAnAbandonedBuildAndRebuilds)
{
    IntCache cache;
    HeldBuild held;
    bool ownerThrew = false;
    std::thread owner([&]() {
        try {
            cache.get(1, [&]() -> int {
                held.waitForWaiter();
                throw SplineWarpBuildAborted();
            });
        } catch (const SplineWarpBuildAborted&) {
            ownerThrew = true;
        }
    });
    if (!held.waitForStart()) {
        owner.join();
        FAIL() << "the build did not start";
    }

    bool waiterThrew = false;
    try {
        cache.get(1, []() { return 0; }, [&held]() {
            held.markWaiting();

            return false; });
    } catch (const SplineWarpBuildAborted&) {
        waiterThrew = true;
    }
    owner.join();
    EXPECT_TRUE(ownerThrew);
    EXPECT_TRUE(waiterThrew);
    IntCache::ValuePtr value = cache.get(1, []() { return 5; }, []() { return false; });
    ASSERT_TRUE(bool(value));
    EXPECT_EQ(5, *value);
}
} // namespace
