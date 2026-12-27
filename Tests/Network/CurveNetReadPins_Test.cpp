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
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kReadPinsTestPluginID = "test.natron.network.CurveNetReadPins";

// Cooks one curve, "out", every sample the gain; a negative gain fails.
class ReadPinsTestNode
    : public CurveNetNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new ReadPinsTestNode(node);
    }

    explicit ReadPinsTestNode(NodePtr node)
        : CurveNetNode(node)
    {
    }

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
    {
        ++cooks;
        while (holding.load() && !context.isCancelled()) {
            QThread::msleep(1);
        }
        if (context.isCancelled()) {
            return false;
        }
        CurveNetKnobValues gain;
        if (!sampleKnob(context, getAttributeKnob("gain"), 0, &gain, error)) {
            return false;
        }
        if (gain[0] < 0.) {
            *error = "gain is negative";

            return false;
        }
        CurveNetDescription curve = context.describeCurve("out");
        for (std::size_t i = 0; i < context.sampleCount(); ++i) {
            curve.samples.push_back(gain[i]);
        }

        return out->addCurve(std::move(curve), error);
    }

    std::atomic<int> cooks { 0 };

    // While set, a cook waits for its cancelling.
    std::atomic<bool> holding { false };
};

void
registerReadPinsTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        NetworkNodeLayout layout;
        layout.pluginId = kReadPinsTestPluginID;
        layout.label = "Test Curve Read Pins Node";
        layout.grouping = "Test/Network";
        layout.targets = { kCurveNetTarget };
        layout.pages = { "Main" };
        NetworkAttribute gain;
        gain.name = "gain";
        gain.label = "Gain";
        gain.page = "Main";
        gain.knob = NetworkKnobKind::Double;
        gain.defaults = { 1. };
        layout.attributes = { gain };
        OutputPortDescriptor out;
        out.name = "out";
        out.type = kCurveNetPortType;
        out.typeClass = PortTypeClass::Curve;
        layout.outputs = { out };
        CurveNetNode::addCurvePage(&layout);
        layout.buildEffect = &ReadPinsTestNode::build;
        const NetworkNodeLayout* added = NetworkNode::addLayout(layout);
        testRegisteredPluginIds().insert(added->pluginId);
        (void)NetworkNode::registerPlugin(*added);
    });
}

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class CurveNetReadPinsTest
    : public BaseTest {
protected:
    typedef std::unique_ptr<CurveNetReadPins::Handle> HandlePtr;

    virtual void SetUp() OVERRIDE
    {
        registerReadPinsTestPluginOnce();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(range != nullptr);
        range->setValue(1, ViewSpec::all(), 0);
        range->setValue(10, ViewSpec::all(), 1);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    CurveNetReadPins& pins()
    {
        return *getApp()->getCurveNetReadPins();
    }

    NodePtr makeNode()
    {
        CreateNodeArgs args(kReadPinsTestPluginID, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }

    static ReadPinsTestNode* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<ReadPinsTestNode*>(node->getEffectInstance().get()) : nullptr;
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

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    bool isIdle(const NodePtr& node)
    {
        return !getApp()->getCurveNetCookScheduler()->published(node).cooking;
    }

    // The first sample of the pinned set, -1 when there is none.
    double pinnedSample(const NodePtr& node)
    {
        const CurveNetReadPins::PinConstPtr pin = pins().pin(node);

        return pin->set ? pin->set->curve(0).samples().front() : -1.;
    }

    static CurveNetReadPins::ReaderPtr counter(int* calls)
    {
        return std::make_shared<CurveNetReadPins::Reader>([calls]() { ++*calls; });
    }
};

TEST_F(CurveNetReadPinsTest, EmptyUntilFirstPublish)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);

    CurveNetReadPins::PinConstPtr pin = pins().pin(node);
    ASSERT_TRUE(pin != nullptr);
    EXPECT_FALSE(bool(pin->set));
    EXPECT_EQ(0u, pin->serial);
    EXPECT_EQ(0, effectOf(node)->cooks.load());

    int calls = 0;
    const CurveNetReadPins::ReaderPtr reader = counter(&calls);
    const HandlePtr handle = pins().acquire(node, reader);
    ASSERT_TRUE(handle != nullptr);
    pin = pins().pin(node);
    EXPECT_FALSE(bool(pin->set));
    EXPECT_EQ(0u, pin->cookHash);
    const U64 emptySerial = pin->serial;
    EXPECT_NE(0u, emptySerial);

    ASSERT_TRUE(pumpUntil([&]() { return calls > 0; }));
    pin = pins().pin(node);
    ASSERT_TRUE(bool(pin->set));
    EXPECT_EQ(node->getContentHash(), pin->cookHash);
    EXPECT_GT(pin->serial, emptySerial);
    EXPECT_TRUE(pin->error.empty());
    EXPECT_EQ(1., pinnedSample(node));
    EXPECT_EQ(1, calls);
}

TEST_F(CurveNetReadPinsTest, SwapsOnPublishAndInvalidatesReaders)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);

    int firstCalls = 0;
    int secondCalls = 0;
    int droppedCalls = 0;
    const CurveNetReadPins::ReaderPtr first = counter(&firstCalls);
    const CurveNetReadPins::ReaderPtr second = counter(&secondCalls);
    CurveNetReadPins::ReaderPtr dropped = counter(&droppedCalls);
    const HandlePtr firstHandle = pins().acquire(node, first);
    const HandlePtr secondHandle = pins().acquire(node, second);
    const HandlePtr droppedHandle = pins().acquire(node, dropped);
    // Readers are held weakly: one that is gone is not called, and its handle still counts.
    dropped.reset();

    ASSERT_TRUE(pumpUntil([&]() { return (firstCalls > 0) && (secondCalls > 0) && isIdle(node); }));
    const CurveNetReadPins::PinConstPtr before = pins().pin(node);
    EXPECT_NE(0u, before->serial);
    EXPECT_EQ(1, effectOf(node)->cooks.load());

    gainOf(node)->setValue(3.);
    const U64 hash = node->getContentHash();
    // Nothing changes until the scheduler publishes.
    EXPECT_EQ(before, pins().pin(node));
    ASSERT_TRUE(pumpUntil([&]() { return (firstCalls > 1) && (secondCalls > 1); }));
    const CurveNetReadPins::PinConstPtr after = pins().pin(node);
    EXPECT_NE(before, after);
    EXPECT_EQ(hash, after->cookHash);
    EXPECT_NE(before->cookHash, after->cookHash);
    EXPECT_GT(after->serial, before->serial);
    EXPECT_EQ(3., pinnedSample(node));
    // The pin that was read stays as it was.
    EXPECT_EQ(1., before->set->curve(0).samples().front());

    pumpPosted();
    EXPECT_EQ(2, firstCalls);
    EXPECT_EQ(2, secondCalls);
    EXPECT_EQ(0, droppedCalls);
}

TEST_F(CurveNetReadPinsTest, FailedCookKeepsLastPin)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);

    int calls = 0;
    const CurveNetReadPins::ReaderPtr reader = counter(&calls);
    const HandlePtr handle = pins().acquire(node, reader);
    ASSERT_TRUE(pumpUntil([&]() { return calls > 0; }));
    const CurveNetReadPins::PinConstPtr good = pins().pin(node);
    ASSERT_TRUE(bool(good->set));

    gainOf(node)->setValue(-1.);
    const U64 failing = node->getContentHash();
    ASSERT_TRUE(pumpUntil([&]() { return !pins().pin(node)->error.empty(); }));
    const CurveNetReadPins::PinConstPtr failed = pins().pin(node);
    EXPECT_EQ(good->set, failed->set);
    EXPECT_EQ(good->cookHash, failed->cookHash);
    EXPECT_EQ(good->serial, failed->serial);
    EXPECT_EQ("gain is negative", failed->error);
    EXPECT_EQ(failing, failed->errorHash);
    EXPECT_EQ(1., pinnedSample(node));
    pumpPosted();
    // Readers read the same set as before, so they are not told.
    EXPECT_EQ(1, calls);

    // A render waiting for the failing state learns of the failure.
    CurveNetReadPins::WaitResult result = CurveNetReadPins::WaitResult::eUnread;
    std::string error;
    std::thread waiter([&]() { result = pins().waitFor(node, failing, nullptr, &error); });
    waiter.join();
    EXPECT_EQ(CurveNetReadPins::WaitResult::eFailed, result);
    EXPECT_EQ("gain is negative", error);

    gainOf(node)->setValue(4.);
    ASSERT_TRUE(pumpUntil([&]() { return calls > 1; }));
    ASSERT_TRUE(pumpUntil([&]() { return pins().pin(node)->error.empty(); }));
    EXPECT_EQ(4., pinnedSample(node));
    EXPECT_EQ(0u, pins().pin(node)->errorHash);
}

TEST_F(CurveNetReadPinsTest, ConcurrentPinReadDuringSwap)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);

    int calls = 0;
    const CurveNetReadPins::ReaderPtr reader = counter(&calls);
    const HandlePtr handle = pins().acquire(node, reader);
    ASSERT_TRUE(pumpUntil([&]() { return calls > 0; }));

    struct Seen {
        U64 cookHash;
        double sample;
    };
    std::atomic<bool> stop { false };
    std::mutex seenMutex;
    std::vector<Seen> seen;
    CurveNetReadPins& readPins = pins();
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&]() {
            std::vector<Seen> local;
            while (!stop.load()) {
                const CurveNetReadPins::PinConstPtr pin = readPins.pin(node);
                if (pin->set) {
                    local.push_back({ pin->cookHash, pin->set->curve(0).sample(5.) });
                }
            }
            std::lock_guard<std::mutex> lock(seenMutex);
            seen.insert(seen.end(), local.begin(), local.end());
        });
    }

    std::map<U64, double> gainOfHash;
    gainOfHash[node->getContentHash()] = 1.;
    for (int step = 2; step <= 30; ++step) {
        gainOf(node)->setValue((double)step);
        gainOfHash[node->getContentHash()] = (double)step;
        const int before = calls;
        ASSERT_TRUE(pumpUntil([&]() { return (calls > before) || (pinnedSample(node) == (double)step); }));
    }
    stop.store(true);
    for (std::thread& thread : readers) {
        thread.join();
    }

    ASSERT_FALSE(seen.empty());
    for (const Seen& value : seen) {
        const std::map<U64, double>::const_iterator found = gainOfHash.find(value.cookHash);
        ASSERT_TRUE(found != gainOfHash.end());
        EXPECT_EQ(found->second, value.sample);
    }
}

// Frames cached while a node was read before are keyed on the serial of the pin read then: a pin
// made when the node is read again must not repeat it.
TEST_F(CurveNetReadPinsTest, ReadAgainNeverRepeatsASerial)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);

    int calls = 0;
    const CurveNetReadPins::ReaderPtr reader = counter(&calls);
    HandlePtr handle = pins().acquire(node, reader);
    const U64 firstEmpty = pins().pin(node)->serial;
    ASSERT_TRUE(pumpUntil([&]() { return (calls > 0) && isIdle(node); }));
    const U64 firstSet = pins().pin(node)->serial;
    handle.reset();

    // The set cooked meanwhile is pinned again at once, under a serial of its own.
    handle = pins().acquire(node, reader);
    const CurveNetReadPins::PinConstPtr again = pins().pin(node);
    ASSERT_TRUE(bool(again->set));
    EXPECT_EQ(node->getContentHash(), again->cookHash);
    EXPECT_NE(firstEmpty, again->serial);
    EXPECT_NE(firstSet, again->serial);
    EXPECT_EQ(1, calls);

    gainOf(node)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return (calls > 1) && isIdle(node); }));
    EXPECT_EQ(2., pinnedSample(node));
    const U64 secondSet = pins().pin(node)->serial;
    EXPECT_NE(firstEmpty, secondSet);
    EXPECT_NE(firstSet, secondSet);
    EXPECT_NE(again->serial, secondSet);
}

TEST_F(CurveNetReadPinsTest, HandleDropUnsubscribes)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);

    int calls = 0;
    const CurveNetReadPins::ReaderPtr reader = counter(&calls);
    HandlePtr first = pins().acquire(node, reader);
    HandlePtr second = pins().acquire(node, reader);
    ASSERT_TRUE(pumpUntil([&]() { return (calls > 0) && isIdle(node); }));
    const int cooks = effectOf(node)->cooks.load();

    // One reader left keeps the node cooking.
    first.reset();
    EXPECT_TRUE(bool(pins().pin(node)->set));
    gainOf(node)->setValue(2.);
    ASSERT_TRUE(pumpUntil([&]() { return pinnedSample(node) == 2.; }));
    EXPECT_EQ(cooks + 1, effectOf(node)->cooks.load());

    second.reset();
    EXPECT_FALSE(bool(pins().pin(node)->set));
    EXPECT_EQ(0u, pins().pin(node)->serial);
    const int callsBefore = calls;
    gainOf(node)->setValue(5.);
    pumpPosted();
    EXPECT_EQ(cooks + 1, effectOf(node)->cooks.load());
    EXPECT_EQ(callsBefore, calls);

    std::thread waiter([&]() {
        EXPECT_EQ(CurveNetReadPins::WaitResult::eUnread, pins().waitFor(node, node->getContentHash(), nullptr));
    });
    waiter.join();
}

TEST_F(CurveNetReadPinsTest, WaitForReturnsOnPublishAndOnAbort)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);

    int calls = 0;
    const CurveNetReadPins::ReaderPtr reader = counter(&calls);
    const HandlePtr handle = pins().acquire(node, reader);
    const U64 hash = node->getContentHash();
    CurveNetReadPins& readPins = pins();

    std::atomic<bool> done { false };
    CurveNetReadPins::WaitResult result = CurveNetReadPins::WaitResult::eUnread;
    std::thread waiter([&]() {
        result = readPins.waitFor(node, hash, []() { return false; });
        done.store(true);
    });
    ASSERT_TRUE(pumpUntil([&]() { return done.load(); }));
    waiter.join();
    EXPECT_EQ(CurveNetReadPins::WaitResult::eReady, result);
    EXPECT_EQ(hash, pins().pin(node)->cookHash);

    // Waiting for a state never cooked returns once aborted.
    std::atomic<bool> abort { false };
    done.store(false);
    std::chrono::steady_clock::time_point returned;
    std::thread aborted([&]() {
        result = readPins.waitFor(node, hash + 1, [&abort]() { return abort.load(); });
        returned = std::chrono::steady_clock::now();
        done.store(true);
    });
    QThread::msleep(20);
    EXPECT_FALSE(done.load());
    const std::chrono::steady_clock::time_point aborting = std::chrono::steady_clock::now();
    abort.store(true);
    aborted.join();
    EXPECT_EQ(CurveNetReadPins::WaitResult::eAborted, result);
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(returned - aborting).count(), 100);

    // The main thread never waits.
    EXPECT_EQ(CurveNetReadPins::WaitResult::eAborted, pins().waitFor(node, hash + 1, nullptr));
}

TEST_F(CurveNetReadPinsTest, UserCancelFailsWait)
{
    const NodePtr node = makeNode();
    ASSERT_TRUE(effectOf(node) != nullptr);
    CurveNetCookScheduler* const scheduler = getApp()->getCurveNetCookScheduler();

    int calls = 0;
    const CurveNetReadPins::ReaderPtr reader = counter(&calls);
    const HandlePtr handle = pins().acquire(node, reader);
    ASSERT_TRUE(pumpUntil([&]() { return calls > 0; }));
    const CurveNetReadPins::PinConstPtr good = pins().pin(node);
    ASSERT_TRUE(bool(good->set));

    effectOf(node)->holding.store(true);
    const int cooks = effectOf(node)->cooks.load();
    gainOf(node)->setValue(2.);
    const U64 cancelled = node->getContentHash();
    ASSERT_TRUE(pumpUntil([&]() { return effectOf(node)->cooks.load() > cooks; }));

    // A render already waiting for the state learns of the cancel; it never takes the older set.
    CurveNetReadPins& readPins = pins();
    std::atomic<bool> done { false };
    CurveNetReadPins::WaitResult result = CurveNetReadPins::WaitResult::eUnread;
    std::string error;
    std::thread waiter([&]() {
        result = readPins.waitFor(node, cancelled, []() { return false; }, &error);
        done.store(true);
    });
    QThread::msleep(20);
    EXPECT_FALSE(done.load());
    scheduler->cancelByUser(node);
    ASSERT_TRUE(pumpUntil([&]() { return done.load(); }));
    waiter.join();
    EXPECT_EQ(CurveNetReadPins::WaitResult::eCancelled, result);
    EXPECT_NE(std::string::npos, error.find(node->getFullyQualifiedName()));
    EXPECT_NE(std::string::npos, error.find("cancelled"));

    const CurveNetReadPins::PinConstPtr pin = pins().pin(node);
    EXPECT_EQ(good->set, pin->set);
    EXPECT_EQ(good->cookHash, pin->cookHash);
    EXPECT_EQ(cancelled, pin->cancelledHash);
    EXPECT_TRUE(pin->error.empty());
    EXPECT_EQ(1., pinnedSample(node));

    // The wait for the state of an edit after the cancel ends with its set.
    effectOf(node)->holding.store(false);
    gainOf(node)->setValue(3.);
    const U64 edited = node->getContentHash();
    done.store(false);
    std::thread again([&]() {
        result = readPins.waitFor(node, edited, []() { return false; }, &error);
        done.store(true);
    });
    ASSERT_TRUE(pumpUntil([&]() { return done.load(); }));
    again.join();
    EXPECT_EQ(CurveNetReadPins::WaitResult::eReady, result);
    EXPECT_EQ(3., pinnedSample(node));
    EXPECT_TRUE(pins().pin(node)->cancelError.empty());
}
