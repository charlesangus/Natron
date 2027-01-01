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
#include <functional>
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/CameraColour.h"
#include "Engine/Nodes/Color/ODTGamutConvert.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

bool
isNative(const NodePtr& node)
{
    return node && dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
}

struct GamutCase {
    CameraColour::Gamut in;
    CameraColour::Gamut out;
    CameraColour::Adaptation adaptation;
    bool invert;
};

} // namespace

class NativeODTGamutConvertTest
    : public BaseTest {
protected:
    NodePtr makeSource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_TRUE(bool(source));

        return source;
    }

    NodePtr makeNode(const NodePtr& source)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTGAMUTCONVERT), PLUGIN_MAJOR_NATRON_ODTGAMUTCONVERT);

        EXPECT_TRUE(isNative(node));
        if (node && source) {
            connectNodes(source, node, 0, true);
        }

        return node;
    }

    void setCase(const NodePtr& node,
                 const GamutCase& c)
    {
        ASSERT_TRUE(setKnobValues(node, kODTGamutConvertParamInGamut, std::vector<double>(1, static_cast<int>(c.in))));
        ASSERT_TRUE(setKnobValues(node, kODTGamutConvertParamOutGamut, std::vector<double>(1, static_cast<int>(c.out))));
        ASSERT_TRUE(setKnobValues(node, kODTGamutConvertParamChromaticAdaptation, std::vector<double>(1, static_cast<int>(c.adaptation))));
        ASSERT_TRUE(setKnobValues(node, kODTGamutConvertParamInvert, std::vector<double>(1, c.invert ? 1. : 0.)));
    }

    bool identityAt(const NodePtr& node,
                    const RectI& window,
                    int* inputNb)
    {
        double inputTime = 0.;
        ViewIdx inputView(0);

        *inputNb = -1;

        return node->getEffectInstance()->isIdentity_public(false, 0, kTime, RenderScale::identity, window, ViewIdx(0), &inputTime, &inputView, inputNb);
    }

    bool renderRgba(const NodePtr& node,
                    const RectI& window,
                    RenderedPlane* plane)
    {
        std::list<ImageLayerDesc> layers(1, ImageLayerDesc::mapNCompsToColorLayer(4));
        std::vector<RenderedPlane> planes;
        std::string error;
        const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error);

        EXPECT_TRUE(ok) << error;
        if (!ok || (planes.size() != 1)) {
            return false;
        }
        *plane = planes[0];

        return true;
    }
};

TEST_F(NativeODTGamutConvertTest, KnobNamesLabelsAndDefaults)
{
    NodePtr node = makeNode(NodePtr());
    ASSERT_TRUE(bool(node));

    const struct {
        const char* name;
        const char* label;
    } gamutKnobs[] = {
        { kODTGamutConvertParamInGamut, "In Gamut" },
        { kODTGamutConvertParamOutGamut, "Out Gamut" },
    };
    for (const auto& g : gamutKnobs) {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(g.name));
        ASSERT_TRUE(bool(knob)) << g.name;
        EXPECT_EQ(std::string(g.label), knob->getLabel()) << g.name;
        EXPECT_EQ(static_cast<int>(CameraColour::Gamut::XYZ), knob->getDefaultValue(0)) << g.name;
        EXPECT_FALSE(knob->isAnimationEnabled()) << g.name;
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        ASSERT_EQ(static_cast<std::size_t>(CameraColour::kMenuGamutCount), entries.size()) << g.name;
        for (int i = 0; i < CameraColour::kMenuGamutCount; ++i) {
            const CameraColour::GamutInfo& info = CameraColour::gamutInfo(static_cast<CameraColour::Gamut>(i));
            EXPECT_EQ(std::string(info.id), entries[i].id) << g.name << " " << i;
            EXPECT_EQ(std::string(info.label), entries[i].label) << g.name << " " << i;
            EXPECT_FALSE(entries[i].tooltip.empty()) << g.name << " " << i;
        }
    }

    KnobBoolPtr invert = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kODTGamutConvertParamInvert));
    ASSERT_TRUE(bool(invert));
    EXPECT_EQ(std::string("Invert"), invert->getLabel());
    EXPECT_FALSE(invert->getDefaultValue(0));
    EXPECT_FALSE(invert->isAnimationEnabled());

    KnobChoicePtr adaptation = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kODTGamutConvertParamChromaticAdaptation));
    ASSERT_TRUE(bool(adaptation));
    EXPECT_EQ(std::string("Chromatic Adaptation"), adaptation->getLabel());
    EXPECT_EQ(static_cast<int>(CameraColour::Adaptation::CAT02), adaptation->getDefaultValue(0));
    EXPECT_FALSE(adaptation->isAnimationEnabled());
    const std::vector<ChoiceOption> entries = adaptation->getEntries_mt_safe();
    const char* const ids[] = { "cat02", "bradford", "none" };
    ASSERT_EQ(3u, entries.size());
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(std::string(ids[i]), entries[i].id) << i;
    }
}

// XYZ to XYZ by default, so a new node passes its input through; it stops at the first knob that
// makes a real conversion, and an equal pair is identity whatever Invert and the adaptation say.
TEST_F(NativeODTGamutConvertTest, DefaultsAreIdentity)
{
    NodePtr source = makeSource();
    NodePtr node = makeNode(source);
    ASSERT_TRUE(bool(source) && bool(node));
    const RectI window = paritySourceWindow(source, kTime, 0);
    int inputNb = -1;

    EXPECT_TRUE(identityAt(node, window, &inputNb));
    EXPECT_EQ(0, inputNb);
    setCase(node, { CameraColour::Gamut::ACES2065_1, CameraColour::Gamut::Rec709, CameraColour::Adaptation::CAT02, false });
    EXPECT_FALSE(identityAt(node, window, &inputNb));
    for (int g = 0; g < CameraColour::kMenuGamutCount; ++g) {
        const CameraColour::Gamut gamut = static_cast<CameraColour::Gamut>(g);
        setCase(node, { gamut, gamut, CameraColour::Adaptation::Bradford, true });
        EXPECT_TRUE(identityAt(node, window, &inputNb)) << CameraColour::gamutInfo(gamut).id;
    }
}

// The rendered RGB is the library's float matrix applied to the source, and alpha is the
// source's.
TEST_F(NativeODTGamutConvertTest, RenderEqualsTheLibraryMatrix)
{
    NodePtr source = makeSource();
    NodePtr node = makeNode(source);
    ASSERT_TRUE(bool(source) && bool(node));
    const RectI window = paritySourceWindow(source, kTime, 0);

    const GamutCase cases[] = {
        { CameraColour::Gamut::ACES2065_1, CameraColour::Gamut::Rec709, CameraColour::Adaptation::CAT02, false },
        { CameraColour::Gamut::ACEScg, CameraColour::Gamut::ArriWideGamut4, CameraColour::Adaptation::Bradford, false },
        { CameraColour::Gamut::SonySGamut3Cine, CameraColour::Gamut::ACEScg, CameraColour::Adaptation::None, true },
        { CameraColour::Gamut::XYZD65, CameraColour::Gamut::P3DCI, CameraColour::Adaptation::CAT02, false },
        { CameraColour::Gamut::AdobeRGB, CameraColour::Gamut::XYZ, CameraColour::Adaptation::None, false },
    };
    for (const GamutCase& c : cases) {
        setCase(node, c);
        const std::string label = std::string(CameraColour::gamutInfo(c.in).id) + " -> " + CameraColour::gamutInfo(c.out).id;
        const CameraColour::Mat3f m = CameraColour::toFloat(CameraColour::gamutConvertMatrix(c.in, c.out, c.adaptation, c.invert));
        RenderedPlane plane;
        ASSERT_TRUE(renderRgba(node, window, &plane)) << label;
        ASSERT_EQ(4u, plane.channels.size());
        for (int y = window.y1; y < window.y2; ++y) {
            for (int x = window.x1; x < window.x2; ++x) {
                float v[3];
                for (int k = 0; k < 3; ++k) {
                    v[k] = paritySourceColorValue(k, x, y, kTime);
                }
                CameraColour::applyMatrix(m, v);
                const float* got = &plane.pixels[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 4];
                for (int k = 0; k < 3; ++k) {
                    ASSERT_TRUE(ParityTolerance::arithmetic().accepts(v[k], got[k])) << label << " at " << x << "," << y << " c=" << k << ": want " << v[k] << ", got " << got[k];
                }
                ASSERT_EQ(paritySourceColorValue(3, x, y, kTime), got[3]) << label << " at " << x << "," << y;
            }
        }
    }
}

// With a mask, mix and "(Un)premult by", the direct and scheduled renders agree, and mix 0
// gives the source back.
TEST_F(NativeODTGamutConvertTest, MaskAndMix)
{
    NodePtr source = makeSource();
    NodePtr mask = makeSource();
    NodePtr node = makeNode(source);
    ASSERT_TRUE(bool(source) && bool(mask) && bool(node));
    setParitySourceOrigin(mask, 8, 4);
    int maskInput = -1;
    for (int i = 0; i < node->getNInputs(); ++i) {
        if (node->getInputLabel(i) == "Mask") {
            maskInput = i;
        }
    }
    ASSERT_GE(maskInput, 0);
    connectNodes(mask, node, maskInput, true);
    ASSERT_TRUE(setKnobValues(node, "enableMask_Mask", std::vector<double>(1, 1.)));
    KnobChannelSelect* maskChannel = dynamic_cast<KnobChannelSelect*>(node->getKnobByName("maskChannel_Mask").get());
    ASSERT_TRUE(maskChannel != NULL);
    maskChannel->set("rgba.A");
    KnobChannelSelect* unPremultBy = dynamic_cast<KnobChannelSelect*>(node->getKnobByName(kUnPremultByKnobName).get());
    ASSERT_TRUE(unPremultBy != NULL);
    unPremultBy->set("rgba.A");
    ASSERT_TRUE(setKnobValues(node, kOfxMixParamName, std::vector<double>(1, 0.75)));
    setCase(node, { CameraColour::Gamut::ACES2065_1, CameraColour::Gamut::Rec2020, CameraColour::Adaptation::CAT02, false });

    std::vector<int> poolSizes;
    poolSizes.push_back(1);
    poolSizes.push_back(4);
    for (unsigned mipmapLevel = 0; mipmapLevel <= 1; ++mipmapLevel) {
        const RectI window = paritySourceWindow(source, kTime, mipmapLevel);
        std::vector<int> unplannedPulls;
        const RenderMismatch m = renderBothWaysDirect(node, kTime, ViewIdx(0), mipmapLevel, window, poolSizes, std::function<void()>(), 0.f, &unplannedPulls);
        EXPECT_FALSE(m.any) << "mipmap " << mipmapLevel << ": " << describe(m);
        ASSERT_EQ(poolSizes.size(), unplannedPulls.size());
        for (std::size_t i = 0; i < unplannedPulls.size(); ++i) {
            EXPECT_EQ(0, unplannedPulls[i]) << "mipmap " << mipmapLevel << ", pool " << poolSizes[i];
        }
    }

    NodePtr unmixed = makeNode(source);
    ASSERT_TRUE(bool(unmixed));
    setCase(unmixed, { CameraColour::Gamut::ACES2065_1, CameraColour::Gamut::Rec2020, CameraColour::Adaptation::CAT02, false });
    ASSERT_TRUE(setKnobValues(unmixed, kOfxMixParamName, std::vector<double>(1, 0.)));
    const RectI window = paritySourceWindow(source, kTime, 0);
    RenderedPlane plane;
    ASSERT_TRUE(renderRgba(unmixed, window, &plane));
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const float* got = &plane.pixels[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 4];
            for (int k = 0; k < 4; ++k) {
                ASSERT_EQ(paritySourceColorValue(k, x, y, kTime), got[k]) << "mix 0 at " << x << "," << y << " c=" << k;
            }
        }
    }
}

TEST_F(NativeODTGamutConvertTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_ODTGAMUTCONVERT, PLUGIN_MAJOR_NATRON_ODTGAMUTCONVERT, "ODT GamutConvert");
}
