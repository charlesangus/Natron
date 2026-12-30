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

#include <cmath>
#include <list>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>
#include <QDir>
#include <QString>
#include <QTemporaryDir>

#include <ofxImageEffect.h>

#include "BaseTest.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/IO/NativeRead.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/RFV/RFVSet.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RFV.h"
#include "Engine/RectI.h"
#include "Engine/RenderContext.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const int kSize = 4;

// Writes a size x size image of value in every channel at dir/sub/img.exr.
bool
writeSolid(const QTemporaryDir& dir,
           const char* sub,
           float value,
           int size = kSize)
{
    if (!QDir(dir.path()).mkpath(QString::fromUtf8(sub))) {
        return false;
    }
    const std::string path = (dir.path() + QString::fromUtf8("/%1/img.exr").arg(QString::fromUtf8(sub))).toStdString();
    OIIO::ImageSpec spec(size, size, 4, OIIO::TypeDesc::FLOAT);
    std::vector<float> pixels((std::size_t)size * size * 4, value);
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);

    return out && out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, pixels.data()) && out->close();
}

std::vector<ChoiceOption>
labelled(const std::vector<std::string>& labels)
{
    std::vector<ChoiceOption> options;
    for (const std::string& label : labels) {
        options.push_back(ChoiceOption(label, label, ""));
    }

    return options;
}

KnobGroupPtr
setVariablesOf(const NodePtr& set)
{
    return std::dynamic_pointer_cast<KnobGroup>(set->getKnobByName(kRFVSetParamVariables));
}
} // namespace

class NativeReadPathVariableContextTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        project()->reset(false, true);
        OiioReadSupport::clearHeaderCache();
    }

    virtual void TearDown() OVERRIDE
    {
        FileStampRegistry::setSessionStampForTesting(0);
        Node::invalidateAllHashes();
        project()->reset(false, true);
        BaseTest::TearDown();
    }

    ProjectPtr project() const
    {
        return getApp()->getProject();
    }

    NodePtr createRead(const std::string& pattern)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_READ), PLUGIN_MAJOR_NATRON_READ);
        EXPECT_TRUE(bool(node));
        if (node) {
            fileKnob(node)->setValue(pattern);
        }

        return node;
    }

    static KnobFile* fileKnob(const NodePtr& node)
    {
        KnobFile* file = dynamic_cast<KnobFile*>(node->getKnobByName(kOfxImageEffectFileParamName).get());
        EXPECT_TRUE(file != NULL);

        return file;
    }

    // A Set node declaring the String variable name.
    NodePtr createStringSet(const std::string& name,
                            const std::string& value)
    {
        NodePtr set = createNode(QString::fromUtf8(PLUGINID_NATRON_RFVSET));
        if (!set) {
            ADD_FAILURE() << "no Set node";

            return NodePtr();
        }
        EffectInstancePtr effect = set->getEffectInstance();
        KnobStringPtr knob = effect->createStringKnob(name, name);
        if (!setVariablesOf(set)->addKnob(knob)) {
            ADD_FAILURE() << "the Set node refused " << name;

            return NodePtr();
        }
        effect->recreateUserKnobs(false);
        knob->setValue(value);

        return set;
    }

    // A Set node declaring the Choice variable name with options labelled labels.
    NodePtr createChoiceSet(const std::string& name,
                            const std::vector<std::string>& labels,
                            int value)
    {
        NodePtr set = createNode(QString::fromUtf8(PLUGINID_NATRON_RFVSET));
        if (!set) {
            ADD_FAILURE() << "no Set node";

            return NodePtr();
        }
        EffectInstancePtr effect = set->getEffectInstance();
        KnobChoicePtr knob = effect->createChoiceKnob(name, name);
        if (!setVariablesOf(set)->addKnob(knob)) {
            ADD_FAILURE() << "the Set node refused " << name;

            return NodePtr();
        }
        effect->recreateUserKnobs(false);
        knob->populateChoices(labelled(labels));
        knob->setValue(value);

        return set;
    }

    // The red channel of node's first pixel, or -1 when the render fails.
    float renderRed(const NodePtr& node)
    {
        const std::list<ImageLayerDesc> layers(1, ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool ok = renderNodePlanesDirect(node, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &planes, &error);
        EXPECT_TRUE(ok) << error;
        if (!ok || (planes.size() != 1) || planes[0].pixels.empty()) {
            ADD_FAILURE() << "no plane rendered";

            return -1.f;
        }

        return planes[0].pixels[0];
    }

    static RenderContextPtr contextSetting(const std::string& name,
                                           const std::string& value)
    {
        return RenderContext::Builder().set(RenderContextName::plain(name), std::string(value)).build();
    }

    NodePtr createGrade()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);
        EXPECT_TRUE(bool(node));

        return node;
    }

    // What a render of node under the empty context is cached by: its hash with its context key
    // folded in, the key itself going to contextKey.
    static U64 renderKeyOf(const NodePtr& node,
                           U64* contextKey)
    {
        const U64 key = restrictContextToNode(RenderContextPtr(), node, nullptr);
        *contextKey = key;

        return mixRenderContextKey(node->getHashValue(), key);
    }

    // The keys as a later launch, which draws another session stamp, makes them.
    static void actAsAnotherLaunch(U64 sessionStamp)
    {
        FileStampRegistry::setSessionStampForTesting(sessionStamp);
        Node::invalidateAllHashes();
    }
};

// Under a Set, [name] in the Read's path takes the Set's value, as rfv.name would; the Read alone
// takes the project's.
TEST_F(NativeReadPathVariableContextTest, ASetOverridesTheVariableInTheReadPath)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f));
    ASSERT_TRUE(writeSolid(dir, "B", 0.75f));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr direct = createRead(root + "/A/img.exr");
    NodePtr other = createRead(root + "/B/img.exr");
    NodePtr read = createRead(root + "/[shot]/img.exr");
    NodePtr set = createStringSet("shot", "B");
    ASSERT_TRUE(direct && other && read && set);
    connectNodes(read, set, 0, true);

    const float a = renderRed(direct);
    const float b = renderRed(other);
    ASSERT_GT(std::abs(a - b), 0.1f);
    EXPECT_NEAR(a, renderRed(read), 1e-5f);
    EXPECT_NEAR(b, renderRed(set), 1e-5f);

    KnobString* value = dynamic_cast<KnobString*>(set->getKnobByName("shot").get());
    ASSERT_TRUE(value != NULL);
    value->setValue(std::string("A"));
    EXPECT_NEAR(a, renderRed(set), 1e-5f);
}

// A Choice variable expands to the label of the option the Set selects.
TEST_F(NativeReadPathVariableContextTest, AChoiceExpandsToTheSetsLabel)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f));
    ASSERT_TRUE(writeSolid(dir, "B", 0.75f));
    const std::string root = dir.path().toStdString();
    KnobChoicePtr take = project()->createChoiceKnob("take", "take");
    std::string error;
    ASSERT_TRUE(RFV::addAsVariable(project().get(), take, &error)) << error;
    take->populateChoices(labelled(std::vector<std::string> { "A", "B" }));
    take->setValue(0);

    NodePtr other = createRead(root + "/B/img.exr");
    NodePtr read = createRead(root + "/[take]/img.exr");
    NodePtr set = createChoiceSet("take", std::vector<std::string> { "A", "B" }, 1);
    ASSERT_TRUE(other && read && set);
    connectNodes(read, set, 0, true);

    const float b = renderRed(other);
    EXPECT_GT(std::abs(b - renderRed(read)), 0.1f);
    EXPECT_NEAR(b, renderRed(set), 1e-5f);
}

// A float has no one spelling a path could rely on: under a context setting it, [name] stays as
// typed, while a string set by the same context expands.
TEST_F(NativeReadPathVariableContextTest, AFloatVariableStaysLiteralUnderAContext)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string root = dir.path().toStdString();
    KnobDoublePtr gain = project()->createDoubleKnob("gain", "gain", 1);
    std::string error;
    ASSERT_TRUE(RFV::addAsVariable(project().get(), gain, &error)) << error;
    gain->setValue(0.5);
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr floatRead = createRead(root + "/[gain]/img.exr");
    NodePtr stringRead = createRead(root + "/[shot]/img.exr");
    ASSERT_TRUE(floatRead && stringRead);

    const RenderContextPtr context = RenderContext::Builder()
                                         .set(RenderContextName::plain("gain"), 2.)
                                         .set(RenderContextName::plain("shot"), std::string("B"))
                                         .build();
    ActionContextScope scope(true, context);
    EXPECT_EQ(root + "/[gain]/img.exr", fileKnob(floatRead)->getFileName(0, ViewIdx(0)));
    EXPECT_EQ(root + "/B/img.exr", fileKnob(stringRead)->getFileName(0, ViewIdx(0)));
}

// [name] in a file path is a context read of the Read, so the Read keys on the Set's value and on
// the file the overridden path names; a literal path reads nothing.
TEST_F(NativeReadPathVariableContextTest, AnOverriddenPathKeysTheRead)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f));
    ASSERT_TRUE(writeSolid(dir, "B", 0.75f));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    ASSERT_TRUE(bool(read));
    RenderContextReadSetConstPtr reads = read->getUpstreamContextReadSet();
    ASSERT_TRUE(reads != nullptr);
    EXPECT_TRUE(reads->contains(RenderContextName::plain("shot")));

    RenderContextPtr restricted;
    EXPECT_EQ(0u, restrictContextToNode(RenderContext::empty(), read, &restricted));
    const U64 underB = restrictContextToNode(contextSetting("shot", "B"), read, &restricted);
    EXPECT_NE(0u, underB);
    ASSERT_TRUE(restricted != nullptr);
    EXPECT_TRUE(restricted->find(RenderContextName::fileStamps()) != nullptr);
    const U64 underA = restrictContextToNode(contextSetting("shot", "A"), read, &restricted);
    EXPECT_NE(0u, underA);
    EXPECT_NE(underA, underB);
    ASSERT_TRUE(restricted != nullptr);
    EXPECT_TRUE(restricted->find(RenderContextName::fileStamps()) == nullptr);

    ASSERT_TRUE(writeSolid(dir, "B", 0.5f, 2 * kSize));
    fileKnob(read)->invalidateFileStamp();
    EXPECT_NE(underB, restrictContextToNode(contextSetting("shot", "B"), read, &restricted));
    EXPECT_EQ(underA, restrictContextToNode(contextSetting("shot", "A"), read, &restricted));

    fileKnob(read)->setValue(root + "/A/img.exr");
    reads = read->getUpstreamContextReadSet();
    EXPECT_TRUE(!reads || reads->empty());
    EXPECT_EQ(0u, restrictContextToNode(contextSetting("shot", "B"), read, &restricted));
}

// A bool has no spelling a path relies on either: a context setting a project String variable to
// one leaves [name] as typed.
TEST_F(NativeReadPathVariableContextTest, ABoolOverrideStaysLiteral)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    ASSERT_TRUE(bool(read));

    const RenderContextPtr context = RenderContext::Builder().set(RenderContextName::plain("shot"), RenderContextValue(true)).build();
    ActionContextScope scope(true, context);
    EXPECT_EQ(root + "/[shot]/img.exr", fileKnob(read)->getFileName(0, ViewIdx(0)));
}

// A value set downstream may spell a variable the project's value does not: the Read's restricted
// context keeps that variable too, and the path expands it to the value set there.
TEST_F(NativeReadPathVariableContextTest, AVariableOnlyAnOverrideSpellsIsKept)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;
    ASSERT_TRUE(bool(project()->addPathVariable("seq", "S", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    ASSERT_TRUE(bool(read));

    const RenderContextPtr context = RenderContext::Builder()
                                         .set(RenderContextName::plain("shot"), std::string("[seq]_B"))
                                         .set(RenderContextName::plain("seq"), std::string("T"))
                                         .build();
    RenderContextPtr restricted;
    const U64 key = restrictContextToNode(context, read, &restricted);
    EXPECT_NE(0u, key);
    ASSERT_TRUE(restricted != nullptr);
    EXPECT_TRUE(restricted->find(RenderContextName::plain("seq")) != nullptr);

    const RenderContextPtr otherSeq = RenderContext::Builder()
                                          .set(RenderContextName::plain("shot"), std::string("[seq]_B"))
                                          .set(RenderContextName::plain("seq"), std::string("U"))
                                          .build();
    EXPECT_NE(key, restrictContextToNode(otherSeq, read, nullptr));

    ActionContextScope scope(true, restricted);
    EXPECT_EQ(root + "/T_B/img.exr", fileKnob(read)->getFileName(0, ViewIdx(0)));
}

// A time-varying Set variable reaches the context as a binding: the path expands it to the bound
// knob's value, and the Read's key carries a stamp no later launch gives, since which file each
// frame names is not known when the key is made.
TEST_F(NativeReadPathVariableContextTest, ABindingExpandsAndKeysTheReadForThisLaunchOnly)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    NodePtr set = createStringSet("shot", "B");
    ASSERT_TRUE(read && set);
    const KnobIPtr bound = set->getKnobByName("shot");
    ASSERT_TRUE(bool(bound));

    const RenderContextPtr context = RenderContext::Builder()
                                         .set(RenderContextName::plain("shot"), RenderContextBinding::create(bound, "shot", RenderContext::empty()))
                                         .build();
    {
        ActionContextScope scope(true, context);
        EXPECT_EQ(root + "/B/img.exr", fileKnob(read)->getFileName(0, ViewIdx(0)));
    }

    RenderContextPtr restricted;
    EXPECT_NE(0u, restrictContextToNode(context, read, &restricted));
    ASSERT_TRUE(restricted != nullptr);
    EXPECT_TRUE(restricted->find(RenderContextName::fileStamps()) != nullptr);
}

// Every keyframe of an animated path is stamped under a context, so a file edited at the path
// another frame names re-keys the Read.
TEST_F(NativeReadPathVariableContextTest, EveryKeyframePathKeysTheRead)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "B", 0.25f));
    ASSERT_TRUE(writeSolid(dir, "B2", 0.75f));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    ASSERT_TRUE(bool(read));
    fileKnob(read)->setValueAtTime(1, root + "/[shot]/img.exr", ViewSpec::all(), 0);
    fileKnob(read)->setValueAtTime(10, root + "/[shot]2/img.exr", ViewSpec::all(), 0);

    const U64 before = restrictContextToNode(contextSetting("shot", "B"), read, nullptr);
    EXPECT_NE(0u, before);
    ASSERT_TRUE(writeSolid(dir, "B2", 0.5f, 2 * kSize));
    fileKnob(read)->invalidateFileStamp();
    EXPECT_NE(before, restrictContextToNode(contextSetting("shot", "B"), read, nullptr));
}

// The upstream file lists are memoized for every node one walk visits, and a node with no file of
// its own below a single input shares that input's list.
TEST_F(NativeReadPathVariableContextTest, UpstreamFileListsAreSharedAlongAChain)
{
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead("/nowhere/[shot]/img.exr");
    NodePtr first = createStringSet("other", "x");
    NodePtr second = createStringSet("another", "y");
    ASSERT_TRUE(read && first && second);
    connectNodes(read, first, 0, true);
    connectNodes(first, second, 0, true);

    const std::shared_ptr<const std::vector<KnobFileWPtr>> below = second->getUpstreamPathVariableFiles();
    ASSERT_TRUE(below != nullptr);
    ASSERT_EQ(1u, below->size());
    EXPECT_EQ(fileKnob(read), below->front().lock().get());
    const std::shared_ptr<const std::vector<KnobFileWPtr>> middle = first->getUpstreamPathVariableFiles();
    EXPECT_EQ(below.get(), middle.get());
    EXPECT_EQ(below.get(), read->getUpstreamPathVariableFiles().get());
}

// Below a Set the file read at the overridden path keys every node, by its stamp: another launch
// keys them the same while the file is unchanged, so it finds what an earlier one cached on disk.
TEST_F(NativeReadPathVariableContextTest, NodesBelowASetKeepTheirKeysInAnotherLaunch)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f));
    ASSERT_TRUE(writeSolid(dir, "B", 0.75f));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    NodePtr set = createStringSet("shot", "B");
    NodePtr grade = createGrade();
    ASSERT_TRUE(read && set && grade);
    connectNodes(read, set, 0, true);
    connectNodes(set, grade, 0, true);

    U64 gradeContext = 0;
    U64 setContext = 0;
    const U64 gradeKey = renderKeyOf(grade, &gradeContext);
    const U64 setKey = renderKeyOf(set, &setContext);
    EXPECT_NE(0u, gradeContext);
    EXPECT_NE(0u, setContext);

    actAsAnotherLaunch(0x5e55102u);
    U64 laterContext = 0;
    EXPECT_EQ(gradeKey, renderKeyOf(grade, &laterContext));
    EXPECT_EQ(gradeContext, laterContext);
    EXPECT_EQ(setKey, renderKeyOf(set, &laterContext));
    EXPECT_EQ(setContext, laterContext);
}

// A file rewritten at the overridden path re-keys the nodes below the Set once its stamp is taken
// again, as a Reload does.
TEST_F(NativeReadPathVariableContextTest, ARewriteAtTheOverriddenPathRekeysTheNodesBelowTheSet)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f));
    ASSERT_TRUE(writeSolid(dir, "B", 0.75f));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    NodePtr set = createStringSet("shot", "B");
    NodePtr grade = createGrade();
    ASSERT_TRUE(read && set && grade);
    connectNodes(read, set, 0, true);
    connectNodes(set, grade, 0, true);

    U64 before = 0;
    const U64 keyBefore = renderKeyOf(grade, &before);
    ASSERT_NE(0u, before);
    ASSERT_TRUE(writeSolid(dir, "B", 0.5f, 2 * kSize));
    fileKnob(read)->invalidateFileStamp();
    U64 after = 0;
    EXPECT_NE(keyBefore, renderKeyOf(grade, &after));
    EXPECT_NE(before, after);
}

// The file at the project's path is not what the nodes below the Set read: rewriting it leaves
// their context keys alone. It is in the Read's own hash, which they fold in, as before.
TEST_F(NativeReadPathVariableContextTest, ARewriteAtTheProjectPathLeavesTheContextKeysBelowTheSet)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f));
    ASSERT_TRUE(writeSolid(dir, "B", 0.75f));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    NodePtr set = createStringSet("shot", "B");
    NodePtr grade = createGrade();
    ASSERT_TRUE(read && set && grade);
    connectNodes(read, set, 0, true);
    connectNodes(set, grade, 0, true);

    U64 before = 0;
    (void)renderKeyOf(grade, &before);
    ASSERT_NE(0u, before);
    ASSERT_TRUE(writeSolid(dir, "A", 0.5f, 2 * kSize));
    fileKnob(read)->invalidateFileStamp();
    U64 after = 0;
    (void)renderKeyOf(grade, &after);
    EXPECT_EQ(before, after);
}

// Under two nested Sets the inner one names the file read: the outer one's value never reaches the
// Read, and the node below both keys by the inner one's file through the outer one's key.
TEST_F(NativeReadPathVariableContextTest, NestedSetsKeyBelowByTheInnerSetsFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f));
    ASSERT_TRUE(writeSolid(dir, "B", 0.75f));
    ASSERT_TRUE(writeSolid(dir, "C", 0.5f));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    NodePtr inner = createStringSet("shot", "B");
    NodePtr outer = createStringSet("shot", "C");
    NodePtr grade = createGrade();
    ASSERT_TRUE(read && inner && outer && grade);
    connectNodes(read, inner, 0, true);
    connectNodes(inner, outer, 0, true);
    connectNodes(outer, grade, 0, true);

    U64 context = 0;
    const U64 key = renderKeyOf(grade, &context);
    ASSERT_NE(0u, context);

    actAsAnotherLaunch(0x5e55103u);
    U64 later = 0;
    EXPECT_EQ(key, renderKeyOf(grade, &later));
    EXPECT_EQ(context, later);

    ASSERT_TRUE(writeSolid(dir, "C", 0.125f, 2 * kSize));
    fileKnob(read)->invalidateFileStamp();
    (void)renderKeyOf(grade, &later);
    EXPECT_EQ(context, later);

    ASSERT_TRUE(writeSolid(dir, "B", 0.125f, 2 * kSize));
    fileKnob(read)->invalidateFileStamp();
    (void)renderKeyOf(grade, &later);
    EXPECT_NE(context, later);
}

// A Set of a project variable no path upstream spells changes no file read: the nodes below it get
// no context key, in this launch or another.
TEST_F(NativeReadPathVariableContextTest, ASetOfAVariableNoPathSpellsLeavesTheKeysBelowIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;
    ASSERT_TRUE(bool(project()->addPathVariable("seq", "S", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    NodePtr set = createStringSet("seq", "T");
    NodePtr grade = createGrade();
    ASSERT_TRUE(read && set && grade);
    connectNodes(read, set, 0, true);
    connectNodes(set, grade, 0, true);

    U64 context = 0;
    const U64 key = renderKeyOf(grade, &context);
    EXPECT_EQ(0u, context);
    EXPECT_TRUE(grade->getUpstreamKeyOverlays()->empty());

    actAsAnotherLaunch(0x5e55104u);
    U64 later = 0;
    EXPECT_EQ(key, renderKeyOf(grade, &later));
    EXPECT_EQ(0u, later);
}

// A static Set gives the same context to key by as it requests its input under at any time; an
// animated declaration is a binding in it.
TEST_F(NativeReadPathVariableContextTest, ASetsKeyContextHoldsAtEveryTime)
{
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr set = createStringSet("shot", "B");
    ASSERT_TRUE(bool(set));
    const EffectInstancePtr effect = set->getEffectInstance();
    ASSERT_TRUE(bool(effect));

    RenderContextPtr forKey;
    ASSERT_TRUE(effect->getInputContextForKey(0, RenderContext::empty(), &forKey));
    ASSERT_TRUE(forKey != nullptr);
    EXPECT_FALSE(effect->getInputContextForKey(1, RenderContext::empty(), nullptr));
    for (double time : { 1., 10. }) {
        std::vector<RenderContextPtr> contexts;
        ASSERT_TRUE(effect->getInputContexts(0, time, ViewIdx(0), RenderContext::empty(), &contexts));
        ASSERT_EQ(1u, contexts.size());
        EXPECT_EQ(forKey->hash(), contexts.front()->hash()) << "at " << time;
    }

    KnobString* value = dynamic_cast<KnobString*>(set->getKnobByName("shot").get());
    ASSERT_TRUE(value != NULL);
    value->setValueAtTime(1., std::string("B"), ViewSpec::all(), 0);
    value->setValueAtTime(10., std::string("C"), ViewSpec::all(), 0);
    ASSERT_TRUE(effect->getInputContextForKey(0, RenderContext::empty(), &forKey));
    ASSERT_TRUE(forKey != nullptr);
    const RenderContextValue* shot = forKey->find(RenderContextName::plain("shot"));
    ASSERT_TRUE(shot != nullptr);
    EXPECT_TRUE(std::holds_alternative<RenderContextBinding>(*shot));
}

// Each node lists the nearest Sets upstream it keys by: none beyond the first on a path, none that
// sets a variable no path reads, and one shared empty list along a chain without any.
TEST_F(NativeReadPathVariableContextTest, NodesListTheNearestKeyingSetsUpstream)
{
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;
    ASSERT_TRUE(bool(project()->addPathVariable("seq", "S", &error))) << error;
    ASSERT_TRUE(bool(project()->addPathVariable("other", "O", &error))) << error;

    NodePtr read = createRead("/nowhere/[seq]/[shot]/img.exr");
    NodePtr setA = createStringSet("shot", "B");
    NodePtr middle = createGrade();
    NodePtr setB = createStringSet("seq", "T");
    NodePtr grade = createGrade();
    ASSERT_TRUE(read && setA && middle && setB && grade);
    connectNodes(read, setA, 0, true);
    connectNodes(setA, middle, 0, true);
    connectNodes(middle, setB, 0, true);
    connectNodes(setB, grade, 0, true);

    const Node::KeyOverlaysPtr belowB = grade->getUpstreamKeyOverlays();
    ASSERT_TRUE(belowB != nullptr);
    ASSERT_EQ(1u, belowB->size());
    EXPECT_EQ(setB.get(), belowB->front().node.lock().get());
    EXPECT_EQ(0, belowB->front().inputNb);
    const Node::KeyOverlaysPtr belowA = middle->getUpstreamKeyOverlays();
    ASSERT_TRUE(belowA != nullptr);
    ASSERT_EQ(1u, belowA->size());
    EXPECT_EQ(setA.get(), belowA->front().node.lock().get());

    NodePtr plainRead = createRead("/nowhere/[shot]/img.exr");
    NodePtr unread = createStringSet("other", "P");
    NodePtr first = createGrade();
    NodePtr second = createGrade();
    ASSERT_TRUE(plainRead && unread && first && second);
    connectNodes(plainRead, unread, 0, true);
    connectNodes(unread, first, 0, true);
    connectNodes(first, second, 0, true);
    const Node::KeyOverlaysPtr none = second->getUpstreamKeyOverlays();
    ASSERT_TRUE(none != nullptr);
    EXPECT_TRUE(none->empty());
    EXPECT_EQ(none.get(), first->getUpstreamKeyOverlays().get());
    EXPECT_EQ(none.get(), plainRead->getUpstreamKeyOverlays().get());
}

// An animated declaration names a file per frame, which a key cannot list without evaluating it:
// the nodes below such a Set key for this launch only.
TEST_F(NativeReadPathVariableContextTest, AnAnimatedSetKeysTheNodesBelowItForThisLaunchOnly)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeSolid(dir, "A", 0.25f));
    ASSERT_TRUE(writeSolid(dir, "B", 0.75f));
    ASSERT_TRUE(writeSolid(dir, "C", 0.5f));
    const std::string root = dir.path().toStdString();
    std::string error;
    ASSERT_TRUE(bool(project()->addPathVariable("shot", "A", &error))) << error;

    NodePtr read = createRead(root + "/[shot]/img.exr");
    NodePtr set = createStringSet("shot", "B");
    NodePtr grade = createGrade();
    ASSERT_TRUE(read && set && grade);
    KnobString* value = dynamic_cast<KnobString*>(set->getKnobByName("shot").get());
    ASSERT_TRUE(value != NULL);
    value->setValueAtTime(1., std::string("B"), ViewSpec::all(), 0);
    value->setValueAtTime(10., std::string("C"), ViewSpec::all(), 0);
    connectNodes(read, set, 0, true);
    connectNodes(set, grade, 0, true);

    U64 context = 0;
    const U64 key = renderKeyOf(grade, &context);
    ASSERT_NE(0u, context);

    actAsAnotherLaunch(0x5e55105u);
    U64 later = 0;
    EXPECT_NE(key, renderKeyOf(grade, &later));
    EXPECT_NE(context, later);
}
