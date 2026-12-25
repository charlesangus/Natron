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
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

/*
 * Effect.getContainerGroup() from Python. Python's assert raises, so a script that fails a check makes
 * interpretPythonScript() report the AssertionError with its message.
 */
class PyContainerGroupTest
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

    NodePtr createGroup(const NodeCollectionPtr& parent)
    {
        CreateNodeArgs args(PLUGINID_NATRON_GROUP, parent);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);

        return getApp()->createNode(args);
    }

    static NodeGroupPtr asGroup(const NodePtr& node)
    {
        return node ? std::dynamic_pointer_cast<NodeGroup>(node->getEffectInstance()) : NodeGroupPtr();
    }
};

TEST_F(PyContainerGroupTest, ARootNodeHasNoContainerGroup)
{
    NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR));
    ASSERT_TRUE(blur != nullptr);
    NodePtr group = createGroup(getApp()->getProject());
    ASSERT_TRUE(group != nullptr);

    std::string script;
    script += "assert " + py(blur) + ".getContainerGroup() is None\n";
    script += "assert " + py(group) + ".getContainerGroup() is None\n";
    run(script);
}

TEST_F(PyContainerGroupTest, ANodeInsideNestedGroupsReturnsItsOwnGroup)
{
    NodePtr outer = createGroup(getApp()->getProject());
    NodeGroupPtr outerGroup = asGroup(outer);
    ASSERT_TRUE(outerGroup != nullptr);
    NodePtr inner = createGroup(outerGroup);
    NodeGroupPtr innerGroup = asGroup(inner);
    ASSERT_TRUE(innerGroup != nullptr);

    CreateNodeArgs outerBlurArgs(PLUGINID_NATRON_BLUR, outerGroup);
    NodePtr outerBlur = getApp()->createNode(outerBlurArgs);
    CreateNodeArgs innerBlurArgs(PLUGINID_NATRON_BLUR, innerGroup);
    NodePtr innerBlur = getApp()->createNode(innerBlurArgs);
    ASSERT_TRUE(outerBlur && innerBlur);

    const std::string outerName = outer->getScriptName();
    const std::string innerName = inner->getScriptName();
    std::string script;
    script += "c = " + py(outerBlur) + ".getContainerGroup()\n";
    script += "assert c is not None, 'no container for the outer blur'\n";
    script += "assert c.getScriptName() == '" + outerName + "', c.getScriptName()\n";
    script += "assert c.getContainerGroup() is None\n";
    script += "assert '" + outerBlur->getScriptName() + "' in [e.getScriptName() for e in c.getChildren()]\n";
    script += "i = " + py(innerBlur) + ".getContainerGroup()\n";
    script += "assert i is not None, 'no container for the inner blur'\n";
    script += "assert i.getScriptName() == '" + innerName + "', i.getScriptName()\n";
    script += "o = i.getContainerGroup()\n";
    script += "assert o is not None and o.getScriptName() == '" + outerName + "'\n";
    script += "assert " + py(inner) + ".getContainerGroup().getScriptName() == '" + outerName + "'\n";
    run(script);
}
