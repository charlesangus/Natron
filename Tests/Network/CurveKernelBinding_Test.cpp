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
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "CurveNetOperatorTestFixture.h"

#include "Engine/Kernel/KernelRunner.h"
#include "Engine/Kernel/KernelTypes.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelBinding.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelCook.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetLimit.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/ViewIdx.h"

using CurveNetOperatorTest::makeCurve;
using CurveNetOperatorTest::makeSet;
using NATRON_NAMESPACE::CurveKernelCook;
using NATRON_NAMESPACE::CurveKernelItem;
using NATRON_NAMESPACE::CurveKernelParameter;
using NATRON_NAMESPACE::CurveKernelParameters;
using NATRON_NAMESPACE::CurveKernelRunOptions;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetDescription;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetSampleSetConstPtr;
using NATRON_NAMESPACE::KernelProgram;
using NATRON_NAMESPACE::KernelRunResult;
using NATRON_NAMESPACE::KernelRunStatus;
using NATRON_NAMESPACE::KnobDouble;

namespace {
// Compiles source against parameters, failing the test when it does not compile.
std::shared_ptr<const CurveKernelCook::Compiled>
compileOk(const CurveKernelCook& cook,
          const std::string& source,
          const CurveKernelParameters& parameters = CurveKernelParameters())
{
    std::shared_ptr<const CurveKernelCook::Compiled> compiled = cook.compile(nullptr, source, parameters);
    EXPECT_TRUE(compiled->program != nullptr) << CurveKernelCook::compileErrorText(compiled->error);

    return compiled;
}

// Runs source over every curve of input, input 1 being second.
bool
runKernel(const std::string& source,
          const CurveNetSampleSetConstPtr& input,
          const CurveNetSampleSetConstPtr& second,
          const CurveKernelParameters& parameters,
          CurveNetSampleSet* out,
          std::string* error)
{
    CurveKernelCook cook;
    const std::shared_ptr<const CurveKernelCook::Compiled> compiled = compileOk(cook, source, parameters);
    if (!compiled->program) {
        return false;
    }
    const KernelProgram* program = compiled->program.get();
    const CurveNetCookContext context(CurveNetCookSettings(), { input, second });

    return CurveKernelCook::cook(context, input, second, "*", [program](std::size_t) { return program; }, parameters, out, error);
}

void
runOk(const std::string& source,
      const CurveNetSampleSetConstPtr& input,
      CurveNetSampleSet* out,
      const CurveNetSampleSetConstPtr& second = CurveNetSampleSetConstPtr(),
      const CurveKernelParameters& parameters = CurveKernelParameters())
{
    std::string error;
    const bool ran = runKernel(source, input, second, parameters, out, &error);
    EXPECT_TRUE(ran) << error;
}

// The compile error of source, which must not compile.
std::string
compileError(const std::string& source,
             const CurveKernelParameters& parameters = CurveKernelParameters())
{
    CurveKernelCook cook;
    const std::shared_ptr<const CurveKernelCook::Compiled> compiled = cook.compile(nullptr, source, parameters);
    EXPECT_TRUE(compiled->program == nullptr) << source;
    EXPECT_GT(compiled->error.line, 0) << source;

    return compiled->error.message;
}

// The samples of each curve after running program over all of input on threads threads.
std::vector<std::vector<double>>
runOnThreads(const KernelProgram& program,
             const CurveNetSampleSet& input,
             int threads)
{
    std::vector<CurveNetDescription> descriptions;
    for (std::size_t c = 0; c < input.curveCount(); ++c) {
        descriptions.push_back(NATRON_NAMESPACE::CurveNetOperator::describe(input.curve(c)));
    }
    std::vector<CurveKernelItem> items;
    for (std::size_t c = 0; c < descriptions.size(); ++c) {
        items.push_back(CurveKernelItem { c, &descriptions[c] });
    }
    CurveKernelRunOptions options;
    options.threads = threads;
    const KernelRunResult result = NATRON_NAMESPACE::curveKernelRun(program, input, nullptr, std::span<const CurveKernelItem>(items), options);
    EXPECT_EQ(KernelRunStatus::eDone, result.status) << result.error;

    std::vector<std::vector<double>> samples;
    for (const CurveNetDescription& description : descriptions) {
        samples.push_back(description.samples);
    }

    return samples;
}

class CurveKernelBinding
    : public CurveNetOperatorTest::Fixture {
protected:
    virtual const char* pluginId() const OVERRIDE
    {
        return PLUGINID_CURVE_LIMIT;
    }
};
} // namespace

// Values are chosen so that the kernel's single precision holds them, and their doubles, exactly.
TEST_F(CurveKernelBinding, VTimesTwo)
{
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 1., -2.5, 3.25, 0. }), makeCurve("b", { 8., 0.125 }, 48., 3.) });
    CurveNetSampleSet out;
    runOk("@V *= 2;", input, &out);

    ASSERT_EQ(2u, out.curveCount());
    EXPECT_EQ(std::vector<double>({ 2., -5., 6.5, 0. }), out.curve(0).samples());
    EXPECT_EQ(std::vector<double>({ 16., 0.25 }), out.curve(1).samples());
    EXPECT_EQ("b", out.curve(1).name());
    EXPECT_EQ(48., out.curve(1).sampleRate());
    EXPECT_EQ(3., out.curve(1).startFrame());
}

TEST_F(CurveKernelBinding, UnchangedSamplesKeepDoublePrecision)
{
    const std::vector<double> samples = { 0.1, 1. / 3., 1e-300, -2.5 };
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", samples) });

    CurveNetSampleSet identity;
    runOk("@V = @V;", input, &identity);
    ASSERT_EQ(1u, identity.curveCount());
    EXPECT_EQ(samples, identity.curve(0).samples());

    CurveNetSampleSet partial;
    runOk("if (@I == 1) @V *= 2;", input, &partial);
    ASSERT_EQ(1u, partial.curveCount());
    const std::vector<double>& out = partial.curve(0).samples();
    ASSERT_EQ(samples.size(), out.size());
    EXPECT_EQ(samples[0], out[0]);
    EXPECT_EQ(double(float(samples[1]) * 2.f), out[1]);
    EXPECT_NE(samples[1] * 2., out[1]);
    EXPECT_EQ(samples[2], out[2]);
    EXPECT_EQ(samples[3], out[3]);
}

TEST_F(CurveKernelBinding, BuiltinsPerSample)
{
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 0., 0., 0. }, 24., 10.), makeCurve("b", { 0., 0. }, 48., 0.) });

    CurveNetSampleSet counts;
    runOk("@V = @I + 10 * @C + 100 * @NumSamples + 1000 * @NumCurves;", input, &counts);
    ASSERT_EQ(2u, counts.curveCount());
    EXPECT_EQ(std::vector<double>({ 2300., 2301., 2302. }), counts.curve(0).samples());
    EXPECT_EQ(std::vector<double>({ 2210., 2211. }), counts.curve(1).samples());

    CurveNetSampleSet frames;
    runOk("@V = @Frame;", input, &frames);
    ASSERT_EQ(2u, frames.curveCount());
    EXPECT_EQ(std::vector<double>({ 10., 11., 12. }), frames.curve(0).samples());
    EXPECT_EQ(std::vector<double>({ 0., 0.5 }), frames.curve(1).samples());

    CurveNetSampleSet times;
    runOk("@V = @Time;", input, &times);
    ASSERT_EQ(2u, times.curveCount());
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_EQ((double)(float)((10. + (double)i) / 24.), times.curve(0).samples()[i]) << i;
    }
    EXPECT_EQ((double)(float)(0.5 / 24.), times.curve(1).samples()[1]);
}

TEST_F(CurveKernelBinding, OpInput1ByName)
{
    CurveNetDescription a = makeCurve("a", { 1., 1. });
    a.defaultValue = 0.5;
    const CurveNetSampleSetConstPtr input = makeSet({ std::move(a), makeCurve("b", { 0., 0., 0. }, 48., 0.) });
    const CurveNetSampleSetConstPtr second = makeSet({ makeCurve("c", { 9., 9. }), makeCurve("b", { 5., 7. }) });
    CurveNetSampleSet out;
    runOk("@V = @opinput1_V;", input, &out, second);

    ASSERT_EQ(2u, out.curveCount());
    // Input 1 has no curve a: its default value.
    EXPECT_EQ(std::vector<double>({ 0.5, 0.5 }), out.curve(0).samples());
    // Read at b's own frames 0, 0.5 and 1, between input 1's samples too.
    EXPECT_EQ(std::vector<double>({ 5., 6., 7. }), out.curve(1).samples());

    const std::string error = compileError("@opinput1_V = 1;");
    EXPECT_NE(std::string::npos, error.find("read-only")) << error;
}

TEST_F(CurveKernelBinding, CurveSampleReadsNeighbours)
{
    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 1., 2., 4., 8. }) });
    const CurveNetSampleSetConstPtr second = makeSet({ makeCurve("a", { 16., 32. }) });

    CurveNetSampleSet neighbours;
    runOk("@V = curveSample(0, curveName(), @I - 1) + curveSample(0, curveName(), @I + 1);", input, &neighbours);
    ASSERT_EQ(1u, neighbours.curveCount());
    // The ends read past the curve through its Hold extend modes.
    EXPECT_EQ(std::vector<double>({ 3., 5., 10., 12. }), neighbours.curve(0).samples());

    // A read of input 0 sees the curve as it was before the run, whatever the run wrote.
    CurveNetSampleSet before;
    runOk("@V = 0; @V = curveSample(0, \"a\", @I);", input, &before);
    ASSERT_EQ(1u, before.curveCount());
    EXPECT_EQ(std::vector<double>({ 1., 2., 4., 8. }), before.curve(0).samples());

    CurveNetSampleSet atFrames;
    runOk("@V = curveSampleAt(1, \"a\", @Frame * 0.5) + curveSample(1, \"missing\", 0);", input, &atFrames, second);
    ASSERT_EQ(1u, atFrames.curveCount());
    EXPECT_EQ(std::vector<double>({ 16., 24., 32., 32. }), atFrames.curve(0).samples());
}

TEST_F(CurveKernelBinding, AnimatedChPerSample)
{
    KnobDouble* maximum = dynamic_cast<KnobDouble*>(effect->getAttributeKnob(kCurveNetLimitParamMaximum).get());
    ASSERT_TRUE(maximum != nullptr);
    maximum->setValueAtTime(0., 1., NATRON_NAMESPACE::ViewSpec::all(), 0);
    maximum->setValueAtTime(5., 6., NATRON_NAMESPACE::ViewSpec::all(), 0);
    ASSERT_TRUE(maximum->isAnimated(0));

    const CurveNetSampleSetConstPtr input = makeSet({ makeCurve("a", { 0., 0., 0., 0., 0., 0. }), makeCurve("b", { 0., 0. }, 24., 3.) });
    CurveKernelParameters parameters;
    CurveKernelParameter& amplitude = parameters["amplitude"];
    std::string error;
    const CurveNetCookContext context((CurveNetCookSettings()), { input });
    ASSERT_TRUE(CurveKernelCook::sampleKnob(context, input, "*", effect->getAttributeKnob(kCurveNetLimitParamMaximum), &amplitude, &error)) << error;

    CurveNetSampleSet out;
    runOk("@V = ch(\"amplitude\");", input, &out, CurveNetSampleSetConstPtr(), parameters);
    ASSERT_EQ(2u, out.curveCount());
    for (std::size_t c = 0; c < 2; ++c) {
        const CurveNetSampleSet::SampledCurve& curve = out.curve(c);
        for (std::size_t i = 0; i < curve.sampleCount(); ++i) {
            const double frame = curve.frameAtIndex((double)i);
            EXPECT_EQ((double)(float)maximum->getValueAtTime(frame, 0), curve.samples()[i]) << curve.name() << " " << frame;
        }
    }
    EXPECT_EQ(1., out.curve(0).samples()[0]);
    EXPECT_EQ(6., out.curve(0).samples()[5]);
    EXPECT_NE(out.curve(0).samples()[0], out.curve(0).samples()[3]);
}

TEST_F(CurveKernelBinding, UnknownAttributeCompileError)
{
    std::string error = compileError("@P = 1;");
    EXPECT_NE(std::string::npos, error.find("no attribute 'P'")) << error;

    error = compileError("i@V = 1;");
    EXPECT_NE(std::string::npos, error.find("'V' is a float")) << error;

    error = compileError("@V = ch(\"nope\");");
    EXPECT_NE(std::string::npos, error.find("unknown parameter 'nope'")) << error;

    error = compileError("@V = curveSample(2, \"a\", 0);");
    EXPECT_NE(std::string::npos, error.find("input 0 or 1")) << error;

    error = compileError("@V = @opinput2_V;");
    EXPECT_NE(std::string::npos, error.find("input 0 or 1")) << error;
}

TEST_F(CurveKernelBinding, ThreadCountIndependent)
{
    std::vector<CurveNetDescription> curves;
    for (int c = 0; c < 48; ++c) {
        std::vector<double> samples(700 + 13 * c);
        for (std::size_t i = 0; i < samples.size(); ++i) {
            samples[i] = (double)((int)((i * 7 + (std::size_t)c * 3) % 29) - 14) * 0.25;
        }
        curves.push_back(makeCurve("c" + std::to_string(c), samples));
    }
    const CurveNetSampleSetConstPtr input = makeSet(std::move(curves));
    CurveKernelCook cook;
    const std::shared_ptr<const CurveKernelCook::Compiled> compiled = compileOk(cook, "@V = @V * 3 + curveSample(0, curveName(), @I + 1) + @I * 0.5 - @C;");
    ASSERT_TRUE(compiled->program != nullptr);

    const std::vector<std::vector<double>> one = runOnThreads(*compiled->program, *input, 1);
    const std::vector<std::vector<double>> many = runOnThreads(*compiled->program, *input, 8);
    ASSERT_EQ(input->curveCount(), one.size());
    EXPECT_EQ(one, many);
    EXPECT_NE(input->curve(5).samples(), one[5]);
}
