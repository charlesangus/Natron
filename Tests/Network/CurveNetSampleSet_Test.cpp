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
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_ENTER

namespace {

CurveNetDescription
makeCurve(const std::string& name,
          const std::vector<double>& samples,
          CurveNetInterpolation interpolation,
          CurveNetExtend left = CurveNetExtend::Hold,
          CurveNetExtend right = CurveNetExtend::Hold)
{
    CurveNetDescription d;
    d.name = name;
    d.startFrame = 1.;
    d.sampleRate = 24.;
    d.fps = 24.;
    d.samples = samples;
    d.interpolation = interpolation;
    d.extendLeft = left;
    d.extendRight = right;
    d.defaultValue = -7.;

    return d;
}

std::shared_ptr<const CurveNetSampleSet>
makeSet(const CurveNetDescription& description)
{
    std::shared_ptr<CurveNetSampleSet> set(new CurveNetSampleSet);
    CurveNetDescription copy = description;
    std::string error;
    EXPECT_TRUE(set->addCurve(std::move(copy), &error)) << error;

    return set;
}

bool
sameBits(double a,
         double b)
{
    return std::memcmp(&a, &b, sizeof(double)) == 0;
}

std::vector<double>
ramp()
{
    std::vector<double> v;
    v.push_back(0.);
    v.push_back(10.);
    v.push_back(20.);
    v.push_back(15.);
    v.push_back(40.);

    return v;
}

} // namespace

TEST(CurveNetSampleSet, IntegerFramesAreExact)
{
    std::vector<double> samples;
    for (int i = 0; i < 250; ++i) {
        samples.push_back(std::sin(i * 0.37) * 1e3 + 1. / 3. * i);
    }
    const CurveNetInterpolation modes[] = { CurveNetInterpolation::Hold, CurveNetInterpolation::Linear, CurveNetInterpolation::Cubic };
    const double fpsValues[] = { 24., 23.976, 29.97, 59.94 };
    for (std::size_t m = 0; m < 3; ++m) {
        for (std::size_t f = 0; f < 4; ++f) {
            CurveNetDescription d = makeCurve("c", samples, modes[m]);
            d.sampleRate = fpsValues[f];
            d.fps = fpsValues[f];
            d.startFrame = -3.;
            std::shared_ptr<const CurveNetSampleSet> set = makeSet(d);
            const CurveNetSampleSet::SampledCurve* c = set->find("c");
            ASSERT_NE(nullptr, c);
            for (int i = 0; i < 250; ++i) {
                EXPECT_TRUE(sameBits(samples[i], c->sample(-3. + i))) << "mode " << m << " fps " << fpsValues[f] << " frame " << i;
            }
        }
    }
}

TEST(CurveNetSampleSet, SubFrameInterpolation)
{
    {
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", ramp(), CurveNetInterpolation::Hold));
        const CurveNetSampleSet::SampledCurve* c = set->find("c");
        EXPECT_EQ(0., c->sample(1.));
        EXPECT_EQ(0., c->sample(1.999));
        EXPECT_EQ(10., c->sample(2.));
        EXPECT_EQ(15., c->sample(4.75));
        EXPECT_EQ(40., c->sample(5.));
    }
    {
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", ramp(), CurveNetInterpolation::Linear));
        const CurveNetSampleSet::SampledCurve* c = set->find("c");
        EXPECT_DOUBLE_EQ(2.5, c->sample(1.25));
        EXPECT_DOUBLE_EQ(15., c->sample(2.5));
        EXPECT_DOUBLE_EQ(17.5, c->sample(3.5));
        EXPECT_DOUBLE_EQ(27.5, c->sample(4.5));
    }
    {
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", ramp(), CurveNetInterpolation::Cubic));
        const CurveNetSampleSet::SampledCurve* c = set->find("c");
        // Catmull-Rom at t = 0.5 between 10 and 20 with neighbours 0 and 15.
        EXPECT_DOUBLE_EQ(0.5 * (2. * 10. + (20. - 0.) * 0.5 + (2. * 0. - 50. + 80. - 15.) * 0.25 + (30. - 0. - 60. + 15.) * 0.125), c->sample(2.5));
        // The first segment reflects the missing neighbour: p(-1) = 2 * 0 - 10.
        EXPECT_DOUBLE_EQ(0.5 * (0. + (10. + 10.) * 0.5 + (-20. - 0. + 40. - 20.) * 0.25 + (0. + 10. - 30. + 20.) * 0.125), c->sample(1.5));
    }
    {
        std::vector<double> two;
        two.push_back(2.);
        two.push_back(6.);
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", two, CurveNetInterpolation::Cubic));
        EXPECT_DOUBLE_EQ(3., set->find("c")->sample(1.25));
    }
}

TEST(CurveNetSampleSet, ExtendModes)
{
    // Domain is frames 1..5, so L = 4 and the period is 4 frames.
    std::vector<double> v = ramp();
    {
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", v, CurveNetInterpolation::Linear, CurveNetExtend::Hold, CurveNetExtend::Hold));
        EXPECT_EQ(0., set->find("c")->sample(-100.));
        EXPECT_EQ(40., set->find("c")->sample(100.));
    }
    {
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", v, CurveNetInterpolation::Linear, CurveNetExtend::DefaultValue, CurveNetExtend::DefaultValue));
        EXPECT_EQ(-7., set->find("c")->sample(0.999));
        EXPECT_EQ(-7., set->find("c")->sample(5.001));
        EXPECT_EQ(0., set->find("c")->sample(1.));
        EXPECT_EQ(40., set->find("c")->sample(5.));
    }
    {
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", v, CurveNetInterpolation::Linear, CurveNetExtend::Cycle, CurveNetExtend::Cycle));
        const CurveNetSampleSet::SampledCurve* c = set->find("c");
        EXPECT_EQ(40., c->sample(5.));
        // The end sample is not repeated: one period past the start is the first sample.
        EXPECT_EQ(0., c->sample(9.));
        EXPECT_EQ(10., c->sample(10.));
        EXPECT_DOUBLE_EQ(5., c->sample(9.5));
        EXPECT_EQ(0., c->sample(-3.));
        EXPECT_EQ(10., c->sample(-2.));
        EXPECT_DOUBLE_EQ(40. - 25. * 0.5, c->sample(0.5));
        EXPECT_EQ(15., c->sample(0.));
    }
    {
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", v, CurveNetInterpolation::Linear, CurveNetExtend::Mirror, CurveNetExtend::Mirror));
        const CurveNetSampleSet::SampledCurve* c = set->find("c");
        EXPECT_EQ(40., c->sample(5.));
        EXPECT_EQ(15., c->sample(6.));
        EXPECT_EQ(c->sample(4.), c->sample(6.));
        EXPECT_EQ(0., c->sample(9.));
        EXPECT_EQ(10., c->sample(10.));
        EXPECT_EQ(10., c->sample(0.));
        EXPECT_EQ(20., c->sample(-1.));
        EXPECT_EQ(40., c->sample(-3.));
    }
    {
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", v, CurveNetInterpolation::Linear, CurveNetExtend::Slope, CurveNetExtend::Slope));
        const CurveNetSampleSet::SampledCurve* c = set->find("c");
        // Right slope 25 per frame, left slope 10 per frame.
        EXPECT_DOUBLE_EQ(40. + 25. * 2., c->sample(7.));
        EXPECT_DOUBLE_EQ(-20., c->sample(-1.));
    }
    {
        // Left and right are independent.
        std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", v, CurveNetInterpolation::Linear, CurveNetExtend::DefaultValue, CurveNetExtend::Slope));
        EXPECT_EQ(-7., set->find("c")->sample(-10.));
        EXPECT_DOUBLE_EQ(65., set->find("c")->sample(6.));
    }
}

TEST(CurveNetSampleSet, RateDiffersFromFps)
{
    const std::size_t count = 48000 * 4;
    std::vector<double> samples(count);
    for (std::size_t i = 0; i < count; ++i) {
        samples[i] = std::sin(static_cast<double>(i) * 0.001) + static_cast<double>(i % 7);
    }
    CurveNetDescription d = makeCurve("audio", samples, CurveNetInterpolation::Linear);
    d.sampleRate = 48000.;
    d.fps = 24.;
    d.startFrame = 1.;
    std::shared_ptr<const CurveNetSampleSet> set = makeSet(d);
    const CurveNetSampleSet::SampledCurve* c = set->find("audio");
    ASSERT_NE(nullptr, c);

    EXPECT_EQ(2000., c->indexAtFrame(2.));
    EXPECT_TRUE(sameBits(samples[2000], c->sample(2.)));
    EXPECT_TRUE(sameBits(samples[2000 * 50], c->sample(51.)));
    EXPECT_DOUBLE_EQ(1. + (count - 1) / 2000., c->endFrame());
    EXPECT_NEAR(0.5 * (samples[0] + samples[1]), c->sample(1. + 0.5 / 2000.), 1e-9);

    // The summaries keep min/max independent of the range length.
    double lo = 0.;
    double hi = 0.;
    ASSERT_TRUE(c->minMax(0, count, &lo, &hi));
    double expectLo = samples[0];
    double expectHi = samples[0];
    for (std::size_t i = 0; i < count; ++i) {
        expectLo = std::min(expectLo, samples[i]);
        expectHi = std::max(expectHi, samples[i]);
    }
    EXPECT_EQ(expectLo, lo);
    EXPECT_EQ(expectHi, hi);
    EXPECT_LT(c->byteSize(), count * sizeof(double) * 1.2);
}

TEST(CurveNetSampleSet, MinMaxMatchesBruteForce)
{
    std::vector<double> samples(100003);
    std::uint64_t state = 12345;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        samples[i] = static_cast<double>(static_cast<std::int64_t>(state >> 11) % 100000) - 50000.;
    }
    std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", samples, CurveNetInterpolation::Linear));
    const CurveNetSampleSet::SampledCurve* c = set->find("c");
    for (int trial = 0; trial < 2000; ++trial) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        std::size_t first = (state >> 20) % (samples.size() + 5);
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        std::size_t last = first + ((state >> 20) % ((trial % 3 == 0) ? 40 : 100000));
        double lo = 0.;
        double hi = 0.;
        const bool got = c->minMax(first, last, &lo, &hi);
        const std::size_t clamped = std::min(last, samples.size());
        if (first >= clamped) {
            EXPECT_FALSE(got);
            continue;
        }
        ASSERT_TRUE(got);
        double expectLo = samples[first];
        double expectHi = samples[first];
        for (std::size_t i = first; i < clamped; ++i) {
            expectLo = std::min(expectLo, samples[i]);
            expectHi = std::max(expectHi, samples[i]);
        }
        EXPECT_EQ(expectLo, lo) << first << " " << last;
        EXPECT_EQ(expectHi, hi) << first << " " << last;
    }
    double lo = 99.;
    double hi = 99.;
    EXPECT_FALSE(c->minMax(10, 10, &lo, &hi));
    EXPECT_EQ(99., lo);
    EXPECT_EQ(99., hi);
}

TEST(CurveNetSampleSet, DuplicateNameRefused)
{
    CurveNetSampleSet set;
    std::string error;
    EXPECT_TRUE(set.addCurve(makeCurve("tx", ramp(), CurveNetInterpolation::Linear), &error));
    EXPECT_FALSE(set.addCurve(makeCurve("tx", ramp(), CurveNetInterpolation::Linear), &error));
    EXPECT_NE(std::string::npos, error.find("tx"));
    EXPECT_FALSE(set.addCurve(makeCurve("", ramp(), CurveNetInterpolation::Linear), NULL));
    EXPECT_EQ(1u, set.curveCount());
    EXPECT_TRUE(set.addCurve(makeCurve("ty", ramp(), CurveNetInterpolation::Linear), &error));
    EXPECT_EQ(2u, set.curveCount());
    EXPECT_EQ("ty", set.curve(1).name());
    EXPECT_EQ(NULL, set.find("tz"));
    double value = 123.;
    EXPECT_FALSE(set.sample("tz", 1., &value));
    EXPECT_EQ(123., value);
    EXPECT_TRUE(set.sample("ty", 2., &value));
    EXPECT_EQ(10., value);
}

TEST(CurveNetSampleSet, InvalidDescriptionsRefused)
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    CurveNetSampleSet set;
    std::string error;
    CurveNetDescription d = makeCurve("c", ramp(), CurveNetInterpolation::Linear);
    d.samples[3] = nan;
    EXPECT_FALSE(set.addCurve(std::move(d), &error));
    EXPECT_NE(std::string::npos, error.find("index 3"));
    d = makeCurve("c", ramp(), CurveNetInterpolation::Linear);
    d.sampleRate = 0.;
    EXPECT_FALSE(set.addCurve(std::move(d), &error));
    d = makeCurve("c", ramp(), CurveNetInterpolation::Linear);
    d.fps = -1.;
    EXPECT_FALSE(set.addCurve(std::move(d), &error));
    d = makeCurve("c", ramp(), CurveNetInterpolation::Linear);
    d.startFrame = inf;
    EXPECT_FALSE(set.addCurve(std::move(d), &error));
    d = makeCurve("c", ramp(), CurveNetInterpolation::Linear);
    d.defaultValue = nan;
    EXPECT_FALSE(set.addCurve(std::move(d), &error));
    EXPECT_EQ(0u, set.curveCount());
}

TEST(CurveNetSampleSet, EmptyAndSingleSample)
{
    const CurveNetExtend modes[] = { CurveNetExtend::Hold, CurveNetExtend::DefaultValue, CurveNetExtend::Cycle, CurveNetExtend::Mirror, CurveNetExtend::Slope };
    for (std::size_t m = 0; m < 5; ++m) {
        std::vector<double> none;
        std::shared_ptr<const CurveNetSampleSet> empty = makeSet(makeCurve("e", none, CurveNetInterpolation::Cubic, modes[m], modes[m]));
        const CurveNetSampleSet::SampledCurve* e = empty->find("e");
        EXPECT_EQ(-7., e->sample(1.));
        EXPECT_EQ(-7., e->sample(-50.));
        EXPECT_EQ(-7., e->sample(50.));
        double lo = 0.;
        double hi = 0.;
        EXPECT_FALSE(e->minMax(0, 10, &lo, &hi));
        EXPECT_EQ(1., e->endFrame());

        std::vector<double> one(1, 3.5);
        std::shared_ptr<const CurveNetSampleSet> single = makeSet(makeCurve("s", one, CurveNetInterpolation::Cubic, modes[m], modes[m]));
        const CurveNetSampleSet::SampledCurve* s = single->find("s");
        EXPECT_EQ(3.5, s->sample(1.));
        const double expectOutside = (modes[m] == CurveNetExtend::DefaultValue) ? -7. : 3.5;
        EXPECT_EQ(expectOutside, s->sample(-50.));
        EXPECT_EQ(expectOutside, s->sample(50.));
        EXPECT_EQ(expectOutside, s->sample(1.5));
        ASSERT_TRUE(s->minMax(0, 1, &lo, &hi));
        EXPECT_EQ(3.5, lo);
        EXPECT_EQ(3.5, hi);
    }
}

TEST(CurveNetSampleSet, NonFiniteFrameReturnsDefault)
{
    std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", ramp(), CurveNetInterpolation::Linear, CurveNetExtend::Slope, CurveNetExtend::Slope));
    const CurveNetSampleSet::SampledCurve* c = set->find("c");
    EXPECT_EQ(-7., c->sample(std::numeric_limits<double>::quiet_NaN()));
    EXPECT_EQ(-7., c->sample(std::numeric_limits<double>::infinity()));
    EXPECT_EQ(-7., c->sample(-std::numeric_limits<double>::infinity()));
    EXPECT_TRUE(std::isfinite(c->sample(1e308)));
    EXPECT_TRUE(std::isfinite(c->sample(-1e308)));
    EXPECT_EQ(std::numeric_limits<double>::max(), c->sample(1e308));
}

TEST(CurveNetSampleSet, ConcurrentReadsAgree)
{
    std::vector<double> samples(5000);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] = std::cos(static_cast<double>(i));
    }
    CurveNetDescription d = makeCurve("c", samples, CurveNetInterpolation::Cubic, CurveNetExtend::Mirror, CurveNetExtend::Cycle);
    std::shared_ptr<const CurveNetSampleSet> set = makeSet(d);
    const CurveNetSampleSet::SampledCurve* c = set->find("c");
    std::vector<double> expected;
    for (int i = -20; i < 10000; ++i) {
        expected.push_back(c->sample(i * 0.7));
    }
    std::vector<int> bad(4, 0);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.push_back(std::thread([&, t]() {
            for (int i = -20; i < 10000; ++i) {
                double lo = 0.;
                double hi = 0.;
                c->minMax(0, 5000, &lo, &hi);
                if (!sameBits(expected[i + 20], c->sample(i * 0.7))) {
                    ++bad[t];
                }
            }
        }));
    }
    for (std::size_t t = 0; t < threads.size(); ++t) {
        threads[t].join();
    }
    for (int t = 0; t < 4; ++t) {
        EXPECT_EQ(0, bad[t]);
    }
}

TEST(CurveNetSampleSet, IsConstantOnlyWhenEveryFrameReadsTheSame)
{
    const std::vector<double> flat(100, 4.);
    const CurveNetInterpolation modes[] = { CurveNetInterpolation::Hold, CurveNetInterpolation::Linear, CurveNetInterpolation::Cubic };
    const CurveNetExtend extends[] = { CurveNetExtend::Hold, CurveNetExtend::Slope, CurveNetExtend::Cycle, CurveNetExtend::Mirror };
    for (CurveNetInterpolation mode : modes) {
        for (CurveNetExtend extend : extends) {
            std::shared_ptr<const CurveNetSampleSet> set = makeSet(makeCurve("c", flat, mode, extend, extend));
            ASSERT_EQ(1u, set->curveCount());
            EXPECT_TRUE(set->curve(0).isConstant());
        }
    }

    std::shared_ptr<const CurveNetSampleSet> varying = makeSet(makeCurve("c", ramp(), CurveNetInterpolation::Linear));
    EXPECT_FALSE(varying->curve(0).isConstant());

    std::vector<double> lastDiffers = flat;
    lastDiffers.back() = 4.5;
    std::shared_ptr<const CurveNetSampleSet> late = makeSet(makeCurve("c", lastDiffers, CurveNetInterpolation::Hold));
    EXPECT_FALSE(late->curve(0).isConstant());

    // The default value, -7, shows outside the samples.
    std::shared_ptr<const CurveNetSampleSet> defaulted = makeSet(makeCurve("c", flat, CurveNetInterpolation::Linear, CurveNetExtend::Hold, CurveNetExtend::DefaultValue));
    EXPECT_FALSE(defaulted->curve(0).isConstant());
    CurveNetDescription matching = makeCurve("c", flat, CurveNetInterpolation::Linear, CurveNetExtend::DefaultValue, CurveNetExtend::DefaultValue);
    matching.defaultValue = 4.;
    EXPECT_TRUE(makeSet(matching)->curve(0).isConstant());

    std::shared_ptr<const CurveNetSampleSet> empty = makeSet(makeCurve("c", std::vector<double>(), CurveNetInterpolation::Linear));
    EXPECT_TRUE(empty->curve(0).isConstant());
}

NATRON_NAMESPACE_EXIT
