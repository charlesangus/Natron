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
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "Tests/BaseTest.h"
#include "Tests/NativeParity.h"

#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/CameraColour.h"
#include "Engine/Nodes/Color/ODTGamutConvert.h"
#include "Engine/Nodes/Color/ODTLogConvert.h"
#include "Engine/Nodes/Image/PixelKernel.h"
#include "Engine/ViewIdx.h"

#include "CameraColourParity.h"
#include "OdtUtilitiesReference.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

// syntheticSamples() as one packed RGB row.
std::vector<float>
sampleRow()
{
    std::vector<float> row;
    for (const dctl::float3& s : dctl::syntheticSamples()) {
        row.push_back(s.x);
        row.push_back(s.y);
        row.push_back(s.z);
    }

    return row;
}

// Runs `kernel` over `src`, an RGB row, with every colour channel processed.
template <typename Kernel>
std::vector<float>
runRow(const std::vector<float>& src,
       const Kernel& kernel)
{
    std::vector<float> dst(src.size(), 0.f);
    RowIO io;
    io.nSrc = 1;
    io.src[0] = src.data();
    io.dst = dst.data();
    io.width = (int)(src.size() / 3);
    io.nComps = 3;
    io.channels = std::bitset<4>(0x7);
    kernel(io);

    return dst;
}

// The index of the option whose id is `id` in a choice knob's menu, -1 when there is none.
int
optionIndex(const NodePtr& node,
            const char* knobName,
            const std::string& id)
{
    KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(knobName));
    if (!knob) {
        return -1;
    }
    const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].id == id) {
            return (int)i;
        }
    }

    return -1;
}

// A DCTL combo entry is its menu id behind a two-letter prefix (i_, o_).
std::string
gamutId(const dctl::DctlProgram& program,
        const char* param,
        int index)
{
    return program.declaredComboEntries(param)[index].substr(2);
}

int
comboIndex(const dctl::DctlProgram& program,
           const char* param,
           const std::string& id)
{
    const std::vector<std::string>& entries = program.declaredComboEntries(param);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].substr(2) == id) {
            return (int)i;
        }
    }

    return -1;
}

} // namespace

class NativeODTConvertParityTest
    : public BaseTest {
protected:
    NodePtr makeGamutConvert()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTGAMUTCONVERT), PLUGIN_MAJOR_NATRON_ODTGAMUTCONVERT);
        EXPECT_TRUE(bool(node));

        return node;
    }

    // The node's output over the samples with its menus set to the gamut ids given.
    bool renderGamut(const NodePtr& node,
                     const std::string& inId,
                     const std::string& outId,
                     CameraColour::Adaptation adaptation,
                     bool invert,
                     std::vector<float>* out)
    {
        const int in = optionIndex(node, kODTGamutConvertParamInGamut, inId);
        const int o = optionIndex(node, kODTGamutConvertParamOutGamut, outId);
        EXPECT_GE(in, 0) << inId << " is not in the In Gamut menu";
        EXPECT_GE(o, 0) << outId << " is not in the Out Gamut menu";
        if ((in < 0) || (o < 0)) {
            return false;
        }
        const bool set = setKnobValues(node, kODTGamutConvertParamInGamut, std::vector<double>(1, in)) && setKnobValues(node, kODTGamutConvertParamOutGamut, std::vector<double>(1, o)) && setKnobValues(node, kODTGamutConvertParamChromaticAdaptation, std::vector<double>(1, static_cast<int>(adaptation))) && setKnobValues(node, kODTGamutConvertParamInvert, std::vector<double>(1, invert ? 1. : 0.));
        EXPECT_TRUE(set);
        if (!set) {
            return false;
        }
        ODTGamutConvert* effect = dynamic_cast<ODTGamutConvert*>(node->getEffectInstance().get());
        EXPECT_TRUE(effect != NULL);
        if (!effect) {
            return false;
        }
        const ODTGamutConvertOp::Params params = effect->bakeGamutConvert(kTime, ViewIdx(0));
        *out = runRow(sampleRow(), [effect, &params](const RowIO& io) { effect->gamutConvertRow(params, io); });

        return true;
    }

    // Every In Gamut entry against one fixed Out Gamut and every Out Gamut entry against one fixed
    // In Gamut, which reaches each menu entry on both sides.
    void expectGamutMenuMatchesDctl(const dctl::DctlProgram& program,
                                    CameraColour::Adaptation adaptation,
                                    bool invert)
    {
        NodePtr node = makeGamutConvert();
        ASSERT_TRUE(bool(node));
        const std::vector<float> samples = sampleRow();
        const int partnerIn = comboIndex(program, "ig", "rec2020");
        const int partnerOut = comboIndex(program, "og", "rec2020");
        ASSERT_GE(partnerIn, 0) << program.name();
        ASSERT_GE(partnerOut, 0) << program.name();
        std::vector<std::pair<int, int>> pairs;
        for (int i = 0; i < (int)program.declaredComboEntries("ig").size(); ++i) {
            pairs.push_back(std::make_pair(i, partnerOut));
        }
        for (int o = 0; o < (int)program.declaredComboEntries("og").size(); ++o) {
            pairs.push_back(std::make_pair(partnerIn, o));
        }
        int checked = 0;
        for (const std::pair<int, int>& pair : pairs) {
            program.reset();
            program.set("ig", pair.first);
            program.set("og", pair.second);
            if (program.hasParam("invert")) {
                program.set("invert", invert ? 1. : 0.);
            }
            const std::string inId = gamutId(program, "ig", pair.first);
            const std::string outId = gamutId(program, "og", pair.second);
            const std::string label = program.name() + " " + inId + " -> " + outId + (invert ? " inverted" : "");
            if (!program.isSupported()) {
                continue;
            }
            std::vector<float> got;
            ASSERT_TRUE(renderGamut(node, inId, outId, adaptation, invert, &got)) << label;
            const std::vector<dctl::float3> ref = dctl::evaluate(program, dctl::syntheticSamples());
            ASSERT_EQ(ref.size() * 3, got.size()) << label;
            for (std::size_t s = 0; s < ref.size(); ++s) {
                const float* in = &samples[s * 3];
                const float expected[3] = { ref[s].x, ref[s].y, ref[s].z };
                const float scale = std::max({ 1.f, std::fabs(in[0]), std::fabs(in[1]), std::fabs(in[2]) });
                for (int k = 0; k < 3; ++k) {
                    ASSERT_TRUE(kGamutTolerance.accepts(expected[k] / scale, got[s * 3 + k] / scale))
                        << label << " channel " << k << " input (" << in[0] << ", " << in[1] << ", " << in[2] << ") reference " << expected[k] << " node " << got[s * 3 + k];
                }
            }
            ++checked;
        }
        program.reset();
        EXPECT_GT(checked, 0) << program.name();
    }
};

// GamutConvert.dctl's menus, through the node with Chromatic Adaptation None.
TEST_F(NativeODTConvertParityTest, GamutConvertMenuMatchesTheDctl)
{
    expectGamutMenuMatchesDctl(dctl::gamutConvertProgram(), CameraColour::Adaptation::None, false);
}

// GamutConvertFull.dctl's menus, through the node with CAT02, both ways.
TEST_F(NativeODTConvertParityTest, GamutConvertFullMenuMatchesTheDctl)
{
    expectGamutMenuMatchesDctl(dctl::gamutConvertFullProgram(), CameraColour::Adaptation::CAT02, false);
    expectGamutMenuMatchesDctl(dctl::gamutConvertFullProgram(), CameraColour::Adaptation::CAT02, true);
}

// The gamuts neither DCTL menu lists, and Bradford, which neither DCTL computes, against the
// library alone.
TEST_F(NativeODTConvertParityTest, EntriesWithoutADctlMatchTheLibrary)
{
    NodePtr node = makeGamutConvert();
    ASSERT_TRUE(bool(node));
    std::set<std::string> dctlIds;
    for (const dctl::DctlProgram* program : { &dctl::gamutConvertProgram(), &dctl::gamutConvertFullProgram() }) {
        for (const char* param : { "ig", "og" }) {
            for (const std::string& entry : program->declaredComboEntries(param)) {
                dctlIds.insert(entry.substr(2));
            }
        }
    }
    const std::vector<float> samples = sampleRow();
    int appended = 0;
    for (int g = 0; g < CameraColour::kMenuGamutCount; ++g) {
        const CameraColour::Gamut gamut = static_cast<CameraColour::Gamut>(g);
        const std::string id = CameraColour::gamutInfo(gamut).id;
        const bool inDctl = dctlIds.count(id) != 0;
        appended += inDctl ? 0 : 1;
        for (int a = 0; a < CameraColour::kAdaptationCount; ++a) {
            const CameraColour::Adaptation adaptation = static_cast<CameraColour::Adaptation>(a);
            if (inDctl && (adaptation != CameraColour::Adaptation::Bradford)) {
                continue;
            }
            for (int invert = 0; invert < 2; ++invert) {
                for (int side = 0; side < 2; ++side) {
                    const CameraColour::Gamut in = side ? CameraColour::Gamut::Rec709 : gamut;
                    const CameraColour::Gamut out = side ? gamut : CameraColour::Gamut::Rec709;
                    const std::string label = std::string(CameraColour::gamutInfo(in).id) + " -> " + CameraColour::gamutInfo(out).id + " adaptation " + CameraColour::adaptationInfo(adaptation).id + (invert ? " inverted" : "");
                    std::vector<float> got;
                    ASSERT_TRUE(renderGamut(node, CameraColour::gamutInfo(in).id, CameraColour::gamutInfo(out).id, adaptation, invert != 0, &got)) << label;
                    const CameraColour::Mat3f m = CameraColour::toFloat(CameraColour::gamutConvertMatrix(in, out, adaptation, invert != 0));
                    for (std::size_t s = 0; s * 3 < samples.size(); ++s) {
                        float want[3] = { samples[s * 3], samples[s * 3 + 1], samples[s * 3 + 2] };
                        CameraColour::applyMatrix(m, want);
                        for (int k = 0; k < 3; ++k) {
                            ASSERT_TRUE(ParityTolerance::exact().accepts(want[k], got[s * 3 + k])) << label << " sample " << s << " channel " << k << ": library " << want[k] << " node " << got[s * 3 + k];
                        }
                    }
                }
            }
        }
    }
    EXPECT_EQ(6, appended);
}

// LogConvert.dctl's curve menu, every entry both ways, through the node.
TEST_F(NativeODTConvertParityTest, LogConvertMenuMatchesTheDctl)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTLOGCONVERT), PLUGIN_MAJOR_NATRON_ODTLOGCONVERT);
    ASSERT_TRUE(bool(node));
    ODTLogConvert* effect = dynamic_cast<ODTLogConvert*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const dctl::DctlProgram& program = dctl::logConvertProgram();
    const std::vector<std::string>& entries = program.declaredComboEntries("curve");
    ASSERT_FALSE(entries.empty());
    const std::vector<float> samples = sampleRow();

    for (int c = 0; c < (int)entries.size(); ++c) {
        const int option = optionIndex(node, kODTLogConvertParamCurve, entries[c]);
        ASSERT_GE(option, 0) << entries[c] << " is not in the Curve menu";
        const bool acescc = entries[c] == CameraColour::curveInfo(CameraColour::Curve::ACEScc).id;
        for (int decode = 0; decode < 2; ++decode) {
            const std::string label = entries[c] + (decode ? " decode" : " encode");
            program.reset();
            program.set("curve", c);
            program.set("invert", decode);
            ASSERT_TRUE(setKnobValues(node, kODTLogConvertParamCurve, std::vector<double>(1, option)));
            ASSERT_TRUE(setKnobValues(node, kODTLogConvertParamInvert, std::vector<double>(1, decode)));
            const ODTLogConvertOp::Params params = effect->bakeLogConvert(kTime, ViewIdx(0));
            const std::vector<float> got = runRow(samples, [effect, &params](const RowIO& io) { effect->logConvertRow(params, io); });
            const std::vector<dctl::float3> ref = dctl::evaluate(program, dctl::syntheticSamples());
            ASSERT_EQ(ref.size() * 3, got.size()) << label;
            for (std::size_t s = 0; s < ref.size(); ++s) {
                const float expected[3] = { ref[s].x, ref[s].y, ref[s].z };
                for (int k = 0; k < 3; ++k) {
                    const float in = samples[s * 3 + k];
                    if (acescc && inAcesccFixDomain(decode != 0, in)) {
                        continue;
                    }
                    ASSERT_TRUE(kCurveTolerance.accepts(expected[k], got[s * 3 + k])) << label << " of " << in << ": reference " << expected[k] << " node " << got[s * 3 + k];
                }
            }
        }
    }
    program.reset();
}
