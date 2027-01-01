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
#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QThread>
#include <QThreadPool>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNoise.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kBenchTestPluginID = "test.natron.network.CurveNetCookBench";

const std::size_t kCurves = 10;
const int kSamples = 100000;

// Just past a poll, so that a cook going on from here has nearly a whole interval to the next one.
const std::size_t kHoldSample = 4 * kCurveNetCookCancelInterval + 1;

// Only ends a test that would otherwise hang.
const std::chrono::seconds kHangLimit(60);

bool
isMainThread()
{
    return QThread::currentThread() == qApp->thread();
}

// What the cooks of one node did. Outlives the node.
struct CookLog {
    // Whether the first cook stops at kHoldSample of each curve until released.
    std::atomic<bool> holdFirstCook { false };
    std::atomic<bool> released { false };
    std::atomic<bool> holdExpired { false };

    std::atomic<int> curvesHeld { 0 };
    std::atomic<int> cooksStarted { 0 };
    std::atomic<int> cooksEnded { 0 };
    std::atomic<int> cooksCancelled { 0 };
    std::atomic<int> callsOnMainThread { 0 };

    // The most samples the first cook made in one curve once released.
    std::atomic<std::size_t> samplesAfterRelease { 0 };

    void hold()
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + kHangLimit;

        ++curvesHeld;
        while (!released) {
            if (std::chrono::steady_clock::now() > limit) {
                holdExpired = true;

                return;
            }
            QThread::msleep(1);
        }
    }

    void noteSamplesAfterRelease(std::size_t count)
    {
        std::size_t most = samplesAfterRelease;
        while ((count > most) && !samplesAfterRelease.compare_exchange_weak(most, count)) {
        }
    }
};

// Fills kCurves curves with its gain, the way the generators do.
class CookBenchTestNode
    : public CurveNetNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new CookBenchTestNode(node);
    }

    explicit CookBenchTestNode(NodePtr node)
        : CurveNetNode(node)
        , log(std::make_shared<CookLog>())
    {
    }

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
    {
        const bool first = log->cooksStarted.fetch_add(1) == 0;
        if (isMainThread()) {
            ++log->callsOnMainThread;
        }
        const bool cooked = cookLogged(context, first, out, error);
        if (context.isCancelled()) {
            ++log->cooksCancelled;
        }
        ++log->cooksEnded;

        return cooked;
    }

    const std::shared_ptr<CookLog> log;

private:
    bool cookLogged(const CurveNetCookContext& context,
                    bool first,
                    CurveNetSampleSet* out,
                    std::string* error)
    {
        CurveNetKnobValues gain;
        std::vector<std::string> names;
        if (!sampleKnob(context, getAttributeKnob("gain"), 0, &gain, error) || !CurveNetGenerator::expandNames("c[1-" + std::to_string(kCurves) + "]", &names, error)) {
            return false;
        }

        const auto fill = [&](std::size_t, std::vector<double>* samples, std::string*) {
            const bool onMainThread = isMainThread();
            // Holding the main thread would hang the test instead of failing it.
            const bool holds = first && log->holdFirstCook && !onMainThread;
            std::size_t afterRelease = 0;
            bool finished = true;
            if (onMainThread) {
                ++log->callsOnMainThread;
            }
            for (std::size_t i = 0; i < samples->size(); ++i) {
                if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                    finished = false;
                    break;
                }
                if (holds && (i == kHoldSample)) {
                    log->hold();
                }
                if (first && log->released) {
                    ++afterRelease;
                }
                (*samples)[i] = gain[i];
            }
            log->noteSamplesAfterRelease(afterRelease);

            return finished;
        };

        return CurveNetGenerator::cookCurves(context, names, fill, out, error);
    }
};

void
registerBenchTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        NetworkNodeLayout layout;
        layout.pluginId = kBenchTestPluginID;
        layout.label = "Test Curve Cook Bench Node";
        layout.grouping = "Test/Network";
        layout.targets = { kCurveNetTarget };
        layout.pages = { "Main" };
        layout.attributes = { CurveNetGenerator::numberAttribute("gain", "Main", 1., 0., 10., "The value of every sample."),
                              CurveNetGenerator::inputAttribute("in", "Main") };
        layout.defaultPorts = { "in" };
        layout.outputs = { CurveNetGenerator::outputPort("out") };
        CurveNetNode::addCurvePage(&layout);
        layout.buildEffect = &CookBenchTestNode::build;
        const NetworkNodeLayout* added = NetworkNode::addLayout(layout);
        testRegisteredPluginIds().insert(added->pluginId);
        (void)NetworkNode::registerPlugin(*added);
    });
}

// The global pool with this many threads, until the end of the scope.
class PoolThreads {
public:
    explicit PoolThreads(int count)
        : _previous(QThreadPool::globalInstance()->maxThreadCount())
    {
        QThreadPool::globalInstance()->waitForDone();
        QThreadPool::globalInstance()->setMaxThreadCount(count);
    }

    ~PoolThreads()
    {
        QThreadPool::globalInstance()->setMaxThreadCount(_previous);
    }

private:
    const int _previous;
};

// Keeps one thread of the global pool busy until open() or the end of the scope.
class PoolBlocker {
public:
    PoolBlocker()
        : _open(std::make_shared<std::atomic<bool>>(false))
    {
        const std::shared_ptr<std::atomic<bool>> open = _open;
        QThreadPool::globalInstance()->start([open]() {
            while (!*open) {
                QThread::msleep(1);
            }
        });
    }

    ~PoolBlocker()
    {
        open();
    }

    void open()
    {
        *_open = true;
    }

private:
    const std::shared_ptr<std::atomic<bool>> _open;
};

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

// Checks behaviour only; tools/bench/curve_net_cook_bench.py measures the times.
class CurveNetCookBench
    : public BaseTest {
protected:
    typedef std::unique_ptr<CurveNetCookScheduler::Subscription> SubscriptionPtr;

    virtual void SetUp() OVERRIDE
    {
        registerBenchTestPluginOnce();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(range != nullptr);
        range->setValue(1, ViewSpec::all(), 0);
        range->setValue(kSamples, ViewSpec::all(), 1);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    CurveNetCookScheduler& scheduler()
    {
        return *getApp()->getCurveNetCookScheduler();
    }

    NodePtr makeNode(const std::string& pluginId)
    {
        CreateNodeArgs args(pluginId, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }

    static std::shared_ptr<CookLog> logOf(const NodePtr& node)
    {
        CookBenchTestNode* effect = node ? dynamic_cast<CookBenchTestNode*>(node->getEffectInstance().get()) : nullptr;

        return effect ? effect->log : std::shared_ptr<CookLog>();
    }

    template <typename KnobType, typename Value>
    static void setAttribute(const NodePtr& node,
                             const std::string& name,
                             const Value& value)
    {
        CurveNetNode* effect = node ? dynamic_cast<CurveNetNode*>(node->getEffectInstance().get()) : nullptr;
        ASSERT_TRUE(effect != nullptr);
        KnobType* knob = dynamic_cast<KnobType*>(effect->getAttributeKnob(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(value);
    }

    // Waits until done() holds, running the event loop when pump is set.
    static bool waitUntil(bool pump,
                          const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + kHangLimit;
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
            }
            if (pump) {
                QCoreApplication::processEvents();
            }
            QThread::msleep(1);
        }

        return true;
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    bool isIdle(const NodePtr& node)
    {
        return !scheduler().published(node).cooking;
    }

    void checkCancelLatency(int poolThreads)
    {
        const PoolThreads threads(poolThreads);
        const NodePtr node = makeNode(kBenchTestPluginID);
        const std::shared_ptr<CookLog> log = logOf(node);
        ASSERT_TRUE(bool(log));
        log->holdFirstCook = true;

        const SubscriptionPtr subscription = scheduler().subscribe(node, []() { });
        ASSERT_TRUE(waitUntil(false, [&]() { return (log->curvesHeld > 0) || (log->cooksEnded > 0); }));
        ASSERT_EQ(0, log->cooksEnded) << "the first cook ended before the edit";

        // The cook stands still while the edit is delivered, so what it makes from the release on
        // is what it takes to see a cancel that is already there.
        setAttribute<KnobDouble>(node, "gain", 2.);
        pumpPosted();
        log->released = true;
        ASSERT_TRUE(waitUntil(true, [&]() { return isIdle(node) && (log->cooksEnded == log->cooksStarted); }));

        EXPECT_FALSE(log->holdExpired);
        EXPECT_LE(log->samplesAfterRelease, (std::size_t)kCurveNetCookCancelInterval);
        EXPECT_EQ(2, log->cooksStarted);
        EXPECT_EQ(1, log->cooksCancelled);
        EXPECT_EQ(0, log->callsOnMainThread);
        const CurveNetSampleSetConstPtr set = scheduler().published(node).set;
        ASSERT_TRUE(bool(set));
        ASSERT_EQ(kCurves, set->curveCount());
        EXPECT_EQ(2., set->curve(0).samples().front());
    }

    void checkCooksOffMainThread(int poolThreads)
    {
        const PoolThreads threads(poolThreads);
        const NodePtr upstream = makeNode(kBenchTestPluginID);
        const NodePtr downstream = makeNode(kBenchTestPluginID);
        const std::shared_ptr<CookLog> upstreamLog = logOf(upstream);
        const std::shared_ptr<CookLog> downstreamLog = logOf(downstream);
        ASSERT_TRUE(upstreamLog && downstreamLog);
        ASSERT_TRUE(downstream->connectInput(upstream, 0));

        const SubscriptionPtr subscription = scheduler().subscribe(downstream, []() { });
        ASSERT_TRUE(waitUntil(true, [&]() { return isIdle(downstream); }));
        const int cooksBefore = downstreamLog->cooksEnded;
        setAttribute<KnobDouble>(upstream, "gain", 3.);
        ASSERT_TRUE(waitUntil(true, [&]() { return (downstreamLog->cooksEnded > cooksBefore) && isIdle(downstream); }));

        const CurveNetSampleSetConstPtr set = scheduler().published(downstream).set;
        ASSERT_TRUE(bool(set));
        EXPECT_EQ(4., set->curve(0).samples().front());
        EXPECT_GE(upstreamLog->cooksEnded, 2);
        EXPECT_EQ(0, upstreamLog->callsOnMainThread);
        EXPECT_EQ(0, downstreamLog->callsOnMainThread);
    }
};

TEST_F(CurveNetCookBench, CancelSeenWithinOneIntervalOnePoolThread)
{
    checkCancelLatency(1);
}

TEST_F(CurveNetCookBench, CancelSeenWithinOneIntervalAllPoolThreads)
{
    checkCancelLatency(std::max(2, QThread::idealThreadCount()));
}

TEST_F(CurveNetCookBench, NothingCooksOnTheMainThreadOnePoolThread)
{
    checkCooksOffMainThread(1);
}

TEST_F(CurveNetCookBench, NothingCooksOnTheMainThreadAllPoolThreads)
{
    checkCooksOffMainThread(std::max(2, QThread::idealThreadCount()));
}

// Wave and Noise cannot say which thread cooks them. With the only pool thread taken, a set could
// only come from a cook elsewhere.
TEST_F(CurveNetCookBench, WaveAndNoiseWaitForThePool)
{
    const PoolThreads threads(1);
    PoolBlocker blocker;
    const NodePtr wave = makeNode(PLUGINID_CURVE_WAVE);
    const NodePtr noise = makeNode(PLUGINID_CURVE_NOISE);
    ASSERT_TRUE(wave && noise);
    setAttribute<KnobString>(wave, "curveName", std::string("c[1-10]"));
    setAttribute<KnobString>(noise, "curveName", std::string("c[1-10]"));
    ASSERT_TRUE(noise->connectInput(wave, 0));

    const SubscriptionPtr subscription = scheduler().subscribe(noise, []() { });
    pumpPosted();
    EXPECT_TRUE(scheduler().published(noise).cooking);
    EXPECT_FALSE(bool(scheduler().published(noise).set));
    setAttribute<KnobDouble>(wave, "amplitude", 0.5);
    pumpPosted();
    EXPECT_TRUE(scheduler().published(noise).cooking);
    EXPECT_FALSE(bool(scheduler().published(noise).set));

    blocker.open();
    ASSERT_TRUE(waitUntil(true, [&]() { return isIdle(noise); }));
    const CurveNetCookScheduler::Published published = scheduler().published(noise);
    EXPECT_EQ("", published.error);
    ASSERT_TRUE(bool(published.set));
    EXPECT_EQ(kCurves, published.set->curveCount());
    EXPECT_EQ((std::size_t)kSamples, published.set->curve(0).sampleCount());
}
