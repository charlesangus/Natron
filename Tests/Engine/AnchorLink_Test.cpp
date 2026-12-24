// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <list>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "RenderBothWays.h"

#include "Engine/Anchor.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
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

namespace {
const char kArrowPrefix[] = "\xE2\x86\x92 ";
}

TEST_F(AnchorLinkTest, ALinkFollowsItsAnchorsNameAndColour)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_TRUE(connect(anchor, link));
    EXPECT_EQ(std::string(kArrowPrefix) + anchor->getLabel_mt_safe(), stringKnob(link, kUserLabelKnobName));

    anchor->setScriptName("Plate");
    ASSERT_EQ(std::string("Plate"), anchor->getLabel_mt_safe());
    EXPECT_EQ(std::string("Plate"), stringKnob(link, kLinkParamAnchorName));
    EXPECT_EQ(std::string(kArrowPrefix) + "Plate", stringKnob(link, kUserLabelKnobName));

    anchor->setColor(0.25, 0.5, 0.75);
    ASSERT_TRUE(link->hasUserColor());
    double r = 0., g = 0., b = 0.;
    link->getUserColor(&r, &g, &b);
    EXPECT_EQ(0.25, r);
    EXPECT_EQ(0.5, g);
    EXPECT_EQ(0.75, b);

    anchor->resetColor();
    EXPECT_FALSE(link->hasUserColor());
}

TEST_F(AnchorLinkTest, ALocalLinkFollowsItsSourcesName)
{
    NodePtr constant = createAtRoot(PLUGINID_NATRON_CONSTANT);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(local, nullptr);
    ASSERT_TRUE(connect(constant, local));
    EXPECT_EQ("Local: " + constant->getLabel_mt_safe(), stringKnob(local, kUserLabelKnobName));

    constant->setScriptName("Backdrop_Colour");
    ASSERT_EQ(std::string("Backdrop_Colour"), constant->getLabel_mt_safe());
    EXPECT_EQ(std::string("Local: Backdrop_Colour"), stringKnob(local, kUserLabelKnobName));
}

TEST_F(AnchorLinkTest, DeletingTheAnchorWarnsTheLinkAndUndoingClearsIt)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_TRUE(connect(anchor, link));

    const std::string id = stringKnob(anchor, kAnchorParamAnchorId);
    const std::string name = anchor->getLabel_mt_safe();
    EXPECT_FALSE(link->hasPersistentMessage());

    anchor->deactivate();
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
    EXPECT_EQ(id, stringKnob(link, kAnchorParamAnchorId));
    EXPECT_EQ(name, stringKnob(link, kLinkParamAnchorName));
    ASSERT_TRUE(link->hasPersistentMessage());
    QString message;
    int type = 0;
    link->getPersistentMessage(&message, &type, false);
    EXPECT_EQ(QString::fromUtf8("Anchor ") + QString::fromStdString(name) + QString::fromUtf8(" no longer exists"), message);
    EXPECT_EQ((int)eMessageTypeWarning, type);

    anchor->activate();
    EXPECT_EQ(anchor, link->getRealInput(0));
    EXPECT_FALSE(link->hasPersistentMessage());
    EXPECT_EQ(id, stringKnob(link, kAnchorParamAnchorId));
}

TEST_F(AnchorLinkTest, DeletingALocalLinksSourceWarnsIt)
{
    NodePtr constant = createAtRoot(PLUGINID_NATRON_CONSTANT);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(local, nullptr);
    ASSERT_TRUE(connect(constant, local));
    const QString name = QString::fromStdString(constant->getLabel_mt_safe());

    constant->deactivate();
    ASSERT_TRUE(local->hasPersistentMessage());
    QString message;
    int type = 0;
    local->getPersistentMessage(&message, &type, false);
    EXPECT_EQ(QString::fromUtf8("Source ") + name + QString::fromUtf8(" no longer exists"), message);

    constant->activate();
    EXPECT_FALSE(local->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, DeletingAFedSourceOrphansItsLinksInsteadOfBridgingThem)
{
    NodePtr constant = createAtRoot(PLUGINID_NATRON_CONSTANT);
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    NodePtr dot = createAtRoot(PLUGINID_NATRON_DOT);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_NE(dot, nullptr);
    ASSERT_NE(local, nullptr);
    ASSERT_TRUE(connect(constant, anchor));
    ASSERT_TRUE(connect(anchor, link));
    ASSERT_TRUE(connect(constant, dot));
    ASSERT_TRUE(connect(dot, local));

    anchor->deactivate();
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
    EXPECT_TRUE(link->hasPersistentMessage());
    dot->deactivate();
    EXPECT_TRUE(local->getRealInput(0) == nullptr);
    EXPECT_TRUE(local->hasPersistentMessage());

    anchor->activate();
    dot->activate();
    EXPECT_EQ(anchor, link->getRealInput(0));
    EXPECT_EQ(dot, local->getRealInput(0));
    EXPECT_FALSE(link->hasPersistentMessage());
    EXPECT_FALSE(local->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, AnAnchorWithoutAnInputWarnsNothingAndADisconnectedLinkSaysSo)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_TRUE(connect(anchor, link));
    EXPECT_FALSE(anchor->hasPersistentMessage());

    link->disconnectInput(0);
    ASSERT_TRUE(link->hasPersistentMessage());
    QString message;
    int type = 0;
    link->getPersistentMessage(&message, &type, false);
    EXPECT_EQ(QString::fromUtf8("Anchor ") + QString::fromStdString(anchor->getLabel_mt_safe()) + QString::fromUtf8(" is disconnected"), message);

    ASSERT_TRUE(connect(anchor, link));
    EXPECT_FALSE(link->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, ADuplicateAnchorNameIsRefusedAndTheNameKept)
{
    NodePtr first = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr second = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    first->setScriptName("Plate");
    ASSERT_EQ(std::string("Plate"), first->getLabel_mt_safe());

    const std::string before = second->getLabel_mt_safe();
    EXPECT_THROW(second->setScriptName("Plate"), std::runtime_error);
    EXPECT_EQ(before, second->getLabel_mt_safe());
    EXPECT_EQ(std::string("Plate"), first->getLabel_mt_safe());
}

TEST_F(AnchorLinkTest, ANewAnchorAdoptsTheOrphanedLinksOfTheSameName)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    anchor->setScriptName("Plate");
    ASSERT_TRUE(connect(anchor, link));
    const std::string oldId = stringKnob(anchor, kAnchorParamAnchorId);

    anchor->deactivate();
    ASSERT_TRUE(link->getRealInput(0) == nullptr);

    NodePtr replacement = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(replacement, nullptr);
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
    replacement->setScriptName("Plate");
    ASSERT_EQ(std::string("Plate"), replacement->getLabel_mt_safe());

    const std::string newId = stringKnob(replacement, kAnchorParamAnchorId);
    ASSERT_FALSE(newId.empty());
    EXPECT_NE(oldId, newId);
    EXPECT_EQ(replacement, link->getRealInput(0));
    EXPECT_EQ(newId, stringKnob(link, kAnchorParamAnchorId));
    EXPECT_FALSE(link->hasPersistentMessage());

    replacement->deactivate();
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
    EXPECT_TRUE(link->hasPersistentMessage());
    EXPECT_EQ(std::string("Plate"), stringKnob(link, kLinkParamAnchorName));
}

TEST_F(AnchorLinkTest, AnAnchorInAnotherGroupAdoptsNothing)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    anchor->setScriptName("Plate");
    ASSERT_TRUE(connect(anchor, link));
    anchor->deactivate();

    NodePtr groupNode = createAtRoot(PLUGINID_NATRON_GROUP);
    ASSERT_NE(groupNode, nullptr);
    NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(groupNode->getEffectInstance());
    ASSERT_NE(group, nullptr);
    NodePtr inner = createIn(PLUGINID_NATRON_ANCHOR, group);
    ASSERT_NE(inner, nullptr);
    inner->setScriptName("Plate");
    ASSERT_EQ(std::string("Plate"), inner->getLabel_mt_safe());

    EXPECT_TRUE(link->getRealInput(0) == nullptr);
}

TEST_F(AnchorLinkTest, ARenamedAnchorAdoptsTheOrphanedLinksOfTheNewName)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    anchor->setScriptName("Plate");
    ASSERT_TRUE(connect(anchor, link));
    anchor->deactivate();

    NodePtr other = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(other, nullptr);
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
    other->setScriptName("Plate");
    EXPECT_EQ(other, link->getRealInput(0));
    EXPECT_EQ(stringKnob(other, kAnchorParamAnchorId), stringKnob(link, kAnchorParamAnchorId));
}

TEST(AnchorStem, StripsTheDirectoryAndTheExtension)
{
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("/shots/sh010/plate.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate"));
}

TEST(AnchorStem, StripsFrameTokens)
{
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate.####.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate_###.dpx"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate.%04d.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate.%d.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate.$F4.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate.$F.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate.1001.exr"));
}

TEST(AnchorStem, StripsATrailingVersion)
{
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate_v003.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate.v12.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("/a/plate_v003.####.exr"));
    EXPECT_EQ(std::string("plate"), Anchor::stemFromPath("plate_v3.%04d.exr"));
}

TEST(AnchorStem, KeepsWhatIsNotAToken)
{
    EXPECT_EQ(std::string("plate_vfx"), Anchor::stemFromPath("plate_vfx.exr"));
    EXPECT_EQ(std::string("shot010_plate"), Anchor::stemFromPath("shot010_plate.exr"));
    EXPECT_EQ(std::string("1001"), Anchor::stemFromPath("1001"));
}

TEST_F(AnchorLinkTest, ASourceWithNoFileIsNamedAfterItsLabel)
{
    NodePtr constant = createAtRoot(PLUGINID_NATRON_CONSTANT);
    ASSERT_NE(constant, nullptr);
    constant->setScriptName("Sky");
    ASSERT_EQ(std::string("Sky"), constant->getLabel_mt_safe());
    EXPECT_EQ(std::string("Sky_2"), Anchor::suggestName(constant));
}

TEST_F(AnchorLinkTest, ASourceWithAFileIsNamedAfterTheFileStem)
{
    NodePtr reader = createWorkingSpaceRead(std::string(NATRON_TESTS_FIXTURES_DIR "/flat-rgba-only.exr"));
    ASSERT_NE(reader, nullptr);
    EXPECT_EQ(NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly("flat-rgba-only"), Anchor::suggestName(reader));
}

TEST_F(AnchorLinkTest, TheSmallestContainingBackdropPrefixesTheName)
{
    NodePtr outer = createAtRoot(PLUGINID_NATRON_BACKDROP);
    NodePtr inner = createAtRoot(PLUGINID_NATRON_BACKDROP);
    NodePtr elsewhere = createAtRoot(PLUGINID_NATRON_BACKDROP);
    NodePtr source = createAtRoot(PLUGINID_NATRON_CONSTANT);
    ASSERT_NE(outer, nullptr);
    ASSERT_NE(inner, nullptr);
    ASSERT_NE(elsewhere, nullptr);
    ASSERT_NE(source, nullptr);
    outer->setScriptName("Outer");
    inner->setScriptName("Inner");
    elsewhere->setScriptName("Elsewhere");
    source->setScriptName("Sky");

    source->setPosition(120., 120.);
    source->setSize(20., 20.);
    outer->setPosition(0., 0.);
    outer->setSize(1000., 1000.);
    elsewhere->setPosition(2000., 2000.);
    elsewhere->setSize(10., 10.);
    inner->setPosition(100., 100.);
    inner->setSize(200., 200.);

    EXPECT_EQ(std::string("Inner_Sky"), Anchor::suggestName(source));

    inner->setPosition(500., 500.);
    EXPECT_EQ(std::string("Outer_Sky"), Anchor::suggestName(source));

    outer->setPosition(5000., 5000.);
    EXPECT_EQ(std::string("Sky_2"), Anchor::suggestName(source));
}

TEST_F(AnchorLinkTest, ASuggestedNameIsMadeUniqueAmongTheGroupsNodes)
{
    NodePtr source = createAtRoot(PLUGINID_NATRON_CONSTANT);
    ASSERT_NE(source, nullptr);
    source->setScriptName("Sky");
    EXPECT_EQ(std::string("Sky_2"), Anchor::suggestName(source));

    NodePtr taken = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(taken, nullptr);
    taken->setScriptName("Sky_2");
    EXPECT_EQ(std::string("Sky_3"), Anchor::suggestName(source));
}
