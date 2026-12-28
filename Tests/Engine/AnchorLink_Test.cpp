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
#include "Engine/Link.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

#include "Serialization/NodeSerialization.h"
#include "Serialization/Yaml/ClipboardYaml.h"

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

    static Serialization::NodeSerializationPtr serialize(const NodePtr& source)
    {
        Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();
        source->toSerialization(serialization.get());

        return serialization;
    }

    // What the node graph's paste and duplicate do with a copied node, short of restoring its
    // connections.
    NodePtr pasteCopyOf(const NodePtr& source)
    {
        return pasteSerialization(serialize(source), source->getGroup(), false);
    }

    NodePtr pasteSerialization(const Serialization::NodeSerializationPtr& serialization,
                               const NodeCollectionPtr& group,
                               bool freshAnchorId)
    {
        CreateNodeArgs args(serialization->pluginID, group);
        args.setProperty<bool>(kCreateNodeArgsPropFreshAnchorId, freshAnchorId);
        args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, serialization);
        args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMajorVersion, 0);
        args.setProperty<int>(kCreateNodeArgsPropPluginVersion, serialization->pluginMinorVersion, 1);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);

        return getApp()->createNode(args);
    }

    bool saveAndReload(const QTemporaryDir& tmp)
    {
        ProjectPtr project = getApp()->getProject();
        const QString dirPath = tmp.path() + QLatin1Char('/');
        const QString fileName = QString::fromUtf8("anchor-link.ntpz");
        QString savedFilePath;

        if (!project->saveProject(dirPath, fileName, &savedFilePath)) {
            return false;
        }
        project->reset(false, true);

        return project->loadProject(dirPath, fileName);
    }

    static void setStringKnob(const NodePtr& node,
                              const char* name,
                              const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));

        if (knob) {
            knob->setValue(value);
        }
    }

    static QString persistentMessage(const NodePtr& node)
    {
        QString message;
        int type = 0;

        node->getPersistentMessage(&message, &type, false);

        return message;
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

namespace {
void
setBoolKnob(const NodePtr& node,
            const char* name,
            bool value)
{
    KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));

    if (knob) {
        knob->setValue(value);
    }
}
} // namespace

TEST(AnchorPlainText, DropsTheMarkupAndDecodesEntities)
{
    EXPECT_EQ(std::string("Plate & Roto"), Anchor::plainText("<font size=\"111\" face=\"Droid Sans\">Plate &amp; Roto</font>"));
    EXPECT_EQ(std::string("a < b"), Anchor::plainText("a &lt; b"));
    EXPECT_EQ(std::string("Two Lines"), Anchor::plainText("Two<br>Lines"));
    EXPECT_EQ(std::string("Spaced"), Anchor::plainText("  Spaced \n "));
    EXPECT_EQ(std::string(), Anchor::plainText("<font size=\"33\" face=\"Droid Sans\"></font>"));
}

TEST_F(AnchorLinkTest, ALinkTakesALabelledDotOnlyOnceItIsADotAnchor)
{
    NodePtr dot = createAtRoot(PLUGINID_NATRON_DOT);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(dot, nullptr);
    ASSERT_NE(link, nullptr);
    setStringKnob(dot, kUserLabelKnobName, "<font size=\"111\" face=\"Droid Sans\">Plate</font>");

    EXPECT_FALSE(Anchor::isAnchor(dot));
    EXPECT_EQ(Node::eCanConnectInput_linkRefused, link->canConnectInput(dot, 0));

    setBoolKnob(dot, kDotParamDotAnchor, true);
    ASSERT_TRUE(Anchor::isDotAnchor(dot));
    EXPECT_TRUE(Anchor::isAnchor(dot));
    EXPECT_FALSE(stringKnob(dot, kAnchorParamAnchorId).empty());
    EXPECT_EQ(std::string("Plate"), Anchor::anchorName(dot));
    ASSERT_TRUE(connect(dot, link));
    EXPECT_EQ(stringKnob(dot, kAnchorParamAnchorId), stringKnob(link, kAnchorParamAnchorId));
    EXPECT_EQ(std::string("Plate"), stringKnob(link, kLinkParamAnchorName));
}

TEST_F(AnchorLinkTest, ALinkFollowsItsDotAnchorsLabelAndColour)
{
    NodePtr dot = createAtRoot(PLUGINID_NATRON_DOT);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(dot, nullptr);
    ASSERT_NE(link, nullptr);
    setStringKnob(dot, kUserLabelKnobName, "Plate");
    setBoolKnob(dot, kDotParamDotAnchor, true);
    ASSERT_TRUE(connect(dot, link));
    EXPECT_EQ(std::string(kArrowPrefix) + "Plate", stringKnob(link, kUserLabelKnobName));

    const std::string scriptName = dot->getScriptName_mt_safe();
    setStringKnob(dot, kUserLabelKnobName, "<font size=\"66\" face=\"Droid Sans\">Clean Plate</font>");
    EXPECT_EQ(std::string("Clean Plate"), stringKnob(link, kLinkParamAnchorName));
    EXPECT_EQ(std::string(kArrowPrefix) + "Clean Plate", stringKnob(link, kUserLabelKnobName));
    EXPECT_EQ(scriptName, dot->getScriptName_mt_safe());

    dot->setColor(0.25, 0.5, 0.75);
    ASSERT_TRUE(link->hasUserColor());
    double r = 0., g = 0., b = 0.;
    link->getUserColor(&r, &g, &b);
    EXPECT_EQ(0.25, r);
    EXPECT_EQ(0.5, g);
    EXPECT_EQ(0.75, b);
}

TEST_F(AnchorLinkTest, ADotPromotedToADotAnchorAdoptsTheOrphanedLinksOfItsLabel)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    anchor->setScriptName("Plate");
    ASSERT_TRUE(connect(anchor, link));
    anchor->deactivate();
    ASSERT_TRUE(link->getRealInput(0) == nullptr);

    NodePtr dot = createAtRoot(PLUGINID_NATRON_DOT);
    ASSERT_NE(dot, nullptr);
    setStringKnob(dot, kUserLabelKnobName, "Plate");
    EXPECT_TRUE(link->getRealInput(0) == nullptr);

    setBoolKnob(dot, kDotParamDotAnchor, true);
    EXPECT_EQ(dot, link->getRealInput(0));
    EXPECT_FALSE(link->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, AnOrphanedLinkReconnectsToADotAnchorByName)
{
    NodePtr dot = createAtRoot(PLUGINID_NATRON_DOT);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(dot, nullptr);
    ASSERT_NE(link, nullptr);
    setStringKnob(dot, kUserLabelKnobName, "<font size=\"33\" face=\"Droid Sans\">Plate</font>");
    setBoolKnob(dot, kDotParamDotAnchor, true);
    setStringKnob(link, kLinkParamAnchorName, "Plate");

    EXPECT_TRUE(Link::reconnectToAnchor(link));
    EXPECT_EQ(dot, link->getRealInput(0));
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

TEST(AnchorStem, KeepsAShotOrElementNumberAfterAnUnderscore)
{
    EXPECT_EQ(std::string("shot_010"), Anchor::stemFromPath("shot_010.exr"));
    EXPECT_EQ(std::string("plate_2"), Anchor::stemFromPath("plate_2.exr"));
    EXPECT_EQ(std::string("shot_010"), Anchor::stemFromPath("shot_010.1001.exr"));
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
    EXPECT_EQ(std::string("Sky_2"), Anchor::suggestName(constant, Anchor::smallestBackdropContaining(constant)));
}

TEST_F(AnchorLinkTest, ASourceWithAFileIsNamedAfterTheFileStem)
{
    NodePtr reader = createWorkingSpaceRead(std::string(NATRON_TESTS_FIXTURES_DIR "/flat-rgba-only.exr"));
    ASSERT_NE(reader, nullptr);
    EXPECT_EQ(NATRON_NAMESPACE::NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly("flat-rgba-only"), Anchor::suggestName(reader, Anchor::smallestBackdropContaining(reader)));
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

    EXPECT_EQ(std::string("Inner_Sky"), Anchor::suggestName(source, Anchor::smallestBackdropContaining(source)));

    inner->setPosition(500., 500.);
    EXPECT_EQ(std::string("Outer_Sky"), Anchor::suggestName(source, Anchor::smallestBackdropContaining(source)));

    outer->setPosition(5000., 5000.);
    EXPECT_EQ(std::string("Sky_2"), Anchor::suggestName(source, Anchor::smallestBackdropContaining(source)));
}

TEST_F(AnchorLinkTest, ABackdropPrefixesItsLabelRatherThanItsName)
{
    NodePtr backdrop = createAtRoot(PLUGINID_NATRON_BACKDROP);
    NodePtr source = createAtRoot(PLUGINID_NATRON_CONSTANT);
    ASSERT_NE(backdrop, nullptr);
    ASSERT_NE(source, nullptr);
    backdrop->setScriptName("Backdrop1");
    source->setScriptName("Sky");
    backdrop->setPosition(0., 0.);
    backdrop->setSize(1000., 1000.);
    source->setPosition(120., 120.);
    source->setSize(20., 20.);

    setStringKnob(backdrop, "Label", "Plates");
    EXPECT_EQ(std::string("Plates"), Anchor::backdropLabel(backdrop));
    EXPECT_EQ(std::string("Plates_Sky"), Anchor::suggestName(source, Anchor::smallestBackdropContaining(source)));
    EXPECT_EQ(std::string("Plates_Sky"), Anchor::suggestName(source, backdrop));

    setStringKnob(backdrop, "Label", "<font size=\"20\" face=\"Droid Sans\"><b>Clean  Plates</b>\nfor shot 10</font>");
    EXPECT_EQ(std::string("Clean_Plates_Sky"), Anchor::suggestName(source, Anchor::smallestBackdropContaining(source)));

    setStringKnob(backdrop, "Label", std::string());
    setStringKnob(backdrop, kUserLabelKnobName, "Roto");
    EXPECT_EQ(std::string("Roto_Sky"), Anchor::suggestName(source, Anchor::smallestBackdropContaining(source)));

    setStringKnob(backdrop, kUserLabelKnobName, "<font size=\"11\" face=\"Droid Sans\"></font>");
    EXPECT_EQ(std::string("Backdrop1_Sky"), Anchor::suggestName(source, Anchor::smallestBackdropContaining(source)));

    EXPECT_EQ(std::string("Sky_2"), Anchor::suggestName(source, NodePtr()));
}

TEST(AnchorPlainText, TheFirstLineSkipsEmptyLinesAndTheDocumentHead)
{
    EXPECT_EQ(std::string("Plates"), Anchor::firstPlainLine("Plates\nSecond"));
    EXPECT_EQ(std::string("Plates"), Anchor::firstPlainLine("\n  \n  Plates  \nSecond"));
    EXPECT_EQ(std::string("Plates"), Anchor::firstPlainLine("<font size=\"20\">Plates<br>Second</font>"));
    EXPECT_EQ(std::string("Plates & Roto"), Anchor::firstPlainLine("<p></p><p>Plates &amp; Roto</p><p>Second</p>"));
    EXPECT_EQ(std::string("Plates"),
              Anchor::firstPlainLine("<html><head><style type=\"text/css\">\np, li { white-space: pre-wrap; }\n</style></head>"
                                     "<body><p>Plates</p></body></html>"));
    EXPECT_EQ(std::string(), Anchor::firstPlainLine("<font size=\"33\"></font>"));
}

TEST_F(AnchorLinkTest, ABackdropContainsANodeWhenItHoldsTheNodesCentre)
{
    NodePtr outer = createAtRoot(PLUGINID_NATRON_BACKDROP);
    NodePtr inner = createAtRoot(PLUGINID_NATRON_BACKDROP);
    NodePtr source = createAtRoot(PLUGINID_NATRON_CONSTANT);
    ASSERT_NE(outer, nullptr);
    ASSERT_NE(inner, nullptr);
    ASSERT_NE(source, nullptr);
    outer->setPosition(0., 0.);
    outer->setSize(1000., 1000.);
    inner->setPosition(100., 100.);
    inner->setSize(200., 200.);

    // Overlapping the inner Backdrop's right edge with its centre still inside.
    source->setPosition(250., 150.);
    source->setSize(80., 30.);
    EXPECT_EQ(inner, Anchor::smallestBackdropContaining(source));

    // Overlapping the edge with its centre outside.
    source->setPosition(280., 150.);
    EXPECT_EQ(outer, Anchor::smallestBackdropContaining(source));

    source->setPosition(5000., 5000.);
    EXPECT_EQ(nullptr, Anchor::smallestBackdropContaining(source));

    const NodeCollectionPtr group = source->getGroup();
    EXPECT_EQ(inner, Anchor::smallestBackdropContainingPoint(group, 200., 200.));
    EXPECT_EQ(outer, Anchor::smallestBackdropContainingPoint(group, 200., 200., inner));
    EXPECT_EQ(outer, Anchor::smallestBackdropContainingPoint(group, 300., 200.));
    EXPECT_EQ(nullptr, Anchor::smallestBackdropContainingPoint(group, -1., 200.));
}

TEST_F(AnchorLinkTest, ASuggestedNameIsMadeUniqueAmongTheGroupsNodes)
{
    NodePtr source = createAtRoot(PLUGINID_NATRON_CONSTANT);
    ASSERT_NE(source, nullptr);
    source->setScriptName("Sky");
    EXPECT_EQ(std::string("Sky_2"), Anchor::suggestName(source, Anchor::smallestBackdropContaining(source)));

    NodePtr taken = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(taken, nullptr);
    taken->setScriptName("Sky_2");
    EXPECT_EQ(std::string("Sky_3"), Anchor::suggestName(source, Anchor::smallestBackdropContaining(source)));
}

TEST_F(AnchorLinkTest, AnAnchorCreatedWithAnOrphansNameAdoptsItWithoutARename)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    anchor->setScriptName("Plate");
    ASSERT_TRUE(connect(anchor, link));
    anchor->deactivate();
    ASSERT_TRUE(link->getRealInput(0) == nullptr);

    CreateNodeArgs args(PLUGINID_NATRON_ANCHOR, getApp()->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, "Plate");
    NodePtr replacement = getApp()->createNode(args);
    ASSERT_NE(replacement, nullptr);
    ASSERT_EQ(std::string("Plate"), replacement->getScriptName());

    EXPECT_EQ(replacement, link->getRealInput(0));
    EXPECT_EQ(stringKnob(replacement, kAnchorParamAnchorId), stringKnob(link, kAnchorParamAnchorId));
    EXPECT_FALSE(link->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, ALinkSavedOrphanedReloadsOrphaned)
{
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(link, nullptr);
    setStringKnob(link, kAnchorParamAnchorId, "lost-id");
    setStringKnob(link, kLinkParamAnchorName, "Plate");
    const std::string linkName = link->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));

    NodePtr reloaded = getApp()->getProject()->getNodeByName(linkName);
    ASSERT_NE(reloaded, nullptr);
    EXPECT_TRUE(reloaded->getRealInput(0) == nullptr);
    EXPECT_EQ(std::string("lost-id"), stringKnob(reloaded, kAnchorParamAnchorId));
    EXPECT_EQ(std::string("Plate"), stringKnob(reloaded, kLinkParamAnchorName));
    ASSERT_TRUE(reloaded->hasPersistentMessage());
    EXPECT_EQ(QString::fromUtf8("Anchor Plate no longer exists"), persistentMessage(reloaded));

    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(anchor, nullptr);
    anchor->setScriptName("Plate");
    EXPECT_EQ(anchor, reloaded->getRealInput(0));
    EXPECT_FALSE(reloaded->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, AReloadedLinkFollowsItsAnchorsRename)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_TRUE(connect(anchor, link));
    const std::string anchorName = anchor->getScriptName();
    const std::string linkName = link->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));

    NodePtr anchor2 = getApp()->getProject()->getNodeByName(anchorName);
    NodePtr link2 = getApp()->getProject()->getNodeByName(linkName);
    ASSERT_NE(anchor2, nullptr);
    ASSERT_NE(link2, nullptr);
    ASSERT_EQ(anchor2, link2->getRealInput(0));
    EXPECT_FALSE(link2->hasPersistentMessage());

    anchor2->setScriptName("Renamed");
    EXPECT_EQ(std::string("Renamed"), stringKnob(link2, kLinkParamAnchorName));
    EXPECT_EQ(std::string(kArrowPrefix) + "Renamed", stringKnob(link2, kUserLabelKnobName));
}

TEST_F(AnchorLinkTest, RestoringAnOrphanStateUndoesAnAdoption)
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

    Link* effect = dynamic_cast<Link*>(link->getEffectInstance().get());
    ASSERT_NE(effect, nullptr);
    const Link::OrphanState state = effect->getOrphanState();
    EXPECT_EQ(oldId, state.anchorId);
    EXPECT_EQ(std::string("Plate"), state.anchorName);

    NodePtr other = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(other, nullptr);
    other->setScriptName("Plate");
    ASSERT_EQ(other, link->getRealInput(0));
    ASSERT_NE(oldId, stringKnob(link, kAnchorParamAnchorId));

    effect->restoreOrphan(state);
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
    EXPECT_EQ(oldId, stringKnob(link, kAnchorParamAnchorId));
    EXPECT_EQ(std::string("Plate"), stringKnob(link, kLinkParamAnchorName));
    EXPECT_EQ(QString::fromUtf8("Anchor Plate no longer exists"), persistentMessage(link));

    other->setScriptName("Other");
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
    EXPECT_EQ(std::string("Plate"), stringKnob(link, kLinkParamAnchorName));
}

TEST_F(AnchorLinkTest, APastedAnchorTakesAFreshIdAndACutOneKeepsIts)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(anchor, nullptr);
    const std::string id = stringKnob(anchor, kAnchorParamAnchorId);
    ASSERT_FALSE(id.empty());

    NodePtr copy = pasteCopyOf(anchor);
    ASSERT_NE(copy, nullptr);
    const std::string copyId = stringKnob(copy, kAnchorParamAnchorId);
    EXPECT_FALSE(copyId.empty());
    EXPECT_NE(id, copyId);
    EXPECT_EQ(id, stringKnob(anchor, kAnchorParamAnchorId));

    copy->deactivate();
    NodePtr pasted = pasteCopyOf(copy);
    ASSERT_NE(pasted, nullptr);
    EXPECT_EQ(copyId, stringKnob(pasted, kAnchorParamAnchorId));
}

TEST_F(AnchorLinkTest, ALinkPastedAloneReconnectsToItsAnchor)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_TRUE(connect(anchor, link));

    NodePtr copy = pasteCopyOf(link);
    ASSERT_NE(copy, nullptr);
    ignore_result(Link::reconnectToAnchor(copy));
    EXPECT_EQ(anchor, copy->getRealInput(0));
    EXPECT_EQ(stringKnob(anchor, kAnchorParamAnchorId), stringKnob(copy, kAnchorParamAnchorId));
    EXPECT_FALSE(copy->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, ALinkPastedWithoutALiveAnchorStaysOrphaned)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    anchor->setScriptName("Plate");
    ASSERT_TRUE(connect(anchor, link));
    anchor->deactivate();

    NodePtr copy = pasteCopyOf(link);
    ASSERT_NE(copy, nullptr);
    EXPECT_FALSE(Link::reconnectToAnchor(copy));
    EXPECT_TRUE(copy->getRealInput(0) == nullptr);
    EXPECT_EQ(QString::fromUtf8("Anchor Plate no longer exists"), persistentMessage(copy));
}

TEST_F(AnchorLinkTest, ACopiedAnchorTakesAFreshIdEvenWhenItsOriginalIsGone)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(anchor, nullptr);
    const std::string id = stringKnob(anchor, kAnchorParamAnchorId);
    const Serialization::NodeSerializationPtr copied = serialize(anchor);
    EXPECT_EQ(id, Anchor::serializedId(*copied));
    anchor->deactivate();

    NodePtr pasted = pasteSerialization(copied, getApp()->getProject(), true);
    ASSERT_NE(pasted, nullptr);
    EXPECT_FALSE(stringKnob(pasted, kAnchorParamAnchorId).empty());
    EXPECT_NE(id, stringKnob(pasted, kAnchorParamAnchorId));
}

TEST_F(AnchorLinkTest, ACopiedAnchorAndItsLinkShareTheFreshId)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_TRUE(connect(anchor, link));

    NodePtr anchorCopy = pasteSerialization(serialize(anchor), getApp()->getProject(), true);
    NodePtr linkCopy = pasteSerialization(serialize(link), getApp()->getProject(), true);
    ASSERT_NE(anchorCopy, nullptr);
    ASSERT_NE(linkCopy, nullptr);
    ASSERT_TRUE(connect(anchorCopy, linkCopy));
    EXPECT_NE(stringKnob(anchor, kAnchorParamAnchorId), stringKnob(anchorCopy, kAnchorParamAnchorId));
    EXPECT_EQ(stringKnob(anchorCopy, kAnchorParamAnchorId), stringKnob(linkCopy, kAnchorParamAnchorId));
    EXPECT_EQ(anchor, link->getRealInput(0));
}

TEST_F(AnchorLinkTest, ACutAnchorPastedBackKeepsItsIdAndItsLinksFindItByThatId)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    anchor->setScriptName("Plate");
    ASSERT_TRUE(connect(anchor, link));
    const std::string id = stringKnob(anchor, kAnchorParamAnchorId);

    const Serialization::NodeSerializationPtr cut = serialize(anchor);
    anchor->deactivate();
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
    // Only the ID can match, so the adoption below is by ID.
    setStringKnob(link, kLinkParamAnchorName, "SomethingElse");

    NodePtr pasted = pasteSerialization(cut, getApp()->getProject(), false);
    ASSERT_NE(pasted, nullptr);
    EXPECT_EQ(id, stringKnob(pasted, kAnchorParamAnchorId));
    EXPECT_EQ(pasted, link->getRealInput(0));
    EXPECT_FALSE(link->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, ALinkPastedAloneFallsBackToTheAnchorName)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    anchor->setScriptName("Plate");
    ASSERT_TRUE(connect(anchor, link));

    NodePtr copy = pasteCopyOf(link);
    ASSERT_NE(copy, nullptr);
    setStringKnob(copy, kAnchorParamAnchorId, "an-id-from-another-project");
    EXPECT_TRUE(Link::reconnectToAnchor(copy));
    EXPECT_EQ(anchor, copy->getRealInput(0));
    EXPECT_EQ(stringKnob(anchor, kAnchorParamAnchorId), stringKnob(copy, kAnchorParamAnchorId));
    EXPECT_FALSE(copy->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, ALinkPastedAlonePrefersTheAnchorIdToTheName)
{
    NodePtr plate = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr other = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(plate, nullptr);
    ASSERT_NE(other, nullptr);
    ASSERT_NE(link, nullptr);
    plate->setScriptName("Plate");
    other->setScriptName("Other");
    ASSERT_TRUE(connect(plate, link));

    NodePtr copy = pasteCopyOf(link);
    ASSERT_NE(copy, nullptr);
    setStringKnob(copy, kAnchorParamAnchorId, stringKnob(other, kAnchorParamAnchorId));
    EXPECT_TRUE(Link::reconnectToAnchor(copy));
    EXPECT_EQ(other, copy->getRealInput(0));
}

TEST_F(AnchorLinkTest, ALinkPastedIntoAGroupFindsNoAnchorOutsideIt)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    NodePtr groupNode = createAtRoot(PLUGINID_NATRON_GROUP);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_NE(groupNode, nullptr);
    NodeGroupPtr group = std::dynamic_pointer_cast<NodeGroup>(groupNode->getEffectInstance());
    ASSERT_TRUE(group != nullptr);
    ASSERT_TRUE(connect(anchor, link));

    NodePtr copy = pasteSerialization(serialize(link), group, false);
    ASSERT_NE(copy, nullptr);
    EXPECT_FALSE(Link::reconnectToAnchor(copy));
    EXPECT_TRUE(copy->getRealInput(0) == nullptr);
}

TEST_F(AnchorLinkTest, ALocalLinkPastedAloneReconnectsToItsSourceByName)
{
    NodePtr source = createAtRoot(PLUGINID_NATRON_CONSTANT);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(source, nullptr);
    ASSERT_NE(local, nullptr);
    ASSERT_NE(link, nullptr);
    ASSERT_TRUE(connect(source, local));

    NodePtr copy = pasteCopyOf(local);
    ASSERT_NE(copy, nullptr);
    EXPECT_FALSE(Link::reconnectToSource(copy, "NoSuchNode"));
    EXPECT_FALSE(Link::reconnectToSource(link, source->getScriptName()));
    EXPECT_TRUE(Link::reconnectToSource(copy, source->getScriptName()));
    EXPECT_EQ(source, copy->getRealInput(0));
    EXPECT_FALSE(Link::reconnectToSource(copy, source->getScriptName()));
}

TEST_F(AnchorLinkTest, ALocalLinkWhoseSourceIsMissingWarnsUntilConnected)
{
    NodePtr source = createAtRoot(PLUGINID_NATRON_CONSTANT);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    ASSERT_NE(source, nullptr);
    ASSERT_NE(local, nullptr);
    source->setScriptName("Plate");

    Link* effect = dynamic_cast<Link*>(local->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    effect->warnSourceMissing("Gone");
    EXPECT_EQ(QString::fromUtf8("Source Gone no longer exists"), persistentMessage(local));

    source->deactivate();
    EXPECT_FALSE(Link::reconnectToSource(local, "Plate"));
    source->activate();
    EXPECT_TRUE(Link::reconnectToSource(local, "Plate"));
    EXPECT_FALSE(local->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, ALocalLinkSavedOrphanedReloadsWarnedAndReconnectsByName)
{
    NodePtr source = createAtRoot(PLUGINID_NATRON_CONSTANT);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    ASSERT_NE(source, nullptr);
    ASSERT_NE(local, nullptr);
    source->setScriptName("Plate");
    ASSERT_TRUE(connect(source, local));
    EXPECT_EQ(std::string("Plate"), stringKnob(local, kLocalLinkParamSourceName));
    source->setScriptName("Plate2");
    EXPECT_EQ(std::string("Plate2"), stringKnob(local, kLocalLinkParamSourceName));
    source->deactivate();
    ASSERT_TRUE(local->getRealInput(0) == nullptr);
    const std::string localName = local->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));

    NodePtr reloaded = getApp()->getProject()->getNodeByName(localName);
    ASSERT_NE(reloaded, nullptr);
    EXPECT_TRUE(reloaded->getRealInput(0) == nullptr);
    EXPECT_EQ(std::string("Plate2"), stringKnob(reloaded, kLocalLinkParamSourceName));
    ASSERT_TRUE(reloaded->hasPersistentMessage());
    EXPECT_EQ(QString::fromUtf8("Source Plate2 no longer exists"), persistentMessage(reloaded));

    NodePtr replacement = createAtRoot(PLUGINID_NATRON_CONSTANT);
    ASSERT_NE(replacement, nullptr);
    replacement->setScriptName("Plate2");
    EXPECT_TRUE(Link::reconnectToSource(reloaded, stringKnob(reloaded, kLocalLinkParamSourceName)));
    EXPECT_EQ(replacement, reloaded->getRealInput(0));
    EXPECT_FALSE(reloaded->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, ALocalLinkSavedConnectedReloadsWithoutAWarning)
{
    NodePtr source = createAtRoot(PLUGINID_NATRON_CONSTANT);
    NodePtr local = createAtRoot(PLUGINID_NATRON_LOCALLINK);
    ASSERT_NE(source, nullptr);
    ASSERT_NE(local, nullptr);
    ASSERT_TRUE(connect(source, local));
    const std::string sourceName = source->getScriptName();
    const std::string localName = local->getScriptName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(saveAndReload(tmp));

    NodePtr source2 = getApp()->getProject()->getNodeByName(sourceName);
    NodePtr local2 = getApp()->getProject()->getNodeByName(localName);
    ASSERT_NE(source2, nullptr);
    ASSERT_NE(local2, nullptr);
    EXPECT_EQ(source2, local2->getRealInput(0));
    EXPECT_FALSE(local2->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, UndoingARenameThatAdoptedALinkOrphansItAgain)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr adopted = createAtRoot(PLUGINID_NATRON_LINK);
    NodePtr bystander = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(adopted, nullptr);
    ASSERT_NE(bystander, nullptr);
    anchor->setScriptName("Plate");

    Link* adoptedEffect = dynamic_cast<Link*>(adopted->getEffectInstance().get());
    Link* bystanderEffect = dynamic_cast<Link*>(bystander->getEffectInstance().get());
    ASSERT_TRUE(adoptedEffect != nullptr);
    ASSERT_TRUE(bystanderEffect != nullptr);
    Link::OrphanState lost;
    lost.anchorId = "lost-id";
    lost.anchorName = "Renamed";
    adoptedEffect->restoreOrphan(lost);
    Link::OrphanState unrelated;
    unrelated.anchorId = "other-id";
    unrelated.anchorName = "Elsewhere";
    bystanderEffect->restoreOrphan(unrelated);

    LinkAdoptions adoptions;
    adoptions.recordOrphans(anchor);
    anchor->setScriptName("Renamed");
    adoptions.keepAdoptedBy(anchor);
    ASSERT_EQ(anchor, adopted->getRealInput(0));
    EXPECT_TRUE(bystander->getRealInput(0) == nullptr);
    EXPECT_FALSE(adoptions.empty());

    adoptions.restoreOrphans();
    anchor->setScriptName("Plate");
    EXPECT_TRUE(adoptions.empty());
    EXPECT_TRUE(adopted->getRealInput(0) == nullptr);
    EXPECT_EQ(std::string("lost-id"), stringKnob(adopted, kAnchorParamAnchorId));
    EXPECT_EQ(std::string("Renamed"), stringKnob(adopted, kLinkParamAnchorName));
    EXPECT_EQ(QString::fromUtf8("Anchor Renamed no longer exists"), persistentMessage(adopted));
    EXPECT_EQ(std::string("Elsewhere"), stringKnob(bystander, kLinkParamAnchorName));

    adoptions.recordOrphans(anchor);
    anchor->setScriptName("Renamed");
    adoptions.keepAdoptedBy(anchor);
    EXPECT_EQ(anchor, adopted->getRealInput(0));
}

TEST_F(AnchorLinkTest, ANonAnchorRenameRecordsNoAdoptions)
{
    NodePtr constant = createAtRoot(PLUGINID_NATRON_CONSTANT);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(link, nullptr);
    Link* effect = dynamic_cast<Link*>(link->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    Link::OrphanState lost;
    lost.anchorName = "Renamed";
    effect->restoreOrphan(lost);

    LinkAdoptions adoptions;
    adoptions.recordOrphans(constant);
    constant->setScriptName("Renamed");
    adoptions.keepAdoptedBy(constant);
    EXPECT_TRUE(adoptions.empty());
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
}

TEST_F(AnchorLinkTest, ALinkMadeFromACopiedAnchorConnectsToIt)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);
    anchor->setScriptName("Plate");
    const Serialization::NodeSerializationPtr copied = serialize(anchor);

    Link* effect = dynamic_cast<Link*>(link->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    Link::OrphanState state;
    state.anchorId = Anchor::serializedId(*copied);
    state.anchorName = copied->scriptName;
    effect->restoreOrphan(state);
    EXPECT_TRUE(Link::reconnectToAnchor(link));
    EXPECT_EQ(anchor, link->getRealInput(0));
    EXPECT_FALSE(link->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, AnAnchorsTitleSizeIsItsLabelKnobsDefaultFontSize)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(anchor, nullptr);
    ASSERT_NE(link, nullptr);

    const std::string expected = std::string(kFontSizeTag) + std::to_string(kAnchorLabelFontSize) + "\">" kFontEndTag;
    EXPECT_EQ(expected, Anchor::defaultLabel());
    EXPECT_EQ(expected, stringKnob(anchor, kUserLabelKnobName));
    EXPECT_TRUE(Anchor::plainText(stringKnob(anchor, kUserLabelKnobName)).empty());
    EXPECT_EQ(std::string::npos, stringKnob(link, kUserLabelKnobName).find(kFontSizeTag));

    const std::string larger = std::string(kFontSizeTag) + "24\">" kFontEndTag;
    setStringKnob(anchor, kUserLabelKnobName, larger);
    NodePtr pasted = pasteCopyOf(anchor);
    ASSERT_NE(pasted, nullptr);
    EXPECT_EQ(larger, stringKnob(pasted, kUserLabelKnobName));
}

TEST_F(AnchorLinkTest, ACopiedDotAnchorCountsAsAnAnchorAndALinkMadeFromItConnectsToIt)
{
    NodePtr dot = createAtRoot(PLUGINID_NATRON_DOT);
    NodePtr plain = createAtRoot(PLUGINID_NATRON_DOT);
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(dot, nullptr);
    ASSERT_NE(plain, nullptr);
    ASSERT_NE(link, nullptr);
    setStringKnob(dot, kUserLabelKnobName, "<font size=\"66\" face=\"Droid Sans\">Clean Plate</font>");
    setBoolKnob(dot, kDotParamDotAnchor, true);
    setStringKnob(plain, kUserLabelKnobName, "Clean Plate");

    const Serialization::NodeSerializationPtr copied = serialize(dot);
    EXPECT_TRUE(Anchor::isSerializedAnchor(*copied));
    EXPECT_FALSE(Anchor::isSerializedAnchor(*serialize(plain)));
    EXPECT_FALSE(Anchor::isSerializedAnchor(*serialize(link)));
    EXPECT_EQ(std::string("Clean Plate"), Anchor::serializedAnchorName(*copied));
    EXPECT_FALSE(Anchor::serializedId(*copied).empty());

    Link* effect = dynamic_cast<Link*>(link->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    Link::OrphanState state;
    state.anchorId = Anchor::serializedId(*copied);
    state.anchorName = Anchor::serializedAnchorName(*copied);
    effect->restoreOrphan(state);
    EXPECT_TRUE(Link::reconnectToAnchor(link));
    EXPECT_EQ(dot, link->getRealInput(0));
    EXPECT_FALSE(link->hasPersistentMessage());
}

TEST_F(AnchorLinkTest, ACopiedAnchorIsASerializedAnchorNamedAfterItsScriptName)
{
    NodePtr anchor = createAtRoot(PLUGINID_NATRON_ANCHOR);
    ASSERT_NE(anchor, nullptr);
    anchor->setScriptName("Plate");
    const Serialization::NodeSerializationPtr copied = serialize(anchor);

    EXPECT_TRUE(Anchor::isSerializedAnchor(*copied));
    EXPECT_EQ(std::string("Plate"), Anchor::serializedAnchorName(*copied));
}

TEST_F(AnchorLinkTest, ALinkMadeFromAnAnchorThatIsNotHereStaysAnOrphan)
{
    NodePtr link = createAtRoot(PLUGINID_NATRON_LINK);
    ASSERT_NE(link, nullptr);

    Link* effect = dynamic_cast<Link*>(link->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    Link::OrphanState state;
    state.anchorId = "an-id-from-another-project";
    state.anchorName = "Plate";
    effect->restoreOrphan(state);
    EXPECT_FALSE(Link::reconnectToAnchor(link));
    EXPECT_TRUE(link->getRealInput(0) == nullptr);
    EXPECT_EQ(std::string("an-id-from-another-project"), stringKnob(link, kAnchorParamAnchorId));
    EXPECT_EQ(QString::fromUtf8("Anchor Plate no longer exists"), persistentMessage(link));
}

TEST(AnchorClipboard, TheCutFlagAndSourceGroupSurviveTheClipboardText)
{
    Serialization::ClipboardSerialization clipboard;
    clipboard.sourceProject = "project";
    clipboard.sourceGroup = "Group1.Inner";
    clipboard.cut = true;
    clipboard.nodes.push_back(std::make_shared<Serialization::NodeSerialization>());
    clipboard.nodes.front()->pluginID = PLUGINID_NATRON_ANCHOR;
    clipboard.nodes.front()->scriptName = "Plate";

    const Serialization::ClipboardSerialization decoded = Serialization::decodeClipboardYaml(Serialization::encodeClipboardYaml(clipboard));
    EXPECT_TRUE(decoded.cut);
    EXPECT_EQ(std::string("Group1.Inner"), decoded.sourceGroup);

    clipboard.cut = false;
    clipboard.sourceGroup.clear();
    const Serialization::ClipboardSerialization copied = Serialization::decodeClipboardYaml(Serialization::encodeClipboardYaml(clipboard));
    EXPECT_FALSE(copied.cut);
    EXPECT_TRUE(copied.sourceGroup.empty());
}
