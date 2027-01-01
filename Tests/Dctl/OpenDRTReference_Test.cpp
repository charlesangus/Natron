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

#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "OpenDRTReference.h"

namespace {

using dctl::DctlParamDecl;
using dctl::DctlProgram;
using dctl::float3;
using dctl::make_float3;

struct ResetOnExit {
    explicit ResetOnExit(const DctlProgram& p)
        : program(p)
    {
        program.reset();
    }
    ~ResetOnExit() { program.reset(); }
    const DctlProgram& program;
};

std::uint32_t
bits(float v)
{
    std::uint32_t u;
    std::memcpy(&u, &v, sizeof(u));
    return u;
}

bool
sameBits(const float3& a, const float3& b)
{
    return bits(a.x) == bits(b.x) && bits(a.y) == bits(b.y) && bits(a.z) == bits(b.z);
}

std::string
str(const float3& v)
{
    return "(" + std::to_string(v.x) + ", " + std::to_string(v.y) + ", " + std::to_string(v.z) + ")";
}

const std::vector<DctlParamDecl>&
commentedParams()
{
    static const std::vector<DctlParamDecl> decls = dctl::dctlCommentedParams(dctl::dctlUpstreamPath(dctl::kOpenDrtDctl));
    return decls;
}

const DctlParamDecl*
commented(const std::string& name)
{
    for (const DctlParamDecl& d : commentedParams()) {
        if (d.name == name) {
            return &d;
        }
    }
    return nullptr;
}

std::vector<std::string>
ids(const std::vector<dctl::DctlComboEntry>& entries)
{
    std::vector<std::string> out;
    for (const dctl::DctlComboEntry& e : entries) {
        out.push_back(e.id);
    }
    return out;
}

void
expectDeclaredMatchesActive(const DctlProgram& program, const std::string& param, std::size_t count)
{
    const std::vector<dctl::DctlComboEntry> entries = dctl::dctlComboEntries(dctl::dctlUpstreamPath(dctl::kOpenDrtDctl), param);
    ASSERT_EQ(count, entries.size()) << param;
    EXPECT_EQ(ids(entries), program.declaredComboEntries(param)) << program.name() << " " << param;
    for (const dctl::DctlComboEntry& e : entries) {
        EXPECT_FALSE(e.label.empty()) << param << " " << e.id;
    }
}

void
expectDeclaredMatchesCommented(const DctlProgram& program, const std::string& param, std::size_t count)
{
    const DctlParamDecl* decl = commented(param);
    ASSERT_NE(nullptr, decl) << param;
    ASSERT_EQ(count, decl->comboEntries.size()) << param;
    EXPECT_EQ(ids(decl->comboEntries), program.declaredComboEntries(param)) << program.name() << " " << param;
}

TEST(OpenDRTReference, PresetModeEnumeratorsMatchTheVendoredFile)
{
    const DctlProgram& p = dctl::openDrtProgram();
    expectDeclaredMatchesActive(p, "in_gamut", 15);
    expectDeclaredMatchesActive(p, "in_oetf", 10);
    expectDeclaredMatchesActive(p, "look_preset", 7);
    expectDeclaredMatchesActive(p, "tonescale_preset", 14);
    expectDeclaredMatchesActive(p, "_cwp", 7);
    expectDeclaredMatchesActive(p, "display_encoding_preset", 9);
}

TEST(OpenDRTReference, StickshiftEnumeratorsMatchTheVendoredFile)
{
    const DctlProgram& s = dctl::openDrtStickshiftProgram();
    expectDeclaredMatchesActive(s, "in_gamut", 15);
    expectDeclaredMatchesActive(s, "in_oetf", 10);
    expectDeclaredMatchesActive(s, "look_preset", 7);
    expectDeclaredMatchesActive(s, "tonescale_preset", 14);
    expectDeclaredMatchesActive(s, "display_encoding_preset", 9);
    expectDeclaredMatchesCommented(s, "_cwp", 6);
    expectDeclaredMatchesCommented(s, "_tn_su", 3);
    expectDeclaredMatchesCommented(s, "_display_gamut", 6);
    expectDeclaredMatchesCommented(s, "_eotf", 6);
}

TEST(OpenDRTReference, PresetModeParamsAreTheActiveDeclarations)
{
    const DctlProgram& p = dctl::openDrtProgram();
    EXPECT_EQ((std::vector<std::string> { "in_gamut", "in_oetf", "tn_Lp", "tn_gb", "pt_hdr", "tn_Lg", "crv_enable", "look_preset",
                                          "tonescale_preset", "_cwp", "_cwp_lm", "display_encoding_preset" }),
              p.paramNames());
    EXPECT_EQ(14.0, p.paramDefault("in_gamut"));
    EXPECT_EQ(1.0, p.paramDefault("in_oetf"));
    EXPECT_EQ(0.0, p.paramDefault("_cwp"));
    EXPECT_EQ(dctl::ParamKind::CheckBox, p.paramKind("crv_enable"));
}

TEST(OpenDRTReference, StickshiftDeclaresEveryCommentedParam)
{
    const std::vector<DctlParamDecl>& decls = commentedParams();
    // The stickshift set, plus the alternative look_preset declaration that adds Base.
    ASSERT_EQ(69u, decls.size());

    const DctlProgram& s = dctl::openDrtStickshiftProgram();
    const DctlProgram& p = dctl::openDrtProgram();
    std::set<std::string> expected;
    for (const std::string& name : p.paramNames()) {
        expected.insert(name);
    }
    std::size_t stickshiftDecls = 0;
    for (const DctlParamDecl& d : decls) {
        if (d.name == "look_preset") {
            continue;
        }
        ++stickshiftDecls;
        expected.insert(d.name);
        ASSERT_TRUE(s.hasParam(d.name)) << d.name;
        EXPECT_EQ(d.kind, s.paramKind(d.name)) << d.name;
        EXPECT_EQ(d.defaultValue, s.paramDefault(d.name)) << d.name;
        EXPECT_FALSE(d.label.empty()) << d.name;
    }
    EXPECT_EQ(68u, stickshiftDecls);
    const std::vector<std::string> names = s.paramNames();
    EXPECT_EQ(expected, std::set<std::string>(names.begin(), names.end()));
    EXPECT_EQ(names.size(), expected.size());
}

TEST(OpenDRTReference, CommentedLookListAddsBaseToTheActiveOne)
{
    const DctlParamDecl* withBase = commented("look_preset");
    ASSERT_NE(nullptr, withBase);
    const std::vector<dctl::DctlComboEntry> active = dctl::dctlComboEntries(dctl::dctlUpstreamPath(dctl::kOpenDrtDctl), "look_preset");
    ASSERT_EQ(active.size() + 1, withBase->comboEntries.size());
    for (std::size_t i = 0; i < active.size(); ++i) {
        EXPECT_EQ(active[i].id, withBase->comboEntries[i].id);
        EXPECT_EQ(active[i].label, withBase->comboEntries[i].label);
    }
    EXPECT_EQ("Base", withBase->comboEntries.back().label);
}

TEST(OpenDRTReference, StickshiftDefaultsEqualPresetModeDefaultsBitForBit)
{
    const DctlProgram& p = dctl::openDrtProgram();
    const DctlProgram& s = dctl::openDrtStickshiftProgram();
    ResetOnExit pGuard(p);
    ResetOnExit sGuard(s);
    EXPECT_EQ(2.0, s.get("_cwp"));
    const std::vector<float3> samples = dctl::openDrtSamples();
    const std::vector<float3> preset = dctl::evaluate(p, samples);
    const std::vector<float3> stick = dctl::evaluate(s, samples);
    ASSERT_EQ(preset.size(), stick.size());
    int mismatches = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (!sameBits(preset[i], stick[i]) && ++mismatches <= 10) {
            ADD_FAILURE() << "sample " << i << " " << str(samples[i]) << ": preset " << str(preset[i]) << " stickshift " << str(stick[i]);
        }
    }
    EXPECT_EQ(0, mismatches);
}

TEST(OpenDRTReference, PositionMattersOnlyWithTheOverlay)
{
    const DctlProgram& p = dctl::openDrtProgram();
    ResetOnExit guard(p);
    const float3 grey = make_float3(0.18f, 0.18f, 0.18f);
    const float3 plain = p.evaluate(grey);
    const int w = 64;
    const int h = 36;
    for (int y = 0; y < h; y += 7) {
        for (int x = 0; x < w; x += 9) {
            EXPECT_TRUE(sameBits(plain, p.evaluateAt(w, h, x, y, grey))) << x << ", " << y;
        }
    }
    EXPECT_THROW(p.evaluateAt(0, h, 0, 0, grey), std::invalid_argument);

    p.set("crv_enable", 1);
    int drawn = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (!sameBits(plain, p.evaluateAt(w, h, x, y, grey))) {
                ++drawn;
            }
        }
    }
    EXPECT_GT(drawn, 0);
    EXPECT_LT(drawn, w * h);
}

TEST(OpenDRTReference, SupportedStatesFollowTheDefinedBranches)
{
    const DctlProgram& p = dctl::openDrtProgram();
    ResetOnExit pGuard(p);
    EXPECT_TRUE(p.isSupported());
    p.set("look_preset", 7);
    EXPECT_TRUE(p.isSupported());
    const float3 base = p.evaluate(make_float3(0.18f, 0.18f, 0.18f));
    EXPECT_TRUE(std::isfinite(base.x) && std::isfinite(base.y) && std::isfinite(base.z)) << str(base);
    p.set("look_preset", 8);
    EXPECT_FALSE(p.isSupported());
    EXPECT_THROW(p.evaluate(make_float3(0.18f, 0.18f, 0.18f)), std::logic_error);
    p.reset();
    p.set("display_encoding_preset", 9);
    EXPECT_FALSE(p.isSupported());
    p.reset();
    p.set("in_gamut", 15);
    EXPECT_FALSE(p.isSupported());

    const DctlProgram& s = dctl::openDrtStickshiftProgram();
    ResetOnExit sGuard(s);
    EXPECT_TRUE(s.isSupported());
    s.set("_cwp", 6);
    EXPECT_FALSE(s.isSupported());
    s.reset();
    s.set("_eotf", 6);
    EXPECT_FALSE(s.isSupported());
    s.reset();
    s.set("look_preset", 99);
    EXPECT_TRUE(s.isSupported());
}

TEST(OpenDRTReference, InputToP3ComposesTheDctlMatrices)
{
    const dctl::OpenDrtHelpers& helpers = dctl::openDrtHelpers();
    // P3D65 through XYZ and back carries only the rounding of the DCTL's float matrices.
    const dctl::OpenDrtMat3 p3 = helpers.inputToP3(3);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(r == c ? 1.0 : 0.0, p3[r][c], 1e-6) << r << ", " << c;
        }
    }
    for (int g = 0; g < 15; ++g) {
        const dctl::OpenDrtMat3 m = helpers.inputToP3(g);
        const double white = m[1][0] + m[1][1] + m[1][2];
        EXPECT_TRUE(std::isfinite(white)) << g;
        const dctl::OpenDrtMat3 other = dctl::openDrtStickshiftHelpers().inputToP3(g);
        EXPECT_EQ(m, other) << g;
    }
    EXPECT_THROW(helpers.inputToP3(15), std::out_of_range);
    EXPECT_THROW(helpers.inputToP3(-1), std::out_of_range);
}

TEST(OpenDRTReference, BothProgramsExportTheSameHelpers)
{
    const dctl::OpenDrtHelpers& a = dctl::openDrtHelpers();
    const dctl::OpenDrtHelpers& b = dctl::openDrtStickshiftHelpers();
    for (const float3& v : dctl::syntheticSamples()) {
        for (int tf = 0; tf < 10; ++tf) {
            EXPECT_TRUE(sameBits(a.linearize(v, tf), b.linearize(v, tf))) << tf << " " << str(v);
        }
        for (int inv = 0; inv < 2; ++inv) {
            EXPECT_TRUE(sameBits(a.eotfPq(v, inv), b.eotfPq(v, inv))) << str(v);
            EXPECT_TRUE(sameBits(a.eotfHlg(v, inv), b.eotfHlg(v, inv))) << str(v);
        }
        for (int gamut = 0; gamut < 6; ++gamut) {
            for (int cwp = 0; cwp < 6; ++cwp) {
                EXPECT_TRUE(sameBits(a.displayGamutWhitepoint(v, 0.5f, 0.25f, gamut, cwp), b.displayGamutWhitepoint(v, 0.5f, 0.25f, gamut, cwp)))
                    << gamut << " " << cwp << " " << str(v);
            }
        }
        EXPECT_EQ(bits(a.softplus(v.x, 0.06f)), bits(b.softplus(v.x, 0.06f))) << v.x;
        EXPECT_EQ(bits(a.softplusConstraint(v.x, 0.06f, 0.1f, 0.1f)), bits(b.softplusConstraint(v.x, 0.06f, 0.1f, 0.1f))) << v.x;
        EXPECT_EQ(bits(a.compressHyperbolicPower(v.x, 0.5f, 1.4f)), bits(b.compressHyperbolicPower(v.x, 0.5f, 1.4f))) << v.x;
        EXPECT_EQ(bits(a.compressToeQuadratic(v.x, 0.003f, 0)), bits(b.compressToeQuadratic(v.x, 0.003f, 0))) << v.x;
        EXPECT_EQ(bits(a.compressToeCubic(v.x, 0.5f, 0.0625f, 0)), bits(b.compressToeCubic(v.x, 0.5f, 0.0625f, 0))) << v.x;
        EXPECT_EQ(bits(a.contrastHigh(v.x, 1.2f, 1.0f, 4.0f, 0)), bits(b.contrastHigh(v.x, 1.2f, 1.0f, 4.0f, 0))) << v.x;
    }
}

TEST(OpenDRTReference, DisplayEotfsRoundTrip)
{
    const dctl::OpenDrtHelpers& h = dctl::openDrtHelpers();
    const float3 v = make_float3(0.01f, 0.1f, 0.5f);
    const float3 pq = h.eotfPq(h.eotfPq(v, 1), 0);
    EXPECT_NEAR(v.x, pq.x, 1e-5f);
    EXPECT_NEAR(v.y, pq.y, 1e-5f);
    EXPECT_NEAR(v.z, pq.z, 1e-5f);
    const float3 hlg = h.eotfHlg(h.eotfHlg(v, 1), 0);
    EXPECT_NEAR(v.x, hlg.x, 1e-5f);
    EXPECT_NEAR(v.y, hlg.y, 1e-5f);
    EXPECT_NEAR(v.z, hlg.z, 1e-5f);
    // ST 2084 encodes 100 nits, 0.01 of its 10000 nit range, near code value 0.508.
    EXPECT_NEAR(0.508078f, h.eotfPq(make_float3(0.01f, 0.01f, 0.01f), 1).x, 1e-4f);
}

TEST(OpenDRTReference, SamplesAddAHueRing)
{
    const std::vector<float3> samples = dctl::openDrtSamples();
    const std::vector<float3> synthetic = dctl::syntheticSamples();
    ASSERT_EQ(synthetic.size() + 36u * 4u * 5u, samples.size());
    for (std::size_t i = 0; i < synthetic.size(); ++i) {
        EXPECT_TRUE(sameBits(synthetic[i], samples[i])) << i;
    }
}

} // namespace
