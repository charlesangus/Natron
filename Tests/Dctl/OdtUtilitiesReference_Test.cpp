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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "OdtUtilitiesReference.h"

namespace {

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

int
comboIndex(const DctlProgram& program, const std::string& param, const std::string& id)
{
    const std::vector<std::string>& entries = program.declaredComboEntries(param);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i] == id) {
            return static_cast<int>(i);
        }
    }
    ADD_FAILURE() << program.name() << " has no " << param << " entry " << id;
    return -1;
}

void
expectDeclaredMatchesFile(const DctlProgram& program, const std::string& file, const std::string& param, std::size_t count)
{
    const std::vector<dctl::DctlComboEntry> entries = dctl::dctlComboEntries(dctl::dctlUpstreamPath(file), param);
    const std::vector<std::string>& declared = program.declaredComboEntries(param);
    ASSERT_EQ(count, entries.size()) << file << " " << param;
    ASSERT_EQ(entries.size(), declared.size()) << file << " " << param;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        EXPECT_EQ(entries[i].id, declared[i]) << file << " " << param << " entry " << i;
        EXPECT_FALSE(entries[i].label.empty()) << file << " " << param << " entry " << i;
    }
}

TEST(OdtUtilitiesReference, DeclaredEnumeratorsMatchTheVendoredFiles)
{
    expectDeclaredMatchesFile(dctl::gamutConvertProgram(), "utilities/GamutConvert.dctl", "ig", 17);
    expectDeclaredMatchesFile(dctl::gamutConvertProgram(), "utilities/GamutConvert.dctl", "og", 17);
    expectDeclaredMatchesFile(dctl::gamutConvertFullProgram(), "utilities/GamutConvertFull.dctl", "ig", 17);
    expectDeclaredMatchesFile(dctl::gamutConvertFullProgram(), "utilities/GamutConvertFull.dctl", "og", 17);
    expectDeclaredMatchesFile(dctl::logConvertProgram(), "utilities/LogConvert.dctl", "curve", 20);
}

TEST(OdtUtilitiesReference, ParamsMatchTheVendoredDeclarations)
{
    const DctlProgram& gc = dctl::gamutConvertProgram();
    EXPECT_EQ((std::vector<std::string> { "ig", "og" }), gc.paramNames());
    const DctlProgram& full = dctl::gamutConvertFullProgram();
    EXPECT_EQ((std::vector<std::string> { "ig", "invert", "og" }), full.paramNames());
    EXPECT_EQ(dctl::ParamKind::CheckBox, full.paramKind("invert"));
    const DctlProgram& log = dctl::logConvertProgram();
    EXPECT_EQ((std::vector<std::string> { "curve", "invert" }), log.paramNames());
    for (const DctlProgram* p : { &gc, &full, &log }) {
        for (const std::string& name : p->paramNames()) {
            EXPECT_EQ(0.0, p->paramDefault(name)) << p->name() << " " << name;
        }
    }
}

TEST(OdtUtilitiesReference, FullReportsOnlyXyzToXyzD65PairsUnsupported)
{
    const DctlProgram& full = dctl::gamutConvertFullProgram();
    ResetOnExit guard(full);
    const int n = static_cast<int>(full.declaredComboEntries("ig").size());
    const int xyz = comboIndex(full, "ig", "i_xyz");
    const int xyzD65 = comboIndex(full, "ig", "i_xyz_d65");
    ASSERT_EQ(xyz, comboIndex(full, "og", "o_xyz"));
    ASSERT_EQ(xyzD65, comboIndex(full, "og", "o_xyz_d65"));
    int unsupported = 0;
    for (int i = 0; i < n; ++i) {
        for (int o = 0; o < n; ++o) {
            full.set("ig", i);
            full.set("og", o);
            const bool expected = !((i == xyz && o == xyzD65) || (i == xyzD65 && o == xyz));
            EXPECT_EQ(expected, full.isSupported()) << i << " -> " << o;
            if (!full.isSupported()) {
                ++unsupported;
                EXPECT_THROW(full.evaluate(make_float3(1.0f, 0.0f, 0.0f)), std::logic_error);
            }
        }
    }
    EXPECT_EQ(2, unsupported);
    full.set("ig", n);
    EXPECT_FALSE(full.isSupported());

    const DctlProgram& gc = dctl::gamutConvertProgram();
    ResetOnExit gcGuard(gc);
    EXPECT_TRUE(gc.isSupported());
    gc.set("og", -1);
    EXPECT_FALSE(gc.isSupported());
}

TEST(OdtUtilitiesReference, Rec709ToXyzOfRedIsTheMatrixFirstColumn)
{
    // GamutConvert.dctl's i_rec709 matrix, first column.
    const float column[3] = { 0.412390799266f, 0.212639005872f, 0.019330818716f };

    const DctlProgram& gc = dctl::gamutConvertProgram();
    ResetOnExit gcGuard(gc);
    gc.set("ig", comboIndex(gc, "ig", "i_rec709"));
    gc.set("og", comboIndex(gc, "og", "o_xyz"));
    const float3 exact = gc.evaluate(make_float3(1.0f, 0.0f, 0.0f));
    EXPECT_EQ(column[0], exact.x);
    EXPECT_EQ(column[1], exact.y);
    EXPECT_EQ(column[2], exact.z);

    const DctlProgram& full = dctl::gamutConvertFullProgram();
    ResetOnExit fullGuard(full);
    full.set("ig", comboIndex(full, "ig", "i_rec709"));
    full.set("og", comboIndex(full, "og", "o_xyz"));
    const float3 computed = full.evaluate(make_float3(1.0f, 0.0f, 0.0f));
    // Full derives the matrix from chromaticities in float, so it carries a few ulps of error.
    EXPECT_NEAR(column[0], computed.x, 2e-6f);
    EXPECT_NEAR(column[1], computed.y, 2e-6f);
    EXPECT_NEAR(column[2], computed.z, 2e-6f);

    // Rec.709 is already D65, so XYZ D65 takes the same matrix with no adaptation.
    full.set("og", comboIndex(full, "og", "o_xyz_d65"));
    const float3 d65 = full.evaluate(make_float3(1.0f, 0.0f, 0.0f));
    EXPECT_EQ(computed.x, d65.x);
    EXPECT_EQ(computed.y, d65.y);
    EXPECT_EQ(computed.z, d65.z);
}

TEST(OdtUtilitiesReference, EqualGamutsPassThroughEvenInverted)
{
    const DctlProgram& full = dctl::gamutConvertFullProgram();
    ResetOnExit guard(full);
    const int awg4 = comboIndex(full, "ig", "i_awg4");
    full.set("ig", awg4);
    full.set("og", awg4);
    full.set("invert", 1);
    const float3 in = make_float3(0.3f, -0.2f, 5.0f);
    const float3 out = full.evaluate(in);
    EXPECT_EQ(in.x, out.x);
    EXPECT_EQ(in.y, out.y);
    EXPECT_EQ(in.z, out.z);
}

TEST(OdtUtilitiesReference, LogCurvesHitPublishedGreyCodes)
{
    const DctlProgram& log = dctl::logConvertProgram();
    ResetOnExit guard(log);
    const float3 grey = make_float3(0.18f, 0.18f, 0.18f);

    log.set("curve", comboIndex(log, "curve", "arri_logc3"));
    const float3 logc3 = log.evaluate(grey);
    EXPECT_NEAR(0.391007f, logc3.x, 1e-6f);
    EXPECT_EQ(logc3.x, logc3.y);
    EXPECT_EQ(logc3.x, logc3.z);

    log.set("curve", comboIndex(log, "curve", "sony_slog3"));
    EXPECT_FLOAT_EQ(420.0f / 1023.0f, log.evaluate(grey).x);

    log.set("invert", 1);
    EXPECT_NEAR(0.18f, log.evaluate(make_float3(420.0f / 1023.0f, 0.0f, 0.0f)).x, 1e-6f);
    log.set("curve", comboIndex(log, "curve", "arri_logc3"));
    EXPECT_NEAR(0.18f, log.evaluate(logc3).x, 1e-6f);
}

TEST(OdtUtilitiesReference, EveryProgramEvaluatesTheSyntheticSamples)
{
    const std::vector<float3> samples = dctl::syntheticSamples();
    for (const DctlProgram* p : { &dctl::gamutConvertProgram(), &dctl::gamutConvertFullProgram(), &dctl::logConvertProgram() }) {
        ResetOnExit guard(*p);
        EXPECT_EQ(samples.size(), dctl::evaluate(*p, samples).size()) << p->name();
    }
}

} // namespace
