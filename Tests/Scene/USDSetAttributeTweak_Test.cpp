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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Scene/USDSetAttributeTweak.h"

NATRON_NAMESPACE_USING

namespace {
using PXR_NS::GfHalf;
using PXR_NS::VtArray;
using PXR_NS::VtValue;
using USDSetAttributeTweak::Op;

struct TweakCase {
    std::string name;
    VtValue existing;
    VtValue value;
    VtValue sum;
    VtValue product;
    VtValue existingArray;
    VtValue sumArray;
    VtValue productArray;
};

template <typename T>
TweakCase
makeCase(const std::string& name,
         const T& a,
         const T& b,
         const T& sum,
         const T& product)
{
    TweakCase c;
    c.name = name;
    c.existing = VtValue(a);
    c.value = VtValue(b);
    c.sum = VtValue(sum);
    c.product = VtValue(product);
    c.existingArray = VtValue(VtArray<T>(2, a));
    c.sumArray = VtValue(VtArray<T>(2, sum));
    c.productArray = VtValue(VtArray<T>(2, product));
    return c;
}

std::vector<TweakCase>
makeCases()
{
    using namespace PXR_NS;
    std::vector<TweakCase> cases;
    cases.push_back(makeCase<int>("int", 7, 3, 10, 21));
    cases.push_back(makeCase<unsigned int>("uint", 7u, 3u, 10u, 21u));
    cases.push_back(makeCase<GfHalf>("half", GfHalf(1.5f), GfHalf(2.0f), GfHalf(3.5f), GfHalf(3.0f)));
    cases.push_back(makeCase<float>("float", 1.5f, 2.0f, 3.5f, 3.0f));
    cases.push_back(makeCase<double>("double", 1.5, 2.0, 3.5, 3.0));
    cases.push_back(makeCase<GfVec2f>("float2", GfVec2f(1, 2), GfVec2f(3, 4), GfVec2f(4, 6), GfVec2f(3, 8)));
    cases.push_back(makeCase<GfVec3f>("float3", GfVec3f(1, 2, 3), GfVec3f(4, 5, 6), GfVec3f(5, 7, 9), GfVec3f(4, 10, 18)));
    cases.push_back(makeCase<GfVec4f>("float4", GfVec4f(1, 2, 3, 4), GfVec4f(5, 6, 7, 8), GfVec4f(6, 8, 10, 12), GfVec4f(5, 12, 21, 32)));
    cases.push_back(makeCase<GfVec2d>("double2", GfVec2d(1, 2), GfVec2d(3, 4), GfVec2d(4, 6), GfVec2d(3, 8)));
    cases.push_back(makeCase<GfVec3d>("double3", GfVec3d(1, 2, 3), GfVec3d(4, 5, 6), GfVec3d(5, 7, 9), GfVec3d(4, 10, 18)));
    cases.push_back(makeCase<GfVec4d>("double4", GfVec4d(1, 2, 3, 4), GfVec4d(5, 6, 7, 8), GfVec4d(6, 8, 10, 12), GfVec4d(5, 12, 21, 32)));
    return cases;
}

const std::vector<TweakCase>&
allCases()
{
    static const std::vector<TweakCase> cases = makeCases();
    return cases;
}

class USDSetAttributeTweakTest : public ::testing::TestWithParam<int> {
protected:
    const TweakCase& tweakCase() const { return allCases()[GetParam()]; }
};

std::vector<int>
caseIndices()
{
    std::vector<int> indices;
    for (size_t i = 0; i < allCases().size(); ++i) {
        indices.push_back((int)i);
    }
    return indices;
}
} // anonymous namespace

TEST_P(USDSetAttributeTweakTest, AddCombinesTheValues)
{
    const TweakCase& c = tweakCase();
    VtValue result;
    std::string error;
    bool clamped = true;
    ASSERT_TRUE(USDSetAttributeTweak::combine(Op::Add, c.existing, c.value, &result, &error, &clamped)) << c.name << ": " << error;
    EXPECT_TRUE(result == c.sum) << c.name;
    EXPECT_FALSE(clamped) << c.name;
}

TEST_P(USDSetAttributeTweakTest, MultiplyCombinesTheValuesComponentWise)
{
    const TweakCase& c = tweakCase();
    VtValue result;
    std::string error;
    ASSERT_TRUE(USDSetAttributeTweak::combine(Op::Multiply, c.existing, c.value, &result, &error)) << c.name << ": " << error;
    EXPECT_TRUE(result == c.product) << c.name;
}

TEST_P(USDSetAttributeTweakTest, ArrayBroadcastsTheValueOverEveryElement)
{
    const TweakCase& c = tweakCase();
    VtValue result;
    std::string error;
    ASSERT_TRUE(USDSetAttributeTweak::combineArray(Op::Add, c.existingArray, c.value, &result, &error)) << c.name << ": " << error;
    EXPECT_TRUE(result == c.sumArray) << c.name;
    ASSERT_TRUE(USDSetAttributeTweak::combineArray(Op::Multiply, c.existingArray, c.value, &result, &error)) << c.name << ": " << error;
    EXPECT_TRUE(result == c.productArray) << c.name;
}

TEST_P(USDSetAttributeTweakTest, AValueOfAnotherTypeIsAnErrorAndLeavesTheResultAlone)
{
    const TweakCase& c = tweakCase();
    const VtValue other(std::string("text"));
    VtValue result(42);
    std::string error;
    EXPECT_FALSE(USDSetAttributeTweak::combine(Op::Add, c.existing, other, &result, &error)) << c.name;
    EXPECT_FALSE(error.empty()) << c.name;
    EXPECT_TRUE(result == VtValue(42)) << c.name;

    error.clear();
    EXPECT_FALSE(USDSetAttributeTweak::combineArray(Op::Multiply, c.existingArray, other, &result, &error)) << c.name;
    EXPECT_FALSE(error.empty()) << c.name;
}

TEST_P(USDSetAttributeTweakTest, AScalarIsNotAnArrayAndAnArrayIsNotAScalar)
{
    const TweakCase& c = tweakCase();
    VtValue result;
    std::string error;
    EXPECT_FALSE(USDSetAttributeTweak::combine(Op::Add, c.existingArray, c.value, &result, &error)) << c.name;
    EXPECT_FALSE(USDSetAttributeTweak::combineArray(Op::Add, c.existing, c.value, &result, &error)) << c.name;
}

INSTANTIATE_TEST_CASE_P(EveryArithmeticType, USDSetAttributeTweakTest, ::testing::ValuesIn(caseIndices()));

TEST(USDSetAttributeTweak, HalfIsComputedInFloatAndNarrowed)
{
    VtValue result;
    std::string error;
    // 2049 is not a half; the float sum is rounded to the nearest half on the way back.
    ASSERT_TRUE(USDSetAttributeTweak::combine(Op::Add, VtValue(GfHalf(2048.0f)), VtValue(GfHalf(1.0f)), &result, &error)) << error;
    ASSERT_TRUE(result.IsHolding<GfHalf>());
    EXPECT_EQ((float)result.UncheckedGet<GfHalf>(), (float)GfHalf(2049.0f));
}

TEST(USDSetAttributeTweak, UintResultBelowZeroClampsAndFlags)
{
    VtValue result;
    std::string error;
    bool clamped = false;
    ASSERT_TRUE(USDSetAttributeTweak::combine(Op::Add, VtValue(3u), VtValue(-5), &result, &error, &clamped)) << error;
    EXPECT_TRUE(result == VtValue(0u));
    EXPECT_TRUE(clamped);

    clamped = false;
    ASSERT_TRUE(USDSetAttributeTweak::combine(Op::Add, VtValue(3u), VtValue(-2), &result, &error, &clamped)) << error;
    EXPECT_TRUE(result == VtValue(1u));
    EXPECT_FALSE(clamped);

    clamped = false;
    ASSERT_TRUE(USDSetAttributeTweak::combine(Op::Multiply, VtValue(3u), VtValue(-1), &result, &error, &clamped)) << error;
    EXPECT_TRUE(result == VtValue(0u));
    EXPECT_TRUE(clamped);
}

TEST(USDSetAttributeTweak, UintArrayFlagsWhenAnyElementClamps)
{
    VtArray<unsigned int> existing;
    existing.push_back(1u);
    existing.push_back(10u);
    VtValue result;
    std::string error;
    bool clamped = false;
    ASSERT_TRUE(USDSetAttributeTweak::combineArray(Op::Add, VtValue(existing), VtValue(-5), &result, &error, &clamped)) << error;
    VtArray<unsigned int> expected;
    expected.push_back(0u);
    expected.push_back(5u);
    EXPECT_TRUE(result == VtValue(expected));
    EXPECT_TRUE(clamped);
}

TEST(USDSetAttributeTweak, UintAboveItsRangeClamps)
{
    VtValue result;
    std::string error;
    bool clamped = false;
    ASSERT_TRUE(USDSetAttributeTweak::combine(Op::Add, VtValue(4294967295u), VtValue(1u), &result, &error, &clamped)) << error;
    EXPECT_TRUE(result == VtValue(4294967295u));
    EXPECT_TRUE(clamped);
}

TEST(USDSetAttributeTweak, IntSaturatesInsteadOfWrapping)
{
    VtValue result;
    std::string error;
    ASSERT_TRUE(USDSetAttributeTweak::combine(Op::Multiply, VtValue(2000000000), VtValue(2), &result, &error)) << error;
    EXPECT_TRUE(result == VtValue(2147483647));
}

TEST(USDSetAttributeTweak, UnsupportedTypesReportAnError)
{
    VtValue result;
    std::string error;
    EXPECT_FALSE(USDSetAttributeTweak::combine(Op::Add, VtValue(std::string("a")), VtValue(std::string("b")), &result, &error));
    EXPECT_NE(error.find("cannot be added to"), std::string::npos) << error;

    error.clear();
    EXPECT_FALSE(USDSetAttributeTweak::combine(Op::Add, VtValue(true), VtValue(true), &result, &error));
    EXPECT_NE(error.find("cannot be added to"), std::string::npos) << error;

    error.clear();
    EXPECT_FALSE(USDSetAttributeTweak::combine(Op::Multiply, VtValue(PXR_NS::TfToken("a")), VtValue(PXR_NS::TfToken("b")), &result, &error));
    EXPECT_NE(error.find("cannot be multiplied"), std::string::npos) << error;
}

TEST(USDSetAttributeTweak, MismatchedHeldTypesReportAnError)
{
    VtValue result;
    std::string error;
    EXPECT_FALSE(USDSetAttributeTweak::combine(Op::Add, VtValue(1.0f), VtValue(1.0), &result, &error));
    EXPECT_FALSE(error.empty());

    error.clear();
    EXPECT_FALSE(USDSetAttributeTweak::combine(Op::Multiply, VtValue(PXR_NS::GfVec3f(1, 2, 3)), VtValue(PXR_NS::GfVec3d(1, 2, 3)), &result, &error));
    EXPECT_FALSE(error.empty());
}
