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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <QCoreApplication>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "SceneTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
SceneLayerMemo::Key
makeKey(U64 digest)
{
    SceneLayerMemo::Key key;

    key.nodeDigest = digest;
    key.firstFrame = 1.;
    key.lastFrame = 100.;
    key.framesPerSecond = 24.;

    return key;
}

SceneLayerMemo::AuthorFunc
makeAuthor(int value)
{
    return [value](const SceneLayerEdit& edit, std::string* errorMessage) {
        return sceneTestAuthorSource(edit, value, errorMessage);
    };
}

PXR_NS::SdfLayerRefPtr
topLayer(const ScenePayload& payload)
{
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);

    return layers.empty() ? PXR_NS::SdfLayerRefPtr() : layers.back().layer;
}

ScenePayload
makePayload(int value)
{
    SceneLayerMemo memo;
    ScenePayload payload;
    std::string error;

    memo.produce(makeKey(value), ScenePayload(), "SceneLayerMemoTest", makeAuthor(value), &payload, &error);

    return payload;
}
} // anonymous namespace

TEST(SceneLayerMemoTest, UnchangedKeyReusesTheLayer)
{
    SceneLayerMemo memo;
    ScenePayload first, second;
    std::string error;

    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", makeAuthor(1), &first, &error)) << error;
    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", makeAuthor(1), &second, &error)) << error;

    EXPECT_EQ((U64)1, memo.getAuthorCount());
    EXPECT_TRUE(first.isSameStack(second));
    EXPECT_EQ(topLayer(first), topLayer(second));
    // A memoized layer is read-only, so a consumer cannot edit what other stacks share.
    EXPECT_FALSE(topLayer(first)->PermissionToEdit());
}

TEST(SceneLayerMemoTest, ChangedKeyAuthorsANewLayer)
{
    SceneLayerMemo memo;
    ScenePayload first, changedDigest, changedRange;
    std::string error;

    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", makeAuthor(1), &first, &error)) << error;
    ASSERT_TRUE(memo.produce(makeKey(2), ScenePayload(), "SceneLayerMemoTest", makeAuthor(2), &changedDigest, &error)) << error;
    EXPECT_EQ((U64)2, memo.getAuthorCount());
    EXPECT_NE(topLayer(first), topLayer(changedDigest));
    EXPECT_NE(first.getStackHash(), changedDigest.getStackHash());

    SceneLayerMemo::Key key = makeKey(2);
    key.lastFrame = 200.;
    ASSERT_TRUE(memo.produce(key, ScenePayload(), "SceneLayerMemoTest", makeAuthor(2), &changedRange, &error)) << error;
    EXPECT_EQ((U64)3, memo.getAuthorCount());
    // Authored again to the same content: the layer stages compose already is kept.
    EXPECT_EQ(topLayer(changedDigest), topLayer(changedRange));
    EXPECT_NE(changedDigest.getStackHash(), changedRange.getStackHash());
}

// A new upstream with the same content re-authors nothing: the memoized layer is put on top of
// the new upstream.
TEST(SceneLayerMemoTest, ChangedUpstreamReusesTheLayerOnTheNewStack)
{
    const ScenePayload upstreamA = makePayload(10);
    const ScenePayload upstreamB = makePayload(10);

    ASSERT_FALSE(upstreamA.isSameStack(upstreamB));
    ASSERT_EQ(upstreamA.getStackHash(), upstreamB.getStackHash());

    SceneLayerMemo memo;
    ScenePayload onA, onB;
    std::string error;
    ASSERT_TRUE(memo.produce(makeKey(1), upstreamA, "SceneLayerMemoTest", makeAuthor(1), &onA, &error)) << error;
    ASSERT_TRUE(memo.produce(makeKey(1), upstreamB, "SceneLayerMemoTest", makeAuthor(1), &onB, &error)) << error;

    EXPECT_EQ((U64)1, memo.getAuthorCount());
    EXPECT_EQ(topLayer(onA), topLayer(onB));
    EXPECT_EQ((std::size_t)2, onB.getNumLayers());
    EXPECT_EQ(topLayer(upstreamB), SceneOps::getLayers(onB)[0].layer);
}

TEST(SceneLayerMemoTest, FailedAuthoringKeepsThePreviousLayer)
{
    SceneLayerMemo memo;
    ScenePayload first, failed, again;
    std::string error;

    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", makeAuthor(1), &first, &error)) << error;

    const SceneLayerMemo::AuthorFunc failing = [](const SceneLayerEdit& /*edit*/, std::string* errorMessage) {
        *errorMessage = "authoring failed";

        return false;
    };
    error.clear();
    EXPECT_FALSE(memo.produce(makeKey(2), ScenePayload(), "SceneLayerMemoTest", failing, &failed, &error));
    EXPECT_EQ(std::string("authoring failed"), error);

    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", makeAuthor(1), &again, &error)) << error;
    EXPECT_EQ(topLayer(first), topLayer(again));
}

// A knob edited while the layer is authored: the layer holds the new value but the key was taken
// before, so it must not answer for that key once the edit is undone.
TEST(SceneLayerMemoTest, ALayerWhoseKeyMovedWhileAuthoringIsNotMemoized)
{
    SceneLayerMemo memo;
    ScenePayload edited, undone, again;
    std::string error;
    int live = 1;
    const SceneLayerMemo::AuthorFunc editingAuthor = [&live](const SceneLayerEdit& edit, std::string* errorMessage) {
        live = 2;

        return sceneTestAuthorSource(edit, live, errorMessage);
    };
    const SceneLayerMemo::AuthorFunc liveAuthor = [&live](const SceneLayerEdit& edit, std::string* errorMessage) {
        return sceneTestAuthorSource(edit, live, errorMessage);
    };
    const SceneLayerMemo::KeyCheckFunc keyStillValid = [&live](const SceneLayerMemo::Key& key) {
        return key == makeKey(live);
    };

    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", editingAuthor, &edited, &error, keyStillValid)) << error;
    EXPECT_EQ((U64)1, memo.getAuthorCount());
    ASSERT_TRUE(bool(topLayer(edited)));

    // Undo: the knob is back to the value the first key was taken under.
    live = 1;
    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", liveAuthor, &undone, &error, keyStillValid)) << error;
    EXPECT_EQ((U64)2, memo.getAuthorCount());
    EXPECT_NE(topLayer(edited), topLayer(undone));
    // The edited layer does not hash as if authored under the key it missed.
    EXPECT_NE(edited.getStackHash(), undone.getStackHash());
    int value = 0;
    ASSERT_TRUE(sceneTestReadSourceValue(edited, &value, &error)) << error;
    EXPECT_EQ(2, value);
    ASSERT_TRUE(sceneTestReadSourceValue(undone, &value, &error)) << error;
    EXPECT_EQ(1, value);

    // A layer whose key held is memoized as before.
    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", liveAuthor, &again, &error, keyStillValid)) << error;
    EXPECT_EQ((U64)2, memo.getAuthorCount());
    EXPECT_EQ(topLayer(undone), topLayer(again));
}

TEST(SceneLayerMemoTest, InvalidateForcesAuthoring)
{
    SceneLayerMemo memo;
    ScenePayload first, second;
    std::string error;

    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", makeAuthor(1), &first, &error)) << error;
    memo.invalidate();
    ASSERT_TRUE(memo.produce(makeKey(1), ScenePayload(), "SceneLayerMemoTest", makeAuthor(1), &second, &error)) << error;

    EXPECT_EQ((U64)2, memo.getAuthorCount());
    EXPECT_NE(topLayer(first), topLayer(second));
}

namespace {
// Produces key's layer as the evaluation context id does.
bool
produceIn(SceneLayerMemo* memo,
          U64 context,
          U64 key,
          ScenePayload* output)
{
    const SceneEvaluationContext::Scope scope(SceneEvaluationContext(context, context ? std::make_shared<const SceneLoadSet>(SceneLoadSet::none()) : SceneLoadSetPtr()));
    std::string error;
    const bool ok = memo->produce(makeKey(key), ScenePayload(), "SceneLayerMemoTest", makeAuthor((int)key), output, &error);

    EXPECT_TRUE(ok) << error;

    return ok;
}
} // anonymous namespace

TEST(SceneLayerMemoTest, AlternatingContextsKeepALayerEach)
{
    SceneLayerMemo memo;
    const U64 viewer = SceneEvaluationContext::makeId();
    ScenePayload viewerFirst, renderFirst, viewerSecond, renderSecond;

    ASSERT_TRUE(produceIn(&memo, viewer, 1, &viewerFirst));
    ASSERT_TRUE(produceIn(&memo, 0, 2, &renderFirst));
    ASSERT_TRUE(produceIn(&memo, viewer, 1, &viewerSecond));
    ASSERT_TRUE(produceIn(&memo, 0, 2, &renderSecond));

    EXPECT_EQ((U64)2, memo.getAuthorCount());
    EXPECT_EQ(topLayer(viewerFirst), topLayer(viewerSecond));
    EXPECT_EQ(topLayer(renderFirst), topLayer(renderSecond));
    EXPECT_NE(topLayer(viewerFirst), topLayer(renderFirst));
}

TEST(SceneLayerMemoTest, AContextTakesTheLayerAnotherHasForTheSameKey)
{
    SceneLayerMemo memo;
    const U64 viewer = SceneEvaluationContext::makeId();
    ScenePayload inViewer, inRender;

    ASSERT_TRUE(produceIn(&memo, viewer, 1, &inViewer));
    ASSERT_TRUE(produceIn(&memo, 0, 1, &inRender));

    EXPECT_EQ((U64)1, memo.getAuthorCount());
    EXPECT_EQ(topLayer(inViewer), topLayer(inRender));
}

TEST(SceneLayerMemoTest, TheLeastRecentlyUsedContextIsForgotten)
{
    SceneLayerMemo memo;
    std::vector<U64> contexts;
    ScenePayload payload;

    for (int i = 0; i < 5; ++i) {
        contexts.push_back(SceneEvaluationContext::makeId());
        ASSERT_TRUE(produceIn(&memo, contexts.back(), 10 + i, &payload));
    }
    EXPECT_EQ((U64)5, memo.getAuthorCount());
    // The last four are still kept; the first one is not.
    for (int i = 1; i < 5; ++i) {
        ASSERT_TRUE(produceIn(&memo, contexts[i], 10 + i, &payload));
    }
    EXPECT_EQ((U64)5, memo.getAuthorCount());
    ASSERT_TRUE(produceIn(&memo, contexts[0], 10, &payload));
    EXPECT_EQ((U64)6, memo.getAuthorCount());
}

TEST(SceneLayerMemoTest, InvalidateForgetsEveryContextsLayer)
{
    SceneLayerMemo memo;
    const U64 viewer = SceneEvaluationContext::makeId();
    ScenePayload payload;

    ASSERT_TRUE(produceIn(&memo, viewer, 1, &payload));
    ASSERT_TRUE(produceIn(&memo, 0, 2, &payload));
    memo.invalidate();
    ASSERT_TRUE(produceIn(&memo, viewer, 1, &payload));
    ASSERT_TRUE(produceIn(&memo, 0, 2, &payload));

    EXPECT_EQ((U64)4, memo.getAuthorCount());
}

namespace {
int
sourceValue(const PXR_NS::UsdStageRefPtr& stage)
{
    int value = 0;
    PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(kSceneTestPrimPath)) : PXR_NS::UsdPrim();

    if (!prim.IsValid() || !prim.GetAttribute(PXR_NS::TfToken(kSceneTestSourceAttribute)).Get(&value)) {
        return -1;
    }

    return value;
}
} // anonymous namespace

TEST(SceneQueryPoolTest, BorrowedStagesComposeThePayloadAndAreReused)
{
    SceneQueryPool pool(4);
    const ScenePayload a = makePayload(1);
    const ScenePayload b = makePayload(2);
    std::string error;
    const U64 opensBefore = SceneOps::getStageOpenCount();
    PXR_NS::UsdStage* stageA = nullptr;
    {
        SceneQueryPool::Lease lease = pool.borrow(a, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(1, sourceValue(lease.getStage()));
        stageA = lease.getStage().operator->();
        EXPECT_EQ((std::size_t)0, pool.getNumIdle());
    }
    EXPECT_EQ((std::size_t)1, pool.getNumIdle());

    {
        // The idle stage is synced to the new stack rather than a new one opened.
        SceneQueryPool::Lease lease = pool.borrow(b, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ(stageA, lease.getStage().operator->());
        EXPECT_EQ(2, sourceValue(lease.getStage()));

        // A second borrower at the same time gets a stage of its own.
        SceneQueryPool::Lease other = pool.borrow(a, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(other.isValid()) << error;
        EXPECT_NE(lease.getStage(), other.getStage());
        EXPECT_EQ(1, sourceValue(other.getStage()));
    }
    EXPECT_EQ((std::size_t)2, pool.getNumIdle());
    EXPECT_EQ(opensBefore + 2, SceneOps::getStageOpenCount());

    {
        // The stage last synced to a stack is the one handed out for it again.
        SceneQueryPool::Lease lease = pool.borrow(b, SceneLoadSet::everything(), &error);
        EXPECT_EQ(stageA, lease.getStage().operator->());
        EXPECT_EQ(2, sourceValue(lease.getStage()));
    }
    EXPECT_EQ(opensBefore + 2, SceneOps::getStageOpenCount());
}

TEST(SceneQueryPoolTest, KeepsAtMostItsCapacityAndReleasesIdleStages)
{
    SceneQueryPool pool(2);
    std::string error;
    {
        SceneQueryPool::Lease first = pool.borrow(makePayload(1), SceneLoadSet::everything(), &error);
        SceneQueryPool::Lease second = pool.borrow(makePayload(2), SceneLoadSet::everything(), &error);
        SceneQueryPool::Lease third = pool.borrow(makePayload(3), SceneLoadSet::everything(), &error);
        ASSERT_TRUE(first.isValid() && second.isValid() && third.isValid()) << error;
        // Released early: the lease is invalid afterwards and gives nothing back twice.
        third.release();
        EXPECT_FALSE(third.isValid());
        EXPECT_EQ((std::size_t)1, pool.getNumIdle());
    }
    EXPECT_EQ((std::size_t)2, pool.getNumIdle());
    pool.releaseIdle();
    EXPECT_EQ((std::size_t)0, pool.getNumIdle());
}

TEST(SceneQueryPoolTest, EmptyPayloadGivesAnEmptyStage)
{
    SceneQueryPool pool(2);
    std::string error;
    SceneQueryPool::Lease lease = pool.borrow(ScenePayload(), SceneLoadSet::everything(), &error);

    ASSERT_TRUE(lease.isValid()) << error;
    EXPECT_EQ(-1, sourceValue(lease.getStage()));
    EXPECT_TRUE(lease.getStage()->GetPseudoRoot().GetChildren().empty());
}

// A lease holds the write barrier's read side: a layer reload cannot start while one is out, and a
// thread holding one is refused rather than deadlocked.
TEST(SceneQueryPoolTest, ALeaseKeepsLayerWritesOut)
{
    SceneQueryPool pool(2);
    std::string error;
    SceneQueryPool::Lease lease = pool.borrow(makePayload(1), SceneLoadSet::everything(), &error);

    ASSERT_TRUE(lease.isValid()) << error;
    EXPECT_TRUE(SceneWriteBarrier::isReadingOnThisThread());
    bool wrote = false;
    std::string writeError;
    EXPECT_FALSE(SceneWriteBarrier::runExclusive([&wrote]() { wrote = true; }, &writeError));
    EXPECT_FALSE(wrote);
    EXPECT_FALSE(writeError.empty());

    lease.release();
    EXPECT_FALSE(SceneWriteBarrier::isReadingOnThisThread());
    EXPECT_TRUE(SceneWriteBarrier::runExclusive([&wrote]() { wrote = true; }, &writeError)) << writeError;
    EXPECT_TRUE(wrote);
}

// Source -> Op -> Op, evaluated through the scene action: a knob change re-authors the changed
// node's layer and those downstream of it, never the ones upstream.
class SceneLayerChainTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();

        _source = createNode(QString::fromUtf8(kTestPluginIDSceneSource));
        _middle = createNode(QString::fromUtf8(kTestPluginIDSceneOp));
        _last = createNode(QString::fromUtf8(kTestPluginIDSceneOp));
        ASSERT_TRUE(_source != NULL);
        ASSERT_TRUE(_middle != NULL);
        ASSERT_TRUE(_last != NULL);
        connectNodes(_source, _middle, 0, true);
        connectNodes(_middle, _last, 0, true);
    }

    virtual void TearDown() OVERRIDE
    {
        NodePtr nodes[] = { _last, _middle, _source };

        for (NodePtr& node : nodes) {
            if (node) {
                node->destroyNode(false, false);
            }
        }
        _last.reset();
        _middle.reset();
        _source.reset();

        BaseTest::TearDown();
    }

    EffectInstance::RenderRoIRetCode evaluate(ScenePayload* payload, std::string* error)
    {
        return _last->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, error);
    }

    static U64 authorCount(const NodePtr& node)
    {
        if (SceneTestSource* source = dynamic_cast<SceneTestSource*>(node->getEffectInstance().get())) {
            return source->getLayerAuthorCount();
        }
        SceneTestOp* op = dynamic_cast<SceneTestOp*>(node->getEffectInstance().get());

        return op ? op->getLayerAuthorCount() : 0;
    }

    static void setValue(const NodePtr& node, int value)
    {
        KnobInt* knob = dynamic_cast<KnobInt*>(node->getKnobByName("value").get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(value);
    }

    NodePtr _source;
    NodePtr _middle;
    NodePtr _last;
};

TEST_F(SceneLayerChainTest, ReEvaluationAuthorsNothing)
{
    ScenePayload first, second;
    std::string error;

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&first, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&second, &error)) << error;

    EXPECT_EQ((std::size_t)3, first.getNumLayers());
    EXPECT_TRUE(first.isSameStack(second));
    EXPECT_EQ((U64)1, authorCount(_source));
    EXPECT_EQ((U64)1, authorCount(_middle));
    EXPECT_EQ((U64)1, authorCount(_last));
}

// A knob edited while the source authors lands in the layer but not in the key the layer was
// asked for; undoing the edit must not bring that layer back.
TEST_F(SceneLayerChainTest, AKnobEditDuringAuthoringIsNotServedAfterUndo)
{
    ScenePayload payload;
    std::string error;
    int value = 0;

    setValue(_source, 2);
    sceneTestSourceAuthorHook() = [this]() {
        sceneTestSourceAuthorHook() = std::function<void()>();
        setValue(_source, 3);
    };
    const EffectInstance::RenderRoIRetCode edited = _source->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error);
    sceneTestSourceAuthorHook() = std::function<void()>();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, edited) << error;
    ASSERT_TRUE(sceneTestReadSourceValue(payload, &value, &error)) << error;
    EXPECT_EQ(3, value);
    const U64 authored = authorCount(_source);

    // Undo the edit made during authoring.
    setValue(_source, 2);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, _source->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
    EXPECT_EQ(authored + 1, authorCount(_source));
    ASSERT_TRUE(sceneTestReadSourceValue(payload, &value, &error)) << error;
    EXPECT_EQ(2, value);
}

// An edit's value is stored before its hash is marked. A layer authored in between reads the
// edited value under a key that still names the state before the edit, and must not be served
// for that state.
TEST_F(SceneLayerChainTest, ALayerAuthoredBeforeAnEditMarksItsHashIsNotServedForTheOldState)
{
    std::string error;
    int value = 0;

    setValue(_source, 2);
    (void)_source->getContentHash();
    const KnobI* valueKnob = _source->getKnobByName("value").get();
    ASSERT_TRUE(valueKnob != NULL);

    std::mutex m;
    std::condition_variable cv;
    bool authored = false;
    EffectInstance::RenderRoIRetCode windowCode = EffectInstance::eRenderRoIRetCodeFailed;
    ScenePayload windowPayload;
    std::string windowError;
    std::atomic<bool> armed(true);
    std::thread worker;
    KnobHelper::setContentInvalidationHookForTesting([&](const KnobI* knob) {
        if ((knob != valueKnob) || !armed.exchange(false)) {
            return;
        }
        worker = std::thread([&]() {
            ScenePayload payload;
            std::string workerError;
            const EffectInstance::RenderRoIRetCode code = _source->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &workerError);
            {
                std::lock_guard<std::mutex> l(m);
                windowCode = code;
                windowPayload = payload;
                windowError = workerError;
                authored = true;
            }
            cv.notify_all();
        });
        // Bounded, so that an evaluation needing this thread fails the test instead of hanging.
        std::unique_lock<std::mutex> l(m);
        cv.wait_for(l, std::chrono::seconds(10), [&]() { return authored; });
    });
    setValue(_source, 3);
    KnobHelper::setContentInvalidationHookForTesting(KnobHelper::ContentInvalidationHook());
    if (worker.joinable()) {
        worker.join();
    }
    ASSERT_FALSE(armed.load());
    ASSERT_TRUE(authored);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, windowCode) << windowError;
    ASSERT_TRUE(sceneTestReadSourceValue(windowPayload, &value, &error)) << error;
    EXPECT_EQ(3, value);

    // The old state first: the memo keeps one layer, and rendering the new state would evict it.
    ScenePayload payload;
    const U64 before = authorCount(_source);
    setValue(_source, 2);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, _source->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
    ASSERT_TRUE(sceneTestReadSourceValue(payload, &value, &error)) << error;
    EXPECT_EQ(2, value);
    EXPECT_EQ(before + 1, authorCount(_source));

    setValue(_source, 3);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, _source->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
    ASSERT_TRUE(sceneTestReadSourceValue(payload, &value, &error)) << error;
    EXPECT_EQ(3, value);
}

// Writes to a knob this layer does not read must not cost its reuse, even while one is in flight
// when the layer is authored.
TEST_F(SceneLayerChainTest, ALayerIsReusedWhileAnotherNodesKnobIsWrittenContinuously)
{
    KnobInt* otherKnob = dynamic_cast<KnobInt*>(_last->getKnobByName("value").get());
    ASSERT_TRUE(otherKnob != NULL);

    std::atomic<bool> stop(false);
    std::atomic<U64> writes(0);
    std::thread writer([&]() {
        int next = 1;
        while (!stop.load()) {
            otherKnob->setValue(next);
            next = (next == 1) ? 2 : 1;
            ++writes;
            std::this_thread::yield();
        }
    });
    struct WriterJoiner {
        std::atomic<bool>& stop;
        std::thread& writer;
        ~WriterJoiner()
        {
            stop.store(true);
            if (writer.joinable()) {
                writer.join();
            }
        }
    } joiner = { stop, writer };

    // How often the writer runs is up to the scheduler, so rounds go on until enough of them saw
    // a write land between the layer's authoring and its reuse. The deadline only turns a writer
    // that never runs into a failure instead of a hang.
    const int kOverlappingRounds = 50;
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    int overlapping = 0;
    std::string error;
    for (int round = 0; overlapping < kOverlappingRounds; ++round) {
        ASSERT_TRUE(std::chrono::steady_clock::now() < deadline) << overlapping << " of " << kOverlappingRounds << " rounds overlapped a write";
        const U64 atRoundStart = writes.load();
        while ((writes.load() == atRoundStart) && (std::chrono::steady_clock::now() < deadline)) {
            std::this_thread::yield();
        }
        setValue(_source, 10 + round);
        const U64 before = authorCount(_source);
        const U64 writesBefore = writes.load();
        for (int pass = 0; pass < 2; ++pass) {
            ScenePayload payload;
            int value = 0;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, _source->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
            ASSERT_TRUE(sceneTestReadSourceValue(payload, &value, &error)) << error;
            ASSERT_EQ(10 + round, value);
        }
        ASSERT_EQ(before + 1, authorCount(_source)) << "round " << round;
        if (writes.load() != writesBefore) {
            ++overlapping;
        }
    }
    stop.store(true);
    writer.join();
    QCoreApplication::processEvents();
}

namespace {
class ProjectFrameRateRestorer {
public:
    ProjectFrameRateRestorer(KnobDouble* knob,
                             double original)
        : _knob(knob)
        , _original(original)
    {
    }

    ~ProjectFrameRateRestorer()
    {
        _knob->setValue(_original);
    }

private:
    ProjectFrameRateRestorer(const ProjectFrameRateRestorer&);
    ProjectFrameRateRestorer& operator=(const ProjectFrameRateRestorer&);

    KnobDouble* _knob;
    double _original;
};
} // namespace

// A project rate edit landing while a node reads its knobs leaves the node digest alone but moves
// the key the layer is emitted under; the layer, read against the old rate, must not be memoized
// under the new one.
TEST_F(SceneLayerChainTest, AProjectEditDuringKnobReadsIsNotMemoized)
{
    ScenePayload payload;
    std::string error;

    KnobInt* readKnob = dynamic_cast<KnobInt*>(_last->getKnobByName("upstreamRead").get());
    ASSERT_TRUE(readKnob != NULL);
    readKnob->setValue(3);
    KnobDouble* frameRate = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
    ASSERT_TRUE(frameRate != NULL);
    const double originalFrameRate = getApp()->getProjectFrameRate();
    ProjectFrameRateRestorer restore(frameRate, originalFrameRate);

    const U64 authoredBefore = authorCount(_last);
    sceneTestOpReadHook() = [frameRate, originalFrameRate]() {
        sceneTestOpReadHook() = std::function<void()>();
        frameRate->setValue(originalFrameRate + 12.);
    };
    const EffectInstance::RenderRoIRetCode edited = evaluate(&payload, &error);
    sceneTestOpReadHook() = std::function<void()>();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, edited) << error;
    ASSERT_DOUBLE_EQ(originalFrameRate + 12., getApp()->getProjectFrameRate());
    EXPECT_EQ(authoredBefore + 1, authorCount(_last));

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&payload, &error)) << error;
    EXPECT_EQ(authoredBefore + 2, authorCount(_last));

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&payload, &error)) << error;
    EXPECT_EQ(authoredBefore + 2, authorCount(_last));
}

TEST_F(SceneLayerChainTest, ChangingTheLastNodeReAuthorsOnlyItsLayer)
{
    ScenePayload before, after;
    std::string error;

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&before, &error)) << error;
    setValue(_last, 7);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&after, &error)) << error;

    EXPECT_EQ((U64)1, authorCount(_source));
    EXPECT_EQ((U64)1, authorCount(_middle));
    EXPECT_EQ((U64)2, authorCount(_last));

    const std::vector<SceneLayerEntry> beforeLayers = SceneOps::getLayers(before);
    const std::vector<SceneLayerEntry> afterLayers = SceneOps::getLayers(after);
    ASSERT_EQ((std::size_t)3, afterLayers.size());
    EXPECT_EQ(beforeLayers[0].layer, afterLayers[0].layer);
    EXPECT_EQ(beforeLayers[1].layer, afterLayers[1].layer);
    EXPECT_NE(beforeLayers[2].layer, afterLayers[2].layer);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(after);
    ASSERT_TRUE(bool(stage));
    int value = 0;
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath(kSceneTestPrimPath)).GetAttribute(PXR_NS::TfToken(kSceneTestOpAttribute)).Get(&value));
    EXPECT_EQ(7, value);
}

// The memo key holds the upstream stack's hash, so a change re-authors the changed node and the
// nodes downstream of it; the layers upstream of it stay the same objects.
TEST_F(SceneLayerChainTest, ChangingAMiddleNodeLeavesUpstreamUntouched)
{
    ScenePayload before, after;
    std::string error;

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&before, &error)) << error;
    setValue(_middle, 3);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&after, &error)) << error;

    EXPECT_EQ((U64)1, authorCount(_source));
    EXPECT_EQ((U64)2, authorCount(_middle));
    EXPECT_EQ((U64)2, authorCount(_last));

    const std::vector<SceneLayerEntry> beforeLayers = SceneOps::getLayers(before);
    const std::vector<SceneLayerEntry> afterLayers = SceneOps::getLayers(after);
    ASSERT_EQ((std::size_t)3, afterLayers.size());
    EXPECT_EQ(beforeLayers[0].layer, afterLayers[0].layer);
    EXPECT_NE(beforeLayers[1].layer, afterLayers[1].layer);
}

// Source -> 30 Ops. Each op's Upstream Read knob picks what its layer key covers.
class SceneLongChainTest
    : public BaseTest {
protected:
    static const int kChainLength = 30;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();

        _source = createNode(QString::fromUtf8(kTestPluginIDSceneSource));
        ASSERT_TRUE(_source != NULL);
        NodePtr previous = _source;
        for (int i = 0; i < kChainLength; ++i) {
            NodePtr op = createNode(QString::fromUtf8(kTestPluginIDSceneOp));
            ASSERT_TRUE(op != NULL);
            connectNodes(previous, op, 0, true);
            _ops.push_back(op);
            previous = op;
        }
    }

    virtual void TearDown() OVERRIDE
    {
        for (std::vector<NodePtr>::reverse_iterator it = _ops.rbegin(); it != _ops.rend(); ++it) {
            (*it)->destroyNode(false, false);
        }
        _ops.clear();
        if (_source) {
            _source->destroyNode(false, false);
        }
        _source.reset();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    EffectInstance::RenderRoIRetCode evaluate(ScenePayload* payload, std::string* error)
    {
        return _ops.back()->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, error);
    }

    static U64 authorCount(const NodePtr& node)
    {
        if (SceneTestSource* source = dynamic_cast<SceneTestSource*>(node->getEffectInstance().get())) {
            return source->getLayerAuthorCount();
        }
        SceneTestOp* op = dynamic_cast<SceneTestOp*>(node->getEffectInstance().get());

        return op ? op->getLayerAuthorCount() : 0;
    }

    U64 totalAuthorCount() const
    {
        U64 total = authorCount(_source);

        for (const NodePtr& op : _ops) {
            total += authorCount(op);
        }

        return total;
    }

    static void setInt(const NodePtr& node, const char* name, int value)
    {
        KnobInt* knob = dynamic_cast<KnobInt*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    void setUpstreamRead(int mode)
    {
        for (const NodePtr& op : _ops) {
            setInt(op, "upstreamRead", mode);
        }
    }

    NodePtr _source;
    std::vector<NodePtr> _ops;
};

// A consumer following the chain, like the viewer or a node querying its upstream, keeps its
// stage: edits at the head sync it in place rather than opening a stage per edit, and the work
// per edit grows with the chain only through the layers that edit re-authors.
TEST_F(SceneLongChainTest, HeadEditsSyncOneStageWithoutOpeningAnother)
{
    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&payload, &error)) << error;
    EXPECT_EQ((std::size_t)(kChainLength + 1), payload.getNumLayers());

    SceneStage viewer;
    viewer.sync(payload);
    SceneQueryPool pool(1);
    {
        SceneQueryPool::Lease lease = pool.borrow(payload, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
    }
    const U64 opens = SceneOps::getStageOpenCount();

    for (int edit = 1; edit <= 5; ++edit) {
        const U64 authoredBefore = totalAuthorCount();
        setInt(_source, "value", edit);
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&payload, &error)) << error;
        // Keyed on the whole stack: the head and every op below it, once each.
        EXPECT_EQ(authoredBefore + kChainLength + 1, totalAuthorCount()) << "edit " << edit;

        EXPECT_TRUE(viewer.sync(payload));
        SceneQueryPool::Lease lease = pool.borrow(payload, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        int value = 0;
        PXR_NS::UsdPrim prim = viewer.getStage()->GetPrimAtPath(PXR_NS::SdfPath(kSceneTestPrimPath));
        EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken(kSceneTestSourceAttribute)).Get(&value));
        EXPECT_EQ(edit, value);
        prim = lease.getStage()->GetPrimAtPath(PXR_NS::SdfPath(kSceneTestPrimPath));
        EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken(kSceneTestSourceAttribute)).Get(&value));
        EXPECT_EQ(edit, value);
    }
    EXPECT_EQ(opens, SceneOps::getStageOpenCount());
}

// Ops that read nothing upstream: an edit at the head re-authors the head's layer alone, and the
// ops' memoized layers are re-stacked on the new stack, which still composes the edit.
TEST_F(SceneLongChainTest, AHeadEditReAuthorsOneLayerWhenNothingDownstreamReadsIt)
{
    setUpstreamRead(1);
    ScenePayload before, after;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&before, &error)) << error;
    const U64 authoredBefore = totalAuthorCount();
    EXPECT_EQ((U64)(kChainLength + 1), authoredBefore);

    setInt(_source, "value", 42);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&after, &error)) << error;
    EXPECT_EQ(authoredBefore + 1, totalAuthorCount());
    EXPECT_EQ((U64)2, authorCount(_source));
    EXPECT_FALSE(before.isSameStack(after));

    const std::vector<SceneLayerEntry> beforeLayers = SceneOps::getLayers(before);
    const std::vector<SceneLayerEntry> afterLayers = SceneOps::getLayers(after);
    ASSERT_EQ(beforeLayers.size(), afterLayers.size());
    EXPECT_NE(beforeLayers[0].layer, afterLayers[0].layer);
    for (std::size_t i = 1; i < afterLayers.size(); ++i) {
        EXPECT_EQ(beforeLayers[i].layer, afterLayers[i].layer) << "layer " << i;
    }

    SceneStage stage;
    stage.sync(after);
    int value = 0;
    EXPECT_TRUE(stage.getStage()->GetPrimAtPath(PXR_NS::SdfPath(kSceneTestPrimPath)).GetAttribute(PXR_NS::TfToken(kSceneTestSourceAttribute)).Get(&value));
    EXPECT_EQ(42, value);
}

// An op reading one upstream fact (the source value, through SceneQueryPool) re-authors when that
// fact changes and not when an upstream edit leaves it as it was.
TEST_F(SceneLongChainTest, AFactsReadingOpReAuthorsWhenItsFactChanges)
{
    setUpstreamRead(1);
    const NodePtr reader = _ops.back();
    setInt(reader, "upstreamRead", 2);
    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&payload, &error)) << error;
    EXPECT_EQ((U64)1, authorCount(reader));

    // An op above it changes; the source value it reads does not.
    setInt(_ops[3], "value", 9);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&payload, &error)) << error;
    EXPECT_EQ((U64)2, authorCount(_ops[3]));
    EXPECT_EQ((U64)1, authorCount(reader));

    // The source value changes.
    setInt(_source, "value", 5);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&payload, &error)) << error;
    EXPECT_EQ((U64)2, authorCount(reader));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    int read = 0;
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath(kSceneTestPrimPath)).GetAttribute(PXR_NS::TfToken(kSceneTestFactAttribute)).Get(&read));
    EXPECT_EQ(5, read);
}
