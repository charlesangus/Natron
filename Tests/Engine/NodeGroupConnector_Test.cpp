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

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "CacheStress.h"
#include "GroupConnectorTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

using namespace CacheStress;

const RectI kWindow(0, 0, 16, 16);

class NodeGroupConnectorTest
    : public BaseTest {
};

NodeGroupPtr
groupOf(const NodePtr& groupNode)
{
    return groupNode ? std::dynamic_pointer_cast<NodeGroup>(groupNode->getEffectInstance()) : NodeGroupPtr();
}

std::string
nameOfGroupInput(const NodeGroupPtr& group,
                 int inputNb)
{
    const NodePtr input = group->getGroupInputNode(inputNb);

    return input ? input->getScriptName() : std::string();
}

std::string
nameOfOuterInput(const NodePtr& groupNode,
                 int inputNb)
{
    const NodePtr input = groupNode->getRealInput(inputNb);

    return input ? input->getScriptName() : std::string();
}

bool
setFirstColorChannel(const NodePtr& constant,
                     double value)
{
    std::shared_ptr<Knob<double>> color = std::dynamic_pointer_cast<Knob<double>>(constant->getKnobByName(kConstantParamColor));

    if (!color) {
        return false;
    }
    color->setValue(value, ViewSpec::all(), 0);

    return true;
}

// A group whose two input connectors of pluginID are named so that their names sort opposite to
// their input order, each fed by its own Constant.
struct NamedInputsGroup {
    NodePtr groupNode;
    NodePtr first, second;
    NodePtr a, b;
};

bool
buildNamedInputsGroup(const AppInstancePtr& app,
                      const std::string& pluginID,
                      const std::string& groupName,
                      const std::string& firstName,
                      const std::string& secondName,
                      NamedInputsGroup* g)
{
    const NodeCollectionPtr root = app->getProject();

    g->a = createConstantIn(app, root, kWindow, { 0.5, 0.25, 0.125, 1. });
    g->b = createConstantIn(app, root, kWindow, { 0.125, 0.75, 0.5, 1. });
    g->groupNode = createEmptyGroupIn(app, root);
    const NodeGroupPtr group = groupOf(g->groupNode);
    if (!g->a || !g->b || !group) {
        return false;
    }
    g->groupNode->setScriptName(groupName);
    g->first = createIn(app, group, pluginID);
    g->second = createIn(app, group, pluginID);
    if (!g->first || !g->second) {
        return false;
    }
    g->first->setScriptName(firstName);
    g->second->setScriptName(secondName);

    return g->groupNode->connectInput(g->a, 0) && g->groupNode->connectInput(g->b, 1);
}

} // namespace

TEST_F(NodeGroupConnectorTest, AConnectorAddsAndRemovesAGroupInput)
{
    const AppInstancePtr app = getApp();
    const NodePtr a = createConstantIn(app, app->getProject(), kWindow, { 0.5, 0.25, 0.125, 1. });
    const NodePtr b = createConstantIn(app, app->getProject(), kWindow, { 0.125, 0.75, 0.5, 1. });
    const NodePtr groupNode = createEmptyGroupIn(app, app->getProject());
    const NodeGroupPtr group = groupOf(groupNode);
    ASSERT_TRUE(bool(a) && bool(b) && bool(group));
    EXPECT_EQ(0, group->getNInputs());

    const NodePtr first = createIn(app, group, kTestPluginIDGroupConnector);
    ASSERT_TRUE(bool(first));
    EXPECT_TRUE(actsAsGroupInput(first->getEffectInstance().get()));
    EXPECT_EQ(1, group->getNInputs());
    EXPECT_EQ(first, group->getGroupInputNode(0));
    EXPECT_EQ(0, first->getEffectInstance()->getGroupInputOrder());
    EXPECT_TRUE(group->isInputOptional(0));
    EXPECT_FALSE(group->isInputMask(0));

    const NodePtr second = createIn(app, group, kTestPluginIDGroupConnector);
    ASSERT_TRUE(bool(second));
    EXPECT_EQ(2, group->getNInputs());
    EXPECT_EQ(second, group->getGroupInputNode(1));
    EXPECT_EQ(1, second->getEffectInstance()->getGroupInputOrder());
    ASSERT_TRUE(groupNode->connectInput(a, 0));
    ASSERT_TRUE(groupNode->connectInput(b, 1));

    // The connection made to the second connector stays with it when the first goes.
    first->deactivate();
    EXPECT_EQ(1, group->getNInputs());
    EXPECT_EQ(second, group->getGroupInputNode(0));
    EXPECT_EQ(b, groupNode->getRealInput(0));

    // Back in its place, ahead of the second, which keeps its connection.
    first->activate();
    ASSERT_EQ(2, group->getNInputs());
    EXPECT_EQ(first, group->getGroupInputNode(0));
    EXPECT_EQ(second, group->getGroupInputNode(1));
    EXPECT_FALSE(bool(groupNode->getRealInput(0)));
    EXPECT_EQ(b, groupNode->getRealInput(1));
}

TEST_F(NodeGroupConnectorTest, ConnectorsAndStockInputsShareOneOrder)
{
    const AppInstancePtr app = getApp();
    const NodePtr groupNode = createEmptyGroupIn(app, app->getProject());
    const NodeGroupPtr group = groupOf(groupNode);
    ASSERT_TRUE(bool(group));

    const NodePtr stock = createIn(app, group, PLUGINID_NATRON_INPUT);
    const NodePtr connector = createIn(app, group, kTestPluginIDGroupConnector);
    ASSERT_TRUE(bool(stock) && bool(connector));
    EXPECT_TRUE(actsAsGroupInput(stock->getEffectInstance().get()));
    EXPECT_EQ(0, stock->getEffectInstance()->getGroupInputOrder());
    EXPECT_EQ(1, connector->getEffectInstance()->getGroupInputOrder());
    ASSERT_EQ(2, group->getNInputs());
    EXPECT_EQ(stock, group->getGroupInputNode(0));
    EXPECT_EQ(connector, group->getGroupInputNode(1));
    EXPECT_FALSE(group->isInputOptional(0));
    EXPECT_TRUE(group->isInputOptional(1));

    KnobBoolPtr mask = std::dynamic_pointer_cast<KnobBool>(stock->getKnobByName(kNatronGroupInputIsMaskParamName));
    ASSERT_TRUE(bool(mask));
    mask->setValue(true);
    EXPECT_TRUE(group->isInputMask(0));
    EXPECT_TRUE(group->isInputOptional(0));
}

TEST_F(NodeGroupConnectorTest, ChangingAnOrderKeyReordersTheInputsWithTheirConnections)
{
    const AppInstancePtr app = getApp();
    NamedInputsGroup g;
    ASSERT_TRUE(buildNamedInputsGroup(app, kTestPluginIDGroupConnector, "Reordered", "Zeta", "Alpha", &g));
    const NodeGroupPtr group = groupOf(g.groupNode);

    g.first->getEffectInstance()->setGroupInputOrder(5);
    ASSERT_EQ(2, group->getNInputs());
    EXPECT_EQ(g.second, group->getGroupInputNode(0));
    EXPECT_EQ(g.first, group->getGroupInputNode(1));
    EXPECT_EQ(g.b, g.groupNode->getRealInput(0));
    EXPECT_EQ(g.a, g.groupNode->getRealInput(1));
}

TEST_F(NodeGroupConnectorTest, AConnectorRedirectsToTheGroupInputAndCarriesItsHash)
{
    const AppInstancePtr app = getApp();

    for (const std::string& pluginID : { std::string(kTestPluginIDGroupConnector), std::string(PLUGINID_NATRON_INPUT) }) {
        SCOPED_TRACE(pluginID);
        const NodePtr constant = createConstantIn(app, app->getProject(), kWindow, { 0.5, 0.25, 0.125, 1. });
        const NodePtr groupNode = createEmptyGroupIn(app, app->getProject());
        const NodeGroupPtr group = groupOf(groupNode);
        ASSERT_TRUE(bool(constant) && bool(group));
        const NodePtr connector = createIn(app, group, pluginID);
        const NodePtr inner = createIn(app, group, PLUGINID_NATRON_GRADE, PLUGIN_MAJOR_NATRON_GRADE);
        const NodePtr output = createIn(app, group, PLUGINID_NATRON_OUTPUT);
        ASSERT_TRUE(bool(connector) && bool(inner) && bool(output));
        ASSERT_TRUE(inner->connectInput(connector, 0));
        ASSERT_TRUE(output->connectInput(inner, 0));
        ASSERT_TRUE(groupNode->connectInput(constant, 0));

        EXPECT_EQ(connector, inner->getRealInput(0));
        EXPECT_EQ(constant, inner->getInput(0));
        EXPECT_EQ(constant, connector->getPreferredInputNode());

        const U64 before = inner->getHashValue();
        ASSERT_TRUE(setFirstColorChannel(constant, 0.875));
        EXPECT_NE(before, inner->getHashValue());
    }
}

TEST_F(NodeGroupConnectorTest, InputOrderSurvivesSaveAndLoad)
{
    const AppInstancePtr app = getApp();
    const ProjectPtr project = app->getProject();
    NamedInputsGroup connectors, stock;
    ASSERT_TRUE(buildNamedInputsGroup(app, kTestPluginIDGroupConnector, "ConnectorGroup", "Zeta", "Alpha", &connectors));
    ASSERT_TRUE(buildNamedInputsGroup(app, PLUGINID_NATRON_INPUT, "StockGroup", "Source", "Second", &stock));
    const std::string connectorA = connectors.a->getScriptName();
    const std::string connectorB = connectors.b->getScriptName();
    const std::string stockA = stock.a->getScriptName();
    const std::string stockB = stock.b->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("group-input-order.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::exists(savedFilePath));

    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    const NodePtr connectorGroupNode = project->getNodeByName("ConnectorGroup");
    const NodeGroupPtr connectorGroup = groupOf(connectorGroupNode);
    ASSERT_TRUE(bool(connectorGroup));
    ASSERT_EQ(2, connectorGroup->getNInputs());
    EXPECT_EQ(std::string("Zeta"), nameOfGroupInput(connectorGroup, 0));
    EXPECT_EQ(std::string("Alpha"), nameOfGroupInput(connectorGroup, 1));
    EXPECT_EQ(connectorA, nameOfOuterInput(connectorGroupNode, 0));
    EXPECT_EQ(connectorB, nameOfOuterInput(connectorGroupNode, 1));

    const NodePtr stockGroupNode = project->getNodeByName("StockGroup");
    const NodeGroupPtr stockGroup = groupOf(stockGroupNode);
    ASSERT_TRUE(bool(stockGroup));
    ASSERT_EQ(2, stockGroup->getNInputs());
    EXPECT_EQ(std::string("Source"), nameOfGroupInput(stockGroup, 0));
    EXPECT_EQ(std::string("Second"), nameOfGroupInput(stockGroup, 1));
    EXPECT_EQ(stockA, nameOfOuterInput(stockGroupNode, 0));
    EXPECT_EQ(stockB, nameOfOuterInput(stockGroupNode, 1));
}
