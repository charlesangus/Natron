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

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Network/CurveNet/CurveNetAlign.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_USING

namespace {

// Linear curves that hold outside their samples, so the expected values are easy to work out by
// hand: a spans frames 1 to 4 and b frames 3 to 8 at the project rate, c frames 1 to 4 at twice it.
class CurveNetAlignTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        add("a", 1., 24., { 10., 11., 12., 13. });
        add("b", 3., 24., { 20., 21., 22., 23., 24., 25. });
        add("c", 1., 48., { 0., 1., 2., 3., 4., 5., 6. });
    }

    void add(const std::string& name,
             double start,
             double rate,
             const std::vector<double>& samples)
    {
        CurveNetDescription description;
        description.name = name;
        description.startFrame = start;
        description.sampleRate = rate;
        description.fps = 24.;
        description.samples = samples;
        std::string error;
        ASSERT_TRUE(set.addCurve(std::move(description), &error)) << error;
    }

    const CurveNetSampleSet::SampledCurve* curve(const char* name) const
    {
        return set.find(name);
    }

    void expectAligned(CurveNetAlign align,
                       double start,
                       const std::vector<double>& a,
                       const std::vector<double>& b)
    {
        CurveNetAlignment aligned;
        std::string error;
        ASSERT_TRUE(alignInputs({ curve("a"), curve("b") }, align, CurveNetRateMatch::FirstInput, &aligned, &error)) << error;
        EXPECT_EQ(start, aligned.startFrame);
        EXPECT_EQ(24., aligned.sampleRate);
        EXPECT_EQ(24., aligned.fps);
        ASSERT_EQ(a.size(), aligned.sampleCount);
        ASSERT_EQ(2u, aligned.curves.size());
        EXPECT_EQ("a", aligned.curves[0].curve().name());
        EXPECT_EQ("b", aligned.curves[1].curve().name());
        for (std::size_t i = 0; i < aligned.sampleCount; ++i) {
            EXPECT_NEAR(a[i], aligned.curves[0].sample(i), 1e-12) << "a " << i;
            EXPECT_NEAR(b[i], aligned.curves[1].sample(i), 1e-12) << "b " << i;
        }
    }

    CurveNetSampleSet set;
};

std::vector<double>
ramp(double first,
     double step,
     std::size_t count)
{
    std::vector<double> values;

    for (std::size_t i = 0; i < count; ++i) {
        values.push_back(first + step * (double)i);
    }

    return values;
}

} // namespace

TEST_F(CurveNetAlignTest, ExtendToMinMax)
{
    expectAligned(CurveNetAlign::ExtendToMinMax, 1.,
                  { 10., 11., 12., 13., 13., 13., 13., 13. },
                  { 20., 20., 20., 21., 22., 23., 24., 25. });
}

TEST_F(CurveNetAlignTest, StretchToMinMax)
{
    expectAligned(CurveNetAlign::StretchToMinMax, 1., ramp(10., 3. / 7., 8), ramp(20., 5. / 7., 8));
}

TEST_F(CurveNetAlignTest, ShiftToMinimum)
{
    expectAligned(CurveNetAlign::ShiftToMinimum, 1.,
                  { 10., 11., 12., 13., 13., 13. },
                  { 20., 21., 22., 23., 24., 25. });
}

TEST_F(CurveNetAlignTest, ShiftToMaximum)
{
    expectAligned(CurveNetAlign::ShiftToMaximum, 3.,
                  { 10., 10., 10., 11., 12., 13. },
                  { 20., 21., 22., 23., 24., 25. });
}

TEST_F(CurveNetAlignTest, ShiftToFirstInterval)
{
    expectAligned(CurveNetAlign::ShiftToFirstInterval, 1.,
                  { 10., 11., 12., 13. },
                  { 20., 21., 22., 23. });
}

TEST_F(CurveNetAlignTest, TrimToFirstInterval)
{
    expectAligned(CurveNetAlign::TrimToFirstInterval, 1.,
                  { 10., 11., 12., 13. },
                  { 20., 20., 20., 21. });
}

TEST_F(CurveNetAlignTest, StretchToFirstInterval)
{
    expectAligned(CurveNetAlign::StretchToFirstInterval, 1., ramp(10., 1., 4), ramp(20., 5. / 3., 4));
}

TEST_F(CurveNetAlignTest, TrimToSmallestInterval)
{
    expectAligned(CurveNetAlign::TrimToSmallestInterval, 3., { 12., 13. }, { 20., 21. });
}

TEST_F(CurveNetAlignTest, StretchToSmallestInterval)
{
    expectAligned(CurveNetAlign::StretchToSmallestInterval, 3., { 10., 13. }, { 20., 25. });
}

TEST_F(CurveNetAlignTest, SmallestIntervalWithoutOverlapFails)
{
    add("late", 10., 24., { 1., 2. });
    CurveNetAlignment aligned;
    std::string error;
    EXPECT_FALSE(alignInputs({ curve("a"), curve("late") }, CurveNetAlign::TrimToSmallestInterval, CurveNetRateMatch::FirstInput, &aligned, &error));
    EXPECT_NE(std::string::npos, error.find("do not overlap")) << error;
}

TEST_F(CurveNetAlignTest, RateMatchMaximumResamples)
{
    CurveNetAlignment aligned;
    std::string error;
    ASSERT_TRUE(alignInputs({ curve("a"), curve("c") }, CurveNetAlign::ExtendToMinMax, CurveNetRateMatch::Maximum, &aligned, &error)) << error;
    EXPECT_EQ(48., aligned.sampleRate);
    EXPECT_EQ(1., aligned.startFrame);
    EXPECT_EQ(4., aligned.endFrame);
    ASSERT_EQ(7u, aligned.sampleCount);
    EXPECT_EQ(1.5, aligned.frame(1));
    for (std::size_t i = 0; i < aligned.sampleCount; ++i) {
        EXPECT_NEAR(10. + 0.5 * (double)i, aligned.curves[0].sample(i), 1e-12) << i;
        EXPECT_EQ((double)i, aligned.curves[1].sample(i)) << i;
    }

    const CurveNetDescription description = aligned.describeCurve(0);
    EXPECT_EQ("a", description.name);
    EXPECT_EQ(48., description.sampleRate);
    EXPECT_TRUE(description.samples.empty());

    ASSERT_TRUE(alignInputs({ curve("c"), curve("a") }, CurveNetAlign::ExtendToMinMax, CurveNetRateMatch::Minimum, &aligned, &error)) << error;
    EXPECT_EQ(24., aligned.sampleRate);
    EXPECT_EQ(4u, aligned.sampleCount);
    EXPECT_EQ(2., aligned.curves[0].sample(1));

    ASSERT_TRUE(alignInputs({ curve("c"), curve("a") }, CurveNetAlign::ExtendToMinMax, CurveNetRateMatch::FirstInput, &aligned, &error)) << error;
    EXPECT_EQ(48., aligned.sampleRate);
}

TEST_F(CurveNetAlignTest, RateMatchErrorNamesRates)
{
    CurveNetAlignment aligned;
    std::string error;
    EXPECT_FALSE(alignInputs({ curve("a"), curve("c") }, CurveNetAlign::ExtendToMinMax, CurveNetRateMatch::Error, &aligned, &error));
    EXPECT_NE(std::string::npos, error.find("\"a\" has 24")) << error;
    EXPECT_NE(std::string::npos, error.find("\"c\" has 48")) << error;

    error.clear();
    EXPECT_TRUE(alignInputs({ curve("a"), curve("b") }, CurveNetAlign::ExtendToMinMax, CurveNetRateMatch::Error, &aligned, &error)) << error;
}

TEST_F(CurveNetAlignTest, AlignAttributeChoices)
{
    const NetworkAttribute align = alignAttribute("Main");
    EXPECT_EQ("align", align.name);
    EXPECT_EQ("Align", align.label);
    const std::vector<std::string> labels = {
        "Extend To Min Max",
        "Stretch To Min Max",
        "Shift To Minimum",
        "Shift To Maximum",
        "Shift To First Interval",
        "Trim To First Interval",
        "Stretch To First Interval",
        "Trim To Smallest Interval",
        "Stretch To Smallest Interval",
    };
    ASSERT_EQ(labels.size(), align.choices.size());
    for (std::size_t i = 0; i < labels.size(); ++i) {
        EXPECT_EQ(labels[i], align.choices[i].label);
        EXPECT_EQ(CurveNetAlign(i), alignFromChoice((double)i));
    }
    EXPECT_EQ(0, align.defaultChoice);

    CurveNetAlignment aligned;
    std::string error;
    EXPECT_FALSE(alignInputs({}, CurveNetAlign::ExtendToMinMax, CurveNetRateMatch::FirstInput, &aligned, &error));
    EXPECT_FALSE(error.empty());
}
