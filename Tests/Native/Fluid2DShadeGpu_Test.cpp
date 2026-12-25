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

#include <ofxNatron.h>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Fluid/Fluid2D.h"
#include "Engine/Nodes/Fluid/Fluid2DShade.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Image/StagedImageEffect.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const int kFormatWidth = 64;
const int kFormatHeight = 32;
const double kFireFrame = 24.;

// The GPU may fuse the multiply-adds of the emission table's interpolation, and its exp differs
// from the CPU's in the last bits.
const ParityTolerance kFluid2DShadeTolerance = ParityTolerance::transcendental();

GpuQuery
eligibleQuery()
{
    GpuQuery q;
    q.time = kFireFrame;
    q.view = ViewIdx(0);
    q.plane = ImageLayerDesc::mapNCompsToColorLayer(4);
    q.nComps = 4;
    q.bitDepth = eImageBitDepthFloat;

    return q;
}
} // namespace

class Fluid2DShadeGpuTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    // A Fluid2DShade over a Fluid2D in a Closed box burning a hot, dense, fuelled disc.
    NodePtr addShadedFire()
    {
        NodePtr fluid = add(PLUGINID_NATRON_FLUID2D);
        NodePtr source = add(PLUGINID_NATRON_RADIAL);
        NodePtr shade = add(PLUGINID_NATRON_FLUID2DSHADE);

        if (!fluid || !source || !shade) {
            return NodePtr();
        }
        KnobIntPtr size = std::dynamic_pointer_cast<KnobInt>(fluid->getKnobByName(kNatronParamFormatSize));
        EXPECT_TRUE(size != NULL);
        if (size) {
            size->setValue(kFormatWidth, ViewSpec::all(), 0);
            size->setValue(kFormatHeight, ViewSpec::all(), 1);
        }
        EXPECT_TRUE(setKnobValue(source, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
        EXPECT_TRUE(setKnobValues(source, kNativeGeneratorParamBottomLeft, { 26., 2. }));
        EXPECT_TRUE(setKnobValues(source, kNativeGeneratorParamSize, { 12., 8. }));
        EXPECT_TRUE(setKnobValues(source, kRadialParamSoftness, { 0. }));
        EXPECT_TRUE(setKnobValue(fluid, kFluid2DParamBoundary, std::string("closed")));
        EXPECT_TRUE(setKnobValue(fluid, kFluid2DParamFuelChannel, std::string("alpha")));
        connectNodes(source, fluid, Fluid2D::kInputSource, true);
        connectNodes(fluid, shade, kFluid2DShadeInputSource, true);

        return shade;
    }

    void expectParity(const NodePtr& shade,
                      const std::string& what)
    {
        const RectI window(0, 0, kFormatWidth, kFormatHeight);
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ shade }), shade, window, kFireFrame);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << what << ": " << result.error;
        EXPECT_TRUE(result.ranInRegion(shade)) << what;
        ASSERT_EQ(result.cpu.size(), result.gpu.size()) << what;
        double alphaTotal = 0.;
        for (std::size_t i = 3; i < result.cpu.size(); i += 4) {
            alphaTotal += result.cpu[i];
        }
        EXPECT_GT(alphaTotal, 0.) << what << ": nothing was shaded";
        const ImageDiff diff = compareImages(result.cpu, result.gpu, kFluid2DShadeTolerance);
        EXPECT_EQ(0u, diff.mismatches) << what << ": worst " << diff.worstAbsolute << ", first at float " << diff.firstMismatchIndex;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(Fluid2DShadeGpuTest, EligibilityFollowsTheBitDepth)
{
#ifdef NATRON_HAVE_GPU
    const bool supported = true;
#else
    const bool supported = false;
#endif
    NodePtr shade = addShadedFire();
    ASSERT_TRUE(shade != NULL);
    StagedImageEffect* effect = dynamic_cast<StagedImageEffect*>(shade->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    EXPECT_EQ(supported, effect->canRenderOnGpu(eligibleQuery()));
    for (ImageBitDepthEnum depth : { eImageBitDepthByte, eImageBitDepthShort, eImageBitDepthHalf }) {
        GpuQuery q = eligibleQuery();
        q.bitDepth = depth;
        EXPECT_FALSE(effect->canRenderOnGpu(q)) << "bit depth " << (int)depth;
    }
}

TEST_F(Fluid2DShadeGpuTest, BlackbodyMatchesTheCpuFrame)
{
    NodePtr shade = addShadedFire();
    ASSERT_TRUE(shade != NULL);
    expectParity(shade, "blackbody");
    ASSERT_TRUE(setKnobValues(shade, kFluid2DShadeParamPhysical, { 1. }));
    expectParity(shade, "blackbody, physical");
}

TEST_F(Fluid2DShadeGpuTest, RampFromTemperatureMatchesTheCpuFrame)
{
    NodePtr shade = addShadedFire();
    ASSERT_TRUE(shade != NULL);
    ASSERT_TRUE(setKnobValue(shade, kFluid2DShadeParamEmissionMode, std::string(kFluid2DShadeEmissionRamp)));
    ASSERT_TRUE(setKnobValue(shade, kFluid2DShadeParamColorSource, std::string(kFluid2DShadeColorSourceTemperature)));
    ASSERT_TRUE(setKnobValues(shade, kFluid2DShadeParamColorSourceHigh, { 2. }));
    expectParity(shade, "ramp from temperature");
}
