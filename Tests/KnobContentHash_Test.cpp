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

#include <chrono>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "KnobExpressionTestHelpers.h"
#include "MultiTimeTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

KnobDoublePtr
makeDoubleKnob(const NodePtr& node,
               const std::string& name)
{
    return AppManager::createKnob<KnobDouble>(node->getEffectInstance().get(), name, 1, false);
}

#define kTestPluginIDPathReader "test.natron.built-in.PathReader"

// Its path knob names a parameter of another node, "Node.param", and depends on it.
class PathReaderEffect
    : public NativeEffectBase {
public:
    struct Change {
        KnobReadDependencyChangeEnum type;
        std::string oldName;
        std::string newName;
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = kTestPluginIDPathReader,
        .label = "Test Path Reader",
        .grouping = "Other/Test",
        .outputKind = eDataKindImage,
    };

    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new PathReaderEffect(n);
    }

    explicit PathReaderEffect(NodePtr n)
        : NativeEffectBase(n)
    {
    }

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL
    {
        return staticNodeSpec<kNodeSpec>();
    }

    virtual void addAcceptedComponents(int /*inputNb*/,
                                       std::list<ImageLayerDesc>* comps) OVERRIDE FINAL
    {
        comps->push_back(ImageLayerDesc::getRGBAComponents());
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL
    {
        depths->push_back(eImageBitDepthFloat);
    }

    virtual void onReadDependenciesChanged(const KnobIPtr& reader,
                                           int dimension,
                                           KnobReadDependencyChangeEnum change,
                                           const std::string& oldName,
                                           const std::string& newName) OVERRIDE FINAL
    {
        EXPECT_EQ(0, dimension);
        changes.push_back(Change { change, oldName, newName });
        if (reader != path.lock()) {
            return;
        }
        if (change == eKnobReadDependencyRefreshed) {
            resolve();
        } else if (change == eKnobReadDependencyRenamed) {
            const std::string current = path.lock()->getValue();
            ASSERT_EQ(0u, current.find(oldName + "."));
            path.lock()->setValue(newName + current.substr(oldName.size()));
        }
    }

    int countOf(KnobReadDependencyChangeEnum type) const
    {
        int count = 0;
        for (const Change& change : changes) {
            count += (change.type == type);
        }

        return count;
    }

    std::weak_ptr<KnobString> path;
    std::weak_ptr<KnobDouble> amount;
    std::vector<Change> changes;
    int pathChanges = 0;

private:
    virtual void initializeKnobs() OVERRIDE FINAL
    {
        KnobPagePtr page = createKnob<KnobPage>(std::string("Controls"));
        KnobStringPtr pathKnob = createKnob<KnobString>(std::string("Path"));
        pathKnob->setName("path");
        pathKnob->setAnimationEnabled(false);
        page->addKnob(pathKnob);
        path = pathKnob;
        // Declared although it reads nothing yet, or a load does not announce the refreshed reads.
        pathKnob->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());

        KnobDoublePtr amountKnob = createKnob<KnobDouble>(std::string("Amount"));
        amountKnob->setName("amount");
        page->addKnob(amountKnob);
        amount = amountKnob;
    }

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/) OVERRIDE FINAL
    {
        if (k != path.lock().get()) {
            return false;
        }
        ++pathChanges;
        resolve();

        return true;
    }

    void resolve()
    {
        const std::string value = path.lock()->getValue();
        const std::size_t dot = value.rfind('.');
        std::vector<std::pair<KnobIPtr, int>> targets;
        if (dot != std::string::npos) {
            const NodePtr node = getApp()->getProject()->getNodeByFullySpecifiedName(value.substr(0, dot));
            if (node) {
                targets.push_back(std::make_pair(node->getKnobByName(value.substr(dot + 1)), 0));
            }
        }
        path.lock()->setReadDependencies(0, targets);
    }
};

struct PathNode {
    NodePtr node;
    KnobStringPtr path;
    KnobDoublePtr amount;

    PathReaderEffect* effect() const
    {
        return dynamic_cast<PathReaderEffect*>(node->getEffectInstance().get());
    }

    std::string pathToAmount() const
    {
        return node->getFullyQualifiedName() + ".amount";
    }
};

bool
isRead(const KnobIPtr& target,
       const KnobIPtr& reader)
{
    KnobI::ListenerDimsMap listeners;
    target->getListeners(listeners);
    KnobI::ListenerDimsMap::const_iterator found = listeners.find(reader);

    return (found != listeners.end()) && found->second[0].isListening;
}

} // namespace

class KnobContentHash
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        static std::once_flag once;
        std::call_once(once, []() {
            MultiTimeTest::registerPlugin<PathReaderEffect>();
        });
    }

    PathNode wrap(const NodePtr& node)
    {
        PathNode ret;
        ret.node = node;
        PathReaderEffect* effect = node ? ret.effect() : 0;
        if (effect) {
            ret.path = effect->path.lock();
            ret.amount = effect->amount.lock();
        }

        return ret;
    }

    PathNode make(const NodeCollectionPtr& group = NodeCollectionPtr())
    {
        CreateNodeArgs args(kTestPluginIDPathReader, group ? group : NodeCollectionPtr(getApp()->getProject()));
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return wrap(getApp()->createNode(args));
    }

    NodePtr makeGroup()
    {
        CreateNodeArgs args(PLUGINID_NATRON_GROUP, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);

        return getApp()->createNode(args);
    }
};

TEST_F(BaseTest, KnobContentHashIsStableAndIgnoresIdentity)
{
    NodePtr nodeA = createNode(_generatorPluginID);
    NodePtr nodeB = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(nodeA));
    ASSERT_TRUE(bool(nodeB));

    KnobDoublePtr a = makeDoubleKnob(nodeA, "hashA");
    KnobDoublePtr b = makeDoubleKnob(nodeB, "hashB");
    ASSERT_TRUE(bool(a));
    ASSERT_TRUE(bool(b));

    const U64 first = a->getContentHash();
    EXPECT_NE(0u, first);
    EXPECT_EQ(first, a->getContentHash());

    a->setValue(2.5);
    b->setValue(2.5);
    EXPECT_EQ(a->getContentHash(), b->getContentHash());

    ContentHasher viaAppend;
    a->appendContentHash(viaAppend);
    ContentHasher viaValue;
    viaValue.appendU64(a->getContentHash());
    EXPECT_EQ(viaValue.finalize(), viaAppend.finalize());
}

TEST_F(BaseTest, KnobContentHashFollowsStaticValue)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr knob = makeDoubleKnob(node, "hashStatic");
    ASSERT_TRUE(bool(knob));

    knob->setValue(1.);
    const U64 before = knob->getContentHash();

    knob->setValue(2.);
    EXPECT_NE(before, knob->getContentHash());

    knob->setValue(1.);
    EXPECT_EQ(before, knob->getContentHash());
}

TEST_F(BaseTest, KnobContentHashFollowsUnlistedChoiceName)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobChoicePtr knob = AppManager::createKnob<KnobChoice>(node->getEffectInstance().get(), std::string("hashChoice"), 1, false);
    ASSERT_TRUE(bool(knob));

    const std::vector<ChoiceOption> entries = {
        ChoiceOption("first", "first", std::string()),
        ChoiceOption("second", "second", std::string()),
        ChoiceOption("third", "third", std::string()),
    };
    knob->populateChoices(entries);
    knob->setValue(1);
    const U64 listed = knob->getContentHash();

    knob->setActiveEntry(ChoiceOption("Foo", "Foo", std::string()));
    ASSERT_EQ(1, knob->getValue());
    const U64 foo = knob->getContentHash();
    EXPECT_NE(listed, foo);

    knob->setActiveEntry(ChoiceOption("Bar", "Bar", std::string()));
    ASSERT_EQ(1, knob->getValue());
    EXPECT_NE(foo, knob->getContentHash());

    knob->setActiveEntry(entries[1]);
    EXPECT_EQ(listed, knob->getContentHash());
}

TEST_F(BaseTest, KnobContentHashFollowsKeyframes)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr knob = makeDoubleKnob(node, "hashKeys");
    ASSERT_TRUE(bool(knob));
    KnobIPtr knobI = knob;

    const U64 noKeys = knob->getContentHash();

    knob->setValueAtTime(10, 3., ViewSpec::all(), 0);
    const U64 oneKey = knob->getContentHash();
    EXPECT_NE(noKeys, oneKey);

    KeyFrame moved;
    ASSERT_TRUE(knob->moveValueAtTime(eCurveChangeReasonInternal, 10, ViewSpec::all(), 0, 5, 0, &moved));
    EXPECT_NE(oneKey, knob->getContentHash());
    ASSERT_TRUE(knob->moveValueAtTime(eCurveChangeReasonInternal, 15, ViewSpec::all(), 0, -5, 0, &moved));
    EXPECT_EQ(oneKey, knob->getContentHash());

    KeyFrame changed;
    ASSERT_TRUE(knob->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), 0, 10, eKeyframeTypeConstant, &changed));
    EXPECT_NE(oneKey, knob->getContentHash());
    ASSERT_TRUE(knob->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), 0, 10, eKeyframeTypeSmooth, &changed));
    EXPECT_EQ(oneKey, knob->getContentHash());

    knobI->deleteValueAtTime(eCurveChangeReasonInternal, 10, ViewSpec::all(), 0, false);
    EXPECT_EQ(noKeys, knob->getContentHash());
}

TEST_F(BaseTest, AnimatedKnobHashIgnoresStaticValue)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr a = makeDoubleKnob(node, "hashAnimatedA");
    KnobDoublePtr b = makeDoubleKnob(node, "hashAnimatedB");
    ASSERT_TRUE(bool(a) && bool(b));

    b->setValue(7.);
    EXPECT_NE(a->getContentHash(), b->getContentHash());

    a->setValueAtTime(10, 3., ViewSpec::all(), 0);
    b->setValueAtTime(10, 3., ViewSpec::all(), 0);
    EXPECT_EQ(a->getContentHash(), b->getContentHash());
}

TEST_F(BaseTest, KnobContentHashFollowsExpression)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr knob = makeDoubleKnob(node, "hashExpr");
    ASSERT_TRUE(bool(knob));

    const U64 before = knob->getContentHash();

    knob->setExpression(0, "1", false, false);
    const U64 withExpr = knob->getContentHash();
    EXPECT_NE(before, withExpr);

    knob->setExpression(0, "2", false, false);
    EXPECT_NE(withExpr, knob->getContentHash());

    knob->clearExpression(0, true);
    EXPECT_EQ(before, knob->getContentHash());
}

TEST_F(BaseTest, SlavedKnobHashesAsItsMaster)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr master = makeDoubleKnob(node, "hashMaster");
    KnobDoublePtr slave = makeDoubleKnob(node, "hashSlave");
    ASSERT_TRUE(bool(master));
    ASSERT_TRUE(bool(slave));

    master->setValue(3.);
    slave->setValue(4.);
    EXPECT_NE(master->getContentHash(), slave->getContentHash());

    ASSERT_TRUE(slave->slaveTo(0, master, 0));
    EXPECT_EQ(master->getContentHash(), slave->getContentHash());

    master->setValue(7.);
    EXPECT_EQ(master->getContentHash(), slave->getContentHash());

    master->setValueAtTime(5, 1., ViewSpec::all(), 0);
    EXPECT_EQ(master->getContentHash(), slave->getContentHash());
}

TEST_F(BaseTest, NodeUiKnobsAreNotRenderHashed)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    EffectInstancePtr effect = node->getEffectInstance();

    const char* const uiKnobs[] = { kUserLabelKnobName, kEnablePreviewKnobName, "hideInputs", "nodeInfos" };
    for (const char* name : uiKnobs) {
        KnobIPtr knob = effect->getKnobByName(name);
        ASSERT_TRUE(bool(knob)) << name;
        EXPECT_TRUE(knob->isHashExempt()) << name;
        EXPECT_FALSE(knob->isRenderHashed()) << name;
    }
}

TEST_F(BaseTest, ValueKnobsAreRenderHashed)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));

    KnobDoublePtr normal = makeDoubleKnob(node, "hashNormal");
    ASSERT_TRUE(bool(normal));
    normal->setEvaluateOnChange(true);
    EXPECT_TRUE(normal->isRenderHashed());

    KnobDoublePtr secretState = makeDoubleKnob(node, "hashSecretState");
    ASSERT_TRUE(bool(secretState));
    secretState->setSecret(true);
    secretState->setIsPersistent(true);
    secretState->setEvaluateOnChange(false);
    EXPECT_TRUE(secretState->isRenderHashed());

    KnobDoublePtr transient = makeDoubleKnob(node, "hashTransient");
    ASSERT_TRUE(bool(transient));
    transient->setIsPersistent(false);
    transient->setEvaluateOnChange(false);
    EXPECT_FALSE(transient->isRenderHashed());

    KnobDoublePtr exempt = makeDoubleKnob(node, "hashExempt");
    ASSERT_TRUE(bool(exempt));
    exempt->setEvaluateOnChange(true);
    exempt->setHashExempt(true);
    EXPECT_FALSE(exempt->isRenderHashed());
}

TEST_F(BaseTest, StructuralKnobsAreNotRenderHashed)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobHolder* holder = node->getEffectInstance().get();

    KnobPagePtr page = AppManager::createKnob<KnobPage>(holder, std::string("hashPage"), 1, false);
    KnobSeparatorPtr separator = AppManager::createKnob<KnobSeparator>(holder, std::string("hashSeparator"), 1, false);
    KnobButtonPtr button = AppManager::createKnob<KnobButton>(holder, std::string("hashButton"), 1, false);
    ASSERT_TRUE(bool(page));
    ASSERT_TRUE(bool(separator));
    ASSERT_TRUE(bool(button));
    EXPECT_FALSE(page->isRenderHashed());
    EXPECT_FALSE(separator->isRenderHashed());
    EXPECT_FALSE(button->isRenderHashed());
}

TEST_F(BaseTest, KnobTangentWeightChangesValueSignalsAndHash)
{
    NodePtr node = createNode(_generatorPluginID);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr knob = makeDoubleKnob(node, "hashTangents");
    ASSERT_TRUE(bool(knob));

    knob->setValueAtTime(0, 0., ViewSpec::all(), 0);
    knob->setValueAtTime(10, 5., ViewSpec::all(), 0);
    knob->setValueAtTime(20, 0., ViewSpec::all(), 0);
    const double midpoint = knob->getValueAtTime(15., 0);
    const U64 before = knob->getContentHash();

    int moved = 0;
    KnobSignalSlotHandlerPtr handler = knob->getSignalSlotHandler();
    ASSERT_TRUE(bool(handler));
    QObject::connect(handler.get(), &KnobSignalSlotHandler::derivativeMoved, [&moved](double time, ViewSpec, int dimension) {
        EXPECT_EQ(10., time);
        EXPECT_EQ(0, dimension);
        ++moved;
    });

    KeyFrame key;
    ASSERT_TRUE(knob->getCurve(ViewIdx(0), 0)->getKeyFrameWithTime(10., &key));
    KeyTangents tangents;
    tangents.left = key.getLeftDerivative();
    tangents.right = tangents.left;
    tangents.rightWeight = 0.8;
    KeyFrame changed;
    ASSERT_TRUE(knob->setTangentsAtTime(eCurveChangeReasonInternal, ViewSpec::all(), 0, 10., tangents, &changed));

    EXPECT_EQ(1, moved);
    EXPECT_EQ(eKeyframeTypeFree, changed.getInterpolation());
    EXPECT_EQ(Interpolation::kDefaultTangentWeight, changed.getLeftWeight());
    EXPECT_EQ(0.8, changed.getRightWeight());
    EXPECT_EQ(5., knob->getValueAtTime(10., 0));
    EXPECT_NE(midpoint, knob->getValueAtTime(15., 0));
    EXPECT_NE(before, knob->getContentHash());

    tangents.rightWeight = Interpolation::kDefaultTangentWeight;
    ASSERT_TRUE(knob->setTangentsAtTime(eCurveChangeReasonInternal, ViewSpec::all(), 0, 10., tangents, &changed));
    EXPECT_EQ(2, moved);
    EXPECT_EQ(midpoint, knob->getValueAtTime(15., 0));

    tangents.right = tangents.left + 1.;
    ASSERT_TRUE(knob->setTangentsAtTime(eCurveChangeReasonInternal, ViewSpec::all(), 0, 10., tangents, &changed));
    EXPECT_EQ(eKeyframeTypeBroken, changed.getInterpolation());
}

TEST_F(KnobContentHash, StructuredReadMovesListenerHash)
{
    PathNode reader = make();
    PathNode target = make();
    PathNode other = make();
    ASSERT_TRUE(reader.path && target.amount && other.amount);

    reader.path->setValue(target.pathToAmount());
    ASSERT_TRUE(isRead(target.amount, reader.path));
    const U64 before = reader.path->getContentHash();

    target.amount->setValue(3.);
    const U64 after = reader.path->getContentHash();
    EXPECT_NE(before, after);

    other.amount->setValue(5.);
    EXPECT_EQ(after, reader.path->getContentHash());

    reader.path->setReadDependencies(0, std::vector<std::pair<KnobIPtr, int>>());
    EXPECT_FALSE(isRead(target.amount, reader.path));
    const U64 unread = reader.path->getContentHash();
    target.amount->setValue(4.);
    EXPECT_EQ(unread, reader.path->getContentHash());
}

TEST_F(KnobContentHash, StructuredReadNotifiesOnKeyEdit)
{
    PathNode reader = make();
    PathNode target = make();
    ASSERT_TRUE(reader.path && target.amount);
    reader.path->setValue(target.pathToAmount());

    int changes = reader.effect()->pathChanges;
    U64 hash = reader.path->getContentHash();
    target.amount->setValueAtTime(1, 1., ViewSpec::all(), 0);
    EXPECT_LT(changes, reader.effect()->pathChanges);
    EXPECT_NE(hash, reader.path->getContentHash());

    changes = reader.effect()->pathChanges;
    hash = reader.path->getContentHash();
    target.amount->setValueAtTime(10, 2., ViewSpec::all(), 0);
    EXPECT_LT(changes, reader.effect()->pathChanges);
    EXPECT_NE(hash, reader.path->getContentHash());

    changes = reader.effect()->pathChanges;
    reader.amount->setValue(7.);
    EXPECT_EQ(changes, reader.effect()->pathChanges);
}

TEST_F(KnobContentHash, StructuredReadClearedOnTargetDelete)
{
    PathNode reader = make();
    PathNode target = make();
    ASSERT_TRUE(reader.path && target.amount);
    KnobDoublePtr user = target.node->getEffectInstance()->createDoubleKnob("extra", "Extra", 1);
    ASSERT_TRUE(bool(user));

    reader.path->setValue(target.node->getFullyQualifiedName() + ".extra");
    ASSERT_TRUE(isRead(user, reader.path));
    U64 hash = reader.path->getContentHash();
    target.node->getEffectInstance()->deleteKnob(user.get(), false);
    EXPECT_EQ(1, reader.effect()->countOf(eKnobReadDependencyDeleted));
    EXPECT_FALSE(isRead(user, reader.path));
    EXPECT_NE(hash, reader.path->getContentHash());
    std::string error;
    EXPECT_TRUE(reader.path->isExpressionValid(0, &error)) << error;

    reader.path->setValue(target.pathToAmount());
    ASSERT_TRUE(isRead(target.amount, reader.path));
    hash = reader.path->getContentHash();
    target.node->destroyNode(true, false);
    EXPECT_EQ(2, reader.effect()->countOf(eKnobReadDependencyDeleted));
    EXPECT_FALSE(isRead(target.amount, reader.path));
    EXPECT_NE(hash, reader.path->getContentHash());
}

TEST_F(KnobContentHash, StructuredReadRestoredWhenTargetDeletionIsUndone)
{
    NodePtr group = makeGroup();
    ASSERT_TRUE(bool(group));
    PathNode reader = make();
    PathNode target = make(std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance()));
    ASSERT_TRUE(reader.path && target.amount);
    reader.path->setValue(target.pathToAmount());
    ASSERT_TRUE(isRead(target.amount, reader.path));
    const U64 hash = reader.path->getContentHash();

    // What removing the enclosing group in the node graph and undoing it do.
    group->deactivate(std::list<NodePtr>(), true, false, true, false);
    EXPECT_EQ(1, reader.effect()->countOf(eKnobReadDependencyDeleted));
    EXPECT_FALSE(isRead(target.amount, reader.path));
    EXPECT_NE(hash, reader.path->getContentHash());

    group->activate(std::list<NodePtr>(), true, false);
    EXPECT_EQ(1, reader.effect()->countOf(eKnobReadDependencyRestored));
    EXPECT_TRUE(isRead(target.amount, reader.path));
    EXPECT_EQ(hash, reader.path->getContentHash());
}

TEST_F(KnobContentHash, StructuredReadSurvivesReload)
{
    ProjectPtr project = getApp()->getProject();
    // The reader is saved, and so restored, before the node it reads.
    PathNode reader = make();
    PathNode target = make();
    ASSERT_TRUE(reader.path && target.amount);
    target.amount->setValue(3.);
    reader.path->setValue(target.pathToAmount());
    const U64 hash = reader.path->getContentHash();
    const std::string readerName = reader.node->getFullyQualifiedName();
    const std::string targetName = target.node->getFullyQualifiedName();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("structured-reads.ntp");
    ASSERT_TRUE(project->saveProject(dirPath, fileName, 0));
    project->reset(false, true);
    reader = PathNode();
    target = PathNode();
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    reader = wrap(project->getNodeByFullySpecifiedName(readerName));
    target = wrap(project->getNodeByFullySpecifiedName(targetName));
    ASSERT_TRUE(reader.path && target.amount);
    EXPECT_LE(1, reader.effect()->countOf(eKnobReadDependencyRefreshed));
    EXPECT_TRUE(isRead(target.amount, reader.path));
    EXPECT_EQ(hash, reader.path->getContentHash());
    target.amount->setValue(4.);
    EXPECT_NE(hash, reader.path->getContentHash());
}

TEST_F(KnobContentHash, RenameNotifiesReader)
{
    NodePtr group = makeGroup();
    ASSERT_TRUE(bool(group));
    PathNode reader = make();
    PathNode target = make(std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance()));
    ASSERT_TRUE(reader.path && target.amount);
    reader.path->setValue(target.pathToAmount());

    const std::string oldTarget = target.node->getFullyQualifiedName();
    target.node->setScriptName("RenamedTarget");
    ASSERT_EQ(1, reader.effect()->countOf(eKnobReadDependencyRenamed));
    EXPECT_EQ(oldTarget, reader.effect()->changes.back().oldName);
    EXPECT_EQ(group->getFullyQualifiedName() + ".RenamedTarget", reader.effect()->changes.back().newName);
    EXPECT_EQ(target.pathToAmount(), reader.path->getValue());

    const std::string oldGroup = group->getFullyQualifiedName();
    group->setScriptName("RenamedGroup");
    ASSERT_EQ(2, reader.effect()->countOf(eKnobReadDependencyRenamed));
    EXPECT_EQ(oldGroup, reader.effect()->changes.back().oldName);
    EXPECT_EQ("RenamedGroup", reader.effect()->changes.back().newName);
    EXPECT_EQ("RenamedGroup.RenamedTarget.amount", reader.path->getValue());
    EXPECT_TRUE(isRead(target.amount, reader.path));

    reader.node->setScriptName("RenamedReader");
    EXPECT_EQ(2, reader.effect()->countOf(eKnobReadDependencyRenamed));
}

TEST_F(KnobContentHash, StructuredReadCycleTerminates)
{
    PathNode a = make();
    PathNode b = make();
    ASSERT_TRUE(a.path && b.path);
    a.path->setValue(b.node->getFullyQualifiedName() + ".path");
    b.path->setValue(a.node->getFullyQualifiedName() + ".path");
    ASSERT_TRUE(isRead(a.path, b.path));
    ASSERT_TRUE(isRead(b.path, a.path));

    const U64 hash = a.path->getContentHash();
    EXPECT_EQ(hash, a.path->getContentHash());
    const int changes = b.effect()->pathChanges;
    a.path->setValue(b.node->getFullyQualifiedName() + ".amount");
    EXPECT_LT(changes, b.effect()->pathChanges);
    EXPECT_FALSE(isRead(b.path, a.path));
    EXPECT_NE(hash, a.path->getContentHash());

    std::vector<std::pair<KnobIPtr, int>> self(1, std::make_pair(KnobIPtr(a.path), -1));
    a.path->setReadDependencies(0, self);
    EXPECT_FALSE(isRead(a.path, a.path));
}

TEST_F(KnobContentHash, StructuredReadIsExclusiveWithReadSourceAndExpression)
{
    PathNode node = make();
    PathNode first = make();
    PathNode second = make();
    ASSERT_TRUE(node.amount && first.amount && second.amount);
    KnobDoublePtr reader = node.amount;
    const std::vector<std::pair<KnobIPtr, int>> targets(1, std::make_pair(KnobIPtr(first.amount), 0));
    const std::string source = second.node->getScriptName() + ".amount.getValue()";

    reader->setReadDependencyExpression(0, source);
    ASSERT_TRUE(isRead(second.amount, reader));
    reader->setReadDependencies(0, targets);
    EXPECT_TRUE(isRead(first.amount, reader));
    EXPECT_FALSE(isRead(second.amount, reader));

    // An expression stands in for the targets until it is cleared.
    reader->setExpression(0, source, false, true);
    EXPECT_FALSE(isRead(first.amount, reader));
    EXPECT_TRUE(isRead(second.amount, reader));
    reader->clearExpression(0, true);
    EXPECT_TRUE(isRead(first.amount, reader));
    EXPECT_FALSE(isRead(second.amount, reader));
    EXPECT_EQ(1, node.effect()->countOf(eKnobReadDependencyRefreshed));

    reader->setReadDependencyExpression(0, source);
    EXPECT_FALSE(isRead(first.amount, reader));
    EXPECT_TRUE(isRead(second.amount, reader));
}

// A dimension with no expression has nothing to clear; its read source still names what it reads.
TEST_F(KnobContentHash, ClearExpressionKeepsReadSourceDependencies)
{
    PathNode node = make();
    PathNode source = make();
    ASSERT_TRUE(node.amount && source.amount);
    KnobDoublePtr reader = node.amount;

    reader->setReadDependencyExpression(0, source.node->getScriptName() + ".amount.getValue()");
    ASSERT_TRUE(isRead(source.amount, reader));
    const U64 before = reader->getContentHash();
    source.amount->setValue(3.);
    const U64 followed = reader->getContentHash();
    ASSERT_NE(before, followed);

    reader->clearExpression(0, true);
    EXPECT_TRUE(isRead(source.amount, reader));
    EXPECT_EQ(followed, reader->getContentHash());
    source.amount->setValue(5.);
    EXPECT_NE(followed, reader->getContentHash());
}

TEST_F(KnobContentHash, DeletedReaderLeavesNoReadSourceListener)
{
    PathNode node = make();
    PathNode source = make();
    ASSERT_TRUE(source.amount != nullptr);
    KnobDoublePtr reader = node.node->getEffectInstance()->createDoubleKnob("extra", "Extra", 1);
    ASSERT_TRUE(bool(reader));

    reader->setReadDependencyExpression(0, source.node->getScriptName() + ".amount.getValue()");
    ASSERT_TRUE(isRead(source.amount, reader));
    node.node->getEffectInstance()->deleteKnob(reader.get(), false);
    EXPECT_FALSE(isRead(source.amount, reader));
}

TEST_F(KnobContentHash, DeletedReaderWithExpressionLeavesNoReadSourceListener)
{
    PathNode node = make();
    PathNode source = make();
    PathNode other = make();
    ASSERT_TRUE(source.amount && other.amount);
    KnobDoublePtr reader = node.node->getEffectInstance()->createDoubleKnob("extra", "Extra", 1);
    ASSERT_TRUE(bool(reader));

    reader->setReadDependencyExpression(0, source.node->getScriptName() + ".amount.getValue()");
    reader->setExpression(0, other.node->getScriptName() + ".amount.getValue()", false, false);
    ASSERT_TRUE(isRead(other.amount, reader));
    node.node->getEffectInstance()->deleteKnob(reader.get(), false);
    EXPECT_FALSE(isRead(source.amount, reader));
    EXPECT_FALSE(isRead(other.amount, reader));
}

namespace {
class KnobContentHashExpressionTest
    : public KnobExpressionTestBase {
protected:
    KnobDoubleBasePtr offsetOf(const std::string& name)
    {
        NodePtr node = KnobExpressionTestHelpers::createNamedNode(getApp(), KnobExpressionTestHelpers::kGradePluginID, name);

        return node ? KnobExpressionTestHelpers::doubleKnob(node, "offset") : KnobDoubleBasePtr();
    }
};
} // namespace

// Each layer's two knobs read both of the layer before, so the last one is reached along 2^24
// paths from the first; hashing it must still visit each knob once.
TEST_F(KnobContentHashExpressionTest, ExpressionDiamondHashesInLinearTime)
{
    const int kLayers = 24;
    std::vector<KnobDoubleBasePtr> left, right;

    for (int layer = 0; layer <= kLayers; ++layer) {
        left.push_back(offsetOf("DiamondL" + std::to_string(layer)));
        right.push_back(offsetOf("DiamondR" + std::to_string(layer)));
        ASSERT_TRUE(left.back() && right.back());
    }
    for (int layer = 1; layer <= kLayers; ++layer) {
        const std::string previous = std::to_string(layer - 1);
        const std::string reads = "DiamondL" + previous + ".offset.getValue(0) + DiamondR" + previous + ".offset.getValue(0)";
        ASSERT_NO_THROW(left[layer]->setExpression(0, reads, false, true));
        ASSERT_NO_THROW(right[layer]->setExpression(0, reads + " * 2", false, true));
    }

    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const U64 first = left[kLayers]->getDimensionContentHash(0);
    const U64 second = left[kLayers]->getDimensionContentHash(0);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    EXPECT_LT(seconds, 2.) << "two hashes of a " << kLayers << "-layer diamond";
    EXPECT_EQ(first, second);

    left[0]->setValue(1., ViewSpec::all(), 0);
    EXPECT_NE(first, left[kLayers]->getDimensionContentHash(0));
}

// Knobs reading each other end their hash walks at the cycle marker: the hashes stay
// deterministic, tell the members apart, and still follow the members' values, also for a knob
// that reads both members and so reaches each along two paths.
TEST_F(KnobContentHashExpressionTest, ExpressionCycleHashesAsItsMembersDo)
{
    KnobDoubleBasePtr a = offsetOf("CycleA");
    KnobDoubleBasePtr b = offsetOf("CycleB");
    KnobDoubleBasePtr both = offsetOf("CycleBoth");
    KnobDoubleBasePtr bOnly = offsetOf("CycleBOnly");
    ASSERT_TRUE(a && b && both && bOnly);

    ASSERT_NO_THROW(a->setExpression(0, "CycleB.offset.getValue(0) + 1", false, true));
    ASSERT_NO_THROW(b->setExpression(0, "CycleA.offset.getValue(0) + 1", false, true));
    ASSERT_NO_THROW(both->setExpression(0, "CycleA.offset.getValue(0) + CycleB.offset.getValue(0)", false, true));
    ASSERT_NO_THROW(bOnly->setExpression(0, "CycleB.offset.getValue(0)", false, true));

    const U64 hashA = a->getDimensionContentHash(0);
    const U64 hashB = b->getDimensionContentHash(0);
    EXPECT_NE(hashA, hashB);
    EXPECT_EQ(hashA, a->getDimensionContentHash(0));
    EXPECT_EQ(hashB, b->getDimensionContentHash(0));

    const U64 hashBoth = both->getDimensionContentHash(0);
    EXPECT_EQ(hashBoth, both->getDimensionContentHash(0));
    EXPECT_NE(hashBoth, bOnly->getDimensionContentHash(0));

    b->setValue(3., ViewSpec::all(), 0);
    EXPECT_NE(hashA, a->getDimensionContentHash(0));
    EXPECT_NE(hashBoth, both->getDimensionContentHash(0));
}
