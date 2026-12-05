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
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "DeepMatteOpTestEffect.h"
#include "DeepRenderTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Deep/DeepGrade.h"
#include "Engine/Nodes/Deep/DeepIDMatte.h"
#include "Engine/Nodes/Deep/DeepMatteOpBase.h"
#include "Engine/Nodes/Deep/DeepNoise.h"
#include "Engine/Nodes/Deep/DeepNormalMatte.h"
#include "Engine/Nodes/Deep/DeepPositionMatte.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kTime = 1.;
const int kWidth = 8;
const int kHeight = 4;
const double kTolerance = 1e-6;
const char* const kColorNames[] = { "R", "G", "B" };

typedef std::map<std::string, float> Channels;

// An image of kWidth x kHeight holding one sample per pixel at depth 1, with the channels named,
// pixel (x, y) taking its values from channelsAt(x, y) and zero for a channel it leaves out.
DeepImagePtr
makeImage(const std::vector<std::string>& names,
          const std::function<Channels(int, int)>& channelsAt)
{
    const RectI bounds(0, 0, kWidth, kHeight);
    DeepImagePtr image = std::make_shared<DeepImage>(bounds, RenderScale::identity, ViewIdx(0));
    SampleTable& table = image->getSampleTableForWriting();

    for (int i = 0; i < kWidth * kHeight; ++i) {
        table.setCount((std::size_t)i, 1);
    }
    table.recomputeOffsets();

    std::vector<std::string> all(names);
    all.push_back("Z");
    all.push_back("ZBack");
    for (std::size_t c = 0; c < all.size(); ++c) {
        float* data = image->getChannelForWriting(all[c]).dataForWriting();
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const Channels values = channelsAt(x, y);
                const Channels::const_iterator found = values.find(all[c]);
                const bool depth = (all[c] == "Z") || (all[c] == "ZBack");
                const U64 offset = table.getOffset((std::size_t)((y * kWidth) + x));
                data[offset] = depth ? 1.f : ((found == values.end()) ? 0.f : found->second);
            }
        }
    }
    image->setTidy(true);

    return image;
}

std::vector<std::string>
names(std::initializer_list<const char*> list)
{
    std::vector<std::string> out;

    for (const char* name : list) {
        out.push_back(name);
    }

    return out;
}

// The value of channel at the single sample of (x, y), or NaN when there is no such sample.
double
valueAt(const DeepImage& image,
        int x,
        int y,
        const std::string& channel)
{
    std::vector<std::string> channelNames;
    std::vector<DeepSample> samples;

    if (!DeepFlatten::getSamplesAtPixel(image, x, y, &channelNames, &samples) || (samples.size() != 1)) {
        return std::nan("");
    }
    for (std::size_t c = 0; c < channelNames.size(); ++c) {
        if (channelNames[c] == channel) {
            return samples[0].channels[c];
        }
    }

    return 0.;
}

// One pixel per entry of points along the image, row by row; the remaining pixels repeat the
// last entry.
Channels
vectorChannels(const std::vector<std::array<double, 3>>& points,
               const char* layer,
               int x,
               int y)
{
    const std::size_t i = std::min((std::size_t)((y * kWidth) + x), points.size() - 1);
    const std::string prefix(layer);
    Channels channels;

    channels[prefix + ".x"] = (float)points[i][0];
    channels[prefix + ".y"] = (float)points[i][1];
    channels[prefix + ".z"] = (float)points[i][2];
    channels["R"] = 0.25f;
    channels["G"] = 0.5f;
    channels["B"] = 0.75f;
    channels["A"] = 1.f;

    return channels;
}

double
degrees(double d)
{
    return d * M_PI / 180.;
}

// A position away from every lattice point, varying across the image.
std::array<double, 3>
noisePosition(int x,
              int y)
{
    return { 0.37 * x + 0.11, 0.53 * y - 0.23, 0.21 * x * y + 0.07 };
}

Channels
noiseChannels(int x,
              int y)
{
    const std::array<double, 3> p = noisePosition(x, y);
    Channels channels;

    channels["P.x"] = (float)p[0];
    channels["P.y"] = (float)p[1];
    channels["P.z"] = (float)p[2];
    channels["R"] = 0.1f + (0.05f * x);
    channels["G"] = 0.2f + (0.1f * y);
    channels["B"] = 0.6f;
    channels["A"] = 1.f;

    return channels;
}

// An image of kWidth x kHeight whose every pixel holds two samples: near at depth 1, stored first,
// and far at depth 3, with the channels named and zero for a channel a sample leaves out.
DeepImagePtr
makeTwoSampleImage(const std::vector<std::string>& names,
                   const Channels& near,
                   const Channels& far)
{
    const RectI bounds(0, 0, kWidth, kHeight);
    DeepImagePtr image = std::make_shared<DeepImage>(bounds, RenderScale::identity, ViewIdx(0));
    SampleTable& table = image->getSampleTableForWriting();

    for (int i = 0; i < kWidth * kHeight; ++i) {
        table.setCount((std::size_t)i, 2);
    }
    table.recomputeOffsets();

    std::vector<std::string> all(names);
    all.push_back("Z");
    all.push_back("ZBack");
    for (std::size_t c = 0; c < all.size(); ++c) {
        float* data = image->getChannelForWriting(all[c]).dataForWriting();
        const bool depth = (all[c] == "Z") || (all[c] == "ZBack");
        const Channels::const_iterator nearValue = near.find(all[c]);
        const Channels::const_iterator farValue = far.find(all[c]);
        for (int i = 0; i < kWidth * kHeight; ++i) {
            const U64 offset = table.getOffset((std::size_t)i);
            data[offset] = depth ? 1.f : ((nearValue == near.end()) ? 0.f : nearValue->second);
            data[offset + 1] = depth ? 3.f : ((farValue == far.end()) ? 0.f : farValue->second);
        }
    }
    image->setTidy(true);

    return image;
}

double
knobValue(const NodePtr& node,
          const char* name,
          int dimension)
{
    KnobDoubleBase* knob = dynamic_cast<KnobDoubleBase*>(node->getKnobByName(name).get());

    return knob ? knob->getValue(dimension) : std::nan("");
}

DeepMatteOpBase*
matteOf(const NodePtr& node)
{
    return dynamic_cast<DeepMatteOpBase*>(node->getEffectInstance().get());
}

// Runs the event loop until the pick matte was last asked for has finished.
bool
waitForPick(DeepMatteOpBase* matte)
{
    QElapsedTimer timer;

    timer.start();
    while (matte->isDeepPickPending() && (timer.elapsed() < 20000)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    return !matte->isDeepPickPending();
}

bool
pickAndWait(DeepMatteOpBase* matte,
            double x,
            double y)
{
    matte->requestDeepPick(x, y, kTime, ViewIdx(0));

    return waitForPick(matte);
}

// Keeps every record with the serial of the outermost step it was made in.
class StepRecorder
    : public UndoRecorderI {
public:
    StepRecorder()
        : UndoRecorderI()
        , depth(0)
        , serial(0)
        , commands()
        , serials()
    {
    }

    virtual void openStep(const std::string& /*text*/) OVERRIDE FINAL
    {
        if (depth++ == 0) {
            ++serial;
        }
    }

    virtual void closeStep() OVERRIDE FINAL
    {
        if (depth > 0) {
            --depth;
        }
    }

    virtual bool isCapturing() const OVERRIDE FINAL
    {
        return depth > 0;
    }

    virtual std::uint64_t getCaptureSerial() const OVERRIDE FINAL
    {
        return serial;
    }

    virtual void record(const UndoCommandPtr& command,
                        const UndoTouched& /*touched*/) OVERRIDE FINAL
    {
        commands.push_back(command);
        serials.push_back(serial);
    }

    int depth;
    std::uint64_t serial;
    std::vector<UndoCommandPtr> commands;
    std::vector<std::uint64_t> serials;
};

// Installs a StepRecorder on app for its lifetime, so that a failed assertion still removes it.
class InstalledRecorder {
public:
    explicit InstalledRecorder(const AppInstancePtr& app)
        : _app(app)
        , recorder(std::make_shared<StepRecorder>())
    {
        _app->setUndoRecorder(recorder);
    }

    ~InstalledRecorder()
    {
        _app->setUndoRecorder(UndoRecorderPtr());
    }

    void undoAll()
    {
        UndoReplayGuard replaying(_app);

        for (std::vector<UndoCommandPtr>::reverse_iterator it = recorder->commands.rbegin(); it != recorder->commands.rend(); ++it) {
            (*it)->undo();
        }
    }

    void redoAll()
    {
        UndoReplayGuard replaying(_app);

        for (std::vector<UndoCommandPtr>::iterator it = recorder->commands.begin(); it != recorder->commands.end(); ++it) {
            (*it)->redo();
        }
    }

private:
    AppInstancePtr _app;

public:
    std::shared_ptr<StepRecorder> recorder;
};
} // namespace

class DeepMattesAndNoiseTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        deepSyntheticSourceImages().clear();
        _nextSlot = 1;
    }

    virtual void TearDown() OVERRIDE
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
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

    NodePtr createNodeOn(const char* pluginID,
                         const DeepImagePtr& image)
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
        NodePtr node = createTrackedNode(pluginID);
        if (!node) {
            return NodePtr();
        }
        connectNodes(source, node, 0, true);

        return node;
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setVector(const NodePtr& node,
                          const char* name,
                          double x,
                          double y,
                          double z)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(x, ViewSpec::all(), 0);
        knob->setValue(y, ViewSpec::all(), 1);
        knob->setValue(z, ViewSpec::all(), 2);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setColor(const NodePtr& node,
                         const char* name,
                         double r,
                         double g,
                         double b)
    {
        KnobColor* knob = dynamic_cast<KnobColor*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(r, ViewSpec::all(), 0);
        knob->setValue(g, ViewSpec::all(), 1);
        knob->setValue(b, ViewSpec::all(), 2);
    }

    static void setChannel(const NodePtr& node,
                           const char* name,
                           const std::string& channel)
    {
        KnobChannelSelect* knob = dynamic_cast<KnobChannelSelect*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->set(channel);
    }

    static void setLayer(const NodePtr& node,
                         const char* name,
                         const std::string& layer)
    {
        KnobLayerSelect* knob = dynamic_cast<KnobLayerSelect*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setLayer(layer);
    }

    static void setOutputLayer(const NodePtr& node,
                               const std::string& layer)
    {
        KnobChannelSet* knob = dynamic_cast<KnobChannelSet*>(node->getKnobByName(kDeepMatteOpParamOutput).get());

        ASSERT_TRUE(knob != NULL);
        knob->setLayer(0, layer, NULL);
    }

    EffectInstance::RenderRoIRetCode renderDeepFrame(const NodePtr& node,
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
                                               RectI(0, 0, kWidth, kHeight),
                                               RectD(),
                                               0 /*caller*/,
                                               kTime);

        return node->getEffectInstance()->renderDeepRoI(args, outputDeepImage);
    }

    // Renders node and checks R, G and B of every pixel against expected(x, y, colourIndex).
    void expectRender(const NodePtr& node,
                      const std::function<double(int, int, int)>& expected,
                      double tolerance)
    {
        DeepImagePtr output;

        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
        ASSERT_TRUE(output != NULL);
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                for (int c = 0; c < 3; ++c) {
                    EXPECT_NEAR(expected(x, y, c), valueAt(*output, x, y, kColorNames[c]), tolerance)
                        << kColorNames[c] << " at " << x << "," << y;
                }
            }
        }
    }

    std::vector<NodePtr> _nodes;
    int _nextSlot;
};

namespace {
// Colours below their alpha, which varies with x, so that every operation sees unpremultiplied
// values on both sides of the test matte.
Channels
operationChannels(int x,
                  int y)
{
    Channels channels;

    channels["R"] = 0.05f * (x + 1);
    channels["G"] = 0.1f * (y + 1);
    channels["B"] = 0.45f;
    channels["A"] = 0.5f + (0.0625f * x);

    return channels;
}

double
expectedOperation(DeepMatteOperationEnum operation,
                  double v,
                  double m)
{
    switch (operation) {
    case eDeepMatteOperationReplace:
        return m;
    case eDeepMatteOperationUnion:
        return v + m - (v * m);
    case eDeepMatteOperationMask:
        return v * m;
    case eDeepMatteOperationStencil:
        return v * (1. - m);
    case eDeepMatteOperationOut:
        return (1. - v) * m;
    case eDeepMatteOperationMin:
        return std::min(v, m);
    case eDeepMatteOperationMax:
        return std::max(v, m);
    }

    return std::nan("");
}
} // namespace

TEST_F(DeepMattesAndNoiseTest, MatteOpAppliesEveryOperationToUnpremultipliedValues)
{
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A" }), &operationChannels);
    const double matte = 0.3;

    for (int op = eDeepMatteOperationReplace; op <= eDeepMatteOperationMax; ++op) {
        NodePtr node = createNodeOn(kTestPluginIDDeepMatteOp, input);
        ASSERT_TRUE(node != NULL);
        setChannel(node, kDeepMatteOpTestParamData, std::string(kNatronColorViewRGBA) + ".A");
        setOutputLayer(node, kNatronColorViewRGB);
        setDouble(node, kDeepMatteOpTestParamMatte, matte);
        setChoice(node, kDeepMatteOpParamOperation, op);
        SCOPED_TRACE(op);
        expectRender(node, [op, matte](int x, int y, int c) {
            const Channels in = operationChannels(x, y);
            const double alpha = in.at("A");
            const double v = in.at(kColorNames[c]) / alpha;

            return expectedOperation((DeepMatteOperationEnum)op, v, matte) * alpha; }, kTolerance);
        EXPECT_FALSE(node->hasPersistentMessage());
    }
}

TEST_F(DeepMattesAndNoiseTest, MatteOpWithoutInputDataPassesThroughWithAnError)
{
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A" }), &operationChannels);
    NodePtr node = createNodeOn(kTestPluginIDDeepMatteOp, input);

    ASSERT_TRUE(node != NULL);
    expectRender(node, [](int x, int y, int c) { return operationChannels(x, y).at(kColorNames[c]); }, 0.);
    EXPECT_TRUE(node->hasPersistentMessage());
}

TEST_F(DeepMattesAndNoiseTest, MatteOpErrorClearsOnceTheDataIsChosen)
{
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A" }), &operationChannels);
    NodePtr node = createNodeOn(kTestPluginIDDeepMatteOp, input);

    ASSERT_TRUE(node != NULL);
    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
    EXPECT_TRUE(node->hasPersistentMessage());

    setChannel(node, kDeepMatteOpTestParamData, std::string(kNatronColorViewRGBA) + ".A");
    output.reset();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(DeepMattesAndNoiseTest, MatteWithAMissingDataLayerPassesThroughWithAnError)
{
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A" }), &operationChannels);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPPOSITIONMATTE, input);

    ASSERT_TRUE(node != NULL);
    expectRender(node, [](int x, int y, int c) { return operationChannels(x, y).at(kColorNames[c]); }, 0.);
    EXPECT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("no layer P"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("DeepWorldPosition"))) << message.toStdString();
}

TEST_F(DeepMattesAndNoiseTest, MatteWritesADeepMatteLayerTheSourceLacksAndKeepsTheColour)
{
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A" }), &operationChannels);
    const double matte = 0.3;
    NodePtr node = createNodeOn(kTestPluginIDDeepMatteOp, input);

    ASSERT_TRUE(node != NULL);
    setChannel(node, kDeepMatteOpTestParamData, std::string(kNatronColorViewRGBA) + ".A");
    setDouble(node, kDeepMatteOpTestParamMatte, matte);

    std::list<ImageLayerDesc> layers;
    node->getEffectInstance()->getDeepLayers(kTime, ViewIdx(0), &layers);
    bool advertised = false;
    for (std::list<ImageLayerDesc>::const_iterator it = layers.begin(); it != layers.end(); ++it) {
        advertised = advertised || (it->getLayerID() == kDeepMatteOpDefaultOutputLayer);
    }
    EXPECT_TRUE(advertised);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
    ASSERT_TRUE(output != NULL);
    EXPECT_FALSE(node->hasPersistentMessage());
    ASSERT_TRUE(output->getChannels().count("deepMatte.alpha") != 0);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const Channels in = operationChannels(x, y);
            // Unpremult is on: the zero the new channel starts at is replaced by the matte and premultiplied again.
            EXPECT_NEAR(matte * in.at("A"), valueAt(*output, x, y, "deepMatte.alpha"), kTolerance) << x << "," << y;
            for (int c = 0; c < 3; ++c) {
                EXPECT_EQ((double)in.at(kColorNames[c]), valueAt(*output, x, y, kColorNames[c])) << kColorNames[c] << " at " << x << "," << y;
            }
            EXPECT_EQ((double)in.at("A"), valueAt(*output, x, y, "A")) << x << "," << y;
        }
    }
}

TEST_F(DeepMattesAndNoiseTest, MatteHashFollowsItsOutputProjectLayer)
{
    const std::vector<std::string> rgb = names({ "R", "G", "B" });
    const std::vector<std::string> rgba = names({ "R", "G", "B", "A" });
    std::string error;
    ASSERT_EQ(LayerRegistry::eAddResultAdded, getApp()->getProject()->addLayer(ImageLayerDesc("matteLayer", rgb), LayerRegistryEntry::eOriginFile, &error)) << error;

    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A" }), &operationChannels);
    NodePtr node = createNodeOn(kTestPluginIDDeepMatteOp, input);
    ASSERT_TRUE(node != NULL);
    setOutputLayer(node, "matteLayer");
    node->refreshChannelSelectors();
    const U64 before = node->getHashValue();

    ASSERT_EQ(LayerRegistry::eAddResultGrown, getApp()->getProject()->addLayer(ImageLayerDesc("matteLayer", rgba), LayerRegistryEntry::eOriginFile, &error)) << error;
    EXPECT_NE(before, node->getHashValue());
}

TEST_F(DeepMattesAndNoiseTest, MatteAtZeroMixStillAddsItsDeepMatteLayer)
{
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A" }), &operationChannels);
    NodePtr node = createNodeOn(kTestPluginIDDeepMatteOp, input);

    ASSERT_TRUE(node != NULL);
    setChannel(node, kDeepMatteOpTestParamData, std::string(kNatronColorViewRGBA) + ".A");
    setDouble(node, kOfxMixParamName, 0.);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
    ASSERT_TRUE(output != NULL);
    ASSERT_TRUE(output->getChannels().count("deepMatte.alpha") != 0);
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            EXPECT_EQ(0., valueAt(*output, x, y, "deepMatte.alpha")) << x << "," << y;
        }
    }
}

namespace {
struct PositionCase {
    std::array<double, 3> p;
    double smooth;
    double linear;
};

void
positionCases(DeepPositionMatteShapeEnum shape,
              std::vector<std::array<double, 3>>* points,
              std::vector<PositionCase>* cases)
{
    if (shape == eDeepPositionMatteShapeSphere) {
        *cases = {
            { { 0., 0., 0. }, 1., 1. },
            { { 0.5, 0., 0. }, 0.5, 0.5 },
            { { 0., -0.75, 0. }, 0.15625, 0.25 },
            { { 0., 0., 1. }, 0., 0. },
            { { 2., 0., 0. }, 0., 0. },
        };
    } else {
        *cases = {
            { { 0., 0., 0. }, 1., 1. },
            { { 0.5, -0.5, 0. }, 0.15625, 0.25 },
            { { 0.75, 0.75, 0.75 }, 0.015625 * 0.015625 * (3. - 2. * 0.015625), 0.015625 },
            { { 1., 0.2, 0. }, 0., 0. },
            { { 0., 0., -3. }, 0., 0. },
        };
    }
    points->clear();
    for (std::size_t i = 0; i < cases->size(); ++i) {
        points->push_back((*cases)[i].p);
    }
}
} // namespace

TEST_F(DeepMattesAndNoiseTest, PositionMatteInsideEdgeAndOutsideForBothShapesAndFalloffs)
{
    for (int shape = eDeepPositionMatteShapeSphere; shape <= eDeepPositionMatteShapeCube; ++shape) {
        std::vector<std::array<double, 3>> points;
        std::vector<PositionCase> cases;
        positionCases((DeepPositionMatteShapeEnum)shape, &points, &cases);
        const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A", "P.x", "P.y", "P.z" }), [points](int x, int y) {
            return vectorChannels(points, "P", x, y);
        });
        for (int falloffType = eDeepPositionMatteFalloffTypeSmooth; falloffType <= eDeepPositionMatteFalloffTypeLinear; ++falloffType) {
            NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPPOSITIONMATTE, input);
            ASSERT_TRUE(node != NULL);
            setOutputLayer(node, kNatronColorViewRGB);
            setChoice(node, kDeepPositionMatteParamShape, shape);
            setChoice(node, kDeepPositionMatteParamFalloffType, falloffType);
            SCOPED_TRACE(shape * 2 + falloffType);
            expectRender(node, [cases, falloffType](int x, int y, int) {
                const PositionCase& expected = cases[std::min((std::size_t)((y * kWidth) + x), cases.size() - 1)];

                return (falloffType == eDeepPositionMatteFalloffTypeLinear) ? expected.linear : expected.smooth; }, 1e-5);
            EXPECT_FALSE(node->hasPersistentMessage());
        }
    }
}

TEST_F(DeepMattesAndNoiseTest, PositionMatteFollowsTheSelectionTransform)
{
    const std::vector<std::array<double, 3>> points = {
        { 2., 1., 0. },
        { 3., 1., 0. },
        { 2., 1., 1. },
        { 0., 0., 0. },
    };
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A", "P.x", "P.y", "P.z" }), [points](int x, int y) {
        return vectorChannels(points, "P", x, y);
    });
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPPOSITIONMATTE, input);

    ASSERT_TRUE(node != NULL);
    setOutputLayer(node, kNatronColorViewRGB);
    setChoice(node, kDeepPositionMatteParamFalloffType, eDeepPositionMatteFalloffTypeLinear);
    setVector(node, kDeepMatteOpParamTranslate, 2., 1., 0.);
    setDouble(node, kDeepMatteOpParamUniformScale, 2.);
    const double expected[] = { 1., 0.5, 0.5, 0. };
    expectRender(node, [&expected](int x, int y, int) { return expected[std::min((y * kWidth) + x, 3)]; }, 1e-5);
}

TEST_F(DeepMattesAndNoiseTest, IDMatteMatchesExactlyAndWithinToleranceOnly)
{
    const float ids[] = { 3.f, 3.2f, 2.75f, 3.6f, 2.4f, 5.f, 1.5f };
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A", "object.id" }), [&ids](int x, int y) {
        const int i = std::min((y * kWidth) + x, 6);
        Channels channels;
        channels["object.id"] = ids[i];
        channels["R"] = 0.25f;
        channels["G"] = 0.25f;
        channels["B"] = 0.25f;
        channels["A"] = (i == 6) ? 0.5f : 1.f;

        return channels;
    });
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPIDMATTE, input);

    ASSERT_TRUE(node != NULL);
    setChannel(node, kDeepIDMatteParamIdChannel, "object.id");
    setOutputLayer(node, kNatronColorViewRGB);
    setDouble(node, kDeepIDMatteParamId, 3.);
    setDouble(node, kDeepIDMatteParamTolerance, 0.5);
    // The last pixel's ID is 3 once divided by its alpha of 0.5, and the matte is premultiplied again.
    const double expected[] = { 1., 1., 1., 0., 0., 0., 0.5 };
    expectRender(node, [&expected](int x, int y, int) { return expected[std::min((y * kWidth) + x, 6)]; }, kTolerance);
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(DeepMattesAndNoiseTest, NormalMatteFromAlignedAtAngleAndOppositeNormals)
{
    const std::vector<std::array<double, 3>> points = {
        { 0., 1., 0. },
        { 0., 7., 0. },
        { std::sin(degrees(20.)), std::cos(degrees(20.)), 0. },
        { 0., std::cos(degrees(37.5)), std::sin(degrees(37.5)) },
        { std::sin(degrees(50.)), std::cos(degrees(50.)), 0. },
        { 1., 0., 0. },
        { 0., -1., 0. },
        { 0., 0., 0. },
    };
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A", "N.x", "N.y", "N.z" }), [points](int x, int y) {
        return vectorChannels(points, "N", x, y);
    });
    const double half = 0.5;
    for (int pass = 0; pass < 2; ++pass) {
        NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPNORMALMATTE, input);
        ASSERT_TRUE(node != NULL);
        setLayer(node, kDeepNormalMatteParamNormalData, "N");
        setOutputLayer(node, kNatronColorViewRGB);
        const double gamma = (pass == 0) ? 1. : 2.;
        setDouble(node, kDeepNormalMatteParamFalloffGamma, gamma);
        const double ramp = std::pow(half, 1. / gamma);
        const double expected[] = { 1., 1., 1., ramp, 0., 0., 0., 0. };
        SCOPED_TRACE(pass);
        expectRender(node, [&expected](int x, int y, int) { return expected[std::min((y * kWidth) + x, 7)]; }, 1e-5);
    }
}

TEST_F(DeepMattesAndNoiseTest, NormalMatteFalloffWidthAndDirection)
{
    const std::vector<std::array<double, 3>> points = {
        { 1., 0., 0. },
        { std::cos(degrees(40.)), std::sin(degrees(40.)), 0. },
        { std::cos(degrees(60.)), std::sin(degrees(60.)), 0. },
        { 0., 1., 0. },
    };
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A", "N.x", "N.y", "N.z" }), [points](int x, int y) {
        return vectorChannels(points, "N", x, y);
    });
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPNORMALMATTE, input);

    ASSERT_TRUE(node != NULL);
    setLayer(node, kDeepNormalMatteParamNormalData, "N");
    setOutputLayer(node, kNatronColorViewRGB);
    setColor(node, kDeepNormalMatteParamDirection, 2., 0., 0.);
    setDouble(node, kDeepNormalMatteParamAngle, 20.);
    setDouble(node, kDeepNormalMatteParamFalloff, 40.);
    const double expected[] = { 1., 0.5, 0., 0. };
    expectRender(node, [&expected](int x, int y, int) { return expected[std::min((y * kWidth) + x, 3)]; }, 1e-5);
}

TEST_F(DeepMattesAndNoiseTest, NoiseIsDeterministicPerPositionAndFixedSeed)
{
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A", "P.x", "P.y", "P.z" }), &noiseChannels);
    const DeepNoiseMath::Settings settings;
    const DeepNoiseMath::Field field(settings);
    std::vector<double> first;

    for (int pass = 0; pass < 2; ++pass) {
        NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPNOISE, input);
        ASSERT_TRUE(node != NULL);
        setOutputLayer(node, kNatronColorViewRGB);
        DeepImagePtr output;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(node, &output));
        ASSERT_TRUE(output != NULL);
        EXPECT_FALSE(node->hasPersistentMessage());
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const Channels in = noiseChannels(x, y);
                const double p[3] = { in.at("P.x"), in.at("P.y"), in.at("P.z") };
                const double r = valueAt(*output, x, y, "R");
                EXPECT_NEAR(field.value(p), r, kTolerance) << "at " << x << "," << y;
                EXPECT_EQ(r, valueAt(*output, x, y, "G")) << "at " << x << "," << y;
                if (pass == 0) {
                    first.push_back(r);
                } else {
                    EXPECT_EQ(first[(std::size_t)((y * kWidth) + x)], r) << "at " << x << "," << y;
                }
            }
        }
    }
    ASSERT_EQ((std::size_t)(kWidth * kHeight), first.size());
    const double low = *std::min_element(first.begin(), first.end());
    const double high = *std::max_element(first.begin(), first.end());
    EXPECT_GT(high - low, 0.05);
}

TEST_F(DeepMattesAndNoiseTest, NoiseEvolutionAndTypeChangeTheField)
{
    const double p[3] = { 0.41, -1.7, 2.3 };
    DeepNoiseMath::Settings settings;
    const double base = DeepNoiseMath::Field(settings).value(p);

    EXPECT_EQ(base, DeepNoiseMath::Field(settings).value(p));
    settings.evolution = 0.77;
    EXPECT_NE(base, DeepNoiseMath::Field(settings).value(p));
    settings.evolution = 0.;
    for (int type = eDeepNoiseTypeCellular; type <= eDeepNoiseTypeValue; ++type) {
        settings.noiseType = (DeepNoiseTypeEnum)type;
        const double v = DeepNoiseMath::Field(settings).value(p);
        EXPECT_GE(v, 0.) << type;
        EXPECT_LE(v, 1.) << type;
        EXPECT_NE(base, v) << type;
        EXPECT_EQ(v, DeepNoiseMath::Field(settings).value(p)) << type;
    }
    settings.noiseType = eDeepNoiseTypeSimplex;
    for (int fractal = eDeepNoiseFractalTypeBillow; fractal <= eDeepNoiseFractalTypeRigidMulti; ++fractal) {
        settings.fractalType = (DeepNoiseFractalTypeEnum)fractal;
        EXPECT_NE(base, DeepNoiseMath::Field(settings).value(p)) << fractal;
    }
    settings.fractalType = eDeepNoiseFractalTypeFBM;
    const double far[3] = { 1e300, -3e12, 7e9 };
    const double farValue = DeepNoiseMath::Field(settings).value(far);
    EXPECT_GE(farValue, 0.);
    EXPECT_LE(farValue, 1.);
    const double notFinite[3] = { std::numeric_limits<double>::infinity(), 0., 0. };
    EXPECT_EQ(0.5, DeepNoiseMath::Field(settings).value(notFinite));
}

TEST_F(DeepMattesAndNoiseTest, NoiseCellularOptionsShapeTheField)
{
    const double points[3][3] = { { 0.41, -1.7, 2.3 }, { 3.9, 0.2, -5.1 }, { -7.3, 4.4, 0.05 } };
    DeepNoiseMath::Settings settings;

    settings.noiseType = eDeepNoiseTypeCellular;
    for (int function = eDeepNoiseDistanceFunctionNatural; function <= eDeepNoiseDistanceFunctionManhattan; ++function) {
        settings.distanceFunction = (DeepNoiseDistanceFunctionEnum)function;
        std::vector<double> byType;
        for (int type = eDeepNoiseCellularTypeCellValue; type <= eDeepNoiseCellularTypeDistance2Div; ++type) {
            settings.cellularType = (DeepNoiseCellularTypeEnum)type;
            double sum = 0.;
            for (const auto& point : points) {
                const double v = DeepNoiseMath::Field(settings).value(point);
                EXPECT_GE(v, 0.) << function << " " << type;
                EXPECT_LE(v, 1.) << function << " " << type;
                sum += v;
            }
            for (double other : byType) {
                EXPECT_NE(other, sum) << function << " " << type;
            }
            byType.push_back(sum);
        }
    }

    // A distance ranked further out is never nearer.
    settings.distanceFunction = eDeepNoiseDistanceFunctionEuclidean;
    settings.cellularType = eDeepNoiseCellularTypeDistance2;
    double previous = -1.;
    for (int rank = 0; rank <= 3; ++rank) {
        settings.cellularDistanceIndex1 = rank;
        const double v = DeepNoiseMath::Field(settings).value(points[0]);
        EXPECT_GE(v, previous) << rank;
        previous = v;
    }

    // The indices are held to 0..3 and taken in either order.
    settings.cellularType = eDeepNoiseCellularTypeDistance2Sub;
    settings.cellularDistanceIndex0 = 0;
    settings.cellularDistanceIndex1 = 3;
    const double ordered = DeepNoiseMath::Field(settings).value(points[1]);
    settings.cellularDistanceIndex0 = 9;
    settings.cellularDistanceIndex1 = -2;
    EXPECT_EQ(ordered, DeepNoiseMath::Field(settings).value(points[1]));
}

TEST_F(DeepMattesAndNoiseTest, NoiseOfZeroAmplitudeIsIdentity)
{
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A", "P.x", "P.y", "P.z" }), &noiseChannels);
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPNOISE, input);

    ASSERT_TRUE(node != NULL);
    setOutputLayer(node, kNatronColorViewRGB);
    setChoice(node, kDeepMatteOpParamOperation, eDeepMatteOperationUnion);
    setColor(node, kDeepGradeParamMultiply, 0., 0., 0.);
    expectRender(node, [](int x, int y, int c) { return noiseChannels(x, y).at(kColorNames[c]); }, kTolerance);
}

TEST_F(DeepMattesAndNoiseTest, NoiseGradeMatchesDeepGrade)
{
    const DeepImagePtr input = makeImage(names({ "R", "G", "B", "A", "P.x", "P.y", "P.z" }), &noiseChannels);
    NodePtr graded = createNodeOn(PLUGINID_NATRON_DEEPNOISE, input);
    NodePtr plain = createNodeOn(PLUGINID_NATRON_DEEPNOISE, input);
    NodePtr grade = createTrackedNode(PLUGINID_NATRON_DEEPGRADE);

    ASSERT_TRUE(graded != NULL);
    ASSERT_TRUE(plain != NULL);
    ASSERT_TRUE(grade != NULL);
    connectNodes(plain, grade, 0, true);
    setOutputLayer(graded, kNatronColorViewRGB);
    setOutputLayer(plain, kNatronColorViewRGB);
    for (const NodePtr& node : { graded, grade }) {
        setColor(node, kDeepGradeParamBlackPoint, 0.1, 0.05, 0.);
        setColor(node, kDeepGradeParamWhitePoint, 0.9, 0.8, 1.1);
        setColor(node, kDeepGradeParamLift, 0.05, 0., -0.1);
        setColor(node, kDeepGradeParamGain, 1.2, 0.9, 1.);
        setColor(node, kDeepGradeParamMultiply, 0.8, 1., 1.1);
        setColor(node, kDeepGradeParamOffset, 0.02, 0., 0.03);
        setColor(node, kDeepGradeParamGamma, 1.3, 0.7, 1.);
        setBool(node, kDeepGradeParamBlackClamp, false);
        setBool(node, kDeepGradeParamWhiteClamp, true);
    }

    DeepImagePtr expected;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(grade, &expected));
    ASSERT_TRUE(expected != NULL);
    expectRender(graded, [expected](int x, int y, int c) { return valueAt(*expected, x, y, kColorNames[c]); }, kTolerance);
}

TEST_F(DeepMattesAndNoiseTest, PositionDeepPickReadsTheClosestOrFurthestSample)
{
    Channels near;
    near["P.x"] = 1.f;
    near["P.y"] = 2.f;
    near["P.z"] = 3.f;
    near["A"] = 1.f;
    // Premultiplied by its alpha of 0.5: the pick reads (4, 5, 6) with Unpremult Position Data on.
    Channels far;
    far["P.x"] = 2.f;
    far["P.y"] = 2.5f;
    far["P.z"] = 3.f;
    far["A"] = 0.5f;
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPPOSITIONMATTE, makeTwoSampleImage(names({ "A", "P.x", "P.y", "P.z" }), near, far));

    ASSERT_TRUE(node != NULL);
    setLayer(node, kDeepPositionMatteParamPositionData, "P");
    DeepMatteOpBase* matte = matteOf(node);
    ASSERT_TRUE(matte != NULL);

    ASSERT_TRUE(pickAndWait(matte, 2.5, 1.5));
    const double closest[] = { 1., 2., 3. };
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(closest[d], knobValue(node, kDeepPositionMatteParamCenter, d), kTolerance) << d;
        EXPECT_NEAR(closest[d], knobValue(node, kDeepMatteOpParamTranslate, d), kTolerance) << d;
    }

    setChoice(node, kDeepMatteOpParamSampleArea, eDeepMatteSampleAreaFurthest);
    ASSERT_TRUE(pickAndWait(matte, 2.5, 1.5));
    const double furthest[] = { 4., 5., 6. };
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(furthest[d], knobValue(node, kDeepPositionMatteParamCenter, d), kTolerance) << d;
        EXPECT_NEAR(furthest[d], knobValue(node, kDeepMatteOpParamTranslate, d), kTolerance) << d;
    }

    ASSERT_TRUE(pickAndWait(matte, -5.5, -5.5));
    EXPECT_NEAR(4., knobValue(node, kDeepMatteOpParamTranslate, 0), kTolerance);
}

TEST_F(DeepMattesAndNoiseTest, IDDeepPickReadsTheClosestOrFurthestSample)
{
    Channels near;
    near["object.id"] = 4.f;
    near["A"] = 1.f;
    Channels far;
    far["object.id"] = 3.5f;
    far["A"] = 0.5f;
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPIDMATTE, makeTwoSampleImage(names({ "A", "object.id" }), near, far));

    ASSERT_TRUE(node != NULL);
    setChannel(node, kDeepIDMatteParamIdChannel, "object.id");
    DeepMatteOpBase* matte = matteOf(node);
    ASSERT_TRUE(matte != NULL);

    ASSERT_TRUE(pickAndWait(matte, 0.5, 0.5));
    EXPECT_NEAR(4., knobValue(node, kDeepIDMatteParamId, 0), kTolerance);

    setChoice(node, kDeepMatteOpParamSampleArea, eDeepMatteSampleAreaFurthest);
    ASSERT_TRUE(pickAndWait(matte, 0.5, 0.5));
    EXPECT_NEAR(7., knobValue(node, kDeepIDMatteParamId, 0), kTolerance);

    setBool(node, kDeepIDMatteParamUnpremultId, false);
    ASSERT_TRUE(pickAndWait(matte, 0.5, 0.5));
    EXPECT_NEAR(3.5, knobValue(node, kDeepIDMatteParamId, 0), kTolerance);
}

TEST_F(DeepMattesAndNoiseTest, ColourPickersStillSetTranslateAndID)
{
    const DeepImagePtr input = makeImage(names({ "A", "P.x", "P.y", "P.z", "object.id" }), [](int, int) {
        Channels channels;
        channels["A"] = 1.f;

        return channels;
    });
    NodePtr position = createNodeOn(PLUGINID_NATRON_DEEPPOSITIONMATTE, input);
    NodePtr id = createNodeOn(PLUGINID_NATRON_DEEPIDMATTE, input);

    ASSERT_TRUE(position != NULL);
    ASSERT_TRUE(id != NULL);

    KnobColor* center = dynamic_cast<KnobColor*>(position->getKnobByName(kDeepPositionMatteParamCenter).get());
    ASSERT_TRUE(center != NULL);
    center->setValues(0.5, -1., 2., ViewSpec::all(), eValueChangedReasonNatronGuiEdited);
    EXPECT_NEAR(0.5, knobValue(position, kDeepMatteOpParamTranslate, 0), kTolerance);
    EXPECT_NEAR(-1., knobValue(position, kDeepMatteOpParamTranslate, 1), kTolerance);
    EXPECT_NEAR(2., knobValue(position, kDeepMatteOpParamTranslate, 2), kTolerance);

    KnobColor* idPick = dynamic_cast<KnobColor*>(id->getKnobByName(kDeepIDMatteParamIdPick).get());
    ASSERT_TRUE(idPick != NULL);
    idPick->setValues(6., 0., 0., ViewSpec::all(), eValueChangedReasonNatronGuiEdited);
    EXPECT_NEAR(6., knobValue(id, kDeepIDMatteParamId, 0), kTolerance);
}

TEST_F(DeepMattesAndNoiseTest, PositionDeepPickIsOneUndoStepForCenterAndTranslate)
{
    Channels near;
    near["P.x"] = 1.f;
    near["P.y"] = 2.f;
    near["P.z"] = 3.f;
    near["A"] = 1.f;
    Channels far = near;
    far["P.z"] = 9.f;
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPPOSITIONMATTE, makeTwoSampleImage(names({ "A", "P.x", "P.y", "P.z" }), near, far));

    ASSERT_TRUE(node != NULL);
    setColor(node, kDeepPositionMatteParamCenter, -1., -2., -3.);
    setVector(node, kDeepMatteOpParamTranslate, 7., 8., 9.);
    DeepMatteOpBase* matte = matteOf(node);
    ASSERT_TRUE(matte != NULL);
    const double center[] = { -1., -2., -3. };
    const double translate[] = { 7., 8., 9. };
    const double picked[] = { 1., 2., 3. };

    setLayer(node, kDeepPositionMatteParamPositionData, "");
    InstalledRecorder installed(getApp());
    // No Position Data layer: the pick fails and records and changes nothing.
    ASSERT_TRUE(pickAndWait(matte, 2.5, 1.5));
    EXPECT_TRUE(installed.recorder->commands.empty());
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(center[d], knobValue(node, kDeepPositionMatteParamCenter, d), kTolerance) << d;
        EXPECT_NEAR(translate[d], knobValue(node, kDeepMatteOpParamTranslate, d), kTolerance) << d;
    }

    setLayer(node, kDeepPositionMatteParamPositionData, "P");
    installed.recorder->commands.clear();
    installed.recorder->serials.clear();
    ASSERT_TRUE(pickAndWait(matte, 2.5, 1.5));
    ASSERT_EQ(2u, installed.recorder->commands.size());
    EXPECT_EQ(installed.recorder->serials.front(), installed.recorder->serials.back());
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(picked[d], knobValue(node, kDeepPositionMatteParamCenter, d), kTolerance) << d;
        EXPECT_NEAR(picked[d], knobValue(node, kDeepMatteOpParamTranslate, d), kTolerance) << d;
    }

    // Center is restored after Translate: were its change to move Translate again, Translate
    // would end at the restored Center.
    installed.undoAll();
    EXPECT_EQ(2u, installed.recorder->commands.size());
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(center[d], knobValue(node, kDeepPositionMatteParamCenter, d), kTolerance) << d;
        EXPECT_NEAR(translate[d], knobValue(node, kDeepMatteOpParamTranslate, d), kTolerance) << d;
    }

    installed.redoAll();
    for (int d = 0; d < 3; ++d) {
        EXPECT_NEAR(picked[d], knobValue(node, kDeepPositionMatteParamCenter, d), kTolerance) << d;
        EXPECT_NEAR(picked[d], knobValue(node, kDeepMatteOpParamTranslate, d), kTolerance) << d;
    }
}

TEST_F(DeepMattesAndNoiseTest, IDDeepPickIsOneUndoStep)
{
    Channels near;
    near["object.id"] = 4.f;
    near["A"] = 1.f;
    Channels far = near;
    far["object.id"] = 6.f;
    NodePtr node = createNodeOn(PLUGINID_NATRON_DEEPIDMATTE, makeTwoSampleImage(names({ "A", "object.id" }), near, far));

    ASSERT_TRUE(node != NULL);
    setChannel(node, kDeepIDMatteParamIdChannel, "object.id");
    setDouble(node, kDeepIDMatteParamId, 2.);
    DeepMatteOpBase* matte = matteOf(node);
    ASSERT_TRUE(matte != NULL);

    InstalledRecorder installed(getApp());
    ASSERT_TRUE(pickAndWait(matte, -5.5, -5.5));
    EXPECT_TRUE(installed.recorder->commands.empty());
    EXPECT_NEAR(2., knobValue(node, kDeepIDMatteParamId, 0), kTolerance);

    ASSERT_TRUE(pickAndWait(matte, 0.5, 0.5));
    ASSERT_EQ(1u, installed.recorder->commands.size());
    EXPECT_NEAR(4., knobValue(node, kDeepIDMatteParamId, 0), kTolerance);
    installed.undoAll();
    EXPECT_NEAR(2., knobValue(node, kDeepIDMatteParamId, 0), kTolerance);
    installed.redoAll();
    EXPECT_NEAR(4., knobValue(node, kDeepIDMatteParamId, 0), kTolerance);
}

TEST_F(DeepMattesAndNoiseTest, UndoReplayOfPickKnobsMovesNothing)
{
    Channels near;
    near["P.x"] = 1.f;
    near["P.y"] = 2.f;
    near["P.z"] = 3.f;
    near["object.id"] = 4.f;
    near["A"] = 1.f;
    Channels far = near;
    far["P.z"] = 9.f;
    const DeepImagePtr input = makeTwoSampleImage(names({ "A", "P.x", "P.y", "P.z", "object.id" }), near, far);
    NodePtr position = createNodeOn(PLUGINID_NATRON_DEEPPOSITIONMATTE, input);
    NodePtr id = createNodeOn(PLUGINID_NATRON_DEEPIDMATTE, input);

    ASSERT_TRUE(position != NULL);
    ASSERT_TRUE(id != NULL);
    setLayer(position, kDeepPositionMatteParamPositionData, "P");
    setChannel(id, kDeepIDMatteParamIdChannel, "object.id");
    setVector(position, kDeepMatteOpParamTranslate, 7., 8., 9.);
    setDouble(id, kDeepIDMatteParamId, 2.);

    KnobColor* center = dynamic_cast<KnobColor*>(position->getKnobByName(kDeepPositionMatteParamCenter).get());
    KnobColor* idPick = dynamic_cast<KnobColor*>(id->getKnobByName(kDeepIDMatteParamIdPick).get());
    KnobDouble* deepPick = dynamic_cast<KnobDouble*>(position->getKnobByName(kDeepMatteOpParamDeepPick).get());
    ASSERT_TRUE(center != NULL);
    ASSERT_TRUE(idPick != NULL);
    ASSERT_TRUE(deepPick != NULL);
    {
        UndoReplayGuard replaying(getApp());
        center->setValues(0.5, -1., 2., ViewSpec::all(), eValueChangedReasonUserEdited);
        idPick->setValues(6., 0., 0., ViewSpec::all(), eValueChangedReasonUserEdited);
        deepPick->setValues(2.5, 1.5, ViewSpec::all(), eValueChangedReasonUserEdited);
    }
    EXPECT_NEAR(7., knobValue(position, kDeepMatteOpParamTranslate, 0), kTolerance);
    EXPECT_NEAR(8., knobValue(position, kDeepMatteOpParamTranslate, 1), kTolerance);
    EXPECT_NEAR(9., knobValue(position, kDeepMatteOpParamTranslate, 2), kTolerance);
    EXPECT_NEAR(0.5, knobValue(position, kDeepPositionMatteParamCenter, 0), kTolerance);
    EXPECT_NEAR(2., knobValue(id, kDeepIDMatteParamId, 0), kTolerance);

    deepPick->setValues(3.5, 1.5, ViewSpec::all(), eValueChangedReasonUserEdited);
    ASSERT_TRUE(waitForPick(dynamic_cast<DeepMatteOpBase*>(position->getEffectInstance().get())));
    EXPECT_NEAR(1., knobValue(position, kDeepPositionMatteParamCenter, 0), kTolerance);
    EXPECT_NEAR(3., knobValue(position, kDeepMatteOpParamTranslate, 2), kTolerance);
}
