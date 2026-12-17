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

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <pxr/base/plug/registry.h>
#include <pxr/base/vt/dictionary.h>

#include "CyclesTestUtils.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/ScenePayload.h"

#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"

NATRON_NAMESPACE_USING

// scene-volume.usda: an unbound volume in front of a white emissive card, seen through /World/Cam
// at kSize x kSize. Its density and velocity fields come from volume-sphere.0001.vdb on frame 1,
// a sphere left of centre, and volume-sphere.0002.vdb on frame 2, the same sphere right of it
// (make-volume-fixtures.py). The fixtures are committed rather than written here: writing them
// would initialise OpenVDB in this process, which the Cycles delegate has to do itself.
namespace {
const char* const kScene = NATRON_TESTS_FIXTURES_DIR "/scene-volume.usda";
const char* const kCamera = "/World/Cam";
const int kSize = 64;
// The camera sees 15.27 pixels per unit at the volume: the sphere's centre, x = -0.625 on frame 1
// and +0.625 on frame 2, falls on column 22 or 41 of the middle rows.
const int kLeftX = 22;
const int kRightX = 41;
const int kMiddleY = 32;
const int kHalfWindow = 2;
// Just right of the frame 1 sphere's right edge (x = -0.125, column 30), where a sphere moving
// right blurs into.
const int kTrailX0 = 31;
const int kTrailX1 = 34;

const char* const kMeshOnly = "over \"World\"\n"
                              "{\n"
                              "    over \"Smoke\" (\n"
                              "        active = false\n"
                              "    )\n"
                              "    {\n"
                              "    }\n"
                              "}\n";
const char* const kWrongGridName = "over \"World\"\n"
                                   "{\n"
                                   "    over \"Smoke\"\n"
                                   "    {\n"
                                   "        over \"density\"\n"
                                   "        {\n"
                                   "            token fieldName = \"nothing\"\n"
                                   "        }\n"
                                   "    }\n"
                                   "}\n";
// An emission field reading grid of the density field's file: temperature, a float grid 1 at the
// sphere's centre and 0 at its surface, or velocity, a vec3s one. It takes the density field's
// time-sampled paths by reference, as they are anchored to the scene's layer and not to this one.
// With material, the volume is bound to a MoonRay BaseVolume of an orange emission colour, as
// USDVolumeMaterial authors it.
std::string
emissionOverride(const std::string& grid,
                 bool material)
{
    std::string text = "over \"World\"\n"
                       "{\n";
    text += material ? "    over \"Smoke\" (\n"
                       "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                       "    )\n"
                       "    {\n"
                       "        rel material:binding = </World/Looks/Fire>\n"
                     : "    over \"Smoke\"\n"
                       "    {\n";
    text += "        rel field:emission = </World/Smoke/emission>\n"
            "\n"
            "        def OpenVDBAsset \"emission\" (\n"
            "            prepend references = </World/Smoke/density>\n"
            "        )\n"
            "        {\n"
            "            token fieldName = \""
        + grid + "\"\n"
                 "        }\n"
                 "    }\n";
    if (material) {
        text += "\n"
                "    over \"Looks\"\n"
                "    {\n"
                "        def Material \"Fire\"\n"
                "        {\n"
                "            token outputs:moonray:volume.connect = </World/Looks/Fire/Volume.outputs:volume>\n"
                "\n"
                "            def Shader \"Volume\"\n"
                "            {\n"
                "                uniform token info:id = \"BaseVolume\"\n"
                "                color3f inputs:emission_color = (1, 0.45, 0.1)\n"
                "                float inputs:emission_intensity = 5\n"
                "                token outputs:volume\n"
                "            }\n"
                "        }\n"
                "    }\n";
    }

    return text + "}\n";
}
const char* const kSurfaceOnlyMaterial = "over \"World\"\n"
                                         "{\n"
                                         "    over \"Smoke\" (\n"
                                         "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                         "    )\n"
                                         "    {\n"
                                         "        rel material:binding = </World/Looks/SurfaceOnly>\n"
                                         "    }\n"
                                         "\n"
                                         "    over \"Looks\"\n"
                                         "    {\n"
                                         "        def Material \"SurfaceOnly\"\n"
                                         "        {\n"
                                         "            token outputs:surface.connect = </World/Looks/SurfaceOnly/Surface.outputs:surface>\n"
                                         "\n"
                                         "            def Shader \"Surface\"\n"
                                         "            {\n"
                                         "                uniform token info:id = \"UsdPreviewSurface\"\n"
                                         "                color3f inputs:diffuseColor = (0.5, 0.5, 0.5)\n"
                                         "                token outputs:surface\n"
                                         "            }\n"
                                         "        }\n"
                                         "    }\n"
                                         "}\n";
const char* const kOpenShutter = "over \"World\"\n"
                                 "{\n"
                                 "    over \"Cam\"\n"
                                 "    {\n"
                                 "        double shutter:close = 0.25\n"
                                 "        double shutter:open = -0.25\n"
                                 "    }\n"
                                 "}\n";
// The camera's shutter of kOpenShutter, and the frame 1 sphere of volume-sphere-dilated.0001.vdb,
// whose velocity reaches past its density.
const char* const kDilatedVelocity = "over \"World\"\n"
                                     "{\n"
                                     "    over \"Smoke\"\n"
                                     "    {\n"
                                     "        over \"density\"\n"
                                     "        {\n"
                                     "            asset filePath.timeSamples = { 1: @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere-dilated.0001.vdb@ }\n"
                                     "        }\n"
                                     "        over \"velocity\"\n"
                                     "        {\n"
                                     "            asset filePath.timeSamples = { 1: @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere-dilated.0001.vdb@ }\n"
                                     "        }\n"
                                     "    }\n"
                                     "}\n";
const char* const kDilatedVelocityOpenShutter = "over \"World\"\n"
                                                "{\n"
                                                "    over \"Cam\"\n"
                                                "    {\n"
                                                "        double shutter:close = 0.25\n"
                                                "        double shutter:open = -0.25\n"
                                                "    }\n"
                                                "    over \"Smoke\"\n"
                                                "    {\n"
                                                "        over \"density\"\n"
                                                "        {\n"
                                                "            asset filePath.timeSamples = { 1: @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere-dilated.0001.vdb@ }\n"
                                                "        }\n"
                                                "        over \"velocity\"\n"
                                                "        {\n"
                                                "            asset filePath.timeSamples = { 1: @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere-dilated.0001.vdb@ }\n"
                                                "        }\n"
                                                "    }\n"
                                                "}\n";

// The fields' frame 1 grids, authored in a layer of its own so that a test can edit them in place.
// The fields move to another file together: MoonRay reads all of a volume's fields from one file.
const char* const kDensityPath = "/World/Smoke/density.filePath";
const char* const kVelocityPath = "/World/Smoke/velocity.filePath";
const char* const kFrame1Grid = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb";
const char* const kFrame2Grid = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0002.vdb";
const std::string kFieldsOnFrame1 = std::string("over \"World\"\n"
                                                "{\n"
                                                "    over \"Smoke\"\n"
                                                "    {\n"
                                                "        over \"density\"\n"
                                                "        {\n"
                                                "            asset filePath.timeSamples = { 1: @")
    + kFrame1Grid + "@ }\n"
                    "        }\n"
                    "        over \"velocity\"\n"
                    "        {\n"
                    "            asset filePath.timeSamples = { 1: @"
    + kFrame1Grid + "@ }\n"
                    "        }\n"
                    "    }\n"
                    "}\n";

// kDilatedVelocity on a stage of timeCodesPerSecond, the shutter open halfShutter frames either
// side of the frame.
std::string
dilatedVelocityAt(double timeCodesPerSecond,
                  double halfShutter)
{
    char text[4096];
    std::snprintf(text, sizeof(text),
                  "(\n"
                  "    timeCodesPerSecond = %g\n"
                  ")\n"
                  "over \"World\"\n"
                  "{\n"
                  "    over \"Cam\"\n"
                  "    {\n"
                  "        double shutter:close = %g\n"
                  "        double shutter:open = %g\n"
                  "    }\n"
                  "    over \"Smoke\"\n"
                  "    {\n"
                  "        over \"density\"\n"
                  "        {\n"
                  "            asset filePath.timeSamples = { 1: @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere-dilated.0001.vdb@ }\n"
                  "        }\n"
                  "        over \"velocity\"\n"
                  "        {\n"
                  "            asset filePath.timeSamples = { 1: @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere-dilated.0001.vdb@ }\n"
                  "        }\n"
                  "    }\n"
                  "}\n",
                  timeCodesPerSecond, halfShutter, -halfShutter);

    return text;
}

// The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa. Set before
// the first EGL use, as the render thread's context is made once.
void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

// True when the test must stop: no 4.5 context could be made, which fails the test only under
// NATRON_TEST_REQUIRE_GL=1.
bool
skipWithoutGL()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::printf("[  SKIPPED ] Storm: %s\n", error.c_str());

    return true;
}

// The bundled gtest has no GTEST_SKIP, so the test returns early on false;
// NATRON_TEST_REQUIRE_MOONRAY=1 turns that skip into a failure.
bool
moonRayOrSkip()
{
    if (PXR_NS::PlugRegistry::GetInstance().GetPluginWithName("hd_moonray")) {
        return true;
    }
    const char* reason = "OpenUSD has no hd_moonray plug-in registered; this build image predates the "
                         "MoonRay render delegate (tools/ci/local/build-moonray.sh), or the CPU lacks AVX2";
    const char* require = std::getenv("NATRON_TEST_REQUIRE_MOONRAY");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << "NATRON_TEST_REQUIRE_MOONRAY=1 but " << reason;
    } else {
        std::printf("[  SKIPPED ] %s\n", reason);
    }

    return false;
}

// Fixed sampling for the path tracers while a test runs.
class RendererSettings {
public:
    explicit RendererSettings(const std::string& renderer)
        : _renderer(renderer)
    {
        if (renderer == kRenderDelegateCyclesId) {
            HydraRender::setRendererSettings(renderer, CyclesTestUtils::fixedSampling(16));
        } else if (renderer == kMoonRayRendererId) {
            std::map<std::string, PXR_NS::VtValue> settings;
            settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(4);
            HydraRender::setRendererSettings(renderer, settings);
        }
    }

    ~RendererSettings()
    {
        HydraRender::setRendererSettings(_renderer, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
    }

private:
    std::string _renderer;
};

struct Render {
    std::vector<float> rgba;
    std::string warning;
    std::string errors;
    // Every TfError posted while it rendered, on any thread, function first.
    std::string codingErrors;
    HydraRender::RenderTrace trace;
};

using CyclesTestUtils::CodingErrors;

// For a failure that may be a render the delegate cut short.
std::string
traceOf(const Render& render)
{
    const HydraRender::RenderTrace& t = render.trace;

    return std::string(" (") + (t.freshEngine ? "fresh" : "reused") + " engine, " + (t.watched ? "watched" : "trusted") + ", " + std::to_string(t.passes) + " passes, " + std::to_string(t.remakes) + " remakes, " + std::to_string(t.mismatches) + " mismatches, " + std::to_string(t.samples) + " samples, resets requested " + std::to_string(t.resetsRequested) + " written " + std::to_string(t.resetsWritten) + " converged " + std::to_string(t.resetsConverged) + ", " + (t.converged ? "converged" : "not converged") + ")";
}

// The active voxels of grid in the .vdb file at path, or why they could not be counted. Read in
// this process after the delegate's own reads, so it says whether the file holds an empty grid,
// not what the delegate loaded.
std::string
fileVoxelsOf(const std::string& path,
             const std::string& grid)
{
    GeoVDBGridBaseConstPtr read;
    std::string error;
    if (!geoReadVDBGrid(path, grid, &read, &error)) {
        return path + " (" + grid + "): unreadable: " + error;
    }
    if (!read) {
        return path + " (" + grid + "): no such grid";
    }

    return path + " (" + grid + "): " + std::to_string((unsigned long long)read->activeVoxelCount()) + " active voxels";
}

// Everything the render reported, for a failure that may be a volume the delegate rendered empty.
std::string
diagnosisOf(const Render& render)
{
    const HydraRender::RenderTrace& t = render.trace;

    return traceOf(render) + "\n  delegate memory " + std::to_string(t.memory) + " bytes, load " + std::to_string(t.loadSeconds) + " s of " + std::to_string(t.totalSeconds) + " s, status \"" + t.status + "\"\n  passes that changed the delegate's state (" + std::to_string(t.timeline.omitted()) + " more not kept):\n" + t.timeline.text() + "  warning: " + render.warning + "\n  errors: " + render.errors + "\n  coding errors: " + render.codingErrors;
}

// Renders of kScene with overrides layered on top by one owner, whose engine and stage last from
// one render to the next until the session ends: a change of time alone then reaches the delegate
// as an edit of the scene it already holds, not as a new scene. A CPU delegate's engine renders on
// `threads` threads, or on any count when it is 0.
class Session {
public:
    Session(const std::string& renderer,
            const std::string& overrides,
            int threads = 0)
        : _renderer(renderer)
        , _threads(threads)
    {
        _stage = PXR_NS::UsdStage::Open(kScene);
        if (!_stage) {
            ADD_FAILURE() << "the volume scene did not open";

            return;
        }
        _valid = replaceOverrides(overrides);
    }

    ~Session()
    {
        HydraRender::forget(this);
    }

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    /**
     * Layers overrides on kScene in place of the session's, as a new scene for the same owner:
     * its engine and stage stay, and take the new layers as an edit. False after a gtest failure.
     **/
    bool replaceOverrides(const std::string& overrides)
    {
        _scene = SceneOps::appendLayer(ScenePayload(), _stage->GetRootLayer(), 1);
        _overrides.Reset();
        if (overrides.empty()) {
            return true;
        }
        _overrides = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        if (!_overrides->ImportFromString("#usda 1.0\n" + overrides)) {
            ADD_FAILURE() << "the overrides do not parse:\n"
                          << overrides;

            return false;
        }
        _scene = SceneOps::appendLayer(_scene, _overrides, (U64)std::hash<std::string>()(overrides) | 2);

        return true;
    }

    // False after a gtest failure.
    bool render(double time,
                Render* render)
    {
        std::string error;
        bool failed = false;
        if (tryRender(time, render, &error, &failed)) {
            return true;
        }
        if (!failed) {
            ADD_FAILURE() << _renderer << " at " << time << ": " << error;
        }

        return false;
    }

    // As render(), but a render that fails sets *error rather than failing the test; *failed is
    // set after a gtest failure.
    bool tryRender(double time,
                   Render* render,
                   std::string* error,
                   bool* failed)
    {
        *failed = true;
        if (!_valid) {
            return false;
        }
        HydraRender::Request request;
        request.owner = this;
        request.scene = _scene;
        request.time = PXR_NS::UsdTimeCode(time);
        request.width = kSize;
        request.height = kSize;
        request.renderer = _renderer;
        request.threads = _threads;
        if (!HydraRender::cameraFrustum(_stage, PXR_NS::SdfPath(kCamera), request.time, 1., HydraRender::eFitModeExpand, &request.frustum, error)) {
            ADD_FAILURE() << *error;

            return false;
        }
        request.camera = PXR_NS::SdfPath(kCamera);
        request.fit = HydraRender::eFitModeExpand;
        request.pixelAspect = 1.;
        HydraRender::Result result;
        bool rendered = false;
        {
            const CodingErrors codingErrors;
            rendered = HydraRender::render(request, &result, error);
            render->codingErrors = codingErrors.text();
        }
        if (!rendered) {
            *failed = false;

            return false;
        }
        if (result.rgba.size() != (std::size_t)kSize * (std::size_t)kSize * 4) {
            ADD_FAILURE() << _renderer << " rendered " << result.rgba.size() << " values";

            return false;
        }
        render->rgba = result.rgba;
        render->warning = result.warning;
        render->errors = result.errors;
        render->trace = result.trace;

        return true;
    }

    /**
     * Edits the overrides layer in place behind the write barrier, as a reload edits a layer read
     * from a file: the engine's stage keeps its layer stack and hears only of the specs edit
     * touches, so the delegate sees a change to the prims it holds rather than new ones. False
     * after a gtest failure.
     **/
    bool editOverrides(const std::function<void(const PXR_NS::SdfLayerRefPtr& layer)>& edit)
    {
        if (!_valid || !_overrides) {
            ADD_FAILURE() << "the session has no overrides layer to edit";

            return false;
        }
        std::string error;
        if (!SceneWriteBarrier::runExclusive([&]() { edit(_overrides); }, &error)) {
            ADD_FAILURE() << error;

            return false;
        }

        return true;
    }

private:
    std::string _renderer;
    int _threads;
    PXR_NS::UsdStageRefPtr _stage;
    PXR_NS::SdfLayerRefPtr _overrides;
    ScenePayload _scene;
    bool _valid = false;
};

// kScene at time with overrides layered on top, rendered by renderer with an engine of its own.
// False after a gtest failure.
bool
renderScene(const std::string& renderer,
            double time,
            const std::string& overrides,
            Render* render)
{
    Session session(renderer, overrides);

    return session.render(time, render);
}

// The mean of the red, green and blue of columns x0 to x1 of the rows around the middle.
float
meanOf(const Render& render,
       int x0,
       int x1)
{
    double sum = 0.;
    int count = 0;
    for (int y = kMiddleY - kHalfWindow; y <= kMiddleY + kHalfWindow; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const std::size_t i = ((std::size_t)y * (std::size_t)kSize + (std::size_t)x) * 4;
            sum += render.rgba[i] + render.rgba[i + 1] + render.rgba[i + 2];
            count += 3;
        }
    }

    return (float)(sum / count);
}

float
leftOf(const Render& render)
{
    return meanOf(render, kLeftX - kHalfWindow, kLeftX + kHalfWindow);
}

float
rightOf(const Render& render)
{
    return meanOf(render, kRightX - kHalfWindow, kRightX + kHalfWindow);
}

// The fraction of the card's lit pixels the volume darkens below 0.9 of the card alone. The
// sphere covers about 4% of the frame; a volume rendered without its density covers none.
float
coverageOf(const Render& render,
           const Render& card)
{
    if (render.rgba.size() != card.rgba.size()) {
        return 0.f;
    }
    int lit = 0;
    int darkened = 0;
    for (std::size_t i = 0; i + 3 < card.rgba.size(); i += 4) {
        const float cardSum = card.rgba[i] + card.rgba[i + 1] + card.rgba[i + 2];
        if (cardSum < 0.3f) {
            continue;
        }
        ++lit;
        if (render.rgba[i] + render.rgba[i + 1] + render.rgba[i + 2] < 0.9f * cardSum) {
            ++darkened;
        }
    }

    return (lit > 0) ? (float)darkened / (float)lit : 0.f;
}

const float kMinCoverage = 0.01f;

bool
hasVolumeWarning(const Render& render)
{
    std::istringstream lines(render.warning);
    std::string line;
    while (std::getline(lines, line)) {
        if (DelegateSupport::isVolumeWarningLine(line)) {
            return true;
        }
    }

    return false;
}

// The typed read of an empty VtValue, which a delegate's volume sync once hit for every volume.
void
expectNoFailedGet(const std::string& renderer,
                  const Render& render)
{
    EXPECT_EQ(std::string::npos, render.errors.find("_FailGet")) << renderer << ": " << render.errors;
    EXPECT_EQ(std::string::npos, render.codingErrors.find("_FailGet")) << renderer << ": " << render.codingErrors;
    EXPECT_EQ(std::string::npos, render.codingErrors.find("from empty VtValue")) << renderer << ": " << render.codingErrors;
}

/**
 * The volume darkens the card behind the sphere on its own side only: the left on frame 1, the
 * right on frame 2, against the card without the volume. The volume is rendered first: for Cycles
 * that is the process's first OpenVDB read, which the delegate must have initialised the library
 * for, whereas the warning check after it initialises it for every later one. Frame 2 is rendered
 * by frame 1's engine, so only the field's new path reaching the volume it binds can move it.
 **/
void
expectTheVolumeDarkensItsSide(const std::string& renderer)
{
    const RendererSettings settings(renderer);
    Render frame1;
    Render frame2;
    {
        Session sequence(renderer, std::string());
        ASSERT_TRUE(sequence.render(1., &frame1));
        ASSERT_TRUE(sequence.render(2., &frame2));
    }
    EXPECT_FALSE(hasVolumeWarning(frame1)) << frame1.warning;
    EXPECT_FALSE(hasVolumeWarning(frame2)) << frame2.warning;
    expectNoFailedGet(renderer, frame1);
    expectNoFailedGet(renderer, frame2);
    EXPECT_FALSE(frame2.trace.freshEngine) << renderer << ": frame 2" << traceOf(frame2);
    EXPECT_EQ(0, frame2.trace.remakes) << renderer << ": frame 2" << traceOf(frame2);
    Render card;
    ASSERT_TRUE(renderScene(renderer, 1., kMeshOnly, &card));
    ASSERT_GT(leftOf(card), 0.1f) << renderer << " does not draw the card";
    ASSERT_GT(rightOf(card), 0.1f) << renderer << " does not draw the card";

    EXPECT_LT(leftOf(frame1), 0.6f * leftOf(card)) << renderer << ": frame 1 left " << leftOf(frame1) << ", card " << leftOf(card) << traceOf(frame1);
    EXPECT_GT(rightOf(frame1), 0.9f * rightOf(card)) << renderer << ": frame 1 right " << rightOf(frame1) << ", card " << rightOf(card) << traceOf(frame1);
    EXPECT_GT(leftOf(frame2), 0.9f * leftOf(card)) << renderer << ": frame 2 left " << leftOf(frame2) << ", card " << leftOf(card) << traceOf(frame2);
    EXPECT_LT(rightOf(frame2), 0.6f * rightOf(card)) << renderer << ": frame 2 right " << rightOf(frame2) << ", card " << rightOf(card) << traceOf(frame2);
}

/**
 * Pointing the fields at the frame 2 grids on the live stage moves the sphere from the left to the
 * right without a change of frame, on frame 1's engine: only the edited fields reaching the volume
 * they bind can move it. Under a scene index the renderer has to declare and forward that
 * dependency; Hydra rejects a field marking the volume dirty itself with a coding error. The
 * renders keep one thread count, since a count other than its engine's makes the engine again.
 **/
void
expectALiveFieldEditMovesTheVolume(const std::string& renderer)
{
    const RendererSettings settings(renderer);
    Render before;
    Render after;
    {
        Session live(renderer, kFieldsOnFrame1, 2);
        ASSERT_TRUE(live.render(1., &before));
        ASSERT_TRUE(live.editOverrides([](const PXR_NS::SdfLayerRefPtr& layer) {
            layer->SetTimeSample(PXR_NS::SdfPath(kDensityPath), 1., PXR_NS::VtValue(PXR_NS::SdfAssetPath(kFrame2Grid)));
            layer->SetTimeSample(PXR_NS::SdfPath(kVelocityPath), 1., PXR_NS::VtValue(PXR_NS::SdfAssetPath(kFrame2Grid)));
        }));
        ASSERT_TRUE(live.render(1., &after));
    }
    EXPECT_FALSE(hasVolumeWarning(before)) << before.warning;
    EXPECT_FALSE(hasVolumeWarning(after)) << after.warning;
    expectNoFailedGet(renderer, before);
    expectNoFailedGet(renderer, after);
    EXPECT_FALSE(CyclesTestUtils::hasHydraDirtyingError(before.codingErrors)) << renderer << ": before the edit: " << before.codingErrors;
    EXPECT_FALSE(CyclesTestUtils::hasHydraDirtyingError(after.codingErrors)) << renderer << ": after the edit: " << after.codingErrors;
    EXPECT_FALSE(after.trace.freshEngine) << renderer << ": after the edit" << traceOf(after);
    EXPECT_EQ(0, after.trace.remakes) << renderer << ": after the edit" << traceOf(after);
    Render card;
    ASSERT_TRUE(renderScene(renderer, 1., kMeshOnly, &card));
    ASSERT_GT(leftOf(card), 0.1f) << renderer << " does not draw the card";
    ASSERT_GT(rightOf(card), 0.1f) << renderer << " does not draw the card";

    // Checked before the position, so a volume rendered empty fails with its own message.
    const float coverageBefore = coverageOf(before, card);
    const float coverageAfter = coverageOf(after, card);
    std::printf("%s live edit: coverage before %g, after %g\nbefore:%s\nafter:%s\n", renderer.c_str(), coverageBefore, coverageAfter, diagnosisOf(before).c_str(), diagnosisOf(after).c_str());
    EXPECT_GT(coverageBefore, kMinCoverage) << renderer << ": the volume rendered empty before the edit, " << coverageBefore << " of the card darkened; " << fileVoxelsOf(kFrame1Grid, "density") << diagnosisOf(before);
    EXPECT_GT(coverageAfter, kMinCoverage) << renderer << ": the volume rendered empty after the edit, " << coverageAfter << " of the card darkened; " << fileVoxelsOf(kFrame2Grid, "density") << diagnosisOf(after);
    EXPECT_LT(leftOf(before), 0.6f * leftOf(card)) << renderer << ": " << kFrame1Grid << " left " << leftOf(before) << ", card " << leftOf(card) << diagnosisOf(before);
    EXPECT_GT(rightOf(before), 0.9f * rightOf(card)) << renderer << ": " << kFrame1Grid << " right " << rightOf(before) << ", card " << rightOf(card) << diagnosisOf(before);
    EXPECT_GT(leftOf(after), 0.9f * leftOf(card)) << renderer << ": edited left " << leftOf(after) << ", card " << leftOf(card) << diagnosisOf(after);
    EXPECT_LT(rightOf(after), 0.6f * rightOf(card)) << renderer << ": edited right " << rightOf(after) << ", card " << rightOf(card) << diagnosisOf(after);
}

// A density field naming a grid its file lacks draws nothing, and the render warns of it.
void
expectAWrongGridNameDrawsNothing(const std::string& renderer)
{
    const RendererSettings settings(renderer);
    Render wrong;
    ASSERT_TRUE(renderScene(renderer, 1., kWrongGridName, &wrong));
    Render card;
    ASSERT_TRUE(renderScene(renderer, 1., kMeshOnly, &card));
    EXPECT_GT(leftOf(wrong), 0.9f * leftOf(card)) << renderer << ": left " << leftOf(wrong) << ", card " << leftOf(card);
    EXPECT_GT(rightOf(wrong), 0.9f * rightOf(card)) << renderer << ": right " << rightOf(wrong) << ", card " << rightOf(card);
    EXPECT_NE(std::string::npos, wrong.warning.find("finds no grid of the given name for volume fields: /World/Smoke (density): nothing")) << wrong.warning;
}

// A material with a surface but no volume output leaves the volume its default volume shader, as
// when nothing is bound.
void
expectASurfaceOnlyMaterialKeepsTheDefaultVolume(const std::string& renderer)
{
    const RendererSettings settings(renderer);
    Render bound;
    ASSERT_TRUE(renderScene(renderer, 1., kSurfaceOnlyMaterial, &bound));
    Render card;
    ASSERT_TRUE(renderScene(renderer, 1., kMeshOnly, &card));
    ASSERT_GT(leftOf(card), 0.1f) << renderer << " does not draw the card";
    EXPECT_LT(leftOf(bound), 0.6f * leftOf(card)) << renderer << ": left " << leftOf(bound) << ", card " << leftOf(card) << traceOf(bound);
    EXPECT_GT(rightOf(bound), 0.9f * rightOf(card)) << renderer << ": right " << rightOf(bound) << ", card " << rightOf(card) << traceOf(bound);
}

// With the shutter open a quarter frame either side of frame 1, the velocity field blurs the
// sphere along its motion, into the card right of where it sits at the frame. still and open are
// the overrides of the render with a closed shutter and of the one with it open.
void
expectVelocityBlursTheVolume(const std::string& renderer,
                             const std::string& still = std::string(),
                             const std::string& open = kOpenShutter)
{
    const RendererSettings settings(renderer);
    Render stillRender;
    ASSERT_TRUE(renderScene(renderer, 1., still, &stillRender));
    Render blurred;
    ASSERT_TRUE(renderScene(renderer, 1., open, &blurred));
    const float stillTrail = meanOf(stillRender, kTrailX0, kTrailX1);
    const float blurredTrail = meanOf(blurred, kTrailX0, kTrailX1);
    EXPECT_LT(blurredTrail, 0.95f * stillTrail) << renderer << ": blurred " << blurredTrail << ", still " << stillTrail << traceOf(blurred) << blurred.errors << blurred.codingErrors;
}

// Velocity is in units a second, so the stage's rate decides how far a shutter in time codes
// moves the volume: at 48 a second a shutter twice as long blurs as the 24 a second one does,
// and one as long blurs less.
void
expectTheRateScalesTheVelocity(const std::string& renderer)
{
    const RendererSettings settings(renderer);
    Render still;
    ASSERT_TRUE(renderScene(renderer, 1., kDilatedVelocity, &still));
    Render at24;
    ASSERT_TRUE(renderScene(renderer, 1., dilatedVelocityAt(24., 0.25), &at24));
    Render at48SameSeconds;
    ASSERT_TRUE(renderScene(renderer, 1., dilatedVelocityAt(48., 0.5), &at48SameSeconds));
    Render at48HalfSeconds;
    ASSERT_TRUE(renderScene(renderer, 1., dilatedVelocityAt(48., 0.25), &at48HalfSeconds));
    const float stillTrail = meanOf(still, kTrailX0, kTrailX1);
    const float darkened24 = stillTrail - meanOf(at24, kTrailX0, kTrailX1);
    const float darkened48Same = stillTrail - meanOf(at48SameSeconds, kTrailX0, kTrailX1);
    const float darkened48Half = stillTrail - meanOf(at48HalfSeconds, kTrailX0, kTrailX1);
    ASSERT_GT(darkened24, 0.05f * stillTrail) << renderer << ": the 24 a second shutter does not blur, still " << stillTrail << traceOf(at24) << at24.errors << at24.codingErrors;
    EXPECT_NEAR(darkened48Same, darkened24, 0.3f * darkened24) << renderer << ": the same seconds at 48 a second blur otherwise" << traceOf(at48SameSeconds) << at48SameSeconds.errors << at48SameSeconds.codingErrors << "; at 24" << traceOf(at24);
    EXPECT_LT(darkened48Half, 0.8f * darkened24) << renderer << ": half the seconds at 48 a second blur as far as at 24" << traceOf(at48HalfSeconds);
}

// One owner renders at 24 a second, then at 48 with the same shutter in time codes: its engine must
// take the new rate, which halves how far the velocity moves the volume, though nothing else changed.
void
expectALiveStageRateEditChangesTheBlur(const std::string& renderer)
{
    const RendererSettings settings(renderer);
    Render still;
    ASSERT_TRUE(renderScene(renderer, 1., kDilatedVelocity, &still));
    Session session(renderer, dilatedVelocityAt(24., 0.25));
    Render at24;
    ASSERT_TRUE(session.render(1., &at24));
    ASSERT_TRUE(session.replaceOverrides(dilatedVelocityAt(48., 0.25)));
    Render at48;
    ASSERT_TRUE(session.render(1., &at48));
    const float stillTrail = meanOf(still, kTrailX0, kTrailX1);
    const float darkened24 = stillTrail - meanOf(at24, kTrailX0, kTrailX1);
    const float darkened48 = stillTrail - meanOf(at48, kTrailX0, kTrailX1);
    ASSERT_GT(darkened24, 0.05f * stillTrail) << renderer << ": the 24 a second shutter does not blur, still " << stillTrail << traceOf(at24) << at24.errors;
    EXPECT_LT(darkened48, 0.8f * darkened24) << renderer << ": the edit to 48 a second blurs as far as 24 did" << traceOf(at48) << at48.errors;
}

// "<grid>:<reads>": Cycles engines made while this lasts fail the first reads of that grid, counted
// afresh for each engine, as a read that fails under load does. It takes the place of
// RendererSettings' Cycles settings, and puts them back when it ends.
class FieldLoadFailures {
public:
    explicit FieldLoadFailures(const std::string& spec)
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, withFailures(spec));
    }

    ~FieldLoadFailures()
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
    }

    FieldLoadFailures(const FieldLoadFailures&) = delete;
    FieldLoadFailures& operator=(const FieldLoadFailures&) = delete;

private:
    static std::map<std::string, PXR_NS::VtValue> withFailures(const std::string& spec)
    {
        std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(16);
        settings["natron:testFieldLoadFailures"] = PXR_NS::VtValue(spec);

        return settings;
    }
};

const char* const kVelocityField = "/World/Smoke/velocity";

// A velocity grid whose first read fails is read again: the render blurs as it would have, and
// says the read failed.
void
expectAVelocityFieldThatFailsOnceIsLoadedAgain(const std::string& renderer)
{
    const RendererSettings settings(renderer);
    Render still;
    ASSERT_TRUE(renderScene(renderer, 1., kDilatedVelocity, &still));
    Render blurred;
    {
        const FieldLoadFailures failures("velocity:1");
        ASSERT_TRUE(renderScene(renderer, 1., kDilatedVelocityOpenShutter, &blurred));
    }
    const float stillTrail = meanOf(still, kTrailX0, kTrailX1);
    const float blurredTrail = meanOf(blurred, kTrailX0, kTrailX1);
    EXPECT_LT(blurredTrail, 0.95f * stillTrail) << renderer << ": blurred " << blurredTrail << ", still " << stillTrail << traceOf(blurred) << blurred.errors;
    EXPECT_NE(std::string::npos, blurred.errors.find(kVelocityField)) << renderer << ": " << blurred.errors;
}

// A velocity grid that never reads fails the render: a converged frame of the volume standing
// still would pass for the blurred one.
void
expectAVelocityFieldThatNeverLoadsFailsTheRender(const std::string& renderer)
{
    const RendererSettings settings(renderer);
    Session session(renderer, kDilatedVelocityOpenShutter);
    Render render;
    std::string error;
    bool failed = false;
    bool rendered = false;
    {
        const FieldLoadFailures failures("velocity:1000000");
        rendered = session.tryRender(1., &render, &error, &failed);
    }
    ASSERT_FALSE(failed);
    EXPECT_FALSE(rendered) << renderer << " returned a frame, trail " << meanOf(render, kTrailX0, kTrailX1) << traceOf(render) << render.errors;
    EXPECT_NE(std::string::npos, error.find(kVelocityField)) << renderer << ": " << error;
}

// The stats of a converged Cycles frame of reset 1, with motion blur as rendered and the volumes
// Cycles counted with a velocity field and moving by it.
PXR_NS::VtDictionary
frameStats(bool motionBlur,
           const PXR_NS::GfVec2f& shutter,
           int withVelocity,
           int withMotion)
{
    PXR_NS::VtDictionary stats;
    stats["renderedReset"] = PXR_NS::VtValue(std::uint64_t(1));
    stats["resetsConverged"] = PXR_NS::VtValue(std::uint64_t(1));
    stats["resetsRequested"] = PXR_NS::VtValue(std::uint64_t(1));
    stats["fieldLoadRetryPending"] = PXR_NS::VtValue(false);
    stats["motionBlur"] = PXR_NS::VtValue(motionBlur);
    stats["motionShutter"] = PXR_NS::VtValue(shutter);
    stats["volumesWithVelocityField"] = PXR_NS::VtValue(withVelocity);
    stats["volumesWithMotion"] = PXR_NS::VtValue(withMotion);
    stats["timeCodesPerSecond"] = PXR_NS::VtValue(24.);

    return stats;
}

// kScene under overrides, as a session layer.
PXR_NS::UsdStageRefPtr
checkedStage(const std::string& overrides)
{
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(kScene);
    if (stage && !overrides.empty() && !stage->GetSessionLayer()->ImportFromString("#usda 1.0\n" + overrides)) {
        return PXR_NS::UsdStageRefPtr();
    }

    return stage;
}

HydraRender::CyclesFrameCheck
checkFrame(const PXR_NS::VtDictionary& stats,
           const PXR_NS::UsdStageRefPtr& stage,
           bool remade = false,
           const PXR_NS::SdfPath& cameraPath = PXR_NS::SdfPath(kCamera))
{
    return HydraRender::checkCyclesFrame(stats, stage, cameraPath, PXR_NS::UsdTimeCode(1.), nullptr, remade);
}

const PXR_NS::GfVec2f kQuarterShutter(-0.25f, 0.25f);
} // anon namespace

// Each renderer has a suite of its own, so each runs in its own process: Storm's OpenVDB reader
// initialises the library, which would hide a Cycles delegate that does not.
TEST(VolumeRenderStorm, TheVolumeDarkensItsSide)
{
    if (skipWithoutGL()) {
        return;
    }
    expectTheVolumeDarkensItsSide(kRenderDelegateStormId);
}

TEST(VolumeRenderStorm, AWrongGridNameDrawsNothing)
{
    if (skipWithoutGL()) {
        return;
    }
    expectAWrongGridNameDrawsNothing(kRenderDelegateStormId);
}

// One owner's renders at one time, the limit changed between them: the warning an earlier render
// worked out is kept only while the limit it was worked out under holds.
TEST(VolumeRenderStorm, TheDownsampleWarningFollowsTheTextureMemoryLimit)
{
    if (skipWithoutGL()) {
        return;
    }
    const RendererSettings restore(kRenderDelegateStormId);
    const char* const key = "volumeMaxTextureMemoryPerField";
    const std::string downsampled = "at a lower resolution";
    Session session(kRenderDelegateStormId, std::string());
    std::map<std::string, PXR_NS::VtValue> settings;

    settings[key] = PXR_NS::VtValue(0.0001f);
    HydraRender::setRendererSettings(kRenderDelegateStormId, settings);
    Render under;
    ASSERT_TRUE(session.render(1., &under));
    EXPECT_NE(std::string::npos, under.warning.find(downsampled)) << under.warning;
    EXPECT_NE(std::string::npos, under.warning.find("/World/Smoke (density)")) << under.warning;

    settings[key] = PXR_NS::VtValue(100000.f);
    HydraRender::setRendererSettings(kRenderDelegateStormId, settings);
    Render raised;
    ASSERT_TRUE(session.render(1., &raised));
    EXPECT_EQ(std::string::npos, raised.warning.find(downsampled)) << raised.warning;

    settings[key] = PXR_NS::VtValue(0.0001f);
    HydraRender::setRendererSettings(kRenderDelegateStormId, settings);
    Render lowered;
    ASSERT_TRUE(session.render(1., &lowered));
    EXPECT_NE(std::string::npos, lowered.warning.find(downsampled)) << lowered.warning;
}

TEST(VolumeRenderCycles, TheVolumeDarkensItsSide)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectTheVolumeDarkensItsSide(kRenderDelegateCyclesId);
}

TEST(VolumeRenderCycles, ALiveFieldEditMovesTheVolume)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectALiveFieldEditMovesTheVolume(kRenderDelegateCyclesId);
}

TEST(VolumeRenderCycles, AWrongGridNameDrawsNothing)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectAWrongGridNameDrawsNothing(kRenderDelegateCyclesId);
}

// A grid that is not in its file is not a read that failed: the render goes on without it, and
// says so as a warning rather than an error.
TEST(VolumeRenderCycles, AnAbsentGridIsAWarningNotAFailure)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const RendererSettings settings(kRenderDelegateCyclesId);
    Render wrong;
    ASSERT_TRUE(renderScene(kRenderDelegateCyclesId, 1., kWrongGridName, &wrong));
    EXPECT_NE(std::string::npos, wrong.warning.find("A volume renders without a field whose grid is not there: /World/Smoke/density")) << wrong.warning;
    EXPECT_TRUE(wrong.errors.empty()) << wrong.errors;
}

TEST(VolumeRenderCycles, ASurfaceOnlyMaterialKeepsTheDefaultVolume)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectASurfaceOnlyMaterialKeepsTheDefaultVolume(kRenderDelegateCyclesId);
}

// Cycles reads the velocity where it shades and looks the density up back along it, so it blurs
// the density only as far as the velocity grid reaches, as MoonRay does.
TEST(VolumeRenderCycles, VelocityBlursTheVolume)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectVelocityBlursTheVolume(kRenderDelegateCyclesId, kDilatedVelocity, kDilatedVelocityOpenShutter);
}

TEST(VolumeRenderCycles, TheStageRateScalesTheVelocity)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectTheRateScalesTheVelocity(kRenderDelegateCyclesId);
}

TEST(VolumeRenderCycles, ALiveStageRateEditChangesTheBlur)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectALiveStageRateEditChangesTheBlur(kRenderDelegateCyclesId);
}

TEST(VolumeRenderCycles, AVelocityFieldThatFailsOnceIsLoadedAgain)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectAVelocityFieldThatFailsOnceIsLoadedAgain(kRenderDelegateCyclesId);
}

TEST(VolumeRenderCycles, AVelocityFieldThatNeverLoadsFailsTheRender)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectAVelocityFieldThatNeverLoadsFailsTheRender(kRenderDelegateCyclesId);
}

TEST(VolumeRenderMoonRay, TheVolumeDarkensItsSide)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectTheVolumeDarkensItsSide(kMoonRayRendererId);
}

TEST(VolumeRenderMoonRay, ALiveFieldEditMovesTheVolume)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectALiveFieldEditMovesTheVolume(kMoonRayRendererId);
}

TEST(VolumeRenderMoonRay, AWrongGridNameDrawsNothing)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectAWrongGridNameDrawsNothing(kMoonRayRendererId);
}

// MoonRay fails a whole volume over an emission grid that is not RGB, so the field is left out:
// the volume renders as without it, with its own material or the default, and the render says so.
TEST(VolumeRenderMoonRay, AScalarEmissionFieldIsLeftOutAndTheVolumeStillRenders)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const RendererSettings settings(kMoonRayRendererId);
    Render card;
    ASSERT_TRUE(renderScene(kMoonRayRendererId, 1., kMeshOnly, &card));
    ASSERT_GT(leftOf(card), 0.1f) << "MoonRay does not draw the card";
    for (const bool material : { false, true }) {
        Render scalar;
        ASSERT_TRUE(renderScene(kMoonRayRendererId, 1., emissionOverride("temperature", material), &scalar));
        expectNoFailedGet(kMoonRayRendererId, scalar);
        EXPECT_LT(leftOf(scalar), 0.6f * leftOf(card)) << "material " << material << ": left " << leftOf(scalar) << ", card " << leftOf(card) << traceOf(scalar);
        EXPECT_GT(rightOf(scalar), 0.9f * rightOf(card)) << "material " << material << ": right " << rightOf(scalar) << ", card " << rightOf(card);
        EXPECT_NE(std::string::npos, scalar.warning.find("renders volumes without the fields whose grid type it cannot use (density needs float, emission needs vec3s): /World/Smoke (emission): temperature is float")) << scalar.warning;
    }
}

// An RGB emission grid glows, through the default material as through one of the artist's.
TEST(VolumeRenderMoonRay, AnRgbEmissionFieldGlows)
{
    if (!moonRayOrSkip()) {
        return;
    }
    const RendererSettings settings(kMoonRayRendererId);
    Render plain;
    ASSERT_TRUE(renderScene(kMoonRayRendererId, 1., std::string(), &plain));
    ASSERT_GT(rightOf(plain), 0.1f) << "MoonRay does not draw the card";
    for (const bool material : { false, true }) {
        Render glowing;
        ASSERT_TRUE(renderScene(kMoonRayRendererId, 1., emissionOverride("velocity", material), &glowing));
        EXPECT_FALSE(hasVolumeWarning(glowing)) << glowing.warning;
        expectNoFailedGet(kMoonRayRendererId, glowing);
        EXPECT_GT(leftOf(glowing), leftOf(plain) + 0.02f * rightOf(plain)) << "material " << material << ": glowing left " << leftOf(glowing) << ", plain left " << leftOf(plain) << traceOf(glowing);
        EXPECT_GT(rightOf(glowing), 0.9f * rightOf(plain)) << "material " << material << ": glowing right " << rightOf(glowing) << ", plain right " << rightOf(plain);
    }
}

// MoonRay blurs the density only as far as the velocity grid reaches, so this renders the sphere
// whose velocity reaches past its density as far as the shutter moves it.
TEST(VolumeRenderMoonRay, VelocityBlursTheVolume)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectVelocityBlursTheVolume(kMoonRayRendererId, kDilatedVelocity, kDilatedVelocityOpenShutter);
}

TEST(VolumeRenderMoonRay, TheStageRateScalesTheVelocity)
{
    if (!moonRayOrSkip()) {
        return;
    }
    expectTheRateScalesTheVelocity(kMoonRayRendererId);
}

// The check judges a frame's stats against the stage, without rendering: a frame that should blur but
// went out still, as Cycles renders one whose camera shutter or velocity grid reached it late, is made
// again, and fails once remade.
TEST(CyclesFrameCheck, AStillFrameOfAnOpenShutterIsMadeAgain)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocityOpenShutter);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::VtDictionary still = frameStats(false, PXR_NS::GfVec2f(0.f), 0, 0);

    const HydraRender::CyclesFrameCheck first = checkFrame(still, stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eRemake, first.verdict) << first.mismatch;
    EXPECT_NE(std::string::npos, first.mismatch.find("motion blur off")) << first.mismatch;
    const HydraRender::CyclesFrameCheck remade = checkFrame(still, stage, true);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eFail, remade.verdict) << remade.mismatch;
}

TEST(CyclesFrameCheck, ABlurredFrameMissingTheStagesVelocityVolumeIsMadeAgain)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocityOpenShutter);
    ASSERT_TRUE(bool(stage));

    const HydraRender::CyclesFrameCheck check = checkFrame(frameStats(true, kQuarterShutter, 0, 0), stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eRemake, check.verdict) << check.mismatch;
    EXPECT_NE(std::string::npos, check.mismatch.find("did not move")) << check.mismatch;
}

TEST(CyclesFrameCheck, ABlurredFrameOfTheStageIsAccepted)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocityOpenShutter);
    ASSERT_TRUE(bool(stage));

    const HydraRender::CyclesFrameCheck check = checkFrame(frameStats(true, kQuarterShutter, 1, 1), stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eAccept, check.verdict) << check.mismatch;
}

TEST(CyclesFrameCheck, AClosedShutterAsksForNoBlur)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocity);
    ASSERT_TRUE(bool(stage));

    const HydraRender::CyclesFrameCheck check = checkFrame(frameStats(false, PXR_NS::GfVec2f(0.f), 1, 0), stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eAccept, check.verdict) << check.mismatch;
}

// Motion blur on under a closed shutter renders the same still frame as off.
TEST(CyclesFrameCheck, MotionBlurOnUnderAClosedShutterIsAccepted)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocity);
    ASSERT_TRUE(bool(stage));

    const HydraRender::CyclesFrameCheck check = checkFrame(frameStats(true, PXR_NS::GfVec2f(0.f), 1, 0), stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eAccept, check.verdict) << check.mismatch;
}

TEST(CyclesFrameCheck, AClosedShutterFrameRenderedUnderAnOpenOneIsMadeAgain)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocity);
    ASSERT_TRUE(bool(stage));

    const HydraRender::CyclesFrameCheck check = checkFrame(frameStats(true, kQuarterShutter, 1, 1), stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eRemake, check.verdict) << check.mismatch;
}

// Without a render camera there is no shutter to open, so a still frame is what was asked for.
TEST(CyclesFrameCheck, AStillFrameWithoutACameraIsAccepted)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocityOpenShutter);
    ASSERT_TRUE(bool(stage));

    const HydraRender::CyclesFrameCheck check = checkFrame(frameStats(false, PXR_NS::GfVec2f(0.f), 1, 0), stage, false, PXR_NS::SdfPath());
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eAccept, check.verdict) << check.mismatch;
}

// Cycles draws only volumes of default purpose, so a render-purpose volume that did not move is not
// one it skipped.
TEST(CyclesFrameCheck, ARenderPurposeVelocityVolumeNeedNotMove)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocityOpenShutter);
    ASSERT_TRUE(bool(stage));
    stage->SetEditTarget(PXR_NS::UsdEditTarget(stage->GetSessionLayer()));
    const PXR_NS::UsdGeomImageable smoke(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Smoke")));
    ASSERT_TRUE(smoke.CreatePurposeAttr().Set(PXR_NS::UsdGeomTokens->render));
    ASSERT_EQ(PXR_NS::UsdGeomTokens->render, smoke.ComputePurpose());

    const HydraRender::CyclesFrameCheck check = checkFrame(frameStats(true, kQuarterShutter, 0, 0), stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eAccept, check.verdict) << check.mismatch;
}

// The stage count leaves an instance's volume out, so one Cycles did not move is not held against the
// frame.
TEST(CyclesFrameCheck, AnInstancedVelocityVolumeNeedNotMove)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage("over \"World\"\n"
                                                      "{\n"
                                                      "    over \"Cam\"\n"
                                                      "    {\n"
                                                      "        double shutter:close = 0.25\n"
                                                      "        double shutter:open = -0.25\n"
                                                      "    }\n"
                                                      "    over \"Smoke\" (\n"
                                                      "        active = false\n"
                                                      "    )\n"
                                                      "    {\n"
                                                      "    }\n"
                                                      "    class Xform \"Rig\"\n"
                                                      "    {\n"
                                                      "        def Volume \"Smoke\"\n"
                                                      "        {\n"
                                                      "            rel field:velocity = </World/Rig/Smoke/velocity>\n"
                                                      "            def OpenVDBAsset \"velocity\"\n"
                                                      "            {\n"
                                                      "                asset filePath = @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere-dilated.0001.vdb@\n"
                                                      "                token fieldName = \"velocity\"\n"
                                                      "            }\n"
                                                      "        }\n"
                                                      "    }\n"
                                                      "    def Xform \"Held\" (\n"
                                                      "        instanceable = true\n"
                                                      "        prepend references = </World/Rig>\n"
                                                      "    )\n"
                                                      "    {\n"
                                                      "    }\n"
                                                      "}\n");
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Held/Smoke")).IsInstanceProxy());

    const HydraRender::CyclesFrameCheck check = checkFrame(frameStats(true, kQuarterShutter, 0, 0), stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eAccept, check.verdict) << check.mismatch;
}

TEST(CyclesFrameCheck, AnInvisibleVelocityVolumeNeedNotMove)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocityOpenShutter);
    ASSERT_TRUE(bool(stage));
    stage->SetEditTarget(PXR_NS::UsdEditTarget(stage->GetSessionLayer()));
    ASSERT_TRUE(PXR_NS::UsdGeomImageable(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Smoke"))).CreateVisibilityAttr().Set(PXR_NS::UsdGeomTokens->invisible));

    const HydraRender::CyclesFrameCheck check = checkFrame(frameStats(true, kQuarterShutter, 0, 0), stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eAccept, check.verdict) << check.mismatch;
}

// Cycles counts its velocity volumes as it resets, before a field that failed is read again, so a
// frame of a field read again counts it out: the field notes report it, and the frame is not made
// again for it, as AVelocityFieldThatFailsOnceIsLoadedAgain relies on.
TEST(CyclesFrameCheck, AVelocityFieldReadAgainIsLeftToTheFieldNotes)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocityOpenShutter);
    ASSERT_TRUE(bool(stage));
    PXR_NS::VtDictionary stats = frameStats(true, kQuarterShutter, 0, 0);
    stats["fieldLoadFailuresRecovered"] = PXR_NS::VtValue(PXR_NS::VtStringArray { std::string(kVelocityField) + ": test hook failure" });

    const HydraRender::CyclesFrameCheck check = checkFrame(stats, stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eAccept, check.verdict) << check.mismatch;
}

// A field that does not load fails the frame at once: a new engine would only read it again in vain.
TEST(CyclesFrameCheck, AVelocityFieldThatDidNotLoadFailsTheFrame)
{
    const PXR_NS::UsdStageRefPtr stage = checkedStage(kDilatedVelocityOpenShutter);
    ASSERT_TRUE(bool(stage));
    PXR_NS::VtDictionary stats = frameStats(true, kQuarterShutter, 0, 0);
    stats["fieldLoadFailures"] = PXR_NS::VtValue(PXR_NS::VtStringArray { std::string(kVelocityField) + ": test hook failure" });

    const HydraRender::CyclesFrameCheck check = checkFrame(stats, stage);
    EXPECT_EQ(HydraRender::CyclesFrameCheck::eFail, check.verdict) << check.mismatch;
    EXPECT_NE(std::string::npos, check.mismatch.find(kVelocityField)) << check.mismatch;
}
