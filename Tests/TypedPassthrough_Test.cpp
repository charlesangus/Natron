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

#include <cstdint>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "DataKindTestEffect.h"
#include "ImageFileTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/TypedPassthrough.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

// The checkable form of "appears in the node menu": the plugin is registered with AppManager
// (so the node graph UI would list it) and can be instantiated by its plugin id, and the
// instantiated node reports that same id back.
TEST_F(BaseTest, TypedPassthroughIsRegisteredAndInstantiable)
{
    Plugin* p = appPTR->getPluginBinary(QString::fromUtf8(PLUGINID_NATRON_TYPEDPASSTHROUGH), -1, -1, false);

    ASSERT_TRUE(p != NULL);

    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_TYPEDPASSTHROUGH));

    ASSERT_TRUE(bool(node));
    EXPECT_EQ(std::string(PLUGINID_NATRON_TYPEDPASSTHROUGH), node->getPluginID());
}

// Mirrors DataKind_Test.cpp's DotFedByImageSourceResolvesToImage: a freshly connected
// TypedPassthrough has no declared kind of its own (eDataKindPolymorphic), so its effective
// output kind must resolve structurally to whatever feeds it, here an image-kind generator.
TEST_F(BaseTest, TypedPassthroughFedByImageSourceResolvesToImage)
{
    NodePtr generator = createNode(_generatorPluginID);
    NodePtr proof = createNode(QString::fromUtf8(PLUGINID_NATRON_TYPEDPASSTHROUGH));

    ASSERT_TRUE(generator && proof);

    connectNodes(generator, proof, 0, true);

    EXPECT_EQ(eDataKindImage, proof->getEffectiveOutputDataKind());
}

// Mirrors DataKind_Test.cpp's DisconnectedDotResolvesUnconstrained: with nothing feeding it,
// TypedPassthrough resolves to eDataKindPolymorphic itself -- "no constraint yet", not a
// fallback to image.
TEST_F(BaseTest, DisconnectedTypedPassthroughResolvesUnconstrained)
{
    NodePtr proof = createNode(QString::fromUtf8(PLUGINID_NATRON_TYPEDPASSTHROUGH));

    ASSERT_TRUE(bool(proof));

    EXPECT_EQ(eDataKindPolymorphic, proof->getEffectiveOutputDataKind());
}

// Mirrors DataKind_Test.cpp's DotChainContradictionRejectedFromUpstreamSide: a contradiction
// introduced through a TypedPassthrough chain must be rejected exactly as it would be through
// a Dot, proving the proof node participates in kind resolution with no special-casing.
TEST_F(BaseTest, TypedPassthroughChainContradictionRejected)
{
    NodePtr deepSource = createNode(QString::fromUtf8(kTestPluginIDDataKindDeepSource));
    NodePtr proof = createNode(QString::fromUtf8(PLUGINID_NATRON_TYPEDPASSTHROUGH));
    NodePtr imageSink = createNode(QString::fromUtf8(kTestPluginIDDataKindImageSink));

    ASSERT_TRUE(deepSource && proof && imageSink);

    connectNodes(deepSource, proof, 0, true);
    EXPECT_EQ(eDataKindDeep, proof->getEffectiveOutputDataKind());

    NodePtr conflictingNode;
    Node::CanConnectInputReturnValue ret = imageSink->canConnectInput(proof, 0, &conflictingNode);

    EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, ret);
    EXPECT_EQ(proof.get(), conflictingNode.get());
}

// Renders SeNoise -> Write twice, once directly and once with TypedPassthrough spliced in
// between generator and writer, and asserts the two renders are pixel-for-pixel identical.
// This is the substantive check that inserting the proof node mid-chain does not alter the
// rendered result: NativeEffectBase gives TypedPassthrough no render() override of its own, so
// this exercises the isIdentity() route (the same one Dot/NoOpBase use), not a pixel copy.
TEST_F(BaseTest, TypedPassthroughMidChainRendersIdentically)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    const std::string directPath = (tmp.path() + QLatin1String("/direct.exr")).toStdString();
    const std::string throughProofPath = (tmp.path() + QLatin1String("/through_proof.exr")).toStdString();

    Format f(0, 0, 16, 16, "typedPassthroughRenderFormat", 1.);
    getApp()->getProject()->setOrAddProjectFormat(f);

    // Render 1: generator -> writer directly.
    {
        NodePtr generator = createNode(_generatorPluginID);
        NodePtr writer = createNativeWriter(directPath);
        ASSERT_TRUE(generator && writer);

        KnobChoice* bitDepth = dynamic_cast<KnobChoice*>(writer->getKnobByName("bitDepth").get());
        ASSERT_TRUE(bitDepth != NULL);
        bitDepth->setValueFromID("32f", 0);

        KnobChoice* compression = dynamic_cast<KnobChoice*>(writer->getKnobByName("compression").get());
        ASSERT_TRUE(compression != NULL);
        compression->setValueFromID("none", 0);

        writer->setOutputFilesForWriter(directPath);
        connectNodes(generator, writer, 0, true);

        OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
        ASSERT_TRUE(writerEffect != NULL);

        std::list<AppInstance::RenderWork> works;
        works.push_back(AppInstance::RenderWork(writerEffect, 1, 1, 1, false));
        getApp()->startWritersRendering(eRenderModeBlocking, works);
    }

    // Render 2: generator -> TypedPassthrough -> writer.
    {
        NodePtr generator = createNode(_generatorPluginID);
        NodePtr proof = createNode(QString::fromUtf8(PLUGINID_NATRON_TYPEDPASSTHROUGH));
        NodePtr writer = createNativeWriter(throughProofPath);
        ASSERT_TRUE(generator && proof && writer);

        KnobChoice* bitDepth = dynamic_cast<KnobChoice*>(writer->getKnobByName("bitDepth").get());
        ASSERT_TRUE(bitDepth != NULL);
        bitDepth->setValueFromID("32f", 0);

        KnobChoice* compression = dynamic_cast<KnobChoice*>(writer->getKnobByName("compression").get());
        ASSERT_TRUE(compression != NULL);
        compression->setValueFromID("none", 0);

        writer->setOutputFilesForWriter(throughProofPath);
        connectNodes(generator, proof, 0, true);
        connectNodes(proof, writer, 0, true);

        OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
        ASSERT_TRUE(writerEffect != NULL);

        std::list<AppInstance::RenderWork> works;
        works.push_back(AppInstance::RenderWork(writerEffect, 1, 1, 1, false));
        getApp()->startWritersRendering(eRenderModeBlocking, works);
    }

    ASSERT_TRUE(QFile::exists(QString::fromStdString(directPath)));
    ASSERT_TRUE(QFile::exists(QString::fromStdString(throughProofPath)));

    static const char* const kChannels[] = { "R", "G", "B", "A" };
    for (size_t c = 0; c < sizeof(kChannels) / sizeof(kChannels[0]); ++c) {
        std::vector<float> direct, throughProof;
        int directWidth = 0, directHeight = 0, throughProofWidth = 0, throughProofHeight = 0;
        std::string error;

        ASSERT_TRUE(readExrChannel(directPath, kChannels[c], &direct, &directWidth, &directHeight, &error)) << error;
        ASSERT_TRUE(readExrChannel(throughProofPath, kChannels[c], &throughProof, &throughProofWidth, &throughProofHeight, &error)) << error;

        ASSERT_EQ(directWidth, throughProofWidth);
        ASSERT_EQ(directHeight, throughProofHeight);
        ASSERT_EQ(direct.size(), throughProof.size());

        for (size_t i = 0; i < direct.size(); ++i) {
            EXPECT_EQ(direct[i], throughProof[i]) << "channel " << kChannels[c] << " pixel " << i << " differs";
        }

        if (std::string(kChannels[c]) == "R") {
            std::set<float> distinctValues(direct.begin(), direct.end());
            EXPECT_GT(distinctValues.size(), (size_t)1) << "generator produced a degenerate (uniform) image; this test would pass vacuously";
        }
    }

    QFile::remove(QString::fromStdString(directPath));
    QFile::remove(QString::fromStdString(throughProofPath));
} // TEST_F(BaseTest, TypedPassthroughMidChainRendersIdentically)
