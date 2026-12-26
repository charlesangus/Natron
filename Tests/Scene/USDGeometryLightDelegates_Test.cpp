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

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDGeometryLight.h"
#include "Engine/Nodes/Scene/USDInline.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"
#include "LightLevelsTestUtils.h"

NATRON_NAMESPACE_USING

using namespace LightLevelsTestUtils;

namespace {
typedef std::map<std::string, PXR_NS::VtValue> DelegateSettings;

const int kFrameSize = 64;
const double kCameraHeight = 20.;
// The emitters sit over the camera, out of its view, so that the frame sees only the ground they light.
const double kQuadHeight = 25.;
const double kQuadHalfWidth = 30.;
// volume-sphere.0001.vdb holds a sphere of radius 0.5 centred at x = -0.625; kVolumeScale and the
// volume's translate put its centre over the camera, kVolumeHeight above the ground.
const double kVolumeScale = 30.;
const double kVolumeHeight = 40.;
const double kVolumeEmission = 10.;
const char* const kVolumeFile = NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb";

// The ground a lit emitter reaches is well above this; below it the ground is unlit.
const double kLitLevel = 0.02;
// A render the light's inputs do not concern stays within this fraction of the one it is compared with.
const double kUnchangedFraction = 0.1;
// Four times the intensity gives four times the light, within this fraction for the path tracers' noise.
const double kIntensityRatio = 4.;
const double kRatioTolerance = 0.15;
// A ground lit by the light's colour (0, 0.5, 1) alone keeps its red below this fraction of its blue.
const double kBlueRedFraction = 0.25;

struct Levels {
    double r = 0.;
    double g = 0.;
    double b = 0.;

    double level() const
    {
        return (r + g + b) / 3.;
    }
};

enum VerdictEnum {
    eVerdictHonoured,
    eVerdictEmissionOnly,
    eVerdictDropped,
    eVerdictNoLight,
    eVerdictUnclear
};

const char*
verdictName(VerdictEnum verdict)
{
    switch (verdict) {
    case eVerdictHonoured:

        return "honoured";
    case eVerdictEmissionOnly:

        return "emission only";
    case eVerdictDropped:

        return "dropped";
    case eVerdictNoLight:

        return "no light";
    case eVerdictUnclear:
        break;
    }

    return "UNCLEAR";
}

enum EmitterEnum {
    eEmitterMesh,
    eEmitterVolume
};

// The four renders of an emitter: (a) no LightAPI; (b) the API at intensity 1, the material's glow tinting
// it; (c) intensity 4; (d) a black material, no material response and a light colour of (0, 0.5, 1). The
// rest give a light colour of (0, 0.5, 1) to one material sync mode each.
enum ProbeEnum {
    eProbeNoApi,
    eProbeIntensityOne,
    eProbeIntensityFour,
    eProbeColourOnly,
    eProbeGlowTintsColour,
    eProbeIndependentColour,
    eProbeNoResponseGlowingMaterial
};

bool
blackMaterial(ProbeEnum probe)
{
    return (probe == eProbeColourOnly) || (probe == eProbeIndependentColour);
}

const char*
probeName(ProbeEnum probe)
{
    switch (probe) {
    case eProbeNoApi:

        return "no API";
    case eProbeIntensityOne:

        return "intensity 1";
    case eProbeIntensityFour:

        return "intensity 4";
    case eProbeColourOnly:

        return "black, colour (0,0.5,1)";
    case eProbeGlowTintsColour:

        return "glow tints, colour";
    case eProbeIndependentColour:

        return "independent, colour";
    case eProbeNoResponseGlowingMaterial:
        break;
    }

    return "no response, glowing";
}

struct DelegateCase {
    const char* name;
    std::string id;
    DelegateSettings settings;
};

struct Measurement {
    std::string name;
    std::string id;
    VerdictEnum mesh = eVerdictUnclear;
    VerdictEnum volume = eVerdictUnclear;
};

std::string
lightOpinions(ProbeEnum probe)
{
    switch (probe) {
    case eProbeNoApi:

        return std::string();
    case eProbeIntensityOne:

        return "        float inputs:intensity = 1\n"
               "        uniform token light:materialSyncMode = \"materialGlowTintsLight\"\n";
    case eProbeIntensityFour:

        return "        float inputs:intensity = 4\n"
               "        uniform token light:materialSyncMode = \"materialGlowTintsLight\"\n";
    case eProbeColourOnly:
    case eProbeNoResponseGlowingMaterial:

        return "        float inputs:intensity = 1\n"
               "        color3f inputs:color = (0, 0.5, 1)\n"
               "        uniform token light:materialSyncMode = \"noMaterialResponse\"\n";
    case eProbeGlowTintsColour:

        return "        float inputs:intensity = 1\n"
               "        color3f inputs:color = (0, 0.5, 1)\n"
               "        uniform token light:materialSyncMode = \"materialGlowTintsLight\"\n";
    case eProbeIndependentColour:
        break;
    }

    return "        float inputs:intensity = 1\n"
           "        color3f inputs:color = (0, 0.5, 1)\n"
           "        uniform token light:materialSyncMode = \"independent\"\n";
}

std::string
apiSchemas(const char* lightApi,
           ProbeEnum probe)
{
    return (probe == eProbeNoApi) ? std::string("[\"MaterialBindingAPI\"]") : std::string("[\"MaterialBindingAPI\", \"") + lightApi + "\"]";
}

// A quad facing the ground, bound to a UsdPreviewSurface of no diffuse that emits.
std::string
meshEmitter(ProbeEnum probe)
{
    const std::string h = std::to_string(kQuadHalfWidth);
    const std::string z = std::to_string(kQuadHeight);
    const char* const emission = blackMaterial(probe) ? "(0, 0, 0)" : "(1, 1, 1)";

    return "    def Mesh \"Emitter\" (prepend apiSchemas = " + apiSchemas("MeshLightAPI", probe) + ") {\n"
        + "        uniform token subdivisionScheme = \"none\"\n"
          "        uniform bool doubleSided = 1\n"
          "        int[] faceVertexCounts = [4]\n"
          "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
          "        point3f[] points = [(-"
        + h + ", -" + h + ", " + z + "), (-" + h + ", " + h + ", " + z + "), (" + h + ", " + h + ", " + z + "), (" + h + ", -" + h + ", " + z + ")]\n"
        + "        normal3f[] normals = [(0, 0, -1), (0, 0, -1), (0, 0, -1), (0, 0, -1)] (interpolation = \"vertex\")\n"
          "        rel material:binding = </World/Glow>\n"
        + lightOpinions(probe) + "    }\n"
        + "    def Material \"Glow\" {\n"
          "        token outputs:surface.connect = </World/Glow/Surface.outputs:surface>\n"
          "        def Shader \"Surface\" {\n"
          "            uniform token info:id = \"UsdPreviewSurface\"\n"
          "            color3f inputs:diffuseColor = (0, 0, 0)\n"
          "            int inputs:useSpecularWorkflow = 1\n"
          "            color3f inputs:specularColor = (0, 0, 0)\n"
          "            color3f inputs:emissiveColor = "
        + emission + "\n"
        + "            token outputs:surface\n"
          "        }\n"
          "    }\n";
}

// The fixture's sphere over the camera. UsdPreviewSurface has no volume output, so the material carries a
// Cycles and a MoonRay volume shader that emit.
std::string
volumeEmitter(ProbeEnum probe)
{
    const std::string strength = std::to_string(blackMaterial(probe) ? 0. : kVolumeEmission);

    return "    def Volume \"Emitter\" (prepend apiSchemas = " + apiSchemas("VolumeLightAPI", probe) + ") {\n"
        + "        rel field:density = </World/Emitter/density>\n"
          "        rel material:binding = </World/Glow>\n"
          "        double3 xformOp:translate = ("
        + std::to_string(0.625 * kVolumeScale) + ", 0, " + std::to_string(kVolumeHeight) + ")\n"
        + "        float3 xformOp:scale = (" + std::to_string(kVolumeScale) + ", " + std::to_string(kVolumeScale) + ", " + std::to_string(kVolumeScale) + ")\n"
        + "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:scale\"]\n"
        + lightOpinions(probe)
        + "        def OpenVDBAsset \"density\" {\n"
          "            asset filePath = @"
        + kVolumeFile + "@\n"
        + "            token fieldName = \"density\"\n"
          "        }\n"
          "    }\n"
          "    def Material \"Glow\" {\n"
          "        token outputs:cycles:volume.connect = </World/Glow/CyclesVolume.outputs:volume>\n"
          "        token outputs:moonray:volume.connect = </World/Glow/MoonRayVolume.outputs:volume>\n"
          "        def Shader \"CyclesVolume\" {\n"
          "            uniform token info:id = \"principled_volume\"\n"
          "            color3f inputs:emission_color = (1, 1, 1)\n"
          "            float inputs:emission_strength = "
        + strength + "\n"
        + "            token outputs:volume\n"
          "        }\n"
          "        def Shader \"MoonRayVolume\" {\n"
          "            uniform token info:id = \"BaseVolume\"\n"
          "            color3f inputs:emission_color = (1, 1, 1)\n"
          "            float inputs:emission_intensity = "
        + strength + "\n"
        + "            token outputs:volume\n"
          "        }\n"
          "    }\n";
}

const char* const kLayerHeader = "#usda 1.0\n"
                                 "(\n"
                                 "    metersPerUnit = 1\n"
                                 "    upAxis = \"Y\"\n"
                                 ")\n";

// A grey ground facing a camera kCameraHeight above it, lit by nothing but the emitter. The ground has no
// specular, so that every renderer shades it alike.
std::string
groundAndCamera()
{
    return "    def Camera \"Cam\" {\n"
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
          "        point3f[] points = [(-100, -100, 0), (100, -100, 0), (100, 100, 0), (-100, 100, 0)]\n"
          "        normal3f[] normals = [(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] (interpolation = \"vertex\")\n"
          "        rel material:binding = </World/Grey>\n"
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
          "    }\n";
}

std::string
emitterOf(EmitterEnum emitter,
          ProbeEnum probe)
{
    return (emitter == eEmitterMesh) ? meshEmitter(probe) : volumeEmitter(probe);
}

std::string
scene(EmitterEnum emitter,
      ProbeEnum probe)
{
    return kLayerHeader + std::string("def Xform \"World\" {\n") + groundAndCamera() + emitterOf(emitter, probe) + "}\n";
}

// The mean of each channel over the frame, all of which sees the ground.
Levels
levelsOf(const std::vector<float>& rgba)
{
    Levels levels;
    const std::size_t pixels = rgba.size() / 4;

    for (std::size_t i = 0; i < pixels; ++i) {
        levels.r += rgba[i * 4];
        levels.g += rgba[i * 4 + 1];
        levels.b += rgba[i * 4 + 2];
    }
    if (pixels) {
        levels.r /= pixels;
        levels.g /= pixels;
        levels.b /= pixels;
    }

    return levels;
}

// Renders usda, as the layer of hash layerHash, on owner's engine, which is kept. *freshEngine tells
// whether the render made that engine. False after a gtest failure.
bool
renderOn(const DelegateCase& delegate,
         const std::string& usda,
         const void* owner,
         U64 layerHash,
         Levels* levels,
         bool* freshEngine = NULL)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");

    if (!layer->ImportFromString(usda)) {
        ADD_FAILURE() << "the scene did not parse:\n"
                      << usda;

        return false;
    }

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    if (!stage) {
        ADD_FAILURE() << "the scene did not open";

        return false;
    }

    HydraRender::Request request;
    request.owner = owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), layer, layerHash);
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
    if (!HydraRender::render(request, &result, &error)) {
        ADD_FAILURE() << delegate.name << ": " << error;

        return false;
    }
    if (result.rgba.size() != std::size_t(kFrameSize * kFrameSize * 4)) {
        ADD_FAILURE() << delegate.name << " gave " << result.rgba.size() << " values for " << kFrameSize << " x " << kFrameSize << " pixels";

        return false;
    }
    *levels = levelsOf(result.rgba);
    if (freshEngine) {
        *freshEngine = result.trace.freshEngine;
    }

    return true;
}

// Renders usda on an engine of its own. False after a gtest failure.
bool
renderFresh(const DelegateCase& delegate,
            const std::string& usda,
            Levels* levels)
{
    static const int owner = 0;
    const bool rendered = renderOn(delegate, usda, &owner, 1, levels);

    HydraRender::release(&owner);

    return rendered;
}

bool
lit(const Levels& levels)
{
    return levels.level() > kLitLevel;
}

// Within kUnchangedFraction of reference, or both unlit.
bool
unchanged(const Levels& levels,
          const Levels& reference)
{
    return std::abs(levels.level() - reference.level()) <= kUnchangedFraction * std::max(reference.level(), kLitLevel);
}

bool
blue(const Levels& levels)
{
    return (levels.b > kLitLevel) && (levels.r < kBlueRedFraction * levels.b);
}

// Honoured: intensity scales the light and the light's own colour lights the ground without the
// material. Dropped: the API takes away the light the material's emission gave. Emission only: the API
// changes nothing, though the emission lights the ground; no light: it changes nothing, and the emission
// lights nothing either.
VerdictEnum
verdictOf(const Levels& noApi,
          const Levels& intensityOne,
          const Levels& intensityFour,
          const Levels& colourOnly)
{
    if (lit(intensityOne) && (std::abs(intensityFour.level() / intensityOne.level() - kIntensityRatio) <= kIntensityRatio * kRatioTolerance) && blue(colourOnly)) {
        return eVerdictHonoured;
    }
    if (lit(noApi) && (intensityOne.level() < (1. - kUnchangedFraction) * noApi.level())) {
        return eVerdictDropped;
    }
    if (unchanged(intensityOne, noApi) && unchanged(intensityFour, intensityOne) && !blue(colourOnly)) {
        return lit(noApi) ? eVerdictEmissionOnly : eVerdictNoLight;
    }

    return eVerdictUnclear;
}

const char*
emitterName(EmitterEnum emitter)
{
    return (emitter == eEmitterMesh) ? "mesh" : "volume";
}

std::string
levelsRow(const char* delegate,
          EmitterEnum emitter,
          const char* render,
          const Levels& levels)
{
    char line[200];

    std::snprintf(line, sizeof(line), "%-8s %-7s %-24s %8.4f %8.4f %8.4f %8.4f\n", delegate, emitterName(emitter), render, levels.r, levels.g, levels.b, levels.level());

    return line;
}

std::string
levelsRow(const char* delegate,
          EmitterEnum emitter,
          ProbeEnum probe,
          const Levels& levels)
{
    return levelsRow(delegate, emitter, probeName(probe), levels);
}

void
printRow(const std::string& row)
{
    std::printf("%s", row.c_str());
    std::fflush(stdout);
}

// Renders the four probes of emitter, adds their rows to *rows and gives the verdict in *verdict. False
// after a gtest failure.
bool
measureEmitter(const DelegateCase& delegate,
               EmitterEnum emitter,
               std::string* rows,
               VerdictEnum* verdict)
{
    const ProbeEnum probes[] = { eProbeNoApi, eProbeIntensityOne, eProbeIntensityFour, eProbeColourOnly };
    Levels levels[4];

    for (int i = 0; i < 4; ++i) {
        if (!renderFresh(delegate, scene(emitter, probes[i]), &levels[i])) {
            return false;
        }
        *rows += levelsRow(delegate.name, emitter, probes[i], levels[i]);
    }
    *verdict = verdictOf(levels[eProbeNoApi], levels[eProbeIntensityOne], levels[eProbeIntensityFour], levels[eProbeColourOnly]);

    return true;
}

// Adds delegate's rows to *table and its verdicts to *measurement. False after a gtest failure.
bool
measure(const DelegateCase& delegate,
        std::string* table,
        Measurement* measurement)
{
    std::string rows;

    measurement->name = delegate.name;
    measurement->id = delegate.id;
    const bool measured = measureEmitter(delegate, eEmitterMesh, &rows, &measurement->mesh) && measureEmitter(delegate, eEmitterVolume, &rows, &measurement->volume);

    // Printed as it is measured, so that a later delegate that takes the process down leaves it.
    printRow(rows);
    *table += rows;

    return measured;
}

std::vector<DelegateCase>
bundledDelegates()
{
    std::vector<DelegateCase> delegates;

    if (stormOrSkip()) {
        delegates.push_back({ "Storm", kRenderDelegateStormId, DelegateSettings() });
    }
    if (CyclesTestUtils::cyclesOrSkip()) {
        delegates.push_back({ "Cycles", kRenderDelegateCyclesId, cyclesSettings(true) });
    }
    if (moonRayOrSkip()) {
        delegates.push_back({ "MoonRay", kMoonRayRendererId, moonRaySettings() });
    }
    delegates.push_back({ "Utility", kRenderDelegateUtilityId, DelegateSettings() });

    return delegates;
}

// A constant that says honoured needs that verdict; one that says not needs any clear verdict but it.
bool
agrees(bool honours,
       VerdictEnum verdict)
{
    return honours ? (verdict == eVerdictHonoured) : ((verdict != eVerdictHonoured) && (verdict != eVerdictUnclear));
}

const char*
boolName(bool value)
{
    return value ? "true" : "false";
}

std::string
verdictRow(const Measurement& m)
{
    const bool meshConstant = RenderDelegates::honoursMeshLights(m.id);
    const bool volumeConstant = RenderDelegates::honoursVolumeLights(m.id);
    char line[320];

    std::snprintf(line, sizeof(line), "geometry lights: %-8s mesh %-14s (honoursMeshLights %-5s %-9s) volume %-14s (honoursVolumeLights %-5s %-9s)\n",
                  m.name.c_str(), verdictName(m.mesh), boolName(meshConstant), agrees(meshConstant, m.mesh) ? "agrees" : "DISAGREES",
                  verdictName(m.volume), boolName(volumeConstant), agrees(volumeConstant, m.volume) ? "agrees" : "DISAGREES");

    return line;
}

// Every pixel of a render the light's inputs do not concern stays within this of the one it is compared with.
const double kSamePixel = 1e-3;
const char* const kEmitterPath = "/World/Emitter";

// The nodes that author the probe's scene: the emitter as usda with the geometry light on it, and the
// ground and camera as usda.
struct GeometryLightGraph {
    NodePtr emitter;
    NodePtr light;
    NodePtr ground;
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
          double value)
{
    KnobDouble* knob = knobOf<KnobDouble>(node, name);

    if (knob) {
        knob->setValue(value);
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

std::string
worldLayer(const std::string& children)
{
    return kLayerHeader + std::string("def Xform \"World\" {\n") + children + "}\n";
}

// The emitter's material keeps its glow, so the node's default sync mode makes the probe's intensity 1
// render. Normalize is off, as UsdLux's fallback leaves it in the probe's usda, though the node's default
// is on.
bool
setUpGraph(const GeometryLightGraph& graph,
           EmitterEnum emitter)
{
    return setString(graph.emitter, kUSDInlineParamUSDSource, worldLayer(emitterOf(emitter, eProbeNoApi)))
        && setString(graph.ground, kUSDInlineParamUSDSource, worldLayer(groundAndCamera()))
        && setString(graph.light, kUSDGeometryLightParamPrimPattern, kEmitterPath)
        && setDouble(graph.light, kUSDLightParamIntensity, 1.)
        && setBool(graph.light, kUSDLightParamNormalize, false)
        && graph.light->connectInput(graph.emitter, 0)
        && graph.merge->connectInput(graph.light, 0)
        && graph.merge->connectInput(graph.ground, 1);
}

// Renders what the graph's merge gives on owner's engine, which is kept. *freshEngine tells whether the
// render made that engine. False after a gtest failure.
bool
renderGraph(const DelegateCase& delegate,
            const GeometryLightGraph& graph,
            const void* owner,
            std::vector<float>* rgba,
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
    *rgba = result.rgba;
    if (freshEngine) {
        *freshEngine = result.trace.freshEngine;
    }

    return true;
}

// Renders the graph on an engine of its own. False after a gtest failure.
bool
renderGraphFresh(const DelegateCase& delegate,
                 const GeometryLightGraph& graph,
                 std::vector<float>* rgba)
{
    static const int owner = 0;
    const bool rendered = renderGraph(delegate, graph, &owner, rgba);

    HydraRender::release(&owner);

    return rendered;
}

double
worstPixel(const std::vector<float>& a,
           const std::vector<float>& b)
{
    double worst = 0.;

    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        worst = std::max(worst, std::abs(double(a[i]) - double(b[i])));
    }

    return worst;
}
} // anon namespace

// The node-driven cases need a project for their nodes. The probe's own case shares their fixture, as gtest
// takes one fixture per suite and the suite's ctest entry is what requires every bundled delegate.
class USDGeometryLightDelegates
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    // False after a gtest failure.
    bool makeGraph(EmitterEnum emitter,
                   GeometryLightGraph* graph)
    {
        graph->emitter = createNode(QString::fromUtf8(PLUGINID_NATRON_USDINLINE));
        graph->light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDGEOMETRYLIGHT));
        graph->ground = createNode(QString::fromUtf8(PLUGINID_NATRON_USDINLINE));
        graph->merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
        if (!graph->emitter || !graph->light || !graph->ground || !graph->merge) {
            ADD_FAILURE() << "a node could not be created";

            return false;
        }
        if (!setUpGraph(*graph, emitter)) {
            ADD_FAILURE() << "the nodes could not be set up";

            return false;
        }

        return true;
    }

    // The graph's light at intensity 1, then edited to 4 on the same engine, then rendered at 4 afresh;
    // with a blank pattern, the scene without the light API.
    void checkNodeAuthoredLight(EmitterEnum emitter)
    {
        GeometryLightGraph graph;
        ASSERT_TRUE(makeGraph(emitter, &graph));

        for (const DelegateCase& delegate : bundledDelegates()) {
            static const int owner = 0;
            std::vector<float> noApi;
            std::vector<float> before;
            std::vector<float> after;
            std::vector<float> fresh;
            bool firstFresh = false;
            bool editFresh = true;

            const bool unlit = setString(graph.light, kUSDGeometryLightParamPrimPattern, std::string()) && renderGraphFresh(delegate, graph, &noApi)
                && setString(graph.light, kUSDGeometryLightParamPrimPattern, kEmitterPath);
            const bool live = unlit && renderGraph(delegate, graph, &owner, &before, &firstFresh)
                && setDouble(graph.light, kUSDLightParamIntensity, kIntensityRatio) && renderGraph(delegate, graph, &owner, &after, &editFresh);
            HydraRender::release(&owner);
            const bool rendered = live && renderGraphFresh(delegate, graph, &fresh);
            const bool reset = setDouble(graph.light, kUSDLightParamIntensity, 1.);
            HydraRender::releaseAllCpuEngines();
            if (!rendered || !reset) {
                continue;
            }

            const Levels noApiLevels = levelsOf(noApi);
            const Levels beforeLevels = levelsOf(before);
            const Levels afterLevels = levelsOf(after);
            const Levels freshLevels = levelsOf(fresh);
            const std::string table = levelsRow(delegate.name, emitter, "nodes, blank pattern", noApiLevels)
                + levelsRow(delegate.name, emitter, "nodes, live intensity 1", beforeLevels)
                + levelsRow(delegate.name, emitter, "nodes, live intensity 4", afterLevels)
                + levelsRow(delegate.name, emitter, "nodes, fresh intensity 4", freshLevels);
            printRow(table);

            EXPECT_TRUE(firstFresh) << delegate.name;
            EXPECT_FALSE(editFresh) << delegate.name << " " << emitterName(emitter) << ": the Intensity edit made the engine again";

            const bool honoured = (emitter == eEmitterMesh) ? RenderDelegates::honoursMeshLights(delegate.id) : RenderDelegates::honoursVolumeLights(delegate.id);
            if (honoured) {
                EXPECT_TRUE(lit(beforeLevels)) << delegate.name << " " << emitterName(emitter) << ": the node's light does not light the ground; measured:\n"
                                               << table;
                EXPECT_LE(std::abs(afterLevels.level() / beforeLevels.level() - kIntensityRatio), kIntensityRatio * kRatioTolerance)
                    << delegate.name << " " << emitterName(emitter) << ": the live Intensity edit did not scale the light; measured:\n"
                    << table;
                EXPECT_LE(std::abs(afterLevels.level() - freshLevels.level()), kRatioTolerance * freshLevels.level())
                    << delegate.name << " " << emitterName(emitter) << ": the live engine and a fresh one disagree; measured:\n"
                    << table;
            } else {
                EXPECT_LE(worstPixel(noApi, before), kSamePixel) << delegate.name << " ignores " << emitterName(emitter) << " lights, yet the node's light changed its render; measured:\n"
                                                                 << table;
                EXPECT_LE(worstPixel(noApi, after), kSamePixel) << delegate.name << " ignores " << emitterName(emitter) << " lights, yet the live Intensity edit changed its render; measured:\n"
                                                                << table;
                EXPECT_LE(worstPixel(noApi, fresh), kSamePixel) << delegate.name << " ignores " << emitterName(emitter) << " lights, yet the node's light at intensity 4 changed its render; measured:\n"
                                                                << table;
            }
        }
    }
};

// One test for every delegate, so that a failure shows what each of them does.
TEST_F(USDGeometryLightDelegates, TheConstantsMatchWhatEachDelegateRenders)
{
    const std::vector<DelegateCase> delegates = bundledDelegates();
    std::string table = "delegate emitter render                        red    green     blue     mean\n";

    printRow(table);
    std::vector<Measurement> measurements;
    for (const DelegateCase& delegate : delegates) {
        Measurement measurement;
        if (measure(delegate, &table, &measurement)) {
            measurements.push_back(measurement);
        }
        HydraRender::releaseAllCpuEngines();
    }

    std::string verdicts;
    for (const Measurement& m : measurements) {
        verdicts += verdictRow(m);
    }
    printRow(verdicts);
    table += verdicts;

    for (const Measurement& m : measurements) {
        const bool mesh = RenderDelegates::honoursMeshLights(m.id);
        const bool volume = RenderDelegates::honoursVolumeLights(m.id);

        EXPECT_TRUE(agrees(mesh, m.mesh)) << m.name << ": honoursMeshLights is " << boolName(mesh) << " but the mesh measured " << verdictName(m.mesh) << ":\n"
                                          << table;
        EXPECT_TRUE(agrees(volume, m.volume)) << m.name << ": honoursVolumeLights is " << boolName(volume) << " but the volume measured " << verdictName(m.volume) << ":\n"
                                              << table;
    }
}

// The ground a lit emitter reaches under each material sync mode, for the delegates that honour the
// emitter's light inputs.
TEST_F(USDGeometryLightDelegates, EachMaterialSyncModeRendersAsTheDelegateHonoursIt)
{
    for (const DelegateCase& delegate : bundledDelegates()) {
        for (const EmitterEnum emitter : { eEmitterMesh, eEmitterVolume }) {
            const bool honoured = (emitter == eEmitterMesh) ? RenderDelegates::honoursMeshLights(delegate.id) : RenderDelegates::honoursVolumeLights(delegate.id);
            if (!honoured) {
                continue;
            }
            Levels glowTints;
            Levels independent;
            Levels noResponse;

            const bool rendered = renderFresh(delegate, scene(emitter, eProbeGlowTintsColour), &glowTints)
                && renderFresh(delegate, scene(emitter, eProbeIndependentColour), &independent)
                && renderFresh(delegate, scene(emitter, eProbeNoResponseGlowingMaterial), &noResponse);
            HydraRender::releaseAllCpuEngines();
            if (!rendered) {
                continue;
            }

            const std::string table = levelsRow(delegate.name, emitter, eProbeGlowTintsColour, glowTints) + levelsRow(delegate.name, emitter, eProbeIndependentColour, independent)
                + levelsRow(delegate.name, emitter, eProbeNoResponseGlowingMaterial, noResponse);
            printRow(table);

            // The glowing material's emission is white, so the light's colour is what tints it.
            EXPECT_TRUE(lit(glowTints) && blue(glowTints)) << delegate.name << " " << emitterName(emitter) << ": glow tinting does not give the light's colour; measured:\n"
                                                           << table;
            EXPECT_TRUE(lit(noResponse) && blue(noResponse)) << delegate.name << " " << emitterName(emitter) << ": no material response does not give the light's colour alone; measured:\n"
                                                             << table;
            // The independent light is a separate emission, which MoonRay's volume has none of: the black
            // volume stays dark there.
            if ((emitter == eEmitterVolume) && (delegate.id == kMoonRayRendererId)) {
                EXPECT_FALSE(lit(independent)) << delegate.name << " volume: the independent light changed the volume; measured:\n"
                                               << table;
            } else {
                EXPECT_TRUE(lit(independent) && blue(independent)) << delegate.name << " " << emitterName(emitter) << ": the independent light does not give its own colour; measured:\n"
                                                                   << table;
            }
        }
    }
}

TEST_F(USDGeometryLightDelegates, AnIntensityEditOnALiveEngineMatchesAFreshRender)
{
    for (const DelegateCase& delegate : bundledDelegates()) {
        for (const EmitterEnum emitter : { eEmitterMesh, eEmitterVolume }) {
            const bool honoured = (emitter == eEmitterMesh) ? RenderDelegates::honoursMeshLights(delegate.id) : RenderDelegates::honoursVolumeLights(delegate.id);
            if (!honoured) {
                continue;
            }
            static const int owner = 0;
            Levels before;
            Levels after;
            Levels fresh;
            bool firstFresh = false;
            bool editFresh = true;

            const bool live = renderOn(delegate, scene(emitter, eProbeIntensityOne), &owner, 1, &before, &firstFresh)
                && renderOn(delegate, scene(emitter, eProbeIntensityFour), &owner, 2, &after, &editFresh);
            HydraRender::release(&owner);
            const bool rendered = live && renderFresh(delegate, scene(emitter, eProbeIntensityFour), &fresh);
            HydraRender::releaseAllCpuEngines();
            if (!rendered) {
                continue;
            }

            const std::string table = levelsRow(delegate.name, emitter, eProbeIntensityOne, before) + levelsRow(delegate.name, emitter, eProbeIntensityFour, after)
                + levelsRow(delegate.name, emitter, eProbeIntensityFour, fresh);
            printRow(table);

            EXPECT_TRUE(firstFresh) << delegate.name;
            EXPECT_TRUE(lit(before)) << delegate.name << " " << emitterName(emitter) << "; measured:\n"
                                     << table;
            EXPECT_LE(std::abs(after.level() / before.level() - kIntensityRatio), kIntensityRatio * kRatioTolerance)
                << delegate.name << " " << emitterName(emitter) << ": the live intensity edit did not scale the light; measured:\n"
                << table;
            EXPECT_LE(std::abs(after.level() - fresh.level()), kRatioTolerance * fresh.level())
                << delegate.name << " " << emitterName(emitter) << ": the live engine and a fresh one disagree; measured:\n"
                << table;
        }
    }
}

TEST_F(USDGeometryLightDelegates, NodeAuthoredMeshLightsRenderAsTheConstantsSay)
{
    checkNodeAuthoredLight(eEmitterMesh);
}

TEST_F(USDGeometryLightDelegates, NodeAuthoredVolumeLightsRenderAsTheConstantsSay)
{
    checkNodeAuthoredLight(eEmitterVolume);
}
