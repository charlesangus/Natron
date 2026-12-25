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
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QThread>
#include <QThreadPool>

#include <gtest/gtest.h>

#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_USING

namespace {

// The global pool with this many threads, until the end of the scope.
class OperatorPoolThreads {
public:
    explicit OperatorPoolThreads(int count)
        : _previous(QThreadPool::globalInstance()->maxThreadCount())
    {
        QThreadPool::globalInstance()->waitForDone();
        QThreadPool::globalInstance()->setMaxThreadCount(count);
    }

    ~OperatorPoolThreads()
    {
        QThreadPool::globalInstance()->setMaxThreadCount(_previous);
    }

private:
    const int _previous;
};

CurveNetDescription
unevenCurve(const std::string& name,
            std::size_t sampleCount,
            double seed)
{
    CurveNetDescription description;

    description.name = name;
    description.startFrame = 3.5 + seed;
    description.sampleRate = 48.;
    description.fps = 24.;
    description.interpolation = CurveNetInterpolation::Cubic;
    description.extendLeft = CurveNetExtend::Mirror;
    description.extendRight = CurveNetExtend::Slope;
    description.defaultValue = 0.25 + seed;
    for (std::size_t i = 0; i < sampleCount; ++i) {
        description.samples.push_back(std::sin(0.37 * seed + 0.011 * static_cast<double>(i)) * std::exp(-1e-5 * static_cast<double>(i)));
    }

    return description;
}

CurveNetSampleSetConstPtr
setOf(std::vector<CurveNetDescription> curves)
{
    std::shared_ptr<CurveNetSampleSet> set = std::make_shared<CurveNetSampleSet>();

    for (CurveNetDescription& curve : curves) {
        std::string error;
        EXPECT_TRUE(set->addCurve(std::move(curve), &error)) << error;
    }

    return set;
}

void
expectSameCurve(const CurveNetSampleSet::SampledCurve& expected,
                const CurveNetSampleSet::SampledCurve& actual)
{
    EXPECT_EQ(expected.name(), actual.name());
    EXPECT_EQ(expected.startFrame(), actual.startFrame()) << actual.name();
    EXPECT_EQ(expected.sampleRate(), actual.sampleRate()) << actual.name();
    EXPECT_EQ(expected.fps(), actual.fps()) << actual.name();
    EXPECT_EQ(expected.interpolation(), actual.interpolation()) << actual.name();
    EXPECT_EQ(expected.extendLeft(), actual.extendLeft()) << actual.name();
    EXPECT_EQ(expected.extendRight(), actual.extendRight()) << actual.name();
    EXPECT_EQ(expected.defaultValue(), actual.defaultValue()) << actual.name();
    EXPECT_EQ(expected.samples(), actual.samples()) << actual.name();
}

// Each sample depends on the one before, so a change of order or of rounding shows.
bool
runningSum(const CurveNetCookContext& context,
           const CurveNetSampleSet::SampledCurve& in,
           CurveNetDescription* out)
{
    double sum = 0.;

    for (std::size_t i = 0; i < in.sampleCount(); ++i) {
        if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
            return false;
        }
        sum = sum * 0.999 + in.samples()[i];
        out->samples[i] = sum;
    }

    return true;
}

} // namespace

TEST(CurveNetOperator, ScopeLeavesOthersBitIdentical)
{
    const CurveNetSampleSetConstPtr input = setOf({ unevenCurve("tx", 300, 1.), unevenCurve("rz", 200, 2.), unevenCurve("ty", 100, 3.), unevenCurve("other", 50, 4.) });
    const CurveNetCookContext context((CurveNetCookSettings()), { input });
    std::atomic<int> calls(0);
    const CurveNetOperator::CurveFunction twice = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* out, std::string*) {
        ++calls;
        for (std::size_t i = 0; i < in.sampleCount(); ++i) {
            out->samples[i] = 2. * in.samples()[i];
        }

        return true;
    };
    CurveNetSampleSet out;
    std::string error;

    ASSERT_TRUE(CurveNetOperator::cookScopedCurves(context, input, "t?", twice, &out, &error)) << error;
    EXPECT_EQ(2, calls.load());
    ASSERT_EQ(4u, out.curveCount());
    for (std::size_t c = 0; c < 4; ++c) {
        EXPECT_EQ(input->curve(c).name(), out.curve(c).name());
    }
    expectSameCurve(input->curve(1), out.curve(1));
    expectSameCurve(input->curve(3), out.curve(3));
    for (std::size_t c : { std::size_t(0), std::size_t(2) }) {
        const CurveNetSampleSet::SampledCurve& in = input->curve(c);
        const CurveNetSampleSet::SampledCurve& changed = out.curve(c);
        EXPECT_EQ(in.startFrame(), changed.startFrame());
        EXPECT_EQ(in.sampleRate(), changed.sampleRate());
        EXPECT_EQ(in.interpolation(), changed.interpolation());
        EXPECT_EQ(in.extendLeft(), changed.extendLeft());
        EXPECT_EQ(in.extendRight(), changed.extendRight());
        EXPECT_EQ(in.defaultValue(), changed.defaultValue());
        ASSERT_EQ(in.sampleCount(), changed.sampleCount());
        for (std::size_t i = 0; i < in.sampleCount(); ++i) {
            EXPECT_EQ(2. * in.samples()[i], changed.samples()[i]) << in.name() << " " << i;
        }
    }

    // The Curve page's settings reach the scoped curves only.
    CurveNetCookSettings settings;
    settings.interpolationFromInput = false;
    settings.interpolation = CurveNetInterpolation::Hold;
    settings.extendRightFromInput = false;
    settings.extendRight = CurveNetExtend::Cycle;
    CurveNetSampleSet overridden;
    ASSERT_TRUE(CurveNetOperator::cookScopedCurves(CurveNetCookContext(settings, { input }), input, "tx", twice, &overridden, &error)) << error;
    EXPECT_EQ(CurveNetInterpolation::Hold, overridden.curve(0).interpolation());
    EXPECT_EQ(CurveNetExtend::Cycle, overridden.curve(0).extendRight());
    EXPECT_EQ(CurveNetExtend::Mirror, overridden.curve(0).extendLeft());
    EXPECT_EQ(input->curve(0).defaultValue(), overridden.curve(0).defaultValue());
    for (std::size_t c = 1; c < 4; ++c) {
        expectSameCurve(input->curve(c), overridden.curve(c));
    }
}

TEST(CurveNetOperator, ThreadCountIndependent)
{
    std::vector<CurveNetDescription> curves;
    for (int c = 0; c < 17; ++c) {
        curves.push_back(unevenCurve("c" + std::to_string(c), 3000 + 97 * c, c));
    }
    const CurveNetSampleSetConstPtr input = setOf(std::move(curves));
    const CurveNetCookContext context((CurveNetCookSettings()), { input });
    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* out, std::string*) {
        return runningSum(context, in, out);
    };
    CurveNetSampleSet one;
    CurveNetSampleSet all;
    std::string error;
    {
        const OperatorPoolThreads threads(1);
        ASSERT_TRUE(CurveNetOperator::cookScopedCurves(context, input, "c1*", fn, &one, &error)) << error;
    }
    {
        const OperatorPoolThreads threads(std::max(2, QThread::idealThreadCount()));
        ASSERT_TRUE(CurveNetOperator::cookScopedCurves(context, input, "c1*", fn, &all, &error)) << error;
    }

    ASSERT_EQ(17u, one.curveCount());
    ASSERT_EQ(one.curveCount(), all.curveCount());
    for (std::size_t c = 0; c < one.curveCount(); ++c) {
        expectSameCurve(one.curve(c), all.curve(c));
    }
    EXPECT_NE(input->curve(1).samples(), one.curve(1).samples());
    EXPECT_EQ(input->curve(2).samples(), one.curve(2).samples());
}

TEST(CurveNetOperator, UnitsConvertSecondsFramesSamples)
{
    CurveNetDescription description;
    description.name = "c";
    description.sampleRate = 48.;
    description.fps = 24.;
    description.samples = { 0., 1. };
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(set.addCurve(std::move(description), &error)) << error;
    const CurveNetSampleSet::SampledCurve& curve = set.curve(0);

    EXPECT_EQ(48., CurveNetOperator::toSamples(1., CurveNetUnits::Seconds, curve));
    EXPECT_EQ(2., CurveNetOperator::toSamples(1., CurveNetUnits::Frames, curve));
    EXPECT_EQ(3., CurveNetOperator::toSamples(3., CurveNetUnits::Samples, curve));
    EXPECT_EQ(12., CurveNetOperator::toFrames(0.5, CurveNetUnits::Seconds, curve));
    EXPECT_EQ(5., CurveNetOperator::toFrames(5., CurveNetUnits::Frames, curve));
    EXPECT_EQ(1., CurveNetOperator::toFrames(2., CurveNetUnits::Samples, curve));
    EXPECT_EQ(24., CurveNetOperator::toSamples(1., CurveNetUnits::Seconds, 24., 30.));
    EXPECT_EQ(30., CurveNetOperator::toFrames(1., CurveNetUnits::Seconds, 24., 30.));

    EXPECT_EQ(CurveNetUnits::Seconds, CurveNetOperator::unitsFromChoice(0.));
    EXPECT_EQ(CurveNetUnits::Samples, CurveNetOperator::unitsFromChoice(7.));
    EXPECT_EQ(CurveNetRateMatch::Error, CurveNetOperator::rateMatchFromChoice(3.));

    const NetworkAttribute units = CurveNetOperator::unitsAttribute("Main");
    EXPECT_EQ("Units", units.label);
    ASSERT_EQ(3u, units.choices.size());
    EXPECT_EQ("Seconds", units.choices[0].label);
    EXPECT_EQ("Frames", units.choices[1].label);
    EXPECT_EQ("Samples", units.choices[2].label);
    EXPECT_EQ(0, units.defaultChoice);
}

TEST(CurveNetOperator, CancelStopsWithinInterval)
{
    std::vector<CurveNetDescription> curves;
    for (int c = 0; c < 16; ++c) {
        curves.push_back(unevenCurve("c" + std::to_string(c), 200000, c));
    }
    const CurveNetSampleSetConstPtr input = setOf(std::move(curves));
    const std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    const CurveNetCookContext context(CurveNetCookSettings(), { input }, cancelled);
    const std::size_t cancelAt = 3 * kCurveNetCookCancelInterval + 100;
    std::atomic<std::size_t> mostAfterCancel(0);

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* out, std::string*) {
        std::size_t afterCancel = 0;
        bool finished = true;
        for (std::size_t i = 0; i < in.sampleCount(); ++i) {
            if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                finished = false;
                break;
            }
            if ((in.name() == "c0") && (i == cancelAt)) {
                cancelled->store(true);
            }
            if (cancelled->load()) {
                ++afterCancel;
            }
            out->samples[i] = static_cast<double>(i);
        }
        std::size_t most = mostAfterCancel;
        while ((afterCancel > most) && !mostAfterCancel.compare_exchange_weak(most, afterCancel)) {
        }

        return finished;
    };
    CurveNetSampleSet out;
    std::string error;

    EXPECT_FALSE(CurveNetOperator::cookScopedCurves(context, input, "*", fn, &out, &error));
    EXPECT_EQ(0u, out.curveCount());
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_LE(mostAfterCancel.load(), (std::size_t)kCurveNetCookCancelInterval);

    // Copying the unscoped curves stops too.
    std::atomic<int> calls(0);
    const CurveNetOperator::CurveFunction counted = [&](const CurveNetSampleSet::SampledCurve&, CurveNetDescription*, std::string*) {
        ++calls;

        return true;
    };
    CurveNetSampleSet copied;
    EXPECT_FALSE(CurveNetOperator::cookScopedCurves(context, input, "none", counted, &copied, &error));
    EXPECT_EQ(0u, copied.curveCount());
    EXPECT_EQ(0, calls.load());
}

TEST(CurveNetOperator, EmptyInputGivesEmptySet)
{
    std::atomic<int> calls(0);
    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve&, CurveNetDescription*, std::string*) {
        ++calls;

        return true;
    };
    std::string error;
    {
        CurveNetSampleSet out;
        ASSERT_TRUE(CurveNetOperator::cookScopedCurves(CurveNetCookContext(CurveNetCookSettings()), CurveNetSampleSetConstPtr(), "*", fn, &out, &error)) << error;
        EXPECT_EQ(0u, out.curveCount());
    }
    {
        const CurveNetSampleSetConstPtr empty = std::make_shared<const CurveNetSampleSet>();
        CurveNetSampleSet out;
        ASSERT_TRUE(CurveNetOperator::cookScopedCurves(CurveNetCookContext(CurveNetCookSettings(), { empty }), empty, "*", fn, &out, &error)) << error;
        EXPECT_EQ(0u, out.curveCount());
    }
    EXPECT_EQ(0, calls.load());
}

TEST(CurveNetOperator, InputAttributesShowTheFirstOnes)
{
    NetworkNodeLayout layout;
    CurveNetOperator::addInputAttributes(&layout, "Main", 8, 3);

    ASSERT_EQ(8u, layout.attributes.size());
    EXPECT_EQ(std::vector<std::string>({ "in", "in1", "in2" }), layout.defaultPorts);
    for (std::size_t i = 0; i < layout.attributes.size(); ++i) {
        const NetworkAttribute& attribute = layout.attributes[i];
        EXPECT_EQ((i == 0) ? std::string("in") : "in" + std::to_string(i), attribute.name);
        EXPECT_EQ(NetworkKnobKind::None, attribute.knob);
        EXPECT_TRUE(NetworkNode::canShowPort(attribute)) << attribute.name;
        EXPECT_EQ(i != 0, NetworkNode::canHidePort(attribute)) << attribute.name;
    }

    const NetworkAttribute scope = CurveNetOperator::scopeAttribute("Main");
    EXPECT_EQ("scope", scope.name);
    EXPECT_EQ("Scope", scope.label);
    EXPECT_EQ("*", scope.defaultText);
    const NetworkAttribute rateMatch = CurveNetOperator::rateMatchAttribute("Main");
    EXPECT_EQ("Rate Match", rateMatch.label);
    ASSERT_EQ(4u, rateMatch.choices.size());
    EXPECT_EQ("First Input", rateMatch.choices[0].label);
    EXPECT_EQ(0, rateMatch.defaultChoice);
}
