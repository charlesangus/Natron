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
#include <memory>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThreadPool>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobValueOverride.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNoise.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"

#include "Gui/NodeGui.h"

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
        h.appendString("ConstantOverride");
    }

private:
    double _value;
};

class NodeGuiCurveExportLinkTest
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

    NodeCollectionPtr root() const
    {
        return _app->getProject();
    }

    static NodeCollectionPtr interior(const NodePtr& group)
    {
        return std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    }

    NodePtr create(const char* pluginID,
                   const NodeCollectionPtr& parent)
    {
        CreateNodeArgs args(pluginID, parent);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);

        return _app->createNode(args);
    }

    // A Curve Network named name in parent holding a Noise curve node named Noise.
    NodePtr createNetworkWithNoise(const char* name,
                                   const NodeCollectionPtr& parent,
                                   NodePtr* noise)
    {
        NodePtr network = create(PLUGINID_NATRON_CURVENETWORK, parent);
        if (!network) {
            return NodePtr();
        }
        network->setScriptName(name);
        *noise = create(PLUGINID_CURVE_NOISE, interior(network));
        if (*noise) {
            (*noise)->setScriptName("Noise");
        }

        return network;
    }

    static std::list<Node::KnobLink> curveNetReadsOf(const NodePtr& node)
    {
        std::list<Node::KnobLink> links;
        node->getKnobsLinks(links);
        for (std::list<Node::KnobLink>::iterator it = links.begin(); it != links.end();) {
            if (it->kind == Node::eKnobLinkKindCurveNetRead) {
                ++it;
            } else {
                it = links.erase(it);
            }
        }

        return links;
    }

    CurveNetKnobDrivers* drivers() const
    {
        return _app->getCurveNetKnobDrivers();
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    // Drives dimension of knob from exporter as an export does: declared, then overridden.
    void drive(const NodePtr& exporter,
               const KnobIPtr& knob,
               int dimension)
    {
        std::vector<std::pair<KnobIPtr, int>> driven;
        driven.push_back(std::make_pair(knob, dimension));
        drivers()->setDriven(exporter, driven);
        KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
        ASSERT_TRUE(helper != nullptr);
        ASSERT_TRUE(helper->setValueOverride(dimension, std::make_shared<const ConstantOverride>(3.)));
    }

    void undrive(const NodePtr& exporter,
                 const KnobIPtr& knob,
                 int dimension)
    {
        drivers()->setDriven(exporter, std::vector<std::pair<KnobIPtr, int>>());
        KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
        ASSERT_TRUE(helper != nullptr);
        ASSERT_TRUE(helper->setValueOverride(dimension, KnobValueOverridePtr()));
    }

    AppInstancePtr _app;
};

TEST_F(NodeGuiCurveExportLinkTest, SourceIsTheOutermostEnclosingNodeInTheTargetsGraph)
{
    NodePtr outer = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(outer));
    NodePtr inner = create(PLUGINID_NATRON_GROUP, interior(outer));
    ASSERT_TRUE(bool(inner));
    NodePtr exporter = create(PLUGINID_NATRON_DOT, interior(inner));
    NodePtr atRoot = create(PLUGINID_NATRON_DOT, root());
    NodePtr inOuter = create(PLUGINID_NATRON_DOT, interior(outer));
    NodePtr inInner = create(PLUGINID_NATRON_DOT, interior(inner));
    NodePtr other = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(exporter && atRoot && inOuter && inInner && other);
    NodePtr inOther = create(PLUGINID_NATRON_DOT, interior(other));
    ASSERT_TRUE(bool(inOther));

    EXPECT_EQ(outer, NodeGui::curveExportLineSource(atRoot, exporter));
    EXPECT_EQ(inner, NodeGui::curveExportLineSource(inOuter, exporter));
    EXPECT_EQ(exporter, NodeGui::curveExportLineSource(inInner, exporter));
    EXPECT_FALSE(bool(NodeGui::curveExportLineSource(inOther, exporter)));
    EXPECT_FALSE(bool(NodeGui::curveExportLineSource(atRoot, NodePtr())));
    EXPECT_FALSE(bool(NodeGui::curveExportLineSource(NodePtr(), exporter)));
}

TEST_F(NodeGuiCurveExportLinkTest, DrivenDimensionsNameTheirExporterAndSource)
{
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM, root());
    ASSERT_TRUE(bool(transform));
    KnobIPtr translate = transform->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(translate));
    NodePtr network = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(network));
    NodePtr exporter = create(PLUGINID_NATRON_DOT, interior(network));
    ASSERT_TRUE(bool(exporter));

    EXPECT_TRUE(NodeGui::getCurveExportLinks(transform).empty());

    drive(exporter, translate, 1);
    std::vector<NodeGui::CurveExportLink> links = NodeGui::getCurveExportLinks(transform);
    ASSERT_EQ(1u, links.size());
    EXPECT_EQ(translate, links[0].knob);
    EXPECT_EQ(1, links[0].dimension);
    EXPECT_EQ(exporter, links[0].exporter);
    EXPECT_EQ(network, links[0].source);
    EXPECT_TRUE(NodeGui::getCurveExportLinks(network).empty());

    undrive(exporter, translate, 1);
    EXPECT_TRUE(NodeGui::getCurveExportLinks(transform).empty());
}

TEST_F(NodeGuiCurveExportLinkTest, DeclaredOrOverriddenAloneDrawsNoLine)
{
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM, root());
    ASSERT_TRUE(bool(transform));
    KnobIPtr translate = transform->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(translate));
    NodePtr network = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(network));
    NodePtr exporter = create(PLUGINID_NATRON_DOT, interior(network));
    ASSERT_TRUE(bool(exporter));
    KnobHelper* helper = dynamic_cast<KnobHelper*>(translate.get());
    ASSERT_TRUE(helper != nullptr);

    std::vector<std::pair<KnobIPtr, int>> driven;
    driven.push_back(std::make_pair(translate, 0));
    drivers()->setDriven(exporter, driven);
    EXPECT_TRUE(NodeGui::getCurveExportLinks(transform).empty());
    drivers()->setDriven(exporter, std::vector<std::pair<KnobIPtr, int>>());

    ASSERT_TRUE(helper->setValueOverride(0, std::make_shared<const ConstantOverride>(3.)));
    EXPECT_TRUE(NodeGui::getCurveExportLinks(transform).empty());
    ASSERT_TRUE(helper->setValueOverride(0, KnobValueOverridePtr()));
}

TEST_F(NodeGuiCurveExportLinkTest, DeletedNetworkDrawsNoLineUntilRestored)
{
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM, root());
    ASSERT_TRUE(bool(transform));
    KnobIPtr translate = transform->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(translate));
    NodePtr network = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(network));
    NodePtr exporter = create(PLUGINID_NATRON_DOT, interior(network));
    ASSERT_TRUE(bool(exporter));

    drive(exporter, translate, 0);
    ASSERT_EQ(1u, NodeGui::getCurveExportLinks(transform).size());

    network->deactivate(std::list<NodePtr>(), true, false, true, false);
    pumpPosted();
    EXPECT_TRUE(NodeGui::getCurveExportLinks(transform).empty());

    network->activate(std::list<NodePtr>(), true, false);
    pumpPosted();
    std::vector<NodeGui::CurveExportLink> links = NodeGui::getCurveExportLinks(transform);
    ASSERT_EQ(1u, links.size());
    EXPECT_EQ(network, links[0].source);

    undrive(exporter, translate, 0);
}

TEST_F(NodeGuiCurveExportLinkTest, LineEndsAreInTheInnermostGraphHoldingBoth)
{
    NodePtr outer = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(outer));
    NodePtr inner = create(PLUGINID_NATRON_GROUP, interior(outer));
    ASSERT_TRUE(bool(inner));
    NodePtr exporter = create(PLUGINID_NATRON_DOT, interior(inner));
    NodePtr other = create(PLUGINID_NATRON_GROUP, root());
    NodePtr atRoot = create(PLUGINID_NATRON_DOT, root());
    ASSERT_TRUE(exporter && other && atRoot);
    NodePtr nested = create(PLUGINID_NATRON_GROUP, interior(other));
    ASSERT_TRUE(bool(nested));
    NodePtr deep = create(PLUGINID_NATRON_DOT, interior(nested));
    ASSERT_TRUE(bool(deep));

    NodePtr source;
    NodePtr target;
    ASSERT_TRUE(NodeGui::curveExportLineEnds(deep, exporter, &source, &target));
    EXPECT_EQ(outer, source);
    EXPECT_EQ(other, target);

    ASSERT_TRUE(NodeGui::curveExportLineEnds(atRoot, exporter, &source, &target));
    EXPECT_EQ(outer, source);
    EXPECT_EQ(atRoot, target);

    NodePtr network = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(network));
    NodePtr rootExporter = create(PLUGINID_NATRON_DOT, interior(network));
    ASSERT_TRUE(bool(rootExporter));
    ASSERT_TRUE(NodeGui::curveExportLineEnds(deep, rootExporter, &source, &target));
    EXPECT_EQ(network, source);
    EXPECT_EQ(other, target);

    EXPECT_FALSE(NodeGui::curveExportLineEnds(deep, NodePtr(), &source, &target));
    EXPECT_FALSE(NodeGui::curveExportLineEnds(NodePtr(), exporter, &source, &target));
}

TEST_F(NodeGuiCurveExportLinkTest, GroupDrawsTheLineOfANodeInsideItDrivenFromOutside)
{
    NodePtr group = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(group));
    NodePtr nested = create(PLUGINID_NATRON_GROUP, interior(group));
    ASSERT_TRUE(bool(nested));
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM, interior(nested));
    ASSERT_TRUE(bool(transform));
    KnobIPtr translate = transform->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(translate));
    NodePtr network = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(network));
    NodePtr exporter = create(PLUGINID_NATRON_DOT, interior(network));
    ASSERT_TRUE(bool(exporter));

    drive(exporter, translate, 0);
    EXPECT_TRUE(NodeGui::getCurveExportLinks(transform).empty());
    EXPECT_TRUE(NodeGui::getCurveExportLinks(nested).empty());
    EXPECT_TRUE(NodeGui::getCurveExportLinks(network).empty());
    std::vector<NodeGui::CurveExportLink> links = NodeGui::getCurveExportLinks(group);
    ASSERT_EQ(1u, links.size());
    EXPECT_EQ(translate, links[0].knob);
    EXPECT_EQ(0, links[0].dimension);
    EXPECT_EQ(exporter, links[0].exporter);
    EXPECT_EQ(network, links[0].source);
    EXPECT_EQ(transform, links[0].owner);

    undrive(exporter, translate, 0);
    EXPECT_TRUE(NodeGui::getCurveExportLinks(group).empty());
}

TEST_F(NodeGuiCurveExportLinkTest, ExportInsideTheSameGroupDrawsNoLineFromTheGroup)
{
    NodePtr group = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(group));
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM, interior(group));
    ASSERT_TRUE(bool(transform));
    KnobIPtr translate = transform->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(translate));
    NodePtr network = create(PLUGINID_NATRON_GROUP, interior(group));
    ASSERT_TRUE(bool(network));
    NodePtr exporter = create(PLUGINID_NATRON_DOT, interior(network));
    ASSERT_TRUE(bool(exporter));

    drive(exporter, translate, 1);
    EXPECT_TRUE(NodeGui::getCurveExportLinks(group).empty());
    std::vector<NodeGui::CurveExportLink> links = NodeGui::getCurveExportLinks(transform);
    ASSERT_EQ(1u, links.size());
    EXPECT_EQ(network, links[0].source);
    EXPECT_EQ(transform, links[0].owner);

    undrive(exporter, translate, 1);
}

TEST_F(NodeGuiCurveExportLinkTest, CurveNetReadIsALinkToTheCurveNodeUntilTheExpressionGoes)
{
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM, root());
    ASSERT_TRUE(bool(transform));
    KnobIPtr translate = transform->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(translate));
    NodePtr noise;
    NodePtr network = createNetworkWithNoise("Net", root(), &noise);
    ASSERT_TRUE(network && noise);

    EXPECT_TRUE(curveNetReadsOf(transform).empty());
    EXPECT_TRUE(NodeGui::getCurveNetReadLinks(transform).empty());

    translate->setExpression(1, "curveNet(\"Net/Noise/out\")", false, false);
    pumpPosted();
    const std::list<Node::KnobLink> reads = curveNetReadsOf(transform);
    ASSERT_EQ(1u, reads.size());
    EXPECT_EQ(translate, reads.front().slave.lock());
    EXPECT_EQ(noise, reads.front().masterNode.lock());
    EXPECT_FALSE(bool(reads.front().master.lock()));
    EXPECT_EQ(1, reads.front().dimension);

    std::vector<NodeGui::CurveNetReadLink> links = NodeGui::getCurveNetReadLinks(transform);
    ASSERT_EQ(1u, links.size());
    EXPECT_EQ(translate, links[0].knob);
    EXPECT_EQ(1, links[0].dimension);
    EXPECT_EQ(noise, links[0].curveNode);
    EXPECT_EQ(network, links[0].source);
    EXPECT_EQ(transform, links[0].owner);
    EXPECT_TRUE(NodeGui::getCurveNetReadLinks(network).empty());

    translate->clearExpression(1, true);
    pumpPosted();
    EXPECT_TRUE(curveNetReadsOf(transform).empty());
    EXPECT_TRUE(NodeGui::getCurveNetReadLinks(transform).empty());
}

TEST_F(NodeGuiCurveExportLinkTest, CurveNetReadAndExportOfOnePairAreTwoLinks)
{
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM, root());
    ASSERT_TRUE(bool(transform));
    KnobIPtr translate = transform->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(translate));
    NodePtr noise;
    NodePtr network = createNetworkWithNoise("Net", root(), &noise);
    ASSERT_TRUE(network && noise);

    drive(noise, translate, 0);
    translate->setExpression(1, "curveNet(\"Net/Noise/out\")", false, false);
    pumpPosted();
    const std::vector<NodeGui::CurveExportLink> exportLinks = NodeGui::getCurveExportLinks(transform);
    const std::vector<NodeGui::CurveNetReadLink> readLinks = NodeGui::getCurveNetReadLinks(transform);
    ASSERT_EQ(1u, exportLinks.size());
    ASSERT_EQ(1u, readLinks.size());
    EXPECT_EQ(network, exportLinks[0].source);
    EXPECT_EQ(network, readLinks[0].source);

    translate->clearExpression(1, true);
    undrive(noise, translate, 0);
}

TEST_F(NodeGuiCurveExportLinkTest, GroupDrawsTheCurveNetReadOfANodeInsideItReadingFromOutside)
{
    NodePtr group = create(PLUGINID_NATRON_GROUP, root());
    ASSERT_TRUE(bool(group));
    NodePtr transform = create(PLUGINID_NATRON_TRANSFORM, interior(group));
    ASSERT_TRUE(bool(transform));
    KnobIPtr translate = transform->getKnobByName(kTransformNodeParamTranslate);
    ASSERT_TRUE(bool(translate));
    NodePtr noise;
    NodePtr network = createNetworkWithNoise("Net", root(), &noise);
    ASSERT_TRUE(network && noise);
    NodePtr innerNoise;
    NodePtr innerNetwork = createNetworkWithNoise("InnerNet", interior(group), &innerNoise);
    ASSERT_TRUE(innerNetwork && innerNoise);

    translate->setExpression(0, "curveNet(\"app.Net/Noise/out\")", false, false);
    translate->setExpression(1, "curveNet(\"InnerNet/Noise/out\")", false, false);
    pumpPosted();
    ASSERT_EQ(2u, curveNetReadsOf(transform).size());

    std::vector<NodeGui::CurveNetReadLink> links = NodeGui::getCurveNetReadLinks(group);
    ASSERT_EQ(1u, links.size());
    EXPECT_EQ(translate, links[0].knob);
    EXPECT_EQ(0, links[0].dimension);
    EXPECT_EQ(noise, links[0].curveNode);
    EXPECT_EQ(network, links[0].source);
    EXPECT_EQ(transform, links[0].owner);

    links = NodeGui::getCurveNetReadLinks(transform);
    ASSERT_EQ(1u, links.size());
    EXPECT_EQ(1, links[0].dimension);
    EXPECT_EQ(innerNetwork, links[0].source);

    translate->clearExpression(0, true);
    pumpPosted();
    EXPECT_TRUE(NodeGui::getCurveNetReadLinks(group).empty());
    translate->clearExpression(1, true);
}

NodeGui::ParallelLinkLine
parallelLine(int kind,
             bool ownedByLower)
{
    NodeGui::ParallelLinkLine line;
    line.kind = kind;
    line.ownedByLower = ownedByLower;

    return line;
}

TEST(NodeGuiParallelLinkSlots, OneLineStaysCentred)
{
    std::vector<NodeGui::ParallelLinkLine> lines(1, parallelLine(3, false));
    const std::vector<double> placed = NodeGui::getParallelLinkSlots(lines);
    ASSERT_EQ(1u, placed.size());
    EXPECT_EQ(0., placed[0]);
    EXPECT_TRUE(NodeGui::getParallelLinkSlots(std::vector<NodeGui::ParallelLinkLine>()).empty());
}

TEST(NodeGuiParallelLinkSlots, TwoLinesSitEitherSideInKindOrder)
{
    std::vector<NodeGui::ParallelLinkLine> lines;
    lines.push_back(parallelLine(3, true));
    lines.push_back(parallelLine(0, true));
    const std::vector<double> placed = NodeGui::getParallelLinkSlots(lines);
    ASSERT_EQ(2u, placed.size());
    EXPECT_EQ(0.5, placed[0]);
    EXPECT_EQ(-0.5, placed[1]);

    std::vector<NodeGui::ParallelLinkLine> reversed(lines.rbegin(), lines.rend());
    const std::vector<double> again = NodeGui::getParallelLinkSlots(reversed);
    ASSERT_EQ(2u, again.size());
    EXPECT_EQ(-0.5, again[0]);
    EXPECT_EQ(0.5, again[1]);
}

TEST(NodeGuiParallelLinkSlots, ThreeLinesAndBothOwnersOfOneKind)
{
    std::vector<NodeGui::ParallelLinkLine> lines;
    lines.push_back(parallelLine(0, true));
    lines.push_back(parallelLine(3, false));
    lines.push_back(parallelLine(0, false));
    const std::vector<double> placed = NodeGui::getParallelLinkSlots(lines);
    ASSERT_EQ(3u, placed.size());
    EXPECT_EQ(0., placed[0]);
    EXPECT_EQ(1., placed[1]);
    EXPECT_EQ(-1., placed[2]);
}
} // anon namespace
