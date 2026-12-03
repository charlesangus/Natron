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

#include <list>
#include <set>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING
NATRON_PYTHON_NAMESPACE_USING

namespace {

const char* const kGradePluginID = "Grade";

NodePtr
createNamedNode(const AppInstancePtr& app,
                const char* pluginID,
                const std::string& name)
{
    CreateNodeArgs args(pluginID, app->getProject());

    args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);

    return app->createNode(args);
}

KnobDoubleBasePtr
doubleKnob(const NodePtr& node,
           const char* name)
{
    return std::dynamic_pointer_cast<KnobDoubleBase>(node->getKnobByName(name));
}

NodePtr
createWithMix(const AppInstancePtr& app,
              const std::string& name,
              double mix)
{
    NodePtr node = createNamedNode(app, kGradePluginID, name);
    if (node) {
        doubleKnob(node, "mix")->setValue(mix, ViewSpec::all(), 0);
    }

    return node;
}

double
readAt(const KnobDoubleBasePtr& knob,
       double time)
{
    return knob->getValueAtTime(time, 0, ViewSpec::current(), false);
}

bool
dependsOn(const KnobIPtr& knob,
          const KnobIPtr& source)
{
    std::list<std::pair<KnobIWPtr, int>> dependencies;
    knob->getExpressionDependencies(0, dependencies);
    for (const std::pair<KnobIWPtr, int>& dependency : dependencies) {
        if (dependency.first.lock() == source) {
            return true;
        }
    }

    return false;
}

} // namespace

class KnobExpressionSiblingsTest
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

    void run(const std::string& script)
    {
        std::string error, output;

        EXPECT_TRUE(interpretPythonScript(script, &error, &output)) << script << "\n"
                                                                    << error;
    }
};

TEST_F(KnobExpressionSiblingsTest, BareSiblingReferenceEvaluates)
{
    NodePtr target = createWithMix(getApp(), "Target", 0.25);
    NodePtr reader = createNamedNode(getApp(), kGradePluginID, "Reader");
    ASSERT_TRUE(target != nullptr);
    ASSERT_TRUE(reader != nullptr);
    KnobDoubleBasePtr offset = doubleKnob(reader, "offset");
    ASSERT_TRUE(offset != nullptr);

    ASSERT_NO_THROW(offset->setExpression(0, "Target.mix.get() * 2", false, true));
    EXPECT_TRUE(offset->isExpressionValid(0, 0));
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 1.));

    doubleKnob(target, "mix")->setValue(0.75, ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(1.5, readAt(offset, 2.));
}

TEST_F(KnobExpressionSiblingsTest, RenamedSiblingOldNameFailsAsBeforeAndNewNameWorks)
{
    NodePtr reader = createNamedNode(getApp(), kGradePluginID, "Reader");
    ASSERT_TRUE(reader != nullptr);
    KnobDoubleBasePtr offset = doubleKnob(reader, "offset");
    ASSERT_TRUE(offset != nullptr);

    // The error of a name that never was a sibling, the one a name given up must raise.
    std::string neverDefined;
    ASSERT_NO_THROW(offset->setExpression(0, "Target.mix.get() * 2", false, false));
    ASSERT_FALSE(offset->isExpressionValid(0, &neverDefined));
    EXPECT_NE(std::string::npos, neverDefined.find("Target")) << neverDefined;
    offset->clearExpression(0, true);

    NodePtr target = createWithMix(getApp(), "Target", 0.25);
    ASSERT_TRUE(target != nullptr);
    ASSERT_NO_THROW(offset->setExpression(0, "Target.mix.get() * 2", false, true));
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 1.));

    ASSERT_NO_THROW(target->setScriptName("Moved"));
    ASSERT_EQ(std::string("Moved"), target->getScriptName_mt_safe());
    EXPECT_EQ(std::string("Moved.mix.get() * 2"), offset->getExpression(0));
    EXPECT_TRUE(offset->isExpressionValid(0, 0));
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 2.));

    ASSERT_NO_THROW(offset->setExpression(0, "Target.mix.get() * 2", false, false));
    std::string givenUp;
    EXPECT_FALSE(offset->isExpressionValid(0, &givenUp));
    EXPECT_EQ(neverDefined, givenUp);

    ASSERT_NO_THROW(offset->setExpression(0, "Moved.mix.get() + 1", false, true));
    EXPECT_TRUE(offset->isExpressionValid(0, 0));
    EXPECT_DOUBLE_EQ(1.25, readAt(offset, 3.));
}

TEST_F(KnobExpressionSiblingsTest, UnreferencedSiblingDeletedOrRenamedLeavesTheExpressionValid)
{
    NodePtr target = createWithMix(getApp(), "Target", 0.25);
    NodePtr deactivated = createNamedNode(getApp(), kGradePluginID, "Deactivated");
    NodePtr destroyed = createNamedNode(getApp(), kGradePluginID, "Destroyed");
    NodePtr renamed = createNamedNode(getApp(), kGradePluginID, "Renamed");
    NodePtr reader = createNamedNode(getApp(), kGradePluginID, "Reader");
    ASSERT_TRUE(target && deactivated && destroyed && renamed && reader);
    KnobDoubleBasePtr offset = doubleKnob(reader, "offset");
    ASSERT_TRUE(offset != nullptr);
    ASSERT_NO_THROW(offset->setExpression(0, "Target.mix.get() * 2", false, true));
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 1.));

    deactivated->deactivate();
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 2.));
    EXPECT_TRUE(offset->isExpressionValid(0, 0));

    destroyed->destroyNode(true, false);
    destroyed.reset();
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 3.));
    EXPECT_TRUE(offset->isExpressionValid(0, 0));

    ASSERT_NO_THROW(renamed->setScriptName("RenamedAgain"));
    EXPECT_DOUBLE_EQ(0.5, readAt(offset, 4.));
    std::string error;
    EXPECT_TRUE(offset->isExpressionValid(0, &error)) << error;
    EXPECT_EQ(std::string("Target.mix.get() * 2"), offset->getExpression(0));
}

TEST_F(KnobExpressionSiblingsTest, HelperDefinedInMainIsVisible)
{
    NodePtr target = createWithMix(getApp(), "Target", 0.25);
    NodePtr reader = createNamedNode(getApp(), kGradePluginID, "Reader");
    ASSERT_TRUE(target != nullptr);
    ASSERT_TRUE(reader != nullptr);
    KnobDoubleBasePtr offset = doubleKnob(reader, "offset");
    ASSERT_TRUE(offset != nullptr);

    run("def m263_triple(x):\n"
        "    return x * 3\n");
    ASSERT_NO_THROW(offset->setExpression(0, "m263_triple(2) + Target.mix.get()", false, true));
    EXPECT_DOUBLE_EQ(6.25, readAt(offset, 1.));
    EXPECT_TRUE(dependsOn(offset, target->getKnobByName("mix")));
}

// The parameters an expression reads are its dependencies, and a node it names only in a string or
// a comment is none.
TEST_F(KnobExpressionSiblingsTest, ListenersAreTheParametersTheCodeReads)
{
    NodePtr target = createWithMix(getApp(), "Target", 0.25);
    NodePtr other = createWithMix(getApp(), "Other", 0.5);
    NodePtr reader = createNamedNode(getApp(), kGradePluginID, "Reader");
    ASSERT_TRUE(target && other && reader);
    KnobDoubleBasePtr offset = doubleKnob(reader, "offset");
    ASSERT_TRUE(offset != nullptr);
    const KnobIPtr targetMix = target->getKnobByName("mix");
    const KnobIPtr otherMix = other->getKnobByName("mix");
    ASSERT_TRUE(targetMix != nullptr);
    ASSERT_TRUE(otherMix != nullptr);

    ASSERT_NO_THROW(offset->setExpression(0, "Target.mix.get() + 0 * len('Other')  # Other", false, true));
    EXPECT_DOUBLE_EQ(0.25, readAt(offset, 1.));
    EXPECT_TRUE(dependsOn(offset, targetMix));
    EXPECT_FALSE(dependsOn(offset, otherMix));
    std::set<NodePtr> nodes;
    reader->getEffectInstance()->getAllExpressionDependenciesRecursive(nodes);
    EXPECT_EQ(1u, nodes.count(target));
    EXPECT_EQ(0u, nodes.count(other));

    ASSERT_NO_THROW(offset->setExpression(0, "Target.mix.get() + Other.mix.get()", false, true));
    EXPECT_DOUBLE_EQ(0.75, readAt(offset, 2.));
    EXPECT_TRUE(dependsOn(offset, targetMix));
    EXPECT_TRUE(dependsOn(offset, otherMix));

    doubleKnob(other, "mix")->setValue(1., ViewSpec::all(), 0);
    EXPECT_DOUBLE_EQ(1.25, readAt(offset, 3.));
}

// Only the sibling the expression names in code becomes a local of its function; a name in a
// string or a comment does not.
TEST_F(KnobExpressionSiblingsTest, OneOfAThousandSiblingsIsDeclared)
{
    const AppInstancePtr app = getApp();
    NodePtr target;
    NodePtr reader;
    {
        const NodeCollection::NamingBatch namingBatch(app->getProject());
        target = createWithMix(app, "Target", 0.25);
        ASSERT_TRUE(target != nullptr);
        for (int i = 0; i < 999; ++i) {
            ASSERT_TRUE(createNamedNode(app, PLUGINID_NATRON_DOT, "Sib" + std::to_string(i)) != nullptr);
        }
        reader = createNamedNode(app, kGradePluginID, "Reader");
        ASSERT_TRUE(reader != nullptr);
    }
    ASSERT_EQ(std::string("Target"), target->getScriptName_mt_safe());
    ASSERT_EQ(std::string("Reader"), reader->getScriptName_mt_safe());
    KnobDoubleBasePtr offset = doubleKnob(reader, "offset");
    ASSERT_TRUE(offset != nullptr);

    ASSERT_NO_THROW(offset->setExpression(0, "Target.mix.get() + 0 * len('Sib1')  # Sib2", false, true));
    EXPECT_DOUBLE_EQ(0.25, readAt(offset, 1.));

    const std::string function = app->getAppIDString() + "." + reader->getFullyQualifiedName() + ".offset.expression0";
    run("m263_declared = [v for v in " + function + ".__code__.co_varnames if v == 'Target' or v.startswith('Sib')]\n"
                                                    "assert m263_declared == ['Target'], m263_declared\n");
}
