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
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/type.h>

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
// The light is straight over the camera, out of its view.
const double kLightHeight = 30.;
// A region is the mean of the square of pixels this far around its centre.
const int kRegionReach = 2;
// The ground region, away from the balls and their shadows.
const double kGroundY = 4.;

// The decay filter fades the light in between these distances from it. The tops of the balls the camera
// sees are nearer than the start, and every piece of ground it sees is farther than the end, so a delegate
// that honours the filter leaves the balls unlit and the ground as it was.
const double kNearStart = 27.;
const double kNearEnd = 28.;

// Unfiltered, the regions the light reaches are well above this; one below it is not lit.
const double kLitLevel = 0.1;
// A region the filter darkened keeps at most this much of its unfiltered level: what bounces off the ground.
const double kUnlitFraction = 0.25;
// A region a filter does not concern stays within this fraction of its unfiltered level.
const double kUnchangedFraction = 0.1;
// A renderer that ignores a filter traces the same paths with it, so only rounding may differ.
const double kSamePixel = 1e-3;

const char* const kTypedFilter = "MoonrayLightFilter";
const char* const kTypedFilterAdapter = "MoonrayLightFilterAdapter";

struct Levels {
    double ballA = 0.;
    double ballB = 0.;
    double ground = 0.;
};

enum VerdictEnum {
    eVerdictHonoured,
    eVerdictIgnored,
    eVerdictUnavailable,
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
    case eVerdictUnavailable:

        return "type unavailable";
    case eVerdictUnclear:
        break;
    }

    return "UNCLEAR";
}

enum FilterFormEnum {
    eFilterFormPlain,
    eFilterFormMoonRayClass,
    eFilterFormTyped
};

struct Frame {
    std::vector<float> rgba;
};

struct DelegateCase {
    const char* name;
    std::string id;
    Settings settings;
};

struct Measurement {
    std::string name;
    std::string id;
    VerdictEnum plain = eVerdictUnclear;
    VerdictEnum moonRayClass = eVerdictUnclear;
    VerdictEnum typed = eVerdictUnclear;
    VerdictEnum filterLink = eVerdictUnclear;
    VerdictEnum expression = eVerdictUnclear;
    // The largest difference of any pixel between the unfiltered render and one with a filter.
    double worstPixel = 0.;
};

// The hdMoonray adapter plug-in declares the type; without it UsdImaging makes nothing of such a prim.
bool
typedFilterAvailable()
{
    return !PXR_NS::PlugRegistry::FindTypeByName(kTypedFilterAdapter).IsUnknown();
}

std::string
ballPrim(const char* name,
         double x)
{
    return std::string("    def Xform \"") + name + "\" (\n"
        + "        prepend references = </Ball>\n"
          "    )\n"
          "    {\n"
          "        double3 xformOp:translate = ("
        + std::to_string(x) + ", " + std::to_string(kBallY) + ", " + std::to_string(kBallHeight) + ")\n"
        + "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "    }\n";
}

// A sphere light with the intensity that makes up for its distance, holding the filter when filtered.
std::string
keyLight(bool filtered)
{
    return "    def SphereLight \"Key\" (prepend apiSchemas = [\"ShadowAPI\"]) {\n"
           "        float inputs:radius = 1\n"
           "        float inputs:intensity = "
        + std::to_string(kLightHeight * kLightHeight) + "\n"
        + "        bool inputs:shadow:enable = 1\n"
          "        double3 xformOp:translate = (0, 0, "
        + std::to_string(kLightHeight) + ")\n"
        + "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
        + (filtered ? "        rel light:filters = </World/Filter>\n" : "") + "    }\n";
}

// The decay filter's own attributes, in the namespace hdMoonray reads them from.
std::string
decayAttributes()
{
    return "        uniform token moonray:class = \"DecayLightFilter\"\n"
           "        bool moonray:falloff_near = 1\n"
           "        float moonray:near_start = "
        + std::to_string(kNearStart) + "\n"
        + "        float moonray:near_end = " + std::to_string(kNearEnd) + "\n";
}

std::string
filterPrim(FilterFormEnum form,
           const std::string& links)
{
    switch (form) {
    case eFilterFormPlain:

        return "    def LightFilter \"Filter\" {\n" + links + "    }\n";
    case eFilterFormMoonRayClass:

        return "    def LightFilter \"Filter\" {\n" + decayAttributes() + links + "    }\n";
    case eFilterFormTyped:
        break;
    }

    return std::string("    def ") + kTypedFilter + " \"Filter\" {\n" + decayAttributes() + links + "    }\n";
}

// A typed MoonrayLightFilter has no schema giving filterLink's includeRoot a fallback, so the link modes
// author it.
const char* const kExcludeB = "        uniform bool collection:filterLink:includeRoot = 1\n"
                              "        rel collection:filterLink:excludes = </World/B>\n";
const char* const kExpressionWithoutB = "        uniform bool collection:filterLink:includeRoot = 0\n"
                                        "        uniform pathExpression collection:filterLink:membershipExpression = \"/World// - /World/B//\"\n";

// The balls and the light over a ground facing the camera above them. The surface has no specular, so that
// every renderer shades it alike.
std::string
scene(const std::string& lights)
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
        + ballPrim("A", -kBallX) + ballPrim("B", kBallX) + lights + "}\n";
}

std::string
unfilteredScene()
{
    return scene(keyLight(false));
}

std::string
filteredScene(FilterFormEnum form,
              const std::string& links)
{
    return scene(keyLight(true) + filterPrim(form, links));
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
    Levels levels;

    levels.ballA = regionLevel(frame.rgba, -kBallX * nearer, kBallY * nearer);
    levels.ballB = regionLevel(frame.rgba, kBallX * nearer, kBallY * nearer);
    levels.ground = regionLevel(frame.rgba, 0., kGroundY);

    return levels;
}

double
worstPixel(const Frame& a,
           const Frame& b)
{
    double worst = 0.;

    for (std::size_t i = 0; i < std::min(a.rgba.size(), b.rgba.size()); ++i) {
        worst = std::max(worst, std::abs(double(a.rgba[i]) - double(b.rgba[i])));
    }

    return worst;
}

// Renders usda on an engine of its own. False after a gtest failure.
bool
renderFresh(const DelegateCase& delegate,
            const std::string& usda,
            Frame* frame)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");

    if (!layer->ImportFromString(usda)) {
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
    frame->rgba = result.rgba;

    return true;
}

bool
unchanged(double level,
          double unfiltered)
{
    return std::abs(level - unfiltered) <= kUnchangedFraction * unfiltered;
}

bool
unlit(double level,
      double unfiltered)
{
    return level < kUnlitFraction * unfiltered;
}

bool
allUnchanged(const Levels& unfiltered,
             const Levels& filtered)
{
    return unchanged(filtered.ballA, unfiltered.ballA) && unchanged(filtered.ballB, unfiltered.ballB) && unchanged(filtered.ground, unfiltered.ground);
}

// A filter on every ball and none of the ground darkens both balls alone.
VerdictEnum
filterVerdict(const Levels& unfiltered,
              const Levels& filtered)
{
    if (allUnchanged(unfiltered, filtered)) {
        return eVerdictIgnored;
    }
    if (unlit(filtered.ballA, unfiltered.ballA) && unlit(filtered.ballB, unfiltered.ballB) && unchanged(filtered.ground, unfiltered.ground)) {
        return eVerdictHonoured;
    }

    return eVerdictUnclear;
}

// With B out of the filter's link, B keeps its unfiltered light. A delegate that ignores the link filters
// both balls, and one that ignores the filter neither.
VerdictEnum
linkVerdict(const Levels& unfiltered,
            const Levels& linked)
{
    if (!unchanged(linked.ground, unfiltered.ground)) {
        return eVerdictUnclear;
    }
    if (unlit(linked.ballA, unfiltered.ballA) && unchanged(linked.ballB, unfiltered.ballB)) {
        return eVerdictHonoured;
    }
    if (allUnchanged(unfiltered, linked) || (unlit(linked.ballA, unfiltered.ballA) && unlit(linked.ballB, unfiltered.ballB))) {
        return eVerdictIgnored;
    }

    return eVerdictUnclear;
}

std::string
levelsRow(const char* delegate,
          const char* render,
          const Levels& levels)
{
    char line[160];

    std::snprintf(line, sizeof(line), "%-8s %-26s %7.4f %7.4f %7.4f\n", delegate, render, levels.ballA, levels.ballB, levels.ground);

    return line;
}

std::string
verdictRow(const Measurement& m)
{
    char line[320];

    std::snprintf(line, sizeof(line), "light filters: %-8s plain %-8s moonray:class %-8s typed %-16s filterLink %-8s expression %-8s worst pixel %g\n",
                  m.name.c_str(), verdictName(m.plain), verdictName(m.moonRayClass), verdictName(m.typed), verdictName(m.filterLink), verdictName(m.expression), m.worstPixel);

    return line;
}

void
printRow(const std::string& row)
{
    std::printf("%s", row.c_str());
    std::fflush(stdout);
}

// Renders usda, adds its row to *rows and its levels to *levels, and raises *worst to its largest difference
// from unfiltered. False after a gtest failure.
bool
measureFilter(const DelegateCase& delegate,
              const char* render,
              const std::string& usda,
              const Frame& unfiltered,
              std::string* rows,
              Levels* levels,
              double* worst)
{
    Frame frame;

    if (!renderFresh(delegate, usda, &frame)) {
        return false;
    }
    *levels = levelsOf(frame);
    *worst = std::max(*worst, worstPixel(unfiltered, frame));
    *rows += levelsRow(delegate.name, render, *levels);

    return true;
}

// Adds delegate's rows to *table and its verdicts to *measurement. False after a gtest failure.
bool
measure(const DelegateCase& delegate,
        bool typedAvailable,
        std::string* table,
        Measurement* measurement)
{
    Frame unfilteredFrame;

    if (!renderFresh(delegate, unfilteredScene(), &unfilteredFrame)) {
        return false;
    }

    const Levels unfiltered = levelsOf(unfilteredFrame);
    std::string rows = levelsRow(delegate.name, "unfiltered", unfiltered);
    Levels plain;
    Levels moonRayClass;
    Levels typed;
    Levels filterLink;
    Levels expression;
    double worst = 0.;

    if (!measureFilter(delegate, "plain", filteredScene(eFilterFormPlain, std::string()), unfilteredFrame, &rows, &plain, &worst)
        || !measureFilter(delegate, "moonray:class decay", filteredScene(eFilterFormMoonRayClass, std::string()), unfilteredFrame, &rows, &moonRayClass, &worst)) {
        return false;
    }
    measurement->name = delegate.name;
    measurement->id = delegate.id;
    measurement->plain = filterVerdict(unfiltered, plain);
    measurement->moonRayClass = filterVerdict(unfiltered, moonRayClass);
    measurement->typed = eVerdictUnavailable;
    if (typedAvailable) {
        if (!measureFilter(delegate, "typed decay", filteredScene(eFilterFormTyped, std::string()), unfilteredFrame, &rows, &typed, &worst)) {
            return false;
        }
        measurement->typed = filterVerdict(unfiltered, typed);
    }

    // The links go on whichever decay form the delegate honoured, so that a link verdict is not lost to a
    // filter the delegate never made.
    const FilterFormEnum linkForm = ((measurement->moonRayClass != eVerdictHonoured) && (measurement->typed == eVerdictHonoured)) ? eFilterFormTyped : eFilterFormMoonRayClass;

    if (!measureFilter(delegate, "filterLink excludes B", filteredScene(linkForm, kExcludeB), unfilteredFrame, &rows, &filterLink, &worst)
        || !measureFilter(delegate, "expression without B", filteredScene(linkForm, kExpressionWithoutB), unfilteredFrame, &rows, &expression, &worst)) {
        return false;
    }
    measurement->filterLink = linkVerdict(unfiltered, filterLink);
    measurement->expression = linkVerdict(unfiltered, expression);
    measurement->worstPixel = worst;

    rows += verdictRow(*measurement);
    // Printed as it is measured, so that a later delegate that takes the process down leaves it.
    printRow(rows);
    *table += rows;

    EXPECT_GT(unfiltered.ballA, kLitLevel) << delegate.name << ": ball A is not lit";
    EXPECT_GT(unfiltered.ballB, kLitLevel) << delegate.name << ": ball B is not lit";
    EXPECT_GT(unfiltered.ground, kLitLevel) << delegate.name << ": the ground is not lit";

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

VerdictEnum
expectedVerdict(bool honours)
{
    return honours ? eVerdictHonoured : eVerdictIgnored;
}

// Honoured when either decay form was, ignored when neither was and neither was unclear.
VerdictEnum
filtersVerdict(const Measurement& m)
{
    if ((m.moonRayClass == eVerdictHonoured) || (m.typed == eVerdictHonoured)) {
        return eVerdictHonoured;
    }
    if ((m.moonRayClass == eVerdictUnclear) || (m.typed == eVerdictUnclear)) {
        return eVerdictUnclear;
    }

    return eVerdictIgnored;
}
} // anon namespace

// One test for every delegate, so that a failure shows what each of them does.
TEST(USDLightFilterDelegates, TheConstantsMatchWhatEachDelegateRenders)
{
    const std::vector<DelegateCase> delegates = bundledDelegates();
    const bool typedAvailable = typedFilterAvailable();

    if (!typedAvailable) {
        printRow(std::string("light filters: the ") + kTypedFilter + " type is unavailable: no plug-in declares " + kTypedFilterAdapter + "\n");
    }

    std::string table = "delegate render                      ball A  ball B  ground\n";
    printRow(table);
    std::vector<Measurement> measurements;
    for (const DelegateCase& delegate : delegates) {
        Measurement measurement;
        if (measure(delegate, typedAvailable, &table, &measurement)) {
            measurements.push_back(measurement);
        }
        HydraRender::releaseAllCpuEngines();
    }

    for (const Measurement& m : measurements) {
        const bool filters = RenderDelegates::honoursLightFilters(m.id);

        EXPECT_STREQ(verdictName(expectedVerdict(filters)), verdictName(filtersVerdict(m))) << m.name << "'s light filters; measured:\n"
                                                                                            << table;
        EXPECT_STREQ(verdictName(expectedVerdict(RenderDelegates::honoursFilterLinks(m.id))), verdictName(m.filterLink)) << m.name << "'s filterLink; measured:\n"
                                                                                                                         << table;
        // A plain filter has no parameters of its own, so it changes no render.
        EXPECT_STREQ(verdictName(eVerdictIgnored), verdictName(m.plain)) << m.name << "'s plain light filter; measured:\n"
                                                                         << table;
        if (!filters) {
            EXPECT_LE(m.worstPixel, kSamePixel) << m.name << " ignores light filters, yet a filter changed its render; measured:\n"
                                                << table;
        }
    }
}
