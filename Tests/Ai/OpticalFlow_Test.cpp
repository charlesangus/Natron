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

#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/OpticalFlow.h"
#include "Engine/Flow/FlowEstimate.h"
#include "Tests/Ai/AiTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

// flow-constant.onnx's flow, from tools/ai/make-test-models.py.
const float kFlowDx = 2.5f;
const float kFlowDy = -1.5f;

typedef std::vector<std::vector<int64_t>> Shapes;

std::shared_ptr<InferenceSession>
openFlow(const char* name = "flow-constant.onnx")
{
    return InferenceSession::open(AiTest::modelPath(name), AiTest::cpuOptions(), AiTest::openVinoBackend());
}

OpticalFlowFrame
makeFrame(int width,
          int height,
          float gain = 1.f)
{
    OpticalFlowFrame frame;

    for (int c = 0; c < 3; ++c) {
        frame.channel[c] = FlowPlane(width, height, gain * 0.25f * (float)(c + 1));
    }

    return frame;
}

// What flow-order.onnx makes of the frames makeFrame(gain) gives it: the mean of the second frame's
// model input minus the first's, which is where the model's input scale and its 1/255 gain cancel.
float
meanWrapped(float gain)
{
    float sum = 0.f;

    for (int c = 0; c < 3; ++c) {
        sum += opticalFlowWrapRange(gain * 0.25f * (float)(c + 1));
    }

    return sum / 3.f;
}

// Records the shape of every run's first input.
class ShapeRecorder {
public:
    ShapeRecorder()
        : _guard([this](const InferenceSession&, const Shapes& shapes) {
            _runs.push_back(shapes.at(0));

            return std::string();
        })
    {
    }

    const Shapes& runs() const
    {
        return _runs;
    }

private:
    Shapes _runs;
    AiTest::InjectorGuard _guard;
};

void
expectField(const FlowField& field,
            int width,
            int height,
            float dx,
            float dy)
{
    ASSERT_EQ(width, field.width);
    ASSERT_EQ(height, field.height);
    ASSERT_EQ(width, field.u.width);
    ASSERT_EQ(height, field.v.height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            ASSERT_NEAR(dx, field.u.at(x, y), 1e-4f) << x << "," << y;
            ASSERT_NEAR(dy, field.v.at(x, y), 1e-4f) << x << "," << y;
        }
    }
}

void
expectPositionField(const FlowField& field,
                    int width,
                    int height,
                    float scaleX,
                    float scaleY,
                    float offset,
                    int margin)
{
    ASSERT_EQ(width, field.width);
    ASSERT_EQ(height, field.height);
    for (int y = margin; y < height - margin; ++y) {
        for (int x = margin; x < width - margin; ++x) {
            ASSERT_NEAR(scaleX * ((float)x + offset), field.u.at(x, y), 1e-3f) << x << "," << y;
            ASSERT_NEAR(scaleY * ((float)y + offset), field.v.at(x, y), 1e-3f) << x << "," << y;
        }
    }
}

class AiOpticalFlow
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(AiTest::openVinoBackend()->available()) << AiTest::openVinoBackend()->unavailableReason();
    }
};

} // namespace

TEST(AiOpticalFlowRange, WrapIsOddMonotoneAndInvertible)
{
    EXPECT_FLOAT_EQ(0.5f, opticalFlowWrapRange(0.5f));
    EXPECT_FLOAT_EQ(-1.f, opticalFlowWrapRange(-1.f));
    float previous = opticalFlowWrapRange(-1e4f);
    for (float v : { -100.f, -2.f, -0.3f, 0.f, 0.7f, 1.f, 1.5f, 10.f, 1e4f }) {
        const float wrapped = opticalFlowWrapRange(v);
        EXPECT_GT(wrapped, previous);
        previous = wrapped;
        EXPECT_NEAR(v, opticalFlowUnwrapRange(wrapped), std::fabs(v) * 1e-5f + 1e-6f);
        EXPECT_FLOAT_EQ(-wrapped, opticalFlowWrapRange(-v));
    }
}

TEST(AiOpticalFlowRange, GeometryDownscalesThenPads)
{
    OpticalFlowSpec spec;
    spec.maxInferenceSize = 1024;

    OpticalFlowGeometry geo = opticalFlowGeometry(2048, 1000, spec);
    EXPECT_EQ(1024, geo.inferenceWidth);
    EXPECT_EQ(500, geo.inferenceHeight);
    EXPECT_EQ(1024, geo.paddedWidth);
    EXPECT_EQ(504, geo.paddedHeight);

    geo = opticalFlowGeometry(1920, 1080, spec);
    EXPECT_EQ(1024, geo.inferenceWidth);
    EXPECT_EQ(576, geo.inferenceHeight);

    geo = opticalFlowGeometry(1001, 513, spec);
    EXPECT_EQ(1001, geo.inferenceWidth);
    EXPECT_EQ(1008, geo.paddedWidth);
    EXPECT_EQ(520, geo.paddedHeight);

    geo = opticalFlowGeometry(20, 12, spec);
    EXPECT_EQ(20, geo.inferenceWidth);
    EXPECT_EQ(128, geo.paddedWidth);
    EXPECT_EQ(128, geo.paddedHeight);

    spec.maxInferenceSize = 0;
    geo = opticalFlowGeometry(4000, 3000, spec);
    EXPECT_EQ(4000, geo.inferenceWidth);
}

TEST_F(AiOpticalFlow, AConstantFlowComesBackExactlyAtFullSize)
{
    OpticalFlowSpec spec;
    spec.minSize = 8;
    ShapeRecorder recorder;

    const FlowField field = estimateOpticalFlow(openFlow(), makeFrame(64, 40), makeFrame(64, 40), spec);

    expectField(field, 64, 40, kFlowDx, kFlowDy);
    ASSERT_EQ(1u, recorder.runs().size());
    EXPECT_EQ((std::vector<int64_t> { 1, 3, 40, 64 }), recorder.runs()[0]);
}

TEST_F(AiOpticalFlow, PaddingIsCroppedOff)
{
    OpticalFlowSpec spec;
    spec.minSize = 8;
    ShapeRecorder recorder;

    const FlowField field = estimateOpticalFlow(openFlow(), makeFrame(37, 21), makeFrame(37, 21), spec);

    expectField(field, 37, 21, kFlowDx, kFlowDy);
    ASSERT_EQ(1u, recorder.runs().size());
    EXPECT_EQ((std::vector<int64_t> { 1, 3, 24, 40 }), recorder.runs()[0]);
}

TEST_F(AiOpticalFlow, FramesBelowTheModelMinimumArePadded)
{
    OpticalFlowSpec spec;
    spec.minSize = 128;
    ShapeRecorder recorder;

    const FlowField field = estimateOpticalFlow(openFlow(), makeFrame(20, 12), makeFrame(20, 12), spec);

    expectField(field, 20, 12, kFlowDx, kFlowDy);
    ASSERT_EQ(1u, recorder.runs().size());
    EXPECT_EQ((std::vector<int64_t> { 1, 3, 128, 128 }), recorder.runs()[0]);
}

TEST_F(AiOpticalFlow, DownscaledVectorsAreRescaledToFullScalePixels)
{
    OpticalFlowSpec spec;
    spec.maxInferenceSize = 100;
    spec.minSize = 8;
    ShapeRecorder recorder;

    const FlowField field = estimateOpticalFlow(openFlow(), makeFrame(400, 200), makeFrame(400, 200), spec);

    expectField(field, 400, 200, kFlowDx * 4.f, kFlowDy * 4.f);
    ASSERT_EQ(1u, recorder.runs().size());
    EXPECT_EQ((std::vector<int64_t> { 1, 3, 56, 104 }), recorder.runs()[0]);
}

TEST_F(AiOpticalFlow, AnUnevenDownscaleRescalesEachAxisByItsOwnFactor)
{
    OpticalFlowSpec spec;
    spec.maxInferenceSize = 100;
    spec.minSize = 8;

    const FlowField field = estimateOpticalFlow(openFlow(), makeFrame(300, 100), makeFrame(300, 100), spec);
    const OpticalFlowGeometry geo = opticalFlowGeometry(300, 100, spec);

    ASSERT_EQ(100, geo.inferenceWidth);
    ASSERT_EQ(33, geo.inferenceHeight);
    expectField(field, 300, 100, kFlowDx * 3.f, kFlowDy * 100.f / 33.f);
}

TEST_F(AiOpticalFlow, ThePairRunsTwiceAndBothDirectionsReturn)
{
    OpticalFlowSpec spec;
    spec.minSize = 8;
    ShapeRecorder recorder;

    const OpticalFlowPair pair = estimateOpticalFlowPair(openFlow(), makeFrame(48, 32), makeFrame(48, 32), spec);

    expectField(pair.forward, 48, 32, kFlowDx, kFlowDy);
    expectField(pair.backward, 48, 32, kFlowDx, kFlowDy);
    EXPECT_EQ(2u, recorder.runs().size());
}

TEST_F(AiOpticalFlow, EachDirectionRunsTheModelInItsOwnOrder)
{
    OpticalFlowSpec spec;
    spec.minSize = 8;
    const OpticalFlowFrame dark = makeFrame(32, 24, 1.f);
    const OpticalFlowFrame bright = makeFrame(32, 24, 3.f);
    const float step = meanWrapped(3.f) - meanWrapped(1.f);
    ASSERT_GT(step, 0.1f);

    const OpticalFlowPair pair = estimateOpticalFlowPair(openFlow("flow-order.onnx"), dark, bright, spec);

    expectField(pair.forward, 32, 24, step, 2.f * step);
    expectField(pair.backward, 32, 24, -step, -2.f * step);
    expectField(estimateOpticalFlow(openFlow("flow-order.onnx"), dark, bright, spec), 32, 24, step, 2.f * step);
    expectField(estimateOpticalFlow(openFlow("flow-order.onnx"), bright, dark, spec), 32, 24, -step, -2.f * step);
}

TEST_F(AiOpticalFlow, TheCropKeepsEveryPixelAtItsOwnPosition)
{
    OpticalFlowSpec spec;
    spec.minSize = 8;

    expectPositionField(estimateOpticalFlow(openFlow("flow-position.onnx"), makeFrame(37, 21), makeFrame(37, 21), spec), 37, 21, 1.f, 1.f, 0.f, 0);

    spec.minSize = 128;
    expectPositionField(estimateOpticalFlow(openFlow("flow-position.onnx"), makeFrame(20, 12), makeFrame(20, 12), spec), 20, 12, 1.f, 1.f, 0.f, 0);
}

TEST_F(AiOpticalFlow, ADownscaledPositionFieldKeepsItsAlignmentAtFullSize)
{
    OpticalFlowSpec spec;
    spec.maxInferenceSize = 100;
    spec.minSize = 8;

    // The run is 100 x 50 and its column c reads 4 * c at full size, centred on full-size pixel
    // 4 * c + 1.5, so pixel x reads x - 1.5.
    const FlowField field = estimateOpticalFlow(openFlow("flow-position.onnx"), makeFrame(400, 200), makeFrame(400, 200), spec);

    expectPositionField(field, 400, 200, 1.f, 1.f, -1.5f, 4);
}

TEST_F(AiOpticalFlow, TheSpecIterationsReachAModelThatTakesThem)
{
    // flow-iterations.onnx returns (1, 2) pixels per iteration, from tools/ai/make-test-models.py.
    OpticalFlowSpec spec;
    spec.minSize = 8;

    for (int iterations : { 0, 2, 7 }) {
        SCOPED_TRACE(iterations);
        spec.iterations = iterations;
        const OpticalFlowPair pair = estimateOpticalFlowPair(openFlow("flow-iterations.onnx"), makeFrame(24, 16), makeFrame(24, 16), spec);
        expectField(pair.forward, 24, 16, 1.f * (float)iterations, 2.f * (float)iterations);
        expectField(pair.backward, 24, 16, 1.f * (float)iterations, 2.f * (float)iterations);
    }
}

TEST_F(AiOpticalFlow, FastAndFineOpenTheUnrolledModelsOfTheirIterationCounts)
{
    const std::filesystem::path package = std::filesystem::temp_directory_path() / ("natron-ai-flow-unrolled-" + std::to_string((long long)::getpid()));
    std::filesystem::create_directories(package);
    const std::string fast = (package / "model_i2.onnx").string();
    const std::string fine = (package / "model_i8.onnx").string();
    std::filesystem::copy_file(AiTest::modelPath("flow-i2.onnx"), fast, std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(AiTest::modelPath("flow-i8.onnx"), fine, std::filesystem::copy_options::overwrite_existing);
    std::ofstream(package / "config.json") << "{\"id\": \"test-flow-unrolled\", \"backend\": \"onnx\", \"task\": \"optical-flow\", "
                                              "\"attributes\": {\"multiple_of\": 8, \"model_i2\": {\"iterations\": 2}, \"model_i8\": {\"iterations\": 8}}}\n";
    const std::vector<std::string> files { fast, fine };
    const std::vector<int> counts = opticalFlowFileIterations(package.string(), files);
    ASSERT_EQ(2u, counts.size());
    EXPECT_EQ(2, counts[0]);
    EXPECT_EQ(8, counts[1]);

    EXPECT_EQ(fast, opticalFlowModelFile(files, counts, neuralIterationsForQuality(eFlowQualityFast)));
    EXPECT_EQ(fine, opticalFlowModelFile(files, counts, neuralIterationsForQuality(eFlowQualityFine)));
    EXPECT_EQ(fine, opticalFlowModelFile(files, counts, neuralIterationsForQuality(eFlowQualityMedium))) << "no 4: the next count up";
    EXPECT_EQ(fine, opticalFlowModelFile(files, counts, 16)) << "past every count: the largest";

    const std::shared_ptr<InferenceSession> fastSession = InferenceSession::open(fast, AiTest::cpuOptions(), AiTest::openVinoBackend());
    const std::shared_ptr<InferenceSession> fineSession = InferenceSession::open(fine, AiTest::cpuOptions(), AiTest::openVinoBackend());
    EXPECT_NE(fastSession.get(), fineSession.get());
    // The spec's count reaches no unrolled model: each runs the count it was exported with.
    OpticalFlowSpec spec;
    spec.iterations = 4;
    const OpticalFlowPair fastPair = estimateOpticalFlowPair(fastSession, makeFrame(24, 16), makeFrame(24, 16), spec);
    expectField(fastPair.forward, 24, 16, 2.f, 4.f);
    const OpticalFlowPair finePair = estimateOpticalFlowPair(fineSession, makeFrame(24, 16), makeFrame(24, 16), spec);
    expectField(finePair.forward, 24, 16, 8.f, 16.f);

    // A model taking the count as an input lists no counts, and its first file runs every quality.
    std::ofstream(package / "config.json", std::ios::trunc) << "{\"id\": \"test-flow-loop\", \"backend\": \"onnx\", \"attributes\": {\"multiple_of\": 8}}\n";
    EXPECT_EQ(fast, opticalFlowModelFile(files, opticalFlowFileIterations(package.string(), files), neuralIterationsForQuality(eFlowQualityFine)));

    std::error_code ec;
    std::filesystem::remove_all(package, ec);
    EXPECT_THROW(opticalFlowFileIterations(package.string(), files), AiError) << "no config.json";
}

TEST_F(AiOpticalFlow, FramesOfDifferentSizesAreRefused)
{
    EXPECT_THROW(estimateOpticalFlow(openFlow(), makeFrame(32, 32), makeFrame(32, 16), OpticalFlowSpec()), AiError);
}

TEST_F(AiOpticalFlow, AnAbortBeforeTheRunThrowsAndRunsNothing)
{
    ShapeRecorder recorder;

    EXPECT_THROW(estimateOpticalFlowPair(openFlow(), makeFrame(32, 32), makeFrame(32, 32), OpticalFlowSpec(), []() { return true; }), AiAborted);
    EXPECT_TRUE(recorder.runs().empty());
}

TEST_F(AiOpticalFlow, AnAbortDuringTheFirstRunSkipsTheBackwardRun)
{
    std::atomic<bool> abort(false);
    size_t runs = 0;
    AiTest::InjectorGuard guard([&abort, &runs](const InferenceSession&, const Shapes&) {
        ++runs;
        abort = true;

        return std::string();
    });

    EXPECT_THROW(estimateOpticalFlowPair(openFlow(), makeFrame(32, 32), makeFrame(32, 32), OpticalFlowSpec(), [&abort]() { return abort.load(); }), AiAborted);
    EXPECT_EQ(1u, runs);
}
