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
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/ModelRegistry.h"
#include "Engine/Ai/NcnnBackend.h"
#include "Engine/Ai/Tensor.h"
#include "Engine/Ai/TiledInference.h"
#include "Engine/RectI.h"
#include "Tests/Ai/AiTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

// Values a float16 holds exactly.
Tensor
halfExactImage(int64_t height,
               int64_t width,
               int seed = 0)
{
    Tensor t = Tensor::image(1, 3, height, width);

    for (std::size_t i = 0; i < t.size(); ++i) {
        t.data()[i] = (float)((int)((i + (std::size_t)seed * 31) % 97) - 48) * 0.125f;
    }

    return t;
}

// Arbitrary float32 values, distinct per element.
Tensor
rampImage(int64_t height,
          int64_t width,
          int seed = 0)
{
    Tensor t = Tensor::image(1, 3, height, width);

    for (std::size_t i = 0; i < t.size(); ++i) {
        t.data()[i] = 0.001f * (float)i - 1.7f + 0.3f * (float)seed + 1e-7f * (float)(i * i % 13);
    }

    return t;
}

std::shared_ptr<InferenceSession>
openNcnn(const std::string& path,
         const AiSessionOptions& options)
{
    return InferenceSession::open(path, options, AiTest::ncnnBackend());
}

AiSessionOptions
vulkanOptions()
{
    AiSessionOptions options;

    options.device = eAiDeviceVulkan;
    options.gpuIndex = 0;

    return options;
}

class InputLimit {
public:
    InputLimit(AiDeviceEnum device,
               std::size_t maxBytes)
    {
        NcnnBackend::setInputAllocationLimitForTesting(device, maxBytes);
    }

    ~InputLimit()
    {
        NcnnBackend::setInputAllocationLimitForTesting(eAiDeviceCpu, 0);
    }

    InputLimit(const InputLimit&) = delete;
    InputLimit& operator=(const InputLimit&) = delete;
};

float
tileSource(int c,
           int x,
           int y)
{
    return (float)((x * 13 + y * 7 + c * 5) % 211) * 0.01f - 1.f;
}

AiTilePack
packTileSource()
{
    return [](const RectI& rect, Tensor& tile) {
        for (int c = 0; c < 3; ++c) {
            for (int row = 0; row < rect.height(); ++row) {
                for (int col = 0; col < rect.width(); ++col) {
                    tile.at(0, c, row, col) = tileSource(c, rect.x1 + col, rect.y2 - 1 - row);
                }
            }
        }
    };
}

AiTileUnpack
keepResult(Tensor* into)
{
    return [into](const RectI&, const Tensor& result) {
        *into = result;
    };
}

// An identity model's tiled result holds the source pixel everywhere.
std::string
tileSourceMismatch(const RectI& roi,
                   const Tensor& result)
{
    if (result.shape() != std::vector<int64_t> { 1, 3, roi.height(), roi.width() }) {
        return "the result is " + Tensor::shapeString(result.shape());
    }
    for (int c = 0; c < 3; ++c) {
        for (int row = 0; row < roi.height(); ++row) {
            for (int col = 0; col < roi.width(); ++col) {
                const float expected = tileSource(c, roi.x1 + col, roi.y2 - 1 - row);
                const float got = result.at(0, c, row, col);
                if (std::fabs(got - expected) > 1e-5f + 1e-5f * std::fabs(expected)) {
                    return "channel " + std::to_string(c) + " row " + std::to_string(row) + " column " + std::to_string(col) + " is " + std::to_string(got) + ", not " + std::to_string(expected);
                }
            }
        }
    }

    return std::string();
}

class NcnnBackendTest
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(AiTest::ncnnBackend()->available()) << AiTest::ncnnBackend()->unavailableReason();
    }
};

} // namespace

TEST_F(NcnnBackendTest, ModelPathsAreRecognisedBySuffix)
{
    EXPECT_TRUE(NcnnBackend::isModelPath("dir/model.ncnn.param"));
    EXPECT_FALSE(NcnnBackend::isModelPath("dir/model.onnx"));
    EXPECT_FALSE(NcnnBackend::isModelPath("dir/model.ncnn.bin"));
    EXPECT_FALSE(NcnnBackend::isModelPath("dir/model.param"));
    EXPECT_EQ("dir/model.ncnn.bin", NcnnBackend::weightsPath("dir/model.ncnn.param"));
}

TEST_F(NcnnBackendTest, ForModelRoutesNcnnDescriptionsToNcnn)
{
    const std::shared_ptr<const InferenceBackend> ncnn = InferenceBackend::ncnn();

    ASSERT_TRUE(ncnn != nullptr);
    EXPECT_NE(ncnn.get(), InferenceBackend::openvino().get());
    EXPECT_EQ(ncnn.get(), InferenceBackend::forModel(AiTest::modelPath("identity.ncnn.param")).get());
}

TEST_F(NcnnBackendTest, ReportsItselfAndTheCpu)
{
    const std::shared_ptr<const InferenceBackend>& backend = AiTest::ncnnBackend();

    EXPECT_EQ(0u, backend->name().find("ncnn")) << backend->name();
    const std::vector<AiDeviceEnum> devices = backend->devices();
    EXPECT_NE(devices.end(), std::find(devices.begin(), devices.end(), eAiDeviceCpu));
}

TEST_F(NcnnBackendTest, CpuIdentityRoundTripsValuesAndShapes)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), AiTest::cpuOptions());

    EXPECT_EQ(eAiDeviceCpu, session->device());
    EXPECT_FALSE(session->isGpu());
    ASSERT_EQ(1u, session->inputs().size());
    EXPECT_EQ("image", session->inputs()[0].name);
    EXPECT_FALSE(session->inputs()[0].float16);
    const std::vector<int64_t> dynamicShape { -1, -1, -1, -1 };
    EXPECT_EQ(dynamicShape, session->inputs()[0].shape);
    ASSERT_EQ(1u, session->outputs().size());
    EXPECT_EQ("output", session->outputs()[0].name);

    for (const std::pair<int64_t, int64_t>& size : std::vector<std::pair<int64_t, int64_t>> { { 7, 5 }, { 1, 1 }, { 16, 33 } }) {
        const Tensor in = rampImage(size.first, size.second);
        const Tensor out = session->run(in);
        EXPECT_EQ(in.shape(), out.shape());
        EXPECT_EQ(in.values(), out.values());
    }
}

TEST_F(NcnnBackendTest, CpuRunsABatchOneItemAtATime)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), AiTest::cpuOptions());
    Tensor in = Tensor::image(3, 3, 4, 6);
    for (std::size_t i = 0; i < in.size(); ++i) {
        in.data()[i] = (float)i * 0.5f - 20.f;
    }

    const Tensor out = session->run(in);

    EXPECT_EQ(in.shape(), out.shape());
    EXPECT_EQ(in.values(), out.values());
}

TEST_F(NcnnBackendTest, ScaleNetworkUsesItsWeights)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("scale2.ncnn.param"), AiTest::cpuOptions());
    const Tensor in = rampImage(4, 9);

    const Tensor out = session->run(in);

    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_EQ(in.data()[i] * 2.f, out.data()[i]) << "element " << i;
    }
}

TEST_F(NcnnBackendTest, NearestUpscaleRepeatsEachPixel)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("upscale4-nearest.ncnn.param"), AiTest::cpuOptions());
    const Tensor in = rampImage(3, 5);

    const Tensor out = session->run(in);

    ASSERT_EQ((std::vector<int64_t> { 1, 3, 12, 20 }), out.shape());
    for (int64_t c = 0; c < 3; ++c) {
        for (int64_t y = 0; y < 12; ++y) {
            for (int64_t x = 0; x < 20; ++x) {
                ASSERT_EQ(in.plane(0, c)[(y / 4) * 5 + x / 4], out.plane(0, c)[y * 20 + x]) << c << " " << x << " " << y;
            }
        }
    }
}

TEST_F(NcnnBackendTest, DeclaredInputSizeIsKnownAndEnforced)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity-64.ncnn.param"), AiTest::cpuOptions());

    ASSERT_EQ(1u, session->inputs().size());
    EXPECT_EQ((std::vector<int64_t> { -1, 3, 64, 64 }), session->inputs()[0].shape);
    const Tensor in = rampImage(64, 64);
    EXPECT_EQ(in.values(), session->run(in).values());
    EXPECT_THROW(session->run(rampImage(32, 32)), AiError);
}

TEST_F(NcnnBackendTest, Float16FlagStillRoundTripsWithinTolerance)
{
    AiSessionOptions options = AiTest::cpuOptions();
    options.float16 = true;
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), options);
    const Tensor in = halfExactImage(9, 11);

    const Tensor out = session->run(in);

    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_NEAR(in.data()[i], out.data()[i], 1e-3f + 1e-3f * std::fabs(in.data()[i])) << "element " << i;
    }

    const Tensor ramp = rampImage(6, 6);
    const Tensor rampOut = session->run(ramp);
    for (std::size_t i = 0; i < ramp.size(); ++i) {
        ASSERT_NEAR(ramp.data()[i], rampOut.data()[i], 5e-3f + 5e-3f * std::fabs(ramp.data()[i])) << "element " << i;
    }
}

TEST_F(NcnnBackendTest, AFloat32ManifestTurnsEveryReducedPrecisionOff)
{
    AiModelEntry entry;
    entry.id = "fp32";
    AiModelPackageRef ncnn;
    ncnn.package = "fp32-ncnn";
    ncnn.files = { "model.ncnn.param", "model.ncnn.bin" };
    entry.packages[AiModelFormat::eNcnn] = ncnn;
    const AiSessionOptions options = AiSessionOptions::forModel(entry, "/nowhere/fp32-ncnn/model.ncnn.param");
    ASSERT_FALSE(options.float16);
    ASSERT_FALSE(options.float16Storage);

    const NcnnBackend::Precision precision = NcnnBackend::precisionForTesting(options);

    EXPECT_FALSE(precision.fp16Packed);
    EXPECT_FALSE(precision.fp16Storage);
    EXPECT_FALSE(precision.fp16Arithmetic);
    EXPECT_FALSE(precision.fp16Uniform);
    EXPECT_FALSE(precision.bf16Packed);
    EXPECT_FALSE(precision.bf16Storage);
}

TEST_F(NcnnBackendTest, Float16ManifestsTurnOnHalfPrecisionOnly)
{
    AiSessionOptions options = AiTest::cpuOptions();
    options.float16Storage = true;
    NcnnBackend::Precision precision = NcnnBackend::precisionForTesting(options);
    EXPECT_TRUE(precision.fp16Packed);
    EXPECT_TRUE(precision.fp16Storage);
    EXPECT_FALSE(precision.fp16Arithmetic);
    EXPECT_FALSE(precision.bf16Packed);
    EXPECT_FALSE(precision.bf16Storage);

    options.float16 = true;
    precision = NcnnBackend::precisionForTesting(options);
    EXPECT_TRUE(precision.fp16Arithmetic);
    EXPECT_TRUE(precision.fp16Uniform);
    EXPECT_FALSE(precision.bf16Packed);
    EXPECT_FALSE(precision.bf16Storage);
}

TEST_F(NcnnBackendTest, ConcurrentRunsOnOneSessionStayApart)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("scale2.ncnn.param"), AiTest::cpuOptions());
    const int threads = 4;
    const int runsPerThread = 12;
    std::vector<std::future<std::string>> workers;

    for (int t = 0; t < threads; ++t) {
        workers.push_back(std::async(std::launch::async, [session, t, runsPerThread]() {
            for (int r = 0; r < runsPerThread; ++r) {
                const Tensor in = rampImage(5 + t, 7 + r % 3, t * 100 + r);
                const Tensor out = session->run(in);
                if (out.shape() != in.shape()) {
                    return std::string("wrong shape for thread ") + std::to_string(t);
                }
                for (std::size_t i = 0; i < in.size(); ++i) {
                    if (out.data()[i] != in.data()[i] * 2.f) {
                        return std::string("wrong value for thread ") + std::to_string(t) + " run " + std::to_string(r);
                    }
                }
            }

            return std::string();
        }));
    }
    for (std::future<std::string>& worker : workers) {
        EXPECT_EQ(std::string(), worker.get());
    }
}

TEST_F(NcnnBackendTest, AnAbortBeforeTheRunThrowsAiAborted)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), AiTest::cpuOptions());

    EXPECT_THROW(session->run(Tensor::image(1, 3, 2, 2), []() { return true; }), AiAborted);
}

TEST_F(NcnnBackendTest, AnAbortDuringAFastRunDiscardsItsOutputs)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), AiTest::cpuOptions());
    std::atomic<bool> abort(false);
    // The hook runs after the pre-run abort check, so the abort is seen by the backend alone.
    AiTest::InjectorGuard guard([&abort](const InferenceSession&, const std::vector<std::vector<int64_t>>&) {
        abort = true;

        return std::string();
    });

    EXPECT_THROW(session->run(Tensor::image(1, 3, 2, 2), [&abort]() { return abort.load(); }), AiAborted);
}

namespace {

// What a run of slow-chain.ncnn.param on in ends with, "aborted" once abort fires.
std::string
slowChainOutcome(const std::shared_ptr<InferenceSession>& session,
                 const Tensor& in,
                 const AiAbortPredicate& abort)
{
    try {
        session->run(in, abort);
    } catch (const AiAborted&) {
        return "aborted";
    } catch (const std::exception& e) {
        return std::string("failed: ") + e.what();
    }

    return "finished";
}

// A ramp whose largest value 1000 3x3 max pools spread to every pixel of an 8x8 image.
void
expectTheChainSpreadsTheMaximum(const std::shared_ptr<InferenceSession>& session)
{
    Tensor in = Tensor::image(1, 4, 8, 8);
    for (std::size_t i = 0; i < in.size(); ++i) {
        in.data()[i] = 0.25f * (float)(i % 64);
    }
    const Tensor out = session->run(in);
    ASSERT_EQ(in.size(), out.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
        ASSERT_EQ(0.25f * 63.f, out.data()[i]) << "at " << i;
    }
}

void
expectAnAbortStopsTheChainWithinOneSecond(const std::shared_ptr<InferenceSession>& session,
                                          int64_t size)
{
    typedef std::chrono::steady_clock Clock;

    const Tensor in = Tensor::image(1, 4, size, size);
    const Clock::time_point start = Clock::now();
    const Clock::time_point abortAt = start + std::chrono::milliseconds(50);

    EXPECT_EQ("aborted", slowChainOutcome(session, in, [abortAt]() { return Clock::now() >= abortAt; }));
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count(), 1000);
}

} // namespace

TEST_F(NcnnBackendTest, AnAbortStopsARunningModelWithinOneSecond)
{
    // ncnn cannot stop inside a layer, so the run is split into stages; on a 1024x1024 input the
    // whole chain of 1000 pools runs for seconds.
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("slow-chain.ncnn.param"), AiTest::cpuOptions());
    expectTheChainSpreadsTheMaximum(session);
    expectAnAbortStopsTheChainWithinOneSecond(session, 1024);
}

TEST_F(NcnnBackendTest, AnAbortStopsARunningModelOnVulkanWithinOneSecond)
{
    if (!AiTest::haveVulkan()) {
        return;
    }
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("slow-chain.ncnn.param"), vulkanOptions());
    ASSERT_EQ(eAiDeviceVulkan, session->device());
    // The first run compiles the shaders, which no abort can cut short.
    expectTheChainSpreadsTheMaximum(session);
    expectAnAbortStopsTheChainWithinOneSecond(session, 512);
}

TEST_F(NcnnBackendTest, AnInjectedOutOfMemoryIsAiOutOfMemory)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), AiTest::cpuOptions());
    AiTest::InjectorGuard guard([](const InferenceSession&, const std::vector<std::vector<int64_t>>&) {
        return std::string("ncnn ran out of memory");
    });

    EXPECT_THROW(session->run(Tensor::image(1, 3, 5, 6)), AiOutOfMemory);
}

TEST_F(NcnnBackendTest, AFailedInputAllocationIsAiOutOfMemory)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), AiTest::cpuOptions());
    InputLimit limit(eAiDeviceCpu, 64);

    EXPECT_THROW(session->run(Tensor::image(1, 3, 5, 6)), AiOutOfMemory);
    const Tensor small = rampImage(2, 2);
    EXPECT_EQ(small.values(), session->run(small).values());
}

TEST_F(NcnnBackendTest, TiledRunHalvesTheTileWhenNcnnRunsOutOfMemory)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), AiTest::cpuOptions());
    const RectI roi(-7, 5, 293, 205);
    AiTileSpec spec;
    spec.tile = 128;
    spec.overlap = 16;
    // Between the bytes of a 64 and a 128 pixel tile's three float channels.
    InputLimit limit(eAiDeviceCpu, 100000);
    Tensor result;

    const AiTiledRunInfo info = runTiled(session, roi, spec, packTileSource(), keepResult(&result));

    EXPECT_TRUE(info.halved);
    EXPECT_FALSE(info.cpuFallback);
    EXPECT_EQ(64, info.tile);
    EXPECT_EQ(std::string(), tileSourceMismatch(roi, result));
}

TEST_F(NcnnBackendTest, ReplacingOnlyTheWeightsReopensTheSession)
{
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("natron-ncnn-weights-" + std::to_string((long)getpid()));
    std::filesystem::create_directories(dir);
    const std::filesystem::path param = dir / "weights.ncnn.param";
    const std::filesystem::path weights = dir / "weights.ncnn.bin";
    std::filesystem::copy_file(AiTest::modelPath("identity.ncnn.param"), param, std::filesystem::copy_options::overwrite_existing);
    std::filesystem::copy_file(AiTest::modelPath("identity.ncnn.bin"), weights, std::filesystem::copy_options::overwrite_existing);

    const std::shared_ptr<InferenceSession> first = openNcnn(param.string(), AiTest::cpuOptions());
    EXPECT_EQ(first.get(), openNcnn(param.string(), AiTest::cpuOptions()).get());
    std::filesystem::copy_file(AiTest::modelPath("scale2.ncnn.bin"), weights, std::filesystem::copy_options::overwrite_existing);
    std::filesystem::last_write_time(weights, std::filesystem::last_write_time(weights) + std::chrono::seconds(5));
    const std::shared_ptr<InferenceSession> second = openNcnn(param.string(), AiTest::cpuOptions());

    EXPECT_NE(first.get(), second.get());
    const Tensor in = rampImage(3, 4);
    const Tensor out = second->run(in);
    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_EQ(in.data()[i] * 2.f, out.data()[i]) << "element " << i;
    }

    std::filesystem::remove(param);
    std::filesystem::remove(weights);
    std::filesystem::remove(dir);
}

TEST_F(NcnnBackendTest, AutoRunsOnTheCpuWithoutNatronsHardwareGpu)
{
    AiSessionOptions options = AiTest::cpuOptions();
    options.device = eAiDeviceAuto;
    options.gpuUuid.clear();
    EXPECT_EQ(eAiDeviceCpu, openNcnn(AiTest::modelPath("identity.ncnn.param"), options)->device());

    options.gpuUuid = std::string(32, 'f');
    EXPECT_EQ(eAiDeviceCpu, openNcnn(AiTest::modelPath("identity.ncnn.param"), options)->device());
}

TEST_F(NcnnBackendTest, NcnnsOutOfMemoryMessageIsClassifiedAsOutOfMemory)
{
    EXPECT_TRUE(InferenceSession::isOutOfMemoryMessage("ncnn ran out of memory"));
    EXPECT_FALSE(InferenceSession::isOutOfMemoryMessage("ncnn failed with error -1"));
}

TEST_F(NcnnBackendTest, AnyOtherInjectedFailureIsAPlainAiError)
{
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), AiTest::cpuOptions());
    AiTest::InjectorGuard guard([](const InferenceSession&, const std::vector<std::vector<int64_t>>&) {
        return std::string("ncnn failed with error -1");
    });

    bool threwError = false;
    bool threwOutOfMemory = false;
    try {
        session->run(Tensor::image(1, 3, 2, 2));
    } catch (const AiOutOfMemory&) {
        threwOutOfMemory = true;
    } catch (const AiError&) {
        threwError = true;
    }
    EXPECT_TRUE(threwError);
    EXPECT_FALSE(threwOutOfMemory);
}

TEST_F(NcnnBackendTest, ADescriptionWithoutItsWeightsFailsToOpen)
{
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("natron-ncnn-test-" + std::to_string((long)getpid()));
    std::filesystem::create_directories(dir);
    const std::filesystem::path param = dir / "lonely.ncnn.param";
    std::filesystem::copy_file(AiTest::modelPath("identity.ncnn.param"), param, std::filesystem::copy_options::overwrite_existing);

    EXPECT_THROW(AiTest::ncnnBackend()->openSession(param.string(), AiTest::cpuOptions()), AiError);
    EXPECT_THROW(openNcnn(param.string(), AiTest::cpuOptions()), AiError);

    std::filesystem::remove(param);
    std::filesystem::remove(dir);
}

TEST_F(NcnnBackendTest, AMissingDescriptionFailsToOpen)
{
    EXPECT_THROW(openNcnn(AiTest::modelPath("absent.ncnn.param"), AiTest::cpuOptions()), AiError);
}

TEST_F(NcnnBackendTest, VulkanIdentityRoundTripsOnTheDeviceItAsksFor)
{
    if (!AiTest::haveVulkan()) {
        return;
    }

    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), vulkanOptions());

    EXPECT_EQ(eAiDeviceVulkan, session->device());
    EXPECT_TRUE(session->isGpu());
    const Tensor in = rampImage(13, 17);
    const Tensor out = session->run(in);
    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_NEAR(in.data()[i], out.data()[i], 1e-5f + 1e-5f * std::fabs(in.data()[i])) << "element " << i;
    }
    EXPECT_THROW(session->run(Tensor::image(1, 3, 2, 2), []() { return true; }), AiAborted);
}

TEST_F(NcnnBackendTest, VulkanOutOfMemoryFallsBackToTheCpuForEveryLaterRun)
{
    if (!AiTest::haveVulkan()) {
        return;
    }
    // Without an onnx counterpart the fallback reopens the model on Preferences' ncnn backend,
    // which obeys "AI Enabled".
    AiTest::EnabledAi enabled;
    AiSessionOptions options = vulkanOptions();
    options.threads = 2;
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), options);
    ASSERT_EQ(eAiDeviceVulkan, session->device());
    const RectI roi(0, 0, 200, 150);
    AiTileSpec spec;
    spec.tile = 128;
    spec.overlap = 16;
    InputLimit limit(eAiDeviceVulkan, 1);

    for (int pass = 0; pass < 2; ++pass) {
        Tensor result;
        const AiTiledRunInfo info = runTiled(session, roi, spec, packTileSource(), keepResult(&result));

        EXPECT_TRUE(info.cpuFallback) << "pass " << pass;
        EXPECT_FALSE(info.halved) << "pass " << pass;
        EXPECT_EQ(128, info.tile) << "pass " << pass;
        EXPECT_EQ(std::string(), tileSourceMismatch(roi, result)) << "pass " << pass;
        const std::shared_ptr<InferenceSession> cpu = session->cpuFallback();
        ASSERT_TRUE(bool(cpu));
        EXPECT_EQ(eAiDeviceCpu, cpu->device());
        EXPECT_EQ(InferenceBackend::ncnn().get(), cpu->backend().get()) << "pass " << pass;
    }
}

TEST_F(NcnnBackendTest, VulkanOutOfMemoryRunsTheOnnxCounterpartWithOpenvino)
{
    if (!AiTest::haveVulkan()) {
        return;
    }
    AiTest::EnabledAi enabled;
    const std::shared_ptr<const InferenceBackend> openvino = InferenceBackend::openvino();
    ASSERT_TRUE(openvino->available()) << openvino->unavailableReason();
    AiSessionOptions options = vulkanOptions();
    options.threads = 2;
    options.cpuModelPath = AiTest::modelPath("identity.onnx");
    std::shared_ptr<InferenceSession> session = openNcnn(AiTest::modelPath("identity.ncnn.param"), options);
    ASSERT_EQ(eAiDeviceVulkan, session->device());
    const RectI roi(0, 0, 200, 150);
    AiTileSpec spec;
    spec.tile = 128;
    spec.overlap = 16;
    InputLimit limit(eAiDeviceVulkan, 1);

    for (int pass = 0; pass < 2; ++pass) {
        Tensor result;
        const AiTiledRunInfo info = runTiled(session, roi, spec, packTileSource(), keepResult(&result));

        EXPECT_TRUE(info.cpuFallback) << "pass " << pass;
        EXPECT_EQ(std::string(), tileSourceMismatch(roi, result)) << "pass " << pass;
        const std::shared_ptr<InferenceSession> cpu = session->cpuFallback();
        ASSERT_TRUE(bool(cpu));
        EXPECT_EQ(eAiDeviceCpu, cpu->device());
        EXPECT_EQ(openvino.get(), cpu->backend().get()) << "pass " << pass;
        EXPECT_EQ(options.cpuModelPath, cpu->modelPath()) << "pass " << pass;
        EXPECT_EQ(2, cpu->requestedOptions().threads) << "pass " << pass;
    }
}
