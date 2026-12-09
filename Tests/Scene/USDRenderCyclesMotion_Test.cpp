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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/GlobalDefines.h"
#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/plug/registry.h>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/ScenePayload.h"
#include "ShutterTestRender.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kCamera = "/World/Cam";
const int kSize = 64;

// A camera ten units up +z looking down -z; the shutter is authored by each test. The world
// Cycles lights a stage with no light by leaves the background's alpha 0, so alpha is coverage.
const char* const kCameraPrim = "    def Camera \"Cam\"\n"
                                "    {\n"
                                "        float focalLength = 35\n"
                                "        float horizontalAperture = 24\n"
                                "        float verticalAperture = 18\n"
                                "        float2 clippingRange = (0.5, 50)\n"
                                "        double3 xformOp:translate = (0, 0, 10)\n"
                                "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                "%s"
                                "    }\n";

// A 2-unit cube at the origin moving a unit along +x per frame, centred on frame 1.
const char* const kMovingCube = "    def Cube \"Box\"\n"
                                "    {\n"
                                "        double size = 2\n"
                                "        double3 xformOp:translate.timeSamples = { 0: (-1, 0, 0), 2: (1, 0, 0) }\n"
                                "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                "    }\n";

// The same motion carried by the points of a 2-unit square facing the camera, its transform still.
const char* const kMovingPoints = "    def Mesh \"Card\"\n"
                                  "    {\n"
                                  "        int[] faceVertexCounts = [4]\n"
                                  "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                  "        point3f[] points.timeSamples = {\n"
                                  "            0: [(-2, -1, 0), (0, -1, 0), (0, 1, 0), (-2, 1, 0)],\n"
                                  "            2: [(0, -1, 0), (2, -1, 0), (2, 1, 0), (0, 1, 0)],\n"
                                  "        }\n"
                                  "    }\n";

// Squares spread over the camera's 4:3 view, at its edges too, so that each fit and pixel aspect
// covers a different set of them.
const char* const kSquares = "    def Mesh \"Squares\"\n"
                             "    {\n"
                             "        int[] faceVertexCounts = [4, 4, 4, 4, 4]\n"
                             "        int[] faceVertexIndices = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19]\n"
                             "        point3f[] points = [\n"
                             "            (-0.5, -0.5, 0), (0.5, -0.5, 0), (0.5, 0.5, 0), (-0.5, 0.5, 0),\n"
                             "            (-3.4, 1.4, 0), (-2.6, 1.4, 0), (-2.6, 2.2, 0), (-3.4, 2.2, 0),\n"
                             "            (2.4, -2.2, 0), (3.2, -2.2, 0), (3.2, -1.4, 0), (2.4, -1.4, 0),\n"
                             "            (-0.4, 2.0, 0), (0.4, 2.0, 0), (0.4, 2.8, 0), (-0.4, 2.8, 0),\n"
                             "            (3.0, 0.6, 0), (3.8, 0.6, 0), (3.8, 1.4, 0), (3.0, 1.4, 0)]\n"
                             "    }\n";

const char* const kOpenShutter = "        double shutter:open = -0.25\n"
                                 "        double shutter:close = 0.25\n";

// metadata is more layer metadata, each line ending in a newline.
std::string
sceneOf(const char* shutter,
        const std::string& body,
        const std::string& metadata = std::string())
{
    std::vector<char> camera(std::strlen(kCameraPrim) + std::strlen(shutter) + 1);
    std::snprintf(camera.data(), camera.size(), kCameraPrim, shutter);

    return std::string("#usda 1.0\n(\n    defaultPrim = \"World\"\n    upAxis = \"Y\"\n") + metadata + ")\ndef Xform \"World\"\n{\n" + camera.data() + body + "}\n";
}

// A still 2-unit square facing the camera whose points carry velocities of speed units per second
// along +x, or none at speed 0.
std::string
velocityCard(double speed)
{
    std::string text = "    def Mesh \"Card\"\n"
                       "    {\n"
                       "        int[] faceVertexCounts = [4]\n"
                       "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                       "        point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]\n";
    if (speed != 0.) {
        const std::string v = "(" + std::to_string(speed) + ", 0, 0)";
        text += "        vector3f[] velocities = [" + v + ", " + v + ", " + v + ", " + v + "]\n";
    }

    return text + "    }\n";
}

// A still point 2 units wide at the origin with a velocity of speed units per second along +x, or
// none at speed 0.
std::string
velocityPoint(double speed)
{
    std::string text = "    def Points \"Dot\"\n"
                       "    {\n"
                       "        point3f[] points = [(0, 0, 0)]\n"
                       "        float[] widths = [2]\n";
    if (speed != 0.) {
        text += "        vector3f[] velocities = [(" + std::to_string(speed) + ", 0, 0)]\n";
    }

    return text + "    }\n";
}

// Fixed sampling while a test runs.
class FixedSampling {
public:
    FixedSampling()
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
    }

    ~FixedSampling()
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
    }
};

// text at frame 1 rendered by Cycles at width x height through kCamera, by its path or by the
// frustum cameraFrustum() gives for it. False after a gtest failure.
bool
renderScene(const std::string& text,
            int width,
            int height,
            HydraRender::FitModeEnum fit,
            double pixelAspect,
            bool throughPath,
            std::vector<float>* rgba)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    if (!layer->ImportFromString(text)) {
        ADD_FAILURE() << "the scene does not parse:\n"
                      << text;

        return false;
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    if (!stage) {
        ADD_FAILURE() << "the scene did not open";

        return false;
    }
    static const int owner = 0;
    HydraRender::Request request;
    request.owner = &owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), layer, (U64)std::hash<std::string>()(text) | 1);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = width;
    request.height = height;
    request.renderer = kRenderDelegateCyclesId;
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath(kCamera), request.time, width * pixelAspect / height, fit, &request.frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    if (throughPath) {
        request.camera = PXR_NS::SdfPath(kCamera);
        request.fit = fit;
        request.pixelAspect = pixelAspect;
    }
    HydraRender::Result result;
    const bool rendered = HydraRender::render(request, &result, &error);
    HydraRender::release(&owner);
    if (!rendered) {
        ADD_FAILURE() << error;

        return false;
    }
    if (result.rgba.size() != (std::size_t)width * (std::size_t)height * 4) {
        ADD_FAILURE() << "rendered " << result.rgba.size() << " values";

        return false;
    }
    *rgba = result.rgba;

    return true;
}

// Pixels of the middle row, or the middle column, that the geometry only partly covers.
int
partlyCovered(const std::vector<float>& rgba,
              bool row)
{
    int partly = 0;
    for (int i = 0; i < kSize; ++i) {
        const int x = row ? i : kSize / 2;
        const int y = row ? kSize / 2 : i;
        const float alpha = rgba[((std::size_t)y * kSize + x) * 4 + 3];
        if ((alpha > 0.05f) && (alpha < 0.95f)) {
            ++partly;
        }
    }

    return partly;
}

// blurred, through an open shutter, smears still's edges across the motion, along x, and leaves
// them sharp across y.
void
expectBlurredAlongTheMotion(const std::vector<float>& still,
                            const std::vector<float>& blurred)
{
    EXPECT_GE(partlyCovered(blurred, true), partlyCovered(still, true) + 4)
        << "row: blurred " << partlyCovered(blurred, true) << ", still " << partlyCovered(still, true);
    EXPECT_LE(partlyCovered(blurred, false), partlyCovered(still, false) + 1)
        << "column: blurred " << partlyCovered(blurred, false) << ", still " << partlyCovered(still, false);
}

// An open shutter smears body's edges across the motion, along x, and leaves them sharp across y.
void
expectTheShutterBlursAlongTheMotion(const char* body)
{
    const FixedSampling sampling;
    std::vector<float> still;
    ASSERT_TRUE(renderScene(sceneOf("", body), kSize, kSize, HydraRender::eFitModeExpand, 1., true, &still));
    std::vector<float> blurred;
    ASSERT_TRUE(renderScene(sceneOf(kOpenShutter, body), kSize, kSize, HydraRender::eFitModeExpand, 1., true, &blurred));
    expectBlurredAlongTheMotion(still, blurred);
}

// Pixels whose alpha differs by more than a quarter, which sampling noise along an edge stays under.
std::size_t
coverageDifferences(const std::vector<float>& a,
                    const std::vector<float>& b)
{
    if (a.size() != b.size()) {
        return std::max(a.size(), b.size());
    }
    std::size_t different = 0;
    for (std::size_t i = 3; i < a.size(); i += 4) {
        if (std::fabs(a[i] - b[i]) > 0.25f) {
            ++different;
        }
    }

    return different;
}

float
alphaAt(const std::vector<float>& image,
        int x,
        int y)
{
    return image[((std::size_t)y * kSize + x) * 4 + 3];
}

// The rows through the middle of a 2-unit shape centred on the origin, along which its edges are
// near enough vertical for a still render to leave them a pixel or so wide.
constexpr int kMiddleRows = 5;

// Image pixels per scene unit at the origin, from a still render of a shape 2 units wide there:
// the alpha of the middle row adds up to its width in pixels.
double
pixelsPerUnit(const std::vector<float>& still)
{
    double width = 0.;
    for (int x = 0; x < kSize; ++x) {
        width += alphaAt(still, x, kSize / 2);
    }

    return width / 2.;
}

// Partly covered pixels per row over the middle rows. Moving along x by L pixels over the shutter
// turns each of a shape's two vertical edges into a linear ramp L pixels long, nine tenths of
// which partlyCovered()'s bounds count.
double
rampPixels(const std::vector<float>& image)
{
    int partly = 0;
    for (int y = kSize / 2 - kMiddleRows / 2; y <= kSize / 2 + kMiddleRows / 2; ++y) {
        for (int x = 0; x < kSize; ++x) {
            const float alpha = alphaAt(image, x, y);
            if ((alpha > 0.05f) && (alpha < 0.95f)) {
                ++partly;
            }
        }
    }

    return double(partly) / kMiddleRows;
}

// At the default 24 time codes per second and an open shutter, body(speed) with velocities of
// speed units per second blurs as far as the same motion sampled over the shutter would, twice as
// far at twice the speed, and not at all once the shutter is closed.
void
expectVelocitiesToBlurAlongTheMotion(const std::function<std::string(double)>& body)
{
    const FixedSampling sampling;
    std::vector<float> without;
    ASSERT_TRUE(renderScene(sceneOf("", body(0.)), kSize, kSize, HydraRender::eFitModeExpand, 1., true, &without));
    std::vector<float> closed;
    ASSERT_TRUE(renderScene(sceneOf("", body(24.)), kSize, kSize, HydraRender::eFitModeExpand, 1., true, &closed));
    std::vector<float> slow;
    ASSERT_TRUE(renderScene(sceneOf(kOpenShutter, body(24.)), kSize, kSize, HydraRender::eFitModeExpand, 1., true, &slow));
    std::vector<float> fast;
    ASSERT_TRUE(renderScene(sceneOf(kOpenShutter, body(48.)), kSize, kSize, HydraRender::eFitModeExpand, 1., true, &fast));

    EXPECT_LE(coverageDifferences(closed, without), (std::size_t)kSize / 16) << "the closed shutter blurs";
    EXPECT_LE(partlyCovered(closed, true), partlyCovered(without, true) + 1)
        << "row: closed " << partlyCovered(closed, true) << ", without velocities " << partlyCovered(without, true);

    // kOpenShutter is half a frame long: a unit a frame moves the shape half a unit over it.
    const double scale = pixelsPerUnit(closed);
    ASSERT_GT(scale, 4.) << "the shape covers too little of the image";
    const double slowRamp = 0.5 * scale;
    const double still = rampPixels(closed);
    const double slowGrowth = rampPixels(slow) - still;
    const double fastGrowth = rampPixels(fast) - still;
    EXPECT_NEAR(slowGrowth, 2. * 0.9 * slowRamp, 0.35 * 2. * 0.9 * slowRamp + 1.)
        << "slow: " << rampPixels(slow) << " ramp pixels a row, still " << still << ", " << scale << " pixels a unit";
    EXPECT_NEAR(fastGrowth, 2. * 0.9 * 2. * slowRamp, 0.35 * 2. * 0.9 * 2. * slowRamp + 1.)
        << "fast: " << rampPixels(fast) << " ramp pixels a row, still " << still << ", " << scale << " pixels a unit";
    EXPECT_GT(fastGrowth, 1.5 * slowGrowth) << "fast " << fastGrowth << ", slow " << slowGrowth;
}
} // anon namespace

namespace {
// The camera's shutter, closed, authored in a layer of its own for a live edit to open.
const char* const kShutterOver = "over \"World\"\n"
                                 "{\n"
                                 "    over \"Cam\"\n"
                                 "    {\n"
                                 "        double shutter:open = 0\n"
                                 "        double shutter:close = 0\n"
                                 "    }\n"
                                 "}\n";

struct LiveRender {
    std::vector<float> rgba;
    // Every TfError posted while it rendered, on any thread, function first.
    std::string codingErrors;
    HydraRender::RenderTrace trace;
};

// For a failure that may be a render the delegate cut short.
std::string
traceOf(const LiveRender& render)
{
    const HydraRender::RenderTrace& t = render.trace;

    return std::string(" (") + (t.freshEngine ? "fresh" : "reused") + " engine, " + std::to_string(t.passes) + " passes, " + std::to_string(t.remakes) + " remakes, " + (t.converged ? "converged" : "not converged") + ")";
}

// Renders of text at frame 1 through kCamera with an overrides layer on top, by one owner whose
// engine and stage last from one render to the next: an edit of the overrides in place reaches
// the delegate as a change of the prims it holds, not as a new scene.
class LiveScene {
public:
    LiveScene(const std::string& text,
              const std::string& overrides)
    {
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        if (!layer->ImportFromString(text)) {
            ADD_FAILURE() << "the scene does not parse:\n"
                          << text;

            return;
        }
        _overrides = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        if (!_overrides->ImportFromString("#usda 1.0\n" + overrides)) {
            ADD_FAILURE() << "the overrides do not parse:\n"
                          << overrides;

            return;
        }
        _stage = PXR_NS::UsdStage::Open(layer);
        if (!_stage) {
            ADD_FAILURE() << "the scene did not open";

            return;
        }
        _scene = SceneOps::appendLayer(ScenePayload(), layer, (U64)std::hash<std::string>()(text) | 1);
        _scene = SceneOps::appendLayer(_scene, _overrides, (U64)std::hash<std::string>()(overrides) | 2);
        _valid = true;
    }

    ~LiveScene()
    {
        HydraRender::release(this);
    }

    LiveScene(const LiveScene&) = delete;
    LiveScene& operator=(const LiveScene&) = delete;

    // False after a gtest failure.
    bool render(LiveRender* render)
    {
        if (!_valid) {
            return false;
        }
        HydraRender::Request request;
        request.owner = this;
        request.scene = _scene;
        request.time = PXR_NS::UsdTimeCode(1.);
        request.width = kSize;
        request.height = kSize;
        request.renderer = kRenderDelegateCyclesId;
        std::string error;
        if (!HydraRender::cameraFrustum(_stage, PXR_NS::SdfPath(kCamera), request.time, 1., HydraRender::eFitModeExpand, &request.frustum, &error)) {
            ADD_FAILURE() << error;

            return false;
        }
        request.camera = PXR_NS::SdfPath(kCamera);
        request.fit = HydraRender::eFitModeExpand;
        request.pixelAspect = 1.;
        HydraRender::Result result;
        bool rendered = false;
        {
            const CyclesTestUtils::CodingErrors codingErrors;
            rendered = HydraRender::render(request, &result, &error);
            render->codingErrors = codingErrors.text();
        }
        if (!rendered) {
            ADD_FAILURE() << error;

            return false;
        }
        if (result.rgba.size() != (std::size_t)kSize * (std::size_t)kSize * 4) {
            ADD_FAILURE() << "rendered " << result.rgba.size() << " values";

            return false;
        }
        render->rgba = result.rgba;
        render->trace = result.trace;

        return true;
    }

    // Authors the camera's shutter in the overrides layer behind the write barrier, as a reload
    // edits a layer read from a file. False after a gtest failure.
    bool setShutter(double open,
                    double close)
    {
        if (!_valid) {
            return false;
        }
        const PXR_NS::SdfLayerRefPtr overrides = _overrides;
        const std::function<void()> write = [&]() {
            overrides->SetField(PXR_NS::SdfPath("/World/Cam.shutter:open"), PXR_NS::SdfFieldKeys->Default, PXR_NS::VtValue(open));
            overrides->SetField(PXR_NS::SdfPath("/World/Cam.shutter:close"), PXR_NS::SdfFieldKeys->Default, PXR_NS::VtValue(close));
        };
        std::string error;
        if (!SceneWriteBarrier::runExclusive(write, &error)) {
            ADD_FAILURE() << error;

            return false;
        }

        return true;
    }

private:
    PXR_NS::UsdStageRefPtr _stage;
    PXR_NS::SdfLayerRefPtr _overrides;
    ScenePayload _scene;
    bool _valid = false;
};

// render was made by the engine of the render before it, after a live edit.
void
expectTheSameEngine(const LiveRender& render,
                    const char* what)
{
    EXPECT_FALSE(CyclesTestUtils::hasHydraDirtyingError(render.codingErrors)) << what << ": " << render.codingErrors;
    EXPECT_FALSE(render.trace.freshEngine) << what << traceOf(render);
    EXPECT_EQ(0, render.trace.remakes) << what << traceOf(render);
}

void
expectALiveShutterEditToBlurOnTheSameEngine(const char* body)
{
    const FixedSampling sampling;
    LiveRender closed;
    LiveRender open;
    LiveRender wide;
    LiveRender reclosed;
    {
        LiveScene live(sceneOf("", body), kShutterOver);
        ASSERT_TRUE(live.render(&closed));
        ASSERT_TRUE(live.setShutter(-0.25, 0.25));
        ASSERT_TRUE(live.render(&open));
        ASSERT_TRUE(live.setShutter(-0.5, 0.5));
        ASSERT_TRUE(live.render(&wide));
        ASSERT_TRUE(live.setShutter(0, 0));
        ASSERT_TRUE(live.render(&reclosed));
    }
    EXPECT_FALSE(CyclesTestUtils::hasHydraDirtyingError(closed.codingErrors)) << "closed: " << closed.codingErrors;
    expectTheSameEngine(open, "opened");
    expectTheSameEngine(wide, "widened");
    expectTheSameEngine(reclosed, "closed again");

    EXPECT_GE(partlyCovered(open.rgba, true), partlyCovered(closed.rgba, true) + 4)
        << "row: opened " << partlyCovered(open.rgba, true) << ", closed " << partlyCovered(closed.rgba, true) << traceOf(open);
    EXPECT_LE(partlyCovered(open.rgba, false), partlyCovered(closed.rgba, false) + 1)
        << "column: opened " << partlyCovered(open.rgba, false) << ", closed " << partlyCovered(closed.rgba, false) << traceOf(open);
    EXPECT_GE(partlyCovered(wide.rgba, true), partlyCovered(open.rgba, true) + 4)
        << "row: widened " << partlyCovered(wide.rgba, true) << ", opened " << partlyCovered(open.rgba, true) << traceOf(wide);
    EXPECT_LE(partlyCovered(reclosed.rgba, true), partlyCovered(closed.rgba, true) + 1)
        << "row: closed again " << partlyCovered(reclosed.rgba, true) << ", closed " << partlyCovered(closed.rgba, true) << traceOf(reclosed);
    EXPECT_LE(coverageDifferences(reclosed.rgba, closed.rgba), (std::size_t)kSize / 16) << traceOf(reclosed);
}
} // anon namespace

TEST(USDRenderCyclesMotion, TheShutterBlursAMovingTransform)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectTheShutterBlursAlongTheMotion(kMovingCube);
}

TEST(USDRenderCyclesMotion, TheShutterBlursMovingPoints)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectTheShutterBlursAlongTheMotion(kMovingPoints);
}

// Velocities on a single sample of points blur as far as the time samples they stand for would,
// which Cycles only reads them as once a scene index has made them samples.
TEST(USDRenderCyclesMotion, TheShutterBlursAMeshByItsVelocities)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectVelocitiesToBlurAlongTheMotion(velocityCard);
}

TEST(USDRenderCyclesMotion, TheShutterBlursPointsByTheirVelocities)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectVelocitiesToBlurAlongTheMotion(velocityPoint);
}

// Velocities are per second and the shutter is in time codes, so at twice the time codes a second
// twice the velocity moves a shape as far over the shutter.
TEST(USDRenderCyclesMotion, VelocitiesScaleByTheTimeCodesPerSecond)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const FixedSampling sampling;
    std::vector<float> at24;
    ASSERT_TRUE(renderScene(sceneOf(kOpenShutter, velocityCard(24.)), kSize, kSize, HydraRender::eFitModeExpand, 1., true, &at24));
    std::vector<float> at48;
    ASSERT_TRUE(renderScene(sceneOf(kOpenShutter, velocityCard(48.), "    timeCodesPerSecond = 48\n"), kSize, kSize, HydraRender::eFitModeExpand, 1., true, &at48));
    std::vector<float> faster;
    ASSERT_TRUE(renderScene(sceneOf(kOpenShutter, velocityCard(48.)), kSize, kSize, HydraRender::eFitModeExpand, 1., true, &faster));

    EXPECT_LE(coverageDifferences(at48, at24), (std::size_t)kSize / 16);
    EXPECT_NEAR(rampPixels(at48), rampPixels(at24), 1.5) << "at 48 time codes a second " << rampPixels(at48) << ", at 24 " << rampPixels(at24);
    EXPECT_GT(rampPixels(faster), rampPixels(at24) + 3.) << "twice the speed " << rampPixels(faster) << ", at 24 " << rampPixels(at24);
}

// Cycles frames the camera by its path as by the frustum cameraFrustum() gives for it, at the
// fill fit of an image wider than the aperture and at the expand fit of pixels twice as wide as
// tall, and the two framings differ.
TEST(USDRenderCyclesMotion, ThePathFramesAsTheFrustum)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const FixedSampling sampling;
    const std::string text = sceneOf("", kSquares);
    const int width = kSize;
    const int height = kSize / 2;
    const std::size_t pixels = (std::size_t)width * height;

    std::vector<float> fillFrustum;
    ASSERT_TRUE(renderScene(text, width, height, HydraRender::eFitModeFill, 1., false, &fillFrustum));
    std::vector<float> fillPath;
    ASSERT_TRUE(renderScene(text, width, height, HydraRender::eFitModeFill, 1., true, &fillPath));
    EXPECT_LE(coverageDifferences(fillFrustum, fillPath), pixels / 50) << "fill";

    std::vector<float> wideFrustum;
    ASSERT_TRUE(renderScene(text, width, height, HydraRender::eFitModeExpand, 2., false, &wideFrustum));
    std::vector<float> widePath;
    ASSERT_TRUE(renderScene(text, width, height, HydraRender::eFitModeExpand, 2., true, &widePath));
    EXPECT_LE(coverageDifferences(wideFrustum, widePath), pixels / 50) << "pixel aspect 2";

    EXPECT_GT(coverageDifferences(fillPath, widePath), pixels / 10) << "the framings do not differ";
}

// The horizontal and vertical fits of pixels twice as wide as tall, and a vertical aperture
// offset, which the pixel aspect scales as the aperture's height, frame by path as by the frustum.
TEST(USDRenderCyclesMotion, EveryFitAndOffsetFramesAsTheFrustum)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const FixedSampling sampling;
    const int width = kSize;
    const int height = kSize / 2;
    const std::size_t pixels = (std::size_t)width * height;
    struct Case {
        const char* what;
        const char* camera;
        HydraRender::FitModeEnum fit;
    };
    const Case cases[] = {
        { "horizontal", "", HydraRender::eFitModeHorizontal },
        { "vertical", "", HydraRender::eFitModeVertical },
        { "vertical offset", "        float verticalApertureOffset = 4\n", HydraRender::eFitModeExpand },
    };
    for (const Case& c : cases) {
        const std::string text = sceneOf(c.camera, kSquares);
        std::vector<float> frustum;
        ASSERT_TRUE(renderScene(text, width, height, c.fit, 2., false, &frustum)) << c.what;
        std::vector<float> path;
        ASSERT_TRUE(renderScene(text, width, height, c.fit, 2., true, &path)) << c.what;
        EXPECT_LE(coverageDifferences(frustum, path), pixels / 50) << c.what;
    }
}

// Opening the shutter on the live stage, then widening it, blurs body more each time on the same
// engine, and closing it again leaves body as sharp as before. Cycles samples motion over a
// shutter of its own, so its rprims have to sync again over each new one, which under a scene
// index takes dirtying Hydra does not reject.
TEST(USDRenderCyclesMotion, ALiveShutterEditBlursATransformOnTheSameEngine)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectALiveShutterEditToBlurOnTheSameEngine(kMovingCube);
}

TEST(USDRenderCyclesMotion, ALiveShutterEditBlursPointsOnTheSameEngine)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectALiveShutterEditToBlurOnTheSameEngine(kMovingPoints);
}

class USDRenderCyclesMotionCamera
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }
};

// The shutter a USDCamera node authors blurs as the hand-written one does; a closed one stays sharp.
TEST_F(USDRenderCyclesMotionCamera, TheCameraNodesShutterBlursAMovingTransform)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const FixedSampling sampling;
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    const std::string body = std::string("over \"World\"\n{\n") + kMovingCube + "}\n";

    ASSERT_TRUE(ShutterTestRender::setUpCamera(camera, 0., 0.));
    ScenePayload closedScene;
    ASSERT_TRUE(ShutterTestRender::evaluateNode(camera, &closedScene));
    std::vector<float> still;
    ASSERT_TRUE(ShutterTestRender::renderThroughCamera(closedScene, body, kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>(), kSize, kSize, &still));

    ASSERT_TRUE(ShutterTestRender::setUpCamera(camera, -0.25, 0.25));
    ScenePayload openScene;
    ASSERT_TRUE(ShutterTestRender::evaluateNode(camera, &openScene));
    std::vector<float> blurred;
    ASSERT_TRUE(ShutterTestRender::renderThroughCamera(openScene, body, kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>(), kSize, kSize, &blurred));

    expectBlurredAlongTheMotion(still, blurred);
}
