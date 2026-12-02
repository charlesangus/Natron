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
#include <cstddef>
#include <cstdio>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "DeepRenderTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepConstant.h"
#include "Engine/Nodes/Deep/DeepSample.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kTime = 1.;
const int kWidth = 3;
const int kHeight = 2;

struct RawSample {
    float z;
    float zback;
    float r;
    float g;
    float b;
    float a;
    float extra;
};

// Pixel (1, 0) holds these, deliberately untidied: out of depth order, with the last two
// overlapping in depth. Every other pixel is empty. The values are dyadic so the composites are
// exact whatever order the arithmetic runs in.
const RawSample kSamples[] = {
    { 5.f, 6.f, 0.125f, 0.25f, 0.375f, 0.5f, 7.f },
    { 2.f, 4.f, 0.5f, 0.625f, 0.75f, 0.25f, 8.f },
    { 3.f, 6.f, 0.875f, 0.5f, 0.25f, 0.75f, 9.f },
};
const int kSampleCount = 3;

DeepImagePtr
makeImage()
{
    const RectI bounds(0, 0, kWidth, kHeight);
    DeepImagePtr image = std::make_shared<DeepImage>(bounds, RenderScale::identity, ViewIdx(0));
    SampleTable& table = image->getSampleTableForWriting();

    for (int i = 0; i < kWidth * kHeight; ++i) {
        table.setCount((std::size_t)i, (i == 1) ? (U32)kSampleCount : 0u);
    }
    table.recomputeOffsets();

    float* z = image->getChannelForWriting("Z").dataForWriting();
    float* zback = image->getChannelForWriting("ZBack").dataForWriting();
    float* r = image->getChannelForWriting("R").dataForWriting();
    float* g = image->getChannelForWriting("G").dataForWriting();
    float* b = image->getChannelForWriting("B").dataForWriting();
    float* a = image->getChannelForWriting("A").dataForWriting();
    float* extra = image->getChannelForWriting("extra.v").dataForWriting();
    const U64 offset = table.getOffset(1);
    for (int s = 0; s < kSampleCount; ++s) {
        z[offset + s] = kSamples[s].z;
        zback[offset + s] = kSamples[s].zback;
        r[offset + s] = kSamples[s].r;
        g[offset + s] = kSamples[s].g;
        b[offset + s] = kSamples[s].b;
        a[offset + s] = kSamples[s].a;
        extra[offset + s] = kSamples[s].extra;
    }
    image->setTidy(false);

    return image;
}

std::string
fmt(float value)
{
    char buffer[32];

    std::snprintf(buffer, sizeof(buffer), "%.9g", (double)value);

    return std::string(buffer);
}

std::string
row(float z,
    float zback,
    const std::vector<float>& values)
{
    std::string text = fmt(z) + "\t" + fmt(zback);

    for (std::size_t i = 0; i < values.size(); ++i) {
        text += "\t" + fmt(values[i]);
    }

    return text;
}

const char* const kHeader = "Z\tZBack\tA\tR\tG\tB\textra.v";

struct HeldRender {
    std::atomic<bool> entered { false };
    std::atomic<bool> released { false };
    std::atomic<bool> left { false };
};

// A source hook that holds the render it runs in until held->released is set, so that a test can
// act while a read is known to be in flight. The timeout only keeps a failed test from hanging.
std::function<void()>
holdUntilReleased(const std::shared_ptr<HeldRender>& held)
{
    return [held]() {
        held->entered = true;
        QElapsedTimer timer;
        timer.start();
        while (!held->released && (timer.elapsed() < 10000)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        held->left = true;
    };
}

// Waits without running the event loop, so nothing queued to the main thread is delivered.
bool
waitWithoutEvents(const std::function<bool()>& done)
{
    QElapsedTimer timer;

    timer.start();
    while (!done() && (timer.elapsed() < 10000)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    return done();
}

std::string
expectedRawTable()
{
    std::string text = std::string("3 samples\n") + kHeader;

    for (int s = 0; s < kSampleCount; ++s) {
        const RawSample& v = kSamples[s];
        text += "\n" + row(v.z, v.zback, { v.a, v.r, v.g, v.b, v.extra });
    }

    return text;
}

std::string
expectedAccumulatedTable()
{
    // Front to back by (Z, ZBack): the second stored sample, then the third, then the first.
    const int order[] = { 1, 2, 0 };
    float a = 0.f;
    float r = 0.f;
    float g = 0.f;
    float b = 0.f;
    float extra = 0.f;
    std::string text = std::string("3 samples\n") + kHeader;

    for (int i = 0; i < kSampleCount; ++i) {
        const RawSample& v = kSamples[order[i]];
        const float transmitted = 1.f - a;
        a += transmitted * v.a;
        b += transmitted * v.b;
        g += transmitted * v.g;
        r += transmitted * v.r;
        extra += transmitted * v.extra;
        text += "\n" + row(v.z, v.zback, { a, r, g, b, extra });
    }

    return text;
}
} // namespace

class DeepSampleTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        deepSyntheticSourceImages().clear();
        deepRenderTestSourceHook() = std::function<void()>();
        _nextSlot = 1;
    }

    virtual void TearDown() OVERRIDE
    {
        deepRenderTestSourceHook() = std::function<void()>();
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
        pumpEvents(50);
        deepSyntheticSourceImages().clear();
        BaseTest::TearDown();
    }

    NodePtr createTrackedNode(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    NodePtr createSampleOf(const DeepImagePtr& image)
    {
        const int slot = _nextSlot++;

        deepSyntheticSourceImages()[slot] = image;
        NodePtr source = createTrackedNode(kTestPluginIDDeepSyntheticSource);
        if (!source) {
            return NodePtr();
        }
        KnobInt* slotKnob = dynamic_cast<KnobInt*>(source->getKnobByName("slot").get());
        if (!slotKnob) {
            return NodePtr();
        }
        slotKnob->setValue(slot);

        NodePtr sample = createTrackedNode(PLUGINID_NATRON_DEEPSAMPLE);
        if (!sample) {
            return NodePtr();
        }
        connectNodes(source, sample, 0, true);

        return sample;
    }

    EffectInstance::RenderRoIRetCode renderDeepFrame(const NodePtr& node,
                                                     const RectI& roi,
                                                     DeepImagePtr* outputDeepImage)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(kTime,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        EffectInstance::RenderDeepRoIArgs args(kTime,
                                               RenderScale::identity,
                                               0 /*mipmapLevel*/,
                                               ViewIdx(0),
                                               false /*byPassCache*/,
                                               roi,
                                               RectD(),
                                               0 /*caller*/,
                                               kTime);

        return node->getEffectInstance()->renderDeepRoI(args, outputDeepImage);
    }

    static DeepSampleNode* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<DeepSampleNode*>(node->getEffectInstance().get()) : nullptr;
    }

    static void setPosition(const NodePtr& node,
                            double x,
                            double y)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(kDeepSampleParamPosition).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(x, ViewSpec::all(), 0);
        knob->setValue(y, ViewSpec::all(), 1);
    }

    static void setAccumulate(const NodePtr& node,
                              bool accumulate)
    {
        KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(kDeepSampleParamAccumulate).get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(accumulate);
    }

    static std::string tableText(const NodePtr& node)
    {
        KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(kDeepSampleParamSamples).get());

        return knob ? knob->getValue() : std::string("<missing knob>");
    }

    static void pumpEvents(int milliseconds)
    {
        QElapsedTimer timer;

        timer.start();
        while (timer.elapsed() < milliseconds) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
    }

    // Runs the event loop until the refreshes effect was asked for have been shown.
    static bool waitForRefresh(DeepSampleNode* effect)
    {
        QElapsedTimer timer;

        timer.start();
        while (effect->isRefreshPending() && (timer.elapsed() < 20000)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        return !effect->isRefreshPending();
    }

    std::vector<NodePtr> _nodes;
    int _nextSlot;
};

TEST(DeepSampleFormat, ListsOnlyTheSelectedChannelsAfterTheDepths)
{
    std::vector<std::string> names;
    names.push_back("A");
    names.push_back("B");
    names.push_back("G");
    names.push_back("R");
    names.push_back("extra.v");
    std::vector<DeepSample> samples;
    samples.push_back(DeepSample(1.f, 2.f, { 0.5f, 0.3f, 0.2f, 0.1f, 4.f }));

    std::set<std::string> selected;
    selected.insert("R");
    selected.insert("extra.v");
    EXPECT_EQ(std::string("1 sample\nZ\tZBack\tR\textra.v\n") + row(1.f, 2.f, { 0.1f, 4.f }),
              DeepSampleNode::formatSamples(names, samples, selected, false));
    EXPECT_EQ(std::string("1 sample\nZ\tZBack\n") + row(1.f, 2.f, {}),
              DeepSampleNode::formatSamples(names, samples, std::set<std::string>(), false));
    EXPECT_EQ(std::string("0 samples"), DeepSampleNode::formatSamples(names, std::vector<DeepSample>(), selected, false));
}

TEST(DeepSampleFormat, AccumulateWithoutAlphaGivesRunningSums)
{
    std::vector<std::string> names;
    names.push_back("R");
    std::vector<DeepSample> samples;
    samples.push_back(DeepSample(3.f, 3.f, { 0.25f }));
    samples.push_back(DeepSample(1.f, 1.f, { 0.5f }));
    std::set<std::string> selected;
    selected.insert("R");

    EXPECT_EQ(std::string("2 samples\nZ\tZBack\tR\n") + row(1.f, 1.f, { 0.5f }) + "\n" + row(3.f, 3.f, { 0.75f }),
              DeepSampleNode::formatSamples(names, samples, selected, true));
}

TEST_F(DeepSampleTest, PassesTheSourceThroughUnchanged)
{
    const DeepImagePtr input = makeImage();
    NodePtr sample = createSampleOf(input);

    ASSERT_TRUE(sample != NULL);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(sample, RectI(0, 0, kWidth, kHeight), &output));
    ASSERT_TRUE(output != NULL);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            std::vector<std::string> inNames;
            std::vector<std::string> outNames;
            std::vector<DeepSample> in;
            std::vector<DeepSample> out;
            ASSERT_EQ(DeepFlatten::getSamplesAtPixel(*input, x, y, &inNames, &in), DeepFlatten::getSamplesAtPixel(*output, x, y, &outNames, &out));
            EXPECT_EQ(inNames, outNames);
            ASSERT_EQ(in.size(), out.size());
            for (std::size_t s = 0; s < in.size(); ++s) {
                EXPECT_EQ(in[s].z, out[s].z);
                EXPECT_EQ(in[s].zback, out[s].zback);
                EXPECT_EQ(in[s].channels, out[s].channels);
            }
        }
    }
}

TEST_F(DeepSampleTest, TableListsTheRawSamplesInStoredOrder)
{
    NodePtr sample = createSampleOf(makeImage());
    DeepSampleNode* effect = effectOf(sample);

    ASSERT_TRUE(effect != NULL);
    setPosition(sample, 1.5, 0.5);
    effect->buildTable(kTime, ViewIdx(0));
    EXPECT_EQ(expectedRawTable(), tableText(sample));
}

TEST_F(DeepSampleTest, AccumulateCompositesFrontToBack)
{
    NodePtr sample = createSampleOf(makeImage());
    DeepSampleNode* effect = effectOf(sample);

    ASSERT_TRUE(effect != NULL);
    setPosition(sample, 1.5, 0.5);
    setAccumulate(sample, true);
    effect->buildTable(kTime, ViewIdx(0));
    EXPECT_EQ(expectedAccumulatedTable(), tableText(sample));
}

TEST_F(DeepSampleTest, ChannelsLimitTheColumns)
{
    NodePtr sample = createSampleOf(makeImage());
    DeepSampleNode* effect = effectOf(sample);

    ASSERT_TRUE(effect != NULL);
    KnobChannelSet* channels = dynamic_cast<KnobChannelSet*>(sample->getKnobByName(kDeepSampleParamChannels).get());
    ASSERT_TRUE(channels != NULL);
    channels->setNone();
    setPosition(sample, 1.5, 0.5);
    effect->buildTable(kTime, ViewIdx(0));

    std::string expected("3 samples\nZ\tZBack");
    for (int s = 0; s < kSampleCount; ++s) {
        expected += "\n" + row(kSamples[s].z, kSamples[s].zback, {});
    }
    EXPECT_EQ(expected, tableText(sample));
}

TEST_F(DeepSampleTest, StatusLineExplainsAnEmptyTable)
{
    NodePtr sample = createSampleOf(makeImage());
    DeepSampleNode* effect = effectOf(sample);

    ASSERT_TRUE(effect != NULL);
    setPosition(sample, 0.5, 0.5);
    effect->buildTable(kTime, ViewIdx(0));
    EXPECT_EQ(std::string("0 samples"), tableText(sample));

    setPosition(sample, 100.5, 100.5);
    effect->buildTable(kTime, ViewIdx(0));
    EXPECT_EQ(std::string("No deep data at this position."), tableText(sample));

    NodePtr unconnected = createTrackedNode(PLUGINID_NATRON_DEEPSAMPLE);
    DeepSampleNode* unconnectedEffect = effectOf(unconnected);
    ASSERT_TRUE(unconnectedEffect != NULL);
    unconnectedEffect->buildTable(kTime, ViewIdx(0));
    EXPECT_EQ(std::string("No Source is connected."), tableText(unconnected));
}

TEST_F(DeepSampleTest, TableKnobsLeaveTheRenderHashUnchanged)
{
    NodePtr sample = createSampleOf(makeImage());

    ASSERT_TRUE(sample != NULL);
    const U64 before = sample->getEffectInstance()->getHash();

    setPosition(sample, 1.5, 0.5);
    setAccumulate(sample, true);
    KnobChannelSet* channels = dynamic_cast<KnobChannelSet*>(sample->getKnobByName(kDeepSampleParamChannels).get());
    ASSERT_TRUE(channels != NULL);
    channels->setNone();
    effectOf(sample)->buildTable(kTime, ViewIdx(0));

    EXPECT_EQ(before, sample->getEffectInstance()->getHash());
}

TEST_F(DeepSampleTest, RefreshFillsTheTableOffTheMainThread)
{
    NodePtr sample = createSampleOf(makeImage());
    DeepSampleNode* effect = effectOf(sample);

    ASSERT_TRUE(effect != NULL);
    setPosition(sample, 1.5, 0.5);
    EXPECT_EQ(std::string(), tableText(sample));

    effect->requestRefresh();
    ASSERT_TRUE(waitForRefresh(effect));
    EXPECT_EQ(expectedRawTable(), tableText(sample));
}

TEST_F(DeepSampleTest, RefreshFollowsTheFrame)
{
    NodePtr constant = createTrackedNode(PLUGINID_NATRON_DEEPCONSTANT);
    ASSERT_TRUE(constant != NULL);
    KnobDouble* front = dynamic_cast<KnobDouble*>(constant->getKnobByName(kDeepConstantParamFront).get());
    ASSERT_TRUE(front != NULL);
    front->setValueAtTime(1, 1., ViewSpec::all(), 0);
    front->setValueAtTime(2, 4., ViewSpec::all(), 0);
    NodePtr sample = createTrackedNode(PLUGINID_NATRON_DEEPSAMPLE);
    DeepSampleNode* effect = effectOf(sample);
    ASSERT_TRUE(effect != NULL);
    connectNodes(constant, sample, 0, true);
    setPosition(sample, 0.5, 0.5);

    effect->buildTable(1., ViewIdx(0));
    const std::string atFrame1 = tableText(sample);
    effect->buildTable(2., ViewIdx(0));
    const std::string atFrame2 = tableText(sample);
    ASSERT_NE(atFrame1, atFrame2);
    EXPECT_NE(std::string::npos, atFrame1.find("\nZ\tZBack"));

    getApp()->getTimeLine()->seekFrame(1, false, NULL, eTimelineChangeReasonOtherSeek);
    effect->requestRefresh();
    ASSERT_TRUE(waitForRefresh(effect));
    EXPECT_EQ(atFrame1, tableText(sample));

    getApp()->getTimeLine()->seekFrame(2, false, NULL, eTimelineChangeReasonOtherSeek);
    effect->requestRefresh();
    ASSERT_TRUE(waitForRefresh(effect));
    EXPECT_EQ(atFrame2, tableText(sample));
}

TEST_F(DeepSampleTest, OnlyTheLatestRequestFillsTheTable)
{
    NodePtr source = createTrackedNode(kTestPluginIDDeepRenderSource);
    ASSERT_TRUE(source != NULL);
    NodePtr sample = createTrackedNode(PLUGINID_NATRON_DEEPSAMPLE);
    DeepSampleNode* effect = effectOf(sample);
    ASSERT_TRUE(effect != NULL);
    connectNodes(source, sample, 0, true);
    setPosition(sample, 1.5, 0.5);

    std::shared_ptr<HeldRender> held = std::make_shared<HeldRender>();
    deepRenderTestSourceHook() = holdUntilReleased(held);
    effect->requestRefresh();
    ASSERT_TRUE(waitWithoutEvents([held]() {
        return held->entered.load();
    }));

    // With no Source the newer request is answered at once, so the older read, released only
    // afterwards, is the one that would land last.
    disconnectNodes(source, sample, true);
    effect->requestRefresh();
    const std::string noSource("No Source is connected.");
    EXPECT_EQ(noSource, tableText(sample));

    held->released = true;
    ASSERT_TRUE(waitWithoutEvents([held]() {
        return held->left.load();
    }));
    pumpEvents(500);
    EXPECT_EQ(noSource, tableText(sample));
}

TEST_F(DeepSampleTest, ANodeDroppedDuringAReadIsReleasedOnTheMainThread)
{
    NodePtr source = createTrackedNode(kTestPluginIDDeepRenderSource);
    ASSERT_TRUE(source != NULL);
    NodePtr sample = createNode(QString::fromUtf8(PLUGINID_NATRON_DEEPSAMPLE));
    ASSERT_TRUE(sample != NULL);
    connectNodes(source, sample, 0, true);
    setPosition(sample, 1.5, 0.5);
    DeepSampleNode* effect = effectOf(sample);
    ASSERT_TRUE(effect != NULL);

    std::shared_ptr<HeldRender> held = std::make_shared<HeldRender>();
    deepRenderTestSourceHook() = holdUntilReleased(held);
    effect->requestRefresh();
    ASSERT_TRUE(waitWithoutEvents([held]() {
        return held->entered.load();
    }));

    // Taking the node out of the project without destroying it leaves the worker's reference the
    // only one, and nothing has waited for the read to stop.
    NodeWPtr weak = sample;
    getApp()->getProject()->removeNode(sample.get());
    sample.reset();
    effect = nullptr;

    held->released = true;
    ASSERT_TRUE(waitWithoutEvents([held]() {
        return held->left.load();
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    EXPECT_FALSE(weak.expired()) << "the worker released the node on its own thread";

    QElapsedTimer timer;
    timer.start();
    while (!weak.expired() && (timer.elapsed() < 10000)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(weak.expired()) << "the node handed back to the main thread was never released";
    deepRenderTestSourceHook() = std::function<void()>();
}

TEST_F(DeepSampleTest, DeletingTheNodeDuringAReadIsSafe)
{
    NodePtr source = createTrackedNode(kTestPluginIDDeepRenderSource);
    ASSERT_TRUE(source != NULL);
    NodePtr sample = createNode(QString::fromUtf8(PLUGINID_NATRON_DEEPSAMPLE));
    ASSERT_TRUE(sample != NULL);
    connectNodes(source, sample, 0, true);
    setPosition(sample, 1.5, 0.5);

    deepRenderTestSourceHook() = []() {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    };
    DeepSampleNode* effect = effectOf(sample);
    ASSERT_TRUE(effect != NULL);
    effect->requestRefresh();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    QElapsedTimer timer;
    timer.start();
    sample->destroyNode(true, false);
    sample.reset();
    pumpEvents(100);
    deepRenderTestSourceHook() = std::function<void()>();
    EXPECT_LT(timer.elapsed(), 10000);
}
