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
#include "Engine/KnobLinkGroup.h"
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
#define kRowButtonsTestPluginID "test.natron.built-in.KnobRepeatRowButtons"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kThirdRowExpression = "thisNode.amount1.get() * 3";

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

RepeatedBlockSpec
rowButtonsBlockSpec()
{
    RepeatedBlockSpec spec = layerBlockSpec();
    spec.countMaximum = 5;
    spec.rowButtons = true;

    RepeatedKnobSpec offset;
    offset.type = RepeatedKnobSpec::Type::Int;
    offset.stem = "offset";
    offset.label = "Offset";
    offset.dimension = 2;
    offset.defaults = { 7., 8. };
    spec.knobs.push_back(offset);

    RepeatedKnobSpec active;
    active.type = RepeatedKnobSpec::Type::Bool;
    active.stem = "active";
    active.label = "Active";
    active.defaults = { 1. };
    spec.knobs.push_back(active);

    RepeatedKnobSpec pattern;
    pattern.type = RepeatedKnobSpec::Type::String;
    pattern.stem = "pattern";
    pattern.label = "Pattern";
    pattern.defaultString = "none";
    spec.knobs.push_back(pattern);

    return spec;
}

// Counts what a button press costs the node.
class RowButtonsTestEffect
    : public NativeEffectBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new RowButtonsTestEffect(n);
    }

    explicit RowButtonsTestEffect(NodePtr n)
        : NativeEffectBase(n)
        , rowsChanged(0)
        , evaluations(0)
        , blocksInPlace(true)
        , layers(rowButtonsBlockSpec())
    {
    }

    int rowsChanged;
    int evaluations;
    bool blocksInPlace;
    NativeKnobRepeat layers;

private:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindImage, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kRowButtonsTestPluginID,
        .label = "Test Knob Repeat Row Buttons",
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

        layers.create(this, page);

        KnobDoublePtr gain = createKnob<KnobDouble>(std::string("Gain"));
        gain->setName("gain");
        page->addKnob(gain);
    }

    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL
    {
        layers.onKnobsAboutToBeLoaded(serialization);
    }

    virtual void onKnobsLoaded() OVERRIDE FINAL
    {
        layers.onKnobsLoaded();
    }

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/) OVERRIDE FINAL
    {
        if (!layers.onKnobChanged(k)) {
            return false;
        }
        ++rowsChanged;
        blocksInPlace = blocksInPlace && (layers.getBlockCount() == layers.getCountKnob()->getValue());

        return true;
    }

    virtual void evaluate(bool isSignificant,
                          bool refreshMetadatas) OVERRIDE FINAL
    {
        ++evaluations;
        NativeEffectBase::evaluate(isSignificant, refreshMetadatas);
    }
};

template <typename EFFECT>
void
registerKnobRepeatTestPluginOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        EffectInstancePtr node(EFFECT::BuildEffect(NodePtr()));
        std::map<std::string, void (*)()> functions;

        testRegisteredPluginIds().insert(node->getPluginID());
        functions.insert(std::make_pair("BuildEffect", (void (*)())&EFFECT::BuildEffect));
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
        registerKnobRepeatTestPluginOnce<KnobRepeatTestEffect>();
        registerKnobRepeatTestPluginOnce<RowButtonsTestEffect>();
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

    // Three rows: the first plain, the second animated, the third set by an expression.
    NodePtr createRowsNode()
    {
        NodePtr node = createNode(QString::fromUtf8(kRowButtonsTestPluginID));
        if (!node) {
            return node;
        }
        countOf(node)->setValue(3);
        amountOf(node, 1)->setValue(2.);
        amountOf(node, 2)->setValueAtTime(1., 1., ViewSpec::all(), 0);
        amountOf(node, 2)->setValueAtTime(10., 5., ViewSpec::all(), 0);
        modeOf(node, 2)->setValue(1);
        modeOf(node, 2)->setEnabled(0, false);
        tintOf(node, 2)->setValue(0.25, ViewSpec::all(), 1);
        rowKnob<KnobInt>(node, "offset", 2)->setValue(20, ViewSpec::all(), 1);
        rowKnob<KnobBool>(node, "active", 2)->setValue(false);
        rowKnob<KnobString>(node, "pattern", 2)->setValue("second");
        rowKnob<KnobString>(node, "pattern", 2)->setEnabled(0, false);
        amountOf(node, 3)->setExpression(0, kThirdRowExpression, false, true);
        rowKnob<KnobString>(node, "pattern", 3)->setValue("third");

        return node;
    }

    static RowButtonsTestEffect* effectOf(const NodePtr& node)
    {
        return dynamic_cast<RowButtonsTestEffect*>(node->getEffectInstance().get());
    }

    template <typename KNOB_TYPE>
    static std::shared_ptr<KNOB_TYPE> rowKnob(const NodePtr& node,
                                              const std::string& stem,
                                              int block)
    {
        return std::dynamic_pointer_cast<KNOB_TYPE>(node->getKnobByName(NativeKnobRepeat::knobName(stem, block)));
    }

    void press(const NodePtr& node,
               const std::string& stem,
               int block)
    {
        KnobButtonPtr button = rowKnob<KnobButton>(node, stem, block);
        ASSERT_TRUE(bool(button)) << stem << block;
        UndoStepGuard step(getApp(), "test");
        button->trigger();
    }

    static void expectSecondRowAt(const NodePtr& node,
                                  int block)
    {
        ASSERT_TRUE(bool(amountOf(node, block)));
        EXPECT_TRUE(amountOf(node, block)->isAnimated(0));
        EXPECT_EQ(1., amountOf(node, block)->getValueAtTime(1., 0));
        EXPECT_EQ(5., amountOf(node, block)->getValueAtTime(10., 0));
        EXPECT_EQ(1, modeOf(node, block)->getValue());
        EXPECT_FALSE(modeOf(node, block)->isEnabled(0));
        EXPECT_EQ(1., tintOf(node, block)->getValue(0));
        EXPECT_EQ(0.25, tintOf(node, block)->getValue(1));
        EXPECT_EQ(7, rowKnob<KnobInt>(node, "offset", block)->getValue(0));
        EXPECT_EQ(20, rowKnob<KnobInt>(node, "offset", block)->getValue(1));
        EXPECT_FALSE(rowKnob<KnobBool>(node, "active", block)->getValue());
        EXPECT_EQ(std::string("second"), rowKnob<KnobString>(node, "pattern", block)->getValue());
        EXPECT_FALSE(rowKnob<KnobString>(node, "pattern", block)->isEnabled(0));
    }

    static void expectThirdRowAt(const NodePtr& node,
                                 int block)
    {
        ASSERT_TRUE(bool(amountOf(node, block)));
        EXPECT_EQ(std::string(kThirdRowExpression), amountOf(node, block)->getExpression(0));
        EXPECT_TRUE(amountOf(node, block)->isExpressionValid(0, NULL));
        EXPECT_EQ(6., amountOf(node, block)->getValue());
        EXPECT_FALSE(amountOf(node, block)->isAnimated(0));
        EXPECT_EQ(0, modeOf(node, block)->getValue());
        EXPECT_TRUE(modeOf(node, block)->isEnabled(0));
        EXPECT_TRUE(rowKnob<KnobBool>(node, "active", block)->getValue());
        EXPECT_EQ(std::string("third"), rowKnob<KnobString>(node, "pattern", block)->getValue());
        EXPECT_TRUE(rowKnob<KnobString>(node, "pattern", block)->isEnabled(0));
    }

    static void expectDefaultRowAt(const NodePtr& node,
                                   int block)
    {
        ASSERT_TRUE(bool(amountOf(node, block)));
        EXPECT_FALSE(amountOf(node, block)->isAnimated(0));
        EXPECT_TRUE(amountOf(node, block)->getExpression(0).empty());
        EXPECT_EQ(0.5, amountOf(node, block)->getValue());
        EXPECT_EQ(0, modeOf(node, block)->getValue());
        EXPECT_TRUE(modeOf(node, block)->isEnabled(0));
        EXPECT_EQ(1., tintOf(node, block)->getValue(1));
        EXPECT_EQ(7, rowKnob<KnobInt>(node, "offset", block)->getValue(0));
        EXPECT_EQ(8, rowKnob<KnobInt>(node, "offset", block)->getValue(1));
        EXPECT_TRUE(rowKnob<KnobBool>(node, "active", block)->getValue());
        EXPECT_EQ(std::string("none"), rowKnob<KnobString>(node, "pattern", block)->getValue());
        EXPECT_TRUE(rowKnob<KnobString>(node, "pattern", block)->isEnabled(0));
    }

    static void expectOriginalRows(const NodePtr& node)
    {
        EXPECT_EQ(3, countOf(node)->getValue());
        EXPECT_FALSE(bool(amountOf(node, 4)));
        EXPECT_EQ(2., amountOf(node, 1)->getValue());
        expectSecondRowAt(node, 2);
        expectThirdRowAt(node, 3);
    }

    static bool areLinked(const KnobIPtr& a,
                          const KnobIPtr& b)
    {
        const KnobLinkGroupPtr group = a->getLinkGroup(0);

        return group && (group == b->getLinkGroup(0)) && group->isMemberLinked(a.get(), 0) && group->isMemberLinked(b.get(), 0);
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

TEST_F(NativeKnobRepeatTest, WithoutRowButtonsTheKnobListIsUnchanged)
{
    NodePtr node = createRepeatNode();
    ASSERT_TRUE(bool(node));
    countOf(node)->setValue(2);

    KnobPagePtr page = std::dynamic_pointer_cast<KnobPage>(countOf(node)->getParentKnob());
    ASSERT_TRUE(bool(page));
    std::vector<std::string> names;
    for (const KnobIPtr& child : page->getChildren()) {
        names.push_back(child->getName());
        if (KnobGroupPtr group = std::dynamic_pointer_cast<KnobGroup>(child)) {
            for (const KnobIPtr& knob : group->getChildren()) {
                names.push_back(knob->getName());
            }
        }
    }
    // The node itself puts its channel selector and a separator at the head of the page.
    const std::vector<std::string> expected = { kNodeParamChannelSet, kNodeParamLayerSeparator, "layers", "layer1", "amount1", "mode1", "tint1", "layer2", "amount2", "mode2", "tint2", "gain" };
    EXPECT_EQ(expected, names);
    EXPECT_FALSE(bool(node->getKnobByName("addAfter1")));
    EXPECT_FALSE(bool(node->getKnobByName("remove1")));
}

TEST_F(NativeKnobRepeatTest, RowButtonsAreNamedAndSitAfterTheRowsKnobs)
{
    NodePtr node = createRowsNode();
    ASSERT_TRUE(bool(node));
    KnobGroupPtr group = std::dynamic_pointer_cast<KnobGroup>(node->getKnobByName("layer2"));
    ASSERT_TRUE(bool(group));
    const std::vector<KnobIPtr> children = group->getChildren();
    ASSERT_EQ(8u, children.size());
    EXPECT_EQ(std::string("addAfter2"), children[6]->getName());
    EXPECT_EQ(std::string("Add After 2"), children[6]->getLabel());
    EXPECT_FALSE(children[6]->getHintToolTip().empty());
    EXPECT_FALSE(children[6]->isNewLineActivated());
    EXPECT_EQ(std::string("remove2"), children[7]->getName());
    EXPECT_EQ(std::string("Remove 2"), children[7]->getLabel());
    EXPECT_FALSE(children[7]->getHintToolTip().empty());
    EXPECT_EQ(2, effectOf(node)->layers.blockOfKnob(children[7].get()));
}

// The rows below an insertion move down whole, and one undo step brings them back exactly, however
// often it is replayed.
TEST_F(NativeKnobRepeatTest, AddAfterInTheMiddleMovesTheRowsBelowAndUndoes)
{
    NodePtr node = createRowsNode();
    ASSERT_TRUE(bool(node));
    KnobDoublePtr gain = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName("gain"));
    ASSERT_TRUE(bool(gain));
    ASSERT_NO_THROW(gain->setExpression(0, "thisNode.offset2.get()[1]", false, true));
    EXPECT_EQ(20., gain->getValue());
    expectOriginalRows(node);
    const std::size_t knobsBefore = node->getKnobs().size();

    std::shared_ptr<StepRecorder> recorder = std::make_shared<StepRecorder>();
    getApp()->setUndoRecorder(recorder);
    const auto expectInserted = [&node, &gain]() {
        EXPECT_EQ(4, countOf(node)->getValue());
        EXPECT_EQ(2., amountOf(node, 1)->getValue());
        expectDefaultRowAt(node, 2);
        expectSecondRowAt(node, 3);
        expectThirdRowAt(node, 4);
        EXPECT_FALSE(bool(amountOf(node, 5)));
        EXPECT_EQ(std::string("thisNode.offset2.get()[1]"), gain->getExpression(0));
        EXPECT_EQ(8., gain->getValue());
        EXPECT_EQ(childIndex(node, "layer4") + 1, childIndex(node, "gain"));
    };

    press(node, "addAfter", 1);
    expectInserted();
    ASSERT_EQ(1u, recorder->commands.size());
    const std::size_t knobsAfter = node->getKnobs().size();
    EXPECT_GT(knobsAfter, knobsBefore);

    for (int i = 0; i < 3; ++i) {
        {
            UndoReplayGuard replaying(getApp());
            recorder->commands.back()->undo();
        }
        expectOriginalRows(node);
        EXPECT_EQ(20., gain->getValue());
        EXPECT_EQ(knobsBefore, node->getKnobs().size());
        {
            UndoReplayGuard replaying(getApp());
            recorder->commands.back()->redo();
        }
        expectInserted();
        EXPECT_EQ(knobsAfter, node->getKnobs().size());
    }
    EXPECT_EQ(1u, recorder->commands.size());
    recorder->commands.clear();
}

// Removing a row moves the ones below up. An expression elsewhere that reads the last row is invalid
// while that row is gone and valid again once undo brings it back.
TEST_F(NativeKnobRepeatTest, RemoveMovesTheRowsBelowUpAndUndoes)
{
    NodePtr node = createRowsNode();
    ASSERT_TRUE(bool(node));
    countOf(node)->setValue(4);
    ASSERT_TRUE(bool(amountOf(node, 4)));
    amountOf(node, 4)->setValue(9.);
    KnobDoublePtr gain = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName("gain"));
    ASSERT_TRUE(bool(gain));
    ASSERT_NO_THROW(gain->setExpression(0, "thisNode.amount4.get()", false, true));

    std::shared_ptr<StepRecorder> recorder = std::make_shared<StepRecorder>();
    getApp()->setUndoRecorder(recorder);
    press(node, "remove", 2);
    ASSERT_EQ(1u, recorder->commands.size());

    const auto expectRemoved = [&node, &gain]() {
        EXPECT_EQ(3, countOf(node)->getValue());
        EXPECT_FALSE(bool(amountOf(node, 4)));
        EXPECT_EQ(2., amountOf(node, 1)->getValue());
        expectThirdRowAt(node, 2);
        EXPECT_EQ(9., amountOf(node, 3)->getValue());
        EXPECT_TRUE(amountOf(node, 3)->getExpression(0).empty());
        EXPECT_FALSE(gain->isExpressionValid(0, NULL));
    };
    expectRemoved();

    for (int i = 0; i < 2; ++i) {
        {
            UndoReplayGuard replaying(getApp());
            recorder->commands.back()->undo();
        }
        EXPECT_EQ(4, countOf(node)->getValue());
        expectSecondRowAt(node, 2);
        expectThirdRowAt(node, 3);
        EXPECT_EQ(9., amountOf(node, 4)->getValue());
        EXPECT_TRUE(gain->isExpressionValid(0, NULL));
        EXPECT_EQ(9., gain->getValue());
        {
            UndoReplayGuard replaying(getApp());
            recorder->commands.back()->redo();
        }
        expectRemoved();
    }
    recorder->commands.clear();
}

TEST_F(NativeKnobRepeatTest, MovedRowsSurviveASaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    NodePtr node = createRowsNode();
    ASSERT_TRUE(bool(node));
    press(node, "addAfter", 1);
    press(node, "addAfter", 4);
    press(node, "remove", 5);
    ASSERT_EQ(4, countOf(node)->getValue());
    const std::string name = node->getScriptName();
    node.reset();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("knob-repeat-rows.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_EQ(4, countOf(loaded)->getValue());
    EXPECT_EQ(2., amountOf(loaded, 1)->getValue());
    expectDefaultRowAt(loaded, 2);
    expectSecondRowAt(loaded, 3);
    expectThirdRowAt(loaded, 4);
    EXPECT_FALSE(bool(amountOf(loaded, 5)));
    EXPECT_TRUE(bool(rowKnob<KnobButton>(loaded, "remove", 4)));
}

// A two-way link and an alias follow their row, and the numbered knobs they left are free.
TEST_F(NativeKnobRepeatTest, LinksFollowTheirRow)
{
    NodePtr node = createRowsNode();
    NodePtr other = createNode(QString::fromUtf8(kRowButtonsTestPluginID));
    ASSERT_TRUE(bool(node) && bool(other));
    KnobDoublePtr partner = std::dynamic_pointer_cast<KnobDouble>(other->getKnobByName("gain"));
    KnobStringPtr alias = rowKnob<KnobString>(other, "pattern", 1);
    ASSERT_TRUE(bool(partner) && bool(alias));
    ASSERT_TRUE(partner->linkTo(0, amountOf(node, 2), 0));
    ASSERT_TRUE(alias->setKnobAsAliasOfThis(rowKnob<KnobString>(node, "pattern", 2), true));
    ASSERT_TRUE(areLinked(partner, amountOf(node, 2)));

    std::shared_ptr<StepRecorder> recorder = std::make_shared<StepRecorder>();
    getApp()->setUndoRecorder(recorder);
    press(node, "addAfter", 1);
    ASSERT_EQ(1u, recorder->commands.size());
    EXPECT_TRUE(areLinked(partner, amountOf(node, 3)));
    EXPECT_FALSE(bool(amountOf(node, 2)->getLinkGroup(0)));
    EXPECT_EQ(rowKnob<KnobString>(node, "pattern", 3), alias->getAliasMaster());
    EXPECT_EQ(5., partner->getValueAtTime(10., 0));
    EXPECT_EQ(std::string("second"), alias->getValue());
    expectSecondRowAt(node, 3);
    expectDefaultRowAt(node, 2);

    {
        UndoReplayGuard replaying(getApp());
        recorder->commands.back()->undo();
    }
    EXPECT_TRUE(areLinked(partner, amountOf(node, 2)));
    EXPECT_FALSE(bool(amountOf(node, 3)->getLinkGroup(0)));
    EXPECT_EQ(rowKnob<KnobString>(node, "pattern", 2), alias->getAliasMaster());
    expectOriginalRows(node);

    press(node, "remove", 2);
    ASSERT_EQ(2u, recorder->commands.size());
    EXPECT_FALSE(bool(partner->getLinkGroup(0)));
    EXPECT_FALSE(bool(alias->getAliasMaster()));
    EXPECT_EQ(5., partner->getValueAtTime(10., 0));
    {
        UndoReplayGuard replaying(getApp());
        recorder->commands.back()->undo();
    }
    EXPECT_TRUE(areLinked(partner, amountOf(node, 2)));
    EXPECT_EQ(rowKnob<KnobString>(node, "pattern", 2), alias->getAliasMaster());
    expectOriginalRows(node);
    recorder->commands.clear();
}

TEST_F(NativeKnobRepeatTest, APressNotifiesAndEvaluatesOnce)
{
    NodePtr node = createRowsNode();
    ASSERT_TRUE(bool(node));
    RowButtonsTestEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);

    for (const char* stem : { "addAfter", "remove" }) {
        effect->rowsChanged = 0;
        effect->evaluations = 0;
        press(node, stem, 1);
        EXPECT_EQ(1, effect->rowsChanged) << stem;
        EXPECT_EQ(1, effect->evaluations) << stem;
        EXPECT_TRUE(effect->blocksInPlace) << stem;
        EXPECT_FALSE(effect->layers.isMovingBlocks()) << stem;
    }
}

// The buttons stop at the count's range, and removing the only row leaves none.
TEST_F(NativeKnobRepeatTest, RowButtonsRespectTheCountRange)
{
    NodePtr node = createRowsNode();
    ASSERT_TRUE(bool(node));
    std::shared_ptr<StepRecorder> recorder = std::make_shared<StepRecorder>();
    getApp()->setUndoRecorder(recorder);

    countOf(node)->setValue(5);
    recorder->commands.clear();
    EXPECT_FALSE(node->getKnobByName("addAfter1")->isEnabled(0));
    press(node, "addAfter", 1);
    EXPECT_EQ(5, countOf(node)->getValue());
    expectSecondRowAt(node, 2);
    EXPECT_TRUE(recorder->commands.empty());

    countOf(node)->setValue(1);
    recorder->commands.clear();
    EXPECT_TRUE(node->getKnobByName("addAfter1")->isEnabled(0));
    press(node, "remove", 1);
    EXPECT_EQ(0, countOf(node)->getValue());
    EXPECT_FALSE(bool(amountOf(node, 1)));
    EXPECT_FALSE(bool(node->getKnobByName("remove1")));
    ASSERT_EQ(1u, recorder->commands.size());
    {
        UndoReplayGuard replaying(getApp());
        recorder->commands.back()->undo();
    }
    EXPECT_EQ(1, countOf(node)->getValue());
    ASSERT_TRUE(bool(amountOf(node, 1)));
    EXPECT_EQ(2., amountOf(node, 1)->getValue());
    recorder->commands.clear();
}

// Something else decides a count with an expression or a plain two-way link, so a press leaves the
// rows alone.
TEST_F(NativeKnobRepeatTest, RowButtonsLeaveADrivenCountAlone)
{
    NodePtr node = createRowsNode();
    NodePtr other = createNode(QString::fromUtf8(kRowButtonsTestPluginID));
    ASSERT_TRUE(bool(node) && bool(other));
    std::shared_ptr<StepRecorder> recorder = std::make_shared<StepRecorder>();
    getApp()->setUndoRecorder(recorder);

    ASSERT_NO_THROW(countOf(node)->setExpression(0, "3", false, true));
    EXPECT_FALSE(node->getKnobByName("addAfter1")->isEnabled(0));
    EXPECT_FALSE(node->getKnobByName("remove1")->isEnabled(0));
    press(node, "addAfter", 1);
    press(node, "remove", 1);
    EXPECT_EQ(std::string("3"), countOf(node)->getExpression(0));
    EXPECT_TRUE(recorder->commands.empty());
    expectOriginalRows(node);
    countOf(node)->clearExpression(0, true);
    EXPECT_TRUE(node->getKnobByName("addAfter1")->isEnabled(0));
    EXPECT_TRUE(node->getKnobByName("remove1")->isEnabled(0));
    countOf(node)->setValue(3);
    recorder->commands.clear();

    ASSERT_TRUE(countOf(other)->linkTo(0, countOf(node), 0));
    recorder->commands.clear();
    EXPECT_FALSE(node->getKnobByName("addAfter1")->isEnabled(0));
    EXPECT_FALSE(node->getKnobByName("remove1")->isEnabled(0));
    press(node, "remove", 1);
    EXPECT_TRUE(recorder->commands.empty());
    expectOriginalRows(node);
}

NATRON_NAMESPACE_EXIT
