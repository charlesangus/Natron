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
#include "Engine/KnobTypes.h"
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
