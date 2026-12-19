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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "Native/CryptomatteTestSource.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/Nodes/Keyer/Cryptomatte.h"
#include "Engine/Nodes/Keyer/CryptomatteSupport.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kTime = 1.;

StagedImageEffect*
effectOf(const NodePtr& node)
{
    return node ? dynamic_cast<StagedImageEffect*>(node->getEffectInstance().get()) : NULL;
}

GpuQuery
eligibleQuery()
{
    GpuQuery q;

    q.time = kTime;
    q.plane = ImageLayerDesc::getRGBAComponents();
    q.nComps = 4;
    q.bitDepth = eImageBitDepthFloat;

    return q;
}
} // namespace

class NativeCryptomatteGpuTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        CryptomatteTest::registerCryptomatteTestSourceOnce();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, CryptomatteTest::kWidth, CryptomatteTest::kHeight, "nativeCryptomatteGpu16x8", 1.));
    }

    NodePtr makeKeyer(int scenario,
                      const std::string& matteList)
    {
        NodePtr source = createNodeAtMajor(getApp(), kCryptomatteTestSourceID, -1);
        EXPECT_TRUE(bool(source));
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_CRYPTOMATTE), PLUGIN_MAJOR_NATRON_CRYPTOMATTE);
        EXPECT_TRUE(bool(node));
        if (!source || !node) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValues(source, kCryptomatteTestSourceParamScenario, { (double)scenario }));
        connectNodes(source, node, kCryptomatteInputSource, true);
        EXPECT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, matteList));

        return node;
    }

    void expectParity(const NodePtr& node,
                      const std::string& what)
    {
        const RectI window(0, 0, CryptomatteTest::kWidth, CryptomatteTest::kHeight);
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ node }), node, window, kTime);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << what << ": " << result.error;
        EXPECT_TRUE(result.ranInRegion(node)) << what;
        ASSERT_EQ(result.cpu.size(), result.gpu.size()) << what;
        const ImageDiff diff = compareImages(result.cpu, result.gpu, ParityTolerance::arithmetic());
        EXPECT_EQ(0u, diff.mismatches) << what << ": worst " << diff.worstAbsolute << ", first at float " << diff.firstMismatchIndex;
    }
};

TEST_F(NativeCryptomatteGpuTest, EligibilityFollowsTheSupportedSettings)
{
#ifdef NATRON_HAVE_GPU
    const bool supported = true;
#else
    const bool supported = false;
#endif
    NodePtr node = makeKeyer(CryptomatteTest::eScenarioObject, CryptomatteTest::kAlpha);
    ASSERT_TRUE(bool(node));
    StagedImageEffect* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery()));
    for (ImageBitDepthEnum depth : { eImageBitDepthByte, eImageBitDepthShort, eImageBitDepthHalf }) {
        GpuQuery q = eligibleQuery();
        q.bitDepth = depth;
        EXPECT_FALSE(effect->canRenderOnGpu(q)) << "bit depth " << (int)depth;
    }

    // Without metadata the CPU posts the error.
    NodePtr bare = makeKeyer(CryptomatteTest::eScenarioNoMetadata, CryptomatteTest::kAlpha);
    StagedImageEffect* bareEffect = effectOf(bare);
    ASSERT_TRUE(bareEffect != NULL);
    EXPECT_FALSE(bareEffect->canRenderOnGpu(eligibleQuery()));
}

TEST_F(NativeCryptomatteGpuTest, MatchesTheCpu)
{
    NodePtr node = makeKeyer(CryptomatteTest::eScenarioObject, "chars/alpha, props/gamma");
    ASSERT_TRUE(bool(node));
    expectParity(node, "alpha and gamma");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string("chars/*")));
    expectParity(node, "chars/*");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamOutputChannel, std::string(kCryptomatteOutputChannelRed)));
    ASSERT_TRUE(setKnobValues(node, kCryptomatteParamMatteOnly, { 1. }));
    expectParity(node, "matte only, to red");

    ASSERT_TRUE(setKnobValues(node, kCryptomatteParamPreviewMode, { 1. }));
    expectParity(node, "preview");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string()));
    expectParity(node, "preview, nothing listed");
}

TEST_F(NativeCryptomatteGpuTest, MatchesTheCpuWithoutManifest)
{
    NodePtr node = makeKeyer(CryptomatteTest::eScenarioObjectNoManifest, CryptomatteSupport::formatHashEntry(CryptomatteTest::idOf(CryptomatteTest::kBeta)));
    ASSERT_TRUE(bool(node));
    expectParity(node, "beta by ID");
}

TEST_F(NativeCryptomatteGpuTest, MatchesTheCpuOnTheSecondSet)
{
    NodePtr node = makeKeyer(CryptomatteTest::eScenarioObjectAndMaterial, CryptomatteTest::kBlue);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamLayer, std::string(CryptomatteTest::kMaterialSet)));
    expectParity(node, "blue in CryptoMaterial");
}
