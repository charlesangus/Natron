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

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include <boost/archive/binary_iarchive.hpp>
#include <boost/archive/binary_oarchive.hpp>

#include "Engine/FrameEntrySerialization.h"
#include "Engine/FrameKey.h"
#include "Engine/Icc/IccCube.h"
#include "Engine/Icc/IccProfile.h"
#include "Engine/Icc/IccTransform.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Lut.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RenderContext.h"
#include "Engine/TextureRect.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Engine/ViewerProcess.h"
#include "IccTestProfiles.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kStudioURI = "ocio://studio-config-v4.0.0_aces-v2.0_ocio-v2.5";
const char* const kWorkingSpace = "ACEScg";
const char* const kDisplay = "sRGB - Display";
const char* const kSDRView = "ACES 2.0 - SDR 100 nits (Rec.709)";

FrameKey
makeKey(U64 displayTransformHash,
        bool useShaders,
        U64 processKey = 0)
{
    std::vector<std::string> channels;
    channels.push_back("R");
    channels.push_back("G");
    channels.push_back("B");
    channels.push_back("A");
    ImageLayerDesc layer(kNatronColorLayerID, channels);

    return FrameKey(NULL,
                    10,
                    1234,
                    1.5,
                    0.75,
                    displayTransformHash,
                    useShaders ? 32 : 8,
                    4,
                    ViewIdx(0),
                    TextureRect(0, 0, 64, 64, 1, 1.),
                    0,
                    "Source",
                    layer,
                    "rgba.A",
                    useShaders,
                    false,
                    processKey);
}

class ViewerDisplayTransformOCIO
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        std::string error;
        ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, _cm.load(kStudioURI, std::string(), &error)) << error;
        _cm.setWorkingSpace(kWorkingSpace);
    }

    ProjectColorManagement::DisplayProcessorPtr processor(const std::string& view,
                                                          const std::string& look = std::string())
    {
        std::string error;
        ProjectColorManagement::DisplayProcessorPtr p = _cm.getDisplayProcessor(kWorkingSpace, kDisplay, view, look, &error);
        EXPECT_TRUE(p != nullptr) << error;

        return p;
    }

    ProjectColorManagement _cm;
};

void
fillGray(std::vector<float>* rgba,
         float value,
         float alpha)
{
    for (std::size_t i = 0; i < rgba->size(); i += 4) {
        (*rgba)[i] = value;
        (*rgba)[i + 1] = value;
        (*rgba)[i + 2] = value;
        (*rgba)[i + 3] = alpha;
    }
}

int
displayCodeValue(const ProjectColorManagement::DisplayProcessor& p,
                 float linear,
                 ViewerDisplayOutputEnum output = eViewerDisplayOutputEightBit)
{
    float rgba[4] = { linear, linear, linear, 1.f };
    applyViewerDisplayTransform(p, rgba, 1, 1., 0., 1., output);

    return Color::floatToInt<256>(rgba[1]);
}

std::vector<float>
eightBitAccuracyColors()
{
    std::vector<float> rgba;
    for (int i = 0; i <= 200; ++i) {
        const float v = std::exp2(-12.f + 20.f * i / 200.f);
        rgba.insert(rgba.end(), { v, v, v, 1.f });
    }
    for (int r = 0; r < 17; ++r) {
        for (int g = 0; g < 17; ++g) {
            for (int b = 0; b < 17; ++b) {
                rgba.insert(rgba.end(), { std::exp2(-9.f + 13.f * r / 16.f), std::exp2(-9.f + 13.f * g / 16.f), std::exp2(-9.f + 13.f * b / 16.f), 1.f });
            }
        }
    }
    const float outOfRange[] = { -1.f, -0.01f, 0.f, 1e-4f, 0.18f, 1.f, 16.f, 300.f, 1e5f };
    for (float a : outOfRange) {
        for (float b : outOfRange) {
            rgba.insert(rgba.end(), { a, b, 0.18f, 1.f });
        }
    }

    return rgba;
}

IccProfile::Ptr
syntheticMonitor()
{
    QString error;
    const IccProfile::Ptr monitor = IccProfile::fromBytes(IccTestProfiles::monitorRgb(), QString::fromLatin1("monitor.icc"), &error);
    EXPECT_TRUE(monitor != nullptr) << error.toStdString();

    return monitor;
}

ProjectColorManagement::DisplayTail::Ptr
monitorTail(const IccProfile::Ptr& monitor,
            int gridSize)
{
    IccCube::Description description;
    description.content = IccCube::eContentMonitor;
    description.input = IccTransform::wideContainer();
    description.monitor.profile = monitor;
    description.gridSize = gridSize;
    QString bakeError;
    ProjectColorManagement::DisplayTail::Monitor tailMonitor;
    tailMonitor.cube = IccCube::bake(description, nullptr, &bakeError);
    EXPECT_TRUE(tailMonitor.cube != nullptr) << bakeError.toStdString();
    std::string error;
    const ProjectColorManagement::DisplayTail::Ptr tail = ProjectColorManagement::DisplayTail::create(description.input, IccCube::Ptr(), tailMonitor, &error);
    EXPECT_TRUE(tail != nullptr) << error;

    return tail;
}

// Values the sRGB display can show: greys and colours near them, in the working space.
std::vector<float>
sceneColors()
{
    std::vector<float> rgba;
    for (int i = 0; i <= 20; ++i) {
        const float v = 0.05f * i;
        rgba.insert(rgba.end(), { v, v, v, 1.f, 0.4f * v + 0.2f, 0.3f, 0.5f - 0.4f * v, 1.f });
    }

    return rgba;
}

// The display values \p rgba holds, sRGB-encoded, converted to the monitor by lcms2 directly.
std::vector<float>
directToMonitor(const IccProfile::Ptr& monitor,
                const std::vector<float>& rgba)
{
    IccTransform::Step step;
    step.profile = monitor;
    QString error;
    const IccTransform::Ptr direct = IccTransform::toMonitor(IccProfile::builtin(IccProfile::eBuiltinSRGB), step, &error);
    EXPECT_TRUE(direct != nullptr) << error.toStdString();
    std::vector<float> out = rgba;
    if (!direct) {
        return out;
    }
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
        float rgb[3] = { std::min(std::max(rgba[i], 0.f), 1.f), std::min(std::max(rgba[i + 1], 0.f), 1.f), std::min(std::max(rgba[i + 2], 0.f), 1.f) };
        direct->apply(rgb, rgb, 1);
        out[i] = rgb[0];
        out[i + 1] = rgb[1];
        out[i + 2] = rgb[2];
    }

    return out;
}

float
largestDifference(const std::vector<float>& a,
                  const std::vector<float>& b)
{
    float worst = 0.f;
    for (std::size_t i = 0; i < a.size(); ++i) {
        worst = std::max(worst, std::abs(a[i] - b[i]));
    }

    return worst;
}

} // namespace

TEST_F(ViewerDisplayTransformOCIO, SDRViewMatchesTheMeasuredCodeValue)
{
    ProjectColorManagement::DisplayProcessorPtr p = processor(kSDRView);
    ASSERT_TRUE(p && p->cpu);
    EXPECT_NEAR(89, displayCodeValue(*p, 0.18f), 1);
    EXPECT_NEAR(89, displayCodeValue(*p, 0.18f, eViewerDisplayOutputExact), 1);
}

TEST_F(ViewerDisplayTransformOCIO, UnToneMappedAndRawViews)
{
    ProjectColorManagement::DisplayProcessorPtr untoned = processor("Un-tone-mapped");
    ProjectColorManagement::DisplayProcessorPtr raw = processor("Raw");
    ASSERT_TRUE(untoned && raw);
    EXPECT_NEAR(118, displayCodeValue(*untoned, 0.18f), 1);
    EXPECT_NEAR(46, displayCodeValue(*raw, 0.18f), 1);
}

TEST_F(ViewerDisplayTransformOCIO, EightBitOutputStaysWithinOneCodeValue)
{
    const char* const views[] = { kSDRView, "Un-tone-mapped", "Raw" };
    for (const char* view : views) {
        ProjectColorManagement::DisplayProcessorPtr p = processor(view);
        ASSERT_TRUE(p && p->cpu);

        const std::vector<float> input = eightBitAccuracyColors();
        std::vector<float> exact = input;
        std::vector<float> eightBit = input;
        const int width = (int)input.size() / 4;
        applyViewerDisplayTransform(*p, &exact[0], width, 1., 0., 1., eViewerDisplayOutputExact);
        applyViewerDisplayTransform(*p, &eightBit[0], width, 1., 0., 1., eViewerDisplayOutputEightBit);
        int worst = 0;
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (i % 4 == 3) {
                EXPECT_EQ(input[i], eightBit[i]);
                continue;
            }
            const int diff = std::abs(Color::floatToInt<256>(exact[i]) - Color::floatToInt<256>(eightBit[i]));
            EXPECT_LE(diff, 1) << view << " input (" << input[i / 4 * 4] << ", " << input[i / 4 * 4 + 1] << ", " << input[i / 4 * 4 + 2] << ")";
            worst = std::max(worst, diff);
        }
        std::cout << "[ViewerDisplayTransform] 8-bit output through " << view << " differs by at most " << worst << " code value" << std::endl;

        float gammaExact[8] = { 0.18f, 0.18f, 0.18f, 1.f, 0.02f, 0.5f, 3.f, 1.f };
        float gammaEightBit[8] = { 0.18f, 0.18f, 0.18f, 1.f, 0.02f, 0.5f, 3.f, 1.f };
        applyViewerDisplayTransform(*p, gammaExact, 2, 1., 0., 2.2, eViewerDisplayOutputExact);
        applyViewerDisplayTransform(*p, gammaEightBit, 2, 1., 0., 2.2, eViewerDisplayOutputEightBit);
        for (int i = 0; i < 8; ++i) {
            EXPECT_EQ(gammaExact[i], gammaEightBit[i]) << view << " gamma 2.2, index " << i;
        }
    }
}

TEST_F(ViewerDisplayTransformOCIO, ACustomConfigFileAlwaysRunsTheExactProcessorForEightBitOutput)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string path = (tmp.path() + QString::fromUtf8("/studio-copy.ocio")).toStdString();
    {
        std::ofstream out(path.c_str());
        _cm.getConfig()->serialize(out);
        ASSERT_TRUE(out.good());
    }

    ProjectColorManagement custom;
    std::string error;
    ASSERT_EQ(ProjectColorManagement::eLoadErrorNone, custom.load(path, std::string(), &error)) << error;
    custom.setWorkingSpace(kWorkingSpace);

    ProjectColorManagement::DisplayProcessorPtr builtin = processor(kSDRView);
    ProjectColorManagement::DisplayProcessorPtr fromFile = custom.getDisplayProcessor(kWorkingSpace, kDisplay, kSDRView, std::string(), &error);
    ASSERT_TRUE(builtin && builtin->cpu);
    ASSERT_TRUE(fromFile && fromFile->cpu) << error;
    EXPECT_TRUE(builtin->eightBitLutAllowed);
    EXPECT_FALSE(fromFile->eightBitLutAllowed);

    const std::vector<float> input = eightBitAccuracyColors();
    std::vector<float> exact = input;
    std::vector<float> eightBit = input;
    const int width = (int)input.size() / 4;
    applyViewerDisplayTransform(*fromFile, &exact[0], width, 1., 0., 1., eViewerDisplayOutputExact);
    applyViewerDisplayTransform(*fromFile, &eightBit[0], width, 1., 0., 1., eViewerDisplayOutputEightBit);
    for (std::size_t i = 0; i < input.size(); ++i) {
        ASSERT_EQ(exact[i], eightBit[i]) << "index " << i;
    }
}

TEST_F(ViewerDisplayTransformOCIO, GainTwoEqualsOneStopOfExposure)
{
    ProjectColorManagement::DisplayProcessorPtr p = processor(kSDRView);
    ASSERT_TRUE(p != nullptr);

    OCIO_NAMESPACE::ConstConfigRcPtr config = _cm.getConfig();
    OCIO_NAMESPACE::DisplayViewTransformRcPtr displayView = OCIO_NAMESPACE::DisplayViewTransform::Create();
    displayView->setSrc(kWorkingSpace);
    displayView->setDisplay(kDisplay);
    displayView->setView(kSDRView);
    OCIO_NAMESPACE::ExposureContrastTransformRcPtr exposure = OCIO_NAMESPACE::ExposureContrastTransform::Create();
    exposure->setStyle(OCIO_NAMESPACE::EXPOSURE_CONTRAST_LINEAR);
    exposure->setExposure(1.);
    OCIO_NAMESPACE::LegacyViewingPipelineRcPtr pipeline = OCIO_NAMESPACE::LegacyViewingPipeline::Create();
    pipeline->setDisplayViewTransform(displayView);
    pipeline->setLinearCC(exposure);
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr reference = pipeline->getProcessor(config)->getDefaultCPUProcessor();

    const float inputs[3] = { 0.05f, 0.18f, 0.6f };
    for (int i = 0; i < 3; ++i) {
        float expected[4] = { inputs[i], inputs[i], inputs[i], 1.f };
        reference->applyRGBA(expected);
        float actual[4] = { inputs[i], inputs[i], inputs[i], 1.f };
        applyViewerDisplayTransform(*p, actual, 1, 2., 0., 1.);
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(expected[c], actual[c], 1e-4) << "input " << inputs[i] << " channel " << c;
        }
    }
}

TEST_F(ViewerDisplayTransformOCIO, OffsetIsAddedBeforeTheProcessor)
{
    ProjectColorManagement::DisplayProcessorPtr p = processor(kSDRView);
    ASSERT_TRUE(p != nullptr);

    float withOffset[4] = { 0.18f, 0.18f, 0.18f, 1.f };
    applyViewerDisplayTransform(*p, withOffset, 1, 1., 0.1, 1.);
    float shifted[4] = { 0.28f, 0.28f, 0.28f, 1.f };
    applyViewerDisplayTransform(*p, shifted, 1, 1., 0., 1.);
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(shifted[c], withOffset[c], 1e-5);
    }

    float unshifted[4] = { 0.18f, 0.18f, 0.18f, 1.f };
    applyViewerDisplayTransform(*p, unshifted, 1, 1., 0., 1.);
    EXPECT_GT(withOffset[0], unshifted[0] + 1e-3);
}

TEST_F(ViewerDisplayTransformOCIO, GammaIsAppliedAfterTheProcessorAndThresholdsAtZero)
{
    ProjectColorManagement::DisplayProcessorPtr raw = processor("Raw");
    ProjectColorManagement::DisplayProcessorPtr sdr = processor(kSDRView);
    ASSERT_TRUE(raw && sdr);

    float rgba[12] = { 0.5f, 0.99f, 1.f, 0.25f,
                       1.f, 2.f, 0.f, 0.75f,
                       -1.f, 0.f, 1.5f, 1.f };
    applyViewerDisplayTransform(*raw, rgba, 3, 1., 0., 0.);
    const float expectedThreshold[12] = { 0.f, 0.f, 1.f, 0.25f,
                                          1.f, 1.f, 0.f, 0.75f,
                                          0.f, 0.f, 1.f, 1.f };
    for (int i = 0; i < 12; ++i) {
        EXPECT_EQ(expectedThreshold[i], rgba[i]) << "index " << i;
    }

    float squared[4] = { 0.25f, 0.25f, 0.25f, 0.5f };
    applyViewerDisplayTransform(*raw, squared, 1, 1., 0., 2.);
    EXPECT_NEAR(0.5f, squared[0], 1e-5);
    EXPECT_EQ(0.5f, squared[3]);

    float display[4] = { 0.18f, 0.18f, 0.18f, 1.f };
    applyViewerDisplayTransform(*sdr, display, 1, 1., 0., 1.);
    float withGamma[4] = { 0.18f, 0.18f, 0.18f, 1.f };
    applyViewerDisplayTransform(*sdr, withGamma, 1, 1., 0., 2.2);
    EXPECT_NEAR(std::pow(display[0], 1.f / 2.2f), withGamma[0], 1e-5);
}

TEST_F(ViewerDisplayTransformOCIO, AlphaIsUntouched)
{
    ProjectColorManagement::DisplayProcessorPtr p = processor(kSDRView);
    ASSERT_TRUE(p != nullptr);

    float rgba[8] = { 0.18f, 0.18f, 0.18f, 0.3f,
                      4.f, 0.01f, 0.5f, 0.f };
    applyViewerDisplayTransform(*p, rgba, 2, 3., 0.2, 1.5);
    EXPECT_EQ(0.3f, rgba[3]);
    EXPECT_EQ(0.f, rgba[7]);
}

TEST_F(ViewerDisplayTransformOCIO, DifferentViewsGiveDifferentFrameKeys)
{
    ProjectColorManagement::DisplayProcessorPtr sdr = processor(kSDRView);
    ProjectColorManagement::DisplayProcessorPtr untoned = processor("Un-tone-mapped");
    ProjectColorManagement::DisplayProcessorPtr sdrAgain = processor(kSDRView);
    ASSERT_TRUE(sdr && untoned && sdrAgain);

    EXPECT_NE(sdr->cacheHash, untoned->cacheHash);
    EXPECT_EQ(sdr->cacheHash, sdrAgain->cacheHash);
    EXPECT_NE(makeKey(sdr->cacheHash, false).getHash(), makeKey(untoned->cacheHash, false).getHash());

    ProjectColorManagement::DisplayProcessorPtr withLook = processor(kSDRView, "ACES 1.3 Reference Gamut Compression");
    ASSERT_TRUE(withLook != nullptr);
    EXPECT_NE(sdr->cacheHash, withLook->cacheHash);
}

// Display Encoded draws the process output through the no-op processor: only gain and gamma move it.
TEST_F(ViewerDisplayTransformOCIO, DisplayEncodedSkipsTheViewAndKeepsGamma)
{
    const ProjectColorManagement::DisplayProcessorPtr noOp = ProjectColorManagement::getNoOpDisplayProcessor();
    ProjectColorManagement::DisplayProcessorPtr sdr = processor(kSDRView);
    ASSERT_TRUE(noOp && sdr);
    EXPECT_NE(noOp->cacheHash, sdr->cacheHash);

    float rgba[8] = { 0.18f, 0.5f, 2.f, 0.3f,
                      -0.25f, 0.f, 1.f, 1.f };
    const float expected[8] = { 0.18f, 0.5f, 2.f, 0.3f,
                                -0.25f, 0.f, 1.f, 1.f };
    applyViewerDisplayTransform(*noOp, rgba, 2, 1., 0., 1.);
    for (int i = 0; i < 8; ++i) {
        EXPECT_EQ(expected[i], rgba[i]) << "index " << i;
    }

    float withGamma[4] = { 0.25f, 0.25f, 0.25f, 0.5f };
    applyViewerDisplayTransform(*noOp, withGamma, 1, 1., 0., 2.);
    EXPECT_NEAR(0.5f, withGamma[0], 1e-5);
    EXPECT_EQ(0.5f, withGamma[3]);

    float viewed[4] = { 0.18f, 0.18f, 0.18f, 1.f };
    applyViewerDisplayTransform(*sdr, viewed, 1, 1., 0., 1.);
    EXPECT_GT(std::abs(viewed[0] - 0.18f), 1e-3);
}

TEST_F(ViewerDisplayTransformOCIO, FullHDFrameTiming)
{
    ProjectColorManagement::DisplayProcessorPtr p = processor(kSDRView);
    ASSERT_TRUE(p != nullptr);

    const int width = 1920;
    const int height = 1080;
    std::vector<float> frame(4 * width * height);
    fillGray(&frame, 0.18f, 1.f);

    const int nThreads = std::max(1, (int)std::thread::hardware_concurrency());
    const auto timeFrame = [&](ViewerDisplayOutputEnum output) {
        fillGray(&frame, 0.18f, 1.f);
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        std::vector<std::thread> threads;
        for (int t = 0; t < nThreads; ++t) {
            threads.push_back(std::thread([&, t]() {
                for (int y = t; y < height; y += nThreads) {
                    applyViewerDisplayTransform(*p, &frame[4 * width * y], width, 1., 0., 1., output);
                }
            }));
        }
        for (std::size_t t = 0; t < threads.size(); ++t) {
            threads[t].join();
        }

        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };

    const double exactMs = timeFrame(eViewerDisplayOutputExact);
    EXPECT_NEAR(89, Color::floatToInt<256>(frame[4 * (width * (height / 2) + width / 2)]), 1);

    float warmUp[4] = { 0.18f, 0.18f, 0.18f, 1.f };
    const std::chrono::steady_clock::time_point bakeStart = std::chrono::steady_clock::now();
    applyViewerDisplayTransform(*p, warmUp, 1, 1., 0., 1., eViewerDisplayOutputEightBit);
    const double bakeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bakeStart).count();

    const double ms = timeFrame(eViewerDisplayOutputEightBit);
    EXPECT_NEAR(89, Color::floatToInt<256>(frame[4 * (width * (height / 2) + width / 2)]), 1);

    std::cout << "[ViewerDisplayTransform] 1920x1080 through " << kSDRView << " on " << nThreads
              << " threads: " << ms << " ms for 8-bit output (" << exactMs << " ms exact, "
              << bakeMs << " ms to build the 8-bit LUT)" << std::endl;
    RecordProperty("FullHDFrameMilliseconds", (int)ms);
    RecordProperty("FullHDFrameExactMilliseconds", (int)exactMs);
}

TEST(ViewerDisplayTransform, FrameKeyHashDependsOnTransformWithoutShaders)
{
    FrameKey a = makeKey(0x1111, false);
    FrameKey b = makeKey(0x2222, false);
    FrameKey c = makeKey(0x1111, false);

    EXPECT_NE(a.getHash(), b.getHash());
    EXPECT_FALSE(a == b);
    EXPECT_EQ(a.getHash(), c.getHash());
    EXPECT_TRUE(a == c);
}

TEST(ViewerDisplayTransform, FrameKeyHashIgnoresTransformWithShaders)
{
    FrameKey a = makeKey(0x1111, true);
    FrameKey b = makeKey(0x2222, true);

    EXPECT_EQ(a.getHash(), b.getHash());
    EXPECT_TRUE(a == b);
}

// Each side of a wipe keys its texture by the process it is drawn through.
TEST(ViewerDisplayTransform, DifferentProcessesGiveDifferentFrameKeys)
{
    for (bool shaders : { false, true }) {
        const FrameKey a = makeKey(0x1111, shaders, 0xaaaa);
        const FrameKey b = makeKey(0x1111, shaders, 0xbbbb);
        const FrameKey aAgain = makeKey(0x1111, shaders, 0xaaaa);

        EXPECT_NE(a.getHash(), b.getHash()) << "shaders " << shaders;
        EXPECT_FALSE(a == b);
        EXPECT_FALSE(a.hasTheDisplaySettingsOf(b));
        EXPECT_EQ(a.getHash(), aAgain.getHash());
        EXPECT_TRUE(a == aAgain);
    }
}

TEST(ViewerDisplayTransform, NoProcessKeepsTheKeyOfAViewerWithout)
{
    const FrameKey without = makeKey(0x1111, false);
    const FrameKey zero = makeKey(0x1111, false, 0);

    EXPECT_EQ(0U, without.getProcessKey());
    EXPECT_EQ(without.getHash(), zero.getHash());
    EXPECT_TRUE(without == zero);
    EXPECT_NE(without.getHash(), makeKey(0x1111, false, 1).getHash());
}

// With Gain before the process the gain is in the process's pixels, so it re-keys the process
// even when shaders apply the rest of the display.
TEST(ViewerDisplayTransform, AGainBeforeTheProcessChangesTheProcessContext)
{
    const RenderContextPtr one = ViewerProcess::buildRenderContext(RenderContextPtr(), NodePtr(), 7, true, 1.5);
    const RenderContextPtr two = ViewerProcess::buildRenderContext(RenderContextPtr(), NodePtr(), 7, true, 2.);
    const RenderContextPtr after = ViewerProcess::buildRenderContext(RenderContextPtr(), NodePtr(), 7, false, 2.);
    const RenderContextPtr afterOther = ViewerProcess::buildRenderContext(RenderContextPtr(), NodePtr(), 7, false, 3.);
    ASSERT_TRUE(one && two && after && afterOther);

    EXPECT_NE(one->hash(), two->hash());
    EXPECT_EQ(after->hash(), afterOther->hash());
    EXPECT_NE(makeKey(0x1111, true, one->hash()).getHash(), makeKey(0x1111, true, two->hash()).getHash());
}

TEST(ViewerDisplayTransform, FrameKeyRoundTripsThroughSerialization)
{
    FrameKey original = makeKey(0x123456789abcdef0ULL, false, 0x0fedcba987654321ULL);

    std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
    {
        boost::archive::binary_oarchive oArchive(stream);
        oArchive << original;
    }

    FrameKey restored;
    {
        boost::archive::binary_iarchive iArchive(stream);
        iArchive >> restored;
    }

    EXPECT_EQ(original.getDisplayTransformHash(), restored.getDisplayTransformHash());
    EXPECT_EQ(original.getProcessKey(), restored.getProcessKey());
    EXPECT_TRUE(original == restored);
    EXPECT_EQ(original.getHash(), restored.getHash());
}

TEST(ViewerDisplayTransform, AFrameKeyFromBeforeTheDisplayTransformHashIsRejected)
{
    std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
    {
        boost::archive::binary_oarchive oArchive(stream);
        const int time = 10;
        const U64 treeVersion = 1234;
        const double gain = 1.5;
        const double gamma = 0.75;
        const int lut = 2;
        const int bitDepth = 1;
        oArchive << time << treeVersion << gain << gamma << lut << bitDepth;
    }

    FrameKey restored;
    boost::archive::binary_iarchive iArchive(stream);
    EXPECT_THROW(restored.serialize(iArchive, FRAME_KEY_INTRODUCES_CACHE_HOLDER_ID), std::runtime_error);
    EXPECT_EQ(0U, restored.getDisplayTransformHash());
}

// What the viewer draws through a monitor profile is the display's value converted to the monitor
// as lcms2 converts it, within the cube's sampling; its 8-bit output stays within a code value of
// that.
TEST_F(ViewerDisplayTransformOCIO, AMonitorTailMatchesADirectIccConversion)
{
    const IccProfile::Ptr monitor = syntheticMonitor();
    ASSERT_TRUE(monitor != nullptr);
    const ProjectColorManagement::DisplayTail::Ptr tail = monitorTail(monitor, 33);
    ASSERT_TRUE(tail != nullptr);
    const ProjectColorManagement::DisplayProcessorPtr plain = processor("Un-tone-mapped");
    std::string error;
    const ProjectColorManagement::DisplayProcessorPtr tailed = _cm.getDisplayProcessor(kWorkingSpace, kDisplay, "Un-tone-mapped", std::string(), tail, &error);
    ASSERT_TRUE(plain && tailed) << error;
    ASSERT_TRUE(error.empty()) << error;
    EXPECT_TRUE(tailed->tailKey == tail->key());

    const std::vector<float> scene = sceneColors();
    const int width = int(scene.size() / 4);
    std::vector<float> shown = scene;
    applyViewerDisplayTransform(*plain, &shown[0], width, 1., 0., 1., eViewerDisplayOutputExact);
    std::vector<float> exact = scene;
    applyViewerDisplayTransform(*tailed, &exact[0], width, 1., 0., 1., eViewerDisplayOutputExact);
    const std::vector<float> expected = directToMonitor(monitor, shown);
    EXPECT_LT(largestDifference(expected, exact), 0.01f);
    // Otherwise the check above could not tell the monitor from its absence.
    EXPECT_GT(largestDifference(shown, exact), 0.02f);

    std::vector<float> eightBit = scene;
    applyViewerDisplayTransform(*tailed, &eightBit[0], width, 1., 0., 1., eViewerDisplayOutputEightBit);
    for (std::size_t i = 0; i < scene.size(); ++i) {
        EXPECT_LE(std::abs(Color::floatToInt<256>(exact[i]) - Color::floatToInt<256>(eightBit[i])), 1) << "index " << i;
    }
}

// The frame key follows the profile's content: another profile gives another key, the same
// profile read again the same key, and no profile the key of a viewer without one.
TEST_F(ViewerDisplayTransformOCIO, TheFrameKeyChangesWithTheMonitorProfilesContent)
{
    const ProjectColorManagement::DisplayProcessorPtr plain = processor(kSDRView);
    std::string error;
    const ProjectColorManagement::DisplayProcessorPtr a = _cm.getDisplayProcessor(kWorkingSpace, kDisplay, kSDRView, std::string(), monitorTail(syntheticMonitor(), 9), &error);
    ASSERT_TRUE(a != nullptr) << error;
    const ProjectColorManagement::DisplayProcessorPtr b = _cm.getDisplayProcessor(kWorkingSpace, kDisplay, kSDRView, std::string(), monitorTail(IccProfile::builtin(IccProfile::eBuiltinDisplayP3), 9), &error);
    ASSERT_TRUE(b != nullptr) << error;
    const ProjectColorManagement::DisplayProcessorPtr aAgain = _cm.getDisplayProcessor(kWorkingSpace, kDisplay, kSDRView, std::string(), monitorTail(syntheticMonitor(), 9), &error);
    ASSERT_TRUE(aAgain != nullptr) << error;

    EXPECT_NE(plain->cacheHash, a->cacheHash);
    EXPECT_NE(a->cacheHash, b->cacheHash);
    EXPECT_EQ(a->cacheHash, aAgain->cacheHash);
    EXPECT_NE(makeKey(plain->cacheHash, false).getHash(), makeKey(a->cacheHash, false).getHash());
    EXPECT_NE(makeKey(a->cacheHash, false).getHash(), makeKey(b->cacheHash, false).getHash());
    EXPECT_EQ(makeKey(a->cacheHash, false).getHash(), makeKey(aAgain->cacheHash, false).getHash());

    EXPECT_EQ(plain, _cm.getDisplayProcessor(kWorkingSpace, kDisplay, kSDRView, std::string(), ProjectColorManagement::DisplayTail::Ptr(), &error));
}

// A process output already encoded for the display gets the monitor tail alone: the same values
// as the scene-linear path's display values converted to the monitor. Without a tail it is the
// no-op processor, as before.
TEST_F(ViewerDisplayTransformOCIO, DisplayEncodedOutputGetsTheMonitorTailAlone)
{
    std::string error;
    EXPECT_EQ(ProjectColorManagement::getNoOpDisplayProcessor(),
              _cm.getDisplayEncodedProcessor(kDisplay, "Un-tone-mapped", ProjectColorManagement::DisplayTail::Ptr(), &error));

    const IccProfile::Ptr monitor = syntheticMonitor();
    ASSERT_TRUE(monitor != nullptr);
    const ProjectColorManagement::DisplayTail::Ptr tail = monitorTail(monitor, 33);
    ASSERT_TRUE(tail != nullptr);
    const ProjectColorManagement::DisplayProcessorPtr encoded = _cm.getDisplayEncodedProcessor(kDisplay, "Un-tone-mapped", tail, &error);
    ASSERT_TRUE(encoded != nullptr);
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_TRUE(encoded->tailKey == tail->key());
    EXPECT_NE(ProjectColorManagement::getNoOpDisplayProcessor()->cacheHash, encoded->cacheHash);
    const ProjectColorManagement::DisplayProcessorPtr tailed = _cm.getDisplayProcessor(kWorkingSpace, kDisplay, "Un-tone-mapped", std::string(), tail, &error);
    ASSERT_TRUE(tailed != nullptr) << error;
    EXPECT_NE(tailed->cacheHash, encoded->cacheHash);

    std::vector<float> shown = sceneColors();
    const int width = int(shown.size() / 4);
    applyViewerDisplayTransform(*processor("Un-tone-mapped"), &shown[0], width, 1., 0., 1., eViewerDisplayOutputExact);
    std::vector<float> corrected = shown;
    applyViewerDisplayTransform(*encoded, &corrected[0], width, 1., 0., 1., eViewerDisplayOutputExact);
    EXPECT_LT(largestDifference(directToMonitor(monitor, shown), corrected), 0.01f);
}

// An HDR display's code values are not relative to a white at 1, so a monitor profile is not
// applied through its views, and the reason names HDR.
TEST_F(ViewerDisplayTransformOCIO, AnHDRViewKeepsThePlainProcessorAndSaysWhy)
{
    const OCIO_NAMESPACE::ConstConfigRcPtr config = _cm.getConfig();
    std::string hdrDisplay, hdrView;
    for (const std::string& display : _cm.getDisplays()) {
        for (const std::string& view : _cm.getViews(display)) {
            const char* viewSpace = config->getDisplayViewColorSpaceName(display.c_str(), view.c_str());
            std::string name = viewSpace ? viewSpace : "";
            // The studio config's shared views name their display's colour space this way.
            if (name == OCIO_NAMESPACE::OCIO_VIEW_USE_DISPLAY_NAME) {
                name = display;
            }
            OCIO_NAMESPACE::ConstColorSpaceRcPtr space = name.empty() ? OCIO_NAMESPACE::ConstColorSpaceRcPtr() : config->getColorSpace(name.c_str());
            if (space && (std::string(space->getEncoding()) == "hdr-video") && hdrView.empty()) {
                hdrDisplay = display;
                hdrView = view;
            }
        }
    }
    ASSERT_FALSE(hdrView.empty()) << "the studio config has no HDR display";

    const ProjectColorManagement::DisplayTail::Ptr tail = monitorTail(syntheticMonitor(), 5);
    ASSERT_TRUE(tail != nullptr);
    std::string error;
    const ProjectColorManagement::DisplayProcessorPtr plain = _cm.getDisplayProcessor(kWorkingSpace, hdrDisplay, hdrView, std::string(), &error);
    ASSERT_TRUE(plain != nullptr) << error;
    EXPECT_EQ(plain, _cm.getDisplayProcessor(kWorkingSpace, hdrDisplay, hdrView, std::string(), tail, &error)) << hdrView;
    EXPECT_NE(std::string::npos, error.find("HDR")) << error;
    error.clear();
    EXPECT_EQ(ProjectColorManagement::getNoOpDisplayProcessor(), _cm.getDisplayEncodedProcessor(hdrDisplay, hdrView, tail, &error));
    EXPECT_NE(std::string::npos, error.find("HDR")) << error;

    // A remembered refusal still says why.
    error.clear();
    EXPECT_EQ(plain, _cm.getDisplayProcessor(kWorkingSpace, hdrDisplay, hdrView, std::string(), tail, &error));
    EXPECT_NE(std::string::npos, error.find("HDR")) << error;
    error.clear();
    EXPECT_EQ(ProjectColorManagement::getNoOpDisplayProcessor(), _cm.getDisplayEncodedProcessor(hdrDisplay, hdrView, tail, &error));
    EXPECT_NE(std::string::npos, error.find("HDR")) << error;
    EXPECT_EQ(0u, _cm.getDisplayTailCacheSize());
}
