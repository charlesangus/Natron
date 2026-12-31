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
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Color/CameraColour.h"
#include "Tests/NativeParity.h"

#include "OdtUtilitiesReference.h"

NATRON_NAMESPACE_USING

namespace {
using namespace CameraColour;

constexpr int kDctlGamutCount = 17;

// The DCTL builds its matrices in float, so its entries are off the double library's by up to
// 1.7e-6 and the output error grows with the input. Both sides are divided by the largest input
// magnitude before comparing; the worst scaled difference measured is 2.1e-6 (ap0 to rec709).
const ParityTolerance kGamutTolerance = ParityTolerance::make(1e-6, 2e-6);
const ParityTolerance kCurveTolerance = ParityTolerance::arithmetic();

struct GamutCase {
    bool full;
    int in;
    int out;
    bool invert;
};

std::ostream&
operator<<(std::ostream& os,
           const GamutCase& c)
{
    return os << (c.full ? "full " : "gc ") << c.in << "->" << c.out << (c.invert ? " invert" : "");
}

struct CurveCase {
    int curve;
    bool decoding;
};

std::ostream&
operator<<(std::ostream& os,
           const CurveCase& c)
{
    return os << c.curve << (c.decoding ? " decode" : " encode");
}

Gamut
gamutForEntry(const dctl::DctlProgram& program,
              const char* param,
              int index)
{
    const std::string& entry = program.declaredComboEntries(param)[index];
    Gamut gamut = Gamut::XYZ;
    EXPECT_TRUE(gamutFromId(entry.substr(2), &gamut)) << program.name() << " " << entry;
    return gamut;
}

void
expectGamutParity(const dctl::DctlProgram& program,
                  const Mat3& matrix,
                  const std::string& label)
{
    const Mat3f m = toFloat(matrix);
    for (const dctl::float3& sample : dctl::syntheticSamples()) {
        const dctl::float3 ref = program.evaluate(sample);
        float rgb[3] = { sample.x, sample.y, sample.z };
        applyMatrix(m, rgb);
        const float expected[3] = { ref.x, ref.y, ref.z };
        const float scale = std::max({ 1.f, std::fabs(sample.x), std::fabs(sample.y), std::fabs(sample.z) });
        for (int k = 0; k < 3; ++k) {
            if (!kGamutTolerance.accepts(expected[k] / scale, rgb[k] / scale)) {
                ADD_FAILURE() << label << " channel " << k << " input (" << sample.x << ", " << sample.y << ", "
                              << sample.z << ") reference " << expected[k] << " library " << rgb[k];
                return;
            }
        }
    }
}

std::vector<GamutCase>
gamutCases()
{
    std::vector<GamutCase> cases;
    for (int i = 0; i < kDctlGamutCount; ++i) {
        for (int o = 0; o < kDctlGamutCount; ++o) {
            cases.push_back({ true, i, o, false });
            cases.push_back({ true, i, o, true });
            cases.push_back({ false, i, o, false });
        }
    }
    return cases;
}

class CameraColourGamutParity
    : public ::testing::TestWithParam<GamutCase> {
};

TEST_P(CameraColourGamutParity, MatchesTheDctl)
{
    const GamutCase c = GetParam();
    const dctl::DctlProgram& program = c.full ? dctl::gamutConvertFullProgram() : dctl::gamutConvertProgram();
    program.reset();
    program.set("ig", c.in);
    program.set("og", c.out);
    if (c.full) {
        program.set("invert", c.invert ? 1. : 0.);
    }
    const Gamut in = gamutForEntry(program, "ig", c.in);
    const Gamut out = gamutForEntry(program, "og", c.out);
    if (program.isSupported()) {
        const Adaptation adaptation = c.full ? Adaptation::CAT02 : Adaptation::None;
        const std::string label = std::string(gamutInfo(in).id) + " -> " + gamutInfo(out).id;
        expectGamutParity(program, gamutConvertMatrix(in, out, adaptation, c.invert), label);
    }
    program.reset();
}

INSTANTIATE_TEST_CASE_P(AllPairs, CameraColourGamutParity, ::testing::ValuesIn(gamutCases()));

std::vector<CurveCase>
curveCases()
{
    std::vector<CurveCase> cases;
    for (int i = 0; i < kCurveCount; ++i) {
        cases.push_back({ i, false });
        cases.push_back({ i, true });
    }
    return cases;
}

bool
inAcesccFixDomain(bool decoding,
                  float x)
{
    static const float cap = (std::log2(65504.0f) + 9.72f) / 17.52f;
    return decoding ? x >= cap : x <= 0.0f;
}

class CameraColourCurveParity
    : public ::testing::TestWithParam<CurveCase> {
};

TEST_P(CameraColourCurveParity, MatchesTheDctl)
{
    const CurveCase c = GetParam();
    const Curve curve = static_cast<Curve>(c.curve);
    const dctl::DctlProgram& program = dctl::logConvertProgram();
    program.reset();
    const std::vector<std::string>& entries = program.declaredComboEntries("curve");
    ASSERT_EQ(static_cast<int>(entries.size()), kCurveCount);
    ASSERT_EQ(entries[c.curve], curveInfo(curve).id);
    program.set("curve", c.curve);
    program.set("invert", c.decoding ? 1. : 0.);
    const CurveFn f = c.decoding ? decoder(curve) : encoder(curve);
    for (const dctl::float3& sample : dctl::syntheticSamples()) {
        const dctl::float3 ref = program.evaluate(sample);
        const float in[3] = { sample.x, sample.y, sample.z };
        const float expected[3] = { ref.x, ref.y, ref.z };
        for (int k = 0; k < 3; ++k) {
            if (curve == Curve::ACEScc && inAcesccFixDomain(c.decoding, in[k])) {
                continue;
            }
            const float got = f(in[k]);
            EXPECT_TRUE(kCurveTolerance.accepts(expected[k], got))
                << curveInfo(curve).id << (c.decoding ? " decode " : " encode ") << in[k] << " reference "
                << expected[k] << " library " << got;
        }
    }
    program.reset();
}

INSTANTIATE_TEST_CASE_P(AllCurves, CameraColourCurveParity, ::testing::ValuesIn(curveCases()));
} // namespace
