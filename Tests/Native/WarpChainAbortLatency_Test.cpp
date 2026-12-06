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

#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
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
const int kWidth = 2048;
const int kHeight = 1080;
const int kShapeCount = 30;
const double kMaxNodeLatencyMs = 500.;
const double kMaxChainLatencyMs = 1000.;
// RotoFeatherRaster's rows of a cell between two abort checks.
const int kFeatherRowsPerAbortCheck = 16;
// How long an aborted render may take to return before the test gives up on it.
const std::chrono::seconds kGuard(30);
// The SplineWarp field steps: a warm-up, a timed render and the aborted one each need a field
// the node has not built yet, so each uses its own.
const double kWarmFieldResolution = 9.;
const double kTimedFieldResolution = 8.5;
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
    // The render returned before the abort was sent, so the abort landed nowhere.
    bool finishedFirst = false;
    bool timedOut = false;
};

// window of node's frame as the viewer asks for it, under abortInfo, bypassing the cache from node
// up, so node renders its whole upstream chain.
EffectInstance::RenderRoIRetCode
renderAbortable(const NodePtr& node,
                const RectI& window,
                const AbortableRenderInfoPtr& abortInfo)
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
                                       true /*byPassCache*/,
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
                 int threadBudget)
        : _shared(std::make_shared<Shared>())
    {
        const std::shared_ptr<Shared> shared = _shared;
        _thread = std::thread([shared, node, window, abortInfo, threadBudget]() {
            std::unique_ptr<AppTLS::ThreadBudgetScope> budget;
            if (threadBudget > 0) {
                budget.reset(new AppTLS::ThreadBudgetScope(threadBudget));
            }
            EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
            try {
                code = renderAbortable(node, window, abortInfo);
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

// Renders window of node and aborts it delayMs after the render started, the way the GUI aborts a
// viewer render; the latency runs from the abort to the render's return.
AbortOutcome
renderAndAbort(const NodePtr& node,
               const RectI& window,
               double delayMs)
{
    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    AbortOutcome outcome;
    RenderThread render(node, window, abortInfo, 0);

    if (render.waitFor(std::chrono::duration<double, std::milli>(delayMs))) {
        outcome.finishedFirst = true;
        outcome.code = render.code();

        return outcome;
    }
    const std::chrono::steady_clock::time_point abortedAt = std::chrono::steady_clock::now();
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
    // A half-size frame keeps a debug build's unaborted renders of the chain short, while an
    // abort sent halfway through one still lands mid-render, which the latency tests assert. The
    // in-loop tests also cut the shape count: a debug build spends their time building and
    // rendering the chain, not in the loop whose polling they check.
    double _frameScale = 0.5;
    int _shapeCount = kShapeCount;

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

    /*
     * Times target's render, then aborts the same render halfway through it and expects the
     * render to return within maxLatencyMs; the render that follows, through the cache, has to
     * match one that was never aborted. Every one of these renders bypasses the cache from target
     * up, so it renders target's whole upstream chain.
     *
     * With fromScratch, or for a Roto target, the actions caches are emptied before each render
     * too. With fromScratch, or for a SplineWarp target, the timed and the aborted render each
     * build a SplineWarp field of their own, so the abort can land in the field build; the
     * unaborted reference then comes from a chain of its own, since the aborted render's field is
     * one this chain must not have built before.
     */
    void measure(const char* stage,
                 NodePtr Chain::* target,
                 bool fromScratch,
                 double maxLatencyMs)
    {
        const bool targetIsWarp = (target == &Chain::warp);
        const bool clearsActions = fromScratch || (target == &Chain::roto);
        const bool buildsFields = fromScratch || targetIsWarp;
        RenderedPlane expected;

        // The unaborted reference is rendered first, so that the timed render does not include the
        // one-time costs of a first render, which would send the abort too late.
        if (buildsFields) {
            renderUnabortedReference(target, false, &expected);
            if (HasFatalFailure()) {
                return;
            }
        }
        Chain chain;
        buildChain(&chain);
        if (HasFatalFailure()) {
            return;
        }
        const NodePtr node = chain.*target;

        if (!buildsFields) {
            ASSERT_TRUE(render(node, true, &expected));
        }
        if (clearsActions) {
            CacheStress::clearEverything(getApp());
        }
        if (buildsFields) {
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kTimedFieldResolution }));
        }
        RenderedPlane scratch;
        double unabortedMs = 0.;
        ASSERT_TRUE(render(node, true, &scratch, &unabortedMs));

        if (buildsFields) {
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kAbortedFieldResolution }));
        }
        // A delay so short the render cannot have finished, should the machine be much faster
        // than the timed render suggests, is tried before giving up.
        AbortOutcome outcome;
        double delayMs = unabortedMs * 0.5;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (clearsActions) {
                CacheStress::clearEverything(getApp());
            }
            outcome = renderAndAbort(node, chainWindow(), delayMs);
            if (!outcome.finishedFirst) {
                break;
            }
            delayMs *= 0.25;
        }
        ASSERT_FALSE(outcome.timedOut);
        ASSERT_FALSE(outcome.finishedFirst) << stage << " finished before every abort sent to it";
        std::cout << "[unaborted] " << stage << ' ' << unabortedMs << std::endl;
        std::cout << "[latency] " << stage << ' ' << outcome.latencyMs << std::endl;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, outcome.code) << stage;
        EXPECT_LT(outcome.latencyMs, maxLatencyMs) << stage << " took " << outcome.latencyMs << " ms to return after the abort (unaborted render "
                                                   << unabortedMs << " ms)";

        RenderedPlane afterAbort;
        ASSERT_TRUE(render(node, false, &afterAbort));
        EXPECT_EQ(std::string(), CacheStress::compareExact(expected, afterAbort)) << stage;
    } // measure

    // target's frame, from a chain of its own that was never aborted.
    void renderUnabortedReference(NodePtr Chain::* target,
                                  bool meshSolver,
                                  RenderedPlane* out)
    {
        Chain reference;
        buildChain(&reference, meshSolver);
        if (HasFatalFailure()) {
            return;
        }
        CacheStress::clearEverything(getApp());
        ASSERT_TRUE(render(reference.*target, true, out));
    }

    // The render of node that follows an aborted one, through the cache, has to match a chain that
    // was never aborted.
    void expectNextRenderMatchesUnaborted(const char* stage,
                                          NodePtr Chain::* target,
                                          const NodePtr& node,
                                          bool meshSolver)
    {
        RenderedPlane afterAbort;
        ASSERT_TRUE(render(node, false, &afterAbort));

        RenderedPlane expected;
        renderUnabortedReference(target, meshSolver, &expected);
        if (HasFatalFailure()) {
            return;
        }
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
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kTimedFieldResolution }));
        }
        int unabortedUnits = 0;
        {
            const std::shared_ptr<LoopProbe> probe = std::make_shared<LoopProbe>();
            probe->loop = loop;
            LoopProbeScope hook(probe);
            RenderThread run(node, chainWindow(), AbortableRenderInfo::create(true, 0), 1);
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
            RenderThread run(node, chainWindow(), probe->abortInfo, 1);
            ASSERT_TRUE(run.waitFor(kGuard)) << loop << " did not return within " << kGuard.count() << " s of the abort";
            std::lock_guard<std::mutex> l(probe->mutex);
            ASSERT_TRUE(probe->fired) << "the render never reached " << loop;
            const double latencyMs = std::chrono::duration<double, std::milli>(run.returnedAt() - probe->abortedAt).count();
            std::cout << "[latency] " << loop << ' ' << latencyMs << " (" << probe->unitsAfterAbort << " of " << unabortedUnits << " units after the abort)" << std::endl;
            EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, run.code()) << loop;
            EXPECT_EQ(0, probe->unitsOffThread) << loop << " ran on more than one thread";
            EXPECT_LE(probe->unitsAfterAbort, maxUnitsAfterAbort) << loop << " ran " << probe->unitsAfterAbort << " of its " << unabortedUnits
                                                                  << " units after the abort, so it no longer polls for it";
            EXPECT_LT(latencyMs, kMaxNodeLatencyMs) << loop;
        }

        expectNextRenderMatchesUnaborted(loop, target, node, meshSolver);
    } // abortInsideLoop
};

TEST_F(WarpChainAbortLatencyTest, RotoReturnsPromptlyAfterAnAbort)
{
    measure("Roto", &Chain::roto, false, kMaxNodeLatencyMs);
}

TEST_F(WarpChainAbortLatencyTest, LensDistortionReturnsPromptlyAfterAnAbort)
{
    measure("LensDistortion", &Chain::lens, false, kMaxNodeLatencyMs);
}

TEST_F(WarpChainAbortLatencyTest, SplineWarpReturnsPromptlyAfterAnAbort)
{
    measure("SplineWarp", &Chain::warp, false, kMaxNodeLatencyMs);
}

TEST_F(WarpChainAbortLatencyTest, STMapReturnsPromptlyAfterAnAbort)
{
    measure("STMap", &Chain::stmap, false, kMaxNodeLatencyMs);
}

TEST_F(WarpChainAbortLatencyTest, WholeChainReturnsPromptlyAfterAnAbort)
{
    measure("WholeChain", &Chain::stmap, true, kMaxChainLatencyMs);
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
