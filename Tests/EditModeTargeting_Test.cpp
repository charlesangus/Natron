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
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <QApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QVBoxLayout>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/EditModeKind.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/ViewIdx.h"

#include "Gui/ColorAdjustPanel.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/EditModeController.h"
#include "Gui/EditModePieModel.h"
#include "Gui/KnobGuiBool.h"
#include "Gui/KnobGuiColor.h"
#include "Gui/KnobGuiGroup.h"
#include "Gui/KnobUndoCommand.h"
#include "Gui/TransformGroupEditModeTarget.h"
#include "Gui/ValueKnobEditModeTarget.h"

#include "EditModeTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

class EditModeTargetingTest
    : public EditModeNodeTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        EditModeNodeTest::SetUp();
        _page.reset(new QWidget());
        new QVBoxLayout(_page.get());
        _panel.reset(new EditModeTestContainer(_page.get()));

        _transform = create(PLUGINID_NATRON_TRANSFORM, PLUGIN_MAJOR_NATRON_TRANSFORM);
        _grade = create(PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE);
        ASSERT_TRUE(bool(_transform));
        ASSERT_TRUE(bool(_grade));
    }

    virtual void TearDown() OVERRIDE
    {
        _guis.clear();
        _panel.reset();
        _page.reset();
        _transform.reset();
        _grade.reset();
        EditModeNodeTest::TearDown();
    }

    // Builds knob's widgets on the page, the way a settings panel lays out one row.
    KnobGuiPtr buildRow(const KnobIPtr& knob,
                        QWidget** fieldOut = 0)
    {
        KnobGuiPtr gui;

        if (std::dynamic_pointer_cast<KnobColor>(knob)) {
            gui = std::make_shared<KnobGuiColor>(knob, _panel.get());
        } else if (std::dynamic_pointer_cast<KnobDouble>(knob)) {
            gui = std::make_shared<KnobGuiDouble>(knob, _panel.get());
        } else if (std::dynamic_pointer_cast<KnobInt>(knob)) {
            gui = std::make_shared<KnobGuiInt>(knob, _panel.get());
        } else if (std::dynamic_pointer_cast<KnobBool>(knob)) {
            gui = std::make_shared<KnobGuiBool>(knob, _panel.get());
        }
        if (!gui) {
            return gui;
        }
        gui->initialize();

        QWidget* label = new QWidget(_page.get());
        QWidget* field = new QWidget(_page.get());
        QHBoxLayout* fieldLayout = new QHBoxLayout(field);

        fieldLayout->setContentsMargins(0, 0, 0, 0);
        gui->createGUI(field, label, 0, 0, fieldLayout, true, 0, std::vector<KnobIPtr>());
        _page->layout()->addWidget(field);
        _panel->guis[knob.get()] = gui;
        _guis.push_back(gui);
        if (fieldOut) {
            *fieldOut = field;
        }

        return gui;
    }

    std::unique_ptr<QWidget> _page;
    std::unique_ptr<EditModeTestContainer> _panel;
    std::vector<KnobGuiPtr> _guis;
    NodePtr _transform;
    NodePtr _grade;
};

TEST_F(EditModeTargetingTest, HoverFindsTheKnobUnderThePointer)
{
    KnobGuiPtr translate = buildRow(_transform->getKnobByName(kTransformNodeParamTranslate));
    KnobGuiPtr multiply = buildRow(_grade->getKnobByName(kGradeParamMultiply));

    ASSERT_TRUE(bool(translate));
    ASSERT_TRUE(bool(multiply));

    KnobGuiValue* translateValue = dynamic_cast<KnobGuiValue*>(translate.get());
    KnobGuiColor* multiplyColor = dynamic_cast<KnobGuiColor*>(multiply.get());

    ASSERT_TRUE(translateValue && translateValue->getEditModeRowWidget());
    ASSERT_TRUE(multiplyColor && multiplyColor->getAdjustPanel());

    QWidget* translateRow = translateValue->getEditModeRowWidget();
    QWidget* insideTranslateRow = new QWidget(translateRow);

    EXPECT_EQ(translate.get(), editModeKnobAt(translateRow));
    EXPECT_EQ(translate.get(), editModeKnobAt(insideTranslateRow));
    EXPECT_EQ(multiply.get(), editModeKnobAt(multiplyColor->getAdjustPanel()));
    EXPECT_EQ((KnobGui*)0, editModeKnobAt(_page.get()));
    EXPECT_EQ((KnobGui*)0, editModeKnobAt(0));

    EXPECT_TRUE(isEditModeKnob(translate.get()));
    EXPECT_TRUE(isEditModeKnob(multiply.get()));
}

TEST_F(EditModeTargetingTest, HoveredKnobEngagesTheRightTarget)
{
    const char* names[] = {
        kTransformNodeParamTranslate,
        kTransformNodeParamRotate,
        kTransformNodeParamScale,
        kTransformNodeParamSkewX,
        kTransformNodeParamSkewY,
        kTransformNodeParamCenter,
    };

    for (std::size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        ASSERT_TRUE(bool(buildRow(_transform->getKnobByName(names[i]))));
    }

    KnobGuiPtr skewY = _panel->getKnobGui(_transform->getKnobByName(kTransformNodeParamSkewY));
    std::shared_ptr<TransformGroupEditModeTarget> group = std::dynamic_pointer_cast<TransformGroupEditModeTarget>(makeEditModeTarget(editModeKnobAt(dynamic_cast<KnobGuiValue*>(skewY.get())->getEditModeRowWidget())));

    ASSERT_TRUE(bool(group));
    EXPECT_EQ(eEditModeGroupMemberSkew, group->getMember());
    // Stepping looks the current knob up by getKnobGui(); reporting skewX here would step back onto skewY forever.
    EXPECT_EQ(skewY.get(), group->getKnobGui());

    KnobGuiPtr multiply = buildRow(_grade->getKnobByName(kGradeParamMultiply));
    std::shared_ptr<EditModeTarget> colour = makeEditModeTarget(multiply.get());

    ASSERT_TRUE(bool(colour));
    EXPECT_EQ(multiply.get(), colour->getKnobGui());
    EXPECT_FALSE(bool(std::dynamic_pointer_cast<ValueEditModeTargetBase>(colour)));
}

TEST_F(EditModeTargetingTest, CtrlDownStepsFromTheLastColourKnobOntoANumericKnob)
{
    // Every Grade knob in declaration order, filtered as orderedEditModeKnobs filters a panel.
    const std::vector<KnobIPtr>& knobs = _grade->getEffectInstance()->getKnobs();
    std::vector<KnobGui*> ordered;

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobGuiPtr gui = buildRow(knobs[i]);

        if (gui && isEditModeKnob(gui.get())) {
            ordered.push_back(gui.get());
        }
    }

    int lastColour = -1;

    for (std::size_t i = 0; i < ordered.size(); ++i) {
        if (dynamic_cast<KnobGuiColor*>(ordered[i])) {
            lastColour = (int)i;
        }
    }
    ASSERT_GE(lastColour, 0);
    ASSERT_LT(lastColour + 1, (int)ordered.size());

    std::vector<ColorKnobInfo> infos;

    for (std::size_t i = 0; i < ordered.size(); ++i) {
        ColorKnobInfo info;

        info.scriptName = ordered[i]->getKnob()->getName();
        info.enabled = ordered[i]->getKnob()->isEnabled(0);
        info.visible = !ordered[i]->isSecretRecursive();
        infos.push_back(info);
    }

    const int next = stepColorKnobIndex(infos, lastColour, 1);

    ASSERT_EQ(lastColour + 1, next);
    EXPECT_FALSE(dynamic_cast<KnobGuiColor*>(ordered[next]));

    std::shared_ptr<ValueKnobEditModeTarget> value = std::dynamic_pointer_cast<ValueKnobEditModeTarget>(makeEditModeTarget(ordered[next]));

    ASSERT_TRUE(bool(value));
    EXPECT_EQ(ordered[next], value->getKnobGui());
    EXPECT_EQ(lastColour, stepColorKnobIndex(infos, next, -1));
}

TEST_F(EditModeTargetingTest, SteppingStaysOnTheEngagedKnobsPage)
{
    const std::vector<KnobIPtr>& knobs = _grade->getEffectInstance()->getKnobs();
    std::vector<KnobGui*> ordered;
    KnobGui* multiply = 0;
    KnobGui* lifeTime = 0;

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobGuiPtr gui = buildRow(knobs[i]);

        if (!gui || !isEditModeKnob(gui.get())) {
            continue;
        }
        ordered.push_back(gui.get());
        if (knobs[i]->getName() == kGradeParamMultiply) {
            multiply = gui.get();
        } else if (knobs[i]->getName() == "nodeLifeTime") {
            lifeTime = gui.get();
        }
    }
    ASSERT_TRUE(multiply != 0);
    ASSERT_TRUE(lifeTime != 0);

    KnobPagePtr controls = multiply->getKnob()->getTopLevelPage();

    ASSERT_TRUE(bool(controls));
    ASSERT_NE(controls, lifeTime->getKnob()->getTopLevelPage());

    const std::vector<KnobGui*> onControls = restrictToPageOf(ordered, multiply);

    EXPECT_NE(onControls.end(), std::find(onControls.begin(), onControls.end(), multiply));
    EXPECT_EQ(onControls.end(), std::find(onControls.begin(), onControls.end(), lifeTime));
    for (std::size_t i = 0; i < onControls.size(); ++i) {
        EXPECT_EQ(controls, onControls[i]->getKnob()->getTopLevelPage());
    }

    const std::vector<KnobGui*> onNodePage = restrictToPageOf(ordered, lifeTime);

    EXPECT_NE(onNodePage.end(), std::find(onNodePage.begin(), onNodePage.end(), lifeTime));
    EXPECT_EQ(onNodePage.end(), std::find(onNodePage.begin(), onNodePage.end(), multiply));
}

TEST_F(EditModeTargetingTest, SelectedKnobOutranksTheHoveredAndLastTouchedOnes)
{
    KnobGuiPtr translate = buildRow(_transform->getKnobByName(kTransformNodeParamTranslate));
    KnobGuiPtr rotate = buildRow(_transform->getKnobByName(kTransformNodeParamRotate));
    KnobGuiPtr scale = buildRow(_transform->getKnobByName(kTransformNodeParamScale));

    ASSERT_TRUE(translate && rotate && scale);
    _page->show();

    EditModeKnobSelection selection;

    EXPECT_TRUE(selection.selectKnob(translate.get()));
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    EXPECT_TRUE(translate->isEditModeSelected());

    EXPECT_EQ(translate.get(), rankEditModeKnobs(selection.selectedKnob(), rotate.get(), scale.get()));
    EXPECT_EQ(rotate.get(), rankEditModeKnobs(0, rotate.get(), scale.get()));
    EXPECT_EQ(scale.get(), rankEditModeKnobs(0, 0, scale.get()));
    EXPECT_EQ((KnobGui*)0, rankEditModeKnobs(0, 0, 0));

    EXPECT_TRUE(selection.selectKnob(rotate.get()));
    EXPECT_EQ(rotate.get(), selection.selectedKnob());
    EXPECT_FALSE(translate->isEditModeSelected());
    EXPECT_TRUE(rotate->isEditModeSelected());
}

TEST_F(EditModeTargetingTest, EditingAnotherKnobsFieldDropsTheSelection)
{
    KnobGuiPtr translate = buildRow(_transform->getKnobByName(kTransformNodeParamTranslate));
    KnobGuiPtr rotate = buildRow(_transform->getKnobByName(kTransformNodeParamRotate));

    ASSERT_TRUE(translate && rotate);
    _page->show();

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.selectKnob(translate.get()));
    selection.handleFieldEdit(translate.get(), false);
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    selection.handleFieldEdit(rotate.get(), true);
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    selection.handleFieldEdit(rotate.get(), false);
    EXPECT_EQ((KnobGui*)0, selection.selectedKnob());
    EXPECT_FALSE(translate->isEditModeSelected());
}

TEST_F(EditModeTargetingTest, OnlyAUserEditOfAnotherKnobsValueDropsTheSelection)
{
    KnobIPtr translateKnob = _transform->getKnobByName(kTransformNodeParamTranslate);
    KnobIPtr rotateKnob = _transform->getKnobByName(kTransformNodeParamRotate);
    KnobDoublePtr translateValue = std::dynamic_pointer_cast<KnobDouble>(translateKnob);
    KnobDoublePtr rotateValue = std::dynamic_pointer_cast<KnobDouble>(rotateKnob);
    QWidget* rotateField = 0;
    KnobGuiPtr translate = buildRow(translateKnob);
    KnobGuiPtr rotate = buildRow(rotateKnob, &rotateField);

    ASSERT_TRUE(translate && rotate && translateValue && rotateValue && rotateField);
    _page->show();

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.selectKnob(translate.get()));

    // The press that starts Ctrl+E, landing in a field the pointer merely passed over.
    const QList<QWidget*> fieldChildren = rotateField->findChildren<QWidget*>();
    std::vector<QWidget*> fieldWidgets(fieldChildren.begin(), fieldChildren.end());

    fieldWidgets.push_back(rotateField);
    for (std::size_t i = 0; i < fieldWidgets.size(); ++i) {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier);

        QApplication::sendEvent(fieldWidgets[i], &press);
        QApplication::sendEvent(fieldWidgets[i], &release);
    }
    EXPECT_EQ(translate.get(), selection.selectedKnob());

    rotateValue->setValue(12., ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, NULL);
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    translateValue->setValue(3., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_EQ(translate.get(), selection.selectedKnob());

    rotateValue->setValue(24., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_EQ((KnobGui*)0, selection.selectedKnob());
    EXPECT_FALSE(translate->isEditModeSelected());
}

TEST_F(EditModeTargetingTest, ClosingThePanelDropsTheSelection)
{
    KnobGuiPtr translate = buildRow(_transform->getKnobByName(kTransformNodeParamTranslate));

    ASSERT_TRUE(bool(translate));
    _page->show();

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.selectKnob(translate.get()));
    _page->hide();
    EXPECT_EQ((KnobGui*)0, selection.selectedKnob());
    EXPECT_FALSE(translate->isEditModeSelected());
    EXPECT_FALSE(selection.selectKnob(translate.get()));
}

TEST_F(EditModeTargetingTest, HidingOrDisablingTheKnobDropsTheSelection)
{
    KnobIPtr translateKnob = _transform->getKnobByName(kTransformNodeParamTranslate);
    KnobIPtr rotateKnob = _transform->getKnobByName(kTransformNodeParamRotate);
    KnobGuiPtr translate = buildRow(translateKnob);
    KnobGuiPtr rotate = buildRow(rotateKnob);

    ASSERT_TRUE(translate && rotate);
    _page->show();

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.selectKnob(translate.get()));
    translateKnob->setSecret(true);
    EXPECT_EQ((KnobGui*)0, selection.selectedKnob());
    EXPECT_FALSE(translate->isEditModeSelected());
    translateKnob->setSecret(false);

    ASSERT_TRUE(selection.selectKnob(rotate.get()));
    rotateKnob->setAllDimensionsEnabled(false);
    EXPECT_EQ((KnobGui*)0, selection.selectedKnob());
    EXPECT_FALSE(rotate->isEditModeSelected());
    rotateKnob->setAllDimensionsEnabled(true);
}

TEST_F(EditModeTargetingTest, FoldingTheKnobsGroupKeepsTheSelection)
{
    KnobHolder* holder = _transform->getEffectInstance().get();
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, std::string("foldGroup"), 1, false);
    KnobDoublePtr folded = AppManager::createKnob<KnobDouble>(holder, std::string("foldedValue"), 1, false);

    ASSERT_TRUE(group && folded);
    group->addKnob(folded);
    group->setValue(true);

    KnobGuiPtr groupGui = std::make_shared<KnobGuiGroup>(group, _panel.get());

    groupGui->initialize();
    _panel->guis[group.get()] = groupGui;
    _guis.push_back(groupGui);

    KnobGuiPtr foldedGui = buildRow(folded);

    ASSERT_TRUE(bool(foldedGui));
    _page->show();

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.selectKnob(foldedGui.get()));
    group->setValue(false);
    ASSERT_TRUE(foldedGui->isSecretRecursive());
    EXPECT_EQ(foldedGui.get(), selection.selectedKnob());
    EXPECT_TRUE(foldedGui->isEditModeSelected());

    folded->setSecret(true);
    EXPECT_EQ((KnobGui*)0, selection.selectedKnob());
}

TEST_F(EditModeTargetingTest, UndoingACopyOntoAnotherKnobKeepsTheSelection)
{
    KnobIPtr translateKnob = _transform->getKnobByName(kTransformNodeParamTranslate);
    KnobIPtr rotateKnob = _transform->getKnobByName(kTransformNodeParamRotate);
    KnobDoublePtr source = AppManager::createKnob<KnobDouble>(_transform->getEffectInstance().get(), std::string("copySource"), 1, false);
    KnobGuiPtr translate = buildRow(translateKnob);
    KnobGuiPtr rotate = buildRow(rotateKnob);

    ASSERT_TRUE(translate && rotate && source);
    _page->show();
    source->setValue(30.);

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.selectKnob(translate.get()));

    CopyKnobCommand copy(rotateKnob, -1, source, -1, false);

    copy.redo();
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    copy.undo();
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    copy.redo();
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    copy.undo();
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    EXPECT_TRUE(translate->isEditModeSelected());
}

TEST_F(EditModeTargetingTest, ABoolLabelSelectsNothing)
{
    KnobGuiPtr translate = buildRow(_transform->getKnobByName(kTransformNodeParamTranslate));
    KnobGuiPtr invert = buildRow(_transform->getKnobByName(kTransformNodeParamInvert));

    ASSERT_TRUE(translate && invert);
    _page->show();

    EditModeKnobSelection selection;

    EXPECT_FALSE(selection.handleLabelClick(invert.get(), false));
    EXPECT_EQ((KnobGui*)0, selection.selectedKnob());

    ASSERT_TRUE(selection.selectKnob(translate.get()));
    EXPECT_FALSE(selection.handleLabelClick(invert.get(), false));
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    EXPECT_FALSE(invert->isEditModeSelected());
}

TEST_F(EditModeTargetingTest, ALabelClickInKnobEditModeLeavesTheSelection)
{
    KnobGuiPtr translate = buildRow(_transform->getKnobByName(kTransformNodeParamTranslate));
    KnobGuiPtr rotate = buildRow(_transform->getKnobByName(kTransformNodeParamRotate));

    ASSERT_TRUE(translate && rotate);
    _page->show();

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.handleLabelClick(translate.get(), false));
    EXPECT_FALSE(selection.handleLabelClick(rotate.get(), true));
    EXPECT_EQ(translate.get(), selection.selectedKnob());
    EXPECT_FALSE(rotate->isEditModeSelected());
    EXPECT_TRUE(selection.handleLabelClick(rotate.get(), false));
    EXPECT_EQ(rotate.get(), selection.selectedKnob());
}

TEST_F(EditModeTargetingTest, ALabelClickOnTheSelectedKnobDeselectsIt)
{
    KnobGuiPtr translate = buildRow(_transform->getKnobByName(kTransformNodeParamTranslate));
    KnobGuiPtr rotate = buildRow(_transform->getKnobByName(kTransformNodeParamRotate));

    ASSERT_TRUE(translate && rotate);
    _page->show();

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.handleLabelClick(translate.get(), false));
    EXPECT_TRUE(translate->isEditModeSelected());

    EXPECT_FALSE(selection.handleLabelClick(translate.get(), false));
    EXPECT_EQ((KnobGui*)0, selection.selectedKnob());
    EXPECT_FALSE(translate->isEditModeSelected());

    EXPECT_TRUE(selection.handleLabelClick(translate.get(), false));
    EXPECT_TRUE(selection.handleLabelClick(rotate.get(), false));
    EXPECT_EQ(rotate.get(), selection.selectedKnob());
    EXPECT_FALSE(translate->isEditModeSelected());
    EXPECT_TRUE(rotate->isEditModeSelected());
}

TEST_F(EditModeTargetingTest, TheSecondClickOfADoubleClickKeepsTheSelection)
{
    KnobGuiPtr rotate = buildRow(_transform->getKnobByName(kTransformNodeParamRotate));

    ASSERT_TRUE(bool(rotate));
    _page->show();

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.handleLabelClick(rotate.get(), false));
    EXPECT_TRUE(selection.handleLabelClick(rotate.get(), false, true));
    EXPECT_EQ(rotate.get(), selection.selectedKnob());
    EXPECT_TRUE(rotate->isEditModeSelected());
}

TEST_F(EditModeTargetingTest, OpeningAnotherPanelDropsTheSelection)
{
    KnobGuiPtr translate = buildRow(_transform->getKnobByName(kTransformNodeParamTranslate));

    ASSERT_TRUE(bool(translate));
    _page->show();

    EditModeKnobSelection selection;

    ASSERT_TRUE(selection.selectKnob(translate.get()));
    selection.handlePanelOpened(_panel.get());
    EXPECT_EQ(translate.get(), selection.selectedKnob());

    QWidget otherPage;
    EditModeTestContainer other(&otherPage);

    selection.handlePanelOpened(&other);
    EXPECT_EQ((KnobGui*)0, selection.selectedKnob());
    EXPECT_FALSE(translate->isEditModeSelected());
}

void
collectKnobEntries(const EditModePieEntry& entry,
                   std::vector<EditModePieEntry>* out)
{
    if (entry.type == eEditModePieEntryKnob) {
        out->push_back(entry);
    }
    for (std::size_t i = 0; i < entry.children.size(); ++i) {
        collectKnobEntries(entry.children[i], out);
    }
}

TEST_F(EditModeTargetingTest, AFoldedScaleIsOneUniformTargetAndABrokenOneIsOnePerAxis)
{
    KnobIPtr scaleKnob = _transform->getKnobByName(kTransformNodeParamScale);
    KnobGuiPtr scale = buildRow(scaleKnob);
    KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(scale.get());

    ASSERT_TRUE(value != nullptr);
    value->setDimensionsFolded(true);
    ASSERT_FALSE(value->areDimensionsBroken());

    std::vector<KnobGui*> knobs(1, scale.get());
    std::vector<EditModePieEntry> entries;

    EXPECT_FALSE(isEditModeKnobBroken(scale.get()));
    EXPECT_EQ(0, editModeKnobPartCount(scale.get()));
    EXPECT_FALSE(bool(makeEditModePartTarget(scale.get(), 0)));
    collectKnobEntries(buildEditModePieTree(knobs), &entries);
    ASSERT_EQ(1u, entries.size());
    EXPECT_EQ(QString::fromUtf8(scaleKnob->getLabel().c_str()), entries[0].label);
    EXPECT_EQ(-1, entries[0].part);

    std::shared_ptr<TransformGroupEditModeTarget> group = std::dynamic_pointer_cast<TransformGroupEditModeTarget>(makeEditModeTarget(scale.get()));

    ASSERT_TRUE(bool(group));
    EXPECT_FALSE(group->syncFoldState());
    EXPECT_EQ(kEditModeLockAll, group->getLockDimension());

    value->setDimensionsFolded(false);
    ASSERT_TRUE(value->areDimensionsBroken());
    EXPECT_TRUE(isEditModeKnobBroken(scale.get()));
    ASSERT_EQ(2, editModeKnobPartCount(scale.get()));

    entries.clear();
    collectKnobEntries(buildEditModePieTree(knobs), &entries);
    ASSERT_EQ(2u, entries.size());
    for (int d = 0; d < 2; ++d) {
        const QString axis = QString::fromUtf8(scaleKnob->getDimensionName(d).c_str()).toUpper();

        EXPECT_EQ(QString::fromUtf8(scaleKnob->getLabel().c_str()) + QString::fromUtf8(" ") + axis, entries[d].label);
        EXPECT_EQ(d, entries[d].part);
        EXPECT_TRUE(entries[d].holds(scale.get(), d));
        EXPECT_FALSE(entries[d].holds(scale.get(), 1 - d));

        std::shared_ptr<TransformGroupEditModeTarget> part = std::dynamic_pointer_cast<TransformGroupEditModeTarget>(makeEditModePartTarget(scale.get(), d));

        ASSERT_TRUE(bool(part));
        EXPECT_EQ(d, part->getLockDimension());
        EXPECT_EQ(d, part->getEditModePart());
    }
    EXPECT_FALSE(bool(makeEditModePartTarget(scale.get(), 2)));

    EXPECT_TRUE(group->syncFoldState());
    EXPECT_EQ(0, group->getLockDimension());
    EXPECT_TRUE(group->handleKey(Qt::Key_2, Qt::NoModifier, false));
    EXPECT_EQ(1, group->getEditModePart());

    EditModeEditState state;

    EXPECT_FALSE(group->getEditState(&state));

    value->setDimensionsFolded(true);
    EXPECT_TRUE(group->syncFoldState());
    EXPECT_EQ(kEditModeLockAll, group->getLockDimension());
    EXPECT_EQ(0, group->getEditModePart());
    EXPECT_TRUE(group->getEditState(&state));
}

TEST_F(EditModeTargetingTest, ASliderlessKnobIsOneTargetFoldedOrUnfolded)
{
    KnobIPtr translateKnob = _transform->getKnobByName(kTransformNodeParamTranslate);
    KnobGuiPtr translate = buildRow(translateKnob);
    KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(translate.get());

    KnobDoublePtr translateDouble = std::dynamic_pointer_cast<KnobDouble>(translateKnob);

    ASSERT_TRUE(value != nullptr);
    ASSERT_TRUE(bool(translateDouble));
    ASSERT_TRUE(translateDouble->isSliderDisabled());

    std::vector<KnobGui*> knobs(1, translate.get());

    for (int unfolded = 0; unfolded < 2; ++unfolded) {
        value->setDimensionsFolded(unfolded == 0);
        ASSERT_EQ(unfolded == 1, translateKnob->getDimensionsUnfoldedInGui());
        EXPECT_FALSE(value->areDimensionsBroken());
        EXPECT_FALSE(isEditModeKnobBroken(translate.get()));
        EXPECT_EQ(0, editModeKnobPartCount(translate.get()));
        EXPECT_FALSE(bool(makeEditModePartTarget(translate.get(), 0)));

        std::vector<EditModePieEntry> entries;

        collectKnobEntries(buildEditModePieTree(knobs), &entries);
        ASSERT_EQ(1u, entries.size());
        EXPECT_EQ(-1, entries[0].part);
    }
}

TEST_F(EditModeTargetingTest, ALoneValueTargetFollowsItsKnobsFoldState)
{
    KnobGuiPtr scale = buildRow(_transform->getKnobByName(kTransformNodeParamScale));
    KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(scale.get());

    ASSERT_TRUE(value != nullptr);
    value->setDimensionsFolded(true);

    std::shared_ptr<ValueKnobEditModeTarget> target = std::make_shared<ValueKnobEditModeTarget>(scale);

    EXPECT_FALSE(target->pinEditModePart(0));
    EXPECT_EQ(-1, target->getPinnedPart());

    value->setDimensionsFolded(false);
    EXPECT_TRUE(target->syncFoldState());
    EXPECT_EQ(0, target->getPinnedPart());
    EXPECT_EQ(0, target->getLockDimension());
    EXPECT_TRUE(target->pinEditModePart(1));
    EXPECT_EQ(1, target->getEditModePart());
    EXPECT_EQ(1, target->getLockDimension());

    value->setDimensionsFolded(true);
    EXPECT_TRUE(target->syncFoldState());
    EXPECT_EQ(-1, target->getPinnedPart());
    EXPECT_EQ(kEditModeLockAll, target->getLockDimension());
}

TEST_F(EditModeTargetingTest, ABrokenScaleLinksAgainOnAAsOneUndoableStep)
{
    KnobIPtr scaleKnob = _transform->getKnobByName(kTransformNodeParamScale);
    KnobDoublePtr scaleValue = std::dynamic_pointer_cast<KnobDouble>(scaleKnob);

    ASSERT_TRUE(bool(scaleValue));
    scaleValue->setValue(2., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    scaleValue->setValue(3., ViewSpec::all(), 1, eValueChangedReasonUserEdited, NULL);

    KnobGuiPtr scale = buildRow(scaleKnob);
    KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(scale.get());

    ASSERT_TRUE(value != nullptr);
    value->setDimensionsFolded(false);
    ASSERT_TRUE(isEditModeKnobBroken(scale.get()));

    std::shared_ptr<TransformGroupEditModeTarget> group = std::dynamic_pointer_cast<TransformGroupEditModeTarget>(makeEditModeTarget(scale.get()));

    ASSERT_TRUE(bool(group));
    EXPECT_TRUE(group->syncFoldState());
    EXPECT_TRUE(group->handleKey(Qt::Key_2, Qt::NoModifier, false));
    EXPECT_EQ(1, group->getEditModePart());

    const int undoSteps = _panel->undoStack.count();

    EXPECT_FALSE(group->handleKey(Qt::Key_A, Qt::NoModifier, true));
    EXPECT_TRUE(isEditModeKnobBroken(scale.get()));
    EXPECT_EQ(undoSteps, _panel->undoStack.count());

    EXPECT_TRUE(group->handleKey(Qt::Key_A, Qt::NoModifier, false));
    EXPECT_FALSE(value->areDimensionsBroken());
    EXPECT_EQ(0, editModeKnobPartCount(scale.get()));
    EXPECT_EQ(kEditModeLockAll, group->getLockDimension());

    EditModeEditState state;

    EXPECT_TRUE(group->getEditState(&state));
    EXPECT_DOUBLE_EQ(2., scaleValue->getValue(0));
    EXPECT_DOUBLE_EQ(2., scaleValue->getValue(1));
    EXPECT_EQ(undoSteps + 1, _panel->undoStack.count());

    _panel->undoStack.undo();
    EXPECT_DOUBLE_EQ(2., scaleValue->getValue(0));
    EXPECT_DOUBLE_EQ(3., scaleValue->getValue(1));
    EXPECT_TRUE(value->areDimensionsBroken());
    EXPECT_TRUE(group->syncFoldState());
    EXPECT_FALSE(group->getEditState(&state));
}

TEST_F(EditModeTargetingTest, ABrokenLoneValueTargetLinksAgainOnA)
{
    KnobIPtr scaleKnob = _transform->getKnobByName(kTransformNodeParamScale);
    KnobDoublePtr scaleValue = std::dynamic_pointer_cast<KnobDouble>(scaleKnob);

    ASSERT_TRUE(bool(scaleValue));
    scaleValue->setValue(4., ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    scaleValue->setValue(5., ViewSpec::all(), 1, eValueChangedReasonUserEdited, NULL);

    KnobGuiPtr scale = buildRow(scaleKnob);
    KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(scale.get());

    ASSERT_TRUE(value != nullptr);
    value->setDimensionsFolded(false);

    std::shared_ptr<ValueKnobEditModeTarget> target = std::make_shared<ValueKnobEditModeTarget>(scale);

    EXPECT_TRUE(target->syncFoldState());
    EXPECT_TRUE(target->pinEditModePart(1));

    const int undoSteps = _panel->undoStack.count();

    EXPECT_TRUE(target->handleKey(Qt::Key_A, Qt::NoModifier, false));
    EXPECT_FALSE(value->areDimensionsBroken());
    EXPECT_EQ(0, editModeKnobPartCount(scale.get()));
    EXPECT_EQ(-1, target->getPinnedPart());
    EXPECT_EQ(kEditModeLockAll, target->getLockDimension());
    EXPECT_DOUBLE_EQ(4., scaleValue->getValue(0));
    EXPECT_DOUBLE_EQ(4., scaleValue->getValue(1));
    EXPECT_EQ(undoSteps + 1, _panel->undoStack.count());
}

TEST_F(EditModeTargetingTest, ALinkedScaleKeepsItsValuesOnA)
{
    KnobIPtr scaleKnob = _transform->getKnobByName(kTransformNodeParamScale);
    KnobDoublePtr scaleValue = std::dynamic_pointer_cast<KnobDouble>(scaleKnob);
    KnobGuiPtr scale = buildRow(scaleKnob);
    KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(scale.get());

    ASSERT_TRUE(bool(scaleValue));
    ASSERT_TRUE(value != nullptr);
    value->setDimensionsFolded(true);

    std::shared_ptr<ValueKnobEditModeTarget> target = std::make_shared<ValueKnobEditModeTarget>(scale);

    EXPECT_FALSE(target->syncFoldState());

    const double x = scaleValue->getValue(0);
    const double y = scaleValue->getValue(1);
    const int undoSteps = _panel->undoStack.count();

    EXPECT_EQ(kEditModeLockAll, target->getLockDimension());
    EXPECT_FALSE(target->handleKey(Qt::Key_A, Qt::NoModifier, false));
    EXPECT_TRUE(target->handleKey(Qt::Key_Q, Qt::NoModifier, false));
    EXPECT_EQ(0, target->getLockDimension());
    EXPECT_TRUE(target->handleKey(Qt::Key_A, Qt::NoModifier, false));
    EXPECT_EQ(kEditModeLockAll, target->getLockDimension());
    EXPECT_EQ(-1, target->getPinnedPart());
    EXPECT_FALSE(value->areDimensionsBroken());
    EXPECT_DOUBLE_EQ(x, scaleValue->getValue(0));
    EXPECT_DOUBLE_EQ(y, scaleValue->getValue(1));
    EXPECT_EQ(undoSteps, _panel->undoStack.count());
}

TEST_F(EditModeTargetingTest, ABrokenKnobOffersOnlyItsWritableAxes)
{
    KnobIPtr scaleKnob = _transform->getKnobByName(kTransformNodeParamScale);
    KnobGuiPtr scale = buildRow(scaleKnob);
    KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(scale.get());

    ASSERT_TRUE(value != nullptr);
    value->setDimensionsFolded(false);
    ASSERT_TRUE(isEditModeKnobBroken(scale.get()));
    scaleKnob->setEnabled(0, false);

    ASSERT_EQ(2, editModeKnobPartCount(scale.get()));
    EXPECT_FALSE(isEditModeKnobPartAvailable(scale.get(), 0));
    EXPECT_TRUE(isEditModeKnobPartAvailable(scale.get(), 1));
    EXPECT_FALSE(isEditModeKnobPartAvailable(scale.get(), 2));
    EXPECT_EQ(1, nextAvailableEditModeKnobPart(scale.get(), 0, 1));
    EXPECT_EQ(1, nextAvailableEditModeKnobPart(scale.get(), 1, -1));
    EXPECT_EQ(-1, nextAvailableEditModeKnobPart(scale.get(), 0, -1));
    EXPECT_FALSE(bool(makeEditModePartTarget(scale.get(), 0)));
    EXPECT_TRUE(bool(makeEditModePartTarget(scale.get(), 1)));

    std::vector<KnobGui*> knobs(1, scale.get());
    std::vector<EditModePieEntry> entries;

    collectKnobEntries(buildEditModePieTree(knobs), &entries);
    ASSERT_EQ(1u, entries.size());
    EXPECT_EQ(1, entries[0].part);

    std::shared_ptr<ValueKnobEditModeTarget> target = std::make_shared<ValueKnobEditModeTarget>(scale);

    EXPECT_FALSE(target->pinEditModePart(0));
    EXPECT_TRUE(target->syncFoldState());
    EXPECT_EQ(1, target->getPinnedPart());
    EXPECT_EQ(1, target->getLockDimension());

    scaleKnob->setEnabled(0, true);
}

} // namespace
