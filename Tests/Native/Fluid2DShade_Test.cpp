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
#include <cmath>
#include <list>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include <ofxNatron.h>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "RenderBothWays.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Fluid/Fluid2D.h"
#include "Engine/Nodes/Fluid/Fluid2DShade.h"
#include "Engine/Nodes/Generator/Radial.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Raw/RawColorMath.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const int kFormatWidth = 64;
const int kFormatHeight = 32;
const int kFireFrame = 24;

const ParityTolerance kFluid2DShadeTolerance = ParityTolerance::transcendental();

struct KnobExpectation {
    const char* name;
    const char* label;
};

const KnobExpectation kLabels[] = {
    { kFluid2DShadeParamAbsorption, "Absorption" },
    { kFluid2DShadeParamScatterColor, "Scatter Color" },
    { kFluid2DShadeParamEmissionMode, "Emission Mode" },
    { kFluid2DShadeParamColorSource, "Color Source" },
    { kFluid2DShadeParamColorSourceLow, "Color Source Low" },
    { kFluid2DShadeParamColorSourceHigh, "Color Source High" },
    { kFluid2DShadeParamMinTemperature, "Min Temperature" },
    { kFluid2DShadeParamMaxTemperature, "Max Temperature" },
    { kFluid2DShadeParamPhysical, "Physical" },
    { kFluid2DShadeParamRamp, "Ramp" },
    { kFluid2DShadeParamIntensity, "Intensity" },
};

// Linear sRGB from XYZ, row-major.
std::vector<double>
xyzToSrgb()
{
    const std::optional<RawColorMath::Mat3> m = RawColorMath::invert(RawColorMath::srgbToXyz());
    EXPECT_TRUE(m.has_value());

    return m ? std::vector<double>(m->begin(), m->end()) : std::vector<double>(9, 0.);
}

ImageLayerDesc
fluidLayer(const char* name)
{
    return ImageLayerDesc(name, std::vector<std::string>(1, name));
}

bool
renderPlane(const NodePtr& node,
            int frame,
            const ImageLayerDesc& layer,
            RenderedPlane* plane)
{
    std::vector<RenderedPlane> planes;
    std::string error;

    if (!renderNodePlanesDirect(node, (double)frame, ViewIdx(0), 0, RectI(0, 0, kFormatWidth, kFormatHeight), std::list<ImageLayerDesc>(1, layer), &planes, &error, true) || (planes.size() != 1)) {
        ADD_FAILURE() << layer.getLayerID() << " at frame " << frame << ": " << error;

        return false;
    }
    *plane = planes.front();

    return true;
}

Fluid2DShade*
shadeOf(const NodePtr& node)
{
    return node ? dynamic_cast<Fluid2DShade*>(node->getEffectInstance().get()) : 0;
}
} // namespace

class Fluid2DShadeTest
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

    NodePtr addFluid()
    {
        NodePtr node = add(PLUGINID_NATRON_FLUID2D);

        if (node) {
            KnobIntPtr size = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(kNatronParamFormatSize));
            EXPECT_TRUE(size != NULL);
            if (size) {
                size->setValue(kFormatWidth, ViewSpec::all(), 0);
                size->setValue(kFormatHeight, ViewSpec::all(), 1);
            }
        }

        return node;
    }

    // A Fluid2D in a Closed box burning a hot, dense, fuelled disc near the bottom of the format.
    NodePtr addFire()
    {
        NodePtr node = addFluid();
        NodePtr source = add(PLUGINID_NATRON_RADIAL);

        if (!node || !source) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValue(source, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
        EXPECT_TRUE(setKnobValues(source, kNativeGeneratorParamBottomLeft, { 26., 2. }));
        EXPECT_TRUE(setKnobValues(source, kNativeGeneratorParamSize, { 12., 8. }));
        EXPECT_TRUE(setKnobValues(source, kRadialParamSoftness, { 0. }));
        EXPECT_TRUE(setKnobValue(node, kFluid2DParamBoundary, std::string("closed")));
        EXPECT_TRUE(setKnobValue(node, kFluid2DParamFuelChannel, std::string("alpha")));
        connectNodes(source, node, Fluid2D::kInputSource, true);

        return node;
    }

    NodePtr addShade(const NodePtr& fluid)
    {
        NodePtr node = add(PLUGINID_NATRON_FLUID2DSHADE);

        if (node && fluid) {
            connectNodes(fluid, node, kFluid2DShadeInputSource, true);
        }

        return node;
    }

    // Every pixel of shade's colour plane against Fluid2DShade::shadePixel() over the fluid's own layers.
    void expectShadesTheLayers(const NodePtr& fluid,
                               const NodePtr& shade,
                               const std::string& what)
    {
        Fluid2DShade* effect = shadeOf(shade);
        ASSERT_TRUE(effect != NULL) << what;
        RenderedPlane density;
        RenderedPlane flame;
        RenderedPlane temperature;
        RenderedPlane color;
        ASSERT_TRUE(renderPlane(fluid, kFireFrame, fluidLayer(kFluid2DLayerDensity), &density)) << what;
        ASSERT_TRUE(renderPlane(fluid, kFireFrame, fluidLayer(kFluid2DLayerFlame), &flame)) << what;
        ASSERT_TRUE(renderPlane(fluid, kFireFrame, fluidLayer(kFluid2DLayerTemperature), &temperature)) << what;
        ASSERT_TRUE(renderPlane(shade, kFireFrame, ImageLayerDesc::getRGBAComponents(), &color)) << what;
        const std::size_t nPixels = (std::size_t)kFormatWidth * kFormatHeight;
        ASSERT_EQ(nPixels, density.pixels.size()) << what;
        ASSERT_EQ(nPixels, flame.pixels.size()) << what;
        ASSERT_EQ(nPixels, temperature.pixels.size()) << what;
        ASSERT_EQ(nPixels * 4, color.pixels.size()) << what;

        const Fluid2DShade::Shading shading = effect->shading((double)kFireFrame, ViewIdx(0));
        std::vector<float> want(nPixels * 4, 0.f);
        double flameTotal = 0.;
        double alphaTotal = 0.;
        for (std::size_t i = 0; i < nPixels; ++i) {
            Fluid2DShade::shadePixel(shading, density.pixels[i], flame.pixels[i], temperature.pixels[i], &want[i * 4]);
            flameTotal += flame.pixels[i];
            alphaTotal += color.pixels[i * 4 + 3];
        }
        EXPECT_GT(flameTotal, 0.) << what << ": the fluid has no flame to shade";
        EXPECT_GT(alphaTotal, 0.) << what << ": the smoke is fully transparent";
        const ImageDiff diff = compareImages(want, color.pixels, kFluid2DShadeTolerance);
        EXPECT_EQ(0u, diff.mismatches) << what << ": worst " << diff.worstAbsolute << ", first at float " << diff.firstMismatchIndex;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(Fluid2DShadeTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_FLUID2DSHADE, PLUGIN_MAJOR_NATRON_FLUID2DSHADE, "Fluid2DShade");
}

TEST_F(Fluid2DShadeTest, EveryControlIsAKnobLabelledWithItsReadableNameAndATooltip)
{
    NodePtr node = add(PLUGINID_NATRON_FLUID2DSHADE);
    ASSERT_TRUE(node != NULL);
    for (const KnobExpectation& expected : kLabels) {
        KnobIPtr knob = node->getKnobByName(expected.name);
        ASSERT_TRUE(knob != NULL) << expected.name;
        EXPECT_EQ(std::string(expected.label), knob->getLabel()) << expected.name;
        EXPECT_FALSE(knob->getHintToolTip().empty()) << expected.name;
    }
}

TEST_F(Fluid2DShadeTest, BlackbodyAt1500KIsOrangeRed)
{
    const std::vector<double> m = xyzToSrgb();
    float rgb[3];
    const double Y = Fluid2DShade::blackBodyRgb(1500., m.data(), rgb);

    EXPECT_GT(Y, 0.);
    EXPECT_GT(rgb[0], rgb[1]);
    EXPECT_GT(rgb[1], rgb[2]);
    EXPECT_LT(rgb[2], 0.05f * rgb[0]);
    EXPECT_GE(rgb[2], 0.f);
}

TEST_F(Fluid2DShadeTest, BlackbodyAt6500KIsNearWhite)
{
    const std::vector<double> m = xyzToSrgb();
    float rgb[3];
    const double Y = Fluid2DShade::blackBodyRgb(6500., m.data(), rgb);

    EXPECT_GT(Y, 0.);
    const float lo = std::min(rgb[0], std::min(rgb[1], rgb[2]));
    const float hi = std::max(rgb[0], std::max(rgb[1], rgb[2]));
    EXPECT_GT(lo, 0.f);
    EXPECT_LT(hi / lo, 1.1f) << rgb[0] << " " << rgb[1] << " " << rgb[2];
    // Scaled to a luminance of 1, not to the black body's radiance.
    EXPECT_NEAR(1., 0.2126729 * rgb[0] + 0.7151522 * rgb[1] + 0.0721750 * rgb[2], 1e-4);
}

TEST_F(Fluid2DShadeTest, HotterBlackBodiesAreBrighter)
{
    const std::vector<double> m = xyzToSrgb();
    float rgb[3];
    const double cool = Fluid2DShade::blackBodyRgb(1000., m.data(), rgb);
    const double hot = Fluid2DShade::blackBodyRgb(3000., m.data(), rgb);

    EXPECT_GT(hot, 100. * cool);
}

TEST_F(Fluid2DShadeTest, ShadePixelFollowsTheSmokeAndFireFormulas)
{
    Fluid2DShade::Shading s;
    s.absorption = 2.f;
    s.scatter[0] = 0.5f;
    s.scatter[1] = 0.25f;
    s.scatter[2] = 1.f;
    s.intensity = 3.f;
    s.emission.assign((std::size_t)Fluid2DShade::kEmissionTableSize * 3, 0.f);
    for (int i = 0; i < Fluid2DShade::kEmissionTableSize; ++i) {
        const float u = (float)i / (float)(Fluid2DShade::kEmissionTableSize - 1);
        s.emission[(std::size_t)i * 3 + 0] = 1.f;
        s.emission[(std::size_t)i * 3 + 1] = u;
        s.emission[(std::size_t)i * 3 + 2] = 0.f;
    }
    float rgba[4];

    Fluid2DShade::shadePixel(s, 0.f, 0.f, 0.f, rgba);
    for (int c = 0; c < 4; ++c) {
        EXPECT_EQ(0.f, rgba[c]) << c;
    }

    Fluid2DShade::shadePixel(s, 0.5f, 0.f, 0.f, rgba);
    const float alpha = 1.f - std::exp(-1.f);
    EXPECT_NEAR(alpha, rgba[3], 1e-6);
    EXPECT_NEAR(0.5f * alpha, rgba[0], 1e-6);
    EXPECT_NEAR(0.25f * alpha, rgba[1], 1e-6);
    EXPECT_NEAR(alpha, rgba[2], 1e-6);

    // Fire is light: it adds colour and leaves the alpha at the smoke's.
    Fluid2DShade::shadePixel(s, 0.f, 0.5f, 0.f, rgba);
    EXPECT_EQ(0.f, rgba[3]);
    EXPECT_NEAR(3.f * 0.5f * 1.f, rgba[0], 1e-5);
    EXPECT_NEAR(3.f * 0.5f * 0.5f, rgba[1], 1e-5);
    EXPECT_EQ(0.f, rgba[2]);

    s.fromTemperature = true;
    s.low = 2.f;
    s.high = 4.f;
    Fluid2DShade::shadePixel(s, 0.f, 1.f, 3.f, rgba);
    EXPECT_NEAR(3.f * 0.5f, rgba[1], 1e-5);
    Fluid2DShade::shadePixel(s, 0.f, 1.f, 10.f, rgba);
    EXPECT_NEAR(3.f, rgba[1], 1e-5);

    const float bad[] = { -1.f, std::nanf(""), INFINITY };
    for (float v : bad) {
        Fluid2DShade::shadePixel(s, v, v, v, rgba);
        for (int c = 0; c < 4; ++c) {
            EXPECT_EQ(0.f, rgba[c]) << v << " channel " << c;
        }
    }
}

TEST_F(Fluid2DShadeTest, PhysicalDimsCoolerTemperatures)
{
    NodePtr node = add(PLUGINID_NATRON_FLUID2DSHADE);
    Fluid2DShade* effect = shadeOf(node);
    ASSERT_TRUE(effect != NULL);
    const auto sum = [](const Fluid2DShade::Shading& s, int i) {
        return s.emission[(std::size_t)i * 3] + s.emission[(std::size_t)i * 3 + 1] + s.emission[(std::size_t)i * 3 + 2];
    };
    const int last = Fluid2DShade::kEmissionTableSize - 1;

    const Fluid2DShade::Shading normalised = effect->shading(1., ViewIdx(0));
    ASSERT_EQ((std::size_t)Fluid2DShade::kEmissionTableSize * 3, normalised.emission.size());
    EXPECT_GT(sum(normalised, 0), 0.1f * sum(normalised, last));

    ASSERT_TRUE(setKnobValues(node, kFluid2DShadeParamPhysical, { 1. }));
    const Fluid2DShade::Shading physical = effect->shading(1., ViewIdx(0));
    EXPECT_LT(sum(physical, 0), 0.01f * sum(physical, last));
    for (std::size_t i = 0; i < physical.emission.size(); ++i) {
        EXPECT_GE(physical.emission[i], 0.f) << i;
        EXPECT_LE(physical.emission[i], normalised.emission[i] * (1.f + 1e-6f)) << i;
    }
}

TEST_F(Fluid2DShadeTest, ByDefaultTheFlameOfDefaultBurningOutshinesOpaqueSmokeAtMaxTemperature)
{
    NodePtr fluid = addFluid();
    NodePtr shade = add(PLUGINID_NATRON_FLUID2DSHADE);
    Fluid2DShade* effect = shadeOf(shade);
    ASSERT_TRUE(fluid && effect);
    KnobDoublePtr burnRate = std::dynamic_pointer_cast<KnobDouble>(fluid->getKnobByName(kFluid2DParamBurnRate));
    ASSERT_TRUE(burnRate != NULL);
    // The flame where a full unit of fuel burns for one frame at the default Burn Rate.
    const float flame = 1.f - std::exp(-(float)burnRate->getValue());

    const Fluid2DShade::Shading s = effect->shading(1., ViewIdx(0));
    EXPECT_LE(s.high, flame) << "the default fire never reaches Max Temperature";

    float smoke[4];
    float fire[4];
    float hotter[4];
    Fluid2DShade::shadePixel(s, 4.f, 0.f, 0.f, smoke);
    Fluid2DShade::shadePixel(s, 4.f, flame, 0.f, fire);
    Fluid2DShade::shadePixel(s, 4.f, 2.f * flame, 0.f, hotter);
    float light[3];
    for (int c = 0; c < 3; ++c) {
        light[c] = fire[c] - smoke[c];
        // Past Color Source High only the brightness grows, so the colour is already the hottest one.
        EXPECT_NEAR(2.f * light[c], hotter[c] - smoke[c], 1e-4f) << c;
    }
    EXPECT_GT(light[0], light[1]);
    EXPECT_GT(light[1], light[2]);
    const float lightLuma = 0.2126f * light[0] + 0.7152f * light[1] + 0.0722f * light[2];
    const float smokeLuma = 0.2126f * smoke[0] + 0.7152f * smoke[1] + 0.0722f * smoke[2];
    EXPECT_GT(lightLuma, smokeLuma) << "the default fire is dimmer than the smoke over it";
}

TEST_F(Fluid2DShadeTest, ZeroDensityGivesZeroAlpha)
{
    NodePtr fluid = addFluid();
    NodePtr shade = addShade(fluid);
    ASSERT_TRUE(fluid && shade);
    RenderedPlane color;
    ASSERT_TRUE(renderPlane(shade, 4, ImageLayerDesc::getRGBAComponents(), &color));
    ASSERT_EQ((std::size_t)kFormatWidth * kFormatHeight * 4, color.pixels.size());
    for (std::size_t i = 0; i < color.pixels.size(); ++i) {
        ASSERT_EQ(0.f, color.pixels[i]) << "float " << i;
    }
}

TEST_F(Fluid2DShadeTest, BlackbodyShadesTheFluidLayers)
{
    NodePtr fluid = addFire();
    NodePtr shade = addShade(fluid);
    ASSERT_TRUE(fluid && shade);
    expectShadesTheLayers(fluid, shade, "blackbody");
}

TEST_F(Fluid2DShadeTest, RampFromTemperatureShadesTheFluidLayers)
{
    NodePtr fluid = addFire();
    NodePtr shade = addShade(fluid);
    ASSERT_TRUE(fluid && shade);
    ASSERT_TRUE(setKnobValue(shade, kFluid2DShadeParamEmissionMode, std::string(kFluid2DShadeEmissionRamp)));
    ASSERT_TRUE(setKnobValue(shade, kFluid2DShadeParamColorSource, std::string(kFluid2DShadeColorSourceTemperature)));
    ASSERT_TRUE(setKnobValues(shade, kFluid2DShadeParamColorSourceHigh, { 2. }));
    expectShadesTheLayers(fluid, shade, "ramp from temperature");
}
