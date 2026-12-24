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

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {

class GeoDisplayFlagsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    NodePtr createPrimitive()
    {
        return createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
    }

    NodePtr createPrimitiveIn(const NodeCollectionPtr& collection)
    {
        CreateNodeArgs args(PLUGINID_NATRON_GEOPRIMITIVE, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return getApp()->createNode(args);
    }

    NodeCollectionPtr createGroup(NodePtr* groupNode)
    {
        CreateNodeArgs args(PLUGINID_NATRON_GROUP, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        *groupNode = getApp()->createNode(args);

        return *groupNode ? std::dynamic_pointer_cast<NodeCollection>((*groupNode)->getEffectInstance()) : NodeCollectionPtr();
    }

    static KnobBoolPtr flagKnob(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kTemplateDisplayKnobName));
    }
};

} // namespace

TEST_F(GeoDisplayFlagsTest, KnobExistsOnGeometryOnly)
{
    NodePtr primitive = createPrimitive();
    NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR));
    ASSERT_TRUE(bool(primitive));
    ASSERT_TRUE(bool(blur));

    KnobBoolPtr knob = flagKnob(primitive);
    ASSERT_TRUE(knob != nullptr);
    EXPECT_EQ("Template Display", knob->getLabel());
    EXPECT_FALSE(knob->getValue());
    EXPECT_TRUE(primitive->hasTemplateDisplayKnob());

    EXPECT_TRUE(flagKnob(blur) == nullptr);
    EXPECT_FALSE(blur->hasTemplateDisplayKnob());
    EXPECT_FALSE(blur->isTemplateDisplayEnabled());
}

TEST_F(GeoDisplayFlagsTest, FlagSurvivesSaveAndLoad)
{
    NodePtr primitive = createPrimitive();
    ASSERT_TRUE(bool(primitive));
    const std::string name = primitive->getScriptName_mt_safe();
    primitive->setTemplateDisplayValue(true);

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("geo-template-display.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, nullptr));
    project->reset(false, true);
    primitive.reset();

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    EXPECT_TRUE(loaded->isTemplateDisplayEnabled());
}

TEST_F(GeoDisplayFlagsTest, TogglingLeavesHashUnchanged)
{
    NodePtr primitive = createPrimitive();
    ASSERT_TRUE(bool(primitive));
    const U64 before = primitive->getHashValue();

    flagKnob(primitive)->setValue(true);
    EXPECT_TRUE(primitive->isTemplateDisplayEnabled());
    EXPECT_EQ(before, primitive->getHashValue());

    flagKnob(primitive)->setValue(false);
    EXPECT_EQ(before, primitive->getHashValue());
}

TEST_F(GeoDisplayFlagsTest, SetTemplateNodeClearsThePreviousOne)
{
    NodePtr a = createPrimitive();
    NodePtr b = createPrimitive();
    ASSERT_TRUE(bool(a) && bool(b));
    NodeCollectionPtr root = a->getGroup();
    ASSERT_TRUE(root != nullptr);

    root->setTemplateNode(a);
    EXPECT_TRUE(a->isTemplateDisplayEnabled());
    EXPECT_FALSE(b->isTemplateDisplayEnabled());

    root->setTemplateNode(b);
    EXPECT_FALSE(a->isTemplateDisplayEnabled());
    EXPECT_TRUE(b->isTemplateDisplayEnabled());

    root->setTemplateNode(NodePtr());
    EXPECT_FALSE(a->isTemplateDisplayEnabled());
    EXPECT_FALSE(b->isTemplateDisplayEnabled());
}

TEST_F(GeoDisplayFlagsTest, ScriptSetValueClearsTheOthers)
{
    NodePtr b = createPrimitive();
    NodePtr c = createPrimitive();
    ASSERT_TRUE(bool(b) && bool(c));

    b->getGroup()->setTemplateNode(b);
    ASSERT_TRUE(b->isTemplateDisplayEnabled());

    flagKnob(c)->setValue(true);
    EXPECT_TRUE(c->isTemplateDisplayEnabled());
    EXPECT_FALSE(b->isTemplateDisplayEnabled());
}

TEST_F(GeoDisplayFlagsTest, OtherGroupsAreUntouched)
{
    NodePtr groupNode;
    NodeCollectionPtr inner = createGroup(&groupNode);
    ASSERT_TRUE(inner != nullptr);
    NodePtr outside = createPrimitive();
    NodePtr inside = createPrimitiveIn(inner);
    NodePtr outsideOther = createPrimitive();
    ASSERT_TRUE(bool(outside) && bool(inside) && bool(outsideOther));

    inner->setTemplateNode(inside);
    outside->getGroup()->setTemplateNode(outside);
    EXPECT_TRUE(inside->isTemplateDisplayEnabled());
    EXPECT_TRUE(outside->isTemplateDisplayEnabled());

    flagKnob(outsideOther)->setValue(true);
    EXPECT_TRUE(inside->isTemplateDisplayEnabled());
    EXPECT_FALSE(outside->isTemplateDisplayEnabled());
    EXPECT_TRUE(outsideOther->isTemplateDisplayEnabled());
}
