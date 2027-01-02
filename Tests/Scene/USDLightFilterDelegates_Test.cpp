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

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDInline.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDLightFilter.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"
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

const char* const kDecayClass = "DecayLightFilter";
const char* const kLightPath = "/World/Key";
const char* const kFilterPath = "/World/Filter";
// Every piece of the scene is farther from the light than these, so the decay filter leaves the whole of it lit.
const double kFarStart = 1.;
const double kFarEnd = 2.;

// The nodes that author the probe's scene: its geometry and camera as usda, the key light, and a decay
// filter.
struct FilterGraph {
    NodePtr geometry;
    NodePtr light;
    NodePtr filter;
    NodePtr merge;
};

template <typename KNOB>
KNOB*
knobOf(const NodePtr& node,
       const std::string& name)
{
    KNOB* knob = dynamic_cast<KNOB*>(node->getKnobByName(name).get());

    if (!knob) {
        ADD_FAILURE() << node->getScriptName_mt_safe() << " has no knob " << name << " of the expected type";
    }

    return knob;
}

bool
setDouble(const NodePtr& node,
          const std::string& name,
          double value,
          int dimension = 0)
{
    KnobDouble* knob = knobOf<KnobDouble>(node, name);

    if (knob) {
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    return knob != NULL;
}

bool
setBool(const NodePtr& node,
        const std::string& name,
        bool value)
{
    KnobBool* knob = knobOf<KnobBool>(node, name);

    if (knob) {
        knob->setValue(value);
    }

    return knob != NULL;
}

bool
setString(const NodePtr& node,
          const std::string& name,
          const std::string& value)
{
    KnobString* knob = knobOf<KnobString>(node, name);

    if (knob) {
        knob->setValue(value);
    }

    return knob != NULL;
}

bool
setChoice(const NodePtr& node,
          const std::string& name,
          const std::string& id)
{
    KnobChoice* knob = knobOf<KnobChoice>(node, name);

    if (knob) {
        knob->setValueFromID(id, 0);
    }

    return knob != NULL;
}

std::string
decayKnob(const char* attribute)
{
    const std::string name = USDLightFilter::getMoonRayKnobName(kDecayClass, attribute);

    EXPECT_FALSE(name.empty()) << kDecayClass << "." << attribute;

    return name;
}

bool
setNearFalloff(const FilterGraph& graph,
               double start,
               double end)
{
    return setDouble(graph.filter, decayKnob("near_start"), start) && setDouble(graph.filter, decayKnob("near_end"), end);
}

// The light is keyLight()'s. Normalize is off, as UsdLux's fallback leaves it in the usda, though the light
// node's default is on.
bool
setUpGraph(const FilterGraph& graph)
{
    return setString(graph.geometry, kUSDInlineParamUSDSource, scene(std::string()))
        && setString(graph.light, kSceneParamPrimPath, kLightPath)
        && setChoice(graph.light, kUSDLightParamType, "sphere")
        && setDouble(graph.light, kUSDLightParamRadius, 1.)
        && setDouble(graph.light, kUSDLightParamIntensity, kLightHeight * kLightHeight)
        && setBool(graph.light, kUSDLightParamNormalize, false)
        && setBool(graph.light, kUSDLightParamShadowEnable, true)
        && setDouble(graph.light, kSceneParamTranslate, kLightHeight, 2)
        && setString(graph.filter, kSceneParamPrimPath, kFilterPath)
        && setChoice(graph.filter, kUSDLightFilterParamType, kDecayClass)
        && setBool(graph.filter, decayKnob("falloff_near"), true)
        && setNearFalloff(graph, kNearStart, kNearEnd)
        && graph.merge->connectInput(graph.geometry, 0)
        && graph.merge->connectInput(graph.light, 1)
        && graph.merge->connectInput(graph.filter, 2);
}

bool
setFiltered(const FilterGraph& graph,
            bool filtered)
{
    return setString(graph.light, kUSDLightParamFilters, filtered ? std::string(kFilterPath) : std::string());
}

// Renders what the graph's merge gives on owner's engine, which is kept. *freshEngine tells whether the
// render made that engine. False after a gtest failure.
bool
renderGraph(const DelegateCase& delegate,
            const FilterGraph& graph,
            const void* owner,
            Frame* frame,
            bool* freshEngine = NULL)
{
    HydraRender::Request request;
    std::string error;

    if (graph.merge->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &request.scene, &error) != EffectInstance::eRenderRoIRetCodeOk) {
        ADD_FAILURE() << "the nodes gave no scene: " << error;

        return false;
    }

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(request.scene);
    if (!stage) {
        ADD_FAILURE() << "the nodes' scene did not compose";

        return false;
    }
    request.owner = owner;
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = kFrameSize;
    request.height = kFrameSize;
    request.renderer = delegate.id;
    request.settings = delegate.settings;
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
    if (freshEngine) {
        *freshEngine = result.trace.freshEngine;
    }

    return true;
}

// Renders the graph on an engine of its own. False after a gtest failure.
bool
renderGraphFresh(const DelegateCase& delegate,
                 const FilterGraph& graph,
                 Frame* frame)
{
    static const int owner = 0;
    const bool rendered = renderGraph(delegate, graph, &owner, frame);

    HydraRender::release(&owner);

    return rendered;
}
} // anon namespace

// The node-driven cases need a project for their nodes; the probe's case shares the fixture, as each part's
// ctest entry is what requires every bundled delegate.
class USDLightFilterDelegates
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    // False after a gtest failure.
    bool makeGraph(FilterGraph* graph)
    {
        graph->geometry = createNode(QString::fromUtf8(PLUGINID_NATRON_USDINLINE));
        graph->light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
        graph->filter = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
        graph->merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
        if (!graph->geometry || !graph->light || !graph->filter || !graph->merge) {
            ADD_FAILURE() << "a node could not be created";

            return false;
        }
        if (!setUpGraph(*graph)) {
            ADD_FAILURE() << "the nodes could not be set up";

            return false;
        }

        return true;
    }
};

// One ctest entry runs a whole suite, and every case renders each bundled delegate several times, so the
// probe's case and the node-driven ones, which take about as long, are split over two suites to keep each
// entry inside the test time budget.
class USDLightFilterDelegatesPart1 : public USDLightFilterDelegates { };
class USDLightFilterDelegatesPart2 : public USDLightFilterDelegates { };

// One test for every delegate, so that a failure shows what each of them does.
TEST_F(USDLightFilterDelegatesPart1, TheConstantsMatchWhatEachDelegateRenders)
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
        EXPECT_STREQ(verdictName(expectedVerdict(RenderDelegates::honoursFilterLinks(m.id))), verdictName(m.expression)) << m.name << "'s filterLink membership expression; measured:\n"
                                                                                                                         << table;
        // No schema declares the typed form's type name, so the adapter plug-in makes nothing of it.
        EXPECT_STREQ(verdictName(typedAvailable ? eVerdictIgnored : eVerdictUnavailable), verdictName(m.typed)) << m.name << "'s typed light filter; measured:\n"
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

TEST_F(USDLightFilterDelegatesPart2, NodeAuthoredFiltersRenderAsTheConstantsSay)
{
    FilterGraph graph;
    ASSERT_TRUE(makeGraph(&graph));

    for (const DelegateCase& delegate : bundledDelegates()) {
        Frame unfilteredFrame;
        Frame filteredFrame;
        Frame linkedFrame;
        Frame includedFrame;

        if (!setFiltered(graph, false) || !renderGraphFresh(delegate, graph, &unfilteredFrame)
            || !setFiltered(graph, true) || !renderGraphFresh(delegate, graph, &filteredFrame)
            || !setString(graph.filter, kUSDLightFilterParamExcludes, "/World/B") || !renderGraphFresh(delegate, graph, &linkedFrame)
            || !setString(graph.filter, kUSDLightFilterParamExcludes, std::string())
            || !setString(graph.filter, kUSDLightFilterParamIncludes, "/World/A") || !renderGraphFresh(delegate, graph, &includedFrame)
            || !setString(graph.filter, kUSDLightFilterParamIncludes, std::string())) {
            HydraRender::releaseAllCpuEngines();
            continue;
        }

        const Levels unfiltered = levelsOf(unfilteredFrame);
        const Levels filtered = levelsOf(filteredFrame);
        const Levels linked = levelsOf(linkedFrame);
        const Levels included = levelsOf(includedFrame);
        const std::string table = levelsRow(delegate.name, "nodes, unfiltered", unfiltered) + levelsRow(delegate.name, "nodes, decay", filtered)
            + levelsRow(delegate.name, "nodes, decay excluding B", linked) + levelsRow(delegate.name, "nodes, decay including A", included);
        printRow(table);

        EXPECT_GT(unfiltered.ballA, kLitLevel) << delegate.name << ": ball A is not lit";
        EXPECT_GT(unfiltered.ballB, kLitLevel) << delegate.name << ": ball B is not lit";
        EXPECT_GT(unfiltered.ground, kLitLevel) << delegate.name << ": the ground is not lit";

        const bool filters = RenderDelegates::honoursLightFilters(delegate.id);
        const bool links = filters && RenderDelegates::honoursFilterLinks(delegate.id);
        EXPECT_STREQ(verdictName(expectedVerdict(filters)), verdictName(filterVerdict(unfiltered, filtered))) << delegate.name << "'s decay filter from the nodes; measured:\n"
                                                                                                              << table;
        if (filters) {
            EXPECT_STREQ(verdictName(expectedVerdict(links)), verdictName(linkVerdict(unfiltered, linked))) << delegate.name << "'s Excludes from the nodes; measured:\n"
                                                                                                            << table;
            EXPECT_STREQ(verdictName(expectedVerdict(links)), verdictName(linkVerdict(unfiltered, included))) << delegate.name << "'s Includes from the nodes; measured:\n"
                                                                                                              << table;
            if (links) {
                EXPECT_TRUE(unchanged(linked.ballB, unfiltered.ballB)) << delegate.name << ": the excluded ball B is filtered; measured:\n"
                                                                       << table;
                EXPECT_TRUE(unchanged(included.ballB, unfiltered.ballB)) << delegate.name << ": ball B, outside Includes, is filtered; measured:\n"
                                                                         << table;
            }
        } else {
            EXPECT_LE(worstPixel(unfilteredFrame, filteredFrame), kSamePixel) << delegate.name << " ignores light filters, yet the nodes' filter changed its render";
            EXPECT_LE(worstPixel(unfilteredFrame, linkedFrame), kSamePixel) << delegate.name << " ignores light filters, yet the nodes' linked filter changed its render";
            EXPECT_LE(worstPixel(unfilteredFrame, includedFrame), kSamePixel) << delegate.name << " ignores light filters, yet the nodes' included filter changed its render";
        }
        HydraRender::releaseAllCpuEngines();
    }
}

TEST_F(USDLightFilterDelegatesPart2, AFalloffEditOnALiveEngineMatchesAFreshRender)
{
    FilterGraph graph;
    ASSERT_TRUE(makeGraph(&graph));
    ASSERT_TRUE(setFiltered(graph, true));

    for (const DelegateCase& delegate : bundledDelegates()) {
        static const int owner = 0;
        Frame before;
        Frame after;
        Frame fresh;
        bool firstFresh = false;
        bool editFresh = true;

        const bool live = setNearFalloff(graph, kFarStart, kFarEnd) && renderGraph(delegate, graph, &owner, &before, &firstFresh)
            && setNearFalloff(graph, kNearStart, kNearEnd) && renderGraph(delegate, graph, &owner, &after, &editFresh);

        HydraRender::release(&owner);
        if (!live || !renderGraphFresh(delegate, graph, &fresh)) {
            HydraRender::releaseAllCpuEngines();
            continue;
        }

        const Levels beforeLevels = levelsOf(before);
        const Levels afterLevels = levelsOf(after);
        const Levels freshLevels = levelsOf(fresh);
        const std::string table = levelsRow(delegate.name, "live, decay past the scene", beforeLevels) + levelsRow(delegate.name, "live, decay edited", afterLevels)
            + levelsRow(delegate.name, "fresh, decay edited", freshLevels);
        printRow(table);

        EXPECT_TRUE(firstFresh) << delegate.name;
        EXPECT_FALSE(editFresh) << delegate.name << ": the falloff edit made the engine again";
        EXPECT_TRUE(allUnchanged(freshLevels, afterLevels)) << delegate.name << ": the live engine and a fresh one disagree; measured:\n"
                                                            << table;
        EXPECT_STREQ(verdictName(expectedVerdict(RenderDelegates::honoursLightFilters(delegate.id))), verdictName(filterVerdict(beforeLevels, afterLevels)))
            << delegate.name << "'s live falloff edit; measured:\n"
            << table;
        HydraRender::releaseAllCpuEngines();
    }
}

// The filter sits beside the excluded ball under /World, so the render shows whether its Excludes path
// still names the ball once the filter is placed under the light.
TEST_F(USDLightFilterDelegatesPart2, AFilterInputRendersAsTheKnobAttachedFilter)
{
    static const char* const kNestedFilterPath = "/World/Decay";
    FilterGraph graph;
    ASSERT_TRUE(makeGraph(&graph));
    ASSERT_TRUE(setString(graph.filter, kSceneParamPrimPath, kNestedFilterPath));
    ASSERT_TRUE(setString(graph.filter, kUSDLightFilterParamExcludes, "/World/B"));

    for (const DelegateCase& delegate : bundledDelegates()) {
        if (delegate.id != kMoonRayRendererId) {
            continue;
        }
        Frame unfilteredFrame;
        Frame knobFrame;
        Frame inputFrame;

        const bool rendered = setString(graph.light, kUSDLightParamFilters, std::string()) && renderGraphFresh(delegate, graph, &unfilteredFrame)
            && setString(graph.light, kUSDLightParamFilters, kNestedFilterPath) && renderGraphFresh(delegate, graph, &knobFrame)
            && setString(graph.light, kUSDLightParamFilters, std::string());
        if (rendered) {
            graph.merge->disconnectInput(2);
            EXPECT_TRUE(graph.light->connectInput(graph.filter, 0));
        }
        const bool renderedInput = rendered && renderGraphFresh(delegate, graph, &inputFrame);
        graph.light->disconnectInput(0);
        EXPECT_TRUE(graph.merge->connectInput(graph.filter, 2));
        HydraRender::releaseAllCpuEngines();
        if (!renderedInput) {
            continue;
        }

        const Levels unfiltered = levelsOf(unfilteredFrame);
        const Levels knob = levelsOf(knobFrame);
        const Levels input = levelsOf(inputFrame);
        const std::string table = levelsRow(delegate.name, "nodes, unfiltered", unfiltered) + levelsRow(delegate.name, "knob, decay excluding B", knob)
            + levelsRow(delegate.name, "Filter1, decay excluding B", input);
        printRow(table);

        const bool links = RenderDelegates::honoursLightFilters(delegate.id) && RenderDelegates::honoursFilterLinks(delegate.id);
        EXPECT_STREQ(verdictName(expectedVerdict(links)), verdictName(linkVerdict(unfiltered, knob))) << delegate.name << "'s knob-attached filter; measured:\n"
                                                                                                      << table;
        EXPECT_TRUE(allUnchanged(knob, input)) << delegate.name << ": the Filter1 filter renders unlike the knob-attached one; measured:\n"
                                               << table;
        if (links) {
            EXPECT_TRUE(unchanged(input.ballB, unfiltered.ballB)) << delegate.name << ": the excluded ball B is filtered through Filter1; measured:\n"
                                                                  << table;
        }
    }
}
