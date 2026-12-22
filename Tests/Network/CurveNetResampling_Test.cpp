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
#include <cstddef>
#include <functional>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetResampling.h"

using NATRON_NAMESPACE::CurveNetResampleMethod;

namespace {
std::vector<double>
resampled(const std::vector<double>& x,
          std::size_t count,
          CurveNetResampleMethod method,
          double cycleLength = 0.)
{
    std::vector<double> y;
    EXPECT_TRUE(NATRON_NAMESPACE::CurveNetResampling::resample(x, count, method, cycleLength, std::function<bool()>(), &y));
    EXPECT_EQ(count, y.size());

    return y;
}

double
sum(const std::vector<double>& values)
{
    double total = 0.;
    for (double v : values) {
        total += v;
    }

    return total;
}
} // namespace

TEST(CurveNetResampling, ConstantAreaPreservesSum)
{
    const std::vector<double> x({ 1., 4., 2., 8., 5., 7., 0., 3., 6., 9. });
    const double total = sum(x);
    const std::size_t counts[] = { 1, 3, 7, 9, 11, 13, 25, 1000 };
    for (std::size_t count : counts) {
        EXPECT_NEAR(total, sum(resampled(x, count, CurveNetResampleMethod::ConstantArea)), 1e-12 * total) << count;
    }

    // Twice the samples share each old one equally.
    const std::vector<double> doubled = resampled(x, 20, CurveNetResampleMethod::ConstantArea);
    for (std::size_t k = 0; k < doubled.size(); ++k) {
        EXPECT_EQ(0.5 * x[k / 2], doubled[k]) << k;
    }

    // Half the samples each sum two old ones.
    const std::vector<double> halved = resampled(x, 5, CurveNetResampleMethod::ConstantArea);
    for (std::size_t k = 0; k < halved.size(); ++k) {
        EXPECT_EQ(x[2 * k] + x[2 * k + 1], halved[k]) << k;
    }
}

TEST(CurveNetResampling, PulsePreserveKeepsPeaks)
{
    std::vector<double> x(20, 0.);
    x[5] = 3.;
    x[12] = -2.;

    // 39 samples put old sample i on new sample 2i.
    const std::vector<double> longer = resampled(x, 39, CurveNetResampleMethod::PulsePreserve);
    for (std::size_t k = 0; k < longer.size(); ++k) {
        const double expected = (k == 10) ? 3. : (k == 24) ? -2.
                                                           : 0.;
        EXPECT_EQ(expected, longer[k]) << k;
    }

    // Shorter, each pulse lands on its nearest new sample, 5 * 9 / 19 and 12 * 9 / 19 rounded.
    const std::vector<double> shorter = resampled(x, 10, CurveNetResampleMethod::PulsePreserve);
    for (std::size_t k = 0; k < shorter.size(); ++k) {
        const double expected = (k == 2) ? 3. : (k == 6) ? -2.
                                                         : 0.;
        EXPECT_EQ(expected, shorter[k]) << k;
    }

    // Linear lowers the same pulses.
    const std::vector<double> linear = resampled(x, 10, CurveNetResampleMethod::Linear);
    EXPECT_LT(*std::max_element(linear.begin(), linear.end()), 3.);
    EXPECT_GT(*std::min_element(linear.begin(), linear.end()), -2.);

    // A run of values other than 0 is not a pulse.
    const std::vector<double> step({ 0., 0., 4., 4., 0., 0. });
    EXPECT_EQ(resampled(step, 11, CurveNetResampleMethod::Linear), resampled(step, 11, CurveNetResampleMethod::PulsePreserve));
}

TEST(CurveNetResampling, PointMethodsKeepEnds)
{
    const std::vector<double> x({ 0.1, -0.3, 7e-12, 5., 2. });
    const CurveNetResampleMethod methods[] = {
        CurveNetResampleMethod::NoInterpolation,
        CurveNetResampleMethod::Linear,
        CurveNetResampleMethod::Cubic,
        CurveNetResampleMethod::PulsePreserve,
    };
    const std::size_t counts[] = { 6, 9, 17 };
    for (CurveNetResampleMethod method : methods) {
        for (std::size_t count : counts) {
            const std::vector<double> y = resampled(x, count, method);
            EXPECT_EQ(x.front(), y.front()) << (int)method << " " << count;
            EXPECT_EQ(x.back(), y.back()) << (int)method << " " << count;
        }
        EXPECT_EQ(x, resampled(x, x.size(), method)) << (int)method;
    }

    // Every other new sample of 9 sits on an old one; between them No Interpolation takes the
    // nearer, rounding halves up, and Cubic passes through a straight line unchanged.
    const std::vector<double> nearest = resampled(x, 9, CurveNetResampleMethod::NoInterpolation);
    EXPECT_EQ(std::vector<double>({ 0.1, -0.3, -0.3, 7e-12, 7e-12, 5., 5., 2., 2. }), nearest);
    const std::vector<double> line({ 1., 3., 5., 7. });
    const std::vector<double> cubic = resampled(line, 7, CurveNetResampleMethod::Cubic);
    for (std::size_t k = 0; k < cubic.size(); ++k) {
        EXPECT_DOUBLE_EQ(1. + 1. * (double)k, cubic[k]) << k;
    }
}

TEST(CurveNetResampling, EmptyAndCancelled)
{
    std::vector<double> y({ 1. });
    EXPECT_TRUE(NATRON_NAMESPACE::CurveNetResampling::resample(std::vector<double>(), 5, CurveNetResampleMethod::Linear, 0.,
                                                               std::function<bool()>(), &y));
    EXPECT_TRUE(y.empty());

    const std::vector<double> x(4 * kCurveNetCookCancelInterval, 1.);
    const std::function<bool()> cancelled = []() { return true; };
    EXPECT_FALSE(NATRON_NAMESPACE::CurveNetResampling::resample(x, 3 * kCurveNetCookCancelInterval, CurveNetResampleMethod::Linear, 0.,
                                                                cancelled, &y));
}
