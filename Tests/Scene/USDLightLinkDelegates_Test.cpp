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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/gf/vec3d.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/usd/usd/references.h>
#include <pxr/usd/usd/relationship.h>
#include <pxr/usd/usdGeom/xformable.h>

#include "CyclesTestUtils.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/ScenePayload.h"
#include "LightLevelsTestUtils.h"

NATRON_NAMESPACE_USING

using namespace LightLevelsTestUtils;

namespace {
typedef std::map<std::string, PXR_NS::VtValue> Settings;

const int kFrameSize = 64;
// The camera's height over the ground, and half the width of ground it sees.
const double kCameraHeight = 20.;
const double kGroundHalfWidth = kCameraHeight * 20.955 / (2. * 25.);
const double kBallX = 4.;
const double kBallY = -3.;
const double kBallHeight = 4.;
// A region is the mean of the square of pixels this far around its centre.
const int kRegionReach = 2;

// Unlinked, the regions the light reaches have levels of about 0.28 and 0.35; one below this is not lit.
const double kLitLevel = 0.1;
// A region the light left keeps at most this much of its unlinked level: what bounces off the ground.
const double kUnlitFraction = 0.25;
// A region a link does not concern stays within this fraction of its unlinked level.
const double kUnchangedFraction = 0.1;
// A shadow is one below this fraction of the open ground's level, and is gone above the second.
const double kShadowFraction = 0.5;
const double kNoShadowFraction = 0.8;

// Two renders of one scene agree within this fraction of its brightest tile. An edit changes the tiles it
// concerns by several times as much.
const double kNoiseFraction = 0.1;
// The frame is compared in tiles this many pixels wide, over which the sampling noise averages out.
const int kTileSize = 8;
// A renderer that ignores a link traces the same paths with it, so only rounding may differ.
const double kSamePixel = 1e-3;
// A change of thread count makes the engine again, so the renders of a live engine keep one.
const int kLiveThreads = 2;

struct Levels {
    double ballA = 0.;
    double ballB = 0.;
    double shadowA = 0.;
    double shadowB = 0.;
    double ground = 0.;
};

enum VerdictEnum {
    eVerdictHonoured,
    eVerdictIgnored,
    eVerdictUnclear
};

const char*
verdictName(VerdictEnum verdict)
{
    switch (verdict) {
    case eVerdictHonoured:

        return "honoured";
    case eVerdictIgnored:

        return "ignored";
    case eVerdictUnclear:
        break;
    }

    return "UNCLEAR";
}

struct Frame {
    std::vector<float> rgba;
    HydraRender::RenderTrace trace;
};

struct DelegateCase {
    const char* name;
    std::string id;
    Settings settings;
};

struct Measurement {
    std::string name;
    std::string id;
    VerdictEnum light = eVerdictUnclear;
    VerdictEnum shadow = eVerdictUnclear;
    std::string instances;
};

struct LiveEdit {
    const char* name;
    std::function<void(const PXR_NS::UsdStageRefPtr&)> edit;
};

std::string
ballPrim(const char* name,
         double x,
         bool instanced,
         const std::string& prototype = "/Ball")
{
    const std::string translate = "        double3 xformOp:translate = (" + std::to_string(x) + ", " + std::to_string(kBallY) + ", " + std::to_string(kBallHeight) + ")\n"
        + "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n";

    return std::string("    def Xform \"") + name + "\" (\n"
        + (instanced ? "        instanceable = true\n" : "")
        + "        prepend references = <" + prototype + ">\n"
        + "    )\n"
          "    {\n"
        + translate + "    }\n";
}

std::string
ballPair(bool instanced)
{
    return ballPrim("A", -kBallX, instanced) + ballPrim("B", kBallX, instanced);
}

// The balls of ballPair(), each in a native instance of a group that holds it and another below it in the
// frame, out of every region. With two placements per group, links given to them in the wrong order show.
std::string
ballsInGroups(const std::string& groupContents)
{
    return "    class Xform \"Group\" {\n"
        + groupContents + "    }\n"
        + ballPrim("A", -kBallX, true, "/World/Group") + ballPrim("B", kBallX, true, "/World/Group");
}

std::string
ballsInNestedInstances()
{
    return ballsInGroups("        def Xform \"Inner\" (instanceable = true\n"
                         "            prepend references = </Ball>) {\n"
                         "        }\n"
                         "        def Xform \"Below\" (instanceable = true\n"
                         "            prepend references = </Ball>) {\n"
                         "            double3 xformOp:translate = (0, -3, 0)\n"
                         "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                         "        }\n");
}

std::string
ballsInNestedPointInstancers()
{
    return ballsInGroups("        def PointInstancer \"Points\" {\n"
                         "            rel prototypes = </World/Group/Points/Ball>\n"
                         "            int[] protoIndices = [0, 0]\n"
                         "            point3f[] positions = [(0, 0, 0), (0, -3, 0)]\n"
                         "            def Xform \"Ball\" (prepend references = </Ball>) {\n"
                         "            }\n"
                         "        }\n");
}

// The balls of ballPair() as the two instances of one point instancer.
std::string
ballInstancer()
{
    const std::string place = ", " + std::to_string(kBallY) + ", " + std::to_string(kBallHeight) + ")";

    return "    def PointInstancer \"Balls\" {\n"
           "        rel prototypes = </World/Balls/Ball>\n"
           "        int[] protoIndices = [0, 0]\n"
           "        point3f[] positions = [("
        + std::to_string(-kBallX) + place + ", (" + std::to_string(kBallX) + place + "]\n"
        + "        def Xform \"Ball\" (prepend references = </Ball>) {\n"
          "        }\n"
          "    }\n";
}

// Slants at 45 degrees towards the top of the frame, so that each ball and its shadow are seen side by side.
std::string
distantSun(const std::string& links)
{
    return "    def DistantLight \"Sun\" (prepend apiSchemas = [\"ShadowAPI\"]) {\n"
           "        float inputs:angle = 0.53\n"
           "        float inputs:intensity = 3.14159265\n"
           "        bool inputs:normalize = 1\n"
           "        bool inputs:shadow:enable = 1\n"
           "        double xformOp:rotateX = 45\n"
           "        uniform token[] xformOpOrder = [\"xformOp:rotateX\"]\n"
        + links + "    }\n";
}

// A local light that gives the scene what distantSun() does: at the end of its slant, far enough that the
// shadows fall in the same places, with the intensity that makes up for the distance.
std::string
sphereSun(const std::string& links)
{
    const double distance = 200.;
    const double along = distance * std::sqrt(0.5);

    return "    def SphereLight \"Sun\" (prepend apiSchemas = [\"ShadowAPI\"]) {\n"
           "        float inputs:radius = 1\n"
           "        float inputs:intensity = "
        + std::to_string(distance * distance) + "\n"
        + "        bool inputs:shadow:enable = 1\n"
          "        double3 xformOp:translate = (0, "
        + std::to_string(-along) + ", " + std::to_string(along) + ")\n"
        + "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
        + links + "    }\n";
}

// A dim light straight down that no link concerns, which still lights the scene once the sun is deleted.
std::string
fillLight()
{
    return "    def DistantLight \"Fill\" {\n"
           "        float inputs:angle = 0.53\n"
           "        float inputs:intensity = 0.4\n"
           "        bool inputs:normalize = 1\n"
           "    }\n";
}

std::string
domeLight(const std::string& environment,
          const std::string& links)
{
    return "    def DomeLight \"Dome\" (prepend apiSchemas = [\"ShadowAPI\"]) {\n"
           "        asset inputs:texture:file = @"
        + environment + "@\n"
        + "        token inputs:texture:format = \"latlong\"\n"
          "        float inputs:intensity = 1\n"
        + links + "    }\n";
}

// The balls and the lights over a ground facing the camera above them. The surface has no specular, so that
// every renderer shades it alike.
std::string
overGround(const std::string& balls,
           const std::string& lights)
{
    return "#usda 1.0\n"
           "(\n"
           "    metersPerUnit = 1\n"
           "    upAxis = \"Y\"\n"
           ")\n"
           "class Xform \"Ball\" {\n"
           "    def Sphere \"Shape\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
           "        double radius = 1.2\n"
           "        rel material:binding = </Ball/Grey>\n"
           "    }\n"
           "    def Material \"Grey\" {\n"
           "        token outputs:surface.connect = </Ball/Grey/Surface.outputs:surface>\n"
           "        def Shader \"Surface\" {\n"
           "            uniform token info:id = \"UsdPreviewSurface\"\n"
           "            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)\n"
           "            int inputs:useSpecularWorkflow = 1\n"
           "            color3f inputs:specularColor = (0, 0, 0)\n"
           "            float inputs:roughness = 1\n"
           "            float inputs:ior = 1\n"
           "            token outputs:surface\n"
           "        }\n"
           "    }\n"
           "}\n"
           "def Xform \"World\" {\n"
           "    def Camera \"Cam\" {\n"
           "        float focalLength = 25\n"
           "        float horizontalAperture = 20.955\n"
           "        float verticalAperture = 20.955\n"
           "        float2 clippingRange = (0.1, 1000)\n"
           "        double3 xformOp:translate = (0, 0, "
        + std::to_string(kCameraHeight) + ")\n"
        + "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "    }\n"
          "    def Mesh \"Ground\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
          "        uniform token subdivisionScheme = \"none\"\n"
          "        int[] faceVertexCounts = [4]\n"
          "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
          "        point3f[] points = [(-50, -50, 0), (50, -50, 0), (50, 50, 0), (-50, 50, 0)]\n"
          "        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (interpolation = \"vertex\")\n"
          "        rel material:binding = </World/Grey>\n"
          "    }\n"
          "    def Material \"Grey\" (prepend references = </Ball/Grey>) {\n"
          "    }\n"
        + balls + lights + "}\n";
}

// The mean colour around the pixel that sees the ground at (x, y).
double
regionLevel(const std::vector<float>& rgba,
            double x,
            double y)
{
    const int column = static_cast<int>((x / kGroundHalfWidth + 1.) * kFrameSize / 2.);
    const int row = static_cast<int>((y / kGroundHalfWidth + 1.) * kFrameSize / 2.);
    double sum = 0.;
    int count = 0;

    for (int j = row - kRegionReach; j <= row + kRegionReach; ++j) {
        for (int i = column - kRegionReach; i <= column + kRegionReach; ++i) {
            const std::size_t pixel = static_cast<std::size_t>(j * kFrameSize + i) * 4;

            sum += double(rgba[pixel]) + double(rgba[pixel + 1]) + double(rgba[pixel + 2]);
            count += 3;
        }
    }

    return sum / count;
}

Levels
levelsOf(const Frame& frame)
{
    // The balls are nearer the camera than the ground, so they are seen farther from the centre.
    const double nearer = kCameraHeight / (kCameraHeight - kBallHeight);
    // The light slants at 45 degrees, so a shadow falls as far along the ground as its ball is high.
    const double shadowY = kBallY + kBallHeight;
    Levels levels;

    levels.ballA = regionLevel(frame.rgba, -kBallX * nearer, kBallY * nearer);
    levels.ballB = regionLevel(frame.rgba, kBallX * nearer, kBallY * nearer);
    levels.shadowA = regionLevel(frame.rgba, -kBallX, shadowY);
    levels.shadowB = regionLevel(frame.rgba, kBallX, shadowY);
    levels.ground = regionLevel(frame.rgba, 0., shadowY);

    return levels;
}

// Null after a gtest failure.
PXR_NS::SdfLayerRefPtr
parseScene(const std::string& usda)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");

    if (!layer->ImportFromString(usda)) {
        ADD_FAILURE() << "the scene did not parse";

        return PXR_NS::SdfLayerRefPtr();
    }

    return layer;
}

// Renders layer on owner's engine, which it leaves in place. False after a gtest failure.
bool
renderFrame(const DelegateCase& delegate,
            const PXR_NS::SdfLayerRefPtr& layer,
            const void* owner,
            int threads,
            Frame* frame)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    if (!stage) {
        ADD_FAILURE() << "the scene did not open";

        return false;
    }

    HydraRender::Request request;
    request.owner = owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), layer, 1);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = kFrameSize;
    request.height = kFrameSize;
    request.renderer = delegate.id;
    request.settings = delegate.settings;
    request.threads = threads;
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), request.time, 1., HydraRender::eFitModeFill, &request.frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    HydraRender::Result result;
    if (!HydraRender::render(request, &result, &error)) {
        ADD_FAILURE() << delegate.name << ": " << error;

        return false;
    }
    if (result.rgba.size() != std::size_t(kFrameSize * kFrameSize * 4)) {
        ADD_FAILURE() << delegate.name << " gave " << result.rgba.size() << " values for " << kFrameSize << " x " << kFrameSize << " pixels";

        return false;
    }
    frame->rgba = result.rgba;
    frame->trace = result.trace;

    return true;
}

// Renders usda on an engine of its own. False after a gtest failure. An engine made afresh renders a scene
// alike every time, so a scene that several cases render fresh is rendered once, sparing the suite a
// delegate's engine start-up and render for each repeat.
bool
renderFresh(const DelegateCase& delegate,
            const std::string& usda,
            Frame* frame,
            int threads = 0)
{
    static std::map<std::string, Frame> renders;
    const std::string key = delegate.id + '\n' + std::to_string(threads) + '\n' + usda;
    const std::map<std::string, Frame>::const_iterator found = renders.find(key);

    if (found != renders.end()) {
        *frame = found->second;

        return true;
    }

    const PXR_NS::SdfLayerRefPtr layer = parseScene(usda);

    if (!layer) {
        return false;
    }

    static const int owner = 0;
    const bool rendered = renderFrame(delegate, layer, &owner, threads, frame);

    HydraRender::release(&owner);
    if (rendered) {
        renders[key] = *frame;
    }

    return rendered;
}

// False after a gtest failure.
bool
renderLevels(const DelegateCase& delegate,
             const std::string& usda,
             Levels* levels)
{
    Frame frame;

    if (!renderFresh(delegate, usda, &frame)) {
        return false;
    }
    *levels = levelsOf(frame);

    return true;
}

std::vector<double>
tileLevels(const Frame& frame)
{
    const int tiles = kFrameSize / kTileSize;
    std::vector<double> levels(tiles * tiles, 0.);

    for (int y = 0; y < kFrameSize; ++y) {
        for (int x = 0; x < kFrameSize; ++x) {
            const std::size_t pixel = static_cast<std::size_t>(y * kFrameSize + x) * 4;

            for (int c = 0; c < 3; ++c) {
                levels[(y / kTileSize) * tiles + x / kTileSize] += double(frame.rgba[pixel + c]) / (3. * kTileSize * kTileSize);
            }
        }
    }

    return levels;
}

bool
unchanged(double level,
          double unlinked)
{
    return std::abs(level - unlinked) <= kUnchangedFraction * unlinked;
}

bool
unlit(double level,
      double unlinked)
{
    return level < kUnlitFraction * unlinked;
}

VerdictEnum
lightVerdict(const Levels& unlinked,
             const Levels& withoutB)
{
    if (!unchanged(withoutB.ballA, unlinked.ballA)) {
        return eVerdictUnclear;
    }
    if (unlit(withoutB.ballB, unlinked.ballB)) {
        return eVerdictHonoured;
    }

    return unchanged(withoutB.ballB, unlinked.ballB) ? eVerdictIgnored : eVerdictUnclear;
}

// A delegate that draws no shadows ignores the link: both regions stay as bright as the open ground.
VerdictEnum
shadowVerdict(const Levels& unlinked,
              const Levels& withoutB)
{
    const double margin = kUnchangedFraction * unlinked.ground;

    if (!unchanged(withoutB.ground, unlinked.ground) || (std::abs(withoutB.shadowA - unlinked.shadowA) > margin)) {
        return eVerdictUnclear;
    }
    if (std::abs(withoutB.shadowB - unlinked.shadowB) <= margin) {
        return eVerdictIgnored;
    }
    const bool shadowed = (unlinked.shadowA < kShadowFraction * unlinked.ground) && (unlinked.shadowB < kShadowFraction * unlinked.ground);

    return (shadowed && (withoutB.shadowB > kNoShadowFraction * withoutB.ground)) ? eVerdictHonoured : eVerdictUnclear;
}

// Excluding each instance in turn tells a delegate that ignores the link from one that gives every
// instance the categories of a single one: for the latter, one of the two renders darkens both.
std::string
instanceVerdict(const Levels& unlinked,
                const Levels& withoutA,
                const Levels& withoutB)
{
    const bool aDark[2] = { unlit(withoutA.ballA, unlinked.ballA), unlit(withoutB.ballA, unlinked.ballA) };
    const bool bDark[2] = { unlit(withoutA.ballB, unlinked.ballB), unlit(withoutB.ballB, unlinked.ballB) };
    const bool aSame[2] = { unchanged(withoutA.ballA, unlinked.ballA), unchanged(withoutB.ballA, unlinked.ballA) };
    const bool bSame[2] = { unchanged(withoutA.ballB, unlinked.ballB), unchanged(withoutB.ballB, unlinked.ballB) };

    if (aDark[0] && bSame[0] && aSame[1] && bDark[1]) {
        return "per instance";
    }
    if (aDark[0] && bDark[0] && aSame[1] && bSame[1]) {
        return "A's for both";
    }
    if (aSame[0] && bSame[0] && aDark[1] && bDark[1]) {
        return "B's for both";
    }
    if (aSame[0] && bSame[0] && aSame[1] && bSame[1]) {
        return "ignored";
    }

    return "UNCLEAR";
}

std::string
levelsRow(const char* delegate,
          const char* render,
          const Levels& levels)
{
    char line[160];

    std::snprintf(line, sizeof(line), "%-8s %-22s %7.4f %7.4f %8.4f %8.4f %7.4f\n", delegate, render, levels.ballA, levels.ballB, levels.shadowA, levels.shadowB, levels.ground);

    return line;
}

std::string
lightExcludes(const char* path)
{
    return std::string("        rel collection:lightLink:excludes = <") + path + ">\n";
}

std::string
shadowExcludes(const char* path)
{
    return std::string("        rel collection:shadowLink:excludes = <") + path + ">\n";
}

void
printRow(const std::string& row)
{
    std::printf("%s", row.c_str());
    std::fflush(stdout);
}

void
expectLit(const DelegateCase& delegate,
          const char* render,
          const Levels& levels)
{
    EXPECT_GT(levels.ballA, kLitLevel) << delegate.name << ", " << render << ": ball A is not lit";
    EXPECT_GT(levels.ballB, kLitLevel) << delegate.name << ", " << render << ": ball B is not lit";
    EXPECT_GT(levels.ground, kLitLevel) << delegate.name << ", " << render << ": the ground is not lit";
}

// Adds delegate's rows to *table and its verdicts to *measurement. False after a gtest failure.
bool
measure(const DelegateCase& delegate,
        std::string* table,
        Measurement* measurement)
{
    Levels unlinked;
    Levels lightLinked;
    Levels shadowLinked;
    Levels instances;
    Levels instancesWithoutA;
    Levels instancesWithoutB;

    if (!renderLevels(delegate, overGround(ballPair(false), distantSun(std::string())), &unlinked)
        || !renderLevels(delegate, overGround(ballPair(false), distantSun(lightExcludes("/World/B"))), &lightLinked)
        || !renderLevels(delegate, overGround(ballPair(false), distantSun(shadowExcludes("/World/B"))), &shadowLinked)
        || !renderLevels(delegate, overGround(ballPair(true), distantSun(std::string())), &instances)
        || !renderLevels(delegate, overGround(ballPair(true), distantSun(lightExcludes("/World/A"))), &instancesWithoutA)
        || !renderLevels(delegate, overGround(ballPair(true), distantSun(lightExcludes("/World/B"))), &instancesWithoutB)) {
        return false;
    }
    measurement->name = delegate.name;
    measurement->id = delegate.id;
    measurement->light = lightVerdict(unlinked, lightLinked);
    measurement->shadow = shadowVerdict(unlinked, shadowLinked);
    measurement->instances = instanceVerdict(instances, instancesWithoutA, instancesWithoutB);

    const std::string rows = levelsRow(delegate.name, "unlinked", unlinked)
        + levelsRow(delegate.name, "light excludes B", lightLinked)
        + levelsRow(delegate.name, "shadow excludes B", shadowLinked)
        + levelsRow(delegate.name, "instances", instances)
        + levelsRow(delegate.name, "instances, excludes A", instancesWithoutA)
        + levelsRow(delegate.name, "instances, excludes B", instancesWithoutB)
        + delegate.name + ": light links " + verdictName(measurement->light)
        + ", shadow links " + verdictName(measurement->shadow)
        + ", instance links " + measurement->instances + "\n";

    // Printed as it is measured, so that a later delegate that takes the process down leaves it.
    printRow(rows);
    *table += rows;
    expectLit(delegate, "unlinked", unlinked);
    expectLit(delegate, "instances", instances);

    return true;
}

std::vector<DelegateCase>
bundledDelegates()
{
    std::vector<DelegateCase> delegates;

    if (stormOrSkip()) {
        delegates.push_back({ "Storm", kRenderDelegateStormId, Settings() });
    }
    if (CyclesTestUtils::cyclesOrSkip()) {
        delegates.push_back({ "Cycles", kRenderDelegateCyclesId, cyclesSettings(true) });
    }
    if (moonRayOrSkip()) {
        delegates.push_back({ "MoonRay", kMoonRayRendererId, moonRaySettings() });
    }
    delegates.push_back({ "Utility", kRenderDelegateUtilityId, Settings() });

    return delegates;
}

std::vector<DelegateCase>
linkingDelegates()
{
    std::vector<DelegateCase> linking;

    for (const DelegateCase& delegate : bundledDelegates()) {
        if (RenderDelegates::honoursLightLinks(delegate.id) && RenderDelegates::honoursShadowLinks(delegate.id)) {
            linking.push_back(delegate);
        }
    }

    return linking;
}

// MoonRay lights every native instance of a prototype by the links of the first.
bool
linksEachInstance(const std::string& id)
{
    return RenderDelegates::honoursLightLinks(id) && (id != kMoonRayRendererId);
}

// Excluding A from the shadow link and B from the light link of one light must leave A lit without a shadow
// and B unlit with one: were either link read for the other, a ball would be both or neither.
void
expectSeparateLinks(const DelegateCase& delegate,
                    const char* light,
                    const std::string& unlinkedLight,
                    const std::string& linkedLight)
{
    Levels unlinked;
    Levels linked;

    if (!renderLevels(delegate, overGround(ballPair(false), unlinkedLight), &unlinked)
        || !renderLevels(delegate, overGround(ballPair(false), linkedLight), &linked)) {
        return;
    }

    const std::string where = std::string(delegate.name) + ", " + light;

    printRow(levelsRow(delegate.name, light, unlinked) + levelsRow(delegate.name, "light -B, shadow -A", linked));
    expectLit(delegate, light, unlinked);
    EXPECT_LT(unlinked.shadowA, kShadowFraction * unlinked.ground) << where << ": A casts no shadow without links";
    EXPECT_LT(unlinked.shadowB, kShadowFraction * unlinked.ground) << where << ": B casts no shadow without links";

    EXPECT_TRUE(unchanged(linked.ground, unlinked.ground)) << where << ": the ground went from " << unlinked.ground << " to " << linked.ground;
    EXPECT_TRUE(unchanged(linked.ballA, unlinked.ballA)) << where << ": A, in the light link, went from " << unlinked.ballA << " to " << linked.ballA;
    EXPECT_GT(linked.shadowA, kNoShadowFraction * linked.ground) << where << ": A, out of the shadow link, casts a shadow";
    EXPECT_TRUE(unlit(linked.ballB, unlinked.ballB)) << where << ": B, out of the light link, went from " << unlinked.ballB << " to " << linked.ballB;
    EXPECT_LT(linked.shadowB, kShadowFraction * linked.ground) << where << ": B, in the shadow link, casts no shadow";
}

// A link to everything except the native instance A must leave the balls nested in it unlit and those in B lit.
void
expectLinkReachesNestedBalls(const DelegateCase& delegate,
                             const char* nesting,
                             const std::string& balls)
{
    Levels unlinked;
    Levels linked;

    if (!renderLevels(delegate, overGround(balls, distantSun(std::string())), &unlinked)
        || !renderLevels(delegate, overGround(balls, distantSun(lightExcludes("/World/A"))), &linked)) {
        return;
    }

    const std::string where = std::string(delegate.name) + ", " + nesting;

    printRow(levelsRow(delegate.name, nesting, unlinked) + levelsRow(delegate.name, "light excludes A", linked));
    expectLit(delegate, nesting, unlinked);
    EXPECT_TRUE(unlit(linked.ballA, unlinked.ballA)) << where << ": A, out of the link, went from " << unlinked.ballA << " to " << linked.ballA;
    EXPECT_TRUE(unchanged(linked.ballB, unlinked.ballB)) << where << ": B, in the link, went from " << unlinked.ballB << " to " << linked.ballB;
    EXPECT_TRUE(unchanged(linked.ground, unlinked.ground)) << where << ": the ground went from " << unlinked.ground << " to " << linked.ground;
}

// Points one of the sun's exclude lists at paths; none clears it.
std::function<void(const PXR_NS::UsdStageRefPtr&)>
sunExcludes(const std::vector<std::string>& paths)
{
    return [paths](const PXR_NS::UsdStageRefPtr& stage) {
        PXR_NS::SdfPathVector targets;

        for (const std::string& path : paths) {
            targets.push_back(PXR_NS::SdfPath(path));
        }

        const PXR_NS::UsdRelationship excludes = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Sun")).GetRelationship(PXR_NS::TfToken("collection:lightLink:excludes"));

        EXPECT_TRUE(excludes.SetTargets(targets));
    };
}

void
addInstanceB(const PXR_NS::UsdStageRefPtr& stage)
{
    const PXR_NS::UsdPrim ball = stage->DefinePrim(PXR_NS::SdfPath("/World/B"), PXR_NS::TfToken("Xform"));

    EXPECT_TRUE(ball.GetReferences().AddInternalReference(PXR_NS::SdfPath("/Ball")));
    EXPECT_TRUE(ball.SetInstanceable(true));
    EXPECT_TRUE(PXR_NS::UsdGeomXformable(ball).AddTranslateOp().Set(PXR_NS::GfVec3d(kBallX, kBallY, kBallHeight)));
}

// Renders usda, then again after each edit of its live stage, on one engine; every edited render must match
// one of the same stage on a new engine. Gives the levels of the first render and of each edited one. False
// after a gtest failure that left some out.
bool
expectLiveEditsMatchFresh(const DelegateCase& delegate,
                          const std::string& usda,
                          const std::vector<LiveEdit>& edits,
                          std::vector<Levels>* levels)
{
    const PXR_NS::SdfLayerRefPtr layer = parseScene(usda);

    if (!layer) {
        return false;
    }

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);

    if (!stage) {
        ADD_FAILURE() << "the scene did not open";

        return false;
    }

    static const int owner = 0;
    std::vector<Frame> live(edits.size() + 1);
    std::vector<std::string> edited(edits.size());
    bool rendered = renderFrame(delegate, layer, &owner, kLiveThreads, &live[0]);

    for (std::size_t i = 0; rendered && (i < edits.size()); ++i) {
        std::string error;

        if (!SceneWriteBarrier::runExclusive([&]() { edits[i].edit(stage); }, &error)) {
            ADD_FAILURE() << error;
            rendered = false;
        }
        rendered = rendered && layer->ExportToString(&edited[i]) && renderFrame(delegate, layer, &owner, kLiveThreads, &live[i + 1]);
    }
    HydraRender::release(&owner);
    if (!rendered) {
        ADD_FAILURE() << delegate.name << ": the live renders were cut short";

        return false;
    }
    EXPECT_TRUE(live[0].trace.freshEngine) << delegate.name;
    levels->assign(1, levelsOf(live[0]));
    printRow(levelsRow(delegate.name, "live", levels->back()));

    for (std::size_t i = 0; i < edits.size(); ++i) {
        const std::string where = std::string(delegate.name) + ", " + edits[i].name;
        const Frame& after = live[i + 1];
        Frame fresh;

        levels->push_back(levelsOf(after));
        printRow(levelsRow(delegate.name, edits[i].name, levels->back()));
        EXPECT_FALSE(after.trace.freshEngine) << where;
        EXPECT_EQ(0, after.trace.remakes) << where;
        if (!renderFresh(delegate, edited[i], &fresh, kLiveThreads)) {
            return false;
        }

        const std::vector<double> liveTiles = tileLevels(after);
        const std::vector<double> freshTiles = tileLevels(fresh);
        double worst = 0.;

        for (std::size_t t = 0; t < freshTiles.size(); ++t) {
            worst = std::max(worst, std::abs(liveTiles[t] - freshTiles[t]));
        }

        const double margin = kNoiseFraction * *std::max_element(freshTiles.begin(), freshTiles.end());

        std::printf("%-8s %-22s off a fresh render by %.4f, margin %.4f\n", delegate.name, edits[i].name, worst, margin);
        EXPECT_LE(worst, margin) << where << ": the live engine and a fresh one disagree";
    }

    return true;
}
} // anon namespace

// One ctest entry runs a whole suite, and most cases render each bundled delegate several times, so the
// cases are spread over two suites to keep each entry inside the test time budget. The separate-links case
// sits with the constants, whose fresh renders it reuses.
//
// One test for every delegate, so that a failure shows what each of them does.
TEST(USDLightLinkDelegatesPart1, TheConstantsMatchWhatEachDelegateRenders)
{
    const std::vector<DelegateCase> delegates = bundledDelegates();

    std::string table = "delegate render                  ball A  ball B shadow A shadow B  ground\n";
    printRow(table);
    std::vector<Measurement> measurements;
    for (const DelegateCase& delegate : delegates) {
        Measurement measurement;
        if (measure(delegate, &table, &measurement)) {
            measurements.push_back(measurement);
        }
        HydraRender::releaseAllCpuEngines();
    }

    for (const Measurement& m : measurements) {
        const VerdictEnum light = RenderDelegates::honoursLightLinks(m.id) ? eVerdictHonoured : eVerdictIgnored;
        const VerdictEnum shadow = RenderDelegates::honoursShadowLinks(m.id) ? eVerdictHonoured : eVerdictIgnored;

        EXPECT_STREQ(verdictName(light), verdictName(m.light)) << m.name << "'s light links; measured:\n"
                                                               << table;
        EXPECT_STREQ(verdictName(shadow), verdictName(m.shadow)) << m.name << "'s shadow links; measured:\n"
                                                                 << table;
        if (linksEachInstance(m.id)) {
            EXPECT_EQ("per instance", m.instances) << m.name << "'s links to one native instance; measured:\n"
                                                   << table;
        }
    }
}

TEST(USDLightLinkDelegatesPart1, LightAndShadowLinksAreSeparateForDistantAndLocalLights)
{
    const std::string links = lightExcludes("/World/B") + shadowExcludes("/World/A");

    for (const DelegateCase& delegate : linkingDelegates()) {
        expectSeparateLinks(delegate, "distant light", distantSun(std::string()), distantSun(links));
        expectSeparateLinks(delegate, "sphere light", sphereSun(std::string()), sphereSun(links));
        HydraRender::releaseAllCpuEngines();
    }
}

TEST(USDLightLinkDelegatesPart2, ALinkToAPointInstancerHoldsForAllItsInstances)
{
    for (const DelegateCase& delegate : linkingDelegates()) {
        Levels unlinked;
        Levels linked;

        if (renderLevels(delegate, overGround(ballInstancer(), distantSun(std::string())), &unlinked)
            && renderLevels(delegate, overGround(ballInstancer(), distantSun(lightExcludes("/World/Balls"))), &linked)) {
            printRow(levelsRow(delegate.name, "point instancer", unlinked) + levelsRow(delegate.name, "light excludes it", linked));
            expectLit(delegate, "point instancer", unlinked);
            EXPECT_TRUE(unlit(linked.ballA, unlinked.ballA)) << delegate.name << ": the first instance went from " << unlinked.ballA << " to " << linked.ballA;
            EXPECT_TRUE(unlit(linked.ballB, unlinked.ballB)) << delegate.name << ": the second instance went from " << unlinked.ballB << " to " << linked.ballB;
            EXPECT_TRUE(unchanged(linked.ground, unlinked.ground)) << delegate.name << ": the ground went from " << unlinked.ground << " to " << linked.ground;
        }
        HydraRender::releaseAllCpuEngines();
    }
}

TEST(USDLightLinkDelegatesPart2, ALinkExcludingANativeInstanceHoldsForTheInstancesNestedInIt)
{
    for (const DelegateCase& delegate : linkingDelegates()) {
        if (!linksEachInstance(delegate.id)) {
            continue;
        }
        expectLinkReachesNestedBalls(delegate, "nested instances", ballsInNestedInstances());
        expectLinkReachesNestedBalls(delegate, "nested points", ballsInNestedPointInstancers());
        HydraRender::releaseAllCpuEngines();
    }
}

TEST(USDLightLinkDelegatesPart2, LinkEditsOnALiveEngineMatchAFreshRender)
{
    const std::string scene = overGround(ballPair(false), distantSun(lightExcludes("/World/B")) + fillLight());
    const std::vector<LiveEdit> edits = {
        { "link changed to A", sunExcludes({ "/World/A" }) },
        { "link cleared", sunExcludes({}) },
        { "link set again", sunExcludes({ "/World/B" }) },
        { "linked light deleted", [](const PXR_NS::UsdStageRefPtr& stage) { EXPECT_TRUE(stage->RemovePrim(PXR_NS::SdfPath("/World/Sun"))); } }
    };

    for (const DelegateCase& delegate : linkingDelegates()) {
        std::vector<Levels> levels;

        if (expectLiveEditsMatchFresh(delegate, scene, edits, &levels)) {
            EXPECT_LT(levels[0].ballB, 0.5 * levels[0].ballA) << delegate.name << ": B excluded";
            EXPECT_LT(levels[1].ballA, 0.5 * levels[1].ballB) << delegate.name << ": A excluded instead";
            EXPECT_TRUE(unchanged(levels[2].ballA, levels[0].ballA)) << delegate.name << ": A, with the link cleared";
            EXPECT_TRUE(unchanged(levels[2].ballB, levels[1].ballB)) << delegate.name << ": B, with the link cleared";
            EXPECT_LT(levels[3].ballB, 0.5 * levels[3].ballA) << delegate.name << ": B excluded again";
            EXPECT_LT(levels[4].ground, 0.5 * levels[3].ground) << delegate.name << ": the sun deleted";
            EXPECT_GT(levels[4].ground, 0.05 * levels[3].ground) << delegate.name << ": the fill light left";
        }
        HydraRender::releaseAllCpuEngines();
    }
}

TEST(USDLightLinkDelegatesPart2, InstanceEditsOnALiveEngineMatchAFreshRender)
{
    const std::string scene = overGround(ballPrim("A", -kBallX, true), distantSun(lightExcludes("/World/B")));
    const std::vector<LiveEdit> edits = {
        { "instance B added", addInstanceB },
        { "link changed to A", sunExcludes({ "/World/A" }) }
    };

    for (const DelegateCase& delegate : linkingDelegates()) {
        if (!linksEachInstance(delegate.id)) {
            continue;
        }

        std::vector<Levels> levels;

        if (expectLiveEditsMatchFresh(delegate, scene, edits, &levels)) {
            EXPECT_GT(levels[0].ballA, kLitLevel) << delegate.name << ": A alone";
            EXPECT_TRUE(unlit(levels[1].ballB, levels[1].ballA)) << delegate.name << ": B, added while excluded";
            EXPECT_TRUE(unlit(levels[2].ballA, levels[2].ballB)) << delegate.name << ": A, excluded instead";
        }
        HydraRender::releaseAllCpuEngines();
    }
}

TEST(USDLightLinkDelegatesPart2, CyclesRendersALinkedDomeLightAsAnUnlinkedOne)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }

    const WhiteEnvironment environment;
    const DelegateCase cycles = { "Cycles", kRenderDelegateCyclesId, cyclesSettings(true) };
    const std::string links = lightExcludes("/World/B") + shadowExcludes("/World/B");
    Frame unlinked;
    Frame linked;
    const bool rendered = renderFresh(cycles, overGround(ballPair(false), domeLight(environment.path(), std::string())), &unlinked)
        && renderFresh(cycles, overGround(ballPair(false), domeLight(environment.path(), links)), &linked);

    HydraRender::releaseAllCpuEngines();
    ASSERT_TRUE(rendered);
    expectLit(cycles, "dome light", levelsOf(unlinked));

    double worst = 0.;

    for (std::size_t i = 0; i < unlinked.rgba.size(); ++i) {
        worst = std::max(worst, std::abs(double(linked.rgba[i]) - double(unlinked.rgba[i])));
    }
    std::printf("Cycles   linked dome light: the worst pixel is off by %g, margin %g\n", worst, kSamePixel);
    EXPECT_LE(worst, kSamePixel);
}

namespace {
const int kGridSide = 8;
const int kGridCells = kGridSide * kGridSide;
const double kGridQuadHalf = 0.8;
const int kGridSamples = 128;
// The share of a light's contribution by which a quad's level may differ from the one its links give it.
const double kGridTolerance = 0.4;

// Every TfWarning issued while it lives, from any thread: Cycles warns from its render threads.
class LinkWarnings
    : public PXR_NS::TfDiagnosticMgr::Delegate {
public:
    LinkWarnings() { PXR_NS::TfDiagnosticMgr::GetInstance().AddDelegate(this); }

    ~LinkWarnings() override { PXR_NS::TfDiagnosticMgr::GetInstance().RemoveDelegate(this); }

    LinkWarnings(const LinkWarnings&) = delete;
    LinkWarnings& operator=(const LinkWarnings&) = delete;

    void IssueError(const PXR_NS::TfError&) override { }

    void IssueFatalError(const PXR_NS::TfCallContext&,
                         const std::string&) override { }

    void IssueStatus(const PXR_NS::TfStatus&) override { }

    void IssueWarning(const PXR_NS::TfWarning& warning) override
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _messages.push_back(warning.GetCommentary());
    }

    int count(const std::string& text) const
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        int found = 0;

        for (const std::string& message : _messages) {
            found += (message.find(text) != std::string::npos) ? 1 : 0;
        }

        return found;
    }

private:
    mutable std::mutex _mutex;
    std::vector<std::string> _messages;
};

// Light j shines in colour channel j % 3, with a weight that tells the lights of one channel apart in its level.
int
gridWeight(int light)
{
    return (light < 3) ? 1 : ((light < 6) ? 2 : 4);
}

unsigned
allLights(int lights)
{
    return (1u << lights) - 1u;
}

std::vector<int>
combinationOf(unsigned mask,
              int lights)
{
    std::vector<int> combination;

    for (int j = 0; j < lights; ++j) {
        if (mask & (1u << j)) {
            combination.push_back(j);
        }
    }

    return combination;
}

// The masks in the order Cycles gives their combinations set numbers 1, 2, ...: by the lights in them, compared
// from the lowest. The mask of every light has no set of its own.
std::vector<unsigned>
setOrder(const std::vector<unsigned>& masks,
         int lights)
{
    std::vector<unsigned> order;

    for (const unsigned mask : masks) {
        if (mask != allLights(lights)) {
            order.push_back(mask);
        }
    }
    std::sort(order.begin(), order.end(), [lights](unsigned a, unsigned b) {
        return combinationOf(a, lights) < combinationOf(b, lights);
    });

    return order;
}

// One small quad per mask in a grid facing the camera, lit by the distant lights whose bit is in its mask.
// Unlinked, every quad is lit by every light.
std::string
linkGridScene(int lights,
              const std::vector<unsigned>& masks,
              bool linked)
{
    const char* const colours[3] = { "(1, 0, 0)", "(0, 1, 0)", "(0, 0, 1)" };
    std::string quads;
    std::string lightPrims;

    for (std::size_t i = 0; i < masks.size(); ++i) {
        const double x = (((i % kGridSide) + 0.5) / kGridSide * 2. - 1.) * kGroundHalfWidth;
        const double y = (((i / kGridSide) + 0.5) / kGridSide * 2. - 1.) * kGroundHalfWidth;
        const double h = kGridQuadHalf;

        quads += "    def Mesh \"Q" + std::to_string(masks[i]) + "\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                                                                 "        uniform token subdivisionScheme = \"none\"\n"
                                                                 "        int[] faceVertexCounts = [4]\n"
                                                                 "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                                                 "        point3f[] points = ["
            + "(" + std::to_string(x - h) + ", " + std::to_string(y - h) + ", 0), "
            + "(" + std::to_string(x + h) + ", " + std::to_string(y - h) + ", 0), "
            + "(" + std::to_string(x + h) + ", " + std::to_string(y + h) + ", 0), "
            + "(" + std::to_string(x - h) + ", " + std::to_string(y + h) + ", 0)]\n"
            + "        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (interpolation = \"vertex\")\n"
              "        rel material:binding = </World/Grey>\n"
              "    }\n";
    }
    for (int j = 0; j < lights; ++j) {
        std::string excluded;

        for (const unsigned mask : masks) {
            if (!(mask & (1u << j))) {
                excluded += std::string(excluded.empty() ? "" : ", ") + "</World/Q" + std::to_string(mask) + ">";
            }
        }
        lightPrims += "    def DistantLight \"L" + std::to_string(j) + "\" {\n"
                                                                       "        float inputs:angle = 0\n"
                                                                       "        float inputs:intensity = "
            + std::to_string(3.14159265 * gridWeight(j)) + "\n"
            + "        color3f inputs:color = " + colours[j % 3] + "\n"
                                                                   "        bool inputs:normalize = 1\n"
            + ((linked && !excluded.empty()) ? "        rel collection:lightLink:excludes = [" + excluded + "]\n" : std::string())
            + "    }\n";
    }

    return "#usda 1.0\n"
           "(\n"
           "    metersPerUnit = 1\n"
           "    upAxis = \"Y\"\n"
           ")\n"
           "def Xform \"World\" {\n"
           "    def Camera \"Cam\" {\n"
           "        float focalLength = 25\n"
           "        float horizontalAperture = 20.955\n"
           "        float verticalAperture = 20.955\n"
           "        float2 clippingRange = (0.1, 1000)\n"
           "        double3 xformOp:translate = (0, 0, "
        + std::to_string(kCameraHeight) + ")\n"
        + "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "    }\n"
          "    def Material \"Grey\" {\n"
          "        token outputs:surface.connect = </World/Grey/Surface.outputs:surface>\n"
          "        def Shader \"Surface\" {\n"
          "            uniform token info:id = \"UsdPreviewSurface\"\n"
          "            color3f inputs:diffuseColor = (0.5, 0.5, 0.5)\n"
          "            int inputs:useSpecularWorkflow = 1\n"
          "            color3f inputs:specularColor = (0, 0, 0)\n"
          "            float inputs:roughness = 1\n"
          "            float inputs:ior = 1\n"
          "            token outputs:surface\n"
          "        }\n"
          "    }\n"
        + quads + lightPrims + "}\n";
}

// The mean of one colour channel over the pixels around the middle of grid cell.
double
gridLevel(const Frame& frame,
          std::size_t cell,
          int channel)
{
    const int cellPixels = kFrameSize / kGridSide;
    const int column = static_cast<int>(cell % kGridSide) * cellPixels + cellPixels / 2;
    const int row = static_cast<int>(cell / kGridSide) * cellPixels + cellPixels / 2;
    double sum = 0.;

    for (int j = row - 2; j < row + 2; ++j) {
        for (int i = column - 2; i < column + 2; ++i) {
            sum += double(frame.rgba[static_cast<std::size_t>(j * kFrameSize + i) * 4 + channel]);
        }
    }

    return sum / 16.;
}

struct LinkGrid {
    std::vector<unsigned> masks;
    int lights = 0;
    Frame frame;
    // What a light of weight 1 adds to each channel of a quad, from the unlinked render.
    double unit[3] = { 0., 0., 0. };
    int warnings = 0;
};

// Renders the unlinked scene for the units and the linked one on engines of their own. False after a gtest failure.
bool
renderLinkGrid(int lights,
               LinkGrid* grid)
{
    const DelegateCase cycles = { "Cycles", kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(kGridSamples) };
    Frame unlinked;

    grid->lights = lights;
    if (!renderFresh(cycles, linkGridScene(lights, grid->masks, false), &unlinked)) {
        return false;
    }
    for (int c = 0; c < 3; ++c) {
        int total = 0;

        for (int j = c; j < lights; j += 3) {
            total += gridWeight(j);
        }
        grid->unit[c] = gridLevel(unlinked, 0, c) / total;
    }

    LinkWarnings warnings;
    const bool rendered = renderFresh(cycles, linkGridScene(lights, grid->masks, true), &grid->frame);

    grid->warnings = warnings.count("combinations of light links");
    HydraRender::releaseAllCpuEngines();

    return rendered;
}

// The quad of mask must be as bright in each channel as the lights of lit give it.
void
expectGridQuad(const LinkGrid& grid,
               unsigned mask,
               unsigned lit,
               const char* what)
{
    const std::size_t cell = static_cast<std::size_t>(std::find(grid.masks.begin(), grid.masks.end(), mask) - grid.masks.begin());

    ASSERT_LT(cell, grid.masks.size()) << what;
    for (int c = 0; c < 3; ++c) {
        int weight = 0;

        for (int j = c; j < grid.lights; j += 3) {
            weight += (lit & (1u << j)) ? gridWeight(j) : 0;
        }
        EXPECT_NEAR(gridLevel(grid.frame, cell, c), weight * grid.unit[c], kGridTolerance * grid.unit[c])
            << what << ": quad " << mask << ", channel " << c;
    }
}
} // anon namespace

// Six lights give 63 combinations that leave out at least one of them, which is all that Cycles numbers.
TEST(USDLightLinkDelegatesPart2, CyclesKeepsEveryLinkWhenTheCombinationsJustFit)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }

    LinkGrid grid;

    for (unsigned mask = 0; mask < unsigned(kGridCells); ++mask) {
        grid.masks.push_back(mask);
    }
    ASSERT_TRUE(renderLinkGrid(6, &grid));

    const std::vector<unsigned> order = setOrder(grid.masks, 6);

    ASSERT_EQ(std::size_t(63), order.size());
    expectGridQuad(grid, order.front(), order.front(), "first set");
    expectGridQuad(grid, order[31], order[31], "middle set");
    expectGridQuad(grid, order.back(), order.back(), "last set");
    expectGridQuad(grid, allLights(6), allLights(6), "quad in every link");
    EXPECT_EQ(0, grid.warnings);
}

// A seventh light that leaves out every quad makes the 64 combinations of the other six one too many. The last of
// them in Cycles' order has no set, so it is lit by every light, the seventh among them.
TEST(USDLightLinkDelegatesPart2, CyclesLightsTheCombinationPastTheLimitByEveryLight)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }

    LinkGrid grid;

    for (unsigned mask = 0; mask < unsigned(kGridCells); ++mask) {
        grid.masks.push_back(mask);
    }
    ASSERT_TRUE(renderLinkGrid(7, &grid));

    const std::vector<unsigned> order = setOrder(grid.masks, 7);

    ASSERT_EQ(std::size_t(64), order.size());
    expectGridQuad(grid, order.front(), order.front(), "first set");
    expectGridQuad(grid, order[31], order[31], "middle set");
    expectGridQuad(grid, order[62], order[62], "last set within the limit");
    expectGridQuad(grid, order[63], allLights(7), "set past the limit");
    EXPECT_EQ(1, grid.warnings);
}
