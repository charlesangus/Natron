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
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Ai/InferenceBackend.h"
#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/OpenVinoBackend.h"
#include "Engine/Ai/Tensor.h"
#include "Engine/Ai/TiledInference.h"
#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/RectI.h"
#include "Engine/Settings.h"
#include "Tests/Ai/AiTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

/**
 * @brief An OpenVINO backend, created once, independently of the Preferences "AI Enabled" switch
 * that InferenceBackend::openvino() obeys, so sessions opened through it share the cache.
 **/
const std::shared_ptr<const InferenceBackend>&
openVinoBackend()
{
    static const std::shared_ptr<const InferenceBackend> created = std::make_shared<const OpenVinoBackend>();

    return created;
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

// Values float16 stores exactly, so a float16 round trip is bit-exact.
Tensor
halfExactImage(int64_t height,
               int64_t width)
{
    Tensor t = Tensor::image(1, 3, height, width);

    for (std::size_t i = 0; i < t.size(); ++i) {
        t.data()[i] = 0.0625f * (float)(i % 96) - 3.f;
    }

    return t;
}

std::shared_ptr<InferenceSession>
openOnOpenVino(const char* model,
               int threads = 0)
{
    return InferenceSession::open(AiTest::modelPath(model), AiTest::cpuOptions(threads), openVinoBackend());
}

// Turns Preferences' "AI Enabled" off for the life of the guard.
class DisabledAi {
public:
    DisabledAi()
        : _knob(appPTR->getCurrentSettings()->getKnobByNameAndType<KnobBool>("aiEnabled"))
        , _was(_knob->getValue())
    {
        _knob->setValue(false);
    }

    ~DisabledAi()
    {
        _knob->setValue(_was);
    }

    DisabledAi(const DisabledAi&) = delete;
    DisabledAi& operator=(const DisabledAi&) = delete;

private:
    KnobBoolPtr _knob;
    bool _was;
};

float
sourceValue(int c,
            int x,
            int y)
{
    return 0.01f * (float)x + 0.02f * (float)y + (float)c;
}

AiTilePack
packSource()
{
    return [](const RectI& rect, Tensor& tile) {
        for (int c = 0; c < 3; ++c) {
            for (int row = 0; row < rect.height(); ++row) {
                for (int col = 0; col < rect.width(); ++col) {
                    tile.at(0, c, row, col) = sourceValue(c, rect.x1 + col, rect.y2 - 1 - row);
                }
            }
        }
    };
}

// The first mismatch between the tiled result and the source over roi, or an empty string.
std::string
tileMismatch(const RectI& roi,
             const Tensor& result)
{
    const std::vector<int64_t> shape { 1, 3, (int64_t)roi.height(), (int64_t)roi.width() };
    if (result.shape() != shape) {
        return "wrong result shape";
    }
    for (int c = 0; c < 3; ++c) {
        for (int64_t row = 0; row < shape[2]; ++row) {
            for (int64_t col = 0; col < shape[3]; ++col) {
                const float expected = sourceValue(c, roi.x1 + (int)col, roi.y2 - 1 - (int)row);
                if (std::fabs(expected - result.at(0, c, row, col)) > 1e-5f) {
                    return "channel " + std::to_string(c) + " row " + std::to_string(row) + " column " + std::to_string(col);
                }
            }
        }
    }

    return std::string();
}

} // namespace

TEST(OpenVinoBackendTest, ReportsItselfAndTheCpu)
{
    const std::shared_ptr<const InferenceBackend>& backend = openVinoBackend();

    ASSERT_TRUE(backend->available()) << backend->unavailableReason();
    EXPECT_EQ(0u, backend->name().find("OpenVINO ")) << backend->name();
    EXPECT_EQ(std::vector<AiDeviceEnum> { eAiDeviceCpu }, backend->devices());
    EXPECT_EQ("cpu", backend->deviceGateKey(eAiDeviceCpu, 0));
    const std::vector<std::string> providers = backend->detectedProviders();
    ASSERT_EQ(1u, providers.size());
    EXPECT_EQ(0u, providers[0].find("OpenVINO ")) << providers[0];
    EXPECT_NE(std::string::npos, providers[0].find(" CPU")) << providers[0];
}

TEST(OpenVinoBackendTest, Float32IdentityIsExact)
{
    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    std::shared_ptr<InferenceSession> session = InferenceSession::open(AiTest::modelPath("identity.onnx"), AiTest::cpuOptions(), openVinoBackend());

    ASSERT_TRUE(bool(session));
    EXPECT_EQ(eAiDeviceCpu, session->device());
    ASSERT_EQ(1u, session->inputs().size());
    EXPECT_EQ("image", session->inputs()[0].name);
    EXPECT_FALSE(session->inputs()[0].float16);
    const std::vector<int64_t> declaredShape { 1, 3, -1, -1 };
    EXPECT_EQ(declaredShape, session->inputs()[0].shape);
    ASSERT_EQ(1u, session->outputs().size());
    EXPECT_EQ("output", session->outputs()[0].name);

    const Tensor in = rampImage(7, 5);
    const Tensor out = session->run(in);
    EXPECT_EQ(in.shape(), out.shape());
    EXPECT_EQ(in.values(), out.values());
}

TEST(OpenVinoBackendTest, Scale2MatchesDoublingWithinTolerance)
{
    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    std::shared_ptr<InferenceSession> session = openOnOpenVino("scale2.onnx");
    ASSERT_TRUE(bool(session));
    const Tensor in = rampImage(9, 6);

    const Tensor out = session->run(in);

    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_NEAR(in.data()[i] * 2.f, out.data()[i], 1e-6f) << "element " << i;
    }
}

TEST(OpenVinoBackendTest, Float16IdentityAcceptsHalfPrecisionInputs)
{
    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    std::shared_ptr<InferenceSession> session = openOnOpenVino("identity-fp16.onnx");
    ASSERT_TRUE(bool(session));
    ASSERT_EQ(1u, session->inputs().size());
    EXPECT_TRUE(session->inputs()[0].float16);
    ASSERT_EQ(1u, session->outputs().size());
    const Tensor in = halfExactImage(7, 11);

    const Tensor out = session->run(in);

    EXPECT_EQ(in.shape(), out.shape());
    EXPECT_EQ(in.values(), out.values());
}

TEST(OpenVinoBackendTest, Float16ScaleDoublesHalfPrecisionValues)
{
    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    std::shared_ptr<InferenceSession> session = openOnOpenVino("scale2-fp16.onnx");
    ASSERT_TRUE(bool(session));
    const Tensor in = halfExactImage(5, 8);

    const Tensor out = session->run(in);

    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_EQ(in.data()[i] * 2.f, out.data()[i]) << "element " << i;
    }
}

TEST(OpenVinoBackendTest, TwoTileSizesRunOnOneSessionWithoutReopening)
{
    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    std::shared_ptr<InferenceSession> session = openOnOpenVino("identity.onnx");
    ASSERT_TRUE(bool(session));
    const RectI roi(0, 0, 100, 70);
    std::mutex mutex;
    std::vector<std::vector<int64_t>> seen;
    AiTest::InjectorGuard injector([&mutex, &seen](const InferenceSession&, const std::vector<std::vector<int64_t>>& shapes) {
        std::lock_guard<std::mutex> lock(mutex);
        seen.push_back(shapes.at(0));

        return std::string();
    });
    std::vector<std::vector<int64_t>> afterFirst;

    for (int tile : { 64, 40 }) {
        AiTileSpec spec;
        spec.tile = tile;
        spec.overlap = 8;
        Tensor result;
        AiTileUnpack keep = [&result](const RectI&, const Tensor& whole) {
            result = whole;
        };

        runTiled(session, roi, spec, packSource(), keep);

        EXPECT_EQ(std::string(), tileMismatch(roi, result)) << "tile " << tile;
        if (tile == 64) {
            afterFirst = seen;
        }
    }

    const std::vector<int64_t> big { 1, 3, 64, 64 };
    const std::vector<int64_t> small { 1, 3, 40, 40 };
    EXPECT_NE(std::find(afterFirst.begin(), afterFirst.end(), big), afterFirst.end());
    EXPECT_EQ(std::find(afterFirst.begin(), afterFirst.end(), small), afterFirst.end());
    EXPECT_NE(std::find(seen.begin(), seen.end(), small), seen.end());
    EXPECT_EQ(session.get(), openOnOpenVino("identity.onnx").get());
}

TEST(OpenVinoBackendTest, ConcurrentRunsOnOneSessionMatchSerialRuns)
{
    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    std::shared_ptr<InferenceSession> session = openOnOpenVino("scale2.onnx");
    ASSERT_TRUE(bool(session));
    const int threads = 4;
    const int runsPerThread = 10;
    std::vector<std::future<std::string>> workers;

    for (int t = 0; t < threads; ++t) {
        workers.push_back(std::async(std::launch::async, [session, t, runsPerThread]() {
            for (int r = 0; r < runsPerThread; ++r) {
                Tensor in = rampImage(5 + t, 7 + r % 3);
                for (std::size_t i = 0; i < in.size(); ++i) {
                    in.data()[i] += (float)(t * 10 + r);
                }
                const Tensor out = session->run(in);
                if (out.shape() != in.shape()) {
                    return std::string("wrong shape in thread ") + std::to_string(t);
                }
                for (std::size_t i = 0; i < in.size(); ++i) {
                    if (std::fabs(out.data()[i] - in.data()[i] * 2.f) > 1e-6f) {
                        return std::string("wrong value in thread ") + std::to_string(t) + " run " + std::to_string(r);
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

TEST(OpenVinoBackendTest, AnAbortBeforeTheRunThrowsAiAborted)
{
    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    std::shared_ptr<InferenceSession> session = openOnOpenVino("identity.onnx");
    ASSERT_TRUE(bool(session));

    EXPECT_THROW(session->run(Tensor::image(1, 3, 2, 2), []() { return true; }), AiAborted);
}

TEST(OpenVinoBackendTest, AnAbortStopsARunningModelWithinOneSecond)
{
    typedef std::chrono::steady_clock Clock;

    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    // OpenVINO cannot stop a Loop node mid-way, so this is a chain of 1000 MatMuls, each a point
    // where a cancel takes effect; on a 1024x1024 input the whole chain runs for seconds.
    std::shared_ptr<InferenceSession> session = openOnOpenVino("slow-chain.onnx");
    ASSERT_TRUE(bool(session));
    const Tensor in(std::vector<int64_t> { 1024, 1024 });
    const Clock::time_point start = Clock::now();
    const Clock::time_point abortAt = start + std::chrono::milliseconds(50);
    std::string outcome = "finished";

    try {
        session->run(in, [abortAt]() { return Clock::now() >= abortAt; });
    } catch (const AiAborted&) {
        outcome = "aborted";
    } catch (const std::exception& e) {
        outcome = std::string("failed: ") + e.what();
    }

    EXPECT_EQ("aborted", outcome);
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count(), 1000);
}

TEST(OpenVinoBackendTest, RunsQueueOnTheCpuGateWhileItsCoresAreHeld)
{
    ASSERT_TRUE(openVinoBackend()->available()) << openVinoBackend()->unavailableReason();
    std::shared_ptr<InferenceSession> session = openOnOpenVino("scale2.onnx");
    ASSERT_TRUE(bool(session));
    const std::string gate = openVinoBackend()->deviceGateKey(session->device(), 0);
    ASSERT_EQ("cpu", gate);
    const Tensor in = rampImage(4, 4);
    std::unique_ptr<InferenceBackend::DeviceLock> held(new InferenceBackend::DeviceLock(gate, eAiDeviceCpu, 0, AiAbortPredicate()));
    std::future<Tensor> queued = std::async(std::launch::async, [session, &in]() {
        return session->run(in);
    });
    std::atomic<bool> abort(false);
    std::future<std::string> aborted = std::async(std::launch::async, [session, &in, &abort]() {
        try {
            session->run(in, [&abort]() { return abort.load(); });
        } catch (const AiAborted&) {
            return std::string("aborted");
        }

        return std::string("ran");
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ(std::future_status::timeout, queued.wait_for(std::chrono::seconds(0))) << "the run did not wait for the gate";
    abort = true;
    ASSERT_EQ(std::future_status::ready, aborted.wait_for(std::chrono::seconds(10)));
    EXPECT_EQ("aborted", aborted.get());

    held.reset();
    ASSERT_EQ(std::future_status::ready, queued.wait_for(std::chrono::seconds(30)));
    const Tensor out = queued.get();
    ASSERT_EQ(in.shape(), out.shape());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ASSERT_NEAR(in.data()[i] * 2.f, out.data()[i], 1e-6f) << "element " << i;
    }
}

TEST(OpenVinoBackendTest, DisablingAiMakesTheSharedBackendUnavailable)
{
    {
        AiTest::EnabledAi enabled;
        const std::shared_ptr<const InferenceBackend> on = InferenceBackend::openvino();

        EXPECT_TRUE(on->available()) << on->unavailableReason();
    }
    DisabledAi disabled;
    const std::shared_ptr<const InferenceBackend> off = InferenceBackend::openvino();

    EXPECT_FALSE(off->available());
    EXPECT_EQ(std::string(InferenceBackend::disabledReason()), off->unavailableReason());
    EXPECT_TRUE(off->name().empty());
    EXPECT_TRUE(off->detectedProviders().empty());
    EXPECT_THROW(InferenceSession::open(AiTest::modelPath("identity.onnx"), AiTest::cpuOptions(), off), AiError);
}
