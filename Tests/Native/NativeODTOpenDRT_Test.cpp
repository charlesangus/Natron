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
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "Dctl/DctlReference.h"
#include "Dctl/OpenDRTParity.h"
#include "Dctl/OpenDRTReference.h"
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
#include "Engine/Nodes/Color/ODTOpenDRT.h"
#include "Engine/Nodes/Color/OpenDRT.h"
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

struct ParamKnob {
    const char* dctl;
    const char* knob;
};

// Every DCTL parameter the node exposes as a control, and the knob it is.
const ParamKnob kParamKnobs[] = {
    { "in_gamut", "inputGamut" },
    { "in_oetf", "inputTransferFunction" },
    { "tn_Lp", "displayPeakLuminance" },
    { "tn_gb", "HDRGreyBoost" },
    { "pt_hdr", "HDRPurity" },
    { "tn_Lg", "displayGreyLuminance" },
    { "crv_enable", "tonescaleOverlay" },
    { "_tn_con", "contrast" },
    { "_tn_sh", "shoulderClip" },
    { "_tn_toe", "toe" },
    { "_tn_off", "offset" },
    { "_tn_hcon_enable", "enableContrastHigh" },
    { "_tn_hcon", "contrastHigh" },
    { "_tn_hcon_pv", "contrastHighPivot" },
    { "_tn_hcon_st", "contrastHighStrength" },
    { "_tn_lcon_enable", "enableContrastLow" },
    { "_tn_lcon", "contrastLow" },
    { "_tn_lcon_w", "contrastLowWidth" },
    { "_cwp", "creativeWhite" },
    { "_cwp_lm", "creativeWhiteLimit" },
    { "_rs_sa", "renderSpaceStrength" },
    { "_rs_rw", "renderSpaceWeightR" },
    { "_rs_bw", "renderSpaceWeightB" },
    { "_pt_enable", "enablePurityCompressHigh" },
    { "_pt_lml", "purityLimitLow" },
    { "_pt_lml_r", "purityLimitLowR" },
    { "_pt_lml_g", "purityLimitLowG" },
    { "_pt_lml_b", "purityLimitLowB" },
    { "_pt_lmh", "purityLimitHigh" },
    { "_pt_lmh_r", "purityLimitHighR" },
    { "_pt_lmh_b", "purityLimitHighB" },
    { "_ptl_enable", "enablePuritySoftclip" },
    { "_ptl_c", "puritySoftclipC" },
    { "_ptl_m", "puritySoftclipM" },
    { "_ptl_y", "puritySoftclipY" },
    { "_ptm_enable", "enableMidPurity" },
    { "_ptm_low", "midPurityLow" },
    { "_ptm_low_rng", "midPurityLowRange" },
    { "_ptm_low_st", "midPurityLowStrength" },
    { "_ptm_high", "midPurityHigh" },
    { "_ptm_high_rng", "midPurityHighRange" },
    { "_ptm_high_st", "midPurityHighStrength" },
    { "_brl_enable", "enableBrilliance" },
    { "_brl", "brilliance" },
    { "_brl_r", "brillianceR" },
    { "_brl_g", "brillianceG" },
    { "_brl_b", "brillianceB" },
    { "_brl_rng", "brillianceRange" },
    { "_brl_st", "brillianceStrength" },
    { "_brlp_enable", "enablePostBrilliance" },
    { "_brlp", "brilliancePost" },
    { "_brlp_r", "postBrillianceR" },
    { "_brlp_g", "postBrillianceG" },
    { "_brlp_b", "postBrillianceB" },
    { "_hc_enable", "enableHueContrast" },
    { "_hc_r", "hueContrastR" },
    { "_hc_r_rng", "hueContrastRRange" },
    { "_hs_rgb_enable", "enableHueshiftRGB" },
    { "_hs_r", "hueshiftR" },
    { "_hs_r_rng", "hueshiftRRange" },
    { "_hs_g", "hueshiftG" },
    { "_hs_g_rng", "hueshiftGRange" },
    { "_hs_b", "hueshiftB" },
    { "_hs_b_rng", "hueshiftBRange" },
    { "_hs_cmy_enable", "enableHueshiftCMY" },
    { "_hs_c", "hueshiftC" },
    { "_hs_c_rng", "hueshiftCRange" },
    { "_hs_m", "hueshiftM" },
    { "_hs_m_rng", "hueshiftMRange" },
    { "_hs_y", "hueshiftY" },
    { "_hs_y_rng", "hueshiftYRange" },
    { "_clamp", "clamp" },
    { "_tn_su", "surround" },
    { "_display_gamut", "displayGamut" },
    { "_eotf", "displayEOTF" },
};

// The DCTL's declarations, the stickshift (commented-out) ones first: where a parameter is
// declared both ways, the stickshift declaration is the one the controls follow. The active
// declarations are read by commenting them out in a copy, since the parser reads only those.
std::map<std::string, dctl::DctlParamDecl>
dctlDeclarations()
{
    const std::string path = dctl::dctlUpstreamPath(dctl::kOpenDrtDctl);
    std::map<std::string, dctl::DctlParamDecl> decls;
    for (const dctl::DctlParamDecl& d : dctl::dctlCommentedParams(path)) {
        decls.insert(std::make_pair(d.name, d));
    }
    QTemporaryDir dir;
    EXPECT_TRUE(dir.isValid());
    const std::string activePath = dir.path().toStdString() + "/active.dctl";
    {
        std::ifstream in(path.c_str());
        std::ofstream out(activePath.c_str());
        std::string line;
        while (std::getline(in, line)) {
            if (line.compare(0, 16, "DEFINE_UI_PARAMS") == 0) {
                out << "// " << line << "\n";
            }
        }
    }
    for (const dctl::DctlParamDecl& d : dctl::dctlCommentedParams(activePath)) {
        decls.insert(std::make_pair(d.name, d));
    }

    return decls;
}

// The core's defaults as the stickshift DCTL's parameter values.
std::map<std::string, double>
coreDefaults()
{
    const dctl::DctlProgram& p = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(p);
    setOpenDrtStickshift(p, OpenDRT::Settings());
    std::map<std::string, double> values;
    for (const std::string& name : p.paramNames()) {
        values[name] = p.get(name);
    }

    return values;
}

void
expectEntries(const KnobChoicePtr& knob,
              const std::vector<dctl::DctlComboEntry>& want,
              const std::string& label)
{
    const std::vector<ChoiceOption> got = knob->getEntries_mt_safe();
    ASSERT_EQ(want.size(), got.size()) << label;
    for (std::size_t i = 0; i < want.size(); ++i) {
        EXPECT_EQ(want[i].id, got[i].id) << label << " entry " << i;
        EXPECT_EQ(want[i].label, got[i].label) << label << " entry " << i;
    }
}

} // namespace

class NativeODTOpenDRTTest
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
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTOPENDRT), PLUGIN_MAJOR_NATRON_ODTOPENDRT);

        EXPECT_TRUE(isNative(node));
        if (node && source) {
            connectNodes(source, node, 0, true);
        }

        return node;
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

// Every control carries the DCTL's label verbatim, the core's default and the DCTL slider's
// range, and every DCTL parameter is a knob.
TEST_F(NativeODTOpenDRTTest, KnobNamesLabelsDefaultsAndRanges)
{
    NodePtr node = makeNode(NodePtr());
    ASSERT_TRUE(bool(node));
    const std::map<std::string, dctl::DctlParamDecl> decls = dctlDeclarations();
    const std::map<std::string, double> defaults = coreDefaults();

    std::set<std::string> covered;
    for (const ParamKnob& pk : kParamKnobs) {
        const std::string label = std::string(pk.knob) + " (" + pk.dctl + ")";
        covered.insert(pk.dctl);
        const auto decl = decls.find(pk.dctl);
        ASSERT_TRUE(decl != decls.end()) << label;
        KnobIPtr knob = node->getKnobByName(pk.knob);
        ASSERT_TRUE(bool(knob)) << label;
        EXPECT_EQ(decl->second.label, knob->getLabel()) << label;
        EXPECT_FALSE(knob->getHintToolTip().empty()) << label;
        const double want = defaults.at(pk.dctl);
        switch (decl->second.kind) {
        case dctl::ParamKind::SliderFloat: {
            KnobDoublePtr d = std::dynamic_pointer_cast<KnobDouble>(knob);
            ASSERT_TRUE(bool(d)) << label;
            EXPECT_EQ(want, d->getDefaultValue(0)) << label;
            EXPECT_EQ(static_cast<double>(static_cast<float>(decl->second.minValue)), static_cast<double>(static_cast<float>(d->getDisplayMinimum(0)))) << label;
            EXPECT_EQ(static_cast<double>(static_cast<float>(decl->second.maxValue)), static_cast<double>(static_cast<float>(d->getDisplayMaximum(0)))) << label;
            break;
        }
        case dctl::ParamKind::CheckBox: {
            KnobBoolPtr b = std::dynamic_pointer_cast<KnobBool>(knob);
            ASSERT_TRUE(bool(b)) << label;
            EXPECT_EQ(want != 0., b->getDefaultValue(0)) << label;
            EXPECT_FALSE(b->isAnimationEnabled()) << label;
            break;
        }
        case dctl::ParamKind::Combo: {
            KnobChoicePtr c = std::dynamic_pointer_cast<KnobChoice>(knob);
            ASSERT_TRUE(bool(c)) << label;
            EXPECT_EQ(static_cast<int>(want), c->getDefaultValue(0)) << label;
            EXPECT_FALSE(c->isAnimationEnabled()) << label;
            expectEntries(c, decl->second.comboEntries, label);
            break;
        }
        }
    }

    KnobChoicePtr look = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kODTOpenDRTParamLookPreset));
    ASSERT_TRUE(bool(look));
    covered.insert("look_preset");
    EXPECT_EQ(decls.at("look_preset").label, look->getLabel());
    EXPECT_EQ(static_cast<int>(OpenDRT::LookPreset::Standard), look->getDefaultValue(0));
    expectEntries(look, decls.at("look_preset").comboEntries, "lookPreset");

    // The DCTL's first tonescale entry, USE LOOK PRESET, has no meaning once a pick is copied
    // into the controls.
    KnobChoicePtr tonescale = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kODTOpenDRTParamTonescalePreset));
    ASSERT_TRUE(bool(tonescale));
    covered.insert("tonescale_preset");
    EXPECT_EQ(decls.at("tonescale_preset").label, tonescale->getLabel());
    EXPECT_EQ(static_cast<int>(OpenDRT::TonescalePreset::MediumContrast), tonescale->getDefaultValue(0));
    std::vector<dctl::DctlComboEntry> tonescaleEntries = decls.at("tonescale_preset").comboEntries;
    ASSERT_FALSE(tonescaleEntries.empty());
    EXPECT_EQ(std::string("USE LOOK PRESET"), tonescaleEntries.front().label);
    tonescaleEntries.erase(tonescaleEntries.begin());
    expectEntries(tonescale, tonescaleEntries, "tonescalePreset");

    KnobChoicePtr encoding = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kODTOpenDRTParamDisplayEncodingPreset));
    ASSERT_TRUE(bool(encoding));
    covered.insert("display_encoding_preset");
    EXPECT_EQ(decls.at("display_encoding_preset").label, encoding->getLabel());
    EXPECT_EQ(static_cast<int>(OpenDRT::DisplayEncodingPreset::Rec1886), encoding->getDefaultValue(0));
    expectEntries(encoding, decls.at("display_encoding_preset").comboEntries, "displayEncodingPreset");

    for (const auto& kv : decls) {
        EXPECT_EQ(1u, covered.count(kv.first)) << kv.first << " has no knob";
    }

    KnobStringPtr current = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kODTOpenDRTParamCurrentLook));
    ASSERT_TRUE(bool(current));
    EXPECT_EQ(std::string("Current Look"), current->getLabel());
    EXPECT_TRUE(current->isLabel());
    EXPECT_EQ(std::string("Standard"), current->getValue());

    ODTOpenDRT* effect = dynamic_cast<ODTOpenDRT*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const dctl::DctlProgram& p = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(p);
    setOpenDrtStickshift(p, effect->settingsAt(kTime, ViewIdx(0)));
    for (const auto& kv : defaults) {
        EXPECT_EQ(kv.second, p.get(kv.first)) << kv.first;
    }
}

// The node renders the core's transform of the knobs' settings, and leaves alpha alone.
TEST_F(NativeODTOpenDRTTest, RenderEqualsTheCore)
{
    NodePtr source = makeSource();
    NodePtr node = makeNode(source);
    ASSERT_TRUE(bool(source) && bool(node));
    const RectI window = paritySourceWindow(source, kTime, 0);

    OpenDRT::Settings s;
    s.inputGamut = OpenDRT::InputGamut::ACEScg;
    s.contrast = 1.6f;
    s.enableBrilliance = false;
    s.displayGamut = OpenDRT::DisplayGamut::P3D65;
    s.displayEotf = OpenDRT::DisplayEotf::Power22;
    s.hueshiftR = 0.4f;
    ASSERT_TRUE(setKnobValues(node, "inputGamut", std::vector<double>(1, static_cast<int>(s.inputGamut))));
    ASSERT_TRUE(setKnobValues(node, "contrast", std::vector<double>(1, 1.6)));
    ASSERT_TRUE(setKnobValues(node, "enableBrilliance", std::vector<double>(1, 0.)));
    ASSERT_TRUE(setKnobValues(node, "displayGamut", std::vector<double>(1, static_cast<int>(s.displayGamut))));
    ASSERT_TRUE(setKnobValues(node, "displayEOTF", std::vector<double>(1, static_cast<int>(s.displayEotf))));
    ASSERT_TRUE(setKnobValues(node, "hueshiftR", std::vector<double>(1, 0.4)));

    const OpenDRT::Baked baked = OpenDRT::bake(s);
    RenderedPlane plane;
    ASSERT_TRUE(renderRgba(node, window, &plane));
    ASSERT_EQ(4u, plane.channels.size());
    for (int y = window.y1; y < window.y2; ++y) {
        for (int x = window.x1; x < window.x2; ++x) {
            const float* got = &plane.pixels[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 4];
            float want[3] = { paritySourceColorValue(0, x, y, kTime), paritySourceColorValue(1, x, y, kTime), paritySourceColorValue(2, x, y, kTime) };
            OpenDRT::render(baked, want, x, y);
            for (int k = 0; k < 3; ++k) {
                ASSERT_TRUE(ParityTolerance::arithmetic().accepts(want[k], got[k])) << "at " << x << "," << y << " c=" << k << ": want " << want[k] << ", got " << got[k];
            }
            ASSERT_EQ(paritySourceColorValue(3, x, y, kTime), got[3]) << "alpha at " << x << "," << y;
        }
    }
}

// With a mask, mix and "(Un)premult by", the direct and scheduled renders agree, and mix 0
// gives the source back.
TEST_F(NativeODTOpenDRTTest, MaskAndMix)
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

TEST_F(NativeODTOpenDRTTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_ODTOPENDRT, PLUGIN_MAJOR_NATRON_ODTOPENDRT, "ODT OpenDRT");
}
