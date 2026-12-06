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

#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "TestBuiltInPlugins.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/LibraryBinary.h"
#include "Engine/Node.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/NodeSpec.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

#define kKnobRepeatTestPluginID "test.natron.built-in.KnobRepeat"

NATRON_NAMESPACE_ENTER

namespace {

RepeatedBlockSpec
layerBlockSpec()
{
    RepeatedBlockSpec spec;
    spec.countName = "layers";
    spec.countLabel = "Layers";
    spec.countDefault = 1;
    spec.countMinimum = 0;
    spec.countMaximum = 8;
    spec.groupStem = "layer";
    spec.groupLabel = "Layer";

    RepeatedKnobSpec amount;
    amount.type = RepeatedKnobSpec::Type::Double;
    amount.stem = "amount";
    amount.label = "Amount";
    amount.defaults = { 0.5 };
    spec.knobs.push_back(amount);

    RepeatedKnobSpec mode;
    mode.type = RepeatedKnobSpec::Type::Choice;
    mode.stem = "mode";
    mode.label = "Mode";
    mode.labelShowsIndex = true;
    mode.choices = { ChoiceOption("add", "Add", ""), ChoiceOption("multiply", "Multiply", "") };
    mode.defaults = { 0. };
    mode.animates = false;
    spec.knobs.push_back(mode);

    RepeatedKnobSpec tint;
    tint.type = RepeatedKnobSpec::Type::Color;
    tint.stem = "tint";
    tint.label = "Tint";
    tint.dimension = 3;
    tint.defaults = { 1. };
    spec.knobs.push_back(tint);

    return spec;
}

class KnobRepeatTestEffect
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new KnobRepeatTestEffect(n);
    }

    explicit KnobRepeatTestEffect(NodePtr n)
        : NativeEffectBase(n)
        , _layers(layerBlockSpec())
    {
    }

private:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindImage, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kKnobRepeatTestPluginID,
        .label = "Test Knob Repeat",
        .outputKind = eDataKindImage,
        .inputs = kInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void initializeKnobs() OVERRIDE FINAL
    {
        KnobPagePtr page = createKnob<KnobPage>(std::string("Controls"));

        _layers.create(this, page);

        // After the blocks, so that new blocks must be inserted before it.
        KnobDoublePtr gain = createKnob<KnobDouble>(std::string("Gain"));
        gain->setName("gain");
        page->addKnob(gain);
    }

    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL
    {
        _layers.onKnobsAboutToBeLoaded(serialization);
    }

    virtual void onKnobsLoaded() OVERRIDE FINAL
    {
        _layers.onKnobsLoaded();
    }

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/) OVERRIDE FINAL
    {
        return _layers.onKnobChanged(k);
    }

    NativeKnobRepeat _layers;
};

void
registerKnobRepeatTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        EffectInstancePtr node(KnobRepeatTestEffect::BuildEffect(NodePtr()));
        std::map<std::string, void (*)()> functions;

        testRegisteredPluginIds().insert(node->getPluginID());
        functions.insert(std::make_pair("BuildEffect", (void (*)())&KnobRepeatTestEffect::BuildEffect));
        LibraryBinary* binary = new LibraryBinary(functions);

        std::list<std::string> grouping;
        node->getPluginGrouping(&grouping);
        QStringList qgrouping;
        for (std::list<std::string>::iterator it = grouping.begin(); it != grouping.end(); ++it) {
            qgrouping.push_back(QString::fromUtf8(it->c_str()));
        }

        Plugin* p = appPTR->registerPlugin(QString(), qgrouping, QString::fromUtf8(node->getPluginID().c_str()), QString::fromUtf8(node->getPluginLabel().c_str()),
                                           QString::fromUtf8(""), QStringList(), node->isReader(), node->isWriter(), binary, node->renderThreadSafety() == eRenderSafetyUnsafe, node->getMajorVersion(), node->getMinorVersion(), false);
        p->setLabelWithoutSuffix(Plugin::makeLabelWithoutSuffix(p->getPluginLabel()));
    });
}

// Keeps what is recorded inside an open step.
class StepRecorder
    : public UndoRecorderI {
public:
    StepRecorder()
        : UndoRecorderI()
        , depth(0)
        , serial(0)
        , commands()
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
    }

    int depth;
    std::uint64_t serial;
    std::vector<UndoCommandPtr> commands;
};

} // namespace

class NativeKnobRepeatTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        registerKnobRepeatTestPluginOnce();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->setUndoRecorder(UndoRecorderPtr());
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr createRepeatNode()
    {
        return createNode(QString::fromUtf8(kKnobRepeatTestPluginID));
    }

    static KnobIntPtr countOf(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<KnobInt>(node->getKnobByName("layers"));
    }

    static KnobDoublePtr amountOf(const NodePtr& node,
                                  int block)
    {
        return std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(NativeKnobRepeat::knobName("amount", block)));
    }

    static KnobChoicePtr modeOf(const NodePtr& node,
                                int block)
    {
        return std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(NativeKnobRepeat::knobName("mode", block)));
    }

    static KnobColorPtr tintOf(const NodePtr& node,
                               int block)
    {
        return std::dynamic_pointer_cast<KnobColor>(node->getKnobByName(NativeKnobRepeat::knobName("tint", block)));
    }

    static int childIndex(const NodePtr& node,
                          const std::string& name)
    {
        KnobIPtr knob = node->getKnobByName(name);
        KnobIPtr parent = knob ? knob->getParentKnob() : KnobIPtr();
        KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(parent);
        if (!page) {
            return -1;
        }
        const std::vector<KnobIPtr> children = page->getChildren();
        for (std::size_t i = 0; i < children.size(); ++i) {
            if (children[i] == knob) {
                return (int)i;
            }
        }

        return -1;
    }
};

// Lowering the count deletes the blocks past it; raising it again brings them back with their
// defaults, while the first block keeps its values.
TEST_F(NativeKnobRepeatTest, CountDownAndUpKeepsTheFirstBlockAndDefaultsTheRest)
{
    NodePtr node = createRepeatNode();
    ASSERT_TRUE(bool(node));
    KnobIntPtr count = countOf(node);
    ASSERT_TRUE(bool(count));
    EXPECT_EQ(1, count->getValue());
    EXPECT_TRUE(bool(amountOf(node, 1)));
    EXPECT_FALSE(bool(amountOf(node, 2)));

    count->setValue(3);
    for (int block = 1; block <= 3; ++block) {
        ASSERT_TRUE(bool(amountOf(node, block))) << block;
        ASSERT_TRUE(bool(modeOf(node, block))) << block;
        ASSERT_TRUE(bool(tintOf(node, block))) << block;
        ASSERT_TRUE(bool(node->getKnobByName(NativeKnobRepeat::knobName("layer", block)))) << block;
    }
    EXPECT_FALSE(bool(amountOf(node, 4)));

    EXPECT_FALSE(amountOf(node, 2)->isUserKnob());
    EXPECT_TRUE(amountOf(node, 2)->isDeclaredByPlugin());
    EXPECT_EQ(std::string("Amount"), amountOf(node, 2)->getLabel());
    EXPECT_EQ(std::string("Mode 2"), modeOf(node, 2)->getLabel());
    EXPECT_EQ(std::string("Layer 2"), node->getKnobByName("layer2")->getLabel());
    EXPECT_EQ(node->getKnobByName("layer2"), amountOf(node, 2)->getParentKnob());
    EXPECT_EQ(childIndex(node, "layers") + 3, childIndex(node, "layer3"));
    EXPECT_EQ(childIndex(node, "layer3") + 1, childIndex(node, "gain"));

    amountOf(node, 1)->setValue(2.);
    modeOf(node, 1)->setValue(1);
    amountOf(node, 2)->setValue(3.);
    modeOf(node, 2)->setValue(1);
    amountOf(node, 3)->setValue(4.);
    tintOf(node, 3)->setValue(0.25, ViewSpec::all(), 1);

    count->setValue(1);
    EXPECT_TRUE(bool(amountOf(node, 1)));
    EXPECT_FALSE(bool(amountOf(node, 2)));
    EXPECT_FALSE(bool(modeOf(node, 2)));
    EXPECT_FALSE(bool(tintOf(node, 3)));
    EXPECT_FALSE(bool(node->getKnobByName("layer2")));
    EXPECT_FALSE(bool(node->getKnobByName("layer3")));
    EXPECT_EQ(childIndex(node, "layer1") + 1, childIndex(node, "gain"));

    count->setValue(3);
    ASSERT_TRUE(bool(amountOf(node, 1)) && bool(amountOf(node, 2)) && bool(amountOf(node, 3)));
    EXPECT_EQ(2., amountOf(node, 1)->getValue());
    EXPECT_EQ(1, modeOf(node, 1)->getValue());
    EXPECT_EQ(0.5, amountOf(node, 2)->getValue());
    EXPECT_EQ(0, modeOf(node, 2)->getValue());
    EXPECT_EQ(0.5, amountOf(node, 3)->getValue());
    EXPECT_EQ(1., tintOf(node, 3)->getValue(1));
    EXPECT_FALSE(amountOf(node, 2)->hasModifications());
}

// A project saved with three blocks and animation in the second reopens with all three blocks,
// the animation and the other saved values.
TEST_F(NativeKnobRepeatTest, SavedBlocksAndAnimationReload)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createRepeatNode();
    ASSERT_TRUE(bool(node));
    countOf(node)->setValue(3);
    ASSERT_TRUE(bool(amountOf(node, 2)) && bool(tintOf(node, 3)) && bool(modeOf(node, 3)));
    amountOf(node, 2)->setValueAtTime(1., 1., ViewSpec::all(), 0);
    amountOf(node, 2)->setValueAtTime(10., 5., ViewSpec::all(), 0);
    tintOf(node, 3)->setValue(0.25, ViewSpec::all(), 1);
    modeOf(node, 3)->setValue(1);
    const std::string name = node->getScriptName();
    node.reset();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("knob-repeat.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(3, countOf(loaded)->getValue());
    ASSERT_TRUE(bool(amountOf(loaded, 3)));
    EXPECT_FALSE(bool(amountOf(loaded, 4)));
    KnobDoublePtr amount2 = amountOf(loaded, 2);
    ASSERT_TRUE(bool(amount2));
    EXPECT_TRUE(amount2->isAnimated(0));
    EXPECT_EQ(1., amount2->getValueAtTime(1., 0));
    EXPECT_EQ(5., amount2->getValueAtTime(10., 0));
    EXPECT_EQ(0.5, amountOf(loaded, 1)->getValue());
    ASSERT_TRUE(bool(tintOf(loaded, 3)));
    EXPECT_EQ(0.25, tintOf(loaded, 3)->getValue(1));
    EXPECT_EQ(1., tintOf(loaded, 3)->getValue(0));
    EXPECT_EQ(1, modeOf(loaded, 3)->getValue());
    EXPECT_EQ(childIndex(loaded, "layer3") + 1, childIndex(loaded, "gain"));
}

// Undoing a count change brings the deleted blocks back with their values and animation, and
// redoing it deletes them again.
TEST_F(NativeKnobRepeatTest, UndoOfACountChangeRestoresTheBlocks)
{
    NodePtr node = createRepeatNode();
    ASSERT_TRUE(bool(node));
    KnobIntPtr count = countOf(node);
    ASSERT_TRUE(bool(count));
    count->setValue(3);
    ASSERT_TRUE(bool(amountOf(node, 2)) && bool(amountOf(node, 3)));
    amountOf(node, 1)->setValue(2.);
    amountOf(node, 2)->setValueAtTime(1., 1., ViewSpec::all(), 0);
    amountOf(node, 2)->setValueAtTime(10., 5., ViewSpec::all(), 0);
    amountOf(node, 3)->setValue(4.);
    modeOf(node, 3)->setValue(1);

    std::shared_ptr<StepRecorder> recorder = std::make_shared<StepRecorder>();
    getApp()->setUndoRecorder(recorder);
    const auto setCount = [this, &count](int value) {
        UndoStepGuard step(getApp(), "test");
        count->setValue(value);
    };
    const auto undoLast = [this, &recorder]() {
        UndoReplayGuard replaying(getApp());
        recorder->commands.back()->undo();
    };
    const auto redoLast = [this, &recorder]() {
        UndoReplayGuard replaying(getApp());
        recorder->commands.back()->redo();
    };
    const auto expectRestored = [this, &node, &count]() {
        EXPECT_EQ(3, count->getValue());
        ASSERT_TRUE(bool(amountOf(node, 2)) && bool(amountOf(node, 3)) && bool(modeOf(node, 3)));
        EXPECT_EQ(2., amountOf(node, 1)->getValue());
        EXPECT_TRUE(amountOf(node, 2)->isAnimated(0));
        EXPECT_EQ(1., amountOf(node, 2)->getValueAtTime(1., 0));
        EXPECT_EQ(5., amountOf(node, 2)->getValueAtTime(10., 0));
        EXPECT_EQ(4., amountOf(node, 3)->getValue());
        EXPECT_EQ(1, modeOf(node, 3)->getValue());
        EXPECT_EQ(childIndex(node, "layer3") + 1, childIndex(node, "gain"));
    };

    setCount(1);
    ASSERT_EQ(1u, recorder->commands.size());
    EXPECT_FALSE(bool(amountOf(node, 2)));
    EXPECT_FALSE(bool(node->getKnobByName("layer3")));

    undoLast();
    expectRestored();

    redoLast();
    EXPECT_EQ(1, count->getValue());
    EXPECT_FALSE(bool(amountOf(node, 2)));
    EXPECT_EQ(2., amountOf(node, 1)->getValue());

    undoLast();
    expectRestored();

    // Undo and redo record nothing of their own, and an unchanged count records nothing.
    EXPECT_EQ(1u, recorder->commands.size());
    setCount(3);
    EXPECT_EQ(1u, recorder->commands.size());

    setCount(4);
    ASSERT_EQ(2u, recorder->commands.size());
    ASSERT_TRUE(bool(amountOf(node, 4)));
    undoLast();
    EXPECT_EQ(3, count->getValue());
    EXPECT_FALSE(bool(amountOf(node, 4)));
    expectRestored();

    recorder->commands.clear();
}

NATRON_NAMESPACE_EXIT
