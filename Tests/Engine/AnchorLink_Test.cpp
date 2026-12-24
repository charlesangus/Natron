// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "RenderBothWays.h"

#include "Engine/Anchor.h"
#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

class AnchorLinkTest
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

    NodePtr createIn(const char* pluginID,
                     const NodeCollectionPtr& parent)
    {
        CreateNodeArgs args(pluginID, parent);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);

        return getApp()->createNode(args);
    }

    NodePtr createAtRoot(const char* pluginID)
    {
        return createIn(pluginID, getApp()->getProject());
    }

    bool connect(const NodePtr& input,
                 const NodePtr& output)
    {
        return getApp()->getProject()->connectNodes(0, input, output);
    }

    static std::string stringKnob(const NodePtr& node,
                                  const char* name)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));

        return knob ? knob->getValue() : std::string();
    }

    void expectSameImage(const NodePtr& expected,
                         const NodePtr& actual)
    {
        const std::list<ImageLayerDesc> rgba(1, ImageLayerDesc::getRGBAComponents());
        const RectI window(0, 0, 8, 8);
        std::vector<RenderedPlane> want;
        std::vector<RenderedPlane> got;
        std::string error;

        ASSERT_TRUE(renderNodePlanesDirect(expected, 1., ViewIdx(0), 0, window, rgba, &want, &error, true)) << error;
        ASSERT_TRUE(renderNodePlanesDirect(actual, 1., ViewIdx(0), 0, window, rgba, &got, &error, true)) << error;
        ASSERT_EQ(1u, want.size());
        ASSERT_EQ(1u, got.size());
        EXPECT_EQ(want[0].channels, got[0].channels);
        ASSERT_EQ(want[0].pixels.size(), got[0].pixels.size());
        EXPECT_TRUE(want[0].pixels == got[0].pixels);

        bool anyNonZero = false;
        for (float v : want[0].pixels) {
            anyNonZero = anyNonZero || (v != 0.f);
        }
        EXPECT_TRUE(anyNonZero);
    }
};

} // namespace

TEST_F(AnchorLinkTest, AllThreeNodesCreate)
{
    EXPECT_NE(createAtRoot(PLUGINID_NATRON_ANCHOR), nullptr);
    EXPECT_NE(createAtRoot(PLUGINID_NATRON_LINK), nullptr);
    EXPECT_NE(createAtRoot(PLUGINID_NATRON_LOCALLINK), nullptr);
}

TEST_F(AnchorLinkTest, AnchorAndLinkPassTheImageThrough)
{
    NodePtr reader = createWorkingSpaceRead(std::string(NATRON_TESTS_FIXTURES_DIR "/flat-rgba-only.exr"));
    ASSERT_NE(reader, nullptr);
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_NE(local, nullptr);

    ASSERT_TRUE(connect(reader, anchor));
    ASSERT_TRUE(connect(anchor, link));
    ASSERT_TRUE(connect(reader, local));

    expectSameImage(reader, link);
    expectSameImage(reader, local);
}

TEST_F(AnchorLinkTest, ALinkRefusesAnythingButAnAnchor)
{
    NodePtr constant = createAtRoot(PLUGINID_NATRON_CONSTANT);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_NE(local, nullptr);

    EXPECT_EQ(Node::eCanConnectInput_linkRefused, link->canConnectInput(constant, 0));
    EXPECT_FALSE(connect(constant, link));
    EXPECT_TRUE(link->getRealInput(0) == nullptr);

    EXPECT_EQ(Node::eCanConnectInput_ok, local->canConnectInput(constant, 0));
    EXPECT_TRUE(connect(constant, local));
    EXPECT_EQ(constant, local->getRealInput(0));
}

TEST_F(AnchorLinkTest, LinksRefuseASourceInAnotherGroup)
{
    NodePtr groupNode = createAtRoot(PLUGINID_NATRON_GROUP);
    ASSERT_NE(groupNode, nullptr);
    NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(groupNode->getEffectInstance());
    ASSERT_NE(group, nullptr);
    NodePtr inner = createIn(PLUGINID_NATRON_ANCHOR, group);
    NodePtr innerConstant = createIn(PLUGINID_NATRON_CONSTANT, group);
    ASSERT_NE(inner, nullptr);
    ASSERT_NE(innerConstant, nullptr);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    ASSERT_NE(link, nullptr);
    ASSERT_NE(local, nullptr);

    EXPECT_EQ(Node::eCanConnectInput_linkRefused, link->canConnectInput(inner, 0));
    EXPECT_FALSE(connect(inner, link));
    EXPECT_EQ(Node::eCanConnectInput_linkRefused, local->canConnectInput(innerConstant, 0));
    EXPECT_FALSE(connect(innerConstant, local));
}

TEST_F(AnchorLinkTest, ALinkTakesItsAnchorsIdAndName)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);

    const std::string id = stringKnob(anchor, kAnchorParamAnchorId);
    EXPECT_FALSE(id.empty());
    EXPECT_TRUE(stringKnob(link, kAnchorParamAnchorId).empty());

    ASSERT_TRUE(connect(anchor, link));
    EXPECT_EQ(id, stringKnob(link, kAnchorParamAnchorId));
    EXPECT_EQ(anchor->getLabel_mt_safe(), stringKnob(link, kLinkParamAnchorName));
}

TEST_F(AnchorLinkTest, TheAnchorIdSurvivesASaveAndLoad)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_TRUE(connect(anchor, link));

    const std::string anchorName = anchor->getScriptName();
    const std::string linkName = link->getScriptName();
    const std::string id = stringKnob(anchor, kAnchorParamAnchorId);
    ASSERT_FALSE(id.empty());

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("anchor-link.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));

    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    NodePtr anchor2 = project->getNodeByName(anchorName);
    NodePtr link2 = project->getNodeByName(linkName);
    ASSERT_NE(anchor2, nullptr);
    ASSERT_NE(link2, nullptr);
    EXPECT_EQ(id, stringKnob(anchor2, kAnchorParamAnchorId));
    EXPECT_EQ(id, stringKnob(link2, kAnchorParamAnchorId));
    EXPECT_EQ(anchor2, link2->getRealInput(0));
}
