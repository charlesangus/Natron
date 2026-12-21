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

#include <OpenImageIO/imageio.h>

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include <QString>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "Engine/AbortPollHook.h"
#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/OverlayMapFetch.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/RectI.h"
#include "LensMapTestUtils.h"

NATRON_NAMESPACE_USING

namespace {
class SceneLensMapsTest : public BaseTest {
protected:
    void TearDown() override
    {
        SceneLensMaps::clearCache();
        BaseTest::TearDown();
    }
};

// A natron:// map is never rendered on the main thread, where the tests run.
SceneLensMaps::Status
loadOnWorker(const SceneLensMaps::Request& request,
             SceneLensMaps::Direction direction,
             const std::function<bool()>& aborted,
             SceneLensMaps::MapConstPtr* map,
             std::string* error)
{
    SceneLensMaps::Status status = SceneLensMaps::eStatusFailed;
    std::thread worker([&]() { status = SceneLensMaps::load(request, direction, aborted, map, error); });
    worker.join();

    return status;
}

SceneLensMaps::Request
bakedMapRequest(const RectI& format,
                double k1,
                LensModels::Model* model)
{
    const LensModels::Frame frame = { (double)format.x1, (double)format.y1, (double)format.x2, (double)format.y2, 1. };
    const LensModels::NukeParams params = { k1, 0., 0., 0., 1., 0., 0. };
    *model = LensModels::makeNuke(frame, params);
    SceneLensMapBake::Request bake;
    std::string error;
    EXPECT_TRUE(SceneLensMapBake::makeRequest(*model, format, 1., &bake, &error)) << error;
    const LiveTextureSource source = SceneLensMapBake::makeSource(std::vector<double>(), std::vector<SceneLensMapBake::Request>(1, bake));

    SceneLensMaps::Request request;
    request.undistortMap = source.getUri(1.);
    request.frame = 1.;
    request.liveTextures.push_back(source);

    return request;
}

SceneLensMaps::MapConstPtr
loadUndistort(const SceneLensMaps::Request& request)
{
    SceneLensMaps::MapConstPtr map;
    std::string error;
    EXPECT_EQ(SceneLensMaps::eStatusLoaded, loadOnWorker(request, SceneLensMaps::eDirectionUndistort, std::function<bool()>(), &map, &error)) << error;

    return map;
}

// The texels of an STMap that moves nothing, bottom-up over a width x height format.
std::vector<float>
identityTexels(int width,
               int height)
{
    std::vector<float> texels;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            texels.insert(texels.end(), { (float)((x + 0.5) / width), (float)((y + 0.5) / height), 0.f, 1.f });
        }
    }

    return texels;
}
} // namespace

TEST_F(SceneLensMapsTest, AnIDistortMapLoadsAsTheSTMapOfTheSamePositions)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string directory = dir.path().toStdString();
    const int fullWidth = 32;
    const int fullHeight = 24;
    // Overscan of 4 pixels left and right and 3 above and below.
    const int dataX = -4;
    const int width = 40;
    const int height = 30;
    const double scale = 2.;

    std::vector<float> displacements((std::size_t)width * height * 4);
    std::vector<float> positions((std::size_t)width * height * 4);
    for (int j = 0; j < height; ++j) {
        const double y = -3 + j + 0.5;
        for (int i = 0; i < width; ++i) {
            const double x = dataX + i + 0.5;
            const float dx = (float)(1.25 + 0.3 * std::sin(0.2 * x));
            const float dy = (float)(-0.5 + 0.05 * y);
            const float alpha = (i == 0) ? 0.f : 1.f;
            float* d = &displacements[((std::size_t)j * width + i) * 4];
            d[0] = dx;
            d[1] = dy;
            d[2] = 0.f;
            d[3] = alpha;
            float* p = &positions[((std::size_t)j * width + i) * 4];
            p[0] = (float)((x + (double)dx * scale) / fullWidth);
            p[1] = (float)((y + (double)dy * scale) / fullHeight);
            p[2] = 0.f;
            p[3] = alpha;
        }
    }
    const std::string idistortPath = directory + "/idistort.exr";
    const std::string stmapPath = directory + "/stmap.exr";
    ASSERT_TRUE(LensMapTest::writeExr(idistortPath, fullWidth, fullHeight, RectI(-4, -3, 36, 27), displacements));
    ASSERT_TRUE(LensMapTest::writeExr(stmapPath, fullWidth, fullHeight, RectI(-4, -3, 36, 27), positions));

    SceneLensMaps::Request idistort;
    idistort.undistortMap = idistortPath;
    idistort.mapType = SceneLensMaps::eMapTypeIDistort;
    idistort.idistortScale = scale;
    SceneLensMaps::Request stmap;
    stmap.undistortMap = stmapPath;

    SceneLensMaps::MapConstPtr fromIDistort, fromSTMap;
    std::string error;
    ASSERT_EQ(SceneLensMaps::eStatusLoaded, loadOnWorker(idistort, SceneLensMaps::eDirectionUndistort, std::function<bool()>(), &fromIDistort, &error)) << error;
    ASSERT_EQ(SceneLensMaps::eStatusLoaded, loadOnWorker(stmap, SceneLensMaps::eDirectionUndistort, std::function<bool()>(), &fromSTMap, &error)) << error;
    ASSERT_TRUE(fromIDistort != nullptr);
    ASSERT_TRUE(fromSTMap != nullptr);

    EXPECT_FALSE(fromIDistort->inverted);
    EXPECT_TRUE(fromIDistort->window.format == RectI(0, 0, fullWidth, fullHeight));
    EXPECT_TRUE(fromIDistort->window.window == RectI(-4, -3, 36, 27));
    EXPECT_TRUE(fromSTMap->window.format == fromIDistort->window.format);
    EXPECT_TRUE(fromSTMap->window.window == fromIDistort->window.window);
    ASSERT_EQ(width, fromIDistort->buffer->getWidth());
    ASSERT_EQ(height, fromIDistort->buffer->getHeight());
    ASSERT_EQ(width, fromSTMap->buffer->getWidth());
    ASSERT_EQ(height, fromSTMap->buffer->getHeight());

    int mismatches = 0;
    for (int j = 0; j < height; ++j) {
        const float* a = fromIDistort->buffer->getRow(j);
        const float* b = fromSTMap->buffer->getRow(j);
        for (int i = 0; i < width * 4; ++i) {
            if (std::fabs(a[i] - b[i]) > 1e-5f) {
                ++mismatches;
            }
        }
        EXPECT_EQ(0.f, a[3]) << "row " << j;
        EXPECT_EQ(1.f, a[7]) << "row " << j;
    }
    EXPECT_EQ(0, mismatches);
}

TEST_F(SceneLensMapsTest, TheInverseOfAnUndistortMapIsTheModelsRedistortion)
{
    const RectI format(0, 0, 64, 48);
    LensModels::Model model;
    const SceneLensMaps::Request request = bakedMapRequest(format, -0.05, &model);
    ASSERT_TRUE(model.valid);

    SceneLensMaps::MapConstPtr redistort;
    std::string error;
    ASSERT_EQ(SceneLensMaps::eStatusLoaded, loadOnWorker(request, SceneLensMaps::eDirectionRedistort, std::function<bool()>(), &redistort, &error)) << error;
    ASSERT_TRUE(redistort != nullptr);
    EXPECT_TRUE(redistort->inverted);
    EXPECT_TRUE(redistort->window.format == format);
    EXPECT_TRUE(SceneLensMaps::findLoaded(request, SceneLensMaps::eDirectionRedistort) == redistort);

    const RectI& window = redistort->window.window;
    int compared = 0;
    int interior = 0;
    for (int j = 0; j < window.height(); ++j) {
        const double y = window.y1 + j + 0.5;
        const float* row = redistort->buffer->getRow(j);
        for (int i = 0; i < window.width(); ++i) {
            const double x = window.x1 + i + 0.5;
            // Inside the plate by two texels, where every texel of the map's cell has a position.
            if ((x < format.x1 + 2) || (x > format.x2 - 2) || (y < format.y1 + 2) || (y > format.y2 - 2)) {
                continue;
            }
            ++interior;
            LensModels::Sample analytic;
            if (!model.map(LensModels::eDirectionUndistort, x, y, &analytic)) {
                continue;
            }
            const float* texel = row + 4 * i;
            ASSERT_EQ(1.f, texel[3]) << "at " << x << ", " << y;
            EXPECT_NEAR(analytic.x, format.x1 + texel[0] * format.width(), 1.) << "at " << x << ", " << y;
            EXPECT_NEAR(analytic.y, format.y1 + texel[1] * format.height(), 1.) << "at " << x << ", " << y;
            ++compared;
        }
    }
    EXPECT_GT(interior, 0);
    EXPECT_EQ(interior, compared);
}

TEST_F(SceneLensMapsTest, AnAbortedInversionReturnsPromptlyAndKeepsNothing)
{
    const RectI format(0, 0, 2048, 1536);
    LensModels::Model model;
    const SceneLensMaps::Request request = bakedMapRequest(format, -0.05, &model);

    SceneLensMaps::MapConstPtr undistort;
    std::string error;
    ASSERT_EQ(SceneLensMaps::eStatusLoaded, loadOnWorker(request, SceneLensMaps::eDirectionUndistort, std::function<bool()>(), &undistort, &error)) << error;

    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const std::function<bool()> aborted = [start]() {
        return std::chrono::steady_clock::now() - start > std::chrono::milliseconds(10);
    };
    SceneLensMaps::MapConstPtr redistort;
    const SceneLensMaps::Status status = loadOnWorker(request, SceneLensMaps::eDirectionRedistort, aborted, &redistort, &error);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    EXPECT_EQ(SceneLensMaps::eStatusAborted, status);
    EXPECT_TRUE(redistort == nullptr);
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_LT(seconds, 1.5);
    EXPECT_TRUE(SceneLensMaps::findLoaded(request, SceneLensMaps::eDirectionRedistort) == nullptr);
    EXPECT_TRUE(SceneLensMaps::findLoaded(request, SceneLensMaps::eDirectionUndistort) == undistort);
}

TEST_F(SceneLensMapsTest, AMapsFormatSpansTheAperturesWidthAtItsOwnAspect)
{
    // Canonically 128 x 48, centred at y = 34.
    const LensModels::Frame aperture = { 5., 10., 69., 58., 2. };
    SceneLensMaps::Request request;
    LiveTextureWindow window;
    const auto expectSpan = [&](double y1, double y2) {
        const LensModels::Frame frame = SceneLensMaps::getFormatFrame(request, window, aperture);
        EXPECT_EQ(aperture.x1, frame.x1);
        EXPECT_EQ(aperture.x2, frame.x2);
        EXPECT_EQ(aperture.par, frame.par);
        EXPECT_NEAR(y1, frame.y1, 1e-9);
        EXPECT_NEAR(y2, frame.y2, 1e-9);
    };
    window.format = window.window = RectI(0, 0, 100, 100);
    expectSpan(-30., 98.);
    window.pixelAspectRatio = 2.;
    expectSpan(2., 66.);
    // The lens's own pixel aspect ratio wins over the map's.
    request.pixelAspectRatio = 4.;
    expectSpan(18., 50.);

    request.pixelAspectRatio = 1.;
    window.pixelAspectRatio = 1.;
    window.format = window.window = RectI(0, 0, 8000, 3001);
    EXPECT_TRUE(SceneLensMaps::getFormatFrame(request, window, aperture) == aperture);
}

// USDProject3D and the projecting cameras of the scene view read a map through this request.
TEST_F(SceneLensMapsTest, ABakeOfASquareMapSpansTheAperturesWidthAtItsOwnAspect)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneLensMaps::Request maps;
    maps.undistortMap = dir.path().toStdString() + "/square.exr";
    ASSERT_TRUE(LensMapTest::writeExr(maps.undistortMap, 8, 8, RectI(0, 0, 8, 8), std::vector<float>(8 * 8 * 4, 0.5f)));
    const LensModels::Frame plate = { 0., 0., 200., 100., 1. };
    // Wider than the plate, as Fill leaves an aperture cropped by it.
    const LensModels::Frame aperture = { -50., 0., 250., 100., 1. };
    SceneLensMapBake::Request request;
    std::string error;
    ASSERT_EQ(SceneLensMaps::eStatusLoaded, SceneLensMapBake::makeMapRequest(maps, aperture, plate, std::function<bool()>(), &request, &error)) << error;
    EXPECT_NEAR(-0.25, request.regionX, 1e-12);
    EXPECT_NEAR(1.5, request.regionWidth, 1e-12);
    EXPECT_NEAR(-1., request.regionY, 1e-12);
    EXPECT_NEAR(3., request.regionHeight, 1e-12);
}

TEST_F(SceneLensMapsTest, AMissingMapIsAnError)
{
    SceneLensMaps::Request request;
    request.redistortMap = "/no/such/dir/redistort.exr";

    for (SceneLensMaps::Direction direction : { SceneLensMaps::eDirectionRedistort, SceneLensMaps::eDirectionUndistort }) {
        SceneLensMaps::MapConstPtr map;
        std::string error;
        EXPECT_EQ(SceneLensMaps::eStatusFailed, loadOnWorker(request, direction, std::function<bool()>(), &map, &error));
        EXPECT_TRUE(map == nullptr);
        EXPECT_FALSE(error.empty());
    }

    SceneLensMaps::MapConstPtr map;
    std::string error;
    EXPECT_EQ(SceneLensMaps::eStatusFailed, loadOnWorker(SceneLensMaps::Request(), SceneLensMaps::eDirectionUndistort, std::function<bool()>(), &map, &error));
    EXPECT_FALSE(error.empty());
}

// The redistort map halves the plate about its centre, so the undistort map it is solved to has
// positions over the middle half of the format alone.
TEST_F(SceneLensMapsTest, TheTexelsAroundAnInvertedMapsPositionsCarryThemOn)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneLensMaps::Request request;
    request.redistortMap = dir.path().toStdString() + "/redistort.exr";
    ASSERT_TRUE(LensMapTest::writeScalingMap(request.redistortMap, 32, 32, 0.5));

    const SceneLensMaps::MapConstPtr map = loadUndistort(request);
    ASSERT_TRUE(map != nullptr);
    ASSERT_TRUE(map->window.window == RectI(0, 0, 32, 32));
    const float* row = map->buffer->getRow(16);
    for (int i : { 0, 4, 7, 8, 16, 23, 24, 31 }) {
        const bool inside = (i >= 8) && (i < 24);
        EXPECT_EQ(inside ? 1.f : 0.f, row[4 * i + 3]) << "texel " << i;
        EXPECT_NEAR(LensMapTest::scaled((i + 0.5) / 32., 2.), row[4 * i], 2e-3) << "texel " << i;
    }

    // A quarter of a texel out from the last centre with a position.
    double u = 8.25 / 32.;
    double v = 16.5 / 32.;
    ASSERT_TRUE(SceneLensMapBake::sampleMap(*map, &u, &v));
    EXPECT_NEAR(LensMapTest::scaled(8.25 / 32., 2.), u, 1e-3);
    // Three quarters out, the filtered alpha is a quarter.
    u = 7.75 / 32.;
    v = 16.5 / 32.;
    EXPECT_FALSE(SceneLensMapBake::sampleMap(*map, &u, &v));
}

TEST_F(SceneLensMapsTest, ATexelThatIsNotFiniteTakesThePositionItsNeighboursLeadTo)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneLensMaps::Request request;
    request.undistortMap = dir.path().toStdString() + "/undistort.exr";
    std::vector<float> texels = identityTexels(8, 8);
    float* broken = &texels[(3 * 8 + 0) * 4];
    broken[0] = std::numeric_limits<float>::quiet_NaN();
    ASSERT_TRUE(LensMapTest::writeExr(request.undistortMap, 8, 8, RectI(0, 0, 8, 8), texels));

    const SceneLensMaps::MapConstPtr map = loadUndistort(request);
    ASSERT_TRUE(map != nullptr);
    const float* texel = map->buffer->getRow(3);
    EXPECT_EQ(0.f, texel[3]);
    EXPECT_NEAR(0.5 / 8., texel[0], 1e-5);
    EXPECT_NEAR(3.5 / 8., texel[1], 1e-5);
}

TEST_F(SceneLensMapsTest, AStrayTexelDoesNotSizeTheInverse)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneLensMaps::Request request;
    request.redistortMap = dir.path().toStdString() + "/redistort.exr";
    std::vector<float> texels = identityTexels(32, 32);
    texels[(5 * 32 + 7) * 4] = 20.f;
    ASSERT_TRUE(LensMapTest::writeExr(request.redistortMap, 32, 32, RectI(0, 0, 32, 32), texels));

    const SceneLensMaps::MapConstPtr map = loadUndistort(request);
    ASSERT_TRUE(map != nullptr);
    EXPECT_TRUE(map->window.window == RectI(0, 0, 32, 32));
}

TEST_F(SceneLensMapsTest, AnAbortEndsTheScanOfAnInversesBounds)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneLensMaps::Request request;
    request.redistortMap = dir.path().toStdString() + "/redistort.exr";
    // Several bands of rows.
    ASSERT_TRUE(LensMapTest::writeScalingMap(request.redistortMap, 1024, 512, 0.5));
    SceneLensMaps::MapConstPtr redistort;
    std::string error;
    ASSERT_EQ(SceneLensMaps::eStatusLoaded, loadOnWorker(request, SceneLensMaps::eDirectionRedistort, std::function<bool()>(), &redistort, &error)) << error;

    std::atomic<int> bands(0);
    AbortPollHook::setForTesting([&bands](const char* loop) {
        if (std::strcmp(loop, "LensMapInverseBounds") == 0) {
            ++bands;
        }
    });
    SceneLensMaps::MapConstPtr undistort;
    const SceneLensMaps::Status status = loadOnWorker(request, SceneLensMaps::eDirectionUndistort, [&bands]() { return bands >= 2; }, &undistort, &error);
    AbortPollHook::setForTesting(AbortPollHook::Callback());
    EXPECT_EQ(SceneLensMaps::eStatusAborted, status);
    EXPECT_TRUE(undistort == nullptr);
    EXPECT_EQ(2, bands.load());
}

TEST_F(SceneLensMapsTest, PartialAlphaDoesNotScaleThePositionsOfAnIntegerFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneLensMaps::Request request;
    request.undistortMap = dir.path().toStdString() + "/undistort.png";
    std::vector<float> texels;
    for (int i = 0; i < 4 * 4; ++i) {
        texels.insert(texels.end(), { 0.5f, 0.25f, 0.f, 0.5f });
    }
    OIIO::ImageSpec spec(4, 4, 4, OIIO::TypeDesc::UINT16);
    spec.attribute("oiio:UnassociatedAlpha", 1);
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(request.undistortMap);
    ASSERT_TRUE(out != nullptr) << OIIO::geterror();
    ASSERT_TRUE(out->open(request.undistortMap, spec)) << out->geterror();
    ASSERT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, texels.data())) << out->geterror();
    ASSERT_TRUE(out->close()) << out->geterror();

    const SceneLensMaps::MapConstPtr map = loadUndistort(request);
    ASSERT_TRUE(map != nullptr);
    const float* texel = map->buffer->getRow(1) + 4;
    EXPECT_NEAR(0.5, texel[0], 1e-4);
    EXPECT_NEAR(0.25, texel[1], 1e-4);
    EXPECT_EQ(1.f, texel[3]);
}

TEST_F(SceneLensMapsTest, OneLiveImageAtTwoFramesIsOneLens)
{
    SceneLensMaps::Request a;
    a.undistortMap = kLiveTextureScheme "://STMap1/rgba?v=1";
    a.frame = 1.;
    SceneLensMaps::Request b = a;
    b.frame = 2.;
    EXPECT_TRUE(SceneLensMaps::isSameLens(a, b));
    b.undistortMap = kLiveTextureScheme "://STMap1/rgba?v=2";
    EXPECT_FALSE(SceneLensMaps::isSameLens(a, b));
}

TEST_F(SceneLensMapsTest, TheNearestFramesMapLoadsLastAndAnInterruptionEndsAfterTheFirst)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::vector<SceneLensMaps::Request> maps;
    for (int frame : { 1, 5, 9 }) {
        SceneLensMaps::Request request;
        request.undistortMap = dir.path().toStdString() + "/undistort." + std::to_string(frame) + ".exr";
        request.frame = frame;
        ASSERT_TRUE(LensMapTest::writeScalingMap(request.undistortMap, 8, 8, 1.));
        maps.push_back(request);
    }
    const auto isLoaded = [&maps](int index) { return SceneLensMaps::findLoaded(maps[index], SceneLensMaps::eDirectionUndistort) != nullptr; };
    const auto always = []() { return true; };

    EXPECT_FALSE(SceneLensMapBake::loadMapsNearestLast(maps, 6., always, std::function<bool()>()));
    EXPECT_FALSE(isLoaded(0) || isLoaded(1) || isLoaded(2));

    EXPECT_FALSE(SceneLensMapBake::loadMapsNearestLast(maps, 6., std::function<bool()>(), always));
    EXPECT_TRUE(isLoaded(0));
    EXPECT_FALSE(isLoaded(1) || isLoaded(2));

    // Asked before the second map and again before the third.
    int asked = 0;
    EXPECT_FALSE(SceneLensMapBake::loadMapsNearestLast(maps, 6., std::function<bool()>(), [&asked]() { return ++asked == 2; }));
    EXPECT_TRUE(isLoaded(0) && isLoaded(2));
    EXPECT_FALSE(isLoaded(1));

    EXPECT_TRUE(SceneLensMapBake::loadMapsNearestLast(maps, 6., std::function<bool()>(), std::function<bool()>()));
    EXPECT_TRUE(isLoaded(0) && isLoaded(1) && isLoaded(2));
}

TEST_F(SceneLensMapsTest, AFailedLoadIsForgottenWithTheLoadedMaps)
{
    SceneLensMaps::Request maps;
    maps.undistortMap = "/no/such/dir/undistort.exr";
    const LensModels::Frame plate = { 0., 0., 8., 8., 1. };
    SceneLensMapBake::Request request;
    std::string error;
    ASSERT_EQ(SceneLensMaps::eStatusFailed, SceneLensMapBake::makeMapRequest(maps, plate, plate, std::function<bool()>(), &request, &error));
    EXPECT_EQ(SceneLensMapBake::eMapLookupFailed, SceneLensMapBake::findMapRequest(maps, plate, plate, &request, &error));
    EXPECT_FALSE(error.empty());

    SceneLensMaps::clearCache();
    EXPECT_EQ(SceneLensMapBake::eMapLookupNotLoaded, SceneLensMapBake::findMapRequest(maps, plate, plate, &request, &error));
}

TEST_F(SceneLensMapsTest, AFailedLoadIsTriedAgainOnceForgottenOrExpired)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneLensMaps::Request loadable;
    loadable.undistortMap = dir.path().toStdString() + "/undistort.exr";
    ASSERT_TRUE(LensMapTest::writeScalingMap(loadable.undistortMap, 8, 8, 1.));
    SceneLensMaps::Request failing;
    failing.undistortMap = "/no/such/dir/undistort.exr";
    const LensModels::Frame plate = { 0., 0., 8., 8., 1. };
    SceneLensMapBake::Request request;
    std::string error;
    const auto lookup = [&](const SceneLensMaps::Request& maps) { return SceneLensMapBake::findMapRequest(maps, plate, plate, &request, &error); };
    const std::vector<SceneLensMaps::Request> both = { loadable, failing };
    ASSERT_TRUE(SceneLensMapBake::loadMaps(both, std::function<bool()>()));
    ASSERT_EQ(SceneLensMapBake::eMapLookupFailed, lookup(failing));

    const U64 count = SceneLensMapBake::getForgottenFailures();
    SceneLensMapBake::forgetFailures();
    EXPECT_NE(count, SceneLensMapBake::getForgottenFailures());
    EXPECT_EQ(SceneLensMapBake::eMapLookupNotLoaded, lookup(failing));
    EXPECT_NE(SceneLensMapBake::eMapLookupNotLoaded, lookup(loadable));

    // With no failure left, scenes resolved since have nothing to try again.
    const U64 settled = SceneLensMapBake::getForgottenFailures();
    SceneLensMapBake::forgetFailures();
    EXPECT_EQ(settled, SceneLensMapBake::getForgottenFailures());

    ASSERT_TRUE(SceneLensMapBake::loadMaps(both, std::function<bool()>()));
    EXPECT_EQ(SceneLensMapBake::eMapLookupFailed, lookup(failing));
    const std::chrono::milliseconds lifetime = SceneLensMapBake::getFailureLifetime();
    SceneLensMapBake::setFailureLifetimeForTesting(std::chrono::milliseconds(0));
    EXPECT_EQ(SceneLensMapBake::eMapLookupNotLoaded, lookup(failing));
    EXPECT_NE(SceneLensMapBake::eMapLookupNotLoaded, lookup(loadable));
    SceneLensMapBake::setFailureLifetimeForTesting(lifetime);
    EXPECT_EQ(SceneLensMapBake::eMapLookupFailed, lookup(failing));
}

// Maps larger than the cache are gone from it by the time the overlay asks again.
TEST_F(SceneLensMapsTest, AnOverlayGetsItsMapsThoughTheCacheDroppedThem)
{
    const NodePtr owner = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(owner));
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::vector<std::pair<SceneLensMaps::Request, SceneLensMaps::Direction>> wanted;
    for (int size : { 8, 16 }) {
        SceneLensMaps::Request request;
        request.undistortMap = dir.path().toStdString() + "/undistort" + std::to_string(size) + ".exr";
        ASSERT_TRUE(LensMapTest::writeScalingMap(request.undistortMap, size, size, 1.));
        wanted.push_back(std::make_pair(request, SceneLensMaps::eDirectionUndistort));
    }
    std::vector<SceneLensMaps::MapConstPtr> loaded;
    ASSERT_EQ(OverlayPointMap::ePending, SceneLensMaps::loadForOverlay(owner->getEffectInstance(), wanted, &loaded));
    EXPECT_TRUE(loaded.empty());
    ASSERT_TRUE(OverlayMapFetch::waitForFetches(10000));
    SceneLensMaps::clearCache();
    ASSERT_TRUE(SceneLensMaps::findLoaded(wanted[0].first, SceneLensMaps::eDirectionUndistort) == nullptr);

    ASSERT_EQ(OverlayPointMap::eMapped, SceneLensMaps::loadForOverlay(owner->getEffectInstance(), wanted, &loaded));
    ASSERT_EQ((std::size_t)2, loaded.size());
    ASSERT_TRUE(loaded[0] != nullptr);
    ASSERT_TRUE(loaded[1] != nullptr);
    EXPECT_EQ(8, loaded[0]->buffer->getWidth());
    EXPECT_EQ(16, loaded[1]->buffer->getWidth());
}

// A renderer reads a baked map as black past its texels, which must not reach the plate's edge.
TEST_F(SceneLensMapsTest, TheBakeOfAMapWithPositionsAtItsEdgeCarriesThemOnAroundIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    SceneLensMaps::Request maps;
    maps.undistortMap = dir.path().toStdString() + "/undistort.exr";
    ASSERT_TRUE(LensMapTest::writeScalingMap(maps.undistortMap, 8, 8, 0.5));
    const LensModels::Frame plate = { 0., 0., 8., 8., 1. };
    SceneLensMapBake::Request request;
    std::string error;
    ASSERT_EQ(SceneLensMaps::eStatusLoaded, SceneLensMapBake::makeMapRequest(maps, plate, plate, std::function<bool()>(), &request, &error)) << error;
    ASSERT_TRUE(request.window.window == RectI(-1, -1, 9, 9));

    LiveTextureBufferConstPtr baked;
    std::thread worker([&]() { baked = SceneLensMapBake::bake(request, std::function<bool()>(), &error); });
    worker.join();
    ASSERT_TRUE(baked != nullptr) << error;
    ASSERT_EQ(10, baked->getWidth());
    ASSERT_EQ(10, baked->getHeight());
    for (int j = 0; j < 10; ++j) {
        const float* row = baked->getRow(j);
        for (int i = 0; i < 10; ++i) {
            const bool inside = (i > 0) && (i < 9) && (j > 0) && (j < 9);
            EXPECT_NEAR(LensMapTest::scaled((i - 0.5) / 8., 0.5), row[4 * i], 1e-5) << i << ", " << j;
            EXPECT_NEAR(LensMapTest::scaled((j - 0.5) / 8., 0.5), row[4 * i + 1], 1e-5) << i << ", " << j;
            EXPECT_EQ(inside ? 1.f : 0.f, row[4 * i + 3]) << i << ", " << j;
        }
    }
}
