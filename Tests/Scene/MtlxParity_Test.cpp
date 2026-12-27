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
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#include <gtest/gtest.h>

#include "MtlxParity.h"

NATRON_NAMESPACE_USING

namespace {
MtlxParity::ReferenceEvaluator&
evaluator()
{
    static MtlxParity::ReferenceEvaluator instance;

    return instance;
}

// True when the test must stop: MaterialX could make no GL context, which fails the test only
// under NATRON_TEST_REQUIRE_GL=1.
bool
skipWithoutGL()
{
    std::string error;
    if (evaluator().available(&error)) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::cout << "[  SKIPPED ] MtlxParity: " << error << std::endl;

    return true;
}

MtlxParity::Case
noiseCase()
{
    MtlxParity::Case parityCase;
    parityCase.nodeDef = "ND_noise3d_float";
    parityCase.inputs["position"] = MtlxParity::Binding::position(8.f);
    parityCase.inputs["amplitude"] = MtlxParity::Binding::constant("1");
    parityCase.inputs["pivot"] = MtlxParity::Binding::constant("0");

    return parityCase;
}

MtlxParity::Case
addCase()
{
    MtlxParity::Case parityCase;
    parityCase.nodeDef = "ND_add_color3";
    parityCase.inputs["in1"] = MtlxParity::Binding::constant("0.25, 0.5, 0.125");
    parityCase.inputs["in2"] = MtlxParity::Binding::constant("0.5, 0.125, 0.25");

    return parityCase;
}

void
expectDeterministic(const MtlxParity::Case& parityCase,
                    int channels)
{
    MtlxParity::Image first;
    MtlxParity::Image second;
    std::string error;

    ASSERT_TRUE(evaluator().evaluate(parityCase, &first, &error)) << error;
    ASSERT_TRUE(evaluator().evaluate(parityCase, &second, &error)) << error;
    EXPECT_EQ(64, first.width);
    EXPECT_EQ(64, first.height);
    EXPECT_EQ(channels, first.channels);
    ASSERT_EQ((std::size_t)(64 * 64 * channels), first.pixels.size());
    const MtlxParity::Comparison comparison = MtlxParity::compareImages(first, second, channels, 0.);
    EXPECT_TRUE(comparison.ok) << MtlxParity::describe(comparison);
}
} // anonymous namespace

TEST(MtlxParity, Noise3dIsDeterministic)
{
    if (skipWithoutGL()) {
        return;
    }
    expectDeterministic(noiseCase(), 1);
}

TEST(MtlxParity, Noise3dVariesOverTheGrid)
{
    if (skipWithoutGL()) {
        return;
    }
    MtlxParity::Image image;
    std::string error;

    ASSERT_TRUE(evaluator().evaluate(noiseCase(), &image, &error)) << error;
    ASSERT_FALSE(image.pixels.empty());
    float low = image.pixels.front();
    float high = low;
    for (float value : image.pixels) {
        ASSERT_TRUE(std::isfinite(value));
        low = std::min(low, value);
        high = std::max(high, value);
    }
    EXPECT_GE(low, -1.f);
    EXPECT_LE(high, 1.f);
    EXPECT_GT(high - low, 0.5f);
}

TEST(MtlxParity, AddColor3IsDeterministic)
{
    if (skipWithoutGL()) {
        return;
    }
    expectDeterministic(addCase(), 3);
}

TEST(MtlxParity, AddColor3OfConstantsIsTheirSum)
{
    if (skipWithoutGL()) {
        return;
    }
    MtlxParity::Image image;
    std::string error;

    ASSERT_TRUE(evaluator().evaluate(addCase(), &image, &error)) << error;
    ASSERT_EQ(3, image.channels);
    MtlxParity::Image expected;
    expected.width = image.width;
    expected.height = image.height;
    expected.channels = 3;
    for (int i = 0; i < image.width * image.height; ++i) {
        expected.pixels.push_back(0.75f);
        expected.pixels.push_back(0.625f);
        expected.pixels.push_back(0.375f);
    }
    const MtlxParity::Comparison comparison = MtlxParity::compareImages(expected, image, 3, 1e-6);
    EXPECT_TRUE(comparison.ok) << MtlxParity::describe(comparison);
}

TEST(MtlxParity, UnknownNodeDefIsAnError)
{
    if (skipWithoutGL()) {
        return;
    }
    MtlxParity::Case parityCase;
    parityCase.nodeDef = "ND_no_such_node";
    MtlxParity::Image image;
    std::string error;

    EXPECT_FALSE(evaluator().evaluate(parityCase, &image, &error));
    EXPECT_NE(std::string::npos, error.find("ND_no_such_node")) << error;
    EXPECT_TRUE(image.pixels.empty());
}

TEST(MtlxParity, CompareImagesReportsTheLargestDifference)
{
    MtlxParity::Image reference;
    reference.width = 2;
    reference.height = 2;
    reference.channels = 1;
    reference.pixels = { 0.f, 0.f, 0.f, 0.f };
    MtlxParity::Image candidate = reference;
    candidate.pixels[1] = 1e-6f;
    candidate.pixels[2] = 0.5f;

    const MtlxParity::Comparison comparison = MtlxParity::compareImages(reference, candidate, 1, 1e-5);
    EXPECT_FALSE(comparison.ok);
    EXPECT_TRUE(comparison.error.empty()) << comparison.error;
    EXPECT_EQ(0, comparison.x);
    EXPECT_EQ(1, comparison.y);
    EXPECT_NEAR(0.5, comparison.maxAbsDiff, 1e-9);

    MtlxParity::Image smaller = reference;
    smaller.width = 1;
    smaller.pixels.resize(2);
    EXPECT_FALSE(MtlxParity::compareImages(reference, smaller, 1, 1e-5).error.empty());
}

TEST(MtlxParity, StrayPixelsAllowOnlyThatManyPixelsBeyondTheTolerance)
{
    MtlxParity::Image reference;
    reference.width = 2;
    reference.height = 2;
    reference.channels = 2;
    reference.pixels = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
    MtlxParity::Image candidate = reference;
    candidate.pixels[0] = 0.5f;
    candidate.pixels[1] = 0.5f;
    candidate.pixels[5] = 0.25f;

    EXPECT_EQ(2, MtlxParity::compareImages(reference, candidate, 2, 1e-5).pixelsOver);
    EXPECT_FALSE(MtlxParity::compareImages(reference, candidate, 2, 1e-5, 1).ok);
    EXPECT_TRUE(MtlxParity::compareImages(reference, candidate, 2, 1e-5, 2).ok);

    MtlxParity::Tolerances tolerances;
    tolerances.strayPixels["ND_splittb_float"] = 32;
    EXPECT_EQ(32, tolerances.strayPixelsOf("ND_splittb_float"));
    EXPECT_EQ(0, tolerances.strayPixelsOf("ND_splitlr_float"));
}
