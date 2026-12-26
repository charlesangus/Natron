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
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"

NATRON_NAMESPACE_USING

namespace {

class ConstantOverride
    : public KnobValueOverride {
public:
    explicit ConstantOverride(double value)
        : _value(value)
    {
    }

    virtual bool valueAt(double /*time*/,
                         double* out) const OVERRIDE FINAL
    {
        *out = _value;

        return true;
    }

    virtual void appendContentHash(ContentHasher& h) const OVERRIDE FINAL
    {
        h.appendDouble(_value);
    }

private:
    double _value;
};

class CurveNetDrivenPython
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
        driver = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
        ASSERT_TRUE(grade != nullptr);
        ASSERT_TRUE(driver != nullptr);
        multiply = std::dynamic_pointer_cast<KnobColor>(grade->getKnobByName(kGradeParamMultiply));
        ASSERT_TRUE(multiply != nullptr);
        multiply->setValue(0.5, ViewSpec::all(), 0);
        ASSERT_TRUE(multiply->setValueOverride(0, std::make_shared<const ConstantOverride>(3.)));
        CurveNetKnobDrivers* drivers = getApp()->getCurveNetKnobDrivers();
        ASSERT_TRUE(drivers != nullptr);
        drivers->setDriven(driver, { { multiply, 0 } });
    }

    virtual void TearDown() OVERRIDE
    {
        if (multiply) {
            multiply->setValueOverride(0, KnobValueOverridePtr());
        }
        multiply.reset();
        grade.reset();
        driver.reset();
        BaseTest::TearDown();
    }

    std::string param() const
    {
        return getApp()->getAppIDString() + ".getNode(\"" + grade->getScriptName() + "\").getParam(\"" + kGradeParamMultiply + "\")";
    }

    bool run(const std::string& script,
             std::string* error)
    {
        std::string output;

        return NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, error, &output);
    }

    NodePtr grade;
    NodePtr driver;
    KnobColorPtr multiply;
};
} // anonymous namespace

TEST_F(CurveNetDrivenPython, SetValueRaises)
{
    const std::vector<std::string> edits = {
        param() + ".setValue(0.9, 0)\n",
        param() + ".setValueAtTime(0.9, 4, 0)\n",
        param() + ".set(0.9, 0.9, 0.9, 0.9)\n",
        param() + ".setExpression(\"0.25\", False, 0)\n",
        param() + ".removeAnimation(0)\n",
    };
    for (const std::string& edit : edits) {
        std::string error;
        EXPECT_FALSE(run(edit, &error)) << edit;
        EXPECT_NE(std::string::npos, error.find("RuntimeError")) << edit << error;
        EXPECT_NE(std::string::npos, error.find("is driven by " + driver->getFullyQualifiedName())) << edit << error;
    }

    // Nothing reached the knob.
    EXPECT_TRUE(multiply->getExpression(0).empty());
    EXPECT_EQ(0, multiply->getKeyFramesCount(ViewIdx(0), 0));
    EXPECT_DOUBLE_EQ(1., multiply->getValue(1));

    // An undriven dimension still takes the edit.
    std::string error;
    EXPECT_TRUE(run(param() + ".setValue(0.25, 1)\n", &error)) << error;
    EXPECT_DOUBLE_EQ(0.25, multiply->getValue(1));

    ASSERT_TRUE(multiply->setValueOverride(0, KnobValueOverridePtr()));
    EXPECT_DOUBLE_EQ(0.5, multiply->getValue(0));
}

TEST_F(CurveNetDrivenPython, GetValueReturnsDriven)
{
    const std::string script = "_drivenValue = " + param() + ".getValue(0)\n"
                                                             "if abs(_drivenValue - 3.0) > 1e-9:\n"
                                                             "    raise ValueError(str(_drivenValue))\n"
                                                             "_drivenValue = "
        + param() + ".getValueAtTime(7, 0)\n"
                    "if abs(_drivenValue - 3.0) > 1e-9:\n"
                    "    raise ValueError(str(_drivenValue))\n"
                    "del _drivenValue\n";
    std::string error;
    EXPECT_TRUE(run(script, &error)) << error;
}

TEST_F(CurveNetDrivenPython, GetCurveDriverNamesNode)
{
    const std::string script = "if " + param() + ".getCurveDriver(0) != \"" + driver->getFullyQualifiedName() + "\":\n"
                                                                                                                "    raise ValueError(str("
        + param() + ".getCurveDriver(0)))\n"
                    "if "
        + param() + ".getCurveDriver() != \"" + driver->getFullyQualifiedName() + "\":\n"
                                                                                  "    raise ValueError(\"default dimension\")\n"
                                                                                  "if "
        + param() + ".getCurveDriver(1) is not None:\n"
                    "    raise ValueError(\"undriven dimension\")\n";
    std::string error;
    EXPECT_TRUE(run(script, &error)) << error;

    getApp()->getCurveNetKnobDrivers()->setDriven(driver, {});
    EXPECT_TRUE(run("if " + param() + ".getCurveDriver(0) is not None:\n    raise ValueError(\"dropped\")\n", &error)) << error;
}
