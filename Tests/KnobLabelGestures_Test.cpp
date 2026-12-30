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

#include <memory>
#include <string>
#include <vector>

#include <QApplication>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPoint>
#include <QPointF>
#include <QVBoxLayout>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#include "Gui/ClickableLabel.h"
#include "Gui/KnobGuiBool.h"
#include "Gui/KnobGuiValue.h"
#include "Gui/KnobUndoCommand.h"

#include "EditModeTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

class KnobLabelGesturesTest
    : public EditModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        EditModeNodeTest::SetUp();
        _page.reset(new QWidget());
        new QVBoxLayout(_page.get());
        _panel.reset(new EditModeTestContainer(_page.get()));
        _transform = create(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM);
        ASSERT_TRUE(bool(_transform));
    }

    virtual void TearDown() OVERRIDE
    {
        _guis.clear();
        _panel.reset();
        _page.reset();
        _transform.reset();
        EditModeNodeTest::TearDown();
    }

    // Builds a bool's row with a real label, wired to the knob as a settings panel wires it.
    KnobClickableLabel* buildBoolRow(const KnobIPtr& knob)
    {
        KnobGuiPtr gui = std::make_shared<KnobGuiBool>(knob, _panel.get());

        gui->initialize();

        QWidget* labelContainer = new QWidget(_page.get());
        QWidget* field = new QWidget(_page.get());
        QHBoxLayout* fieldLayout = new QHBoxLayout(field);
        KnobClickableLabel* label = new KnobClickableLabel(QString::fromUtf8("Invert"), gui, labelContainer);

        fieldLayout->setContentsMargins(0, 0, 0, 0);
        QObject::connect(label, SIGNAL(clicked(bool)), gui.get(), SIGNAL(labelClicked(bool)));
        gui->createGUI(field, labelContainer, label, 0, fieldLayout, true, 0, std::vector<KnobIPtr>());
        label->resize(80, 20);
        _page->layout()->addWidget(field);
        _panel->guis[knob.get()] = gui;
        _guis.push_back(gui);

        return label;
    }

    static void send(QWidget* widget,
                     QEvent::Type type,
                     const QPoint& pos,
                     Qt::MouseButton button,
                     Qt::MouseButtons buttons)
    {
        QMouseEvent e(type, QPointF(pos), widget->mapToGlobal(QPointF(pos)), button, buttons, Qt::NoModifier);

        QApplication::sendEvent(widget, &e);
    }

    static void click(QWidget* widget,
                      const QPoint& pos)
    {
        send(widget, QEvent::MouseButtonPress, pos, Qt::LeftButton, Qt::LeftButton);
        send(widget, QEvent::MouseButtonRelease, pos, Qt::LeftButton, Qt::NoButton);
    }

    KnobBoolPtr invertKnob() const
    {
        return std::dynamic_pointer_cast<KnobBool>(_transform->getKnobByName(kTransformNodeParamInvert));
    }

    template <class K>
    std::shared_ptr<K> addKnob(const char* name,
                               int dimension = 1)
    {
        std::shared_ptr<K> knob = AppManager::createKnob<K>(_transform->getEffectInstance().get(), std::string(name), dimension, false);

        // An expression resolves through the node's Python attributes, which a knob added after
        // node creation lacks until the node redeclares them.
        _transform->declarePythonFields();

        return knob;
    }

    void seek(int frame)
    {
        _app->getTimeLine()->seekFrame(frame, false, NULL, eTimelineChangeReasonOtherSeek);
    }

    static int keyCount(const KnobIPtr& knob,
                        int dimension = 0)
    {
        return knob->getKeyFramesCount(ViewIdx(0), dimension);
    }

    std::unique_ptr<QWidget> _page;
    std::unique_ptr<EditModeTestContainer> _panel;
    std::vector<KnobGuiPtr> _guis;
    NodePtr _transform;
};

TEST_F(KnobLabelGesturesTest, AClickOnABoolsLabelTogglesItOnce)
{
    KnobBoolPtr invert = invertKnob();

    ASSERT_TRUE(bool(invert));

    KnobClickableLabel* label = buildBoolRow(invert);
    const QPoint inside(10, 10);
    int doubleClicks = 0;

    QObject::connect(label, &KnobClickableLabel::doubleClicked, label, [&doubleClicks]() {
        ++doubleClicks;
    });

    EXPECT_FALSE(invert->getValue(0));
    send(label, QEvent::MouseButtonPress, inside, Qt::LeftButton, Qt::LeftButton);
    // The press alone must not act: a drag can still begin.
    EXPECT_FALSE(invert->getValue(0));
    send(label, QEvent::MouseButtonRelease, inside, Qt::LeftButton, Qt::NoButton);
    EXPECT_TRUE(invert->getValue(0));
    EXPECT_EQ(1, _panel->undoStack.count());

    click(label, inside);
    EXPECT_FALSE(invert->getValue(0));
    EXPECT_EQ(2, _panel->undoStack.count());
    EXPECT_EQ(0, doubleClicks);
}

TEST_F(KnobLabelGesturesTest, ADragFromABoolsLabelDoesNotToggleIt)
{
    KnobBoolPtr invert = invertKnob();

    ASSERT_TRUE(bool(invert));

    KnobClickableLabel* label = buildBoolRow(invert);
    const QPoint start(10, 10);
    const QPoint past = start + QPoint(QApplication::startDragDistance() + 2, 0);

    send(label, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    send(label, QEvent::MouseMove, past, Qt::NoButton, Qt::LeftButton);
    send(label, QEvent::MouseButtonRelease, start, Qt::LeftButton, Qt::NoButton);
    EXPECT_FALSE(invert->getValue(0));
    EXPECT_EQ(0, _panel->undoStack.count());

    send(label, QEvent::MouseButtonPress, start, Qt::RightButton, Qt::RightButton);
    send(label, QEvent::MouseButtonRelease, start, Qt::RightButton, Qt::NoButton);
    EXPECT_FALSE(invert->getValue(0));

    send(label, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    send(label, QEvent::MouseButtonRelease, QPoint(-5, -5), Qt::LeftButton, Qt::NoButton);
    EXPECT_FALSE(invert->getValue(0));
}

TEST_F(KnobLabelGesturesTest, ADoubleClickTogglesTwiceAndReportsIt)
{
    KnobBoolPtr invert = invertKnob();

    ASSERT_TRUE(bool(invert));

    KnobClickableLabel* label = buildBoolRow(invert);
    const QPoint inside(10, 10);
    int doubleClicks = 0;

    QObject::connect(label, &KnobClickableLabel::doubleClicked, label, [&doubleClicks]() {
        ++doubleClicks;
    });

    click(label, inside);
    send(label, QEvent::MouseButtonDblClick, inside, Qt::LeftButton, Qt::LeftButton);
    send(label, QEvent::MouseButtonRelease, inside, Qt::LeftButton, Qt::NoButton);
    EXPECT_EQ(1, doubleClicks);
    EXPECT_FALSE(invert->getValue(0));
    EXPECT_EQ(2, _panel->undoStack.count());
}

TEST_F(KnobLabelGesturesTest, APlainClickableLabelStillClicksOnPress)
{
    ClickableLabel label(QString::fromUtf8("fps"), 0);
    int clicks = 0;

    label.resize(80, 20);
    QObject::connect(&label, &ClickableLabel::clicked, &label, [&clicks](bool) {
        ++clicks;
    });
    send(&label, QEvent::MouseButtonPress, QPoint(10, 10), Qt::LeftButton, Qt::LeftButton);
    EXPECT_EQ(1, clicks);
    send(&label, QEvent::MouseButtonRelease, QPoint(10, 10), Qt::LeftButton, Qt::NoButton);
    EXPECT_EQ(1, clicks);
}

TEST_F(KnobLabelGesturesTest, AValueCopyWritesAPlainTargetAndUndoRestoresIt)
{
    KnobDoublePtr source = addKnob<KnobDouble>("copySource");
    KnobDoublePtr target = addKnob<KnobDouble>("copyTarget");

    ASSERT_TRUE(source && target);
    source->setValue(3.);
    target->setValue(1.);

    CopyKnobCommand copy(target, -1, source, -1, false);

    copy.redo();
    EXPECT_DOUBLE_EQ(3., target->getValue(0));
    EXPECT_EQ(0, keyCount(target));
    copy.undo();
    EXPECT_DOUBLE_EQ(1., target->getValue(0));
    copy.redo();
    EXPECT_DOUBLE_EQ(3., target->getValue(0));
}

TEST_F(KnobLabelGesturesTest, AValueCopyOntoAnAnimatedTargetKeysTheCurrentFrame)
{
    KnobDoublePtr source = addKnob<KnobDouble>("copySource");
    KnobDoublePtr target = addKnob<KnobDouble>("copyTarget");

    ASSERT_TRUE(source && target);
    target->setValueAtTime(1., 1., ViewSpec::all(), 0);
    target->setValueAtTime(10., 10., ViewSpec::all(), 0);
    seek(5);
    source->setValue(7.);

    const double before = target->getValueAtTime(5., 0);
    CopyKnobCommand copy(target, -1, source, -1, false);

    copy.redo();
    EXPECT_EQ(3, keyCount(target));
    EXPECT_DOUBLE_EQ(7., target->getValueAtTime(5., 0));
    copy.undo();
    EXPECT_EQ(2, keyCount(target));
    EXPECT_DOUBLE_EQ(before, target->getValueAtTime(5., 0));
    copy.redo();
    EXPECT_EQ(3, keyCount(target));
    EXPECT_DOUBLE_EQ(7., target->getValueAtTime(5., 0));
}

TEST_F(KnobLabelGesturesTest, AnAnimationCopyGivesAPlainTargetTheSourcesCurve)
{
    KnobDoublePtr source = addKnob<KnobDouble>("copySource");
    KnobDoublePtr target = addKnob<KnobDouble>("copyTarget");

    ASSERT_TRUE(source && target);
    source->setValueAtTime(1., 2., ViewSpec::all(), 0);
    source->setValueAtTime(20., 4., ViewSpec::all(), 0);
    target->setValue(9.);

    CopyKnobCommand copy(target, -1, source, -1, true);

    copy.redo();
    EXPECT_EQ(2, keyCount(target));
    EXPECT_DOUBLE_EQ(2., target->getValueAtTime(1., 0));
    EXPECT_DOUBLE_EQ(4., target->getValueAtTime(20., 0));
    copy.undo();
    EXPECT_EQ(0, keyCount(target));
    EXPECT_DOUBLE_EQ(9., target->getValue(0));
    copy.redo();
    EXPECT_EQ(2, keyCount(target));
}

TEST_F(KnobLabelGesturesTest, AnAnimationCopyReplacesAnAnimatedTargetsKeys)
{
    KnobDoublePtr source = addKnob<KnobDouble>("copySource");
    KnobDoublePtr target = addKnob<KnobDouble>("copyTarget");

    ASSERT_TRUE(source && target);
    source->setValueAtTime(1., 2., ViewSpec::all(), 0);
    source->setValueAtTime(20., 4., ViewSpec::all(), 0);
    target->setValueAtTime(3., 30., ViewSpec::all(), 0);
    target->setValueAtTime(6., 60., ViewSpec::all(), 0);
    target->setValueAtTime(9., 90., ViewSpec::all(), 0);

    CopyKnobCommand copy(target, -1, source, -1, true);

    copy.redo();
    EXPECT_EQ(2, keyCount(target));
    EXPECT_DOUBLE_EQ(4., target->getValueAtTime(20., 0));
    copy.undo();
    EXPECT_EQ(3, keyCount(target));
    EXPECT_DOUBLE_EQ(60., target->getValueAtTime(6., 0));
}

TEST_F(KnobLabelGesturesTest, AnAnimationCopyFromAnUnanimatedSourceRemovesTheTargetsKeys)
{
    KnobDoublePtr source = addKnob<KnobDouble>("copySource");
    KnobDoublePtr target = addKnob<KnobDouble>("copyTarget");

    ASSERT_TRUE(source && target);
    source->setValue(4.);
    target->setValueAtTime(1., 1., ViewSpec::all(), 0);
    target->setValueAtTime(10., 10., ViewSpec::all(), 0);
    seek(5);

    CopyKnobCommand copy(target, -1, source, -1, true);

    copy.redo();
    EXPECT_EQ(0, keyCount(target));
    EXPECT_DOUBLE_EQ(4., target->getValue(0));
    copy.undo();
    EXPECT_EQ(2, keyCount(target));
    EXPECT_DOUBLE_EQ(10., target->getValueAtTime(10., 0));
}

TEST_F(KnobLabelGesturesTest, AOneComponentSourceFillsEveryComponent)
{
    KnobDoublePtr source = addKnob<KnobDouble>("copySource");
    KnobColorPtr target = addKnob<KnobColor>("copyTarget", 3);

    ASSERT_TRUE(source && target);
    source->setValue(0.5);
    target->setValues(0.1, 0.2, 0.3, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);

    CopyKnobCommand copy(target, -1, source, -1, false);

    copy.redo();
    for (int i = 0; i < 3; ++i) {
        EXPECT_DOUBLE_EQ(0.5, target->getValue(i));
    }
    copy.undo();
    EXPECT_DOUBLE_EQ(0.1, target->getValue(0));
    EXPECT_DOUBLE_EQ(0.2, target->getValue(1));
    EXPECT_DOUBLE_EQ(0.3, target->getValue(2));
}

TEST_F(KnobLabelGesturesTest, AComponentDrivenByAnExpressionIsLeftAlone)
{
    KnobDoublePtr source = addKnob<KnobDouble>("copySource", 2);
    KnobDoublePtr target = addKnob<KnobDouble>("copyTarget", 2);

    ASSERT_TRUE(source && target);
    source->setValue(1., ViewSpec::all(), 0);
    source->setValue(2., ViewSpec::all(), 1);
    target->setValue(5., ViewSpec::all(), 0);
    target->setExpression(1, "8", false, true);
    ASSERT_EQ(std::string("8"), target->getExpression(1));

    CopyKnobCommand copy(target, -1, source, -1, false);

    copy.redo();
    EXPECT_DOUBLE_EQ(1., target->getValue(0));
    EXPECT_EQ(std::string("8"), target->getExpression(1));
    copy.undo();
    EXPECT_DOUBLE_EQ(5., target->getValue(0));
    EXPECT_EQ(std::string("8"), target->getExpression(1));
}

TEST_F(KnobLabelGesturesTest, ValueCopiesWorkOnIntBoolChoiceAndStringKnobs)
{
    KnobIntPtr intSource = addKnob<KnobInt>("intSource");
    KnobIntPtr intTarget = addKnob<KnobInt>("intTarget");
    KnobBoolPtr boolSource = addKnob<KnobBool>("boolSource");
    KnobBoolPtr boolTarget = addKnob<KnobBool>("boolTarget");
    KnobChoicePtr choiceSource = addKnob<KnobChoice>("choiceSource");
    KnobChoicePtr choiceTarget = addKnob<KnobChoice>("choiceTarget");
    KnobStringPtr stringSource = addKnob<KnobString>("stringSource");
    KnobStringPtr stringTarget = addKnob<KnobString>("stringTarget");

    ASSERT_TRUE(intSource && intTarget && boolSource && boolTarget);
    ASSERT_TRUE(choiceSource && choiceTarget && stringSource && stringTarget);

    std::vector<ChoiceOption> options;

    options.push_back(ChoiceOption("a"));
    options.push_back(ChoiceOption("b"));
    options.push_back(ChoiceOption("c"));
    choiceSource->populateChoices(options);
    choiceTarget->populateChoices(options);

    intSource->setValue(6);
    intTarget->setValue(2);
    boolSource->setValue(true);
    boolTarget->setValue(false);
    choiceSource->setValue(2);
    choiceTarget->setValue(0);
    stringSource->setValue(std::string("from"));
    stringTarget->setValue(std::string("to"));

    CopyKnobCommand intCopy(intTarget, -1, intSource, -1, false);
    CopyKnobCommand boolCopy(boolTarget, -1, boolSource, -1, false);
    CopyKnobCommand choiceCopy(choiceTarget, -1, choiceSource, -1, false);
    CopyKnobCommand stringCopy(stringTarget, -1, stringSource, -1, true);

    intCopy.redo();
    boolCopy.redo();
    choiceCopy.redo();
    stringCopy.redo();
    EXPECT_EQ(6, intTarget->getValue(0));
    EXPECT_TRUE(boolTarget->getValue(0));
    EXPECT_EQ(2, choiceTarget->getValue(0));
    EXPECT_EQ(std::string("from"), stringTarget->getValue(0));

    intCopy.undo();
    boolCopy.undo();
    choiceCopy.undo();
    stringCopy.undo();
    EXPECT_EQ(2, intTarget->getValue(0));
    EXPECT_FALSE(boolTarget->getValue(0));
    EXPECT_EQ(0, choiceTarget->getValue(0));
    EXPECT_EQ(std::string("to"), stringTarget->getValue(0));

    intCopy.redo();
    boolCopy.redo();
    choiceCopy.redo();
    stringCopy.redo();
    EXPECT_EQ(6, intTarget->getValue(0));
    EXPECT_TRUE(boolTarget->getValue(0));
    EXPECT_EQ(2, choiceTarget->getValue(0));
    EXPECT_EQ(std::string("from"), stringTarget->getValue(0));
}

TEST_F(KnobLabelGesturesTest, AnimationCopiesWorkOnIntChoiceAndColourKnobs)
{
    KnobIntPtr intSource = addKnob<KnobInt>("intSource");
    KnobIntPtr intTarget = addKnob<KnobInt>("intTarget");
    KnobChoicePtr choiceSource = addKnob<KnobChoice>("choiceSource");
    KnobChoicePtr choiceTarget = addKnob<KnobChoice>("choiceTarget");
    KnobColorPtr colorSource = addKnob<KnobColor>("colorSource", 3);
    KnobColorPtr colorTarget = addKnob<KnobColor>("colorTarget", 3);

    ASSERT_TRUE(intSource && intTarget && choiceSource && choiceTarget && colorSource && colorTarget);

    std::vector<ChoiceOption> options;

    options.push_back(ChoiceOption("a"));
    options.push_back(ChoiceOption("b"));
    options.push_back(ChoiceOption("c"));
    choiceSource->populateChoices(options);
    choiceTarget->populateChoices(options);

    intSource->setValueAtTime(1., 4, ViewSpec::all(), 0);
    intSource->setValueAtTime(10., 8, ViewSpec::all(), 0);
    intTarget->setValue(1);
    choiceSource->setValueAtTime(1., 1, ViewSpec::all(), 0);
    choiceSource->setValueAtTime(10., 2, ViewSpec::all(), 0);
    choiceTarget->setValue(0);
    for (int i = 0; i < 3; ++i) {
        colorSource->setValueAtTime(1., 0.1 * (i + 1), ViewSpec::all(), i);
        colorSource->setValueAtTime(10., 0.5 + 0.1 * i, ViewSpec::all(), i);
    }
    colorTarget->setValues(0.9, 0.9, 0.9, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);

    CopyKnobCommand intCopy(intTarget, -1, intSource, -1, true);
    CopyKnobCommand choiceCopy(choiceTarget, -1, choiceSource, -1, true);
    CopyKnobCommand colorCopy(colorTarget, -1, colorSource, -1, true);

    for (int pass = 0; pass < 2; ++pass) {
        intCopy.redo();
        choiceCopy.redo();
        colorCopy.redo();
        EXPECT_EQ(2, keyCount(intTarget));
        EXPECT_EQ(8, intTarget->getValueAtTime(10., 0));
        EXPECT_EQ(2, keyCount(choiceTarget));
        EXPECT_EQ(1, choiceTarget->getValueAtTime(1., 0));
        EXPECT_EQ(2, choiceTarget->getValueAtTime(10., 0));
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(2, keyCount(colorTarget, i));
            EXPECT_DOUBLE_EQ(0.5 + 0.1 * i, colorTarget->getValueAtTime(10., i));
        }

        intCopy.undo();
        choiceCopy.undo();
        colorCopy.undo();
        EXPECT_EQ(0, keyCount(intTarget));
        EXPECT_EQ(1, intTarget->getValue(0));
        EXPECT_EQ(0, keyCount(choiceTarget));
        EXPECT_EQ(0, choiceTarget->getValue(0));
        for (int i = 0; i < 3; ++i) {
            EXPECT_EQ(0, keyCount(colorTarget, i));
            EXPECT_DOUBLE_EQ(0.9, colorTarget->getValue(i));
        }
    }
}

TEST_F(KnobLabelGesturesTest, ARedoReplaysTheCopyAsFirstMade)
{
    KnobDoublePtr source = addKnob<KnobDouble>("copySource");
    KnobDoublePtr target = addKnob<KnobDouble>("copyTarget");

    ASSERT_TRUE(source && target);
    source->setValueAtTime(1., 2., ViewSpec::all(), 0);
    source->setValueAtTime(10., 20., ViewSpec::all(), 0);
    target->setValueAtTime(1., 1., ViewSpec::all(), 0);
    target->setValueAtTime(10., 10., ViewSpec::all(), 0);
    seek(5);

    CopyKnobCommand copy(target, -1, source, -1, false);

    copy.redo();
    ASSERT_EQ(3, keyCount(target));

    const double copied = target->getValueAtTime(5., 0);

    copy.undo();
    seek(8);
    source->setValueAtTime(5., 100., ViewSpec::all(), 0);
    source->setValueAtTime(8., 200., ViewSpec::all(), 0);
    copy.redo();
    EXPECT_EQ(3, keyCount(target));
    EXPECT_DOUBLE_EQ(copied, target->getValueAtTime(5., 0));
    EXPECT_DOUBLE_EQ(10., target->getValueAtTime(10., 0));
}

TEST_F(KnobLabelGesturesTest, AKnobCannotBeCopiedOntoItselfOrAnIncompatibleType)
{
    KnobDoublePtr number = addKnob<KnobDouble>("copyNumber");
    KnobIntPtr integer = addKnob<KnobInt>("copyInteger");
    KnobStringPtr text = addKnob<KnobString>("copyText");

    ASSERT_TRUE(number && integer && text);
    EXPECT_FALSE(CopyKnobCommand::canCopy(number, number));
    EXPECT_FALSE(CopyKnobCommand::canCopy(text, number));
    EXPECT_FALSE(CopyKnobCommand::canCopy(number, text));
    EXPECT_TRUE(CopyKnobCommand::canCopy(integer, number));
}

TEST_F(KnobLabelGesturesTest, UndoingAValuePasteRemovesTheKeyItAdded)
{
    KnobDoublePtr source = addKnob<KnobDouble>("pasteSource");
    KnobDoublePtr target = addKnob<KnobDouble>("pasteTarget");

    ASSERT_TRUE(source && target);
    target->setValueAtTime(1., 1., ViewSpec::all(), 0);
    target->setValueAtTime(10., 10., ViewSpec::all(), 0);
    seek(5);
    source->setValue(7.);

    KnobGuiPtr gui = std::make_shared<KnobGuiDouble>(target, _panel.get());

    gui->initialize();
    _guis.push_back(gui);

    const double before = target->getValueAtTime(5., 0);
    PasteUndoCommand paste(gui, eKnobClipBoardTypeCopyValue, -1, -1, source);

    paste.redo();
    EXPECT_EQ(3, keyCount(target));
    EXPECT_DOUBLE_EQ(7., target->getValueAtTime(5., 0));
    paste.undo();
    EXPECT_EQ(2, keyCount(target));
    EXPECT_DOUBLE_EQ(before, target->getValueAtTime(5., 0));
}

} // namespace
