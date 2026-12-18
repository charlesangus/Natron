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
#include <cstdio>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/Image.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScheduler.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

constexpr int kFirstFrame = 1;
constexpr int kPlaybackFrames = 24;
constexpr int kFramesInFlight = 4;
constexpr double kBlurSize = 24.;
// A case stops repeating once it has spent this long, so the whole test fits its budget on a slow runner.
constexpr double kCaseBudgetMs = 9000.;
constexpr int kMaxRuns = 5;

struct Size {
    int width;
    int height;
};

const Size k2K = { 2048, 1080 };
const Size k4K = { 4096, 2160 };

double
nowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double
peakRssMb()
{
    std::ifstream status("/proc/self/status");
    std::string line;

    while (std::getline(status, line)) {
        if (line.compare(0, 6, "VmHWM:") == 0) {
            return std::stod(line.substr(6)) / 1024.;
        }
    }

    return 0.;
}

double
cacheMb()
{
    return (double)appPTR->getCachesTotalMemorySize() / (1024. * 1024.);
}

// One frame of `node` over `roi` as a frame of tasks the RenderScheduler runs, the way a writer or the viewer
// hands it over. Callable from several threads at once.
bool
renderFrame(const NodePtr& node,
            double time,
            const RectI& roi)
{
    const ViewIdx view(0);
    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(false, 0);
    RenderStatsPtr stats = std::make_shared<RenderStats>(false);
    ParallelRenderArgsSetter frameRenderArgs(time,
                                             view,
                                             true /*isRenderUserInteraction*/,
                                             false /*isSequential*/,
                                             abortInfo,
                                             node,
                                             0 /*textureIndex*/,
                                             node->getApp()->getTimeLine().get(),
                                             NodePtr(),
                                             false /*isAnalysis*/,
                                             false /*draftMode*/,
                                             stats);
    const RectD canonicalWindow = roi.toCanonical_noClipping(0, node->getEffectInstance()->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
    std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();

    if (EffectInstance::computeRequestPass(time, view, 0 /*mipmapLevel*/, canonicalWindow, node, *request) == eStatusFailed) {
        return false;
    }
    frameRenderArgs.updateNodesRequest(*request);
    FrameRenderContextPtr context = FrameRenderContext::createFromSetter(frameRenderArgs, abortInfo, stats, time, view);
    context->setRequest(request);
    FrameGraph graph = RenderScheduler::buildGraph(context, node, time, view, 0 /*mipmapLevel*/);
    if (graph.tasks.empty()) {
        return false;
    }
    FrameFuturePtr future = appPTR->getRenderScheduler()->submit(context, std::move(graph), RenderScheduler::Priority::Interactive);
    if (future->wait() != EffectInstance::eRenderRoIRetCodeOk) {
        return false;
    }

    return !future->getRootPlanes().empty();
}

std::string
jsonEscaped(const std::string& text)
{
    std::string out;

    for (char c : text) {
        if ((c == '"') || (c == '\\')) {
            out += '\\';
        }
        out += c;
    }

    return out;
}

void
printHost()
{
    std::ifstream cpuinfo("/proc/cpuinfo");
    std::string line;
    std::string model = "unknown";

    while (std::getline(cpuinfo, line)) {
        if (line.compare(0, 10, "model name") == 0) {
            const std::size_t colon = line.find(':');
            if (colon != std::string::npos) {
                const std::size_t first = line.find_first_not_of(" \t", colon + 1);
                model = (first == std::string::npos) ? std::string() : line.substr(first);
            }
            break;
        }
    }
    std::cout << "BENCH_HOST {\"cpu\": \"" << jsonEscaped(model) << "\", \"cores\": " << std::thread::hardware_concurrency() << "}"
              << std::endl;
}

// A box blur of a fixed 2K four-channel image in plain C++ on this thread, which no engine or cache change touches:
// the cache cases are compared across runners relative to it.
bool
calibrationWorkload()
{
    constexpr int kRadius = 12;
    const int width = k2K.width;
    const int height = k2K.height;
    const int channels = 4;
    std::vector<float> source((std::size_t)width * height * channels);
    std::vector<float> horizontal(source.size());
    std::vector<float> result(source.size());

    for (std::size_t i = 0; i < source.size(); ++i) {
        source[i] = (float)((i * 2654435761u) % 1024u) / 1024.f;
    }
    const float norm = 1.f / (float)(2 * kRadius + 1);
    for (int y = 0; y < height; ++y) {
        const float* row = &source[(std::size_t)y * width * channels];
        float* out = &horizontal[(std::size_t)y * width * channels];
        for (int x = 0; x < width; ++x) {
            for (int c = 0; c < channels; ++c) {
                float sum = 0.f;
                for (int k = -kRadius; k <= kRadius; ++k) {
                    const int sx = std::min(std::max(x + k, 0), width - 1);
                    sum += row[sx * channels + c];
                }
                out[x * channels + c] = sum * norm;
            }
        }
    }
    for (int y = 0; y < height; ++y) {
        float* out = &result[(std::size_t)y * width * channels];
        for (int x = 0; x < width * channels; ++x) {
            float sum = 0.f;
            for (int k = -kRadius; k <= kRadius; ++k) {
                const int sy = std::min(std::max(y + k, 0), height - 1);
                sum += horizontal[(std::size_t)sy * width * channels + x];
            }
            out[x] = sum * norm;
        }
    }
    double checksum = 0.;
    for (float v : result) {
        checksum += v;
    }

    // The result depends on every pixel, so the compiler cannot drop the loops.
    return checksum > 0.;
}

double
median(std::vector<double> values)
{
    std::sort(values.begin(), values.end());
    const std::size_t n = values.size();

    return (n % 2) ? values[n / 2] : 0.5 * (values[n / 2 - 1] + values[n / 2]);
}

} // namespace

class TrimapPublishBenchTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
        BaseTest::TearDown();
    }

    // Constant -> Blur -> Grade over `size`; the Grade, whose output is what gets rendered.
    NodePtr createChain(const Size& size)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);
        NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
        NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE), PLUGIN_MAJOR_NATRON_GRADE);

        EXPECT_TRUE(constant && blur && grade);
        if (!constant || !blur || !grade) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValue(constant, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentSize)));
        EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamBottomLeft, { 0., 0. }));
        EXPECT_TRUE(setKnobValues(constant, kNativeGeneratorParamSize, { (double)size.width, (double)size.height }));
        EXPECT_TRUE(setKnobValues(constant, kConstantParamColor, { 0.25, 0.5, 0.75, 1. }));
        KnobIntPtr range = std::dynamic_pointer_cast<KnobInt>(constant->getKnobByName(kNativeGeneratorParamFrameRange));
        EXPECT_TRUE(bool(range));
        if (range) {
            range->setValue(kFirstFrame, ViewSpec::all(), 0);
            range->setValue(kFirstFrame + kPlaybackFrames - 1, ViewSpec::all(), 1);
        }
        EXPECT_TRUE(setKnobValues(blur, kBlurParamSize, { kBlurSize, kBlurSize }));
        EXPECT_TRUE(setKnobValues(blur, kBlurParamCropToFormat, { 0. }));
        EXPECT_TRUE(setKnobValues(grade, kGradeParamGamma, { 1.2, 1.2, 1.2, 1.2 }));
        connectNodes(constant, blur, 0, true);
        connectNodes(blur, grade, 0, true);

        return grade;
    }

    // Runs `body` up to kMaxRuns times, `prepare` before each, and prints one BENCH line. `body` returns whether
    // every render succeeded.
    void runCase(const std::string& name,
                 const std::function<void()>& prepare,
                 const std::function<bool()>& body)
    {
        std::vector<double> times;
        double spent = 0.;
        double cacheAfter = 0.;
        bool ok = true;

        while ((int)times.size() < kMaxRuns && (times.empty() || spent < kCaseBudgetMs)) {
            prepare();
            const double start = nowMs();
            ok = body() && ok;
            const double elapsed = nowMs() - start;
            cacheAfter = cacheMb();
            times.push_back(elapsed);
            spent += elapsed;
        }
        EXPECT_TRUE(ok) << name << ": a render did not succeed";
        std::ostringstream line;
        line << std::fixed << std::setprecision(2) << "BENCH {\"case\": \"" << name << "\", \"median_ms\": " << median(times)
             << ", \"min_ms\": " << *std::min_element(times.begin(), times.end()) << ", \"runs\": " << times.size()
             << ", \"peak_rss_mb\": " << peakRssMb() << ", \"cache_mb\": " << cacheAfter << "}";
        std::cout << line.str() << std::endl;
        appPTR->clearAllCaches();
    }

    void coldCase(const std::string& name,
                  const Size& size)
    {
        const NodePtr root = createChain(size);
        ASSERT_TRUE(bool(root));
        const RectI roi(0, 0, size.width, size.height);
        runCase(name, []() { appPTR->clearAllCaches(); }, [&]() { return renderFrame(root, kFirstFrame, roi); });
    }
};

TEST_F(TrimapPublishBenchTest, CpuRenderPathCost)
{
    GpuPlacementOffGuard cpuOnly;
    DisableUnreachableRAMPurging noPurge;

    printHost();
    runCase("calibration", []() {}, []() { return calibrationWorkload(); });
    coldCase("cold_chain_2k", k2K);
    coldCase("cold_chain_4k", k4K);
    appPTR->clearAllCaches();

    {
        const NodePtr root = createChain(k2K);
        ASSERT_TRUE(bool(root));
        const RectI roi(0, 0, k2K.width, k2K.height);
        ASSERT_TRUE(renderFrame(root, kFirstFrame, roi));
        runCase("warm_rerender_2k", []() {}, [&]() { return renderFrame(root, kFirstFrame, roi); });
    }

    {
        const NodePtr root = createChain(k2K);
        ASSERT_TRUE(bool(root));
        const RectI roi(0, 0, k2K.width, k2K.height);
        runCase("concurrent_same_key_2k", []() { appPTR->clearAllCaches(); }, [&]() {
                    std::atomic<int> failures(0);
                    std::vector<std::thread> threads;
                    for (int i = 0; i < 2; ++i) {
                        threads.push_back(std::thread([&]() {
                            if (!renderFrame(root, kFirstFrame, roi)) {
                                ++failures;
                            }
                        }));
                    }
                    for (std::size_t i = 0; i < threads.size(); ++i) {
                        threads[i].join();
                    }

                    return failures.load() == 0; });
    }

    {
        const NodePtr root = createChain(k2K);
        ASSERT_TRUE(bool(root));
        const RectI roi(0, 0, k2K.width, k2K.height);
        runCase("playback_24_frames_2k", []() { appPTR->clearAllCaches(); }, [&]() {
                    std::atomic<int> nextFrame(0);
                    std::atomic<int> failures(0);
                    std::vector<std::thread> threads;
                    for (int i = 0; i < kFramesInFlight; ++i) {
                        threads.push_back(std::thread([&]() {
                            for (int f = nextFrame++; f < kPlaybackFrames; f = nextFrame++) {
                                if (!renderFrame(root, kFirstFrame + f, roi)) {
                                    ++failures;
                                }
                            }
                        }));
                    }
                    for (std::size_t i = 0; i < threads.size(); ++i) {
                        threads[i].join();
                    }

                    return failures.load() == 0; });
    }
}
