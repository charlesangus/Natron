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

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

/*
 * Python handles to nodes and parameters are weak: once the project is reset, every call through a
 * stale handle must raise RuntimeError instead of crashing. Python's assert raises, so a script that
 * fails a check makes interpretPythonScript() report the AssertionError with its message.
 */
class PyStaleHandlesTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    std::string py(const NodePtr& node) const
    {
        return getApp()->getAppIDString() + "." + node->getFullyQualifiedName();
    }

    void run(const std::string& script)
    {
        std::string error, output;

        EXPECT_TRUE(interpretPythonScript(script, &error, &output)) << script << "\n"
                                                                    << error;
    }

    // Binds Python handles n (the Blur effect) and p (its size parameter), then resets the project
    // so that both outlive their node.
    void makeStaleHandles()
    {
        NodeWPtr weakNode;
        {
            NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR));
            ASSERT_TRUE(blur != nullptr);
            weakNode = blur;
            run("n = " + py(blur) + "\n"
                                    "p = n.getParam('size')\n"
                                    "assert p is not None\n"
                                    "assert n.getScriptName()\n"
                                    "def raisesNoLongerExists(call):\n"
                                    "    try:\n"
                                    "        call()\n"
                                    "    except RuntimeError as e:\n"
                                    "        assert 'no longer exists' in str(e), str(e)\n"
                                    "        return True\n"
                                    "    return False\n");
        }
        getApp()->getProject()->reset(false, true);
        EXPECT_TRUE(weakNode.expired());
    }
};

TEST_F(PyStaleHandlesTest, StaleEffectRaises)
{
    makeStaleHandles();
    run("assert raisesNoLongerExists(lambda: n.getScriptName()), 'getScriptName'\n"
        "assert raisesNoLongerExists(lambda: n.getLabel()), 'getLabel'\n"
        "assert raisesNoLongerExists(lambda: n.getParam('size')), 'getParam'\n"
        "assert raisesNoLongerExists(lambda: n.getParams()), 'getParams'\n"
        "assert raisesNoLongerExists(lambda: n.getInput(0)), 'getInput'\n"
        "assert raisesNoLongerExists(lambda: n.getContainerGroup()), 'getContainerGroup'\n"
        "assert raisesNoLongerExists(lambda: n.getPosition()), 'getPosition'\n"
        "assert raisesNoLongerExists(lambda: n.getPluginID()), 'getPluginID'\n"
        "assert raisesNoLongerExists(lambda: n.createIntParam('stale', 'Stale')), 'createIntParam'\n"
        "assert raisesNoLongerExists(lambda: n.destroy()), 'destroy'\n");
}

TEST_F(PyStaleHandlesTest, StaleParamRaises)
{
    makeStaleHandles();
    run("assert raisesNoLongerExists(lambda: p.getValue(0)), 'getValue'\n"
        "assert raisesNoLongerExists(lambda: p.setValue(1.0, 0)), 'setValue'\n"
        "assert raisesNoLongerExists(lambda: p.getScriptName()), 'Param.getScriptName'\n"
        "assert raisesNoLongerExists(lambda: p.getParent()), 'getParent'\n"
        "assert raisesNoLongerExists(lambda: p.getKeyTime(0, 0)), 'getKeyTime'\n");
}

TEST_F(PyStaleHandlesTest, StaleParamArgumentRaises)
{
    makeStaleHandles();
    NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR));
    ASSERT_TRUE(blur != nullptr);
    run("live = " + py(blur) + "\n"
                               "liveSize = live.getParam('size')\n"
                               "assert raisesNoLongerExists(lambda: liveSize.copy(p)), 'copy'\n"
                               "assert not liveSize.copy(None), 'copy(None)'\n"
                               "assert raisesNoLongerExists(lambda: live.removeParam(p)), 'removeParam'\n"
                               "assert raisesNoLongerExists(lambda: live.changeParamType(p, 'Int')), 'changeParamType'\n"
                               "assert raisesNoLongerExists(lambda: live.addRFVKnob(p)), 'addRFVKnob'\n"
                               "assert live.getParam('size') is not None\n");
}

TEST_F(PyStaleHandlesTest, StaleGroupRaises)
{
    NodeWPtr weakGroup;
    {
        NodePtr group = createNode(QString::fromUtf8(PLUGINID_NATRON_GROUP));
        ASSERT_TRUE(group != nullptr);
        weakGroup = group;
        run("g = " + py(group) + "\n"
                                 "assert g.getChildren() is not None\n");
    }
    makeStaleHandles();
    EXPECT_TRUE(weakGroup.expired());
    const std::string app = getApp()->getAppIDString();
    run("assert raisesNoLongerExists(lambda: g.getChildren()), 'getChildren'\n"
        "assert raisesNoLongerExists(lambda: g.getNode('Blur1')), 'getNode'\n"
        "assert raisesNoLongerExists(lambda: "
        + app + ".createNode('" PLUGINID_NATRON_BLUR "', -1, g)), 'createNode'\n"
                "assert raisesNoLongerExists(lambda: "
        + app + ".createReader('stale.exr', g)), 'createReader'\n"
                "assert raisesNoLongerExists(lambda: "
        + app + ".createWriter('stale.exr', g)), 'createWriter'\n"
                "assert "
        + app + ".createNode('" PLUGINID_NATRON_BLUR "') is not None\n");
}
