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
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/ModelRegistry.h"
#include "Engine/Ai/NcnnBackend.h"
#include "Engine/Ai/OpenVinoBackend.h"
#include "Engine/Ai/Tensor.h"
#include "Tests/Ai/AiTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

// Values a float16 holds exactly, so float16 models round-trip them bit for bit, scaled by two too.
Tensor
halfExactImage(int64_t height,
               int64_t width)
{
    Tensor t = Tensor::image(1, 3, height, width);

    for (std::size_t i = 0; i < t.size(); ++i) {
        t.data()[i] = (float)((int)(i % 97) - 48) * 0.125f;
    }

    return t;
}

// Arbitrary float32 values, distinct per element.
Tensor
rampImage(int64_t height,
          int64_t width)
{
    Tensor t = Tensor::image(1, 3, height, width);

    for (std::size_t i = 0; i < t.size(); ++i) {
        t.data()[i] = 0.001f * (float)i - 1.7f + 1e-7f * (float)(i * i % 13);
    }

    return t;
}

std::shared_ptr<InferenceSession>
openCpu(const char* model,
        int threads = 0)
{
    return InferenceSession::open(AiTest::modelPath(model), AiTest::cpuOptions(threads), AiTest::openVinoBackend());
}

class AiInferenceSession
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(AiTest::openVinoBackend()->available()) << AiTest::openVinoBackend()->unavailableReason();
    }
};

class AiAbortTiming
    : public AiInferenceSession {
};

// A model with an ONNX package and, when withNcnn, an ncnn one.
AiModelEntry
routedEntry(bool withNcnn)
{
    AiModelEntry entry;

    entry.id = "routed";
    AiModelPackageRef onnx;
    onnx.package = "routed-onnx";
    onnx.files = { "encoder.onnx", "decoder.onnx" };
    entry.packages[AiModelFormat::eOnnx] = onnx;
    if (withNcnn) {
        AiModelPackageRef ncnn;
        ncnn.package = "routed-ncnn";
        ncnn.files = { "encoder.ncnn.param", "encoder.ncnn.bin", "decoder.ncnn.param", "decoder.ncnn.bin" };
        ncnn.fp16 = true;
        entry.packages[AiModelFormat::eNcnn] = ncnn;
    }

    return entry;
}

AiSessionOptions
deviceOptions(AiDeviceEnum device,
              int gpuIndex = 0)
{
    AiSessionOptions options;

    options.device = device;
    options.gpuIndex = gpuIndex;

    return options;
}

const AiDeviceEnum kEveryDevice[] = { eAiDeviceAuto, eAiDeviceCpu, eAiDeviceVulkan };

class AiRouting
    : public ::testing::Test {
protected:
    AiTest::EnabledAi _enabled;
};

class GpuOpenFailure {
public:
    GpuOpenFailure()
    {
        NcnnBackend::setGpuOpenFailureForTesting(true);
    }

    ~GpuOpenFailure()
    {
        NcnnBackend::setGpuOpenFailureForTesting(false);
    }

    GpuOpenFailure(const GpuOpenFailure&) = delete;
    GpuOpenFailure& operator=(const GpuOpenFailure&) = delete;
};

// OpenVINO, holding every open until release() so that an open can be caught while pending.
class HeldOpenBackend
    : public InferenceBackend {
public:
    HeldOpenBackend()
        : _released(_release.get_future().share())
    {
    }

    void release()
    {
        _release.set_value();
    }

    bool available() const override
    {
        return AiTest::openVinoBackend()->available();
    }

    std::string unavailableReason() const override
    {
        return AiTest::openVinoBackend()->unavailableReason();
    }

    std::string name() const override
    {
        return AiTest::openVinoBackend()->name();
    }

    std::vector<AiDeviceEnum> devices() const override
    {
        return AiTest::openVinoBackend()->devices();
    }

    std::vector<std::string> detectedProviders() const override
    {
        return AiTest::openVinoBackend()->detectedProviders();
    }

    std::string deviceGateKey(AiDeviceEnum device,
                              int gpuIndex) const override
    {
        return AiTest::openVinoBackend()->deviceGateKey(device, gpuIndex);
    }

    std::unique_ptr<InferenceBackendSession> openSession(const std::string& modelPath,
                                                         const AiSessionOptions& options) const override
    {
        (void)_released.wait_for(std::chrono::seconds(30));

        return AiTest::openVinoBackend()->openSession(modelPath, options);
    }

private:
    std::promise<void> _release;
    std::shared_future<void> _released;
};

} // namespace

TEST_F(AiInferenceSession, Float32IdentityIsExact)
{
    std::shared_ptr<InferenceSession> session = openCpu("identity.onnx");

    EXPECT_EQ(eAiDeviceCpu, session->device());
    EXPECT_FALSE(session->isGpu());
    ASSERT_EQ(1u, session->inputs().size());
    EXPECT_EQ("image", session->inputs()[0].name);
    EXPECT_FALSE(session->inputs()[0].float16);
    const std::vector<int64_t> dynamicShape { 1, 3, -1, -1 };
    EXPECT_EQ(dynamicShape, session->inputs()[0].shape);
    ASSERT_EQ(1u, session->outputs().size());
    EXPECT_EQ("output", session->outputs()[0].name);

    const Tensor in = rampImage(7, 5);
    const Tensor out = session->run(in);
    EXPECT_EQ(in.shape(), out.shape());
    EXPECT_EQ(in.values(), out.values());
}

TEST_F(AiInferenceSession, Float32ScaleIsExact)
{
    std::shared_ptr<InferenceSession> session = openCpu("scale2.onnx");
    const Tensor in = rampImage(4, 9);

    std::map<std::string, Tensor> inputs;
    inputs.emplace("image", in);
    const std::map<std::string, Tensor> outputs = session->run(inputs);
    ASSERT_EQ(1u, outputs.count("output"));
    const Tensor& out = outputs.at("output");
    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_EQ(in.data()[i] * 2.f, out.data()[i]) << "element " << i;
    }
}

TEST_F(AiInferenceSession, Float16IdentityIsExactForHalfValues)
{
    std::shared_ptr<InferenceSession> session = openCpu("identity-fp16.onnx");

    ASSERT_EQ(1u, session->inputs().size());
    EXPECT_TRUE(session->inputs()[0].float16);
    EXPECT_TRUE(session->outputs()[0].float16);

    const Tensor in = halfExactImage(6, 11);
    const Tensor out = session->run(in);
    EXPECT_EQ(in.shape(), out.shape());
    EXPECT_EQ(in.values(), out.values());
}

TEST_F(AiInferenceSession, Float16InputsRoundToNearestHalf)
{
    std::shared_ptr<InferenceSession> session = openCpu("identity-fp16.onnx");
    const Tensor in = rampImage(3, 4);
    const Tensor out = session->run(in);

    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_EQ(halfToFloat(floatToHalf(in.data()[i])), out.data()[i]) << "element " << i;
    }
}

TEST_F(AiInferenceSession, Float16ScaleIsExact)
{
    std::shared_ptr<InferenceSession> session = openCpu("scale2-fp16.onnx");
    const Tensor in = halfExactImage(5, 5);
    const Tensor out = session->run(in);

    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_EQ(in.data()[i] * 2.f, out.data()[i]) << "element " << i;
    }
}

TEST_F(AiInferenceSession, OutputShapesFollowEachRun)
{
    std::shared_ptr<InferenceSession> session = openCpu("upscale2-nearest.onnx");

    for (const std::vector<int64_t>& size : { std::vector<int64_t> { 3, 4 }, std::vector<int64_t> { 8, 1 } }) {
        const Tensor in = rampImage(size[0], size[1]);
        const Tensor out = session->run(in);
        const std::vector<int64_t> expected { 1, 3, size[0] * 2, size[1] * 2 };
        ASSERT_EQ(expected, out.shape());
        for (int64_t c = 0; c < 3; ++c) {
            for (int64_t y = 0; y < expected[2]; ++y) {
                for (int64_t x = 0; x < expected[3]; ++x) {
                    ASSERT_EQ(in.at(0, c, y / 2, x / 2), out.at(0, c, y, x)) << "c " << c << " y " << y << " x " << x;
                }
            }
        }
    }
}

TEST_F(AiInferenceSession, WrongInputShapeOrNameIsAnError)
{
    std::shared_ptr<InferenceSession> session = openCpu("identity.onnx");

    EXPECT_THROW(session->run(Tensor::image(1, 4, 2, 2)), AiError);
    EXPECT_THROW(session->run(Tensor(std::vector<int64_t> { 3, 2, 2 })), AiError);

    std::map<std::string, Tensor> wrongName;
    wrongName.emplace("not_an_input", Tensor::image(1, 3, 2, 2));
    EXPECT_THROW(session->run(wrongName), AiError);
}

TEST_F(AiInferenceSession, AMissingModelIsAnError)
{
    EXPECT_THROW(openCpu("no-such-model.onnx"), AiError);
}

TEST_F(AiInferenceSession, AnUnavailableBackendIsAnErrorWithItsReason)
{
    const std::shared_ptr<const InferenceBackend> none = std::make_shared<const OpenVinoBackend>("no engine for this test");

    try {
        InferenceSession::open(AiTest::modelPath("identity.onnx"), AiTest::cpuOptions(), none);
        FAIL() << "open() succeeded on an unavailable backend";
    } catch (const AiError& e) {
        EXPECT_EQ(none->unavailableReason(), e.what());
    }
}

TEST_F(AiInferenceSession, TheCacheSharesOneSessionPerKey)
{
    InferenceSession::clearCache();
    EXPECT_EQ(0u, InferenceSession::cacheSize());

    std::shared_ptr<InferenceSession> a = openCpu("identity.onnx");
    std::shared_ptr<InferenceSession> b = openCpu("identity.onnx");
    EXPECT_EQ(a.get(), b.get());
    EXPECT_EQ(1u, InferenceSession::cacheSize());

    // The thread count is part of the key.
    std::shared_ptr<InferenceSession> c = openCpu("identity.onnx", 1);
    EXPECT_NE(a.get(), c.get());
    EXPECT_EQ(2u, InferenceSession::cacheSize());

    const char* const models[] = { "identity.onnx", "identity-fp16.onnx", "identity-64.onnx", "scale2.onnx", "scale2-fp16.onnx", "upscale2-nearest.onnx" };
    for (int threads = 1; threads <= 2; ++threads) {
        for (const char* model : models) {
            openCpu(model, threads);
        }
    }
    EXPECT_EQ(InferenceSession::kCacheCapacity, InferenceSession::cacheSize());

    InferenceSession::clearCache();
    EXPECT_EQ(0u, InferenceSession::cacheSize());
}

TEST_F(AiInferenceSession, TwoThreadsSharingASessionGetIdenticalResults)
{
    // One intra-op thread per run, so the CPU gate lets both threads run at once.
    std::shared_ptr<InferenceSession> session = openCpu("scale2.onnx", 1);
    const Tensor in = rampImage(64, 48);
    const Tensor expected = session->run(in);
    std::atomic<bool> go(false);

    auto worker = [&]() {
        while (!go) {
            std::this_thread::yield();
        }
        std::vector<Tensor> results;
        for (int i = 0; i < 50; ++i) {
            results.push_back(session->run(in));
        }

        return results;
    };
    std::future<std::vector<Tensor>> first = std::async(std::launch::async, worker);
    std::future<std::vector<Tensor>> second = std::async(std::launch::async, worker);
    go = true;

    for (std::future<std::vector<Tensor>>* f : { &first, &second }) {
        const std::vector<Tensor> results = f->get();
        ASSERT_EQ(50u, results.size());
        for (const Tensor& r : results) {
            ASSERT_EQ(expected.shape(), r.shape());
            ASSERT_EQ(expected.values(), r.values());
        }
    }
}

TEST_F(AiInferenceSession, CpuRunsShareTheCoresByEachSessionsThreadCount)
{
    typedef std::chrono::steady_clock Clock;
    const int cores = (int)std::thread::hardware_concurrency();
    if (cores < 2) {
        std::cout << "skipped: needs two or more cores, this machine reports " << cores << std::endl;

        return;
    }
    // Runs the model once, giving up after patience if it has not finished by then.
    auto runFor = [](const std::shared_ptr<InferenceSession>& session,
                     const Tensor& in,
                     std::chrono::milliseconds patience) {
        const Clock::time_point deadline = Clock::now() + patience;
        try {
            session->run(in, [deadline]() { return Clock::now() >= deadline; });
        } catch (const AiAborted&) {
            return std::string("aborted");
        } catch (const std::exception& e) {
            return std::string("failed: ") + e.what();
        }

        return std::string("finished");
    };

    // On one thread the chain runs far longer than this test, so it holds its core until released.
    std::shared_ptr<InferenceSession> holder = openCpu("slow-chain.onnx", 1);
    const Tensor chainIn(std::vector<int64_t> { 1024, 1024 });
    std::atomic<bool> release(false);
    std::atomic<int> polls(0);
    std::future<std::string> held = std::async(std::launch::async, [&]() {
        try {
            holder->run(chainIn, [&release, &polls]() {
                ++polls;

                return release.load();
            });
        } catch (const AiAborted&) {
            return std::string("aborted");
        } catch (const std::exception& e) {
            return std::string("failed: ") + e.what();
        }

        return std::string("finished");
    });
    // Destroyed before held, whose destructor would otherwise wait out the whole chain on a failed assertion.
    struct ReleaseOnExit {
        std::atomic<bool>& flag;
        ~ReleaseOnExit() { flag = true; }
    } releaseOnExit { release };
    // The first poll comes before the run takes the gate; later ones come from the wait on the
    // running request, so by the second the holder's core is reserved.
    const Clock::time_point holdDeadline = Clock::now() + std::chrono::seconds(60);
    while (polls < 2 && Clock::now() < holdDeadline && held.wait_for(std::chrono::milliseconds(10)) == std::future_status::timeout) {
    }
    ASSERT_EQ(std::future_status::timeout, held.wait_for(std::chrono::seconds(0))) << held.get();
    ASSERT_GE(polls.load(), 2) << "the holder never started running";

    const Tensor in = rampImage(4, 4);
    EXPECT_EQ("finished", runFor(openCpu("identity.onnx", 1), in, std::chrono::milliseconds(10000)));
    std::shared_ptr<InferenceSession> wide = openCpu("identity.onnx", 0);
    EXPECT_EQ("aborted", runFor(wide, in, std::chrono::milliseconds(300)));
    ASSERT_EQ(std::future_status::timeout, held.wait_for(std::chrono::seconds(0))) << held.get();

    std::future<std::string> queued = std::async(std::launch::async, [&]() {
        return runFor(wide, in, std::chrono::milliseconds(60000));
    });
    EXPECT_EQ(std::future_status::timeout, queued.wait_for(std::chrono::milliseconds(300))) << "the wide run did not wait for the holder";
    release = true;
    ASSERT_EQ(std::future_status::ready, held.wait_for(std::chrono::seconds(30)));
    EXPECT_EQ("aborted", held.get());
    ASSERT_EQ(std::future_status::ready, queued.wait_for(std::chrono::seconds(60)));
    EXPECT_EQ("finished", queued.get());
}

TEST_F(AiInferenceSession, OutOfMemoryMessagesAreRecognised)
{
    EXPECT_TRUE(InferenceSession::isOutOfMemoryMessage("CUDA failure 2: out of memory ; GPU=0"));
    EXPECT_TRUE(InferenceSession::isOutOfMemoryMessage("hipErrorOutOfMemory"));
    EXPECT_TRUE(InferenceSession::isOutOfMemoryMessage("CUDNN_STATUS_ALLOC_FAILED"));
    EXPECT_TRUE(InferenceSession::isOutOfMemoryMessage("Failed to allocate memory for requested buffer of size 1073741824"));
    EXPECT_TRUE(InferenceSession::isOutOfMemoryMessage("std::bad_alloc"));
    EXPECT_FALSE(InferenceSession::isOutOfMemoryMessage("Invalid input name: image"));
    EXPECT_FALSE(InferenceSession::isOutOfMemoryMessage(""));
}

TEST_F(AiInferenceSession, AnInjectedOutOfMemoryIsAiOutOfMemory)
{
    std::shared_ptr<InferenceSession> session = openCpu("identity.onnx");
    std::vector<std::vector<int64_t>> seen;
    AiTest::InjectorGuard guard([&seen](const InferenceSession&, const std::vector<std::vector<int64_t>>& shapes) {
        seen = shapes;

        return std::string("CUDA failure 2: out of memory");
    });

    try {
        session->run(Tensor::image(1, 3, 5, 6));
        FAIL() << "the injected failure did not surface";
    } catch (const AiOutOfMemory& e) {
        EXPECT_NE(std::string::npos, std::string(e.what()).find("out of memory")) << e.what();
    }
    ASSERT_EQ(1u, seen.size());
    EXPECT_EQ((std::vector<int64_t> { 1, 3, 5, 6 }), seen[0]);
}

TEST_F(AiInferenceSession, AnyOtherInjectedFailureIsAPlainAiError)
{
    std::shared_ptr<InferenceSession> session = openCpu("identity.onnx");
    AiTest::InjectorGuard guard([](const InferenceSession&, const std::vector<std::vector<int64_t>>&) {
        return std::string("Non-zero status code returned while running Conv node");
    });

    bool threwError = false;
    bool threwOutOfMemory = false;
    try {
        session->run(Tensor::image(1, 3, 2, 2));
    } catch (const AiOutOfMemory&) {
        threwOutOfMemory = true;
    } catch (const AiError& e) {
        threwError = true;
        EXPECT_NE(std::string::npos, std::string(e.what()).find("Conv node")) << e.what();
    }
    EXPECT_TRUE(threwError);
    EXPECT_FALSE(threwOutOfMemory);
}

TEST_F(AiAbortTiming, AnAbortBeforeTheRunThrowsAiAborted)
{
    std::shared_ptr<InferenceSession> session = openCpu("identity.onnx");

    EXPECT_THROW(session->run(Tensor::image(1, 3, 2, 2), []() { return true; }), AiAborted);
}

TEST_F(AiAbortTiming, AnAbortDuringAFastRunDiscardsItsOutputs)
{
    std::shared_ptr<InferenceSession> session = openCpu("identity.onnx");
    std::atomic<bool> abort(false);
    // The hook runs after the pre-run abort check, so the abort fires as the run starts, and the
    // run ends long before the abort watcher first polls.
    AiTest::InjectorGuard guard([&abort](const InferenceSession&, const std::vector<std::vector<int64_t>>&) {
        abort = true;

        return std::string();
    });

    EXPECT_THROW(session->run(Tensor::image(1, 3, 2, 2), [&abort]() { return abort.load(); }), AiAborted);
}

TEST_F(AiAbortTiming, AnAbortStopsWaitingForAModelToOpenWithinOneSecond)
{
    InferenceSession::clearCache();
    const std::shared_ptr<HeldOpenBackend> backend = std::make_shared<HeldOpenBackend>();
    const std::string path = AiTest::modelPath("identity.onnx");
    const auto abortAfter = [](std::chrono::milliseconds delay) {
        const std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now() + delay;

        return [at]() { return std::chrono::steady_clock::now() >= at; };
    };
    const auto elapsedMs = [](std::chrono::steady_clock::time_point start) {
        return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    };

    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    EXPECT_THROW(InferenceSession::open(path, AiTest::cpuOptions(), backend, abortAfter(std::chrono::milliseconds(50))), AiAborted);
    EXPECT_LT(elapsedMs(start), 1000) << "the first opener";

    start = std::chrono::steady_clock::now();
    EXPECT_THROW(InferenceSession::open(path, AiTest::cpuOptions(), backend, abortAfter(std::chrono::milliseconds(50))), AiAborted);
    EXPECT_LT(elapsedMs(start), 1000) << "a render waiting on the open another started";

    // The abandoned open finishes, and its session is the cached one.
    backend->release();
    const std::shared_ptr<InferenceSession> session = InferenceSession::open(path, AiTest::cpuOptions(), backend, []() { return false; });
    ASSERT_TRUE(bool(session));
    EXPECT_EQ(session.get(), InferenceSession::open(path, AiTest::cpuOptions(), backend).get());
    EXPECT_EQ(1u, InferenceSession::cacheSize());
    InferenceSession::clearCache();
}

TEST_F(AiInferenceSession, EachPhysicalDeviceHasItsOwnGateKey)
{
    const InferenceBackend& ncnn = *AiTest::ncnnBackend();
    const InferenceBackend& openvino = *AiTest::openVinoBackend();

    EXPECT_NE(ncnn.deviceGateKey(eAiDeviceVulkan, 0), ncnn.deviceGateKey(eAiDeviceVulkan, 1));
    EXPECT_NE(ncnn.deviceGateKey(eAiDeviceCpu, 0), ncnn.deviceGateKey(eAiDeviceVulkan, 0));
    EXPECT_EQ(ncnn.deviceGateKey(eAiDeviceCpu, 0), ncnn.deviceGateKey(eAiDeviceCpu, 3));
    // Every CPU run shares one gate, whichever engine runs it.
    EXPECT_EQ(ncnn.deviceGateKey(eAiDeviceCpu, 0), openvino.deviceGateKey(eAiDeviceCpu, 0));
}

TEST_F(AiRouting, OnnxModelsRunWithOpenvinoAndNcnnModelsWithNcnn)
{
    EXPECT_EQ(InferenceBackend::openvino().get(), InferenceBackend::forModel(AiTest::modelPath("identity.onnx")).get());
    EXPECT_EQ(InferenceBackend::ncnn().get(), InferenceBackend::forModel(AiTest::modelPath("identity.ncnn.param")).get());
}

TEST_F(AiRouting, AModelWithoutAnNcnnPackageRunsInOnnxOnEveryDevice)
{
    const AiModelEntry entry = routedEntry(false);

    for (AiDeviceEnum device : kEveryDevice) {
        AiSessionOptions options = deviceOptions(device);
        options.gpuUuid = "00000000000000000000000000000000";
        EXPECT_EQ(AiModelFormat::eOnnx, InferenceSession::formatFor(entry, options)) << (int)device;
    }
}

TEST_F(AiRouting, TheCpuAndAutoWithoutNatronsGpuRunOnnx)
{
    const AiModelEntry entry = routedEntry(true);

    EXPECT_EQ(AiModelFormat::eOnnx, InferenceSession::formatFor(entry, deviceOptions(eAiDeviceCpu)));
    // Auto takes only the GPU Natron computes on, and with GPU compute off there is none.
    EXPECT_EQ(AiModelFormat::eOnnx, InferenceSession::formatFor(entry, deviceOptions(eAiDeviceAuto)));
    AiSessionOptions unknown = deviceOptions(eAiDeviceAuto);
    unknown.gpuUuid = "ffffffffffffffffffffffffffffffff";
    EXPECT_EQ(AiModelFormat::eOnnx, InferenceSession::formatFor(entry, unknown));
}

TEST_F(AiRouting, AVulkanDeviceRunsNcnnAndAMissingOneRunsOnnx)
{
    if (!AiTest::haveVulkan()) {
        return;
    }
    const AiModelEntry entry = routedEntry(true);

    EXPECT_EQ(AiModelFormat::eNcnn, InferenceSession::formatFor(entry, deviceOptions(eAiDeviceVulkan, 0)));
    EXPECT_EQ(AiModelFormat::eOnnx, InferenceSession::formatFor(entry, deviceOptions(eAiDeviceVulkan, 1000)));
    EXPECT_EQ(AiModelFormat::eOnnx, InferenceSession::formatFor(routedEntry(false), deviceOptions(eAiDeviceVulkan, 0)));
}

TEST_F(AiRouting, OnceTheDevicesAreListedTheAnswerWithoutWaitingIsTheSame)
{
    for (AiDeviceEnum device : kEveryDevice) {
        for (int gpuIndex : { 0, 1000 }) {
            AiSessionOptions options = deviceOptions(device, gpuIndex);
            options.gpuUuid = (device == eAiDeviceAuto) ? std::string("no-such-gpu") : std::string();
            const bool waited = NcnnBackend::runsOnGpu(options);
            const std::optional<bool> listed = NcnnBackend::runsOnGpuIfListed(options);
            ASSERT_TRUE(listed.has_value()) << "device " << (int)device << ", index " << gpuIndex;
            EXPECT_EQ(waited, *listed) << "device " << (int)device << ", index " << gpuIndex;
        }
    }
    const AiModelEntry entry = routedEntry(true);
    (void)InferenceSession::formatFor(entry);
    const std::optional<AiModelFormat> format = InferenceSession::formatForWithoutWaiting(entry);
    ASSERT_TRUE(format.has_value());
    EXPECT_EQ(InferenceSession::formatFor(entry), *format);
    EXPECT_TRUE(InferenceSession::formatForWithoutWaiting(routedEntry(false)) == AiModelFormat::eOnnx);
}

TEST(AiRoutingDisabled, DisabledAiRunsNoNcnn)
{
    const AiTest::DisabledAi disabled;

    for (AiDeviceEnum device : kEveryDevice) {
        EXPECT_EQ(AiModelFormat::eOnnx, InferenceSession::formatFor(routedEntry(true), deviceOptions(device))) << (int)device;
    }
}

TEST_F(AiRouting, AnNcnnFileGetsItsInstalledOnnxCounterpart)
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / ("natron-ai-routing-" + std::to_string((long long)::getpid()));
    std::filesystem::create_directories(root / "routed-ncnn");
    std::filesystem::create_directories(root / "routed-onnx");
    const AiModelEntry entry = routedEntry(true);
    const std::string encoder = (root / "routed-ncnn" / "encoder.ncnn.param").string();
    const std::string decoder = (root / "routed-ncnn" / "decoder.ncnn.param").string();
    const std::string onnxDecoder = (root / "routed-onnx" / "decoder.onnx").string();

    EXPECT_EQ((root / "routed-onnx" / "encoder.onnx").string(), aiOnnxCounterpart(entry, encoder));
    EXPECT_EQ(onnxDecoder, aiOnnxCounterpart(entry, decoder));
    EXPECT_EQ(std::string(), aiOnnxCounterpart(entry, (root / "elsewhere" / "decoder.ncnn.param").string()));
    EXPECT_EQ(std::string(), aiOnnxCounterpart(routedEntry(false), decoder));

    EXPECT_EQ(std::string(), AiSessionOptions::forModel(entry, decoder).cpuModelPath) << "not installed";
    std::ofstream(onnxDecoder) << "stand-in";
    const AiSessionOptions ncnn = AiSessionOptions::forModel(entry, decoder);
    EXPECT_EQ(onnxDecoder, ncnn.cpuModelPath);
    EXPECT_TRUE(ncnn.float16);
    const AiSessionOptions onnx = AiSessionOptions::forModel(entry, onnxDecoder);
    EXPECT_EQ(std::string(), onnx.cpuModelPath);
    EXPECT_EQ(std::string(), onnx.gpuUuid);
    EXPECT_FALSE(onnx.float16);

    const AiSessionOptions cpu = ncnn.cpuModelOptions();
    EXPECT_EQ(eAiDeviceCpu, cpu.device);
    EXPECT_EQ(ncnn.threads, cpu.threads);
    EXPECT_EQ(std::string(), cpu.cpuModelPath);
    EXPECT_FALSE(cpu.float16);

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

TEST_F(AiRouting, AnNcnnModelWithACounterpartNeverRunsOnTheCpu)
{
    ASSERT_TRUE(InferenceBackend::openvino()->available()) << InferenceBackend::openvino()->unavailableReason();
    AiSessionOptions options = deviceOptions(eAiDeviceCpu);
    options.cpuModelPath = AiTest::modelPath("identity.onnx");

    const std::shared_ptr<InferenceSession> session = InferenceSession::open(AiTest::modelPath("identity.ncnn.param"), options);
    EXPECT_EQ(InferenceBackend::openvino().get(), session->backend().get());
    EXPECT_EQ(options.cpuModelPath, session->modelPath());
    EXPECT_EQ(eAiDeviceCpu, session->device());
    const Tensor in = rampImage(5, 7);
    const Tensor out = session->run(in);
    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_EQ(in.data()[i], out.data()[i]) << "element " << i;
    }
    EXPECT_EQ(session.get(), InferenceSession::open(options.cpuModelPath, options.cpuModelOptions(), InferenceBackend::openvino()).get());
}

TEST_F(AiRouting, AFailedVulkanOpenRunsTheOnnxCounterpartWithOpenvino)
{
    if (!AiTest::haveVulkan()) {
        return;
    }
    AiSessionOptions options = deviceOptions(eAiDeviceVulkan, 0);
    options.threads = 3;
    options.cpuModelPath = AiTest::modelPath("identity.onnx");
    GpuOpenFailure failure;

    const std::shared_ptr<InferenceSession> session = InferenceSession::open(AiTest::modelPath("identity.ncnn.param"), options);
    EXPECT_EQ(InferenceBackend::openvino().get(), session->backend().get());
    EXPECT_EQ(options.cpuModelPath, session->modelPath());
    EXPECT_EQ(eAiDeviceCpu, session->device());
    EXPECT_EQ(3, session->requestedOptions().threads);
    EXPECT_EQ(session.get(), InferenceSession::open(AiTest::modelPath("identity.ncnn.param"), options).get()) << "the fallback is cached";

    options.cpuModelPath.clear();
    const std::shared_ptr<InferenceSession> alone = InferenceSession::open(AiTest::modelPath("identity.ncnn.param"), options);
    EXPECT_EQ(InferenceBackend::ncnn().get(), alone->backend().get()) << "without a counterpart ncnn runs it on the CPU";
    EXPECT_EQ(eAiDeviceCpu, alone->device());
}
