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

#include <algorithm>
#include <chrono>
#include <limits>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Transform/Reformat.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_USING

namespace {
const int kChainLength = 3000;

NodePtr
createNamedNode(const AppInstancePtr& app,
                const char* pluginID,
                const std::string& name)
{
    CreateNodeArgs args(pluginID, app->getProject());

    args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);

    return app->createNode(args);
}

void
buildChain(const AppInstancePtr& app,
           std::vector<NodePtr>* chain)
{
    NodePtr constant = createNamedNode(app, PLUGINID_NATRON_CONSTANT, "ChainConstant");
    ASSERT_TRUE(bool(constant));
    chain->push_back(constant);
    for (int i = 1; i < kChainLength; ++i) {
        NodePtr grade = createNamedNode(app, PLUGINID_NATRON_GRADE, "ChainGrade" + std::to_string(i));
        ASSERT_TRUE(bool(grade));
        ASSERT_TRUE(grade->connectInput(chain->back(), 0));
        chain->push_back(grade);
    }
}

void
buildGradeChain(const AppInstancePtr& app,
                int length,
                std::vector<NodePtr>* chain)
{
    NodePtr constant = createNamedNode(app, PLUGINID_NATRON_CONSTANT, "RefreshConstant");
    ASSERT_TRUE(bool(constant));
    chain->push_back(constant);
    for (int i = 1; i < length; ++i) {
        NodePtr grade = createNamedNode(app, PLUGINID_NATRON_GRADE, "RefreshGrade" + std::to_string(i));
        ASSERT_TRUE(bool(grade));
        ASSERT_TRUE(grade->connectInput(chain->back(), 0));
        chain->push_back(grade);
    }
}

// Each stage is a node feeding two Grades that rejoin in a third, which feeds the next stage.
void
buildDiamondChain(const AppInstancePtr& app,
                  int stages,
                  std::vector<NodePtr>* nodes)
{
    NodePtr top = createNamedNode(app, PLUGINID_NATRON_CONSTANT, "DiamondsConstant");
    ASSERT_TRUE(bool(top));
    nodes->push_back(top);
    for (int i = 0; i < stages; ++i) {
        const std::string suffix = std::to_string(i);
        NodePtr left = createNamedNode(app, PLUGINID_NATRON_GRADE, "DiamondsLeft" + suffix);
        NodePtr right = createNamedNode(app, PLUGINID_NATRON_GRADE, "DiamondsRight" + suffix);
        NodePtr join = createNamedNode(app, PLUGINID_NATRON_GRADE, "DiamondsJoin" + suffix);
        ASSERT_TRUE(left && right && join);
        ASSERT_TRUE(left->connectInput(top, 0));
        ASSERT_TRUE(right->connectInput(top, 0));
        ASSERT_TRUE(join->connectInput(left, 0));
        bool rejoined = false;
        for (int input = 1; !rejoined && input < join->getNInputs(); ++input) {
            rejoined = join->connectInput(right, input);
        }
        ASSERT_TRUE(rejoined);
        nodes->push_back(left);
        nodes->push_back(right);
        nodes->push_back(join);
        top = join;
    }
}

// A source, then groups in series, each an Input, a Grade and an Output, then a consumer Grade.
// Every group's Output has no output inside its group, so each one is the root of its own tree.
void
buildGroupChain(const AppInstancePtr& app,
                int groups,
                std::vector<NodePtr>* nodes)
{
    NodePtr upstream = createNamedNode(app, PLUGINID_NATRON_CONSTANT, "GroupChainSource");
    ASSERT_TRUE(bool(upstream));
    nodes->push_back(upstream);
    for (int i = 0; i < groups; ++i) {
        CreateNodeArgs groupArgs(PLUGINID_NATRON_GROUP, app->getProject());
        groupArgs.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        groupArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        NodePtr container = app->createNode(groupArgs);
        ASSERT_TRUE(bool(container));
        NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(container->getEffectInstance());
        ASSERT_TRUE(bool(group));
        CreateNodeArgs inputArgs(PLUGINID_NATRON_INPUT, group);
        inputArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        NodePtr groupInput = app->createNode(inputArgs);
        CreateNodeArgs innerArgs(PLUGINID_NATRON_GRADE, group);
        innerArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        NodePtr inner = app->createNode(innerArgs);
        CreateNodeArgs outputArgs(PLUGINID_NATRON_OUTPUT, group);
        outputArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        NodePtr groupOutput = app->createNode(outputArgs);
        ASSERT_TRUE(groupInput && inner && groupOutput);
        ASSERT_TRUE(inner->connectInput(groupInput, 0));
        ASSERT_TRUE(groupOutput->connectInput(inner, 0));
        ASSERT_GE(container->getNInputs(), 1);
        ASSERT_TRUE(container->connectInput(upstream, 0));
        nodes->push_back(container);
        nodes->push_back(groupInput);
        nodes->push_back(inner);
        nodes->push_back(groupOutput);
        upstream = container;
    }
    NodePtr consumer = createNamedNode(app, PLUGINID_NATRON_GRADE, "GroupChainConsumer");
    ASSERT_TRUE(bool(consumer));
    ASSERT_TRUE(consumer->connectInput(upstream, 0));
    nodes->push_back(consumer);
}

// A pass-through container has no data of its own to refresh: its consumers read the nodes inside it.
std::vector<NodePtr>
withoutContainers(const std::vector<NodePtr>& nodes)
{
    std::vector<NodePtr> refreshed;
    for (const NodePtr& node : nodes) {
        if (!node->isPassThroughGroup()) {
            refreshed.push_back(node);
        }
    }

    return refreshed;
}

// The refreshes a whole-project refresh runs, which leaves every node clean.
U64
refreshesOfAWholeProjectRefresh(const AppInstancePtr& app,
                                const std::vector<NodePtr>& nodes)
{
    const U64 before = Node::getInputRelatedDataRefreshCount();
    app->getProject()->forceComputeInputDependentDataOnAllTrees();
    const U64 refreshes = Node::getInputRelatedDataRefreshCount() - before;
    for (const NodePtr& node : nodes) {
        EXPECT_FALSE(node->isInputRelatedDataDirty()) << node->getScriptName_mt_safe();
    }

    return refreshes;
}

double
fastestWholeProjectRefreshSeconds(const AppInstancePtr& app)
{
    double fastest = std::numeric_limits<double>::max();
    for (int run = 0; run < 9; ++run) {
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        app->getProject()->forceComputeInputDependentDataOnAllTrees();
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        fastest = std::min(fastest, elapsed.count());
    }

    return fastest;
}
} // anonymous namespace

class GraphScalingConnectTest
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
};

// These cases assert ratios between wall-clock timings, so they form their own suite and run alone
// while the rest of the fixture's cases run in parallel.
class GraphScalingConnectTiming : public GraphScalingConnectTest { };

TEST_F(GraphScalingConnectTest, ConnectingANewLeafWalksNeitherUpNorDownTheGraph)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());
    ASSERT_FALSE(KnobHelper::anyExpressionReadsMetadata());

    NodePtr leaf = createNamedNode(app, PLUGINID_NATRON_GRADE, "Leaf");
    ASSERT_TRUE(bool(leaf));

    const U64 cycleBefore = Node::getCycleCheckVisitCount();
    const U64 downstreamBefore = Node::getDownstreamWalkVisitCount();
    ASSERT_TRUE(leaf->connectInput(chain[kChainLength / 2], 0));
    const U64 cycleVisits = Node::getCycleCheckVisitCount() - cycleBefore;
    const U64 downstreamVisits = Node::getDownstreamWalkVisitCount() - downstreamBefore;

    EXPECT_EQ(chain[kChainLength / 2], leaf->getInput(0));
    EXPECT_EQ((U64)0, cycleVisits);
    EXPECT_LE(downstreamVisits, (U64)2);
}

TEST_F(GraphScalingConnectTest, InsertingIntoALongChainChecksOnlyTheInsertedNode)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());
    ASSERT_FALSE(KnobHelper::anyExpressionReadsMetadata());

    const int mid = kChainLength / 2;
    NodePtr inserted = createNamedNode(app, PLUGINID_NATRON_GRADE, "Inserted");
    ASSERT_TRUE(bool(inserted));
    ASSERT_TRUE(inserted->connectInput(chain[mid], 0));

    const U64 cycleBefore = Node::getCycleCheckVisitCount();
    ASSERT_TRUE(chain[mid + 1]->replaceInput(inserted, 0));
    const U64 cycleVisits = Node::getCycleCheckVisitCount() - cycleBefore;

    EXPECT_EQ(inserted, chain[mid + 1]->getInput(0));
    EXPECT_EQ(chain[mid], inserted->getInput(0));
    EXPECT_LE(cycleVisits, (U64)1);
}

TEST_F(GraphScalingConnectTest, CyclesThroughALongChainAreStillRefused)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());

    const int mid = kChainLength / 2;
    NodePtr branch = createNamedNode(app, PLUGINID_NATRON_GRADE, "Branch");
    ASSERT_TRUE(bool(branch));
    ASSERT_TRUE(branch->connectInput(chain[mid], 0));

    EXPECT_FALSE(chain[mid / 2]->replaceInput(branch, 0));
    EXPECT_EQ(chain[mid / 2 - 1], chain[mid / 2]->getInput(0));

    EXPECT_FALSE(chain[1]->replaceInput(chain[kChainLength - 1], 0));
    EXPECT_EQ(chain[0], chain[1]->getInput(0));

    EXPECT_FALSE(chain[0]->connectInput(chain[kChainLength - 1], 0));
    EXPECT_EQ((Node*)NULL, chain[0]->getInput(0).get());

    EXPECT_FALSE(chain[mid]->replaceInput(chain[mid + 1], 0));
    EXPECT_EQ(chain[mid - 1], chain[mid]->getInput(0));
}

TEST_F(GraphScalingConnectTest, InsertingAboveAViewerWalksWhatIsBelowOnceToAbortAndRender)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());

    NodePtr viewer = createNamedNode(app, PLUGINID_NATRON_VIEWER, "ChainViewer");
    ASSERT_TRUE(bool(viewer));
    ASSERT_TRUE(viewer->connectInput(chain.back(), 0));

    const int mid = kChainLength / 2;
    NodePtr inserted = createNamedNode(app, PLUGINID_NATRON_GRADE, "Inserted");
    ASSERT_TRUE(bool(inserted));
    ASSERT_TRUE(inserted->connectInput(chain[mid], 0));

    std::list<ViewerInstance*> viewers;
    const U64 referenceBefore = Node::getDownstreamWalkVisitCount();
    chain[mid + 1]->hasViewersConnected(&viewers);
    const U64 belowEdit = Node::getDownstreamWalkVisitCount() - referenceBefore;
    ASSERT_EQ((std::size_t)1, viewers.size());
    ASSERT_GE(belowEdit, (U64)(kChainLength - mid - 1));

    const U64 before = Node::getDownstreamWalkVisitCount();
    ASSERT_TRUE(chain[mid + 1]->replaceInput(inserted, 0));
    const U64 visits = Node::getDownstreamWalkVisitCount() - before;

    EXPECT_EQ(inserted, chain[mid + 1]->getInput(0));
    // One walk finds the viewers both to abort and to render, and one refreshes the input-related
    // data below the edit.
    EXPECT_LE(visits, 2 * belowEdit);
}

TEST_F(GraphScalingConnectTest, WithNoViewerConnectedNoWalkLooksForViewers)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());
    ASSERT_FALSE(ViewerInstance::isAnyViewerConnected());

    std::list<ViewerInstance*> viewers;
    const U64 before = Node::getDownstreamWalkVisitCount();
    chain[0]->hasViewersConnected(&viewers);
    Node::getViewersDownstreamOf(std::list<NodePtr>(1, chain[0]), &viewers);
    EXPECT_EQ((U64)0, Node::getDownstreamWalkVisitCount() - before);
    EXPECT_TRUE(viewers.empty());

    NodePtr viewer = createNamedNode(app, PLUGINID_NATRON_VIEWER, "UnconnectedViewer");
    ASSERT_TRUE(bool(viewer));
    EXPECT_FALSE(ViewerInstance::isAnyViewerConnected());
    ASSERT_TRUE(viewer->connectInput(chain.back(), 0));
    EXPECT_TRUE(ViewerInstance::isAnyViewerConnected());
    chain[0]->hasViewersConnected(&viewers);
    EXPECT_EQ((std::size_t)1, viewers.size());

    viewer->disconnectInput(0);
    EXPECT_FALSE(ViewerInstance::isAnyViewerConnected());
}

TEST_F(GraphScalingConnectTest, InputRelatedRefreshVisitsNothingBelowAnEditLeavingTheDraftFlag)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());
    ASSERT_FALSE(ViewerInstance::isAnyViewerConnected());

    NodePtr leaf = createNamedNode(app, PLUGINID_NATRON_GRADE, "Leaf");
    ASSERT_TRUE(bool(leaf));
    U64 before = Node::getDownstreamWalkVisitCount();
    ASSERT_TRUE(leaf->connectInput(chain.back(), 0));
    EXPECT_EQ((U64)0, Node::getDownstreamWalkVisitCount() - before);

    const int mid = kChainLength / 2;
    NodePtr inserted = createNamedNode(app, PLUGINID_NATRON_GRADE, "Inserted");
    ASSERT_TRUE(bool(inserted));
    before = Node::getDownstreamWalkVisitCount();
    ASSERT_TRUE(inserted->connectInput(chain[mid], 0));
    EXPECT_EQ((U64)0, Node::getDownstreamWalkVisitCount() - before);

    before = Node::getDownstreamWalkVisitCount();
    ASSERT_TRUE(chain[mid + 1]->replaceInput(inserted, 0));
    EXPECT_LE(Node::getDownstreamWalkVisitCount() - before, (U64)2);
    EXPECT_EQ(inserted, chain[mid + 1]->getInput(0));
}

TEST_F(GraphScalingConnectTest, DraftFlagFollowsADraftNodeInsertedAndRemovedMidChain)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());
    ASSERT_FALSE(ViewerInstance::isAnyViewerConnected());

    auto countDraft = [&chain](int from, int to) {
        int n = 0;
        for (int i = from; i < to; ++i) {
            n += chain[i]->isDraftModeUsed() ? 1 : 0;
        }

        return n;
    };
    const int mid = kChainLength / 2;
    ASSERT_EQ(0, countDraft(0, kChainLength));

    NodePtr first = createNamedNode(app, PLUGINID_NATRON_REFORMAT, "FirstReformat");
    ASSERT_TRUE(bool(first));
    ASSERT_TRUE(first->connectInput(chain[mid], 0));
    ASSERT_TRUE(first->isDraftModeUsed());
    ASSERT_TRUE(chain[mid + 1]->replaceInput(first, 0));
    EXPECT_EQ(kChainLength - mid - 1, countDraft(mid + 1, kChainLength));
    EXPECT_EQ(0, countDraft(0, mid + 1));

    ASSERT_TRUE(chain[mid + 1]->replaceInput(chain[mid], 0));
    EXPECT_EQ(0, countDraft(0, kChainLength));

    ASSERT_TRUE(chain[mid + 1]->replaceInput(first, 0));
    ASSERT_EQ(kChainLength - mid - 1, countDraft(mid + 1, kChainLength));

    // The first Reformat's flag is already set, so nothing below it can change.
    NodePtr second = createNamedNode(app, PLUGINID_NATRON_REFORMAT, "SecondReformat");
    ASSERT_TRUE(bool(second));
    ASSERT_TRUE(second->connectInput(chain[mid], 0));
    const U64 before = Node::getDownstreamWalkVisitCount();
    ASSERT_TRUE(first->replaceInput(second, 0));
    EXPECT_LE(Node::getDownstreamWalkVisitCount() - before, (U64)2);
    EXPECT_EQ(kChainLength - mid - 1, countDraft(mid + 1, kChainLength));
    EXPECT_EQ(0, countDraft(0, mid + 1));
}

TEST_F(GraphScalingConnectTest, DraftFlagReachesTheRejoinOfADiamond)
{
    const AppInstancePtr app = getApp();
    NodePtr constant = createNamedNode(app, PLUGINID_NATRON_CONSTANT, "DiamondConstant");
    NodePtr left = createNamedNode(app, PLUGINID_NATRON_GRADE, "DiamondLeft");
    NodePtr right = createNamedNode(app, PLUGINID_NATRON_GRADE, "DiamondRight");
    NodePtr join = createNamedNode(app, PLUGINID_NATRON_GRADE, "DiamondJoin");
    NodePtr tail = createNamedNode(app, PLUGINID_NATRON_GRADE, "DiamondTail");
    ASSERT_TRUE(constant && left && right && join && tail);
    ASSERT_TRUE(left->connectInput(constant, 0));
    ASSERT_TRUE(right->connectInput(constant, 0));
    ASSERT_TRUE(join->connectInput(left, 0));
    int rejoin = -1;
    for (int i = 1; i < join->getNInputs(); ++i) {
        if (join->connectInput(right, i)) {
            rejoin = i;
            break;
        }
    }
    ASSERT_NE(-1, rejoin);
    ASSERT_TRUE(tail->connectInput(join, 0));
    ASSERT_FALSE(join->isDraftModeUsed());

    NodePtr reformat = createNamedNode(app, PLUGINID_NATRON_REFORMAT, "DiamondReformat");
    ASSERT_TRUE(bool(reformat));
    ASSERT_TRUE(reformat->connectInput(constant, 0));
    ASSERT_TRUE(right->replaceInput(reformat, 0));

    EXPECT_TRUE(right->isDraftModeUsed());
    EXPECT_TRUE(join->isDraftModeUsed());
    EXPECT_TRUE(tail->isDraftModeUsed());
    EXPECT_FALSE(left->isDraftModeUsed());
}

TEST_F(GraphScalingConnectTest, AnInsertLeavesWhatIsBelowDirtyAndWhatIsAboveClean)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());

    const int mid = kChainLength / 2;
    ASSERT_FALSE(chain.back()->isInputRelatedDataDirty());
    ASSERT_FALSE(chain[mid - 1]->isInputRelatedDataDirty());

    NodePtr inserted = createNamedNode(app, PLUGINID_NATRON_GRADE, "Inserted");
    ASSERT_TRUE(bool(inserted));
    ASSERT_TRUE(inserted->connectInput(chain[mid], 0));
    ASSERT_TRUE(chain[mid + 1]->replaceInput(inserted, 0));
    EXPECT_TRUE(chain.back()->isInputRelatedDataDirty());
    EXPECT_FALSE(chain[mid - 1]->isInputRelatedDataDirty());

    chain.back()->refreshPanelInputRelatedData();
    EXPECT_FALSE(chain.back()->isInputRelatedDataDirty());
    EXPECT_FALSE(chain[mid + 2]->isInputRelatedDataDirty());

    NodePtr again = createNamedNode(app, PLUGINID_NATRON_GRADE, "InsertedAgain");
    ASSERT_TRUE(bool(again));
    ASSERT_TRUE(again->connectInput(chain[mid + 10], 0));
    ASSERT_TRUE(chain[mid + 11]->replaceInput(again, 0));
    EXPECT_TRUE(chain.back()->isInputRelatedDataDirty());
    EXPECT_FALSE(chain[mid + 2]->isInputRelatedDataDirty());
}

TEST_F(GraphScalingConnectTest, AnInsertRefreshesTheVisiblePanelsBelowItAtOnce)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());

    const int mid = kChainLength / 2;
    NodePtr shown = createNamedNode(app, PLUGINID_NATRON_GRADE, "ShownPanel");
    ASSERT_TRUE(bool(shown));
    ASSERT_TRUE(shown->connectInput(chain[mid + 3], 0));
    shown->noteSettingsPanelVisibility(true);

    NodePtr inserted = createNamedNode(app, PLUGINID_NATRON_GRADE, "Inserted");
    ASSERT_TRUE(bool(inserted));
    ASSERT_TRUE(inserted->connectInput(chain[mid], 0));
    ASSERT_TRUE(chain[mid + 1]->replaceInput(inserted, 0));

    EXPECT_FALSE(shown->isInputRelatedDataDirty());
    EXPECT_TRUE(chain.back()->isInputRelatedDataDirty());
    shown->noteSettingsPanelVisibility(false);
}

TEST_F(GraphScalingConnectTest, UpstreamStampsAreWorkedOutOnlyBelowAnEditWhateverTheOpenPanels)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());

    // Side nodes with an open panel along the whole chain, all above the inserts below.
    const int kPanels = 16;
    std::vector<NodePtr> shown;
    for (int i = 0; i < kPanels; ++i) {
        NodePtr side = createNamedNode(app, PLUGINID_NATRON_GRADE, "ShownPanel" + std::to_string(i));
        ASSERT_TRUE(bool(side));
        ASSERT_TRUE(side->connectInput(chain[(kChainLength - 100) * i / kPanels], 0));
        shown.push_back(side);
    }
    NodePtr shownBelow = createNamedNode(app, PLUGINID_NATRON_GRADE, "ShownPanelBelow");
    ASSERT_TRUE(bool(shownBelow));
    ASSERT_TRUE(shownBelow->connectInput(chain[kChainLength - 2], 0));

    // Connects a new node at row, then inserts it above row + 1, returning the upstream-stamp
    // visits of the two edits.
    auto insertAt = [&app, &chain](int row, const std::string& name) -> U64 {
        NodePtr inserted = createNamedNode(app, PLUGINID_NATRON_GRADE, name);
        EXPECT_TRUE(bool(inserted));
        if (!inserted) {
            return 0;
        }
        const U64 before = Node::getUpstreamStampWalkVisitCount();
        EXPECT_TRUE(inserted->connectInput(chain[row], 0));
        EXPECT_TRUE(chain[row + 1]->replaceInput(inserted, 0));

        return Node::getUpstreamStampWalkVisitCount() - before;
    };

    shown.front()->noteSettingsPanelVisibility(true);
    shownBelow->noteSettingsPanelVisibility(true);
    // The first edit after the panels open works their stamps out once.
    insertAt(kChainLength - 60, "Warmup");
    const U64 onePanel = insertAt(kChainLength - 30, "OnePanel");

    for (const NodePtr& side : shown) {
        side->noteSettingsPanelVisibility(true);
    }
    insertAt(kChainLength - 45, "WarmupAll");
    const U64 allPanels = insertAt(kChainLength - 25, "AllPanels");

    // The memos above the edit are kept, so each edit works out the stamps of only the few nodes
    // between it and the open panel below it, however long the chain and however many panels.
    EXPECT_LE(onePanel, (U64)64);
    EXPECT_LE(allPanels, (U64)64);

    // The panel below was refreshed at once and the rest of the chain below is left dirty, as
    // without the memos.
    EXPECT_FALSE(shownBelow->isInputRelatedDataDirty());
    EXPECT_TRUE(chain.back()->isInputRelatedDataDirty());
    for (const NodePtr& side : shown) {
        EXPECT_FALSE(side->isInputRelatedDataDirty());
    }
    EXPECT_FALSE(chain[kChainLength - 100]->isInputRelatedDataDirty());

    // An edit above an open panel still reaches it through the kept memos.
    shownBelow->noteSettingsPanelVisibility(false);
    insertAt(kChainLength - 20, "AbovePanelBelow");
    EXPECT_TRUE(shownBelow->isInputRelatedDataDirty());

    for (const NodePtr& side : shown) {
        side->noteSettingsPanelVisibility(false);
    }
}

TEST_F(GraphScalingConnectTest, ReconnectingAFanOutInOneBatchRefreshesWhatIsBelowOnce)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildChain(app, &chain);
    ASSERT_EQ(kChainLength, (int)chain.size());
    ASSERT_FALSE(ViewerInstance::isAnyViewerConnected());

    // The selected node feeds the chain and a side node that rejoins the chain just below it, as
    // a node inserted after a branching node reconnects both of its outputs.
    const int mid = kChainLength / 2;
    const NodePtr selected = chain[mid];
    const NodePtr below = chain[mid + 1];
    NodePtr side = createNamedNode(app, PLUGINID_NATRON_GRADE, "Side");
    ASSERT_TRUE(bool(side));
    ASSERT_TRUE(side->connectInput(selected, 0));
    int rejoin = -1;
    for (int i = 1; i < below->getNInputs(); ++i) {
        if (below->connectInput(side, i)) {
            rejoin = i;
            break;
        }
    }
    ASSERT_NE(-1, rejoin);

    NodePtr inserted = createNamedNode(app, PLUGINID_NATRON_GRADE, "Inserted");
    ASSERT_TRUE(bool(inserted));
    ASSERT_TRUE(inserted->connectInput(selected, 0));

    const U64 before = Node::getDownstreamWalkVisitCount();
    {
        Node::InputEditBatch batch(app);
        ASSERT_TRUE(below->replaceInput(inserted, 0));
        ASSERT_TRUE(side->replaceInput(inserted, 0));
    }
    const U64 visits = Node::getDownstreamWalkVisitCount() - before;

    EXPECT_EQ(inserted, below->getInput(0));
    EXPECT_EQ(side, below->getInput(rejoin));
    EXPECT_EQ(inserted, side->getInput(0));
    EXPECT_EQ(selected, inserted->getInput(0));
    // No draft flag changes and no viewer is connected, so nothing below the edit is visited.
    EXPECT_LE(visits, (U64)2);
}

TEST_F(GraphScalingConnectTest, AWholeProjectRefreshRefreshesEachNodeOfAChainOnce)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> chain;
    buildGradeChain(app, 140, &chain);
    if (HasFatalFailure()) {
        return;
    }
    NodesList nodes;
    app->getProject()->getNodes_recursive(nodes, true);
    ASSERT_EQ(chain.size(), nodes.size());

    EXPECT_EQ((U64)chain.size(), refreshesOfAWholeProjectRefresh(app, chain));
}

TEST_F(GraphScalingConnectTest, AWholeProjectRefreshRefreshesEachNodeOfDiamondsOnce)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> diamonds;
    buildDiamondChain(app, 40, &diamonds);
    if (HasFatalFailure()) {
        return;
    }
    NodesList nodes;
    app->getProject()->getNodes_recursive(nodes, true);
    ASSERT_EQ(diamonds.size(), nodes.size());

    EXPECT_EQ((U64)diamonds.size(), refreshesOfAWholeProjectRefresh(app, diamonds));
}

TEST_F(GraphScalingConnectTest, AWholeProjectRefreshRefreshesAPaintTreeOnceAfterItsRotoPaint)
{
    const AppInstancePtr app = getApp();
    NodePtr constant = createNamedNode(app, PLUGINID_NATRON_CONSTANT, "PaintSource");
    ASSERT_TRUE(bool(constant));
    NodePtr roto = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTO));
    ASSERT_TRUE(bool(roto));
    ASSERT_TRUE(roto->connectInput(constant, 0));
    RotoContextPtr context = roto->getRotoContext();
    ASSERT_TRUE(bool(context));
    context->setAutoKeyingEnabled(false);
    for (int i = 0; i < 70; ++i) {
        ASSERT_TRUE(bool(context->makeSquare(4. + (i * 37) % 200, 6. + (i * 53) % 190, 24., 1.)));
    }
    context->refreshRotoPaintTree();

    NodesList tree;
    context->getRotoPaintTreeNodes(&tree);
    ASSERT_FALSE(tree.empty());
    NodesList nodes;
    app->getProject()->getNodes_recursive(nodes, true);

    // The paint tree's nodes are created in the project's collection, so the project lists them.
    std::vector<NodePtr> all(nodes.begin(), nodes.end());
    for (const NodePtr& node : tree) {
        EXPECT_EQ((std::ptrdiff_t)1, std::count(all.begin(), all.end(), node)) << node->getScriptName_mt_safe();
    }
    EXPECT_EQ(tree.size() + 2, all.size());
    // The tree is dirtied again by the RotoPaint's refresh and refreshed once after it.
    EXPECT_EQ((U64)all.size(), refreshesOfAWholeProjectRefresh(app, all));
}

TEST_F(GraphScalingConnectTest, AGroupRefreshAlsoRefreshesTheNodesBelowTheGroup)
{
    const AppInstancePtr app = getApp();
    NodePtr source = createNamedNode(app, PLUGINID_NATRON_CONSTANT, "GroupSource");
    ASSERT_TRUE(bool(source));
    CreateNodeArgs groupArgs(PLUGINID_NATRON_GROUP, app->getProject());
    groupArgs.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
    groupArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr container = app->createNode(groupArgs);
    ASSERT_TRUE(bool(container));
    NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(container->getEffectInstance());
    ASSERT_TRUE(bool(group));

    CreateNodeArgs inputArgs(PLUGINID_NATRON_INPUT, group);
    inputArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr groupInput = app->createNode(inputArgs);
    CreateNodeArgs innerArgs(PLUGINID_NATRON_GRADE, group);
    innerArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr inner = app->createNode(innerArgs);
    CreateNodeArgs outputArgs(PLUGINID_NATRON_OUTPUT, group);
    outputArgs.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    NodePtr groupOutput = app->createNode(outputArgs);
    ASSERT_TRUE(groupInput && inner && groupOutput);
    ASSERT_TRUE(inner->connectInput(groupInput, 0));
    ASSERT_TRUE(groupOutput->connectInput(inner, 0));
    ASSERT_GE(container->getNInputs(), 1);
    ASSERT_TRUE(container->connectInput(source, 0));

    NodePtr consumer = createNamedNode(app, PLUGINID_NATRON_GRADE, "GroupConsumer");
    NodePtr below = createNamedNode(app, PLUGINID_NATRON_GRADE, "GroupConsumerBelow");
    ASSERT_TRUE(consumer && below);
    ASSERT_TRUE(consumer->connectInput(container, 0));
    ASSERT_TRUE(below->connectInput(consumer, 0));

    app->getProject()->forceComputeInputDependentDataOnAllTrees();
    ASSERT_FALSE(consumer->isInputRelatedDataDirty());
    ASSERT_FALSE(below->isInputRelatedDataDirty());
    consumer->markAllInputRelatedDataDirty();
    below->markAllInputRelatedDataDirty();

    group->forceComputeInputDependentDataOnAllTrees();
    EXPECT_FALSE(inner->isInputRelatedDataDirty());
    EXPECT_FALSE(consumer->isInputRelatedDataDirty());
    EXPECT_FALSE(below->isInputRelatedDataDirty());
}

TEST_F(GraphScalingConnectTest, RefreshingABuilderRefreshesItsDirtyResultNodesFirst)
{
    const AppInstancePtr app = getApp();
    CreateNodeArgs args(PLUGINID_NATRON_GEOKERNELGRAPH, app->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    NodePtr graph = app->createNode(args);
    ASSERT_TRUE(bool(graph));
    NetworkBuilder* builder = dynamic_cast<NetworkBuilder*>(graph->getEffectInstance().get());
    ASSERT_TRUE(builder != NULL);
    const std::vector<NodePtr> results = builder->getResultNodes();
    ASSERT_FALSE(results.empty());

    app->getProject()->forceComputeInputDependentDataOnAllTrees();
    graph->markAllInputRelatedDataDirty();
    for (const NodePtr& result : results) {
        result->markAllInputRelatedDataDirty();
    }

    // The builder alone is listed: its result nodes are reached only as what it reads.
    Node::refreshInputRelatedDataOf(std::vector<NodePtr>(1, graph));
    EXPECT_FALSE(graph->isInputRelatedDataDirty());
    for (const NodePtr& result : results) {
        EXPECT_FALSE(result->isInputRelatedDataDirty()) << result->getScriptName_mt_safe();
    }
}

TEST_F(GraphScalingConnectTest, AWholeProjectRefreshRefreshesEachNodeOfAChainOfGroupsOnce)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> all;
    buildGroupChain(app, 12, &all);
    if (HasFatalFailure()) {
        return;
    }
    NodesList nodes;
    app->getProject()->getNodes_recursive(nodes, true);
    ASSERT_EQ(all.size(), nodes.size());

    // Every group's Output is a tree root whose consumers are below every later group, so a
    // refresh per tree would refresh what is below each group once per group above it.
    const std::vector<NodePtr> refreshed = withoutContainers(all);
    EXPECT_EQ((U64)refreshed.size(), refreshesOfAWholeProjectRefresh(app, refreshed));
}

TEST_F(GraphScalingConnectTiming, AWholeProjectRefreshTakesTimeInProportionToAChainOfGroups)
{
    const AppInstancePtr app = getApp();
    std::vector<NodePtr> nodes;
    buildGroupChain(app, 30, &nodes);
    if (HasFatalFailure()) {
        return;
    }
    const double shortChain = fastestWholeProjectRefreshSeconds(app);

    app->getProject()->reset(false, true);
    nodes.clear();
    buildGroupChain(app, 60, &nodes);
    if (HasFatalFailure()) {
        return;
    }
    const double longChain = fastestWholeProjectRefreshSeconds(app);

    // A loose bound against a refresh growing faster than the graph, not a benchmark: a refresh
    // per group's tree grows with the square of the chain, four times over when it doubles. The
    // millisecond absorbs timer and scheduler noise at these sizes.
    EXPECT_LT(longChain, 2.5 * shortChain + 0.001) << "30 groups: " << shortChain << " s, 60 groups: " << longChain << " s";
}
