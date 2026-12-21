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

#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/RectI.h"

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

// Rows of RGBA texels from the top, as files hold them; dataX and dataY place the data window in
// file coordinates, y running down from the display window's top.
void
writeExr(const std::string& path,
         int fullWidth,
         int fullHeight,
         int dataX,
         int dataY,
         int width,
         int height,
         const std::vector<float>& pixels)
{
    OIIO::ImageSpec spec(width, height, 4, OIIO::TypeDesc::FLOAT);
    spec.x = dataX;
    spec.y = dataY;
    spec.full_x = 0;
    spec.full_y = 0;
    spec.full_width = fullWidth;
    spec.full_height = fullHeight;
    OIIO::ImageOutput::unique_ptr out = OIIO::ImageOutput::create(path);
    ASSERT_TRUE(bool(out)) << path;
    ASSERT_TRUE(out->open(path, spec)) << out->geterror();
    ASSERT_TRUE(out->write_image(OIIO::TypeDesc::FLOAT, pixels.data())) << out->geterror();
    ASSERT_TRUE(out->close()) << out->geterror();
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
    const int dataY = -3;
    const int width = 40;
    const int height = 30;
    const double scale = 2.;

    std::vector<float> displacements((std::size_t)width * height * 4);
    std::vector<float> positions((std::size_t)width * height * 4);
    for (int fileRow = 0; fileRow < height; ++fileRow) {
        const int j = height - 1 - fileRow;
        const double y = -3 + j + 0.5;
        for (int i = 0; i < width; ++i) {
            const double x = dataX + i + 0.5;
            const float dx = (float)(1.25 + 0.3 * std::sin(0.2 * x));
            const float dy = (float)(-0.5 + 0.05 * y);
            const float alpha = (i == 0) ? 0.f : 1.f;
            float* d = &displacements[((std::size_t)fileRow * width + i) * 4];
            d[0] = dx;
            d[1] = dy;
            d[2] = 0.f;
            d[3] = alpha;
            float* p = &positions[((std::size_t)fileRow * width + i) * 4];
            p[0] = (float)((x + (double)dx * scale) / fullWidth);
            p[1] = (float)((y + (double)dy * scale) / fullHeight);
            p[2] = 0.f;
            p[3] = alpha;
        }
    }
    const std::string idistortPath = directory + "/idistort.exr";
    const std::string stmapPath = directory + "/stmap.exr";
    writeExr(idistortPath, fullWidth, fullHeight, dataX, dataY, width, height, displacements);
    writeExr(stmapPath, fullWidth, fullHeight, dataX, dataY, width, height, positions);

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
    writeExr(maps.undistortMap, 8, 8, 0, 0, 8, 8, std::vector<float>(8 * 8 * 4, 0.5f));
    if (HasFatalFailure()) {
        return;
    }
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
