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

#include <QString>

#include "BaseTest.h"
#include "ContextTestEffects.h"
#include "CountingTestEffect.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Color/ViewerProcessInput.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderContext.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Engine/ViewerProcess.h"

NATRON_NAMESPACE_USING

class ViewerProcessTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        CountingTestRegistry::reset();
        ContextTestRegistry::reset();
    }

    virtual void TearDown() OVERRIDE
    {
        CountingTestRegistry::reset();
        ContextTestRegistry::reset();
        BaseTest::TearDown();
    }

    NodePtr createCounting(double value)
    {
        NodePtr node = createNode(QString::fromUtf8(kTestPluginIDCounting));
        KnobDouble* valueKnob = node ? dynamic_cast<KnobDouble*>(node->getKnobByName("value").get()) : 0;
        if (!valueKnob) {
            return NodePtr();
        }
        valueKnob->setValue(value);

        return node;
    }

    NodePtr createProcess()
    {
        const NodePtr group = ViewerProcess::createGroup(getApp(), NodeCollectionPtr());
        ViewerProcess::refreshAll(getApp());

        return group;
    }

    // A viewer showing source on input A.
    NodePtr createViewer(const NodePtr& source,
                         ViewerInstance** viewer)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_VIEWER));
        *viewer = node ? dynamic_cast<ViewerInstance*>(node->getEffectInstance().get()) : 0;
        if (!*viewer) {
            return NodePtr();
        }
        if (source) {
            EXPECT_TRUE(node->connectInput(source, 0));
            if (InspectorNode* inspector = dynamic_cast<InspectorNode*>(node.get())) {
                inspector->setActiveInputAndRefresh(0, true);
            }
        }

        return node;
    }

    // The viewer's Gain knob is in f-stops.
    static void setViewerGainStops(ViewerInstance* viewer,
                                   double stops)
    {
        KnobBool* enable = dynamic_cast<KnobBool*>(viewer->getKnobByName(kViewerParamEnableGain).get());
        KnobDouble* knob = dynamic_cast<KnobDouble*>(viewer->getKnobByName(kViewerParamGain).get());
        ASSERT_TRUE(enable && knob);
        enable->setValue(true);
        knob->setValue(stops);
    }

    // Renders node's RGBA through the scheduler and returns its first pixel's red, or -1.
    static float renderFirstPixel(const NodePtr& node)
    {
        std::vector<RenderedPlane> planes;
        std::string error;
        const RectI roi(0, 0, kCountingTestSize, kCountingTestSize);
        if (!renderNodePlanesScheduled(node, 1., ViewIdx(0), 0 /*mipmapLevel*/, roi, true /*byPassCache*/, &planes, &error)) {
            ADD_FAILURE() << error;

            return -1.f;
        }
        if (planes.empty() || planes.front().pixels.empty()) {
            ADD_FAILURE() << "no pixels rendered";

            return -1.f;
        }

        return planes.front().pixels.front();
    }
};

TEST_F(ViewerProcessTest, NewProcessHoldsAViewerProcessInputFeedingItsOutput)
{
    const NodePtr group = createProcess();
    ASSERT_TRUE(bool(group));
    EXPECT_TRUE(ViewerProcess::isViewerProcessGroup(group));

    const ViewerProcess::Resolved resolved = ViewerProcess::resolveChoice(getApp(), group->getFullyQualifiedName(), std::string());
    ASSERT_TRUE(resolved.active());
    EXPECT_FALSE(resolved.missing);
    EXPECT_TRUE(dynamic_cast<ViewerProcessInput*>(resolved.root->getEffectInstance().get()));

    const std::vector<NodePtr> groups = ViewerProcess::listGroups(getApp());
    ASSERT_EQ(1U, groups.size());
    EXPECT_EQ(group, groups.front());
}

TEST_F(ViewerProcessTest, ResolveFollowsTheViewerKnobsAndProjectDefault)
{
    const NodePtr group = createProcess();
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(group && source);
    ViewerInstance* viewer = 0;
    ASSERT_TRUE(bool(createViewer(source, &viewer)));

    EXPECT_EQ(std::string(kViewerProcessChoiceProjectDefault), viewer->getViewerProcessChoice());
    EXPECT_FALSE(ViewerProcess::resolve(viewer).active());

    getApp()->getProject()->setViewerProcessChoice(group->getFullyQualifiedName());
    ViewerProcess::Resolved resolved = ViewerProcess::resolve(viewer);
    EXPECT_TRUE(resolved.active());
    EXPECT_EQ(group->getFullyQualifiedName(), resolved.name);

    viewer->setViewerProcessChoice(kViewerProcessChoiceNone);
    EXPECT_FALSE(ViewerProcess::resolve(viewer).active());

    viewer->setViewerProcessChoice(group->getFullyQualifiedName());
    viewer->setViewerProcessDisplayEncoded(true);
    viewer->setViewerProcessGainOrder(ViewerProcess::eGainOrderAfterProcess);
    resolved = ViewerProcess::resolve(viewer);
    EXPECT_TRUE(resolved.active());
    EXPECT_TRUE(resolved.displayEncoded);
    EXPECT_EQ(ViewerProcess::eGainOrderAfterProcess, resolved.gainOrder);
    EXPECT_TRUE(viewer->isViewerProcessApplied(0));
}

TEST_F(ViewerProcessTest, DisablingTheProcessKeepsTheChoice)
{
    const NodePtr group = createProcess();
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(group && source);
    ViewerInstance* viewer = 0;
    ASSERT_TRUE(bool(createViewer(source, &viewer)));

    KnobBool* enable = dynamic_cast<KnobBool*>(viewer->getKnobByName(kViewerParamEnableViewerProcess).get());
    ASSERT_TRUE(enable);
    EXPECT_TRUE(enable->getValue());
    EXPECT_EQ(std::string("Enable Viewer Process"), enable->getLabel());
    EXPECT_TRUE(viewer->isViewerProcessEnabled());

    viewer->setViewerProcessChoice(group->getFullyQualifiedName());
    ASSERT_TRUE(viewer->isViewerProcessApplied(0));

    viewer->setViewerProcessEnabled(false);
    EXPECT_FALSE(enable->getValue());
    EXPECT_FALSE(ViewerProcess::resolve(viewer).active());
    EXPECT_FALSE(viewer->isViewerProcessApplied(0));
    EXPECT_EQ(group->getFullyQualifiedName(), viewer->getViewerProcessChoice());
    EffectInstancePtr root;
    RenderContextPtr context;
    EXPECT_FALSE(viewer->getViewerProcessRender(source->getEffectInstance(), &root, &context));

    viewer->setViewerProcessEnabled(true);
    EXPECT_TRUE(ViewerProcess::resolve(viewer).active());
    EXPECT_TRUE(viewer->isViewerProcessApplied(0));
}

TEST_F(ViewerProcessTest, DisablingAMissingProcessDropsTheWarning)
{
    const NodePtr group = createProcess();
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(group && source);
    ViewerInstance* viewer = 0;
    ASSERT_TRUE(bool(createViewer(source, &viewer)));

    viewer->setViewerProcessChoice("NoSuchGroup");
    EXPECT_FALSE(viewer->getViewerProcessWarning().empty());
    viewer->setViewerProcessEnabled(false);
    EXPECT_TRUE(viewer->getViewerProcessWarning().empty());
    EXPECT_EQ(std::string("NoSuchGroup"), viewer->getViewerProcessChoice());
}

TEST_F(ViewerProcessTest, NewViewerProcessKnobSelectsAndEnablesTheGroup)
{
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(bool(source));
    ViewerInstance* viewer = 0;
    ASSERT_TRUE(bool(createViewer(source, &viewer)));
    viewer->setViewerProcessEnabled(false);

    KnobButton* create = dynamic_cast<KnobButton*>(viewer->getKnobByName(kViewerParamNewViewerProcess).get());
    ASSERT_TRUE(create);
    EXPECT_EQ(std::string("New Viewer Process"), create->getLabel());
    create->trigger();

    const std::vector<NodePtr> groups = ViewerProcess::listGroups(getApp());
    ASSERT_EQ(1u, groups.size());
    EXPECT_EQ(groups.front()->getFullyQualifiedName(), viewer->getViewerProcessChoice());
    EXPECT_TRUE(viewer->isViewerProcessEnabled());
    EXPECT_TRUE(ViewerProcess::resolve(viewer).active());
    EXPECT_TRUE(viewer->isViewerProcessApplied(0));
}

TEST_F(ViewerProcessTest, BuildRenderContextNamesTheInputAndGain)
{
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(bool(source));

    double gain = 0.;
    const RenderContextPtr gained = ViewerProcess::buildRenderContext(RenderContextPtr(), source, 42, true, 2.5);
    EXPECT_EQ(source, ViewerProcess::inputOf(getApp(), gained, &gain));
    EXPECT_EQ(2.5, gain);

    const RenderContextPtr plain = ViewerProcess::buildRenderContext(RenderContextPtr(), source, 42, false, 2.5);
    EXPECT_EQ(source, ViewerProcess::inputOf(getApp(), plain, &gain));
    EXPECT_EQ(1., gain);
    EXPECT_NE(gained->hash(), plain->hash());
    EXPECT_NE(plain->hash(), ViewerProcess::buildRenderContext(RenderContextPtr(), source, 43, false, 2.5)->hash());

    EXPECT_FALSE(bool(ViewerProcess::inputOf(getApp(), RenderContextPtr(), &gain)));
    EXPECT_EQ(1., gain);
}

// An export renders the same process as the viewer by pulling the viewer's root under the context
// buildRenderContext() makes from the same input and gain.
TEST_F(ViewerProcessTest, AWriterStyleRenderMatchesTheViewerProcess)
{
    const NodePtr group = createProcess();
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(group && source);
    ViewerInstance* viewer = 0;
    ASSERT_TRUE(bool(createViewer(source, &viewer)));
    viewer->setViewerProcessChoice(group->getFullyQualifiedName());
    setViewerGainStops(viewer, 1.);

    EffectInstancePtr root;
    RenderContextPtr viewerContext;
    ASSERT_TRUE(viewer->getViewerProcessRender(source->getEffectInstance(), &root, &viewerContext));
    ASSERT_TRUE(root && viewerContext);
    EXPECT_EQ(ViewerProcess::resolve(viewer).root, root->getNode());
    double viewerGain = 0.;
    EXPECT_EQ(source, ViewerProcess::inputOf(getApp(), viewerContext, &viewerGain));
    EXPECT_EQ(2., viewerGain);

    const NodePtr host = createNode(QString::fromUtf8(kTestPluginIDViewerProcessHost));
    ASSERT_TRUE(host && host->connectInput(root->getNode(), 0));
    dynamic_cast<KnobString*>(host->getKnobByName("source").get())->setValue(source->getFullyQualifiedName());
    dynamic_cast<KnobDouble*>(host->getKnobByName("gain").get())->setValue(viewerGain);
    EXPECT_EQ(6.f, renderFirstPixel(host));

    viewer->setViewerProcessGainOrder(ViewerProcess::eGainOrderAfterProcess);
    ASSERT_TRUE(viewer->getViewerProcessRender(source->getEffectInstance(), &root, &viewerContext));
    EXPECT_EQ(source, ViewerProcess::inputOf(getApp(), viewerContext, &viewerGain));
    EXPECT_EQ(1., viewerGain);
}

TEST_F(ViewerProcessTest, RenamingTheGroupUpdatesTheChoice)
{
    const NodePtr group = createProcess();
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(group && source);
    ViewerInstance* viewer = 0;
    ASSERT_TRUE(bool(createViewer(source, &viewer)));
    viewer->setViewerProcessChoice(group->getFullyQualifiedName());
    getApp()->getProject()->setViewerProcessChoice(group->getFullyQualifiedName());

    group->setScriptName("Renamed");
    EXPECT_EQ(group->getFullyQualifiedName(), viewer->getViewerProcessChoice());
    EXPECT_EQ(group->getFullyQualifiedName(), getApp()->getProject()->getViewerProcessChoice());
    EXPECT_TRUE(ViewerProcess::resolve(viewer).active());

    EXPECT_EQ(std::string("Renamed.Inner"), ViewerProcess::renamedChoice("Old.Inner", "Old", "Renamed"));
    EXPECT_EQ(std::string("Older"), ViewerProcess::renamedChoice("Older", "Old", "Renamed"));
    EXPECT_EQ(std::string(kViewerProcessChoiceNone), ViewerProcess::renamedChoice(kViewerProcessChoiceNone, "Old", "Renamed"));
}

TEST_F(ViewerProcessTest, ADeletedGroupIsKeptAndRaisesTheBanner)
{
    const NodePtr group = createProcess();
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(group && source);
    ViewerInstance* viewer = 0;
    ASSERT_TRUE(bool(createViewer(source, &viewer)));
    const std::string name = group->getFullyQualifiedName();
    viewer->setViewerProcessChoice(name);
    EXPECT_TRUE(viewer->getViewerProcessWarning().empty());

    group->destroyNode(true, false);
    ViewerProcess::refreshAll(getApp());
    EXPECT_EQ(name, viewer->getViewerProcessChoice());
    const ViewerProcess::Resolved resolved = ViewerProcess::resolve(viewer);
    EXPECT_FALSE(resolved.active());
    EXPECT_TRUE(resolved.missing);
    const std::string warning = viewer->getViewerProcessWarning();
    EXPECT_NE(std::string::npos, warning.find(name)) << warning;
    EXPECT_FALSE(viewer->isViewerProcessApplied(0));
}

TEST_F(ViewerProcessTest, ThePickerReadsTheImageBeforeTheProcess)
{
    const NodePtr group = createProcess();
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(group && source);
    ViewerInstance* viewer = 0;
    ASSERT_TRUE(bool(createViewer(source, &viewer)));
    viewer->setViewerProcessChoice(group->getFullyQualifiedName());
    ASSERT_TRUE(viewer->isViewerProcessApplied(0));

    const RectI bounds(0, 0, 4, 4);
    const RectD rod(0., 0., 4., 4.);
    const ImagePtr image = std::make_shared<Image>(ImageLayerDesc::getRGBAComponents(), rod, bounds, 0, 1., eImageBitDepthFloat, eImageFieldingOrderNone, false);
    viewer->setPreProcessImage(0, image);
    EXPECT_EQ(image, viewer->getPreProcessImage(0));
    EXPECT_FALSE(bool(viewer->getPreProcessImage(1)));

    viewer->setViewerProcessChoice(kViewerProcessChoiceNone);
    EXPECT_FALSE(bool(viewer->getPreProcessImage(0)));
}

namespace {
NodePtr
childWithPlugin(const NodePtr& group,
                const char* pluginID)
{
    const NodeGroupPtr inside = group ? std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance()) : NodeGroupPtr();
    if (!inside) {
        return NodePtr();
    }
    const NodesList nodes = inside->getNodes();
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ((*it)->getPluginID() == pluginID) {
            return *it;
        }
    }

    return NodePtr();
}
} // namespace

// The viewer folds in what feeds the group's Output, so it must be a hash dependent of the nodes
// inside the group even though the Output itself is not what it renders.
TEST_F(ViewerProcessTest, EditingANodeInsideTheActiveProcessChangesTheViewerHash)
{
    const NodePtr group = createProcess();
    const NodePtr source = createCounting(3.);
    ASSERT_TRUE(group && source);
    const NodeGroupPtr inside = std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance());
    const NodePtr input = childWithPlugin(group, PLUGINID_NATRON_VIEWERPROCESSINPUT);
    const NodePtr output = childWithPlugin(group, PLUGINID_NATRON_OUTPUT);
    ASSERT_TRUE(inside && input && output);

    CreateNodeArgs args(PLUGINID_NATRON_GRADE, inside);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    const NodePtr grade = getApp()->createNode(args);
    ASSERT_TRUE(bool(grade));
    EXPECT_TRUE(grade->connectInput(input, 0));
    EXPECT_TRUE(output->replaceInput(grade, 0));
    ViewerProcess::refreshAll(getApp());

    ViewerInstance* viewer = 0;
    ASSERT_TRUE(bool(createViewer(source, &viewer)));
    viewer->setViewerProcessChoice(group->getFullyQualifiedName());
    ASSERT_TRUE(viewer->isViewerProcessApplied(0));

    KnobDoubleBase* multiply = dynamic_cast<KnobDoubleBase*>(grade->getKnobByName(kGradeParamMultiply).get());
    ASSERT_TRUE(multiply != NULL);

    const U64 initialHash = viewer->getHash();
    multiply->setValue(2., ViewSpec::all(), 0);
    const U64 firstEditHash = viewer->getHash();
    EXPECT_NE(initialHash, firstEditHash);

    multiply->setValue(3., ViewSpec::all(), 0);
    EXPECT_NE(firstEditHash, viewer->getHash());
}
