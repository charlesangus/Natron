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
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/RotoContext.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// Between the shapes' two keys, so the masks are interpolated.
const double kRenderTime = 4.;
const int kWidth = 2048;
const int kHeight = 1080;
const int kShapeCount = 30;
const double kMaxLatencyMs = 1000.;
// How long an aborted render may take to return before the test gives up on it.
const std::chrono::seconds kGuard(30);
// The SplineWarp field steps: a warm-up, a timed render and the aborted one each need a field
// the node has not built yet, so each uses its own.
const double kWarmFieldResolution = 9.;
const double kTimedFieldResolution = 8.5;
const double kAbortedFieldResolution = 8.;

RectI
frameWindow()
{
    return RectI(0, 0, kWidth, kHeight);
}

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

// What renderAndAbort() saw.
struct AbortOutcome {
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
    double latencyMs = 0.;
    // The render returned before the abort was sent, so the abort landed nowhere.
    bool finishedFirst = false;
    bool timedOut = false;
};

// node's frame as the viewer asks for it, under abortInfo, with node's own image not looked up in
// the cache, so node renders while its inputs come from wherever they are.
EffectInstance::RenderRoIRetCode
renderAbortable(const NodePtr& node,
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
    const RectI window = frameWindow();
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

// Renders node on another thread and aborts it delayMs after the render started, the way the GUI
// aborts a viewer render; the latency runs from the abort to the render's return.
AbortOutcome
renderAndAbort(const NodePtr& node,
               double delayMs)
{
    struct Shared {
        std::mutex mutex;
        std::condition_variable changed;
        bool done = false;
        EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
        std::chrono::steady_clock::time_point returnedAt;
    };
    const std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    AbortOutcome outcome;

    std::thread renderer([shared, node, abortInfo]() {
        EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeFailed;
        try {
            code = renderAbortable(node, abortInfo);
        } catch (...) {
            code = EffectInstance::eRenderRoIRetCodeFailed;
        }
        std::lock_guard<std::mutex> l(shared->mutex);
        shared->code = code;
        shared->returnedAt = std::chrono::steady_clock::now();
        shared->done = true;
        shared->changed.notify_all();
    });

    std::unique_lock<std::mutex> l(shared->mutex);
    const std::chrono::duration<double, std::milli> delay(delayMs);
    if (shared->changed.wait_for(l, delay, [&shared]() { return shared->done; })) {
        outcome.finishedFirst = true;
        outcome.code = shared->code;
        l.unlock();
        renderer.join();

        return outcome;
    }
    const std::chrono::steady_clock::time_point abortedAt = std::chrono::steady_clock::now();
    abortInfo->setAborted();
    if (!shared->changed.wait_for(l, kGuard, [&shared]() { return shared->done; })) {
        // The render still holds only what it captured by value; leaving it running fails this
        // test without hanging the suite.
        l.unlock();
        renderer.detach();
        outcome.timedOut = true;

        return outcome;
    }
    outcome.code = shared->code;
    outcome.latencyMs = std::chrono::duration<double, std::milli>(shared->returnedAt - abortedAt).count();
    l.unlock();
    renderer.join();

    return outcome;
} // renderAndAbort

class WarpChainAbortLatencyTest
    : public BaseTest {
protected:
    void SetUp() override
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
    }

    void TearDown() override
    {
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
    void buildChain(Chain* chain)
    {
        const AppInstancePtr app = getApp();
        chain->plate = CacheStress::createConstantIn(app, app->getProject(), frameWindow(), { 0.2, 0.3, 0.4, 1. });
        ASSERT_NE(chain->plate, nullptr);

        chain->roto = makeNode(PLUGINID_NATRON_ROTO, -1);
        ASSERT_NE(chain->roto, nullptr);
        ASSERT_TRUE(chain->roto->connectInput(chain->plate, 0));
        const RotoContextPtr context = chain->roto->getRotoContext();
        ASSERT_NE(context, nullptr);
        context->setAutoKeyingEnabled(false);
        for (int i = 0; i < kShapeCount; ++i) {
            const double size = 260. + (i * 37) % 240;
            const double x = 40. + (i * 211) % (kWidth - 560);
            const double y = 30. + (i * 127) % (kHeight - 540);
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
        ASSERT_NE(SplineWarpTestCurves::linkQuad(warpContext, 300., 200., 400., 60., -45.), nullptr);
        ASSERT_NE(SplineWarpTestCurves::linkQuad(warpContext, 1200., 500., 350., -50., 30., 1.1), nullptr);
        ASSERT_NE(SplineWarpTestCurves::linkQuad(warpContext, 900., 100., 40., 0., 0.), nullptr);
        ASSERT_NE(SplineWarpTestCurves::linkQuad(warpContext, 1700., 850., 40., 0., 0.), nullptr);

        chain->uvPlate = CacheStress::createConstantIn(app, app->getProject(), frameWindow(), { 0., 0., 0., 1. });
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
        const bool ok = renderNodePlanesDirect(node, kRenderTime, ViewIdx(0), 0, frameWindow(), rgba(), &planes, &error, byPassCache);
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
     * Times target's own render, then aborts the same render halfway through it and expects the
     * render to return within kMaxLatencyMs; the render that follows, through the cache, has to
     * match a chain that was never aborted.
     *
     * With warmUpstream, target's inputs are cached first, so the time and the abort both fall in
     * target's own work; otherwise every cache is emptied before each render and the abort falls
     * wherever the whole chain is.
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
        RenderedPlane scratch;

        if (warmUpstream) {
            if (targetIsWarp) {
                ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kWarmFieldResolution }));
            }
            ASSERT_TRUE(render(node, false, &scratch));
        }

        if (!warmUpstream || (target == &Chain::roto)) {
            CacheStress::clearEverything(getApp());
        }
        if (!warmUpstream || targetIsWarp) {
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kTimedFieldResolution }));
        }
        double unabortedMs = 0.;
        ASSERT_TRUE(render(node, true, &scratch, &unabortedMs));

        if (!warmUpstream || targetIsWarp) {
            ASSERT_TRUE(setKnobValues(chain.warp, kSplineWarpParamFieldResolution, { kAbortedFieldResolution }));
        }
        // A delay so short the render cannot have finished, should the machine be much faster
        // than the timed render suggests, is tried before giving up.
        AbortOutcome outcome;
        double delayMs = unabortedMs * 0.5;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (!warmUpstream || (target == &Chain::roto)) {
                CacheStress::clearEverything(getApp());
            }
            outcome = renderAndAbort(node, delayMs);
            if (!outcome.finishedFirst) {
                break;
            }
            delayMs *= 0.25;
        }
        ASSERT_FALSE(outcome.timedOut) << stage << " did not return within " << kGuard.count() << " s of the abort";
        ASSERT_FALSE(outcome.finishedFirst) << stage << " finished before every abort sent to it";
        std::cout << "[unaborted] " << stage << ' ' << unabortedMs << std::endl;
        std::cout << "[latency] " << stage << ' ' << outcome.latencyMs << std::endl;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, outcome.code) << stage;
        EXPECT_LT(outcome.latencyMs, kMaxLatencyMs) << stage << " took " << outcome.latencyMs << " ms to return after the abort (unaborted render "
                                                    << unabortedMs << " ms)";

        RenderedPlane afterAbort;
        ASSERT_TRUE(render(node, false, &afterAbort));

        Chain reference;
        buildChain(&reference);
        if (HasFatalFailure()) {
            return;
        }
        CacheStress::clearEverything(getApp());
        RenderedPlane expected;
        ASSERT_TRUE(render(reference.*target, true, &expected));
        EXPECT_EQ(std::string(), CacheStress::compareExact(expected, afterAbort)) << stage;
    } // measure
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
} // namespace
