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
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QMetaObject>
#include <QString>
#include <QThread>
#include <QThreadPool>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookable.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kSchedulerTestPluginID = "test.natron.network.CurveNetCookScheduler";
const char* const kCookableTestPluginID = "test.natron.network.CurveNetCookable";

// Holds the cooks of one node, and outlives it.
class CookGate {
public:
    // The first cooks, up to this many, stop in enter() until open() or their cancelling.
    void hold(int cooks)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _held = cooks;
    }

    void open()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _held = 0;
        _changed.notify_all();
    }

    // Lets the cook started as number go on, and holds the others still held.
    void release(int number)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _released.insert(number);
        _changed.notify_all();
    }

    void enter(const CurveNetCookContext& context)
    {
        std::unique_lock<std::mutex> lock(_mutex);
        ++_running;
        const int number = ++_started;
        _changed.notify_all();
        while ((number <= _held) && (_released.count(number) == 0) && !context.isCancelled()) {
            // Cancelling only sets a flag, so it is polled.
            _changed.wait_for(lock, std::chrono::milliseconds(1));
        }
    }

    void leave(bool cancelled)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        --_running;
        _cancelled += cancelled ? 1 : 0;
        _changed.notify_all();
    }

    int started() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _started;
    }

    int running() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _running;
    }

    int cancelled() const
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _cancelled;
    }

private:
    mutable std::mutex _mutex;
    std::condition_variable _changed;
    int _held = 0;
    std::set<int> _released;
    int _started = 0;
    int _running = 0;
    int _cancelled = 0;
};

// Cooks one curve, "out": gain plus the first curve of each input.
class SchedulerTestNode
    : public CurveNetNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new SchedulerTestNode(node);
    }

    explicit SchedulerTestNode(NodePtr node)
        : CurveNetNode(node)
        , gate(std::make_shared<CookGate>())
    {
    }

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
    {
        if (onCook) {
            onCook();
        }
        struct Leave {
            const std::shared_ptr<CookGate>& gate;
            const CurveNetCookContext& context;

            ~Leave()
            {
                gate->leave(context.isCancelled());
            }
        } leave = { gate, context };

        CurveNetKnobValues gain;
        const bool read = sampleKnob(context, getAttributeKnob("gain"), 0, &gain, error);
        context.setProgress(0.5);
        gate->enter(context);
        if (!read || context.isCancelled()) {
            return false;
        }
        if (gain[0] < 0.) {
            *error = "gain is negative";

            return false;
        }
        if (gain[0] > 1000.) {
            throw std::bad_alloc();
        }
        CurveNetDescription curve = context.describeCurve("out");
        for (std::size_t i = 0; i < context.sampleCount(); ++i) {
            double value = gain[i];
            for (std::size_t input = 0; input < context.inputCount(); ++input) {
                if (const CurveNetSampleSetConstPtr set = context.input(input)) {
                    value += set->curve(0).sample(context.sampleFrame(i));
                }
            }
            curve.samples.push_back(value);
        }

        return out->addCurve(std::move(curve), error);
    }

    // Cooked before this node, and folded into its hash so that an edit of one recooks it.
    void setCookDependencies(const std::vector<NodePtr>& nodes)
    {
        {
            std::lock_guard<std::mutex> lock(_dependenciesLock);
            _cookDependencies.assign(nodes.begin(), nodes.end());
        }
        getNode()->markHashDirty();
    }

    // The nodes whose hashes fold this one in, other than its outputs.
    void setHashDependents(const std::vector<NodePtr>& nodes)
    {
        std::lock_guard<std::mutex> lock(_dependenciesLock);
        _hashDependents.assign(nodes.begin(), nodes.end());
    }

    virtual void appendCookDependencies(std::vector<NodePtr>* nodes) const OVERRIDE
    {
        appendLocked(_cookDependencies, nodes);
    }

    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE
    {
        CurveNetNode::appendNodeContentHash(h);
        std::vector<NodePtr> dependencies;
        appendLocked(_cookDependencies, &dependencies);
        h.appendU64(dependencies.size());
        for (const NodePtr& dependency : dependencies) {
            h.appendU64(dependency->getStoredContentHash());
        }
    }

    virtual void appendExtraHashSources(std::vector<NodePtr>* sources) const OVERRIDE
    {
        appendLocked(_cookDependencies, sources);
    }

    virtual void appendExtraHashDependents(std::vector<NodePtr>* dependents) const OVERRIDE
    {
        appendLocked(_hashDependents, dependents);
    }

    const std::shared_ptr<CookGate> gate;

    // Called on the worker at the start of every cook. Set before the node is first cooked.
    std::function<void()> onCook;

private:
    void appendLocked(const std::vector<NodeWPtr>& from,
                      std::vector<NodePtr>* to) const
    {
        // The hash is read on render threads too.
        std::lock_guard<std::mutex> lock(_dependenciesLock);
        for (const NodeWPtr& weak : from) {
            if (const NodePtr node = weak.lock()) {
                to->push_back(node);
            }
        }
    }

    mutable std::mutex _dependenciesLock;
    std::vector<NodeWPtr> _cookDependencies;
    std::vector<NodeWPtr> _hashDependents;
};

NetworkAttribute
inputAttribute(const std::string& name)
{
    NetworkAttribute attribute;

    attribute.name = name;
    attribute.label = name;
    attribute.page = "Main";
    attribute.linkable = true;
    attribute.portOnly = true;
    attribute.port.attribute = name;
    attribute.port.type = kCurveNetPortType;
    attribute.port.typeClass = PortTypeClass::Curve;
    attribute.port.page = "Main";

    return attribute;
}

NetworkNodeLayout
schedulerTestLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = kSchedulerTestPluginID;
    layout.label = "Test Curve Cook Scheduler Node";
    layout.grouping = "Test/Network";
    layout.targets = { kCurveNetTarget };
    layout.pages = { "Main" };
    NetworkAttribute gain;
    gain.name = "gain";
    gain.label = "Gain";
    gain.page = "Main";
    gain.knob = NetworkKnobKind::Double;
    gain.defaults = { 1. };
    layout.attributes = { gain, inputAttribute("a"), inputAttribute("b") };
    layout.defaultPorts = { "a", "b" };
    OutputPortDescriptor out;
    out.name = "out";
    out.type = kCurveNetPortType;
    out.typeClass = PortTypeClass::Curve;
    layout.outputs = { out };
    CurveNetNode::addCurvePage(&layout);
    layout.buildEffect = &SchedulerTestNode::build;

    return layout;
}

void
registerSchedulerTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        const NetworkNodeLayout* layout = NetworkNode::addLayout(schedulerTestLayout());
        testRegisteredPluginIds().insert(layout->pluginId);
        (void)NetworkNode::registerPlugin(*layout);
    });
}

// A curve cookable that is no CurveNetNode: one curve, "plain", over the project range at the
// project rate, every sample 5, and a warning.
class PlainCookableTestNode
    : public NetworkNode,
      public CurveNetCookable {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new PlainCookableTestNode(node);
    }

    explicit PlainCookableTestNode(NodePtr node)
        : NetworkNode(node)
    {
    }

    virtual bool resolveCookSettings(CurveNetCookSettings* settings,
                                     std::string* /*error*/) const OVERRIDE
    {
        const ProjectPtr project = getApp()->getProject();
        settings->fps = project->getProjectFrameRate();
        settings->sampleRate = settings->fps;
        project->getFrameRange(&settings->startFrame, &settings->endFrame);
        settings->sampleCount = (std::size_t)(settings->endFrame - settings->startFrame) + 1;

        return true;
    }

    virtual bool passesFirstInputThrough() const OVERRIDE
    {
        return false;
    }

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
    {
        context.addWarning("plain warning");
        CurveNetDescription curve = context.describeCurve("plain");
        curve.samples.assign(context.sampleCount(), 5.);

        return out->addCurve(std::move(curve), error);
    }

    virtual bool dependsOnProjectFrameRange() const OVERRIDE
    {
        return true;
    }

    virtual void quitBackgroundWork(bool blocking) OVERRIDE
    {
        CurveNetCookScheduler::quitCooksOf(this, blocking);
    }
};

void
registerCookableTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        NetworkNodeLayout layout;
        layout.pluginId = kCookableTestPluginID;
        layout.label = "Test Curve Cookable";
        layout.grouping = "Test/Network";
        layout.targets = { kCurveNetTarget };
        OutputPortDescriptor out;
        out.name = "out";
        out.type = kCurveNetPortType;
        out.typeClass = PortTypeClass::Curve;
        layout.outputs = { out };
        layout.buildEffect = &PlainCookableTestNode::build;
        const NetworkNodeLayout* added = NetworkNode::addLayout(layout);
        testRegisteredPluginIds().insert(added->pluginId);
        (void)NetworkNode::registerPlugin(*added);
    });
}

// The global pool with one thread, until the end of the scope.
class SingleThreadPool {
public:
    SingleThreadPool()
        : _previous(QThreadPool::globalInstance()->maxThreadCount())
    {
        QThreadPool::globalInstance()->waitForDone();
        QThreadPool::globalInstance()->setMaxThreadCount(1);
    }

    ~SingleThreadPool()
    {
        QThreadPool::globalInstance()->setMaxThreadCount(_previous);
    }

private:
    const int _previous;
};

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class CurveNetCookSchedulerTest
    : public BaseTest {
protected:
    typedef std::unique_ptr<CurveNetCookScheduler::Subscription> SubscriptionPtr;

    virtual void SetUp() OVERRIDE
    {
        registerSchedulerTestPluginOnce();
        registerCookableTestPluginOnce();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        setProjectRange(1, 10);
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

    void setProjectRange(int first,
                         int last)
    {
        KnobInt* knob = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(first, ViewSpec::all(), 0);
        knob->setValue(last, ViewSpec::all(), 1);
    }

    NodePtr makeNode(const char* pluginId = kSchedulerTestPluginID)
    {
        CreateNodeArgs args(pluginId, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }

    static SchedulerTestNode* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<SchedulerTestNode*>(node->getEffectInstance().get()) : nullptr;
    }

    static KnobDouble* gainOf(const NodePtr& node)
    {
        return dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob("gain").get());
    }

    // Runs the event loop until done() holds. The limit only ends a test that would hang.
    static bool pumpUntil(const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
            }
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }

        return true;
    }

    // Waits for a worker without running the event loop.
    static bool waitUntil(const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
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

    // Idle with no job of the node left unfinished. A cook superseded or cancelled does not count
    // as cooking, yet until it returns it may still evaluate an expression and so change the
    // node's hash, which a refresh then cooks for. A job counts from the moment it is made, while
    // it waits for its inputs, until after its cook has returned and every change it made is
    // posted, so draining the event loop once none is left leaves the scheduler at its final state.
    bool isSettled(const NodePtr& node)
    {
        if (CurveNetCookScheduler::unfinishedCooksOf(effectOf(node), false) != 0) {
            return false;
        }
        pumpPosted();

        return (CurveNetCookScheduler::unfinishedCooksOf(effectOf(node), false) == 0) && isIdle(node);
    }

    // The first sample of the published set, -1 when there is none.
    double firstSample(const NodePtr& node)
    {
        const CurveNetSampleSetConstPtr set = scheduler().published(node).set;

        return set ? set->curve(0).samples().front() : -1.;
    }
};

TEST_F(CurveNetCookSchedulerTest, MainThreadNotBlocked)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    gate->hold(1);

    int calls = 0;
    const SubscriptionPtr subscription = scheduler().subscribe(node, [&calls]() { ++calls; });
    ASSERT_TRUE(waitUntil([&]() { return gate->running() == 1; }));

    bool eventRan = false;
    QMetaObject::invokeMethod(qApp, [&eventRan]() { eventRan = true; }, Qt::QueuedConnection);
    ASSERT_TRUE(pumpUntil([&]() { return eventRan; }));
    EXPECT_EQ(1, gate->running());
    CurveNetCookScheduler::Published published = scheduler().published(node);
    EXPECT_TRUE(published.cooking);
    EXPECT_EQ(0.5, published.progress);
    EXPECT_FALSE(bool(published.set));

    const int callsBefore = calls;
    gate->open();
    ASSERT_TRUE(pumpUntil([&]() { return calls > callsBefore; }));
    published = scheduler().published(node);
    EXPECT_FALSE(published.cooking);
    EXPECT_TRUE(published.error.empty());
    ASSERT_TRUE(bool(published.set));
    EXPECT_EQ(10u, published.set->curve(0).sampleCount());
    EXPECT_EQ(1., firstSample(node));
}

TEST_F(CurveNetCookSchedulerTest, EditCancelsAndLatestWins)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    gate->hold(2);

    std::vector<double> seen;
    const SubscriptionPtr subscription = scheduler().subscribe(node, [&]() {
        if (scheduler().published(node).set) {
            seen.push_back(firstSample(node));
        }
    });
    ASSERT_TRUE(waitUntil([&]() { return gate->started() == 1; }));

    // The gate stays closed: only cancelling lets the first two cooks end.
    gainOf(node)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return (gate->started() == 2) && (gate->cancelled() == 1); }));
    gainOf(node)->setValue(3.);
    gainOf(node)->setValue(4.);
    // The second cook, superseded, need not have returned by the time the last one publishes.
    ASSERT_TRUE(pumpUntil([&]() { return isSettled(node); }));

    EXPECT_EQ(4., firstSample(node));
    EXPECT_EQ(2, gate->cancelled());
    EXPECT_EQ(3, gate->started());
    pumpPosted();
    EXPECT_EQ(std::vector<double>({ 4. }), seen);
}

TEST_F(CurveNetCookSchedulerTest, PreviousSetKeptWhileCookingAndOnError)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    ASSERT_EQ(1., firstSample(node));

    gate->hold(2);
    gainOf(node)->setValue(-1.);
    ASSERT_TRUE(pumpUntil([&]() { return gate->running() == 1; }));
    EXPECT_TRUE(scheduler().published(node).cooking);
    EXPECT_EQ(1., firstSample(node));
    EXPECT_FALSE(node->hasPersistentMessage());

    gate->open();
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    EXPECT_EQ("gain is negative", scheduler().published(node).error);
    EXPECT_EQ(1., firstSample(node));
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ("gain is negative", message.toStdString());
    EXPECT_EQ((int)eMessageTypeError, type);
    const int cooks = gate->started();
    pumpPosted();
    EXPECT_EQ(cooks, gate->started());

    gainOf(node)->setValue(2000.);
    ASSERT_TRUE(pumpUntil([&]() { return gate->started() == cooks + 1 && isIdle(node); }));
    EXPECT_NE(std::string::npos, scheduler().published(node).error.find("memory"));
    EXPECT_EQ(1., firstSample(node));

    gainOf(node)->setValue(5.);
    ASSERT_TRUE(pumpUntil([&]() { return firstSample(node) == 5.; }));
    EXPECT_TRUE(scheduler().published(node).error.empty());
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(CurveNetCookSchedulerTest, DiamondCooksUpstreamOnce)
{
    const NodePtr top = makeNode();
    const NodePtr left = makeNode();
    const NodePtr right = makeNode();
    const NodePtr bottom = makeNode();
    ASSERT_TRUE(effectOf(top) && effectOf(left) && effectOf(right) && effectOf(bottom));
    gainOf(left)->setValue(10.);
    gainOf(right)->setValue(100.);
    connectNodes(top, left, 0, true);
    connectNodes(top, right, 0, true);
    connectNodes(left, bottom, 0, true);
    connectNodes(right, bottom, 1, true);

    effectOf(top)->gate->hold(1);
    const SubscriptionPtr subscription = scheduler().subscribe(bottom, nullptr);
    // Joins the cook the first subscription started.
    const SubscriptionPtr upstream = scheduler().subscribe(top, nullptr);
    ASSERT_TRUE(waitUntil([&]() { return effectOf(top)->gate->running() == 1; }));
    pumpPosted();
    EXPECT_EQ(0, effectOf(left)->gate->started());
    EXPECT_EQ(0, effectOf(bottom)->gate->started());

    effectOf(top)->gate->open();
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(bottom); }));
    // (1 + 10) + (1 + 100) + 1.
    EXPECT_EQ(113., firstSample(bottom));
    EXPECT_EQ(1., firstSample(top));
    EXPECT_EQ(1, effectOf(top)->gate->started());
    EXPECT_EQ(1, effectOf(left)->gate->started());
    EXPECT_EQ(1, effectOf(right)->gate->started());
    EXPECT_EQ(1, effectOf(bottom)->gate->started());

    // An error upstream is told downstream, whose own cook does not run.
    gainOf(left)->setValue(-1.);
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler().published(bottom).error.empty(); }));
    EXPECT_NE(std::string::npos, scheduler().published(bottom).error.find("gain is negative"));
    EXPECT_EQ(113., firstSample(bottom));
    EXPECT_TRUE(left->hasPersistentMessage());
    EXPECT_FALSE(bottom->hasPersistentMessage());
    EXPECT_EQ(1, effectOf(top)->gate->started());
    EXPECT_EQ(1, effectOf(bottom)->gate->started());
}

TEST_F(CurveNetCookSchedulerTest, EditDuringCookDiscarded)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    gate->hold(1);
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(waitUntil([&]() { return gate->running() == 1; }));

    // Back at the same hash, with the cook over before the main thread hears of either edit.
    const U64 hash = node->getContentHash();
    gainOf(node)->setValue(2.);
    gainOf(node)->setValue(1.);
    ASSERT_EQ(hash, node->getContentHash());
    gate->open();
    ASSERT_TRUE(waitUntil([&]() { return gate->running() == 0; }));
    ASSERT_EQ(0, gate->cancelled());

    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    EXPECT_EQ(2, gate->started());
    EXPECT_EQ(1., firstSample(node));
}

TEST_F(CurveNetCookSchedulerTest, AlternatingHashStillShowsCooks)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    gate->hold(1000);
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(waitUntil([&]() { return gate->running() == 1; }));

    // Each edit brings back a hash cooked for before. The first four of those cancel the running
    // cook; from then on it is left running.
    for (int edit = 1; edit <= 5; ++edit) {
        gainOf(node)->setValue((edit % 2) ? 2. : 1.);
        ASSERT_TRUE(pumpUntil([&]() { return (gate->started() == edit + 1) && (gate->cancelled() == edit); })) << edit;
    }
    gainOf(node)->setValue(1.);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    ASSERT_EQ(6, gate->started());
    ASSERT_EQ(5, gate->cancelled());

    // Finished for a hash that has moved on, it is shown while the next cook runs.
    gate->release(6);
    ASSERT_TRUE(pumpUntil([&]() { return gate->started() == 7; }));
    EXPECT_EQ(2., firstSample(node));
    EXPECT_TRUE(scheduler().published(node).cooking);

    // The restarts still count, so another edit leaves this cook running too.
    gainOf(node)->setValue(2.);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    EXPECT_EQ(7, gate->started());
    EXPECT_EQ(5, gate->cancelled());

    gate->open();
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && (firstSample(node) == 2.); }));
    EXPECT_EQ(8, gate->started());
    EXPECT_EQ(5, gate->cancelled());
}

TEST_F(CurveNetCookSchedulerTest, UnchangedHashDoesNotRecook)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    const CurveNetSampleSetConstPtr set = scheduler().published(node).set;
    ASSERT_EQ(1, gate->started());

    const U64 marks = node->getHashMarkCount();
    gainOf(node)->setValue(2.);
    gainOf(node)->setValue(1.);
    ASSERT_NE(marks, node->getHashMarkCount());
    pumpPosted();
    EXPECT_TRUE(isIdle(node));
    EXPECT_EQ(1, gate->started());
    EXPECT_EQ(set, scheduler().published(node).set);

    setProjectRange(1, 20);
    ASSERT_TRUE(pumpUntil([&]() { return gate->started() == 2 && isIdle(node); }));
    EXPECT_EQ(20u, scheduler().published(node).set->curve(0).sampleCount());
}

TEST_F(CurveNetCookSchedulerTest, PublishedCarriesCookHash)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    EXPECT_EQ(0u, scheduler().published(node).hash);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && scheduler().published(node).set; }));
    const U64 first = node->getContentHash();
    EXPECT_EQ(first, scheduler().published(node).hash);
    EXPECT_EQ(first, subscription->published().hash);
    EXPECT_EQ(0u, scheduler().published(node).errorHash);

    gainOf(node)->setValue(2.);
    const U64 second = node->getContentHash();
    ASSERT_NE(first, second);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && (firstSample(node) == 2.); }));
    EXPECT_EQ(second, scheduler().published(node).hash);

    // A failure keeps the set and its hash, and names the hash it stands for.
    gainOf(node)->setValue(-1.);
    const U64 failing = node->getContentHash();
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && !scheduler().published(node).error.empty(); }));
    const CurveNetCookScheduler::Published failed = scheduler().published(node);
    EXPECT_EQ(2., firstSample(node));
    EXPECT_EQ(second, failed.hash);
    EXPECT_EQ(failing, failed.errorHash);

    // Back to a cached state: the hash is that state's again.
    gainOf(node)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && scheduler().published(node).error.empty(); }));
    EXPECT_EQ(second, scheduler().published(node).hash);
    EXPECT_EQ(0u, scheduler().published(node).errorHash);
}

TEST_F(CurveNetCookSchedulerTest, LookupFromRenderThreadNeverCooks)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    CurveNetCookScheduler& cooks = scheduler();
    const auto lookupOnThread = [&cooks, &node]() {
        CurveNetSampleSetConstPtr set;
        std::thread thread([&]() { set = cooks.lookup(node); });
        thread.join();

        return set;
    };

    EXPECT_FALSE(bool(lookupOnThread()));
    pumpPosted();
    EXPECT_EQ(0, gate->started());

    const SubscriptionPtr subscription = cooks.subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    EXPECT_EQ(cooks.published(node).set, lookupOnThread());

    // While the next state cooks there is no set for it, and looking does not wait.
    gate->hold(2);
    gainOf(node)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return gate->running() == 1; }));
    EXPECT_FALSE(bool(lookupOnThread()));
    EXPECT_EQ(2, gate->started());
}

TEST_F(CurveNetCookSchedulerTest, DeleteNodeAndResetMidCook)
{
    NodePtr node = makeNode();
    NodePtr other = makeNode();
    ASSERT_TRUE(effectOf(node) && effectOf(other));
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    const std::shared_ptr<CookGate> otherGate = effectOf(other)->gate;
    const NodeWPtr weakNode = node;
    const NodeWPtr weakOther = other;
    gate->hold(1);
    otherGate->hold(1);
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    const SubscriptionPtr otherSubscription = scheduler().subscribe(other, nullptr);
    ASSERT_TRUE(waitUntil([&]() { return (gate->running() == 1) && (otherGate->running() == 1); }));

    node->destroyNode(true, false);
    EXPECT_EQ(0, gate->running());
    EXPECT_EQ(1, gate->cancelled());
    EXPECT_EQ(1, otherGate->running());
    EXPECT_FALSE(bool(scheduler().published(node).set));
    node.reset();
    ASSERT_TRUE(pumpUntil([&]() { return !weakNode.lock(); }));
    EXPECT_EQ(1, gate->started());

    other.reset();
    getApp()->getProject()->reset(false, true);
    EXPECT_EQ(0, otherGate->running());
    EXPECT_EQ(1, otherGate->started());
    EXPECT_EQ(0u, scheduler().cache().entryCount());
    ASSERT_TRUE(pumpUntil([&]() { return !weakOther.lock(); }));

    // The scheduler still works for the next project.
    const NodePtr next = makeNode();
    ASSERT_TRUE(effectOf(next) != nullptr);
    const SubscriptionPtr nextSubscription = scheduler().subscribe(next, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(next); }));
    EXPECT_EQ(1., firstSample(next));
}

TEST_F(CurveNetCookSchedulerTest, SingleThreadPoolCompletes)
{
    const SingleThreadPool pool;
    const NodePtr top = makeNode();
    const NodePtr left = makeNode();
    const NodePtr right = makeNode();
    const NodePtr bottom = makeNode();
    ASSERT_TRUE(effectOf(top) && effectOf(left) && effectOf(right) && effectOf(bottom));
    connectNodes(top, left, 0, true);
    connectNodes(top, right, 0, true);
    connectNodes(left, bottom, 0, true);
    connectNodes(right, bottom, 1, true);

    SubscriptionPtr subscription = scheduler().subscribe(bottom, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(bottom); }));
    EXPECT_EQ(5., firstSample(bottom));

    // With the only thread taken by other work, tearing down does not wait for it.
    std::mutex mutex;
    std::condition_variable changed;
    bool release = false;
    bool taken = false;
    QThreadPool::globalInstance()->start([&]() {
        std::unique_lock<std::mutex> lock(mutex);
        taken = true;
        changed.wait(lock, [&]() { return release; });
    });
    EXPECT_TRUE(waitUntil([&]() {
        std::lock_guard<std::mutex> lock(mutex);

        return taken;
    }));
    const int cooks = effectOf(bottom)->gate->started();
    const std::shared_ptr<CookGate> gate = effectOf(bottom)->gate;
    gainOf(bottom)->setValue(7.);
    QCoreApplication::processEvents();
    EXPECT_TRUE(scheduler().published(bottom).cooking);
    bottom->destroyNode(true, false);
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
        changed.notify_all();
    }
    QThreadPool::globalInstance()->waitForDone();
    EXPECT_EQ(cooks, gate->started());
}

TEST_F(CurveNetCookSchedulerTest, FlippingExpressionFailureStands)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    ASSERT_NO_THROW(gainOf(node)->setExpression(0, "[4., 5.][0 if frame != 3 else 9]", false, false));
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);

    ASSERT_TRUE(pumpUntil([&]() { return isSettled(node); }));
    EXPECT_NE(std::string::npos, scheduler().published(node).error.find("frame 3"));
    const int cooks = gate->started();
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    EXPECT_TRUE(isIdle(node));
    EXPECT_EQ(cooks, gate->started());

    ASSERT_NO_THROW(gainOf(node)->setExpression(0, "frame + 1", false, false));
    ASSERT_TRUE(pumpUntil([&]() { return firstSample(node) == 2.; }));
    EXPECT_TRUE(scheduler().published(node).error.empty());
}

TEST_F(CurveNetCookSchedulerTest, EvictedInputsOfFailedNodeSettle)
{
    const NodePtr left = makeNode();
    const NodePtr right = makeNode();
    const NodePtr join = makeNode();
    const NodePtr failing = makeNode();
    const NodePtr bottom = makeNode();
    ASSERT_TRUE(effectOf(left) && effectOf(right) && effectOf(join) && effectOf(failing) && effectOf(bottom));
    gainOf(right)->setValue(2.);
    gainOf(failing)->setValue(-1.);
    connectNodes(left, failing, 0, true);
    connectNodes(failing, join, 0, true);
    connectNodes(right, join, 1, true);
    connectNodes(join, bottom, 0, true);
    connectNodes(left, bottom, 1, true);

    // Room for the newest set only, so the two good inputs evict each other.
    scheduler().cache().setBudget(0);
    const SubscriptionPtr subscription = scheduler().subscribe(bottom, nullptr);
    EXPECT_TRUE(pumpUntil([&]() { return !scheduler().published(bottom).error.empty() && isIdle(left) && isIdle(right); }));
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    EXPECT_EQ(1, effectOf(left)->gate->started());
    EXPECT_EQ(1, effectOf(right)->gate->started());
    scheduler().cache().refreshBudget();
}

TEST_F(CurveNetCookSchedulerTest, CooksNonNodeCookable)
{
    const NodePtr node = makeNode(kCookableTestPluginID);
    ASSERT_TRUE(node != nullptr);
    EXPECT_TRUE(dynamic_cast<CurveNetNode*>(node->getEffectInstance().get()) == nullptr);
    ASSERT_TRUE(dynamic_cast<CurveNetCookable*>(node->getEffectInstance().get()) != nullptr);

    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && bool(scheduler().published(node).set); }));
    const CurveNetCookScheduler::Published published = scheduler().published(node);
    EXPECT_TRUE(published.error.empty());
    ASSERT_EQ(1u, published.set->curveCount());
    EXPECT_EQ(std::string("plain"), published.set->curve(0).name());
    EXPECT_EQ(10u, published.set->curve(0).sampleCount());
    EXPECT_EQ(5., published.set->curve(0).samples().front());
    EXPECT_TRUE(scheduler().lookup(node) == published.set);

    // The cook's warning is the node's persistent warning.
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_EQ(std::string("plain warning"), message.toStdString());
}

TEST_F(CurveNetCookSchedulerTest, NewDemandRecooksWithTheSameHash)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && bool(scheduler().published(node).set); }));
    const CurveNetSampleSetConstPtr projectSet = scheduler().published(node).set;
    ASSERT_EQ(1, gate->started());
    EXPECT_TRUE(projectSet->curve(0).isUnbounded());
    EXPECT_EQ(1., projectSet->curve(0).startFrame());
    EXPECT_EQ(10u, projectSet->curve(0).sampleCount());

    const U64 hash = node->getContentHash();
    subscription->setExtraDemand(CurveNetDemand::frames(-5., 30.));
    EXPECT_TRUE(subscription->extraDemand() == CurveNetDemand::frames(-5., 30.));
    ASSERT_TRUE(pumpUntil([&]() { return gate->started() == 2 && isIdle(node); }));
    EXPECT_EQ(hash, node->getContentHash());
    const CurveNetSampleSetConstPtr wideSet = scheduler().published(node).set;
    ASSERT_TRUE(wideSet != nullptr);
    EXPECT_EQ(-5., wideSet->curve(0).startFrame());
    EXPECT_EQ(36u, wideSet->curve(0).sampleCount());
    EXPECT_EQ(1., wideSet->curve(0).samples().front());

    // The same demand again is the same cook.
    subscription->setExtraDemand(CurveNetDemand::frames(-5., 30.));
    pumpPosted();
    EXPECT_TRUE(isIdle(node));
    EXPECT_EQ(2, gate->started());
    EXPECT_EQ(wideSet, scheduler().published(node).set);

    // Back to the project range, whose cook is still cached.
    subscription->setExtraDemand(CurveNetDemand());
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && (scheduler().published(node).set == projectSet); }));
    EXPECT_EQ(2, gate->started());
}

TEST_F(CurveNetCookSchedulerTest, CustomRangeIgnoresDemand)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    KnobChoice* const range = dynamic_cast<KnobChoice*>(effectOf(node)->getAttributeKnob(kCurveNetNodeParamRange).get());
    KnobDouble* const start = dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob(kCurveNetNodeParamStart).get());
    KnobDouble* const end = dynamic_cast<KnobDouble*>(effectOf(node)->getAttributeKnob(kCurveNetNodeParamEnd).get());
    ASSERT_TRUE(range != nullptr && start != nullptr && end != nullptr);
    range->setValue((int)CurveNetRangeMode::Custom);
    start->setValue(3.);
    end->setValue(7.);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && bool(scheduler().published(node).set); }));
    const CurveNetSampleSetConstPtr set = scheduler().published(node).set;
    ASSERT_EQ(1, gate->started());
    EXPECT_FALSE(set->curve(0).isUnbounded());
    EXPECT_EQ(5u, set->curve(0).sampleCount());

    subscription->setExtraDemand(CurveNetDemand::frames(-50., 50.));
    pumpPosted();
    EXPECT_TRUE(isIdle(node));
    EXPECT_EQ(1, gate->started());
    EXPECT_EQ(set, scheduler().published(node).set);
}

TEST_F(CurveNetCookSchedulerTest, DemandReachesUpstream)
{
    const NodePtr top = makeNode();
    const NodePtr bottom = makeNode();
    ASSERT_TRUE(effectOf(top) && effectOf(bottom));
    connectNodes(top, bottom, 0, true);
    const SubscriptionPtr subscription = scheduler().subscribe(bottom, nullptr, CurveNetDemand::frames(20., 25.));
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(bottom) && bool(scheduler().published(bottom).set); }));
    const CurveNetSampleSetConstPtr bottomSet = scheduler().published(bottom).set;
    EXPECT_EQ(1., bottomSet->curve(0).startFrame());
    EXPECT_EQ(25., bottomSet->curve(0).endFrame());
    // Top is cooked out to frame 25 too, so the last sample reads it: 1 + 1.
    EXPECT_EQ(2., bottomSet->curve(0).samples().back());
    const CurveNetSampleSetConstPtr topSet = scheduler().lookup(top);
    ASSERT_TRUE(topSet != nullptr);
    EXPECT_LE(topSet->curve(0).startFrame(), 1.);
    EXPECT_GE(topSet->curve(0).endFrame(), 25.);
    EXPECT_EQ(1, effectOf(top)->gate->started());
    EXPECT_EQ(1, effectOf(bottom)->gate->started());
}

TEST_F(CurveNetCookSchedulerTest, UserCancelKeepsPreviousSet)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    ASSERT_EQ(1., firstSample(node));
    const U64 goodHash = node->getContentHash();
    const CurveNetSampleSetConstPtr good = scheduler().published(node).set;

    gate->hold(2);
    gainOf(node)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return gate->running() == 1; }));
    const U64 cancelledHash = node->getContentHash();
    scheduler().cancelByUser(node);
    ASSERT_TRUE(pumpUntil([&]() { return scheduler().published(node).cancelled; }));
    ASSERT_TRUE(waitUntil([&]() { return gate->running() == 0; }));

    const CurveNetCookScheduler::Published published = scheduler().published(node);
    EXPECT_FALSE(published.cooking);
    EXPECT_TRUE(published.error.empty());
    EXPECT_EQ(cancelledHash, published.cancelledHash);
    EXPECT_EQ(node->getFullyQualifiedName(), published.cancelledNode);
    EXPECT_EQ(good, published.set);
    EXPECT_EQ(goodHash, published.hash);
    EXPECT_EQ(good, scheduler().cache().lookup(goodHash));
    EXPECT_EQ(1, gate->cancelled());
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(CurveNetCookSchedulerTest, UserCancelStandsUntilEdit)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));

    gate->hold(2);
    gainOf(node)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return gate->running() == 1; }));
    scheduler().cancelByUser(node);
    ASSERT_TRUE(pumpUntil([&]() { return scheduler().published(node).cancelled; }));
    const int cooks = gate->started();
    pumpPosted();
    QThread::msleep(50);
    pumpPosted();
    EXPECT_EQ(cooks, gate->started());
    EXPECT_TRUE(scheduler().published(node).cancelled);

    // A second subscriber of the same state does not recook it either.
    const SubscriptionPtr another = scheduler().subscribe(node, nullptr);
    pumpPosted();
    EXPECT_EQ(cooks, gate->started());
    EXPECT_TRUE(scheduler().published(node).cancelled);

    gate->open();
    gainOf(node)->setValue(3.);
    ASSERT_TRUE(pumpUntil([&]() { return firstSample(node) == 3.; }));
    EXPECT_FALSE(scheduler().published(node).cancelled);
    EXPECT_EQ(cooks + 1, gate->started());

    // The edit dropped the cancel, so the cancelled state cooks once it comes back.
    gainOf(node)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return firstSample(node) == 2.; }));
    EXPECT_FALSE(scheduler().published(node).cancelled);
}

TEST_F(CurveNetCookSchedulerTest, UserCancelDoesNotFailDownstream)
{
    const NodePtr top = makeNode();
    const NodePtr bottom = makeNode();
    ASSERT_TRUE(effectOf(top) && effectOf(bottom));
    connectNodes(top, bottom, 0, true);
    const SubscriptionPtr subscription = scheduler().subscribe(bottom, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(bottom); }));
    ASSERT_EQ(2., firstSample(bottom));
    const std::shared_ptr<CookGate> topGate = effectOf(top)->gate;
    const std::shared_ptr<CookGate> bottomGate = effectOf(bottom)->gate;

    topGate->hold(2);
    gainOf(top)->setValue(5.);
    ASSERT_TRUE(pumpUntil([&]() { return topGate->running() == 1; }));
    scheduler().cancelByUser(top);
    ASSERT_TRUE(pumpUntil([&]() { return scheduler().published(bottom).cancelled && isIdle(bottom); }));

    const CurveNetCookScheduler::Published published = scheduler().published(bottom);
    EXPECT_TRUE(published.error.empty());
    EXPECT_EQ(top->getFullyQualifiedName(), published.cancelledNode);
    EXPECT_EQ(bottom->getContentHash(), published.cancelledHash);
    EXPECT_EQ(2., firstSample(bottom));
    EXPECT_EQ(1, bottomGate->started());
    EXPECT_FALSE(bottom->hasPersistentMessage());
    EXPECT_FALSE(top->hasPersistentMessage());

    topGate->open();
    gainOf(top)->setValue(6.);
    ASSERT_TRUE(pumpUntil([&]() { return firstSample(bottom) == 7.; }));
    EXPECT_FALSE(scheduler().published(bottom).cancelled);
}

TEST_F(CurveNetCookSchedulerTest, UserCancelOfQueuedJob)
{
    const SingleThreadPool pool;
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    ASSERT_EQ(1., firstSample(node));

    std::mutex mutex;
    std::condition_variable changed;
    bool release = false;
    bool taken = false;
    QThreadPool::globalInstance()->start([&]() {
        std::unique_lock<std::mutex> lock(mutex);
        taken = true;
        changed.wait(lock, [&]() { return release; });
    });
    ASSERT_TRUE(waitUntil([&]() {
        std::lock_guard<std::mutex> lock(mutex);

        return taken;
    }));
    const int cooks = gate->started();
    gainOf(node)->setValue(2.);
    QCoreApplication::processEvents();
    EXPECT_TRUE(scheduler().published(node).cooking);
    scheduler().cancelByUser(node);
    ASSERT_TRUE(pumpUntil([&]() { return scheduler().published(node).cancelled; }));
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
        changed.notify_all();
    }
    QThreadPool::globalInstance()->waitForDone();
    pumpPosted();

    EXPECT_EQ(cooks, gate->started());
    EXPECT_TRUE(scheduler().published(node).cancelled);
    EXPECT_FALSE(scheduler().published(node).cooking);
    EXPECT_EQ(1., firstSample(node));
}

TEST_F(CurveNetCookSchedulerTest, CookDependencyCooksFirst)
{
    const NodePtr dependency = makeNode();
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(dependency) && effectOf(node));
    gainOf(dependency)->setValue(10.);
    effectOf(node)->setCookDependencies({ dependency });
    effectOf(dependency)->setHashDependents({ node });

    effectOf(dependency)->gate->hold(1);
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(waitUntil([&]() { return effectOf(dependency)->gate->running() == 1; }));
    pumpPosted();
    EXPECT_EQ(0, effectOf(node)->gate->started());
    EXPECT_TRUE(scheduler().published(node).cooking);

    effectOf(dependency)->gate->open();
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    // Its set is not an input: only its own gain.
    EXPECT_EQ(1., firstSample(node));
    EXPECT_EQ(1, effectOf(dependency)->gate->started());
    EXPECT_EQ(1, effectOf(node)->gate->started());
    EXPECT_TRUE(scheduler().lookup(dependency) != nullptr);
}

TEST_F(CurveNetCookSchedulerTest, CookDependencyPublishedBeforeCook)
{
    const NodePtr dependency = makeNode();
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(dependency) && effectOf(node));
    effectOf(node)->setCookDependencies({ dependency });
    effectOf(dependency)->setHashDependents({ node });
    CurveNetCookScheduler* const cooks = &scheduler();
    const std::shared_ptr<std::atomic<int>> cooksBeforePublish = std::make_shared<std::atomic<int>>(0);
    const NodeWPtr weakDependency = dependency;
    effectOf(node)->onCook = [cooks, weakDependency, cooksBeforePublish]() {
        if (!cooks->lookup(weakDependency.lock())) {
            ++*cooksBeforePublish;
        }
    };

    effectOf(dependency)->gate->hold(1);
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(waitUntil([&]() { return effectOf(dependency)->gate->running() == 1; }));
    effectOf(dependency)->gate->open();
    // Without the event loop the dependency is never published, so the node's job must still be
    // waiting once the dependency's has finished, when a worker would have handed it to the pool.
    ASSERT_TRUE(waitUntil([&]() { return CurveNetCookScheduler::unfinishedCooksOf(effectOf(dependency), false) == 0; }));
    EXPECT_EQ(1, CurveNetCookScheduler::unfinishedCooksOf(effectOf(node), false));
    EXPECT_EQ(0, CurveNetCookScheduler::unfinishedCooksOf(effectOf(node), true));
    EXPECT_EQ(0, effectOf(node)->gate->started());

    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    EXPECT_TRUE(scheduler().published(node).error.empty()) << scheduler().published(node).error;
    EXPECT_EQ(1, effectOf(node)->gate->started());
    EXPECT_EQ(0, cooksBeforePublish->load());
}

TEST_F(CurveNetCookSchedulerTest, CookDependencyEditedContinuouslyStillUpdatesDependent)
{
    const NodePtr dependency = makeNode();
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(dependency) && effectOf(node));
    effectOf(node)->setCookDependencies({ dependency });
    const std::shared_ptr<CookGate> gate = effectOf(dependency)->gate;
    gate->hold(1000);

    // The dependency drives the node's gain, as a knob driven by its set: the node's hash moves
    // only when it takes a set the dependency shows.
    const SubscriptionPtr driver = scheduler().subscribe(dependency, [&]() {
        if (scheduler().published(dependency).set && (gainOf(node)->getValue() != firstSample(dependency))) {
            gainOf(node)->setValue(firstSample(dependency));
        }
    });
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(waitUntil([&]() { return gate->running() == 1; }));

    // Edits bringing back hashes cooked for before, until the dependency's cook is left running.
    for (int edit = 1; edit <= 5; ++edit) {
        gainOf(dependency)->setValue((edit % 2) ? 2. : 1.);
        ASSERT_TRUE(pumpUntil([&]() { return (gate->started() == edit + 1) && (gate->cancelled() == edit); })) << edit;
    }
    gainOf(dependency)->setValue(1.);
    for (int i = 0; i < 50; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    ASSERT_EQ(6, gate->started());
    ASSERT_EQ(5, gate->cancelled());
    EXPECT_EQ(0, effectOf(node)->gate->started());

    // Shown but never published while the edits go on, the dependency's set still lets the node
    // cook, and the node shows what it made while the dependency's next cook runs.
    gate->release(6);
    ASSERT_TRUE(pumpUntil([&]() { return firstSample(node) == 2.; }));
    EXPECT_EQ(2., firstSample(dependency));
    EXPECT_TRUE(scheduler().published(dependency).cooking);
    EXPECT_EQ(1, effectOf(node)->gate->started());
    ASSERT_TRUE(waitUntil([&]() { return gate->started() == 7; }));
    EXPECT_EQ(1, gate->running());

    gate->open();
    ASSERT_TRUE(pumpUntil([&]() { return isSettled(dependency) && isSettled(node) && (firstSample(node) == 1.); }));
    EXPECT_EQ(1., firstSample(dependency));
    EXPECT_EQ(scheduler().published(node).hash, node->getContentHash());
    EXPECT_TRUE(scheduler().published(node).error.empty()) << scheduler().published(node).error;
}

TEST_F(CurveNetCookSchedulerTest, CookDependencyFailurePropagates)
{
    const NodePtr dependency = makeNode();
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(dependency) && effectOf(node));
    gainOf(dependency)->setValue(-1.);
    effectOf(node)->setCookDependencies({ dependency });
    effectOf(dependency)->setHashDependents({ node });

    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return !scheduler().published(node).error.empty(); }));
    EXPECT_NE(std::string::npos, scheduler().published(node).error.find("gain is negative"));
    EXPECT_FALSE(bool(scheduler().published(node).set));
    EXPECT_EQ(0, effectOf(node)->gate->started());
    EXPECT_TRUE(dependency->hasPersistentMessage());
    EXPECT_FALSE(node->hasPersistentMessage());

    gainOf(dependency)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && bool(scheduler().published(node).set); }));
    EXPECT_TRUE(scheduler().published(node).error.empty());
    EXPECT_EQ(1, effectOf(node)->gate->started());
}

TEST_F(CurveNetCookSchedulerTest, CookDependencyEditRecooksDependent)
{
    const NodePtr dependency = makeNode();
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(dependency) && effectOf(node));
    effectOf(node)->setCookDependencies({ dependency });
    effectOf(dependency)->setHashDependents({ node });

    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    ASSERT_EQ(1, effectOf(node)->gate->started());
    const U64 hash = node->getContentHash();

    // A cook of the dependency held mid-way holds the dependent's back too, and an edit
    // meanwhile cancels the held one.
    effectOf(dependency)->gate->hold(2);
    gainOf(dependency)->setValue(3.);
    EXPECT_NE(hash, node->getContentHash());
    ASSERT_TRUE(pumpUntil([&]() { return effectOf(dependency)->gate->running() == 1; }));
    EXPECT_EQ(1, effectOf(node)->gate->started());
    gainOf(dependency)->setValue(4.);
    ASSERT_TRUE(pumpUntil([&]() { return effectOf(dependency)->gate->cancelled() == 1; }));
    effectOf(dependency)->gate->open();
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && (effectOf(node)->gate->started() == 2); }));
    EXPECT_EQ(3, effectOf(dependency)->gate->started());
    EXPECT_EQ(scheduler().published(node).hash, node->getContentHash());

    // Cancelling the dependency's cook cancels the dependent's, without failing it.
    effectOf(dependency)->gate->hold(4);
    gainOf(dependency)->setValue(5.);
    ASSERT_TRUE(pumpUntil([&]() { return effectOf(dependency)->gate->running() == 1; }));
    scheduler().cancelByUser(dependency);
    ASSERT_TRUE(pumpUntil([&]() { return scheduler().published(node).cancelled && isIdle(node); }));
    EXPECT_EQ(dependency->getFullyQualifiedName(), scheduler().published(node).cancelledNode);
    EXPECT_TRUE(scheduler().published(node).error.empty());
    EXPECT_EQ(2, effectOf(node)->gate->started());
}

TEST_F(CurveNetCookSchedulerTest, SingleThreadPoolNoDeadlock)
{
    const SingleThreadPool pool;
    const NodePtr first = makeNode();
    const NodePtr second = makeNode();
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(first) && effectOf(second) && effectOf(node));
    connectNodes(first, second, 0, true);
    effectOf(node)->setCookDependencies({ second, first });
    effectOf(first)->setHashDependents({ node });
    effectOf(second)->setHashDependents({ node });

    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && bool(scheduler().published(node).set); }));
    EXPECT_EQ(1., firstSample(node));
    EXPECT_EQ(1, effectOf(first)->gate->started());
    EXPECT_EQ(1, effectOf(second)->gate->started());
    EXPECT_EQ(1, effectOf(node)->gate->started());

    gainOf(first)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && (effectOf(node)->gate->started() == 2); }));
    EXPECT_EQ(2, effectOf(second)->gate->started());
    EXPECT_EQ(2, effectOf(first)->gate->started());
}

namespace {

// Records what the scheduler shows in the Progress panel, until the end of the scope.
class ProgressRecorder {
public:
    explicit ProgressRecorder(CurveNetCookScheduler* scheduler)
        : _scheduler(scheduler)
    {
        CurveNetCookScheduler::ProgressSink sink;
        sink.start = [this](const NodePtr& node, const std::string& message) {
            starts.push_back(std::make_pair(node.get(), message));
        };
        sink.update = [this](const NodePtr& /*node*/, double /*progress*/) {
            ++updates;

            return keepGoing;
        };
        sink.end = [this](const NodePtr& node) { ends.push_back(node.get()); };
        _scheduler->setProgressSinkForTesting(sink);
    }

    ~ProgressRecorder()
    {
        _scheduler->setProgressSinkForTesting(CurveNetCookScheduler::ProgressSink());
    }

    std::vector<std::pair<const Node*, std::string>> starts;
    std::vector<const Node*> ends;
    int updates = 0;
    bool keepGoing = true;

private:
    CurveNetCookScheduler* const _scheduler;
};

} // namespace

TEST_F(CurveNetCookSchedulerTest, LongCookStartsProgressTask)
{
    ProgressRecorder recorder(&scheduler());
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    gate->hold(1);
    const std::chrono::steady_clock::time_point subscribed = std::chrono::steady_clock::now();
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return !recorder.starts.empty(); }));
    EXPECT_GE(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - subscribed).count(), 500);
    ASSERT_EQ(1u, recorder.starts.size());
    EXPECT_EQ(node.get(), recorder.starts[0].first);
    EXPECT_EQ("Cooking " + node->getLabel(), recorder.starts[0].second);
    ASSERT_TRUE(pumpUntil([&]() { return recorder.updates > 0; }));
    EXPECT_TRUE(recorder.ends.empty());

    gate->open();
    ASSERT_TRUE(pumpUntil([&]() { return !recorder.ends.empty(); }));
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    EXPECT_EQ(std::vector<const Node*>({ node.get() }), recorder.ends);
    EXPECT_EQ(1u, recorder.starts.size());
    EXPECT_FALSE(scheduler().published(node).cancelled);
    EXPECT_EQ(1., firstSample(node));
}

TEST_F(CurveNetCookSchedulerTest, ProgressCancelIsUserCancel)
{
    ProgressRecorder recorder(&scheduler());
    recorder.keepGoing = false;
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    gate->hold(1);
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return scheduler().published(node).cancelled; }));
    ASSERT_TRUE(waitUntil([&]() { return gate->running() == 0; }));
    pumpPosted();

    EXPECT_EQ(1u, recorder.starts.size());
    EXPECT_EQ(std::vector<const Node*>({ node.get() }), recorder.ends);
    EXPECT_EQ(1, gate->cancelled());
    EXPECT_EQ(1, gate->started());
    EXPECT_FALSE(scheduler().published(node).cooking);
    EXPECT_FALSE(bool(scheduler().published(node).set));
    EXPECT_TRUE(scheduler().published(node).error.empty());
}

TEST_F(CurveNetCookSchedulerTest, ShortCookShowsNoTask)
{
    ProgressRecorder recorder(&scheduler());
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node); }));
    const std::chrono::steady_clock::time_point until = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);
    ASSERT_TRUE(pumpUntil([&]() { return std::chrono::steady_clock::now() >= until; }));

    EXPECT_TRUE(recorder.starts.empty());
    EXPECT_TRUE(recorder.ends.empty());
    EXPECT_EQ(0, recorder.updates);
}

TEST_F(CurveNetCookSchedulerTest, SupersededCookEndsTask)
{
    ProgressRecorder recorder(&scheduler());
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    const std::shared_ptr<CookGate> gate = effectOf(node)->gate;
    gate->hold(2);
    const SubscriptionPtr subscription = scheduler().subscribe(node, nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return recorder.starts.size() == 1; }));

    // The held cook only ends by being cancelled, here by the edit.
    gainOf(node)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return !recorder.ends.empty(); }));
    EXPECT_EQ(node.get(), recorder.ends[0]);
    EXPECT_TRUE(waitUntil([&]() { return gate->cancelled() == 1; }));
    EXPECT_FALSE(scheduler().published(node).cancelled);

    gate->open();
    ASSERT_TRUE(pumpUntil([&]() { return isIdle(node) && (recorder.ends.size() == recorder.starts.size()); }));
    EXPECT_FALSE(scheduler().published(node).cancelled);
    EXPECT_EQ(2., firstSample(node));
}
