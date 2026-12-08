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

#include <string>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CLArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Project.h"
#include "Engine/UserKnobEdit.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

class ProjectUserParamsPythonTest
    : public BaseTest {
protected:
    bool run(const std::string& script,
             std::string* error)
    {
        std::string output;

        return interpretPythonScript(script, error, &output);
    }

    std::string app() const
    {
        return getApp()->getAppIDString();
    }

    KnobIntPtr projectInt(const std::string& name)
    {
        return std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName(name));
    }

    void expectValueError(const std::string& script)
    {
        std::string error;
        EXPECT_FALSE(run(script, &error)) << script;
        EXPECT_NE(std::string::npos, error.find("ValueError")) << script << ": " << error;
    }
};

TEST_F(ProjectUserParamsPythonTest, DeclaresAUserParamAsAnAppAttribute)
{
    const std::string a = app();
    std::string error;

    ASSERT_TRUE(run(a + ".createIntParam('shotNumber', 'Shot Number')\n" + a + ".shotNumber.set(12)\n", &error)) << error;

    KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(getApp()->getProject()->getKnobByName("shotNumber"));
    ASSERT_TRUE(bool(knob));
    EXPECT_TRUE(knob->isUserKnob());
    EXPECT_EQ(12, knob->getValue());
}

TEST_F(ProjectUserParamsPythonTest, RemovingAParamDropsTheAttribute)
{
    const std::string a = app();
    std::string error;

    ASSERT_TRUE(run("p = " + a + ".createIntParam('shotNumber', 'Shot Number')\n"
                                 "assert "
                        + a + ".shotNumber.getScriptName() == 'shotNumber'\n"
                        + a + ".removeParam(p)\n"
                              "assert not hasattr("
                        + a + ", 'shotNumber')\n",
                    &error))
        << error;

    EXPECT_FALSE(bool(getApp()->getProject()->getKnobByName("shotNumber")));
}

TEST_F(ProjectUserParamsPythonTest, RefusesANameThatClashes)
{
    const std::string a = app();

    expectValueError(a + ".createIntParam('getNode', 'Get Node')\n");
    expectValueError(a + ".createIntParam('afterProjectLoad', 'After Load')\n");
    expectValueError(a + ".createIntParam('class', 'Class')\n");
    expectValueError(a + ".createPageParam('getNode', 'Get Node')\n");

    ProjectPtr project = getApp()->getProject();
    EXPECT_FALSE(bool(std::dynamic_pointer_cast<KnobInt>(project->getKnobByName("getNode"))));
    EXPECT_FALSE(bool(project->getKnobByName("class")));
}

TEST_F(ProjectUserParamsPythonTest, RefusesAClashingNameInTheUserKnobEditor)
{
    UserKnobSpec spec;
    spec.typeName = KnobInt::typeNameStatic();
    spec.dimension = 1;
    spec.name = "getNode";
    spec.label = "Get Node";
    std::string error;

    EXPECT_FALSE(bool(createUserKnob(getApp()->getProject().get(), spec, &error)));
    EXPECT_FALSE(error.empty());
}

TEST_F(ProjectUserParamsPythonTest, RootNamesTheApp)
{
    const std::string a = app();
    std::string error;

    ASSERT_TRUE(run("assert root is " + a + "\n", &error)) << error;
}

TEST_F(ProjectUserParamsPythonTest, AnotherAppLeavesRootOnApp)
{
    const AppInstancePtr original = getApp();
    std::string error;
    ASSERT_TRUE(run("rootBefore = root\n", &error)) << error;

    CLArgs args;
    AppInstancePtr other = appPTR->newBackgroundInstance(args, true);
    ASSERT_TRUE(bool(other));
    appPTR->setAsTopLevelInstance(original->getAppID());
    const std::string otherID = "app" + std::to_string(other->getAppID() + 1);

    const bool ok = run("assert root is rootBefore\nassert root is app\nassert root is not " + otherID + "\n", &error);

    appPTR->quitNow(other);
    other.reset();
    appPTR->setAsTopLevelInstance(original->getAppID());
    EXPECT_TRUE(ok) << error;
}

TEST_F(ProjectUserParamsPythonTest, ANodeNamedRootLeavesRootOnTheProject)
{
    const std::string a = app();
    std::string error;
    ASSERT_TRUE(run(a + ".createIntParam('shotNumber', 'Shot Number')\n" + a + ".shotNumber.set(4)\n", &error)) << error;

    NodePtr named = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    ASSERT_TRUE(named && reader);
    ASSERT_NO_THROW(named->setScriptName("root"));
    ASSERT_EQ(std::string("root"), named->getScriptName());
    KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(reader->getKnobByName(kBlurParamSize));
    ASSERT_TRUE(bool(size));

    ASSERT_NO_THROW(size->setExpression(0, "root.shotNumber.get() * 2", false, true));
    EXPECT_EQ(8., size->getValue(0));
}

TEST_F(ProjectUserParamsPythonTest, ATopLevelNodeCannotTakeAProjectParamName)
{
    const std::string a = app();
    std::string error;
    ASSERT_TRUE(run(a + ".createIntParam('shotNumber', 'Shot Number')\n" + a + ".createIntParam('Blur1', 'Blur 1')\n", &error)) << error;

    NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    ASSERT_TRUE(bool(blur));
    EXPECT_NE(std::string("Blur1"), blur->getScriptName());
    EXPECT_THROW(blur->setScriptName("shotNumber"), std::runtime_error);
    EXPECT_NE(std::string("shotNumber"), blur->getScriptName());

    ASSERT_TRUE(run("import NatronEngine\n"
                    "assert isinstance("
                        + a + ".shotNumber, NatronEngine.IntParam)\n"
                              "assert isinstance("
                        + a + ".Blur1, NatronEngine.IntParam)\n",
                    &error))
        << error;
}

TEST_F(ProjectUserParamsPythonTest, ABlurSizeReadsProjectParamsThroughRootAndFollowsTheirEdits)
{
    const std::string a = app();
    std::string error;
    ASSERT_TRUE(run(a + ".createIntParam('shotNumber', 'Shot Number')\n" + a + ".shotNumber.set(3)\n", &error)) << error;
    KnobIntPtr shotNumber = projectInt("shotNumber");
    KnobIntPtr frameRange = projectInt("frameRange");
    ASSERT_TRUE(bool(shotNumber));
    ASSERT_TRUE(bool(frameRange));

    NodePtr first = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    ASSERT_TRUE(first && second);
    KnobDoublePtr firstSize = std::dynamic_pointer_cast<KnobDouble>(first->getKnobByName(kBlurParamSize));
    KnobDoublePtr secondSize = std::dynamic_pointer_cast<KnobDouble>(second->getKnobByName(kBlurParamSize));
    ASSERT_TRUE(firstSize && secondSize);

    const int firstFrame = frameRange->getValue(0);
    ASSERT_NO_THROW(firstSize->setExpression(0, "root.frameRange.get()[0]", false, true));
    ASSERT_NO_THROW(secondSize->setExpression(0, "root.shotNumber.get() * 2", false, true));
    EXPECT_EQ(double(firstFrame), firstSize->getValue(0));
    EXPECT_EQ(6., secondSize->getValue(0));

    const U64 firstBefore = first->getHashValue();

    frameRange->setValue(firstFrame + 10, ViewSpec::all(), 0);
    EXPECT_EQ(double(firstFrame + 10), firstSize->getValue(0));
    EXPECT_NE(firstBefore, first->getHashValue());
    // Every node with an expression folds the frame range into its hash, as an expression may
    // read it, so only the value of the other Blur is left unchanged.
    EXPECT_EQ(6., secondSize->getValue(0));

    const U64 secondBefore = second->getHashValue();
    shotNumber->setValue(8);
    EXPECT_EQ(16., secondSize->getValue(0));
    EXPECT_NE(secondBefore, second->getHashValue());
}

TEST_F(ProjectUserParamsPythonTest, AProjectParamExpressionTracksTheParamsItReads)
{
    const std::string a = app();
    std::string error;
    ASSERT_TRUE(run(a + ".createIntParam('shotNumber', 'Shot Number')\n" + a + ".shotNumber.set(3)\n" + a + ".createIntParam('nextShot', 'Next Shot')\n", &error)) << error;
    KnobIntPtr shotNumber = projectInt("shotNumber");
    KnobIntPtr nextShot = projectInt("nextShot");
    ASSERT_TRUE(shotNumber && nextShot);

    ASSERT_NO_THROW(nextShot->setExpression(0, "root.shotNumber.get() + 1", false, true));
    EXPECT_EQ(4, nextShot->getValue(0));

    KnobI::ListenerDimsMap listeners;
    shotNumber->getListeners(listeners);
    EXPECT_TRUE(listeners.find(nextShot) != listeners.end());

    shotNumber->setValue(10);
    EXPECT_EQ(11, nextShot->getValue(0));
}

TEST_F(ProjectUserParamsPythonTest, ProjectParamsReadingEachOtherTerminate)
{
    const std::string a = app();
    std::string error;
    ASSERT_TRUE(run(a + ".createIntParam('cycleA', 'Cycle A')\n" + a + ".createIntParam('cycleB', 'Cycle B')\n", &error)) << error;
    KnobIntPtr cycleA = projectInt("cycleA");
    KnobIntPtr cycleB = projectInt("cycleB");
    ASSERT_TRUE(cycleA && cycleB);

    ASSERT_NO_THROW(cycleA->setExpression(0, "root.cycleB.get() + 1", false, false));
    ASSERT_NO_THROW(cycleB->setExpression(0, "root.cycleA.get() + 1", false, false));

    KnobI::ListenerDimsMap listenersOfA;
    KnobI::ListenerDimsMap listenersOfB;
    cycleA->getListeners(listenersOfA);
    cycleB->getListeners(listenersOfB);
    EXPECT_TRUE(listenersOfA.find(cycleB) != listenersOfA.end());
    EXPECT_TRUE(listenersOfB.find(cycleA) != listenersOfB.end());

    cycleA->getValue(0);
    cycleB->getValue(0);
    cycleA->setValue(5);
    cycleB->getValue(0);
}

TEST_F(ProjectUserParamsPythonTest, AProjectParamReadingItselfThroughRootTerminates)
{
    const std::string a = app();
    std::string error;
    ASSERT_TRUE(run(a + ".createIntParam('selfRead', 'Self Read')\n", &error)) << error;
    KnobIntPtr selfRead = projectInt("selfRead");
    ASSERT_TRUE(bool(selfRead));

    ASSERT_NO_THROW(selfRead->setExpression(0, "root.selfRead.get() + 1", false, false));
    selfRead->getValue(0);
}

TEST_F(ProjectUserParamsPythonTest, RenamingAParamRewritesRootReferencesOnly)
{
    const std::string a = app();
    std::string error;
    ASSERT_TRUE(run(a + ".createIntParam('shotNumber', 'Shot Number')\n" + a + ".shotNumber.set(3)\n", &error)) << error;
    KnobIntPtr shotNumber = projectInt("shotNumber");
    ASSERT_TRUE(bool(shotNumber));

    NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    ASSERT_TRUE(bool(blur));
    KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(blur->getKnobByName(kBlurParamSize));
    ASSERT_TRUE(bool(size));
    ASSERT_NO_THROW(size->setExpression(0, "shotNumberOffset = 2\nret = root.shotNumber.get() + shotNumberOffset", true, true));
    EXPECT_EQ(5., size->getValue(0));

    KnobI::ListenerDimsMap listeners;
    shotNumber->getListeners(listeners);
    ASSERT_TRUE(listeners.find(size) != listeners.end());

    UserKnobSpec spec = specFromKnob(shotNumber);
    spec.name = "shot";
    ASSERT_TRUE(applySpec(getApp()->getProject().get(), shotNumber, spec, &error)) << error;

    EXPECT_EQ("shotNumberOffset = 2\nret = root.shot.get() + shotNumberOffset", size->getExpression(0));
    EXPECT_EQ(5., size->getValue(0));

    projectInt("shot")->setValue(10);
    EXPECT_EQ(12., size->getValue(0));
}
