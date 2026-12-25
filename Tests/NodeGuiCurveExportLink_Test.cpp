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
} // anon namespace
