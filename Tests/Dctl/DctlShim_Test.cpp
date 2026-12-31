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

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "DctlReference.h"

namespace ShimProbe {
using namespace dctl;
DCTL_COMBO_ENUMERATORS(mode, m_passthrough, m_gain, m_ops, m_builtins, m_helpers)
#include "fixtures/ShimProbe.dctl"
} // namespace ShimProbe

namespace {

using dctl::DctlProgram;
using dctl::float3;
using dctl::make_float3;
using dctl::ParamKind;

const DctlProgram&
probe()
{
    static const DctlProgram program("ShimProbe",
                                     dctlTranslationUnitParams(),
                                     &ShimProbe::transform,
                                     { { "mode", dctl::splitEnumeratorSpelling(ShimProbe::modeDctlComboSpelling_) } });
    return program;
}

struct ProbeReset {
    ProbeReset() { probe().reset(); }
    ~ProbeReset() { probe().reset(); }
};

float
opsChannel(float v, float b)
{
    v = v + b;
    v = v - 0.5f;
    v = v * b;
    v = v / 2.0f;
    v += b;
    v -= 1.0f;
    v *= 2.0f;
    v /= b;
    v = 1.0f - v;
    v = 3.0f * v;
    v = v + 0.25f;
    v = 8.0f / v;
    v = -v;
    v = v - b;
    v *= b;
    v += 0.125f;
    v /= 4.0f;
    v = 2.0f + v;
    v = v / b;
    v -= b;
    return v;
}

float
opsPairChannel(float p, float d, float m, float s, float a, float k, float t, float q)
{
    p = p * 2.0f + 1.0f;
    p = -p - 0.5f;
    p = 3.0f - p;
    p = 2.0f * p;
    p = p / d;
    p = 1.0f / p;
    p = p * m;
    p = p - s;
    p += a;
    p -= 0.5f;
    p *= k;
    p /= 3.0f;
    p += 1.0f;
    p -= t;
    p *= 4.0f;
    p /= q;
    p = p + 0.5f;
    return p;
}

TEST(DctlShim, RegistersEveryParamKindWithItsDefault)
{
    const DctlProgram& p = probe();
    const std::vector<std::string> names = p.paramNames();
    ASSERT_EQ(3u, names.size());
    EXPECT_EQ("gain", names[0]);
    EXPECT_EQ("negate", names[1]);
    EXPECT_EQ("mode", names[2]);
    EXPECT_EQ(ParamKind::SliderFloat, p.paramKind("gain"));
    EXPECT_EQ(ParamKind::CheckBox, p.paramKind("negate"));
    EXPECT_EQ(ParamKind::Combo, p.paramKind("mode"));
    EXPECT_EQ(2.0, p.paramDefault("gain"));
    EXPECT_EQ(0.0, p.paramDefault("negate"));
    EXPECT_EQ(1.0, p.paramDefault("mode"));
    EXPECT_FALSE(p.hasParam("ghost"));
    EXPECT_THROW(p.set("ghost", 1.0), std::invalid_argument);
}

TEST(DctlShim, SettersDriveTheProgramAndResetRestoresDefaults)
{
    ProbeReset guard;
    const DctlProgram& p = probe();
    float3 out = p.evaluate(make_float3(1.0f, 2.0f, 3.0f));
    EXPECT_EQ(2.0f, out.x);
    EXPECT_EQ(4.0f, out.y);
    EXPECT_EQ(6.0f, out.z);

    p.set("gain", 0.5);
    p.set("negate", 1.0);
    EXPECT_EQ(0.5, p.get("gain"));
    EXPECT_EQ(1.0, p.get("negate"));
    out = p.evaluate(make_float3(1.0f, 2.0f, 3.0f));
    EXPECT_EQ(-0.5f, out.x);
    EXPECT_EQ(-1.0f, out.y);
    EXPECT_EQ(-1.5f, out.z);

    p.set("mode", ShimProbe::m_passthrough);
    out = p.evaluate(make_float3(1.0f, 2.0f, 3.0f));
    EXPECT_EQ(1.0f, out.x);
    EXPECT_EQ(3.0f, out.z);

    p.reset();
    EXPECT_EQ(2.0, p.get("gain"));
    EXPECT_EQ(0.0, p.get("negate"));
    EXPECT_EQ(1.0, p.get("mode"));
}

TEST(DctlShim, ComboEnumeratorsMatchTheFileAndSkipCommentedDeclarations)
{
    const std::vector<dctl::DctlComboEntry> entries = dctl::dctlComboEntries(dctl::dctlFixturePath("ShimProbe.dctl"), "mode");
    const std::vector<std::string>& declared = probe().declaredComboEntries("mode");
    ASSERT_EQ(5u, entries.size());
    ASSERT_EQ(entries.size(), declared.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        EXPECT_EQ(entries[i].id, declared[i]) << "entry " << i;
    }
    EXPECT_EQ("Pass Through", entries[0].label);
    EXPECT_EQ("Gain (scalar)", entries[1].label);
    EXPECT_EQ("Rec.709 - 2.4 / P3-D65", entries[4].label);
    EXPECT_EQ(4, ShimProbe::m_helpers);
    EXPECT_TRUE(probe().declaredComboEntries("gain").empty());
    EXPECT_THROW(dctl::dctlComboEntries(dctl::dctlFixturePath("ShimProbe.dctl"), "gain"), std::runtime_error);
    EXPECT_THROW(dctl::dctlComboEntries(dctl::dctlFixturePath("NoSuchFile.dctl"), "mode"), std::runtime_error);
}

TEST(DctlShim, VectorOperatorsMatchScalarArithmetic)
{
    ProbeReset guard;
    probe().set("mode", ShimProbe::m_ops);
    const float3 in = make_float3(0.1f, 0.2f, 0.3f);
    const float3 out = probe().evaluate(in);
    const float vx = opsChannel(in.x, 1.0f);
    const float vy = opsChannel(in.y, 2.0f);
    const float vz = opsChannel(in.z, 4.0f);
    ASSERT_TRUE(std::isfinite(vx) && std::isfinite(vy) && std::isfinite(vz));
    EXPECT_EQ(opsPairChannel(vx, 2.0f, 3.0f, 0.25f, 1.0f, 2.0f, 0.5f, 8.0f), out.x);
    EXPECT_EQ(opsPairChannel(vy, 4.0f, 5.0f, 0.75f, 2.0f, 0.5f, 0.25f, 2.0f), out.y);
    EXPECT_EQ(vz, out.z);
}

TEST(DctlShim, ProgramBuiltinsMatchLibm)
{
    ProbeReset guard;
    probe().set("mode", ShimProbe::m_builtins);
    const float r = 1.5f, g = 0.75f, b = 2.5f;
    const float3 out = probe().evaluate(make_float3(r, g, b));
    EXPECT_EQ(::powf(r, g) + ::log2f(b) + ::logf(b), out.x);
    EXPECT_EQ(1.0f * ::sqrtf(b), out.y);
    const float t = (r - 0.0f) / (2.0f - 0.0f);
    EXPECT_EQ(t * t * (3.0f - 2.0f * t) + (r * (1.0f - 0.25f) + g * 0.25f), out.z);
}

TEST(DctlShim, ProgramDefinedHelperWinsOverTheShimsAndVersionMacrosSelectTheModernBranch)
{
    ProbeReset guard;
    probe().set("mode", ShimProbe::m_helpers);
    EXPECT_EQ(1.0f, ShimProbe::probe_version_ok);
    EXPECT_EQ(0.5f, ShimProbe::probe_half);
    const float3 out = probe().evaluate(make_float3(1.0f, 2.0f, 3.0f));
    const auto smooth = [](float x) {
        const float u = std::min(std::max(x / 4.0f, 0.0f), 1.0f);
        return u * u * (3.0f - 2.0f * u);
    };
    EXPECT_EQ(1.0f + smooth(1.0f), out.x);
    EXPECT_EQ(1.0f + smooth(2.0f), out.y);
    EXPECT_EQ(1.0f + smooth(3.0f), out.z);
    EXPECT_EQ(19, __RESOLVE_VER_MAJOR__);
    EXPECT_EQ(1, __RESOLVE_VER_MINOR__);
}

TEST(DctlShim, BuiltinsMatchKnownValues)
{
    using namespace dctl;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float pi = 3.14159265358979323846f;
    EXPECT_EQ(1024.0f, _powf(2.0f, 10.0f));
    EXPECT_TRUE(std::isnan(_powf(-2.0f, 0.5f)));
    EXPECT_EQ(3.0f, _fmaxf(2.0f, 3.0f));
    EXPECT_EQ(2.0f, _fmaxf(nan, 2.0f));
    EXPECT_EQ(2.0f, _fminf(2.0f, 3.0f));
    EXPECT_EQ(2.0f, _fminf(2.0f, nan));
    EXPECT_EQ(2.5f, _fabs(-2.5f));
    EXPECT_EQ(0.0f, _logf(1.0f));
    EXPECT_NEAR(1.0f, _logf(2.718281828f), 1e-6f);
    EXPECT_EQ(1.0f, _expf(0.0f));
    EXPECT_FLOAT_EQ(3.0f, _log2f(8.0f));
    EXPECT_TRUE(std::isnan(_log2f(-16.0f)));
    EXPECT_EQ(4.0f, _sqrtf(16.0f));
    EXPECT_FLOAT_EQ(100.0f, _exp10f(2.0f));
    EXPECT_EQ(::exp10f(0.3f), _exp10f(0.3f));
    EXPECT_FLOAT_EQ(3.0f, _log10f(1000.0f));
    EXPECT_EQ(1.0f, _fmod(7.0f, 3.0f));
    EXPECT_EQ(-1.0f, _fmod(-7.0f, 3.0f));
    EXPECT_EQ(-1.0f, _sign(-3.0f));
    EXPECT_EQ(0.0f, _sign(0.0f));
    EXPECT_EQ(1.0f, _sign(0.5f));
    EXPECT_FLOAT_EQ(8.0f, _exp2f(3.0f));
    EXPECT_EQ(0.0f, _sinf(0.0f));
    EXPECT_EQ(1.0f, _cosf(0.0f));
    EXPECT_FLOAT_EQ(1.0f, _sinf(pi / 2.0f));
    EXPECT_FLOAT_EQ(pi / 4.0f, _atan2f(1.0f, 1.0f));
    EXPECT_FLOAT_EQ(pi / 2.0f, _atan2f(1.0f, 0.0f));
    EXPECT_FLOAT_EQ(pi, _radians(180.0f));
    EXPECT_FLOAT_EQ(180.0f, _degrees(pi));
    EXPECT_FLOAT_EQ(5.0f, _hypotf(3.0f, 4.0f));
    EXPECT_EQ(1.0f, _clampf(5.0f, 0.0f, 1.0f));
    EXPECT_EQ(0.0f, _clampf(-1.0f, 0.0f, 1.0f));
    EXPECT_EQ(0.25f, _clampf(0.25f, 0.0f, 1.0f));
    EXPECT_EQ(0.5f, _smoothstepf(0.0f, 1.0f, 0.5f));
    EXPECT_EQ(0.0f, _smoothstepf(1.0f, 2.0f, 0.5f));
    EXPECT_EQ(1.0f, _smoothstepf(1.0f, 2.0f, 3.0f));
    EXPECT_EQ(2.5f, _mixf(2.0f, 4.0f, 0.25f));
    EXPECT_EQ(6.0f, _mixf(2.0f, 4.0f, 2.0f));
    const float3 m = _mixf3(make_float3(0.0f, 1.0f, 2.0f), make_float3(4.0f, 5.0f, 6.0f), 0.5f);
    EXPECT_EQ(2.0f, m.x);
    EXPECT_EQ(3.0f, m.y);
    EXPECT_EQ(4.0f, m.z);
    const float3 s = _smoothstepf3(0.0f, 1.0f, make_float3(-1.0f, 0.5f, 2.0f));
    EXPECT_EQ(0.0f, s.x);
    EXPECT_EQ(0.5f, s.y);
    EXPECT_EQ(1.0f, s.z);
    const dctl::float2 v = make_float2(1.0f, 2.0f);
    EXPECT_EQ(1.0f, v.x);
    EXPECT_EQ(2.0f, v.y);
}

TEST(DctlShim, UnsupportedStateThrowsOnEvaluate)
{
    const DctlProgram p("Unsupported", {}, &ShimProbe::transform, {}, [] { return false; });
    EXPECT_FALSE(p.isSupported());
    EXPECT_THROW(p.evaluate(make_float3(0.0f, 0.0f, 0.0f)), std::logic_error);
    EXPECT_THROW(dctl::evaluate(p, { make_float3(1.0f, 1.0f, 1.0f) }), std::logic_error);
}

TEST(DctlShim, SyntheticSamplesCoverTheDocumentedRanges)
{
    const std::vector<float3> samples = dctl::syntheticSamples();
    bool hasZero = false, hasNegative = false, hasMax = false, hasGrey18 = false, hasRed = false, hasHalfCode = false;
    float lo = 0.0f, hi = 0.0f;
    for (const float3& s : samples) {
        ASSERT_TRUE(std::isfinite(s.x) && std::isfinite(s.y) && std::isfinite(s.z));
        lo = std::min({ lo, s.x, s.y, s.z });
        hi = std::max({ hi, s.x, s.y, s.z });
        const bool grey = s.x == s.y && s.y == s.z;
        hasZero |= grey && s.x == 0.0f;
        hasNegative |= grey && s.x < 0.0f;
        hasMax |= grey && s.x == 65504.0f;
        hasGrey18 |= grey && s.x == 0.18f;
        hasHalfCode |= grey && s.x == 0.5f;
        hasRed |= s.x == 1.0f && s.y == 0.0f && s.z == 0.0f;
    }
    EXPECT_TRUE(hasZero);
    EXPECT_TRUE(hasNegative);
    EXPECT_TRUE(hasMax);
    EXPECT_TRUE(hasGrey18);
    EXPECT_TRUE(hasHalfCode);
    EXPECT_TRUE(hasRed);
    EXPECT_FLOAT_EQ(-0.1f, lo);
    EXPECT_EQ(65504.0f, hi);

    const std::vector<float3> again = dctl::syntheticSamples();
    ASSERT_EQ(samples.size(), again.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        EXPECT_EQ(samples[i].x, again[i].x);
    }

    ProbeReset guard;
    probe().set("mode", ShimProbe::m_passthrough);
    const std::vector<float3> out = dctl::evaluate(probe(), samples);
    ASSERT_EQ(samples.size(), out.size());
    EXPECT_EQ(samples.back().z, out.back().z);
}

} // namespace
