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

#include <string>

#include <QThreadPool>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Project.h"
#include "Gui/SceneRenderRegionEdit.h"
#include "Gui/UndoHistory.h"

NATRON_NAMESPACE_USING

namespace {
using namespace SceneRenderRegionEdit;

Inputs
editableInputs()
{
    Inputs inputs;
    inputs.enabled = true;
    inputs.hasActivePrim = true;
    inputs.hasSettingsNodeUpstream = true;
    inputs.hasAuthoringNode = true;
    inputs.lookingThroughSettingsCamera = true;
    inputs.storm = false;

    return inputs;
}

class SceneRenderRegionEditTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        QThreadPool::globalInstance()->waitForDone();
    }

    NodePtr create(const char* pluginID)
    {
        CreateNodeArgs args(pluginID, _app->getProject());

        return _app->createNode(args);
    }

    static KnobDoublePtr dataWindowOf(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(kUSDRenderSettingsParamDataWindow));
    }

    AppInstancePtr _app;
};
} // namespace

TEST(SceneRenderRegionEditStateTest, EditsOnlyWhenEverythingIsThere)
{
    EXPECT_EQ(eStateEditable, state(editableInputs()));
    EXPECT_TRUE(isAvailable(editableInputs()));
    EXPECT_TRUE(isEditable(eStateEditable));
    EXPECT_TRUE(drawsRegion(eStateEditable));
    EXPECT_EQ(QString(), reason(editableInputs()));
}

TEST(SceneRenderRegionEditStateTest, OffHidesWhateverTheInputs)
{
    Inputs inputs = editableInputs();
    inputs.enabled = false;

    EXPECT_EQ(eStateHidden, state(inputs));
    EXPECT_FALSE(drawsRegion(eStateHidden));
    // The toggle can be turned on, so its availability ignores it.
    EXPECT_TRUE(isAvailable(inputs));
}

TEST(SceneRenderRegionEditStateTest, NoSettingsNodeDisablesTheTool)
{
    Inputs inputs = editableInputs();
    inputs.hasActivePrim = false;
    inputs.hasSettingsNodeUpstream = false;
    inputs.hasAuthoringNode = false;

    EXPECT_EQ(eStateNoSettingsNode, state(inputs));
    EXPECT_FALSE(isAvailable(inputs));
    EXPECT_FALSE(drawsRegion(state(inputs)));
    EXPECT_EQ(QString::fromUtf8("Add a USDRenderSettings node to set a render region"), reason(inputs));
}

TEST(SceneRenderRegionEditStateTest, AnInactiveSettingsNodeDisablesTheTool)
{
    Inputs inputs = editableInputs();
    inputs.hasActivePrim = false;
    inputs.hasAuthoringNode = false;

    EXPECT_EQ(eStateNoActiveSettings, state(inputs));
    EXPECT_FALSE(isAvailable(inputs));
    EXPECT_FALSE(reason(inputs).isEmpty());
}

TEST(SceneRenderRegionEditStateTest, AFileSourcedPrimIsShownReadOnly)
{
    Inputs inputs = editableInputs();
    inputs.hasSettingsNodeUpstream = false;
    inputs.hasAuthoringNode = false;

    EXPECT_EQ(eStateReadOnly, state(inputs));
    EXPECT_TRUE(drawsRegion(eStateReadOnly));
    EXPECT_FALSE(isEditable(eStateReadOnly));
    EXPECT_FALSE(reason(inputs).isEmpty());
}

TEST(SceneRenderRegionEditStateTest, NotLookingThroughTheSettingsCameraDrawsNothing)
{
    Inputs inputs = editableInputs();
    inputs.lookingThroughSettingsCamera = false;

    EXPECT_EQ(eStateNotLookingThrough, state(inputs));
    EXPECT_FALSE(isAvailable(inputs));
    EXPECT_FALSE(drawsRegion(eStateNotLookingThrough));
    EXPECT_FALSE(reason(inputs).isEmpty());
}

TEST(SceneRenderRegionEditStateTest, StormDrawsTheRegionInert)
{
    Inputs inputs = editableInputs();
    inputs.storm = true;

    EXPECT_EQ(eStateStorm, state(inputs));
    EXPECT_FALSE(isAvailable(inputs));
    EXPECT_TRUE(drawsRegion(eStateStorm));
    EXPECT_FALSE(isEditable(eStateStorm));
    EXPECT_FALSE(reason(inputs).isEmpty());
}

TEST_F(SceneRenderRegionEditTest, FindsTheSettingsNodeAuthoringThePrim)
{
    NodePtr settings = create(PLUGINID_NATRON_USDRENDERSETTINGS);
    NodePtr dot = create(PLUGINID_NATRON_DOT);
    ASSERT_TRUE(bool(settings) && bool(dot));
    ASSERT_TRUE(dot->connectInput(settings, 0));

    EXPECT_EQ(settings, findSettingsNode(dot, kUSDRenderSettingsDefaultPrimPath));
    EXPECT_EQ(NodePtr(), findSettingsNode(dot, "/Render/elsewhere"));
    EXPECT_EQ(NodePtr(), findSettingsNode(dot, std::string()));
    EXPECT_TRUE(hasSettingsNodeUpstream(dot));
}

TEST_F(SceneRenderRegionEditTest, NoSettingsNodeUpstreamFindsNone)
{
    NodePtr dot = create(PLUGINID_NATRON_DOT);
    ASSERT_TRUE(bool(dot));

    EXPECT_EQ(NodePtr(), findSettingsNode(dot, kUSDRenderSettingsDefaultPrimPath));
    EXPECT_FALSE(hasSettingsNodeUpstream(dot));
    SceneRenderRegion::Rect region;
    EXPECT_FALSE(readDataWindow(dot, &region));
    EXPECT_FALSE(writeDataWindow(dot, { 0.1, 0.1, 0.9, 0.9 }, nullptr));
}

TEST_F(SceneRenderRegionEditTest, ADragWritesTheDataWindowOnceAndUndoRestoresIt)
{
    NodePtr settings = create(PLUGINID_NATRON_USDRENDERSETTINGS);
    ASSERT_TRUE(bool(settings));
    KnobDoublePtr knob = dataWindowOf(settings);
    ASSERT_TRUE(bool(knob));
    UndoHistory history;

    SceneRenderRegion::Rect before;
    ASSERT_TRUE(readDataWindow(settings, &before));
    EXPECT_DOUBLE_EQ(0., before.xmin);
    EXPECT_DOUBLE_EQ(0., before.ymin);
    EXPECT_DOUBLE_EQ(1., before.xmax);
    EXPECT_DOUBLE_EQ(1., before.ymax);

    ASSERT_TRUE(writeDataWindow(settings, { 0.25, 0.125, 0.75, 0.5 }, &history));
    EXPECT_EQ(1, history.count());
    EXPECT_DOUBLE_EQ(0.25, knob->getValue(0));
    EXPECT_DOUBLE_EQ(0.125, knob->getValue(1));
    EXPECT_DOUBLE_EQ(0.75, knob->getValue(2));
    EXPECT_DOUBLE_EQ(0.5, knob->getValue(3));

    // Writing what the knob holds records nothing.
    EXPECT_FALSE(writeDataWindow(settings, { 0.25, 0.125, 0.75, 0.5 }, &history));
    EXPECT_EQ(1, history.count());

    ASSERT_TRUE(history.canUndo());
    history.undo();
    EXPECT_DOUBLE_EQ(0., knob->getValue(0));
    EXPECT_DOUBLE_EQ(0., knob->getValue(1));
    EXPECT_DOUBLE_EQ(1., knob->getValue(2));
    EXPECT_DOUBLE_EQ(1., knob->getValue(3));

    ASSERT_TRUE(history.canRedo());
    history.redo();
    EXPECT_DOUBLE_EQ(0.25, knob->getValue(0));
    EXPECT_DOUBLE_EQ(0.5, knob->getValue(3));
}
