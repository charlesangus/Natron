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
#include <functional>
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
#include "Engine/Nodes/Network/CurveNet/CurveNetConstant.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportFlag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kCurveNetTestPluginID = "test.natron.network.CurveNetNode";

// Cooks "gain", its knob over the samples, and "in", the first curve of its input.
class CurveNetTestNode
    : public CurveNetNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new CurveNetTestNode(node);
    }

    explicit CurveNetTestNode(NodePtr node)
        : CurveNetNode(node)
    {
    }

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
    {
        CurveNetKnobValues gain;
        if (!sampleKnob(context, getAttributeKnob("gain"), 0, &gain, error)) {
            return false;
        }
        gainReads = gain.values.size();

        CurveNetDescription gainCurve = context.describeCurve("gain");
        for (std::size_t i = 0; i < context.sampleCount(); ++i) {
            if (i % kCurveNetCookCancelInterval == 0) {
                context.setProgress((double)i / context.sampleCount());
                if (context.isCancelled()) {
                    return false;
                }
            }
            gainCurve.samples.push_back(gain[i]);
            ++samplesCooked;
        }
        if (!out->addCurve(std::move(gainCurve), error)) {
            return false;
        }
        if (const CurveNetSampleSetConstPtr input = context.input(0)) {
            CurveNetDescription inCurve = context.describeCurve("in");
            for (std::size_t i = 0; i < context.sampleCount(); ++i) {
                inCurve.samples.push_back(input->curve(0).sample(context.sampleFrame(i)));
            }

            return out->addCurve(std::move(inCurve), error);
        }

        return true;
    }

    std::size_t gainReads = 0;
    std::size_t samplesCooked = 0;
};

NetworkNodeLayout
curveNetTestLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = kCurveNetTestPluginID;
    layout.label = "Test Curve Node";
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
    layout.buildEffect = &CurveNetTestNode::build;

    return layout;
}

void
registerCurveNetTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        const NetworkNodeLayout* layout = NetworkNode::addLayout(curveNetTestLayout());
        testRegisteredPluginIds().insert(layout->pluginId);
        (void)NetworkNode::registerPlugin(*layout);
    });
}

const char* const kCurveNetOperatorTestPluginID = "test.natron.network.CurveNetOperatorNode";

// Copies every curve of its input through the operator cook, the Curve page applied.
class CurveNetOperatorTestNode
    : public CurveNetNode {
public:
    static EffectInstance* build(NodePtr node)
    {
        return new CurveNetOperatorTestNode(node);
    }

    explicit CurveNetOperatorTestNode(NodePtr node)
        : CurveNetNode(node)
    {
    }

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE
    {
        const CurveNetOperator::CurveFunction keep = [](const CurveNetSampleSet::SampledCurve&, CurveNetDescription*, std::string*) {
            return true;
        };

        return CurveNetOperator::cookScopedCurves(context, context.input(0), "*", keep, out, error);
    }
};

NetworkNodeLayout
curveNetOperatorTestLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = kCurveNetOperatorTestPluginID;
    layout.label = "Test Curve Operator";
    layout.grouping = "Test/Network";
    layout.targets = { kCurveNetTarget };
    layout.pages = { "Main" };
    layout.attributes = { CurveNetOperator::scopeAttribute("Main") };
    CurveNetOperator::addInputAttributes(&layout, "Main", 1, 1);
    OutputPortDescriptor out;
    out.name = "out";
    out.type = kCurveNetPortType;
    out.typeClass = PortTypeClass::Curve;
    layout.outputs = { out };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);
    layout.buildEffect = &CurveNetOperatorTestNode::build;

    return layout;
}

void
registerCurveNetOperatorTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        const NetworkNodeLayout* layout = NetworkNode::addLayout(curveNetOperatorTestLayout());
        testRegisteredPluginIds().insert(layout->pluginId);
        (void)NetworkNode::registerPlugin(*layout);
    });
}

} // namespace

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING

class CurveNetNodeTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerCurveNetTestPluginOnce();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        setFrameRate(24.);
        setProjectRange(1, 50);

        CreateNodeArgs args(kCurveNetTestPluginID, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        node = getApp()->createNode(args);
        ASSERT_TRUE(bool(node));
        effect = dynamic_cast<CurveNetTestNode*>(node->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        effect = nullptr;
        node.reset();
        setFrameRate(24.);
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void setFrameRate(double fps)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("frameRate").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(fps);
    }

    void setProjectRange(int first,
                         int last)
    {
        KnobInt* knob = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(first, ViewSpec::all(), 0);
        knob->setValue(last, ViewSpec::all(), 1);
    }

    KnobDouble* number(const std::string& name)
    {
        return dynamic_cast<KnobDouble*>(effect->getAttributeKnob(name).get());
    }

    void setCustomRange(double start,
                        double end)
    {
        KnobChoice* range = dynamic_cast<KnobChoice*>(effect->getAttributeKnob(kCurveNetNodeParamRange).get());
        ASSERT_TRUE(range != nullptr);
        range->setValue((int)CurveNetRangeMode::Custom);
        ASSERT_TRUE(number(kCurveNetNodeParamStart) != nullptr);
        ASSERT_TRUE(number(kCurveNetNodeParamEnd) != nullptr);
        number(kCurveNetNodeParamStart)->setValue(start);
        number(kCurveNetNodeParamEnd)->setValue(end);
    }

    void setSampleRate(double rate)
    {
        KnobBool* overrideRate = dynamic_cast<KnobBool*>(effect->getAttributeKnob(kCurveNetNodeParamOverrideSampleRate).get());
        ASSERT_TRUE(overrideRate != nullptr);
        overrideRate->setValue(true);
        ASSERT_TRUE(number(kCurveNetNodeParamSampleRate) != nullptr);
        number(kCurveNetNodeParamSampleRate)->setValue(rate);
    }

    NodePtr node;
    CurveNetTestNode* effect = nullptr;
};

TEST_F(CurveNetNodeTest, CurvePageKnobs)
{
    const std::vector<std::pair<std::string, std::string>> labels = {
        { "curveRange", "Curve Range" },
        { "start", "Start" },
        { "end", "End" },
        { "overrideSampleRate", "Override Sample Rate" },
        { "sampleRate", "Sample Rate" },
        { "interpolation", "Interpolation" },
        { "extendLeft", "Extend Left" },
        { "extendRight", "Extend Right" },
        { "defaultValue", "Default Value" },
    };
    for (const std::pair<std::string, std::string>& expected : labels) {
        const KnobIPtr knob = effect->getAttributeKnob(expected.first);
        ASSERT_TRUE(bool(knob)) << expected.first;
        EXPECT_EQ(expected.second, knob->getLabel());
        EXPECT_FALSE(knob->isAnimationEnabled()) << expected.first;
    }
    EXPECT_TRUE(effect->getAttributeKnob("gain")->isAnimationEnabled());

    EXPECT_FALSE(number(kCurveNetNodeParamStart)->isEnabled(0));
    EXPECT_FALSE(number(kCurveNetNodeParamSampleRate)->isEnabled(0));
    setCustomRange(1., 2.);
    setSampleRate(48.);
    EXPECT_TRUE(number(kCurveNetNodeParamStart)->isEnabled(0));
    EXPECT_TRUE(number(kCurveNetNodeParamEnd)->isEnabled(0));
    EXPECT_TRUE(number(kCurveNetNodeParamSampleRate)->isEnabled(0));
}

TEST_F(CurveNetNodeTest, ProjectRangeResolves)
{
    setFrameRate(25.);
    setProjectRange(11, 30);
    EXPECT_TRUE(effect->dependsOnProjectFrameRange());

    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_EQ(11., settings.startFrame);
    EXPECT_EQ(30., settings.endFrame);
    EXPECT_EQ(25., settings.fps);
    EXPECT_EQ(25., settings.sampleRate);
    EXPECT_EQ(20u, settings.sampleCount);
    EXPECT_EQ(CurveNetInterpolation::Linear, settings.interpolation);
    EXPECT_EQ(CurveNetExtend::Hold, settings.extendLeft);
    EXPECT_EQ(CurveNetExtend::Hold, settings.extendRight);
    EXPECT_EQ(0., settings.defaultValue);

    CurveNetSampleSet set;
    ASSERT_TRUE(effect->cook(CurveNetCookContext(settings), &set, &error)) << error;
    ASSERT_EQ(1u, set.curveCount());
    EXPECT_EQ(20u, set.curve(0).sampleCount());
    EXPECT_EQ(30., set.curve(0).endFrame());
}

TEST_F(CurveNetNodeTest, CustomRangeAndRate)
{
    setCustomRange(10., 20.);
    setSampleRate(48.);

    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_EQ(10., settings.startFrame);
    EXPECT_EQ(20., settings.endFrame);
    EXPECT_EQ(24., settings.fps);
    EXPECT_EQ(48., settings.sampleRate);
    EXPECT_EQ(21u, settings.sampleCount);
    EXPECT_EQ(10.5, CurveNetCookContext(settings).sampleFrame(1));

    CurveNetSampleSet set;
    ASSERT_TRUE(effect->cook(CurveNetCookContext(settings), &set, &error)) << error;
    EXPECT_EQ(20., set.curve(0).endFrame());

    setCustomRange(7., 7.);
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_EQ(1u, settings.sampleCount);
}

TEST_F(CurveNetNodeTest, UnevenRangeEndsOnTheNextSample)
{
    setCustomRange(1., 10.);
    setSampleRate(10.);

    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    ASSERT_EQ(5u, settings.sampleCount);
    const CurveNetCookContext context(settings);
    EXPECT_LT(context.sampleFrame(3), 10.);
    EXPECT_NEAR(10.6, context.sampleFrame(4), 1e-12);

    CurveNetSampleSet set;
    ASSERT_TRUE(effect->cook(context, &set, &error)) << error;
    for (std::size_t i = 0; i < settings.sampleCount; ++i) {
        EXPECT_EQ(set.curve(0).frameAtIndex((double)i), context.sampleFrame(i));
    }
}

TEST_F(CurveNetNodeTest, ProjectRangeChangeChangesHash)
{
    const U64 before = node->getContentHash();
    setProjectRange(1, 60);
    const U64 after = node->getContentHash();
    EXPECT_NE(before, after);
    setProjectRange(1, 50);
    EXPECT_EQ(before, node->getContentHash());
}

TEST_F(CurveNetNodeTest, CustomRangeIgnoresProjectRange)
{
    setCustomRange(10., 20.);
    EXPECT_FALSE(effect->dependsOnProjectFrameRange());

    const U64 before = node->getContentHash();
    setProjectRange(3, 60);
    EXPECT_EQ(before, node->getContentHash());

    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_EQ(10., settings.startFrame);
    EXPECT_EQ(20., settings.endFrame);

    number(kCurveNetNodeParamEnd)->setValue(21.);
    EXPECT_NE(before, node->getContentHash());
}

TEST_F(CurveNetNodeTest, FrameRateChangeChangesHash)
{
    setCustomRange(10., 20.);
    const U64 before = node->getContentHash();
    setFrameRate(30.);
    EXPECT_NE(before, node->getContentHash());
}

TEST_F(CurveNetNodeTest, AnimatedValueReadPerSample)
{
    KnobDouble* gain = number("gain");
    ASSERT_TRUE(gain != nullptr);
    setCustomRange(1., 5.);
    setSampleRate(48.);
    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    const CurveNetCookContext context(settings);
    ASSERT_EQ(9u, context.sampleCount());

    {
        CurveNetSampleSet set;
        ASSERT_TRUE(effect->cook(context, &set, &error)) << error;
        EXPECT_EQ(1u, effect->gainReads);
        EXPECT_EQ(std::vector<double>(9, 1.), set.curve(0).samples());
    }

    gain->setValueAtTime(1., 10., ViewSpec::all(), 0);
    gain->setValueAtTime(5., 50., ViewSpec::all(), 0);
    {
        CurveNetSampleSet set;
        bool cooked = false;
        std::thread worker([&]() {
            cooked = effect->cook(context, &set, &error);
        });
        worker.join();
        ASSERT_TRUE(cooked) << error;
        EXPECT_EQ(9u, effect->gainReads);
        const std::vector<double>& samples = set.curve(0).samples();
        ASSERT_EQ(9u, samples.size());
        EXPECT_EQ(10., samples.front());
        EXPECT_EQ(50., samples.back());
        for (std::size_t i = 0; i < samples.size(); ++i) {
            EXPECT_EQ(gain->getValueAtTime(context.sampleFrame(i)), samples[i]) << i;
        }
    }

    gain->removeAnimation(ViewSpec::all(), 0);
    ASSERT_NO_THROW(gain->setExpression(0, "frame * 2", false, true));
    {
        CurveNetSampleSet set;
        ASSERT_TRUE(effect->cook(context, &set, &error)) << error;
        EXPECT_EQ(9u, effect->gainReads);
        EXPECT_EQ(2., set.curve(0).samples().front());
        EXPECT_EQ(10., set.curve(0).samples().back());
    }
}

TEST_F(CurveNetNodeTest, FailingExpressionReportsTheFrame)
{
    KnobDouble* gain = number("gain");
    ASSERT_TRUE(gain != nullptr);
    setCustomRange(1., 4.);
    ASSERT_NO_THROW(gain->setExpression(0, "[4., 5.][0 if frame != 3 else 9]", false, false));

    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    CurveNetSampleSet set;
    EXPECT_FALSE(effect->cook(CurveNetCookContext(settings), &set, &error));
    EXPECT_NE(std::string::npos, error.find("gain")) << error;
    EXPECT_NE(std::string::npos, error.find("frame 3")) << error;

    // The frames that succeeded are still good once the failing one is out of the range.
    setCustomRange(1., 2.);
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    CurveNetSampleSet shorter;
    ASSERT_TRUE(effect->cook(CurveNetCookContext(settings), &shorter, &error)) << error;
    EXPECT_EQ(std::vector<double>({ 4., 4. }), shorter.curve(0).samples());
}

TEST_F(CurveNetNodeTest, CancelStopsCook)
{
    setCustomRange(1., 100000.);
    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;

    const std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    const auto cancelOnProgress = [&](double fraction) {
        if (fraction > 0.) {
            cancelled->store(true);
        }
    };
    const CurveNetCookContext context(settings, {}, cancelled, cancelOnProgress);
    CurveNetSampleSet set;
    EXPECT_FALSE(effect->cook(context, &set, &error));
    EXPECT_TRUE(context.isCancelled());
    EXPECT_EQ((std::size_t)kCurveNetCookCancelInterval, effect->samplesCooked);
    EXPECT_TRUE(error.empty()) << error;

    // Reading the knob stops too, before a sample is cooked.
    effect->samplesCooked = 0;
    EXPECT_FALSE(effect->cook(context, &set, &error));
    EXPECT_EQ(0u, effect->samplesCooked);
    EXPECT_TRUE(error.empty()) << error;
}

TEST_F(CurveNetNodeTest, InputsKeepTheirOwnRangeAndRate)
{
    CurveNetDescription description;
    description.name = "ramp";
    description.startFrame = 3.;
    description.sampleRate = 12.;
    description.fps = 24.;
    description.samples = { 0., 2., 4. };
    CurveNetSampleSet ramp;
    std::string error;
    ASSERT_TRUE(ramp.addCurve(std::move(description), &error)) << error;
    const CurveNetSampleSetConstPtr input = std::make_shared<const CurveNetSampleSet>(std::move(ramp));

    setCustomRange(1., 9.);
    CurveNetCookSettings settings;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    const CurveNetCookContext context(settings, { input, nullptr });
    EXPECT_EQ(2u, context.inputCount());
    EXPECT_EQ(input, context.input(0));
    EXPECT_FALSE(bool(context.input(1)));
    EXPECT_FALSE(bool(context.input(2)));

    CurveNetSampleSet set;
    ASSERT_TRUE(effect->cook(context, &set, &error)) << error;
    const CurveNetSampleSet::SampledCurve* in = set.find("in");
    ASSERT_TRUE(in != nullptr);
    EXPECT_EQ(1., in->startFrame());
    EXPECT_EQ(24., in->sampleRate());
    const std::vector<double> expected = { 0., 0., 0., 1., 2., 3., 4., 4., 4. };
    EXPECT_EQ(expected, in->samples());
}

TEST_F(CurveNetNodeTest, BadRangeReportsError)
{
    CurveNetCookSettings settings;
    settings.sampleCount = 77;
    std::string error;

    setCustomRange(20., 10.);
    EXPECT_FALSE(effect->resolveCookSettings(&settings, &error));
    EXPECT_NE(std::string::npos, error.find("before it starts")) << error;
    EXPECT_FALSE(effect->resolveCookSettings(&settings, nullptr));

    setCustomRange(10., 20.);
    for (double rate : { 0., -24. }) {
        error.clear();
        setSampleRate(rate);
        EXPECT_FALSE(effect->resolveCookSettings(&settings, &error)) << rate;
        EXPECT_NE(std::string::npos, error.find("sample rate")) << error;
    }

    setSampleRate(24.);
    EXPECT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    settings.sampleCount = 77;

    error.clear();
    setFrameRate(0.);
    EXPECT_FALSE(effect->resolveCookSettings(&settings, &error));
    EXPECT_NE(std::string::npos, error.find("project frame rate")) << error;
    EXPECT_EQ(77u, settings.sampleCount);
}

class CurveNetNodeExportTest
    : public CurveNetNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        CurveNetNodeTest::SetUp();
        move = create(PLUGINID_NATRON_TRANSFORM, "Move");
        source = create(PLUGINID_CURVE_CONSTANT, "Source");
        ASSERT_TRUE(move && source);
        KnobInt* const count = dynamic_cast<KnobInt*>(source->getKnobByName(kCurveNetConstantParamRowCount).get());
        KnobString* const name = dynamic_cast<KnobString*>(source->getKnobByName("row1Name").get());
        KnobDouble* const value = dynamic_cast<KnobDouble*>(source->getKnobByName("row1Value").get());
        ASSERT_TRUE(count && name && value);
        count->setValue(1);
        name->setValue("translate_x");
        value->setValue(4.);
    }

    virtual void TearDown() OVERRIDE
    {
        move.reset();
        source.reset();
        CurveNetNodeTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const std::string& scriptName)
    {
        CreateNodeArgs args(pluginId, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr created = getApp()->createNode(args);
        if (created) {
            created->setScriptName(scriptName);
        }

        return created;
    }

    static void exportTo(const NodePtr& exporter,
                         const std::string& prefix,
                         bool on = true)
    {
        KnobString* const prefixKnob = dynamic_cast<KnobString*>(exporter->getKnobByName(kCurveNetNodeParamExportPrefix).get());
        KnobBool* const flag = dynamic_cast<KnobBool*>(exporter->getKnobByName(kCurveNetNodeParamExport).get());
        ASSERT_TRUE(prefixKnob && flag);
        prefixKnob->setValue(prefix);
        flag->setValue(on);
    }

    KnobDouble* translate() const
    {
        return dynamic_cast<KnobDouble*>(move->getKnobByName(kTransformNodeParamTranslate).get());
    }

    std::string message(const NodePtr& exporter) const
    {
        return getApp()->getCurveNetExports()->getMessage(exporter);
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

    NodePtr move;
    NodePtr source;
};

TEST_F(CurveNetNodeExportTest, ExportFlagDrivesByName)
{
    const KnobIPtr flag = source->getKnobByName(kCurveNetNodeParamExport);
    const KnobIPtr prefix = source->getKnobByName(kCurveNetNodeParamExportPrefix);
    ASSERT_TRUE(flag && prefix);
    EXPECT_EQ("Export", flag->getLabel());
    EXPECT_EQ("Export Prefix", prefix->getLabel());
    EXPECT_FALSE(flag->isAnimationEnabled());
    EXPECT_FALSE(dynamic_cast<KnobBool*>(flag.get())->getValue());

    exportTo(source, "Move");
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == 4.; }));
    EXPECT_EQ(source, getApp()->getCurveNetExports()->getExporter(*translate(), 0));
    EXPECT_FALSE(bool(getApp()->getCurveNetExports()->getExporter(*translate(), 1)));
    EXPECT_EQ(0., translate()->getValueAtTime(3., 1));
}

TEST_F(CurveNetNodeExportTest, ExportFlagAddModeAddsToOwnValue)
{
    KnobChoice* const mode = dynamic_cast<KnobChoice*>(source->getKnobByName(kCurveNetNodeParamExportMode).get());
    ASSERT_TRUE(mode != nullptr);
    EXPECT_EQ("Export Mode", mode->getLabel());
    EXPECT_FALSE(mode->isAnimationEnabled());
    EXPECT_EQ((int)CurveNetExportMode::Replace, mode->getValue());

    translate()->setValue(2., ViewSpec::all(), 0);
    mode->setValue((int)CurveNetExportMode::Add);
    exportTo(source, "Move");
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == 6.; }));
    EXPECT_EQ(source, getApp()->getCurveNetExports()->getExporter(*translate(), 0));

    mode->setValue((int)CurveNetExportMode::Replace);
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == 4.; }));

    exportTo(source, "Move", false);
    pumpPosted();
    EXPECT_EQ(2., translate()->getValueAtTime(3., 0));
}

TEST_F(CurveNetNodeExportTest, ExportFlagOffRestores)
{
    translate()->setValue(2., ViewSpec::all(), 0);
    exportTo(source, "Move");
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == 4.; }));

    exportTo(source, "Move", false);
    pumpPosted();
    EXPECT_EQ(2., translate()->getValueAtTime(3., 0));
    EXPECT_FALSE(bool(getApp()->getCurveNetKnobDrivers()->getDriver(*translate(), 0)));
}

TEST_F(CurveNetNodeExportTest, UnmatchedNamesWarn)
{
    exportTo(node, "Move");
    ASSERT_TRUE(pumpUntil([&]() { return !message(node).empty(); }));
    EXPECT_EQ("No parameter of Move is named for the curves gain", message(node));

    exportTo(node, "Nowhere");
    ASSERT_TRUE(pumpUntil([&]() { return message(node).find("Nowhere") != std::string::npos; }));
    EXPECT_EQ("There is no node \"Nowhere\" to export to", message(node));
}

TEST_F(CurveNetNodeExportTest, ExportKnobsDoNotRecook)
{
    const U64 before = node->getContentHash();
    exportTo(node, "Move");
    EXPECT_EQ(before, node->getContentHash());
    ASSERT_TRUE(pumpUntil([&]() { return !message(node).empty(); }));
    const std::size_t cooked = effect->samplesCooked;
    ASSERT_GT(cooked, 0u);

    exportTo(node, "app.Move");
    pumpPosted();
    EXPECT_EQ(before, node->getContentHash());
    EXPECT_EQ(cooked, effect->samplesCooked);
}

class CurveNetNodeOperatorTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        registerCurveNetOperatorTestPluginOnce();
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);

        CreateNodeArgs args(kCurveNetOperatorTestPluginID, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        node = getApp()->createNode(args);
        ASSERT_TRUE(bool(node));
        effect = dynamic_cast<CurveNetOperatorTestNode*>(node->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        effect = nullptr;
        node.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    // A curve whose settings differ from every default of the Generator page.
    static CurveNetSampleSetConstPtr inputSet()
    {
        CurveNetDescription description;
        description.name = "c";
        description.startFrame = 5.;
        description.sampleRate = 12.;
        description.fps = 24.;
        description.interpolation = CurveNetInterpolation::Cubic;
        description.extendLeft = CurveNetExtend::Mirror;
        description.extendRight = CurveNetExtend::Slope;
        description.defaultValue = 3.;
        description.samples = { 1., 4., 2., 8. };
        CurveNetSampleSet set;
        std::string error;
        EXPECT_TRUE(set.addCurve(std::move(description), &error)) << error;

        return std::make_shared<const CurveNetSampleSet>(std::move(set));
    }

    void cook(CurveNetSampleSet* out)
    {
        CurveNetCookSettings settings;
        std::string error;
        ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
        ASSERT_TRUE(effect->cook(CurveNetCookContext(settings, { inputSet() }), out, &error)) << error;
        ASSERT_EQ(1u, out->curveCount());
    }

    NodePtr node;
    CurveNetOperatorTestNode* effect = nullptr;
};

TEST_F(CurveNetNodeOperatorTest, OperatorPageHidesRange)
{
    for (const char* hidden : { kCurveNetNodeParamRange, kCurveNetNodeParamStart, kCurveNetNodeParamEnd, kCurveNetNodeParamOverrideSampleRate, kCurveNetNodeParamSampleRate }) {
        EXPECT_FALSE(bool(effect->getAttributeKnob(hidden))) << hidden;
        EXPECT_TRUE(effect->findAttribute(hidden) == nullptr) << hidden;
    }
    const std::vector<std::pair<std::string, std::string>> labels = {
        { "interpolation", "Interpolation" },
        { "extendLeft", "Extend Left" },
        { "extendRight", "Extend Right" },
        { "useDefaultValue", "Use Default Value" },
        { "defaultValue", "Default Value" },
    };
    for (const std::pair<std::string, std::string>& expected : labels) {
        const KnobIPtr knob = effect->getAttributeKnob(expected.first);
        ASSERT_TRUE(bool(knob)) << expected.first;
        EXPECT_EQ(expected.second, knob->getLabel());
        EXPECT_FALSE(knob->isAnimationEnabled()) << expected.first;
    }
    for (const char* choice : { kCurveNetNodeParamInterpolation, kCurveNetNodeParamExtendLeft, kCurveNetNodeParamExtendRight }) {
        const NetworkAttribute* attribute = effect->findAttribute(choice);
        ASSERT_TRUE(attribute != nullptr) << choice;
        ASSERT_FALSE(attribute->choices.empty()) << choice;
        EXPECT_EQ("From Input", attribute->choices[0].label) << choice;
        EXPECT_EQ(0, attribute->defaultChoice) << choice;
    }

    KnobDouble* defaultValue = dynamic_cast<KnobDouble*>(effect->getAttributeKnob(kCurveNetNodeParamDefaultValue).get());
    KnobBool* useDefault = dynamic_cast<KnobBool*>(effect->getAttributeKnob(kCurveNetNodeParamUseDefaultValue).get());
    ASSERT_TRUE(defaultValue != nullptr);
    ASSERT_TRUE(useDefault != nullptr);
    EXPECT_FALSE(defaultValue->isEnabled(0));
    useDefault->setValue(true);
    EXPECT_TRUE(defaultValue->isEnabled(0));

    useDefault->setValue(false);
    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_TRUE(settings.interpolationFromInput);
    EXPECT_TRUE(settings.extendLeftFromInput);
    EXPECT_TRUE(settings.extendRightFromInput);
    EXPECT_TRUE(settings.defaultValueFromInput);
}

TEST_F(CurveNetNodeOperatorTest, FromInputKeepsInputInterpolationAndExtend)
{
    const CurveNetSampleSetConstPtr input = inputSet();
    CurveNetSampleSet out;
    cook(&out);
    const CurveNetSampleSet::SampledCurve& curve = out.curve(0);
    EXPECT_EQ("c", curve.name());
    EXPECT_EQ(5., curve.startFrame());
    EXPECT_EQ(12., curve.sampleRate());
    EXPECT_EQ(CurveNetInterpolation::Cubic, curve.interpolation());
    EXPECT_EQ(CurveNetExtend::Mirror, curve.extendLeft());
    EXPECT_EQ(CurveNetExtend::Slope, curve.extendRight());
    EXPECT_EQ(3., curve.defaultValue());
    EXPECT_EQ(input->curve(0).samples(), curve.samples());

    // A Default Value left off does not apply, whatever it holds.
    KnobDouble* defaultValue = dynamic_cast<KnobDouble*>(effect->getAttributeKnob(kCurveNetNodeParamDefaultValue).get());
    ASSERT_TRUE(defaultValue != nullptr);
    defaultValue->setValue(9.);
    CurveNetSampleSet again;
    cook(&again);
    EXPECT_EQ(3., again.curve(0).defaultValue());
}

TEST_F(CurveNetNodeOperatorTest, OverrideExtendApplies)
{
    KnobChoice* extendLeft = dynamic_cast<KnobChoice*>(effect->getAttributeKnob(kCurveNetNodeParamExtendLeft).get());
    KnobBool* useDefault = dynamic_cast<KnobBool*>(effect->getAttributeKnob(kCurveNetNodeParamUseDefaultValue).get());
    KnobDouble* defaultValue = dynamic_cast<KnobDouble*>(effect->getAttributeKnob(kCurveNetNodeParamDefaultValue).get());
    ASSERT_TRUE(extendLeft != nullptr);
    ASSERT_TRUE(useDefault != nullptr);
    ASSERT_TRUE(defaultValue != nullptr);
    extendLeft->setValue(1 + (int)CurveNetExtend::Cycle);
    useDefault->setValue(true);
    defaultValue->setValue(7.);

    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_TRUE(settings.interpolationFromInput);
    EXPECT_FALSE(settings.extendLeftFromInput);
    EXPECT_EQ(CurveNetExtend::Cycle, settings.extendLeft);
    EXPECT_TRUE(settings.extendRightFromInput);
    EXPECT_FALSE(settings.defaultValueFromInput);
    EXPECT_EQ(7., settings.defaultValue);

    CurveNetSampleSet out;
    cook(&out);
    const CurveNetSampleSet::SampledCurve& curve = out.curve(0);
    EXPECT_EQ(CurveNetExtend::Cycle, curve.extendLeft());
    EXPECT_EQ(CurveNetExtend::Slope, curve.extendRight());
    EXPECT_EQ(CurveNetInterpolation::Cubic, curve.interpolation());
    EXPECT_EQ(7., curve.defaultValue());
    EXPECT_EQ(5., curve.startFrame());
    EXPECT_EQ(12., curve.sampleRate());
    EXPECT_EQ(inputSet()->curve(0).samples(), curve.samples());
}

TEST_F(CurveNetNodeTest, GeneratorPageSetsNothingFromInput)
{
    CurveNetCookSettings settings;
    std::string error;
    ASSERT_TRUE(effect->resolveCookSettings(&settings, &error)) << error;
    EXPECT_FALSE(settings.interpolationFromInput);
    EXPECT_FALSE(settings.extendLeftFromInput);
    EXPECT_FALSE(settings.extendRightFromInput);
    EXPECT_FALSE(settings.defaultValueFromInput);
    EXPECT_FALSE(bool(effect->getAttributeKnob(kCurveNetNodeParamUseDefaultValue)));
}
