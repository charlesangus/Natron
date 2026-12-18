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

#include "Tests/BaseTest.h"
#include "Tests/Native/NativeGpuParity.h"
#include "Tests/NativeParity.h"

#include "Engine/KnobChannelSelect.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Keyer/ColorDifferenceKeyer.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

const char* const kScreenTypeIds[] = { "blue", "green", "pick" };
const char* const kComponentIds[] = { "none", "luminance", "invertedLuminance", "alpha", "invertedAlpha" };
const char* const kReplaceIds[] = { "none", "source", "hardColor", "softColor" };

enum {
    eTypeBlue = 0,
    eTypeGreen,
    eTypePick
};

enum {
    eComponentNone = 0,
    eComponentLuminance,
    eComponentInvertedLuminance,
    eComponentAlpha,
    eComponentInvertedAlpha,
    eComponentCount
};

enum {
    eReplaceNone = 0,
    eReplaceSource,
    eReplaceHardColor,
    eReplaceSoftColor,
    eReplaceCount
};

struct KeySettings {
    int screenType;
    double screenColor[3];
    double redWeight;
    double blueGreenWeight;
    bool luminanceMatch;
    double screenRange;
    bool luminanceLevelEnable;
    double luminanceLevel;
    bool autolevels;
    bool keepYellow;
    bool keepCyan;
    bool keepMagenta;
    bool screenSubtraction;
    int insideComponent;
    int outsideComponent;
    int insideReplace;
    double insideReplaceColor[3];

    KeySettings()
        : screenType(eTypeBlue)
        , redWeight(0.5)
        , blueGreenWeight(0.5)
        , luminanceMatch(false)
        , screenRange(1.)
        , luminanceLevelEnable(false)
        , luminanceLevel(0.)
        , autolevels(false)
        , keepYellow(false)
        , keepCyan(false)
        , keepMagenta(false)
        , screenSubtraction(true)
        , insideComponent(eComponentNone)
        , outsideComponent(eComponentNone)
        , insideReplace(eReplaceSoftColor)
    {
        screenColor[0] = 0.1;
        screenColor[1] = 0.7;
        screenColor[2] = 0.2;
        insideReplaceColor[0] = 0.8;
        insideReplaceColor[1] = 0.3;
        insideReplaceColor[2] = 0.5;
    }
};

} // namespace

class NativeColorDifferenceKeyerGpuTest
    : public BaseTest {
protected:
    // A keyer on a parity source covering the source's region of definition.
    NodePtr makeKeyer(NodePtr* source)
    {
        *source = createNode(QString::fromUtf8(kTestPluginIDParitySource));
        NodePtr keyer = createNode(QString::fromUtf8(PLUGINID_NATRON_COLORDIFFERENCEKEYER), PLUGIN_MAJOR_NATRON_COLORDIFFERENCEKEYER);

        EXPECT_TRUE(bool(*source) && bool(keyer));
        if (*source && keyer) {
            connectNodes(*source, keyer, kColorDifferenceKeyerInputSource, true);
        }

        return keyer;
    }

    // A parity source with its pattern moved to (x, y), so it covers part of the keyer's window.
    NodePtr makeShiftedSource(int x,
                              int y,
                              const char* componentsID = "rgba")
    {
        NodePtr node = createNode(QString::fromUtf8(kTestPluginIDParitySource));

        EXPECT_TRUE(bool(node));
        if (node) {
            setParitySourceOrigin(node, x, y);
            setParitySourceComponents(node, componentsID);
        }

        return node;
    }

    void apply(const NodePtr& keyer,
               const KeySettings& s)
    {
        ASSERT_TRUE(setKnobValue(keyer, kColorDifferenceKeyerParamScreenType, kScreenTypeIds[s.screenType]));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamScreenColor, std::vector<double>(s.screenColor, s.screenColor + 3)));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamRedWeight, { s.redWeight }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamBlueGreenWeight, { s.blueGreenWeight }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamLuminanceMatch, { s.luminanceMatch ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamScreenRange, { s.screenRange }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamLuminanceLevelEnable, { s.luminanceLevelEnable ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamLuminanceLevel, { s.luminanceLevel }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamAutolevels, { s.autolevels ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamKeepYellow, { s.keepYellow ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamKeepCyan, { s.keepCyan ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamKeepMagenta, { s.keepMagenta ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamScreenSubtraction, { s.screenSubtraction ? 1. : 0. }));
        ASSERT_TRUE(setKnobValue(keyer, kColorDifferenceKeyerParamInsideComponent, kComponentIds[s.insideComponent]));
        ASSERT_TRUE(setKnobValue(keyer, kColorDifferenceKeyerParamOutsideComponent, kComponentIds[s.outsideComponent]));
        ASSERT_TRUE(setKnobValue(keyer, kColorDifferenceKeyerParamInsideReplace, kReplaceIds[s.insideReplace]));
        ASSERT_TRUE(setKnobValues(keyer, kColorDifferenceKeyerParamInsideReplaceColor, std::vector<double>(s.insideReplaceColor, s.insideReplaceColor + 3)));
    }

    // Renders the keyer through the scheduler on the GPU and on the CPU over the source's region
    // and expects the two within the arithmetic class, the keyer having run on the device.
    void expectParity(const NodePtr& source,
                      const NodePtr& keyer,
                      const std::string& name)
    {
        const RectI window = paritySourceWindow(source, kTime, 0);
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ keyer }), keyer, window, kTime);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << name << ": " << result.error;
        EXPECT_TRUE(result.ranInRegion(keyer)) << name;
        EXPECT_EQ(1u, result.gpuTasksPerNode.count(keyer->getScriptName_mt_safe())) << name << ": the keyer fell back to the CPU";

        ASSERT_EQ(result.cpu.size(), result.gpu.size()) << name;
        const ParityTolerance tolerance = ParityTolerance::arithmetic();
        const ImageDiff diff = compareImages(result.cpu, result.gpu, tolerance);
        EXPECT_GT(diff.compared, 0u) << name;
        EXPECT_EQ(0u, diff.mismatches) << name << ": " << describeGpuMismatch(result, std::vector<float>(), tolerance);
    }
};

// Each screen type with the default controls, without and with the screen subtraction, and with
// the colour-difference weights moved.
TEST_F(NativeColorDifferenceKeyerGpuTest, ScreenTypesMatchTheCpu)
{
    for (int type = eTypeBlue; type <= eTypePick; ++type) {
        for (int variant = 0; variant < 3; ++variant) {
            NodePtr source;
            NodePtr keyer = makeKeyer(&source);
            ASSERT_TRUE(bool(source) && bool(keyer));
            KeySettings s;
            s.screenType = type;
            s.screenSubtraction = (variant != 1);
            if (variant == 2) {
                s.redWeight = 0.8;
                s.blueGreenWeight = 0.25;
            }
            apply(keyer, s);
            if (HasFatalFailure()) {
                return;
            }
            expectParity(source, keyer, std::string(kScreenTypeIds[type]) + ", variant " + std::to_string(variant));
        }
    }
}

// Autolevels with each keep toggle, alone and all together, on a green and a picked screen.
TEST_F(NativeColorDifferenceKeyerGpuTest, AutolevelsMatchTheCpu)
{
    const int types[2] = { eTypeGreen, eTypePick };
    for (int type : types) {
        for (int keep = 0; keep < 5; ++keep) {
            NodePtr source;
            NodePtr keyer = makeKeyer(&source);
            ASSERT_TRUE(bool(source) && bool(keyer));
            KeySettings s;
            s.screenType = type;
            s.autolevels = true;
            s.keepYellow = (keep == 1) || (keep == 4);
            s.keepCyan = (keep == 2) || (keep == 4);
            s.keepMagenta = (keep == 3) || (keep == 4);
            apply(keyer, s);
            if (HasFatalFailure()) {
                return;
            }
            expectParity(source, keyer, std::string(kScreenTypeIds[type]) + ", autolevels keep " + std::to_string(keep));
        }
    }
}

// Luminance match with the screen range moved, the luminance level, and both together.
TEST_F(NativeColorDifferenceKeyerGpuTest, LuminanceMatchAndLevelMatchTheCpu)
{
    for (int type = eTypeBlue; type <= eTypePick; ++type) {
        for (int variant = 0; variant < 3; ++variant) {
            NodePtr source;
            NodePtr keyer = makeKeyer(&source);
            ASSERT_TRUE(bool(source) && bool(keyer));
            KeySettings s;
            s.screenType = type;
            s.luminanceMatch = (variant != 1);
            s.screenRange = 0.6;
            s.luminanceLevelEnable = (variant != 0);
            s.luminanceLevel = 0.4;
            s.autolevels = (variant == 2);
            apply(keyer, s);
            if (HasFatalFailure()) {
                return;
            }
            expectParity(source, keyer, std::string(kScreenTypeIds[type]) + ", luminance variant " + std::to_string(variant));
        }
    }
}

// A Screen input that covers part of the window, so the rest keys against a black screen, on
// every screen type with the luminance and autolevel controls on.
TEST_F(NativeColorDifferenceKeyerGpuTest, ScreenInputMatchesTheCpu)
{
    for (int type = eTypeBlue; type <= eTypePick; ++type) {
        NodePtr source;
        NodePtr keyer = makeKeyer(&source);
        NodePtr screen = makeShiftedSource(8, 4);
        ASSERT_TRUE(bool(source) && bool(keyer) && bool(screen));
        connectNodes(screen, keyer, kColorDifferenceKeyerInputScreen, true);
        KeySettings s;
        s.screenType = type;
        s.autolevels = true;
        s.luminanceMatch = true;
        s.luminanceLevelEnable = true;
        s.luminanceLevel = 0.3;
        apply(keyer, s);
        if (HasFatalFailure()) {
            return;
        }
        expectParity(source, keyer, std::string(kScreenTypeIds[type]) + ", screen input");
    }

    NodePtr source;
    NodePtr keyer = makeKeyer(&source);
    NodePtr cleanPlate = createNode(QString::fromUtf8(PLUGINID_NATRON_RAMP), PLUGIN_MAJOR_NATRON_RAMP);
    ASSERT_TRUE(bool(source) && bool(keyer) && bool(cleanPlate));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamPoint0, { 0., 4. }));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamPoint1, { 64., 4. }));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamColor0, { 0.05, 0.5, 0.1, 1. }));
    ASSERT_TRUE(setKnobValues(cleanPlate, kRampParamColor1, { 0.1, 0.9, 0.2, 1. }));
    connectNodes(cleanPlate, keyer, kColorDifferenceKeyerInputScreen, true);
    KeySettings s;
    s.screenType = eTypeGreen;
    apply(keyer, s);
    if (HasFatalFailure()) {
        return;
    }
    expectParity(source, keyer, "ramp clean plate");
}

// Every inside component with every replace mode and every outside component, the masks covering
// part of the window, an RGBA inside mask and an alpha-only outside mask.
TEST_F(NativeColorDifferenceKeyerGpuTest, InsideAndOutsideMasksMatchTheCpu)
{
    for (int component = eComponentNone; component < eComponentCount; ++component) {
        for (int replace = eReplaceNone; replace < eReplaceCount; ++replace) {
            NodePtr source;
            NodePtr keyer = makeKeyer(&source);
            NodePtr inside = makeShiftedSource(-3, 5);
            NodePtr outside = makeShiftedSource(5, -7, "alpha");
            ASSERT_TRUE(bool(source) && bool(keyer) && bool(inside) && bool(outside));
            connectNodes(inside, keyer, kColorDifferenceKeyerInputInsideMask, true);
            connectNodes(outside, keyer, kColorDifferenceKeyerInputOutsideMask, true);
            KeySettings s;
            s.screenType = eTypeGreen;
            s.insideComponent = component;
            s.outsideComponent = (component + replace) % eComponentCount;
            s.insideReplace = replace;
            apply(keyer, s);
            if (HasFatalFailure()) {
                return;
            }
            expectParity(source, keyer, std::string("inside ") + kComponentIds[component] + ", replace " + kReplaceIds[replace] + ", outside " + kComponentIds[s.outsideComponent]);
        }
    }
}

// The host mask and mix over a picked key with a Screen and both mask inputs connected.
TEST_F(NativeColorDifferenceKeyerGpuTest, HostMaskAndMixMatchTheCpu)
{
    struct HostSetting {
        const char* name;
        bool masked;
        bool inverted;
        double mix;
    };
    const HostSetting hosts[] = {
        { "mix 0.5", false, false, 0.5 },
        { "mask", true, false, 1. },
        { "inverted mask, mix 0.25", true, true, 0.25 },
    };

    for (const HostSetting& h : hosts) {
        NodePtr source;
        NodePtr keyer = makeKeyer(&source);
        NodePtr screen = makeShiftedSource(8, 4);
        NodePtr inside = makeShiftedSource(-3, 5);
        NodePtr outside = makeShiftedSource(5, -7);
        NodePtr mask = makeShiftedSource(-6, 10);
        ASSERT_TRUE(bool(source) && bool(keyer) && bool(screen) && bool(inside) && bool(outside) && bool(mask));
        connectNodes(screen, keyer, kColorDifferenceKeyerInputScreen, true);
        connectNodes(inside, keyer, kColorDifferenceKeyerInputInsideMask, true);
        connectNodes(outside, keyer, kColorDifferenceKeyerInputOutsideMask, true);
        connectNodes(mask, keyer, kColorDifferenceKeyerInputMask, true);
        KnobChannelSelect* maskChannel = dynamic_cast<KnobChannelSelect*>(keyer->getKnobByName("maskChannel_Mask").get());
        ASSERT_TRUE(maskChannel != NULL);
        maskChannel->set("rgba.A");
        ASSERT_TRUE(setKnobValues(keyer, "enableMask_Mask", { h.masked ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kOfxMaskInvertParamName, { h.inverted ? 1. : 0. }));
        ASSERT_TRUE(setKnobValues(keyer, kOfxMixParamName, { h.mix }));
        KeySettings s;
        s.screenType = eTypePick;
        s.autolevels = true;
        s.luminanceMatch = true;
        s.insideComponent = eComponentLuminance;
        s.outsideComponent = eComponentAlpha;
        apply(keyer, s);
        if (HasFatalFailure()) {
            return;
        }
        expectParity(source, keyer, h.name);
    }
}
