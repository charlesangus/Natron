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
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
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
