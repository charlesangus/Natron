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

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "CyclesTestUtils.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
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
};

std::string
ballPrim(const char* name,
         double x,
         bool instanced)
{
    const std::string translate = "        double3 xformOp:translate = (" + std::to_string(x) + ", " + std::to_string(kBallY) + ", " + std::to_string(kBallHeight) + ")\n"
        + "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n";

    return std::string("    def Xform \"") + name + "\" (\n"
        + (instanced ? "        instanceable = true\n" : "")
        + "        prepend references = </Ball>\n"
          "    )\n"
          "    {\n"
        + translate + "    }\n";
}

// Ball A on the left and ball B on the right, over a ground facing the camera above them. The light
// slants towards the top of the frame, so that each ball and its shadow are seen side by side. The
// surface has no specular, so that every renderer shades it alike.
std::string
ballsOverGround(const std::string& links,
                bool instanced)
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
        + ballPrim("A", -kBallX, instanced) + ballPrim("B", kBallX, instanced)
        + "    def DistantLight \"Sun\" (prepend apiSchemas = [\"ShadowAPI\"]) {\n"
          "        float inputs:angle = 0.53\n"
          "        float inputs:intensity = 3.14159265\n"
          "        bool inputs:normalize = 1\n"
          "        bool inputs:shadow:enable = 1\n"
          "        double xformOp:rotateX = 45\n"
          "        uniform token[] xformOpOrder = [\"xformOp:rotateX\"]\n"
        + links + "    }\n"
                  "}\n";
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

// False after a gtest failure.
bool
renderLevels(const DelegateCase& delegate,
             const std::string& links,
             bool instanced,
             Levels* levels)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    if (!layer->ImportFromString(ballsOverGround(links, instanced))) {
        ADD_FAILURE() << "the scene did not parse";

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
    request.scene = SceneOps::appendLayer(ScenePayload(), layer, 1);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = kFrameSize;
    request.height = kFrameSize;
    request.renderer = delegate.id;
    request.settings = delegate.settings;
    std::string error;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath("/World/Cam"), request.time, 1., HydraRender::eFitModeFill, &request.frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    HydraRender::Result result;
    const bool rendered = HydraRender::render(request, &result, &error);
    HydraRender::release(&owner);
    if (!rendered) {
        ADD_FAILURE() << delegate.name << ": " << error;

        return false;
    }
    if (result.rgba.size() != std::size_t(kFrameSize * kFrameSize * 4)) {
        ADD_FAILURE() << delegate.name << " gave " << result.rgba.size() << " values for " << kFrameSize << " x " << kFrameSize << " pixels";

        return false;
    }

    // The balls are nearer the camera than the ground, so they are seen farther from the centre.
    const double nearer = kCameraHeight / (kCameraHeight - kBallHeight);
    // The light slants at 45 degrees, so a shadow falls as far along the ground as its ball is high.
    const double shadowY = kBallY + kBallHeight;

    levels->ballA = regionLevel(result.rgba, -kBallX * nearer, kBallY * nearer);
    levels->ballB = regionLevel(result.rgba, kBallX * nearer, kBallY * nearer);
    levels->shadowA = regionLevel(result.rgba, -kBallX, shadowY);
    levels->shadowB = regionLevel(result.rgba, kBallX, shadowY);
    levels->ground = regionLevel(result.rgba, 0., shadowY);

    return true;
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

    if (!renderLevels(delegate, std::string(), false, &unlinked)
        || !renderLevels(delegate, lightExcludes("/World/B"), false, &lightLinked)
        || !renderLevels(delegate, "        rel collection:shadowLink:excludes = </World/B>\n", false, &shadowLinked)
        || !renderLevels(delegate, std::string(), true, &instances)
        || !renderLevels(delegate, lightExcludes("/World/A"), true, &instancesWithoutA)
        || !renderLevels(delegate, lightExcludes("/World/B"), true, &instancesWithoutB)) {
        return false;
    }
    measurement->name = delegate.name;
    measurement->id = delegate.id;
    measurement->light = lightVerdict(unlinked, lightLinked);
    measurement->shadow = shadowVerdict(unlinked, shadowLinked);

    const std::string rows = levelsRow(delegate.name, "unlinked", unlinked)
        + levelsRow(delegate.name, "light excludes B", lightLinked)
        + levelsRow(delegate.name, "shadow excludes B", shadowLinked)
        + levelsRow(delegate.name, "instances", instances)
        + levelsRow(delegate.name, "instances, excludes A", instancesWithoutA)
        + levelsRow(delegate.name, "instances, excludes B", instancesWithoutB)
        + delegate.name + ": light links " + verdictName(measurement->light)
        + ", shadow links " + verdictName(measurement->shadow)
        + ", instance links " + instanceVerdict(instances, instancesWithoutA, instancesWithoutB) + "\n";

    // Printed as it is measured, so that a later delegate that takes the process down leaves it.
    std::printf("%s", rows.c_str());
    std::fflush(stdout);
    *table += rows;
    expectLit(delegate, "unlinked", unlinked);
    expectLit(delegate, "instances", instances);

    return true;
}
} // anon namespace

// One test for every delegate, so that a failure shows what each of them does.
TEST(USDLightLinkDelegates, TheConstantsMatchWhatEachDelegateRenders)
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

    std::string table = "delegate render                  ball A  ball B shadow A shadow B  ground\n";
    std::printf("%s", table.c_str());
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
    }
}
